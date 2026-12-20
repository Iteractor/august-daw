#include "McpAudioAnalysis.h"
#include "McpTools.h"

#include "McpSession.h"

#include "Audio/AudioEngine.h"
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

//------------------------------------------------------------------------------
// 把整首工程离线渲染到一个临时 WAV，再读回内存做分析。
//
// 为什么走"渲染到文件再读回"：`AudioEngine::RenderProjectToFile` 是**已经被
// 导出链路验证过**的路径（离线块大小、图重备、限幅器、MIDI 调度都在里面）。
// 自己再写一套离线渲染 = 第二个真相，迟早和导出的结果对不上。
// 代价是一次磁盘往返（几 MB，跑完即删）。
//------------------------------------------------------------------------------
bool RenderProjectForAnalysis (McpSession& session,
                               juce::AudioBuffer<float>& out_buffer,
                               double& out_sample_rate,
                               juce::String& out_error)
{
    auto* engine = session.GetEngine();
    if (engine == nullptr)
    {
        out_error = juce::String (u8"这个会话没有音频引擎，无法渲染分析。");
        return false;
    }

    auto temp = juce::File::getSpecialLocation (juce::File::tempDirectory)
                    .getChildFile ("august_mcp_analysis_tmp.wav");
    temp.deleteFile();

    const auto render_error = engine->RenderProjectToFile (temp);
    if (render_error.isNotEmpty())
    {
        temp.deleteFile();
        out_error = juce::String (u8"渲染失败：") + render_error;
        return false;
    }

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (temp));
    if (reader == nullptr || reader->lengthInSamples <= 0)
    {
        temp.deleteFile();
        out_error = juce::String (u8"渲染结果读不回来（文件为空或格式异常）。");
        return false;
    }

    const int num_samples = (int) juce::jmin (reader->lengthInSamples,
                                              (juce::int64) (reader->sampleRate * 600.0));  // 上限 10 分钟
    out_buffer.setSize (juce::jmax (1u, reader->numChannels), num_samples);
    reader->read (&out_buffer, 0, num_samples, 0, true, true);
    out_sample_rate = reader->sampleRate;

    temp.deleteFile();
    return true;
}

} // namespace

