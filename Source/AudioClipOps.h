#pragma once

//==============================================================================
// 音频片段编辑器的**样本级操作**（第 54 轮）。
//
// 为什么单独一个头文件：这些是纯函数（输入 = AudioBuffer + 采样区间，输出 = 就地
// 修改），没有任何 JUCE UI/引擎依赖 —— 所以可以 headless 直接单测（见
// 本文件对应的处理逻辑）。这与工程既有习惯一致
//（`KnobMath.h` / `TapTempo.h` / `NoteEditOps.h` 都是"纯逻辑抽头文件"）。
//
// 【非破坏式 vs 破坏式】
//   片段上的 增益/相位/淡入淡出/源内偏移 是**非破坏式属性**（播放时由
//   `MixClipIntoBuffer` 施加，见第 31 轮）。
//   本文件的函数是**破坏式**的：直接改解码后的采样数据。UI 侧调用时必须
//   "克隆一份 buffer → 改副本 → 提交替换"（见 `AudioEngine::CommitDecodedClip`），
//   绝不能原地改正在被音频线程读的那一份。
//
// 【区间约定】所有函数都接受一个采样区间 `range`；**空区间（长度 <= 0）= 全片段**
//（这是 UI 的语义：没框选就作用到整个片段）。`NormalizeRange` 负责这个转换。
//==============================================================================

