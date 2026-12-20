#include "McpTools.h"

#include "McpSession.h"

#include "Audio/AudioEngine.h"
#include "Mix/MixModels.h"
#include "Mix/NodeGraphModel.h"
#include "Model/ProjectModel.h"

namespace august::mcp
{

namespace
{
//==============================================================================
// 共用小助手（中文字面量一律 juce::String (u8"…") —— 见 McpToolsRead.cpp 的说明）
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

//------------------------------------------------------------------------------
juce::ValueTree RequireTrack (ProjectModel& model, int track_id, const char* what)
{
    const auto track = model.GetTrack (track_id);
    if (! track.isValid())
        Fail ("track_not_found",
              juce::String (u8"轨道 ") + juce::String (track_id)
                  + juce::String (u8" 不存在（") + juce::String (what)
                  + juce::String (u8"）。先用 project_list_tracks 查可用 id。"));
    return track;
}

juce::ValueTree RequireClip (ProjectModel& model, int clip_id, const char* what)
{
    const auto clip = model.GetClip (clip_id);
    if (! clip.isValid())
        Fail ("clip_not_found",
              juce::String (u8"片段 ") + juce::String (clip_id)
                  + juce::String (u8" 不存在（") + juce::String (what)
                  + juce::String (u8"）。先用 project_list_clips 查可用 id。"));
    return clip;
}

void RequireMidiClip (ProjectModel& model, int clip_id, const char* what)
{
    RequireClip (model, clip_id, what);
    if (! model.IsMIDIClip (clip_id))
        Fail ("not_midi_clip",
              juce::String (u8"片段 ") + juce::String (clip_id)
                  + juce::String (u8" 不是 MIDI 片段（实际是 ") + ClipKindName (model, clip_id)
                  + juce::String (u8"）；音符只能加在 MIDI 片段里。"));
}

// 夹紧 + 报告（AI 生成脏数据是常态：越界要落地成合法值，同时告诉它被夹了）。
double ClampReport (double value, double lo, double hi, bool& was_clamped)
{
    was_clamped = (value < lo || value > hi);
    return juce::jlimit (lo, hi, value);
}

void AddClampHint (juce::var& result, bool was_clamped, const juce::String& what,
                   double given, double used)
{
    if (! was_clamped)
        return;
    Set (result, "clamped", true);
    Set (result, "hint",
         juce::String (u8"参数 ") + what + juce::String (u8" 超出范围（给了 ")
             + juce::String (given, 4) + juce::String (u8"），已按 ")
             + juce::String (used, 4) + juce::String (u8" 处理。"));
}

//------------------------------------------------------------------------------
// 批量写期间的"引擎重建抑制"。
//
// ★ 工程铁律 4：写模型会触发全量 RebuildPlaybackSnapshot；AI 一次写几百个音符
//   就会掐断正在播的声音。所以批量接口先挂起增量同步，末尾**只重建一次**。
//------------------------------------------------------------------------------
struct EngineRebuildGuard
{
    explicit EngineRebuildGuard (AudioEngine* engine) : _engine (engine)
    {
        if (_engine != nullptr)
            _engine->SetModelLoading (true);
    }

    ~EngineRebuildGuard() { Finish(); }

    void Finish()
    {
        if (_engine == nullptr || _done)
            return;
        _done = true;
        _engine->SetModelLoading (false);
        // 一次整图重建就够（音量/声像走各自的属性监听，不在这里补）。
        _engine->RebuildPlaybackSnapshot();
    }

private:
    AudioEngine* _engine = nullptr;
    bool _done = false;
};

// 从 arguments 里读一个"音符对象"（note_add / notes_add_many 共用）。
struct NoteSpec
{
    int pitch = 60;
    double start_beat = 0.0;
    double length_beats = 1.0;
    double velocity = 0.8;
    double expression = 1.0;
    double pan = 0.0;
    bool has_expression = false;
    bool has_pan = false;
};

NoteSpec ParseNoteSpec (const juce::var& object)
{
    NoteSpec spec;
    spec.pitch = GetInt (object, "pitch", 60);
    spec.start_beat = GetDouble (object, "start_beat", 0.0);
    spec.length_beats = GetDouble (object, "length_beats", 1.0);
    spec.velocity = GetDouble (object, "velocity", 0.8);
    spec.has_expression = Has (object, "expression");
    spec.expression = GetDouble (object, "expression", 1.0);
    spec.has_pan = Has (object, "pan");
    spec.pan = GetDouble (object, "pan", 0.0);
    return spec;
}

// 校验 + 夹紧（返回真正写进模型的值，顺带把"被夹过"记在 spec 里）。
int SanitisePitch (int pitch) { return juce::jlimit (0, 127, pitch); }

// 写一个音符（含可选的表情/声像）。返回 note id。
int WriteNote (ProjectModel& model, int clip_id, const NoteSpec& spec)
{
    const int note_id = model.AddNote (clip_id, SanitisePitch (spec.pitch),
                                       juce::jmax (0.0, spec.start_beat),
                                       juce::jmax (0.015625, spec.length_beats),
                                       juce::jlimit (0.0, 1.0, spec.velocity));
    if (note_id <= 0)
        return -1;

    if (spec.has_expression)
        model.SetNoteExpression (clip_id, note_id, juce::jlimit (0.0, 1.0, spec.expression));
    if (spec.has_pan)
        model.SetNotePan (clip_id, note_id, juce::jlimit (-1.0, 1.0, spec.pan));

    return note_id;
}

} // namespace

//==============================================================================
void RegisterWriteTools (McpToolRegistry& registry)
{
    //--------------------------------------------------------------------------
    // 工程参数
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "bpm", NumProp (juce::String (u8"速度（20..999）"), 20.0, 999.0));

