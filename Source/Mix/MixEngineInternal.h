#pragma once

//==============================================================================
// MixEngine 内部（非公开）共享声明：**只给 Source/Mix/*.cpp 用**，不要被 UI/Model 包含。
//
// 为什么单独一个头：MixEngine.cpp 被拆成多个 .cpp，
// 其中"图渲染 SEH 防护"这一段被 MixGraph.cpp（ProcessBlock）与 MixEngine.cpp
// （构造/析构）共同需要。放在这里保证只有一份实现，避免 ODR 冲突。
//==============================================================================

#include <JuceHeader.h>

#include "MixModels.h"

namespace august
{

// 插件参数监听（第 11 轮，Bug：修复 VST3 插件参数未进入"最近控件"列表）。
// 每个插件节点注册一个监听器；参数变化（含插件原生界面 / 宿主 UI）时回调
// on_changed（可能来自音频线程——调用方需自行跳回 UI 线程）。
//
// 第 20 轮：定义从 MixEngine.cpp 移到这里 —— MixEngine 拆成多个 .cpp 后，
// MixNodes.cpp（注册监听）与 MixNodesInternal.cpp（创建/销毁节点时清理）都要
// 看到完整类型（unique_ptr 的析构需要 complete type，否则 MSVC C2027）。
struct PluginParamListener final : public juce::AudioProcessorListener
{
    MixNodeID node_id = kInvalidNodeID;
    std::function<void (MixNodeID, int)> on_changed;
    // 第 52 轮：插件原生界面的参数"手势"（VST3 begin/endChangeGesture）。
    // 参数 = (节点 ID, 参数下标, 是否"开始")。**只有插件界面上的真实用户操作**
    // 才会发手势；宿主自己 setValueNotifyingHost 不会 —— 所以它就是"人手在拧"
    // 的干净判据（详见 AudioEngine::HandlePendingPluginGestures 的说明）。
    // ⚠️ 可能在**音频线程**被调用 → 回调里只许存原子量，不许碰模型/分配/加锁。
    std::function<void (MixNodeID, int, bool)> on_gesture;

    void audioProcessorParameterChanged (juce::AudioProcessor* processor,
                                         int parameter_index, float new_value) override
    {
        ignoreUnused (processor, new_value);
        if (on_changed)
            on_changed (node_id, parameter_index);
    }

    void audioProcessorParameterChangeGestureBegin (juce::AudioProcessor* processor,
                                                    int parameter_index) override
    {
        ignoreUnused (processor);
        if (on_gesture)
            on_gesture (node_id, parameter_index, true);
    }

    void audioProcessorParameterChangeGestureEnd (juce::AudioProcessor* processor,
                                                  int parameter_index) override
    {
        ignoreUnused (processor);
        if (on_gesture)
            on_gesture (node_id, parameter_index, false);
    }

    void audioProcessorChanged (juce::AudioProcessor* processor,
                                const juce::AudioProcessorListener::ChangeDetails& details) override
    {
        ignoreUnused (processor, details);
    }
};

// 图渲染崩溃信息（__except 过滤器内是 POD 写入，不分配、不记日志）。
struct GraphCrashInfo
{
    unsigned int code = 0;      // SEH 异常码
    void* address = nullptr;    // 故障指令地址
};

// 在 __try 里调用插件/图的 processBlock：
//   返回 true  = 正常渲染完成；
//   返回 false = 该块崩溃（异常信息写进 crash_out），调用方负责静音本块。
//
// 前提：本工程用 /EHa 编译（见 CMakeLists 的 august_config_flags）——SEH 异常
// 会触发 C++ 栈展开，释放 JUCE 图内部持有的 callback lock；若用 /EHsc，
// 崩溃后锁永占，下一块直接死锁（表现为"整个宿主功能全不能用"）。
bool ProcessGraphBlockSafely (juce::AudioProcessor* graph,
                              juce::AudioBuffer<float>& buffer,
                              juce::MidiBuffer& midi,
                              GraphCrashInfo* crash_out) noexcept;

//==============================================================================
// 第 53 轮（用户报告"关闭程序时会崩溃"）：**带 SEH 保护的"销毁"**。
//
// 真凶（用 `build/resolve.py` 解析崩溃栈得到的）落在第三方插件自己身上：
//
//     VST3ComponentHolder::terminate()                  <- 插件在这里读空指针（rcx=0x0）
//     VST3PluginInstanceHeadless::cleanup()
//     VST3PluginInstanceHeadless::~VST3PluginInstanceHeadless()
//     VST3PluginInstance::operator delete
//
// 也就是说：**插件自己的析构函数崩了**（实测 Shortcircuit XT.vst3，同偏移在改动前后
// 各崩一次）。别人的插件修不了，但可以让"它崩在销毁里"不把整个宿主一起带走 ——
// 与渲染用的 ProcessGraphBlockSafely 同一套手法。
//
// ⚠️ 异常分支必须**放弃这块内存**（`release()`），不能让它再去析构一次：
// `reset()` 已经执行到"delete 一半崩掉"，内部指针还在，若不 release 会在
// 隐式析构时**二次 delete** —— 又一次崩溃。
//==============================================================================
// 销毁整张图（会连带销毁所有插件实例）。返回 false = 某个插件在卸载时崩了
//（内存泄漏，但进程活着）。
bool DestroyGraphSafely (std::unique_ptr<juce::AudioProcessorGraph>& graph,
                         GraphCrashInfo* crash_out) noexcept;

// 从图里移除**单个**节点（= 销毁它持有的处理器/插件实例）。
// 返回 false = 该插件在卸载时崩了。
bool RemoveGraphNodeSafely (juce::AudioProcessorGraph& graph,
                            juce::AudioProcessorGraph::NodeID node_id,
                            GraphCrashInfo* crash_out) noexcept;

// 渲染缓冲预置容量（超出时按需增长）。
constexpr int kMaxRenderSamples = 8192;
// 插件至少 4 个输入通道才支持侧链（主 L/R = 0/1，侧链 L/R = 2/3）。
constexpr int kSidechainMinInputs = 4;

// 把单个片段混入输出缓冲（playhead 为该片段时间轴上的播放位置）。
// 返回是否命中片段（诊断计数用）。
// gain：片段级增益（用户问题 2：片段音量）。1 = 原始音量；0 = 静音（片段仍可见可调）。
// 定义在 MixEngine.cpp（与 TrackSourceProcessor 同文件，避免重复实现）。
bool MixClipIntoBuffer (juce::AudioBuffer<float>& buffer, const TrackClipPlaybackData& clip,
                        double playhead_beat, double bpm, double sample_rate,
                        float gain, const TempoCurve* tempo_curve = nullptr);

} // namespace august
