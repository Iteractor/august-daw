#include "TimelineComponent.h"
#include "UI/AutomationHandle.h"
#include "UI/TimelineMath.h"
#include "Theme.h"
#include "AppLog.h"
#include "ChooserLifetime.h"
#include "Audio/AudioEngine.h"
#include "MidiImport.h"
#include "AutomationEditorWindow.h"
// 拖放文件的类型判据（与文件管理器共用同一份）。
#include "DroppedFileKinds.h"
#include <algorithm>

namespace august {

//==============================================================================
// （用户："对于各种主题颜色要能正确适配"）：
// 这些原来是文件级 `const juce::Colour`（进程启动时定死），选亮色主题时
// 主界面就会"半黑半白"。改成函数：每次 paint 现取主题槽位。
//==============================================================================
namespace {
juce::Colour kBackgroundColour()
{
    return august::ui::Theme::Current().canvas_bg;
}

juce::Colour kGridColour()
{
    return august::ui::Theme::Current().grid_line;
}

juce::Colour kSubGridColour()
{
    return august::ui::Theme::Current().grid_line.darker (0.35f);
}

juce::Colour kBeatLineColour()
{
    return august::ui::Theme::Current().grid_line.brighter (0.28f);
}

juce::Colour kLaneColourA()
{
    return august::ui::Theme::Current().lane_a;
}

juce::Colour kLaneColourB()
{
    return august::ui::Theme::Current().lane_b;
}

juce::Colour kLaneBorderColour()
{
    return august::ui::Theme::Current().grid_line;
}

juce::Colour kPlayheadColour()
{
    return august::ui::Theme::Current().accent;
}

juce::Colour kLoopRegionColour()
{
    return august::ui::Theme::Current().accent.withAlpha (0.16f);
}

juce::Colour kLoopMarkerColour()
{
    // （用户："循环标记部分有问题"）：
    // 旧实现用 accent —— 和循环区底色（accent 16%）是同一个色相，三角旗画在
    // 被填满的那一段上就等于隐形。改用 warning（橙），与蓝色循环区、白色播放头
    // 都能一眼分开（与结构标记改用橙的理由相同）。
    return august::ui::Theme::Current().warning;
}

juce::Colour kAlignLineColour()
{
    return august::ui::Theme::Current().accent.brighter (0.35f);
}

juce::Colour kSelectionColour()
{
    return august::ui::Theme::Current().selection.withAlpha (0.35f);
}

juce::Colour kSelectionBorderColour()
{
    return august::ui::Theme::Current().selection;
}

// 标记识别色板（数据识别色，红橙黄绿蓝紫，与钢琴窗自动化 lane 的
// kAutoLaneColours 同一套思路）。不用主题 accent —— 那是"选中/播放"语义。
const juce::Colour kMarkerColours[] = {
    // theme-ok: 标记的多色识别板（数据色，区分不同段落标记）
    juce::Colour (0xffd95555), juce::Colour (0xffd98a3a), juce::Colour (0xffd9c23a),
    juce::Colour (0xff5ac85a), juce::Colour (0xff4a90d9), juce::Colour (0xffc06ad9)  // theme-ok
};
constexpr int kNumMarkerColours = 6;

// 用户循环选区在编辑区上的高亮（比标尺循环底色更淡，只做"环境提示"）。
juce::Colour kUserLoopRegionColour()
{
    return august::ui::Theme::Current().accent.withAlpha (0.10f);
}
} // namespace



namespace {








// 循环区间（，用户问题 9）：标尺上的循环头/尾标记与区间底色。





const juce::Identifier kPropTrackId { "id" };
const juce::Identifier kPropTrackType { "type" };
const juce::Identifier kPropTrackColour { "colour" };
const juce::Identifier kPropClipId { "id" };
const juce::Identifier kPropClipStartBeat { "startBeat" };
const juce::Identifier kPropClipLengthBeats { "lengthBeats" };
const juce::Identifier kPropClipFileName { "fileName" };
const juce::Identifier kPropNoteId { "id" };
const juce::Identifier kPropNotePitch { "pitch" };
const juce::Identifier kPropNoteStartBeat { "startBeat" };
const juce::Identifier kPropNoteLengthBeats { "lengthBeats" };
const juce::Identifier kPropNoteVelocity { "velocity" };
const juce::Identifier kNodeClips { "Clips" };
const juce::Identifier kNodeNotes { "Notes" };
const juce::Identifier kTypeClip { "Clip" };
const juce::Identifier kPropGridDivision { "gridDivision" };
// 主界面鼓机格子。
const juce::Identifier kPropTrackDrumMode { "drumMode" };
const juce::Identifier kPropClipDrumLocal { "drumClip" };
const juce::Identifier kPropNoteOneShot { "oneShot" };

// 找该乐器轨的鼓机片段。优先显式 drumClip 标记；
// 旧工程没有标记时，退回"轨道 drumMode + 第一条含 Notes 的片段"。
int FindDrumClipId (const juce::ValueTree& track)
{
    const auto clips = track.getChildWithName (kNodeClips);
    if (! clips.isValid())
        return -1;
    for (const auto& clip : clips)
        if ((bool) clip.getProperty (kPropClipDrumLocal, false))
            return (int) clip.getProperty (kPropClipId, -1);
    if (! (bool) track.getProperty (kPropTrackDrumMode, false))
        return -1;
    for (const auto& clip : clips)
        if (clip.getChildWithName (kNodeNotes).isValid())
            return (int) clip.getProperty (kPropClipId, -1);
    return -1;
}

// 该轨是否处于鼓机模式（= 找得到鼓机片段）。
bool IsDrumModeTrack (const juce::ValueTree& track)
{
    // 音频片段也能转成鼓机片段，所以不再限定轨道类型 ——
    // 只要这一轨有带 drumClip 标记的片段就显示格子。
    return track.isValid() && FindDrumClipId (track) > 0;
}

// 鼓机音符是 one-shot（一次触发 = 完整采样），引擎不按固定时值发 NoteOff。
struct DrumCell
{
    int note_id = -1;
    double velocity = 0.8;
};

// 收集某个鼓机片段在 [first_col, last_col) 内点亮的格子（只取固定音高）。
std::map<int, DrumCell> CollectDrumCells (const juce::ValueTree& clip, int pitch,
                                          double step_beats, double clip_start,
                                          int first_col, int last_col)
{
    std::map<int, DrumCell> out;
    const auto notes = clip.getChildWithName (kNodeNotes);
    if (! notes.isValid())
        return out;
    for (const auto& note : notes)
    {
        // （用户："midi 鼓机的音符要可以自己输入"）：
        // 鼓机片段里**每个音符就是一格**，不再要求音高等于"当前鼓机音高" ——
        // 否则改过鼓机键、或片段来自别的工程时，音符明明在片段里却一个格子都不显示。
        juce::ignoreUnused (pitch);
        const double abs_beat = clip_start + (double) note.getProperty (kPropNoteStartBeat, 0.0);
        const int col = (int) std::floor (abs_beat / step_beats + 1.0e-6);
        if (col < first_col || col >= last_col)
            continue;
        DrumCell cell;
        cell.note_id = (int) note.getProperty (kPropNoteId, -1);
        cell.velocity = (double) note.getProperty (kPropNoteVelocity, 0.8);
        out[col] = cell;
    }
    return out;
}
} // namespace

TimelineComponent::TimelineComponent(ProjectModel& model, AudioEngine& engine)
    : _model (model), _engine (engine), _ruler (*this), _edit_area (*this)
{
    // （用户 1："直接删掉 grid"）：删掉右上角那个点不动的裸标签 "Grid:"。
    // 只保留真正能选网格的下拉框 —— 之前两个东西并排、文案还是英文，用户会去点那个字。
    // （用户问题 1）：网格名称改为音值 + 拍数，由模型统一提供。
    for (int i = 0; i < ProjectModel::GetNumGridDivisions(); ++i)
        if (ProjectModel::IsGridDivisionVisible ((GridDivision) i))
            _grid_combo.addItem (ProjectModel::GetGridDivisionName ((GridDivision) i), i + 1);
    _grid_combo.setSelectedId ((int) _model.GetGridDivision() + 1, juce::dontSendNotification);
    _grid_combo.onChange = [this]
    {
        _model.SetGridDivision ((GridDivision) (_grid_combo.getSelectedId() - 1));
    };
    addAndMakeVisible (_grid_combo);

    //--------------------------------------------------------------------------
    // （用户："让 BPM 和拍号的更改用在时间轴上标记的方法"）：
    // 入口必须是**看得见**的按钮 —— 只在右键菜单里藏着的功能等于没有。
    //--------------------------------------------------------------------------
    _tempo_marker_button.setTooltip (juce::String (u8"在播放头位置放一个速度/拍号标记"
                                                    "（从这一小节开始生效）"));
    _tempo_marker_button.setWantsKeyboardFocus (false);
    _tempo_marker_button.onClick = [this] { AddTempoMarkerAtPlayhead(); };
    addAndMakeVisible (_tempo_marker_button);

    addAndMakeVisible (_ruler);
    addAndMakeVisible (_viewport);
    _viewport.setViewedComponent (&_edit_area, false);
    _viewport.setScrollBarsShown (true, true);

    // （用户 #26）：右下角全局概览条，默认隐藏（按 ~ 才出现）。
    _minimap = std::make_unique<TimelineMinimap> (*this);
    addAndMakeVisible (*_minimap);
    _minimap->setVisible (false);

    // 编辑区横向滚动时，标尺同步偏移（仅重绘，不移动组件）。
    _viewport.OnHorizontalScroll = [this] (double x)
    {
        _horizontal_scroll_x = (int) x;
        // 重命名弹层贴着标记旗画，滚动会错位 —— 先提交收掉。
        _ruler.CloseRenameEditor (true);
        _ruler.repaint();
    };

    _model.AddModelListener (this);
    RefreshLanes();
    setWantsKeyboardFocus (true);
    startTimerHz (30);
    august::AppLog::CheckHeap ("06: TimelineComponent 构造完成");
}

TimelineComponent::~TimelineComponent()
{
    stopTimer();
    _model.RemoveModelListener (this);
}

void TimelineComponent::resized()
{
    auto area = getLocalBounds();

    auto toolbar = area.removeFromTop (kToolbarHeight);
    // 裸 "Grid:" 标签已删，网格下拉独占右侧（原来是「标签+下拉」并排）。
    _grid_combo.setBounds (toolbar.removeFromRight (150).reduced (2, 4));
    // 速度/拍号标记按钮放左侧（工具栏左边原本是空的）。
    _tempo_marker_button.setBounds (toolbar.removeFromLeft (128).reduced (2, 3));

    _ruler.setBounds (area.removeFromTop (kRulerHeight));
    _viewport.setBounds (area);

    UpdateEditAreaSize();

    // minimap 固定贴在时间轴右下角，扁长条（宽高比 ≈ 5:1 以上）。
    if (_minimap != nullptr)
    {
        constexpr int kMinimapHeight = 64;
        constexpr int kMinimapMargin = 10;
        const int w = juce::jlimit (240, 720, (int) (getWidth() * 0.42));
        const int h = juce::jmin (kMinimapHeight, juce::jmax (24, getHeight() - kMinimapMargin * 2));
        // 再让开底部水平滚动条（约 14px），否则概览条被压在滚动条下面，
        // 截图里只剩一条缝 —— 用户看到的就是"概览条没出来 / 被裁掉了"。
        constexpr int kScrollbarInset = 16;
        _minimap->setBounds (getWidth() - w - kMinimapMargin,
                             getHeight() - h - kMinimapMargin - kScrollbarInset, w, h);
    }
}

void TimelineComponent::ScrollToBeat (double beat)
{
    if (_viewport.getViewWidth() <= 0)
        return;
    const int target_x = (int) BeatToX (juce::jmax (0.0, beat))
                         - _viewport.getViewWidth() / 3;
    _viewport.setViewPosition (juce::jmax (0, target_x), _viewport.getViewPositionY());
}

void TimelineComponent::UpdateEditAreaSize()
{
    // lane 列表是布局/绘制/命中的共同来源，任何尺寸或模型变化都先重建它。
    RefreshLanes();

    // 时间线无限延伸（Bug：主编辑区止于 128 拍/bar 33）：
    // 宽度 = 视口 / 全部片段最右端 + 边距 / 播放头 三者取大，随内容自动增长。
    double rightmost_beats = 512.0;
    const auto tracks = _model.GetTracksTree();
    if (tracks.isValid())
    {
        for (const auto& track : tracks)
        {
            const auto clips = track.getChildWithName (kNodeClips);
            if (! clips.isValid())
                continue;
            for (const auto& clip : clips)
            {
                rightmost_beats = juce::jmax (rightmost_beats,
                    (double) clip.getProperty (kPropClipStartBeat)
                    + (double) clip.getProperty (kPropClipLengthBeats));
            }
        }
    }
    rightmost_beats = juce::jmax (rightmost_beats, _model.GetPlayheadBeats()) + 64.0;

    const int width = juce::jmax (_viewport.getWidth(), (int) BeatToX (rightmost_beats));
    // 高度 = lane 列表总高（行高不固定：组头半高、折叠后行数变少）。
    const int height = juce::jmax (GetLaneListHeight (_lanes), _viewport.getHeight());
    _edit_area.setSize (width, height);
}

void TimelineComponent::timerCallback()
{
    // c（用户第 7 项：界面轻微卡顿/掉帧）：窗口不可见时不做任何刷新
    // （标签页切走/最小化时 30Hz 的白工全部省掉；重新可见时下一 tick 自然追上）。
    // ★ 判据是「有 peer 且不可见」——离屏探针/嵌入式（没有 peer）必须照常跑，
    // 否则 isShowing() 恒为 false，所有 timer 逻辑都被跳过（ c 踩过）。
    if (getPeer() != nullptr && ! isShowing())
        return;

    const bool playing = _model.IsPlaying();
    //==========================================================================
    // （用户"暂停/离开后拖尾缓缓消失"）：
    // · 播放中照常每帧重绘；
    // · 从播放转暂停的那一刻起记 _fx_stop_ms，之后 1.4s 内继续重绘，
    // 让片段拖影按 exp(-t/700ms) 缓缓淡出（而不是停在最后一帧或瞬间消失）；
    // · 重新播放时清零暂停时刻。
    //==========================================================================
    if (playing)
    {
        _fx_stop_ms = 0.0;
        _edit_area.repaint();
        _ruler.repaint();
    }
    else
    {
        if (_was_playing_last_tick)
            _fx_stop_ms = juce::Time::getMillisecondCounterHiRes();
        if (_fx_stop_ms > 0.0
            && juce::Time::getMillisecondCounterHiRes() - _fx_stop_ms < 1400.0)
            _edit_area.repaint();
    }
    _was_playing_last_tick = playing;
}

double TimelineComponent::SnapBeatToGrid (double beat) const
{
    // （用户问题 1）：向下取整而不是四舍五入——四舍五入会把点击位置
    // 之前的网格点当成落点，新建/移动片段与音符的起点会被"往前放"。
    const double unit = _model.GetGridUnitBeats();
    if (unit <= 0.0)
        return juce::jmax (0.0, beat);
    return juce::jmax (0.0, std::floor (beat / unit + 1.0e-9) * unit);
}

void TimelineComponent::SeekPlayheadFromRuler (double x_pixel)
{
    // 标尺坐标已按水平滚动偏移绘制，点击位置需加回偏移转成内容坐标。
    const double content_x = x_pixel + _horizontal_scroll_x;
    const double beat = SnapBeatToGrid (XToBeat (content_x));
    _engine.SetPlayheadBeats (beat);
    _edit_area.repaint();
    _ruler.repaint();
}

//==============================================================================
void TimelineComponent::RefreshLanes()
{
    // （用户问题 1/2）：lane 列表 = 与左侧轨道栏共享的唯一布局来源。
    _lanes = BuildLaneList (_model);
}

juce::String TimelineComponent::DebugTrackOrderByY() const
{
    std::vector<std::pair<int, int>> rows;   // (y, track_id)
    for (const auto& lane : _lanes)
        if (lane.kind == LaneKind::kTrack)
            rows.push_back ({ lane.y, lane.track_id });
    std::sort (rows.begin(), rows.end());
    juce::String out;
    for (const auto& r : rows)
        out += (out.isEmpty() ? "" : ",") + juce::String (r.second) + "@" + juce::String (r.first);
    return out;
}

std::vector<juce::ValueTree> TimelineComponent::GetVisibleTracks() const
{
    // （用户问题 1/2）：返回**与 lane 列表一一对应**的轨道。
    // 折叠的绑定组成员不再出现（它在编辑区的空间彻底取消），
    // 因此本函数返回的元素个数 === _lanes 里 kTrack 行的个数。
    // 需要行高/行 y 时请查 _lanes，不要用下标乘 kLaneHeight。
    std::vector<juce::ValueTree> all;
    for (const auto& lane : _lanes)
    {
        if (lane.kind != LaneKind::kTrack)
            continue;
        const auto track = _model.GetTrack (lane.track_id);
        if (track.isValid())
            all.push_back (track);
    }
    return all;
}

//==============================================================================
//==============================================================================
// 循环区间（，用户问题 9）：时间线标尺的循环头/循环尾两个标记。
void TimelineComponent::SetLoopRegion (double start_beat, double end_beat, bool snap)
{
    double start = juce::jmax (0.0, juce::jmin (start_beat, end_beat));
    double end = juce::jmax (0.0, juce::jmax (start_beat, end_beat));
    if (snap)
    {
        start = SnapBeatToGrid (start);
        // 尾部吸附时向上取一格：拖出的小区间不会被吸成 0（= 取消循环）。
        const double unit = juce::jmax (1.0e-6, _model.GetGridUnitBeats());
        end = std::ceil (end / unit - 1.0e-9) * unit;
    }

    // 两标记重合 = 全曲播放（清掉循环）。
    // 判"重合"不能只认精确相等 —— 吸附过的两个标记会差半个格子，
    // 于是留下一个 1/16 拍的回绕区间，播放头在里面狂闪（用户："闪现回开头"）。
    // 阈值取"半格"和 0.05 拍的较小值，既容得下吸附误差，又不会吃掉真正的小循环。
    const double unit = juce::jmax (1.0e-6, _model.GetGridUnitBeats());
    const double min_span = juce::jmax (1.0e-6, juce::jmin (0.05, unit * 0.5));
    if (end - start < min_span)
    {
        ClearLoopRegion();
        return;
    }

    _engine.SetLoopRegion (start, end);
    // 编曲语义：拖出循环区后让播放头站到循环头（否则按播放要等一会儿才听到）。
    // 只在播放头**落在新区间之外**时才搬它 —— 拖循环尾时播放头
    // 本来就在区内，每帧搬一次就是用户看到的"一闪一闪往回跳"。
    if (! _model.IsPlaying())
    {
        const double playhead = _engine.GetPlayheadBeats();
        if (playhead < start - 1.0e-9 || playhead >= end - 1.0e-9)
            _engine.SetPlayheadBeats (start);
    }
    _ruler.repaint();
    _edit_area.repaint();
}

void TimelineComponent::ClearLoopRegion()
{
    _engine.ClearLoopRegion();
    _ruler.repaint();
    _edit_area.repaint();
}

//==============================================================================
// 用户循环选区（持久，模型侧存工程；引擎自己同步 SetLoopRegion，
// 见 AudioEngine.h "模型 HasUserLoopRegion → SetLoopRegion" 注释）。
//==============================================================================
void TimelineComponent::GetDisplayLoopRegion (bool& on, double& start_beat,
                                              double& end_beat) const
{
    // 绘制/命中来源 = 模型选区优先；无选区时保持引擎焦点循环显示（旧行为）。
    if (_model.HasUserLoopRegion())
    {
        const auto region = _model.GetUserLoopRegion();
        on = true;
        start_beat = region.first;
        end_beat = region.second;
        return;
    }
    on = _engine.IsLoopRegionEnabled();
    start_beat = _engine.GetLoopRegionStart();
    end_beat = _engine.GetLoopRegionEnd();
}

void TimelineComponent::CommitSelection (double start_beat, double end_beat)
{
    double start = juce::jmax (0.0, juce::jmin (start_beat, end_beat));
    double end = juce::jmax (0.0, juce::jmax (start_beat, end_beat));
    // 与旧引擎循环同一条"重合 = 清除"阈值（半格与 0.05 拍取小，见 SetLoopRegion 注释）。
    const double unit = juce::jmax (1.0e-6, _model.GetGridUnitBeats());
    const double min_span = juce::jmax (1.0e-6, juce::jmin (0.05, unit * 0.5));
    if (end - start < min_span)
    {
        ClearSelectionAndRepaint();
        return;
    }
    _model.BeginUndoTransactionIfIdle (juce::String (u8"循环选区"));
    _model.SetUserLoopRegion (start, end);
    // 编曲语义（与 SetLoopRegion 一致）：停止时播放头在区外 → 搬到选区头。
    if (! _model.IsPlaying())
    {
        const double playhead = _engine.GetPlayheadBeats();
        if (playhead < start - 1.0e-9 || playhead >= end - 1.0e-9)
            _engine.SetPlayheadBeats (start);
    }
    _ruler.repaint();
    _edit_area.repaint();
}

void TimelineComponent::ClearSelectionAndRepaint()
{
    _model.BeginUndoTransactionIfIdle (juce::String (u8"循环选区"));
    _model.ClearUserLoopRegion();
    // 引擎焦点循环一并清（选区未建立时标尺上可能还显示着旧引擎循环）。
    _engine.ClearLoopRegion();
    _ruler.repaint();
    _edit_area.repaint();
}

//==============================================================================
// 结构标记命中。
//==============================================================================
bool TimelineComponent::HitTestRulerMarker (double ruler_x, double ruler_y, int& index) const
{
    index = -1;
    // 纵向只认标记 lane（往下多给 3px 抓取余量，往上不越界）。
    if (ruler_y > (double) kMarkerBandBottom + 3.0)
        return false;
    const auto markers = _model.GetMarkers();
    double best_dist = 8.0;   // 旗宽 + 抓取余量；两个标记很近时最近优先。
    for (std::size_t i = 0; i < markers.size(); ++i)
    {
        const double x = BeatToX (markers[i].beat) - _horizontal_scroll_x;
        const double dist = std::abs (ruler_x - x);
        if (dist <= best_dist)
        {
            best_dist = dist;
            index = (int) i;
        }
    }
    return index >= 0;
}

void TimelineComponent::OpenMarkerRename (int marker_id, double marker_beat)
{
    juce::String current;
    for (const auto& m : _model.GetMarkers())
        if (m.id == marker_id)
        {
            current = m.name;
            break;
        }
    _ruler.OpenRenameEditor (marker_id, current, marker_beat);
}

void TimelineComponent::RulerComponent::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().canvas_bg);   // 主题画布色

    // 标尺的绘制原点 = 编辑区内容原点 - 水平滚动偏移，实现滚动同步。
    // 可见范围按**时间轴**反算（x → 秒 → 拍）。不再用 scroll_x / px_per_beat，
    // 否则 BPM 一变，反算出来的拍就跟画面对不上（拍线整段偏移）。
    const int scroll_x = _owner.GetHorizontalScrollX();
    const int start_beat = juce::jmax (0, (int) std::floor (_owner.XToBeat ((double) scroll_x)) - 1);
    const int end_beat = (int) std::ceil (_owner.XToBeat ((double) scroll_x + getWidth())) + 1;
    // 小节号 / 小节线按速度-拍号地图算（拍号中途变化时小节长度会变）。
    const auto& tempo_map = _owner._model.GetTempoMap();

    // 循环区间的底色最先画（在最下层），让"现在循环哪一段"一目了然。
    // 绘制来源 = 模型选区优先；无选区时保持引擎焦点循环显示（旧行为）。
    // 拖拽过程中用本地拖拽值实时画（松手才写模型）。
    bool loop_on = false;
    double loop_start = 0.0;
    double loop_end = 0.0;
    _owner.GetDisplayLoopRegion (loop_on, loop_start, loop_end);
    if (_dragging_loop && _sel_drag_mode != 0)
    {
        loop_on = true;
        loop_start = _loop_drag_start;
        loop_end = _loop_drag_end;
    }
    if (loop_on)
    {
        const double x0 = _owner.BeatToX (loop_start) - scroll_x;
        const double x1 = _owner.BeatToX (loop_end) - scroll_x;
        g.setColour (kLoopRegionColour());
        g.fillRect (juce::Rectangle<float> ((float) x0, 0.0f, (float) juce::jmax (2.0, x1 - x0),
                                            (float) getHeight()));
    }

    //==========================================================================
    // （用户："现在不能改拍轴/秒轴"）：标尺刻度二选一。
    // kBeats   = 拍线 + 小节线 + 小节号（默认，编辑语义）；
    // kSeconds = 时间刻度（m:ss 或亚秒小数）—— 看音频素材的绝对时长、
    // 对视频、估算混响尾巴时比小节号直观。
    // 只换标尺：编辑区网格与吸附仍按拍（编辑单位不该跟着显示变）。
    //==========================================================================
    const bool seconds_ruler = (_owner.GetRulerScale() == TimelineComponent::RulerScale::kSeconds);

    if (seconds_ruler)
    {
        const double pps = juce::jmax (1.0, _owner.GetPixelsPerSecond());

        // （用户："秒轴不要显示多少秒，太乱了"）：
        // 秒轴**只画小节线和 1 2 3 … 的小节号**，与拍轴长得一样。
        // 秒读数（0:12 / 0.5s）全部去掉 —— 它和"播放头 px/s 恒定"是同一件事，
        // 看小节号就够了；两行数字叠在一起反而看不清哪根线是小节线。
        // 小节线位置必须来自**积分后的有效 BPM**（Curve），直接拿
        // bar.start × 固定秒/拍 会随 BPM 自动化整体错位。
        const auto& bpm_curve = _owner._model.GetTempoCurve();
        g.setColour (kBeatLineColour().brighter (0.45f));
        auto bar = tempo_map.BarAt ((double) start_beat);
        g.setFont (august::ui::UiFontOptions (10.5f));
        for (int guard = 0; guard < 8192 && bar.start < (double) end_beat; ++guard)
        {
            const double x = bpm_curve.SecondsAt (bar.start) * pps - (double) scroll_x;
            g.drawLine ((float) x, 0.0f, (float) x, (float) getHeight(), 1.6f);
            g.setColour (august::ui::Theme::Current().dim_text);
            g.drawText (juce::String (bar.index + 1),
                        juce::Rectangle<float> ((float) x + 2.0f, 14.0f, 40.0f, 13.0f),
                        juce::Justification::topLeft);
            g.setColour (kBeatLineColour().brighter (0.45f));
            const auto next = tempo_map.NextBar (bar);
            if (next.start <= bar.start + 1.0e-9)
                break;
            bar = next;
        }
    }
    else
    {
    g.setColour (kBeatLineColour());
    {
        // 横轴是时间，高 BPM 段的一拍可能只剩 2~3 像素。
        // 间距不足 4px 就跳过——"网格变细"不能细成一片黑。
        double last_x = -1.0e9;
        for (int beat = start_beat; beat <= end_beat; ++beat)
        {
            const double x = _owner.BeatToX ((double) beat) - scroll_x;
            if (x - last_x < 4.0)
                continue;
            last_x = x;
            g.drawLine ((float) x, 0.0f, (float) x, (float) getHeight(), 1.0f);
        }
    }

    // 小节线在标尺上单独加粗加亮。
    // 拍号中途变化之后，"一小节 4 拍"变成"一小节 3 拍"，如果小节线和拍线长得一样，
    // 用户根本看不出变化 —— 这正是"改了拍号却像没生效"的视觉来源。
    g.setColour (kBeatLineColour().brighter (0.45f));
    {
        auto bar = tempo_map.BarAt ((double) start_beat);
        for (int guard = 0; guard < 8192 && bar.start < (double) end_beat; ++guard)
        {
            const double x = _owner.BeatToX (bar.start) - scroll_x;
            g.drawLine ((float) x, 0.0f, (float) x, (float) getHeight(), 1.6f);
            const auto next = tempo_map.NextBar (bar);
            if (next.start <= bar.start + 1.0e-9)
                break;
            bar = next;
        }
    }

    g.setColour (august::ui::Theme::Current().dim_text);
    // 小节号下移到标尺底部（28..40）—— 上面两层让给标记 lane 和速度点。
    g.setFont (august::ui::UiFontOptions (10.5f));
    {
        auto bar = tempo_map.BarAt ((double) start_beat);
        for (int guard = 0; guard < 8192 && bar.start < (double) end_beat; ++guard)
        {
            const double x = _owner.BeatToX (bar.start) - scroll_x;
            g.drawText (juce::String (bar.index + 1),
                        juce::Rectangle<float> ((float) x + 2.0f, 28.0f, 40.0f, 12.0f),
                        juce::Justification::topLeft);
            const auto next = tempo_map.NextBar (bar);
            if (next.start <= bar.start + 1.0e-9)
                break;
            bar = next;
        }
    }
    }   // else（拍/小节刻度）结束

    //--------------------------------------------------------------------------
    // （用户："让标签显示为一个原点，鼠标伸到上面显示详细信息"）：
    // 标尺上**只画一个小圆点**，鼠标悬停时才在它旁边展开详情气泡。
    // 旧实现每个标记都画一整条 `120 · 4/4` 文字 —— 两个标记靠近就互相压住，
    // 还会盖掉上排小节号。点 + 悬停之后，标尺在任何密度下都只占 8×8 像素。
    //--------------------------------------------------------------------------
    if (tempo_map.points.size() > 1)
    {
        // 截图教训：主题 accent 是蓝色，而循环区底色/循环旗也是蓝色 ——
        // 圆点正好落在循环起点时整个糊掉（第一版截图"看不到圆点"）。
        // 标记改用固定的橙：与蓝色循环区、白色播放头都能一眼分开，深浅主题都可读。
        const juce::Colour dot_colour (0xfff0930a);
        // 圆点垂直居中在标记带里；气泡用同一个中线，不往上下顶。
        const float band_mid = ((float) kTempoMarkerBandTop
                                + (float) kTempoMarkerBandBottom) * 0.5f;
        const float dot_r = 4.0f;

        for (std::size_t i = 1; i < tempo_map.points.size(); ++i)
        {
            const auto& p = tempo_map.points[i];
            const float x = (float) (_owner.BeatToX (p.beat) - scroll_x);
            if (x < -dot_r - 2.0f || x > (float) getWidth() + dot_r + 2.0f)
                continue;

            const bool hot = (_hover_tempo_index == (int) i);

            // 命中/悬停时外圈加一层柔光，让人知道"这里能点"。
            if (hot)
            {
                g.setColour (dot_colour.withAlpha (0.30f));
                g.fillEllipse (x - dot_r - 3.0f, band_mid - dot_r - 3.0f,
                               (dot_r + 3.0f) * 2.0f, (dot_r + 3.0f) * 2.0f);
            }
            g.setColour (dot_colour);
            g.fillEllipse (x - dot_r, band_mid - dot_r, dot_r * 2.0f, dot_r * 2.0f);
            // 深色外圈 + 白色内高光：压在浅蓝循环区上也有清晰边界。
            g.setColour (dot_colour.darker (0.7f));
            g.drawEllipse (x - dot_r - 0.5f, band_mid - dot_r - 0.5f,
                           dot_r * 2.0f + 1.0f, dot_r * 2.0f + 1.0f, 1.2f);
        }
    }

    //--------------------------------------------------------------------------
    // 结构标记 lane（标尺最上方 kMarkerBandTop..Bottom 共 20px）。
    // 每个标记 = 识别色小三角旗 + 旗杆（从 lane 顶垂到 lane 底）+ 名字（12px，
    // 放不下时逐字截短补省略号，相邻太挤就只画旗不画名）。
    // 颜色用数据识别色板 kMarkerColours，不用主题 accent（那是"选中/播放"语义）。
    //--------------------------------------------------------------------------
    const auto ruler_markers = _owner._model.GetMarkers();
    if (! ruler_markers.empty())
    {
        const auto& markers = ruler_markers;
        const float band_h = (float) (kMarkerBandBottom - kMarkerBandTop);

        // lane 底色稍不同于画布，让人一眼认出"这一条是标记 lane"；底边压一条网格线。
        g.setColour (august::ui::Theme::Current().panel_bg.withAlpha (0.55f));
        g.fillRect (0.0f, (float) kMarkerBandTop, (float) getWidth(), band_h);
        g.setColour (kGridColour());
        g.drawHorizontalLine ((float) kMarkerBandBottom, 0.0f, (float) getWidth());

        const juce::Font name_font { august::ui::UiFontOptions (12.0f) };
        for (std::size_t i = 0; i < markers.size(); ++i)
        {
            const auto& marker = markers[i];
            const float x = (float) (_owner.BeatToX (marker.beat) - scroll_x);
            if (x < -10.0f || x > (float) getWidth() + 10.0f)
                continue;
            const auto colour = kMarkerColours[(std::size_t)
                juce::jlimit (0, kNumMarkerColours - 1, marker.colour_index)];

            // 旗杆：从 lane 顶垂到 lane 底。
            g.setColour (colour);
            g.fillRect (x - 0.75f, (float) kMarkerBandTop, 1.5f, band_h);
            // 三角旗（与循环头旗同方向，小一号）。
            juce::Path flag;
            flag.addTriangle (x, 0.0f, x + 8.0f, 0.0f, x, 8.0f);
            g.fillPath (flag);

            // 名字：右侧到下一个标记之间放得下才画；超出省略。名字为空回退"标记 <id>"。
            float limit = (float) getWidth() - 2.0f;
            if (i + 1 < markers.size())
            {
                const float next_x = (float) (_owner.BeatToX (markers[i + 1].beat) - scroll_x);
                limit = juce::jmin (limit, next_x - 2.0f);
            }
            const float avail = limit - (x + 9.0f);
            if (avail < 16.0f)
                continue;   // 相邻太挤：只画旗不画名

            auto name = marker.name;
            if (name.trim().isEmpty())
                name = juce::String (u8"标记 ") + juce::String (marker.id);
            juce::String shown = name;
            if (juce::GlyphArrangement::getStringWidth (name_font, shown) > avail - 6.0f)
            {
                // 逐字截短到连省略号一起放得下为止。
                while (shown.length() > 1
                       && juce::GlyphArrangement::getStringWidth (name_font,
                                                                  shown + juce::String (u8"…"))
                              > avail - 6.0f)
                    shown = shown.dropLastCharacters (1);
                shown += juce::String (u8"…");
            }
            const float chip_w = juce::jmin (avail,
                juce::GlyphArrangement::getStringWidth (name_font, shown) + 8.0f);
            const juce::Rectangle<float> chip (x + 9.0f, 1.5f, chip_w, band_h - 3.0f);
            g.setColour (colour);
            g.fillRoundedRectangle (chip, august::ui::kCornerSmall);
            g.setColour (august::ui::Theme::ReadableTextOn (colour));
            g.setFont (name_font);
            g.drawText (shown, chip.reduced (4.0f, 0.0f),
                        juce::Justification::centredLeft, false);
        }
    }

    // 循环头/循环尾标记（三角旗 + 竖线），以及区间内的"循环"提示条。
    if (loop_on)
    {
        const auto draw_marker = [&g, this, scroll_x] (double beat, bool is_end)
        {
            const float x = (float) (_owner.BeatToX (beat) - scroll_x);
            g.setColour (kLoopMarkerColour());
            g.fillRect (x - 1.0f, 0.0f, 2.0f, (float) getHeight());
            // 三角旗：加一圈深色描边，压在循环区底色/标记旗上也有清晰边界。
            juce::Path flag;
            if (is_end)
                flag.addTriangle (x, 0.0f, x - 11.0f, 0.0f, x, 11.0f);
            else
                flag.addTriangle (x, 0.0f, x + 11.0f, 0.0f, x, 11.0f);
            g.setColour (august::ui::Theme::Current().canvas_bg.withAlpha (0.85f));
            g.strokePath (flag, juce::PathStrokeType (1.2f));
            g.setColour (kLoopMarkerColour());
            g.fillPath (flag);
        };
        draw_marker (loop_start, false);
        draw_marker (loop_end, true);

        // 区间内顶部细条（明确"这一段在循环"）。
        // 细条保持 accent（蓝），只有两端的三角旗改橙 ——
        // 整条都橙会让标尺看起来像"被选中了一段"，和播放头抢注意力。
        const double x0 = _owner.BeatToX (loop_start) - scroll_x;
        const double x1 = _owner.BeatToX (loop_end) - scroll_x;
        g.setColour (august::ui::Theme::Current().accent.withAlpha (0.70f));
        g.fillRect (juce::Rectangle<float> ((float) x0, 0.0f,
                                            (float) juce::jmax (2.0, x1 - x0), 2.0f));
    }

    // 播放头始终绘制（停止时也显示暂停位置；修复"点击标尺后指针消失"）。
    {
        const double x = _owner.BeatToX (_owner._model.GetPlayheadBeats()) - scroll_x;
        g.setColour (kPlayheadColour());
        g.fillRect ((float) x - 1.0f, 0.0f, 2.0f, (float) getHeight());
    }

    //--------------------------------------------------------------------------
    // 悬停详情气泡**最后画**（盖在循环旗、播放头、其他圆点之上）。
    // 之前放在圆点循环里，结果被后一个标记的圆点 / 循环三角旗盖住一半，
    // 截图里读成"第 3 小5"——看着像文字被裁，其实是别的元素压在上面。
    //--------------------------------------------------------------------------
    if (_hover_tempo_index > 0
        && _hover_tempo_index < (int) tempo_map.points.size())
    {
        const auto& p = tempo_map.points[(std::size_t) _hover_tempo_index];
        const float x = (float) (_owner.BeatToX (p.beat) - scroll_x);
        const float band_mid = ((float) kTempoMarkerBandTop
                                + (float) kTempoMarkerBandBottom) * 0.5f;
        const float dot_r = 4.0f;

        const auto bpm_text = juce::String (p.bpm, p.bpm - std::floor (p.bpm) < 0.05 ? 0 : 1);
        auto detail = bpm_text + juce::String (u8" BPM · ") + juce::String (p.num)
                      + "/" + juce::String (p.den);
        detail += juce::String (u8"  ·  第 ")
                  + juce::String (tempo_map.BarAt (p.beat).index + 1)
                  + juce::String (u8" 小节");

        // 宽度用字体**实测**：按"字符数 × 系数"估算差过 12px（中文尾巴被裁）。
        const juce::Font bubble_font { august::ui::UiFontOptions (10.5f, juce::Font::bold) };
        const float text_w = juce::GlyphArrangement::getStringWidth (bubble_font, detail);
        const float bubble_w = juce::jmin ((float) getWidth() - 6.0f, 16.0f + text_w);
        const float bubble_h = 16.0f;
        float bx = x + dot_r + 5.0f;
        if (bx + bubble_w > (float) getWidth() - 2.0f)
            bx = x - dot_r - 5.0f - bubble_w;   // 右边放不下就翻到左边
        bx = juce::jlimit (2.0f, juce::jmax (2.0f, (float) getWidth() - bubble_w - 2.0f), bx);
        const juce::Rectangle<float> bubble (bx, band_mid - bubble_h * 0.5f, bubble_w, bubble_h);

        g.setColour (august::ui::Theme::Current().panel_bg.withAlpha (0.98f));
        g.fillRoundedRectangle (bubble, august::ui::kCornerPanel);
        g.setColour (august::ui::Theme::Current().accent);
        g.drawRoundedRectangle (bubble.reduced (0.5f), august::ui::kCornerPanel, 1.2f);
        g.setColour (august::ui::Theme::Current().text);
        g.setFont (bubble_font);
        g.drawText (detail, bubble.reduced (6.0f, 0.0f),
                    juce::Justification::centredLeft, false);
    }
}

