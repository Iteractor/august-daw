#pragma once

#include <JuceHeader.h>

#include <functional>
#include <vector>

//==============================================================================
// 第 140 轮（用户："让打开程序时显示一个最近打开列表，可以直接双击打开那个工程。
// 可以在那里找到没有被保存就被关闭的工程和崩溃恢复用工程"）。
//
// 为什么用面板而不是弹窗：
//   · 旧实现是启动时一个 AlertWindow「上次运行没有正常退出」—— 只要是"改了没存
//     就关窗口"这种完全正常的操作也会弹，用户会以为程序崩了；
//   · 弹窗只能问一件事（恢复 / 丢弃），既看不到最近工程，也不能挑。
// 现在启动时直接列一张表：最近工程、未保存就关闭的工程、崩溃恢复的工程都在里面，
// 双击即开，不看就点"关闭"（什么都不做）。
//
// 设计边界：这个面板**只负责"选"**，打开动作由 MainComponent 注入的回调执行
// （它才拥有模型/引擎，也知道怎么走加载流程）。
//==============================================================================
namespace august::ui {

struct StartupEntry
{
    enum class Kind
    {
        kRecent,     // 普通最近工程（文件在磁盘上）
        kUnsaved,    // 上次"没保存就关了"的恢复快照
        kCrash       // 上次进程没有正常退出留下的恢复快照
    };

    Kind kind = Kind::kRecent;
    juce::File file;        // 要打开的文件（kRecent = 工程本身；其余 = 恢复快照）
    juce::File original;    // 恢复快照对应的原工程（可能为空）
    juce::String title;     // 显示名
    juce::String path;      // 显示路径
    juce::String when;      // 时间（最近工程用文件修改时间）
};

class StartupPanel final : public juce::Component,
                           private juce::ListBoxModel
{
public:
    StartupPanel (std::vector<StartupEntry> entries,
                  std::function<void (const StartupEntry&)> on_open,
                  std::function<void()> on_new_project,
                  std::function<void()> on_browse,
                  std::function<void()> on_close,
                  // 第 167 轮（用户："让我可以在主界面删除工程记录（不真实删除文件）"）：
                  // 右键某条"最近工程"→ 从记录里移除。回调里只改 AppSettings 的
                  // 最近工程列表，**绝不碰磁盘上的工程文件**。
                  std::function<void (const StartupEntry&)> on_remove_record = nullptr);

    ~StartupPanel() override;

    void paint (juce::Graphics& g) override;
    void resized() override;
    void parentSizeChanged() override;

    int getNumRows() override;
    void paintListBoxItem (int row, juce::Graphics& g,
                           int width, int height, bool row_is_selected) override;
    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override;
    void returnKeyPressed (int row) override;
    // 第 154 轮：ListBox 的选中变化走 ListBoxModel 虚函数（ListBox 本身没有回调成员）。
    void selectedRowsChanged (int last_row_selected) override;
    // 第 167 轮：右键 = 从记录中移除（只对"最近工程"有效，恢复快照删了就没意义）。
    void listBoxItemClicked (int row, const juce::MouseEvent& event) override;

    // 探针用：条目数量与第 i 条的标题（不打开任何文件）。
    int DebugNumEntries() const noexcept { return (int) _entries.size(); }
    juce::String DebugEntryTitle (int index) const;

    // 第 143 轮（用户："开启界面要有打开按钮"）：
    // 底栏原来把"提示 + 关闭 + 新建 + 打开"四个东西挤在一行 576px 里，
    // removeFromRight 到最后只剩 78px → 按钮文字被截成"打开其…"，看起来像没有按钮。
    // 现在提示单独一行、按钮单独一行，打开是最大的那个。
    struct DebugButtonBoxes
    {
        int open_w = 0, open_h = 0;
        int open_selected_w = 0, open_selected_h = 0;
        int new_w = 0, new_h = 0;
        int has_text_ellipsis = 0;   // 1 = 文字放不下（按字号估宽）
    };
    DebugButtonBoxes DebugGetButtonBoxes() const;
    // 第 154 轮（用户："开始界面要有一个按钮能打开选中的工程"）：
    // 探针用 —— 当前「打开选中工程」按钮是否可用。
    bool DebugOpenSelectedEnabled() const noexcept { return _open_selected_button.isEnabled(); }
    // 探针用：模拟"选中第 row 行"与"点一下打开选中工程"（不经过真实鼠标，
    // 但走的是同一条 onClick 路径 —— 否则测不到按钮接的是哪一行）。
    void DebugSelectRow (int row);
    void DebugClickOpenSelected();
    int DebugSelectedRow() const { return _list.getSelectedRow(); }
    // 第 176 轮（探针）：右键菜单——所有条目（最近 / 未保存 / 崩溃恢复）都必须
    // 给出"删除记录"项；并返回该项文字。
    bool DebugRowHasRemoveMenu (int row) const;
    juce::String DebugRowRemoveMenuText (int row) const;

private:
    void OpenRow (int row);
    juce::PopupMenu BuildRowMenu (int row) const;
    // 第 154 轮：列表选中项变化时刷新「打开选中工程」的可用状态。
    void UpdateOpenSelectedButton();

    std::vector<StartupEntry> _entries;
    std::function<void (const StartupEntry&)> _on_open;
    std::function<void()> _on_new_project;
    std::function<void()> _on_browse;
    std::function<void()> _on_close;
    std::function<void (const StartupEntry&)> _on_remove_record;

    juce::ListBox _list { "startup", this };
    // 第 154 轮：打开"列表里选中的那一个"（双击之外的显式入口）。
    juce::TextButton _open_selected_button { juce::String (u8"打开选中工程") };
    juce::TextButton _browse_button { juce::String (u8"打开工程…") };
    juce::TextButton _new_button { juce::String (u8"新建工程") };
    juce::TextButton _close_button { juce::String (u8"关闭") };
    juce::Label _hint;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StartupPanel)
};

} // namespace august::ui
