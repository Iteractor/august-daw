#include "PatternEditorWindow.h"
#include "Theme.h"
#include "SpaceKeyHandler.h"
#include "ChooserLifetime.h"
#include "Audio/AudioEngine.h"
#include "AutomationEditorWindow.h"
// 第 164 轮：文件拖放判据 / MIDI 解析 / 工程级共享剪贴板（与主时间线同一套）。
#include "DroppedFileKinds.h"
#include "MidiImport.h"
#include "Model/ClipClipboard.h"

#include <algorithm>
#include <cmath>

namespace august {

//==============================================================================
// 第 129 轮（用户："pattern 中的鼓机片段现在无法点亮音序器"）：
// 鼓机标记从"轨道属性"搬到了**片段属性**（第 125 轮），pattern 这边还在看
// `track.drumMode` —— 于是 pattern 里转出来的鼓机片段既不画格子、也点不亮。
// 这里改成按片段找（与主界面 IsDrumModeTrack 同一语义）。
//==============================================================================
static int FindDrumClipInPatternTrack (const juce::ValueTree& track)
{
    const auto clips = track.getChildWithName (juce::Identifier ("Clips"));
    if (! clips.isValid())
        return -1;
    for (const auto& clip : clips)
        if ((bool) clip.getProperty (juce::Identifier ("drumClip"), false))
            return (int) clip.getProperty (juce::Identifier ("id"), -1);
    // 兼容旧工程：轨道标记 + 有 Notes 子树的片段
    if (! (bool) track.getProperty (juce::Identifier ("drumMode"), false))
        return -1;
    for (const auto& clip : clips)
        if (clip.getChildWithName (juce::Identifier ("Notes")).isValid())
            return (int) clip.getProperty (juce::Identifier ("id"), -1);
    return -1;
}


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
} // namespace



namespace {
const juce::Identifier kPropTrackId { "id" };
const juce::Identifier kPropTrackName { "name" };
const juce::Identifier kPropTrackType { "type" };
const juce::Identifier kPropTrackColour { "colour" };
const juce::Identifier kPropTrackMuted { "muted" };
const juce::Identifier kPropTrackSoloed { "soloed" };
const juce::Identifier kPropClipId { "id" };
const juce::Identifier kPropClipStartBeat { "startBeat" };
const juce::Identifier kPropClipLengthBeats { "lengthBeats" };
const juce::Identifier kPropClipFilePath { "filePath" };
const juce::Identifier kPropClipFileName { "fileName" };
const juce::Identifier kNodeClips { "Clips" };
const juce::Identifier kNodeNotes { "Notes" };





// 乐器轨固定唯一的 MIDI 片段（返回其 id，不存在返回 -1）。
int GetSingleClipId (const juce::ValueTree& track)
{
    const auto clips = track.getChildWithName (kNodeClips);
    if (! clips.isValid() || clips.getNumChildren() == 0)
        return -1;
    return (int) clips.getChild (0).getProperty (kPropClipId);
}
} // namespace

//==============================================================================
PatternEditorWindow::PatternEditorWindow (ProjectModel& model, AudioEngine& engine,
                                          int track_id, int clip_id,
                                          std::function<void()> on_closed)
    : juce::DocumentWindow (juce::String (u8"片段编辑器 · August"), august::ui::Theme::GetWindowBackground(),
                            juce::DocumentWindow::allButtons),
      _on_closed (std::move (on_closed))
{
    setUsingNativeTitleBar (false);   // 第 105 轮：统一深色自绘标题栏
    setResizable (true, true);

    auto* content = new PatternEditorComponent (model, engine, track_id, clip_id);
    content->OnOpenPianoRoll = [this] (int t, int c)
    {
        if (OnOpenPianoRoll)
            OnOpenPianoRoll (t, c);
    };
    content->OnToggleAudition = [this] (int t, int c)
    {
        if (OnToggleAudition)
            OnToggleAudition (t, c);
    };
    content->OnPlayClicked = [this] (int t, int c)
    {
        if (OnPlayClicked)
            OnPlayClicked (t, c);
    };
    content->OnOpenMixWindow = [this] (int pattern_track_id)
    {
        if (OnOpenMixWindow)
            OnOpenMixWindow (pattern_track_id);
    };
    content->OnOpenAutomationEditor = [this] (int pattern_track_id, int pattern_clip_id)
    {
        if (OnOpenAutomationEditor)
            OnOpenAutomationEditor (pattern_track_id, pattern_clip_id);
    };
    content->OnOpenAudioClipEditor = [this] (int nested_clip_id)
    {
        if (OnOpenAudioClipEditor)
            OnOpenAudioClipEditor (nested_clip_id);
    };
    content->OnOpenGroupMix = [this] (int group_id)
    {
        if (OnOpenGroupMix)
            OnOpenGroupMix (group_id);
    };
    content->OnPatternTrackArmChanged = [this] (int pid)
    {
        if (OnPatternTrackArmChanged)
            OnPatternTrackArmChanged (pid);
    };
    content->OnCollectOnsets = [this] (double from_beat, double to_beat)
    {
        return OnCollectOnsets ? OnCollectOnsets (from_beat, to_beat) : std::vector<int> {};
    };
    setContentOwned (content, true);
    _debug_content = content;
    setSize (760, 460);
}

//==============================================================================
// 第 164 轮：探针钩子（窗口 → 内容组件）。
//==============================================================================
void PatternEditorWindow::DebugDropFilesOnLane (const juce::StringArray& files, int lane_index,
                                                double beat)
{
    if (_debug_content != nullptr)
        _debug_content->DebugDropFilesOnLane (files, lane_index, beat);
}

void PatternEditorWindow::DebugPasteClipboardInto (int pattern_track_id, double beat)
{
    if (_debug_content != nullptr)
        _debug_content->DebugPasteClipboardInto (pattern_track_id, beat);
}

int PatternEditorWindow::DebugGetNumLanes() const
{
    return _debug_content != nullptr ? _debug_content->DebugGetNumLanes() : 0;
}

void PatternEditorWindow::DebugSetDropHighlight (int lane_index, double beat)
{
    if (_debug_content != nullptr)
        _debug_content->DebugSetDropHighlight (lane_index, beat);
}

void PatternEditorWindow::DebugRefreshHeaders()
{
    if (_debug_content != nullptr)
        _debug_content->DebugRefreshHeaders();
}

//==============================================================================
// 第 103 轮 e：拖放录音按钮到 pattern 内轨道头时命中该行。
// 遍历 content 组件树，找第一个屏幕矩形包含落点、且可见的 TrackRowComponent。
//==============================================================================
int PatternEditorWindow::HitTestTrackRowAtScreen (juce::Point<int> screen_pos) const
{
    auto* content = getContentComponent();
    if (content == nullptr)
        return 0;
    // 深度优先（轨道行本身没有子轨道行，一层循环足够，但用栈更稳）。
    std::vector<juce::Component*> stack { content };
    while (! stack.empty())
    {
        auto* comp = stack.back();
        stack.pop_back();
        if (auto* row = dynamic_cast<TrackListComponent::TrackRowComponent*> (comp))
            if (row->isVisible() && row->getScreenBounds().contains (screen_pos))
                return row->GetTrackId();
        for (auto* child : comp->getChildren())
            stack.push_back (child);
    }
    return 0;
}

void PatternEditorWindow::closeButtonPressed()
{
    // 延迟销毁，避免在自身回调中删除自身。
    juce::MessageManager::callAsync ([on_closed = _on_closed] { on_closed(); });
}

//==============================================================================
PatternEditorWindow::PatternEditorComponent::PatternEditorComponent (ProjectModel& model,
                                                                     AudioEngine& engine,
                                                                     int track_id, int clip_id)
    : _model (model), _engine (engine), _track_id (track_id), _clip_id (clip_id)
{
    RefreshTitle();
    _title_label.setJustificationType (juce::Justification::centredLeft);
    august::ui::Theme::BindLabelTextColour (_title_label, true);
    addAndMakeVisible (_title_label);

    // 单循环长度（第 8 轮：patternLength 与片段长度分离，片段可拉长成多个循环）。
    _length_label.setText (juce::String (u8"循环长度（拍）："), juce::dontSendNotification);
    _length_label.setJustificationType (juce::Justification::centredRight);
    august::ui::Theme::BindLabelTextColour (_length_label, true);
    addAndMakeVisible (_length_label);

    const auto clip = _model.GetClip (_clip_id);
    _length_editor.setText (juce::String (clip.isValid()
                                              ? _model.GetPatternLoopLength (_clip_id)
                                              : 16.0),
                            juce::dontSendNotification);
    _length_editor.setInputFilter (new juce::TextEditor::LengthAndCharacterRestriction (5, "0123456789."),
                                   true);
    _length_editor.addListener (this);
    addAndMakeVisible (_length_editor);

    _apply_length_button.setButtonText (u8"应用");
    _apply_length_button.onClick = [this] { ApplyPatternLength(); };
    addAndMakeVisible (_apply_length_button);

    // 第 79 轮：操作提示那行小字已删除（用户嫌碍事）；要查操作点右上角「书」。
    addAndMakeVisible (_manual_button);

    // 播放（第 8 轮起无模式下拉：Pattern 编辑器播放 = 循环 1 个 pattern 单位）。
    _play_button.setButtonText (u8"播放");
    _play_button.onClick = [this] { HandlePlayButton(); };
    addAndMakeVisible (_play_button);

    _add_track_button.setButtonText (u8"新建轨道");
    _add_track_button.onClick = [this]
    {
        juce::PopupMenu menu;
        menu.addItem (1, juce::String (u8"音频轨道"));
        menu.addItem (2, juce::String (u8"乐器轨道"));
        menu.addItem (3, juce::String (u8"自动化轨道"));   // 第 10 轮：pattern 内自动化轨道
        menu.showMenuAsync (juce::PopupMenu::Options(),
                            [this] (int result)
                            {
                                if (result == 1)
                                    AddTrack (TrackType::kAudio);
                                else if (result == 2)
                                    AddTrack (TrackType::kInstrument);
                                else if (result == 3)
                                    AddTrack (TrackType::kAutomation);
                            });
    };
    addAndMakeVisible (_add_track_button);

    _delete_track_button.setButtonText (u8"删除轨道");
    _delete_track_button.onClick = [this] { DeleteSelectedTrack(); };
    addAndMakeVisible (_delete_track_button);

    //==========================================================================
    // 第 101 轮（用户"把剩下的做完"③）：旧 pattern（第 100 轮之前建的）没有
    // 关联组 —— 打开编辑器时补建，并把**还没有任何路由目标**的轨道迁到组。
    // 已有自定义路由的轨道不动（不覆盖用户设置）。
    //==========================================================================
    if (const int gid = _model.GetPatternGroupId (_clip_id); gid <= 0 || ! _model.IsGroup (gid))
    {
        if (const int new_gid = _model.CreateGroupForPattern (_clip_id); new_gid > 0)
        {
            const auto pattern_tracks = _model.GetPatternTracks (_clip_id);
            if (pattern_tracks.isValid())
                for (const auto& t : pattern_tracks)
                {
                    const int pid = (int) t.getProperty (kPropTrackId);
                    const auto type = (TrackType) (int) t.getProperty (kPropTrackType);
                    if (type == TrackType::kAutomation)
                        continue;
                    auto& graph = _model.GetOrCreateTrackGraph (pid);
                    for (const auto& entry : graph.GetNodes())
                    {
                        if (entry.second.type != august::MixNodeType::kTrackAudioOut)
                            continue;
                        if (_model.GetNodeRouteTargets (pid, entry.first).isEmpty())
                            _model.SetNodeRouteTargets (pid, entry.first, { new_gid });
                        break;
                    }
                }
        }
    }

    setWantsKeyboardFocus (true);
    addAndMakeVisible (_track_header_panel);   // 第 99 轮：真实 TrackRowComponent 容器
    _track_header_panel.toBack();
    _model.AddModelListener (this);
    startTimerHz (30);
}

