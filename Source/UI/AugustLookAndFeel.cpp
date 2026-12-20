#include "AugustLookAndFeel.h"
#include "../AppSettings.h"
#include "Theme.h"

namespace august::ui {

namespace {
// 第 102 轮（用户"右上和左下圆角幅度增大 50%"）：3.0 -> 4.5。
// 第 153 轮（用户"圆角不要太多太过分"）：4.5 -> 3.0 —— 按钮保持"左上直角 +
// 其余三角微圆"的识别形状，但不再像胶囊。
constexpr float kButtonCorner = 3.0f;
}

AugustLookAndFeel::AugustLookAndFeel()
{
    // 第 170 轮（用户："看看有没有更好看的字体"）：系统里装了微软雅黑 UI，
    // 比 JUCE 默认字体在中文下更利落、数字宽度也更整齐。只改默认无衬线族，
    // 等宽字体（代码 / 表达式）不受影响。
    setDefaultSansSerifTypefaceName (juce::String (u8"Microsoft YaHei UI"));
    ApplyTheme();
}

void AugustLookAndFeel::ApplyTheme()
{
    const auto& t = august::ui::Theme::Current();

    // ---- 窗口 / 面板 ----
    setColour (juce::ResizableWindow::backgroundColourId, t.window_bg);
    setColour (juce::DocumentWindow::textColourId, t.text);
    setColour (juce::TooltipWindow::backgroundColourId, t.panel_bg);
    setColour (juce::TooltipWindow::textColourId, t.text);
    setColour (juce::TooltipWindow::outlineColourId, t.grid_line);

    // ---- 按钮 ----
    setColour (juce::TextButton::buttonColourId, t.control_bg);
    setColour (juce::TextButton::buttonOnColourId, t.control_on);
    setColour (juce::TextButton::textColourOffId, t.text);
    // 第 144 轮：点亮态文字以前写死白色 —— 浅色主题下"点亮底"本身就是浅蓝，
    // 白字压浅蓝几乎看不见。按底色的明度自动选黑/白。
    setColour (juce::TextButton::textColourOnId, august::ui::Theme::ReadableTextOn (t.control_on));
    setColour (juce::ToggleButton::textColourId, t.text);
    setColour (juce::ToggleButton::tickColourId, t.accent);
    setColour (juce::ToggleButton::tickDisabledColourId, t.dim_text);

    // ---- 标签 / 输入 ----
    setColour (juce::Label::textColourId, t.text);
    setColour (juce::Label::backgroundColourId,
               juce::Colours::transparentBlack);   // theme-ok: 标签默认透明底
    setColour (juce::TextEditor::backgroundColourId, t.control_bg);
    setColour (juce::TextEditor::textColourId, t.text);
    setColour (juce::TextEditor::highlightColourId, t.accent.withAlpha (0.35f));
    setColour (juce::TextEditor::outlineColourId, t.grid_line);
    setColour (juce::TextEditor::focusedOutlineColourId, t.accent);

    // ---- 下拉 / 菜单 / 列表 ----
    setColour (juce::ComboBox::backgroundColourId, t.control_bg);
    setColour (juce::ComboBox::textColourId, t.text);
    setColour (juce::ComboBox::outlineColourId, t.grid_line);
    setColour (juce::ComboBox::arrowColourId, t.dim_text);
    setColour (juce::PopupMenu::backgroundColourId, t.panel_bg);
    setColour (juce::PopupMenu::textColourId, t.text);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, t.control_on);
    setColour (juce::PopupMenu::highlightedTextColourId, august::ui::Theme::ReadableTextOn (t.control_on));
    setColour (juce::ListBox::backgroundColourId, t.panel_bg);
    setColour (juce::ListBox::textColourId, t.text);

    // ---- 弹窗（第 176 轮：AlertWindow 原来沿用 V4 固定深色方案，浅色主题下是一块深灰）----
    setColour (juce::AlertWindow::backgroundColourId, t.panel_bg);
    setColour (juce::AlertWindow::textColourId, t.text);
    setColour (juce::AlertWindow::outlineColourId, t.grid_line);
    setColour (juce::TabbedComponent::backgroundColourId,
               juce::Colours::transparentBlack);   // theme-ok: 栏目条自绘底
    setColour (juce::TabbedButtonBar::tabOutlineColourId, t.grid_line);
    setColour (juce::TabbedButtonBar::tabTextColourId, t.dim_text);
    setColour (juce::TabbedButtonBar::frontTextColourId, t.text);

