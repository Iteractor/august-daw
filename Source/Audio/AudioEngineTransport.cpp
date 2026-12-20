//==============================================================================
// AudioEngine · 播放头 / 焦点模式 / 循环区间（第 23 轮从 AudioEngine.cpp 拆出）
//
// 职责：AdvancePlayhead（实时路径**累加**推进播放头，导出路径必须与之一致）、
//       插件宿主播放头心跳（UpdateHostPlayHead，Vital 等依赖 Tempo/PPQ）、
//       焦点模式（PlayPattern / PlaySegment / PlaySong / SetFocusClip）、
//       循环区间（SetLoopRegion / ClearLoopRegion）与默认小节长度推断。
//==============================================================================

#include "AudioEngineInternal.h"

namespace august {

//==============================================================================
// 第 141 轮：发布速度/拍号地图（消息线程）。
// 与音符/片段快照同一套纪律：整份换掉，音频线程只读指针，不做部分更新。
//==============================================================================
void AudioEngine::PublishTempoMap()
{
    auto copy = std::make_shared<TempoMap> (_model.GetTempoMap());
    copy->Normalise();

    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    _tempo_map_snapshot = std::move (copy);
}

double AudioEngine::AdvanceBeatBySamples (double start_beat, int num_samples,
                                          double sample_rate) noexcept
{
    const double render_bpm = juce::jmax (1.0, _render_bpm.load (std::memory_order_relaxed));
    if (! (sample_rate > 0.0) || num_samples <= 0)
        return start_beat;

    // 第 150 轮（用户定稿）：BPM 只有两个来源 —— 本块自动化值（已写进
    // _render_bpm），否则根 BPM（ApplyAutomationForBlock 每块复位时写入）。
    // 速度标记不再参与，所以播放头按本块 BPM 线性推进即可，导出同一条公式。
    return start_beat + (double) num_samples * (render_bpm / 60.0 / sample_rate);
}

void AudioEngine::AdvancePlayhead(int num_samples) noexcept
{
    // beatsPerSecond = bpm / 60；每秒采样数 = sample_rate。
    // 第 15 轮：采样率取本地快照并做零值保护（防重开设备瞬间读到 0 → 播放头 NaN）。
    const double sample_rate = _sample_rate.load (std::memory_order_relaxed);
    if (sample_rate <= 0.0)
        return;

    const double start_beat = _playhead_beats.load (std::memory_order_relaxed);

    //--------------------------------------------------------------------------
    // 第 141 轮：本块的速度由"速度地图 + 自动化"决定。
    //   · 有 BPM 自动化 → _render_bpm 保持自动化值（标记让位）；
    //   · 没有自动化 → 取地图在当前拍的速度，并写回 _render_bpm，
    //     这样本块下游（MIDI 偏移、片段读指针、宿主播放头、节拍器）读到的
    //     都是**本块真正生效**的速度，而不是 0 拍那个值。
    // 地图只在这里取一次（每块只进一次快照锁），不再额外调 AdvanceBeatBySamples
    // 里的第二把锁 —— 音频线程每块两把 CriticalSection 是白白的热点。
    //--------------------------------------------------------------------------
    std::shared_ptr<const TempoMap> map;
    {
        const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
        map = _tempo_map_snapshot;
    }

    // 第 150 轮（用户定稿）：BPM 由自动化/根值决定（已在本块写进 _render_bpm）；
    // 地图只提供拍号。播放头按本块 BPM 线性推进。
    const double render_bpm = juce::jmax (1.0, _render_bpm.load (std::memory_order_relaxed));
    double new_pos = start_beat + (double) num_samples * (render_bpm / 60.0 / sample_rate);

    if (map != nullptr && ! map->points.empty())
    {
        const double bpb = map->BeatsPerBarAt (start_beat);
        // 节拍器重音周期跟着当前拍号段走（跨拍号变化时不会一直重音错位）。
        _metronome_bar_length.store (bpb, std::memory_order_relaxed);
        _metronome_beats_per_bar.store (juce::jmax (1, (int) std::lround (bpb)),
                                        std::memory_order_relaxed);
        _metronome_bar_origin.store (map->MeterOriginAt (start_beat),
                                     std::memory_order_relaxed);
    }

    // 用户循环区（Pattern/Segment 播放）：在 [start, start+length) 内回绕。
    // 第 19 轮：常驻循环区间（时间线标尺拖出的两个标记）优先于 Song 的"播完停止"，
    // 在 [loop_start, loop_end) 内回绕，且不触发停止。
    if (_user_loop_enabled.load (std::memory_order_relaxed))
    {
        const double loop_start = _user_loop_start.load (std::memory_order_relaxed);
        const double loop_span = juce::jmax (0.25,
                                             _user_loop_length.load (std::memory_order_relaxed));
        if (new_pos >= loop_start + loop_span)
            new_pos = loop_start + std::fmod (new_pos - loop_start, loop_span);
        else if (new_pos < loop_start)
            new_pos = loop_start;
    }
    else if (_loop_region_enabled.load (std::memory_order_acquire))
    {
        const double loop_start = _loop_region_start.load (std::memory_order_relaxed);
        const double loop_end = _loop_region_end.load (std::memory_order_relaxed);
        const double loop_span = loop_end - loop_start;
        if (loop_span > 1.0e-6)
        {
            if (new_pos >= loop_end)
                new_pos = loop_start + std::fmod (new_pos - loop_start, loop_span);
            else if (new_pos < loop_start)
                new_pos = loop_start;
            if (! std::isfinite (new_pos))
                new_pos = loop_start;
        }
    }
    else
    {
        // 循环长度 = 最大片段结束位置（至少 16 拍），便于演示连续播放。
        // 第 15 轮：加 1.0 拍下限——空工程/极短工程时 loop_length 为 0 会让
        // fmod(x, 0) 产生 NaN，播放头变 NaN 后连按播放也永远没有声音。
        const double loop_length = juce::jmax (1.0, _loop_length_beats.load (std::memory_order_relaxed));
        if (_stop_at_end.load (std::memory_order_relaxed))
        {
            // Song 模式：播完整个工程后停止。
            if (new_pos >= loop_length)
            {
                new_pos = loop_length;
                StoreRenderPlayhead (new_pos);
                // 第 18 轮（崩溃修复）：**音频线程绝不写模型**。
                // 旧实现在这里调用 _model.SetPlaying(false)——那是 ValueTree 写入，
                // 会在音频线程上同步触发全部 ValueTree 监听器（TransportBar 的
                // Label/TextEditor 更新、AudioEngine::valueTreePropertyChanged 里的
                // RebuildPlaybackSnapshot()…）＝ 与消息线程并发改同一棵树/同一批
                // UI 组件，实测直接 0xc0000005 崩溃且可能自死锁。
                // 现在只置一个原子标志，由消息线程（MainComponent 轮询）负责
                // 把"已播完"同步回模型的 playing 属性。
                _playback_finished.store (true, std::memory_order_release);
                _render_playing.store (false, std::memory_order_relaxed);
                return;
            }
        }
        else if (new_pos >= loop_length)
        {
            new_pos = std::fmod (new_pos, loop_length);
            if (! std::isfinite (new_pos))
                new_pos = 0.0;
        }
    }

    StoreRenderPlayhead (new_pos);
}

//==============================================================================
// 第 81 轮：片段播放的回绕长度。
//
// 用户两次提同一件事（"试听到最后一音符所在小节"→"仍旧没等到小节结尾再循环"）：
// 第 79/80 轮只改了**试听**（StartAudition）那条路，而钢琴窗上的 ▶ 走的是
// `PlaySegment` → `SetFocusClip`，回绕长度直接取 `clip.lengthBeats` ——
// 而片段长度是"最后一个音符的结束位置"（钢琴窗的 UpdateClipLengthFromNotes），
// 通常落在小节中间（例如 4.5 拍）。于是 ▶ 播到 4.5 就回绕，听感就是"没等到小节结尾"。
//
// 这里把两者统一：回绕点 = max(片段长度, 最后一个音符所在小节的末尾)。
// pattern 片段仍按 pattern 循环长度（那是它的语义）。
//==============================================================================
double AudioEngine::GetClipLoopLengthBeats (int clip_id) const
{
    const auto clip = _model.GetClip (clip_id);
    if (! clip.isValid())
        return 0.0;

    const double clip_length = juce::jmax (0.25, (double) clip.getProperty (kPropClipLengthBeats, 16.0));
    if (_model.IsPatternClip (clip_id))
        return clip_length;   // pattern：按 pattern 单位循环，不做小节扩展

    const auto notes = clip.getChildWithName (kNodeNotes);
    if (! notes.isValid())
        return clip_length;   // 音频片段（无音符）：就是它自己的长度

    double last_note_end = 0.0;
    for (const auto& note : notes)
        last_note_end = juce::jmax (last_note_end,
                                    (double) note.getProperty (kPropNoteStartBeat)
                                        + juce::jmax (0.0, (double) note.getProperty (kPropNoteLengthBeats)));
    if (last_note_end <= 0.0)
        return clip_length;

    const int sig_num = juce::jmax (1, _model.GetTimeSigNum());
    const int sig_den = juce::jmax (1, _model.GetTimeSigDen());
    const double beats_per_bar = juce::jmax (0.25, (double) sig_num * 4.0 / (double) sig_den);
    // -1e-9：音符正好落在小节线上时不要多推一整小节。
    const double bar_end = std::ceil (last_note_end / beats_per_bar - 1.0e-9) * beats_per_bar;
    return juce::jmax (clip_length, bar_end);
}

//==============================================================================
// 焦点模式（第 8 轮）：Pattern/Segment 播放只播目标片段的内容。
// loop_start/loop_length：循环区间（播放头在区内回绕）。
void AudioEngine::SetFocusClip (int clip_id, double loop_start, double loop_length,
                                double playhead_beat)
{
    _model.SetPlaying (false);
    _user_loop_enabled.store (true);
    _user_loop_start.store (loop_start);
    _user_loop_length.store (juce::jmax (0.25, loop_length));
    _focus_clip_id.store (clip_id);
    _clip_loop_clip_id.store (0, std::memory_order_relaxed);   // 第 97 轮：切到单片段试听
    _stop_at_end.store (false);
    // 第 135 轮：默认仍从循环起点；调用方指定起播点时用它（见 PlaySegment）。
    SetPlayheadBeats (playhead_beat >= 0.0 ? playhead_beat : loop_start);
    _model.SetPlaying (true);
}

// 模型变化时刷新焦点片段的循环区间（播放中移动/改长片段实时跟随；
// 不依赖"按下瞬间记录的开始/结束"——边播放边移动不会错位）。
void AudioEngine::RefreshFocusLoopBounds (const juce::ValueTree& clip_tree)
{
    if (! clip_tree.isValid())
        return;
    const int changed_clip_id = (int) clip_tree.getProperty (kPropClipId, 0);
    if (changed_clip_id <= 0)
        return;

    //==========================================================================
    // 第 97 轮（用户第 6 项）：听全部 = kSong + 片段区间循环，此时 _focus_clip_id = 0，
    // 旧的 `changed_clip_id != _focus_clip_id` 会直接 return，于是"边播边改片段长度"
    // 循环点不会跟着走。这里单独认 _clip_loop_clip_id。
    //==========================================================================
    if (changed_clip_id == _clip_loop_clip_id.load (std::memory_order_relaxed))
    {
        const double s = (double) clip_tree.getProperty (kPropClipStartBeat, 0.0);
        const double l = _model.IsPatternClip (changed_clip_id)
                             ? _model.GetPatternLoopLength (changed_clip_id)
                             : GetClipLoopLengthBeats (changed_clip_id);
        _user_loop_start.store (s);
        _user_loop_length.store (juce::jmax (0.25, l));
        return;
    }

    if (changed_clip_id != _focus_clip_id.load (std::memory_order_relaxed))
        return;

    const double start = (double) clip_tree.getProperty (kPropClipStartBeat, 0.0);
    // 第 81 轮：Segment 用与 PlaySegment 同一个函数，避免"开始播时对、编辑一下又变回旧规则"。
    // Pattern 模式仍然按 pattern 单位循环（那是它的语义，不能被小节扩展带跑）。
    const bool pattern_mode = (PlayMode) _play_mode.load (std::memory_order_relaxed)
                                  == PlayMode::kPattern
                              && _model.IsPatternClip (changed_clip_id);
    const double length = pattern_mode ? _model.GetPatternLoopLength (changed_clip_id)
                                       : GetClipLoopLengthBeats (changed_clip_id);
    _user_loop_start.store (start);
    _user_loop_length.store (juce::jmax (0.25, length));
}

// 宿主播放头（P0-1，Bug #13）：把 BPM/PPQ/循环区/播放状态写入 MixEngine 的
// HostPlayHead，AudioProcessorGraph 在渲染时自动分发给所有插件节点。
// 实时回调与离线导出共用本函数（导出前先 SetNonRealtime 刷新）。
void AudioEngine::UpdateHostPlayHead (double block_start_beat) noexcept
{
    const double bpm = _render_bpm.load (std::memory_order_relaxed);
    const bool playing = _render_playing.load (std::memory_order_relaxed);
    // 第 19 轮：插件看到的循环信息也要包含常驻循环区间（标尺上的两个标记），
    // 否则"按小节同步 LFO/琶音"的插件在循环区间播放时会与宿主脱节。
    const bool user_loop = _user_loop_enabled.load (std::memory_order_relaxed);
    const bool region_loop = _loop_region_enabled.load (std::memory_order_acquire);
    const bool looping = user_loop || region_loop;
    const double loop_start = user_loop ? _user_loop_start.load (std::memory_order_relaxed)
                                        : _loop_region_start.load (std::memory_order_relaxed);
    const double loop_end = user_loop
                                ? loop_start + _user_loop_length.load (std::memory_order_relaxed)
                                : _loop_region_end.load (std::memory_order_relaxed);

    //--------------------------------------------------------------------------
    // 第 141 轮：时间戳 / 小节线 / 拍号都必须来自**同一份**速度地图。
    // 旧实现用 `block_start_beat / bpm * 60` 和 `floor(beat / beats_per_bar)`：
    // 有标记之后前者会把"前面所有按旧速度走过的时间"按当前速度重算（时间戳跳变），
    // 后者在拍号变化后把小节线算到错误位置（插件里的 LFO/琶音会错拍）。
    //--------------------------------------------------------------------------
    std::shared_ptr<const TempoMap> map;
    {
        const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
        map = _tempo_map_snapshot;
    }

    int time_sig_num = juce::jmax (1, _model.GetTimeSigNum());
    int time_sig_den = juce::jmax (1, _model.GetTimeSigDen());
    double last_bar_start = 0.0;
    double time_in_seconds = 0.0;
    double beats_per_bar = 4.0 * (double) time_sig_num / (double) time_sig_den;

    if (map != nullptr && ! map->points.empty())
    {
        const auto& point = map->At (block_start_beat);
        time_sig_num = juce::jmax (1, point.num);
        time_sig_den = juce::jmax (1, point.den);
        beats_per_bar = TempoMap::BeatsPerBar (point);
        last_bar_start = map->BarAt (block_start_beat).start;
        time_in_seconds = map->SecondsAt (block_start_beat);
    }
    else
    {
        last_bar_start = std::floor (block_start_beat / beats_per_bar) * beats_per_bar;
        time_in_seconds = block_start_beat / juce::jmax (1.0, bpm) * 60.0;
    }

    const int64 time_in_samples = (int64) (time_in_seconds
                                           * _sample_rate.load (std::memory_order_relaxed));

    // 第 16 轮 bug 修复：拍号必须一起写进播放头。此前 getPosition() 硬编码 4/4，
    // 与这里按工程拍号算出的 last_bar_start 自相矛盾——非 4/4 工程里插件
    // （Vital 等按小节同步 LFO/琶音）拿到的小节线位置是错的。
    _mix_engine.SetTimeSignature (time_sig_num, time_sig_den);

    _mix_engine.UpdatePlayHead (_sample_rate.load (std::memory_order_relaxed), bpm,
                                block_start_beat, last_bar_start,
                                playing, looping, loop_start, loop_end, time_in_samples);
}

void AudioEngine::PlayPattern (int track_id, int clip_id)
{
    ignoreUnused (track_id);
    const auto clip = _model.GetClip (clip_id);
    if (! clip.isValid())
        return;

    const double start = (double) clip.getProperty (kPropClipStartBeat);
    // Pattern 模式：循环 1 个 pattern 单位（从 pattern 开始播放到 pattern 结尾，
    // 不是整个 pattern 片段的结尾）；拉长的片段也只循环其第一个单位。
    double length_beats = _model.IsPatternClip (clip_id)
                              ? _model.GetPatternLoopLength (clip_id)
                              : (double) clip.getProperty (kPropClipLengthBeats);
    _play_mode.store ((int) PlayMode::kPattern, std::memory_order_relaxed);
    SetFocusClip (clip_id, start, length_beats);
}

void AudioEngine::PlaySegment (int track_id, int clip_id)
{
    ignoreUnused (track_id);
    const auto clip = _model.GetClip (clip_id);
    if (! clip.isValid())
        return;

    const double start = (double) clip.getProperty (kPropClipStartBeat);
    // 第 81 轮：回绕到"最后一个音符所在小节的末尾"（与试听同一套规则）。
    // 旧实现直接用 `lengthBeats`，而那个长度正好是"最后一个音符的结束位置"，
    // 于是 ▶ 播到 4.5 拍就回绕 —— 用户说的"仍旧没等到小节结尾"。
    const double length_beats = juce::jmax (0.25, GetClipLoopLengthBeats (clip_id));
    _play_mode.store ((int) PlayMode::kSegment, std::memory_order_relaxed);

    //==========================================================================
    // 第 135 轮（用户："钢琴窗试听从窗内播放头的位置开始，而不是每次都从头开始"）：
    // SetFocusClip 原来无条件把播放头拉到片段起点，于是钢琴窗里把播放头拖到第 9 拍
    // 再按 ▶ 也是从 0 开始。现在：
    //   · 播放头**已经在片段区间内** → 原地起播（用户看到的位置 = 听到的位置）；
    //   · 不在区间内（刚打开窗、时间线停在别处）→ 仍从片段起点开始，不乱放。
    // 循环区间不变（仍是整段），只是起播点不同。
    //==========================================================================
    double from = start;
    const double current = GetPlayheadBeats();
    if (current >= start && current < start + length_beats)
        from = current;

    SetFocusClip (clip_id, start, length_beats, from);
}

//==============================================================================
// 第 97 轮（用户第 6 项："钢琴窗开启听全部模式应该也遵循这个片段的循环"）
//
// 旧行为：听全部 -> PlaySong(true) -> _user_loop_enabled=false、focus=0，
// 回绕按整曲 _loop_length_beats，于是编辑一个 4 拍片段时会把整首歌都放一遍。
//
// 新行为：**所有轨道都出声**（focus=0，MIDI/音频调度不过滤 clip_id），
// 但回绕范围用当前片段的 [start, start+length)（_user_loop_* 仍开启）。
// _stop_at_end=false 保证持续循环；_play_mode 保持 kSong 让时间线/UI 语义一致。
//==============================================================================
void AudioEngine::PlaySongWithClipLoop (int clip_id)
{
    _model.SetPlaying (false);

    double start = 0.0;
    double length = juce::jmax (1.0, _loop_length_beats.load (std::memory_order_relaxed));
    const auto clip = _model.GetClip (clip_id);
    if (clip.isValid())
    {
        start = (double) clip.getProperty (kPropClipStartBeat, 0.0);
        length = juce::jmax (0.25, _model.IsPatternClip (clip_id)
                                       ? _model.GetPatternLoopLength (clip_id)
                                       : GetClipLoopLengthBeats (clip_id));
    }

    _focus_clip_id.store (0, std::memory_order_relaxed);
    _clip_loop_clip_id.store (clip.isValid() ? clip_id : 0, std::memory_order_relaxed);
    _user_loop_enabled.store (true, std::memory_order_relaxed);
    _user_loop_start.store (start, std::memory_order_relaxed);
    _user_loop_length.store (length, std::memory_order_relaxed);
    _stop_at_end.store (false, std::memory_order_relaxed);
    _play_mode.store ((int) PlayMode::kSong, std::memory_order_relaxed);

    // 播放头仍在片段内就原地继续（第 7 项：关闭/开启听全部都不该跳回开头）；
    // 已经跑出去了才回到片段起点，否则这一轮什么都听不到。
    const double ph = GetPlayheadBeats();
    SetPlayheadBeats ((ph >= start && ph < start + length) ? ph : start);
    _model.SetPlaying (true);
}

void AudioEngine::PlaySong (bool loop_whole_song)
{
    _model.SetPlaying (false);
    _focus_clip_id.store (0);
    _clip_loop_clip_id.store (0, std::memory_order_relaxed);   // 第 97 轮
    _user_loop_enabled.store (false);
    // 第 92 轮（用户："听全部应该还是保持循环"）：钢琴窗听全部 = 整曲循环。
    // 只清掉 focus/user_loop，保留常驻循环区间（用户自己框的区间优先）。
    if (loop_whole_song)
    {
        _stop_at_end.store (false, std::memory_order_relaxed);
        _play_mode.store ((int) PlayMode::kSong, std::memory_order_relaxed);
        const double content_end = juce::jmax (1.0, _loop_length_beats.load (std::memory_order_relaxed));
        const double playhead = GetPlayheadBeats();
        if (! (playhead >= 0.0 && playhead < content_end))
            SetPlayheadBeats (0.0);
        _model.SetPlaying (true);
        return;
    }
    // 第 19 轮（用户问题 9）：常驻循环区间存在时，"播完停在末尾"要关掉，
    // 否则循环区间的回绕与 Song 的停止语义互相打架。
    _stop_at_end.store (! _loop_region_enabled.load (std::memory_order_acquire));
    _play_mode.store ((int) PlayMode::kSong, std::memory_order_relaxed);
    // 播放头不在循环区间内时，从循环头开始（编曲期"按播放就循环这一段"）。
    if (_loop_region_enabled.load (std::memory_order_acquire))
    {
        const double loop_start = _loop_region_start.load (std::memory_order_relaxed);
        const double loop_end = _loop_region_end.load (std::memory_order_relaxed);
        const double playhead = GetPlayheadBeats();
        if (playhead < loop_start || playhead >= loop_end)
            SetPlayheadBeats (loop_start);
    }
    else
    {
        //==========================================================================
        // 第 81 轮（用户："让音频片段也可以在中间开始播放"）：
        // 旧实现无条件 `SetPlayheadBeats(0)` —— 于是"在片段中间点一下 → 按空格"，
        // 播放头会跳回 0，永远只能从工程开头听。现在**从当前播放头开始播**：
        //   · 播放头在内容范围内（0 <= pos < 内容末尾）→ 原地开始；
        //   · 已经播完（停在末尾）或位置非法 → 回到 0（"再播一遍"）。
        // 内容末尾用 `_loop_length_beats`（= 最大片段结束位置，至少 16 拍）。
        //==========================================================================
        const double content_end = juce::jmax (1.0, _loop_length_beats.load (std::memory_order_relaxed));
        const double playhead = GetPlayheadBeats();
        if (! (playhead >= 0.0 && playhead < content_end))
            SetPlayheadBeats (0.0);
    }
    _model.SetPlaying (true);
}

void AudioEngine::ClearFocusMode() noexcept
{
    _focus_clip_id.store (0, std::memory_order_relaxed);
    _clip_loop_clip_id.store (0, std::memory_order_relaxed);
    _user_loop_enabled.store (false, std::memory_order_relaxed);
    _stop_at_end.store (false, std::memory_order_relaxed);
    _play_mode.store ((int) PlayMode::kSong, std::memory_order_relaxed);
}

//==============================================================================
// 循环区间（第 19 轮，用户问题 9）。
void AudioEngine::SetLoopRegion (double start_beat, double end_beat) noexcept
{
    double start = juce::jmax (0.0, juce::jmin (start_beat, end_beat));
    double end = juce::jmax (0.0, juce::jmax (start_beat, end_beat));
    if (! std::isfinite (start) || ! std::isfinite (end))
    {
        ClearLoopRegion();
        return;
    }

    // 两个标记重合 = 全曲播放（用户要求：重合时是全曲播放）。
    if (end - start < 1.0e-6)
    {
        ClearLoopRegion();
        return;
    }

    _loop_region_start.store (start, std::memory_order_relaxed);
    _loop_region_end.store (end, std::memory_order_relaxed);
    _loop_region_enabled.store (true, std::memory_order_release);
}

void AudioEngine::ClearLoopRegion() noexcept
{
    _loop_region_enabled.store (false, std::memory_order_release);
    _loop_region_start.store (0.0, std::memory_order_relaxed);
    _loop_region_end.store (0.0, std::memory_order_relaxed);
}

// 自动循环长度推断：用全部音符/片段起点求"最小正间隔"，据此找最可能的律动单位。
// 例：音符都落在八分音符网格上（0.5 拍）→ 返回 4 拍（一小节的常见值）。
double AudioEngine::GuessBarLengthBeats() const noexcept
{
    // 收集起点（相对各自片段起点）。
    std::vector<double> onsets;
    const auto tracks = _model.GetTracksTree();
    if (tracks.isValid())
    {
        for (const auto& track : tracks)
        {
            const auto clips = track.getChildWithName (juce::Identifier ("Clips"));
            if (! clips.isValid())
                continue;
            for (const auto& clip : clips)
            {
                const auto notes = clip.getChildWithName (juce::Identifier ("Notes"));
                if (notes.isValid())
                {
                    for (const auto& note : notes)
                        onsets.push_back ((double) note.getProperty (juce::Identifier ("startBeat"), 0.0));
                }
                onsets.push_back ((double) clip.getProperty (juce::Identifier ("startBeat"), 0.0));
            }
        }
    }

    std::sort (onsets.begin(), onsets.end());
    onsets.erase (std::unique (onsets.begin(), onsets.end(),
                               [] (double a, double b) { return std::fabs (a - b) < 1.0e-6; }),
                  onsets.end());

    double unit = 0.0;
    for (size_t i = 1; i < onsets.size(); ++i)
    {
        const double gap = onsets[i] - onsets[i - 1];
        if (gap > 1.0e-6)
        {
            unit = unit <= 0.0 ? gap : juce::jmin (unit, gap);
        }
    }

    // 内容不足（少于 2 个起点）时退化为 1 拍单位。
    if (! (unit > 1.0e-6) || ! std::isfinite (unit))
        unit = 1.0;

    // 把单位钳到常见音值档位，再取到 4 个单位（默认 4/4 一小节 = 4 拍）。
    static const double kCandidates[] = { 0.25, 1.0 / 3.0, 0.5, 1.0, 2.0, 4.0 };
    double snapped = 1.0;
    for (const double candidate : kCandidates)
    {
        if (unit <= candidate * 1.15)
        {
            snapped = candidate;
            break;
        }
        snapped = candidate;
    }

    const double bar = snapped * 4.0;
    return bar > 0.25 ? bar : 4.0;
}

} // namespace august
