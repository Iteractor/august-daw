#include "UI/StartupPanel.h"

#include "UI/Theme.h"

namespace august::ui {

namespace {

constexpr int kRowHeight = 56;

juce::String TagFor (StartupEntry::Kind kind)
{
    switch (kind)
    {
        case StartupEntry::Kind::kCrash:   return juce::String (u8"崩溃恢复");
        case StartupEntry::Kind::kUnsaved: return juce::String (u8"未保存");
        case StartupEntry::Kind::kRecent:
        default:                           return {};
    }
}

juce::Colour TagColourFor (StartupEntry::Kind kind)
{
    switch (kind)
    {
        case StartupEntry::Kind::kCrash:   return august::ui::Theme::Current().danger;
        case StartupEntry::Kind::kUnsaved: return august::ui::Theme::Current().warning;
        case StartupEntry::Kind::kRecent:
        default:                           return juce::Colours::transparentBlack;   // theme-ok: 无标记
    }
}

} // namespace

//==============================================================================
StartupPanel::StartupPanel (std::vector<StartupEntry> entries,
                            std::function<void (const StartupEntry&)> on_open,
                            std::function<void()> on_new_project,
                            std::function<void()> on_browse,
                            std::function<void()> on_close,
                            std::function<void (const StartupEntry&)> on_remove_record)
    : _entries (std::move (entries)),
      _on_open (std::move (on_open)),
      _on_new_project (std::move (on_new_project)),
      _on_browse (std::move (on_browse)),
      _on_close (std::move (on_close)),
      _on_remove_record (std::move (on_remove_record))
{
    setInterceptsMouseClicks (true, true);
    setAlwaysOnTop (true);

    _list.setRowHeight (kRowHeight);
    _list.setMultipleSelectionEnabled (false);
    _list.setColour (juce::ListBox::backgroundColourId,
                     juce::Colours::transparentBlack);   // theme-ok: 卡片自己画底
    _list.setColour (juce::ListBox::outlineColourId,
                     juce::Colours::transparentBlack);   // theme-ok: 不要列表框描边
    _list.setOutlineThickness (0);
    _list.selectRow (0);
    addAndMakeVisible (_list);

    _hint.setText (juce::String (u8"单击选中、双击打开；右键可删除记录。"
                                 u8"带标记的是上次没有正常收尾的工程。"),
                   juce::dontSendNotification);
    _hint.setJustificationType (juce::Justification::centredLeft);
    august::ui::Theme::BindColour (_hint, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    _hint.setFont (august::ui::UiFontOptions (12.0f));
    addAndMakeVisible (_hint);

    _browse_button.onClick = [this]
    {
        if (_on_browse)
            _on_browse();
    };
    // 第 154 轮（用户："开始界面要有一个按钮能打开选中的工程"）：
    // 双击/回车一直能开，但"选中了却没反应"对第一次用的人不明显 ——
    // 给一个显式按钮，点它就打开列表里当前高亮的那一条。
    _open_selected_button.onClick = [this]
    {
        OpenRow (_list.getSelectedRow());
    };
    _open_selected_button.setTooltip (juce::String (u8"打开列表里当前选中的工程"));
    // 第 154 轮：选中项变化 → 刷新按钮可用状态（没有选中项时灰掉，
    // 避免点了没反应）。走 ListBoxModel::selectedRowsChanged 覆写。
    // 第 144 轮（用户："打开工程…和其他按钮的字体颜色不同"）：这里曾经给主按钮
    // 单独设了 accent 文字色 —— 并排三个按钮里只有它是蓝字，一眼就是"没统一"。
    // 主次靠**尺寸**区分（200px vs 104px），颜色一律跟 LookAndFeel 走。
    _browse_button.setTooltip (juce::String (u8"选择磁盘上的 .jhost 工程文件打开"));
    _new_button.onClick = [this]
    {
        if (_on_new_project)
            _on_new_project();
    };
    _close_button.onClick = [this]
    {
        if (_on_close)
            _on_close();
    };
    for (auto* b : { &_open_selected_button, &_browse_button, &_new_button, &_close_button })
    {
        b->setWantsKeyboardFocus (false);
        addAndMakeVisible (*b);
    }
    UpdateOpenSelectedButton();
}

void StartupPanel::UpdateOpenSelectedButton()
{
    const int row = _list.getSelectedRow();
    const bool has_row = row >= 0 && row < (int) _entries.size();
    _open_selected_button.setEnabled (has_row);
    _open_selected_button.setAlpha (has_row ? 1.0f : 0.45f);
}

StartupPanel::~StartupPanel()
{
    if (auto* parent = getParentComponent())
        parent->removeChildComponent (this);
}

//==============================================================================
void StartupPanel::paint (juce::Graphics& g)
{
    // 压暗整块主界面：这是个"启动时的选择"，后面的编辑界面不该抢注意力。
    g.fillAll (august::ui::Theme::Current().window_bg.withAlpha (0.82f));

    auto card = getLocalBounds().withSizeKeepingCentre (620, 470);
    g.setColour (august::ui::Theme::Current().panel_bg);
    august::ui::FillThemeShape (g, card.toFloat(), august::ui::kCornerPanel);
    g.setColour (august::ui::Theme::Current().grid_line);
    august::ui::StrokeThemeShape (g, card.toFloat(), august::ui::kCornerPanel, 1.0f);

    auto header = card.reduced (22, 0).removeFromTop (58).withTrimmedTop (18);
    g.setColour (august::ui::Theme::Current().text);
    g.setFont (august::ui::UiFontOptions (18.0f).withStyle ("Bold"));
    g.drawText (juce::String (u8"最近打开"), header.removeFromLeft (140),
                juce::Justification::centredLeft);

    g.setColour (august::ui::Theme::Current().dim_text);
    g.setFont (august::ui::UiFontOptions (12.0f));
    g.drawText (juce::String (u8"选一个继续，或打开别的工程"),
                header, juce::Justification::centredRight);

    // 没有最近工程时列表是一片空白，用户会以为"程序没准备好"。
    if (_entries.empty())
    {
        auto content = card.reduced (22, 18);
        content.removeFromTop (40);
        content.removeFromBottom (44 + 6 + 22 + 8);
        g.setColour (august::ui::Theme::Current().dim_text.withAlpha (0.75f));
        g.setFont (august::ui::UiFontOptions (13.0f));
        g.drawFittedText (juce::String (u8"还没有打开过工程。\n点下面的「打开工程…」选一个 .jhost 文件，"
                                          u8"或「新建工程」从头开始。"),
                          content, juce::Justification::centred, 3);
    }
}

void StartupPanel::resized()
{
    auto card = getLocalBounds().withSizeKeepingCentre (620, 470);
    auto content = card.reduced (22, 18);
    content.removeFromTop (40);           // 标题

    // 两行：上 = 提示，下 = 按钮。挤一行时最后一个按钮只剩几十像素（见头文件说明）。
    auto footer = content.removeFromBottom (22 + 8 + 34 + 6);
    auto buttons = footer.removeFromBottom (34);
    footer.removeFromBottom (8);

    _list.setBounds (content);
    _list.updateContent();

    _hint.setBounds (footer);
    _hint.setText (juce::String (u8"单击选中、双击打开；右键可删除记录。"),
                   juce::dontSendNotification);

    // 第 155 轮（用户："开始界面各个按钮要大小一致"）：
    // 旧布局给四个按钮各写死一个宽度（172 / 118 / 100 / 72），一眼就能看出参差。
    // 现在平分可用宽度：等宽 + 等间距，四个按钮一个尺寸。
    // 顺序（从左到右）：打开选中工程 → 浏览磁盘 → 新建 → 关闭。
    {
        constexpr int kBtnGap = 8;
        constexpr int kBtnCount = 4;
        const int btn_w = juce::jmax (64, (buttons.getWidth() - kBtnGap * (kBtnCount - 1))
                                              / kBtnCount);
        _open_selected_button.setBounds (buttons.removeFromLeft (btn_w));
        buttons.removeFromLeft (kBtnGap);
        _browse_button.setBounds (buttons.removeFromLeft (btn_w));
        buttons.removeFromLeft (kBtnGap);
        _new_button.setBounds (buttons.removeFromLeft (btn_w));
        buttons.removeFromLeft (kBtnGap);
        _close_button.setBounds (buttons.removeFromLeft (btn_w));
    }
}

void StartupPanel::parentSizeChanged()
{
    if (auto* parent = getParentComponent())
        setBounds (parent->getLocalBounds());
}

//==============================================================================
int StartupPanel::getNumRows()
{
    return (int) _entries.size();
}

void StartupPanel::paintListBoxItem (int row, juce::Graphics& g,
                                     int width, int height, bool row_is_selected)
{
    if (row < 0 || row >= (int) _entries.size())
        return;

    const auto& entry = _entries[(size_t) row];
    auto area = juce::Rectangle<int> (0, 0, width, height).reduced (2, 2);

    g.setColour (row_is_selected ? august::ui::Theme::Current().selection
                                 : august::ui::Theme::Current().row_alt.withAlpha (0.55f));
    august::ui::FillThemeShape (g, area.toFloat(), august::ui::kCornerSmall);
    if (row_is_selected)
    {
        g.setColour (august::ui::Theme::Current().accent);
        august::ui::StrokeThemeShape (g, area.toFloat(), august::ui::kCornerSmall, 1.0f);
    }

    auto text_area = area.reduced (12, 6);
    auto right = text_area.removeFromRight (96);

    g.setColour (august::ui::Theme::Current().text);
    g.setFont (august::ui::UiFontOptions (14.0f).withStyle ("Bold"));
    g.drawText (entry.title, text_area.removeFromTop (20),
                juce::Justification::centredLeft, true);

    g.setColour (august::ui::Theme::Current().dim_text);
    g.setFont (august::ui::UiFontOptions (11.5f));
    g.drawText (entry.path, text_area.removeFromTop (16),
                juce::Justification::centredLeft, true);

    // 右侧：标记 + 时间。
    const auto tag = TagFor (entry.kind);
    g.setFont (august::ui::UiFontOptions (11.0f));
    if (tag.isNotEmpty())
    {
        auto tag_area = right.removeFromTop (18).withSizeKeepingCentre (72, 17);
        g.setColour (TagColourFor (entry.kind).withAlpha (0.22f));
        g.fillRoundedRectangle (tag_area.toFloat(), august::ui::kCornerTiny);
        g.setColour (TagColourFor (entry.kind));
        g.drawText (tag, tag_area, juce::Justification::centred, false);
    }
    g.setColour (august::ui::Theme::Current().dim_text.withAlpha (0.8f));
    g.drawText (entry.when, right.removeFromTop (18), juce::Justification::centredRight, true);
}

void StartupPanel::listBoxItemDoubleClicked (int row, const juce::MouseEvent&)
{
    OpenRow (row);
}

void StartupPanel::returnKeyPressed (int row)
{
    OpenRow (row);
}

//==============================================================================
// 第 167 轮（用户："让我可以在主界面删除工程记录（不真实删除文件，只是记录不显示）"）。
//
// 为什么用右键而不是每行放一个 "x" 按钮：这张表每行 56px 已经塞了标题 + 路径 +
// 时间 + 恢复标记，再加按钮会把路径挤成省略号；而且"删记录"是低频且带破坏感
// 的动作，藏在右键里更安全。
// 只对 kRecent 显示菜单项：崩溃 / 未保存快照删掉记录等于把唯一救兵藏起来。
//==============================================================================
void StartupPanel::listBoxItemClicked (int row, const juce::MouseEvent& event)
{
    if (row < 0 || row >= (int) _entries.size())
        return;

    // 第 176 轮（用户："打开工程界面操作设计应该这样（对所有工程，不仅仅是崩溃恢复工程）：
    // 左键单击选中，左键双击打开，右键打开菜单可以删除记录"）：
    //   · 左键：ListBox 自己完成"单击选中"，这里不再弹任何菜单；
    //   · 右键：先选中这一行，再弹菜单。**所有条目**（最近工程 / 未保存 / 崩溃恢复）
    //     都可删记录 —— 旧实现只对最近工程弹菜单，恢复条目右键毫无反应。
    if (! event.mods.isPopupMenu())
        return;

    _list.selectRow (row);

    if (_on_remove_record == nullptr)
        return;

    const auto& entry = _entries[(size_t) row];
    auto menu = BuildRowMenu (row);
    auto copy = entry;
    juce::Component::SafePointer<StartupPanel> safe (this);
    menu.showMenuAsync (
        juce::PopupMenu::Options().withTargetComponent (&_list)
            .withTargetScreenArea (juce::Rectangle<int> (event.getScreenX(),
                                                         event.getScreenY(), 1, 1)),
        [safe, copy] (int result)
        {
            if (result != 1 || safe == nullptr || safe->_on_remove_record == nullptr)
                return;
            safe->_on_remove_record (copy);
        });
}

// 第 176 轮：右键菜单独立成函数，点击路径与探针共用同一份构造，避免"探针测的
// 不是用户点的"。对**所有条目**都给"删除记录"项（最近 = 只移记录不删文件；
// 恢复快照 = 丢弃这份快照，原工程文件同样不碰）。
juce::PopupMenu StartupPanel::BuildRowMenu (int row) const
{
    juce::PopupMenu menu;
    if (row < 0 || row >= (int) _entries.size())
        return menu;
    const auto& entry = _entries[(size_t) row];
    const bool is_recent = entry.kind == StartupEntry::Kind::kRecent;
    menu.addSectionHeader (entry.title);
    menu.addItem (1, is_recent ? juce::String (u8"从记录中移除（不删除文件）")
                               : juce::String (u8"删除这条恢复记录（恢复快照会被删除）"));
    return menu;
}

bool StartupPanel::DebugRowHasRemoveMenu (int row) const
{
    return DebugRowRemoveMenuText (row).isNotEmpty();
}

juce::String StartupPanel::DebugRowRemoveMenuText (int row) const
{
    auto menu = BuildRowMenu (row);
    juce::PopupMenu::MenuItemIterator it (menu);
    while (it.next())
        if (it.getItem().itemID == 1)
            return it.getItem().text;
    return {};
}

void StartupPanel::selectedRowsChanged (int)
{
    UpdateOpenSelectedButton();
}

void StartupPanel::OpenRow (int row)
{
    if (row < 0 || row >= (int) _entries.size())
        return;
    if (_on_open)
        _on_open (_entries[(size_t) row]);
}

juce::String StartupPanel::DebugEntryTitle (int index) const
{
    if (index < 0 || index >= (int) _entries.size())
        return {};
    return _entries[(size_t) index].title;
}

void StartupPanel::DebugSelectRow (int row)
{
    // ListBox 的 selectRow 只在 totalItems 已更新（updateContent 跑过）时才生效；
    // 探针里窗口没有 peer，resized 不一定会走到，所以这里先刷一次内容。
    _list.updateContent();
    _list.selectRow (row);
    // 没有 peer 时 ListBox 不一定回调 selectedRowsChanged，显式刷新一次；
    // 有 peer 时它会自己调，重复调用是幂等的。
    UpdateOpenSelectedButton();
}

void StartupPanel::DebugClickOpenSelected()
{
    if (_open_selected_button.onClick)
        _open_selected_button.onClick();
}

StartupPanel::DebugButtonBoxes StartupPanel::DebugGetButtonBoxes() const
{
    DebugButtonBoxes out;
    out.open_w = _browse_button.getWidth();
    out.open_h = _browse_button.getHeight();
    out.open_selected_w = _open_selected_button.getWidth();
    out.open_selected_h = _open_selected_button.getHeight();
    out.new_w = _new_button.getWidth();
    out.new_h = _new_button.getHeight();

    // 按钮文字放不下时 JUCE 会画成 "打开工…"：这里按实际字体估一遍，
    // 探针据此断言"按钮够宽"，而不是只断言"按钮存在"（存在但被压扁也是 bug）。
    const juce::Font font { august::ui::UiFontOptions (14.0f) };
    const float text_w = juce::GlyphArrangement::getStringWidth (font, _open_selected_button.getButtonText());
    out.has_text_ellipsis = (text_w + 18.0f > (float) out.open_selected_w) ? 1 : 0;
    return out;
}

} // namespace august::ui
