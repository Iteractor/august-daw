#pragma once

#include <JuceHeader.h>

namespace august {

//==============================================================================
// PitchShifter —— pitch 节点的变调 DSP，**独立于其它 IO / 工具节点**。
//
// 【为什么必须单独一个文件（用户问题 5）】
// 拆分前 pitch 的延迟线状态与 `com/sep/spl/…/a-in/a-out` 共用同一个
// `UtilityNodeProcessor`，读指针是**跨块累积的浮点状态**：一旦它变成 NaN /
// 越界，`(int)NaN` = INT_MIN 就会越界读，表现为"一加载 pitch 就崩溃"。
// 因此这里把 pitch 做成**自包含**的小类，内部状态全部是整数（定点相位），
// 每个下标都经 WrapIndex/jlimit 夹紧，越界在数学上不可能发生。
//
//==============================================================================
// 算法（第 21 轮重写）：**双抽头、各自在增益过零处换向的延迟线变调**
//
// 原理：读指针相对写指针按 (1-ratio) 采样/采样漂移（ratio = 2^(cents/1200)），
// 于是读指针以 ratio 倍速前进 = 变调。延迟不能无限漂移，所以每个抽头的延迟
// 走一条**斜坡**，走完一个跨度（span）就跳回起点；跳变必须发生在该抽头
// **增益为 0 的瞬间**，否则每次跳变都是一声咔哒。
//
// 本实现（相对旧实现的关键区别）：
//   · 旧实现两个抽头共用同一条相位，每走完一个跨度把**两个**抽头一起回退
//     半个跨度。而 sin²/cos² 权重在一个周期内的过零点是**错开半周期**的
//     （tap A 在 u=0/1，tap B 在 u=0.5）：于是每次都恰好有**一个满增益抽头**
//     被硬跳半个跨度 = 每 100ms 一次全幅不连续（10Hz 咔哒串，用户听到的
//     "pitch 有问题"）。而且旧实现的回退方向固定（只适合升调），
//     ratio=1 时延迟还会单调漂移到缓冲外（原速也要么咔哒要么变调）。
//   · 现在两个抽头各自持有相位（相差半周期），**各自在自己的增益过零点换向**，
//     跳变幅度恒为半个跨度，读指针被夹在 [0, span] 内：
//        ratio > 1（升调）：延迟从 span 线性降到 0，到 0 时跳回 span（读更早的素材）
//        ratio < 1（降调）：延迟从 0   线性升到 span，到 span 时跳回 0（读更新的素材）
//        ratio = 1（原速）：相位不前进，延迟恒定 → 纯延迟直通，**零调制、零咔哒**
//   · 采样位置做**线性插值**（旧实现算了 i+1 却 ignoreUnused = 整数步进的
//     阶梯量化，听感发毛/"轻微颤音"的另一个来源）。
//
// 第 40 轮（用户反馈"pitch 节点声音变颤"）—— 结论：**不是性能问题**（实测 49µs/块，
// 占 0.46% 实时），而是**双抽头延迟线变调器的固有伪影**，且**无法靠调参消除**。
//
// 机制：两个抽头的延迟差 Δd = span/2。稳态音在换向点被这两个相差 Δd 的副本干涉，
// 梳状零点间隔 = 1/Δd。旧值 Δd = 50ms -> 每 20Hz 一个全抵消点 -> 输出包络起伏
// 实测最坏 94%（110Hz 正弦），就是用户听到的"颤"。
//
// 试过把跨度缩短（Δd 变小 -> 梳状零点变稀），**实测失败**：
//   跨度 100ms -> 最坏调制 86.3%，最坏音高误差  8.8%
//   跨度  30ms -> 最坏调制 86.3%，最坏音高误差  8.8%   （音质完全相同，延迟 1/3）
//   跨度  10ms -> 最坏调制 65.7%，最坏音高误差 50.3%   （低频根本没被移调！）
// 原因：跨度必须**长于输入的一个周期**，否则延迟斜坡扫不满一个周期，相位只是被
// 来回推（= 颤音）而**不构成移调**（实测 +100 音分 / 80Hz / 96 采样跨度 -> 输出
// 仍是 80Hz）。也试过"随移调量自适应跨度"（span = grain × |1-ratio|），同样因此失败。
//
// 本轮的改动（都是纯收益）：
//   ① 跨度 100ms -> 30ms：音质指标不变，固有延迟 50ms -> 15ms；
//   ② **0 音分真旁通**（ratio == 1 直接 return）：不挂 pitch 节点的听感 = 真正不挂，
//      且不再白吃延迟。
// 若要彻底消除稳态音的"颤"，必须换算法（相位声码器 / 频域变调），不是调参能解决的。
class PitchShifter
{
public:
    PitchShifter() = default;

