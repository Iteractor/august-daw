#pragma once

#include <JuceHeader.h>

#include <functional>
#include <vector>

namespace august {

//==============================================================================
// 第 54 轮（用户要求"顶部栏的部分按钮划到一块，可以折叠，目前太乱"）：
// **可折叠工具组** —— 顶栏 / 钢琴窗工具条共用。
//
// 为什么不是"把按钮藏进菜单"：
//   菜单要点两下才到，而工具条上的按钮是高频操作。折叠只是"平时收起、
//   需要时一键展开"，展开后布局与原来完全一样（不改变任何肌肉记忆）。
//
// ★ 设计约束：**不转移子控件所有权**。子控件仍是宿主类的成员（按值持有），
//   ToolGroup 只负责"展开状态 + 期望宽度 + 在宿主坐标系里排布 + 可见性"。
//   否则 JUCE 的父子双重析构会把按钮 delete 两次（ToolGroup 析构删一次、
//   宿主成员析构又删一次）。
//
// 使用方式：
//   _group_input.Init (&_group_input_header, "input", u8"输入", IsToolGroupExpanded ("input"));
//   _group_input.AddChild (&_midi_in_button, 74);
//   _group_input.AddChild (&_metronome_button, 64);
//   // resized() 里：
//   int x = left;
//   for (auto* g : { &_group_input, &_group_files })
//       x += g->LayoutIn (*this, { x, top, 10000, height });
//==============================================================================
class ToolGroup final
{
public:
    ToolGroup() = default;

    // header = 宿主持有的头部按钮（点击切换折叠）；display = 显示名（如"输入"）。
    void Init (juce::Button* header, const juce::String& name,
               const juce::String& display, bool expanded);

    // 注册子控件（不转移所有权）与它的固定宽度。
    void AddChild (juce::Component* child, int width);

    void SetExpanded (bool expanded, bool notify = true);
    bool IsExpanded() const noexcept { return _expanded; }

    // 当前状态下的期望宽度（父组件据此分配空间）。
    int GetPreferredWidth() const noexcept;

    // 第 83 轮 A18：展开但空间不足时实际要占的宽度（组头 + ⋮ 溢出按钮）。
    // 宿主据此给「放不下」的组只留一小块，后面的组才不会被吃光。
    int GetCollapsedWidth() const noexcept;

    // 在宿主坐标系里排布（area 的 x/y 为组的左上角，height 为可用高度）。
    // 返回实际占用宽度。
    int LayoutIn (juce::Component& host, juce::Rectangle<int> area);

    const juce::String& GetName() const noexcept { return _name; }

    // 组内控件的可读名称（宿主用来生成头部提示，让折叠状态也可发现）。
    std::vector<juce::String> GetContents() const;

    // 展开状态变化（宿主用它持久化；初始化时不会触发）。
    std::function<void (bool expanded)> OnExpandedChanged;

private:
    void UpdateHeader();
    // 第 83 轮 A18：列出被隐藏的子控件，点击触发同一个 onClick。
    void ShowOverflowMenu();

    juce::String _name;
    juce::String _display;
    bool _expanded = true;
    juce::Button* _header = nullptr;
    // 第 83 轮：溢出按钮由 ToolGroup 自己按值持有（JUCE Component 不拥有子组件，
    // 不会与宿主双重析构），只在「展开且放不下」时挂到宿主并显示。
    juce::TextButton _overflow_button;
    bool _overflow_added = false;

    struct Entry
    {
        juce::Component* child = nullptr;
        int width = 0;
    };
    std::vector<Entry> _entries;

    static constexpr int kGap = 5;
    static constexpr int kHeaderUnit = 12;   // 每个字符约 12px
    // 第 83 轮 A18：窄窗口溢出按钮的宽度。
    static constexpr int kOverflowWidth = 22;
    // 第 66 轮：30 → 42。头部文字是「▾ + 空格 + 组名」，30 只够放下组名，
    // 结果「▾ 录制」被挤成两行（截图实锤）。这里预留箭头与内边距。
    static constexpr int kHeaderBase = 42;
};

} // namespace august
