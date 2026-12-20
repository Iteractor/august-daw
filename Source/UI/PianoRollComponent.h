#pragma once

#include <JuceHeader.h>

#include "ManualButton.h"
#include "ToolGroup.h"   // 第 54 轮：可折叠工具组
#include "NoteEditOps.h" // 第 84 轮：HumanizeParams（结构化人性化参数）
#include "Model/ProjectModel.h"
#include "SharedLayout.h"

namespace august {

// 第 103 轮 f 探针用：最近一次 lane 绘制画出的手柄条数。
int GetDebugLaneHandleCount() noexcept;


//==============================================================================
// 钢琴窗顶层窗口：点击关闭按钮时通过回调销毁（MainComponent 负责所有权）。
class PianoRollWindow final : public juce::DocumentWindow
{
public:
    PianoRollWindow (std::function<void()> on_closed);
    void closeButtonPressed() override;
    // 第 140 轮：最小化 / 失去激活 → 收掉还按着的试听音。
    void minimisationStateChanged (bool isNowMinimised) override;
    void activeWindowStatusChanged() override;

private:
    std::function<void()> _on_closed;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PianoRollWindow)
};

//==============================================================================
// 钢琴窗编辑器：左侧钢琴键盘 + 右侧音符网格。
// 交互：左键单击空白处创建音符（尾部对齐网格，按住 Shift 自由），拖拽音符中间移动，
//       拖拽音符右缘改长度，右键或 Alt+点击删除音符；Ctrl+左键框选音符（Ctrl = 取反），
//       空白处**不按 Ctrl 拖动 = 平移视图**（第 84 轮 ⑥），
//       Ctrl+C/V 复制粘贴、Ctrl+A 全选、Delete 删除、Ctrl+X 剪切、Ctrl+上/下 升降八度。
// 网格细分在钢琴窗页面内选择（本地，不与时间线/自动化同步，第 84 轮 ③）；Ctrl+滚轮缩放。
// 播放指针只在钢琴窗内操作时移动（OnSeekPlayhead 同步到引擎）；
// 放置音符时试听（OnPreviewNoteOn/Off）；片段长度随音符内容自动伸缩。
// 第 8 轮：播放按钮模式由所在窗口决定（主时间线片段 = Segment；pattern 内 = Pattern），
// 不再提供模式下拉选择；播放中播放头实时跟随（OnGetPlayheadBeats）。
// 第 131 轮：与当前 MIDI 片段时间区间相交的一条自动化片段。
// start/length 是"当前片段所在坐标系"的拍（主树 = 全曲拍；pattern 内 = pattern 局部拍），
// 因此与钢琴窗横轴（片段内局部拍）的换算是 lane_beat = clip_start_in_container + point.beat - clip_start。
struct IntersectingAutomationClip
{
    int clip_id = 0;
    double start_beat = 0.0;
    double length_beats = 0.0;
    juce::String target;
    juce::String label;
    juce::Colour colour;
};

