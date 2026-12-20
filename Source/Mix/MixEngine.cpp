#include "MixEngine.h"
#include <cstdio>
#include <set>
#include "MixEngineInternal.h"
#include "MixLog.h"
#include <algorithm>
#include <deque>

#include <windows.h>

#include <cmath>
//==============================================================================
// MixEngine 的**主总线与编排**部分（第 20 轮从 2876 行的 MixEngine.cpp 拆出）。
//
//   MixEngine.cpp        本文件：Master Limiter、构造/析构、
//                        Prepare/ProcessBlock/Queue*/RemoveTrack/ResetAll
//   TrackProcessors.cpp  TrackOut / TrackSource / TrackMidiSource + SEH 防护
//   MixInstrumentDsp.cpp 内置乐器 / GroupIn / Broadcast 收发
//   MixNodes.cpp         广播注册、公开节点/连线 API
//   MixNodesInternal.cpp 私有引擎节点工具（创建/删除/引脚解析/查询/dump）
//   MixProcDsp.cpp       内置 DSP 节点；MixPitchDsp.cpp pitch 变调
//==============================================================================

namespace august {

// 渲染缓冲容量/侧链常量与 ProcessGraphBlockSafely 的声明在 MixEngineInternal.h。

//==============================================================================
// 插件参数监听（第 11 轮）与图渲染 SEH 防护的声明都在 MixEngineInternal.h，
// 实现分别在 MixNodesInternal.cpp / TrackProcessors.cpp。


//==============================================================================
// MasterLimiterProcessor（P4-10，Bug #15 + 第 12 轮重构：去除音频率方波化）
//==============================================================================
// 旧实现逐样本即时 attack：峰值超阈值时增益 = 阈值 / 峰值（跟随瞬时幅值），
// 重限幅下输出 = 全幅方波（±1.0116，谐波直达奈奎斯特）——即"导出/实时高频
// 刺耳噪音"的根源（Vital 默认音色电平即超过 0dBFS，任何工程都会触发）。
// 新实现：10ms 前瞻延迟线 + 0.5ms 平滑 attack + 100ms release——增益在峰值
// 到达前就开始平滑下降，输出为原波形按包络缩放（无音频率增益调制）。
MasterLimiterProcessor::MasterLimiterProcessor()
{
    setBusesLayout ({ { juce::AudioChannelSet::stereo() }, { juce::AudioChannelSet::stereo() } });
}

const juce::String MasterLimiterProcessor::getName() const
{
    return "Master Limiter";
}

void MasterLimiterProcessor::prepareToPlay (double sample_rate, int samples_per_block)
{
    ignoreUnused (samples_per_block);
    _sample_rate = sample_rate > 0.0 ? sample_rate : 44100.0;
    _gain_env = 1.0f;
    _nan_count = 0;
    const int lookahead = juce::jmax (64, (int) (_sample_rate * kLookaheadSeconds));
    _delay_line.setSize (2, lookahead + 1);
    _delay_line.clear();
    _delay_write = 0;
    _attack_coeff = (float) std::exp (-1.0 / (_sample_rate * kAttackSeconds));
    _release_coeff = (float) std::exp (-1.0 / (_sample_rate * kReleaseSeconds));
    // 第 16 轮：滑动窗口峰值状态（与延迟线等长，一次性分配，音频线程不再分配）。
    _window_ring.assign ((size_t) (lookahead + 1), 0.0f);
    _peak_window.clear();
    _window_fill = 0;
    _sample_counter = 0;
    // JUCE 8：延迟经 setLatencySamples 上报（图/引擎据此补偿与冲刷导出尾部）
    setLatencySamples (lookahead);
}

void MasterLimiterProcessor::releaseResources()
{
}

void MasterLimiterProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    ignoreUnused (midi);

    const int num_samples = buffer.getNumSamples();
    const int num_channels = buffer.getNumChannels();
    if (num_samples <= 0 || num_channels <= 0)
        return;

    // NaN/Inf 净化（Bug #14）：非有限样本清零并计数（导出电锯声防御）
    bool found_non_finite = false;
    for (int c = 0; c < num_channels; ++c)
    {
        float* data = buffer.getWritePointer (c);
        for (int s = 0; s < num_samples; ++s)
        {
            if (! std::isfinite (data[s]))
            {
                data[s] = 0.0f;
                found_non_finite = true;
                ++_nan_count;
            }
        }
    }
    if (found_non_finite)
        MixLog::Log ("master limiter: sanitized NaN/Inf samples (total "
                     + juce::String (_nan_count) + ")");

    //==========================================================================
    // 第 40 轮（用户要求）：**总门限可关闭，默认关闭**。
    // 关闭 = 真旁通：不做增益衰减、不进前瞻延迟线（延迟归零），
    // 只保留上面的 NaN/Inf 净化（那是防御措施，不是音质处理，永远留着）。
    //==========================================================================
    if (! _enabled.load (std::memory_order_relaxed) || _bypass_for_test)
    {
        _diag.blocks_processed += 1;
        _diag.samples_processed += num_samples;
        _diag.last_block_samples = num_samples;
        _diag.latency_reported = 0;
        _diag.last_gain_env = 1.0f;
        {
            float in_peak = 0.0f, out_peak = 0.0f;
            for (int c = 0; c < num_channels; ++c)
            {
                in_peak = juce::jmax (in_peak, buffer.getMagnitude (c, 0, num_samples));
                out_peak = in_peak;
            }
            _diag.last_in_peak = in_peak;
            _diag.last_window_peak = in_peak;
            _diag.last_out_peak = out_peak;
        }
        return;
    }

    // 环形延迟线：大小 = 前瞻 + 1（输出延迟恰好 = 前瞻）
    const int ring_size = _delay_line.getNumSamples();
    const int channels = juce::jmin (num_channels, _delay_line.getNumChannels());
    if (ring_size < 2 || channels <= 0)
        return;

