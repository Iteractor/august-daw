#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

//==============================================================================
// 第 51 轮（补齐 DAW 差距 · **Tap Tempo**）：点几下就能把工程速度敲出来。
//
// 刻意写成**纯逻辑**（不碰 UI、不碰模型）：主流 DAW 都有这个按钮，而它的算法
// （间隔平均、超时重置、边界钳制）最容易在边界上出错 —— 抽成纯函数才能在回归里
// 确定性地钉住，而不是"手点几下感觉差不多"。
//
// 头文件内联实现：不新增编译单元，测试直接 include 就能用。
//==============================================================================
namespace august::TapTempo {

// 参与平均的最多点击次数（用最近这些次）。
inline constexpr int kMaxTaps = 8;
// 超过这么久没点 -> 认为要重新开始（避免把上一轮的速度混进来）。
inline constexpr double kResetGapMs = 3000.0;
// 换算出的 BPM 允许范围（与工程 BPM 的可设范围一致）。
inline constexpr double kMinBpm = 20.0;
inline constexpr double kMaxBpm = 999.0;

// 把（按时间升序的）点击时间戳换算成 BPM。不足 2 次、或间隔无效时返回 0。
inline double ComputeBpm (const std::vector<double>& tap_times_ms)
{
    if (tap_times_ms.size() < 2)
        return 0.0;

    // 只用最近 kMaxTaps 次点击（更贴近"现在的手速"）。
    const int count = std::min<int> ((int) tap_times_ms.size(), kMaxTaps);
    const int first = (int) tap_times_ms.size() - count;

    double sum = 0.0;
    int intervals = 0;
    for (int i = first + 1; i < (int) tap_times_ms.size(); ++i)
    {
        const double dt = tap_times_ms[(size_t) i] - tap_times_ms[(size_t) i - 1];
        if (dt <= 1.0)          // 抖动/双击：不算（否则会被当成极快速度）
            continue;
        sum += dt;
        ++intervals;
    }
    if (intervals <= 0 || sum <= 0.0)
        return 0.0;

    const double avg_ms = sum / (double) intervals;
    const double bpm = 60000.0 / avg_ms;
    if (! std::isfinite (bpm) || bpm < kMinBpm || bpm > kMaxBpm)
        return 0.0;
    return bpm;
}

// 带状态的点击收集器（UI 用；逻辑同样是纯的，便于回归）。
class Collector
{
public:
    // 记录一次点击（now_ms 用单调时钟的毫秒）。返回换算出的 BPM，无效时返回 0。
    double Tap (double now_ms)
    {
        if (! _times.empty() && now_ms - _times.back() > kResetGapMs)
            _times.clear();          // 隔太久：重新开始数
        _times.push_back (now_ms);
        while ((int) _times.size() > kMaxTaps)
            _times.erase (_times.begin());
        return ComputeBpm (_times);
    }

    void Reset() noexcept { _times.clear(); }
    int GetTapCount() const noexcept { return (int) _times.size(); }

private:
    std::vector<double> _times;
};

} // namespace august::TapTempo
