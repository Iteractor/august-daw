//==============================================================================
// ProjectModel · 组 / 组路由 / 模块 / 轨道属性（第 23 轮从 ProjectModel.cpp 拆出）
//
// 职责：组（Group）的增删改查、轨道 -> 组的悬挂与 Pre-FX 抽头校验
//       （ValidateGroupTarget 做反向可达 DFS 环路检查）、节点级路由目标、
//       模块（Module）的增删改查与轨道归属，以及轨道名称/颜色/推子/声像/
//       静音/独奏/插件信息等属性的 Setter/Getter。
//==============================================================================

#include "ProjectModelInternal.h"

namespace august {

//==============================================================================
// 组（第 8 轮重构）：Groups -> Group(id/name/colour)。组不是轨道；
// 组的节点图仍存于 _track_graphs（键 = 组 ID），路由/插件与普通轨道一致。
juce::ValueTree ProjectModel::GetGroupTree (int group_id) const noexcept
{
    const auto groups = _state.getChildWithName (kNodeGroups);
    if (! groups.isValid())
        return {};
    for (const auto& group : groups)
    {
        if ((int) group.getProperty (kPropGroupId) == group_id)
            return group;
    }
    return {};
}

bool ProjectModel::IsGroup (int group_id) const noexcept
{
    return GetGroupTree (group_id).isValid();
}

//==============================================================================
// 第 154 轮：Master = 组 0（固定存在、不可删除）。幂等。
// 颜色用主界面主输出的蓝（与通道条里 Master 一致）。
//==============================================================================
void ProjectModel::EnsureMasterGroup()
{
    if (GetGroupTree (0).isValid())
        return;

    auto groups = _state.getOrCreateChildWithName (kNodeGroups, nullptr);
    if (! groups.isValid())
        return;

    juce::ValueTree group (kTypeGroup);
    group.setProperty (kPropGroupId, 0, nullptr);
    group.setProperty (kPropGroupName, juce::String ("Master"), nullptr);
    group.setProperty (kPropGroupColour, (int) 0xff4a90d9, nullptr);
    // 插到最前面：编组界面里 Master 永远第一行。
    groups.addChild (group, 0, nullptr);
    // 不给图：懒创建（CreateTrackGraph 看到 IsGroup(0) 会给 GroupAudioIn ->
    // GroupAudioOut 的默认图）。这里主动建一次，保证"打开工程就有图可看"。
    GetOrCreateTrackGraph (0);
}

int ProjectModel::AddGroup (const juce::String& name)
{
    auto groups = _state.getOrCreateChildWithName (kNodeGroups, &_undo_manager);
    juce::ValueTree group (kTypeGroup);
    // 组与轨道共用实体 ID 空间（组图存于 _track_graphs，ID 冲突会互相覆盖）。
    const int group_id = _next_track_id++;
    group.setProperty (kPropGroupId, group_id, &_undo_manager);
    group.setProperty (kPropGroupName,
                       name.isEmpty() ? juce::String ("Group " + juce::String (group_id)) : name,
                       &_undo_manager);
    group.setProperty (kPropGroupColour,
                       (int) kTrackColourPalette[(group_id - 1) % juce::numElementsInArray (kTrackColourPalette)],
                       &_undo_manager);
    groups.appendChild (group, &_undo_manager);

    // 组有独立节点图（GroupAudioIn -> GroupAudioOut），路由/插件与轨道一致。
    GetOrCreateTrackGraph (group_id);
    return group_id;
}

void ProjectModel::RemoveGroup (int group_id)
{
    // 第 154 轮：Master（组 0）不可删除 —— 它是唯一的设备输出路径。
    if (group_id == 0)
        return;

    auto group = GetGroupTree (group_id);
    auto groups = _state.getChildWithName (kNodeGroups);
    if (! group.isValid() || ! groups.isValid())
        return;

    // 先移除所有轨道/组对该组的目标引用（Post 与 Pre-FX 抽头都清）。
    for (auto& graph_entry : _track_graphs)
    {
        graph_entry.second.RemoveTargetGroup (group_id);
        graph_entry.second.RemovePreFxTargetGroup (group_id);
    }

    groups.removeChild (group, &_undo_manager);

    // 清理该组的节点图（引擎侧由 AudioEngine 的 valueTree 回调清理）。
    _track_graphs.erase (group_id);
}

void ProjectModel::SetGroupName (int group_id, const juce::String& new_name)
{
    auto group = GetGroupTree (group_id);
    if (group.isValid() && new_name.isNotEmpty())
        group.setProperty (kPropGroupName, new_name, &_undo_manager);
}

void ProjectModel::SetGroupColour (int group_id, int colour_argb)
{
    auto group = GetGroupTree (group_id);
    if (group.isValid())
        group.setProperty (kPropGroupColour, colour_argb, &_undo_manager);
}

juce::String ProjectModel::GetGroupName (int group_id) const noexcept
{
    const auto group = GetGroupTree (group_id);
    return group.isValid() ? group.getProperty (kPropGroupName).toString() : juce::String();
}

int ProjectModel::GetGroupColour (int group_id) const noexcept
{
    const auto group = GetGroupTree (group_id);
    return group.isValid() ? (int) group.getProperty (kPropGroupColour) : 0;
}

juce::Array<int> ProjectModel::GetGroupIds() const
{
    juce::Array<int> group_ids;
    const auto groups = _state.getChildWithName (kNodeGroups);
    for (const auto& group : groups)
    {
        // 第 154 轮：组 0 = Master，固定总线。它不参与"目标组"选择
        // （路由菜单/总览/频谱都有各自的"主总线"表示），这里排除掉。
        const int group_id = (int) group.getProperty (kPropGroupId);
        if (group_id != 0)
            group_ids.add (group_id);
    }
    return group_ids;
}

//==============================================================================
// 组目标校验（第 5 轮起；第 7 轮扇出；第 8 轮 Pre-FX 抽头）。

juce::String ProjectModel::SetTrackTargetGroup (int track_id, int group_id)
{
    if (! GetTrackAnywhere (track_id).isValid() && ! IsGroup (track_id))
        return "Track not found: " + juce::String (track_id);

    const auto error = ValidateGroupTarget (*this, track_id, group_id);
    if (error.isNotEmpty())
        return error;

    auto& graph = GetOrCreateTrackGraph (track_id);
    // Master（0）：清空全部目标（Post 与 Pre-FX 都清）。
    if (group_id == 0)
    {
        graph.SetTargetGroups ({});
        graph.SetPreFxTargetGroups ({});
        return {};
    }
    graph.SetTargetGroups ({ group_id });
    graph.RemovePreFxTargetGroup (group_id);
    return {};
}

juce::String ProjectModel::AddTrackTargetGroup (int track_id, int group_id)
{
    if (! GetTrackAnywhere (track_id).isValid() && ! IsGroup (track_id))
        return "Track not found: " + juce::String (track_id);

    auto& graph = GetOrCreateTrackGraph (track_id);
    if (graph.HasTargetGroup (group_id))
        return {};

    // 同一组不能同时作为 Post 与 Pre-FX 目标：切到 Post 前先移除 Pre-FX 条目。
    graph.RemovePreFxTargetGroup (group_id);

    const auto error = ValidateGroupTarget (*this, track_id, group_id);
    if (error.isNotEmpty())
        return error;

    graph.AddTargetGroup (group_id);
    return {};
}

juce::String ProjectModel::AddPreFxTrackTargetGroup (int track_id, int group_id)
{
    // 第 9 轮（P1-4）：废除 Post/Pre-FX 物理开关，路由一律为“完整信号”。
    // Pre-FX 接口保留为兼容别名（旧工程加载时已合并），行为与 Post 一致。
    return AddTrackTargetGroup (track_id, group_id);
}

juce::String ProjectModel::RemoveTrackTargetGroup (int track_id, int group_id)
{
    if (! GetTrackAnywhere (track_id).isValid() && ! IsGroup (track_id))
        return "Track not found: " + juce::String (track_id);

    GetOrCreateTrackGraph (track_id).RemoveTargetGroup (group_id);
    return {};
}

juce::String ProjectModel::RemovePreFxTrackTargetGroup (int track_id, int group_id)
{
    // 第 9 轮（P1-4）：兼容别名——与普通目标共用同一张路由表。
    return RemoveTrackTargetGroup (track_id, group_id);
}

void ProjectModel::RemoveTrackTargetAny (int track_id, int group_id)
{
    auto& graph = GetOrCreateTrackGraph (track_id);
    graph.RemoveTargetGroup (group_id);
    graph.RemovePreFxTargetGroup (group_id);
}

int ProjectModel::GetTrackTargetGroup (int track_id) const noexcept
{
    const auto it = _track_graphs.find (track_id);
    return it != _track_graphs.end() ? it->second.GetTargetGroupId() : 0;
}

juce::Array<int> ProjectModel::GetTrackTargetGroups (int track_id) const
{
    juce::Array<int> result;
    const auto it = _track_graphs.find (track_id);
    if (it != _track_graphs.end())
    {
        for (const int target : it->second.GetTargetGroupIds())
            result.add (target);
    }
    return result;
}

juce::Array<int> ProjectModel::GetTrackPreFxTargetGroups (int track_id) const
{
    // 第 9 轮（P1-4）：Pre-FX 已废除，返回空（旧代码调用方不再收到干信号路由）。
    ignoreUnused (track_id);
    return {};
}

bool ProjectModel::IsGroupTargetOfTrack (int track_id, int group_id) const noexcept
{
    const auto it = _track_graphs.find (track_id);
    if (it == _track_graphs.end())
        return false;
    return it->second.HasTargetGroup (group_id) || it->second.HasPreFxTargetGroup (group_id);
}

juce::String ProjectModel::SetNodeRouteTargets (int track_id, MixNodeID node_id,
                                                const std::vector<int>& group_ids)
{
    if (! GetTrackAnywhere (track_id).isValid() && ! IsGroup (track_id))
        return "Track not found: " + juce::String (track_id);

    auto& graph = GetOrCreateTrackGraph (track_id);
    const auto* node = graph.GetNode (node_id);
    if (node == nullptr)
        return "Node not found: " + juce::String (node_id);
    if (node->type != MixNodeType::kTrackAudioOut && node->type != MixNodeType::kGroupAudioOut)
        return "Route targets can only be set on output nodes";

    // 逐目标校验（组必须存在、不能成环）。
    for (const int group_id : group_ids)
    {
        if (group_id <= 0)
            continue;
        const auto error = ValidateGroupTarget (*this, track_id, group_id);
        if (error.isNotEmpty())
            return error;
    }

    graph.SetNodeRouteTargets (node_id, group_ids);
    return {};
}

juce::Array<int> ProjectModel::GetNodeRouteTargets (int track_id, MixNodeID node_id) const
{
    juce::Array<int> result;
    const auto it = _track_graphs.find (track_id);
    if (it == _track_graphs.end())
        return result;
    for (const int target : it->second.GetNodeRouteTargets (node_id))
        result.add (target);
    return result;
}

//==============================================================================
// 模块（第 7 轮）：_state 下 Modules -> Module 节点（id/name/colour/folded），
// 轨道归属存于轨道属性 moduleId（0 = 不属于任何模块）。

juce::ValueTree ProjectModel::GetModuleTree (int module_id) const noexcept
{
    const auto modules = _state.getChildWithName (kNodeModules);
    if (! modules.isValid())
        return {};
    for (const auto& module : modules)
    {
        if ((int) module.getProperty (kPropModuleId) == module_id)
            return module;
    }
    return {};
}

int ProjectModel::AddModule (const juce::String& name, const std::vector<int>& track_ids)
{
    auto modules = _state.getOrCreateChildWithName (kNodeModules, &_undo_manager);
    juce::ValueTree module (kTypeModule);
    const int module_id = g_module_next_id++;
    module.setProperty (kPropModuleId, module_id, &_undo_manager);
    module.setProperty (kPropModuleName, name.isEmpty() ? juce::String ("Module " + juce::String (module_id)) : name,
                        &_undo_manager);
    module.setProperty (kPropModuleColour,
                        (int) kTrackColourPalette[(module_id - 1) % juce::numElementsInArray (kTrackColourPalette)],
                        &_undo_manager);
    module.setProperty (kPropModuleFolded, false, &_undo_manager);
    modules.appendChild (module, &_undo_manager);

    for (const int track_id : track_ids)
        SetTrackModule (track_id, module_id);
    return module_id;
}

void ProjectModel::RemoveModule (int module_id)
{
    auto module = GetModuleTree (module_id);
    auto modules = _state.getChildWithName (kNodeModules);
    if (module.isValid() && modules.isValid())
        modules.removeChild (module, &_undo_manager);

    // 移除现有模块定义（轨道 moduleId 已恢复）。
    auto tracks = _state.getChildWithName (kNodeTracks);
    for (int i = 0; i < tracks.getNumChildren(); ++i)
    {
        auto track = tracks.getChild (i);
        if ((int) track.getProperty (kPropModuleId, 0) == module_id)
            track.removeProperty (kPropModuleId, &_undo_manager);
    }
}

void ProjectModel::SetModuleName (int module_id, const juce::String& new_name)
{
    auto module = GetModuleTree (module_id);
    if (module.isValid() && new_name.isNotEmpty())
        module.setProperty (kPropModuleName, new_name, &_undo_manager);
}

void ProjectModel::SetModuleColour (int module_id, int colour_argb)
{
    auto module = GetModuleTree (module_id);
    if (module.isValid())
        module.setProperty (kPropModuleColour, colour_argb, &_undo_manager);
}

void ProjectModel::SetModuleFolded (int module_id, bool folded)
{
    auto module = GetModuleTree (module_id);
    if (module.isValid())
        module.setProperty (kPropModuleFolded, folded, &_undo_manager);
}

bool ProjectModel::IsModuleFolded (int module_id) const noexcept
{
    const auto module = GetModuleTree (module_id);
    return module.isValid() && (bool) module.getProperty (kPropModuleFolded, false);
}

juce::String ProjectModel::GetModuleName (int module_id) const noexcept
{
    const auto module = GetModuleTree (module_id);
    return module.isValid() ? module.getProperty (kPropModuleName).toString() : juce::String();
}

int ProjectModel::GetModuleColour (int module_id) const noexcept
{
    const auto module = GetModuleTree (module_id);
    return module.isValid() ? (int) module.getProperty (kPropModuleColour) : 0;
}

juce::Array<int> ProjectModel::GetModuleIds() const
{
    juce::Array<int> ids;
    const auto modules = _state.getChildWithName (kNodeModules);
    for (const auto& module : modules)
        ids.add ((int) module.getProperty (kPropModuleId));
    return ids;
}

juce::Array<int> ProjectModel::GetTracksInModule (int module_id) const
{
    juce::Array<int> ids;
    const auto tracks = _state.getChildWithName (kNodeTracks);
    for (const auto& track : tracks)
    {
        if ((int) track.getProperty (kPropModuleId, 0) == module_id)
            ids.add ((int) track.getProperty (kPropTrackId));
    }
    return ids;
}

int ProjectModel::GetModuleIdOfTrack (int track_id) const noexcept
{
    const auto track = GetTrack (track_id);
    return track.isValid() ? (int) track.getProperty (kPropModuleId, 0) : 0;
}

void ProjectModel::RemoveTrackFromModule (int track_id)
{
    SetTrackModule (track_id, 0);
}

void ProjectModel::SetTrackModule (int track_id, int module_id, bool record_undo)
{
    auto track = GetTrack (track_id);
    if (! track.isValid())
        return;
    auto* undo = record_undo ? &_undo_manager : nullptr;
    if (module_id == 0)
        track.removeProperty (kPropModuleId, undo);
    else
        track.setProperty (kPropModuleId, module_id, undo);
}

bool ProjectModel::HasTrackGraph (int track_id) const noexcept
{
    return _track_graphs.find (track_id) != _track_graphs.end();
}

void ProjectModel::RemoveTrackGraph (int track_id) noexcept
{
    _track_graphs.erase (track_id);
}

void ProjectModel::SetTrackName (int track_id, const juce::String& new_name)
{
    auto track = GetTrack (track_id);
    if (track.isValid() && new_name.isNotEmpty())
    {
        track.setProperty (kPropTrackName, new_name, &_undo_manager);

        // 第 103 轮 c（用户"名称跟随 pattern 轨道"）：pattern 的关联组同名。
        if (const int group_id = GetPatternGroupIdOfTrack (track_id); group_id > 0)
            SetGroupName (group_id, new_name);
    }
}

void ProjectModel::SetTrackColour (int track_id, int new_colour_argb)
{
    auto track = GetTrack (track_id);
    if (track.isValid())
        track.setProperty (kPropTrackColour, new_colour_argb, &_undo_manager);
}

void ProjectModel::SetTrackVolume (int track_id, double new_volume)
{
    auto track = GetTrack (track_id);
    if (track.isValid())
        // 第 59 轮：上限从 1.0（0 dB）放宽到 +24 dB —— 见
        // `ProjectModel::kMaxTrackVolumeGain` 的说明（推子被夹回 0 的根因）。
        track.setProperty (kPropTrackVolume,
                           juce::jlimit (0.0, kMaxTrackVolumeGain, new_volume),
                           &_undo_manager);
}

void ProjectModel::SetTrackPan (int track_id, double new_pan)
{
    auto track = GetTrack (track_id);
    if (track.isValid())
        track.setProperty (kPropTrackPan, juce::jlimit (-1.0, 1.0, new_pan), &_undo_manager);
}

void ProjectModel::SetTrackMuted (int track_id, bool muted)
{
    auto track = GetTrack (track_id);
    if (track.isValid())
        track.setProperty (kPropTrackMuted, muted, &_undo_manager);
}

void ProjectModel::SetTrackSoloed (int track_id, bool soloed)
{
    auto track = GetTrack (track_id);
    if (track.isValid())
        track.setProperty (kPropTrackSoloed, soloed, &_undo_manager);
}

bool ProjectModel::IsTrackMuted (int track_id) const noexcept
{
    const auto track = GetTrack (track_id);
    return track.isValid() && (bool) track.getProperty (kPropTrackMuted);
}

bool ProjectModel::IsTrackSoloed (int track_id) const noexcept
{
    const auto track = GetTrack (track_id);
    return track.isValid() && (bool) track.getProperty (kPropTrackSoloed);
}

// 第 34 轮（MIDI 录制）：录音预备开关。
int ProjectModel::GetArmedTrackId() const noexcept
{
    // 主树轨道
    const auto tracks = GetTracksTree();
    static const juce::Identifier kId ("id");
    static const juce::Identifier kTracks ("Tracks");
    if (tracks.isValid())
    {
        for (const auto& t : tracks)
            if ((bool) t.getProperty (kPropTrackArmed, false))
                return (int) t.getProperty (kId, 0);
        // pattern 内嵌套轨道（任意层级）
        std::vector<juce::ValueTree> stack;
        for (const auto& t : tracks)
            stack.push_back (t);
        while (! stack.empty())
        {
            const auto node = stack.back();
            stack.pop_back();
            if (node.hasType (kTracks))
                for (const auto& nested : node)
                    if ((bool) nested.getProperty (kPropTrackArmed, false))
                        return (int) nested.getProperty (kId, 0);
            for (int i = 0; i < node.getNumChildren(); ++i)
                stack.push_back (node.getChild (i));
        }
    }
    return 0;
}

int ProjectModel::SetExclusiveArmedTrack (int track_id)
{
    static const juce::Identifier kId ("id");
    static const juce::Identifier kTracks ("Tracks");
    const auto tracks = GetTracksTree();
    if (! tracks.isValid())
        return 0;

    // ★ 先收集、后统一写。setProperty 会同步触发 ValueTree 监听器链（引擎侧
    // RefreshRecordTargetArmed 等），在遍历中直接改写同一棵树容易踩到
    // "监听器重建导致节点失效"。这里遍历只读，写放到第二个循环。
    std::vector<juce::ValueTree> to_clear;
    juce::ValueTree to_set;
    for (const auto& t : tracks)
    {
        if ((bool) t.getProperty (kPropTrackArmed, false))
            to_clear.push_back (t);
        if ((int) t.getProperty (kId, 0) == track_id)
            to_set = t;
    }
    std::vector<juce::ValueTree> stack;
    for (const auto& t : tracks)
        stack.push_back (t);
    while (! stack.empty())
    {
        const auto node = stack.back();
        stack.pop_back();
        if (node.hasType (kTracks))
        {
            for (const auto& nested : node)
            {
                if ((bool) nested.getProperty (kPropTrackArmed, false))
                    to_clear.push_back (nested);
                if ((int) nested.getProperty (kId, 0) == track_id)
                    to_set = nested;
            }
        }
        for (int i = 0; i < node.getNumChildren(); ++i)
            stack.push_back (node.getChild (i));
    }

    BeginUndoTransaction ("set record target");
    for (auto& t : to_clear)
        if (t.isValid() && t != to_set)
            t.setProperty (kPropTrackArmed, false, &_undo_manager);
    if (track_id > 0 && to_set.isValid())
        to_set.setProperty (kPropTrackArmed, true, &_undo_manager);
    return track_id > 0 && to_set.isValid() ? track_id : 0;
}

//==============================================================================
// 第 103 轮 g：自动化轨"影响参数"开关（嵌套轨也支持）。
//==============================================================================
bool ProjectModel::IsTrackAutoEnabled (int track_id) const noexcept
{
    const auto track = GetTrackAnywhere (track_id);
    return track.isValid() && (bool) track.getProperty (kPropAutoEnabled, true);
}

void ProjectModel::SetTrackAutoEnabled (int track_id, bool enabled)
{
    auto track = GetTrackAnywhere (track_id);
    if (track.isValid() && (bool) track.getProperty (kPropAutoEnabled, true) != enabled)
        track.setProperty (kPropAutoEnabled, enabled, &_undo_manager);
}

void ProjectModel::SetTrackArmed (int track_id, bool armed)
{
    // 第 103 轮 d（用户："pattern 内部轨道也要能录制"）：armed 也要支持嵌套轨道。
    auto track = GetTrackAnywhere (track_id);
    if (track.isValid())
        track.setProperty (kPropTrackArmed, armed, &_undo_manager);
}

bool ProjectModel::IsTrackArmed (int track_id) const noexcept
{
    // 第 103 轮 d：嵌套轨道（pattern 内）也要能 armed。
    const auto track = GetTrackAnywhere (track_id);
    return track.isValid() && (bool) track.getProperty (kPropTrackArmed);
}

// 第 113 轮：鼓机模式只决定"打开哪个编辑器"，不改播放结构；
// 用 GetTrackAnywhere 让 pattern 内的乐器轨也能切换。
//==============================================================================
// 第 125 轮（用户："鼓机不再在轨道头开启，而是右键片段转换"）：
// 片段级标记。转换入口在 TimelineComponent::ShowClipContextMenu。
//==============================================================================
void ProjectModel::SetClipDrum (int clip_id, bool enabled)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    if ((bool) clip.getProperty (kPropClipDrum, false) == enabled)
        return;
    clip.setProperty (kPropClipDrum, enabled, &_undo_manager);
}

