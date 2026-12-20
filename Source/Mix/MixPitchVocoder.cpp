#include "MixPitchVocoder.h"

#include <cmath>
#include <cstring>

namespace august {

namespace {

inline float Sanitize (float v) noexcept
{
    return std::isfinite (v) ? v : 0.0f;
}

// 环形索引（负数/超界都正确）。
inline int Wrap (int value, int size) noexcept
{
    if (size <= 0)
        return 0;
    const int m = value % size;
    return m < 0 ? m + size : m;
}

} // namespace

//==============================================================================
void PhaseVocoderPitchShifter::Prepare (double sample_rate, int samples_per_block)
{
    ignoreUnused (samples_per_block);

    _sample_rate = (std::isfinite (sample_rate) && sample_rate > 0.0) ? sample_rate : 48000.0;

    // 窗长 = 最接近 43ms 的 2 的幂，夹在 [1024, 8192]。
    // （取"最接近"而不是"不小于"：43ms@48k 目标 2064，取最近是 2048 而不是 4096，
    //   延迟少一半。）
    int n = 1024;
    const double want = _sample_rate * kWindowSeconds;
    if (want > 1.0)
    {
        const int order = (int) std::lround (std::log2 (want));
        n = 1 << juce::jlimit (10, 13, order);
    }
    _n = n;
    _half = n / 2;
    _ha = juce::jmax (16, n / kHopDivisor);

    _fft = std::make_unique<juce::dsp::FFT> ((int) std::log2 ((double) n));

    // Hann（周期型）。
    _window.assign ((size_t) n, 0.0f);
    for (int i = 0; i < n; ++i)
        _window[(size_t) i] =
            0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) n);

    const size_t bins = (size_t) _half + 1;
    _bin_is_peak.assign (bins, 0);
    for (int c = 0; c < kMaxChannels; ++c)
    {
        _in_ring[c].assign ((size_t) n, 0.0f);
        _fft_data[c].assign ((size_t) n * 2, 0.0f);
        _prev_phase[c].assign (bins, 0.0);
        _sum_phase[c].assign (bins, 0.0);
        _ola[c].assign ((size_t) n, 0.0f);
        _bin_mag[c].assign (bins, 0.0f);
        _bin_ph[c].assign (bins, 0.0);
        _bin_omega[c].assign (bins, 0.0);
        _bin_psi[c].assign (bins, 0.0);
    }
    _norm.assign ((size_t) n, 0.0f);

    // 延迟线：预置 _latency 个零，使"输出与输入等长"（多出来的就是算法延迟）。
    // 生产量恒为 Ha/（每 Ha 个输入），消费恒为 1/采样 → 余量有界。
    _latency = n + 2 * _ha;
    _out_size = _latency + 2 * _ha + 8;
    for (int c = 0; c < kMaxChannels; ++c)
        _out_ring[c].assign ((size_t) _out_size, 0.0f);

    _hs = _ha;
    _ratio = 1.0;
    _bypass = true;
    _resample_kernel.Build (1.0);
    _kernel_step = 1.0;

    Reset();
    _prepared = true;
}