// 标尺上的循环标记命中（像素容差 6px；只认循环尾/循环头附近的抓取）。
// 来源 = 模型选区优先，无选区时引擎焦点循环（与绘制同一来源）。
bool TimelineComponent::HitTestLoopMarker (double ruler_x, bool& is_end) const
{
    bool on = false;
    double start_beat = 0.0, end_beat = 0.0;
    GetDisplayLoopRegion (on, start_beat, end_beat);
    if (! on)
        return false;
    const double start_x = BeatToX (start_beat) - _horizontal_scroll_x;
    const double end_x = BeatToX (end_beat) - _horizontal_scroll_x;
    constexpr double kTolerance = 6.0;
    const bool near_end = std::fabs (ruler_x - end_x) <= kTolerance;
    const bool near_start = std::fabs (ruler_x - start_x) <= kTolerance;
    // 两标记很近时优先抓尾部（否则拖不出尾巴）。
    if (near_end)
    {
        is_end = true;
        return true;
    }
    if (near_start)
    {
        is_end = false;
        return true;
    }
    return false;
}

void TimelineComponent::RulerComponent::mouseMove (const juce::MouseEvent& event)
{
    // 标记 lane 里悬停到标记旗上 = 手型光标。
    int marker_index = -1;
    const bool over_marker = event.position.y <= (float) kMarkerBandBottom
                             && _owner.HitTestRulerMarker (event.position.x,
                                                           event.position.y, marker_index);
    bool is_end = false;
    const bool over_loop = _owner.HitTestLoopMarker (event.position.x, is_end);
    int tempo_index = -1;
    const bool over_tempo = _owner.HitTestTempoMarker (event.position.x, event.position.y,
                                                       tempo_index);
    // 悬停到圆点上就展开详情气泡（只重绘变化的那一次）。
    const int new_hover = over_tempo ? tempo_index : -1;
    if (new_hover != _hover_tempo_index)
    {
        _hover_tempo_index = new_hover;
        repaint();
    }
    // 光标优先级：标记旗（手型）> 速度点/选区端点（左右拉伸）> 普通。
    if (over_marker)
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    else
        setMouseCursor ((over_tempo || over_loop) ? juce::MouseCursor::LeftRightResizeCursor
                                                  : juce::MouseCursor::NormalCursor);
}

void TimelineComponent::RulerComponent::mouseExit (const juce::MouseEvent&)
{
    if (_hover_tempo_index >= 0)
    {
        _hover_tempo_index = -1;
        repaint();
    }
}

//==============================================================================
// 速度/拍号标记的命中、增删改。
//==============================================================================
bool TimelineComponent::HitTestTempoMarker (double ruler_x, double ruler_y, int& index) const
{
    index = -1;
    // 标记在标尺上是一个半径 4px 的圆点，命中区 = 圆点 + 5px 抓取余量。
    // 纵向只认标记带那一层（上半部分是小节号，不要抢走它的点击）。
    const double band_mid = ((double) kTempoMarkerBandTop + (double) kTempoMarkerBandBottom) * 0.5;
    if (std::abs (ruler_y - band_mid) > 11.0)
        return false;

    const auto& points = _model.GetTempoMap().points;
    double best_dist = 9.0;   // 最近优先（两个标记很近时不会"只认第一个"）
    for (std::size_t i = 1; i < points.size(); ++i)
    {
        const double x = BeatToX (points[i].beat) - _horizontal_scroll_x;
        const double dist = std::abs (ruler_x - x);
        if (dist <= best_dist)
        {
            best_dist = dist;
            index = (int) i;
        }
    }
    return index > 0;
}

void TimelineComponent::AddTempoMarkerAtPlayhead()
{
    // （用户："新建那个标签要在那个网格的线上，而不是只能新建在小节起始点"）：
    // 吸附到**当前网格**（可能是 1/16），落在哪根线上就插在哪一拍。
    const double beat = juce::jmax (0.0, SnapBeatToGrid (_model.GetPlayheadBeats()));
    ShowTempoMarkerDialog (beat, true);
}

void TimelineComponent::ShowTempoMarkerDialog (double beat, bool is_new)
{
    const auto& point = _model.GetTempoMap().At (beat);

    auto* dialog = new juce::AlertWindow (is_new ? juce::String (u8"插入速度 / 拍号标记")
                                                 : juce::String (u8"编辑速度 / 拍号标记"),
                                          juce::String (u8"从第 ")
                                              + juce::String (beat, beat == std::floor (beat) ? 0 : 3)
                                              + juce::String (u8" 拍起生效（第 ")
                                              + juce::String (_model.GetTempoMap().BarAt (beat).index + 1)
                                              + juce::String (u8" 小节）："),
                                          juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("bpm", juce::String (point.bpm, 2), juce::String (u8"BPM（1–999）"));
    dialog->addTextEditor ("num", juce::String (point.num), juce::String (u8"拍号分子（1–127）"));
    dialog->addTextEditor ("den", juce::String (point.den),
                           juce::String (u8"拍号分母（2 / 4 / 8 / 16）"));
    dialog->addButton (juce::String (u8"确定"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (juce::String (u8"取消"), 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::Component::SafePointer<TimelineComponent> safe (this);
    auto* callback = juce::ModalCallbackFunction::create (
        [safe, dialog, beat] (int result)
        {
            const double bpm = dialog->getTextEditorContents ("bpm").getDoubleValue();
            const int num = dialog->getTextEditorContents ("num").getIntValue();
            const int den = dialog->getTextEditorContents ("den").getIntValue();
            delete dialog;

            if (result != 1 || safe.getComponent() == nullptr)
                return;

            auto& model = safe->_model;
            model.BeginUndoTransactionIfIdle ("tempo marker");
            if (beat <= TempoMap::kEps)
            {
                // 第 1 小节 = 0 拍那一段，改的是工程根属性（与顶栏输入框同一处）。
                model.SetBpm (bpm);
                model.SetTimeSigNum (num);
                model.SetTimeSigDen (den);
            }
            else
            {
                model.SetTempoMarker (beat, bpm, num, den);
            }
            safe->_ruler.repaint();
            safe->_edit_area.repaint();
        });
    dialog->enterModalState (true, callback, false);
}

//==============================================================================
// 拍号 / 速度条目的唯一来源（标尺右键与标记 lane 右键共用）。
// · 旧实现把这几项关在 ShowTempoMarkerMenu 里，标记 lane 只能通过
// "速度 / 拍号设置…" 再开一个二级菜单 —— 用户明确要求并列显示。
// · first_id 由调用方给，避免与结构标记条目的 id 撞号。
//==============================================================================
int TimelineComponent::AddTempoMarkerMenuItems (juce::PopupMenu& menu, double beat, int first_id)
{
    const auto& points = _model.GetTempoMap().points;
    const double snapped = juce::jmax (0.0, SnapBeatToGrid (beat));

    int edit_index = -1;
    for (std::size_t i = 1; i < points.size(); ++i)
        if (std::fabs (points[i].beat - snapped) <= 1.0e-6)
            edit_index = (int) i;

    // （用户："两种标记新建的提示应该格式统一"）：位置读法收敛到
    // MarkerPositionText()，结构标记与拍号标记的新建项统一写成
    // 「新建××标记（第 N 小节第 M 拍）」
    const auto pos_text = MarkerPositionText (snapped);

    menu.addItem (first_id + 0, juce::String (u8"新建拍号标记（") + pos_text + juce::String (u8"）…"));
    if (edit_index > 0)
    {
        menu.addItem (first_id + 1, juce::String (u8"编辑这个拍号标记…"));
        menu.addItem (first_id + 2, juce::String (u8"删除这个拍号标记"));
    }
    if (points.size() > 1)
        menu.addItem (first_id + 3, juce::String (u8"删除全部拍号标记"));
    return first_id + 4;
}

// 位置读法的唯一来源（第几小节 + 小节内第几拍；不在整拍上时给小数拍）。
juce::String TimelineComponent::MarkerPositionText (double beat) const
{
    const double snapped = juce::jmax (0.0, SnapBeatToGrid (beat));
    const auto bar = _model.GetTempoMap().BarAt (snapped);
    const double beat_in_bar = snapped - bar.start;
    const bool whole_beat = std::fabs (beat_in_bar - std::round (beat_in_bar)) < 1.0e-6;
    return juce::String (u8"第 ") + juce::String (bar.index + 1)
           + juce::String (u8" 小节第 ")
           + (whole_beat ? juce::String ((int) std::round (beat_in_bar) + 1)
                         : juce::String (beat_in_bar + 1.0, 2))
           + juce::String (u8" 拍");
}

bool TimelineComponent::HandleTempoMarkerMenuResult (int result, double beat, int first_id)
{
    if (result < first_id || result >= first_id + 4)
        return false;

    const double snapped = juce::jmax (0.0, SnapBeatToGrid (beat));
    auto& model = _model;
    switch (result - first_id)
    {
        case 0:
            ShowTempoMarkerDialog (snapped, true);
            break;
        case 1:
            ShowTempoMarkerDialog (snapped, false);
            break;
        case 2:
            model.BeginUndoTransactionIfIdle ("tempo marker");
            model.RemoveTempoMarker (snapped);
            _ruler.repaint();
            _edit_area.repaint();
            break;
        case 3:
            // （用户："给删除全部拍号标记加个确认弹窗"）：不可撤销感很强的
            // 批量操作，先问一句。菜单回调里弹异步框，回调再动模型。
            {
                juce::Component::SafePointer<TimelineComponent> safe (this);
                juce::MessageBoxOptions options =
                    juce::MessageBoxOptions()
                        .withIconType (juce::MessageBoxIconType::WarningIcon)
                        .withTitle (juce::String (u8"删除全部拍号标记"))
                        .withMessage (juce::String (u8"工程里所有拍号标记都会被删除，"
                                                    "只剩第 1 小节的速度 / 拍号。\n"
                                                    "删除后仍然可以撤销。"))
                        .withButton (juce::String (u8"删除全部"))
                        .withButton (juce::String (u8"取消"));
                juce::AlertWindow::showAsync (options, [safe] (int choice)
                {
                    if (choice != 1 || safe.getComponent() == nullptr)
                        return;
                    auto& m = safe->_model;
                    m.BeginUndoTransactionIfIdle (juce::String (u8"删除全部拍号标记"));
                    for (const auto& p : m.GetTempoMarkers())
                        m.RemoveTempoMarker (p.beat);
                    safe->_ruler.repaint();
                    safe->_edit_area.repaint();
                });
            }
            break;
        default:
            break;
    }
    return true;
}

void TimelineComponent::ShowTempoMarkerMenu (double beat)
{
    juce::PopupMenu menu;
    menu.addSectionHeader (juce::String (u8"速度 / 拍号标记"));
    AddTempoMarkerMenuItems (menu, beat, 1);

    // （用户："现在不能改拍轴/秒轴"）：标尺刻度切换。
    // 放在这个菜单里是因为它是标尺右键的主入口；id 用 20/21，避开标记菜单的 1..4。
    menu.addSeparator();
    menu.addSectionHeader (juce::String (u8"标尺刻度"));
    menu.addItem (20, juce::String (u8"小节 / 拍"), true,
                  _ruler_scale == RulerScale::kBeats);
    menu.addItem (21, juce::String (u8"秒 / 时间"), true,
                  _ruler_scale == RulerScale::kSeconds);

    juce::Component::SafePointer<TimelineComponent> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [safe, beat] (int result)
                        {
                            if (safe.getComponent() == nullptr || result <= 0)
                                return;
                            if (result == 20)
                            {
                                safe->SetRulerScale (RulerScale::kBeats);
                                return;
                            }
                            if (result == 21)
                            {
                                safe->SetRulerScale (RulerScale::kSeconds);
                                return;
                            }
                            safe->HandleTempoMarkerMenuResult (result, beat, 1);
                        });
}

void TimelineComponent::SetRulerScale (RulerScale scale)
{
    if (_ruler_scale == scale)
        return;
    _ruler_scale = scale;
    // 轴切换改变的是**整个横轴映射**（不只是标尺文字）——
    // 片段/网格/播放头都走 BeatToX，编辑区宽度也要按新映射重算。
    UpdateEditAreaSize();
    _ruler.repaint();
    _edit_area.repaint();
}

//==============================================================================
// 结构标记右键菜单（重命名 / 换识别色 / 删除）。
// showMenuAsync + SafePointer（菜单关闭走异步；回调里写模型，写完只重绘）。
//==============================================================================
void TimelineComponent::ShowMarkerContextMenu (int marker_index)
{
    const auto markers = _model.GetMarkers();
    if (marker_index < 0 || marker_index >= (int) markers.size())
        return;
    const auto& marker = markers[(std::size_t) marker_index];
    const int marker_id = marker.id;
    const double beat = marker.beat;

    juce::PopupMenu menu;
    menu.addSectionHeader (juce::String (u8"结构标记"));
    menu.addItem (1, juce::String (u8"重命名…"));
    menu.addSeparator();
    for (int c = 0; c < kNumMarkerColours; ++c)
        menu.addItem (10 + c, juce::String (u8"颜色 ") + juce::String (c + 1),
                      true, c == marker.colour_index);
    menu.addSeparator();
    menu.addItem (2, juce::String (u8"删除标记"));

    juce::Component::SafePointer<TimelineComponent> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [safe, marker_id, beat] (int result)
                        {
                            if (safe.getComponent() == nullptr || result <= 0)
                                return;
                            if (result == 1)
                            {
                                safe->OpenMarkerRename (marker_id, beat);
                                return;
                            }
                            if (result == 2)
                            {
                                safe->_model.BeginUndoTransactionIfIdle (
                                    juce::String (u8"删除标记"));
                                safe->_model.RemoveMarker (marker_id);
                                safe->_ruler.repaint();
                                safe->_edit_area.repaint();
                                return;
                            }
                            const int colour_index = result - 10;
                            if (colour_index >= 0 && colour_index < kNumMarkerColours)
                            {
                                safe->_model.BeginUndoTransactionIfIdle (
                                    juce::String (u8"标记颜色"));
                                safe->_model.SetMarkerColour (marker_id, colour_index);
                                safe->_ruler.repaint();
                                safe->_edit_area.repaint();
                            }
                        });
}

//==============================================================================
// 标记 lane 空白处右键 —— **结构标记的唯一新建入口**。
// 用户反馈："想搞循环但老是新建结构标记"。原来标记 lane 里双击就建标记，
// 而拖循环选区也发生在这条带子上 —— 手一抖双击就多出一个标记，还会弹
// 重命名浮层，把选区手势整个吃掉。改成：双击只管拖动/定位，新建只走右键。
//==============================================================================
void TimelineComponent::ShowMarkerBandMenu (double beat)
{
    const double snapped = juce::jmax (0.0, SnapBeatToGrid (beat));

    // （用户："拍号标记不用放到二级菜单里，直接和结构标记并列即可"）：
    // 两类条目现在平铺在同一层 —— 结构标记一条 + 拍号标记若干条，
    // 不再"点『速度 / 拍号设置…』再开一个菜单"。
    juce::PopupMenu menu;
    menu.addSectionHeader (juce::String (u8"结构标记"));
    // 两种标记的新建文案统一成「新建××标记（第 N 小节第 M 拍）」。
    menu.addItem (1, juce::String (u8"新建结构标记（") + MarkerPositionText (snapped)
                         + juce::String (u8"）"));
    menu.addSeparator();
    menu.addSectionHeader (juce::String (u8"拍号标记"));
    AddTempoMarkerMenuItems (menu, beat, 10);

    juce::Component::SafePointer<TimelineComponent> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [safe, snapped, beat] (int result)
                        {
                            if (safe.getComponent() == nullptr || result <= 0)
                                return;
                            if (result == 1)
                            {
                                safe->_model.BeginUndoTransactionIfIdle (
                                    juce::String (u8"新建标记"));
                                const int new_id = safe->_model.AddMarker (snapped, juce::String(), 0);
                                safe->_ruler.repaint();
                                safe->_edit_area.repaint();
                                if (new_id > 0)
                                    safe->OpenMarkerRename (new_id, snapped);
                                return;
                            }
                            safe->HandleTempoMarkerMenuResult (result, beat, 10);
                        });
}

// 选区右键菜单（清除选区 / 播放头到选区开头）。
void TimelineComponent::ShowSelectionContextMenu()
{
    bool on = false;
    double s = 0.0, e = 0.0;
    GetDisplayLoopRegion (on, s, e);
    if (! on)
        return;
    const double start = s;

    juce::PopupMenu menu;
    menu.addSectionHeader (juce::String (u8"循环选区"));
    menu.addItem (1, juce::String (u8"清除选区"));
    menu.addItem (2, juce::String (u8"播放头到选区开头"));

    juce::Component::SafePointer<TimelineComponent> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [safe, start] (int result)
                        {
                            if (safe.getComponent() == nullptr || result <= 0)
                                return;
                            if (result == 1)
                            {
                                safe->ClearSelectionAndRepaint();
                            }
                            else if (result == 2)
                            {
                                safe->_engine.SetPlayheadBeats (start);
                                safe->_ruler.repaint();
                                safe->_edit_area.repaint();
                            }
                        });
}

void TimelineComponent::RulerComponent::mouseDown (const juce::MouseEvent& event)
{
    //--------------------------------------------------------------------------
    // 就地重命名弹层开着时，先提交收层（返回键/失焦路径兜底），
    // 本一次点击不再触发其它手势。
    //--------------------------------------------------------------------------
    if (_rename_editor != nullptr)
    {
        CloseRenameEditor (true);
        return;
    }

    //--------------------------------------------------------------------------
    // 右键：标记 lane 内点标记 = 标记菜单；速度点 = 速度/拍号菜单（原行为）；
    // 落在选区范围内 = 选区菜单（清除 / 播放头到选区头）；其余 = 速度菜单兜底。
    // 菜单一律 showMenuAsync（菜单关闭走异步）。
    //--------------------------------------------------------------------------
    if (event.mods.isPopupMenu())
    {
        // 和片段区共用同一份菜单（两份菜单的并集），
        // 不再因为点在"上半/下半"而出现两套不同条目。
        int marker_index = -1;
        _owner.HitTestRulerMarker (event.position.x, event.position.y, marker_index);
        int context_track = 0;
        for (const auto& tr : _owner._model.GetTracksTree())
        {
            const int tid = (int) tr.getProperty (kPropTrackId, 0);
            if (tid <= 0)
                continue;
            const auto type = (TrackType) (int) tr.getProperty (kPropTrackType);
            if (type == TrackType::kPattern || type == TrackType::kAutomation)
                continue;
            context_track = tid;
            break;
        }
        _owner.ShowClipContextMenu (context_track, 0,
                                    _owner.XToBeat (event.position.x
                                                    + _owner.GetHorizontalScrollX()),
                                    marker_index);
        return;
    }

    //--------------------------------------------------------------------------
    // 标记 lane（标尺最上方 20px）。
    // 双击空白 = 该拍新建标记 + 就地命名；
    // 按下标记 = 跳播放头 + 开撤销事务，按住拖 = MoveMarker（不吸附）；
    // 空白按下 = 跳播放头（单击语义），按住横向拖 = 拖出选区（松手写模型）。
    //--------------------------------------------------------------------------
    if (event.position.y <= (float) kMarkerBandBottom)
    {
        if (event.getNumberOfClicks() >= 2)
        {
            // 双击**不再新建标记**（那是拖循环选区最常按下的地方，
            // 每次双击都会多一个标记 + 弹出重命名浮层，把选区手势吃掉）。
            // 新建只走右键菜单（ShowMarkerBandMenu）。
            // （用户："双击时间轴不会把循环标记放到那了"）：双击**要**
            // 把循环区间放到这一拍 —— 标记带这是最常按的地方，旧的"只跳播放头"
            // 让这个手势在那里完全失效。这里统一成"双击 = 设循环区间"（与标尺
            // 其它位置一致），仍然不新建标记。
            _dragging_loop = false;
            _sel_drag_mode = 0;
            _owner.SeekPlayheadFromRuler (event.position.x);
            const double double_beat = _owner.SnapBeatToGrid (
                _owner.XToBeat (event.position.x + _owner.GetHorizontalScrollX()));
            const double bar = juce::jmax (0.25, _owner._engine.GuessBarLengthBeats());
            _owner.CommitSelection (double_beat, double_beat + bar);
            return;
        }

        //==========================================================================
        // （用户："循环标记部分有问题"）：循环头/尾三角旗就画在这一带的
        // 顶部（y 0..9），而标记 lane 的分支在下面**先 return** —— 结果拖旗子变成了
        // "从这一点重新拖一个选区"，尾巴永远拉不动。这里先认循环端点（细线 ±6px），
        // 再认标记旗；与双击设循环、单击跳播放头都不冲突。
        //==========================================================================
        bool loop_is_end = false;
        if (event.position.y <= 11.0f
            && _owner.HitTestLoopMarker (event.position.x, loop_is_end))
        {
            bool loop_on = false;
            double loop_s = 0.0, loop_e = 0.0;
            _owner.GetDisplayLoopRegion (loop_on, loop_s, loop_e);
            _dragging_marker = false;
            _dragging_loop = true;
            _sel_drag_mode = 1;
            _dragging_end = loop_is_end;
            _loop_drag_start = loop_s;
            _loop_drag_end = loop_e;
            return;
        }

        int marker_index = -1;
        if (_owner.HitTestRulerMarker (event.position.x, event.position.y, marker_index))
        {
            const auto markers = _owner._model.GetMarkers();
            if (marker_index < (int) markers.size())
            {
                const auto& marker = markers[(std::size_t) marker_index];
                _dragging_loop = false;
                _sel_drag_mode = 0;
                _dragging_marker = true;
                _marker_drag_id = marker.id;
                _marker_drag_beat = marker.beat;
                // 手势铁律：按下即开撤销事务，松手收尾（事务由模型在提交时收）。
                _owner._model.BeginUndoTransactionIfIdle (juce::String (u8"移动标记"));
                // 单击标记 = 播放头跳到该标记（按下即跳，拖动不冲突）。
                _owner._engine.SetPlayheadBeats (marker.beat);
                _owner._ruler.repaint();
                _owner._edit_area.repaint();
            }
            return;
        }

        // 空白：单击跳播放头（保持单击行为），按住横向拖 = 拖出选区。
        _owner.SeekPlayheadFromRuler (event.position.x);
        _dragging_loop = true;
        _sel_drag_mode = 3;
        _dragging_end = false;
        return;
    }

    _dragging_marker = false;

    // 速度/拍号标记：先于选区端点判定（它在中段，不冲突；原逻辑不动）。
    int tempo_index = -1;
    if (_owner.HitTestTempoMarker (event.position.x, event.position.y, tempo_index))
    {
        // （用户："让我可以双击变拍标记来直接打开编辑界面"）：
        // 双击 = 打开"编辑这个拍号标记"对话框；单击仍然是"按住拖动改位置"。
        if (event.getNumberOfClicks() >= 2)
        {
            _dragging_tempo = false;
            _owner.ShowTempoMarkerDialog (
                _owner._model.GetTempoMap().points[(std::size_t) tempo_index].beat, false);
            _dragging_loop = false;
            _sel_drag_mode = 0;
            return;
        }
        _dragging_tempo = true;
        _tempo_drag_beat = _owner._model.GetTempoMap().points[(std::size_t) tempo_index].beat;
        _owner._model.BeginUndoTransactionIfIdle ("tempo marker");
        _dragging_loop = false;
        _sel_drag_mode = 0;
        return;
    }
    _dragging_tempo = false;

    const double beat = _owner.SnapBeatToGrid (
        _owner.XToBeat (event.position.x + _owner.GetHorizontalScrollX()));

    // 双击（原行为）：把两个标记一起召唤到该位置，并按推断的小节长度框出一段。
    // 现在写**模型选区**（引擎由模型侧同步），不再直接调引擎。
    if (event.getNumberOfClicks() >= 2)
    {
        const double bar = _owner._engine.GuessBarLengthBeats();
        _owner.CommitSelection (beat, beat + bar);
        _dragging_loop = false;
        _sel_drag_mode = 0;
        return;
    }

    // 抓选区头/尾标记：横向拖动调整（拖拽全程只画，松手 CommitSelection）。
    bool is_end = false;
    if (_owner.HitTestLoopMarker (event.position.x, is_end))
    {
        bool on = false;
        double s = 0.0, e = 0.0;
        _owner.GetDisplayLoopRegion (on, s, e);
        _dragging_loop = true;
        _sel_drag_mode = 1;
        _dragging_end = is_end;
        _loop_drag_start = s;
        _loop_drag_end = e;
        return;
    }

    // 选区中部按下 = 准备整体移动；单击（位移 < 3px）保持"跳播放头"（原行为）。
    bool on = false;
    double s = 0.0, e = 0.0;
    _owner.GetDisplayLoopRegion (on, s, e);
    const double raw_beat = _owner.XToBeat (event.position.x + _owner.GetHorizontalScrollX());
    if (on && raw_beat > s + 1.0e-6 && raw_beat < e - 1.0e-6)
    {
        _owner.SeekPlayheadFromRuler (event.position.x);
        _dragging_loop = true;
        _sel_drag_mode = 2;
        _drag_anchor_beat = raw_beat;
        _loop_drag_start = s;
        _loop_drag_end = e;
        return;
    }

    // 选区外空白：单击跳播放头（原行为）；按住横向拖 = 拖出新的选区。
    _dragging_loop = false;
    _sel_drag_mode = 0;
    _owner.SeekPlayheadFromRuler (event.position.x);
    _dragging_loop = true;
    _sel_drag_mode = 3;
    _dragging_end = false;
}