bool ProjectModel::IsDrumClip (int clip_id) const noexcept
{
    const auto clip = GetClip (clip_id);
    return clip.isValid() && (bool) clip.getProperty (kPropClipDrum, false);
}

int ProjectModel::FindDrumClipId (int track_id) const noexcept
{
    const auto track = GetTrackAnywhere (track_id);
    if (! track.isValid())
        return -1;
    const auto clips = track.getChildWithName (kNodeClips);
    if (! clips.isValid())
        return -1;
    // 先找显式标记过的鼓机片段。
    for (const auto& clip : clips)
        if ((bool) clip.getProperty (kPropClipDrum, false))
            return (int) clip.getProperty (kPropClipId, -1);
    // 兼容旧工程：轨道 drumMode=true 时用它原来那条 MIDI 片段。
    if (! (bool) track.getProperty (kPropTrackDrumMode, false))
        return -1;
    for (const auto& clip : clips)
        if (clip.getChildWithName (kNodeNotes).isValid())
            return (int) clip.getProperty (kPropClipId, -1);
    return -1;
}

void ProjectModel::SetTrackDrumMode (int track_id, bool enabled)
{
    auto track = GetTrackAnywhere (track_id);
    if (track.isValid())
        track.setProperty (kPropTrackDrumMode, enabled, &_undo_manager);
}

