#include "McpTools.h"

#include "McpSession.h"

#include "Audio/AudioEngine.h"
#include "Model/ProjectModel.h"

//==============================================================================
// 第 142 轮（用户："跟进、优化 MCP，现在功能不全面……AI 难以发挥全部实力"）：
//
// 上一版 MCP 能"建轨、写音符、画自动化、挂插件"，但**编排层面**几乎空白：
//   · 改不了速度/拍号 —— 于是 AI 做不了"副歌提速"这种最基本的事；
//   · 改不了音频片段倍速/音量/淡变 —— 只能建，不能调；
//   · 切不了片段、设不了循环、改不了网格 —— AI 只能"整段重写"，不能就地编辑。
//
// 本文件补齐这些，返回体一律**只给必要字段**（AI 的上下文很贵：
// 一个 list_clips 全量返回能把 8k 上下文吃掉一半，模型反而不会干活了）。
//==============================================================================

namespace august::mcp
{

namespace
{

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

juce::var NumProp (const juce::String& description, double min_value, double max_value)
{
    auto p = Prop ("number", description);
    Set (p, "minimum", min_value);
    Set (p, "maximum", max_value);
    return p;
}

juce::var IntProp (const juce::String& description, int min_value, int max_value)
{
    auto p = Prop ("integer", description);
    Set (p, "minimum", min_value);
    Set (p, "maximum", max_value);
    return p;
}

juce::String ClipKind (ProjectModel& model, int clip_id)
{
    if (model.IsAutomationClip (clip_id))  return "automation";
    if (model.IsPatternClip (clip_id))     return "pattern";
    if (model.IsAudioClip (clip_id))       return "audio";
    if (model.IsMIDIClip (clip_id))        return "midi";
    return "unknown";
}

juce::ValueTree RequireClip (ProjectModel& model, int clip_id)
{
    const auto clip = model.GetClip (clip_id);
    if (! clip.isValid())
        Fail ("clip_not_found",
              juce::String (u8"片段 ") + juce::String (clip_id)
                  + juce::String (u8" 不存在；先用 project_list_clips 查 id。"));
    return clip;
}

// 网格名字 -> 枚举（与界面下拉的文案一致，AI 直接抄名字就能用）。
bool GridDivisionFromName (const juce::String& raw, GridDivision& out)
{
    const auto name = raw.trim().toLowerCase().replaceCharacter (' ', '_');
    if (name == "1/2"  || name == "1_2")   { out = GridDivision::kGrid1_2;   return true; }
    if (name == "1/4"  || name == "1_4")   { out = GridDivision::kGrid1_4;   return true; }
    if (name == "1/8"  || name == "1_8")   { out = GridDivision::kGrid1_8;   return true; }
    if (name == "1/16" || name == "1_16")  { out = GridDivision::kGrid1_16;  return true; }
    if (name == "1/32" || name == "1_32")  { out = GridDivision::kGrid1_32;  return true; }
    if (name == "1/64" || name == "1_64")  { out = GridDivision::kGrid1_64;  return true; }
    if (name == "1/128" || name == "1_128") { out = GridDivision::kGrid1_128; return true; }
    if (name == "triplet" || name == "1/8t") { out = GridDivision::kGridTriplet; return true; }
    if (name == "dotted" || name == "dotted_8") { out = GridDivision::kGridDotted; return true; }
    if (name == "1/32t" || name == "32t")  { out = GridDivision::kGrid1_32T; return true; }
    if (name == "1/64t" || name == "64t")  { out = GridDivision::kGrid1_64T; return true; }
    if (name == "1/128t" || name == "128t") { out = GridDivision::kGrid1_128T; return true; }
    if (name == "1/8q" || name == "8q" || name == "quint") { out = GridDivision::kGrid1_8Q; return true; }
    if (name == "1/16q" || name == "16q") { out = GridDivision::kGrid1_16Q; return true; }
    if (name == "1/32q" || name == "32q") { out = GridDivision::kGrid1_32Q; return true; }
    return false;
}

} // namespace

//==============================================================================
void RegisterArrangementTools (McpToolRegistry& registry)
{
    //--------------------------------------------------------------------------
    // 速度 / 拍号标记（第 141 轮的功能，第 142 轮补上 MCP 入口）
    //--------------------------------------------------------------------------
    registry.Add ({ "project_list_tempo_markers",
                    juce::String (u8"列出速度/拍号标记（beat 拍 / 第几小节 / BPM / 拍号）。"
                                    u8"0 拍那一段就是工程根 BPM 与拍号。"),
                    Schema (Obj()), true, false,
                    [] (McpSession& session, const juce::var&)
                    {
                        auto& model = session.GetModel();
                        const auto& map = model.GetTempoMap();
                        auto out = Ok();
                        auto arr = Arr();
                        for (std::size_t i = 0; i < map.points.size(); ++i)
                        {
                            const auto& p = map.points[i];
                            auto entry = Obj();
                            Set (entry, "beat", Num (p.beat));
                            Set (entry, "bar", map.BarAt (p.beat).index + 1);
                            Set (entry, "bpm", Num (p.bpm));
                            Set (entry, "num", p.num);
                            Set (entry, "den", p.den);
                            Set (entry, "is_root", i == 0);
                            Push (arr, entry);
                        }
                        Set (out, "count", (int) map.points.size());
                        Set (out, "markers", arr);
                        return out;
                    } });

    {
        auto props = Obj();
        Set (props, "beat", NumProp (juce::String (u8"生效位置（拍）。0 = 改工程根 BPM"), 0.0, 1.0e6));
        Set (props, "bpm", NumProp (juce::String (u8"速度（20..999）"), 20.0, 999.0));
        Set (props, "numerator", IntProp (juce::String (u8"拍号分子（1..16），可省略 = 沿用"), 1, 16));
        Set (props, "denominator", IntProp (juce::String (u8"拍号分母（2/4/8/16），可省略 = 沿用"), 2, 16));

        registry.Add (WriteTool ("project_set_tempo_marker",
                                 juce::String (u8"在某一拍插入/修改速度与拍号标记（beat=0 改的是工程根值）。"),
                                 WithRequired (Schema (props), { "beat", "bpm" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const double beat = juce::jmax (0.0, GetDouble (args, "beat", 0.0));
                                     const double bpm = juce::jlimit (20.0, 999.0,
                                                                      GetDouble (args, "bpm", 120.0));

                                     // 省略分子/分母 = 沿用该位置的现有拍号（AI 只想改速度时不用重复拍号）。
                                     const auto current = model.GetTempoMap().At (beat);
                                     const int num = juce::jlimit (1, 127, GetInt (args, "numerator", current.num));
                                     const int den = GetInt (args, "denominator", current.den);
                                     if (den != 2 && den != 4 && den != 8 && den != 16)
                                         Fail ("invalid_argument",
                                               juce::String (u8"拍号分母只能是 2 / 4 / 8 / 16。"));

                                     if (beat <= TempoMap::kEps)
                                     {
                                         model.SetBpm (bpm);
                                         model.SetTimeSigNum (num);
                                         model.SetTimeSigDen (den);
                                     }
                                     else
                                     {
                                         model.SetTempoMarker (beat, bpm, num, den);
                                     }

                                     auto out = Ok();
                                     Set (out, "beat", Num (beat));
                                     Set (out, "bpm", Num (model.GetEffectiveBpmAt (beat)));
                                     Set (out, "num", num);
                                     Set (out, "den", den);
                                     Set (out, "beats_per_bar", Num (model.GetBeatsPerBarAt (beat)));
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "beat", NumProp (juce::String (u8"要删掉的标记位置（拍；0 = 无效，根值不能删）"), 0.0, 1.0e6));

        registry.Add (WriteTool ("project_remove_tempo_marker",
                                 juce::String (u8"删除某一拍的速度/拍号标记（之后的段落回到上一段的值）。"),
                                 WithRequired (Schema (props), { "beat" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const double beat = GetDouble (args, "beat", 0.0);
                                     if (beat <= TempoMap::kEps)
                                         Fail ("invalid_argument",
                                               juce::String (u8"0 拍是工程根 BPM/拍号，不能删；"
                                                               u8"要改它请用 project_set_tempo_marker 或 project_set_bpm。"));

                                     const bool existed = std::abs (model.GetTempoMap().At (beat).beat - beat)
                                                          <= TempoMap::kEps;
                                     if (! existed)
                                         Fail ("marker_not_found",
                                               juce::String (u8"第 ") + juce::String (beat, 3)
                                                   + juce::String (u8" 拍没有标记；先用 project_list_tempo_markers 看清单。"));

                                     model.RemoveTempoMarker (beat);
                                     auto out = Ok();
                                     Set (out, "removed_beat", Num (beat));
                                     Set (out, "bpm_after", Num (model.GetEffectiveBpmAt (beat)));
                                     return out;
                                 }));
    }

    //--------------------------------------------------------------------------
    // 音频片段：倍速 / 音量 / 淡变
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "clip_id", IntProp (juce::String (u8"片段 id"), 1, 1 << 30));
        Set (props, "ratio", NumProp (juce::String (u8"倍速（0.25..4；1 = 原速；2 = 快一倍）"), 0.25, 4.0));

        registry.Add (WriteTool ("clip_set_stretch",
                                 juce::String (u8"设置音频片段播放倍速（0.25..4 任意值，超出会被夹住）。"),
                                 WithRequired (Schema (props), { "clip_id", "ratio" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int clip_id = GetInt (args, "clip_id", 0);
                                     RequireClip (model, clip_id);
                                     if (ClipKind (model, clip_id) != "audio")
                                         Fail ("not_audio_clip",
                                               juce::String (u8"片段 ") + juce::String (clip_id)
                                                   + juce::String (u8" 不是音频片段，没有倍速。"));

                                     const double want = GetDouble (args, "ratio", 1.0);
                                     const double ratio = juce::jlimit (0.25, 4.0, want);
                                     model.SetClipStretchRatio (clip_id, ratio);

                                     auto out = Ok();
                                     Set (out, "clip_id", clip_id);
                                     Set (out, "ratio", Num (model.GetClipStretchRatio (clip_id)));
                                     if (std::abs (ratio - want) > 1.0e-9)
                                         Set (out, "note", juce::String (u8"倍速已夹到合法范围 0.25..4。"));
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "clip_id", IntProp (juce::String (u8"片段 id"), 1, 1 << 30));
        Set (props, "gain", NumProp (juce::String (u8"线性增益（0..4；1 = 原音量，2 = +6dB）"), 0.0, 4.0));

        registry.Add (WriteTool ("clip_set_gain",
                                 juce::String (u8"设置片段音量（线性 0..4，1 = 原音量）。"),
                                 WithRequired (Schema (props), { "clip_id", "gain" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int clip_id = GetInt (args, "clip_id", 0);
                                     RequireClip (model, clip_id);
                                     const double gain = juce::jlimit (
                                         0.0, ProjectModel::kMaxClipGain, GetDouble (args, "gain", 1.0));
                                     model.SetClipGain (clip_id, gain);

                                     auto out = Ok();
                                     Set (out, "clip_id", clip_id);
                                     Set (out, "gain", Num (model.GetClipGain (clip_id)));
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "clip_id", IntProp (juce::String (u8"片段 id"), 1, 1 << 30));
        Set (props, "fade_in_beats", NumProp (juce::String (u8"淡入长度（拍；0 = 无）"), 0.0, 1024.0));
        Set (props, "fade_out_beats", NumProp (juce::String (u8"淡出长度（拍；0 = 无）"), 0.0, 1024.0));

        registry.Add (WriteTool ("clip_set_fade",
                                 juce::String (u8"设置音频片段淡入/淡出长度（单位：拍）。"),
                                 WithRequired (Schema (props), { "clip_id" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int clip_id = GetInt (args, "clip_id", 0);
                                     const auto clip = RequireClip (model, clip_id);
                                     const double len = (double) clip.getProperty ("lengthBeats", 1.0);

                                     // 只给了一个就保留另一个（AI 常常只想改淡出）。
                                     const double fin = juce::jlimit (
                                         0.0, len, GetDouble (args, "fade_in_beats",
                                                              model.GetClipFadeInBeats (clip_id)));
                                     const double fout = juce::jlimit (
                                         0.0, len, GetDouble (args, "fade_out_beats",
                                                              model.GetClipFadeOutBeats (clip_id)));
                                     model.SetClipFadeInBeats (clip_id, fin);
                                     model.SetClipFadeOutBeats (clip_id, fout);

                                     auto out = Ok();
                                     Set (out, "clip_id", clip_id);
                                     Set (out, "fade_in_beats", Num (model.GetClipFadeInBeats (clip_id)));
                                     Set (out, "fade_out_beats", Num (model.GetClipFadeOutBeats (clip_id)));
                                     return out;
                                 }));
    }

    //--------------------------------------------------------------------------
    // 片段切开（编排最常用的一步：把长片段在某一拍切开）
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "clip_id", IntProp (juce::String (u8"片段 id"), 1, 1 << 30));
        Set (props, "beat", NumProp (juce::String (u8"在第几拍切开（工程绝对拍）"), 0.0, 1.0e6));

        registry.Add (WriteTool ("clip_split",
                                 juce::String (u8"在指定拍把片段一分为二，返回右半段的新 id。"),
                                 WithRequired (Schema (props), { "clip_id", "beat" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int clip_id = GetInt (args, "clip_id", 0);
                                     const auto clip = RequireClip (model, clip_id);
                                     const double start = (double) clip.getProperty ("startBeat", 0.0);
                                     const double len = (double) clip.getProperty ("lengthBeats", 1.0);
                                     const double beat = GetDouble (args, "beat", start);

                                     if (beat <= start + 1.0e-6 || beat >= start + len - 1.0e-6)
                                         Fail ("bad_argument",
                                               juce::String (u8"切开点必须在片段内部（第 ")
                                                   + juce::String (start, 3) + juce::String (u8"..")
                                                   + juce::String (start + len, 3)
                                                   + juce::String (u8" 拍之间）。"));

                                     const int new_id = model.SplitClipAt (clip_id, beat);
                                     if (new_id <= 0)
                                         Fail ("split_failed", juce::String (u8"切开失败（模型拒绝了这个位置）。"));

                                     auto out = Ok();
                                     Set (out, "left_clip_id", clip_id);
                                     Set (out, "right_clip_id", new_id);
                                     Set (out, "at_beat", Num (beat));
                                     return out;
                                 }));
    }

    //--------------------------------------------------------------------------
    // 循环区（AI 做"只改这一段"时必须能设）
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "start_beat", NumProp (juce::String (u8"循环起点（拍）"), 0.0, 1.0e6));
        Set (props, "end_beat", NumProp (juce::String (u8"循环终点（拍）"), 0.0, 1.0e6));
        Set (props, "clear", Prop ("boolean", juce::String (u8"true = 取消循环（全曲播放），忽略 start/end")));

        registry.Add ({ "transport_set_loop",
                        juce::String (u8"设置/清除循环区间（按拍）。"),
                        Schema (props), false, false,
                        [] (McpSession& session, const juce::var& args)
                        {
                            auto* engine = session.GetEngine();
                            if (engine == nullptr)
                                Fail ("no_audio_engine", juce::String (u8"当前没有音频引擎（headless 模式）。"));

                            auto out = Ok();
                            if (GetBool (args, "clear", false))
                            {
                                engine->ClearLoopRegion();
                                Set (out, "loop", false);
                                return out;
                            }

                            const double start = juce::jmax (0.0, GetDouble (args, "start_beat", 0.0));
                            const double end = GetDouble (args, "end_beat", start + 4.0);
                            if (end <= start + 1.0e-6)
                                Fail ("bad_argument",
                                      juce::String (u8"end_beat 必须大于 start_beat（要取消循环请传 clear=true）。"));

                            engine->SetLoopRegion (start, end);
                            Set (out, "loop", true);
                            Set (out, "start_beat", Num (start));
                            Set (out, "end_beat", Num (end));
                            return out;
                        } });
    }

    //--------------------------------------------------------------------------
    // 网格细分（写音符前先把网格对齐到目标精度）
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "grid",
             Prop ("string", juce::String (u8"网格：1/2 1/4 1/8 1/16 1/32 1/64 1/128 "
                                             u8"triplet / 1/32t / 1/64t / 1/128t "
                                             u8"1/8q / 1/16q / 1/32q（五连音）")));

        registry.Add (WriteTool ("project_set_grid",
                                 juce::String (u8"设置时间线网格细分（决定吸附精度）。"),
                                 WithRequired (Schema (props), { "grid" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     GridDivision division = GridDivision::kGrid1_16;
                                     const auto raw = GetString (args, "grid");
                                     if (! GridDivisionFromName (raw, division))
                                         Fail ("invalid_argument",
                                               juce::String (u8"不认识的网格：") + raw
                                                   + juce::String (u8"。可用 1/2 1/4 1/8 1/16 1/32 1/64 1/128 "
                                                                   u8"triplet 1/32t 1/64t 1/128t "
                                                                   u8"1/8q 1/16q 1/32q。"));

                                     model.SetGridDivision (division);
                                     auto out = Ok();
                                     Set (out, "grid", ProjectModel::GetGridDivisionName (model.GetGridDivision()));
                                     Set (out, "grid_beats", Num (model.GetGridUnitBeats()));
                                     return out;
                                 }));
    }
}

} // namespace august::mcp