void TimelineComponent::RulerComponent::mouseDrag (const juce::MouseEvent& event)
{
    // 重命名弹层开着时不做任何拖拽。
    if (_rename_editor != nullptr)
        return;

    const double raw_beat = _owner.XToBeat (event.position.x + _owner.GetHorizontalScrollX());

    // 拖标记旗 = MoveMarker（直接用 XToBeat 的值，不吸附；下限 0 拍）。
    if (_dragging_marker)
    {
        const double new_beat = juce::jmax (0.0, raw_beat);
        if (std::fabs (new_beat - _marker_drag_beat) > 1.0e-6)
        {
            _owner._model.MoveMarker (_marker_drag_id, new_beat);
            _marker_drag_beat = new_beat;
            _owner._ruler.repaint();
        }
        return;
    }

    // 拖速度/拍号标记 = 改它生效的位置（吸附网格，最小 1/64 拍）。
    if (_dragging_tempo)
    {
        const double snapped = juce::jmax (1.0 / 64.0, _owner.SnapBeatToGrid (raw_beat));
        if (std::fabs (snapped - _tempo_drag_beat) > 1.0e-6)
        {
            _owner._model.MoveTempoMarker (_tempo_drag_beat, snapped);
            _tempo_drag_beat = snapped;
            // 点移动了，悬停下标跟着重新算，否则详情气泡留在旧位置。
            int idx = -1;
            _owner.HitTestTempoMarker (event.position.x, event.position.y, idx);
            _hover_tempo_index = idx;
            _owner._ruler.repaint();
            _owner._edit_area.repaint();
        }
        return;
    }

    if (_dragging_loop)
    {
        // 模式 1：拖选区端点（本地锚点算新区间；压到一起 = 清除并结束拖拽）。
        if (_sel_drag_mode == 1)
        {
            const double snapped = _owner.SnapBeatToGrid (raw_beat);
            double new_start = _loop_drag_start;
            double new_end = _loop_drag_end;
            if (_dragging_end)
                new_end = juce::jmax (0.0, snapped);
            else
                new_start = juce::jmax (0.0, snapped);

            const double unit = juce::jmax (1.0e-6, _owner._model.GetGridUnitBeats());
            const double min_span = juce::jmax (1.0e-6, juce::jmin (0.05, unit * 0.5));
            if (std::fabs (new_end - new_start) < min_span)
            {
                _dragging_loop = false;
                _sel_drag_mode = 0;
                _owner.ClearSelectionAndRepaint();
                return;
            }

            // 反向拖（尾拖到头顶后面）= 交换两端，仍然是一段合法区间。
            _loop_drag_start = juce::jmin (new_start, new_end);
            _loop_drag_end = juce::jmax (new_start, new_end);
            _owner._ruler.repaint();   // 高频手势：只画不写，松手才 CommitSelection
            return;
        }

        // 模式 2：整体移动 —— 相对按下点的位移平移原区间（下限 0 拍）。
        if (_sel_drag_mode == 2)
        {
            const double delta = raw_beat - _drag_anchor_beat;
            const double shift = juce::jmax (delta, -_loop_drag_start);
            _loop_drag_start += shift;
            _loop_drag_end += shift;
            _drag_anchor_beat += shift;   // 增量式平移，避免逐帧累计误差
            _owner._ruler.repaint();
            return;
        }

        // 模式 3：空白处横向拖 = 拖出新的选区（实时画，松手写模型）。
        const double unit = juce::jmax (1.0e-6, _owner._model.GetGridUnitBeats());
        const double from = _owner.SnapBeatToGrid (_owner.XToBeat (
            event.getMouseDownX() + _owner.GetHorizontalScrollX()));
        double to = std::ceil (raw_beat / unit - 1.0e-9) * unit;
        if (std::fabs (to - from) < unit * 0.5)
            to = from + unit;
        _loop_drag_start = juce::jmin (from, to);
        _loop_drag_end = juce::jmax (from, to);
        _owner._ruler.repaint();
        return;
    }
}

void TimelineComponent::RulerComponent::mouseUp (const juce::MouseEvent& event)
{
    // 选区手势收尾 —— 位移 < 3px = 单击（播放头已在按下时跳过），
    // 不写模型；真正的拖动在这里一次性 CommitSelection（写模型，引擎自动同步）。
    if (_dragging_loop)
    {
        if (event.getDistanceFromDragStart() >= 3 && _sel_drag_mode != 0)
            _owner.CommitSelection (_loop_drag_start, _loop_drag_end);
        _dragging_loop = false;
        _sel_drag_mode = 0;
    }
    _dragging_marker = false;
    _dragging_tempo = false;
}

void TimelineComponent::RulerComponent::mouseDoubleClick (const juce::MouseEvent& event)
{
    // mouseDown 已处理双击召唤；这里保持空实现（避免重复召唤）。
    ignoreUnused (event);
}

//==============================================================================
// 标记就地重命名弹层。
// 自建 TextEditor 而不是 Label::setEditable —— 后者 enterModalState 在本项目
// 多次出现冻结问题（轨道名就地重命名踩过的坑）。
//==============================================================================
void TimelineComponent::RulerComponent::OpenRenameEditor (int marker_id,
                                                          const juce::String& current_name,
                                                          double marker_beat)
{
    CloseRenameEditor (true);

    auto editor = std::make_unique<juce::TextEditor> ("marker_rename");
    editor->setText (current_name, false);
    editor->setFont (august::ui::UiFontOptions (11.0f));
    editor->setSelectAllWhenFocused (true);
    const auto& t = august::ui::Theme::Current();
    editor->setColour (juce::TextEditor::backgroundColourId, t.panel_bg);
    editor->setColour (juce::TextEditor::outlineColourId, t.accent);
    editor->setColour (juce::TextEditor::textColourId, t.text);
    editor->setColour (juce::TextEditor::highlightColourId, t.selection.withAlpha (0.35f));
    editor->setColour (juce::TextEditor::highlightedTextColourId, t.text);
    editor->addListener (this);
    addAndMakeVisible (*editor);

    // 贴在标记旗右侧；靠右放不下就往左挪（与悬停详情气泡同一套钳制）。
    const float w = 96.0f;
    const float x = (float) (_owner.BeatToX (marker_beat) - _owner.GetHorizontalScrollX());
    float bx = x + 10.0f;
    if (bx + w > (float) getWidth() - 2.0f)
        bx = x - 10.0f - w;
    bx = juce::jlimit (2.0f, juce::jmax (2.0f, (float) getWidth() - w - 2.0f), bx);
    editor->setBounds ((int) bx, 1, (int) w, 18);

    _rename_marker_id = marker_id;
    _rename_editor = std::move (editor);
    _rename_editor->grabKeyboardFocus();
}

void TimelineComponent::RulerComponent::CloseRenameEditor (bool commit)
{
    if (_rename_editor == nullptr)
        return;
    auto editor = std::move (_rename_editor);
    const int marker_id = _rename_marker_id;
    _rename_marker_id = -1;
    const auto text = editor->getText().trim();

    // 回调铁律：不在鼠标/焦点事件栈里写模型 —— 提交走 callAsync + SafePointer；
    // 编辑器本体也等异步帧销毁，避免"在自己的 focusLost 栈里删自己"。
    juce::Component::SafePointer<TimelineComponent> safe_owner (&_owner);
    juce::MessageManager::callAsync ([safe_owner, editor = std::move (editor),
                                      marker_id, text, commit]() mutable
    {
        if (safe_owner.getComponent() == nullptr)
            return;
        if (commit && marker_id > 0 && ! text.isEmpty())
        {
            safe_owner->_model.BeginUndoTransactionIfIdle (juce::String (u8"标记重命名"));
            safe_owner->_model.SetMarkerName (marker_id, text);
            safe_owner->_ruler.repaint();
        }
    });
}

//==============================================================================
// （用户要求）：**把磁盘上的音频文件直接拖到音轨上**。
// 只接受音频扩展名（IsAudioFilePath，与文件管理器拖出时的判据同一份）。
// 落到乐器轨 / 组头行 / 空白处 ==> 不高亮、不接收（那里放不了音频片段）。
// 位置按当前网格吸附（与菜单导入一致），所以拖到哪里就落在哪一小节。
// 除音频外也接受 .mid/.midi（落到轨道上生成 MIDI 片段，用户 20）。
bool TimelineComponent::EditAreaComponent::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (const auto& path : files)
        if (IsAudioFilePath (path) || IsMidiFilePath (path))
            return true;
    return false;
}

void TimelineComponent::EditAreaComponent::fileDragEnter (const juce::StringArray& files, int x, int y)
{
    fileDragMove (files, x, y);
}

void TimelineComponent::EditAreaComponent::fileDragMove (const juce::StringArray& files, int x, int y)
{
    const auto& lanes = _owner._lanes;
    const int lane_index = LaneIndexAtY (lanes, (double) y);

    // （用户 20）：拖 .mid 时应该高亮**乐器轨**（原来只接受音频轨，
    // MIDI 拖到乐器轨上完全不亮，看起来像"拖不进来"）。
    bool dragging_midi = false;
    bool dragging_audio = false;
    for (const auto& path : files)
    {
        dragging_midi = dragging_midi || IsMidiFilePath (path);
        dragging_audio = dragging_audio || IsAudioFilePath (path);
    }

    int track_id = -1;
    if (lane_index >= 0 && lane_index < (int) lanes.size()
        && lanes[(size_t) lane_index].kind == LaneKind::kTrack)
    {
        const int candidate = lanes[(size_t) lane_index].track_id;
        const auto track = _owner._model.GetTrack (candidate);
        const auto track_type = track.isValid()
                                    ? (TrackType) (int) track.getProperty (kPropTrackType)
                                    : TrackType::kInstrument;
        // 音频轨、pattern 轨、自动化轨都接受音频片段（与右键菜单的导入项一致）。
        const bool accepts_audio = track_type == TrackType::kAudio
                                   || track_type == TrackType::kPattern
                                   || track_type == TrackType::kAutomation;
        // MIDI 落到乐器轨 / pattern 轨（建的是 MIDI 片段与音符）。
        const bool accepts_midi = track_type == TrackType::kInstrument
                                  || track_type == TrackType::kPattern;
        if ((dragging_audio && accepts_audio) || (dragging_midi && accepts_midi))
            track_id = candidate;
    }

    const double beat = juce::jmax (0.0, _owner.SnapBeatToGrid (_owner.XToBeat ((double) x)));
    if (track_id != _drag_track_id || std::fabs (beat - _drag_beat) > 1.0e-6)
    {
        _drag_track_id = track_id;
        _drag_beat = beat;
        repaint();
    }
}

void TimelineComponent::EditAreaComponent::fileDragExit (const juce::StringArray&)
{
    if (_drag_track_id != -1)
    {
        _drag_track_id = -1;
        repaint();
    }
}

void TimelineComponent::EditAreaComponent::filesDropped (const juce::StringArray& files, int x, int y)
{
    fileDragMove (files, x, y);
    const int track_id = _drag_track_id;
    _drag_track_id = -1;
    repaint();

    if (track_id <= 0)
        return;

    // 多个文件按顺序依次排在同一拍后面（并列放置会互相盖住）。
    double beat = juce::jmax (0.0, _owner.SnapBeatToGrid (_owner.XToBeat ((double) x)));
    for (const auto& path : files)
    {
        const bool is_audio = IsAudioFilePath (path);
        const bool is_midi = IsMidiFilePath (path);
        if (! is_audio && ! is_midi)
            continue;
        const juce::File file (path);
        if (! file.existsAsFile())
            continue;

        // （用户 20）：音频走解码，MIDI 走 ReadMIDIFile → 建片段 + 音符。
        // 两条路都返回片段 id，统一往后排，混着拖也不会互相盖住。
        const int new_clip = is_midi ? _owner.ImportMidiFileAt (track_id, beat, file)
                                     : _owner.AddAudioFileToTrack (track_id, beat, file);
        if (new_clip > 0)
        {
            const auto clip = _owner._model.GetClip (new_clip);
            if (clip.isValid())
                beat = (double) clip.getProperty (kPropClipStartBeat)
                       + (double) clip.getProperty (kPropClipLengthBeats);
        }
    }
}

//==============================================================================
// 三组网格线的 Path 缓存（key 变化才重建，绘制与密度解耦）。
//==============================================================================
void TimelineComponent::EditAreaComponent::EnsureGridPaths (double grid_unit,
                                                            double px_per_second,
                                                            const TempoMap& tempo_map,
                                                            juce::Rectangle<int> clip)
{
    const int w = getWidth();
    // 只给**当前可视纵向范围**建线段；上下各多留 2px，避免滚动
    // 一像素就重建整个 Path。纵向滚动时 clip 变了 → key 变化 → 自动重建。
    const int y0 = juce::jmax (0, clip.getY() - 2);
    const int y1 = juce::jmin (getHeight(), clip.getBottom() + 2);

    // 地图变了（拖标记 / 改拍号）必须重建：小节线不再等距，用取模画不出来。
    bool tempo_same = (_grid_key_tempo.size() == tempo_map.points.size());
    if (tempo_same)
    {
        for (std::size_t i = 0; i < tempo_map.points.size(); ++i)
        {
            const auto& a = _grid_key_tempo[i];
            const auto& b = tempo_map.points[i];
            if (std::fabs (a.beat - b.beat) > 1.0e-9
                || std::fabs (a.bpm - b.bpm) > 1.0e-9
                || a.num != b.num || a.den != b.den)
            {
                tempo_same = false;
                break;
            }
        }
    }

    if (_grid_key_unit == grid_unit && _grid_key_ppb == px_per_second
        && _grid_key_w == w && _grid_key_y0 == y0 && _grid_key_y1 == y1
        && tempo_same && _grid_key_curve_rev == _owner._model.GetTempoCurve().revision
        && !_grid_sub_path.isEmpty())
        return;
    _grid_key_unit = grid_unit;
    _grid_key_ppb = px_per_second;
    _grid_key_w = w;
    _grid_key_y0 = y0;
    _grid_key_y1 = y1;
    _grid_key_tempo = tempo_map.points;
    _grid_key_curve_rev = _owner._model.GetTempoCurve().revision;

    _grid_sub_path.clear();
    _grid_beat_path.clear();
    _grid_bar_path.clear();
    const float top = (float) y0, bottom = (float) y1;
    const double limit_px = (double) juce::jmax (1, w * 2);
    // 横轴是时间，遍历上限改成"这段像素对应到哪一拍"。
    const double max_beat = juce::jmax (1.0, _owner.XToBeat (limit_px));

    //--------------------------------------------------------------------------
    // 小节线：按地图一小节一小节往前走（拍号变化处长度自动换成新拍号）。
    // 顺带记下所有小节起点，下面用它把"正好落在小节线上的拍线/子网格"剔掉，
    // 否则小节线会被细线盖住、看起来像没画粗。
    //--------------------------------------------------------------------------
    std::vector<double> bar_starts;
    {
        auto bar = tempo_map.BarAt (0.0);
        for (int guard = 0; guard < 65536 && bar.start < max_beat; ++guard)
        {
            bar_starts.push_back (bar.start);
            const float x = (float) _owner.BeatToX (bar.start);
            _grid_bar_path.addLineSegment ({ x, top, x, bottom }, 1.5f);
            const auto next = tempo_map.NextBar (bar);
            if (next.start <= bar.start + 1.0e-9)
                break;   // 兜底：绝不允许死循环
            bar = next;
        }
    }

    const auto is_bar_start = [&bar_starts] (double beat)
    {
        const auto it = std::lower_bound (bar_starts.begin(), bar_starts.end(), beat - 1.0e-6);
        return it != bar_starts.end() && std::fabs (*it - beat) <= 1.0e-6;
    };

    //--------------------------------------------------------------------------
    // 网格间距跟着 BPM 走 —— BPM 越高一跳越短，屏幕上一拍越窄。
    // 窄到看不清（< 3px）就跳过这一层，否则高 BPM 段会糊成一片黑；
    // 但**小节线永远画**（上面那一组不受此限），它才是"数小节"的锚点。
    //--------------------------------------------------------------------------
    double last_x = -1.0e9;
    for (double beat = 0.0; beat < max_beat; beat += grid_unit)
    {
        const int int_beat = (int) std::round (beat);
        const bool is_beat = std::fabs (beat - int_beat) < 0.001;
        if (is_beat && is_bar_start ((double) int_beat))
            continue;
        const float x = (float) _owner.BeatToX (beat);
        if ((double) x - last_x < 3.0)
            continue;
        last_x = (double) x;
        _grid_sub_path.addLineSegment ({ x, top, x, bottom }, 1.0f);
    }
    last_x = -1.0e9;
    for (int beat = 0; (double) beat < max_beat; ++beat)
    {
        if (is_bar_start ((double) beat))
            continue;
        const float x = (float) _owner.BeatToX ((double) beat);
        if ((double) x - last_x < 3.0)
            continue;
        last_x = (double) x;
        _grid_beat_path.addLineSegment ({ x, top, x, bottom }, 1.0f);
    }
}

//==============================================================================
// 主界面鼓机格子的交互。
//==============================================================================
bool TimelineComponent::EditAreaComponent::IsDrumLaneEvent (
    const juce::MouseEvent& event, juce::ValueTree& track_out,
    int& clip_id_out, int& col_out) const
{
    const auto& lanes = _owner._lanes;
    const int idx = LaneIndexAtY (lanes, event.position.y);
    if (idx < 0 || idx >= (int) lanes.size()
        || lanes[(size_t) idx].kind != LaneKind::kTrack)
        return false;
    const auto track = _owner._model.GetTrack (lanes[(size_t) idx].track_id);
    if (! IsDrumModeTrack (track))
        return false;
    const double step = juce::jmax (0.015625, _owner._model.GetGridUnitBeats());
    const double abs_beat = _owner.XToBeat (event.position.x);
    if (abs_beat < 0.0)
        return false;
    track_out = track;
    clip_id_out = FindDrumClipId (track);
    // 鼓机格子只在鼓机片段的时间范围内生效，片段外面仍是普通时间线。
    const auto clip = clip_id_out > 0 ? _owner._model.GetClip (clip_id_out) : juce::ValueTree();
    if (! clip.isValid())
        return false;
    const double clip_start = (double) clip.getProperty (kPropClipStartBeat, 0.0);
    const double clip_end = clip_start + (double) clip.getProperty (kPropClipLengthBeats, 1.0);
    // 格子只在片段范围内；片段外（含右侧）回归普通时间线操作。
    if (abs_beat < clip_start - 1.0e-6 || abs_beat >= clip_end - 1.0e-6)
        return false;
    // 头改成片段上方的横条 —— 点在头条上是"拖片段"，不是打格子。
    {
        const int head_h = juce::jmin (12, juce::jmax (6, lanes[(size_t) idx].height / 5));
        if (event.position.y < (float) (lanes[(size_t) idx].y + head_h))
            return false;
    }
    col_out = (int) std::floor (abs_beat / step + 1.0e-6);
    return true;
}

bool TimelineComponent::EditAreaComponent::HandleDrumMouseDown (const juce::MouseEvent& event)
{
    // 双击留给原有逻辑（打开钢琴窗做精细编辑）。
    if (! event.mods.isLeftButtonDown() || event.getNumberOfClicks() > 1)
        return false;
    juce::ValueTree track;
    int clip_id = -1, col = -1;
    if (! IsDrumLaneEvent (event, track, clip_id, col))
        return false;

    const int track_id = (int) track.getProperty (kPropTrackId, 0);
    const double step = juce::jmax (0.015625, _owner._model.GetGridUnitBeats());
    const double abs_beat = (double) col * step;
    if (clip_id <= 0)
        clip_id = _owner._model.AddMIDIClip (track_id, 0.0, 16.0);
    if (clip_id <= 0)
        return true;

    auto clip = _owner._model.GetClip (clip_id);
    const double clip_start = (double) clip.getProperty (kPropClipStartBeat, 0.0);
    const double clip_len = (double) clip.getProperty (kPropClipLengthBeats, 16.0);
    if (abs_beat < clip_start - 1.0e-6 || abs_beat + step > clip_start + clip_len + 1.0e-6)
        return true;   // 片段范围之外：不打格子，也不自动延长
    // （用户："延长鼓机片段应该用拖拽末尾，而不是在后面点亮格子自动延长"）：
    // 旧实现在片段右侧点空格子会把片段自动拉长 —— 那是不可预期的副作用。
    // 现在格子必须在片段内；要变长请拖片段右缘（走 resize 路径）。

    const double rel = abs_beat - clip_start;
    const int pitch = _owner._model.GetTrackDrumPitch (track_id);
    int existing = -1;
    const auto notes = clip.getChildWithName (kNodeNotes);
    if (notes.isValid())
        for (const auto& note : notes)
        {
            // （用户："midi 鼓机的音符要可以自己输入"）：
            // 命中只看**拍位**，不再要求音高正好等于当前鼓机音高 ——
            // 改过"鼓机 MIDI 键"、或片段来自别的工程时，音高对不上会让
            // 点击既不亮格也删不掉，看起来就是"打不进去音符"。
            if (std::abs ((double) note.getProperty (kPropNoteStartBeat, 0.0) - rel) < step * 0.5)
            {
                existing = (int) note.getProperty (kPropNoteId, -1);
                break;
            }
        }

    if (existing >= 0)
    {
        _owner._model.BeginUndoTransactionIfIdle (juce::String (u8"熄灭鼓机格"));
        _owner._model.RemoveNote (clip_id, existing);
    }
    else
    {
        _owner._model.BeginUndoTransactionIfIdle (juce::String (u8"放置鼓机格"));
        // one_shot = true：一次触发完整播放，不被固定时值的 NoteOff 截断采样。
        const int id = _owner._model.AddNote (clip_id, pitch, rel, step * 0.9,
                                              0.8, true);
        if (id >= 0)
        {
            _drum_gesture.active = true;
            _drum_gesture.note_id = id;
            _drum_gesture.clip_id = clip_id;
            _drum_gesture.col = col;
            _drum_gesture.pitch = pitch;
            _drum_gesture.track_id = track_id;
            _drum_gesture.start_y = (int) event.position.y;
            _drum_gesture.start_velocity = 0.8;

            // （用户："在鼓机上放置音符也要有试听"）：
            // 音频鼓机没有乐器收 MIDI，直接播它自己的解码缓冲；MIDI 鼓机走
            // PreviewNoteOn，并在 450ms 后补一条 NoteOff（否则采样器会一直挂着）。
            if (_owner._model.IsAudioClip (clip_id))
            {
                _owner._engine.PreviewDrumCell (clip_id);
            }
            else
            {
                _owner._engine.PreviewNoteOn (track_id, pitch, 0.8f);
                juce::Component::SafePointer<EditAreaComponent> safe (this);
                juce::Timer::callAfterDelay (450, [safe, track_id, pitch]
                {
                    if (safe != nullptr)
                        safe->_owner._engine.PreviewNoteOff (track_id, pitch);
                });
            }
        }
    }
    _owner._edit_area.repaint();
    return true;   // 已消费：不再走片段拖拽 / 新建片段
}

bool TimelineComponent::EditAreaComponent::HandleDrumMouseDrag (const juce::MouseEvent& event)
{
    if (! _drum_gesture.active)
        return false;
    const double delta = ((double) _drum_gesture.start_y - event.position.y) / 120.0;
    const double v = juce::jlimit (1.0 / 127.0, 1.0,
                                   _drum_gesture.start_velocity + delta);
    const auto note = _owner._model.GetNote (_drum_gesture.note_id);
    if (note.isValid()
        && std::abs ((double) note.getProperty (kPropNoteVelocity, 0.8) - v) > 1.0e-6)
    {
        _owner._model.SetNoteVelocity (_drum_gesture.clip_id,
                                       _drum_gesture.note_id, v);
        _owner._edit_area.repaint();
    }
    return true;
}

void TimelineComponent::EditAreaComponent::HandleDrumMouseUp()
{
    if (! _drum_gesture.active)
        return;
    if (_drum_gesture.pitch >= 0 && _drum_gesture.track_id > 0)
        _owner._engine.PreviewNoteOff (_drum_gesture.track_id, _drum_gesture.pitch);
    _drum_gesture = DrumGesture{};
}

bool TimelineComponent::EditAreaComponent::HandleDrumWheel (
    const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel)
{
    if (event.mods.isCtrlDown() || event.mods.isAltDown()
        || std::abs (wheel.deltaY) < 1.0e-6)
        return false;
    juce::ValueTree track;
    int clip_id = -1, col = -1;
    if (! IsDrumLaneEvent (event, track, clip_id, col) || clip_id <= 0)
        return false;

    const double step = juce::jmax (0.015625, _owner._model.GetGridUnitBeats());
    const auto clip = _owner._model.GetClip (clip_id);
    const double clip_start = (double) clip.getProperty (kPropClipStartBeat, 0.0);
    const int pitch = _owner._model.GetTrackDrumPitch (
        (int) track.getProperty (kPropTrackId, 0));
    const double rel = (double) col * step - clip_start;
    const auto notes = clip.getChildWithName (kNodeNotes);
    if (! notes.isValid())
        return false;
    for (const auto& note : notes)
    {
        if ((int) note.getProperty (kPropNotePitch, 0) != pitch
            || std::abs ((double) note.getProperty (kPropNoteStartBeat, 0.0) - rel)
                   >= step * 0.5)
            continue;
        const double old_v = (double) note.getProperty (kPropNoteVelocity, 0.8);
        // ★ 用户实测：deltaY > 0 = 向下滚，取反保证「向上滚 = 增大」。
        const double delta = wheel.deltaY > 0.0 ? -0.05 : 0.05;
        const double v = juce::jlimit (1.0 / 127.0, 1.0, old_v + delta);
        if (std::abs (v - old_v) < 1.0e-6)
            return true;
        // 连续滚轮合成一步撤销（函数在 UI 线程，静态时间戳足够）。
        static juce::uint32 last_wheel_ms = 0;
        const auto now = juce::Time::getMillisecondCounter();
        if (last_wheel_ms == 0 || now - last_wheel_ms > 600)
            _owner._model.BeginUndoTransactionIfIdle (juce::String (u8"鼓机音量"));
        last_wheel_ms = now;
        _owner._model.SetNoteVelocity (clip_id, (int) note.getProperty (kPropNoteId, -1), v);
        _owner._edit_area.repaint();
        return true;   // 已消费：不滚动视图
    }
    return false;   // 空格子：交回原有滚动逻辑
}

