#pragma once

//==============================================================================
// 第 141 轮（用户："让 BPM 和拍号的更改用在时间轴上标记的方法"）：
// 速度/拍号地图 —— 时间轴上的一组标记，每个标记从它的拍位置开始生效，
// 直到下一个标记。
//
// 设计约束（必须遵守，否则整套播放会错位）：
//   · 头文件只依赖标准库：模型、音频引擎（音频线程）、时间线绘制共用同一份算法，
//     不允许各写一份"看起来差不多"的小节换算 —— 那正是网格与音符对不齐的来源。
//   · 所有函数 O(标记数)，标记数是用户手动放的（个位数），可以随便扫。
//   · points 必须非空、按 beat 升序、points[0].beat == 0。
//==============================================================================

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <vector>

namespace august
{

struct TempoPoint
{
    double beat = 0.0;    // 从哪一拍开始生效（绝对拍）
    double bpm = 120.0;   // 每分钟四分音符数（与全局 BPM 同一语义）
    int num = 4;          // 拍号分子
    int den = 4;          // 拍号分母
};

struct BarInfo
{
    double start = 0.0;   // 小节起点（绝对拍）
    double length = 4.0;  // 小节长度（拍）
    int index = 0;        // 第几小节（0 起）
};

struct TempoMap
{
    std::vector<TempoPoint> points;

    static constexpr double kEps = 1.0e-6;

    //--------------------------------------------------------------------------
    static double ClampBpm (double bpm) noexcept
    {
        return std::isfinite (bpm) ? std::min (999.0, std::max (1.0, bpm)) : 120.0;
    }

    // 第 175 轮（用户："拍号分子要直接输入，最高要支持127"）：上限 16 → 127。
    static int ClampNum (int num) noexcept { return std::min (127, std::max (1, num)); }
    static int ClampDen (int den) noexcept
    {
        switch (den)
        {
            case 2: case 4: case 8: case 16: return den;
            default: return 4;
        }
    }

    // 一小节有多少拍。全工程以四分音符为 1 拍，所以 6/8 = 3 拍、3/4 = 3 拍。
    static double BeatsPerBar (const TempoPoint& p) noexcept
    {
        const double d = (double) ClampDen (p.den);
        return std::max (1.0e-3, 4.0 * (double) ClampNum (p.num) / d);
    }

    //--------------------------------------------------------------------------
    // 排序 / 去重 / 补 0 点 / 夹值。构造后、发布前都必须调用。
    void Normalise()
    {
        for (auto& p : points)
        {
            p.bpm = ClampBpm (p.bpm);
            p.num = ClampNum (p.num);
            p.den = ClampDen (p.den);
            if (! std::isfinite (p.beat))
                p.beat = 0.0;
            p.beat = std::max (0.0, p.beat);
        }

        std::stable_sort (points.begin(), points.end(),
                          [] (const TempoPoint& a, const TempoPoint& b)
                          { return a.beat < b.beat - kEps; });

        if (points.empty())
            points.push_back (TempoPoint {});

        // 0 拍必须有点（否则倍率/拍号在开头是未定义的）。
        if (points.front().beat > kEps)
            points.insert (points.begin(), points.front());
        points.front().beat = 0.0;

        // 同一拍上的重复标记只留最后一个（后写的覆盖先写的）。
        std::vector<TempoPoint> deduped;
        deduped.reserve (points.size());
        for (const auto& p : points)
        {
            if (! deduped.empty() && std::fabs (p.beat - deduped.back().beat) <= kEps)
                deduped.back() = p;
            else
                deduped.push_back (p);
        }
        points.swap (deduped);
    }

    bool Empty() const noexcept { return points.size() <= 1; }

    // 下标：最后一个 beat <= 给定拍的点（points[0] 兜底）。
    std::size_t IndexAt (double beat) const noexcept
    {
        if (points.size() <= 1)
            return 0;
        std::size_t lo = 0, hi = points.size() - 1;
        while (lo < hi)
        {
            const std::size_t mid = (lo + hi + 1) / 2;
            if (points[mid].beat <= beat + kEps)
                lo = mid;
            else
                hi = mid - 1;
        }
        return lo;
    }