class PianoRollComponent final : public juce::Component,
                                 private juce::ValueTree::Listener,
                                 private juce::Timer
{
public:
    PianoRollComponent (ProjectModel& model, int track_id, int clip_id,
                        double pattern_loop_beats = 0.0);
    ~PianoRollComponent() override;

    void resized() override;
    // 第 57 轮（用户：“打开音符编辑界面移动一下才刷新出来”）：
    // 首次加到窗口上时视口尺寸可能还是 0，导致内容尺寸算成 0、
    // 且“定位到常用音域”被跳过 → 界面看起来是空白的。这里在层级变化后异步补一次布局。
    void parentHierarchyChanged() override;
    // 第 19 轮：工具按钮上右键 = 打开参数对话框（这些子按钮在构造时注册了
    // addMouseListener(this, false)，因此它们的右键会先送到本组件）。
    void mouseDown (const juce::MouseEvent& event) override;

    // 在钢琴窗内点击/操作时回调：把播放指针同步到全局（绝对拍）。
    std::function<void (double beats)> OnSeekPlayhead;
    // 放置音符试听回调（MainComponent 注入，接引擎 PreviewNoteOn/Off）。
    std::function<void (int pitch, float velocity)> OnPreviewNoteOn;
    std::function<void (int pitch)> OnPreviewNoteOff;
    // 空格试听（第 4 轮）：只播放当前打开的片段（MainComponent 注入）。
    std::function<void (int track_id, int clip_id)> OnToggleAudition;
    // 第 92 轮（用户："空格和开始键试听不同步，会同时播放"）：
    // 空格与 ▶ 现在走同一条播放路径，进入前先调这个把"片段试听"那条收掉。
    std::function<void()> OnStopAudition;
    // 第 24 轮："听全部"打开时，空格改为从当前播放头开始播整曲
    // （这样能听到其它轨道；关掉时仍走 OnToggleAudition 的单独试听）。
    std::function<void (int track_id, int clip_id)> OnPlayAllTracks;
    // 播放按钮（第 7 轮；第 8 轮模式由 MainComponent 按窗口决定）。
    std::function<void (int track_id, int clip_id)> OnPlayClicked;
    // 读取全局播放头（拍；MainComponent 注入）——播放中播放头实时跟随（第 8 轮）。
    std::function<double()> OnGetPlayheadBeats;
    // 第 22 轮（用户要求）：上下键在这条轨道与相邻轨道之间快速切换。
    // 钢琴窗自己算出"相邻的、有音符的片段"，再请 MainComponent 打开它
    // （窗口所有权在 MainComponent，钢琴窗不能自己重建窗口）。
    std::function<void (int track_id, int clip_id)> OnRequestOpenClip;
    // 第 132 轮：主界面当前选中的片段。A 模式优先把“我选中的那条自动化”
    // 设成正在编辑的目标（钢琴窗自己不持有时间线的选中集合）。
    std::function<std::vector<int>()> OnGetSelectedClipIds;

    // pattern 内钢琴窗（第 7 轮）：设置所在 pattern 的循环长度（0 = 非 pattern）。
    // 超出该长度的音符被忽略（变暗显示），片段长度不再随音符超出循环。
    void SetPatternLoopBeats (double beats) noexcept
    {
        _pattern_loop_beats = juce::jmax (0.0, beats);
        if (_note_grid.isVisible())
            _note_grid.repaint();
    }

    bool keyPressed (const juce::KeyPress& key) override;
    void timerCallback() override;

    // 当前选中音符（note id 列表；空表示没选中）。
    // 第 31 轮移到 public：回归测试需要断言框选结果，未来"选中态驱动的
    // 菜单/工具栏"也要读它（纯只读查询，不改对象布局）。
    std::vector<int> GetSelectedNoteIds() const;

private:
    class PianoKeyboardComponent final : public juce::Component
    {
    public:
        PianoKeyboardComponent (PianoRollComponent& owner) : _owner (owner) {}
        void paint (juce::Graphics& g) override;
        void resized() override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseUp (const juce::MouseEvent& event) override;
        // 第 130 轮：钢琴键上的滚轮转给网格视口（纵向滚动，两视口联动）。
        void mouseWheelMove (const juce::MouseEvent& event,
                             const juce::MouseWheelDetails& wheel) override;
        // 第 14 轮：底部力度/声像条的切换按钮（左侧）。
        juce::TextButton _lane_toggle { u8"Vel" };
    private:
        PianoRollComponent& _owner;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PianoKeyboardComponent)
    };

    class NoteGridComponent final : public juce::Component
    {
    public:
        NoteGridComponent (PianoRollComponent& owner) : _owner (owner) {}
        void paint (juce::Graphics& g) override;
        // 第 103 轮诊断：背景缓存状态（探针用）。
        juce::String DebugBgCacheInfo() const
        {
            // 追加缓存内部采样像素（区分"缓存内容错"与"合成错"）。
            juce::Colour s1, s2;
            if (_bg_cache.isValid())
            {
                s1 = _bg_cache.getPixelAt (juce::jmin (8, _bg_cache.getWidth() - 1),
                                           juce::jmin (8, _bg_cache.getHeight() - 1));
                s2 = _bg_cache.getPixelAt (juce::jmin (200, _bg_cache.getWidth() - 1),
                                           juce::jmin (60, _bg_cache.getHeight() - 1));
            }
            return juce::String ("valid=") + (_bg_cache.isValid() ? "1" : "0")
                 + " " + juce::String (_bg_cache.getWidth()) + "x" + juce::String (_bg_cache.getHeight())
                 + " key=" + _bg_key
                 + " px=[" + juce::String::toHexString (s1.getARGB())
                 + "," + juce::String::toHexString (s2.getARGB()) + "]"
                 + " view=(" + juce::String (_owner._grid_viewport.getViewPositionX())
                 + "," + juce::String (_owner._grid_viewport.getViewPositionY()) + ")"
                 + " grid=" + juce::String (getBoundsInParent().toString());
        }
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
        void mouseUp (const juce::MouseEvent& event) override;
        void mouseWheelMove (const juce::MouseEvent& event,
                             const juce::MouseWheelDetails& wheel) override;
        // 橡皮擦：删除鼠标位置处的音符（右键按住拖动沿路径删除）。
        void EraseNoteAt (juce::Point<float> position);
    private:
        PianoRollComponent& _owner;
        // 第 84 轮（用户 15：音符上百后性能）：音高行填充 + 音高网格线 + 时间网格是
        // **与音符无关的固定开销**（实测 50 个音符就已经 22ms/帧，1000 个才 28ms）。
        // 把这一层缓存成一张背景图，只在尺寸/缩放/网格/拍号变化时重建。
        juce::Image _bg_cache;
        juce::String _bg_key;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NoteGridComponent)
    };

    // 第 15 轮（用户问题 4）：底部力度/声像条改为**固定页脚**子组件。
    // 旧实现把它画在随网格滚动的 NoteGridComponent 内容里（内容高 732+90px），
    // 打开时完全在视口下方、必须滚到底才可能够到，因此"调整响度没有效果"。
    // 现在它是独立组件，始终贴在视口底部，鼠标 Y 直接就是值（无需减滚动偏移）。
    class LaneComponent final : public juce::Component
    {
    public:
        LaneComponent (PianoRollComponent& owner) : _owner (owner) {}
        // 第 123 轮探针用：按 (拍, 值) 模拟一次 lane 落点。
        void DebugApplyAtValue (double beat, float value)
        {
            const float margin = 8.0f;
            const float usable = juce::jmax (1.0f, (float) getHeight() - margin * 2.0f);
            _has_last = false;
            _solo_note_id = 0;
            ApplyAt (juce::Point<float> ((float) _owner.BeatToLaneX (beat),
                                         margin + usable * (1.0f - value)));
        }
        int DebugGetSoloNote() const noexcept { return _solo_note_id; }
        // 第 126 轮探针用：同一手势内继续拖动（保留 _has_last 与单音符锁定）。
        void DebugDragTo (juce::Point<float> position) { ApplyAt (position); }
        // 第 126 轮：CC 曲线模式（声像 / 表情 / 自定义 CC 都是曲线）。
        bool IsCurveMode() const noexcept
        {
            return _owner._lane_mode != PianoRollComponent::LaneMode::kVelocity;
        }
        int CurrentCcNumber() const noexcept;
        // 第 127 轮：曲线区的值↔像素换算。左上角有 16px 的四段选择器，
        // 曲线不能画到它下面去（否则满值 1.0 的关键点会被选择器盖住）。
        static constexpr float kCurveTop = 20.0f;
        float CurveValueAtY (float y) const noexcept;
        float CurveYForValue (double value) const noexcept;
        // 第 128 轮：曲线编辑手势（与自动化编辑器同一套：拖动=画、右键=擦除、
        // 双击=输数值）。kCreate 时沿网格逐格补点（PathFill::Walk）。
        enum class CurveDrag { kNone, kMove, kCreate, kErase, kTension };
        CurveDrag _cc_drag_mode = CurveDrag::kNone;
        double _cc_last_beat = -1.0;
        double _cc_last_value = 0.0;
        void ShowCurveModeMenu();
        void ShowCurveValueDialog (double beat);

        // 第 129 轮（用户："CC 编辑也可以 Ctrl+拖动框选关键点（异或），
        // 然后不按 Ctrl 拖动其中一个可以移动它们"）：
        std::vector<double> _cc_selected_beats;
        bool _cc_marquee = false;
        juce::Point<float> _cc_marquee_a, _cc_marquee_b;
        std::vector<std::pair<double, double>> _cc_move_original;   // (beat, value)
        std::vector<std::pair<double, double>> _cc_move_current;
        double _cc_move_anchor_beat = -1.0;
        double _cc_move_anchor_value = 0.0;
        bool IsCurvePointSelected (double beat) const noexcept;
        void ToggleCurvePointSelection (double beat);
        void DeleteSelectedCurvePoints();
        void MoveSelectedCurvePoints (double anchor_beat, double anchor_value,
                                      double beat, double value);
        // 当前选中的曲线关键点（-1 = 没有）；Delete 键用它。
        // 第 130 轮：框选 / Ctrl 多选填的是 _cc_selected_beats，_cc_selected_index
        // 常被置 -1 —— 旧判据让 Delete 永远不满足。改成读真实选区。
        double SelectedCurveBeat() const noexcept
        {
            if (! _cc_selected_beats.empty())
                return _cc_selected_beats.front();
            return _cc_selected_beat >= 0.0 ? _cc_selected_beat : -1.0;
        }
        bool HasCurveSelection() const noexcept
        {
            return ! _cc_selected_beats.empty() || _cc_selected_beat >= 0.0;
        }
        void ClearCurveSelection() noexcept
        {
            _cc_selected_index = -1;
            _cc_selected_beat = -1.0;
            _cc_selected_beats.clear();
            repaint();
        }
        void paint (juce::Graphics& g) override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
        void mouseUp (const juce::MouseEvent& event) override;

        //======================================================================
        // 第 131 轮：自动化片段模式。多条曲线叠加显示，共用一套编辑手势
        //（对照自动化编辑器：左键逐格画 / 拖点、右键扫掠擦除、Delete 删选中点）。
        //======================================================================
        bool IsAutomationMode() const noexcept
        {
            return _owner._lane_mode == PianoRollComponent::LaneMode::kAutomation;
        }
        void DrawAutomationLanes (juce::Graphics& g, float label_w, float margin, float usable);
        bool AutomationMouseDown (const juce::MouseEvent& event);
        bool AutomationMouseDrag (const juce::MouseEvent& event);
        void ClearAutomationSelection();
        void DeleteSelectedAutomationPoints();
        int ResolveActiveAutoClip (int requested) const;
        const IntersectingAutomationClip* FindAutoClip (int clip_id) const;

        // 选中态：按 (clip_id, beat) 存，跨片段不串。
        struct AutoPointRef { int clip_id; double beat; };
        std::vector<AutoPointRef> _auto_selected;
        bool _auto_marquee = false;
        juce::Point<float> _auto_marquee_a, _auto_marquee_b;
        CurveDrag _auto_drag_mode = CurveDrag::kNone;
        double _auto_last_beat = -1.0;
        double _auto_last_value = 0.0;
        int _auto_active_clip = 0;      // 当前被编辑的自动化片段（0 = 用列表第一个）
        // 第 158 轮：拖 lane 上的「段内渐变控制点」（kTension）时的上下文。
        int _auto_tension_clip = 0;
        int _auto_tension_point_id = 0;
        double _auto_tension_y0 = 0.0;
        double _auto_tension_y1 = 0.0;
        struct AutoTensionHit
        {
            int clip_id = 0;
            int point_id = 0;
            double y0 = 0.0;
            double y1 = 0.0;
            double lane_beat = 0.0;
        };
        bool HitTestAutoTensionHandle (juce::Point<float> pos, AutoTensionHit& out) const;
        bool IsAutoPointSelected (int clip_id, double beat) const noexcept;
        void ToggleAutoPointSelection (int clip_id, double beat);

        // 第 130 轮探针用：走**真实**的 mouseDown/mouseDrag/mouseUp（右键），
        // 验证"扫掠擦除"不再被早退挡住。
        void DebugRightErase (double from_beat, double to_beat, double value01)
        {
            const float y = CurveYForValue (value01);
            auto src = juce::Desktop::getInstance().getMainMouseSource();
            const auto mods = juce::ModifierKeys (juce::ModifierKeys::rightButtonModifier);
            const auto now = juce::Time::getCurrentTime();
            const juce::Point<float> p0 ((float) _owner.BeatToLaneX (from_beat), y);
            const juce::Point<float> p1 ((float) _owner.BeatToLaneX (to_beat), y);
            const juce::MouseEvent down (src, p0, mods, 1.0f, 0, 0, 0, 0,
                                         this, this, now, p0, now, 1, false);
            mouseDown (down);
            const juce::MouseEvent drag (src, p1, mods, 1.0f, 0, 0, 0, 0,
                                         this, this, now, p0, now, 1, false);
            mouseDrag (drag);
            mouseUp (drag);
        }
    private:
        void ApplyAt (juce::Point<float> position);
        PianoRollComponent& _owner;
        bool _dragging = false;
        // 第 18 轮：路径插值起点（上一次已处理的落点的拍与值）。
        // 新手势（按下）与手势结束（松开）时复位——复位后第一次落点只写该点。
        bool _has_last = false;
        // 第 123 轮：本段手势锁定的单个音符（0 = 不锁定）。
        int _solo_note_id = 0;
        double _last_beat = 0.0;
        float _last_value = 0.0f;
        // 第 126 轮：自定义 CC 号 + 曲线关键点的选中/拖动状态。
        int _cc_number = 1;
        int _cc_selected_index = -1;
        double _cc_selected_beat = -1.0;
        bool _cc_dragging = false;
        double _cc_drag_beat = -1.0;
        int _cc_drag_ease = 0;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LaneComponent)
    };

    //==============================================================================
    // 【第 31 轮】顶部播放位置条（用户要求："像音量/声相调整一样固定显示，但放在
    // 最上面"）。固定在网格视口上方、不随纵向滚动；点击/拖动 = 调整播放位置。
    // 左侧 kKeyWidth 区域复用为**非模态状态提示**（取代工具未框选时的模态弹窗）。
    class SeekBarComponent final : public juce::Component
    {
    public:
        SeekBarComponent (PianoRollComponent& owner) : _owner (owner) {}
        void paint (juce::Graphics& g) override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
    private:
        // 条内 x（组件局部）-> 内容拍位（与 BeatToLaneX 同一套视口换算的逆运算）。
        double XToSeekBeat (float x) const noexcept;
        PianoRollComponent& _owner;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SeekBarComponent)
    };

    //==========================================================================
    // 第 83 轮 B9：小节/拍标尺（网格正上方约 22px 的固定条）。
    // 顶部原本只有"播放位置条"（SeekBar，拖它 = 定位播放头），不算标尺；
    // 这里单列一条只读 ruler：画小节号与拍号（如 1 2 3 4 | 2 2 3 4），
    // 小节线比拍线更亮更粗。x 换算与 SeekBar / Lane 同用 BeatToLaneX。
    //==========================================================================
    class RulerComponent final : public juce::Component
    {
    public:
        RulerComponent (PianoRollComponent& owner) : _owner (owner) {}
        void paint (juce::Graphics& g) override;
    private:
        PianoRollComponent& _owner;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (RulerComponent)
    };

    //==========================================================================
    // 第 83 轮 B21：钢琴键盘区 / 网格区与底部 lane 之间的可拖动分界线（~6px）。
    // 拖动时按下方的 lane 高度占总高比例拉长/缩短（夹 kMinLaneRatio..kMaxLaneRatio），
    // lane 内部刻度/手柄按新高度等比重算（LaneComponent::paint 本就按 usable 比例画）。
    //==========================================================================
    class LaneDividerComponent final : public juce::Component
    {
    public:
        LaneDividerComponent (PianoRollComponent& owner) : _owner (owner) {}
        void paint (juce::Graphics& g) override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
    private:
        PianoRollComponent& _owner;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LaneDividerComponent)
    };

    // 编辑交互模式
    enum class EditMode { kNone, kCreate, kMove, kResize, kErase };
    // 第 14 轮：底部条形编辑区模式（力度 / 声像）。
    // 第 54 轮（表现力层）：新增表情 lane（音符的 expression 0..1 -> MIDI CC）。
    // 第 126 轮（用户："让 pan/express 等 CC 参数变成唯一的曲线，多个 CC 分开，
    // 让我可以自定义 CC"）：声像 / 表情不再写"逐音符的属性"，而是编辑片段上的
    // CC 曲线；kCc = 自定义 CC 号（_cc_number）。
    // 第 131 轮：kAutomation = 叠加显示/编辑与当前片段相交的自动化片段曲线。
    enum class LaneMode { kVelocity, kPan, kExpression, kCc, kAutomation };
    static constexpr int kNumLaneModes = 5;
    // 第 132 轮：五段选择器的命中与绘制共用同一份段宽。
    // 此前绘制按 5 段、命中按 4 段且把 seg 夹到 0..3 —— 最右侧的 A 永远
    // 落进 C 段，点 A 弹出的是“CC 号”菜单，自动化模式根本进不去。
    static int LaneSegmentAtX (float x) noexcept
    {
        const float seg_w = (float) kKeyWidth / (float) kNumLaneModes;
        return juce::jlimit (0, kNumLaneModes - 1,
                             (int) (x / juce::jmax (1.0f, seg_w)));
    }

    struct EditState
    {
        EditMode mode = EditMode::kNone;
        int note_id = -1;
        double note_original_start = 0.0;
        double note_original_length = 0.25;
        int note_original_pitch = 60;
        double drag_offset_beats = 0.0;   // 光标相对音符头的位置（拍）
        int drag_offset_pitch = 0;        // 光标相对音符音高的半音数
        int preview_pitch = -1;           // 试听中的音符音高（松开时 NoteOff）
        bool group_drag = false;          // 是否同步作用于全部选中音符
        bool snap_enabled = true;         // 第 15 轮：本次拖拽是否吸附（Shift = 自由）
        // 第 17 轮（用户问题 9）：本次手势是否真的拖动过光标。
        // juce::Component 在"按下-松开（未移动）"时也会派发一次 mouseDrag，
        // 旧代码据此重算音符起点/长度，于是"只是点一下放一个音符"也会被改写
        // （表现为音符头往前移、时值也变了）。只有真正移动超过阈值才算拖拽。
        bool did_drag = false;
        juce::Point<float> drag_origin;   // 按下时的光标位置（阈值判定用）
        // 第 87 轮（用户："放音符时上下移动鼠标能换音高，为什么被你吃了"）：
        // 这个音符是"空白处按下新建"的。新建手势下拖动同时改**长度（左右）**
        // 与**音高（上下）**；拖已有音符的右缘则只改长度（不该挪音高）。
        bool created_by_drag = false;
        // 群组数据：(note_id, 原始音高, 原始起点, 原始长度, 原始力度, 原始声像)
        // 第 20 轮（用户问题 4）：多带两个字段——移动音符时要**同步移动**该音符在
        // 底部力度/声像条上的条与手柄（手柄位置跟起点走、条高跟力度/声像走），
        // 群组移动也必须逐个保持各自的力度/声像，不能只搬起点。
        std::vector<std::tuple<int, int, double, double, double, double>> group_notes;
        // 第 155 轮：拖动试听用的音高集合（起始音高 + 力度 + 当前已发声的音高）。
        // 放在 EditState 里是因为它和"本次手势"同生命周期，手势结束统一清空。
        std::vector<int> audition_base_pitches;
        std::vector<float> audition_vels;
        std::vector<int> audition_sounding_pitches;
        // 第 20 轮（用户问题 4）：本次拖拽是否同步驱动底部条的值
        // （拖拽对象被选中时 = 是）。同步值是"按下时光标在条区对应的高度"，
        // 手势开始时记录一次，移动过程中保持不变。
        bool drag_links_lane = false;
        float drag_lane_value = 0.0f;

        //==========================================================================
        // 第 27 轮（用户报告："音符没法左右移动了"）。
        //
        // 真因：切开工具（`_split_tool_button`，一个 ToggleButton）被误触打开后，
        // 音符网格的 mouseDown 只要看到它是打开的，就在按下瞬间执行切分并 return ——
        // **"拖动音符"这个最常用的手势被整条吞掉**，音符看起来完全动不了。
        // 而那个开关只是工具条上一个小小的勾选框，很容易点过一次就没注意。
        //
        // 修法：把切分**推迟到 mouseUp**。按下时只记下"待切分的目标 + 切点"，
        // 期间光标移动超过阈值（= 用户在拖）就取消切分、按移动处理；
        // 真的一下都没动（= 单击）才执行切分。
        // 于是语义变成"点一下 = 切开，拖一下 = 移动"，两种工具不再互相吞手势。
        bool split_on_click = false;
        double split_beat = 0.0;
        std::vector<int> split_targets;

        //==========================================================================
        // 第 46 轮（性能，"群组拖动有点卡"）：
        // 群组拖动时**每次鼠标事件**都会把选中音符的起点/音高逐个写回模型 ——
        // 而拖动量是**量化到网格**的，相邻两个事件绝大多数落在同一格里，写进去的值
        // 一模一样，却照样触发一轮属性变更（并按 N 个音符放大）。于是"卡"。
        // 这里记住"上一次真正写进模型的值"，值没变就直接跳过整个循环（O(N) → O(1)）。
        //==========================================================================
        bool group_move_applied = false;
        double group_move_delta_beats = 0.0;
        int group_move_delta_pitch = 0;
        bool group_resize_applied = false;
        double group_resize_delta_beats = 0.0;
    };

    // 框选状态（Ctrl+左键）
    struct MarqueeState
    {
        bool active = false;
        double start_beat = 0.0;
        int start_pitch = 60;
        double current_beat = 0.0;
        int current_pitch = 60;
    };

    //==========================================================================
    // 第 84 轮 ⑥：空白处"不按 Ctrl 拖动 = 平移视图"的状态。
    //
    // 为什么按下时不当场建音符：旧实现在空白处按下就 AddNote，拖动时改长度。
    // 现在拖动的语义变成平移，若仍先建音符，一次平移就会留下一个"点出来的音"。
    // 因此按下降级成"待定"：位移超过 4px -> 进平移；一直没动（= 单击）
    // 才在 mouseUp 里建一个"一个网格单元长"的音符（原来的单击语义）。
    //==========================================================================
    struct PanViewState
    {
        bool active = false;
        bool panning = false;
        juce::Point<float> press_position;      // 按下点（网格内容坐标，用于单击建音符）
        bool press_snap_enabled = true;         // 按下的吸附偏好（Shift = 自由）
        int view_x_at_press = 0;                // 按下时的视口滚动位置（平移基准）
        int view_y_at_press = 0;
    };

    juce::ValueTree GetClip() const noexcept;
    int HitTestNote (juce::Point<float> position) const;
    // 第 84 轮 ⑥：在空白处"单击"放一个音符（起点吸附网格，长度 = 一个网格单元）。
    // 从 NoteGridComponent::mouseUp 调用（拖动 = 平移，不建音符）。
    int CreateNoteAt (juce::Point<float> position, bool snap_enabled);
    // 第 87 轮（用户："幽灵音符切换要无缝，不重新开窗口"）：
    // 在**同一个窗口**里换到另一条轨道/片段（点幽灵音符时走这里），
    // 不销毁重建窗口 —— 重建会闪一下、丢掉缩放/网格/滚动位置。