    // 第 48 轮：阈值从 **+0.1dBFS(1.0116)** 改成 **−0.1dBFS(0.9885)**。
    //
    // 旧值在 0dBFS **之上**：限幅器"放行"到 1.0116，于是任何写盘/设备输出都会在
    // 0dBFS 处硬削顶 —— 这正是"导出刺耳噪声"在限幅器工作时的残留部分
    // （实测：过载工程开了限幅器仍 peak=1.0305、1.21% 样本被削）。
    // 改成低于 0dBFS 后，限幅器成为**真正的安全顶**（标准做法：留 ~0.1dB 真峰余量），
    // 实时与导出都受益；听感上 0.2dB 的差别不可闻。
    constexpr float kThreshold = 0.988553094f;   // 10^(-0.1/20)
    constexpr float kMaxGain = 1.0f;

    const int window_size = (int) _window_ring.size();
    if (window_size != ring_size)
        _window_ring.assign ((size_t) ring_size, 0.0f);

    // 诊断记录（第 16 轮）。
    _diag.blocks_processed += 1;
    _diag.samples_processed += num_samples;
    _diag.last_block_samples = num_samples;
    _diag.ring_size = ring_size;
    _diag.latency_reported = getLatencySamples();
    {
        float in_peak = 0.0f;
        for (int c = 0; c < num_channels; ++c)
            for (int s = 0; s < num_samples; ++s)
                in_peak = juce::jmax (in_peak, std::fabs (buffer.getSample (c, s)));
        _diag.last_in_peak = in_peak;
    }

    // 诊断旁路：直通 + 单位增益（不看延迟线、不改增益）。
    if (_bypass_for_test)
    {
        _diag.last_gain_env = 1.0f;
        _diag.last_out_peak = _diag.last_in_peak;
        return;
    }

    for (int s = 0; s < num_samples; ++s)
    {
        // 环形回绕（写前检查：_delay_write 上一轮可能已推进到 ring_size）
        if (_delay_write >= ring_size)
            _delay_write = 0;

        // 本样本的峰值（多通道取最大）
        float sample_peak = 0.0f;
        for (int c = 0; c < channels; ++c)
        {
            const float value = buffer.getSample (c, s);
            _delay_line.setSample (c, _delay_write, value);
            sample_peak = juce::jmax (sample_peak, std::fabs (value));
        }

        // 1) 维护"最近 lookahead+1 个样本"的滑动窗口最大值（单调递减双端队列）。
        //    索引用**单调递增的绝对样本序号**（_sample_counter）而不是环绕的
        //    _delay_write——后者每块结束会回到 0，导致过期峰值永远不弹出、
        //    窗口峰值永久停在历史最大值（增益永不释放）。环形缓冲只用于存储。
        const int ring_index = _delay_write;
        const int64 now = _sample_counter;
        const int64 expire_before = now - (window_size - 1);
        while (! _peak_window.empty() && _peak_window.front().index < expire_before)
            _peak_window.pop_front();
        while (! _peak_window.empty() && _peak_window.back().value <= sample_peak)
            _peak_window.pop_back();
        _peak_window.push_back ({ sample_peak, now });
        _window_ring[(size_t) ring_index] = sample_peak;
        if (_window_fill < window_size)
            ++_window_fill;

        // 窗口未填满时（起播/重开设备）也要把已有样本算进去，避免开头漏限幅。
        float window_peak = _peak_window.empty() ? 0.0f : _peak_window.front().value;
        if (_window_fill < window_size)
        {
            // 只扫描已填充部分（最多一窗，且仅在前 window_size 个样本发生一次）。
            for (int i = 0; i < _window_fill; ++i)
                window_peak = juce::jmax (window_peak, _window_ring[(size_t) i]);
        }

        // 2) 增益由**窗内峰值**驱动（不是当前样本）：窗内峰值只在真正的峰滑出后
        //    才变化，所以增益包络平滑，不会以信号频率波动（旧实现的金属声根因）。
        if (window_peak > kThreshold)
        {
            const float target = kThreshold / window_peak;
            if (target < _gain_env)
                _gain_env = target + (_gain_env - target) * _attack_coeff;
        }
        else if (_gain_env < kMaxGain)
        {
            // 只在"当前有衰减"时才朝单位增益释放（与旧实现语义一致；
            // 用 else if 而不是无条件 else，避免增益已在 1.0 时做无谓的指数运算）。
            _gain_env = kMaxGain + (_gain_env - kMaxGain) * _release_coeff;
            if (_gain_env > 0.9999f)
                _gain_env = kMaxGain;
        }

        // 3) 输出 = 延迟线中 lookahead 样本之前的位置（读取后再覆写，无别名）
        int out_pos = _delay_write + 1;
        if (out_pos >= ring_size)
            out_pos = 0;
        for (int c = 0; c < channels; ++c)
            buffer.setSample (c, s, _delay_line.getSample (c, out_pos) * _gain_env);

        ++_delay_write;

        // 诊断：记录最后一个样本的窗口峰值 / 增益 / 输出。
        _diag.last_window_peak = window_peak;
        _diag.last_gain_env = _gain_env;
        _diag.last_out_peak = std::fabs (buffer.getSample (0, s));

        ++_sample_counter;
    }
}

//==============================================================================
// MasterGainProcessor（第 33 轮）：主输出音量，放在主限幅器之前。
// 为什么不能在限幅器之后乘？见 MixEngine.h 的说明（会保留"轨道间侧链"感）。
//==============================================================================
MasterGainProcessor::MasterGainProcessor()
{
    setBusesLayout ({ { juce::AudioChannelSet::stereo() }, { juce::AudioChannelSet::stereo() } });
}

const juce::String MasterGainProcessor::getName() const
{
    return "Master Gain";
}

void MasterGainProcessor::prepareToPlay (double sample_rate, int samples_per_block)
{
    ignoreUnused (sample_rate, samples_per_block);
}

void MasterGainProcessor::releaseResources()
{
}

void MasterGainProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    ignoreUnused (midi);
    // 音频线程：只读一个原子量 + 逐样本乘。无锁、不分配。
    const float gain = _gain.load (std::memory_order_relaxed);
    if (gain == 1.0f)
        return;   // 单位增益直接跳过（默认路径零开销）
    buffer.applyGain (gain);
}

double MasterGainProcessor::getTailLengthSeconds() const
{
    return 0.0;
}

bool MasterGainProcessor::hasEditor() const
{
    return false;
}

juce::AudioProcessorEditor* MasterGainProcessor::createEditor()
{
    return nullptr;
}

bool MasterGainProcessor::acceptsMidi() const
{
    return false;
}

