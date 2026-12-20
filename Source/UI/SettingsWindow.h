#pragma once

#include <JuceHeader.h>
#include "Model/ProjectModel.h"

namespace august {

class AudioEngine;
class SettingsContent;   // 内容组件定义在 .cpp（只被本窗口使用）

// 第 171 轮（用户："让浏览器布局可以改（在设置里）"）：
// 「布局」栏目用到的工具条目 + 回调（具体实现在 MainComponent，窗口只负责展示）。
struct BrowserLayoutTool
{
    juce::String type;
    juce::String title;
    juce::String home;
};

// 第 173 轮：浏览器区域列表条目（可增删 / 改名 / 改停靠边 / 调顺序）。
struct BrowserLayoutInfo
{
    juce::String id, title, dock;   // dock: left / right / top / bottom / center
    bool horizontal = true;
    bool can_delete = true;
};

struct BrowserLayoutPreset
{
    juce::String id, title;
};

struct BrowserLayoutCallbacks
{
    std::function<std::vector<BrowserLayoutInfo>()> list_browsers;
    std::function<void (const juce::String& browser_id, bool horizontal)> set_browser_horizontal;
    std::function<juce::String (const juce::String& title, const juce::String& dock, bool horizontal)> add_browser;
    std::function<void (const juce::String& browser_id)> remove_browser;
    std::function<void (const juce::String& browser_id, const juce::String& title)> rename_browser;
    std::function<void (const juce::String& browser_id, const juce::String& dock)> set_browser_dock;
    std::function<void (const juce::String& browser_id, int delta)> move_browser;
    std::function<std::vector<BrowserLayoutPreset>()> list_presets;
    std::function<void (const juce::String& preset_id)> apply_preset;
    std::function<std::vector<juce::String>()> list_schemes;
    std::function<void (const juce::String& name)> save_scheme;
    std::function<void (const juce::String& name)> apply_scheme;
    std::function<void (const juce::String& name)> delete_scheme;
    std::function<juce::String (const juce::String& type)> get_home;
    std::function<void (const juce::String& type, const juce::String& home)> set_home;
    std::function<void()> reset_layout;
    std::function<std::vector<BrowserLayoutTool>()> list_tools;
    // 第 175 轮：区域优先级（false = 顶底优先；true = 左右通高优先）
    std::function<bool()> get_sides_first;
    std::function<void (bool)> set_sides_first;
};

//==============================================================================
// 设置窗口（第 33 轮，用户要求："添加一个设置界面，可以设置基本内容和 midi 设备（分栏目）"）
//
// 两个栏目（TabbedComponent）：
//   ① 常规    —— 力度曲线 / 节拍器默认值 / 主输出音量；
//   ② MIDI 设备 —— 可用设备勾选（多设备）、热插拔刷新、实时活动指示、
//                  以及 **MIDI Learn**（把某个 CC 绑到内部参数上）。
//
// 所有改动"立即生效 + 立即持久化"（写 %APPDATA%/August/August.settings），
// 没有"确定/取消"—— 设置项都是可逆的小改动，不存在需要撤销的批量操作。
class SettingsWindow final : public juce::DocumentWindow
{
public:
    // 第 170 轮：MCP 的两个入口（配置 / 说明）从菜单搬回设置，另加即时生效回调。
    SettingsWindow (AudioEngine& engine, ProjectModel& model,
                    std::function<void()> on_closed,
                    std::function<juce::String()> make_mcp_config = {},
                    std::function<void()> open_mcp_manual = {},
                    std::function<void()> apply_mcp_settings = {},
                    BrowserLayoutCallbacks layout = {});
    ~SettingsWindow() override;

    void closeButtonPressed() override;

    // 打开时调用：把设置里记的设备列出来（供内容组件刷新）。
    void RefreshFromEngine();

    // 第 108 轮（截图探针）：切到指定栏目（0 = 常规 / 1 = 主题 / 2 = MIDI 设备）。
    void DebugSelectTab (int index);
    // 第 175 轮：区域优先级（左右优先 / 顶底优先）。
    void DebugSetLayoutSidesFirst (bool sides_first);
    bool DebugLayoutSidesFirst() const;
    void DebugScrollTheme (int y);
    // 第 171 轮探针：读「布局」栏当前显示的区域方向与工具归属 + 走控件路径改值。
    juce::String DebugLayoutSummary() const;
    void DebugSetLayoutOrientation (int region_index, bool horizontal);
    void DebugSetLayoutToolHome (const juce::String& type, int home_id);
    void DebugSetLayoutToolHomeString (const juce::String& type, const juce::String& home);
    void DebugClickResetLayout();
    // 第 173 轮探针：浏览器区域管理 / 预设 / 命名方案（都走面板真实控件路径）。
    juce::String DebugBrowserSummary() const;
    void DebugAddBrowser (const juce::String& title, const juce::String& dock, bool horizontal);
    void DebugRemoveBrowser (const juce::String& id);
    void DebugRenameBrowser (const juce::String& id, const juce::String& title);
    void DebugSetBrowserDock (const juce::String& id, const juce::String& dock);
    void DebugMoveBrowser (const juce::String& id, int delta);
    void DebugApplyPreset (const juce::String& preset_id);
    juce::String DebugSchemeSummary() const;
    void DebugSaveScheme (const juce::String& name);
    void DebugApplyScheme (const juce::String& name);
    void DebugDeleteScheme (const juce::String& name);

private:
    std::function<void()> _on_closed;
    SettingsContent* _content = nullptr;   // 生命周期由 setContentOwned 持有

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SettingsWindow)
};

} // namespace august