    // ---- 滚动条 / 滑块 ----
    setColour (juce::ScrollBar::backgroundColourId, t.panel_bg);
    setColour (juce::ScrollBar::thumbColourId, august::ui::Theme::Shade (t.grid_line, 0.35f));
    setColour (juce::Slider::backgroundColourId, t.panel_bg);
    setColour (juce::Slider::trackColourId, t.accent.withAlpha (0.55f));
    setColour (juce::Slider::thumbColourId, t.accent);
    setColour (juce::Slider::textBoxTextColourId, t.text);
    setColour (juce::Slider::textBoxBackgroundColourId, t.control_bg);
    setColour (juce::Slider::textBoxOutlineColourId, t.grid_line);
}

juce::Label* AugustLookAndFeel::createComboBoxTextBox (juce::ComboBox& box)
{
    auto* label = juce::LookAndFeel_V4::createComboBoxTextBox (box);
    if (label != nullptr)
        Theme::BindColour (*label, juce::Label::textColourId, ThemeSlot::text);
    return label;
}

juce::Label* AugustLookAndFeel::createSliderTextBox (juce::Slider& slider)
{
    auto* label = juce::LookAndFeel_V4::createSliderTextBox (slider);
    if (label != nullptr)
    {
        // 第 176 轮：数值框的颜色不再在构造时拷贝旧主题色，而是绑定槽位。
        Theme::BindColour (*label, juce::Label::textColourId, ThemeSlot::text);
        Theme::BindColour (*label, juce::Label::backgroundColourId, ThemeSlot::control_bg);
        Theme::BindColour (*label, juce::Label::outlineColourId, ThemeSlot::grid_line);
        Theme::BindColour (*label, juce::TextEditor::textColourId, ThemeSlot::text);
        Theme::BindColour (*label, juce::TextEditor::backgroundColourId, ThemeSlot::control_bg);
        Theme::BindColour (*label, juce::TextEditor::outlineColourId, ThemeSlot::grid_line);
        Theme::BindColour (*label, juce::TextEditor::focusedOutlineColourId, ThemeSlot::accent);
    }
    return label;
}

void AugustLookAndFeel::drawCallOutBoxBackground (juce::CallOutBox& box, juce::Graphics& g,
                                                  const juce::Path& path, juce::Image&)
{
    // 第 176 轮：取色器 / 下拉气泡统一成扁平主题面板（去掉 V4 暗底 + 8px 黑投影）。
    if (box.getWidth() <= 0 || box.getHeight() <= 0)
        return;
    const auto& t = Theme::Current();
    g.setColour (t.panel_bg);
    g.fillPath (path);
    g.setColour (t.grid_line);
    g.strokePath (path, juce::PathStrokeType (1.0f));
}

void AugustLookAndFeel::drawTabbedButtonBarBackground (juce::TabbedButtonBar&, juce::Graphics&)
{
    // 栏目条底由各 tab 自己画（与 TabbedShell 标题条一致），这里不画 V3 渐变。
}

void AugustLookAndFeel::drawTabAreaBehindFrontButton (juce::TabbedButtonBar&, juce::Graphics&,
                                                      int, int)
{
    // 不要 V3 的投影线。
}

juce::Font AugustLookAndFeel::getTabButtonFont (juce::TabBarButton& button, float height)
{
    juce::ignoreUnused (height);
    return juce::Font (UiFontOptions (12.5f, button.isFrontTab() ? juce::Font::bold
                                                                 : juce::Font::plain));
}

void AugustLookAndFeel::drawTabButton (juce::TabBarButton& button, juce::Graphics& g,
                                       bool isMouseOver, bool isMouseDown)
{
    const auto& t = Theme::Current();
    const auto area = button.getActiveArea();
    if (area.isEmpty())
        return;

    const bool front = button.isFrontTab();
    const bool hover = isMouseOver || isMouseDown;

    // 扁平中性 tab：选中 = control_bg 掺入 16% 主文字；未选 = control_bg 向窗底退 35%。
    juce::Colour bg = front ? t.control_bg.interpolatedWith (t.text, 0.16f)
                            : t.control_bg.interpolatedWith (t.window_bg, 0.35f);
    if (hover && ! front)
        bg = bg.interpolatedWith (t.text, 0.06f);
    if (! button.isEnabled())
        bg = bg.withMultipliedAlpha (0.55f);

    g.setColour (bg);
    g.fillRect (area);

    auto line_area = area;
    const auto orientation = button.getTabbedButtonBar().getOrientation();
    if (orientation == juce::TabbedButtonBar::TabsAtTop)
    {
        g.setColour (t.grid_line);
        g.fillRect (line_area.removeFromBottom (1));
        if (front)
        {
            g.setColour (t.text.withAlpha (0.72f));
            g.fillRect (line_area.removeFromBottom (2));
        }
    }
    else if (orientation == juce::TabbedButtonBar::TabsAtBottom)
    {
        g.setColour (t.grid_line);
        g.fillRect (line_area.removeFromTop (1));
        if (front)
        {
            g.setColour (t.text.withAlpha (0.72f));
            g.fillRect (line_area.removeFromTop (2));
        }
    }
    else if (orientation == juce::TabbedButtonBar::TabsAtLeft)
    {
        g.setColour (t.grid_line);
        g.fillRect (line_area.removeFromRight (1));
        if (front)
        {
            g.setColour (t.text.withAlpha (0.72f));
            g.fillRect (line_area.removeFromRight (2));
        }
    }
    else
    {
        g.setColour (t.grid_line);
        g.fillRect (line_area.removeFromLeft (1));
        if (front)
        {
            g.setColour (t.text.withAlpha (0.72f));
            g.fillRect (line_area.removeFromLeft (2));
        }
    }

    g.setColour (front ? t.text : (hover ? t.text : t.dim_text));
    g.setFont (getTabButtonFont (button, (float) area.getHeight()));
    g.drawText (button.getButtonText(), button.getTextArea().toFloat(),
                juce::Justification::centred, true);
}