bool MasterGainProcessor::producesMidi() const
{
    return false;
}

int MasterGainProcessor::getNumPrograms()
{
    return 0;
}

int MasterGainProcessor::getCurrentProgram()
{
    return 0;
}

void MasterGainProcessor::setCurrentProgram (int index)
{
    ignoreUnused (index);
}

const juce::String MasterGainProcessor::getProgramName (int index)
{
    ignoreUnused (index);
    return {};
}

void MasterGainProcessor::changeProgramName (int index, const juce::String& new_name)
{
    ignoreUnused (index, new_name);
}

void MasterGainProcessor::getStateInformation (juce::MemoryBlock& dest_data)
{
    ignoreUnused (dest_data);
}

void MasterGainProcessor::setStateInformation (const void* data, int size_in_bytes)
{
    ignoreUnused (data, size_in_bytes);
}

double MasterLimiterProcessor::getTailLengthSeconds() const
{
    return 0.0;
}

bool MasterLimiterProcessor::hasEditor() const
{
    return false;
}

juce::AudioProcessorEditor* MasterLimiterProcessor::createEditor()
{
    return nullptr;
}

bool MasterLimiterProcessor::acceptsMidi() const
{
    return false;
}

bool MasterLimiterProcessor::producesMidi() const
{
    return false;
}

int MasterLimiterProcessor::getNumPrograms()
{
    return 0;
}

int MasterLimiterProcessor::getCurrentProgram()
{
    return 0;
}

void MasterLimiterProcessor::setCurrentProgram (int index)
{
    ignoreUnused (index);
}

const juce::String MasterLimiterProcessor::getProgramName (int index)
{
    ignoreUnused (index);
    return {};
}

void MasterLimiterProcessor::changeProgramName (int index, const juce::String& new_name)
{
    ignoreUnused (index, new_name);
}

void MasterLimiterProcessor::getStateInformation (juce::MemoryBlock& dest_data)
{
    ignoreUnused (dest_data);
}

void MasterLimiterProcessor::setStateInformation (const void* data, int size_in_bytes)
{
    ignoreUnused (data, size_in_bytes);
}

//==============================================================================
// MixEngine
//==============================================================================
MixEngine::MixEngine()
    : _graph (std::make_unique<juce::AudioProcessorGraph>())
{
    // 图总线布局（立体声输入/输出）决定 IO 节点的通道数，
    // 必须在创建 IO 节点之前设置（与乐器轨图同样的踩坑规避）
    _graph->setBusesLayout ({ { juce::AudioChannelSet::stereo() }, { juce::AudioChannelSet::stereo() } });

    auto input_proc = std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
        juce::AudioProcessorGraph::AudioGraphIOProcessor::audioInputNode);
    _audio_input_id = _graph->addNode (std::move (input_proc))->nodeID;

    auto output_proc = std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
        juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode);
    _audio_output_id = _graph->addNode (std::move (output_proc))->nodeID;

    auto midi_proc = std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
        juce::AudioProcessorGraph::AudioGraphIOProcessor::midiInputNode);
    _midi_input_id = _graph->addNode (std::move (midi_proc))->nodeID;

    // Master Gain（第 33 轮）：主输出音量，**在主限幅器之前**。
    // 链路：所有 Master 路由 -> MasterGain -> MasterLimiter -> 设备输出。
    // 这样主推子往下拉 = 送进限幅器的电平变小 = 限幅器退出工作，轨道之间不再
    // 因为"谁顶到了总和峰值"而互相牵连（用户反馈的"轨道间侧链"）。
    auto gain_proc = std::make_unique<MasterGainProcessor>();
    auto gain_node = _graph->addNode (std::move (gain_proc));
    _master_gain_node_id = gain_node->nodeID;

    // Master Limiter（P4-10）：主总线最后一级（限幅保护）。
    // 实时与离线导出共用同一路径。
    auto limiter_proc = std::make_unique<MasterLimiterProcessor>();
    auto limiter_node = _graph->addNode (std::move (limiter_proc));
    _master_limiter_id = limiter_node->nodeID;
    _graph->addConnection ({ { _master_gain_node_id, 0 }, { _master_limiter_id, 0 } });
    _graph->addConnection ({ { _master_gain_node_id, 1 }, { _master_limiter_id, 1 } });
    _graph->addConnection ({ { _master_limiter_id, 0 }, { _audio_output_id, 0 } });
    _graph->addConnection ({ { _master_limiter_id, 1 }, { _audio_output_id, 1 } });

    // 宿主播放头（P0-1）：AudioProcessorGraph 在渲染时把本对象分发给所有插件节点
    _graph->setPlayHead (&_playhead);

    _render_buffer.setSize (2, kMaxRenderSamples);
}

MixEngine::~MixEngine()
{
    //==========================================================================
    // 第 53 轮（用户报告"关闭程序时会崩溃"）：**逐个节点带 SEH 保护地拆除**。
    //
    // 为什么不直接让 `_graph`（unique_ptr 成员）隐式析构：
    //   ① 那是一条龙析构，某个坏插件在析构里崩（实测 Shortcircuit XT 的
    //      `VST3ComponentHolder::terminate()` 读空指针）就会把整个宿主带走 ——
    //      用户看到的就是"关闭程序时会崩溃"；
    //   ② 整块一起析构时**不知道是哪个插件**，没法告诉用户去修谁。
    // 逐节点拆（走 `RemoveGraphNodeSafely`）既能兜住，又能报出插件名。
    //
    // 顺序：先摘参数监听器（插件析构时可能还会发参数/手势回调，留着就是悬垂指针），
    // 再逐节点拆，最后把空壳图本身在保护下销毁。
    //==========================================================================
    const juce::ScopedLock lock (_graph_lock);

    for (auto& entry : _plugin_param_listeners)
        if (auto* proc = GetNodeProcessorLocked (entry.first))
            proc->removeListener (entry.second.get());
    _plugin_param_listeners.clear();

    if (_graph != nullptr)
    {
        std::vector<MixNodeID> node_ids;
        node_ids.reserve (_engine_nodes.size());
        for (const auto& entry : _engine_nodes)
            node_ids.push_back (entry.first);

        for (const auto node_id : node_ids)
            EraseEngineNode (node_id);   // 内部：RemoveGraphNodeSafely + 崩溃上报

        GraphCrashInfo graph_crash {};
        if (! DestroyGraphSafely (_graph, &graph_crash))
        {
            // 第 65 轮：整图析构失败**不再**当成"某个插件崩溃"报给用户 ——
            // 这时根本不知道是谁（旧文案会弹出「插件「unknown (graph teardown)」崩溃了」，
            // 用户既看不懂也没法处理）。只写日志，留给开发者查。
            MixLog::Log ("GRAPH TEARDOWN FAILED: whole graph destruction threw - host survived "
                         "(memory intentionally leaked; see MixLog for the node-level reports)");
        }
    }

    _plugin_instances.clear();
    _utility_processors.clear();
}

