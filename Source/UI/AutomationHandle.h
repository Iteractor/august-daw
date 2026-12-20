#pragma once
//==============================================================================
// 自动化「段内渐变控制点」的共享几何（第 158 轮）。
//
// 一条自动化曲线 = 若干关键点。相邻两个关键点之间构成**一段**，每段有自己的
// 张力（存在该段起点关键点上）。FL 的做法是：在段的中点画一个手柄，上下拖动
// 它就把这一段掰弯，左右两个端点的值不动。
//
// 这里只做数学：手柄在哪、拖到某个纵坐标时张力是多少。三个编辑面
// （自动化编辑器 / 钢琴卷帘自动化 lane / 时间轴片段预览）都用这一份，
// 保证「画出来的手柄位置」和「命中判据」「拖出来的曲率」严格一致。
//==============================================================================

#include "Model/AutomationCurve.h"

namespace august::ui
{

struct AutomationTensionHandle
{
    int point_id = 0;        // 段起点关键点 id（张力写回这里）
    double mid_beat = 0.0;   // 段中点拍（相对片段起点）
    double mid_value = 0.0;  // 曲线中点值 = 手柄纵坐标（0..1）
    double tension = 0.0;    // 当前张力 -1..1
    double y0 = 0.0;         // 段起点值
    double y1 = 0.0;         // 段终点值
};

// 生成一段的手柄；返回 false 表示这段没有可调的渐变
// （长度为 0，或两端值相同 —— 平段拖不出形状，画手柄只会误导）。
inline bool MakeAutomationTensionHandle (const august::AutomationKey& a,
                                         const august::AutomationKey& b,
                                         int point_id,
                                         AutomationTensionHandle& out) noexcept
{
    const double len = b.beat - a.beat;
    if (len <= 1.0e-6)
        return false;
    if (std::fabs (b.value - a.value) < 1.0e-4)
        return false;

    out.point_id = point_id;
    out.mid_beat = a.beat + len * 0.5;
    out.tension = a.tension;
    out.y0 = a.value;
    out.y1 = b.value;
    out.mid_value = a.value + (b.value - a.value) * august::AutomationMidpointT (a.tension);
    return true;
}

// 拖动手柄到某个纵坐标 → 张力。和 MakeAutomationTensionHandle 严格互逆。
inline double AutomationTensionFromDrag (double y0, double y1, double dragged_value) noexcept
{
    if (std::fabs (y1 - y0) < 1.0e-6)
        return 0.0;
    return august::AutomationTensionFromMidpoint ((dragged_value - y0) / (y1 - y0));
}

} // namespace august::ui
