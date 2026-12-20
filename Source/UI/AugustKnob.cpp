#include "AugustKnob.h"

namespace august {

namespace {

//==============================================================================
// 第 40 轮（用户要求）：旋钮的"当前刻度"**不画圆点，改画一根短线段**。
//
// 背景：JUCE 默认的 rotary 把当前值画成一个**圆点**，直径 = lineW*2 而
// lineW = min(8, radius*0.5) —— 圆点直径直接等于旋钮半径。旋钮一放大（26 -> 34），
// 圆点就跟着变成 16px 的实心大圆，又大又笨，盖住半个别钮。
//
// 现在照搬 JUCE 的圆弧画法（背景弧 + 当前值弧），只把"当前值"的标识换成
// **一根从弧内侧指向弧的短线段**（主流 DAW 旋钮的指针样式）：
//   · 长度 = 半径的 ~0.42，粗细随旋钮缩放；
//   · 内端缩进到半径的 ~0.30，不与圆心冲突；
//   · 圆头线帽（round cap），停在弧上，读数一眼可见。
//==============================================================================
class NeedleKnobLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    void drawRotarySlider (juce::Graphics& g, int x, int y, int width, int height,
                           float slider_pos, float rotary_start_angle,
                           float rotary_end_angle, juce::Slider& slider) override
    {
        auto bounds = juce::Rectangle<int> (x, y, width, height).toFloat().reduced (1.0f);
        if (bounds.getWidth() < 4.0f || bounds.getHeight() < 4.0f)
            return;

        const float radius = juce::jmin (bounds.getWidth(), bounds.getHeight()) / 2.0f;
        const float line_w = juce::jmin (5.0f, radius * 0.34f);
        const float arc_radius = radius - line_w * 0.5f;

        const float to_angle = rotary_start_angle
                               + slider_pos * (rotary_end_angle - rotary_start_angle);
        const auto half_pi = juce::MathConstants<float>::halfPi;
        const auto centre = bounds.getCentre();

        // 背景弧（还没走到的行程）
        juce::Path background;
        background.addCentredArc (centre.x, centre.y, arc_radius, arc_radius, 0.0f,
                                  rotary_start_angle, rotary_end_angle, true);
        g.setColour (slider.findColour (juce::Slider::rotarySliderOutlineColourId));
        g.strokePath (background, juce::PathStrokeType (line_w,
                                                        juce::PathStrokeType::curved,
                                                        juce::PathStrokeType::butt));

        // 当前值弧（已走过的行程）
        if (slider.isEnabled() && rotary_end_angle != rotary_start_angle)
        {
            juce::Path value_arc;
            value_arc.addCentredArc (centre.x, centre.y, arc_radius, arc_radius, 0.0f,
                                     rotary_start_angle, to_angle, true);
            g.setColour (slider.findColour (juce::Slider::rotarySliderFillColourId));
            g.strokePath (value_arc, juce::PathStrokeType (line_w,
                                                           juce::PathStrokeType::curved,
                                                           juce::PathStrokeType::butt));
        }

        // ★ 当前刻度 = 一根**短线段**（不再画圆点）
        const float dir_x = std::cos (to_angle - half_pi);
        const float dir_y = std::sin (to_angle - half_pi);
        const float inner = radius * 0.28f;
        const float outer = radius * 0.86f;
        const juce::Point<float> p1 (centre.x + dir_x * inner, centre.y + dir_y * inner);
        const juce::Point<float> p2 (centre.x + dir_x * outer, centre.y + dir_y * outer);

        g.setColour (slider.findColour (juce::Slider::thumbColourId));
        g.drawLine (juce::Line<float> (p1, p2),
                    juce::jmax (1.4f, radius * 0.13f));
    }
};

NeedleKnobLookAndFeel& GetKnobLookAndFeel()
{
    // 静态单例：所有 AugustKnob 共用（构造一次；无需每个旋钮都 hold 一个 LnF）。
    static NeedleKnobLookAndFeel lnf;
    return lnf;
}

} // namespace

