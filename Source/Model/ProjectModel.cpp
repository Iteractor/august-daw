//==============================================================================
// ProjectModel · 核心（本文件原先 3361 行，已按职责拆分）
// 本文件现在只保留：
// · 构造 / 基本工程参数（BPM / 拍号 / 网格）与撤销事务；
// · 轨道（Track）的增删位移与查找，轨道节点图的创建/同步/环路熔断；
// · 模型变更监听 valueTreePropertyChanged（属性变化 -> 撤销/重算）。
// 其余实现已分别搬到同目录下的 ProjectModel*.cpp —— 纯代码搬家，函数体一行未改：
// ProjectModelRouting.cpp        组 / 组路由 / 模块 / 轨道属性
// ProjectModelClips.cpp          片段与音符编辑
// ProjectModelPattern.cpp        自动化 + pattern 内容 + 监听器注册
// ProjectModelSerialization.cpp  JSON 读写
// 共享的私有常量与纯函数在 ProjectModelInternal.h。
//==============================================================================
#include "ProjectModelInternal.h"
#include "AppLog.h"

namespace august {

namespace
{
// 破坏性音频编辑的撤销动作（样本缓冲不在 ValueTree 中，需要
// 自定义 UndoableAction 把前后两份缓冲重新交给引擎）。
class AudioBufferUndoAction final : public juce::UndoableAction
{
public:
    AudioBufferUndoAction (int id,
                           std::shared_ptr<juce::AudioBuffer<float>> before_buffer,
                           std::shared_ptr<juce::AudioBuffer<float>> after_buffer,
                           std::function<void (int, std::shared_ptr<juce::AudioBuffer<float>>)> apply_fn)
        : clip_id (id), before (std::move (before_buffer)), after (std::move (after_buffer)),
          apply (std::move (apply_fn)) {}

