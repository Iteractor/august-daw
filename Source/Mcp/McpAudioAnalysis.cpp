#include "McpAudioAnalysis.h"

#include <cmath>
#include <vector>

namespace august::analysis
{

namespace
{
constexpr double kPi = 3.14159265358979323846;

//==============================================================================
// RBJ biquad（直接型 I，单精度够用；只在消息线程跑，不涉音频线程）。
struct Biquad
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;

    void Reset() { x1 = x2 = y1 = y2 = 0.0; }

    float Process (float input) noexcept
    {
        const double x = (double) input;
        const double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1; x1 = x;
        y2 = y1; y1 = y;
        return (float) y;
    }

    // 高通（BS.1770 第二级用 Q≈0.5）
    static Biquad HighPass (double sample_rate, double freq, double q)
    {
        Biquad bq;
        const double w0 = 2.0 * kPi * freq / sample_rate;
        const double cosw = std::cos (w0);
        const double alpha = std::sin (w0) / (2.0 * q);

        const double a0 = 1.0 + alpha;
        bq.b0 = (1.0 + cosw) / 2.0 / a0;
        bq.b1 = -(1.0 + cosw) / a0;
        bq.b2 = (1.0 + cosw) / 2.0 / a0;
        bq.a1 = -2.0 * cosw / a0;
        bq.a2 = (1.0 - alpha) / a0;
        return bq;
    }

    // 高频搁架（BS.1770 第一级 ≈ +4dB @ 1.5kHz）
    static Biquad HighShelf (double sample_rate, double freq, double gain_db)
    {
        Biquad bq;
        const double A = std::pow (10.0, gain_db / 40.0);
        const double w0 = 2.0 * kPi * freq / sample_rate;
        const double cosw = std::cos (w0);
        const double sinw = std::sin (w0);
        const double alpha = sinw / 2.0 * std::sqrt ((A + 1.0 / A) * (1.0 / 1.0 - 1.0) + 2.0);
        const double two_sqrtA_alpha = 2.0 * std::sqrt (A) * alpha;

        const double a0 = (A + 1.0) - (A - 1.0) * cosw + two_sqrtA_alpha;
        bq.b0 = A * ((A + 1.0) + (A - 1.0) * cosw + two_sqrtA_alpha) / a0;
        bq.b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cosw) / a0;
        bq.b2 = A * ((A + 1.0) + (A - 1.0) * cosw - two_sqrtA_alpha) / a0;
        bq.a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cosw) / a0;
        bq.a2 = ((A + 1.0) - (A - 1.0) * cosw - two_sqrtA_alpha) / a0;
        return bq;
    }
};

// 单声道混合（分析只需要一个声道；取 L/R 平均比取单边稳）。
std::vector<float> ToMono (const juce::AudioBuffer<float>& buffer)
{
    const int channels = buffer.getNumChannels();
    const int samples = buffer.getNumSamples();
    if (channels <= 0 || samples <= 0)
        return {};

    std::vector<float> mono ((size_t) samples, 0.0f);
    for (int c = 0; c < channels; ++c)
    {
        const auto* src = buffer.getReadPointer (c);
        for (int i = 0; i < samples; ++i)
            mono[(size_t) i] += src[i];
    }
    const float scale = 1.0f / (float) channels;
    for (auto& v : mono)
        v *= scale;
    return mono;
}

} // namespace

//==============================================================================
juce::String PitchClassName (int pitch_class)
{
    static const char* names[12] = { "C", "C#", "D", "D#", "E", "F",
                                     "F#", "G", "G#", "A", "A#", "B" };
    if (pitch_class < 0 || pitch_class > 11)
        return {};
    return names[pitch_class];
}

