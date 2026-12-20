#pragma once

#include <JuceHeader.h>
#include "Model/ProjectModel.h"

namespace august {

//==============================================================================
// 车道（lane）的几何常量。刻意**不包含 SharedLayout.h**：那个头文件带有
// juce_gui_basics 依赖（LinkedViewport），而本头文件要能被纯模型测试
// （ModelTest，只链接 juce_core / juce_data_structures）使用。
// SharedLayout.h 会 static_assert 这两个值与本文件一致（见该文件）。
constexpr int kLaneHeight = 64;      // 默认行高（设置里可改）
constexpr int kModuleRowHeight = kLaneHeight / 2;
// 第 125 轮：设置里的轨道高度（48..112）；所有布局都取这个函数而不是常量。
int LaneHeight() noexcept;
inline int ModuleRowHeight() noexcept { return LaneHeight() / 2; }

//==============================================================================
// 车道（lane）列表：左侧轨道行与右侧时间线 lane 的**唯一共同事实来源**。
//
// 为什么需要它（历史 bug）：
//   左侧轨道栏按"实际行高累计"排布（绑定组头是普通轨道高度的一半），
//   右侧时间线却用 `i * kLaneHeight` 均匀排布。只要有半高的组头行，
//   两边从那一行之后就会整体错开 —— 表现为"轨道头与编辑区不对应"。
//   现在两侧都调用本文件的 BuildLaneList()，用同一份 (kind, height, y) 列表
//   布局/绘制/命中检测，从结构上不可能再错位。
//
// 折叠语义（用户问题 1/2）：
//   - **折叠的绑定组本身仍然占一行**（组头，高度 = kModuleRowHeight），
//     不然它会和普通轨道行混在一起、看起来"组头没占位"。
//   - 成员轨道在左侧**不占位**：右侧编辑区里它们原本的空间**彻底取消**，
//     下面的轨道/组头上移顶到组头下面。左侧同样只出组头行。
//   - 展开时：组头行 + 每个成员各一行。
enum class LaneKind
{
    kTrack = 0,        // 普通轨道行（含组轨道？否：组轨道不显示，见下）
    kModuleHeader      // 绑定组（模块）头行
};

struct LaneInfo
{
    LaneKind kind = LaneKind::kTrack;
    int y = 0;                 // 顶部偏移（像素）
    int height = kLaneHeight;  // 行高
    int track_id = -1;         // kind == kTrack 时有效
    int module_id = -1;        // kind == kModuleHeader 时有效
    int tree_index = -1;       // 该 lane 对应轨道在 Tracks 树中的下标（组头 = -1）

    int GetBottom() const noexcept { return y + height; }
};

// 构建当前工程的 lane 列表（UI 线程；按 Tracks 树顺序）。
// 组轨道（TrackType::kGroup）不参与主界面显示，与 GetVisibleTracks 一致。
std::vector<LaneInfo> BuildLaneList (const ProjectModel& model);

// 全部 lane 的总高度（无 lane 时返回 0）。
int GetLaneListHeight (const std::vector<LaneInfo>& lanes) noexcept;

// 命中：某个 y 坐标落在哪个 lane（返回下标；y 在所有 lane 之下返回 -1）。
// 半高的组头行同样可以被命中（它自己占一行）。
int LaneIndexAtY (const std::vector<LaneInfo>& lanes, double y) noexcept;

// 某个 y 坐标所属 lane 的顶/底（找不到时返回退化矩形）。
juce::Range<int> LaneRangeAtY (const std::vector<LaneInfo>& lanes, double y) noexcept;

// 轨道 id -> lane 下标（找不到返回 -1）。
int FindLaneIndexForTrack (const std::vector<LaneInfo>& lanes, int track_id) noexcept;

// 只保留"轨道 lane"（跳过组头行）的 id 列表 —— 与 lane 顺序严格一致。
std::vector<int> GetTrackLaneIds (const std::vector<LaneInfo>& lanes);

} // namespace august