void TimelineComponent::EditAreaComponent::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().canvas_bg);   // 主题画布色

    const double px_per_second = _owner.GetPixelsPerSecond();
    // （用户第 5 项）：片段特效用的播放头，整帧只取一次。
    const bool song_playing = _owner._model.IsPlaying();
    const double song_playhead = _owner._model.GetPlayheadBeats();
    const double grid_unit = _owner._model.GetGridUnitBeats();
    // 小节线按速度/拍号地图画（拍号中途变化时不再等距）。
    const auto& tempo_map = _owner._model.GetTempoMap();

    // （用户问题 1/2）：lane 的位置/高度一律来自共享的 LaneLayout，
    // 与左侧轨道栏逐行对应。折叠的绑定组成员在两侧都不占位（空间彻底取消，
    // 下面的轨道上移顶到组头下面），组头自己仍占一个半高的行。
    const auto& lanes = _owner._lanes;
    const int lane_count = (int) lanes.size();

    // 每行的 y/height（避免下面的绘制循环反复查表）。
    // 复用成员缓冲（播放时每帧一次 paint，不再每帧分配）。
    auto& lane_rects = _lane_rects_buf;
    lane_rects.clear();
    lane_rects.reserve ((size_t) lane_count);
    for (const auto& lane : lanes)
        lane_rects.push_back (juce::Rectangle<int> (0, lane.y, getWidth(), lane.height));
    const auto clip = g.getClipBounds();   // clip 外 lane 不画

    for (int i = 0; i < lane_count; ++i)
    {
        const auto& lane = lanes[(size_t) i];
        const auto& rect = lane_rects[(size_t) i];
        if (rect.getY() > clip.getBottom() || rect.getBottom() < clip.getY())
            continue;
        const bool shade_a = (i % 2) == 0;

        if (lane.kind == LaneKind::kModuleHeader)
        {
            // （用户："让轨道夹不再在编辑区中显示带颜色的长条"）：
            // 整行组色填充、5px 色条、上下彩色边框全部去掉，只留一行普通 lane
            // 底色 + 组名（左侧轨道头仍然负责显示组归属与组色）。
            const bool folded = _owner._model.IsModuleFolded (lane.module_id);
            august::ui::Theme::FillBackground (*this, g, rect.toFloat(),
                                               shade_a ? august::ui::Theme::Current().lane_a
                                                       : august::ui::Theme::Current().lane_b);
            g.setColour (august::ui::Theme::Current().dim_text.withAlpha (0.85f));
            g.setFont (august::ui::UiFontOptions (11.0f, juce::Font::bold));
            g.drawText ((folded ? juce::String (u8"\u25b8 ") : juce::String (u8"\u25be "))
                            + _owner._model.GetModuleName (lane.module_id),
                        rect.withTrimmedLeft (10).reduced (2, 0),
                        juce::Justification::centredLeft);
            continue;
        }

        const auto track = _owner._model.GetTrack (lane.track_id);
        if (! track.isValid())
            continue;

        // lane 交替色走主题
        august::ui::Theme::FillBackground (*this, g, rect.toFloat(),
                                           shade_a ? august::ui::Theme::Current().lane_a
                                                   : august::ui::Theme::Current().lane_b);

        // lane 只保留轨道色条，名称/类型等信息在左侧轨道栏展示。
        // 模块竖条：模块内轨道 lane 前侧显示模块色竖条。
        const int module_id = _owner._model.GetModuleIdOfTrack (lane.track_id);
        if (module_id > 0)
        {
            g.setColour (juce::Colour ((juce::uint32) _owner._model.GetModuleColour (module_id)));
            g.fillRect (rect.getX(), rect.getY(), 4, rect.getHeight());
            g.setColour (juce::Colour ((juce::uint32) (int) track.getProperty (kPropTrackColour)));
            g.fillRect (rect.getX() + 4, rect.getY(), 4, rect.getHeight());
        }
        else
        {
            g.setColour (juce::Colour ((juce::uint32) (int) track.getProperty (kPropTrackColour)));
            g.fillRect (rect.getX(), rect.getY(), 4, rect.getHeight());
        }

        g.setColour (kLaneBorderColour());
        g.drawHorizontalLine (lane.y, 0.0f, (float) getWidth());
    }

    //==========================================================================
    // （用户："让网格不再遮挡片段"）：网格线画在**片段之下**。
    // 原来这三组线放在 paint 末尾（片段之后画），于是每条小节线都压在片段上，
    // 波形/迷你音符被竖线切断。现在紧跟 lane 背景之后画，片段自然盖住网格。
    //==========================================================================
    // 网格线全部合并成 Path 一次描边 —— 内容宽度大 + 密网格时
    // （1/64 档可达数万条线）旧的三层 drawLine 循环会把消息线程拖死。
    EnsureGridPaths (grid_unit, px_per_second, tempo_map, clip);
    g.setColour (august::ui::Theme::Current().grid_line.darker (0.25f));
    g.strokePath (_grid_sub_path, juce::PathStrokeType (1.0f));
    g.setColour (kBeatLineColour());
    g.strokePath (_grid_beat_path, juce::PathStrokeType (1.0f));

    // 小节线再亮一档 —— 与拍线区分开，否则拍号变化（一小节 4 拍变 3 拍）
    // 在画面上看不出来。
    g.setColour (kBeatLineColour().brighter (0.45f));
    g.strokePath (_grid_bar_path, juce::PathStrokeType (1.6f));

    //--------------------------------------------------------------------------
    // 速度/拍号标记的竖线（画在网格之上、片段之下）。
    // 标尺上那个小标签只能说明"这里有个标记"，真正让人看清"从哪一刀切"的是
    // 这条贯穿所有轨道的线。
    //--------------------------------------------------------------------------
    if (tempo_map.points.size() > 1)
    {
        g.setColour (august::ui::Theme::Current().accent.withAlpha (0.45f));
        for (std::size_t i = 1; i < tempo_map.points.size(); ++i)
        {
            const float x = (float) _owner.BeatToX (tempo_map.points[i].beat);
            for (float y = 0.0f; y < (float) getHeight(); y += 6.0f)
                g.fillRect (x - 0.5f, y, 1.0f, 3.0f);
        }
    }

    // 绘制音频片段（含头部对齐线）
    for (int i = 0; i < lane_count; ++i)
    {
        const auto& lane = lanes[(size_t) i];
        if (lane.kind != LaneKind::kTrack)
            continue;
        const auto track = _owner._model.GetTrack (lane.track_id);
        if (! track.isValid())
            continue;
        const auto clips = track.getChildWithName (kNodeClips);
        // ★ 修正：**不能**在这里 `continue`。
        // 录音中的目标轨一条片段都还没有（片段要等停止录音才落盘），旧写法
        // `if (!clips.isValid()) continue;` 会把整条 lane 跳过 —— 于是新加的
        // "虚线临时片段 + 实时波形" 永远画不出来，用户看到的还是"录音时一片空白"。
        // 现在改成只给下面的片段循环加守卫，lane 其余内容照常绘制。

        const auto track_colour = juce::Colour ((juce::uint32) (int) track.getProperty (kPropTrackColour));
        // 本 lane 的纵向范围（来自共享 LaneLayout，不再假设均匀行高）。
        const int lane_top = lane.y;
        const int lane_bottom = lane.GetBottom();
        const int lane_height = lane.height;
        // 自动化曲线/关键点的绘图上下边（在 lane 内留 8px 边距）。
        const int auto_top = lane_top + 8;
        const int auto_bottom = lane_bottom - 8;

        if (clips.isValid())
        for (const auto& clip : clips)
        {
            const double start_beat = (double) clip.getProperty (kPropClipStartBeat);
            const double length_beats = (double) clip.getProperty (kPropClipLengthBeats);

            const int this_clip_id = (int) clip.getProperty (kPropClipId);
            const bool is_audio_clip = _owner._model.IsAudioClip (this_clip_id);
            const int clip_x = (int) _owner.BeatToX (start_beat);
            // 宽度跟着时间轴走（不是 length_beats * 每拍像素）。
            // · MIDI / pattern / 自动化：起止两点的像素差（跟随速度地图，BPM 高 = 窄）；
            // · 音频：按**片段自己起点 BPM** 换算的秒数画。音频不 warp，改后面的
            // BPM 标记不该让它变宽变窄 —— 宽度与引擎实际播放时长严格一致，
            // 这就是用户要的"保证音频显示不出错"。
            double clip_px = _owner.BeatToX (start_beat + length_beats)
                             - _owner.BeatToX (start_beat);
            if (is_audio_clip)
                clip_px = _owner.ComputeAudioClipWidthPx (this_clip_id);
            const int clip_w = juce::jmax (8, (int) std::lround (clip_px));

            //==========================================================================
            // （性能，"主界面有大量片段时卡"）：**视口外的片段直接跳过**。
            // 旧实现把**每一条**片段都走完整的"取属性 -> 取增益 -> 算不透明度 -> 绘制"，
            // 不管它在不在屏幕上（长工程 + 窄视口时绝大多数都在屏幕外）。
            // 先做一次区间求交，落在视口外的立刻 continue。
            //==========================================================================
            if (! juce::Rectangle<int> (clip_x, lane_top, clip_w, lane_height)
                     .intersects (g.getClipBounds()))
                continue;

            const auto clip_rect = juce::Rectangle<int> (clip_x,
                                                         lane_top + 4,
                                                         clip_w,
                                                         lane_height - 8);

            // 片段音量（，用户问题 2）：片段不透明度直接反映它的音量——
            // 拉小音量就"变淡"，但永远保留一个最低不透明度（kClipMinOpacity），
            // 绝不会完全透明（否则看不到也点不到，无法再调回来）。
            const double clip_gain = _owner._model.GetClipGain ((int) clip.getProperty (kPropClipId));
            const float clip_opacity = ProjectModel::GainToOpacity (clip_gain);
            const bool gain_adjusted = std::fabs (clip_gain - 1.0) > 1.0e-6;

            // 亮色主题下把数据色调淡，避免饱和色块压在浅色画布上。
            const auto clip_fill = august::ui::Theme::ClipFill (track_colour);
            // （用户："在主界面，片段做渐变色"）：片段底色从左上稍亮
            // 过渡到右下稍暗，保留原来的主题数据色和音量透明度语义。
            {
                const float a = clip_fill.getFloatAlpha() * clip_opacity;
                juce::ColourGradient gradient (clip_fill.brighter (0.16f).withAlpha (a),
                                               (float) clip_rect.getX(), (float) clip_rect.getY(),
                                               clip_fill.darker (0.28f).withAlpha (a),
                                               (float) clip_rect.getRight(), (float) clip_rect.getBottom(),
                                               false);
                g.setGradientFill (gradient);
                g.fillRect (clip_rect);
            }
            g.setColour (track_colour.brighter().withAlpha (clip_opacity));
            g.drawRect (clip_rect);

            // 右缘改长把手（音频/pattern 片段可拖右缘改长；
            // 自动化片段同样可拉长——片段长度 = 有效时间）。
            const auto track_type = (TrackType) (int) track.getProperty (kPropTrackType);
            if (track_type == TrackType::kAudio || track_type == TrackType::kPattern
                || track_type == TrackType::kAutomation
                // （用户："MIDI 片段也要有音频片段在尾巴的那个提示"）：
                // 就已经让 MIDI 片段可拖右缘，但把手只画给音频/pattern/
                // 自动化 —— 用户根本看不出 MIDI 也能拉长。这里补上同一条竖线。
                || (track_type == TrackType::kInstrument && _owner._model.IsMIDIClip (this_clip_id)))
            {
                g.setColour (track_colour.brighter (0.8f).withAlpha (0.9f));
                g.fillRect (clip_rect.getRight() - 4, clip_rect.getY() + 2, 2,
                            clip_rect.getHeight() - 4);
            }

            // （用户："不要在片段的开头绘制一个橙色竖线"）：删掉这条
            // 贯穿整个 lane 的片段起点对齐线。片段左缘本身已经有边线与圆角，
            // 再叠一条橙色竖线只会让每个片段看起来像"被标记过"。
            // （拖动时的吸附引导线保留，见 paint 末尾。）

            //==========================================================================
            // （用户："让在主轨道也显示音频轨道上音频片段的波形"）：
            // 音频片段原来只画一个色块 + 文件名，完全看不出内容/静音/强弱。
            // 现在在片段内部画**峰值包络**（引擎在解码时算好缓存，这里只查表），
            // 并且与"源内偏移/片段长度"对齐 —— 切开过的右半段画的是它自己那一段。
            // 上半 13px 留给文件名（否则文字压在波形上看不清）。
            //==========================================================================
            int name_height = clip_rect.getHeight();
            if (is_audio_clip)
            {
                name_height = juce::jmin (13, clip_rect.getHeight());
                const auto wave_area = clip_rect.withTrimmedTop (name_height).reduced (1, 1);
                const auto peaks = _owner._engine.GetClipPeaks (this_clip_id);

                if (peaks != nullptr && peaks->size() >= 4 && wave_area.getHeight() > 3)
                {
                    const int columns = (int) peaks->size() / 2;
                    const double sample_rate = _owner._engine.GetDecodedClipSampleRate (this_clip_id);

                    // 源缓冲总长（用于把"拍"换算到包络下标）。
                    const double buffer_samples = _owner._engine.GetDecodedClipSampleLength (this_clip_id);
                    const double offset_beats = _owner._model.GetClipSourceOffsetBeats (this_clip_id);
                    // （用户定稿）：波形取源的方式也随**音频模式**变 ——
                    // · none：读指针走真实秒（与引擎同一公式），波形不能按拍缩放；
                    // · wsola/tape：音频被拉满整个拍跨，源位置 = 跨内比例 × 全长。
                    // 旧实现一律用"拍 × 变速倍率 × 每拍样本"，BPM 一变波形就和
                    // 真实内容错位（用户看到的就是"一听就不是原来那段"）。
                    const juce::String audio_mode_name
                        = _owner._model.GetClipAudioMode (this_clip_id);
                    const bool fixed_speed = (audio_mode_name == "none");
                    const auto& wave_curve = _owner._model.GetTempoCurve();
                    const double clip_start_seconds = wave_curve.SecondsAt (start_beat);
                    const double clip_seconds = (sample_rate > 1.0 && buffer_samples > 1.0)
                        ? buffer_samples / sample_rate
                        : length_beats * 60.0
                              / juce::jmax (20.0, _owner._model.GetBpmAtBeat (start_beat));
                    const double offset_seconds
                        = offset_beats * 60.0
                          / juce::jmax (20.0, _owner._model.GetBpmAtBeat (start_beat));

                    if (buffer_samples > 1.0 && sample_rate > 1.0)
                    {
                        const float mid_y = (float) wave_area.getCentreY();
                        const float half_h = (float) wave_area.getHeight() * 0.5f - 1.0f;
                        // 波形用"亮白半透明"叠在轨道色块上：轨道色做底、波形做内容，
                        // 两者不会糊成一片（试过直接用轨道色 brighter，几乎看不见）。
                        g.setColour (august::ui::Theme::ReadableTextOn (clip_fill)
                                          .withAlpha (0.62f * clip_opacity));

                        const int x0 = juce::jmax (wave_area.getX(), g.getClipBounds().getX());
                        const int x1 = juce::jmin (wave_area.getRight(), g.getClipBounds().getRight());
                        for (int px = x0; px < x1; ++px)
                        {
                            // 屏幕 x -> 片段内拍 -> 源采样 -> 包络列区间。
                            // 一个像素通常盖住多列（包络 2048 列、片段可能只有几十像素），
                            // 取**区间内的极值**才不会画出上下跳的锯齿。
                            // 一个像素盖多少拍不再固定（BPM 高 = 少），
                            // 直接问时间轴这一像素跨到哪一拍。
                            const double abs_a = _owner.XToBeat ((double) px);
                            const double abs_b = _owner.XToBeat ((double) px + 1.0);
                            double src_a = 0.0;
                            double src_b = 0.0;
                            if (fixed_speed)
                            {
                                // 不变速：片段内真实秒 × 采样率（+ 源内偏移）。
                                src_a = (wave_curve.SecondsAt (abs_a) - clip_start_seconds
                                         + offset_seconds) * sample_rate;
                                src_b = (wave_curve.SecondsAt (abs_b) - clip_start_seconds
                                         + offset_seconds) * sample_rate;
                            }
                            else
                            {
                                // 变速：整个源被拉伸/压缩进这个拍跨，按跨内比例取源。
                                const double fa = juce::jlimit (
                                    0.0, 1.0, (abs_a - start_beat) / juce::jmax (1.0e-9, length_beats));
                                const double fb = juce::jlimit (
                                    0.0, 1.0, (abs_b - start_beat) / juce::jmax (1.0e-9, length_beats));
                                src_a = (offset_seconds + fa * clip_seconds) * sample_rate;
                                src_b = (offset_seconds + fb * clip_seconds) * sample_rate;
                            }
                            if (src_b <= 0.0 || src_a >= buffer_samples)
                                continue;   // 超出源文件（片段被拉长）：留空，别画假波形

                            const int col_a = juce::jlimit (
                                0, columns - 1,
                                (int) (juce::jmax (0.0, src_a) / buffer_samples * (double) columns));
                            const int col_b = juce::jlimit (
                                col_a + 1, columns,
                                (int) (juce::jmin (buffer_samples, src_b) / buffer_samples
                                       * (double) columns));

                            float lo = 0.0f;
                            float hi = 0.0f;
                            for (int col = col_a; col < col_b; ++col)
                            {
                                lo = juce::jmin (lo, (*peaks)[(size_t) col * 2]);
                                hi = juce::jmax (hi, (*peaks)[(size_t) col * 2 + 1]);
                            }

                            const float y_top = mid_y - juce::jlimit (-1.0f, 1.0f, hi) * half_h;
                            const float y_bot = mid_y - juce::jlimit (-1.0f, 1.0f, lo) * half_h;
                            g.drawVerticalLine (px, y_top, juce::jmax (y_top + 1.0f, y_bot));
                        }
                    }
                }
            }

            // （用户："automation 片段上 automation 字样和参数名重叠了，
            // 把这个字样删掉"）：
            // ★ 真因：自动化片段创建时 kPropClipFileName 被写成固定串 "Automation"，
            // 这里照常规片段画一遍名字；随后「自动化片段」分支又把**目标参数名**
            // 画在**同一个** clip_rect.reduced(6,0) + centredLeft 上 —— 两段文字
            // 完全重叠，看起来就是一堆重影。
            // 自动化片段的标题 = 目标参数名（下面那个分支负责），所以这里跳过。
            const int clip_id_for_name = (int) clip.getProperty (kPropClipId);
            const bool is_automation_clip = _owner._model.IsAutomationClip (clip_id_for_name);

            // take 信息**提前**算 —— 名字与左上角徽章必须共用同一份几何，
            // 否则名字永远被徽章压住（第一版就是这样：徽章盖掉了文件名的头几个字）。
            const int clip_take_count
                = is_audio_clip ? _owner._model.GetClipTakeCount (clip_id_for_name) : 0;
            const int clip_active_take
                = clip_take_count > 0 ? _owner._model.GetClipActiveTake (clip_id_for_name) : -1;
            juce::String take_badge_text;
            int take_badge_w = 0;
            if (clip_take_count > 0)
            {
                const int take_total = clip_take_count + 1;   // 主音频算第 1 个
                take_badge_text
                    = clip_active_take < 0
                          ? juce::String (u8"主 1/") + juce::String (take_total)
                          : juce::String ("T") + juce::String (clip_active_take + 2)
                                + juce::String ("/") + juce::String (take_total);
                const juce::Font measure_font (august::ui::UiFontOptions (10.0f));
                take_badge_w
                    = juce::jmax (18, measure_font.getStringWidth (take_badge_text) + 8);
            }

            if (! is_automation_clip)
            {
                const auto file_name = clip.getProperty (kPropClipFileName).toString();
                // active take ≠ 主音频时名字前加 ◆（take 已切换的视觉
                // 提示，颜色不改）—— 照轨道行 ❄ 前缀同一"前缀"模式。
                g.setColour (august::ui::Theme::ReadableTextOn (clip_fill)
                                  .withAlpha (0.9f * clip_opacity));
                g.setFont (juce::FontOptions (is_audio_clip ? 10.5f : 11.0f));
                auto name_area = is_audio_clip ? clip_rect.withHeight (name_height).reduced (6, 0)
                                               : clip_rect.reduced (6, 0);
                if (take_badge_w > 0)   // 给左上角徽章让位（徽章 x=+2，右侧留 3px）
                    name_area.setLeft (juce::jmax (name_area.getX(),
                                                   clip_rect.getX() + 2 + take_badge_w + 3));
                const juce::String shown_name = clip_active_take >= 0
                    ? juce::String (u8"◆ ") + file_name : file_name;
                g.drawText (shown_name, name_area, juce::Justification::centredLeft);
            }

            // （用户："在未能成功加载的音频片段右上角标红色感叹号"）：
            // 解码失败的片段（文件被移走/损坏）只显示一片空白，用户无从判断。
            if (is_audio_clip && _owner._engine.IsAudioClipFailedToLoad (clip_id_for_name))
            {
                const float d = 13.0f;
                const juce::Rectangle<float> badge ((float) clip_rect.getRight() - d - 2.0f,
                                                    (float) clip_rect.getY() + 1.0f, d, d);
                const auto& th = august::ui::Theme::Current();
                g.setColour (th.danger);
                g.fillEllipse (badge);
                g.setColour (august::ui::Theme::ReadableTextOn (th.danger));
                g.setFont (juce::Font (august::ui::UiFontOptions (10.0f)).boldened());
                g.drawText ("!", badge.toNearestInt(), juce::Justification::centred);
            }

            //==========================================================================
            // take 角标（comping 前半）。有 take 的音频片段在**左上角**
            // 画一个小徽章：T2/3 = 当前是第 2 个 take（主音频算第 1 个，共 3 个可
            // 选项）；active = -1 显示「主 1/3」。照轨道行 ❄ 前缀的
            // "名字前缀/角标"模式：只读模型计数，不造状态。
            // theme-ok：底色/文字全部走 Theme 槽位（accent / ReadableTextOn），
            // 无裸 Colour(0x…)。
            //==========================================================================
            if (take_badge_w > 0)
            {
                const auto& th = august::ui::Theme::Current();
                const int badge_h = 14;
                const juce::Font badge_font (august::ui::UiFontOptions (10.0f));
                g.setFont (badge_font);
                const auto take_badge = clip_rect.toFloat()
                                            .removeFromTop ((float) badge_h)
                                            .removeFromLeft ((float) take_badge_w)
                                            .translated (2.0f, 2.0f);
                g.setColour (th.accent);
                g.fillRoundedRectangle (take_badge, august::ui::kCornerPanel);
                g.setColour (august::ui::Theme::ReadableTextOn (th.accent));
                g.drawText (take_badge_text, take_badge.toNearestInt(),
                            juce::Justification::centred);
            }

            //==========================================================================
            // （用户定稿）：音频片段**右上角**画时间基准模式角标。
            // wsola（默认）= 变速不变调 → 不画（每个片段都挂标签太吵）；
            // tape = 变速变调 → "变"；none = 不变速 → "原"。
            // 几何/字体/配色照 take 徽章（左上角）：measure_font 测宽 →
            // jmax(18, 字宽+8)；高 14；圆角 4；半透明底 + ReadableTextOn 文字。
            // 片段太窄/太矮时不画（糊成一团）；解码失败时给右上角红色 "!" 让位。
            //==========================================================================
            int audio_mode_badge_w = 0;
            if (is_audio_clip && clip_rect.getWidth() >= 40 && clip_rect.getHeight() >= 14)
            {
                const juce::String cur_audio_mode
                    = _owner._model.GetClipAudioMode (clip_id_for_name);
                juce::String mode_badge_text;
                if (cur_audio_mode == "tape")
                    mode_badge_text = juce::String (u8"变");
                else if (cur_audio_mode == "none")
                    mode_badge_text = juce::String (u8"原");

                if (mode_badge_text.isNotEmpty())
                {
                    const auto& th = august::ui::Theme::Current();
                    const juce::Font measure_font (august::ui::UiFontOptions (10.0f));
                    audio_mode_badge_w
                        = juce::jmax (18, measure_font.getStringWidth (mode_badge_text) + 8);
                    // 解码失败的红色 "!" 也占右上角（右缘 15px 内），让开它。
                    const float right_inset
                        = _owner._engine.IsAudioClipFailedToLoad (clip_id_for_name) ? 17.0f
                                                                                   : 2.0f;
                    const auto mode_badge = juce::Rectangle<float> (
                        (float) clip_rect.getRight() - right_inset - (float) audio_mode_badge_w,
                        (float) clip_rect.getY() + 2.0f,
                        (float) audio_mode_badge_w,
                        14.0f);
                    g.setFont (measure_font);
                    g.setColour (th.accent.withAlpha (0.55f * clip_opacity));
                    g.fillRoundedRectangle (mode_badge, august::ui::kCornerPanel);
                    g.setColour (august::ui::Theme::ReadableTextOn (th.accent)
                                     .withAlpha (0.9f * clip_opacity));
                    g.drawText (mode_badge_text, mode_badge.toNearestInt(),
                                juce::Justification::centred);
                }
            }

            // 片段音量标签（调过才显示，避免正常片段被文字淹没）：
            // 右上角显示 dB 值，与不透明度一起构成"看得见的音量"。
            if (gain_adjusted)
            {
                const auto gain_text = ProjectModel::GainToDbText (clip_gain);
                g.setFont (august::ui::UiFontOptions (10.0f));
                g.setColour (august::ui::Theme::Current().text.withAlpha (juce::jmax (0.65f, clip_opacity)));
                auto gain_area = clip_rect.reduced (6, 2);
                if (audio_mode_badge_w > 0)   // 给右上角模式角标让位
                    gain_area.setRight (gain_area.getRight() - audio_mode_badge_w - 4);
                g.drawText (gain_text, gain_area, juce::Justification::topRight);
            }

            // 选中的片段高亮边框。
            const bool selected = std::find (_owner._selected_clip_ids.begin(),
                                             _owner._selected_clip_ids.end(),
                                             (int) clip.getProperty (kPropClipId))
                                  != _owner._selected_clip_ids.end();
            if (selected)
            {
                g.setColour (kSelectionBorderColour());
                g.drawRect (clip_rect.expanded (2), 2);
            }

            // MIDI 片段：片段内部绘制迷你音符（pitch 36..96 映射到 lane 高度）。
            const auto notes = clip.getChildWithName (kNodeNotes);
            if (notes.isValid())
            {
                for (const auto& note : notes)
                {
                    const double note_start = start_beat
                                              + (double) note.getProperty (kPropNoteStartBeat);
                    const double note_len = (double) note.getProperty (kPropNoteLengthBeats);
                    const int pitch = (int) note.getProperty (kPropNotePitch);

                    const int mini_top = lane_top + 6;
                    const int mini_bottom = lane_bottom - 6;
                    // 音高越界（36..96 之外）限幅到 lane 内，避免音符画到相邻 lane。
                    const int clamped_pitch = juce::jlimit (36, 96, pitch);
                    const double y = mini_top
                                     + (96.0 - clamped_pitch) * (mini_bottom - mini_top) / 60.0;

                    //==========================================================================
                    // d（用户："录制出来的 MIDI 片段主窗口预览不是很正常"）：
                    // 录音落片段时，最后一个音符可能跨过片段右缘、负拍位的循环残差也可能
                    // 落在片段外 —— 旧实现照原样画，迷你音符会画到片段外面、压到相邻片段上，
                    // 看起来就是"预览乱了"。这里统一夹到片段矩形内（并跳过完全在外的）。
                    //==========================================================================
                    const auto raw_rect = juce::Rectangle<int> (
                        (int) _owner.BeatToX (note_start),
                        (int) y,
                        // 音符宽 = 起止两点的像素差（时间轴不再等距）。
                        juce::jmax (2, (int) std::lround (_owner.BeatToX (note_start + note_len)
                                                          - _owner.BeatToX (note_start))),
                        juce::jmax (2, (int) ((mini_bottom - mini_top) / 60.0)));
                    const auto note_rect = raw_rect.getIntersection (clip_rect);
                    if (note_rect.isEmpty())
                        continue;
                    g.setColour (track_colour.brighter (0.5f));
                    g.fillRect (note_rect);
                }
            }

            // Pattern 片段：循环边界竖线提示（片段拉长超出 pattern 循环长度时，
            // 每个循环交界处一条竖线）。
            if (_owner._model.IsPatternClip ((int) clip.getProperty (kPropClipId)))
            {
                const double loop_length = _owner._model.GetPatternLoopLength (
                    (int) clip.getProperty (kPropClipId));
                if (loop_length > 0.0)
                {
                    g.setColour (august::ui::Theme::Current().warning.withAlpha (0.9f));
                    for (double boundary = start_beat + loop_length;
                         boundary < start_beat + length_beats; boundary += loop_length)
                    {
                        const int boundary_x = (int) _owner.BeatToX (boundary);
                        if (boundary_x >= getWidth())
                            break;
                        g.drawVerticalLine (boundary_x, (float) lane_top,
                                            (float) lane_bottom);
                    }
                }
            }

            // 自动化片段（ P2-6）：绿色 + 曲线预览 + 目标标签。
            // 片段长度 = 有效时间——曲线只按片段内关键点求值；
            // 超出片段长度的关键点淡色显示（不生效）。
            if (_owner._model.IsAutomationClip ((int) clip.getProperty (kPropClipId)))
            {
                const int a_clip_id = (int) clip.getProperty (kPropClipId);
                const auto all_points = _owner._model.GetAutomationPoints (a_clip_id);
                const int curve_mode = _owner._model.GetAutomationCurveMode (a_clip_id);
                std::vector<std::pair<double, double>> points;
                for (const auto& point : all_points)
                {
                    if (point.first <= length_beats)
                        points.push_back (point);
                }
                // 预览曲线要带每段张力（与编辑器/lane 同一套求值）。
                std::vector<august::AutomationKey> auto_keys;
                std::vector<int> auto_key_ids;
                for (const auto& info : _owner._model.GetAutomationKeyInfos (a_clip_id))
                {
                    if (info.beat <= length_beats)
                    {
                        auto_keys.push_back ({ info.beat, info.value, info.tension });
                        auto_key_ids.push_back (info.id);
                    }
                }

                const auto auto_fill = august::ui::Theme::IsLight()
                                           ? juce::Colour (0x66bfe0c2)   // theme-ok: 自动化片段识别色
                                           : juce::Colour (0x6648b04a);
                g.setColour (auto_fill);
                g.fillRect (clip_rect);
                g.setColour (juce::Colour (0xff48b04a));   // theme-ok: 自动化片段识别色
                g.drawRect (clip_rect);

                if (points.size() >= 2)
                {
                    juce::Path curve;
                    constexpr int kSamples = 96;
                    for (int s = 0; s <= kSamples; ++s)
                    {
                        const double rel_beat = length_beats * s / kSamples;
                        const double value = ProjectModel::EvaluateAutomationKeys (curve_mode, auto_keys, rel_beat);
                        const float x = (float) _owner.BeatToX (start_beat + rel_beat);
                        const float y = (float) (auto_bottom - value * (auto_bottom - auto_top));
                        if (s == 0)
                            curve.startNewSubPath (x, y);
                        else
                            curve.lineTo (x, y);
                    }
                    g.setColour (juce::Colour (0xff6fcf6f));   // theme-ok: 自动化曲线识别色
                    g.strokePath (curve, juce::PathStrokeType (1.5f));
                }
                for (const auto& point : all_points)
                {
                    const float x = (float) _owner.BeatToX (start_beat + point.first);
                    const float y = (float) (auto_bottom - point.second * (auto_bottom - auto_top));
                    // 超出片段有效时间的关键点淡色显示（不生效）。
                    g.setColour (point.first <= length_beats
                                     ? august::ui::Theme::ReadableTextOn (auto_fill)
                                     : august::ui::Theme::Current().dim_text.withAlpha (0.6f));
                    g.fillEllipse (x - 3.0f, y - 3.0f, 6.0f, 6.0f);
                }

                // 片段预览里也标出段中点的渐变控制点（纯视觉；
                // 时间轴上的拖动是"移动片段"，编辑渐变走双击进编辑器）。
                if (curve_mode != 0 && clip_rect.getWidth() > 48.0f)
                {
                    for (size_t i = 0; i + 1 < auto_keys.size(); ++i)
                    {
                        august::ui::AutomationTensionHandle handle;
                        if (! august::ui::MakeAutomationTensionHandle (auto_keys[i], auto_keys[i + 1],
                                                                      auto_key_ids[i], handle))
                            continue;
                        const float hx = (float) _owner.BeatToX (start_beat + handle.mid_beat);
                        const float hy = (float) (auto_bottom - handle.mid_value
                                                  * (auto_bottom - auto_top));
                        juce::Path diamond;
                        const float r = 2.5f;
                        diamond.startNewSubPath (hx, hy - r);
                        diamond.lineTo (hx + r, hy);
                        diamond.lineTo (hx, hy + r);
                        diamond.lineTo (hx - r, hy);
                        diamond.closeSubPath();
                        g.setColour (august::ui::Theme::ReadableTextOn (auto_fill).withAlpha (0.8f));
                        g.fillPath (diamond);
                    }
                }

                const juce::String target = _owner._model.GetAutomationTarget (a_clip_id);
                g.setColour (august::ui::Theme::ReadableTextOn (auto_fill));
                g.setFont (august::ui::UiFontOptions (11.0f));
                g.drawText (target.isNotEmpty() ? target : juce::String (u8"自动化（未绑定）"),
                            clip_rect.reduced (6, 0), juce::Justification::centredLeft);
            }

            //==========================================================================
            // （用户第 5 项："给主界面的播放头经过片段加上类似音符的效果"）
            // · 刚碰到开头：整个片段猛地变亮，随后按拍位距离渐回正常；
            // · 经过中间：已扫过的部分留白色拖影（越靠播放头越白）；
            // · 播放头右侧一小段被"照亮"（40px，远小于拖影）；
            // · 离开：拖影按 exp(-超出拍数/0.45) 快速淡出（加快）。
            // ★ 纯几何无状态：时间线播放中每 30Hz 整片重绘，没有"视口裁剪跳过
            // 状态更新"的问题；快速拖动播放头不会残留旧白影。
            // ★ ScopedSaveState + reduceClipRegion：与同一条纪律，
            // 分层绘制绝不污染共用 Graphics 的状态，也不会画到片段外面。
            // ★ 性能：只处理播放头附近的片段，每个最多 3 次填充。
            //==========================================================================
            //======================================================================
            // （用户"中途暂停/离开片段拖尾不要立即消失"）：
            // 暂停后特效不再瞬间消失 —— 记下暂停时刻，之后 1.4s 内按 exp(-t/700ms)
            // 继续画并整体淡出。_fx_stop_ms 在 timerCallback 里维护（见下）。
            //======================================================================
            const double now_ms = juce::Time::getMillisecondCounterHiRes();
            float hold_fade = 1.0f;
            if (! song_playing)
            {
                if (_owner._fx_stop_ms <= 0.0)
                    _owner._fx_stop_ms = now_ms;
                hold_fade = (float) std::exp (- (now_ms - _owner._fx_stop_ms) / 700.0);
            }

            if ((song_playing || hold_fade > 0.01f) && std::isfinite (song_playhead)
                && clip_rect.getWidth() >= 2 && clip_rect.getHeight() >= 2
                && song_playhead >= start_beat
                && song_playhead < start_beat + length_beats + 4.0)
            {
                const int right = clip_rect.getRight();
                const int left = clip_rect.getX();
                const double end_beat = start_beat + length_beats;
                const double ph_x = _owner.BeatToX (song_playhead);
                int trail_x = std::isfinite (ph_x)
                    ? juce::jlimit (left, right, (int) juce::jlimit (-1.0e6, 1.0e6, ph_x))
                    : left;
                float fade = 1.0f;

                if (song_playhead >= end_beat)
                {
                    // 离开：拖影停在片段右端，只按"越过终点的拍数"淡出。
                    trail_x = right;
                    fade = (float) std::exp (-(song_playhead - end_beat) / 0.45);
                }

                fade *= hold_fade;   // 暂停缓出也作用于拖影/照亮/瞬态
                if (fade > 0.01f)
                {
                    const float flash = 0.34f
                        * (float) std::exp (-(song_playhead - start_beat) / 0.55) * fade;

                    juce::Graphics::ScopedSaveState fx_state (g);
                    g.reduceClipRegion (clip_rect);

                    // 浅色主题下白色拖影/照亮几乎看不见，改用主题主文字色。
                    const juce::Colour white (august::ui::Theme::Current().text);

                    // ① 白色拖影：（用户"片段的拖尾有点长了"）——
                    // 不再从片段起点一路铺到播放头，只保留播放头**前 3 拍**的渐变
                    // （拖太长会把整条片段糊成一片白，反而看不出"经过"的感觉）。
                    // 3 拍在屏幕上有多少像素由**当前播放头处**的 BPM 决定。
                    const int trail_span = juce::jmax (1, (int) std::lround (
                        _owner.BeatToX (song_playhead)
                            - _owner.BeatToX (juce::jmax (0.0, song_playhead - 3.0))));
                    int trail_left = left;
                    if (song_playhead < end_beat)
                        trail_left = juce::jmax (left, trail_x - trail_span);
                    const int trail_w = trail_x - trail_left;
                    if (trail_w > 1)
                    {
                        // （用户"最边缘 alpha 应该是完全透明"）：
                        // 远端从 0.05 改成 0.0 —— 渐变两端都全透明，与片段本体无缝。
                        juce::ColourGradient gr (white.withAlpha (0.0f * fade),
                                                 (float) trail_left, 0.0f,
                                                 white.withAlpha (0.42f * fade),
                                                 (float) trail_x, 0.0f, false);
                        g.setGradientFill (gr);
                        g.fillRect (trail_left, clip_rect.getY(), trail_w, clip_rect.getHeight());
                    }

                    // ② 照亮：播放头右侧一小段，距离远小于拖影。
                    const int glow_w = juce::jmin (40, right - trail_x);
                    if (glow_w > 1)
                    {
                        juce::ColourGradient gr (white.withAlpha (0.20f * fade),
                                                 (float) trail_x, 0.0f,
                                                 white.withAlpha (0.0f),
                                                 (float) (trail_x + glow_w), 0.0f, false);
                        g.setGradientFill (gr);
                        g.fillRect (trail_x, clip_rect.getY(), glow_w, clip_rect.getHeight());
                    }

                    // ③ 触碰瞬态：整块变亮后慢慢回到正常。
                    if (flash > 0.004f)
                    {
                        g.setColour (white.withAlpha (flash));
                        g.fillRect (clip_rect);
                    }
                }
            }
        }

        //======================================================================
        // （用户："录音时要显示一个虚线构成的片段并也显示波形"）：
        // 录音中在目标轨上画一个**虚线框**的临时片段 + 实时峰值波形。
        // 旧实现录完才出现片段 —— 录音途中时间轴一片空白，用户不知道有没有录上、
        // 录到哪了、电平多大。虚线 = "这个片段还没落盘，停止后才会变成实心"。
        // 宽度按**真实秒**展开（与 none 片段同一规则），所以 BPM 变了也不会骗人。
        //======================================================================
        if (_owner._engine.IsRecordingAudio()
            && _owner._engine.GetAudioRecordTargetTrack()
                   == (int) track.getProperty (kPropTrackId))
        {
            const double rec_start_beat = _owner._engine.GetAudioRecordStartBeat();
            const int rec_samples = _owner._engine.GetAudioRecordedSampleCount();
            const double rec_sr = juce::jmax (8000.0, _owner._engine.GetDeviceSampleRate());
            const double rec_seconds = (double) rec_samples / rec_sr;

            double rec_px = 0.0;
            if (_owner.GetRulerScale() == TimelineComponent::RulerScale::kSeconds)
            {
                rec_px = rec_seconds * _owner.GetPixelsPerSecond();
            }
            else
            {
                const auto& rec_curve = _owner._model.GetTempoCurve();
                const double rec_end_beat = rec_curve.BeatAtSeconds (
                    rec_curve.SecondsAt (rec_start_beat) + rec_seconds);
                rec_px = _owner.BeatToX (rec_end_beat) - _owner.BeatToX (rec_start_beat);
            }

            const int rec_x = (int) std::lround (_owner.BeatToX (rec_start_beat));
            const int rec_w = juce::jmax (3, (int) std::lround (rec_px));
            const auto rec_rect = juce::Rectangle<int> (rec_x, lane_top + 4, rec_w,
                                                        juce::jmax (4, lane_height - 8));

            const auto& th = august::ui::Theme::Current();
            // 底色：录音红，低透明度（下面是网格，看得见"在长"）。
            g.setColour (th.danger.withAlpha (0.16f));
            g.fillRect (rec_rect);

            // 虚线边框：四条边各画一条虚线（PathStrokeType 不支持 dash，用 drawDashedLine）。
            {
                static const float kDashes[] = { 5.0f, 4.0f };
                g.setColour (th.danger.withAlpha (0.95f));
                const float l = (float) rec_rect.getX(), r = (float) rec_rect.getRight();
                const float t = (float) rec_rect.getY(), b = (float) rec_rect.getBottom();
                g.drawDashedLine ({ l, t, r, t }, kDashes, 2, 1.2f);
                g.drawDashedLine ({ r, t, r, b }, kDashes, 2, 1.2f);
                g.drawDashedLine ({ r, b, l, b }, kDashes, 2, 1.2f);
                g.drawDashedLine ({ l, b, l, t }, kDashes, 2, 1.2f);
            }

            // 实时波形（已采集部分）。列数 = 片段像素宽，一列 = 该像素内的极值。
            std::vector<float> rec_peaks;
            const int rec_columns = juce::jlimit (1, 4096, rec_w);
            _owner._engine.FillAudioRecordPeaks (rec_peaks, rec_columns);
            if ((int) rec_peaks.size() >= rec_columns * 2 && rec_rect.getHeight() > 8)
            {
                const float mid_y = (float) rec_rect.getCentreY();
                const float half_h = (float) rec_rect.getHeight() * 0.5f - 3.0f;
                g.setColour (th.danger.withAlpha (0.9f));
                const int px0 = juce::jmax (rec_rect.getX(), g.getClipBounds().getX());
                const int px1 = juce::jmin (rec_rect.getRight(), g.getClipBounds().getRight());
                for (int px = px0; px < px1; ++px)
                {
                    const int col = juce::jlimit (
                        0, rec_columns - 1,
                        (int) ((double) (px - rec_rect.getX()) / (double) rec_w * rec_columns));
                    const float lo = rec_peaks[(size_t) col * 2];
                    const float hi = rec_peaks[(size_t) col * 2 + 1];
                    const float y_top = mid_y - juce::jlimit (-1.0f, 1.0f, hi) * half_h;
                    const float y_bot = mid_y - juce::jlimit (-1.0f, 1.0f, lo) * half_h;
                    g.drawVerticalLine (px, y_top, juce::jmax (y_top + 1.0f, y_bot));
                }
            }

            // 读数按录音底色自动取黑/白（原来写死白色，浅色下只有 1.5:1）。
            g.setColour (august::ui::Theme::ReadableTextOn (
                august::ui::Theme::Current().lane_b.interpolatedWith (
                    august::ui::Theme::Current().danger, 0.16f)));
            g.setFont (august::ui::UiFontOptions (10.0f));
            g.drawText (juce::String (u8"● 录音中 ") + juce::String (rec_seconds, 1) + "s",
                        rec_rect.reduced (5, 0), juce::Justification::centredLeft, true);
        }
    }

    // 网格已移到片段之前（见 paint 开头），这里只保留覆盖层。

    // 拖拽时的吸附引导线
    if (_owner._drag_state.active)
    {
        const auto clip = _owner._model.GetClip (_owner._drag_state.clip_id);
        if (clip.isValid())
        {
            const double snapped = _owner.SnapBeatToGrid ((double) clip.getProperty (kPropClipStartBeat));
            const double x = _owner.BeatToX (snapped);
            g.setColour (kAlignLineColour());
            g.drawVerticalLine ((int) x, 0.0f, (float) getHeight());
        }
    }

    g.setColour (kLaneBorderColour());
    g.drawHorizontalLine (GetLaneListHeight (lanes), 0.0f, (float) getWidth());

    if (lane_count == 0)
    {
        g.setColour (august::ui::Theme::Current().dim_text);
        g.drawText (juce::String (u8"暂无轨道"), getLocalBounds(), juce::Justification::centred);
    }

    // 框选矩形
    if (_owner._marquee_state.active)
    {
        const double left = _owner.BeatToX (juce::jmin (_owner._marquee_state.start_beat,
                                                        _owner._marquee_state.current_beat));
        const double right = _owner.BeatToX (juce::jmax (_owner._marquee_state.start_beat,
                                                         _owner._marquee_state.current_beat));
        // 行高不固定（组头半高、折叠后行数变化）：按 lane 列表取真实顶/底。
        const int first_lane = juce::jlimit (0, juce::jmax (0, lane_count - 1),
                                             juce::jmin (_owner._marquee_state.start_lane,
                                                         _owner._marquee_state.current_lane));
        const int last_lane = juce::jlimit (0, juce::jmax (0, lane_count - 1),
                                            juce::jmax (_owner._marquee_state.start_lane,
                                                        _owner._marquee_state.current_lane));
        const int top = lane_count > 0 ? lanes[(size_t) first_lane].y : 0;
        const int bottom = lane_count > 0 ? lanes[(size_t) last_lane].GetBottom() : 0;

        g.setColour (kSelectionColour());
        g.fillRect ((float) left, (float) top, (float) (right - left), (float) (bottom - top));
        g.setColour (kSelectionBorderColour());
        g.drawRect ((float) left, (float) top, (float) (right - left), (float) (bottom - top));
    }

    // 拖放高亮（某个音轨会接收这个音频文件时）。
    if (_drag_track_id > 0)
    {
        const int lane_index = FindLaneIndexForTrack (lanes, _drag_track_id);
        if (lane_index >= 0)
        {
            const auto& lane = lanes[(size_t) lane_index];
            g.setColour (august::ui::Theme::Current().success.withAlpha (0.22f));
            g.fillRect (0, lane.y, getWidth(), lane.height);
            g.setColour (august::ui::Theme::Current().success);
            g.drawRect (0, lane.y, getWidth(), lane.height, 2);
            // 落点竖线（吸附后的拍位置）。
            const float drop_x = (float) _owner.BeatToX (_drag_beat);
            g.fillRect (drop_x - 1.0f, (float) lane.y, 2.5f, (float) lane.height);
        }
    }

    //==========================================================================
    // 鼓机模式的格子**直接画在主界面 lane 上**（不再开单独窗口）。
    // ★ 缩放小时的性能保护：
    // ① 只遍历可视区 [first_col, last_col)，列数上限 6000；
    // ② 格宽 < 5px 完全不画空格子/网格线/数字，只画点亮的格子；
    // ③ 空格子用 RectangleList 一次批量填充，亮格才逐个画（数量 = 节奏点数）；
    // ④ 每帧只读一次 Notes，按可视列裁剪后存进 map。
    //==========================================================================
    {
        const double step_beats = juce::jmax (0.015625, grid_unit);
        // 格子宽不再是常量（BPM 高 = 窄）。这里用 0 拍处估一个值只做
        // "要不要画细节/空格子"的阈值判断，真正的每格宽度按 BeatToX 逐格算。
        const double cell_w = juce::jmax (0.5, _owner.BeatToX (step_beats)
                                                - _owner.BeatToX (0.0));
        const auto view = g.getClipBounds();
        const int first_col = juce::jmax (0,
            (int) std::floor (_owner.XToBeat ((double) view.getX()) / step_beats) - 1);
        const int last_col = juce::jmax (first_col,
            (int) std::ceil (_owner.XToBeat ((double) view.getRight()) / step_beats) + 1);
        const int visible_cols = last_col - first_col;
        const bool detailed = cell_w >= 14.0;
        const bool show_empty = cell_w >= 5.0;
        const auto& t = august::ui::Theme::Current();

        if (visible_cols > 0 && visible_cols < 6000)
        for (int i = 0; i < lane_count; ++i)
        {
            const auto& lane = lanes[(size_t) i];
            if (lane.kind != LaneKind::kTrack)
                continue;
            const auto track = _owner._model.GetTrack (lane.track_id);
            if (! IsDrumModeTrack (track))
                continue;

            const int clip_id = FindDrumClipId (track);
            const auto clip = clip_id > 0 ? _owner._model.GetClip (clip_id) : juce::ValueTree();
            const double clip_start = clip.isValid()
                ? (double) clip.getProperty (kPropClipStartBeat, 0.0) : 0.0;
            const int pitch = _owner._model.GetTrackDrumPitch (lane.track_id);
            // 格子只画在鼓机片段范围内，片段之外保留普通片段/空白。
            const double clip_end = clip.isValid()
                ? clip_start + (double) clip.getProperty (kPropClipLengthBeats, 1.0) : 0.0;
            const int drum_first_col = clip.isValid()
                ? juce::jmax (first_col, (int) std::ceil (clip_start / step_beats - 1.0e-6))
                : first_col;
            const int drum_last_col = clip.isValid()
                ? juce::jmin (last_col, (int) std::ceil (clip_end / step_beats - 1.0e-6))
                : first_col;
            const int drum_x0 = clip.isValid() ? (int) _owner.BeatToX (clip_start) : 0;
            const int drum_x1 = clip.isValid() ? (int) _owner.BeatToX (clip_end) : 0;
            const auto lit = clip.isValid()
                ? CollectDrumCells (clip, pitch, step_beats, clip_start,
                                    drum_first_col, drum_last_col)
                : std::map<int, DrumCell>();

            // （用户："颜色应该跟随轨道颜色"）：格子用轨道色，不再用主题 accent。
            const auto drum_colour = juce::Colour ((juce::uint32) (int)
                track.getProperty (juce::Identifier ("colour")));
            // 鼓机视图取代片段色块：先铺底，避免空格子透出半透明片段背景。
            // 只铺片段那一截，片段外仍是正常 lane 背景。
            g.setColour (t.canvas_bg);
            g.fillRect (drum_x0, lane.y, juce::jmax (0, drum_x1 - drum_x0), lane.height);
            //==========================================================================
            // （用户："鼓机片段头放在片段上方"）：
            // 头改成片段**上方**的横条（轨道色 + 名称），整条都是拖动片段的手柄；
            // 格子区从头条下方开始。旧实现是左侧 10px 竖条，既挡住第一格、
            // 又看不出来是个"头"。
            //==========================================================================
            const int head_h = juce::jmin (12, juce::jmax (6, lane.height / 5));
            if (drum_x1 > drum_x0)
            {
                g.setColour (drum_colour.withMultipliedBrightness (0.78f));
                g.fillRect (drum_x0, lane.y, drum_x1 - drum_x0, head_h);
                const auto clip_name = clip.isValid()
                    ? clip.getProperty (kPropClipFileName, juce::String()).toString() : juce::String();
                g.setColour (august::ui::Theme::ReadableTextOn (drum_colour));
                g.setFont (august::ui::UiFontOptions (9.5f));
                g.drawText (clip_name.isNotEmpty() ? clip_name : juce::String (u8"鼓机"),
                            juce::Rectangle<int> (drum_x0 + 5, lane.y, juce::jmax (0, drum_x1 - drum_x0 - 10), head_h),
                            juce::Justification::centredLeft, false);
            }
            const int y0 = lane.y + head_h + 2;
            const int row_h = juce::jmax (6, lane.height - head_h - 4);
            juce::RectangleList<int> empty_rects;
            struct LitRect { juce::Rectangle<int> r; double v; int col; };
            std::vector<LitRect> lit_rects;
            lit_rects.reserve (lit.size());

            for (int col = drum_first_col; col < drum_last_col; ++col)
            {
                const double col_beat = (double) col * step_beats;
                const int x = (int) _owner.BeatToX (col_beat);
                const int w = juce::jmax (1, (int) _owner.BeatToX (col_beat + step_beats) - x - 2);
                if (x + w < view.getX() || x > view.getRight())
                    continue;
                const auto r = juce::Rectangle<int> (x + 1, y0, w, row_h);
                const auto found = lit.find (col);
                if (found != lit.end())
                    lit_rects.push_back ({ r, found->second.velocity, col });
                else if (show_empty)
                    empty_rects.add (r);
            }

            if (show_empty)
            {
                // 明暗主题都要能看出空格子：亮底用中灰、暗底用略亮的面板色。
                g.setColour (t.canvas_bg.getBrightness() > 0.5f
                                 ? t.grid_line.withAlpha (0.50f)
                                 : t.control_bg.brighter (0.12f));
                g.fillRectList (empty_rects);
                // 每 4 格一条小节分隔线（Path 一次描边，格宽够大才画）。
                if (cell_w >= 8.0)
                {
                    juce::Path bars;
                    for (int col = (drum_first_col / 4) * 4; col < drum_last_col; col += 4)
                    {
                        const float x = (float) _owner.BeatToX ((double) col * step_beats);
                        bars.startNewSubPath (x, (float) y0);
                        bars.lineTo (x, (float) (y0 + row_h));
                    }
                    g.setColour (drum_colour.withAlpha (0.45f));
                    g.strokePath (bars, juce::PathStrokeType (1.0f));
                }
            }

            //==========================================================================
            // （用户："鼓机也要有闪白效果，在被触发的那个位置上"）：
            // 播放头落在某一格的时间范围内 → 这一格刷白，越接近格尾越淡
            //（30Hz 定时重绘，看起来就是一次"被触发"的闪）。
            //==========================================================================
            const bool playing_now = _owner._model.IsPlaying();
            const double playhead_beat = _owner._model.GetPlayheadBeats();
            for (const auto& item : lit_rects)
            {
                g.setColour (drum_colour.withAlpha ((float) (0.35 + 0.65 * item.v)));
                if (detailed)
                    g.fillRoundedRectangle (item.r.toFloat(), august::ui::kCornerTiny);
                else
                    g.fillRect (item.r);
                if (playing_now)
                {
                    // （用户："让鼓机音符闪白缓出更久一点"）：
                    // 衰减窗口从一格放宽到三格，并改用二次曲线渐隐。
                    const double cell_start = (double) item.col * step_beats;
                    const double window = juce::jmax (1.0e-6, step_beats * 3.0);
                    if (playhead_beat >= cell_start - 1.0e-6
                        && playhead_beat < cell_start + window)
                    {
                        const double age = juce::jlimit (0.0, 1.0,
                                                        (playhead_beat - cell_start) / window);
                        const double fade = (1.0 - age) * (1.0 - age);
                        g.setColour (t.text.withAlpha ((float) (0.85 * fade)));
                        g.fillRoundedRectangle (item.r.toFloat(), august::ui::kCornerTiny);
                    }
                }
                if (! detailed)
                    continue;
                // 底部音量条 + 百分比（只有大格才画，避免缩小时的文字开销）。
                auto box = item.r;
                auto bar = box.removeFromBottom (5).reduced (2, 1).toFloat();
                g.setColour (t.window_bg.withAlpha (0.35f));
                g.fillRect (bar);
                g.setColour (t.accent);
                g.fillRect (bar.withWidth ((float) (bar.getWidth() * item.v)));
                g.setColour (t.text.getBrightness() > 0.5f ? t.window_bg : t.text);
                g.setFont (august::ui::UiFontOptions (10.0f));
                g.drawText (juce::String ((int) std::lround (item.v * 100.0)) + "%",
                            box, juce::Justification::centred, false);
            }
        }
    }

    //==========================================================================
    // （用户："组展开后下端没有加粗线表示组的范围"）。
    // 组的最后一个成员 lane 底部画一条 3px 组色粗线 —— 左侧轨道头早就有这条线，
    // 右侧编辑区一直没有，展开的组看起来"不知道到哪结束"。
    //==========================================================================
    {
        const auto& all_lanes = _owner._lanes;
        for (size_t i = 0; i < all_lanes.size(); ++i)
        {
            const auto& lane = all_lanes[i];
            if (lane.kind != LaneKind::kTrack)
                continue;
            const int mid = _owner._model.GetModuleIdOfTrack (lane.track_id);
            if (mid <= 0)
                continue;
            bool has_later_member = false;
            for (size_t j = i + 1; j < all_lanes.size(); ++j)
                if (all_lanes[j].kind == LaneKind::kTrack
                    && _owner._model.GetModuleIdOfTrack (all_lanes[j].track_id) == mid)
                {
                    has_later_member = true;
                    break;
                }
            if (has_later_member)
                continue;
            // （用户："让轨道夹的分界线还是用轨道夹的颜色"）：
            // 恢复组色，但保持 1px 细线（不铺整条彩色粗条）。
            g.setColour (juce::Colour ((juce::uint32) _owner._model.GetModuleColour (mid))
                             .withAlpha (0.95f));
            g.fillRect (0, lane.GetBottom() - 1, getWidth(), 1);

            // （用户："轨道夹上端也要有像下端一样的分界线"）：
            // 再给"第一个成员"的 lane 顶部画同一条线，组的上下边界都看得见。
            bool has_earlier_member = false;
            for (int j = (int) i - 1; j >= 0; --j)
                if (all_lanes[(size_t) j].kind == LaneKind::kTrack
                    && _owner._model.GetModuleIdOfTrack (all_lanes[(size_t) j].track_id) == mid)
                {
                    has_earlier_member = true;
                    break;
                }
            if (! has_earlier_member)
                g.fillRect (0, lane.y, getWidth(), 1);
        }
    }

    //--------------------------------------------------------------------------
    // 用户循环选区在编辑区上的高亮 —— 半透明色盖整个时间线高度 +
    // 两端 2px 竖线。绘制来源与标尺一致（模型选区优先，无选区时引擎焦点循环）。
    // 画在片段之上、播放头之下（0.10 alpha 只做"环境提示"，不挡内容）。
    //--------------------------------------------------------------------------
    {
        bool sel_on = false;
        double sel_s = 0.0, sel_e = 0.0;
        _owner.GetDisplayLoopRegion (sel_on, sel_s, sel_e);
        if (sel_on)
        {
            const float x0 = (float) _owner.BeatToX (sel_s);
            const float x1 = (float) _owner.BeatToX (sel_e);
            g.setColour (kUserLoopRegionColour());
            g.fillRect (juce::Rectangle<float> (x0, 0.0f, juce::jmax (2.0f, x1 - x0),
                                                (float) getHeight()));
            g.setColour (august::ui::Theme::Current().accent.withAlpha (0.45f));
            g.fillRect (x0 - 1.0f, 0.0f, 2.0f, (float) getHeight());
            g.fillRect (x1 - 1.0f, 0.0f, 2.0f, (float) getHeight());
        }
    }

    // 播放头始终绘制（停止时也显示暂停位置）。
    {
        const double x = _owner.BeatToX (_owner._model.GetPlayheadBeats());
        g.setColour (kPlayheadColour());
        g.fillRect ((float) x - 1.0f, 0.0f, 2.0f, (float) getHeight());
    }

    //==============================================================================
    // 循环录音提示。改判据：循环录音不再有独立开关，
    // 只要**本次录音落在循环区间里**（IsAudioLoopRecording）就显示 —— 否则
    // 旧的 IsLoopRecordEnabled()（那个菜单项已删）永远为 false，提示再也不出现。
    //==============================================================================
    if (_owner._engine.IsAudioLoopRecording() && _owner._engine.IsRecordingAudio())
    {
        const float x = (float) _owner.BeatToX (_owner._model.GetPlayheadBeats());
        const auto& th = august::ui::Theme::Current();
        const juce::String record_text = juce::String (u8"循环录音中");
        const juce::Font record_font (august::ui::UiFontOptions (11.0f));
        g.setFont (record_font);
        const float text_w = (float) record_font.getStringWidth (record_text) + 12.0f;
        auto record_box = juce::Rectangle<float> (x + 4.0f, 2.0f, text_w, 16.0f);
        if (record_box.getRight() > (float) getWidth())
            record_box.setX ((float) getWidth() - text_w - 2.0f);
        g.setColour (th.danger);
        g.fillRoundedRectangle (record_box, august::ui::kCornerPanel);
        g.setColour (august::ui::Theme::ReadableTextOn (th.danger));
        g.drawText (record_text, record_box.toNearestInt(), juce::Justification::centred);
    }
}

