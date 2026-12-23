//==============================================================================
// ProjectModel · 自动化曲线 + Pattern 内容 + 监听器注册（从 ProjectModel.cpp 拆出）
// 职责：自动化轨道/曲线/控制点与曲线求值（EvaluateAutomation）、
// pattern 片段内部的轨道与内容（AddPattern*Track / SetPattern* 等），
// 以及 Add/RemoveModelListener 与默认轨道命名。
//==============================================================================

#include "ProjectModelInternal.h"

namespace august {

//==============================================================================
// 自动化曲线（ P2-6，Bug #0）

int ProjectModel::AddAutomationTrack()
{
    const int track_id = AddTrack (TrackType::kAutomation);
    return track_id;
}

bool ProjectModel::IsAutomationTrack (int track_id) const noexcept
{
    const auto track = GetTrack (track_id);
    return track.isValid()
           && (TrackType) (int) track.getProperty (kPropTrackType) == TrackType::kAutomation;
}

int ProjectModel::AddAutomationClip (int track_id, double start_beat, double length_beats)
{
    auto track = GetTrack (track_id);
    if (! track.isValid()
        || (TrackType) (int) track.getProperty (kPropTrackType) != TrackType::kAutomation)
        return -1;

    auto clips = track.getOrCreateChildWithName (kNodeClips, nullptr);

    juce::ValueTree new_clip (juce::Identifier ("Clip"));
    new_clip.setProperty (kPropClipId, _next_clip_id, nullptr);
    new_clip.setProperty (kPropClipStartBeat, juce::jmax (0.0, start_beat), nullptr);
    new_clip.setProperty (kPropClipLengthBeats, juce::jmax (0.25, length_beats), nullptr);
    new_clip.setProperty (kPropClipFileName, "Automation", nullptr);
    new_clip.setProperty (kPropAutomationTarget, juce::String(), nullptr);
    new_clip.setProperty (kPropAutomationCurveMode, 0, nullptr);
    new_clip.appendChild (juce::ValueTree (kNodeAutomationPoints), nullptr);

    clips.appendChild (new_clip, &_undo_manager);
    return _next_clip_id++;
}

// 嵌套 pattern 内自动化片段：仅对 pattern 内自动化轨道生效。
int ProjectModel::AddAutomationClipToPattern (int clip_id, int pattern_track_id,
                                               double start_beat, double length_beats)
{
    auto track = GetPatternTrack (clip_id, pattern_track_id);
    if (! track.isValid()
        || (TrackType) (int) track.getProperty (kPropTrackType) != TrackType::kAutomation)
        return -1;

    auto clips = track.getOrCreateChildWithName (kNodeClips, nullptr);

    juce::ValueTree new_clip (juce::Identifier ("Clip"));
    new_clip.setProperty (kPropClipId, _next_clip_id, nullptr);
    new_clip.setProperty (kPropClipStartBeat, juce::jmax (0.0, start_beat), nullptr);
    new_clip.setProperty (kPropClipLengthBeats, juce::jmax (0.25, length_beats), nullptr);
    new_clip.setProperty (kPropClipFileName, "Automation", nullptr);
    new_clip.setProperty (kPropAutomationTarget, juce::String(), nullptr);
    new_clip.setProperty (kPropAutomationCurveMode, 0, nullptr);
    new_clip.appendChild (juce::ValueTree (kNodeAutomationPoints), nullptr);

    clips.appendChild (new_clip, &_undo_manager);
    return _next_clip_id++;
}

bool ProjectModel::IsAutomationClip (int clip_id) const noexcept
{
    auto clip = GetClip (clip_id);
    return clip.isValid() && clip.getChildWithName (kNodeAutomationPoints).isValid();
}

void ProjectModel::SetAutomationTarget (int clip_id, const juce::String& target)
{
    auto clip = GetClip (clip_id);
    if (clip.isValid())
        clip.setProperty (kPropAutomationTarget, target, &_undo_manager);
}

// （录制自动化）：按目标串找自动化片段。
int ProjectModel::FindAutomationClipForTarget (const juce::String& target) const noexcept
{
    if (target.isEmpty())
        return 0;
    const auto tracks = GetTracksTree();
    for (const auto& track : tracks)
    {
        const auto clips = track.getChildWithName (kNodeClips);
        for (const auto& clip : clips)
            if (clip.getProperty (kPropAutomationTarget).toString() == target)
                return (int) clip.getProperty (kPropClipId);
    }
    return 0;
}

// （录制自动化修正）：把当前值写到该目标"在播放头处所在的"自动化片段里。
// · 不新建片段（用户要求：录制只是给已有片段赋值）；
// · 只在片段时间范围内写（范围外返回 false，直接不写）；
// · 关键点拍位相对**片段起点**存储 —— 与 ApplyAutomationForBlock 的
// `relative_beat = block_start_beat - snap.start_beat` 完全一致。旧实现直接把
// 全局拍位当相对拍位存，导致"片段不在 0 拍时曲线整体错位"。
bool ProjectModel::WriteAutomationPointAtBeat (const juce::String& target,
                                               double global_beat, double value)
{
    if (target.isEmpty())
        return false;

    const auto tracks = GetTracksTree();
    for (const auto& track : tracks)
    {
        const auto clips = track.getChildWithName (kNodeClips);
        for (const auto& clip : clips)
        {
            if (clip.getProperty (kPropAutomationTarget).toString() != target)
                continue;

            const double start = (double) clip.getProperty (kPropClipStartBeat);
            const double length = juce::jmax (1.0e-6,
                                              (double) clip.getProperty (kPropClipLengthBeats));
            if (global_beat < start || global_beat >= start + length)
                continue;   // 播放头不在这个片段内 —— 跳过（继续找可能重叠的同目标片段）。

            const int clip_id = (int) clip.getProperty (kPropClipId);
            AddAutomationPoint (clip_id, global_beat - start, value);
            return true;
        }
    }
    return false;
}

juce::String ProjectModel::GetAutomationTarget (int clip_id) const noexcept{
    auto clip = GetClip (clip_id);
    return clip.isValid() ? clip.getProperty (kPropAutomationTarget).toString() : juce::String();
}

void ProjectModel::SetAutomationCurveMode (int clip_id, int curve_mode)
{
    auto clip = GetClip (clip_id);
    if (clip.isValid())
        clip.setProperty (kPropAutomationCurveMode, juce::jlimit (0, 2, curve_mode), &_undo_manager);
}

int ProjectModel::GetAutomationCurveMode (int clip_id) const noexcept
{
    auto clip = GetClip (clip_id);
    return clip.isValid() ? (int) clip.getProperty (kPropAutomationCurveMode, 0) : 0;
}

int ProjectModel::AddAutomationPoint (int clip_id, double beat, double value)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return -1;

