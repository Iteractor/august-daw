#pragma once

#include <JuceHeader.h>

namespace august {

//==============================================================================
// MIDI 文件导入工具：把 .mid 文件的 NoteOn/NoteOff 转成拍为单位的音符数据。
// 时间换算基于文件内速度映射（无速度事件时按 bpm 参数）。

struct ImportedMidiNote
{
    int pitch = 60;
    double start_beat = 0.0;
    double length_beats = 0.25;
    float velocity = 0.8f;
};

struct ImportedMidiData
{
    std::vector<ImportedMidiNote> notes;
    double length_beats = 0.0;
};

// 读取 .mid 文件并转成拍为单位的音符（bpm 用于无速度映射时的换算）。
// 返回 false 表示文件无法读取。
bool ReadMIDIFile (const juce::File& file, double bpm, ImportedMidiData& out_data);

} // namespace august