//==============================================================================
// 单击空白 lane 建片段的**延后执行**（双击要能被改写成设循环区间）。
//==============================================================================
void TimelineComponent::EditAreaComponent::ScheduleSpawnClip (int track_id, double beat)
{
    const int token = ++_spawn_token;
    _spawn_pending = true;
    _spawn_track_id = track_id;
    _spawn_beat = beat;

    juce::Component::SafePointer<EditAreaComponent> safe (this);
    juce::Timer::callAfterDelay (kSpawnDelayMs, [safe, token]
    {
        auto* self = safe.getComponent();
        if (self == nullptr || self->_spawn_token != token || ! self->_spawn_pending)
            return;   // 期间来了第二击（双击）/ 别的点击 → 作废
        self->RunScheduledSpawn();
    });
}

void TimelineComponent::EditAreaComponent::RunScheduledSpawn()
{
    _spawn_pending = false;
    if (_spawn_track_id <= 0)
        return;
    if (juce::Component::getCurrentlyModalComponent() != nullptr)
        return;   // 期间弹了别的对话框：不要再偷偷建片段

    const auto track = _owner._model.GetTrack (_spawn_track_id);
    if (! track.isValid())
        return;
    const auto track_type = (TrackType) (int) track.getProperty (kPropTrackType);
    const double beat = _spawn_beat;

    if (track_type == TrackType::kPattern)
        _owner.AddPatternClipAt (_spawn_track_id, beat);
    else if (track_type == TrackType::kAutomation)
        _owner.AddAutomationClipAt (_spawn_track_id, beat);
    else if (track_type == TrackType::kAudio)
        _owner.ChooseAndAddAudioClip (_spawn_track_id, beat);
    else if (track_type == TrackType::kGroup)
    {
    }
    else
        _owner.AddMIDIClipAt (_spawn_track_id, beat);
}