    auto points = clip.getOrCreateChildWithName (kNodeAutomationPoints, &_undo_manager);
    // 同一拍已有关键点：先删除旧点（后添加的生效；Bug：此前残留重复点，
    // 求值/命中取到旧点，用户看到"取了高的那个"）。
    const double snapped_beat = juce::jmax (0.0, beat);
    // 关键点超过片段当前长度时把片段拓宽（像 MIDI 片段一样）。
    if (snapped_beat > (double) clip.getProperty (kPropClipLengthBeats, 0.0))
        clip.setProperty (kPropClipLengthBeats, snapped_beat, &_undo_manager);
    for (const auto& old : points)
    {
        if (std::fabs ((double) old.getProperty (kPropAutomationPointBeat) - snapped_beat) < 1e-9)
            points.removeChild (old, &_undo_manager);
    }

    juce::ValueTree point (kTypeAutomationPoint);
    point.setProperty (kPropAutomationPointId, _next_note_id, nullptr);   // 共用 id 计数器
    point.setProperty (kPropAutomationPointBeat, snapped_beat, nullptr);
    point.setProperty (kPropAutomationPointValue, juce::jlimit (0.0, 1.0, value), nullptr);
    points.appendChild (point, &_undo_manager);
    return _next_note_id++;
}

void ProjectModel::RemoveAutomationPoint (int clip_id, int point_id)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    auto points = clip.getChildWithName (kNodeAutomationPoints);
    if (! points.isValid())
        return;
    for (const auto& point : points)
    {
        if ((int) point.getProperty (kPropAutomationPointId) == point_id)
        {
            points.removeChild (point, &_undo_manager);
            return;
        }
    }
}

