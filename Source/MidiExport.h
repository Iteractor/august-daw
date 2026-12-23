#pragma once

#include <JuceHeader.h>
#include "Model/MpeData.h"

#include <vector>

// （补齐 DAW 差距 · **MIDI 导出**）：
// 把工程里的 MIDI 内容写成标准 MIDI 文件（SMF type 1），供其他 DAW / 硬件使用。
// 与 MidiImport.h 是一对（那个读、这个写）。刻意分成两步：
// ① CollectProjectMidiNotes(model) —— 从模型收集音符（纯读，易回归）；
// ② WriteMidiFile(file, ...)       —— 纯文件写出（不含模型知识，易回归）。
// 两步都能单独测，合起来就是"工程 -> .mid"。

namespace august {

class ProjectModel;   // 前置声明：头文件不引入整个模型

// 一个待导出的音符（与 ImportedMidiNote 同形，便于做往返对比测试）。
struct ExportMidiNote
{
    int pitch = 60;
    double start_beat = 0.0;      // **绝对**拍（从工程 0 拍算起）
    double length_beats = 0.25;
    float velocity = 0.8f;
    int channel = 1;              // MPE 音符的通道原样导出
};

// 从工程收集可导出的音符：主轨道里**乐器轨**的 MIDI 片段。
// 说明（v1 的边界，写清楚免得当成 bug）：
// · Pattern 轨的嵌套内容**暂不导出**（需要摊平嵌套轨道，留待后续）；
// · 音频轨、组轨、自动化轨不产生 MIDI 事件。
std::vector<ExportMidiNote> CollectProjectMidiNotes (const ProjectModel& model);
// （MPE 数据）：收集工程主轨道片段里的 MPE 原始表情事件（绝对拍）。
std::vector<MpeEvent> CollectProjectMpeEvents (const ProjectModel& model);

// 写出标准 MIDI 文件（SMF type 1，480 ticks/四分音符）。
// bpm / 拍号会作为 meta 事件写在第 0 拍。返回空串 = 成功，否则是错误的说明。
juce::String WriteMidiFile (const juce::File& file,
                            double bpm,
                            int time_sig_num, int time_sig_den,
                            const std::vector<ExportMidiNote>& notes,
                            const std::vector<MpeEvent>& mpe_events = {});

} // namespace august