PatternEditorWindow::PatternEditorComponent::~PatternEditorComponent()
{
    stopTimer();
    _model.RemoveModelListener (this);
}

void PatternEditorWindow::PatternEditorComponent::timerCallback()
{
    // 第 103 轮 c：窗口不可见时不做任何刷新（开着多个 pattern 窗口时的常见卡顿源）。
    // ★ 判据是「有 peer 且不可见」——离屏探针/嵌入式（没有 peer）必须照常跑，
    //   否则 isShowing() 恒为 false，所有 timer 逻辑都被跳过（第 103 轮 c 踩过）。
    if (getPeer() != nullptr && ! isShowing())
        return;

    // 第 99 轮：轨道行 = 真实 TrackRowComponent。签名（id/名字/静音/独奏/选中）
    // 变了才重建，平时只同步 bounds —— 与主树轨道列表同一套组件。
    RebuildTrackHeaderRows();

    // 第 100 轮（用户第 7/8 项 + "只让实际发声的轨头变白"）：
    // pattern 内轨道的轨头也走同一套闪白 —— 峰值**上穿**阈值算一次起音
    //（长音持续不一直亮），回落衰减由 TickOnset 内部处理。
    // 第 103 轮 c：先按"播放头走过的区间"取一次离散起音（与主界面同一份
    // onset 缓存）。峰值只作为"这一轨此刻真的在响"的门槛 —— 旧实现把峰值
    // 上穿本身当起音，音符密集/长音重叠时永远等不到上穿，MIDI 轨几乎不闪。
    std::vector<int> onsets;
    {
        const double now_beat = _engine.GetPlayheadBeats();
        if (OnCollectOnsets != nullptr && _engine.IsPlaying())
        {
            const double from_beat = _pe_last_onset_beat >= 0.0 ? _pe_last_onset_beat : now_beat;
            if (now_beat >= from_beat)
                onsets = OnCollectOnsets (from_beat, now_beat);
            else
                onsets = OnCollectOnsets (0.0, now_beat);
        }
        _pe_last_onset_beat = now_beat;
    }

    for (auto& row : _track_header_rows)
    {
        if (row == nullptr)
            continue;
        const int pid = row->GetTrackId();
        const float peak = _engine.GetTrackPeak (pid);
        const float last = _row_last_peak.count (pid) != 0 ? _row_last_peak[pid] : 0.0f;
        const bool sounding = peak > 0.008f;
        bool has_onset = false;
        if (OnCollectOnsets != nullptr)
            has_onset = sounding
                        && std::find (onsets.begin(), onsets.end(), pid) != onsets.end();
        else
            has_onset = peak > 0.02f && last <= 0.02f;   // 没注入时的旧判据
        row->TickOnset (has_onset);
        _row_last_peak[pid] = peak;
    }

    // 第 101 轮：从播放转暂停的那一拍记录时刻（拖尾缓出起点）。
    const bool pe_now = _engine.IsPlaying() || _engine.IsAuditioning();
    if (! pe_now && _pe_was_playing_last_tick)
        _fx_stop_ms = juce::Time::getMillisecondCounterHiRes();
    _pe_was_playing_last_tick = pe_now;

    // 播放头随播放移动（仅播放中才重绘，节省 CPU）。
    // 第 101 轮：暂停/试听结束后 1.4s 内继续重绘 —— 嵌套片段的拖尾缓缓消失。
    if (_engine.IsPlaying() || _engine.IsAuditioning())
    {
        _fx_stop_ms = 0.0;
        repaint();
    }
    else if (_fx_stop_ms > 0.0)
    {
        if (juce::Time::getMillisecondCounterHiRes() - _fx_stop_ms < 1400.0)
            repaint();
        else
            _fx_stop_ms = 0.0;
    }
}

//==============================================================================
// 第 99 轮：把左栏的手绘迷你轨道列表换成真正的 TrackRowComponent 行。
// （签名不变就什么都不做 —— 30Hz 的 timer 里这条路径是 O(行数) 的字符串比较。）
//==============================================================================
void PatternEditorWindow::PatternEditorComponent::RebuildTrackHeaderRows()
{
    const auto tracks = _model.GetPatternTracks (_clip_id);
    if (! tracks.isValid())
        return;

    const int left_panel = 160;
    const int content_top = 118;
    const int num_tracks = tracks.getNumChildren();

    _track_header_panel.setBounds (0, content_top, left_panel, num_tracks * kLaneHeight);

    juce::String signature;
    for (int i = 0; i < num_tracks; ++i)
    {
        const auto track = tracks.getChild (i);
        signature += track.getProperty (kPropTrackId).toString() + "|"
                     + track.getProperty (kPropTrackName).toString() + "|"
                     + juce::String ((int) track.getProperty (kPropTrackType)) + "|"
                     + juce::String ((int) _model.IsPatternTrackMuted (_clip_id,
                             (int) track.getProperty (kPropTrackId))) + "|"
                     + juce::String ((int) _model.IsPatternTrackSoloed (_clip_id,
                             (int) track.getProperty (kPropTrackId))) + "|"
                     + juce::String (_selected_pattern_track_id) + ";";
    }
    if (signature == _track_header_signature)
    {
        // 第 103 轮 g：行被复用（签名没变）—— ● / Auto 开关的可见性仍要跟模型走。
        for (auto& row : _track_header_rows)
            if (row != nullptr)
                row->UpdateArmAndAutoVisibility();
        return;
    }
    _track_header_signature = signature;

    _track_header_rows.clear();
    _track_header_panel.removeAllChildren();

    for (int i = 0; i < num_tracks; ++i)
    {
        const auto track = tracks.getChild (i);
        const int pid = (int) track.getProperty (kPropTrackId);

        auto row = std::make_unique<TrackListComponent::TrackRowComponent> (
            pid, _model,
            [this] (int pattern_track_id, bool)
            {
                _selected_pattern_track_id = pattern_track_id;
                RebuildTrackHeaderRows();
                repaint();
            },
            [this] (int pattern_track_id) { ShowTrackContextMenu (pattern_track_id, -1); },
            //==========================================================================
            // 第 103 轮 d（用户："pattern 内的轨道的图也变成了 pattern 本体的组的图"）：
            // 第 100 轮把这里的 R 接到"关联组"上了，于是 pattern 内每条轨道打开的都是
            // 同一个组图。现在 pattern 内轨道也是完整的一路混音（默认输出指向该组），
            // R 应该打开**它自己**的节点图 —— 组图请用 pattern 本体轨道行的 R 打开。
            //==========================================================================
            [this] (int pattern_track_id)
            {
                if (OnOpenMixWindow)
                    OnOpenMixWindow (pattern_track_id);
            },
            // 第 103 轮 d：pattern 内轨道的录音预备 —— 变化后通知外层刷新引擎镜像。
            [this] (int pid)
            {
                if (OnPatternTrackArmChanged)
                    OnPatternTrackArmChanged (pid);
                RefreshTitle();
            },
            TrackListComponent::TrackRowComponent::DragCallbacks {});

        row->ConfigureAsPatternTrack (_clip_id, pid, track);
        row->SetSelected (pid == _selected_pattern_track_id);
        row->setBounds (0, i * kLaneHeight, left_panel, kLaneHeight);
        _track_header_panel.addAndMakeVisible (*row);
        _track_header_rows.push_back (std::move (row));
    }
}

void PatternEditorWindow::PatternEditorComponent::HandlePlayButton()
{
    if (! OnPlayClicked)
        return;

    const auto clip = _model.GetClip (_clip_id);
    if (! clip.isValid())
        return;

    // 第 8 轮：Pattern 编辑器播放 = Pattern 模式（循环 1 个 pattern 单位）。
    OnPlayClicked (_track_id, _clip_id);
}

void PatternEditorWindow::PatternEditorComponent::RefreshTitle()
{
    const auto clip = _model.GetClip (_clip_id);
    _title_label.setText (juce::String (u8"循环片段 - ") + juce::String (_clip_id)
                          + juce::String ("  (loop: ")
                          + juce::String (clip.isValid()
                                              ? _model.GetPatternLoopLength (_clip_id)
                                              : 0.0)
                          + juce::String (" beats, clip: ")
                          + juce::String (clip.isValid()
                                              ? (double) clip.getProperty (kPropClipLengthBeats)
                                              : 0.0)
                          + juce::String (" beats)"),
                          juce::dontSendNotification);
}

void PatternEditorWindow::PatternEditorComponent::ApplyPatternLength()
{
    const double length = _length_editor.getText().getDoubleValue();
    if (length < 1.0)
    {
        _length_editor.setText (juce::String (_model.GetPatternLoopLength (_clip_id)),
                                juce::dontSendNotification);
        return;
    }

    // 第 8 轮：编辑的是 pattern 单循环长度（patternLength），不影响片段长度。
    _model.BeginUndoTransaction ("set pattern loop length");
    _model.SetPatternLoopLength (_clip_id, length);

    RefreshTitle();
    repaint();
}

