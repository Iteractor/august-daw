#pragma once

//==============================================================================
// 第 146 轮（批次 2 · 交付管线）：响度 / 真峰值 / 动态范围测量。
//
// 纯计算模块：不依赖 AudioEngine、不碰模型、不加锁 —— 只在消息线程（导出收尾、
// 标准化）与单元测试里同步调用。协议按 **ITU-R BS.1770-4** 与 **EBU R128**：
//
//   · K 加权：两级双二阶（高架 + RLB 高通），系数按 libebur128 的解析式在
//     实际采样率上重新设计（不是硬编码 48k 系数，44.1k 工程不会偏）。
//   · 积分响度：400 ms 块 / 75% 重叠（= 100 ms 一跳，4 个 100 ms 象限拼一块），
//     绝对门限 -70 LUFS，相对门限 -10 LU。
//   · 真峰值：4 倍过采样（32 抽头窗化 sinc，每相 8 抽头）取 dBTP。
//   · LRA：3 s 短时窗 / 100 ms 跳，取 10% 与 95% 分位之差。
//
// ★ 自测基准（单元测试/人工核对都按这组数字，容差 ±0.3 LU / ±0.5 dBTP）：
//     · 单声道 1 kHz 正弦、幅度 0.1（峰 -20 dBFS）：积分响度 ≈ -23.0 LUFS
//       （-0.691 + 10log10(0.1²/2) + K(1k)≈0.69 = -23.01）
//     · 左右声道同幅同相：≈ -20.0 LUFS（双声道能量 ×2 = +3 dB）
//     · 幅度 0.1 的满幅方波：真峰值 ≈ -20.0 dBTP（过采样不产生额外过冲）
//     · 静音：valid = false（不给 -inf 之类的假数字）
//==============================================================================

#include <JuceHeader.h>

namespace august {

struct LoudnessResult
{
    double integrated_lufs = 0.0;   // 积分响度（LUFS）；valid=false 时无意义
    double true_peak_dbtp = 0.0;    // 真峰值（dBTP）
    double lra = 0.0;               // 响度范围（LU），短时窗不足时为 0
    bool valid = false;             // 是否测到了有效内容（不是静音/空缓冲）
};

//==============================================================================
// 流式测量器：文件可以边解码边喂（大工程不占一整份内存）。
//
// 用法：
//     LoudnessMeter meter;
//     meter.Prepare (sample_rate, num_channels);
//     meter.Process (buffer, num_samples);      // 可多次，任意块长
//     auto r = meter.Finish();
//==============================================================================
class LoudnessMeter
{
public:
    void Prepare (double sample_rate, int num_channels);
    void Process (const juce::AudioBuffer<float>& buffer, int num_samples);
    LoudnessResult Finish();

private:
    struct Biquad
    {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    };

    struct ChannelState
    {
        Biquad shelf, highpass;
        double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;       // 高架状态
        double hx1 = 0.0, hx2 = 0.0, hy1 = 0.0, hy2 = 0.0;   // 高通状态

        // 真峰值：48 抽头历史 + 4 相插值滤波器（准备期生成）。
        std::vector<double> tp_history;
        int tp_index = 0;
        double tp_peak = 0.0;
    };

    void ProcessSegment();

    double _sample_rate = 48000.0;
    int _num_channels = 2;
    std::vector<ChannelState> _channels;

    // 400 ms 块 = 4 个象限；象限长度按采样率取整。
    int _segment_len = 4800;
    int _segment_fill = 0;
    std::vector<double> _segment_energy;                 // 当前象限每声道能量和
    std::vector<std::pair<std::vector<double>, int>> _segments;   // 最近 30 个象限（3 s）
    std::vector<double> _block_energy;                   // 每 400 ms 块的能量（已含声道权重）
    std::vector<double> _short_energy;                   // 每 3 s 窗的能量

    std::vector<double> _tp_kernel;                      // 3 相 × 48 抽头（相 0 = 原样）
    bool _prepared = false;
};

// 一次性测一个内存缓冲（UI/测试用）。
LoudnessResult MeasureLoudness (const juce::AudioBuffer<float>& buffer, double sample_rate);

// 边解码边测一个音频文件（导出收尾用；不把整段装进内存）。
LoudnessResult MeasureLoudnessOfFile (const juce::File& file,
                                      juce::AudioFormatManager& format_manager);

//==============================================================================
// "按目标响度做线性增益"的换算（不做限幅/压缩，只乘一个常数）。
//
//   target_lufs   : 目标积分响度（如流媒体的 -14.0）
//   tp_ceiling    : 真峰值上限（dBTP，如 -1.0）
//
// 返回线性增益。若为了达标会把真峰值顶破上限，则**先让真峰值落在上限**，
// 实际响度达不到目标 —— 通过 out_lufs / out_tp 告诉调用方真实结果。
double GainToReachLoudness (const LoudnessResult& measured,
                            double target_lufs, double tp_ceiling,
                            double& out_lufs, double& out_tp);

} // namespace august
