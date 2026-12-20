#pragma once

#include <JuceHeader.h>

namespace august {

//==============================================================================
// 第 178 轮：MP3 导出（需要外部 LAME 编码器 lame.exe）。
//
// 本仓库不内置、不分发 LAME（LGPL），也不在程序里嵌入 MP3 编码算法；
// 编码交给用户自行安装的 LAME 可执行文件完成（与 JUCE 的
// LAMEEncoderAudioFormat 同一做法：先写临时 WAV，再调用 lame.exe 转码）。
//
// 查找顺序：设置里记住的路径 → 程序所在目录的 lame.exe → 系统 PATH 里的 lame.exe。
//==============================================================================
juce::File FindLameExecutable();

// MP3 编码质量选项（索引与 JUCE LAMEEncoderAudioFormat 的选项表一致）：
//   0..9  = VBR 0（最好）.. 9（最小体积）
//   10..23 = CBR 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 kbps
juce::String Mp3QualityOptionLabel (int option_index);

} // namespace august
