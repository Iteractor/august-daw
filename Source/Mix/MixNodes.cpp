#include "MixEngine.h"
#include "MixEngineInternal.h"
#include "MixLog.h"
#include <algorithm>
#include <deque>

#include <windows.h>

#include <cmath>
//==============================================================================
// MixEngine 的**公开节点 / 连线 API**（第 20 轮从 MixEngine.cpp 拆出）。
//
// 内容：广播总线（sender/receiver 注册、清理、双缓冲交换）、插件节点的装载与
// 移除、模型节点到图节点的增删连线入口，以及 UI 侧要用的节点查询/参数/电平 API。
// 全部在**消息线程**调用；与音频线程之间只靠 _graph_lock 隔离。
// 私有的引擎节点创建/引脚解析在 MixNodesInternal.cpp。
//==============================================================================

namespace august {

//==============================================================================
// 广播（第 4 轮）
//==============================================================================
void MixEngine::RegisterBroadcastSenders (int track_id, const NodeGraphModel& graph_model,
                                          MixError& first_error)
{
    for (const auto& entry : graph_model.GetNodes())
    {
        // 第 112 轮：MIDI 发送器走同一套标签注册/双缓冲总线。
        if (entry.second.type != MixNodeType::kBroadcastSender
            && entry.second.type != MixNodeType::kMidiSender)
            continue;

        const MixNodeID node_id = entry.first;
        const juce::String label = entry.second.broadcast_label;
        auto* info = GetMutableEngineNode (node_id);

        // 标签被清空：注销旧标签（仅当本节点是注册源））
        if (label.isEmpty())
        {
            if (info != nullptr && info->broadcast_label.isNotEmpty())
            {
                _broadcast_registry.Unregister (info->broadcast_label, node_id);
                info->broadcast_label.clear();
            }
            continue;
        }

        // 标签被修改（A -> B）：先注销旧标签（仅当本节点是注册源）
        if (info != nullptr && info->broadcast_label.isNotEmpty()
            && info->broadcast_label != label)
            _broadcast_registry.Unregister (info->broadcast_label, node_id);

        // 信号类型 = 发送器输入引脚类型（音频默认；模型可改 Midi）
        PinDataType signal_type = PinDataType::kAudio;
        const auto* node = graph_model.GetNode (node_id);
        if (node != nullptr && ! node->pins.empty())
            signal_type = node->pins[0].data_type;

        BroadcastSourceInfo source_info;
        source_info.source_track_id = track_id;
        source_info.source_node_id = node_id;
        source_info.signal_type = signal_type;

        // 标签冲突：不允许静默覆盖（UI 提示"标签冲突"后由用户决定改名）
        const auto register_error = _broadcast_registry.Register (label, source_info);
        if (register_error.IsError())
        {
            if (! first_error.IsError())
                first_error = register_error;
            if (info != nullptr)
// info->broadcast_label = label;   // 保留显示，但引擎不建总线
            continue;
        }

        // 确保总线存在（双缓冲按渲染容量预置；创建时清零——setSize 不保证
        // 清零，未初始化的 audio_read 会在第一块被读走导致限幅器误触发）
        auto& bus = _broadcast_buses[label];
        if (bus == nullptr)
        {
            bus = std::make_unique<BroadcastBusState>();
            bus->audio_write.setSize (2, kMaxRenderSamples);
            bus->audio_read.setSize (2, kMaxRenderSamples);
            bus->audio_write.clear();
            bus->audio_read.clear();
        }

        if (info != nullptr)
        {
            info->broadcast_label = label;
            auto* graph_node = _graph->getNodeForId (info->graph_node_id);
            if (graph_node != nullptr)
            {
                auto* processor = static_cast<BroadcastSenderProcessor*> (graph_node->getProcessor());
                processor->SetBus (bus.get());
            }
        }
    }
}

void MixEngine::BindBroadcastReceivers (int track_id, const NodeGraphModel& graph_model)
{
    ignoreUnused (track_id);

    // 更新本轨道模型接收器节点的引擎引脚定义（输出类型跟随源））
    for (const auto& entry : graph_model.GetNodes())
    {
        // 第 112 轮：MIDI 接收器也在这里绑定总线。
        if (entry.second.type != MixNodeType::kBroadcastReceiver
            && entry.second.type != MixNodeType::kMidiReceiver)
            continue;

        auto* info = GetMutableEngineNode (entry.first);
        if (info == nullptr)
            continue;
        info->broadcast_label = entry.second.broadcast_label;

        BroadcastSourceInfo source_info;
        const bool source_found = entry.second.broadcast_label.isNotEmpty()
                                  && _broadcast_registry.GetSource (entry.second.broadcast_label,
                                                                    source_info);
        if (source_found && ! info->pins.empty())
        {
            info->pins[0].data_type = source_info.signal_type;
            info->pins[0].visual_type = source_info.signal_type == PinDataType::kMidi
                                            ? PinVisualType::kMidi : PinVisualType::kMainAudio;
        }
    }

    // 全量重绑：发送器可能在其他轨道的同步中才出现，接收器必须在此刻重新查找总线）
    for (auto& entry : _engine_nodes)
    {
        if (entry.second.type != MixNodeType::kBroadcastReceiver
            && entry.second.type != MixNodeType::kMidiReceiver)
            continue;

        auto* graph_node = _graph->getNodeForId (entry.second.graph_node_id);
        if (graph_node == nullptr)
            continue;
        auto* processor = static_cast<BroadcastReceiverProcessor*> (graph_node->getProcessor());

        const auto bus_it = _broadcast_buses.find (entry.second.broadcast_label);
        processor->SetBus (bus_it != _broadcast_buses.end() ? bus_it->second.get() : nullptr);
    }
}

void MixEngine::CleanupBroadcastBuses()
{
    for (auto it = _broadcast_buses.begin(); it != _broadcast_buses.end();)
    {
        bool in_use = false;
        for (const auto& entry : _engine_nodes)
        {
            if (entry.second.type == MixNodeType::kBroadcastSender
                || entry.second.type == MixNodeType::kBroadcastReceiver
                || entry.second.type == MixNodeType::kMidiSender
                || entry.second.type == MixNodeType::kMidiReceiver)
            {
                if (entry.second.broadcast_label == it->first)
                {
                    in_use = true;
                    break;
                }
            }
        }
        if (in_use)
            ++it;
        else
            it = _broadcast_buses.erase (it);
    }
}

void MixEngine::SwapBroadcastBuses() noexcept
{
    // 双缓冲：把本块写入内容复制到读侧，清空写侧（固定容量，无分配））
    for (auto& entry : _broadcast_buses)
    {
        BroadcastBusState& bus = *entry.second;
        const int channels = juce::jmin (bus.audio_read.getNumChannels(),
                                         bus.audio_write.getNumChannels());
        for (int c = 0; c < channels; ++c)
            bus.audio_read.copyFrom (c, 0, bus.audio_write, c, 0, bus.audio_write.getNumSamples());
        bus.audio_write.clear();
        bus.midi_read = bus.midi_write;
        bus.midi_write.clear();
    }
}

MixError MixEngine::LoadPluginNode (MixNodeID node_id, MixNodeType type,
                                    std::unique_ptr<juce::AudioProcessor> plugin)
{
    if (plugin == nullptr)
 return MixError::InvalidArgument ("插件实例为空");
    if (type != MixNodeType::kPluginFX && type != MixNodeType::kPluginInstrument)
 return MixError::InvalidArgument ("LoadPluginNode 只接受插件节点类型");

    const juce::ScopedLock lock (_graph_lock);
    if (_engine_nodes.find (node_id) != _engine_nodes.end()
        || _plugin_instances.find (node_id) != _plugin_instances.end())
 return MixError::InvalidArgument (juce::String (u8"节点已存在（引擎节点或已注册实例）"));

    _plugin_instances[node_id] = std::move (plugin);
    return MixError::Ok();
}

//==============================================================================
MixNodeID MixEngine::AddNodeToGraph (MixNodeType type, const juce::String& title)
{
    const juce::ScopedLock lock (_graph_lock);

    const MixNodeID node_id = _next_engine_node_id++;
    MixNode model_node;
    model_node.id = node_id;
    model_node.type = type;
    model_node.title = title.isEmpty() ? MixNodeTypeDefaultTitle (type) : title;
    model_node.pins = CreatePinsForType (node_id, type);

    const auto create_error = CreateEngineNode (0, model_node);
    if (create_error.IsError())
        return kInvalidNodeID;
    return node_id;
}


} // namespace august
