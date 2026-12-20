#pragma once

#include <JuceHeader.h>
#include "../Model/ProjectModel.h"

//==============================================================================
// 第 109 轮（用户："每个轨道的音量旋钮调完以后就弹回默认值了"）。
//
// 背景：轨道头旋钮 A 的量程是 `0 .. ProjectModel::kMaxTrackVolumeGain`（+24 dB），
// 但旋钮值每 30ms 会从引擎的推子节点读回一次（`GetParamPhysical(0)` 是 dB）。
// 旧实现把 dB 换成线性后**夹到 0..1**（= 0 dB）：
//
//     用户推到 +6 dB → 引擎 +6 dB → 读回 2.0 → 夹成 1.0 → 旋钮被拽回 "1.00"
//
// 于是看起来就是"调完一松手就弹回默认值"。
//
// 这里把"dB → 旋钮值"的换算收成一份，主界面的查询（MainComponent）和回归探针
// 共用；任何新的读回路径都必须走它，别再各自写一遍 jlimit。
//==============================================================================
namespace august::mix
{
inline double FaderDbToKnobValue (double db) noexcept
{
    // 下限 -60 dB（静音），上限与旋钮/模型的量程一致（第 176 轮起为 200% = +6.02 dB）。
    return juce::jlimit (0.0, ProjectModel::kMaxTrackVolumeGain,
                         juce::Decibels::decibelsToGain (db, -60.0));
}
} // namespace august::mix
