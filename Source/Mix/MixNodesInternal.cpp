#include "MixEngine.h"
#include "MixEngineInternal.h"
#include "MixLog.h"
#include <algorithm>
#include <deque>

#include <windows.h>

#include <cmath>
//==============================================================================
// MixEngine 的**私有引擎节点工具**（第 20 轮从 MixEngine.cpp 拆出）。
//
// 内容：私有引擎节点工具（创建/删除/引脚签名/引脚连线解析/按 id 取图节点/
// 图拓扑 dump）。全部在**消息线程**（持有 _graph_lock）下调用——
// 音频线程绝不碰这些函数（第 18/19 轮崩溃修复的核心约束）。
// 公开 API 在 MixNodes.cpp。
//==============================================================================

namespace august {

bool MixEngine::RemoveNodeFromGraph (MixNodeID node_id)
{
    const juce::ScopedLock lock (_graph_lock);
    if (_engine_nodes.find (node_id) == _engine_nodes.end())
        return false;
    EraseEngineNode (node_id);
    return true;
}

MixError MixEngine::ConnectPins (const MixPinID& source, const MixPinID& dest)
{
    const juce::ScopedLock lock (_graph_lock);
    return ConnectPinsLocked (source, dest);
}

bool MixEngine::DisconnectPins (const MixPinID& source, const MixPinID& dest)
{
    const juce::ScopedLock lock (_graph_lock);

    const auto* source_info = GetEngineNode (source.node_id);
    const auto* dest_info = GetEngineNode (dest.node_id);
    if (source_info == nullptr || dest_info == nullptr)
        return false;

    const MixPin* source_pin = FindPinInNode (*source_info, source.pin_index);
    const MixPin* dest_pin = FindPinInNode (*dest_info, dest.pin_index);
    if (source_pin == nullptr || dest_pin == nullptr)
        return false;

    bool removed_any = false;
    if (source_pin->data_type == PinDataType::kMidi)
    {
        removed_any = _graph->removeConnection (
            { { ResolveGraphNode (*source_info, true), juce::AudioProcessorGraph::midiChannelIndex },
              { ResolveGraphNode (*dest_info, false), juce::AudioProcessorGraph::midiChannelIndex } });
    }
    else
    {
        for (int i = 0; i < kAudioChannelsPerPin; ++i)
        {
            const int source_channel = source_pin->physical_channel + i;
            const int dest_channel = dest_pin->physical_channel + i;
            const bool removed = _graph->removeConnection (
                { { ResolveGraphNode (*source_info, true), source_channel },
                  { ResolveGraphNode (*dest_info, false), dest_channel } });
            removed_any = removed_any || removed;
        }
    }
    return removed_any;
}

bool MixEngine::HasNode (MixNodeID node_id) const noexcept
{
    return _engine_nodes.find (node_id) != _engine_nodes.end();
}

bool MixEngine::IsOutputRoutedToGroup (MixNodeID output_node, int group_id) const noexcept
{
    const juce::ScopedLock lock (_graph_lock);
    const auto* info = GetEngineNode (output_node);
    if (info == nullptr)
        return false;
    if (info->type != MixNodeType::kTrackAudioOut && info->type != MixNodeType::kGroupAudioOut)
        return false;

    const auto group_in_it = _group_audio_in_nodes.find (group_id);
    if (group_in_it == _group_audio_in_nodes.end())
        return false;

    const auto targets = ResolveTrackOutTarget (*info);
    const auto* group_in = GetEngineNode (group_in_it->second);
    if (group_in == nullptr)
        return false;

    for (const auto target : targets)
    {
        if (target == group_in->graph_node_id)
            return true;
    }
    return false;
}

bool MixEngine::ArePinsConnected (const MixPinID& source, const MixPinID& dest) const noexcept
{
    const juce::ScopedLock lock (_graph_lock);
    const auto* source_info = GetEngineNode (source.node_id);
    const auto* dest_info = GetEngineNode (dest.node_id);
    if (source_info == nullptr || dest_info == nullptr)
        return false;

    const MixPin* source_pin = FindPinInNode (*source_info, source.pin_index);
    const MixPin* dest_pin = FindPinInNode (*dest_info, dest.pin_index);
    if (source_pin == nullptr || dest_pin == nullptr)
        return false;

    const auto source_node = ResolveGraphNode (*source_info, true);
    const auto dest_node = ResolveGraphNode (*dest_info, false);
    if (source_pin->data_type == PinDataType::kMidi)
    {
        return _graph->isConnected (
            { { source_node, juce::AudioProcessorGraph::midiChannelIndex },
              { dest_node, juce::AudioProcessorGraph::midiChannelIndex } });
    }

    for (int i = 0; i < kAudioChannelsPerPin; ++i)
    {
        if (_graph->isConnected (
                { { source_node, source_pin->physical_channel + i },
                  { dest_node, dest_pin->physical_channel + i } }))
            return true;
    }
    return false;
}

//==============================================================================
TrackSourceState* MixEngine::GetSourceState (MixNodeID node_id) noexcept
{
    const auto it = _source_states.find (node_id);
    return it != _source_states.end() ? it->second.get() : nullptr;
}

const TrackSourceState* MixEngine::GetSourceState (MixNodeID node_id) const noexcept
{
    const auto it = _source_states.find (node_id);
    return it != _source_states.end() ? it->second.get() : nullptr;
}

//==============================================================================
// 第 98 轮：track_id -> AudioIn 源状态。
// _engine_nodes 的键是模型节点 id、值里带 track_id；_source_states 的键也是
// 模型节点 id。必须经由前者做一次映射，不能拿 track_id 直接查后者。
//==============================================================================
TrackSourceState* MixEngine::GetSourceStateForTrack (int track_id) const noexcept
{
    for (const auto& entry : _engine_nodes)
    {
        if (entry.second.type != MixNodeType::kAudioIn
            || entry.second.track_id != track_id)
            continue;
        const auto it = _source_states.find (entry.first);
        if (it != _source_states.end())
            return it->second.get();
    }
    return nullptr;
}

bool MixEngine::GetPluginChannelCounts (MixNodeID node_id, int& num_inputs, int& num_outputs) const noexcept
{
    const juce::ScopedLock lock (_graph_lock);
    const auto* info = GetEngineNode (node_id);
    if (info == nullptr)
        return false;
    num_inputs = info->num_inputs;
    num_outputs = info->num_outputs;
    return true;
}

juce::AudioProcessor* MixEngine::GetPluginProcessor (MixNodeID node_id) const noexcept
{
    const juce::ScopedLock lock (_graph_lock);
    return GetNodeProcessorLocked (node_id);
}

// 第 12 轮：任意节点处理器（含内置 DSP 节点；非拥有指针）。
juce::AudioProcessor* MixEngine::GetNodeProcessor (MixNodeID node_id) const noexcept
{
    const juce::ScopedLock lock (_graph_lock);
    return GetNodeProcessorLocked (node_id);
}

juce::AudioProcessor* MixEngine::GetNodeProcessorLocked (MixNodeID node_id) const noexcept
{
    const auto it = _engine_nodes.find (node_id);
    if (it == _engine_nodes.end())
        return nullptr;
    auto* graph_node = _graph->getNodeForId (it->second.graph_node_id);
    return graph_node != nullptr ? graph_node->getProcessor() : nullptr;
}

// 第 12 轮：内置 DSP 节点参数（物理值）写入（图锁内；音频线程安全）。
void MixEngine::SetNodeParam (MixNodeID node_id, int param_index, double physical_value)
{
    const juce::ScopedLock lock (_graph_lock);
    auto* processor = GetNodeProcessorLocked (node_id);
    auto* utility = dynamic_cast<UtilityNodeProcessor*> (processor);
    if (utility != nullptr)
        utility->SetParamPhysical (param_index, physical_value);
}

// 第 35 轮：旋钮拖动用的**无锁**路径（详见 MixEngine.h 的说明）。
// 参数值本身是原子量，因此拿到处理器指针后直接写即可 —— 不必去抢音频线程
// 在整个图渲染期间一直持有的 _graph_lock（那正是"旋钮发黏"的根源）。
void MixEngine::SetNodeParamFast (MixNodeID node_id, int param_index, double physical_value) noexcept
{
    auto* utility = GetCachedUtilityProcessor (node_id);
    if (utility != nullptr)
    {
        utility->SetParamPhysical (param_index, physical_value);
        return;
    }
    SetNodeParam (node_id, param_index, physical_value);   // 回退：缓存未命中
}

UtilityNodeProcessor* MixEngine::GetCachedUtilityProcessor (MixNodeID node_id) const noexcept
{
    const auto it = _utility_processors.find (node_id);
    return it != _utility_processors.end() ? it->second : nullptr;
}

//==============================================================================
// 第 148 轮（批次 4）：为 kSampler 节点载入采样（**消息线程**调用）。
// 解码在 _graph_lock **之外**（大采样可能几百毫秒，不能卡住音频线程取锁）；
// 发布在锁内（短锁换一次 shared_ptr）。解码期间节点被删/重建时，
// 发布直接落空或发给重建后的处理器，均无害。
//==============================================================================
juce::String MixEngine::LoadSamplerSample (MixNodeID node_id, const juce::String& path)
{
    // 1) 短锁确认节点存在且是采样器。
    {
        const juce::ScopedLock lock (_graph_lock);
        const auto* info = GetEngineNode (node_id);
        if (info == nullptr || info->type != MixNodeType::kSampler)
            return juce::String (u8"节点不存在或不是采样器节点");
    }

    // 2) 锁外解码（消息线程）。
    const juce::File sample_file (path);
    double source_rate = 44100.0;
    auto buffer = DecodeSampleFileForSampler (sample_file, source_rate);
    if (buffer == nullptr)
        return juce::String (u8"无法解码采样文件：") + sample_file.getFileName();

    // 3) 短锁发布。
    {
        const juce::ScopedLock lock (_graph_lock);
        auto* processor = GetNodeProcessorLocked (node_id);
        auto* utility = dynamic_cast<UtilityNodeProcessor*> (processor);
        if (utility == nullptr)
            return juce::String (u8"节点不存在或不是采样器节点");
        utility->SetSamplerSample (std::move (buffer), source_rate, path);
    }
    return {};
}

//==============================================================================
// 第 153 轮：为 kSf2 节点载入预置（**消息线程**）。
//   音色库头部按路径缓存（132 个预置的 pdta 只有 460 KB，但 1.8 GB 的文件
//   每次重读头部也要几十毫秒 —— 一轨一次就上百毫秒，打开工程会明显变慢）。
//   样本区间读取在 _graph_lock 之外，发布在锁内（与采样器同款）。
//==============================================================================
std::shared_ptr<Sf2Bank> MixEngine::GetSf2Bank (const juce::String& path)
{
    const auto it = _sf2_banks.find (path);
    if (it != _sf2_banks.end())
        return it->second;

    auto bank = std::make_shared<Sf2Bank>();
    juce::String error;
    if (! bank->Load (juce::File (path), error))
    {
        MixLog::Log ("sf2 bank load failed: " + error);
        _sf2_banks[path] = nullptr;   // 失败也缓存，避免反复重试拖慢加载
        return nullptr;
    }
    _sf2_banks[path] = bank;
    return bank;
}

juce::String MixEngine::LoadSf2Preset (MixNodeID node_id, const juce::String& path,
                                       int bank_index, int program)
{
    {
        const juce::ScopedLock lock (_graph_lock);
        const auto* info = GetEngineNode (node_id);
        if (info == nullptr || info->type != MixNodeType::kSf2)
            return juce::String (u8"节点不存在或不是 SF2 节点");
    }

    auto bank = GetSf2Bank (path);
    // 第 158 轮：内置音色没有磁盘库 → 不走 GetSf2Bank，直接取缓存/生成。
    if (bank == nullptr && ! path.startsWith ("builtin:"))
        return juce::String (u8"无法读取 SF2 音色库：") + juce::File (path).getFileName();

    auto preset = GetSf2PresetCached (path, bank_index, program);
    if (preset == nullptr)
        return juce::String (u8"SF2 预置无效：") + juce::String (bank_index) + "/"
               + juce::String (program) + " ("
               + (bank != nullptr ? bank->GetFileName() : juce::File (path).getFileName()) + ")";

    {
        const juce::ScopedLock lock (_graph_lock);
        auto* processor = GetNodeProcessorLocked (node_id);
        auto* utility = dynamic_cast<UtilityNodeProcessor*> (processor);
        if (utility == nullptr)
            return juce::String (u8"节点不存在或不是 SF2 节点");
        utility->SetSf2Preset (std::move (preset));
    }
    return {};
}

std::shared_ptr<const Sf2PresetData> MixEngine::GetSf2PresetCached (const juce::String& path,
                                                                   int bank_index, int program)
{
    // 第 158 轮：内置基础音色（"builtin:<序号>"）—— 不碰磁盘，直接内存生成。
    if (path.startsWith ("builtin:"))
    {
        const juce::String key = path + "|" + juce::String (bank_index) + "|" + juce::String (program);
        const auto cached = _sf2_presets.find (key);
        if (cached != _sf2_presets.end())
            return cached->second;

        auto builtin = BuildBuiltinSf2Preset (path.fromFirstOccurrenceOf (":", false, false)
                                                  .getIntValue());
        _sf2_presets[key] = builtin;
        return builtin;
    }

    const juce::String key = path + "|" + juce::String (bank_index) + "|" + juce::String (program);
    const auto it = _sf2_presets.find (key);
    if (it != _sf2_presets.end())
        return it->second;

    auto bank = GetSf2Bank (path);
    if (bank == nullptr)
    {
        _sf2_presets[key] = nullptr;
        return nullptr;
    }

    juce::String error;
    auto preset = bank->BuildPreset (bank_index, program, error);
    if (preset == nullptr)
    {
        MixLog::Log ("sf2 preset load failed: " + key + " : " + error);
        _sf2_presets[key] = nullptr;
        return nullptr;
    }
    _sf2_presets[key] = preset;
    return preset;
}

// 第 12 轮：meter 节点电平数据（UI 读取）。
bool MixEngine::GetNodeMeterData (MixNodeID node_id, float& peak_l, float& peak_r,
                                  float& rms_l, float& rms_r) const noexcept
{
    const juce::ScopedLock lock (_graph_lock);
    auto* processor = GetNodeProcessorLocked (node_id);
    auto* utility = dynamic_cast<const UtilityNodeProcessor*> (processor);
    if (utility == nullptr)
        return false;
    utility->GetMeterData (peak_l, peak_r, rms_l, rms_r);
    return true;
}

// 第 13 轮：env 触发状态（不存在时创建）。
// 第 18 轮（崩溃修复）：返回 shared_ptr；map 访问全程持 _env_trigger_lock
// （UI 线程并发 RemoveTrack / ResetAll 会 erase 同一条目）。
std::shared_ptr<EnvTriggerState> MixEngine::GetEnvTriggerState (int track_id) noexcept
{
    const juce::ScopedLock lock (_env_trigger_lock);
    auto& slot = _env_trigger_states[track_id];
    if (slot == nullptr)
        slot = std::make_shared<EnvTriggerState>();
    return slot;
}

void MixEngine::TriggerEnv (int track_id, double trigger_beat) noexcept
{
    // 仅 UI/测试线程调用（音频线程走已解析的 shared_ptr；见 ScheduleMidiForBlock）。
    const juce::ScopedLock lock (_env_trigger_lock);
    const auto it = _env_trigger_states.find (track_id);
    if (it != _env_trigger_states.end() && it->second != nullptr)
        it->second->Trigger (trigger_beat);
}

void MixEngine::SetEnvStatePointers (int track_id, std::atomic<double>* playhead_beats,
                                     std::atomic<bool>* playing) noexcept
{
    const auto state = GetEnvTriggerState (track_id);
    state->playhead_beats = playhead_beats;
    state->playing = playing;
}

void MixEngine::ForEachPlugin (const std::function<void (MixNodeID, juce::AudioProcessor*)>& fn) const
{
    const juce::ScopedLock lock (_graph_lock);
    for (const auto& entry : _engine_nodes)
    {
        if (entry.second.type != MixNodeType::kPluginFX
            && entry.second.type != MixNodeType::kPluginInstrument)
            continue;
        auto* graph_node = _graph->getNodeForId (entry.second.graph_node_id);
        if (graph_node != nullptr)
            fn (entry.first, graph_node->getProcessor());
    }
}

int MixEngine::GetLatencySamples() const noexcept
{
    const juce::ScopedLock lock (_graph_lock);
    const int graph_latency = _graph != nullptr ? _graph->getLatencySamples() : 0;
    // 第 146 轮（PDC）：补偿之后整个混音被**统一**推到"项目最大链路延迟"上，
    // 导出端必须多冲刷这么多采样，否则最晚那条轨的尾巴会被切掉。
    // ★ 没有任何插件延迟时 _pdc_project_max 恒为 0 → 返回值与引入 PDC 之前逐样本一致。
    return juce::jmax (graph_latency, _pdc_project_max.load (std::memory_order_relaxed));
}

juce::AudioProcessor* MixEngine::GetTrackOutProcessor (MixNodeID node_id) const noexcept
{
    const juce::ScopedLock lock (_graph_lock);
    const auto it = _engine_nodes.find (node_id);
    if (it == _engine_nodes.end())
        return nullptr;
    auto* graph_node = _graph->getNodeForId (it->second.graph_node_id);
    return graph_node != nullptr ? graph_node->getProcessor() : nullptr;
}

void MixEngine::DebugCopyLastRender (float* out_l, float* out_r, int max_samples) const
{
    const juce::ScopedLock lock (_graph_lock);
    const int n = juce::jmin (max_samples, _render_buffer.getNumSamples());
    for (int s = 0; s < n; ++s)
    {
        out_l[s] = _render_buffer.getSample (0, s);
        out_r[s] = _render_buffer.getNumChannels() > 1 ? _render_buffer.getSample (1, s) : 0.0f;
    }
}

int MixEngine::GetGraphNodeCount() const noexcept
{
    return _graph->getNumNodes();
}

// 第 19 轮诊断：某轨道在引擎里的指定类型节点数。
// 用途："轨道片段源(AudioIn)节点必须真的在
// 图里"，否则片段快照再正确也没有任何东西去混音（一次全局文本替换把
// CreateEngineNode 的 kAudioIn 分支误改成 kAudioInput，症状就是"整轨静音、
// 峰值恒为 0"，只靠听感排查非常费时）。
int MixEngine::CountEngineNodesOfType (int track_id, MixNodeType type) const noexcept
{
    const juce::ScopedLock lock (_graph_lock);
    int count = 0;
    for (const auto& entry : _engine_nodes)
        if (entry.second.track_id == track_id && entry.second.type == type)
            ++count;
    return count;
}

void MixEngine::DebugDumpGraph (juce::String& out) const
{
    for (const auto& entry : _engine_nodes)
    {
        const auto& info = entry.second;
    out += "node " + juce::String (entry.first) + " [type=" + juce::String ((int) info.type)
           + " track=" + juce::String (info.track_id) + " graph="
           + juce::String ((juce::int64) info.graph_node_id.uid) + "]\n";
    }
    for (const auto& conn : _graph->getConnections())
    {
        const MixNodeID src = FindModelNodeByGraphNode (conn.source.nodeID);
        const MixNodeID dst = FindModelNodeByGraphNode (conn.destination.nodeID);
        out += "  conn m" + juce::String ((juce::int64) src) + "(g"
               + juce::String ((juce::int64) conn.source.nodeID.uid) + "):"
               + juce::String (conn.source.channelIndex)
               + " -> m" + juce::String ((juce::int64) dst) + "(g"
               + juce::String ((juce::int64) conn.destination.nodeID.uid) + "):"
               + juce::String (conn.destination.channelIndex) + "\n";
    }
}

//==============================================================================
juce::AudioProcessorGraph::NodeID MixEngine::GetGroupInputGraphNode (int group_id) const noexcept
{
    const auto it = _group_audio_in_nodes.find (group_id);
    if (it == _group_audio_in_nodes.end())
        return {};
    const auto* info = GetEngineNode (it->second);
    return info != nullptr ? info->graph_node_id : juce::AudioProcessorGraph::NodeID();
}

//==============================================================================
MixError MixEngine::CreateEngineNode (int track_id, const MixNode& model_node)
{
    switch (model_node.type)
    {
        case MixNodeType::kAudioIn:
        {
            // 轨道片段源节点（每轨独立；状态由 AudioEngine 注入））
            auto state = std::make_unique<TrackSourceState>();
            TrackSourceState* state_ptr = state.get();
            auto processor = std::make_unique<TrackSourceProcessor> (state_ptr);
            auto node_ptr = _graph->addNode (std::move (processor));
            if (node_ptr == nullptr)
 return MixError::LayoutError ("无法创建轨道源节点");

            EngineNodeInfo info;
            info.graph_node_id = node_ptr->nodeID;
            info.type = MixNodeType::kAudioIn;
            info.track_id = track_id;
            info.num_inputs = 0;
            info.num_outputs = kAudioChannelsPerPin;
            info.pins = model_node.pins;
            _engine_nodes[model_node.id] = info;
            _source_states[model_node.id] = std::move (state);
            return MixError::Ok();
        }

        case MixNodeType::kMidiIn:
        {
            // 轨道 MIDI 源节点（每轨一个状态；AudioEngine 每块投递事件））
            auto& state = _midi_states[track_id];
            if (state == nullptr)
                state = std::make_unique<TrackMidiState>();
            TrackMidiState* state_ptr = state.get();

            auto processor = std::make_unique<TrackMidiSourceProcessor> (state_ptr);
            auto node_ptr = _graph->addNode (std::move (processor));
            if (node_ptr == nullptr)
 return MixError::LayoutError ("无法创建轨道 MIDI 源节点");

            EngineNodeInfo info;
            info.graph_node_id = node_ptr->nodeID;
            info.type = MixNodeType::kMidiIn;
            info.track_id = track_id;
            info.num_inputs = 0;
            info.num_outputs = 0;
            info.pins = model_node.pins;
            _engine_nodes[model_node.id] = info;
            return MixError::Ok();
        }

        case MixNodeType::kTrackAudioOut:
        case MixNodeType::kGroupAudioOut:
        {
            auto processor = std::make_unique<TrackOutProcessor>();

            // 第 64 轮（MCP 单轨电平）：为这条轨道挂一个峰值槽。
            // 槽用 shared_ptr 存进 map，处理器只持有裸指针 → 处理器先死也不会悬垂
            //（音频线程只是往一个仍然存活的 atomic 里写）。
            if (track_id > 0)
            {
                auto& slot = _track_peak_slots[track_id];
                if (slot == nullptr)
                    slot = std::make_shared<std::atomic<float>> (0.0f);
                processor->SetPeakSink (slot.get());

                // 第 94 轮（频谱按轨着色）：同时挂一个波形抽头。
                // 与上面同样的道理：shared_ptr 存进 map，处理器只持裸指针。
                auto& tap = _track_taps[track_id];
                if (tap == nullptr)
                    tap = std::make_shared<TrackAudioTap>();
                processor->SetTapSink (tap.get());
            }

            auto node_ptr = _graph->addNode (std::move (processor));
            if (node_ptr == nullptr)
 return MixError::LayoutError ("无法创建轨道输出节点");

            EngineNodeInfo info;
            info.graph_node_id = node_ptr->nodeID;
            info.type = model_node.type;
            info.track_id = track_id;
            info.num_inputs = kAudioChannelsPerPin;
            info.num_outputs = kAudioChannelsPerPin;
            info.pins = model_node.pins;
            _engine_nodes[model_node.id] = info;
            return MixError::Ok();
        }

        case MixNodeType::kGroupAudioIn:
        {
            // 组输入：直通节点，接收子级轨道求和信号（第 5 轮））
            auto processor = std::make_unique<GroupInProcessor>();
            auto node_ptr = _graph->addNode (std::move (processor));
            if (node_ptr == nullptr)
                return MixError::LayoutError ("failed to create node");


            EngineNodeInfo info;
            info.graph_node_id = node_ptr->nodeID;
            info.type = MixNodeType::kGroupAudioIn;
            info.track_id = track_id;
            info.num_inputs = kAudioChannelsPerPin;
            info.num_outputs = kAudioChannelsPerPin;
            info.pins = model_node.pins;
            _engine_nodes[model_node.id] = info;
            return MixError::Ok();
        }

        //======================================================================
        // 第 112 轮：MIDI 收发节点。
        // ★ 完全复用第 4 轮的广播双缓冲（BroadcastBusState 里已经有
        //   midi_write/midi_read 和 SwapBroadcastBuses 交换），不新建线程模型。
        //   Sender: acceptsMidi=true / producesMidi=true -> 可接 MIDI 上游；
        //   Receiver: producesMidi=true -> 可把总线里的事件推给 MIDI 下游。
        //   引脚是 PinDataType::kMidi，连接走 midiChannelIndex（见下方 ConnectPinsLocked）。
        //======================================================================
        case MixNodeType::kMidiSender:
        case MixNodeType::kMidiReceiver:
        case MixNodeType::kBroadcastSender:
        {
            const bool is_receiver = model_node.type == MixNodeType::kMidiReceiver
                                  || model_node.type == MixNodeType::kBroadcastReceiver;
            // 广播发送器：输入信号写入标签总线（第 4 轮））
            std::unique_ptr<juce::AudioProcessor> processor;
            if (is_receiver)
                processor = std::make_unique<BroadcastReceiverProcessor> (nullptr);
            else
                processor = std::make_unique<BroadcastSenderProcessor> (nullptr);
            auto node_ptr = _graph->addNode (std::move (processor));
            if (node_ptr == nullptr)
                return MixError::LayoutError (juce::String (u8"无法创建 MIDI/广播节点"));

            EngineNodeInfo info;
            info.graph_node_id = node_ptr->nodeID;
            info.type = model_node.type;
            info.track_id = track_id;
            info.num_inputs = is_receiver ? 0 : kAudioChannelsPerPin;
            info.num_outputs = kAudioChannelsPerPin;
            info.pins = model_node.pins;
            info.broadcast_label = model_node.broadcast_label;
            _engine_nodes[model_node.id] = info;
            return MixError::Ok();
        }

        case MixNodeType::kBroadcastReceiver:
        {
            // 广播接收器：从标签总线读取上一块数据输出（）
// 4 轮））
            auto processor = std::make_unique<BroadcastReceiverProcessor> (nullptr);
            auto node_ptr = _graph->addNode (std::move (processor));
            if (node_ptr == nullptr)
                return MixError::LayoutError ("failed to create node");


            EngineNodeInfo info;
            info.graph_node_id = node_ptr->nodeID;
            info.type = MixNodeType::kBroadcastReceiver;
            info.track_id = track_id;
            info.num_inputs = 0;
            info.num_outputs = kAudioChannelsPerPin;
            info.pins = model_node.pins;
            info.broadcast_label = model_node.broadcast_label;
            _engine_nodes[model_node.id] = info;
            return MixError::Ok();
        }

        case MixNodeType::kPluginFX:
        case MixNodeType::kPluginInstrument:
        {
            const auto plugin_it = _plugin_instances.find (model_node.id);
            if (plugin_it == _plugin_instances.end())
                return MixError::PluginNodeNotLoaded (model_node.id);

            // 所有权转移给图（addNode 接管），销毁由图负责）
            auto node_ptr = _graph->addNode (std::move (plugin_it->second));
            _plugin_instances.erase (plugin_it);
            if (node_ptr == nullptr)
 return MixError::LayoutError ("无法创建插件节点");

            // ）
// 11 轮：注册参数监听（VST3 原生界面/宿主改参 ）
// "最近控）
// 列表））
            if (node_ptr->getProcessor() != nullptr)
            {
                auto listener = std::make_unique<PluginParamListener>();
                listener->node_id = model_node.id;
                listener->on_changed = [this] (MixNodeID changed_node, int param_index)
                {
                    if (_on_plugin_param_changed)
                        _on_plugin_param_changed (changed_node, param_index);
                };
                // 第 52 轮：插件原生界面的参数手势 → "手动遮挡"（只有人手才会发）。
                listener->on_gesture = [this] (MixNodeID gesture_node, int param_index, bool begin)
                {
                    if (_on_plugin_param_gesture)
                        _on_plugin_param_gesture (gesture_node, param_index, begin);
                };
                node_ptr->getProcessor()->addListener (listener.get());
                _plugin_param_listeners[model_node.id] = std::move (listener);
            }

            EngineNodeInfo info;
            info.graph_node_id = node_ptr->nodeID;
            info.type = model_node.type;
            info.track_id = track_id;
            info.pins = model_node.pins;
            info.pin_signature = ComputePinSignature (model_node);
            _engine_nodes[model_node.id] = info;
            return MixError::Ok();
        }

        default:
            if (IsUtilityNodeType (model_node.type))
                return CreateUtilityEngineNode (track_id, model_node);
            return MixError::UnsupportedNodeType (model_node.type);
    }
}

// 内置 DSP 节点（第 12 轮）的引擎节点创建。
MixError MixEngine::CreateUtilityEngineNode (int track_id, const MixNode& model_node)
{
    const UtilityKind kind = UtilityKindForType (model_node.type);
    const int pin_count = model_node.type == MixNodeType::kCombine
                              ? juce::jlimit (2, 16, model_node.num_input_pins)
                              : juce::jlimit (2, 16, model_node.num_output_pins);
    auto processor = std::make_unique<UtilityNodeProcessor> (
        kind, pin_count, GetNodeParamDefs (model_node.type), &_probe_tap);
    auto* proc_ptr = processor.get();
    auto node_ptr = _graph->addNode (std::move (processor));
    if (node_ptr == nullptr)
        return MixError::LayoutError ("failed to create utility node");

    EngineNodeInfo info;
    info.graph_node_id = node_ptr->nodeID;
    info.type = model_node.type;
    info.track_id = track_id;
    info.pins = model_node.pins;
    info.pin_signature = ComputePinSignature (model_node);
    switch (kind)
    {
        case UtilityKind::kCombine:
            info.num_inputs = 2 * juce::jlimit (2, 16, model_node.num_input_pins);
            info.num_outputs = 2;
            break;
        case UtilityKind::kCrossover:
            info.num_inputs = 2;
            info.num_outputs = 2 * juce::jlimit (2, 16, model_node.num_output_pins);
            break;
        case UtilityKind::kMonoFold:
            info.num_inputs = 2;
            info.num_outputs = 1;
            break;
        case UtilityKind::kSplit:
            info.num_inputs = 2;
            info.num_outputs = 2;
            break;
        default:
            info.num_inputs = 2;
            info.num_outputs = 2;
            break;
    }
    _engine_nodes[model_node.id] = info;
    // 第 35 轮：填充"无锁参数写入"用的处理器指针缓存（与 _engine_nodes 同生命周期）。
    _utility_processors[model_node.id] = proc_ptr;

    // 同步模型参数（物理值）到处理器。
    const auto& values = model_node.param_values;
    const auto defs = GetNodeParamDefs (model_node.type);
    for (int i = 0; i < (int) values.size() && i < (int) defs.size(); ++i)
        proc_ptr->SetParamPhysical (i, values[(size_t) i]);

    // 第 13 轮：env 节点注入触发状态 + 包络数据（点/模式）。
    if (kind == UtilityKind::kEnv)
    {
        proc_ptr->SetEnvTriggerState (GetEnvTriggerState (track_id));
        proc_ptr->SetEnvData (model_node.env_points, model_node.env_curve_mode);
    }

    //==========================================================================
    // 第 148 轮（批次 4）：sampler 节点创建时按模型里保存的路径载入采样。
    // ★ 这里在 SyncTrackFromModel 的 _graph_lock 内，解码是**同步**的 ——
    //   大采样会让加载工程的耗时变长（音频回调短暂停顿）。
    //   第一版接受该代价（换实现简单、无生命周期风险）；交互路径（用户选文件）
    //   走 MixEngine::LoadSamplerSample，解码在锁外，不受此影响。
    //   找不到文件时只记日志：节点保持"无采样"（静音），缺样状态由 UI
    //   按文件存在性显示警示（照 MissingPluginDialog 的简化模式）。
    //==========================================================================
    if (kind == UtilityKind::kSampler && model_node.plugin.IsSet()
        && model_node.plugin.identifier.isNotEmpty())
    {
        const juce::File sample_file (model_node.plugin.identifier);
        if (sample_file.existsAsFile())
        {
            double source_rate = 44100.0;
            auto buffer = DecodeSampleFileForSampler (sample_file, source_rate);
            if (buffer != nullptr)
            {
                proc_ptr->SetSamplerSample (std::move (buffer), source_rate,
                                            model_node.plugin.identifier);
            }
            else
            {
                MixLog::Log ("sampler node " + juce::String ((juce::int64) model_node.id)
                             + ": sample decode failed: "
                             + model_node.plugin.identifier);
            }
        }
        else
        {
            MixLog::Log ("sampler node " + juce::String ((juce::int64) model_node.id)
                         + ": sample file missing: " + model_node.plugin.identifier);
        }
    }

    //==========================================================================
    // 第 153 轮：SF2 节点创建时按模型里保存的 "路径|bank|program" 载入预置。
    //   与采样器同理：这里是同步读盘（工程加载期间，音频已停），交互路径走
    //   MixEngine::LoadSf2Preset。
    //==========================================================================
    if (kind == UtilityKind::kSf2 && model_node.plugin.IsSet()
        && model_node.plugin.identifier.isNotEmpty())
    {
        juce::String sf2_path;
        int sf2_bank = 0;
        int sf2_program = 0;
        ParseSf2NodeIdentifier (model_node.plugin.identifier, sf2_path, sf2_bank, sf2_program);

        auto preset = GetSf2PresetCached (sf2_path, sf2_bank, sf2_program);
        if (preset != nullptr)
        {
            proc_ptr->SetSf2Preset (std::move (preset));
        }
        else
        {
            MixLog::Log ("sf2 node " + juce::String ((juce::int64) model_node.id)
                         + ": bank/preset missing: " + model_node.plugin.identifier);
        }
    }

    //==========================================================================
    // 第 156 轮：Bit Invader —— 模型里保存的波表在创建时推给处理器。
    //   波表不落在参数里（它是一张曲线，不是标量），见 MixNode::wavetable。
    //   没有表时处理器用解析锯齿兜底，所以这里不推也不会静音。
    //==========================================================================
    if (kind == UtilityKind::kBitInvader && model_node.wavetable.size() >= 2)
        proc_ptr->SetBitInvaderWave (model_node.wavetable);

    return MixError::Ok();
}

// 引脚几何签名：com/spl 的引脚数变化时引擎节点必须重建（总线布局变化）。
int MixEngine::ComputePinSignature (const MixNode& model_node) const
{
    if (! IsUtilityNodeType (model_node.type))
        return 0;
    return (juce::jlimit (2, 16, model_node.num_input_pins) << 8)
           | juce::jlimit (2, 16, model_node.num_output_pins);
}

void MixEngine::EraseEngineNode (MixNodeID node_id)
{
    const auto it = _engine_nodes.find (node_id);
    if (it == _engine_nodes.end())
        return;

    // 广播发送器被移除：注销其标签（仅当本节点是注册源时））
    if (it->second.type == MixNodeType::kBroadcastSender
        && it->second.broadcast_label.isNotEmpty())
        _broadcast_registry.Unregister (it->second.broadcast_label, node_id);

    // 第 13 轮修复：删除监听中的 probe 节点后，探针叠加仍持续往设备输出
    // 写入旧缓冲（listening/samples 残留）——播放时删除 probe = 持续噪音。
    if (it->second.type == MixNodeType::kProbe)
    {
        _probe_tap.samples.store (0, std::memory_order_relaxed);
        _probe_tap.listening.store (false, std::memory_order_relaxed);
        _probe_tap.buffer.clear();
    }

    //==========================================================================
    // 第 53 轮（用户报告"关闭程序时会崩溃"）：**拆节点 = 销毁它持有的插件实例**。
    //
    // 第三方插件在析构里崩（实测 Shortcircuit XT：`VST3ComponentHolder::terminate()`
    // 读空指针，rcx=0x0），旧写法 `_graph->removeNode(...)` 无保护 → **整个宿主被带走**。
    // 现在走带 SEH 的 `RemoveGraphNodeSafely`：崩了就兜住（内存泄漏），进程活着，
    // 并且**报出是哪个插件**（下次启动提示用户去修/删）。
    //==========================================================================
    juce::String plugin_name;
    if (auto* proc = GetNodeProcessorLocked (node_id))
        plugin_name = proc->getName();

    // ★ 第 65 轮（用户截图：退出后弹「插件「Track Audio Out」崩溃了，请升级或移除」）：
    //   `Track Audio Out` 是**我们自己的**内置节点，不是插件 —— 让用户"升级/移除插件"
    //   完全无从下手，而且内置节点本来就不该走"插件崩溃"这条用户提示。
    //
    //   规则：只有**第三方插件节点**（FX / 乐器，且不是内置 August Instrument）才上报给
    //   用户（写设置、下次启动弹窗）；内置节点即使销毁失败也只写日志 ——
    //   用户无法对它做任何动作，弹窗只会制造噪音。
    const bool is_third_party_node =
        (it->second.type == MixNodeType::kPluginFX
         || it->second.type == MixNodeType::kPluginInstrument)
        && plugin_name != "August Instrument";

    GraphCrashInfo remove_crash {};
    if (! RemoveGraphNodeSafely (*_graph, it->second.graph_node_id, &remove_crash))
    {
        // 若拿不到处理器名（已崩），退回用类型/标题给一个能认出来的说法。
        if (plugin_name.isEmpty())
            plugin_name = juce::String ("node ") + juce::String ((int) node_id);

        if (is_third_party_node)
        {
            ReportPluginTeardownCrash (plugin_name);
        }
        else
        {
            // 内置节点：只记日志（这是我们要修的 bug，不是用户能处理的事）。
            MixLog::Log ("INTERNAL NODE TEARDOWN CRASH: '" + plugin_name
                         + "' (type " + juce::String ((int) it->second.type)
                         + ") threw while being removed - host survived; NOT reported to the user");
        }
        // 注意：不 erase _engine_nodes 会让后续 sync 认为节点还在 —— 但图里已经
        // 删了一半，任何进一步操作都不可靠。所以还是按正常流程清理登记表。
    }

    _plugin_instances.erase (node_id);
    // 插件参数监听器随节点销毁（处理器已由图销毁，监听器指针不再被引用））
    _plugin_param_listeners.erase (node_id);
    _source_states.erase (node_id);
    // 第 35 轮：处理器已被图销毁，缓存指针必须先失效（否则 SetNodeParamFast 会踩悬垂指针）。
    _utility_processors.erase (node_id);
    _engine_nodes.erase (it);
}

void MixEngine::ReportPluginTeardownCrash (const juce::String& plugin_name) noexcept
{
    const juce::String name = plugin_name.isNotEmpty() ? plugin_name : juce::String ("unknown");
    MixLog::Log ("PLUGIN TEARDOWN CRASH: '" + name
                 + "' threw while being destroyed - host survived (its memory is leaked; "
                   "the plugin is buggy and should be updated or removed)");
    if (_on_plugin_teardown_crash)
        _on_plugin_teardown_crash (name);
}

MixError MixEngine::ConnectPinsLocked (const MixPinID& source, const MixPinID& dest)
{
    const auto* source_info = GetEngineNode (source.node_id);
    if (source_info == nullptr)
        return MixError::NodeNotFound (source.node_id);

    const auto* dest_info = GetEngineNode (dest.node_id);
    if (dest_info == nullptr)
        return MixError::NodeNotFound (dest.node_id);

    const MixPin* source_pin = FindPinInNode (*source_info, source.pin_index);
    if (source_pin == nullptr)
        return MixError::PinNotFound (source.node_id, source.pin_index);

    const MixPin* dest_pin = FindPinInNode (*dest_info, dest.pin_index);
    if (dest_pin == nullptr)
        return MixError::PinNotFound (dest.node_id, dest.pin_index);

    if (source_pin->kind != PinKind::kOutput)
        return MixError::PinDirection();
    if (dest_pin->kind != PinKind::kInput)
        return MixError::PinDirection();

    const auto type_error = ValidateConnectionTypes (source_pin->data_type, dest_pin->data_type);
    if (type_error.IsError())
        return type_error;

    const juce::AudioProcessorGraph::NodeID source_node = ResolveGraphNode (*source_info, true);
    const juce::AudioProcessorGraph::NodeID dest_node = ResolveGraphNode (*dest_info, false);

    if (source_pin->data_type == PinDataType::kMidi)
    {
        const juce::AudioProcessorGraph::Connection graph_connection {
            { source_node, juce::AudioProcessorGraph::midiChannelIndex },
            { dest_node, juce::AudioProcessorGraph::midiChannelIndex }
        };
        if (! _graph->isConnected (graph_connection)
            && ! _graph->addConnection (graph_connection))
            return MixError::LayoutError (juce::String (u8"无法建立 MIDI 连接（图拒绝）"));
        return MixError::Ok();
    }

    // 音频：引脚占用 physical_channel 起的 num_channels 个连续通道（默认 2）。
    // 源端通道与目标端通道分别按各自引脚的 physical_channel 映射
    // （主输入 L/R = 0/1，侧链输入 L/R = 2/3；输出引脚恒为 0/1）。
    // 越界通道（如单声道插件无侧链）跳过；全部失败才报错。
    // 已存在的连接视为成功（幂等重同步）。
    // 第 13 轮修复：单声道源（sep/mono 的单声道引脚，num_channels=1）连到
    // 立体声目标时复制到目标两通道——旧逻辑只映射目标通道 0（mono 输出只
    // 有左声道；sep.R 单声道引脚被接到目标左通道 = 声道错位）。
    // 第 14 轮修复：sep（kSplit）的两个单声道输出连到同一立体声目标时，
    // 复制到两通道会把 L+R 叠加到两个通道（左右声道完全相同 = "sep 完全无效"）。
    // sep 引脚携带声道身份（physical_channel 0=L、1=R），按身份映射：L->左、
    // R->右，不做复制；其余单声道源仍复制（居中）。
    const int source_capacity = source_info->num_outputs;
    const int dest_capacity = dest_info->num_inputs;
    int connected = 0;
    if (source_pin->num_channels == 1 && dest_pin->num_channels >= 2)
    {
        if (source_info->type == MixNodeType::kSplit)
        {
            // sep：按引脚声道身份映射（L 引脚 -> 目标左通道，R 引脚 -> 目标右通道）。
            const int source_channel = source_pin->physical_channel;
            const int dest_channel = dest_pin->physical_channel
                                     + juce::jmin (1, source_pin->physical_channel);
            if (source_channel < source_capacity && dest_channel < dest_capacity)
            {
                const juce::AudioProcessorGraph::Connection graph_connection {
                    { source_node, source_channel }, { dest_node, dest_channel }
                };
                if (_graph->isConnected (graph_connection)
                    || _graph->addConnection (graph_connection))
                    ++connected;
            }
        }
        else
        {
            // 其他单声道源 -> 立体声目标：源通道复制到目标两通道。
            const int source_channel = source_pin->physical_channel;
            for (int i = 0; i < 2; ++i)
            {
                const int dest_channel = dest_pin->physical_channel + i;
                if (source_channel >= source_capacity || dest_channel >= dest_capacity)
                    continue;
                const juce::AudioProcessorGraph::Connection graph_connection {
                    { source_node, source_channel }, { dest_node, dest_channel }
                };
                if (_graph->isConnected (graph_connection)
                    || _graph->addConnection (graph_connection))
                    ++connected;
            }
        }
    }
    else
    {
        const int per_pin = juce::jmin (source_pin->num_channels, dest_pin->num_channels);
        for (int i = 0; i < per_pin; ++i)
        {
            const int source_channel = source_pin->physical_channel + i;
            const int dest_channel = dest_pin->physical_channel + i;
            if (source_channel >= source_capacity || dest_channel >= dest_capacity)
                continue;

            const juce::AudioProcessorGraph::Connection graph_connection {
                { source_node, source_channel }, { dest_node, dest_channel }
            };
            if (_graph->isConnected (graph_connection) || _graph->addConnection (graph_connection))
                ++connected;
        }
    }
    if (connected == 0)
        return MixError::LayoutError (juce::String (u8"无法建立音频连接（通道越界或图拒绝）"));
    return MixError::Ok();
}

const MixEngine::EngineNodeInfo* MixEngine::GetEngineNode (MixNodeID node_id) const noexcept
{
    const auto it = _engine_nodes.find (node_id);
    return it != _engine_nodes.end() ? &it->second : nullptr;
}

MixEngine::EngineNodeInfo* MixEngine::GetMutableEngineNode (MixNodeID node_id) noexcept
{
    const auto it = _engine_nodes.find (node_id);
    return it != _engine_nodes.end() ? &it->second : nullptr;
}

const MixPin* MixEngine::FindPinInNode (const EngineNodeInfo& info, int pin_index) const noexcept
{
    for (const auto& pin : info.pins)
    {
        if (pin.id.pin_index == pin_index)
            return &pin;
    }
    return nullptr;
}

juce::AudioProcessorGraph::NodeID MixEngine::ResolveGraphNode (const EngineNodeInfo& info,
                                                               bool is_source) const noexcept
{
    switch (info.type)
    {
        case MixNodeType::kTrackAudioOut:
        case MixNodeType::kGroupAudioOut:
            // 轨道输出节点的输出端 = 目标）
// GroupAudioIn（第 5 轮））
// Master Limiter）
            // 音量/声像固定在其内部处理。扇出时取第一个目标（防御性：TrackAudioOut
            // 无输出引脚，正常不会作为连线源））
            if (is_source)
            {
                const auto targets = ResolveTrackOutTarget (info);
                return targets.empty() ? _audio_output_id : targets.front();
            }
            return info.graph_node_id;
        default:
            // AudioIn / MidiIn / 插件节点使用各自图节点（AudioIn = 轨道片段源，
            // MidiIn = 轨道 MIDI 源，均为每轨独立处理器））
            return info.graph_node_id;
    }
}


//==============================================================================
// 输出路由解析 / 图节点反查 / 插件通道数与侧链能力
//==============================================================================
std::vector<juce::AudioProcessorGraph::NodeID> MixEngine::ResolveTrackOutTarget (
    const EngineNodeInfo& out_node) const noexcept
{
    std::vector<juce::AudioProcessorGraph::NodeID> targets;
    for (const int target : out_node.route_targets)
    {
        if (target <= 0)
            continue;
        const auto group_in_it = _group_audio_in_nodes.find (target);
        if (group_in_it == _group_audio_in_nodes.end())
            continue;
        const auto* group_in = GetEngineNode (group_in_it->second);
        if (group_in != nullptr)
            targets.push_back (group_in->graph_node_id);
    }
    if (targets.empty())
    {
        //==========================================================================
        // 第 154 轮（用户："给 Master 加上混音图（把 Master 视为一个组，终点直接
        // 输出到音频设备上）"）：
        // 无目标组的输出 = 送往 Master。以前直接接 MasterGain，现在先接
        // **组 0 的 GroupAudioIn**（Master 组图），由它的 GroupAudioOut 再进设备。
        //   · owner == 0 的是 Master 组自己的输出 —— 它不能再回到自己的输入
        //     （否则自环静音），必须直连 MasterGain；
        //   · 组 0 的输入节点还不存在（引擎还没同步到它）时退回旧行为：
        //     宁可"少了 Master 组图上的效果"，也不能整轨没声。
        //==========================================================================
        if (out_node.track_id != 0)
        {
            const auto master_in = _group_audio_in_nodes.find (0);
            if (master_in != _group_audio_in_nodes.end())
            {
                const auto* master_node = GetEngineNode (master_in->second);
                if (master_node != nullptr)
                {
                    targets.push_back (master_node->graph_node_id);
                    return targets;
                }
            }
        }

        // 无组目标：是否接主总线（第 16 轮规则，见 SyncTrackFromModel 3.5 节注释）。
        // 图声明了输出节点时，只有声明者与"无音频输入的空输出节点"接 Master；
        // 有输入连线的非声明输出节点是被修掉的重复路径，不接。
        // 第 33 轮：Master 路由先进 **MasterGain**（主推子）再进限幅器——这样
        // 主推子才能决定"送进限幅器多大电平"，避免全局压限听成轨道间侧链。
        bool wire_to_master = out_node.is_declared_output || ! out_node.has_audio_input;

        if (! wire_to_master)
        {
            // ★ 第 139 轮（用户："载入工程后，连接到 Master Bus 的 Track Out 视觉上
            //   连接正常，但实际上没有声音；删除后重新连接才有反应"）：
            //   旧规则只看"本节点是不是声明输出"，而**声明输出可能只是个空壳**
            //   （没有任何音频输入 —— 真正接在链路末端的是另一个输出节点）。
            //   那种工程里两边都不接 Master：声明者没信号、末端被当重复路径砍掉，
            //   于是整轨静音，而节点图的副标题照样写"→ Master Bus"。
            //   兜底：只要本轨**没有任何**输出节点会接 Master，就必须有一个接上，
            //   否则这条轨在工程里等于不存在。
            bool sibling_wires_master = false;
            for (const auto& entry : _engine_nodes)
            {
                if (entry.second.graph_node_id == out_node.graph_node_id)
                    continue;
                if (entry.second.track_id != out_node.track_id)
                    continue;
                const auto sibling_type = entry.second.type;
                if (sibling_type != MixNodeType::kTrackAudioOut
                    && sibling_type != MixNodeType::kGroupAudioOut)
                    continue;
                if (entry.second.is_declared_output || ! entry.second.has_audio_input)
                {
                    sibling_wires_master = true;
                    break;
                }
            }
            wire_to_master = ! sibling_wires_master;
        }

        if (wire_to_master)
            targets.push_back (_master_gain_node_id);
    }
    return targets;
}

MixNodeID MixEngine::FindModelNodeByGraphNode (juce::AudioProcessorGraph::NodeID graph_node_id) const noexcept
{
    for (const auto& entry : _engine_nodes)
    {
        if (entry.second.graph_node_id == graph_node_id)
            return entry.first;
    }
    return kInvalidNodeID;
}

void MixEngine::RefreshPluginChannelCounts()
{
    for (auto& entry : _engine_nodes)
    {
        const auto type = entry.second.type;
        if (type != MixNodeType::kPluginFX && type != MixNodeType::kPluginInstrument)
            continue;

        auto* graph_node = _graph->getNodeForId (entry.second.graph_node_id);
        if (graph_node == nullptr)
            continue;

        auto* processor = graph_node->getProcessor();
        const int total_inputs = juce::jmax (0, processor->getTotalNumInputChannels());
        const int total_outputs = juce::jmax (0, processor->getTotalNumOutputChannels());
        entry.second.num_inputs = total_inputs;
        entry.second.num_outputs = total_outputs;

        //==========================================================================
        // 侧链判定（第 7 轮起按总线布局，不再只看总通道数）。
        //
        // ★ 第 81 轮（用户："侧链信号发送/接收器完全没有问题，但有时候会有莫名其妙的
        //   报错，以及莫名其妙的把我的图拆乱"）：**真因就在下面几行**。
        //   旧判定是 `second_input_bus->getNumberOfChannels() > 0`，而侧链总线在
        //   **还没有连线**时会被图/插件置成"禁用 = 0 通道"。于是：
        //     插件刚加载 / 图刚重建 → 侧链总线 0 通道 → 判成"不支持侧链"
        //     → 引擎里的侧链引脚被抹掉 → AudioEngineRouteSync 再照着删**模型**里的引脚
        //     → NodeGraphModel::RemovePin 顺手把连到它的线一起删 → 用户的图被拆乱，
        //       而且回不来（模型里的引脚已经没了）。
        //   现在只认"**有没有第二个输入总线**"（插件自己的总线布局不会骗人），
        //   通道数不再参与判定 —— 侧链引脚不会被误删。
        //==========================================================================
        bool sidechain_supported = false;
        if (processor->getBusCount (true) > 1)
            sidechain_supported = processor->getBus (true, 1) != nullptr;
        if (! sidechain_supported)
            sidechain_supported = total_inputs >= kSidechainMinInputs;

        // 不支持侧链：移除侧链引脚
        if (! sidechain_supported)
        {
            for (auto pin_it = entry.second.pins.begin(); pin_it != entry.second.pins.end();)
            {
                if (pin_it->visual_type == PinVisualType::kSidechainAudio)
                    pin_it = entry.second.pins.erase (pin_it);
                else
                    ++pin_it;
            }
        }
    }
}

bool MixEngine::PluginSupportsSidechain (MixNodeID node_id) const noexcept
{
    const juce::ScopedLock lock (_graph_lock);
    const auto* info = GetEngineNode (node_id);
    if (info == nullptr)
 return true;   // 未知（尚未同步）：保留侧链引脚，避免误删
    for (const auto& pin : info->pins)
    {
        if (pin.visual_type == PinVisualType::kSidechainAudio)
            return true;
    }
    return false;
}



//==============================================================================
// 拓扑同步入口：把一条轨道的节点图模型同步进全局引擎图（第 20 轮从 MixEngine.cpp
// 拆出）。调用方：AudioEngine::SyncTrackToMixGraphRecursive（消息线程）。
//==============================================================================
MixError MixEngine::SyncTrackFromModel (int track_id, const NodeGraphModel& graph_model)
{
    const juce::ScopedLock lock (_graph_lock);

    MixError first_error;
    bool created_plugin_node = false;

    // 1. 创建缺失的引擎节点
    std::set<MixNodeID> model_node_ids;
    for (const auto& entry : graph_model.GetNodes())
    {
        model_node_ids.insert (entry.first);
        const auto existing = _engine_nodes.find (entry.first);
        if (existing != _engine_nodes.end())
        {
            // 第 12 轮：com/spl 引脚数变化 -> 引擎节点必须重建（总线布局变化，
            // 否则旧处理器通道数与新引脚不匹配）。重建后连线在步骤 3 重新建立。
            if (existing->second.pin_signature != ComputePinSignature (entry.second))
            {
                EraseEngineNode (entry.first);
                const auto recreate_error = CreateEngineNode (track_id, entry.second);
                if (recreate_error.IsError() && ! first_error.IsError())
                    first_error = recreate_error;
            }
            else if (IsUtilityNodeType (entry.second.type))
            {
                // 参数同步（模型值 -> 处理器；自动化/UI 改参后）。
                auto* proc = dynamic_cast<UtilityNodeProcessor*> (GetNodeProcessor (entry.first));
                if (proc != nullptr)
                {
                    const auto defs = GetNodeParamDefs (entry.second.type);
                    for (int i = 0; i < (int) entry.second.param_values.size() && i < (int) defs.size(); ++i)
                        proc->SetParamPhysical (i, entry.second.param_values[(size_t) i]);
                    // 第 13 轮：env 包络数据同步（编辑器改动后）。
                    if (entry.second.type == MixNodeType::kEnv)
                    {
                        proc->SetEnvTriggerState (GetEnvTriggerState (track_id));
                        proc->SetEnvData (entry.second.env_points, entry.second.env_curve_mode);
                    }
                }
            }
            continue;
        }

        const auto create_error = CreateEngineNode (track_id, entry.second);
        if (create_error.IsError())
        {
            if (! first_error.IsError())
                first_error = create_error;
            continue;
        }
        if (entry.second.type == MixNodeType::kPluginFX
            || entry.second.type == MixNodeType::kPluginInstrument)
            created_plugin_node = true;
    }

    // 1.5 广播发送器标签注册 + 接收器绑定（第 4 轮）
    RegisterBroadcastSenders (track_id, graph_model, first_error);
    BindBroadcastReceivers (track_id, graph_model);

    // 2. 新增插件节点后必须重新 prepare，插件通道数才可信（VST3 提前不报告）
    if (created_plugin_node)
    {
        _graph->prepareToPlay (_sample_rate, _block_size);
        _prepared = true;
    }
    RefreshPluginChannelCounts();

    // 3. 连线（确保图已准备：IO 节点通道数在 prepareToPlay 后才就绪）
    if (! _prepared)
    {
        _graph->prepareToPlay (_sample_rate, _block_size);
        _prepared = true;
    }
    for (const auto& connection : graph_model.GetConnections())
    {
        const auto connect_error = ConnectPinsLocked (connection.source, connection.dest);
        if (connect_error.IsError() && ! first_error.IsError())
            first_error = connect_error;
    }

    // 3.5 轨道输出路由（第 5 轮起；第 7 轮扇出；第 8 轮 Pre-FX 抽头）：
    //   输出节点（TrackAudioOut/GroupAudioOut）按各自的 route_targets 接线到
    //   目标组 GroupAudioIn（P1-5：每个实例独立目标，互不污染）；
    //   无目标时 -> Master Limiter（P4-10，主总线最后一级）
    //   每个输出节点持有自己的目标列表拷贝（反序列化时逐节点独立）
    //
    //   第 16 轮 bug 修复（用户问题 13"导出整段金属摩擦声"的根因）：
    //   旧实现让**每个**输出节点在无组目标时都接到 Master。用户工程里每个
    //   乐器轨图都有两个 TrackAudioOut（节点 3、4，都由 Vital 扇出），
    //   于是同一路信号进主总线两次 —— 整轨电平 +6dB，5 轨叠加后主限幅器
    //   全程压限 = 刺耳的金属摩擦声。
    //   现在的规则：
    //     · 图**声明**了输出节点 -> 只有它接 Master；其余输出节点里
    //       「没有任何音频输入连线的空节点」接 Master（保留"多 Audio Out
    //       靠内部路由线汇流"的旧用法）；「有输入连线的死胡同分支」不接
    //       Master（就是被修掉的重复路径）。
    //     · 图未声明输出节点（异常的旧数据）-> 保持旧行为（只有一个就照旧）。
    {
        const MixNodeID declared_output = graph_model.GetOutputNode();
        bool declared_present = false;

        // 图未声明输出节点时的兜底：取**最后一个** TrackAudioOut/GroupAudioOut
        // 作为主输出（确定性约定，避免"最后一个"依赖 map 遍历顺序的不确定）。
        MixNodeID last_track_out = kInvalidNodeID;
        for (const auto& entry : _engine_nodes)
        {
            if (entry.second.track_id != track_id)
                continue;
            const auto type = entry.second.type;
            if (type != MixNodeType::kTrackAudioOut && type != MixNodeType::kGroupAudioOut)
                continue;
            if (entry.first > last_track_out)
                last_track_out = entry.first;
        }

        if (declared_output != kInvalidNodeID)
        {
            for (const auto& entry : _engine_nodes)
            {
                if (entry.second.track_id != track_id)
                    continue;
                const auto type = entry.second.type;
                if (type != MixNodeType::kTrackAudioOut && type != MixNodeType::kGroupAudioOut)
                    continue;
                if (entry.first == declared_output)
                {
                    declared_present = true;
                    break;
                }
            }
        }

        // 从模型连线推导"该输出节点是否有音频输入"。
        auto output_has_audio_input = [&graph_model] (MixNodeID out_node_id)
        {
            for (const auto& connection : graph_model.GetConnections())
            {
                if (connection.dest.node_id != out_node_id)
                    continue;
                // PinDataType::kAudio 才是音频（kMidi 不算）。
                if (connection.data_type == PinDataType::kAudio)
                    return true;
            }
            return false;
        };

        for (auto& entry : _engine_nodes)
        {
            if (entry.second.track_id != track_id)
                continue;
            const auto type = entry.second.type;
            if (type != MixNodeType::kTrackAudioOut && type != MixNodeType::kGroupAudioOut)
                continue;

            entry.second.is_declared_output = declared_present && entry.first == declared_output;
            entry.second.has_audio_input = output_has_audio_input (entry.first);
            if (! declared_present)
            {
                // 图**没有**声明输出节点（手工构造的图/部分旧工程）：
                // 此时不能靠"是否被声明"来判断，否则会把唯一的输出节点当成
                // 重复路径屏蔽掉 → 整轨静音（这正是本规则首版引入的回归）。
                // 约定：图中**最后一个** TrackAudioOut 作为主输出（图声明缺失时
                // 唯一可用的确定性约定），其余同类节点按普通平行输出处理。
                entry.second.is_declared_output = (entry.first == last_track_out);
            }
        }

        //--------------------------------------------------------------------------
        // ★ 第 139 轮（用户："载入工程后，连接到 Master Bus 的 Track Out 视觉上
        //   连接正常，但实际上没有声音；删除后重新连接才有反应"）：
        //
        //   真因：工程里声明的输出节点可能是个**空壳**（没有任何音频输入），
        //   真正的链路末端是同一个图里另一个输出节点。旧规则下：
        //     · 空壳是声明者 → 它接 Master，但它没有信号；
        //     · 真末端有输入、又不是声明者 → 被当成"重复路径"砍掉。
        //   两边都不出声，而节点图副标题照样写"→ Master Bus"。
        //   （用户工程的轨 1 就是这样：output=26 无输入，节点 3 才是 Vital 的终点。）
        //
        //   修法：声明者是空壳、而另一个输出节点有输入时，把"声明"改指到那个
        //   节点（多个有输入时取 id 最大的，确定性约定）。之后所有下游逻辑
        //   ——接 Master、副标题、静音门——都自动对齐，不再各判一套。
        //--------------------------------------------------------------------------
        if (declared_present)
        {
            bool declared_has_input = false;
            for (const auto& entry : _engine_nodes)
            {
                if (entry.second.track_id != track_id || entry.first != declared_output)
                    continue;
                declared_has_input = entry.second.has_audio_input;
                break;
            }

            if (! declared_has_input)
            {
                MixNodeID takeover = kInvalidNodeID;
                for (const auto& entry : _engine_nodes)
                {
                    if (entry.second.track_id != track_id)
                        continue;
                    const auto type = entry.second.type;
                    if (type != MixNodeType::kTrackAudioOut
                        && type != MixNodeType::kGroupAudioOut)
                        continue;
                    if (! entry.second.has_audio_input)
                        continue;
                    if (entry.first > takeover)
                        takeover = entry.first;
                }

                if (takeover != kInvalidNodeID)
                {
                    MixLog::Log ("track " + juce::String (track_id)
                                 + ": declared output " + juce::String (declared_output)
                                 + " has no audio input -> routing end is node "
                                 + juce::String (takeover));
                    for (auto& entry : _engine_nodes)
                    {
                        if (entry.second.track_id != track_id)
                            continue;
                        const auto type = entry.second.type;
                        if (type != MixNodeType::kTrackAudioOut
                            && type != MixNodeType::kGroupAudioOut)
                            continue;
                        entry.second.is_declared_output = (entry.first == takeover);
                    }
                }
            }
        }
    }
    for (auto& entry : _engine_nodes)
    {
        if (entry.second.track_id != track_id)
            continue;
        const auto type = entry.second.type;
        if (type != MixNodeType::kTrackAudioOut && type != MixNodeType::kGroupAudioOut)
            continue;

        // 从模型图拷贝本节点的路由目标（P1-5：逐节点独立，禁止共享默认对象）
        entry.second.route_targets = graph_model.GetNodeRouteTargets (entry.first);
    }

    // 先清理本轨旧路由连接（目标变更后旧连接残留会导致信号仍发往已移除的组）
    std::vector<juce::AudioProcessorGraph::Connection> stale_connections;
    for (const auto& engine_entry : _engine_nodes)
    {
        if (engine_entry.second.track_id != track_id)
            continue;
        const auto type = engine_entry.second.type;
        const bool is_out = type == MixNodeType::kTrackAudioOut || type == MixNodeType::kGroupAudioOut;
        const bool is_in = type == MixNodeType::kAudioIn || type == MixNodeType::kGroupAudioIn;
        if (! is_out && ! is_in)
            continue;

        for (const auto& graph_connection : _graph->getConnections())
        {
            if (graph_connection.source.nodeID != engine_entry.second.graph_node_id)
                continue;
            const MixNodeID dst_node = FindModelNodeByGraphNode (graph_connection.destination.nodeID);
            if (dst_node == kInvalidNodeID)
 continue;   // 设备输出（Master）/ Limiter 等非模型节点：保留
            const auto* dst_info = GetEngineNode (dst_node);
            if (dst_info == nullptr || dst_info->type != MixNodeType::kGroupAudioIn)
 continue;   // 模型内普通连接（模型连线）由 3.6 步骤清理
            stale_connections.push_back (graph_connection);
        }
    }
    for (const auto& stale : stale_connections)
        _graph->removeConnection (stale);

    // 输出节点接线（每节点独立目标）
    for (const auto& entry : _engine_nodes)
    {
        if (entry.second.track_id != track_id)
            continue;
        const auto type = entry.second.type;
        if (type != MixNodeType::kTrackAudioOut && type != MixNodeType::kGroupAudioOut)
            continue;

        const auto post_targets = ResolveTrackOutTarget (entry.second);
        MixLog::Log ("track " + juce::String (track_id) + " out node " + juce::String (entry.first)
                     + " (type " + juce::String ((int) entry.second.type)
                     + ", declared=" + juce::String (entry.second.is_declared_output ? 1 : 0)
                     + ", hasIn=" + juce::String (entry.second.has_audio_input ? 1 : 0)
                     + ", groupTargets=" + juce::String ((int) entry.second.route_targets.size())
                     + ") -> " + juce::String ((int) post_targets.size()) + " master/group targets");
        for (const auto target : post_targets)
        {
            _graph->addConnection ({ { entry.second.graph_node_id, 0 }, { target, 0 } });
            _graph->addConnection ({ { entry.second.graph_node_id, 1 }, { target, 1 } });
        }
    }

    // 3.6 清理图中已不在模型的连接（断开连线后引擎同步移除，效果立即停止））
    std::set<std::pair<MixNodeID, MixNodeID>> model_connection_pairs;
    for (const auto& connection : graph_model.GetConnections())
        model_connection_pairs.insert ({ connection.source.node_id, connection.dest.node_id });

    for (const auto& graph_connection : _graph->getConnections())
    {
        const MixNodeID src_node = FindModelNodeByGraphNode (graph_connection.source.nodeID);
        const MixNodeID dst_node = FindModelNodeByGraphNode (graph_connection.destination.nodeID);
        if (src_node == kInvalidNodeID || dst_node == kInvalidNodeID)
 continue;   // IO/输出节点（隐式主路由）不参与清理
        // 只处理本轨道模型节点之间的连接）
        if (model_node_ids.find (src_node) == model_node_ids.end()
            || model_node_ids.find (dst_node) == model_node_ids.end())
            continue;

        if (model_connection_pairs.find ({ src_node, dst_node }) == model_connection_pairs.end())
            _graph->removeConnection (graph_connection);
    }

    // 4. 清理本轨道在模型中已删除的节点）
    for (auto it = _engine_nodes.begin(); it != _engine_nodes.end();)
    {
        if (it->second.track_id == track_id
            && model_node_ids.find (it->first) == model_node_ids.end())
        {
            const MixNodeID node_to_remove = it->first;
            ++it;
            EraseEngineNode (node_to_remove);
        }
        else
        {
            ++it;
        }
    }

    // 4.5 清理已无任何发送器/接收器引用的广播总线）
    CleanupBroadcastBuses();

    // 5. 登记组轨道输入节点（供子级轨道路由解析））
    if (graph_model.GetInputNode() != kInvalidNodeID)
    {
        const auto* input_node = graph_model.GetNode (graph_model.GetInputNode());
        if (input_node != nullptr && input_node->type == MixNodeType::kGroupAudioIn)
            _group_audio_in_nodes[track_id] = input_node->id;
    }

    // 6. 第 146 轮：插件加载/卸载/路由变化都会改变链路延迟 → 重算 PDC。
    //    放在**最后**：此时节点都建好了、图也已 prepareToPlay（插件才报得准延迟）。
    //    每次同步都会重算（消息线程、几十个节点的图，代价可忽略），这样"改一条轨
    //    的插件"就能让**所有**轨的补偿一起更新，不需要逐轨触发。
    RefreshLatencyCompensationLocked();

    return first_error;
}


} // namespace august