void PhaseVocoderPitchShifter::Reset() noexcept
{
    if (_fft == nullptr)
        return;

    for (int c = 0; c < kMaxChannels; ++c)
    {
        std::fill (_in_ring[c].begin(), _in_ring[c].end(), 0.0f);
        std::fill (_fft_data[c].begin(), _fft_data[c].end(), 0.0f);
        std::fill (_prev_phase[c].begin(), _prev_phase[c].end(), 0.0);
        std::fill (_sum_phase[c].begin(), _sum_phase[c].end(), 0.0);
        std::fill (_ola[c].begin(), _ola[c].end(), 0.0f);
        std::fill (_out_ring[c].begin(), _out_ring[c].end(), 0.0f);
    }
    std::fill (_norm.begin(), _norm.end(), 0.0f);
    for (int c = 0; c < kMaxChannels; ++c)
        for (int k = 0; k < SincKernelTable::kRadius; ++k)
            _prev_out[c][k] = 0.0f;
    _prev_frame_energy = 0.0;
    _frame_transient = false;

    _in_write = 0;
    // 帧照常从开局就跑；**"首帧相位初始化"持续到输入缓冲填满真实数据为止**
    // （见 RunFrame 里的 initialise 判断）。这样既避免"用零缓冲初始化相位"导致
    // 的逐 bin 常数相位误差，又不必额外等 n 个采样（延迟更小）。
    _hop_fill = 0;
    _samples_seen = 0;
    // 写指针前移 _latency：读指针到写指针之间就是"已就绪的零"，等价于预置延迟。
    _out_read = 0;
    _out_write = Wrap (_latency, _out_size);

    // 第 160 轮：换挡过渡状态清零（SetSemitones 会在 Reset 之后按需重新设置）。
    _prime_remaining = 0;
    _xfade_remaining = 0;
    _xfade_total = 0;
}

void PhaseVocoderPitchShifter::SetSemitones (double semitones) noexcept
{
    if (! std::isfinite (semitones))
        semitones = 0.0;
    semitones = juce::jlimit (-24.0, 24.0, semitones);
    _ratio = std::pow (2.0, semitones / 12.0);

    const bool was_bypass = _bypass;
    _bypass = std::fabs (semitones) < 1.0e-6;

    // 从"旁通"切回"工作"：清掉旁通期间的一切残留（输入环 / 相位累加 / 输出延迟线）。
    // 旁通时 Process 直接返回，这些缓冲不会再被更新 —— 不清的话刚拧 pitch 的
    // 前 ~50ms 会放出上一次（可能是几十秒前）的音频片段。
    if (_prepared && was_bypass && ! _bypass)
    {
        Reset();
        // 第 160 轮：Reset 之后输出延迟线里是 `_latency` 个零。不要把它们放出去
        //（那就是"按一下 pitch，声音断一下"），先原样输出干信号，再交叉淡入。
        _prime_remaining = _latency;
        _xfade_remaining = 0;
        _xfade_total = juce::jmax (1, (int) std::lround (0.020 * _sample_rate));
    }

    if (_prepared && _ha > 0)
    {
        // 合成步长必须 = 分析步长 × 伸缩比（否则时长不再 1:1）。
        // 夹在 [1, N/2]：超过 N/2 时 OLA 会出现"没人覆盖"的坑。
        int hs = (int) std::llround ((double) _ha * _ratio);
        hs = juce::jlimit (1, _half, hs);
        _hs = hs;
        // 第 175 轮：重采样倍率 = hs/ha；倍率变了才重建 sinc 权重表。
        const double step = (double) _hs / (double) _ha;
        if (std::abs (step - _kernel_step) > 1.0e-6)
        {
            _resample_kernel.Build (step);
            _kernel_step = step;
        }
    }
}

