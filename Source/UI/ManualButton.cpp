#include "ManualButton.h"

#include "ManualLink.h"
#include "UI/Theme.h"   // 第 144 轮：配色统一后用到主题槽位

namespace august::ui {

ManualButton::ManualButton (juce::String manual_section, bool auto_place_top_right)
    : juce::Button ("manual"), _section (std::move (manual_section)),
      _auto_place (auto_place_top_right)
{
    setTooltip (juce::String (u8"打开使用说明书（") + _section + juce::String (u8"）"));
    setWantsKeyboardFocus (false);
    onClick = [this] { OpenManualSection (_section); };
}

void ManualButton::PlaceTopRight()
{
    if (! _auto_place)
        return;
    auto* parent = getParentComponent();
    if (parent == nullptr)
        return;
    setBounds (juce::jmax (0, parent->getWidth() - 28), 3,
               kPreferredSize, kPreferredSize);
    toFront (false);
}

void ManualButton::parentHierarchyChanged()
{
    juce::Button::parentHierarchyChanged();
    PlaceTopRight();
}

void ManualButton::parentSizeChanged()
{
    juce::Button::parentSizeChanged();
    PlaceTopRight();
}

void ManualButton::paintButton (juce::Graphics& g, bool should_draw_highlighted,
                                bool should_draw_down)
{
    auto area = getLocalBounds().toFloat().reduced (2.0f);

    // 悬停/按下才铺底色 —— 平时只是一个淡淡的图标，不占视觉重量。
    if (should_draw_down || should_draw_highlighted)
    {
        g.setColour (august::ui::Theme::Shade (august::ui::Theme::Current().panel_bg, 0.5f)
                         .withAlpha (should_draw_down ? 0.20f : 0.10f));
        g.fillRoundedRectangle (area, august::ui::kCornerSmall);
    }

    const auto centre = area.getCentre();

    // 书本图标（15px 也认得出来）：
    //   主体 = 竖着的小长方形；左侧 3px 是深色书脊；右侧两三条浅色横线当"文字"。
    // 先画的"两页展开"版本在 15px 下看起来是两根竖条，不好认 —— 换成合上的书。
    const float w = (float) kIconSize * 0.78f;
    const float h = (float) kIconSize;
    juce::Rectangle<float> body (centre.x - w * 0.5f, centre.y - h * 0.5f, w, h);

    // 书本图标 = 主题主文字色（浅色主题下才是深色书），书脊/文字线是背景色 → 恒对比。
    g.setColour (august::ui::Theme::Current().text
                     .withAlpha (should_draw_down ? 1.0f : 0.92f));
    g.fillRoundedRectangle (body, august::ui::kCornerTiny);

    // 书脊
    g.setColour (august::ui::Theme::Current().panel_bg);
    g.fillRect (body.getX() + 0.4f, body.getY() + 1.2f, 2.2f,
                body.getHeight() - 2.4f);

    // "文字"：右侧三条短横线
    g.setColour (august::ui::Theme::Current().panel_bg.withAlpha (0.72f));
    const float line_x = body.getX() + 4.2f;
    const float line_w = body.getRight() - line_x - 1.6f;
    for (int i = 0; i < 3; ++i)
        g.fillRect (line_x, body.getY() + 3.4f + (float) i * 3.2f, line_w, 1.1f);
}

} // namespace august::ui
