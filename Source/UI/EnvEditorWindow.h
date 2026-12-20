#pragma once

#include <JuceHeader.h>

#include "ManualButton.h"
#include "Model/ProjectModel.h"
#include "Mix/MixModels.h"

namespace august {

class AudioEngine;

//==============================================================================
// 第 13 轮：env 节点包络编辑器（等价于打开一个自动化曲线编辑器）。
// - X 轴：时间（拍，相对触发时刻），网格细分跟随钢琴窗设置；
// - Y 轴：归一化包络值 0..1（包络作为增益施加到经过节点的音频）；
// - 关键点：左键按下并滑动——跨过节拍线逐格生成；拖拽移动；右键删除；
//   双击 = 输入精确数值；Step/Linear 插值切换；
// - 每次编辑写模型（NodeGraphModel env API）并同步引擎（音频线程安全）。
class EnvEditorWindow final : public juce::DocumentWindow
{
public:
    EnvEditorWindow (ProjectModel& model, AudioEngine& engine, int track_id,
                     MixNodeID node_id, std::function<void()> on_closed);
    void closeButtonPressed() override;

private:
    class EnvEditorComponent final : public juce::Component,
                                     private juce::ValueTree::Listener,
                                     private juce::ScrollBar::Listener
    {
    public:
        EnvEditorComponent (ProjectModel& model, AudioEngine& engine, int track_id,
                            MixNodeID node_id);
        ~EnvEditorComponent() override;

        void resized() override;
        void paint (juce::Graphics& g) override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
        void mouseUp (const juce::MouseEvent& event) override;
        void mouseDoubleClick (const juce::MouseEvent& event) override;
        void mouseWheelMove (const juce::MouseEvent& event,
                             const juce::MouseWheelDetails& wheel) override;

    private:
        double BeatToX (double beat) const noexcept;
        double XToBeat (double x) const noexcept;
        // 吸附到网格（时间轴）。
        double SnapBeatToGrid (double beat) const noexcept;
        // 命中关键点（16px 容差；返回 point id，未命中返回 -1）。
        int HitTestPoint (juce::Point<float> pos) const;
        void RefreshContentSizes();
        // 第 135 轮：按"内容总宽 vs 可视宽"更新横向滚动条（不改变窗口尺寸）。
        void UpdateScrollBarRange();
        void SyncToEngine();
        // 双击输入精确包络值（0..1）。
        void EditPointValueDialog (int point_id);
        void ShowCurveModeMenu();

        // juce::ValueTree::Listener：网格跟随钢琴窗设置。
        void valueTreePropertyChanged (juce::ValueTree& tree,
                                       const juce::Identifier& property) override;

        // juce::ScrollBar::Listener：横向滚动（第 135 轮）。
        void scrollBarMoved (juce::ScrollBar* scroll_bar, double new_range_start) override;

        ProjectModel& _model;
        AudioEngine& _engine;
        int _track_id;
        MixNodeID _node_id;

        august::ui::ManualButton _manual_button { juce::String (u8"9. 包络编辑器") };
        juce::Label _title_label;
        juce::TextButton _curve_button;

        enum class DragMode { kNone, kCreate, kMove };
        DragMode _drag_mode = DragMode::kNone;
        int _drag_point_id = -1;
        double _last_created_beat = -1.0;

        double _pixels_per_beat = 48.0;
        double _grid_unit_beats = 0.25;
        // 第 135 轮：横向滚动偏移（像素，与 BeatToX 共用同一个真相源）。
        double _scroll_x = 0.0;
        juce::ScrollBar _h_scroll { false };
        static constexpr double kMinPixelsPerBeat = 16.0;
        static constexpr double kMaxPixelsPerBeat = 256.0;
        static constexpr int kAxisHeight = 24;
        static constexpr int kGridHeight = 400;
        static constexpr int kScrollHeight = 12;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EnvEditorComponent)
    };

    std::function<void()> _on_closed;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EnvEditorWindow)
};

} // namespace august
