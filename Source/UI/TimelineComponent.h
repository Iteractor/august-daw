#pragma once

#include <JuceHeader.h>
#include "TimelineMinimap.h"
#include "Model/ClipClipboard.h"
#include "Model/ProjectModel.h"
#include "SharedLayout.h"
#include "LaneLayout.h"

namespace august {

class AudioEngine;

//==============================================================================
// 右侧时间线：顶部工具栏（网格细分）+ 时间标尺 + 可滚动的编辑区。
// 编辑区按轨道数量渲染轨道 lane（轨道色条），音频/乐器片段以半透明色块+文件名绘制，
// 片段头部带对齐线，可用左键拖动并按网格吸附。
class TimelineComponent final : public juce::Component,
                                public juce::Timer,
                                private juce::ValueTree::Listener
{
public:
    TimelineComponent(ProjectModel& model, AudioEngine& engine);
    ~TimelineComponent() override;

    void resized() override;
    // 轨道高度设置改变后立刻重建 lanes。
    void RefreshLanesFromSettings() { RefreshLanes(); UpdateEditAreaSize(); }
    // 探针用：按 lane y 升序输出 "id@y,..."，与轨道栏同名接口比对。
    juce::String DebugTrackOrderByY() const;
    // 探针：展开第 index 个速度标记的详情气泡（index 从 1 开始，0 = 收起）。
    void DebugSetTempoMarkerHover (int index) { _ruler.SetHoverTempoIndex (index); }

    // Delete / Backspace 统一入口（与时间线右键「删除片段」同语义）。
    bool DeleteSelectedClips();
    // 钢琴窗 A 模式读取主界面当前选中的片段（含自动化片段）。
    std::vector<int> GetSelectedClipIds() const { return _selected_clip_ids; }
    // 顶栏「复制 / 粘贴」按钮入口（与 Ctrl+C / Ctrl+V 同一条路径）。
    void CopySelectionToClipboard() { CopySelectedClips(); }
    void PasteFromClipboard() { PasteClips(); }
    void ConvertClipToDrum (int track_id, int clip_id);
    LinkedViewport& GetViewport() noexcept { return _viewport; }
    // （用户第 2 项）：片段切割模式。
    // 打开后左键点**片段** = 在该位置把片段一分为二（点空白/组头行不做事）。
    void SetClipCutMode (bool on);
    bool IsClipCutMode() const noexcept { return _clip_cut_mode; }
    // 按住 Tab 临时切割（松开恢复普通），与常驻开关取或。
    void SetTabCutHeld (bool held);
    bool IsCutActive() const noexcept { return _clip_cut_mode || _tab_cut_held; }

    //==========================================================================
    // 像素 <-> 拍换算。
    // ★ （用户："让时间轴实际上是时间……加 BPM 网格要变细，这样能保证
    // 音频显示不出错"）：横轴从"等距的拍"改成**真实时间（秒）**。
    // 旧：x = beat * px_per_beat        → 16 拍永远是 16 个同样宽的格子，
    // 加了 BPM 之后音乐快了，画面却一点没变，
    // 音频片段（真实时长固定）被拉成一样宽 = 错位。
    // 新：x = SecondsAt(beat) * px_per_sec
    // → BPM 越高，一拍占的时间越短，屏幕上一拍越窄（"网格变细"）；
    // 音频片段宽度 = 真实秒数，改 BPM 不会动它的视觉长度。
    // `GetPixelsPerBeat()` 保留为"0 拍处的等效值"（缩放按钮、旧探针、补丁代码都用它），
    // 内部一律换算成 px/秒 存储。
    //==========================================================================
    double GetPixelsPerBeat() const noexcept
    {
        const double bpm0 = _model.GetTempoMap().BpmAt (0.0);
        return bpm0 > 0.0 ? _pixels_per_second * 60.0 / bpm0 : _pixels_per_second;
    }
    void SetPixelsPerBeat (double pixels_per_beat) noexcept
    {
        const double bpm0 = _model.GetTempoMap().BpmAt (0.0);
        const double ppb = juce::jlimit (kMinPixelsPerBeat, kMaxPixelsPerBeat, pixels_per_beat);
        _pixels_per_second = ppb * (bpm0 > 0.0 ? bpm0 / 60.0 : 1.0);
    }
    double GetPixelsPerSecond() const noexcept { return _pixels_per_second; }
    //==========================================================================
    // （用户："现在不能改拍轴/秒轴"）：
    // 定稿说"屏幕拍轴/秒轴只换刻度"，但一直没做出切换入口 ——
    // 标尺永远画小节号。现在标尺刻度可以切：
    // kBeats   = 小节号 + 拍线（默认，编辑语义）；
    // kSeconds = 秒/分钟刻度（对音频素材、对拍视频、算时长时更直观）。
    // 只换**标尺刻度**：网格线与吸附仍然按拍（音符/片段的编辑单位不该跟着变）。
    //==========================================================================
    enum class RulerScale { kBeats = 0, kSeconds };
    void SetRulerScale (RulerScale scale);
    RulerScale GetRulerScale() const noexcept { return _ruler_scale; }
    void SetPixelsPerSecond (double pixels_per_second) noexcept
    {
        _pixels_per_second = juce::jlimit (kMinPixelsPerSecond, kMaxPixelsPerSecond,
                                           pixels_per_second);
    }

    // （用户定稿）：
    // kSeconds = 横轴是真实秒：x = ∫60/BPM dbeat × px/s。播放头像素速度恒定，
    // BPM 一变小节线间距就变；音频片段（真实秒长固定）位置正确。
    // kBeats   = 横轴是拍：x = beat × 每拍像素（恒定）。小节线间距恒定，
    // BPM 一变播放头像素速度跟着变。
    // 两者都画小节线，区别只在"间距变还是指针速度变"。
    double BeatToX (double beat) const noexcept
    {
        if (_ruler_scale == RulerScale::kSeconds)
            return kRulerXOffset
                   + _model.GetTempoCurve().SecondsAt (beat) * _pixels_per_second;
        return kRulerXOffset + beat * GetPixelsPerBeat();
    }
    double XToBeat (double x) const noexcept
    {
        if (_ruler_scale == RulerScale::kSeconds)
        {
            const double seconds = (x - kRulerXOffset) / juce::jmax (1.0e-9, _pixels_per_second);
            return _model.GetTempoCurve().BeatAtSeconds (seconds);
        }
        return juce::jmax (0.0, (x - kRulerXOffset) / juce::jmax (1.0e-9, GetPixelsPerBeat()));
    }
    // 某位置处"一拍有多宽"：BPM 越高越窄。绘制固定拍宽（拖影、格子、音符块）用它。
    double PixelsPerBeatAt (double beat) const noexcept
    {
        const double bpm = _model.GetTempoMap().BpmAt (beat);
        return bpm > 0.0 ? _pixels_per_second * 60.0 / bpm : _pixels_per_second;
    }
    // 某位置处 pixels 个像素对应多少拍（"靠边 6 像素算命中"这类判断用它，
    // 不能写成 6 / GetPixelsPerBeat()：那样在高 BPM 段会变成很宽的拍数）。
    double BeatSpanForPixels (double pixels, double at_beat) const noexcept
    {
        return XToBeat (BeatToX (at_beat) + pixels) - at_beat;
    }
    int GetBeatsPerBar() const;
    double SnapBeatToGrid (double beat) const;
    //==========================================================================
    // 音频片段的**屏幕宽度**。这是"拉不拉伸 = f(音频模式, 轴)"的
    // 唯一实现 —— paint 与探针共用，避免探针按另一套公式算出自证式的假绿。
    // 不变速（none）：秒轴恒定 / 拍轴拉伸；
    // 变速（wsola/tape）：拍轴恒定 / 秒轴拉伸。
    //==========================================================================
    double ComputeAudioClipWidthPx (int clip_id) const;
    // 片段在时间线上**画出来/可点到**的长度（拍）。
    // 音频 none 模式取「模型长度」与「解码源时长按速度曲线折算拍数」的较大值——
    // 绘制宽度、点击命中、框选、切割、右缘把手都走这一个数，不再出现
    // "画得很长、后半段点不到"（测评报告：渲染片段长度判定）。
    double GetClipVisualLengthBeats (int clip_id) const;

    // 编辑区横向滚动偏移（像素），标尺据此同步绘制。
    int GetHorizontalScrollX() const noexcept { return _horizontal_scroll_x; }

    // 点击时间标尺：跳转播放头（吸附到网格）。
    void SeekPlayheadFromRuler (double x_pixel);
    // （顶栏时间跳转）：把横向视图滚到某个拍附近（左侧留 1/3 视口）。
    void ScrollToBeat (double beat);

    //==========================================================================
    // 循环区间（，用户问题 9）：时间线标尺上拖出的两个标记。
    // 语义：两个标记重合（或未设置）＝ 全曲播放；否则在区间内循环。
    // 交互说明见下方 RulerComponent 前的注释。
    void SetLoopRegion (double start_beat, double end_beat, bool snap = true);
    void ClearLoopRegion();
    // 标尺坐标（已含滚动偏移）是否落在循环头/循环尾标记上；is_end 输出命中哪个。
    // 命中/绘制来源改为"模型选区优先，无选区时引擎焦点循环"。
    bool HitTestLoopMarker (double ruler_x, bool& is_end) const;

    //==========================================================================
    // 结构标记（Markers）+ 用户循环选区（模型侧持久，引擎自动同步）。
    // 标记 lane 在标尺最上方（kMarkerBandTop/Bottom，见下方常量注释）；
    // 选区手势在标记 lane 与标尺上，松手才写模型（高频拖拽只重绘）。
    //==========================================================================
    // 标尺坐标（已含滚动）是否落在标记旗上；index 输出 GetMarkers() 的下标。
    bool HitTestRulerMarker (double ruler_x, double ruler_y, int& index) const;
    // 标记就地重命名弹层（自建 TextEditor；不走 Label::setEditable ——
    // 那条路有 enterModalState 冻结的坑，项目里踩过）。
    void OpenMarkerRename (int marker_id, double marker_beat);
    // 标记右键菜单：重命名 / 换识别色（6 色）/ 删除。
    void ShowMarkerContextMenu (int marker_index);
    // 标记 lane 空白处的右键菜单 —— 结构标记只能**从这里新建**
    // （用户："想搞循环但老是新建结构标记"：双击建标记会把拖选区的操作误判成建标记）。
    void ShowMarkerBandMenu (double beat);
    // 选区右键菜单：清除选区 / 播放头到选区开头。
    void ShowSelectionContextMenu();
    // 选区写模型统一入口（松手时调）：过短 = 清除；停止时播放头在区外则搬到选区头。
    void CommitSelection (double start_beat, double end_beat);
    void ClearSelectionAndRepaint();
    // 选区绘制来源：模型选区优先；无选区时保持引擎焦点循环显示（旧行为）。
    void GetDisplayLoopRegion (bool& on, double& start_beat, double& end_beat) const;

    // 双击 MIDI 片段打开钢琴窗（由 MainComponent 注入）。
    std::function<void (int track_id, int clip_id)> OnOpenPianoRoll;
    // 双击 Pattern 片段打开 Pattern 编辑器。
    std::function<void (int track_id, int clip_id)> OnOpenPatternEditor;
    // 双击自动化片段打开自动化编辑器（ P2-6）。
    std::function<void (int track_id, int clip_id)> OnOpenAutomationEditor;
    // （用户要求）：双击**音频片段**打开音频片段编辑器（波形/选区/切开）。
    std::function<void (int track_id, int clip_id)> OnOpenAudioClipEditor;

    // 可见轨道列表（跳过折叠组内的成员轨道；）。
    // 返回值仍然"每个 lane 一个元素"——绑定组头行放在对应轨道位置，
    // 折叠的成员**不出现**（其在编辑区的空间彻底取消，与左侧轨道栏一致）。
    // 需要"行高/y"时请用 _lanes（LaneInfo），不要用这里的下标乘 kLaneHeight。
    std::vector<juce::ValueTree> GetVisibleTracks() const;

    // 命中检测（自动化目标拖拽落下用，MainComponent 调用； P2-6）。
    int HitTestClip (const juce::ValueTree& track, double beat) const;

    // 把音频文件放到指定轨道的指定拍位置（文件管理器"双击导入"的兜底路径）。
    // 与菜单导入 / 拖放走同一条链路，成功返回新片段 id（0 = 失败）。
    int ImportAudioFileAt (int track_id, double beat, const juce::File& file);

    //==========================================================================
    // 片段音量（，用户问题 2）：
    // - 在音频片段上滚轮 = 调整该片段音量（有透明度反馈，最低不完全透明）；
    // - 片段右键 "Clip Volume..." = 输入 dB 值精确设置。
    // 返回 true 表示确实改动（滚轮据此决定是否消费掉事件）。
    bool AdjustClipGain (int clip_id, double delta_gain);
    void ShowClipGainDialog (int clip_id);
    // 鼓机 MIDI 键自由输入（0~127，不限于 GM 鼓映射）。
    void ShowDrumKeyDialog (int track_id, int clip_id);
    // 【】淡入/淡出（拍）输入对话框（is_fade_in = true 淡入 / false 淡出）。
    void ShowClipFadeDialog (int clip_id, bool is_fade_in);
    // 滚轮每格增益步进（线性）。
    static constexpr double kClipGainWheelStep = 0.05;

    void timerCallback() override;

    //==========================================================================
    // （用户 #26）：全局概览条（minimap）。
    // 位置：时间轴**右下角**、长宽比很大的扁长条；默认隐藏。
    // 按 `~` 显示/隐藏；在条上点击/拖动 = 把视图滚到对应位置。
    //==========================================================================
    void ToggleMinimap() noexcept;
    bool IsMinimapVisible() const noexcept;
    juce::Component* DebugGetMinimap() noexcept;
    // minimap 需要的只读视图。
    ProjectModel& GetModelRef() noexcept { return _model; }
    const std::vector<LaneInfo>& GetLanesRef() const noexcept { return _lanes; }
    const juce::Component& GetEditAreaRef() const noexcept { return _edit_area; }

private:
    //==========================================================================
    // 循环区间（，用户问题 9）：时间线标尺上的两个标记（循环头/循环尾）。
    // 交互（与主流 DAW 一致）：
    // - 在**小节号数字**上按下并左右拖动 = 拖出/调整循环区的**尾巴**；
    // 拖到左端与循环头重合 = 取消循环（全曲播放）。
    // - 在**标尺空白处**单击 = 播放头跳转（原来的行为，保留）；
    // 在空白处按下并横向拖动 = 把循环头拖到该位置（整段拖动）。
    // - 双击空白处 = 把两个标记一起召唤到该位置，并按"推断出的一小节长度"
    // 自动框出一段（用户要求：双击小节表把两个标记一起召唤过来）。
    void SetLoopRegionFromRuler (double start_beat, double end_beat, bool snap);
    void ClearLoopRegionAndRepaint();

    class RulerComponent : public juce::Component,
                           private juce::TextEditor::Listener
    {
    public:
        RulerComponent (TimelineComponent& owner) : _owner (owner) {}
        void paint (juce::Graphics& g) override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
        void mouseUp (const juce::MouseEvent& event) override;
        void mouseDoubleClick (const juce::MouseEvent& event) override;
        void mouseMove (const juce::MouseEvent& event) override;
        void mouseExit (const juce::MouseEvent& event) override;
        // 探针：强制展开某个标记的详情气泡（离屏截图核对排版用）。
        void SetHoverTempoIndex (int index)
        {
            _hover_tempo_index = index;
            repaint();
        }
        //======================================================================
        // 标记就地重命名弹层（自建 TextEditor，见 OpenMarkerRename 注释）。
        // 提交走异步（回调铁律），Escape 取消、失焦提交、滚动时提交收层。
        //======================================================================
        void OpenRenameEditor (int marker_id, const juce::String& current_name,
                               double marker_beat);
        void CloseRenameEditor (bool commit);
        bool IsRenaming() const noexcept { return _rename_editor != nullptr; }
    private:
        void textEditorReturnKeyPressed (juce::TextEditor&) override { CloseRenameEditor (true); }
        void textEditorEscapeKeyPressed (juce::TextEditor&) override { CloseRenameEditor (false); }
        void textEditorFocusLost (juce::TextEditor&) override { CloseRenameEditor (true); }

        TimelineComponent& _owner;
        // 循环标记拖拽状态。
        bool _dragging_loop = false;
        bool _dragging_end = false;     // true = 拖的是循环尾标记
        double _drag_anchor_beat = 0.0; // 起点（拖动整段时的偏移基准）
        // 选区拖拽模式（_dragging_loop 打开时生效）。
        // 1 = 拖选区端点（_dragging_end 分头/尾）
        // 2 = 整体移动（_drag_anchor_beat = 按下点拍位）
        // 3 = 空白处拖出新选区
        // 松手才写模型（CommitSelection）；拖拽全程只改 _loop_drag_start/end 并重绘。
        int _sel_drag_mode = 0;
        // 拖循环标记时用**本地锚点**。
        // 原来每帧都从引擎读 GetLoopRegionStart/End，而"两标记重合"会调
        // ClearLoopRegion() 把两端归零 → 下一帧就变成 SetLoopRegion(0, 鼠标拍)，
        // 于是一路拖到开头、播放头闪回 0。重合时直接结束拖拽（循环标记消失）。
        double _loop_drag_start = 0.0;
        double _loop_drag_end = 0.0;
        // 正在拖速度/拍号标记（记录它当前所在的拍，每次移动后更新）。
        bool _dragging_tempo = false;
        double _tempo_drag_beat = 0.0;
        // 正在拖标记旗（MoveMarker 直接用 XToBeat 的值，不吸附）。
        bool _dragging_marker = false;
        int _marker_drag_id = -1;
        double _marker_drag_beat = 0.0;
        // 就地重命名弹层。
        std::unique_ptr<juce::TextEditor> _rename_editor;
        int _rename_marker_id = -1;
        // （用户："让标签显示为一个原点，鼠标伸到上面显示详细信息"）：
        // 标尺只画圆点，鼠标悬停的那一个才展开详情气泡。这里是悬停的下标（-1 = 无）。
        int _hover_tempo_index = -1;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (RulerComponent)
    };

    class EditAreaComponent : public juce::Component,
                              public juce::FileDragAndDropTarget
    {
    public:
        EditAreaComponent (TimelineComponent& owner) : _owner (owner) {}
        // （用户："网格细分较密时会卡"）：三组网格线合并成三个 Path
        // 一次描边；key 变化才重建（档位 / 每秒像素 / 拍号 / 宽度）。
        juce::Path _grid_sub_path, _grid_beat_path, _grid_bar_path;
        double _grid_key_unit = -1.0, _grid_key_ppb = -1.0;   // ppb 实为"每秒像素"
        int _grid_key_bpb = -1, _grid_key_w = -1;
        // 网格 Path 只按**可视高度**构建（ P1：48 轨 2400px
        // 全高建 Path 每帧要塞几万条线段；纵向滚动时 clip 变化会自动重建）。
        int _grid_key_y0 = -1, _grid_key_y1 = -1;
        // 速度/拍号地图变了（拖标记）也要重建 —— 小节线不是等距的。
        std::vector<TempoPoint> _grid_key_tempo;
        // BPM 自动化改了要重建 —— 标记表可能完全没变，
        // 但积分曲线变了，秒轴下所有竖线都得挪位置。
        int _grid_key_curve_rev = -1;
        void EnsureGridPaths (double grid_unit, double px_per_second, const TempoMap& tempo_map,
                              juce::Rectangle<int> clip);
        void paint (juce::Graphics& g) override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
        void mouseUp (const juce::MouseEvent& event) override;
        void mouseMove (const juce::MouseEvent& event) override;
        void mouseWheelMove (const juce::MouseEvent& event,
                             const juce::MouseWheelDetails& wheel) override;

        //==========================================================================
        // （用户要求）：**把音频文件直接拖到音轨上**。
        // 用外部文件拖放（juce::FileDragAndDropTarget）而不是内部 DragAndDropContainer：
        // · 文件管理器是独立顶层窗口，内部容器收不到它的拖拽；
        // · 顺带支持"从 Windows 资源管理器直接拖进来"（用户直觉期待的行为）。
        // 只接音频扩展名；落到乐器轨/组头行会被忽略（那里放不了音频片段）。
        //==========================================================================
        bool isInterestedInFileDrag (const juce::StringArray& files) override;
        void fileDragEnter (const juce::StringArray& files, int x, int y) override;
        void fileDragMove (const juce::StringArray& files, int x, int y) override;
        void fileDragExit (const juce::StringArray& files) override;
        void filesDropped (const juce::StringArray& files, int x, int y) override;
    private:
        TimelineComponent& _owner;
        // （性能）：lane 行的像素矩形每帧都要用，改成成员复用 ——
        // 播放时 30Hz 重绘，原来每帧都 malloc/free 一个 vector。
        std::vector<juce::Rectangle<int>> _lane_rects_buf;
        // 拖放高亮状态（-1 = 当前没有拖入）。
        int _drag_track_id = -1;
        double _drag_beat = 0.0;

        //======================================================================
        // 鼓机模式不再开单独窗口，格子直接画在 lane 上。
        // 手势：空格子按下 = 放下，按住按相对按下点位移调音量，松手结束；
        // 已亮格按下 = 熄灭；亮格滚轮 = 调音量。
        //======================================================================
        struct DrumGesture
        {
            bool active = false;
            int note_id = -1;
            int clip_id = -1;
            int col = -1;
            int pitch = -1;
            int track_id = -1;
            int start_y = 0;
            double start_velocity = 0.8;
        } _drum_gesture;

        bool IsDrumLaneEvent (const juce::MouseEvent& event,
                              juce::ValueTree& track_out, int& clip_id_out,
                              int& col_out) const;
        bool HandleDrumMouseDown (const juce::MouseEvent& event);
        bool HandleDrumMouseDrag (const juce::MouseEvent& event);
        void HandleDrumMouseUp();
        bool HandleDrumWheel (const juce::MouseEvent& event,
                              const juce::MouseWheelDetails& wheel);

        //======================================================================
        // （用户："双击时间轴不会把循环标记放到那了"）：
        // 双击空白 lane = 设循环区间；单击空白 lane 仍然建片段（老习惯不变）。
        // 这两件事在"双击"上天然冲突 —— 第 1 次点击的 mouseDown 一定先到，
        // 那时 numberOfClicks 还是 1，无法预知后面还有一击。
        // 所以单击建片段改成**延后一小段**（kSpawnDelayMs）执行：
        // · 双击到来 → _spawn_token 变化 → 延时器作废，不会留下多余片段；
        // · 单击 → 延时到点后照常建片段（延迟 < 一次双击判定窗口，用户只感到
        // "点一下就出来了"，不会觉得卡）。
        //======================================================================
        static constexpr int kSpawnDelayMs = 200;
        void ScheduleSpawnClip (int track_id, double beat);
        void RunScheduledSpawn();
        // （用户："让我可以在主界面编辑自动化片段"）：
        // 直接拖关键点 / Alt+点击空白加关键点；Ctrl = 10 倍精细（所需路程 ×10）。
        bool _auto_drag_active = false;
        int _auto_drag_clip = 0;
        int _auto_drag_point = 0;
        double _auto_drag_press_beat = 0.0;
        double _auto_drag_press_value = 0.0;
        double _auto_drag_start_beat = 0.0;
        double _auto_drag_start_value = 0.0;
        int _spawn_token = 0;
        bool _spawn_pending = false;
        int _spawn_track_id = 0;
        double _spawn_beat = 0.0;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EditAreaComponent)
    };

