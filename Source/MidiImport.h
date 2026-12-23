#pragma once

#include <JuceHeader.h>
#include "Model/MpeData.h"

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
    int channel = 1;      // MPE 每个音符可占一个成员通道
};

struct ImportedMidiData
{
    std::vector<ImportedMidiNote> notes;
    // 非音符的逐通道表情数据（弯音 / 通道压力 / CC / 复音触后），
    // 含 MPE 配置 RPN（CC101/100/6/38，按普通 CC 事件原样保留）。
    std::vector<MpeEvent> mpe_events;
    double length_beats = 0.0;
};

// 读取 .mid 文件并转成拍为单位的音符（bpm 用于无速度映射时的换算）。
// 返回 false 表示文件无法读取。
bool ReadMIDIFile (const juce::File& file, double bpm, ImportedMidiData& out_data);

} // namespace august