    const TempoPoint& At (double beat) const noexcept
    {
        return points[IndexAt (beat)];
    }

    double BpmAt (double beat) const noexcept { return ClampBpm (At (beat).bpm); }

    double BeatsPerBarAt (double beat) const noexcept { return BeatsPerBar (At (beat)); }

    //--------------------------------------------------------------------------
    // 拍号段：只有 num/den 真的变了才算"新的一小节从这里开始"，纯变速标记
    // 不会把小节线打断（否则速度标记放在小节中间时整条网格会错位）。
    bool IsMeterChange (std::size_t index) const noexcept
    {
        if (index == 0)
            return true;
        const auto& a = points[index - 1];
        const auto& b = points[index];
        return a.num != b.num || a.den != b.den;
    }

    // 小节号 = 前面所有完整小节数 + 本段内偏移。
    BarInfo BarAt (double beat) const noexcept
    {
        if (beat < 0.0 || ! std::isfinite (beat))
            beat = 0.0;

        int index = 0;
        double seg_start = points[0].beat;
        double bpb = BeatsPerBar (points[0]);

        for (std::size_t i = 1; i < points.size(); ++i)
        {
            const auto& p = points[i];
            if (p.beat > beat + kEps)
                break;
            if (! IsMeterChange (i))
                continue;

            index += BarsBetween (seg_start, p.beat, bpb);
            seg_start = p.beat;
            bpb = BeatsPerBar (p);
        }

        const long long k = (long long) std::floor ((beat - seg_start) / bpb + 1.0e-9);
        BarInfo info;
        info.start = seg_start + (double) k * bpb;
        info.length = bpb;
        info.index = index + (int) std::max (0LL, k);
        return info;
    }

    // 下一小节（跨拍号变化时长度会自动换成新拍号的长度）。
    BarInfo NextBar (const BarInfo& bar) const noexcept { return BarAt (bar.start + bar.length); }

    // 严格位于 beat 之后的下一个小节起点（beat 正好在小节线上就返回下一条）。
    double NextBarStartAfter (double beat) const noexcept
    {
        const auto bar = BarAt (beat);
        const double next = bar.start + bar.length;
        return next > beat + kEps ? next : BarAt (next + kEps).start;
    }

    // 小于等于 beat 的最近一条小节线。
    double BarStartAtOrBefore (double beat) const noexcept { return BarAt (beat).start; }

    // beat 是否正好落在小节线上（钢琴窗标尺/网格用它取代 "beat % beats_per_bar"：
    // 拍号中途变化之后，等距取模会把小节线画错位置）。
    bool IsBarStart (double beat) const noexcept
    {
        return std::abs (BarAt (beat).start - beat) <= kEps;
    }

    // 当前拍号段从哪一拍开始（节拍器重音用它算小节号，跨拍号变化不会错位）。
    double MeterOriginAt (double beat) const noexcept
    {
        double origin = points[0].beat;
        for (std::size_t i = 1; i < points.size(); ++i)
        {
            if (points[i].beat > beat + kEps)
                break;
            if (IsMeterChange (i))
                origin = points[i].beat;
        }
        return origin;
    }

    //--------------------------------------------------------------------------
    // 拍 -> 秒（按段积分）。宿主播放头的时间戳用它，避免"用当前 BPM 一路乘"。
    double SecondsAt (double beat) const noexcept
    {
        if (! (beat > 0.0))
            return 0.0;

        double seconds = 0.0;
        for (std::size_t i = 0; i < points.size(); ++i)
        {
            const double seg_start = points[i].beat;
            if (seg_start >= beat)
                break;
            const double seg_end = (i + 1 < points.size()) ? points[i + 1].beat : beat;
            const double end = std::min (seg_end, beat);
            if (end > seg_start)
                seconds += (end - seg_start) * 60.0 / ClampBpm (points[i].bpm);
        }
        return seconds;
    }