void ProjectModel::NormalizeModuleContiguity()
{
    auto tracks = _state.getChildWithName (kNodeTracks);
    if (! tracks.isValid())
        return;

    // 简单直接：反复找"夹在成员之间"的非成员，把它挪到块尾之后，直到稳定。
    // 轨道数量是几十级别，O(n^2) 完全够用；每次移动都是模型写，撤销里可回退。
    for (int guard = 0; guard < 64; ++guard)
    {
        bool moved = false;
        for (int i = 0; i < tracks.getNumChildren() && ! moved; ++i)
        {
            const int mid = (int) tracks.getChild (i).getProperty (kPropModuleId, 0);
            if (mid <= 0)
                continue;

            int last = i;
            for (int j = i + 1; j < tracks.getNumChildren(); ++j)
                if ((int) tracks.getChild (j).getProperty (kPropModuleId, 0) == mid)
                    last = j;

            for (int j = i + 1; j < last; ++j)
            {
                if ((int) tracks.getChild (j).getProperty (kPropModuleId, 0) == mid)
                    continue;
                // 找到了：把它挪到块尾（last）之后。
                tracks.moveChild (j, last, &_undo_manager);
                moved = true;
                break;
            }
        }
        if (! moved)
            break;
    }
}

void ProjectModel::SetTrackCollapsed (int track_id, bool collapsed)
{
    auto track = GetTrackAnywhere (track_id);
    if (! track.isValid())
        return;
    if ((bool) track.getProperty (kPropTrackCollapsed, false) == collapsed)
        return;
    track.setProperty (kPropTrackCollapsed, collapsed, &_undo_manager);
}