//==============================================================================
void TimelineComponent::EditAreaComponent::mouseDown (const juce::MouseEvent& event)
{
    // 任何新的按下都先作废上一次排着的"建片段"延时任务
    //（那时它还来得及跑，说明用户没有双击，是一次普通点击但落在了别处）。
    ++_spawn_token;
    _spawn_pending = false;

    // （用户问题 1/2）：命中检测按共享 lane 列表（行高不固定）。
    // 多选状态用 lane 下标记录，与绘制/框选保持一致。
    const auto& lanes = _owner._lanes;
    const int lane_index = LaneIndexAtY (lanes, event.position.y);
    if (lane_index < 0 || lane_index >= (int) lanes.size())
        return;

    const auto& lane = lanes[(size_t) lane_index];

    // 鼓机模式轨道的格子优先处理（点亮 / 熄灭 / 起手势）。
    if (HandleDrumMouseDown (event))
        return;

    //==========================================================================
    // （用户第 2 项）：切割模式下，左键点片段 = 在此处切开。
    // 放在所有其它手势之前 —— 切割模式下点片段不应该顺便"选中/拖动"。
    // 切点吸附到网格（与拖动/放置保持同一套吸附规则）。
    //==========================================================================
    if (_owner.IsCutActive() && event.mods.isLeftButtonDown()
        && lane.kind == LaneKind::kTrack && lane.track_id > 0)
    {
        const auto cut_track = _owner._model.GetTrack (lane.track_id);
        const double raw_beat = _owner.XToBeat (event.position.x);
        const int hit_clip_id = _owner.HitTestClip (cut_track, raw_beat);
        if (hit_clip_id > 0)
        {
            // 切割时按住 Shift = 不对齐网格，在指针处精确切。
            const double snapped = event.mods.isShiftDown() ? raw_beat
                                                            : _owner.SnapBeatToGrid (raw_beat);
            _owner._model.BeginUndoTransactionIfIdle ("split clip");
            // 音频片段"画出来比模型 lengthBeats 长"时，先把长度对齐到
            // 可见长度（含尾音），切割点落在可见范围内才不会被 SplitClipAt 拒绝。
            const double vis_len = _owner.GetClipVisualLengthBeats (hit_clip_id);
            const double cur_len = (double) _owner._model.GetClip (hit_clip_id)
                                       .getProperty (kPropClipLengthBeats, 0.0);
            if (vis_len > cur_len + 1.0e-6)
                _owner._model.SetClipLengthBeats (hit_clip_id, vis_len, false);
            const int right_id = _owner._model.SplitClipAt (hit_clip_id, snapped);
            if (right_id > 0)
            {
                // d：右半段在引擎里没有解码数据（按 clip_id 存）——
                // 把源片段的缓冲/采样率/峰值包络共享过去，右半段才有声音和波形。
                if (_owner._model.IsAudioClip (hit_clip_id))
                    _owner._engine.CopyDecodedClipForSplit (hit_clip_id, right_id);
                _owner._selected_clip_ids.clear();
                _owner._selected_clip_ids.push_back (right_id);
                _owner.repaint();
            }
        }
        return;
    }

    // 绑定组头行：单击折叠/展开（与左侧组头行行为一致）。
    if (lane.kind == LaneKind::kModuleHeader)
    {
        if (event.mods.isLeftButtonDown() && lane.module_id > 0)
            _owner._model.SetModuleFolded (lane.module_id,
                                           ! _owner._model.IsModuleFolded (lane.module_id));
        return;
    }

    const auto track = _owner._model.GetTrack (lane.track_id);
    if (! track.isValid())
        return;

    const int track_id = lane.track_id;
    const auto track_type = (TrackType) (int) track.getProperty (kPropTrackType);

    // 双击 MIDI 片段：打开钢琴窗；双击 Pattern 片段：打开 Pattern 编辑器。
    if (event.mods.isLeftButtonDown() && event.getNumberOfClicks() >= 2)
    {
        // 双击到来 → 作废第 1 击排下的"建片段"延时任务。
        ++_spawn_token;
        _spawn_pending = false;

        const int hit_clip_id = _owner.HitTestClip (track, _owner.XToBeat (event.position.x));

        //==========================================================================
        // 双击**空白处** = 把循环区间放到这一拍（用户要的"双击时间轴设循环标记"）。
        // 从前这里会掉进下面的"单击建片段"，于是双击 = 建一个片段 + 再弹开编辑器，
        // 循环标记永远放不出来。现在空白双击只做选区，不建片段。
        //==========================================================================
        if (hit_clip_id <= 0 && track_type != TrackType::kGroup)
        {
            const double double_beat = _owner.SnapBeatToGrid (
                _owner.XToBeat (event.position.x + _owner.GetHorizontalScrollX()));
            const double bar = juce::jmax (0.25, _owner._engine.GuessBarLengthBeats());
            _owner.CommitSelection (double_beat, double_beat + bar);
            return;
        }

        if (track_type == TrackType::kInstrument && hit_clip_id > 0
            && _owner._model.IsMIDIClip (hit_clip_id))
        {
            if (_owner.OnOpenPianoRoll)
                _owner.OnOpenPianoRoll (track_id, hit_clip_id);
            return;
        }
        if (track_type == TrackType::kPattern && hit_clip_id > 0
            && _owner._model.IsPatternClip (hit_clip_id))
        {
            if (_owner.OnOpenPatternEditor)
                _owner.OnOpenPatternEditor (track_id, hit_clip_id);
            return;
        }
        // 自动化片段（ P2-6）：双击打开自动化曲线编辑器。
        if (track_type == TrackType::kAutomation && hit_clip_id > 0
            && _owner._model.IsAutomationClip (hit_clip_id))
        {
            if (_owner.OnOpenAutomationEditor)
                _owner.OnOpenAutomationEditor (track_id, hit_clip_id);
            return;
        }
        // 鼓机片段（含音频鼓机）双击不打开音频编辑器 ——
        // 它的编辑就是时间线上的格子，打开波形编辑器没有意义。
        if (hit_clip_id > 0 && _owner._model.IsDrumClip (hit_clip_id))
            return;

        // （用户要求）：双击音频片段打开**音频片段编辑器**
        //（波形显示 + 选区 + 相位反转/选区音量/声道/归一化/切开…）。
        if (hit_clip_id > 0 && _owner._model.IsAudioClip (hit_clip_id))
        {
            if (_owner.OnOpenAudioClipEditor)
                _owner.OnOpenAudioClipEditor (track_id, hit_clip_id);
            return;
        }
    }

    if (event.mods.isPopupMenu())
    {
        const int hit_clip_id = _owner.HitTestClip (track, _owner.XToBeat (event.position.x));
        _owner.ShowClipContextMenu (track_id, hit_clip_id,
                                    _owner.XToBeat (event.position.x), -1);
        return;
    }

    // 左键：命中片段则拖拽；Ctrl+左键空白处开始框选；否则按轨道类型新建片段
    // （音频轨弹文件选择器，乐器轨直接创建 MIDI 片段）。
    if (event.mods.isLeftButtonDown())
    {
        _owner.grabKeyboardFocus();
        const double click_beat = _owner.XToBeat (event.position.x);
        const int hit_clip_id = _owner.HitTestClip (track, click_beat);

        if (event.mods.isCtrlDown() && hit_clip_id <= 0)
        {
            _owner._marquee_state.active = true;
            _owner._marquee_state.start_beat = click_beat;
            _owner._marquee_state.start_lane = lane_index;
            _owner._marquee_state.current_beat = click_beat;
            _owner._marquee_state.current_lane = lane_index;
            return;
        }

        if (hit_clip_id <= 0)
        {
            // 组轨道 lane 不创建片段；Pattern 轨道固定一个片段（已有则不重复创建）；
            // 自动化轨道：点击空白创建自动化片段（ P2-6）。
            if (track_type == TrackType::kGroup)
                return;
            // 建片段延后 kSpawnDelayMs —— 让双击有机会改写成"设循环区间"
            //（见头文件里的说明）。单击体感仍然是"点一下就出来"。
            ScheduleSpawnClip (track_id, click_beat);
            return;
        }

        //==========================================================================
        // （用户："让我可以在主界面编辑自动化片段"）：
        // · 单击已有控制点（8px 内）→ 直接拖它（beat/value）；
        // · Alt+单击片段内空白 → 在该处加一个控制点并接着拖；
        // · 落在片段上但没点中控制点、也没按 Alt → 保持原语义（拖动整个片段）。
        // Ctrl = 精细模式：鼠标要走 10 倍距离，值/拍只动 1/10（见 mouseDrag）。
        //==========================================================================
        if (track_type == TrackType::kAutomation && hit_clip_id > 0
            && _owner._model.IsAutomationClip (hit_clip_id))
        {
            const auto auto_clip = _owner._model.GetClip (hit_clip_id);
            const double clip_start = (double) auto_clip.getProperty (kPropClipStartBeat, 0.0);
            const double clip_len = juce::jmax (0.05,
                (double) auto_clip.getProperty (kPropClipLengthBeats, 0.0));
            const auto& info = _owner._lanes[(size_t) lane_index];
            const float auto_top = (float) info.y + 8.0f;
            const float auto_bottom = (float) info.GetBottom() - 8.0f;
            const float span = juce::jmax (1.0f, auto_bottom - auto_top);
            const double raw_beat = _owner.XToBeat (event.position.x);
            const double local_beat = juce::jlimit (0.0, clip_len, raw_beat - clip_start);
            const double click_value = juce::jlimit (0.0, 1.0,
                (double) ((auto_bottom - (float) event.position.y) / span));

            // 找最近控制点（像素距离，阈值 8px）。
            int hit_point = 0;
            double best_dist = 8.0;
            for (const auto& key : _owner._model.GetAutomationKeyInfos (hit_clip_id))
            {
                const float px = (float) _owner.BeatToX (clip_start + key.beat);
                const float py = auto_bottom - (float) key.value * span;
                const double dist = std::hypot ((double) px - event.position.x,
                                                (double) py - event.position.y);
                if (dist <= best_dist)
                {
                    best_dist = dist;
                    hit_point = key.id;
                }
            }

            if (hit_point > 0 || event.mods.isAltDown())
            {
                _owner._model.BeginUndoTransactionIfIdle (
                    juce::String (u8"编辑自动化控制点"));
                if (hit_point <= 0)
                    hit_point = _owner._model.AddAutomationPoint (hit_clip_id, local_beat,
                                                                  click_value);
                if (hit_point > 0)
                {
                    const auto point = _owner._model.GetAutomationPoint (hit_clip_id, hit_point);
                    _auto_drag_active = true;
                    _auto_drag_clip = hit_clip_id;
                    _auto_drag_point = hit_point;
                    _auto_drag_press_beat = raw_beat;
                    _auto_drag_press_value = click_value;
                    _auto_drag_start_beat = (double) point.getProperty (juce::Identifier ("beat"),
                                                                        local_beat);
                    _auto_drag_start_value = (double) point.getProperty (juce::Identifier ("value"),
                                                                         click_value);
                    _owner._selected_clip_ids.clear();
                    _owner._selected_clip_ids.push_back (hit_clip_id);
                    _owner._edit_area.repaint();
                    return;
                }
            }
        }

        // Alt + 按下片段并拖动 = 画笔模式（向前/向后头尾相接复制）。
        if (hit_clip_id > 0 && event.mods.isAltDown())
        {
            _owner.StartBrushClone (track_id, hit_clip_id, click_beat);
            return;
        }

        // 命中片段：开始拖拽（一次拖拽 = 一个可撤销组）。
        // 片段右缘 6px 内按下 = 改长（音频/pattern 片段；改长 = 截断/循环扩展）。
        _owner._model.BeginUndoTransaction ("move clip");
        for (const auto& clip : track.getChildWithName (kNodeClips))
        {
            const double start_beat = (double) clip.getProperty (kPropClipStartBeat);
            const int found_clip_id = (int) clip.getProperty (kPropClipId);
            const double length_beats = _owner.GetClipVisualLengthBeats (found_clip_id);
            if (click_beat >= start_beat && click_beat < start_beat + length_beats)
            {
                const bool was_selected = std::find (_owner._selected_clip_ids.begin(),
                                                     _owner._selected_clip_ids.end(),
                                                     found_clip_id) != _owner._selected_clip_ids.end();

                // 点击未选中的片段：只选中它；点击已选中的：保留整个选区（群组移动）。
                if (! was_selected)
                {
                    _owner._selected_clip_ids.clear();
                    _owner._selected_clip_ids.push_back (found_clip_id);
                }

                _owner._drag_state.active = true;
                _owner._drag_state.clip_id = found_clip_id;
                _owner._drag_state.track_id = track_id;
                _owner._drag_state.drag_start_beat = click_beat;
                _owner._drag_state.clip_original_start = start_beat;
                _owner._drag_state.clip_original_length = length_beats;
                _owner._drag_state.shift_stretch_active = false;
                _owner._drag_state.shift_stretch_base_length = 0.0;
                _owner._drag_state.shift_stretch_base_ratio = 1.0;
                _owner._drag_state.shift_stretch_start_beat = 0.0;
                _owner._drag_state.group_drag = was_selected && _owner._selected_clip_ids.size() > 1;

                // 右缘改长：音频 / pattern / 自动化片段（自动化片段长度 = 有效时间，
                // ；MIDI 片段长度随音符，不截断）。
                const double edge_beat = start_beat + length_beats;
                // MIDI 片段也能拖右缘拉长（不能短过最后一个音符）。
                const bool can_resize = track_type == TrackType::kAudio
                                        || track_type == TrackType::kPattern
                                        || track_type == TrackType::kAutomation
                                        || (track_type == TrackType::kInstrument
                                            && _owner._model.IsMIDIClip (found_clip_id));
                _owner._drag_state.resizing = can_resize
                                              && click_beat >= edge_beat
                                                     // 靠边 6 **像素**，不是 6/每拍像素
                                                     // （高 BPM 段那样会变成很宽的拍数，整段都算"抓把手"）。
                                                     - _owner.BeatSpanForPixels (6.0, edge_beat);

                if (_owner._drag_state.group_drag)
                {
                    _owner._drag_state.resizing = false;
                    _owner._drag_state.group_clips.clear();
                    for (const int selected_id : _owner._selected_clip_ids)
                    {
                        const auto selected_clip = _owner._model.GetClip (selected_id);
                        if (selected_clip.isValid())
                        {
                            _owner._drag_state.group_clips.emplace_back (
                                selected_id, (double) selected_clip.getProperty (kPropClipStartBeat));
                        }
                    }
                }
                return;
            }
        }
    }
}

void TimelineComponent::EditAreaComponent::mouseDrag (const juce::MouseEvent& event)
{
    // 拖自动化控制点（Ctrl = 10 倍精细，拍与值都按 1/10 位移）。
    if (_auto_drag_active && _auto_drag_clip > 0)
    {
        const auto clip = _owner._model.GetClip (_auto_drag_clip);
        if (! clip.isValid())
        {
            _auto_drag_active = false;
            return;
        }
        const int lane_index = LaneIndexAtY (_owner._lanes, event.position.y);
        const int lane_for_clip = lane_index >= 0 ? lane_index : 0;
        const auto& info = _owner._lanes[(size_t) lane_for_clip];
        const float auto_top = (float) info.y + 8.0f;
        const float auto_bottom = (float) info.GetBottom() - 8.0f;
        const float span = juce::jmax (1.0f, auto_bottom - auto_top);
        const double clip_start = (double) clip.getProperty (kPropClipStartBeat, 0.0);
        const double clip_len = juce::jmax (0.05,
            (double) clip.getProperty (kPropClipLengthBeats, 0.0));
        const double raw_beat = _owner.XToBeat (event.position.x);
        const double raw_value = juce::jlimit (0.0, 1.0,
            (double) ((auto_bottom - (float) event.position.y) / span));

        double new_beat = _auto_drag_start_beat;
        double new_value = raw_value;
        if (event.mods.isCtrlDown())
        {
            // 精细：起点 + 位移/10（不是"重新映射绝对位置"，否则一按 Ctrl 就跳）。
            new_beat = _auto_drag_start_beat + (raw_beat - _auto_drag_press_beat) / 10.0;
            new_value = _auto_drag_start_value
                        + (raw_value - _auto_drag_press_value) / 10.0;
        }
        else
        {
            // 普通模式：吸附到网格（片段的拍坐标 = 片段起点 + 局部拍）。
            const double snapped_global = _owner.SnapBeatToGrid (raw_beat);
            new_beat = snapped_global - clip_start;
        }
        new_beat = juce::jlimit (0.0, clip_len, new_beat);
        new_value = juce::jlimit (0.0, 1.0, new_value);
        _owner._model.SetAutomationPoint (_auto_drag_clip, _auto_drag_point,
                                          new_beat, new_value);
        _owner._edit_area.repaint();
        return;
    }

    // 鼓机格子的"按住拖动设音量"。
    if (HandleDrumMouseDrag (event))
        return;

    if (_owner._drag_state.brush_active)
    {
        _owner.UpdateBrushClone (_owner.XToBeat (event.position.x));
        return;
    }

    if (_owner._marquee_state.active)
    {
        _owner._marquee_state.current_beat = _owner.XToBeat (event.position.x);
        _owner._marquee_state.current_lane = juce::jmax (0, LaneIndexAtY (_owner._lanes, event.position.y));
        _owner._edit_area.repaint();
        return;
    }

    if (! _owner._drag_state.active)
        return;
    // 拖拽中片段可能被撤销/删除：失效即中止拖拽（防崩溃）。
    if (! _owner._drag_state.group_drag && ! _owner._model.GetClip (_owner._drag_state.clip_id).isValid())
    {
        _owner._drag_state.active = false;
        _owner._edit_area.repaint();
        return;
    }

    const double current_beat = _owner.XToBeat (event.position.x);
    const double delta = current_beat - _owner._drag_state.drag_start_beat;

    // 时间线无限延伸：拖拽/改长时指针贴近视口右缘则横向自动滚动，
    // 内容宽度已随片段右移自动增长（valueTreePropertyChanged → UpdateEditAreaSize）。
    const auto auto_scroll_right = [&_owner = _owner, &event]
    {
        const double pointer_viewport_x = event.getEventRelativeTo (&_owner._viewport).position.x;
        const int viewport_width = _owner._viewport.getViewWidth();
        if (pointer_viewport_x > viewport_width - 24.0)
        {
            const int target_scroll = juce::jmax (_owner._viewport.getViewPositionX(),
                (int) (event.position.x - (viewport_width - 40.0)));
            _owner._viewport.setViewPosition (target_scroll, _owner._viewport.getViewPositionY());
            _owner._ruler.repaint();
        }
    };

    // 右缘改长（音频截断 / pattern 按单循环扩展；不倍速）。
    if (_owner._drag_state.resizing)
    {
        // （用户："按住 shift 并拉伸音频结尾会等比拉伸音频（默认变调）"）：
        // Shift 从"只关吸附"升级为等比变速：拖右缘改变的是 stretchRatio（与长度联动），
        // 整段音频素材随长度伸缩；none 就默认切成 tape（变调），已有 wsola 则保持
        // 不变调模式。起点/倍率用按下时的基准，避免逐帧累计漂移。
        const bool audio_clip = _owner._model.IsAudioClip (_owner._drag_state.clip_id);
        if (audio_clip && (event.mods.isShiftDown() || _owner._drag_state.shift_stretch_active))
        {
            auto& ds = _owner._drag_state;
            if (! ds.shift_stretch_active)
            {
                ds.shift_stretch_active = true;
                ds.shift_stretch_base_length = (double) _owner._model.GetClip (
                    ds.clip_id).getProperty (kPropClipLengthBeats, ds.clip_original_length);
                ds.shift_stretch_base_ratio = _owner._model.GetClipStretchRatio (ds.clip_id);
                ds.shift_stretch_start_beat = current_beat;
                if (_owner._model.GetClipAudioMode (ds.clip_id) == "none")
                    _owner._model.SetClipAudioMode (ds.clip_id, "tape");
            }
            const double desired_length = juce::jmax (
                0.25, ds.shift_stretch_base_length + (current_beat - ds.shift_stretch_start_beat));
            const double new_ratio = juce::jlimit (
                0.25, 4.0, ds.shift_stretch_base_ratio * ds.shift_stretch_base_length / desired_length);
            // SetClipStretchRatio 自己按 旧倍率/新倍率 联动长度，保持撤销同一步。
            _owner._model.SetClipStretchRatio (ds.clip_id, new_ratio);
            auto_scroll_right();
            _owner._edit_area.repaint();
            return;
        }
        const bool snap_enabled = ! event.mods.isShiftDown();
        double new_length = juce::jmax (0.25, _owner._drag_state.clip_original_length + delta);
        if (snap_enabled)
        {
            new_length = juce::jmax (0.25,
                                     _owner.SnapBeatToGrid (_owner._drag_state.clip_original_start
                                                            + new_length)
                                         - _owner._drag_state.clip_original_start);
        }
        // MIDI 片段不能短过最后一个音符的末尾。
        {
            const int resizing_clip = _owner._drag_state.clip_id;
            const auto clip = _owner._model.GetClip (resizing_clip);
            const auto notes = clip.isValid() ? clip.getChildWithName (kNodeNotes)
                                             : juce::ValueTree();
            if (notes.isValid())
            {
                double last_end = 0.25;
                for (const auto& note : notes)
                    last_end = juce::jmax (last_end,
                        (double) note.getProperty (kPropNoteStartBeat, 0.0)
                        + (double) note.getProperty (kPropNoteLengthBeats, 0.0));
                new_length = juce::jmax (new_length, last_end);
            }
        }
        _owner._model.SetClipLengthBeats (_owner._drag_state.clip_id, new_length);
        auto_scroll_right();
        _owner._edit_area.repaint();
        return;
    }

    if (_owner._drag_state.group_drag)
    {
        //==========================================================================
        // （用户："多个片段被框选时无法向前移动"）：
        // 旧实现在**位移量**上调用 SnapBeatToGrid —— 那个函数是给"绝对拍"用的，
        // 内部 floor + jmax(0, ...)：负位移一律变成 0（向左完全动不了），
        // 正位移不足一格也变成 0（向右要拖过半格以上才动）。
        // 现在改成"锚点片段的绝对位置吸附后，再反推整体位移"，
        // 并按最左片段不越过 0 来夹一次，整组保持相对间距。
        //==========================================================================
        double min_original = 0.0;
        bool has_entry = false;
        for (const auto& entry : _owner._drag_state.group_clips)
        {
            if (! has_entry || entry.second < min_original)
            {
                min_original = entry.second;
                has_entry = true;
            }
        }
        const double snapped_delta = august::GroupMoveDelta (
            delta, _owner._drag_state.clip_original_start, has_entry ? min_original : 0.0,
            ! event.mods.isShiftDown(), _owner._model.GetGridUnitBeats());

        for (auto& entry : _owner._drag_state.group_clips)
            _owner._model.SetClipStartBeat (entry.first, entry.second + snapped_delta);
    }
    else
    {
        double new_start = _owner._drag_state.clip_original_start + delta;
        // 实时吸附（按住 Shift 不吸附）。
        if (! event.mods.isShiftDown())
            new_start = _owner.SnapBeatToGrid (new_start);
        _owner._model.SetClipStartBeat (_owner._drag_state.clip_id, new_start);
    }

    auto_scroll_right();
    _owner._edit_area.repaint();
}

// （用户："统一各种操作逻辑，让各种操作可以通过 delete 完成"）：
// 时间线选中片段后按 Delete/Backspace 直接删除，整批一步撤销。
//==============================================================================
// （用户："右键一个片段可以把它变成鼓机片段"）：
// · 音频片段 -> 换成一段 4 小节的 MIDI 片段（原音频片段被替换）；
// · MIDI 片段 -> 长度不变，但**有内容且不是鼓机格式**时拒绝转换
// （鼓机格式 = 所有音符都是 oneShot 且音高等于该轨鼓机音高）；
// · 空 MIDI 片段 -> 直接转换；
// · 再次右键同一片段 = 取消。
// drumClip 是片段属性；同时把轨道 drumMode 设上，供旧代码 / pattern 编辑器兼容读取。
//==============================================================================
void TimelineComponent::ConvertClipToDrum (int track_id, int clip_id)
{
    const auto clip = _model.GetClip (clip_id);
    if (! clip.isValid())
        return;

    if (_model.IsDrumClip (clip_id))
    {
        _model.BeginUndoTransaction (juce::String (u8"取消鼓机片段"));
        _model.SetClipDrum (clip_id, false);
        _model.SetTrackDrumMode (track_id, false);
        _edit_area.repaint();
        return;
    }

    const double start_beat = (double) clip.getProperty (kPropClipStartBeat, 0.0);
    const double length_beats = (double) clip.getProperty (kPropClipLengthBeats, 1.0);

    if (_model.IsAudioClip (clip_id))
    {
        const double four_bars = (double) _model.GetTimeSigNum() * 4.0
                                 / (double) juce::jmax (1, _model.GetTimeSigDen()) * 4.0;
        _model.BeginUndoTransaction (juce::String (u8"转为鼓机片段"));
        // 修正：**不卸载**解码数据 —— 音频鼓机要用原音频发声。
        // 保留 id / 起点 / 音频数据，只加触发点与鼓机标记。
        _model.ConvertAudioClipToDrumClip (clip_id, four_bars);
        _model.SetTrackDrumMode (track_id, true);
        // 转完在起点放一个触发格：立刻能听到转化源的声音，不用先手点格子。
        if (_model.GetNumNotes (clip_id) == 0)
            _model.AddNote (clip_id, _model.GetTrackDrumPitch (track_id),
                            0.0, 0.25, 0.8, true);
        _edit_area.repaint();
        return;
    }

    if (! _model.IsMIDIClip (clip_id))
        return;

    // 有内容的 MIDI 片段：只有已经是鼓机格式（one-shot + 固定音高）才允许转。
    const auto notes = clip.getChildWithName (kNodeNotes);
    const int drum_pitch = _model.GetTrackDrumPitch (track_id);
    if (notes.isValid() && notes.getNumChildren() > 0)
    {
        for (const auto& note : notes)
        {
            const bool one_shot = (bool) note.getProperty (kPropNoteOneShot, false);
            const int pitch = (int) note.getProperty (kPropNotePitch, -1);
            if (! one_shot || pitch != drum_pitch)
            {
                juce::AlertWindow::showMessageBoxAsync (
                    juce::MessageBoxIconType::InfoIcon,
                    juce::String ("Cannot Convert"),
                    juce::String (u8"这个 MIDI 片段里有普通音符，无法转为鼓机片段。"));
                return;
            }
        }
    }

    _model.BeginUndoTransaction (juce::String (u8"转为鼓机片段"));
    _model.SetClipDrum (clip_id, true);
    _model.SetTrackDrumMode (track_id, true);
    // 长度保持原样（用户要求：MIDI 片段 = 那个片段的长度）。
    (void) length_beats;
    _edit_area.repaint();
}

bool TimelineComponent::DeleteSelectedClips()
{
    if (_selected_clip_ids.empty())
        return false;
    const auto ids = _selected_clip_ids;
    _model.BeginUndoTransaction (juce::String (u8"删除片段"));
    for (const int clip_id : ids)
    {
        _engine.UnloadAudioClip (clip_id);
        _model.RemoveClip (clip_id);
    }
    _selected_clip_ids.clear();
    repaint();
    return true;
}

//==============================================================================
// （用户第 2 项）：切割模式开关。
// 打开时换成十字光标（"这里可以切"的即时反馈），关掉恢复普通光标。
//==============================================================================
void TimelineComponent::SetClipCutMode (bool on)
{
    if (_clip_cut_mode == on)
        return;

    _clip_cut_mode = on;
    RefreshModifierCursor (juce::ModifierKeys::getCurrentModifiersRealtime());
    repaint();
}

void TimelineComponent::SetTabCutHeld (bool held)
{
    if (_tab_cut_held == held)
        return;
    _tab_cut_held = held;
    RefreshModifierCursor (juce::ModifierKeys::getCurrentModifiersRealtime());
    repaint();
}

// 按住 Alt = 画笔光标；Ctrl = 框选光标；切割/按住 Tab = 十字光标。
// 光标与实际手势看同一个判据，不会出现“指针像画笔但拖出框选”。
void TimelineComponent::RefreshModifierCursor (const juce::ModifierKeys& mods)
{
    if (IsCutActive() || mods.isAltDown())
        _edit_area.setMouseCursor (juce::MouseCursor::CrosshairCursor);
    else if (mods.isCtrlDown())
        _edit_area.setMouseCursor (juce::MouseCursor::PointingHandCursor);
    else
        _edit_area.setMouseCursor (juce::MouseCursor::NormalCursor);
}

void TimelineComponent::EditAreaComponent::mouseMove (const juce::MouseEvent& event)
{
    _owner.RefreshModifierCursor (event.mods);
}

void TimelineComponent::StartBrushClone (int track_id, int clip_id, double click_beat)
{
    ignoreUnused (click_beat);
    const auto clip = _model.GetClip (clip_id);
    if (! clip.isValid())
        return;
    auto& ds = _drag_state;
    ds = DragState {};
    ds.brush_active = true;
    ds.brush_track = track_id;
    ds.brush_source = clip_id;
    ds.brush_source_start = (double) clip.getProperty (kPropClipStartBeat, 0.0);
    ds.brush_source_len = juce::jmax (0.25, GetClipVisualLengthBeats (clip_id));
    ds.brush_last_slot = 0;
    _selected_clip_ids.clear();
    _selected_clip_ids.push_back (clip_id);
    _model.BeginUndoTransaction (juce::String (u8"画笔复制片段"));
    _edit_area.repaint();
}

void TimelineComponent::UpdateBrushClone (double pointer_beat)
{
    auto& ds = _drag_state;
    if (! ds.brush_active || ds.brush_source_len <= 1.0e-6 || ds.brush_source <= 0)
        return;
    const double rel = (pointer_beat - ds.brush_source_start) / ds.brush_source_len;
    const int slot = (int) std::floor (rel);
    if (slot == 0 || slot == ds.brush_last_slot)
        return;
    const auto track = _model.GetTrack (ds.brush_track);
    if (! track.isValid())
        return;

    auto make_slot = [this, &ds] (int s)
    {
        if (s == 0)
            return;
        const double target_start = ds.brush_source_start + (double) s * ds.brush_source_len;
        if (target_start < 0.0)
            return;
        const auto tr = _model.GetTrack (ds.brush_track);
        if (! tr.isValid())
            return;
        // 只在空白区域复制（头尾相接位被占就不覆盖）。
        for (const auto& c : tr.getChildWithName (kNodeClips))
        {
            const int cid = (int) c.getProperty (kPropClipId);
            const double cs = (double) c.getProperty (kPropClipStartBeat, 0.0);
            const double cl = GetClipVisualLengthBeats (cid);
            if (target_start < cs + cl - 1.0e-6 && target_start + ds.brush_source_len > cs + 1.0e-6)
                return;
        }
        DuplicateClipAt (ds.brush_track, ds.brush_source, target_start);
    };

    if (slot > ds.brush_last_slot)
        for (int s = ds.brush_last_slot + 1; s <= slot; ++s)
            make_slot (s);
    else
        for (int s = ds.brush_last_slot - 1; s >= slot; --s)
            make_slot (s);
    ds.brush_last_slot = slot;
    _edit_area.repaint();
}

void TimelineComponent::EditAreaComponent::mouseUp (const juce::MouseEvent& event)
{
    if (_owner._drag_state.brush_active)
    {
        _owner._drag_state.brush_active = false;
        _owner._drag_state.brush_last_slot = 0;
        _owner.RefreshModifierCursor (event.mods);
        _owner._edit_area.repaint();
        return;
    }
    if (_auto_drag_active)
    {
        _auto_drag_active = false;
        _auto_drag_clip = 0;
        _auto_drag_point = 0;
        return;
    }

    // 收掉鼓机手势（试听 NoteOff）。
    if (_drum_gesture.active)
    {
        HandleDrumMouseUp();
        return;
    }

    if (_owner._marquee_state.active)
    {
        // 与笔记本一样的异或框选（已选中 → 取消；未选中 → 选中）；
        // 空框选（没碰到任何片段）则取消当前所有选中。
        const double left = juce::jmin (_owner._marquee_state.start_beat, _owner._marquee_state.current_beat);
        const double right = juce::jmax (_owner._marquee_state.start_beat, _owner._marquee_state.current_beat);
        const int top_lane = juce::jmin (_owner._marquee_state.start_lane, _owner._marquee_state.current_lane);
        const int bottom_lane = juce::jmax (_owner._marquee_state.start_lane, _owner._marquee_state.current_lane);

        std::vector<int> selection = _owner._selected_clip_ids;
        bool hit_any = false;
        const auto& lanes = _owner._lanes;
        for (int i = 0; i < (int) lanes.size(); ++i)
        {
            if (i < top_lane || i > bottom_lane)
                continue;
            if (lanes[(size_t) i].kind != LaneKind::kTrack)
                continue;
            const auto track = _owner._model.GetTrack (lanes[(size_t) i].track_id);
            if (! track.isValid())
                continue;

            for (const auto& clip : track.getChildWithName (kNodeClips))
            {
                const int sel_clip_id = (int) clip.getProperty (kPropClipId);
                const double start_beat = (double) clip.getProperty (kPropClipStartBeat);
                const double length_beats = _owner.GetClipVisualLengthBeats (sel_clip_id);
                if (start_beat < right && start_beat + length_beats > left)
                {
                    hit_any = true;
                    const auto it = std::find (selection.begin(), selection.end(), sel_clip_id);
                    if (it != selection.end())
                        selection.erase (it);
                    else
                        selection.push_back (sel_clip_id);
                }
            }
        }
        if (! hit_any)
            selection.clear();
        _owner._selected_clip_ids = std::move (selection);

        _owner._marquee_state.active = false;
        _owner._edit_area.repaint();
        return;
    }

    if (_owner._drag_state.active)
    {
        // 结束时吸附到网格（按住 Shift 拖拽则保持自由位置）。
        // 群组移动已在拖拽中按量化位移移动（保持相对间距），此处不再逐个吸附。
        if (! event.mods.isShiftDown() && ! _owner._drag_state.group_drag)
        {
            const auto clip = _owner._model.GetClip (_owner._drag_state.clip_id);
            if (clip.isValid())
            {
                const double snapped = _owner.SnapBeatToGrid ((double) clip.getProperty (kPropClipStartBeat));
                _owner._model.SetClipStartBeat (_owner._drag_state.clip_id, snapped);
            }
        }

        _owner._drag_state.active = false;
        _owner._drag_state.group_drag = false;
        _owner._drag_state.group_clips.clear();
        _owner._edit_area.repaint();
    }
}

