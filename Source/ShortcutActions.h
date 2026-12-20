#pragma once
//==============================================================================
// 第 174 轮（重构）：快捷键动作表的**唯一来源**。
//   · 快捷键设置面板（展示 / 捕获 / 恢复默认）与主窗口分发（HandleConfiguredShortcut）
//     以前各抄一份动作列表，默认键还只存在于界面里 —— 用户没改过的动作其实按默认键
//     没反应。现在统一从这张表读：默认键、显示名、动作 key 一处维护。
//==============================================================================
#include <JuceHeader.h>
#include <vector>

namespace august
{

struct ShortcutActionInfo
{
    juce::String key;
    juce::String label;
    juce::String default_key;
};

const std::vector<ShortcutActionInfo>& GetShortcutActions();
juce::String GetShortcutDefaultKey (const juce::String& action);

} // namespace august
