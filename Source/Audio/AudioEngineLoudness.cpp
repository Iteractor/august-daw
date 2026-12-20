//==============================================================================
// AudioEngine · 响度测量实现（第 146 轮 · 批次 2）
//
// 见 AudioEngineLoudness.h 的协议说明与自测基准。本文件是**纯计算**：
// 不分配大块内存、不做文件 I/O（文件读取在 MeasureLoudnessOfFile 里，
// 调用方在消息线程同步执行）。
//==============================================================================

#include "AudioEngineLoudness.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace august {

namespace {

//------------------------------------------------------------------------------
// K 加权两级双二阶。系数按 libebur128 / BS.1770 的解析式在实际采样率上重算
// （48 kHz 时与标准给出的常数一致；44.1 kHz 等其它采样率同样正确）。
//------------------------------------------------------------------------------
struct KWeightingCoeffs
{
    double sb0, sb1, sb2, sa1, sa2;   // 高架（Stage 1）
    double hb0, hb1, hb2, ha1, ha2;   // RLB 高通（Stage 2）
};

KWeightingCoeffs MakeKWeighting (double fs)
{
    KWeightingCoeffs c {};

    // Stage 1：高架，+4 dB @ 1.68 kHz
    {
        const double f0 = 1681.974450955533;
        const double G  = 3.999843853973347;
        const double Q  = 0.7071752369554196;
        const double K  = std::tan (juce::MathConstants<double>::pi * f0 / fs);
        const double Vh = std::pow (10.0, G / 20.0);
        const double Vb = std::pow (Vh, 0.4996667741545416);
        const double a0 = 1.0 + K / Q + K * K;

        c.sb0 = (Vh + Vb * K / Q + K * K) / a0;
        c.sb1 = 2.0 * (K * K - Vh) / a0;
        c.sb2 = (Vh - Vb * K / Q + K * K) / a0;
        c.sa1 = 2.0 * (K * K - 1.0) / a0;
        c.sa2 = (1.0 - K / Q + K * K) / a0;
    }

    // Stage 2：RLB 高通，38 Hz
    {
        const double f0 = 38.13547087602444;
        const double Q  = 0.5003270373238773;
        const double K  = std::tan (juce::MathConstants<double>::pi * f0 / fs);
        const double a0 = 1.0 + K / Q + K * K;

        c.hb0 = 1.0 / a0;
        c.hb1 = -2.0 / a0;
        c.hb2 = 1.0 / a0;
        c.ha1 = 2.0 * (K * K - 1.0) / a0;
        c.ha2 = (1.0 - K / Q + K * K) / a0;
    }

    return c;
}

// 声道权重（BS.1770 表：L/R/C = 1.0，环绕 = 1.41，LFE = 0）。
double ChannelWeight (int channel, int num_channels) noexcept
{
    if (num_channels <= 2)
        return 1.0;
    if (channel < 3)
        return 1.0;
    if (channel < 5)
        return 1.41;
    return 0.0;
}

} // namespace

//==============================================================================
void LoudnessMeter::Prepare (double sample_rate, int num_channels)
{
    _sample_rate = sample_rate > 0.0 ? sample_rate : 48000.0;
    _num_channels = juce::jlimit (1, 8, num_channels);

    const auto coeffs = MakeKWeighting (_sample_rate);

    // 真峰值插值核：32 抽头（每相 8 抽头）窗化 sinc，4 倍过采样。
    //   · 对称核 → 输出有 (K-1)/2 个样本的固定延迟，对"峰值"这种只看幅度、
    //     不看相位的测量完全无影响；
    //   · 每相单独归一化（直流增益 = 1），避免插值把整体电平抬/压。
    constexpr int kTaps = 32;
    constexpr int kPhases = 4;
    _tp_kernel.assign ((size_t) (kPhases - 1) * kTaps, 0.0);
    for (int p = 1; p < kPhases; ++p)
    {
        auto* h = _tp_kernel.data() + (size_t) (p - 1) * kTaps;
        const double frac = (double) p / (double) kPhases;
        const double center = (double) (kTaps - 1) * 0.5;
        double sum = 0.0;
        for (int k = 0; k < kTaps; ++k)
        {
            const double t = (double) k - center + frac;
            const double sinc = std::abs (t) < 1.0e-9
                                    ? 1.0
                                    : std::sin (juce::MathConstants<double>::pi * t)
                                          / (juce::MathConstants<double>::pi * t);
            // Blackman 窗（比矩形窗旁瓣低得多，避免峰值测量被振铃抬高/压低）。
            const double w = 0.42
                             - 0.5 * std::cos (2.0 * juce::MathConstants<double>::pi
                                               * (double) k / (double) (kTaps - 1))
                             + 0.08 * std::cos (4.0 * juce::MathConstants<double>::pi
                                                * (double) k / (double) (kTaps - 1));
            h[k] = sinc * w;
            sum += h[k];
        }
        if (std::abs (sum) > 1.0e-12)
            for (int k = 0; k < kTaps; ++k)
                h[k] /= sum;
    }

    _channels.assign ((size_t) _num_channels, ChannelState{});
    for (auto& ch : _channels)
    {
        ch.shelf = { coeffs.sb0, coeffs.sb1, coeffs.sb2, coeffs.sa1, coeffs.sa2 };
        ch.highpass = { coeffs.hb0, coeffs.hb1, coeffs.hb2, coeffs.ha1, coeffs.ha2 };
        ch.tp_history.assign ((size_t) kTaps, 0.0);
        ch.tp_index = 0;
        ch.tp_peak = 0.0;
    }

    _segment_len = juce::jmax (16, (int) std::lround (_sample_rate * 0.1));
    _segment_fill = 0;
    _segment_energy.assign ((size_t) _num_channels, 0.0);
    _segments.clear();
    _block_energy.clear();
    _short_energy.clear();
    _prepared = true;
}

