#pragma once

#include <JuceHeader.h>

#include <functional>
#include <memory>
#include <vector>

namespace august::ui
{

//==============================================================================
// 标签页式单窗口工作区。
// · 固定四块区域：左侧资源 / 底部混音 / 右侧检视 / 中央编辑；
// · 每块区域里装若干标签页，区域可横向（并排）或纵向（上下）排布；
// · 标签页只显示标题条（折叠）、在区域里撑满（双击标题/菜单）、拖到别的区域；
// · 区域之间的分割线、区域内的标签分隔线都能拖。
// 内容组件由调用方持有（通常是隐藏的 DocumentWindow 壳），本类只管摆放。
//==============================================================================
class TabbedShell final : public juce::Component
{
public:
    TabbedShell();
    ~TabbedShell() override;

    // 常驻的主编辑区（不可关闭）。
    void setMainContent (juce::Component* content, const juce::String& title = juce::String (u8"主编辑区"));

    // 打开或激活一个工具标签页。home = "left" / "bottom" / "right" / "center"。
    // stretch = true：打开后在所属区域里撑满；false：只激活，不撑满。
    // onCloseRequest：用户点标签页关闭按钮时触发（调用方负责真正关闭并调用 closeTab）。
    void openTab (const juce::String& type, const juce::String& title, juce::Component* content,
                  const juce::String& home, bool stretch, bool closable,
                  std::function<void()> onCloseRequest);

    // 摘掉标签页并把内容组件从本壳上取下（不触发 onCloseRequest）。
    void closeTab (const juce::String& type);

    void activateTab (const juce::String& type, bool stretch);
    // 联动触发标签页时标题条闪两下（也可单独调用）。
    void flashTab (const juce::String& type);
    bool isTabFlashing (const juce::String& type) const;
    // 探针：动画状态 / 标题条方向 / 标题条厚度。
    bool isLayoutAnimating() const noexcept;
    bool isTabHeaderVertical (const juce::String& type) const;
    int getTabHeaderThickness (const juce::String& type) const;
    // 探针：标题条背景/文字颜色（验证"统一中性色、不用蓝"）。
    juce::Colour getTabHeaderBackgroundColour (const juce::String& type) const;
    juce::Colour getTabHeaderTextColour (const juce::String& type) const;
    // 模拟用户点了标签页的关闭按钮：异步触发 onCloseRequest（没有回调就直接关掉）。
    void requestCloseTab (const juce::String& type);
    void toggleCollapse (const juce::String& type);
    bool hasTab (const juce::String& type) const;
    juce::Component* getTabContent (const juce::String& type) const;

    // 布局记忆（JSON 字符串）。恢复时先应用到已有标签页，之后打开的会按记住的状态应用。
    juce::String saveLayoutState() const;
    void restoreLayoutState (const juce::String& state);
    void resetLayoutToDefault();

    //--------------------------------------------------------------------------
    // 浏览器区域不再固定四个 —— 可在设置里新增 / 删除 / 改名 /
    // 改停靠边（left/right/top/bottom，中央永远保留）/ 调整顺序，并支持预设。
    //--------------------------------------------------------------------------
    struct BrowserInfo
    {
        juce::String id, title, dock;
        bool horizontal = true;
    };
    std::vector<BrowserInfo> getBrowserInfos() const;
    bool hasBrowser (const juce::String& browser_id) const;
    juce::String getBrowserTitle (const juce::String& browser_id) const;
    juce::String getBrowserDock (const juce::String& browser_id) const;
    juce::String addBrowser (const juce::String& title, const juce::String& dock, bool horizontal);
    bool removeBrowser (const juce::String& browser_id);
    bool renameBrowser (const juce::String& browser_id, const juce::String& title);
    bool setBrowserDock (const juce::String& browser_id, const juce::String& dock);
    bool moveBrowser (const juce::String& browser_id, int delta);
    void applyBrowserPreset (const juce::String& preset_id);

    //--------------------------------------------------------------------------
    // 探针用查询
    juce::String getMaximizedType() const;
    // 快捷键「顶满标签页 / 顶满浏览器」用的当前标签与区域。
    juce::String getActiveTabType() const;
    juce::String getActiveBrowserId() const;
    void toggleTabMaximized (const juce::String& type);
    juce::String getTabBrowser (const juce::String& type) const;
    bool isTabCollapsed (const juce::String& type) const;
    bool isTabMaximized (const juce::String& type) const;
    int getNumTabs() const;
    int getNumTabsInBrowser (const juce::String& browser_id) const;
    bool isBrowserHorizontal (const juce::String& browser_id) const;
    float getSplitRatio (int which) const;   // 0=上下 1=左右 2=中右
    juce::Rectangle<int> getBrowserBounds (const juce::String& browser_id) const;
    juce::Rectangle<int> getTabBounds (const juce::String& type) const;
    // 模拟：把标签页移到指定区域末尾（探针/右键菜单共用）。
    void moveTabToBrowser (const juce::String& type, const juce::String& browser_id);
    void setBrowserHorizontal (const juce::String& browser_id, bool horizontal);
    // 设置里改了工具的默认浏览器后，丢掉布局记忆里该工具旧的归属区域。
    void forgetSavedTabHome (const juce::String& type);
    // 联动打开需要一定宽度的面板（如设置）时，若所属侧栏被拖得太窄，
    // 自动把它恢复到 min_px，避免标签栏挤成省略/藏到溢出菜单里。
    void ensureBrowserMinWidth (const juce::String& browser_id, int min_px);

    // 把一个浏览器全屏（只留这个浏览器的内容，Esc 或右键菜单退出）。
    void setBrowserFullscreen (const juce::String& browser_id, bool fullscreen);
    bool isBrowserFullscreen() const;
    juce::String getBrowserFullscreenId() const;
    // 区域优先级 —— false（默认）= 顶底优先（顶/底横跨全宽）；
    // true = 左右优先（左右侧栏通高，顶部/底部只占中间列）。
    void setSidesFirst (bool sides_first);
    bool isSidesFirst() const noexcept;

    bool keyPressed (const juce::KeyPress& key) override;
    void resized() override;
    void paint (juce::Graphics& g) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;

private:
    struct Impl;
    std::unique_ptr<Impl> _impl;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TabbedShell)
};

} // namespace august::ui
