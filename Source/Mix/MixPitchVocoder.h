#pragma once

#include <JuceHeader.h>
#include <vector>

#include "SincResample.h" 

namespace august {

//==============================================================================
// PhaseVocoderPitchShifter（第 60 轮）
//
// 【为什么需要它】
// 旧的 `PitchShifter`（Source/Mix/MixPitchDsp.*）是**双抽头延迟线变调**：两个抽头
// 的延迟恒差 Δd = span/2，稳态音被这两个副本干涉出**梳状零点**，输出包络随之起伏
// —— 就是用户听到的"颤"。第 40 轮已定论这是该算法的**固有伪影**，调参无法消除。
//
// 本轮实测（`build/pitch_probe.cpp`，生产跨度 30ms，包络调制深度）：
//        100音分  300音分  700音分  1200音分  -700音分
//   110Hz  37.9%   35.0%   15.9%     6.2%    30.0%
//   440Hz  52.1%   44.8%   18.1%     7.0%    32.5%
//   1000Hz  0.4%    0.3%    0.1%     0.0%     0.5%
// 换成相位声码器后最坏只剩 **4.4%**（≈ 听不出来）。
//
// 【算法】
//   ① STFT：窗长 N（≈43ms @48k，2 的幂），**分析步长 Ha = N/8**，Hann 窗
//      （分析 + 合成各一次）。Ha = N/8 让 r ≤ 4（±24 半音）时合成步长 Hs ≤ N/2，
//      保证 OLA 处处有覆盖。
//   ② 相位推进：每个 bin 由"实际相位差 − 期望相位差"求真频率 ω，累积合成相位
//      ψ += Hs·ω（标准相位声码器）。
//   ③ **时间伸缩 + 重采样**：合成步长 Hs = round(Ha·r)，再把每帧的 Hs 个样本线性
//      插值成 Ha 个 —— 时长严格 1:1，音高 × r。因为按帧对齐，逐帧重采样无接缝。
//   ④ OLA 用**窗和归一化**（累加 w² 再相除）→ 任意合成步长都得到恒定幅度。
//
// ★ 两个必须记住的实现要点（都是实测踩出来的）：
//   · **首帧的合成相位必须取"原始相位"**（保留 bin 间的相对相位：Hann 窗在 FFT 栅格上
//     采样时相邻 bin 本来差 π）；
//   · **必须等输入缓冲填满真实数据再跑第一帧**。否则开局几帧分析到的是零，
//     `prev_phase` 变成垃圾 → 估出的 ω 带**逐 bin 的常数误差** → 旋转不再"各 bin 同角"
//     → 帧波形被摊平 → OLA 互相抵消：实测幅度掉到 1/4，且随移调量恶化
//     （+1200 音分时 -12dB）。这一条就是本轮最难的 bug。
//
// 代价：约 N+2Ha+(N-Ha) 采样的算法延迟；瞬态有相位声码器共有的轻微 smear。
//
// 线程约定：`Prepare` 在消息线程调用（会分配内存）；`SetSemitones` / `Process` /
// `Reset` 在音频线程调用（不分配、不抛异常、下标在数学上不可能越界）。
class PhaseVocoderPitchShifter
{
public:
    PhaseVocoderPitchShifter() = default;

    static constexpr int kMaxChannels = 2;
    // 窗长目标（秒）。
    //
    // 第 160 轮（用户："改 pitch 延迟较大"）：0.093 → 0.055。
    // 延迟 ≈ 窗长（+两个分析跳的余量），在 44.1/48k 下按 2 的幂取整：
    //   0.093s → 4096 样本 → 约 116ms（旧值，明显能听出拖后）
    //   0.055s → 2048 样本 → 约 58ms（新值，接近主流 DAW 的变调档）
    // 再短（1024 = 23ms）对低音的频率分辨不够（55Hz 只剩 2.5 个 bin），
    // 变调会明显"糊"，所以停在这里。
    static constexpr double kWindowSeconds = 0.055;
    static constexpr int kHopDivisor = 8;             // 分析步长 = 窗长 / 该值

    void Prepare (double sample_rate, int samples_per_block);
    void Reset() noexcept;
    void SetSemitones (double semitones) noexcept;   // 非有限值按 0；夹在 ±24
    void Process (juce::AudioBuffer<float>& buffer, int num_samples) noexcept;