    void UpdateEditAreaSize();
    void NotifyModelChanged();

    // 标尺 / 片段区共用同一份右键菜单（两份菜单的并集）。
    void ShowClipContextMenu (int track_id, int clip_id, double click_beat,
                              int marker_index = -1);
    // 菜单内新增 —— 「循环录音（每圈一个 take）」（音频轨，id 90）、
    // take 选择节（id 200 = 主音频，201+ = take，300 = 拍板）与 take 角标绘制
    // （EditAreaComponent::paint 内），模型/引擎接口由 take 存储侧提供。
    // 复制片段到原片段右侧（P3-9：音频重新解码 / MIDI 复制音符）。
    void DuplicateClip (int track_id, int clip_id);
    // 把源片段复制到任意起点（画笔模式与编辑复制共用）。
    int DuplicateClipAt (int track_id, int clip_id, double start_beat);
    void DuplicateSelectedClips();
    void StartBrushClone (int track_id, int clip_id, double click_beat);
    void UpdateBrushClone (double pointer_beat);
    void CreateBoundAutomationTrack (int track_id, int clip_id, int kind);
    void RefreshModifierCursor (const juce::ModifierKeys& mods);
    // 更换音频片段文件并重新解码（P3-9）。
    void ReplaceAudioClipFile (int track_id, int clip_id);
    void ChooseAndAddAudioClip (int track_id, double click_beat);
    // 把磁盘上的音频文件放到指定轨道/拍位置（菜单导入与**拖放**共用）。
    // 返回新片段 id（0 = 失败），失败时自己弹提示。
    int AddAudioFileToTrack (int track_id, double click_beat, const juce::File& file);
    // （用户 20："支持拖入 midi 生成片段"）：把 .mid/.midi 落到指定轨道/拍位。
    // 菜单导入与拖放共用；返回新片段 id（0 = 失败），失败时自己弹提示。
    int ImportMidiFileAt (int track_id, double beat, const juce::File& file);
    void AddMIDIClipAt (int track_id, double click_beat);
    void AddPatternClipAt (int track_id, double click_beat);
    void AddAutomationClipAt (int track_id, double click_beat);
    void ImportMIDIFile (int track_id, double click_beat);