bool ProjectModel::IsTrackCollapsed (int track_id) const noexcept
{
    const auto track = GetTrackAnywhere (track_id);
    return track.isValid() && (bool) track.getProperty (kPropTrackCollapsed, false);
}

bool ProjectModel::IsTrackDrumMode (int track_id) const noexcept
{
    const auto track = GetTrackAnywhere (track_id);
    return track.isValid() && (bool) track.getProperty (kPropTrackDrumMode, false);
}

int ProjectModel::GetTrackDrumPitch (int track_id) const noexcept
{
    const auto track = GetTrackAnywhere (track_id);
    return track.isValid()
        ? juce::jlimit (0, 127, (int) track.getProperty (kPropTrackDrumPitch, 36)) : 36;
}

void ProjectModel::SetTrackDrumPitch (int track_id, int pitch)
{
    auto track = GetTrackAnywhere (track_id);
    if (track.isValid())
        track.setProperty (kPropTrackDrumPitch, juce::jlimit (0, 127, pitch), &_undo_manager);
}

// 第 35 轮：第一支已点亮录音预备的乐器轨（0 = 没有）。
// 顺序遍历 Tracks 子树，取第一个 armed 的乐器轨 —— 录制目标解析的兜底用。
int ProjectModel::GetFirstArmedInstrumentTrackId() const noexcept
{
    const auto tracks = GetTracksTree();
    for (int i = 0; i < tracks.getNumChildren(); ++i)
    {
        const auto track = tracks.getChild (i);
        if ((TrackType) (int) track.getProperty (kPropTrackType) == TrackType::kInstrument
            && (bool) track.getProperty (kPropTrackArmed, false))
            return (int) track.getProperty (kPropTrackId);

        // 第 103 轮 d：pattern 内乐器轨也参与"录到哪一轨"的兜底选择。
        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;
        for (const auto& clip : clips)
        {
            const auto nested = clip.getChildWithName (juce::Identifier ("PatternData"))
                                    .getChildWithName (kNodeTracks);
            if (! nested.isValid())
                continue;
            for (const auto& p_track : nested)
                if ((TrackType) (int) p_track.getProperty (kPropTrackType) == TrackType::kInstrument
                    && (bool) p_track.getProperty (kPropTrackArmed, false))
                    return (int) p_track.getProperty (kPropTrackId);
        }
    }
    return 0;
}