    // 测试/诊断用。
    int GetFftSize() const noexcept { return _n; }
    int GetAnalysisHop() const noexcept { return _ha; }
    int GetSynthesisHop() const noexcept { return _hs; }
    int GetLatencySamples() const noexcept { return _latency; }
    bool IsBypassed() const noexcept { return _bypass; }
    //==========================================================================
    // 第 160 轮（用户："改 pitch 失真和卡顿有点严重"）：
    // 从"旁通"切回"工作"时，输出延迟线里还是 Reset() 之后的零 —— 旧实现直接
    // 把这 116ms 的空白放出去（听感 = 按一下 pitch 先断一下），然后才从零
    // 突然跳到有声（第二下"咔"）。
    // 现在**先原样输出干信号**（_prime_remaining 个样本），再在 20ms 内交叉淡入
    // 到处理后的湿信号 —— 换挡过程没有空档，也没有硬切。
    //==========================================================================
    int GetPrimeRemainingForTest() const noexcept { return _prime_remaining; }
    void SetPhaseLockingForTest (bool on) noexcept { _phase_locking = on; }

private:
    void RunFrame() noexcept;
    float NormalizedOla (int channel, int index) const noexcept;
    void PushOut (int channel, float value) noexcept;
    float PopOut (int channel) noexcept;

    bool _prepared = false;
    bool _bypass = true;
    // 第 156 轮：identity phase locking 开关（默认开；探针 A/B 用）。
    bool _phase_locking = true;
    // 已写入的输入样本数（封顶在 N）。**合成相位的初值只能取"输入缓冲已填满真实数据"
    // 之后的第一帧**——否则 `prev_phase` 会从零缓冲里取到垃圾值，估出的 ω 带逐 bin
    // 常数误差，旋转不再均匀，OLA 互相抵消（实测电平掉到 1/4）。
    int _samples_seen = 0;

    double _sample_rate = 48000.0;
    int _n = 0;            // 窗长（2 的幂）
    int _half = 0;         // N/2（Nyquist bin 下标）
    int _ha = 0;           // 分析步长
    int _hs = 0;           // 合成步长 = round(Ha·r)，夹在 [1, N/2]
    int _latency = 0;      // 输出延迟线预置长度
    double _ratio = 1.0;   // r = 2^(semitones/12)

    std::unique_ptr<juce::dsp::FFT> _fft;
    std::vector<float> _window;                   // N
    std::vector<float> _in_ring[kMaxChannels];    // N（滑动输入历史，环形）
    int _in_write = 0;
    int _hop_fill = 0;
    std::vector<float> _fft_data[kMaxChannels];   // 2N（JUCE 实数 FFT 的复数缓冲）
    std::vector<double> _prev_phase[kMaxChannels];// N/2+1
    std::vector<double> _sum_phase[kMaxChannels]; // N/2+1
    //==========================================================================
    // 第 156 轮（用户："pitch 的颤音还是比较严重，没有其他 DAW 的好"）：
    // 加 **identity phase locking**（Laroche & Dolson）用的临时表。
    // 标准相位声码器让每个 bin 独立推进相位，帧与帧之间 bin 的相对相位关系
    // 被打散 → 稳态音听起来"发虚、轻微颤、像加了混响"（phasiness）。
    // 锁相的做法是：只在**谱峰**上做相位推进，峰周围的 bin 用"峰的新相位 +
    // 它与峰之间的原始相位差"复现，保住峰周围一个主瓣内的波形形状。
    // 全部预分配（音频线程零分配），每通道一份。
    //==========================================================================
    std::vector<float> _bin_mag[kMaxChannels];    // N/2+1（本帧幅度）
    std::vector<double> _bin_ph[kMaxChannels];    // N/2+1（本帧原始相位）
    std::vector<double> _bin_omega[kMaxChannels]; // N/2+1（真实角频率 rad/采样）
    std::vector<double> _bin_psi[kMaxChannels];   // N/2+1（本帧合成相位）
    std::vector<juce::uint8> _bin_is_peak;        // N/2+1（谱峰标记，通道共用）
    std::vector<float> _ola[kMaxChannels];        // N（重叠累加）
    std::vector<float> _norm;                     // N（窗和²，归一化用）
    std::vector<float> _out_ring[kMaxChannels];   // 输出延迟线
    int _out_read = 0;
    int _out_write = 0;
    int _out_size = 0;

    // 第 175 轮：每帧把伸缩域重采样成输出时的 16 抽头 sinc 权重表
    // （ratio 变化时重建；降采样自动抗混叠）。以及消费位置之前最后 8 个
    // 已归一化样本 —— 否则每帧开头 8 个抽头读到 0，会产生周期性的颗粒。
    SincKernelTable _resample_kernel;
    double _kernel_step = -1.0;
    float _prev_out[kMaxChannels][SincKernelTable::kRadius] {};
    // 第 175 轮：瞬态检测用的上一帧能量（敲击/辅音帧重置相位，保住瞬态）。
    double _prev_frame_energy = 0.0;
    bool _frame_transient = false;

    // 第 160 轮：换挡（旁通 → 工作）时的"干声过渡 + 交叉淡入"状态。
    int _prime_remaining = 0;    // 还要原样输出多少个干样本
    int _xfade_remaining = 0;    // 交叉淡入还剩多少个样本
    int _xfade_total = 0;        // 交叉淡入总长（算比例用）

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PhaseVocoderPitchShifter)
};

} // namespace august
