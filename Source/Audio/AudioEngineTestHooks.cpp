//==============================================================================
// AudioEngine · 离线确定性渲染测试钩子（第 23 轮从 AudioEngine.cpp 拆出）
//
// 职责：TestPrepareOffline / TestResetMixState / TestRenderBlockOffline[Stereo] /
//       TestGet* 系列。这些入口让单元测试能在没有音频设备的环境里逐块断言
//       真实渲染结果（力度/声像/静音/图静音等无法靠检查 MIDI 发现的问题）。
//==============================================================================

#include "AudioEngineInternal.h"

namespace august {

namespace
{
    // 第 150 轮诊断：为什么"同一个渲染函数"在两条探针路径下给出不同结果。
    // 用环境变量 AUGUST_RENDER_DIAG=1 打开，逐块打印"图输出峰值 / 播放头 / 输出缓冲峰值"，
    // 这样能一眼区分两种可能：图本身没出声（状态问题）还是叠加进缓冲失败（指针问题）。
    bool RenderDiagEnabled()
    {
        static const bool enabled =
            juce::SystemStats::getEnvironmentVariable ("AUGUST_RENDER_DIAG", "0") == "1";
        return enabled;
    }
}

//==============================================================================
// 离线确定性渲染（第 16 轮）。
// 用户问题"力度/声像可调但播放没效果"无法靠检查 MIDI 事件发现——MIDI 里力度
// 一直是对的，问题在渲染结果，所以必须能测真实输出幅度。这里把实时回调的完整
// 阶段顺序原样跑一遍（自动化 -> 推进 -> 宿主播放头 -> 调度 -> 图渲染），
// 只是不经过音频设备，因而完全确定、可逐块断言。
void AudioEngine::TestPrepareOffline (double sample_rate, int block_size)
{
    _sample_rate.store (sample_rate > 0.0 ? sample_rate : 44100.0, std::memory_order_relaxed);
    _render_bpm.store (juce::jmax (1.0, _model.GetBpm()), std::memory_order_relaxed);
    _mix_engine.Prepare (_sample_rate.load (std::memory_order_relaxed),
                         juce::jmax (1, block_size));
    _mix_engine.SetNonRealtime (true);
    // 第 141 轮：离线探针也要拿到速度地图，否则"跨标记推进"永远测的是旧路径。
    PublishTempoMap();
    TestForceLayoutReset();
}

void AudioEngine::TestRebuildSnapshotNow()
{
    RebuildPlaybackSnapshot();
}

void AudioEngine::TestResetMixState()
{
    // 1. 图中残留的在响音符（TrackMidiSourceProcessor 里的 active note 表）
    //    必须先全部关掉，否则上一段测试的长音符会漏进下一段。
    std::vector<int> track_ids;
    {
        const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
        for (const auto& entry : _note_snapshots)
            track_ids.push_back (entry.first);
    }
    for (const int track_id : track_ids)
    {
        juce::MidiBuffer off;
        for (int pitch = 0; pitch < 128; ++pitch)
            off.addEvent (juce::MidiMessage::allNotesOff (1), 0);
        _mix_engine.QueueTrackMidi (track_id, off);
    }

    // 2. 空跑两块把 allNotesOff 与残留尾音排空（图内的合成器包络/延迟线）。
    juce::AudioBuffer<float> flush (2, juce::jmax (1, _mix_engine.GetBlockSize()));
    float* channels[2] = { flush.getWritePointer (0), flush.getWritePointer (1) };
    for (int i = 0; i < 2; ++i)
    {
        flush.clear();
        _mix_engine.ProcessBlock (nullptr, 0, channels, 2, flush.getNumSamples());
    }

    TestForceLayoutReset();
}

float AudioEngine::TestRenderBlockOffline (int num_samples)
{
    float left = 0.0f;
    float right = 0.0f;
    TestRenderBlockOfflineStereo (num_samples, left, right);
    return juce::jmax (left, right);
}

void AudioEngine::RenderBlockInto (juce::AudioBuffer<float>& block, int num_samples)
{
    const int n = juce::jmax (1, num_samples);
    if (block.getNumChannels() < 2 || block.getNumSamples() < n)
        block.setSize (2, n, false, false, true);

    // ★ 第 150 轮踩到的坑（顺序陷阱）：
    //   AudioBuffer 内部有个 isClear 标志，`clear()` 把它置 true，而 getWritePointer /
    //   getArrayOfWritePointers **会把它清掉**。getMagnitude / getRMSLevel 遇到
    //   isClear 直接返回 0（juce_AudioSampleBuffer.h:1097 / 1124），只有 getSample 和
    //   读指针例外。原代码"先取指针、再 clear()、再交给 ProcessBlock 用裸指针写"
    //   —— 标志停在 true，于是同一块缓冲：getSample 读到 0.5，getMagnitude 读到 0。
    //   第 98 轮的 TestRenderBlockToBuffer 恒 0、探针整段静音、"中段静音"判据假绿，
    //   全是这个标志造成的，渲染链路本身一直是好的。
    //   正确顺序：先清零，再取写指针（取指针会顺手把标志复位）。
    block.clear();

    float* channels[2] = { block.getWritePointer (0), block.getWritePointer (1) };

    // 与实时回调同序（第 16 轮保持一致，避免"测试通过的路径"和"用户听到的路径"分叉）。
    const double block_start_beat = _playhead_beats.load (std::memory_order_relaxed);
    ApplyAutomationForBlock (block_start_beat);
    if (_render_playing.load (std::memory_order_relaxed))
        AdvancePlayhead (n);
    const double block_end_beat = _playhead_beats.load (std::memory_order_relaxed);
    // 第 34 轮：与实时回调同序 —— MIDI 输入排空（含录制采集）也在离线路径里跑，
    // 否则"录制"这条链路在测试里永远走不到，离线断言就成了假绿。
    DrainMidiInputToTrack (n, block_start_beat);
    UpdateHostPlayHead (block_start_beat);
    ScheduleMidiForBlock (block_start_beat, block_end_beat, n);
    UpdateTrackBlockContext (block_start_beat, block_end_beat, n);

    // ProcessBlock 是"叠加进输出"，所以输出缓冲必须先清零（否则探针会拿到上一块残值）。
    _mix_engine.ProcessBlock (nullptr, 0, channels, 2, n);
    // 兜底：万一将来有人在上面的阶段里再 clear 一次，这里把标志复位，
    // 保证 getMagnitude/getRMSLevel 读到的是真实样本而不是"这是个空缓冲"。
    block.setNotClear();

    if (RenderDiagEnabled())
    {
        std::printf ("        [rbi] n=%d ch=%d playing=%d beat0=%.4f beat1=%.4f "
                     "graphPeak=%.5f outPeak=%.5f ptrL=%p\n",
                     n, block.getNumChannels(),
                     _render_playing.load (std::memory_order_relaxed) ? 1 : 0,
                     block_start_beat, block_end_beat,
                     (double) _mix_engine.GetLastGraphOutPeak(),
                     (double) block.getMagnitude (0, 0, juce::jmin (n, block.getNumSamples())),
                     (void*) channels[0]);
    }
}

void AudioEngine::TestRenderBlockOfflineStereo (int num_samples, float& left_peak, float& right_peak)
{
    left_peak = 0.0f;
    right_peak = 0.0f;
    if (num_samples <= 0)
        return;

    juce::AudioBuffer<float> block (2, num_samples);
    RenderBlockInto (block, num_samples);

    for (int s = 0; s < num_samples; ++s)
    {
        left_peak = juce::jmax (left_peak, std::fabs (block.getSample (0, s)));
        right_peak = juce::jmax (right_peak, std::fabs (block.getSample (1, s)));
    }
}

// 第 98 轮探针用：与 TestRenderBlockOfflineStereo 同序，但把样本交给调用方
// （测零交叉率 = 基频，用来证明"变速不变调"而不是磁带式变调）。
// 第 150 轮：不再单独抄一遍流程，直接复用 RenderBlockInto。
void AudioEngine::TestRenderBlockToBuffer (juce::AudioBuffer<float>& out, int num_samples)
{
    if (num_samples <= 0)
    {
        out.setSize (2, 0);
        return;
    }

    out.setSize (2, num_samples, false, false, true);
    RenderBlockInto (out, num_samples);
}

void AudioEngine::TestDumpRenderState (int track_id)
{
    const auto track = _model.GetTrackAnywhere (track_id);
    if (! track.isValid())
    {
        std::printf ("        [render] track %d: NO TRACK\n", track_id);
        return;
    }

    const bool muted = (bool) track.getProperty (juce::Identifier ("muted"));
    const bool soloed = (bool) track.getProperty (juce::Identifier ("soloed"));
    const double volume = (double) track.getProperty (juce::Identifier ("volume"), 1.0);
    const int type = (int) track.getProperty (juce::Identifier ("type"));

    float gain = -1.0f, pan = 0.0f;
    const bool got_params = TestGetTrackOutParams (track_id, gain, pan);

    int note_count = -1;
    bool expected = false;
    {
        const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
        const auto it = _note_snapshots.find (track_id);
        note_count = it != _note_snapshots.end() ? (int) it->second.size() : -1;
        const auto exp_it = _track_expected_sound_snapshot.find (track_id);
        expected = exp_it != _track_expected_sound_snapshot.end() ? exp_it->second : false;
    }

    std::printf ("        [render] track %d: type=%d muted=%d soloed=%d volume=%.3f "
                 "gain=%.4f(ok=%d) notes=%d expected_sound=%d midi_events_total=%llu\n",
                 track_id, type, muted ? 1 : 0, soloed ? 1 : 0, volume,
                 (double) gain, got_params ? 1 : 0, note_count, expected ? 1 : 0,
                 (unsigned long long) _diag_midi_events_total.load());
}

// 第 136 轮：按节点 id 取输出处理器的静音门增益（多输出轨要逐个断言）。
bool AudioEngine::TestGetOutGainForNode (MixNodeID node_id, float& gain_out) const
{
    auto* processor = dynamic_cast<TrackOutProcessor*> (
        const_cast<MixEngine&> (_mix_engine).GetTrackOutProcessor (node_id));
    if (processor == nullptr)
        return false;
    gain_out = processor->GetGain();
    return true;
}

bool AudioEngine::TestGetTrackOutParams (int track_id, float& gain_out, float& pan_out) const
{
    const auto* graph = _model.GetTrackGraph (track_id);
    if (graph == nullptr)
        return false;

    auto* processor = _mix_engine.GetTrackOutProcessor (graph->GetOutputNode());
    auto* out_processor = dynamic_cast<TrackOutProcessor*> (processor);
    if (out_processor == nullptr)
        return false;

    gain_out = out_processor->GetGain();
    pan_out = out_processor->GetPan();
    return true;
}

void AudioEngine::TestDumpClipSnapshot (int track_id)
{
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _source_snapshots.find (track_id);
    if (it == _source_snapshots.end() || it->second == nullptr)
    {
        std::printf ("        [clips] track %d: NO SNAPSHOT\n", track_id);
        return;
    }
    std::printf ("        [clips] track %d: %d clip(s)\n", track_id, (int) it->second->size());
    for (const auto& c : *it->second)
    {
        std::printf ("          clip %d start=%.2f len=%.2f pattern_len=%.2f "
                     "buffer=%s nested=%d\n",
                     c.clip_id, c.start_beat, c.length_beats, c.pattern_length,
                     c.buffer != nullptr ? "yes" : "NO", (int) c.pattern_clips.size());
        for (const auto& n : c.pattern_clips)
            std::printf ("            nested %d start=%.2f len=%.2f buffer=%s\n",
                         n.clip_id, n.start_beat, n.length_beats,
                         n.buffer != nullptr ? "yes" : "NO");
    }
}

void AudioEngine::TestDumpTrackGraph (int track_id)
{
    const auto* graph = _model.GetTrackGraph (track_id);
    if (graph == nullptr)
    {
        std::printf ("        [model] track %d: NO GRAPH\n", track_id);
        return;
    }

    std::printf ("        [model] track %d graph: nodes=%d connections=%d\n", track_id,
                 (int) graph->GetNodes().size(),
                 (int) graph->GetConnections().size());
    for (const auto& entry : graph->GetNodes())
    {
        std::printf ("          node %d type=%d\n", entry.first, (int) entry.second.type);
        if (const auto* info = graph->GetNodePlugin (entry.first))
        {
            auto* proc = _mix_engine.GetPluginProcessor (entry.first);
            std::printf ("            plugin name=\"%s\" format=\"%s\" valid=%d state=%d inst=%s\n",
                         info->name.toRawUTF8(), info->format.toRawUTF8(),
                         info->valid ? 1 : 0, (int) info->state.length(),
                         proc != nullptr ? proc->getName().toRawUTF8() : "(none)");
        }
        else
        {
            std::printf ("            plugin info = NULL\n");
        }
    }
    for (const auto& conn : graph->GetConnections())
        std::printf ("          link %d:%d -> %d:%d  type=%d\n",
                     conn.source.node_id, conn.source.pin_index,
                     conn.dest.node_id, conn.dest.pin_index, (int) conn.data_type);

    _mix_engine.DumpTrackGraphForTest (track_id);
}

bool AudioEngine::TestHasTrackOutProcessor (int track_id)
{
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _track_out_processors.find (track_id);
    return it != _track_out_processors.end() && it->second != nullptr;
}

std::vector<int> AudioEngine::TestGetInstrumentTrackIds()
{
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    return _instrument_track_ids;
}

int AudioEngine::TestGetNoteSnapshotCount (int track_id)
{
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _note_snapshots.find (track_id);
    return it != _note_snapshots.end() ? (int) it->second.size() : 0;
}

void AudioEngine::TestGetClipSnapshotStats (int track_id, int& total_clips, int& clips_with_buffer,
                                            float& first_clip_gain)
{
    total_clips = 0;
    clips_with_buffer = 0;
    first_clip_gain = 0.0f;
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _source_snapshots.find (track_id);
    if (it == _source_snapshots.end() || it->second == nullptr)
        return;
    total_clips = (int) it->second->size();
    for (const auto& clip : *it->second)
        if (clip.buffer != nullptr)
            ++clips_with_buffer;
    if (! it->second->empty())
        first_clip_gain = it->second->front().gain;
}

void AudioEngine::TestGetNoteSnapshotList (int track_id,
                                           std::vector<std::pair<int, float>>& out_pitch_velocity)
{
    out_pitch_velocity.clear();
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _note_snapshots.find (track_id);
    if (it == _note_snapshots.end())
        return;
    out_pitch_velocity.reserve (it->second.size());
    for (const auto& note : it->second)
        out_pitch_velocity.emplace_back (note.pitch, note.velocity);
}

void AudioEngine::TestUpdateBlockContextAt (double beat, int num_samples)
{
    const double span = (double) num_samples / (juce::jmax (1.0, _render_bpm.load()) / 60.0);
    UpdateTrackBlockContext (beat, beat + span, num_samples);
}

bool AudioEngine::TestGetTrackCurveModulation (int track_id, float& gain, float& pan) const
{
    return GetTrackCurveModulation (track_id, gain, pan);
}

int AudioEngine::TestGetDrumVoiceCount (int track_id) const
{
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _source_snapshots.find (track_id);
    if (it == _source_snapshots.end() || it->second == nullptr)
        return 0;
    int count = 0;
    for (const auto& clip : *it->second)
        if (clip.is_drum_clip)
            count += (int) clip.drum_voices.size();
    return count;
}

int AudioEngine::TestGetPatternNestedClipCount (int track_id) const
{
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _source_snapshots.find (track_id);
    if (it == _source_snapshots.end() || it->second == nullptr)
        return 0;
    int count = 0;
    for (const auto& clip : *it->second)
        count += (int) clip.pattern_clips.size();
    return count;
}

std::vector<double> AudioEngine::TestGetPatternNestedStarts (int track_id) const
{
    std::vector<double> starts;
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _source_snapshots.find (track_id);
    if (it == _source_snapshots.end() || it->second == nullptr)
        return starts;
    for (const auto& clip : *it->second)
        for (const auto& nested : clip.pattern_clips)
            starts.push_back (nested.start_beat);
    std::sort (starts.begin(), starts.end());
    return starts;
}

int AudioEngine::TestGetCcCurveCount (int track_id, int cc) const
{
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _cc_curve_snapshots.find (track_id);
    if (it == _cc_curve_snapshots.end())
        return 0;
    int count = 0;
    for (const auto& curve : it->second)
        if (curve.cc == cc)
            ++count;
    return count;
}

void AudioEngine::TestGetNoteSnapshotChannels (int track_id,
                                               std::vector<std::pair<int, int>>& out_pitch_channel)
{
    out_pitch_channel.clear();
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _note_snapshots.find (track_id);
    if (it == _note_snapshots.end())
        return;
    out_pitch_channel.reserve (it->second.size());
    for (const auto& note : it->second)
        out_pitch_channel.emplace_back (note.pitch, note.channel);
}

bool AudioEngine::TestGetFirstNoteSnapshot (int track_id, float& velocity_out, float& pan_out){
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _note_snapshots.find (track_id);
    if (it == _note_snapshots.end() || it->second.empty())
        return false;

    velocity_out = it->second.front().velocity;
    pan_out = it->second.front().pan;
    return true;
}

// 第 80 轮：试听回绕长度 / 音符数（验证"到最后一音符所在小节末尾再循环"）。
double AudioEngine::TestGetAuditionLoopBeats()
{
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    return _audition_clip_data != nullptr ? _audition_clip_data->loop_beats : 0.0;
}

int AudioEngine::TestGetAuditionNoteCount()
{
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    return _audition_clip_data != nullptr ? (int) _audition_clip_data->notes.size() : 0;
}

bool AudioEngine::TestSetExpressionEnabled (int track_id, bool enabled)
{
    const auto* graph_ptr = _model.GetTrackGraph (track_id);
    if (graph_ptr == nullptr)
        return false;

    auto* processor = dynamic_cast<TrackOutProcessor*> (
        _mix_engine.GetTrackOutProcessor (graph_ptr->GetOutputNode()));
    if (processor == nullptr)
        return false;

    processor->SetExpressionEnabled (enabled);
    return true;
}

int AudioEngine::TestCopyLastRender (float* out_left, float* out_right, int max_samples) const
{
    if (max_samples <= 0)
        return 0;
    _mix_engine.DebugCopyLastRender (out_left, out_right, max_samples);
    return max_samples;
}

MasterLimiterProcessor::LimiterDiag AudioEngine::TestGetLimiterDiag() const
{
    auto* limiter = _mix_engine.GetMasterLimiterProcessor();
    return limiter != nullptr ? limiter->GetLimiterDiag() : MasterLimiterProcessor::LimiterDiag{};
}

void AudioEngine::TestSetLimiterBypass (bool bypass)
{
    if (auto* limiter = _mix_engine.GetMasterLimiterProcessor())
    {
        limiter->SetBypassForTest (bypass);
        // 第 40 轮：总门限**产品默认关闭**了。这个钩子的语义是"测限幅器本身"，
        // 所以不旁路时必须显式把它打开，否则探针量到的会是"没有限幅器"的空白对照。
        if (! bypass)
            limiter->SetLimiterEnabled (true);
    }
}

void AudioEngine::TestInjectSyntheticClip (int clip_id, double frequency, float amplitude,
                                           double sample_rate)
{
    const int num_samples = (int) (sample_rate * 4.0);   // 4 秒足够
    auto buffer = std::make_shared<juce::AudioBuffer<float>> (1, num_samples);
    for (int i = 0; i < num_samples; ++i)
        buffer->setSample (0, i,
                           (float) (std::sin (juce::MathConstants<double>::twoPi * frequency
                                              * (double) i / sample_rate)
                                    * (double) amplitude));
    _decoded_clips[clip_id] = buffer;
    _clip_sample_rates[clip_id] = sample_rate;
}

void AudioEngine::ClearOutput(float* const* output_channel_data,
                              int num_output_channels,
                              int num_samples) noexcept
{
    for (int i = 0; i < num_output_channels; ++i)
    {
        if (output_channel_data[i] != nullptr)
            juce::FloatVectorOperations::clear (output_channel_data[i], num_samples);
    }
}

} // namespace august