void PatternEditorWindow::PatternEditorComponent::textEditorReturnKeyPressed (juce::TextEditor& editor)
{
    if (&editor == &_length_editor)
    {
        ApplyPatternLength();
        _length_editor.giveAwayKeyboardFocus();
    }
}

void PatternEditorWindow::PatternEditorComponent::textEditorEscapeKeyPressed (juce::TextEditor& editor)
{
    if (&editor == &_length_editor)
    {
        _length_editor.setText (juce::String (_model.GetPatternLoopLength (_clip_id)),
                                juce::dontSendNotification);
        _length_editor.giveAwayKeyboardFocus();
    }
}

void PatternEditorWindow::PatternEditorComponent::resized()
{
    auto area = getLocalBounds().reduced (6);
    _title_label.setBounds (area.removeFromTop (22));
    auto length_row = area.removeFromTop (24);
    _length_label.setBounds (length_row.removeFromLeft (110));
    _length_editor.setBounds (length_row.removeFromLeft (70).reduced (0, 3));
    _apply_length_button.setBounds (length_row.removeFromLeft (56).reduced (2));
    auto play_row = area.removeFromTop (26);
    _play_button.setBounds (play_row.removeFromLeft (80).reduced (2));
    _manual_button.setBounds (getWidth() - 28, 8,
                              august::ui::ManualButton::kPreferredSize,
                              august::ui::ManualButton::kPreferredSize);
    auto toolbar = area.removeFromTop (28);
    _add_track_button.setBounds (toolbar.removeFromLeft (96).reduced (2));
    _delete_track_button.setBounds (toolbar.removeFromLeft (104).reduced (2));
}

// 像素/拍：按 pattern 长度把 lane 拉伸到顶住两端（第 7 轮）。
double PatternEditorWindow::PatternEditorComponent::GetPixelsPerBeat() const noexcept
{
    const double pattern_length = _model.GetPatternLoopLength (_clip_id);
    if (pattern_length <= 0.0)
        return 48.0;
    const int left_panel = 160;
    const int lane_width = juce::jmax (200, getWidth() - left_panel - 6);
    return (double) lane_width / pattern_length;
}

void PatternEditorWindow::PatternEditorComponent::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(), kBackgroundColour());

    const auto tracks = _model.GetPatternTracks (_clip_id);
    if (! tracks.isValid())
        return;

    const double pattern_length = _model.GetPatternLoopLength (_clip_id);
    const int num_tracks = tracks.getNumChildren();
    const int total_height = num_tracks * kLaneHeight;

    const int left_panel = 160;
    const int content_top = 118;
    const auto lanes_rect = juce::Rectangle<int> (left_panel, content_top,
                                                  getWidth() - left_panel - 6, total_height);
    const double ppb = GetPixelsPerBeat();

    //==========================================================================
    // 第 101 轮（用户"把剩下的做完"②）：嵌套片段也享受主界面同款播放头特效。
    // 与时间线同一套**纯几何无状态**实现（触碰瞬态 / 3 拍白色拖影 / 右侧照亮 /
    // 离开缓出 + 暂停 1.4s 缓出），ScopedSaveState + reduceClipRegion 隔离。
    //==========================================================================
    const bool pe_playing = _engine.IsPlaying() || _engine.IsAuditioning();
    double ph_rel = -1.0;
    float hold_fade = 1.0f;
    if (pe_playing)
    {
        const auto pat_clip = _model.GetClip (_clip_id);
        const double pat_start = pat_clip.isValid()
                                     ? (double) pat_clip.getProperty (kPropClipStartBeat)
                                     : 0.0;
        const double rel = _engine.GetPlayheadBeats() - pat_start;
        if (rel >= 0.0 && rel <= pattern_length + 4.0)
            ph_rel = rel;
    }
    else if (_fx_stop_ms > 0.0)
    {
        // 暂停后 1.4s 内继续画（缓出）——与主界面时间线同一参数。
        const double now_ms = juce::Time::getMillisecondCounterHiRes();
        hold_fade = (float) std::exp (- (now_ms - _fx_stop_ms) / 700.0);
        const auto pat_clip = _model.GetClip (_clip_id);
        const double pat_start = pat_clip.isValid()
                                     ? (double) pat_clip.getProperty (kPropClipStartBeat)
                                     : 0.0;
        const double rel = _engine.GetPlayheadBeats() - pat_start;
        if (hold_fade > 0.01f && rel >= 0.0 && rel <= pattern_length + 4.0)
            ph_rel = rel;
    }

    // 第 99 轮：左栏迷你轨道列表已换成真正的 TrackRowComponent 行
    //（见 RebuildTrackHeaderRows）—— 这里不再手绘，避免两套视觉不同步。

    // 迷你时间线（右）。
    for (int i = 0; i < num_tracks; ++i)
    {
        const auto track = tracks.getChild (i);
        const auto lane = juce::Rectangle<int> (lanes_rect.getX(), content_top + i * kLaneHeight,
                                                lanes_rect.getWidth(), kLaneHeight);
        g.setColour (i % 2 == 0 ? kLaneColourA() : kLaneColourB());
        g.fillRect (lane);
        g.setColour (kLaneBorderColour());
        g.drawHorizontalLine (lane.getBottom(), (float) lane.getX(), (float) lane.getRight());

        // 网格。
        g.setColour (august::ui::Theme::Current().grid_line);
        const double grid_unit = _model.GetGridUnitBeats();
        for (double beat = 0.0; beat < pattern_length; beat += grid_unit)
        {
            const int x = lane.getX() + (int) (beat * ppb);
            if (x >= lane.getRight())
                break;
            g.drawVerticalLine (x, (float) lane.getY(), (float) lane.getBottom());
        }

        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;

        //==========================================================================
        // 第 118 轮（用户："pattern 里开鼓机模式就是网格在 pattern 里的那个轨道上显示"）：
        // 与主界面同一套语义 —— 一行格子只记"什么时候触发 + 多响"，
        // 触发的是这条轨固定音高的 MIDI，走它自己的节点图。
        //==========================================================================
        if (FindDrumClipInPatternTrack (track) > 0)
        {
            const int pitch = _model.GetTrackDrumPitch ((int) track.getProperty (kPropTrackId));
            const double step = juce::jmax (1.0e-4, _model.GetGridUnitBeats());
            const int cols = (int) std::ceil (pattern_length / step);
            const int col_w = juce::jmax (1, (int) std::lround (step * ppb));
            const auto& t = august::ui::Theme::Current();

            // 先铺底，避免片段色块透上来。
            g.setColour (t.canvas_bg);
            g.fillRect (lane.reduced (0, 1));

            juce::RectangleList<int> empty_rects;
            std::vector<std::pair<int, double>> lit;   // (列, 力度)
            for (const auto& clip : clips)
            {
                const auto notes = clip.getChildWithName (kNodeNotes);
                if (! notes.isValid())
                    continue;
                for (const auto& note : notes)
                {
                    // 第 129 轮：一个音符就是一格（不再要求音高等于当前鼓机键）
                    juce::ignoreUnused (pitch);
                    const double start = (double) note.getProperty (juce::Identifier ("startBeat"));
                    const int col = (int) std::lround (start / step);
                    if (col < 0 || col >= cols)
                        continue;
                    lit.emplace_back (col, (double) note.getProperty (juce::Identifier ("velocity"), 0.8));
                }
            }

            for (int col = 0; col < cols; ++col)
            {
                const int x = lane.getX() + (int) std::lround ((double) col * step * ppb);
                if (x >= lane.getRight())
                    break;
                const auto cell = juce::Rectangle<int> (x + 1, lane.getY() + 4,
                                                        juce::jmax (2, col_w - 2),
                                                        lane.getHeight() - 9);
                if (col % 4 == 0)
                {
                    g.setColour (t.accent.withAlpha (0.10f));
                    g.fillRect (cell);
                }
                empty_rects.add (cell);
            }
            g.setColour (t.grid_line.withAlpha (0.45f));
            g.fillRectList (empty_rects);

            for (const auto& item : lit)
            {
                const int x = lane.getX() + (int) std::lround ((double) item.first * step * ppb);
                const auto cell = juce::Rectangle<int> (x + 1, lane.getY() + 4,
                                                        juce::jmax (2, col_w - 2),
                                                        lane.getHeight() - 9);
                // 亮度表示力度（与主界面一致）。
                g.setColour (t.accent.withAlpha ((float) juce::jlimit (0.35, 1.0, item.second)));
                g.fillRect (cell);
            }
            continue;   // 鼓机轨不画片段色块
        }

        for (const auto& clip : clips)
        {
            const double start_beat = (double) clip.getProperty (kPropClipStartBeat);
            const double length_beats = (double) clip.getProperty (kPropClipLengthBeats);
            const auto clip_rect = juce::Rectangle<int> (
                lane.getX() + (int) (start_beat * ppb),
                lane.getY() + 4,
                juce::jmax (8, (int) (length_beats * ppb)),
                kLaneHeight - 8);

            const auto colour = juce::Colour ((juce::uint32) (int) track.getProperty (kPropTrackColour));
            g.setColour (colour.withAlpha (0.6f));
            g.fillRect (clip_rect);
            g.setColour (colour.brighter());
            g.drawRect (clip_rect);

            g.setColour (august::ui::Theme::ReadableTextOn (
                colour.withAlpha (0.6f).overlaidWith (august::ui::Theme::Current().canvas_bg)));
            g.setFont (august::ui::UiFontOptions (10.0f));

            const auto track_type = (TrackType) (int) track.getProperty (kPropTrackType);
            if (track_type == TrackType::kInstrument)
            {
                // 乐器轨：显示音符迷你条。
                const auto notes = clip.getChildWithName (kNodeNotes);
                if (notes.isValid())
                {
                    for (const auto& note : notes)
                    {
                        const double note_start = (double) note.getProperty (
                            juce::Identifier ("startBeat"));
                        const double note_length = (double) note.getProperty (
                            juce::Identifier ("lengthBeats"));
                        const int pitch = (int) note.getProperty (juce::Identifier ("pitch"));
                        const auto note_rect = juce::Rectangle<int> (
                            clip_rect.getX() + (int) (note_start * ppb),
                            clip_rect.getY() + juce::jlimit (0, kLaneHeight - 12,
                                                             (96 - pitch) * 2),
                            juce::jmax (3, (int) (note_length * ppb)),
                            6);
                        g.setColour (august::ui::Theme::ReadableTextOn (colour));
                        g.fillRect (note_rect);
                    }
                }
                g.setColour (august::ui::Theme::ReadableTextOn (colour).withAlpha (0.7f));
                g.drawText (juce::String (u8"MIDI（双击：钢琴窗）"), clip_rect.reduced (4, 0),
                            juce::Justification::centredLeft);
            }
            else if (track_type == TrackType::kAutomation)
            {
                // 自动化片段（第 10 轮）：绿色 + 曲线预览 + 目标标签。
                const int a_clip_id = (int) clip.getProperty (kPropClipId);
                const auto points = _model.GetAutomationPoints (a_clip_id);
                const int curve_mode = _model.GetAutomationCurveMode (a_clip_id);
                // 第 158 轮：预览曲线带每段张力（与编辑器求值同源）。
                std::vector<august::AutomationKey> auto_keys;
                for (const auto& info : _model.GetAutomationKeyInfos (a_clip_id))
                    auto_keys.push_back ({ info.beat, info.value, info.tension });
                g.setColour (juce::Colour (0x6648b04a));   // theme-ok: 自动化片段识别色
                g.fillRect (clip_rect);
                g.setColour (juce::Colour (0xff48b04a));   // theme-ok: 自动化片段识别色
                g.drawRect (clip_rect);
                if (points.size() >= 2)
                {
                    juce::Path path;
                    constexpr int kSamples = 32;
                    const int lane_top = clip_rect.getY() + 6;
                    const int lane_bottom = clip_rect.getBottom() - 6;
                    for (int s = 0; s <= kSamples; ++s)
                    {
                        const double rel_beat = length_beats * s / kSamples;
                        const double value = ProjectModel::EvaluateAutomationKeys (
                            curve_mode, auto_keys, rel_beat);
                        const float x = (float) (clip_rect.getX() + rel_beat * ppb);
                        const float y = (float) (lane_bottom - value * (lane_bottom - lane_top));
                        if (s == 0)
                            path.startNewSubPath (x, y);
                        else
                            path.lineTo (x, y);
                    }
                    g.setColour (juce::Colour (0xff6fcf6f));   // theme-ok: 自动化曲线识别色
                    g.strokePath (path, juce::PathStrokeType (1.5f));
                }
                const juce::String target = _model.GetAutomationTarget (a_clip_id);
                g.setColour (august::ui::Theme::ReadableTextOn (
                    juce::Colour (0x6648b04a).overlaidWith (august::ui::Theme::Current().canvas_bg)));
                g.setFont (august::ui::UiFontOptions (10.0f));
                g.drawText (target.isNotEmpty() ? target
                                : juce::String (u8"自动化（未绑定）"),
                            clip_rect.reduced (4, 0), juce::Justification::centredLeft);
            }
            else
            {
                g.drawText (clip.getProperty (kPropClipFileName).toString(),
                            clip_rect.reduced (4, 0), juce::Justification::centredLeft);
            }

            //----------------------------------------------------------------------
            // 第 101 轮：播放头经过特效（与主界面时间线同一套参数与纪律）。
            //----------------------------------------------------------------------
            if (ph_rel >= 0.0 && clip_rect.getWidth() >= 2)
            {
                const int cright = clip_rect.getRight();
                const int cleft = clip_rect.getX();
                const double cend = start_beat + length_beats;
                // 播放头像素 = lane.x + ph_rel*ppb（ph_rel 是 pattern 内相对拍位）。
                // 离开片段时会被改写成片段右端（拖影停在那），所以不能 const。
                int trail_x = juce::jlimit (cleft, cright,
                    lanes_rect.getX() + (int) juce::jlimit (-1.0e6, 1.0e6, ph_rel * ppb));
                float fade = hold_fade;
                if (ph_rel >= cend)
                {
                    trail_x = cright;
                    fade *= (float) std::exp (- (ph_rel - cend) / 0.45);
                }
                if (fade > 0.01f)
                {
                    const float flash = 0.34f
                        * (float) std::exp (- (juce::jmax (0.0, ph_rel - start_beat)) / 0.55)
                        * fade;

                    juce::Graphics::ScopedSaveState fx (g);
                    g.reduceClipRegion (clip_rect);
                    // 第 176 轮：浅色主题下白色拖影看不见，改用主题主文字色。
                    const juce::Colour white (august::ui::Theme::Current().text);

                    // ① 拖影：播放头前 3 拍，远端全透明。
                    const double trail_beats = 3.0;
                    int trail_left = cleft;
                    if (ph_rel < cend)
                        trail_left = juce::jmax (cleft, trail_x - (int) (trail_beats * ppb));
                    const int trail_w = trail_x - trail_left;
                    if (trail_w > 1)
                    {
                        juce::ColourGradient gr (white.withAlpha (0.0f * fade),
                                                 (float) trail_left, 0.0f,
                                                 white.withAlpha (0.42f * fade),
                                                 (float) trail_x, 0.0f, false);
                        g.setGradientFill (gr);
                        g.fillRect (trail_left, clip_rect.getY(), trail_w,
                                    clip_rect.getHeight());
                    }

                    // ② 照亮：右侧 40px。
                    const int glow_w = juce::jmin (40, cright - trail_x);
                    if (glow_w > 1)
                    {
                        juce::ColourGradient gr (white.withAlpha (0.20f * fade),
                                                 (float) trail_x, 0.0f,
                                                 white.withAlpha (0.0f),
                                                 (float) (trail_x + glow_w), 0.0f, false);
                        g.setGradientFill (gr);
                        g.fillRect (trail_x, clip_rect.getY(), glow_w,
                                    clip_rect.getHeight());
                    }

                    // ③ 触碰瞬态。
                    if (flash > 0.004f)
                    {
                        g.setColour (white.withAlpha (flash));
                        g.fillRect (clip_rect);
                    }
                }
            }
        }
    }

    //==========================================================================
    // 第 164 轮（用户："让我可以从文件管理器拖进 pattern 内的轨道"）：
    // 拖放悬停的行高亮 + 落点竖线（告诉用户会插在哪一拍）。
    //
    // 必须画在**所有 lane 内容之后**：鼓机分支为了不透明会先铺一层 canvas_bg，
    // 画在循环开头的高亮会被它整块盖掉（截图里"看不出高亮"就是这个）。
    //==========================================================================
    if (_drop_lane_index >= 0 && _drop_lane_index < num_tracks)
    {
        const auto& th = august::ui::Theme::Current();
        const auto lane = juce::Rectangle<int> (lanes_rect.getX(),
                                                content_top + _drop_lane_index * kLaneHeight,
                                                lanes_rect.getWidth(), kLaneHeight);
        g.setColour (th.accent.withAlpha (0.16f));
        g.fillRect (lane);
        g.setColour (th.accent.withAlpha (0.85f));
        g.drawRect (lane, 1);
        const int drop_x = lane.getX() + (int) std::lround (_drop_beat * ppb);
        g.setColour (th.accent);
        g.fillRect (juce::Rectangle<int> (juce::jlimit (lane.getX(), lane.getRight() - 3,
                                                        drop_x - 1),
                                          lane.getY() + 2, 2, lane.getHeight() - 4));
    }

    // pattern 结束线（固定长度）。
    const int loop_x = lanes_rect.getX() + (int) (pattern_length * ppb);
    g.setColour (august::ui::Theme::Current().warning.withAlpha (0.65f));
    g.drawVerticalLine (loop_x, (float) lanes_rect.getY(), (float) lanes_rect.getBottom());

    // 播放头（第 7 轮）：播放/试听中显示 pattern 内相对位置。
    if (_engine.IsPlaying() || _engine.IsAuditioning())
    {
        const auto clip = _model.GetClip (_clip_id);
        const double clip_start = clip.isValid()
                                      ? (double) clip.getProperty (kPropClipStartBeat)
                                      : 0.0;
        const double relative = _engine.GetPlayheadBeats() - clip_start;
        if (relative >= 0.0 && relative <= pattern_length)
        {
            const int px = lanes_rect.getX() + (int) (relative * ppb);
            g.setColour (august::ui::Theme::Current().accent);
            g.drawVerticalLine (px, (float) lanes_rect.getY(), (float) lanes_rect.getBottom());
        }
    }
}