void ProjectModel::SetTrackPlugin (int track_id, const juce::String& plugin_name,
                                   const juce::String& plugin_format_name,
                                   const juce::String& plugin_identifier, int plugin_uid,
                                   const juce::String& plugin_state, bool record_undo)
{
    auto track = GetTrack (track_id);
    if (! track.isValid() || (TrackType) (int) track.getProperty (kPropTrackType) != TrackType::kInstrument)
        return;

    auto* undo = record_undo ? &_undo_manager : nullptr;
    track.setProperty (kPropPluginName, plugin_name, undo);
    track.setProperty (kPropPluginFormatName, plugin_format_name, undo);
    track.setProperty (kPropPluginIdentifier, plugin_identifier, undo);
    track.setProperty (kPropPluginUid, plugin_uid, undo);
    track.setProperty (kPropPluginState, plugin_state, undo);
    track.setProperty (kPropPluginValid, true, undo);
}

void ProjectModel::ClearTrackPlugin (int track_id, bool record_undo)
{
    auto track = GetTrack (track_id);
    if (track.isValid())
    {
        auto* undo = record_undo ? &_undo_manager : nullptr;
        track.removeProperty (kPropPluginName, undo);
        track.removeProperty (kPropPluginFormatName, undo);
        track.removeProperty (kPropPluginIdentifier, undo);
        track.removeProperty (kPropPluginUid, undo);
        track.removeProperty (kPropPluginState, undo);
        track.removeProperty (kPropPluginValid, undo);
    }
}

