//==============================================================================
// AudioEngine · 图同步与片段装载（从 AudioEngine.cpp 拆出）
// 职责：把项目模型（轨道 / 组 / 节点图）同步进全局混音图
// （SyncTrackToMixGraph[Recursive] / InjectSourceState /
// RemoveTrackFromMixGraph）、音频片段的解码装载与释放
// （LoadAudioClip / UnloadAudioClip / UnloadAllClips）、
// 以及音频线程侧的两个"短锁取值"入口与引擎->模型单向同步。
//==============================================================================

#include "AudioEngineInternal.h"

namespace august {

namespace {

//==============================================================================
// 时间线波形（用户："让在主轨道也显示音频轨道上音频片段的波形"）。
// 设计要点：
// · 峰值包络在**解码时**算一次（缓存进 `_clip_peaks`），时间线每帧只查表；
// 绝不能在 paint 里调 GetDecodedClipBufferCopy()（那是整段深拷贝，几十 MB）。
// · 每列存 (min, max) 两个 float，交错放；值域 -1..1。
// · 提交新数据（音频片段编辑器做破坏式处理）时**必须重算**，否则波形还是旧的。
//==============================================================================
constexpr int kTimelinePeakColumns = 2048;

std::shared_ptr<const std::vector<float>> BuildClipPeaks (const juce::AudioBuffer<float>& buffer,
                                                          int columns)
{
    columns = juce::jlimit (16, 8192, columns);
    auto data = std::make_shared<std::vector<float>> ((size_t) columns * 2, 0.0f);

    const int num_samples = buffer.getNumSamples();
    const int num_channels = buffer.getNumChannels();
    if (num_samples <= 0 || num_channels <= 0)
        return data;

    for (int c = 0; c < columns; ++c)
    {
        const int s0 = (int) ((juce::int64) c * num_samples / columns);
        const int s1 = juce::jlimit (s0 + 1, num_samples,
                                     (int) ((juce::int64) (c + 1) * num_samples / columns));
        float lo = 0.0f;
        float hi = 0.0f;
        for (int ch = 0; ch < num_channels; ++ch)
        {
            const float* samples = buffer.getReadPointer (ch);
            for (int s = s0; s < s1; ++s)
            {
                lo = juce::jmin (lo, samples[s]);
                hi = juce::jmax (hi, samples[s]);
            }
        }
        (*data)[(size_t) c * 2] = juce::jlimit (-1.0f, 1.0f, lo);
        (*data)[(size_t) c * 2 + 1] = juce::jlimit (-1.0f, 1.0f, hi);
    }
    return data;
}

} // namespace

//==============================================================================
MixError AudioEngine::SyncTrackToMixGraph (int track_id)
{
    //==========================================================================
    // Master（组 0）的图必须先存在。
    // "没有目标组的轨道"最终接到组 0 的 GroupAudioIn（见 MixEngine::
    // ResolveTrackOutTarget）；如果它还没建，那条轨道会退回"直连设备"，
    // 于是同一个工程里有的轨道经过 Master 组图、有的不经过 —— 很难查。
    // 这里在第一次同步任意轨道时补一次；之后 _group_audio_in_nodes 里有了 0，
    // 就不会再进这个分支（不会每次同步都重建 Master 图）。
    //==========================================================================
    if (track_id != 0 && GetMixEngine().GetGroupInputGraphNode (0) == juce::AudioProcessorGraph::NodeID())
    {
        const auto master_error = SyncTrackToMixGraphRecursive (0, {});
        if (master_error.IsError())
            return master_error;
    }
    return SyncTrackToMixGraphRecursive (track_id, {});
}

MixError AudioEngine::SyncTrackToMixGraphRecursive (int track_id, std::set<int> visited)
{
    auto& graph = _model.GetOrCreateTrackGraph (track_id);

    // Pattern 轨道是纯循环容器：无混音图、不参与全局图。
    // 其内容由嵌套轨道各自独立混音（SyncAllPatternTrackGraphs 同步嵌套轨道）。
    const auto track = _model.GetTrackAnywhere (track_id);
    if (track.isValid()
        && (TrackType) (int) track.getProperty (kPropTrackType) == TrackType::kPattern)
        return {};

    // 先同步目标组（保证子级路由时组输入节点已存在；层级链按拓扑自底向上）。
    // 扇出/ Pre-FX：全部目标（Post + Pre-FX）都先同步。
    const auto sync_group = [&] (int group_id)
    {
        if (group_id > 0 && group_id != track_id && visited.find (group_id) == visited.end())
        {
            visited.insert (group_id);
            SyncTrackToMixGraphRecursive (group_id, visited);
        }
    };
    for (const int target : graph.GetTargetGroupIds())
        sync_group (target);
    for (const int target : graph.GetPreFxTargetGroupIds())
        sync_group (target);

    MixError first_error;

    // （用户选择"按真实接口适配任意插件"）：通用插件节点（kPluginFX）的
    // 引脚不再写死成"效果器"。实例化后读取它真实的音频输入/输出通道与 MIDI 能力，
    // 节点上就显示这些口：音频入（主输入 + 可选第二输入总线）、音频出、MIDI 入、MIDI 出。
    // 音频引脚仍在前面，旧工程里 kPluginFX 的音频连线下标保持不变；MIDI 引脚追加在后。
    auto refresh_plugin_ports = [&graph] (MixNodeID node_id, juce::AudioProcessor& plugin)
    {
        std::vector<MixPin> pins;
        auto add_pin = [&pins, node_id] (PinKind kind, PinDataType data_type,
                                        PinVisualType visual_type, int physical_channel,
                                        int num_channels)
        {
            MixPin pin;
            pin.id = { node_id, (int) pins.size() };
            pin.node_id = node_id;
            pin.kind = kind;
            pin.data_type = data_type;
            pin.visual_type = visual_type;
            pin.physical_channel = physical_channel;
            pin.num_channels = juce::jmax (1, num_channels);
            pins.push_back (pin);
        };

        const int total_inputs = juce::jmax (0, plugin.getTotalNumInputChannels());
        const int total_outputs = juce::jmax (0, plugin.getTotalNumOutputChannels());
        if (total_inputs > 0)
        {
            int main_channels = total_inputs;
            int extra_channels = 0;
            if (plugin.getBusCount (true) > 0)
            {
                if (auto* main_bus = plugin.getBus (true, 0))
                    main_channels = juce::jmax (0, main_bus->getNumberOfChannels());
                if (main_channels <= 0)
                    main_channels = total_inputs;
                if (plugin.getBusCount (true) > 1)
                {
                    if (auto* extra_bus = plugin.getBus (true, 1))
                        extra_channels = juce::jmax (0, extra_bus->getNumberOfChannels());
                }
                else
                {
                    extra_channels = juce::jmax (0, total_inputs - main_channels);
                }
            }
            main_channels = juce::jlimit (1, 16, main_channels);
            add_pin (PinKind::kInput, PinDataType::kAudio, PinVisualType::kMainAudio,
                     0, main_channels);
            extra_channels = juce::jlimit (0, 16, extra_channels);
            if (extra_channels > 0)
                add_pin (PinKind::kInput, PinDataType::kAudio, PinVisualType::kSidechainAudio,
                         main_channels, extra_channels);
        }
        if (total_outputs > 0)
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio,
                     0, juce::jmin (16, total_outputs));
        if (plugin.acceptsMidi())
            add_pin (PinKind::kInput, PinDataType::kMidi, PinVisualType::kMidi, 0, 1);
        if (plugin.producesMidi())
            add_pin (PinKind::kOutput, PinDataType::kMidi, PinVisualType::kMidi, 0, 1);

        graph.SetNodePins (node_id, pins);
    };