    // 剪贴板中的片段数据（复制/粘贴）
    // （用户："我还是没看到你把 pattern 内和 pattern 外一视同仁"）：
    // 数据类型与存储都搬到工程级共享的 ClipClipboard —— pattern 编辑器窗口
    // 与主时间线读写的是**同一份**剪贴板，于是"复制外面的片段粘到 pattern 里"
    // 才有实现路径（旧实现剪贴板是本组件私有成员，外面看不见）。
    using ClipboardClip = august::ClipClipboardEntry;

    // 框选/复制/粘贴
    void CopySelectedClips();
    void PasteClips();
    // 剪贴板片段数据构造（右键复制与 Ctrl+C 共用）。
    ClipboardClip MakeClipboardEntry (const juce::ValueTree& clip);
    // 右键：复制单个片段到剪贴板。
    void CopyClipToClipboard (int clip_id);
    // 统一的“按条目生成一个副本”（粘贴 / 复制副本 / 画笔共用）。
    int CreateClipCopyFromEntry (const ClipboardClip& entry, int target_track, double start_beat);
    // 右键：把剪贴板粘贴到指定轨道与位置。
    void PasteClipsAt (int track_id, double beat);
    // 粘贴的唯一实现（右键与 Ctrl+V 共用；见 .cpp 里的注释）。
    void PasteClipboardAt (int fallback_track_id, double beat);
    bool keyPressed (const juce::KeyPress& key) override;