AugustKnob::AugustKnob()
    : juce::Slider (juce::Slider::RotaryVerticalDrag, juce::Slider::NoTextBox)
{
    // 第 40 轮：旋钮外观统一走上面这个 LnF（刻度 = 短线段，不是圆点）。
    setLookAndFeel (&GetKnobLookAndFeel());
    // 底部死区（1.2π ~ 2.8π = 300° 行程）：默认的 0..2π 会让指针绕满一整圈，
    // 既不像旋钮，也没有"到头了"的明确手感。
    setRotaryParameters (juce::MathConstants<float>::pi * 1.2f,
                         juce::MathConstants<float>::pi * 2.8f,
                         true);
    // 我们的 mouseDrag 自己算像素->值（见 ApplyDragDelta），但键盘/其他路径
    // 仍会读这个灵敏度，保持同步以免出现"两条路径速度不一样"。
    setMouseDragSensitivity ((int) knob::kFullRangePixels);
    setVelocityBasedMode (false);
    setScrollWheelEnabled (true);
}

void AugustKnob::EnableValuePopup (bool enable)
{
    // parent = nullptr：JUCE 会用临时置顶窗口显示气泡（不会遮挡本组件的布局）。
    setPopupDisplayEnabled (enable, false, nullptr);
}

void AugustKnob::mouseDown (const juce::MouseEvent& event)
{
    _drag_start_value = getValue();
    _drag_start_pos = event.position;
    // 基类负责：拖动开始/结束通知（onDragStart/onDragEnd）、隐藏文字框编辑器、
    // 双击回默认值、右键菜单等。它会顺带调一次本类的 mouseDrag（位移 0 = 不动值）。
    juce::Slider::mouseDown (event);
}

void AugustKnob::mouseUp (const juce::MouseEvent& event)
{
    juce::Slider::mouseUp (event);
    // 滚轮/键盘改过值之后再拖动，基准要跟着走。
    _drag_start_value = getValue();
    _drag_start_pos = event.position;
}

void AugustKnob::mouseDrag (const juce::MouseEvent& event)
{
    // 只认垂直方向：旋钮普遍很小（节点参数旋钮只有 ~26px），横向那点手抖
    // 如果也算进去，会让值"自己乱动"。
    ApplyDragDelta ((double) (_drag_start_pos.y - event.position.y));
}

void AugustKnob::ApplyDragDelta (double delta_pixels)
{
    // 按下瞬间基类会用位移 0 调一次：此时绝不能动值（否则"点一下"就会
    // 把不在网格上的值吸附掉，等于凭空改参数）。
    if (juce::approximatelyEqual (delta_pixels, 0.0))
        return;

    const double range = getMaximum() - getMinimum();
    if (! (range > 0.0))
        return;

    const auto& mods = juce::ModifierKeys::currentModifiers;
    const bool fine = mods.isShiftDown();
    const bool ultra_fine = mods.isCtrlDown() || mods.isCommandDown();

    const double delta = knob::PixelsToValueDelta (delta_pixels, range, fine, ultra_fine);
    const double wanted = juce::jlimit (getMinimum(), getMaximum(), _drag_start_value + delta);
    const double snapped = snapValue (wanted, absoluteDrag);

    if (! juce::approximatelyEqual (snapped, getValue()))
        setValue (snapped, juce::sendNotificationSync);
}

void AugustKnob::mouseWheelMove (const juce::MouseEvent& event,
                                 const juce::MouseWheelDetails& wheel)
{
    if (! isEnabled())
    {
        juce::Slider::mouseWheelMove (event, wheel);
        return;
    }

    // 有些鼠标驱动会把同一次滚动送两遍 —— JUCE 自己也做这个去重
    //（见 juce_Slider.cpp 里的 lastMouseWheelTime），不去重的话一格会跳两下。
    if (event.eventTime == _last_wheel_event_time)
        return;
    _last_wheel_event_time = event.eventTime;

    const double direction = std::abs (wheel.deltaY) > std::abs (wheel.deltaX)
                                 ? wheel.deltaY : wheel.deltaX;
    if (juce::approximatelyEqual ((double) direction, 0.0))
        return;

    const auto& mods = juce::ModifierKeys::currentModifiers;
    const double range = getMaximum() - getMinimum();
    double step = knob::WheelStep (range, getInterval(),
                                   mods.isShiftDown(),
                                   mods.isCtrlDown() || mods.isCommandDown());
    if (direction < 0.0)
        step = -step;

    const double wanted = juce::jlimit (getMinimum(), getMaximum(), getValue() + step);
    const double snapped = snapValue (wanted, notDragging);
    if (! juce::approximatelyEqual (snapped, getValue()))
        setValue (snapped, juce::sendNotificationSync);
}

} // namespace august
