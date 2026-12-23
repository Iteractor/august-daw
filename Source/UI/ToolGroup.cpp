#include "ToolGroup.h"
#include "UiAnim.h"
#include "UI/Theme.h"   // 配色统一后用到主题槽位

namespace august {

void ToolGroup::Init (juce::Button* header, const juce::String& name,
                      const juce::String& display, bool expanded)
{
    _header = header;
    _name = name;
    // A2：组头文字里的小白点 / 箭头装饰一律去掉 —— 显示名只留纯组名。
    // 宿主万一传了带前缀的名字，这里也统一清洗（所有组头共用同一入口）。
    _display = display.trim();
    for (const auto& deco : { juce::String (u8"• "), juce::String (u8"· "),
                              juce::String (u8"● "), juce::String (u8"▸ "),
                              juce::String (u8"▾ ") })
        if (_display.startsWith (deco))
            _display = _display.substring (deco.length()).trim();
    _expanded = expanded;

    // A18：窄窗口放不下时用这颗「⋮」把被藏起来的按钮列进菜单。
    _overflow_button.setButtonText (juce::String (u8"⋮"));
    _overflow_button.setTooltip (juce::String (u8"这一组放不下的按钮都在这里"));
    _overflow_button.setWantsKeyboardFocus (false);
    august::ui::Theme::BindColour (_overflow_button, juce::TextButton::buttonColourId, august::ui::ThemeSlot::control_bg);
    _overflow_button.onClick = [this] { ShowOverflowMenu(); };
    _overflow_button.setVisible (false);

    UpdateHeader();
}

void ToolGroup::AddChild (juce::Component* child, int width)
{
    if (child == nullptr)
        return;
    Entry e;
    e.child = child;
    e.width = width;
    _entries.push_back (e);
    child->setVisible (_expanded);
}

void ToolGroup::SetExpanded (bool expanded, bool notify)
{
    if (_expanded == expanded)
        return;
    _expanded = expanded;
    UpdateHeader();

    // 收起：立刻隐藏（让位要快，用户是在腾地方）。
    // 展开：先让宿主重排（OnExpandedChanged -> resized -> LayoutIn 把子控件摆好），
    // 再对每个子控件做「淡入 + 左移 6px」——这才是"东西滑出来了"的观感。
    if (! _expanded)
    {
        for (const auto& e : _entries)
            if (e.child != nullptr)
                e.child->setVisible (false);
    }

    if (notify && OnExpandedChanged)
        OnExpandedChanged (_expanded);

    if (_expanded)
    {
        for (const auto& e : _entries)
            if (e.child != nullptr && e.child->isVisible())
                august::ui::FadeInChild (*e.child, 150, 6);
    }
}

void ToolGroup::UpdateHeader()
{
    if (_header == nullptr)
        return;
    // A2：所有组头都不再画 ▾/▸/• 这类装饰，按钮文字就是纯组名。
    // 折叠状态仍靠「子控件是否可见」+ 头部 tooltip（点击展开/收起）表达。
    _header->setButtonText (_display);
}

// A18：展开但放不下时，本组只占「组头 + ⋮」这一小块。
int ToolGroup::GetCollapsedWidth() const noexcept
{
    const int header_width = kHeaderBase + (int) _display.length() * kHeaderUnit;
    return header_width + (_expanded ? kOverflowWidth : 0);
}

// A18：空间不够时被隐藏的子控件不再"凭空消失"，全部列进弹出菜单。
void ToolGroup::ShowOverflowMenu()
{
    juce::PopupMenu menu;
    for (int i = 0; i < (int) _entries.size(); ++i)
    {
        auto* child = _entries[(size_t) i].child;
        if (child == nullptr)
            continue;
        juce::String text;
        if (auto* button = dynamic_cast<juce::Button*> (child))
            text = button->getButtonText();
        else if (auto* label = dynamic_cast<juce::Label*> (child))
            text = label->getText();
        if (text.isEmpty())
            text = juce::String (u8"（控件）");
        // 非按钮（Label / Slider 等）只列出来做说明，不 pretending 能点。
        menu.addItem (i + 1, text, dynamic_cast<juce::Button*> (child) != nullptr, false);
    }

    // 菜单回调里不同步销毁 / 触发组件动作：结果统一推到下一次消息循环。
    juce::Component* menu_target = _header != nullptr ? _header
        : (! _entries.empty() ? _entries.front().child : nullptr);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (menu_target), [this] (int result)
    {
        if (result <= 0 || result > (int) _entries.size())
            return;
        auto* button = dynamic_cast<juce::Button*> (_entries[(size_t) (result - 1)].child);
        if (button == nullptr)
            return;
        juce::MessageManager::callAsync ([button]
        {
            if (button != nullptr)
                button->triggerClick();   // 与直接点按钮同一个 onClick（含 toggle 态）
        });
    });
}

int ToolGroup::GetPreferredWidth() const noexcept
{
    int width = kHeaderBase + (int) _display.length() * kHeaderUnit;
    if (_expanded && ! _entries.empty())
    {
        for (const auto& e : _entries)
            width += (e.width > 0 ? e.width : 0) + kGap;
        width += kGap;
    }
    return width;
}

std::vector<juce::String> ToolGroup::GetContents() const
{
    std::vector<juce::String> names;
    for (const auto& e : _entries)
    {
        if (e.child == nullptr)
            continue;
        juce::String text;
        if (auto* button = dynamic_cast<juce::Button*> (e.child))
            text = button->getButtonText();
        else if (auto* label = dynamic_cast<juce::Label*> (e.child))
            text = label->getText();
        if (text.isNotEmpty())
            names.push_back (text);
    }
    return names;
}

int ToolGroup::LayoutIn (juce::Component& host, juce::Rectangle<int> area)
{
    const int header_width = kHeaderBase + (int) _display.length() * kHeaderUnit;
    const bool fits = area.getWidth() >= GetPreferredWidth();
    // A18：只有「展开 + 空间不足」才算被挤掉，才需要溢出菜单。
    const bool need_overflow = _expanded && ! fits;

    // 溢出按钮按值挂在 ToolGroup 上，只 addAndMakeVisible 一次；
    // JUCE Component 不拥有子组件，不会与 ToolGroup 成员双重析构。
    if (! _overflow_added)
    {
        host.addAndMakeVisible (_overflow_button);
        _overflow_added = true;
    }
    _overflow_button.setVisible (need_overflow);

    if (_header != nullptr)
        _header->setBounds (area.removeFromLeft (header_width));
    if (need_overflow)
        _overflow_button.setBounds (area.removeFromLeft (kOverflowWidth).reduced (2, 0));

    if (! _expanded || ! fits)
    {
        for (const auto& e : _entries)
            if (e.child != nullptr)
                e.child->setVisible (false);
        return header_width + (need_overflow ? kOverflowWidth : 0);
    }

    for (const auto& e : _entries)
    {
        if (e.child == nullptr)
            continue;
        e.child->setVisible (true);
        e.child->setBounds (area.removeFromLeft (e.width > 0 ? e.width : 0));
        // 窗口 resize 会重排；如果这个控件没在动画中，就把透明度拉回 1，
        // 否则动画被打断会留下一个半透明的按钮。
        if (! juce::Desktop::getInstance().getAnimator().isAnimating (e.child))
            e.child->setAlpha (1.0f);
        area.removeFromLeft (kGap);
    }
    return GetPreferredWidth();
}

} // namespace august