#include <JuceHeader.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace august::audioclipops
{

//==============================================================================
// 采样区间规范化：空/非法 → 全片段；越界 → 夹紧到 [0, num_samples]。
inline juce::Range<int> NormalizeRange (juce::Range<int> range, int num_samples) noexcept
{
    if (num_samples <= 0)
        return {};

    if (range.getLength() <= 0)
        return juce::Range<int> (0, num_samples);

    const int start = juce::jlimit (0, num_samples, range.getStart());
    const int end = juce::jlimit (0, num_samples, range.getEnd());
    if (end <= start)
        return juce::Range<int> (0, num_samples);

    return juce::Range<int> (start, end);
}

// 区间内峰值（各声道最大绝对值）与 RMS（各声道平均）。
inline void Measure (const juce::AudioBuffer<float>& buffer, juce::Range<int> range,
                     float& peak_out, float& rms_out) noexcept
{
    peak_out = 0.0f;
    rms_out = 0.0f;
    const int num_channels = buffer.getNumChannels();
    const int num_samples = buffer.getNumSamples();
    const auto r = NormalizeRange (range, num_samples);
    if (num_channels <= 0 || r.getLength() <= 0)
        return;

    double sum_sq = 0.0;
    int count = 0;
    for (int ch = 0; ch < num_channels; ++ch)
    {
        const auto* data = buffer.getReadPointer (ch);
        for (int s = r.getStart(); s < r.getEnd(); ++s)
        {
            const float v = data[s];
            peak_out = juce::jmax (peak_out, std::abs (v));
            sum_sq += (double) v * (double) v;
            ++count;
        }
    }
    if (count > 0)
        rms_out = (float) std::sqrt (sum_sq / (double) count);
}

//==============================================================================
// 增益（选区音量变大变小）：dB -> 线性，逐声道 applyGain。
// 返回实际施加的线性增益（便于 UI 显示/测试断言）。
inline double ApplyGainDb (juce::AudioBuffer<float>& buffer, juce::Range<int> range,
                           double db) noexcept
{
    const double gain = juce::Decibels::decibelsToGain (db, -100.0);
    const auto r = NormalizeRange (range, buffer.getNumSamples());
    if (r.getLength() <= 0 || std::abs (gain - 1.0) < 1.0e-12)
        return gain;

    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        buffer.applyGain (ch, r.getStart(), r.getLength(), (float) gain);
    return gain;
}

// 相位反转（极性翻转）：整体乘 -1。破坏式版本；片段属性版见 SetClipPolarityInvert。
inline void InvertPolarity (juce::AudioBuffer<float>& buffer, juce::Range<int> range) noexcept
{
    const auto r = NormalizeRange (range, buffer.getNumSamples());
    if (r.getLength() <= 0)
        return;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        buffer.applyGain (ch, r.getStart(), r.getLength(), -1.0f);
}

// 反转（把选区里的波形前后对调）。注意这是"时间轴反转"，与相位反转不是一回事。
inline void Reverse (juce::AudioBuffer<float>& buffer, juce::Range<int> range) noexcept
{
    const auto r = NormalizeRange (range, buffer.getNumSamples());
    const int len = r.getLength();
    if (len <= 1)
        return;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
    {
        auto* data = buffer.getWritePointer (ch);
        std::reverse (data + r.getStart(), data + r.getEnd());
    }
}

// 归一化：把选区峰值抬到 target_db（默认 -0.1 dBFS，与导出上限同源）。
// 返回实际施加的线性增益（1.0 = 已经是目标电平 / 全静音无需处理）。
inline double Normalize (juce::AudioBuffer<float>& buffer, juce::Range<int> range,
                         double target_db = -0.1) noexcept
{
    float peak = 0.0f;
    float rms = 0.0f;
    Measure (buffer, range, peak, rms);
    if (peak <= 1.0e-9f)
        return 1.0;

    const double target = juce::Decibels::decibelsToGain (target_db, -100.0);
    const double gain = target / (double) peak;
    ApplyGainDb (buffer, range, juce::Decibels::gainToDecibels ((float) gain, -100.0f));
    return gain;
}

// 静音（清空选区）。
inline void Silence (juce::AudioBuffer<float>& buffer, juce::Range<int> range) noexcept
{
    const auto r = NormalizeRange (range, buffer.getNumSamples());
    if (r.getLength() <= 0)
        return;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        buffer.clear (ch, r.getStart(), r.getLength());
}

// 去除直流偏移（逐声道减去选区内均值）。录音/合成源常见，会吃掉动态余量。
inline void RemoveDcOffset (juce::AudioBuffer<float>& buffer, juce::Range<int> range) noexcept
{
    const auto r = NormalizeRange (range, buffer.getNumSamples());
    const int len = r.getLength();
    if (len <= 0)
        return;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
    {
        auto* data = buffer.getWritePointer (ch);
        double sum = 0.0;
        for (int s = r.getStart(); s < r.getEnd(); ++s)
            sum += (double) data[s];
        const float mean = (float) (sum / (double) len);
        if (std::abs (mean) < 1.0e-9f)
            continue;
        for (int s = r.getStart(); s < r.getEnd(); ++s)
            data[s] -= mean;
    }
}

//==============================================================================
// 声道操作。双声道是主用例；单声道片段上"交换/折叠"是空操作（只留左/右 = 原样）。
//==============================================================================

// 左右交换（样本级交换，不改变音量）。
inline void SwapChannels (juce::AudioBuffer<float>& buffer, juce::Range<int> range) noexcept
{
    if (buffer.getNumChannels() < 2)
        return;
    const auto r = NormalizeRange (range, buffer.getNumSamples());
    if (r.getLength() <= 0)
        return;
    auto* left = buffer.getWritePointer (0);
    auto* right = buffer.getWritePointer (1);
    for (int s = r.getStart(); s < r.getEnd(); ++s)
        std::swap (left[s], right[s]);
}

// 折叠单声道：L = R = (L + R) * 0.5，写到**所有**声道（多声道时按平均值）。
inline void FoldToMono (juce::AudioBuffer<float>& buffer, juce::Range<int> range) noexcept
{
    const int num_channels = buffer.getNumChannels();
    const auto r = NormalizeRange (range, buffer.getNumSamples());
    if (num_channels <= 0 || r.getLength() <= 0)
        return;

    for (int s = r.getStart(); s < r.getEnd(); ++s)
    {
        float sum = 0.0f;
        for (int ch = 0; ch < num_channels; ++ch)
            sum += buffer.getSample (ch, s);
        const float mean = sum / (float) num_channels;
        for (int ch = 0; ch < num_channels; ++ch)
            buffer.setSample (ch, s, mean);
    }
}

// 只保留某个声道：把该声道复制到所有声道（"只留左/只留右"都变成单声道内容）。
inline void KeepChannelOnly (juce::AudioBuffer<float>& buffer, juce::Range<int> range,
                             int channel) noexcept
{
    const int num_channels = buffer.getNumChannels();
    if (channel < 0 || channel >= num_channels)
        return;
    const auto r = NormalizeRange (range, buffer.getNumSamples());
    if (r.getLength() <= 0)
        return;

    const auto* source = buffer.getReadPointer (channel);
    for (int ch = 0; ch < num_channels; ++ch)
    {
        if (ch == channel)
            continue;
        std::copy (source + r.getStart(), source + r.getEnd(),
                   buffer.getWritePointer (ch) + r.getStart());
    }
}

//==============================================================================
// 线性淡变（淡入 = 0 -> 1；淡出 = 1 -> 0），作用在选区上。
inline void ApplyLinearFade (juce::AudioBuffer<float>& buffer, juce::Range<int> range,
                             bool fade_in) noexcept
{
    const auto r = NormalizeRange (range, buffer.getNumSamples());
    const int len = r.getLength();
    if (len <= 1)
        return;

    for (int s = 0; s < len; ++s)
    {
        const float t = (float) s / (float) (len - 1);
        const float gain = fade_in ? t : (1.0f - t);
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            buffer.getWritePointer (ch)[r.getStart() + s] *= gain;
    }
}

//==============================================================================
// 波形包络（给编辑器画图用）：把选区切成 columns 列，每列求 min/max（跨声道平均）。
// 输出两个等长数组（长度 = columns）；columns <= 0 时清空。
inline void BuildEnvelope (const juce::AudioBuffer<float>& buffer, juce::Range<int> range,
                           int columns, std::vector<float>& mins_out,
                           std::vector<float>& maxs_out)
{
    mins_out.clear();
    maxs_out.clear();
    const int num_channels = buffer.getNumChannels();
    const auto r = NormalizeRange (range, buffer.getNumSamples());
    if (num_channels <= 0 || r.getLength() <= 0 || columns <= 0)
        return;

    mins_out.resize ((size_t) columns, 0.0f);
    maxs_out.resize ((size_t) columns, 0.0f);

    const double samples_per_column = (double) r.getLength() / (double) columns;
    for (int col = 0; col < columns; ++col)
    {
        const int start = r.getStart() + (int) (col * samples_per_column);
        int end = r.getStart() + (int) ((col + 1) * samples_per_column);
        end = juce::jlimit (start + 1, r.getEnd(), end);

        float lo = 0.0f;
        float hi = 0.0f;
        for (int s = start; s < end; ++s)
        {
            float sum = 0.0f;
            for (int ch = 0; ch < num_channels; ++ch)
                sum += buffer.getSample (ch, s);
            const float v = sum / (float) num_channels;
            lo = juce::jmin (lo, v);
            hi = juce::jmax (hi, v);
        }
        mins_out[(size_t) col] = lo;
        maxs_out[(size_t) col] = hi;
    }
}

} // namespace august::audioclipops
