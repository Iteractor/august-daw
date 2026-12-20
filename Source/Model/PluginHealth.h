#pragma once

//==============================================================================
// 第 139 轮（用户："在出现问题的插件右上角显示红色感叹号"）：
// **"这个插件有问题"的唯一判据**。
//
// 两个来源都算问题：
//   ① 插件没加载起来（`valid == false`：文件被删、版本不兼容、扫描失败）；
//   ② 音色恢复时卡死过，本次被跳过（见 AppSettings.h 的跳过名单）——
//      插件在跑、能出声，但音色是默认值，用户必须知道。
//
// 抽成头文件里的 inline，是因为节点图 / 轨道头 / 组头三处都要用同一套判断；
// 各写一份必然会出现"节点上有感叹号、轨道头上没有"的不一致。
//==============================================================================

#include "ProjectModel.h"
#include "AppSettings.h"

namespace august
{

inline bool IsPluginNodeProblem (const MixNodePluginInfo& info)
{
    if (! info.IsSet() || info.IsBuiltin())
        return false;

    if (! info.valid)
        return true;

    return IsPluginStateRestoreSkipped (MakePluginStateRestoreToken (info.name, info.uid));
}

// 该轨（或组）的节点图里是否有任何插件处于问题状态。
inline bool TrackHasPluginProblem (const ProjectModel& model, int track_id)
{
    const auto* graph = model.GetTrackGraph (track_id);
    if (graph == nullptr)
        return false;

    for (const auto& entry : graph->GetNodes())
        if (IsPluginNodeProblem (entry.second.plugin))
            return true;

    return false;
}

} // namespace august
