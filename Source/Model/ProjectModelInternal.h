//==============================================================================
// ProjectModelInternal.h —— ProjectModel 各实现文件共享的**私有**声明。
// （用户要求"拆分超长文件"）：ProjectModel.cpp 原本 3361 行，已按职责拆成
// ProjectModel / ProjectModelRouting / ProjectModelClips / ProjectModelPattern /
// ProjectModelSerialization 五个翻译单元。本头文件收纳原先散落在 ProjectModel.cpp
// 里的多个匿名命名空间（属性名常量、调色板、工程文件版本、若干纯函数）。
// 约定：
// · 不是公开 API，不要被 Source/Model 以外的代码包含；
// · 只读常量/纯函数一律 inline（C++17），跨翻译单元只有一份；
// · **可变全局**（模块 ID 生成器）单独放进 project_model_detail 具名命名空间再
// 用 using 引入——它必须在所有翻译单元间共享同一实例，放进匿名命名空间会
// 退化成"每个 TU 一份"，模块 ID 会互相撞车（AddModule 与 LoadFromFile 分居两 TU）。
//==============================================================================
#pragma once

#include "ProjectModel.h"

#include <functional>
#include <set>
#include <vector>

namespace august {

// 模块 ID 本地生成器（工程加载后由 LoadFromFile 重置为"已有最大 ID + 1"）。
namespace project_model_detail { inline int g_module_next_id = 1; }

namespace {

using project_model_detail::g_module_next_id;

inline const juce::Identifier kPropBpm { "bpm" };
inline const juce::Identifier kPropTimeSigNum { "timeSigNum" };
inline const juce::Identifier kPropTimeSigDen { "timeSigDen" };
inline const juce::Identifier kPropGridDivision { "gridDivision" };
inline const juce::Identifier kPropPlaying { "playing" };
inline const juce::Identifier kPropTrackId { "id" };
inline const juce::Identifier kPropTrackName { "name" };
inline const juce::Identifier kPropTrackType { "type" };
inline const juce::Identifier kPropTrackColour { "colour" };
inline const juce::Identifier kPropTrackVolume { "volume" };
inline const juce::Identifier kPropTrackPan { "pan" };
inline const juce::Identifier kPropTrackMuted { "muted" };
inline const juce::Identifier kPropTrackSoloed { "soloed" };
// （MIDI 录制）：录音预备。armed 轨 = "开着录音时会写进工程"的目标轨。
inline const juce::Identifier kPropTrackArmed { "armed" };
// 乐器轨视图模式（false = 钢琴窗，true = 鼓机格子音序器）。
// 只影响"双击片段打开哪个编辑器"，与播放完全无关；缺省 false = 旧工程照常。
inline const juce::Identifier kPropTrackDrumMode { "drumMode" };
// 鼓机从"轨道开关"改成"片段属性"。带这个标记的 MIDI 片段
// 才在时间线上显示鼓机格子；旧工程的轨道 drumMode 仍作兼容路径。
inline const juce::Identifier kPropClipDrum { "drumClip" };
// 126th: clip CC lanes string property (see Model/CcCurves.h).
inline const juce::Identifier kPropClipCcLanes { "ccLanes" };
// 每条 CC 曲线的插值模式（"10:1|11:0"，1 = 阶梯 / 0 = 线性）。
// 与自动化曲线的 Step/Linear 同一套语义；缺省 = 阶梯（旧工程的逐音符声像是离散值）。
inline const juce::Identifier kPropClipCcModes { "ccModes" };
// （用户："我没法纵向折叠轨道"）：轨道纵向折叠 = 行高减半。
inline const juce::Identifier kPropTrackCollapsed { "collapsed" };
// 鼓机的固定音高（单音色鼓机只用这一个音高触发 MIDI NoteOn）。
inline const juce::Identifier kPropTrackDrumPitch { "drumPitch" };
inline const juce::Identifier kPropPluginName { "pluginName" };
inline const juce::Identifier kPropPluginFormatName { "pluginFormatName" };
inline const juce::Identifier kPropPluginIdentifier { "pluginIdentifier" };
inline const juce::Identifier kPropPluginUid { "pluginUid" };
inline const juce::Identifier kPropPluginState { "pluginState" };
inline const juce::Identifier kPropPluginValid { "pluginValid" };
inline const juce::Identifier kPropClipId { "id" };
inline const juce::Identifier kPropClipStartBeat { "startBeat" };
inline const juce::Identifier kPropClipLengthBeats { "lengthBeats" };
// （用户问题 2）：片段音量（线性 0..2；缺省 = 无该属性 = 1.0）。
inline const juce::Identifier kPropClipGain { "gain" };
inline const juce::Identifier kPropClipFilePath { "filePath" };
inline const juce::Identifier kPropClipFileName { "fileName" };
// 多 take 录音（循环录制）。
// takePaths：单字符串属性，"path1|path2|…"（Windows 文件名不允许出现 '|'，
// 做分隔符安全）；缺属性 = 没有 take（老工程一切照旧）。
// activeTake：int，-1 = 未选中（播片段本体），0..N-1 = 播对应 take。
inline const juce::Identifier kPropClipTakePaths { "takePaths" };
inline const juce::Identifier kPropClipActiveTake { "activeTake" };
// 【】音频片段基础编辑：源内偏移（拍）/ 相位反转 / 淡入淡出（拍）。
// 仅音频片段使用；缺省 = 无该属性 = 关闭/0。
inline const juce::Identifier kPropClipSourceOffsetBeats { "sourceOffsetBeats" };
inline const juce::Identifier kPropClipPolarityInvert { "polarityInvert" };
inline const juce::Identifier kPropClipFadeInBeats { "fadeInBeats" };
inline const juce::Identifier kPropClipFadeOutBeats { "fadeOutBeats" };
// （用户 4：让音频编辑可以改变倍速）：磁带式变速。
// 1.0 = 原速；>1 = 更快（音高随之升高）；<1 = 更慢。非破坏式属性。
inline const juce::Identifier kPropClipStretchRatio { "stretchRatio" };
// （用户定稿）：音频片段时间基准三模式。
// "wsola" = 变速不变调（新片段默认）/ "tape" = 变速变调 / "none" = 不变速。
// 缺失时按 followTempo 迁移（true -> wsola，false/缺失 -> none），
// 老工程"改 BPM 不变化"的行为原样保留。
inline const juce::Identifier kPropClipAudioMode { "audioMode" };
// 的布尔跟随（模型侧只读它做迁移，权威是 audioMode）。
inline const juce::Identifier kPropClipFollowTempo { "followTempo" };
inline const juce::Identifier kPropNoteId { "id" };
inline const juce::Identifier kPropNotePitch { "pitch" };
inline const juce::Identifier kPropNoteStartBeat { "startBeat" };
inline const juce::Identifier kPropNoteLengthBeats { "lengthBeats" };
inline const juce::Identifier kPropNoteVelocity { "velocity" };
inline const juce::Identifier kPropNotePan { "pan" };
// （表现力层）：音符的**表情值** 0..1（默认 1.0 = 满值 = 不衰减）。
// 播放时在 NoteOn 之前作为一条 CC 发出（CC 号由片段的 kPropClipExpressionCc 决定，默认 11）。
inline const juce::Identifier kPropNoteExpression { "expression" };
// 鼓机格子的音符 = one-shot 触发（引擎不按固定时值发 NoteOff 截断采样）。
inline const juce::Identifier kPropNoteOneShot { "oneShot" };
// （MPE 数据）：音符的 MIDI 通道（1..16；缺省 = 1）。普通音符通道 1，
// MPE 音符由导入的 MIDI 文件/控制器决定，不提供界面编辑。
inline const juce::Identifier kPropNoteChannel { "channel" };
// 片段内 MPE 原始表情事件（紧凑字符串，格式见 Model/MpeData.h）。
inline const juce::Identifier kPropClipMpeEvents { "mpeEvents" };
// 片段级：本片段的音符表情发到哪一条 CC（1/11/74…；默认 11 = Expression）。
inline const juce::Identifier kPropClipExpressionCc { "expressionCc" };
inline const juce::Identifier kNodeTracks { "Tracks" };
inline const juce::Identifier kNodeClips { "Clips" };
inline const juce::Identifier kNodeNotes { "Notes" };

// 模型层不依赖 juce_graphics，轨道默认色由 ARGB int 常量。
inline const juce::uint32 kTrackColourPalette[] = {
    0xff1e90ff, // dodgerblue
    0xff2e8b57, // seagreen
    0xffffd700, // gold
    0xffff6347, // tomato
    0xffba55d3, // mediumorchid
    0xff00ffff, // cyan
    0xffff69b4, // hotpink
    0xff32cd32  // limegreen
};
// 工程文件版本：JSON 结构不兼容时递增。
// 1 = 基础轨道/片段；2 = 节点图 + 插件状态 + 模块 + pattern 内容。
// 3 = 节点级路由目标 + 自动化轨道（；旧版本可读，3 由 2 升级读入）。
inline constexpr int kProjectFileVersion = 3;
inline const juce::Identifier kKeyVersion { "version" };
inline const juce::Identifier kKeyClips { "clips" };
inline const juce::Identifier kKeyNotes { "notes" };
inline const juce::Identifier kKeyTracks { "tracks" };
inline const juce::Identifier kKeyGraph { "graph" };
inline const juce::Identifier kKeyNodes { "nodes" };
inline const juce::Identifier kKeyConnections { "connections" };
inline const juce::Identifier kKeyPlugin { "plugin" };
inline const juce::Identifier kKeyPins { "pins" };
inline const juce::Identifier kKeyTargetGroups { "targetGroups" };
inline const juce::Identifier kKeyPreFxTargetGroups { "preFxTargetGroups" };
inline const juce::Identifier kKeyInputNode { "inputNode" };
inline const juce::Identifier kKeyOutputNode { "outputNode" };
inline const juce::Identifier kKeyBroadcastLabel { "broadcastLabel" };
inline const juce::Identifier kKeyPreFader { "preFader" };
// 图的"推子节点时代"标记。老工程保存时还没有推子节点（音量/声像在输出
// 节点内部施加），加载时需要**一次性**插入一个推子节点；打过标记的图则原样尊重用户
// 的接线（他可能故意删掉或绕过了推子节点）。
inline const juce::Identifier kKeyFaderMigrated { "faderMigrated" };
inline const juce::Identifier kKeyModules { "modules" };
inline const juce::Identifier kKeyPatternData { "patternData" };
inline const juce::Identifier kKeyModuleTracks { "tracks" };
inline const juce::Identifier kKeyGroups { "groups" };
// 宏定义（工程顶层 JSON 数组）。
inline const juce::Identifier kKeyMacros { "macros" };
inline const juce::Identifier kPropPatternGroupId { "patternGroupId" };   // pattern -> 自动建组
inline const juce::Identifier kPropAutoEnabled   { "autoEnabled" };     //  g：自动化轨"影响参数"开关
inline const juce::Identifier kKeyPatternLength { "patternLength" };
// 组节点（Groups -> Group）。
inline const juce::Identifier kPropGroupId { "id" };
// （用户要求）：轨道头两个可绑定旋钮的目标串（语法与自动化目标一致）。
// 空/缺省时 UI 回落到"音量 / 声像"，因此旧工程不需要迁移。
inline const juce::Identifier kPropKnobA { "knobA" };
inline const juce::Identifier kPropKnobB { "knobB" };
inline const juce::Identifier kPropGroupName { "name" };
inline const juce::Identifier kPropGroupColour { "colour" };
inline const juce::Identifier kNodeGroups { "Groups" };
inline const juce::Identifier kTypeGroup { "Group" };
// 速度/拍号标记（时间轴标记）。整个工程一个子节点，里面每项一个标记；
// 只存拍 > 0 的标记，0 拍那段仍由根属性 bpm / timeSigNum / timeSigDen 表示。
inline const juce::Identifier kNodeTempoMap { "TempoMap" };
inline const juce::Identifier kTypeTempoMarker { "Tempo" };
inline const juce::Identifier kPropTempoBeat { "beat" };
inline const juce::Identifier kPropTempoBpm { "bpm" };
inline const juce::Identifier kPropTempoNum { "num" };
inline const juce::Identifier kPropTempoDen { "den" };
inline const juce::Identifier kKeyTempoMap { "tempoMap" };
// 结构标记（Markers）—— 工程级"段落"标记（副歌/桥段/间奏…）。
// 与 TempoMap 同一套存法：根下一个 Markers 子节点，里面每项一个 Marker 子节点。
inline const juce::Identifier kNodeMarkers { "Markers" };
inline const juce::Identifier kTypeMarker { "Marker" };
inline const juce::Identifier kPropMarkerId { "id" };
inline const juce::Identifier kPropMarkerBeat { "beat" };
inline const juce::Identifier kPropMarkerName { "name" };
inline const juce::Identifier kPropMarkerColour { "colour" };
inline const juce::Identifier kKeyMarkers { "markers" };
// 用户循环选区（标尺上拖出的持久循环区）。存根属性（与 bpm 同一层）；
// 老工程没有这三个字段 = 无选区（读取容错）。
inline const juce::Identifier kPropLoopRegionEnabled { "loopRegionEnabled" };
inline const juce::Identifier kPropLoopRegionStart { "loopRegionStart" };
inline const juce::Identifier kPropLoopRegionEnd { "loopRegionEnd" };
inline const juce::Identifier kKeyLoopRegion { "loopRegion" };
// 节点 JSON 字段。
inline const juce::Identifier kKeyNodeId { "id" };
inline const juce::Identifier kKeyNodeType { "type" };
inline const juce::Identifier kKeyNodeTitle { "title" };
inline const juce::Identifier kKeyNodeX { "x" };
inline const juce::Identifier kKeyNodeY { "y" };
inline const juce::Identifier kKeyNodeColour { "colour" };
inline const juce::Identifier kKeyNodePinIndex { "index" };
inline const juce::Identifier kKeyNodePinKind { "kind" };
inline const juce::Identifier kKeyNodePinDataType { "dataType" };
inline const juce::Identifier kKeyNodePinVisualType { "visualType" };
inline const juce::Identifier kKeyNodePinChannel { "channel" };
// 内置 DSP 节点参数值 + 可调引脚数。
inline const juce::Identifier kKeyNodeParamValues { "paramValues" };
inline const juce::Identifier kKeyNodeInputPins { "numInputPins" };
inline const juce::Identifier kKeyNodeOutputPins { "numOutputPins" };
// env 节点包络关键点 + 插值模式。
inline const juce::Identifier kKeyNodeEnvPoints { "envPoints" };
inline const juce::Identifier kKeyNodeEnvCurveMode { "envCurveMode" };
// Bit Invader 的手绘波表（值域 -1..+1 的定长数组）。
inline const juce::Identifier kKeyNodeWavetable { "wavetable" };
inline const juce::Identifier kKeyConnSourceNode { "sourceNode" };
inline const juce::Identifier kKeyConnSourcePin { "sourcePin" };
inline const juce::Identifier kKeyConnDestNode { "destNode" };
inline const juce::Identifier kKeyConnDestPin { "destPin" };
inline const juce::Identifier kKeyRouteTargets { "routeTargets" };

inline juce::ValueTree FindTrackInPatterns (const juce::ValueTree& tracks, int track_id, int& parent_clip_id,
                                     int depth)
{
    if (! tracks.isValid() || depth > 4)
        return {};
    for (const auto& track : tracks)
    {
        if ((int) track.getProperty (kPropTrackId) == track_id)
            return track;
    }
    // 向下递归 pattern 片段内容。
    for (const auto& track : tracks)
    {
        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;
        for (const auto& clip : clips)
        {
            const auto pattern_data = clip.getChildWithName (juce::Identifier ("PatternData"));
            if (! pattern_data.isValid())
                continue;
            const auto p_tracks = pattern_data.getChildWithName (kNodeTracks);
            if (! p_tracks.isValid())
                continue;
            const auto found = FindTrackInPatterns (p_tracks, track_id, parent_clip_id, depth + 1);
            if (found.isValid())
            {
                parent_clip_id = (int) clip.getProperty (kPropClipId);
                return found;
            }
        }
    }
    return {};
}

// 校验目标组合法性：目标存在且路由不形成环路（DFS 反向可达）。
inline juce::String ValidateGroupTarget (const ProjectModel& model, int track_id, int group_id)
{
    if (group_id == track_id)
        return juce::String (u8"组不能路由到自身或子组");

    if (group_id != 0)
    {
        if (! model.IsGroup (group_id))
            return "Target is not a group: " + juce::String (group_id);

        // DFS 遍历全部目标（Post + Pre-FX 都检查）。
        std::set<int> visited;
        std::function<bool (int)> reaches_track = [&] (int cursor) -> bool
        {
            if (cursor == track_id)
                return true;
            if (cursor == 0 || ! visited.insert (cursor).second)
                return false;
            for (const int next : model.GetTrackTargetGroups (cursor))
            {
                if (reaches_track (next))
                    return true;
            }
            for (const int next : model.GetTrackPreFxTargetGroups (cursor))
            {
                if (reaches_track (next))
                    return true;
            }
            return false;
        };
        if (reaches_track (group_id))
            return juce::String (u8"组不能路由到自身或子组（形成环路）");
    }
    return {};
}

inline const juce::Identifier kPropModuleId { "moduleId" };
inline const juce::Identifier kPropModuleName { "name" };
inline const juce::Identifier kPropModuleColour { "colour" };
inline const juce::Identifier kPropModuleFolded { "folded" };
inline const juce::Identifier kNodeModules { "Modules" };
inline const juce::Identifier kTypeModule { "Module" };
   // 模块 ID 本地生成器（工程加载后重置）

inline const juce::Identifier kPropAutomationTarget { "target" };
inline const juce::Identifier kPropAutomationCurveMode { "curveMode" };
inline const juce::Identifier kNodeAutomationPoints { "Points" };
inline const juce::Identifier kTypeAutomationPoint { "Point" };
inline const juce::Identifier kPropAutomationPointId { "id" };
inline const juce::Identifier kPropAutomationPointBeat { "beat" };
inline const juce::Identifier kPropAutomationPointValue { "value" };
// 本关键点 → 下一关键点这一段的弯曲（-1..1，0 = 直线）。
inline const juce::Identifier kPropAutomationPointTension { "tension" };

inline juce::ValueTree MakePatternTrackNode (int track_id, TrackType type, const juce::String& name,
                                      int index)
{
    juce::ValueTree new_track (juce::Identifier ("Track"));
    new_track.setProperty (kPropTrackId, track_id, nullptr);
    new_track.setProperty (kPropTrackName, name, nullptr);
    new_track.setProperty (kPropTrackType, (int) type, nullptr);
    new_track.setProperty (kPropTrackColour,
                           (int) kTrackColourPalette[index % juce::numElementsInArray (kTrackColourPalette)],
                           nullptr);
    new_track.setProperty (kPropTrackVolume, 0.8, nullptr);
    new_track.setProperty (kPropTrackPan, 0.0, nullptr);
    new_track.setProperty (kPropTrackMuted, false, nullptr);
    new_track.setProperty (kPropTrackSoloed, false, nullptr);
    // 新轨默认未 armed（录音目标由用户显式点亮）。
    new_track.setProperty (kPropTrackArmed, false, nullptr);
    new_track.setProperty (kPropTrackDrumMode, false, nullptr);
    new_track.setProperty (kPropTrackCollapsed, false, nullptr);
    new_track.setProperty (kPropTrackDrumPitch, 36, nullptr);
    return new_track;
}

} // namespace

} // namespace august