int PatternEditorWindow::PatternEditorComponent::GetSingleClipId (const juce::ValueTree& track)
{
    return august::GetSingleClipId (track);
}

int PatternEditorWindow::PatternEditorComponent::HitTestNestedClip (const juce::ValueTree& track,
                                                                    double beat) const
{
    const auto clips = track.getChildWithName (kNodeClips);
    if (! clips.isValid())
        return -1;
    for (const auto& clip : clips)
    {
        const double start = (double) clip.getProperty (kPropClipStartBeat);
        const double length = (double) clip.getProperty (kPropClipLengthBeats);
        if (beat >= start && beat < start + length)
            return (int) clip.getProperty (kPropClipId);
    }
    return -1;
}

void PatternEditorWindow::PatternEditorComponent::DeleteNestedClip (int pattern_track_id, int clip_id)
{
    _engine.UnloadAudioClip (clip_id);
    _model.RemoveClip (clip_id);
    if (_selected_pattern_track_id == pattern_track_id)
        repaint();
}

void PatternEditorWindow::PatternEditorComponent::mouseDown (const juce::MouseEvent& event)
{
    // 第 164 轮：点一下轨道区就把键盘焦点收回来 —— 否则焦点还在"循环长度"输入框里，
    // Ctrl+C / Ctrl+V 会被 TextEditor 吃掉，用户会觉得"快捷键没反应"。
    grabKeyboardFocus();

    const auto tracks = _model.GetPatternTracks (_clip_id);
    if (! tracks.isValid())
        return;

    const int lane_index = LaneIndexAtY (event.position.y);
    if (lane_index < 0 || lane_index >= tracks.getNumChildren())
        return;

    const auto track = tracks.getChild (lane_index);
    const int pattern_track_id = (int) track.getProperty (kPropTrackId);
    _selected_pattern_track_id = pattern_track_id;
    repaint();

    const double beat = (event.position.x - 160.0) / GetPixelsPerBeat();
    const auto track_type = (TrackType) (int) track.getProperty (kPropTrackType);
    const int hit_clip_id = HitTestNestedClip (track, beat);
    // 第 164 轮：Ctrl+C 复制"鼠标按下的那个片段"（pattern 内没有多选概念）。
    _selected_pattern_clip_id = hit_clip_id;

    // 第 118 轮：鼓机轨 —— 左键点格子放下 / 熄灭（与主界面同一动作）。
    if (! event.mods.isPopupMenu() && event.mods.isLeftButtonDown()
        && FindDrumClipInPatternTrack (track) > 0)
    {
        const double step = juce::jmax (1.0e-4, _model.GetGridUnitBeats());
        const double snapped = std::floor (juce::jmax (0.0, beat) / step) * step;
        const int pitch = _model.GetTrackDrumPitch (pattern_track_id);

        int existing = -1;
        double existing_velocity = 0.8;
        for (const auto& clip : track.getChildWithName (kNodeClips))
        {
            const auto notes = clip.getChildWithName (kNodeNotes);
            if (! notes.isValid())
                continue;
            for (const auto& note : notes)
            {
                juce::ignoreUnused (pitch);
                const double start = (double) note.getProperty (juce::Identifier ("startBeat"));
                if (std::abs (start - snapped) < step * 0.45)
                {
                    existing = (int) note.getProperty (juce::Identifier ("id"));
                    existing_velocity = (double) note.getProperty (juce::Identifier ("velocity"), 0.8);
                }
            }
        }

        _model.BeginUndoTransactionIfIdle (juce::String (u8"鼓机格子"));
        if (existing > 0)
        {
            const int clip_id = GetSingleClipId (track);
            if (clip_id > 0)
                _model.RemoveNote (clip_id, existing);
        }
        else if (const int clip_id = GetSingleClipId (track); clip_id > 0)
        {
            _model.AddNote (clip_id, pitch, snapped, step * 0.9, existing_velocity, true);
        }

        repaint();
        return;
    }

    if (event.mods.isPopupMenu())
    {
        // 第 106 轮：记下点击拍位（菜单里的"在点击处切开片段"用它）。
        _context_menu_beat = juce::jmax (0.0, SnapBeatToGrid (beat));
        // 右键：命中片段显示片段菜单 + 轨道菜单。
        ShowTrackContextMenu (pattern_track_id, hit_clip_id);
        return;
    }

    if (! event.mods.isLeftButtonDown())
        return;

    // 双击自动化片段：打开曲线编辑器（第 10 轮）。
    if (track_type == TrackType::kAutomation && hit_clip_id > 0 && event.getNumberOfClicks() >= 2)
    {
        if (OnOpenAutomationEditor)
            OnOpenAutomationEditor (pattern_track_id, hit_clip_id);
        return;
    }

    // 自动化轨空白处：创建自动化片段并打开编辑器（第 10 轮）。
    if (track_type == TrackType::kAutomation && hit_clip_id <= 0)
    {
        const double snapped_beat = juce::jmax (0.0, SnapBeatToGrid (beat));
        const double length = _model.GetPatternLoopLength (_clip_id);
        const int new_clip_id = _model.AddAutomationClipToPattern (
            _clip_id, pattern_track_id, snapped_beat, length);
        if (new_clip_id > 0 && OnOpenAutomationEditor)
            OnOpenAutomationEditor (pattern_track_id, new_clip_id);
        return;
    }

    // 双击乐器轨：打开钢琴窗（第 11 轮修复：必须传嵌套轨道 id——
    // 预览/试听经嵌套轨自己的 MidiIn 链发声；传 pattern 轨道 id 会静音）。
    if (track_type == TrackType::kInstrument && event.getNumberOfClicks() >= 2)
    {
        const int clip_id = GetSingleClipId (track);
        if (clip_id > 0 && OnOpenPianoRoll)
        {
            OnOpenPianoRoll (pattern_track_id, clip_id);
            return;
        }
    }

    // 双击音频片段：打开波形编辑器（第 94 轮，用户 3）。
    // Shift+双击 = 更换该片段的音频文件（保留原来的行为，不丢功能）。
    if (track_type == TrackType::kAudio && hit_clip_id > 0 && event.getNumberOfClicks() >= 2
        && ! event.mods.isShiftDown() && OnOpenAudioClipEditor)
    {
        OnOpenAudioClipEditor (hit_clip_id);
        return;
    }

    // 双击音频片段（Shift）：更换该片段文件。
    if (track_type == TrackType::kAudio && hit_clip_id > 0 && event.getNumberOfClicks() >= 2)
    {
        auto chooser = std::make_unique<juce::FileChooser> (
            "Choose audio file",
            juce::File::getSpecialLocation (juce::File::userHomeDirectory),
            "*.wav;*.mp3;*.flac;*.ogg");
        auto* chooser_ptr = chooser.get();
        _pending_choosers.push_back (std::move (chooser));

        chooser_ptr->launchAsync (juce::FileBrowserComponent::openMode,
                                  [this, hit_clip_id] (const juce::FileChooser& fc)
                                  {
                                      const auto file = fc.getResult();
                                      if (! file.exists())
                                      {
                                          august::ClearChoosersLater (this, _pending_choosers);
                                          return;
                                      }

                                      _engine.UnloadAudioClip (hit_clip_id);
                                      auto clip = _model.GetClip (hit_clip_id);
                                      if (clip.isValid())
                                      {
                                          clip.setProperty (kPropClipFilePath,
                                                            file.getFullPathName(), nullptr);
                                          clip.setProperty (kPropClipFileName,
                                                            file.getFileName(), nullptr);
                                      }
                                      const double length_seconds =
                                          _engine.LoadAudioClip (hit_clip_id,
                                                                 file.getFullPathName());
                                      if (length_seconds <= 0.0)
                                      {
                                          juce::AlertWindow::showMessageBoxAsync (
                                              juce::MessageBoxIconType::WarningIcon,
                                              juce::String (u8"加载音频失败"),
                                              _engine.GetLastLoadError().isNotEmpty()
                                                  ? _engine.GetLastLoadError()
                                                  : "Unable to load the selected audio file.");
                                      }
                                      august::ClearChoosersLater (this, _pending_choosers);
                                  });
        return;
    }

    // 音频轨空白处：新建音频片段（多片段，第 7 轮）。
    // 第 8 轮：片段按音频原始长度（不顶满 pattern）；起点吸附网格。
    if (track_type == TrackType::kAudio && hit_clip_id <= 0)
    {
        const double snapped_beat = juce::jmax (0.0, SnapBeatToGrid (beat));
        auto chooser = std::make_unique<juce::FileChooser> (
            "Choose audio file",
            juce::File::getSpecialLocation (juce::File::userHomeDirectory),
            "*.wav;*.mp3;*.flac;*.ogg");
        auto* chooser_ptr = chooser.get();
        _pending_choosers.push_back (std::move (chooser));

        chooser_ptr->launchAsync (juce::FileBrowserComponent::openMode,
                                  [this, pattern_track_id, snapped_beat] (const juce::FileChooser& fc)
                                  {
                                      const auto file = fc.getResult();
                                      if (file.exists())
                                      {
                                          const double default_length = 4.0;
                                          const int new_clip_id = _model.AddAudioClipToPattern (
                                              _clip_id, pattern_track_id, snapped_beat, default_length,
                                              file);
                                          if (new_clip_id > 0)
                                          {
                                              const double length_seconds =
                                                  _engine.LoadAudioClip (new_clip_id,
                                                                         file.getFullPathName());
                                              if (length_seconds > 0.0)
                                              {
                                                  // 按音频原始时长设置片段长度（第 8 轮：
                                                  // 不顶满 pattern；拉长 = 截断静音）。
                                                  const double length_beats =
                                                      length_seconds * _model.GetBpm() / 60.0;
                                                  _model.SetClipLengthBeats (new_clip_id,
                                                                             length_beats);
                                              }
                                          }
                                          repaint();
                                      }
                                      august::ClearChoosersLater (this, _pending_choosers);
                                  });
        return;
    }

    // 音频片段：开始拖拽（移动 或 右缘改长；第 8 轮）。
    if (track_type == TrackType::kAudio && hit_clip_id > 0)
    {
        _drag_clip_id = hit_clip_id;
        _drag_track_id = pattern_track_id;
        _drag_start_beat = beat;
        const auto clips_node = track.getChildWithName (kNodeClips);
        for (const auto& clip : clips_node)
        {
            if ((int) clip.getProperty (kPropClipId) == hit_clip_id)
            {
                _clip_original_start = (double) clip.getProperty (kPropClipStartBeat);
                _clip_original_length = (double) clip.getProperty (kPropClipLengthBeats);
                break;
            }
        }

        // 右缘 6px 内 = 改长（截断语义：多出的部分不发声）。
        const double edge_beat = _clip_original_start + _clip_original_length;
        _drag_mode = beat >= edge_beat - 0.125 ? DragMode::kResize : DragMode::kMove;

        // 第 106 轮：一次拖动 = 一步撤销（旧实现每个鼠标事件都进 UndoManager，
        // 既慢又会把撤销栈塞满）。
        _model.BeginUndoTransactionIfIdle (u8"拖动 pattern 片段");
    }
}