//==============================================================================
// 第 33 轮：主输出音量（写进 MasterGainProcessor 的原子量；音频线程读）。
// 注意它作用在**限幅器之前**，因此它决定"以多大电平送进限幅器"。
//==============================================================================
void MixEngine::SetMasterGain (float gain) noexcept
{
    const juce::ScopedLock lock (_graph_lock);
    if (_graph == nullptr || _master_gain_node_id == juce::AudioProcessorGraph::NodeID())
        return;
    auto* node = _graph->getNodeForId (_master_gain_node_id);
    if (node == nullptr)
        return;
    if (auto* processor = dynamic_cast<MasterGainProcessor*> (node->getProcessor()))
        processor->SetGain (gain);
}

float MixEngine::GetMasterGain() const noexcept
{
    const juce::ScopedLock lock (_graph_lock);
    if (_graph == nullptr || _master_gain_node_id == juce::AudioProcessorGraph::NodeID())
        return 1.0f;
    auto* node = _graph->getNodeForId (_master_gain_node_id);
    if (node == nullptr)
        return 1.0f;
    if (auto* processor = dynamic_cast<MasterGainProcessor*> (node->getProcessor()))
        return processor->GetGain();
    return 1.0f;
}

//==============================================================================
//==============================================================================
// 第 94 轮（用户第 11 项）：取某轨最近输出（消息线程调用）。
// 与 GetTrackPeak 同一套"只在消息线程访问 map"的约定。
//==============================================================================
int MixEngine::GetTrackWaveform (int track_id, float* dest, int num_samples) const noexcept
{
    const auto it = _track_taps.find (track_id);
    if (it == _track_taps.end() || it->second == nullptr)
        return 0;
    return it->second->CopyLatest (dest, num_samples);
}

//==============================================================================
// 第 99 轮：该轨的输出是否最终汇入 master bus。
// BFS：从本轨全部图节点出发，沿连线正向走；命中 master gain / master limiter 即达。
// 只在消息线程调用（频谱绘制），拿 _graph_lock 安全。
//==============================================================================
bool MixEngine::IsTrackReachingMasterBus (int track_id) const
{
    const juce::ScopedLock lock (_graph_lock);
    if (_graph == nullptr)
        return false;

    std::set<juce::AudioProcessorGraph::NodeID> frontier;
    for (const auto& entry : _engine_nodes)
        if (entry.second.track_id == track_id)
            frontier.insert (entry.second.graph_node_id);
    if (frontier.empty())
        return false;

    const std::set<juce::AudioProcessorGraph::NodeID> masters
        { _master_gain_node_id, _master_limiter_id };

    std::set<juce::AudioProcessorGraph::NodeID> visited;
    const auto& connections = _graph->getConnections();

    while (! frontier.empty())
    {
        std::set<juce::AudioProcessorGraph::NodeID> next;
        for (const auto& node : frontier)
        {
            if (masters.count (node) != 0)
                return true;
            visited.insert (node);
        }
        for (const auto& conn : connections)
        {
            if (frontier.count (conn.source.nodeID) == 0
                || visited.count (conn.destination.nodeID) != 0)
                continue;
            next.insert (conn.destination.nodeID);
        }
        frontier = std::move (next);
    }
    return false;
}

float MixEngine::GetTrackPeak (int track_id) const noexcept
{
    // 只在消息线程调用：_track_peak_slots 的增删也发生在消息线程（建图/重建），
    // 所以这里不加锁也不会撞；音频线程只写 atomic，永远不碰 map。
    const auto it = _track_peak_slots.find (track_id);
    if (it == _track_peak_slots.end() || it->second == nullptr)
        return 0.0f;
    return it->second->load (std::memory_order_relaxed);
}

//==============================================================================
void MixEngine::Prepare (double sample_rate, int block_size)
{
    const juce::ScopedLock lock (_graph_lock);
    _sample_rate = sample_rate > 0.0 ? sample_rate : 44100.0;
    _block_size = juce::jmax (32, block_size);
    if (_render_buffer.getNumChannels() < 2 || _render_buffer.getNumSamples() < _block_size)
        _render_buffer.setSize (2, juce::jmax (kMaxRenderSamples, _block_size));
    // 第 12 轮：probe 监听缓冲容量。
    if (_probe_tap.buffer.getNumSamples() < _block_size)
        _probe_tap.buffer.setSize (2, _block_size);
    _graph->prepareToPlay (_sample_rate, _block_size);
    _prepared = true;
    // 第 146 轮：prepareToPlay 会清空各轨的补偿延迟线，重新算一遍把补偿量写回去
    // （采样率/块大小变了 → 缓冲上限也变了，顺带把夹住的值重新收敛）。
    RefreshLatencyCompensationLocked();
}

void MixEngine::Release()
{
    const juce::ScopedLock lock (_graph_lock);
    _graph->releaseResources();
    _prepared = false;
}

