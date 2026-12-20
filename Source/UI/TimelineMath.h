#pragma once

//==============================================================================
// 第 126 轮：多片段整体移动的位移算法（抽成头文件是为了能被探针直接验证）。
//
// 旧实现在**位移量**上调用 SnapBeatToGrid —— 那个函数是给绝对拍用的
// （内部 floor + jmax(0, ...)）：
//   · 负位移一律变成 0  → 框选多个片段后完全无法向左移动；
//   · 正位移不足一格也变 0 → 向右要拖过半格以上才开始动。
// 现在是"锚点片段的绝对位置吸附后反推位移"，再夹一次"最左片段不越过 0"。
//==============================================================================

#include <JuceHeader.h>
#include <cmath>

namespace august
{

inline double GroupMoveDelta (double raw_delta, double anchor_original,
                              double min_original, bool snap, double grid_unit) noexcept
{
    double delta = raw_delta;
    if (snap && grid_unit > 0.0)
    {
        const double snapped = std::floor ((anchor_original + raw_delta) / grid_unit + 1.0e-9)
                               * grid_unit;
        delta = snapped - anchor_original;
    }
    return juce::jmax (delta, -min_original);
}

} // namespace august