    // 1. 插件实例预加载：模型节点有插件配置且引擎无实例时创建（内置乐器 / VST3+状态恢复）。
    for (const auto& entry : graph.GetNodes())
    {
        const auto type = entry.second.type;
        if (type != MixNodeType::kPluginFX && type != MixNodeType::kPluginInstrument)
            continue;
        if (_mix_engine.HasNode (entry.first))
            continue;

        const MixNodePluginInfo* info = graph.GetNodePlugin (entry.first);
        if (info == nullptr || ! info->valid)
        {
            // （用户："有的插件死活找不到，它明明就在那里"）：
            // 被标记失效的节点**本次运行重试一次**。旧代码永远不重试，
            // 于是插件明明已经修好/装回来，工程里那个节点还是红的，
            // 用户只能一个个手动替换。失败就重新标回去，不影响后面的加载。
            const bool can_retry = info != nullptr && info->identifier.isNotEmpty()
                                   && _plugin_retry_attempted.insert (entry.first).second;
            if (! can_retry)
            {
                // 这里原来是**静默跳过**——失效插件不建实例也不吭声，用户只看到
                // "没声音"，日志里毫无线索；静音看门狗还会因为持续静音反复自愈。
                // 每个节点每次运行只记一次（SyncTrackToMixGraph 在每次模型变化都会跑）。
                if (_invalid_plugin_nodes_logged.insert (entry.first).second)
                    AppLog::Log ("plugin node SKIPPED (node " + juce::String (entry.first)
                                 + ", \"" + (info != nullptr ? info->name : juce::String ("<none>"))
                                 + "\"): marked invalid at last load; right-click the node to replace it");
                continue;   // 无配置 / 上次失败：保持占位（红色），不重试
            }
            AppLog::Log ("plugin node RETRY (node " + juce::String (entry.first) + ", \""
                         + info->name + "\"): marked invalid at last load, trying once");
        }

        // 这个插件可能**永远不返回**（实测 DSK SFz player）。先把名字
        // 画到遮罩上再进去，用户才知道该怪谁。
        ReportPluginLoadDetail (juce::String (u8"恢复插件：") + info->name);

        juce::String instance_error;
        // （用户："加载工程卡在解码 1/1 不动"）：日志要记到**哪一个插件**
        // 开始创建、花了多久。这里以前一句话都不记，于是日志停在"restoring track 1"
        // 就断了，既分不清是插件实例化卡死，还是宿主自己的同步流程卡死。
        const double plugin_t0 = juce::Time::getMillisecondCounterHiRes();
        AppLog::Log ("sync: node " + juce::String (entry.first) + " begin \"" + info->name
                     + "\" " + info->format + " file=" + info->identifier);
        auto instance = CreatePluginInstanceFromInfo (*info, instance_error);
        AppLog::Log ("sync: node " + juce::String (entry.first) + " end after "
                     + juce::String (juce::Time::getMillisecondCounterHiRes() - plugin_t0, 1)
                     + " ms -> " + (instance != nullptr
                                        ? juce::String ("ok")
                                        : juce::String ("FAILED ") + instance_error));
        if (instance == nullptr)
        {
            graph.SetNodePluginValid (entry.first, false);
            AppLog::Log ("plugin node load FAILED (node " + juce::String (entry.first) + "): "
                         + instance_error);
            if (! first_error.IsError())
                first_error = MixError::LayoutError (instance_error);
            continue;
        }

        // 通用插件节点按真实能力重建端口（旧 kPluginInstrument 节点保留原有固定布局，
        // 旧工程里有按旧下标保存的连线，不能在这里重排）。
        if (type == MixNodeType::kPluginFX)
        {
            // 已有连线的旧工程节点保持原来的引脚布局，不改动已保存的连线；
            // 新节点（无连线）以及刚被替换过插件的节点才按真实端口重建。
            bool has_connections = false;
            for (const auto& conn : graph.GetConnections())
                if (conn.source.node_id == entry.first || conn.dest.node_id == entry.first)
                {
                    has_connections = true;
                    break;
                }
            if (! has_connections)
                refresh_plugin_ports (entry.first, *instance);
        }

        const auto load_error = _mix_engine.LoadPluginNode (entry.first, type, std::move (instance));
        if (load_error.IsError())
        {
            graph.SetNodePluginValid (entry.first, false);
            if (! first_error.IsError())
                first_error = load_error;
        }
        else if (info != nullptr && ! info->valid)
        {
            // 重试成功 → 清掉"失效"标记（红色感叹号也一起消失）。
            // 先取名字再改模型：SetNodePluginValid 会动 ValueTree，info 可能悬垂。
            const auto recovered_name = info->name;
            graph.SetNodePluginValid (entry.first, true);
            AppLog::Log ("plugin node RECOVERED (node " + juce::String (entry.first) + ", \""
                         + recovered_name + "\")");
        }
    }

