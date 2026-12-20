#include "GroupManagerWindow.h"
#include "Theme.h"

namespace august {

namespace {
//==============================================================================
// 第 84 轮⑧：与轨道栏同一套颜色弹窗 —— 旧的 CallOutBox 会被窗口边缘裁掉、
// 被列表挡住；改成固定大小的 AlertWindow（模态、总在最前）：
// ColourSelector + #RRGGBB 输入框（实时预览）。
// 确定才写回 module.colour，取消不改；输入非法时保留上一次合法颜色并给红框。
//==============================================================================
class ColourPickerComponent final : public juce::Component,
                                    private juce::ChangeListener
{
public:
    explicit ColourPickerComponent (juce::Colour initial)
        : _colour (initial)
    {
        _selector.setCurrentColour (initial, juce::dontSendNotification);
        _selector.addChangeListener (this);
        addAndMakeVisible (_selector);

        _hex.setText (initial.toDisplayString (false), juce::dontSendNotification);
        _hex.setJustification (juce::Justification::centredLeft);
        _hex.setTooltip (juce::String (u8"颜色代码：支持 #RRGGBB 或 RRGGBB"));
        _hex.onTextChange = [this] { ApplyHexText(); };
        addAndMakeVisible (_hex);

        _hint.setJustificationType (juce::Justification::centredLeft);
        _hint.setFont (august::ui::UiFontOptions (11.5f));
        addAndMakeVisible (_hint);
        SetHint (true);
    }

    juce::Colour GetColour() const noexcept { return _colour; }
    bool IsValidInput() const noexcept { return _hex_valid; }

    void resized() override
    {
        auto area = getLocalBounds();
        _selector.setBounds (area.removeFromTop (210));
        area.removeFromTop (4);
        auto row = area.removeFromTop (24);
        _hex.setBounds (row.removeFromLeft (120));
        row.removeFromLeft (8);
        _hint.setBounds (row);
    }

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override
    {
        _colour = _selector.getCurrentColour();
        _hex_valid = true;
        _syncing = true;
        _hex.setText (_colour.toDisplayString (false), juce::dontSendNotification);
        _syncing = false;
        SetHint (true);
    }

    void ApplyHexText()
    {
        if (_syncing)
            return;

        auto text = _hex.getText().trim().toUpperCase();
        if (text.startsWithChar ('#'))
            text = text.substring (1);
        const bool ok = text.length() == 6
                        && text.containsOnly ("0123456789ABCDEF");
        _hex_valid = ok;
        if (ok)
        {
            const juce::uint32 rgb = (juce::uint32) text.getHexValue32();
            _colour = juce::Colour (0xff000000u | (rgb & 0x00ffffffu));   // theme-ok: 用户数据色
            _selector.setCurrentColour (_colour, juce::dontSendNotification);
        }
        SetHint (ok);
    }

    void SetHint (bool ok)
    {
        const juce::String text = ok
            ? juce::String (u8"输入 #RRGGBB 或 RRGGBB（实时预览）")
            : juce::String (u8"\u26a0 格式不对：需要 6 位十六进制，确定不会采用这次输入");
        _hint.setText (text, juce::dontSendNotification);
        _hint.setColour (juce::Label::textColourId,
                         ok ? august::ui::Theme::Current().dim_text : august::ui::Theme::Current().danger);
        _hex.setColour (juce::TextEditor::backgroundColourId,
                        ok ? august::ui::Theme::Current().control_bg
                           : august::ui::Theme::Current().danger.withAlpha (0.18f));
        _hex.setColour (juce::TextEditor::outlineColourId,
                        ok ? august::ui::Theme::Current().grid_line : august::ui::Theme::Current().danger);
    }

    juce::ColourSelector _selector { juce::ColourSelector::showColourAtTop
                                     | juce::ColourSelector::showSliders
                                     | juce::ColourSelector::showColourspace };
    juce::TextEditor _hex;
    juce::Label _hint;
    juce::Colour _colour;
    bool _hex_valid = true;
    bool _syncing = false;
};
} // namespace

//==============================================================================
GroupManagerWindow::GroupManagerWindow (ProjectModel& model, std::function<void()> on_closed)
    : juce::DocumentWindow (juce::String (u8"编组 · August"), august::ui::Theme::GetWindowBackground(),
                            juce::DocumentWindow::allButtons),
      _on_closed (std::move (on_closed))
{
    setUsingNativeTitleBar (false);   // 第 105 轮：统一深色自绘标题栏
    setResizable (true, true);

    _content = new GroupManagerComponent (model);
    _content->OnOpenGroupMix = [this] (int group_id)
    {
        if (OnOpenGroupMix)
            OnOpenGroupMix (group_id);
    };
    // 第 28 轮：把"主组"按钮从这里转发出去（按钮本体在组管理器里）。
    _content->OnConvertMasterToGroup = [this]
    {
        if (OnConvertMasterToGroup)
            OnConvertMasterToGroup();
    };
    setContentOwned (_content, true);
    setSize (380, 440);
}

void GroupManagerWindow::closeButtonPressed()
{
    // 延迟销毁，避免在自身回调中删除自身。
    juce::MessageManager::callAsync ([on_closed = _on_closed] { on_closed(); });
}

//==============================================================================
GroupManagerWindow::GroupManagerComponent::GroupManagerComponent (ProjectModel& model)
    : _model (model), _list_model (*this)
{
    _title_label.setText (juce::String (u8"组管理"), juce::dontSendNotification);
    _title_label.setJustificationType (juce::Justification::centredLeft);
    august::ui::Theme::BindLabelTextColour (_title_label, true);
    addAndMakeVisible (_title_label);
    addAndMakeVisible (_manual_button);

    // 第 8 轮重构：组不是轨道——组的创建/重命名/删除都在这里（顶栏入口）。
    _new_button.setButtonText (u8"新建");
    _new_button.setTooltip (u8"新建一个组（不是轨道）");
    _new_button.onClick = [this] { AddNewGroup(); };
    addAndMakeVisible (_new_button);

    _rename_button.setButtonText (u8"重命名");
    _rename_button.setTooltip (u8"修改组名");
    _rename_button.onClick = [this] { RenameSelectedGroup(); };
    addAndMakeVisible (_rename_button);

    _delete_button.setButtonText (u8"删除");
    _delete_button.onClick = [this] { DeleteSelectedGroup(); };
    addAndMakeVisible (_delete_button);

    // 第 83 轮（C5）：给选中的组自由选色（写回组 colour 属性）。
    _colour_button.setButtonText (juce::String (u8"颜色…"));
    _colour_button.setTooltip (juce::String (u8"为选中的组选择颜色"));
    _colour_button.onClick = [this] { ChangeSelectedGroupColour(); };
    addAndMakeVisible (_colour_button);

    _open_mix_button.setButtonText (u8"打开混音图");
    _open_mix_button.onClick = [this]
    {
        if (_selected_row >= 0 && _selected_row < (int) _group_ids.size() && OnOpenGroupMix)
            OnOpenGroupMix (_group_ids[_selected_row]);
    };
    addAndMakeVisible (_open_mix_button);

    // 第 28 轮（用户要求）：这个按钮原来在**轨道栏顶部的工具条**上，现在挪到这里 ——
    // 它做的是"把 Master Bus 变成一个普通组"，属于"组"的操作，放在组管理器才找得到。
    _convert_master_button.setButtonText (juce::String (u8"主组→普通组"));
    _convert_master_button.setTooltip (
        juce::String (u8"把 Master Bus 变成一个普通组：所有「直接送往 Master」的轨道"
                      u8"会整体移入这个新建的组，之后可以改名/改色/挂插件/再路由"));
    _convert_master_button.onClick = [this]
    {
        if (OnConvertMasterToGroup)
            OnConvertMasterToGroup();
    };
    addAndMakeVisible (_convert_master_button);

    _list_box.setModel (&_list_model);
    addAndMakeVisible (_list_box);

    _model.AddModelListener (this);
    RefreshList();
}

GroupManagerWindow::GroupManagerComponent::~GroupManagerComponent()
{
    _model.RemoveModelListener (this);
}

void GroupManagerWindow::GroupManagerComponent::resized()
{
    auto area = getLocalBounds().reduced (8);
    {
        auto title_row = area.removeFromTop (22);
        _manual_button.setBounds (title_row.removeFromRight (
                                      august::ui::ManualButton::kPreferredSize)
                                      .withSizeKeepingCentre (
                                          august::ui::ManualButton::kPreferredSize,
                                          august::ui::ManualButton::kPreferredSize));
        _title_label.setBounds (title_row);
    }
    auto toolbar = area.removeFromTop (28);
    _new_button.setBounds (toolbar.removeFromLeft (60).reduced (2));
    _rename_button.setBounds (toolbar.removeFromLeft (80).reduced (2));
    _delete_button.setBounds (toolbar.removeFromLeft (70).reduced (2));
    _open_mix_button.setBounds (toolbar.removeFromLeft (140).reduced (2));
    // 第 28 轮：这一行放不下了，单独占第二行（宽一点，中文按钮文字要够宽）。
    auto toolbar2 = area.removeFromTop (28);
    _convert_master_button.setBounds (toolbar2.removeFromLeft (160).reduced (2));
    // 第 83 轮（C5）：这一行还有空位，把「颜色…」按钮放在主组按钮右侧。
    _colour_button.setBounds (toolbar2.removeFromLeft (90).reduced (2));
    _list_box.setBounds (area);
}

void GroupManagerWindow::GroupManagerComponent::RefreshList()
{
    // 第 154 轮（用户："在编组界面默认存在，不可删除"）：
    // Master 作为组 0 固定占第一行。GetGroupIds() 不含 0（那些"可选目标组"列表
    // 都有自己的"主总线"项），所以这里手动补在最前面。
    _model.EnsureMasterGroup();
    _group_ids.clearQuick();
    _group_ids.add (0);
    _group_ids.addArray (_model.GetGroupIds());
    _selected_row = -1;
    _list_box.updateContent();
    _list_box.repaint();
}

void GroupManagerWindow::GroupManagerComponent::AddNewGroup()
{
    auto* dialog = new juce::AlertWindow (juce::String (u8"新建组"), juce::String (u8"给组起个名字（可留空）："),
                                          juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("name", juce::String());
    dialog->addButton (u8"创建", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (u8"取消", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([this, dialog] (int result)
                                             {
                                                 if (result == 1)
                                                     _model.AddGroup (dialog->getTextEditorContents ("name"));
                                                 delete dialog;
                                             });
    dialog->enterModalState (true, callback, false);
}

void GroupManagerWindow::GroupManagerComponent::DeleteSelectedGroup()
{
    if (_selected_row < 0 || _selected_row >= (int) _group_ids.size())
        return;

    // 第 154 轮：Master（组 0）不可删除 —— 它是唯一的设备输出路径。
    // 不给"点了没反应"：明确告诉用户为什么。
    if (_group_ids[_selected_row] == 0)
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::InfoIcon, juce::String (u8"Master 不可删除"),
            juce::String (u8"Master 是主输出组（组 0）：所有不指定目标组的信号最终都"
                          u8"经过它的混音图进音频设备。可以改它的名字、颜色和里面的"
                          u8"节点，但不能删除。"));
        return;
    }

    _model.RemoveGroup (_group_ids[_selected_row]);
    RefreshList();
}

void GroupManagerWindow::GroupManagerComponent::RenameSelectedGroup()
{
    if (_selected_row < 0 || _selected_row >= (int) _group_ids.size())
        return;

    const int group_id = _group_ids[_selected_row];
    if (! _model.IsGroup (group_id))
        return;

    auto* dialog = new juce::AlertWindow (juce::String (u8"重命名组"), juce::String (u8"输入新的组名："),
                                          juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("name", _model.GetGroupName (group_id));
    dialog->addButton (u8"确定", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([this, group_id, dialog] (int result)
                                             {
                                                 if (result == 1)
                                                     _model.SetGroupName (group_id,
                                                                          dialog->getTextEditorContents ("name"));
                                                 delete dialog;
                                             });
    dialog->enterModalState (true, callback, false);
}

// 第 83 轮（C5）：给选中的组自由选色。
// grep 确认过的真实接口：轨道 SetTrackColour/GetTrackColour(无)、组
// SetGroupColour/GetGroupColour、绑定组(模块) SetModuleColour/GetModuleColour；
// 本窗口列出的是 GetGroupIds() 的 Group 节点，故写回用 SetGroupColour。
//
// 第 84 轮⑧：弹层从 CallOutBox 换成**固定大小的 AlertWindow**
//（CallOutBox 会被本窗口/列表裁掉、看起来像"点了没反应"）：
//   · 里面是 ColourSelector + #RRGGBB 输入框（实时预览）；
//   · 只有「确定」才写回模型，取消不改；输入非法不提交；
//   · AlertWindow 不拥有 addCustomComponent 的组件，销毁统一推到 callAsync。
void GroupManagerWindow::GroupManagerComponent::ChangeSelectedGroupColour()
{
    if (_selected_row < 0 || _selected_row >= (int) _group_ids.size())
        return;

    const int group_id = _group_ids[_selected_row];
    if (! _model.IsGroup (group_id))
        return;

    const auto current_colour = juce::Colour ((juce::uint32) _model.GetGroupColour (group_id));

    auto* picker = new ColourPickerComponent (current_colour);
    picker->setSize (300, 240);

    auto* dialog = new juce::AlertWindow (
        juce::String (u8"选择组颜色"),
        juce::String (u8"拖动色轮，或直接输入 #RRGGBB："),
        juce::MessageBoxIconType::NoIcon);
    dialog->addCustomComponent (picker);
    dialog->addButton (juce::String (u8"确定"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (juce::String (u8"取消"), 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::Component::SafePointer<GroupManagerComponent> safe_this (this);
    auto* callback = juce::ModalCallbackFunction::create (
        [safe_this, dialog, picker, group_id] (int result)
        {
            const bool commit = (result == 1) && picker->IsValidInput();
            const juce::Colour picked = picker->GetColour();
            juce::MessageManager::callAsync ([safe_this, dialog, picker, group_id, commit, picked]
            {
                delete dialog;
                delete picker;
                if (commit && safe_this.getComponent() != nullptr)
                    safe_this->_model.SetGroupColour (group_id, (int) picked.getARGB());
            });
        });
    dialog->enterModalState (true, callback, false);
}

void GroupManagerWindow::GroupManagerComponent::GroupListBoxModel::paintListBoxItem (
    int row, juce::Graphics& g, int width, int height, bool selected)
{
    if (selected)
    {
        g.setColour (august::ui::Theme::Current().selection);
        g.fillRect (0, 0, width, height);
    }

    // 第 83 轮（C5）：左侧色条显示组颜色，选完颜色能立刻在列表里看到。
    g.setColour (juce::Colour ((juce::uint32) _owner._model.GetGroupColour (_owner._group_ids[row])));
    g.fillRect (0, 0, 5, height);

    g.setColour (august::ui::Theme::Current().text);
    g.setFont (august::ui::UiFontOptions (13.0f));

    juce::String name = _owner._model.GetGroupName (_owner._group_ids[row]);
    if (name.isEmpty())
        name = juce::String (u8"分组？");
    if (_owner._group_ids[row] == 0)
        name += juce::String (u8"（主输出 · 不可删除）");
    g.drawText (name, juce::Rectangle<int> (6, 0, width - 12, height),
                juce::Justification::centredLeft);

    // 提示双击打开混音窗口。
    g.setColour (august::ui::Theme::Current().dim_text);
    g.setFont (august::ui::UiFontOptions (10.0f));
    g.drawText (juce::String (u8"双击打开混音图"), juce::Rectangle<int> (width - 130, 0, 126, height),
                juce::Justification::centredRight);
}

} // namespace august
