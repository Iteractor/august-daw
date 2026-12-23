#include "McpTools.h"

#include "McpSession.h"

#include "Audio/AudioEngine.h"
#include "MidiExport.h"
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

// 目标文件准备：目录必须存在（不替用户建目录 —— 写错路径要立刻报，
// 而不是在某处悄悄建出一棵树）。
juce::File PrepareOutputFile (const juce::String& path, std::initializer_list<const char*> allowed_exts)
{
    const juce::File file (path.trim());
    if (file == juce::File())
        Fail ("invalid_argument", juce::String (u8"必须给输出路径（path）。"));

    const auto ext = file.getFileExtension().toLowerCase();

    bool allowed = false;
    juce::String ext_list;
    for (const auto* e : allowed_exts)
    {
        if (ext == e)
            allowed = true;
        if (ext_list.isNotEmpty())
            ext_list << " / ";
        ext_list << e;
    }

    if (! allowed)
        Fail ("unsupported_format",
              juce::String (u8"不支持的文件后缀「") + ext + juce::String (u8"」；可用：")
                  + ext_list + juce::String (u8"。"));

    const auto dir = file.getParentDirectory();
    if (dir != juce::File() && ! dir.isDirectory())
        Fail ("no_such_directory",
              juce::String (u8"目录不存在：") + dir.getFullPathName()
                  + juce::String (u8"（本工具不会替用户建目录）。"));

    return file;
}

} // namespace