public:
    void SetCurrentClip (int track_id, int clip_id, double pattern_loop_beats);
    // 第 140 轮（用户："按下试听键的同时最小化窗口，声音不停止"）：
    // 松开鼠标的消息可能永远收不到（窗口被最小化/切走），这里把"还在响的
    // 试听音"统一收掉 —— 音符预览与左下角钢琴键预览都算。
    void ReleaseAllPreviews();
    // 第 90 轮：探针用 —— 直接开关"看其它轨道"（不依赖按钮文字匹配）。
    // 第 90 轮：自愈 —— 保证 (_track_id, _clip_id) 一致且片段真实存在。
    // 任何一处失效都会让主层一个音符都画不出来，而幽灵层把本轨音符按 0.10 画一遍 ——
    // 用户看到的就是"本轨变透明"。
    void ReconcileClipAndTrack();
    int GetCurrentClipId() const noexcept { return _clip_id; }
    int GetCurrentTrackId() const noexcept { return _track_id; }
    int DebugGetEffectRepaintCount() const noexcept { return _effect_repaint_count; }
    // 第 97 轮探针用：特效状态表条目数（快速乱动播放头后必须回落到 0）。
    int DebugGetEffectStateCount() const noexcept { return (int) _note_effects.size(); }
    // 第 97 轮探针用：上一帧特效脏区（验证"擦旧"机制存在）。
    int DebugGetLastEffectRectWidth() const noexcept { return _last_effect_rect.getWidth(); }
    void DebugSetGhostNotes (bool on)
    {
        _show_ghost_notes = on;
        _ghost_notes_button.setToggleState (on, juce::dontSendNotification);
        _note_grid.repaint();
    }