void ProjectModel::SetTrackPluginValid (int track_id, bool valid, bool record_undo)
{
    auto track = GetTrack (track_id);
    if (track.isValid() && track.hasProperty (kPropPluginName))
        track.setProperty (kPropPluginValid, valid, record_undo ? &_undo_manager : nullptr);
}

bool ProjectModel::IsTrackPluginValid (int track_id) const noexcept
{
    const auto track = GetTrack (track_id);
    return track.isValid() && (bool) track.getProperty (kPropPluginValid, true);
}

void ProjectModel::BeginUndoTransaction (const juce::String& name)
{
    _undo_manager.beginNewTransaction (name);
    RecordOperation (name);
}

//==============================================================================
// 第 98 轮：撤销事务自动分组。
//
// JUCE 的 UndoManager::perform 不是 virtual，ValueTree::setProperty 会把
// 所有连续写入塞进当前事务；只有 beginNewTransaction 才能切开。
// 显式 BeginUndoTransaction 仍是最高优先级（调用后下一次 IfIdle 会因为
// 动作名/时间戳判断再开一个空事务，无害）。
//==============================================================================
void ProjectModel::BeginUndoTransactionIfIdle (const juce::String& name)
{
    const auto now = juce::Time::getMillisecondCounter();
    const bool timed_out = (now - _last_undo_action_ms) > 300u;
    const bool different_action = (_last_undo_action_name != name);
    if (_last_undo_action_ms == 0 || timed_out || different_action)
    {
        _undo_manager.beginNewTransaction (name);
        RecordOperation (name);   // 第 161 轮：只有真的切了新事务才记一条
    }
    _last_undo_action_ms = now;
    _last_undo_action_name = name;
}

