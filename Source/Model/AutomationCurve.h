#pragma once
//==============================================================================
// 自动化曲线的纯数据求值（第 158 轮）。
//
// 背景：第 47..133 轮的自动化只有「全局插值模式」——整条曲线要么全是阶梯、
// 要么全是直线、要么整条 Catmull-Rom 样条。用户要的是**逐段可调**的渐变：
// **逐段可调**的渐变：相邻两个关键点之间再给一个控制点，拖动它改变这一段
// 的弯曲程度（张力），其它段互不影响。
//
// 数据约定：
//   · tension 存在**该段起点那个关键点**上（右端点不参与）；
//   · 取值 -1..1，0 = 直线；> 0 = 前段平、后段陡（凹向上）；
//     < 0 = 前段陡、后段平（凸）。
//   · 阶梯模式（mode 0）忽略张力（本来就没有渐变可言）。
//   · 旧工程没有该属性 → 读出来是 0 → 与原实现逐点一致（回归安全）。
//==============================================================================

#include <algorithm>
#include <cmath>
#include <vector>

namespace august
{

struct AutomationKey
{
    double beat = 0.0;      // 相对片段起点
    double value = 0.0;     // 0..1
    double tension = 0.0;   // -1..1，本段（到下一个关键点）的弯曲
};

// 张力 → 指数：t' = t^a。k=0 → a=1（直线）；k=±1 → a≈1/5.66 / 5.66。
inline double AutomationTensionExponent (double tension) noexcept
{
    const double k = std::min (1.0, std::max (-1.0, tension));
    return std::exp2 (k * 2.5);
}

// 段中点的归一化值（由张力决定）——控制点手柄的纵坐标就是它。
inline double AutomationTensionMidValue (double tension) noexcept
{
    return std::pow (0.5, AutomationTensionExponent (tension));
}

//==============================================================================
// 张力 → 形状函数 s(t)（0..1 → 0..1，单调）。
//
// 第 166 轮（用户："自动化曲线中间的控制点在缓出位置时，曲线的前半段成型了
// 一部分线性"）。
//
// 旧实现是纯幂函数 t^a：a 一大（拖到"缓出"那一侧）前半段就几乎是**平的一根
// 直线**（a=5.66 时 t=0.5 才 0.02），后半段再陡然拉起；反过来 a<1 时前半段
// 又几乎竖直。用户看到的就是"曲线有一部分是直线、不像在弯"。
//
// 现在改成**两段单调三次 Hermite**（Fritsch–Carlson 斜率限制，不会过冲）：
//   · 仍然精确通过 (0,0)、(0.5, m)、(1,1)，m = 0.5^a 与原实现完全一致 ——
//     所以手柄位置、已存工程的张力读数都不用变；
//   · 斜率在两端不为 0、在整段上连续变化，任何位置都看得出"在弯"，
//     不会再出现长长的一段直线；
//   · m = 0.5（张力 0）时斜率处处相等 → 退化成严格的直线，与老工程一致。
//==============================================================================
inline double AutomationShapeT (double t, double tension) noexcept
{
    double x = std::min (1.0, std::max (0.0, t));
    const double k = std::min (1.0, std::max (-1.0, tension));
    if (std::fabs (k) < 1.0e-6)
        return x;

    const double m = AutomationTensionMidValue (k);
    if (x <= 0.0)
        return 0.0;
    if (x >= 1.0)
        return 1.0;

    // 两段的割线斜率（每段宽度 h = 0.5）。
    const double d0 = m / 0.5;             // 0 → m
    const double d1 = (1.0 - m) / 0.5;     // m → 1
    // 中点斜率：平均值，再用 Fritsch–Carlson 上限夹住（保证单调、不过冲）。
    const double s_mid = std::min (0.5 * (d0 + d1), 3.0 * std::min (d0, d1));

    auto hermite = [] (double u, double y0, double y1, double s0, double s1) noexcept
    {
        const double h = 0.5;
        const double u2 = u * u;
        const double u3 = u2 * u;
        return (2.0 * u3 - 3.0 * u2 + 1.0) * y0
               + (u3 - 2.0 * u2 + u) * s0 * h
               + (-2.0 * u3 + 3.0 * u2) * y1
               + (u3 - u2) * s1 * h;
    };

    if (x <= 0.5)
        return hermite (x * 2.0, 0.0, m, d0, s_mid);
    return hermite (x * 2.0 - 1.0, m, 1.0, s_mid, d1);
}

// 由「控制点在段中点的归一化纵坐标 t_mid」反解张力（拖动控制点时用）：
//   0.5^a = t_mid  →  a = ln(t_mid)/ln(0.5)  →  k = log2(a)/2.5
// t_mid = 0.5 → k = 0；t_mid → 0 → k → +1（凹）；t_mid → 1 → k → -1（凸）。
inline double AutomationTensionFromMidpoint (double t_mid) noexcept
{
    const double t = std::min (1.0 - 1.0e-4, std::max (1.0e-4, t_mid));
    const double a = std::log (t) / std::log (0.5);
    const double k = std::log2 (a) / 2.5;
    return std::min (1.0, std::max (-1.0, k));
}

// 控制点在段中点的归一化纵坐标（绘制手柄用；与求值严格互逆）。
inline double AutomationMidpointT (double tension) noexcept
{
    // 与上面的形状函数严格互逆（Hermite 在 u=1 处正好等于端点值 m）。
    return AutomationTensionMidValue (tension);
}

// 求值：与 ProjectModel::EvaluateAutomation 同语义，但每段带自己的张力。
inline double EvaluateAutomationKeys (int curve_mode,
                                      const std::vector<AutomationKey>& keys,
                                      double beat)
{
    if (keys.empty())
        return 0.0;
    if (keys.size() == 1)
        return keys.front().value;

    // 区间外：按最近端点延伸。
    if (beat <= keys.front().beat)
        return keys.front().value;
    if (beat >= keys.back().beat)
        return keys.back().value;

    size_t i = 0;
    while (i + 1 < keys.size() && keys[i + 1].beat < beat)
        ++i;
    // 同一拍残留多个关键点（旧工程）：后添加的生效——跳过同拍的前几个。
    while (i + 1 < keys.size() && std::fabs (keys[i + 1].beat - keys[i].beat) < 1e-9)
        ++i;

    const double x0 = keys[i].beat;
    const double x1 = keys[i + 1].beat;
    const double y0 = keys[i].value;
    const double y1 = keys[i + 1].value;
    if (x1 <= x0)
        return y0;

    const double t = (beat - x0) / (x1 - x0);

    // 阶梯（Step）：保持当前值直到下一关键点（张力不适用）。
    if (curve_mode == 0)
        return y0;

    // 线性 / 张力（Linear）：两点之间按张力弯曲的单调过渡。
    if (curve_mode == 1)
        return y0 + (y1 - y0) * AutomationShapeT (t, keys[i].tension);

    // 样条（Spline）：Catmull-Rom 穿过全部关键点；张力只重参数化 t，
    // 端点值仍然精确命中（所以「拖控制点」在样条下也看得到变化）。
    const double ts = AutomationShapeT (t, keys[i].tension);
    const double p_prev = i > 0 ? keys[i - 1].value : y0;
    const double p_next = i + 2 < keys.size() ? keys[i + 2].value : y1;
    const double x_prev = i > 0 ? keys[i - 1].beat : x0 - (x1 - x0);
    const double x_next = i + 2 < keys.size() ? keys[i + 2].beat : x1 + (x1 - x0);

    const double dt0 = x1 - x0;
    const double dt1 = x_next - x1;
    const double denom0 = (x1 - x_prev) > 0.0 ? (x1 - x_prev) : dt0;
    const double denom1 = (x_next - x0) > 0.0 ? (x_next - x0) : dt1;
    const double m0 = dt0 > 0.0 ? (y1 - p_prev) / denom0 : 0.0;
    const double m1 = dt1 > 0.0 ? (p_next - y0) / denom1 : 0.0;
    const double t2 = ts * ts;
    const double t3 = t2 * ts;
    return (2.0 * t3 - 3.0 * t2 + 1.0) * y0
           + (t3 - 2.0 * t2 + ts) * m0 * dt0
           + (-2.0 * t3 + 3.0 * t2) * y1
           + (t3 - t2) * m1 * dt0;
}

} // namespace august