    //--------------------------------------------------------------------------
    // 秒 -> 拍（SecondsAt 的反函数）。第 142 轮：时间轴横轴改成**真实时间**之后，
    // 鼠标 x → 拍、滚动条 → 拍、绘制循环上限，全部要走它。
    // 单调、分段线性，跨速度标记处连续，不会因为"用某个 BPM 除一下"而整体偏移。
    double BeatAtSeconds (double seconds) const noexcept
    {
        if (! (seconds > 0.0) || ! std::isfinite (seconds))
            return 0.0;

        double acc = 0.0;
        for (std::size_t i = 0; i < points.size(); ++i)
        {
            const double sec_per_beat = 60.0 / ClampBpm (points[i].bpm);
            if (! (sec_per_beat > 0.0))
                return points[i].beat;

            const double seg_start = points[i].beat;
            const double seg_end = (i + 1 < points.size())
                                       ? points[i + 1].beat
                                       : std::numeric_limits<double>::infinity();
            const double seg_seconds = (seg_end - seg_start) * sec_per_beat;

            // 落点在这一段里（含最后一段的无穷长）。
            if (! std::isfinite (seg_seconds) || acc + seg_seconds > seconds)
            {
                const double beat = seg_start + (seconds - acc) / sec_per_beat;
                return std::isfinite (beat) ? std::max (0.0, beat) : seg_start;
            }
            acc += seg_seconds;
        }
        return points.empty() ? 0.0 : points.back().beat;
    }

    //--------------------------------------------------------------------------
    // 拍推进 num_samples 个采样（按段积分）。实时回调用它推进播放头；
    // 导出用同一份，保证"导出的位置 = 实时听到的位置"。
    double BeatAfterSamples (double start_beat, long long num_samples,
                             double sample_rate) const noexcept
    {
        if (! (sample_rate > 0.0) || num_samples <= 0
            || ! std::isfinite (start_beat))
            return start_beat;

        double beat = std::max (0.0, start_beat);
        double samples_left = (double) num_samples;

        for (std::size_t guard = 0; guard < points.size() + 64 && samples_left > 0.0; ++guard)
        {
            const std::size_t idx = IndexAt (beat);
            const double bpm = ClampBpm (points[idx].bpm);
            const double samples_per_beat = sample_rate * 60.0 / bpm;
            if (! (samples_per_beat > 0.0))
                break;

            const double seg_end = (idx + 1 < points.size())
                                       ? points[idx + 1].beat
                                       : std::numeric_limits<double>::infinity();
            const double beats_to_end = seg_end - beat;
            const double samples_to_end = beats_to_end * samples_per_beat;

            if (samples_to_end >= samples_left || ! std::isfinite (samples_to_end))
            {
                beat += samples_left / samples_per_beat;
                samples_left = 0.0;
            }
            else
            {
                beat = seg_end;
                samples_left -= std::max (0.0, samples_to_end);
            }
        }

        return std::isfinite (beat) ? beat : start_beat;
    }

    // 有多少个完整小节落在 [from, to) 里（拍号切换时用它累计小节号）。
    static int BarsBetween (double from, double to, double bpb) noexcept
    {
        if (! (bpb > 0.0) || to <= from + kEps)
            return 0;
        // 拍号变化点理应落在小节线上；万一不是（旧工程/手改），四舍五入
        // 保证小节号连续，不出现"跳过 3 个小节"的读数。
        return std::max (0, (int) std::lround ((to - from) / bpb));
    }
};

//==============================================================================
// 第 157 轮：有效 BPM 曲线（拍 ↔ 秒的唯一权威）。
//
// TempoMap 只描述"速度标记 + 拍号"，BPM 自动化在第 150 轮定稿后由
// ProjectModel::GetEffectiveBpmAt 决定。旧代码的时间轴直接用 TempoMap::SecondsAt
// 积分标记 BPM → Auto 一变速，画面小节线/音频片段位置就跟播放头对不上。
//
// TempoCurve 把 GetEffectiveBpmAt 在消息线程采样成一条分段线性曲线，
// 并预计算累计秒前缀和：
//   · 拍 → 秒：二分 + 线性插值（O(log n)）；
//   · 秒 → 拍：同样二分反解；
//   · 快照可以整体拷进渲染状态，音频线程只读、零分配。
// 采样步长 0.125 拍，另外把自动化控制点/速度标记的拍位也塞进采样点，
// 保证曲线拐点不会被网格抹掉。
//==============================================================================
struct TempoCurve
{
    struct Point
    {
        double beat = 0.0;
        double bpm = 120.0;
    };

