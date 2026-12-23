//==============================================================================
// ProjectModel · 工程序列化（从 ProjectModel.cpp 拆出）
// 职责：BuildProjectJson（整棵树 -> juce::var）、SaveToFile / LoadFromFile
// （含版本迁移与加载后重建 ID 计数器）。约 1000 行，是所有编辑操作背后的
// "入库/出库"层。**改动这里必须同时验证旧工程能读、新工程能存。**
//==============================================================================

#include "ProjectModelInternal.h"
#include "AppLog.h"

namespace august {

namespace {
// 音频片段跟随工程 BPM 的属性名本地副本（与 AudioEngineInternal.h
// 同名同义；仅本文件的存取使用，所以不往 ProjectModelInternal.h 里加）。
const juce::Identifier kPropClipFollowTempoLocal { "followTempo" };
const juce::Identifier kPropClipSourceBpmLocal { "sourceBpm" };
// 音频片段三模式（权威；followTempo 只用于老工程迁移）。
const juce::Identifier kPropClipAudioModeLocal { "audioMode" };
} // namespace

//==============================================================================
juce::var ProjectModel::BuildProjectJson() const
{
    juce::var root (new juce::DynamicObject());
    auto* root_obj = root.getDynamicObject();
    root_obj->setProperty (kKeyVersion, kProjectFileVersion);

    //==========================================================================
    // （用户："让崩溃快照内部也有版本号，但是无需让用户知道"）：
    // 恢复快照与普通工程**共用同一个序列化器**，只能在写盘这一刻追加三个只读标记：
    // recoveryVersion —— 快照格式版本（0/缺省 = 之前的快照）
    // recoveryAt      —— 写这份快照的时间
    // recoveryMode    —— auto（定时快照）/ crash（崩溃处理器里那一次）
    // 读工程时**不消费**这些字段（BuildProjectJson 只从树重建），所以它们既不会
    // 污染用户的工程文件，也不会出现在界面上 —— 只给"以后版本的自己"看。
    //==========================================================================
    if (_recovery_stamp_version > 0)
    {
        root_obj->setProperty ("recoveryVersion", _recovery_stamp_version);
        root_obj->setProperty ("recoveryAt", juce::Time::getCurrentTime().toISO8601 (true));
        root_obj->setProperty ("recoveryMode", _recovery_stamp_mode);
    }
    root_obj->setProperty (kPropBpm, _bpm.load());
    root_obj->setProperty (kPropTimeSigNum, _time_sig_num);
    root_obj->setProperty (kPropTimeSigDen, _time_sig_den);
    root_obj->setProperty (kPropGridDivision, (int) _grid_division);

    // 速度/拍号标记（只写拍 > 0 的；0 拍那段就是上面的 bpm/拍号）。
    {
        juce::Array<juce::var> tempo_array;
        for (const auto& p : _tempo_map.points)
        {
            if (p.beat <= TempoMap::kEps)
                continue;
            juce::var item (new juce::DynamicObject());
            auto* d = item.getDynamicObject();
            d->setProperty (kPropTempoBeat, p.beat);
            d->setProperty (kPropTempoBpm, p.bpm);
            d->setProperty (kPropTempoNum, p.num);
            d->setProperty (kPropTempoDen, p.den);
            tempo_array.add (item);
        }
        if (! tempo_array.isEmpty())
            root_obj->setProperty (kKeyTempoMap, tempo_array);
    }

    // 结构标记（有标记才写；老工程读回没有该字段 = 空表）。
    {
        juce::Array<juce::var> marker_array;
        const auto markers_node = _state.getChildWithName (kNodeMarkers);
        if (markers_node.isValid())
        {
            for (const auto& child : markers_node)
            {
                if (child.getType() != kTypeMarker)
                    continue;
                juce::var item (new juce::DynamicObject());
                auto* d = item.getDynamicObject();
                d->setProperty (kPropMarkerId, (int) child.getProperty (kPropMarkerId, 0));
                d->setProperty (kPropMarkerBeat, (double) child.getProperty (kPropMarkerBeat, 0.0));
                d->setProperty (kPropMarkerName,
                                child.getProperty (kPropMarkerName, juce::String()).toString());
                d->setProperty (kPropMarkerColour, (int) child.getProperty (kPropMarkerColour, 0));
                marker_array.add (item);
            }
        }
        if (! marker_array.isEmpty())
            root_obj->setProperty (kKeyMarkers, marker_array);
    }

    // 用户循环选区（始终写对象；enabled=false 时老代码忽略）。
    {
        juce::var region (new juce::DynamicObject());
        auto* d = region.getDynamicObject();
        d->setProperty (kPropLoopRegionEnabled, (bool) _state.getProperty (kPropLoopRegionEnabled, false));
        d->setProperty (kPropLoopRegionStart, (double) _state.getProperty (kPropLoopRegionStart, 0.0));
        d->setProperty (kPropLoopRegionEnd, (double) _state.getProperty (kPropLoopRegionEnd, 0.0));
        root_obj->setProperty (kKeyLoopRegion, region);
    }

    // 节点图 JSON 写出（轨道/组/pattern 内轨道共用；提取）。
    auto write_graph = [] (const NodeGraphModel& graph, juce::var& graph_obj)
    {
        auto* graph_d = graph_obj.getDynamicObject();

        juce::Array<juce::var> targets_array;
        for (const int target : graph.GetTargetGroupIds())
            targets_array.add (target);
        graph_d->setProperty (kKeyTargetGroups, targets_array);
        juce::Array<juce::var> prefx_targets_array;
        for (const int target : graph.GetPreFxTargetGroupIds())
            prefx_targets_array.add (target);
        graph_d->setProperty (kKeyPreFxTargetGroups, prefx_targets_array);
        graph_d->setProperty (kKeyInputNode, (juce::int64) graph.GetInputNode());
        graph_d->setProperty (kKeyOutputNode, (juce::int64) graph.GetOutputNode());

        juce::Array<juce::var> nodes_array;
        for (const auto& entry : graph.GetNodes())
        {
            const auto& n = entry.second;
            juce::var node_obj (new juce::DynamicObject());
            auto* nd = node_obj.getDynamicObject();
            nd->setProperty (kKeyNodeId, (juce::int64) n.id);
            nd->setProperty (kKeyNodeType, (int) n.type);
            nd->setProperty (kKeyNodeTitle, n.title);
            nd->setProperty (kKeyNodeX, n.pos_x);
            nd->setProperty (kKeyNodeY, n.pos_y);
            nd->setProperty (kKeyNodeColour, n.colour_argb);
            nd->setProperty (kKeyBroadcastLabel, n.broadcast_label);
            nd->setProperty (kKeyPreFader, n.pre_fader);
            // 内置 DSP 节点参数值 + 可调引脚数（com/spl）。
            if (! n.param_values.empty())
            {
                juce::Array<juce::var> params_array;
                for (const double v : n.param_values)
                    params_array.add (v);
                nd->setProperty (kKeyNodeParamValues, params_array);
            }
            if (n.num_input_pins != 2 || n.num_output_pins != 1)
            {
                nd->setProperty (kKeyNodeInputPins, n.num_input_pins);
                nd->setProperty (kKeyNodeOutputPins, n.num_output_pins);
            }

            // env 节点包络关键点（拍/值）+ 插值模式。
            if (n.type == MixNodeType::kEnv)
            {
                juce::Array<juce::var> env_array;
                for (const auto& point : n.env_points)
                {
                    juce::var point_obj (new juce::DynamicObject());
                    auto* pd = point_obj.getDynamicObject();
                    pd->setProperty ("beat", point.beat);
                    pd->setProperty ("value", point.value);
                    env_array.add (point_obj);
                }
                nd->setProperty (kKeyNodeEnvPoints, env_array);
                nd->setProperty (kKeyNodeEnvCurveMode, n.env_curve_mode);
            }

            // Bit Invader 的手绘波表（64 点，值域 -1..+1）。
            // 只在有表时写；没有表 = 用内置锯齿（老工程读到空就是锯齿）。
            if (! n.wavetable.empty())
            {
                juce::Array<juce::var> wave_array;
                for (const float v : n.wavetable)
                    wave_array.add ((double) v);
                nd->setProperty (kKeyNodeWavetable, wave_array);
            }

            if (n.plugin.IsSet())
            {
                juce::var plugin_obj (new juce::DynamicObject());
                auto* pd = plugin_obj.getDynamicObject();
                pd->setProperty (kPropPluginName, n.plugin.name);
                pd->setProperty (kPropPluginFormatName, n.plugin.format);
                pd->setProperty (kPropPluginIdentifier, n.plugin.identifier);
                pd->setProperty (kPropPluginUid, n.plugin.uid);
                pd->setProperty (kPropPluginState, n.plugin.state);
                pd->setProperty (kPropPluginValid, n.plugin.valid);
                nd->setProperty (kKeyPlugin, plugin_obj);
            }

            // 节点级路由目标（P1-5）：每个输出节点独立的目标组列表（空 = Master）。
            if (n.type == MixNodeType::kTrackAudioOut || n.type == MixNodeType::kGroupAudioOut)
            {
                const auto& node_targets = graph.GetNodeRouteTargets (n.id);
                if (! node_targets.empty())
                {
                    juce::Array<juce::var> route_array;
                    for (const int target : node_targets)
                        route_array.add (target);
                    nd->setProperty (kKeyRouteTargets, route_array);
                }
            }

            juce::Array<juce::var> pins_array;
            for (const auto& pin : n.pins)
            {
                juce::var pin_obj (new juce::DynamicObject());
                auto* pin_d = pin_obj.getDynamicObject();
                pin_d->setProperty (kKeyNodePinIndex, pin.id.pin_index);
                pin_d->setProperty (kKeyNodePinKind, (int) pin.kind);
                pin_d->setProperty (kKeyNodePinDataType, (int) pin.data_type);
                pin_d->setProperty (kKeyNodePinVisualType, (int) pin.visual_type);
                pin_d->setProperty (kKeyNodePinChannel, pin.physical_channel);
                pins_array.add (pin_obj);
            }
            nd->setProperty (kKeyPins, pins_array);
            nodes_array.add (node_obj);
        }
        graph_d->setProperty (kKeyNodes, nodes_array);
        // 标记"这张图已经是推子节点时代"—— 之后再加载**不再**做插入迁移，
        // 用户对推子节点的删除/绕过都会原样保留。
        graph_d->setProperty (kKeyFaderMigrated, true);

        juce::Array<juce::var> connections_array;
        for (const auto& conn : graph.GetConnections())
        {
            juce::var conn_obj (new juce::DynamicObject());
            auto* cd = conn_obj.getDynamicObject();
            cd->setProperty (kKeyConnSourceNode, (juce::int64) conn.source.node_id);
            cd->setProperty (kKeyConnSourcePin, conn.source.pin_index);
            cd->setProperty (kKeyConnDestNode, (juce::int64) conn.dest.node_id);
            cd->setProperty (kKeyConnDestPin, conn.dest.pin_index);
            cd->setProperty (kKeyNodePinDataType, (int) conn.data_type);
            connections_array.add (conn_obj);
        }
        graph_d->setProperty (kKeyConnections, connections_array);
    };

    juce::Array<juce::var> tracks_array;
    const auto tracks = _state.getChildWithName (kNodeTracks);
    for (const auto& track : tracks)
    {
        juce::var track_obj (new juce::DynamicObject());
        auto* track_d = track_obj.getDynamicObject();
        track_d->setProperty (kPropTrackId, track.getProperty (kPropTrackId));
        track_d->setProperty (kPropTrackName, track.getProperty (kPropTrackName));
        track_d->setProperty (kPropTrackType, track.getProperty (kPropTrackType));
        track_d->setProperty (kPropTrackColour, track.getProperty (kPropTrackColour));
        track_d->setProperty (kPropTrackVolume, track.getProperty (kPropTrackVolume));
        track_d->setProperty (kPropTrackPan, track.getProperty (kPropTrackPan));
        track_d->setProperty (kPropTrackMuted, track.getProperty (kPropTrackMuted));
        track_d->setProperty (kPropTrackSoloed, track.getProperty (kPropTrackSoloed));
        // （MIDI 录制）：录音预备开关。
        track_d->setProperty (kPropTrackArmed, track.getProperty (kPropTrackArmed, false));
        // 鼓机模式（给默认，旧工程没有该字段时写 false）。
        track_d->setProperty (kPropTrackDrumMode, track.getProperty (kPropTrackDrumMode, false));
        // 纵向折叠状态随工程保存。
        track_d->setProperty (kPropTrackCollapsed, track.getProperty (kPropTrackCollapsed, false));
        track_d->setProperty (kPropTrackDrumPitch, track.getProperty (kPropTrackDrumPitch, 36));
        // （冻结）：只在真的冻结时写，旧工程/未冻结工程不会多出字段。
        if ((bool) track.getProperty (juce::Identifier ("frozen"), false))
        {
            track_d->setProperty (juce::Identifier ("frozen"), true);
            track_d->setProperty (juce::Identifier ("freezePath"),
                                  track.getProperty (juce::Identifier ("freezePath"), juce::String()));
            track_d->setProperty (juce::Identifier ("freezeBpm"),
                                  track.getProperty (juce::Identifier ("freezeBpm"), 0.0));
            track_d->setProperty (juce::Identifier ("freezeSampleRate"),
                                  track.getProperty (juce::Identifier ("freezeSampleRate"), 0));
            track_d->setProperty (juce::Identifier ("freezeHash"),
                                  track.getProperty (juce::Identifier ("freezeHash"), juce::String()));
        }
        // g：自动化轨"影响参数"开关（默认开 = 旧行为；只在关闭时保存）。
        if (track.hasProperty (kPropAutoEnabled)
            && ! (bool) track.getProperty (kPropAutoEnabled, true))
            track_d->setProperty (kPropAutoEnabled, false);
        // 轨道头旋钮的绑定（只在真的绑过时才写，避免每个轨道多两个空字段）。
        if (track.hasProperty (kPropKnobA))
            track_d->setProperty (kPropKnobA, track.getProperty (kPropKnobA).toString());
        if (track.hasProperty (kPropKnobB))
            track_d->setProperty (kPropKnobB, track.getProperty (kPropKnobB).toString());
        // c：pattern 轨道的关联组 id（组由轨道拥有）。
        if (track.hasProperty (kPropPatternGroupId))
            track_d->setProperty (kPropPatternGroupId, track.getProperty (kPropPatternGroupId));

        if (track.hasProperty (kPropPluginName))
        {
            track_d->setProperty (kPropPluginName, track.getProperty (kPropPluginName));
            track_d->setProperty (kPropPluginFormatName, track.getProperty (kPropPluginFormatName));
            track_d->setProperty (kPropPluginIdentifier, track.getProperty (kPropPluginIdentifier));
            track_d->setProperty (kPropPluginUid, track.getProperty (kPropPluginUid));
            track_d->setProperty (kPropPluginState, track.getProperty (kPropPluginState));
            track_d->setProperty (kPropPluginValid, track.getProperty (kPropPluginValid, true));
        }

        juce::Array<juce::var> clips_array;
        const auto clips = track.getChildWithName (kNodeClips);
        for (const auto& clip : clips)
        {
            juce::var clip_obj (new juce::DynamicObject());
            auto* clip_d = clip_obj.getDynamicObject();
            clip_d->setProperty (kPropClipId, clip.getProperty (kPropClipId));
            clip_d->setProperty (kPropClipStartBeat, clip.getProperty (kPropClipStartBeat));
            clip_d->setProperty (kPropClipLengthBeats, clip.getProperty (kPropClipLengthBeats));
            // 鼓机片段标记（保存时给默认 false，读取时容错）。
            clip_d->setProperty (kPropClipDrum, clip.getProperty (kPropClipDrum, false));
            if (clip.hasProperty (kPropClipFilePath))
                clip_d->setProperty (kPropClipFilePath, clip.getProperty (kPropClipFilePath));
            clip_d->setProperty (kPropClipFileName, clip.getProperty (kPropClipFileName));
            // 片段音量（，用户问题 2）：仅非默认值时写出，保持旧工程兼容。
            if (clip.hasProperty (kPropClipGain))
                clip_d->setProperty (kPropClipGain, clip.getProperty (kPropClipGain));
            // 【】音频编辑属性：仅非默认时写出。
            if (clip.hasProperty (kPropClipSourceOffsetBeats))
                clip_d->setProperty (kPropClipSourceOffsetBeats, clip.getProperty (kPropClipSourceOffsetBeats));
            if (clip.hasProperty (kPropClipPolarityInvert))
                clip_d->setProperty (kPropClipPolarityInvert, clip.getProperty (kPropClipPolarityInvert));
            if (clip.hasProperty (kPropClipFadeInBeats))
                clip_d->setProperty (kPropClipFadeInBeats, clip.getProperty (kPropClipFadeInBeats));
            if (clip.hasProperty (kPropClipFadeOutBeats))
                clip_d->setProperty (kPropClipFadeOutBeats, clip.getProperty (kPropClipFadeOutBeats));
            // 变速倍率（缺失 = 原速，旧工程不用重存）。
            if (clip.hasProperty (kPropClipStretchRatio)
                && std::abs ((double) clip.getProperty (kPropClipStretchRatio, 1.0) - 1.0) > 1.0e-6)
                clip_d->setProperty (kPropClipStretchRatio, clip.getProperty (kPropClipStretchRatio));
            // BPM 跟随标记（仅跟随的片段写出；不跟随的老片段保持文件干净）。
            if ((bool) clip.getProperty (kPropClipFollowTempoLocal, false))
                clip_d->setProperty (kPropClipFollowTempoLocal, true);
            if (clip.hasProperty (kPropClipSourceBpmLocal))
                clip_d->setProperty (kPropClipSourceBpmLocal, clip.getProperty (kPropClipSourceBpmLocal));
            // 三模式。必须显式写出（读回时缺 audioMode 会按 followTempo
            // 迁移，而 followTempo=false + 迁移规则会得到 none —— 新工程的 wsola
            // 不写出来，重开就会变成不变速）。
            if (clip.hasProperty (kPropClipAudioModeLocal))
                clip_d->setProperty (kPropClipAudioModeLocal, clip.getProperty (kPropClipAudioModeLocal));
            if (clip.hasProperty (kPropClipExpressionCc))
                clip_d->setProperty (kPropClipExpressionCc, clip.getProperty (kPropClipExpressionCc));
            // CC 曲线（单字符串属性；空 = 不写）。
            if (clip.hasProperty (kPropClipCcLanes))
                clip_d->setProperty (kPropClipCcLanes, clip.getProperty (kPropClipCcLanes));
            if (clip.hasProperty (kPropClipCcModes))
                clip_d->setProperty (kPropClipCcModes, clip.getProperty (kPropClipCcModes));
            // MPE 表情事件（空 = 没有，旧工程完全不受影响）。
            if (clip.hasProperty (kPropClipMpeEvents))
                clip_d->setProperty (kPropClipMpeEvents, clip.getProperty (kPropClipMpeEvents));
            // pattern 单循环长度（；与片段长度分离）。
            if (clip.hasProperty (kKeyPatternLength))
                clip_d->setProperty (kKeyPatternLength, clip.getProperty (kKeyPatternLength));
            // pattern -> 组关联。
            if (clip.hasProperty (kPropPatternGroupId))
                clip_d->setProperty (kPropPatternGroupId, clip.getProperty (kPropPatternGroupId));
            // 多 take 录音（循环录制）。仅非默认时写出（空列表/未选中
            // 不写）；老工程读取容错 = 缺属性 -> 没有 take / 播片段本体。
            if (clip.hasProperty (kPropClipTakePaths))
                clip_d->setProperty (kPropClipTakePaths, clip.getProperty (kPropClipTakePaths));
            if (clip.hasProperty (kPropClipActiveTake))
                clip_d->setProperty (kPropClipActiveTake, clip.getProperty (kPropClipActiveTake));

            // 自动化（ P2-6）：目标 + 插值模式 + 关键点。
            if (clip.hasProperty (kPropAutomationTarget))
            {
                clip_d->setProperty ("automationTarget", clip.getProperty (kPropAutomationTarget));
                clip_d->setProperty ("automationCurveMode", clip.getProperty (kPropAutomationCurveMode, 0));
                const auto a_points = clip.getChildWithName (kNodeAutomationPoints);
                if (a_points.isValid() && a_points.getNumChildren() > 0)
                {
                    juce::Array<juce::var> points_array;
                    for (const auto& point : a_points)
                    {
                        juce::var point_obj (new juce::DynamicObject());
                        auto* pd = point_obj.getDynamicObject();
                        pd->setProperty ("id", point.getProperty (kPropAutomationPointId));
                        pd->setProperty ("beat", point.getProperty (kPropAutomationPointBeat));
                        pd->setProperty ("value", point.getProperty (kPropAutomationPointValue));
                        points_array.add (point_obj);
                    }
                    clip_d->setProperty ("automationPoints", points_array);
                }
            }

            const auto notes = clip.getChildWithName (kNodeNotes);
            if (notes.isValid())
            {
                juce::Array<juce::var> notes_array;
                for (const auto& note : notes)
                {
                    juce::var note_obj (new juce::DynamicObject());
                    auto* note_d = note_obj.getDynamicObject();
                    note_d->setProperty (kPropNoteId, note.getProperty (kPropNoteId, 0));
                    note_d->setProperty (kPropNotePitch, note.getProperty (kPropNotePitch, 60));
                    note_d->setProperty (kPropNoteStartBeat, note.getProperty (kPropNoteStartBeat, 0.0));
                    note_d->setProperty (kPropNoteLengthBeats, note.getProperty (kPropNoteLengthBeats, 0.25));
                    note_d->setProperty (kPropNoteVelocity, note.getProperty (kPropNoteVelocity, 0.8));
                    note_d->setProperty (kPropNotePan, note.getProperty (kPropNotePan, 0.0));
                    // expression 必须给默认 1.0 —— 写 null 会让老工程读回来变成 0（静音）。
                    note_d->setProperty (kPropNoteExpression, note.getProperty (kPropNoteExpression, 1.0));
                    note_d->setProperty (kPropNoteOneShot, note.getProperty (kPropNoteOneShot, false));
                    note_d->setProperty (kPropNoteChannel, note.getProperty (kPropNoteChannel, 1));
                    notes_array.add (note_obj);
                }
                clip_d->setProperty (kKeyNotes, notes_array);
            }

            // pattern 内容：PatternData -> Tracks -> Track(Clips/Notes)。
            const auto pattern_data = clip.getChildWithName (juce::Identifier ("PatternData"));
            if (pattern_data.isValid())
            {
                juce::var pattern_obj (new juce::DynamicObject());
                auto* pattern_d = pattern_obj.getDynamicObject();
                juce::Array<juce::var> p_tracks_array;
                const auto p_tracks = pattern_data.getChildWithName (kNodeTracks);
                for (const auto& p_track : p_tracks)
                {
                    juce::var pt_obj (new juce::DynamicObject());
                    auto* pt_d = pt_obj.getDynamicObject();
                    pt_d->setProperty (kPropTrackId, p_track.getProperty (kPropTrackId));
                    pt_d->setProperty (kPropTrackName, p_track.getProperty (kPropTrackName));
                    pt_d->setProperty (kPropTrackType, p_track.getProperty (kPropTrackType));
                    pt_d->setProperty (kPropTrackColour, p_track.getProperty (kPropTrackColour));
                    // pattern 内轨道与外部轨道规格一致（推子/静音独奏）。
                    pt_d->setProperty (kPropTrackVolume, p_track.getProperty (kPropTrackVolume, 0.8));
                    pt_d->setProperty (kPropTrackPan, p_track.getProperty (kPropTrackPan, 0.0));
                    pt_d->setProperty (kPropTrackMuted, p_track.getProperty (kPropTrackMuted, false));
                    pt_d->setProperty (kPropTrackSoloed, p_track.getProperty (kPropTrackSoloed, false));
                    pt_d->setProperty (kPropTrackDrumMode, p_track.getProperty (kPropTrackDrumMode, false));
                    pt_d->setProperty (kPropTrackCollapsed, p_track.getProperty (kPropTrackCollapsed, false));
                    pt_d->setProperty (kPropTrackDrumPitch, p_track.getProperty (kPropTrackDrumPitch, 36));
                    // pattern 内轨道路由目标组（ P3-8；迁移为
                    // 节点级路由目标 routeTargets，此字段仅保留向后兼容）。
                    const auto p_targets = p_track.getProperty (kKeyTargetGroups, juce::var());
                    if (p_targets.isArray() && p_targets.getArray()->size() > 0)
                        pt_d->setProperty (kKeyTargetGroups, p_targets);

                    juce::Array<juce::var> p_clips_array;
                    const auto p_clips = p_track.getChildWithName (kNodeClips);
                    for (const auto& p_clip : p_clips)
                    {
                        juce::var pc_obj (new juce::DynamicObject());
                        auto* pc_d = pc_obj.getDynamicObject();
                        pc_d->setProperty (kPropClipId, p_clip.getProperty (kPropClipId));
                        pc_d->setProperty (kPropClipStartBeat, p_clip.getProperty (kPropClipStartBeat));
                        pc_d->setProperty (kPropClipLengthBeats, p_clip.getProperty (kPropClipLengthBeats));
                        if (p_clip.hasProperty (kPropClipFilePath))
                            pc_d->setProperty (kPropClipFilePath, p_clip.getProperty (kPropClipFilePath));
                        pc_d->setProperty (kPropClipFileName, p_clip.getProperty (kPropClipFileName));
                        // 片段音量：pattern 内片段同样持久化。
                        if (p_clip.hasProperty (kPropClipGain))
                            pc_d->setProperty (kPropClipGain, p_clip.getProperty (kPropClipGain));
                        // 【】音频编辑属性：仅非默认时写出。
                        if (p_clip.hasProperty (kPropClipSourceOffsetBeats))
                            pc_d->setProperty (kPropClipSourceOffsetBeats, p_clip.getProperty (kPropClipSourceOffsetBeats));
                        if (p_clip.hasProperty (kPropClipPolarityInvert))
                            pc_d->setProperty (kPropClipPolarityInvert, p_clip.getProperty (kPropClipPolarityInvert));
                        if (p_clip.hasProperty (kPropClipFadeInBeats))
                            pc_d->setProperty (kPropClipFadeInBeats, p_clip.getProperty (kPropClipFadeInBeats));
                        if (p_clip.hasProperty (kPropClipFadeOutBeats))
                            pc_d->setProperty (kPropClipFadeOutBeats, p_clip.getProperty (kPropClipFadeOutBeats));
                        if (p_clip.hasProperty (kPropClipStretchRatio)
                            && std::abs ((double) p_clip.getProperty (kPropClipStretchRatio, 1.0) - 1.0) > 1.0e-6)
                            pc_d->setProperty (kPropClipStretchRatio, p_clip.getProperty (kPropClipStretchRatio));
                        // BPM 跟随标记（与主树片段同一约定）。
                        if ((bool) p_clip.getProperty (kPropClipFollowTempoLocal, false))
                            pc_d->setProperty (kPropClipFollowTempoLocal, true);
                        if (p_clip.hasProperty (kPropClipSourceBpmLocal))
                            pc_d->setProperty (kPropClipSourceBpmLocal, p_clip.getProperty (kPropClipSourceBpmLocal));
                        if (p_clip.hasProperty (kPropClipExpressionCc))
                            pc_d->setProperty (kPropClipExpressionCc, p_clip.getProperty (kPropClipExpressionCc));
                        if (p_clip.hasProperty (kPropClipMpeEvents))
                            pc_d->setProperty (kPropClipMpeEvents, p_clip.getProperty (kPropClipMpeEvents));

                        // pattern 内自动化片段：与主树片段一致。
                        if (p_clip.hasProperty (kPropAutomationTarget))
                        {
                            pc_d->setProperty ("automationTarget", p_clip.getProperty (kPropAutomationTarget));
                            pc_d->setProperty ("automationCurveMode",
                                               p_clip.getProperty (kPropAutomationCurveMode, 0));
                            const auto a_points = p_clip.getChildWithName (kNodeAutomationPoints);
                            if (a_points.isValid() && a_points.getNumChildren() > 0)
                            {
                                juce::Array<juce::var> points_array;
                                for (const auto& point : a_points)
                                {
                                    juce::var point_obj (new juce::DynamicObject());
                                    auto* pd = point_obj.getDynamicObject();
                                    pd->setProperty ("id", point.getProperty (kPropAutomationPointId));
                                    pd->setProperty ("beat", point.getProperty (kPropAutomationPointBeat));
                                    pd->setProperty ("value", point.getProperty (kPropAutomationPointValue));
                                    points_array.add (point_obj);
                                }
                                pc_d->setProperty ("automationPoints", points_array);
                            }
                        }

                        const auto p_notes = p_clip.getChildWithName (kNodeNotes);
                        if (p_notes.isValid())
                        {
                            juce::Array<juce::var> p_notes_array;
                            for (const auto& note : p_notes)
                            {
                                juce::var note_obj (new juce::DynamicObject());
                                auto* note_d = note_obj.getDynamicObject();
                                note_d->setProperty (kPropNoteId, note.getProperty (kPropNoteId, 0));
                                note_d->setProperty (kPropNotePitch, note.getProperty (kPropNotePitch, 60));
                                note_d->setProperty (kPropNoteStartBeat, note.getProperty (kPropNoteStartBeat, 0.0));
                                note_d->setProperty (kPropNoteLengthBeats, note.getProperty (kPropNoteLengthBeats, 0.25));
                                note_d->setProperty (kPropNoteVelocity, note.getProperty (kPropNoteVelocity, 0.8));
                                note_d->setProperty (kPropNotePan, note.getProperty (kPropNotePan, 0.0));
                                // expression 必须给默认 1.0 —— 写 null 会让老工程读回来变成 0（静音）。
                                note_d->setProperty (kPropNoteExpression, note.getProperty (kPropNoteExpression, 1.0));
                                note_d->setProperty (kPropNoteOneShot, note.getProperty (kPropNoteOneShot, false));
                                note_d->setProperty (kPropNoteChannel, note.getProperty (kPropNoteChannel, 1));
                                p_notes_array.add (note_obj);
                            }
                            pc_d->setProperty (kKeyNotes, p_notes_array);
                        }
                        p_clips_array.add (pc_obj);
                    }
                    pt_d->setProperty (kKeyClips, p_clips_array);

                    // pattern 内轨道节点图：与外部轨道一致，
                    // 有独立混音图（插件/连线/路由目标）。
                    const int p_track_id = (int) p_track.getProperty (kPropTrackId);
                    const auto* p_graph = GetTrackGraph (p_track_id);
                    if (p_graph != nullptr)
                    {
                        juce::var p_graph_obj (new juce::DynamicObject());
                        write_graph (*p_graph, p_graph_obj);
                        pt_d->setProperty (kKeyGraph, p_graph_obj);
                    }
                    p_tracks_array.add (pt_obj);
                }
                pattern_d->setProperty (kKeyTracks, p_tracks_array);
                clip_d->setProperty (kKeyPatternData, pattern_obj);
            }

            clips_array.add (clip_obj);
        }
        track_d->setProperty (kKeyClips, clips_array);

        // 节点图：拓扑 / 坐标 / 颜色 / 插件描述+状态 / 广播标签 /
        // PreFader / 目标组 / 输入输出节点（write_graph 复用：轨道/组/pattern 内轨道）。
        const int track_id = (int) track.getProperty (kPropTrackId);
        const auto* graph = GetTrackGraph (track_id);
        if (graph != nullptr)
        {
            juce::var graph_obj (new juce::DynamicObject());
            write_graph (*graph, graph_obj);
            track_d->setProperty (kKeyGraph, graph_obj);
        }

        // 模块归属。
        const int module_id = GetModuleIdOfTrack (track_id);
        if (module_id > 0)
            track_d->setProperty (kPropModuleId, module_id);

        tracks_array.add (track_obj);
    }
    root_obj->setProperty (kKeyTracks, tracks_array);

    // 模块定义。
    juce::Array<juce::var> modules_array;
    const auto modules = _state.getChildWithName (kNodeModules);
    for (const auto& module : modules)
    {
        juce::var module_obj (new juce::DynamicObject());
        auto* md = module_obj.getDynamicObject();
        md->setProperty (kPropModuleId, module.getProperty (kPropModuleId));
        md->setProperty (kPropModuleName, module.getProperty (kPropModuleName));
        md->setProperty (kPropModuleColour, module.getProperty (kPropModuleColour));
        md->setProperty (kPropModuleFolded, module.getProperty (kPropModuleFolded, false));
        juce::Array<juce::var> module_tracks_array;
        for (const int t : GetTracksInModule ((int) module.getProperty (kPropModuleId)))
            module_tracks_array.add (t);
        md->setProperty (kKeyModuleTracks, module_tracks_array);
        modules_array.add (module_obj);
    }
    root_obj->setProperty (kKeyModules, modules_array);

    // 组定义：组不是轨道；含各自的节点图（路由/插件）。
    juce::Array<juce::var> groups_array;
    const auto groups = _state.getChildWithName (kNodeGroups);
    for (const auto& group : groups)
    {
        const int group_id = (int) group.getProperty (kPropGroupId);
        juce::var group_obj (new juce::DynamicObject());
        auto* gd = group_obj.getDynamicObject();
        gd->setProperty (kPropGroupId, group.getProperty (kPropGroupId));
        gd->setProperty (kPropGroupName, group.getProperty (kPropGroupName));
        gd->setProperty (kPropGroupColour, group.getProperty (kPropGroupColour));

        const auto* graph = GetTrackGraph (group_id);
        if (graph != nullptr)
        {
            juce::var graph_obj (new juce::DynamicObject());
            write_graph (*graph, graph_obj);
            gd->setProperty (kKeyGraph, graph_obj);
        }

        groups_array.add (group_obj);
    }
    root_obj->setProperty (kKeyGroups, groups_array);

    // 宏定义（Save/Load 对称）。
    root_obj->setProperty (kKeyMacros, _macros.ToJson());

    return root;
}

//==============================================================================
// （用户："打开工程后 MIDI 无声，任何轨道都没声音"）。
// 根因：保存时这些属性用的是 `note.getProperty (kPropNoteExpression)` ——
// **没有默认值**。新建音符并不写 `expression`，于是取到的是 void var，写进 JSON 变成
// `"expression": null`；再读回来 `getProperty (id, 1.0)` 因为"属性存在"而**不会**用
// 默认值，null 转 double = 0 → 引擎给乐器发 CC11=0（表情归零）→ 整个工程的 MIDI
// 全部被压成静音。音频片段不走表情，所以只有 MIDI 没声、音频正常。
// 两边一起修：保存写真实值（不再写 null），读取时把 null/void/非数值一律按默认值处理
//（这样**已经存坏的老工程**打开也能正常出声，不需要用户重存）。
//==============================================================================
namespace
{
juce::var ReadNoteProp (const juce::var& note_var, const juce::Identifier& id,
                        juce::var fallback)
{
    const auto v = note_var.getProperty (id, juce::var());
    if (! v.isDouble() && ! v.isInt() && ! v.isInt64() && ! v.isBool())
        return fallback;   // void / null / 字符串 → 用默认值
    return v;
}
} // namespace

juce::String ProjectModel::SaveToFile (const juce::File& file) const
{
    const auto json_text = juce::JSON::toString (BuildProjectJson(), true);
    if (! file.replaceWithText (json_text, false, false, "\n"))
        return "Failed to write project file: " + file.getFullPathName();
    return {};
}

//==============================================================================
// 恢复快照标记（用户无感，只写进快照的 JSON 根对象）。
//==============================================================================
void ProjectModel::SetRecoveryStamp (int version, const juce::String& mode) const
{
    _recovery_stamp_version = version;
    _recovery_stamp_mode = mode;
}

void ProjectModel::ClearRecoveryStamp() const
{
    _recovery_stamp_version = -1;
    _recovery_stamp_mode.clear();
}

juce::String ProjectModel::LoadFromFile (const juce::File& file)
{
    if (! file.existsAsFile())
        return "Project file not found: " + file.getFullPathName();

    juce::var root;
    const auto parse_result = juce::JSON::parse (file.loadFileAsString(), root);
    if (parse_result.failed())
        return "Invalid JSON in project file: " + file.getFullPathName()
               + " (" + parse_result.getErrorMessage() + ")";

    auto* root_obj = root.getDynamicObject();
    if (root_obj == nullptr)
        return "Project file has no root object: " + file.getFullPathName();

    const int file_version = (int) root.getProperty (kKeyVersion, 0);
    if (file_version < 1 || file_version > kProjectFileVersion)
        return "Unsupported project file version: " + file.getFullPathName();

    // 恢复快照的内部版本号 —— 只读成诊断信息，不参与任何判定。
    _loaded_recovery_stamp = (int) root.getProperty ("recoveryVersion", 0);
    if (_loaded_recovery_stamp > kRecoverySnapshotVersion)
        AppLog::Log ("project: snapshot written by a newer build (recovery v"
                     + juce::String (_loaded_recovery_stamp) + ", this build supports v"
                     + juce::String (kRecoverySnapshotVersion) + "): "
                     + file.getFileName());
    else if (_loaded_recovery_stamp > 0)
        AppLog::Log ("project: recovery snapshot v" + juce::String (_loaded_recovery_stamp)
                     + " (" + root.getProperty (juce::Identifier ("recoveryMode"), juce::var()).toString() + ") "
                     + file.getFileName());
    const auto tracks_var = root.getProperty (kKeyTracks, juce::var());
    if (! tracks_var.isArray())
        return "Project file has no tracks: " + file.getFullPathName();

    // 所有校验通过后才开始重建，失败不会破坏当前工程。
    // 停止播放并移除现有轨道/组。
    _state.setProperty (kPropPlaying, false, nullptr);
    const auto old_tracks = _state.getChildWithName (kNodeTracks);
    if (old_tracks.isValid())
        _state.removeChild (old_tracks, nullptr);
    const auto old_groups = _state.getChildWithName (kNodeGroups);
    if (old_groups.isValid())
        _state.removeChild (old_groups, nullptr);

    // Bug：旧工程 pattern 内嵌套轨道 id 与主树轨道/组 id 冲突
    // （旧版嵌套 id 各自独立计数），加载后同一 id 的图被覆盖/共用。
    // 第一遍：收集顶层 id（主树轨道 + 组），冲突的嵌套 id 重映射为全局唯一。
    std::set<int> used_top_ids;
    for (const auto& track_var : *tracks_var.getArray())
    {
        used_top_ids.insert ((int) track_var.getProperty (kPropTrackId, 0));
        const auto track_graph = track_var.getProperty (kKeyGraph, juce::var());
        // 前旧格式的 kGroup 轨道同样占用顶层 id 空间（迁移为组）。
        (void) track_graph;
    }
    const auto groups_var_early = root.getProperty (kKeyGroups, juce::var());
    if (groups_var_early.isArray())
    {
        for (const auto& group_var : *groups_var_early.getArray())
            used_top_ids.insert ((int) group_var.getProperty (kPropGroupId, 0));
    }
    std::map<int, int> nested_id_remap;   // 旧嵌套 id -> 新全局唯一 id
    std::set<int> assigned_ids = used_top_ids;
    int next_free_id = 1;
    while (assigned_ids.count (next_free_id))
        ++next_free_id;
    for (const auto& track_var : *tracks_var.getArray())
    {
        const auto clips_var = track_var.getProperty (kKeyClips, juce::var());
        if (! clips_var.isArray())
            continue;
        for (const auto& clip_var : *clips_var.getArray())
        {
            const auto pattern_var = clip_var.getProperty (kKeyPatternData, juce::var());
            if (! pattern_var.isObject())
                continue;
            const auto p_tracks_var = pattern_var.getProperty (kKeyTracks, juce::var());
            if (! p_tracks_var.isArray())
                continue;
            for (const auto& p_track_var : *p_tracks_var.getArray())
            {
                const int old_id = (int) p_track_var.getProperty (kPropTrackId, 0);
                if (assigned_ids.count (old_id))
                {
                    while (assigned_ids.count (next_free_id))
                        ++next_free_id;
                    nested_id_remap[old_id] = next_free_id;
                    assigned_ids.insert (next_free_id);
                    ++next_free_id;
                }
                else
                {
                    assigned_ids.insert (old_id);
                }
            }
        }
    }
    // 自动化目标字符串 "track:<id>:..." 里的嵌套 id 一并重映射。
    const auto remap_target_string = [&nested_id_remap] (const juce::String& target)
    {
        if (! target.startsWith ("track:"))
            return target;
        juce::StringArray tokens;
        tokens.addTokens (target, ":", "");
        if (tokens.size() < 3)
            return target;
        const int old_id = tokens[1].getIntValue();
        const auto it = nested_id_remap.find (old_id);
        if (it == nested_id_remap.end())
            return target;
        return "track:" + juce::String (it->second) + ":" + tokens[2];
    };

    const double loaded_bpm = juce::jlimit (1.0, 999.0, (double) root.getProperty (kPropBpm, 120.0));
    _state.setProperty (kPropBpm, loaded_bpm, nullptr);
    //==========================================================================
    // （用户："先打开一个工程，再打开另一个工程，第二个工程的 BPM
    // 没有被正确加载"）★ 真因：
    // 引擎的 valueTreePropertyChanged("bpm") 在 `_model_loading` 期间**早退**，
    // 所以它平时负责的两件事（刷新引擎 _render_bpm + 写模型 setRenderBpm）在加载时
    // 一件都没做。`_bpm` 被本模型的监听更新了，但 `_render_bpm` 仍是**上一个工程**
    // 的值；顶栏 RefreshFromModel / 15Hz timer 读的恰好都是 GetRenderBpm()，
    // SyncModelFromEngine 又发现"两边都是旧值"不会纠正 —— 于是永远显示旧 BPM。
    // 加载完直接把渲染 BPM 对齐到工程 BPM（播放自动化开始后会自己覆盖）。
    //==========================================================================
    _bpm.store (loaded_bpm);
    _render_bpm.store (loaded_bpm);
    _state.setProperty (kPropTimeSigNum, (int) root.getProperty (kPropTimeSigNum, 4), nullptr);
    _state.setProperty (kPropTimeSigDen, (int) root.getProperty (kPropTimeSigDen, 4), nullptr);
    _state.setProperty (kPropGridDivision, (int) root.getProperty (kPropGridDivision, 0), nullptr);

    //==========================================================================
    // 速度/拍号标记。旧工程没有这个数组 = 整首一个速度（保持原样）；
    // 新工程有就把旧的子节点整段换掉（否则"打开另一个工程"会把上一个工程的
    // 标记留在新工程里 —— 与那个 BPM 串味的 bug 同一类）。
    //==========================================================================
    {
        const auto old_tempo = _state.getChildWithName (kNodeTempoMap);
        if (old_tempo.isValid())
            _state.removeChild (old_tempo, nullptr);

        const auto tempo_var = root.getProperty (kKeyTempoMap, juce::var());
        if (tempo_var.isArray() && ! tempo_var.getArray()->isEmpty())
        {
            juce::ValueTree tempo_node (kNodeTempoMap);
            for (const auto& item : *tempo_var.getArray())
            {
                if (! item.isObject())
                    continue;
                const double beat = (double) item.getProperty (kPropTempoBeat, 0.0);
                if (beat <= TempoMap::kEps)
                    continue;
                juce::ValueTree marker (kTypeTempoMarker);
                marker.setProperty (kPropTempoBeat, beat, nullptr);
                marker.setProperty (kPropTempoBpm, (double) item.getProperty (kPropTempoBpm, loaded_bpm), nullptr);
                marker.setProperty (kPropTempoNum, (int) item.getProperty (kPropTempoNum, 4), nullptr);
                marker.setProperty (kPropTempoDen, (int) item.getProperty (kPropTempoDen, 4), nullptr);
                tempo_node.appendChild (marker, nullptr);
            }
            _state.appendChild (tempo_node, nullptr);
        }
        RebuildTempoMap();
    }

    //==========================================================================
    // 结构标记。旧工程没有 markers 数组 = 空表（不报错）；有就整段
    // 换掉旧子节点（与上面 tempoMap 同理，避免"打开另一个工程"串味）。
    //==========================================================================
    {
        const auto old_markers = _state.getChildWithName (kNodeMarkers);
        if (old_markers.isValid())
            _state.removeChild (old_markers, nullptr);

        // 计数器重置后随恢复推进到"最大 id + 1"（必须在这里做，而不是函数末尾的
        // 轨道计数器重置处 —— 那里在本块之后执行，会把算好的值清掉）。
        _next_marker_id = 1;

        const auto markers_var = root.getProperty (kKeyMarkers, juce::var());
        if (markers_var.isArray() && ! markers_var.getArray()->isEmpty())
        {
            juce::ValueTree markers_node (kNodeMarkers);
            for (const auto& item : *markers_var.getArray())
            {
                if (! item.isObject())
                    continue;
                const int id = (int) item.getProperty (kPropMarkerId, 0);
                juce::ValueTree marker (kTypeMarker);
                marker.setProperty (kPropMarkerId, id, nullptr);
                marker.setProperty (kPropMarkerBeat,
                                    juce::jmax (0.0, (double) item.getProperty (kPropMarkerBeat, 0.0)),
                                    nullptr);
                marker.setProperty (kPropMarkerName,
                                    item.getProperty (kPropMarkerName, juce::String()).toString(),
                                    nullptr);
                marker.setProperty (kPropMarkerColour,
                                    juce::jlimit (0, 5, (int) item.getProperty (kPropMarkerColour, 0)),
                                    nullptr);
                markers_node.appendChild (marker, nullptr);
                _next_marker_id = juce::jmax (_next_marker_id, id + 1);
            }
            _state.appendChild (markers_node, nullptr);
        }
    }

    //==========================================================================
    // 用户循环选区。旧工程没有 loopRegion 对象 = 无选区；读到的
    // 几何非法（非有限 / 长度 < 0.25 拍）时同样按"无选区"处理，绝不报错。
    //==========================================================================
    {
        const auto region_var = root.getProperty (kKeyLoopRegion, juce::var());
        bool enabled = false;
        double start = 0.0;
        double end = 0.0;
        if (region_var.isObject())
        {
            enabled = (bool) region_var.getProperty (kPropLoopRegionEnabled, false);
            start = (double) region_var.getProperty (kPropLoopRegionStart, 0.0);
            end = (double) region_var.getProperty (kPropLoopRegionEnd, 0.0);
            if (! std::isfinite (start) || ! std::isfinite (end)
                || end - start < 0.25)
            {
                enabled = false;
                start = 0.0;
                end = 0.0;
            }
        }
        _state.setProperty (kPropLoopRegionEnabled, enabled, nullptr);
        _state.setProperty (kPropLoopRegionStart, start, nullptr);
        _state.setProperty (kPropLoopRegionEnd, end, nullptr);
    }

    juce::ValueTree new_tracks (kNodeTracks);
    for (const auto& track_var : *tracks_var.getArray())
    {
        auto* track_d = track_var.getDynamicObject();
        if (track_d == nullptr)
            continue;

        juce::ValueTree track (juce::Identifier ("Track"));
        track.setProperty (kPropTrackId, (int) track_var.getProperty (kPropTrackId, 0), nullptr);
        track.setProperty (kPropTrackName, track_var.getProperty (kPropTrackName, juce::String ("Track")).toString(), nullptr);
        track.setProperty (kPropTrackType, (int) track_var.getProperty (kPropTrackType, 0), nullptr);
        track.setProperty (kPropTrackColour, (int) track_var.getProperty (kPropTrackColour, juce::var ((juce::int64) 0xffffffff)), nullptr);
        // 推子量程 0%..200%，旧工程里 > 2.0（> +6 dB）的音量加载时夹到 2.0。
        track.setProperty (kPropTrackVolume,
                           juce::jlimit (0.0, kMaxTrackVolumeGain,
                                         (double) track_var.getProperty (kPropTrackVolume, 0.8)),
                           nullptr);
        track.setProperty (kPropTrackPan, (double) track_var.getProperty (kPropTrackPan, 0.0), nullptr);
        track.setProperty (kPropTrackMuted, (bool) track_var.getProperty (kPropTrackMuted, false), nullptr);
        track.setProperty (kPropTrackSoloed, (bool) track_var.getProperty (kPropTrackSoloed, false), nullptr);
        // （MIDI 录制）：录音预备开关（旧工程没有该字段 = 未 armed）。
        track.setProperty (kPropTrackArmed, (bool) track_var.getProperty (kPropTrackArmed, false), nullptr);
        // 旧工程没有该字段 = 钢琴窗（默认 false）。
        track.setProperty (kPropTrackDrumMode, (bool) track_var.getProperty (kPropTrackDrumMode, false), nullptr);
        track.setProperty (kPropTrackCollapsed, (bool) track_var.getProperty (kPropTrackCollapsed, false), nullptr);
        track.setProperty (kPropTrackDrumPitch, juce::jlimit (0, 127,
            (int) track_var.getProperty (kPropTrackDrumPitch, 36)), nullptr);
        // （冻结）：旧工程没有这些字段 = 未冻结（默认 false）。
        if ((bool) track_var.getProperty (juce::Identifier ("frozen"), false))
        {
            track.setProperty (juce::Identifier ("frozen"), true, nullptr);
            track.setProperty (juce::Identifier ("freezePath"),
                               track_var.getProperty (juce::Identifier ("freezePath"), juce::String()), nullptr);
            track.setProperty (juce::Identifier ("freezeBpm"),
                               (double) track_var.getProperty (juce::Identifier ("freezeBpm"), 0.0), nullptr);
            track.setProperty (juce::Identifier ("freezeSampleRate"),
                               (int) track_var.getProperty (juce::Identifier ("freezeSampleRate"), 0), nullptr);
            track.setProperty (juce::Identifier ("freezeHash"),
                               track_var.getProperty (juce::Identifier ("freezeHash"), juce::String()), nullptr);
        }
        // g：自动化轨开关（旧工程没有该字段 = 默认开）。
        if (track_var.hasProperty (kPropAutoEnabled))
            track.setProperty (kPropAutoEnabled,
                               (bool) track_var.getProperty (kPropAutoEnabled, true), nullptr);
        // 轨道头旋钮绑定（旧工程没有这两个字段 = 用默认的 音量/声像）。
        if (track_var.hasProperty (kPropKnobA))
            track.setProperty (kPropKnobA,
                               track_var.getProperty (kPropKnobA, juce::String()).toString(),
                               nullptr);
        if (track_var.hasProperty (kPropKnobB))
            track.setProperty (kPropKnobB,
                               track_var.getProperty (kPropKnobB, juce::String()).toString(),
                               nullptr);
        if (track_var.hasProperty (kPropModuleId))
            track.setProperty (kPropModuleId, (int) track_var.getProperty (kPropModuleId, 0), nullptr);
        // c：pattern 轨道的关联组 id（旧工程没有该字段 = 0，加载后
        // CreateGroupForPattern 会按片段属性/轨道名补建）。
        if (track_var.hasProperty (kPropPatternGroupId))
            track.setProperty (kPropPatternGroupId,
                               (int) track_var.getProperty (kPropPatternGroupId, 0), nullptr);

        if (track_var.hasProperty (kPropPluginName))
        {
            track.setProperty (kPropPluginName, track_var.getProperty (kPropPluginName, juce::String()).toString(), nullptr);
            track.setProperty (kPropPluginFormatName, track_var.getProperty (kPropPluginFormatName, juce::String()).toString(), nullptr);
            track.setProperty (kPropPluginIdentifier, track_var.getProperty (kPropPluginIdentifier, juce::String()).toString(), nullptr);
            track.setProperty (kPropPluginUid, (int) track_var.getProperty (kPropPluginUid, 0), nullptr);
            track.setProperty (kPropPluginState, track_var.getProperty (kPropPluginState, juce::String()).toString(), nullptr);
            track.setProperty (kPropPluginValid, (bool) track_var.getProperty (kPropPluginValid, true), nullptr);
        }

        const auto clips_var = track_var.getProperty (kKeyClips, juce::var());
        if (clips_var.isArray())
        {
            juce::ValueTree clips_node (kNodeClips);
            for (const auto& clip_var : *clips_var.getArray())
            {
                auto* clip_d = clip_var.getDynamicObject();
                if (clip_d == nullptr)
                    continue;

                juce::ValueTree clip (juce::Identifier ("Clip"));
                clip.setProperty (kPropClipId, (int) clip_var.getProperty (kPropClipId, 0), nullptr);
                clip.setProperty (kPropClipStartBeat, (double) clip_var.getProperty (kPropClipStartBeat, 0.0), nullptr);
                clip.setProperty (kPropClipLengthBeats, (double) clip_var.getProperty (kPropClipLengthBeats, 1.0), nullptr);
                clip.setProperty (kPropClipDrum, (bool) clip_var.getProperty (kPropClipDrum, false), nullptr);
                if (clip_var.hasProperty (kPropClipFilePath))
                    clip.setProperty (kPropClipFilePath, clip_var.getProperty (kPropClipFilePath, juce::String()).toString(), nullptr);
                // 【】音频编辑属性读回。
                if (clip_var.hasProperty (kPropClipSourceOffsetBeats))
                    clip.setProperty (kPropClipSourceOffsetBeats,
                                      juce::jmax (0.0, (double) clip_var.getProperty (kPropClipSourceOffsetBeats, 0.0)), nullptr);
                if (clip_var.hasProperty (kPropClipPolarityInvert))
                    clip.setProperty (kPropClipPolarityInvert,
                                      (int) clip_var.getProperty (kPropClipPolarityInvert, 0) != 0 ? 1 : 0, nullptr);
                if (clip_var.hasProperty (kPropClipFadeInBeats))
                    clip.setProperty (kPropClipFadeInBeats,
                                      juce::jmax (0.0, (double) clip_var.getProperty (kPropClipFadeInBeats, 0.0)), nullptr);
                if (clip_var.hasProperty (kPropClipFadeOutBeats))
                    clip.setProperty (kPropClipFadeOutBeats,
                                      juce::jmax (0.0, (double) clip_var.getProperty (kPropClipFadeOutBeats, 0.0)), nullptr);
                clip.setProperty (kPropClipFileName, clip_var.getProperty (kPropClipFileName, juce::String ("clip")).toString(), nullptr);
                // 片段音量：旧工程无该属性 -> 回退 1.0（原始音量）。
                if (clip_var.hasProperty (kPropClipGain))
                    clip.setProperty (kPropClipGain,
                                      juce::jlimit (kMinClipGain, kMaxClipGain,
                                                    (double) clip_var.getProperty (kPropClipGain, 1.0)),
                                      nullptr);
                if (clip_var.hasProperty (kPropClipExpressionCc))
                    clip.setProperty (kPropClipExpressionCc,
                                      juce::jlimit (0, 127, (int) clip_var.getProperty (kPropClipExpressionCc, 11)),
                                      nullptr);
                // CC 曲线读回（旧工程没有该属性 = 没有曲线）。
                if (clip_var.hasProperty (kPropClipCcLanes))
                    clip.setProperty (kPropClipCcLanes,
                                      clip_var.getProperty (kPropClipCcLanes, juce::String()).toString(),
                                      nullptr);
                if (clip_var.hasProperty (kPropClipCcModes))
                    clip.setProperty (kPropClipCcModes,
                                      clip_var.getProperty (kPropClipCcModes, juce::String()).toString(),
                                      nullptr);
                if (clip_var.hasProperty (kPropClipMpeEvents))
                    clip.setProperty (kPropClipMpeEvents,
                                      clip_var.getProperty (kPropClipMpeEvents, juce::String()).toString(),
                                      nullptr);
                // pattern 单循环长度（；旧工程缺失时回退片段长度）。
                if (clip_var.hasProperty (kKeyPatternLength))
                    clip.setProperty (kKeyPatternLength, (double) clip_var.getProperty (kKeyPatternLength, 4.0), nullptr);
                // pattern -> 组关联（旧工程缺失时保持 0 = 未关联）。
                if (clip_var.hasProperty (kPropPatternGroupId))
                    clip.setProperty (kPropPatternGroupId,
                                      (int) clip_var.getProperty (kPropPatternGroupId, 0), nullptr);
                // 多 take 读回。旧工程缺失 = 没有 take / 播片段本体
                //（一切照旧）；值异常时按空串/-1 兜底，不抛不炸。
                if (clip_var.hasProperty (kPropClipTakePaths))
                    clip.setProperty (kPropClipTakePaths,
                                      clip_var.getProperty (kPropClipTakePaths, juce::String()).toString(),
                                      nullptr);
                if (clip_var.hasProperty (kPropClipActiveTake))
                    clip.setProperty (kPropClipActiveTake,
                                      (int) clip_var.getProperty (kPropClipActiveTake, -1),
                                      nullptr);
                // 遗留缺陷修复：变速倍率此前只在保存端写出、
                // 读回端漏读 —— 手动变速保存重开即丢失。跟随 BPM 的有效伸缩率
                // 依赖手动倍率，这里一并补上（旧工程缺失 = 1，原速）。
                if (clip_var.hasProperty (kPropClipStretchRatio))
                    clip.setProperty (kPropClipStretchRatio,
                                      juce::jlimit (0.25, 4.0,
                                                    (double) clip_var.getProperty (kPropClipStretchRatio, 1.0)),
                                      nullptr);
                // BPM 跟随标记读回。老工程缺失 = 不跟随（保持"改 BPM
                // 不跟"的原语义）；sourceBpm 缺失 = 未知源速，跟随退化成手动倍率
                // （与内存中缺属性的处理一致）。
                if (clip_var.hasProperty (kPropClipFollowTempoLocal))
                    clip.setProperty (kPropClipFollowTempoLocal,
                                      (bool) clip_var.getProperty (kPropClipFollowTempoLocal, false),
                                      nullptr);
                if (clip_var.hasProperty (kPropClipSourceBpmLocal))
                    clip.setProperty (kPropClipSourceBpmLocal,
                                      juce::jmax (0.0, (double) clip_var.getProperty (kPropClipSourceBpmLocal, 0.0)),
                                      nullptr);
                // 三模式读回（非法值交给 GetClipAudioMode 的迁移兜底）。
                if (clip_var.hasProperty (kPropClipAudioModeLocal))
                    clip.setProperty (kPropClipAudioModeLocal,
                                      clip_var.getProperty (kPropClipAudioModeLocal, juce::String()).toString(),
                                      nullptr);

                const auto notes_var = clip_var.getProperty (kKeyNotes, juce::var());
                if (notes_var.isArray())
                {
                    juce::ValueTree notes_node (kNodeNotes);
                    for (const auto& note_var : *notes_var.getArray())
                    {
                        auto* note_d = note_var.getDynamicObject();
                        if (note_d == nullptr)
                            continue;

                        juce::ValueTree note (juce::Identifier ("Note"));
                        note.setProperty (kPropNoteId, (int) ReadNoteProp (note_var, kPropNoteId, 0), nullptr);
                        note.setProperty (kPropNotePitch, (int) ReadNoteProp (note_var, kPropNotePitch, 60), nullptr);
                        note.setProperty (kPropNoteStartBeat, (double) ReadNoteProp (note_var, kPropNoteStartBeat, 0.0), nullptr);
                        note.setProperty (kPropNoteLengthBeats, (double) ReadNoteProp (note_var, kPropNoteLengthBeats, 0.25), nullptr);
                        note.setProperty (kPropNoteVelocity, (double) ReadNoteProp (note_var, kPropNoteVelocity, 0.8), nullptr);
                        note.setProperty (kPropNotePan, (double) ReadNoteProp (note_var, kPropNotePan, 0.0), nullptr);
                        // 老工程里 expression 存成了 null —— 这里按 1.0 修回来（否则 CC11=0 全程静音）。
                        note.setProperty (kPropNoteExpression, (double) ReadNoteProp (note_var, kPropNoteExpression, 1.0), nullptr);
                        // 旧工程没有 oneShot = 普通钢琴窗音符。
                        note.setProperty (kPropNoteOneShot, (bool) ReadNoteProp (note_var, kPropNoteOneShot, false), nullptr);
                        note.setProperty (kPropNoteChannel,
                                          juce::jlimit (1, 16, (int) ReadNoteProp (note_var, kPropNoteChannel, 1)),
                                          nullptr);
                        notes_node.appendChild (note, nullptr);
                    }
                    if (notes_node.getNumChildren() > 0)
                        clip.appendChild (notes_node, nullptr);
                }

                // pattern 内容：PatternData -> Tracks -> Track(Clips/Notes)。
                const auto pattern_var = clip_var.getProperty (kKeyPatternData, juce::var());
                if (pattern_var.isObject())
                {
                    juce::ValueTree pattern_data (juce::Identifier ("PatternData"));
                    const auto p_tracks_var = pattern_var.getProperty (kKeyTracks, juce::var());
                    if (p_tracks_var.isArray())
                    {
                        juce::ValueTree p_tracks_node (kNodeTracks);
                        for (const auto& p_track_var : *p_tracks_var.getArray())
                        {
                            juce::ValueTree p_track (juce::Identifier ("Track"));
                            // 旧工程嵌套 id 冲突重映射（见上方第一遍扫描）。
                            int p_track_id = (int) p_track_var.getProperty (kPropTrackId, 0);
                            const auto p_remap = nested_id_remap.find (p_track_id);
                            if (p_remap != nested_id_remap.end())
                                p_track_id = p_remap->second;
                            p_track.setProperty (kPropTrackId, p_track_id, nullptr);
                            p_track.setProperty (kPropTrackName, p_track_var.getProperty (kPropTrackName, juce::String ("Track")).toString(), nullptr);
                            p_track.setProperty (kPropTrackType, (int) p_track_var.getProperty (kPropTrackType, 0), nullptr);
                            p_track.setProperty (kPropTrackColour, (int) p_track_var.getProperty (kPropTrackColour, juce::var ((juce::int64) 0xffffffff)), nullptr);
                            // pattern 内轨道与外部轨道规格一致。
                            p_track.setProperty (kPropTrackVolume,
                                                 juce::jlimit (0.0, kMaxTrackVolumeGain,
                                                               (double) p_track_var.getProperty (kPropTrackVolume, 0.8)),
                                                 nullptr);
                            p_track.setProperty (kPropTrackPan, (double) p_track_var.getProperty (kPropTrackPan, 0.0), nullptr);
                            p_track.setProperty (kPropTrackMuted, (bool) p_track_var.getProperty (kPropTrackMuted, false), nullptr);
                            p_track.setProperty (kPropTrackSoloed, (bool) p_track_var.getProperty (kPropTrackSoloed, false), nullptr);
                            p_track.setProperty (kPropTrackDrumMode, (bool) p_track_var.getProperty (kPropTrackDrumMode, false), nullptr);
                            p_track.setProperty (kPropTrackCollapsed, (bool) p_track_var.getProperty (kPropTrackCollapsed, false), nullptr);
                            p_track.setProperty (kPropTrackDrumPitch, juce::jlimit (0, 127,
                                (int) p_track_var.getProperty (kPropTrackDrumPitch, 36)), nullptr);
                            // pattern 内轨道路由目标组（ P3-8；迁移）。
                            const auto p_targets = p_track_var.getProperty (kKeyTargetGroups, juce::var());
                            if (p_targets.isArray() && p_targets.getArray()->size() > 0)
                                p_track.setProperty (kKeyTargetGroups, p_targets, nullptr);

                            const auto p_clips_var = p_track_var.getProperty (kKeyClips, juce::var());
                            if (p_clips_var.isArray())
                            {
                                juce::ValueTree p_clips_node (kNodeClips);
                                for (const auto& p_clip_var : *p_clips_var.getArray())
                                {
                                    juce::ValueTree p_clip (juce::Identifier ("Clip"));
                                    p_clip.setProperty (kPropClipId, (int) p_clip_var.getProperty (kPropClipId, 0), nullptr);
                                    p_clip.setProperty (kPropClipStartBeat, (double) p_clip_var.getProperty (kPropClipStartBeat, 0.0), nullptr);
                                    p_clip.setProperty (kPropClipLengthBeats, (double) p_clip_var.getProperty (kPropClipLengthBeats, 1.0), nullptr);
                                    if (p_clip_var.hasProperty (kPropClipFilePath))
                                        p_clip.setProperty (kPropClipFilePath, p_clip_var.getProperty (kPropClipFilePath, juce::String()).toString(), nullptr);
                                    // 【】音频编辑属性读回。
                                    if (p_clip_var.hasProperty (kPropClipSourceOffsetBeats))
                                        p_clip.setProperty (kPropClipSourceOffsetBeats,
                                                            juce::jmax (0.0, (double) p_clip_var.getProperty (kPropClipSourceOffsetBeats, 0.0)), nullptr);
                                    if (p_clip_var.hasProperty (kPropClipPolarityInvert))
                                        p_clip.setProperty (kPropClipPolarityInvert,
                                                            (int) p_clip_var.getProperty (kPropClipPolarityInvert, 0) != 0 ? 1 : 0, nullptr);
                                    if (p_clip_var.hasProperty (kPropClipFadeInBeats))
                                        p_clip.setProperty (kPropClipFadeInBeats,
                                                            juce::jmax (0.0, (double) p_clip_var.getProperty (kPropClipFadeInBeats, 0.0)), nullptr);
                                    if (p_clip_var.hasProperty (kPropClipFadeOutBeats))
                                        p_clip.setProperty (kPropClipFadeOutBeats,
                                                            juce::jmax (0.0, (double) p_clip_var.getProperty (kPropClipFadeOutBeats, 0.0)), nullptr);
                                    p_clip.setProperty (kPropClipFileName, p_clip_var.getProperty (kPropClipFileName, juce::String ("clip")).toString(), nullptr);
                                    // 片段音量：pattern 内片段。
                                    if (p_clip_var.hasProperty (kPropClipGain))
                                        p_clip.setProperty (kPropClipGain,
                                                            juce::jlimit (kMinClipGain, kMaxClipGain,
                                                                          (double) p_clip_var.getProperty (kPropClipGain, 1.0)),
                                                            nullptr);
                                    if (p_clip_var.hasProperty (kPropClipExpressionCc))
                                        p_clip.setProperty (kPropClipExpressionCc,
                                                            juce::jlimit (0, 127, (int) p_clip_var.getProperty (kPropClipExpressionCc, 11)),
                                                            nullptr);
                                    if (p_clip_var.hasProperty (kPropClipMpeEvents))
                                        p_clip.setProperty (kPropClipMpeEvents,
                                                            p_clip_var.getProperty (kPropClipMpeEvents, juce::String()).toString(),
                                                            nullptr);
                                    // 变速倍率读回（主树读回端已补遗留缺陷，
                                    // pattern 内片段同样补齐）+ BPM 跟随标记读回。
                                    if (p_clip_var.hasProperty (kPropClipStretchRatio))
                                        p_clip.setProperty (kPropClipStretchRatio,
                                                            juce::jlimit (0.25, 4.0,
                                                                          (double) p_clip_var.getProperty (kPropClipStretchRatio, 1.0)),
                                                            nullptr);
                                    if (p_clip_var.hasProperty (kPropClipFollowTempoLocal))
                                        p_clip.setProperty (kPropClipFollowTempoLocal,
                                                            (bool) p_clip_var.getProperty (kPropClipFollowTempoLocal, false),
                                                            nullptr);
                                    if (p_clip_var.hasProperty (kPropClipSourceBpmLocal))
                                        p_clip.setProperty (kPropClipSourceBpmLocal,
                                                            juce::jmax (0.0, (double) p_clip_var.getProperty (kPropClipSourceBpmLocal, 0.0)),
                                                            nullptr);

                                    const auto p_notes_var = p_clip_var.getProperty (kKeyNotes, juce::var());
                                    if (p_notes_var.isArray())
                                    {
                                        juce::ValueTree p_notes_node (kNodeNotes);
                                        for (const auto& p_note_var : *p_notes_var.getArray())
                                        {
                                            juce::ValueTree note (juce::Identifier ("Note"));
                                            note.setProperty (kPropNoteId, (int) ReadNoteProp (p_note_var, kPropNoteId, 0), nullptr);
                                            note.setProperty (kPropNotePitch, (int) ReadNoteProp (p_note_var, kPropNotePitch, 60), nullptr);
                                            note.setProperty (kPropNoteStartBeat, (double) ReadNoteProp (p_note_var, kPropNoteStartBeat, 0.0), nullptr);
                                            note.setProperty (kPropNoteLengthBeats, (double) ReadNoteProp (p_note_var, kPropNoteLengthBeats, 0.25), nullptr);
                                            note.setProperty (kPropNoteVelocity, (double) ReadNoteProp (p_note_var, kPropNoteVelocity, 0.8), nullptr);
                                            note.setProperty (kPropNotePan, (double) ReadNoteProp (p_note_var, kPropNotePan, 0.0), nullptr);
                                            // pattern 内音符同样容错（null → 1.0）。
                                            note.setProperty (kPropNoteExpression, (double) ReadNoteProp (p_note_var, kPropNoteExpression, 1.0), nullptr);
                                            note.setProperty (kPropNoteOneShot, (bool) ReadNoteProp (p_note_var, kPropNoteOneShot, false), nullptr);
                                            note.setProperty (kPropNoteChannel,
                                                              juce::jlimit (1, 16, (int) ReadNoteProp (p_note_var, kPropNoteChannel, 1)),
                                                              nullptr);
                                            p_notes_node.appendChild (note, nullptr);
                                        }
                                        if (p_notes_node.getNumChildren() > 0)
                                            p_clip.appendChild (p_notes_node, nullptr);
                                    }
                                    // 乐器轨片段保证有 Notes 子树（pattern 内钢琴窗依赖）。
                                    if ((TrackType) (int) p_track.getProperty (kPropTrackType) == TrackType::kInstrument
                                        && ! p_clip.getChildWithName (kNodeNotes).isValid())
                                    {
                                        p_clip.appendChild (juce::ValueTree (kNodeNotes), nullptr);
                                    }

                                    // pattern 内自动化片段：与主树一致。
                                    if (p_clip_var.hasProperty ("automationTarget"))
                                    {
                                        p_clip.setProperty (kPropAutomationTarget,
                                                            remap_target_string (p_clip_var.getProperty ("automationTarget", juce::String()).toString()),
                                                            nullptr);
                                        p_clip.setProperty (kPropAutomationCurveMode,
                                                            (int) p_clip_var.getProperty ("automationCurveMode", 0), nullptr);
                                        const auto a_points_var = p_clip_var.getProperty ("automationPoints", juce::var());
                                        if (a_points_var.isArray())
                                        {
                                            juce::ValueTree a_points_node (kNodeAutomationPoints);
                                            for (const auto& point_var : *a_points_var.getArray())
                                            {
                                                auto* point_d = point_var.getDynamicObject();
                                                if (point_d == nullptr)
                                                    continue;
                                                juce::ValueTree point (kTypeAutomationPoint);
                                                point.setProperty (kPropAutomationPointId,
                                                                   (int) point_var.getProperty ("id", 0), nullptr);
                                                point.setProperty (kPropAutomationPointBeat,
                                                                   (double) point_var.getProperty ("beat", 0.0), nullptr);
                                                point.setProperty (kPropAutomationPointValue,
                                                                   (double) point_var.getProperty ("value", 0.0), nullptr);
                                                a_points_node.appendChild (point, nullptr);
                                            }
                                            if (a_points_node.getNumChildren() > 0)
                                                p_clip.appendChild (a_points_node, nullptr);
                                            else
                                                p_clip.appendChild (juce::ValueTree (kNodeAutomationPoints), nullptr);
                                        }
                                        else
                                        {
                                            p_clip.appendChild (juce::ValueTree (kNodeAutomationPoints), nullptr);
                                        }
                                    }
                                    p_clips_node.appendChild (p_clip, nullptr);
                                }
                                if (p_clips_node.getNumChildren() > 0)
                                    p_track.appendChild (p_clips_node, nullptr);
                            }
                            p_tracks_node.appendChild (p_track, nullptr);
                        }
                        if (p_tracks_node.getNumChildren() > 0)
                            pattern_data.appendChild (p_tracks_node, nullptr);
                    }
                    if (pattern_data.getNumChildren() > 0)
                        clip.appendChild (pattern_data, nullptr);
                }

                // 自动化（ P2-6）：目标 + 插值模式 + 关键点。
                if (clip_var.hasProperty ("automationTarget"))
                {
                    clip.setProperty (kPropAutomationTarget,
                                      remap_target_string (clip_var.getProperty ("automationTarget", juce::String()).toString()),
                                      nullptr);
                    clip.setProperty (kPropAutomationCurveMode,
                                      (int) clip_var.getProperty ("automationCurveMode", 0), nullptr);
                    const auto a_points_var = clip_var.getProperty ("automationPoints", juce::var());
                    if (a_points_var.isArray())
                    {
                        juce::ValueTree a_points_node (kNodeAutomationPoints);
                        for (const auto& point_var : *a_points_var.getArray())
                        {
                            auto* point_d = point_var.getDynamicObject();
                            if (point_d == nullptr)
                                continue;
                            juce::ValueTree point (kTypeAutomationPoint);
                            point.setProperty (kPropAutomationPointId,
                                               (int) point_var.getProperty ("id", 0), nullptr);
                            point.setProperty (kPropAutomationPointBeat,
                                               (double) point_var.getProperty ("beat", 0.0), nullptr);
                            point.setProperty (kPropAutomationPointValue,
                                               (double) point_var.getProperty ("value", 0.0), nullptr);
                            a_points_node.appendChild (point, nullptr);
                        }
                        if (a_points_node.getNumChildren() > 0)
                            clip.appendChild (a_points_node, nullptr);
                        else
                            clip.appendChild (juce::ValueTree (kNodeAutomationPoints), nullptr);
                    }
                    else
                    {
                        clip.appendChild (juce::ValueTree (kNodeAutomationPoints), nullptr);
                    }
                }

                clips_node.appendChild (clip, nullptr);
            }
            if (clips_node.getNumChildren() > 0)
                track.appendChild (clips_node, nullptr);
        }

        new_tracks.appendChild (track, nullptr);
    }

    // 组：组不是轨道。新工程从根节点 groups 数组读取；
    // 旧工程（v1/v2）的 kGroup 轨道迁移为 Groups 条目并从轨道列表移除。
    juce::ValueTree groups_node (kNodeGroups);
    {
        // 旧格式迁移：type == kGroup 的轨道 -> Group 条目。
        for (int i = new_tracks.getNumChildren() - 1; i >= 0; --i)
        {
            auto track = new_tracks.getChild (i);
            if ((TrackType) (int) track.getProperty (kPropTrackType) != TrackType::kGroup)
                continue;

            juce::ValueTree group (kTypeGroup);
            group.setProperty (kPropGroupId, (int) track.getProperty (kPropTrackId), nullptr);
            group.setProperty (kPropGroupName,
                               track.getProperty (kPropTrackName, juce::String ("Group")).toString(),
                               nullptr);
            group.setProperty (kPropGroupColour, (int) track.getProperty (kPropTrackColour, 0), nullptr);
            groups_node.appendChild (group, nullptr);
            new_tracks.removeChild (i, nullptr);
        }

        // 新格式：groups 数组（含每组节点图）。
        const auto groups_var = root.getProperty (kKeyGroups, juce::var());
        if (groups_var.isArray())
        {
            for (const auto& group_var : *groups_var.getArray())
            {
                auto* gd = group_var.getDynamicObject();
                if (gd == nullptr)
                    continue;
                const int group_id = (int) group_var.getProperty (kPropGroupId, 0);
                // 与迁移条目去重（id 相同视为同一组）。
                bool exists = false;
                for (const auto& existing : groups_node)
                {
                    if ((int) existing.getProperty (kPropGroupId) == group_id)
                    {
                        exists = true;
                        break;
                    }
                }
                if (exists)
                    continue;

                juce::ValueTree group (kTypeGroup);
                group.setProperty (kPropGroupId, group_id, nullptr);
                group.setProperty (kPropGroupName, group_var.getProperty (kPropGroupName, juce::String()).toString(), nullptr);
                group.setProperty (kPropGroupColour, (int) group_var.getProperty (kPropGroupColour, 0), nullptr);
                groups_node.appendChild (group, nullptr);
            }
        }
    }
    if (groups_node.getNumChildren() > 0)
        _state.appendChild (groups_node, nullptr);

    // 旧工程没有 Master 组条目 —— 在恢复组图之前补上，
    // 这样它也有自己的 GroupAudioIn -> GroupAudioOut 图（新工程会从 JSON 恢复）。
    EnsureMasterGroup();

    _state.appendChild (new_tracks, nullptr);

    // 模块：重建模块定义（轨道 moduleId 已恢复）。
    {
        const auto old_modules = _state.getChildWithName (kNodeModules);
        if (old_modules.isValid())
            _state.removeChild (old_modules, nullptr);

        const auto modules_var = root.getProperty (kKeyModules, juce::var());
        if (modules_var.isArray())
        {
            juce::ValueTree modules_node (kNodeModules);
            for (const auto& module_var : *modules_var.getArray())
            {
                juce::ValueTree module (kTypeModule);
                module.setProperty (kPropModuleId, (int) module_var.getProperty (kPropModuleId, 0), nullptr);
                module.setProperty (kPropModuleName, module_var.getProperty (kPropModuleName, juce::String()).toString(), nullptr);
                module.setProperty (kPropModuleColour, (int) module_var.getProperty (kPropModuleColour, 0), nullptr);
                module.setProperty (kPropModuleFolded, (bool) module_var.getProperty (kPropModuleFolded, false), nullptr);
                modules_node.appendChild (module, nullptr);
            }
            if (modules_node.getNumChildren() > 0)
                _state.appendChild (modules_node, nullptr);
        }
    }

    // 加载后轨道图重建：旧图（含旧节点 ID/插件信息）作废；
    // 优先按 JSON 恢复节点图（拓扑/插件/广播/目标组），否则懒创建默认图。
    _track_graphs.clear();
    for (const auto& track_var : *tracks_var.getArray())
    {
        const int track_id = (int) track_var.getProperty (kPropTrackId, 0);
        const auto graph_var = track_var.getProperty (kKeyGraph, juce::var());
        if (graph_var.isObject())
            RebuildGraphFromJson (track_id, graph_var);
    }
    // 组图：从 groups 数组恢复；旧格式迁移的组用懒创建默认图。
    {
        const auto groups_var = root.getProperty (kKeyGroups, juce::var());
        if (groups_var.isArray())
        {
            for (const auto& group_var : *groups_var.getArray())
            {
                const int group_id = (int) group_var.getProperty (kPropGroupId, 0);
                const auto graph_var = group_var.getProperty (kKeyGraph, juce::var());
                if (graph_var.isObject())
                    RebuildGraphFromJson (group_id, graph_var);
            }
        }
    }

    // pattern 内轨道图：与外部轨道一致，从嵌套 track 的 graph 块恢复；
    // 旧工程的 targetGroups 属性迁移为节点级路由目标（routeTargets）。
    for (const auto& track : new_tracks)
    {
        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;
        for (const auto& clip : clips)
        {
            const auto pattern_data = clip.getChildWithName (juce::Identifier ("PatternData"));
            if (! pattern_data.isValid())
                continue;
            auto p_tracks = pattern_data.getChildWithName (kNodeTracks);
            if (! p_tracks.isValid())
                continue;
            for (auto p_track : p_tracks)
            {
                const int p_track_id = (int) p_track.getProperty (kPropTrackId, 0);
                const auto graph_var = p_track.getProperty (kKeyGraph, juce::var());
                if (graph_var.isObject())
                {
                    RebuildGraphFromJson (p_track_id, graph_var);
                }
                else if ((TrackType) (int) p_track.getProperty (kPropTrackType, 0)
                         != TrackType::kAutomation)
                {
                    // 无图（旧工程）：按轨道类型懒创建默认图（音频/乐器）。
                    GetOrCreateTrackGraph (p_track_id);
                }

                // 迁移：旧 targetGroups -> 该轨 TrackAudioOut 的节点级路由目标。
                const auto legacy_targets = p_track.getProperty (kKeyTargetGroups, juce::var());
                if (legacy_targets.isArray() && legacy_targets.getArray()->size() > 0)
                {
                    auto& graph = _track_graphs[p_track_id];
                    if (graph.GetOutputNode() != kInvalidNodeID)
                    {
                        std::vector<int> groups;
                        for (const auto& g : *legacy_targets.getArray())
                            groups.push_back ((int) g);
                        graph.SetNodeRouteTargets (graph.GetOutputNode(), groups);
                    }
                    p_track.removeProperty (kKeyTargetGroups, nullptr);
                }
            }
        }
    }

    // 同步 id 与命名计数器，避免后续新建冲突。
    _next_track_id = 1;
    _next_clip_id = 1;
    _next_note_id = 1;
    _audio_track_counter = 0;
    _instrument_track_counter = 0;
    _pattern_track_counter = 0;
    for (const auto& track : new_tracks)
    {
        _next_track_id = juce::jmax (_next_track_id, (int) track.getProperty (kPropTrackId) + 1);
        const auto track_type = (TrackType) (int) track.getProperty (kPropTrackType);
        if (track_type == TrackType::kAudio)
            ++_audio_track_counter;
        else if (track_type == TrackType::kPattern)
            ++_pattern_track_counter;
        else if (track_type == TrackType::kAutomation)
            ++_automation_track_counter;
        else
            ++_instrument_track_counter;

        const auto clips = track.getChildWithName (kNodeClips);
        for (const auto& clip : clips)
        {
            _next_clip_id = juce::jmax (_next_clip_id, (int) clip.getProperty (kPropClipId) + 1);

            // 自动化关键点（；共用 note id 计数空间）。
            const auto a_points = clip.getChildWithName (kNodeAutomationPoints);
            for (const auto& point : a_points)
                _next_note_id = juce::jmax (_next_note_id,
                                            (int) point.getProperty (kPropAutomationPointId) + 1);

            // pattern 嵌套片段/音符/轨道也用全局 id 计数。
            const auto pattern_data = clip.getChildWithName (juce::Identifier ("PatternData"));
            if (pattern_data.isValid())
            {
                const auto p_tracks = pattern_data.getChildWithName (kNodeTracks);
                for (const auto& p_track : p_tracks)
                {
                    // 嵌套轨道 id 同样参与全局计数（否则新建轨道撞号）。
                    _next_track_id = juce::jmax (_next_track_id,
                                                 (int) p_track.getProperty (kPropTrackId) + 1);
                    const auto p_clips = p_track.getChildWithName (kNodeClips);
                    for (const auto& p_clip : p_clips)
                    {
                        _next_clip_id = juce::jmax (_next_clip_id,
                                                    (int) p_clip.getProperty (kPropClipId) + 1);
                        const auto p_notes = p_clip.getChildWithName (kNodeNotes);
                        for (const auto& note : p_notes)
                            _next_note_id = juce::jmax (_next_note_id,
                                                        (int) note.getProperty (kPropNoteId) + 1);
                        const auto p_auto_points = p_clip.getChildWithName (kNodeAutomationPoints);
                        for (const auto& point : p_auto_points)
                            _next_note_id = juce::jmax (_next_note_id,
                                                        (int) point.getProperty (kPropAutomationPointId) + 1);
                    }
                }
                continue;
            }

            const auto notes = clip.getChildWithName (kNodeNotes);
            for (const auto& note : notes)
                _next_note_id = juce::jmax (_next_note_id, (int) note.getProperty (kPropNoteId) + 1);
        }
    }

    // 模块 ID 生成器对齐（模块定义已在上面恢复）。
    g_module_next_id = 1;
    const auto loaded_modules = _state.getChildWithName (kNodeModules);
    for (const auto& module : loaded_modules)
        g_module_next_id = juce::jmax (g_module_next_id, (int) module.getProperty (kPropModuleId) + 1);

    // 组 ID 生成器对齐（组定义已在上面恢复；组与轨道共用实体 ID 空间）。
    _next_group_id = 1;
    // 宏定义。旧工程没有 "macros" 键 -> FromJson(void) 清空，
    // 等价于"没有宏"，不报错（可空属性给默认值 + 读取容错）。
    _macros.FromJson (root.getProperty (kKeyMacros, juce::var()));

    const auto loaded_groups = _state.getChildWithName (kNodeGroups);
    for (const auto& group : loaded_groups)
    {
        _next_group_id = juce::jmax (_next_group_id, (int) group.getProperty (kPropGroupId) + 1);
        _next_track_id = juce::jmax (_next_track_id, (int) group.getProperty (kPropGroupId) + 1);
    }

    // 加载后的撤销历史已无意义，清空避免撤销到旧工程状态。
    _undo_manager.clearUndoHistory();

    //==========================================================================
    // **推子节点迁移必须放在最后（第二阶段）**。
    // 教训（实测：加载真实工程后整轨静音）：如果边恢复图边插入推子节点，新分配的
    // 节点 ID 会与"后面还没恢复的图里从文件读出来的 ID"**撞号**（跨图重复），引擎的
    // `_engine_nodes`（按节点 ID 索引）互相覆盖 → 推子在引擎里根本没建出来 → 链路断裂。
    // 所以：恢复阶段只登记"哪张图需要迁移"，等所有图的 ID 都恢复完、`_next_node_id`
    // 已越过全部已恢复 ID 之后，再统一插入。
    ApplyPendingFaderMigration();

    return {};
}
} // namespace august