//==============================================================================
// 第 161 轮：操作清单（用户 P0-5，并要求"能持久化"）。
// 内存里保留最近 kMaxOperationLog 条；宿主钩子负责追加到 .jsonl。
//==============================================================================
void ProjectModel::RecordOperation (const juce::String& text)
{
    const auto trimmed = text.trim();
    if (trimmed.isEmpty())
        return;

    OperationEntry entry;
    entry.ms = juce::Time::currentTimeMillis();
    entry.text = trimmed;
    _operation_log.push_back (entry);
    if ((int) _operation_log.size() > kMaxOperationLog)
        _operation_log.erase (_operation_log.begin(),
                              _operation_log.begin()
                                  + ((int) _operation_log.size() - kMaxOperationLog));

    if (OnOperationRecorded)
        OnOperationRecorded (entry.text, entry.ms);
}

void ProjectModel::ClearOperationLog()
{
    _operation_log.clear();
}

void ProjectModel::SeedOperationLog (const std::vector<OperationEntry>& entries)
{
    _operation_log = entries;
    if ((int) _operation_log.size() > kMaxOperationLog)
        _operation_log.erase (_operation_log.begin(),
                              _operation_log.begin()
                                  + ((int) _operation_log.size() - kMaxOperationLog));
}

bool ProjectModel::HasTrackPlugin (int track_id) const noexcept
{
    const auto track = GetTrack (track_id);
    return track.isValid() && track.hasProperty (kPropPluginName);
}

juce::String ProjectModel::GetTrackPluginName (int track_id) const noexcept
{
    const auto track = GetTrack (track_id);
    return track.isValid() ? track.getProperty (kPropPluginName).toString() : juce::String();
}
} // namespace august
