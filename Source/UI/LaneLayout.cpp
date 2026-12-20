#include "LaneLayout.h"
#include "../AppSettings.h"

#include <set>

namespace august {

namespace {
const juce::Identifier kPropTrackId { "id" };
const juce::Identifier kPropTrackType { "type" };
} // namespace

// 第 125 轮：轨道高度来自设置，左右两侧都用它。
int LaneHeight() noexcept
{
    return august::GetTrackHeightSetting();
}

//==============================================================================
std::vector<LaneInfo> BuildLaneList (const ProjectModel& model)
{
    std::vector<LaneInfo> lanes;

    const auto tracks = model.GetTracksTree();
    if (! tracks.isValid())
        return lanes;

    int y = 0;
    std::set<int> emitted_modules;

    for (int i = 0; i < tracks.getNumChildren(); ++i)
    {
        const auto track = tracks.getChild (i);
        const int track_id = (int) track.getProperty (kPropTrackId);

        // 组轨道不在主界面显示（由组管理器管理），与 GetVisibleTracks 一致。
        if ((TrackType) (int) track.getProperty (kPropTrackType) == TrackType::kGroup)
            continue;

        const int module_id = model.GetModuleIdOfTrack (track_id);
        if (module_id > 0)
        {
            // 模块头行：只在遇到该模块第一个成员时插入一次，**紧邻其成员**。
            if (emitted_modules.insert (module_id).second)
            {
                LaneInfo header;
                header.kind = LaneKind::kModuleHeader;
                header.module_id = module_id;
                header.y = y;
                header.height = kModuleRowHeight;   // 半高：与左侧组头行一致
                lanes.push_back (header);
                y += header.height;
            }

            // 折叠：成员轨道在任何一侧都不占位（右侧空间彻底取消，
            // 后面的轨道/组头上移顶到组头下面）。
            if (model.IsModuleFolded (module_id))
                continue;
        }
        else if (! model.IsTrackVisible (track_id))
        {
            // 其它原因不可见的轨道（例如被单独隐藏）：两侧都不出现。
            continue;
        }

        LaneInfo lane;
        lane.kind = LaneKind::kTrack;
        lane.track_id = track_id;
        lane.tree_index = i;
        lane.y = y;
        // 第 117 轮：轨道纵向折叠 → 行高减半（与组头同高）。
        lane.height = model.IsTrackCollapsed (track_id) ? ModuleRowHeight() : LaneHeight();
        lanes.push_back (lane);
        y += lane.height;
    }

    return lanes;
}

int GetLaneListHeight (const std::vector<LaneInfo>& lanes) noexcept
{
    return lanes.empty() ? 0 : lanes.back().GetBottom();
}

int LaneIndexAtY (const std::vector<LaneInfo>& lanes, double y) noexcept
{
    if (y < 0.0)
        return -1;
    for (int i = 0; i < (int) lanes.size(); ++i)
        if (y < (double) lanes[(size_t) i].GetBottom())
            return i;
    return -1;
}

juce::Range<int> LaneRangeAtY (const std::vector<LaneInfo>& lanes, double y) noexcept
{
    const int index = LaneIndexAtY (lanes, y);
    if (index < 0)
        return {};
    const auto& lane = lanes[(size_t) index];
    return { lane.y, lane.GetBottom() };
}

int FindLaneIndexForTrack (const std::vector<LaneInfo>& lanes, int track_id) noexcept
{
    for (int i = 0; i < (int) lanes.size(); ++i)
    {
        const auto& lane = lanes[(size_t) i];
        if (lane.kind == LaneKind::kTrack && lane.track_id == track_id)
            return i;
    }
    return -1;
}

std::vector<int> GetTrackLaneIds (const std::vector<LaneInfo>& lanes)
{
    std::vector<int> ids;
    ids.reserve (lanes.size());
    for (const auto& lane : lanes)
        if (lane.kind == LaneKind::kTrack)
            ids.push_back (lane.track_id);
    return ids;
}

} // namespace august