void PatternEditorWindow::PatternEditorComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (_drag_clip_id <= 0)
        return;

    const double current_beat = (event.position.x - 160.0) / GetPixelsPerBeat();
    const bool snap_enabled = ! event.mods.isShiftDown();

    if (_drag_mode == DragMode::kMove)
    {
        const double delta = current_beat - _drag_start_beat;
        double new_start = _clip_original_start + delta;
        // 第 8 轮：拖拽吸附网格（按住 Shift 自由）。
        if (snap_enabled)
            new_start = SnapBeatToGrid (new_start);
        new_start = juce::jmax (0.0, new_start);

        // 第 106 轮：值没变就别写模型（写一次 = 一次快照重建，80% 的鼠标事件
        // 在吸附网格下算出来的位置是同一个值）。这是"拖片段卡"的主要来源。
        const auto live = _model.GetClip (_drag_clip_id);
        const double live_start = live.isValid()
                                      ? (double) live.getProperty (kPropClipStartBeat, -1.0)
                                      : -1.0;
        if (std::abs (live_start - new_start) > 1.0e-9)
            _model.SetClipStartBeat (_drag_clip_id, new_start);
    }
    else if (_drag_mode == DragMode::kResize)
    {
        // 改长 = 截断/扩展（不倍速）：多出的部分不发声（引擎按缓冲末尾静音）。
        double new_length = juce::jmax (0.25, _clip_original_length
                                               + (current_beat - _drag_start_beat));
        if (snap_enabled)
        {
            new_length = juce::jmax (0.25,
                                     SnapBeatToGrid (_clip_original_start + new_length)
                                         - _clip_original_start);
        }
        const auto live = _model.GetClip (_drag_clip_id);
        const double live_len = live.isValid()
                                    ? (double) live.getProperty (kPropClipLengthBeats, -1.0)
                                    : -1.0;
        if (std::abs (live_len - new_length) > 1.0e-9)
            _model.SetClipLengthBeats (_drag_clip_id, new_length);
    }
    repaint();
}