    static constexpr int kMinSpanSamples = 64;
    static constexpr double kGrainSeconds = 0.060;    // 保留：排查/实验用（生产不启用）
    static constexpr double kMinSpanSeconds = 0.0015; // 跨度下限（排查用）
    static constexpr double kMaxSpanSeconds = 0.030;  // 跨度上限
    // 生产跨度：第 40 轮由 100ms 收到 30ms（实测音质指标不变，延迟 50ms -> 15ms）。
    static constexpr double kSpanSeconds = 0.030;
    // 定点：1 采样 = 1024 个定点单位（子采样延迟精度 1/1024 采样）。
    static constexpr int kFixedOne = 1024;
    // 缓冲 = 3 × **最大**跨度：按 kMaxSpanSeconds 一次性分配，运行时改跨度不再
    // 重新分配（音频线程禁止分配内存）。+1 采样留给插值取邻点。
    static constexpr int kBufferSpans = 3;

    // 采样率/块大小变化时调用（内部只做分配与状态清零）。
    void Prepare (double sample_rate, int samples_per_block);

    // 第 40 轮（测试/排查用）：强制固定跨度（0 = 恢复自适应）。
    void SetSpanSeconds (double seconds) noexcept;
    double GetSpanSeconds() const noexcept { return _span_override; }
    int GetSpanSamples() const noexcept { return _span; }
    // 播放/渲染状态被重置（停止、循环回卷、图重建）时清空延迟线。
    void Reset() noexcept;

    // 音分（100 音分 = 半音）。非有限值按 0 处理。
    // 第 40 轮：同时按 |1-ratio| 重算跨度（不分配内存，可每块调用）。
    void SetCents (double cents) noexcept;

    // 就地处理（单声道/立体声都适用；通道数取 buffer 与内部缓冲的较小值）。
    // 不分配内存、不抛异常。
    void Process (juce::AudioBuffer<float>& buffer, int num_samples) noexcept;

private:
    // 环形索引归约到 [0, size)（负数也正确；异常输入退化为 0）。
    static int WrapIndex (int value, int size) noexcept;
    // 带边界的取样：下标越界或非有限值一律返回 0（宁可静音也不越读）。
    float ReadAt (int channel, int index) const noexcept;
    // 夹进 [kMinSpanSamples, _max_span] 并同步相位（不触碰缓冲，音频线程安全）。
    void ApplySpan (int span_samples) noexcept;
    // 读位置 = 写指针 - delay_fx（定点），含子采样线性插值。
    float ReadInterpolated (int channel, int delay_fx, int size) const noexcept;

    juce::AudioBuffer<float> _buffer;
    double _span_override = 0.0;   // >0 = 固定跨度（测试用）；0 = 自适应
    double _sample_rate = 48000.0;
    int _span = 0;          // 跨度（采样）：延迟斜坡的总长度
    int _max_span = 0;      // 缓冲按它分配，_span 只能在 [kMinSpanSamples, _max_span] 内变
    int _write = 0;         // 写入位置（按 1.0 倍速前进，恒在 [0, size)）
    // 斜坡相位（定点，1 采样 = kFixedOne）：u = _phase / span ∈ [0,1)。
    // 每采样前进 |1-ratio| —— 于是延迟每采样恰好漂移 (1-ratio) 采样，
    // 读指针净前进 ratio 采样 = 变调 ratio 倍。ratio=1 时步进为 0（不换向）。
    int _phase = 0;
    double _ratio = 1.0;    // 当前频率比（2^(cents/1200)，clamp 后必为有限正数）
    bool _prepared = false;
    bool _bypass = false;   // 第 40 轮：ratio == 1（0 音分）时真旁通

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PitchShifter)
};

} // namespace august