    // 2. 拓扑同步。
    if (_model_loading)
        AppLog::Log ("sync: track " + juce::String (track_id) + " topology sync begin");
    const auto sync_error = _mix_engine.SyncTrackFromModel (track_id, graph);
    if (_model_loading)
        AppLog::Log ("sync: track " + juce::String (track_id) + " topology sync done, err="
                     + (sync_error.IsError() ? sync_error.message : juce::String ("none")));
    if (sync_error.IsError())
    {
        MixLog::Log ("sync error (track " + juce::String (track_id) + "): " + sync_error.message);
        if (! first_error.IsError())
            first_error = sync_error;
    }

    // 3. 侧链引脚调整：引擎按插件总线布局判定，不支持的插件
    // 从模型移除侧链引脚（UI 同步隐藏），随后再同步一次使移除生效。
    // ★ 这是**破坏性**操作 —— `NodeGraphModel::RemovePin` 会顺手删掉
    // 连到该引脚的线。所以只有在"引擎确实认为这个插件没有侧链总线"时才动手，
    // 并且**只在播放停止时**做（播放中图正在被渲染，删引脚更容易引发莫名其妙
    // 的 sync error）。用户报的"图被莫名拆乱"就是这里在播放/加载瞬间误删造成的
    // （判定条件已在 MixEngine::RefreshPluginChannelCounts 里修好，这里再加一道闸）。
    if (_model_loading)
        AppLog::Log ("sync: track " + juce::String (track_id) + " sidechain pass begin");
    bool removed_sidechain_pins = false;
    const bool transport_running = _render_playing.load (std::memory_order_relaxed);
    for (const auto& entry : graph.GetNodes())
    {
        const auto type = entry.second.type;
        if (type != MixNodeType::kPluginFX && type != MixNodeType::kPluginInstrument)
            continue;
        if (_mix_engine.PluginSupportsSidechain (entry.first))
            continue;
        if (transport_running)
            continue;   // 播放中不改模型拓扑（下次停止后的同步会处理）

        for (const auto& pin : entry.second.pins)
        {
            if (pin.visual_type == PinVisualType::kSidechainAudio)
            {
                AppLog::Log ("sidechain pin removed (node " + juce::String (entry.first)
                             + ", plugin \"" + entry.second.plugin.name
                             + "\"): no second input bus");
                graph.RemovePin (entry.first, pin.id.pin_index);
                removed_sidechain_pins = true;
                break;   // 一个节点只有一个侧链引脚；改容器后立刻退出遍历
            }
        }
    }
    if (removed_sidechain_pins)
        _mix_engine.SyncTrackFromModel (track_id, graph);
    if (_model_loading)
        AppLog::Log ("sync: track " + juce::String (track_id) + " sidechain pass done");