    bool perform() override
    {
        if (apply != nullptr && after != nullptr)
            apply (clip_id, after);
        return true;
    }
    bool undo() override
    {
        if (apply != nullptr && before != nullptr)
            apply (clip_id, before);
        return true;
    }

private:
    int clip_id = 0;
    std::shared_ptr<juce::AudioBuffer<float>> before, after;
    std::function<void (int, std::shared_ptr<juce::AudioBuffer<float>>)> apply;
};
}

void ProjectModel::PerformAudioClipBufferEdit (
    int clip_id,
    std::shared_ptr<juce::AudioBuffer<float>> before,
    std::shared_ptr<juce::AudioBuffer<float>> after,
    const juce::String& name,
    std::function<void (int, std::shared_ptr<juce::AudioBuffer<float>>)> apply)
{
    if (clip_id <= 0 || after == nullptr || apply == nullptr)
        return;
    _undo_manager.perform (new AudioBufferUndoAction (
                               clip_id, std::move (before), std::move (after), std::move (apply)),
                           name);
    MarkProjectDirty();
}

ProjectModel::ProjectModel()
{
    _state = juce::ValueTree ("Project");
    _state.setProperty (kPropBpm, _bpm.load(), nullptr);
    _state.setProperty (kPropTimeSigNum, _time_sig_num, nullptr);
    _state.setProperty (kPropTimeSigDen, _time_sig_den, nullptr);
    _state.setProperty (kPropGridDivision, (int) _grid_division, nullptr);
    _state.setProperty (kPropPlaying, _playing.load(), nullptr);
    _state.appendChild (juce::ValueTree (kNodeTracks), nullptr);
    _state.appendChild (juce::ValueTree (kNodeGroups), nullptr);
    // Master 是组 0（固定存在）。放在监听器之前建，避免构造期回调。
    EnsureMasterGroup();
    _state.addListener (this);
    RebuildTempoMap();   // 没有标记时 map 只有 0 拍一个点
    august::AppLog::CheckHeap ("02: ProjectModel 构造完成");
}
ProjectModel::~ProjectModel()
{
    _state.removeListener (this);
}

void ProjectModel::SetBpm(double bpm)
{
    // BPM 范围限制 1-999（此前 30-300）。
    const double clamped = juce::jlimit (1.0, 999.0, bpm);
    _state.setProperty (kPropBpm, clamped, &_undo_manager);
    _render_bpm.store (clamped);
}

void ProjectModel::SetTimeSigNum(int num)
{
    _state.setProperty (kPropTimeSigNum, juce::jlimit (1, 127, num), &_undo_manager);
}

void ProjectModel::SetTimeSigDen(int den)
{
    if (den == 2 || den == 4 || den == 8 || den == 16)
        _state.setProperty (kPropTimeSigDen, den, &_undo_manager);
}

void ProjectModel::SetGridDivision (GridDivision division)
{
    _state.setProperty (kPropGridDivision, (int) division, &_undo_manager);
}

double ProjectModel::GetGridUnitBeats() const noexcept
{
    // 音值语义（四分音符 = 1 拍）。
    return GetGridUnitBeatsFor (
        (GridDivision) (int) _state.getProperty (kPropGridDivision, (int) _grid_division));
}

double ProjectModel::GetGridUnitBeatsFor (GridDivision division) noexcept
{
    switch (division)
    {
        case GridDivision::kGrid1_2:      return 2.0;
        case GridDivision::kGrid1_4:      return 1.0;
        case GridDivision::kGrid1_8:      return 0.5;
        case GridDivision::kGrid1_16:     return 0.25;
        case GridDivision::kGrid1_32:     return 0.125;
        case GridDivision::kGridTriplet:  return 1.0 / 3.0;
        case GridDivision::kGridDotted:   return 0.75;
        case GridDivision::kGrid1_64:     return 0.0625;
        case GridDivision::kGrid1_32T:    return 1.0 / 6.0;
        // 更细的三档（用户要求"允许使用更细的网格"）。
        case GridDivision::kGrid1_128:    return 0.03125;
        case GridDivision::kGrid1_64T:    return 1.0 / 24.0;
        case GridDivision::kGrid1_128T:   return 1.0 / 48.0;
        case GridDivision::kGrid1_8Q:     return 0.4;
        case GridDivision::kGrid1_16Q:    return 0.2;
        case GridDivision::kGrid1_32Q:    return 0.1;
        default:                          return 1.0;
    }
}

int ProjectModel::GetNumGridDivisions() noexcept
{
    return (int) GridDivision::kGrid1_32Q + 1;
}

bool ProjectModel::IsGridDivisionVisible (GridDivision division) noexcept
{
    return division != GridDivision::kGridDotted;   // 菜单不列 swing / 附点档
}

juce::String ProjectModel::GetGridDivisionName (GridDivision division)
{
    // 名称以"音值"表述（用户问题 1：应是几分音符而不是几分小节），
    // 并显式标注对应拍数，避免再出现"选了 1/4 却是十六分音符"的歧义。
    switch (division)
    {
        case GridDivision::kGrid1_2:      return juce::String (u8"1/2（=2 拍）");
        case GridDivision::kGrid1_4:      return juce::String (u8"1/4（=1 拍）");
        case GridDivision::kGrid1_8:      return juce::String (u8"1/8（=1/2 拍）");
        case GridDivision::kGrid1_16:     return juce::String (u8"1/16（=1/4 拍）");
        case GridDivision::kGrid1_32:     return juce::String (u8"1/32（=1/8 拍）");
        case GridDivision::kGridTriplet:  return juce::String (u8"1/8T 三连音（=1/3 拍）");
        case GridDivision::kGridDotted:   return juce::String (u8"1/8. 附点（=3/4 拍）");
        case GridDivision::kGrid1_64:     return juce::String (u8"1/64（=1/16 拍）");
        case GridDivision::kGrid1_32T:    return juce::String (u8"1/16T 三连音（=1/6 拍）");
        // 更细的三档。
        case GridDivision::kGrid1_128:    return juce::String (u8"1/128（=1/32 拍）");
        case GridDivision::kGrid1_64T:    return juce::String (u8"1/32T 三连音（=1/24 拍）");
        case GridDivision::kGrid1_128T:   return juce::String (u8"1/64T 三连音（=1/48 拍）");
        case GridDivision::kGrid1_8Q:     return juce::String (u8"1/8 五连音（=0.4 拍）");
        case GridDivision::kGrid1_16Q:    return juce::String (u8"1/16 五连音（=0.2 拍）");
        case GridDivision::kGrid1_32Q:    return juce::String (u8"1/32 五连音（=0.1 拍）");
        default:                          return juce::String (u8"1/4（=1 拍）");
    }
}

void ProjectModel::SetPlaying(bool playing)
{
    // 播放状态不参与撤销（撤销不应改变播放/停止）。
    _state.setProperty (kPropPlaying, playing, nullptr);
}

void ProjectModel::LoadFromTree()
{
    _bpm.store ((double) _state.getProperty (kPropBpm));
    _time_sig_num = (int) _state.getProperty (kPropTimeSigNum);
    _time_sig_den = (int) _state.getProperty (kPropTimeSigDen);
    _grid_division = (GridDivision) (int) _state.getProperty (kPropGridDivision);
    _playing.store ((bool) _state.getProperty (kPropPlaying));
}

//==============================================================================
// 结构标记（Markers）。
// 存法照抄 TempoMarker（ProjectModelTempo.cpp）：根下 Markers 子节点，
// 每项一个 Marker 子节点（id / beat / name / colour）。
//==============================================================================
juce::ValueTree ProjectModel::GetMarkersNode() const
{
    return _state.getChildWithName (kNodeMarkers);
}

juce::ValueTree ProjectModel::GetOrCreateMarkersNode()
{
    auto node = _state.getChildWithName (kNodeMarkers);
    if (! node.isValid())
    {
        node = juce::ValueTree (kNodeMarkers);
        _state.appendChild (node, &_undo_manager);
    }
    return node;
}

juce::ValueTree ProjectModel::GetMarkerTree (int marker_id) const noexcept
{
    const auto node = _state.getChildWithName (kNodeMarkers);
    if (! node.isValid())
        return {};
    for (const auto& child : node)
        if (child.getType() == kTypeMarker
            && (int) child.getProperty (kPropMarkerId, 0) == marker_id)
            return child;
    return {};
}

int ProjectModel::AddMarker (double beat, const juce::String& name, int colour_index)
{
    if (! std::isfinite (beat))
        beat = 0.0;
    beat = juce::jmax (0.0, beat);

    const int id = _next_marker_id++;
    juce::ValueTree marker (kTypeMarker);
    marker.setProperty (kPropMarkerId, id, nullptr);
    marker.setProperty (kPropMarkerBeat, beat, nullptr);
    // 名字缺省 = "标记 N"（N = 全局计数，与 id 同源，重开工程不会重名）。
    marker.setProperty (kPropMarkerName,
                        name.trim().isEmpty() ? juce::String (u8"标记 ") + juce::String (id) : name,
                        nullptr);
    marker.setProperty (kPropMarkerColour, juce::jlimit (0, 5, colour_index), nullptr);
    GetOrCreateMarkersNode().appendChild (marker, &_undo_manager);
    return id;
}

void ProjectModel::RemoveMarker (int marker_id)
{
    auto node = _state.getChildWithName (kNodeMarkers);
    if (! node.isValid())
        return;
    const auto marker = GetMarkerTree (marker_id);
    if (marker.isValid())
        node.removeChild (marker, &_undo_manager);
}

void ProjectModel::MoveMarker (int marker_id, double new_beat)
{
    // ValueTree 是句柄类型：拷贝仍指向同一棵树，写属性不能 const。
    auto marker = GetMarkerTree (marker_id);
    if (! marker.isValid())
        return;
    if (! std::isfinite (new_beat))
        return;
    marker.setProperty (kPropMarkerBeat, juce::jmax (0.0, new_beat), &_undo_manager);
}

void ProjectModel::SetMarkerName (int marker_id, const juce::String& name)
{
    auto marker = GetMarkerTree (marker_id);
    if (! marker.isValid())
        return;
    // 空名字照存（UI 显示时回退"标记 <id>"），不在这里偷偷改名。
    marker.setProperty (kPropMarkerName, name, &_undo_manager);
}

void ProjectModel::SetMarkerColour (int marker_id, int colour_index)
{
    auto marker = GetMarkerTree (marker_id);
    if (! marker.isValid())
        return;
    marker.setProperty (kPropMarkerColour, juce::jlimit (0, 5, colour_index), &_undo_manager);
}

int ProjectModel::GetMarkerCount() const
{
    const auto node = _state.getChildWithName (kNodeMarkers);
    if (! node.isValid())
        return 0;
    int count = 0;
    for (const auto& child : node)
        if (child.getType() == kTypeMarker)
            ++count;
    return count;
}

std::vector<ProjectModel::MarkerPoint> ProjectModel::GetMarkers() const
{
    std::vector<MarkerPoint> out;
    const auto node = _state.getChildWithName (kNodeMarkers);
    if (node.isValid())
    {
        for (const auto& child : node)
        {
            if (child.getType() != kTypeMarker)
                continue;
            MarkerPoint p;
            p.id = (int) child.getProperty (kPropMarkerId, 0);
            p.beat = (double) child.getProperty (kPropMarkerBeat, 0.0);
            p.name = child.getProperty (kPropMarkerName, juce::String()).toString();
            p.colour_index = (int) child.getProperty (kPropMarkerColour, 0);
            if (! std::isfinite (p.beat))
                p.beat = 0.0;
            out.push_back (p);
        }
    }
    // 按 beat 升序（稳定：同拍保持插入顺序）。
    std::stable_sort (out.begin(), out.end(),
                      [] (const MarkerPoint& a, const MarkerPoint& b) { return a.beat < b.beat; });
    return out;
}

int ProjectModel::GetMarkerIdAt (double beat, double tolerance_beats) const
{
    if (! std::isfinite (beat) || ! std::isfinite (tolerance_beats) || tolerance_beats < 0.0)
        return -1;
    int best_id = -1;
    double best_dist = tolerance_beats;
    for (const auto& marker : GetMarkers())
    {
        const double dist = std::fabs (marker.beat - beat);
        if (dist <= best_dist)
        {
            best_dist = dist;
            best_id = marker.id;
        }
    }
    return best_id;
}

//==============================================================================
// 用户循环选区。存根属性（bpm 那一层），老工程没有 = 无选区。
//==============================================================================
void ProjectModel::SetUserLoopRegion (double start_beat, double end_beat)
{
    if (! std::isfinite (start_beat) || ! std::isfinite (end_beat))
        return;
    if (start_beat > end_beat)
        std::swap (start_beat, end_beat);
    start_beat = juce::jmax (0.0, start_beat);
    end_beat = juce::jmax (0.0, end_beat);

    // 长度 < 0.25 拍 = 误触 → 清除。
    if (end_beat - start_beat < 0.25)
    {
        ClearUserLoopRegion();
        return;
    }

    // 右端夹到工程内容末尾（与引擎 _loop_length_beats 同一语义）。
    end_beat = juce::jmin (end_beat, GetContentEndBeat());
    if (start_beat >= end_beat)
    {
        ClearUserLoopRegion();
        return;
    }

    _state.setProperty (kPropLoopRegionEnabled, true, &_undo_manager);
    _state.setProperty (kPropLoopRegionStart, start_beat, &_undo_manager);
    _state.setProperty (kPropLoopRegionEnd, end_beat, &_undo_manager);
}

void ProjectModel::ClearUserLoopRegion()
{
    _state.setProperty (kPropLoopRegionEnabled, false, &_undo_manager);
}

bool ProjectModel::HasUserLoopRegion() const
{
    if (! (bool) _state.getProperty (kPropLoopRegionEnabled, false))
        return false;
    // 读取时再验一次几何（老工程/手改容错）。
    const auto region = GetUserLoopRegion();
    return region.second - region.first >= 0.25;
}

std::pair<double,double> ProjectModel::GetUserLoopRegion() const
{
    const double start = (double) _state.getProperty (kPropLoopRegionStart, 0.0);
    const double end = (double) _state.getProperty (kPropLoopRegionEnd, 0.0);
    if (! std::isfinite (start) || ! std::isfinite (end))
        return { 0.0, 0.0 };
    return { juce::jmax (0.0, start), juce::jmax (0.0, end) };
}

double ProjectModel::GetContentEndBeat() const
{
    // 与引擎 RebuildPlaybackSnapshot 的 max_end_beat（下限 16 拍）同一遍历：
    // 主树轨道片段 + pattern 嵌套片段。
    double max_end = 16.0;
    const auto tracks = _state.getChildWithName (kNodeTracks);
    if (! tracks.isValid())
        return max_end;
    for (const auto& track : tracks)
    {
        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;
        for (const auto& clip : clips)
        {
            max_end = juce::jmax (max_end,
                                  (double) clip.getProperty (kPropClipStartBeat, 0.0)
                                      + (double) clip.getProperty (kPropClipLengthBeats, 0.0));
            const auto pattern_data = clip.getChildWithName (juce::Identifier ("PatternData"));
            if (! pattern_data.isValid())
                continue;
            const auto pattern_tracks = pattern_data.getChildWithName (kNodeTracks);
            if (! pattern_tracks.isValid())
                continue;
            for (const auto& pattern_track : pattern_tracks)
            {
                const auto pattern_clips = pattern_track.getChildWithName (kNodeClips);
                if (! pattern_clips.isValid())
                    continue;
                for (const auto& pattern_clip : pattern_clips)
                    max_end = juce::jmax (max_end,
                                          (double) pattern_clip.getProperty (kPropClipStartBeat, 0.0)
                                              + (double) pattern_clip.getProperty (kPropClipLengthBeats, 0.0));
            }
        }
    }

    // 结构标记也是"内容" —— 用户在 36 拍放了标记，选区/标尺就该能
    // 到 36 拍。否则选区右端被默默夹短，看起来像"拖了没反应"。
    for (const auto& marker : GetMarkers())
        max_end = juce::jmax (max_end, marker.beat + 0.5);

    return max_end;
}

//==============================================================================
int ProjectModel::GetNumTracks() const noexcept
{
    const auto tracks = _state.getChildWithName (kNodeTracks);
    return tracks.isValid() ? tracks.getNumChildren() : 0;
}

juce::ValueTree ProjectModel::GetTrack (int track_id) const noexcept
{
    const auto tracks = _state.getChildWithName (kNodeTracks);
    if (! tracks.isValid())
        return {};

    for (const auto& track : tracks)
    {
        if ((int) track.getProperty (kPropTrackId) == track_id)
            return track;
    }
    return {};
}

// 递归在 pattern 嵌套轨道中查找（pattern 内轨道 = 完整轨道，）。

juce::ValueTree ProjectModel::GetTrackAnywhere (int track_id) const noexcept
{
    const auto main_track = GetTrack (track_id);
    if (main_track.isValid())
        return main_track;
    int parent_clip_id = 0;
    const auto tracks = _state.getChildWithName (kNodeTracks);
    return FindTrackInPatterns (tracks, track_id, parent_clip_id, 0);
}

int ProjectModel::GetPatternClipOfTrack (int track_id) const noexcept
{
    if (GetTrack (track_id).isValid())
        return 0;
    int parent_clip_id = 0;
    const auto tracks = _state.getChildWithName (kNodeTracks);
    FindTrackInPatterns (tracks, track_id, parent_clip_id, 0);
    return parent_clip_id;
}

int ProjectModel::GetTrackOfClip (int clip_id) const noexcept
{
    const auto tracks = _state.getChildWithName (kNodeTracks);
    if (! tracks.isValid())
        return -1;
    for (const auto& track : tracks)
    {
        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;
        for (const auto& clip : clips)
        {
            if ((int) clip.getProperty (kPropClipId) == clip_id)
                return (int) track.getProperty (kPropTrackId);
        }
    }
    return -1;
}

int ProjectModel::AddTrack (TrackType type)
{
    auto tracks = _state.getOrCreateChildWithName (kNodeTracks, nullptr);

    // c：**先取号再分配**。旧写法在末尾 `return _next_track_id++`，
    // 但 pattern 轨道创建时会顺带 AddGroup()（组与轨道共用 ID 空间，也会
    // 消耗 `_next_track_id`）—— 末尾返回的就不是本轨道 id 了。
    const int track_id = _next_track_id++;
    // ★ 必须**先**把号推进：pattern 轨道下面还要 AddGroup()，组与轨道共用 ID 空间。

    juce::ValueTree new_track (juce::Identifier ("Track"));
    new_track.setProperty (kPropTrackId, track_id, nullptr);
    new_track.setProperty (kPropTrackName, MakeTrackName (type), nullptr);
    new_track.setProperty (kPropTrackType, (int) type, nullptr);

    //==========================================================================
    // e（用户："让新建轨道初始颜色为没有用过的，可以随机"）：
    // 旧实现按 `(track_id - 1) % N` 取模 —— 超过 N 条轨就开始重复颜色。
    // 现在先把**工程里已用过的**调色板色标出来（主树轨道 + 组 + pattern
    // 内嵌套轨），然后从随机起点扫一圈，挑第一个没用过的；只有全被占满才
    // 回退到取模。随机起点让连续新建时颜色顺序不固定。
    //==========================================================================
    constexpr int kPaletteSize = (int) juce::numElementsInArray (kTrackColourPalette);
    bool used[kPaletteSize] = {};
    auto mark_colour = [&used] (juce::uint32 c)
    {
        for (int k = 0; k < kPaletteSize; ++k)
            if (kTrackColourPalette[k] == c)
                used[k] = true;
    };
    for (const auto& t : tracks)
        mark_colour ((juce::uint32) (int) t.getProperty (kPropTrackColour, 0));
    for (const int gid : GetGroupIds())
        mark_colour ((juce::uint32) GetGroupColour (gid));
    // pattern 内嵌套轨道也是 Track 节点 —— 用显式栈遍历整棵 tracks 子树，
    // 凡是名为 "Tracks" 的节点，其子节点颜色都算已用（不引入递归 lambda）。
    static const juce::Identifier kNestedTracks ("Tracks");
    std::vector<juce::ValueTree> stack;
    for (const auto& t : tracks)
        stack.push_back (t);
    while (! stack.empty())
    {
        const auto node = stack.back();
        stack.pop_back();
        if (node.hasType (kNestedTracks))
            for (const auto& t : node)
                mark_colour ((juce::uint32) (int) t.getProperty (kPropTrackColour, 0));
        for (int i = 0; i < node.getNumChildren(); ++i)
            stack.push_back (node.getChild (i));
    }

    const int start = juce::Random::getSystemRandom().nextInt (kPaletteSize);
    int chosen = -1;
    for (int k = 0; k < kPaletteSize; ++k)
    {
        const int idx = (start + k) % kPaletteSize;
        if (! used[idx])
        {
            chosen = idx;
            break;
        }
    }
    new_track.setProperty (kPropTrackColour,
                           (int) (chosen >= 0 ? kTrackColourPalette[chosen]
                                              : kTrackColourPalette[(track_id - 1) % kPaletteSize]),
                           nullptr);
    new_track.setProperty (kPropTrackVolume, 0.8, &_undo_manager);
    new_track.setProperty (kPropTrackPan, 0.0, &_undo_manager);
    new_track.setProperty (kPropTrackMuted, false, &_undo_manager);
    new_track.setProperty (kPropTrackSoloed, false, &_undo_manager);

    tracks.appendChild (new_track, &_undo_manager);

    // 每轨一个节点图模型：音频轨 AudioIn + TrackAudioOut，乐器轨 MidiIn + TrackAudioOut。
    GetOrCreateTrackGraph (track_id);

    //==========================================================================
    // c（用户："这个组要在 pattern 本体轨道创建时创建，名称跟随
    // pattern 轨道，点击 pattern 的 R 会打开它"）：pattern 轨道创建时顺带建
    // 关联组（组不是轨道行，不会多出一行）。组的图 = 输入 -> Fader -> 输出，
    // Fader 就是 pattern 行两个旋钮的落点。
    //==========================================================================
    if (type == TrackType::kPattern)
    {
        const int group_id = AddGroup (new_track.getProperty (kPropTrackName).toString());
        if (group_id > 0)
        {
            // ★ 顺序：先把 Fader 插进组图，**再**写关联属性 —— 属性变化是引擎
            // 重新同步该组图的触发点（AudioEngine 的 kPropPatternGroupId 分支），
            // 反过来的话引擎先同步、后插入 Fader，pattern 行旋钮会一直"未绑定"。
            EnsurePatternGroupFader (group_id);
            new_track.setProperty (kPropPatternGroupId, group_id, nullptr);
        }
    }

    return track_id;
}

//==============================================================================
// （用户："让我可以复制轨道，会一并复制上面的所有片段和节点图"）。
// 顺序很关键：**先建空图并拷贝，再把轨道节点插进主树**。
// 反过来的话 addChild 会先通知引擎，引擎看到"没有图的轨道"就按默认图建一个
//（AudioIn -> Fader -> TrackOut），随后 CloneInto 又会把源图的节点追加进去，
// 结果是复制出来的轨道有**两套**节点、两条链路同时出声。
// `CreateTrackGraph(id, with_defaults=false)` 只 emplace 一个空图，正是为此。
//==============================================================================
int ProjectModel::DuplicateTrack (int track_id)
{
    auto tracks = _state.getChildWithName (kNodeTracks);
    if (! tracks.isValid())
        return 0;

    const auto src = GetTrack (track_id);
    if (! src.isValid())
        return 0;

    const int src_type = (int) src.getProperty (kPropTrackType);
    // pattern 轨道：自带关联组 + 内嵌轨道图，复制需要同时新建组并重映射内嵌轨 id。
    // 这里明确不做（返回 0，由调用方提示），绝不半吊子地复制出一个共用组的副本。
    if (src_type == (int) TrackType::kPattern
        || src_type == (int) TrackType::kAutomation)
        return 0;   // 自动化轨没有节点图，复制出来只会留下指向原轨的悬空目标

    const int new_id = _next_track_id++;

    BeginUndoTransactionIfIdle ("duplicate track");

    auto copy = src.createCopy();
    copy.setProperty (kPropTrackId, new_id, nullptr);
    copy.setProperty (kPropTrackName,
                      src.getProperty (kPropTrackName).toString() + juce::String (u8" 副本"),
                      nullptr);

    //--------------------------------------------------------------------------
    // 节点图：先深拷贝，拿到"源节点 -> 新节点"映射（下面重写自动化目标要用）。
    //--------------------------------------------------------------------------
    std::map<MixNodeID, MixNodeID> node_map;
    {
        auto& dst_graph = CreateTrackGraph (new_id, false);
        if (const auto* src_graph = GetTrackGraph (track_id); src_graph != nullptr)
            src_graph->CloneInto (dst_graph, &node_map);
    }

    //--------------------------------------------------------------------------
    // 片段：id 重新分配 + 自动化目标重写。
    // "track:<源轨>:volume|pan"      -> "track:<新轨>:volume|pan"
    // "plugin:<源轨>:<源节点>:<参数>" -> "plugin:<新轨>:<新节点>:<参数>"
    // 指向**别的轨道**的目标原样保留（用户可能故意跨轨绑定）。
    //--------------------------------------------------------------------------
    auto clips = copy.getChildWithName (kNodeClips);
    const juce::String src_prefix_track = "track:" + juce::String (track_id) + ":";
    const juce::String src_prefix_plugin = "plugin:" + juce::String (track_id) + ":";
    for (auto clip : clips)
    {
        clip.setProperty (kPropClipId, _next_clip_id++, nullptr);

        const juce::String target = clip.getProperty (kPropAutomationTarget).toString();
        if (target.isEmpty())
            continue;

        if (target.startsWith (src_prefix_track))
        {
            clip.setProperty (kPropAutomationTarget,
                              "track:" + juce::String (new_id) + ":"
                                  + target.substring (src_prefix_track.length()),
                              nullptr);
        }
        else if (target.startsWith (src_prefix_plugin))
        {
            const juce::String rest = target.substring (src_prefix_plugin.length());
            const auto node_text = rest.upToFirstOccurrenceOf (":", false, false);
            const juce::String param = rest.fromFirstOccurrenceOf (":", false, false);
            const MixNodeID old_node = (MixNodeID) node_text.getLargeIntValue();
            const auto it = node_map.find (old_node);
            if (it != node_map.end())
                clip.setProperty (kPropAutomationTarget,
                                  "plugin:" + juce::String (new_id) + ":"
                                      + juce::String ((juce::int64) it->second) + ":" + param,
                                  nullptr);
        }
    }

    //--------------------------------------------------------------------------
    // 插到源轨道之后（同模块归属随 createCopy 一起带过来）。
    //--------------------------------------------------------------------------
    const int src_index = tracks.indexOf (src);
    tracks.addChild (copy, src_index >= 0 ? src_index + 1 : -1, &_undo_manager);

    return new_id;
}

//==============================================================================
// 复制轨道但不带片段（MIDI 循环录音"每圈一条新轨"用）。
//==============================================================================
int ProjectModel::AddTrackCopyWithoutClips (int source_track_id, const juce::String& new_name)
{
    const int new_id = DuplicateTrack (source_track_id);
    if (new_id <= 0)
        return 0;

    auto copy = GetTrack (new_id);
    if (! copy.isValid())
        return 0;

    // 片段：全清（复制出来的音符属于上一圈，不能留在这一圈的新轨上）。
    auto clips = copy.getChildWithName (kNodeClips);
    if (clips.isValid())
    {
        while (clips.getNumChildren() > 0)
            clips.removeChild (0, &_undo_manager);
    }

    SetTrackName (new_id, new_name);
    return new_id;
}

void ProjectModel::RemoveTrack (int track_id)
{
    auto tracks = _state.getChildWithName (kNodeTracks);
    if (! tracks.isValid())
        return;

    const auto track = GetTrack (track_id);

    // 删除轨道时清理其模块归属。
    if (track.isValid())
        RemoveTrackFromModule (track_id);

    if (track.isValid())
        tracks.removeChild (track, &_undo_manager);

    // 删除轨道时清理其节点图模型（引擎侧由 MixEngine::RemoveTrack 清理）。
    _track_graphs.erase (track_id);
}

// （用户："移动时还是会有其他不属于这个组的轨道插进来（右键选项中的移动）"）：
// 旧实现只把**一条**轨道跟相邻一条交换。如果这条轨属于某个轨道夹，它会被单独
// 挪出夹子、或把夹外的轨道塞进夹子中间 —— 用户说的"组外轨道插进来"就是这里。
// 现在把"属于同一轨道夹的连续成员"看成一个块，与相邻的**整块**交换；
// 单轨仍与单轨交换。末尾再跑一次连续性归一兜底。
void ProjectModel::MoveTrack (int track_id, int delta)
{
    auto tracks = _state.getChildWithName (kNodeTracks);
    if (! tracks.isValid() || delta == 0)
        return;

    const int num_tracks = tracks.getNumChildren();
    int current_index = -1;
    for (int i = 0; i < num_tracks; ++i)
    {
        if ((int) tracks.getChild (i).getProperty (kPropTrackId) == track_id)
        {
            current_index = i;
            break;
        }
    }
    if (current_index < 0)
        return;

    const auto module_of = [&tracks] (int i) -> int
    {
        return (int) tracks.getChild (i).getProperty (kPropModuleId, 0);
    };

    // 把某个模块（或单轨）的连续区间找出来。
    const auto block_of = [&] (int seed, int mid, int& first, int& last)
    {
        first = seed;
        last = seed;
        if (mid <= 0)
            return;
        for (int i = 0; i < num_tracks; ++i)
            if (module_of (i) == mid)
            {
                first = juce::jmin (first, i);
                last = juce::jmax (last, i);
            }
    };

    const int mid = module_of (current_index);
    int first = 0, last = 0;
    block_of (current_index, mid, first, last);

    // 相邻元素（上移看块前一条，下移看块后一条）；它可能属于另一个夹子。
    const int neighbour = delta < 0 ? first - 1 : last + 1;
    if (neighbour < 0 || neighbour >= num_tracks)
        return;

    const int n_mid = module_of (neighbour);
    int n_first = 0, n_last = 0;
    block_of (neighbour, n_mid, n_first, n_last);

    if (delta < 0)
    {
        // 目标顺序：当前块 → 邻居块。逐个把当前块成员搬到邻居块起点。
        const int len = last - first + 1;
        for (int i = 0; i < len; ++i)
            tracks.moveChild (first + i, n_first + i, &_undo_manager);
    }
    else
    {
        // 目标顺序：邻居块 → 当前块。逐个把邻居块成员搬到当前块起点。
        const int len = n_last - n_first + 1;
        for (int i = 0; i < len; ++i)
            tracks.moveChild (n_first + i, first + i, &_undo_manager);
    }

    NormalizeModuleContiguity();
}

bool ProjectModel::IsTrackVisible (int track_id) const noexcept
{
    // 可见性由模块折叠决定（组折叠已由模块取代）。
    // （用户问题 14）：这里只用于**界面显示**（LaneLayout 决定哪些行要画）。
    // 它绝不参与播放/自动化判断——折叠起来的轨道照样发声、照样被自动化驱动
    // （AudioEngine 的快照构建已不再看可见性）。历史上曾把可见性当成"可听性"，
    // 于是"折叠轨道不发声、自动化不生效"。
    const int module_id = GetModuleIdOfTrack (track_id);
    if (module_id > 0 && IsModuleFolded (module_id))
        return false;
    return true;
}

void ProjectModel::MoveTrackToIndex (int track_id, int target_index)
{
    auto tracks = _state.getChildWithName (kNodeTracks);
    if (! tracks.isValid())
        return;

    const int num_tracks = tracks.getNumChildren();
    int current_index = -1;
    for (int i = 0; i < num_tracks; ++i)
    {
        if ((int) tracks.getChild (i).getProperty (kPropTrackId) == track_id)
        {
            current_index = i;
            break;
        }
    }
    if (current_index < 0)
        return;

    const int new_index = juce::jlimit (0, juce::jmax (0, num_tracks - 1), target_index);
    if (new_index != current_index)
        tracks.moveChild (current_index, new_index, &_undo_manager);
}

//==============================================================================
NodeGraphModel& ProjectModel::CreateTrackGraph (int track_id, bool with_defaults)
{
    // 节点 ID 由注入的生成器分配（避免多轨道节点 ID 冲突导致引擎映射相互覆盖）。
    // piecewise_construct：NodeGraphModel 不可拷贝/移动，原地构造。
    auto [inserted, ok] = _track_graphs.emplace (
        std::piecewise_construct,
        std::forward_as_tuple (track_id),
        std::forward_as_tuple ([this] () -> MixNodeID { return _next_node_id++; }));
    ignoreUnused (ok);
    auto& graph = inserted->second;

    if (! with_defaults)
        return graph;

    const auto track = GetTrackAnywhere (track_id);
    const TrackType track_type = IsGroup (track_id)
                                     ? TrackType::kGroup
                                     : (track.isValid()
                                            ? (TrackType) (int) track.getProperty (kPropTrackType)
                                            : TrackType::kAudio);

    // Pattern 轨道是"纯循环容器"：不拥有任何混音节点图——
    // 混音只发生在 pattern 内部轨道（与外部轨道完全一致，各有完整节点图）。
    if (track_type == TrackType::kPattern)
        return graph;

    if (track_type == TrackType::kGroup)
    {
        // c（用户："正常组的默认图应该是 group audio in -> audio out，
        // 而现在默认会被加一个 Fader，这是要修的问题"）：
        // 普通组 = 纯求和总线，默认图只有 GroupAudioIn -> GroupAudioOut。
        // pattern 关联组由 EnsurePatternGroupFader() 额外插入一个 Fader
        // （那个 Fader 就是主界面 pattern 行两个旋钮的落点）。
        const MixNodeID group_in = graph.AddNode (MixNodeType::kGroupAudioIn);
        graph.SetNodePosition (group_in, 80, 160);
        graph.SetInputNode (group_in);

        const MixNodeID group_out = graph.AddNode (MixNodeType::kGroupAudioOut);
        graph.SetNodePosition (group_out, 300, 160);
        graph.SetOutputNode (group_out);

        graph.AddConnection ({ group_in, 1 }, { group_out, 0 });       // 输入 -> 输出

        // c：普通组没有默认 Fader → 一个都不保护（用户自己加的都能删）。
        graph.MarkDefaultFader (kInvalidNodeID);
    }
    else if (track_type == TrackType::kInstrument)
    {
        // 乐器轨默认图：MidiIn -> 内置乐器(VSTi) -> TrackAudioOut（默认已连线，断开即静音）。
        const MixNodeID midi_in = graph.AddNode (MixNodeType::kMidiIn);
        graph.SetNodePosition (midi_in, 40, 180);
        graph.SetInputNode (midi_in);

        const MixNodeID instrument = graph.AddNode (MixNodeType::kPluginInstrument);
        graph.SetNodePosition (instrument, 220, 140);
        MixNodePluginInfo builtin;
        builtin.name = "August Instrument";
        builtin.format = "builtin";
        builtin.identifier = "builtin:august-instrument";
        builtin.valid = true;
        graph.SetNodePlugin (instrument, builtin);

        const MixNodeID track_out = graph.AddNode (MixNodeType::kTrackAudioOut);
        graph.SetNodePosition (track_out, 400, 180);
        graph.SetOutputNode (track_out);

        // **推子 = 一个普通节点**（音量 + 声像，1 进 1 出），默认插在
        // 输出节点之前 —— 这样它能被看到、能被改接、能被删（用户要求）。
        // 参数初值取默认（0 dB / 居中）；真实值由引擎按模型的 track.volume/pan 同步。
        const MixNodeID fader = graph.AddNode (MixNodeType::kFader);
        graph.SetNodePosition (fader, 320, 180);

        graph.AddConnection ({ midi_in, 0 }, { instrument, 0 });       // MidiIn -> 内置乐器
        graph.AddConnection ({ instrument, 1 }, { fader, 0 });         // 内置乐器 -> 推子
        graph.AddConnection ({ fader, 1 }, { track_out, 0 });          // 推子 -> TrackAudioOut
        graph.MarkDefaultFader (fader);   //  c：它就是"默认 Fader"（不可删）
    }
    else
    {
        // 音频轨默认图：AudioIn -> 推子 -> TrackAudioOut（断开即静音）。
        const MixNodeID audio_in = graph.AddNode (MixNodeType::kAudioIn);
        graph.SetNodePosition (audio_in, 80, 160);
        graph.SetInputNode (audio_in);

        const MixNodeID track_out = graph.AddNode (MixNodeType::kTrackAudioOut);
        graph.SetNodePosition (track_out, 300, 160);
        graph.SetOutputNode (track_out);

        const MixNodeID fader = graph.AddNode (MixNodeType::kFader);
        graph.SetNodePosition (fader, 230, 160);

        graph.AddConnection ({ audio_in, 0 }, { fader, 0 });           // AudioIn -> 推子
        graph.AddConnection ({ fader, 1 }, { track_out, 0 });          // 推子 -> TrackAudioOut
        graph.MarkDefaultFader (fader);   //  c：默认 Fader（不可删）
    }
    return graph;
}

NodeGraphModel& ProjectModel::GetOrCreateTrackGraph (int track_id)
{
    const auto it = _track_graphs.find (track_id);
    if (it != _track_graphs.end())
        return it->second;
    return CreateTrackGraph (track_id, true);
}

// 从 JSON 重建单条轨道的节点图。
// （用户报告"有时候加载工程之前绑定的自动化会掉"）：**节点 ID 改为原样恢复**
// （旧实现"全局重新分配并映射"，于是自动化/旋钮绑定串里的节点 ID 变成悬空引用）。
// 坐标/颜色/标题/广播标签/PreFader/插件描述+状态/引脚仍原样恢复。
void ProjectModel::RebuildGraphFromJson (int track_id, const juce::var& graph_var)
{
    auto* graph_obj = graph_var.getDynamicObject();
    if (graph_obj == nullptr)
        return;

    auto& graph = CreateTrackGraph (track_id, false);
    std::map<juce::int64, MixNodeID> id_map;

    const auto nodes_var = graph_var.getProperty (kKeyNodes, juce::var());
    if (nodes_var.isArray())
    {
        for (const auto& node_var : *nodes_var.getArray())
        {
            auto* nd = node_var.getDynamicObject();
            if (nd == nullptr)
                continue;

            // （用户报告"有时候加载工程之前绑定的自动化会掉"）：
            // 旧实现是 `graph.AddNode(...)` —— **把节点 ID 重新分配**，
            // 而自动化/旋钮绑定的目标串 `plugin:<轨>:<节点ID>:<参数>` 里存的正是
            // 这个 ID，于是加载后目标指向不存在的节点，绑定就掉了。
            // 现在**原样恢复**保存的 ID（id_map 因此基本是恒等映射，但保留它：
            // 旧文件里可能有非法/重复 ID，AddNodeWithId 会退回自动分配）。
            const MixNodeID saved_id = (MixNodeID) node_var.getProperty (kKeyNodeId, 0);
            //======================================================================
            // （用户："Delay 语义不对…可以改名来规避歧义，注意迁移"）：
            // 旧工程里的 delay 节点是**回声效果**（Delay/Mix/Feedback 三个参数）。
            // 用户要的语义是"把音频存起来、等一段时间再释放"，已改名 hold。
            // ★ 枚举值不重排（旧文件仍按整数读），在加载时把旧类型显式迁移：
            // kDelayMs -> kHoldMs / kDelayBeats -> kHoldBeats
            // 参数 [Delay, Mix, Feedback] -> [Hold = 原 Delay, Level = 1.0]
            // 标题 "delay" -> "hold"
            // 不迁移的话，旧参数 index 1 (Mix=0.35) 会被当成 Level，
            // 音量平白掉到 35%，听起来像"迁移后效果没了"。
            //======================================================================
            MixNodeType loaded_type = (MixNodeType) (int) node_var.getProperty (kKeyNodeType, 0);
            bool legacy_delay = false;
            if (loaded_type == MixNodeType::kDelayMs)
            {
                loaded_type = MixNodeType::kHoldMs;
                legacy_delay = true;
            }
            else if (loaded_type == MixNodeType::kDelayBeats)
            {
                loaded_type = MixNodeType::kHoldBeats;
                legacy_delay = true;
            }
            juce::String loaded_title = node_var.getProperty (kKeyNodeTitle, juce::String()).toString();
            if (legacy_delay && (loaded_title == "delay" || loaded_title.isEmpty()))
                loaded_title = "hold";

            const MixNodeID new_id = graph.AddNodeWithId (
                saved_id, loaded_type, loaded_title);
            id_map[(juce::int64) saved_id] = new_id;
            // 让后续新建节点从"已恢复的最大 ID + 1"继续，绝不撞号。
            _next_node_id = juce::jmax (_next_node_id, (MixNodeID) (new_id + 1));

            graph.SetNodePosition (new_id,
                                   (int) node_var.getProperty (kKeyNodeX, 0),
                                   (int) node_var.getProperty (kKeyNodeY, 0));
            graph.SetNodeColour (new_id, (int) node_var.getProperty (kKeyNodeColour, 0));
            graph.SetNodeBroadcastLabel (new_id,
                                         node_var.getProperty (kKeyBroadcastLabel, juce::String()).toString());
            graph.SetNodePreFader (new_id, (bool) node_var.getProperty (kKeyPreFader, true));

            // 内置 DSP 节点参数值 + 可调引脚数（com/spl）。
            {
                const int in_pins = (int) node_var.getProperty (kKeyNodeInputPins, 0);
                const int out_pins = (int) node_var.getProperty (kKeyNodeOutputPins, 0);
                if (in_pins >= 2)
                    graph.SetNodeInputCount (new_id, in_pins);
                if (out_pins >= 2)
                    graph.SetNodeOutputCount (new_id, out_pins);
                const auto params_var = node_var.getProperty (kKeyNodeParamValues, juce::var());
                if (params_var.isArray())
                {
                    const auto defs = GetNodeParamDefs (loaded_type);
                    if (legacy_delay)
                    {
                        // 只保留第一个参数（时间），其余按 hold 的新默认值。
                        const auto* arr = params_var.getArray();
                        if (! arr->isEmpty())
                            graph.SetNodeParamValue (new_id, 0, (double) arr->getFirst());
                        for (int i = 1; i < (int) defs.size(); ++i)
                            graph.SetNodeParamValue (new_id, i, defs[(size_t) i].default_value);
                    }
                    else
                    {
                        int idx = 0;
                        for (const auto& v : *params_var.getArray())
                        {
                            if (idx >= (int) defs.size())
                                break;
                            graph.SetNodeParamValue (new_id, idx, (double) v);
                            ++idx;
                        }
                    }
                }

                // env 节点包络关键点恢复。
                const auto env_var = node_var.getProperty (kKeyNodeEnvPoints, juce::var());
                if (env_var.isArray())
                {
                    for (const auto& point : *env_var.getArray())
                    {
                        graph.AddNodeEnvPoint (new_id,
                                               (double) point.getProperty ("beat", 0.0),
                                               (double) point.getProperty ("value", 1.0));
                    }
                    graph.SetNodeEnvCurveMode (
                        new_id, (int) node_var.getProperty (kKeyNodeEnvCurveMode, 1));
                }

                // Bit Invader 波表恢复（值域夹 -1..+1；长度不限，
                // 处理器侧会重采样到定长 64 点）。
                const auto wave_var = node_var.getProperty (kKeyNodeWavetable, juce::var());
                if (wave_var.isArray() && ! wave_var.getArray()->isEmpty())
                {
                    std::vector<float> table;
                    table.reserve ((size_t) wave_var.getArray()->size());
                    for (const auto& v : *wave_var.getArray())
                        table.push_back (juce::jlimit (-1.0f, 1.0f, (float) (double) v));
                    graph.SetNodeWavetable (new_id, table);
                }
            }

            const auto plugin_var = node_var.getProperty (kKeyPlugin, juce::var());
            if (plugin_var.isObject())
            {
                MixNodePluginInfo info;
                info.name = plugin_var.getProperty (kPropPluginName, juce::String()).toString();
                info.format = plugin_var.getProperty (kPropPluginFormatName, juce::String()).toString();
                info.identifier = plugin_var.getProperty (kPropPluginIdentifier, juce::String()).toString();
                info.uid = (int) plugin_var.getProperty (kPropPluginUid, 0);
                info.state = plugin_var.getProperty (kPropPluginState, juce::String()).toString();
                info.valid = (bool) plugin_var.getProperty (kPropPluginValid, true);
                graph.SetNodePlugin (new_id, info);
            }

            // 引脚：原样恢复（可能被调整过类型/通道）。
            const auto pins_var = node_var.getProperty (kKeyPins, juce::var());
            if (pins_var.isArray())
            {
                std::vector<MixPin> pins;
                for (const auto& pin_var : *pins_var.getArray())
                {
                    MixPin pin;
                    pin.id.node_id = new_id;
                    pin.id.pin_index = (int) pin_var.getProperty (kKeyNodePinIndex, 0);
                    pin.node_id = new_id;
                    pin.kind = (PinKind) (int) pin_var.getProperty (kKeyNodePinKind, 0);
                    pin.data_type = (PinDataType) (int) pin_var.getProperty (kKeyNodePinDataType, 0);
                    pin.visual_type = (PinVisualType) (int) pin_var.getProperty (kKeyNodePinVisualType, 0);
                    pin.physical_channel = (int) pin_var.getProperty (kKeyNodePinChannel, 0);
                    pins.push_back (pin);
                }
                if (! pins.empty())
                    graph.SetNodePins (new_id, pins);
            }

            // 节点级路由目标（P1-5）：每个输出节点独立恢复自己的目标列表。
            const auto route_var = node_var.getProperty (kKeyRouteTargets, juce::var());
            if (route_var.isArray())
            {
                std::vector<int> route_targets;
                for (const auto& target : *route_var.getArray())
                    route_targets.push_back ((int) target);
                graph.SetNodeRouteTargets (new_id, route_targets);
            }
        }
    }

    // 连线（ID 映射后）。
    const auto connections_var = graph_var.getProperty (kKeyConnections, juce::var());
    if (connections_var.isArray())
    {
        for (const auto& conn_var : *connections_var.getArray())
        {
            const MixNodeID src = id_map[(juce::int64) conn_var.getProperty (kKeyConnSourceNode, 0)];
            const MixNodeID dst = id_map[(juce::int64) conn_var.getProperty (kKeyConnDestNode, 0)];
            if (src == kInvalidNodeID || dst == kInvalidNodeID)
                continue;
            graph.AddConnection ({ src, (int) conn_var.getProperty (kKeyConnSourcePin, 0) },
                                 { dst, (int) conn_var.getProperty (kKeyConnDestPin, 0) });
        }
    }

    // 输入/输出节点 + 目标组。
    const MixNodeID input_node = id_map[(juce::int64) graph_var.getProperty (kKeyInputNode, 0)];
    if (input_node != kInvalidNodeID)
        graph.SetInputNode (input_node);
    const MixNodeID output_node = id_map[(juce::int64) graph_var.getProperty (kKeyOutputNode, 0)];
    if (output_node != kInvalidNodeID)
        graph.SetOutputNode (output_node);

    std::vector<int> targets;
    const auto targets_var = graph_var.getProperty (kKeyTargetGroups, juce::var());
    if (targets_var.isArray())
    {
        for (const auto& target : *targets_var.getArray())
            targets.push_back ((int) target);
    }
    graph.SetTargetGroups (targets);

    // 旧工程兼容（P1-4）：的 Pre-FX 抽头已废除——preFxTargetGroups
    // 加载时合并进统一路由列表（旧工程的 Pre-FX 目标 = 完整信号路由，行为一致）。
    const auto prefx_var = graph_var.getProperty (kKeyPreFxTargetGroups, juce::var());
    if (prefx_var.isArray())
    {
        for (const auto& target : *prefx_var.getArray())
        {
            const int group_id = (int) target;
            if (group_id > 0)
                graph.AddTargetGroup (group_id);
        }
    }

    //==========================================================================
    // **老工程一次性迁移到"推子节点"**。
    // 旧版本里音量/声像在输出节点内部施加，图上没有推子节点；现在推子是普通节点，
    // 所以给这类老图**补一个**推子节点（插在"喂给输出节点的那些节点"与输出节点之间）。
    // 用 `faderMigrated` 标记区分"老图"与"用户故意删/绕掉推子的新图"：
    // · 文件里没有标记 = 老工程 → 迁移（用户一打开就能看到并能改接推子）；
    // · 有标记 = 已是推子时代 → 原样尊重用户接线（不再塞回去）。
    // 迁移后参数取默认（0dB/居中），随后由引擎按模型的 track.volume/pan 同步。
    const bool already_migrated = (bool) graph_var.getProperty (kKeyFaderMigrated, false);
    if (! already_migrated && graph.FindFaderNode() == kInvalidNodeID)
        _graphs_to_migrate_fader.push_back (track_id);   // 第二阶段统一迁移（见 ApplyPendingFaderMigration）
}

// 第二阶段迁移 —— 必须在**所有图的节点 ID 都恢复完之后**才插入推子节点。
// 否则新分配的 ID 会与后面恢复的图里读出来的 ID 撞号（跨图重复），引擎按 ID 索引的
// 节点表互相覆盖 → 推子建不出来 → 链路断裂（实测：加载真实工程整轨静音）。
void ProjectModel::ApplyPendingFaderMigration()
{
    for (const int track_id : _graphs_to_migrate_fader)
        MigrateGraphToFaderNode (track_id);
    _graphs_to_migrate_fader.clear();
}

// 给一张老图补上推子节点：插在"喂给输出节点的那些节点"与输出节点之间。
void ProjectModel::MigrateGraphToFaderNode (int track_id)
{
    auto& graph = GetOrCreateTrackGraph (track_id);
    if (graph.FindFaderNode() != kInvalidNodeID)
        return;
    {
        const MixNodeID out = graph.GetOutputNode();
        const auto* out_node = graph.GetNode (out);
        if (out != kInvalidNodeID && out_node != nullptr)
        {
            std::vector<MixConnection> into_output;
            for (const auto& conn : graph.GetConnections())
                if (conn.dest.node_id == out)
                    into_output.push_back (conn);

            if (! into_output.empty())
            {
                const MixNodeID fader = graph.AddNode (MixNodeType::kFader);
                graph.SetNodePosition (fader, juce::jmax (0, out_node->pos_x - 90), out_node->pos_y);

                // 逐根改线：上游 → 推子 → 输出（与 UI 加节点的自动串联一致）。
                for (const auto& conn : into_output)
                {
                    graph.RemoveConnection (conn.source, conn.dest);
                    const auto e1 = graph.AddConnection (conn.source, { fader, 0 });
                    const auto e2 = graph.AddConnection ({ fader, 1 }, conn.dest);
                    if (e1.IsError() || e2.IsError())
                        juce::Logger::writeToLog ("fader migrate: src->fader: " + e1.message
                                                  + " | fader->out: " + e2.message);
                }
            }
        }
    }
}

//==============================================================================
// 环路熔断
bool ProjectModel::BreakTopologyCycle (juce::String& message)
{
    // 构建全局有向图：节点 = 所有轨道/组图节点；边 = 模型连线 + 组路由（Post/Pre-FX）。
    std::map<MixNodeID, std::vector<MixNodeID>> adjacency;
    std::set<std::pair<MixNodeID, MixNodeID>> edge_set;

    // 组不再在 Tracks 树：遍历全部图（轨道 + 组）。
    for (const auto& graph_entry : _track_graphs)
    {
        const int track_id = graph_entry.first;
        const auto& graph = graph_entry.second;

        for (const auto& connection : graph.GetConnections())
        {
            adjacency[connection.source.node_id].push_back (connection.dest.node_id);
            edge_set.insert ({ connection.source.node_id, connection.dest.node_id });
        }

        // 组路由边：本轨道输出节点 -> 每个目标组输入节点（Post 与 Pre-FX 都算）。
        const auto add_target_edges = [&] (const std::vector<int>& targets)
        {
            for (const int target : targets)
            {
                if (target <= 0)
                    continue;
                const auto* target_graph = GetTrackGraph (target);
                if (target_graph != nullptr && target_graph->GetInputNode() != kInvalidNodeID)
                {
                    adjacency[graph.GetOutputNode()].push_back (target_graph->GetInputNode());
                    edge_set.insert ({ graph.GetOutputNode(), target_graph->GetInputNode() });
                }
            }
        };
        add_target_edges (graph.GetTargetGroupIds());
        add_target_edges (graph.GetPreFxTargetGroupIds());
        ignoreUnused (track_id);
    }

    if (adjacency.empty())
        return false;

    // DFS 检测有向环。
    enum class VisitState { kUnvisited, kVisiting, kDone };
    std::map<MixNodeID, VisitState> state;
    std::map<MixNodeID, MixNodeID> parent;
    std::vector<MixNodeID> cycle;

    std::function<bool (MixNodeID)> dfs = [&] (MixNodeID node)
    {
        state[node] = VisitState::kVisiting;
        for (const MixNodeID next : adjacency[node])
        {
            if (state[next] == VisitState::kVisiting)
            {
                // 发现环：提取 next -> ... -> node 的路径。
                cycle.clear();
                cycle.push_back (next);
                for (MixNodeID cursor = node; cursor != next; cursor = parent[cursor])
                    cycle.push_back (cursor);
                return true;
            }
            if (state[next] == VisitState::kUnvisited)
            {
                parent[next] = node;
                if (dfs (next))
                    return true;
            }
        }
        state[node] = VisitState::kDone;
        return false;
    };

    for (const auto& entry : adjacency)
    {
        if (state[entry.first] == VisitState::kUnvisited && dfs (entry.first))
            break;
    }

    if (cycle.empty())
        return false;

    // 环内边集合。
    std::set<std::pair<MixNodeID, MixNodeID>> cycle_edges;
    for (size_t i = 0; i < cycle.size(); ++i)
        cycle_edges.insert ({ cycle[i], cycle[(i + 1) % cycle.size()] });

    // 优先切断“环内第一条被添加的连线”（按图遍历顺序）。
    for (auto& graph_entry : _track_graphs)
    {
        auto& graph = graph_entry.second;

        for (const auto& connection : graph.GetConnections())
        {
            const auto edge = std::make_pair (connection.source.node_id, connection.dest.node_id);
            if (cycle_edges.find (edge) != cycle_edges.end())
            {
                graph.RemoveConnection (connection.source, connection.dest);
                message = juce::String (u8"环路检测失败：已自动切断 [Node ")
                          + juce::String (connection.source.node_id)
                          + juce::String (u8"] 至 [Node ") + juce::String (connection.dest.node_id)
                          + juce::String (u8"] 的连接以避免死锁");
                return true;
            }
        }
    }

    // 纯组路由环：切断环内第一条组路由（移除该目标，列表清空 = Master）。
    for (auto& graph_entry : _track_graphs)
    {
        auto& graph = graph_entry.second;
        for (const int target : graph.GetTargetGroupIds())
        {
            if (target <= 0)
                continue;
            const auto* target_graph = GetTrackGraph (target);
            if (target_graph == nullptr || target_graph->GetInputNode() == kInvalidNodeID)
                continue;

            const auto edge = std::make_pair (graph.GetOutputNode(), target_graph->GetInputNode());
            if (cycle_edges.find (edge) != cycle_edges.end())
            {
                graph.RemoveTargetGroup (target);
                message = juce::String (u8"环路检测失败：已自动切断 轨道 ")
                          + juce::String (graph_entry.first) + juce::String (u8" 的组路由以避免死锁");
                return true;
            }
        }
        for (const int target : graph.GetPreFxTargetGroupIds())
        {
            if (target <= 0)
                continue;
            const auto* target_graph = GetTrackGraph (target);
            if (target_graph == nullptr || target_graph->GetInputNode() == kInvalidNodeID)
                continue;

            const auto edge = std::make_pair (graph.GetOutputNode(), target_graph->GetInputNode());
            if (cycle_edges.find (edge) != cycle_edges.end())
            {
                graph.RemovePreFxTargetGroup (target);
                message = juce::String (u8"环路检测失败：已自动切断 轨道 ")
                          + juce::String (graph_entry.first) + juce::String (u8" 的 Pre-FX 组路由以避免死锁");
                return true;
            }
        }
    }

    return false;
}

const NodeGraphModel* ProjectModel::GetTrackGraph (int track_id) const noexcept
{
    const auto it = _track_graphs.find (track_id);
    return it != _track_graphs.end() ? &it->second : nullptr;
}

//==============================================================================
// A4：未保存标记。已脏时不重复通知 —— 加载工程会连续写入几百次，
// 只在状态由"干净 -> 脏"时刷一次标题，避免疯狂 setName。
//==============================================================================
void ProjectModel::MarkProjectDirty()
{
    if (_project_dirty)
        return;
    _project_dirty = true;
    if (OnProjectDirtyChanged)
        OnProjectDirtyChanged (true);
}

void ProjectModel::ClearProjectDirty()
{
    if (! _project_dirty)
        return;
    _project_dirty = false;
    if (OnProjectDirtyChanged)
        OnProjectDirtyChanged (false);
}

void ProjectModel::valueTreeChildAdded (juce::ValueTree& parent_tree, juce::ValueTree& child)
{
    // 增删片段 = 索引失效（含 pattern 嵌套里的片段）。
    MarkClipIndexDirty();
    // 标记增删 -> 重算扁平地图（音频推进/网格都读它）。
    if (parent_tree.getType() == kNodeTempoMap || child.getType() == kNodeTempoMap)
        RebuildTempoMap();
    else if (child.getType() == kTypeAutomationPoint
             || parent_tree.getType() == kNodeAutomationPoints
             || child.getType() == juce::Identifier ("Clip"))
        RebuildTempoCurve();   // 自动化拐点变了，积分曲线必须跟着重算
    MarkProjectDirty();
}

void ProjectModel::valueTreeChildRemoved (juce::ValueTree& parent_tree, juce::ValueTree& child, int)
{
    MarkClipIndexDirty();
    if (parent_tree.getType() == kNodeTempoMap || child.getType() == kNodeTempoMap)
        RebuildTempoMap();
    else if (child.getType() == kTypeAutomationPoint
             || parent_tree.getType() == kNodeAutomationPoints
             || child.getType() == juce::Identifier ("Clip"))
        RebuildTempoCurve();
    MarkProjectDirty();
}

void ProjectModel::valueTreeChildOrderChanged (juce::ValueTree&, int, int)
{
    MarkProjectDirty();
}

void ProjectModel::valueTreeParentChanged (juce::ValueTree&)
{
    MarkProjectDirty();
}

void ProjectModel::valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property)
{
    ignoreUnused (tree);
    // 片段 id 被改写（极少见，但 MCP/导入可能这么做）→ id 索引必须重建。
    if (property == kPropClipId)
        MarkClipIndexDirty();
    // A4：任何工程数据变动都标脏。播放状态是运行时状态
    //（引擎每帧同步 SetPlaying），不算"未保存的改动"，特意排除。
    if (property != kPropPlaying)
        MarkProjectDirty();

    // 速度/拍号标记的属性也走这里（tree 是那个 Tempo 子节点）。
    const bool is_tempo_marker = (tree.getType() == kTypeTempoMarker);
    // BPM 自动化的目标/端点/控制点变更 → 积分曲线重算。
    const bool is_bpm_automation_edit =
        (tree.getType() == juce::Identifier ("Clip")
         && (property == kPropAutomationTarget || property == kPropAutomationCurveMode
             || property == kPropClipStartBeat || property == kPropClipLengthBeats))
        || (tree.getType() == kTypeAutomationPoint
            && (property == kPropAutomationPointBeat || property == kPropAutomationPointValue
                || property == kPropAutomationPointTension));
    if (is_bpm_automation_edit)
        RebuildTempoCurve();

    if (property == kPropBpm && ! is_tempo_marker)
        _bpm.store ((double) _state.getProperty (kPropBpm));
    else if (property == kPropTimeSigNum && ! is_tempo_marker)
        _time_sig_num = (int) _state.getProperty (kPropTimeSigNum);
    else if (property == kPropTimeSigDen && ! is_tempo_marker)
        _time_sig_den = (int) _state.getProperty (kPropTimeSigDen);
    else if (property == kPropGridDivision)
        _grid_division = (GridDivision) (int) _state.getProperty (kPropGridDivision);
    else if (property == kPropPlaying)
        _playing.store ((bool) _state.getProperty (kPropPlaying));
    else if (is_tempo_marker)
    {
        // 标记被拖动 / 改数值：重算扁平地图（音频推进与网格都读它）。
        RebuildTempoMap();
    }
    else
        return;

    // 0 拍那一段的速度/拍号变了 → 地图也要跟着重建（标记本身不用动）。
    if (! is_tempo_marker
        && (property == kPropBpm || property == kPropTimeSigNum || property == kPropTimeSigDen))
        RebuildTempoMap();

    if (OnModelChanged)
        OnModelChanged();
}
} // namespace august
