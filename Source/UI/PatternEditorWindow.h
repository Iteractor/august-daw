#pragma once

#include <JuceHeader.h>

#include "ManualButton.h"
#include "Model/ProjectModel.h"
#include "TrackListComponent.h"   // 第 99 轮：pattern 内轨道复用 TrackRowComponent

namespace august {

class AudioEngine;

//==============================================================================
// Pattern 编辑器窗口（第 4 轮重构，第 7 轮扩展，第 8 轮调整，第 10 轮升级）：
// - pattern 单循环长度（patternLength，用户填写拍数）与片段长度分离：
//   片段可在时间线拉长成多个循环；这里编辑的是 1 个循环的长度；
// - 音频轨支持多个音频片段（点击建/换、拖拽移动吸附、右键删除、右缘改长截断）；
// - 乐器轨（嵌套 MIDI 片段，双击打开钢琴窗）；
// - 自动化轨（第 10 轮：点击空白创建自动化片段、双击打开曲线编辑器）；
// - pattern 内轨道与外部轨道规格一致（第 10 轮）：各有独立节点图/混音，
//   可 Open Mix Window（节点图编辑器）、路由到组（Route To Group）；
// - 迷你轨道管理：重命名 / 颜色 / 上移下移 / 静音独奏 / 删除；
// - 播放按钮：始终 Pattern 模式（循环 1 个 pattern 单位；第 8 轮起无模式下拉）。
class PatternEditorWindow final : public juce::DocumentWindow
{
public:
    PatternEditorWindow (ProjectModel& model, AudioEngine& engine, int track_id, int clip_id,
                         std::function<void()> on_closed);
    void closeButtonPressed() override;
    //==========================================================================
    // 第 103 轮 e：录音目标拖放落点命中（把屏幕坐标换算成 pattern 内轨道行）。
    // 返回嵌套轨道 id；0 = 没落在任何轨道头。
    //==========================================================================
    int HitTestTrackRowAtScreen (juce::Point<int> screen_pos) const;

    // 双击乐器轨 lane 打开钢琴窗（MainComponent 注入）。
    std::function<void (int track_id, int clip_id)> OnOpenPianoRoll;
    // 空格切换试听（MainComponent 注入；只播放当前打开的 pattern）。
    std::function<void (int track_id, int clip_id)> OnToggleAudition;
    // 播放按钮（第 7 轮；第 8 轮起模式由窗口决定 = Pattern）。
    std::function<void (int track_id, int clip_id)> OnPlayClicked;
    // 打开嵌套轨道的节点图（混音）编辑器（第 10 轮；MainComponent 注入）。
    std::function<void (int pattern_track_id)> OnOpenMixWindow;
    // 打开嵌套自动化片段的曲线编辑器（第 10 轮；MainComponent 注入）。
    std::function<void (int pattern_track_id, int pattern_clip_id)> OnOpenAutomationEditor;
    // 第 94 轮（用户 3："pattern 里的音频也要能编辑"）：
    // 双击 pattern 内的音频片段 -> 打开波形编辑器（和主树音频片段同一个窗口）。
    std::function<void (int clip_id)> OnOpenAudioClipEditor;
    // 第 103 轮：pattern 轨的 R = 打开关联组的混音图（外层转发）。
    std::function<void (int group_id)> OnOpenGroupMix;
    // 第 103 轮 c：pattern 内轨道的轨头闪白 = 离散起音（外层转发主界面的 onset 缓存）。
    std::function<std::vector<int> (double, double)> OnCollectOnsets;
    // 第 103 轮 d：pattern 内轨道的录音预备变化（外层刷新引擎 armed 镜像）。
    std::function<void (int)> OnPatternTrackArmChanged;

