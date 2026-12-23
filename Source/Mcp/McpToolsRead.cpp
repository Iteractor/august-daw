#include "McpTools.h"

#include "McpSession.h"

#include "Audio/AudioEngine.h"
#include "Mix/MixModels.h"
#include "Mix/NodeGraphModel.h"
#include "Model/ProjectModel.h"

#include <map>

namespace august::mcp
{

namespace
{
//==============================================================================
// ★ 中文字面量一律 `juce::String (u8"…")`：
// JUCE 的 `String (const char*)` 把字节按 **Latin-1** 解释，直接写 `"中文"`
// 会变成"å·¥ç¨‹"这种双重编码 —— 在工具描述里尤其致命（AI 读不懂就别想选对工具）。
// 踩过：stdio 第一版跑出来 265 行、描述全是乱码，两个原因一起犯。
//==============================================================================

//==============================================================================
// JSON Schema 小助手。参数一律"宽松"：`additionalProperties: true`，
// 因为不同客户端会自动塞 `_meta` / `session_id` 之类的字段，不该因此报错。
//==============================================================================
juce::var Schema (juce::var properties)
{
    auto s = Obj();
    Set (s, "type", "object");
    Set (s, "properties", (properties.isObject() && ! properties.isArray()) ? properties : Obj());
    Set (s, "additionalProperties", true);
    return s;
}

juce::var Required (std::initializer_list<const char*> names)
{
    auto arr = Arr();
    for (const auto* name : names)
        Push (arr, name);
    return arr;
}

juce::var WithRequired (juce::var schema, std::initializer_list<const char*> names)
{
    Set (schema, "required", Required (names));
    return schema;
}

juce::var Prop (const juce::String& type, const juce::String& description)
{
    auto p = Obj();
    Set (p, "type", type);
    Set (p, "description", description);
    return p;
}

juce::var IntProp (const juce::String& description, int min_value, int max_value)
{
    auto p = Prop ("integer", description);
    Set (p, "minimum", min_value);
    Set (p, "maximum", max_value);
    return p;
}

//==============================================================================
// 节点类型的**稳定短键**：给 AI 用来匹配（type_name 是给人看的标题，会随文案变）。
juce::String NodeTypeKey (MixNodeType type)
{
    switch (type)
    {
        case MixNodeType::kAudioIn:           return "audio_in";
        case MixNodeType::kMidiIn:            return "midi_in";
        case MixNodeType::kTrackAudioOut:     return "track_out";
        case MixNodeType::kPluginFX:          return "plugin_fx";
        case MixNodeType::kPluginInstrument:  return "plugin_instrument";
        case MixNodeType::kBroadcastSender:   return "broadcast_sender";
        case MixNodeType::kBroadcastReceiver: return "broadcast_receiver";
        case MixNodeType::kGroupAudioIn:      return "group_in";
        case MixNodeType::kGroupAudioOut:     return "group_out";
        case MixNodeType::kCombine:           return "combine";
        case MixNodeType::kSplit:             return "split";
        case MixNodeType::kCrossover:         return "crossover";
        case MixNodeType::kSwap:              return "swap";
        case MixNodeType::kMonoFold:          return "mono_fold";
        case MixNodeType::kVolumeLin:         return "volume_lin";
        case MixNodeType::kVolumeDB:          return "volume_db";
        case MixNodeType::kBalance:           return "balance";
        case MixNodeType::kPan:               return "pan";
        case MixNodeType::kDelayMs:           return "delay_ms";
        case MixNodeType::kDelayBeats:        return "delay_beats";
        case MixNodeType::kHoldMs:            return "hold_ms";
        case MixNodeType::kHoldBeats:         return "hold_beats";
        case MixNodeType::kMidiTranspose:     return "midi_transpose";
        case MixNodeType::kMidiNormalize:     return "midi_normalize";
        case MixNodeType::kMidiSender:        return "midi_sender";
        case MixNodeType::kMidiReceiver:      return "midi_receiver";
        case MixNodeType::kMeter:             return "meter";
        case MixNodeType::kProbe:             return "probe";
        case MixNodeType::kEnv:               return "env";
        case MixNodeType::kPitch:             return "pitch";
        case MixNodeType::kAudioInput:        return "audio_input";
        case MixNodeType::kAudioOutput:       return "audio_output";
        case MixNodeType::kFader:             return "fader";
        case MixNodeType::kLimiter:           return "limiter";
        case MixNodeType::kPolarity:          return "polarity";
        default:                              return "unknown";
    }
}

//==============================================================================
// 轨道/片段的属性读取（标识符与工程文件格式一致，见 ProjectModelInternal.h）。
// 那边是匿名 namespace，外部拿不到常量，所以这里用字面量 —— 这些字符串就是
// .jhost 的字段名，改动等于改文件格式。
//==============================================================================
int TreePropInt (const juce::ValueTree& tree, const char* name, int def)
{
    return (int) tree.getProperty (juce::Identifier (name), def);
}

double TreePropDouble (const juce::ValueTree& tree, const char* name, double def)
{
    return (double) tree.getProperty (juce::Identifier (name), def);
}

bool TreePropBool (const juce::ValueTree& tree, const char* name, bool def)
{
    return (bool) tree.getProperty (juce::Identifier (name), def);
}

juce::ValueTree GetTrackTree (ProjectModel& model, int track_id, const char* what)
{
    const auto track = model.GetTrack (track_id);
    if (! track.isValid())
        Fail ("track_not_found",
              juce::String (u8"轨道 ") + juce::String (track_id)
                  + juce::String (u8" 不存在（") + juce::String (what)
                  + juce::String (u8"）。先用 project_list_tracks 查可用 id。"));
    return track;
}

juce::ValueTree GetClipTree (ProjectModel& model, int clip_id, const char* what)
{
    const auto clip = model.GetClip (clip_id);
    if (! clip.isValid())
        Fail ("clip_not_found",
              juce::String (u8"片段 ") + juce::String (clip_id)
                  + juce::String (u8" 不存在（") + juce::String (what)
                  + juce::String (u8"）。先用 project_list_clips 查可用 id。"));
    return clip;
}

} // namespace

//==============================================================================
void RegisterReadTools (McpToolRegistry& registry)
{
    //--------------------------------------------------------------------------
    // project_get_summary
    //--------------------------------------------------------------------------
    registry.Add ({ "project_get_summary",
                    juce::String (u8"工程的总体情况：BPM / 拍号 / 轨道数 / 片段数 / 音符数 / "
                                    u8"播放头 / 是否在播。拿不准工程里有什么时先调这个。"),
                    Schema (Obj()), true, false,
                    [] (McpSession& session, const juce::var&)
                    {
                        auto& model = session.GetModel();
                        auto out = Ok();

                        Set (out, "bpm", Num (model.GetBpm()));

                        auto time_sig = Obj();
                        Set (time_sig, "numerator", model.GetTimeSigNum());
                        Set (time_sig, "denominator", model.GetTimeSigDen());
                        Set (out, "time_signature", time_sig);

                        Set (out, "grid",
                             ProjectModel::GetGridDivisionName (model.GetGridDivision()));

                        //----------------------------------------------------------
                        // 速度/拍号标记直接放进摘要。
                        // 否则 AI 要"看一眼工程有没有变速"就得额外调一次工具 ——
                        // 调用次数和信息量都翻倍，最后它干脆不去看。
                        //----------------------------------------------------------
                        {
                            const auto& map = model.GetTempoMap();
                            if (map.points.size() > 1)
                            {
                                auto markers = Arr();
                                for (std::size_t i = 1; i < map.points.size(); ++i)
                                {
                                    const auto& p = map.points[i];
                                    auto row = Obj();
                                    Set (row, "beat", Num (p.beat));
                                    Set (row, "bar", map.BarAt (p.beat).index + 1);
                                    Set (row, "bpm", Num (p.bpm));
                                    Set (row, "num", p.num);
                                    Set (row, "den", p.den);
                                    Push (markers, row);
                                }
                                Set (out, "tempo_markers", markers);
                            }
                        }

                        const auto track_ids = GetAllTrackIds (model);
                        int num_clips = 0;
                        int num_midi_clips = 0;
                        int num_audio_clips = 0;
                        int num_automation_clips = 0;
                        int num_notes = 0;

                        for (const auto& entry : GetAllClips (model))
                        {
                            const int clip_id = entry.second;
                            ++num_clips;
                            const auto kind = ClipKindName (model, clip_id);
                            if (kind == "audio")
                                ++num_audio_clips;
                            else if (kind == "midi")
                            {
                                ++num_midi_clips;
                                num_notes += model.GetNumNotes (clip_id);
                            }
                            else if (kind == "automation")
                                ++num_automation_clips;
                        }

                        Set (out, "num_tracks", (int) track_ids.size());
                        Set (out, "num_clips", num_clips);
                        Set (out, "num_midi_clips", num_midi_clips);
                        Set (out, "num_audio_clips", num_audio_clips);
                        Set (out, "num_automation_clips", num_automation_clips);
                        Set (out, "num_notes", num_notes);
                        Set (out, "playhead_beat", Num (model.GetPlayheadBeats()));
                        Set (out, "is_playing", model.IsPlaying());
                        Set (out, "project_file", session.GetProjectPath().getFullPathName());
                        Set (out, "has_audio_engine", session.GetEngine() != nullptr);
                        return out;
                    } });

    //--------------------------------------------------------------------------
    // project_list_tracks
    //--------------------------------------------------------------------------
    registry.Add ({ "project_list_tracks",
                    juce::String (u8"列出全部轨道：id / 名字 / 类型（audio/instrument/group/"
                                    u8"pattern/automation）/ 静音 / 独奏 / 录音预备 / 音量（线性与 dB）"
                                    u8"/ 声像 / 片段数 / 目标组。所有需要 track_id 的工具都用这里的 id。"),
                    Schema ([] {
                        auto props = Obj();
                        // 默认精简。`pre_fx_target_groups` 这类内部字段
                        // 每条轨都带一份，AI 从来不用，却要按 token 付费。
                        Set (props, "verbose",
                             Prop ("boolean", juce::String (u8"true = 附带内部字段（pre_fx_target_groups）")));
                        return props;
                    } ()), true, false,
                    [] (McpSession& session, const juce::var& args)
                    {
                        auto& model = session.GetModel();
                        const bool verbose = GetBool (args, "verbose", false);
                        auto out = Ok();

                        auto tracks_json = Arr();
                        const auto tracks = model.GetTracksTree();
                        for (int i = 0; i < tracks.getNumChildren(); ++i)
                        {
                            const auto track = tracks.getChild (i);
                            const int track_id = TreePropInt (track, "id", 0);
                            if (track_id <= 0)
                                continue;

                            auto entry = Obj();
                            Set (entry, "id", track_id);
                            Set (entry, "index", i);
                            Set (entry, "name",
                                 track.getProperty ("name", juce::String()).toString());
                            Set (entry, "type",
                                 TrackTypeName (TreePropInt (track, "type", 0)));

                            const double volume = TreePropDouble (track, "volume", 1.0);
                            Set (entry, "volume", Num (volume));
                            Set (entry, "volume_db", DbText (volume));
                            Set (entry, "pan", Num (TreePropDouble (track, "pan", 0.0)));
                            Set (entry, "muted", TreePropBool (track, "muted", false));
                            Set (entry, "soloed", TreePropBool (track, "soloed", false));
                            Set (entry, "armed", TreePropBool (track, "armed", false));

                            const auto clips = model.GetClipsTree (track_id);
                            Set (entry, "num_clips",
                                 clips.isValid() ? clips.getNumChildren() : 0);

                            if (model.HasTrackPlugin (track_id))
                            {
                                auto plugin = Obj();
                                Set (plugin, "name", model.GetTrackPluginName (track_id));
                                Set (plugin, "valid", model.IsTrackPluginValid (track_id));
                                Set (entry, "plugin", plugin);
                            }

                            auto groups = Arr();
                            for (const int g : model.GetTrackTargetGroups (track_id))
                                Push (groups, g);
                            Set (entry, "target_groups", groups);

                            auto pre_groups = Arr();
                            if (verbose)
                            {
                                for (const int g : model.GetTrackPreFxTargetGroups (track_id))
                                    Push (pre_groups, g);
                                Set (entry, "pre_fx_target_groups", pre_groups);
                            }

                            Push (tracks_json, entry);
                        }

                        Set (out, "num_tracks", (int) tracks_json.getArray()->size());
                        Set (out, "tracks", tracks_json);
                        return out;
                    } });

    //--------------------------------------------------------------------------
    // project_list_clips
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "track_id",
             IntProp (juce::String (u8"只看这一条轨道的片段（省略 = 全部轨道）"), 1, 1 << 30));
        {
            auto kind = Prop ("string", juce::String (u8"只看某一类：audio / midi / "
                                                             u8"pattern / automation（省略 = 全部）"));
            auto allowed = Arr();
            for (const auto* k : { "audio", "midi", "pattern", "automation" })
                Push (allowed, k);
            Set (kind, "enum", allowed);
            Set (props, "kind", kind);
        }
        // 完整文件路径很长（一行 100+ 字符），AI 通常只需要文件名。
        Set (props, "verbose",
             Prop ("boolean", juce::String (u8"true = 附带完整 file_path（默认只给文件名）")));

