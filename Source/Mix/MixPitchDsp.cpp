#include "MixPitchDsp.h"

#include <cmath>
#include <cstdint>

namespace august {

namespace {

// 音分 -> 频率比；非有限值退化为 1.0（原速直通）。
double CentsToRatio (double cents) noexcept
{
    if (! std::isfinite (cents))
        return 1.0;
    const double clamped = juce::jlimit (-2400.0, 2400.0, cents);
    const double ratio = std::pow (2.0, clamped / 1200.0);
    return std::isfinite (ratio) && ratio > 0.0 ? ratio : 1.0;
}

} // namespace

//==============================================================================
void PitchShifter::Prepare (double sample_rate, int samples_per_block)
{
    ignoreUnused (samples_per_block);

    // 采样率非法时退化为 48kHz，避免跨度算出 0/负值。
    const double rate = (std::isfinite (sample_rate) && sample_rate > 0.0) ? sample_rate : 48000.0;
    _sample_rate = rate;
    // 第 40 轮：缓冲按**最大跨度**一次性分配（音频线程禁止分配内存）。
    // 实际跨度在 ApplySpan() 里于 [kMinSpanSamples, _max_span] 内变化，不再重建缓冲。
    _max_span = juce::jmax (kMinSpanSamples, (int) (rate * kMaxSpanSeconds));
    _span = juce::jlimit (kMinSpanSamples, _max_span,
                          (int) (rate * (_span_override > 0.0 ? _span_override : kSpanSeconds)));

    // 缓冲 = kBufferSpans × 最大跨度。读指针最多落后 span（延迟 ∈ [0, span]），
    // 再加 1 个采样给线性插值取邻点，3 × 跨度留足余量。
    const int size = _max_span * kBufferSpans;
    if (_buffer.getNumChannels() != 2 || _buffer.getNumSamples() != size)
        _buffer.setSize (2, size, false, true, true);

    _prepared = true;
    Reset();
}

void PitchShifter::Reset() noexcept
{
    _buffer.clear();
    _write = 0;
    // 相位 0 时：抽头 A 增益 0（等于它的换向点），抽头 B 增益 1 且延迟 = span/2
    // —— 输出从"延迟 span/2"起步，与后续状态连续（不会有一次跳变）。
    _phase = 0;
}

// 第 40 轮：把跨度（采样）夹进合法区间并同步相位。
// 只改整数、不触碰缓冲 —— 可以在音频线程调用（SetCents 每块都会走这里）。
void PitchShifter::ApplySpan (int span_samples) noexcept
{
    const int lo = kMinSpanSamples;
    const int hi = juce::jmax (lo, _max_span > 0 ? _max_span : lo);
    const int span = juce::jlimit (lo, hi, span_samples);
    if (span == _span)
        return;

    _span = span;
    // 相位是定点（1 采样 = kFixedOne），跨度缩小后必须把它折回新区间，
    // 否则 u = _phase/span_fx > 1，抽头延迟会超出缓冲窗口（越读）。
    const int span_fx = span * kFixedOne;
    if (_phase >= span_fx)
        _phase = span_fx > 0 ? (_phase % span_fx) : 0;
}

void PitchShifter::SetCents (double cents) noexcept
{
    _ratio = CentsToRatio (cents);

    //==========================================================================
    // 第 40 轮：0 音分（以及小到听不出的偏移）→ **真旁通**。
    // 旧实现即使 ratio=1 也要走一遍延迟线（固有延迟 span/2）。旁通后：
    // 不挂 pitch 节点听感 = 不挂，也不再白吃 15ms 延迟。
    //==========================================================================
    const bool bypass = std::fabs (_ratio - 1.0) < 1.0e-6;
    if (bypass != _bypass)
    {
        _bypass = bypass;
        if (! bypass)
            Reset();       // 离开旁通时清空延迟线，避免把陈年旧样本接进输出
    }

    // 跨度**保持固定**（不随移调量自适应）：
    // 第 40 轮实测过自适应（span = grain × |1-ratio|）——跨度一短，延迟斜坡就扫不满
    // 一个输入周期，低频**根本不被移调**（+100 音分 / 80Hz 实测输出仍是 80Hz），
    // 而换来的是"最坏调制 86% -> 66%"这点远不划算的收益。故维持固定跨度，
    // 只是把 100ms 收到 30ms：实测音质指标完全相同（最坏调制 86.3% / 音高误差 8.8%），
    // 但固有延迟从 50ms 降到 15ms。
    if (_span_override > 0.0)
        return;
}

void PitchShifter::SetSpanSeconds (double seconds) noexcept
{
    // >0 = 固定跨度（排查/测试用）；<=0 或非法 = 恢复自适应。
    const double value = (std::isfinite (seconds) && seconds > 0.0) ? seconds : 0.0;
    if (std::fabs (value - _span_override) < 1.0e-12)
        return;
    _span_override = value;
    if (_prepared)
    {
        const double use = value > 0.0 ? juce::jlimit (kMinSpanSeconds, kMaxSpanSeconds, value)
                                       : kSpanSeconds;
        ApplySpan ((int) (_sample_rate * use));
    }
}

int PitchShifter::WrapIndex (int value, int size) noexcept
{
    if (size <= 0)
        return 0;
    int wrapped = value % size;
    if (wrapped < 0)
        wrapped += size;
    if (wrapped < 0 || wrapped >= size)
        wrapped = 0;
    return wrapped;
}

float PitchShifter::ReadAt (int channel, int index) const noexcept
{
    // 越界一律当 0：宁可静音也不越读。
    const int size = _buffer.getNumSamples();
    if (channel < 0 || channel >= _buffer.getNumChannels())
        return 0.0f;
    if (index < 0 || index >= size)
        return 0.0f;
    const float value = _buffer.getReadPointer (channel)[index];
    return std::isfinite (value) ? value : 0.0f;
}

void PitchShifter::Process (juce::AudioBuffer<float>& buffer, int num_samples) noexcept
{
    // 第 40 轮：0 音分真旁通（见 SetCents）——直通，零延迟、零伪影。
    if (_bypass)
        return;
    if (! _prepared || num_samples <= 0)
        return;

    const int size = _buffer.getNumSamples();
    const int span = _span;
    if (size <= 0 || span <= 0 || num_samples > buffer.getNumSamples())
        return;

    const int channels = juce::jmin (2, buffer.getNumChannels());
    if (channels <= 0)
        return;

    const int span_fx = span * kFixedOne;            // 跨度（定点）
    const int half_fx = span_fx / 2;                 // 两抽头的相位差 = 半周期
    // 斜坡相位步进 = |1 - ratio|（定点）：延迟因此每采样漂移 (1-ratio) 采样，
    // 读指针净前进 ratio 采样 = 变调。ratio = 1 → 步进 0：相位不动、延迟恒定。
    const double step_fx_d = std::abs (1.0 - _ratio) * (double) kFixedOne;
    const int step_fx = (int) juce::jlimit (0.0, (double) span_fx, step_fx_d + 0.5);
    const bool down_shift = (_ratio <= 1.0);

    for (int s = 0; s < num_samples; ++s)
    {
        // 交叉淡化：g_a = sin²(πu)、g_b = cos²(πu) = 1 - sin²(πu)（严格互补）。
        // 关键性质：tap A 在 u = 0/1 增益为 0，tap B 在 u = 0.5 增益为 0
        // —— 而两个抽头各自主张的相位正好差半周期，所以**每次换向都发生在
        // 该抽头自己的增益过零点**（旧实现两个抽头一起换向，必然有一个
        // 满增益抽头被硬跳，= 每跨度一声咔哒）。
        const double u = (double) _phase / (double) span_fx;
        const double sin_u = std::sin (juce::MathConstants<double>::pi * u);
        const float g_a = (float) (sin_u * sin_u);
        const float g_b = 1.0f - g_a;

        // 抽头延迟：降调时 0 → span（延迟增大），升调时 span → 0（延迟减小）。
        const int delay_a = down_shift ? _phase : span_fx - _phase;
        int phase_b = _phase + half_fx;
        if (phase_b >= span_fx)
            phase_b -= span_fx;
        const int delay_b = down_shift ? phase_b : span_fx - phase_b;

        // 先写后读：延迟 0 时读的就是本采样（写指针处），不会读到未写过的地方。
        for (int c = 0; c < channels; ++c)
        {
            const float input = buffer.getReadPointer (c)[s];
            _buffer.getWritePointer (c)[_write] = std::isfinite (input) ? input : 0.0f;
        }

        for (int c = 0; c < channels; ++c)
        {
            const float out = g_a * ReadInterpolated (c, delay_a, size)
                              + g_b * ReadInterpolated (c, delay_b, size);
            buffer.getWritePointer (c)[s] = std::isfinite (out) ? out : 0.0f;
        }

        if (++_write >= size)
            _write = 0;

        if (step_fx > 0)
        {
            _phase += step_fx;
            while (_phase >= span_fx)
                _phase -= span_fx;
        }
    }
}

// 读位置 = 写指针 - 延迟（定点），再做**线性插值**（旧实现是整数步进读取，
// 延迟每跳 1 个采样就是一次阶梯量化——听感发毛的另一个来源）。
float PitchShifter::ReadInterpolated (int channel, int delay_fx, int size) const noexcept
{
    if (size <= 0)
        return 0.0f;

    const std::int64_t size_fx = (std::int64_t) size * kFixedOne;
    std::int64_t read_fx = ((std::int64_t) _write * kFixedOne) - (std::int64_t) delay_fx;
    if (read_fx < 0)
        read_fx += size_fx;      // 延迟 ≤ 跨度 < size → 一次加法就够
    if (read_fx >= size_fx)
        read_fx -= size_fx;      // 防御分支（延迟为负，正常路径不会走到）

    const int index = (int) (read_fx >> 10);
    const float frac = (float) (read_fx & (kFixedOne - 1)) * (1.0f / (float) kFixedOne);
    const float a = ReadAt (channel, index);
    if (frac <= 0.0f)
        return a;
    const float b = ReadAt (channel, WrapIndex (index + 1, size));
    return a + (b - a) * frac;
}

} // namespace august
