#pragma once

#include <JuceHeader.h>

#include "Model/ProjectModel.h"
#include "Mix/MixModels.h"
#include "Mix/NodeGraphModel.h"
#include "AugustKnob.h"
#include "Theme.h"

#include <functional>
#include <memory>
#include <vector>

namespace august
{

//==============================================================================
// （用户："自带各个乐器最好有图形化显示界面（ADSR，使用文件波形，
// 使用振荡器波形，循环等）"）：
// 内置乐器（采样器 / 3x Osc / SF2）的图形界面 —— 双击节点打开。
// 内容：
// · 上半：波形显示。采样器 / SF2 = 文件的峰值包络 + 循环区间；3x Osc =
// 三路振荡器波形（与 DSP 共用 Mix/Osc3Wave.h）。叠一条 ADSR 曲线。
// · 下半：参数旋钮（按 GetNodeParamDefs 生成，与节点卡上的是同一份定义）。
// · 采样器 / SF2 各有一个「选择采样…」/「选择音色…」按钮（都在这个界面里）。
// 数据来源：参数读 NodeGraphModel（消息线程，值随自动化刷新）；
// 波形由宿主注入的 peaks 回调给（引擎里已发布的样本，不在这里解码）。
//==============================================================================
class InstrumentPanel final : public juce::Component,
                              private juce::Timer
{
public:
    InstrumentPanel (NodeGraphModel& graph, MixNodeID node_id,
                     // 参数改动（宿主负责写模型 + 推给 DSP + 通知自动化）：
                     std::function<void (int, double)> on_param_changed,
                     // 波形峰值（把 max_bins 个 0..1 峰值写进 out，返回写入数）。
                     std::function<int (float*, int)> peaks_provider,
                     // 「选择采样…」：为空则不显示这个按钮（3x Osc / SF2）。
                     std::function<void()> on_pick_sample,
                     // SF2 的「选择音色…」入口（音色库 + 预置都在内置界面里选）。
                     std::function<void()> on_pick_preset = nullptr,
                     // BitInvader 画波形（宿主负责写模型 + 推给 DSP）。
                     std::function<void (const std::vector<float>&)> on_wave_changed = nullptr,
                     // （用户："让 BitInvader 支持自己导入单周期波表"）：
                     // 选一个 WAV/AIFF，把它的**一个周期**读成波表（宿主负责解码）。
                     std::function<void()> on_import_wave = nullptr);

    void paint (juce::Graphics& g) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent& event) override;
    void mouseDrag (const juce::MouseEvent& event) override;
    void mouseDoubleClick (const juce::MouseEvent& event) override;
    // 参数被外部（自动化 / 另一个窗口）改了 → 旋钮跟上。
    void SyncFromGraph();
    juce::String DebugSummary() const;
    // 按参数个数算"刚好放得下"的高度（显示区 + 提示行 + 旋钮网格），
    // 采样器只有 6 个参数时不必给 640 高的空窗口。
    int PreferredHeight() const;

private:
    void timerCallback() override;
    juce::Rectangle<int> DisplayBounds() const;
    void PaintWaveform (juce::Graphics& g, juce::Rectangle<int> area);
    void PaintOsc3 (juce::Graphics& g, juce::Rectangle<int> area);
    void PaintBitInvader (juce::Graphics& g, juce::Rectangle<int> area);
    void PaintEnvelope (juce::Graphics& g, juce::Rectangle<int> area);
    // 把鼠标位置映射成波表改动（写入模型 + 推给 DSP，走回调）。
    void EditWaveAt (const juce::MouseEvent& event, bool clear_neighbour);
    MixNodeType NodeType() const;

    struct ParamUi
    {
        int index = 0;
        NodeParamDef def;
        std::unique_ptr<AugustKnob> knob;
        std::unique_ptr<juce::Label> name;
    };

    NodeGraphModel& _graph;
    MixNodeID _node_id;
    std::function<void (int, double)> _on_param_changed;
    std::function<int (float*, int)> _peaks;
    std::function<void()> _on_pick_sample;
    std::function<void()> _on_pick_preset;
    std::function<void (const std::vector<float>&)> _on_wave_changed;
    std::function<void()> _on_import_wave;
    // BitInvader 才显示的「导入波表…」（与采样器的「选择采样…」并列）。
    juce::TextButton _import_button { juce::String (u8"导入波表…") };

    std::vector<ParamUi> _params;
    juce::TextButton _pick_button { juce::String (u8"选择采样…") };
    juce::Label _hint;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (InstrumentPanel)
};

//==============================================================================
// 窗口壳（与其它工具窗口同款；关闭只回调宿主，不自己删除）。
//==============================================================================
class InstrumentWindow final : public juce::DocumentWindow
{
public:
    InstrumentWindow (NodeGraphModel& graph, MixNodeID node_id,
                      std::function<void (int, double)> on_param_changed,
                       std::function<int (float*, int)> peaks_provider,
                       std::function<void()> on_pick_sample,
                       std::function<void()> on_pick_preset,
                       std::function<void()> on_closed,
                      // BitInvader 波表改动回调（其余乐器传空即可）。
                      std::function<void (const std::vector<float>&)> on_wave_changed = nullptr,
                      std::function<void()> on_import_wave = nullptr);

    void closeButtonPressed() override;
    // 被主窗口托管（标签页 / 独立窗口）时由宿主接管关闭。
    void SetCloseHandler (std::function<void()> cb);

private:
    InstrumentPanel _panel;
    std::function<void()> _on_closed;
    // （用户："内置插件编辑界面要可以滚动"）：编辑器内容放进 Viewport；
    // 底部停靠得矮或放大 UI 时不再裁掉下面的旋钮。
    std::unique_ptr<juce::Viewport> _viewport;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (InstrumentWindow)
};

} // namespace august