//==============================================================================
// 默认控件字体：全部跟随主题的「字体缩放」（UiFontOptions）。
juce::Font AugustLookAndFeel::getTextButtonFont (juce::TextButton&, int buttonHeight)
{
    return juce::Font (UiFontOptions (juce::jlimit (11.0f, 14.0f, (float) buttonHeight * 0.46f)));
}

juce::Font AugustLookAndFeel::getComboBoxFont (juce::ComboBox&)
{
    return juce::Font (UiFontOptions (13.0f));
}

juce::Font AugustLookAndFeel::getPopupMenuFont()
{
    return juce::Font (UiFontOptions (13.0f));
}

juce::Font AugustLookAndFeel::getSliderPopupFont (juce::Slider&)
{
    return juce::Font (UiFontOptions (13.0f));
}

juce::Font AugustLookAndFeel::getAlertWindowTitleFont()
{
    return juce::Font (UiFontOptions (15.0f, juce::Font::bold));
}

juce::Font AugustLookAndFeel::getAlertWindowMessageFont()
{
    return juce::Font (UiFontOptions (13.0f));
}

juce::Font AugustLookAndFeel::getAlertWindowFont()
{
    return juce::Font (UiFontOptions (13.0f));
}

void AugustLookAndFeel::BroadcastRepaint()
{
    // 顶层窗口逐个"换肤"：sendLookAndFeelChange() 会递归通知子树重新读颜色，
    // 然后再整体重绘一次（缓存类组件如时间线/钢琴窗在 paint 里读主题，重绘即生效）。
    for (int i = 0; i < juce::Desktop::getInstance().getNumComponents(); ++i)
        if (auto* comp = juce::Desktop::getInstance().getComponent (i))
        {
            comp->sendLookAndFeelChange();
            comp->repaint();
        }
}

//==============================================================================
// 第 111 轮：标题栏三颗按钮（最小化 / 最大化 / 关闭）。
// Button 的点击由 DocumentWindow 内部注册的 listener 处理，这里只管画。
//==============================================================================
namespace
{
class ThemedTitleBarButton final : public juce::Button
{
public:
    explicit ThemedTitleBarButton (int type) : juce::Button ("titlebar_button"), _type (type)
    {
        setWantsKeyboardFocus (false);
    }

    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        const auto& t = august::ui::Theme::Current();
        auto b = getLocalBounds().toFloat().reduced (2.0f);

        if (over || down)
        {
            g.setColour (t.control_on.withAlpha (down ? 0.55f : 0.30f));
            g.fillRoundedRectangle (b, august::ui::kCornerTiny);
        }

        const bool is_close = _type == juce::DocumentWindow::closeButton;
        // 关闭键永远用"危险红"（跨主题一致），悬停提亮。
        const auto danger = august::ui::Theme::Current().danger;
        g.setColour (is_close ? (over ? august::ui::Theme::Shade (danger, 0.25f) : danger)
                              : (over ? t.text : t.dim_text));
        const float cx = b.getCentreX(), cy = b.getCentreY();
        const float r = juce::jmin (b.getWidth(), b.getHeight()) * 0.22f;