void TimelineComponent::EditAreaComponent::mouseWheelMove (const juce::MouseEvent& event,
                                                          const juce::MouseWheelDetails& wheel)
{
    // 鼓机亮格滚轮调音量（优先于片段音量 / 视图滚动）。
    if (HandleDrumWheel (event, wheel))
        return;

    // （用户问题 2）：鼠标**悬停在音频片段上**时，滚轮调整该片段的音量
    // （要有透明度视觉反馈）。Ctrl+滚轮仍然保留给"水平缩放"，
    // 这样"调音量"和"缩视图"不会互相抢。
    if (! event.mods.isCtrlDown() && ! event.mods.isAltDown())
    {
        const auto& lanes = _owner._lanes;
        const int lane_index = LaneIndexAtY (lanes, event.position.y);
        if (lane_index >= 0 && lane_index < (int) lanes.size()
            && lanes[(size_t) lane_index].kind == LaneKind::kTrack)
        {
            const auto track = _owner._model.GetTrack (lanes[(size_t) lane_index].track_id);
            const int hit_clip_id = _owner.HitTestClip (track, _owner.XToBeat (event.position.x));
            // （用户 14："让 midi 片段不能通过滚轮调音量（这是音频专属，现在有误导性）"）：
            // 只有**音频片段**才响应滚轮音量。MIDI/Pattern/自动化片段上滚滚轮，
            // 以前也会悄悄改 clip.gain（虽然渲染上不影响 MIDI 发声），把人误导成"调了没用"。
            // 现在直接不消费这个滚轮事件，让它继续走下面的视图滚动。
            if (hit_clip_id > 0 && _owner._model.IsAudioClip (hit_clip_id))
            {
                const double delta = (double) wheel.deltaY * (wheel.isReversed ? -1.0 : 1.0);
                if (std::fabs (delta) > 1.0e-6
                    && _owner.AdjustClipGain (hit_clip_id, delta * kClipGainWheelStep))
                {
                    return;   // 已消费：不再滚动视图
                }
            }
        }
    }

    //==========================================================================
    // （用户："让 ctrl 时可以微调控制点/滚轮（所需路程变为十倍）"）：
    // Ctrl + 滚轮**悬停在音频片段上** = 1/10 步长调片段音量（精细）；
    // 不在片段上时 Ctrl+滚轮仍是水平缩放 —— 两个手势按"指针位置"分开，不抢。
    //==========================================================================
    if (event.mods.isCtrlDown())
    {
        const int lane_index = LaneIndexAtY (_owner._lanes, event.position.y);
        if (lane_index >= 0 && lane_index < (int) _owner._lanes.size()
            && _owner._lanes[(size_t) lane_index].kind == LaneKind::kTrack)
        {
            const auto track = _owner._model.GetTrack (
                _owner._lanes[(size_t) lane_index].track_id);
            const int hit_clip_id = _owner.HitTestClip (track, _owner.XToBeat (event.position.x));
            if (hit_clip_id > 0 && _owner._model.IsAudioClip (hit_clip_id))
            {
                const double delta = (double) wheel.deltaY * (wheel.isReversed ? -1.0 : 1.0);
                // 步长 ÷10：同样的滚动距离只改 1/10 的音量。
                if (std::fabs (delta) > 1.0e-6
                    && _owner.AdjustClipGain (hit_clip_id, delta * kClipGainWheelStep * 0.1))
                    return;
            }
        }
    }

    // Ctrl+滚轮：以鼠标位置为锚点水平缩放。
    if (! event.mods.isCtrlDown())
    {
        _owner._viewport.mouseWheelMove (event.getEventRelativeTo (&_owner._viewport), wheel);
        return;
    }

    const double old_ppb = _owner.GetPixelsPerBeat();
    const double zoom_factor = wheel.deltaY > 0.0f ? 1.2 : 1.0 / 1.2;
    const double new_ppb = juce::jlimit (kMinPixelsPerBeat, kMaxPixelsPerBeat,
                                         old_ppb * zoom_factor);
    if (new_ppb == old_ppb)
        return;

    // 保持鼠标下的拍不变：content_x = scroll_x + mouse_x；鼠标位置是内容坐标（含滚动偏移），
    // 缩放后按视口内相对位置重算滚动值（P3-7 修复：滚动后缩放不再跳回起始位置）。
    // 缩放后 BeatToX 变的是"秒 → 像素"，所以用 BeatToX 反推内容坐标，
    // 不能再用 mouse_beat * ppb（那是等距拍的算法，缩放锚点会漂）。
    const int scroll_x = _owner._viewport.getViewPositionX();
    const double mouse_beat = _owner.XToBeat (event.position.x);
    _owner.SetPixelsPerBeat (new_ppb);
    const double new_scroll_x = juce::jmax (0,
        (int) (_owner.BeatToX (mouse_beat) + kRulerXOffset - (event.position.x - scroll_x)));
    _owner._viewport.setViewPosition ((int) new_scroll_x, _owner._viewport.getViewPositionY());

    _owner._edit_area.repaint();
    _owner._ruler.repaint();
}

int TimelineComponent::HitTestClip (const juce::ValueTree& track, double beat) const
{
    for (const auto& clip : track.getChildWithName (kNodeClips))
    {
        const int clip_id = (int) clip.getProperty (kPropClipId);
        const double start_beat = (double) clip.getProperty (kPropClipStartBeat);
        const double length_beats = GetClipVisualLengthBeats (clip_id);
        if (beat >= start_beat && beat < start_beat + length_beats)
            return clip_id;
    }
    return -1;
}

//==============================================================================
// 片段音量（，用户问题 2）。
// 滚轮：线性增益步进（每格 0.05，约 0.4dB），钳到 [0, kMaxClipGain]。
// 一次滚轮手势 = 一个可撤销操作（BeginUndoTransaction），所以 Ctrl+Z 一次撤销
// 整段滚轮调整，而不是逐格撤销。
bool TimelineComponent::AdjustClipGain (int clip_id, double delta_gain)
{
    if (clip_id <= 0 || std::fabs (delta_gain) < 1.0e-9)
        return false;
    const auto clip = _model.GetClip (clip_id);
    if (! clip.isValid())
        return false;

    const double current = _model.GetClipGain (clip_id);
    const double target = juce::jlimit (ProjectModel::kMinClipGain,
                                        ProjectModel::kMaxClipGain, current + delta_gain);
    if (std::fabs (target - current) < 1.0e-9)
        return false;   // 已经在上/下限：不消费事件（让视图正常滚动）

    _model.BeginUndoTransaction ("clip volume");
    _model.SetClipGain (clip_id, target);
    _edit_area.repaint();
    return true;
}