//==============================================================================
void RegisterAnalysisTools (McpToolRegistry& registry)
{
    //--------------------------------------------------------------------------
    // analysis_get_loudness
    //--------------------------------------------------------------------------
    registry.Add ({ "analysis_get_loudness",
                    juce::String (u8"整首工程的响度体检：峰值 / RMS / **近似 LUFS** / 峰均比（crest）"
                                    u8"/ 削顶比例 / 直流偏移 / 时长。"
                                    u8"AI 用它判断「要不要压限 / 是不是太吵 / 是不是没声音」。"
                                    u8"（LUFS 是 K 加权未门限的近似值，够判断，不是广播级合规测量。）"),
                    Schema (Obj()), true, false,
                    [] (McpSession& session, const juce::var&)
                    {
                        juce::AudioBuffer<float> buffer;
                        double sample_rate = 0.0;
                        juce::String error;

                        if (! RenderProjectForAnalysis (session, buffer, sample_rate, error))
                            Fail ("analysis_failed", error);

                        const auto loud = analysis::MeasureLoudness (buffer, sample_rate);

                        auto out = Ok();
                        Set (out, "seconds", Num (loud.seconds));
                        Set (out, "peak", Num (loud.peak));
                        Set (out, "peak_db", DbText (loud.peak));
                        Set (out, "rms", Num (loud.rms));
                        Set (out, "rms_db", DbText (loud.rms));
                        Set (out, "lufs_approx", Num (loud.lufs_approx));
                        Set (out, "crest_db", Num (loud.crest_db));
                        Set (out, "clipped_percent", Num (loud.clipped_percent));
                        Set (out, "dc_offset", Num (loud.dc_offset));
                        Set (out, "silent", loud.silent);

                        // 给一两句"该怎么处理"的判断依据（数字仍然在上面，AI 可以自己改主意）。
                        if (loud.silent)
                            Set (out, "advice", juce::String (u8"整首几乎没声音：先确认有音符、"
                                                                   u8"轨道没被静音、工程长度不是 0。"));
                        else if (loud.clipped_percent > 0.5)
                            Set (out, "advice", juce::String (u8"削顶 ") 
                                                    + juce::String (loud.clipped_percent, 2)
                                                    + juce::String (u8"% —— 先把各轨音量降 3~6 dB 再考虑压限。"));
                        else if (loud.lufs_approx > -9.0)
                            Set (out, "advice", juce::String (u8"响度偏高（约 ")
                                                    + juce::String (loud.lufs_approx, 1)
                                                    + juce::String (u8" LUFS）；留出动态余量会更耐听。"));
                        else if (loud.lufs_approx < -30.0)
                            Set (out, "advice", juce::String (u8"整体偏轻（约 ")
                                                    + juce::String (loud.lufs_approx, 1)
                                                    + juce::String (u8" LUFS）；可以提高轨道音量或加压缩。"));
                        else
                            Set (out, "advice", juce::String (u8"响度在常见范围内。"));
                        return out;
                    } });

    //--------------------------------------------------------------------------
    // analysis_get_spectrum
    //--------------------------------------------------------------------------
    registry.Add ({ "analysis_get_spectrum",
                    juce::String (u8"整首工程的频谱分布：低频(<200) / 中低(200-800) / 中(800-2.5k) / "
                                    u8"中高(2.5k-6k) / 高频(>6k) 的能量占比 + 谱心（Hz）。"
                                    u8"判断「太闷 / 太亮 / 低频糊」用。"),
                    Schema (Obj()), true, false,
                    [] (McpSession& session, const juce::var&)
                    {
                        juce::AudioBuffer<float> buffer;
                        double sample_rate = 0.0;
                        juce::String error;

                        if (! RenderProjectForAnalysis (session, buffer, sample_rate, error))
                            Fail ("analysis_failed", error);

                        const auto spectrum = analysis::MeasureSpectrum (buffer, sample_rate);
                        if (! spectrum.valid)
                            Fail ("silent_project",
                                  juce::String (u8"整首没有能量，频谱无意义（先确认工程里有声音）。"));

                        static const char* kBandNames[5] = { "low", "low_mid", "mid", "high_mid", "high" };
                        auto bands = Arr();
                        for (int i = 0; i < 5; ++i)
                        {
                            auto row = Obj();
                            Set (row, "band", kBandNames[i]);
                            Set (row, "ratio", Num (spectrum.band_ratio[(size_t) i]));
                            Set (row, "percent", Num (spectrum.band_ratio[(size_t) i] * 100.0));
                            Push (bands, row);
                        }

                        auto out = Ok();
                        Set (out, "bands", bands);
                        Set (out, "centroid_hz", Num (spectrum.centroid_hz));

                        if (spectrum.band_ratio[0] > 0.55)
                            Set (out, "advice", juce::String (u8"低频占一半以上 —— 容易「糊」，"
                                                                   u8"考虑给低频轨做高通或降一点。"));
                        else if (spectrum.centroid_hz > 3000.0)
                            Set (out, "advice", juce::String (u8"谱心偏高（") 
                                                    + juce::String (spectrum.centroid_hz, 0)
                                                    + juce::String (u8" Hz）—— 可能偏「亮/刺」，可以适当收高频。"));
                        else
                            Set (out, "advice", juce::String (u8"频谱分布没有明显失衡。"));
                        return out;
                    } });

    //--------------------------------------------------------------------------
    // analysis_detect_key
    //--------------------------------------------------------------------------
    registry.Add ({ "analysis_detect_key",
                    juce::String (u8"估算整首工程的调性（根音 + 大/小调 + 置信度 + 12 音级 chroma）。"
                                    u8"AI 写旋律/和声前先调它，避免写出「调外音乱撞」。"
                                    u8"（基于 Krumhansl-Kessler 调性剖面；置信度低时不要硬信。）"),
                    Schema (Obj()), true, false,
                    [] (McpSession& session, const juce::var&)
                    {
                        juce::AudioBuffer<float> buffer;
                        double sample_rate = 0.0;
                        juce::String error;

                        if (! RenderProjectForAnalysis (session, buffer, sample_rate, error))
                            Fail ("analysis_failed", error);

                        const auto key = analysis::DetectKey (buffer, sample_rate);
                        if (! key.valid)
                            Fail ("no_pitch_content",
                                  juce::String (u8"听不出稳定音高（可能全是噪声/打击乐，或工程是空的）。"));

                        auto out = Ok();
                        Set (out, "key", key.name);
                        Set (out, "root", analysis::PitchClassName (key.root));
                        Set (out, "mode", key.minor ? "minor" : "major");
                        Set (out, "confidence", Num (key.confidence));

                        auto chroma = Arr();
                        for (int i = 0; i < 12; ++i)
                        {
                            auto row = Obj();
                            Set (row, "pitch_class", analysis::PitchClassName (i));
                            Set (row, "weight", Num (key.chroma[(size_t) i]));
                            Push (chroma, row);
                        }
                        Set (out, "chroma", chroma);

                        if (key.confidence < 0.05)
                            Set (out, "warning",
                                 juce::String (u8"置信度很低 —— 这段可能调性不明确（转调/无调性/噪声多），"
                                                 u8"不要把这个结果当成硬约束。"));
                        return out;
                    } });
}

} // namespace august::mcp