    std::vector<Point> points;
    std::vector<double> cum;      // cum[i] = 0 拍到 points[i].beat 的秒数
    // 第 158 轮：每次 Build 自增。UI 的网格缓存靠它判失效 ——
    // 秒轴的拍线位置只由积分曲线决定，BPM 自动化一改，标记表可能一点没变，
    // 光比对 tempo_map.points 会漏掉重建（"秒轴节拍线不实时"）。
    int revision = 0;

    void Build (double max_beat, double step,
                const std::function<double (double)>& bpm_at,
                const std::vector<double>& extra_beats = {})
    {
        ++revision;
        points.clear();
        cum.clear();
        const double limit = std::max (1.0, max_beat);

        std::vector<double> beats;
        beats.reserve ((std::size_t) (limit / step) + extra_beats.size() + 2);
        for (double b = 0.0; b <= limit + step * 0.5; b += step)
            beats.push_back (std::max (0.0, b));
        for (double b : extra_beats)
            if (b > 0.0 && b < limit)
                beats.push_back (b);
        std::sort (beats.begin(), beats.end());
        beats.erase (std::unique (beats.begin(), beats.end(),
                                  [] (double a, double b) { return std::fabs (a - b) <= 1.0e-6; }),
                     beats.end());

        points.reserve (beats.size());
        cum.reserve (beats.size());
        double seconds = 0.0;
        double prev_beat = 0.0;
        double prev_bpm = TempoMap::ClampBpm (bpm_at (0.0));
        for (std::size_t i = 0; i < beats.size(); ++i)
        {
            const double b = beats[i];
            const double bpm = TempoMap::ClampBpm (bpm_at (b));
            if (i > 0)
            {
                const double db = std::max (0.0, b - prev_beat);
                // 分段线性 BPM 的精确积分本来是 log；这里用梯形，步长 1/8 拍
                // 误差远小于音频采样精度，且音频线程只做一次乘加。
                seconds += db * 60.0 / std::max (1.0, 0.5 * (prev_bpm + bpm));
            }
            points.push_back ({ b, bpm });
            cum.push_back (seconds);
            prev_beat = b;
            prev_bpm = bpm;
        }
    }

    bool Empty() const noexcept { return points.size() < 2; }

    double SecondsAt (double beat) const noexcept
    {
        if (beat <= 0.0 || points.empty())
            return 0.0;
        const std::size_t last = points.size() - 1;
        if (beat >= points[last].beat)
        {
            const double bpm = std::max (1.0, points[last].bpm);
            return cum[last] + (beat - points[last].beat) * 60.0 / bpm;
        }
        std::size_t lo = 0, hi = last;
        while (lo + 1 < hi)
        {
            const std::size_t mid = (lo + hi) / 2;
            if (points[mid].beat <= beat) lo = mid; else hi = mid;
        }
        const double b0 = points[lo].beat, b1 = points[hi].beat;
        const double span = std::max (1.0e-9, b1 - b0);
        const double f = std::min (1.0, std::max (0.0, (beat - b0) / span));
        return cum[lo] + (cum[hi] - cum[lo]) * f;
    }

    double BeatAtSeconds (double seconds) const noexcept
    {
        if (! (seconds > 0.0) || points.empty())
            return 0.0;
        const std::size_t last = points.size() - 1;
        if (seconds >= cum[last])
        {
            const double bpm = std::max (1.0, points[last].bpm);
            return points[last].beat + (seconds - cum[last]) * bpm / 60.0;
        }
        std::size_t lo = 0, hi = last;
        while (lo + 1 < hi)
        {
            const std::size_t mid = (lo + hi) / 2;
            if (cum[mid] <= seconds) lo = mid; else hi = mid;
        }
        const double span = std::max (1.0e-9, cum[hi] - cum[lo]);
        const double f = std::min (1.0, std::max (0.0, (seconds - cum[lo]) / span));
        return points[lo].beat + (points[hi].beat - points[lo].beat) * f;
    }
};

} // namespace august
