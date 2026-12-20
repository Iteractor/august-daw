#pragma once

#include <JuceHeader.h>

namespace august::ui {

//==============================================================================
// 第 79 轮：各窗口右上角的「书」按钮 —— 点一下直接打开使用说明书并跳到本节。
//
// 为什么自己画：JUCE 默认字体里没有书本 emoji（Windows 上经常画成方块），
// 所以用 Path 画一本打开的书：两个书页 + 中间书脊。
// 视觉上刻意做得**低调**：无边框、悬停才出现底色，不抢界面。
//==============================================================================
class ManualButton final : public juce::Button
{
public:
    // 第 122 轮：auto_place_top_right = true 时按钮自己跟随父组件尺寸定位到右上角
    //（parentSizeChanged / parentHierarchyChanged），宿主窗口不必改 resized。
    // 默认 false，保持已有 8 个窗口的行为不变。
    explicit ManualButton (juce::String manual_section, bool auto_place_top_right = false);

    void parentSizeChanged() override;
    void parentHierarchyChanged() override;
    void PlaceTopRight();

    void paintButton (juce::Graphics& g, bool should_draw_highlighted,
                      bool should_draw_down) override;

    // 图标本身的大小（不含外边距）。
    static constexpr int kIconSize = 15;
    static constexpr int kPreferredSize = 22;

private:
    juce::String _section;
    bool _auto_place = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ManualButton)
};

} // namespace august::ui
