#pragma once

//==============================================================================
// 第 64 轮（MCP P4 · AI 专属分析）：对一段音频做三件"人类用 UI 很麻烦、
// AI 用起来很自然"的测量 —— 响度 / 频谱分布 / 调性。
//
// 刻意做成**不依赖 MCP、不依赖模型**的纯函数（只吃 AudioBuffer + 采样率）：
//   · 能单测（喂一个 440Hz 正弦就知道对不对）；
//   · 将来 UI 也能直接用（"这段为什么难听"要有数字支撑）。
//
// 精度口径（写清楚，免得被当成 bug）：
//   · 响度用 **K 加权 + 未门限**的近似 LUFS（BS.1770 的两级滤波，系数按当前采样率现算），
//     标注 "approx" —— 够判断"要不要压限"，不是广播级合规测量；
//   · 频谱是**能量占比**（低频/中低/中/中高/高频）+ 谱心，用来判断"太闷/太亮"；
//   · 调性用 Krumhansl-Kessler 调性剖面做相关，输出最佳根音 + 大/小调 + 置信度。
//==============================================================================

#include <JuceHeader.h>

#include <array>

namespace august::analysis
{

//==============================================================================
struct LoudnessResult
{
    double seconds = 0.0;
    double peak = 0.0;            // 线性峰值
    double rms = 0.0;             // 线性 RMS
    double lufs_approx = -100.0;  // K 加权近似响度
    double crest_db = 0.0;        // 峰值 - RMS（dB）：越大越"尖"
    double clipped_percent = 0.0; // |x| >= 0.999 的样本占比
    double dc_offset = 0.0;
    bool silent = true;           // 峰值 < 1e-4
};

LoudnessResult MeasureLoudness (const juce::AudioBuffer<float>& buffer, double sample_rate);

//==============================================================================
struct SpectrumResult
{
    // 五个频段的能量占比（0..1，加起来 ≈ 1；全静音时全 0）。
    std::array<double, 5> band_ratio { 0.0, 0.0, 0.0, 0.0, 0.0 };
    double centroid_hz = 0.0;     // 谱心：越低越"闷"，越高越"亮"
    bool valid = false;
};

SpectrumResult MeasureSpectrum (const juce::AudioBuffer<float>& buffer, double sample_rate);

//==============================================================================
struct KeyResult
{
    int root = -1;                // 0 = C, 1 = C#, … 11 = B（-1 = 判不出来）
    bool minor = false;
    juce::String name;            // 例如 "A minor" / "C major"
    double confidence = 0.0;      // 0..1（最佳与次佳的相对差距）
    std::array<double, 12> chroma { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    bool valid = false;
};

KeyResult DetectKey (const juce::AudioBuffer<float>& buffer, double sample_rate);

// 供工具/UI 复用的名字表。
juce::String PitchClassName (int pitch_class);

} // namespace august::analysis