private:
    //==========================================================================
    // 第 20 轮（用户问题 8）：音符绘制——渐变色 + 右端圆角。
    //
    // 为什么要在这里做成一个共用的绘制函数：
    //   · 音符颜色随轨道色变化，"渐变"必须由**轨道色**推导（不是一个写死的渐变），
    //     这样换轨道颜色/换主题时音符仍然协调；
    //   · 右端圆角 + 右缘一条竖线，让"音符在哪里结束"一眼可见——用户反馈
    //     "音符贴近时分隔不明显"，圆角端头正是解决这个的。
    struct NoteDrawStyle
    {
        juce::Colour base;          // 轨道色（渐变的来源）
        bool selected = false;      // 选中：暖色渐变 + 高亮描边
        bool dimmed = false;        // 超出 pattern 循环：整体压暗（不发声的提示）
        // 第 83 轮 B13：音符填充 alpha 随力度变化（轻音更淡）。
        float velocity = 1.0f;

        //--------------------------------------------------------------------------
        // 第 94 轮（用户第 4 项）：播放头效果。全部由绘制方算好再交给 DrawNote，
        // 这样提亮可以**裁在音符圆角形状内**，描边和垂直渐变不会被盖掉。
        //--------------------------------------------------------------------------
        // 第 95 轮（用户详细描述）：播放头对音符的三层效果。
        int   trail_end_px = -1;    // 白色拖影的右边界（屏幕 x；-1 = 没有拖影）
        float trail_alpha = 0.0f;   // 拖影贴播放头处的峰值 alpha
        float glow_alpha = 0.0f;    // 播放头右侧被"照亮"的峰值 alpha（距离远小于拖影）
        float flash = 0.0f;         // 整块猛地变亮（刚碰到开头那一下）
    };
    static void DrawNote (juce::Graphics& g, juce::Rectangle<int> rect, const NoteDrawStyle& style);
    // 力度/声像条（固定页脚）以"拍位"为操作单位：
    //   一个 x 位置对应一个拍位，作用于**所有从该拍位起始的音符**（用户问题 3：
    //   手柄与音符长度无关，是一条竖直的线）。
    // 条区 x（0 = 网格内容原点）-> 拍。扣除网格视口的水平滚动偏移，保证与上方音符对齐。
    double LaneXToBeat (float lane_x) const noexcept;
    // 拍位 -> 条区 x（绘制用；同样扣除水平滚动偏移）。
    float BeatToLaneX (double beat) const noexcept;
    // 第 18 轮（用户问题："有时候在音符设置区滑动太快设置不了途径音符的参数"）：
    // 作用于**路径区间**内的每一个音符，而不是某一个落点拍位。
    // 值沿"上一次落点 → 本次落点"这段路径线性插值（见 .cpp 里的详细说明）。
    //   from_beat / from_value : 上一次已处理的落点（手势起点）
    //   to_beat   / to_value   : 本次落点
    //   tolerance_beats        : 手柄命中容差（拍）——手柄只有几像素宽，
    //                            没有容差就"点不中"音符（旧的 0.001 拍 ≈ 0.06px）。
    //
    // 第 20 轮（用户问题 3）：增加 selection_only——
    //   有选中音符时**只改选中的那些**（特殊地：同一时刻有 A/B/C 三个音符、
    //   只选中了 A 和 B，那么只改 A 和 B，C 不动）；没有选中时保持旧行为
    //   （改该拍位上的全部音符），保证"什么都不选也能刷力度"仍然可用。
    // 第 123 轮：solo_note_id > 0 时整段手势只写这一个音符
    //（同一位置叠了多个音符、又没选中时，点谁改谁）。
    void ApplyLaneValueAlongPath (double from_beat, float from_value,
                                  double to_beat, float to_value,
                                  double tolerance_beats, bool selection_only,
                                  int solo_note_id = 0);
    // 第 20 轮（用户问题 4）：把当前条区手势的值同步给正在拖拽的音符
    // （移动音符时"同步移动那个音符对应的声相和音量条"）。
    void SyncLaneValueForNote (int note_id, double lane_value);
    // 当前条区模式对应的 0..1 值（0 = 底部，1 = 顶部）。
    float GetLaneValueAtY (float lane_y) const noexcept;
    void ToggleLaneMode();
    // 【第 31 轮】非模态状态提示：显示在顶部条左侧，约 4 秒后自动消失
    // （取代"请先框选..."这类 AlertWindow 模态弹窗——能用但不流畅）。
    void ShowStatusMessage (const juce::String& text);
    // 第 15 轮（用户问题 1）：吸附改为"向下取整"——四舍五入会把鼠标位置之前的
    // 音符挪到更早的网格点（"起始位置被错误地往前放了"）。
    double LocalSnapBeatToGrid (double beat) const noexcept
    {
        const double unit = GetLocalGridUnitBeats();
        if (unit <= 0.0)
            return juce::jmax (0.0, beat);
        return juce::jmax (0.0, std::floor (beat / unit + 1.0e-9) * unit);
    }
    double GetLocalGridUnitBeats() const noexcept;
    double BeatToX (double beat) const noexcept { return beat * _pixels_per_beat; }
    double XToBeat (double x) const noexcept { return x / _pixels_per_beat; }
    int GetPitchAtY (float y) const noexcept;
    float GetYAtPitch (int pitch) const noexcept;
    static bool IsBlackKey (int pitch) noexcept;

    //==========================================================================
    // 第 155 轮（用户："移动音符也要有试听，多个宽选时试听框选中最靠前的那个
    // （些）音符。"）：拖动音符时的试听。
    //   · 单选：试听被拖的那个音符；
    //   · 多选（group_drag）：只试听**起始拍最靠前**的一组；同一拍上并列的
    //     多个音（和弦）一起发 —— 这正是用户说的"那个（些）"。
    //   · 音高随纵向位移实时变化；位移没变时不重发（重复 NoteOn 会爆音）。
    //==========================================================================
    void BeginMoveAudition();
    void UpdateMoveAudition (int delta_pitch);
    void EndMoveAudition();

    void SetLocalPlayhead (double beat);
    // 第 96 轮：重绘"所有可能被拖影/照亮/瞬态覆盖的音符"的水平区间。
    // 只刷播放头经过的两条 4px 窄带（第 32 轮的优化）会让拖影只在移动窗口时才更新。
    void RepaintPlayheadEffectRegion();
    // 第 97 轮：绘制前统一重建特效状态（遍历全部音符，不受视口裁剪影响）。
    void UpdateNoteEffectStates (double now_ms) noexcept;
    void ClearNoteEffectStates() noexcept;
    // allow_shrink=false 时只把片段撑长（打开窗口时用），true 时精确跟随（改音符时用）。
    void UpdateClipLengthFromNotes (bool allow_shrink = true);
    void UpdateContentSizes();
    // 条区是固定页脚，横向滚动/缩放后需重绘以与上方网格重新对齐。
    void RefreshLaneForScroll();
    void ZoomAt (juce::Point<float> position, double zoom_factor);
    // 第 17 轮（用户问题 11）：横向/纵向可分别缩放（各自保持鼠标锚点）。
    void ZoomAt (juce::Point<float> position, double zoom_factor,
                 bool zoom_horizontal, bool zoom_vertical);
    // 把当前横/纵缩放倍率显示到"视图"按钮上（旧 _zoom_label 已退出顶栏）。
    void UpdateZoomLabel();

    //==========================================================================
    // 第 134 轮（用户："优化顶部栏布局，用列表而不是这种模式"）：
    // 缩放四颗按钮 + 倍率文字 + 两个可折叠工具组全部收进两个下拉列表，
    // 顶栏只留「试听 / 视图▾ / 工具▾ / 自动化」+ 网格与音阶下拉。
    //==========================================================================
    void ShowViewMenu();
    void ShowToolsMenu();

    // 缩放补间：把 ppb / 键高平滑过渡到目标值（160ms 左右，ease-out）。
    void AnimateZoomTo (double target_ppb, int target_key_height);
    // 真正落地一次缩放。anchor 用"拍 + 音高"表示（与缩放级别无关），
    // offset 是锚点应落在视口内的位置 —— 这样补间的每一帧锚点都不会漂。
    void ZoomToLevels (double anchor_beat, int anchor_pitch,
                       double offset_x, double offset_y,
                       double new_ppb, int new_key_height, bool persist);
    void SetLocalGridDivision (GridDivision division);
    // 第 15 轮（用户问题 5）：把视口滚动到默认可见音域（C2..C7 附近）中心。
    void ScrollToDefaultPitchRange();
    // 调式（第 4 轮）：根音 12 选 + 调式分开选择；返回 pitch 是否在调内。
    void SetScaleRoot (int root);
    void SetScaleType (int scale_index);
    bool IsPitchInScale (int pitch) const noexcept;
    // 播放按钮（第 7 轮；第 8 轮起模式由窗口决定，无下拉）。
    void HandlePlayButton();
    // 第 92 轮：探针用 —— 直接按当前 lane 模式写一个音符的属性，
    // 用来验证"改属性是否立刻进模型"。
