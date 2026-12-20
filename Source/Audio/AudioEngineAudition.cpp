//==============================================================================
// AudioEngine · 试听（第 23 轮从 AudioEngine.cpp 拆出）
//
// 职责：只播放当前打开的片段（钢琴窗空格 / pattern 预览）：
//       StartAudition / StopAudition / ToggleAudition / ScheduleAuditionMidi /
//       RenderAuditionAudio。
//==============================================================================

#include "AudioEngineInternal.h"

namespace august {

//==============================================================================
// 试听（第 4 轮）：只播放当前打开的片段（pattern / 钢琴窗空格触发）。
//==============================================================================
void AudioEngine::StartAudition (int track_id, int clip_id)
{
    // 试听期间主传输暂停（"只播放目前打开的那个试听"）。
    _model.SetPlaying (false);

    StopAudition();

    const auto clip = _model.GetClip (clip_id);
    if (! clip.isValid())
        return;

    auto data = std::make_unique<AuditionClipData>();
    data->loop_beats = juce::jmax (0.25, (double) clip.getProperty (juce::Identifier ("lengthBeats")));
    data->clip_start_beat = (double) clip.getProperty (juce::Identifier ("startBeat"), 0.0);

    const bool is_pattern = _model.IsPatternClip (clip_id);
    const auto notes = clip.getChildWithName (kNodeNotes);

    // 第 79/80 轮（用户："让试听听完最后那个音符所在的小节"）：
    // 试听是按 `loop_beats` 回绕的，而这个长度原本 = 片段的 `lengthBeats`。
    // 只要最后一个音符"跨过"这个长度（音符被拖到片段尾之后、或长度被取整），
    // 回绕时就会把它掐断 —— 听起来像少了一个音。
    // 这里把回绕点扩到"最后一个音符所在小节的末尾"（按当前拍号），
    // 于是每次循环都落在小节线上，音符不会被打断。
    const int sig_num = juce::jmax (1, _model.GetTimeSigNum());
    const int sig_den = juce::jmax (1, _model.GetTimeSigDen());
    const double beats_per_bar = juce::jmax (0.25, (double) sig_num * 4.0 / (double) sig_den);
    // -1e-9：音符正好落在小节线上时不要再往后推一整小节。
    auto bar_end_of = [beats_per_bar] (double last_end)
    {
        return std::ceil (last_end / beats_per_bar - 1e-9) * beats_per_bar;
    };

    if (is_pattern)
    {
        // Pattern 片段（第 10 轮）：音频内容直接混合预览；
        // 音符按嵌套乐器轨分组投递（经各自轨道图链播放，与播放路径一致）。
        data->is_pattern = true;
        data->pattern_length = _model.GetPatternLoopLength (clip_id);

        // 第 80 轮：**先**算出覆盖范围，再展平音符。
        // 展平函数用 `clip_span` 当"片段覆盖范围"，超出范围的重复会被丢弃、
        // 尾巴会被截断 —— 所以如果还拿原来的 `loop_beats` 去展平，
        // 越过片段长度的那个音在展平阶段就没了，后面的"扩到小节末"根本看不到它。
        //（第 79 轮只修了 MIDI 片段那条路，Pattern/钢琴窗里听起来还是被掐断。）
        double last_note_end = 0.0;
        const auto p_tracks_for_span = _model.GetPatternTracks (clip_id);
        if (p_tracks_for_span.isValid())
        {
            for (const auto& p_track : p_tracks_for_span)
            {
                if ((TrackType) (int) p_track.getProperty (kPropTrackType)
                    != TrackType::kInstrument)
                    continue;
                for (const auto& pattern_clip : p_track.getChildWithName (kNodeClips))
                {
                    const double pattern_clip_start
                        = (double) pattern_clip.getProperty (kPropClipStartBeat);
                    for (const auto& note : pattern_clip.getChildWithName (kNodeNotes))
                        last_note_end = juce::jmax (
                            last_note_end,
                            pattern_clip_start
                                + (double) note.getProperty (kPropNoteStartBeat)
                                + juce::jmax (0.0, (double) note.getProperty (kPropNoteLengthBeats)));
                }
            }
        }
        if (last_note_end > 0.0)
        {
            const double bar_end = bar_end_of (last_note_end);
            if (bar_end > data->loop_beats)
                data->loop_beats = bar_end;
        }

        {
            const juce::ScopedLock lock (_snapshot_lock);
            FlattenPatternClips (clip_id, 0.0, data->pattern_clips, 0);
        }
        {
            const juce::ScopedLock lock (_snapshot_lock);
            const auto p_tracks = _model.GetPatternTracks (clip_id);
            if (p_tracks.isValid())
            {
                for (const auto& p_track : p_tracks)
                {
                    const int p_track_id = (int) p_track.getProperty (kPropTrackId);
                    if ((TrackType) (int) p_track.getProperty (kPropTrackType)
                        != TrackType::kInstrument)
                        continue;
                    FlattenPatternTrackNotes (clip_id, p_track_id, 0.0, data->loop_beats,
                                              data->pattern_length, data->notes, 0);
                }
            }
        }
    }
    else if (notes.isValid())
    {
        // MIDI 片段：音符经轨道乐器链播放。
        data->is_midi = true;
        for (const auto& note : notes)
        {
            NoteSnapshot ns;
            ns.note_id = (int) note.getProperty (juce::Identifier ("id"));
            ns.pitch = (int) note.getProperty (juce::Identifier ("pitch"));
            ns.start_beat = (double) note.getProperty (juce::Identifier ("startBeat"));
            ns.length_beats = (double) note.getProperty (juce::Identifier ("lengthBeats"));
            ns.velocity = (float) (double) note.getProperty (juce::Identifier ("velocity"));
            ns.pan = (float) (double) note.getProperty (juce::Identifier ("pan"), 0.0);   // 第 14 轮
            ns.track_id = track_id;
            data->notes.push_back (ns);
        }
    }
    else
    {
        // 音频片段：直接混合缓冲。
        const juce::ScopedLock lock (_snapshot_lock);
        const auto decoded_it = _decoded_clips.find (clip_id);
        if (decoded_it != _decoded_clips.end())
        {
            data->buffer = decoded_it->second;
            const auto rate_it = _clip_sample_rates.find (clip_id);
            data->source_sample_rate = rate_it != _clip_sample_rates.end() ? rate_it->second : 44100.0;
        }
    }

    // MIDI 片段：同样把回绕点扩到"最后一个音符所在小节的末尾"。
    //（Pattern 片段在上面展平**之前**就已经扩过了 —— 那边要先把覆盖范围撑开，
    //  否则音符在展平阶段就被裁掉，这里再算也来不及。）
    if (! data->is_pattern && ! data->notes.empty())
    {
        double last_note_end = 0.0;
        for (const auto& note : data->notes)
            last_note_end = juce::jmax (last_note_end,
                                        note.start_beat + juce::jmax (0.0, note.length_beats));

        const double bar_end = bar_end_of (last_note_end);
        if (bar_end > data->loop_beats)
            data->loop_beats = bar_end;
    }

    {
        const juce::ScopedLock lock (_snapshot_lock);
        _audition_clip_data = std::move (data);
    }
    _audition_beat = 0.0;
    _audition_track_id.store (track_id);
    _audition_clip_id.store (clip_id);
    _audition_active.store (true);
    AppLog::Log ("audition start: track " + juce::String (track_id)
                 + " clip " + juce::String (clip_id));
}

void AudioEngine::StopAudition()
{
    if (! _audition_active.load())
    {
        _audition_clip_data.reset();
        return;
    }

    // 停止试听：结束全部正在发声的试听音符（按所属轨道分组投递 NoteOff）。
    // 第 22 轮：遍历/清空 _audition_active_notes 必须持 _snapshot_lock ——
    // 音频线程的 ScheduleAuditionMidi 就在同一把锁里增删这张表，
    // 这里裸遍历+clear 是并发踩踏（与 schedulemidi 崩溃同源）。
    std::map<int, juce::MidiBuffer> per_track_midi;
    {
        const juce::CriticalSection::ScopedLockType audition_lock (_snapshot_lock);
        for (const auto& entry : _audition_active_notes)
            per_track_midi[entry.second.first].addEvent (
                juce::MidiMessage::noteOff (1, entry.second.second), 0);
        _audition_active_notes.clear();
    }
    // 投递在锁外做（QueueTrackMidi 会取 MixEngine 的图锁；锁序 snapshot -> graph）。
    for (const auto& entry : per_track_midi)
        _mix_engine.QueueTrackMidi (entry.first, entry.second);

    _audition_active.store (false);
    {
        const juce::ScopedLock lock (_snapshot_lock);
        _audition_clip_data.reset();
    }
    AppLog::Log ("audition stop");
}

bool AudioEngine::ToggleAudition (int track_id, int clip_id)
{
    if (_audition_active.load() && _audition_track_id.load() == track_id
        && _audition_clip_id.load() == clip_id)
    {
        StopAudition();
        return false;
    }
    StartAudition (track_id, clip_id);
    return true;
}

void AudioEngine::ScheduleAuditionMidi (int num_samples) noexcept
{
    if (! _audition_active.load())
        return;

    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto* data = _audition_clip_data.get();
    if (data == nullptr || data->notes.empty())
        return;

    // 第 141 轮：试听推进用**试听位置所在段**的速度（时间轴上有速度标记时，
    // 用 0 拍那个速度会让试听与正常播放的速度对不上）。
    double audition_bpm = _render_bpm.load (std::memory_order_relaxed);
    if (_tempo_map_snapshot != nullptr)
        audition_bpm = _tempo_map_snapshot->BpmAt (data->clip_start_beat + _audition_beat);
    const double samples_per_beat = _sample_rate.load (std::memory_order_relaxed) * 60.0
                                    / juce::jmax (1.0, audition_bpm);
    const double beats_per_sample = samples_per_beat > 0.0 ? 1.0 / samples_per_beat : 0.0;
    const double block_start_beat = _audition_beat;
    _audition_beat += num_samples * beats_per_sample;
    const bool wrapped = _audition_beat >= data->loop_beats;
    if (wrapped)
    {
        // 回绕：先停止全部试听音符，再从头调度（按所属轨道分组）。
        _audition_beat = std::fmod (_audition_beat, data->loop_beats);
        std::map<int, juce::MidiBuffer> off_per_track;
        for (const auto& entry : _audition_active_notes)
            off_per_track[entry.second.first].addEvent (
                juce::MidiMessage::noteOff (1, entry.second.second), 0);
        _audition_active_notes.clear();
        for (const auto& entry : off_per_track)
            _mix_engine.QueueTrackMidi (entry.first, entry.second);
    }
    const double block_end_beat = _audition_beat;

    // 音符按所属轨道分组投递（第 10 轮：pattern 内音符走嵌套乐器轨自己的链）。
    std::map<int, juce::MidiBuffer> per_track_midi;
    auto sample_offset = [&] (double beat) -> int
    {
        double offset_beats = beat - block_start_beat;
        if (wrapped && beat < block_start_beat)
            offset_beats += data->loop_beats;
        return juce::jlimit (0, num_samples - 1, (int) std::round (offset_beats * samples_per_beat));
    };

    for (const auto& note : data->notes)
    {
        const double note_end = note.start_beat + note.length_beats;
        const bool already_active = _audition_active_notes.find (note.note_id)
                                    != _audition_active_notes.end();

        bool starts_in_block = false;
        if (! wrapped)
        {
            starts_in_block = note.start_beat >= block_start_beat
                              && note.start_beat < block_end_beat;
        }
        else
        {
            starts_in_block = (note.start_beat >= block_start_beat
                               && note.start_beat < data->loop_beats)
                              || note.start_beat < block_end_beat;
        }

        const int dest_track = note.track_id > 0 ? note.track_id : _audition_track_id.load();

        if (starts_in_block && ! already_active)
        {
            // 第 14 轮：每个音符开始前发送声像 CC10（含 0=居中，避免继承上一个音符的声像）。
            const int cc_value = juce::jlimit (0, 127, (int) std::round ((note.pan + 1.0f) * 63.5f));
            per_track_midi[dest_track].addEvent (
                juce::MidiMessage::controllerEvent (1, 10, cc_value),
                sample_offset (note.start_beat));
            per_track_midi[dest_track].addEvent (juce::MidiMessage::noteOn (1, note.pitch,
                                                                            note.velocity),
                                                 sample_offset (note.start_beat));
            _audition_active_notes[note.note_id] = { dest_track, note.pitch };
        }

        const auto active_it = _audition_active_notes.find (note.note_id);
        if (active_it != _audition_active_notes.end() && note_end <= block_end_beat
            && ! wrapped)
        {
            per_track_midi[active_it->second.first].addEvent (
                juce::MidiMessage::noteOff (1, note.pitch), sample_offset (note_end));
            _audition_active_notes.erase (active_it);
        }
    }

    for (const auto& entry : per_track_midi)
        _mix_engine.QueueTrackMidi (entry.first, entry.second);
}

void AudioEngine::RenderAuditionAudio (float* const* output_channel_data, int num_output_channels,
                                       int num_samples) noexcept
{
    if (! _audition_active.load())
        return;

    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto* data = _audition_clip_data.get();
    if (data == nullptr)
        return;

    if (data->is_midi)
        return;   // MIDI 片段经轨道乐器链播放，无直接音频混合

    // 第 141 轮：试听也是"在时间轴上某个位置"放，速度要取那一段的
    // （_render_bpm 只有在播放推进时才会被地图刷新，试听时它是旧值）。
    double bpm = _render_bpm.load (std::memory_order_relaxed);
    if (_tempo_map_snapshot != nullptr)
        bpm = _tempo_map_snapshot->BpmAt (data->clip_start_beat + _audition_beat);
    const double beats_per_second = bpm / 60.0;
    const double device_sample_rate = juce::jmax (1.0, _sample_rate.load (std::memory_order_relaxed));

    auto add_sample = [&] (int sample, float value)
    {
        for (int c = 0; c < num_output_channels; ++c)
        {
            if (output_channel_data[c] != nullptr)
                output_channel_data[c][sample] += value;
        }
    };

    if (data->is_pattern)
    {
        // pattern 内容：内部拍 = fmod(试听拍, pattern 循环长度)。
        for (const auto& nested : data->pattern_clips)
        {
            if (nested.buffer == nullptr)
                continue;
            const double internal_beat = std::fmod (_audition_beat, data->pattern_length);
            const double clip_end = nested.start_beat + nested.length_beats;
            if (internal_beat < nested.start_beat || internal_beat >= clip_end)
                continue;

            const double playhead_seconds = (internal_beat - nested.start_beat) / beats_per_second;
            const double ratio = nested.source_sample_rate / device_sample_rate;
            double src_pos = playhead_seconds * nested.source_sample_rate;
            const int num_src_samples = nested.buffer->getNumSamples();

            for (int sample = 0; sample < num_samples; ++sample)
            {
                const int src_index = (int) src_pos;
                if (src_index >= num_src_samples)
                    break;
                const float src_sample = nested.buffer->getSample (0, src_index);
                const float src_sample_1 = src_index + 1 < num_src_samples
                                               ? nested.buffer->getSample (0, src_index + 1)
                                               : src_sample;
                const float frac = (float) (src_pos - src_index);
                add_sample (sample, src_sample + (src_sample_1 - src_sample) * frac);
                src_pos += ratio;
            }
        }
        return;
    }

    // 普通音频片段。
    if (data->buffer == nullptr)
        return;

    const double playhead_seconds = _audition_beat / beats_per_second;
    const double ratio = data->source_sample_rate / device_sample_rate;
    double src_pos = playhead_seconds * data->source_sample_rate;
    const int num_src_samples = data->buffer->getNumSamples();

    for (int sample = 0; sample < num_samples; ++sample)
    {
        const int src_index = (int) src_pos;
        if (src_index >= num_src_samples)
            break;
        const float src_sample = data->buffer->getSample (0, src_index);
        const float src_sample_1 = src_index + 1 < num_src_samples
                                       ? data->buffer->getSample (0, src_index + 1)
                                       : src_sample;
        const float frac = (float) (src_pos - src_index);
        add_sample (sample, src_sample + (src_sample_1 - src_sample) * frac);
        src_pos += ratio;
    }
}

//==============================================================================
// 第 126 轮：鼓机格子的试听。音频鼓机片段没有"乐器"可收 MIDI，只能直接播
// 它自己的解码缓冲；MIDI 鼓机仍走 PreviewNoteOn（见时间线）。
//==============================================================================
void AudioEngine::PreviewDrumCell (int clip_id)
{
    std::shared_ptr<juce::AudioBuffer<float>> buffer;
    double rate = 44100.0;
    {
        const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
        const auto it = _decoded_clips.find (clip_id);
        if (it == _decoded_clips.end() || it->second == nullptr)
            return;
        buffer = it->second;
        const auto rate_it = _clip_sample_rates.find (clip_id);
        if (rate_it != _clip_sample_rates.end() && rate_it->second > 0.0)
            rate = rate_it->second;
    }

    const juce::ScopedLock sl (_drum_preview_lock);
    _drum_preview_buffer = buffer;
    _drum_preview_rate = rate;
    _drum_preview_pos = 0;
    _drum_preview_active = true;
}

void AudioEngine::RenderDrumPreview (float* const* output_channel_data, int num_output_channels,
                                     int num_samples) noexcept
{
    if (output_channel_data == nullptr || num_output_channels <= 0 || num_samples <= 0)
        return;

    std::shared_ptr<juce::AudioBuffer<float>> buffer;
    double src_rate = 44100.0;
    int pos = 0;
    {
        const juce::ScopedLock sl (_drum_preview_lock);
        if (! _drum_preview_active || _drum_preview_buffer == nullptr)
            return;
        buffer = _drum_preview_buffer;
        src_rate = _drum_preview_rate;
        pos = _drum_preview_pos;
    }

    const double device_rate = juce::jmax (1.0, _sample_rate.load (std::memory_order_relaxed));
    const double step = juce::jmax (0.01, src_rate / device_rate);
    const int total = buffer->getNumSamples();
    const int src_channels = buffer->getNumChannels();
    const float gain = 0.9f;

    double src = (double) pos;
    for (int i = 0; i < num_samples && src < (double) total; ++i, src += step)
    {
        const int i0 = (int) src;
        const int i1 = juce::jmin (total - 1, i0 + 1);
        const float frac = (float) (src - (double) i0);
        for (int c = 0; c < num_output_channels; ++c)
        {
            const int sc = juce::jmin (src_channels - 1, c);
            const float v0 = buffer->getSample (sc, i0);
            const float v1 = buffer->getSample (sc, i1);
            output_channel_data[c][i] += gain * (v0 + (v1 - v0) * frac);
        }
    }

    {
        const juce::ScopedLock sl (_drum_preview_lock);
        _drum_preview_pos = (int) juce::jmin ((double) total, src);
        if (_drum_preview_pos >= total)
        {
            _drum_preview_active = false;
            _drum_preview_buffer = nullptr;
        }
    }
}

} // namespace august