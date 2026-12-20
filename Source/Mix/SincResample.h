#pragma once
//==============================================================================
// 第 175 轮（用户："pitch 和变速变调的效果还是怪怪的，音损比太大了"）：
// 高质量重采样内核 —— 16 抽头 Blackman 窗 sinc 插值，降采样时自动把截止频率
// 降到 0.5 / step 做抗混叠低通。
//
// 以前两处都用线性插值：
//   · 磁带式变速变调（片段读指针按倍率重采样）；
//   · 实时变调（相位声码器每帧把伸缩域 hs 个样本重采样成 ha 个）。
// 线性插值在降采样（变快 / 升调）时完全没有抗混叠，会产生折叠回来的高频镜像
// （听起来发刺、发脏）；在升采样（变慢 / 降调）时高频被压低、像蒙了一层布。
// 这两类失真就是"音损比大"的主要来源。
//
// 表按 65 个相位预计算（固定大小数组，音频线程零分配）；Build 只在倍率变化时
// 调一次（升调/变速倍率在块内是常数）。
//==============================================================================
#include <JuceHeader.h>

#include <array>
#include <cmath>

namespace august
{

class SincKernelTable
{
public:
    static constexpr int kTaps = 16;
    static constexpr int kRadius = kTaps / 2;   // 8
    static constexpr int kPhases = 64;

    // step = 源样本 / 输出样本（>1 = 降采样，需要低通；<1 = 升采样）。
    void Build (double step) noexcept
    {
        _step = (step > 0.0 && std::isfinite (step)) ? step : 1.0;
        const double cutoff = _step > 1.0 ? 0.5 / _step : 0.5;
        const double pi = juce::MathConstants<double>::pi;
        const double two_pi = juce::MathConstants<double>::twoPi;
        for (int p = 0; p <= kPhases; ++p)
        {
            const double frac = (double) p / (double) kPhases;
            double sum = 0.0;
            for (int t = 0; t < kTaps; ++t)
            {
                const double x = (double) (t - (kRadius - 1)) - frac;
                double v;
                if (std::abs (x) < 1.0e-9)
                    v = 2.0 * cutoff;
                else
                    v = std::sin (two_pi * cutoff * x) / (pi * x);
                // Blackman 窗（半径 kRadius，-6dB 带宽比矩形窗宽，旁瓣低）。
                const double u = x / (double) kRadius;
                if (std::abs (u) < 1.0)
                    v *= 0.42 + 0.5 * std::cos (pi * u) + 0.08 * std::cos (two_pi * u);
                else
                    v = 0.0;
                _coeff[(size_t) p][(size_t) t] = (float) v;
                sum += v;
            }
            if (std::abs (sum) > 1.0e-9)
                for (int t = 0; t < kTaps; ++t)
                    _coeff[(size_t) p][(size_t) t] =
                        (float) ((double) _coeff[(size_t) p][(size_t) t] / sum);
        }
    }

    // 相位插值后的 16 个权重：out[t] 对应偏移 (t - (kRadius - 1)) 相对整数基址。
    void GetWeights (double frac, float* out) const noexcept
    {
        const double pf = juce::jlimit (0.0, 1.0, frac) * (double) kPhases;
        const int p0 = (int) pf;
        const float a = (float) (pf - (double) p0);
        const float* c0 = _coeff[(size_t) p0].data();
        const float* c1 = _coeff[(size_t) juce::jmin (kPhases, p0 + 1)].data();
        for (int t = 0; t < kTaps; ++t)
            out[t] = c0[t] + (c1[t] - c0[t]) * a;
    }

    // 便捷版：getter(offset) 返回相对整数基址偏移处的源样本。
    template <typename Getter>
    float Sample (double frac, Getter&& get) const noexcept
    {
        float w[kTaps];
        GetWeights (frac, w);
        float y = 0.0f;
        for (int t = 0; t < kTaps; ++t)
            y += get (t - (kRadius - 1)) * w[t];
        return y;
    }

    double GetStep() const noexcept { return _step; }

private:
    double _step = 1.0;
    std::array<std::array<float, kTaps>, kPhases + 1> _coeff {};
};

} // namespace august
