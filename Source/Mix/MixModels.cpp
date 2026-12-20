#include "MixModels.h"

namespace august {

//==============================================================================
namespace {
} // namespace

//==============================================================================
bool IsUtilityNodeType (MixNodeType type) noexcept
{
    switch (type)
    {
        case MixNodeType::kCombine:
        case MixNodeType::kSplit:
        case MixNodeType::kCrossover:
        case MixNodeType::kSwap:
        case MixNodeType::kMonoFold:
        case MixNodeType::kVolumeLin:
        case MixNodeType::kVolumeDB:
        case MixNodeType::kBalance:
        case MixNodeType::kPan:
        case MixNodeType::kDelayMs:
        case MixNodeType::kDelayBeats:
        case MixNodeType::kMeter:
        case MixNodeType::kProbe:
        case MixNodeType::kEnv:
        case MixNodeType::kPitch:
        case MixNodeType::kAudioInput:
        case MixNodeType::kAudioOutput:
        // 第 38 轮：推子（音量+声像）也是一个普通内置 DSP 节点。
        case MixNodeType::kFader:
        // 第 40 轮：极性翻转（相位 180°）。
        case MixNodeType::kPolarity:
        // 第 112 轮：暂存释放 + MIDI 事件处理（收发器有独立处理器，也归内置节点）。
        case MixNodeType::kHoldMs:
        case MixNodeType::kHoldBeats:
        case MixNodeType::kMidiTranspose:
        case MixNodeType::kMidiNormalize:
        case MixNodeType::kMidiSender:
        case MixNodeType::kMidiReceiver:
        // 第 145 轮（批次 1）：内置混音处理三件套（EQ / 压缩 / 混响）。
        case MixNodeType::kEq:
        case MixNodeType::kCompressor:
        case MixNodeType::kReverb:
        // 第 148 轮（批次 4）：内置采样器（收 MIDI 的内置乐器，也是 UtilityNodeProcessor）。
        case MixNodeType::kSampler:
        // 第 153 轮：原生 SF2 采样器（同一个处理器，专用 kind）。
        case MixNodeType::kSf2:
        // 第 154 轮：内置乐器 3x Osc（同样收 MIDI）。
        case MixNodeType::kOsc3:
        // 第 156 轮：内置乐器 Bit Invader（波表合成器，同样收 MIDI）。
        case MixNodeType::kBitInvader:
        // 第 176 轮：内置限幅器。
        case MixNodeType::kLimiter:
            return true;
        default:
            return false;
    }
}

std::vector<NodeParamDef> GetNodeParamDefs (MixNodeType type)
{
    std::vector<NodeParamDef> defs;
    switch (type)
    {
        case MixNodeType::kCombine:
            // com：16 个输入增益槽（-inf..+12dB，步进 0.1dB；前 num_input_pins 个有效）。
            for (int i = 0; i < 16; ++i)
            {
                NodeParamDef def;
                def.name = "Gain " + juce::String (i + 1);
                def.min_value = -60.0;
                def.max_value = 12.0;
                def.step = 0.1;
                def.default_value = 0.0;
                def.unit = "dB";
                defs.push_back (def);
            }
            break;
        case MixNodeType::kCrossover:
            // spl：15 个分频点槽（Hz，整数；前 num_output_pins-1 个有效）。
            for (int i = 0; i < 15; ++i)
            {
                NodeParamDef def;
                def.name = "Xover " + juce::String (i + 1);
                def.min_value = 20.0;
                def.max_value = 20000.0;
                def.step = 1.0;
                def.default_value = 1000.0;
                def.unit = "Hz";
                defs.push_back (def);
            }
            break;
        case MixNodeType::kVolumeLin:
            defs.push_back ({ "Gain (x)", 0.0, 2.0, 0.01, 1.0, "" });
            break;
        case MixNodeType::kVolumeDB:
            defs.push_back ({ "Gain", -60.0, 24.0, 0.1, 0.0, "dB" });
            break;
        case MixNodeType::kBalance:
            defs.push_back ({ "Balance", -1.0, 1.0, 0.01, 0.0, "" });
            break;
        case MixNodeType::kPan:
            defs.push_back ({ "Pan", -1.0, 1.0, 0.01, 0.0, "" });
            break;
        case MixNodeType::kDelayMs:
            // 第 26 轮（用户报告"delay 完全没效果"）：原来是**纯延迟线**，
            // 默认 0ms 且没有湿度/反馈 —— 加了节点不改参数就听不出任何区别，
            // 对持续音源来说"整体后移"也几乎听不出来。改成主流 DAW 的回声延迟：
            // Delay（时间）+ Mix（干/湿）+ Feedback（重复次数），
            // 并给出开箱可听的默认值（250ms / 35% / 30%）。
            // 旧工程只存了 1 个参数值；读取按索引且有界（ProjectModel.cpp:434），
            // 新增的 Mix/Feedback 自动落到默认值，不会出错。
            defs.push_back ({ "Delay", 0.0, 5000.0, 0.01, 250.0, "ms" });
            defs.push_back ({ "Mix", 0.0, 1.0, 0.01, 0.35, "" });
            defs.push_back ({ "Feedback", 0.0, 0.95, 0.01, 0.30, "" });
            break;
        case MixNodeType::kDelayBeats:
            defs.push_back ({ "Delay", 0.03125, 32.0, 0.03125, 1.0, "beats" });
            defs.push_back ({ "Mix", 0.0, 1.0, 0.01, 0.35, "" });
            defs.push_back ({ "Feedback", 0.0, 0.95, 0.01, 0.30, "" });
            break;
        //======================================================================
        // 第 112 轮（用户："Delay 是指把一个音频信号存在那里，等一段时间再释放，
        // 而不是像常规语境的 Delay 效果"）：
        //   hold = 把输入写进缓冲，等 Hold 时间后把**那一份**原样放出来。
        //   ★ 无干声直通、无反馈、不重复 —— 与旧 delay（dry/wet + feedback 回声）
        //     是两种完全不同的效果。冲激输入只会在 Hold 处出现一次。
        //   参数只有 2 个：Hold 时间 + Level 释放电平。旧工程的 3 个参数
        //   （Delay/Mix/Feedback）在加载时显式迁移成 [Hold, 1.0]。
        //======================================================================
        case MixNodeType::kHoldMs:
            defs.push_back ({ "Hold", 0.0, 5000.0, 0.01, 250.0, "ms" });
            defs.push_back ({ "Level", 0.0, 1.0, 0.01, 1.0, "" });
            break;
        case MixNodeType::kHoldBeats:
            defs.push_back ({ "Hold", 0.03125, 32.0, 0.03125, 1.0, "beats" });
            defs.push_back ({ "Level", 0.0, 1.0, 0.01, 1.0, "" });
            break;
        // 第 112 轮：MIDI 事件处理参数。
        case MixNodeType::kMidiTranspose:
            defs.push_back ({ "Semitones", -24.0, 24.0, 1.0, 0.0, "st" });
            break;
        case MixNodeType::kMidiNormalize:
            defs.push_back ({ "Note", 0.0, 127.0, 1.0, 60.0, "" });
            defs.push_back ({ "Velocity", 1.0, 127.0, 1.0, 100.0, "" });
            defs.push_back ({ "Fix Pitch", 0.0, 1.0, 1.0, 1.0, "" });
            defs.push_back ({ "Fix Velocity", 0.0, 1.0, 1.0, 1.0, "" });
            break;
        case MixNodeType::kProbe:
            defs.push_back ({ "Listen", 0.0, 1.0, 1.0, 0.0, "" });
            break;
        case MixNodeType::kPitch:
            // 第 19 轮（用户问题 6）：单位为**音分**（cent），100 音分 = 半音；
            // 范围 ±2400 音分（±2 个八度）——再宽移调算法会明显破碎。
            defs.push_back ({ "Pitch", -2400.0, 2400.0, 1.0, 0.0, "cents" });
            break;
        case MixNodeType::kAudioInput:
            defs.push_back ({ "Input Gain", -60.0, 24.0, 0.1, 0.0, "dB" });
            break;
        case MixNodeType::kAudioOutput:
            defs.push_back ({ "Output Gain", -60.0, 24.0, 0.1, 0.0, "dB" });
            break;
        case MixNodeType::kFader:
            // 第 38 轮：推子 = 音量 + 声像两参数（与轨道推子同一套数学与量纲）。
            // 索引 0 = 音量（dB，-inf..+24），索引 1 = 声像（-1 全左 .. +1 全右）。
            // 第 40 轮（用户要求）：再加索引 2 = 音高（半音），**由弯音轮推动**。
            // 单位取半音而不是音分："演奏时随手推的弯音"用半音乐手才读得懂。
            // 第 176 轮（用户："让Fader的音量是0%到200%，其他vol节点不变"）：
            // 推子音量上限从 +24 dB（1585%）收到 +6.02 dB（= 线性 ×2 = 200%）。
            // 其他 vol 节点（kVolumeLin 0..2、kVolumeDB -60..+24 dB）保持不变。
            defs.push_back ({ "Volume", -60.0, 6.0206, 0.01, 0.0, "dB" });
            defs.push_back ({ "Pan", -1.0, 1.0, 0.01, 0.0, "" });
            defs.push_back ({ "Pitch", -24.0, 24.0, 0.01, 0.0, "st" });
            break;
        //======================================================================
        // 第 145 轮（批次 1）：内置混音处理三件套。
        //   eq   = 低架 + 中峰 + 高架（增益 0 dB 的那一段 DSP 直通，见 MixProcDsp.cpp）
        //   comp = 前馈零延迟压缩器（第 2 批才做 lookahead + PDC）
        //   rvrb = Freeverb + 预延迟（干湿为线性交叉，详见 DSP 实现）
        //======================================================================
        case MixNodeType::kEq:
            defs.push_back ({ juce::String (u8"低频增益"), -18.0, 18.0, 0.1, 0.0, "dB" });
            defs.push_back ({ juce::String (u8"低频频率"), 40.0, 600.0, 1.0, 120.0, "Hz" });
            defs.push_back ({ juce::String (u8"中频增益"), -18.0, 18.0, 0.1, 0.0, "dB" });
            defs.push_back ({ juce::String (u8"中频频率"), 200.0, 6000.0, 1.0, 1200.0, "Hz" });
            defs.push_back ({ juce::String (u8"中频 Q"), 0.3, 8.0, 0.01, 0.9, "" });
            defs.push_back ({ juce::String (u8"高频增益"), -18.0, 18.0, 0.1, 0.0, "dB" });
            defs.push_back ({ juce::String (u8"高频频率"), 2000.0, 16000.0, 1.0, 8000.0, "Hz" });
            break;
        case MixNodeType::kCompressor:
            defs.push_back ({ juce::String (u8"阈值"), -60.0, 0.0, 0.1, -18.0, "dB" });
            defs.push_back ({ juce::String (u8"压缩比"), 1.0, 20.0, 0.1, 4.0, "" });
            defs.push_back ({ juce::String (u8"启动"), 0.1, 100.0, 0.1, 10.0, "ms" });
            defs.push_back ({ juce::String (u8"释放"), 10.0, 1000.0, 1.0, 120.0, "ms" });
            defs.push_back ({ juce::String (u8"拐点"), 0.0, 24.0, 0.5, 6.0, "dB" });
            defs.push_back ({ juce::String (u8"补偿增益"), 0.0, 24.0, 0.1, 0.0, "dB" });
            break;
        case MixNodeType::kReverb:
            defs.push_back ({ juce::String (u8"房间大小"), 0.0, 1.0, 0.01, 0.6, "" });
            defs.push_back ({ juce::String (u8"阻尼"), 0.0, 1.0, 0.01, 0.5, "" });
            defs.push_back ({ juce::String (u8"预延迟"), 0.0, 200.0, 1.0, 20.0, "ms" });
            defs.push_back ({ juce::String (u8"宽度"), 0.0, 1.0, 0.01, 1.0, "" });
            defs.push_back ({ juce::String (u8"干湿"), 0.0, 1.0, 0.01, 0.25, "" });
            break;
        //======================================================================
        // 第 176 轮（用户："做内置limiter"）：内置限幅器。
        //   索引 0 = 阈值（同时就是输出上限，dB）
        //   索引 1 = 释放（ms）
        //   索引 2 = 补偿增益（dB，先进限幅器再削顶，等价于"驱动量"）
        //   ★ 零延迟：瞬时压下、按释放时间回升，保证**逐样本**不超过阈值。
        //======================================================================
        case MixNodeType::kLimiter:
            defs.push_back ({ juce::String (u8"阈值"), -36.0, 0.0, 0.1, -6.0, "dB" });
            defs.push_back ({ juce::String (u8"释放"), 1.0, 2000.0, 1.0, 80.0, "ms" });
            defs.push_back ({ juce::String (u8"补偿增益"), 0.0, 24.0, 0.1, 0.0, "dB" });
            break;
        //======================================================================
        // 第 148 轮（批次 4）：内置采样器。
        //   samp = 单采样槽（路径存在节点 plugin.identifier，照插件节点的存法）
        //          + 音符移调（NoteOn 与根音差值映射到跨度范围内）+ ADSR + 循环。
        //   音高跨度 = 根音上下各 span 半音（超出夹住），线性插值重采样。
        //======================================================================
        case MixNodeType::kSampler:
            defs.push_back ({ juce::String (u8"根音"), 24.0, 96.0, 1.0, 60.0, "" });
            defs.push_back ({ juce::String (u8"音高跨度"), 1.0, 48.0, 1.0, 12.0, "st" });
            defs.push_back ({ juce::String (u8"起音"), 0.0, 2000.0, 1.0, 5.0, "ms" });
            defs.push_back ({ juce::String (u8"释音"), 1.0, 4000.0, 1.0, 200.0, "ms" });
            defs.push_back ({ juce::String (u8"增益"), -24.0, 24.0, 0.1, 0.0, "dB" });
            defs.push_back ({ juce::String (u8"循环"), 0.0, 1.0, 1.0, 0.0, "" });
            break;
        //======================================================================
        // 第 153 轮：原生 SF2 采样器。
        //   sf2 = SoundFont 2 播放器（路径 + bank + program 存在节点 plugin）。
        //         音高/循环/包络全部来自音色库的 zone 定义，这里只留两项
        //         用户真的会去动的：总增益、释音倍率（缩短尾巴做 layering）。
        //======================================================================
        case MixNodeType::kSf2:
            // 第 166 轮（用户："SF2 采样器没有和其他有统一标准（ADSR）"）：
            // 0..1 是两个原有参数（**顺序不能动** —— 老工程按位置存参数值），
            // 2..5 是新加的统一 ADSR，名字/单位与 3x Osc、Bit Invader 完全一致。
            //   默认 0 / 0 / 1 / 0 = 完全跟随音色库自带包络（升级不改变老工程听感）。
            defs.push_back ({ juce::String (u8"增益"), -24.0, 24.0, 0.1, 0.0, "dB" });
            defs.push_back ({ juce::String (u8"释音倍率"), 0.1, 10.0, 0.01, 1.0, "x" });
            defs.push_back ({ juce::String (u8"起音"), 0.0, 2000.0, 1.0, 0.0, "ms" });
            defs.push_back ({ juce::String (u8"衰减"), 0.0, 4000.0, 1.0, 0.0, "ms" });
            defs.push_back ({ juce::String (u8"持续"), 0.0, 1.0, 0.01, 1.0, "" });
            defs.push_back ({ juce::String (u8"释音"), 0.0, 6000.0, 1.0, 0.0, "ms" });
            break;
        //======================================================================
        // 第 154 轮：3x Osc（三振荡器内置乐器）。
        //   参数顺序 = DSP 分支里的硬编码下标，两者必须同步（改动要一起改）：
        //     0..2   OSC1 波形 / 音量 / 半音
        //     3..5   OSC2 波形 / 音量 / 半音
        //     6..8   OSC3 波形 / 音量 / 半音
        //     9..12  ADSR（起音 / 衰减 / 持续 / 释音）
        //     13     总增益
        //   波形：0 正弦 / 1 三角 / 2 锯齿 / 3 方波 / 4 噪声。
        //   默认 = 两个锯齿轻微失谐 + 一个三角，出箱即可听（不是"按了没声音")。
        //======================================================================
        case MixNodeType::kOsc3:
            defs.push_back ({ juce::String (u8"OSC1 波形"), 0.0, 4.0, 1.0, 2.0, "" });
            defs.push_back ({ juce::String (u8"OSC1 音量"), 0.0, 1.0, 0.01, 0.55, "" });
            defs.push_back ({ juce::String (u8"OSC1 半音"), -24.0, 24.0, 1.0, 0.0, "st" });
            defs.push_back ({ juce::String (u8"OSC2 波形"), 0.0, 4.0, 1.0, 2.0, "" });
            defs.push_back ({ juce::String (u8"OSC2 音量"), 0.0, 1.0, 0.01, 0.45, "" });
            defs.push_back ({ juce::String (u8"OSC2 半音"), -24.0, 24.0, 1.0, 0.0, "st" });
            defs.push_back ({ juce::String (u8"OSC3 波形"), 0.0, 4.0, 1.0, 1.0, "" });
            defs.push_back ({ juce::String (u8"OSC3 音量"), 0.0, 1.0, 0.01, 0.35, "" });
            defs.push_back ({ juce::String (u8"OSC3 半音"), -24.0, 24.0, 1.0, 12.0, "st" });
            defs.push_back ({ juce::String (u8"起音"), 0.0, 2000.0, 1.0, 4.0, "ms" });
            defs.push_back ({ juce::String (u8"衰减"), 0.0, 4000.0, 1.0, 250.0, "ms" });
            defs.push_back ({ juce::String (u8"持续"), 0.0, 1.0, 0.01, 0.85, "" });
            defs.push_back ({ juce::String (u8"释音"), 1.0, 6000.0, 1.0, 180.0, "ms" });
            defs.push_back ({ juce::String (u8"增益"), -24.0, 24.0, 0.1, -6.0, "dB" });
            break;
        //======================================================================
        // 第 156 轮：Bit Invader（手绘波表合成器）。
        //   参数顺序 = DSP 分支里的硬编码下标，两者必须同步：
        //     0  周期（一个波形周期被量化成多少档）—— 越小越"糙"（8-bit 味）
        //     1  插值（0 = 阶梯 / 1 = 线性）
        //     2  音量
        //     3  声像
        //     4  移调（半音）
        //     5  微调（音分）
        //     6..9  ADSR（起音 / 衰减 / 持续 / 释音）
        //     10 总增益
        //   波表本身不在参数里（见 MixNode::wavetable）。
        //======================================================================
        case MixNodeType::kBitInvader:
            defs.push_back ({ juce::String (u8"周期"), 4.0, 1024.0, 1.0, 100.0, "" });
            defs.push_back ({ juce::String (u8"插值"), 0.0, 1.0, 1.0, 1.0, "" });
            defs.push_back ({ juce::String (u8"音量"), 0.0, 1.0, 0.01, 0.8, "" });
            defs.push_back ({ juce::String (u8"声像"), -1.0, 1.0, 0.01, 0.0, "" });
            defs.push_back ({ juce::String (u8"移调"), -24.0, 24.0, 1.0, 0.0, "st" });
            defs.push_back ({ juce::String (u8"微调"), -100.0, 100.0, 1.0, 0.0, "ct" });
            defs.push_back ({ juce::String (u8"起音"), 0.0, 2000.0, 1.0, 2.0, "ms" });
            defs.push_back ({ juce::String (u8"衰减"), 0.0, 4000.0, 1.0, 180.0, "ms" });
            defs.push_back ({ juce::String (u8"持续"), 0.0, 1.0, 0.01, 0.9, "" });
            defs.push_back ({ juce::String (u8"释音"), 1.0, 6000.0, 1.0, 120.0, "ms" });
            defs.push_back ({ juce::String (u8"增益"), -24.0, 24.0, 0.1, -6.0, "dB" });
            break;
        default:
            break;
    }
    return defs;
}

//==============================================================================
juce::String MixNodeTypeName (MixNodeType type)
{
    switch (type)
    {
        case MixNodeType::kAudioIn:           return "Audio In";
        case MixNodeType::kMidiIn:            return "Midi In";
        case MixNodeType::kTrackAudioOut:     return "Track Audio Out";
        case MixNodeType::kPluginFX:          return "Plugin FX";
        case MixNodeType::kPluginInstrument:  return "Plugin Instrument";
        case MixNodeType::kBroadcastSender:   return "Broadcast Sender";
        case MixNodeType::kBroadcastReceiver: return "Broadcast Receiver";
        case MixNodeType::kGroupAudioIn:      return "Group Audio In";
        case MixNodeType::kGroupAudioOut:     return "Group Audio Out";
        case MixNodeType::kCombine:           return "Combine";
        case MixNodeType::kSplit:             return "Split";
        case MixNodeType::kCrossover:         return "Crossover";
        case MixNodeType::kSwap:              return "Swap";
        case MixNodeType::kMonoFold:          return "Mono Fold";
        case MixNodeType::kVolumeLin:         return "Volume Lin";
        case MixNodeType::kVolumeDB:          return "Volume dB";
        case MixNodeType::kBalance:           return "Balance";
        case MixNodeType::kPan:               return "Pan";
        case MixNodeType::kDelayMs:           return "Delay";
        case MixNodeType::kDelayBeats:        return "Delay";
        case MixNodeType::kMeter:             return "Meter";
        case MixNodeType::kProbe:             return "Probe";
        case MixNodeType::kEnv:               return "Envelope";
        case MixNodeType::kPitch:             return "Pitch";
        case MixNodeType::kAudioInput:           return "Audio Input";
        case MixNodeType::kAudioOutput:          return "Audio Output";
        case MixNodeType::kFader:                return "Fader";
        case MixNodeType::kPolarity:             return "Polarity Invert";
        case MixNodeType::kHoldMs:               return "Hold (ms)";
        case MixNodeType::kHoldBeats:            return "Hold (beats)";
        case MixNodeType::kMidiTranspose:        return "MIDI Transpose";
        case MixNodeType::kMidiNormalize:        return "MIDI Normalize";
        case MixNodeType::kMidiSender:           return "MIDI Sender";
        case MixNodeType::kMidiReceiver:         return "MIDI Receiver";
        // 第 145 轮（批次 1）：内置混音处理三件套。
        case MixNodeType::kEq:                   return "EQ";
        case MixNodeType::kCompressor:           return "Compressor";
        case MixNodeType::kReverb:               return "Reverb";
        // 第 148 轮（批次 4）：内置采样器。
        case MixNodeType::kSampler:              return "Sampler";
        // 第 153 轮：原生 SF2 采样器。
        case MixNodeType::kSf2:                  return "SF2 Player";
        // 第 154 轮：内置乐器 3x Osc。
        case MixNodeType::kOsc3:                 return "3x Osc";
        // 第 156 轮：内置乐器 Bit Invader。
        case MixNodeType::kBitInvader:           return "Bit Invader";
        // 第 176 轮：内置限幅器。
        case MixNodeType::kLimiter:               return "Limiter";
        default:                              return "Unknown Node";
    }
}

juce::String MixNodeTypeDefaultTitle (MixNodeType type)
{
    switch (type)
    {
        case MixNodeType::kAudioIn:           return "Audio In";
        case MixNodeType::kMidiIn:            return "Midi In";
        case MixNodeType::kTrackAudioOut:     return "Track Out";
        case MixNodeType::kPluginFX:          return "Plugin FX";
        case MixNodeType::kPluginInstrument:  return "Plugin Instrument";
        case MixNodeType::kBroadcastSender:   return "Broadcast Sender";
        case MixNodeType::kBroadcastReceiver: return "Broadcast Receiver";
        case MixNodeType::kGroupAudioIn:      return "Group Audio In";
        case MixNodeType::kGroupAudioOut:     return "Group Audio Out";
        case MixNodeType::kCombine:           return "com";
        case MixNodeType::kSplit:             return "sep";
        case MixNodeType::kCrossover:         return "spl";
        case MixNodeType::kSwap:              return "chg";
        case MixNodeType::kMonoFold:          return "mono";
        case MixNodeType::kVolumeLin:         return "vol";
        case MixNodeType::kVolumeDB:          return "vol";
        case MixNodeType::kBalance:           return "bal";
        case MixNodeType::kPan:               return "pan";
        case MixNodeType::kDelayMs:           return "delay";
        case MixNodeType::kDelayBeats:        return "delay";
        case MixNodeType::kMeter:             return "meter";
        case MixNodeType::kProbe:             return "probe";
        case MixNodeType::kEnv:               return "env";
        case MixNodeType::kPitch:             return "pitch";
        case MixNodeType::kAudioInput:           return "a-in";
        case MixNodeType::kAudioOutput:          return "a-out";
        case MixNodeType::kFader:                return "Fader";
        case MixNodeType::kPolarity:             return "inv";
        case MixNodeType::kHoldMs:               return "hold";
        case MixNodeType::kHoldBeats:            return "hold";
        case MixNodeType::kMidiTranspose:        return "trans";
        case MixNodeType::kMidiNormalize:        return "norm";
        case MixNodeType::kMidiSender:           return "m-send";
        case MixNodeType::kMidiReceiver:         return "m-recv";
        // 第 145 轮（批次 1）：节点框宽度有限，标题保持短名。
        case MixNodeType::kEq:                   return "EQ 3";
        case MixNodeType::kCompressor:           return "Comp";
        case MixNodeType::kReverb:               return "Reverb";
        // 第 148 轮（批次 4）：内置采样器（默认标题 "Sampler"）。
        case MixNodeType::kSampler:              return "Sampler";
        // 第 153 轮：SF2 采样器（默认标题 "SF2"）。
        case MixNodeType::kSf2:                  return "SF2";
        // 第 154 轮：3x Osc（默认标题 "3xOsc"）。
        case MixNodeType::kOsc3:                 return "3xOsc";
        // 第 156 轮：Bit Invader（默认标题 "BitInvader"）。
        case MixNodeType::kBitInvader:           return "bwave";
        // 第 176 轮：内置限幅器（默认标题 "Limiter"）。
        case MixNodeType::kLimiter:               return "Limiter";
        default:                              return "Node";
    }
}

juce::String PinDataTypeName (PinDataType type)
{
    return type == PinDataType::kAudio ? juce::String ("Audio") : juce::String ("Midi");
}

//==============================================================================
MixError MixError::TypeMismatch (PinDataType source_type, PinDataType dest_type)
{
    MixError error;
    error.kind = MixErrorKind::kTypeMismatch;
    error.message = juce::String (u8"类型错误：无法连接 [") + PinDataTypeName (source_type)
                    + juce::String (u8"] 至 [") + PinDataTypeName (dest_type)
                    + juce::String (u8"] 端口");
    return error;
}

MixError MixError::PinNotFound (MixNodeID node_id, int pin_index)
{
    MixError error;
    error.kind = MixErrorKind::kPinNotFound;
    error.message = juce::String (u8"引脚不存在：Node=") + juce::String (node_id)
                    + juce::String (u8", Pin=") + juce::String (pin_index);
    return error;
}

MixError MixError::PinDirection()
{
    MixError error;
    error.kind = MixErrorKind::kPinDirection;
    error.message = juce::String (u8"连接错误：源必须是输出引脚，目标必须是输入引脚");
    return error;
}

MixError MixError::NodeNotFound (MixNodeID node_id)
{
    MixError error;
    error.kind = MixErrorKind::kNodeNotFound;
    error.message = juce::String (u8"节点不存在：Node=") + juce::String (node_id);
    return error;
}

MixError MixError::PluginNodeNotLoaded (MixNodeID node_id)
{
    MixError error;
    error.kind = MixErrorKind::kPluginNodeNotLoaded;
    error.message = juce::String (u8"插件节点未加载：Node=") + juce::String (node_id);
    return error;
}

MixError MixError::ConnectionExists (const MixPinID& source, const MixPinID& dest)
{
    MixError error;
    error.kind = MixErrorKind::kConnectionExists;
    error.message = juce::String (u8"连接已存在：Node=") + juce::String (source.node_id)
                    + juce::String (u8" Pin=") + juce::String (source.pin_index)
                    + juce::String (u8" -> Node=") + juce::String (dest.node_id)
                    + juce::String (u8" Pin=") + juce::String (dest.pin_index);
    return error;
}

MixError MixError::LayoutError (const juce::String& detail)
{
    MixError error;
    error.kind = MixErrorKind::kLayoutError;
    error.message = juce::String (u8"图布局错误：") + detail;
    return error;
}

MixError MixError::BroadcastConflict (const juce::String& label, int existing_track_id)
{
    MixError error;
    error.kind = MixErrorKind::kBroadcastConflict;
    error.message = juce::String (u8"广播标签冲突：\"") + label
                    + juce::String (u8"\" 已被轨道 ") + juce::String (existing_track_id)
                    + juce::String (u8" 的发送器使用");
    return error;
}

MixError MixError::BroadcastSourceMissing (const juce::String& label)
{
    MixError error;
    error.kind = MixErrorKind::kBroadcastSourceMissing;
    error.message = juce::String (u8"广播源丢失：标签 \"") + label
                    + juce::String (u8"\" 的发送器不存在");
    return error;
}

MixError MixError::UnsupportedNodeType (MixNodeType type)
{
    MixError error;
    error.kind = MixErrorKind::kUnsupportedNodeType;
    error.message = juce::String (u8"暂不支持的节点类型：") + MixNodeTypeName (type);
    return error;
}

MixError MixError::InvalidArgument (const juce::String& detail)
{
    MixError error;
    error.kind = MixErrorKind::kInvalidArgument;
    error.message = juce::String (u8"参数错误：") + detail;
    return error;
}

//==============================================================================
MixError ValidateConnectionTypes (PinDataType source_type, PinDataType dest_type)
{
    if (source_type != dest_type)
        return MixError::TypeMismatch (source_type, dest_type);
    return MixError::Ok();
}

//==============================================================================
// 按节点实例（含 com/spl 可调引脚数）创建标准引脚定义（第 12 轮）。
std::vector<MixPin> CreatePinsForNode (const MixNode& node)
{
    std::vector<MixPin> pins;
    int index = 0;
    const auto add_pin = [&] (PinKind kind, PinDataType data_type, PinVisualType visual_type,
                              int physical_channel, int num_channels)
    {
        MixPin pin;
        pin.id.node_id = node.id;
        pin.id.pin_index = index++;
        pin.node_id = node.id;
        pin.kind = kind;
        pin.data_type = data_type;
        pin.visual_type = visual_type;
        pin.physical_channel = physical_channel;
        pin.num_channels = num_channels;
        pins.push_back (pin);
    };

    const int n_in = juce::jlimit (2, 16, node.num_input_pins);
    const int n_out = juce::jlimit (2, 16, node.num_output_pins);

    switch (node.type)
    {
        case MixNodeType::kCombine:
            // com：n 个立体声输入（物理通道 2i/2i+1）+ 1 个立体声输出。
            for (int i = 0; i < n_in; ++i)
                add_pin (PinKind::kInput, PinDataType::kAudio, PinVisualType::kMainAudio, 2 * i,
                         kAudioChannelsPerPin);
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            break;

        case MixNodeType::kSplit:
            // sep：1 立体声输入 + 2 个单声道输出（物理通道 0 / 1）。
            add_pin (PinKind::kInput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 0, 1);
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 1, 1);
            break;

        case MixNodeType::kCrossover:
            // spl：1 立体声输入 + n 个立体声输出（物理通道 2i/2i+1）。
            add_pin (PinKind::kInput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            for (int i = 0; i < n_out; ++i)
                add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 2 * i,
                         kAudioChannelsPerPin);
            break;

        case MixNodeType::kMonoFold:
            // mono：1 立体声输入 + 1 单声道输出。
            add_pin (PinKind::kInput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 0, 1);
            break;

        case MixNodeType::kAudioIn:
            // 设备输入：1 个立体声主音频输出（L/R = 0/1）。
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            break;

        case MixNodeType::kMidiIn:
            // 设备 MIDI 输入：1 个 MIDI 输出。
            add_pin (PinKind::kOutput, PinDataType::kMidi, PinVisualType::kMidi, 0, 1);
            break;

        case MixNodeType::kTrackAudioOut:
        case MixNodeType::kGroupAudioOut:
            // 轨道输出：1 个立体声主音频输入。音量/声像 DSP 固定在本节点内部。
            add_pin (PinKind::kInput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            break;

        case MixNodeType::kPluginFX:
            // 效果器：主输入（立体声，L/R = 0/1）+ 侧链输入（立体声，L/R = 2/3）+ 主输出。
            add_pin (PinKind::kInput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            add_pin (PinKind::kInput, PinDataType::kAudio, PinVisualType::kSidechainAudio, 2,
                     kAudioChannelsPerPin);
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            break;

        case MixNodeType::kPluginInstrument:
            // 乐器：MIDI 输入（紫色）+ 音频输出。
            add_pin (PinKind::kInput, PinDataType::kMidi, PinVisualType::kMidi, 0, 1);
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            break;

        case MixNodeType::kSampler:
            // 第 148 轮：内置采样器与 VST3 乐器同引脚布局 —— MIDI 输入（紫色）
            // + 立体声音频输出。没有音频输入引脚（采样来自文件，不吃输入信号）。
            add_pin (PinKind::kInput, PinDataType::kMidi, PinVisualType::kMidi, 0, 1);
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            break;

        case MixNodeType::kSf2:
            // 第 153 轮：SF2 采样器与采样器同布局（MIDI 入 / 立体声出）。
            add_pin (PinKind::kInput, PinDataType::kMidi, PinVisualType::kMidi, 0, 1);
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            break;

        case MixNodeType::kOsc3:
            // 第 154 轮：3x Osc 与采样器/插件乐器同布局（MIDI 入 / 立体声出）。
            add_pin (PinKind::kInput, PinDataType::kMidi, PinVisualType::kMidi, 0, 1);
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            break;

        case MixNodeType::kBitInvader:
            // 第 156 轮：Bit Invader 与其它内置乐器同布局（MIDI 入 / 立体声出）。
            add_pin (PinKind::kInput, PinDataType::kMidi, PinVisualType::kMidi, 0, 1);
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            break;

        //======================================================================
        // 第 112 轮：MIDI 事件节点。引脚必须是 PinDataType::kMidi ——
        // 落到 default 会拿到立体声音频引脚，MIDI 连线就永远建不起来。
        // 收发器的引脚类型跟广播源一致（sender 只有输入，receiver 只有输出）。
        //======================================================================
        case MixNodeType::kMidiTranspose:
        case MixNodeType::kMidiNormalize:
            add_pin (PinKind::kInput, PinDataType::kMidi, PinVisualType::kMidi, 0, 1);
            add_pin (PinKind::kOutput, PinDataType::kMidi, PinVisualType::kMidi, 0, 1);
            break;

        case MixNodeType::kMidiSender:
            add_pin (PinKind::kInput, PinDataType::kMidi, PinVisualType::kMidi, 0, 1);
            break;

        case MixNodeType::kMidiReceiver:
            add_pin (PinKind::kOutput, PinDataType::kMidi, PinVisualType::kMidi, 0, 1);
            break;

        case MixNodeType::kBroadcastSender:
            // 广播发送器：1 个音频输入。
            add_pin (PinKind::kInput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            break;

        case MixNodeType::kBroadcastReceiver:
            // 广播接收器：输出类型动态跟随所选广播源（默认音频）。
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            break;

        case MixNodeType::kGroupAudioIn:
            // 组轨道输入：输入（求和进入组链）+ 输出（接组链处理/组输出）。
            add_pin (PinKind::kInput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            break;

        default:
            // 其余内置 DSP 节点：1 立体声输入 + 1 立体声输出。
            add_pin (PinKind::kInput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            add_pin (PinKind::kOutput, PinDataType::kAudio, PinVisualType::kMainAudio, 0,
                     kAudioChannelsPerPin);
            break;
    }
    return pins;
}

//==============================================================================
std::vector<MixPin> CreatePinsForType (MixNodeID node_id, MixNodeType type)
{
    MixNode node;
    node.id = node_id;
    node.type = type;
    return CreatePinsForNode (node);
}

//==============================================================================
MixError BroadcastRegistry::Register (const juce::String& label, const BroadcastSourceInfo& info,
                                      bool allow_overwrite)
{
    const juce::String trimmed = label.trim();
    if (trimmed.isEmpty())
        return MixError::InvalidArgument (juce::String (u8"广播标签不能为空"));

    const auto it = _entries.find (trimmed);
    if (it != _entries.end())
    {
        // 同一源重复注册视为幂等；不同源需要用户确认覆盖。
        if (it->second.source_node_id != info.source_node_id && ! allow_overwrite)
            return MixError::BroadcastConflict (trimmed, it->second.source_track_id);
    }

    _entries[trimmed] = info;
    return MixError::Ok();
}

bool BroadcastRegistry::Unregister (const juce::String& label, MixNodeID source_node_id)
{
    const auto it = _entries.find (label);
    if (it == _entries.end())
        return false;
    if (it->second.source_node_id != source_node_id)
        return false;
    _entries.erase (it);
    return true;
}

void BroadcastRegistry::UnregisterTrack (int track_id)
{
    for (auto it = _entries.begin(); it != _entries.end();)
    {
        if (it->second.source_track_id == track_id)
            it = _entries.erase (it);
        else
            ++it;
    }
}

bool BroadcastRegistry::GetSource (const juce::String& label, BroadcastSourceInfo& out_info) const noexcept
{
    const auto it = _entries.find (label);
    if (it == _entries.end())
        return false;
    out_info = it->second;
    return true;
}

bool BroadcastRegistry::HasLabel (const juce::String& label) const noexcept
{
    return _entries.find (label) != _entries.end();
}

juce::StringArray BroadcastRegistry::GetLabels() const
{
    juce::StringArray labels;
    for (const auto& entry : _entries)
        labels.add (entry.first);
    return labels;
}

} // namespace august
