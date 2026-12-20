#pragma once

#include <JuceHeader.h>

#include "ManualButton.h"
#include "Model/ProjectModel.h"
#include "UI/Theme.h"

namespace august {

class AudioEngine;

//==============================================================================
// 自动化目标拖拽（第 9 轮 P2-6，Bug #0）：Ctrl+在目标控件（BPM/拍号/推子等）
// 上按下并拖拽到自动化片段上松开 = 完成绑定。
// 全局静态状态：拖拽源写入目标规格，时间线 mouseUp 在自动化片段上消费。
class AutomationTargetDrag final
{
public:
    // 拖拽源调用：Ctrl+按下时启动；拖拽中保持；鼠标松开时调用 End。
    static void Begin (const juce::String& target)
    {
        s_pending = target;
        s_active = true;
    }
    static bool IsActive() noexcept { return s_active; }
    static juce::String GetPending() noexcept { return s_pending; }
    // 时间线在自动化片段上松开时消费（绑定完成）。
    static juce::String Consume()
    {
        juce::String result = s_pending;
        s_pending.clear();
        s_active = false;
        return result;
    }
    static void Cancel()
    {
        s_pending.clear();
        s_active = false;
    }

private:
    static juce::String s_pending;
    static bool s_active;
};

//==============================================================================
// 自动化目标描述（第 10 轮规格：按控件类型做数值安全映射）。
// 解析 "bpm" / "timesig:num|den" / "track:<id>:volume|pan" /
// "plugin:<track>:<node>:<param>" 为物理值域 + 类型（Toggle/整数/浮点）。
// 插件参数优先用插件自身的文本 API（getText/getValueForText）显示与解析
// （如 "-6.0 dB" / "120 BPM"）；宿主控件用数值格式化。
struct AutomationTargetDescriptor
{
    bool valid = false;
    bool is_toggle = false;     // 开关：只有 0/1 两态
    bool is_integer = false;    // 整数参数（如 BPM/拍号）：数值只取整数
    double min_value = 0.0;     // 物理最小值（纵轴底部）
    double max_value = 1.0;     // 物理最大值（纵轴顶部）
    juce::String unit;          // 单位（"BPM" / "dB" 等；空 = 无）
    juce::String display_name;  // 菜单显示名（如 "Vital: Cutoff (Hz)"）
    // 数值显示/解析（插件参数用插件文本 API；宿主控件用默认数值格式）。
    std::function<juce::String (double normalized)> format_value;
    std::function<double (const juce::String& text)> parse_value;

    juce::String Format (double normalized) const;
    double ToPhysical (double normalized) const;
    double ToNormalized (double physical) const;
    // 按控件类型吸附归一化值（Toggle -> 0/1；整数 -> 1/步数刻度；浮点自由）。
    double SnapNormalized (double normalized) const;
};

// 解析目标规格（无效目标返回 valid=false）。
AutomationTargetDescriptor DescribeAutomationTarget (ProjectModel& model,
                                                     AudioEngine& engine,
                                                     const juce::String& target);

//==============================================================================
// 最近操作控件（第 10 轮规格）：记录最近 3 个被操作的控件
// （宿主控件 + 插件参数），自动化片段右键菜单动态列出以便快速绑定。
class RecentAutomationTargets final
{
public:
    struct Entry
    {
        juce::String display_name;
        juce::String target;
    };

    // 记录一次控件操作（最新在前；去重；最多保留 3 条）。
    static void Record (const juce::String& display_name, const juce::String& target);
    static const std::vector<Entry>& Get() noexcept { return s_entries; }
    static void Clear() noexcept { s_entries.clear(); }

private:
    static std::vector<Entry> s_entries;
};

//==============================================================================
// 自动化曲线编辑器（第 9 轮 P2-6 + 第 10 轮规格升级）：
// - X 轴：时间（拍），网格细分跟随钢琴窗设置（模型 gridDivision）；
// - Y 轴：真实物理值映射（最高/最低值随控件类型动态适配；
//   Toggle 只显示 0/1 两态、整数参数只落整数刻度、浮点连续）；
// - 关键点：左键按下并滑动——经过的节拍线逐格生成关键点；
//   已有关键点拖拽移动（按控件类型吸附）；双击关键点 = 输入精确数值；
// - 插值模式：阶梯（Step）/ 线性（Linear）（Spline 兼容旧工程仅保留求值）；
// - 目标绑定：Ctrl+拖拽目标控件到时间线自动化片段；片段右键菜单
//   "最近控件" 快捷绑定（最后 3 个操作过的控件）。
class AutomationEditorWindow final : public juce::DocumentWindow
{
public:
    AutomationEditorWindow (ProjectModel& model, AudioEngine& engine, int track_id, int clip_id,
                            std::function<void()> on_closed);
    void closeButtonPressed() override;

