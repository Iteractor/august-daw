//==============================================================================
// AudioEngine 之外的 MIDI 导出（，补齐 DAW 差距）。
// 职责：CollectProjectMidiNotes（模型 -> 音符表）+ WriteMidiFile（音符表 -> .mid）。
// 为什么不直接写在 MainComponent：这两段都能独立回归（一个查收集正确性、一个查
// 文件往返），放在 UI 里就只能靠手点验证。
//==============================================================================

#include "MidiExport.h"

#include "Model/ProjectModel.h"
#include "Model/ProjectModelInternal.h"

#include <algorithm>

namespace august {

namespace {
constexpr int kTicksPerQuarter = 480;   // 常规分辨率（与多数 DAW 的默认一致）
}

//==============================================================================
std::vector<ExportMidiNote> CollectProjectMidiNotes (const ProjectModel& model)
{
    std::vector<ExportMidiNote> out;

    const auto tracks = model.GetTracksTree();
    if (! tracks.isValid())
        return out;

    for (const auto& track : tracks)
    {
        const auto type = (TrackType) (int) track.getProperty (kPropTrackType, 0);
        // 只导乐器轨：音频轨没有 MIDI，Pattern/自动化/组轨是容器或纯曲线。
        if (type != TrackType::kInstrument)
            continue;

        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;

        for (const auto& clip : clips)
        {
            const auto notes = clip.getChildWithName (kNodeNotes);
            if (! notes.isValid())
                continue;

            for (const auto& note : notes)
            {
                ExportMidiNote n;
                n.pitch = juce::jlimit (0, 127, (int) note.getProperty (kPropNotePitch, 60));
                // 音符的 startBeat 是**片段内相对拍** -> 加上片段起点才是绝对位置。
                n.start_beat = (double) clip.getProperty (kPropClipStartBeat, 0.0)
                               + (double) note.getProperty (kPropNoteStartBeat, 0.0);
                n.length_beats = juce::jmax (1.0 / 64.0,
                                             (double) note.getProperty (kPropNoteLengthBeats, 0.25));
                n.velocity = juce::jlimit (0.0f, 1.0f, (float) (double) note.getProperty (kPropNoteVelocity, 0.8));
                n.channel = juce::jlimit (1, 16, (int) note.getProperty (kPropNoteChannel, 1));
                if (n.start_beat < 0.0)
                    n.start_beat = 0.0;
                out.push_back (n);
            }
        }
    }

    // 按时间排序，让导出的文件读起来是人话（也便于测试做顺序无关比较）。
    std::stable_sort (out.begin(), out.end(),
                      [] (const ExportMidiNote& a, const ExportMidiNote& b)
                      {
                          if (a.start_beat != b.start_beat)
                              return a.start_beat < b.start_beat;
                          return a.pitch < b.pitch;
                      });
    return out;
}

std::vector<MpeEvent> CollectProjectMpeEvents (const ProjectModel& model)
{
    std::vector<MpeEvent> out;
    const auto tracks = model.GetTracksTree();
    if (! tracks.isValid())
        return out;
    for (const auto& track : tracks)
    {
        if ((TrackType) (int) track.getProperty (kPropTrackType, 0) != TrackType::kInstrument)
            continue;
        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;
        for (const auto& clip : clips)
        {
            const double clip_start = (double) clip.getProperty (kPropClipStartBeat, 0.0);
            for (auto ev : ParseMpeEvents (clip.getProperty (kPropClipMpeEvents, juce::String()).toString()))
            {
                ev.beat = juce::jmax (0.0, clip_start + ev.beat);
                out.push_back (ev);
            }
        }
    }
    std::stable_sort (out.begin(), out.end(),
                      [] (const MpeEvent& a, const MpeEvent& b) { return a.beat < b.beat; });
    return out;
}

//==============================================================================
juce::String WriteMidiFile (const juce::File& file,
                            double bpm,
                            int time_sig_num, int time_sig_den,
                            const std::vector<ExportMidiNote>& notes,
                            const std::vector<MpeEvent>& mpe_events)
{
    juce::MidiFile midi_file;
    midi_file.setTicksPerQuarterNote (kTicksPerQuarter);

    juce::MidiMessageSequence seq;

    // 速度与拍号：写在 0 拍。速度用"每四分音符微秒"的标准写法。
    const double safe_bpm = juce::jlimit (1.0, 999.0, bpm);
    const int us_per_quarter = (int) std::llround (60000000.0 / safe_bpm);
    seq.addEvent (juce::MidiMessage::tempoMetaEvent (us_per_quarter), 0.0);
    seq.addEvent (juce::MidiMessage::timeSignatureMetaEvent (juce::jlimit (1, 32, time_sig_num),
                                                            juce::jlimit (1, 32, time_sig_den)),
                  0.0);
    // 曲子名（给别的 DAW 一个像样的标题）。
    seq.addEvent (juce::MidiMessage::textMetaEvent (3, "August export"), 0.0);

    const double ticks_per_beat = (double) kTicksPerQuarter;
    int dropped = 0;
    // （MPE 数据）：表情事件原样写回（按原通道）。放在音符前加入队列，
    // 同一拍时 MPE 区域配置/表情先于 NoteOn。
    for (const auto& ev : mpe_events)
    {
        const int tick = (int) std::llround (juce::jmax (0.0, ev.beat) * ticks_per_beat);
        seq.addEvent (MakeMpeMidiMessage (ev), (double) tick);
    }
    for (const auto& n : notes)
    {
        const int pitch = juce::jlimit (0, 127, n.pitch);
        const int on_tick = (int) std::llround (juce::jmax (0.0, n.start_beat) * ticks_per_beat);
        // 至少 1 tick 长：长度算下来是 0 会在某些 DAW 里变成"永远不结束的音"。
        int len_ticks = (int) std::llround (juce::jmax (1.0 / 64.0, n.length_beats) * ticks_per_beat);
        len_ticks = juce::jmax (1, len_ticks);

        const int vel = juce::jlimit (1, 127,
                                      (int) std::lround (juce::jlimit (0.0f, 1.0f, n.velocity) * 127.0f));
        const int channel = juce::jlimit (1, 16, n.channel);
        seq.addEvent (juce::MidiMessage::noteOn (channel, pitch, (juce::uint8) vel), (double) on_tick);
        seq.addEvent (juce::MidiMessage::noteOff (channel, pitch), (double) (on_tick + len_ticks));
        juce::ignoreUnused (dropped);
    }

    // 关键一步：把 NoteOff 与其对应 NoteOn 配对，并按时间排序。不配对的话
    // 有些 DAW 会把文件读成"只有 NoteOn"，音符全挂住。
    seq.updateMatchedPairs();
    seq.sort();

    midi_file.addTrack (seq);

    auto stream = file.createOutputStream();
    if (stream == nullptr)
        return "Failed to create output file: " + file.getFullPathName();

    if (! midi_file.writeTo (*stream, 1))
        return "Failed to write MIDI data: " + file.getFullPathName();

    stream->flush();
    return {};
}

} // namespace august