    // 拖拽状态
    struct DragState
    {
        int clip_id = -1;
        int track_id = -1;
        double drag_start_beat = 0.0;   // 按下鼠标时的 beat 位置
        double clip_original_start = 0.0; // 按下时片段起点
        double clip_original_length = 0.0; // 按下时片段长度（改长用）
        bool active = false;
        bool resizing = false;            // 右缘改长（音频截断 / pattern 循环）
        bool group_drag = false;          // 是否同步移动全部选中片段
        // Shift+拖音频右缘 = 等比拉伸（默认切成变调 tape）。
        bool shift_stretch_active = false;
        double shift_stretch_base_length = 0.0;
        double shift_stretch_base_ratio = 1.0;
        double shift_stretch_start_beat = 0.0;
        std::vector<std::pair<int, double>> group_clips; // (clip_id, 原始起点)
        // Alt+拖动画笔复制。
        bool brush_active = false;
        int brush_track = 0;
        int brush_source = 0;
        double brush_source_start = 0.0;
        double brush_source_len = 0.0;
        int brush_last_slot = 0;
    };

    // 框选状态（Ctrl+左键）
    struct MarqueeState
    {
        bool active = false;
        double start_beat = 0.0;
        int start_lane = 0;
        double current_beat = 0.0;
        int current_lane = 0;
    };