void MixEngine::ProcessBlock (const float* const* input_channel_data, int num_input_channels,
                              float* const* output_channel_data, int num_output_channels,
                              int num_samples) noexcept
{
    if (num_samples <= 0 || num_output_channels <= 0)
        return;

    const juce::ScopedLock lock (_graph_lock);

    // 广播双缓冲交换（第 4 轮）：sender 写入的上一块成为 receiver 的读取对象
    SwapBroadcastBuses();

    // 设备未启动过（从未 Prepare）时先按默认参数准备，保证图可渲染
    if (! _prepared)
    {
        _graph->prepareToPlay (_sample_rate, _block_size);
        _prepared = true;
    }
    _mixed_clip_count_this_block.store (0, std::memory_order_relaxed);

    // 渲染缓冲预置至少 2 通道（立体声图布局）；设备输出通道更多时其余通道为 0
    if (_render_buffer.getNumChannels() < 2 || _render_buffer.getNumSamples() < num_samples)
        _render_buffer.setSize (2, juce::jmax (kMaxRenderSamples, num_samples));
    _render_buffer.clear();

    // 设备输入 -> 渲染缓冲（audioInputNode 从图传入缓冲读取输入）
    const int input_channels = juce::jmin (num_input_channels, _render_buffer.getNumChannels());
    for (int channel = 0; channel < input_channels; ++channel)
    {
        if (input_channel_data[channel] != nullptr)
            _render_buffer.copyFrom (channel, 0, input_channel_data[channel], num_samples);
    }

    // 必须传入恰好 num_samples 的缓冲视图：图形缓冲（_render_buffer）按块大小预置，
    // 传整个缓冲会被图按块切片多次渲染（每块重复处理，计数/性能异常）
    juce::AudioBuffer<float> render_view (_render_buffer.getArrayOfWritePointers(),
                                          _render_buffer.getNumChannels(),
                                          0, num_samples);

    // 渲染全局图（audioOutputNode 覆盖渲染缓冲为图的输出））
    // 第 14 轮修复：插件 processBlock 用 SEH 防护（旧代码直接调用，任何插件
    // 崩溃 = 整应用崩溃；且 /EHa 保证崩溃后 callback lock 被释放不会死锁）。
    {
        juce::ScopedLock midi_lock (_midi_lock);
        // 崩溃详情不在这里使用（只关心成功/失败）；失败统计与日志见下方分支。
        const bool ok = ProcessGraphBlockSafely (_graph.get(), render_view, _render_midi,
                                                 nullptr);
        _render_midi.clear();
        // 第 25 轮诊断：记录"图输出峰值"（叠加进设备缓冲之前）。
        {
            float graph_peak = 0.0f;
            for (int ch = 0; ch < _render_buffer.getNumChannels(); ++ch)
                graph_peak = juce::jmax (graph_peak, _render_buffer.getMagnitude (ch, 0, num_samples));
            _last_graph_out_peak.store (graph_peak, std::memory_order_relaxed);
            _last_render_samples.store (_render_buffer.getNumSamples(), std::memory_order_relaxed);
        }
        if (ok)
        {
            _graph_crash_count.store (0, std::memory_order_relaxed);
        }
        else
        {
            // 第 15 轮：崩溃块必须显式清空渲染缓冲。旧实现只记日志、依赖
            // "AudioOutOp 是渲染序列最后一个 op"来保证输出为零——一旦插件在
            // 中途崩溃，缓冲里已写入的部分输出会被原样送到设备（爆音/残留声）。
            _render_buffer.clear();
            const int consecutive = _graph_crash_count.fetch_add (1, std::memory_order_relaxed) + 1;
            _graph_crash_total.fetch_add (1, std::memory_order_relaxed);
            if (consecutive == 1)
                MixLog::Log ("graph processBlock crashed (SEH) - block muted; host continues");
        }
    }

    // 叠加图输出到设备输出缓冲
    const int output_channels = juce::jmin (num_output_channels, _render_buffer.getNumChannels());

    // 第 26 轮备注（导出噪声仍未闭环）：本轮做了大量定位（图拓扑 dump、限幅器
    // 逐块 in/out/gain、graph_out 绝对峰值、block_buffer 指针与逐块 min/max），
    // 排除了接线/限幅器/图内重复渲染/缓冲混叠，逐块输出峰值实测全部 < 1.0，
    // 但写出的 WAV 却是 6 倍满幅 —— 指向"写入端"（AudioFormatWriter 与
    // block_buffer 的交互）或进程内其它线程的干扰。详见
    // docs/导出噪声-headless复现报告.md §七（未闭环的下一步）。
    if (_non_realtime_flag.load (std::memory_order_relaxed) && num_samples > 0
        && _offline_block_yield_ms.load (std::memory_order_relaxed) > 0)
        juce::Thread::sleep (_offline_block_yield_ms.load (std::memory_order_relaxed));

    for (int channel = 0; channel < output_channels; ++channel)
    {
        if (output_channel_data[channel] == nullptr)
            continue;
        juce::FloatVectorOperations::add (output_channel_data[channel],
                                          _render_buffer.getReadPointer (channel),
                                          num_samples);
    }

    // 第 12 轮：probe 监听——把探针复制的信号叠加到设备输出（不干扰主总线）。
    if (_probe_tap.listening.load (std::memory_order_relaxed))
    {
        const int tap_samples = juce::jmin (_probe_tap.samples.load (std::memory_order_relaxed),
                                            num_samples);
        const int tap_channels = _probe_tap.buffer.getNumChannels();
        for (int channel = 0; channel < output_channels; ++channel)
        {
            if (output_channel_data[channel] == nullptr)
                continue;
            juce::FloatVectorOperations::add (
                output_channel_data[channel],
                _probe_tap.buffer.getReadPointer (juce::jmin (channel, tap_channels - 1)),
                tap_samples);
        }
    }

    // 第 51 轮（监听工具）：单声道折叠 / Dim。
    // 放在**最后**（含探针之后）—— 这些都是"你耳朵听到的东西"，监听开关理应管到最后。
    // 门槛：**只在实时监听时生效**（导出/离线走 SetNonRealtime(true)，成品不受影响）；
    // 测试可用 SetMonitorToolsForTest(true) 绕过门槛，直接验证这段 DSP。
    if (_monitor_force_for_test.load (std::memory_order_relaxed)
        || ! _non_realtime_flag.load (std::memory_order_relaxed))
        ApplyMonitorTools (output_channel_data, output_channels, num_samples);
}

