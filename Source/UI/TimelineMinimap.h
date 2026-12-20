#pragma once
//==============================================================================
// 时间轴全局概览（第 162 轮，用户 #26）：右下角扁长条，按 `~` 显示。
// 详见 TimelineMinimap.cpp。这里只放声明，供 TimelineComponent 持有。
//==============================================================================

#include <JuceHeader.h>

namespace august
{
//==============================================================================
// 第 163 轮（用户："~ 没用"）：统一判定"这个按键是不是切换概览条"。
//   · '`'(96)  = 反引号本身的 keyCode
//   · '~'(126) = **Shift+`** 在 Windows/JUCE 下给的实际 keyCode（用户按的就是这个）
//   · 192      = VK_OEM_3（部分布局/输入法给虚拟键而不是字符）
//   · 文本字符再兜一次
// 抽成纯函数是为了能在探针里断言（MainComponent 的 keyPressed 太重，起不来）。
//==============================================================================
inline bool IsMinimapToggleKey (int key_code, juce::juce_wchar text_char) noexcept
{
    return key_code == '`' || key_code == '~' || key_code == 192
           || text_char == '`' || text_char == '~';
}

class TimelineComponent;

class TimelineMinimap final : public juce::Component
{
public:
    explicit TimelineMinimap (TimelineComponent& owner);
    ~TimelineMinimap() override = default;

    void paint (juce::Graphics& g) override;
    void mouseDown (const juce::MouseEvent& event) override;
    void mouseDrag (const juce::MouseEvent& event) override;
    void mouseUp (const juce::MouseEvent&) override;

private:
    double TotalBeats() const noexcept;
    void NavigateTo (float x);

    TimelineComponent& _owner;
    bool _dragging = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TimelineMinimap)
};
} // namespace august