void ProjectModel::RemoveAutomationPointsAtBeat (int clip_id, double beat)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    auto points = clip.getChildWithName (kNodeAutomationPoints);
    if (! points.isValid())
        return;
    std::vector<juce::ValueTree> to_remove;
    for (const auto& point : points)
    {
        if (std::fabs ((double) point.getProperty (kPropAutomationPointBeat) - beat) < 1e-9)
            to_remove.push_back (point);
    }
    for (const auto& point : to_remove)
        points.removeChild (point, &_undo_manager);
}

void ProjectModel::SetAutomationPoint (int clip_id, int point_id, double beat, double value)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    auto points = clip.getChildWithName (kNodeAutomationPoints);
    if (! points.isValid())
        return;
    for (auto point : points)
    {
        if ((int) point.getProperty (kPropAutomationPointId) == point_id)
        {
            const double new_beat = juce::jmax (0.0, beat);
            point.setProperty (kPropAutomationPointBeat, new_beat, &_undo_manager);
            point.setProperty (kPropAutomationPointValue, juce::jlimit (0.0, 1.0, value), &_undo_manager);
            // 把关键点向右拖出时片段跟着拓宽。
            if (new_beat > (double) clip.getProperty (kPropClipLengthBeats, 0.0))
                clip.setProperty (kPropClipLengthBeats, new_beat, &_undo_manager);
            return;
        }
    }
}

int ProjectModel::GetNumAutomationPoints (int clip_id) const noexcept
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return 0;
    const auto points = clip.getChildWithName (kNodeAutomationPoints);
    return points.isValid() ? points.getNumChildren() : 0;
}

juce::ValueTree ProjectModel::GetAutomationPoint (int clip_id, int point_id) const noexcept
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return {};
    const auto points = clip.getChildWithName (kNodeAutomationPoints);
    if (! points.isValid())
        return {};
    for (const auto& point : points)
    {
        if ((int) point.getProperty (kPropAutomationPointId) == point_id)
            return point;
    }
    return {};
}

std::vector<std::pair<double, double>> ProjectModel::GetAutomationPoints (int clip_id) const
{
    std::vector<std::pair<double, double>> result;
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return result;
    const auto points = clip.getChildWithName (kNodeAutomationPoints);
    if (! points.isValid())
        return result;
    for (const auto& point : points)
    {
        result.emplace_back ((double) point.getProperty (kPropAutomationPointBeat),
                             (double) point.getProperty (kPropAutomationPointValue));
    }
    std::sort (result.begin(), result.end());
    return result;
}

double ProjectModel::EvaluateAutomation (int curve_mode,
                                         const std::vector<std::pair<double, double>>& points,
                                         double beat)
{
    // 旧接口保留（张力按 0 处理 = 与原实现逐点一致），
    // 真正的求值收敛到 august::EvaluateAutomationKeys。
    std::vector<august::AutomationKey> keys;
    keys.reserve (points.size());
    for (const auto& p : points)
        keys.push_back ({ p.first, p.second, 0.0 });
    return august::EvaluateAutomationKeys (curve_mode, keys, beat);
}

double ProjectModel::EvaluateAutomationKeys (int curve_mode,
                                             const std::vector<august::AutomationKey>& keys,
                                             double beat)
{
    return august::EvaluateAutomationKeys (curve_mode, keys, beat);
}

std::vector<august::AutomationKey> ProjectModel::GetAutomationKeys (int clip_id) const
{
    std::vector<august::AutomationKey> keys;
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return keys;
    auto points = clip.getChildWithName (kNodeAutomationPoints);
    if (! points.isValid())
        return keys;

    for (const auto& point : points)
    {
        august::AutomationKey key;
        key.beat = (double) point.getProperty (kPropAutomationPointBeat);
        key.value = juce::jlimit (0.0, 1.0, (double) point.getProperty (kPropAutomationPointValue));
        // 旧工程没有 tension → getProperty 给默认 0（直线），行为不变。
        key.tension = juce::jlimit (-1.0, 1.0,
                                    (double) point.getProperty (kPropAutomationPointTension, 0.0));
        keys.push_back (key);
    }
    std::stable_sort (keys.begin(), keys.end(),
                      [] (const august::AutomationKey& a, const august::AutomationKey& b)
                      { return a.beat < b.beat; });
    return keys;
}