    // 4. 注入轨道源渲染状态（AudioIn 节点 -> TrackSourceState）。
    if (_model_loading)
        AppLog::Log ("sync: track " + juce::String (track_id) + " inject source state begin");
    InjectSourceState (track_id, graph);

    // env 触发状态注入播放头/播放状态指针（每轨同步时刷新）。
    _mix_engine.SetEnvStatePointers (track_id, &_block_start_beat, &_render_playing);

    // 5. 更新 TrackAudioOut 的 gain/pan/静音。
    if (_model_loading)
        AppLog::Log ("sync: track " + juce::String (track_id) + " track-out params begin");
    UpdateTrackOutParams (track_id);

    // 6. 环路熔断：全局拓扑出现环路时自动切断并报告。
    // （图连接级环路被 AudioProcessorGraph 拒绝，此处处理模型拓扑环。）
    if (_model_loading)
        AppLog::Log ("sync: track " + juce::String (track_id) + " cycle check begin");
    juce::String cycle_message;
    if (_model.BreakTopologyCycle (cycle_message))
    {
        MixLog::Log (cycle_message);
        // 重新同步全部轨道，应用切断（删除的连接由连接清理步骤移除）。
        const auto all_tracks = _model.GetTracksTree();
        for (const auto& track_entry : all_tracks)
        {
            const int t = (int) track_entry.getProperty (kPropTrackId);
            _mix_engine.SyncTrackFromModel (t, _model.GetOrCreateTrackGraph (t));
        }
        if (! first_error.IsError())
            first_error = MixError::LayoutError (cycle_message);
    }

