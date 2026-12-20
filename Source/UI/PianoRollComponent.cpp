#include "PianoRollComponent.h"
#include "UI/PathFill.h"
#include "UI/AutomationHandle.h"
#include "Theme.h"
#include "SpaceKeyHandler.h"
#include "NoteEditOps.h"
#include "AppSettings.h"   // 第 54 轮：可折叠工具组的展开状态持久化
#include "PianoRollSettings.h"   // 第 83 轮 B7：钢琴窗设置持久化
#include "UiAnim.h"              // 第 134 轮：按下脉冲 / 平滑缩放
#include <map>
#include <unordered_map>
#include <unordered_set>   // 【第 32 轮】选区查询哈希集（paint 每帧构建一次）

namespace august {

//==============================================================================
// 第 108 轮（用户："对于各种主题颜色要能正确适配"）：
// 这些原来是文件级 `const juce::Colour`（进程启动时定死），选亮色主题时
// 主界面就会"半黑半白"。改成函数：每次 paint 现取主题槽位。
//==============================================================================
namespace {
juce::Colour kBackgroundColour()
{
    return august::ui::Theme::Current().canvas_bg;
}

juce::Colour kSubGridColour()
{
    return august::ui::Theme::Current().grid_line.darker (0.30f);
}

juce::Colour kBeatLineColour()
{
    return august::ui::Theme::Current().grid_line.brighter (0.30f);
}

juce::Colour kBarLineColour()
{
    return august::ui::Theme::Current().grid_line.brighter (0.55f);
}

juce::Colour kPitchLineColour()
{
    return august::ui::Theme::Current().grid_line.darker (0.45f);
}

juce::Colour kOctaveLineColour()
{
    return august::ui::Theme::Current().grid_line;
}

juce::Colour kScaleFillColour()
{
    return august::ui::Theme::Current().row_tint;
}

juce::Colour kPlayheadColour()
{
    return august::ui::Theme::Current().accent;
}

juce::Colour kSelectionColour()
{
    // 第 144 轮：selection 在浅色预设里是接近白的浅蓝，半透明压上去看不见；
    // 统一用 accent 打底，深浅主题都能看出"选中了"。
    return august::ui::Theme::Current().accent.withAlpha (0.28f);
}

juce::Colour kSelectionBorderColour()
{
    return august::ui::Theme::Current().selection;
}

//==============================================================================
// 第 139 轮（用户："依旧有这种BUG出现"，截图里网格区一片密集竖线残影）：
// 播放线的**绘制宽度**与**局部重绘宽度**必须由同一组常量派生。
// 旧代码绘制用硬编码 12px（x-6 … x+6），重绘用 band_w = 4 —— 两边各差 4px，
// 那 4px 的白色外光/白边落在脏区之外永远擦不掉，播放线每移动一次就沉淀一条，
// 几十帧后变成一片竖线。今后改宽度只改这里。
//==============================================================================
constexpr float kPlayheadHalfWidth = 6.0f;                  // 外光半宽
constexpr int   kPlayheadRepaintBandWidth = 16;             // ≥ 2*6 再加抗锯齿余量
} // namespace



// 第 103 轮 f 探针用：最近一次 LaneComponent::paint 实际画出的手柄条数。
// 放在文件级（而非类成员）以避免改动类布局导致的 ABI 重编连锁。
static std::atomic<int> g_lane_handle_count { 0 };





// 音符剪贴板定义（跨钢琴窗实例共享）。
std::vector<std::tuple<int, double, double, double, double>> PianoRollComponent::_note_clipboard;

namespace {






// 调内行填充（第 8 轮）：调内行与根音行同色同浅（用户要求"一样浅"）。




// 第 20 轮（用户问题 8）：音符渐变的两个端点偏移与右端圆角。
constexpr float kNoteTopBrighten = 0.42f;    // 渐变顶部提亮量
constexpr float kNoteBottomDarken = 0.30f;   // 渐变底部压暗量
// 第 83 轮 B10：右端圆角半径 = 音符高度 * 该比例（原来写死 2.5px，与高度无关）。
// 第 84 轮 ⑤：10% → 20%（右端更圆，音符边界更容易分辨）。
constexpr float kNoteCornerRadiusRatio = 0.20f;
// 第 83 轮 B13：力度 -> 填充 alpha 的线性区间（轻音更淡）与缓存量化档数。
// 第 90 轮：下限从 0.35 提到 0.82 —— 轻音只是"稍淡"，绝不会淡到像幽灵层
// （用户把 0.35 的填充直接当成"透明 bug"报了三次）。
// 第 99 轮：恢复"力度低 = 更透明"的可见梯度（第 90 轮抬高到 0.82 是为了掩盖
// 幽灵层污染 bug，根因修掉后不再需要）。0.55 起步仍保证最弱音符清晰可辨。
constexpr float kNoteAlphaBase = 0.55f;
constexpr float kNoteAlphaRange = 0.45f;
constexpr int kNoteAlphaSteps = 16;
const juce::Identifier kPropTrackId { "id" };
const juce::Identifier kPropTrackName { "name" };
const juce::Identifier kPropTrackColour { "colour" };
const juce::Identifier kPropClipId { "id" };
const juce::Identifier kPropClipStartBeat { "startBeat" };
const juce::Identifier kIdAutoPoints { "Points" };
const juce::Identifier kIdClipsNode { "Clips" };
const juce::Identifier kIdTracksNode { "Tracks" };
const juce::Identifier kIdAutoBeat { "beat" };
const juce::Identifier kIdAutoValue { "value" };
const juce::Identifier kIdAutoPoint { "Point" };
const juce::Identifier kIdAutoTarget { "target" };
const juce::Identifier kPropClipLengthBeats { "lengthBeats" };
const juce::Identifier kPropNoteId { "id" };
const juce::Identifier kPropNotePitch { "pitch" };
const juce::Identifier kPropNoteStartBeat { "startBeat" };
const juce::Identifier kPropNoteLengthBeats { "lengthBeats" };
const juce::Identifier kPropNoteVelocity { "velocity" };
const juce::Identifier kPropNotePan { "pan" };
// 第 54 轮（表现力层）：音符表情值 0..1（与 ProjectModelInternal.h 同值）。
const juce::Identifier kPropNoteExpression { "expression" };
const juce::Identifier kNodeNotes { "Notes" };
} // namespace

//==============================================================================
PianoRollWindow::PianoRollWindow (std::function<void()> on_closed)
    : juce::DocumentWindow (juce::String (u8"钢琴窗 · August"), august::ui::Theme::GetWindowBackground(), juce::DocumentWindow::allButtons),
      _on_closed (std::move (on_closed))
{
    setUsingNativeTitleBar (false);   // 第 105 轮：统一深色自绘标题栏
    setResizable (true, false);
    setSize (1040, 640);
}

void PianoRollWindow::closeButtonPressed()
{
    // 不能在窗口自身的回调中删除自身（JUCE 在回调返回后仍会使用窗口对象，
    // 同步 reset() 会 use-after-free 崩溃）；延后到消息循环执行。
    juce::MessageManager::callAsync ([on_closed = _on_closed] { on_closed(); });
}

// 第 140 轮：最小化 / 切走时收掉还按着的试听音（否则它会一直响）。
void PianoRollWindow::minimisationStateChanged (bool isNowMinimised)
{
    juce::DocumentWindow::minimisationStateChanged (isNowMinimised);
    if (isNowMinimised)
        if (auto* roll = dynamic_cast<PianoRollComponent*> (getContentComponent()))
            roll->ReleaseAllPreviews();
}

void PianoRollWindow::activeWindowStatusChanged()
{
    juce::DocumentWindow::activeWindowStatusChanged();
    if (! isActiveWindow())
        if (auto* roll = dynamic_cast<PianoRollComponent*> (getContentComponent()))
            roll->ReleaseAllPreviews();
}

//==============================================================================
PianoRollComponent::PianoRollComponent (ProjectModel& model, int track_id, int clip_id,
                                        double pattern_loop_beats)
    : _model (model), _track_id (track_id), _clip_id (clip_id),
      _keyboard (*this), _note_grid (*this), _lane (*this),
      _lane_divider (*this), _seek_bar (*this), _ruler (*this),
      _pattern_loop_beats (juce::jmax (0.0, pattern_loop_beats))
{
    //==========================================================================
    // 第 83 轮 B7：构造时读回上次钢琴窗设置（网格单位 / 横纵缩放 / 当前工具）。
    // 放在所有 UI 初始化之前：下面 _grid_combo.setSelectedId / UpdateZoomLabel
    // / lane 标签都直接读这些成员，读回的值必须已经就位。逐项钳到合法范围，
    // 文件不存在或脏数据都退化成原来的默认值（不会让窗口打不开）。
    //
    // 第 84 轮 ③：网格的初始值**只来自这里**（成员默认 kGrid1_4），
    // 不再用 ProjectModel::GetGridDivision() —— 主界面 / 钢琴窗 / 自动化窗口
    // 三套网格各自独立，互相不读写。
    //==========================================================================
    const auto saved = PianoRollSettings::Load();
    if (saved.grid_division >= 0)
        _grid_division = (GridDivision) juce::jlimit (
            0, juce::jmax (0, ProjectModel::GetNumGridDivisions() - 1),
            saved.grid_division);
    _pixels_per_beat = juce::jlimit (kMinPixelsPerBeat, kMaxPixelsPerBeat,
                                     saved.pixels_per_beat);
    _key_height = juce::jlimit (kMinKeyHeight, kMaxKeyHeight, saved.key_height);
    _lane_mode = (LaneMode) juce::jlimit (0, 2, saved.lane_mode);

    const auto track = _model.GetTrack (_track_id);
    _title_label.setText (juce::String (u8"钢琴窗 — ")
                              + (track.isValid() ? track.getProperty (kPropTrackName).toString()
                                                 : juce::String (u8"未知轨道")),
                          juce::dontSendNotification);
    _title_label.setJustificationType (juce::Justification::centredLeft);
    august::ui::Theme::BindLabelTextColour (_title_label, true);
    _title_label.setFont (august::ui::UiFontOptions (13.0f, juce::Font::bold));
    addAndMakeVisible (_title_label);
    addAndMakeVisible (_manual_button);

    // 本地网格细分（不与时间线同步）。
    _grid_label.setText (u8"网格", juce::dontSendNotification);
    _grid_label.setJustificationType (juce::Justification::centredRight);
    august::ui::Theme::BindColour (_grid_label, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    addAndMakeVisible (_grid_label);

    // 第 15 轮（用户问题 1）：网格名称改为音值 + 拍数，并由模型统一提供，
    // 与时间线/自动化编辑器保持一致（此前各处各写一份标签且语义为"几分之几拍"）。
    for (int i = 0; i < ProjectModel::GetNumGridDivisions(); ++i)
        if (ProjectModel::IsGridDivisionVisible ((GridDivision) i))
            _grid_combo.addItem (ProjectModel::GetGridDivisionName ((GridDivision) i), i + 1);
    _grid_combo.setSelectedId ((int) _grid_division + 1, juce::dontSendNotification);
    _grid_combo.onChange = [this]
    {
        SetLocalGridDivision ((GridDivision) (_grid_combo.getSelectedId() - 1));
    };
    addAndMakeVisible (_grid_combo);

    // 调式设置（第 4 轮）：12 个根音 + 调式分开选择。
    _scale_label.setText (u8"音阶", juce::dontSendNotification);
    _scale_label.setJustificationType (juce::Justification::centredRight);
    august::ui::Theme::BindColour (_scale_label, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    addAndMakeVisible (_scale_label);

    static const char* kRootNames[] = { "C", "C#", "D", "D#", "E", "F", "F#",
                                        "G", "G#", "A", "A#", "B" };
    // 第 84 轮 ④：根音从设置读回（-1 = 文件里没有 → jlimit 落回 0 = C）。
    _scale_root = juce::jlimit (0, 11, saved.scale_root);
    for (int i = 0; i < 12; ++i)
        _scale_root_combo.addItem (juce::String (kRootNames[i]), i + 1);
    _scale_root_combo.setSelectedId (_scale_root + 1, juce::dontSendNotification);
    _scale_root_combo.onChange = [this]
    {
        SetScaleRoot (_scale_root_combo.getSelectedId() - 1);
    };
    addAndMakeVisible (_scale_root_combo);

    // 调式列表（第 14 轮扩展为 26 项）：已有项不动，追加新音阶。
    static const char* kScaleNames[] = { "Major", "Natural Minor", "Harmonic Minor",
                                         "Melodic Minor", "Major Pentatonic", "Minor Pentatonic",
                                         "Blues", "Dorian", "Phrygian", "Lydian",
                                         "Mixolydian", "Locrian",
                                         "Minor 6 Pentatonic", "Major Blues",
                                         "Phrygian Dominant", "Double Harmonic", "Lydian Dominant",
                                         "Whole Tone", "Half-Whole Diminished",
                                         "Whole-Half Diminished", "Altered Scale",
                                         "Major Bebop", "Dominant Bebop", "Dorian Bebop",
                                         "In Scale", "Chromatic" };
    for (int i = 0; i < (int) juce::numElementsInArray (kScaleNames); ++i)
        _scale_type_combo.addItem (juce::String (kScaleNames[i]), i + 1);
    // 第 84 轮 ④：音阶类型同样从设置读回（夹到列表范围，脏数据不会越界）。
    _scale_type_index = juce::jlimit (0, (int) juce::numElementsInArray (kScaleNames) - 1,
                                      saved.scale_type);
    _scale_type_combo.setSelectedId (_scale_type_index + 1, juce::dontSendNotification);
    _scale_type_combo.onChange = [this]
    {
        SetScaleType (_scale_type_combo.getSelectedId() - 1);
    };
    addAndMakeVisible (_scale_type_combo);

    // 第 17 轮（用户问题 11）：横向/纵向缩放分别可调。
    // 以网格视口中心为锚点做缩放（按钮缩放没有鼠标位置可用）。
    auto zoom_anchor = [this]
    {
        return juce::Point<float> ((float) (_grid_viewport.getViewPositionX()
                                            + _grid_viewport.getWidth() / 2),
                                   (float) (_grid_viewport.getViewPositionY()
                                            + _grid_viewport.getHeight() / 2));
    };
    auto make_zoom_button = [this, zoom_anchor] (juce::TextButton& button,
                                                 const juce::String& text,
                                                 const juce::String& tooltip,
                                                 double factor, bool horizontal)
    {
        button.setButtonText (text);
        button.setTooltip (tooltip);
        // 第 27 轮（**崩溃修复**）：这里必须**按值**捕获 zoom_anchor。
        // 旧代码写的是 `&zoom_anchor`，而 onClick 的生命周期是"按钮的一生"，
        // 远远超出构造函数；构造函数一返回，那个栈上的局部 lambda 就销毁了，
        // 于是点四个缩放按钮中的任何一个 = 在失效栈内存上调用 std::function。
        // 崩溃现场的 `read at 0xffffffffffffffff` 与 `rax=0x4071a00000003880`
        // （栈里残留的一个 double ≈282.0 的位模式）正是这个悬垂读。
        button.onClick = [this, zoom_anchor, factor, horizontal]
        {
            ZoomAt (zoom_anchor(), factor, horizontal, ! horizontal);
        };
        addAndMakeVisible (button);
    };
    // 第 139 轮（用户："钢琴窗视图调整还是用两个+-"）：缩放从列表恢复成两组「−/+」。
    // 列表看起来整齐，但缩进缩出一次要"点开→瞄准→点"，实际手感反而更差。
    // 保留「视图 ▾」只放预设倍率，日常微调走这四颗按钮（横/纵各一对）。
    make_zoom_button (_zoom_x_out_button, u8"横−", u8"横向缩小（拍变窄）", 1.0 / 1.25, true);
    make_zoom_button (_zoom_x_in_button, u8"横+", u8"横向放大（拍变宽）", 1.25, true);
    make_zoom_button (_zoom_y_out_button, u8"纵−", u8"纵向缩小（键变矮，可见音域更宽）",
                      1.0 / 1.25, false);
    make_zoom_button (_zoom_y_in_button, u8"纵+", u8"纵向放大（键变高）", 1.25, false);

    _zoom_label.setJustificationType (juce::Justification::centredLeft);
    august::ui::Theme::BindColour (_zoom_label, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    _zoom_label.setTooltip (u8"当前缩放（横向/纵向）：100% = 默认");
    addAndMakeVisible (_zoom_label);
    UpdateZoomLabel();

    //==========================================================================
    // 第 134 轮：顶栏改「列表」—— 一个「视图」装预设倍率，一个「工具」装批量编辑。
    // 第 139 轮：缩放微调已恢复成「横−/横+/纵−/纵+」四颗按钮，列表里只留预设。
    //==========================================================================
    _view_menu_button.setButtonText (juce::String (u8"视图 ▾"));
    _view_menu_button.setTooltip (juce::String (u8"缩放预设倍率"));
    _view_menu_button.setWantsKeyboardFocus (false);
    _view_menu_button.onClick = [this]
    {
        august::ui::Pulse (_view_menu_button);
        ShowViewMenu();
    };
    addAndMakeVisible (_view_menu_button);

    _tools_menu_button.setButtonText (juce::String (u8"工具 ▾"));
    _tools_menu_button.setTooltip (juce::String (u8"量化 / 切割 / 人性化 / 对照显示"));
    _tools_menu_button.setWantsKeyboardFocus (false);
    _tools_menu_button.onClick = [this]
    {
        august::ui::Pulse (_tools_menu_button);
        ShowToolsMenu();
    };
    addAndMakeVisible (_tools_menu_button);

    // 倍率文字与两个旧工具组退出顶栏（缩放由四颗按钮 + 视图列表接管）。
    for (juce::Component* retired : { (juce::Component*) &_zoom_label,
                                      (juce::Component*) &_group_header_notes,
                                      (juce::Component*) &_group_header_context })
        retired->setVisible (false);
    _group_notes.SetExpanded (false, false);
    _group_context.SetExpanded (false, false);

    // 按钮是在 _zoom_label 之后才建的，上面那次 UpdateZoomLabel() 还改不到它 ——
    // 这里补一次，让「视图 129/108% ▾」从打开窗口的第一帧就是对的。
    UpdateZoomLabel();

    // 播放（第 7 轮；第 8 轮起无模式下拉——模式由所在窗口决定，见 MainComponent）。
    _play_button.setButtonText (u8"试听");
    _play_button.setTooltip (u8"播放本片段（空格）");
    august::ui::Theme::BindColour (_play_button, juce::TextButton::buttonColourId, august::ui::ThemeSlot::control_bg);
    _play_button.onClick = [this]
    {
        august::ui::Pulse (_play_button, 0.6f, 80);
        HandlePlayButton();
    };
    addAndMakeVisible (_play_button);

    //==========================================================================
    // 第 19 轮：音符批量编辑工具条（用户问题 7/8）。
    // 刻意把"量化"拆成四个显式按钮，而不是塞进一个对话框：
    // 编曲时这些操作会被反复点（每改一段就量化一次），藏在两层菜单后面会很烦。
    _quantize_button.setTooltip (u8"把选中音符的起点对齐到当前网格");
    _quantize_button.onClick = [this] { ApplyQuantize(); };
    addAndMakeVisible (_quantize_button);

    // 第 139 轮：删掉与「切割」重复的「按网格拆分音符」按钮（逻辑完全相同）。
    // 第 83 轮 B22：新增「切割」按钮 —— 按当前网格把跨网格线的音符切开。
    _cut_button.setTooltip (u8"按当前网格把所有跨网格线的音符切开");
    _cut_button.onClick = [this] { ApplyCutAtGrid(); };
    addAndMakeVisible (_cut_button);

    // 第 83 轮 B6：删除「统一音量」按钮（多选后拖底部 lane 即同步同一力度）。
    // 第 83 轮 B11：人性化改为"点按钮弹输入强度再执行"，工具条不再常驻滑杆。
    _humanize_button.setTooltip (u8"人性化");
    _humanize_button.onClick = [this] { ShowHumanizeStrengthDialog(); };
    addAndMakeVisible (_humanize_button);

    _split_tool_button.setTooltip (u8"切开工具");
    _split_tool_button.onClick = [this]
    {
        // 打开切开工具时清掉"拖拽/框选"残留状态，避免两种模式互相打架。
        _edit_state.mode = EditMode::kNone;
        _marquee_state.active = false;
        _edit_state.split_on_click = false;
        _edit_state.split_targets.clear();
        const bool on = _split_tool_button.getToggleState();
        _note_grid.setMouseCursor (on ? juce::MouseCursor::IBeamCursor
                                      : juce::MouseCursor::NormalCursor);
        RefreshSplitToolColours();
        _split_tool_button.repaint();
    };
    // 第 144 轮：颜色依赖开关状态 → 换主题必须重算（浅色下建的窗切到深色会留一片橙字）。
    august::ui::Theme::BindRefresh (*this, [this] { RefreshSplitToolColours(); });
    addAndMakeVisible (_split_tool_button);

    // 第 22 轮（用户要求）：其它轨道的音符叠加显示（超低透明度、只读对照）。
    _ghost_notes_button.setTooltip (u8"显示其它轨道的音符（超低透明度，只作对照，不可编辑）");
    _ghost_notes_button.onClick = [this]
    {
        _show_ghost_notes = _ghost_notes_button.getToggleState();
        _note_grid.repaint();
    };
    addAndMakeVisible (_ghost_notes_button);

    // 第 24 轮（用户要求）：预览时也能听到别的轨道（关 = 原单独试听）。
    _audition_all_button.setTooltip (u8"打开后：空格/试听按钮 = 从播放头开始播整曲，"
                                     u8"于是能同时听到其它轨道（关掉 = 只试听本片段）");
    _audition_all_button.onClick = [this]
    {
        _audition_all = _audition_all_button.getToggleState();
        _play_button.setButtonText (_audition_all ? juce::String (u8"试听整曲")
                                                  : juce::String (u8"试听"));
        _play_button.setTooltip (_audition_all ? juce::String (u8"整曲播放（空格）")
                                              : juce::String (u8"播放本片段（空格）"));

        //==========================================================================
        // 第 92 轮（用户："只切换模式不应该重新按下试听才能听全部"）。
        // 切换开关时如果正在播放，直接按新模式续播（先停一帧再起，避开
        // 在按钮回调里同步改引擎状态）；没在播就什么都不做。
        //==========================================================================
        if (_model.IsPlaying())
        {
            //==========================================================================
            // 第 97 轮（用户第 7 项："关闭听全部时，不应返回开头重新播放"）：
            // PlaySegment / PlayPattern / PlaySong 内部都会 SetPlayheadBeats(片段起点)，
            // 于是"播放中切换开关"就变成从头重播。切换前先记住全局播放头，
            // 异步起播之后再放回去 —— 模式换了、声音不断、位置不跳。
            //==========================================================================
            const double keep_beat = OnGetPlayheadBeats ? OnGetPlayheadBeats() : 0.0;
            _model.SetPlaying (false);
            juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<PianoRollComponent> (this),
                                             keep_beat]
            {
                if (safe != nullptr)
                {
                    safe->HandlePlayButton();
                    if (safe->OnSeekPlayhead)
                        safe->OnSeekPlayhead (keep_beat);
                }
            });
        }

        grabKeyboardFocus();   // 见下面的焦点说明：点完按钮要立刻把焦点交还
    };
    addAndMakeVisible (_audition_all_button);

    // 第 25 轮（"勾选听全部没效果"的真因）：**工具条控件一律不吃键盘焦点**。
    //
    // JUCE 的 Button/ComboBox 默认 `setWantsKeyboardFocus(true)`，而 JUCE 的 Button
    // 会用**空格**触发自己（等于点一下）。于是：用户点一次"听全部"→ 焦点留在按钮上
    // → 之后按空格被按钮吃掉（按钮自己被反复开关），
    // `PianoRollComponent::keyPressed` **根本收不到空格** —— 表现就是
    // "勾了没效果"，而且用户看到勾选框在闪。
    // 同理，点过工具条按钮之后 ↑/↓ 切轨道也会失灵。
    // 所以把所有工具条按钮设成"不要键盘焦点"，并在点击后主动把焦点交还给本组件。
    for (juce::Component* control :
             { (juce::Component*) &_play_button, (juce::Component*) &_quantize_button,
               (juce::Component*) &_cut_button, (juce::Component*) &_humanize_button,
               (juce::Component*) &_split_tool_button, (juce::Component*) &_ghost_notes_button,
               (juce::Component*) &_audition_all_button })
        control->setWantsKeyboardFocus (false);

    // 第 83 轮 B6：统一音量按钮已删除。右键量化/人性化 = 参数对话框
    //（量化强度 / 人性化抖动幅度等直接输入数值）。
    for (auto* button : { &_quantize_button, &_humanize_button })
        button->addMouseListener (this, false);

    //==========================================================================
    // 第 54 轮：可折叠组注册（宽度与 resized 里的数字一致）。
    //==========================================================================
    auto init_group = [this] (august::ToolGroup& group, juce::TextButton& header,
                              const juce::String& name, const juce::String& display)
    {
        group.Init (&header, name, display, IsToolGroupExpanded (name));
        header.setWantsKeyboardFocus (false);
        august::ui::Theme::BindColour (header, juce::TextButton::buttonColourId, august::ui::ThemeSlot::control_bg);
        header.onClick = [this, &group, &header, name]
        {
            const bool expanded = ! group.IsExpanded();
            group.SetExpanded (expanded, false);
            SetToolGroupExpanded (name, expanded);
            resized();
        };
        addAndMakeVisible (header);
    };

    init_group (_group_notes, _group_header_notes, "notes", u8"音符工具");
    init_group (_group_context, _group_header_context, "context", u8"对照");

    _group_notes.AddChild (&_quantize_button, 70);
    // 第 83 轮：B22 加切割按钮；B6 删统一音量、B11 删常驻人性化滑杆。
    // 第 139 轮：删「按网格拆分音符」（与切割重复），组里不再有它。
    _group_notes.AddChild (&_cut_button, 56);
    _group_notes.AddChild (&_humanize_button, 62);
    _group_notes.AddChild (&_split_tool_button, 80);
    _group_context.AddChild (&_ghost_notes_button, 76);
    _group_context.AddChild (&_audition_all_button, 70);

    addAndMakeVisible (_keyboard_viewport);
    addAndMakeVisible (_grid_viewport);
    addAndMakeVisible (_lane);
    addAndMakeVisible (_seek_bar);   // 第 15 轮：固定页脚（力度/声像条）
    // 第 83 轮 B9 / B21：小节/拍标尺 + 键盘区与 lane 间的可拖动分界线。
    addAndMakeVisible (_ruler);
    addAndMakeVisible (_lane_divider);
    _lane_divider.setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
    _keyboard_viewport.setViewedComponent (&_keyboard, false);
    _grid_viewport.setViewedComponent (&_note_grid, false);
    _keyboard_viewport.setScrollBarsShown (false, false);
    _grid_viewport.setScrollBarsShown (true, true);

    // 第 15 轮：力度/声像条模式按钮放在固定页脚的左侧标签列内
    // （第 14 轮把它加进键盘内容组件，位置被推到视口外、且从未 setBounds，
    // 实际是不可见/不可点的）。条区本身也支持右键切换模式。
    _lane.addAndMakeVisible (_keyboard._lane_toggle);
    // 第 83 轮 B7：读回的 lane 模式要反映在左侧模式按钮文字上（默认是 "Vel"）。
    // 第 132 轮：统一由 UpdateLaneModeButtonText() 生成，读回 A 模式时也正确。
    UpdateLaneModeButtonText();
    // 第 144 轮：实色蓝底 → 文字必须按底色取黑白（BindEmphasisButton），
    // 否则浅色主题下"蓝底 + 近黑字"只有 2.0 的对比度。
    august::ui::Theme::BindEmphasisButton (_keyboard._lane_toggle,
                                          august::ui::ThemeSlot::control_on);
    _keyboard._lane_toggle.onClick = [this] { ToggleLaneMode(); };

    // 第 131 轮：与当前片段相交的自动化片段多选入口。
    addAndMakeVisible (_auto_lane_button);
    _auto_lane_button.setTooltip (juce::String (u8"选择要编辑的自动化片段"));
    _auto_lane_button.onClick = [this]
    {
        august::ui::Pulse (_auto_lane_button, 0.6f, 80);
        EnterAutomationLane();
        if (! _auto_lane_candidates.empty())
            ShowAutomationLaneMenu();
    };

    // 键盘与音符网格垂直滚动联动。
    _keyboard_viewport.OnVerticalScroll = [this] (double new_range_start)
    {
        _grid_viewport.SyncFrom (new_range_start);
    };
    _grid_viewport.OnVerticalScroll = [this] (double new_range_start)
    {
        _keyboard_viewport.SyncFrom (new_range_start);
    };

    // 编辑区横向滚动时同步条区（条区是固定页脚，需要手动跟随滚动偏移）。
    _grid_viewport.OnHorizontalScroll = [this] (double) { RefreshLaneForScroll(); };

    _model.AddModelListener (this);
    // 第 131 轮：构造时就算一次相交候选（SetCurrentClip 只在切换片段时调用）。
    RefreshAutomationLaneCandidates();
    setWantsKeyboardFocus (true);
    // 播放中播放头实时跟随（第 8 轮：pattern 内钢琴窗指针显示在 pattern 内）。
    startTimerHz (30);

    // 打开时播放指针定位到全局播放头（相对片段起点）。
    const auto clip = _model.GetClip (_clip_id);
    if (clip.isValid())
        _local_playhead_beats = juce::jmax (0.0, _model.GetPlayheadBeats()
                                                  - (double) clip.getProperty (kPropClipStartBeat));

    // 片段长度跟随音符内容（第 121 轮：打开时**只增不减**，
    // 保留用户在时间线上手动拉长的片段；改音符时才精确跟随）。
    UpdateClipLengthFromNotes (false);
}

PianoRollComponent::~PianoRollComponent()
{
    stopTimer();
    _model.RemoveModelListener (this);
}

//==============================================================================
// 第 97 轮（用户第 2/3 项）：特效坐标一律过这里。
// 快速拖动播放头 / 极端缩放 / 加载旧工程时，BeatToX() 可能拿到 NaN 或 >2^31 的值，
// 直接 (int) 转换是 UB —— 表现为"快速乱动播放头时钢琴窗渲染错乱"。
//==============================================================================
static int ClampEffectX (double x) noexcept
{
    if (! std::isfinite (x))
        return -1;
    return (int) juce::jlimit (-1.0e6, 1.0e6, x);
}

// 同时参与叠加层的音符上限：超大工程里播放头附近也可能有上百个长音符，
// 每个 3 次渐变填充会拖垮帧率。超过上限的仍更新状态，只是不画叠加。
static constexpr int kMaxEffectNotes = 48;

void PianoRollComponent::timerCallback()
{
    // 第 103 轮 c：窗口不可见时不刷新（省 CPU，避免和别的界面抢消息线程）。
    // ★ 判据是「有 peer 且不可见」——离屏探针/嵌入式（没有 peer）必须照常跑，
    //   否则 isShowing() 恒为 false，所有 timer 逻辑都被跳过（第 103 轮 c 踩过）。
    if (getPeer() != nullptr && ! isShowing())
        return;

    // 播放中：播放头实时跟随全局播放头（相对片段起点）。
    if (! OnGetPlayheadBeats)
        return;

    const auto clip = _model.GetClip (_clip_id);
    if (! clip.isValid())
        return;

    const double global = OnGetPlayheadBeats();
    const double clip_start = (double) clip.getProperty (kPropClipStartBeat);
    const double local = global - clip_start;
    // 第 97 轮：全局播放头异常（NaN/inf）时不要污染本地状态。
    if (! std::isfinite (local))
        return;
    const double clip_length = (double) clip.getProperty (kPropClipLengthBeats);
    // 只在指针实际移动时重绘。
    if (std::fabs (local - _local_playhead_beats) > 0.0001)
    {
        // 【第 32 轮·性能】播放头只重绘自己经过的两条窄带（旧±新），不再整窗
        // 重绘 —— 播放中每 30ms 一次的全量 paint（含数千条网格线）是"播放就卡"
        // 的主因。窄带高度 = 整个网格高度（播放线是竖线）。
        const int old_x = (int) BeatToX (_local_playhead_beats);
        _local_playhead_beats = juce::jlimit (0.0, juce::jmax (clip_length, 1.0), local);
        const int new_x = (int) BeatToX (_local_playhead_beats);
        // 第 139 轮（★残影真因）：播放线实际绘制范围是 x-6 … x+6（12px 外光），
        // 而这里旧值是 band_w = 4（只盖住中间 4px）→ 左右各 4px 的白色外光
        // 与 1.5px 的白边永远落在脏区外、擦不掉，播放线扫过的每个位置都留下
        // 一条残线，几百帧叠起来就是用户截图里那片"密集竖线残影"。
        // 脏区必须 ≥ 实际绘制范围：16px（±8）留出 1px 抗锯齿余量。
        constexpr int band_w = kPlayheadRepaintBandWidth;
        _note_grid.repaint (juce::Rectangle<int> (old_x - band_w / 2, 0, band_w,
                                                  _note_grid.getHeight()));
        _note_grid.repaint (juce::Rectangle<int> (new_x - band_w / 2, 0, band_w,
                                                  _note_grid.getHeight()));
        _seek_bar.repaint();   // 【第 31 轮】顶部条上的播放头同步移动
        _last_playhead_move_ms = (double) juce::Time::getMillisecondCounter();
    }

    //==========================================================================
    // 第 96 轮（用户："拖影效果只有移动钢琴窗才会刷新"）：
    // 上面那两条 4px 窄带只够画播放线，画不了覆盖整条音符的拖影 / 渐隐拖尾；
    // 而拖影和余辉是**按时间衰减**的，指针停住后也要继续重绘，不然会卡住。
    // 所以这里额外重绘一次"受影响的音符区间"，直到余辉结束（1.8s）为止。
    //==========================================================================
    // 第 97 轮：离开衰减由 600ms 缩到 260ms，余辉窗口同步缩短，避免空转。
    if ((double) juce::Time::getMillisecondCounter() - _last_playhead_move_ms < 1200.0)
        RepaintPlayheadEffectRegion();

    // 【第 31 轮】非模态状态提示到期清理。
    if (! _status_text.isEmpty() && _status_until_ms != 0
        && juce::Time::getMillisecondCounter() >= _status_until_ms)
    {
        _status_text = {};
        _status_until_ms = 0;
        _seek_bar.repaint();
    }
}

//==============================================================================
// 第 57 轮（用户报告：“打开音符编辑界面移动一下才刷新出来”）
//
// 真因：`PianoRollWindow` 先 `setSize(1040x640)`，再 `setContentOwned(content, true)`，
// 而 `centreWithSize(960x560)` 会在**同一消息循环轮**里把窗口又改一次尺寸；
// 首次 `resized()` 里 `_grid_viewport.getHeight()` 还是 0，于是：
//   · `UpdateContentSizes()` 算出的内容尺寸偏小/为 0；
//   · “定位到常用音域”（`ScrollToDefaultPitchRange`）因 `getHeight() > 0` 不成立而被跳过。
// 结果：音符网格停在最高音域（看上去是空白），**滚动/拖动一下才**重新布局并出现。
//
// 修法：在层级变化（被加到窗口上）后**异步**补一次：此刻窗口尺寸已经稳定，
// 重算内容尺寸并补上首次滚动。`callAsync` 确保跑在布局之后。
//==============================================================================
void PianoRollComponent::parentHierarchyChanged()
{
    juce::Component::parentHierarchyChanged();

    if (_did_initial_scroll)
        return;   // 已经正常定位过了，不再重复干涉

    juce::Component::SafePointer<PianoRollComponent> safe (this);
    juce::MessageManager::callAsync ([safe]
    {
        auto* self = safe.getComponent();
        if (self == nullptr || self->_did_initial_scroll)
            return;
        if (self->getWidth() <= 0 || self->getHeight() <= 0)
            return;   // 尺寸还没稳定：等下一次层级/尺寸变化
        self->resized();
        self->repaint();
    });
}

void PianoRollComponent::resized()
{
    // 第 90 轮：先纠正"当前片段"再算布局 —— 片段失效时下面的尺寸计算会退化，
    // 连音符网格都不会被绘制（自愈逻辑在绘制里，就永远没机会跑）。
    ReconcileClipAndTrack();

    auto area = getLocalBounds();
    // 第 15 轮：标题独占一行（原来和一堆控件挤在 24px 里，中文/长标签被截断），
    // 控件行单独一行。
    {
        auto title_row = area.removeFromTop (20);
        _manual_button.setBounds (title_row.removeFromRight (
                                      august::ui::ManualButton::kPreferredSize)
                                      .withSizeKeepingCentre (
                                          august::ui::ManualButton::kPreferredSize,
                                          august::ui::ManualButton::kPreferredSize));
        _title_label.setBounds (title_row.reduced (6, 0));
    }

    auto controls_row = area.removeFromTop (30);
    _play_button.setBounds (controls_row.removeFromLeft (76).reduced (2, 2));
    controls_row.removeFromLeft (8);

    //--------------------------------------------------------------------------
    // 左起：试听 | 横− 横+ | 纵− 纵+ | 视图▾（预设） | 工具▾ | 自动化
    // 右侧仍是三个下拉（网格 / 根音 / 调式）。
    // 第 139 轮：缩放恢复成两组「−/+」（用户要求），列表只留预设倍率。
    //--------------------------------------------------------------------------
    _zoom_x_out_button.setBounds (controls_row.removeFromLeft (40).reduced (1, 3));
    _zoom_x_in_button.setBounds (controls_row.removeFromLeft (40).reduced (1, 3));
    controls_row.removeFromLeft (2);
    _zoom_y_out_button.setBounds (controls_row.removeFromLeft (40).reduced (1, 3));
    _zoom_y_in_button.setBounds (controls_row.removeFromLeft (40).reduced (1, 3));
    controls_row.removeFromLeft (8);
    _view_menu_button.setBounds (controls_row.removeFromLeft (112).reduced (2, 2));
    controls_row.removeFromLeft (6);
    _tools_menu_button.setBounds (controls_row.removeFromLeft (78).reduced (2, 2));
    controls_row.removeFromLeft (6);
    _auto_lane_button.setBounds (controls_row.removeFromLeft (72).reduced (2, 3));
    controls_row.removeFromLeft (8);

    // 退场的控件不再布局（否则 ToolGroup 会把组头/子控件重新 setVisible(true)）。
    for (juce::Component* retired : { (juce::Component*) &_zoom_label,
                                      (juce::Component*) &_group_header_notes,
                                      (juce::Component*) &_group_header_context })
        retired->setVisible (false);

    // 从右往左：音阶类型 / 根音 / 网格（网格项名称较长，给足宽度）。
    _scale_type_combo.setBounds (controls_row.removeFromRight (130).reduced (2, 2));
    _scale_root_combo.setBounds (controls_row.removeFromRight (56).reduced (2, 2));
    _scale_label.setBounds (controls_row.removeFromRight (40));
    controls_row.removeFromRight (12);
    _grid_combo.setBounds (controls_row.removeFromRight (120).reduced (2, 2));
    _grid_label.setBounds (controls_row.removeFromRight (36));

    // 【第 31 轮】顶部播放位置条（固定显示，用户要求"放在最上面"）：
    // 点击/拖动调整播放位置；左侧 kKeyWidth 区域显示非模态状态提示。
    constexpr int kSeekBarHeight = 26;
    _seek_bar.setBounds (area.removeFromTop (kSeekBarHeight));
    // 第 83 轮 B9：小节/拍标尺紧贴网格上方（固定，不随纵向滚动）。
    _ruler.setBounds (area.removeFromTop (kRulerHeight));

    // 底部固定页脚（力度/声像条）先切出来，剩余的滚动区才是键盘/网格视口高度
    // ——这样条区始终可见，无需滚动到底。
    // 第 83 轮 B21：lane 高度 = 总高 * 可拖动比例，夹 15%~60%；分界线占 6px
    // 夹在网格区与 lane 之间，拖动它改 _lane_height_ratio。lane 内部刻度/手柄
    // 按 usable = 高度 - 边距 等比例重算，拉长/缩短时各元素保持等比例。
    const int total_h = juce::jmax (1, getHeight());
    const int lane_height = juce::jlimit (
        (int) (total_h * kMinLaneRatio), (int) (total_h * kMaxLaneRatio),
        (int) (total_h * _lane_height_ratio));
    _lane.setBounds (area.removeFromBottom (lane_height));
    _lane_divider.setBounds (area.removeFromBottom (kLaneDividerHeight));
    // 模式切换按钮放在条区左侧标签列内（原来只创建、从未 setBounds = 不可见）。
    _keyboard._lane_toggle.setBounds (4, lane_height - 26, kKeyWidth - 8, 22);
    _keyboard._lane_toggle.toFront (false);

    _keyboard_viewport.setBounds (area.removeFromLeft (kKeyWidth));
    _grid_viewport.setBounds (area);

    UpdateContentSizes();

    // 首次布局完成后定位到常用音域（内容尺寸已就绪，滚动值才有效）。
    if (! _did_initial_scroll && _grid_viewport.getHeight() > 0)
    {
        ScrollToDefaultPitchRange();
        _did_initial_scroll = true;
    }
}

void PianoRollComponent::RefreshLaneForScroll()
{
    // 条区是固定页脚、不随网格滚动，因此横向滚动/缩放后必须重绘以重新对齐。
    _lane.repaint();
    // 【第 31 轮】顶部播放位置条与网格共用横向视口，同样要跟着重绘。
    _seek_bar.repaint();
    // 第 83 轮 B9：小节/拍标尺同样共用横向视口，滚动/缩放后重画小节号。
    _ruler.repaint();
}

void PianoRollComponent::ScrollToDefaultPitchRange()
{
    // 默认让 C2..C7（36..96，旧版本的可见音域）大致居中，向上可达 C-1、
    // 向下可达 G9（全 128 键），用户可自由滚动（用户问题 5）。
    const int content_h = (kTopPitch - kBottomPitch + 1) * _key_height;
    const int view_h = _grid_viewport.getHeight();
    if (view_h <= 0)
        return;

    const int anchor_pitch = (36 + 96) / 2;   // 66（F#4 附近）
    const int target_y = (kTopPitch - anchor_pitch) * _key_height - view_h / 2;
    const int scroll_y = juce::jlimit (0, juce::jmax (0, content_h - view_h), target_y);
    _grid_viewport.setViewPosition (0, scroll_y);
    _keyboard_viewport.SyncFrom (scroll_y);
}

void PianoRollComponent::HandlePlayButton()
{
    // 第 92 轮：**唯一**的播放入口（空格与 ▶ 都走这里）。
    // 先把"片段试听"那条路径收掉 —— 否则两条路会同时出声。
    if (OnStopAudition)
        OnStopAudition();

    // 第 25 轮：开关打开时播整曲（能听到其它轨道），否则只播本片段。
    if (_audition_all)
    {
        if (OnPlayAllTracks)
            OnPlayAllTracks (_track_id, _clip_id);
        return;
    }
    if (OnPlayClicked)
        OnPlayClicked (_track_id, _clip_id);
}

// 第 140 轮：收掉所有还按着的试听音。
// 触发场景：按着鼠标试听的同时最小化窗口 / Alt+Tab 切走 —— mouseUp 永远不会到，
// 引擎里那条 noteOn 就会一直响（用户听到的"最小化后声音不停"就是这个）。
void PianoRollComponent::ReleaseAllPreviews()
{
    if (_edit_state.preview_pitch >= 0)
    {
        if (OnPreviewNoteOff)
            OnPreviewNoteOff (_edit_state.preview_pitch);
        _edit_state.preview_pitch = -1;
    }
    if (_preview_key_pitch >= 0)
    {
        if (OnPreviewNoteOff)
            OnPreviewNoteOff (_preview_key_pitch);
        _preview_key_pitch = -1;
    }
    EndMoveAudition();   // 第 155 轮：拖动试听（多音集合）也要一起收掉
}

// 工具按钮右键 = 参数对话框（量化强度 / 人性化抖动幅度的直接数值输入）。
// 第 83 轮 B6：统一力度按钮已删除，右键分支不再包含它。
void PianoRollComponent::mouseDown (const juce::MouseEvent& event)
{
    if (! event.mods.isPopupMenu())
        return;

    const auto* source = event.eventComponent;
    if (source == &_quantize_button || source == &_humanize_button)
    {
        ShowNoteToolsDialog();
        return;
    }

    // 切开工具按钮右键 = 切换网格量化切分（点击处自动吸附网格）。
    if (source == &_split_tool_button)
    {
        _quantize_lengths = ! _quantize_lengths;
        _split_tool_button.setTooltip (
            u8"切开工具（右键此处切换长度量化）：打开后在音符上点击 = 在点击位置切开"
            u8"（所有选中音符切同一时刻）");
        return;
    }
}

//==============================================================================
// 第 19 轮：音符批量编辑（用户问题 7/8）。
//
// 统一约定：
//   - 只作用于**选中的音符**；没选中就提示（不静默改全部，避免误操作毁掉一段编曲）；
//   - 一次操作 = 一个撤销事务（BeginUndoTransaction），Ctrl+Z 一次全撤；
//   - 全部走模型 API 写回，因此播放中改动也会正确地重建播放快照。
std::vector<int> PianoRollComponent::GetSelectedNoteIds() const
{
    return _selected_note_ids;
}

void PianoRollComponent::ApplyQuantize()
{
    const auto ids = GetSelectedNoteIds();
    if (ids.empty())
    {
        ShowStatusMessage (u8"请先框选（Ctrl+左键拖拽，可多次框选叠加）要量化的音符。");
        return;
    }

    const double unit = GetLocalGridUnitBeats();
    if (! (unit > 0.0))
        return;

    _model.BeginUndoTransaction ("quantize notes");
    int changed = 0;
    for (const int note_id : ids)
    {
        const auto note = _model.GetNote (note_id);
        if (! note.isValid())
            continue;
        const double start = (double) note.getProperty (juce::Identifier ("startBeat"));
        const double length = (double) note.getProperty (juce::Identifier ("lengthBeats"));

        const auto result = NoteEdit::QuantizeNote (start, length, unit,
                                                    _quantize_strength, _quantize_lengths);
        if (std::fabs (result.start_beat - start) > 1.0e-9)
        {
            _model.SetNoteStartBeat (_clip_id, note_id, result.start_beat);
            ++changed;
        }
        if (_quantize_lengths && std::fabs (result.length_beats - length) > 1.0e-9)
            _model.SetNoteLengthBeats (_clip_id, note_id, result.length_beats);
    }

    UpdateClipLengthFromNotes();
    repaint();
    ignoreUnused (changed);
}

// 在指定拍切开若干音符（切开工具用）。一次点击 = 一个撤销事务，
// 且**所有选中音符都切在同一个时刻**（用户问题 8 的明确要求）。
void PianoRollComponent::SplitNotesAtBeat (const std::vector<int>& note_ids, double cut_beat)
{
    if (note_ids.empty() || ! (cut_beat >= 0.0))
        return;

    _model.BeginUndoTransaction ("split notes");
    std::vector<int> new_selection;
    bool changed = false;

    for (const int note_id : note_ids)
    {
        const auto note = _model.GetNote (note_id);
        if (! note.isValid())
            continue;
        const int pitch = (int) note.getProperty (juce::Identifier ("pitch"));
        const double velocity = (double) note.getProperty (juce::Identifier ("velocity"));
        const double pan = (double) note.getProperty (juce::Identifier ("pan"), 0.0);
        const double start = (double) note.getProperty (juce::Identifier ("startBeat"));
        const double length = (double) note.getProperty (juce::Identifier ("lengthBeats"));

        const auto parts = NoteEdit::SplitNoteAtBeat (start, length, cut_beat);
        if (parts.size() <= 1)
        {
            new_selection.push_back (note_id);
            continue;   // 切点不在这个音符内部：跳过（不是错误）
        }

        changed = true;
        _model.SetNoteStartBeat (_clip_id, note_id, parts[0].start_beat);
        _model.SetNoteLengthBeats (_clip_id, note_id, parts[0].length_beats);
        new_selection.push_back (note_id);
        const int new_id = _model.AddNote (_clip_id, pitch, parts[1].start_beat,
                                           parts[1].length_beats, velocity);
        if (new_id > 0)
        {
            _model.SetNotePan (_clip_id, new_id, pan);
            new_selection.push_back (new_id);
        }
    }

    if (! changed)
        return;

    // 切开后保持"切开产生的所有片段都被选中"，方便紧接着再切/量化。
    _selected_note_ids = new_selection;
    UpdateClipLengthFromNotes();
    repaint();
}

// 第 124 轮：方向键微调（拍位 / 音高）。整批选中音符一次事务，一步撤销。
void PianoRollComponent::NudgeSelectedNotes (double delta_beats, int delta_pitch)
{
    if (_selected_note_ids.empty() || (delta_beats == 0.0 && delta_pitch == 0))
        return;

    _model.BeginUndoTransaction ("nudge notes");
    for (const int note_id : _selected_note_ids)
    {
        const auto note = _model.GetNote (note_id);
        if (! note.isValid())
            continue;
        if (delta_pitch != 0)
        {
            const int pitch = juce::jlimit (0, 127,
                (int) note.getProperty (kPropNotePitch, 60) + delta_pitch);
            _model.SetNotePitch (_clip_id, note_id, pitch);
        }
        if (delta_beats != 0.0)
        {
            const double start = juce::jmax (0.0,
                (double) note.getProperty (kPropNoteStartBeat, 0.0) + delta_beats);
            _model.SetNoteStartBeat (_clip_id, note_id, start);
        }
    }
    // 第 125 轮（用户："键盘移动有点卡"）：音高平移不改片段长度，也不必重画
    // 力度 lane；只有拍位移动才需要同步片段长度。少一次模型写 + 少一次全窗重绘。
    if (delta_beats != 0.0)
        UpdateClipLengthFromNotes();
    _note_grid.repaint();
}

//==============================================================================
// 第 83 轮 B22：「切割」按钮 —— 按当前网格把跨网格线的音符切开。
//
// TODO(第 83 轮 B22)：**片段级**切开（把当前 MIDI 片段按网格拆成多个片段，
// 或复用 ProjectModel::SplitAudioClip / 按网格新建片段）本轮未实现：
// 需要在模型层新建片段、搬运音符、处理 pattern 循环长度与片段长度，
// 代价较大。这里只做"切开跨网格线的音符"这一半，不假装做了片段级切开。
//
// 目标：有选中音符时只切选中的；没有选中时作用于当前片段的全部音符
//（更贴近"把当前片段从网格线切开"的说法）。
//==============================================================================
void PianoRollComponent::ApplyCutAtGrid()
{
    const double unit = GetLocalGridUnitBeats();
    if (! (unit > 0.0))
        return;

    const auto notes = _model.GetNotesTree (_clip_id);
    if (! notes.isValid())
        return;

    std::vector<int> targets = GetSelectedNoteIds();
    if (targets.empty())
    {
        for (const auto& note : notes)
            targets.push_back ((int) note.getProperty (kPropNoteId));
    }
    if (targets.empty())
    {
        ShowStatusMessage (u8"当前片段没有可切割的音符。");
        return;
    }

    const std::unordered_set<int> target_lookup (targets.begin(), targets.end());
    _model.BeginUndoTransaction ("cut notes at grid");
    std::vector<int> new_selection;
    bool changed = false;

    for (const auto& note : notes)
    {
        const int note_id = (int) note.getProperty (kPropNoteId);
        if (target_lookup.count (note_id) == 0)
            continue;

        const int pitch = (int) note.getProperty (kPropNotePitch);
        const double velocity = (double) note.getProperty (kPropNoteVelocity, 0.8);
        const double pan = (double) note.getProperty (kPropNotePan, 0.0);
        const double expression = (double) note.getProperty (kPropNoteExpression, 1.0);
        const double start = (double) note.getProperty (kPropNoteStartBeat);
        const double length = (double) note.getProperty (kPropNoteLengthBeats);

        // 第 83 轮 B22：复用纯函数得到"每个网格边界切开"后的各段。
        const auto parts = NoteEdit::SplitNoteAtGrid (start, length, unit);
        if (parts.size() <= 1)
        {
            new_selection.push_back (note_id);
            continue;   // 不跨任何网格线，无需切
        }

        changed = true;
        // 第一段就地改长度，其余各段新建（保持音高/力度/声像/表情一致）。
        _model.SetNoteStartBeat (_clip_id, note_id, parts[0].start_beat);
        _model.SetNoteLengthBeats (_clip_id, note_id, parts[0].length_beats);
        new_selection.push_back (note_id);
        for (size_t i = 1; i < parts.size(); ++i)
        {
            const int new_id = _model.AddNote (_clip_id, pitch, parts[i].start_beat,
                                               parts[i].length_beats, velocity);
            if (new_id > 0)
            {
                _model.SetNotePan (_clip_id, new_id, pan);
                _model.SetNoteExpression (_clip_id, new_id, expression);
                new_selection.push_back (new_id);
            }
        }
    }

    if (! changed)
    {
        ShowStatusMessage (u8"没有音符跨过当前网格线，无需切割。");
        return;
    }

    _selected_note_ids = new_selection;
    UpdateClipLengthFromNotes();
    repaint();
}

//==============================================================================
// 第 83 轮 B6：ApplyUniformVelocity（统一音量）已删除 —— 按钮、工具条注册、
// 右键参数项与成员一并移除。现在"框选多个音符后拖底部 lane 改其中一个"
// 即把同一值同步到所有选中音符（见 ApplyLaneValueAlongPath 的广播分支），
// 比单独一个"统一"按钮更直接，也不再需要常驻的目标力度值。
//==============================================================================

void PianoRollComponent::ApplyHumanize()
{
    // 第 83 轮 B6（grep 全部分支）：本函数对选中音符逐个写入**各自不同**的
    // 伪随机力度，是批量人性化，不属于"改一个音符同步其它"，故不套用 B6 广播。
    auto ids = GetSelectedNoteIds();
    if (ids.empty())
    {
        ShowStatusMessage (u8"请先框选（Ctrl+左键拖拽，可多次框选叠加）要处理的音符。，参数（人性化程度 / 时间抖动 / 力度抖动 / 是否保护不重叠）在工具条上右键打开。");
        return;
    }

    //==========================================================================
    // 【第 20 轮·用户问题 2】人性化：可控 + **不制造重叠**。
    //
    // 旧实现直接按 note id 抖动起点，完全不管同一个音高上的邻居，于是把
    // 首尾相接的同音高音符搓成重叠——合成器对同一音高只认一个音，
    // 用户听到的就是"丢了音"。
    // 现在为每个音符算出**同音高邻居的边界**：
    //   下界 = 前一个同音高音符的结束拍（本音符起点不得早于它）
    //   上界 = 后一个同音高音符的开始拍 - 本音符长度（本音符不得压到它）
    // 抖动被夹在这个区间里；区间为空就只抖力度、起点不动。
    //==========================================================================
    const auto notes = _model.GetNotesTree (_clip_id);
    if (! notes.isValid())
        return;

    struct NoteRow
    {
        int note_id = 0;
        int pitch = 60;
        double start_beat = 0.0;
        double length_beats = 0.25;
        double velocity = 0.8;
    };
    std::vector<NoteRow> rows;
    for (const auto& note : notes)
    {
        NoteRow row;
        row.note_id = (int) note.getProperty (kPropNoteId);
        row.pitch = (int) note.getProperty (kPropNotePitch);
        row.start_beat = (double) note.getProperty (kPropNoteStartBeat);
        row.length_beats = (double) note.getProperty (kPropNoteLengthBeats);
        row.velocity = (double) note.getProperty (kPropNoteVelocity, 0.8);
        rows.push_back (row);
    }
    // 按 (音高, 起点) 排序后，同音高的邻居就是相邻项。
    std::sort (rows.begin(), rows.end(),
               [] (const NoteRow& a, const NoteRow& b)
               {
                   if (a.pitch != b.pitch)
                       return a.pitch < b.pitch;
                   return a.start_beat < b.start_beat;
               });

    const auto is_selected = [&ids] (int note_id)
    {
        return std::find (ids.begin(), ids.end(), note_id) != ids.end();
    };

    //==========================================================================
    // 第 84 轮（用户 9）：和弦分组 —— 同一开始拍上的音符按音高排序，
    // 第 i 个音就是扫弦序列里的第 i 个（direction 决定从低到高还是从高到低）。
    //==========================================================================
    std::map<long long, std::vector<std::pair<int, int>>> chords;   // 起点(µbeat) -> (pitch, note_id)
    double pitch_sum = 0.0;
    for (const auto& row : rows)
    {
        const long long key = (long long) std::llround (row.start_beat * 1000000.0);
        chords[key].push_back ({ row.pitch, row.note_id });
        pitch_sum += (double) row.pitch;
    }
    for (auto& entry : chords)
        std::sort (entry.second.begin(), entry.second.end(),
                   [] (const std::pair<int, int>& a, const std::pair<int, int>& b)
                   { return a.first < b.first; });

    const double pitch_center = rows.empty() ? 60.0 : pitch_sum / (double) rows.size();

    _model.BeginUndoTransaction ("humanize notes");
    int clamped_count = 0;
    for (size_t i = 0; i < rows.size(); ++i)
    {
        const auto& row = rows[i];
        if (! is_selected (row.note_id))
            continue;

        double prev_end = -1.0e18;
        double next_start = 1.0e18;
        if (_humanize_avoid_overlap)
        {
            if (i > 0 && rows[i - 1].pitch == row.pitch)
                prev_end = rows[i - 1].start_beat + rows[i - 1].length_beats;
            if (i + 1 < rows.size() && rows[i + 1].pitch == row.pitch)
                next_start = rows[i + 1].start_beat;
        }

        NoteEdit::HumanizeContext context;
        // 与 TimelineComponent::GetBeatsPerBar() 同一个公式（钢琴窗没有这个成员函数）。
        context.beats_per_bar = juce::jmax (
            1.0, std::ceil ((double) _model.GetTimeSigNum() * 4.0
                            / (double) juce::jmax (1, _model.GetTimeSigDen())));
        context.pitch_center = pitch_center;
        const long long key = (long long) std::llround (row.start_beat * 1000000.0);
        const auto chord_it = chords.find (key);
        if (chord_it != chords.end())
        {
            context.chord_count = (int) chord_it->second.size();
            for (int k = 0; k < (int) chord_it->second.size(); ++k)
                if (chord_it->second[(size_t) k].second == row.note_id)
                    context.chord_index = k;
        }

        const auto result = NoteEdit::HumanizeNoteExpressive (
            row.note_id, row.start_beat, row.length_beats, row.velocity, row.pitch,
            _humanize_params, _humanize_strength, context, prev_end, next_start);
        // 起点与长度一起写：夹住起点后长度保持"尾部不变"，音值不会被意外拉长。
        _model.SetNoteStartBeat (_clip_id, row.note_id, result.start_beat);
        _model.SetNoteLengthBeats (_clip_id, row.note_id, result.length_beats);
        _model.SetNoteVelocity (_clip_id, row.note_id, result.velocity);
        if (result.timing_clamped)
            ++clamped_count;
    }

    // 如实反馈被"不重叠"保护限制住的音符数（避免用户以为功能没生效）。
    if (_humanize_avoid_overlap && clamped_count > 0)
    {
        juce::Logger::writeToLog ("humanize: " + juce::String (clamped_count)
                                  + " note(s) had their timing clamped to avoid overlap");
    }
    _lane.repaint();
    repaint();
}

//==============================================================================
// 第 84 轮（用户 9）：人性化改成**结构化参数对话框**。
//
// 用户要求："人性化单独可以修改声音、位置偏移的变化幅度。不能纯随机，如和弦，
// 人性化一般从高到低或从低到高音头顺序，以及音量也要有相应模仿人的适应。"
//
// 所以这里给出 4 个独立参数：
//   · 位置偏移（拍）—— 时间抖动的**幅度**
//   · 力度偏移     —— 音量的**幅度**
//   · 扫弦间隔（拍）+ 方向（随机 / 低→高 / 高→低）—— 和弦按音高顺序依次延迟
//   · 强度（总缩放）
// 另外两个开关（按拍位加重、高音略轻）默认打开，实现"像人"的那部分结构。
//==============================================================================
void PianoRollComponent::ShowHumanizeStrengthDialog()
{
    auto* dialog = new juce::AlertWindow (
        u8"人性化（结构化）",
        juce::String (u8"不是纯随机：强拍会重一点、on-beat 略晚、off-beat 略早、高音略轻；\n")
            + juce::String (u8"和弦可以按音高顺序依次进入（扫弦），模仿真人不会同时按下。"),
        juce::MessageBoxIconType::NoIcon);

    dialog->addTextEditor ("timing", juce::String (_humanize_params.timing_beats, 3),
                           u8"位置偏移幅度（拍，例如 0.02）");
    dialog->addTextEditor ("velocity", juce::String (_humanize_params.velocity_amount, 2),
                           u8"力度偏移幅度 0..1");
    dialog->addTextEditor ("strum", juce::String (_humanize_params.strum_beats, 3),
                           u8"和弦扫弦间隔（拍，0 = 不扫弦）");
    dialog->addComboBox ("dir", { juce::String (u8"随机"), juce::String (u8"低音→高音"),
                                  juce::String (u8"高音→低音") },
                         u8"和弦音头顺序");
    if (auto* box = dialog->getComboBoxComponent ("dir"))
        box->setSelectedId (juce::jlimit (1, 3, _humanize_params.direction + 1),
                            juce::dontSendNotification);
    dialog->addTextEditor ("strength", juce::String (_humanize_strength, 2), u8"总强度 0..1");
    dialog->addButton (u8"执行", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (u8"取消", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    dialog->enterModalState (true,
        juce::ModalCallbackFunction::create ([this, dialog] (int result)
        {
            if (result == 1)
            {
                _humanize_params.timing_beats = juce::jlimit (
                    0.0, 1.0, dialog->getTextEditorContents ("timing").getDoubleValue());
                _humanize_params.velocity_amount = juce::jlimit (
                    0.0, 1.0, dialog->getTextEditorContents ("velocity").getDoubleValue());
                _humanize_params.strum_beats = juce::jlimit (
                    0.0, 1.0, dialog->getTextEditorContents ("strum").getDoubleValue());
                if (auto* box = dialog->getComboBoxComponent ("dir"))
                    _humanize_params.direction = juce::jlimit (0, 2, box->getSelectedId() - 1);
                _humanize_strength = juce::jlimit (
                    0.0, 1.0,
                    dialog->getTextEditorContents ("strength").getDoubleValue());
            }
            delete dialog;
            if (result == 1)
                ApplyHumanize();
        }), false);
}

// 参数对话框（强度 / 是否量化长度 / 抖动幅度 / 人性化程度）。
// 数值直接输入（用户要求：保留这种直接输入参数的模式）——
// 第 83 轮 B6：删掉"统一力度值"输入项（统一音量功能已移除）。
void PianoRollComponent::ShowNoteToolsDialog()
{
    auto* dialog = new juce::AlertWindow (
        u8"音符工具参数",
        u8"量化：把选中音符对齐到当前网格标尺。\n"
        u8"人性化：用音符 id 生成**可复现**的微扰（不是随机数，撤销/存读后不会变）；\n"
        u8"        \"人性化程度\"是总强度（0 = 完全不动，1 = 拉满）。",
        juce::MessageBoxIconType::NoIcon);

    // 直接输入数值（保留"敲数字"的模式；拖拽量化强度请用右键菜单里的强度对话框）。
    dialog->addTextEditor ("strength", juce::String (_quantize_strength, 2),
                           u8"量化强度 0..1（1 = 完全对齐）");
    dialog->addTextEditor ("timing", juce::String (_humanize_params.timing_beats, 3),
                           u8"人性化：位置偏移幅度（拍，±一半）");
    dialog->addTextEditor ("timing_vel", juce::String (_humanize_params.velocity_amount, 2),
                           u8"人性化：力度偏移幅度（±一半）");
    // 第 20 轮（用户问题 2）：人性化程度 + 不重叠保护。
    dialog->addTextEditor ("human_strength", juce::String (_humanize_strength, 2),
                           u8"人性化程度 0..1（总强度）");
    dialog->addTextEditor ("human_overlap", _humanize_avoid_overlap ? "1" : "0",
                           u8"保护不重叠 1/0（1 = 不把同音高音符搓成重叠）");
    dialog->addButton (u8"确定", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (u8"取消", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([this, dialog] (int result)
                                             {
                                                 if (result == 1)
                                                 {
                                                     _quantize_strength = juce::jlimit (
                                                         0.0, 1.0,
                                                         dialog->getTextEditorContents ("strength")
                                                             .getDoubleValue());
                                                     _humanize_params.timing_beats = juce::jlimit (
                                                         0.0, 1.0,
                                                         dialog->getTextEditorContents ("timing")
                                                             .getDoubleValue());
                                                     _humanize_params.velocity_amount = juce::jlimit (
                                                         0.0, 1.0,
                                                         dialog->getTextEditorContents ("timing_vel")
                                                             .getDoubleValue());
                                                     _humanize_strength = juce::jlimit (
                                                         0.0, 1.0,
                                                         dialog->getTextEditorContents ("human_strength")
                                                             .getDoubleValue());
                                                     _humanize_avoid_overlap =
                                                         dialog->getTextEditorContents ("human_overlap")
                                                             .getIntValue() != 0;
                                                 }
                                                 delete dialog;
                                             });
    dialog->enterModalState (true, callback, false);
}

void PianoRollComponent::UpdateContentSizes()
{
    // 第 15 轮：力度/声像条改为固定页脚，不再计入滚动内容高度
    // （旧实现把 +kLaneHeight 加在内容高度里，条区被推到视口下方）。
    const int content_height = (kTopPitch - kBottomPitch + 1) * _key_height;
    _keyboard.setSize (kKeyWidth, content_height);

    // 第 103 轮 d：内容宽度跟随**片段真实长度**（旧实现写死 128 拍 = 长片段右侧空白）。
    double clip_beats = kMaxClipBeats;
    if (const auto clip = GetClip(); clip.isValid())
        clip_beats = (double) clip.getProperty (kPropClipLengthBeats, 8.0);

    //==========================================================================
    // 第 116 轮（用户："钢琴窗要能多往右延伸，不要因为右边没有音符就不让我往右动"）。
    //
    // 旧实现 = 片段长度 + 4 拍：片段只有 4 拍时，滚到第 8 拍就到头了，
    // 想在后面先留空再写音符根本做不到。现在右侧余量取
    //   max(32 拍, 当前一屏拍数 × 1.5)
    // —— 至少多出大半屏到几屏的可滚动空白；片段/音符再长也不会缩水。
    // 同时把"最后一个音符的末尾"也算进基准长度（音符被拖到片段外时不至于卡住）。
    //==========================================================================
    double notes_end = 0.0;
    {
        const auto notes = _model.GetNotesTree (_clip_id);
        if (notes.isValid())
            for (const auto& note : notes)
                notes_end = juce::jmax (notes_end,
                                        (double) note.getProperty (kPropNoteStartBeat)
                                            + (double) note.getProperty (kPropNoteLengthBeats));
    }
    const double view_beats = _pixels_per_beat > 1.0e-6
                                  ? (double) _grid_viewport.getWidth() / _pixels_per_beat
                                  : 32.0;
    const double slack_beats = juce::jmax (32.0, view_beats * 1.5);
    const double base_beats = juce::jmax (juce::jmax (clip_beats, 1.0), notes_end);
    // 极端情况下夹住（组件宽度是 int）。
    _content_beats = juce::jlimit (16.0, 8192.0, std::ceil (base_beats) + slack_beats);

    _note_grid.setSize (juce::jmax (_grid_viewport.getWidth(),
                                    (int) (_content_beats * _pixels_per_beat)),
                        content_height);
}

double PianoRollComponent::GetLocalGridUnitBeats() const noexcept
{
    // 第 15 轮：改用模型的统一实现（音值语义 + 补全三连音/1/64 档位）。
    // 旧实现在此重写了一份 switch 且缺 kGrid1_64 分支，导致选 "1/64" 时
    // 落入 default 按十六分音符吸附（用户问题 1 的第二个症状）。
    return ProjectModel::GetGridUnitBeatsFor (_grid_division);
}

// 第 83 轮 B7：用户改动后把当前可配置状态写回 piano-roll.json。
// 只在"状态真正改变"的入口调用（网格选择 / 缩放 / lane 模式），
// 不在 paint / 高频手势里写，避免频繁磁盘 IO。
void PianoRollComponent::SaveSettings() const
{
    PianoRollSettingsData data;
    data.grid_division = (int) _grid_division;
    data.pixels_per_beat = _pixels_per_beat;
    data.key_height = _key_height;
    data.lane_mode = (int) _lane_mode;
    // 第 84 轮 ④：音阶（根音 + 类型）也写回，下次打开保持。
    data.scale_root = _scale_root;
    data.scale_type = _scale_type_index;
    PianoRollSettings::Save (data);
}

void PianoRollComponent::SetLocalGridDivision (GridDivision division)
{
    // 第 84 轮 ③：网格是**本窗口独有**的状态——只改自己和自己的设置文件，
    // 绝不写 ProjectModel（主界面 / 自动化窗口各记各的）。
    _grid_division = division;
    _grid_combo.setSelectedId ((int) _grid_division + 1, juce::dontSendNotification);
    _note_grid.repaint();
    _lane.repaint();   // 第 84 轮 ③：lane 的横向网格线也按本窗口网格画，跟着重画
    _seek_bar.repaint();
    SaveSettings();   // 第 83 轮 B7：下次打开网格一致
}

//==============================================================================
// 调式（第 4 轮）：根音 + 调式分开选择。
void PianoRollComponent::SetScaleRoot (int root)
{
    _scale_root = juce::jlimit (0, 11, root);
    _scale_root_combo.setSelectedId (_scale_root + 1, juce::dontSendNotification);
    _note_grid.repaint();
    _keyboard.repaint();
    SaveSettings();   // 第 84 轮 ④：根音持久化
}

void PianoRollComponent::SetScaleType (int scale_index)
{
    _scale_type_index = juce::jmax (0, scale_index);
    _scale_type_combo.setSelectedId (_scale_type_index + 1, juce::dontSendNotification);
    _note_grid.repaint();
    _keyboard.repaint();
    SaveSettings();   // 第 84 轮 ④：音阶类型持久化
}

bool PianoRollComponent::IsPitchInScale (int pitch) const noexcept
{
    // 各调式的音级（相对根音的半音集合；-1 为未使用的列，最多 8 级）。
    static const int kScales[][8] = {
        { 0, 2, 4, 5, 7, 9, 11, -1 },      // Major
        { 0, 2, 3, 5, 7, 8, 10, -1 },      // Natural Minor
        { 0, 2, 3, 5, 7, 8, 11, -1 },      // Harmonic Minor
        { 0, 2, 3, 5, 7, 9, 11, -1 },      // Melodic Minor
        { 0, 2, 4, 7, 9, -1, -1, -1 },     // Major Pentatonic
        { 0, 3, 5, 7, 10, -1, -1, -1 },    // Minor Pentatonic
        { 0, 3, 5, 6, 7, 10, -1, -1 },     // Blues (Minor Blues)
        { 0, 2, 3, 5, 7, 9, 10, -1 },      // Dorian
        { 0, 1, 3, 5, 7, 8, 10, -1 },      // Phrygian
        { 0, 2, 4, 6, 7, 9, 11, -1 },      // Lydian
        { 0, 2, 4, 5, 7, 9, 10, -1 },      // Mixolydian
        { 0, 1, 3, 5, 6, 8, 10, -1 },      // Locrian
        { 0, 3, 5, 7, 9, -1, -1, -1 },     // Minor 6 Pentatonic
        { 0, 2, 3, 4, 7, 9, -1, -1 },      // Major Blues
        { 0, 1, 4, 5, 7, 8, 10, -1 },      // Phrygian Dominant
        { 0, 1, 4, 5, 7, 8, 11, -1 },      // Double Harmonic
        { 0, 2, 4, 6, 7, 9, 10, -1 },      // Lydian Dominant
        { 0, 2, 4, 6, 8, 10, -1, -1 },     // Whole Tone
        { 0, 1, 3, 4, 6, 7, 9, 10 },       // Half-Whole Diminished
        { 0, 2, 3, 5, 6, 8, 9, 11 },       // Whole-Half Diminished
        { 0, 1, 3, 4, 6, 8, 10, -1 },      // Altered Scale
        { 0, 2, 4, 5, 7, 8, 9, 11 },       // Major Bebop
        { 0, 2, 4, 5, 7, 9, 10, 11 },      // Dominant Bebop
        { 0, 2, 3, 4, 5, 7, 9, 10 },       // Dorian Bebop
        { 0, 1, 5, 7, 10, -1, -1, -1 },    // In Scale
        { 0, 1, 2, 3, 4, 5, 6, -1 }        // Chromatic（表示"全部"，实际在 IsPitchInScale 特判）
    };

    if (_scale_type_index == (int) (juce::numElementsInArray (kScales) - 1))
        return true;   // Chromatic：全部音在调内

    const int degree = (pitch - _scale_root) % 12;
    const int normalized = degree < 0 ? degree + 12 : degree;
    const auto& intervals = kScales[_scale_type_index];
    for (int i = 0; i < 8; ++i)
    {
        if (intervals[i] < 0)
            break;
        if (intervals[i] == normalized)
            return true;
    }
    return false;
}

//==============================================================================
juce::ValueTree PianoRollComponent::GetClip() const noexcept
{
    // 第 8 轮修复：不再要求 Notes 子树存在（pattern 内新建片段若缺 Notes 会
    // 导致整个钢琴窗无法显示网格/放置音符）；调用方只对 MIDI 片段打开钢琴窗。
    const auto clip = _model.GetClip (_clip_id);
    if (! clip.isValid())
        return {};
    return clip;
}

int PianoRollComponent::HitTestNote (juce::Point<float> position) const
{
    const auto notes = _model.GetNotesTree (_clip_id);
    if (! notes.isValid())
        return -1;

    for (const auto& note : notes)
    {
        const double start_beat = (double) note.getProperty (kPropNoteStartBeat);
        const double length_beats = (double) note.getProperty (kPropNoteLengthBeats);
        const int pitch = (int) note.getProperty (kPropNotePitch);

        const float x = (float) BeatToX (start_beat);
        const float right = (float) BeatToX (start_beat + length_beats);
        const float y = GetYAtPitch (pitch);
        const float bottom = y + _key_height - 2;

        if (position.x >= x && position.x < right && position.y >= y && position.y < bottom)
            return (int) note.getProperty (kPropNoteId);
    }
    return -1;
}

int PianoRollComponent::GetPitchAtY (float y) const noexcept
{
    const int pitch = kTopPitch - (int) (y / _key_height);
    return juce::jlimit (kBottomPitch, kTopPitch, pitch);
}

float PianoRollComponent::GetYAtPitch (int pitch) const noexcept
{
    return (float) (kTopPitch - pitch) * _key_height;
}

bool PianoRollComponent::IsBlackKey (int pitch) noexcept
{
    const int degree = pitch % 12;
    return degree == 1 || degree == 3 || degree == 6 || degree == 8 || degree == 10;
}

//==============================================================================
// 第 155 轮（用户："移动音符也要有试听，多个宽选时试听框选中最靠前的那个（些）
// 音符。"）：拖动试听。
//
// 为什么不复用 `_edit_state.preview_pitch`：那个字段是"单个音高"，被
// 建音符/改音高两条手势占着，且释放点分散在多处。和弦要同时发多个音，
// 用一条独立的"发声集合"最干净：Begin 填起始音高 → Update 只在位移变化时
// 换音 → End 统一收掉（手势取消、切片段、最小化都会走到 End）。
//==============================================================================
void PianoRollComponent::BeginMoveAudition()
{
    auto& st = _edit_state;
    st.audition_base_pitches.clear();
    st.audition_vels.clear();
    st.audition_sounding_pitches.clear();

    auto add = [&st] (int pitch, double vel)
    {
        st.audition_base_pitches.push_back (juce::jlimit (0, 127, pitch));
        st.audition_vels.push_back ((float) juce::jlimit (0.1, 1.0, vel));
    };

    if (st.group_drag && ! st.group_notes.empty())
    {
        // 多选：找最早起点，只发这一组（同拍并列 = 和弦，全发）。
        double earliest = 1.0e30;
        for (const auto& note : st.group_notes)
            earliest = juce::jmin (earliest, std::get<2> (note));
        for (const auto& note : st.group_notes)
            if (std::abs (std::get<2> (note) - earliest) < 1.0e-6)
                add (std::get<1> (note), std::get<4> (note));
    }
    else
    {
        const auto note = _model.GetNote (st.note_id);
        const double vel = note.isValid()
                               ? (double) note.getProperty (kPropNoteVelocity, 0.8) : 0.8;
        add (st.note_original_pitch, vel);
    }
}

void PianoRollComponent::UpdateMoveAudition (int delta_pitch)
{
    auto& st = _edit_state;
    if (st.audition_base_pitches.empty())
        BeginMoveAudition();
    if (st.audition_base_pitches.empty())
        return;

    // 位移没变 → 不重发（同音重复 NoteOn 会叠音爆掉）。
    bool unchanged = st.audition_sounding_pitches.size() == st.audition_base_pitches.size();
    if (unchanged)
        for (size_t i = 0; i < st.audition_sounding_pitches.size(); ++i)
            if (st.audition_sounding_pitches[i] != st.audition_base_pitches[i] + delta_pitch)
                unchanged = false;
    if (unchanged && ! st.audition_sounding_pitches.empty())
        return;

    for (const int pitch : st.audition_sounding_pitches)
        if (OnPreviewNoteOff)
            OnPreviewNoteOff (pitch);
    st.audition_sounding_pitches.clear();

    for (size_t i = 0; i < st.audition_base_pitches.size(); ++i)
    {
        const int pitch = juce::jlimit (0, 127, st.audition_base_pitches[i] + delta_pitch);
        if (OnPreviewNoteOn)
            OnPreviewNoteOn (pitch, st.audition_vels[i]);
        st.audition_sounding_pitches.push_back (pitch);
    }
}

void PianoRollComponent::EndMoveAudition()
{
    for (const int pitch : _edit_state.audition_sounding_pitches)
        if (OnPreviewNoteOff)
            OnPreviewNoteOff (pitch);
    _edit_state.audition_sounding_pitches.clear();
    _edit_state.audition_base_pitches.clear();
    _edit_state.audition_vels.clear();
}

//==============================================================================
// 第 14 轮：底部力度/声像条形编辑区（第 15 轮改为固定页脚 LaneComponent）。
//==============================================================================
// 第 92 轮：显式设置底部 lane 模式（0=力度 1=声像 2=表情）。
// 由 lane 左上角的三段选择器调用 —— 让"我现在改的是哪个属性"一眼可见。
//==============================================================================
//==============================================================================
// 第 131 轮：与当前 MIDI 片段相交的自动化片段。
//
// 坐标系统一：不区分"主树"还是"pattern 内"，直接拿当前片段所在的 **Tracks 容器**
//（clip -> Clips -> Track -> Tracks），遍历同一容器里所有轨道的片段。这样
// 主树的 startBeat 是全曲拍、pattern 内是 pattern 局部拍，两种情形自动适配，
// 不需要两套代码（用户反复强调 pattern 应当相当于一个小主界面）。
//==============================================================================
static const juce::Colour kAutoLaneColours[] = {
    // theme-ok: 自动化 lane 的多色识别板（数据色，区分不同片段/通道）
    juce::Colour (0xff4a90d9), juce::Colour (0xff5ac85a), juce::Colour (0xffd98a3a),
    juce::Colour (0xffc06ad9), juce::Colour (0xffd95555), juce::Colour (0xff3fc2bd)  // theme-ok
};
static constexpr int kNumAutoLaneColours = 6;

juce::String PianoRollComponent::DescribeAutomationLaneTarget (const juce::String& target,
                                                               int clip_id) const
{
    // target 形如 "bpm" / "timesig" / "track:<id>:volume|pan|mute" /
    // "plugin:<trackId>:<nodeId>:<paramIndex>"。用英文短名，避免再造一套中文术语。
    if (target == "bpm")        return "BPM";
    if (target == "timesig")    return "Time Sig";
    if (target.startsWith ("track:"))
    {
        const auto tail = target.substring (target.lastIndexOfChar (':') + 1);
        if (tail == "volume") return "Volume";
        if (tail == "pan")    return "Pan";
        if (tail == "mute")   return "Mute";
        return tail.isEmpty() ? "Track" : tail;
    }
    if (target.startsWith ("plugin:"))
        return "Param " + target.substring (target.lastIndexOfChar (':') + 1);
    if (target.isEmpty())
        return "Auto #" + juce::String (clip_id);
    return target;
}

double PianoRollComponent::ClipStartInContainer() const noexcept
{
    const auto clip = GetClip();
    if (! clip.isValid())
        return 0.0;
    return (double) clip.getProperty (kPropClipStartBeat, 0.0);
}

double PianoRollComponent::LaneBeatToAutomationBeat (
    const IntersectingAutomationClip& c, double lane_beat) const noexcept
{
    // lane 局部拍 -> 容器绝对拍 -> 自动化片段内相对拍。
    return lane_beat + ClipStartInContainer() - c.start_beat;
}

void PianoRollComponent::RefreshAutomationLaneCandidates()
{
    _auto_lane_candidates.clear();

    const auto clip = GetClip();
    if (! clip.isValid())
        return;

    const double clip_start = (double) clip.getProperty (kPropClipStartBeat, 0.0);
    const double clip_end = clip_start + (double) clip.getProperty (kPropClipLengthBeats, 0.0);

    // 定位同一坐标系的 Tracks 容器：Clips -> Track -> Tracks。
    auto clips_node = clip.getParent();
    if (! clips_node.isValid()) return;
    auto track_node = clips_node.getParent();
    if (! track_node.isValid()) return;
    auto tracks_node = track_node.getParent();
    if (! tracks_node.isValid() || tracks_node.getType() != kIdTracksNode)
        return;

    for (const auto& track : tracks_node)
    {
        const auto clips = track.getChildWithName (kIdClipsNode);
        if (! clips.isValid())
            continue;
        for (const auto& candidate : clips)
        {
            const int cid = (int) candidate.getProperty (kPropClipId, -1);
            if (cid <= 0 || cid == _clip_id)
                continue;
            // 只有自动化片段带 Points 子树（与 IsAutomationClip 同一判据）。
            if (! candidate.getChildWithName (kIdAutoPoints).isValid())
                continue;

            const double a_start = (double) candidate.getProperty (kPropClipStartBeat, 0.0);
            const double a_end = a_start + (double) candidate.getProperty (kPropClipLengthBeats, 0.0);
            if (! (a_start < clip_end && a_end > clip_start))
                continue;   // 无交集

            IntersectingAutomationClip item;
            item.clip_id = cid;
            item.start_beat = a_start;
            item.length_beats = a_end - a_start;
            item.target = candidate.getProperty (kIdAutoTarget, juce::String()).toString();
            item.label = DescribeAutomationLaneTarget (item.target, cid);
            item.colour = kAutoLaneColours[(int) _auto_lane_candidates.size() % kNumAutoLaneColours];
            _auto_lane_candidates.push_back (std::move (item));
        }
    }

    // 去掉已被删除/重复的勾选项；未手动改过勾选时默认全选
    //（"选择所有与当前片段有交集的自动化片段"）。
    // 第 132 轮：这段原来每次刷新都无条件再推一遍全部候选 —— paint 里
    // 每帧都调 Refresh，导致 _auto_lane_visible 指数级重复。改成按 id 去重。
    std::vector<int> still_visible;
    for (const int id : _auto_lane_visible)
    {
        if (std::find (still_visible.begin(), still_visible.end(), id) != still_visible.end())
            continue;
        for (const auto& c : _auto_lane_candidates)
            if (c.clip_id == id) { still_visible.push_back (id); break; }
    }
    if (! _auto_lane_user_edited)
        for (const auto& c : _auto_lane_candidates)
            if (std::find (still_visible.begin(), still_visible.end(), c.clip_id)
                == still_visible.end())
                still_visible.push_back (c.clip_id);
    _auto_lane_visible = std::move (still_visible);
}

void PianoRollComponent::ShowAutomationLaneMenu()
{
    RefreshAutomationLaneCandidates();
    const int active = _lane.ResolveActiveAutoClip (_lane._auto_active_clip);
    juce::PopupMenu menu;
    menu.addSectionHeader (juce::String (u8"编辑哪条自动化"));
    if (_auto_lane_candidates.empty())
    {
        menu.addItem (-1, juce::String (u8"没有相交的自动化片段"), false, false);
    }
    else
    {
        for (size_t i = 0; i < _auto_lane_candidates.size(); ++i)
        {
            const auto& c = _auto_lane_candidates[i];
            menu.addItem (1000 + (int) i, c.label + "  #" + juce::String (c.clip_id),
                          true, c.clip_id == active);
        }
        menu.addSeparator();
        menu.addItem (1, juce::String (u8"显示全部曲线"));
        menu.addItem (2, juce::String (u8"只显示当前片段"));
    }

    juce::Component::SafePointer<PianoRollComponent> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&_auto_lane_button),
                        [safe] (int result)
                        {
                            if (safe != nullptr)
                                safe->ApplyAutomationMenuResult (result);
                        });
}

// 第 133 轮：菜单只有一层列表，点一项 = 把它设为正在编辑的目标（并保证可见）。
// 旧版把「编辑目标」和「显示开关」放成两个几乎同名的列表，用户点了下面那个
// 只是把曲线隐藏掉，于是"选了片段却画不动"。
void PianoRollComponent::ApplyAutomationMenuResult (int result)
{
    if (result <= 0)
        return;
    if (result >= 1000)
    {
        const int index = result - 1000;
        if (index < (int) _auto_lane_candidates.size())
            SelectAutomationForEditing (_auto_lane_candidates[(size_t) index].clip_id);
    }
    else if (result == 1)
    {
        _auto_lane_visible.clear();
        for (const auto& c : _auto_lane_candidates)
            _auto_lane_visible.push_back (c.clip_id);
        _auto_lane_user_edited = true;
    }
    else if (result == 2)
    {
        const int active = _lane.ResolveActiveAutoClip (_lane._auto_active_clip);
        _auto_lane_visible.clear();
        if (active != 0)
            _auto_lane_visible.push_back (active);
        _auto_lane_user_edited = true;
    }
    SetLaneMode ((int) LaneMode::kAutomation);
    UpdateLaneModeButtonText();
    _lane.repaint();
}

// 把横向视图滚到活动自动化片段的范围，保证"选完就能在下方画到它"。
// 只在片段范围完全看不见时才滚，避免用户正常编辑时视图乱跳。
void PianoRollComponent::FocusAutomationLane (int clip_id, bool force)
{
    const IntersectingAutomationClip* c = nullptr;
    for (const auto& item : _auto_lane_candidates)
        if (item.clip_id == clip_id) { c = &item; break; }
    if (c == nullptr)
        return;

    const double from_beat = c->start_beat - ClipStartInContainer();
    const double to_beat = from_beat + c->length_beats;
    const double view_from = LaneXToBeat ((float) kKeyWidth);
    const double view_to = LaneXToBeat ((float) getWidth());
    if (! force && to_beat > view_from && from_beat < view_to)
        return;   // 已经看得见，不动；越界点击时 force = 强制定位到片段范围

    const int target_x = (int) juce::jmax (0.0, BeatToX (juce::jmax (0.0, from_beat)) - 16.0);
    if (target_x == _grid_viewport.getViewPositionX())
        return;
    _grid_viewport.setViewPosition (target_x, _grid_viewport.getViewPositionY());
    RefreshLaneForScroll();
}

juce::String PianoRollComponent::ActiveAutomationLabel() const
{
    const int active = _lane.ResolveActiveAutoClip (_lane._auto_active_clip);
    for (const auto& c : _auto_lane_candidates)
        if (c.clip_id == active)
            return c.label;
    return juce::String (u8"自动化");
}

void PianoRollComponent::EnterAutomationLane()
{
    SetLaneMode ((int) LaneMode::kAutomation);
    RefreshAutomationLaneCandidates();
    if (_auto_lane_candidates.empty())
    {
        ShowShortcutHint (juce::String (u8"没有与当前片段相交的自动化片段"));
        _lane.repaint();
        return;
    }

    // 主界面里选中的自动化片段优先成为“正在编辑的那一条”（用户：“我选中的自动化”）。
    std::vector<int> preferred;
    if (OnGetSelectedClipIds)
        preferred = OnGetSelectedClipIds();
    for (const auto& c : _auto_lane_candidates)
    {
        if (std::find (preferred.begin(), preferred.end(), c.clip_id) == preferred.end())
            continue;
        if (std::find (_auto_lane_visible.begin(), _auto_lane_visible.end(), c.clip_id)
            == _auto_lane_visible.end())
            _auto_lane_visible.push_back (c.clip_id);
        _lane._auto_active_clip = c.clip_id;
        break;   // 多选时取列表里第一条；其余候选仍然可见
    }

    const int active = _lane.ResolveActiveAutoClip (_lane._auto_active_clip);
    _lane._auto_active_clip = active;
    if (active != 0
        && std::find (_auto_lane_visible.begin(), _auto_lane_visible.end(), active)
               == _auto_lane_visible.end())
        _auto_lane_visible.push_back (active);

    UpdateLaneModeButtonText();
    if (active != 0)
        FocusAutomationLane (active);
    _lane.repaint();
    _note_grid.repaint();
}

// 把某条自动化片段设为“正在编辑”：菜单单选、图例行点击、主界面选中三条路径都汇到这里。
void PianoRollComponent::SelectAutomationForEditing (int clip_id)
{
    RefreshAutomationLaneCandidates();
    bool found = false;
    for (const auto& c : _auto_lane_candidates)
        if (c.clip_id == clip_id) { found = true; break; }
    if (! found)
        return;

    SetLaneMode ((int) LaneMode::kAutomation);
    _lane._auto_active_clip = clip_id;
    if (std::find (_auto_lane_visible.begin(), _auto_lane_visible.end(), clip_id)
        == _auto_lane_visible.end())
        _auto_lane_visible.push_back (clip_id);
    _lane.ClearAutomationSelection();
    UpdateLaneModeButtonText();
    FocusAutomationLane (clip_id);
    _lane.repaint();
    _note_grid.repaint();
}

void PianoRollComponent::UpdateLaneModeButtonText()
{
    const bool vel = _lane_mode == LaneMode::kVelocity;
    const bool pan = _lane_mode == LaneMode::kPan;
    const bool expr = _lane_mode == LaneMode::kExpression;
    const bool aut = _lane_mode == LaneMode::kAutomation;
    _keyboard._lane_toggle.setButtonText (
        vel ? juce::String (u8"力度")
            : pan ? juce::String (u8"声像 CC10")
                  : expr ? juce::String (u8"表情 CC11")
                         : aut ? ActiveAutomationLabel()
                               : "CC " + juce::String (_lane.CurrentCcNumber()));
}

// 第 27 轮（"音符没法左右移动了"的教训）：把「切开工具」开着这件事**做得看得见** ——
// 打开时文字与勾选都变警示色，一眼能看出当前不在正常编辑模式。
// 第 144 轮：颜色改走主题，并且换主题时重算（原来是一次性取色）。
void PianoRollComponent::RefreshSplitToolColours()
{
    const auto& t = august::ui::Theme::Current();
    const bool on = _split_tool_button.getToggleState();
    _split_tool_button.setColour (juce::ToggleButton::textColourId, on ? t.warning : t.text);
    _split_tool_button.setColour (juce::ToggleButton::tickColourId, on ? t.warning : t.text);
}

void PianoRollComponent::SetLaneMode (int mode)
{
    const auto next = (LaneMode) juce::jlimit (0, kNumLaneModes - 1, mode);
    if (next == _lane_mode)
        return;

    // 第 126 轮：切到曲线模式时，顺手把"当前 CC 的曲线"补齐成可编辑状态
    //（空曲线 = 一条水平线都没有，用户双击就能加关键点，不需要先"创建曲线"）。
    _lane_mode = next;
    _lane.ClearCurveSelection();
    _lane.ClearAutomationSelection();
    if (_lane_mode == LaneMode::kAutomation)
        RefreshAutomationLaneCandidates();
    UpdateLaneModeButtonText();
    _lane.repaint();
    _note_grid.repaint();
    SaveSettings();
}

void PianoRollComponent::ToggleLaneMode()
{
    // 第 131 轮：右键循环 力度 -> CC10 -> CC11 -> 自定义 CC -> 自动化片段 -> 力度。
    _lane_mode = _lane_mode == LaneMode::kVelocity     ? LaneMode::kPan
               : _lane_mode == LaneMode::kPan          ? LaneMode::kExpression
               : _lane_mode == LaneMode::kExpression   ? LaneMode::kCc
               : _lane_mode == LaneMode::kCc           ? LaneMode::kAutomation
                                                       : LaneMode::kVelocity;
    _lane.ClearCurveSelection();
    _lane.ClearAutomationSelection();
    // 第 132 轮：循环切到 A 与点 A 段走同一个入口（解析活动片段 / 主界面选中优先），
    // 不再只是把 mode 改掉。原来这里还把 Refresh 调了两遍。
    if (_lane_mode == LaneMode::kAutomation)
        EnterAutomationLane();
    UpdateLaneModeButtonText();
    _lane.repaint();
    _note_grid.repaint();
    SaveSettings();   // 第 83 轮 B7：当前工具（lane 模式）持久化
}

//==============================================================================
// 第 15 轮（用户问题 3）：力度/声像条以"拍位"为单位操作。
// 一个 x 位置 = 一个拍位，作用于所有从该拍位起始的音符；手柄是与音符长度无关的
// 竖直细线（原来画成跟音符等宽的矩形条，用户反馈"条的宽度与音符长度无关"）。

double PianoRollComponent::LaneXToBeat (float lane_x) const noexcept
{
    // 条区覆盖 [键盘列 .. 网格区]，其中网格部分与 NoteGrid 内容对齐；
    // 网格内容原点在条区内的 x = kKeyWidth - 网格视口水平滚动偏移。
    const float content_x = lane_x - (float) kKeyWidth
                            + (float) _grid_viewport.getViewPositionX();
    return XToBeat (juce::jmax (0.0f, content_x));
}

float PianoRollComponent::BeatToLaneX (double beat) const noexcept
{
    return (float) kKeyWidth - (float) _grid_viewport.getViewPositionX()
           + (float) BeatToX (beat);
}

float PianoRollComponent::GetLaneValueAtY (float lane_y) const noexcept
{
    // lane_y 为 LaneComponent 内坐标（0 = 顶部 = 最大值）；上下各留 8px 边距。
    const float margin = 8.0f;
    const float usable = juce::jmax (1.0f, (float) _lane.getHeight() - margin * 2.0f);
    return juce::jlimit (0.0f, 1.0f, 1.0f - (lane_y - margin) / usable);
}

// 第 18 轮（用户问题："有时候在音符设置区滑动太快设置不了途径音符的参数"）。
//
// 【为什么必须补中间的音符】鼠标移动是**离散事件**：快速横拖时，两次 mouseDrag
// 之间可能跨过好几个音符（尤其网格细、缩放小的时候）。旧实现只在"事件落点那一个
// 拍位"写值，于是路径中间被扫过的音符一个都没改——用户看到的就是"漏设"。
//
// 【现在的做法】以**音符**为单位扫掠（不是以网格为单位）：
//   1. 取"上一次已处理的落点 → 本次落点"这段路径，把**起点落在该拍区间内的
//      每一个音符**都算作被扫过。之所以不按网格步进取样：音符允许落在任意拍位
//      （按住 Shift 放置 = 不吸附）、而且用户随时会切换网格细分，
//      按网格步进取样必然漏掉不在网格线上的音符——而这正是"有时候"的来源。
//   2. 每个被扫过的音符取"光标经过它的拍位时的高度"：在两端之间做**线性插值**。
//      两点之间的真实鼠标轨迹无法得知，直线是最合理的假设（也是绘图工具的惯例）；
//      若改成"整段都用起点值"，被扫过的音符会被改成一个跟光标路径无关的旧值。
//   3. 写入是**绝对值**（"设为该值"而不是"加一点"），因此同一次手势中重复覆盖
//      同一个音符不会累加、不需要"已处理集合"去重；撤销仍由手势开始时那一次
//      BeginUndoTransaction 统一管理，选区/起点/长度一律不动。
//
// 注意：容差只影响"哪些音符算被扫过"（手柄只有几像素宽，没有容差就点不中），
// 不影响写入的值（值永远来自路径插值）。
void PianoRollComponent::ApplyLaneValueAlongPath (double from_beat, float from_value,
                                                  double to_beat, float to_value,
                                                  double tolerance_beats, bool selection_only,
                                                  int solo_note_id)
{
    const auto notes = _model.GetNotesTree (_clip_id);
    if (! notes.isValid())
        return;

    // 第 83 轮 B6：把"给一个音符写当前 lane 值"收成一处，广播分支与
    // 逐音符分支共用（力度 / 声像 / 表情三种 lane 的换算集中在这里）。
    const auto write_value = [this] (int note_id, float value)
    {
        // 第 124 轮（用户："编辑很卡"）：鼠标每个像素都会调到这里，值没变就别写。
        // 每写一次模型都会触发 AudioEngine 重建整张播放快照，这是卡顿主因。
        const auto note = _model.GetNote (note_id);
        if (! note.isValid())
            return;
        if (_lane_mode == LaneMode::kCc)
            return;   // 第 126 轮：曲线模式不写逐音符属性
        if (_lane_mode == LaneMode::kVelocity)
        {
            const double next = (double) value;
            if (std::abs ((double) note.getProperty (kPropNoteVelocity, 0.8) - next) < 0.0005)
                return;
            _model.SetNoteVelocity (_clip_id, note_id, next);
        }
        else if (_lane_mode == LaneMode::kPan)
        {
            const double next = (double) (value * 2.0f - 1.0f);
            if (std::abs ((double) note.getProperty (kPropNotePan, 0.0) - next) < 0.0005)
                return;
            _model.SetNotePan (_clip_id, note_id, next);
        }
        else
        {
            const double next = (double) value;
            if (std::abs ((double) note.getProperty (kPropNoteExpression, 1.0) - next) < 0.0005)
                return;
            _model.SetNoteExpression (_clip_id, note_id, next);
        }
    };

    //==========================================================================
    // 第 83 轮 B6 + 第 103 轮（用户"参数按照音符而不是按照位置记"）：
    // 只要**有选中**（≥1 个），lane 的值就写到**所有选中音符**——
    // 与点击/拖动发生在哪个拍位无关。第 102 轮的探针证明旧条件（size>1）
    // 会漏掉"单选"场景：单选时走按位置匹配的扫掠分支，点的位置不在选中
    // 音符起点上就"什么都改不了"。现在统一：有选中 = 按音符广播；
    // 无选中 = 保持旧行为（按位置扫过谁改谁）。
    // 注意：这里只在 lane 拖动（低频手势）里广播；拖音符移动是高频手势，
    // 按硬约束不在那里做全量模型写（见 SyncLaneValueForNote 的说明）。
    //==========================================================================
    if (selection_only)
    {
        const std::unordered_set<int> selected_lookup (
            _selected_note_ids.begin(), _selected_note_ids.end());
        int changed = 0;
        for (const auto& note : notes)
        {
            const int note_id = (int) note.getProperty (kPropNoteId);
            if (solo_note_id > 0 && note_id != solo_note_id)
                continue;
            if (selected_lookup.count (note_id) == 0)
                continue;
            write_value (note_id, to_value);
            ++changed;
        }
        if (changed > 0)
        {
            // 第 84 轮 ①/②：lane 的手柄 + 音符本身都立刻反映新值
            //（广播可能反复写同一个值，模型没有属性变更 → 不会走
            //  valueTreePropertyChanged，所以这里显式重画网格）。
            _lane.repaint();
            _note_grid.repaint();
        }
        // 第 83 轮 B6 / 硬约束：音符本身由 valueTreePropertyChanged 对
        // velocity/pan/expression 做局部重画，这里不再整窗全量重绘网格。
        return;
    }

    const double lo = juce::jmin (from_beat, to_beat) - tolerance_beats;
    const double hi = juce::jmax (from_beat, to_beat) + tolerance_beats;
    const double span = to_beat - from_beat;

    //==========================================================================
    // 【第 20 轮·用户问题 3】有选中音符时**只改选中的那些**。
    //
    // 用户场景：同一时刻有三个音符 A/B/C，只选中了 A 和 B —— 那么这次调整
    // 只应该改 A 和 B，C 必须原样不动。旧实现按"拍位"操作，把该时刻的
    // 三个音符一起改了。现在：
    //   · selection_only = true（有选中）：只处理在 _selected_note_ids 里的音符；
    //   · selection_only = false（无选中）：保持旧行为（该拍位全部音符），
    //     这样"什么都不选直接刷力度"仍然可用。
    //==========================================================================
    const auto is_selected = [this] (int note_id)
    {
        return std::find (_selected_note_ids.begin(), _selected_note_ids.end(), note_id)
               != _selected_note_ids.end();
    };

    int changed = 0;
    for (const auto& note : notes)
    {
        const double start_beat = (double) note.getProperty (kPropNoteStartBeat);
        const int note_id = (int) note.getProperty (kPropNoteId);
        if (solo_note_id > 0 && note_id != solo_note_id)
            continue;

        //==========================================================================
        // 第 103 轮 d（用户："只选中一个和弦的部分音…同一个时间开始的音符只选中
        // 一个会导致无法改变音量"）：
        // 旧实现在**有选中**时也要求"音符起点落在鼠标划过的拍位区间内"——
        // 于是选中一个音后，只要在 lane 上离开它起点几像素拖动，就一个音符都
        // 命不中，表现为"选了也没法改"。
        // 有选中时改为：**所有选中音符都参与**（不受横向位置限制），横向位置只
        // 决定插值参数 t；没有选中时保持原来的"扫过哪些音符就改哪些"。
        //==========================================================================
        if (selection_only)
        {
            if (! is_selected (note_id))
                continue;
        }
        else if (start_beat < lo || start_beat > hi)
        {
            continue;
        }

        // 该音符拍位在路径上的位置 t（0..1）→ 光标经过它时的值。
        // 路径退化成一点（手势的第一个落点，或"只上下拖、x 不变"的纯竖直拖动）时
        // 取**本次落点**的值：若取起点值，纯竖直拖动会把音符一路写成"上一个事件的
        // 值"（永远差一帧，用户看到的就是"力度/声像设不上"）。
        const double t = std::fabs (span) > 1.0e-12
                             ? juce::jlimit (0.0, 1.0, (start_beat - from_beat) / span)
                             : 1.0;
        const float value = (float) ((double) from_value
                                     + ((double) to_value - (double) from_value) * t);

        // 第 83 轮 B6：写值统一走 write_value（三种 lane 换算在该 lambda 里）。
        write_value (note_id, value);
        ++changed;
    }

    if (changed > 0)
    {
        _lane.repaint();
        _note_grid.repaint();
        // 第 102 轮（用户"选中了却把整和弦都改了"）：无选中时 lane 扫过会改
        // 一批音符 —— 这是既有语义，但用户若以为自己在"选中态"操作就会吓一跳。
        // 无选中且一次改到多于一个音符时，状态栏明说，消除"莫名其妙全改了"。
        if (! selection_only && changed > 1)
            ShowStatusMessage (juce::String (u8"未选中音符：已修改扫过的 ")
                               + juce::String (changed)
                               + juce::String (u8" 个音符（选中后只改选中）"));
    }
}

// 第 20 轮（用户问题 4）：移动音符时同步它的"音量/声像条"。
// 值来自拖拽手势开始时记录的条区高度（drag_lane_value），
// 因此"拖着音符上下走"就等于"同时把它的条拖到那个高度"。
//
// 第 83 轮 B6（grep 全部分支后的取舍）：这里虽然也在改"一个音符的力度/
// 声像/表情"，但它在**拖音符移动**这个高频手势里被逐事件调用。按本轮硬约束
// "高频手势里不要做全量模型写"，此处保持单音符写入、不做 B6 的多选广播；
// 广播只在底部 lane 拖动（低频手势，ApplyLaneValueAlongPath）里进行。
//
// 第 84 轮 ②（"声像/表情改了没立刻生效"）：三条写入路径逐项核对过 ——
//   · 属性名：`pan` / `expression` 与 ProjectModelInternal.h 的
//     kPropNotePan / kPropNoteExpression 完全一致（写错名字会静默生成新属性，
//     引擎读不到 → 看起来"改了没反应"）；
//   · 引擎：模型属性一变，AudioEngine::valueTreePropertyChanged（Note 分支）
//     就 RebuildPlaybackSnapshot()→PushNoteExpressionToGraph()（每个音符的
//     velocity/pan 进 TrackOutProcessor）+ 播放时 NoteOn 前补发 CC10 / 表情 CC。
//     这条链与力度**完全同一条**，钢琴窗侧无需（也没有入口）再调
//     RefreshAllTrackOutParams；
//   · 显示：写完后立刻重画 lane 与音符，不等下一次别的操作。
void PianoRollComponent::SyncLaneValueForNote (int note_id, double lane_value)
{
    if (! _model.GetNote (note_id).isValid())
        return;
    // 第 126 轮：CC 曲线模式下，拖音符不该顺手改逐音符的 pan/expression。
    if (_lane_mode == LaneMode::kCc || _lane_mode == LaneMode::kAutomation)
        return;
    const double clamped = juce::jlimit (0.0, 1.0, lane_value);
    if (_lane_mode == LaneMode::kVelocity)
        _model.SetNoteVelocity (_clip_id, note_id, clamped);
    else if (_lane_mode == LaneMode::kPan)
        _model.SetNotePan (_clip_id, note_id, clamped * 2.0 - 1.0);
    else
        _model.SetNoteExpression (_clip_id, note_id, clamped);   // 第 54 轮：表情 lane

    // 第 84 轮 ②：值的显示立刻跟上（lane 很矮，整体重画代价可忽略；
    // 音符那一小块由 valueTreePropertyChanged 的 vel/pan/expr 分支重画）。
    //
    // 第 92 轮（用户："改音符属性不同步，得切到另一个属性再改才生效"）：
    // 局部 repaint 依赖 valueTreePropertyChanged 那一条链，任何一环早退/漏判
    // 都会表现为"改了没反应"。lane 拖动只有 15~60Hz、音符数百个，整块重画
    // 完全可接受 —— 这里直接整块重画，保证"改完立刻看见/听见"。
    _lane.repaint();
    _note_grid.repaint();
}

//==============================================================================
// 第 15 轮：固定页脚中的力度/声像条（独立组件，不再随网格滚动）。
// 手柄 = 竖直细线（与音符长度无关）；一个拍位一条线，作用于该拍位起始的全部音符。
//==============================================================================
// 第 131 轮：叠加绘制与当前片段相交的自动化片段曲线。
//
// 每个片段的关键点 beat 是**片段内相对拍**；要画到钢琴窗横轴（当前 MIDI 片段
// 内相对拍）上，先换算成容器绝对拍再减去当前片段起点：
//     lane_beat = auto.start_beat + point.beat - ClipStartInContainer()
// 反过来编辑时 LaneBeatToAutomationBeat() 做逆变换。
// 曲线只画片段时间范围内与当前片段可见范围相交的那一段，避免画到窗外。
//==============================================================================
void PianoRollComponent::LaneComponent::DrawAutomationLanes (
    juce::Graphics& g, float label_w, float margin, float usable)
{
    auto& owner = _owner;
    owner.RefreshAutomationLaneCandidates();
    const double clip_start = owner.ClipStartInContainer();
    double clip_len = 8.0;
    if (const auto clip = owner.GetClip(); clip.isValid())
        clip_len = (double) clip.getProperty (kPropClipLengthBeats, 8.0);
    const double view_end = clip_start + juce::jmax (clip_len, owner.GetContentBeats());

    const int active_id = ResolveActiveAutoClip (_auto_active_clip);
    int legend_row = 0;
    for (const auto& c : owner._auto_lane_candidates)
    {
        if (std::find (owner._auto_lane_visible.begin(), owner._auto_lane_visible.end(),
                       c.clip_id) == owner._auto_lane_visible.end())
            continue;

        // 关键点：容器绝对拍 -> lane 局部拍
        const auto points = owner._model.GetAutomationPoints (c.clip_id);
        struct LanePt { double beat; double value; };
        std::vector<LanePt> lane_pts;
        lane_pts.reserve (points.size());
        for (const auto& p : points)
            lane_pts.push_back ({ c.start_beat + p.first - clip_start, p.second });

        // 第 158 轮：带张力的关键点（片段内相对拍，求值用；换成 lane 拍会错位）。
        std::vector<august::AutomationKey> auto_keys;
        std::vector<int> auto_key_ids;
        for (const auto& info : owner._model.GetAutomationKeyInfos (c.clip_id))
        {
            auto_keys.push_back ({ info.beat, info.value, info.tension });
            auto_key_ids.push_back (info.id);
        }

        const int mode = owner._model.GetAutomationCurveMode (c.clip_id);
        const auto colour = c.colour;
        const bool active = c.clip_id == active_id;

        // ---- 片段区间底色：让"哪一段属于这个自动化片段"一眼可见 ----
        const double seg_from = juce::jmax (0.0, c.start_beat - clip_start);
        const double seg_to = juce::jmin (juce::jmax (clip_len, owner.GetContentBeats()),
                                          c.start_beat + c.length_beats - clip_start);
        if (seg_to > seg_from)
        {
            const float x0 = owner.BeatToLaneX (seg_from);
            const float x1 = owner.BeatToLaneX (seg_to);
            g.setColour (colour.withAlpha (0.14f));
            g.fillRect (juce::Rectangle<float> (x0, margin, x1 - x0, usable));
            g.setColour (colour.withAlpha (0.45f));
            g.drawVerticalLine ((int) x0, margin, margin + usable);
            g.drawVerticalLine ((int) x1, margin, margin + usable);
        }

        // ---- 曲线：与自动化编辑器一致的 2px 折线；Step 画直角阶梯 ----
        // 求值用 ProjectModel::EvaluateAutomation（线性/样条），Step 单独画。
        const double plot_from = juce::jmax (0.0, c.start_beat - clip_start);
        const double plot_to = juce::jmin (juce::jmax (clip_len, owner.GetContentBeats()),
                                           c.start_beat + c.length_beats - clip_start);
        if (plot_to > plot_from && ! points.empty())
        {
            juce::Path path;
            const auto y_for = [&] (double v) -> float
            {
                return CurveYForValue (juce::jlimit (0.0, 1.0, v));
            };
            if (mode == 0 && lane_pts.size() >= 1)
            {
                // 直角阶梯：起点取第一个点之前的值（与编辑器一致）
                double current = lane_pts.front().value;
                path.startNewSubPath (owner.BeatToLaneX (plot_from), y_for (current));
                for (const auto& p : lane_pts)
                {
                    if (p.beat < plot_from || p.beat > plot_to) continue;
                    path.lineTo (owner.BeatToLaneX (p.beat), y_for (current));
                    path.lineTo (owner.BeatToLaneX (p.beat), y_for (p.value));
                    current = p.value;
                }
                path.lineTo (owner.BeatToLaneX (plot_to), y_for (current));
            }
            else if (! points.empty())
            {
                // 用片段内的相对点直接求值（避免在 lane 坐标下重复换算）
                constexpr int kSamples = 192;
                bool started = false;
                for (int i = 0; i <= kSamples; ++i)
                {
                    const double local = plot_from + (plot_to - plot_from) * i / kSamples;
                    const double auto_beat = owner.LaneBeatToAutomationBeat (c, local);
                    if (auto_beat < 0.0 || auto_beat > c.length_beats)
                        continue;
                    const double v = ProjectModel::EvaluateAutomationKeys (mode, auto_keys, auto_beat);
                    const float x = owner.BeatToLaneX (local);
                    const float y = y_for (juce::jlimit (0.0, 1.0, v));
                    if (! started) { path.startNewSubPath (x, y); started = true; }
                    else             path.lineTo (x, y);
                }
            }
            g.setColour (colour.withAlpha (active ? 0.95f : 0.65f));
            g.strokePath (path, juce::PathStrokeType (active ? 2.2f : 1.6f));
        }

        // ---- 关键点：白色实心圆 + 颜色描边；选中的加环 ----
        for (const auto& p : lane_pts)
        {
            if (p.beat < -1.0e-6 || p.beat > juce::jmax (clip_len, owner.GetContentBeats()))
                continue;
            const float x = owner.BeatToLaneX (p.beat);
            if (x < label_w - 6.0f || x > (float) getWidth() + 6.0f)
                continue;
            const float y = CurveYForValue (p.value);
            const bool selected = IsAutoPointSelected (c.clip_id,
                owner.LaneBeatToAutomationBeat (c, p.beat));
            const float r = selected ? 5.0f : 4.0f;
            g.setColour (august::ui::Theme::Current().canvas_bg);
            g.fillEllipse (x - r, y - r, r * 2.0f, r * 2.0f);
            g.setColour (colour);
            g.drawEllipse (x - r, y - r, r * 2.0f, r * 2.0f, 1.5f);
            if (selected)
            {
                g.setColour (colour.withAlpha (0.55f));
                g.drawEllipse (x - r - 2.5f, y - r - 2.5f,
                               (r + 2.5f) * 2.0f, (r + 2.5f) * 2.0f, 1.0f);
            }
        }

        // ---- 第 158 轮：段内渐变控制点（菱形），与自动化编辑器同一套几何 ----
        if (mode != 0)
        {
            for (size_t i = 0; i + 1 < auto_keys.size(); ++i)
            {
                august::ui::AutomationTensionHandle handle;
                if (! august::ui::MakeAutomationTensionHandle (auto_keys[i], auto_keys[i + 1],
                                                              auto_key_ids[i], handle))
                    continue;
                const double lane_mid = c.start_beat + handle.mid_beat - clip_start;
                if (lane_mid < plot_from - 1.0e-6 || lane_mid > plot_to + 1.0e-6)
                    continue;
                const float hx = owner.BeatToLaneX (lane_mid);
                if (hx < label_w - 6.0f || hx > (float) getWidth() + 6.0f)
                    continue;
                const float hy = CurveYForValue (handle.mid_value);
                const bool dragging = _auto_drag_mode == CurveDrag::kTension
                                      && _auto_tension_clip == c.clip_id
                                      && _auto_tension_point_id == handle.point_id;
                const float r = dragging ? 5.5f : 4.0f;
                juce::Path diamond;
                diamond.startNewSubPath (hx, hy - r);
                diamond.lineTo (hx + r, hy);
                diamond.lineTo (hx, hy + r);
                diamond.lineTo (hx - r, hy);
                diamond.closeSubPath();
                g.setColour (colour.withAlpha (dragging ? 1.0f : 0.55f));
                g.fillPath (diamond);
            }
        }

        // ---- 左侧标签列里每行一个小色块 + 目标名（图例）----
        const float ly = 34.0f + (float) legend_row * 15.0f;
        if (ly + 13.0f < (float) getHeight())
        {
            g.setColour (colour.withAlpha (active ? 1.0f : 0.55f));
            g.fillRect (4.0f, ly + 3.0f, 7.0f, 7.0f);
            // 第 144 轮：标签列底色已改为主题 canvas_bg，文字按底色明度取色
            //（以前硬编码白字是因为底色写死深色，浅色主题下这里会整片看不清）。
            const auto& th = august::ui::Theme::Current();
            g.setColour (active ? august::ui::Theme::ReadableTextOn (th.canvas_bg) : th.dim_text);
            g.setFont (august::ui::UiFontOptions (9.0f, active ? juce::Font::bold : juce::Font::plain));
            g.drawText (c.label, juce::Rectangle<float> (13.0f, ly,
                            juce::jmax (1.0f, label_w - 15.0f), 13.0f),
                        juce::Justification::centredLeft, true);
        }
        ++legend_row;
    }

    if (legend_row == 0)
    {
        g.setColour (august::ui::Theme::Current().dim_text);
        g.setFont (august::ui::UiFontOptions (10.0f));
        g.drawText (juce::String (u8"未选择自动化片段"),
                    juce::Rectangle<float> (label_w + 8.0f, margin, 240.0f, 18.0f),
                    juce::Justification::centredLeft);
    }

    // 框选矩形
    if (_auto_marquee)
    {
        const auto r = juce::Rectangle<float> (_auto_marquee_a, _auto_marquee_b);
        g.setColour (august::ui::Theme::Current().accent.withAlpha (0.12f));
        g.fillRect (r);
        g.setColour (august::ui::Theme::Current().accent.withAlpha (0.6f));
        g.drawRect (r, 1.0f);
    }
}

bool PianoRollComponent::LaneComponent::IsAutoPointSelected (int clip_id, double beat) const noexcept
{
    for (const auto& r : _auto_selected)
        if (r.clip_id == clip_id && std::abs (r.beat - beat) < 1.0e-4)
            return true;
    return false;
}

void PianoRollComponent::LaneComponent::ToggleAutoPointSelection (int clip_id, double beat)
{
    for (auto it = _auto_selected.begin(); it != _auto_selected.end(); ++it)
        if (it->clip_id == clip_id && std::abs (it->beat - beat) < 1.0e-4)
        {
            _auto_selected.erase (it);
            repaint();
            return;
        }
    _auto_selected.push_back ({ clip_id, beat });
    repaint();
}

void PianoRollComponent::LaneComponent::ClearAutomationSelection()
{
    _auto_selected.clear();
    _auto_marquee = false;
    _auto_drag_mode = CurveDrag::kNone;
    _auto_last_beat = -1.0;
}

void PianoRollComponent::LaneComponent::DeleteSelectedAutomationPoints()
{
    if (_auto_selected.empty())
        return;
    _owner._model.BeginUndoTransaction (juce::String (u8"删除自动化关键点"));
    for (const auto& r : _auto_selected)
        _owner._model.RemoveAutomationPointsAtBeat (r.clip_id, r.beat);
    _auto_selected.clear();
    repaint();
}

// 当前用于编辑的自动化片段：优先 _auto_active_clip，否则取第一个可见候选。
int PianoRollComponent::LaneComponent::ResolveActiveAutoClip (int requested) const
{
    const auto& owner = _owner;
    for (const auto& c : owner._auto_lane_candidates)
        if (c.clip_id == requested
            && std::find (owner._auto_lane_visible.begin(), owner._auto_lane_visible.end(),
                          c.clip_id) != owner._auto_lane_visible.end())
            return c.clip_id;
    for (const auto& c : owner._auto_lane_candidates)
        if (std::find (owner._auto_lane_visible.begin(), owner._auto_lane_visible.end(),
                       c.clip_id) != owner._auto_lane_visible.end())
            return c.clip_id;
    return 0;
}

const IntersectingAutomationClip*
PianoRollComponent::LaneComponent::FindAutoClip (int clip_id) const
{
    for (const auto& c : _owner._auto_lane_candidates)
        if (c.clip_id == clip_id)
            return &c;
    return nullptr;
}

bool PianoRollComponent::LaneComponent::HitTestAutoTensionHandle (
    juce::Point<float> pos, AutoTensionHit& out) const
{
    out = {};
    const auto& owner = _owner;
    for (const auto& cand : owner._auto_lane_candidates)
    {
        if (std::find (owner._auto_lane_visible.begin(), owner._auto_lane_visible.end(),
                       cand.clip_id) == owner._auto_lane_visible.end())
            continue;
        const int mode = owner._model.GetAutomationCurveMode (cand.clip_id);
        if (mode == 0)
            continue;   // Step 没有渐变

        const auto infos = owner._model.GetAutomationKeyInfos (cand.clip_id);
        for (size_t i = 0; i + 1 < infos.size(); ++i)
        {
            const august::AutomationKey a { infos[i].beat, infos[i].value, infos[i].tension };
            const august::AutomationKey b { infos[i + 1].beat, infos[i + 1].value,
                                            infos[i + 1].tension };
            august::ui::AutomationTensionHandle handle;
            if (! august::ui::MakeAutomationTensionHandle (a, b, infos[i].id, handle))
                continue;
            const double lane_mid = cand.start_beat + handle.mid_beat - owner.ClipStartInContainer();
            const float hx = owner.BeatToLaneX (lane_mid);
            const float hy = CurveYForValue (handle.mid_value);
            if (std::fabs (hx - pos.x) < 8.0f && std::fabs (hy - pos.y) < 8.0f)
            {
                out.clip_id = cand.clip_id;
                out.point_id = handle.point_id;
                out.y0 = handle.y0;
                out.y1 = handle.y1;
                out.lane_beat = lane_mid;
                return true;
            }
        }
    }
    return false;
}

bool PianoRollComponent::LaneComponent::AutomationMouseDown (const juce::MouseEvent& event)
{
    auto& owner = _owner;
    owner.RefreshAutomationLaneCandidates();
    int active = ResolveActiveAutoClip (_auto_active_clip);
    if (active == 0 && ! owner._auto_lane_candidates.empty())
    {
        // 第 133 轮：全部隐藏 / 从未选过时兜底显示第一条候选，
        // 不再"吞掉事件却什么也不做"。
        active = owner._auto_lane_candidates.front().clip_id;
        if (std::find (owner._auto_lane_visible.begin(), owner._auto_lane_visible.end(), active)
            == owner._auto_lane_visible.end())
            owner._auto_lane_visible.push_back (active);
    }
    _auto_active_clip = active;
    if (active == 0)
        return true;

    const auto* c = FindAutoClip (active);
    if (c == nullptr)
        return true;

    const double beat = owner.LaneXToBeat (event.position.x);
    const double unit = juce::jmax (0.015625, owner.GetLocalGridUnitBeats());
    const double snapped = juce::jmax (0.0, std::round (beat / unit) * unit);
    const double value = (double) CurveValueAtY (event.position.y);
    const double raw_auto_beat = owner.LaneBeatToAutomationBeat (*c, snapped);
    // 第 133 轮：片段起点晚于 MIDI 片段时，左侧点击换算出的片段内拍为负，
    // AddAutomationPoint 只夹到 0 → 连续点击全堆在第 0 拍、点也不在鼠标位置，
    // 用户看到的就是"绘制完全没有反应"。现在显式夹到 [0, length] 并定位视图。
    const bool outside = raw_auto_beat < -1.0e-6
                      || raw_auto_beat > c->length_beats + 1.0e-6;
    const double auto_beat = juce::jlimit (0.0, c->length_beats, raw_auto_beat);
    if (outside)
    {
        owner.ShowShortcutHint (juce::String (u8"已定位到「") + owner.ActiveAutomationLabel()
                                + juce::String (u8"」片段范围"));
        owner.FocusAutomationLane (active, true);
    }
    const bool ctrl = event.mods.isCtrlDown() || event.mods.isCommandDown();

    // 命中关键点（按 lane 局部拍反算回片段内相对拍）
    double hit_auto_beat = -1.0;
    int hit_clip = 0;
    {
        const double tolerance = 6.0 / juce::jmax (1.0, owner._pixels_per_beat);
        for (const auto& cand : owner._auto_lane_candidates)
        {
            if (std::find (owner._auto_lane_visible.begin(), owner._auto_lane_visible.end(),
                           cand.clip_id) == owner._auto_lane_visible.end())
                continue;
            for (const auto& p : owner._model.GetAutomationPoints (cand.clip_id))
            {
                const double lane_b = cand.start_beat + p.first - owner.ClipStartInContainer();
                if (std::abs (lane_b - beat) <= tolerance)
                {
                    hit_auto_beat = p.first;
                    hit_clip = cand.clip_id;
                    break;
                }
            }
            if (hit_clip != 0) break;
        }
    }

    // 范围外点击只做"创建/夹取"，不移动恰好命中的已有关键点（避免把别处的点拖到边界）。
    if (outside)
    {
        hit_clip = 0;
        hit_auto_beat = -1.0;
    }

    // 第 158 轮：段中点渐变控制点（菱形）。优先级低于关键点、高于"新建点"；
    // Ctrl 仍走框选/多选，不抢。
    if (hit_clip == 0 && ! outside && ! ctrl)
    {
        AutoTensionHit th;
        if (HitTestAutoTensionHandle (event.position, th))
        {
            _auto_active_clip = th.clip_id;
            _auto_tension_clip = th.clip_id;
            _auto_tension_point_id = th.point_id;
            _auto_tension_y0 = th.y0;
            _auto_tension_y1 = th.y1;
            _auto_drag_mode = CurveDrag::kTension;
            owner._model.BeginUndoTransaction (juce::String (u8"调整自动化渐变"));
            repaint();
            return true;
        }
    }

    // Ctrl + 空白 = 框选（松开异或）；Ctrl + 已有点 = 切换该点选中。
    if (ctrl && hit_clip == 0)
    {
        _auto_marquee = true;
        _auto_marquee_a = _auto_marquee_b = event.position;
        _auto_drag_mode = CurveDrag::kNone;
        return true;
    }
    if (ctrl && hit_clip != 0)
    {
        ToggleAutoPointSelection (hit_clip, hit_auto_beat);
        return true;
    }

    owner._model.BeginUndoTransaction (juce::String (u8"编辑自动化曲线"));

    // 右键 / Alt = 扫掠擦除
    if (event.mods.isPopupMenu() || event.mods.isAltDown())
    {
        _owner._model.RemoveAutomationPointsAtBeat (active, auto_beat);
        _auto_drag_mode = CurveDrag::kErase;
        _auto_last_beat = auto_beat;
        ClearAutomationSelection();
        repaint();
        return true;
    }

    // 双击 = 输数值（复用 CC 的对话框逻辑，简化为直接写当前值）
    if (event.getNumberOfClicks() >= 2)
    {
        _owner._model.AddAutomationPoint (active, auto_beat, value);
        repaint();
        return true;
    }

    // 命中已有点：把该片段设为活动，开始移动（每帧删旧点、加新点）。
    if (hit_clip != 0)
    {
        _auto_active_clip = hit_clip;
        const auto* hc = FindAutoClip (hit_clip);
        if (hc != nullptr)
            _owner._model.RemoveAutomationPointsAtBeat (hit_clip, hit_auto_beat);
        _owner._model.AddAutomationPoint (hit_clip, auto_beat, value);
        _auto_drag_mode = CurveDrag::kMove;
        _auto_last_beat = hit_auto_beat;
        _auto_last_value = value;
        repaint();
        return true;
    }

    // 空白：按网格逐格画（阶梯/线性由片段自己的 curveMode 决定）。
    _owner._model.AddAutomationPoint (active, auto_beat, value);
    _auto_drag_mode = CurveDrag::kCreate;
    _auto_last_beat = auto_beat;
    _auto_last_value = value;
    repaint();
    return true;
}

bool PianoRollComponent::LaneComponent::AutomationMouseDrag (const juce::MouseEvent& event)
{
    if (_auto_marquee)
    {
        _auto_marquee_b = event.position;
        repaint();
        return true;
    }
    if (_auto_drag_mode == CurveDrag::kNone || _auto_active_clip == 0)
        return true;

    auto& owner = _owner;
    const auto* c = FindAutoClip (_auto_active_clip);
    if (c == nullptr)
        return true;

    const double beat = owner.LaneXToBeat (event.position.x);
    const double unit = juce::jmax (0.015625, owner.GetLocalGridUnitBeats());
    const double snapped = event.mods.isShiftDown()
        ? juce::jmax (0.0, beat)
        : juce::jmax (0.0, std::round (beat / unit) * unit);
    const double value = (double) CurveValueAtY (event.position.y);

    // 第 158 轮：拖段中点手柄 → 只改这一段张力（不做拍吸附、不增删关键点）。
    if (_auto_drag_mode == CurveDrag::kTension)
    {
        const double tension = august::ui::AutomationTensionFromDrag (
            _auto_tension_y0, _auto_tension_y1, juce::jlimit (0.0, 1.0, value));
        owner._model.SetAutomationPointTension (_auto_tension_clip, _auto_tension_point_id, tension);
        repaint();
        return true;
    }

    const double auto_beat = owner.LaneBeatToAutomationBeat (*c, snapped);
    // 拖到片段范围外不写点，避免重复堆在边界（与 mouseDown 同一判据）。
    if (auto_beat < -1.0e-6 || auto_beat > c->length_beats + 1.0e-6)
        return true;

    if (_auto_drag_mode == CurveDrag::kErase)
    {
        double from = _auto_last_beat, to = auto_beat;
        if (to < from) std::swap (from, to);
        const int steps = juce::jlimit (1, 512, (int) std::ceil ((to - from) / unit) + 1);
        for (int i = 0; i <= steps; ++i)
        {
            const double b = from + (to - from) * (double) i / (double) steps;
            owner._model.RemoveAutomationPointsAtBeat (
                _auto_active_clip, juce::jlimit (0.0, c->length_beats,
                                                std::round (b / unit) * unit));
        }
        _auto_last_beat = auto_beat;
        repaint();
        return true;
    }

    if (_auto_drag_mode == CurveDrag::kMove)
    {
        // 移动：删掉上一次落点、在新落点写入（同值不重复写）。
        if (std::abs (auto_beat - _auto_last_beat) > 1.0e-6
            || std::abs (value - _auto_last_value) > 0.0005)
        {
            owner._model.RemoveAutomationPointsAtBeat (_auto_active_clip, _auto_last_beat);
            owner._model.AddAutomationPoint (_auto_active_clip, auto_beat, value);
            _auto_last_beat = auto_beat;
            _auto_last_value = value;
            repaint();
        }
        return true;
    }

    // kCreate：沿网格逐格补点（与自动化编辑器/CC 曲线同一套 PathFill::Walk）。
    const auto steps = august::PathFill::Walk (
        _auto_last_beat, _auto_last_value, auto_beat, value,
        juce::jmax (1.0e-4, unit), august::PathFill::Mode::kLinear);
    for (const auto& step : steps)
    {
        if (step.beat < 0.0 || step.beat > c->length_beats) continue;
        const double b = step.beat;
        owner._model.AddAutomationPoint (_auto_active_clip, b,
                                         juce::jlimit (0.0, 1.0, step.value));
    }
    owner._model.AddAutomationPoint (_auto_active_clip, auto_beat, value);
    _auto_last_beat = auto_beat;
    _auto_last_value = value;
    repaint();
    return true;
}

void PianoRollComponent::LaneComponent::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().panel_bg);
    g.setColour (august::ui::Theme::Current().grid_line);
    g.drawHorizontalLine (0, 0.0f, (float) getWidth());

    const float margin = 8.0f;
    const float usable = juce::jmax (1.0f, (float) getHeight() - margin * 2.0f);
    const bool pan_mode = _owner._lane_mode == PianoRollComponent::LaneMode::kPan;
    // 第 54 轮（表现力层）：表情 lane 用紫罗兰色，与力度（蓝）/声像（黄绿）区分。
    const bool expr_mode = _owner._lane_mode == PianoRollComponent::LaneMode::kExpression;
    const float centre_y = margin + usable * 0.5f;

    // 左侧模式标签区（不参与编辑），右侧为编辑区。
    const float label_w = (float) PianoRollComponent::kKeyWidth;
    g.setColour (august::ui::Theme::Current().canvas_bg);
    g.fillRect (0.0f, 1.0f, label_w, (float) getHeight() - 1.0f);
    g.setColour (august::ui::Theme::Current().grid_line);
    g.drawVerticalLine ((int) label_w, 0.0f, (float) getHeight());

    // 值刻度参考线（0 / 25 / 50 / 75 / 100%）。
    g.setColour (august::ui::Theme::Current().grid_line.withAlpha (0.7f));
    for (int i = 0; i <= 4; ++i)
    {
        const float y = margin + usable * (float) i / 4.0f;
        g.drawHorizontalLine ((int) y, label_w, (float) getWidth());
    }
    if (pan_mode)
    {
        g.setColour (august::ui::Theme::Current().accent.withAlpha (0.5f));
        g.drawHorizontalLine ((int) centre_y, label_w, (float) getWidth());
    }

    // 横向网格：跟随网格细分。
    const double grid_unit = _owner.GetLocalGridUnitBeats();
    if (grid_unit > 0.0)
    {
        g.setColour (august::ui::Theme::Current().grid_line.withAlpha (0.55f));
        for (double beat = 0.0; beat < _owner.GetContentBeats(); beat += grid_unit)
        {
            const float x = _owner.BeatToLaneX (beat);
            if (x > (float) getWidth())
                break;
            if (x < label_w)
                continue;
            g.drawVerticalLine ((int) x, margin, (float) getHeight() - margin);
        }
    }

    //==========================================================================
    // 第 103 轮 f（用户："同一位置有音量/声相等不同的音符时，只会出现高的那个
    // 横线。正确来讲应该有两个横线分别代表两个音符"）：
    // 第 45 轮为了 O(N) 性能做的"同拍位只画一次"是错的 —— 和弦里同一起拍
    // 的几个音符值往往不同（力度/声像/表情），只画第一个就等于把其它音符
    // 藏起来了。现在去重键 = (拍位, 值档位)：
    //   · 同拍位、不同值 -> 各画一条（顶部横条高度不同，一眼能分辨）；
    //   · 同拍位、同值   -> 仍只画一条（两条完全重叠，重复画无意义）。
    // 值按 1/1000 量化；|值档位| << 50000（pan -1..1、力度/表情 0..1），
    // 所以 `beat_key * 100000 + value_key` 不会串到相邻拍位。仍是 O(N) 哈希。
    //==========================================================================
    std::unordered_set<juce::int64> drawn_keys;
    int handles_drawn = 0;
    const auto notes = _owner._model.GetNotesTree (_owner._clip_id);
    // 第 126 轮：声像/表情改由 CC 曲线驱动，不再画"逐音符手柄"。
    if (notes.isValid() && ! IsCurveMode() && ! IsAutomationMode())
    {
        for (const auto& note : notes)
        {
            const double start_beat = (double) note.getProperty (kPropNoteStartBeat);
            const double lane_value = pan_mode
                ? (double) note.getProperty (kPropNotePan, 0.0)
                : expr_mode ? (double) note.getProperty (kPropNoteExpression, 1.0)
                            : (double) note.getProperty (kPropNoteVelocity, 0.8);
            const auto beat_key = (juce::int64) std::llround (start_beat * 1000.0);
            const auto value_key = (juce::int64) std::llround (lane_value * 1000.0);
            if (! drawn_keys.insert (beat_key * 100000LL + value_key).second)
                continue;

            const float x = _owner.BeatToLaneX (start_beat);
            if (x < label_w - 2.0f || x > (float) getWidth())
                continue;

            ++handles_drawn;

            if (pan_mode)
            {
                const double pan = lane_value;
                const float h = (float) (std::fabs (pan) * usable * 0.5f);
                const bool right = pan >= 0.0;
                const float top = right ? centre_y - h : centre_y;
                g.setColour (right ? august::ui::Theme::Current().success.withAlpha (0.9f)
                                   : august::ui::Theme::Current().warning.withAlpha (0.9f));
                g.fillRect (x - 1.5f, top, 3.0f, juce::jmax (2.0f, h));
                g.fillRect (x - 3.0f, (right ? top : top + h) - 1.5f, 6.0f, 3.0f);
            }
            else if (expr_mode)
            {
                const double expr = lane_value;
                const float h = juce::jmax (2.0f, (float) (expr * usable));
                g.setColour (juce::Colour (0xffc792ea).withAlpha (0.9f));  // theme-ok: 表情曲线识别色
                g.fillRect (x - 1.5f, margin + usable - h, 3.0f, h);
                // 顶部手柄方块（拖拽抓点）。
                g.fillRect (x - 3.5f, margin + usable - h - 1.5f, 7.0f, 3.0f);
            }
            else
            {
                const double velocity = lane_value;
                const float h = juce::jmax (2.0f, (float) (velocity * usable));
                g.setColour (august::ui::Theme::Current().accent.withAlpha (0.9f));
                g.fillRect (x - 1.5f, margin + usable - h, 3.0f, h);
                // 顶部手柄方块（拖拽抓点）。
                g.fillRect (x - 3.5f, margin + usable - h - 1.5f, 7.0f, 3.0f);
            }
        }
    }
    g_lane_handle_count.store (handles_drawn, std::memory_order_relaxed);

    //==========================================================================
    //==========================================================================
    // 第 127 轮（用户："曲线要像自动化一样的绘制方法"）：与自动化编辑器同一套画法 ——
    //   2px 折线（颜色 0xFF4A90D9 同自动化）+ 关键点画成 8px 白色实心圆、描蓝边；
    //   选中点再套一圈浅色环。缓动靠"按 1.5px 采样求值"体现，不做贝塞尔近似。
    //==========================================================================
    // 第 131 轮：自动化片段模式独立于 CC 曲线，单独走一套绘制。
    if (IsAutomationMode())
    {
        DrawAutomationLanes (g, label_w, margin, usable);
    }
    else if (IsCurveMode())
    {
        const int cc = CurrentCcNumber();
        const auto lanes = _owner._model.GetClipCcLanes (_owner._clip_id);
        const auto found = lanes.find (cc);
        const auto curve_colour = august::ui::Theme::Current().accent;
        const float line_y = CurveYForValue (0.5);

        if (found == lanes.end() || found->second.empty())
        {
            // 没有曲线：一条极淡的中线，双击/单击即可加点。
            g.setColour (curve_colour.withAlpha (0.22f));
            g.drawHorizontalLine ((int) line_y, label_w, (float) getWidth());
        }
        else
        {
            const auto& points = found->second;
            juce::Path curve;
            bool started = false;
            for (float x = label_w; x <= (float) getWidth(); x += 1.5f)
            {
                const double beat = _owner.LaneXToBeat (x);
                if (beat < points.front().beat - 1.0e-9 || beat > points.back().beat + 1.0e-9)
                    continue;
                const double v = juce::jlimit (0.0, 1.0, august::EvaluateCcCurve (points, beat));
                const float y = CurveYForValue (v);
                if (! started)
                {
                    curve.startNewSubPath (x, y);
                    started = true;
                }
                else
                {
                    curve.lineTo (x, y);
                }
            }
            if (started)
            {
                g.setColour (curve_colour);
                g.strokePath (curve, juce::PathStrokeType (2.0f));
            }

            for (size_t i = 0; i < points.size(); ++i)
            {
                const float x = _owner.BeatToLaneX (points[i].beat);
                if (x < label_w - 6.0f || x > (float) getWidth() + 6.0f)
                    continue;
                const float y = CurveYForValue (points[i].value);
                const bool selected = ((int) i == _cc_selected_index)
                                      || IsCurvePointSelected (points[i].beat);
                const float r = selected ? 5.0f : 4.0f;
                g.setColour (august::ui::Theme::Current().canvas_bg);
                g.fillEllipse (x - r, y - r, r * 2.0f, r * 2.0f);
                g.setColour (curve_colour);
                g.drawEllipse (x - r, y - r, r * 2.0f, r * 2.0f, 1.5f);
                if (selected)
                {
                    g.setColour (curve_colour.withAlpha (0.45f));
                    g.drawEllipse (x - r - 2.5f, y - r - 2.5f,
                                   (r + 2.5f) * 2.0f, (r + 2.5f) * 2.0f, 1.0f);
                }
            }
        }
        // 框选矩形（Ctrl+拖动中）
        if (_cc_marquee)
        {
            const auto r = juce::Rectangle<float> (_cc_marquee_a, _cc_marquee_b);
            g.setColour (august::ui::Theme::Current().accent.withAlpha (0.12f));
            g.fillRect (r);
            g.setColour (august::ui::Theme::Current().accent.withAlpha (0.6f));
            g.drawRect (r, 1.0f);
        }
        g_lane_handle_count.store ((int) (found != lanes.end() ? found->second.size() : 0),
                                  std::memory_order_relaxed);
    }

    // 左侧五段选择器（第 126 轮 / 第 131 轮）：V 力度 / P CC10 / E CC11 /
    // C 自定义 CC / A 自动化片段。段宽与 LaneSegmentAtX() 一致。
    {
        static const char* const kNames[kNumLaneModes] = { "V", "P", "E", "C", "A" };
        const int cur = (int) _owner._lane_mode;
        const float seg_w = label_w / (float) kNumLaneModes;
        for (int i = 0; i < kNumLaneModes; ++i)
        {
            juce::Rectangle<float> seg ((float) i * seg_w, 1.0f,
                                        juce::jmax (1.0f, seg_w - 1.0f), 14.0f);
            if (i == cur)
            {
                g.setColour (august::ui::Theme::Current().accent.withAlpha (0.85f));
                g.fillRoundedRectangle (seg, august::ui::kCornerTiny);
            }
            g.setColour (i == cur
                             ? august::ui::Theme::ReadableTextOn (august::ui::Theme::Current().accent)
                             : august::ui::Theme::Current().dim_text);
            g.setFont (august::ui::UiFontOptions (9.0f, juce::Font::bold));
            g.drawText (kNames[i], seg, juce::Justification::centred);
        }
        g.setColour (august::ui::Theme::Current().dim_text);
        g.setFont (august::ui::UiFontOptions (8.5f));
        // 第 129 轮（用户："这里字太小了"）：标签从 8.5px 调到 10.5px，
        // 并且把"CC 号"和"模式"分两行画（一行挤不下会互相压）。
        juce::String label_text;
        if (cur == 0)      label_text = juce::String (u8"力度");
        else if (cur == 1) label_text = "CC10";
        else if (cur == 2) label_text = "CC11";
        else if (cur == 3) label_text = "CC " + juce::String (CurrentCcNumber());
        else               label_text = _owner.ActiveAutomationLabel();
        if (cur != 0 && cur != 4)
        {
            // 第 128 轮：把插值模式写在标签上（阶梯 / 线性），点这一行可以切。
            const int mode = _owner._model.GetCcCurveMode (_owner._clip_id, CurrentCcNumber());
            label_text += mode == august::kCcEaseHold ? juce::String (u8" · 阶梯")
                                                      : juce::String (u8" · 线性");
        }
        g.setFont (august::ui::UiFontOptions (10.5f, juce::Font::bold));
        g.drawText (label_text,
                    juce::Rectangle<float> (1.0f, 16.0f,
                                            juce::jmax (1.0f, label_w - (cur == 4 ? 10.0f : 2.0f)),
                                            15.0f),
                    juce::Justification::centred, true);
        if (cur == 4)
        {
            // 小三角：提示这一行可以点开“选哪条自动化”菜单。
            juce::Path caret;
            caret.startNewSubPath (label_w - 8.0f, 22.0f);
            caret.lineTo (label_w - 3.0f, 22.0f);
            caret.lineTo (label_w - 5.5f, 25.0f);
            caret.closeSubPath();
            g.setColour (august::ui::Theme::Current().dim_text);
            g.fillPath (caret);
        }
    }
}

float PianoRollComponent::LaneComponent::CurveValueAtY (float y) const noexcept
{
    const float bottom = 8.0f;
    const float usable = juce::jmax (1.0f, (float) getHeight() - kCurveTop - bottom);
    return juce::jlimit (0.0f, 1.0f, 1.0f - (y - kCurveTop) / usable);
}

float PianoRollComponent::LaneComponent::CurveYForValue (double value) const noexcept
{
    const float bottom = 8.0f;
    const float usable = juce::jmax (1.0f, (float) getHeight() - kCurveTop - bottom);
    return kCurveTop + usable * (float) (1.0 - juce::jlimit (0.0, 1.0, value));
}

void PianoRollComponent::LaneComponent::ShowCurveModeMenu()
{
    const int cc = CurrentCcNumber();
    const int current = _owner._model.GetCcCurveMode (_owner._clip_id, cc);

    juce::PopupMenu menu;
    menu.addSectionHeader ("CC " + juce::String (cc) + juce::String (u8"  插值"));
    menu.addItem (1, juce::String (u8"阶梯"), true, current == august::kCcEaseHold);
    menu.addItem (2, juce::String (u8"线性"), true, current == august::kCcEaseLinear);

    juce::Component::SafePointer<LaneComponent> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [safe, cc] (int result)
                        {
                            if (safe == nullptr || result <= 0)
                                return;
                            safe->_owner._model.BeginUndoTransaction (juce::String (u8"CC 曲线模式"));
                            safe->_owner._model.SetCcCurveMode (
                                safe->_owner._clip_id, cc,
                                result == 1 ? august::kCcEaseHold : august::kCcEaseLinear);
                            safe->repaint();
                        });
}

void PianoRollComponent::LaneComponent::ShowCurveValueDialog (double beat)
{
    const int cc = CurrentCcNumber();
    const auto lanes = _owner._model.GetClipCcLanes (_owner._clip_id);
    double current = 0.5;
    const auto found = lanes.find (cc);
    if (found != lanes.end())
        for (const auto& point : found->second)
            if (std::abs (point.beat - beat) < 1.0e-4)
            {
                current = point.value;
                break;
            }

    auto* dialog = new juce::AlertWindow (
        "CC " + juce::String (cc), juce::String (u8"输入这一格的值（0~127）"),
        juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("v", juce::String ((int) std::lround (current * 127.0)),
                           juce::String (u8"值"));
    dialog->addButton (juce::String (u8"确定"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (juce::String (u8"取消"), 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::Component::SafePointer<LaneComponent> safe (this);
    dialog->enterModalState (true, juce::ModalCallbackFunction::create (
        [safe, dialog, cc, beat] (int result)
        {
            if (safe == nullptr || result != 1)
                return;
            const int raw = juce::jlimit (0, 127,
                                          dialog->getTextEditorContents ("v").getIntValue());
            const int mode = safe->_owner._model.GetCcCurveMode (safe->_owner._clip_id, cc);
            safe->_owner._model.BeginUndoTransaction (juce::String (u8"CC 关键点数值"));
            safe->_owner._model.SetCcCurvePoint (safe->_owner._clip_id, cc, beat,
                                                 (double) raw / 127.0, mode);
            safe->_cc_selected_beat = beat;
            safe->repaint();
        }), true);
}

bool PianoRollComponent::LaneComponent::IsCurvePointSelected (double beat) const noexcept
{
    for (const double b : _cc_selected_beats)
        if (std::abs (b - beat) < 1.0e-4)
            return true;
    return false;
}

void PianoRollComponent::LaneComponent::ToggleCurvePointSelection (double beat)
{
    for (auto it = _cc_selected_beats.begin(); it != _cc_selected_beats.end(); ++it)
        if (std::abs (*it - beat) < 1.0e-4)
        {
            _cc_selected_beats.erase (it);
            _cc_selected_beat = -1.0;
            _cc_selected_index = -1;
            repaint();
            return;
        }
    _cc_selected_beats.push_back (beat);
    _cc_selected_beat = beat;
    repaint();
}

// 整组移动：先把"当前这一批点"删掉，再按位移重新写回去（拍位/值都夹住）。
void PianoRollComponent::LaneComponent::MoveSelectedCurvePoints (double anchor_beat,
                                                                 double anchor_value,
                                                                 double beat, double value)
{
    if (_cc_move_original.empty())
        return;
    const int cc = CurrentCcNumber();
    const double dbeat = beat - anchor_beat;
    const double dvalue = value - anchor_value;

    for (const auto& current : _cc_move_current)
        _owner._model.RemoveCcCurvePoint (_owner._clip_id, cc, current.first);

    _cc_move_current.clear();
    _cc_selected_beats.clear();
    for (const auto& original : _cc_move_original)
    {
        const double b = juce::jmax (0.0, original.first + dbeat);
        const double v = juce::jlimit (0.0, 1.0, original.second + dvalue);
        int ease = august::kCcEaseHold;
        const auto lanes = _owner._model.GetClipCcLanes (_owner._clip_id);
        const auto found = lanes.find (cc);
        if (found != lanes.end())
            for (const auto& point : found->second)
                if (std::abs (point.beat - b) < 1.0e-4)
                    ease = point.ease;
        _owner._model.SetCcCurvePoint (_owner._clip_id, cc, b, v, ease);
        _cc_move_current.emplace_back (b, v);
        _cc_selected_beats.push_back (b);
    }
    repaint();
}

void PianoRollComponent::LaneComponent::DeleteSelectedCurvePoints()
{
    const int cc = CurrentCcNumber();
    std::vector<double> targets = _cc_selected_beats;
    if (targets.empty() && _cc_selected_beat >= 0.0)
        targets.push_back (_cc_selected_beat);
    for (const double beat : targets)
        _owner._model.RemoveCcCurvePoint (_owner._clip_id, cc, beat);
    _cc_selected_beats.clear();
}

int PianoRollComponent::LaneComponent::CurrentCcNumber() const noexcept
{
    if (_owner._lane_mode == PianoRollComponent::LaneMode::kPan)
        return 10;
    if (_owner._lane_mode == PianoRollComponent::LaneMode::kExpression)
        return 11;
    return juce::jlimit (0, 127, _cc_number);
}

void PianoRollComponent::LaneComponent::ApplyAt (juce::Point<float> position)
{
    // 手柄 -> 拍位 -> 值；只用 x 定位（作用于该拍位起始的全部音符）。
    if (position.x < (float) PianoRollComponent::kKeyWidth)
        return;

    // 第 126 轮：曲线模式不走"逐音符写值"，改由鼠标处理函数编辑关键点。
    if (IsCurveMode())
        return;
    const double beat = _owner.LaneXToBeat (position.x);
    const float value = _owner.GetLaneValueAtY (position.y);

    // 手柄是 3px 宽的竖线（顶端抓点方块 7px）：命中判定给 ±4px 容差。
    // 旧实现用 0.001 拍（默认缩放下 ≈ 0.06px）判等，等于"必须像素级对准"——
    // 点在音符的力度/声像手柄上几乎打不中，这也是"有时候设置不了"的一半原因。
    const double tolerance = 4.0 / juce::jmax (1.0, _owner._pixels_per_beat);

    // 第 18 轮（用户问题："有时候在音符设置区滑动太快设置不了途径音符的参数"）：
    // 不再只写"落点那一个拍位"，而是写**整段路径扫过的每一个音符**
    // （上一次落点 → 本次落点），值沿路径线性插值。细节见
    // PianoRollComponent::ApplyLaneValueAlongPath 上的说明。
    //
    // 第 20 轮（用户问题 3）：有选中音符时只改选中的那些
    // （"三个音符同一时刻、只选中 A 和 B"时 C 必须不动）。
    const bool selection_only = ! _owner._selected_note_ids.empty();
    if (! _has_last)
    {
        //======================================================================
        // 第 123 轮（用户："一个位置多音符有不同参数，改一个却改了所有"）：
        // 没有选中时，若这一拍位上叠了多个音符，只锁定点中的那一个
        //（取 lane 值离点击位置最近的），整段手势只写它。
        // 只有一个音符时不锁定，保留"什么都不选也能刷力度"的旧行为。
        //======================================================================
        //==========================================================================
        // 第 125 轮修正（用户："多个音符在同一位置，没选中却只改了一个"）：
        // 第 123/124 轮为了避开"改一个影响整组"加了"锁定离落点最近的那个"，
        // 但真正的病根是**选中态丢了**（点 lane 时被清空），不是广播语义。
        // 现在取消锁定：没选中 = 改该拍位扫过的全部；有选中 = 只改选中的
        //（选区内的全部，不再挑一个）。
        //==========================================================================
        //==========================================================================
        // 第 126 轮（用户："vel 还是会被一起改变"）：按**手柄**决定作用范围。
        //   · 点在某个音符的手柄方块上（±6px）→ 整段手势只改那一个音符；
        //   · 点在空白处（没有手柄就在落点上）→ 改该拍位扫过的全部
        //    （保持"什么都不选也能整段刷力度"的旧手感）。
        // 同一拍位叠了多个音符、手柄又完全重合时分不清是谁，仍按"整组"处理。
        //==========================================================================
        _solo_note_id = 0;
        if (_owner._lane_mode == PianoRollComponent::LaneMode::kVelocity)
        {
            const float margin = 8.0f;
            const float usable = juce::jmax (1.0f, (float) getHeight() - margin * 2.0f);
            const auto all_notes = _owner._model.GetNotesTree (_owner._clip_id);
            int candidate = -1;
            int matches = 0;
            float best_dist = 1.0e9f;
            if (all_notes.isValid())
                for (const auto& note : all_notes)
                {
                    if (std::abs ((double) note.getProperty (kPropNoteStartBeat, 0.0) - beat)
                        > tolerance)
                        continue;
                    const double v = (double) note.getProperty (kPropNoteVelocity, 0.8);
                    const float hy = margin + usable * (float) (1.0 - v);
                    // 第 129 轮（用户："两个音符的力度还是被统一地传进去了"）：
                    // 命中判定从"恰好一个手柄在 ±6px 内"改成"取**最近**的那个手柄"，
                    // 两个手柄挨得很近（力度接近）时也能锁定到点中的那一个。
                    const float dist = std::abs (hy - position.y);
                    if (dist <= 7.0f && (matches == 0 || dist < best_dist))
                    {
                        candidate = (int) note.getProperty (kPropNoteId, -1);
                        best_dist = dist;
                        ++matches;
                    }
                }
            if (matches > 0)
                _solo_note_id = juce::jmax (0, candidate);
        }

        // 手势的第一个落点：路径退化成一个点，只写该点（含手柄容差）。
        _owner.ApplyLaneValueAlongPath (beat, value, beat, value, tolerance, selection_only,
                                        _solo_note_id);
    }
    else
    {
        _owner.ApplyLaneValueAlongPath (_last_beat, _last_value, beat, value, tolerance,
                                        selection_only, _solo_note_id);
    }

    _last_beat = beat;
    _last_value = value;
    _has_last = true;
}

void PianoRollComponent::LaneComponent::mouseDown (const juce::MouseEvent& event)
{
    // 第 132 轮：五段选择器 V / P / E / C / A。
    // 命中与绘制共用 LaneSegmentAtX()；A 段直接切到自动化片段模式，切完就能在
    // 下方区域编辑选中的那条自动化，不再“只弹一个 CC 号菜单”。
    if (! event.mods.isPopupMenu()
        && event.position.x < (float) PianoRollComponent::kKeyWidth
        && event.position.y < 16.0f)
    {
        const int seg = PianoRollComponent::LaneSegmentAtX (event.position.x);
        if (seg < 3)
        {
            _owner.SetLaneMode (seg);
            return;
        }
        if (seg == 4)
        {
            const bool already_auto =
                _owner._lane_mode == PianoRollComponent::LaneMode::kAutomation;
            _owner.EnterAutomationLane();
            // 首次点 A 不弹任何菜单（立刻可编辑）；再点一次才打开“选哪条”菜单。
            if (already_auto)
                _owner.ShowAutomationLaneMenu();
            return;
        }

        // C 段：自定义 CC 菜单。先切到 kCc，菜单取消也停在该模式。
        _owner.SetLaneMode ((int) PianoRollComponent::LaneMode::kCc);
        juce::PopupMenu menu;
        static const int kCommon[] = { 1, 7, 10, 11, 64, 71, 74, 91, 93 };
        for (const int cc : kCommon)
            menu.addItem (1000 + cc, juce::String (cc) + "  " + august::CcNumberName (cc),
                          true, CurrentCcNumber() == cc);
        menu.addSeparator();
        menu.addItem (1, juce::String (u8"输入 CC 号…"));
        juce::Component::SafePointer<LaneComponent> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                            [safe] (int result)
                            {
                                if (safe == nullptr || result <= 0)
                                    return;
                                if (result == 1)
                                {
                                    auto* dialog = new juce::AlertWindow (
                                        juce::String (u8"自定义 CC"),
                                        juce::String (u8"输入 CC 号（0~127）"),
                                        juce::MessageBoxIconType::NoIcon);
                                    dialog->addTextEditor ("cc", "1", "CC");
                                    dialog->addButton (juce::String (u8"确定"), 1);
                                    dialog->addButton (juce::String (u8"取消"), 0);
                                    dialog->enterModalState (true, juce::ModalCallbackFunction::create (
                                        [safe, dialog] (int r)
                                        {
                                            if (safe != nullptr && r == 1)
                                            {
                                                safe->_cc_number = juce::jlimit (
                                                    0, 127, dialog->getTextEditorContents ("cc").getIntValue());
                                                safe->repaint();
                                            }
                                        }), true);
                                    return;
                                }
                                safe->_cc_number = result - 1000;
                                safe->repaint();
                            });
        return;
    }

    // 第 132 轮：A 模式下第二行显示“正在编辑的那条”，点它换一条。
    if (! event.mods.isPopupMenu() && IsAutomationMode()
        && event.position.x < (float) PianoRollComponent::kKeyWidth
        && event.position.y >= 16.0f && event.position.y < 32.0f)
    {
        _owner.ShowAutomationLaneMenu();
        return;
    }

    // 第 128 轮：曲线模式下，左上角第二行是"CC 号 + 插值模式"，点它切阶梯/线性。
    if (! event.mods.isPopupMenu() && IsCurveMode() && ! IsAutomationMode()
        && event.position.x < (float) PianoRollComponent::kKeyWidth
        && event.position.y >= 16.0f && event.position.y < 32.0f)
    {
        ShowCurveModeMenu();
        return;
    }

    // 第 129 轮：这里原来在曲线模式下弹"关键点菜单"，把右键**扫掠擦除**整条挡住了
    //（用户："CC 编辑还是没法像自动化一样右键删除经过时间的关键点"）。
    // 现在曲线模式的右键全部交给下面的擦除逻辑；力度模式保留"右键循环切模式"。
    if (event.mods.isPopupMenu() && ! IsCurveMode() && ! IsAutomationMode())
    {
        _owner.ToggleLaneMode();
        return;
    }

    // 第 130 轮（用户："还是不能扫略删除"）：这句早退挡在曲线分支之前，
    // 右键（isPopupMenu）根本走不到下面的"扫掠擦除"分支 —— 第 129 轮删掉了
    // 旧的关键点菜单，却漏了这个更靠前的早退。曲线模式的右键 / Alt 是擦除
    // 手势，必须放行。
    const bool erase_gesture = IsCurveMode()
        && (event.mods.isPopupMenu() || event.mods.isAltDown());
    if (IsAutomationMode())
    {
        // 图例行（左侧标签区，y>=32）点击切换活动片段。
        if (event.position.x < (float) PianoRollComponent::kKeyWidth
            && event.position.y >= 32.0f && event.mods.isLeftButtonDown())
        {
            const int row = (int) ((event.position.y - 34.0f) / 15.0f);
            int visible_row = 0;
            for (const auto& c : _owner._auto_lane_candidates)
            {
                if (std::find (_owner._auto_lane_visible.begin(), _owner._auto_lane_visible.end(),
                               c.clip_id) == _owner._auto_lane_visible.end())
                    continue;
                if (visible_row == row)
                {
                    _auto_active_clip = c.clip_id;
                    _owner.UpdateLaneModeButtonText();
                    repaint();
                    break;
                }
                ++visible_row;
            }
            return;
        }
        _owner.grabKeyboardFocus();
        AutomationMouseDown (event);
        return;
    }

    if (! event.mods.isLeftButtonDown() && ! erase_gesture)
        return;

    _owner.grabKeyboardFocus();

    //----------------------------------------------------------------------
    // 第 128 轮（用户："编辑方式没有和自动化编辑方式统一"）：
    // 曲线模式改成与自动化编辑器完全一致的手势：
    //   · 左键按住拖动  = 画曲线（沿网格逐格补点，阶梯/线性跟随模式）；
    //   · 左键点已有点  = 拖动这个点；
    //   · 右键按住拖动  = 扫掠擦除；
    //   · 双击          = 输入精确数值（CC 0~127）。
    //----------------------------------------------------------------------
    if (IsCurveMode())
    {
        const int cc = CurrentCcNumber();
        const double beat = _owner.LaneXToBeat (event.position.x);
        const double tolerance = 6.0 / juce::jmax (1.0, _owner._pixels_per_beat);
        const double unit = juce::jmax (0.015625, _owner.GetLocalGridUnitBeats());
        const double snapped = juce::jmax (0.0, std::round (beat / unit) * unit);
        const int mode = _owner._model.GetCcCurveMode (_owner._clip_id, cc);
        const double value = CurveValueAtY (event.position.y);
        const bool ctrl = event.mods.isCtrlDown() || event.mods.isCommandDown();

        // 命中的关键点（-1 = 空白）
        double hit_beat = -1.0;
        double hit_value = 0.0;
        {
            const auto lanes = _owner._model.GetClipCcLanes (_owner._clip_id);
            const auto found = lanes.find (cc);
            if (found != lanes.end())
                for (const auto& point : found->second)
                    if (std::abs (point.beat - beat) <= tolerance)
                    {
                        hit_beat = point.beat;
                        hit_value = point.value;
                        break;
                    }
        }

        _owner._model.BeginUndoTransaction (juce::String (u8"编辑 CC 曲线"));

        // 右键 / Alt：扫掠擦除（与自动化一致）。
        if (event.mods.isPopupMenu() || event.mods.isAltDown())
        {
            if (hit_beat >= 0.0)
                _owner._model.RemoveCcCurvePoint (_owner._clip_id, cc, hit_beat);
            _owner._model.RemoveCcCurvePoint (_owner._clip_id, cc, snapped);
            _cc_drag_mode = CurveDrag::kErase;
            _cc_last_beat = snapped;
            ClearCurveSelection();
            repaint();
            return;
        }

        // 双击：输数值。
        if (event.getNumberOfClicks() >= 2)
        {
            ShowCurveValueDialog (snapped);
            return;
        }

        // Ctrl + 点空白 = 开始框选（松开时异或）；Ctrl + 点已有 = 切换该点选中。
        if (ctrl && hit_beat < 0.0)
        {
            _cc_marquee = true;
            _cc_marquee_a = _cc_marquee_b = event.position;
            _cc_drag_mode = CurveDrag::kNone;
            return;
        }
        if (ctrl && hit_beat >= 0.0)
        {
            ToggleCurvePointSelection (hit_beat);
            return;
        }

        // 点已有关键点：没被选中就先单选它，然后整组拖动。
        if (hit_beat >= 0.0)
        {
            if (! IsCurvePointSelected (hit_beat))
            {
                _cc_selected_beats.clear();
                _cc_selected_beats.push_back (hit_beat);
            }
            _cc_move_original.clear();
            _cc_move_current.clear();
            const auto lanes = _owner._model.GetClipCcLanes (_owner._clip_id);
            const auto found = lanes.find (cc);
            if (found != lanes.end())
                for (const auto& point : found->second)
                    if (IsCurvePointSelected (point.beat))
                    {
                        _cc_move_original.emplace_back (point.beat, point.value);
                        _cc_move_current.emplace_back (point.beat, point.value);
                    }
            _cc_move_anchor_beat = hit_beat;
            _cc_move_anchor_value = hit_value;
            _cc_selected_beat = hit_beat;
            _cc_selected_index = -1;
            _cc_drag_beat = hit_beat;
            _cc_drag_ease = mode;
            _cc_drag_mode = CurveDrag::kMove;
            repaint();
            return;
        }

        // 空白：创建并按当前模式画（拖动时逐格补点）。
        _owner._model.SetCcCurvePoint (_owner._clip_id, cc, snapped, value, mode);
        _cc_selected_beats.clear();
        _cc_selected_beats.push_back (snapped);
        _cc_selected_beat = snapped;
        _cc_selected_index = -1;
        _cc_drag_beat = snapped;
        _cc_drag_ease = mode;
        _cc_last_beat = snapped;
        _cc_last_value = value;
        _cc_drag_mode = CurveDrag::kCreate;
        repaint();
        return;
    }

    _owner._model.BeginUndoTransaction (_owner._lane_mode == PianoRollComponent::LaneMode::kVelocity
                                          ? "edit note velocity"
                                          : (_owner._lane_mode == PianoRollComponent::LaneMode::kPan
                                                 ? "edit note pan"
                                                 : "edit note expression"));
    _dragging = true;
    _has_last = false;   // 第 18 轮：新手势，重置路径起点
    ApplyAt (event.position);
}

void PianoRollComponent::LaneComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (IsAutomationMode())
    {
        AutomationMouseDrag (event);
        return;
    }
    // 第 128 轮：曲线手势（与自动化一致的三种：拖动点 / 逐格画 / 扫掠擦除）。
    if (IsCurveMode())
    {
        // 框选进行中：只更新矩形。
        if (_cc_marquee)
        {
            _cc_marquee_b = event.position;
            repaint();
            return;
        }
        if (_cc_drag_mode == CurveDrag::kNone)
            return;
        const int cc = CurrentCcNumber();
        const double beat = _owner.LaneXToBeat (event.position.x);
        const double unit = juce::jmax (0.015625, _owner.GetLocalGridUnitBeats());
        double snapped = event.mods.isShiftDown() ? beat : std::round (beat / unit) * unit;
        snapped = juce::jmax (0.0, snapped);
        const double value = CurveValueAtY (event.position.y);
        const int mode = _owner._model.GetCcCurveMode (_owner._clip_id, cc);

        if (_cc_drag_mode == CurveDrag::kMove)
        {
            MoveSelectedCurvePoints (_cc_move_anchor_beat, _cc_move_anchor_value,
                                     snapped, value);
            return;
        }

        if (_cc_drag_mode == CurveDrag::kCreate)
        {
            const auto use_step = mode == august::kCcEaseHold;
            const auto steps = august::PathFill::Walk (
                _cc_last_beat, _cc_last_value, snapped, value,
                juce::jmax (1.0e-4, unit),
                use_step ? august::PathFill::Mode::kStep : august::PathFill::Mode::kLinear);

            for (const auto& step : steps)
            {
                const double b = juce::jmax (0.0, step.beat);
                const double v = juce::jlimit (0.0, 1.0, step.value);
                _owner._model.SetCcCurvePoint (_owner._clip_id, cc, b, v, mode);
                _cc_drag_beat = b;
            }
            _owner._model.SetCcCurvePoint (_owner._clip_id, cc, snapped, value, mode);
            _cc_drag_beat = snapped;
            _cc_last_beat = snapped;
            _cc_last_value = value;
            _cc_selected_beat = snapped;
            repaint();
            return;
        }

        if (_cc_drag_mode == CurveDrag::kErase)
        {
            double from = _cc_last_beat;
            double to = snapped;
            if (to < from)
                std::swap (from, to);
            const int steps = juce::jlimit (1, 512, (int) std::ceil ((to - from) / unit) + 1);
            for (int i = 0; i <= steps; ++i)
            {
                const double b = from + (to - from) * (double) i / (double) steps;
                _owner._model.RemoveCcCurvePoint (_owner._clip_id, cc,
                                                  std::round (b / unit) * unit);
            }
            _cc_last_beat = snapped;
            ClearCurveSelection();
            repaint();
            return;
        }
        return;
    }

    if (_dragging)
        ApplyAt (event.position);
}

void PianoRollComponent::LaneComponent::mouseUp (const juce::MouseEvent&)
{
    // 第 131 轮：自动化片段框选结束，异或切换框到的关键点。
    if (_auto_marquee)
    {
        _auto_marquee = false;
        const float x0 = juce::jmin (_auto_marquee_a.x, _auto_marquee_b.x);
        const float x1 = juce::jmax (_auto_marquee_a.x, _auto_marquee_b.x);
        const float y0 = juce::jmin (_auto_marquee_a.y, _auto_marquee_b.y);
        const float y1 = juce::jmax (_auto_marquee_a.y, _auto_marquee_b.y);
        const double beat0 = _owner.LaneXToBeat (x0);
        const double beat1 = _owner.LaneXToBeat (x1);
        for (const auto& c : _owner._auto_lane_candidates)
        {
            if (std::find (_owner._auto_lane_visible.begin(), _owner._auto_lane_visible.end(),
                           c.clip_id) == _owner._auto_lane_visible.end())
                continue;
            for (const auto& p : _owner._model.GetAutomationPoints (c.clip_id))
            {
                const double lane_b = c.start_beat + p.first - _owner.ClipStartInContainer();
                if (lane_b < beat0 - 1.0e-6 || lane_b > beat1 + 1.0e-6) continue;
                const float py = CurveYForValue (p.second);
                if (py < y0 - 3.0f || py > y1 + 3.0f) continue;
                ToggleAutoPointSelection (c.clip_id, p.first);
            }
        }
        repaint();
        return;
    }
    if (IsAutomationMode())
    {
        _auto_drag_mode = CurveDrag::kNone;
        _auto_last_beat = -1.0;
        return;
    }

    // 第 129 轮：框选结束 —— 与自动化一致：**异或**（框到的点切换选中态）。
    if (_cc_marquee)
    {
        _cc_marquee = false;
        const int cc = CurrentCcNumber();
        const auto x0 = juce::jmin (_cc_marquee_a.x, _cc_marquee_b.x);
        const auto x1 = juce::jmax (_cc_marquee_a.x, _cc_marquee_b.x);
        const auto y0 = juce::jmin (_cc_marquee_a.y, _cc_marquee_b.y);
        const auto y1 = juce::jmax (_cc_marquee_a.y, _cc_marquee_b.y);

        const auto lanes = _owner._model.GetClipCcLanes (_owner._clip_id);
        const auto found = lanes.find (cc);
        if (found != lanes.end())
            for (const auto& point : found->second)
            {
                const float px = _owner.BeatToLaneX (point.beat);
                const float py = CurveYForValue (point.value);
                if (px < x0 - 3.0f || px > x1 + 3.0f || py < y0 - 3.0f || py > y1 + 3.0f)
                    continue;
                // 异或：已在选区里的移出，不在的加入。
                bool removed = false;
                for (auto it = _cc_selected_beats.begin(); it != _cc_selected_beats.end(); ++it)
                    if (std::abs (*it - point.beat) < 1.0e-4)
                    {
                        _cc_selected_beats.erase (it);
                        removed = true;
                        break;
                    }
                if (! removed)
                    _cc_selected_beats.push_back (point.beat);
            }
        _cc_selected_beat = _cc_selected_beats.empty() ? -1.0 : _cc_selected_beats.back();
        _cc_selected_index = -1;
        repaint();
        return;
    }

    _dragging = false;
    _has_last = false;   // 第 18 轮：手势结束，下次按下重新开始路径
    _solo_note_id = 0;   // 第 123 轮：解除单音符锁定
    _cc_dragging = false;   // 第 126 轮：结束曲线关键点拖动
    _cc_drag_mode = CurveDrag::kNone;   // 第 128 轮：手势结束
    _cc_last_beat = -1.0;
}

//==============================================================================
// 第 83 轮 B9：小节/拍标尺。每整拍一个刻度：
//   · 小节首拍 = 小节号（白、粗体），并画更亮更粗的**小节线**；
//   · 小节内其余拍 = 拍号（灰），画暗细**拍线**；
// 于是从左到右读成 1 2 3 4 | 2 2 3 4（首拍位置显示小节号，其后是拍号）。
// x 换算与 SeekBar / Lane 同用 BeatToLaneX，故与下方网格严格对齐。
//==============================================================================
void PianoRollComponent::RulerComponent::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().panel_bg);
    g.setColour (august::ui::Theme::Current().grid_line);
    g.drawHorizontalLine (getHeight() - 1, 0.0f, (float) getWidth());

    const float label_w = (float) PianoRollComponent::kKeyWidth;
    g.setColour (august::ui::Theme::Current().canvas_bg);
    g.fillRect (0.0f, 0.0f, label_w, (float) getHeight());
    g.setColour (august::ui::Theme::Current().grid_line);
    g.drawVerticalLine ((int) label_w, 0.0f, (float) getHeight());
    g.setColour (august::ui::Theme::Current().dim_text);
    g.setFont (august::ui::UiFontOptions (10.0f));
    g.drawText (juce::String (u8"小节/拍"),
                juce::Rectangle<float> (2.0f, 0.0f, label_w - 4.0f, (float) getHeight()),
                juce::Justification::centred, true);

    // 第 141 轮：小节线不再用 "beat % beats_per_bar" —— 时间轴上有速度/拍号标记时
    // 拍号会在中途变（4/4 -> 3/4），等距取模会把后面所有小节线画错、小节号也数错。
    // 统一问曲速地图：本片段起点 = 第几小节、这一拍是不是小节线，都由它算。
    const auto& tempo_map = _owner._model.GetTempoMap();
    const double clip_start = _owner.ClipStartInContainer();
    const double px_per_beat = _owner._pixels_per_beat;
    const int view_x = _owner._grid_viewport.getViewPositionX();
    // 第 103 轮：网格缓存/可见区宽度用**视口宽**（组件全宽在最大缩放时 = 32768，
    // 会把按全宽建的背景缓存撑到 428MB 分配失败 —— 调内行/底色整体消失）。
    const int view_w = juce::jmax (1, _owner._grid_viewport.getWidth());
    const int first_beat = juce::jmax (0, (int) ((double) view_x / px_per_beat) - 1);
    const int last_beat = (int) ((double) (view_x + view_w) / px_per_beat) + 1;

    const float top_h = (float) getHeight() * 0.55f;

    for (int beat = first_beat; beat <= last_beat; ++beat)
    {
        const float x = _owner.BeatToLaneX ((double) beat);
        if (x < label_w || x > (float) getWidth())
            continue;

        const double abs_beat = clip_start + (double) beat;
        // 小节线交给下面的"按地图走小节"循环 —— 7/8 这种一小节 3.5 拍时，
        // 小节线落在半拍上，这个整拍循环根本遍历不到它。
        if (tempo_map.IsBarStart (abs_beat))
            continue;

        const auto bar = tempo_map.BarAt (abs_beat);
        const int beat_in_bar = juce::jmax (0, (int) std::lround (abs_beat - bar.start));

        // 第 83 轮 B9：小节线比拍线更亮、更粗（2px vs 1px）。
        g.setColour (august::ui::Theme::Shade (august::ui::Theme::Current().grid_line, 0.25f));
        g.drawLine (x, 0.0f, x, (float) getHeight(), 1.0f);

        //==========================================================================
        // 第 134 轮（用户截图："标尺数字像渲染错了"）：
        // 旧实现小节号和拍号都用"线右侧左对齐 + 同样的白色"，
        // 于是第 2 小节读起来是 `2 2 3 4`、第 3 小节是 `3 2 3 4`——
        // 用户看到的就是"1 2 3 4 2 2 3 4 3 2 3"，像数字乱序。
        // 现在：小节号贴在小节线**右侧**加粗白色；拍号贴在自己那条拍线**左侧**
        // 右对齐、灰且小。两者分居竖线两侧，视觉上不会再连成"2 2"。
        //==========================================================================
        // 上下两行：**上面只放小节号**，下面只放拍号。
        // 一行里混排"小节号 + 拍号"无论怎么对齐都会读成 `2 2`；
        // 分行之后第 2 小节清楚读作"上排 2 / 下排 2 3 4"。
        g.setColour (august::ui::Theme::Current().dim_text);
        g.setFont (august::ui::UiFontOptions (9.0f));
        g.drawText (juce::String (beat_in_bar + 1),
                    juce::Rectangle<float> (x + 2.0f, top_h - 3.0f, 22.0f,
                                            (float) getHeight() - top_h + 3.0f),
                    juce::Justification::centredLeft, false);
    }

    //--------------------------------------------------------------------------
    // 小节线 + 小节号：按地图一小节一小节往前走（拍号变化处长度自动变）。
    //--------------------------------------------------------------------------
    {
        const double right_px = (double) getWidth() + 40.0;
        auto bar = tempo_map.BarAt (clip_start + (double) first_beat);
        for (int guard = 0; guard < 65536; ++guard)
        {
            const double local = bar.start - clip_start;
            const float x = _owner.BeatToLaneX (local);
            if (x > (float) right_px)
                break;
            if (x >= label_w && x <= (float) getWidth())
            {
                g.setColour (august::ui::Theme::Shade (august::ui::Theme::Current().grid_line, 0.45f));
                g.drawLine (x, 0.0f, x, (float) getHeight(), 2.0f);

                g.setColour (august::ui::Theme::Current().text);
                g.setFont (august::ui::UiFontOptions (11.0f, juce::Font::bold));
                g.drawText (juce::String (bar.index + 1),
                            juce::Rectangle<float> (x + 4.0f, 0.0f, 34.0f, top_h),
                            juce::Justification::centredLeft, false);
            }
            const auto next = tempo_map.NextBar (bar);
            if (next.start <= bar.start + 1.0e-9)
                break;
            bar = next;
        }
    }
}

//==============================================================================
// 第 83 轮 B21：键盘/网格区与底部 lane 之间的可拖动分界线（~6px）。
//==============================================================================
void PianoRollComponent::LaneDividerComponent::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().panel_bg);
    g.setColour (august::ui::Theme::Current().window_bg);
    g.drawHorizontalLine (0, 0.0f, (float) getWidth());
    g.drawHorizontalLine (getHeight() - 1, 0.0f, (float) getWidth());
    // 中央几粒短横 = "可抓握"提示。
    g.setColour (august::ui::Theme::Current().dim_text);
    const float cx = (float) getWidth() * 0.5f;
    for (int i = -2; i <= 2; ++i)
        g.fillRect (cx + (float) i * 6.0f - 1.0f, (float) (getHeight() / 2 - 1), 2.0f, 2.0f);
}

void PianoRollComponent::LaneDividerComponent::mouseDown (const juce::MouseEvent&)
{
    // 第 83 轮 B21：按下不立即改高度（分界线位置本就由当前比例决定，
    // 点一下不该让 lane 突然跳），真正的比例更新在 mouseDrag。
}

void PianoRollComponent::LaneDividerComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (! event.mods.isLeftButtonDown())
        return;
    // 鼠标换算到宿主坐标：lane 高度 = 宿主底边 - 鼠标 y，占总高比例即新比例。
    const int y_in_owner = (int) event.getEventRelativeTo (&_owner).position.y;
    const double total_h = (double) juce::jmax (1, _owner.getHeight());
    const double ratio = (double) (total_h - y_in_owner) / total_h;
    const double clamped = juce::jlimit (PianoRollComponent::kMinLaneRatio,
                                         PianoRollComponent::kMaxLaneRatio, ratio);
    if (std::fabs (clamped - _owner._lane_height_ratio) < 1.0e-6)
        return;
    _owner._lane_height_ratio = clamped;
    _owner.resized();   // 第 83 轮 B21：重排，分界线跟随鼠标、lane 按比例伸缩
}

//==============================================================================
// 【第 31 轮】顶部播放位置条（用户要求："像音量/声相调整一样固定显示，但放在
// 最上面"）。布局：左侧 kKeyWidth 是状态文字区（非模态提示 + 当前拍位数字），
// 右侧是刻度区（整拍亮线、网格细分暗线、播放头亮线 + 小三角）。
// 点击/拖动 = 调整播放位置（细粒度，不吸附网格——seek 是定位不是画音符）。
void PianoRollComponent::SeekBarComponent::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().panel_bg);
    g.setColour (august::ui::Theme::Current().grid_line);
    g.drawHorizontalLine (getHeight() - 1, 0.0f, (float) getWidth());

    const float label_w = (float) PianoRollComponent::kKeyWidth;
    g.setColour (august::ui::Theme::Current().canvas_bg);
    g.fillRect (0.0f, 0.0f, label_w, (float) getHeight());
    g.setColour (august::ui::Theme::Current().grid_line);
    g.drawVerticalLine ((int) label_w, 0.0f, (float) getHeight());

    // 左侧：非模态状态提示（优先）或当前播放拍位。
    g.setColour (august::ui::Theme::Current().text);
    if (_owner._status_text.isNotEmpty())
    {
        g.setFont (august::ui::UiFontOptions (12.0f));
        g.drawText (_owner._status_text,
                    juce::Rectangle<float> (4.0f, 0.0f, label_w - 8.0f, (float) getHeight()),
                    juce::Justification::centredLeft, true);
    }
    else
    {
        g.setFont (august::ui::UiFontOptions (11.0f));
        g.setColour (august::ui::Theme::Current().dim_text);
        g.drawText (juce::String (u8"位置 ") + juce::String (_owner._local_playhead_beats, 2),
                    juce::Rectangle<float> (4.0f, 0.0f, label_w - 8.0f, (float) getHeight()),
                    juce::Justification::centredLeft, true);
    }

    // 刻度：整拍亮线；网格细分（若非整拍网格）画暗线。
    const double grid_unit = _owner.GetLocalGridUnitBeats();
    const double max_beat = juce::jmin (_owner.GetContentBeats(),
                                        _owner.XToBeat ((float) getWidth() * 2.0f) + 1.0);
    for (double beat = 0.0; beat <= max_beat; beat += 1.0)
    {
        const float x = _owner.BeatToLaneX (beat);
        if (x < label_w || x > (float) getWidth())
            continue;
        g.setColour (august::ui::Theme::Shade (august::ui::Theme::Current().grid_line, 0.25f));
        g.drawVerticalLine ((int) x, 0.0f, (float) getHeight());
        if (grid_unit > 0.0 && grid_unit < 1.0)
        {
            g.setColour (august::ui::Theme::Current().lane_b);
            for (double sub = beat + grid_unit; sub < beat + 1.0 - 1.0e-9; sub += grid_unit)
            {
                const float sx = _owner.BeatToLaneX (sub);
                if (sx > label_w && sx < (float) getWidth())
                    g.drawVerticalLine ((int) sx, 0.0f, (float) getHeight());
            }
        }
    }

    // 播放头：亮竖线 + 顶部倒三角。
    const float px = _owner.BeatToLaneX (_owner._local_playhead_beats);
    if (px >= label_w && px <= (float) getWidth())
    {
        g.setColour (august::ui::Theme::Current().accent);
        g.drawVerticalLine ((int) px, 0.0f, (float) getHeight());
        juce::Path triangle;
        triangle.addTriangle (px - 5.0f, 0.0f, px + 5.0f, 0.0f, px, 7.0f);
        g.fillPath (triangle);
    }
}

double PianoRollComponent::SeekBarComponent::XToSeekBeat (float x) const noexcept
{
    // BeatToLaneX 的逆运算：beat = (x - kKeyWidth + viewX) / ppb。
    const float content_x = x - (float) PianoRollComponent::kKeyWidth
                            + (float) _owner._grid_viewport.getViewPositionX();
    return juce::jlimit (0.0, _owner.GetContentBeats(), _owner.XToBeat (content_x));
}

void PianoRollComponent::SeekBarComponent::mouseDown (const juce::MouseEvent& event)
{
    if (! event.mods.isLeftButtonDown() || ! _owner.GetClip().isValid())
        return;
    _owner.grabKeyboardFocus();
    _owner.SetLocalPlayhead (XToSeekBeat (event.position.x));
}

void PianoRollComponent::SeekBarComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (! event.mods.isLeftButtonDown() || ! _owner.GetClip().isValid())
        return;
    _owner.SetLocalPlayhead (XToSeekBeat (event.position.x));
}

//==============================================================================
// 【第 31 轮】非模态状态提示：顶部条左侧显示约 4 秒后自动消失。
// 取代"工具未框选"场景下的 AlertWindow 模态弹窗（用户：弹窗能用但不流畅）。
void PianoRollComponent::ShowStatusMessage (const juce::String& text)
{
    _status_text = text;
    _status_until_ms = juce::Time::getMillisecondCounter() + 4000;
    _seek_bar.repaint();
}

// 第 125 轮：快捷键反馈比普通状态消息短得多，只是"短暂浮现"。
void PianoRollComponent::ShowShortcutHint (const juce::String& text)
{
    _status_text = text;
    _status_until_ms = juce::Time::getMillisecondCounter() + 1100;
    _seek_bar.repaint();
}

//==============================================================================
void PianoRollComponent::SetLocalPlayhead (double beat)
{
    // 第 97 轮：快速乱拖时外部可能传来非法值，先挡住再算坐标。
    if (! std::isfinite (beat))
        return;

    const auto clip = GetClip();
    if (! clip.isValid())
        return;

    // 【第 32 轮·性能】同 timerCallback：seek 只重绘播放头窄带，不整窗重绘
    // （拖动 seek 时每帧全量 paint 会让"拖动播放线"本身变成卡顿源）。
    const int old_x = (int) BeatToX (_local_playhead_beats);
    _local_playhead_beats = juce::jlimit (0.0, (double) clip.getProperty (kPropClipLengthBeats), beat);
    const int new_x = (int) BeatToX (_local_playhead_beats);

    if (OnSeekPlayhead)
        OnSeekPlayhead ((double) clip.getProperty (kPropClipStartBeat) + _local_playhead_beats);

    constexpr int band_w = kPlayheadRepaintBandWidth;
    _note_grid.repaint (juce::Rectangle<int> (old_x - band_w / 2, 0, band_w,
                                              _note_grid.getHeight()));
    _note_grid.repaint (juce::Rectangle<int> (new_x - band_w / 2, 0, band_w,
                                              _note_grid.getHeight()));

    // 第 96 轮：拖动播放线时拖影也要跟着刷（不只是那 4px 线）。
    _last_playhead_move_ms = (double) juce::Time::getMillisecondCounter();
    RepaintPlayheadEffectRegion();
}

//==============================================================================
// 第 96 轮：算出"播放头效果"需要重绘的水平区间并整片重绘。
//
// 只挑可能被影响的音符：起点已经过去（或马上到）、且离开还不算太久的音符。
// 区间再夹到视口可见范围，避免把屏幕外一整段都刷一遍（第 32 轮的性能教训）。
//==============================================================================
//==============================================================================
// 第 97 轮：在**每次绘制之前**按全部音符重建特效状态。
//
// 旧实现把状态机塞在音符绘制循环里，而循环开头有"视口外的音符 continue"，
// 于是被裁掉的音符状态永远不更新/不清理；快速拖动播放头时又会反复进出，
// 三张 map 各自增删 → 屏幕上留下擦不掉的旧拖影（用户："移动后恢复正常"）。
// 现在：一次遍历全部音符（不受视口影响），每帧生成一张干净的新表。
//==============================================================================
void PianoRollComponent::UpdateNoteEffectStates (double now_ms) noexcept
{
    // 播放头先夹紧：NaN / 越界值拿去算 BeatToX 再转 int 是 UB。
    double ph = _local_playhead_beats;
    if (! std::isfinite (ph))
        ph = 0.0;
    const auto clip = GetClip();
    const double clip_len = clip.isValid()
        ? juce::jmax (1.0, (double) clip.getProperty (kPropClipLengthBeats, 16.0))
        : 16.0;
    _local_playhead_beats = juce::jlimit (0.0, clip_len, ph);
    ph = _local_playhead_beats;

    const auto notes = _model.GetNotesTree (_clip_id);
    if (! notes.isValid())
    {
        _note_effects.clear();
        return;
    }

    std::map<int, NoteEffectState> next;
    for (const auto& n : notes)
    {
        const int note_id = (int) n.getProperty (kPropNoteId, 0);
        if (note_id <= 0)
            continue;
        const double start = (double) n.getProperty (kPropNoteStartBeat, 0.0);
        const double length = (double) n.getProperty (kPropNoteLengthBeats, 0.0);
        if (! std::isfinite (start) || ! std::isfinite (length) || length <= 0.0)
            continue;
        const double end = start + length;

        const auto it = _note_effects.find (note_id);
        NoteEffectState st = (it != _note_effects.end()) ? it->second : NoteEffectState {};

        if (ph >= start && ph < end)
        {
            // 碰到开头（或重新进入）：记一次时刻，拖影跟到播放头。
            if (st.touch_ms <= 0.0)
                st.touch_ms = now_ms;
            st.leave_ms = 0.0;
            st.trail_beat = juce::jlimit (0.0, length, ph - start);
            next[note_id] = st;
        }
        else if (ph >= end && st.trail_beat >= 0.0)
        {
            // 离开：拖影终点停在原地，只按时间衰减（第 97 轮：260ms，比 600ms 更快）。
            if (st.touch_ms > 0.0)
            {
                st.leave_ms = now_ms;
                st.touch_ms = 0.0;
            }
            const double age = now_ms - st.leave_ms;
            const double fade = std::exp (-juce::jmax (0.0, age) / 260.0);
            if (st.leave_ms > 0.0 && age >= 0.0 && fade > 0.01)
                next[note_id] = st;
            // 否则直接丢弃 —— 表里不会留死条目。
        }
        // 其余情况（还没碰到 / 播放头被拖回起点之前）：不写入 = 立刻清干净，
        // 这正是快速乱动时不该残留旧拖影的保证。
    }

    _note_effects.swap (next);
}

void PianoRollComponent::ClearNoteEffectStates() noexcept
{
    _note_effects.clear();
    _last_effect_rect = {};
}

void PianoRollComponent::RepaintPlayheadEffectRegion()
{
    ++_effect_repaint_count;   // 探针可观测

    // 第 97 轮：快速拖动播放头（SetLocalPlayhead）会在两帧 paint 之间连续调用本函数，
    // 若沿用上一次 paint 的旧状态表，脏区会算错、旧拖影擦不干净。
    // 这里重算一次（幂等；每帧最多两次，602 音符的 map 重建 < 0.1ms）。
    UpdateNoteEffectStates ((double) juce::Time::getMillisecondCounter());

    const int view_l = _grid_viewport.getViewPositionX();
    const int view_r = view_l + juce::jmax (1, _grid_viewport.getWidth());

    // 夹到视口并真正 repaint，返回"实际刷过的矩形"供下一帧擦除。
    auto paint_rect = [this, view_l, view_r] (juce::Rectangle<int> r) -> juce::Rectangle<int>
    {
        const int l = juce::jmax (r.getX() - 4, view_l - 4);
        const int rr = juce::jmin (r.getRight() + 64, view_r + 64);
        if (rr <= l)
            return {};
        const int w = rr - l;
        _note_grid.repaint (l, 0, w, _note_grid.getHeight());
        return juce::Rectangle<int> (l, 0, w, 1);
    };

    //--------------------------------------------------------------------------
    // 当前有特效的音符区间（按状态表，不再用"拍位粗判"漏掉余辉中的音符）。
    //--------------------------------------------------------------------------
    juce::Rectangle<int> current;
    const auto notes = _model.GetNotesTree (_clip_id);
    int used = 0;
    if (notes.isValid())
    {
        for (const auto& n : notes)
        {
            const int id = (int) n.getProperty (kPropNoteId, 0);
            if (_note_effects.find (id) == _note_effects.end())
                continue;
            if (++used > kMaxEffectNotes)
                break;                       // 性能上限（第 97 轮）

            const double st_beat = (double) n.getProperty (kPropNoteStartBeat, 0.0);
            const double len = (double) n.getProperty (kPropNoteLengthBeats, 0.0);
            const int a = ClampEffectX (BeatToX (st_beat));
            const int b = ClampEffectX (BeatToX (st_beat + len));
            if (b <= a)
                continue;
            const auto r = juce::Rectangle<int> (a, 0, b - a, 1);
            current = current.isEmpty() ? r : current.getUnion (r);
        }
    }

    //--------------------------------------------------------------------------
    // ★ 第 97 轮（用户第 2 项）：**先擦上一帧**，再画这一帧。
    // 旧版只按"当前有特效"的音符算脏区，快速跳转时旧拖影所在区域不在新脏区里，
    // 于是那块白永远留在屏幕上，直到用户再动一下窗口才被整体重绘擦掉。
    //--------------------------------------------------------------------------
    if (! _last_effect_rect.isEmpty())
        paint_rect (_last_effect_rect);

    _last_effect_rect = current.isEmpty() ? juce::Rectangle<int> () : paint_rect (current);
}

void PianoRollComponent::UpdateClipLengthFromNotes (bool allow_shrink)
{
    const auto notes = _model.GetNotesTree (_clip_id);
    if (! notes.isValid())
        return;

    double max_end_beat = 0.0;
    for (const auto& note : notes)
    {
        const double end = (double) note.getProperty (kPropNoteStartBeat)
                           + (double) note.getProperty (kPropNoteLengthBeats);
        max_end_beat = juce::jmax (max_end_beat, end);
    }

    double new_length = juce::jmax (1.0, max_end_beat);
    // pattern 内钢琴窗：片段长度固定为 pattern 循环长度（超出部分忽略，第 7 轮）。
    if (_pattern_loop_beats > 0.0)
        return;
    else
    {
        // 第 81 轮（用户："仍旧没等到小节结尾再循环"）：
        // 片段长度原来 = **最后一个音符的结束位置**（例如 4.5 拍），
        // 于是时间线上片段尾停在半小节处、播放/试听的回绕点也在那里。
        // 现在向上取整到小节线：片段尾、循环点、界面上的绿色片段框三者对齐
        //（与引擎的 GetClipLoopLengthBeats 同一套"小节末尾"语义）。
        const int sig_num = juce::jmax (1, _model.GetTimeSigNum());
        const int sig_den = juce::jmax (1, _model.GetTimeSigDen());
        const double beats_per_bar = juce::jmax (0.25, (double) sig_num * 4.0 / (double) sig_den);
        new_length = std::ceil (new_length / beats_per_bar - 1.0e-9) * beats_per_bar;
    }

    const auto clip = _model.GetClip (_clip_id);
    if (! clip.isValid())
        return;

    //==========================================================================
    // 第 103 轮 d（用户："片段跨度这么长时，钢琴窗没有显示完全，疑似长度受限制"）：
    // 打开钢琴窗 / 每次改音符都会走到这里，而旧实现**无条件**把片段长度写成
    // "最后一个音符末尾向上取整到小节" —— 用户刚在时间线上拉长的片段，一进
    // 钢琴窗就被缩回去（实测 300 拍变 4 拍，右侧整段"显示不全"）。
    // 改成**只增不减**：只有音符越过片段末尾时才把片段撑长；要缩短请到时间线拖。
    //==========================================================================
    //==========================================================================
    // 第 121 轮（用户："让 MIDI 片段长度根据最后一个音符位置所在小节变化"）：
    // 片段长度 = **最后一个音符末尾所在小节的末尾**，并且**可增可减**
    //（第 103 轮 d 曾经为了"别把用户在时间线拉长的片段缩回去"改成只增不减，
    //  现在按用户要求恢复自动跟随）。
    // pattern 内不受影响（片段长度固定 = pattern 循环长度，上面已 return）。
    //==========================================================================
    const double current_length = (double) clip.getProperty (kPropClipLengthBeats, 1.0);
    if (allow_shrink ? (std::abs (new_length - current_length) > 1.0e-6)
                     : (new_length > current_length + 1.0e-6))
        _model.SetClipLengthBeats (_clip_id, new_length);
}

void PianoRollComponent::ZoomAt (juce::Point<float> position, double zoom_factor)
{
    // 第 17 轮（用户问题 11）：横纵缩放已可分别调整，这里保留"两者同比"的
    // 兼容入口（Ctrl+滚轮仍按等比缩放）。
    ZoomAt (position, zoom_factor, true, true);
}

// 第 17 轮（用户问题 11）：横向（拍宽）与纵向（键高）缩放可分别调整。
// 分别缩放时必须各自保持锚点：横向缩放保持鼠标下的**拍**不变，
// 纵向缩放保持鼠标下的**音高**不变；未参与缩放的那一维完全不动。
void PianoRollComponent::ZoomAt (juce::Point<float> position, double zoom_factor,
                                 bool zoom_horizontal, bool zoom_vertical)
{
    const double old_ppb = _pixels_per_beat;
    const int old_key_height = _key_height;

    const double new_ppb = zoom_horizontal
                               ? juce::jlimit (kMinPixelsPerBeat, kMaxPixelsPerBeat,
                                               old_ppb * zoom_factor)
                               : old_ppb;
    const int new_key_height = zoom_vertical
                                   ? juce::jlimit (kMinKeyHeight, kMaxKeyHeight,
                                                   (int) std::round (old_key_height * zoom_factor))
                                   : old_key_height;
    if (new_ppb == old_ppb && new_key_height == old_key_height)
        return;

    // 第 134 轮：直接缩放（滚轮 / 探针）要打断正在跑的补间，否则两套锚点打架。
    ++_zoom_anim_id;

    // 鼠标位于滚动内容上：position 是内容坐标（含滚动偏移）。
    // 保持鼠标下的拍与音高不变（P3-7 修复：不再跳回起始位置）。
    const int scroll_x = _grid_viewport.getViewPositionX();
    const int scroll_y = _grid_viewport.getViewPositionY();
    const double mouse_x_in_view = position.x - scroll_x;
    const double mouse_y_in_view = position.y - scroll_y;
    const double beat_at_mouse = (double) position.x / juce::jmax (1.0, old_ppb);
    const int pitch_at_mouse = kTopPitch - (int) ((scroll_y + mouse_y_in_view)
                                                  / juce::jmax (1, old_key_height));

    ZoomToLevels (beat_at_mouse, pitch_at_mouse, mouse_x_in_view, mouse_y_in_view,
                  new_ppb, new_key_height, true);
}

//==============================================================================
// 第 134 轮：一次缩放的真正落地。锚点用（拍, 音高）表示 —— 与缩放级别无关，
// 所以补间的每一帧都能把同一个音乐位置钉在视口里的同一处，画面不会"游"。
//==============================================================================
void PianoRollComponent::ZoomToLevels (double anchor_beat, int anchor_pitch,
                                       double offset_x, double offset_y,
                                       double new_ppb, int new_key_height, bool persist)
{
    _pixels_per_beat = juce::jlimit (kMinPixelsPerBeat, kMaxPixelsPerBeat, new_ppb);
    _key_height = juce::jlimit (kMinKeyHeight, kMaxKeyHeight, new_key_height);
    UpdateContentSizes();

    const int new_scroll_x = juce::jmax (
        0, (int) std::lround (anchor_beat * _pixels_per_beat - offset_x));
    const int new_scroll_y = juce::jmax (
        0, (int) std::lround ((double) (kTopPitch - anchor_pitch) * (double) _key_height - offset_y));
    _grid_viewport.setViewPosition (new_scroll_x, new_scroll_y);
    // 显式同步左侧键盘（缩放改变内容尺寸后滚动值可能不变，scrollBarMoved 不触发，
    // 导致键盘与音符网格错位）。
    _keyboard_viewport.SyncFrom (new_scroll_y);

    UpdateZoomLabel();
    _note_grid.repaint();
    _keyboard.repaint();
    RefreshLaneForScroll();   // 缩放改变 BeatToX，条区需重新对齐
    if (persist)
        SaveSettings();       // 第 83 轮 B7：横/纵缩放持久化
}

//==============================================================================
// 第 134 轮（用户："增加一些提升手感的动画"）：缩放不再"啪"地跳一档，
// 而是 5 帧 / ~80ms 平滑过渡（ease-out，快起慢收），像推子推上去。
// 探针 / 截图模式（AnimationsEnabled() == false）仍然一步到位。
//==============================================================================
void PianoRollComponent::AnimateZoomTo (double target_ppb, int target_key_height)
{
    target_ppb = juce::jlimit (kMinPixelsPerBeat, kMaxPixelsPerBeat, target_ppb);
    target_key_height = juce::jlimit (kMinKeyHeight, kMaxKeyHeight, target_key_height);

    const int view_w = juce::jmax (1, _grid_viewport.getWidth());
    const int view_h = juce::jmax (1, _grid_viewport.getHeight());
    const int scroll_x = _grid_viewport.getViewPositionX();
    const int scroll_y = _grid_viewport.getViewPositionY();

    // 锚点 = 视口正中的那个（拍, 音高）。
    const double anchor_beat = ((double) scroll_x + (double) view_w * 0.5)
                               / juce::jmax (1.0, _pixels_per_beat);
    const int anchor_pitch = kTopPitch
                             - (int) (((double) scroll_y + (double) view_h * 0.5)
                                      / juce::jmax (1, _key_height));
    const double offset_x = (double) view_w * 0.5;
    const double offset_y = (double) view_h * 0.5;

    if (! august::ui::AnimationsEnabled())
    {
        ZoomToLevels (anchor_beat, anchor_pitch, offset_x, offset_y,
                      target_ppb, target_key_height, true);
        return;
    }

    const int token = ++_zoom_anim_id;
    const double start_ppb = _pixels_per_beat;
    const int start_kh = _key_height;
    if (std::fabs (start_ppb - target_ppb) < 1.0e-9 && start_kh == target_key_height)
        return;

    constexpr int kSteps = 5;
    for (int step = 1; step <= kSteps; ++step)
    {
        juce::Timer::callAfterDelay (
            16 * step,
            [safe = juce::Component::SafePointer<PianoRollComponent> (this), token,
             start_ppb, start_kh, target_ppb, target_key_height,
             anchor_beat, anchor_pitch, offset_x, offset_y, step]
            {
                auto* self = safe.getComponent();
                if (self == nullptr || self->_zoom_anim_id != token)
                    return;   // 被打断 / 窗口已关

                const bool last = (step == kSteps);
                const double t = (double) step / (double) kSteps;
                const double e = 1.0 - (1.0 - t) * (1.0 - t);   // ease-out
                const double ppb = last ? target_ppb : start_ppb + (target_ppb - start_ppb) * e;
                const int kh = last ? target_key_height
                                    : (int) std::round ((double) start_kh
                                                        + (double) (target_key_height - start_kh) * e);
                self->ZoomToLevels (anchor_beat, anchor_pitch, offset_x, offset_y,
                                    ppb, kh, last);
                if (last)
                    self->_zoom_anim_id = 0;
            });
    }
}

// 用户问题 11：把当前缩放倍率显示到按钮上（相对默认值），
// 让"横向/纵向现在是几倍"一目了然。
void PianoRollComponent::UpdateZoomLabel()
{
    const int x_percent = (int) std::round (_pixels_per_beat / kDefaultPixelsPerBeat * 100.0);
    const int y_percent = (int) std::round ((double) _key_height / (double) kDefaultKeyHeight
                                            * 100.0);
    _zoom_label.setText (juce::String (u8"横 ") + juce::String (x_percent)
                             + juce::String (u8"%  纵 ") + juce::String (y_percent)
                             + juce::String ("%"),
                         juce::dontSendNotification);

    // 第 134 轮：顶栏只剩「视图 ▾」按钮，倍率直接写在按钮上，点开是列表。
    _view_menu_button.setButtonText (juce::String (u8"视图 ") + juce::String (x_percent)
                                     + "/" + juce::String (y_percent)
                                     + juce::String (u8"% ▾"));
}

//==============================================================================
// 第 134 轮：顶栏「视图」列表。
//
// 为什么用列表而不是四颗按钮 + 一行倍率文字：
//   · 缩放是"偶尔调一次、但一次要调准"的操作，按钮逼着用户连点 5 下；
//   · 倍率文字占 126px 却只是回显，列表里可以把当前值放在标题上；
//   · 预设倍率（100/200/400%）用按钮得重复点，列表一步到位。
//==============================================================================
void PianoRollComponent::ShowViewMenu()
{
    const int x_percent = (int) std::round (_pixels_per_beat / kDefaultPixelsPerBeat * 100.0);
    const int y_percent = (int) std::round ((double) _key_height / (double) kDefaultKeyHeight
                                            * 100.0);

    juce::PopupMenu menu;
    menu.addSectionHeader (juce::String (u8"当前：横 ") + juce::String (x_percent)
                           + juce::String (u8"%  纵 ") + juce::String (y_percent)
                           + juce::String ("%"));
    // 第 139 轮：横/纵 ±25% 的逐级微调已恢复成顶栏按钮，列表只留预设。
    menu.addSectionHeader (juce::String (u8"横向预设"));
    menu.addItem (20, juce::String (u8"100%（默认）"));
    menu.addItem (21, juce::String (u8"200%"));
    menu.addItem (22, juce::String (u8"400%"));
    menu.addSeparator();
    menu.addSectionHeader (juce::String (u8"纵向预设"));
    menu.addItem (30, juce::String (u8"100%（默认）"));
    menu.addItem (31, juce::String (u8"150%"));
    menu.addItem (32, juce::String (u8"200%"));
    menu.addSeparator();
    menu.addItem (40, juce::String (u8"横纵都恢复默认"));

    auto safe = juce::Component::SafePointer<PianoRollComponent> (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&_view_menu_button),
                        [safe] (int result)
    {
        auto* self = safe.getComponent();
        if (self == nullptr || result == 0)
            return;

        const double ppb = self->_pixels_per_beat;
        const int kh = self->_key_height;

        switch (result)
        {
            case 20: self->AnimateZoomTo (kDefaultPixelsPerBeat, kh); break;
            case 21: self->AnimateZoomTo (kDefaultPixelsPerBeat * 2.0, kh); break;
            case 22: self->AnimateZoomTo (kDefaultPixelsPerBeat * 4.0, kh); break;
            case 30: self->AnimateZoomTo (ppb, kDefaultKeyHeight); break;
            case 31: self->AnimateZoomTo (ppb, (int) std::round (kDefaultKeyHeight * 1.5)); break;
            case 32: self->AnimateZoomTo (ppb, kDefaultKeyHeight * 2); break;
            case 40: self->AnimateZoomTo (kDefaultPixelsPerBeat, kDefaultKeyHeight); break;
            default: break;
        }

        self->grabKeyboardFocus();   // 点完菜单立刻把键盘交还给钢琴窗（空格/方向键）
    });
}

//==============================================================================
// 第 134 轮：顶栏「工具」列表 —— 量化 / 拆分 / 切割 / 人性化 + 三个开关（带 ✓）。
//
// 这几个按钮原来常驻顶栏（5 + 2 个），加起来 400 多 px，把网格/音阶下拉挤到了
// 窗口最右边；而它们并不是"每几秒点一次"的操作。收进列表后顶栏只剩 4 项，
// 开关状态仍然一眼可见（列表里的 ✓）。
//==============================================================================
void PianoRollComponent::ShowToolsMenu()
{
    juce::PopupMenu menu;
    menu.addItem (10, juce::String (u8"量化到网格"));
    // 第 139 轮（用户："按网格拆分音符和按网格分割好像什么区别都没有，请删去一个"）：
    // 两项都调 `NoteEdit::SplitNoteAtGrid` —— 差别只有"没选中时是否作用于全部音符"。
    // 删掉「按网格拆分音符」，保留行为更完整的「按网格切割」。
    menu.addItem (12, juce::String (u8"按网格切割"));
    menu.addItem (13, juce::String (u8"人性化…"));
    menu.addSeparator();
    menu.addItem (20, juce::String (u8"切开工具（点即切）"), true,
                  _split_tool_button.getToggleState());
    menu.addItem (21, juce::String (u8"显示他轨音符"), true,
                  _ghost_notes_button.getToggleState());
    menu.addItem (22, juce::String (u8"试听整曲（听全部）"), true,
                  _audition_all_button.getToggleState());

    auto safe = juce::Component::SafePointer<PianoRollComponent> (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&_tools_menu_button),
                        [safe] (int result)
    {
        auto* self = safe.getComponent();
        if (self == nullptr || result == 0)
            return;

        switch (result)
        {
            case 10: self->ApplyQuantize(); break;
            case 12: self->ApplyCutAtGrid(); break;
            case 13: self->ShowHumanizeStrengthDialog(); break;
            case 20:
            case 21:
            case 22:
            {
                // 开关：先翻转隐藏按钮的状态，再走它自己的 onClick —— 与直接点按钮
                // 完全同一条路径（不复制一份逻辑，避免两边慢慢跑偏）。
                // 三个开关的控件类型不同（ToggleButton / TextButton），统一按 Button 处理。
                juce::Button& button = result == 20 ? self->_split_tool_button
                                       : result == 21 ? self->_ghost_notes_button
                                                      : self->_audition_all_button;
                button.setToggleState (! button.getToggleState(), juce::dontSendNotification);
                if (button.onClick)
                    button.onClick();
                break;
            }
            default: break;
        }

        self->grabKeyboardFocus();
    });
}

//==============================================================================
void PianoRollComponent::PianoKeyboardComponent::resized()
{
    // 第 15 轮：力度/声像条切换按钮已移至固定页脚 LaneComponent，
    // 键盘列不再承载任何子控件（键盘列与网格等高）。
}

void PianoRollComponent::PianoKeyboardComponent::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().panel_bg);

    const int total_keys = kTopPitch - kBottomPitch + 1;
    const int key_height = _owner._key_height;

    //==========================================================================
    // 第 134 轮（用户截图里键盘"渲染错误"）：
    // 旧实现有两处硬伤：
    //   ① 白键用 `august::ui::Theme::text` 填充 —— 浅色主题下 text 是近黑色，整排白键变黑；
    //   ② 调内填充是**不透明整块覆盖**，把黑白键糊成同一种颜色：
    //      F 大调里 B 那个白键本来该是白的，被涂成和黑键一样的深色块。
    // 现在：白/黑键用**固定键色**（不随主题变），调内只叠 30% 洗色 + 右缘 3px 亮条，
    // 黑白关系任何时候都成立；行之间补一条分隔线（浅色主题下白键不会连成一片）。
    //==========================================================================
    const bool light_theme = august::ui::Theme::IsLight();
    // theme-ok: 琴键是"实物"配色（白键恒亮、黑键恒暗），不能跟主题语义色混用
    const auto white_key_colour = light_theme ? juce::Colour (0xfff7f7f7)
                                              : juce::Colour (0xffdcdcdc);  // theme-ok
    const auto black_key_colour = light_theme ? juce::Colour (0xff2a2a2a)
                                              : juce::Colour (0xff0a0a0a);  // theme-ok

    // 白键
    for (int i = 0; i < total_keys; ++i)
    {
        const int pitch = kTopPitch - i;
        if (_owner.IsBlackKey (pitch))
            continue;
        g.setColour (white_key_colour);
        g.fillRect (0, i * key_height, getWidth(), key_height - 1);
    }

    // 黑键
    for (int i = 0; i < total_keys; ++i)
    {
        const int pitch = kTopPitch - i;
        if (! _owner.IsBlackKey (pitch))
            continue;
        g.setColour (black_key_colour);
        g.fillRect (getWidth() * 2 / 3, i * key_height, getWidth() / 3, key_height - 1);
    }

    // 调内键（第 8 轮）：不再整块覆盖，只做"洗色 + 右缘亮条"。
    for (int i = 0; i < total_keys; ++i)
    {
        const int pitch = kTopPitch - i;
        if (! _owner.IsPitchInScale (pitch))
            continue;
        g.setColour (kScaleFillColour().withAlpha (0.30f));
        g.fillRect (0, i * key_height, getWidth(), key_height - 1);
        g.setColour (kScaleFillColour());
        g.fillRect (getWidth() - 3, i * key_height, 3, key_height - 1);
    }

    // 行分隔线：浅色主题下白键与白键之间需要一条淡线，否则看不出是 128 个键。
    g.setColour (august::ui::Theme::Current().grid_line.withAlpha (0.65f));
    for (int i = 0; i <= total_keys; ++i)
        g.drawHorizontalLine (i * key_height - 1, 0.0f, (float) getWidth());

    // 音名：白键显示完整名称，黑键显示简名。
    // 第 134 轮：键色固定以后，字色也必须固定（白键永远深字、黑键永远浅字），
    // 不能再跟着主题 text 走 —— 否则浅色主题下黑键上会压一层黑字。
    g.setFont (august::ui::UiFontOptions (9.0f));
    for (int i = 0; i < total_keys; ++i)
    {
        const int pitch = kTopPitch - i;
        if (_owner.IsBlackKey (pitch))
            continue;

        const juce::String name = juce::MidiMessage::getMidiNoteName (pitch, true, true, 4);
        g.setColour (juce::Colour (0xff202020));  // theme-ok: 白键上的键名（固定深字）
        g.drawText (name,
                    juce::Rectangle<float> (3.0f, (float) (i * key_height + 1),
                                            (float) (getWidth() - 6), (float) key_height - 2),
                    juce::Justification::centredLeft);
    }

    g.setFont (august::ui::UiFontOptions (8.0f));
    for (int i = 0; i < total_keys; ++i)
    {
        const int pitch = kTopPitch - i;
        if (! _owner.IsBlackKey (pitch))
            continue;

        const juce::String name = juce::MidiMessage::getMidiNoteName (pitch, true, false, 4);
        g.setColour (juce::Colour (0xffededed));  // theme-ok: 黑键上的键名（固定浅字）
        g.drawText (name,
                    juce::Rectangle<float> ((float) (getWidth() * 2 / 3), (float) (i * key_height + 1),
                                            (float) (getWidth() / 3), (float) key_height - 2),
                    juce::Justification::centred);
    }

    // 第 14 轮：底部条形编辑区（第 15 轮已移至固定页脚 LaneComponent，
    // 此处不再绘制，键盘列与内容等高）。
}

// 第 130 轮（用户："鼠标放在钢琴窗前面的钢琴键上时也能上下滚动"）：
// 钢琴键是 _keyboard_viewport 的 viewed component，滚轮事件先落到它身上；
// 旧实现没有 mouseWheelMove，事件交回 Viewport 后因该视口关闭了滚动条、
// 内容高度又与网格共享，实际不产生位移。这里显式把滚轮转给网格视口，
// 两者通过 LinkedViewport::visibleAreaChanged 联动，纵向滚动始终同步。
void PianoRollComponent::PianoKeyboardComponent::mouseWheelMove (
    const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel)
{
    _owner._grid_viewport.mouseWheelMove (
        event.getEventRelativeTo (&_owner._grid_viewport), wheel);
}

void PianoRollComponent::PianoKeyboardComponent::mouseDown (const juce::MouseEvent& event)
{
    // 右键：网格细分菜单（P3-9；主时间线与 pattern 内钢琴窗共用）。
    if (event.mods.isPopupMenu())
    {
        juce::PopupMenu grid_menu;
        const int num_items = ProjectModel::GetNumGridDivisions();
        for (int i = 0; i < num_items; ++i)
        {
            const auto div = (GridDivision) i;
            if (! ProjectModel::IsGridDivisionVisible (div))
                continue;
            grid_menu.addItem (i + 1, ProjectModel::GetGridDivisionName (div), true,
                               _owner._grid_division == div);
        }
        auto* owner = &_owner;
        // 第 15 轮：用 SafePointer 捕获（菜单异步回调期间钢琴窗可能已被关闭，
        // 旧实现捕获裸指针会在关窗后悬垂）。
        juce::Component::SafePointer<PianoRollComponent> safe_owner (owner);
        grid_menu.showMenuAsync (juce::PopupMenu::Options(),
                                 [safe_owner] (int result)
                                 {
                                     if (safe_owner == nullptr || result <= 0)
                                         return;
                                     if (result > ProjectModel::GetNumGridDivisions())
                                         return;
                                     safe_owner->SetLocalGridDivision (
                                         (GridDivision) (result - 1));
                                 });
        return;
    }

    // 点击钢琴键预览（第 4 轮）：按下发声，松开停止。
    const int pitch = _owner.GetPitchAtY (event.position.y);
    if (_owner.OnPreviewNoteOn)
        _owner.OnPreviewNoteOn (pitch, 0.8f);
    _owner._preview_key_pitch = pitch;
}

void PianoRollComponent::PianoKeyboardComponent::mouseUp (const juce::MouseEvent&)
{
    if (_owner._preview_key_pitch >= 0)
    {
        if (_owner.OnPreviewNoteOff)
            _owner.OnPreviewNoteOff (_owner._preview_key_pitch);
        _owner._preview_key_pitch = -1;
    }
}

//==============================================================================
// 第 20 轮（用户问题 8）：音符用**渐变色**绘制，右端带圆角。
//
// 用户反馈"音符贴近时分隔不明显"：原来所有音符都是同一个平色矩形，
// 首尾相接时两块完全同色的矩形贴在一起，看不出哪里是一个音符的结束。
// 现在的画法：
//   · 垂直渐变（顶部亮、底部暗）：音符内部有层次，堆叠时更容易分辨；
//   · **右端圆角** + 右缘一条提亮竖线：明确标出"这个音符到这里就结束了"，
//     紧贴的下一个音符是直角开始，两者视觉上天然分开；
//   · 选中 = 暖色渐变 + 高亮描边；超出 pattern 循环 = 整体压暗。
//==============================================================================
// 第 94 轮（用户第 4 项）：音符绘制**彻底重写**（第 32/83/89 轮的贴图方案保留思路，
// 但形状、渐变、描边、高光全部重做，并把播放头效果做进同一个函数里）。
//
// 参考图的音符有四个特征，旧版缺了其中三个：
//   ① 四个角都是圆角（旧版只圆右端，看起来像"色块"而不是"音符"）；
//   ② 垂直方向有明暗（顶部提亮、底部压暗）—— 有厚度感；
//   ③ 1px 暗色描边 —— 在浅色/网格背景上轮廓清楚；
//   ④ 顶部一条 1px 内高光 —— 那个"塑料质感"的来源。
//
// 性能：基础层按 (颜色, 选中, 压暗, 高度, alpha 档) 缓存成一张窄贴图，
// 每音符 = 左 cap + 中段拉伸 + 右 cap 三次 drawImage（第 32 轮的结论仍然成立：
// 上千音符时逐音符建 Path/渐变会到 300ms/帧）。叠加层只在有播放头效果时才有。
//==============================================================================
// 第 96 轮（用户："音符好丑，音符外形也要回退"）：
// 音符本体**完整回退到第 93 轮**（只圆右端 / 两段垂直渐变 / 亮描边 / 右缘结束竖线），
// 第 94 轮那套"四角圆角 + 三段渐变 + 暗描边 + 顶部高光"全部作废。
// 播放头对音符的叠加效果（拖影 / 照亮 / 瞬态）保留，但裁剪形状跟着改回"只圆右端"。
void PianoRollComponent::DrawNote (juce::Graphics& g, juce::Rectangle<int> rect,
                                   const NoteDrawStyle& style)
{
    if (rect.getWidth() < 2 || rect.getHeight() < 2)
        rect = rect.withWidth (juce::jmax (2, rect.getWidth()))
                   .withHeight (juce::jmax (2, rect.getHeight()));

    const juce::Colour base = style.selected
                                  ? style.base.interpolatedWith (august::ui::Theme::Current().accent, 0.45f)
                                  : style.base;
    const float dim = style.dimmed ? 0.35f : 1.0f;
    const int tile_h = rect.getHeight();

    // 【第 32 轮·性能】音符视觉只依赖 (颜色, 选中, 压暗, 高度) —— 同一帧里
    // 上千个音符往往完全同款。旧实现每个音符都：建 ColourGradient + 建 Path +
    // fillPath + strokePath + 右缘填充 —— 2000 个音符 = 331 ms/帧（实测）。
    // 现在按上述组合**缓存一张小贴图**（含渐变/右圆角/描边/右缘提亮线，全部
    // 一次渲染），之后每音符只做 1~2 次 drawImage。
    // 渐变是垂直的：中段水平拉伸不失真；右端圆角用独立 cap 段原比例绘制。
    // 第 83 轮 B13：力度 -> 填充 alpha；量化成有限档位进缓存 key，
    // 避免连续力度值把贴图缓存打散（第 32 轮的贴图缓存必须保持命中率）。
    const float velocity = juce::jlimit (0.0f, 1.0f, style.velocity);
    const float velocity_alpha = kNoteAlphaBase + kNoteAlphaRange * velocity;
    const int vel_step = juce::jlimit (
        0, kNoteAlphaSteps, (int) std::lround (velocity_alpha * (float) kNoteAlphaSteps));
    const float baked_alpha = (float) vel_step / (float) kNoteAlphaSteps;
    const float fill_alpha = dim * baked_alpha;

    // 第 83 轮 B10：右端圆角半径 = 音符高度的 10%，cap 段宽度随之变化。
    // 第 84 轮 ⑤：比例改成 20%；半径不得超过音符高度的**一半**（再大就不再是
    // "圆角"而是半圆/越界），因此显式夹到 tile_h * 0.5。
    const float note_radius = juce::jlimit (1.0f, (float) tile_h * 0.5f,
                                            (float) tile_h * kNoteCornerRadiusRatio);
    const int cap = juce::jlimit (2, juce::jmax (2, tile_h / 2),
                                  (int) std::ceil (note_radius) + 2);

    // 第 176 轮（性能）：原 std::map<std::tuple<...>, Image> 每画一个音符就做一次
    // 5 元组字典序比较的树查找（密集片段一帧上千次）。改成紧凑 64 位键 + 哈希表：
    //   bits 32..63 = ARGB，bits 10..21 = tile_h，bits 0..4 = vel_step，bit5 = 选中，bit6 = 压暗。
    static std::unordered_map<juce::uint64, juce::Image> s_tiles;
    const juce::uint64 cache_key =
        ((juce::uint64) base.getARGB() << 32)
        | ((juce::uint64) (juce::jlimit (0, 4095, tile_h)) << 10)
        | ((juce::uint64) (vel_step & 31) << 0)
        | (style.selected ? (1ULL << 5) : 0ULL)
        | (style.dimmed ? (1ULL << 6) : 0ULL);

    auto it = s_tiles.find (cache_key);
    if (it == s_tiles.end())
    {
        const int tile_w = 6 + cap;
        juce::Image tile (juce::Image::ARGB, tile_w, tile_h, true);
        {
            juce::Graphics tg (tile);
            const auto bounds = juce::Rectangle<float> (0.0f, 0.0f,
                                                        (float) tile_w, (float) tile_h);
            const float radius = juce::jmin (note_radius, bounds.getHeight() * 0.5f,
                                             bounds.getWidth() * 0.5f);
            // 第 176 轮（UI 评审：钢琴窗音符是全应用少见的"立体"元素）：改扁平 ——
            // 纯色填充 + 1px 同色系描边，与时间线里的片段是同一套语言。
            const juce::Colour flat_fill = base.withMultipliedAlpha (fill_alpha);
            const juce::Colour flat_edge = base.darker (0.38f).withMultipliedAlpha (fill_alpha);

            // 只圆右端：左侧保持直角（音符起点与网格线严格对齐）。
            juce::Path shape;
            shape.addRoundedRectangle (bounds.getX(), bounds.getY(),
                                       bounds.getWidth(), bounds.getHeight(),
                                       // 第 89 轮（用户："圆角全部在右侧，不应该是一个右上一个左下"）：
                                       // addRoundedRectangle 的四个开关顺序是
                                       // (topLeft, topRight, bottomLeft, bottomRight) ——
                                       // 原来是 false,true,true,false（右上 + 左下），写错了。
                                       radius, radius, false, true, false, true);
            tg.setColour (flat_fill);
            tg.fillPath (shape);
            tg.setColour (flat_edge);
            tg.strokePath (shape, juce::PathStrokeType (1.0f));
            // 右缘提亮竖线（"到这里结束"的视觉标记，也一并烘进贴图）。
            // 第 83 轮 B10：右缘"结束标记"竖线上下各内缩 radius，
            // 不伸进右端圆角被切掉的区域（否则线会戳出圆角外）。
            // 第 84 轮 ⑤：半径涨到 20% 后内缩更多；剩余高度 <= 0 时干脆不画
            //（极扁的音符上，竖线没有位置可放，画出来只会戳出圆角）。
            const float end_mark_h = bounds.getHeight() - 2.0f - 2.0f * radius;
            if (end_mark_h > 0.5f)
            {
                tg.setColour (base.brighter (0.42f).withMultipliedAlpha (fill_alpha));
                tg.fillRect (bounds.getRight() - 2.0f, bounds.getY() + 1.0f + radius,
                             2.0f, end_mark_h);
            }
        }
        it = s_tiles.emplace (cache_key, std::move (tile)).first;
    }

    const juce::Image& tile = it->second;
    const int tile_w = tile.getWidth();
    const int w = rect.getWidth();
    const int x = rect.getX();
    const int y = rect.getY();

    if (w <= tile_w)
    {
        //==========================================================================
        // 第 106 轮（用户："有时还是有白线" + 截图里密集段像一片白梳子）：
        // 极窄音符（w <= tile_w，含 4px 最小宽）旧实现是直接取贴图左侧 —— 那里面
        // 烘着 **1px 亮描边 + 2px 右缘提亮竖线**。密集段落里每个音符都只有 1~4px
        // 宽，这些亮边连成一片就成了"白线梳子"，看起来像渲染故障，其实是标注
        // 线条互相叠加。
        // 现在窄音符改用**平面填充 + 暗描边**（不再有亮边）：密集处看得见的是
        // "一整片有色块"，宽音符（能看清形状的）仍保留圆角/渐变/右缘标记。
        //==========================================================================
        const auto body = base.brighter (0.18f).withMultipliedAlpha (fill_alpha);
        const juce::Rectangle<float> r ((float) x, (float) y, (float) w, (float) tile_h);
        g.setColour (body);
        g.fillRect (r);
        g.setColour (base.darker (0.45f).withMultipliedAlpha (fill_alpha * 0.9f));
        g.drawRect (r, 1.0f);
    }
    else
    {
        // 中段（可水平拉伸，垂直渐变不失真）+ 右端 cap（原比例，圆角不变形）。
        const int stretch_w = juce::jmax (1, w - cap);
        // 第 89 轮（用户："音符最右端与主体有断裂"）：中段多画 1px 与 cap 重叠。
        // 取整时 stretch_w 和 cap 的边界会落在两个像素之间，中间就出现一条缝。
        g.drawImage (tile, x, y, stretch_w + 1, tile_h, 0, 0, tile_w - cap, tile_h);
        g.drawImage (tile, x + stretch_w, y, cap, tile_h, tile_w - cap, 0, cap, tile_h);
    }

    //--------------------------------------------------------------------------
    // 叠加层（第 95 轮，按用户逐条描述重写；第 92/93/94 三版的画法全部作废）：
    //
    //   ① 刚碰到开头 → **整块**猛地变亮（遮罩），随后渐渐变回正常；
    //   ② 经过中间   → 播放头扫过的地方留下**白色拖影**：贴播放头最白、越远越淡；
    //   ③ 同时播放头**右侧一小段**被"照亮"，渐隐距离远小于拖影（44px vs 整段）；
    //   ④ 离开       → 影响不立即消失：拖影停在原地，只按时间继续变淡。
    //
    // 全部裁在音符形状内（与 r93 外形一致：只圆右端） —— 描边和垂直渐变始终清楚，不会糊成一块白玻璃。
    // 填充次数：拖影 1 次 + 照亮 1 次 + 整块 1 次（渐变填充，不逐列画）。
    //--------------------------------------------------------------------------
    // 第 97 轮：极小缩放/异常 rect 时圆角路径会退化，画出来是错乱的色块。
    const bool shape_ok = rect.getWidth() >= 2 && rect.getHeight() >= 2;
    const bool has_overlay = shape_ok && ! style.dimmed
                             && (style.trail_end_px >= 0 || style.flash > 0.004f);
    if (has_overlay)
    {
        // alpha 一律夹紧：状态表里的时间差理论上不会越界，但快速拖动 / 系统时钟
        // 回绕时不该把非法 alpha 交给 ColourGradient（会产生错误渲染）。
        const float trail_a = juce::jlimit (0.0f, 0.8f, style.trail_alpha);
        const float glow_a = juce::jlimit (0.0f, 0.5f, style.glow_alpha);
        const float flash_a = juce::jlimit (0.0f, 0.6f, style.flash);
        const int trail_x = juce::jlimit (-1000000, 1000000, style.trail_end_px);
        // 第 176 轮：高亮/拖影改用主题主文字色（深色主题是近白，浅色主题是深灰）——
        // 原来写死白色，浅色主题下音符本身是浅色，白色高亮完全看不见。
        const juce::Colour fx_highlight = august::ui::Theme::Current().text;

        juce::Path shape;
        shape.addRoundedRectangle (rect.getX() + 0.5f, rect.getY() + 0.5f,
                                   rect.getWidth() - 1.0f, rect.getHeight() - 1.0f,
                                   note_radius, note_radius, false, true, false, true);

        juce::Graphics::ScopedSaveState save (g);
        g.reduceClipRegion (shape);

        // ② 拖影：从音符起点到播放头位置；贴播放头 alpha 最高，越往左越淡。
        if (trail_a > 0.004f && trail_x > rect.getX())
        {
            const int x_begin = rect.getX();
            const int x_end = juce::jmin (rect.getRight(), trail_x);
            const int w = x_end - x_begin;
            if (w > 0)
            {
                juce::ColourGradient gr (fx_highlight.withAlpha (trail_a * 0.05f),
                                         (float) x_begin, 0.0f,
                                         fx_highlight.withAlpha (trail_a),
                                         (float) x_end, 0.0f, false);
                g.setGradientFill (gr);
                g.fillRect (x_begin, rect.getY(), w, rect.getHeight());
            }
        }

        // ③ 照亮：从播放头向右快速渐隐（"照亮的距离远小于拖影"）。
        if (glow_a > 0.004f && trail_x >= 0 && trail_x >= rect.getX())
        {
            const int gx0 = juce::jlimit (rect.getX(), rect.getRight(), trail_x);
            const int gw = juce::jmin (44, rect.getRight() - gx0);
            if (gw > 0)
            {
                juce::ColourGradient gr (fx_highlight.withAlpha (glow_a),
                                         (float) gx0, 0.0f,
                                         fx_highlight.withAlpha (0.0f),
                                         (float) (gx0 + gw), 0.0f, false);
                g.setGradientFill (gr);
                g.fillRect (gx0, rect.getY(), gw, rect.getHeight());
            }
        }

        // ① 整块变亮（触碰瞬态 / 离开余辉）。
        if (flash_a > 0.004f)
        {
            g.setColour (fx_highlight.withAlpha (flash_a));
            g.fillRect (rect);
        }
    }

    // 选中描边：只画外框（一条 drawRect，远比整圈 strokePath 便宜）。
    if (style.selected && ! style.dimmed)
    {
        g.setColour (kSelectionBorderColour());
        g.drawRect (rect.toFloat().reduced (0.5f), 2.0f);
    }
}

void PianoRollComponent::NoteGridComponent::paint (juce::Graphics& g)
{
    //==========================================================================
    // 第 84 轮（用户 15：音符上百后卡）：把"与音符无关的固定背景"缓存成一张图。
    //
    // 实测：50 个音符 = 22.2ms/帧，1000 个 = 27.9ms/帧 ——
    // 也就是说 90% 的时间花在**固定开销**上（128 行调内填充 + 音高网格 + 时间网格），
    // 音符本身只占 0.006ms/个（第 32 轮的贴图缓存是有效的）。
    // 这一层只在 尺寸/缩放/滚动/网格/拍号/调式 变化时重建。
    //==========================================================================
    const auto clip = _owner.GetClip();
    if (! clip.isValid())
    {
        august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                        august::ui::Theme::Current().canvas_bg);
        g.setColour (august::ui::Theme::Current().dim_text);
        g.drawText (juce::String (u8"片段不存在"), getLocalBounds(), juce::Justification::centred);
        return;
    }

    // 第 97 轮：每次绘制前统一重建特效状态（全部音符，不受下面视口裁剪影响）。
    _owner.UpdateNoteEffectStates ((double) juce::Time::getMillisecondCounter());

    const double clip_length = (double) clip.getProperty (kPropClipLengthBeats);
    const double grid_unit = _owner.GetLocalGridUnitBeats();
    const double px_per_beat = _owner._pixels_per_beat;
    const int key_height = _owner._key_height;
    // 第 141 轮：小节线来自曲速地图（拍号可中途变化），不再按全局拍号等距取模。
    const auto& tempo_map = _owner._model.GetTempoMap();
    const double clip_start = _owner.ClipStartInContainer();

    const int total_keys = kTopPitch - kBottomPitch + 1;

    // 【第 32 轮·性能】先算出**可视拍位范围**——网格线/音符都只画视口内的。
    // 第 103 轮修正：这里必须是**视口宽**，不是组件自身宽（组件宽 = 内容全宽，
    // 256px/拍时 = 32768 —— 它会把背景缓存撑成 32768 宽，drawImageAt 对这么宽
    // 的图合成失败（8192 正常、32768 黑屏），可见拍范围也全错）。
    const int view_x = _owner._grid_viewport.getViewPositionX();
    const int view_w = juce::jmax (1, _owner._grid_viewport.getWidth());
    const double first_visible_beat = juce::jmax (0.0, (double) view_x / px_per_beat);
    const double last_visible_beat = (double) (view_x + view_w) / px_per_beat;

    auto draw_background = [&] (juce::Graphics& g)
    {
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                        august::ui::Theme::Current().canvas_bg);

    // 调内行填充（第 7 轮；第 8 轮统一为同一浅色，根音不再单独更浅）。
    for (int i = 0; i < total_keys; ++i)
    {
        const int pitch = kTopPitch - i;
        if (! _owner.IsPitchInScale (pitch))
            continue;
        g.setColour (august::ui::Theme::Current().row_tint);
        g.fillRect (0, i * key_height, getWidth(), key_height);
    }

    // 音高网格：每个半音一条细线，C（八度）加亮。
    // 第 8 轮修复：调内行的分界线与其他行一致（不再用异常的浅蓝色线）。
    for (int i = 0; i <= total_keys; ++i)
    {
        const int pitch = kTopPitch - i;
        const float y = (float) (i * key_height);
        if (pitch % 12 == 0)
        {
            g.setColour (kOctaveLineColour());
            g.drawLine (0.0f, y, (float) getWidth(), y, 1.0f);
        }
        else
        {
            g.setColour (august::ui::Theme::Current().grid_line.darker (0.35f));
            g.drawLine (0.0f, y + 0.5f, (float) getWidth(), y + 0.5f, 1.0f);
        }
    }

    };   // draw_background（只含**不随横向滚动变化**的部分）

    //==========================================================================
    // 第 84 轮修正（用户："钢琴窗奇卡无比，尤其是横向"）：
    // 上一版把时间网格也塞进缓存，且 key 里带了 `view_x` —— 横向一滚，key 每帧变，
    // 于是每帧都重建一张 1400×820 的 ARGB 图 + 重画 128 行，越滚越卡。
    // 现在：静态层（底色/调内行/音高横线）缓存；**竖向网格线每帧现画**
    // （数量只有可见区几十条，成本远低于整图重建）。
    //==========================================================================

    // 缓存 key：只含**静态层**真正依赖的量。
    // ★ 绝不能放 `view_x`（横向滚动位置）—— 一滚就变 → 每帧重建整张图 → 横向卡死。
    // 第 89 轮（用户："横向放大缩小奇卡，比例较大时黑白渲染不出来"）：
    // 缩放必须进 key —— 否则放大后仍贴旧密度的背景图，小节线/音高行错位。
    // 滚动位置仍然**不进**（否则每帧重建，横向滚动会卡死，见第 85 轮教训）。
    //==========================================================================
    // 第 103 轮（用户"横向拉伸过大时调内颜色/网格线渲染失败"）：
    // 旧实现按**组件全宽**建缓存 —— 最大缩放时组件宽 = 128拍 × 256px = 32768，
    // 这张 32768×820 的 ARGB 图 ≈ 428MB，分配失败 → 缓存无效 → 缓存里的
    // 调内行/底色全部消失（竖向网格线是现画的所以还在，与用户现象完全一致）。
    // 修：缓存只建**视口大小**，绘制时平移到当前滚动位置 —— 横向滚动仍然
    // 不重建（key 不含 view_x/view_y），内存从 428MB 降到 ~3MB。
    //==========================================================================
    //==========================================================================
    // 第 103 轮 d（用户："横向提示调内音的黑白条被固定，不能随上下滚动跟随"）：
    // 上一版把缓存建成"**当前滚动位置**开窗"的视口图（setOrigin(-view_x,-view_y)）
    // 却把 view_y 排除在 key 之外 → 纵向一滚，同一张图被贴到新的 y 偏移上，
    // 行纹相对内容就相差 (new_y - old_y)，看着就是"钉在屏幕上不动"。
    // 现在缓存 = **整条内容高度**的横带（高 = 128 键 × 行高），x 方向内容无关
    // （调内行/音高线都是整行），所以横向滚动也不需要重建 —— 贴图位置直接用
    // 当前 view_x，y 恒为 0（内容坐标），行纹与音符永远对齐。
    // 内存：宽≈视口宽、高≈128×行高，约几 MB；行高/缩放变化时重建。
    //==========================================================================
    const int cache_w = juce::jmax (1, view_w);
    const int cache_h = juce::jmax (1, getHeight());   // 内容总高（不是视口高）

    const juce::String bg_key = juce::String (cache_w) + "x" + juce::String (cache_h)
                                + "|" + juce::String (key_height)
                                + "|" + juce::String (px_per_beat, 2)
                                + "|" + juce::String (grid_unit, 4)
                                + "|" + juce::String (_owner._scale_root)
                                + "|" + juce::String (_owner._scale_type_index);
    if (_bg_key != bg_key || ! _bg_cache.isValid()
        || _bg_cache.getWidth() != cache_w || _bg_cache.getHeight() != cache_h)
    {
        _bg_cache = juce::Image (juce::Image::ARGB, cache_w, cache_h, false);
        juce::Graphics bg_graphics (_bg_cache);
        // y 用内容坐标（从 0 开始），x 用一个固定原点：缓存里的横向内容与 x 无关。
        bg_graphics.setOrigin (0.0f, 0.0f);
        draw_background (bg_graphics);
        _bg_key = bg_key;
    }
    // 第 103 轮 d（用户："有时候播放头会产生白色竖条"）：
    // 第 96/97 轮的播放头特效走**局部 repaint**，脏区是 [view_l-4, view_r+64]，
    // 比缓存图（宽 = view_w，贴到 view_x）左右各宽出约 68px。缓存图没盖到的
    // 那两条边缘这里不铺底 → JUCE 局部重绘时保留上一帧像素 → 旧的白色拖影
    // 擦不掉，看起来就是"播放头旁边挂一条白竖线"。先给整个脏区铺一次底色，
    // 随后不透明的缓存图会原样盖回主体，正常画面零变化。
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                        august::ui::Theme::Current().canvas_bg);
    // 第 134 轮（用户截图里网格区有一片"擦不掉的竖线残影"）：
    // 缓存图的宽度是**建缓存那一刻的视口宽**，而 `drawImageAt` 只贴一张。
    // 视口变宽 / 贴图位置与视口错开时，右边会留一条没被不透明底色盖住的缝，
    // 上一帧画的竖网格线就留在那儿（每帧叠一点 → 越来越亮，位置还不规则）。
    // 现在按缓存宽度平铺到整个视口范围，任何情况下都不会留下缺口。
    for (int tile_x = view_x; tile_x < view_x + view_w; tile_x += juce::jmax (1, cache_w))
        g.drawImageAt (_bg_cache, tile_x, 0);

    //==========================================================================
    // 第 84 轮修正：竖向网格每次现画（只画可见区，几十条），不进缓存 ——
    // 缓存一旦依赖横向滚动位置，滚动时就会每帧重建整图，横向拖动直接卡死。
    //==========================================================================
    {
        const double first_sub = grid_unit > 0.0
                                     ? std::floor (first_visible_beat / grid_unit) * grid_unit
                                     : first_visible_beat;
        g.setColour (kSubGridColour());
        for (double beat = first_sub; beat < last_visible_beat; beat += grid_unit)
        {
            const int int_beat = (int) std::round (beat);
            if (std::fabs (beat - int_beat) < 0.001)
                continue;   // 整拍交给拍线
            const float x = (float) _owner.BeatToX (beat);
            g.drawLine (x, 0.0f, x, (float) getHeight(), 1.0f);
        }

        g.setColour (kBeatLineColour());
        for (int beat = (int) std::ceil (first_visible_beat);
             beat <= (int) std::ceil (last_visible_beat); ++beat)
        {
            if (beat < 0 || tempo_map.IsBarStart (clip_start + (double) beat))
                continue;
            const float x = (float) _owner.BeatToX ((double) beat);
            g.drawLine (x, 0.0f, x, (float) getHeight(), 1.0f);
        }

        // 第 89 轮（用户："让钢琴窗偶数个小节的格子显示地更白一点点"）：
        // 偶数小节用更亮的线 + 更宽，眼睛能一眼数清"第几小节"，而不用数格子。
        // 第 141 轮：小节按地图一小节一小节往前走（拍号变化处长度自动变短/变长）。
        {
            const double last_bar_beat = std::ceil (last_visible_beat);
            auto bar = tempo_map.BarAt (clip_start + first_visible_beat);
            for (int guard = 0; guard < 65536; ++guard)
            {
                const double local = bar.start - clip_start;
                if (local > last_bar_beat)
                    break;
                const float x = (float) _owner.BeatToX (local);
                if ((bar.index % 2) == 0)
                {
                    g.setColour (kBarLineColour().brighter (0.45f));   // 偶数小节：更白一点
                    g.drawLine (x, 0.0f, x, (float) getHeight(), 2.5f);
                }
                else
                {
                    g.setColour (kBarLineColour());
                    g.drawLine (x, 0.0f, x, (float) getHeight(), 2.0f);
                }
                const auto next = tempo_map.NextBar (bar);
                if (next.start <= bar.start + 1.0e-9)
                    break;
                bar = next;
            }
        }
    }

    // 第 22 轮：其它轨道的音符（幽灵层）—— 画在本片段音符**之前**，
    // 因此本片段音符永远压在幽灵之上，不会被遮挡。
    // 第 90 轮：绘制前先把"当前轨道 / 当前片段"纠正一致（见 ReconcileClipAndTrack）。
    _owner.ReconcileClipAndTrack();

    _owner.PaintGhostNotes (g);

    //==========================================================================
    // 第 90 轮（用户第三次反馈"两个以上轨道时本轨也变透明"，并给了截图）：
    // 截图里音符的实际像素反解出来 alpha 只有 0.12~0.19 —— 那是**幽灵层的透明度**，
    // 说明画面里根本没有"实色的本轨音符"，用户看到的其实是幽灵层。
    //
    // 两个不可靠点一起修掉：
    //  ① 本轨身份原来只认 `_track_id`：一旦它和 `_clip_id` 的归属不一致（切轨/切换片段/
    //     打开旧工程后 ID 变化），本轨音符会**同时**被幽灵层画一遍（淡），而主层颜色又取错轨道；
    //  ② 轨道颜色如果是深色（旧工程/用户自选），即使 alpha=1 也像"半透明"。
    // 现在：颜色按 **clip 的真实归属轨道**解析；亮度低于阈值自动提亮，保证"看得见"。
    //==========================================================================
    const auto resolve_clip_owner_track = [this]() -> juce::ValueTree
    {
        auto clip = _owner._model.GetClip (_owner._clip_id);
        if (clip.isValid())
        {
            const auto clips_parent = clip.getParent();      // Clips
            const auto owner = clips_parent.getParent();     // Track
            if (owner.isValid() && owner.hasProperty (kPropTrackColour))
                return owner;
        }
        return _owner._model.GetTrack (_owner._track_id);
    };

    const auto owner_track = resolve_clip_owner_track();
    juce::Colour note_colour = owner_track.isValid()
                                  ? juce::Colour ((juce::uint32) (int) owner_track.getProperty (kPropTrackColour))
                                  : august::ui::Theme::Current().accent;
    // 深色轨道（亮度 < 0.42）在深色背景上会被误认为"半透明"——统一提到看得见的亮度。
    if (note_colour.getPerceivedBrightness() < 0.42f)
        note_colour = note_colour.withBrightness (0.55f).withSaturation (
            juce::jmax (0.35f, note_colour.getSaturation()));
    note_colour = note_colour.withAlpha (1.0f);


    const auto notes = _owner._model.GetNotesTree (_owner._clip_id);
    if (notes.isValid())
    {
        const double loop_beats = _owner._pattern_loop_beats;
        // 正在编辑的音符 id（高亮用；提到循环外算一次）。
        const int editing_note_id = _owner._edit_state.mode != EditMode::kNone
                                        ? _owner._edit_state.note_id
                                        : -1;
        // 【第 32 轮·性能】选区查询由每音符 std::find（O(N×M)）改为一次哈希集
        // 构建 + O(1) 查询——音符多且选区大时逐帧省掉大量线性扫描。
        const std::unordered_set<int> selected_lookup (
            _owner._selected_note_ids.begin(), _owner._selected_note_ids.end());
        // 第 84 轮（用户 15）：只画**视口内**的音符。音符上百时绝大多数不在屏幕上，
        // 之前仍然逐个走 DrawNote（贴图查找 + 2 次 drawImage），白白浪费。
        const int vis_top = _owner._grid_viewport.getViewPositionY();
        const int vis_bottom = vis_top + _owner._grid_viewport.getViewHeight();
        const int vis_left = view_x;
        const int vis_right = view_x + view_w;
        for (const auto& note : notes)
        {
            const double start_beat = (double) note.getProperty (kPropNoteStartBeat);
            const double length_beats = (double) note.getProperty (kPropNoteLengthBeats);
            const int pitch = (int) note.getProperty (kPropNotePitch);

            // 第 20 轮（用户问题 8）：宽度至少 4px（细音符也点得到），
            // 高度内缩 2px（相邻音高之间自然分开）。
            const int note_id = (int) note.getProperty (kPropNoteId);
            const auto rect = juce::Rectangle<int> ((int) _owner.BeatToX (start_beat),
                                                    (int) _owner.GetYAtPitch (pitch),
                                                    juce::jmax (4, (int) (length_beats * px_per_beat)),
                                                    juce::jmax (2, key_height - 2));

            // 第 84 轮：视口外直接跳过（水平/垂直都判）。
            if (rect.getRight() < vis_left || rect.getX() > vis_right
                || rect.getBottom() < vis_top || rect.getY() > vis_bottom)
                continue;

            // 超出 pattern 循环长度的音符：忽略（不发声），变暗显示（第 7 轮）。
            const bool out_of_loop = loop_beats > 0.0 && start_beat >= loop_beats;
            const bool selected = selected_lookup.count (note_id) != 0;
            const bool editing = note_id == editing_note_id;

            // 第 20 轮（用户问题 8）：渐变色 + 右端圆角（见 DrawNote 的说明）。
            NoteDrawStyle style;
            style.base = note_colour;
            style.selected = selected || editing;
            style.dimmed = out_of_loop;
            // 第 83 轮 B13：把力度交给 DrawNote，让填充 alpha 随力度变化。
            // 第 85/95 轮的"幽灵模式强制不透明"是权宜之计 —— 真因是幽灵层污染
            // Graphics 状态（第 95 轮 ScopedSaveState 已根治）。
            // 第 99 轮（用户："音符随音量逐渐变透明的效果消失了"）：恢复力度透明。
            // 第 106 轮：逐音符力度（缺属性 = 0.8，避免画成"全透明"又听不见）。
            style.velocity = juce::jlimit (0.0f, 1.0f,
                                           (float) (double) note.getProperty (kPropNoteVelocity, 0.8));
            //==========================================================================
            // 第 97 轮：只**读**状态表（更新已移到 UpdateNoteEffectStates）。
            // 视口外的音符照样有正确状态，但这里被 continue 掉不画 —— 不会出现
            // "状态一半更新一半残留"导致的错误渲染。
            //==========================================================================
            {
                const auto eit = _owner._note_effects.find (note_id);
                if (eit != _owner._note_effects.end())
                {
                    const auto& st = eit->second;
                    const double now_ms = (double) juce::Time::getMillisecondCounter();
                    const float trail_a = 0.55f;
                    const float glow_a = 0.24f;

                    if (st.touch_ms > 0.0)
                    {
                        // 刚碰到开头：整块猛地变亮后按 200ms 指数回落。
                        // 第 103 轮 e（用户："让音符瞬间变亮的峰值变为原来的 125%"）：
                        // 峰值 0.45f → 0.5625f。上限 clamp 0.6f 仍留有余量，不会被截。
                        style.flash = 0.5625f * (float) std::exp (
                            -juce::jmax (0.0, now_ms - st.touch_ms) / 200.0);
                        style.trail_end_px = ClampEffectX (
                            _owner.BeatToX (start_beat + st.trail_beat));
                        style.trail_alpha = trail_a;
                        style.glow_alpha = glow_a;
                    }
                    else if (st.leave_ms > 0.0)
                    {
                        // 离开：拖影停在原地，按 260ms 更快衰减（第 97 轮用户第 4 项）。
                        const float fade = (float) std::exp (
                            -juce::jmax (0.0, now_ms - st.leave_ms) / 260.0);
                        style.trail_end_px = ClampEffectX (
                            _owner.BeatToX (start_beat + st.trail_beat));
                        style.trail_alpha = trail_a * fade;
                        style.flash = 0.12f * fade;
                        style.glow_alpha = glow_a * fade;
                    }
                }
            }

            DrawNote (g, rect, style);
        }
    }

    // 框选矩形
    if (_owner._marquee_state.active)
    {
        const float left = (float) _owner.BeatToX (juce::jmin (_owner._marquee_state.start_beat,
                                                               _owner._marquee_state.current_beat));
        const float right = (float) _owner.BeatToX (juce::jmax (_owner._marquee_state.start_beat,
                                                                _owner._marquee_state.current_beat));
        const float top = _owner.GetYAtPitch (juce::jmax (_owner._marquee_state.start_pitch,
                                                          _owner._marquee_state.current_pitch));
        const float bottom = _owner.GetYAtPitch (juce::jmin (_owner._marquee_state.start_pitch,
                                                             _owner._marquee_state.current_pitch))
                             + key_height;

        g.setColour (kSelectionColour());
        g.fillRect (left, top, right - left, bottom - top);
        g.setColour (kSelectionBorderColour());
        g.drawRect (left, top, right - left, bottom - top);
    }

    // 播放指针（本地：仅在钢琴窗内操作时移动）
    //
    // 第 93 轮（用户第 8 项）：按参考图加粗到 4px，并加一圈很淡的白色外光 ——
    // 参考图里橙线两侧是"发亮"的，纯 2px 实线看起来只是一根线，不像"正在扫"的光标。
    {
        const float x = (float) _owner.BeatToX (_owner._local_playhead_beats);
        // 第 94 轮（用户第 4 项）：按参考图 —— 5px 橙芯 + 两侧各 1px 白边 + 极淡外光。
        // 旧版是 4px 纯橙 + 两层很宽的白色矩形，看起来像"贴了一条半透明白胶带"。
        if (x > -12.0f && x < (float) getWidth() + 12.0f)
        {
            const float half = kPlayheadHalfWidth;      // ±6，与局部重绘带宽同源
            const auto core = august::ui::Theme::ReadableTextOn (august::ui::Theme::Current().canvas_bg);
            g.setColour (core.withAlpha (0.06f));
            g.fillRect (x - half, 0.0f, half * 2.0f, (float) getHeight());
            g.setColour (core.withAlpha (0.72f));
            g.fillRect (x - 3.5f, 0.0f, 7.0f, (float) getHeight());
            g.setColour (kPlayheadColour());
            g.fillRect (x - 2.5f, 0.0f, 5.0f, (float) getHeight());
        }
    }

    // 片段结束线
    g.setColour (august::ui::Theme::Shade (august::ui::Theme::Current().grid_line, 0.5f));
    g.drawVerticalLine ((int) _owner.BeatToX (clip_length), 0.0f, (float) getHeight());

    // pattern 循环结束线（第 7 轮：pattern 内钢琴窗；与时间线 loop 边界一致）。
    if (_owner._pattern_loop_beats > 0.0)
    {
        g.setColour (august::ui::Theme::Current().warning.withAlpha (0.7f));
        g.drawVerticalLine ((int) _owner.BeatToX (_owner._pattern_loop_beats), 0.0f,
                            (float) getHeight());
    }
}

//==============================================================================
void PianoRollComponent::NoteGridComponent::mouseDown (const juce::MouseEvent& event)
{
    if (! _owner.GetClip().isValid())
        return;

    // 右键：橡皮擦模式——删除路径上的所有音符（按下即删悬停音符，拖动沿路径删）。
    // Alt+点击：删除悬停音符。
    if (event.mods.isPopupMenu() || event.mods.isAltDown())
    {
        if (event.mods.isPopupMenu())
        {
            _owner._edit_state.mode = EditMode::kErase;
            _owner._edit_state.note_id = -1;
            EraseNoteAt (event.position);
        }
        else
        {
            const int note_id = _owner.HitTestNote (event.position);
            if (note_id >= 0)
                _owner._model.RemoveNote (_owner._clip_id, note_id);
        }
        return;
    }

    if (! event.mods.isLeftButtonDown())
        return;

    // 第 84 轮 ⑥：新手势开始，先清掉上一次的"平移视图"状态
    //（若上一次的 mouseUp 丢在窗口外，不能让下一次拖音符被误判成平移）。
    _owner._pan_view_state = PanViewState {};

    // 第 15 轮：力度/声像条已独立为固定页脚 LaneComponent，本组件不再处理它
    // （旧实现的 IsInLane 分支基于滚动内容坐标，条区在视口外时判断失效）。

    const double click_beat = _owner.XToBeat (event.position.x);
    const int click_pitch = _owner.GetPitchAtY (event.position.y);
    const int hit_note_id = _owner.HitTestNote (event.position);

    // 第 19 轮（用户问题 8）：切开工具。打开时，左键点击 = 在**点击位置**
    // （吸附到当前网格）把所有选中音符切开；点到的那个音符若没被选中，
    // 就先只切它自己（不然"点了没反应"）。
    //
    // 第 27 轮（**用户报告"音符没法左右移动了"的修复**）：切分**推迟到 mouseUp**。
    // 旧实现按下就切、然后 return —— 只要这个开关是打开的，"拖动音符"这个
    // 最常用的手势就被整条吞掉，音符完全动不了（而开关很小，误触后很难察觉）。
    // 现在：空白处照旧立刻切（那里没音符可拖）；点到音符上时只记下意图，
    // 由 mouseDrag（移动过 → 取消切分）与 mouseUp（没移动 → 执行切分）来决断。
    if (_owner._split_tool_button.getToggleState())
    {
        const double cut_beat = _owner.LocalSnapBeatToGrid (click_beat);
        std::vector<int> targets = _owner.GetSelectedNoteIds();
        if (std::find (targets.begin(), targets.end(), hit_note_id) == targets.end()
            && hit_note_id >= 0)
        {
            targets.push_back (hit_note_id);
        }

        // 空白处：保持原语义（在点击位置切开已选中的音符）。这里必须 return，
        // 否则会走到下面的"在空白处新建音符"分支 —— 切开工具下不该发生。
        if (hit_note_id < 0)
        {
            if (! targets.empty())
                _owner.SplitNotesAtBeat (targets, cut_beat);
            return;
        }

        // 命中音符：记下"待切分"，但**不 return** ——
        // 继续走下面的命中分支，这样用户接着拖动就能正常移动音符。
        _owner._edit_state.split_on_click = true;
        _owner._edit_state.split_beat = cut_beat;
        _owner._edit_state.split_targets = std::move (targets);
    }

    _owner.grabKeyboardFocus();
    _owner._model.BeginUndoTransaction ("edit notes");
    // 第 15 轮：记录本次交互的吸附偏好（Shift = 自由），供拖拽与 mouseUp 共用。
    _owner._edit_state.snap_enabled = ! event.mods.isShiftDown();

    // Ctrl+左键空白处：开始框选音符（框选操作会移动播放指针）。
    if (event.mods.isCtrlDown() && hit_note_id < 0)
    {
        _owner.SetLocalPlayhead (click_beat);
        _owner._marquee_state.active = true;
        _owner._marquee_state.start_beat = click_beat;
        _owner._marquee_state.start_pitch = click_pitch;
        _owner._marquee_state.current_beat = click_beat;
        _owner._marquee_state.current_pitch = click_pitch;
        return;
    }

    // 编辑已有音符（移动/改长/新建）：不移动播放指针——编辑操作不应影响播放位置
    // （#2：新建不跳指针；本轮修复：移动/拖动音符也不跳指针）。

    if (hit_note_id >= 0)
    {
        const auto note = _owner._model.GetNote (hit_note_id);
        if (! note.isValid())
            return;

        const double note_start = (double) note.getProperty (kPropNoteStartBeat);
        const double note_length = (double) note.getProperty (kPropNoteLengthBeats);
        const int note_pitch = (int) note.getProperty (kPropNotePitch);

        // 第 124 轮（用户："多选统一用 ctrl"）：Ctrl+点音符 = 切换加入/移出；
        // 普通点击已选中的音符保留整组选区，否则只选这一个。
        const auto sel_pos = std::find (_owner._selected_note_ids.begin(),
                                        _owner._selected_note_ids.end(), hit_note_id);
        const bool was_selected = sel_pos != _owner._selected_note_ids.end();
        if (event.mods.isCtrlDown() || event.mods.isCommandDown())
        {
            if (was_selected)
                _owner._selected_note_ids.erase (sel_pos);
            else
                _owner._selected_note_ids.push_back (hit_note_id);
        }
        else if (! was_selected)
        {
            _owner._selected_note_ids.clear();
            _owner._selected_note_ids.push_back (hit_note_id);
        }

        _owner._edit_state.note_id = hit_note_id;
        _owner._edit_state.created_by_drag = false;   // 拖已有音符不换音高
        _owner._edit_state.note_original_start = note_start;
        _owner._edit_state.note_original_length = note_length;
        _owner._edit_state.note_original_pitch = note_pitch;

        // 第 20 轮（用户问题 4）：本次拖拽要**同步移动底部对应条**。
        // 只对"拖拽目标本身被选中"的情况生效（否则拖一个未选中的音符会连带
        // 改掉别的音符的力度/声像——那属于误伤）。
        const double note_velocity = (double) note.getProperty (kPropNoteVelocity, 0.8);
        const double note_pan = (double) note.getProperty (kPropNotePan, 0.0);
        // 第 84 轮 ②：初值必须按**当前 lane 模式**取，而且这里也顺手暴露了
        // "表情 lane 立即生效"的第二个真因 —— 旧实现只区分力度/声像，
        // 于是表情模式下按住音符一拖，会把 `pan * 0.5 + 0.5` 写进 expression，
        // 表情值被声像值改写（看起来就是"改表情没效果 / 表情乱跳"）。
        const double note_expression =
            juce::jlimit (0.0, 1.0, (double) note.getProperty (kPropNoteExpression, 1.0));
        _owner._edit_state.drag_links_lane = was_selected;
        _owner._edit_state.drag_lane_value =
            _owner._lane_mode == LaneMode::kVelocity
                ? (float) juce::jlimit (0.0, 1.0, note_velocity)
                : (_owner._lane_mode == LaneMode::kPan
                       ? (float) juce::jlimit (0.0, 1.0, note_pan * 0.5 + 0.5)
                       : (float) note_expression);

        // 右缘：改长度；否则移动。
        // 第 116 轮（用户："音符拉长的判定区大一点"）：原来固定 6px，短音符
        //（一格 = 十几像素）几乎点不中。现在取音符宽度的 35%，夹在 4..10px：
        // 长音符有 10px 好点，短音符也不会整条都变成"拉伸区"（那样就拖不动了）。
        const float note_px = juce::jmax (0.0f,
                                          (float) _owner.BeatToX (note_start + note_length)
                                              - (float) _owner.BeatToX (note_start));
        const float edge_zone = juce::jlimit (4.0f, 10.0f, note_px * 0.35f);
        const float edge_x = (float) _owner.BeatToX (note_start + note_length);
        if (event.position.x >= edge_x - edge_zone)
        {
            _owner._edit_state.mode = EditMode::kResize;
            _owner._edit_state.drag_offset_beats = _owner.XToBeat (event.position.x)
                                                   - (note_start + note_length);
        }
        else
        {
            _owner._edit_state.mode = EditMode::kMove;
            _owner._edit_state.drag_offset_beats = click_beat - note_start;
            _owner._edit_state.drag_offset_pitch = click_pitch - note_pitch;
        }

        // 群组模式：收集所有选中音符的原始数据。
        _owner._edit_state.group_drag = was_selected && _owner._selected_note_ids.size() > 1;
        if (_owner._edit_state.group_drag)
        {
            _owner._edit_state.group_notes.clear();
            for (const int selected_id : _owner._selected_note_ids)
            {
                const auto selected_note = _owner._model.GetNote (selected_id);
                if (selected_note.isValid())
                {
                    _owner._edit_state.group_notes.emplace_back (
                        selected_id,
                        (int) selected_note.getProperty (kPropNotePitch),
                        (double) selected_note.getProperty (kPropNoteStartBeat),
                        (double) selected_note.getProperty (kPropNoteLengthBeats),
                        // 第 20 轮（用户问题 4）：力度/声像一起收集——
                        // 移动音符时底部条要跟着动（见 mouseDrag 的 kMove）。
                        (double) selected_note.getProperty (kPropNoteVelocity, 0.8),
                        (double) selected_note.getProperty (kPropNotePan, 0.0));
                }
            }
        }
    }
    else
    {
        //==========================================================================
        // 第 85 轮修正（用户："钢琴窗不能正常放置音符了，变成了拖动"）：
        // 第 84 轮把"空白处拖动"改成了平移视图 —— 那是**节点图**的需求
        //（用户说的"流程图"），钢琴窗不该这样。现在恢复钢琴窗的老手感：
        //   · 按下空白处 = 立刻放一个音符（一个网格单元长）；
        //   · 继续拖动 = 拉长这个音符（走 kResize 分支，与拖右缘同一条代码）；
        //   · 平移视图改用**中键拖动**（见 mouseDrag 的 kPan 分支）。
        //==========================================================================
        _owner._selected_note_ids.clear();
        _owner._edit_state.mode = EditMode::kNone;
        _owner._edit_state.snap_enabled = ! event.mods.isShiftDown();

        //==========================================================================
        // 第 85 轮（用户 6）：开着"看其他轨道"时，点幽灵音符 = 跳到那条轨道那个片段，
        // 并把播放头停在这个音符上（切换后立刻听到的是这里，省掉重新找位置）。
        //==========================================================================
        {
            int ghost_track = 0;
            int ghost_clip = 0;
            double ghost_beat = 0.0;
            if (_owner.HitTestGhostNote (event.position, ghost_track, ghost_clip, ghost_beat))
            {
                _owner._model.SetPlayheadBeats (juce::jmax (0.0, ghost_beat));
                if (_owner.OnRequestOpenClip)
                    _owner.OnRequestOpenClip (ghost_track, ghost_clip);
                return;
            }
        }

        if (event.mods.isMiddleButtonDown())
        {
            // 中键：平移视图（不建音符）。
            _owner._pan_view_state.active = true;
            _owner._pan_view_state.panning = true;
            _owner._pan_view_state.press_position = event.position;
            _owner._pan_view_state.press_snap_enabled = false;
            _owner._pan_view_state.view_x_at_press = _owner._grid_viewport.getViewPositionX();
            _owner._pan_view_state.view_y_at_press = _owner._grid_viewport.getViewPositionY();
            _owner._note_grid.repaint();
            return;
        }

        // 左键：放音符 + 进入"拉长度"状态。
        const int new_note_id = _owner.CreateNoteAt (event.position,
                                                     ! event.mods.isShiftDown());
        if (new_note_id > 0)
        {
            const auto new_note = _owner._model.GetNote (new_note_id);
            if (new_note.isValid())
            {
                const double n_start = (double) new_note.getProperty (kPropNoteStartBeat);
                const double n_length = (double) new_note.getProperty (kPropNoteLengthBeats);
                _owner._edit_state.mode = EditMode::kResize;
                _owner._edit_state.created_by_drag = true;
                _owner._edit_state.note_id = new_note_id;
                _owner._edit_state.note_original_start = n_start;
                _owner._edit_state.note_original_length = n_length;
                _owner._edit_state.note_original_pitch = (int) new_note.getProperty (kPropNotePitch);
                _owner._edit_state.drag_offset_beats = _owner.XToBeat (event.position.x)
                                                       - (n_start + n_length);
            }
        }

        // 按下就开始试听（松开时收掉）。
        if (_owner.OnPreviewNoteOn)
        {
            const auto pv = _owner._model.GetNote (hit_note_id);
            const float vel = pv.isValid()
                ? (float) (double) pv.getProperty (kPropNoteVelocity, 0.8) : 0.8f;
            _owner.OnPreviewNoteOn (click_pitch, vel);
        }
        _owner._edit_state.preview_pitch = click_pitch;
    }

    _owner._note_grid.repaint();
}

//==============================================================================
// 第 84 轮 ⑥：空白处"单击"建音符（从 mouseUp 调用，拖动则走平移）。
// 逻辑与原 mouseDown 的空白分支一致：起点吸附网格、长度 = 一个网格单元。
// 试听在 mouseDown 按下时就已开始，由调用方（mouseUp）负责收掉。
//==============================================================================
// 第 87 轮：原地切换片段（不重建窗口）。
// 只重置"与片段绑定"的状态（选区/编辑态/框选/试听），**保留**缩放、网格、lane 模式、
// 滚动位置 —— 这正是用户要的"无缝"。
//==============================================================================
void PianoRollComponent::SetCurrentClip (int track_id, int clip_id, double pattern_loop_beats)
{
    // 第 131 轮：换片段后候选集合要重算（交集随时间区间变化）。
    if (track_id == _track_id && clip_id == _clip_id)
        return;

    // 收掉正在试听的音（旧片段的音符不能继续响）。
    if (_edit_state.preview_pitch >= 0 && OnPreviewNoteOff)
        OnPreviewNoteOff (_edit_state.preview_pitch);
    EndMoveAudition();   // 第 155 轮：拖动试听的多音集合（EditState{} 会丢掉发声记录）
    _edit_state = EditState {};
    _selected_note_ids.clear();
    _marquee_state.active = false;

    _track_id = track_id;
    _clip_id = clip_id;
    _pattern_loop_beats = juce::jmax (0.0, pattern_loop_beats);
    _auto_lane_user_edited = false;
    _auto_lane_visible.clear();
    RefreshAutomationLaneCandidates();
    _local_playhead_beats = 0.0;

    const auto track = _model.GetTrack (_track_id);
    _title_label.setText (juce::String (u8"钢琴窗 — ")
                              + (track.isValid() ? track.getProperty (juce::Identifier ("name")).toString()
                                                 : juce::String (u8"未知轨道")),
                          juce::dontSendNotification);
    if (! track.isValid())
        _title_label.setText (juce::String (u8"钢琴窗 — 未知轨道"), juce::dontSendNotification);

    _note_grid.repaint();
    _lane.repaint();
    _ruler.repaint();
    _seek_bar.repaint();
    _keyboard.repaint();
}

int PianoRollComponent::CreateNoteAt (juce::Point<float> position, bool snap_enabled)
{
    if (! GetClip().isValid())
        return -1;

    const double click_beat = XToBeat (position.x);
    const int pitch = GetPitchAtY (position.y);

    double snapped_start = LocalSnapBeatToGrid (click_beat);
    // pattern 内钢琴窗：音符起点限制在循环长度内（超出部分忽略，第 7 轮）。
    if (_pattern_loop_beats > 0.0)
        snapped_start = juce::jmin (snapped_start,
                                    juce::jmax (0.0, _pattern_loop_beats - kMinNoteBeats));

    // 第 15 轮（用户问题 3）：最小长度 = 一个网格单元（与最细网格一致）。
    const double grid_unit = GetLocalGridUnitBeats();
    const double initial_length = juce::jmax (kMinNoteBeats, grid_unit);

    _model.BeginUndoTransaction ("add note");
    const int note_id = _model.AddNote (_clip_id, pitch, snapped_start, initial_length, 0.8);
    if (note_id <= 0)
        return -1;

    _edit_state.note_id = note_id;
    _edit_state.note_original_start = snapped_start;
    _edit_state.note_original_length = initial_length;
    _edit_state.snap_enabled = snap_enabled;
    _edit_state.did_drag = false;
    _edit_state.drag_origin = position;
    // 没有后续拖拽：保持 kNone（kCreate 只服务"按下去再拖尾部"那条路径）。
    _edit_state.mode = EditMode::kNone;
    _note_grid.repaint();
    return note_id;
}

void PianoRollComponent::NoteGridComponent::mouseDrag (const juce::MouseEvent& event)
{
    // 第 27 轮（"音符没法左右移动了"的修复，见 mouseDown 里的说明）：
    // 切开工具的"待切分"状态一旦遇到真实移动就作废 —— 用户在拖，那就是想移动音符。
    // 阈值 4px 与 kCreate 分支的"单击/拖拽"判据保持一致（手抖不算拖）。
    if (_owner._edit_state.split_on_click && event.getDistanceFromDragStart() > 4.0f)
        _owner._edit_state.split_on_click = false;

    //==========================================================================
    // 第 84 轮 ⑥：空白处拖动 = 平移视图（水平/垂直滚动）。
    //
    // 用**屏幕坐标**算位移：视口一滚动，NoteGridComponent 自己在窗口里就跟着移动，
    // 用它内部的坐标算增量会变成"滚一下→内容跟着鼠标跑→再滚一下"的正反馈。
    // 屏幕坐标与滚动无关，位移才是用户真正拖了多少。
    //==========================================================================
    if (_owner._pan_view_state.active)
    {
        const juce::Point<int> delta = event.getScreenPosition()
                                       - event.getMouseDownScreenPosition();
        if (! _owner._pan_view_state.panning)
        {
            if (delta.getDistanceFromOrigin() <= 4.0f)
                return;   // 仍在"单击"阈值内：视图不动，等 mouseUp 决定是否建音符
            _owner._pan_view_state.panning = true;
            setMouseCursor (juce::MouseCursor::DraggingHandCursor);
            // 进入平移就不是"放音符"了：立刻收掉按下时开始的试听。
            if (_owner._edit_state.preview_pitch >= 0)
            {
                if (_owner.OnPreviewNoteOff)
                    _owner.OnPreviewNoteOff (_owner._edit_state.preview_pitch);
                _owner._edit_state.preview_pitch = -1;
            }
        }

        auto& viewport = _owner._grid_viewport;
        const int max_x = juce::jmax (0, getWidth() - viewport.getWidth());
        const int max_y = juce::jmax (0, getHeight() - viewport.getHeight());
        const int new_x = juce::jlimit (0, max_x,
                                        _owner._pan_view_state.view_x_at_press - delta.x);
        const int new_y = juce::jlimit (0, max_y,
                                        _owner._pan_view_state.view_y_at_press - delta.y);
        viewport.setViewPosition (new_x, new_y);
        _owner._keyboard_viewport.SyncFrom (new_y);
        _owner.RefreshLaneForScroll();
        return;
    }

    if (_owner._marquee_state.active)
    {
        _owner._marquee_state.current_beat = _owner.XToBeat (event.position.x);
        _owner._marquee_state.current_pitch = _owner.GetPitchAtY (event.position.y);
        _owner._note_grid.repaint();
        return;
    }

    // 橡皮擦：右键拖动删除路径上的所有音符。
    if (_owner._edit_state.mode == EditMode::kErase)
    {
        EraseNoteAt (event.position);
        return;
    }

    if (_owner._edit_state.mode == EditMode::kNone)
    {
        return;
    }

    // 拖拽中音符可能被撤销/删除：失效即中止（防崩溃）。
    if (! _owner._model.GetNote (_owner._edit_state.note_id).isValid())
    {
        if (_owner._edit_state.preview_pitch >= 0)
        {
            if (_owner.OnPreviewNoteOff)
                _owner.OnPreviewNoteOff (_owner._edit_state.preview_pitch);
            _owner._edit_state.preview_pitch = -1;
        }
        _owner._edit_state.mode = EditMode::kNone;
        _owner._edit_state.group_drag = false;
        _owner._edit_state.group_notes.clear();
        _owner.EndMoveAudition();   // 第 155 轮：中止手势时拖动试听也要收掉
        _owner._note_grid.repaint();
        return;
    }

    const double beat = _owner.XToBeat (event.position.x);
    // 吸附偏好来自 mouseDown（Shift = 自由），拖拽途中按下/松开 Shift 也实时跟随。
    const bool snap_enabled = ! event.mods.isShiftDown();
    _owner._edit_state.snap_enabled = snap_enabled;

    // 第 15 轮（用户问题 5）：拖拽到视口上下边缘 24px 内自动垂直滚动，
    // 否则全音域下无法把音符移到当前可见音域之外（C1/C8 需要滚动才能到达）。
    //
    // 第 174 轮（测评 §6.5）：旧实现只要指针落在可见区上下 24px 内就滚 ——
    // 用户只是横着拖长和弦、手落到边界附近，画面就自己滚走；而滚屏会让指针下的
    // 内容音高跟着变，松手时音符落到完全不同的音上。
    // 现在改成：指针仍在可见音域内时**绝不**自动滚屏；只有指针真的拖出可见音域
    // 之外（上/下）才滚，拖到视口外仍能到达 C1/C8。
    {
        const int view_h = _owner._grid_viewport.getHeight();
        if (view_h > 0 && _owner._note_grid.getHeight() > view_h)
        {
            const int scroll_y = _owner._grid_viewport.getViewPositionY();
            const bool above = event.position.y < (float) scroll_y;
            const bool below = event.position.y > (float) (scroll_y + view_h);
            if (above || below)
            {
                const int max_y = juce::jmax (0, _owner._note_grid.getHeight() - view_h);
                const int step = 12;
                const int new_y = above ? juce::jmax (0, scroll_y - step)
                                        : juce::jmin (max_y, scroll_y + step);
                if (new_y != scroll_y)
                {
                    _owner._grid_viewport.setViewPosition (_owner._grid_viewport.getViewPositionX(),
                                                           new_y);
                    _owner._keyboard_viewport.SyncFrom (new_y);
                }
            }
        }
    }

    switch (_owner._edit_state.mode)
    {
        case EditMode::kCreate:
        {
            // 第 84 轮 ⑥：空白处拖动已改为平移视图，音符在 mouseUp 里一次性
            // 建好（CreateNoteAt 结束时立刻回到 kNone），因此本分支不再被
            // 拖动路径触发；保留它是为了让"建音符 + 拖尾部改长度"这条能力
            // 仍有一个完整入口（将来若加修饰键恢复，逻辑不必重写）。
            // 第 17 轮（用户问题 9）：单击（未真正移动光标）不得改写音符。
            // 用 4px 阈值区分"单击"与"拖拽"，避免手抖把刚放下的音符改掉。
            // 第 20 轮（用户问题 9）：阈值从 3px 提到 4px，并且**只有超过阈值
            // 才允许改写音符头/长度**——旧实现下"放置后鼠标稍微一动"就会走进
            // 下面的重算分支，音符头于是被往前挪一小段时值。
            if (! _owner._edit_state.did_drag)
            {
                const auto delta = event.position - _owner._edit_state.drag_origin;
                if (delta.getDistanceFromOrigin() < 4.0f)
                    return;   // 仍视作单击：保持 mouseDown 里吸附好的起点与长度
                _owner._edit_state.did_drag = true;
            }

            // 音符尾部对齐网格（按住 Shift 自由）。
            const double end_beat = snap_enabled ? _owner.LocalSnapBeatToGrid (beat) : beat;
            // 第 20 轮（用户问题 9）：**音符头固定不动**。
            //
            // 旧实现把"起点"也按落点重算（length < 最小长度时甚至反过来改起点），
            // 于是放置音符后只要鼠标动一下，音符头就会往前挪一小段时值 ——
            // 用户看到的就是"音符头错误的向前移了一小段"。现在语义收紧为：
            //   按下时的吸附起点 = 这个音符的起点（除非用户显式拖到起点左边）；
            //   拖拽只决定尾部。
            double start = _owner._edit_state.note_original_start;
            double length = end_beat - start;
            if (length < kMinNoteBeats)
            {
                // 鼠标拖到了起点左边：这时才允许把起点跟着往左挪（尾随鼠标），
                // 但**只允许在按下点的左侧**——不会"向前"（右侧）漂移。
                const double raw_start = juce::jmin (start,
                                                     snap_enabled
                                                         ? _owner.LocalSnapBeatToGrid (beat)
                                                         : beat);
                start = juce::jmax (0.0, raw_start);
                length = juce::jmax (kMinNoteBeats, end_beat - start);
                _owner._model.SetNoteStartBeat (_owner._clip_id, _owner._edit_state.note_id,
                                                start);
                _owner._edit_state.note_original_start = start;
            }

            // 第 17 轮（用户问题 9 的"真正影响时值"部分）：模型层把长度下限钳在
            // 0.25 拍（十六分音符），网格比它更细时（1/32、1/64）鼠标拖出的
            // 短音符会被 Model 抬高到 0.25 —— 看起来就是"放置后长度自己变了"。
            // 这里以**当前网格单元**为下限，与模型同值或更细，保证所见即所得。
            const double min_length = juce::jmin (kMinNoteBeats,
                                                  juce::jmax (1.0e-4,
                                                              _owner.GetLocalGridUnitBeats()));
            length = juce::jmax (min_length, length);

            _owner._model.SetNoteLengthBeats (_owner._clip_id, _owner._edit_state.note_id, length);
            _owner._edit_state.note_original_length = length;

            // 音高跟随鼠标 Y 轴实时变化 + MIDI 试听反馈（P3-7）。
            const int new_pitch = _owner.GetPitchAtY (event.position.y);
            if (new_pitch != _owner._edit_state.preview_pitch)
            {
                if (_owner.OnPreviewNoteOff && _owner._edit_state.preview_pitch >= 0)
                    _owner.OnPreviewNoteOff (_owner._edit_state.preview_pitch);
                _owner._edit_state.preview_pitch = new_pitch;
                if (_owner.OnPreviewNoteOn)
                {
                    const auto pv = _owner._model.GetNote (_owner._edit_state.note_id);
                    const float vel = pv.isValid()
                        ? (float) (double) pv.getProperty (kPropNoteVelocity, 0.8) : 0.8f;
                    _owner.OnPreviewNoteOn (new_pitch, vel);
                }
                _owner._model.SetNotePitch (_owner._clip_id, _owner._edit_state.note_id, new_pitch);
            }
            break;
        }
        case EditMode::kMove:
        {
            // 整体位移 = 光标位移（相对按下时的音符头）。
            const double raw_click_start = beat - _owner._edit_state.drag_offset_beats;
            const double delta_beats = raw_click_start - _owner._edit_state.note_original_start;
            const int delta_pitch = juce::jlimit (-127, 127,
                                                  _owner.GetPitchAtY (event.position.y)
                                                      - _owner._edit_state.drag_offset_pitch
                                                      - _owner._edit_state.note_original_pitch);

            // 第 155 轮（用户："移动音符也要有试听"）：超过 4px 才算真的在拖，
            // 单击不改音高也就不该发声（JUCE 在"按下-松开未移动"时也会派发一次
            // mouseDrag）。判定与 kResize 分支同款，复用同一个 did_drag 标志。
            if (! _owner._edit_state.did_drag)
            {
                const auto drag_delta = event.position - _owner._edit_state.drag_origin;
                if (drag_delta.getDistanceFromOrigin() >= 4.0f)
                    _owner._edit_state.did_drag = true;
            }
            if (_owner._edit_state.did_drag)
                _owner.UpdateMoveAudition (delta_pitch);

            if (_owner._edit_state.group_drag)
            {
                // 群组移动：吸附量化整体位移（保持音符相对间距，不逐个吸附导致错位）。
                //
                // 第 28 轮（用户报告"**框选的多个音符无法左右移动**"）：这里原先写的是
                //     LocalSnapBeatToGrid (delta_beats)
                // 但那个函数是给**绝对拍位**用的（`jmax(0, floor(x/unit)*unit)`）。
                // 拿它吸附"位移量"有两个致命后果：
                //   · 向左的位移是**负数** → 被 `jmax(0, …)` 夹成 0 → **完全不能左移**；
                //   · 不足一个网格单位的位移 → `floor` 成 0 → 看起来"拖不动"。
                // 于是框选一堆音符之后只能原地不动（或只能往右跳整格）。
                //
                // 正确做法：把位移量吸附到"**围绕 0 的最近网格倍数**"（round 保留正负），
                // 再整体夹紧一次，保证没有音符被推到 0 之前（否则相对间距会被破坏）。
                // 第 45 轮（用户报告"框选多个音符移动**有时会偏离网格**"）：
                // 旧实现量化的是**位移量** `delta_beats`，结果 = 锚点原位置 + 网格倍数。
                // 锚点本来在网格上时没问题；但它一旦**不在网格上**（录制/humanize/导入 MIDI/
                // 上一次拖动留下的微小误差），量化位移只会把这个偏差**原样保留** ——
                // 拖多少次都回不到网格上，甚至每次再叠一点，表现就是"有时偏了"。
                //
                // 正确做法（主流 DAW）：量化**锚点音符的落点**，再由落点反推位移。
                //   · 被抓住的那个音符一定落在网格上；
                //   · 其余音符只跟随同一个位移 ⇒ **相对间距不变**（和弦/微差不会被抹平）。
                double snapped_delta = delta_beats;
                if (snap_enabled)
                {
                    const double anchor_raw = _owner._edit_state.note_original_start + delta_beats;
                    const double anchor_snapped = _owner.LocalSnapBeatToGrid (anchor_raw);
                    // 落点被夹到 0 之后（左侧）也要一致：先用落点算位移，再做整组夹紧。
                    snapped_delta = anchor_snapped - _owner._edit_state.note_original_start;
                }
                if (! _owner._edit_state.group_notes.empty())
                {
                    double min_start = 1.0e30;
                    for (const auto& entry : _owner._edit_state.group_notes)
                        min_start = juce::jmin (min_start, std::get<2> (entry));
                    if (min_start + snapped_delta < 0.0)
                        snapped_delta = -min_start;   // 整组贴到 0，保持间距
                }
                // 第 46 轮（性能）：位移**没变**就整个跳过（网格内拖动时绝大多数事件都命中）。
                if (_owner._edit_state.group_move_applied
                    && snapped_delta == _owner._edit_state.group_move_delta_beats
                    && delta_pitch == _owner._edit_state.group_move_delta_pitch)
                {
                    _owner._lane.repaint();
                    break;
                }
                _owner._edit_state.group_move_applied = true;
                _owner._edit_state.group_move_delta_beats = snapped_delta;
                _owner._edit_state.group_move_delta_pitch = delta_pitch;
                for (const auto& entry : _owner._edit_state.group_notes)
                {
                    const int g_id = std::get<0> (entry);
                    const int g_pitch = std::get<1> (entry);
                    const double g_start = std::get<2> (entry);
                    // 第 20 轮（用户问题 4）：群组移动逐个保留自己的力度/声像
                    // （不统一改成拖拽目标的值——那会破坏整组的相对动态）。
                    const double g_velocity = std::get<4> (entry);
                    const double g_pan = std::get<5> (entry);

                    const double new_start = g_start + snapped_delta;
                    _owner._model.SetNoteStartBeat (_owner._clip_id, g_id, new_start);
                    _owner._model.SetNotePitch (_owner._clip_id, g_id,
                                                juce::jlimit (kBottomPitch, kTopPitch,
                                                              g_pitch + delta_pitch));
                    _owner._model.SetNoteVelocity (_owner._clip_id, g_id, g_velocity);
                    _owner._model.SetNotePan (_owner._clip_id, g_id, g_pan);
                }
            }
            else
            {
                const double raw_start = beat - _owner._edit_state.drag_offset_beats;
                const double new_start = snap_enabled ? _owner.LocalSnapBeatToGrid (raw_start) : raw_start;
                _owner._model.SetNoteStartBeat (_owner._clip_id, _owner._edit_state.note_id, new_start);
                _owner._model.SetNotePitch (_owner._clip_id, _owner._edit_state.note_id,
                                            juce::jlimit (kBottomPitch, kTopPitch,
                                                          _owner.GetPitchAtY (event.position.y)
                                                              - _owner._edit_state.drag_offset_pitch));
                // 第 20 轮（用户问题 4）：移动音符时**同步移动**该音符在底部
                // 力度/声像条上的条与手柄——手柄位置本来就跟着起点走，
                // 这里显式把"值"按手势高度写回去，于是"移动音符"这件事
                // 在两类视图里是同一个手势。
                if (_owner._edit_state.drag_links_lane)
                    _owner.SyncLaneValueForNote (_owner._edit_state.note_id,
                                                 (double) _owner._edit_state.drag_lane_value);
            }
            _owner._lane.repaint();
            break;
        }
        case EditMode::kResize:
        {
            // 尾部位移 = 光标位移（相对按下时的音符尾）。
            const double raw_end = beat - _owner._edit_state.drag_offset_beats;
            const double delta_beats = raw_end - (_owner._edit_state.note_original_start
                                                  + _owner._edit_state.note_original_length);

            if (_owner._edit_state.group_drag)
            {
                // 第 46 轮（性能）：位移没变就不用逐个重算/重写（同 kMove 的说明）。
                if (_owner._edit_state.group_resize_applied
                    && delta_beats == _owner._edit_state.group_resize_delta_beats)
                {
                    _owner._lane.repaint();
                    break;
                }
                _owner._edit_state.group_resize_applied = true;
                _owner._edit_state.group_resize_delta_beats = delta_beats;
                for (const auto& entry : _owner._edit_state.group_notes)
                {
                    const int g_id = std::get<0> (entry);
                    const double g_start = std::get<2> (entry);
                    const double g_length = std::get<3> (entry);

                    double length = juce::jmax (kMinNoteBeats, g_length + delta_beats);
                    if (snap_enabled)
                    {
                        // 尾部对齐网格。
                        length = juce::jmax (kMinNoteBeats,
                                             _owner.LocalSnapBeatToGrid (g_start + length) - g_start);
                    }
                    _owner._model.SetNoteLengthBeats (_owner._clip_id, g_id, length);
                }
            }
            else
            {
                //==========================================================================
                // 第 92 轮（用户："放置音符时鼠标移动到起点前面要把音符起点前移"）。
                //
                // 旧实现只按"尾部位移"改长度：光标越过起点后 raw_end < 起点，
                // 长度被夹到 kMinNoteBeats、起点却不动 —— 用户看到"音符缩成一个点，
                // 继续往左拖也没用"。现在：光标落到起点左侧时**起点跟着走**，
                // 原终点保持不动（尾部固定、向前拉长），并且起点也吸附网格。
                //==========================================================================
                if (_owner._edit_state.created_by_drag || _owner._edit_state.preview_pitch >= 0)
                {
                    const double original_end = _owner._edit_state.note_original_start
                                                + _owner._edit_state.note_original_length;
                    // 注意：`beat` 是"尾部目标拍位"（含 drag_offset 补偿），
                    // 不能拿它和起点比较 —— 必须用**鼠标真实位置**换算的拍位。
                    const double mouse_beat = _owner.XToBeat (event.position.x);
                    if (mouse_beat < _owner._edit_state.note_original_start - 0.001)
                    {
                        double new_start = juce::jmax (0.0, mouse_beat);
                        if (snap_enabled)
                            new_start = juce::jmax (0.0, _owner.LocalSnapBeatToGrid (new_start));
                        new_start = juce::jmin (new_start, original_end - kMinNoteBeats);
                        _owner._model.SetNoteStartBeat (_owner._clip_id,
                                                        _owner._edit_state.note_id, new_start);
                        _owner._model.SetNoteLengthBeats (_owner._clip_id,
                                                          _owner._edit_state.note_id,
                                                          original_end - new_start);
                        _owner._edit_state.note_original_start = new_start;
                        _owner._lane.repaint();
                        break;   // 前移手势不参与"改尾部/换音高"
                    }
                }

                double length = juce::jmax (kMinNoteBeats,
                                            raw_end - _owner._edit_state.note_original_start);
                if (snap_enabled)
                {
                    length = juce::jmax (kMinNoteBeats,
                                         _owner.LocalSnapBeatToGrid (
                                             _owner._edit_state.note_original_start + length)
                                             - _owner._edit_state.note_original_start);
                }
                _owner._model.SetNoteLengthBeats (_owner._clip_id, _owner._edit_state.note_id, length);

                // 第 87 轮（用户："放音符时上下移动鼠标能切换音高"）：
                // 只有"空白处按下新建"的手势才用纵向位移定音高；拖已有音符的右缘
                // 只改长度 —— 否则调长度时手一抖音高就变了（那是个更糟的 bug）。
                // 第 89 轮：判定"本次是空白新建手势"不用额外 bool（它会被别处
                // 的 EditState 重置吃掉），而用 preview_pitch —— 只有空白按下建音符
                // 时才 >= 0，拖已有音符的右缘一直是 -1。
                if (_owner._edit_state.created_by_drag
                    || _owner._edit_state.preview_pitch >= 0)
                {
                    const int new_pitch = _owner.GetPitchAtY (event.position.y);
                    if (new_pitch != _owner._edit_state.note_original_pitch)
                    {
                        _owner._model.SetNotePitch (_owner._clip_id, _owner._edit_state.note_id,
                                                    new_pitch);
                        _owner._edit_state.note_original_pitch = new_pitch;

                        // 第 88 轮（用户："更改音高同样更改试听的音符，你不要乱删我的功能"）：
                        // 拖动换音高时，正在试听的那个音也要跟着换 —— 先收旧音再发新音，
                        // 否则用户听到的还是按下时那个音高（"改了没反应"）。
                        if (_owner._edit_state.preview_pitch >= 0)
                        {
                            if (_owner.OnPreviewNoteOff)
                                _owner.OnPreviewNoteOff (_owner._edit_state.preview_pitch);
                            if (_owner.OnPreviewNoteOn)
                            {
                                const auto pv = _owner._model.GetNote (_owner._edit_state.note_id);
                                const float vel = pv.isValid()
                                    ? (float) (double) pv.getProperty (kPropNoteVelocity, 0.8) : 0.8f;
                                _owner.OnPreviewNoteOn (new_pitch, vel);
                            }
                            _owner._edit_state.preview_pitch = new_pitch;
                        }
                    }
                }
            }
            break;
        }
        default:
            break;
    }

    _owner._note_grid.repaint();
}

void PianoRollComponent::NoteGridComponent::mouseUp (const juce::MouseEvent& event)
{
    //==========================================================================
    // 第 89 轮（用户："放音符时上下拖要换音高"）：在**抬起时**用最终位置再定一次音高。
    // 拖动途中每帧也算（见 kResize 分支），但鼠标事件的 y 在某些缩放下取整后
    // 可能一直落在同一行，抬起时补一次最稳 —— 用户要的是"拖到哪就是哪个音"。
    //==========================================================================
    if ((_owner._edit_state.created_by_drag || _owner._edit_state.preview_pitch >= 0)
        && _owner._edit_state.mode == EditMode::kResize
        && _owner._edit_state.note_id > 0)
    {
        const int final_pitch = _owner.GetPitchAtY (event.position.y);
        if (final_pitch != _owner._edit_state.note_original_pitch)
        {
            _owner._model.SetNotePitch (_owner._clip_id, _owner._edit_state.note_id, final_pitch);
            _owner._edit_state.note_original_pitch = final_pitch;
        }
        _owner._edit_state.created_by_drag = false;
    }

    // 第 27 轮（"音符没法左右移动了"的修复）：切开工具的延迟执行。
    // 拖到这里还没被 mouseDrag 取消，说明用户确实只是"点了一下" → 执行切分。
    // 单击不该留下任何拖拽残留状态，所以这里把编辑状态一并复位。
    if (_owner._edit_state.split_on_click)
    {
        _owner._edit_state.split_on_click = false;
        const double cut_beat = _owner._edit_state.split_beat;
        const auto targets = _owner._edit_state.split_targets;
        _owner._edit_state.split_targets.clear();
        _owner._edit_state.mode = EditMode::kNone;
        _owner._edit_state.group_drag = false;
        _owner._edit_state.did_drag = false;
        _owner._edit_state.group_notes.clear();
        if (! targets.empty())
            _owner.SplitNotesAtBeat (targets, cut_beat);
        _owner._note_grid.repaint();
        return;
    }

    // 橡皮擦结束。
    if (_owner._edit_state.mode == EditMode::kErase)
    {
        _owner._edit_state.mode = EditMode::kNone;
        _owner._note_grid.repaint();
        return;
    }

    //==========================================================================
    // 第 84 轮 ⑥：空白处的鼠标手势收尾。
    //   · 拖动过（panning）→ 只是平移视图，什么都不建；
    //   · 没拖动（= 单击）→ 在按下点放一个音符（原"单击放音符"语义）。
    //==========================================================================
    if (_owner._pan_view_state.active)
    {
        const bool was_panning = _owner._pan_view_state.panning;
        const juce::Point<float> press_position = _owner._pan_view_state.press_position;
        const bool press_snap_enabled = _owner._pan_view_state.press_snap_enabled;
        _owner._pan_view_state = PanViewState {};
        setMouseCursor (juce::MouseCursor::NormalCursor);

        // 收掉按下时开始的试听（平移途中已在 mouseDrag 里收过一次）。
        if (_owner._edit_state.preview_pitch >= 0)
        {
            if (_owner.OnPreviewNoteOff)
                _owner.OnPreviewNoteOff (_owner._edit_state.preview_pitch);
            _owner._edit_state.preview_pitch = -1;
        }

        if (! was_panning)
            _owner.CreateNoteAt (press_position, press_snap_enabled);

        _owner._note_grid.repaint();
        return;
    }

    if (_owner._marquee_state.active)
    {
        // 【第 31 轮·用户要求】Ctrl+拖拽 = 对框选区域内音符的选中状态**取反**：
        // 矩形内"未选中 → 选中、已选中 → 取消"；矩形外音符保持原状。
        //
        // 旧实现是"clear + 追加矩形内音符"= 替换语义：想给现有选区**补选**或
        // **减选**几个音符，只能一次框完，否则先前的选择全部丢失 —— 能用但
        // 不流畅。改为 xor 后：选区保持到"放置新音符"（第 84 轮：单击空白处
        // 建音符，见 CreateNoteAt）或用户显式单选 / Ctrl+A / 删除为止，中途不被清空。
        //
        // 实现基于一个不变量：从 mouseDown 进入框选到 mouseUp 之间没有任何
        // 代码改动 _selected_note_ids（mouseDown 的 Ctrl 分支只置 marquee 状态，
        // mouseDrag 只更新矩形终点），因此直接以当前选区为 xor 基准，无需快照。
        const double left = juce::jmin (_owner._marquee_state.start_beat, _owner._marquee_state.current_beat);
        const double right = juce::jmax (_owner._marquee_state.start_beat, _owner._marquee_state.current_beat);
        const int top_pitch = juce::jmax (_owner._marquee_state.start_pitch, _owner._marquee_state.current_pitch);
        const int bottom_pitch = juce::jmin (_owner._marquee_state.start_pitch, _owner._marquee_state.current_pitch);

        std::vector<int> selection = _owner._selected_note_ids;
        const auto notes = _owner._model.GetNotesTree (_owner._clip_id);
        if (notes.isValid())
        {
            for (const auto& note : notes)
            {
                const double start_beat = (double) note.getProperty (kPropNoteStartBeat);
                const double length_beats = (double) note.getProperty (kPropNoteLengthBeats);
                const int pitch = (int) note.getProperty (kPropNotePitch);

                if (start_beat < right && start_beat + length_beats > left
                    && pitch <= top_pitch && pitch >= bottom_pitch)
                {
                    const int note_id = (int) note.getProperty (kPropNoteId);
                    const auto it = std::find (selection.begin(), selection.end(), note_id);
                    if (it != selection.end())
                        selection.erase (it);          // 已在选区 → 取消选中
                    else
                        selection.push_back (note_id); // 不在选区 → 选中
                }
            }
        }
        _owner._selected_note_ids = std::move (selection);

        _owner._marquee_state.active = false;
        _owner._note_grid.repaint();
        return;
    }

    if (_owner._edit_state.mode == EditMode::kNone)
        return;

    // 结束试听。
    if (_owner._edit_state.preview_pitch >= 0)
    {
        if (_owner.OnPreviewNoteOff)
            _owner.OnPreviewNoteOff (_owner._edit_state.preview_pitch);
        _owner._edit_state.preview_pitch = -1;
    }
    _owner.EndMoveAudition();   // 第 155 轮：拖动试听（含和弦）在松手时收掉

    // 移动结束时吸附起点到网格（按住 Shift 保持自由位置）。
    // 群组移动已在拖拽中按量化位移移动（保持相对间距），此处不再逐个吸附。
    // 第 15 轮：改用 mouseDown 时记录的吸附偏好——mouseUp 的 event.mods 在
    // 某些平台上已不可靠，会与拖拽中的吸附决策不一致。
    //
    // 第 17 轮（用户问题 9，根因之一）：这里曾经用 LocalSnapBeatToGrid（= floor）
    // 对**已经吸附过的**起点再吸附一次。floor 只向下取整，而拖拽期间起点是
    // 由整数倍网格位移算出来的、可能带 1e-16 级浮点尾差；floor 会把它再降一格
    // → 音符头"往前（更早）移动一部分"，且长度随之变长（真的改变时值）。
    // 改为"吸附到**最近**网格点"（round），并且只在偏差确实超过阈值时才写回，
    // 保证"拖到哪儿就是哪儿"。
    if (_owner._edit_state.mode == EditMode::kMove && _owner._edit_state.snap_enabled
        && ! _owner._edit_state.group_drag)
    {
        const int note_id = _owner._edit_state.note_id;
        const auto note = _owner._model.GetNote (note_id);
        if (note.isValid())
        {
            const double unit = _owner.GetLocalGridUnitBeats();
            const double current = (double) note.getProperty (kPropNoteStartBeat);
            if (unit > 0.0)
            {
                // round 到最近网格：已在网格上则结果不变（不再被 floor 往前推）。
                const double nearest = std::round (current / unit) * unit;
                if (std::abs (nearest - current) > 1.0e-9)
                    _owner._model.SetNoteStartBeat (_owner._clip_id, note_id,
                                                    juce::jmax (0.0, nearest));
            }
        }
    }

    _owner._edit_state.mode = EditMode::kNone;
    _owner._edit_state.group_drag = false;
    _owner._edit_state.did_drag = false;
    _owner._edit_state.group_notes.clear();
    // 第 20 轮（用户问题 4）：结束"移动同步驱动底部条"的状态。
    _owner._edit_state.drag_links_lane = false;
    _owner._note_grid.repaint();
}

//==============================================================================
void PianoRollComponent::NoteGridComponent::EraseNoteAt (juce::Point<float> position)
{
    const int note_id = _owner.HitTestNote (position);
    if (note_id >= 0)
    {
        _owner._model.RemoveNote (_owner._clip_id, note_id);
        _owner._note_grid.repaint();
    }
}

void PianoRollComponent::NoteGridComponent::mouseWheelMove (const juce::MouseEvent& event,
                                                           const juce::MouseWheelDetails& wheel)
{
    // 第 17 轮（用户问题 11）：横向与纵向缩放可分别调整。
    //   Ctrl+滚轮          = 仅横向（拍宽）
    //   Ctrl+Shift+滚轮    = 仅纵向（键高）
    //   Ctrl+Alt+滚轮      = 横纵等比（旧行为，保留）
    //   无修饰键            = 普通滚动
    if (! event.mods.isCtrlDown())
    {
        // 第 129 轮（用户："让我在绘制区也能左右滚动钢琴窗"）：
        // Shift+滚轮 = 横向滚动（Viewport 自己只做纵向），否则仍交给视口。
        if (event.mods.isShiftDown() || std::abs (wheel.deltaX) > std::abs (wheel.deltaY))
        {
            const float delta = (std::abs (wheel.deltaX) > 1.0e-6f) ? wheel.deltaX : wheel.deltaY;
            const int step = (int) std::lround (-delta * 480.0f);
            auto pos = _owner._grid_viewport.getViewPosition();
            _owner._grid_viewport.setViewPosition (juce::jmax (0, pos.x + step), pos.y);
            return;
        }
        _owner._grid_viewport.mouseWheelMove (event.getEventRelativeTo (&_owner._grid_viewport), wheel);
        return;
    }

    const double zoom_factor = wheel.deltaY > 0.0f ? 1.2 : 1.0 / 1.2;
    // Ctrl 单独 = 只横向；Ctrl+Shift = 只纵向；Ctrl+Alt = 等比。
    const bool equal_zoom = event.mods.isAltDown();
    const bool vertical_only = event.mods.isShiftDown() && ! equal_zoom;
    const bool horizontal_only = ! event.mods.isShiftDown() && ! equal_zoom;

    _owner.ZoomAt (event.position, zoom_factor,
                   horizontal_only || equal_zoom,
                   vertical_only || equal_zoom);
}

//==============================================================================
void PianoRollComponent::CopySelectedNotes()
{
    _note_clipboard.clear();
    for (const int note_id : _selected_note_ids)
    {
        const auto note = _model.GetNote (note_id);
        if (note.isValid())
        {
            _note_clipboard.emplace_back ((int) note.getProperty (kPropNotePitch),
                                          (double) note.getProperty (kPropNoteStartBeat),
                                          (double) note.getProperty (kPropNoteLengthBeats),
                                          (double) note.getProperty (kPropNoteVelocity, 0.8),
                                          (double) note.getProperty (kPropNotePan, 0.0));
        }
    }
}

void PianoRollComponent::PasteNotes()
{
    if (_note_clipboard.empty())
        return;

    // 以剪贴板最早音符起点为锚点，粘贴到本地播放指针。
    double min_start = std::get<1> (_note_clipboard[0]);
    for (const auto& entry : _note_clipboard)
        min_start = juce::jmin (min_start, std::get<1> (entry));

    //==========================================================================
    // 第 136 轮（用户："让我可以跨窗口复制粘贴剪切音符"）：
    // 剪贴板本身是 `static`（跨窗口共用），但落点用的是**本窗口的播放头**。
    // 如果这个窗口的播放头在片段范围之外（刚从别的窗口切过来、还没点标尺），
    // 音符会全落到片段外面的负拍/超长拍上 —— 看起来就是"粘贴没反应"。
    // 这里把落点夹回 [0, 片段长度]：播放头在片段内就原地粘，否则粘到片段开头。
    //==========================================================================
    const auto paste_clip = _model.GetClip (_clip_id);
    const double clip_len = paste_clip.isValid()
                                ? (double) paste_clip.getProperty (kPropClipLengthBeats, 8.0)
                                : 0.0;
    double paste_beat = _local_playhead_beats;
    if (paste_beat < 0.0 || (clip_len > 0.0 && paste_beat > clip_len))
        paste_beat = 0.0;

    _model.BeginUndoTransaction ("paste notes");
    _selected_note_ids.clear();

    for (const auto& entry : _note_clipboard)
    {
        const double start = paste_beat + (std::get<1> (entry) - min_start);
        const int note_id = _model.AddNote (_clip_id, std::get<0> (entry), start,
                                            std::get<2> (entry), std::get<3> (entry));
        if (note_id > 0)
        {
            // 第 14 轮：粘贴声像。
            _model.SetNotePan (_clip_id, note_id, std::get<4> (entry));
            _selected_note_ids.push_back (note_id);
        }
    }
}

void PianoRollComponent::DeleteSelectedNotes()
{
    if (_selected_note_ids.empty())
        return;

    _model.BeginUndoTransaction ("delete notes");
    for (const int note_id : _selected_note_ids)
        _model.RemoveNote (_clip_id, note_id);
    _selected_note_ids.clear();
}

void PianoRollComponent::CutSelectedNotes()
{
    if (_selected_note_ids.empty())
        return;

    CopySelectedNotes();
    DeleteSelectedNotes();
}

void PianoRollComponent::TransposeSelectedNotes (int semitones)
{
    if (_selected_note_ids.empty())
        return;

    _model.BeginUndoTransaction ("transpose notes");
    for (const int note_id : _selected_note_ids)
    {
        const auto note = _model.GetNote (note_id);
        if (note.isValid())
        {
            const int pitch = juce::jlimit (0, 127,
                                            (int) note.getProperty (kPropNotePitch) + semitones);
            _model.SetNotePitch (_clip_id, note_id, pitch);
        }
    }
}

bool PianoRollComponent::keyPressed (const juce::KeyPress& key)
{
    const auto modifiers = key.getModifiers();
    const int code = key.getKeyCode();

    // 空格 = 播放/暂停（第 4 轮）。
    //
    //==========================================================================
    // 第 92 轮（用户："空格和开始键试听不同步，会卡出同时播放，空格试听橙色竖线不动"）。
    //
    // 真因：空格走 `OnToggleAudition`（引擎的"片段试听"），▶ 走 `OnPlayClicked`
    //（PlayMode 播放）。两条完全独立的播放路径：
    //   · 互不知情 → 先按空格再按 ▶ = 两路同时响；
    //   · 试听那条不推进引擎播放头 → 钢琴窗橙色竖线不动（用户看到的正是这个）。
    // 现在空格与 ▶ 统一走 HandlePlayButton()，进入前先把另一条收掉。
    //==========================================================================
    if (key == juce::KeyPress::spaceKey)
    {
        // 第 175 轮：主走带/试听在响时，空格先暂停（与其它标签页一致）。
        if (august::ui::TryConsumeSpaceForPlaybackStop())
            return true;
        HandlePlayButton();
        ShowShortcutHint (juce::String (u8"播放 / 停止"));
        return true;
    }

    // 第 22 轮（用户要求）：上下键 = 在相邻轨道之间快速切换（不用关窗再开）。
    //
    // 【第 24 轮修正】这里**不能用 `isAnyModifierKeyDown()`** 当"有没有按修饰键"的
    // 判据：JUCE 把它实现成"Shift/Ctrl/Alt/Command **或 CapsLock/NumLock/ScrollLock**"，
    // 于是"↑/↓ 能不能切轨道"取决于用户的锁键状态（NumLock 默认是开的）——
    // 表现就是同样的按键在不同机器/不同时刻行为不一样，与 Ctrl+↑/↓ 的八度功能
    // 混在一起，看起来像"两个功能在抢方向键"。这里显式只认真正的修饰键。
    const bool plain_arrow = ! modifiers.isShiftDown() && ! modifiers.isCtrlDown()
                             && ! modifiers.isAltDown() && ! modifiers.isCommandDown();
    const bool ctrl_arrow = (modifiers.isCtrlDown() || modifiers.isCommandDown())
                            && ! modifiers.isShiftDown() && ! modifiers.isAltDown();

    //==========================================================================
    // 第 124 轮（用户："让我可以用上下（音高平移，ctrl+上下移动一个八度）
    // 左右（移动网格中的一格，ctrl+左右移动一个小节）移动音符"）：
    // 有选中音符时方向键一律用于**移动音符**；没选中时 ↑/↓ 仍是原来的快速切轨。
    // Ctrl+↑/↓ 的"移动一个八度"沿用下面的 TransposeSelectedNotes(±12)。
    //==========================================================================
    if (! _selected_note_ids.empty())
    {
        const double grid = GetLocalGridUnitBeats();
        const double bar = (double) _model.GetTimeSigNum() * 4.0
                           / (double) juce::jmax (1, _model.GetTimeSigDen());
        if (plain_arrow || ctrl_arrow)
        {
            if (plain_arrow && code == juce::KeyPress::upKey)
            {
                NudgeSelectedNotes (0.0, 1);
                ShowShortcutHint (juce::String (u8"+1 半音"));
                return true;
            }
            if (plain_arrow && code == juce::KeyPress::downKey)
            {
                NudgeSelectedNotes (0.0, -1);
                ShowShortcutHint (juce::String (u8"-1 半音"));
                return true;
            }
            if (code == juce::KeyPress::leftKey)
            {
                NudgeSelectedNotes (-juce::jmax (0.0, ctrl_arrow ? bar : grid), 0);
                ShowShortcutHint (ctrl_arrow ? juce::String (u8"-1 小节")
                                            : juce::String (u8"-1 格"));
                return true;
            }
            if (code == juce::KeyPress::rightKey)
            {
                NudgeSelectedNotes (juce::jmax (0.0, ctrl_arrow ? bar : grid), 0);
                ShowShortcutHint (ctrl_arrow ? juce::String (u8"+1 小节")
                                            : juce::String (u8"+1 格"));
                return true;
            }
        }
    }

    if (plain_arrow)
    {
        if (code == juce::KeyPress::upKey)
            return SwitchTrackBy (-1);
        if (code == juce::KeyPress::downKey)
            return SwitchTrackBy (1);
    }

    // 字母键的 keyCode 大小写不统一，比较时同时接受两种。
    auto is_letter = [code] (juce_wchar letter)
    {
        return code == (int) letter || code == (int) juce::CharacterFunctions::toUpperCase (letter);
    };

    if (modifiers.isCommandDown())
    {
        if (is_letter ('c'))
        {
            CopySelectedNotes();
            ShowShortcutHint (juce::String (u8"已复制"));
            return true;
        }
        if (is_letter ('x'))
        {
            CutSelectedNotes();
            ShowShortcutHint (juce::String (u8"已剪切"));
            return true;
        }
        if (is_letter ('v'))
        {
            PasteNotes();
            ShowShortcutHint (juce::String (u8"已粘贴"));
            return true;
        }
        if (is_letter ('a'))
        {
            _selected_note_ids.clear();
            const auto notes = _model.GetNotesTree (_clip_id);
            if (notes.isValid())
            {
                for (const auto& note : notes)
                    _selected_note_ids.push_back ((int) note.getProperty (kPropNoteId));
            }
            _note_grid.repaint();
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
        // Ctrl+上/下：选中的音符升/降一个八度（第 8 轮）。
        if (code == juce::KeyPress::upKey)
        {
            TransposeSelectedNotes (12);
            ShowShortcutHint (juce::String (u8"+1 八度"));
            return true;
        }
        if (code == juce::KeyPress::downKey)
        {
            TransposeSelectedNotes (-12);
            ShowShortcutHint (juce::String (u8"-1 八度"));
            return true;
        }
    }

    // Esc：清空当前选区（第 31 轮）。xor 框选让选区会"留下来"，需要一个标准的
    // "一键清空"逃生门；Esc 是主流 DAW 的通用约定（同时退出切开工具）。
    if (code == juce::KeyPress::escapeKey)
    {
        _selected_note_ids.clear();
        if (_split_tool_button.getToggleState())
            _split_tool_button.setToggleState (false, juce::dontSendNotification);
        _note_grid.setMouseCursor (juce::MouseCursor::NormalCursor);
        _note_grid.repaint();
        return true;
    }

    if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey)
    {
        // 第 131 轮：自动化片段模式 → 删选中的自动化关键点（不动音符）。
        if (_lane.IsAutomationMode() && ! _lane._auto_selected.empty())
        {
            _lane.DeleteSelectedAutomationPoints();
            ShowShortcutHint (juce::String (u8"已删除自动化关键点"));
            return true;
        }

        // 第 126 轮：曲线模式且选了一个关键点 → 先删那个点（不动音符）。
        if (_lane.IsCurveMode() && ! _lane.IsAutomationMode() && _lane.HasCurveSelection())
        {
            _model.BeginUndoTransaction (juce::String (u8"删除 CC 关键点"));
            _lane.DeleteSelectedCurvePoints();
            _lane.ClearCurveSelection();
            ShowShortcutHint (juce::String (u8"已删除关键点"));
            return true;
        }

        DeleteSelectedNotes();
        ShowShortcutHint (juce::String (u8"已删除"));
        return true;
    }

    return false;
}

//==============================================================================
void PianoRollComponent::valueTreePropertyChanged (juce::ValueTree& tree,
                                                  const juce::Identifier& property)
{
    if (tree.getType() == juce::Identifier ("Track"))
    {
        const auto track = _model.GetTrack (_track_id);
        _title_label.setText (juce::String (u8"钢琴窗 - ")
                              + (track.isValid() ? track.getProperty (kPropTrackName).toString()
                                                 : juce::String ("Unknown Track")),
                              juce::dontSendNotification);
    }
    else if (tree.getType() == juce::Identifier ("Note"))
    {
        //======================================================================
        // 第 83 轮 B6：多选广播会连续写多个音符的 velocity / pan / expression。
        // 这些属性只影响该音符自身的颜色(B13)与条高，不影响片段长度，
        // 因此：① 跳过 UpdateClipLengthFromNotes；② 只重画该音符那一小块
        //（旧实现每次属性变更都整窗 _note_grid.repaint()，N 个选中音符
        // 就是 N 次全量重绘 —— 硬约束要求改音符只重画相关部分）。
        //======================================================================
        if (property == kPropNoteVelocity || property == kPropNotePan
            || property == kPropNoteExpression)
        {
            const double start_beat = (double) tree.getProperty (kPropNoteStartBeat);
            const double length_beats = (double) tree.getProperty (kPropNoteLengthBeats);
            const int pitch = (int) tree.getProperty (kPropNotePitch);
            const auto rect = juce::Rectangle<int> (
                (int) BeatToX (start_beat), (int) GetYAtPitch (pitch),
                juce::jmax (4, (int) (length_beats * _pixels_per_beat)),
                juce::jmax (2, _key_height - 2));
            _note_grid.repaint (rect.expanded (2, 2));
            _lane.repaint();   // 条高手柄跟着变（lane 很矮，整体重画代价极小）
            return;
        }

        // 位置 / 长度 / 音高变化：片段长度跟随音符内容（编辑过程中自动伸缩）。
        UpdateClipLengthFromNotes();
        // 第 84 轮 ①：lane 的手柄位置跟着音符**起点**走、条高跟着力度/声像走。
        // 旧实现只重画网格，底部 lane 停在旧位置，要等别的操作才刷新。
        _lane.repaint();
    }

    _note_grid.repaint();
}

void PianoRollComponent::valueTreeChildAdded (juce::ValueTree& parentTree,
                                             juce::ValueTree& childWhichHasBeenAdded)
{
    ignoreUnused (parentTree);
    // 第 131 轮：自动化片段被创建/删除时，相交候选集合要及时变化。
    if (childWhichHasBeenAdded.getType() == juce::Identifier ("Clip")
        || childWhichHasBeenAdded.getType() == juce::Identifier ("Point"))
    {
        if (_lane_mode == LaneMode::kAutomation)
        {
            RefreshAutomationLaneCandidates();
            _lane.repaint();
        }
    }
    //==========================================================================
    // 第 81 轮（用户："在钢琴窗中放置音符没有及时更新，在拉长/移动时才更新结尾"）：
    // 移动/改长音符走 valueTreePropertyChanged（那里会调 UpdateClipLengthFromNotes），
    // 但**新增音符走的是 childAdded** —— 这里原来只 repaint()。
    // 于是刚放下的音符超出片段尾时片段长度不动，只有再拖一下那个音符
    //（触发 propertyChanged）结尾才"突然"跟上。
    //
    // 第 84 轮 ①：同理，新音符的力度/声像手柄也要出现在底部 lane 上 ——
    // 旧实现只重画网格，lane 里没有这个音符，看起来像"放上去没生效"。
    // lane 很小（占高 15%~60%，一屏几千像素的填充），整体重画代价可忽略，
    // 且只在增删音符这种低频事件里做，不违反"属性变化不做全量重建"。
    //==========================================================================
    if (childWhichHasBeenAdded.getType() == juce::Identifier ("Note"))
    {
        UpdateClipLengthFromNotes();
        _lane.repaint();
    }
    _note_grid.repaint();
}

void PianoRollComponent::valueTreeChildRemoved (juce::ValueTree& parentTree,
                                               juce::ValueTree& childWhichHasBeenRemoved,
                                               int indexFromWhichChildWasRemoved)
{
    ignoreUnused (parentTree, indexFromWhichChildWasRemoved);
    // 第 131 轮：自动化片段/关键点删除后刷新相交候选。
    if (childWhichHasBeenRemoved.getType() == juce::Identifier ("Clip")
        || childWhichHasBeenRemoved.getType() == juce::Identifier ("Point"))
    {
        if (_lane_mode == LaneMode::kAutomation)
        {
            RefreshAutomationLaneCandidates();
            _lane.repaint();
        }
    }
    if (childWhichHasBeenRemoved.getType() == juce::Identifier ("Note"))
    {
        UpdateClipLengthFromNotes();
        _lane.repaint();   // 第 84 轮 ①：删音符后底部 lane 的手柄同步消失
    }
    _note_grid.repaint();
}

//==============================================================================
// 第 22 轮（用户要求 ①）：其它轨道的音符以**超低透明度**叠加显示。
//
// 设计上的三个"刻意"：
//   ① 只画在 paint 里，**完全不进入 HitTestNote / 框选 / 编辑路径** ——
//      于是幽灵音符在结构上就"点不到、改不了"（用户明确要求不可编辑），
//      不需要任何"如果命中幽灵就忽略"的散落判断；
//   ② 用**各自轨道的颜色**但把透明度压到 ~16%（填充）/ 28%（描边）：
//      既能分辨"这是哪条轨道的音"，又不会与本片段音符争夺注意力；
//   ③ 坐标按"绝对拍 - 本片段起点拍"折算到本片段的局部拍（钢琴窗的 x 轴就是局部拍）。
//
// 性能：只画视口附近（左右各留 200px 余量）的音符，避免大工程里把整首歌都遍历一遍。
//==============================================================================
// 第 85 轮（用户 6）：命中测试幽灵层。
// 点击频率低，现场遍历即可（不做每帧缓存，避免和 30Hz 重绘抢时间）。
//==============================================================================
bool PianoRollComponent::HitTestGhostNote (juce::Point<float> position, int& out_track_id,
                                           int& out_clip_id, double& out_song_beat) const
{
    if (! _show_ghost_notes)
        return false;

    const auto clip = GetClip();
    if (! clip.isValid())
        return false;

    const double clip_start_beat = (double) clip.getProperty (kPropClipStartBeat);
    // 第 92 轮：长度缺失（旧工程）时不能当 0 —— 那会把幽灵层/命中判定全部否掉。
    // 用 1e9 当"无上限"，语义是"只按视口裁剪"，保持旧行为。
    const double clip_len_raw = (double) clip.getProperty (kPropClipLengthBeats);
    const double clip_len = clip_len_raw > 1.0e-6 ? clip_len_raw : 1.0e9;
    const double px_per_beat = _pixels_per_beat;
    const int key_height = _key_height;

    const auto tracks = _model.GetTracksTree();
    if (! tracks.isValid())
        return false;

    for (const auto& track : tracks)
    {
        const int track_id = (int) track.getProperty (kPropTrackId);
        if (track_id == _track_id)
            continue;   // 本轨不算幽灵（与绘制一致）

        const auto clips = _model.GetClipsTree (track_id);
        if (! clips.isValid())
            continue;

        for (const auto& other_clip : clips)
        {
            const int other_clip_id = (int) other_clip.getProperty (kPropClipId);
            // 第 90 轮：正在编辑的这个片段**永远**不当幽灵画 —— 即使 _track_id 与
            // 片段归属不一致（切轨/旧工程 ID 变化），也不会让本轨音符"看起来透明"。
            if (other_clip_id == _clip_id)
                continue;

            //==========================================================================
            // 第 92 轮（用户："打开看全部/他轨音符，本轨变透明；只渲染开始时间在
            // 这个片段长度内的音符"）。
            //
            // 旧实现把**其它轨道所有片段的所有音符**都画进来（只做了视口裁剪），
            // 于是打开"他轨音符"时屏幕上塞满几十万个 0.10 透明度的幽灵，
            // 本轨那几十个实色音符被彻底淹没 —— 视觉上就是"本轨也透明了"。
            // 现在按时间对齐：片段必须与当前片段时间重叠；音符的开始时间
            //（相对当前片段）必须落在 [0, 片段长度) 内。
            //==========================================================================
            const double other_clip_start = (double) other_clip.getProperty (kPropClipStartBeat);
            const double other_clip_len_raw = (double) other_clip.getProperty (kPropClipLengthBeats);
            const double other_clip_len = other_clip_len_raw > 1.0e-6 ? other_clip_len_raw : 1.0e9;
            if (other_clip_start + other_clip_len <= clip_start_beat + 1.0e-6
                || other_clip_start >= clip_start_beat + clip_len - 1.0e-6)
                continue;
            const auto notes = _model.GetNotesTree (other_clip_id);
            if (! notes.isValid())
                continue;

            for (const auto& note : notes)
            {
                const double local_start = other_clip_start
                                           + (double) note.getProperty (kPropNoteStartBeat)
                                           - clip_start_beat;
                const double length_beats = (double) note.getProperty (kPropNoteLengthBeats);
                const int pitch = (int) note.getProperty (kPropNotePitch);

                const auto rect = juce::Rectangle<float> (
                    (float) (local_start * px_per_beat),
                    (float) GetYAtPitch (pitch),
                    (float) juce::jmax (3.0, length_beats * px_per_beat),
                    (float) juce::jmax (2, key_height - 3));
                // 命中判定放宽 2px，细音符也点得到。
                if (rect.expanded (2.0f, 2.0f).contains (position))
                {
                    out_track_id = track_id;
                    out_clip_id = other_clip_id;
                    // 歌曲绝对拍位 = 该片段起点 + 音符在片段内的起点。
                    out_song_beat = other_clip_start
                                    + (double) note.getProperty (kPropNoteStartBeat);
                    return true;
                }
            }
        }
    }
    return false;
}

//==============================================================================
// 第 90 轮：把"当前轨道 / 当前片段"互相纠正到一致状态。
//
// 钢琴窗的绘制分两遍：① 幽灵层（其它轨道，alpha 0.10）② 本片段音符（实色）。
// 两遍各自独立判断"哪个是本轨"。一旦 `_track_id` 与 `_clip_id` 的归属不一致
// （切轨、点幽灵音符跳转、打开旧工程后 ID 变化），就会出现最糟的组合：
//   主层按 _clip_id 找不到音符 → 什么都不画；
//   幽灵层按 _track_id 把**本轨**当成别人的轨 → 按 0.10 画一遍。
// 用户看到的就是"两个以上轨道时本轨变透明"（像素反解 alpha=0.10，与幽灵填充一致）。
//
// 纠正以**片段**为准（片段才是内容）：片段有效就同步 _track_id；片段失效才退回
// 用 _track_id 找片段；都没有就找全工程第一个有音符的片段。
//==============================================================================
void PianoRollComponent::ReconcileClipAndTrack()
{
    auto clip = _model.GetClip (_clip_id);
    if (clip.isValid())
    {
        const auto owner = clip.getParent().getParent();   // Clips -> Track
        if (owner.isValid())
        {
            const int owner_id = (int) owner.getProperty (juce::Identifier ("id"));
            if (owner_id > 0 && owner_id != _track_id)
            {
                _track_id = owner_id;
                const auto track = _model.GetTrack (_track_id);
                _title_label.setText (juce::String (u8"钢琴窗 — ")
                                          + track.getProperty (juce::Identifier ("name")).toString(),
                                      juce::dontSendNotification);
            }
        }
        return;
    }

    const auto clips = _model.GetClipsTree (_track_id);
    if (clips.isValid() && clips.getNumChildren() > 0)
    {
        _clip_id = (int) clips.getChild (0).getProperty (juce::Identifier ("id"));
        return;
    }

    const auto tracks = _model.GetTracksTree();
    if (tracks.isValid())
        for (const auto& track : tracks)
        {
            const int tid = (int) track.getProperty (juce::Identifier ("id"));
            const auto track_clips = _model.GetClipsTree (tid);
            if (! track_clips.isValid())
                continue;
            for (const auto& candidate : track_clips)
            {
                const int cid = (int) candidate.getProperty (juce::Identifier ("id"));
                const auto notes = _model.GetNotesTree (cid);
                if (notes.isValid() && notes.getNumChildren() > 0)
                {
                    _track_id = tid;
                    _clip_id = cid;
                    return;
                }
            }
        }
}

void PianoRollComponent::PaintGhostNotes (juce::Graphics& g)
{
    if (! _show_ghost_notes)
        return;

    // 第 95 轮（用户："看他轨音符还是会导致本轨变透明"）：
    // 逐点实测确认 —— 开幽灵后本轨音符的实色像素有 40%~80% 变成"幽灵色"，
    // 即主层根本没画上去。幽灵层是唯一受该开关影响的绘制路径，
    // 所以这里用 ScopedSaveState 把它的 g 状态（clip / transform / fill）完全隔离，
    // 无论它对 g 做了什么，都不会带到后面的主层音符上。
    const juce::Graphics::ScopedSaveState ghost_state (g);

    const auto clip = GetClip();
    if (! clip.isValid())
        return;

    const double clip_start_beat = (double) clip.getProperty (kPropClipStartBeat);
    // 第 92 轮：命中判定与绘制保持同一范围（只认落在片段长度内的幽灵音符）。
    // 第 92 轮：长度缺失（旧工程）时不能当 0 —— 那会把幽灵层/命中判定全部否掉。
    // 用 1e9 当"无上限"，语义是"只按视口裁剪"，保持旧行为。
    const double clip_len_raw = (double) clip.getProperty (kPropClipLengthBeats);
    const double clip_len = clip_len_raw > 1.0e-6 ? clip_len_raw : 1.0e9;
    const double px_per_beat = _pixels_per_beat;
    const int key_height = _key_height;

    const int view_x = _grid_viewport.getViewPositionX();
    const int view_w = juce::jmax (1, _grid_viewport.getWidth());
    const double visible_left_beat = (double) (view_x - 200) / px_per_beat;
    const double visible_right_beat = (double) (view_x + view_w + 200) / px_per_beat;

    const auto tracks = _model.GetTracksTree();
    if (! tracks.isValid())
        return;

    for (const auto& track : tracks)
    {
        const int track_id = (int) track.getProperty (kPropTrackId);
        if (track_id == _track_id)
            continue;   // 本轨道就是正在编辑的内容，不画幽灵

        const auto clips = _model.GetClipsTree (track_id);
        if (! clips.isValid())
            continue;

        const auto track_colour = juce::Colour ((juce::uint32) (int) track.getProperty (kPropTrackColour));

        for (const auto& other_clip : clips)
        {
            const int other_clip_id = (int) other_clip.getProperty (kPropClipId);
            const double other_clip_start = (double) other_clip.getProperty (kPropClipStartBeat);
            const auto notes = _model.GetNotesTree (other_clip_id);
            if (! notes.isValid() || notes.getNumChildren() <= 0)
                continue;

            for (const auto& note : notes)
            {
                const double local_start = other_clip_start
                                           + (double) note.getProperty (kPropNoteStartBeat)
                                           - clip_start_beat;
                const double length_beats = (double) note.getProperty (kPropNoteLengthBeats);
                // 第 92 轮：只看**开始时间落在本片段长度内**的幽灵音符。
                if (local_start < -1.0e-6 || local_start >= clip_len)
                    continue;
                if (local_start > visible_right_beat || local_start + length_beats < visible_left_beat)
                    continue;

                const int pitch = (int) note.getProperty (kPropNotePitch);
                const auto rect = juce::Rectangle<int> (
                    (int) (local_start * px_per_beat),
                    (int) GetYAtPitch (pitch),
                    juce::jmax (3, (int) (length_beats * px_per_beat)),
                    juce::jmax (2, key_height - 3));

                // 第 86 轮（用户两次反馈"本轨也变透明"）：幽灵层再压淡一档。
                // 本轨音符在幽灵模式下强制不透明（见上方 style.velocity），
                // 这里把背景幽灵降到 0.10/0.18 —— 只做"参照"，不抢本轨的视觉权重。
                g.setColour (track_colour.withAlpha (0.10f));
                g.fillRoundedRectangle (rect.toFloat(), august::ui::kCornerTiny);
                g.setColour (track_colour.withAlpha (0.18f));
                g.drawRoundedRectangle (rect.toFloat(), august::ui::kCornerTiny, 1.0f);
            }
        }
    }
}

//==============================================================================
// 第 22 轮（用户要求 ②）：上下键在轨道之间快速切换。
//
// 候选 = "有音符的 MIDI 片段"（空片段切过去只会看到一张空网格，没意义），
// 顺序 = 轨道树顺序（与左侧轨道栏一致）。只有一条候选时原地返回 true（吃掉按键），
// 避免把方向键漏给上层去做别的事。
bool PianoRollComponent::SwitchTrackBy (int direction)
{
    if (direction == 0 || ! OnRequestOpenClip)
        return false;

    // 【第 24 轮】在途去重（见头文件 _track_switch_pending 的说明）：
    // 按住方向键时系统连发重复键，若每次都请求重建窗口，就会在几毫秒内反复
    // 销毁/重建钢琴窗 —— 窗口还在处理自己的按键消息时被销毁 = use-after-free
    // （退出时的 HEAP CORRUPTION 就属于这一族）。这里只放行第一次，
    // 按键本身仍然被消费（返回 true），用户不会看到"漏键"。
    if (_track_switch_pending)
        return true;

    std::vector<std::pair<int, int>> candidates;   // (track_id, clip_id)
    const auto tracks = _model.GetTracksTree();
    if (! tracks.isValid())
        return false;

    for (const auto& track : tracks)
    {
        const int track_id = (int) track.getProperty (kPropTrackId);
        const auto clips = _model.GetClipsTree (track_id);
        if (! clips.isValid())
            continue;
        for (const auto& clip : clips)
        {
            const int clip_id = (int) clip.getProperty (kPropClipId);
            const auto notes = _model.GetNotesTree (clip_id);
            if (notes.isValid() && notes.getNumChildren() > 0)
            {
                candidates.emplace_back (track_id, clip_id);
                break;   // 每条轨道只取第一个有音符的片段
            }
        }
    }

    if (candidates.empty())
        return false;

    int current_index = -1;
    for (size_t i = 0; i < candidates.size(); ++i)
    {
        if (candidates[i].first == _track_id)
        {
            current_index = (int) i;
            break;
        }
    }

    const int count = (int) candidates.size();
    const int next_index = current_index < 0
                               ? 0
                               : ((current_index + direction) % count + count) % count;
    if (next_index == current_index)
        return true;   // 只有一条可编辑轨道：按键消费掉，不做无意义的重开窗口

    OnRequestOpenClip (candidates[(size_t) next_index].first,
                       candidates[(size_t) next_index].second);
    _track_switch_pending = true;   // 重建完成后本对象会被销毁，标记自然复位
    return true;
}


// 第 103 轮 f 探针用（声明在 PianoRollComponent.h）。
int GetDebugLaneHandleCount() noexcept
{
    return g_lane_handle_count.load (std::memory_order_relaxed);
}

} // namespace august
