//==============================================================================
// AudioEngine · MIDI 调度（从 AudioEngine.cpp 拆出）
// 职责：把"播放头区间 + 音符快照"翻译成每轨每块的 MIDI 事件
// （BuildTrackMidiForBlock / ScheduleMidiForBlock），以及把本块上下文
// （起点拍 / 每拍采样数）下发给各轨 TrackAudioOut 处理器。
// 这是"音符听感正确性"的核心，改动必须配 Tests 回归。
//==============================================================================

#include "AudioEngineInternal.h"

namespace august {

//==============================================================================
// 单轨单块的音符事件构造（为可回归测试独立出来）。
// 返回的事件已按 (采样偏移, 插入顺序) 稳定排序，且同音高"前一个音符的 NoteOff"
// 保证排在"后一个音符的 NoteOn"之前。
// （跳转挂音修复）：见 AudioEngine.h 的说明与 ScheduleMidiForBlock 的调用处。
// 判定"本块起点不等于上一块终点"的容差 —— 只抓**真跳转**，不因为浮点漂移误杀音符。
// 取"半点拍"与"4 块跨度"的较大者：任何真实 seek 或回绕都远大于它，而逐块累积的
// 浮点误差远小于它。
static double SeekDetectThreshold (double block_start_beat, double block_end_beat) noexcept
{
    const double span = juce::jmax (0.0, block_end_beat - block_start_beat);
    return juce::jmax (0.5, span * 4.0);
}

juce::MidiBuffer AudioEngine::BuildTrackMidiForBlock (int track_id, double block_start_beat,
                                                      double block_end_beat,
                                                      int num_samples,
                                                      EnvTriggerState* env_trigger,
                                                      bool flush_notes,
                                                      bool no_loop_wrap,
                                                      bool force_panic) noexcept
{
    juce::MidiBuffer result;
    if (num_samples <= 0)
        return result;

    const double samples_per_beat = _sample_rate.load (std::memory_order_relaxed) * 60.0
                                    / juce::jmax (1.0, _render_bpm.load (std::memory_order_relaxed));
    const bool playing = _render_playing.load (std::memory_order_relaxed);
    //==========================================================================
    // 【·用户问题 10 的根因修复】循环区间的来源必须与 AdvancePlayhead 一致。
    // 播放头在哪里回绕，由 AdvancePlayhead 决定，它有三档（优先级从高到低）：
    // ① 焦点循环（Pattern/Segment）：[_user_loop_start, +_user_loop_length)
    // ② **常驻循环区间**（标尺上拖出的两个标记）：[_loop_region_start, _loop_region_end)
    // ③ 整曲回绕：[0, _loop_length_beats)
    // 旧代码在这里只看了 ① 和 ③，**漏掉了 ②** —— 于是用户框出一段循环区间时，
    // 调度器仍然以为循环终点是"整曲长度"。后果：
    // · 起点在循环终点之后的音符被判成"在循环内"而照常播放（幽灵音符）；
    // · 回绕判定失效，本块横跨循环终点时被当成普通块处理。
    // 现在三档与 AdvancePlayhead 完全对齐（同一份优先级、同一组原子量）。
    //==========================================================================
    const bool user_loop = _user_loop_enabled.load (std::memory_order_relaxed);
    const bool region_loop = _loop_region_enabled.load (std::memory_order_acquire);
    double loop_start = 0.0;
    double loop_span = _loop_length_beats.load (std::memory_order_relaxed);
    if (user_loop)
    {
        loop_start = _user_loop_start.load (std::memory_order_relaxed);
        loop_span = _user_loop_length.load (std::memory_order_relaxed);
    }
    else if (region_loop)
    {
        loop_start = _loop_region_start.load (std::memory_order_relaxed);
        loop_span = _loop_region_end.load (std::memory_order_relaxed) - loop_start;
    }
    const double loop_end = loop_start + juce::jmax (0.25, loop_span);
    // 播放头在本块内回绕（循环终点 -> 起点）时，本块跨越 [block_start, loop_end) 与
    // [loop_start, block_end_raw) 两段。
    // **不能只比较 block_end < block_start 来判断回绕**。
    // AdvancePlayhead 做的是"回绕后把块内剩余时间加回去"，例如本块
    // [3.9853, 4.00667) 在 4.0 处回绕，块尾会落到 0.00667 —— 此时
    // block_end(0.00667) > block_start(3.9853)，旧判定看不出回绕过，
    // 于是本块被当成普通块，起点落在 [4.0, 4.00667) 的音符（下一次循环的内容，
    // 而且**本块后半段已经播过一次**）被再排一次 —— 用户听到的幽灵音符。
    // 正确的判定（三个条件缺一不可）：
    // ① block_end < block_start         -> 块尾确实回到了起点之前（已回绕）；
    // ② block_start < loop_end          -> 回绕前的区间非空（本块确实播了循环内容）；
    // ③ block_end > loop_start          -> 回绕后的区间非空。
    // 只用 ① 会漏掉"回绕后块尾又超过起点"的情形；只用 ③ 会把"块尾自然越过
    // 循环终点、但根本没回绕"（例如空工程里 loop_end=1 而块在 8 拍处）误判成回绕，
    // 那样会把整块音符都排成卷绕段的事件（全部错位）。
    // 离线导出不会回绕（AdvanceBeatBySamples 一直向前）。
    // 旧判定只要"块跨过 loop_end"就当成回绕，导出末尾那一块因此把整首歌的
    // 全部音符重新触发一遍并钳在同一采样上；之后已过内容结尾不再调度 NoteOff，
    // 这些音符持续发声约 20 秒（MP3/WAV 等所有离线导出都受影响）。
    // 导出显式告诉调度器"不要按循环回绕处理"。
    const bool playhead_wrapped = ! no_loop_wrap
                                  && ((block_end_beat < block_start_beat)
                                      || (block_end_beat > loop_end
                                          && block_start_beat < loop_end
                                          && block_end_beat > loop_start));
    //==========================================================================
    // 【·用户问题 1 + 10】本块音符判定区间的右端（**左闭右开**）。
    // 左闭右开是唯一不会产生"幽灵音符"的语义：
    // · 起点 == 循环终点的音符属于**下一次循环的第一拍**，不属于本次循环；
    // 旧实现回绕时用 `start < block_end_beat`（block_end_beat 已在循环头之后）
    // 判定，于是这种音符每圈都被播一次 —— 用户听到的幽灵音符；
    // 若它同时满足卷绕段条件还会在同一块里被触发两次。
    // · 非回绕块同样有该问题：右端点上的音符属于下一块，本块也排一次的话，
    // 下一块 `start >= block_start` 又会排一次 = 重复起音（重叠音符的杂音来源）。
    // 因此统一改用半开区间 [block_start_beat, block_end_off)（回绕时另加卷绕段）。
    const double block_end_off = playhead_wrapped ? loop_end : block_end_beat;
    // 布局变化（轨道/片段被拖拽、增删）时重置所有正在发声的音符再重新调度。
    const bool layout_changed = _layout_version.load (std::memory_order_relaxed)
                                != _last_layout_version_seen;
    if (layout_changed)
        _last_layout_version_seen = _layout_version.load (std::memory_order_relaxed);
    static const std::vector<NoteSnapshot> kEmptyNotes;

    const juce::CriticalSection::ScopedLockType snap_lock (_snapshot_lock);

    auto& active_notes = _active_clip_notes[track_id];
    auto& one_shot_pitches = _active_one_shot_pitches[track_id];
    // 本块的 MIDI 事件先在本地收集，最后按 (采样偏移, 插入顺序) 排序后统一投递。
    // 旧实现按"每个音符顺序"直接 addEvent：紧贴放置的同一音高前后两个音符
    // （前一个的结束拍 == 后一个的开始拍）会在同一采样偏移上先写入 NoteOn、
    // 再被后续音符产生的 NoteOff 追加在后面 → 合成器先起音、紧接着收到
    // NoteOff，第二个音符听不见声音。稳定排序保证同拍时 NoteOff 先于 NoteOn 生效。
    struct PendingMidiEvent
    {
        int offset = 0;
        int order = 0;
        juce::MidiMessage message;
    };
    // （性能）：每块都新分配一个 vector，等于把 malloc 塞进音频回调。
    // 改成线程局部复用（实时回调只有一根音频线程，离线导出另走同一根线程栈），
    // clear() 保留 capacity —— 稳态下这块**零分配**。
    static thread_local std::vector<PendingMidiEvent> events;
    events.clear();
    if (events.capacity() < 16)
        events.reserve (16);
    int event_order = 0;
    auto push_event = [&event_order] (const juce::MidiMessage& message, int offset)
    {
        events.push_back ({ offset, event_order++, message });
    };

    // env 触发——本块内首个音符开始（多个音符同拍只触发一次，
    // 以最早开始的音符时刻触发）。
    bool env_triggered = false;
    double env_trigger_beat = 0.0;
    // 本块内因"音符被删除"而提前关断的音高：阻止同音高的其它音符在本块被重新打开。
    // （性能）：std::set 每块都要分配节点；这张表通常 0~2 项，用小 vector
    // 线性查更快，而且容量可跨块复用。
    static thread_local std::vector<int> killed_pitches;
    killed_pitches.clear();
    auto mark_killed = [] (int pitch)
    {
        if (std::find (killed_pitches.begin(), killed_pitches.end(), pitch) == killed_pitches.end())
            killed_pitches.push_back (pitch);
    };
    auto is_pitch_killed = [] (int pitch)
    {
        return std::find (killed_pitches.begin(), killed_pitches.end(), pitch) != killed_pitches.end();
    };
    auto push_panic_all_channels = [&push_event]
    {
        // MPE 的音符可以在 2..16 通道上；只对通道 1 发 panic 收不到它们。
        for (int ch = 1; ch <= 16; ++ch)
        {
            push_event (juce::MidiMessage::allNotesOff (ch), 0);
            push_event (juce::MidiMessage::allSoundOff (ch), 0);
        }
    };

    // 停止播放：结束所有仍在发声的片段音符，防止暂停后长鸣。
    if (! playing && (force_panic || ! active_notes.empty() || ! one_shot_pitches.empty()))
    {
        for (const auto& entry : active_notes)
            push_event (juce::MidiMessage::noteOff (entry.second % 100, entry.second / 100), 0);
        for (int key : one_shot_pitches)
            push_event (juce::MidiMessage::noteOff (1, key / 100000), 0);
        // （用户："鼓机模式音符停不下来"）：
        // 只发逐音 NoteOff 不足以收干净 —— 采样器/VSTi 若把一次性触发当成
        // "忽略 NoteOff"，音就会一直挂着。停止时补一条 All Notes Off / All Sound Off
        //（主流 DAW 的"停止 = panic"就是这么做的），只在真的还有在响音符时发一次。
        push_event (juce::MidiMessage::allNotesOff (1), 0);
        push_event (juce::MidiMessage::allSoundOff (1), 0);
        if (force_panic)
            push_panic_all_channels();
        active_notes.clear();
        one_shot_pitches.clear();
        _last_cc_sent.clear();   // 下次播放要重新发一遍曲线首值
    }

    if (playing)
    {
        const auto notes_it = _note_snapshots.find (track_id);
        const auto& notes = notes_it != _note_snapshots.end() ? notes_it->second : kEmptyNotes;
        // 焦点片段（ Pattern/Segment 模式）：只播放目标片段的音符。
        const int focus_clip_id = _focus_clip_id.load (std::memory_order_relaxed);

        //==========================================================================
        // 片段级 CC 曲线。每块起点求值一次，值变了才发 ——
        // 一条曲线对应一个 CC 号，多个 CC 各发各的，互不覆盖。
        // 发送目标是通道 1（音符也都在通道 1），所以"曲线即该轨参数"。
        //==========================================================================
        {
            const auto curve_it = _cc_curve_snapshots.find (track_id);
            if (curve_it != _cc_curve_snapshots.end())
            {
                const double eval_beat = playhead_wrapped ? loop_start : block_start_beat;
                for (const auto& curve : curve_it->second)
                {
                    const double value = EvaluateCcCurve (curve.points, eval_beat);
                    if (value < 0.0)
                        continue;

                    //==========================================================================
                    // （用户："插件现在还会收到 CC 信号吗？如果只能让 DAW 处理，
                    // 应该动 Fader 上的参数让用户能看见"）：
                    // CC7（音量）/ CC10（声像）/ CC11（表情）由**宿主**应用（写进
                    // TrackOut 的增益/声像，轨道头旋钮也会跟着动，用户看得见）。
                    // 这三个不再发给插件 —— 否则插件若也响应 CC，就变成双重作用
                    //（宿主 +6dB 再叠插件 +6dB）。
                    // 其它 CC（1 调制 / 64 延音 / 74 滤波器…）宿主不知道语义，照旧发。
                    //==========================================================================
                    // （用户："有的插件如弦乐懂 CC，需要 CC，不能一律不发"）：
                    // 全部照发。会不会"双重作用"由宿主侧决定 —— `_track_host_cc_snapshot`
                    // 为 false（第三方插件）时宿主不再折算增益/声像，插件收到的是唯一一份。
                    juce::ignoreUnused (0);
                    const int cc_value = juce::jlimit (0, 127, (int) std::lround (value * 127.0));
                    const long long key = (long long) track_id * 1000 + curve.cc;
                    const auto last_it = _last_cc_sent.find (key);
                    if (last_it != _last_cc_sent.end() && last_it->second == cc_value)
                        continue;
                    _last_cc_sent[key] = cc_value;
                    push_event (juce::MidiMessage::controllerEvent (1, curve.cc, cc_value), 0);
                }
            }
        }

        // 回绕、布局变化、或**播放头被跳转**：强制停止所有正在发声的音符。
        // · 回绕：旧一段的音必须收掉，否则会挂在新一段上长鸣；
        // · 布局变化：音符可能被删/被移，旧的在响音符失去依据；
        // · ·跳转：NoteOff 只在走到"结束拍"时才发，往回跳会让音挂到原来的
        // 结束拍才收（用户报告的"跳转后 MIDI 音符没有正确结束"），并且跳过去那段
        // 本该响的音符因为在 "已在响" 列表里而被跳过、再也不响。这里统一清场，
        // 让新位置从干净状态重新调度 —— 与主流 DAW 的 seek = panic 语义一致。
        if (playhead_wrapped || layout_changed || flush_notes)
        {
            for (const auto& entry : active_notes)
                push_event (juce::MidiMessage::noteOff (entry.second % 100, entry.second / 100), 0);
            for (int key : one_shot_pitches)
                push_event (juce::MidiMessage::noteOff (1, key / 100000), 0);
            active_notes.clear();
            one_shot_pitches.clear();
            if (force_panic || playhead_wrapped || flush_notes)
                push_panic_all_channels();
        }
        else
        {
            // 音符被删除：发送 NoteOff 并清理，不影响其余正在播放的音符。
            for (auto it = active_notes.begin(); it != active_notes.end();)
            {
                bool still_exists = false;
                for (const auto& note : notes)
                {
                    if (note.note_id == it->first)
                    {
                        still_exists = true;
                        break;
                    }
                }

                if (still_exists)
                {
                    ++it;
                }
                else
                {
                    push_event (juce::MidiMessage::noteOff (it->second % 100, it->second / 100), 0);
                    mark_killed (it->second / 100);
                    it = active_notes.erase (it);
                }
            }

            // （用户："播放时删除/移动音符/片段可能导致音符不被正确停止"）：
            // 一次性触发的音高原来**不参与**"这个音符还在不在"的检查 —— 删掉鼓机格子后
            // 它会永远留在表里：既不收掉（长鸣），同音高也再也不会重新触发。
            for (auto it = one_shot_pitches.begin(); it != one_shot_pitches.end();)
            {
                bool still_exists = false;
                for (const auto& note : notes)
                {
                    if (note.one_shot && note.pitch * 100000 + note.note_id == *it)
                    {
                        still_exists = true;
                        break;
                    }
                }

                if (still_exists)
                {
                    ++it;
                }
                else
                {
                    push_event (juce::MidiMessage::noteOff (1, *it / 100000), 0);
                    mark_killed (*it / 100000);
                    it = one_shot_pitches.erase (it);
                }
            }
        }

        // 绝对拍 -> 块内采样偏移（回绕时位于卷绕段的音符要加上循环跨度）。
        // 注意：越界拍会被钳到 num_samples-1；NoteOn 的区间判定已在**拍**这一层
        // 用半开区间完成（见 block_end_off），这里的钳制只兜底 NoteOff。
        auto sample_offset = [&] (double beat) -> int
        {
            double offset_beats = beat - block_start_beat;
            if (playhead_wrapped && beat < block_start_beat)
                offset_beats += loop_span;
            return juce::jlimit (0, num_samples - 1,
                                 (int) std::round (offset_beats * samples_per_beat));
        };

        //==========================================================================
        // （MPE 数据）：把本片段导入的逐通道表情事件（弯音 / 通道压力 /
        // CC / 复音触后，含 MPE 配置 RPN）按拍、按原通道发给插件。
        // 不做编辑、不改语义：导入什么就播放什么。先于同拍 NoteOn 入队，
        // 保证第 0 拍的 MPE 区域配置先到插件。
        //==========================================================================
        {
            const auto mpe_it = _mpe_snapshots.find (track_id);
            if (mpe_it != _mpe_snapshots.end())
            {
                const double wrapped_end = block_end_beat < block_start_beat
                                               ? block_end_beat : block_start_beat;
                for (const auto& ev : mpe_it->second)
                {
                    const bool in_main = ev.beat >= block_start_beat - kBeatEpsilon
                                         && ev.beat < block_end_off - kBeatEpsilon;
                    const bool in_wrap = playhead_wrapped
                                         && ev.beat >= loop_start - kBeatEpsilon
                                         && ev.beat < wrapped_end - kBeatEpsilon;
                    if (in_main || in_wrap)
                        push_event (MakeMpeMidiMessage (ev), sample_offset (ev.beat));
                }
            }
        }

        //==========================================================================
        // 【·用户问题 1】同音高音符的"重叠 / 首尾相接"处理。
        // 旧实现的两个致命缺陷（用户听到的"首尾相接的音符静默无声"、
        // "三个音符挤在一起总有一个不响"）：
        // ① 它把"上一个音符的 NoteOff"钳到"下一个同音高 NoteOn 偏移 - 1"。
        // 首尾相接时两者的采样偏移常常**相等**（浮点取整相同），这个 NoteOff
        // 于是落到它自己那个音符的 NoteOn 同一采样上，而事件按插入顺序排序
        // 又把它排在 NoteOn 之后 —— 合成器刚起音就被关掉，听上去就是没声音。
        // ② 三个及以上同音高音符挤在一起时，多个 NoteOff 互相踩，结果不确定。
        // ③ 真正的重叠（A=[0,1)、B=[0.5,2)）没有合并语义，后一个起音会被前一个
        // 的收尾关掉。
        // 现在的语义（与主流 DAW 一致，对插件完全透明）：
        // · **每个音高同一时刻只有一条发声链**：迟到的同音高 NoteOn 重新触发该音，
        // 被接管的那个音符不再单独发 NoteOff，只有"最后一个接管者"结束时才收。
        // 于是重叠 = 连奏、首尾相接 = 一个连续音，绝不会互相抵消。
        // · 同一采样偏移上，**NoteOff 一定排在 NoteOn 之前**（第 1 遍先排完所有
        // NoteOff；需要时把 off 再往前退一格），紧贴音符因此不会被静音。
        // · 音符被删除导致的提前关断记在 killed_pitches 里，阻止同音高在本块复活。
        //==========================================================================

        // 音高 -> 该音高（已按焦点过滤）的音符引用，按开始拍排序；供查下一个起音。
        // （性能）：这张表**快照期就建好了**（_note_pitch_index）。
        // 旧实现在这里现建 std::map + 逐音高 stable_sort，每块每轨一次 ——
        // 音符一多就是音频线程上最贵的一段（用户感觉到的"跑起来有点卡"）。
        // 索引是全片段共用的，焦点模式的过滤放到使用处（看 clip_id）。
        static const std::map<int, std::vector<const NoteSnapshot*>> kEmptyPitchIndex;
        const auto pitch_index_it = _note_pitch_index.find (track_id);
        const auto& notes_by_pitch = pitch_index_it != _note_pitch_index.end()
                                         ? pitch_index_it->second
                                         : kEmptyPitchIndex;

        // ---- 第 1 遍：NoteOff（先关后开，保证同采样上 off 排在 on 之前）----
        // （性能）：同样是每块新建的 std::set，改用复用 vector。
        static thread_local std::vector<int> off_emitted;
        off_emitted.clear();
        for (auto it = active_notes.begin(); it != active_notes.end();)
        {
            const int note_id = it->first;
            // 值编码为 pitch*100 + channel。
            const int pitch = it->second / 100;
            const int end_channel = juce::jlimit (1, 16, it->second % 100);
            bool ended = false;
            double end_beat = 0.0;

            for (const auto& note : notes)
            {
                if (note.note_id != note_id)
                    continue;
                if (focus_clip_id > 0 && note.clip_id != focus_clip_id)
                    break;
                end_beat = note.start_beat + note.length_beats;
                ended = end_beat <= block_end_off + kBeatEpsilon;
                break;
            }

            if (! ended)
            {
                ++it;
                continue;
            }

            //==========================================================================
            // 【·用户问题 1 的关键修复】NoteOff 偏移的收紧必须是**有界的**。
            // 两个必须同时成立的不变量：
            // ① 同一采样偏移上，NoteOff 必须排在 NoteOn 之前 —— 否则首尾相接的
            // 同音高音符会在起音的同一个采样上被关掉（用户听到的"静默无声"）。
            // 保证手段：off 至少比"下一个同音高起音"早一步（next_on - 1）。
            // ② NoteOff 绝不能被提前太多 —— 否则音符被整块地掐掉（几十毫秒的
            // 断音，听感上就是"音符短了一截"）。
            // 历史教训：只做 ①（next_on - 1 再 jmin）→ 当"下一个同音高起音"的
            // 采样偏移远小于本音符真实结束偏移时（跨块 / 浮点取整 / 下一个音符在
            // 更早的位置），NoteOff 被提前将近一整块 = 可听断音；只做 ②（min 不舍
            // -1）→ 同采样接管时 off 与 on 撞在同一个采样上，又回到"后一个音符不响"。
            // 现在的做法：**先按 ① 收紧，再用 ② 兜底** ——
            // off = min(end_offset, max(next_on - 1, end_offset - kMaxEarlyOffSamples))
            // 提前量被硬限制在 kMaxEarlyOffSamples（≈1.3ms）内，两个不变量同时成立。
            //==========================================================================
            const int end_offset = sample_offset (end_beat);
            int off_offset = end_offset;
            const auto same_pitch_it = notes_by_pitch.find (pitch);
            if (same_pitch_it != notes_by_pitch.end())
            {
                for (const auto* other : same_pitch_it->second)
                {
                    // 索引跨片段共用：焦点模式下只认目标片段的音符（与旧实现等价）。
                    if (focus_clip_id > 0 && other->clip_id != focus_clip_id)
                        continue;
                    if (other->start_beat < end_beat - kBeatEpsilon)
                        continue;   // 只关心"结束拍之后（含同拍）"的下一个起音
                    if (other->start_beat >= block_end_off)
                        break;      // 不在本块内开始：与本次 NoteOff 无关
                    const int next_on_offset = sample_offset (other->start_beat);
                    const int clamped = juce::jmax (next_on_offset - 1,
                                                    end_offset - kMaxEarlyOffSamples);
                    off_offset = juce::jmin (end_offset, juce::jmax (0, clamped));
                    break;
                }
            }
            push_event (juce::MidiMessage::noteOff (end_channel, pitch), juce::jmax (0, off_offset));
            off_emitted.push_back (note_id);
            it = active_notes.erase (it);
        }

        // ---- 第 2 遍：NoteOn（半开区间；同音高已在响则接管重触发）----
        for (const auto& note : notes)
        {
            if (focus_clip_id > 0 && note.clip_id != focus_clip_id)
                continue;   // 焦点模式：非目标片段音符不播放
            if (active_notes.find (note.note_id) != active_notes.end())
                continue;   // 已经在响（例如长音符跨越多个块）

            // 本块判定区间（半开）：主段 [block_start, block_end_off)；
            // 回绕时另加**卷绕段** [loop_start, wrapped_end)。
            // 【·用户问题 10 的关键修复】卷绕段的上界不能用 block_end_beat。
            // AdvancePlayhead 的语义是"回绕后把块内剩余时间加回去"，即回绕发生在
            // 本块内部的某一刻，之后播放头从 loop_start 又往前走了一点。设回绕点
            // 为 wrap（恰好等于 loop_end）：
            // 主段   = [block_start, wrap)   -> 终点就是 block_end_off = loop_end
            // 卷绕段 = [loop_start, block_end_beat - (wrap - loop_start))
            // = [loop_start, block_start)      <-- 代入 wrap = loop_end 即得
            // 也就是"从循环头到本块起点"这一小段。
            // 旧代码把上界写成 block_end_beat，而它已经是"回绕后又走了小半块"的位置。
            // 循环较短时 block_end 会一直落在循环内部 —— 于是**整个循环的音符都被
            // 当成卷绕段又播了一遍**（用户听到的幽灵音符：循环里的音符每圈响两次）。
            bool starts_in_block = note.start_beat >= block_start_beat - kBeatEpsilon
                                   && note.start_beat < block_end_off - kBeatEpsilon;
            if (! starts_in_block && playhead_wrapped)
            {
                const double wrapped_end = block_end_beat < block_start_beat
                                               ? block_end_beat      // 回绕到起点之前
                                               : block_start_beat;   // 回绕后又走过块起点
                starts_in_block = note.start_beat >= loop_start - kBeatEpsilon
                                  && note.start_beat < wrapped_end - kBeatEpsilon;
            }
            if (! starts_in_block)
                continue;

            if (is_pitch_killed (note.pitch)
                && note.start_beat <= block_start_beat + kBeatEpsilon)
            {
                continue;   // 本块刚因删除而关掉这个音高：不要在同一块又打开
            }

            const int on_offset = sample_offset (note.start_beat);
            // 同音高、上一块就已在响且本块不结束的音符：它必须在这个采样之前收掉，
            // 否则两个同音高的音叠在一起（合成器只认一个，听上去是糊的）。
            for (auto it = active_notes.begin(); it != active_notes.end(); ++it)
            {
                if (it->second / 100 != note.pitch)
                    continue;
                if (std::find (off_emitted.begin(), off_emitted.end(), it->first) != off_emitted.end())
                    continue;   // 第 1 遍已经为它排过 NoteOff
                push_event (juce::MidiMessage::noteOff (it->second % 100, note.pitch),
                            juce::jmax (0, on_offset - 1));
                active_notes.erase (it);
                break;
            }

            //======================================================================
            // 修正（用户："钢琴窗里调整的应该是单个音符自身参数，
            // 而不是 CC 轨道参数；改完不刷新"）：
            // 之前为了避开"同拍叠音 CC 互相覆盖"，直接把 CC 停发了 ——
            // 结果声像 / 表情**完全不生效**，只能靠改别的参数触发一次重排才偶然听到。
            // 现在恢复发送，并让每个音符用它自己的 `channel`（快照构建期分配好）：
            // 同拍叠音各占一个通道 → CC 互不覆盖，逐音符参数真的逐音符生效。
            //======================================================================
            // （用户："对于单个音符，禁止通过修改 CC 的方式控制力度/声像"）：
            // 逐音符 CC10 / CC11 **全部取消** —— 声像与表情改由片段级 CC 曲线驱动，
            // 力度只走 NoteOn 的 velocity。音符一律通道 1，曲线也就必然生效。
            const int note_channel = juce::jlimit (1, 16, note.channel);
            //==========================================================================
            // （用户要求"表现力层"）：音符表情 -> MIDI CC。
            // 与 CC10 同一手法（都在 NoteOn 之前发，保证该音符用它自己的值）；
            // CC 号取自所属片段（默认 11 = Expression，可选 1 = 调制轮等）。
            // 只有值不是"满值"时才发：满值 = 不衰减，多发一条只是噪音。
            //==========================================================================
            // 修正（用户："力度应该调 MIDI 协议里单个音符的力度，禁止用 CC"）：
            // 表情不再发 CC11，直接折进 NoteOn 的 velocity —— 力度/表情都是逐音符的，
            // 一条 CC 都不发，改哪个音符只影响哪个音符。
            // 力度就是 NoteOn 的 velocity（不再乘 expression ——
            // 表情已经是 CC 曲线，乘进去等于两套语义叠加）。
            const float note_velocity = juce::jlimit (1.0f / 127.0f, 1.0f, note.velocity);
            push_event (juce::MidiMessage::noteOn (note_channel, note.pitch, note_velocity),
                        on_offset);
            // one-shot：只发 NoteOn，**不登记 active_notes**。
            // 这样调度器既不会在固定时值处发 NoteOff 截断采样，也不会在下一个
            // 同音高触发时补发 NoteOff；每圈循环都会重新触发一次完整音色。
            //==========================================================================
            // 修正（用户："midi 轨道的鼓机一个音不会自己终止"）：
            // one-shot 原来**不登记** active_notes，于是永远收不到 NoteOff ——
            // 采样器如果不会自然衰减就一直响。
            // 现在和普通音符一样登记，按**音符长度**发 NoteOff（采样器进入 release，
            // 不会被硬截断）；"一圈只触发一次"改由上面的
            // `active_notes.find(note_id)` 判断，回绕/停止时统一清场。
            //==========================================================================
            active_notes[note.note_id] = note.pitch * 100 + note.channel;
            if (! env_triggered || note.start_beat < env_trigger_beat)
            {
                env_triggered = true;
                env_trigger_beat = note.start_beat;
            }
        }
    }

    // 本块有音符开始：触发该轨道 env 一次（同时多个音符只触发一次）。
    // 触发状态由调用方（ScheduleMidiForBlock）在短锁内解析好并持有
    // shared_ptr，音频线程不再访问 MixEngine 的 env map（并发改写 = 崩溃）。
    if (env_triggered && env_trigger != nullptr)
        env_trigger->Trigger (env_trigger_beat);

    // 稳定排序后一次性返回（保证同拍 NoteOff -> NoteOn 次序）。
    // 测试钩子 _test_disable_midi_ordering_fix 可关闭该修正以验证回归测试有效。
    if (! _test_disable_midi_ordering_fix)
    {
        std::stable_sort (events.begin(), events.end(),
                          [] (const PendingMidiEvent& a, const PendingMidiEvent& b)
                          {
                              if (a.offset != b.offset)
                                  return a.offset < b.offset;
                              return a.order < b.order;
                          });
    }
    for (const auto& entry : events)
        result.addEvent (entry.message, entry.offset);
    return result;
}

void AudioEngine::ScheduleMidiForBlock (double block_start_beat, double block_end_beat,
                                        int num_samples, bool no_loop_wrap) noexcept
{
    // 音频线程不再触碰 ProjectModel / MixEngine 的 map。
    // 这里在**一次短锁**内把本块需要的一切（轨道 id、音符快照引用、env 触发状态
    // 的 shared_ptr、该轨是否"预期出声"）全部取出来，随后无锁构造并投递。
    //==========================================================================
    // （跳转挂音修复）：本块是否需要"先把在响音符全部收掉"。
    // 两个来源，任一成立就清：
    // ① **显式跳转**：消息线程在 SetPlayheadBeats 里置位（点标尺、循环区跳转、
    // Pattern/Segment 切换等）。exchange 取走，保证只清一次。
    // ② **隐式跳变**：本块起点明显不等于上一块终点（差得比"几个块跨度"还多）。
    // 这一条兜住"没走 SetPlayheadBeats 的跳转"（例如其它路径直接写播放头）。
    // 容差见 SeekDetectThreshold —— 取大一点，绝不因浮点漂移误杀音符。
    // 只在**播放中**才有意义：停止态本来就会把在响音符收掉（见 BuildTrackMidiForBlock
    // 的 `! playing` 分支）。所以这里照常算、照常更新基准，交给下游按 playing 分流。
    //==========================================================================
    const bool seek_requested = _playhead_seek_pending.exchange (false, std::memory_order_relaxed);
    const double prev_block_end = _last_block_end_beat.load (std::memory_order_relaxed);
    const bool discontinuous = prev_block_end < 0.0
                               || std::fabs (block_start_beat - prev_block_end)
                                      > SeekDetectThreshold (block_start_beat, block_end_beat);
    const bool flush_notes = seek_requested || discontinuous;
    // 首次（还没有上一块）不算"跳变"，也不打日志 —— 避免每次起播刷一行。
    if (flush_notes && num_samples > 0 && prev_block_end >= 0.0)
        MixLog::Log ("midi: playhead discontinuity -> flush sounding notes (seek="
                     + juce::String (seek_requested ? "yes" : "no")
                     + " prevEnd=" + juce::String (prev_block_end, 4)
                     + " start=" + juce::String (block_start_beat, 4) + ")");
    _last_block_end_beat.store (block_end_beat, std::memory_order_relaxed);
    const bool playing_now = _render_playing.load (std::memory_order_relaxed);
    const bool was_playing = _midi_last_playing.exchange (playing_now, std::memory_order_relaxed);
    const bool just_stopped = was_playing && ! playing_now;

    //==========================================================================
    // （性能）：原来这里每块都**新分配**三个 vector（轨道 id / env 触发器 /
    // 预期出声），等于把三次 malloc 塞进音频回调。改成线程局部复用 —— 内容语义
    // 完全不变（仍然在一次短锁内把本块需要的东西取出来，随后无锁投递）。
    //==========================================================================
    static thread_local std::vector<int> track_ids;
    static thread_local std::vector<std::shared_ptr<EnvTriggerState>> track_triggers;
    static thread_local std::vector<char> track_expected_sound;
    // 冻结轨不投递音符（乐器输出已经烘焙进冻结 WAV）。
    static thread_local std::shared_ptr<const std::set<int>> frozen_tracks;
    track_triggers.clear();
    track_expected_sound.clear();
    frozen_tracks.reset();
    {
        const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
        track_ids = _instrument_track_ids;
        frozen_tracks = _frozen_track_set;
        track_triggers.reserve (track_ids.size());
        track_expected_sound.reserve (track_ids.size());
        for (const int track_id : track_ids)
        {
            const auto it = _track_env_triggers.find (track_id);
            track_triggers.push_back (it != _track_env_triggers.end() ? it->second : nullptr);

            // （看门狗误伤修复）：同时取该轨是否"预期出声"。
            // 快照里没有的轨道（罕见：快照尚未覆盖）按 true 处理 —— 宁可让看门狗
            // 保持旧灵敏度，也不要把它变成"永远不报警"。
            const auto sound_it = _track_expected_sound_snapshot.find (track_id);
            track_expected_sound.push_back (
                sound_it != _track_expected_sound_snapshot.end() ? (char) sound_it->second : (char) 1);
        }
    }

    for (size_t i = 0; i < track_ids.size(); ++i)
    {
        const int track_id = track_ids[i];
        // 冻结轨：直接跳过（连 NoteOff 都不需要 —— 冻结后该轨的插件已被旁置，
        // 且 RebuildPlaybackSnapshot 时 _layout_version 已加，残留音符会被清场）。
        if (frozen_tracks != nullptr && frozen_tracks->count (track_id) != 0)
            continue;
        auto trigger = i < track_triggers.size() ? track_triggers[i] : nullptr;
        const auto midi = BuildTrackMidiForBlock (track_id, block_start_beat, block_end_beat,
                                                  num_samples, trigger.get(), flush_notes,
                                                  no_loop_wrap, just_stopped);
        if (! midi.isEmpty())
        {
            // 导出诊断：统计实际投递的事件数（见 _diag_midi_events_total 注释）。
            const juce::uint64 event_count = (juce::uint64) midi.getNumEvents();
            _diag_midi_events_total.fetch_add (event_count, std::memory_order_relaxed);
            // 只统计"预期出声轨"的事件 —— 静音看门狗的门控看这个计数器，
            // 否则静音轨/零音量轨放音符也会被当成"该响却没响"而反复触发自愈。
            if (i < track_expected_sound.size() && track_expected_sound[i])
                _diag_expected_sound_midi_events_total.fetch_add (event_count,
                                                                  std::memory_order_relaxed);
            _mix_engine.QueueTrackMidi (track_id, midi);
        }
    }
}

// 渲染前更新各轨 TrackAudioOut 的块上下文（本块起点拍 + 每拍采样数）。
// 实时回调与离线导出共用，保证两条路径的音符表情完全一致。
// （崩溃修复）：直接读**处理器指针缓存**（_track_out_processors），
// 音频线程不再做任何图查询。旧实现在音频线程调用
// MixEngine::GetTrackOutProcessor(node_id)，而 UI 线程增删轨道/重同步图会
// removeNode 并销毁处理器 —— 并发时音频线程拿到已删除的处理器 = 内存踩踏。
void AudioEngine::UpdateTrackBlockContext (double block_start_beat, double block_end_beat,
                                           int num_samples) noexcept
{
    if (num_samples <= 0)
        return;

    const double span_beats = block_end_beat - block_start_beat;
    if (! (span_beats > 0.0) || ! std::isfinite (span_beats))
        return;
    const double samples_per_beat = (double) num_samples / span_beats;
    if (! (samples_per_beat > 0.0) || ! std::isfinite (samples_per_beat))
        return;

    // （堆损坏修复）：读缓存与"写处理器"必须连贯，且写入要在图锁内。
    // 旧实现先把裸指针拷进临时 vector、**解锁之后**再逐个 SetBlockContext：
    // 若这中间消息线程删了轨道 / 重同步了图（会销毁处理器），音频线程就是在往
    // 已释放的内存里写 16 字节 —— 正是用户遇到的 HEAP CORRUPTION
    // （"wrote to memory after end of heap buffer"）。
    // 现在：短锁读缓存（_snapshot_lock）+ MixEngine 内部持 _graph_lock 写入，
    // 期间图不可变，处理器不可能被销毁。锁序 _snapshot_lock -> _graph_lock，
    // 与文档约定一致，不会死锁。顺带去掉音频线程里的一次 vector 分配。
    {
        const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);

        // 把 CC 曲线在**本块起点**的值算成 (gain, pan)，交给各轨的
        // TrackOut 处理器叠加（插件的 CC 响应不可靠，宿主侧兜一层才一定听得到）。
        // 复用成员表，音频线程不分配；没有曲线的轨道由 MixEngine 侧复位。
        _curve_mod_block.clear();
        for (const auto& entry : _cc_curve_snapshots)
        {
            // 第三方插件自己吃 CC，宿主不要再叠一层（否则双重作用）。
            const auto host_it = _track_host_cc_snapshot.find (entry.first);
            if (host_it != _track_host_cc_snapshot.end() && ! host_it->second)
                continue;
            float curve_gain = 1.0f;
            float curve_pan = 0.0f;
            bool any = false;
            for (const auto& curve : entry.second)
            {
                const double value = EvaluateCcCurve (curve.points, block_start_beat);
                if (value < 0.0)
                    continue;
                any = true;
                if (curve.cc == 10)
                    curve_pan = (float) juce::jlimit (-1.0, 1.0, value * 2.0 - 1.0);
                else if (curve.cc == 7 || curve.cc == 11)
                    curve_gain *= (float) juce::jlimit (0.0, 1.0, value);
            }
            if (any)
                _curve_mod_block[entry.first] = { curve_gain, curve_pan };
        }

        _mix_engine.ApplyBlockContextToCachedProcessors (block_start_beat, samples_per_beat,
                                                        _track_out_processors,
                                                        &_curve_mod_block);
    }
}

} // namespace august
