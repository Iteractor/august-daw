#pragma once

#include <JuceHeader.h>
#include "Model/ProjectModel.h"
#include "Mix/MixEngine.h"
#include "AudioFilePreview.h"
#include "AudioEngineLoudness.h"
#include "AppSettings.h"
#include "BuildFeatures.h"

namespace august {

//==============================================================================
// 自动化曲线的"身份键"：`(节点 ID << 32) | 参数下标`（第 50 轮引入，第 52 轮改为
// 头文件内共享）。音频线程拿它跟"用户正在拖哪个参数"只比一个 int64 ——
// 不加锁、不解析字符串、不访问模型，符合音频线程硬约束。
//
// ⚠️ 解包时必须 `(int) (key >> 32)`：写成 `(int) (juce::uint64) key >> 32`
// 会因运算符优先级让 node 恒为 0（第 47 轮踩过同款）。
//==============================================================================
inline juce::int64 PackNodeParamKey (MixNodeID node, int param_index) noexcept
{
    return ((juce::int64) (juce::uint32) node << 32) | (juce::uint32) param_index;
}

//==============================================================================
// 音频引擎：管理 AudioDeviceManager 与音频回调。
// 第 3 轮起：全局混音图（MixEngine）是唯一播放路径——
//   AudioIn 节点 = 轨道片段源（TrackSourceProcessor，播放头/快照注入），
//   MidiIn 节点 = 轨道 MIDI 源（音符调度投递），
//   PluginFX/PluginInstrument = VST3 或内置乐器，TrackAudioOut 内部 gain/pan。
// 设备跟随系统：系统默认设备变化时自动切换。
class AudioEngine final : private juce::AudioIODeviceCallback,
                          private juce::ValueTree::Listener,
                          private juce::ChangeListener,
                          private juce::MidiInputCallback,
                          private juce::Timer    // 第 148 轮：BPM 跟随重伸缩的防抖定时器（消息线程）
{
public:
    AudioEngine(ProjectModel& model);
    ~AudioEngine() override;

    // 打开默认音频设备；失败时不崩溃，仅记录错误并继续运行。
    void InitializeDevice();

    bool IsDeviceOpen() const noexcept { return _device_open; }
    juce::String GetLastDeviceError() const noexcept { return _last_device_error; }

    void SetPlaying(bool playing) noexcept;
    bool IsPlaying() const noexcept { return _playing; }

    // UI 线程调用：跳转播放头到指定拍（时间标尺点击）。
    //
    // 第 51 轮（用户报告"播放时跳转时间会导致 MIDI 音符没有正确的结束"）：
    // 跳转必须顺带**请求一次"在响音符清场"**。原因：一个音符的 NoteOff 只在播放头
    // 走到它的结束拍时才发出；一旦跳到"结束点之前"（典型是往回跳），那个音就会一直
    // 挂到它**原来的**结束拍才收 —— 听感就是长鸣，而且跳过去那段该响的音符因为
    // "已经在响"被跳过、再也起不来。
    // 置位后由音频线程在下一块统一收尾（见 ScheduleMidiForBlock 的 flush_notes）。
    void SetPlayheadBeats (double beats) noexcept
    {
        _playhead_beats.store (juce::jmax (0.0, beats));
        _playhead_seek_pending.store (true, std::memory_order_relaxed);
        _model.SetPlayheadBeats (GetPlayheadBeats());
    }

    // 供 TransportBar / UI 读取播放头（拍）。
    double GetPlayheadBeats() const noexcept { return _playhead_beats.load(); }

    // 第 47 轮（用户要求"在插件里动一下推子就进最近队列"）：
    // 插件参数被改动（可能来自**音频线程**）时只往原子量里塞一个"最近被改的参数"，
    // 消息线程定时取走并登记进"最近更改"——回调里绝不碰模型/UI。
    void NotifyPluginParamEdited (MixNodeID node, int param_index) noexcept;
    bool TakePendingPluginParamEdit (int& node, int& param_index) noexcept;

    // 诊断：设备重开次数（用于检测重开风暴）。
    int GetDeviceReopenCount() const noexcept { return _device_reopen_count; }

    // 最近一次回调混音输出峰值（0 = 静音），供诊断测试使用。
    float GetLastMixPeak() const noexcept { return _last_mix_peak.load(); }

    // 第 110 轮：加载工程后把引擎的渲染 BPM 对齐到模型（加载期属性监听早退，
    // 不调用它的话 SyncModelFromEngine 会把上一份工程的旧 BPM 写回模型）。
    void ResetRenderTempoFromModel();

    // 第 110 轮：三频段能量（0..1，音频线程一次原子写）。供氛围灯选"看哪个频段"。
    float GetBandLevel (int band) const noexcept;

    // 第 64 轮（MCP 单轨电平）：某条轨道**最近一块**的输出峰值（0 = 静音/无该轨）。
    // 消息线程调用；数据由该轨的 TrackAudioOut 处理器在音频线程写入（一次原子 store）。
    float GetTrackPeak (int track_id) const noexcept { return _mix_engine.GetTrackPeak (track_id); }

    // 第 94 轮（频谱按轨着色）：取某轨最近输出样本（单声道、按时间顺序）。
    int GetTrackWaveform (int track_id, float* dest, int num_samples) const noexcept
    {
        return _mix_engine.GetTrackWaveform (track_id, dest, num_samples);
    }

    // 诊断：最近一次回调实际混音的片段数。
    int GetLastMixedClipCount() const noexcept { return _last_mixed_clip_count.load(); }

    // 解码音频文件到内存（UI 线程调用，可在回调中使用）。
    // 成功返回片段长度（秒），失败返回 -1。
    double LoadAudioClip (int clip_id, const juce::String& file_path);
    // 最近一次 LoadAudioClip 失败的原因（成功时为空）。
    juce::String GetLastLoadError() const noexcept { return _last_load_error; }
    void UnloadAudioClip (int clip_id);
    void UnloadAllClips();

    //==========================================================================
    // 第 54 轮（音频片段编辑器）：解码数据的读取/替换入口。
    //
    // 【为什么必须"取副本 + 提交副本"】
    //   `_decoded_clips` 里那份 buffer 会被快照（`shared_ptr`）共享给音频线程读。
    //   编辑器要破坏式改样本，所以**绝不能原地改正在被播放的那一份** ——
    //   流程固定为：GetDecodedClipBufferCopy() 拿到**自己的副本** → 在副本上做处理
    //   → CommitDecodedClip() 换成新 buffer + 重建快照。
    //==========================================================================
    std::shared_ptr<juce::AudioBuffer<float>> GetDecodedClipBufferCopy (int clip_id) const;
    // 采样率（没有该片段返回 0）。
    double GetDecodedClipSampleRate (int clip_id) const noexcept;
    // 用新的 buffer 替换该片段的解码数据；会重建快照让改动立刻可听。
    // buffer 为空 / 片段不存在 → 返回 false（不改动）。
    bool CommitDecodedClip (int clip_id, std::shared_ptr<juce::AudioBuffer<float>> buffer);

    //==============================================================================
    // 第 81 轮（用户："让在主轨道也显示音频轨道上音频片段的波形"）：
    // 片段波形的**峰值包络**（约 2048 列，min/max 交错，值域 -1..1）。
    // 在解码 / 提交数据时就顺手算好并缓存 —— 时间线每帧只做一次查表，
    // 绝不会为了画波形去深拷贝整段音频（那是几十 MB 的记忆体拷贝）。
    // 没有解码数据（还没加载完）→ 返回 nullptr。
    // ★ 缺缓存时会**惰性补算一次**（锁外计算）—— 给"绕过 LoadAudioClip 直接塞缓冲"的
    //   测试钩子兜底，避免它们画不出波形还以为波形功能坏了。
    std::shared_ptr<const std::vector<float>> GetClipPeaks (int clip_id);
    // 该片段解码缓冲的采样总数（0 = 没有数据）。时间线画波形时用来算"源位置"。
    double GetDecodedClipSampleLength (int clip_id) const noexcept;

    //==========================================================================
    // 第 103 轮 d（用户："切割音频片段…切开后面和波形就有点对不上"）：
    // 切分出来的**新片段 id** 在引擎里没有任何解码数据（_decoded_clips 按 clip_id
    // 存），于是右半段既没波形也不出声。这里把源片段的解码缓冲/采样率/峰值包络
    // **共享**给新 id（shared_ptr，不复制采样），再重建一次快照。
    //==========================================================================
    bool CopyDecodedClipForSplit (int from_clip_id, int to_clip_id);

    //==============================================================================
    // 乐器轨插件管理（接入节点图：乐器轨 PluginInstrument 节点）
    // 在乐器轨上加载插件：成功返回空字符串，失败返回错误信息。
    juce::String LoadPluginToTrack (int track_id, const juce::PluginDescription& description);
    juce::String LoadPluginToTrack (int track_id, const juce::File& plugin_file);
    void UnloadPluginFromTrack (int track_id);

    // 节点级插件管理（节点图编辑器用）：把 VST3 插件加载到指定插件节点（FX/乐器）。
    juce::String LoadPluginToNode (int track_id, MixNodeID node_id, const juce::File& plugin_file);
    // 第 78 轮（用户报"换一个带第二输入的插件试试"，结果装上去的不是那个插件）：
    // 一个 .vst3 包里可能有**几百个**插件（lsp-plugins 是 198 个），
    // 以前只按文件路径加载，取的是包里**第一个**类型 —— 用户在插件库里点的是
    // "Sidechain Compressor Stereo"，装进去的却是 "A/B Tester x2 Mono"，
    // 甚至因为"包里含乐器"被误判成乐器节点而加载失败。
    // 带名字的这两个重载按**名字**在包里挑（找不到才退回第一个）。
    juce::String LoadPluginToNode (int track_id, MixNodeID node_id, const juce::File& plugin_file,
                                   const juce::String& preferred_plugin_name);
    // 第 22 轮（用户要求"直接把 .vst3 拖进节点图"）：判断该插件文件是乐器还是效果器，
    // 由它决定新建节点的类型。判据与 LoadPluginToNode 用的是同一个 VST3 格式实例，
    // 因此不会出现"拖进来建错节点类型导致加载失败"。
    // 扫描不出描述时按效果器处理（FX 节点对输入/输出的校验更宽松）。
    bool IsPluginFileInstrument (const juce::File& plugin_file) const;
    // 同上：按名字判定"包里的这个插件"是不是乐器（不是"包里有乐器"）。
    bool IsPluginFileInstrument (const juce::File& plugin_file,
                                 const juce::String& preferred_plugin_name) const;
    // 卸载节点插件：乐器节点恢复内置乐器；效果器节点被移除。
    void UnloadPluginFromNode (int track_id, MixNodeID node_id);

    // 第 139 轮（用户："尝试『重新载入插件状态』只会把插件变成 August Instrument"）：
    // 把工程里保存的音色**重新灌进当前已有的插件实例**，不卸载、不重建节点。
    // 旧实现走 `UnloadPluginFromNode` —— 那个函数对乐器节点的语义就是"恢复内置乐器"，
    // 于是点一次重载 = 插件被换成 August Instrument，工程里的音色彻底丢掉。
    // 返回空串 = 成功；否则是给用户看的一句话原因。
    juce::String ReloadPluginStateForNode (int track_id, MixNodeID node_id);

    // 第 161 轮（P0-4）：清除"实例化卡死"的拉黑记录（节点右键里的"允许重新尝试加载"）。
    // 只动设置里的跳过名单，不碰模型；调完由调用方 SyncTrackToMixGraph 真正重试。
    bool ClearPluginCreateSkip (const juce::String& name, int uid);

    // 测试音符：发送 NoteOn（后续自动 NoteOff），验证 MIDI 能触发插件。
    void TriggerTestNote (int track_id, int note_number, float velocity);
    void StopTestNote (int track_id);

    // 第 176 轮（节点图调参提示）：某轨当前是否可听（未被静音/未被其他轨独奏排除）。
    bool IsTrackCurrentlyAudible (int track_id) const noexcept;

    // 预览音符（钢琴窗放置音符时试听）：不依赖播放状态，松开即停。
    // 第 126 轮（用户："在鼓机上放置音符也要有试听"）：
    // 直接播一次该片段的**解码缓冲**（不做文件 I/O、不重新解码）。音频鼓机没有
    // 乐器可收 MIDI，只能走这条路；MIDI 鼓机仍用 PreviewNoteOn。
    void PreviewDrumCell (int clip_id);

    void PreviewNoteOn (int track_id, int note_number, float velocity);
    void PreviewNoteOff (int track_id, int note_number);
    // 第 140 轮（用户："有的插件死活找不到，它明明就在那里"）：
    // 预览音一次性全收（窗口最小化 / 退到后台时调用）。
    void ReleaseAllPreviewNotes();

    // 探针专用：直接走一次插件实例化（含"UID 变了按名字回退"的逻辑）。
    // 生产代码不走这里 —— 正常路径永远是从节点图的插件信息进来。
    std::unique_ptr<juce::AudioProcessor> DebugCreatePluginForProbe (
        const MixNodePluginInfo& info, juce::String& error);

    //==============================================================================
    // 播放模式（第 7 轮）：窗口播放按钮按当前模式启动播放。
    //   Pattern：只循环播放当前选中的那一个 Pattern（专注创作单个 loop）；
    //   Song：按播放列表顺序从头到尾播放整首歌曲（播完停止）；
    //   Segment：只循环预览某个片段（钢琴窗内的音符/音频）。
    enum class PlayMode : int
    {
        kPattern = 0,
        kSong,
        kSegment
    };

    void SetPlayMode (PlayMode mode) noexcept { _play_mode.store ((int) mode); }
    PlayMode GetPlayMode() const noexcept { return (PlayMode) _play_mode.load(); }
    // 第 92 轮（探针用）："听全部"要求整曲循环 —— 断言 _stop_at_end 为 false。
    bool TestIsStopAtEnd() const noexcept { return _stop_at_end.load (std::memory_order_relaxed); }
    // 第 99 轮（频谱过滤用）：该轨输出是否最终汇入 master bus（含组轨）。
    bool DoesTrackReachMasterBus (int track_id) const { return _mix_engine.IsTrackReachingMasterBus (track_id); }
    // 第 97 轮探针用：听全部的"片段循环"范围与 focus 状态。
    bool TestIsUserLoopEnabled() const noexcept
    { return _user_loop_enabled.load (std::memory_order_relaxed); }
    double TestGetUserLoopStart() const noexcept
    { return _user_loop_start.load (std::memory_order_relaxed); }
    double TestGetUserLoopLength() const noexcept
    { return _user_loop_length.load (std::memory_order_relaxed); }
    int TestGetFocusClipId() const noexcept
    { return _focus_clip_id.load (std::memory_order_relaxed); }
    int TestGetClipLoopClipId() const noexcept
    { return _clip_loop_clip_id.load (std::memory_order_relaxed); }
    bool TestIsPlayingNow() const noexcept { return _playing.load (std::memory_order_relaxed); }
    // 第 141 轮探针：本块真正生效的速度（标记 / 自动化 / 0 拍 三者合流后的结果）。
    double TestGetBlockTempoBpm() const noexcept
    {
        return _render_bpm.load (std::memory_order_relaxed);
    }

    // 按当前播放模式开始播放（pattern/segment 从片段起点循环；song 从头播放到结尾）。
    // 播放中再次调用等同停止（toggle 语义由调用方组合 IsPlaying 处理）。
    void PlayPattern (int track_id, int clip_id);
    void PlaySegment (int track_id, int clip_id);
    // 第 92 轮：`loop_whole_song` = 钢琴窗"听全部"用 —— 整曲循环播放
    //（默认 false 时保持原语义：播到末尾停，除非有循环区间）。
    void PlaySong (bool loop_whole_song = false);
    // 第 97 轮（用户第 6 项）：钢琴窗「听全部」—— 所有轨道都出声，但回绕范围
    // 仍是当前编辑的那个片段（focus=0 不过滤轨道，_user_loop_* 走片段长度）。
    void PlaySongWithClipLoop (int clip_id);
    // 清除焦点模式（Pattern/Segment 的循环区与焦点片段；主界面空格 = 整曲语义用）。
    void ClearFocusMode() noexcept;

    //==========================================================================
    // 循环区间（第 19 轮，用户问题 9）：时间线标尺上拖出的两个标记（循环头/循环尾）。
    //
    // 与 Pattern/Segment 的"焦点循环"是**两套东西**，刻意分开：
    //   - 焦点循环（_user_loop_*）：由 PlayPattern/PlaySegment 隐式产生，
    //     只播一个片段的内容，停止播放即清除；
    //   - 循环区间（本组 API）：编曲期的常驻循环，跨轨道、按整曲语义播放，
    //     只有用户显式清除才消失，且**停止/重新开始播放后依然有效**。
    //
    // 语义约定：
    //   - 两个标记重合（start == end）或未设置 = 全曲播放（不循环）；
    //   - 播放头不在区间内时，按播放键会先跳到循环头；
    //   - 区间内播放到达循环尾即回绕到循环头（不会触发 Song 的"播完停止"）。
    void SetLoopRegion (double start_beat, double end_beat) noexcept;
    void ClearLoopRegion() noexcept;
    bool IsLoopRegionEnabled() const noexcept
    {
        return _loop_region_enabled.load (std::memory_order_relaxed);
    }
    double GetLoopRegionStart() const noexcept
    {
        return _loop_region_start.load (std::memory_order_relaxed);
    }
    double GetLoopRegionEnd() const noexcept
    {
        return _loop_region_end.load (std::memory_order_relaxed);
    }
    // 自动循环长度（用户问题 9：双击小节召唤两个标记）：
    // 从工程内容推断"一个小节"的拍数，返回 bars 个小节的长度。
    // 推断规则：取全部音符/片段起点的最小正间隔（= 内容的最小律动单位），
    // 再按其整倍数关系找出最可能的"小节"（退化为 4 拍）。
    double GuessBarLengthBeats() const noexcept;

    //==============================================================================
    // 试听（第 4 轮）：只播放目前打开的片段（pattern / 钢琴窗空格触发）。
    // 全局同一时刻只允许一个试听；开始新试听会替换旧的。
    void StartAudition (int track_id, int clip_id);
    void StopAudition();
    // 切换试听状态：当前无试听则开始，正在试听同一片段则停止。
    bool ToggleAudition (int track_id, int clip_id);
    bool IsAuditioning() const noexcept { return _audition_active.load(); }
    int GetAuditionTrackId() const noexcept { return _audition_track_id.load(); }
    int GetAuditionClipId() const noexcept { return _audition_clip_id.load(); }

    //==============================================================================
    // 第 71 轮（用户："给文件加上搜索和试听功能（点击一个文件自动播放）"）：
    // **文件浏览器试听**。与上面的"片段试听"是两条独立通道：
    //   · 片段试听 = 走工程图（轨道乐器/FX）；
    //   · 文件试听 = 直接解码进内存、叠加到主输出（不碰模型、不碰走带）。
    // 消息线程 Start/Stop，音频线程只读（见 AudioFilePreview）。
    AudioFilePreview& GetFilePreview() noexcept { return _file_preview; }

    // 把当前各插件实例的最新参数状态捕获到模型（保存工程前调用）。
    void CapturePluginStatesToModel();

    // 第 18 轮（崩溃修复）：把引擎的播放头/播放状态**在消息线程**同步回模型。
    // 音频线程只写原子量；由 MainComponent 的 UI 定时器以 ~60Hz 调用本函数。
    // 这样 ProjectModel 的 ValueTree 永远只被消息线程写——这是修掉
    // "播放中做任何编辑都崩溃"的关键约定（见本文件内注释）。
    void SyncModelFromEngine();

    //==========================================================================
    // 第 20 轮（用户问题 6）：**资源重操作后"失去所有声音"的自愈**。
    //
    // 现象：加载大工程、在 SF2 采样器里加载 2G 音色库并频繁切换音色、在较大工程里
    // 大量连续操作之后，表象上是"整机突然没声音了"——界面还在动、播放头还在走，
    // 但输出恒为静音。
    //
    // 根因是**音频路径被打死**的两类情况（都与"重操作"直接相关）：
    //   ① 音频回调在重操作期间超时/被打断，音频设备（WASAPI 共享模式尤其明显）
    //      直接停止回调——此后播放头不再推进、图不再渲染，听起来就是"全哑了"。
    //      旧实现只在 audioDeviceError/系统默认设备变化时才重开设备，
    //      "设备自己停了但没报错"这条路径**没有任何人管**；
    //   ② 某个第三方插件在回调里崩溃，SEH 兜底把那一块静音（宿主不死），
    //      但处理器内部状态已经坏了 —— 之后每块继续崩溃 = 持续性静音。
    //      旧实现对此只有计数，没有任何恢复动作。
    //
    // 本函数由消息线程（MainComponent 的 60Hz 定时器）周期调用，做两件事：
    //   · 回调看门狗：设备处于打开状态却在播放时长时间没有任何回调 → 重开设备；
    //   · 静音看门狗：播放头持续前进 + 输出持续静音 + 有可发声音符
    //     → 重建整张混音图、复位全部音频线程状态，并按需重开设备。
    // 恢复动作只在**消息线程**执行，绝不在音频线程做图操作。
    void PollAudioHealth();

    // 诊断：累计"整块被 SEH 静音"的次数（大于 0 说明有插件在图里崩溃过）。
    int GetCallbackCrashBlockCount() const noexcept
    {
        return _callback_crash_blocks.load (std::memory_order_relaxed);
    }
    // 诊断：自愈恢复被触发的次数。
    int GetAudioPathRecoveryCount() const noexcept
    {
        return _audio_path_recoveries.load (std::memory_order_relaxed);
    }
    // 诊断：进入自愈前的连续静音块数 / 连续无回调毫秒数（>0 表示刚发生过）。
    int GetSilentBlockStreak() const noexcept
    {
        return _silent_block_streak.load (std::memory_order_relaxed);
    }
    juce::String GetLastRecoveryReason() const noexcept { return _last_recovery_reason; }
    // 测试钩子：直接触发一次音频路径恢复（验证自愈路径本身不崩、且能重新出声）。
    void TestForceAudioPathRecovery();

    // 离线渲染整个工程（循环区间一遍）到音频文件，按扩展名选择格式。
    // 返回空字符串表示成功，否则为错误信息。支持 wav/ogg；mp3 需额外编码器。
    juce::String RenderProjectToFile (const juce::File& file);
    // 第 162 轮（用户 #12）：把下一次离线渲染限制在
    // [start, end) 拍范围（用于"渲染到新轨" / bounce）。
    // end <= start 或 start < 0 = 关闭（恢复整曲渲染）。
    void SetRenderRangeBeats (double start, double end) noexcept;
    bool HasRenderRange() const noexcept
    {
        return _render_range_end > _render_range_start && _render_range_start >= 0.0;
    }

    //==========================================================================
    // 导出统计（第 23 轮）：把"导出到底发生了什么"变成用户能直接读到的数字。
    //
    // 起因：用户多次反馈"导出的 WAV 是刺耳噪声"，而只有拿到文件才能分析。
    // 现在每次导出都会把整段的峰值 / RMS / 削顶比例 / 直流 / MIDI 事件数记下来，
    // ① 写进 mix_engine.log（`export summary:` 行，便于事后定位）；
    // ② 由 MainComponent 在导出完成的对话框里直接显示，用户一眼就能看出
    //    "是过载了还是没声" —— 不必再靠听感描述猜。
    struct ExportStats
    {
        bool valid = false;             // 本次导出是否跑过（false = 无数据）
        double seconds = 0.0;           // 导出时长
        float peak = 0.0f;              // 全曲峰值（1.0 = 满幅）
        double rms = 0.0;               // 全曲 RMS（线性）
        double dc_offset = 0.0;         // 全曲直流
        double clipped_percent = 0.0;   // 贴在 ±1.0 的样本占比（%）
        int64 total_samples = 0;
        int64 midi_events = 0;          // 投递给插件的 MIDI 事件总数
        int sanitized_samples = 0;      // 被 NaN/Inf 净化掉的样本数
        // 第 146 轮：导出成品的响度指标（导出收尾时从写出的文件测一遍）。
        // valid=false 表示格式不支持回读（如本构建的 MP3）或测量失败。
        LoudnessResult loudness;
        // 第 174 轮：本次导出是否真的做了响度线性增益重写；以及实际施加的增益。
        // 界面只能按这两个值如实描述（不再因为"勾了开关"就写"已按 -14 LUFS"）。
        bool loudness_normalized = false;
        double loudness_gain_db = 0.0;
    };
    ExportStats GetLastExportStats() const noexcept { return _last_export_stats; }

    // 导出后是否"疑似严重问题"（供 UI 决定是否弹警告）。
    // 判据：削顶比例 > 1%，或 |直流| > 0.02，或整段峰值低于 -60dB（差不多是静音）。
    static bool ExportStatsLookBroken (const ExportStats& stats) noexcept;
    // 第 174 轮（测评报告 6.3）：真峰值越过 -0.1 dBTP 红线（母带安全提示，独立于"严重问题"）。
    static bool ExportStatsHasMasterRedline (const ExportStats& stats) noexcept;

    //==========================================================================
    // 第 146 轮（批次 2 · 交付管线）：分轨导出 / 响度标准化 / 冻结。
    //==========================================================================

    // 导出前设置"响度标准化目标"。0 = 关闭（默认）；非 0 时（流媒体目标通常是
    // **负数**，如 -14 LUFS）RenderProjectToFile 写完盘会回读整段、按差值做
    // **线性增益**重写（不做限幅，真峰值撞上限时以真峰值为准），并把最终
    // LUFS / 真峰值 / LRA 写进 ExportStats::loudness。
    // 第 174 轮：修掉旧条件写 `> 0` 导致 -14 这种负目标永远不生效（测评报告 6.2）。
    void SetExportLoudnessTarget (double target_lufs) noexcept
    {
        _export_loudness_target.store (std::isfinite (target_lufs) ? target_lufs : 0.0,
                                       std::memory_order_relaxed);
    }
    double GetExportLoudnessTarget() const noexcept
    {
        return _export_loudness_target.load (std::memory_order_relaxed);
    }

    // 分轨导出：`00_Master.wav`（整曲 + 主总线处理）+ 每条轨道一个 WAV
    //（只该轨有声、效果链照常、**不带**主总线处理）。全部复用 RenderProjectToFile
    // 的离线渲染骨架；只临时改引擎运行期状态（输出静音门/主限幅器），
    // **不改模型、不产生撤销记录**。
    // progress(done, total, label)：每导完一个文件回调一次（total = 轨道数 + 1）。
    juce::String RenderStemsToFolder (
        const juce::File& folder,
        std::function<void (int done, int total, const juce::String& label)> progress = {},
        juce::StringArray* out_files = nullptr);

    // 对已经写出的音频文件做响度标准化（只做线性增益；真峰值超上限时先保真峰值）。
    // 目前只支持 WAV（其它格式回读后重编码会二次损伤，直接返回提示）。
    juce::String NormalizeExportedFileToLufs (const juce::File& file,
                                              double target_lufs, double tp_ceiling);

    //--------------------------------------------------------------------------
    // 冻结（第一版语义，保守）：
    //   · 把该轨（乐器 + 插入效果，**推子前**）离线渲染成
    //     `<freeze_folder>/track_<id>_<bpm>_<sr>.wav`；
    //   · 轨道属性记 frozen / freeze_path / freeze_bpm / freeze_sr / freeze_hash
    //     （hash 对"节点图 + 插件 + 参数"取指纹，用于判断冻结后是否改过东西）；
    //   · 播放时该轨图内片段源置空、MIDI 不调度，改为直接播冻结 WAV
    //     （推子/声像/静音独奏仍生效；组路由/发送不参与 —— 见 .cpp 说明）。
    //--------------------------------------------------------------------------
    juce::String FreezeTrack (int track_id, const juce::File& freeze_folder);
    juce::String UnfreezeTrack (int track_id);
    bool IsTrackFrozen (int track_id) const;
    // 冻结之后该轨的节点图/插件/参数是否被改过（true = 轨道行显示 "❄?"）。
    bool IsFrozenTrackStale (int track_id) const;
    juce::File GetFrozenFilePath (int track_id) const;

    // 主输出波形捕获（顶栏波形窗口用）：拷贝最近一块输出。
    int GetMasterWaveform (float* out_left, float* out_right, int max_samples) const;
    double GetWaveformSampleRate() const noexcept { return _waveform_sample_rate; }

    // 获取乐器轨插件实例（UI 线程调用，非拥有指针；经该轨 PluginInstrument 节点）。
    juce::AudioProcessor* GetPlugin (int track_id) const noexcept;

    // 插件节点即将被移除（卸载插件/删除轨道）时通知：编辑器窗口必须先关闭，
    // 否则编辑器与插件实例的生命周期会错乱。
    std::function<void (int track_id)> OnPluginNodeRemoved;
    // 手动触发 OnPluginNodeRemoved（节点图编辑器删除插件节点前调用）。
    void NotifyPluginNodeRemoved (int track_id) noexcept
    {
        if (OnPluginNodeRemoved)
            OnPluginNodeRemoved (track_id);
    }

    //==============================================================================
    // 工程加载辅助（UI 线程调用）：
    // ReloadAudioClipsFromModel 从模型重新解码所有音频片段（含 pattern 嵌套片段，第 9 轮）；
    // ReloadPluginsFromModel 按模型插件信息重建乐器轨插件并恢复状态（失败保留轨道并警告）。
    void ClearLoadWarnings() noexcept { _load_warnings.clear(); }
    juce::StringArray GetLoadWarnings() const noexcept { return _load_warnings; }

    // 第 139 轮（用户："在未能成功加载的音频片段右上角标红色感叹号"）：
    // 解码失败的音频片段 id 清单。时间线上给这些片段画红色感叹号 ——
    // 否则用户只看到一段空白波形，不知道是文件丢了还是还没解码。
    bool IsAudioClipFailedToLoad (int clip_id) const noexcept
    {
        return _failed_audio_clip_ids.count (clip_id) != 0;
    }

    //==========================================================================
    // 第 138 轮：进入"实例化某个插件 / 恢复它的状态"之前回调一次。
    //
    // 这两个都是**不可打断的同步调用**，第三方插件可以永远不返回（实测
    // DSK SFz player 的 setStateInformation 就是，200 秒都没回来）。消息线程
    // 一旦进去，界面就冻在最后一帧 —— 唯一能做的是**进去之前**把插件名画到
    // 遮罩上并泵一次消息：用户至少知道"是哪个插件把程序弄死的"，
    // 而不是对着"第 4 / 5 步"发呆。
    //==========================================================================
    void SetPluginLoadDetailHook (std::function<void (const juce::String&)> hook)
    {
        _plugin_load_detail_hook = std::move (hook);
    }
    // 第 138 轮：安全模式（用户在上次卡死后选"本次不恢复任何插件音色"）。
    // 打开工程前设 true，加载结束由调用方复位。
    void SetSkipAllPluginStateRestore (bool skip) noexcept { _skip_all_plugin_state = skip; }
    // 第 137 轮（用户："给可能花长时间的打开工程加上真加载界面"）：
    // 解码也要报进度 —— 大工程里几十个音频片段一次性解码，界面会卡在 40% 一动不动，
    // 用户只能猜是不是死了。回调按**有文件路径的音频片段**计，消息线程执行；
    // 调用方可在回调里刷新遮罩并泵消息。
    void ReloadAudioClipsFromModel (std::function<void (int done, int total, const juce::String& label)> on_progress = {});
    // 第 87 轮：带进度回调的重载（加载大工程时给界面报"正在恢复插件 3/12"）。
    // 回调在**消息线程**执行；实现里会在每条轨道之间调用一次，调用方可借此刷新 UI。
    void ReloadPluginsFromModel (std::function<void (int done, int total, const juce::String& label)> on_progress = {});
    // 第 88 轮：插件恢复的 SEH 包装与"真正的实现"（见 .cpp 说明）。
    juce::String RestorePluginToTrackImpl (int track_id);
    juce::String _last_restore_error;
    // 加载完成后重建播放快照（Bug：纯 MIDI 工程加载后无音频片段解码，
    // 快照从未重建——音符静音。ReloadPluginsFromModel 末尾自动调用）。
    void RefreshPlaybackStateAfterLoad();
    // 第 147 轮：模型 HasUserLoopRegion → SetLoopRegion(start,end)；否则 ClearLoopRegion。
    // 只写原子量，消息线程调用；模型是用户选区的唯一事实来源，本函数是唯一写入方。
    void SyncUserLoopRegionFromModel() noexcept;
    // 工程加载期间抑制 valueTree 触发的引擎同步（Bug #9 加载顺序：先反序列化全部
    // 轨道与组，再重建连线矩阵，最后恢复发送量缓存；期间不允许增量同步破坏顺序）。
    // MainComponent 在 LoadFromFile 前后置位/复位。
    // 第 147 轮：复位（loading=false）时顺带把模型的用户循环选区同步进引擎 ——
    // 加载期间 valueTreePropertyChanged 对根属性早退，选区必须在收尾时补一次。
    void SetModelLoading (bool loading) noexcept
    {
        _model_loading = loading;
        if (! loading)
            SyncUserLoopRegionFromModel();
    }
    bool IsModelLoading() const noexcept { return _model_loading; }
    // 插件加载失败回调（UI 提示"插件丢失"用）。
    std::function<void (int track_id, const juce::String& error)> OnPluginLoadError;

    // 第 117 轮（用户："去除所有 VST2 相关内容"）：宿主只支持 VST3。

    //==========================================================================
    // 第 50 轮：插件文件的格式无关查找（第 117 轮起只剩 VST3）。
    //
    // 以前所有加载路径都硬绑 VST3 实例（`getFormat(_plugin_format_vst3_index)`），
    // 于是 .dll 的 VST2 插件根本扫不出描述。现在改成：按文件在所有已注册格式里
    // 试（VST3 优先，其次 VST2，最后兜底遍历），谁扫出描述就用谁。
    //==========================================================================
    // 扫出该文件里第一个插件描述；扫不到返回 false（调用方给明确错误，不静默失败）。
    bool ScanPluginFileForDescription (const juce::File& plugin_file,
                                       juce::PluginDescription& out_description,
                                       const juce::String& preferred_plugin_name = {}) const;
    // 按格式名（"VST3" / "VST" / …）找格式实例；找不到返回 nullptr。
    juce::AudioPluginFormat* FindPluginFormatByName (const juce::String& format_name) const;

    //==========================================================================
    // 第 51 轮：**节点参数的可绑定抽象**（轨道头旋钮 + MIDI 映射行共用一套）。
    //
    // 以前"列出某轨可绑的参数"这段逻辑只写在 MainComponent 的一个 lambda 里，
    // 只有轨道头旋钮能用；MIDI 映射行想做同样的事就得再抄一遍。抽到引擎后两处共用，
    // 值域统一**归一化 0..1**（与自动化 `plugin:` 曲线同量纲）。
    //==========================================================================
    struct BindableParamRef
    {
        int node_id = 0;
        int param_index = 0;
        juce::String name;      // 显示名："节点标题 · 参数名"
    };
    // 列出某轨所有可绑定参数（内置节点 + 第三方插件）。消息线程调用。
    std::vector<BindableParamRef> GetBindableNodeParams (int track_id) const;
    // 取节点参数的当前**归一化**值（0..1）；失败返回 false。
    bool GetNodeParamNormalized (int node_id, int param_index, double& value01) const;
    // 把**归一化**值写到节点参数（消息线程）。
    // 内置节点直写参数存储；第三方插件走 setValueNotifyingHost（部分插件只认通知）。
    bool SetNodeParamNormalized (int node_id, int param_index, double value01);

    //==========================================================================
    // 第 51 轮（用户要求）：MIDI 映射行的"检测最近改变"——
    // 最近被推动过的控制器列表（去重、最近在前、最多 8 条）。消息线程读。
    //==========================================================================
    struct RecentMidiControl { int channel = 0; int cc = 0; int value = 0; };
    juce::Array<RecentMidiControl> GetRecentMidiControls() const;

    //==========================================================================
    // 第 50 轮（用户要求"写入控制点时手动不应该被控制"）：**自动化遮挡（override）**。
    //
    // 场景：开着「● 写自动化」录制时手在拧旋钮，而自动化回放每一块都会把曲线值写回
    // 同一个参数 —— 手刚拧过去就被曲线拽回来（旋钮视觉上也在跳），根本拧不动。
    // DAW 的标准做法（Touch 模式）就是：**手摸着的那个控件，自动化让位**。
    //
    // 实现：消息线程把"当前被手动操作的自动化目标"解析成一个 int64 身份键存进原子量；
    // 音频线程 ApplyAutomationForBlock 里只比 `snap.key == override_key` 就跳过 ——
    // 不加锁、不解析字符串、不碰模型，符合音频线程硬约束。
    //==========================================================================
    // 传目标串（"track:<id>:volume" / "plugin:<track>:<node>:<param>"）开始遮挡；
    // 传空串 = 结束遮挡。目标串解析不出节点时自动降级为"不遮挡"（不误伤别的曲线）。
    void SetAutomationOverrideForTarget (const juce::String& target);
    void ClearAutomationOverride() noexcept { _automation_override_key.store (0, std::memory_order_relaxed); }

    //==========================================================================
    // 第 56 轮（用户要求"录制自动化时应该**不设置参数**"）：
    // 「● 写自动化」打开期间，**所有自动化曲线都不再写参数** ——
    // 录制时参数只由手决定，自动化只负责"被记录"。
    // 关掉写自动化即恢复普通回放（Read 模式）。
    //
    // 为什么不再依赖"遮挡"：遮挡要能识别"用户正在手动操作"（旋钮拖动 / 插件手势），
    // 漏判一次（不支持手势的插件、拖动间隙）曲线就会在下一块把值拽回去 ——
    // 用户感受到的就是"还是被硬控"。录制期间直接不应用，语义干脆且不漏。
    //==========================================================================
    void SetAutomationWriting (bool writing) noexcept
    {
        _automation_writing.store (writing, std::memory_order_relaxed);
    }
    bool IsAutomationWriting() const noexcept
    {
        return _automation_writing.load (std::memory_order_relaxed);
    }

    //==========================================================================
    // 第 52 轮（用户反馈"录制自动化时旋钮一直被自动化片段控制"）：
    // 第 50 轮的遮挡**只接了轨道头旋钮**。但用户实际拧的是
    //   ① **节点图里的参数旋钮**（插件参数都在那儿）；
    //   ② **插件自己界面里的旋钮**（VST3 原生编辑器）。
    // 这两个面既没遮挡、也没有录制 —— 于是"手动永远输给自动化"。
    // 现在统一：只要知道 (节点 ID, 参数下标) 就能遮挡（与 ApplyAutomationForBlock
    // 的 snap.key 同一套打包），不必再拼目标串。
    //==========================================================================
    void SetAutomationOverrideForNodeParam (MixNodeID node, int param_index) noexcept
    {
        if (node == kInvalidNodeID || param_index < 0)
            return;
        _automation_override_key.store (PackNodeParamKey (node, param_index),
                                        std::memory_order_relaxed);
    }

    // 插件原生界面的参数手势（VST3 begin/endChangeGesture）——**可能来自音频线程**，
    // 所以只塞进原子量；消息线程用 HandlePendingPluginGestures() 取出并转成遮挡。
    void NotifyPluginGesture (MixNodeID node, int param_index, bool begin) noexcept;
    void HandlePendingPluginGestures();                    // 消息线程（MainComponent 定时器）
    // 录制用：当前是否有插件手势在进行（有则填出 node/index）。
    bool IsPluginParamGestureActive (MixNodeID& node, int& index) const noexcept;
    // 测试钩子：模拟一次插件手势（不经过真插件）。
    void TestSimulatePluginGesture (MixNodeID node, int param_index, bool begin) noexcept
    {
        NotifyPluginGesture (node, param_index, begin);
        HandlePendingPluginGestures();
    }

    //==============================================================================
    // 全局混音图（第 1 轮起）：驱动所有轨道路由与播放的全局 AudioProcessorGraph。
    MixEngine& GetMixEngine() noexcept { return _mix_engine; }
    const MixEngine& GetMixEngine() const noexcept { return _mix_engine; }

    // 便捷入口：把某条轨道的节点图模型同步进全局混音图（UI 线程）。
    // 内部：预加载插件实例（内置/VST3+状态恢复）→ 同步拓扑 → 侧链引脚调整
    // → 注入轨道源渲染状态 → 更新 TrackAudioOut 推子参数。
    MixError SyncTrackToMixGraph (int track_id);
    // 递归同步（先同步目标组轨道，保证组输入节点先就绪）。
    MixError SyncTrackToMixGraphRecursive (int track_id, std::set<int> visited);
    // 从全局混音图移除轨道（删除轨道时调用）。
    void RemoveTrackFromMixGraph (int track_id);
    // 全图插件状态捕获辅助：查找节点所属轨道（UI 线程；公开入口供
    // "最近控件"记录使用）。
    int GetTrackOfNode (MixNodeID node_id) const noexcept { return FindTrackOfNode (node_id); }

    //==========================================================================
    // 调度器接口（第 15 轮）：音频回调使用，同时供回归测试直接驱动
    // （PlaybackTest 需要在不依赖音频设备的情况下检查单块 MIDI 事件序列）。
    // 从模型重建播放快照（仅 UI 线程调用）：片段源数据（稳定地址）、音符快照、可听性。
    void RebuildPlaybackSnapshot();
    // 第 112 轮：宏当前值（0..1）。UI 只读；无该宏返回 -1。
    double GetMacroValue (int macro_id) const noexcept;
    int GetMacroCount() const noexcept { return _macro_program.count; }
    // 第 98 轮：把变速片段的 buffer 换成 WSOLA 伸缩后的版本。
    void ApplyStretchToSnapshots();
    bool ApplyStretchToClipData (TrackClipPlaybackData& data);
    // 第 148 轮：音频片段跟随工程 BPM（warp 第一步）。
    // 有效伸缩率 = 手动倍率 × (工程 BPM / 导入时 BPM)；读取全部容错，
    // 超出 WSOLA 量程（0.25~4x）时夹住并记一次日志（见 AudioEngineSnapshot.cpp）。
    // 第 166 轮：`base_beat` = 用于查"基准 BPM / 自动化起点"的**绝对拍**。
    // pattern 内嵌套片段的 startBeat 是 pattern 内的相对拍，拿它去查工程速度曲线
    // 是错的（pattern 摆在第 40 小节时仍在按第 0 小节的速度算），所以展平路径
    // 要把父片段起点的绝对拍传进来；主树片段不传（-1 = 用自己属性里的拍）。
    double ComputeClipEffectiveStretchRatio (const juce::ValueTree& clip,
                                             double base_beat = -1.0);
    // BPM 变化（根属性 bpm 的 valueTreePropertyChanged）→ 置脏 + 100ms 防抖；
    // 定时器到点重跑 RebuildPlaybackSnapshot（按新 BPM 重算有效伸缩率，
    // 末尾 ApplyStretchToSnapshots 复用 WSOLA 缓存，只有比率变了的片段付伸缩成本）。
    // BPM 自动化走 SetRenderBpm 原子量路径，绝不进入这里（不会逐拍重伸缩）。
    void MarkTempoFollowStretchDirty();
    // 第 150 轮：none 片段 s = v x t —— 根 BPM 变化时按秒长刷新长度
    //（音头 startBeat 不动）。未解码的片段跳过，绝不猜。
    void RefreshUnstretchedClipLengths();
    void timerCallback() override;
    // 按块把片段音符调度（NoteOn/Off）投递到对应轨道 MIDI 源。
    void ScheduleMidiForBlock (double block_start_beat, double block_end_beat,
                               int num_samples) noexcept;
    // 单轨单块的音符事件构造。返回的事件已按 (采样偏移, 插入顺序) 稳定排序，
    // 且同音高"前一个音符的 NoteOff"保证排在"后一个音符的 NoteOn"之前
    // （紧贴的同音高音符不会互相抵消）。内部取 _snapshot_lock（短锁，只读快照）。
    // env_trigger：该轨 env 触发状态（调用方在锁内解析好；可为空）。
    juce::MidiBuffer BuildTrackMidiForBlock (int track_id, double block_start_beat,
                                             double block_end_beat, int num_samples,
                                             EnvTriggerState* env_trigger = nullptr,
                                             bool flush_notes = false) noexcept;
    // 强制下一块重置全部在响音符（测试从干净状态开始逐块扫描用）。
    void TestForceLayoutReset() noexcept
    {
        _last_layout_version_seen = _layout_version.load (std::memory_order_relaxed) ^ 0xffffffffu;
    }
    // 测试用：关闭"同音高 NoteOff 早于下一个 NoteOn"的事件排序修正，
    // 用于证明回归测试确实能捕获旧行为（默认 false = 修正开启）。
    void TestSetDisableMidiOrderingFix (bool disable) noexcept
    {
        _test_disable_midi_ordering_fix = disable;
    }
    // 测试用（第 33 轮）：强制"MIDI 输入已开启"，让 HandleMidiInputMessage 的
    // 门控通过 —— 无需真实设备即可测试力度解析/CC 映射。
    void TestSetMidiInputEnabled (bool enabled) noexcept
    {
        _midi_input_enabled.store (enabled, std::memory_order_relaxed);
    }
    // 测试用（第 33 轮）：窥视输入环形缓冲里"下一条待消费"的原始 MIDI（不推进
    // 读指针）。返回 false = 空。用于断言"力度曲线已把力度写进消息"。
    bool TestPeekMidiInputRaw (juce::uint8* out_data, int max_bytes, int* out_size) const noexcept
    {
        const int read_index = _midi_in_read.load (std::memory_order_relaxed);
        if (read_index == _midi_in_write.load (std::memory_order_acquire))
            return false;
        const auto& slot = _midi_in_ring[(size_t) read_index];
        const int n = juce::jmin (max_bytes, slot.size);
        for (int i = 0; i < n; ++i)
            out_data[i] = slot.data[i];
        if (out_size != nullptr)
            *out_size = slot.size;
        return true;
    }
    // 测试用（第 33 轮）：清空输入环形缓冲（隔离用例之间）。
    void TestResetMidiInputRing() noexcept
    {
        _midi_in_read.store (0, std::memory_order_relaxed);
        _midi_in_write.store (0, std::memory_order_relaxed);
        _midi_cc_read.store (0, std::memory_order_relaxed);
        _midi_cc_write.store (0, std::memory_order_relaxed);
    }
    // 测试用：直接设定调度器读取的"已停止"标志（模型未处于停止态时，
    // 用于构造"停止 -> 排空在响音符 -> 重新开始"的确定性场景）。
    void TestSetRenderPlaying (bool playing) noexcept
    {
        _render_playing.store (playing, std::memory_order_relaxed);
    }

    //==========================================================================
    // 输入链路（第 26 轮）
    //--------------------------------------------------------------------------
    // MIDI 输入（系统线程回调 -> 无锁环形缓冲 -> 音频线程投递到目标轨）。
    // 打开/关闭设备本身必须在消息线程调用；实际 MIDI 事件由音频线程按
    // 采样偏移投递，因此与现有音符调度走同一条 QueueTrackMidi 通路。
    void SetMidiInputEnabled (bool enabled);
    bool IsMidiInputEnabled() const noexcept
    {
        return _midi_input_enabled.load (std::memory_order_relaxed);
    }
    // 当前打开的 MIDI 输入设备名（未打开时为空）；仅消息线程调用。
    // 第 33 轮起支持多设备，这里返回全部已打开设备名的合并串。
    juce::String GetMidiInputDeviceName() const { return _midi_input_device_names.joinIntoString (", "); }
    // 可用的 MIDI 输入设备名列表（消息线程）。
    juce::StringArray GetAvailableMidiInputNames() const;
    // MIDI 输入投递的目标轨道（0 = 丢弃）。由 MainComponent 在选中轨道变化时设置。
    void SetMidiInputTargetTrack (int track_id) noexcept
    {
        _midi_input_target_track.store (track_id, std::memory_order_relaxed);
    }
    int GetMidiInputTargetTrack() const noexcept
    {
        return _midi_input_target_track.load (std::memory_order_relaxed);
    }
    // 累计收到的 MIDI 输入事件数（诊断/回归测试用）。
    juce::uint64 GetMidiInputEventCount() const noexcept
    {
        return _midi_input_event_count.load (std::memory_order_relaxed);
    }

    //==========================================================================
    // 第 34 轮：MIDI 录制进工程（路线图 P0-1）
    //--------------------------------------------------------------------------
    // 目标：把"实时弹奏"变成"工程里的音符"。这是与主流 DAW 差距最大的一条
    // （此前只能监听、不能录）。设计要点：
    //   · 录制缓冲**预分配**（音符表 + 每块一条的"采样->拍"标记），音频线程
    //     只写不分配、不加锁、不碰模型 —— 与输入链路同一条硬约束；
    //   · armed 轨 + 录音开关 + 走带运行三条同时成立才采集；
    //   · 循环区间内叠录：每次回绕的演奏都并进同一个片段（v1 不做 punch/量化）；
    //   · 停止后消息线程把缓冲落成 MIDI 片段（复用 AddMIDIClip/AddNote），
    //     片段直接出现在时间线上、可在钢琴窗继续编辑。
    //==========================================================================
    // 录音开关（消息线程）。开启时冻结目标轨与循环区间；关闭 = 停止并落片段。
    void SetRecordEnabled (bool enabled);
    //==========================================================================
    // 第 105 轮（用户："不再让录音拖动来决定录制哪些。录制会同时给所有选中的
    // inst 和 audio 轨录制…允许边录 midi 边录音"）：录制目标 = **UI 选中轨**，
    // MainComponent 在 SetRecordEnabled(true) 前注入；落片段时逐轨创建**相同内容**
    // 的片段（同类多轨 = 内容相同；两类同时 = MIDI 与音频并行采集）。
    // 两个 vector 只在消息线程使用（开始时冻结、落片段时消费）。
    //==========================================================================
    void SetRecordTargets (std::vector<int> midi_ids, std::vector<int> audio_ids)
    {
        _record_midi_target_ids = std::move (midi_ids);
        _record_audio_target_ids = std::move (audio_ids);
    }
    bool IsRecordEnabled() const noexcept
    {
        // 第 55 轮：音频录制只置位 `_audio_record_enabled`（与 MIDI 采集互斥），
        // 只看 `_record_enabled` 会让"停止走带 = 结束录制并落片段"在音频录制时
        // **不触发**（用户录完按停止，片段永远不落地）。两条路都算"在录"。
        return _record_enabled.load (std::memory_order_relaxed)
               || _audio_record_enabled.load (std::memory_order_relaxed);
    }
    // 停止录制（消息线程）：让音频线程在下一块收尾，然后落成片段。
    void StopRecording();
    //==========================================================================
    // 第 103 轮 e（用户："即使没有按录音键，也在后台持续记录最近演奏，事后一键
    // 捕获"）：AudioEngine 在每次 MIDI 输入排空时把 note on/off **顺手**写进一份
    // 独立的固定容量环形缓冲（音频线程只写 POD + 原子索引，不分配/不加锁/不写模型）。
    // CaptureRecentMidi 在**消息线程**做快照、按 BPM 把时间差换算成拍、落成 MIDI
    // 片段；完全绕开 _record_notes/_record_blocks 录制状态机，所以与正在进行的
    // 正式录音互不干扰。返回新建 clip id（<=0 = 最近没有可捕获的演奏）。
    //==========================================================================
    int CaptureRecentMidi (int target_track, double window_seconds = 30.0);
    int GetLastCapturedNoteCount() const noexcept { return _last_captured_note_count.load(); }
    int GetCaptureBufferEventCount() const noexcept;   // 探针/诊断用
    // 立即尝试把录制缓冲落成一个 MIDI 片段（消息线程/测试）。
    // 返回新建 clip_id；-1 = 尚不可落（未排空 / 没有音符 / 目标轨无效）。
    int FinalizeRecording();
    // 重新解析"当前 MIDI 目标轨是否已 armed"（选中轨变化 / armed 开关变化时调用）。
    void RefreshRecordTargetArmed();
    // 第 35 轮：解析"本次要录到哪一轨"（消息线程）。
    // 优先当前 MIDI 输入目标（若它已 armed），否则**兜底到第一支已 armed 的乐器轨**
    // —— 点 ● 并不会选中轨道，旧实现只认"选中目标"，于是用户点亮 ● 后按录音
    // 反而被提示"请先选择轨道"。返回 0 = 没有任何可录目标。
    int GetRecordTargetTrack() const;
    //==========================================================================
    // 第 54 轮（用户要求"音频录制"）：**音频输入**录制。
    //
    // 规则：**armed 的是音频轨 → 录音频；否则按 MIDI 录**（与主流 DAW 一致：
    // "录什么"由点亮的轨道类型决定，不需要第二个按钮）。两者共用同一个录音开关
    //（`SetRecordEnabled`）与同一个"停止后落片段"的延迟重试链路。
    //==========================================================================
    // 本次要录音频的轨道（第一支已 armed 的音频轨；0 = 没有 → 走 MIDI 录制）。
    int GetAudioRecordTargetTrack() const;
    // 本次录制是否为音频（UI 提示用）。
    bool IsRecordingAudio() const noexcept { return _record_is_audio; }
    // 第 158 轮：本次音频录制是否按圈切（有循环区间 = 自动循环录，不再需要开关）。
    bool IsAudioLoopRecording() const noexcept
    {
        return _audio_record_loop_record.load (std::memory_order_acquire);
    }
    bool IsAudioRecordTargetArmed() const noexcept
    {
        return _audio_record_target_armed.load (std::memory_order_relaxed);
    }
    // 已采集的输入采样数 / 是否溢出丢弃（诊断与测试）。
    int GetAudioRecordedSampleCount() const noexcept
    {
        return _audio_record_length.load (std::memory_order_acquire);
    }
    // 第 158 轮（用户："录音时要显示一个虚线构成的片段并也显示波形"）：
    // 录音中的临时片段需要两个东西 —— 起点拍（画左缘）与"已写入部分"的峰值包络
    //（画波形）。两者都在消息线程读，只读原子游标以内的数据，音频线程同时在往后写，
    // 读出的是稳定的历史部分（不是撕裂的内存）。
    double GetAudioRecordStartBeat() const noexcept
    {
        return _audio_record_start_beat.load (std::memory_order_relaxed);
    }
    // 把已采集样本压成 columns 列 (lo, hi) 对（长度 = columns*2）。
    void FillAudioRecordPeaks (std::vector<float>& out_minmax, int columns) const;
    // 当前设备采样率（录音预览把"已采集样本数"换算成真实秒要用它）。
    double GetDeviceSampleRate() const noexcept
    {
        return _sample_rate.load (std::memory_order_relaxed);
    }
    bool DidAudioRecordOverflow() const noexcept
    {
        return _audio_record_overflow.load (std::memory_order_relaxed);
    }
    //==========================================================================
    // 第 149 轮：**循环录音（多 take）**。
    //
    // 开循环区 + 循环录音开着再录音：播放头每越过循环区末端一次就多一个 take
    //（第一圈仍是现有行为 = 片段本体；第 2 圈起各存成独立 WAV 追加进片段的
    // take 列表，选中态指向最新 take）。圈数上限 32（防资源失控；超出的圈
    // 并入最后一个 take）。停止录音时统一收尾落盘。
    //==========================================================================
    // 开关（消息线程随时可改；对**下一次**录音生效，录音中不改变本次行为）。
    void SetLoopRecordEnabled (bool enabled) noexcept
    {
        _loop_record_enabled.store (enabled, std::memory_order_relaxed);
    }
    bool IsLoopRecordEnabled() const noexcept
    {
        return _loop_record_enabled.load (std::memory_order_relaxed);
    }
    // 诊断：上一次循环录音落了多少个 take（0 = 上次不是循环录音 / 没落成）。
    int GetLastLoopRecordTakes() const noexcept
    {
        return _last_loop_record_takes.load (std::memory_order_relaxed);
    }
    // take 应用（消息线程）：把选定 take 解码进该片段的播放槽（_decoded_clips
    // 同一缓存 + 快照重建，复用 LoadAudioClip 路径）并写选中态。
    // 正在播放的片段**下一次播放经过时**用新音频，不做无缝切换
    //（与主流 DAW 第一版一致的克制行为）。返回错误说明；空串 = 成功。
    juce::String ApplyClipTake (int clip_id, int take_index);
    // take 升格（Commit）：选定 take 替换片段本体（filePath/fileName/长度），
    // 清 take 列表与选中态；旧主音频文件不删除。返回错误说明；空串 = 成功。
    juce::String CommitClipTake (int clip_id, int take_index);
    // 第 55 轮：音频录制失败的原因（空串 = 没有失败）。UI 在录制结束时读它并提示。
    // 取值一次即清空（Take 语义），避免旧错误被反复弹出。
    juce::String TakeAudioRecordError() noexcept
    {
        const auto e = _last_audio_record_error;
        _last_audio_record_error.clear();
        return e;
    }
    // 第 57 轮：**警告**（空串 = 无）。与"错误"分开：警告 = 片段照常落了，
    // 但有件事用户应该知道并去处理（典型：设备没信号，录到的是静音）。
    juce::String TakeAudioRecordWarning() noexcept
    {
        const auto w = _last_audio_record_warning;
        _last_audio_record_warning.clear();
        return w;
    }
    // 测试钩子：把一段输入样本灌进采集路径（等价于音频回调里的那一次调用），
    // 然后走正常流程（SetRecordEnabled(false) → RecordRetryTick()）落片段。
    void TestPushAudioInput (const float* const* input, int num_input_channels,
                             int num_samples, double block_start_beat) noexcept
    {
        RecordAudioInput (input, num_input_channels, num_samples, block_start_beat);
    }
    bool IsRecordTargetArmed() const noexcept
    {
        return _record_target_armed.load (std::memory_order_relaxed);
    }
    // 测试钩子（第 57 轮）：音频采集的门控要求"走带在跑"（`_render_playing`），
    // 无设备环境下没法真的播放 —— 用它把该门控置起来，从而能端到端验证
    // "采集 → 停止 → **落片段**"整条链（含"录到全静音也要落片段"这条）。
    void TestSetRenderPlayingForRecord (bool playing) noexcept
    {
        _render_playing.store (playing, std::memory_order_relaxed);
    }
    // 第 79 轮（测试）：试听的循环长度（拍）。用于断言"补到最后一音符所在小节"。
    double TestGetAuditionLoopBeats() const noexcept
    {
        const juce::ScopedLock lock (_snapshot_lock);
        return _audition_clip_data != nullptr ? _audition_clip_data->loop_beats : 0.0;
    }

    // 录制诊断（UI/测试）：已采集音符数 / 是否溢出丢弃。
    int GetRecordedNoteCount() const noexcept
    {
        return _record_note_count.load (std::memory_order_relaxed);
    }
    bool GetRecordOverflowed() const noexcept
    {
        return _record_overflow.load (std::memory_order_relaxed);
    }
    // 上次录制落成的片段 id（0 = 还没有）。
    int GetLastRecordedClipId() const noexcept
    {
        return _last_recorded_clip_id.load (std::memory_order_relaxed);
    }

    //==========================================================================
    // 第 33 轮：MIDI 键盘适配增强（多设备 / 力度曲线 / CC 映射内部参数）
    //--------------------------------------------------------------------------
    // ★ 旧实现的致命缺口：`openDevice(identifier, nullptr)` —— 回调传 nullptr，
    //   等于"打开了设备但没人接收消息"，HandleMidiInputMessage 从未被调用过。
    //   本引擎现在自己继承 juce::MidiInputCallback 并注册到每个设备上。

    // --- 多设备 --------------------------------------------------------------
    // 全部可用输入设备 + 当前打开状态（消息线程；设置界面用）。
    juce::Array<MidiDeviceStatus> GetMidiDeviceStatuses() const;
    // 打开列表里的设备、关闭其它（消息线程）。空列表 = 全部关闭。
    void SetMidiInputDevices (const juce::StringArray& identifiers);
    // 热插拔：记住当前要打开的 identifier 列表 → 全部关掉 → 重新枚举并打开仍存在的。
    void RescanMidiInputDevices();
    // 已打开设备的名字（消息线程）。
    juce::StringArray GetOpenMidiInputDeviceNames() const { return _midi_input_device_names; }
    // 当前要求打开的 identifier 列表（内存中，与持久化设置分开）。
    juce::StringArray GetMidiInputDeviceIdentifiers() const { return _midi_input_identifiers; }

    // --- 力度曲线 ------------------------------------------------------------
    void SetMidiVelocityCurve (int curve) noexcept
    {
        _midi_velocity_curve.store (juce::jlimit (0, 3, curve), std::memory_order_relaxed);
    }
    int GetMidiVelocityCurve() const noexcept { return _midi_velocity_curve.load (std::memory_order_relaxed); }
    void SetMidiVelocityFixed (int value) noexcept
    {
        _midi_velocity_fixed.store (juce::jlimit (1, 127, value), std::memory_order_relaxed);
    }
    int GetMidiVelocityFixed() const noexcept { return _midi_velocity_fixed.load (std::memory_order_relaxed); }
    // 把原始力度（1..127）按当前曲线映射成实际力度（UI/测试复用，纯函数）。
    int ApplyMidiVelocityCurve (int raw_velocity) const noexcept;

    // --- 最近输入（设置界面"活动指示"/回归断言用） --------------------------
    int GetLastMidiVelocity() const noexcept { return _midi_last_velocity.load (std::memory_order_relaxed); }
    int GetLastMidiNote() const noexcept { return _midi_last_note.load (std::memory_order_relaxed); }
    int GetLastMidiChannel() const noexcept { return _midi_last_channel.load (std::memory_order_relaxed); }
    juce::uint32 GetMidiInputActivityMs() const noexcept
    {
        return _midi_last_activity_ms.load (std::memory_order_relaxed);
    }
    // 最近一次 CC（MIDI Learn 取用）。
    int GetLastMidiCcNumber() const noexcept { return _midi_last_cc.load (std::memory_order_relaxed); }
    int GetLastMidiCcChannel() const noexcept { return _midi_last_cc_channel.load (std::memory_order_relaxed); }
    int GetLastMidiCcValue() const noexcept { return _midi_last_cc_value.load (std::memory_order_relaxed); }
    juce::uint32 GetMidiCcCaptureCount() const noexcept
    {
        return _midi_cc_capture_count.load (std::memory_order_relaxed);
    }

    // --- CC 映射 --------------------------------------------------------------
    // 设置映射表（消息线程写；系统 MIDI 线程读，内部用一把小锁保护）。
    void SetMidiCcMappings (const juce::Array<MidiCcMapping>& mappings);
    juce::Array<MidiCcMapping> GetMidiCcMappings() const;
    // 消息线程：把 MIDI 线程排队的映射结果落到内部参数（主音量/节拍器/轨道推子/声像）。
    // 由 MainComponent 的定时器周期调用（测试也可直接调）。
    // 第 40 轮：顺带把待处理的**弯音轮**落到推子节点的 Pitch 参数上。
    void ProcessMidiCcMappings();
    // 第 40 轮（用户要求）：弯音轮 -> 推子节点（kFader）的 Pitch 参数（消息线程）。
    void ApplyPitchWheelToFader (int wheel_value);
    // 第 125 轮：CC7（音量）/ CC10（声像）直接改当前试听轨的参数。
    void ApplyPendingCcToTrackParams();

    // --- 主输出音量（独立于工程文件；可被 CC 映射驱动） ----------------------
    // 第 33 轮：**作用在主限幅器之前**（MasterGain 节点）。放在限幅器之后只能把
    // 已被压扁的整体调小，限幅器该压还是压 —— 听感上就是"别的轨道一响，
    // 这一轨跟着掉"（用户反馈的"轨道间侧链"）。放前面，往下拉即可让限幅器退出。
    void SetMasterGain (float gain) noexcept
    {
        const float clamped = juce::jlimit (0.0f, 1.5f, gain);
        _master_gain.store (clamped, std::memory_order_relaxed);
        _mix_engine.SetMasterGain (clamped);
    }
    float GetMasterGain() const noexcept { return _master_gain.load (std::memory_order_relaxed); }

    // 第 33 轮：主限幅器当前增益衰减（dB，<= 0；0 = 没在压）。消息线程无锁读诊断。
    // 用途：让用户"看得见"混音是否把总线顶过 0dBFS —— 那正是听感上的"侧链"来源。
    float GetMasterLimiterGainReductionDb() const
    {
        auto* limiter = _mix_engine.GetMasterLimiterProcessor();
        if (limiter == nullptr)
            return 0.0f;
        const float gain = limiter->GetLimiterDiag().last_gain_env;
        if (! (gain > 0.0f) || gain >= 0.9999f)
            return 0.0f;
        return juce::Decibels::gainToDecibels (gain, -60.0f);
    }

    // 系统 MIDI 线程回调入口（public 仅供测试直接注入；设备回调内部走
    // handleIncomingMidiMessage -> 这里）。
    void HandleMidiInputMessage (const juce::MidiMessage& message, double timestamp_ms) noexcept;

    // 第 39 轮：**虚拟 MIDI 源**（电脑键盘钢琴等）——走与 MIDI 硬件设备完全相同的
    // 通道：力度曲线、CC 映射、送往"当前选中的乐器轨"、录音采集都一致；唯一区别是
    // **不受"MIDI 输入"开关控制**（键盘弹奏有自己的开关）。消息线程调用。
    void SendVirtualMidi (const juce::MidiBuffer& messages) noexcept;

    // juce::MidiInputCallback 实现：**系统 MIDI 线程**调用，只允许写无锁环形缓冲
    // 与原子量（绝不加锁、不分配、不碰模型/UI）。
    void handleIncomingMidiMessage (juce::MidiInput* source,
                                    const juce::MidiMessage& message) override;

    // 节拍器（click 叠加在设备输出上，不进节点图）。
    void SetMetronomeEnabled (bool enabled) noexcept
    {
        _metronome_enabled.store (enabled, std::memory_order_relaxed);
    }
    bool IsMetronomeEnabled() const noexcept
    {
        return _metronome_enabled.load (std::memory_order_relaxed);
    }
    void SetMetronomeGain (float gain) noexcept
    {
        _metronome_gain.store (juce::jlimit (0.0f, 0.5f, gain), std::memory_order_relaxed);
    }
    float GetMetronomeGain() const noexcept
    {
        return _metronome_gain.load (std::memory_order_relaxed);
    }
    // 预备拍（录音前空数 N 拍；>0 时播放头冻结、只响 click）。
    void StartCountIn (int beats) noexcept;
    void CancelCountIn() noexcept;
    int GetCountInBeatsLeft() const noexcept
    {
        return _count_in_beats_left.load (std::memory_order_relaxed);
    }
    // 设备输入通道数（0 = 当前设备没开输入）。
    int GetDeviceInputChannelCount() const noexcept
    {
        return _device_input_channels.load (std::memory_order_relaxed);
    }
    // 音频回调内部使用：把系统 MIDI 环形缓冲排空并投递到目标轨道；
    // 把节拍器 click 叠加到输出缓冲。两者都只读原子量、不分配。
    //
    // 第 34 轮：多接一个 block_start_beat —— 录制要用"本块起点拍位置"给采集到的
    // 音符打时间戳（与播放头推进分开，预备拍/循环回绕时才不会错位）。
    void DrainMidiInputToTrack (int num_samples, double block_start_beat) noexcept;

    //==========================================================================
    // 第 34 轮：录制采集（音频线程侧；只写预分配缓冲，不分配/不加锁/不碰模型）
    //==========================================================================
    // 把一条**本块内**的输入消息按采样位置记进录制缓冲（只处理 NoteOn/NoteOff）。
    void RecordMidiEvent (const juce::MidiMessage& message, juce::int64 sample_pos) noexcept;
    // 追加一个已配对的音符（内部容量保护：满了置溢出标记并丢弃）。
    void AppendRecordedNote (int pitch, juce::int64 start_sample, juce::int64 end_sample,
                             int velocity) noexcept;
    // 停止录制时收尾：把还按着的音符在当前采样位置关掉，并置"已排空"标记。
    void FlushRecording() noexcept;
    // 消息线程：延迟重试（等音频线程排空 -> 开录 / 落片段），析构后自动失效。
    void ScheduleRecordRetry();
    void RecordRetryTick();

    //==========================================================================
    // 第 54 轮：音频录制的两个内部函数（说明见上面公开区）。
    //   · RecordAudioInput —— **音频线程**调用：只写预分配缓冲 + 原子游标；
    //   · FinalizeAudioRecording —— 消息线程：写 WAV + AddAudioClip + 解码上轨。
    //==========================================================================
    void RecordAudioInput (const float* const* input, int num_input_channels,
                           int num_samples, double block_start_beat) noexcept;
    int FinalizeAudioRecording();

    // 第 33 轮：把一条 MIDI 消息写入无锁环形缓冲（系统 MIDI 线程；满了就丢）。
    void PushRawMidi (const juce::MidiMessage& message, double timestamp_ms) noexcept;
    // 第 39 轮：一条 MIDI 消息的**统一解析**（力度曲线 / NoteOff 判定 / CC 映射 /
    // 其它消息原样转发）。设备回调与虚拟键盘（电脑键盘钢琴）共用，区别只在外层
    // 的"是否受设备开关控制"。
    void ProcessMidiMessageInternal (const juce::MidiMessage& message,
                                     double timestamp_ms) noexcept;
    // 第 33 轮：CC 命中映射表时，把结果推入 MIDI 线程 -> 消息线程的无锁队列。
    void DispatchCcToMapping (int channel, int cc, int value) noexcept;
    // 第 33 轮：关闭全部 MIDI 输入设备（消息线程）。
    void CloseAllMidiInputDevices();
    // counting_in = 预备拍中：此时播放头是**冻结**的，block_start_beat 不推进，
    // 所以函数内部要自己带一个"预备拍拍点游标"逐块推进（否则 click 只响一下）。
    void RenderMetronome (float* const* output_channel_data, int num_output_channels,
                          int num_samples, double block_start_beat,
                          bool counting_in) noexcept;

    //==========================================================================
    // 离线确定性渲染（第 16 轮）：把**真实的音频回调路径**（自动化 -> 播放头推进
    // -> 宿主播放头 -> 音符调度 -> 全局图渲染 -> 峰值）逐块跑一遍，不依赖音频设备。
    // 用途：力度/推子/声像这类"只改 DSP 增益"的问题无法只靠检查 MIDI 事件发现
    // （MIDI 里力度一直是对的，问题在渲染结果），必须测真实输出幅度。
    // 调用前先 TestResetMixState()，之后逐块 TestRenderBlockOffline()。
    void TestPrepareOffline (double sample_rate, int block_size);
    // 第 143 轮：手动重建一次播放快照（性能探针量"中等工程快照多久"用）。
    // 正常情况下快照只在模型变化时重建；这里让探针能在同一份工程上反复计时。
    void TestRebuildSnapshotNow();
    // 渲染 num_samples 一块并返回该块（左声道）峰值；播放头按当前 BPM 自动推进。
    float TestRenderBlockOffline (int num_samples);
    // 同上，但分别返回左右声道峰值（声像相关断言必须分开看两个声道）。
    void TestRenderBlockOfflineStereo (int num_samples, float& left_peak, float& right_peak);
    // 清空调度器在响音符 + 图中残留状态，保证逐块扫描从干净状态开始。
    void TestResetMixState();
    // 第 150 轮：手动跑一次 none（不变速）片段长度刷新 —— 离线探针没有
    // 100ms 防抖定时器的消息循环，直接调这个入口等价于定时器到点。
    void TestRefreshUnstretchedClipLengths() { RefreshUnstretchedClipLengths(); }

    // 第 30 轮（看门狗误伤修复）测试/诊断钩子：
    //   TestPollAudioHealthNow          消息线程手动跑一次健康轮询（离线环境无定时器）
    //   TestGetSilentBlockStreak        当前连续静音块计数（门控是否生效的直接观测点）
    //   TestSetSilentBlockStreak        注入"已经静音 N 块"，验证真阳性路径仍会自愈
    //   TestGetExpectedSoundMidiTotal   "预期出声轨"的 MIDI 事件计数（0 = 门控把它挡住了）
    //   TestGetLastRecoveryReason       最近一次自愈原因（断言用）
    void TestPollAudioHealthNow() { PollAudioHealth(); }
    int TestGetSilentBlockStreak() const noexcept
    {
        return _silent_block_streak.load (std::memory_order_relaxed);
    }
    void TestSetSilentBlockStreak (int blocks) noexcept
    {
        _silent_block_streak.store (blocks, std::memory_order_relaxed);
    }
    juce::uint64 TestGetExpectedSoundMidiTotal() const noexcept
    {
        return _diag_expected_sound_midi_events_total.load (std::memory_order_relaxed);
    }
    juce::String TestGetLastRecoveryReason() const { return _last_recovery_reason; }

    // 测试/诊断：轨道 TrackAudioOut 节点实际生效的推子与声像（推子为 0 表示静音）。
    // 返回 false = 该轨道当前没有 TrackAudioOut 处理器（未同步进图）。
    bool TestGetTrackOutParams (int track_id, float& gain_out, float& pan_out) const;

    // 诊断：当前被调度器认作"乐器轨"的轨道 id（力度/音符事件只投给这些轨道）。
    std::vector<int> TestGetInstrumentTrackIds();
    // 第 88 轮诊断：该轨 TrackAudioOut 处理器是否解析到了（快照里的目标节点可用吗）。
    bool TestHasTrackOutProcessor (int track_id);
    // 第 90 轮诊断：打印某轨的模型节点 / 引擎节点 / 连线 / MIDI 状态。
    void TestDumpTrackGraph (int track_id);
    // 第 94 轮诊断：某轨的片段快照（音频 buffer / pattern 嵌套）是否就位。
    void TestDumpClipSnapshot (int track_id);
    // 第 98 轮探针用：把离线渲染块写进调用方 buffer（测基频，验证"不变调"）。
    void TestRenderBlockToBuffer (juce::AudioBuffer<float>& out, int num_samples);
    // 第 90 轮诊断：某轨的渲染参数（音量/期望出声/音符快照/事件计数）。
    void TestDumpRenderState (int track_id);
    // 诊断：某轨道当前快照里的音符数量（0 表示音符根本没进快照）。
    int TestGetNoteSnapshotCount (int track_id);
    // 诊断（第 19 轮）：某轨道源快照里**真正有解码缓冲**的片段数 / 快照片段总数。
    // 用途：定位"离线渲染峰值恒为 0"到底是"快照没发布"还是"缓冲没挂上"。
    void TestGetClipSnapshotStats (int track_id, int& total_clips, int& clips_with_buffer,
                                   float& first_clip_gain);
    // 诊断：某轨道当前快照里首个音符的力度 / 声像（找不到音符返回 false）。
    bool TestGetFirstNoteSnapshot (int track_id, float& velocity_out, float& pan_out);
    // 第 106 轮（用户："同一位置有多个音符…每个音符音量都是独立的，按音符记而不是
    // 位置"）：把某轨全部音符快照的 (pitch, velocity) 取出来，供探针断言
    // "和弦里每个音符都带着自己的力度、没有被按位置去重"。
    void TestGetNoteSnapshotList (int track_id,
                                  std::vector<std::pair<int, float>>& out_pitch_velocity);
    // 第 126 轮：音频鼓机快照里"采样触发声部"的数量（验证音频鼓机真的会发声）。
    int TestGetDrumVoiceCount (int track_id) const;
    //==========================================================================
    // 第 164 轮（用户："pattern 内的鼓机只有第一个格子有声音"）：
    // pattern 内嵌轨道快照里"父片段 → 内层伪片段"的数量与起点。
    // 旧实现里鼓机片段被当成普通音频片段压进去（1 个、起点 = 片段起点），
    // 所以这两条断言在旧代码上必红。
    //==========================================================================
    int TestGetPatternNestedClipCount (int track_id) const;
    std::vector<double> TestGetPatternNestedStarts (int track_id) const;
    // 第 126 轮：CC 曲线快照（验证"多条 CC 分开"）。
    // 第 128 轮：CC 曲线当前施加在该轨上的调制（gain 乘到音量、pan 加到声像）。
    // UI 用它把轨道头旋钮显示成"曲线作用后"的值（声像/音量由宿主处理时必须可见）。
    bool GetTrackCurveModulation (int track_id, float& gain, float& pan) const;
    // 第 129 轮探针用：清掉"上次发出的 CC 值"缓存（否则实时音频线程已经把值发过，
    // 显式构建的块里就看不到 CC 事件了）。
    void TestResetCcSendCache() { _last_cc_sent.clear(); }
    // 第 136 轮探针用：按**节点 id** 读某个输出处理器的静音门增益 ——
    // 一条轨图里可以有多个 TrackAudioOut（多乐器），M/S 必须把它们全部掐掉。
    bool TestGetOutGainForNode (MixNodeID node_id, float& gain_out) const;
    // 第 136 轮探针用：手动跑一次 UpdateTrackOutParams（消息线程）。
    void TestUpdateTrackOutParams (int track_id) { UpdateTrackOutParams (track_id); }
    // 第 136 轮探针用：已投递的 MIDI 事件总数（验证索引化没有漏事件）。
    juce::uint64 TestGetMidiEventsTotal() const
    {
        return _diag_midi_events_total.load (std::memory_order_relaxed);
    }

    // 第 130 轮探针用：该轨是否需要宿主折算 CC 曲线（true=内置/空轨，false=有第三方插件乐器）。
    bool TestGetHostCcApply (int track_id) const
    {
        const auto it = _track_host_cc_snapshot.find (track_id);
        return it == _track_host_cc_snapshot.end() ? true : it->second;
    }

    int TestGetCcCurveCount (int track_id, int cc) const;
    // 第 127 轮：CC 曲线在宿主侧真的落到增益/声像上了吗（探针用）。
    void TestUpdateBlockContextAt (double beat, int num_samples);
    bool TestGetTrackCurveModulation (int track_id, float& gain, float& pan) const;

    // 第 125 轮：同拍叠音的逐音符通道（验证"调一个音符不影响另一个"）。
    void TestGetNoteSnapshotChannels (int track_id,
                                      std::vector<std::pair<int, int>>& out_pitch_channel);

    // 诊断（第 80 轮）：当前试听的**回绕长度**（拍）与收集到的音符数。
    // 用途：验证"试听到最后一音符所在小节末尾再循环"（钢琴窗 / Pattern / 时间线双击）。
    double TestGetAuditionLoopBeats();
    int TestGetAuditionNoteCount();

    // 测试用：强制开关某轨的宿主侧音符表情（真实规则是"第三方插件乐器轨"才开，
    // 但单测里加载不了 VST3，需要能直接验证该 DSP 路径确实生效）。
    bool TestSetExpressionEnabled (int track_id, bool enabled);

    // 诊断用（第 16 轮）：直接读取上一次离线渲染块的样本。
    int TestCopyLastRender (float* out_left, float* out_right, int max_samples) const;
    // 诊断用：主限幅器的内部状态（判断"图内静音"是否出在限制器）。
    MasterLimiterProcessor::LimiterDiag TestGetLimiterDiag() const;
    // 诊断用：强制主限幅器旁路（直通 + 单位增益）。
    void TestSetLimiterBypass (bool bypass);

    // 诊断用：给某音频片段注入一段合成正弦（绕过文件解码），
    // 用于把"图/限幅器信号链"与"插件/解码"问题分开定位。
    void TestInjectSyntheticClip (int clip_id, double frequency, float amplitude,
                                  double sample_rate);

    // 第 177 轮：VST2 宿主是否编入本次构建（唯一开关见 BuildFeatures.h；界面据此
    // 决定是否显示「加载 VST2 插件…」等入口与 .dll 筛选器）。
    static constexpr bool IsVST2Available() noexcept { return AUGUST_VST2_ENABLED != 0; }

    // 第 50 轮：当前已注册的插件格式名列表（诊断 / 回归用）。
    juce::StringArray GetPluginFormatNames() const;

    // 第 50 轮：直接驱动一次"每块渲染前的自动化应用"。
    // 回归"写入控制点时手动不该被自动化控制"：开启遮挡前后各调一次，参数应当不同。
    void TestApplyAutomationForBlock (double beat) noexcept { ApplyAutomationForBlock (beat); }

private:
    // juce::AudioIODeviceCallback
    void audioDeviceIOCallbackWithContext (const float* const* inputChannelData,
                                           int numInputChannels,
                                           float* const* outputChannelData,
                                           int numOutputChannels,
                                           int numSamples,
                                           const juce::AudioIODeviceCallbackContext& context) override;
    void audioDeviceAboutToStart (juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;
    void audioDeviceError (const juce::String& errorMessage) override;

    // juce::ValueTree::Listener
    void valueTreeChildAdded (juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded) override;
    void valueTreeChildRemoved (juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenRemoved,
                                int indexFromWhichChildWasRemoved) override;
    void valueTreePropertyChanged (juce::ValueTree& treeWhosePropertyHasChanged,
                                   const juce::Identifier& property) override;

    // juce::ChangeListener：系统音频设备变化时自动跟随默认设备。
    void changeListenerCallback (juce::ChangeBroadcaster* source) override;
    void ReopenDefaultDevice();
    bool ShouldFollowSystemDefault();

    void ClearOutput (float* const* output_channel_data, int num_output_channels, int num_samples) noexcept;
    void AdvancePlayhead (int num_samples) noexcept;

    //==========================================================================
    // 第 141 轮（用户："让 BPM 和拍号的更改用在时间轴上标记的方法"）：
    // 速度/拍号地图。模型侧每次改动后调用 PublishTempoMap()（消息线程）把
    // 扁平地图整份换掉；音频线程只在块开头短锁取 shared_ptr，读到的永远是
    // 一份完整不变的地图（与音符/片段快照同一套纪律）。
    //==========================================================================
    void PublishTempoMap();
    // 从 start_beat 起推进 num_samples 个采样后的拍位置。
    // 第 150 轮（用户定稿）：BPM 只由自动化决定 —— 每块 _render_bpm 先复位成根值、
    // 自动化命中再覆盖，所以这里统一按本块 BPM 线性推进；速度标记不再参与 BPM。
    double AdvanceBeatBySamples (double start_beat, int num_samples,
                                 double sample_rate) noexcept;
    // 本块生效的速度（自动化 / 根属性合流后的结果）。
    double GetBlockTempoBpm() const noexcept { return _render_bpm.load (std::memory_order_relaxed); }
    // 消息线程用：某个拍位置的有效 BPM（自动化优先，否则根值）。
    double GetTempoBpmAtBeat (double beat) const { return _model.GetEffectiveBpmAt (beat); }

    void CaptureWaveform (float* const* output_channel_data, int num_output_channels,
                          int num_samples) noexcept;
    // 设置用户循环区（pattern/segment 播放用）并从起点开始播放。
    // 第 8 轮：循环区间由 SetFocusClip 设置；片段移动/改长时经模型监听实时刷新。

    // 更新某轨 TrackAudioOut 的 gain/pan/静音（UI 线程；原子写入，音频线程安全读取）。
    void UpdateTrackOutParams (int track_id);
    // 第 20 轮（用户问题 6）：音频路径自愈的实际执行体（只在消息线程调用）。
    // 复位音频线程残留状态 -> 从模型重建整张混音图 -> 按需重开设备。
    void RecoverAudioPath (const juce::String& reason);
    // 更新全部轨道的推子参数（锁序安全：不在 _snapshot_lock 内调用）。
    void RefreshAllTrackOutParams();
    bool IsTrackAudible (const juce::ValueTree& track) const noexcept;

    //==========================================================================
    // 第 146 轮：冻结轨道。
    //
    // 播放路径（音频线程）：_frozen_render_snapshot 是**不可变**的一份 vector，
    // 消息线程整份换掉、音频线程短锁取 shared_ptr —— 与片段快照同一套纪律。
    // RenderFrozenTracks 在图渲染之后把冻结音频直接叠加到主输出（因此绕过
    // 乐器/插入效果/组路由），增益与声像在这里按模型推子施加。
    //==========================================================================
    struct FrozenTrackRender
    {
        int track_id = 0;
        std::shared_ptr<const juce::AudioBuffer<float>> buffer;
        double sample_rate = 48000.0;
        double length_seconds = 0.0;
        float gain = 1.0f;      // 模型推子（线性 0..1）
        float pan = 0.0f;       // -1..1
        bool audible = true;    // 静音/独奏/组门控后的结果
    };
    // 消息线程：把当前冻结轨整理成一份新的渲染快照并发布（持 _snapshot_lock 的调用方用 Locked 版）。
    void PublishFrozenSnapshotLocked();
    void RefreshFrozenSnapshot();
    // 消息线程：按轨道属性里的 freeze_path 解码冻结 WAV（已加载则跳过）。
    bool LoadFrozenBufferForTrack (int track_id);
    void ReleaseFrozenBuffer (int track_id);
    // 音频线程：把冻结轨叠加到主输出（不分配、不读模型）。
    void RenderFrozenTracks (float* const* output_channel_data, int num_output_channels,
                             int num_samples) noexcept;
    // 冻结指纹：节点图（节点/连线/参数/插件描述）取哈希。
    static juce::String ComputeTrackFingerprint (const ProjectModel& model, int track_id);
    bool IsTrackFrozenModel (int track_id) const;

    // 焦点片段（Pattern/Segment 模式）的循环区间与焦点状态设置。
    // 第 135 轮：playhead_beat >= 0 时用它作为起播位置（钢琴窗"从窗内播放头开始"）；
    // < 0（默认）= 历史行为：从循环起点开始。
    void SetFocusClip (int clip_id, double loop_start, double loop_length,
                       double playhead_beat = -1.0);
    // 模型变化时刷新焦点片段的循环区间（播放中移动/改长片段实时跟随）。
    void RefreshFocusLoopBounds (const juce::ValueTree& clip_tree);
    // 第 81 轮（用户："钢琴窗试听仍旧没等到小节结尾再循环"）：
    // 片段播放的**回绕长度** = max(片段长度, 最后一个音符所在小节的末尾)。
    // 试听（StartAudition）与 ▶ 播放（PlaySegment / 焦点片段）必须用同一套规则，
    // 否则"空格试听对了、点▶又在小节中间断开"。
    // 返回 0 = 片段不存在。（pattern 片段返回片段自身长度：pattern 的循环长度由
    // PlayPattern 单独设置，不要在这里被"小节扩展"带跑）
    double GetClipLoopLengthBeats (int clip_id) const;
    // 每块渲染前把宿主播放头状态写入 MixEngine（P0-1：实时与离线导出共用）。
    void UpdateHostPlayHead (double block_start_beat) noexcept;
    // 加载期间禁止 valueTree 触发的增量同步（Bug #9 加载顺序）。
    bool _model_loading = false;
    // 第 148 轮：引擎自己给新音频片段打 followTempo/sourceBpm 标记时置位，
    // 抑制这两次 setProperty 触发的重入重建（childAdded 的落底路径马上会重建）。
    bool _stamping_tempo_follow = false;

    // 注入 AudioIn 节点的轨道源渲染状态（同步后调用）。
    void InjectSourceState (int track_id, NodeGraphModel& graph_model);

    // 展平 pattern 内部内容（试听用；_snapshot_lock 内调用）。
    void FlattenPatternClips (int clip_id, double offset,
                              std::vector<TrackClipPlaybackData>& out, int depth);
    // 展平单个 pattern 内轨道的片段（嵌套轨道源快照用）。
    // 第 142 轮：bpm_override = 父片段起点的 BPM（pattern 内的"拍 → 秒"以它为基准）；
    // <= 0 时回落到 0 拍 BPM。
    void FlattenPatternTrackClips (int clip_id, int pattern_track_id, double offset,
                                   std::vector<TrackClipPlaybackData>& out, int depth,
                                   double bpm_override = 0.0);

    //==========================================================================
    // 第 164 轮（用户："pattern 内的鼓机只有第一个格子有声音"）：
    // 音频鼓机"每个格子触发一次完整采样"的**唯一实现**。
    //
    // 旧实现只有主树快照里内联了一段展开代码（AudioEngineSnapshot.cpp）；
    // pattern 内嵌轨道的展开（FlattenPatternTrackClips）完全不知道 drum 标记，
    // 于是整段音频被当成普通片段播**一次** —— 听感就是"只有第一个格子有声音"，
    // 与主界面的鼓机不是同一个功能。
    //
    // base 只提供增益/声像/音频模式等样板字段，buffer 与采样率统一从这里取
    //（解码缓存），避免上次那种"先复制、后赋值 buffer → 声部全 nullptr"的顺序坑。
    // abs_start_beat：格子的绝对拍基准（主树 = 片段起点；pattern = 父片段起点）。
    // 返回采样时长（拍）；0 = 不是鼓机片段 / 没解码数据（out 留空）。
    //==========================================================================
    double BuildDrumVoicesForClip (int clip_id, const TrackClipPlaybackData& base,
                                   double abs_start_beat, double bpm,
                                   std::vector<TrackClipPlaybackData>& out);

    // 试听（音频线程）：
    // ScheduleAuditionMidi：推进试听播放头并投递片段 MIDI 音符（图渲染前调用）；
    // RenderAuditionAudio：混合试听音频内容到主输出（图渲染后调用）。
    void ScheduleAuditionMidi (int num_samples) noexcept;
    void RenderAuditionAudio (float* const* output_channel_data, int num_output_channels,
                              int num_samples) noexcept;

    // 一条 MIDI 片段中的音符（绝对拍，播放调度用）。
    struct NoteSnapshot
    {
        int clip_id = 0;       // 所属片段（第 8 轮焦点模式过滤用；pattern 音符 = pattern 片段 id）
        int note_id = 0;
        int pitch = 60;
        double start_beat = 0.0;
        double length_beats = 0.25;
        float velocity = 0.8f;
        // 第 14 轮：音符声像 -1（左）.. +1（右）；非 0 时以 MIDI CC10 发送。
        float pan = 0.0f;
        // 第 54 轮（表现力层）：音符表情 0..1（默认 1 = 不衰减）；在 NoteOn 前
        // 作为一条 CC 发出，CC 号 = 所属片段的 expressionCc（默认 11）。
        float expression = 1.0f;
        int expression_cc = 11;
        // 第 115 轮：one-shot 触发（鼓机格子）。不发 NoteOff，让采样完整播完，
        // 且下一圈能重新触发；停止/跳转/布局变化时由清场逻辑统一收掉。
        bool one_shot = false;
        int track_id = 0;      // 目标轨道 id（第 10 轮：pattern 内音符 = 嵌套乐器轨 id）
        // 第 125 轮修正：逐音符参数（声像 / 表情）靠 CC 发送，而 CC 是**通道全局**的。
        // 同一拍位叠音时给每个需要 CC 的音符分配独立通道，CC 与 NoteOn 都走它，
        // 这样"调上面那个音符不影响下面那个"。没有 pan/expression 的音符仍是通道 1，
        // 不会改变普通和弦的发声行为。
        int channel = 1;
    };

    // 自动化曲线快照（第 9 轮 P2-6；Bug 修复：目标在快照构建期解析为节点 ID，
    // 音频线程不得读模型 _track_graphs 表——UI 线程增删轨道时 map 重排即悬垂崩溃）。
    struct AutomationSnapshot
    {
        int clip_id = 0;
        double start_beat = 0.0;
        double length_beats = 1.0;
        juce::String target;             // "bpm" / "timesig" / "track:<id>:volume|pan" / "plugin:<track>:<node>:<param>"
        int curve_mode = 0;              // 0=Step 1=Linear 2=Spline
        // 第 158 轮：带张力的关键点（每段自己的渐变，FL 式控制点）。
        std::vector<AutomationKey> keys;   // (相对拍, 值 0..1, 张力 -1..1)
        // 目标解析结果（快照构建期填充；音频线程仅经 MixEngine 锁保护 API 使用）。
        MixNodeID target_out_node = kInvalidNodeID;    // "track:" 目标的 TrackAudioOut 节点
        MixNodeID target_plugin_node = kInvalidNodeID; // "plugin:" 目标的插件节点
        // 第 38 轮：推子成了普通节点 → "track:<id>:volume|pan" 优先落到**推子节点**。
        // 只存**节点 ID**（与 target_plugin_node 同理：图可能在两次快照重建之间被重建，
        // 存裸指针就会变悬垂指针）；音频线程经 MixEngine 的带锁 API 写入。
        MixNodeID target_fader_node = kInvalidNodeID;
        int target_fader_param = 0;                    // 0 = 音量, 1 = 声像
        // 第 50 轮（"写控制点时手动不该被自动化控制"）：本条曲线的**身份键**。
        // 打包成 (节点 ID << 32) | 参数下标 —— 音频线程拿它跟"用户正在拖哪个参数"
        // 只比一个 int64，不加锁、不解析字符串、不访问模型。
        // 0 = 无法打包（bpm / timesig 这类全局目标），永远不参与遮挡。
        juce::int64 key = 0;
        // 第 112 轮：宏驱动标记。
        //   >= 0 : 这是一条"宏 -> 参数"的虚拟曲线，值取自 _macro_values[macro_index]，
        //          不按 points 求值（绑定目标已在快照构建期解析好）。
        //   -2   : 这是一条"自动化 -> 宏"的控制曲线（target = "macro:<id>"），
        //          只把曲线值写入对应宏的 base_override，不写任何参数。
        //   -1   : 普通自动化曲线（默认）。
        int macro_index = -1;
        int macro_control_id = 0;    // macro_index == -2 时的目标宏 id
    };
    // 重建时填充；应用函数在 _snapshot_lock 外读取（UI 线程写入后原子可见性由锁保证）。
    std::vector<AutomationSnapshot> _automation_snapshots;

    // 第 112 轮：编译后的宏求值程序（消息线程 Compile，音频线程只读）。
    MacroProgram _macro_program;
    // 宏的当前值（0..1）：音频线程写、UI 线程读（百分比显示 / 宏窗口刷新）。
    std::array<std::atomic<float>, kMaxMacros> _macro_values;
    // 第 50 轮：正在被手动操作的自动化目标（0 = 没有）。消息线程写、音频线程读。
    std::atomic<juce::int64> _automation_override_key { 0 };
    // 第 56 轮：「● 写自动化」录制期间置位 → ApplyAutomationForBlock 直接返回
    // （录制时参数只由手决定，见 SetAutomationWriting 的说明）。
    std::atomic<bool> _automation_writing { false };

    //==========================================================================
    // 第 52 轮：插件原生界面的参数手势通道（音频线程 → 消息线程）。
    //
    // 打包成**一个** int64（跨线程只传一个原子量，避免撕裂）：
    //   bit63      = 1 表示"手势开始"，0 表示"手势结束"
    //   bit62..32  = 节点 ID（我们的节点 ID 都很小，31 位足够）
    //   bit31..0   = 参数下标
    //   0          = 没有待处理事件（node 永远 > 0，所以合法事件一定非 0）
    std::atomic<juce::int64> _pending_plugin_gesture { 0 };
    // 当前是否有插件手势在进行（0 = 无）—— 录制"跟着手写"要用。
    std::atomic<juce::int64> _plugin_gesture_active_key { 0 };
    // 自动化快照目标解析（UI 线程；仅缓存节点 ID，音频线程不得读模型拓扑）。
    void ResolveAutomationTargets (AutomationSnapshot& snap) const;
    // 第 112 轮：宏绑定 -> 虚拟自动化快照（消息线程，Rebuild 末尾调用）。
    void BuildMacroSnapshots();
    // 每块渲染前应用自动化（实时回调与离线导出共用）。
    void ApplyAutomationForBlock (double block_start_beat) noexcept;

    // （第 50 轮的自动化遮挡接口在上方 public 区，见 SetAutomationOverrideForTarget。）

    // 第 16 轮：把音符快照的力度/声像推给各轨 TrackAudioOut（宿主侧音符表情）。
    // 锁序：_snapshot_lock -> _graph_lock（本函数在 _snapshot_lock 内被调用，
    // 与既有 UpdateTrackOutParams 的顺序一致，不会反向）。
    void PushNoteExpressionToGraph();
    // 第 16 轮：渲染前把"本块起点拍 + 每拍采样数"写进各 TrackAudioOut，
    // 供其选择本块生效的音符表情。实时回调与离线导出都要调用。
    void UpdateTrackBlockContext (double block_start_beat, double block_end_beat,
                                  int num_samples) noexcept;

    // 第 150 轮：离线渲染只有**一份**实现。第 98 轮的 TestRenderBlockToBuffer 与
    // TestRenderBlockOfflineStereo 曾各自抄一遍同样的阶段顺序，结果实测同一状态下
    // 一个出 0.5、一个恒 0（两条"同构"代码分叉，谁也说不清哪条是真链路）。
    // 现在两个钩子都调这里，探针测到的必然是用户听到的那条路径。
    void RenderBlockInto (juce::AudioBuffer<float>& block, int num_samples);

    // 展平 pattern 内部乐器轨音符（绝对拍，含 pattern 循环重复；_snapshot_lock 内调用）。
    // 第 10 轮：只展平指定嵌套轨道（pattern 内乐器轨 = 独立混音轨）。
    void FlattenPatternTrackNotes (int clip_id, int pattern_track_id, double base_beat,
                                   double clip_span, double pattern_length,
                                   std::vector<NoteSnapshot>& out, int depth);

    // pattern 内嵌套轨道的可听性（嵌套静音/独奏规则 + 父 pattern 轨道主树可听性）。
    bool IsNestedTrackAudible (const juce::ValueTree& pattern_track, int pattern_clip_id) const noexcept;
    // 同步全部 pattern 内嵌套轨道的混音图（第 10 轮：嵌套轨道 = 完整轨道，
    // 有独立节点图/插件/路由；pattern 轨道自身是纯容器，不参与混音）。
    void SyncAllPatternTrackGraphs();
    // 该树是否位于某个 pattern 的 PatternData 子树内（UI 线程）。
    static bool IsInsidePatternData (const juce::ValueTree& tree);

    // 按插件信息创建实例（内置乐器 / VST3 + 状态恢复）；失败返回 nullptr 与错误信息。
    std::unique_ptr<juce::AudioProcessor> CreatePluginInstanceFromInfo (
        const MixNodePluginInfo& info, juce::String& error);


    // 捕获插件节点当前状态到模型（加载后默认状态 / 保存前全量捕获共用）。
    void CaptureNodePluginState (MixNodeID node_id, int track_id, NodeGraphModel& graph_model,
                                 const juce::String& plugin_name,
                                 const juce::String& plugin_format,
                                 const juce::String& plugin_identifier, int plugin_uid);

    // 查找该轨道的 PluginInstrument 节点；不存在则创建并接入默认路由。
    MixNodeID FindOrCreateInstrumentNode (int track_id, NodeGraphModel& graph_model,
                                          const juce::String& title);

    // 全图插件状态捕获辅助：查找节点所属轨道。
    int FindTrackOfNode (MixNodeID node_id) const noexcept;

    // 按模型插件信息恢复一条乐器轨的插件（工程加载用）。
    juce::String RestorePluginToTrack (int track_id);

    // 试听片段数据（第 4 轮）：构建一次后供音频线程读取（_snapshot_lock 保护）。
    struct AuditionClipData
    {
        bool is_midi = false;                 // MIDI 片段（音符经轨道乐器链播放）
        bool is_pattern = false;              // pattern 片段（内容循环播放）
        double loop_beats = 16.0;             // 循环长度（片段长度）
        // 第 141 轮：片段在时间轴上的起点 —— 试听时按它查"这一段的速度"。
        double clip_start_beat = 0.0;
        double pattern_length = 0.0;          // pattern 内容循环长度
        std::shared_ptr<juce::AudioBuffer<float>> buffer;   // 音频片段缓冲
        double source_sample_rate = 44100.0;
        std::vector<TrackClipPlaybackData> pattern_clips;   // pattern 展平音频内容
        std::vector<NoteSnapshot> notes;      // MIDI 片段音符（相对片段起点）
    };

    // 试听渲染（音频线程）：推进试听播放头并混合内容/投递 MIDI。
    // 第 126 轮：鼓机格子试听渲染（叠加到主输出，播完自动停）。
    void RenderDrumPreview (float* const* output_channel_data, int num_output_channels,
                            int num_samples) noexcept;
    void RenderAudition (float* const* output_channel_data, int num_output_channels,
                         int num_samples) noexcept;

    // 轨道源快照：该轨解码片段。
    //
    // 第 18 轮（崩溃/卡顿修复）：内容用 shared_ptr 发布——音频线程在
    // TrackSourceProcessor::processBlock 开头短锁拷贝一份 shared_ptr 后即解锁，
    // 整个渲染期间不再持 _snapshot_lock（旧实现持锁渲染整块，导致：
    //   ① 播放中改音符/移片段时消息线程被音频块阻塞（界面卡死）；
    //   ② _snapshot_lock 与 MixEngine::_graph_lock 反向获取死锁；
    //   ③ 快照被 clear 时音频线程读到已释放的 vector 缓冲 = 访问违例崩溃）。
    // 快照对象发布后**不再修改**：重建时构造新对象再换指针。
    // 第 98 轮：WSOLA 时间伸缩缓存（只在消息线程读写，音频线程只看结果快照）。
    struct StretchedClipCache
    {
        double ratio = 1.0;
        const void* source_key = nullptr;   // 原始解码 buffer 的地址
        int source_samples = 0;
        std::shared_ptr<juce::AudioBuffer<float>> buffer;
    };
    using TrackClipSnapshotPtr = std::shared_ptr<const TrackClipSnapshot>;

    //==========================================================================
    // 第 18 轮：**音频线程只允许接触以下入口**（全部内部短锁 / 只读原子）。
    // 核心约定：音频回调不得访问 ProjectModel（ValueTree）、不得访问
    // MixEngine 的 map（_env_trigger_states / _engine_nodes），也不得在渲染
    // 期间持 _snapshot_lock（见本文件内注释）。
    // 取某轨片段快照（拷贝 shared_ptr 后立即解锁；快照对象不可变）。
    TrackClipSnapshotPtr CopyTrackClips (int track_id) const;
    // 取某轨 env 触发状态（拷贝 shared_ptr 后立即解锁）。
    std::shared_ptr<EnvTriggerState> CopyTrackEnvTrigger (int track_id) const;
    // 取某轨 TrackAudioOut 处理器（第 19 轮：读处理器指针缓存，短锁；
    // 音频线程不用它做图查询——见 _track_out_processors 的成员注释）。
    TrackOutProcessor* GetTrackOutProcessorCached (int track_id) const noexcept;
    // 音频线程写播放头的唯一出口（只写原子量，不碰模型）。
    void StoreRenderPlayhead (double beats) noexcept;

    // 预解码数据缓存（UI 线程读写，snapshot 重建时读取）。
    std::map<int, std::shared_ptr<juce::AudioBuffer<float>>> _decoded_clips;
    std::map<int, double> _clip_sample_rates;
    // 第 81 轮：时间线画波形用的峰值包络缓存（解码/提交时算好，见 GetClipPeaks）。
    std::map<int, std::shared_ptr<const std::vector<float>>> _clip_peaks;

    juce::AudioPluginFormatManager _plugin_format_manager;
    int _plugin_format_vst3_index = -1;

    ProjectModel& _model;
    juce::AudioDeviceManager _device_manager;
    juce::AudioFormatManager _format_manager;
    juce::CriticalSection _snapshot_lock;
    // 全局混音图（第 1 轮起）：音频回调内渲染，拓扑由 UI 线程同步。
    MixEngine _mix_engine;

    //==========================================================================
    // 第 26 轮：**输入这条边**（MIDI 输入 / 节拍器 / 音频输入）
    //
    // 三条硬约束：
    //   · 系统 MIDI 回调来自**别的线程**，它只能往下面的无锁环形缓冲写；
    //   · 音频线程只读环形缓冲 + 只读原子量，不加锁、不碰模型；
    //   · 所有开关都是原子量，UI 线程随时可改。
    //==========================================================================
    // MIDI 输入环形缓冲（SPSC：系统 MIDI 线程写、音频线程读）。
    // 为什么不用 juce::MidiMessageCollector：它内部用 CriticalSection，
    // 会在音频线程上加锁（本工程明令禁止）。
    struct MidiInputEvent
    {
        double timestamp_ms = 0.0;   // 系统时间（毫秒）
        juce::uint8 data[3] = { 0, 0, 0 };
        int size = 0;
    };
    static constexpr int kMidiInputRingSize = 512;
    std::array<MidiInputEvent, kMidiInputRingSize> _midi_in_ring {};
    std::atomic<int> _midi_in_write { 0 };
    std::atomic<int> _midi_in_read { 0 };
    std::atomic<bool> _midi_input_enabled { false };
    std::atomic<int> _midi_input_target_track { 0 };   // 0 = 不投递
    std::atomic<juce::uint64> _midi_input_event_count { 0 };
    // 第 33 轮：多设备（vector + 名字表都只由消息线程触碰）。
    std::vector<std::unique_ptr<juce::MidiInput>> _midi_input_devices;
    juce::StringArray _midi_input_device_names;        // 已打开设备名（与 devices 一一对应）
    juce::StringArray _midi_input_identifiers;         // 要求打开的 identifier（重扫用）

    // 第 33 轮：力度曲线 + 最近输入（原子，供 UI/测试读）。
    std::atomic<int> _midi_velocity_curve { 0 };       // MidiVelocityCurve
    std::atomic<int> _midi_velocity_fixed { 100 };     // 1..127
    std::atomic<int> _midi_last_velocity { 0 };
    std::atomic<int> _midi_last_note { -1 };
    std::atomic<int> _midi_last_channel { 0 };
    std::atomic<int> _midi_last_cc { -1 };
    std::atomic<int> _midi_last_cc_channel { 0 };
    std::atomic<int> _midi_last_cc_value { 0 };
    std::atomic<juce::uint32> _midi_last_activity_ms { 0 };
    std::atomic<juce::uint32> _midi_cc_capture_count { 0 };

    // 第 33 轮：CC 映射表。消息线程写、系统 MIDI 线程读 → 用一把小锁保护
    // （**不是**音频线程的路径，所以这里加锁是允许的；音频线程依然不碰它）。
    mutable juce::CriticalSection _midi_map_lock;
    juce::Array<MidiCcMapping> _midi_cc_mappings;

    // MIDI 线程 -> 消息线程：CC 映射结果的无锁 SPSC 队列（固定容量，满了丢弃）。
    // 第 51 轮：kind 4 = `plugin:<轨>:<节点>:<参数>`（节点参数，归一化 0..1），
    // 由 node_id / param_index 携带目标（消息线程再落值）。
    struct MidiCcEvent
    {
        int kind = 0;
        int track_id = 0;
        int node_id = 0;
        int param_index = -1;
        float value = 0.0f;
    };
    static constexpr int kMidiCcQueueSize = 256;
    std::array<MidiCcEvent, kMidiCcQueueSize> _midi_cc_queue {};
    // 第 51 轮：最近推动过的控制器（"检测最近改变"用）。MIDI 线程写 / 消息线程读，
    // 与 _midi_cc_mappings 共用 _midi_map_lock（同一个 MIDI 线程、同一把锁，无新增竞争）。
    juce::Array<RecentMidiControl> _recent_midi_controls;
    std::atomic<int> _midi_cc_write { 0 };
    std::atomic<int> _midi_cc_read { 0 };

    // 第 40 轮：待落地的弯音轮值（0..16383；-1 = 无）。
    // 音频/MIDI 线程只写它，消息线程在 ProcessMidiCcMappings 里取走并写节点参数。
    std::atomic<int> _pending_pitch_wheel { -1 };
    std::atomic<int> _pending_cc7  { -1 };
    std::atomic<int> _pending_cc10 { -1 };

    // 第 33 轮：主输出音量（最后一级；独立于工程）。
    std::atomic<float> _master_gain { 1.0f };

    //==========================================================================
    // 第 34 轮：录制缓冲（音频线程写 / 消息线程读；固定容量，满了丢弃并置标记）
    //==========================================================================
    // 一个已配对的音符（NoteOn -> NoteOff 在音频线程侧配好，消息线程只需换算）。
    struct RecordedNote
    {
        juce::int64 start_sample = 0;    // 相对录制起点的采样位置
        juce::int64 length_samples = 0;
        juce::uint8 pitch = 0;
        juce::uint8 velocity = 0;        // 已是力度曲线后的值（与听到的一致）
    };
    // 每块一条标记：把"采样位置"映到"播放头拍位置"。用它可以精确换算音符的拍
    // 位置（BPM 自动化下也准；循环回绕由标记自身表达，不需要额外判断）。
    struct RecordBlockMark { juce::int64 sample_pos = 0; double beat_pos = 0.0; };

    static constexpr int kRecordNoteCapacity = 4096;      // ≈ 4096 个音符
    static constexpr int kRecordBlockCapacity = 8192;     // 每块一条标记 ≈ 95 秒（512 样块）
    // ★ 为什么用 vector 而不是内联 array：AudioEngine 在测试里是**栈上**构造的
    //   （`AudioEngine engine { model };`），几十万字节的内联成员会直接把 1MB 栈撑爆
    //   —— 实测表现为启动即 `0xC00000FD`（STATUS_STACK_OVERFLOW），连 main 都进不去。
    //   容量在构造时一次性分配、之后**永不改变**，所以音频线程拿到的指针稳定，
    //   "不分配"的铁律依然成立。
    std::vector<RecordedNote> _record_notes;
    std::atomic<int> _record_note_count { 0 };

    // 第 103 轮 e：后台 MIDI 捕获环形缓冲（与正式录制缓冲完全独立）。
    // 容量取 2 的幂，索引用位与。每个槽自带 seq：写侧先把 seq 置 0、填完数据
    // 再 release-store 序号；消息线程读时 seq 前后各校验一次（双读），因此真
    // MIDI 线程 + 虚拟键盘消息线程并发写也不会读到半写槽。
    // 用堆上固定数组：含 atomic 成员的 vector 无法 resize；也不能内联，否则
    // 栈上构造的 AudioEngine 会被撑爆（第 34 轮同款教训）。
    struct CaptureEvent
    {
        std::atomic<juce::uint32> seq { 0 };
        double time_ms = 0.0;
        int    pitch = 0;
        int    velocity = 0;
        bool   note_on = false;
    };
    static constexpr int kCaptureCapacity = 4096;   // 2 的幂
    std::unique_ptr<CaptureEvent[]> _capture_ring;
    std::atomic<juce::uint64> _capture_write { 0 };
    std::atomic<int> _last_captured_note_count { 0 };
    // 第 105 轮：录制目标（消息线程专用，见 SetRecordTargets）。
    std::vector<int> _record_midi_target_ids;
    std::vector<int> _record_audio_target_ids;
    std::vector<RecordBlockMark> _record_blocks;
    std::atomic<int> _record_block_count { 0 };
    std::atomic<bool> _record_enabled { false };
    std::atomic<bool> _record_flushed { true };        // 音频线程已收尾（在响音符已关）
    std::atomic<bool> _record_overflow { false };      // 容量用尽丢弃过内容
    std::atomic<bool> _record_target_armed { false };  // 目标轨是否 armed（消息线程维护）
    std::atomic<int> _record_target_track { 0 };       // 录制开始时冻结的目标轨
    std::atomic<int> _last_recorded_clip_id { 0 };
    // 录制起点快照（消息线程写、音频线程读；用 _record_enabled 的 release/acquire 同步）。
    bool _record_loop_active = false;
    double _record_loop_start = 0.0;
    double _record_loop_end = 0.0;
    // 以下为**音频线程私有**（只有音频回调读写，不需要原子）。
    juce::int64 _record_sample_pos = 0;
    struct RecordOpenNote { juce::int64 start_sample = 0; int velocity = 0; bool active = false; };
    std::array<RecordOpenNote, 128> _record_open_notes {};   // 按音高索引（v1 单通道）
    bool _record_was_active = false;
    // 消息线程侧：延迟重试的守卫（析构后定时回调不得再碰 this）。
    bool _record_start_pending = false;
    std::shared_ptr<std::atomic<bool>> _record_retry_alive;

    //==========================================================================
    // 第 54 轮（用户要求"音频录制"）：**音频输入 -> WAV -> 音频片段**。
    //
    // 骨架与 MIDI 录制完全一致（第 34/35 轮那套，已在线跑通）：
    //   ① 容量**构造期一次性分配**，之后指针永不改变（音频线程只写，不分配）；
    //   ② 音频线程只写样本 + 用 release 发布长度，消息线程 acquire 读；
    //   ③ 消息线程排空后写盘 + AddAudioClip + LoadAudioClip。
    // 与 MIDI 录制的区别只有两点：录的是输入样本（不是音符）、落片段用 WAV 文件。
    //
    // 容量：4M 采样/声道 ≈ 83 秒 @48kHz（超出部分丢弃并置 overflow 标志）。
    // 为什么是 vector 而不是内联数组：AudioEngine 在测试里是**栈上**对象
    //（同 _record_notes 的教训，见下方注释）。
    //==========================================================================
    static constexpr int kAudioRecordCapacitySamples = 4 * 1000 * 1000;
    std::vector<float> _audio_record_ch0;
    std::vector<float> _audio_record_ch1;
    std::atomic<int> _audio_record_length { 0 };        // 已采集采样数（release 发布）
    std::atomic<bool> _audio_record_enabled { false };
    std::atomic<bool> _audio_record_target_armed { false };
    std::atomic<int> _audio_record_target_track { 0 };
    std::atomic<double> _audio_record_start_beat { 0.0 };   // 音频线程首次写入时置位
    std::atomic<bool> _audio_record_started { false };
    std::atomic<bool> _audio_record_overflow { false };
    //--------------------------------------------------------------------------
    // 第 149 轮：循环录音（多 take）。
    //   · _loop_record_enabled：用户开关（下次录音生效）；
    //   · _audio_record_loop_record / _audio_record_loop_*_beat：本次录音的
    //     快照（SetRecordEnabled 写、音频线程读，经 _audio_record_enabled 的
    //     release/acquire 同步 —— 与上面的采集门控同一套约定）；
    //   · _audio_record_lap_*：每圈**边界采样位置**。音频线程在采集流里顺手
    //     标记（采集本身不断流，圈与圈天然无缝）；消息线程停止后按边界把
    //     同一条采集流切成多份 WAV。发布方式与 _record_blocks 相同：
    //     先写数据、release 发布计数，消息线程 acquire 读取。
    //--------------------------------------------------------------------------
    static constexpr int kMaxLoopRecordTakes = 32;
    std::atomic<bool> _loop_record_enabled { false };
    std::atomic<bool> _audio_record_loop_record { false };
    std::atomic<double> _audio_record_loop_start_beat { 0.0 };
    std::atomic<double> _audio_record_loop_end_beat { 0.0 };
    juce::int64 _audio_record_lap_bounds[kMaxLoopRecordTakes] = {};
    std::atomic<int> _audio_record_lap_count { 0 };
    std::atomic<int> _last_loop_record_takes { 0 };
    // 本次录制是音频还是 MIDI（消息线程决策：armed 的是音频轨 → 录音频）。
    bool _record_is_audio = false;
    juce::int64 _audio_record_pos = 0;   // **音频线程私有**
    // 第 55 轮：音频录制**为什么没成**（空 = 成功/未录制）。UI 用它给用户一个明确答复，
    // 而不是"按了没反应"。
    juce::String _last_audio_record_error;
    // 第 57 轮：非致命但需要用户知道的（片段照常落，例如"录到的是静音"）。
    juce::String _last_audio_record_warning;

    // 节拍器（click 直接叠加在设备输出上，不走节点图 —— 避免影响序列化）。
    std::atomic<bool> _metronome_enabled { false };
    std::atomic<float> _metronome_gain { 0.25f };
    std::atomic<int> _metronome_beats_per_bar { 4 };
    // 以下三个是**音频线程私有**状态（只有回调读写，不需要原子）。
    double _metronome_last_beat = -1.0;
    int _metronome_click_samples_left = 0;
    int _metronome_click_elapsed = 0;
    bool _metronome_click_accent = false;
    double _metronome_click_phase = 0.0;
    // 第 28 轮：预备拍期间的"虚拟拍点游标"。预备拍要冻结播放头（只响 click、
    // 不推进音乐），但 click 必须一拍一拍往外走，所以这里自己带一个游标，
    // 每块 += num_samples / samples_per_beat。同样是音频线程私有。
    double _metronome_count_in_beat = 0.0;
    // 预备拍（录音前空数）：> 0 时只响 click、播放头冻结。
    std::atomic<int> _count_in_beats_left { 0 };
    // 消息线程请求"重新对齐节拍器拍点"（_metronome_last_beat 只能音频线程写）。
    std::atomic<bool> _metronome_reset_requested { false };
    // 设备输入缓冲只读视图（音频回调每块更新，供图里的"音频输入"节点读取）。
    std::atomic<int> _device_input_channels { 0 };

    // 轨道源快照：track_id -> 片段快照（_snapshot_lock 保护发布，
    // 音频线程经 CopyTrackClips 短锁取 shared_ptr；快照对象本身不可变）。
    std::map<int, TrackClipSnapshotPtr> _source_snapshots;
    // 第 98 轮：clip_id -> 时间伸缩后的 buffer（不变调播放用）。
    std::map<int, StretchedClipCache> _stretched_clips;
    // 第 148 轮：BPM 变化防抖（拖 BPM 滑杆每秒几十次，全量 WSOLA 不能逐次跑）。
    // 置脏 + 100ms 单发定时器，停止拖动 100ms 后才做一次重伸缩。
    std::atomic<bool> _tempo_stretch_dirty { false };
    // 第 150 轮：none（不变速）片段长度刷新重入保护（消息线程）。
    std::atomic<bool> _refreshing_lengths { false };
    //==========================================================================
    // 第 156 轮（用户："现在用 Auto 变 BPM 会导致不变速不变调的音频片段也出问题"）：
    // none（不变速）片段的音频秒数是固定的，拍长 = 秒数 × BPM / 60 —— 工程 BPM
    // 一变，拍长就必须重算。旧实现只在"根 BPM 变化"的防抖定时器里刷新，
    // BPM 自动化走的是原子量路径，永远刷不到 → 播放头在音频播完之前就越过片段
    // 末尾（听感：片段被提前切断 / 后面留白）。
    // 现在 SyncModelFromEngine（消息线程 ~60Hz）里按 250ms 节流补一次。
    // 只在消息线程读写，不需要原子。
    //==========================================================================
    double _none_length_bpm = 0.0;      // 上次刷新时的有效 BPM
    double _none_length_ms = 0.0;       // 上次刷新的时间戳（节流用）
    // 超出 WSOLA 量程被夹住的片段 id：每个片段只提示一次，回到量程内清除
    // （再出界再提示）。仅消息线程（快照重建期）访问。
    std::set<int> _stretch_clamp_warned;
    // 第 18 轮：轨道 env 触发状态（shared_ptr，随 AudioIn 节点一起注入处理器）；
    // 音频线程不再访问 MixEngine 的 env map（那条路径会与 UI 线程并发改写 map）。
    std::map<int, std::shared_ptr<EnvTriggerState>> _track_env_triggers;
    // 第 19 轮（崩溃修复）：轨道输出**处理器指针**缓存（track -> TrackOutProcessor*）。
    //
    // 为什么必须是处理器指针而不是节点 ID：音频线程每块要推音符表情/块上下文，
    // 若只缓存节点 ID，就得在音频线程调用 MixEngine::GetTrackOutProcessor(node_id)
    // 去图里查处理器——而 UI 线程增删轨道 / 重同步图时会 removeNode 并销毁该处理器。
    // 两者并发 = 音频线程拿到刚被删除的处理器指针 → **内存踩踏**，表现为随机崩溃
    // （实测 ConcurrencyTest 的"播放中编辑"压力场景每 2-3 次复现一次，
    //  崩溃点漂移、加一句 printf 就可能不复现 —— 典型非确定性破坏）。
    // 现在指针在**快照重建时（UI 线程）**一次性解析并填入，音频线程只读缓存。
    // 生命周期：处理器由图拥有；节点删除时同步把这里的表项清掉（见 RebuildPlaybackSnapshot
    // 的 clear + 重新填充，以及 valueTreeChildRemoved 里的 RemoveTrackFromMixGraph）。
    std::map<int, TrackOutProcessor*> _track_out_processors;
    // MIDI 片段音符快照：track_id -> 音符列表（_snapshot_lock 保护）。
    std::map<int, std::vector<NoteSnapshot>> _note_snapshots;

    //==========================================================================
    // 第 136 轮（性能）：快照期建一次的 "音高 -> 音符指针（按开始拍升序）" 索引。
    //
    // 旧实现每个音频块、每条轨都要现建一个 std::map，再对每个音高的 vector 做
    // stable_sort —— 音符越多、块率越高越贵，而且**全部在音频线程上分配内存**。
    // 现在 RebuildPlaybackSnapshot 末尾建好，音频线程只读指针；指针指向
    // _note_snapshots 里的元素，两者同一次重建内一起失效，不存在悬垂窗口。
    //==========================================================================
    std::map<int, std::map<int, std::vector<const NoteSnapshot*>>> _note_pitch_index;
    void BuildNotePitchIndex();
    //==========================================================================
    // 第 126 轮：片段级 CC 曲线快照（track_id -> 该轨所有片段的曲线）。
    // 拍位已经换算成**绝对拍**；播放侧每块起点求值一次就发 CC。
    // ========================================================================
    struct CcCurveSnapshot
    {
        int cc = 11;
        std::vector<august::CcPoint> points;
    };
    std::map<int, std::vector<CcCurveSnapshot>> _cc_curve_snapshots;
    // 每个 (轨道, CC) 上一次发出去的值：避免每块重复发同一个值。
    std::map<long long, int> _last_cc_sent;
    // 第 126 轮：本块的曲线调制（gain / pan），音频线程复用同一张表避免分配。
    std::map<int, std::pair<float, float>> _curve_mod_block;
    // 乐器轨 ID 列表（_snapshot_lock 保护，调度器用）。
    std::vector<int> _instrument_track_ids;
    // 轨道"预期出声"快照：track_id -> 该轨此刻是否预期有声音
    // （第 30 轮语义升级：不止 mute/solo 可听性，**音量为 0 同样算不出声**）。
    // 静音看门狗用它区分"该响却没响"（真故障）与"本来就不会响"
    // （静音轨/零音量轨在放音符）。(_snapshot_lock 保护)
    std::map<int, bool> _track_expected_sound_snapshot;
    // 第 129 轮（用户："有的插件如弦乐懂 CC，不能一律不发"）：
    // track_id -> 该轨的 CC7/10/11 是否由**宿主**代管。
    //   · 内置乐器不懂 CC → 宿主代管（曲线变成声像/增益，旋钮可见）；
    //   · 第三方插件（弦乐等）会响应 CC → **不代管**，CC 原样发给插件，
    //     避免"宿主推一次 + 插件再推一次"的双重作用。
    // 快照重建时（消息线程）算好，音频线程只读。
    std::map<int, bool> _track_host_cc_snapshot;
    // 布局版本号：仅轨道/片段结构变化（增删、移动、改长）时 +1；
    // 音符编辑不递增——编辑钢琴窗不应打断正常播放（音频线程据此重置音符调度）。
    std::atomic<juce::uint32> _layout_version { 0 };
    juce::uint32 _last_layout_version_seen = 0;

    // 导出诊断（第 23 轮）：累计投递给插件的 MIDI 事件数。
    // 用途：区分"音符被重复触发/只发 NoteOn 不发 NoteOff"（事件数随块数线性增长的
    // 异常）与"音符调度正常但电平/插件状态有问题"。只在导出日志里读取。
    std::atomic<juce::uint64> _diag_midi_events_total { 0 };
    // 第 30 轮（看门狗误伤修复）：只累计**进了"预期出声"轨道**的 MIDI 事件。
    // 旧门控用上面的总数判定"本该有声"，结果静音轨/零音量轨在放音符时也被当成
    // "该响却没响"，触发自愈（重建整图 + 重开设备 = 可听见的卡顿）——
    // 用户现场日志 `silent output for 96~152 blocks` 反复出现就是这个原因。
    std::atomic<juce::uint64> _diag_expected_sound_midi_events_total { 0 };

    // 最近一次导出的统计（只在 UI/导出线程写读，不需要原子）。
    ExportStats _last_export_stats;

    //==========================================================================
    // 第 146 轮：交付管线的运行期状态（导出/冻结共用的"旋钮"）。
    //==========================================================================
    // 导出响度标准化目标（0 = 关闭；-14 = 流媒体）。UI 在导出前设置。
    std::atomic<double> _export_loudness_target { 0.0 };
    // 第 162 轮：迳限渲染范围（bounce）。
    std::atomic<double> _render_range_start { -1.0 };
    std::atomic<double> _render_range_end { -1.0 };
    // 分轨/冻结渲染：强制旁通主限幅器、且**不做**整段峰值归一化（要原始信号）。
    std::atomic<bool> _export_raw_mode { false };
    // 冻结渲染：忽略"只导出循环片段"设置（冻结永远是整曲）。
    std::atomic<bool> _export_force_full_song { false };
    // 分轨导出：>0 时只让该轨进入渲染（配合输出静音门使用，不改模型）。
    std::atomic<int> _render_solo_track_id { 0 };
    // 第 146 轮：导出"只导循环片段"时播放头是 0 基的，而冻结 WAV 从 0 拍起，
    // 这里补上循环起点（实时路径恒为 0）。
    std::atomic<double> _frozen_beat_offset { 0.0 };

    // 冻结轨的渲染快照（_snapshot_lock 保护发布；音频线程短锁取 shared_ptr）。
    std::shared_ptr<const std::vector<FrozenTrackRender>> _frozen_render_snapshot;
    // MIDI 调度用：冻结轨不投递音符（乐器已被烘焙进 WAV）。
    std::shared_ptr<const std::set<int>> _frozen_track_set;
    // 冻结 WAV 的解码缓存（消息线程访问）。
    std::map<int, std::shared_ptr<juce::AudioBuffer<float>>> _frozen_buffers;
    std::map<int, double> _frozen_buffer_rates;
    // 指纹失配缓存（消息线程；轨道行"❄?"用）。UI 每帧查询的是这张表，不现算哈希。
    std::map<int, bool> _frozen_stale;

    // 正在发声的片段音符：track_id -> note_id -> pitch（仅音频线程访问）。
    std::map<int, std::map<int, int>> _active_clip_notes;
    // 第 115 轮：各轨曾触发过的 one-shot 音高（清场时按音高发一次 NoteOff）。
    std::map<int, std::set<int>> _active_one_shot_pitches;
    // 测试/预览音符（UI 线程访问）。
    std::map<int, int> _active_test_notes;
    std::map<int, int> _preview_notes;

    // 试听状态（第 4 轮）：UI 线程设置，音频线程只读。
    std::atomic<bool> _audition_active { false };
    std::atomic<int> _audition_track_id { -1 };
    std::atomic<int> _audition_clip_id { -1 };
    // 试听播放头（拍，相对片段起点；音频线程推进，循环于片段长度）。
    double _audition_beat = 0.0;
    double _audition_loop_beats = 16.0;
    // 试听中的音符（note_id -> (track_id, pitch)；仅音频线程访问）。
    std::map<int, std::pair<int, int>> _audition_active_notes;
    // 试听片段的快照（_snapshot_lock 保护；构建时填充，供音频线程读取）。
    std::unique_ptr<AuditionClipData> _audition_clip_data;

    // 第 71 轮：文件浏览器的音频文件试听（自带锁，不参与 _snapshot_lock 锁序）。
    // 音频线程在 RenderAuditionAudio 之后把它叠加到主输出。
    AudioFilePreview _file_preview;

    // 第 126 轮：鼓机格子试听（播一次解码缓冲；自带锁，只有 Start/Render 短暂持有）。
    juce::CriticalSection _drum_preview_lock;
    std::shared_ptr<juce::AudioBuffer<float>> _drum_preview_buffer;
    double _drum_preview_rate = 44100.0;
    int _drum_preview_pos = 0;
    bool _drum_preview_active = false;

    // 渲染共享状态镜像（注入 TrackSourceState）。
    std::atomic<bool> _render_playing { false };
    std::atomic<double> _render_bpm { 120.0 };
    // 第 150 轮：根 BPM 的原子镜像（消息线程写）。每块先写进 _render_bpm，
    // 自动化命中时再覆盖 —— "BPM 只由自动化决定，无自动化段 = 顶栏根值"。
    std::atomic<double> _root_bpm { 120.0 };
    // 第 141 轮：速度/拍号地图快照（_snapshot_lock 保护；音频线程短锁取指针）。
    // 第 150 轮起它只提供拍号（num/den），不再提供 BPM 权威。
    std::shared_ptr<const TempoMap> _tempo_map_snapshot;
    // 节拍器重音基准：当前拍号段从哪一拍开始、一小节多少拍（跨拍号变化时
    // 小节号不会错位；用 double 是为了 7/8 这类非整数拍小节）。
    std::atomic<double> _metronome_bar_origin { 0.0 };
    std::atomic<double> _metronome_bar_length { 4.0 };
    // 第 83 轮（用户 17："让自动化能够实现变拍，网格自动变"）：
    // 自动化曲线在**音频线程**只写这两个原子量，由 SyncModelFromEngine（消息线程）
    // 搬进模型；模型一变，时间线/标尺的 GetBeatsPerBar() 与网格线自动跟着变。
    // 绝不能在音频线程写 ValueTree（硬约束 #1）。
    std::atomic<int> _render_time_sig_num { 4 };
    std::atomic<int> _render_time_sig_den { 4 };
    // 第 18 轮：Song 模式播完（音频线程置位，消息线程消费后清位）。
    std::atomic<bool> _playback_finished { false };

    // 主输出波形捕获（音频线程写，UI 线程读）。
    static constexpr int kWaveformBufferSize = 8192;
    mutable juce::CriticalSection _waveform_lock;
    std::vector<float> _waveform_left;
    std::vector<float> _waveform_right;
    int _waveform_size = 0;
    double _waveform_sample_rate = 44100.0;

    static constexpr juce::uint32 kMinReopenIntervalMs = 500;
    bool _device_open = false;
    // 第 15 轮（用户问题 6）：_playing 由 UI 线程写、音频线程读（决定是否推进
    // 播放头/调度音符），非原子读写属数据竞争；改为原子量，并修正在
    // SetPlaying 里"先写 _playing 再写 _render_playing"造成的瞬时不一致。
    std::atomic<bool> _playing { false };
    bool _reopening_device = false;
    int _device_reopen_count = 0;
    juce::String _last_device_name;
    juce::String _last_device_error;
    juce::uint32 _last_device_change_reopen = 0;
    juce::String _last_load_error;
    juce::StringArray _load_warnings;
    // 第 139 轮：解码失败的音频片段（时间线画红色感叹号用）。
    std::set<int> _failed_audio_clip_ids;
    // 第 138 轮：逐插件的加载明细（可能卡死，所以只在消息线程、进入前调用）。
    std::function<void (const juce::String&)> _plugin_load_detail_hook;
    bool _skip_all_plugin_state = false;

public:
    // 内部用：有 hook 就通知一次（消息线程）。放在 public 是为了让
    // AudioEnginePlugins.cpp / AudioEngineRouteSync.cpp 都能直接调。
    void ReportPluginLoadDetail (const juce::String& text);

private:
    // 第 30 轮：已记录过"插件失效被跳过"的节点（每个节点每次运行只记一次，防刷屏）。
    // 旧代码在这里是静默跳过——用户只见"没声音"，日志里毫无线索。
    std::set<MixNodeID> _invalid_plugin_nodes_logged;
    // 第 140 轮（用户："有的插件死活找不到，它明明就在那里"）：
    // 上次加载失败被标记为失效的节点，**每个工程只重试一次**。
    // 旧行为是永远不重试 —— 于是用户把插件装回去/修好之后，工程里那个节点
    // 仍然是红的，只能手动替换。重试一次成本很低（一次扫包），
    // 失败了再标回去，不会反复卡启动。
    std::set<MixNodeID> _plugin_retry_attempted;
    std::atomic<double> _playhead_beats { 0.0 };
    // 第 51 轮（跳转挂音修复）：显式跳转请求 + 上一块终点。
    //   · _playhead_seek_pending：消息线程置位（见 SetPlayheadBeats），音频线程 exchange 取走；
    //   · _last_block_end_beat：音频线程自己维护，用来发现"本块起点 != 上一块终点"的
    //     隐式跳变（< 0 表示还没有过上一块）。两者任一成立 → 本块开头清一次在响音符。
    std::atomic<bool> _playhead_seek_pending { false };
    std::atomic<double> _last_block_end_beat { -1.0 };
    std::atomic<double> _loop_length_beats { 16.0 };
    // 用户循环区（第 7 轮 Pattern/Segment 播放）：启用时播放头在区内回绕。
    // 第 8 轮：循环边界不"快照在按下瞬间"——片段移动/改长时由模型监听实时刷新，
    // 播放中移动/改长片段不会错位。焦点片段 _focus_clip_id 保证只播放目标内容。
    std::atomic<bool> _user_loop_enabled { false };
    std::atomic<double> _user_loop_start { 0.0 };
    std::atomic<double> _user_loop_length { 16.0 };
    // 循环区间（第 19 轮，用户问题 9）：时间线标尺拖出的常驻循环区。
    // 与 _user_loop_* 分开：焦点循环只服务 Pattern/Segment，本组服务整曲编曲，
    // 停止播放后依然有效。_loop_region_enabled 仅在 start < end 时为 true。
    std::atomic<bool> _loop_region_enabled { false };
    std::atomic<double> _loop_region_start { 0.0 };
    std::atomic<double> _loop_region_end { 0.0 };
    // 焦点片段（Pattern/Segment 模式）：非 0 时只播放该片段（音频 + 音符）。
    std::atomic<int> _focus_clip_id { 0 };
    // 第 97 轮：听全部模式下用于"片段长度实时跟随"的片段 id（0 = 未启用）。
    std::atomic<int> _clip_loop_clip_id { 0 };
    // Song 模式：到达工程末尾时停止（而非回绕）。
    std::atomic<bool> _stop_at_end { false };
    std::atomic<int> _play_mode { 0 };

    // 已同步进引擎的 pattern 内嵌套轨道 id（第 10 轮；pattern 片段被删时据此清理）。
    std::set<int> _synced_pattern_track_ids;

    // 测试钩子（第 15 轮）：关闭 MIDI 事件排序修正，用于验证回归测试有效。
    bool _test_disable_midi_ordering_fix = false;

    //==========================================================================
    // 第 20 轮（用户问题 6）：音频路径健康监控的自愈状态。
    // 音频线程只做原子自增（绝不做图/锁/分配操作）；消息线程在 PollAudioHealth
    // 里读取并执行恢复。这正是"音频线程不许碰模型/图"约定的延续。
    std::atomic<int> _callback_crash_blocks { 0 };   // 被 SEH 静音的整块累计
    std::atomic<int> _silent_block_streak { 0 };     // 连续静音块（有回调在跑时）
    // 第 27 轮：静音看门狗的"本该有声"门控（见 kMidiActivityWindowBlocks）。
    // 第 30 轮：改看**预期出声轨**的计数器（_diag_expected_sound_midi_events_total）。
    // 这三个都是**音频回调私有**（只有音频回调读写，不加锁、不进消息线程）：
    //   _expected_sound_midi_total_seen 上一次看到的"预期出声 MIDI"投递总数
    //   _blocks_since_midi_activity     距上次"有该响的 MIDI 事件"过了多少块
    juce::uint64 _expected_sound_midi_total_seen = 0;
    int _blocks_since_midi_activity = 0;
    std::atomic<int> _audio_path_recoveries { 0 };   // 自愈触发次数
    juce::String _last_recovery_reason;              // 最近一次恢复原因（消息线程写）
    juce::uint32 _last_device_stop_ms = 0;           // 最近一次 audioDeviceStopped 的时刻
    // 音频回调心跳（毫秒时间戳）。音频线程每块写一次；消息线程用它判断
    // "设备打开着但回调已经不再发生"——这是"失去所有声音"最隐蔽的一类。
    std::atomic<juce::uint32> _last_callback_ms { 0 };
    std::atomic<int> _callback_blocks { 0 };
    // 自愈节流 + 测试钩子（强制重开设备，让恢复路径在无设备环境下可测）。
    std::atomic<juce::uint32> _last_recovery_ms { 0 };
    std::atomic<bool> _forced_recovery { false };
    // 第 22 轮（重开风暴修复）：连续自愈次数。音频路径恢复正常后由
    // PollAudioHealth 清零；连续自愈时指数退避，保证"恢复本身触发下一次恢复"
    // 这类自激环路不会变成每 1.5 秒一轮的无限重开（用户日志的 #1..#52）。
    std::atomic<int> _consecutive_recoveries { 0 };
    // 连续静音多少块才认定"音频路径已死"。阈值按块数而不是毫秒：
    // 块大小 256~1024 时约等于 0.3~1.2 秒，既不会误杀正常的长静音段
    // （那由"有没有该响的音符"排除），也不会让用户等太久。
    static constexpr int kSilentBlocksBeforeRecovery = 96;
    // 两次自愈之间的最小间隔，避免恢复风暴。
    static constexpr int kMinRecoveryIntervalMs = 1500;
    // 连续自愈时的退避上限（30 秒）：出问题时宁可慢一点，也不要陷入
    // "每 1.5 秒重建整图 + 重开设备"的卡顿风暴。
    static constexpr int kMaxRecoveryBackoffMs = 30000;

    std::atomic<float> _last_mix_peak { 0.0f };

    // 第 110 轮：氛围灯"看哪个频段"用的三路能量（低 / 中 / 高，0..1 RMS）。
    // 音频线程只写原子量；_amb_lp/_amb_bp 是同一线程专用的一阶滤波状态（无锁无分配）。
    std::atomic<float> _band_low { 0.0f }, _band_mid { 0.0f }, _band_high { 0.0f };
    float _amb_lp = 0.0f, _amb_bp = 0.0f;
    std::atomic<int> _last_mixed_clip_count { 0 };
    // 第 15 轮（用户问题 6）：采样率由音频线程在 audioDeviceAboutToStart 写入、
    // 音频线程（AdvancePlayhead/ScheduleMidiForBlock）与自己读——但设备重开/
    // 导出时也可能被其它线程读取。非原子 double 在 32 位或撕裂读下会被读到
    // 半写值（= 巨大/NaN 的 beats_per_sample → 播放头瞬间跳飞、听不到声音），
    // 因此改为原子量。
    std::atomic<double> _sample_rate { 44100.0 };
    // 第 47 轮：最近被改动的插件参数（node << 32 | index；-1 = 无）。
    // 打包成单个 64 位原子量，避免两个原子量被"撕裂"读出错配的 (node,index)。
    std::atomic<juce::int64> _pending_plugin_param_edit { -1 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioEngine)
};

//==============================================================================
// 第 103 轮：RebuildPlaybackSnapshot 调用计数（回归探针用）。
// **故意做成非成员** —— 加成员 = ABI 变更 = 全量重编；自由函数不动类布局。
// 定义在 AudioEngineSnapshot.cpp。
//==============================================================================
int AudioDebugSnapshotRebuildCount();
void AudioDebugSnapshotRebuildReset();

// 第 155 轮：时间伸缩的音质探针入口（纹波 / 频谱纯度 / 接缝跳变）。
// 第 159 轮：默认走相位声码器（放慢质量）；Old 版本保留 WSOLA 供 A/B 对照。
// 两者**故意做成非成员**，不动类布局。定义在 AudioEngineSnapshot.cpp。
std::shared_ptr<juce::AudioBuffer<float>> AudioDebugStretchForTest (
    const juce::AudioBuffer<float>& src, double ratio);
std::shared_ptr<juce::AudioBuffer<float>> AudioDebugStretchForTestOld (
    const juce::AudioBuffer<float>& src, double ratio);

} // namespace august