//==============================================================================
LoudnessResult MeasureLoudness (const juce::AudioBuffer<float>& buffer, double sample_rate)
{
    LoudnessResult result;
    if (sample_rate <= 0.0 || buffer.getNumChannels() <= 0 || buffer.getNumSamples() <= 0)
        return result;

    result.seconds = (double) buffer.getNumSamples() / sample_rate;

    // ① 原始峰值 / RMS / 削顶 / 直流
    double sum_sq = 0.0;
    double dc_sum = 0.0;
    double peak = 0.0;
    juce::int64 clipped = 0;
    juce::int64 count = 0;

    for (int c = 0; c < buffer.getNumChannels(); ++c)
    {
        const auto* data = buffer.getReadPointer (c);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const double v = (double) data[i];
            peak = juce::jmax (peak, std::fabs (v));
            sum_sq += v * v;
            dc_sum += v;
            if (std::fabs (v) >= 0.999)
                ++clipped;
            ++count;
        }
    }

    if (count > 0)
    {
        result.peak = peak;
        result.rms = std::sqrt (sum_sq / (double) count);
        result.dc_offset = dc_sum / (double) count;
        result.clipped_percent = 100.0 * (double) clipped / (double) count;
    }

    result.silent = result.peak < 1.0e-4;
    if (result.rms > 1.0e-9)
        result.crest_db = 20.0 * std::log10 (juce::jmax (1.0e-9, result.peak / result.rms));

    if (result.silent)
    {
        result.lufs_approx = -100.0;
        return result;
    }

    // ② K 加权（BS.1770 两级）→ 近似 LUFS
    auto mono = ToMono (buffer);
    if (mono.empty())
        return result;

    Biquad shelf = Biquad::HighShelf (sample_rate, 1500.0, 4.0);
    Biquad hp = Biquad::HighPass (sample_rate, 38.0, 0.5);

    double weighted_sum_sq = 0.0;
    for (auto& sample : mono)
    {
        const float s1 = shelf.Process (sample);
        const float s2 = hp.Process (s1);
        weighted_sum_sq += (double) s2 * (double) s2;
    }

    const double mean_sq = weighted_sum_sq / (double) mono.size();
    result.lufs_approx = mean_sq > 1.0e-12
                             ? -0.691 + 10.0 * std::log10 (mean_sq)
                             : -100.0;
    return result;
}

//==============================================================================
SpectrumResult MeasureSpectrum (const juce::AudioBuffer<float>& buffer, double sample_rate)
{
    SpectrumResult result;
    if (sample_rate <= 0.0 || buffer.getNumSamples() < 64)
        return result;

    const auto mono = ToMono (buffer);
    if (mono.empty())
        return result;

    constexpr int kOrder = 11;                 // 2048
    constexpr int kFftSize = 1 << kOrder;
    const int half = kFftSize / 2;

    juce::dsp::FFT fft (kOrder);
    std::vector<float> window ((size_t) kFftSize, 0.0f);
    for (int i = 0; i < kFftSize; ++i)
        window[(size_t) i] = 0.5f - 0.5f * std::cos (2.0f * juce::MathConstants<float>::pi
                                                    * (float) i / (float) kFftSize);

    std::array<double, 5> band_energy { 0, 0, 0, 0, 0 };
    double centroid_num = 0.0;
    double centroid_den = 0.0;

    const int hop = kFftSize / 2;
    std::vector<float> fft_data ((size_t) kFftSize * 2, 0.0f);

    for (int start = 0; start + kFftSize <= (int) mono.size(); start += hop)
    {
        std::fill (fft_data.begin(), fft_data.end(), 0.0f);
        for (int i = 0; i < kFftSize; ++i)
            fft_data[(size_t) i] = mono[(size_t) (start + i)] * window[(size_t) i];

        fft.performFrequencyOnlyForwardTransform (fft_data.data());

        for (int bin = 1; bin < half; ++bin)
        {
            const double freq = (double) bin * sample_rate / (double) kFftSize;
            const double mag = (double) fft_data[(size_t) bin];
            const double energy = mag * mag;

            int band = 0;
            if (freq < 200.0)
                band = 0;                       // 低频
            else if (freq < 800.0)
                band = 1;                       // 中低
            else if (freq < 2500.0)
                band = 2;                       // 中
            else if (freq < 6000.0)
                band = 3;                       // 中高
            else
                band = 4;                       // 高频

            band_energy[(size_t) band] += energy;
            centroid_num += freq * mag;
            centroid_den += mag;
        }
    }

    double total = 0.0;
    for (const double e : band_energy)
        total += e;

    if (total <= 1.0e-12)
        return result;

    for (size_t i = 0; i < band_energy.size(); ++i)
        result.band_ratio[i] = band_energy[i] / total;

    if (centroid_den > 1.0e-12)
        result.centroid_hz = centroid_num / centroid_den;

    result.valid = true;
    return result;
}