//------------------------------------------------------------------------------
// 第 51 轮：主输出监听处理（单声道折叠 / Dim）。见 MixEngine.h 的说明。
void MixEngine::ApplyMonitorTools (float* const* out, int num_channels,
                                   int num_samples) noexcept
{
    const bool mono = _monitor_mono.load (std::memory_order_relaxed);
    const bool dim = _monitor_dim.load (std::memory_order_relaxed);
    if ((! mono && ! dim) || num_samples <= 0)
        return;

    float* const* ptrs = const_cast<float* const*> (out);
    if (mono && num_channels >= 2 && ptrs[0] != nullptr && ptrs[1] != nullptr)
    {
        float* l = ptrs[0];
        float* r = ptrs[1];
        for (int s = 0; s < num_samples; ++s)
        {
            const float mid = 0.5f * (l[s] + r[s]);
            l[s] = mid;
            r[s] = mid;
        }
    }
    if (dim)
    {
        for (int c = 0; c < num_channels; ++c)
            if (ptrs[c] != nullptr)
                juce::FloatVectorOperations::multiply (ptrs[c], kMonitorDimGain, num_samples);
    }
}

//==============================================================================
void MixEngine::QueueMidiEvents (const juce::MidiBuffer& midi) noexcept
{
    juce::ScopedLock midi_lock (_midi_lock);
    _render_midi.addEvents (midi, 0, -1, 0);
}

void MixEngine::ClearQueuedMidi() noexcept
{
    juce::ScopedLock midi_lock (_midi_lock);
    _render_midi.clear();
}

//==============================================================================
// 第 90 轮诊断：打印某轨在引擎侧的完整状态（节点 / 图节点 id / 连线 / MIDI 状态）。
// 目的：把"从工程加载出来的轨"和"新建的轨"逐项对比，找出静音的那一处差异。
//==============================================================================
void MixEngine::DumpTrackGraphForTest (int track_id) const
{
    const juce::ScopedLock lock (_graph_lock);
    std::printf ("        [engine] track %d: engine_nodes=%d midi_state=%s\n", track_id,
                 (int) _engine_nodes.size(),
                 _midi_states.find (track_id) != _midi_states.end() ? "yes" : "NO");

    for (const auto& entry : _engine_nodes)
    {
        const auto& info = entry.second;
        if (info.track_id != track_id)
            continue;
        std::printf ("          model_id=%d type=%d graph_node=%d (uid=%d)\n",
                     entry.first, (int) info.type, (int) info.graph_node_id.uid,
                     (int) info.graph_node_id.uid);
    }

    if (_graph == nullptr)
    {
        std::printf ("          graph = null\n");
        return;
    }

    for (const auto& conn : _graph->getConnections())
    {
        const auto* src = _graph->getNodeForId (conn.source.nodeID);
        const auto* dst = _graph->getNodeForId (conn.destination.nodeID);
        if (src == nullptr || dst == nullptr)
            continue;
        // 只打与本轨节点相关的连线：源/目标的处理器地址命中本轨节点集。
        bool touches = false;
        for (const auto& entry : _engine_nodes)
            if (entry.second.track_id == track_id
                && (entry.second.graph_node_id == conn.source.nodeID
                    || entry.second.graph_node_id == conn.destination.nodeID))
            {
                touches = true;
                break;
            }
        if (touches)
            std::printf ("          conn %d:%d -> %d:%d\n",
                         (int) conn.source.nodeID.uid, conn.source.channelIndex,
                         (int) conn.destination.nodeID.uid, conn.destination.channelIndex);
    }
}

void MixEngine::QueueTrackMidi (int track_id, const juce::MidiBuffer& midi) noexcept
{
    // _midi_states 可能被 UI 线程增删（隐藏链创建/移除），需图锁保护查找
    const juce::ScopedLock lock (_graph_lock);
    const auto it = _midi_states.find (track_id);
    if (it == _midi_states.end())
        return;
    const juce::ScopedLock midi_lock (it->second->midi_lock);
    it->second->pending.addEvents (midi, 0, -1, 0);
}

//==============================================================================

void MixEngine::ApplyBlockContextToCachedProcessors (double block_start_beat,
                                                     double samples_per_beat,
                                                     const std::map<int, TrackOutProcessor*>& cache,
                                                     const std::map<int, std::pair<float, float>>* curve_mods) noexcept
{
    // 持 _graph_lock：图的增删（RemoveTrack 等）也持它，所以本循环执行期间
    // 缓存里的处理器**不可能**被销毁——这正是"往已释放对象里写"的修复点。
    // （CriticalSection 可重入；本函数不在渲染持锁路径上被调用，不会自锁。）
    const juce::ScopedLock lock (_graph_lock);
    for (const auto& entry : cache)
    {
        if (entry.second == nullptr)
            continue;
        entry.second->SetBlockContext (block_start_beat, samples_per_beat);

        // 第 126 轮：CC 曲线调制。没有曲线的轨道显式复位（1.0 / 居中），
        // 否则删掉曲线后旧值会一直挂着。
        if (curve_mods != nullptr)
        {
            const auto it = curve_mods->find (entry.first);
            if (it != curve_mods->end())
                entry.second->SetCurveModulation (it->second.first, it->second.second);
            else
                entry.second->SetCurveModulation (1.0f, 0.0f);
        }
    }
}