public:
    void DebugSetLaneValue (int note_id, double value) { SyncLaneValueForNote (note_id, value); }
    // 第 92 轮：探针用 —— 指定 lane 模式（0=Vel 1=Pan 2=Expr），
    // 用来分别验证三条写入链。
    // 第 92 轮（用户："改音符属性不同步，得切到另一个属性再改才生效"）：
    // 底部 lane 的模式是持久化的 —— 上次停在 Expr 时，用户以为在改力度，其实改的是表情。
    // 现在 lane 左上角是**点得到的三段选择器**（Vel/Pan/Expr，当前段高亮），
    // 并且提供这个显式入口供选择器调用。
    void SetLaneMode (int mode);
    void UpdateLaneModeButtonText();
    void RefreshSplitToolColours();
public:
    // 第 92 轮：探针用 —— 打开/关闭"听全部"（走按钮的 onClick，测的是真实路径）。
    void DebugClickAuditionAll()
    {
        _audition_all_button.setToggleState (! _audition_all_button.getToggleState(),
                                             juce::dontSendNotification);
        if (_audition_all_button.onClick)
            _audition_all_button.onClick();
    }
    bool DebugIsAuditionAll() const noexcept { return _audition_all; }
public:
    // 第 92 轮：探针用 —— 把本地播放头放到指定拍（触发扫过高亮）。
    void DebugSetLocalPlayhead (double beat) { SetLocalPlayhead (beat); _note_grid.repaint(); }

    //==========================================================================
    // 第 134 轮：顶部栏改「列表」/ 平滑缩放后的探针入口。
    //==========================================================================
    bool DebugViewMenuVisible() const noexcept { return _view_menu_button.isVisible(); }
    juce::String DebugViewMenuText() const { return _view_menu_button.getButtonText(); }
    bool DebugToolsMenuVisible() const noexcept { return _tools_menu_button.isVisible(); }
    // 判据只针对**真正退场**的控件：倍率文字 + 两个旧工具组的组头。
    // ★ 四颗「−/+」缩放按钮第 139 轮按用户要求**恢复了**（当时想连它们一起退场，
    //   后来用户要回两组 −/+），所以它们可见是**正确**的，不再是 "legacy"。
    //   把它们算进这条判据会让回归永远红（第 141 轮才发现）。
    bool DebugLegacyTopBarHidden() const noexcept
    {
        return ! _zoom_label.isVisible()
            && ! _group_header_notes.isVisible() && ! _group_header_context.isVisible();
    }
    // 第 141 轮：失败时直接说是哪一个还露着（只判 true/false 要猜半天）。
    juce::String DebugLegacyTopBarState() const
    {
        juce::StringArray shown;
        const std::pair<const char*, const juce::Component*> items[] = {
            { "zoom_x_in", &_zoom_x_in_button }, { "zoom_x_out", &_zoom_x_out_button },
            { "zoom_y_in", &_zoom_y_in_button }, { "zoom_y_out", &_zoom_y_out_button },
            { "zoom_label", &_zoom_label }, { "group_notes", &_group_header_notes },
            { "group_context", &_group_header_context } };
        for (const auto& it : items)
            if (it.second->isVisible())
                shown.add (it.first);
        return shown.isEmpty() ? juce::String ("none") : shown.joinIntoString (",");
    }
    void DebugSetZoomTarget (double ppb, int key_h) { AnimateZoomTo (ppb, key_h); }
    double DebugPixelsPerBeat() const noexcept { return _pixels_per_beat; }
    int DebugKeyHeight() const noexcept { return _key_height; }
    juce::Rectangle<int> DebugViewMenuBounds() const noexcept { return _view_menu_button.getBounds(); }
    juce::Rectangle<int> DebugToolsMenuBounds() const noexcept { return _tools_menu_button.getBounds(); }
    static int DebugKeyWidthForTest() noexcept { return kKeyWidth; }
