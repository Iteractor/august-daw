#pragma once

#include <JuceHeader.h>
#include "ManualButton.h"
#include "Model/ProjectModel.h"
#include "AudioClipOps.h"
#include <functional>
#include <memory>
#include <vector>

namespace august {

class AudioEngine;

//==============================================================================
// 音频片段编辑器（第 54 轮，用户要求："双击音频片段打开编辑那个片段的界面"）。
//
// 【它是什么】一个**破坏式**波形编辑器：直接改这个片段解码后的采样数据。
//   · 双击时间线里的音频片段打开（MainComponent::OpenAudioClipEditor）；
//   · 波形显示 + 鼠标拖拽框选；
//   · 选区（不框选 = 整个片段）上做：音量±dB / 相位反转 / 反转 / 归一化 /
//     静音 / 去直流 / 淡入淡出 / 声道（交换·折叠单声道·只留左·只留右）；
//   · 在选区起点**把片段切成两个**（复用 ProjectModel::SplitAudioClip）；
//   · 带撤销（只存"被改动的区间"，不存整条波形 —— 长片段也能有多次撤销）。
//
// 【与片段属性的关系】片段上的 增益/相位反转/淡入淡出/源内偏移 是**非破坏式属性**
//   （第 31 轮，播放时施加）。本编辑器改的是**数据本身**，两者叠加生效 ——
//   窗口底部会把非破坏式属性列出来提醒，避免"我明明反相了怎么还反相"的困惑。
//
// 【线程安全铁律】每次操作都是"克隆 → 改克隆 → 提交替换"（见 ApplyOp）。
//   绝不能原地改已经提交给引擎的那份 buffer：音频线程正通过快照读它。
//==============================================================================
class AudioClipEditorWindow final : public juce::DocumentWindow
{
public:
    AudioClipEditorWindow (ProjectModel& model, AudioEngine& engine, int clip_id,
                           std::function<void()> on_closed);
    void closeButtonPressed() override;

