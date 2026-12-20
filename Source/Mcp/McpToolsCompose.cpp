#include "McpTools.h"

//==============================================================================
// 第 66 轮（用户："确保 AI 现在拥有独立作曲能力"）：
// **作曲编排工具**。
//
// 模型不缺"写一个音符"的能力（note_add / notes_add_many），缺的是**复用**：
// 一首 32 小节的歌如果每个段落都让模型把同一批音符重新输出一遍，
// 既浪费上下文又容易前后不一致。
//
// `clip_duplicate` 把一条 MIDI 片段（含全部音符/力度/声像/表情）复制 N 份，
// 按间距摆到后面 —— AI 只需写好 4~8 小节动机，就能拼出主歌/副歌/尾奏。
//
// ★ 只做 MIDI：音频片段复制涉及解码/源偏移，交给界面里的 Ctrl+C/V；
//   这里给明确错误，不让 AI 以为复制成功了。
//==============================================================================

#include "McpSession.h"

#include "Model/ProjectModel.h"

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

juce::var WithRequired (juce::var schema, std::initializer_list<const char*> names)
{
    auto arr = Arr();
    for (const auto* name : names)
        Push (arr, name);
    Set (schema, "required", arr);
    return schema;
}

// 片段属于哪条轨道（ProjectModel 没有反查 API，按 Clips 树扫一遍）。
int FindTrackForClip (ProjectModel& model, int clip_id)
{
    for (const auto& pair : GetAllClips (model))
        if (pair.second == clip_id)
            return pair.first;
    return -1;
}

double TreeDouble (const juce::ValueTree& tree, const juce::Identifier& id, double def)
{
    return tree.hasProperty (id) ? (double) tree.getProperty (id) : def;
}

int TreeInt (const juce::ValueTree& tree, const juce::Identifier& id, int def)
{
    return tree.hasProperty (id) ? (int) tree.getProperty (id) : def;
}

} // namespace