public:
    void DebugSetLaneMode (int mode)
    {
        _lane_mode = (LaneMode) juce::jlimit (0, kNumLaneModes - 1, mode);
        UpdateLaneModeButtonText();
        _lane.repaint();
        _note_grid.repaint();
    }
    int DebugGetLaneMode() const noexcept { return (int) _lane_mode; }
    // 第 102 轮探针用：直接设选中集（绕过手势），验证 lane 广播只写选中音符。
    void DebugSetSelectedNotes (std::vector<int> ids) { _selected_note_ids = std::move (ids); }
    // 第 102 轮探针用：等价于在 lane 上从 (from_beat,from_value) 拖到 (to_beat,to_value)。
    void DebugApplyLanePath (double from_beat, float from_value, double to_beat, float to_value)
    {
        ApplyLaneValueAlongPath (from_beat, from_value, to_beat, to_value,
                                 4.0 / juce::jmax (1.0, _pixels_per_beat),
                                 ! _selected_note_ids.empty());
    }
    // 第 123 轮探针用：模拟 lane 手势 + 读单音符锁定。
    void DebugLaneClick (double beat, float value) { _lane.DebugApplyAtValue (beat, value); }
    // 第 126 轮探针用：同一手势内的后续落点（不重置路径/锁定）。
    void DebugLaneDragTo (double beat, float value)
    {
        const float margin = 8.0f;
        const float usable = juce::jmax (1.0f, (float) _lane.getHeight() - margin * 2.0f);
        _lane.DebugDragTo (juce::Point<float> ((float) BeatToLaneX (beat),
                                               margin + usable * (1.0f - value)));
    }
    int DebugGetLaneSoloNote() const noexcept { return _lane.DebugGetSoloNote(); }
    // 第 130 轮探针用：CC 曲线关键点数 / 选中 / 真实右键擦除 / Delete 键。
    int DebugCcPointCount (int cc) const
    {
        const auto lanes = _model.GetClipCcLanes (_clip_id);
        const auto it = lanes.find (cc);
        return it != lanes.end() ? (int) it->second.size() : 0;
    }
    void DebugSelectCcPoint (double beat) { _lane.ToggleCurvePointSelection (beat); }
    bool DebugHasCurveSelection() const noexcept { return _lane.HasCurveSelection(); }
    void DebugRightErase (double from_beat, double to_beat, double value01)
    {
        _lane.DebugRightErase (from_beat, to_beat, value01);
    }
    void DebugPressDelete() { keyPressed (juce::KeyPress (juce::KeyPress::deleteKey)); }
    // 第 131 轮探针用：候选 / 勾选 / 模式 / 曲线点写入。
    int DebugAutoCandidateCount() const noexcept { return (int) _auto_lane_candidates.size(); }
    int DebugAutoCandidateId (int index) const noexcept
    {
        return index >= 0 && index < (int) _auto_lane_candidates.size()
             ? _auto_lane_candidates[(size_t) index].clip_id : -1;
    }
    void DebugSetAutoLaneVisible (std::vector<int> ids)
    {
        _auto_lane_visible = std::move (ids);
        _lane.repaint();
    }
    int DebugAutoVisibleCount() const noexcept { return (int) _auto_lane_visible.size(); }
    void DebugSetAutoActiveClip (int clip_id) { _lane._auto_active_clip = clip_id; }
    int DebugGetActiveAutoClip() const noexcept { return _lane._auto_active_clip; }
    void DebugSelectAutomationClip (int clip_id) { SelectAutomationForEditing (clip_id); }
    void DebugApplyAutoMenuResult (int result) { ApplyAutomationMenuResult (result); }
    int DebugGetGridScrollX() const noexcept { return _grid_viewport.getViewPositionX(); }
    int DebugLaneSegmentAtX (float x) noexcept { return LaneSegmentAtX (x); }
    void DebugSetSelectedClipIdsProvider (std::vector<int> ids)
    {
        OnGetSelectedClipIds = [ids] { return ids; };
    }
    // 第 132 轮：走真实的 lane mouseDown 命中，验证 A 段不再落到 C 段。
    void DebugClickLaneSegment (int segment)
    {
        const float x = ((float) segment + 0.5f)
                       * (float) kKeyWidth / (float) kNumLaneModes;
        auto src = juce::Desktop::getInstance().getMainMouseSource();
        const auto now = juce::Time::getCurrentTime();
        const juce::Point<float> p (x, 7.0f);
        const juce::MouseEvent ev (src, p,
                                   juce::ModifierKeys (juce::ModifierKeys::leftButtonModifier),
                                   1.0f, 0, 0, 0, 0, &_lane, &_lane, now, p, now, 1, false);
        _lane.mouseDown (ev);
    }
    // 第 132 轮：点左侧图例行（共 5 段选择器下面的列表）换编辑目标。
    void DebugClickAutoLegendRow (int row)
    {
        auto src = juce::Desktop::getInstance().getMainMouseSource();
        const auto now = juce::Time::getCurrentTime();
        const juce::Point<float> p (10.0f, 34.0f + (float) row * 15.0f + 5.0f);
        const juce::MouseEvent ev (src, p,
                                   juce::ModifierKeys (juce::ModifierKeys::leftButtonModifier),
                                   1.0f, 0, 0, 0, 0, &_lane, &_lane, now, p, now, 1, false);
        _lane.mouseDown (ev);
    }
    void DebugAutoLaneClick (double beat, float value)
    {
        const float margin = 8.0f;
        const float usable = juce::jmax (1.0f, (float) _lane.getHeight() - margin * 2.0f);
        auto src = juce::Desktop::getInstance().getMainMouseSource();
        const auto now = juce::Time::getCurrentTime();
        const juce::Point<float> p ((float) BeatToLaneX (beat),
                                    margin + usable * (1.0f - value));
        const juce::MouseEvent ev (src, p,
                                   juce::ModifierKeys (juce::ModifierKeys::leftButtonModifier),
                                   1.0f, 0, 0, 0, 0, &_lane, &_lane, now, p, now, 1, false);
        _lane.mouseDown (ev);
        _lane.mouseUp (ev);
    }
    void DebugAutoLaneSelectPoint (int clip_id, double beat)
    {
        _lane.ToggleAutoPointSelection (clip_id, beat);
    }
    int DebugGetGridScrollY() const noexcept { return _grid_viewport.getViewPositionY(); }
    void DebugKeyboardWheel (float delta_y)
    {
        juce::MouseWheelDetails wheel;
        wheel.deltaX = 0.0f;
        wheel.deltaY = delta_y;
        wheel.isReversed = false;
        wheel.isSmooth = false;
        wheel.isInertial = false;
        auto src = juce::Desktop::getInstance().getMainMouseSource();
        const auto now = juce::Time::getCurrentTime();
        const juce::Point<float> p (10.0f, 40.0f);
        const juce::MouseEvent ev (src, p, juce::ModifierKeys(), 1.0f, 0, 0, 0, 0,
                                   &_keyboard, &_keyboard, now, p, now, 1, false);
        _keyboard.mouseWheelMove (ev, wheel);
    }
    // 第 124 轮：方向键微调选中音符（拍位 / 半音）。
    void NudgeSelectedNotes (double delta_beats, int delta_pitch);
    // 第 125 轮：快捷键的小提示（1.1 秒后自动消失，不弹窗）。
    void ShowShortcutHint (const juce::String& text);
    void DebugNudge (double delta_beats, int delta_pitch) { NudgeSelectedNotes (delta_beats, delta_pitch); }
    // 第 103 轮探针用：直接设横向缩放（验证大拉伸下的渲染）。
    void DebugSetPixelsPerBeat (double ppb)
    {
        _pixels_per_beat = juce::jlimit (kMinPixelsPerBeat, kMaxPixelsPerBeat, ppb);
        UpdateContentSizes();
        _note_grid.repaint();
        _keyboard.repaint();
    }
    // 第 103 轮 d 探针用：复制/粘贴（验证"跨钢琴窗复制"）。
    void DebugCopySelected() { CopySelectedNotes(); }
    void DebugPasteNotes() { PasteNotes(); }
    int DebugGetClipboardSize() const { return (int) _note_clipboard.size(); }
    int DebugGetSelectedCount() const { return (int) _selected_note_ids.size(); }
    // 第 103 轮诊断：背景缓存状态（转发给 NoteGridComponent）。
    juce::String DebugBgCacheInfo() const { return _note_grid.DebugBgCacheInfo(); }
    // 第 103 轮 d 探针用：纵向滚动 / 行高 / 网格区截图（验证"行纹随滚动"）。
    int DebugGetKeyHeight() const noexcept { return _key_height; }
    double DebugGetContentBeats() const noexcept { return _content_beats; }
    int DebugGetGridWidth() const { return _note_grid.getWidth(); }
    int DebugGetScrollY() const { return _grid_viewport.getViewPositionY(); }
    int DebugGetScrollX() const { return _grid_viewport.getViewPositionX(); }
    void DebugScrollToBeat (double beat)
    {
        const int x = (int) (beat * _pixels_per_beat);
        _grid_viewport.setViewPosition (juce::jmax (0, x), _grid_viewport.getViewPositionY());
        _note_grid.repaint();
    }
    void DebugScrollKeysTo (int y)
    {
        const int content_h = _note_grid.getHeight();
        const int view_h = _grid_viewport.getHeight();
        const int clamped = juce::jlimit (0, juce::jmax (0, content_h - view_h), y);
        _grid_viewport.setViewPosition (_grid_viewport.getViewPositionX(), clamped);
        _keyboard_viewport.SyncFrom (clamped);
        _note_grid.repaint();
    }
    // 网格**可视区**的截图（内容坐标 = 当前滚动位置开窗；尺寸 = 视口大小）。
    juce::Image DebugSnapshotGrid()
    {
        return _note_grid.createComponentSnapshot (juce::Rectangle<int> (
            _grid_viewport.getViewPositionX(), _grid_viewport.getViewPositionY(),
            juce::jmax (1, _grid_viewport.getWidth()),
            juce::jmax (1, _grid_viewport.getHeight())));
    }
    // 视口在组件内的位置（把截图坐标换算到窗口坐标用）。
    juce::Rectangle<int> DebugGridViewportBounds() const { return _grid_viewport.getBounds(); }