    //==========================================================================
    // 测试用（第 80 轮）：走"窗口真的开出来 -> 布局完成 -> 在波形上拖一段"这条真实路径。
    // 用途：用户在 r80 报"音频编辑中现在无法选中片段"，根因是**视图缩放**在布局前算错
    //（整段挤进 1 像素 -> 每次换算都被钳到片段末尾 -> 拖出来 a == b -> 判定没有选区）。
    // 这几个人口只读/只做换算，不碰采样数据。
    void TestDragSelection (int x0, int x1);
    double TestGetSamplesPerPixel() const;
    int TestGetSelectionStart() const;
    int TestGetSelectionEnd() const;
    // 第 106 轮诊断：工作窗口信息（"只显示切下来的那段"）+ 横向滚轮。
    juce::String DebugWindowInfo() const;
    void TestHorizontalWheel (float delta_x);

private:
    //==========================================================================
    class EditorComponent final : public juce::Component,
                                 private juce::ValueTree::Listener,
                                 private juce::Timer
    {
    public:
        EditorComponent (ProjectModel& model, AudioEngine& engine, int clip_id);
        ~EditorComponent() override;

        void resized() override;
        void paint (juce::Graphics& g) override;
        bool keyPressed (const juce::KeyPress& key) override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
        void mouseUp (const juce::MouseEvent& event) override;
        void mouseWheelMove (const juce::MouseEvent& event,
                             const juce::MouseWheelDetails& wheel) override;

        // 第 122 轮：右上角「书」→ 说明书 §19C 音频片段编辑器。
        august::ui::ManualButton _manual_button { juce::String (u8"19C. 音频片段编辑器"), true };
        // 测试用（第 80 轮）：等价于"在波形 x0 处按下、拖到 x1"（mouseDown/mouseDrag 的换算路径）。
        void TestSelectByPixels (int x0, int x1);
        double TestSamplesPerPixel() const noexcept { return _samples_per_pixel; }
        juce::Range<int> TestSelection() const noexcept { return _selection; }
        // 第 106 轮诊断：工作窗口（只显示/只改"切下来的那段"）+ 横向滚轮。
        juce::String DebugWindowInfo() const;
        void TestHorizontalWheel (float delta_x);

    private:
        // ---- 数据 ----
        void ReloadBufferFromEngine();
        // 施加一次破坏式处理：克隆 -> 改克隆 -> 提交 -> 刷新（**绝不原地改已提交的 buffer**）。
        void ApplyOp (const juce::String& label,
                      std::function<void (juce::AudioBuffer<float>&, juce::Range<int>)> op);
        void PushUndo (juce::Range<int> range);
        void Undo();
        void RebuildEnvelope();
        void RefreshInfo (const juce::String& message = {});
        // 把视图重置成"整段铺满"。
        void FitViewToBuffer();
        // 片段长度可能被切开改动：只把视图夹进合法范围（不重置缩放）。
        void SyncViewToBuffer();

        // ---- 坐标换算 ----
        double SampleToX (int sample) const noexcept;
        int XToSample (double x) const noexcept;
        // 实际作用的区间：有选区用选区，没有就用整个片段。
        juce::Range<int> GetEffectiveRange() const noexcept;
        // 本片段在源文件里真正用到的那段（源内偏移 .. 偏移 + 片段长度），单位：采样。
        juce::Range<int> GetClipUsedRange() const noexcept;

        //==========================================================================
        // 第 106 轮（用户："音频编辑界面的修改只影响一个音频被切下来的那部分，但是
        // 打开编辑界面还是能看见其他部分，而且淡入之类的计算还是按照完整长度的，
        // 改为统一只显示当前切下来的那部分的波形"）：
        // 编辑窗口的**工作窗口** = 片段在源文件里用到的那一段（GetClipUsedRange）。
        // 波形显示、标尺、包络、选区、FitView、无选区时的"整段"作用范围，全部
        // 只在这个窗口里；窗口外的采样既看不到、也改不到。片段属性变化（被切开/
        // 拉长）时重新取窗口。
        //==========================================================================
        void RefreshWindowFromClip (bool reset_view);
        int _win_start = 0;   // 窗口起点（源文件采样下标，绝对）
        int _win_len = 0;     // 窗口长度（采样）

        // ---- 交互 ----
        void ShowCustomGainDialog();
        // 第 141 轮：音频片段任意倍速（0.25–4.00）。
        void ShowCustomStretchDialog();
        void ApplyStretchRatio (double ratio);
        // 第 165 轮（用户："让音频编辑也可以变速变调"）：
        // 编辑器里直接切换两种变速方式（wsola = 不变调 / tape = 变调）。
        void SetStretchMode (const juce::String& mode);
        juce::String DescribeStretchMode() const;
        void SplitAtSelectionStart();
        void SetSelection (int a, int b);
        void LayoutButtons (juce::Rectangle<int>& row_area,
                            const std::vector<juce::TextButton*>& buttons);
        juce::TextButton& AddButton (int row, const juce::String& text,
                                     std::function<void()> action);
        // 第 56 轮（用户："让淡入淡出在选择了区间时只影响选取区间"）：
        // 选区类操作的按钮文案实时标出作用范围（（选区）/（整段））——
        // 让用户在点之前就知道这一下会动多大一块，而不是点完才发现"怎么整段都变了"。
        juce::TextButton& AddRangeButton (int row, const juce::String& base_text,
                                         std::function<void()> action);
        void UpdateRangeButtonLabels();

        void valueTreePropertyChanged (juce::ValueTree& tree,
                                       const juce::Identifier& property) override;

        //==========================================================================
        // 第 84 轮⑦（用户："音频片段编辑器里可以试听"）：
        //   空格 / 标题行的按钮 = 从**选区起点**开始播这个片段（没有选区就用播放头，
        //   播放头不在片段内就从片段头）；再按一次 = 暂停（停住播放头，不回头）。
        // 实现只用引擎已有入口（PlaySegment + SetPlayheadBeats + SetPlaying）——
        // 本窗口构造时就拿到了 model/engine，因此**不需要外部注入回调**。
        //==========================================================================
        void ToggleAudition();
        void StartClipAudition();
        void StopClipAudition();
        void UpdateAuditionUi();
        void timerCallback() override;

        ProjectModel& _model;
        AudioEngine& _engine;
        const int _clip_id;

        // 工作副本（**只属于本窗口**；提交后不再原地修改它，见 ApplyOp）。
        std::shared_ptr<juce::AudioBuffer<float>> _buffer;
        double _sample_rate = 44100.0;
        int _num_channels = 0;
        int _num_samples = 0;
        // 第 56 轮：受选区影响的按钮（按钮指针 + 基础文案）。
        std::vector<std::pair<juce::TextButton*, juce::String>> _range_buttons;

        // 撤销：只记录"被改动的区间"的旧样本（省内存的关键）。
        struct UndoEntry
        {
            juce::Range<int> range;
            int num_channels = 0;
            std::vector<float> samples;   // 按声道顺序平铺（ch0 全部、ch1 全部…）
        };
        std::vector<UndoEntry> _undo_stack;
        static constexpr int kMaxUndo = 12;
        // 撤销栈样本总量上限（约 160 MB @ 32bit）—— 超了就丢最旧的。
        static constexpr size_t kMaxUndoTotalSamples = 40 * 1000 * 1000;

        // 视图。
        juce::Range<int> _selection;        // 采样；空 = 整个片段
        double _view_start_sample = 0.0;
        double _samples_per_pixel = 1.0;

        bool _dragging_selection = false;
        bool _panning = false;
        int _drag_anchor_sample = 0;
        int _pan_start_x = 0;
        double _pan_start_view = 0.0;
        // 第 165 轮：倍率联动长度期间，lengthBeats 的属性回调不要重置视图
        //（源窗口没变，重置只会让用户"视图突然跳回整段"）。
        bool _applying_stretch = false;

        // 波形包络缓存（整条片段按固定列数预算，绘制时抽样 —— 每帧重算太贵）。
        std::vector<float> _env_mins;
        std::vector<float> _env_maxs;
        static constexpr int kEnvelopeColumns = 4096;

        juce::Label _title_label;
        juce::Label _info_label;
        // 第 84 轮⑦：试听按钮 + 播放位置读数（标题行右侧）。
        juce::TextButton _audition_button;
        juce::Label _audition_label;
        bool _auditioning = false;
        juce::Rectangle<int> _wave_area;
        std::vector<std::unique_ptr<juce::TextButton>> _buttons;
        std::vector<juce::TextButton*> _row_buttons[3];

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EditorComponent)
    };

    std::function<void()> _on_closed;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioClipEditorWindow)
};

} // namespace august