std::vector<ProjectModel::AutomationKeyInfo> ProjectModel::GetAutomationKeyInfos (int clip_id) const
{
    std::vector<AutomationKeyInfo> result;
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return result;
    auto points = clip.getChildWithName (kNodeAutomationPoints);
    if (! points.isValid())
        return result;

    for (const auto& point : points)
    {
        AutomationKeyInfo info;
        info.id = (int) point.getProperty (kPropAutomationPointId);
        info.beat = (double) point.getProperty (kPropAutomationPointBeat);
        info.value = juce::jlimit (0.0, 1.0, (double) point.getProperty (kPropAutomationPointValue));
        info.tension = juce::jlimit (-1.0, 1.0,
                                     (double) point.getProperty (kPropAutomationPointTension, 0.0));
        result.push_back (info);
    }
    // 与 GetAutomationPoints 一致：同拍时后添加的排在后面（求值时覆盖前面的）。
    std::stable_sort (result.begin(), result.end(),
                      [] (const AutomationKeyInfo& a, const AutomationKeyInfo& b)
                      { return a.beat < b.beat; });
    return result;
}

double ProjectModel::GetAutomationPointTension (int clip_id, int point_id) const
{
    const auto point = GetAutomationPoint (clip_id, point_id);
    if (! point.isValid())
        return 0.0;
    return juce::jlimit (-1.0, 1.0, (double) point.getProperty (kPropAutomationPointTension, 0.0));
}

void ProjectModel::SetAutomationPointTension (int clip_id, int point_id, double tension)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    auto points = clip.getChildWithName (kNodeAutomationPoints);
    if (! points.isValid())
        return;
    for (auto point : points)
    {
        if ((int) point.getProperty (kPropAutomationPointId) == point_id)
        {
            const double clamped = juce::jlimit (-1.0, 1.0, tension);
            // 0 直接删属性：旧版本读回来也是 0，工程文件保持干净。
            if (std::fabs (clamped) < 1.0e-6)
                point.removeProperty (kPropAutomationPointTension, &_undo_manager);
            else
                point.setProperty (kPropAutomationPointTension, clamped, &_undo_manager);
            return;
        }
    }
}

//==============================================================================
// 监听器（必须经这里注册：挂在长期存活的 _state 句柄上）

juce::ValueTree ProjectModel::GetPatternData (int clip_id) noexcept
{
    auto clip = GetClip (clip_id);
    return clip.isValid() ? clip.getChildWithName (juce::Identifier ("PatternData"))
                          : juce::ValueTree();
}

const juce::ValueTree ProjectModel::GetPatternData (int clip_id) const noexcept
{
    auto clip = GetClip (clip_id);
    return clip.isValid() ? clip.getChildWithName (juce::Identifier ("PatternData"))
                          : juce::ValueTree();
}

juce::ValueTree ProjectModel::GetPatternTracks (int clip_id) noexcept
{
    const auto data = GetPatternData (clip_id);
    return data.isValid() ? data.getChildWithName (kNodeTracks) : juce::ValueTree();
}

const juce::ValueTree ProjectModel::GetPatternTracks (int clip_id) const noexcept
{
    const auto data = GetPatternData (clip_id);
    return data.isValid() ? data.getChildWithName (kNodeTracks) : juce::ValueTree();
}

// 嵌套轨道与主树轨道规格完全一致：id/name/type/colour/
// volume/pan/muted/soloed 全量属性 + 各自独立节点图（混音）。

int ProjectModel::AddPatternAudioTrack (int clip_id)
{
    auto tracks = GetPatternTracks (clip_id);
    if (! tracks.isValid())
        return -1;

    auto new_track = MakePatternTrackNode (_next_track_id, TrackType::kAudio,
                                           "Pattern Audio " + juce::String (tracks.getNumChildren() + 1),
                                           tracks.getNumChildren());
    const int new_track_id = _next_track_id;
    tracks.appendChild (new_track, &_undo_manager);

    // pattern 内轨道有独立节点图（AudioIn -> TrackAudioOut，与主树一致）。
    // c：默认出口 = 所在 pattern 的组（不是 MasterBus），之后可随意改。
    GetOrCreateTrackGraph (new_track_id);
    RoutePatternTrackToGroup (clip_id, new_track_id);
    return _next_track_id++;
}

