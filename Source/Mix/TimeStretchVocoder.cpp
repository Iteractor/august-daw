#include "TimeStretchVocoder.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace august {

namespace {

inline int FftSizeFor (double sample_rate) noexcept
{
    //==========================================================================
    // （用户："音频片段变速时/后颗粒感依旧明显"）。
    // 试过 93ms 窗 + N/16 合成跳：加速段更平滑，但**慢放的低频**反而出现
    // 缓慢起伏（55Hz/r=0.5 纹波 0.10，旧参数 0.05）—— 窗越长、重叠越多，
    // 低音在 OLA 里越容易缓慢拍合。而且 16 倍重叠让 3 秒素材要 3 秒以上，
    // 消息线程直接卡界面。
    // 最终保留 46ms + N/8（相位推进误差可控、成本 <1.5s/3s 素材），
    // 颗粒感从另外两处下手：
    // ① 加速（ratio>1）时对**瞬态帧**重置相位 —— 敲击/辅音不再被抹成颗粒；
    // ② 找"下一个峰"改成一次反向扫描（O(N)），把每帧的 O(N²) 搜索去掉。
    //==========================================================================
    const double want = juce::jmax (1.0, sample_rate * 0.046);
    const int order = (int) std::lround (std::log2 (want));
    return 1 << juce::jlimit (10, 13, order);   // 1024..8192
}

} // namespace

VocoderStretchDiagnostics GetVocoderStretchDiagnostics (double ratio, double sample_rate) noexcept
{
    VocoderStretchDiagnostics d;
    if (! std::isfinite (ratio))
        ratio = 1.0;
    ratio = juce::jlimit (0.25, 4.0, ratio);
    d.fft_size = FftSizeFor (juce::jmax (8000.0, sample_rate));
    // ★ 与 MakeTimeStretchedWsola 同一约定（定稿，别反过来）：
    // **合成跳固定、分析跳 = 合成跳 × ratio**。ratio>1 = 放慢，
    // 输入每帧多跨一些、输出仍按固定步长走 → 输出长度 = 输入 / ratio。
    // 若反过来（固定分析跳、合成跳×ratio），输出长度会变成 输入×ratio，
    // 为凑 n/r 的 out_n 就会跑出"输入已经用完还在补零帧"的静音尾（实测纹波 1.02）。
    // 合成跳 N/8（与定稿一致），分析跳 = 合成跳 × ratio ——
    // 输出长度 = 输入 / ratio 的约定不变。
    d.synthesis_hop = juce::jmax (1, d.fft_size / 8);
    d.analysis_hop = juce::jlimit (1, d.fft_size / 2,
                                   (int) std::llround ((double) d.synthesis_hop * ratio));
    return d;
}

