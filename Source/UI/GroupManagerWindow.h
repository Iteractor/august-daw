#pragma once

#include <JuceHeader.h>

#include "ManualButton.h"
#include "Model/ProjectModel.h"

namespace august {

//==============================================================================
// 组管理器窗口（第 5 轮；第 8 轮重构）：组不是轨道——组的创建/重命名/删除/
// 打开组混音窗口都在这里完成。组管理界面位于顶栏（导入导出区域）。
class GroupManagerWindow final : public juce::DocumentWindow
{
public:
    GroupManagerWindow (ProjectModel& model, std::function<void()> on_closed);
    void closeButtonPressed() override;

    // 打开指定组的混音（路由）窗口（MainComponent 注入）。
    std::function<void (int group_id)> OnOpenGroupMix;
    // 第 28 轮（用户要求）：把"直接送往 Master Bus 的轨道"整体搬进一个新建的普通组
    // （= 把 Master Bus 变成一个普通组）。这个按钮原先在**轨道栏顶部的工具条**上，
    // 用户要求挪到组管理器里 —— 因为它操作的正是"组"，放在这里才找得到。
    std::function<void()> OnConvertMasterToGroup;

private:
    // 组列表 + 操作按钮的内容组件。
    class GroupManagerComponent final : public juce::Component,
                                        private juce::ValueTree::Listener
    {
    public:
        GroupManagerComponent (ProjectModel& model);
        ~GroupManagerComponent() override;

        void resized() override;
        std::function<void (int group_id)> OnOpenGroupMix;
        // 第 28 轮：见 GroupManagerWindow::OnConvertMasterToGroup 的说明。
        std::function<void()> OnConvertMasterToGroup;

    private:
        class GroupListBoxModel final : public juce::ListBoxModel
        {
        public:
            explicit GroupListBoxModel (GroupManagerComponent& owner) : _owner (owner) {}
            int getNumRows() override { return (int) _owner._group_ids.size(); }
            void paintListBoxItem (int row, juce::Graphics& g, int width, int height,
                                   bool selected) override;
            void listBoxItemClicked (int row, const juce::MouseEvent&) override { _owner._selected_row = row; }
            void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override
            {
                if (_owner.OnOpenGroupMix && row >= 0 && row < (int) _owner._group_ids.size())
                    _owner.OnOpenGroupMix (_owner._group_ids[row]);
            }
        private:
            GroupManagerComponent& _owner;
        };

        void RefreshList();
        void AddNewGroup();
        void DeleteSelectedGroup();
        void RenameSelectedGroup();
        // 第 83 轮（C5）：给选中组自由选色（写回组 colour 属性）。
        void ChangeSelectedGroupColour();

        // juce::ValueTree::Listener
        void valueTreeChildAdded (juce::ValueTree&, juce::ValueTree&) override { RefreshList(); }
        void valueTreeChildRemoved (juce::ValueTree&, juce::ValueTree&, int) override { RefreshList(); }
        void valueTreePropertyChanged (juce::ValueTree&, const juce::Identifier&) override { RefreshList(); }

        ProjectModel& _model;
        august::ui::ManualButton _manual_button { juce::String (u8"10. 组管理器") };
        juce::Label _title_label;
        juce::TextButton _new_button;
        juce::TextButton _rename_button;
        juce::TextButton _delete_button;
        // 第 83 轮（C5）：组颜色按钮。
        juce::TextButton _colour_button;
        juce::TextButton _open_mix_button;
        // 第 28 轮：把 Master Bus 变成普通组（从轨道栏工具条搬过来）。
        juce::TextButton _convert_master_button;
        juce::ListBox _list_box;
        GroupListBoxModel _list_model;
        juce::Array<int> _group_ids;
        int _selected_row = -1;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GroupManagerComponent)
    };

    GroupManagerComponent* _content = nullptr;
    std::function<void()> _on_closed;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GroupManagerWindow)
};

} // namespace august