// 【】右键 "淡入/淡出..."：输入拍数（0 = 关闭）。线性淡变，
// 播放时由 MixClipIntoBuffer 按片段内相对位置应用。
void TimelineComponent::ShowClipFadeDialog (int clip_id, bool is_fade_in)
{
    if (clip_id <= 0)
        return;
    const double current = is_fade_in ? _model.GetClipFadeInBeats (clip_id)
                                      : _model.GetClipFadeOutBeats (clip_id);
    const double clip_length = (double) _model.GetClip (clip_id).getProperty (kPropClipLengthBeats);

    auto* dialog = new juce::AlertWindow (
        is_fade_in ? juce::String (u8"片段淡入") : juce::String (u8"片段淡出"),
        juce::String (u8"输入淡变长度（拍）。0 = 关闭；上限为片段长度 ")
            + juce::String (clip_length, 2) + juce::String (u8" 拍。"),
        juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("beats", juce::String (current, 2));
    dialog->addButton (u8"确定", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (u8"取消", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([this, clip_id, is_fade_in, dialog,
                                              clip_length] (int result)
                                             {
                                                 if (result == 1)
                                                 {
                                                     const double beats =
                                                         juce::jlimit (0.0, clip_length,
                                                                       dialog->getTextEditorContents ("beats").getDoubleValue());
                                                     _model.BeginUndoTransaction (is_fade_in ? "clip fade in"
                                                                                             : "clip fade out");
                                                     if (is_fade_in)
                                                         _model.SetClipFadeInBeats (clip_id, beats);
                                                     else
                                                         _model.SetClipFadeOutBeats (clip_id, beats);
                                                     _edit_area.repaint();
                                                 }
                                                 delete dialog;
                                             });
    dialog->enterModalState (true, callback, true);
}

// 右键 "Clip Volume..."：输入 dB 值精确设置（同时给出当前值作为默认文本）。
//==============================================================================
// 鼓机 MIDI 键自由输入（0~127）。改键时把已有格子一起迁移 ——
// 鼓机片段是"单音色"的，音符音高换了，格子还是原来那些格子。
//==============================================================================
void TimelineComponent::ShowDrumKeyDialog (int track_id, int clip_id)
{
    auto* dialog = new juce::AlertWindow (
        juce::String (u8"鼓机 MIDI 键"),
        juce::String (u8"输入要触发的 MIDI 音符号（0~127）"),
        juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("key", juce::String (_model.GetTrackDrumPitch (track_id)),
                           juce::String (u8"MIDI 键"));
    dialog->addButton (juce::String (u8"确定"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (juce::String (u8"取消"), 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::Component::SafePointer<TimelineComponent> safe (this);
    dialog->enterModalState (true, juce::ModalCallbackFunction::create (
        [safe, dialog, track_id, clip_id] (int result)
        {
            if (safe == nullptr || result != 1)
                return;
            const int pitch = juce::jlimit (0, 127,
                                            dialog->getTextEditorContents ("key").getIntValue());
            auto& model = safe->_model;
            model.BeginUndoTransaction (juce::String (u8"鼓机 MIDI 键"));
            model.SetTrackDrumPitch (track_id, pitch);
            const auto clip = model.GetClip (clip_id);
            const auto notes = clip.getChildWithName (kNodeNotes);
            if (notes.isValid())
                for (const auto& note : notes)
                    model.SetNotePitch (clip_id, (int) note.getProperty (kPropNoteId), pitch);
            safe->_edit_area.repaint();
        }), true);
}

void TimelineComponent::ShowClipGainDialog (int clip_id)
{
    if (clip_id <= 0)
        return;
    const double current = _model.GetClipGain (clip_id);
    const double current_db = current > 1.0e-6 ? 20.0 * std::log10 (current) : -60.0;

    auto* dialog = new juce::AlertWindow (
        juce::String (u8"片段音量"),
        juce::String (u8"输入 dB（0 dB = 原始音量，最小 ")
            + juce::String (20.0 * std::log10 (juce::jmax (1.0e-6, ProjectModel::kMinClipGain)), 1)
            + juce::String (u8" dB = 静音，最大 +")
            + juce::String (20.0 * std::log10 (ProjectModel::kMaxClipGain), 1)
            + juce::String (u8" dB）。\n也可以直接在片段上滚动滚轮。"),
        juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("db", juce::String (current_db, 2));
    dialog->addButton (u8"确定", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (u8"取消", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([this, clip_id, dialog] (int result)
                                             {
                                                 if (result == 1)
                                                 {
                                                     const auto text =
                                                         dialog->getTextEditorContents ("db").trim();
                                                     if (text.isNotEmpty())
                                                     {
                                                         // "-inf" / "-∞" 直接当静音处理（与显示文本一致）。
                                                         const bool silence =
                                                             text.startsWithIgnoreCase ("-inf")
                                                             || text.containsChar (0x221e);
                                                         const double db = silence
                                                             ? -200.0 : text.getDoubleValue();
                                                         const double gain = db <= -200.0
                                                             ? 0.0 : std::pow (10.0, db / 20.0);
                                                         _model.BeginUndoTransaction ("clip volume");
                                                         _model.SetClipGain (clip_id, gain);
                                                         _edit_area.repaint();
                                                     }
                                                 }
                                                 delete dialog;
                                             });
    dialog->enterModalState (true, callback, false);
}

void TimelineComponent::ShowClipContextMenu (int track_id, int clip_id, double click_beat,
                                             int marker_index)
{
    const auto track = _model.GetTrack (track_id);
    const auto track_type = track.isValid() ? (TrackType) (int) track.getProperty (kPropTrackType)
                                            : TrackType::kAudio;

    juce::PopupMenu menu;
    if (track_type == TrackType::kAudio)
        menu.addItem (1, juce::String (u8"添加音频片段…"));
    else if (track_type == TrackType::kInstrument)
    {
        menu.addItem (1, juce::String (u8"添加 MIDI 片段"));
        menu.addItem (2, juce::String (u8"导入 MIDI 文件…"));
    }

    if (clip_id > 0)
    {
        // （用户："pattern 片段删不掉"）：pattern 片段也能删。
        // （旧实现写死"pattern 片段固定存在"，菜单里压根没有删除项。）
        const bool clip_in_sel = std::find (_selected_clip_ids.begin(), _selected_clip_ids.end(),
                                           clip_id) != _selected_clip_ids.end();
        const bool multi_sel = clip_in_sel && _selected_clip_ids.size() > 1;
        const juce::String sel_suffix = multi_sel
            ? (juce::String (u8"（") + juce::String ((int) _selected_clip_ids.size())
               + juce::String (u8" 个）"))
            : juce::String();
        menu.addItem (3, juce::String (u8"删除片段"));
        menu.addItem (4, juce::String (u8"复制片段") + sel_suffix);
        menu.addItem (6, juce::String (u8"复制片段副本") + sel_suffix);
        // 在片段上新建一条绑定自动化轨道（接到本轨默认推子）。
        if (track_type != TrackType::kAutomation && ! _model.IsAutomationClip (clip_id))
        {
            juce::PopupMenu bind_menu;
            bind_menu.addItem (700, juce::String (u8"音量（接到本轨默认推子）"));
            bind_menu.addItem (701, juce::String (u8"声像（接到本轨默认推子）"));
            bind_menu.addItem (702, juce::String (u8"音高（接到本轨默认推子）"));
            bind_menu.addSeparator();
            bind_menu.addItem (703, juce::String (u8"空（新建自动化曲线）"));
            menu.addSubMenu (juce::String (u8"新建绑定自动化轨道"), bind_menu);
        }
        // 鼓机不再由轨道头开关，而是把**这一个片段**转成鼓机片段。
        if (track_type == TrackType::kInstrument || track_type == TrackType::kAudio)
        {
            const bool is_drum = _model.IsDrumClip (clip_id);
            menu.addSeparator();
            menu.addItem (50, is_drum ? juce::String (u8"取消鼓机片段")
                                      : juce::String (u8"转为鼓机片段"));
            // 鼓机片段右键设置触发的 MIDI 键（audio 鼓机没有 MIDI 键）。
            if (is_drum && _model.IsMIDIClip (clip_id) && ! _model.IsAudioClip (clip_id))
            {
                static const std::pair<int, const char*> kDrumKeys[] = {
                    { 36, "Kick (36)" }, { 38, "Snare (38)" }, { 39, "Clap (39)" },
                    { 42, "Closed Hat (42)" }, { 46, "Open Hat (46)" },
                    { 49, "Crash (49)" }, { 45, "Low Tom (45)" }, { 47, "Mid Tom (47)" }
                };
                juce::PopupMenu key_menu;
                const int cur = _model.GetTrackDrumPitch (track_id);
                for (int i = 0; i < (int) juce::numElementsInArray (kDrumKeys); ++i)
                    key_menu.addItem (60 + i, kDrumKeys[i].second, true,
                                      kDrumKeys[i].first == cur);
                // （用户："MIDI 键不能局限于那几个鼓，键要让用户能自己输"）
                key_menu.addSeparator();
                key_menu.addItem (68, juce::String (u8"输入 MIDI 键…   ")
                                       + juce::String (cur));
                menu.addSubMenu (juce::String (u8"鼓机 MIDI 键"), key_menu);
            }
        }
        if (track_type == TrackType::kAudio)
        {
            menu.addItem (7, juce::String (u8"替换音频文件…"));   // P3-9：换文件并重新解码
            // （用户问题 2）：右键输入数值调整片段音量。
            menu.addSeparator();
            menu.addItem (30, juce::String (u8"片段音量 (Clip Volume)...  ")
                              + ProjectModel::GainToDbText (_model.GetClipGain (clip_id)));
            menu.addItem (31, juce::String (u8"片段音量重置为 0 dB"));
            // 【】音频片段基础编辑（切开 / 相位反转 / 淡入淡出）。
            // 切点 = 右键点击的位置（click_beat）；必须落在片段内部才能切开。
            menu.addSeparator();
            const double clip_start_beat =
                (double) _model.GetClip (clip_id).getProperty (kPropClipStartBeat);
            const double clip_end_beat =
                clip_start_beat + (double) _model.GetClip (clip_id).getProperty (kPropClipLengthBeats);
            const bool can_split = click_beat > clip_start_beat + 0.25
                                   && click_beat < clip_end_beat - 0.25;
            menu.addItem (40, juce::String (u8"在点击位置切开 (Split)"),
                          can_split);
            menu.addItem (41, juce::String (u8"相位反转 (Polarity Invert)"),
                          true,
                          _model.GetClipPolarityInvert (clip_id));
            const double fade_in_beats = _model.GetClipFadeInBeats (clip_id);
            const double fade_out_beats = _model.GetClipFadeOutBeats (clip_id);
            menu.addItem (42, juce::String (u8"淡入 (Fade In)...  ")
                              + (fade_in_beats > 0.0
                                     ? juce::String (fade_in_beats, 2) + juce::String (u8" 拍")
                                     : juce::String (u8"关闭")));
            menu.addItem (43, juce::String (u8"淡出 (Fade Out)...  ")
                              + (fade_out_beats > 0.0
                                     ? juce::String (fade_out_beats, 2) + juce::String (u8" 拍")
                                     : juce::String (u8"关闭")));

            //======================================================================
            // take 选择（comping 前半）。有 take 的音频片段才出现这一节。
            // 序号约定：主音频算第 1 个，take_index i（0 基）显示为 "Take i+2"；
            // 总数 = GetClipTakeCount() + 1（主音频不计入 take 数）。
            //======================================================================
            // （用户定稿）：音频片段时间基准三模式。
            // wsola = 变速不变调（默认，占拍数恒定）；tape = 变速变调；
            // none = 不变速（一个采样不扭，长度随 BPM 拉长/缩短）。
            {
                const juce::String cur_mode = _model.GetClipAudioMode (clip_id);
                juce::PopupMenu mode_menu;
                mode_menu.addItem (401, juce::String (u8"变速不变调（跟速）"), true, cur_mode == "wsola");
                mode_menu.addItem (400, juce::String (u8"变速变调（跟速，音高跟着变）"), true, cur_mode == "tape");
                mode_menu.addItem (402, juce::String (u8"不变速（原样播放）"), true, cur_mode == "none");
                menu.addSubMenu (juce::String (u8"音频模式"), mode_menu);
            }

            const int take_count = _model.GetClipTakeCount (clip_id);
            if (take_count > 0)
            {
                const int active_take = _model.GetClipActiveTake (clip_id);
                menu.addSeparator();
                menu.addSectionHeader (juce::String (u8"Take（")
                                           + juce::String (take_count)
                                           + juce::String (u8" 个）"));
                menu.addItem (200, juce::String (u8"主音频（第 1 圈）"),
                              true, active_take < 0);
                for (int t = 0; t < take_count; ++t)
                    menu.addItem (201 + t, juce::String (u8"Take ")
                                               + juce::String (t + 2),
                                  true, active_take == t);
                // 拍板：只对已切换的 take 有意义（主音频本来就是正式音频）。
                menu.addItem (300, juce::String (u8"拍板：选定的 take 变成正式音频"),
                              active_take >= 0);
            }
        }
    }
    else if (! ClipClipboard::Items().empty())
    {
        // 空白处：粘贴到当前轨道与点击位置。
        menu.addItem (5, juce::String (u8"在此粘贴片段"));
    }

    // 自动化片段（规格）：菜单顶部列出最近操作过的 3 个控件快速绑定。
    if (track_type == TrackType::kAutomation && clip_id > 0)
    {
        menu.addSeparator();
        const auto& recent = RecentAutomationTargets::Get();
        if (recent.empty())
        {
            menu.addItem (20, juce::String (u8"暂无最近控件"), false);
        }
        else
        {
            for (int i = 0; i < (int) recent.size(); ++i)
            {
                menu.addItem (20 + i, juce::String (juce::String (u8"绑定到：")) + recent[(size_t) i].display_name,
                              true, false);
            }
        }
    }

    // （用户："时间轴现在不需要一个'循环Take'"）：
    // 循环录音不再需要开关 —— 时间轴上有循环区间、按下录音就是循环录，
    // 第 2 圈起自动新建轨道。旧的「循环录音（每圈一个 take）」菜单项既与这套语义
    // 冲突，又会让人以为要手动打开，已删除。

    // （用户："右键时间轴下半部分不显示结构标记新建"）：
    // 片段区（标尺以下）以前只有片段菜单，想新建标记必须跑去顶部那条细带子。
    // 现在把**同一组**标记条目挂到片段右键菜单末尾：结构标记 + 拍号标记，
    // 文案与顶部标记带完全一致（都带"第 N 小节第 M 拍"）。
    // 位置用右键点击处（click_beat），不是播放头 —— 所见即所得。
    menu.addSeparator();
    menu.addSectionHeader (juce::String (u8"标记"));
    menu.addItem (500, juce::String (u8"新建结构标记（")
                           + MarkerPositionText (click_beat) + juce::String (u8"）"));
    AddTempoMarkerMenuItems (menu, click_beat, 510);

    //==========================================================================
    // （用户："时间轴不应该分上下半，右键哪里显示的菜单应该一样"）：
    // 下面这几组原来只在标尺右键出现（标尺刻度 / 标记自身编辑 / 选区），
    // 现在并进同一份菜单 —— 标尺和片段区调用同一个 ShowClipContextMenu。
    // id 600+ 避开了片段菜单的 1..510。
    //==========================================================================
    menu.addSeparator();
    menu.addSectionHeader (juce::String (u8"标尺刻度"));
    menu.addItem (600, juce::String (u8"小节 / 拍"), true,
                  _ruler_scale == RulerScale::kBeats);
    menu.addItem (601, juce::String (u8"秒 / 时间"), true,
                  _ruler_scale == RulerScale::kSeconds);

    const auto all_markers = _model.GetMarkers();
    if (marker_index >= 0 && marker_index < (int) all_markers.size())
    {
        menu.addSeparator();
        menu.addSectionHeader (juce::String (u8"这个结构标记"));
        menu.addItem (610, juce::String (u8"重命名…"));
        for (int c = 0; c < kNumMarkerColours; ++c)
            menu.addItem (620 + c, juce::String (u8"颜色 ") + juce::String (c + 1),
                          true, c == all_markers[(std::size_t) marker_index].colour_index);
        menu.addItem (611, juce::String (u8"删除标记"));
    }

    bool loop_on_unified = false;
    double loop_a = 0.0, loop_b = 0.0;
    GetDisplayLoopRegion (loop_on_unified, loop_a, loop_b);
    if (loop_on_unified)
    {
        menu.addSeparator();
        menu.addSectionHeader (juce::String (u8"循环选区"));
        menu.addItem (630, juce::String (u8"清除选区"));
        menu.addItem (631, juce::String (u8"播放头到选区开头"));
    }

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [this, track_id, clip_id, click_beat, track_type,
                         marker_index, loop_a] (int result)
                        {
                            // 上下半共用的视图 / 标记 / 选区条目。
                            if (result == 600 || result == 601)
                            {
                                SetRulerScale (result == 600 ? RulerScale::kBeats
                                                             : RulerScale::kSeconds);
                                return;
                            }
                            if (result == 610 || result == 611
                                || (result >= 620 && result < 620 + kNumMarkerColours))
                            {
                                const auto marks = _model.GetMarkers();
                                if (marker_index < 0 || marker_index >= (int) marks.size())
                                    return;
                                const int mid = marks[(std::size_t) marker_index].id;
                                const double mbeat = marks[(std::size_t) marker_index].beat;
                                if (result == 610)
                                {
                                    OpenMarkerRename (mid, mbeat);
                                }
                                else if (result == 611)
                                {
                                    _model.BeginUndoTransactionIfIdle (juce::String (u8"删除标记"));
                                    _model.RemoveMarker (mid);
                                    _ruler.repaint();
                                    _edit_area.repaint();
                                }
                                else
                                {
                                    _model.BeginUndoTransactionIfIdle (juce::String (u8"标记颜色"));
                                    _model.SetMarkerColour (mid, result - 620);
                                    _ruler.repaint();
                                    _edit_area.repaint();
                                }
                                return;
                            }
                            if (result == 630 || result == 631)
                            {
                                if (result == 630)
                                    ClearSelectionAndRepaint();
                                else
                                {
                                    _engine.SetPlayheadBeats (loop_a);
                                    _ruler.repaint();
                                    _edit_area.repaint();
                                }
                                return;
                            }
                            // 标记条目先处理并返回，不参与下面那串片段动作。
                            if (result == 500)
                            {
                                const double at = juce::jmax (0.0, SnapBeatToGrid (click_beat));
                                _model.BeginUndoTransactionIfIdle (juce::String (u8"新建标记"));
                                const int new_id = _model.AddMarker (at, juce::String(), 0);
                                _ruler.repaint();
                                _edit_area.repaint();
                                if (new_id > 0)
                                    OpenMarkerRename (new_id, at);
                                return;
                            }
                            if (result >= 510 && result <= 513)
                            {
                                HandleTempoMarkerMenuResult (result, click_beat, 510);
                                return;
                            }
                            if (result == 1)
                            {
                                if (track_type == TrackType::kAudio)
                                    ChooseAndAddAudioClip (track_id, click_beat);
                                else if (track_type == TrackType::kInstrument)
                                    AddMIDIClipAt (track_id, click_beat);
                            }
                            else if (result == 2 && track_type == TrackType::kInstrument)
                            {
                                ImportMIDIFile (track_id, click_beat);
                            }
                            else if (result == 3 && clip_id > 0)
                            {
                                _engine.UnloadAudioClip (clip_id);
                                _model.RemoveClip (clip_id);
                            }
                            else if (result == 4 && clip_id > 0)
                            {
                                const bool multi = _selected_clip_ids.size() > 1
                                    && std::find (_selected_clip_ids.begin(), _selected_clip_ids.end(),
                                                 clip_id) != _selected_clip_ids.end();
                                if (multi)
                                    CopySelectedClips();
                                else
                                    CopyClipToClipboard (clip_id);
                            }
                            else if (result == 5)
                            {
                                PasteClipsAt (track_id, click_beat);
                            }
                            else if (result == 6 && clip_id > 0)
                            {
                                const bool multi = _selected_clip_ids.size() > 1
                                    && std::find (_selected_clip_ids.begin(), _selected_clip_ids.end(),
                                                 clip_id) != _selected_clip_ids.end();
                                if (multi)
                                    DuplicateSelectedClips();
                                else
                                    DuplicateClip (track_id, clip_id);
                            }
                            else if (result >= 700 && result <= 703 && clip_id > 0)
                            {
                                CreateBoundAutomationTrack (track_id, clip_id, result - 700);
                            }
                            else if (result == 7 && clip_id > 0)
                            {
                                ReplaceAudioClipFile (track_id, clip_id);
                            }
                            else if ((result == 400 || result == 401 || result == 402)
                                     && clip_id > 0)
                            {
                                // 音频模式三选一（SetClipAudioMode 自带 undo）。
                                if (result == 400)
                                    _model.SetClipAudioMode (clip_id, "tape");
                                else if (result == 401)
                                    _model.SetClipAudioMode (clip_id, "wsola");
                                else
                                    _model.SetClipAudioMode (clip_id, "none");
                                _edit_area.repaint();
                            }
                            else if (result == 50 && clip_id > 0)
                            {
                                ConvertClipToDrum (track_id, clip_id);
                            }
                            else if (result == 68 && clip_id > 0)
                            {
                                ShowDrumKeyDialog (track_id, clip_id);
                            }
                            else if (result >= 60 && result <= 67 && clip_id > 0)
                            {
                                static const int kPitches[] = { 36, 38, 39, 42, 46, 49, 45, 47 };
                                const int pitch = kPitches[result - 60];
                                _model.BeginUndoTransaction (juce::String (u8"鼓机 MIDI 键"));
                                _model.SetTrackDrumPitch (track_id, pitch);
                                // 鼓机片段只有一个音高：已有格子一起迁移。
                                const auto clip = _model.GetClip (clip_id);
                                const auto notes = clip.getChildWithName (kNodeNotes);
                                if (notes.isValid())
                                    for (const auto& note : notes)
                                        _model.SetNotePitch (clip_id,
                                            (int) note.getProperty (kPropNoteId), pitch);
                                _edit_area.repaint();
                            }
                            else if (result == 30 && clip_id > 0)
                            {
                                // （用户问题 2）：输入 dB 数值设置片段音量。
                                ShowClipGainDialog (clip_id);
                            }
                            else if (result == 31 && clip_id > 0)
                            {
                                _model.BeginUndoTransaction ("clip volume");
                                _model.SetClipGain (clip_id, 1.0);
                                _edit_area.repaint();
                            }
                            // 【】音频片段基础编辑。
                            else if (result == 40 && clip_id > 0)
                            {
                                // 在右键点击的位置切开（右段源内偏移自动接续）。
                                _model.BeginUndoTransaction ("split audio clip");
                                if (_model.SplitAudioClip (clip_id, click_beat) <= 0)
                                    _model.Undo();   // 空转兜底（理论上 can_split 已挡）
                                _edit_area.repaint();
                            }
                            else if (result == 41 && clip_id > 0)
                            {
                                _model.BeginUndoTransaction ("clip polarity invert");
                                _model.SetClipPolarityInvert (clip_id,
                                                              ! _model.GetClipPolarityInvert (clip_id));
                                _edit_area.repaint();
                            }
                            else if (result == 42 && clip_id > 0)
                            {
                                ShowClipFadeDialog (clip_id, true);
                            }
                            else if (result == 43 && clip_id > 0)
                            {
                                ShowClipFadeDialog (clip_id, false);
                            }
                            //==================================================================
                            // 菜单项 90（旧的「循环录音（每圈一个 take）」）已删除。
                            // 分支保留成显式空操作，只为让旧版布局里残留在回调里的 id 不会
                            // 掉进下面的 take 选择分支（id 空间重叠时最怕"点了没反应还改了别的"）。
                            //==================================================================
                            else if (result == 90)
                            {
                            }
                            else if (result >= 200 && result < 300 && clip_id > 0)
                            {
                                // 选 take：主音频 = -1，Take i+2 = result - 201（0 基 take_index）。
                                // ★ 必须走**引擎**的 ApplyClipTake：它解码 take 文件再写
                                // activeTake。只改模型属性的话，播放和波形都不会变
                                // （切 take 看起来"没反应"），这是实测踩到的坑。
                                const int want_take = result == 200 ? -1 : result - 201;
                                const juce::String take_error
                                    = _engine.ApplyClipTake (clip_id, want_take);
                                if (take_error.isNotEmpty())
                                    juce::AlertWindow::showMessageBoxAsync (
                                        juce::MessageBoxIconType::WarningIcon,
                                        juce::String (u8"切换 take 失败"), take_error);
                                juce::Component::SafePointer<TimelineComponent> safe (this);
                                juce::MessageManager::callAsync ([safe]
                                {
                                    if (safe.getComponent() != nullptr)
                                        safe->_edit_area.repaint();
                                });
                            }
                            else if (result == 300 && clip_id > 0
                                     && _model.GetClipActiveTake (clip_id) >= 0)
                            {
                                // 同样要走引擎版：CommitTake 会换 filePath，但解码缓冲
                                // 只有引擎知道（不解码就静音），长度修正也要按 take 实际时长。
                                const juce::String error =
                                    _engine.CommitClipTake (clip_id, _model.GetClipActiveTake (clip_id));
                                if (error.isNotEmpty())
                                {
                                    // 时间线现有的错误提示方式就是 AlertWindow（没有 toast 机制）。
                                    juce::AlertWindow::showMessageBoxAsync (
                                        juce::MessageBoxIconType::WarningIcon,
                                        juce::String (u8"拍板失败"), error);
                                }
                                juce::Component::SafePointer<TimelineComponent> safe (this);
                                juce::MessageManager::callAsync ([safe]
                                {
                                    if (safe.getComponent() != nullptr)
                                        safe->_edit_area.repaint();
                                });
                            }
                            else if (result >= 20 && result < 20 + 3)
                            {
                                const auto& recent = RecentAutomationTargets::Get();
                                const int idx = result - 20;
                                if (idx < (int) recent.size())
                                {
                                    const auto& entry = recent[(size_t) idx];
                                    _model.SetAutomationTarget (clip_id, entry.target);
                                    _edit_area.repaint();
                                }
                            }
                        });
}

// 复制片段到原片段右侧（单个）。
void TimelineComponent::DuplicateClip (int track_id, int clip_id)
{
    const auto clip = _model.GetClip (clip_id);
    if (! clip.isValid())
        return;
    const double start_beat = (double) clip.getProperty (kPropClipStartBeat);
    DuplicateClipAt (track_id, clip_id, start_beat + GetClipVisualLengthBeats (clip_id));
}

// 复制片段副本（多选 = 整组复制，第一个复本片段头挨着来源选区的尾巴）。
void TimelineComponent::DuplicateSelectedClips()
{
    struct Item { ClipboardClip entry; double len = 0.0; };
    std::vector<Item> items;
    double min_start = 1.0e30, max_end = 0.0;
    for (const int id : _selected_clip_ids)
    {
        const auto clip = _model.GetClip (id);
        if (! clip.isValid())
            continue;
        Item it;
        it.entry = MakeClipboardEntry (clip);
        it.len = GetClipVisualLengthBeats (id);
        min_start = juce::jmin (min_start, it.entry.start_beat);
        max_end = juce::jmax (max_end, it.entry.start_beat + it.len);
        items.push_back (std::move (it));
    }
    if (items.empty())
        return;
    _model.BeginUndoTransaction (juce::String (u8"复制片段副本"));
    std::vector<int> new_selection;
    for (const auto& it : items)
    {
        if (it.entry.track_id <= 0)
            continue;
        const int new_id = CreateClipCopyFromEntry (it.entry, it.entry.track_id,
                                                    max_end + (it.entry.start_beat - min_start));
        if (new_id > 0)
            new_selection.push_back (new_id);
    }
    if (! new_selection.empty())
        _selected_clip_ids = std::move (new_selection);
    _edit_area.repaint();
}

int TimelineComponent::DuplicateClipAt (int track_id, int clip_id, double start_beat)
{
    const auto clip = _model.GetClip (clip_id);
    if (! clip.isValid() || track_id <= 0)
        return 0;
    return CreateClipCopyFromEntry (MakeClipboardEntry (clip), track_id, start_beat);
}

// 在源片段上新建绑定自动化轨道。
// kind: 0 = 音量，1 = 声像，2 = 音高（都指向源轨默认推子），3 = 空自动化曲线。
void TimelineComponent::CreateBoundAutomationTrack (int track_id, int clip_id, int kind)
{
    const auto src_track = _model.GetTrack (track_id);
    const auto src_clip = _model.GetClip (clip_id);
    if (! src_track.isValid() || ! src_clip.isValid())
        return;
    const double start_beat = (double) src_clip.getProperty (kPropClipStartBeat, 0.0);
    const double length_beats = juce::jmax (0.25, GetClipVisualLengthBeats (clip_id));
    _model.BeginUndoTransaction (juce::String (u8"新建绑定自动化轨道"));
    const int auto_track = _model.AddAutomationTrack();
    if (auto_track <= 0)
        return;
    const juce::String src_name = src_track.getProperty (juce::Identifier ("name")).toString();
    static const char* kPrefix[] = { "音量自动化 · ", "声像自动化 · ",
                                    "音高自动化 · ", "自动化 · " };
    _model.SetTrackName (auto_track,
        juce::String::fromUTF8 (kPrefix[juce::jlimit (0, 3, kind)]) + src_name);
    const int new_clip = _model.AddAutomationClip (auto_track, start_beat, length_beats);
    if (new_clip <= 0)
        return;
    juce::String target;
    if (kind == 0)
        target = "track:" + juce::String (track_id) + ":volume";
    else if (kind == 1)
        target = "track:" + juce::String (track_id) + ":pan";
    else if (kind == 2)
        target = "track:" + juce::String (track_id) + ":pitch";
    if (target.isNotEmpty())
        _model.SetAutomationTarget (new_clip, target);
    _model.SetAutomationCurveMode (new_clip, 1);
    _selected_clip_ids.clear();
    _selected_clip_ids.push_back (new_clip);
    repaint();
}

// 更换音频片段文件（P3-9）：重新解码并修正长度。
void TimelineComponent::ReplaceAudioClipFile (int, int clip_id)
{
    auto chooser = std::make_unique<juce::FileChooser> (
        "Replace audio file",
        juce::File::getSpecialLocation (juce::File::userHomeDirectory),
        "*.wav;*.mp3;*.flac;*.ogg");
    auto* chooser_ptr = chooser.get();
    _pending_choosers.push_back (std::move (chooser));

    chooser_ptr->launchAsync (juce::FileBrowserComponent::openMode,
                              [this, clip_id] (const juce::FileChooser& fc)
                              {
                                  august::ClearChoosersLater (this, _pending_choosers);
                                  const auto file = fc.getResult();
                                  if (! file.exists() || clip_id <= 0)
                                      return;
                                  auto clip = _model.GetClip (clip_id);
                                  if (! clip.isValid())
                                      return;

                                  _engine.UnloadAudioClip (clip_id);
                                  clip.setProperty (juce::Identifier ("filePath"),
                                                     file.getFullPathName (), nullptr);
                                  clip.setProperty (kPropClipFileName, file.getFileName (), nullptr);
                                  const double length_seconds =
                                      _engine.LoadAudioClip (clip_id, file.getFullPathName());
                                  // 音频鼓机片段换音频只换发声采样，
                                  // 格子循环长度保持原样（否则 1 秒采样会把 4 小节
                                  // 片段截短，后面的格子全丢）。
                                  if (length_seconds > 0.0 && ! _model.IsDrumClip (clip_id))
                                  {
                                      // 按片段起点所在段的速度换算。
                                      const double clip_start_beat =
                                          (double) clip.getProperty (kPropClipStartBeat, 0.0);
                                      const double length_beats =
                                          _model.BeatsForSecondsAtBeat (clip_start_beat, length_seconds);
                                      _model.SetClipLengthBeats (clip_id, length_beats, false);
                                  }
                              });
}

// （用户要求）：把磁盘上的音频文件放到指定轨道/拍位置。
// 菜单导入（ChooseAndAddAudioClip）与**拖放**（EditAreaComponent::filesDropped）
// 共用这一条链路，保证两条路径行为完全一致（含"解码失败就移除片段"的兜底）。
int TimelineComponent::AddAudioFileToTrack (int track_id, double click_beat, const juce::File& file)
{
    if (track_id <= 0 || ! file.existsAsFile())
        return 0;

    // 先按 4 拍默认长度加入，解码后按实际时长修正。
    const double default_length = 4.0;
    const double snapped_beat = SnapBeatToGrid (click_beat);
    const int new_clip_id = _model.AddAudioClip (track_id, snapped_beat, default_length, file);
    if (new_clip_id <= 0)
        return 0;

    const double length_seconds = _engine.LoadAudioClip (new_clip_id, file.getFullPathName());
    if (length_seconds > 0.0)
    {
        // 按落点所在段的速度曲线换算秒 -> 拍。
        const double length_beats = _model.BeatsForSecondsAtBeat (snapped_beat, length_seconds);
        auto clip = _model.GetClip (new_clip_id);
        if (clip.isValid())
            clip.setProperty (kPropClipLengthBeats, length_beats, nullptr);
        return new_clip_id;
    }

    // 解码失败：移除无效片段并提示，避免无声播放。
    _model.RemoveClip (new_clip_id);
    juce::AlertWindow::showMessageBoxAsync (
        juce::MessageBoxIconType::WarningIcon, juce::String (u8"加载音频失败"),
        _engine.GetLastLoadError().isNotEmpty()
            ? _engine.GetLastLoadError()
            : "Unable to load the selected audio file.");
    return 0;
}

int TimelineComponent::ImportAudioFileAt (int track_id, double beat, const juce::File& file)
{
    return AddAudioFileToTrack (track_id, beat, file);
}

//==============================================================================
// （用户 20："支持拖入 midi 生成片段"）：菜单里本来就有这段逻辑，
// 但写在 FileChooser 的 lambda 里，拖放路径调不到。抽成同步函数让两者共用。
//==============================================================================
int TimelineComponent::ImportMidiFileAt (int track_id, double beat, const juce::File& file)
{
    if (track_id <= 0 || ! file.existsAsFile())
        return 0;

    august::ImportedMidiData data;
    if (! ReadMIDIFile (file, _model.GetBpm(), data) || data.notes.empty())
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::WarningIcon, juce::String (u8"导入 MIDI 失败"),
            juce::String (u8"读不出这个 MIDI 文件：") + file.getFullPathName());
        return 0;
    }

    const double snapped_beat = SnapBeatToGrid (beat);
    const double length_beats = juce::jmax (4.0, data.length_beats);
    const int new_clip_id = _model.AddMIDIClip (track_id, snapped_beat, length_beats);
    if (new_clip_id <= 0)
        return 0;

    for (const auto& note : data.notes)
        _model.AddNote (new_clip_id, note.pitch, note.start_beat,
                        note.length_beats, note.velocity, false, note.channel);
    if (! data.mpe_events.empty())
        _model.SetClipMpeData (new_clip_id, august::SerializeMpeEvents (data.mpe_events));
    return new_clip_id;
}

void TimelineComponent::ChooseAndAddAudioClip (int track_id, double click_beat)
{
    auto chooser = std::make_unique<juce::FileChooser> (
        "Choose audio file",
        juce::File::getSpecialLocation (juce::File::userHomeDirectory),
        GetAudioFileWildcard());
    auto* chooser_ptr = chooser.get();
    _pending_choosers.push_back (std::move (chooser));

    chooser_ptr->launchAsync (juce::FileBrowserComponent::openMode,
                              [this, track_id, click_beat] (const juce::FileChooser& fc)
                              {
                                  const auto file = fc.getResult();
                                  august::ClearChoosersLater (this, _pending_choosers);
                                  if (! file.existsAsFile())
                                      return;
                                  AddAudioFileToTrack (track_id, click_beat, file);
                              });
}

void TimelineComponent::AddMIDIClipAt (int track_id, double click_beat)
{
    const double snapped_beat = SnapBeatToGrid (click_beat);
    // 新片段长度按**落点所在小节**的小节长算（4 小节）——
    // 拍号中途变化后，仍用 0 那段的小节长会让片段正好卡在半个小节上。
    const double length_beats = 4.0 * _model.GetBeatsPerBarAt (snapped_beat);
    _model.AddMIDIClip (track_id, snapped_beat, length_beats);
}

void TimelineComponent::AddPatternClipAt (int track_id, double click_beat)
{
    // pattern 固定一个片段（固定长度），已有片段不再重复创建。
    if (_model.GetNumClips (track_id) > 0)
        return;

    const double snapped_beat = SnapBeatToGrid (click_beat);
    const double length_beats = 16.0;   // 固定长度（用户可在 pattern 编辑器中修改）
    // （用户第 8 项）：新建 pattern 自动建同名"组"，
    // 之后 pattern 内轨道的默认出口就是它（见 PatternEditorWindow::AddTrack）。
    if (const int pattern_clip_id = _model.AddPatternClip (track_id, snapped_beat, length_beats);
        pattern_clip_id > 0)
    {
        _model.CreateGroupForPattern (pattern_clip_id);
    }
}

// 自动化片段（ P2-6）：点击自动化轨道空白处创建（16 拍默认长度，
// 目标未绑定前不发声；双击片段打开曲线编辑器）。
void TimelineComponent::AddAutomationClipAt (int track_id, double click_beat)
{
    if (track_id <= 0)
        return;

    const double snapped_beat = SnapBeatToGrid (click_beat);
    const double length_beats = 16.0;
    const int new_clip_id = _model.AddAutomationClip (track_id, snapped_beat, length_beats);
    if (new_clip_id > 0 && OnOpenAutomationEditor)
        OnOpenAutomationEditor (track_id, new_clip_id);
}

void TimelineComponent::ImportMIDIFile (int track_id, double click_beat)
{
    auto chooser = std::make_unique<juce::FileChooser> (
        "Choose MIDI file",
        juce::File::getSpecialLocation (juce::File::userHomeDirectory),
        "*.mid;*.midi");
    auto* chooser_ptr = chooser.get();
    _pending_choosers.push_back (std::move (chooser));

    chooser_ptr->launchAsync (juce::FileBrowserComponent::openMode,
                              [this, track_id, click_beat] (const juce::FileChooser& fc)
                              {
                                  const auto file = fc.getResult();
                                  // 与拖放共用同一段导入逻辑。
                                  if (file.existsAsFile())
                                      ImportMidiFileAt (track_id, click_beat, file);
                                  august::ClearChoosersLater (this, _pending_choosers);
                              });
}

//==============================================================================
void TimelineComponent::CopySelectedClips()
{
    ClipClipboard::Items().clear();
    for (const int clip_id : _selected_clip_ids)
    {
        const auto clip = _model.GetClip (clip_id);
        if (clip.isValid())
            ClipClipboard::Items().push_back (MakeClipboardEntry (clip));
    }
}

TimelineComponent::ClipboardClip TimelineComponent::MakeClipboardEntry (const juce::ValueTree& clip)
{
    // 字段读法只有一处实现 —— ClipClipboard::MakeEntry
    //（pattern 编辑器复制时用的是同一个函数，不会再出现"这边少带鼓机标记"）。
    return ClipClipboard::MakeEntry (_model, clip);
}

// 右键片段：复制单个片段到剪贴板。
void TimelineComponent::CopyClipToClipboard (int clip_id)
{
    const auto clip = _model.GetClip (clip_id);
    if (! clip.isValid())
        return;
    ClipClipboard::Items().clear();
    ClipClipboard::Items().push_back (MakeClipboardEntry (clip));
}

// 右键空白处：把剪贴板粘贴到指定轨道与位置（保持片段间相对偏移）。
void TimelineComponent::PasteClipsAt (int track_id, double beat)
{
    PasteClipboardAt (track_id, beat);
}

//==============================================================================
// （用户："这些说明你还是没有真的把 pattern 内和 pattern 外一视同仁"）：
// 粘贴的唯一实现。`fallback_track_id > 0` = 粘到指定轨道（右键菜单）；
// `<= 0` = 用条目自己的来源轨道（Ctrl+V）。
// 旧实现里"右键粘贴"和"Ctrl+V 粘贴"是两份复制粘贴的代码：加一个新属性
//（比如鼓机标记）必须记得两边都写，忘一处就变成"某种粘贴方式丢东西"。
//==============================================================================
// 按一个剪贴板条目在指定轨道/起点生成一个副本。
int TimelineComponent::CreateClipCopyFromEntry (const ClipboardClip& entry, int target_track,
                                                double start_beat)
{
    if (target_track <= 0)
        return 0;
    const double at = juce::jmax (0.0, start_beat);

    // 自动化片段：与音频/MIDI 片段同样支持复制粘贴。
    if (entry.automation_target.isNotEmpty() || ! entry.automation_points.empty())
    {
        const int new_clip_id = _model.AddAutomationClip (target_track, at, entry.length_beats);
        if (new_clip_id <= 0)
            return 0;
        _model.SetAutomationTarget (new_clip_id, entry.automation_target);
        _model.SetAutomationCurveMode (new_clip_id, entry.automation_curve_mode);
        for (size_t pi = 0; pi < entry.automation_points.size(); ++pi)
        {
            const int point_id = _model.AddAutomationPoint (
                new_clip_id, entry.automation_points[pi].first,
                entry.automation_points[pi].second);
            if (point_id > 0 && pi < entry.automation_tensions.size()
                && std::abs (entry.automation_tensions[pi]) > 1.0e-6)
                _model.SetAutomationPointTension (new_clip_id, point_id,
                                                  entry.automation_tensions[pi]);
        }
        return new_clip_id;
    }

    if (entry.file_path.isNotEmpty())
    {
        const int new_clip_id = _model.AddAudioClip (
            target_track, at, entry.length_beats, juce::File (entry.file_path));
        if (new_clip_id <= 0)
            return 0;
        _engine.LoadAudioClip (new_clip_id, entry.file_path);
        _model.SetClipGain (new_clip_id, entry.gain, false);
        if (entry.is_drum)
        {
            _model.SetClipDrum (new_clip_id, true);
            for (const auto& note : entry.notes)
                _model.AddNote (new_clip_id, std::get<0> (note), std::get<1> (note),
                                std::get<2> (note), std::get<3> (note), true);
        }
        return new_clip_id;
    }

    const int new_clip_id = _model.AddMIDIClip (target_track, at, entry.length_beats);
    if (new_clip_id <= 0)
        return 0;
    for (const auto& note : entry.notes)
    {
        _model.AddNote (new_clip_id, std::get<0> (note), std::get<1> (note),
                        std::get<2> (note), std::get<3> (note),
                        entry.is_drum, std::get<4> (note));
    }
    if (entry.mpe_data.isNotEmpty())
        _model.SetClipMpeData (new_clip_id, entry.mpe_data);
    return new_clip_id;
}

void TimelineComponent::PasteClipboardAt (int fallback_track_id, double beat)
{
    auto& clipboard = ClipClipboard::Items();
    if (clipboard.empty())
        return;

    double min_start = clipboard[0].start_beat;
    for (const auto& entry : clipboard)
        min_start = juce::jmin (min_start, entry.start_beat);

    const double paste_base = SnapBeatToGrid (beat);
    _model.BeginUndoTransaction ("paste clips");

    int pasted = 0;
    for (const auto& entry : clipboard)
    {
        const double offset = entry.start_beat - min_start;
        const int target_track = fallback_track_id > 0 ? fallback_track_id : entry.track_id;
        if (CreateClipCopyFromEntry (entry, target_track, paste_base + offset) > 0)
            ++pasted;
    }

    // 一条都没粘上：明确告知。
    if (pasted == 0)
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::InfoIcon,
            juce::String (u8"粘贴失败"),
            juce::String (u8"这条轨道放不下剪贴板里的片段类型"
                          u8"（音频片段要落到音频轨，MIDI 片段要落到乐器轨）。"));
    }
}

void TimelineComponent::PasteClips()
{
    // Ctrl+V = “复制片段副本”——放在来源选区尾巴之后，
    // 第一个片段头挨着来源尾巴（不再贴到播放头）。
    auto& clipboard = ClipClipboard::Items();
    if (clipboard.empty())
        return;
    double min_start = clipboard[0].start_beat;
    double max_end = 0.0;
    for (const auto& entry : clipboard)
    {
        min_start = juce::jmin (min_start, entry.start_beat);
        max_end = juce::jmax (max_end, entry.start_beat + entry.length_beats);
    }
    _model.BeginUndoTransaction (juce::String (u8"粘贴片段副本"));
    int pasted = 0;
    for (const auto& entry : clipboard)
    {
        if (entry.track_id <= 0)
            continue;
        const double start = max_end + (entry.start_beat - min_start);
        if (CreateClipCopyFromEntry (entry, entry.track_id, start) > 0)
            ++pasted;
    }
    if (pasted == 0)
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::InfoIcon,
            juce::String (u8"粘贴失败"),
            juce::String (u8"剪贴板里的片段找不到对应轨道。"));
    }
}

bool TimelineComponent::keyPressed (const juce::KeyPress& key)
{
    const auto modifiers = key.getModifiers();
    const int code = key.getKeyCode();

    // 字母键的 keyCode 大小写不统一，比较时同时接受两种。
    auto is_letter = [code] (juce_wchar letter)
    {
        return code == (int) letter || code == (int) juce::CharacterFunctions::toUpperCase (letter);
    };

    if (modifiers.isCommandDown())
    {
        if (is_letter ('c'))
        {
            CopySelectedClips();
            return true;
        }
        if (is_letter ('v'))
        {
            PasteClips();
            return true;
        }
        if (is_letter ('z') && ! modifiers.isShiftDown())
        {
            _model.Undo();
            return true;
        }
        if (is_letter ('y') || (is_letter ('z') && modifiers.isShiftDown()))
        {
            _model.Redo();
            return true;
        }
    }

    //--------------------------------------------------------------------------
    // 数字键跳标记；**改成 Ctrl+数字**。
    // 原因：用户要求把**裸数字键**做成全局视图快捷（1 选择 / 2 切割 / 3 节拍器 …）。
    // 时间线通常拿着键盘焦点，如果这里继续吃掉裸数字，主界面那套永远轮不到。
    // 跳标记是很常用的导航，保留但加 Ctrl：
    // Ctrl+1..9 = 跳到第 N 个标记（按 beat 升序），Ctrl+0 = 回到开头。
    //--------------------------------------------------------------------------
    if (modifiers.isCommandDown() && ! modifiers.isAltDown()
        && code >= (int) '0' && code <= (int) '9')
    {
        const auto markers = _model.GetMarkers();
        if (code == (int) '0')
        {
            _engine.SetPlayheadBeats (0.0);
            _edit_area.repaint();
            _ruler.repaint();
            return true;
        }
        const int n = code - (int) '0';
        if (n <= (int) markers.size())
        {
            _engine.SetPlayheadBeats (markers[(std::size_t) (n - 1)].beat);
            _edit_area.repaint();
            _ruler.repaint();
            return true;
        }
    }

    return false;
}

void TimelineComponent::NotifyModelChanged()
{
    UpdateEditAreaSize();
    _edit_area.repaint();
    _ruler.repaint();
}

void TimelineComponent::valueTreeChildAdded (juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded)
{
    // 标记增删只重绘（同上：不要为一次点击重建整条 lane 列表）。
    if (parentTree.getType() == juce::Identifier ("TempoMap")
        || childWhichHasBeenAdded.getType() == juce::Identifier ("TempoMap")
        || childWhichHasBeenAdded.getType() == juce::Identifier ("Tempo")
        // 结构标记增删同样只重绘（标记不占 lane，不需要重建布局）。
        || parentTree.getType() == juce::Identifier ("Markers")
        || childWhichHasBeenAdded.getType() == juce::Identifier ("Marker"))
    {
        _ruler.repaint();
        _edit_area.repaint();
        return;
    }
    NotifyModelChanged();
}

void TimelineComponent::valueTreeChildRemoved (juce::ValueTree& parentTree,
                                              juce::ValueTree& childWhichHasBeenRemoved,
                                              int indexFromWhichChildWasRemoved)
{
    if (parentTree.getType() == juce::Identifier ("TempoMap")
        || childWhichHasBeenRemoved.getType() == juce::Identifier ("TempoMap")
        || childWhichHasBeenRemoved.getType() == juce::Identifier ("Tempo")
        // 结构标记删除同样只重绘。
        || parentTree.getType() == juce::Identifier ("Markers")
        || childWhichHasBeenRemoved.getType() == juce::Identifier ("Marker"))
    {
        _ruler.repaint();
        _edit_area.repaint();
        return;
    }
    ignoreUnused (indexFromWhichChildWasRemoved);
    NotifyModelChanged();
}

void TimelineComponent::valueTreeChildOrderChanged (juce::ValueTree& parentTree, int oldIndex,
                                                     int newIndex)
{
    ignoreUnused (parentTree, oldIndex, newIndex);
    // 轨道顺序变了 -> lane 顺序也变了，必须重建 + 重新布局 + 重绘。
    RefreshLanes();
    resized();
    NotifyModelChanged();
}

void TimelineComponent::valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property)
{
    //--------------------------------------------------------------------------
    // 拖速度/拍号标记会连续改属性。这里只重绘，不走
    // NotifyModelChanged()（那会重建 lane 列表 + 重算内容宽度），
    // 否则拖动时每一步都在做全量布局，手感直接卡住。
    //--------------------------------------------------------------------------
    if (tree.getType() == juce::Identifier ("Tempo")
        || tree.getType() == juce::Identifier ("TempoMap")
        // 拖标记旗 / 改名 / 换色连续改属性，只重绘（不重建 lane 列表）。
        || tree.getType() == juce::Identifier ("Marker"))
    {
        _ruler.repaint();
        _edit_area.repaint();
        return;
    }

    if (property == kPropGridDivision)
    {
        _grid_combo.setSelectedId ((int) _model.GetGridDivision() + 1, juce::dontSendNotification);
        NotifyModelChanged();
    }
    // （用户："秒轴时，编辑区节拍线修改不实时"）：
    // BPM 自动化的拐点改动会重算积分曲线 → 秒轴下每一根拍线/小节线的横坐标都变。
    // 旧实现这里没有分支，自动化点改了属性直接落到函数末尾什么都不做，
    // 只有自动化编辑器自己重绘，时间轴编辑区的网格停在旧位置（看起来"不实时"）。
    else if (tree.getType() == juce::Identifier ("Point"))   // 自动化关键点
    {
        // （用户："曲线变速时，秒轴显示似乎不会改变"）：BPM 曲线改
        // 张力/形状也只改 Point 的属性；既要重绘标尺，也要重算按秒轴映射的
        // 内容宽度（旧实现只 repaint，滚动范围仍按旧曲线）。
        UpdateEditAreaSize();
        _ruler.repaint();
        _edit_area.repaint();
    }
    else if (property == juce::Identifier ("bpm")
             || property == juce::Identifier ("timeSigNum")
             || property == juce::Identifier ("timeSigDen")
             || tree.getType() == juce::Identifier ("Track")
             // （用户问题 3）：绑定组折叠/展开会改变 lane 的可见内容
             // （隐藏轨道 lane 画成空白占位），必须立刻重绘。
             || tree.getType() == juce::Identifier ("Module")
             || tree.getType() == kTypeClip)
    {
        NotifyModelChanged();
    }
}

int TimelineComponent::GetBeatsPerBar() const
{
    return juce::jmax (1, (int) std::ceil ((double) _model.GetTimeSigNum() * 4.0 / _model.GetTimeSigDen()));
}

//==============================================================================
// （用户定稿）：音频片段宽度 = 视觉拉伸语义的唯一实现。
// · 不变速（none）：听感时长恒定。
// - 秒轴：width = 真实秒 × px/s —— **不随 BPM 变**。
// 旧实现拿"起点 BPM 换算秒数"，BPM 一变片段就跟着胖瘦（用户看到
// "错误的拉伸"）；听起来也不该变，所以宽窄一变就是骗人。
// - 拍轴：必须**拉伸** —— 指针像素速度随 BPM 变了，只有把片段画到
// "真实秒对应的那个拍位"上（BeatAtSeconds），"指针指哪就播哪"才成立。
// 旧实现用固定秒宽，拍轴下不拉伸（用户说的"错误的没拉伸"）。
// · 变速（wsola / tape）：音频被拉满整个拍跨。
// - 拍轴：width = 拍数 × 每拍像素（恒等，不拉伸）。
// - 秒轴：BeatToX 差值本身就是积分秒 → 自然随 BPM 拉伸。
//==============================================================================
double TimelineComponent::GetClipVisualLengthBeats (int clip_id) const
{
    const auto clip = _model.GetClip (clip_id);
    if (! clip.isValid())
        return 0.0;
    const double start_beat = (double) clip.getProperty (juce::Identifier ("startBeat"), 0.0);
    const double length_beats = (double) clip.getProperty (juce::Identifier ("lengthBeats"), 0.0);
    // 自动化片段尾巴随最后一个关键点拓宽（像 MIDI 片段一样）。
    if (_model.IsAutomationClip (clip_id))
    {
        double last_beat = length_beats;
        for (const auto& pt : _model.GetAutomationPoints (clip_id))
            last_beat = juce::jmax (last_beat, pt.first);
        return last_beat;
    }
    if (! _model.IsAudioClip (clip_id) || _model.GetClipAudioMode (clip_id) != "none")
        return length_beats;

    const double sr = _engine.GetDecodedClipSampleRate (clip_id);
    const double samples = _engine.GetDecodedClipSampleLength (clip_id);
    if (! (sr > 1.0 && samples > 1.0))
        return length_beats;
    double audio_seconds = samples / sr;
    // none 模式下显式倍率 != 1 时，内容已被预伸缩成 源/ratio 秒。
    audio_seconds /= juce::jmax (0.25, _model.GetClipStretchRatio (clip_id));
    const double source_beats = _model.BeatsForSecondsAtBeat (start_beat, audio_seconds);
    // 模型长度（例如手动拉长后）比源时长更长时按模型；源时长按当前速度折算
    // 更长时按源 —— 保证画出来的范围永远 = 能点中的范围。
    return juce::jmax (length_beats, source_beats);
}

double TimelineComponent::ComputeAudioClipWidthPx (int clip_id) const
{
    const auto clip = _model.GetClip (clip_id);
    if (! clip.isValid())
        return 0.0;

    const double start_beat = (double) clip.getProperty (juce::Identifier ("startBeat"), 0.0);
    const double length_beats = GetClipVisualLengthBeats (clip_id);
    // 拍轴/秒轴都由 BeatToX 换算成像素（秒轴下 BeatToX 已经按积分秒走），
    // 与命中判定/切割共用 GetClipVisualLengthBeats 这一个长度。
    return BeatToX (start_beat + length_beats) - BeatToX (start_beat);
}

} // namespace august