        registry.Add (WriteTool ("project_set_bpm",
                                 juce::String (u8"设置工程速度（BPM）。"),
                                 WithRequired (Schema (props), { "bpm" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     bool clamped = false;
                                     const double bpm = ClampReport (GetDouble (args, "bpm", 120.0),
                                                                     20.0, 999.0, clamped);
                                     const double before = model.GetBpm();
                                     model.SetBpm (bpm);

                                     auto out = Ok();
                                     Set (out, "before", Num (before));
                                     Set (out, "bpm", Num (model.GetBpm()));
                                     AddClampHint (out, clamped, "bpm",
                                                   GetDouble (args, "bpm", 120.0), bpm);
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "numerator", IntProp (juce::String (u8"拍号分子（1..16）"), 1, 16));
        {
            auto den = Prop ("integer", juce::String (u8"拍号分母：2 / 4 / 8 / 16"));
            auto allowed = Arr();
            for (const int d : { 2, 4, 8, 16 })
                Push (allowed, d);
            Set (den, "enum", allowed);
            Set (props, "denominator", den);
        }

        registry.Add (WriteTool ("project_set_time_signature",
                                 juce::String (u8"设置拍号（分子 1..16；分母 2/4/8/16）。"),
                                 WithRequired (Schema (props), { "numerator", "denominator" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     bool clamped = false;
                                     const int num = (int) ClampReport (
                                         (double) GetInt (args, "numerator", 4), 1.0, 16.0, clamped);
                                     const int den = GetInt (args, "denominator", 4);
                                     if (den != 2 && den != 4 && den != 8 && den != 16)
                                         Fail ("invalid_argument",
                                               juce::String (u8"分母只能是 2 / 4 / 8 / 16，收到 ")
                                                   + juce::String (den) + juce::String (u8"。"));

                                     model.SetTimeSigNum (num);
                                     model.SetTimeSigDen (den);

                                     auto out = Ok();
                                     Set (out, "numerator", model.GetTimeSigNum());
                                     Set (out, "denominator", model.GetTimeSigDen());
                                     AddClampHint (out, clamped, "numerator",
                                                   (double) GetInt (args, "numerator", 4), num);
                                     return out;
                                 }));
    }

    //--------------------------------------------------------------------------
    // 轨道
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        {
            auto type = Prop ("string", juce::String (u8"audio = 音频轨；instrument = 乐器轨（可写 MIDI）"));
            auto allowed = Arr();
            for (const auto* t : { "audio", "instrument" })
                Push (allowed, t);
            Set (type, "enum", allowed);
            Set (props, "type", type);
        }
        Set (props, "name", Prop ("string", juce::String (u8"轨道名（可省略，默认按类型给）")));

        registry.Add (WriteTool ("project_add_track",
                                 juce::String (u8"新建一条轨道，返回新轨道 id。"
                                                 u8"（组轨道/自动化轨道暂不支持，后续版本加。）"),
                                 WithRequired (Schema (props), { "type" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const auto type_name = GetString (args, "type").trim().toLowerCase();

                                     TrackType type;
                                     if (type_name == "audio")
                                         type = TrackType::kAudio;
                                     else if (type_name == "instrument")
                                         type = TrackType::kInstrument;
                                     else
                                         Fail ("invalid_argument",
                                               juce::String (u8"type 只能是 audio 或 instrument，收到「")
                                                   + type_name + juce::String (u8"」。"));

                                     const int track_id = model.AddTrack (type);
                                     if (track_id <= 0)
                                         Fail ("internal", juce::String (u8"新建轨道失败（模型拒绝）。"));

                                     const auto name = GetString (args, "name").trim();
                                     if (name.isNotEmpty())
                                         model.SetTrackName (track_id, name);

                                     auto out = Ok();
                                     Set (out, "track_id", track_id);
                                     Set (out, "type", type_name);
                                     Set (out, "name", name.isNotEmpty()
                                                           ? name
                                                           : model.GetTrack (track_id)
                                                                 .getProperty ("name").toString());
                                     Set (out, "hint",
                                          juce::String (u8"新轨已建好。要在它上面写音符，"
                                                          u8"先用 clip_add_midi 加一个 MIDI 片段。"));
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"轨道 id"), 1, 1 << 30));
        Set (props, "name", Prop ("string", juce::String (u8"新名字")));

        registry.Add (WriteTool ("project_rename_track",
                                 juce::String (u8"给轨道改名。"),
                                 WithRequired (Schema (props), { "track_id", "name" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int track_id = GetInt (args, "track_id", 0);
                                     RequireTrack (model, track_id, "project_rename_track");

                                     const auto name = GetString (args, "name").trim();
                                     if (name.isEmpty())
                                         Fail ("invalid_argument", juce::String (u8"name 不能是空串。"));

                                     const auto before = model.GetTrack (track_id)
                                                             .getProperty ("name").toString();
                                     model.SetTrackName (track_id, name);

                                     auto out = Ok();
                                     Set (out, "track_id", track_id);
                                     Set (out, "before", before);
                                     Set (out, "name", name);
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"轨道 id"), 1, 1 << 30));
        Set (props, "confirm", Prop ("boolean", juce::String (u8"必须显式传 true —— 删除不可轻率")));

        registry.Add (WriteTool ("project_remove_track",
                                 juce::String (u8"删除一条轨道（含它的片段）。**必须传 confirm: true**。"
                                                 u8"删完仍可 Ctrl+Z 撤回。"),
                                 WithRequired (Schema (props), { "track_id", "confirm" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int track_id = GetInt (args, "track_id", 0);
                                     const auto track = RequireTrack (model, track_id,
                                                                      "project_remove_track");

                                     if (! GetBool (args, "confirm", false))
                                         Fail ("confirm_required",
                                               juce::String (u8"删除轨道需要显式确认："
                                                               u8"传 \"confirm\": true。当前什么都没做。"));

                                     const auto name = track.getProperty ("name").toString();
                                     const auto clips = model.GetClipsTree (track_id);
                                     const int clip_count = clips.isValid() ? clips.getNumChildren() : 0;

                                     model.RemoveTrack (track_id);

                                     auto out = Ok();
                                     Set (out, "removed_track_id", track_id);
                                     Set (out, "name", name);
                                     Set (out, "removed_clips", clip_count);
                                     Set (out, "hint", juce::String (u8"已删除（Ctrl+Z 可撤回）。"));
                                     return out;
                                 },
                                 true));
    }

    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"轨道 id"), 1, 1 << 30));
        Set (props, "db", NumProp (juce::String (u8"音量（dB，-60 = 静音，上限 +24）"), -60.0, 24.0));

        registry.Add (WriteTool ("project_set_track_volume",
                                 juce::String (u8"设置轨道音量。**用 dB**（不是 0..1）："
                                                 u8"-60 = 静音，0 = 原始电平，+24 = 最大提升。"
                                                 u8"这会同步到该轨的推子节点。"),
                                 WithRequired (Schema (props), { "track_id", "db" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int track_id = GetInt (args, "track_id", 0);
                                     const auto track = RequireTrack (model, track_id,
                                                                      "project_set_track_volume");

                                     bool clamped = false;
                                     const double db = ClampReport (GetDouble (args, "db", 0.0),
                                                                    -60.0,
                                                                    ProjectModel::kMaxTrackVolumeDb,
                                                                    clamped);
                                     const double gain = db <= -60.0
                                                             ? 0.0
                                                             : juce::Decibels::decibelsToGain (db, -60.0);
                                     const double before = (double) track.getProperty ("volume", 1.0);

                                     model.SetTrackVolume (track_id, gain);

                                     auto out = Ok();
                                     Set (out, "track_id", track_id);
                                     Set (out, "before_db", DbText (before));
                                     Set (out, "db", juce::String (db, 2));
                                     Set (out, "gain", Num (gain));
                                     AddClampHint (out, clamped, "db",
                                                   GetDouble (args, "db", 0.0), db);
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"轨道 id"), 1, 1 << 30));
        Set (props, "pan", NumProp (juce::String (u8"声像：-1 = 全左，0 = 居中，+1 = 全右"), -1.0, 1.0));

        registry.Add (WriteTool ("project_set_track_pan",
                                 juce::String (u8"设置轨道声像（-1 左 .. +1 右）。"),
                                 WithRequired (Schema (props), { "track_id", "pan" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int track_id = GetInt (args, "track_id", 0);
                                     RequireTrack (model, track_id, "project_set_track_pan");

                                     bool clamped = false;
                                     const double pan = ClampReport (GetDouble (args, "pan", 0.0),
                                                                     -1.0, 1.0, clamped);
                                     model.SetTrackPan (track_id, pan);

                                     auto out = Ok();
                                     Set (out, "track_id", track_id);
                                     Set (out, "pan", Num (pan));
                                     AddClampHint (out, clamped, "pan",
                                                   GetDouble (args, "pan", 0.0), pan);
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"轨道 id"), 1, 1 << 30));
        {
            auto flag = Prop ("string", juce::String (u8"要改的标志：mute（静音）/ solo（独奏）"
                                                            u8" / armed（录音预备）"));
            auto allowed = Arr();
            for (const auto* f : { "mute", "solo", "armed" })
                Push (allowed, f);
            Set (flag, "enum", allowed);
            Set (props, "flag", flag);
        }
        Set (props, "value", Prop ("boolean", juce::String (u8"true = 打开，false = 关闭")));

        registry.Add (WriteTool ("project_set_track_flag",
                                 juce::String (u8"开关轨道的静音 / 独奏 / 录音预备。"
                                                 u8"（录音前要先 armed，否则录音按钮是灰的。）"),
                                 WithRequired (Schema (props), { "track_id", "flag", "value" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int track_id = GetInt (args, "track_id", 0);
                                     RequireTrack (model, track_id, "project_set_track_flag");

                                     const auto flag = GetString (args, "flag").trim().toLowerCase();
                                     const bool value = GetBool (args, "value", false);

                                     if (flag == "mute")
                                         model.SetTrackMuted (track_id, value);
                                     else if (flag == "solo")
                                         model.SetTrackSoloed (track_id, value);
                                     else if (flag == "armed")
                                         model.SetTrackArmed (track_id, value);
                                     else
                                         Fail ("invalid_argument",
                                               juce::String (u8"flag 只能是 mute / solo / armed，收到「")
                                                   + flag + juce::String (u8"」。"));

                                     auto out = Ok();
                                     Set (out, "track_id", track_id);
                                     Set (out, "flag", flag);
                                     Set (out, "value", value);
                                     return out;
                                 }));
    }

    //--------------------------------------------------------------------------
    // 片段
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"乐器轨 id（MIDI 片段只能放在乐器轨上）"),
                                         1, 1 << 30));
        Set (props, "start_beat", NumProp (juce::String (u8"起点（拍）"), 0.0, 100000.0));
        Set (props, "length_beats", NumProp (juce::String (u8"长度（拍）"), 0.25, 10000.0));

        registry.Add (WriteTool ("clip_add_midi",
                                 juce::String (u8"在乐器轨上加一个空 MIDI 片段，返回新片段 id。"
                                                 u8"之后用 notes_add_many / note_add 往里写音符。"),
                                 WithRequired (Schema (props), { "track_id", "start_beat", "length_beats" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int track_id = GetInt (args, "track_id", 0);
                                     const auto track = RequireTrack (model, track_id, "clip_add_midi");

                                     const int type = (int) track.getProperty ("type", 0);
                                     if ((TrackType) type != TrackType::kInstrument)
                                         Fail ("wrong_track_type",
                                               juce::String (u8"轨道 ") + juce::String (track_id)
                                                   + juce::String (u8" 是 ")
                                                   + TrackTypeName (type)
                                                   + juce::String (u8" 轨；MIDI 片段只能放在 instrument 轨上。"));

                                     bool clamped = false;
                                     const double start = ClampReport (GetDouble (args, "start_beat", 0.0),
                                                                       0.0, 100000.0, clamped);
                                     const double length = juce::jmax (0.25,
                                                                       GetDouble (args, "length_beats", 4.0));

                                     const int clip_id = model.AddMIDIClip (track_id, start, length);
                                     if (clip_id <= 0)
                                         Fail ("internal", juce::String (u8"新建 MIDI 片段失败。"));

                                     auto out = Ok();
                                     Set (out, "clip_id", clip_id);
                                     Set (out, "track_id", track_id);
                                     Set (out, "start_beat", Num (start));
                                     Set (out, "length_beats", Num (length));
                                     AddClampHint (out, clamped, "start_beat",
                                                   GetDouble (args, "start_beat", 0.0), start);
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "clip_id", IntProp (juce::String (u8"片段 id"), 1, 1 << 30));
        Set (props, "start_beat", NumProp (juce::String (u8"新的起点（拍）"), 0.0, 100000.0));

        registry.Add (WriteTool ("clip_move",
                                 juce::String (u8"把片段移到新的起点拍位。"),
                                 WithRequired (Schema (props), { "clip_id", "start_beat" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int clip_id = GetInt (args, "clip_id", 0);
                                     const auto clip = RequireClip (model, clip_id, "clip_move");

                                     bool clamped = false;
                                     const double start = ClampReport (GetDouble (args, "start_beat", 0.0),
                                                                       0.0, 100000.0, clamped);
                                     const double before = (double) clip.getProperty ("startBeat", 0.0);
                                     model.SetClipStartBeat (clip_id, start);

                                     auto out = Ok();
                                     Set (out, "clip_id", clip_id);
                                     Set (out, "before", Num (before));
                                     Set (out, "start_beat", Num (start));
                                     AddClampHint (out, clamped, "start_beat",
                                                   GetDouble (args, "start_beat", 0.0), start);
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "clip_id", IntProp (juce::String (u8"片段 id"), 1, 1 << 30));
        Set (props, "length_beats", NumProp (juce::String (u8"新长度（拍，最小 0.25）"), 0.25, 10000.0));

        registry.Add (WriteTool ("clip_resize",
                                 juce::String (u8"改片段长度（拍）。MIDI 片段拉长后，之后的空位就是静音。"),
                                 WithRequired (Schema (props), { "clip_id", "length_beats" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int clip_id = GetInt (args, "clip_id", 0);
                                     const auto clip = RequireClip (model, clip_id, "clip_resize");

                                     bool clamped = false;
                                     const double length = ClampReport (
                                         GetDouble (args, "length_beats", 4.0), 0.25, 10000.0, clamped);
                                     const double before = (double) clip.getProperty ("lengthBeats", 0.0);
                                     model.SetClipLengthBeats (clip_id, length);

                                     auto out = Ok();
                                     Set (out, "clip_id", clip_id);
                                     Set (out, "before", Num (before));
                                     Set (out, "length_beats", Num (length));
                                     AddClampHint (out, clamped, "length_beats",
                                                   GetDouble (args, "length_beats", 4.0), length);
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "clip_id", IntProp (juce::String (u8"片段 id"), 1, 1 << 30));
        Set (props, "confirm", Prop ("boolean", juce::String (u8"必须显式传 true")));

        registry.Add (WriteTool ("clip_delete",
                                 juce::String (u8"删除一个片段（含里面的音符）。**必须传 confirm: true**；"
                                                 u8"删完可 Ctrl+Z 撤回。"),
                                 WithRequired (Schema (props), { "clip_id", "confirm" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int clip_id = GetInt (args, "clip_id", 0);
                                     RequireClip (model, clip_id, "clip_delete");

                                     if (! GetBool (args, "confirm", false))
                                         Fail ("confirm_required",
                                               juce::String (u8"删除片段需要显式确认："
                                                               u8"传 \"confirm\": true。当前什么都没做。"));

                                     const auto kind = ClipKindName (model, clip_id);
                                     const int notes = model.GetNumNotes (clip_id);
                                     model.RemoveClip (clip_id);

                                     auto out = Ok();
                                     Set (out, "removed_clip_id", clip_id);
                                     Set (out, "kind", kind);
                                     Set (out, "removed_notes", notes);
                                     return out;
                                 },
                                 true));
    }

    //--------------------------------------------------------------------------
    // 音符
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "clip_id", IntProp (juce::String (u8"MIDI 片段 id"), 1, 1 << 30));
        Set (props, "pitch", IntProp (juce::String (u8"音高（MIDI 0..127，60 = 中央 C）"), 0, 127));
        Set (props, "start_beat", NumProp (juce::String (u8"起点（**相对片段起点**，拍）"), 0.0, 10000.0));
        Set (props, "length_beats", NumProp (juce::String (u8"长度（拍，最小 1/64）"), 0.015625, 1000.0));
        Set (props, "velocity", NumProp (juce::String (u8"力度 0..1（默认 0.8）"), 0.0, 1.0));
        Set (props, "expression", NumProp (juce::String (u8"表情 0..1（默认 1.0 = 不衰减）"), 0.0, 1.0));
        Set (props, "pan", NumProp (juce::String (u8"声像 -1..1（默认 0）"), -1.0, 1.0));

        registry.Add (WriteTool ("note_add",
                                 juce::String (u8"往 MIDI 片段里加一个音符，返回 note_id。"
                                                 u8"start_beat 是**相对片段起点**的拍位。"),
                                 WithRequired (Schema (props), { "clip_id", "pitch",
                                                                "start_beat", "length_beats" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int clip_id = GetInt (args, "clip_id", 0);
                                     RequireMidiClip (model, clip_id, "note_add");

                                     auto spec = ParseNoteSpec (args);
                                     const int note_id = WriteNote (model, clip_id, spec);
                                     if (note_id <= 0)
                                         Fail ("internal", juce::String (u8"加音符失败（模型拒绝）。"));

                                     auto out = Ok();
                                     Set (out, "note_id", note_id);
                                     Set (out, "clip_id", clip_id);
                                     Set (out, "pitch", SanitisePitch (spec.pitch));
                                     Set (out, "start_beat", Num (juce::jmax (0.0, spec.start_beat)));
                                     Set (out, "length_beats",
                                          Num (juce::jmax (0.015625, spec.length_beats)));
                                     if (SanitisePitch (spec.pitch) != spec.pitch)
                                         Set (out, "hint",
                                              juce::String (u8"音高超出 0..127，已夹到 ")
                                                  + juce::String (SanitisePitch (spec.pitch)));
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "clip_id", IntProp (juce::String (u8"MIDI 片段 id"), 1, 1 << 30));
        Set (props, "note_id", IntProp (juce::String (u8"音符 id（用 project_list_notes 查）"), 1, 1 << 30));
        Set (props, "pitch", IntProp (juce::String (u8"新音高 0..127（省略 = 不改）"), 0, 127));
        Set (props, "start_beat", NumProp (juce::String (u8"新起点（相对片段，拍）"), 0.0, 10000.0));
        Set (props, "length_beats", NumProp (juce::String (u8"新长度（拍）"), 0.015625, 1000.0));
        Set (props, "velocity", NumProp (juce::String (u8"新力度 0..1"), 0.0, 1.0));
        Set (props, "expression", NumProp (juce::String (u8"新表情 0..1"), 0.0, 1.0));
        Set (props, "pan", NumProp (juce::String (u8"新声像 -1..1"), -1.0, 1.0));

        registry.Add (WriteTool ("note_update",
                                 juce::String (u8"改一个音符：只改你传了的字段（其余保持不变）。"),
                                 WithRequired (Schema (props), { "clip_id", "note_id" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int clip_id = GetInt (args, "clip_id", 0);
                                     const int note_id = GetInt (args, "note_id", 0);
                                     RequireMidiClip (model, clip_id, "note_update");

                                     const auto note = model.GetNote (note_id);
                                     if (! note.isValid())
                                         Fail ("note_not_found",
                                               juce::String (u8"音符 ") + juce::String (note_id)
                                                   + juce::String (u8" 不存在；用 project_list_notes 查。"));

                                     int changed = 0;
                                     auto out = Ok();
                                     Set (out, "clip_id", clip_id);
                                     Set (out, "note_id", note_id);

                                     if (Has (args, "pitch"))
                                     {
                                         model.SetNotePitch (clip_id, note_id, SanitisePitch (
                                             GetInt (args, "pitch", 60)));
                                         ++changed;
                                     }
                                     if (Has (args, "start_beat"))
                                     {
                                         model.SetNoteStartBeat (clip_id, note_id,
                                                                 juce::jmax (0.0, GetDouble (args, "start_beat", 0.0)));
                                         ++changed;
                                     }
                                     if (Has (args, "length_beats"))
                                     {
                                         model.SetNoteLengthBeats (clip_id, note_id,
                                                                   juce::jmax (0.015625,
                                                                               GetDouble (args, "length_beats", 1.0)));
                                         ++changed;
                                     }
                                     if (Has (args, "velocity"))
                                     {
                                         model.SetNoteVelocity (clip_id, note_id,
                                                                juce::jlimit (0.0, 1.0,
                                                                              GetDouble (args, "velocity", 0.8)));
                                         ++changed;
                                     }
                                     if (Has (args, "expression"))
                                     {
                                         model.SetNoteExpression (clip_id, note_id,
                                                                  juce::jlimit (0.0, 1.0,
                                                                                GetDouble (args, "expression", 1.0)));
                                         ++changed;
                                     }
                                     if (Has (args, "pan"))
                                     {
                                         model.SetNotePan (clip_id, note_id,
                                                           juce::jlimit (-1.0, 1.0,
                                                                         GetDouble (args, "pan", 0.0)));
                                         ++changed;
                                     }

                                     if (changed == 0)
                                         Fail ("invalid_argument",
                                               juce::String (u8"没有要改的字段：至少传 pitch / start_beat / "
                                                               u8"length_beats / velocity / expression / pan 之一。"));

                                     Set (out, "changed_fields", changed);
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "clip_id", IntProp (juce::String (u8"MIDI 片段 id"), 1, 1 << 30));
        Set (props, "note_id", IntProp (juce::String (u8"音符 id"), 1, 1 << 30));

        registry.Add (WriteTool ("note_delete",
                                 juce::String (u8"删一个音符（可 Ctrl+Z 撤回）。"),
                                 WithRequired (Schema (props), { "clip_id", "note_id" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int clip_id = GetInt (args, "clip_id", 0);
                                     const int note_id = GetInt (args, "note_id", 0);
                                     RequireMidiClip (model, clip_id, "note_delete");

                                     if (! model.GetNote (note_id).isValid())
                                         Fail ("note_not_found",
                                               juce::String (u8"音符 ") + juce::String (note_id)
                                                   + juce::String (u8" 不存在。"));

                                     model.RemoveNote (clip_id, note_id);

                                     auto out = Ok();
                                     Set (out, "removed_note_id", note_id);
                                     return out;
                                 },
                                 true));
    }

    {
        auto props = Obj();
        Set (props, "clip_id", IntProp (juce::String (u8"MIDI 片段 id"), 1, 1 << 30));
        {
            auto note_schema = Obj();
            Set (note_schema, "type", "object");
            auto note_props = Obj();
            Set (note_props, "pitch", IntProp (juce::String (u8"音高 0..127"), 0, 127));
            Set (note_props, "start_beat", NumProp (juce::String (u8"起点（相对片段，拍）"),
                                                   0.0, 10000.0));
            Set (note_props, "length_beats", NumProp (juce::String (u8"长度（拍）"),
                                                     0.015625, 1000.0));
            Set (note_props, "velocity", NumProp (juce::String (u8"力度 0..1"), 0.0, 1.0));
            Set (note_props, "expression", NumProp (juce::String (u8"表情 0..1"), 0.0, 1.0));
            Set (note_props, "pan", NumProp (juce::String (u8"声像 -1..1"), -1.0, 1.0));
            Set (note_schema, "properties", note_props);
            Set (note_schema, "required", Required ({ "pitch", "start_beat", "length_beats" }));
            Set (note_schema, "additionalProperties", true);

            auto notes_array = Obj();
            Set (notes_array, "type", "array");
            Set (notes_array, "description",
                 juce::String (u8"音符数组。一次最多 4096 个。"));
            Set (notes_array, "items", note_schema);
            Set (notes_array, "minItems", 1);
            Set (notes_array, "maxItems", 4096);
            Set (props, "notes", notes_array);
        }

        registry.Add (WriteTool ("notes_add_many",
                                 juce::String (u8"**批量**加音符（AI 写旋律/和弦就用这个，别循环调 note_add）。"
                                                 u8"一次调用 = 一个 undo 步，且只重建一次播放快照 —— "
                                                 u8"不会像逐个添加那样把正在播的声音掐断。"),
                                 WithRequired (Schema (props), { "clip_id", "notes" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int clip_id = GetInt (args, "clip_id", 0);
                                     RequireMidiClip (model, clip_id, "notes_add_many");

                                     const auto notes = Get (args, "notes");
                                     if (! notes.isArray() || notes.getArray() == nullptr)
                                         Fail ("invalid_argument",
                                               juce::String (u8"notes 必须是数组。"));

                                     const int count = notes.getArray()->size();
                                     if (count <= 0)
                                         Fail ("invalid_argument", juce::String (u8"notes 是空数组。"));
                                     if (count > 4096)
                                         Fail ("too_many_notes",
                                               juce::String (u8"一次最多 4096 个音符（收到 ")
                                                   + juce::String (count)
                                                   + juce::String (u8"）；请分批调用。"));

                                     // ★ 批量期间挂起引擎的增量重建，末尾只重建一次。
                                     EngineRebuildGuard guard (session.GetEngine());

                                     auto added = Arr();
                                     int failed = 0;
                                     for (int i = 0; i < count; ++i)
                                     {
                                         const auto spec = ParseNoteSpec (notes[i]);
                                         const int note_id = WriteNote (model, clip_id, spec);
                                         if (note_id <= 0)
                                         {
                                             ++failed;
                                             continue;
                                         }
                                         if (added.getArray()->size() < 8)   // 只回前几个 id，别把结果撑爆
                                         {
                                             auto row = Obj();
                                             Set (row, "note_id", note_id);
                                             Set (row, "pitch", SanitisePitch (spec.pitch));
                                             Set (row, "start_beat", Num (spec.start_beat));
                                             Push (added, row);
                                         }
                                     }

                                     guard.Finish();

                                     if (failed > 0 && failed == count)
                                         Fail ("internal",
                                               juce::String (u8"全部 ")
                                                   + juce::String (count)
                                                   + juce::String (u8" 个音符都没写进去（模型拒绝）。"));

                                     auto out = Ok();
                                     Set (out, "clip_id", clip_id);
                                     Set (out, "added", count - failed);
                                     Set (out, "failed", failed);
                                     Set (out, "first_notes", added);
                                     Set (out, "num_notes_in_clip", model.GetNumNotes (clip_id));
                                     Set (out, "hint",
                                          juce::String (u8"写完后建议用 project_list_notes 复核一遍"
                                                          u8"（重点是音高与拍位）。"));
                                     return out;
                                 }));
    }

    //--------------------------------------------------------------------------
    // 节点参数
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"轨道 id"), 1, 1 << 30));
        Set (props, "node_id", IntProp (juce::String (u8"节点 id（mix_get_graph 查）"), 1, 1 << 30));
        Set (props, "param_index", IntProp (juce::String (u8"参数下标（从 0 开始）"), 0, 255));
        Set (props, "value", Prop ("number", juce::String (u8"目标值（**物理值**，不是 0..1；量程见 mix_get_param）")));

        registry.Add (WriteTool ("mix_set_param",
                                 juce::String (u8"设置节点参数（物理值）。对推子节点会自动同步轨道音量/声像。"
                                                 u8"越界会被夹到量程内，并在 hint 里说明。"),
                                 WithRequired (Schema (props), { "track_id", "node_id",
                                                                "param_index", "value" }),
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

                                     RequireTrack (model, track_id, "mix_set_param");

                                     if (model.GetTrackGraph (track_id) == nullptr)
                                         Fail ("graph_not_found",
                                               juce::String (u8"轨道 ") + juce::String (track_id)
                                                   + juce::String (u8" 还没有节点图。"));

                                     // 已经确认存在 → 取非 const 版本来写参数
                                     auto& graph_ref = model.GetOrCreateTrackGraph (track_id);
                                     auto* graph = &graph_ref;

                                     auto* node = graph->GetNode ((MixNodeID) node_id);
                                     if (node == nullptr)
                                         Fail ("node_not_found",
                                               juce::String (u8"节点 ") + juce::String (node_id)
                                                   + juce::String (u8" 不在轨道 ")
                                                   + juce::String (track_id)
                                                   + juce::String (u8" 的图里；用 mix_get_graph 查。"));

                                     const auto defs = GetNodeParamDefs (node->type);
                                     if (index >= (int) defs.size())
                                         Fail ("param_out_of_range",
                                               juce::String (u8"节点 ") + juce::String (node_id)
                                                   + juce::String (u8"（") + MixNodeTypeName (node->type)
                                                   + juce::String (u8"）只有 ")
                                                   + juce::String ((int) defs.size())
                                                   + juce::String (u8" 个参数。"));

                                     const auto& def = defs[(size_t) index];
                                     bool clamped = false;
                                     const double before = graph->GetNodeParamValue (node->id, index);
                                     const double value = ClampReport (GetDouble (args, "value",
                                                                                 def.default_value),
                                                                       def.min_value, def.max_value,
                                                                       clamped);

                                     graph->SetNodeParamValue (node->id, index, value);

                                     // 推子：参数同时是"轨道音量/声像"的唯一真相（第 38 轮）。
                                     if (graph->FindFaderNode() == node->id)
                                     {
                                         if (index == 0)
                                         {
                                             const double linear =
                                                 value <= -60.0
                                                     ? 0.0
                                                     : juce::Decibels::decibelsToGain (value, -60.0);
                                             model.SetTrackVolume (
                                                 track_id,
                                                 juce::jlimit (0.0, ProjectModel::kMaxTrackVolumeGain,
                                                               linear));
                                         }
                                         else if (index == 1)
                                         {
                                             model.SetTrackPan (track_id,
                                                                juce::jlimit (-1.0, 1.0, value));
                                         }
                                     }

                                     // 立刻推到 DSP（否则要等下一次重建才听得到）。
                                     if (auto* engine = session.GetEngine())
                                         engine->GetMixEngine().SetNodeParamFast ((MixNodeID) node_id,
                                                                                  index, value);

                                     auto out = Ok();
                                     Set (out, "track_id", track_id);
                                     Set (out, "node_id", node_id);
                                     Set (out, "param_index", index);
                                     Set (out, "name", def.name);
                                     Set (out, "before", Num (before));
                                     Set (out, "value", Num (value));
                                     if (def.unit.isNotEmpty())
                                         Set (out, "unit", def.unit);
                                     AddClampHint (out, clamped, def.name,
                                                   GetDouble (args, "value", value), value);
                                     return out;
                                 }));
    }

    //--------------------------------------------------------------------------
    // 自动化（第 63 轮 P3）
    //--------------------------------------------------------------------------
    registry.Add (WriteTool ("automation_add_track",
                             juce::String (u8"新建一条自动化轨道（自动化片段都放在这种轨道上），"
                                             u8"返回 automation_track_id。"),
                             Schema (Obj()),
                             [] (McpSession& session, const juce::var&)
                             {
                                 auto& model = session.GetModel();
                                 const int track_id = model.AddAutomationTrack();
                                 if (track_id <= 0)
                                     Fail ("internal", juce::String (u8"新建自动化轨道失败。"));

                                 auto out = Ok();
                                 Set (out, "automation_track_id", track_id);
                                 Set (out, "hint",
                                      juce::String (u8"接着用 automation_create 往这条轨上建曲线，"
                                                      u8"target 形如 track:3:volume。"));
                                 return out;
                             }));

    {
        auto props = Obj();
        Set (props, "target", Prop ("string",
                                    juce::String (u8"自动化目标串：track:<轨道id>:volume / "
                                                    u8"track:<轨道id>:pan / node:<节点id>:<参数下标>")));
        Set (props, "start_beat", NumProp (juce::String (u8"曲线起点（拍）"), 0.0, 100000.0));
        Set (props, "length_beats", NumProp (juce::String (u8"曲线长度（拍）"), 0.25, 100000.0));
        Set (props, "automation_track_id",
             IntProp (juce::String (u8"放到哪条自动化轨上（省略 = 自动新建一条）"), 1, 1 << 30));
        {
            auto curve = Prop ("integer", juce::String (u8"插值方式：0 = Step（阶跃），1 = Linear（线性）"));
            auto allowed = Arr();
            for (const int c : { 0, 1 })
                Push (allowed, c);
            Set (curve, "enum", allowed);
            Set (props, "curve_mode", curve);
        }
        {
            auto point_schema = Obj();
            Set (point_schema, "type", "object");
            auto point_props = Obj();
            Set (point_props, "beat", NumProp (juce::String (u8"拍位（**相对曲线起点**）"),
                                               0.0, 100000.0));
            Set (point_props, "value", NumProp (juce::String (u8"值（0..1 归一化）"), 0.0, 1.0));
            Set (point_schema, "properties", point_props);
            Set (point_schema, "required", Required ({ "beat", "value" }));
            Set (point_schema, "additionalProperties", true);

            auto points = Obj();
            Set (points, "type", "array");
            Set (points, "description", juce::String (u8"初始关键点（可省略）。"));
            Set (points, "items", point_schema);
            Set (props, "points", points);
        }

        registry.Add (WriteTool (
            "automation_create",
            juce::String (u8"新建一条自动化曲线（片段），可选地写入初始关键点。"
                            u8"值是 **0..1 归一化**（音量 0.8 ≈ -1.9 dB；具体映射由宿主的自动化层决定）——"
                            u8"不要直接传 dB。"),
            WithRequired (Schema (props), { "target", "start_beat", "length_beats" }),
            [] (McpSession& session, const juce::var& args)
            {
                auto& model = session.GetModel();

                const auto target = GetString (args, "target").trim();
                if (target.isEmpty())
                    Fail ("invalid_argument", juce::String (u8"target 不能是空串。"));

                int automation_track = GetInt (args, "automation_track_id", 0);
                if (automation_track > 0)
                {
                    const auto track = model.GetTrack (automation_track);
                    if (! track.isValid())
                        Fail ("track_not_found",
                              juce::String (u8"自动化轨道 ") + juce::String (automation_track)
                                  + juce::String (u8" 不存在。"));

                    if ((TrackType) (int) track.getProperty ("type", 0) != TrackType::kAutomation)
                        Fail ("wrong_track_type",
                              juce::String (u8"轨道 ") + juce::String (automation_track)
                                  + juce::String (u8" 不是自动化轨道；先用 automation_add_track 建一条。"));
                }
                else
                {
                    automation_track = model.AddAutomationTrack();
                    if (automation_track <= 0)
                        Fail ("internal", juce::String (u8"新建自动化轨道失败。"));
                }

                const double start = juce::jmax (0.0, GetDouble (args, "start_beat", 0.0));
                const double length = juce::jmax (0.25, GetDouble (args, "length_beats", 4.0));

                const int clip_id = model.AddAutomationClip (automation_track, start, length);
                if (clip_id <= 0)
                    Fail ("internal", juce::String (u8"新建自动化片段失败。"));

                model.SetAutomationTarget (clip_id, target);
                model.SetAutomationCurveMode (clip_id, juce::jlimit (0, 1,
                                                                     GetInt (args, "curve_mode", 1)));

                int added_points = 0;
                const auto points = Get (args, "points");
                if (points.isArray() && points.getArray() != nullptr)
                {
                    for (int i = 0; i < points.getArray()->size(); ++i)
                    {
                        const auto point = points[i];
                        const double beat = juce::jlimit (0.0, length,
                                                          GetDouble (point, "beat", 0.0));
                        const double value = juce::jlimit (0.0, 1.0,
                                                           GetDouble (point, "value", 0.0));
                        if (model.AddAutomationPoint (clip_id, beat, value) > 0)
                            ++added_points;
                    }
                }

                auto out = Ok();
                Set (out, "clip_id", clip_id);
                Set (out, "automation_track_id", automation_track);
                Set (out, "target", target);
                Set (out, "start_beat", Num (start));
                Set (out, "length_beats", Num (length));
                Set (out, "num_points", added_points);
                return out;
            }));
    }

    {
        auto props = Obj();
        Set (props, "clip_id", IntProp (juce::String (u8"自动化片段 id"), 1, 1 << 30));
        Set (props, "beat", NumProp (juce::String (u8"拍位（**相对片段起点**）"), 0.0, 100000.0));
        Set (props, "value", NumProp (juce::String (u8"值（0..1 归一化）"), 0.0, 1.0));

        registry.Add (WriteTool ("automation_add_point",
                                 juce::String (u8"往**已有**自动化片段里加一个关键点"
                                                 u8"（beat 相对片段起点，value 0..1）。"),
                                 WithRequired (Schema (props), { "clip_id", "beat", "value" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int clip_id = GetInt (args, "clip_id", 0);

                                     const auto clip = model.GetClip (clip_id);
                                     if (! clip.isValid())
                                         Fail ("clip_not_found",
                                               juce::String (u8"片段 ") + juce::String (clip_id)
                                                   + juce::String (u8" 不存在。"));
                                     if (! model.IsAutomationClip (clip_id))
                                         Fail ("not_automation_clip",
                                               juce::String (u8"片段 ") + juce::String (clip_id)
                                                   + juce::String (u8" 不是自动化片段（实际是 ")
                                                   + ClipKindName (model, clip_id)
                                                   + juce::String (u8"）。"));

                                     const double length = (double) clip.getProperty ("lengthBeats", 4.0);
                                     const double beat = juce::jlimit (0.0, juce::jmax (0.25, length),
                                                                       GetDouble (args, "beat", 0.0));
                                     const double value = juce::jlimit (0.0, 1.0,
                                                                        GetDouble (args, "value", 0.0));

                                     const int point_id = model.AddAutomationPoint (clip_id, beat, value);
                                     if (point_id <= 0)
                                         Fail ("internal", juce::String (u8"加关键点失败。"));

                                     auto out = Ok();
                                     Set (out, "point_id", point_id);
                                     Set (out, "clip_id", clip_id);
                                     Set (out, "beat", Num (beat));
                                     Set (out, "value", Num (value));
                                     Set (out, "num_points", model.GetNumAutomationPoints (clip_id));
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "target", Prop ("string",
                                    juce::String (u8"自动化目标串（与 automation_create 一致）")));
        Set (props, "beat", NumProp (juce::String (u8"**全局**拍位（不是相对片段）"), 0.0, 100000.0));
        Set (props, "value", NumProp (juce::String (u8"值（0..1 归一化）"), 0.0, 1.0));

        registry.Add (WriteTool ("automation_write_point",
                                 juce::String (u8"按目标串在**该拍所在的**曲线里写一个关键点。"
                                                 u8"只写已存在的曲线（不会凭空新建）；"
                                                 u8"拍位不在任何该目标曲线的范围内时返回失败。"),
                                 WithRequired (Schema (props), { "target", "beat", "value" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const auto target = GetString (args, "target").trim();
                                     if (target.isEmpty())
                                         Fail ("invalid_argument", juce::String (u8"target 不能是空串。"));

                                     const double beat = juce::jmax (0.0, GetDouble (args, "beat", 0.0));
                                     const double value = juce::jlimit (0.0, 1.0,
                                                                        GetDouble (args, "value", 0.0));

                                     if (! model.WriteAutomationPointAtBeat (target, beat, value))
                                         Fail ("no_curve_here",
                                               juce::String (u8"第 ") + juce::String (beat, 3)
                                                   + juce::String (u8" 拍上没有目标「") + target
                                                   + juce::String (u8"」的曲线。先用 automation_create 建一条，"
                                                                   u8"或用 project_list_automation 看现有曲线范围。"));

                                     auto out = Ok();
                                     Set (out, "target", target);
                                     Set (out, "beat", Num (beat));
                                     Set (out, "value", Num (value));
                                     return out;
                                 }));
    }

    {
        auto props = Obj();
        Set (props, "clip_id", IntProp (juce::String (u8"自动化片段 id"), 1, 1 << 30));
        {
            auto curve = Prop ("integer", juce::String (u8"0 = Step（阶跃），1 = Linear（线性）"));
            auto allowed = Arr();
            for (const int c : { 0, 1 })
                Push (allowed, c);
            Set (curve, "enum", allowed);
            Set (props, "curve_mode", curve);
        }

        registry.Add (WriteTool ("automation_set_curve",
                                 juce::String (u8"改自动化曲线的插值方式（阶跃 / 线性）。"),
                                 WithRequired (Schema (props), { "clip_id", "curve_mode" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int clip_id = GetInt (args, "clip_id", 0);
                                     if (! model.IsAutomationClip (clip_id))
                                         Fail ("not_automation_clip",
                                               juce::String (u8"片段 ") + juce::String (clip_id)
                                                   + juce::String (u8" 不是自动化片段。"));

                                     const int mode = juce::jlimit (0, 1, GetInt (args, "curve_mode", 1));
                                     const int before = model.GetAutomationCurveMode (clip_id);
                                     model.SetAutomationCurveMode (clip_id, mode);

                                     auto out = Ok();
                                     Set (out, "clip_id", clip_id);
                                     Set (out, "before", before);
                                     Set (out, "curve_mode", mode);
                                     return out;
                                 }));
    }

    //--------------------------------------------------------------------------
    // 走带（不 undoable：走带不是工程内容）
    //--------------------------------------------------------------------------
    registry.Add ({ "transport_play",
                    juce::String (u8"开始播放（整曲）。headless 模式下音频设备没开，"
                                    u8"听不到声音，只改状态；在界面里连着音频引擎时才有声。"),
                    Schema (Obj()), false, false,
                    [] (McpSession& session, const juce::var&)
                    {
                        auto& model = session.GetModel();
                        if (auto* engine = session.GetEngine())
                            engine->SetPlaying (true);
                        else
                            model.SetPlaying (true);

                        auto out = Ok();
                        Set (out, "is_playing", true);
                        Set (out, "playhead_beat", Num (model.GetPlayheadBeats()));
                        return out;
                    } });

    {
        auto props = Obj();
        Set (props, "return_to_start",
             Prop ("boolean", juce::String (u8"true = 停止并把播放头拉回 0（默认 false）")));

        registry.Add ({ "transport_stop",
                        juce::String (u8"停止播放。可选把播放头拉回起点。"),
                        Schema (props), false, false,
                        [] (McpSession& session, const juce::var& args)
                        {
                            auto& model = session.GetModel();
                            if (auto* engine = session.GetEngine())
                                engine->SetPlaying (false);
                            else
                                model.SetPlaying (false);

                            if (GetBool (args, "return_to_start", false))
                            {
                                model.SetPlayheadBeats (0.0);
                                if (auto* engine = session.GetEngine())
                                    engine->SetPlayheadBeats (0.0);
                            }

                            auto out = Ok();
                            Set (out, "is_playing", false);
                            Set (out, "playhead_beat", Num (model.GetPlayheadBeats()));
                            return out;
                        } });
    }

    {
        auto props = Obj();
        Set (props, "beat", NumProp (juce::String (u8"目标拍位（0 = 起点）"), 0.0, 1000000.0));

        registry.Add ({ "transport_seek",
                        juce::String (u8"把播放头移到指定拍位。"),
                        WithRequired (Schema (props), { "beat" }), false, false,
                        [] (McpSession& session, const juce::var& args)
                        {
                            auto& model = session.GetModel();
                            bool clamped = false;
                            const double beat = ClampReport (GetDouble (args, "beat", 0.0),
                                                             0.0, 1000000.0, clamped);
                            model.SetPlayheadBeats (beat);
                            if (auto* engine = session.GetEngine())
                                engine->SetPlayheadBeats (beat);

                            auto out = Ok();
                            Set (out, "playhead_beat", Num (beat));
                            AddClampHint (out, clamped, "beat",
                                          GetDouble (args, "beat", 0.0), beat);
                            return out;
                        } });
    }

    //--------------------------------------------------------------------------
    // 撤销 / 重做（给 AI 一个"我搞砸了"的出口）
    //--------------------------------------------------------------------------
    registry.Add ({ "project_undo",
                    juce::String (u8"撤销上一步（包括这次会话里 AI 自己的改动）。"),
                    Schema (Obj()), false, false,
                    [] (McpSession& session, const juce::var&)
                    {
                        auto& model = session.GetModel();
                        auto out = Ok();
                        Set (out, "could_undo", model.CanUndo());
                        if (model.CanUndo())
                            model.Undo();
                        Set (out, "can_undo_after", model.CanUndo());
                        Set (out, "can_redo_after", model.CanRedo());
                        return out;
                    } });

    registry.Add ({ "project_redo",
                    juce::String (u8"重做上一步撤销。"),
                    Schema (Obj()), false, false,
                    [] (McpSession& session, const juce::var&)
                    {
                        auto& model = session.GetModel();
                        auto out = Ok();
                        Set (out, "could_redo", model.CanRedo());
                        if (model.CanRedo())
                            model.Redo();
                        Set (out, "can_redo_after", model.CanRedo());
                        return out;
                    } });

    //--------------------------------------------------------------------------
    // 保存（不 undoable：存盘不进撤销栈）
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "path", Prop ("string",
                                  juce::String (u8"目标 .jhost 路径（省略 = 用会话打开的那个工程）")));

        registry.Add ({ "project_save",
                        juce::String (u8"把工程存成 .jhost 文件。**没给 path 且会话没打开工程时会失败**。"),
                        Schema (props), false, false,
                        [] (McpSession& session, const juce::var& args)
                        {
                            auto& model = session.GetModel();
                            juce::File target (GetString (args, "path").trim());
                            if (target == juce::File())
                                target = session.GetProjectPath();

                            if (target == juce::File())
                                Fail ("no_path",
                                      juce::String (u8"没有可写路径：要么传 path，"
                                                      u8"要么用 `--mcp <工程.jhost>` 打开一个工程。"));

                            if (target.getParentDirectory() != juce::File()
                                && ! target.getParentDirectory().isDirectory())
                                Fail ("no_such_directory",
                                      juce::String (u8"目录不存在：")
                                          + target.getParentDirectory().getFullPathName());

                            const auto error = model.SaveToFile (target);
                            if (error.isNotEmpty())
                                Fail ("save_failed", juce::String (u8"保存失败：") + error);

                            session.SetProjectPath (target);

                            auto out = Ok();
                            Set (out, "path", target.getFullPathName());
                            Set (out, "bytes", (int) target.getSize());
                            return out;
                        } });
    }
}

} // namespace august::mcp