    if (_model_loading)
        AppLog::Log ("sync: track " + juce::String (track_id) + " DONE");

    return first_error;
}

void AudioEngine::InjectSourceState (int track_id, NodeGraphModel& graph_model)
{
    for (const auto& entry : graph_model.GetNodes())
    {
        if (entry.second.type != MixNodeType::kAudioIn)
            continue;

        auto* state = _mix_engine.GetSourceState (entry.first);
        if (state == nullptr)
            continue;

        state->playhead_beats = &_block_start_beat;
        state->bpm = &_render_bpm;
        state->playing = &_render_playing;
        // env 触发状态先建好（shared_ptr 存在 map 里，地址稳定），
        // 再把"槽的地址"交给 AudioIn 处理器——处理器只读 shared_ptr 内容。
        _mix_engine.SetEnvStatePointers (track_id, &_block_start_beat, &_render_playing);
        // 快照槽**不再**指向 _source_snapshots 的 map 节点（那会随
        // RebuildPlaybackSnapshot 的 erase/clear 变成野指针，音频线程拷贝
        // shared_ptr 时崩在 _Incref）。改成"状态对象自己持有 + 读侧短锁"。
        // 锁改用**状态自带的 clips_lock**。旧实现把这把锁做成
        // "事后注入的指针"，而处理器在注入之前就可能已经被音频回调执行到
        // —— 那段窗口里读侧退化成无锁读，与这里的写并发即堆损坏
        // （HEAP CORRUPTION / "wrote after end of heap buffer"）的根因。
        // 自带锁从对象出生就有效，注入顺序不再影响正确性。
        {
            const juce::CriticalSection::ScopedLockType snap_lock (_snapshot_lock);
            const juce::CriticalSection::ScopedLockType clips_lock (state->clips_lock);
            state->clips = _source_snapshots[track_id];
            state->env_trigger = _track_env_triggers[track_id];
        }
        state->mixed_clip_count = &_mix_engine.GetMixedClipCounter();
        // 焦点片段（ Pattern/Segment 模式；0 = 全部播放）。
        state->focus_clip_id = &_focus_clip_id;
    }
}

void AudioEngine::RemoveTrackFromMixGraph (int track_id)
{
    _mix_engine.RemoveTrack (track_id);
    _model.RemoveTrackGraph (track_id);
}

//==============================================================================
double AudioEngine::LoadAudioClip (int clip_id, const juce::String& file_path)
{
    _last_load_error.clear();

    std::unique_ptr<juce::AudioFormatReader> reader (_format_manager.createReaderFor (juce::File (file_path)));
    if (reader == nullptr)
    {
        _last_load_error = "Unsupported or unreadable audio file: " + file_path;
        return -1.0;
    }

    if (reader->lengthInSamples <= 0)
    {
        _last_load_error = "Audio file is empty: " + file_path;
        return -1.0;
    }

    const auto num_samples = (int) reader->lengthInSamples;
    auto* buffer = new juce::AudioBuffer<float> ((int) reader->numChannels, num_samples);
    buffer->clear();

    if (! reader->read (buffer, 0, num_samples, 0, true, true))
    {
        delete buffer;
        _last_load_error = "Failed to read audio data: " + file_path;
        return -1.0;
    }

    const double length_seconds = num_samples / (double) reader->sampleRate;

    {
        const juce::ScopedLock lock (_snapshot_lock);
        _decoded_clips[clip_id].reset (buffer);
        _clip_sample_rates[clip_id] = reader->sampleRate;
        // 顺手把时间线要画的波形包络算好（此时数据刚解出来，缓存最省事）。
        _clip_peaks[clip_id] = BuildClipPeaks (*_decoded_clips[clip_id], kTimelinePeakColumns);
    }

    RebuildPlaybackSnapshot();
    RefreshAllTrackOutParams();
    return length_seconds;
}