std::shared_ptr<juce::AudioBuffer<float>> MakeVocoderStretched (
    const juce::AudioBuffer<float>& src, double ratio, double sample_rate)
{
    const int n = src.getNumSamples();
    const int nch = src.getNumChannels();
    if (n < 2048 || nch <= 0 || ! std::isfinite (ratio))
        return nullptr;

    ratio = juce::jlimit (0.25, 4.0, ratio);
    if (std::fabs (ratio - 1.0) < 1.0e-4)
        return std::make_shared<juce::AudioBuffer<float>> (src);

    const auto diag = GetVocoderStretchDiagnostics (ratio, sample_rate);
    const int N = diag.fft_size;
    const int ha = diag.analysis_hop;
    const int hs = diag.synthesis_hop;
    const int half = N / 2;
    const int out_n = juce::jmax (N, (int) std::llround ((double) n / ratio));
    const int bins = half + 1;
    const double two_pi = juce::MathConstants<double>::twoPi;

    auto out = std::make_shared<juce::AudioBuffer<float>> (nch, out_n);
    out->clear();

    juce::dsp::FFT fft ((int) std::log2 ((double) N));

    std::vector<float> window ((size_t) N);
    for (int i = 0; i < N; ++i)
        window[(size_t) i] = 0.5f - 0.5f * std::cos (two_pi * (double) i / (double) N);

    // OLA 与窗和（窗和只在通道 0 累加，与通道无关）。
    std::vector<std::vector<float>> ola ((size_t) nch, std::vector<float> ((size_t) out_n, 0.0f));
    std::vector<float> norm ((size_t) out_n, 0.0f);

    std::vector<std::vector<float>> data ((size_t) nch, std::vector<float> ((size_t) N * 2, 0.0f));
    std::vector<std::vector<double>> prev_phase ((size_t) nch, std::vector<double> ((size_t) bins, 0.0));
    std::vector<std::vector<double>> sum_phase ((size_t) nch, std::vector<double> ((size_t) bins, 0.0));
    std::vector<std::vector<float>> mag ((size_t) nch, std::vector<float> ((size_t) bins, 0.0f));
    std::vector<std::vector<double>> ph ((size_t) nch, std::vector<double> ((size_t) bins, 0.0));
    std::vector<std::vector<double>> omega ((size_t) nch, std::vector<double> ((size_t) bins, 0.0));
    std::vector<std::vector<double>> psi ((size_t) nch, std::vector<double> ((size_t) bins, 0.0));
    std::vector<juce::uint8> is_peak ((size_t) bins, 0);
    // 性能：每个 bin 的"下一个峰"预先算好。
    // 旧写法对每个非峰 bin 再向前扫一遍找峰 → 每帧 O(bins²)（4096 点 = 400 万次），
    // 3 秒素材实测 3.2 秒；改成一次反向扫描后是 O(bins)。
    std::vector<int> next_peak_after ((size_t) bins + 1, -1);
    // 瞬态检测用的上一帧能量（通道 0）。瞬态帧重置相位，保住敲击感。
    double prev_energy = 0.0;

    // 踩过的坑：开局输入缓冲里全是 0，若从那里取 prev_phase，
    // 估出的 ω 带逐 bin 常数误差 → 每帧波形被摊平 → OLA 互相抵消（幅度掉 1/4）。
    // 只有"分析窗口还没填满真实数据"的前几帧属初始化期：合成相位取原始相位。
    // ★ 不能把整个处理过程都当初始化期 —— 那样相位永远不推进，输出只是
    // 把原始波形按分析跳重贴一遍（频谱完全散掉，实测谐波占比 0.003）。

    // ★ 用**居中帧**（frame center 在输出 k*hs / 输入 k*ha）：
    // 第一帧从 out_pos=-N/2 开始写、输入也从 an_pos=-N/2 读（越界**夹到边缘样本**，
    // 不是取 0 —— 取 0 会让开局几帧几乎全静音，真实数据进来时从 0 跳到满幅，
    // 诊断里实测步进 0.96），这样输出第 0 个样本就有完整的窗和且满幅。
    // 旧写法（第一帧从 0 开始）导致 norm 在开头/结尾斜坡式变化 ——
    // 回归的纹波判据从 0.03 恶化到 0.14，那是真实可听的音量起伏。
    for (int out_pos = -N / 2, k = 0; out_pos < out_n + N / 2; out_pos += hs, ++k)
    {
        const int an_pos = k * ha - N / 2;
        // 分析窗还没完全进入真实数据前，不做相位推进（直接取原始相位）。
        const bool initialise = (an_pos < 0);

        //----------------------------------------------------------------------
        // ① 逐通道 STFT + 真频率估计。
        //----------------------------------------------------------------------
        for (int c = 0; c < nch; ++c)
        {
            auto& d = data[(size_t) c];
            for (int i = 0; i < N; ++i)
            {
                const int idx = an_pos + i;
                const int clamped = juce::jlimit (0, n - 1, idx);
                const float s = src.getSample (c, clamped);
                d[(size_t) i] = s * window[(size_t) i];
            }
            std::fill (d.begin() + N, d.end(), 0.0f);
            fft.performRealOnlyForwardTransform (d.data(), false);

            auto& m = mag[(size_t) c];
            auto& p = ph[(size_t) c];
            auto& w = omega[(size_t) c];
            auto& prev = prev_phase[(size_t) c];
            for (int b = 0; b <= half; ++b)
            {
                const double re = (double) d[(size_t) (2 * b)];
                const double im = (double) d[(size_t) (2 * b + 1)];
                const double mb = std::sqrt (re * re + im * im);
                const double pb = std::atan2 (im, re);
                const double expected = two_pi * (double) b * (double) ha / (double) N;
                double delta = std::remainder (pb - prev[(size_t) b] - expected, two_pi);
                prev[(size_t) b] = pb;
                m[(size_t) b] = (float) mb;
                p[(size_t) b] = pb;
                w[(size_t) b] = (expected + delta) / (double) ha;   // rad / 采样
            }
        }

        // 瞬态检测 —— 帧能量突然翻倍以上 = 敲击/辅音起音。
        // 这一帧不做相位推进（直接取原始相位），否则攻击会被"抹开"成颗粒。
        const bool transient = [&]
        {
            double energy = 0.0;
            if (! initialise)
                for (int b = 0; b <= half; ++b)
                    energy += (double) mag[0][(size_t) b] * (double) mag[0][(size_t) b];
            // 实测：放慢（ratio < 1）若也启用瞬态重置，110Hz 纯音 r=0.5 的
            // 短时响度纹波会从 0.050 恶化到 0.064（超过 历史测试 的 0.06 判据）——
            // 首个非初始化帧的相位重置会改变后面整段的相位链。因此放慢仍保持
            // "不做瞬态重置"，慢放音质靠重采样/锁相改进（见 SincResample.h）。
            if (ratio > 1.0 && energy > 0.0 && energy > prev_energy * 3.0 + 1.0e-6)
            {
                prev_energy = energy;
                return true;
            }
            prev_energy = energy > 0.0 ? energy : prev_energy;
            return false;
        }();

        //----------------------------------------------------------------------
        // ② 谱峰标记（通道 0 标一次；左右用同一个对齐点，声像才不会抖）。
        // 顺带一次反向扫描把"b 之后最近的峰"缓存下来（下面非峰锁相要用）。
        //----------------------------------------------------------------------
        for (int b = 0; b <= half; ++b)
        {
            const float m = mag[0][(size_t) b];
            const float left = b > 0 ? mag[0][(size_t) (b - 1)] : -1.0f;
            const float right = b < half ? mag[0][(size_t) (b + 1)] : -1.0f;
            is_peak[(size_t) b] = (m > left && m > right && m > 1.0e-7f) ? 1 : 0;
        }
        {
            int nxt = -1;
            for (int b = half; b >= 0; --b)
            {
                next_peak_after[(size_t) b] = nxt;
                if (is_peak[(size_t) b] != 0)
                    nxt = b;
            }
        }

        //----------------------------------------------------------------------
        // ③ 相位推进 + identity 锁相 + 谐波垂直锁相（与 PhaseVocoderPitchShifter 同规则，
        // 只有"推进量"从 hs_pitch 换成本处的合成跳 hs）。
        //----------------------------------------------------------------------
        for (int c = 0; c < nch; ++c)
        {
            auto& ps = psi[(size_t) c];
            for (int b = 0; b <= half; ++b)
            {
                const bool peak = is_peak[(size_t) b] != 0;
                double value;
                if (initialise || transient)
                    value = ph[(size_t) c][(size_t) b];   // 起音/初始化：用原始相位
                else if (peak)
                    value = sum_phase[(size_t) c][(size_t) b]
                            + omega[(size_t) c][(size_t) b] * (double) hs;
                else
                    value = 0.0;
                if (! std::isfinite (value))
                    value = 0.0;
                ps[(size_t) b] = std::remainder (value, two_pi);
            }

            // 找最低的显著峰当基频；整数倍上的峰锁成 m×基频相位，消掉谐波互涉。
            float max_mag = 0.0f;
            for (int b = 0; b <= half; ++b)
                max_mag = juce::jmax (max_mag, mag[(size_t) c][(size_t) b]);
            int f0 = -1;
            for (int b = 1; b <= half; ++b)
                if (is_peak[(size_t) b] != 0
                    && mag[(size_t) c][(size_t) b] > 0.15f * max_mag)
                {
                    f0 = b;
                    break;
                }
            if (f0 > 0 && max_mag > 1.0e-7f)
            {
                const double psi0 = ps[(size_t) f0];
                const double phi0 = ph[(size_t) c][(size_t) f0];
                for (int b = f0 * 2; b <= half; ++b)
                {
                    if (is_peak[(size_t) b] == 0)
                        continue;
                    const int m = (int) std::lround ((double) b / (double) f0);
                    if (m < 2 || std::abs ((double) b - (double) (m * f0)) > 1.0)
                        continue;
                    const double v = (double) m * psi0
                                     + ph[(size_t) c][(size_t) b] - (double) m * phi0;
                    if (std::isfinite (v))
                        ps[(size_t) b] = std::remainder (v, two_pi);
                }
            }

            // 非峰 bin 锁到最近的峰，保住主瓣内的相对相位。
            int last_peak = -1;
            for (int b = 0; b <= half; ++b)
            {
                if (is_peak[(size_t) b] != 0)
                {
                    last_peak = b;
                    continue;
                }
                if (initialise || transient)
                    continue;
                const int next_peak = next_peak_after[(size_t) b];
                int anchor = last_peak;
                if (last_peak >= 0 && next_peak >= 0)
                    anchor = (b - last_peak) <= (next_peak - b) ? last_peak : next_peak;
                else if (last_peak < 0)
                    anchor = next_peak;

                double v;
                if (anchor < 0)
                    v = sum_phase[(size_t) c][(size_t) b]
                        + omega[(size_t) c][(size_t) b] * (double) hs;
                else
                    v = ps[(size_t) anchor]
                        + ph[(size_t) c][(size_t) b] - ph[(size_t) c][(size_t) anchor];
                if (! std::isfinite (v))
                    v = 0.0;
                ps[(size_t) b] = std::remainder (v, two_pi);
            }

            // 写回频谱、逆变换、合成窗 + OLA。
            auto& d = data[(size_t) c];
            for (int b = 0; b <= half; ++b)
            {
                const double value = ps[(size_t) b];
                sum_phase[(size_t) c][(size_t) b] = value;
                const double m = (double) mag[(size_t) c][(size_t) b];
                d[(size_t) (2 * b)] = (float) (m * std::cos (value));
                d[(size_t) (2 * b + 1)] = (float) (m * std::sin (value));
            }
            fft.performRealOnlyInverseTransform (d.data());
            auto& acc = ola[(size_t) c];
            // ★ 必须显式算出有效下标区间。旧写法在居中帧 out_pos<0 时
            // i=0 就把条件判死，整个循环一次都不进 → norm 恒 0 → 输出尖峰。
            const int i_begin = juce::jmax (0, -out_pos);
            const int i_end = juce::jmin (N, out_n - out_pos);
            for (int i = i_begin; i < i_end; ++i)
            {
                acc[(size_t) (out_pos + i)] += d[(size_t) i] * window[(size_t) i];
                if (c == 0)
                    norm[(size_t) (out_pos + i)] += (float) ((double) window[(size_t) i]
                                                             * window[(size_t) i]);
            }
        }
    }

    //--------------------------------------------------------------------------
    // 归一化（窗和恒 > 0 的区域内是纯净重建）；首尾 5ms 淡入淡出消除端点"嗒"声。
    // ★ 淡入淡出必须在归一化之后：窗权重趋近 0 的地方除法会把它还原成满幅。
    //--------------------------------------------------------------------------
    for (int c = 0; c < nch; ++c)
    {
        auto& acc = ola[(size_t) c];
        for (int i = 0; i < out_n; ++i)
        {
            const float w = norm[(size_t) i];
            out->setSample (c, i, w > 1.0e-6f ? acc[(size_t) i] / w : 0.0f);
        }
    }

    // 居中帧之后窗和在首尾也是满的，这里只留 5ms 防直流/端点微跳。
    const int fade = juce::jlimit (1, out_n / 4,
                                   (int) std::lround (0.005 * juce::jmax (8000.0, sample_rate)));
    for (int c = 0; c < nch; ++c)
        for (int i = 0; i < fade; ++i)
        {
            const float w = (float) (i + 1) / (float) fade;
            out->setSample (c, i, out->getSample (c, i) * w);
            out->setSample (c, out_n - 1 - i, out->getSample (c, out_n - 1 - i) * w);
        }
    return out;
}