void MixEngine::RemoveTrack (int track_id)
{
    const juce::ScopedLock lock (_graph_lock);
    for (auto it = _engine_nodes.begin(); it != _engine_nodes.end();)
    {
        if (it->second.track_id == track_id)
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
    _midi_states.erase (track_id);
    _group_audio_in_nodes.erase (track_id);
    _env_trigger_states.erase (track_id);
    _broadcast_registry.UnregisterTrack (track_id);
    CleanupBroadcastBuses();

    // 第 146 轮：删掉一条轨可能把全局最大延迟一起带走 → 剩余轨道必须重算。
    RefreshLatencyCompensationLocked();
}

void MixEngine::ResetAll()
{
    const juce::ScopedLock lock (_graph_lock);

    // 先移除全部模型节点（会同时注销广播标签、清理源状态））
    for (auto it = _engine_nodes.begin(); it != _engine_nodes.end();)
    {
        const MixNodeID node_to_remove = it->first;
        ++it;
        EraseEngineNode (node_to_remove);
    }
    _engine_nodes.clear();
    // 第 35 轮：处理器指针缓存一并清空（EraseEngineNode 已逐条擦，这里兜底）。
    _utility_processors.clear();

    _midi_states.clear();
    _group_audio_in_nodes.clear();
    _env_trigger_states.clear();
    _broadcast_registry.Clear();
    _broadcast_buses.clear();
    _source_states.clear();
    _plugin_instances.clear();
    _plugin_param_listeners.clear();
    _render_midi.clear();
    _mixed_clip_count_this_block.store (0, std::memory_order_relaxed);

    // 第 146 轮：图清空 = 没有插件延迟了，补偿量归零（报表也归零）。
    RefreshLatencyCompensationLocked();
}

//==============================================================================
// 第 146 轮（批次 2）：插件延迟补偿（PDC）
//==============================================================================
// 为什么需要"按最长路径取 max"而不是把整轨节点延迟加起来：
//   自由路由下一条轨里可以既有并行分支（Spl 分两路、一路挂插件一路干声），
//   也有串行链。只有**串行**的延迟会累积；并行分支上的最后一个样本到达输出端
//   的时间才是这一路的总延迟，而多路之间取**最大值**才是"这条轨最晚的样本"。
//   把并行分支加起来会得到一个根本不存在的延迟量（补少了没用，补多了所有轨一起晚）。
//
// 组链：组里的插件只处理一次，但它的输出对所有子轨同时生效 —— 对每条子轨来说
//   组链延迟都要算进自己的总延迟（子轨之间因此是**同样多**的组延迟，互相抵消）。
int MixEngine::GetNodeLatencyLocked (MixNodeID node_id) const noexcept
{
    const auto* info = GetEngineNode (node_id);
    if (info == nullptr || _graph == nullptr)
        return 0;

    // 内置节点（EQ/压缩/混响/延迟/变调…）一律按 0 上报：
    //   · EQ / 压缩是零延迟算法；
    //   · 混响/延迟是**效果**，它们的"尾巴"不是对齐意义上的延迟，
    //     给它们报延迟会让整条轨凭空后移（用户会觉得"加了混响就脱拍了"）。
    if (info->type != MixNodeType::kPluginFX && info->type != MixNodeType::kPluginInstrument)
        return 0;

    auto* graph_node = _graph->getNodeForId (info->graph_node_id);
    if (graph_node == nullptr)
        return 0;
    auto* processor = graph_node->getProcessor();
    return processor != nullptr ? juce::jmax (0, processor->getLatencySamples()) : 0;
}

MixEngine::LatencyGraphView MixEngine::BuildLatencyGraphViewLocked() const
{
    LatencyGraphView view;
    if (_graph == nullptr)
        return view;

    for (const auto& entry : _engine_nodes)
        view.uid_to_model[entry.second.graph_node_id.uid] = entry.first;

    for (const auto& connection : _graph->getConnections())
        view.downstream[connection.source.nodeID.uid].push_back (connection.destination.nodeID.uid);

    return view;
}

int MixEngine::LongestLatencyFromLocked (const LatencyGraphView& view, juce::uint32 graph_node_uid,
                                         int origin_track, bool follow_groups,
                                         std::map<juce::uint32, int>& memo,
                                         std::set<juce::uint32>& visiting) const
{
    const auto memo_it = memo.find (graph_node_uid);
    if (memo_it != memo.end())
        return memo_it->second;

    // 环（异常拓扑）：直接截断，绝不递归到爆栈。
    if (! visiting.insert (graph_node_uid).second)
        return 0;

    const auto model_it = view.uid_to_model.find (graph_node_uid);
    if (model_it == view.uid_to_model.end())
    {
        // 主总线 / 设备输出 / IO 节点：所有轨一视同仁，不参与轨道对齐。
        visiting.erase (graph_node_uid);
        return 0;
    }

    const MixNodeID model_id = model_it->second;
    const int own = GetNodeLatencyLocked (model_id);

    int best_child = 0;
    const auto down_it = view.downstream.find (graph_node_uid);
    if (down_it != view.downstream.end())
    {
        for (const auto child_uid : down_it->second)
        {
            const auto child_model_it = view.uid_to_model.find (child_uid);
            if (child_model_it == view.uid_to_model.end())
                continue;   // 进主总线/设备输出：到此为止

            const auto* child_info = GetEngineNode (child_model_it->second);
            if (child_info == nullptr)
                continue;

            const bool same_track = child_info->track_id == origin_track;
            const bool is_group = follow_groups
                                  && _group_audio_in_nodes.find (child_info->track_id)
                                         != _group_audio_in_nodes.end();
            if (! same_track && ! is_group)
                continue;   // 其它轨的节点（非组）：不属于本轨的链路

            best_child = juce::jmax (best_child,
                                     LongestLatencyFromLocked (view, child_uid, origin_track,
                                                               follow_groups, memo, visiting));
        }
    }

    visiting.erase (graph_node_uid);
    const int total = own + best_child;
    memo[graph_node_uid] = total;
    return total;
}

int MixEngine::GetNodeLatency (MixNodeID node_id) const
{
    const juce::ScopedLock lock (_graph_lock);
    return GetNodeLatencyLocked (node_id);
}

int MixEngine::GetTrackChainLatency (int track_id) const
{
    const juce::ScopedLock lock (_graph_lock);
    if (_graph == nullptr || track_id <= 0)
        return 0;

    const auto view = BuildLatencyGraphViewLocked();
    std::map<juce::uint32, int> memo;
    std::set<juce::uint32> visiting;
    int best = 0;
    for (const auto& entry : _engine_nodes)
        if (entry.second.track_id == track_id)
            best = juce::jmax (best, LongestLatencyFromLocked (view, entry.second.graph_node_id.uid,
                                                              track_id, true, memo, visiting));
    return best;
}

MixEngine::LatencyReport MixEngine::RefreshLatencyCompensationLocked()
{
    LatencyReport report;
    if (_graph == nullptr)
    {
        _pdc_project_max.store (0, std::memory_order_relaxed);
        _pdc_track_count.store (0, std::memory_order_relaxed);
        _pdc_compensated_tracks.store (0, std::memory_order_relaxed);
        _pdc_max_track_latency.store (0, std::memory_order_relaxed);
        return report;
    }

    // 1) 按轨收集图节点（track_id <= 0 = 共享 IO，不参与）。
    const auto view = BuildLatencyGraphViewLocked();
    std::map<int, std::vector<juce::uint32>> nodes_by_track;
    for (const auto& entry : _engine_nodes)
        if (entry.second.track_id > 0)
            nodes_by_track[entry.second.track_id].push_back (entry.second.graph_node_id.uid);

    // 2) 每轨两条口径：
    //    own_total  —— 只看本轨节点（报表里的"单轨最大延迟"）；
    //    full_total —— 再往下穿组链（真正决定补偿量）。
    std::map<int, int> own_total, full_total;
    for (const auto& entry : nodes_by_track)
    {
        int own = 0, full = 0;
        {
            std::map<juce::uint32, int> memo;
            std::set<juce::uint32> visiting;
            for (const auto uid : entry.second)
                own = juce::jmax (own, LongestLatencyFromLocked (view, uid, entry.first, false,
                                                                memo, visiting));
        }
        {
            std::map<juce::uint32, int> memo;
            std::set<juce::uint32> visiting;
            for (const auto uid : entry.second)
                full = juce::jmax (full, LongestLatencyFromLocked (view, uid, entry.first, true,
                                                                   memo, visiting));
        }
        own_total[entry.first] = own;
        full_total[entry.first] = juce::jmax (own, full);
    }

    int project_max = 0;
    for (const auto& entry : full_total)
        project_max = juce::jmax (project_max, entry.second);
    for (const auto& entry : own_total)
        report.max_track_latency = juce::jmax (report.max_track_latency, entry.second);

    // 3) 组 id：组输出节点**不补**。
    //    组是总线：它的链路延迟已经算进了每条子轨的 full_total，子轨在进组之前
    //    就补平了；再给组输出补一次等于全场整齐地又晚一截（而且子轨之间的相对
    //    关系已经对了，补了纯属多余）。
    std::set<int> group_ids;
    for (const auto& entry : _group_audio_in_nodes)
        group_ids.insert (entry.first);

    // 4) 逐轨设置补偿延迟（同一轨的多个 TrackAudioOut 一律同值）。
    int clamped_nodes = 0;
    std::set<int> compensated_tracks;
    for (auto& entry : _engine_nodes)
    {
        auto& info = entry.second;
        if (info.type != MixNodeType::kTrackAudioOut && info.type != MixNodeType::kGroupAudioOut)
            continue;
        if (info.track_id <= 0 || group_ids.count (info.track_id) != 0)
            continue;

        auto* graph_node = _graph->getNodeForId (info.graph_node_id);
        if (graph_node == nullptr)
            continue;
        auto* processor = dynamic_cast<TrackOutProcessor*> (graph_node->getProcessor());
        if (processor == nullptr)
            continue;

        const auto total_it = full_total.find (info.track_id);
        const int total = total_it != full_total.end() ? total_it->second : 0;
        const int wanted = juce::jmax (0, project_max - total);

        processor->SetCompensationDelay (wanted);

        // 缓冲上限夹住了？（只在准备过之后判断：未 prepare 时上限还是 0）
        if (processor->GetCompensationLimit() > 0
            && wanted > processor->GetCompensationLimit())
            ++clamped_nodes;

        if (wanted > 0)
            compensated_tracks.insert (info.track_id);
    }

    report.project_max = project_max;
    report.tracks = (int) nodes_by_track.size();
    report.compensated_tracks = (int) compensated_tracks.size();

    _pdc_project_max.store (report.project_max, std::memory_order_relaxed);
    _pdc_track_count.store (report.tracks, std::memory_order_relaxed);
    _pdc_compensated_tracks.store (report.compensated_tracks, std::memory_order_relaxed);
    _pdc_max_track_latency.store (report.max_track_latency, std::memory_order_relaxed);

    // 5) 可观测性：状态变化才打一行（重同步很频繁，不能每次都刷）。
    const int prev_max = _pdc_logged_max.load (std::memory_order_relaxed);
    const int prev_comp = _pdc_logged_compensated.load (std::memory_order_relaxed);
    if ((report.project_max != prev_max || report.compensated_tracks != prev_comp)
        && (report.project_max > 0 || prev_max > 0))
    {
        _pdc_logged_max.store (report.project_max, std::memory_order_relaxed);
        _pdc_logged_compensated.store (report.compensated_tracks, std::memory_order_relaxed);
        MixLog::Log ("pdc: max=" + juce::String (report.project_max)
                     + " tracks=" + juce::String (report.tracks)
                     + " compensated=" + juce::String (report.compensated_tracks));
    }

    const int prev_clamped = _pdc_logged_clamped.load (std::memory_order_relaxed);
    if (clamped_nodes > 0 && clamped_nodes != prev_clamped)
    {
        _pdc_logged_clamped.store (clamped_nodes, std::memory_order_relaxed);
        MixLog::Log ("pdc: required compensation exceeds delay line capacity on "
                     + juce::String (clamped_nodes)
                     + " node(s) - clamped (raise block size or reduce plugin latency)");
    }
    else if (clamped_nodes == 0)
    {
        _pdc_logged_clamped.store (0, std::memory_order_relaxed);
    }

    return report;
}

void MixEngine::RefreshLatencyCompensation()
{
    const juce::ScopedLock lock (_graph_lock);
    RefreshLatencyCompensationLocked();
}

MixEngine::LatencyReport MixEngine::GetLatencyReport() const noexcept
{
    LatencyReport report;
    report.project_max = _pdc_project_max.load (std::memory_order_relaxed);
    report.tracks = _pdc_track_count.load (std::memory_order_relaxed);
    report.compensated_tracks = _pdc_compensated_tracks.load (std::memory_order_relaxed);
    report.max_track_latency = _pdc_max_track_latency.load (std::memory_order_relaxed);
    return report;
}

juce::String MixEngine::GetLatencySummary() const
{
    const auto report = GetLatencyReport();
    if (report.project_max <= 0)
        return juce::String (u8"PDC 未启用（无插件延迟）");

    const double sample_rate = _sample_rate > 0.0 ? _sample_rate : 44100.0;
    const double milliseconds = (double) report.project_max / sample_rate * 1000.0;

    return juce::String (u8"PDC ") + juce::String (milliseconds, 1) + juce::String (u8" ms（")
           + juce::String (report.tracks) + juce::String (u8" 轨，")
           + juce::String (report.compensated_tracks) + juce::String (u8" 轨已补偿）");
}

} // namespace august