int ProjectModel::AddPatternInstrumentTrack (int clip_id)
{
    auto tracks = GetPatternTracks (clip_id);
    if (! tracks.isValid())
        return -1;

    auto new_track = MakePatternTrackNode (_next_track_id, TrackType::kInstrument,
                                           "Pattern Instr " + juce::String (tracks.getNumChildren() + 1),
                                           tracks.getNumChildren());
    const int new_track_id = _next_track_id;
    tracks.appendChild (new_track, &_undo_manager);

    // 乐器轨默认图（MidiIn -> 内置乐器 -> TrackAudioOut，与主树一致）。
    // c：默认出口 = 所在 pattern 的组（不是 MasterBus）。
    GetOrCreateTrackGraph (new_track_id);
    RoutePatternTrackToGroup (clip_id, new_track_id);
    return _next_track_id++;
}

int ProjectModel::AddPatternAutomationTrack (int clip_id)
{
    auto tracks = GetPatternTracks (clip_id);
    if (! tracks.isValid())
        return -1;

    auto new_track = MakePatternTrackNode (_next_track_id, TrackType::kAutomation,
                                           "Pattern Auto " + juce::String (tracks.getNumChildren() + 1),
                                           tracks.getNumChildren());
    tracks.appendChild (new_track, &_undo_manager);
    return _next_track_id++;
}

void ProjectModel::RemovePatternTrack (int clip_id, int pattern_track_id)
{
    auto tracks = GetPatternTracks (clip_id);
    if (! tracks.isValid())
        return;
    for (const auto& track : tracks)
    {
        if ((int) track.getProperty (kPropTrackId) == pattern_track_id)
        {
            tracks.removeChild (track, &_undo_manager);
            return;
        }
    }
}

juce::ValueTree ProjectModel::GetPatternTrack (int clip_id, int pattern_track_id) noexcept
{
    const auto tracks = GetPatternTracks (clip_id);
    if (! tracks.isValid())
        return {};
    for (const auto& track : tracks)
    {
        if ((int) track.getProperty (kPropTrackId) == pattern_track_id)
            return track;
    }
    return {};
}

const juce::ValueTree ProjectModel::GetPatternTrack (int clip_id, int pattern_track_id) const noexcept
{
    const auto tracks = GetPatternTracks (clip_id);
    if (! tracks.isValid())
        return {};
    for (const auto& track : tracks)
    {
        if ((int) track.getProperty (kPropTrackId) == pattern_track_id)
            return track;
    }
    return {};
}

void ProjectModel::SetPatternTrackName (int clip_id, int pattern_track_id,
                                        const juce::String& new_name)
{
    auto track = GetPatternTrack (clip_id, pattern_track_id);
    if (! track.isValid())
        return;
    track.setProperty (kPropTrackName, new_name, &_undo_manager);
}

void ProjectModel::SetPatternTrackColour (int clip_id, int pattern_track_id, int colour_argb)
{
    auto track = GetPatternTrack (clip_id, pattern_track_id);
    if (! track.isValid())
        return;
    track.setProperty (kPropTrackColour, colour_argb, &_undo_manager);
}

void ProjectModel::MovePatternTrack (int clip_id, int pattern_track_id, int delta)
{
    auto tracks = GetPatternTracks (clip_id);
    if (! tracks.isValid())
        return;

    const int num_tracks = tracks.getNumChildren();
    int current_index = -1;
    for (int i = 0; i < num_tracks; ++i)
    {
        if ((int) tracks.getChild (i).getProperty (kPropTrackId) == pattern_track_id)
        {
            current_index = i;
            break;
        }
    }
    if (current_index < 0)
        return;

    const int new_index = juce::jlimit (0, num_tracks - 1, current_index + delta);
    if (new_index != current_index)
        tracks.moveChild (current_index, new_index, &_undo_manager);
}

void ProjectModel::SetPatternTrackMuted (int clip_id, int pattern_track_id, bool muted)
{
    auto track = GetPatternTrack (clip_id, pattern_track_id);
    if (! track.isValid())
        return;
    track.setProperty (kPropTrackMuted, muted, &_undo_manager);
}

void ProjectModel::SetPatternTrackSoloed (int clip_id, int pattern_track_id, bool soloed)
{
    auto track = GetPatternTrack (clip_id, pattern_track_id);
    if (! track.isValid())
        return;
    track.setProperty (kPropTrackSoloed, soloed, &_undo_manager);
}