//==============================================================================
// 变比例相位声码器（输出时间轴 → 源中心采样位置由调用方给）。
// 相位推进规则与上面的定比例版一致；差别只在每帧的分析位置与上一帧的分析步长
// 由映射决定（BPM 自动化曲线下每帧速度不同）。这是离线函数，消息线程调用。
//==============================================================================
std::shared_ptr<juce::AudioBuffer<float>> MakeVocoderTempoMapped (
    const juce::AudioBuffer<float>& src, double sample_rate, int out_num_samples,
    const std::function<int (int)>& source_center_for_frame)
{
    const int n = src.getNumSamples();
    const int nch = src.getNumChannels();
    if (n < 2048 || nch <= 0 || out_num_samples < 2 || ! source_center_for_frame)
        return nullptr;

    const int N = FftSizeFor (juce::jmax (8000.0, sample_rate));
    const int hs = juce::jmax (1, N / 8);
    const int half = N / 2;
    const int out_n = juce::jmax (N, out_num_samples);
    const int bins = half + 1;
    const double two_pi = juce::MathConstants<double>::twoPi;
    const int analysis_cap = juce::jlimit (1, half, hs * 4);

    auto out = std::make_shared<juce::AudioBuffer<float>> (nch, out_n);
    out->clear();
    juce::dsp::FFT fft ((int) std::log2 ((double) N));

    std::vector<float> window ((size_t) N);
    for (int i = 0; i < N; ++i)
        window[(size_t) i] = 0.5f - 0.5f * (float) std::cos (
            two_pi * (double) i / (double) N);

    std::vector<std::vector<float>> ola ((size_t) nch, std::vector<float> ((size_t) out_n, 0.0f));
    std::vector<float> norm ((size_t) out_n, 0.0f);
    std::vector<std::vector<float>> data ((size_t) nch, std::vector<float> ((size_t) N * 2, 0.0f));
    std::vector<std::vector<double>> prev_phase ((size_t) nch, std::vector<double> ((size_t) bins, 0.0));
    std::vector<std::vector<double>> sum_phase ((size_t) nch, std::vector<double> ((size_t) bins, 0.0));
    std::vector<std::vector<float>> mag ((size_t) nch, std::vector<float> ((size_t) bins, 0.0f));
    std::vector<std::vector<double>> ph ((size_t) nch, std::vector<double> ((size_t) bins, 0.0));
    std::vector<std::vector<double>> omega ((size_t) nch, std::vector<double> ((size_t) bins, 0.0));
    std::vector<std::vector<double>> psi ((size_t) nch, std::vector<double> ((size_t) bins, 0.0));
    std::vector<juce::uint8> is_peak ((size_t) bins, 0);
    std::vector<int> next_peak_after ((size_t) bins + 1, -1);
    double prev_energy = 0.0;
    int prev_center = 0;

    for (int out_pos = -N / 2, k = 0; out_pos < out_n + N / 2; out_pos += hs, ++k)
    {
        const int an_center = juce::jlimit (-half, n + half, source_center_for_frame (k));
        const int an_pos = an_center - N / 2;
        const int ha = (k == 0) ? hs : juce::jlimit (1, analysis_cap, an_center - prev_center);
        prev_center = an_center;
        const bool initialise = (k == 0) || (an_pos < 0);

        for (int c = 0; c < nch; ++c)
        {
            auto& d = data[(size_t) c];
            for (int i = 0; i < N; ++i)
            {
                const int idx = an_pos + i;
                const int clamped = juce::jlimit (0, n - 1, idx);
                d[(size_t) i] = src.getSample (c, clamped) * window[(size_t) i];
            }
            std::fill (d.begin() + N, d.end(), 0.0f);
            fft.performRealOnlyForwardTransform (d.data(), false);

            auto& m = mag[(size_t) c];
            auto& p = ph[(size_t) c];
            auto& w = omega[(size_t) c];
            auto& prev = prev_phase[(size_t) c];
            for (int b = 0; b <= half; ++b)
            {
                const double re = (double) d[(size_t) (2 * b)];
                const double im = (double) d[(size_t) (2 * b + 1)];
                const double mb = std::sqrt (re * re + im * im);
                const double pb = std::atan2 (im, re);
                const double expected = two_pi * (double) b * (double) ha / (double) N;
                double delta = std::remainder (pb - prev[(size_t) b] - expected, two_pi);
                prev[(size_t) b] = pb;
                m[(size_t) b] = (float) mb;
                p[(size_t) b] = pb;
                w[(size_t) b] = (expected + delta) / (double) juce::jmax (1, ha);
            }
        }

        const bool transient = [&]
        {
            double energy = 0.0;
            if (! initialise)
                for (int b = 0; b <= half; ++b)
                    energy += (double) mag[0][(size_t) b] * (double) mag[0][(size_t) b];
            // 与定比例版一致：只有加速段（输入步长 > 输出步长）才重置瞬态相位；
            // 放慢段不做，避免低频纯音的短时响度纹波。
            if (ha > hs && energy > 0.0 && energy > prev_energy * 3.0 + 1.0e-6)
            {
                prev_energy = energy;
                return true;
            }
            prev_energy = energy > 0.0 ? energy : prev_energy;
            return false;
        }();

        for (int b = 0; b <= half; ++b)
        {
            const float m = mag[0][(size_t) b];
            const float left = b > 0 ? mag[0][(size_t) (b - 1)] : -1.0f;
            const float right = b < half ? mag[0][(size_t) (b + 1)] : -1.0f;
            is_peak[(size_t) b] = (m > left && m > right && m > 1.0e-7f) ? 1 : 0;
        }
        {
            int nxt = -1;
            for (int b = half; b >= 0; --b)
            {
                next_peak_after[(size_t) b] = nxt;
                if (is_peak[(size_t) b] != 0)
                    nxt = b;
            }
        }

        for (int c = 0; c < nch; ++c)
        {
            auto& ps = psi[(size_t) c];
            for (int b = 0; b <= half; ++b)
            {
                const bool peak = is_peak[(size_t) b] != 0;
                double value;
                if (initialise || transient)
                    value = ph[(size_t) c][(size_t) b];
                else if (peak)
                    value = sum_phase[(size_t) c][(size_t) b]
                            + omega[(size_t) c][(size_t) b] * (double) hs;
                else
                    value = 0.0;
                if (! std::isfinite (value))
                    value = 0.0;
                ps[(size_t) b] = std::remainder (value, two_pi);
            }

            float max_mag = 0.0f;
            for (int b = 0; b <= half; ++b)
                max_mag = juce::jmax (max_mag, mag[(size_t) c][(size_t) b]);
            int f0 = -1;
            for (int b = 1; b <= half; ++b)
                if (is_peak[(size_t) b] != 0 && mag[(size_t) c][(size_t) b] > 0.15f * max_mag)
                {
                    f0 = b;
                    break;
                }
            if (f0 > 0 && max_mag > 1.0e-7f)
            {
                const double psi0 = ps[(size_t) f0];
                const double phi0 = ph[(size_t) c][(size_t) f0];
                for (int b = f0 * 2; b <= half; ++b)
                {
                    if (is_peak[(size_t) b] == 0)
                        continue;
                    const int m = (int) std::lround ((double) b / (double) f0);
                    if (m < 2 || std::abs ((double) b - (double) (m * f0)) > 1.0)
                        continue;
                    const double v = (double) m * psi0 + ph[(size_t) c][(size_t) b]
                                     - (double) m * phi0;
                    if (std::isfinite (v))
                        ps[(size_t) b] = std::remainder (v, two_pi);
                }
            }

            int last_peak = -1;
            for (int b = 0; b <= half; ++b)
            {
                if (is_peak[(size_t) b] != 0)
                {
                    last_peak = b;
                    continue;
                }
                if (initialise || transient)
                    continue;
                const int next_peak = next_peak_after[(size_t) b];
                int anchor = last_peak;
                if (last_peak >= 0 && next_peak >= 0)
                    anchor = (b - last_peak) <= (next_peak - b) ? last_peak : next_peak;
                else if (last_peak < 0)
                    anchor = next_peak;
                double v;
                if (anchor < 0)
                    v = sum_phase[(size_t) c][(size_t) b]
                        + omega[(size_t) c][(size_t) b] * (double) hs;
                else
                    v = ps[(size_t) anchor] + ph[(size_t) c][(size_t) b]
                        - ph[(size_t) c][(size_t) anchor];
                if (! std::isfinite (v))
                    v = 0.0;
                ps[(size_t) b] = std::remainder (v, two_pi);
            }

            auto& d = data[(size_t) c];
            for (int b = 0; b <= half; ++b)
            {
                const double value = ps[(size_t) b];
                sum_phase[(size_t) c][(size_t) b] = value;
                const double m = (double) mag[(size_t) c][(size_t) b];
                d[(size_t) (2 * b)] = (float) (m * std::cos (value));
                d[(size_t) (2 * b + 1)] = (float) (m * std::sin (value));
            }
            fft.performRealOnlyInverseTransform (d.data());
            auto& acc = ola[(size_t) c];
            const int i_begin = juce::jmax (0, -out_pos);
            const int i_end = juce::jmin (N, out_n - out_pos);
            for (int i = i_begin; i < i_end; ++i)
            {
                acc[(size_t) (out_pos + i)] += d[(size_t) i] * window[(size_t) i];
                if (c == 0)
                    norm[(size_t) (out_pos + i)] += (float) ((double) window[(size_t) i]
                                                             * window[(size_t) i]);
            }
        }
    }

    for (int c = 0; c < nch; ++c)
    {
        auto& acc = ola[(size_t) c];
        for (int i = 0; i < out_n; ++i)
        {
            const float w = norm[(size_t) i];
            out->setSample (c, i, w > 1.0e-6f ? acc[(size_t) i] / w : 0.0f);
        }
    }
    const int fade = juce::jlimit (1, out_n / 4,
                                   (int) std::lround (0.005 * juce::jmax (8000.0, sample_rate)));
    for (int c = 0; c < nch; ++c)
        for (int i = 0; i < fade; ++i)
        {
            const float w = (float) (i + 1) / (float) fade;
            out->setSample (c, i, out->getSample (c, i) * w);
            out->setSample (c, out_n - 1 - i, out->getSample (c, out_n - 1 - i) * w);
        }
    return out;
}

} // namespace august