bool AudioEngine::CopyDecodedClipForSplit (int from_clip_id, int to_clip_id)
{
    if (from_clip_id <= 0 || to_clip_id <= 0 || from_clip_id == to_clip_id)
        return false;

    {
        const juce::ScopedLock lock (_snapshot_lock);
        const auto it = _decoded_clips.find (from_clip_id);
        if (it == _decoded_clips.end() || it->second == nullptr)
            return false;

        // 共享同一份采样（shared_ptr）：只多一个引用，不复制几十 MB。
        _decoded_clips[to_clip_id] = it->second;
        if (const auto rate = _clip_sample_rates.find (from_clip_id);
            rate != _clip_sample_rates.end())
            _clip_sample_rates[to_clip_id] = rate->second;
        if (const auto peaks = _clip_peaks.find (from_clip_id); peaks != _clip_peaks.end())
            _clip_peaks[to_clip_id] = peaks->second;
    }

    RebuildPlaybackSnapshot();
    RefreshAllTrackOutParams();
    return true;
}

void AudioEngine::UnloadAudioClip (int clip_id)
{
    {
        const juce::ScopedLock lock (_snapshot_lock);
        _decoded_clips.erase (clip_id);
        _clip_sample_rates.erase (clip_id);
        _clip_peaks.erase (clip_id);
    }
    RebuildPlaybackSnapshot();
    RefreshAllTrackOutParams();
}

void AudioEngine::UnloadAllClips()
{
    {
        const juce::ScopedLock lock (_snapshot_lock);
        _decoded_clips.clear();
        _clip_sample_rates.clear();
        _clip_peaks.clear();
    }
    RebuildPlaybackSnapshot();
    RefreshAllTrackOutParams();
}

//==============================================================================
// （音频片段编辑器）：解码数据的读取/替换入口。
// 设计说明见 AudioEngine.h —— 核心是"取副本 → 改副本 → 提交替换"，
// 绝不原地改音频线程正在读的那一份。
//==============================================================================
std::shared_ptr<juce::AudioBuffer<float>> AudioEngine::GetDecodedClipBufferCopy (int clip_id) const
{
    const juce::ScopedLock lock (_snapshot_lock);
    const auto it = _decoded_clips.find (clip_id);
    if (it == _decoded_clips.end() || it->second == nullptr)
        return nullptr;

    // 深拷贝一份给 UI 线程随便改（声道数/长度都照搬）。
    auto copy = std::make_shared<juce::AudioBuffer<float>> (it->second->getNumChannels(),
                                                           it->second->getNumSamples());
    for (int ch = 0; ch < it->second->getNumChannels(); ++ch)
        copy->copyFrom (ch, 0, *it->second, ch, 0, it->second->getNumSamples());
    return copy;
}

double AudioEngine::GetDecodedClipSampleRate (int clip_id) const noexcept
{
    const juce::ScopedLock lock (_snapshot_lock);
    const auto it = _clip_sample_rates.find (clip_id);
    return it != _clip_sample_rates.end() ? it->second : 0.0;
}

//==============================================================================
// 时间线取波形包络（解码时已算好，这里只是查表）。
//==============================================================================
std::shared_ptr<const std::vector<float>> AudioEngine::GetClipPeaks (int clip_id)
{
    // 快路径：缓存里有就直接返回（时间线每帧都走这条）。
    std::shared_ptr<juce::AudioBuffer<float>> buffer;
    {
        const juce::ScopedLock lock (_snapshot_lock);
        const auto it = _clip_peaks.find (clip_id);
        if (it != _clip_peaks.end() && it->second != nullptr)
            return it->second;

        const auto decoded_it = _decoded_clips.find (clip_id);
        if (decoded_it == _decoded_clips.end() || decoded_it->second == nullptr)
            return nullptr;
        buffer = decoded_it->second;   // 引用计数保活，出锁后照样安全
    }

    // 慢路径（正常不会走到）：缓冲是绕过 LoadAudioClip 塞进来的（测试钩子）。
    // 在锁**外**计算，避免把音频线程卡住几十毫秒。
    auto built = BuildClipPeaks (*buffer, kTimelinePeakColumns);
    {
        const juce::ScopedLock lock (_snapshot_lock);
        _clip_peaks[clip_id] = built;
    }
    return built;
}

