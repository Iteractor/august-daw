#pragma once

#include "../Model/ProjectModel.h"
#include "Theme.h"
#include "ManualButton.h"

#include <functional>

namespace august {

//==============================================================================
// 第 112 轮：宏（Macro）功能界面。
//
// 规格（用户）：
//   · 宏单位是 %；设定值 0..100%。
//   · 自动化可以控制一个宏（自动化编辑器「绑定目标 › 宏」里选）。
//   · 一个宏可以控制一个参数（宏值按参数量程线性映射）。
//   · 宏可以被宏影响：在设定值基础上加/减其它宏的值（可乘倍数），或加减常数。
//   · 窗口实时显示每个宏的**最终值**（含调制与自动化覆盖）。
//==============================================================================
class MacroWindowContent final : public juce::Component,
                                 private juce::Timer
{
public:
    MacroWindowContent (ProjectModel& model, class AudioEngine& engine,
                        std::function<void()> on_changed);
    ~MacroWindowContent() override = default;

    void paint (juce::Graphics& g) override;
    void resized() override;

    // 截图/回归探针：强制刷新一次（不等 timer）。
    void RefreshNow();
    int GetSelectedMacroId() const noexcept { return _selected_id; }

    ProjectModel& GetModel() noexcept { return _model; }
    class AudioEngine& GetEngine() noexcept { return _engine; }
    void NotifyChanged();
    // 供行内控件调用：重新构建全部行（增删改之后）。
    void RebuildRowsPublic() { RebuildRows(); }
    void SetSelected (int macro_id);

private:
    void timerCallback() override;
    void ApplyThemeColours();
    void RebuildRows();
    void AddMacro();
    void RemoveSelected();
    int ComputeSignature() const;

    ProjectModel& _model;
    class AudioEngine& _engine;
    std::function<void()> _on_changed;

    juce::Label _title, _hint;
    // 第 121 轮：右上角「书」按钮 → 说明书 §19A 宏。
    august::ui::ManualButton _manual_button { juce::String (u8"19A. 宏（Macro）") };
    juce::TextButton _add_button { juce::String (u8"＋ 新建宏") };
    juce::TextButton _remove_button { juce::String (u8"－ 删除选中") };
    juce::Viewport _viewport;
    juce::Component _rows_host;
    juce::OwnedArray<juce::Component> _rows;
    int _selected_id = 0;
    int _last_signature = -1;
    juce::Colour _last_text_colour;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MacroWindowContent)
};

//==============================================================================
class MacroWindow final : public juce::DocumentWindow
{
public:
    MacroWindow (ProjectModel& model, class AudioEngine& engine,
                 std::function<void()> on_changed)
        : juce::DocumentWindow (juce::String (u8"宏 · August"),
                                ui::Theme::GetWindowBackground(),
                                juce::DocumentWindow::allButtons),
          _content (model, engine, std::move (on_changed))
    {
        setUsingNativeTitleBar (false);
        _viewport.setViewedComponent (&_content, false);
        _viewport.setScrollBarsShown (true, true);
        setContentNonOwned (&_viewport, juce::dontSendNotification);
        setResizable (true, false);
        setResizeLimits (720, 420, 8192, 8192);
        _content.setSize (900, 720);
        setOpaque (true);
    }

    void closeButtonPressed() override { setVisible (false); }

    MacroWindowContent& getContent() noexcept { return _content; }

private:
    juce::Viewport _viewport;
    MacroWindowContent _content;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MacroWindow)
};

} // namespace august
