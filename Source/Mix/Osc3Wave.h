#pragma once

#include <JuceHeader.h>

#include <cmath>

//==============================================================================
// 第 154 轮：三振荡器乐器的**波形定义唯一来源**。
//
// 为什么单独一个头文件：DSP（MixProcDsp.cpp 的 kOsc3 分支）与界面
// （节点卡预览 / 乐器界面窗口）必须画出**同一条曲线**，否则"界面上的波形"
// 只是装饰、和听到的声音对不上。这里全部是 inline，零链接依赖。
//
// 参数布局为三路振荡器各自的波形 / 音量 / 音高偏移；波形生成均为独立实现：
// 锯齿与方波使用 polyBLEP 抗混叠，三角与正弦用解析式，噪声用 xorshift。
//==============================================================================
namespace august
{

enum class Osc3Shape : int
{
    kSine = 0,
    kTriangle,
    kSaw,
    kSquare,
    kNoise,
    kNumShapes
};

inline juce::String Osc3ShapeName (int shape)
{
    switch (shape)
    {
        case (int) Osc3Shape::kSine:     return juce::String (u8"正弦");
        case (int) Osc3Shape::kTriangle: return juce::String (u8"三角");
        case (int) Osc3Shape::kSaw:      return juce::String (u8"锯齿");
        case (int) Osc3Shape::kSquare:   return juce::String (u8"方波");
        case (int) Osc3Shape::kNoise:    return juce::String (u8"噪声");
        default:                         break;
    }
    return juce::String (u8"正弦");
}

// polyBLEP 校正项：t = 归一化相位，dt = 每样本相位增量。
// 只在不连续点附近非零，把锯齿/方波的硬边"圆"掉一个采样宽度，压掉混叠。
inline double Osc3PolyBlep (double t, double dt) noexcept
{
    if (dt <= 0.0)
        return 0.0;
    if (t < dt)
    {
        t /= dt;
        return t + t - t * t - 1.0;
    }
    if (t > 1.0 - dt)
    {
        t = (t - 1.0) / dt;
        return t * t + t + t + 1.0;
    }
    return 0.0;
}

// 单个振荡器样本（-1..1）。
//   noise_state 由调用方持有（每个 voice 的每一路振荡器各一份），
//   只有噪声用得到它 —— 但签名统一，避免 DSP 分支里再判断类型。
inline float Osc3WaveSample (int shape, double phase, double dt,
                             juce::uint32& noise_state) noexcept
{
    switch (shape)
    {
        case (int) Osc3Shape::kSine:
            return (float) std::sin (phase * juce::MathConstants<double>::twoPi);

        case (int) Osc3Shape::kTriangle:
        {
            // 相位 0 处为 0，1/4 处为 +1，1/2 处回到 0，3/4 处 -1。
            const double t = phase < 0.25 ? phase * 4.0
                            : (phase < 0.75 ? 2.0 - phase * 4.0 : phase * 4.0 - 4.0);
            return (float) t;
        }

        case (int) Osc3Shape::kSaw:
        {
            double y = 2.0 * phase - 1.0;
            y -= Osc3PolyBlep (phase, dt);
            return (float) y;
        }

        case (int) Osc3Shape::kSquare:
        {
            double y = phase < 0.5 ? 1.0 : -1.0;
            y += Osc3PolyBlep (phase, dt);
            double p2 = phase + 0.5;
            if (p2 >= 1.0)
                p2 -= 1.0;
            y -= Osc3PolyBlep (p2, dt);
            return (float) y;
        }

        case (int) Osc3Shape::kNoise:
        {
            juce::uint32 x = noise_state != 0 ? noise_state : 0x9e3779b9u;
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            noise_state = x;
            return (float) ((double) x / 2147483648.0 - 1.0);
        }

        default:
            break;
    }
    return (float) std::sin (phase * juce::MathConstants<double>::twoPi);
}

} // namespace august