double AudioEngine::GetDecodedClipSampleLength (int clip_id) const noexcept
{
    const juce::ScopedLock lock (_snapshot_lock);
    const auto it = _decoded_clips.find (clip_id);
    return it != _decoded_clips.end() && it->second != nullptr
               ? (double) it->second->getNumSamples() : 0.0;
}

bool AudioEngine::CommitDecodedClip (int clip_id,
                                     std::shared_ptr<juce::AudioBuffer<float>> buffer)
{
    if (clip_id <= 0 || buffer == nullptr || buffer->getNumSamples() <= 0)
        return false;

    {
        const juce::ScopedLock lock (_snapshot_lock);
        const auto it = _decoded_clips.find (clip_id);
        if (it == _decoded_clips.end())
            return false;   // 片段从未解码过：不凭空造数据
        it->second = std::move (buffer);
        // 样本变了 -> 波形包络必须重算，否则时间线上画的是旧波形。
        if (it->second != nullptr)
            _clip_peaks[clip_id] = BuildClipPeaks (*it->second, kTimelinePeakColumns);
    }

    // 改完立刻让播放听到（与 LoadAudioClip 同一收尾）。
    RebuildPlaybackSnapshot();
    RefreshAllTrackOutParams();
    return true;
}

//==============================================================================
// （崩溃修复）：音频线程侧的两个"短锁取值"入口。
// 音频线程永远只拿到一个 shared_ptr 引用（对象由引用计数保活），
// 因此 UI 线程随后重建/清空快照都不会让它读到已释放内存。
AudioEngine::TrackClipSnapshotPtr AudioEngine::CopyTrackClips (int track_id) const
{
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _source_snapshots.find (track_id);
    return it != _source_snapshots.end() ? it->second : nullptr;
}

// 音频线程写播放头的唯一出口。
// 只写自己的原子量；消息线程（AudioEngine::SyncModelFromEngine）负责把值
// 搬到 ProjectModel 供 UI 读取/绘制。绝不在这里碰 ValueTree。
void AudioEngine::StoreRenderPlayhead (double beats) noexcept
{
    _playhead_beats.store (beats, std::memory_order_relaxed);
}

std::shared_ptr<EnvTriggerState> AudioEngine::CopyTrackEnvTrigger (int track_id) const
{
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _track_env_triggers.find (track_id);
    return it != _track_env_triggers.end() ? it->second : nullptr;
}

TrackOutProcessor* AudioEngine::GetTrackOutProcessorCached (int track_id) const noexcept
{
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _track_out_processors.find (track_id);
    return it != _track_out_processors.end() ? it->second : nullptr;
}

//==============================================================================
// 引擎 -> 模型 的单向同步（**只在消息线程调用**）。
// 设计约束（防崩溃的核心）：ProjectModel 的 ValueTree **只允许消息线程写**。
// 音频线程的播放头推进/自然停止原先直接在音频回调里写模型（SetPlayheadBeats /
// SetPlaying），而 ValueTree 写入会同步触发全部监听器（顶栏控件刷新、时间线重绘
// 请求、AudioEngine 自己的快照重建…），于是与消息线程正在进行的编辑操作
// （改音符、移片段、改自动化）并发改同一棵树 —— 用户日志里的
// "audio callback crashed in phase 'schedulemidi'" 就是这么来的。
// 现在音频线程只写原子量，本函数由 UI 定时器（MainComponent::timerCallback）
// 以 ~60Hz 调用，把值搬到模型。低频轮询对界面完全够用，且顺带把
// "撤销历史被播放头刷爆"的隐患一并消除。
void AudioEngine::ResetRenderTempoFromModel()
{
    const double bpm = _model.GetBpm();
    _render_bpm.store (bpm, std::memory_order_relaxed);
    _root_bpm.store (bpm, std::memory_order_relaxed);
    _model.SetRenderBpm (bpm);
}

float AudioEngine::GetBandLevel (int band) const noexcept
{
    switch (band)
    {
        case 1:  return _band_low.load (std::memory_order_relaxed);
        case 2:  return _band_mid.load (std::memory_order_relaxed);
        case 3:  return _band_high.load (std::memory_order_relaxed);
        default: return _last_mix_peak.load (std::memory_order_relaxed);
    }
}