void PatternEditorWindow::PatternEditorComponent::mouseUp (const juce::MouseEvent&)
{
    _drag_clip_id = -1;
    _drag_track_id = -1;
    _drag_mode = DragMode::kNone;
}

// 吸附网格（第 8 轮：pattern 内片段/音符吸附用）。
double PatternEditorWindow::PatternEditorComponent::SnapBeatToGrid (double beat) const
{
    const double unit = _model.GetGridUnitBeats();
    return std::round (beat / unit) * unit;
}

void PatternEditorWindow::PatternEditorComponent::AddTrack (TrackType type)
{
    int new_track_id = -1;
    if (type == TrackType::kInstrument)
    {
        // 乐器轨：创建嵌套轨道 + 覆盖 pattern 长度的 MIDI 片段。
        new_track_id = _model.AddPatternInstrumentTrack (_clip_id);
        if (new_track_id > 0)
        {
            const double length = _model.GetPatternLoopLength (_clip_id);
            _model.AddMIDIClipToPattern (_clip_id, new_track_id, 0.0, length);
        }
    }
    else if (type == TrackType::kAutomation)
    {
        // 自动化轨（第 10 轮）：与外部自动化轨规格一致。
        new_track_id = _model.AddPatternAutomationTrack (_clip_id);
    }
    else
    {
        new_track_id = _model.AddPatternAudioTrack (_clip_id);
    }

    //==========================================================================
    // 第 100 轮（用户第 8 项）："所有内部轨道的默认出口不是 MasterBus 而是这个组
    //（当然不能完全固定要让用户能修改）"—— 新轨默认路由到 pattern 的关联组；
    // 之后仍可在节点图里改路由。
    //==========================================================================
    if (new_track_id > 0 && type != TrackType::kAutomation)
    {
        const int group_id = _model.GetPatternGroupId (_clip_id);
        if (group_id > 0)
            RoutePatternTrackToGroup (new_track_id, group_id);
    }
    repaint();
}

//==============================================================================
// 第 100 轮：把 pattern 内轨道的输出节点路由到指定组。
// 图不存在时 GetOrCreateTrackGraph 会建默认图（含 TrackAudioOut）；
// 组是混音实体（GroupAudioIn/Out），引擎按模型路由目标建连线。
//==============================================================================
void PatternEditorWindow::PatternEditorComponent::RoutePatternTrackToGroup (
    int pattern_track_id, int group_id)
{
    auto& graph = _model.GetOrCreateTrackGraph (pattern_track_id);
    for (const auto& entry : graph.GetNodes())
    {
        if (entry.second.type != august::MixNodeType::kTrackAudioOut)
            continue;
        const auto err = _model.SetNodeRouteTargets (pattern_track_id, entry.first, { group_id });
        if (! err.isEmpty())
            std::printf ("[pattern] route to group failed: %s\n", err.toRawUTF8());
        return;
    }
}

void PatternEditorWindow::PatternEditorComponent::DeleteSelectedTrack()
{
    if (_selected_pattern_track_id >= 0)
    {
        // 先卸载该轨道所有片段的解码数据。
        const auto track = _model.GetPatternTrack (_clip_id, _selected_pattern_track_id);
        const auto clips = track.getChildWithName (kNodeClips);
        if (clips.isValid())
        {
            for (const auto& clip : clips)
                _engine.UnloadAudioClip ((int) clip.getProperty (kPropClipId));
        }
        _model.RemovePatternTrack (_clip_id, _selected_pattern_track_id);
        _selected_pattern_track_id = -1;
        repaint();
    }
}