void LoudnessMeter::Process (const juce::AudioBuffer<float>& buffer, int num_samples)
{
    if (! _prepared)
        return;

    const int n = juce::jmin (num_samples, buffer.getNumSamples());
    const int channels = juce::jmin (_num_channels, buffer.getNumChannels());
    if (n <= 0 || channels <= 0)
        return;

    for (int s = 0; s < n; ++s)
    {
        for (int c = 0; c < channels; ++c)
        {
            auto& ch = _channels[(size_t) c];
            const double x = (double) buffer.getReadPointer (c)[s];

            // --- K 加权（两个双二阶串联，Direct Form I） ---
            const double y1 = ch.shelf.b0 * x + ch.shelf.b1 * ch.x1 + ch.shelf.b2 * ch.x2
                              - ch.shelf.a1 * ch.y1 - ch.shelf.a2 * ch.y2;
            ch.x2 = ch.x1; ch.x1 = x;
            ch.y2 = ch.y1; ch.y1 = y1;

            const double y2 = ch.highpass.b0 * y1 + ch.highpass.b1 * ch.hx1
                              + ch.highpass.b2 * ch.hx2
                              - ch.highpass.a1 * ch.hy1 - ch.highpass.a2 * ch.hy2;
            ch.hx2 = ch.hx1; ch.hx1 = y1;
            ch.hy2 = ch.hy1; ch.hy1 = y2;

            _segment_energy[(size_t) c] += y2 * y2;

            // --- 真峰值：4 倍过采样（原样本 + 3 个插值相位） ---
            const double abs_x = std::abs (x);
            if (abs_x > ch.tp_peak)
                ch.tp_peak = abs_x;

            const int taps = (int) ch.tp_history.size();
            ch.tp_history[(size_t) ch.tp_index] = x;
            const int base = (ch.tp_index + 1) % taps;   // 最旧的样本
            for (int p = 0; p < 3; ++p)
            {
                const double* h = _tp_kernel.data() + (size_t) p * (size_t) taps;
                double acc = 0.0;
                for (int k = 0; k < taps; ++k)
                    acc += h[k] * ch.tp_history[(size_t) ((base + k) % taps)];
                if (std::abs (acc) > ch.tp_peak)
                    ch.tp_peak = std::abs (acc);
            }
            ch.tp_index = base;
        }

        if (++_segment_fill >= _segment_len)
            ProcessSegment();
    }
}

void LoudnessMeter::ProcessSegment()
{
    if (_segment_fill <= 0)
        return;

    _segments.emplace_back (_segment_energy, _segment_fill);
    _segment_energy.assign ((size_t) _num_channels, 0.0);
    _segment_fill = 0;

    // 只保留最近 30 个象限（3 s 短时窗要用）。
    constexpr size_t kMaxSegments = 30;
    while (_segments.size() > kMaxSegments)
        _segments.erase (_segments.begin());

    // 400 ms 积分块 = 最近 4 个象限（75% 重叠 = 每象限推进一步）。
    if (_segments.size() >= 4)
    {
        double energy = 0.0;
        int count = 0;
        for (size_t i = _segments.size() - 4; i < _segments.size(); ++i)
        {
            const auto& seg = _segments[i];
            for (int c = 0; c < (int) seg.first.size() && c < _num_channels; ++c)
                energy += seg.first[(size_t) c] * ChannelWeight (c, _num_channels);
            count += seg.second;
        }
        if (count > 0)
            _block_energy.push_back (energy / (double) count);
    }

    // 3 s 短时窗 = 30 个象限。
    if (_segments.size() >= kMaxSegments)
    {
        double energy = 0.0;
        int count = 0;
        for (const auto& seg : _segments)
        {
            for (int c = 0; c < (int) seg.first.size() && c < _num_channels; ++c)
                energy += seg.first[(size_t) c] * ChannelWeight (c, _num_channels);
            count += seg.second;
        }
        if (count > 0)
            _short_energy.push_back (energy / (double) count);
    }
}