//==============================================================================
void PhaseVocoderPitchShifter::Process (juce::AudioBuffer<float>& buffer, int num_samples) noexcept
{
    // 0 半音 = 真旁通：直通、零延迟、零伪影（与旧 PitchShifter 的约定一致）。
    if (_bypass || ! _prepared || _fft == nullptr)
        return;
    if (num_samples <= 0)
        return;
    if (num_samples > buffer.getNumSamples())
        num_samples = buffer.getNumSamples();

    const int channels = juce::jmin (kMaxChannels, buffer.getNumChannels());
    if (channels <= 0)
        return;

    const int mask = _n - 1;   // N 是 2 的幂

    for (int s = 0; s < num_samples; ++s)
    {
        // ① 输入推进；每凑满一个分析步长就跑一帧。
        //    干信号必须先取出来（下面同一格会被写成输出）。
        float dry[kMaxChannels] = { 0.0f, 0.0f };
        for (int c = 0; c < channels; ++c)
        {
            dry[c] = Sanitize (buffer.getReadPointer (c)[s]);
            _in_ring[c][(size_t) _in_write] = dry[c];
        }

        _in_write = (_in_write + 1) & mask;
        if (_samples_seen < _n)
            ++_samples_seen;

        if (++_hop_fill >= _ha)
        {
            _hop_fill = 0;
            RunFrame();   // 内部按 kMaxChannels 遍历（未用到的通道恒为零，不影响输出）
        }

        // ② 输出（延迟线保证输出与输入等长）。
        //    换挡过渡：先整段干声，再 20ms 交叉淡入到湿声（见头文件说明）。
        const bool priming = _prime_remaining > 0;
        if (! priming && _prime_remaining == 0 && _xfade_remaining == 0 && _xfade_total > 0)
            _xfade_remaining = _xfade_total;   // 干声段刚结束 → 进入交叉淡入
        for (int c = 0; c < channels; ++c)
        {
            const float wet = Sanitize (PopOut (c));
            float out = wet;
            if (priming)
                out = dry[c];
            else if (_xfade_remaining > 0)
            {
                const float a = 1.0f - (float) _xfade_remaining / (float) juce::jmax (1, _xfade_total);
                out = dry[c] * (1.0f - a) + wet * a;
            }
            buffer.getWritePointer (c)[s] = Sanitize (out);
        }
        if (_prime_remaining > 0)
            --_prime_remaining;
        else if (_xfade_remaining > 0)
        {
            --_xfade_remaining;
            if (_xfade_remaining == 0)
                _xfade_total = 0;   // 过渡结束，之后就是纯湿声
        }
        _out_read = Wrap (_out_read + 1, _out_size);
    }
}

