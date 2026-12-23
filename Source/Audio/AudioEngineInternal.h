//==============================================================================
// AudioEngineInternal.h —— AudioEngine 各实现文件共享的**私有**声明。
// （用户要求"拆分超长文件"）：AudioEngine.cpp 原本 4000+ 行，已按职责拆成
// 若干个翻译单元（Plugins / Midi / Audition / RouteSync / Snapshot / TrackParams /
// Device / TestHooks / Transport / Export），本头文件收纳原先放在 AudioEngine.cpp
// 匿名命名空间里的常量与 SEH 辅助函数，供所有拆分后的实现文件共用。
// 约定：
// · 这里的内容**不是**公开 API，不要被 Source/Audio 以外的代码包含；
// · 常量用 inline（C++17）避免每个翻译单元各持一份；
// · 匿名命名空间里的名字仍是内部链接——与原实现语义一致（不需要导出符号）。
//==============================================================================
#pragma once

#include "AudioEngine.h"
#include "AppLog.h"
#include "Mix/MixLog.h"

#include <windows.h>
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <cstring>

namespace august {

namespace {
const juce::Identifier kPropTrackId { "id" };
const juce::Identifier kPropTrackType { "type" };
const juce::Identifier kPropTrackVolume { "volume" };
const juce::Identifier kPropTrackPan { "pan" };
const juce::Identifier kPropTrackMuted { "muted" };
const juce::Identifier kPropTrackSoloed { "soloed" };
// （MIDI 录制）：录音预备。引擎 TU 也需要它 —— 属性监听里要**忽略**它
// （它与播放无关，绝不能让它触发 RebuildPlaybackSnapshot 这种重活）。
const juce::Identifier kPropTrackArmed { "armed" };
const juce::Identifier kPropClipId { "id" };
const juce::Identifier kPropClipStartBeat { "startBeat" };
const juce::Identifier kPropClipLengthBeats { "lengthBeats" };
const juce::Identifier kPropClipFilePath { "filePath" };
const juce::Identifier kPropClipFileName { "fileName" };
// 多 take 录音（同 ProjectModelInternal.h 的定义，Audio 侧私有副本）。
// takePaths："path1|path2|…" 单字符串；activeTake：int，缺属性 = -1（播本体）。
const juce::Identifier kPropClipTakePaths { "takePaths" };
const juce::Identifier kPropClipActiveTake { "activeTake" };
// （用户问题 2）：片段音量（线性 0..1；1 = 原始音量，持久化到 .jhost）。
const juce::Identifier kPropClipGain { "gain" };
// 鼓机片段标记（音频鼓机的采样触发声部靠它识别）。
const juce::Identifier kPropClipDrum { "drumClip" };
const juce::Identifier kPropClipCcLanes { "ccLanes" };
const juce::Identifier kPropClipCcModes { "ccModes" };
// 片段内 MPE 表情事件（与 ProjectModelInternal.h 同名同义）。
const juce::Identifier kPropClipMpeEvents { "mpeEvents" };
const juce::Identifier kPropNoteChannel { "channel" };
// 【】音频片段基础编辑属性（与 ProjectModelInternal.h 的定义同名同义；
// 本头文件历来持有模型属性的私有副本，Audio 侧 TU 只 include 这里）。
const juce::Identifier kPropClipSourceOffsetBeats { "sourceOffsetBeats" };
const juce::Identifier kPropClipPolarityInvert { "polarityInvert" };
const juce::Identifier kPropClipFadeInBeats { "fadeInBeats" };
const juce::Identifier kPropClipFadeOutBeats { "fadeOutBeats" };
// （用户 4）：音频片段变速倍率（1 = 原速）。
const juce::Identifier kPropClipStretchRatio { "stretchRatio" };
// 音频片段跟随工程 BPM（warp 第一步）。
// followTempo：bool。缺属性 = **false**（不跟随）—— 老工程的语义是"改 BPM 不跟"，
// 用户可能已按不跟随排布好，升级不能悄悄改变行为。新片段由引擎在
// valueTreeChildAdded 时显式写 true（见 AudioEngine.cpp）。
const juce::Identifier kPropClipFollowTempo { "followTempo" };
// （用户定稿）：音频片段三模式。权威属性；followTempo 只用于迁移。
// "wsola" = 变速不变调 / "tape" = 变速变调 / "none" = 不变速。
const juce::Identifier kPropClipAudioMode { "audioMode" };
// sourceBpm：double，片段导入时的工程 BPM。缺属性或 <= 0 = 未知源速，
// 跟随无法计算 -> 退化为纯手动倍率（与行为一致，不算错误）。
const juce::Identifier kPropClipSourceBpm { "sourceBpm" };
inline const juce::Identifier kPropPatternGroupId { "patternGroupId" };
inline const juce::Identifier kPropAutoEnabled   { "autoEnabled" };     //  g
const juce::Identifier kPropPluginName { "pluginName" };
const juce::Identifier kPropPluginFormatName { "pluginFormatName" };
const juce::Identifier kPropPluginIdentifier { "pluginIdentifier" };
const juce::Identifier kPropPluginUid { "pluginUid" };
const juce::Identifier kPropPluginState { "pluginState" };
const juce::Identifier kPropNoteId { "id" };
const juce::Identifier kPropNotePitch { "pitch" };
const juce::Identifier kPropNoteStartBeat { "startBeat" };
const juce::Identifier kPropNoteLengthBeats { "lengthBeats" };
const juce::Identifier kPropNoteVelocity { "velocity" };
const juce::Identifier kPropNotePan { "pan" };
// （表现力层）：同 ProjectModelInternal.h 的定义（Audio 侧私有副本）。
const juce::Identifier kPropNoteExpression { "expression" };
// 同 ProjectModelInternal.h 的定义（Audio 侧私有副本）。
const juce::Identifier kPropNoteOneShot { "oneShot" };
const juce::Identifier kPropClipExpressionCc { "expressionCc" };
const juce::Identifier kNodeTracks { "Tracks" };
const juce::Identifier kNodeClips { "Clips" };
const juce::Identifier kNodeNotes { "Notes" };
const juce::Identifier kTypeTrack { "Track" };
const juce::Identifier kTypeClip { "Clip" };
const juce::Identifier kTypeGroup { "Group" };
// 拍比较容差（1/1920 拍 = 一个 MIDI tick）：远小于任何可听时值，又能吸收
// 网格吸附与序列化往返带来的浮点误差。音符调度的"左闭右开"判定靠它兜底
// （否则 4.0000000001 这种起点会被判成"在循环终点之后"而丢失）。
constexpr double kBeatEpsilon = 1.0 / 1920.0;
// （用户问题 6）：判定"这一块完全没有输出"的峰值阈值。
// 取 -80dB 左右——正常混音（哪怕只有一点点尾音）都远高于它，
// 而"图被打死/插件崩溃残留"的特征就是严格的 0。
constexpr float kSilentPeakThreshold = 1.0e-4f;
// （长时间运行稳定性）：静音看门狗的"本该有声"窗口（音频块数）。
// 为什么需要它：旧实现只要输出峰值低于 kSilentPeakThreshold 就累计
// _silent_block_streak，**与"这一段本来该不该有声音"无关**。于是一段安静的
// 间奏、纯鼓点的间隙、或者播放头停在空小节上，累计 96 块（512@44.1k ≈ 1.1 秒）
// 就会被判成"音频路径已死"，触发 RecoverAudioPath —— 重建整图 + 重开设备。
// 用户听到的是"放着放着突然断一下"，日志里是
// `audio path recovery #N: silent output for 346565 blocks while playing`
// （计数器一路涨到几十万，因为根本没人在它该清的时候清它）。
// 现在的判据：只有**最近 200 块（≈2.3 秒）内确实投递过 MIDI 事件、却仍然持续
// 静音**才算故障 —— 真正被打死的图（有音符要响却全静）会被抓住，
// 而"本来就没音符"的安静段落不会误报。
constexpr int kMidiActivityWindowBlocks = 200;
// （用户问题 1）：同音高"接管"时，NoteOff 相对本音符真实结束位置
// **允许的最大提前量**（采样）。
// 为什么需要这个上限：为了满足"同一采样上 NoteOff 必须排在 NoteOn 之前"，
// NoteOff 会被收紧到"下一个同音高起音 - 1"。但如果"下一个起音"的采样偏移
// 远小于本音符的真实结束偏移（跨块、浮点取整、下一个音符其实在更早的位置），
// 这个收紧会变成"把音符整块掐掉"——听感上就是音符短了一截。
// 取 64 个样本（48kHz 下约 1.3ms，远低于可听阈值）作为硬上限，两个不变量
// 因此可以同时成立：既保证 off 在 on 之前，又保证提前量不可听。
constexpr int kMaxEarlyOffSamples = 64;
const juce::Identifier kPropGroupId { "id" };

constexpr int kOfflineBlockSize = 512;

//==============================================================================
// SEH 防护：在 __try 中安全调用插件代码（setStateInformation / getStateInformation）。
// 插件崩溃只影响自身（该块静音/状态为空），宿主继续运行并记日志。
// 注意：__try 所在函数内不能有带析构的自动对象，全部通过参数/原始缓冲传递。
// （processBlock 的 SEH 防护在 MixEngine::ProcessBlock——接线。）

//==============================================================================
// （用户："大工程加载崩"）。日志显示崩溃发生在
// `load: restoring track 1 (1/7)` 之后 —— 即恢复第一条轨道（Vital）时。
// 现场 read at 0xffffffffffffffff / rax=0xdddddddd（Debug 未初始化堆）：
// 典型的"插件/扫描器内部读了坏指针"。
// 这类崩溃在**外部插件**里，宿主只能用 SEH 兜住。坑在于 MSVC 的 C2712：
// 只要 __try 所在函数里有"带析构的局部对象"（juce::String / unique_ptr ...）
// 就编译不过。所以拆成两层：
// · 内层 `Impl` 正常写 C++（可以随便用 String）；
// · 外层只有一个 __try + 一个 bool，不含任何析构对象。
// 崩溃时返回 false，调用方标记该插件无效并继续加载下一条轨道。
//==============================================================================
template <typename Fn>
inline bool CallWithSehGuard (Fn&& fn) noexcept
{
    // 注意：`Fn&&` 是引用（无析构），不在 __try 内构造任何对象。
    __try
    {
        fn();
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

inline bool RestorePluginStateSafely (juce::AudioProcessor* plugin,
                               const void* data, size_t size) noexcept
{
    __try
    {
        plugin->setStateInformation (data, (int) size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// 安全捕获插件状态：用 placement new 在栈缓冲上构造 MemoryBlock，
// 成功时把数据拷贝到 malloc 缓冲（调用方负责 free）。
inline bool CapturePluginStateSafely (juce::AudioProcessor* plugin,
                               void** out_data, size_t* out_size) noexcept
{
    alignas (juce::MemoryBlock) unsigned char storage[sizeof (juce::MemoryBlock)];

    __try
    {
        auto* block = new (storage) juce::MemoryBlock();
        plugin->getStateInformation (*block);

        size_t size = block->getSize();
        if (size > 0)
        {
            void* copy = std::malloc (size);
            if (copy != nullptr)
            {
                std::memcpy (copy, block->getData(), size);
                *out_data = copy;
                *out_size = size;
            }
            else
            {
                size = 0;
            }
        }

        block->~MemoryBlock();
        return size > 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}
} // namespace

} // namespace august