bool ProjectModel::IsPatternTrackMuted (int clip_id, int pattern_track_id) const noexcept
{
    const auto track = GetPatternTrack (clip_id, pattern_track_id);
    return track.isValid() && (bool) track.getProperty (kPropTrackMuted, false);
}

bool ProjectModel::IsPatternTrackSoloed (int clip_id, int pattern_track_id) const noexcept
{
    const auto track = GetPatternTrack (clip_id, pattern_track_id);
    return track.isValid() && (bool) track.getProperty (kPropTrackSoloed, false);
}

void ProjectModel::SetPatternTrackTargetGroups (int clip_id, int pattern_track_id,
                                                const std::vector<int>& group_ids)
{
    auto track = GetPatternTrack (clip_id, pattern_track_id);
    if (! track.isValid())
        return;

    juce::Array<juce::var> target_array;
    for (const int g : group_ids)
    {
        if (IsGroup (g) && ! target_array.contains (g))
            target_array.add (g);
    }
    if (target_array.isEmpty())
        track.removeProperty (kKeyTargetGroups, &_undo_manager);
    else
        track.setProperty (kKeyTargetGroups, target_array, &_undo_manager);
}

std::vector<int> ProjectModel::GetPatternTrackTargetGroups (int clip_id,
                                                            int pattern_track_id) const
{
    std::vector<int> result;
    const auto track = GetPatternTrack (clip_id, pattern_track_id);
    if (! track.isValid())
        return result;
    const auto target_var = track.getProperty (kKeyTargetGroups, juce::var());
    if (! target_var.isArray())
        return result;
    for (const auto& g : *target_var.getArray())
        result.push_back ((int) g);
    return result;
}

int ProjectModel::GetPatternNumTracks (int clip_id) const noexcept
{
    const auto tracks = GetPatternTracks (clip_id);
    return tracks.isValid() ? tracks.getNumChildren() : 0;
}

int ProjectModel::AddAudioClipToPattern (int clip_id, int pattern_track_id, double start_beat,
                                         double length_beats, const juce::File& file_path)
{
    // 与主树 AddAudioClip 走同一份建节点实现（内外一视同仁）。
    return AddClipToTrackTree (GetPatternTrack (clip_id, pattern_track_id),
                               start_beat, length_beats, file_path, false);
}

int ProjectModel::AddMIDIClipToPattern (int clip_id, int pattern_track_id, double start_beat,
                                        double length_beats)
{
    // 与主树 AddMIDIClip 同一份实现（Notes 子树等细节不再两处维护）。
    return AddClipToTrackTree (GetPatternTrack (clip_id, pattern_track_id),
                               start_beat, length_beats, juce::File(), true);
}

double ProjectModel::GetPatternLoopLength (int clip_id) const noexcept
{
    // patternLength = 单个循环长度（与片段长度分离）。
    // 旧工程无该属性时回退片段长度（保证 4 拍以上循环可用）。
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return 4.0;
    return juce::jmax (4.0, (double) clip.getProperty (kKeyPatternLength,
                                                       clip.getProperty (kPropClipLengthBeats)));
}

void ProjectModel::SetPatternLoopLength (int clip_id, double beats)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    clip.setProperty (kKeyPatternLength, juce::jmax (4.0, beats), &_undo_manager);
}

void ProjectModel::AddModelListener (juce::ValueTree::Listener* listener)
{
    if (listener != nullptr)
        _state.addListener (listener);
}

void ProjectModel::RemoveModelListener (juce::ValueTree::Listener* listener)
{
    if (listener != nullptr)
        _state.removeListener (listener);
}

juce::String ProjectModel::MakeTrackName (TrackType type)
{
    if (type == TrackType::kAudio)
        return juce::String (u8"音频 ") + juce::String (++_audio_track_counter);
    if (type == TrackType::kPattern)
        return juce::String (u8"循环 ") + juce::String (++_pattern_track_counter);
    if (type == TrackType::kAutomation)
        return juce::String (u8"自动化 ") + juce::String (++_automation_track_counter);
    return juce::String (u8"乐器 ") + juce::String (++_instrument_track_counter);
}
} // namespace august
