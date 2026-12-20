#pragma once

#include <JuceHeader.h>
#include <vector>
#include <cmath>

namespace august {

//==============================================================================
// 拖拽路径插值（第 18 轮）。
//
// 背景：用户要求把"自动化曲线右键扫掠删除"里用的沿路径逐格补点思路，
// 推广到**所有"拖动 = 画一条值曲线"的操作**上：
//   · 自动化曲线窗口：按住左键拖动画关键点
//   · 钢琴窗力度条 / 声像条：按住拖动调音符力度/声像
//
// 为什么必须补中间格：鼠标移动是**离散事件**。快速拖动时一次 mouseDrag 可能
// 跨越好几条网格线，如果只在事件落点取值，中间的格子会被整段跳过——
// 画出来的曲线是断续的"点"，而不是用户以为的连续曲线。
// 旧实现（自动化窗口）只在落点生成关键点，所以快速画线会漏格。
//
// 做法：在上一次落点与本次落点之间按网格步长**逐格**求值。
// 插值方式与自动化曲线的 Step/Linear 语义保持一致：
//   kStep   —— 阶梯：每一格用**该格起点**的值（画出来是直角台阶）
//   kLinear —— 线性：按格内相对位置线性过渡（画出来是斜坡）
// ===============================================================================
namespace PathFill
{
enum class Mode
{
    kStep = 0,     // 阶梯（保持到下一格）
    kLinear = 1    // 线性过渡
};

struct BeatValue
{
    double beat = 0.0;
    double value = 0.0;
};

// 计算"从上一个落点走到本次落点"之间需要补的格子。
//
// 参数：
//   last_beat / last_value : 上一次落点（起点）
//   beat / value           : 本次落点（终点）
//   grid                   : 网格步长（拍，> 0）
//   mode                   : 插值方式
//   max_steps              : 安全上限（防止极端拖动一次生成几万个点）
//
// 返回：按拍升序排列的中间格（**不含**起点，**含**终点所在格）。
//   起点本身已由调用方在按下/上一次调用时处理过，避免重复写入。
//
// 注意：跨格数量按 |Δ拍|/grid 取上整，保证最后一格一定包含终点所在的格，
// 不会因为余数把终点漏掉。
inline std::vector<BeatValue> Walk (double last_beat, double last_value,
                                    double beat, double value,
                                    double grid, Mode mode, int max_steps = 2048)
{
    std::vector<BeatValue> out;
    if (! (grid > 0.0) || ! std::isfinite (grid))
        return out;
    if (! std::isfinite (last_beat) || ! std::isfinite (beat))
        return out;

    const double delta = beat - last_beat;
    if (std::fabs (delta) < 1.0e-12)
        return out;   // 没跨格：终点与起点同一格，无需补点

    const int full_steps = (int) juce::jmin<double> ((double) juce::jmax (1, max_steps),
                                                    std::ceil (std::fabs (delta) / grid));
    const int steps = juce::jlimit (1, juce::jmax (1, max_steps), full_steps);
    // 被 max_steps 截断时，中间格按"截断后的步数"等分（保证最后一格仍落在终点），
    // 而不是按真实格数等分（那样最后一格会落在路径中间、丢掉终点）。
    const bool clamped = full_steps > steps;

    // 先算出需要补点的"格边界拍"序列，再逐格求值。
    // 方向可能向左（负数），所以按符号走。
    for (int i = 1; i <= steps; ++i)
    {
        const double t = (double) i / (double) steps;
        const bool is_last = (i == steps);

        // 未被截断时把拍量化到网格（避免浮点尾差让拍值永远吸不上网格线）；
        // 被截断时直接取路径上的等分点，但**最后一格必须是精确终点**。
        double at_beat = last_beat + delta * t;
        if (! clamped)
            at_beat = std::round (at_beat / grid) * grid;
        if (is_last)
            at_beat = beat;   // 终点永远精确落在光标处

        // 阶梯：值取"这一格的起点"的值（即上一个已确认的格值），
        // 到终点那一格才用新值 —— 这正是 Step 的保持语义。
        double at_value = 0.0;
        if (mode == Mode::kStep)
        {
            at_value = is_last ? value : last_value;
        }
        else
        {
            at_value = last_value + (value - last_value) * t;
        }

        out.push_back ({ at_beat, at_value });
    }

    return out;
}

} // namespace PathFill

} // namespace august