//==============================================================================
KeyResult DetectKey (const juce::AudioBuffer<float>& buffer, double sample_rate)
{
    KeyResult result;
    if (sample_rate <= 0.0 || buffer.getNumSamples() < 256)
        return result;

    const auto mono = ToMono (buffer);
    if (mono.empty())
        return result;

    constexpr int kOrder = 12;                 // 4096：频率分辨率 ~10Hz @44.1k
    constexpr int kFftSize = 1 << kOrder;
    const int half = kFftSize / 2;

    juce::dsp::FFT fft (kOrder);
    std::vector<float> window ((size_t) kFftSize, 0.0f);
    for (int i = 0; i < kFftSize; ++i)
        window[(size_t) i] = 0.5f - 0.5f * std::cos (2.0f * juce::MathConstants<float>::pi
                                                    * (float) i / (float) kFftSize);

    std::array<double, 12> chroma { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    std::vector<float> fft_data ((size_t) kFftSize * 2, 0.0f);

    double total_weight = 0.0;
    const int hop = kFftSize / 2;

    for (int start = 0; start + kFftSize <= (int) mono.size(); start += hop)
    {
        std::fill (fft_data.begin(), fft_data.end(), 0.0f);
        for (int i = 0; i < kFftSize; ++i)
            fft_data[(size_t) i] = mono[(size_t) (start + i)] * window[(size_t) i];

        fft.performFrequencyOnlyForwardTransform (fft_data.data());

        for (int bin = 1; bin < half; ++bin)
        {
            const double freq = (double) bin * sample_rate / (double) kFftSize;
            if (freq < 65.0 || freq > 2000.0)
                continue;   // 只看有明确音高的中低频段（避免泛音/噪声污染）

            const double mag = (double) fft_data[(size_t) bin];
            if (mag <= 0.0)
                continue;

            const double midi = 69.0 + 12.0 * std::log2 (freq / 440.0);
            const int pitch_class = ((int) std::lround (midi)) % 12;
            const int pc = pitch_class < 0 ? pitch_class + 12 : pitch_class;

            chroma[(size_t) pc] += mag;
            total_weight += mag;
        }
    }

    if (total_weight <= 1.0e-9)
        return result;

    for (auto& v : chroma)
        v /= total_weight;
    result.chroma = chroma;

    // Krumhansl-Kessler 调性剖面
    static const double kMajor[12] = { 6.35, 2.23, 3.48, 2.33, 4.38, 4.09,
                                       2.52, 5.19, 2.39, 3.66, 2.29, 2.88 };
    static const double kMinor[12] = { 6.33, 2.68, 3.52, 5.38, 2.60, 3.53,
                                       2.54, 4.75, 3.98, 2.69, 3.34, 3.17 };

    auto correlate = [] (const std::array<double, 12>& a, const double* profile, int rotate)
    {
        // 皮尔逊相关：先各自去均值，再归一化点积。
        double mean_a = 0.0, mean_b = 0.0;
        for (int i = 0; i < 12; ++i)
        {
            mean_a += a[(size_t) i];
            mean_b += profile[i];
        }
        mean_a /= 12.0;
        mean_b /= 12.0;

        double num = 0.0, den_a = 0.0, den_b = 0.0;
        for (int i = 0; i < 12; ++i)
        {
            const double av = a[(size_t) i] - mean_a;
            // ★ 旋转方向：根音为 root 时，音级 i 对应剖面里的 (i - root)。
            //   写成 (i + root) 会匹配到"下方五度"的调（踩过：440Hz 被判成 D# minor）。
            const double bv = profile[((i - rotate) % 12 + 12) % 12] - mean_b;
            num += av * bv;
            den_a += av * av;
            den_b += bv * bv;
        }
        if (den_a <= 1.0e-12 || den_b <= 1.0e-12)
            return 0.0;
        return num / std::sqrt (den_a * den_b);
    };

    double best = -2.0;
    double second = -2.0;
    int best_root = -1;
    bool best_minor = false;

    for (int root = 0; root < 12; ++root)
    {
        for (int mode = 0; mode < 2; ++mode)
        {
            const double score = correlate (chroma, mode == 0 ? kMajor : kMinor, root);
            if (score > best)
            {
                second = best;
                best = score;
                best_root = root;
                best_minor = (mode == 1);
            }
            else if (score > second)
            {
                second = score;
            }
        }
    }

    if (best_root < 0)
        return result;

    result.root = best_root;
    result.minor = best_minor;
    result.name = PitchClassName (best_root) + (best_minor ? " minor" : " major");
    // 置信度：最佳与次佳的差距（都归一到 0..1 附近）。
    result.confidence = juce::jlimit (0.0, 1.0, best - juce::jmax (0.0, second));
    result.valid = true;
    return result;
}

} // namespace august::analysis
