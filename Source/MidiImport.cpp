#include "MidiImport.h"

namespace august {

bool ReadMIDIFile (const juce::File& file, double bpm, ImportedMidiData& out_data)
{
    juce::FileInputStream stream (file);
    if (stream.failedToOpen())
        return false;

    juce::MidiFile midi_file;
    if (! midi_file.readFrom (stream))
        return false;

    // 关键：readFrom 只保留 tick 时间戳，必须显式调用此方法按文件内
    // 速度映射换算成秒，否则导入的音符位置/长度全部错误。
    midi_file.convertTimestampTicksToSeconds();

    const double beats_per_second = bpm / 60.0;

    for (int track_index = 0; track_index < midi_file.getNumTracks(); ++track_index)
    {
        const auto* source_sequence = midi_file.getTrack (track_index);
        if (source_sequence == nullptr)
            continue;

        // getTrack 返回 const 指针，拷贝后配对 NoteOn/NoteOff。
        auto sequence = *source_sequence;
        sequence.updateMatchedPairs();

        for (const auto* event : sequence)
        {
            const auto& message = event->message;
            if (! message.isNoteOn() || message.getVelocity() <= 0)
                continue;

            const auto* note_off = event->noteOffObject;
            if (note_off == nullptr)
                continue;

            const double start_beat = message.getTimeStamp() * beats_per_second;
            const double end_beat = note_off->message.getTimeStamp() * beats_per_second;
            if (start_beat < 0.0 || end_beat <= start_beat)
                continue;

            ImportedMidiNote note;
            note.pitch = message.getNoteNumber();
            note.start_beat = start_beat;
            note.length_beats = juce::jmax (0.25, end_beat - start_beat);
            note.velocity = message.getFloatVelocity();
            out_data.notes.push_back (note);
            out_data.length_beats = juce::jmax (out_data.length_beats, end_beat);
        }
    }
    return true;
}

} // namespace august
