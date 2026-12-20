#pragma once

//==============================================================================
// 第 35 轮：旋钮手感的**纯数学**（不依赖 JUCE —— 便于单元测试直接断言）。
//
// 背景（实测 JUCE 8.0.12 的 Slider，见 juce_Slider.cpp）：
//   · 拖动灵敏度固定 pixelsForFullDragExtent = 250，**没有精调**：
//     Shift 在 slider 代码里只作用于 two-value 滑条的最小/最大端（
//     mouseDrag 的 sliderBeingDragged==1/2 分支），对普通值拖动毫无影响；
//   · 滚轮一格 = 全量程的 **15%**（getMouseWheelDelta: wheelAmount * 0.15）——
//     对 20..20000 Hz 这种量程，一格就是 3000 Hz，几乎没法用；
//   · 指针绕满 360°（默认 rotary 参数 0..2π），没有底部死区。
// 这里把"应该多少像素换多少值"抽成纯函数，供 AugustKnob 使用并被测试覆盖。
namespace august::knob
{

// 满量程（min..max）对应的垂直拖动像素数。越小越灵敏。
inline constexpr double kFullRangePixels = 240.0;
// Shift：精调（5× 细）。
inline constexpr double kFineFactor = 5.0;
// Ctrl / Cmd：超精调（20× 细）。
inline constexpr double kUltraFineFactor = 20.0;

// 当前精调档位下"满量程需要多少像素"。
inline double PixelsPerFullRange (bool fine, bool ultra_fine) noexcept
{
    const double factor = ultra_fine ? kUltraFineFactor : (fine ? kFineFactor : 1.0);
    return kFullRangePixels * factor;
}

// 像素位移 -> 值的变化量（delta_pixels 向上为正 = 值增大）。
inline double PixelsToValueDelta (double delta_pixels, double value_range,
                                  bool fine, bool ultra_fine) noexcept
{
    if (! (value_range > 0.0))
        return 0.0;
    const double px = PixelsPerFullRange (fine, ultra_fine);
    if (! (px > 0.0))
        return 0.0;
    return delta_pixels / px * value_range;
}

// 滚轮一格的步长。
//   interval > 0（有步进的参数，如"延迟毫秒"步进 1）：细调也不低于一步；
//   interval == 0（连续参数）：正常 1%、Shift 0.2%、Ctrl 5%。
inline double WheelStep (double value_range, double interval,
                         bool fine, bool coarse) noexcept
{
    if (interval > 0.0)
        return coarse ? interval * 5.0 : interval;
    if (! (value_range > 0.0))
        return 0.0;
    if (fine)
        return value_range / 500.0;
    if (coarse)
        return value_range / 20.0;
    return value_range / 100.0;
}

} // namespace august::knob