//==============================================================================
// 跑一个 STFT 帧：读出/重采样本段 → 滑动 → 分析+相位推进+IFFT → 累加。
void PhaseVocoderPitchShifter::RunFrame() noexcept
{
    const int hs = _hs;
    const int n = _n;

    //--------------------------------------------------------------------------
    // ① 先把 OLA 缓冲里最靠前的 hs 个样本"归一化 + 重采样"成 ha 个输出样本。
    //    第 k 帧覆盖伸缩域 [k·hs, (k+1)·hs)，所以逐帧重采样是精确拼接、无接缝。
    //--------------------------------------------------------------------------
    const double step = (double) hs / (double) _ha;   // 每个输出样本消耗的伸缩域样本数

    for (int j = 0; j < _ha; ++j)
    {
        const double pos = (double) j * step;         // ∈ [0, hs)
        const int i0 = (int) pos;
        const double frac = pos - (double) i0;
        float weights[SincKernelTable::kTaps];
        _resample_kernel.GetWeights (frac, weights);

        for (int c = 0; c < kMaxChannels; ++c)
        {
            // 第 175 轮：线性插值 → 16 抽头窗函数 sinc（降采样时自带抗混叠低通）。
            float y = 0.0f;
            for (int t = 0; t < SincKernelTable::kTaps; ++t)
            {
                const int idx = i0 + t - (SincKernelTable::kRadius - 1);
                y += NormalizedOla (c, idx) * weights[t];
            }
            PushOut (c, y);
        }
        _out_write = Wrap (_out_write + 1, _out_size);
    }

    // 记住本帧末尾（即将被滑走）的 8 个归一化样本，下一帧开头 sinc 抽头的负下标用。
    if (hs >= SincKernelTable::kRadius)
        for (int c = 0; c < kMaxChannels; ++c)
            for (int k = 0; k < SincKernelTable::kRadius; ++k)
                _prev_out[c][k] = NormalizedOla (c, hs - SincKernelTable::kRadius + k);

    //--------------------------------------------------------------------------
    // ② 滑动 OLA / 窗和缓冲：左移 hs，尾部清零。
    //--------------------------------------------------------------------------
    if (hs > 0)
    {
        for (int c = 0; c < kMaxChannels; ++c)
        {
            std::memmove (_ola[c].data(), _ola[c].data() + hs,
                          (size_t) (n - hs) * sizeof (float));
            std::fill (_ola[c].begin() + (n - hs), _ola[c].end(), 0.0f);
        }
        std::memmove (_norm.data(), _norm.data() + hs, (size_t) (n - hs) * sizeof (float));
        std::fill (_norm.begin() + (n - hs), _norm.end(), 0.0f);
    }

    //--------------------------------------------------------------------------
    // ③ 新一帧：加窗 FFT → 相位推进 → IFFT → 加窗累加到 OLA。
    //--------------------------------------------------------------------------
    const double two_pi = juce::MathConstants<double>::twoPi;
    // 输入缓冲还没填满真实数据 → 这一帧不做相位累积，直接把原始相位当作合成相位
    //（保留 bin 间相对相位）。填满之后才开始正常累积（见类注释）。
    const bool initialise = (_samples_seen < n);

    for (int c = 0; c < kMaxChannels; ++c)
    {
        auto& data = _fft_data[c];
        const auto& in = _in_ring[c];

        // 最近 N 个输入（自 _in_write 起 = 最旧的那个），乘分析窗。
        for (int i = 0; i < n; ++i)
            data[(size_t) i] = in[(size_t) ((_in_write + i) & (n - 1))] * _window[(size_t) i];
        std::fill (data.begin() + n, data.end(), 0.0f);

        _fft->performRealOnlyForwardTransform (data.data(), false);

        //======================================================================
        // 相位声码器：每个 bin 求真实频率，累积合成相位。
        // 第 156 轮：改成 **identity phase locking**（两遍）。
        //
        // 第一遍只算 mag / 原始相位 / 真实频率，并标出谱峰；
        // 第二遍才写合成相位：
        //   · 峰 bin 正常推进 ψ = ψ_prev + ω·Hs；
        //   · 非峰 bin 锁到最近的峰：ψ[k] = ψ[peak] + (φ[k] − φ[peak])。
        // 这样峰周围一个主瓣内的相对相位被完整保留，帧波形不会被摊平 ——
        // 稳态音的"颤/发虚/像混响"主要就是逐 bin 独立推进造成的。
        // （JUCE 的实数逆变换会自动按共轭镜像负频半边，所以只改 0..N/2 即可。）
        //======================================================================
        for (int k = 0; k <= _half; ++k)
        {
            const double re = (double) data[(size_t) (2 * k)];
            const double im = (double) data[(size_t) (2 * k + 1)];
            const double mag = std::sqrt (re * re + im * im);
            const double ph = std::atan2 (im, re);
            const double prev = _prev_phase[c][(size_t) k];

            const double expected = two_pi * (double) k * (double) _ha / (double) n;
            double delta = ph - prev - expected;
            delta = std::remainder (delta, two_pi);   // 归一到 [-π, π]
            _prev_phase[c][(size_t) k] = ph;

            _bin_mag[c][(size_t) k] = (float) mag;
            _bin_ph[c][(size_t) k] = ph;
            _bin_omega[c][(size_t) k] = (expected + delta) / (double) _ha;   // rad / 采样
        }

        // 谱峰：比左右邻都大的局部极大（端点只比内侧）。通道 0 标一次即可。
        if (c == 0)
        {
            for (int k = 0; k <= _half; ++k)
            {
                const float m = _bin_mag[0][(size_t) k];
                const float left = (k > 0) ? _bin_mag[0][(size_t) (k - 1)] : -1.0f;
                const float right = (k < _half) ? _bin_mag[0][(size_t) (k + 1)] : -1.0f;
                // 只有"明显的峰"才当锚点：极小值上的抖动不该抢锁相中心。
                const bool peak = (m > left) && (m > right) && (m > 1.0e-7f);
                _bin_is_peak[(size_t) k] = peak ? 1 : 0;
            }
            // 第 175 轮：瞬态检测（帧能量突然翻几倍 = 敲击/辅音起音）。
            // 瞬态帧直接用原始相位重建，避免相位推进把攻击抹成"颗粒/金属"。
            double frame_energy = 0.0;
            for (int k = 0; k <= _half; ++k)
                frame_energy += (double) _bin_mag[0][(size_t) k]
                                * (double) _bin_mag[0][(size_t) k];
            _frame_transient = (! initialise && _prev_frame_energy > 1.0e-9
                                && frame_energy > _prev_frame_energy * 2.5 + 1.0e-6);
            if (frame_energy > 0.0)
                _prev_frame_energy = frame_energy;
        }
        const bool fresh = initialise || _frame_transient;

        // 峰 bin 先推进（后面非峰要用到它们的新相位）。
        for (int k = 0; k <= _half; ++k)
        {
            const bool peak = _bin_is_peak[(size_t) k] != 0;
            const double ph = _bin_ph[c][(size_t) k];
            const double prev_sum = _sum_phase[c][(size_t) k];
            double psi;
            if (peak || fresh || ! _phase_locking)
                psi = fresh ? ph : prev_sum + _bin_omega[c][(size_t) k] * (double) hs;
            else
                psi = 0.0;   // 非峰：下一遍按最近的峰算
            if (! std::isfinite (psi))
                psi = 0.0;
            _bin_psi[c][(size_t) k] = std::remainder (psi, two_pi);
        }

        //======================================================================
        // 第 156 轮：**垂直相位一致性**（谐波锁到基频）。
        //
        // identity locking 只保证"同一个峰在时间上的连续性"（水平），
        // 但复合音的各个谐波是**各自独立的峰**，它们之间的相对相位每帧都被
        // 重新打散 → 重建时互相干涉 → 包络周期性起伏（用户听到的"颤"）。
        // 实测 55Hz + 4 个谐波、+3 半音：不锁垂直相位时短时 RMS 起伏 32%。
        //
        // 做法：把最低的显著峰当基频 f0，其余峰若落在整数倍上（±1 bin），
        // 就锁成 ψ[k] = m·ψ[f0] + (φ[k] − m·φ[f0])。这样各次谐波在重建时
        // 保持"相位是基频的整数倍"这一物理事实，干涉消失。
        // 非整数倍（非谐波成分、噪声）不锁 —— 强行锁会把金属声/噪声做坏。
        //======================================================================
        if (_phase_locking && ! fresh)
        {
            float max_mag = 0.0f;
            for (int k = 0; k <= _half; ++k)
                max_mag = juce::jmax (max_mag, _bin_mag[c][(size_t) k]);

            int f0_bin = -1;
            for (int k = 1; k <= _half; ++k)
                if (_bin_is_peak[(size_t) k] != 0
                    && _bin_mag[c][(size_t) k] > 0.15f * max_mag)
                {
                    f0_bin = k;
                    break;
                }

            if (f0_bin > 0 && max_mag > 1.0e-7f)
            {
                const double psi0 = _bin_psi[c][(size_t) f0_bin];
                const double phi0 = _bin_ph[c][(size_t) f0_bin];
                for (int k = f0_bin * 2; k <= _half; ++k)
                {
                    if (_bin_is_peak[(size_t) k] == 0)
                        continue;
                    const int m = (int) std::lround ((double) k / (double) f0_bin);
                    if (m < 2)
                        continue;
                    if (std::abs ((double) k - (double) (m * f0_bin)) > 1.0)
                        continue;   // 不是整数倍：不锁
                    const double dphi = _bin_ph[c][(size_t) k] - (double) m * phi0;
                    double psi = (double) m * psi0 + dphi;
                    if (! std::isfinite (psi))
                        continue;
                    _bin_psi[c][(size_t) k] = std::remainder (psi, two_pi);
                }
            }
        }

        // 非峰 bin：锁到最近的峰（左右各找一个，取更近的；两侧都没有就自己推进）。
        if (_phase_locking)
        {
            int last_peak = -1;
            for (int k = 0; k <= _half; ++k)
            {
                if (_bin_is_peak[(size_t) k] != 0)
                {
                    last_peak = k;
                    continue;
                }
                if (_bin_is_peak[(size_t) k] != 0 || fresh)
                    continue;

                // 向右找下一个峰（只看一个：足够确定"离哪边更近"）。
                int next_peak = -1;
                for (int j = k + 1; j <= _half; ++j)
                    if (_bin_is_peak[(size_t) j] != 0)
                    {
                        next_peak = j;
                        break;
                    }

                int anchor = -1;
                if (last_peak >= 0 && next_peak >= 0)
                    anchor = (k - last_peak) <= (next_peak - k) ? last_peak : next_peak;
                else
                    anchor = last_peak >= 0 ? last_peak : next_peak;

                if (anchor < 0)
                {
                    // 整帧没有峰（噪声/静音）：退回逐 bin 推进。
                    double psi = _sum_phase[c][(size_t) k]
                                 + _bin_omega[c][(size_t) k] * (double) hs;
                    if (! std::isfinite (psi))
                        psi = 0.0;
                    _bin_psi[c][(size_t) k] = std::remainder (psi, two_pi);
                }
                else
                {
                    const double psi_anchor = _bin_psi[c][(size_t) anchor];
                    const double dphi = _bin_ph[c][(size_t) k] - _bin_ph[c][(size_t) anchor];
                    double psi = psi_anchor + dphi;
                    if (! std::isfinite (psi))
                        psi = 0.0;
                    _bin_psi[c][(size_t) k] = std::remainder (psi, two_pi);
                }
            }
        }

        for (int k = 0; k <= _half; ++k)
        {
            const double psi = _bin_psi[c][(size_t) k];
            _sum_phase[c][(size_t) k] = psi;            const double mag = (double) _bin_mag[c][(size_t) k];
            data[(size_t) (2 * k)] = (float) (mag * std::cos (psi));
            data[(size_t) (2 * k + 1)] = (float) (mag * std::sin (psi));
        }

        _fft->performRealOnlyInverseTransform (data.data());

        // 合成窗 + 累加；窗和只在 c==0 时累加一次（与通道无关）。
        for (int i = 0; i < n; ++i)
        {
            const float w = _window[(size_t) i];
            _ola[c][(size_t) i] += data[(size_t) i] * w;
            if (c == 0)
                _norm[(size_t) i] += w * w;
        }
    }
}

//==============================================================================
float PhaseVocoderPitchShifter::NormalizedOla (int channel, int index) const noexcept
{
    if (channel < 0 || channel >= kMaxChannels)
        return 0.0f;
    // 第 175 轮：负下标（本帧开头 sinc 抽头往回看）取上一帧消费掉的末尾样本。
    if (index < 0)
        return index >= -SincKernelTable::kRadius
                   ? _prev_out[channel][index + SincKernelTable::kRadius] : 0.0f;
    if (index >= _n)
        return 0.0f;
    const float w = _norm[(size_t) index];
    if (w < 1.0e-6f)
        return 0.0f;   // 没有窗覆盖：宁可静音也不放大噪声
    return _ola[channel][(size_t) index] / w;
}

void PhaseVocoderPitchShifter::PushOut (int channel, float value) noexcept
{
    if (channel < 0 || channel >= kMaxChannels || _out_ring[channel].empty())
        return;
    _out_ring[channel][(size_t) _out_write] = value;
}

float PhaseVocoderPitchShifter::PopOut (int channel) noexcept
{
    if (channel < 0 || channel >= kMaxChannels || _out_ring[channel].empty())
        return 0.0f;
    return _out_ring[channel][(size_t) _out_read];
}

} // namespace august
