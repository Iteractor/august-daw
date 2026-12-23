#pragma once

#include <JuceHeader.h>

#include <memory>
#include <functional>

namespace august
{

//==============================================================================
// 变速不变调的**离线**时间伸缩（消息线程调用）。
// 为什么要换掉 WSOLA：WSOLA 靠"在自然位置附近找一个波形最像上一帧的起点"
// 来保持相位连续。缩略纯音上看着还行（探针 55/110Hz 都过了），
// 但一到**放慢**（ratio > 1）就露馅：
// · 放慢时 ratio<1，分析跳 Ha = Hs×ratio 变小、输入帧高度重叠，
// 而匹配窗口只有一个合成跳，对低频/和声根本定不出唯一相位；
// · 结果是帧与帧之间相位乱跳 —— 听感就是"抽气、金属、黏糊、像颤音"。
// 这里改用**相位声码器**：STFT 逐 bin 估真实频率、按合成跳推进相位，
// 幅度谱保持不变 → 音高严格不变、时间按 ratio 拉长。再套用工程里已经在
// PhaseVocoderPitchShifter验证过的 **identity phase locking**
// + **谐波垂直锁相**，把"逐 bin 独立推进"造成的发虚/颤一并压掉。
// ★ ratio 约定与 MakeTimeStretchedWsola 一致：**output = input / ratio**。
// ratio<1 = 放慢（用户抱怨的区间），ratio>1 = 加速。
// 与 pitch shifter 的分工：那个类做**实时等长变调**（伸缩后再按帧重采样），
// 本函数做**离线伸缩**（不重采样）；两者共用同一套相位规则，不共用输出管线。
// 调用方：`AudioEngine::ApplyStretchToClipData`（消息线程），结果发布进不可变快照。
// 首帧用原始相位初始化（不能从零缓冲里取 prev_phase，否则逐 bin 常数误差
// 会让帧波形摊平、OLA 互相抵消 —— 踩过的坑）。
//==============================================================================
std::shared_ptr<juce::AudioBuffer<float>> MakeVocoderStretched (
    const juce::AudioBuffer<float>& src, double ratio, double sample_rate);

// （用户："有 BPM 变速时，同时有变速不变调音频会导致播放一段一续"）：
// 按"输出帧 → 源采样中心"的任意单调映射做变比例相位声码器伸缩。用于把
// 跟随 BPM 自动化的 wsola 片段一次生成成"真实秒轴"缓冲：播放时只需按速度
// 曲线积分秒读数，不再在播放中反复重建整段缓冲（旧做法会在消息线程长时间
// 持有快照锁，音频回调被卡成一段一续）。
std::shared_ptr<juce::AudioBuffer<float>> MakeVocoderTempoMapped (
    const juce::AudioBuffer<float>& src, double sample_rate, int out_num_samples,
    const std::function<int (int)>& source_center_for_frame);

// 探针用：当前实现的窗口长 / 分析跳（诊断锁相参数是否真的按比率工作）。
struct VocoderStretchDiagnostics
{
    int fft_size = 0;
    int analysis_hop = 0;
    int synthesis_hop = 0;
};
VocoderStretchDiagnostics GetVocoderStretchDiagnostics (double ratio, double sample_rate) noexcept;

} // namespace august