        if (_type == juce::DocumentWindow::minimiseButton)
        {
            g.drawLine (cx - r, cy + r * 0.6f, cx + r, cy + r * 0.6f, 1.4f);
        }
        else if (_type == juce::DocumentWindow::maximiseButton)
        {
            g.drawRect (juce::Rectangle<float> (cx - r, cy - r, r * 2.0f, r * 2.0f), 1.4f);
        }
        else
        {
            g.drawLine (cx - r, cy - r, cx + r, cy + r, 1.5f);
            g.drawLine (cx + r, cy - r, cx - r, cy + r, 1.5f);
        }
    }

private:
    int _type;
};
} // namespace

juce::Button* AugustLookAndFeel::createDocumentWindowButton (int buttonType)
{
    return new ThemedTitleBarButton (buttonType);
}

//==============================================================================
// 第 111 轮：标题栏跟随主题。
// LookAndFeel_V4 用 getCurrentColourScheme().getUIColour(widgetBackground) 画标题栏，
// 那是 V4 的固定深色，与 ResizableWindow::backgroundColourId 无关 ——
// 所以窗口内容都变浅了，标题栏仍是深青灰（用户截图 2 里很显眼）。
// 这里按当前主题自己画底 + 标题文字；右上三颗按钮是 DocumentWindow 的子组件，
// 不经过本函数，行为不变。
//==============================================================================
void AugustLookAndFeel::drawDocumentWindowTitleBar (juce::DocumentWindow& window,
                                                    juce::Graphics& g,
                                                    int w, int h,
                                                    int titleSpaceX, int titleSpaceW,
                                                    const juce::Image* icon,
                                                    bool /*drawTitleTextOnLeft*/)
{
    juce::ignoreUnused (icon);
    if (w * h == 0)
        return;

    const auto& t = august::ui::Theme::Current();
    g.setColour (t.panel_bg);
    g.fillAll();
    g.setColour (t.grid_line);
    g.drawHorizontalLine (h - 1, 0.0f, (float) w);

    g.setColour (window.isActiveWindow() ? t.text : t.dim_text);
    g.setFont (juce::Font (juce::FontOptions ((float) h * 0.55f * (float) august::GetUiFontScale(),
                               juce::Font::plain)));
    g.drawText (window.getName(), titleSpaceX, 0, titleSpaceW, h,
                juce::Justification::centred, true);
}

juce::Path AugustLookAndFeel::MakeButtonShape (juce::Rectangle<float> bounds, float radius)
{
    const float r = juce::jlimit (0.0f, juce::jmin (bounds.getWidth(), bounds.getHeight()) * 0.5f,
                                  radius);

    // 第 106 轮（用户："把按钮统一改成左上角方角，其他圆角，注意不要产生伪影"）：
    // 用**一条**带逐角开关的圆角矩形路径（cornerSizeX/Y + 4 个 curve 开关）——
    // 左上角直角、右上/右下/左下圆角。绝不"圆角矩形 + 补角小矩形"相加
    // （第 105 轮那两个直角符号伪影就是这么来的）。
    juce::Path path;
    path.addRoundedRectangle (bounds.getX(), bounds.getY(),
                              bounds.getWidth(), bounds.getHeight(),
                              r, r,
                              /*curveTopLeft*/ false,
                              /*curveTopRight*/ true,
                              /*curveBottomLeft*/ true,
                              /*curveBottomRight*/ true);
    return path;
}

void AugustLookAndFeel::drawButtonBackground (juce::Graphics& g, juce::Button& button,
                                              const juce::Colour& background_colour,
                                              bool should_draw_highlighted,
                                              bool should_draw_down)
{
    auto colour = background_colour;

    // 与 LookAndFeel_V4 一致的明暗逻辑：悬停提亮、按下压暗，保证可感知反馈。
    // 第 176 轮：悬停改用 Theme::Shade（浅色下 brighter 几乎无变化，深色下提亮）。
    if (should_draw_down)
        colour = colour.darker (0.12f);
    else if (should_draw_highlighted)
        colour = Theme::Shade (colour, 0.12f);

    // 关闭（不可用）时略微淡化，不改透明度以外的属性。
    if (! button.isEnabled())
        colour = colour.withMultipliedAlpha (0.55f);

    const auto bounds = button.getLocalBounds().toFloat().reduced (0.5f);
    const auto shape = MakeButtonShape (bounds, kButtonCorner);

    g.setColour (colour);
    g.fillPath (shape);

    // 1px 描边：只在按钮本来就有边框色时画（暗色主题下这条很淡，但让边缘更利）。
    const auto outline = august::ui::Theme::Shade (colour, 0.18f);
    if (! should_draw_down)
    {
        g.setColour (outline.withAlpha (0.35f));
        g.strokePath (shape, juce::PathStrokeType (1.0f));
    }
}

} // namespace august::ui