//==============================================================================
void RegisterComposeTools (McpToolRegistry& registry)
{
    auto props = Obj();
    Set (props, "clip_id", IntProp (juce::String (u8"要复制的 MIDI 片段 id（project_list_clips 查）。"),
                                    1, 1000000));
    Set (props, "count", IntProp (juce::String (u8"复制几份（默认 1，最多 64）。"), 1, 64));
    Set (props, "spacing_beats",
         NumProp (juce::String (u8"每份之间的起始间距（拍）。默认 = 源片段长度（首尾相接）。"),
                  0.25, 4096.0));
    Set (props, "start_beat",
         NumProp (juce::String (u8"第一份的起始拍（默认 = 源片段起点 + 间距，即紧跟在源后面）。"),
                  -4096.0, 1000000.0));

    registry.Add (WriteTool (
        "clip_duplicate",
        juce::String (u8"把一条 MIDI 片段（含全部音符、力度、声像、表情、expressionCc）复制 N 份，"
                        u8"按 spacing_beats 摆开。独立作曲的核心工具：写 4~8 小节动机 → 复制成"
                        u8"主歌/副歌段落，不用让模型把同一批音符重新输出一遍。"
                        u8"只支持 MIDI 片段；音频片段请用界面里的 Ctrl+C/V。"
                        u8"一次调用 = 一个 undo 步骤。"),
        WithRequired (Schema (props), { "clip_id" }),
        [] (McpSession& session, const juce::var& args) -> juce::var
        {
            auto& model = session.GetModel();

            const int clip_id = GetInt (args, "clip_id", 0);
            if (clip_id <= 0)
                Fail ("invalid_argument", juce::String (u8"必须给 clip_id。"));

            const auto source = model.GetClip (clip_id);
            if (! source.isValid())
                Fail ("clip_not_found",
                      juce::String (u8"片段 ") + juce::String (clip_id)
                          + juce::String (u8" 不存在。先用 project_list_clips 查。"));

            if (! model.IsMIDIClip (clip_id))
                Fail ("not_midi_clip",
                      juce::String (u8"clip_duplicate 只支持 MIDI 片段。音频/Pattern/自动化片段"
                                      u8"请在界面时间线里 Ctrl+C / Ctrl+V，或先建一条 MIDI 轨。"));

            const int track_id = FindTrackForClip (model, clip_id);
            if (track_id <= 0)
                Fail ("track_not_found",
                      juce::String (u8"找不到片段 ") + juce::String (clip_id)
                          + juce::String (u8" 所属的轨道。"));

            const double source_start = TreeDouble (source, juce::Identifier ("startBeat"), 0.0);
            const double source_length = juce::jmax (0.25,
                                                     TreeDouble (source,
                                                                 juce::Identifier ("lengthBeats"),
                                                                 1.0));
            const int source_cc = TreeInt (source, juce::Identifier ("expressionCc"), 11);

            const int count = juce::jlimit (1, 64, GetInt (args, "count", 1));
            const double spacing = juce::jmax (0.25,
                                               GetDouble (args, "spacing_beats", source_length));
            const double first_start = GetDouble (args, "start_beat", source_start + spacing);

            const auto notes = model.GetNotesTree (clip_id);
            const int source_notes = notes.getNumChildren();

            auto created = Arr();
            int copied_notes = 0;

            for (int copy = 0; copy < count; ++copy)
            {
                const double start_beat = first_start + spacing * copy;
                const int new_clip = model.AddMIDIClip (track_id, start_beat, source_length);
                if (new_clip <= 0)
                    Fail ("internal",
                          juce::String (u8"复制片段失败（AddMIDIClip 返回 -1），"
                                          u8"轨道 ") + juce::String (track_id)
                              + juce::String (u8" 可能不是乐器轨。"));

                if (source_cc != 11)
                    model.SetClipExpressionCc (new_clip, source_cc);

                for (int i = 0; i < source_notes; ++i)
                {
                    const auto note = notes.getChild (i);
                    const int pitch = TreeInt (note, juce::Identifier ("pitch"), 60);
                    const double note_start = TreeDouble (note,
                                                          juce::Identifier ("startBeat"), 0.0);
                    const double note_length = juce::jmax (
                        0.015625, TreeDouble (note, juce::Identifier ("lengthBeats"), 1.0));
                    const double velocity = juce::jlimit (
                        0.0, 1.0, TreeDouble (note, juce::Identifier ("velocity"), 0.8));

                    const int new_note = model.AddNote (new_clip, juce::jlimit (0, 127, pitch),
                                                        juce::jmax (0.0, note_start),
                                                        note_length, velocity);
                    if (new_note <= 0)
                        continue;

                    if (note.hasProperty (juce::Identifier ("pan")))
                        model.SetNotePan (new_clip, new_note,
                                          juce::jlimit (-1.0, 1.0,
                                                       TreeDouble (note,
                                                                   juce::Identifier ("pan"), 0.0)));
                    if (note.hasProperty (juce::Identifier ("expression")))
                        model.SetNoteExpression (new_clip, new_note,
                                                 juce::jlimit (0.0, 1.0,
                                                               TreeDouble (note,
                                                                           juce::Identifier ("expression"),
                                                                           1.0)));
                    ++copied_notes;
                }

                auto row = Obj();
                Set (row, "clip_id", new_clip);
                Set (row, "start_beat", Num (start_beat));
                Set (row, "length_beats", Num (source_length));
                Push (created, row);
            }

            auto out = Ok();
            Set (out, "source_clip_id", clip_id);
            Set (out, "track_id", track_id);
            Set (out, "count", count);
            Set (out, "spacing_beats", Num (spacing));
            Set (out, "source_notes", source_notes);
            Set (out, "notes_copied", copied_notes);
            Set (out, "created", created);
            Set (out, "hint", juce::String (u8"复制完成。用 clip_move / clip_resize 微调段落，"
                                            u8"或继续 clip_duplicate 拼更长的结构。"));
            return out;
        }));
}

} // namespace august::mcp