    // juce::ValueTree::Listener
    void valueTreeChildAdded (juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded) override;
    void valueTreeChildRemoved (juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenRemoved,
                                int indexFromWhichChildWasRemoved) override;
    void valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property) override;
    // （用户报告"移动轨道头后要新建片段才刷新轨道区域"）：
    // 轨道换顺序走 ValueTree::moveChild -> childOrderChanged，而本类只实现了
    // add/remove/property 三个回调 => 顺序变了没人重建 lane。
    void valueTreeChildOrderChanged (juce::ValueTree& parentTree, int oldIndex, int newIndex) override;

    // 顶部区域 = 工具栏 + 标尺（两侧顶部高度同为 kTopAreaHeight，见 SharedLayout.h；
    // 这是"轨道行与 lane 对齐"的唯一事实来源）。
    static constexpr int kToolbarHeight = kTimelineToolbarHeight;
    static constexpr int kRulerHeight = kTopAreaHeight - kTimelineToolbarHeight;
    static constexpr double kRulerXOffset = 0.0;
    static constexpr double kMinPixelsPerBeat = 16.0;
    static constexpr double kMaxPixelsPerBeat = 256.0;
    // px/秒 的硬边界（GetPixelsPerBeat 只是 0 拍处的换算视图，真正的存储量是它）。
    static constexpr double kMinPixelsPerSecond = 4.0;
    static constexpr double kMaxPixelsPerSecond = 8192.0;

    ProjectModel& _model;
    AudioEngine& _engine;
    // 删掉点不动的裸 "Grid:" 标签（原来在下拉框左边，误导用户）。
    juce::ComboBox _grid_combo;
    // 时间轴上的速度/拍号标记。
    // 「＋标记」把标记放在播放头（吸附到小节线）后弹窗编辑；标尺上右键也能加/改/删，
    // 左键拖动标记可以改位置。标记的语义与绘制见 Model/TempoMap.h。
    juce::TextButton _tempo_marker_button { juce::String (u8"＋ 速度/拍号标记") };
    void AddTempoMarkerAtPlayhead();
    void ShowTempoMarkerDialog (double beat, bool is_new);
    void ShowTempoMarkerMenu (double beat);
    // （用户："拍号标记不用放到二级菜单里，直接和结构标记并列即可"）：
    // 拍号条目的**唯一来源**。add_* 往给定菜单里追加（返回下一个可用 id），
    // handle_* 处理点击。标尺右键与标记 lane 右键共用同一份条目与同一份处理逻辑，
    // 免得两处文案/行为各写一遍（旧实现是标记 lane → 二级菜单 → 标尺菜单）。
    int AddTempoMarkerMenuItems (juce::PopupMenu& menu, double beat, int first_id);
    bool HandleTempoMarkerMenuResult (int result, double beat, int first_id);
    // 标记位置的唯一读法（"第 N 小节第 M 拍"）。
    // 两种标记的新建条目共用它，保证文案格式统一。
    juce::String MarkerPositionText (double beat) const;
    // 标尺坐标（已含滚动）附近是否有标记；index 输出它在标记列表里的下标。
    bool HitTestTempoMarker (double ruler_x, double ruler_y, int& index) const;
    // 标记条在标尺里的高度范围（底部一带，避免和循环标记/小节号打架）。
    // 标尺 40px 重划三层（自上而下）：标记 lane → 速度点 → 小节号。
    // · 标记 lane 0..20：结构标记的小三角旗 + 名字（本任务的主体）；
    // · 速度点带 20..28：原来的 kTempoMarkerBandTop/Bottom 上移；
    // · 小节号 28..40：原来画在 2..17，往下挪一行。
    // 注意：kTopAreaHeight（=64）是左右 lane 对齐的唯一事实来源，标尺高度不能加，
    // 所以标记 lane 只能塞进标尺内部重排（改 SharedLayout.h 会把轨道行整体错位）。
    static constexpr int kMarkerBandTop = 0;
    static constexpr int kMarkerBandBottom = 20;
    static constexpr int kTempoMarkerBandTop = 20;
    static constexpr int kTempoMarkerBandBottom = 28;
    RulerComponent _ruler;
    EditAreaComponent _edit_area;
    LinkedViewport _viewport;

    // 右下角的全局概览（~ 键切换显示）。
    std::unique_ptr<TimelineMinimap> _minimap;
    // （用户问题 1/2）：lane 列表（共享布局事实来源）。
    // 由 RefreshLanes() 重建；绘制/命中/框选全部按它取 y 与高度，
    // 与左侧轨道栏逐行对应（含半高的绑定组头行、折叠后消失的成员行）。
    std::vector<LaneInfo> _lanes;
    // 重建 lane 列表（模型变化 / 尺寸变化时调用）。
    void RefreshLanes();

    DragState _drag_state;
    MarqueeState _marquee_state;
    // 剪贴板内容存在 ClipClipboard（工程级共享），这里不再持有副本。
    std::vector<int> _selected_clip_ids;
    // 片段切割模式（工具栏「编辑 → 切割」）。
    bool _clip_cut_mode = false;
    // 按住 Tab 临时切割（松开恢复）。
    bool _tab_cut_held = false;
    // 停止播放后多刷一帧，擦掉最后一帧的片段拖影。
    bool _was_playing_last_tick = false;
        double _fx_stop_ms = 0.0;   // 暂停时刻（拖尾缓出用）
    // 横轴是真实时间，所以存的是"每秒多少像素"。
    // 默认 128 px/秒 = 120BPM 下 64px/拍（与旧默认手感一致）。
    double _pixels_per_second = 128.0;
    int _horizontal_scroll_x = 0;
    // 标尺刻度（只影响标尺绘制，不影响网格与吸附）。
    RulerScale _ruler_scale = RulerScale::kBeats;

    // launchAsync 要求 FileChooser 存活到回调结束。
    std::vector<std::unique_ptr<juce::FileChooser>> _pending_choosers;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TimelineComponent)
};

} // namespace august
