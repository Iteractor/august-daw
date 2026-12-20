//==============================================================================
// AudioEngine · 核心（第 23 轮：本文件原先 4000+ 行，已按职责拆分）
//
// 本文件现在只保留：
//   · 构造 / 析构（注册插件格式、挂设备回调与模型监听、启动即同步默认图）；
//   · ProjectModel 的变更监听（valueTreeChildAdded / Removed / PropertyChanged），
//     负责把模型编辑转成"重建快照 + 刷新轨道参数 + 递增布局版本"。
//
// 其余实现（插件、MIDI 调度、试听、图同步、快照、轨道参数、设备与自愈、
// 测试钩子、播放头、离线导出）已分别搬到同目录下的
// AudioEngine*.cpp —— 纯代码搬家，函数体一行未改。
// 共享的私有常量 / SEH 辅助在 AudioEngineInternal.h。
//==============================================================================
#include "AudioEngineInternal.h"
#include "AppLog.h"

namespace august {

AudioEngine::AudioEngine(ProjectModel& model)
    : _model (model)
{
    _format_manager.registerBasicFormats();

    // 第 47 轮（用户要求"在插件里动一下推子就进最近队列"）：
    // 插件参数变化（可能来自音频线程）→ 只塞原子量，消息线程再登记进"最近更改"。
    _mix_engine.SetOnPluginParamChanged ([this] (MixNodeID node, int index)
    {
        NotifyPluginParamEdited (node, index);
    });

    // 第 52 轮（用户反馈"录制自动化时旋钮一直被自动化片段控制"）：
    // 插件**自己界面**里的参数手势 → 转成"手动遮挡"，让自动化退让。
    // 这个回调可能在音频线程被调用，所以只往原子量里塞（见 NotifyPluginGesture）。
    _mix_engine.SetOnPluginParamGesture ([this] (MixNodeID node, int index, bool begin)
    {
        NotifyPluginGesture (node, index, begin);
    });

    //==========================================================================
    // 第 53 轮（用户报告"关闭程序时会崩溃"）：插件在**卸载**阶段崩了 ->
    // 记一条设置，下次启动提示用户"是哪个插件干的"。
    //
    // 刻意**不捕获 this**：这个回调是在 MixEngine 销毁流程里调的，
    // 那时 AudioEngine 正在析构 —— 不碰任何成员才不会踩到已析构的东西。
    // 写设置必须**立即落盘**（进程可能马上就退出了）。
    //==========================================================================
    _mix_engine.SetOnPluginTeardownCrash ([] (const juce::String& plugin_name)
    {
        august::SetLastTeardownCrashPlugin (plugin_name);
    });

    // 第 34 轮：录制缓冲一次性分配（之后永不改变容量 —— 音频线程只按固定指针读写）。
    // 放在堆上是为了不把 AudioEngine 的内联体积撑大（测试里它是栈上对象）。
    _record_notes.resize ((size_t) kRecordNoteCapacity);
    _record_blocks.resize ((size_t) kRecordBlockCapacity);
    // 第 103 轮 e：后台 MIDI 捕获缓冲（一次性分配，之后指针永不变）。
    _capture_ring.reset (new CaptureEvent[(size_t) kCaptureCapacity]);

    // 第 54 轮：音频录制的输入缓冲（同样一次性分配、之后指针不变）。
    _audio_record_ch0.assign ((size_t) kAudioRecordCapacitySamples, 0.0f);
    _audio_record_ch1.assign ((size_t) kAudioRecordCapacitySamples, 0.0f);

    // 第 177 轮：addDefaultFormatsToManager 按构建开关注册格式 —— 默认只有 VST3；
    // 打开 AUGUST_VST2_ENABLED（JUCE_PLUGINHOST_VST=1）时会同时注册 VST2。
    addDefaultFormatsToManager (_plugin_format_manager);
    _plugin_format_vst3_index = -1;
    for (int i = 0; i < _plugin_format_manager.getNumFormats(); ++i)
    {
        const auto* format = _plugin_format_manager.getFormat (i);
        if (format->getName().containsIgnoreCase ("VST3"))
            _plugin_format_vst3_index = i;
    }

    _render_bpm.store (_model.GetBpm());
    _root_bpm.store (_model.GetBpm());

    _device_manager.addAudioCallback (this);
    _device_manager.addChangeListener (this);
    _model.AddModelListener (this);
    RebuildPlaybackSnapshot();
    RefreshAllTrackOutParams();
    // 第 147 轮：把模型里可能已有的用户循环选区（本构造路径一般为空）同步进引擎。
    SyncUserLoopRegionFromModel();

    // 启动即把所有轨道的默认节点图同步进全局混音图（默认已连线，直接出声）。
    const auto tracks = _model.GetTracksTree();
    for (const auto& track : tracks)
        SyncTrackToMixGraph ((int) track.getProperty (kPropTrackId));
    august::AppLog::CheckHeap ("03: AudioEngine 构造完成");
}

AudioEngine::~AudioEngine()
{
    // 第 34 轮：先把延迟重试的守卫置死 —— 录制落片段的定时回调可能在析构之后
    // 才轮到执行，绝不能让它再碰已经析构的 this。
    if (_record_retry_alive != nullptr)
        _record_retry_alive->store (false);
    // 第 33 轮：先关掉 MIDI 输入设备（stop 会等在途回调返回），再拆其它东西——
    // 避免"设备回调还在往本对象写"时对象已经开始析构。
    CloseAllMidiInputDevices();
    _model.RemoveModelListener (this);
    _device_manager.removeChangeListener (this);
    _device_manager.removeAudioCallback (this);
}

//==============================================================================
void AudioEngine::valueTreeChildAdded (juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded)
{
    ignoreUnused (parentTree);

    // 工程加载期间（Bug #9 加载顺序）：禁止增量同步——轨道/组/节点图还没全部
    // 反序列化完，此时同步会用默认图抢先建节点、注册广播标签，导致
    // "标签已被占用"冲突与节点残留。加载完成后由 ReloadPluginsFromModel
    // 按正确顺序（全部轨道+组 -> 连线矩阵 -> 发送量缓存）统一重建。
    if (_model_loading)
        return;

    // 第 141 轮：时间轴速度/拍号标记的增删只换地图。若落到下面的
    // RebuildPlaybackSnapshot()，拖动一个标记就会每动一次掐断全部在响的音符。
    if (parentTree.getType() == juce::Identifier ("TempoMap")
        || childWhichHasBeenAdded.getType() == juce::Identifier ("TempoMap")
        || childWhichHasBeenAdded.getType() == juce::Identifier ("Tempo"))
    {
        PublishTempoMap();
        return;
    }

    // 第 147 轮：结构标记（Markers/Marker）与播放结构无关 —— 纯导航/视觉，
    // 不进音频快照。落到下面的 RebuildPlaybackSnapshot() 会白白掐断在响的音符。
    if (parentTree.getType() == juce::Identifier ("Markers")
        || childWhichHasBeenAdded.getType() == juce::Identifier ("Markers")
        || childWhichHasBeenAdded.getType() == juce::Identifier ("Marker"))
        return;

    //==========================================================================
    // 第 148 轮：音频片段跟随工程 BPM（warp 第一步）—— 新片段打标记。
    //
    // 在引擎侧 childAdded 打点，而不是在每个创建路径（拖入导入 / 录音落片段 /
    // pattern 内嵌套片段 / 切开右半段）各写一遍：它们最终都会走到 appendChild。
    // 加载期的 _model_loading 早退保证**老工程片段不会被补标** —— 老片段保持
    // "改 BPM 不跟随"的原语义（不跟随是缺属性时的默认值）。
    // 已有 sourceBpm 的片段（复制/粘贴等子树拷贝路径）原样继承，不打点。
    //==========================================================================
    if (childWhichHasBeenAdded.getType() == kTypeClip
        && childWhichHasBeenAdded.hasProperty (kPropClipFilePath)
        && ! childWhichHasBeenAdded.hasProperty (kPropClipSourceBpm))
    {
        _stamping_tempo_follow = true;
        //--------------------------------------------------------------------------
        // 第 163 轮（用户："让音频默认不变速不变调"）。
        //
        // 第 150 轮把新片段默认成 wsola（变速不变调），本意是鼓 loop 跟拍；
        // 但对普通录音/素材，只要工程 BPM 与导入时的 BPM 稍有不同，一放就
        // 被伸缩 —— 听感发糊，用户也以为"素材被改了"。
        // 默认改成 none（一个采样不扭），想跟拍的用户再到右键菜单里选
        // 「变速不变调 / 变速变调」。sourceBpm 仍然记下：以后切换模式要用。
        //--------------------------------------------------------------------------
        childWhichHasBeenAdded.setProperty (kPropClipAudioMode, juce::String ("none"), nullptr);
        childWhichHasBeenAdded.setProperty (kPropClipFollowTempo, false, nullptr);
        childWhichHasBeenAdded.setProperty (kPropClipSourceBpm, _model.GetBpm(), nullptr);
        _stamping_tempo_follow = false;
    }

    //==========================================================================
    // 第 166 轮（用户："我把它挪走程序好像还没意识到，还是播放扭曲版"）：
    // 新片段（含"从 pattern 里挪到 pattern 外"这种换父级、以及复制粘贴出同号
    // 子树的情况）一律丢掉它名下的伸缩缓存 —— 缓存键是 clip_id + 倍率，
    // 换位置 / 换父级后再命中旧缓存就会继续播上一份"扭曲版"。
    // 只清这一个 id（几十字节），不动别人的缓存，所以拖片段也不会反复重算。
    //==========================================================================
    if (childWhichHasBeenAdded.getType() == kTypeClip)
    {
        const int added_clip_id = (int) childWhichHasBeenAdded.getProperty (kPropClipId);
        const juce::CriticalSection::ScopedLockType stretch_lock (_snapshot_lock);
        _stretched_clips.erase (added_clip_id);
    }

    RebuildPlaybackSnapshot();
    RefreshAllTrackOutParams();

    const auto added_type = childWhichHasBeenAdded.getType();
    if (added_type == kTypeTrack || added_type == kTypeClip)
        _layout_version.fetch_add (1, std::memory_order_relaxed);

    // pattern 内容变化（嵌套轨道/片段增删）：同步嵌套轨道混音图（第 10 轮）。
    if (IsInsidePatternData (childWhichHasBeenAdded))
        SyncAllPatternTrackGraphs();

    // 新轨道：把默认节点图同步进全局混音图（默认已连线，直接出声）。
    // 仅主轨道（pattern 内部嵌套轨道走 SyncAllPatternTrackGraphs）。
    if (added_type == kTypeTrack)
    {
        const int added_track_id = (int) childWhichHasBeenAdded.getProperty (kPropTrackId);
        if (_model.GetTrack (added_track_id).isValid())
            SyncTrackToMixGraph (added_track_id);
    }

    // 新组（第 8 轮）：组不是轨道，但同样有节点图（GroupAudioIn -> GroupAudioOut）。
    if (added_type == kTypeGroup)
    {
        const int added_group_id = (int) childWhichHasBeenAdded.getProperty (kPropGroupId);
        if (_model.IsGroup (added_group_id))
            SyncTrackToMixGraph (added_group_id);
    }
}

void AudioEngine::valueTreeChildRemoved (juce::ValueTree& parentTree,
                                        juce::ValueTree& childWhichHasBeenRemoved,
                                        int indexFromWhichChildWasRemoved)
{
    ignoreUnused (parentTree, indexFromWhichChildWasRemoved);

    // 工程加载期间（Bug #9）：模型整体重建时旧树整体移除，不逐个清理引擎
    // （ReloadPluginsFromModel 前会先清空旧引擎图，见 SetModelLoading 用法）。
    if (_model_loading)
        return;

    const auto removed_type = childWhichHasBeenRemoved.getType();

    // 第 141 轮：标记被删（含拖动时"先删后加"的实现）也只换地图。
    if (parentTree.getType() == juce::Identifier ("TempoMap")
        || removed_type == juce::Identifier ("TempoMap")
        || removed_type == juce::Identifier ("Tempo"))
    {
        PublishTempoMap();
        return;
    }

    // 第 147 轮：结构标记被删同样与播放无关（含"打开另一工程"时旧节点整段移除）。
    if (parentTree.getType() == juce::Identifier ("Markers")
        || removed_type == juce::Identifier ("Markers")
        || removed_type == juce::Identifier ("Marker"))
        return;

    if (removed_type == kTypeTrack || removed_type == kTypeClip)
        _layout_version.fetch_add (1, std::memory_order_relaxed);

    // 第 166 轮：片段删了就把它的伸缩缓存一起扔掉（避免只增不减的旧 buffer）。
    if (removed_type == kTypeClip)
    {
        const int removed_clip_id = (int) childWhichHasBeenRemoved.getProperty (kPropClipId);
        const juce::CriticalSection::ScopedLockType stretch_lock (_snapshot_lock);
        _stretched_clips.erase (removed_clip_id);
    }

    // 试听中的片段被删除：停止试听。
    if (_audition_active.load()
        && _audition_clip_id.load() == (int) childWhichHasBeenRemoved.getProperty (kPropClipId))
        StopAudition();

    // 焦点片段（Pattern/Segment 播放）被删除：停止播放。
    if (_playing.load (std::memory_order_relaxed) && _focus_clip_id.load (std::memory_order_relaxed) > 0
        && _focus_clip_id.load (std::memory_order_relaxed)
               == (int) childWhichHasBeenRemoved.getProperty (kPropClipId))
    {
        SetPlaying (false);
    }

    // pattern 内容变化（嵌套轨道/片段增删）：同步嵌套轨道混音图（第 10 轮；
    // 顺带清理 pattern 片段整体删除时消失的嵌套轨道引擎节点）。
    if (IsInsidePatternData (childWhichHasBeenRemoved))
        SyncAllPatternTrackGraphs();

    // 删除轨道：先释放其插件节点与实例（含编辑器窗口），再移除全局图节点与快照。
    // pattern 内嵌套轨道同样走这里（其引擎节点以嵌套轨道 id 登记）。
    if (removed_type == kTypeTrack)
    {
        const int removed_track_id = (int) childWhichHasBeenRemoved.getProperty (kPropTrackId);

        // 第 15 轮：清理该轨道的"正在发声音符"与预览状态登记。
        // 否则 _active_clip_notes / _preview_notes 会随增删轨道无上限累积
        // （长期使用后的内存/查找开销增长，即"打开太久"问题的一部分）。
        // 第 22 轮：必须持 _snapshot_lock —— _active_clip_notes 由音频线程在
        // BuildTrackMidiForBlock 里增删（同一把锁），这里裸 erase 就是并发踩踏
        // （"删轨道时咔一声/崩溃"的来源）。
        {
            const juce::CriticalSection::ScopedLockType notes_lock (_snapshot_lock);
            _active_clip_notes.erase (removed_track_id);
            _active_one_shot_pitches.erase (removed_track_id);
            _preview_notes.erase (removed_track_id);
            _active_test_notes.erase (removed_track_id);
        }

        // 轨道已从模型移除（回调时必然如此）；清理引擎图与节点图模型，
        // 否则引擎节点/插件窗口残留（轨道删除后仍可发声/悬垂）。
        if (OnPluginNodeRemoved)
            OnPluginNodeRemoved (removed_track_id);

        _mix_engine.RemoveTrack (removed_track_id);
        _model.RemoveTrackGraph (removed_track_id);
    }

    // 删除组（第 8 轮）：组不是轨道；清理其引擎节点与节点图。
    if (removed_type == kTypeGroup)
    {
        const int removed_group_id = (int) childWhichHasBeenRemoved.getProperty (kPropGroupId);
        if (! _model.IsGroup (removed_group_id))
        {
            if (OnPluginNodeRemoved)
                OnPluginNodeRemoved (removed_group_id);
            _mix_engine.RemoveTrack (removed_group_id);
            _model.RemoveTrackGraph (removed_group_id);
        }
    }

    RebuildPlaybackSnapshot();
    RefreshAllTrackOutParams();
}

void AudioEngine::valueTreePropertyChanged (juce::ValueTree& treeWhosePropertyHasChanged,
                                           const juce::Identifier& property)
{
    //==========================================================================
    // 第 89 轮（用户："大工程还是崩"，崩溃日志 `restoring track 1` 之后立刻 SEH
    // read at -1，且**连 Impl 第一行日志都没打印**）：
    //
    // childAdded / childRemoved 都有 `_model_loading` 早退，**唯独 propertyChanged 没有**。
    // 加载时 ReloadPluginsFromModel 会先"清掉 track 级残留插件属性"（
    // ClearTrackPlugin）—— 那是一次 setProperty，于是这里在模型只恢复了一半的时候
    // 走完整的增量同步（RebuildPlaybackSnapshot / 图重建），踩到未完成的状态 → 崩。
    // 加载期间一律不同步，加载结束由 ReloadPluginsFromModel 统一重建。
    //==========================================================================
    if (_model_loading)
        return;

    //==========================================================================
    // 第 148 轮：引擎给新音频片段打 followTempo/sourceBpm 标记引起的属性回调
    // （见 valueTreeChildAdded 里的打标块）。不重建 —— childAdded 的落底路径
    // 马上就会做一次 RebuildPlaybackSnapshot，这里重建是纯浪费。
    //==========================================================================
    if (_stamping_tempo_follow)
        return;

    //==========================================================================
    // 第 123 轮（用户："很多操作不应该导致音符中断"）：
    // 改名 / 改色 / 折叠 / 换组这类**纯 UI 属性**与播放结构毫无关系，
    // 旧实现让它们一路走到末尾：RebuildPlaybackSnapshot() + bump layout 版本
    // → 音频线程下一块先把所有在响音符 flush 掉，听感就是"改个名字音断了"。
    // 统一在这里早退。
    //==========================================================================
    if (treeWhosePropertyHasChanged.getType() == kTypeTrack)
    {
        if (property == juce::Identifier ("name")
            || property == juce::Identifier ("colour")
            || property == juce::Identifier ("collapsed")
            || property == juce::Identifier ("moduleId")
            || property == juce::Identifier ("knobA")
            || property == juce::Identifier ("knobB"))
            return;
    }

    // 模型是播放状态的唯一事实来源：播放按钮只改模型，引擎跟随。
    if (property == juce::Identifier ("playing"))
    {
        const bool now_playing = _model.IsPlaying();
        _playing.store (now_playing, std::memory_order_relaxed);
        _render_playing.store (now_playing, std::memory_order_relaxed);
        // 播放头不复位：暂停后再次播放从暂停位置继续（"暂停"语义）。
        return;
    }

    if (property == juce::Identifier ("bpm"))
    {
        _root_bpm.store (_model.GetBpm(), std::memory_order_relaxed);
        _render_bpm.store (_model.GetBpm(), std::memory_order_relaxed);
        _model.SetRenderBpm (_model.GetBpm());
        // 第 141 轮：0 拍那段的速度变了 → 地图跟着换（不需要重建播放快照）。
        PublishTempoMap();
        //======================================================================
        // 第 148 轮：音频片段跟随工程 BPM —— 标脏 + 100ms 防抖，到点重跑
        // RebuildPlaybackSnapshot（按新 BPM 重算跟随片段的有效伸缩率）。
        // 触发范围刻意收窄：只有**根属性 bpm**（SetBpm / 顶栏输入框）才走到这里；
        // · BPM 自动化走 SetRenderBpm 原子量路径（AudioEngineRouteSync /
        //   AudioEngineExport），不碰 ValueTree —— 每拍变化的自动化绝不会
        //   逐帧触发全量重伸缩；
        // · 速度标记（Tempo 节点）走上面的 PublishTempoMap 分支，也不触发
        //   （片段跟随的是工程 BPM，标记驱动的重伸缩留待 warp 后续轮次）。
        //======================================================================
        MarkTempoFollowStretchDirty();
        return;
    }

    //--------------------------------------------------------------------------
    // 第 141 轮：时间轴上的速度/拍号标记。
    // 只换地图（一个 shared_ptr + 几个数的拷贝），绝不重建播放快照 ——
    // 拖动标记会连续触发这条路径，重建快照会不停掐断声音。
    //--------------------------------------------------------------------------
    if (treeWhosePropertyHasChanged.getType() == juce::Identifier ("Tempo")
        || treeWhosePropertyHasChanged.getType() == juce::Identifier ("TempoMap"))
    {
        PublishTempoMap();
        return;
    }

    // 第 83 轮（用户 17：变拍自动化）：拍号变化**不需要重建播放快照** ——
    // 片段/音符快照里没有任何按小节长度预计算的东西；宿主播放头每块从模型读拍号，
    // 时间线的网格线也是读模型现算的。让这里落到末尾的 RebuildPlaybackSnapshot()
    // 会在播放中每变一次拍号就做一次全量重建，直接把声音掐断（硬约束 #4）。
    // （这两个 Identifier 定义在 ProjectModelInternal.h，AudioEngine.cpp 没包含那个头，
    //   沿用本文件 bpm 分支的写法用字面量，避免为了两个名字多拉一层内部头。）
    if (property == juce::Identifier ("timeSigNum")
        || property == juce::Identifier ("timeSigDen"))
    {
        // 第 141 轮：0 拍那段的拍号也在地图里，换了要重新发布（同样不重建快照）。
        PublishTempoMap();
        return;
    }

    //--------------------------------------------------------------------------
    // 第 147 轮：用户循环选区（根属性）→ 写引擎的循环区间原子量。
    // 只写几个原子量，绝不重建播放快照 —— 拖选区边缘会连续触发这条路径。
    // 三个属性各触发一次回调，SyncUserLoopRegionFromModel 幂等，多调无副作用。
    //--------------------------------------------------------------------------
    if (treeWhosePropertyHasChanged.getType() == juce::Identifier ("Project")
        && (property == juce::Identifier ("loopRegionEnabled")
            || property == juce::Identifier ("loopRegionStart")
            || property == juce::Identifier ("loopRegionEnd")))
    {
        SyncUserLoopRegionFromModel();
        return;
    }

    // 第 147 轮：结构标记的属性变化（改名/改色/移动）与播放结构无关，忽略。
    if (treeWhosePropertyHasChanged.getType() == juce::Identifier ("Marker"))
        return;

    // 第 35 轮：录音预备（armed）与**播放**毫无关系 —— 它只是"开录音时录到哪一轨"
    // 的开关。旧实现让它一路走到下面的 RebuildPlaybackSnapshot()（重活：重建片段/
    // 音符快照、重绑处理器），于是"点一下 ●"会在按钮自己的回调里同步做一次全量快照重建，
    // 既卡又给了 UI 侧"回调中重建行"更大的时间窗。直接忽略，立刻返回。
    if (property == kPropTrackArmed)
        return;

    // 第 113 轮：鼓机模式只是"打开哪个编辑器"的 UI 属性，跟播放结构毫无关系。
    // 落到末尾会 RebuildPlaybackSnapshot() —— 点一次右键菜单就把正在响的音符掐断。
    if (property == juce::Identifier ("drumMode")
        || property == juce::Identifier ("drumPitch"))
        return;

    //==========================================================================
    // 第 40 轮（用户反馈"调其它旋钮时声音在音符开始时瞬间消失 / Decay 极短"）：
    // 音量 / 声像**与播放结构无关** —— 它们只是 DSP 上的一对增益。
    // 旧实现让它们一路走到下面的 RebuildPlaybackSnapshot()（重建音符/片段快照、
    // 清空并逐条重解析自动化快照），于是**拖推子的每一个鼠标事件**都做一次全量重建；
    // 音频线程取 _snapshot_lock 被挡住 -> 正在响的音符被掐断（听感"音头一响就没了"）。
    // 这也正好解释为什么"调 pitch 是丝滑的"：pitch 不写模型，不走这条重建路径。
    //
    // 现在只刷新推子参数（轻量：只写原子量），不重建快照。
    //==========================================================================
    //==========================================================================
    // 第 122 轮（用户："音符声像改完还是要改一下音量才能生效"）：
    // 真因 —— `kPropNotePan` 和 `kPropTrackPan` **都是 "pan" 这个 Identifier**！
    // 于是改音符声像时命中了这个"轨道推子"早退分支，只刷了轨道增益，
    // 没有重建音符快照；再改一下力度/音量（不同属性名）才走到末尾重建，
    // 声像看起来才"跟着生效"。
    // 现在按**节点类型**区分：只有轨道节点的 pan/volume 才走轻量路径，
    // 音符节点（Note）的 pan 必须落到末尾的 RebuildPlaybackSnapshot。
    //==========================================================================
    if ((property == kPropTrackVolume || property == kPropTrackPan)
        && treeWhosePropertyHasChanged.getType() == kTypeTrack)
    {
        RefreshAllTrackOutParams();
        return;
    }

    //==========================================================================
    // 第 103 轮（用户"pattern 内 M/S 点亮/熄灭会卡顿一下"）：
    // 静音/独奏只改**可听性**（UpdateTrackOutParams 把 IsTrackAudible 算成
    // out processor 增益，主轨与 pattern 内嵌套轨都覆盖）—— 不改播放结构。
    // 旧路径：pattern 内 M/S 落到 IsInsidePatternData → SyncAllPatternTrackGraphs()
    // （同步全部 pattern 轨整条节点图）+ type==kTypeTrack → RebuildPlaybackSnapshot()
    // （全量快照重建）—— 点一下 M/S 做两件全量重活 = 卡顿。
    // 与第 40 轮 volume/pan 同理：只刷增益原子量，立刻返回。
    //==========================================================================
    if (property == kPropTrackMuted || property == kPropTrackSoloed)
    {
        RefreshAllTrackOutParams();
        return;
    }

    //==========================================================================
    // 第 103 轮 c：pattern 轨道关联组（patternGroupId）—— 建组时模型会先往组图里
    // 插一个 Fader（两个旋钮的落点）再写这个属性；这里要把**整条组图**重新同步
    // 给引擎，否则引擎里的组图还是"输入 -> 输出"，旋钮永远解析不到目标。
    //==========================================================================
    //==========================================================================
    // 第 103 轮 g：自动化轨"影响参数"开关 —— 重建播放快照即可（收集时按该
    // 属性过滤），打开/关闭立刻生效。
    //==========================================================================
    if (property == kPropAutoEnabled)
    {
        RebuildPlaybackSnapshot();
        return;
    }

    if (property == juce::Identifier ("patternGroupId"))
    {
        const int group_id = (int) treeWhosePropertyHasChanged.getProperty (property, 0);
        if (group_id > 0 && _model.IsGroup (group_id))
        {
            SyncTrackToMixGraph (group_id);
            RefreshAllTrackOutParams();
        }
        return;
    }

    //==========================================================================
    // 第 106 轮（用户："在 pattern 里拖动片段有点卡"）：
    // 片段**位置 / 长度 / 淡变**在拖拽时每个鼠标事件都会写一次模型，它们只影响
    // 调度用的快照（下面是 RebuildPlaybackSnapshot），**与节点图无关**。
    // 旧实现还会顺带 SyncAllPatternTrackGraphs()（重建全部 pattern 轨的整条图）——
    // 拖一下要做 N 次全量图重建 = 卡顿。这里排除掉这三个属性。
    //==========================================================================
    const bool clip_geometry_only =
        property == juce::Identifier ("startBeat")
        || property == juce::Identifier ("lengthBeats")
        || property == juce::Identifier ("fadeInBeats")
        || property == juce::Identifier ("fadeOutBeats");

    // pattern 内部音符/片段属性变化：同步嵌套轨道混音图（音符增删改、
    // 推子/路由目标属性变化都走这里；第 10 轮；M/S 已在上面早退）。
    // 第 123 轮：音符的力度/声像/表情只是演奏参数，不需要同步整张节点图
    //（那一路径会重建 pattern 轨混音图，同样会掐断正在响的音）。
    const bool note_param_only =
        treeWhosePropertyHasChanged.getType() == juce::Identifier ("Note")
        && (property == juce::Identifier ("velocity")
            || property == juce::Identifier ("pan")
            || property == juce::Identifier ("expression"));
    if (! clip_geometry_only && ! note_param_only
        && IsInsidePatternData (treeWhosePropertyHasChanged))
        SyncAllPatternTrackGraphs();

    const auto type = treeWhosePropertyHasChanged.getType();
    if (type == kTypeTrack || type == kTypeClip || type == juce::Identifier ("Note")
        || type == juce::Identifier ("Point"))   // 自动化关键点（第 9 轮 P2-6）
    {
        // 焦点模式（Pattern/Segment）：片段移动/改长/改循环长度时实时刷新循环区间，
        // 播放中移动/改长片段不会错位。
        if (type == kTypeClip)
            RefreshFocusLoopBounds (treeWhosePropertyHasChanged);

        RebuildPlaybackSnapshot();
        RefreshAllTrackOutParams();
        // 第 120 轮（用户："完成音符更改后要改另一个参数才生效"）：
        // 旧实现刻意**不**给音符编辑 bump layout 版本，理由是"音符编辑不影响
        // 正在进行的播放"。实际后果是：播放中改音符（音高/长度/位置）时，
        // 音频线程的"已在响"表与调度基准都不动，新值要等到别的属性碰一次
        // 才会被采纳 —— 这正是用户描述的现象。
        // 现在音符/自动化点编辑也 bump（= 下一块先 flush 再按新快照重排）。
        // 第 123 轮：只有**结构变化**才 flush 正在响的音符；
        // 改力度/声像/表情时快照已经重建（能生效），但绝不能掐断发声。
        const bool note_structural =
            property == juce::Identifier ("startBeat")
            || property == juce::Identifier ("lengthBeats")
            || property == juce::Identifier ("pitch")
            || property == juce::Identifier ("oneShot");
        if (type != juce::Identifier ("Point")
            && (type != juce::Identifier ("Note") || note_structural))
            _layout_version.fetch_add (1, std::memory_order_relaxed);
    }
}

void AudioEngine::SyncUserLoopRegionFromModel() noexcept
{
    // 第 147 轮：用户循环选区的唯一引擎写入方。模型没有选区 → 恢复默认（清空
    // _loop_region_*）；焦点循环（_user_loop_*，PlayPattern/PlaySegment 隐式）
    // 不经过这里，共存逻辑见 AdvancePlayhead 的消费顺序。
    if (_model.HasUserLoopRegion())
    {
        const auto region = _model.GetUserLoopRegion();
        SetLoopRegion (region.first, region.second);
    }
    else
    {
        ClearLoopRegion();
    }
}

//==============================================================================
// 第 148 轮：音频片段跟随工程 BPM —— BPM 变化的防抖重伸缩（仅消息线程）。
//
// 触发链路：根属性 bpm 变化（valueTreePropertyChanged）→ MarkTempoFollowStretchDirty
// → 置脏 + 100ms 单发定时器 → timerCallback 重跑 RebuildPlaybackSnapshot。
// 重建按新 BPM 重算全部跟随片段的有效伸缩率（ComputeClipEffectiveStretchRatio），
// 末尾 ApplyStretchToSnapshots 复用 _stretched_clips 缓存（按 源buffer + ratio 命中）
// —— 只有比率真的变了的片段才付 WSOLA 成本。
//
// 为什么不直接只重跑 ApplyStretchToSnapshots：快照里的 stretch_ratio 是**构建期**
// 算好的旧 BPM 值，且已伸缩片段的 ratio 被置回 1.0（buffer 已是伸缩后的）——
// 不重建快照就没有新比率可算。全量重建在播放中是既有路径（片段编辑也走它），
// 不 bump layout version，不会 flush 正在响的音符。
//==============================================================================
void AudioEngine::MarkTempoFollowStretchDirty()
{
    // 拖 BPM 滑杆会连续触发（每秒几十次）：置脏 + startTimer(100) 重置计时，
    // 停止拖动 100ms 后才真正做一次全量重伸缩（一段 30s 立体声的 WSOLA 是
    // 几十毫秒级 CPU，不能逐鼠标事件跑）。
    _tempo_stretch_dirty.store (true, std::memory_order_relaxed);
    startTimer (100);
}

void AudioEngine::timerCallback()
{
    if (! _tempo_stretch_dirty.exchange (false, std::memory_order_relaxed))
    {
        stopTimer();
        return;
    }
    // 防抖窗口内又有新的 BPM 变化：exchange 已清脏、重建会读到最新 BPM，
    // 一次覆盖即可；若重建期间又来新值，bpm 分支会再次置脏（定时器仍在跑）。
    //
    // 第 150 轮：先刷新 none（不变速）片段的长度 —— s = v x t，拍轴下 BPM 变快
    // 它必须变长（音头不动）。刷新会写模型，所以必须放在重建之前。
    RefreshUnstretchedClipLengths();
    RebuildPlaybackSnapshot();
    RefreshAllTrackOutParams();
}

//==============================================================================
// 第 150 轮（用户定稿）：none（不变速）片段长度刷新。
//
// 拍轴下每拍像素恒定，播放头像素速度 v = 每拍像素 x BPM/60 —— BPM 变快，
// 不变速片段（t 不动）的屏幕长度 s = v x t 必须变长，也就是**占的拍数变多**。
// 换算到模型：lengthBeats = 音频秒数 x 本地BPM / 60，起始拍（音头）不动。
//
// 只处理已解码的片段（_decoded_clips + _clip_sample_rates 都在）；
// 未解码的跳过 —— 宁可长度暂时不动，也不拿估计值去改工程数据。
// 只在根 BPM 变化的防抖定时器里调用（消息线程），自动化渐变不会每块写模型。
//==============================================================================
void AudioEngine::RefreshUnstretchedClipLengths()
{
    bool expected = false;
    if (! _refreshing_lengths.compare_exchange_strong (expected, true))
        return;

    const auto tracks = _model.GetState().getChildWithName (kNodeTracks);
    for (const auto& track : tracks)
    {
        const auto clips = track.getChildWithName (kNodeClips);
        for (const auto& clip : clips)
        {
            const int clip_id = (int) clip.getProperty (kPropClipId);
            if (clip_id <= 0)
                continue;
            if (_model.GetClipAudioMode (clip_id) != "none")
                continue;

            const auto buf_it = _decoded_clips.find (clip_id);
            const auto rate_it = _clip_sample_rates.find (clip_id);
            if (buf_it == _decoded_clips.end() || buf_it->second == nullptr
                || rate_it == _clip_sample_rates.end())
                continue;

            const double seconds = (double) buf_it->second->getNumSamples()
                                   / juce::jmax (1.0, rate_it->second);
            if (! (seconds > 0.0))
                continue;

            const double start_beat = (double) clip.getProperty (kPropClipStartBeat, 0.0);
            // 第 157 轮：片段中途 BPM 也会变（自动化），不能用起点 BPM 乘一下。
            // 用积分曲线反解"经过 audioSeconds 后落在哪一拍"，这才是 none 片段
            // 在秒轴/拍轴都正确的拍长。
            const auto& curve = _model.GetTempoCurve();
            const double start_seconds = curve.SecondsAt (start_beat);
            const double new_length = juce::jmax (0.01,
                curve.BeatAtSeconds (start_seconds + seconds) - start_beat);
            const double old_length = (double) clip.getProperty (kPropClipLengthBeats, 0.0);

            if (std::abs (new_length - old_length) > 1.0e-4)
                _model.SetClipLengthBeats (clip_id, new_length, false);
        }
    }

    _refreshing_lengths.store (false);
}

} // namespace august
