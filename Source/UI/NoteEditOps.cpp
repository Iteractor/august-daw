#include "NoteEditOps.h"

#include <cmath>

namespace august::NoteEdit
{

namespace {
// 拍比较容差：1/1920 拍（远小于任何网格，又能吸收浮点误差）。
constexpr double kBeatEpsilon = 1.0 / 1920.0;
} // namespace

//==============================================================================
double DeterministicNoise (int seed, int salt) noexcept
{
    // 整数哈希（xorshift 混入）-> [0,1) -> [-1,1)。
    // 纯函数：同样的 (seed, salt) 永远得到同一个值。
    juce::uint32 x = (juce::uint32) seed * 2654435761u + (juce::uint32) salt * 40503u + 0x9e3779b9u;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    const double unit = (double) (x & 0xffffffu) / (double) 0x1000000u;   // [0,1)
    return unit * 2.0 - 1.0;
}

//==============================================================================
QuantizeResult QuantizeNote (double start_beat, double length_beats, double unit,
                             double strength, bool quantize_lengths)
{
    QuantizeResult result;
    result.start_beat = juce::jmax (0.0, start_beat);
    result.length_beats = juce::jmax (kMinSegmentBeats, length_beats);
    if (! (unit > 0.0) || ! std::isfinite (unit))
        return result;

    const double clamped_strength = juce::jlimit (0.0, 1.0,
                                                  std::isfinite (strength) ? strength : 1.0);

    // 起点：吸附到最近的网格线，再按强度插值回原位。
    const double snapped_start = std::round (result.start_beat / unit) * unit;
    result.start_beat = juce::jmax (0.0, result.start_beat
                                             + (snapped_start - result.start_beat) * clamped_strength);

    if (quantize_lengths)
    {
        // 长度：至少一个网格单位，然后同样按强度插值。
        const double snapped_length = juce::jmax (unit,
                                                  std::round (result.length_beats / unit) * unit);
        result.length_beats = juce::jmax (kMinSegmentBeats,
                                          result.length_beats
                                              + (snapped_length - result.length_beats) * clamped_strength);
    }
    return result;
}

//==============================================================================
// 第 83 轮 B22：钢琴窗「切割」按钮直接复用本函数把跨网格线的音符切开
//（纯函数本身不动，只被新按钮多调用一次）。
std::vector<NoteSegment> SplitNoteAtGrid (double start_beat, double length_beats, double unit)
{
    const NoteSegment whole { juce::jmax (0.0, start_beat),
                              juce::jmax (kMinSegmentBeats, length_beats) };
    if (! (unit > 0.0) || ! std::isfinite (unit))
        return { whole };

    const double note_end = whole.start_beat + whole.length_beats;
    // 第一条网格线的位置（严格大于起点）。
    const double first_grid = std::floor (whole.start_beat / unit + kBeatEpsilon) * unit + unit;

    std::vector<NoteSegment> parts;
    double cursor = whole.start_beat;
    for (double grid = first_grid; grid < note_end - kBeatEpsilon; grid += unit)
    {
        if (grid <= cursor + kBeatEpsilon)
            continue;
        // 太短的碎片不值得单列，并进前一段（避免鼠标快移时产生大量 1e-6 长度的音符）。
        if (grid - cursor < kMinSegmentBeats)
            continue;
        parts.push_back ({ cursor, grid - cursor });
        cursor = grid;
    }

    if (parts.empty())
        return { whole };

    if (note_end - cursor >= kMinSegmentBeats)
        parts.push_back ({ cursor, note_end - cursor });
    else
        parts.back().length_beats = note_end - parts.back().start_beat;   // 尾巴并进最后一段

    return parts;
}

std::vector<NoteSegment> SplitNoteAtBeat (double start_beat, double length_beats, double cut_beat)
{
    const NoteSegment whole { juce::jmax (0.0, start_beat),
                              juce::jmax (kMinSegmentBeats, length_beats) };
    const double note_end = whole.start_beat + whole.length_beats;

    // 切点必须在音符内部，且两侧都不能是"太短的碎片"。
    if (cut_beat <= whole.start_beat + kMinSegmentBeats
        || cut_beat >= note_end - kMinSegmentBeats)
    {
        return { whole };
    }

    return { { whole.start_beat, cut_beat - whole.start_beat },
             { cut_beat, note_end - cut_beat } };
}

//==============================================================================
HumanizeResult HumanizeNote (int note_id, double start_beat, double length_beats,
                             double velocity, double timing_beats, double velocity_delta,
                             double strength, double prev_end_beat, double next_start_beat)
{
    HumanizeResult result;
    result.start_beat = juce::jmax (0.0, start_beat);
    result.length_beats = juce::jmax (kMinSegmentBeats, length_beats);
    result.velocity = juce::jlimit (0.0, 1.0, velocity);

    const double clamped_strength = juce::jlimit (0.0, 1.0,
                                                  std::isfinite (strength) ? strength : 1.0);
    if (clamped_strength <= 0.0)
        return result;

    const double base_start = result.start_beat;
    const double end_beat = base_start + result.length_beats;

    // 两个独立的"伪随机"通道：0 = 时间，1 = 力度（同一音符的两个通道互不相关）。
    const double safe_timing = std::isfinite (timing_beats) ? timing_beats : 0.0;
    const double safe_velocity = std::isfinite (velocity_delta) ? velocity_delta : 0.0;
    double timing = DeterministicNoise (note_id, 0) * safe_timing * 0.5 * clamped_strength;
    const double vel = DeterministicNoise (note_id, 1) * safe_velocity * 0.5 * clamped_strength;

    //==========================================================================
    // 【第 20 轮·用户问题 2】时间抖动必须被同音高邻居夹住——人性化不允许
    // 制造重叠（重叠的同音高音符在合成器里只有一个能发声，听起来就是丢音）。
    //
    // 允许的起点区间：
    //   下界 = 前一个同音高音符的结束拍（不能提前压到它上面）
    //   上界 = 后一个同音高音符的开始拍 - 本音符长度（不能延后压到它上面）
    // 区间为空（相邻音符已经首尾相接且没有空隙）时放弃时间抖动，
    // 只保留力度抖动——并置 timing_clamped 让 UI 能如实说明。
    //==========================================================================
    const double safe_prev_end = std::isfinite (prev_end_beat) ? prev_end_beat : -1.0e18;
    const double safe_next_start = std::isfinite (next_start_beat) ? next_start_beat : 1.0e18;
    const double lower = juce::jmax (0.0, safe_prev_end);
    const double upper = safe_next_start - result.length_beats;
    if (upper >= lower - kBeatEpsilon)
    {
        const double moved = juce::jlimit (lower, juce::jmax (lower, upper), base_start + timing);
        result.timing_clamped = std::fabs (moved - (base_start + timing)) > kBeatEpsilon;
        result.start_beat = moved;
    }
    else
    {
        // 邻居之间没有可抖动空间：保持原位（宁可不动，也不制造重叠）。
        result.timing_clamped = true;
        result.start_beat = base_start;
    }

    // 长度不变（时长抖动不在此实现）；起点被夹后音符仍然完整。
    result.length_beats = juce::jmax (kMinSegmentBeats, end_beat - result.start_beat);
    result.velocity = juce::jlimit (0.0, 1.0, result.velocity + vel);
    return result;
}

//==============================================================================
// 第 84 轮（用户 9）：结构化人性化。只借鉴公开研究结论，代码自写。
//==============================================================================
HumanizeResult HumanizeNoteExpressive (int note_id, double start_beat, double length_beats,
                                       double velocity, int pitch,
                                       const HumanizeParams& params, double strength,
                                       const HumanizeContext& context,
                                       double prev_end_beat, double next_start_beat)
{
    HumanizeResult result;
    result.start_beat = juce::jmax (0.0, start_beat);
    result.length_beats = juce::jmax (kMinSegmentBeats, length_beats);
    result.velocity = juce::jlimit (0.0, 1.0, velocity);

    const double s = juce::jlimit (0.0, 1.0, std::isfinite (strength) ? strength : 1.0);
    if (s <= 0.0)
        return result;

    const double base_start = result.start_beat;
    const double end_beat = base_start + result.length_beats;
    const double bpb = juce::jmax (1.0, context.beats_per_bar);
    const double bar_pos = std::fmod (juce::jmax (0.0, base_start), bpb);
    const bool on_beat = std::fabs (bar_pos - std::round (bar_pos)) < 1.0e-6;

    //--------------------------------------------------------------------------
    // 1) 时间：噪声 + 拍位偏置 + 和弦扫弦
    //--------------------------------------------------------------------------
    const double safe_timing = std::isfinite (params.timing_beats) ? params.timing_beats : 0.0;
    double timing = DeterministicNoise (note_id, 0) * safe_timing * 0.5 * s;

    // 研究结论：on-beat 略晚、off-beat 略早（"推进感"的来源，纯随机做不出来）。
    if (params.offbeat_early && safe_timing > 0.0)
        timing += (on_beat ? 0.18 : -0.12) * safe_timing * s;

    // 和弦扫弦：同一开始拍上按音高排序，第 i 个延迟 i * strum。
    // direction 1 = 低音先（上行扫弦），2 = 高音先（下行扫弦），0 = 随机（不成扫弦）。
    if (params.strum_beats > 0.0 && context.chord_count > 1 && params.direction != 0)
    {
        const int idx = juce::jlimit (0, context.chord_count - 1, context.chord_index);
        const double sign = (params.direction == 2) ? -1.0 : 1.0;
        timing += sign * (double) idx * params.strum_beats * s;
    }

    // 与"不制造重叠"的旧保护合并（同音高邻居夹紧）。
    const double safe_prev_end = std::isfinite (prev_end_beat) ? prev_end_beat : -1.0e18;
    const double safe_next_start = std::isfinite (next_start_beat) ? next_start_beat : 1.0e18;
    const double lower = juce::jmax (0.0, safe_prev_end);
    const double upper = safe_next_start - result.length_beats;
    if (upper >= lower - kBeatEpsilon)
    {
        const double wanted = base_start + timing;
        const double moved = juce::jlimit (lower, juce::jmax (lower, upper), wanted);
        result.timing_clamped = std::fabs (moved - wanted) > kBeatEpsilon;
        result.start_beat = moved;
    }
    else
    {
        result.timing_clamped = true;
        result.start_beat = base_start;
    }

    //--------------------------------------------------------------------------
    // 2) 力度：噪声 + 拍位重音 + 音高轮廓
    //--------------------------------------------------------------------------
    double dv = DeterministicNoise (note_id, 1) * params.velocity_amount * 0.45 * s;

    if (params.accent_by_beat && params.velocity_amount > 0.0)
    {
        const double rel = bar_pos / bpb;                 // 0..1
        if (rel < 1.0e-6)
            dv += 0.35 * params.velocity_amount * s;       // 小节第一拍
        else if (std::fabs (rel - 0.5) < 1.0e-6)
            dv += 0.18 * params.velocity_amount * s;       // 次强拍
        else
            dv -= 0.08 * params.velocity_amount * s;
    }

    if (params.shape_by_pitch && params.velocity_amount > 0.0)
    {
        // 高音略轻、低音略重（每八度 0.06，最多 ±0.12）。
        const double octaves = juce::jlimit (-2.0, 2.0,
                                             ((double) pitch - context.pitch_center) / 12.0);
        dv -= octaves * 0.06 * params.velocity_amount * s;
    }

    result.velocity = juce::jlimit (0.05, 1.0, result.velocity + dv);

    // 长度：力度大的音符稍微长一点（articulation 随力度的最小实现）。
    const double vel_ratio = (result.velocity - 0.5) * 0.08 * s;
    result.length_beats = juce::jmax (kMinSegmentBeats,
                                      end_beat - result.start_beat + vel_ratio * result.length_beats);
    return result;
}

} // namespace august::NoteEdit