void PatternEditorWindow::PatternEditorComponent::ShowTrackContextMenu (int pattern_track_id,
                                                                        int hit_clip_id)
{
    const auto track = _model.GetPatternTrack (_clip_id, pattern_track_id);
    if (! track.isValid())
        return;

    const auto track_type = (TrackType) (int) track.getProperty (kPropTrackType);
    const bool muted = _model.IsPatternTrackMuted (_clip_id, pattern_track_id);
    const bool soloed = _model.IsPatternTrackSoloed (_clip_id, pattern_track_id);
    // 第 10 轮：路由 = 该轨节点图 TrackAudioOut 的节点级路由目标（与外部轨道一致）。
    const auto* graph = _model.GetTrackGraph (pattern_track_id);
    std::vector<int> current_targets;
    const MixNodeID out_node = graph != nullptr ? graph->GetOutputNode() : kInvalidNodeID;
    if (graph != nullptr && out_node != kInvalidNodeID)
    {
        const auto& node_targets = graph->GetNodeRouteTargets (out_node);
        current_targets.insert (current_targets.end(), node_targets.begin(), node_targets.end());
    }
    const auto all_group_ids = _model.GetGroupIds();

    juce::PopupMenu menu;

    // 第 125 轮：与主界面一致 —— 鼓机由**片段**决定，不再整轨切换。
    // 第 125 轮修正：pattern 里的音频片段同样可以转（用户反馈"audio 无法转换"）。
    if ((track_type == TrackType::kInstrument || track_type == TrackType::kAudio)
        && hit_clip_id > 0)
    {
        const bool drum = _model.IsDrumClip (hit_clip_id);
        menu.addItem (60, drum ? juce::String (u8"取消鼓机片段")
                               : juce::String (u8"转为鼓机片段"),
                      true, drum);
        menu.addSeparator();
    }

    // 自动化片段（第 10 轮规格）：菜单顶部列出最近操作的 3 个控件快速绑定。
    if (track_type == TrackType::kAutomation && hit_clip_id > 0)
    {
        const auto& recent = RecentAutomationTargets::Get();
        if (recent.empty())
            menu.addItem (50, juce::String (u8"（暂无最近控件）"), false);
        else
        {
            for (int i = 0; i < (int) recent.size(); ++i)
                menu.addItem (50 + i, juce::String (u8"绑定到：") + recent[(size_t) i].display_name,
                              true, false);
        }
        menu.addItem (12, juce::String (u8"打开自动化编辑器"));
        menu.addItem (11, juce::String (u8"删除片段"));
        menu.addSeparator();
    }
    else
    {
        if (hit_clip_id > 0 && track_type == TrackType::kAudio)
        {
            // 第 106 轮（用户："让我能切割 pattern 里的片段"）：切开点 = 右键点击处。
            menu.addItem (14, juce::String (u8"在点击处切开片段"));
            menu.addItem (10, juce::String (u8"删除片段"));
            // 第 12 轮：pattern 内音频片段可复制（复制到原片段右侧，重新解码）。
            menu.addItem (13, juce::String (u8"复制片段"));
        }
        if (track_type != TrackType::kAutomation)
            menu.addItem (9, juce::String (u8"打开混音图…"));   // 第 10 轮：独立混音图编辑器

        //==========================================================================
        // 第 164 轮：跨窗口复制/粘贴（剪贴板是工程级的，与主时间线共享）。
        // 于是"在主界面复制片段 → 打开 pattern → 右键轨道 → 在点击处粘贴"成立。
        //==========================================================================
        menu.addSeparator();
        if (hit_clip_id > 0)
            menu.addItem (15, juce::String (u8"复制片段到剪贴板"));
        menu.addItem (16, juce::String (u8"在点击处粘贴"), ClipClipboard::HasContent());
    }
    menu.addItem (1, juce::String (u8"重命名…"));
    menu.addItem (2, juce::String (u8"更改颜色…"));
    menu.addSeparator();
    menu.addItem (4, juce::String (u8"静音"), true, muted);
    menu.addItem (5, juce::String (u8"独奏"), true, soloed);
    // 第 10 轮：发送至外部 Group（100 = Master 清空；101+i = 第 i 个组，可多选）。
    // 音频/乐器轨都支持（与外部轨道一致：TrackAudioOut 节点级路由目标）。
    if (track_type == TrackType::kAudio || track_type == TrackType::kInstrument)
    {
        juce::PopupMenu route_menu;
        route_menu.addItem (100, juce::String (u8"Master Bus（清空）"), true, current_targets.empty());
        route_menu.addSeparator();
        for (int i = 0; i < (int) all_group_ids.size(); ++i)
        {
            const int g = all_group_ids[i];
            const bool checked = std::find (current_targets.begin(), current_targets.end(), g)
                                 != current_targets.end();
            route_menu.addItem (101 + i,
                                juce::String (u8"组 ") + juce::String (g)
                                    + " (" + _model.GetGroupName (g) + ")",
                                true, checked);
        }
        menu.addSubMenu (juce::String (u8"路由到组…"), route_menu);
    }
    menu.addSeparator();
    menu.addItem (6, juce::String (u8"上移"));
    menu.addItem (7, juce::String (u8"下移"));
    if (track_type == TrackType::kInstrument)
        menu.addItem (3, juce::String (u8"打开钢琴窗"));
    menu.addSeparator();
    menu.addItem (8, juce::String (u8"删除轨道"));

    menu.showMenuAsync (juce::PopupMenu::Options(),
                        [this, pattern_track_id, hit_clip_id, track_type,
                         current_targets, all_group_ids, out_node] (int result)
                        {
                            if (result >= 100 && result < 100 + (int) all_group_ids.size() + 1)
                            {
                                std::vector<int> targets = current_targets;
                                if (result == 100)
                                    targets.clear();
                                else
                                {
                                    const int g = all_group_ids[result - 101];
                                    const auto it = std::find (targets.begin(), targets.end(), g);
                                    if (it == targets.end())
                                        targets.push_back (g);
                                    else
                                        targets.erase (it);
                                }
                                // 节点级路由目标（与主界面 TrackAudioOut 路由一致）。
                                if (out_node != kInvalidNodeID)
                                    _model.SetNodeRouteTargets (pattern_track_id, out_node, targets);
                                return;
                            }
                            if (result == 60)
                            {
                                const bool was = _model.IsDrumClip (hit_clip_id);
                                _model.BeginUndoTransactionIfIdle (juce::String (u8"鼓机片段"));
                                if (! was && _model.IsAudioClip (hit_clip_id))
                                {
                                    // 音频片段：原地转成 4 小节鼓机片段。
                                    const double four_bars =
                                        (double) _model.GetTimeSigNum() * 4.0
                                        / (double) juce::jmax (1, _model.GetTimeSigDen()) * 4.0;
                                    _model.ConvertAudioClipToDrumClip (hit_clip_id, four_bars);
                                    _model.SetTrackDrumMode (pattern_track_id, true);
                                    if (_model.GetNumNotes (hit_clip_id) == 0)
                                        _model.AddNote (hit_clip_id,
                                            _model.GetTrackDrumPitch (pattern_track_id),
                                            0.0, 0.25, 0.8, true);
                                    repaint();
                                    return;
                                }
                                _model.SetClipDrum (hit_clip_id, ! was);
                                // 轨道级标记只是给旧绘制路径做兼容（pattern 内的
                                // 格子仍按轨道判定），片段标记本身决定主界面的范围。
                                _model.SetTrackDrumMode (pattern_track_id, ! was);
                                repaint();
                                return;
                            }
                            if (result >= 50 && result < 53)
                            {
                                // 自动化片段：绑定最近控件。
                                const auto& recent = RecentAutomationTargets::Get();
                                const int idx = result - 50;
                                if (hit_clip_id > 0 && idx < (int) recent.size())
                                {
                                    const auto& entry = recent[(size_t) idx];
                                    _model.SetAutomationTarget (hit_clip_id, entry.target);
                                }
                                repaint();
                            }
                            else if (result == 12 && hit_clip_id > 0 && OnOpenAutomationEditor)
                            {
                                OnOpenAutomationEditor (pattern_track_id, hit_clip_id);
                            }
                            else if (result == 11 && hit_clip_id > 0)
                            {
                                DeleteNestedClip (pattern_track_id, hit_clip_id);
                            }
                            else if (result == 9 && OnOpenMixWindow)
                            {
                                OnOpenMixWindow (pattern_track_id);
                            }
                            else if (result == 14 && hit_clip_id > 0)
                            {
                                // 第 106 轮：在右键点击的拍位切开（切开后右半段
                                // 共享源片段的解码缓冲，否则没波形也不出声）。
                                const double cut_beat = _context_menu_beat;
                                const int right_id = _model.SplitAudioClip (hit_clip_id, cut_beat);
                                if (right_id > 0)
                                {
                                    _engine.CopyDecodedClipForSplit (hit_clip_id, right_id);
                                    // 片段属性变化会通过模型监听自动重建播放快照
                                    //（不需要在这里手动触发）。
                                }
                                else
                                {
                                    juce::AlertWindow::showMessageBoxAsync (
                                        juce::MessageBoxIconType::InfoIcon,
                                        juce::String (u8"无法切开"),
                                        juce::String (u8"切点必须落在片段内部，且两侧各留 "
                                                     u8"≥0.25 拍（在片段中段右键再试）。"));
                                }
                                repaint();
                            }
                            else if (result == 10 && hit_clip_id > 0)
                            {
                                DeleteNestedClip (pattern_track_id, hit_clip_id);
                            }
                            else if (result == 13 && hit_clip_id > 0)
                            {
                                // 第 12 轮：复制音频片段到原片段右侧（同文件重新解码）。
                                const auto src_clip = _model.GetClip (hit_clip_id);
                                if (src_clip.isValid())
                                {
                                    const juce::String path =
                                        src_clip.getProperty (kPropClipFilePath).toString();
                                    const double start = (double) src_clip.getProperty (kPropClipStartBeat);
                                    const double len = (double) src_clip.getProperty (kPropClipLengthBeats);
                                    const int new_id = _model.AddAudioClipToPattern (
                                        _clip_id, pattern_track_id, start + len, len,
                                        juce::File (path));
                                    if (new_id > 0 && path.isNotEmpty())
                                        _engine.LoadAudioClip (new_id, path);
                                    repaint();
                                }
                            }
                            else if (result == 15 && hit_clip_id > 0)
                            {
                                // 第 164 轮：复制到工程级剪贴板（主界面也能粘）。
                                CopyClipToSharedClipboard (hit_clip_id);
                            }
                            else if (result == 16)
                            {
                                // 第 164 轮：在右键点击的拍位粘贴剪贴板内容。
                                PasteClipboardInto (pattern_track_id, _context_menu_beat);
                            }
                            else if (result == 1)
                            {
                                const auto track = _model.GetPatternTrack (_clip_id, pattern_track_id);
                                if (! track.isValid())
                                    return;

                                auto* dialog = new juce::AlertWindow (
                                    juce::String (u8"重命名轨道"), "Enter a new track name:",
                                    juce::MessageBoxIconType::NoIcon);
                                dialog->addTextEditor (
                                    "name", track.getProperty (kPropTrackName).toString());
                                dialog->addButton ("OK", 1, juce::KeyPress (juce::KeyPress::returnKey));
                                dialog->addButton (juce::String (u8"取消"), 0, juce::KeyPress (juce::KeyPress::escapeKey));

                                juce::ModalComponentManager::Callback* callback =
                                    juce::ModalCallbackFunction::create (
                                        [this, pattern_track_id, dialog] (int dialog_result)
                                        {
                                            if (dialog_result == 1)
                                            {
                                                _model.SetPatternTrackName (
                                                    _clip_id, pattern_track_id,
                                                    dialog->getTextEditorContents ("name"));
                                            }
                                            delete dialog;
                                        });
                                dialog->enterModalState (true, callback, false);
                            }
                            else if (result == 2)
                            {
                                // 改颜色：与主轨道栏一致的调色板。
                                static const juce::Colour kPalette[] = {
                                    // theme-ok: 新建轨道取色板（数据色）
                                    juce::Colours::dodgerblue, juce::Colours::seagreen,
                                    juce::Colours::gold, juce::Colours::tomato,
                                    juce::Colours::mediumorchid, juce::Colours::cyan,
                                    juce::Colours::hotpink, juce::Colours::limegreen,
                                    juce::Colours::white, juce::Colours::silver
                                };
                                juce::PopupMenu colour_menu;
                                for (int i = 0; i < (int) juce::numElementsInArray (kPalette); ++i)
                                {
                                    colour_menu.addItem (i + 1, kPalette[i].toDisplayString (true),
                                                         true, false);
                                }
                                colour_menu.showMenuAsync (
                                    juce::PopupMenu::Options(),
                                    [this, pattern_track_id] (int colour_result)
                                    {
                                        if (colour_result > 0
                                            && colour_result <= (int) juce::numElementsInArray (kPalette))
                                        {
                                            _model.SetPatternTrackColour (
                                                _clip_id, pattern_track_id,
                                                (int) kPalette[colour_result - 1].getARGB());
                                        }
                                    });
                            }
                            else if (result == 3 && track_type == TrackType::kInstrument
                                     && OnOpenPianoRoll)
                            {
                                const auto track = _model.GetPatternTrack (_clip_id, pattern_track_id);
                                const int clip_id = GetSingleClipId (track);
                                if (clip_id > 0)
                                    OnOpenPianoRoll (pattern_track_id, clip_id);
                            }
                            else if (result == 4)
                            {
                                const bool now_muted =
                                    ! _model.IsPatternTrackMuted (_clip_id, pattern_track_id);
                                _model.SetPatternTrackMuted (_clip_id, pattern_track_id, now_muted);
                                if (now_muted)
                                    _model.SetPatternTrackSoloed (_clip_id, pattern_track_id, false);
                            }
                            else if (result == 5)
                            {
                                const bool now_soloed =
                                    ! _model.IsPatternTrackSoloed (_clip_id, pattern_track_id);
                                _model.SetPatternTrackSoloed (_clip_id, pattern_track_id, now_soloed);
                            }
                            else if (result == 6)
                            {
                                _model.MovePatternTrack (_clip_id, pattern_track_id, -1);
                            }
                            else if (result == 7)
                            {
                                _model.MovePatternTrack (_clip_id, pattern_track_id, 1);
                            }
                            else if (result == 8)
                            {
                                const auto track = _model.GetPatternTrack (_clip_id, pattern_track_id);
                                const auto clips = track.getChildWithName (kNodeClips);
                                if (clips.isValid())
                                {
                                    for (const auto& clip : clips)
                                        _engine.UnloadAudioClip ((int) clip.getProperty (kPropClipId));
                                }
                                _model.RemovePatternTrack (_clip_id, pattern_track_id);
                                _selected_pattern_track_id = -1;
                                repaint();
                            }
                        });
}

//==============================================================================
// 第 164 轮（用户三连）：
//   ① "pattern 内的鼓机只有第一个格子有声音"            → 引擎侧 Flatten 修好
//   ② "要能从文件管理器拖 midi/音频进 pattern 内的轨道"  → 本段
//   ③ "要能复制 pattern 外的片段，粘贴到 pattern 里的轨道" → 本段（共享剪贴板）
//
// 落点/判据/粘贴语义全部对齐主时间线：音频→音频轨、MIDI→乐器轨、
// 自动化→自动化轨；拖放位置吸附网格；粘贴保持片段间相对偏移。
//==============================================================================
int PatternEditorWindow::PatternEditorComponent::DebugGetNumLanes() const
{
    const auto tracks = _model.GetPatternTracks (_clip_id);
    return tracks.isValid() ? tracks.getNumChildren() : 0;
}

void PatternEditorWindow::PatternEditorComponent::DebugDropFilesOnLane (
    const juce::StringArray& files, int lane_index, double beat)
{
    // 换算成真实像素坐标，走 filesDropped 的完整路径（命中判定、类型过滤、
    // 解码、按音频真实长度改片段长度）—— 探针验证的必须是产品实际走的那段代码。
    const int y = 118 + lane_index * kLaneHeight + kLaneHeight / 2;
    const int x = (int) std::lround (160.0 + beat * GetPixelsPerBeat());
    filesDropped (files, x, y);
}

int PatternEditorWindow::PatternEditorComponent::LaneIndexAtY (double y) const
{
    // 必须 floor：y 在 lane 上方时 (int) 截断会得到 0，等于"误命中第一行"。
    return (int) std::floor ((y - 118.0) / (double) kLaneHeight);
}

bool PatternEditorWindow::PatternEditorComponent::isInterestedInFileDrag (
    const juce::StringArray& files)
{
    for (const auto& path : files)
        if (IsAudioFilePath (path) || IsMidiFilePath (path))
            return true;
    return false;
}

void PatternEditorWindow::PatternEditorComponent::fileDragEnter (const juce::StringArray& files,
                                                                int x, int y)
{
    fileDragMove (files, x, y);
}

