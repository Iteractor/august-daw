#pragma once

#include <JuceHeader.h>
#include "KnobMath.h"

namespace august {

//==============================================================================
// 第 35 轮：统一的"旋钮手感"。
//
// 为什么不用裸 juce::Slider（依据 JUCE 8.0.12 源码）：
//   ① 拖动没有精调 —— Shift 只影响 two-value 滑条的最小/最大端，普通值拖动
//      完全不吃修饰键（而本工程 TrackListComponent.h 的注释曾写"Shift 精调
//      沿用 Slider"，那是错的）；
//   ② 滚轮一格 = 全量程 15%（getMouseWheelDelta），量程大时几乎不可用；
//   ③ 默认 rotary 参数 0..2π：指针绕满一圈，没有底部死区，不像旋钮；
//   ④ 拖动时没有数值反馈（无文字框的旋钮完全看不到当前值）。
//
// 本类的手感（与主流 DAW 一致）：
//   · 垂直拖动、**以按下点数值为基准**重算（不会因 JUCE 的"速度拖动/绝对拖动"
//     切换而在按下瞬间跳值，也不会累积漂移）；
//   · **Shift = 5× 精调**、**Ctrl/Cmd = 20× 超精调**（拖动途中按下/松开立即生效）；
//   · **滚轮** = 1%（Shift 0.2% / Ctrl 5%）；有 step 的参数至少走一步；
//   · 底部死区 300° 行程的旋钮外观；
//   · 可选数值气泡（EnableValuePopup）；
//   · 双击回默认值仍由 setDoubleClickReturnValue 提供（沿用基类）。
//==============================================================================
class AugustKnob : public juce::Slider
{
public:
    AugustKnob();

    // 拖动时弹数值气泡（无文字框的旋钮建议打开；节点参数旋钮自带文字框可关）。
    void EnableValuePopup (bool enable);

    void mouseDown (const juce::MouseEvent& event) override;
    void mouseUp (const juce::MouseEvent& event) override;
    void mouseDrag (const juce::MouseEvent& event) override;
    void mouseWheelMove (const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override;

protected:
    // 以"按下时的值"为基准应用垂直位移（子类可复用来做自定义修饰键）。
    void ApplyDragDelta (double delta_pixels);

    double _drag_start_value = 0.0;
    juce::Point<float> _drag_start_pos;
    // 滚轮事件去重（有些驱动会把同一次滚动送两遍）。
    juce::Time _last_wheel_event_time;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AugustKnob)
};

} // namespace august