void AudioEngine::SyncModelFromEngine()
{
    // 1. Song 模式自然播完：音频线程置了标志 → 在消息线程停播。
    if (_playback_finished.exchange (false, std::memory_order_acquire))
    {
        if (_playing.load (std::memory_order_relaxed))
        {
            _playing.store (false, std::memory_order_relaxed);
            _render_playing.store (false, std::memory_order_relaxed);
            _stop_at_end.store (false, std::memory_order_relaxed);
            _model.SetPlaying (false);   // 消息线程：安全
        }
    }

    // 2. 播放头同步（模型值供时间线/钢琴窗绘制）。
    const double beats = _playhead_beats.load (std::memory_order_relaxed);
    if (std::isfinite (beats) && std::fabs (beats - _model.GetPlayheadBeats()) > 1.0e-6)
        _model.SetPlayheadBeats (beats);

    // 3. BPM 自动化实时值反馈（供顶栏输入框显示；不触发监听器风暴）。
    const double render_bpm = _render_bpm.load (std::memory_order_relaxed);
    if (std::isfinite (render_bpm) && std::fabs (render_bpm - _model.GetRenderBpm()) > 0.01)
        _model.SetRenderBpm (render_bpm);

    // （用户："有 BPM 变速时，同时有变速不变调音频会导致播放一段一续"）：
    // 不再在播放中因 BPM 自动化变化反复 RebuildPlaybackSnapshot（那会在消息线程
    // 长时间持有快照锁做整段相位声码器）。wsola 缓冲已按整个速度曲线一次映射到
    // 真实秒轴，播放期间无需重建；只有用户真正编辑速度曲线/片段时才重建快照。

    //==========================================================================
    // 3b. （用户："用 Auto 变 BPM 会导致不变速不变调的音频片段也出问题"）：
    // none 片段的音频秒数固定 → 拍长必须随工程 BPM 重算。
    // 旧实现只在根 BPM 变化的防抖定时器里刷新，BPM 自动化永远刷不到，
    // 于是播放头在音频还没播完时就越过片段末尾（片段被切断）。
    // · 只在播放中做（停止时由根 BPM 的定时器路径处理）；
    // · 250ms 节流 + 变化 > 1% 才做，避免 ramp 时每帧写模型；
    // · 写模型不记撤销（record_undo=false），不会污染撤销栈。
    //==========================================================================
    if (_playing.load (std::memory_order_relaxed) && std::isfinite (render_bpm))
    {
        const double now_ms = juce::Time::getMillisecondCounterHiRes();
        const double reference = _none_length_bpm > 0.0 ? _none_length_bpm : render_bpm;
        if (std::fabs (render_bpm - reference) > juce::jmax (0.5, reference * 0.01)
            && now_ms - _none_length_ms > 250.0)
        {
            _none_length_bpm = render_bpm;
            _none_length_ms = now_ms;
            RefreshUnstretchedClipLengths();
        }
    }

    // 4. （用户 17）：变拍自动化的实时值反馈。
    // 音频线程只写原子量，这里（消息线程）搬进模型。模型一变，
    // TimelineComponent::GetBeatsPerBar() / RulerComponent 的下一次重绘
    // 就按新拍号画小节线 —— 这就是"网格自动变"。
    // · 只在**播放中**生效；停止时把原子量对齐模型，别把旧值带进下一次播放。
    // · 只在整数真变了才写 ValueTree（避免每次定时器都触发全量重建）。
    const int num = _render_time_sig_num.load (std::memory_order_relaxed);
    const int den = _render_time_sig_den.load (std::memory_order_relaxed);
    if (! _playing.load (std::memory_order_relaxed))
    {
        _render_time_sig_num.store (_model.GetTimeSigNum(), std::memory_order_relaxed);
        _render_time_sig_den.store (_model.GetTimeSigDen(), std::memory_order_relaxed);
    }
    else
    {
        if (num != _model.GetTimeSigNum())
            _model.SetTimeSigNum (num);
        if (den != _model.GetTimeSigDen())
            _model.SetTimeSigDen (den);
    }
}

} // namespace august