//==============================================================================
void RegisterRenderTools (McpToolRegistry& registry)
{
    //--------------------------------------------------------------------------
    // export_audio
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "path", Prop ("string",
                                  juce::String (u8"输出文件完整路径。后缀决定格式：.wav / .ogg / .mp3"
                                                  u8"（.mp3 需要本机有 LAME 编码器 lame.exe）")));

        registry.Add ({ "export_audio",
                        juce::String (u8"把**整首工程**离线渲染成一个音频文件（.wav / .ogg / .mp3）。"
                                        u8"返回时长、峰值、RMS、削顶比例 —— 用来判断"
                                        u8"「是不是过载了 / 是不是没声音」。"
                                        u8"这是纯离线渲染，不需要音频设备。"),
                        WithRequired (Schema (props), { "path" }), false, false,
                        [] (McpSession& session, const juce::var& args)
                        {
                            auto* engine = session.GetEngine();
                            if (engine == nullptr)
                                Fail ("no_audio_engine",
                                      juce::String (u8"这个会话没有音频引擎，无法渲染音频。"
                                                      u8"（用 `--mcp <工程.jhost>` 启动会自动建一个。）"));

                            const auto file = PrepareOutputFile (GetString (args, "path"),
                                                                 { ".wav", ".ogg", ".mp3" });

                            const auto error = engine->RenderProjectToFile (file);
                            if (error.isNotEmpty())
                                Fail ("export_failed", juce::String (u8"导出失败：") + error);

                            const auto stats = engine->GetLastExportStats();

                            auto out = Ok();
                            Set (out, "path", file.getFullPathName());
                            Set (out, "bytes", (int) file.getSize());
                            Set (out, "seconds", Num (stats.seconds));
                            Set (out, "peak", Num ((double) stats.peak));
                            Set (out, "peak_db", DbText ((double) stats.peak));
                            Set (out, "rms", Num (stats.rms));
                            Set (out, "clipped_percent", Num (stats.clipped_percent));
                            Set (out, "dc_offset", Num (stats.dc_offset));
                            Set (out, "midi_events", (int) stats.midi_events);

                            // 把"听起来不对"的两种典型情况直接说清楚
                            //（工程铁律 13：失败/异常必须被看见，别让 AI 猜）。
                            if (stats.peak < 0.001f)
                                Set (out, "warning",
                                     juce::String (u8"整段几乎是静音（峰值 ")
                                         + juce::String (stats.peak, 6)
                                         + juce::String (u8"）；检查有没有音符、轨道是否被静音、"
                                                         u8"或工程长度是否为 0。"));
                            else if (stats.clipped_percent > 1.0)
                                Set (out, "warning",
                                     juce::String (u8"削顶比例 ")
                                         + juce::String (stats.clipped_percent, 2)
                                         + juce::String (u8"% —— 太多样本贴在满幅，建议把轨道音量降几 dB。"));

                            return out;
                        } });
    }

    //--------------------------------------------------------------------------
    // export_midi
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "path", Prop ("string", juce::String (u8"输出 .mid 文件完整路径")));

        registry.Add ({ "export_midi",
                        juce::String (u8"把工程里的 MIDI 内容导出成标准 MIDI 文件（SMF type 1），"
                                        u8"可拿到别的 DAW / 硬件继续用。"
                                        u8"（Pattern 轨的嵌套内容暂不导出；音频/组/自动化轨不产生 MIDI 事件。）"),
                        WithRequired (Schema (props), { "path" }), false, false,
                        [] (McpSession& session, const juce::var& args)
                        {
                            auto& model = session.GetModel();
                            const auto file = PrepareOutputFile (GetString (args, "path"), { ".mid" });

                            const auto notes = CollectProjectMidiNotes (model);
                            const auto mpe_events = CollectProjectMpeEvents (model);

                            const auto error = WriteMidiFile (file, model.GetBpm(),
                                                              model.GetTimeSigNum(),
                                                              model.GetTimeSigDen(), notes,
                                                              mpe_events);
                            if (error.isNotEmpty())
                                Fail ("export_failed", juce::String (u8"写 MIDI 失败：") + error);

                            auto out = Ok();
                            Set (out, "path", file.getFullPathName());
                            Set (out, "bytes", (int) file.getSize());
                            Set (out, "num_notes", (int) notes.size());
                            if (notes.empty())
                                Set (out, "warning",
                                     juce::String (u8"工程里没有可导出的音符（乐器轨上的 MIDI 片段），"
                                                     u8"文件是空的。"));
                            return out;
                        } });
    }

    //--------------------------------------------------------------------------
    // file_import_audio
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"目标**音频轨** id（文件必须存在）"),
                                         1, 1 << 30));
        Set (props, "path", Prop ("string", juce::String (u8"要导入的音频文件路径")));
        Set (props, "start_beat", NumProp (juce::String (u8"放在工程的第几拍（默认 0）"), 0.0, 100000.0));

        registry.Add (WriteTool ("file_import_audio",
                                 juce::String (u8"把磁盘上的音频文件导入到某条音频轨（新建一个音频片段）。"
                                                 u8"片段长度按文件实际时长换算成拍。"),
                                 WithRequired (Schema (props), { "track_id", "path" }),
                                 [] (McpSession& session, const juce::var& args)
                                 {
                                     auto& model = session.GetModel();
                                     const int track_id = GetInt (args, "track_id", 0);

                                     const auto track = model.GetTrack (track_id);
                                     if (! track.isValid())
                                         Fail ("track_not_found",
                                               juce::String (u8"轨道 ") + juce::String (track_id)
                                                   + juce::String (u8" 不存在。"));

                                     const int type = (int) track.getProperty ("type", 0);
                                     if ((TrackType) type != TrackType::kAudio)
                                         Fail ("wrong_track_type",
                                               juce::String (u8"轨道 ") + juce::String (track_id)
                                                   + juce::String (u8" 是 ")
                                                   + TrackTypeName (type)
                                                   + juce::String (u8" 轨；音频只能导入到 audio 轨。"));

                                     const juce::File file (GetString (args, "path").trim());
                                     if (! file.existsAsFile())
                                         Fail ("file_not_found",
                                               juce::String (u8"文件不存在：") + file.getFullPathName());

                                     const double start = juce::jmax (0.0, GetDouble (args, "start_beat", 0.0));

                                     // 先按占位长度建片段，再解码拿到真实时长反算拍数
                                     //（与音频录制落片段的路径一致）。
                                     const int clip_id = model.AddAudioClip (track_id, start, 4.0, file);
                                     if (clip_id <= 0)
                                         Fail ("internal", juce::String (u8"新建音频片段失败。"));

                                     double seconds = 0.0;
                                     if (auto* engine = session.GetEngine())
                                     {
                                         engine->SetModelLoading (true);
                                         seconds = engine->LoadAudioClip (clip_id, file.getFullPathName());
                                         engine->SetModelLoading (false);
                                         engine->RebuildPlaybackSnapshot();
                                     }

                                     if (seconds <= 0.0)
                                     {
                                         // 解码失败：把刚建的片段撤掉，不留一个"有片段没数据"的坑
                                         model.RemoveClip (clip_id);
                                         Fail ("decode_failed",
                                               juce::String (u8"这个文件解不开（格式不支持或已损坏）：")
                                                   + file.getFileName());
                                     }

                                     const double bpm = juce::jmax (1.0, model.GetBpm());
                                     const double length_beats = juce::jmax (0.25, seconds * bpm / 60.0);
                                     model.SetClipLengthBeats (clip_id, length_beats);

                                     auto out = Ok();
                                     Set (out, "clip_id", clip_id);
                                     Set (out, "track_id", track_id);
                                     Set (out, "file_name", file.getFileName());
                                     Set (out, "seconds", Num (seconds));
                                     Set (out, "start_beat", Num (start));
                                     Set (out, "length_beats", Num (length_beats));
                                     return out;
                                 }));
    }

    //--------------------------------------------------------------------------
    // project_load
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "path", Prop ("string", juce::String (u8"要打开的 .jhost 路径")));

        registry.Add ({ "project_load",
                        juce::String (u8"在当前会话里换一个工程（替换掉内存里的内容）。"
                                        u8"**不加载插件**（MCP 只编辑数据；插件状态仍保留在工程里），"
                                        u8"音频片段会被重新解码。这个动作不进撤销栈。"),
                        WithRequired (Schema (props), { "path" }), false, false,
                        [] (McpSession& session, const juce::var& args)
                        {
                            if (! session.IsProjectLoadAllowed())
                                Fail ("not_supported_live",
                                      juce::String (u8"这个会话连着**正在运行的宿主**，不支持换工程"
                                                      u8"（会把界面里的引用打乱）。请在界面里打开工程，"
                                                      u8"或改用 `August.exe --mcp <工程.jhost>`。"));

                            auto& model = session.GetModel();
                            const juce::File file (GetString (args, "path").trim());
                            if (! file.existsAsFile())
                                Fail ("file_not_found",
                                      juce::String (u8"文件不存在：") + file.getFullPathName());

                            auto* engine = session.GetEngine();

                            // 顺序照抄界面里的 LoadProjectFromFile：
                            // 先停播、卸片段，再抑制增量同步，加载，最后重新解码。
                            model.SetPlaying (false);
                            if (engine != nullptr)
                            {
                                engine->SetPlaying (false);
                                engine->UnloadAllClips();
                                engine->SetModelLoading (true);
                            }

                            const auto error = model.LoadFromFile (file);

                            if (engine != nullptr)
                            {
                                if (error.isEmpty())
                                    engine->ReloadAudioClipsFromModel();
                                engine->SetModelLoading (false);
                                if (error.isEmpty())
                                    engine->RebuildPlaybackSnapshot();
                            }

                            if (error.isNotEmpty())
                                Fail ("load_failed", juce::String (u8"工程打不开：") + error);

                            session.SetProjectPath (file);

                            auto out = Ok();
                            Set (out, "path", file.getFullPathName());
                            Set (out, "num_tracks", model.GetNumTracks());
                            Set (out, "bpm", Num (model.GetBpm()));
                            Set (out, "time_signature_num", model.GetTimeSigNum());
                            Set (out, "time_signature_den", model.GetTimeSigDen());
                            return out;
                        } });
    }
}

} // namespace august::mcp