LoudnessResult LoudnessMeter::Finish()
{
    LoudnessResult result;

    if (! _prepared)
        return result;

    // 收尾：把不足 100 ms 的尾巴也当成一个象限（否则最后 399 ms 的白算）。
    if (_segment_fill > 0)
        ProcessSegment();

    if (_block_energy.empty() && ! _segments.empty())
    {
        double energy = 0.0;
        int count = 0;
        for (const auto& seg : _segments)
        {
            for (int c = 0; c < (int) seg.first.size() && c < _num_channels; ++c)
                energy += seg.first[(size_t) c] * ChannelWeight (c, _num_channels);
            count += seg.second;
        }
        if (count > 0)
            _block_energy.push_back (energy / (double) count);
    }

    constexpr double kOffset = -0.691;      // BS.1770 的常数项
    constexpr double kAbsoluteGate = -70.0;

    auto energyToLufs = [] (double e)
    {
        return e > 1.0e-12 ? kOffset + 10.0 * std::log10 (e) : -1000.0;
    };

    // 积分响度：绝对门限 → 相对门限（-10 LU）两级。
    double sum_all = 0.0;
    int count_all = 0;
    for (const double e : _block_energy)
    {
        if (energyToLufs (e) > kAbsoluteGate)
        {
            sum_all += e;
            ++count_all;
        }
    }

    if (count_all > 0)
    {
        const double rel_gate = energyToLufs (sum_all / (double) count_all) - 10.0;
        double sum = 0.0;
        int count = 0;
        for (const double e : _block_energy)
        {
            const double l = energyToLufs (e);
            if (l > kAbsoluteGate && l > rel_gate)
            {
                sum += e;
                ++count;
            }
        }
        if (count > 0)
        {
            result.integrated_lufs = energyToLufs (sum / (double) count);
            result.valid = true;
        }
    }

    // 真峰值：取各声道过采样后的最大绝对值。
    double peak = 0.0;
    for (const auto& ch : _channels)
        peak = juce::jmax (peak, ch.tp_peak);
    result.true_peak_dbtp = peak > 0.0 ? juce::Decibels::gainToDecibels (peak, -120.0) : -120.0;

    // LRA：3 s 短时窗，绝对门限后取 10% / 95% 分位。
    std::vector<double> short_loudness;
    short_loudness.reserve (_short_energy.size());
    for (const double e : _short_energy)
    {
        const double l = energyToLufs (e);
        if (l > kAbsoluteGate)
            short_loudness.push_back (l);
    }
    if (short_loudness.size() >= 2)
    {
        std::sort (short_loudness.begin(), short_loudness.end());
        const auto percentile = [&short_loudness] (double p)
        {
            const double pos = p * (double) (short_loudness.size() - 1);
            const size_t i = (size_t) juce::jlimit<double> (0.0, (double) (short_loudness.size() - 1),
                                                            std::floor (pos));
            return short_loudness[i];
        };
        result.lra = juce::jmax (0.0, percentile (0.95) - percentile (0.10));
    }

    return result;
}

//==============================================================================
LoudnessResult MeasureLoudness (const juce::AudioBuffer<float>& buffer, double sample_rate)
{
    LoudnessMeter meter;
    meter.Prepare (sample_rate, buffer.getNumChannels());
    meter.Process (buffer, buffer.getNumSamples());
    return meter.Finish();
}

LoudnessResult MeasureLoudnessOfFile (const juce::File& file, juce::AudioFormatManager& format_manager)
{
    LoudnessResult result;

    std::unique_ptr<juce::AudioFormatReader> reader (format_manager.createReaderFor (file));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->numChannels <= 0)
        return result;

    LoudnessMeter meter;
    meter.Prepare (reader->sampleRate, (int) reader->numChannels);

    constexpr int kChunk = 16384;
    juce::AudioBuffer<float> buffer ((int) reader->numChannels, kChunk);

    int64 remaining = reader->lengthInSamples;
    while (remaining > 0)
    {
        const int n = (int) juce::jmin<int64> (kChunk, remaining);
        buffer.clear();
        reader->read (&buffer, 0, n, (int64) (reader->lengthInSamples - remaining), true, true);
        meter.Process (buffer, n);
        remaining -= n;
    }

    return meter.Finish();
}

//==============================================================================
double GainToReachLoudness (const LoudnessResult& measured,
                            double target_lufs, double tp_ceiling,
                            double& out_lufs, double& out_tp)
{
    out_lufs = measured.integrated_lufs;
    out_tp = measured.true_peak_dbtp;
    if (! measured.valid)
        return 1.0;

    const double lufs_gain_db = target_lufs - measured.integrated_lufs;
    double gain = std::pow (10.0, lufs_gain_db / 20.0);

    // 只做线性增益：如果按目标缩放会把真峰值顶破上限，就退到"真峰值刚好等于上限"。
    const double projected_tp = measured.true_peak_dbtp + juce::Decibels::gainToDecibels (gain);
    if (projected_tp > tp_ceiling)
        gain = std::pow (10.0, (tp_ceiling - measured.true_peak_dbtp) / 20.0);

    out_lufs = measured.integrated_lufs + juce::Decibels::gainToDecibels (gain);
    out_tp = measured.true_peak_dbtp + juce::Decibels::gainToDecibels (gain);
    return gain;
}

} // namespace august