    //==========================================================================
    // 第 164 轮：探针钩子（不经过真实鼠标也能验证拖放/粘贴链路）。
    //==========================================================================
    void DebugDropFilesOnLane (const juce::StringArray& files, int lane_index, double beat);
    void DebugPasteClipboardInto (int pattern_track_id, double beat);
    int DebugGetNumLanes() const;
    void DebugSetDropHighlight (int lane_index, double beat);
    void DebugRefreshHeaders();

private:
    class PatternEditorComponent final : public juce::Component,
                                         private juce::ValueTree::Listener,
                                         private juce::TextEditor::Listener,
                                         public juce::FileDragAndDropTarget,
                                         public juce::Timer
    {
    public:
        PatternEditorComponent (ProjectModel& model, AudioEngine& engine, int track_id, int clip_id);
        ~PatternEditorComponent() override;

        void resized() override;
        void paint (juce::Graphics& g) override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
        void mouseUp (const juce::MouseEvent& event) override;
        bool keyPressed (const juce::KeyPress& key) override;

        //==========================================================================
        // 第 164 轮（用户："让我可以从文件管理器拖 midi/音频文件进 pattern 内的轨道"）：
        // pattern 编辑器的迷你时间线原来完全不接收外部文件拖放 —— 主时间线能拖，
        // 这里不能，用户当然会觉得"内外不是一回事"。判据/落点规则与主时间线一致：
        // 音频 → 音频轨，MIDI → 乐器轨。
        //==========================================================================
        bool isInterestedInFileDrag (const juce::StringArray& files) override;
        void fileDragEnter (const juce::StringArray& files, int x, int y) override;
        void fileDragMove (const juce::StringArray& files, int x, int y) override;
        void fileDragExit (const juce::StringArray& files) override;
        void filesDropped (const juce::StringArray& files, int x, int y) override;

        // 第 164 轮探针：按"行号 + 相对拍"模拟一次文件拖放（走真实命中/建片段路径）。
        void DebugDropFilesOnLane (const juce::StringArray& files, int lane_index, double beat);
        void DebugPasteClipboardInto (int pattern_track_id, double beat)
        {
            PasteClipboardInto (pattern_track_id, beat);
        }
        int DebugGetNumLanes() const;
        // 第 164 轮截图用：只设"拖放悬停高亮"，不真的建片段。
        void DebugSetDropHighlight (int lane_index, double beat)
        {
            _drop_lane_index = lane_index;
            _drop_beat = beat;
            repaint();
        }
        // 第 164 轮截图用：立即跑一次轨头重建（离屏探针没有 timer 循环）。
        void DebugRefreshHeaders()
        {
            RebuildTrackHeaderRows();
            repaint();
        }
        void DebugSetSelectedTrack (int pattern_track_id)
        {
            _selected_pattern_track_id = pattern_track_id;
        }

        std::function<void (int track_id, int clip_id)> OnOpenPianoRoll;
        std::function<void (int track_id, int clip_id)> OnToggleAudition;
        std::function<void (int track_id, int clip_id)> OnPlayClicked;
        std::function<void (int pattern_track_id)> OnOpenMixWindow;
        std::function<void (int pattern_track_id, int pattern_clip_id)> OnOpenAutomationEditor;
        // 第 94 轮：双击音频片段 -> 波形编辑器（外层转发给 MainComponent）。
        std::function<void (int clip_id)> OnOpenAudioClipEditor;
        // 第 100 轮（用户第 8 项）：pattern 的 R 键 = 打开关联组的混音图。
        std::function<void (int group_id)> OnOpenGroupMix;
        //==========================================================================
        // 第 103 轮 c（用户："pattern 内部的 midi 轨道没有触发音符轨道头变亮"）：
        // 原来这里用"峰值上穿阈值"当起音判定 —— 音符密集/长音重叠时峰值一直在
        // 阈值之上，永远等不到"上穿"，于是 MIDI 轨几乎不闪。改成与主界面一致的
        // **离散起音**（onset 缓存）驱动：外层注入"取 [from,to) 拍内的起音轨道"。
        //==========================================================================
        std::function<std::vector<int> (double, double)> OnCollectOnsets;
        std::function<void (int)> OnPatternTrackArmChanged;

    private:
        void RefreshTitle();
        void ApplyPatternLength();
        void AddTrack (TrackType type);
        void DeleteSelectedTrack();
        void ShowTrackContextMenu (int pattern_track_id, int hit_clip_id);
        // 该轨道固定唯一的片段 id（乐器轨：不存在返回 -1）。
        static int GetSingleClipId (const juce::ValueTree& track);
        // lane 像素/拍：按 pattern 单循环长度拉伸到顶住 lane 两端。
        double GetPixelsPerBeat() const noexcept;
        // 吸附网格（第 8 轮：pattern 内片段拖拽/改长吸附）。
        double SnapBeatToGrid (double beat) const;
        // 命中嵌套片段（音频轨多片段用）。
        int HitTestNestedClip (const juce::ValueTree& track, double beat) const;
        void DeleteNestedClip (int pattern_track_id, int clip_id);
        // 播放按钮：始终 Pattern 模式（循环 1 个 pattern 单位）。
        void HandlePlayButton();
        // juce::Timer：播放头绘制。
        void timerCallback() override;

        // juce::ValueTree::Listener（顶层变化也会波及嵌套子树）
        void valueTreeChildAdded (juce::ValueTree&, juce::ValueTree&) override { repaint(); }
        void valueTreeChildRemoved (juce::ValueTree&, juce::ValueTree&, int) override { repaint(); }
        void valueTreePropertyChanged (juce::ValueTree&, const juce::Identifier&) override { repaint(); }

        // juce::TextEditor::Listener
        void textEditorReturnKeyPressed (juce::TextEditor& editor) override;
        void textEditorEscapeKeyPressed (juce::TextEditor& editor) override;

        //======================================================================
        // 第 99 轮：左栏迷你轨道列表换成**真正的 TrackRowComponent**（与主树同一类）。
        // 之前 pattern 编辑器自己画一份"轨道名 + [M]/[S]"，主树轨道头每次改视觉
        // 这里都要跟着抄一遍 —— 现在只维护一个类。
        //======================================================================
        void RebuildTrackHeaderRows();
        // 第 100 轮：把 pattern 内轨道的输出节点路由到关联组（默认出口）。
        void RoutePatternTrackToGroup (int pattern_track_id, int group_id);
        juce::Component _track_header_panel;
        std::vector<std::unique_ptr<TrackListComponent::TrackRowComponent>> _track_header_rows;
        juce::String _track_header_signature;
        // 第 100 轮：轨头闪白的"起音"判定（峰值上穿阈值 = 有新声音）。
        std::map<int, float> _row_last_peak;
        // 第 103 轮 c：上一 tick 的播放头拍位（onset 区间扫描用）。
        double _pe_last_onset_beat = -1.0;
        // 第 101 轮：暂停时刻（嵌套片段拖尾缓出用，与主界面时间线同参）。
        double _fx_stop_ms = 0.0;
        bool _pe_was_playing_last_tick = false;   // 第 101 轮

        ProjectModel& _model;
        AudioEngine& _engine;
        int _track_id;
        int _clip_id;

        juce::Label _title_label;
        juce::Label _length_label;
        juce::TextEditor _length_editor;
        juce::TextButton _apply_length_button;
        august::ui::ManualButton _manual_button { juce::String (u8"8. Pattern 编辑器") };
        juce::Label _hint_label;
        juce::TextButton _add_track_button;
        juce::TextButton _delete_track_button;
        // 播放（第 7 轮；第 8 轮起无模式下拉，始终 Pattern 模式）。
        juce::TextButton _play_button;

        // 片段拖拽（音频轨多片段）：移动 / 右缘改长。
        enum class DragMode { kNone, kMove, kResize };
        int _drag_clip_id = -1;
        int _drag_track_id = -1;
        double _drag_start_beat = 0.0;
        double _clip_original_start = 0.0;
        double _clip_original_length = 0.0;
        DragMode _drag_mode = DragMode::kNone;
        int _selected_pattern_track_id = -1;
        //==========================================================================
        // 第 164 轮：跨窗口片段复制/粘贴 + 文件拖放。
        //==========================================================================
        // 键盘/菜单"复制片段"用：鼠标按下的那个片段（0 = 没命中）。
        int _selected_pattern_clip_id = -1;
        // 文件拖放悬停的行（-1 = 没有可接收的行，不画高亮）。
        int _drop_lane_index = -1;
        double _drop_beat = 0.0;
        // 命中命中判定（拖放与绘制共用同一套几何）。
        int LaneIndexAtY (double y) const;
        // 往这条 pattern 内轨道粘剪贴板（beat = pattern 内相对拍）。
        void PasteClipboardInto (int pattern_track_id, double beat);
        // 复制单个片段到工程级共享剪贴板（主时间线读的是同一份）。
        void CopyClipToSharedClipboard (int pattern_clip_id);
        // .mid 导入到 pattern 内乐器轨（与主时间线的 ImportMidiFileAt 同一套解析）。
        int ImportMidiFileToPattern (int pattern_track_id, double beat, const juce::File& file);

        // 第 106 轮：右键时的拍位（"在点击处切开片段"用）。
        double _context_menu_beat = 0.0;

        static constexpr int kLaneHeight = 56;

        std::vector<std::unique_ptr<juce::FileChooser>> _pending_choosers;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PatternEditorComponent)
    };

    std::function<void()> _on_closed;
    // 第 164 轮：探针钩子要直接驱动内容组件（setContentOwned 后由窗口持有）。
    PatternEditorComponent* _debug_content = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PatternEditorWindow)
};

} // namespace august