        registry.Add ({ "project_list_clips",
                        juce::String (u8"列出片段：id / 所属轨道 / 种类 / 起点拍 / 长度拍；"
                                        u8"音频片段还带文件名与增益，MIDI 片段带音符数，"
                                        u8"自动化片段带目标与关键点数。"),
                        Schema (props), true, false,
                        [] (McpSession& session, const juce::var& args)
                        {
                            auto& model = session.GetModel();
                            const int want_track = GetInt (args, "track_id", 0);
                            const auto want_kind = GetString (args, "kind").trim().toLowerCase();

                            if (want_track > 0 && ! model.GetTrack (want_track).isValid())
                                Fail ("track_not_found",
                                      juce::String (u8"轨道 ") + juce::String (want_track)
                                          + juce::String (u8" 不存在；先用 project_list_tracks 查 id。"));

                            auto out = Ok();
                            auto clips_json = Arr();

                            for (const auto& entry : GetAllClips (model))
                            {
                                const int track_id = entry.first;
                                const int clip_id = entry.second;
                                if (want_track > 0 && track_id != want_track)
                                    continue;

                                const auto kind = ClipKindName (model, clip_id);
                                if (want_kind.isNotEmpty() && kind != want_kind)
                                    continue;

                                const auto clip = model.GetClip (clip_id);
                                auto row = Obj();
                                Set (row, "id", clip_id);
                                Set (row, "track_id", track_id);
                                Set (row, "kind", kind);
                                Set (row, "start_beat",
                                     Num (TreePropDouble (clip, "startBeat", 0.0)));
                                Set (row, "length_beats",
                                     Num (TreePropDouble (clip, "lengthBeats", 0.0)));

                                if (kind == "audio")
                                {
                                    Set (row, "file_name",
                                         clip.getProperty ("fileName", juce::String()).toString());
                                    // 路径默认不回：一行 100+ 字符，AI 几乎从不使用。
                                    if (GetBool (args, "verbose", false))
                                        Set (row, "file_path",
                                             clip.getProperty ("filePath", juce::String()).toString());
                                    Set (row, "gain", Num (TreePropDouble (clip, "gain", 1.0)));
                                    Set (row, "fade_in_beats",
                                         Num (TreePropDouble (clip, "fadeInBeats", 0.0)));
                                    Set (row, "fade_out_beats",
                                         Num (TreePropDouble (clip, "fadeOutBeats", 0.0)));
                                }
                                else if (kind == "midi")
                                {
                                    Set (row, "num_notes", model.GetNumNotes (clip_id));
                                    Set (row, "expression_cc", model.GetClipExpressionCc (clip_id));
                                }
                                else if (kind == "automation")
                                {
                                    Set (row, "target", model.GetAutomationTarget (clip_id));
                                    Set (row, "num_points",
                                         model.GetNumAutomationPoints (clip_id));
                                }
                                else if (kind == "pattern")
                                {
                                    Set (row, "num_inner_tracks",
                                         model.GetPatternNumTracks (clip_id));
                                }

                                Push (clips_json, row);
                            }

                            Set (out, "num_clips", (int) clips_json.getArray()->size());
                            Set (out, "clips", clips_json);
                            return out;
                        } });
    }

    //--------------------------------------------------------------------------
    // project_list_notes
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "clip_id",
             IntProp (juce::String (u8"MIDI 片段的 id（用 project_list_clips 查）"), 1, 1 << 30));
        // 分页参数（默认只回 500 个，避免一次吐几千个音符把上下文吃光）。
        Set (props, "offset", IntProp (juce::String (u8"从第几个音符开始（默认 0）"), 0, 1 << 30));
        Set (props, "limit", IntProp (juce::String (u8"最多返回几个（默认 500，上限 5000）"), 1, 5000));

        registry.Add ({ "project_list_notes",
                        juce::String (u8"列出一个 MIDI 片段里的音符（默认前 500 个，用 offset 翻页）："
                                        u8"id / 音高 / 起点拍（相对片段）/ 长度 / 力度 / 表情 / 声像。"),
                        WithRequired (Schema (props), { "clip_id" }), true, false,
                        [] (McpSession& session, const juce::var& args)
                        {
                            auto& model = session.GetModel();
                            const int clip_id = GetInt (args, "clip_id", 0);
                            if (clip_id <= 0)
                                Fail ("invalid_argument",
                                      juce::String (u8"必须给 clip_id（正整数）。"));

                            GetClipTree (model, clip_id, "project_list_notes");

                            if (! model.IsMIDIClip (clip_id))
                                Fail ("not_midi_clip",
                                      juce::String (u8"片段 ") + juce::String (clip_id)
                                          + juce::String (u8" 不是 MIDI 片段（实际是 ")
                                          + ClipKindName (model, clip_id)
                                          + juce::String (u8"）；音符只在 MIDI 片段里。"));

                            auto out = Ok();
                            auto notes_json = Arr();
                            const auto notes = model.GetNotesTree (clip_id);

                            //----------------------------------------------------------
                            // （用户："显示了过多不必要的信息，AI 难以发挥全部实力"）：
                            // 一个 4 小节鼓组就能有几百个音符，全量回吐会把模型上下文吃光，
                            // 结果它反而"看不懂工程"。默认只给前 500 个，剩下的用 offset 翻页。
                            //----------------------------------------------------------
                            const int total_notes = notes.getNumChildren();
                            const int offset = juce::jlimit (0, juce::jmax (0, total_notes),
                                                             GetInt (args, "offset", 0));
                            const int limit = juce::jlimit (1, 5000, GetInt (args, "limit", 500));
                            const int end_index = juce::jmin (total_notes, offset + limit);

                            for (int i = offset; i < end_index; ++i)
                            {
                                const auto note = notes.getChild (i);
                                auto row = Obj();
                                Set (row, "id", TreePropInt (note, "id", 0));
                                Set (row, "pitch", TreePropInt (note, "pitch", 60));
                                Set (row, "start_beat",
                                     Num (TreePropDouble (note, "startBeat", 0.0)));
                                Set (row, "length_beats",
                                     Num (TreePropDouble (note, "lengthBeats", 1.0)));
                                Set (row, "velocity",
                                     Num (TreePropDouble (note, "velocity", 0.8)));
                                Set (row, "expression",
                                     Num (TreePropDouble (note, "expression", 1.0)));
                                Set (row, "pan", Num (TreePropDouble (note, "pan", 0.0)));
                                Push (notes_json, row);
                            }

                            Set (out, "clip_id", clip_id);
                            Set (out, "num_notes", total_notes);
                            Set (out, "returned", (int) notes_json.getArray()->size());
                            // 还有没返回的：给一句人话提示，AI 知道该翻页而不是以为读完了。
                            if (end_index < total_notes)
                                Set (out, "hint",
                                     juce::String (u8"还有 ") + juce::String (total_notes - end_index)
                                         + juce::String (u8" 个音符没返回；带上 offset=")
                                         + juce::String (end_index) + juce::String (u8" 继续读。"));
                            Set (out, "notes", notes_json);
                            return out;
                        } });
    }

    //--------------------------------------------------------------------------
    // project_list_automation
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "track_id",
             IntProp (juce::String (u8"只看这一条轨道（省略 = 全部轨道）"), 1, 1 << 30));

        registry.Add ({ "project_list_automation",
                        juce::String (u8"列出自动化片段：目标串（如 track:3:volume 或 "
                                        u8"node:12:0）/ 曲线模式 / 全部关键点"
                                        u8"（拍相对片段起点，值 0..1 归一化）。"),
                        Schema (props), true, false,
                        [] (McpSession& session, const juce::var& args)
                        {
                            auto& model = session.GetModel();
                            const int want_track = GetInt (args, "track_id", 0);

                            if (want_track > 0 && ! model.GetTrack (want_track).isValid())
                                Fail ("track_not_found",
                                      juce::String (u8"轨道 ") + juce::String (want_track)
                                          + juce::String (u8" 不存在。"));

                            auto out = Ok();
                            auto rows = Arr();

                            for (const auto& entry : GetAllClips (model))
                            {
                                const int track_id = entry.first;
                                const int clip_id = entry.second;
                                if (want_track > 0 && track_id != want_track)
                                    continue;
                                if (! model.IsAutomationClip (clip_id))
                                    continue;

                                const auto clip = model.GetClip (clip_id);
                                auto row = Obj();
                                Set (row, "clip_id", clip_id);
                                Set (row, "track_id", track_id);
                                Set (row, "target", model.GetAutomationTarget (clip_id));
                                Set (row, "start_beat",
                                     Num (TreePropDouble (clip, "startBeat", 0.0)));
                                Set (row, "length_beats",
                                     Num (TreePropDouble (clip, "lengthBeats", 0.0)));
                                Set (row, "curve_mode", model.GetAutomationCurveMode (clip_id));

                                auto points = Arr();
                                for (const auto& point : model.GetAutomationPoints (clip_id))
                                {
                                    auto p = Obj();
                                    Set (p, "beat", Num (point.first));
                                    Set (p, "value", Num (point.second));
                                    Push (points, p);
                                }
                                Set (row, "num_points", (int) points.getArray()->size());
                                Set (row, "points", points);
                                Push (rows, row);
                            }

                            Set (out, "num_automation_clips", (int) rows.getArray()->size());
                            Set (out, "automation", rows);
                            return out;
                        } });
    }

    //--------------------------------------------------------------------------
    // mix_get_graph
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"轨道 id"), 1, 1 << 30));

        registry.Add ({ "mix_get_graph",
                        juce::String (u8"某条轨道的节点图：节点（id / 类型 / 标题 / 参数与量程 / "
                                        u8"引脚数）与连线（源节点+引脚 → 目标节点+引脚）。"),
                        WithRequired (Schema (props), { "track_id" }), true, false,
                        [] (McpSession& session, const juce::var& args)
                        {
                            auto& model = session.GetModel();
                            const int track_id = GetInt (args, "track_id", 0);
                            if (track_id <= 0)
                                Fail ("invalid_argument", juce::String (u8"必须给 track_id。"));

                            GetTrackTree (model, track_id, "mix_get_graph");

                            const auto* graph = model.GetTrackGraph (track_id);
                            if (graph == nullptr)
                                Fail ("graph_not_found",
                                      juce::String (u8"轨道 ") + juce::String (track_id)
                                          + juce::String (u8" 还没有节点图。"));

                            auto out = Ok();
                            Set (out, "track_id", track_id);
                            Set (out, "input_node", (int) graph->GetInputNode());
                            Set (out, "output_node", (int) graph->GetOutputNode());

                            auto nodes_json = Arr();
                            for (const auto& item : graph->GetNodes())
                            {
                                const auto& node = item.second;
                                auto row = Obj();
                                Set (row, "id", (int) node.id);
                                Set (row, "type", (int) node.type);
                                Set (row, "type_key", NodeTypeKey (node.type));
                                Set (row, "type_name", MixNodeTypeName (node.type));
                                Set (row, "title", node.title);
                                Set (row, "x", node.pos_x);
                                Set (row, "y", node.pos_y);

                                int inputs = 0, outputs = 0;
                                for (const auto& pin : node.pins)
                                {
                                    if (pin.kind == PinKind::kInput)
                                        ++inputs;
                                    else
                                        ++outputs;
                                }
                                Set (row, "num_inputs", inputs);
                                Set (row, "num_outputs", outputs);

                                if (node.plugin.IsSet())
                                {
                                    auto plugin = Obj();
                                    Set (plugin, "name", node.plugin.name);
                                    Set (plugin, "format", node.plugin.format);
                                    Set (plugin, "valid", node.plugin.valid);
                                    Set (row, "plugin", plugin);
                                }

                                // 参数按 GetNodeParamDefs 的顺序；值就是模型里存的**物理值**
                                // （与界面旋钮一致，不是 0..1 归一化）。
                                const auto defs = GetNodeParamDefs (node.type);
                                auto params = Arr();
                                for (int i = 0; i < (int) defs.size(); ++i)
                                {
                                    const auto& def = defs[(size_t) i];
                                    auto p = Obj();
                                    Set (p, "index", i);
                                    Set (p, "name", def.name);
                                    Set (p, "value", Num (graph->GetNodeParamValue (node.id, i)));
                                    Set (p, "min", Num (def.min_value));
                                    Set (p, "max", Num (def.max_value));
                                    Set (p, "default", Num (def.default_value));
                                    if (def.unit.isNotEmpty())
                                        Set (p, "unit", def.unit);
                                    Push (params, p);
                                }
                                Set (row, "params", params);
                                Push (nodes_json, row);
                            }

                            auto links_json = Arr();
                            for (const auto& connection : graph->GetConnections())
                            {
                                auto link = Obj();
                                Set (link, "from_node", (int) connection.source.node_id);
                                Set (link, "from_pin", connection.source.pin_index);
                                Set (link, "to_node", (int) connection.dest.node_id);
                                Set (link, "to_pin", connection.dest.pin_index);
                                Set (link, "data_type", PinDataTypeName (connection.data_type));
                                Push (links_json, link);
                            }

                            Set (out, "nodes", nodes_json);
                            Set (out, "connections", links_json);
                            Set (out, "num_nodes", (int) nodes_json.getArray()->size());
                            Set (out, "num_connections", (int) links_json.getArray()->size());
                            return out;
                        } });
    }

    //--------------------------------------------------------------------------
    // mix_get_param
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"轨道 id"), 1, 1 << 30));
        Set (props, "node_id",
             IntProp (juce::String (u8"节点 id（用 mix_get_graph 查）"), 1, 1 << 30));
        Set (props, "param_index",
             IntProp (juce::String (u8"参数下标（从 0 开始，顺序见 mix_get_graph 的 params）"),
                      0, 255));

        registry.Add ({ "mix_get_param",
                        juce::String (u8"读一个节点参数的当前值与量程（物理值，不是 0..1）。"
                                        u8"改参数用 mix_set_param（尚未提供）。"),
                        WithRequired (Schema (props), { "track_id", "node_id", "param_index" }),
                        true, false,
                        [] (McpSession& session, const juce::var& args)
                        {
                            auto& model = session.GetModel();
                            const int track_id = GetInt (args, "track_id", 0);
                            const int node_id = GetInt (args, "node_id", 0);
                            const int index = GetInt (args, "param_index", -1);

                            if (track_id <= 0 || node_id <= 0 || index < 0)
                                Fail ("invalid_argument",
                                      juce::String (u8"track_id / node_id 必须是正整数，"
                                                      u8"param_index 必须 >= 0。"));

                            GetTrackTree (model, track_id, "mix_get_param");

                            const auto* graph = model.GetTrackGraph (track_id);
                            if (graph == nullptr)
                                Fail ("graph_not_found",
                                      juce::String (u8"轨道 ") + juce::String (track_id)
                                          + juce::String (u8" 还没有节点图。"));

                            const auto* node = graph->GetNode ((MixNodeID) node_id);
                            if (node == nullptr)
                                Fail ("node_not_found",
                                      juce::String (u8"节点 ") + juce::String (node_id)
                                          + juce::String (u8" 不在轨道 ") + juce::String (track_id)
                                          + juce::String (u8" 的图里；用 mix_get_graph 查。"));

                            const auto defs = GetNodeParamDefs (node->type);
                            if (index >= (int) defs.size())
                                Fail ("param_out_of_range",
                                      juce::String (u8"节点 ") + juce::String (node_id)
                                          + juce::String (u8"（") + MixNodeTypeName (node->type)
                                          + juce::String (u8"）只有 ")
                                          + juce::String ((int) defs.size())
                                          + juce::String (u8" 个参数，下标 ") + juce::String (index)
                                          + juce::String (u8" 越界。"));

                            const auto& def = defs[(size_t) index];
                            auto out = Ok();
                            Set (out, "track_id", track_id);
                            Set (out, "node_id", node_id);
                            Set (out, "param_index", index);
                            Set (out, "name", def.name);
                            Set (out, "value", Num (graph->GetNodeParamValue (node->id, index)));
                            Set (out, "min", Num (def.min_value));
                            Set (out, "max", Num (def.max_value));
                            Set (out, "default", Num (def.default_value));
                            Set (out, "step", Num (def.step));
                            if (def.unit.isNotEmpty())
                                Set (out, "unit", def.unit);
                            return out;
                        } });
    }

    //--------------------------------------------------------------------------
    // transport_get_state
    //--------------------------------------------------------------------------
    registry.Add ({ "transport_get_state",
                    juce::String (u8"走带与录音状态：是否在播 / 播放头（拍）/ 录音预备的目标轨 / "
                                    u8"音频输入通道数 / 采样率。界面上的走带信息就是这一份。"),
                    Schema (Obj()), true, false,
                    [] (McpSession& session, const juce::var&)
                    {
                        auto& model = session.GetModel();
                        auto out = Ok();

                        auto* engine = session.GetEngine();
                        Set (out, "is_playing",
                             engine != nullptr ? engine->IsPlaying() : model.IsPlaying());
                        Set (out, "playhead_beat",
                             Num (engine != nullptr ? engine->GetPlayheadBeats()
                                                    : model.GetPlayheadBeats()));
                        Set (out, "bpm", Num (model.GetBpm()));
                        Set (out, "has_audio_engine", engine != nullptr);

                        if (engine != nullptr)
                        {
                            Set (out, "record_enabled", engine->IsRecordEnabled());
                            Set (out, "audio_record_target_track",
                                 engine->GetAudioRecordTargetTrack());
                            Set (out, "midi_record_target_track",
                                 engine->GetRecordTargetTrack());
                            Set (out, "device_input_channels",
                                 engine->GetDeviceInputChannelCount());
                            Set (out, "sample_rate", Num (engine->GetWaveformSampleRate()));
                        }

                        return out;
                    } });

    //--------------------------------------------------------------------------
    // meter_get_levels
    //--------------------------------------------------------------------------
    registry.Add ({ "meter_get_levels",
                    juce::String (u8"电平：主输出 + **每条轨道**的峰值（线性与 dBFS）。"
                                    u8"是「最近一个音频块」的值 —— 播放/导出时才有意义；"
                                    u8"没有音频引擎时返回 available=false。"
                                    u8"调混音时先看这个：谁的电平明显高于别人，就先降谁。"),
                    Schema (Obj()), true, false,
                    [] (McpSession& session, const juce::var&)
                    {
                        auto out = Ok();
                        auto* engine = session.GetEngine();
                        if (engine == nullptr)
                        {
                            Set (out, "available", false);
                            Set (out, "message",
                                 juce::String (u8"这个会话没有音频引擎（headless 只读模式）。"));
                            return out;
                        }

                        const double peak = (double) engine->GetLastMixPeak();
                        Set (out, "available", true);
                        Set (out, "master_peak", Num (peak));
                        Set (out, "master_peak_db", DbText (peak));
                        Set (out, "is_playing", engine->IsPlaying());

                        // 每轨峰值（引擎在每轨 TrackAudioOut 上量，音频线程一次原子 store）。
                        auto& model = session.GetModel();
                        auto tracks = Arr();
                        for (const int track_id : GetAllTrackIds (model))
                        {
                            const auto track = model.GetTrack (track_id);
                            if (! track.isValid())
                                continue;

                            auto row = Obj();
                            const double track_peak = (double) engine->GetTrackPeak (track_id);
                            Set (row, "track_id", track_id);
                            Set (row, "name", track.getProperty ("name").toString());
                            Set (row, "type",
                                 TrackTypeName ((int) track.getProperty ("type", 0)));
                            Set (row, "peak", Num (track_peak));
                            Set (row, "peak_db", DbText (track_peak));
                            Set (row, "muted", (bool) track.getProperty ("muted", false));
                            Push (tracks, row);
                        }
                        Set (out, "tracks", tracks);
                        return out;
                    } });

    //==========================================================================
    // （用户："让别的连上 1313 的 Agent 至少知道怎么使用"）。
    // 以前外部 Agent 连上 TCP（用户实际开的端口是 1313）后，只有 initialize 里
    // 四句 instructions，真正能不能用全靠它自己去猜 tools/list 里 50 多个工具。
    // 现在给一个**自助入口**：先调 server_help 就能拿到连接格式、调用示例、
    // 推荐工作流、动态生成的工具分组清单和常见坑。清单从 registry 现取，
    // 以后新增工具不用回来改这段说明（避免文档和代码分叉）。
    //==========================================================================
    registry.Add ({ "server_help",
                    juce::String (u8"【第一次连接先调这个】August MCP 的完整用法："
                                    u8"连接/调用格式、JSON 示例、推荐工作流、全部工具分组清单、注意事项。"),
                    Schema (Obj()), true, false,
                    [&registry] (McpSession& session, const juce::var&)
                    {
                        auto out = Ok();
                        Set (out, "server", juce::String (u8"August DAW · 本机 MCP 工具服务"));
                        Set (out, "transport",
                             juce::String (u8"JSON-RPC 2.0。stdio：进程 stdin/stdout，一行一条 JSON；"
                                            u8"TCP：裸 TCP 连正在运行的宿主（本机 127.0.0.1，"
                                            u8"端口在宿主「MCP」设置里填，例如 1313），"
                                            u8"同样一行一条 JSON、**不是 HTTP / SSE**，每行以换行结束。"));

                        //---- 最小握手与调用示例（照抄就能跑）----
                        auto examples = Obj();
                        Set (examples, "initialize",
                             juce::String (u8"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\","
                                              u8"\"params\":{\"protocolVersion\":\"2024-11-05\","
                                              u8"\"capabilities\":{},\"clientInfo\":{\"name\":\"my-agent\","
                                              u8"\"version\":\"1.0\"}}}"));
                        Set (examples, "initialized_notification",
                             juce::String (u8"{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}"));
                        Set (examples, "list_tools",
                             juce::String (u8"{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}"));
                        Set (examples, "call_tool",
                             juce::String (u8"{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\","
                                              u8"\"params\":{\"name\":\"project_get_summary\","
                                              u8"\"arguments\":{}}}"));
                        Set (out, "examples", examples);

                        auto workflow = Arr();
                        Push (workflow, juce::String (u8"1) 先发 initialize，再发 notifications/initialized（通知不回包，别等响应）。"));
                        Push (workflow, juce::String (u8"2) 调 server_help（本工具）或直接 tools/list 看清有哪些工具。"));
                        Push (workflow, juce::String (u8"3) 用 project_get_summary / project_list_tracks / project_list_clips 查工程的真实 id。"));
                        Push (workflow, juce::String (u8"4) 拿 list 到的 id 调写工具（project_add_track、clip_add_midi、note_add…）。"));
                        Push (workflow, juce::String (u8"4b) 加了第三方插件（VST3 / CLAP）后：先 plugin_get_presets，优先 plugin_load_preset 选现成音色，再用 plugin_set_param 微调。"));
                        Push (workflow, juce::String (u8"5) 最后 project_save 落盘；每次写入都是独立的可撤销事务（Ctrl+Z 退回一步）。"));
                        Set (out, "workflow", workflow);

                        auto rules = Arr();
                        Push (rules, juce::String (u8"工具名统一下划线 + 分组前缀（project_ / clip_ / note_ / plugin_ / mix_ / automation_ / transport_ / export_ / analysis_ / web_）；点号写法（project.list_tracks）也接受。"));
                        Push (rules, juce::String (u8"参数名固定：track_id / clip_id / note_id / node_id / param_index / start_beat / length_beats / beat / value；成功返回 {ok:true,...}，失败返回 {ok:false,error,message}。"));
                        Push (rules, juce::String (u8"参数一律放在 params.arguments 对象里；name 放在 params.name。"));
                        Push (rules, juce::String (u8"任何轨道/片段/节点/音符 id 都必须先用对应的 list 工具查出来，不要自己编。"));
                        Push (rules, juce::String (u8"只读工具不改工程；写工具返回 undo 字段，一次调用 = 一个撤销步骤。"));
                        Push (rules, juce::String (u8"TCP 连的是正在运行的宿主：禁止 project_load，换工程要走界面；stdio 一次性进程允许。"));
                        Push (rules, juce::String (u8"工具失败回 {ok:false,error,message}，不会把连接打死；看懂 message 再决定重试。"));
                        Push (rules, juce::String (u8"读电平/频谱要用 meter_get_levels / analysis_get_spectrum —— 宿主不把音频流推给客户端。"));
                        Push (rules, juce::String (u8"第三方插件有自带预设时优先用 plugin_get_presets + plugin_load_preset 选音色（比逐个调参数更快更稳）；只有 total<=1 才退回 plugin_get_params + plugin_set_param。"));
                        Set (out, "rules", rules);

                        //---- 动态分组清单（新增工具自动出现，无需改这里）----
                        std::map<juce::String, juce::Array<juce::var>> groups;
                        for (const auto& tool : registry.GetAllTools())
                        {
                            const juce::String name = tool.name;
                            const int split = name.indexOfChar ('_');
                            juce::String group = split > 0 ? name.substring (0, split) : name;
                            // 统一分组名称（notes_add_many 归入 note，不单独出现 notes 组）。
                            if (group == "notes") group = "note";
                            auto row = Obj();
                            Set (row, "name", name);
                            Set (row, "description", tool.description);
                            Set (row, "kind", tool.read_only ? juce::String ("read")
                                                             : juce::String ("write"));
                            groups[group].add (row);
                        }
                        auto group_list = Arr();
                        for (auto& kv : groups)
                        {
                            auto g = Obj();
                            Set (g, "group", kv.first);
                            auto items = Arr();
                            for (const auto& row : kv.second)
                                Push (items, row);
                            Set (g, "tools", items);
                            Push (group_list, g);
                        }
                        Set (out, "tool_count", registry.GetNumTools());
                        Set (out, "tool_groups", group_list);

                        auto& model = session.GetModel();
                        auto current = Obj();
                        const auto path = session.GetProjectPath();
                        Set (current, "project_path", path.getFullPathName());
                        Set (current, "project_has_path", path.getFullPathName().isNotEmpty());
                        Set (current, "bpm", Num (model.GetBpm()));
                        Set (current, "track_count", model.GetNumTracks());
                        Set (current, "project_load_allowed", session.IsProjectLoadAllowed());
                        Set (out, "current_project", current);

                        return out;
                    } });
}

} // namespace august::mcp