void PatternEditorWindow::PatternEditorComponent::fileDragMove (const juce::StringArray& files,
                                                                int x, int y)
{
    bool dragging_audio = false;
    bool dragging_midi = false;
    for (const auto& path : files)
    {
        dragging_audio = dragging_audio || IsAudioFilePath (path);
        dragging_midi = dragging_midi || IsMidiFilePath (path);
    }

    int lane = -1;
    const auto tracks = _model.GetPatternTracks (_clip_id);
    if (tracks.isValid())
    {
        const int idx = LaneIndexAtY ((double) y);
        if (idx >= 0 && idx < tracks.getNumChildren())
        {
            const auto track = tracks.getChild (idx);
            const auto type = (TrackType) (int) track.getProperty (kPropTrackType);
            const bool accepts_audio = type == TrackType::kAudio;
            const bool accepts_midi = type == TrackType::kInstrument;
            if ((dragging_audio && accepts_audio) || (dragging_midi && accepts_midi))
                lane = idx;
        }
    }

    const double beat = juce::jmax (
        0.0, SnapBeatToGrid (((double) x - 160.0) / GetPixelsPerBeat()));
    if (lane != _drop_lane_index || std::abs (beat - _drop_beat) > 1.0e-6)
    {
        _drop_lane_index = lane;
        _drop_beat = beat;
        repaint();
    }
}

void PatternEditorWindow::PatternEditorComponent::fileDragExit (const juce::StringArray&)
{
    if (_drop_lane_index >= 0)
    {
        _drop_lane_index = -1;
        repaint();
    }
}

void PatternEditorWindow::PatternEditorComponent::filesDropped (const juce::StringArray& files,
                                                                int x, int y)
{
    fileDragMove (files, x, y);
    const int lane = _drop_lane_index;
    double beat = _drop_beat;
    _drop_lane_index = -1;
    repaint();

    if (lane < 0)
        return;

    const auto tracks = _model.GetPatternTracks (_clip_id);
    if (! tracks.isValid() || lane >= tracks.getNumChildren())
        return;

    const auto track = tracks.getChild (lane);
    const int pattern_track_id = (int) track.getProperty (kPropTrackId);
    const auto track_type = (TrackType) (int) track.getProperty (kPropTrackType);
    const double pattern_length = _model.GetPatternLoopLength (_clip_id);

    // 多个文件依次往后排（并列会互相盖住）——与主时间线拖放行为一致。
    for (const auto& path : files)
    {
        const juce::File file (path);
        if (! file.existsAsFile())
            continue;

        if (IsMidiFilePath (path) && track_type == TrackType::kInstrument)
        {
            const int new_clip_id = ImportMidiFileToPattern (pattern_track_id, beat, file);
            if (new_clip_id > 0)
            {
                const auto clip = _model.GetClip (new_clip_id);
                if (clip.isValid())
                    beat = (double) clip.getProperty (kPropClipStartBeat)
                           + (double) clip.getProperty (kPropClipLengthBeats);
            }
            continue;
        }

        if (! IsAudioFilePath (path) || track_type != TrackType::kAudio)
            continue;

        const int new_clip_id = _model.AddAudioClipToPattern (_clip_id, pattern_track_id,
                                                              beat, 4.0, file);
        if (new_clip_id <= 0)
            continue;

        const double length_seconds = _engine.LoadAudioClip (new_clip_id, file.getFullPathName());
        if (length_seconds <= 0.0)
        {
            // 解码失败：别留一个永远不出声的空片段（与主时间线同一条兜底）。
            _model.RemoveClip (new_clip_id);
            juce::AlertWindow::showMessageBoxAsync (
                juce::MessageBoxIconType::WarningIcon, juce::String (u8"加载音频失败"),
                _engine.GetLastLoadError().isNotEmpty()
                    ? _engine.GetLastLoadError()
                    : juce::String (u8"无法读取这个音频文件。"));
            continue;
        }

        const double length_beats = length_seconds * _model.GetBpm() / 60.0;
        _model.SetClipLengthBeats (new_clip_id, length_beats);
        beat += length_beats;
        // 拖进来的片段不该超出 pattern 的单循环长度太多（超出部分仍会被循环截断，
        // 但落点贴着右边界时优先保证"能看见"）。
        beat = juce::jmin (beat, pattern_length);
    }
    repaint();
}

int PatternEditorWindow::PatternEditorComponent::ImportMidiFileToPattern (
    int pattern_track_id, double beat, const juce::File& file)
{
    august::ImportedMidiData data;
    if (! ReadMIDIFile (file, _model.GetBpm(), data) || data.notes.empty())
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::WarningIcon, juce::String (u8"导入 MIDI 失败"),
            juce::String (u8"读不出这个 MIDI 文件：") + file.getFullPathName());
        return 0;
    }

    const double snapped_beat = juce::jmax (0.0, SnapBeatToGrid (beat));
    const double length_beats = juce::jmax (4.0, data.length_beats);
    const int new_clip_id = _model.AddMIDIClipToPattern (_clip_id, pattern_track_id,
                                                        snapped_beat, length_beats);
    if (new_clip_id <= 0)
        return 0;

    for (const auto& note : data.notes)
        _model.AddNote (new_clip_id, note.pitch, note.start_beat, note.length_beats, note.velocity);
    return new_clip_id;
}

void PatternEditorWindow::PatternEditorComponent::CopyClipToSharedClipboard (int pattern_clip_id)
{
    const auto clip = _model.GetClip (pattern_clip_id);
    if (! clip.isValid())
        return;
    // 与主时间线 Ctrl+C 写的是**同一个**剪贴板（ClipClipboard，第 164 轮）。
    ClipClipboard::SetSingle (ClipClipboard::MakeEntry (_model, clip));
}

void PatternEditorWindow::PatternEditorComponent::PasteClipboardInto (int pattern_track_id,
                                                                     double beat)
{
    auto& clipboard = ClipClipboard::Items();
    if (clipboard.empty() || pattern_track_id <= 0)
        return;

    const auto track = _model.GetPatternTrack (_clip_id, pattern_track_id);
    if (! track.isValid())
        return;
    const auto track_type = (TrackType) (int) track.getProperty (kPropTrackType);

    // 以剪贴板里最早的片段为锚点（保持多个片段之间的相对偏移）。
    double min_start = clipboard[0].start_beat;
    for (const auto& entry : clipboard)
        min_start = juce::jmin (min_start, entry.start_beat);

    const double pattern_length = _model.GetPatternLoopLength (_clip_id);
    const double base_beat = juce::jlimit (0.0, pattern_length, SnapBeatToGrid (beat));

    _model.BeginUndoTransaction (juce::String (u8"粘贴片段"));

    int pasted = 0;
    for (const auto& entry : clipboard)
    {
        const double at = juce::jmax (0.0, base_beat + (entry.start_beat - min_start));

        // 自动化片段。
        if (entry.automation_target.isNotEmpty() || ! entry.automation_points.empty())
        {
            if (track_type != TrackType::kAutomation)
                continue;
            const int new_clip_id = _model.AddAutomationClipToPattern (
                _clip_id, pattern_track_id, at, entry.length_beats);
            if (new_clip_id <= 0)
                continue;
            ++pasted;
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
            continue;
        }

        if (entry.file_path.isNotEmpty())
        {
            if (track_type != TrackType::kAudio)
                continue;
            const int new_clip_id = _model.AddAudioClipToPattern (
                _clip_id, pattern_track_id, at, entry.length_beats,
                juce::File (entry.file_path));
            if (new_clip_id <= 0)
                continue;
            ++pasted;
            _engine.LoadAudioClip (new_clip_id, entry.file_path);
            _model.SetClipGain (new_clip_id, entry.gain, false);
            // 鼓机片段：标记 + 格子一起恢复（否则粘出来变成一整段连续音频）。
            if (entry.is_drum)
            {
                _model.SetClipDrum (new_clip_id, true);
                for (const auto& note : entry.notes)
                    _model.AddNote (new_clip_id,
                                    std::get<0> (note),
                                    std::get<1> (note),
                                    std::get<2> (note),
                                    std::get<3> (note),
                                    true);
            }
            continue;
        }

        if (track_type != TrackType::kInstrument)
            continue;
        const int new_clip_id = _model.AddMIDIClipToPattern (_clip_id, pattern_track_id, at,
                                                            entry.length_beats);
        if (new_clip_id <= 0)
            continue;
        ++pasted;
        for (const auto& note : entry.notes)
            _model.AddNote (new_clip_id,
                            std::get<0> (note),
                            std::get<1> (note),
                            std::get<2> (note),
                            std::get<3> (note),
                            entry.is_drum);
    }

    if (pasted == 0)
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::InfoIcon,
            juce::String (u8"粘贴失败"),
            juce::String (u8"这条轨道放不下剪贴板里的片段类型"
                          u8"（音频片段要落到音频轨，MIDI 片段要落到乐器轨）。"));
    }
    repaint();
}

bool PatternEditorWindow::PatternEditorComponent::keyPressed (const juce::KeyPress& key)
{
    // 空格 = 试听切换（只播放当前打开的 pattern）。
    if (key == juce::KeyPress::spaceKey)
    {
        // 第 175 轮：主走带/试听在响时，空格先暂停。
        if (august::ui::TryConsumeSpaceForPlaybackStop())
            return true;
        if (OnToggleAudition)
            OnToggleAudition (_track_id, _clip_id);
        return true;
    }

    //==========================================================================
    // 第 164 轮：Ctrl+C / Ctrl+V —— 剪贴板与主时间线共享。
    // 于是"在主界面复制一个片段，打开 pattern 粘进它的轨道"直接可用。
    //==========================================================================
    const auto modifiers = key.getModifiers();
    const int code = key.getKeyCode();
    auto is_letter = [code] (juce_wchar letter)
    {
        return code == (int) letter
               || code == (int) juce::CharacterFunctions::toUpperCase (letter);
    };

    if (modifiers.isCommandDown())
    {
        if (is_letter ('c'))
        {
            if (_selected_pattern_clip_id > 0)
                CopyClipToSharedClipboard (_selected_pattern_clip_id);
            return true;
        }
        if (is_letter ('v'))
        {
            // 落点 = 播放头换算成 pattern 内的相对拍（没在播放就是 0 拍）。
            const double pattern_length = _model.GetPatternLoopLength (_clip_id);
            double relative_beat = 0.0;
            const auto pattern_clip = _model.GetClip (_clip_id);
            if (pattern_clip.isValid())
            {
                const double pattern_start =
                    (double) pattern_clip.getProperty (kPropClipStartBeat);
                const double head = _model.GetPlayheadBeats();
                if (head > pattern_start)
                {
                    relative_beat = std::fmod (head - pattern_start, pattern_length);
                    if (relative_beat < 0.0)
                        relative_beat += pattern_length;
                }
            }
            PasteClipboardInto (_selected_pattern_track_id, relative_beat);
            return true;
        }
    }
    return false;
}

} // namespace august