    // 第 158 轮探针：内容区截图用（编辑器组件是 private 的嵌套类，探针拿不到；
    // 整窗截图在无设备环境里拿到的是空内容）。
    juce::Component* DebugGetEditorComponent() noexcept { return getContentComponent(); }

private:
    class AutomationEditorComponent final : public juce::Component,
                                            private juce::ValueTree::Listener,
                                            private juce::ScrollBar::Listener
    {
    public:
        AutomationEditorComponent (ProjectModel& model, AudioEngine& engine,
                                   int track_id, int clip_id);
        ~AutomationEditorComponent() override;

        void resized() override;
        void paint (juce::Graphics& g) override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
        void mouseUp (const juce::MouseEvent& event) override;
        void mouseWheelMove (const juce::MouseEvent& event,
                             const juce::MouseWheelDetails& wheel) override;
        void mouseDoubleClick (const juce::MouseEvent& event) override;

    private:
        double BeatToX (double beat) const noexcept;
        double XToBeat (double x) const noexcept;
        double ValueToY (double value) const noexcept;
        double YToValue (double y) const noexcept;
        // 命中关键点（16px 容差）。
        int HitTestPoint (juce::Point<float> pos) const;
        // 吸附到网格（时间轴）。
        double SnapBeatToGrid (double beat) const noexcept;
        // 按当前目标控件类型吸附归一化值（Toggle/整数/浮点）。
        double SnapValueForTarget (double normalized) const;
        void RefreshContentSizes();
        // 目标绑定对话框（宿主控件 / 轨道推子 / 插件参数 + 最近控件）。
        void ShowBindTargetMenu();
        // 插值模式菜单（Step / Linear）。
        void ShowCurveModeMenu();
        void SetGridDivision (double unit_beats);
        // 第 17 轮（用户问题 12）：网格按钮文案 + 横向滚动条范围/滚动处理。
        void UpdateGridButtonText();
        void UpdateScrollBarRange();
        // 第 166 轮：内容总宽（滚动条范围与滚轮滚动共用一份，免得两处算不同）。
        double ContentWidth() const;
        void RefreshTitle();
        // 双击输入精确物理值（Toggle 弹开关菜单、整数弹整数框、浮点弹数值框）。
        void EditPointValueDialog (int point_id);

        // juce::ValueTree::Listener
        void valueTreeChildAdded (juce::ValueTree&, juce::ValueTree&) override { repaint(); }
        void valueTreeChildRemoved (juce::ValueTree&, juce::ValueTree&, int) override { repaint(); }
        void valueTreePropertyChanged (juce::ValueTree& tree,
                                       const juce::Identifier& property) override;
        // juce::ScrollBar::Listener：横向滚动（第 17 轮）。
        void scrollBarMoved (juce::ScrollBar* scroll_bar, double new_range_start) override;

        ProjectModel& _model;
        AudioEngine& _engine;
        int _track_id;
        int _clip_id;

        august::ui::ManualButton _manual_button { juce::String (u8"7. 自动化编辑器") };
        juce::Label _title_label;
        juce::Label _target_label;
        // 第 156 轮：目标行的颜色随绑定状态变（text / danger / dim）。
        // ★ 只在构造时 BindRefresh 一次 —— 每次 RefreshTitle 调 BindColour
        //   会往主题监听表里不断追加闭包（监听器无上限，长时间开着窗口会涨）。
        august::ui::ThemeSlot _target_slot = august::ui::ThemeSlot::accent;
        juce::TextButton _bind_button;
        juce::TextButton _curve_button;
        // 第 17 轮（用户问题 12）：网格细分按钮 + 横向滚动条。
        // 网格原来只能通过菜单改、且 _grid_unit_beats 只在用户改过之后才同步，
        // 初始值可能与工程设置不一致 → 吸附粒度看起来"没法调"。
        juce::TextButton _grid_button;
        juce::ScrollBar _h_scroll { false };
        double _scroll_x = 0.0;

        // 关键点拖拽状态。
        // 第 158 轮：新增 kTension —— 拖动**段中点的渐变控制点**（不改端点值，
        // 只改这一段关键点之间的弯曲程度，存在段起点关键点的 tension 上）。
        enum class DragMode { kNone, kCreate, kMove, kEraseSweep, kTension };
        DragMode _drag_mode = DragMode::kNone;
        int _drag_point_id = -1;
        // 正在拖的渐变控制点：所在段的两个端点值（纵向拖动 → 归一化 t_mid → 张力）。
        double _tension_y0 = 0.0;
        double _tension_y1 = 0.0;
        // 命中段中点的渐变控制点，返回段起点关键点 id；没命中返回 -1。
        int HitTestTensionHandle (juce::Point<float> pos) const;
        double _last_created_beat = -1.0;   // 拖拽绘制：上次落点的拍（逐格生成点）
        // 第 18 轮：上次落点的值（路径插值需要起点值才算得出中间格的值）。
        double _last_created_value = 0.0;
        // 第 17 轮（用户问题 2）：右键扫过的关键点全部删除。
        // 记录上一次扫过的拍，扫掠时沿路径插值删除中间拍线上的关键点
        // （鼠标移动是离散事件，快速拖动会跳过中间的拍线）。
        double _last_erase_beat = -1.0;

        //==========================================================================
        // 第 129 轮（用户："自动化编辑和钢琴窗 CC 编辑都可以 Ctrl+拖动框选关键点
        // （异或），然后不按 Ctrl 拖动其中一个可以移动它们"）：
        // 选中集用**拍位**记（关键点唯一标识就是拍位，删/加都不用管 id）。
        //==========================================================================
        std::vector<double> _selected_beats;
        bool _marquee = false;
        juce::Point<float> _marquee_a, _marquee_b;
        std::vector<std::pair<double, double>> _move_original;   // (beat, value)
        std::vector<std::pair<double, double>> _move_current;
        double _move_anchor_px = 0.0;
        double _move_anchor_value = 0.0;
        bool IsBeatSelected (double beat) const noexcept;
        void ToggleBeatSelection (double beat);
        void DeletePointsAtBeats (const std::vector<double>& beats);

        double _pixels_per_beat = 48.0;
        double _grid_unit_beats = 0.25;
        // 第 105 轮（用户：三套网格互不影响）：自动化窗口自己记档位，
        // 绝不写回模型；打开时从模型取一次初值，之后各改各的。
        GridDivision _local_grid_division = (GridDivision) 0;
        // 第 105 轮（用户："网格细分较密时会卡"）：竖线/小节线合并成**一个 Path**
        // 一次描边；只在 (档位, 片段长, 每拍像素, 宽度) 变化时重建。
        juce::Path _grid_lines_path;
        juce::Path _grid_bar_path;
        double _grid_path_key_unit = -1.0;
        double _grid_path_key_len = -1.0;
        double _grid_path_key_ppb = -1.0;
        int    _grid_path_key_w = -1;
        // 第 166 轮（用户："用拖动条网格没有跟上"）：网格 x 位置里含滚动偏移，
        // 缓存键漏了这一项 → 拖动横向滚动条时网格 Path 一直命中旧缓存，画面里
        // 曲线/关键点跟着滚、网格线纹丝不动。
        double _grid_path_key_scroll = -1.0e30;
        void EnsureGridPaths (double clip_length);
        static constexpr double kMinPixelsPerBeat = 16.0;
        static constexpr double kMaxPixelsPerBeat = 256.0;
        static constexpr int kAxisHeight = 24;
        static constexpr int kGridHeight = 400;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AutomationEditorComponent)
    };

    std::function<void()> _on_closed;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AutomationEditorWindow)
};

} // namespace august
