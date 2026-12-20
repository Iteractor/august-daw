#pragma once
//==============================================================================
// 快捷键自定义面板（第 162 轮，用户 #11）。
// 每行 = 一个动作 + 当前键（"Space" / "Ctrl+M"…）。
// 点「改…」后直接按键即可捕获；「恢复默认」清掉覆盖。
// 存储走 AppSettings（Get/SetShortcutOverride），重启后仍在。
//==============================================================================

#include <JuceHeader.h>

namespace august
{
class ShortcutSettingsWindow final : public juce::DocumentWindow
{
public:
    ShortcutSettingsWindow (std::function<void()> on_closed);
    ~ShortcutSettingsWindow() override;
    void closeButtonPressed() override;

    juce::Component* DebugGetContent() noexcept;
    int DebugGetRowCount() const noexcept;
    juce::String DebugGetRowText (int row) const;

private:
    class Content;
    Content* _content = nullptr;
    std::function<void()> _on_closed;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ShortcutSettingsWindow)
};
} // namespace august