private:

    // 复制/粘贴/删除/剪切选中音符
    void CopySelectedNotes();
    void PasteNotes();
    void DeleteSelectedNotes();
    // 剪切（Ctrl+X）：复制到剪贴板并删除（第 8 轮）。
    void CutSelectedNotes();
    // 升降八度（Ctrl+上/下；第 8 轮）。
    void TransposeSelectedNotes (int semitones);

    // juce::ValueTree::Listener
    void valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property) override;
    void valueTreeChildAdded (juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded) override;
    void valueTreeChildRemoved (juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenRemoved,
                                int indexFromWhichChildWasRemoved) override;

    static constexpr int kKeyWidth = 56;
    // 第 15 轮（用户问题 5）：全音域 0..127（含 C-1..G9）；打开时视口默认定位到
    // 常用音域（见 ScrollToDefaultPitchRange），内容可滚动浏览全部 128 键。
    static constexpr int kTopPitch = 127;
    static constexpr int kBottomPitch = 0;
    // 第 89 轮（用户："音符最短长度不应被限制，极端情况渲染要符合直觉"）：
    // 原来卡在 1/64 拍（0.0625）—— 想画一个极短的装饰音根本拖不出来。
    // 现在放到 0.002 拍（约 1ms @120BPM），渲染层自己保证至少 1px 宽。
    static constexpr double kMinNoteBeats = 0.002;
    static constexpr double kMaxClipBeats = 128.0;   // 只是"最小内容宽度"，不再是硬上限
    //==========================================================================
    // 第 103 轮 d（用户："片段跨度这么长时钢琴窗没有显示完全，疑似长度受限制"）：
    // 旧实现把内容宽度写死成 kMaxClipBeats(128 拍) × ppb —— 片段超过 128 拍后
    // 右侧整段没有内容区（滚不到、也画不出来）。现在按**片段真实长度**算，
    // 只保留一个下限（16 拍）和一个安全上限（避免组件宽度爆掉）。
    //==========================================================================
    double _content_beats = kMaxClipBeats;
    double GetContentBeats() const noexcept { return _content_beats; }
    static constexpr double kMinPixelsPerBeat = 16.0;
    static constexpr double kMaxPixelsPerBeat = 256.0;
    static constexpr int kMinKeyHeight = 6;
    static constexpr int kMaxKeyHeight = 20;
    // 第 17 轮（用户问题 11）：缩放默认值（显示倍率百分比的基准）。
    static constexpr double kDefaultPixelsPerBeat = 64.0;
    static constexpr int kDefaultKeyHeight = 12;
    // 第 15 轮：底部力度/声像条为固定页脚（高度）。
    static constexpr int kLaneHeight = 96;
    // 第 83 轮 B9 / B21：标尺与分界线的固定高度；lane 高度占总高的合法范围。
    static constexpr int kRulerHeight = 22;
    static constexpr int kLaneDividerHeight = 6;
    static constexpr double kMinLaneRatio = 0.15;
    static constexpr double kMaxLaneRatio = 0.60;

    ProjectModel& _model;
    int _track_id;
    int _clip_id;
    august::ui::ManualButton _manual_button { juce::String (u8"5. 钢琴窗") };
    juce::Label _title_label;
    juce::Label _grid_label;
    juce::ComboBox _grid_combo;
    juce::Label _scale_label;
    juce::ComboBox _scale_root_combo;
    juce::ComboBox _scale_type_combo;
    // 第 17 轮（用户问题 11）：横向/纵向缩放按钮 + 当前倍率显示。
    juce::TextButton _zoom_x_out_button;
    juce::TextButton _zoom_x_in_button;
    juce::TextButton _zoom_y_out_button;
    juce::TextButton _zoom_y_in_button;
    juce::Label _zoom_label;
    // 第 134 轮：顶栏的「视图▾ / 工具▾」两个列表按钮。
    juce::TextButton _view_menu_button;
    juce::TextButton _tools_menu_button;
    // 缩放补间令牌：新的缩放动作会让旧补间作废（避免连续点击互相打架）。
    int _zoom_anim_id = 0;
    // 播放（第 7 轮；第 8 轮起无模式下拉，模式由窗口决定）。
    juce::TextButton _play_button;
    // 第 131 轮：与当前片段相交的自动化片段多选入口。
    juce::TextButton _auto_lane_button { u8"自动化" };

    //==========================================================================
    // 第 19 轮：音符批量编辑工具条（用户问题 7/8）。
    // 量化（对齐网格 / 按网格切分 / 切割 / 人性化）与"点击音符切开"。
    // 全部只作用于**选中的音符**；没有选中时给出提示而不是静默乱改。
    // 第 83 轮 B6：删除「统一音量」按钮（统一力度改由"多选后拖 lane"完成）。
    // 第 83 轮 B22：新增「切割」按钮。
    // 第 83 轮 B11：人性化不再常驻强度滑杆，改为点按钮弹输入。
    juce::TextButton _quantize_button { u8"对齐网格" };
    // 第 139 轮：删除「按网格拆分音符」（与「切割」逻辑重复，用户要求删一个）。
    juce::TextButton _cut_button { u8"切割" };
    juce::TextButton _humanize_button { u8"人性化" };
    juce::ToggleButton _split_tool_button { u8"切开工具" };
    // 工具参数（弹窗修改；值保留在同一窗口内）。
    double _quantize_strength = 1.0;    // 0..1
    bool _quantize_lengths = true;      // 是否连长度一起量化
    double _humanize_timing = 0.05;     // 时间抖动幅度（拍）
    double _humanize_velocity = 0.2;    // 力度抖动幅度
    // 第 20 轮（用户问题 2）：人性化程度（0..1）与"不重叠"保护开关——
    // 用户要能控制人性化程度，而且默认不允许把音符搓成重叠。
    double _humanize_strength = 1.0;    // 0..1 总强度
    bool _humanize_avoid_overlap = true;
    // 第 84 轮（用户 9）：结构化人性化的独立参数（声音/位置偏移幅度分开调、
    // 和弦可按音高扫弦、是否按拍位加重）。见 NoteEditOps.h 的 HumanizeParams。
    august::NoteEdit::HumanizeParams _humanize_params;
    void ApplyQuantize();
    // 第 83 轮 B22：切割按钮 —— 按网格切开跨网格线的音符（片段级切开见 .cpp 的 TODO）。
    void ApplyCutAtGrid();
    // 第 83 轮 B6：统一音量按钮及其入口 ApplyUniformVelocity 已删除（见 .cpp）。
    void ApplyHumanize();
    void ShowNoteToolsDialog();
    // 第 83 轮 B11：点「人性化」弹 AlertWindow 输入 0..1 强度，确认后执行。
    void ShowHumanizeStrengthDialog();
    // 第 83 轮 B7：把当前可配置状态写回 %APPDATA%/August/piano-roll.json。
    void SaveSettings() const;
    // 在指定拍切开给定的音符（用户问题 8：一次点击 = 同一时刻切开所有选中音符）。
    void SplitNotesAtBeat (const std::vector<int>& note_ids, double cut_beat);

    LinkedViewport _keyboard_viewport;
    LinkedViewport _grid_viewport;
    PianoKeyboardComponent _keyboard;
    NoteGridComponent _note_grid;
    // 第 15 轮：固定页脚（力度/声像条），不随网格滚动。
    LaneComponent _lane;
    // 第 131 轮：与当前片段相交的自动化片段（每次打开片段/模型变更时刷新）。
    std::vector<IntersectingAutomationClip> _auto_lane_candidates;
    std::vector<int> _auto_lane_visible;      // 勾选显示的 clip_id
    bool _auto_lane_user_edited = false;      // 用户在多选菜单里改过勾选后，不再自动全选
    void RefreshAutomationLaneCandidates();
    void ShowAutomationLaneMenu();
    // 第 132 轮：A 段的真实入口 + “把某条自动化设为正在编辑”的单一真相源。
    void EnterAutomationLane();
    void SelectAutomationForEditing (int clip_id);
    // 第 133 轮：菜单结果单独成函数（探针走真实菜单语义），以及把横向视图
    // 定位到活动自动化片段范围 —— 片段起点晚于 MIDI 片段时，左侧点击本来
    // 全落在范围外，用户根本点不到能画的位置。
    void ApplyAutomationMenuResult (int result);
    void FocusAutomationLane (int clip_id, bool force = false);
    juce::String ActiveAutomationLabel() const;
    juce::String DescribeAutomationLaneTarget (const juce::String& target, int clip_id) const;
    // 片段在其所在容器（主树 / pattern）中的起点，用于把全局拍换成 lane 局部拍。
    double ClipStartInContainer() const noexcept;
    // 把 lane 局部拍换算成某条自动化片段内的相对拍。
    double LaneBeatToAutomationBeat (const IntersectingAutomationClip& c, double lane_beat) const noexcept;
    // 第 83 轮 B21：键盘区与 lane 之间的可拖动分界线；lane 高度占总高比例。
    LaneDividerComponent _lane_divider;
    double _lane_height_ratio = 0.25;
    // 【第 31 轮】顶部播放位置条 + 非模态状态提示。
    SeekBarComponent _seek_bar;
    // 第 83 轮 B9：网格正上方的小节/拍标尺。
    RulerComponent _ruler;
    juce::String _status_text;              // 非空时显示在 seek bar 左侧标签区
    juce::uint32 _status_until_ms = 0;      // 到期时间（getMillisecondCounter）
    EditState _edit_state;
    MarqueeState _marquee_state;
    // 第 84 轮 ⑥：空白处拖动的"平移视图"状态。
    PanViewState _pan_view_state;

    double _pixels_per_beat = 64.0;
    int _key_height = 12;
    double _local_playhead_beats = 0.0;
    //==========================================================================
    // 第 97 轮：三张各自为政的 map（glow / leave / trail）在快速拖动播放头时会
    // 互相矛盾（一次次进出、视口裁剪跳过更新）→ 屏幕留下擦不掉的幽灵白。
    // 统一成**一张状态表**，由 UpdateNoteEffectStates() 每次绘制前按全部音符重建：
    // 存在的留下、过期的删掉、矛盾的清掉，绘制循环只读不写。
    //==========================================================================
    struct NoteEffectState
    {
        double touch_ms = 0.0;     // 碰到开头的时刻（>0 = 仍在音符内）
        double leave_ms = 0.0;     // 离开时刻（>0 = 正在衰减）
        double trail_beat = -1.0;  // 拖影终点（音符内相对拍位，已夹紧 [0, length]）
    };
    std::map<int, NoteEffectState> _note_effects;
    // 上一帧实际重绘的特效矩形：下一帧要先把它擦一遍，否则快速跳转会残留旧拖影。
    juce::Rectangle<int> _last_effect_rect;

    // 第 96 轮：播放头最后一次移动的时刻。拖影/余辉按时间衰减，指针停住后
    // 仍要继续重绘效果区一段时间（否则余辉卡在最后一帧）。
    double _last_playhead_move_ms = 0.0;
    // 第 96 轮探针用：timer 里"效果区重绘"被调用了多少次。
    int _effect_repaint_count = 0;
    // 第 84 轮 ③：本地网格细分——**只属于本窗口**，初始值来自 PianoRollSettings
    //（缺省 kGrid1_4），不再读 ProjectModel::GetGridDivision()，也不跟随模型网格变化。
    GridDivision _grid_division = GridDivision::kGrid1_4;
    // 调式（第 4 轮）：根音 0..11（C=0）+ 调式索引。
    // 第 84 轮 ④：两者都持久化到 PianoRollSettings（下次打开保持）。
    int _scale_root = 0;
    int _scale_type_index = 0;
    // 第 14 轮：底部条形编辑模式（力度/声像；左侧按钮切换）。
    LaneMode _lane_mode = LaneMode::kVelocity;
    // pattern 循环长度（第 7 轮；0 = 非 pattern 内片段）。
    double _pattern_loop_beats = 0.0;
    // 键盘预览中的音高（松开时 NoteOff）。
    int _preview_key_pitch = -1;
    // 第 15 轮：首次布局后把视口定位到默认可见音域（只需一次）。
    bool _did_initial_scroll = false;

    // 【第 24 轮】上下键切轨道的"在途"标记。
    // 切轨要重建整个钢琴窗，而重建是异步的（见 SwitchTrackBy 的说明）。按住方向键时
    // 系统会连发重复键，若每个重复键都请求重建，就会在极短时间内反复销毁/重建窗口
    // —— 窗口还在处理自己的按键消息时被销毁 = use-after-free（堆损坏）。
    // 这里只在"没有在途请求"时接受新的切轨请求，重建完成后由
    // MainComponent 打开新窗口（新实例的标记自然是 false）自动复位。
    bool _track_switch_pending = false;

    std::vector<int> _selected_note_ids;
    // 音符剪贴板（静态：跨钢琴窗实例共享，支持在不同轨道的钢琴窗之间复制/粘贴）。
    // 第 14 轮：元素扩展为 (pitch, start, length, velocity, pan)。
    static std::vector<std::tuple<int, double, double, double, double>> _note_clipboard;

    //==========================================================================
    // 第 22 轮（用户要求）：
    //   ① **其它轨道的音符**以超低透明度叠加显示（只作对照，绝不参与命中检测，
    //      因此"看得到、点不到、改不了"—— 用户明确要求"无法被编辑"）；
    //   ② 上下键快速切换轨道。
    //==========================================================================
    juce::ToggleButton _ghost_notes_button { u8"他轨音符" };
    bool _show_ghost_notes = false;
    // 第 24 轮（用户要求）：预览时也能听到别的轨道。
    // 关（默认）= 原行为，只单独试听本片段；开 = 空格改为整曲播放，
    // 于是能"在伴奏里"听当前片段。两种行为都保留，靠这个开关切换。
    juce::ToggleButton _audition_all_button { u8"听全部" };

    //==========================================================================
    // 第 54 轮（用户要求"按钮划到一块、可以折叠"）：工具条分组。
    // 试听/缩放/网格/音阶 永远可见（高频）；"音符工具"与"对照"两组默认折叠，
    // 点头部药丸展开。子控件仍是本类成员，ToolGroup 只做布局与可见性。
    //==========================================================================
    juce::TextButton _group_header_notes   { u8"▸ 音符工具" };
    juce::TextButton _group_header_context { u8"▸ 对照" };
    august::ToolGroup _group_notes;
    august::ToolGroup _group_context;
    bool _audition_all = false;
    // 画其它轨道的音符（幽灵层）。在时间网格之后、本片段音符之前绘制，
    // 于是本片段的音符永远压在幽灵之上（不会被遮挡）。
    void PaintGhostNotes (juce::Graphics& g);
    // 第 85 轮（用户："开启看其他轨道时，点幽灵音符能跳到那个片段"）：
    // 命中测���幽灵层（只在 _show_ghost_notes 打开时有用）。命中返回 true，
    // 并通过出参给出目标轨道/片段与**歌曲绝对拍位**（用来定位播放头）。
    bool HitTestGhostNote (juce::Point<float> position, int& out_track_id,
                           int& out_clip_id, double& out_song_beat) const;
    // 上下键切换轨道：direction = -1 上移 / +1 下移。返回 true = 按键已消费。
    bool SwitchTrackBy (int direction);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PianoRollComponent)
};

} // namespace august
