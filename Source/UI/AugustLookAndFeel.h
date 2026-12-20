#pragma once

#include <JuceHeader.h>

namespace august::ui {

//==============================================================================
// 第 79 轮（用户："把按钮其中两个对角圆角改成方角，把圆角半径改小，
// 或者找到其他让界面变美观的方法"）。
//
// 做法：**对角切角** —— 左上 / 右下 两个角是方的，右上 / 左下 保留圆角，
// 半径从默认的 4~6 缩到 3。视觉上比"四角全圆"更像专业音频软件的"硬件按键"，
// 又不至于像全方角那样生硬；同一套规则应用到所有窗口（只需设一次默认 LookAndFeel）。
//
// 只在按钮底色上做，不改字体/颜色逻辑 —— 那部分仍走 JUCE 默认（暗色主题已调好）。
//==============================================================================
class AugustLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    AugustLookAndFeel();

    // 第 144 轮：ComboBox 内部的文字 Label 是构造时把颜色**拷贝**进去的，
    // 换主题后不会自己更新（浅色主题下就留下一块旧色文字）。这里创建时
    // 直接绑到主题槽位，之后任何主题变更都会重设。
    juce::Label* createComboBoxTextBox (juce::ComboBox&) override;

    // 第 176 轮（"把UI改好"）：把 JUCE 默认控件也收进统一的扁平主题 ——
    //   · createSliderTextBox：滑块数值框直接用主题槽位（不依赖运行时重建）；
    //   · drawCallOutBoxBackground：取色器等气泡去掉 V4 暗色底 + 投影；
    //   · drawTabButton / getTabButtonFont：设置页栏目条改成与 TabbedShell
    //     同族的扁平中性 tab（不再用 V3 的纵向渐变 + 15px 默认字 + 深色描边）；
    //   · 默认字体统一走 UiFontOptions（跟随"字体缩放"设置）。
    juce::Label* createSliderTextBox (juce::Slider&) override;
    void drawCallOutBoxBackground (juce::CallOutBox&, juce::Graphics&, const juce::Path&, juce::Image&) override;
    void drawTabButton (juce::TabBarButton&, juce::Graphics&, bool isMouseOver, bool isMouseDown) override;
    void drawTabbedButtonBarBackground (juce::TabbedButtonBar&, juce::Graphics&) override;
    void drawTabAreaBehindFrontButton (juce::TabbedButtonBar&, juce::Graphics&, int w, int h) override;
    juce::Font getTabButtonFont (juce::TabBarButton&, float height) override;

    juce::Font getTextButtonFont (juce::TextButton&, int buttonHeight) override;
    juce::Font getComboBoxFont (juce::ComboBox&) override;
    juce::Font getPopupMenuFont() override;
    juce::Font getSliderPopupFont (juce::Slider&) override;
    juce::Font getAlertWindowTitleFont() override;
    juce::Font getAlertWindowMessageFont() override;
    juce::Font getAlertWindowFont() override;

    // 第 106 轮：把当前主题（ui::Theme::Current()）的颜色套到标准控件上。
    // 换预设后调用它 + BroadcastRepaint() 即可全界面换色。
    void ApplyTheme();
    // 通知所有顶层窗口重新读配色并重绘（含 LookAndFeel 变更）。
    static void BroadcastRepaint();

    void drawButtonBackground (juce::Graphics& g, juce::Button& button,
                               const juce::Colour& background_colour,
                               bool should_draw_highlighted,
                               bool should_draw_down) override;

    // 第 111 轮：V4 默认标题栏用固定 ColourScheme::widgetBackground，
    // 换预设永远是一块深色（用户截图里设置窗口的深色标题栏）。
    void drawDocumentWindowTitleBar (juce::DocumentWindow& window, juce::Graphics& g,
                                     int w, int h, int titleSpaceX, int titleSpaceW,
                                     const juce::Image* icon,
                                     bool drawTitleTextOnLeft) override;

    // 三颗标题栏按钮：JUCE 内置 GlassWindowButton 会自绘一块固定深色底，
    // 亮色预设下像贴了块膏药。换成按主题绘制的按钮。
    juce::Button* createDocumentWindowButton (int buttonType) override;

    // 按钮形状（其他绘制路径也会用到：ComboBox 的箭头按钮等）。
    static juce::Path MakeButtonShape (juce::Rectangle<float> bounds, float radius);
};

} // namespace august::ui
