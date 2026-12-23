#include "MixEngine.h"
#include "SincResample.h"
#include "MixEngineInternal.h"
#include "MixLog.h"
#include <algorithm>
#include <deque>

#include <windows.h>

#include <cmath>
//==============================================================================
// 轨道处理器实现：TrackOut（推子/声像/宿主侧音符表情）、TrackSource（AudioIn：
// 按播放头混音片段）、TrackMidiSource（MidiIn：把调度好的音符投给下游插件），
// 以及图渲染的 SEH 防护与片段混音工具。
// 从 MixEngine.cpp 拆出（工程规范：单文件 <= 1100 行）。同时拆出的还有：
// MixEngine.cpp        主总线（Master Limiter）+ MixEngine 编排与渲染
// MixInstrumentDsp.cpp 内置乐器 / GroupIn / Broadcast 收发处理器
// MixNodes*.cpp        节点与连线管理；MixProcDsp / MixPitchDsp 内置 DSP
//==============================================================================

namespace august {

namespace {

//==============================================================================
// 图渲染 SEH 防护：音频回调中的插件代码必须在 __try 中调用。
// 任何插件 processBlock 崩溃（AV/非法指令等）只让本块静音，宿主继续运行。
// 前提：目标必须用 /EHa 编译（SEH 异常会触发 C++ 栈展开，释放 JUCE 图内部
// 持有的 callback lock——否则崩溃后锁永占，下一块即死锁，表现为"功能全不能用"）。
// 注意：__try 所在函数内不能有带析构的自动对象，全部通过参数/原始缓冲传递。
// 崩溃信息只能在 __except 的**过滤器表达式**里取（GetExceptionInformation 的限制），
// 因此这里用一个过滤器函数写 POD，再返回 EXECUTE_HANDLER。
int CaptureGraphCrash (unsigned int code, void* info_ptr, GraphCrashInfo* crash_out) noexcept
{
    if (crash_out != nullptr)
    {
        crash_out->code = code;
        if (info_ptr != nullptr)
        {
            const auto* info = static_cast<EXCEPTION_POINTERS*> (info_ptr);
            crash_out->address = info->ExceptionRecord != nullptr
                                    ? info->ExceptionRecord->ExceptionAddress
                                    : nullptr;
        }
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

} // namespace

bool ProcessGraphBlockSafely (juce::AudioProcessor* graph,
                              juce::AudioBuffer<float>& buffer,
                              juce::MidiBuffer& midi,
                              GraphCrashInfo* crash_out) noexcept
{
    __try
    {
        graph->processBlock (buffer, midi);
        return true;
    }
    __except (CaptureGraphCrash (GetExceptionCode(), GetExceptionInformation(), crash_out))
    {
        return false;
    }
}

//==============================================================================
// （用户报告"关闭程序时会崩溃"）：插件**卸载**阶段的 SEH 保护。
// 详见 MixEngineInternal.h 的说明。核心两点：
// ① 崩在插件析构里 → 兜住，别把宿主一起带走；
// ② 兜住之后**必须放弃这块内存**（release）—— `reset()` 是在 delete 途中崩的，
// 内部指针还指着那块"删了一半"的对象，不放弃就会在隐式析构时二次 delete。
// ⚠️ `__try` 里**不能构造 class 类型的临时量**，否则 MSVC 报
// **C2712（"要求对象展开的函数中不能使用 __try"）**。
// · `g->reset()` 能写进 __try —— `unique_ptr::reset` 是 noexcept，且不造临时量；
// · `g->removeNode(NodeID{uid})` **不能** —— 形参按值传递，会在 __try 内
// 构造一个 NodeID 临时量（实测就是这条报 C2712）。
// 所以"有临时量"的那一句挪进跳板函数，`__try` 里只留一次 POD 实参的调用。
// ⚠️ 跳板**不能声明 noexcept**：/EHa 下 SEH 会转成 C++ 异常，而 noexcept 函数
// 让异常外逃会直接 std::terminate —— 那就白兜了。
//==============================================================================
namespace {

void RemoveGraphNodeTrampoline (juce::AudioProcessorGraph* g, juce::uint32 uid)
{
    g->removeNode (juce::AudioProcessorGraph::NodeID { uid });
}

bool ResetGraphInTry (void* graph_ptr, GraphCrashInfo* crash_out) noexcept
{
    auto* g = static_cast<std::unique_ptr<juce::AudioProcessorGraph>*> (graph_ptr);
    __try
    {
        g->reset();
        return true;
    }
    __except (CaptureGraphCrash (GetExceptionCode(), GetExceptionInformation(), crash_out))
    {
        return false;
    }
}

bool RemoveGraphNodeInTry (void* graph_ptr, juce::uint32 node_uid, GraphCrashInfo* crash_out) noexcept
{
    auto* g = static_cast<juce::AudioProcessorGraph*> (graph_ptr);
    __try
    {
        RemoveGraphNodeTrampoline (g, node_uid);
        return true;
    }
    __except (CaptureGraphCrash (GetExceptionCode(), GetExceptionInformation(), crash_out))
    {
        return false;
    }
}

} // namespace

bool DestroyGraphSafely (std::unique_ptr<juce::AudioProcessorGraph>& graph,
                         GraphCrashInfo* crash_out) noexcept
{
    if (graph == nullptr)
        return true;

    if (ResetGraphInTry (&graph, crash_out))
        return true;

    // 放弃所有权：内存泄漏（进程正要退出，可接受），但**绝不能**二次析构。
    graph.release();
    return false;
}

bool RemoveGraphNodeSafely (juce::AudioProcessorGraph& graph,
                            juce::AudioProcessorGraph::NodeID node_id,
                            GraphCrashInfo* crash_out) noexcept
{
    // 移除中途崩了：图内部状态可能不完整，但至少宿主活着。
    // 调用方负责记录/提示（见 MixEngine::EraseEngineNode）。
    return RemoveGraphNodeInTry (&graph, node_id.uid, crash_out);
}

// 把单个片段混入输出缓冲（playhead 为该片段时间轴上的播放位置））
// 返回是否命中片段（诊断计数用））
// gain：片段级增益（用户问题 2：片段音量）。1 = 原始音量；0 = 静音（片段仍可见可调）。
bool MixClipIntoBuffer (juce::AudioBuffer<float>& buffer, const TrackClipPlaybackData& clip,
                        double playhead_beat, double bpm, double sample_rate,
                        float gain, const TempoCurve* tempo_curve)
{
    if (clip.buffer == nullptr)
        return false;

    const double clip_end = clip.start_beat + clip.length_beats;
    if (playhead_beat < clip.start_beat || playhead_beat >= clip_end)
        return false;
    // 片段增益为 0（拉到最小）时直接跳过：省掉逐样本乘法，且不会留下 -0 噪声。
    if (gain <= 0.0f)
        return true;

    // （BPM 自动化下变速片段失真）：秒换算和块内步进必须匹配。
    // 旧实现：块首读位置用 start_bpm 的拍→秒换算（会随当前 BPM 推着走），
    // 块内却按快照生成时的固定倍率走 —— 一旦 Auto BPM 让当前块速度偏离
    // start_bpm，下一块起点就会跳过/倒回一段（每块一次，听感就是强失真）。
    // · tape：源位置只由源 BPM × 手动倍率决定，块内步长用当前 BPM 计算；
    // · wsola（已有预伸缩 buffer）：块内步长按当前 BPM / 生成 buffer 的 BPM，
    // 保证块与块连续（buffer 的重新生成/交叉淡化仍由快照负责）；
    // · none：按积分秒轴（原逻辑）。
    const double clip_bpm = clip.start_bpm > 0.0 ? clip.start_bpm : bpm;
    const double beats_per_second = clip_bpm / 60.0;
    const bool wsola_tape_fallback = clip.audio_mode == 1 && ! clip.buffer_prestretched;
    const bool tape_like = clip.audio_mode == 2 || wsola_tape_fallback;
    const double source_bpm_for_tape = clip.source_bpm > 0.0 ? clip.source_bpm : clip_bpm;
    const double manual_for_tape = clip.manual_stretch > 0.0 ? clip.manual_stretch : 1.0;
    double seconds_per_beat = 1.0 / juce::jmax (1.0, beats_per_second);
    if (tape_like)
        seconds_per_beat = (60.0 / juce::jmax (1.0, source_bpm_for_tape)) * manual_for_tape;
    // 【】源内偏移（拍）：切开右半段从源文件中段开始播放——
    // 把偏移折进"片段内相对时间"的起点，播放/插值逻辑完全不变。
    // 按 BPM 曲线映射好的 wsola 缓冲也使用项目真实秒轴（同 none）。
    const bool use_absolute_seconds = (clip.audio_mode == 0 || clip.tempo_mapped_wsola)
                                      && tempo_curve != nullptr;
    const double source_offset_seconds = clip.source_offset_beats * seconds_per_beat;
    double playhead_seconds = 0.0;
    if (use_absolute_seconds)
    {
        // （用户："Auto 变 BPM 会把 none 片段变成变速变调"）：
        // none 片段的读指针走**积分后的真实秒**，不再拿"拍差 ÷ 起点 BPM"。
        // 后者在 BPM 自动化中途改变时等于把音频按新速度播放 → 升调、提前读完。
        playhead_seconds = tempo_curve->SecondsAt (playhead_beat)
                           - tempo_curve->SecondsAt (clip.start_beat)
                           + source_offset_seconds;
    }
    else
    {
        playhead_seconds = (playhead_beat - clip.start_beat) * seconds_per_beat
                           + source_offset_seconds;
    }
    // （用户 4：变速）：读指针步长额外乘以变速倍率。
    // 倍率 > 1 → 每个输出样本跨过更多源样本 → 播得更快、音高更高（磁带式）；
    // 倍率 < 1 → 更慢更低。想"变速不变调"需要时间伸缩（后续可接 WSOLA）。
    double ratio = 1.0;
    if (tape_like)
        ratio = (clip.source_sample_rate / sample_rate)
                * (juce::jmax (1.0, bpm) / juce::jmax (1.0, source_bpm_for_tape))
                * manual_for_tape;
    else if (clip.tempo_mapped_wsola)
        ratio = clip.source_sample_rate / sample_rate;
    else if (clip.audio_mode == 1)
        ratio = (clip.source_sample_rate / sample_rate)
                * (juce::jmax (1.0, bpm) / juce::jmax (1.0, clip_bpm));
    else
        ratio = (clip.source_sample_rate / sample_rate)
                * juce::jlimit (0.25, 4.0, clip.stretch_ratio);
    // 磁带式变速变调的重采样从线性插值换成 16 抽头窗函数 sinc，
    // 加速/升调时自动做抗混叠低通（线性插值会把高频折回来，听起来发刺发脏）。
    // （性能）：Build 会算 65 相位 × 16 抽头的 sin/cos/窗函数，原来**每次
    // 调用都重建**（= 每个音频块、每个有声片段一次）。改成按 ratio 缓存的
    // thread_local 内核：倍率不变时零开销；ratio == 1（未变速、同源采样率）直接
    // 跳过 sinc 抽头，纯拷贝。
    double src_pos = playhead_seconds * clip.source_sample_rate;
    const int num_src_samples = clip.buffer->getNumSamples();
    const int num_channels = buffer.getNumChannels();
    // 修复：立体声片段逐通道混音（旧实现只读通道 0 复制到两通道，
    // 立体声片段右声道丢失；立体声片段经 sep 拆分后左右相同 = "sep 无效"）。
    const int clip_channels = clip.buffer->getNumChannels();
    const bool unity_resample = std::abs (ratio - 1.0) < 1.0e-9;
    struct KernelCache
    {
        double ratio = -1.0;
        august::SincKernelTable kernel;
    };
    static thread_local KernelCache kernel_cache;
    if (! unity_resample && std::abs (kernel_cache.ratio - ratio) > 1.0e-9)
    {
        kernel_cache.kernel.Build (ratio);
        kernel_cache.ratio = ratio;
    }
    const august::SincKernelTable& resample_kernel = kernel_cache.kernel;
    // （性能）：读写指针提到循环外 —— 原来每个样本、每个声道都要
    // getReadPointer / addSample 各查一次通道边界。
    const int mix_channels = juce::jmin (2, num_channels);
    const float* src_ptrs[2] = { nullptr, nullptr };
    float* dst_ptrs[2] = { nullptr, nullptr };
    for (int c = 0; c < mix_channels; ++c)
    {
        src_ptrs[c] = clip.buffer->getReadPointer (juce::jmin (c, juce::jmax (0, clip_channels - 1)));
        dst_ptrs[c] = buffer.getWritePointer (c);
    }

    // 【】淡入/淡出（拍 → 秒）与相位反转。fade 按"片段内相对秒"计算，
    // 用增量步进（每样本 +1/时长），避免逐样本除法。
    const double offset_seconds = source_offset_seconds;
    const double rel_seconds_begin = playhead_seconds - offset_seconds;
    const double clip_total_seconds = use_absolute_seconds
        ? (double) clip.buffer->getNumSamples()
          / juce::jmax (1.0, clip.source_sample_rate)
        : clip.length_beats / beats_per_second;
    const double fade_in_seconds = clip.fade_in_beats / beats_per_second;
    const double fade_out_seconds = clip.fade_out_beats / beats_per_second;
    double fade_gain = 1.0;   // 淡入淡出合成增益（不含 clip.gain），逐样本步进
    double fade_step = 0.0;
    if (fade_in_seconds > 0.0 && rel_seconds_begin < fade_in_seconds)
    {
        fade_gain = juce::jlimit (0.0, 1.0, rel_seconds_begin / fade_in_seconds);
        fade_step = 1.0 / (fade_in_seconds * sample_rate);
    }
    else if (fade_out_seconds > 0.0
             && rel_seconds_begin > clip_total_seconds - fade_out_seconds)
    {
        fade_gain = juce::jlimit (0.0, 1.0,
                                  (clip_total_seconds - rel_seconds_begin) / fade_out_seconds);
        fade_step = -1.0 / (fade_out_seconds * sample_rate);
    }
    const float sign = clip.polarity_invert ? -1.0f : 1.0f;
    const float base_gain = gain * sign;

    //==========================================================================
    // 修好的**死代码**。
    // 旧写法 `double declick = 1.0; ... jmin(1.0, declick)` —— 数值永远是 1，
    // 所谓"5ms 淡入"根本没发生，所以用户一改 BPM 还是听见撕裂。
    // 现在用"换 buffer 时的拍位 → 当前拍位"经 tempo_curve 积分出的**真实秒数**
    // 算增益：跨 audio block 连续（快照本身不可变，不能写计数器），
    // 而且 BPM 自动化时淡入仍然正好是 5ms，不会被变速拉长/压短。
    //==========================================================================
    double declick = 1.0;
    double declick_step = 0.0;
    if (clip.declick_samples > 0)
    {
        const double elapsed_seconds = tempo_curve != nullptr
            ? tempo_curve->SecondsAt (playhead_beat)
                  - tempo_curve->SecondsAt (clip.declick_start_beat)
            : (playhead_beat - clip.declick_start_beat) * 60.0
                  / juce::jmax (1.0, clip_bpm);
        const double total_seconds = (double) clip.declick_samples
                                     / juce::jmax (1.0, sample_rate);
        declick = juce::jlimit (0.0, 1.0, elapsed_seconds / juce::jmax (1.0e-6, total_seconds));
        declick_step = 1.0 / (double) clip.declick_samples;
    }

    //==========================================================================
    // （用户 P0-2）：**真交叉淡化**。
    // 换伸缩 buffer 的那一小段里，把"切换前那份内容"一起读出来按 1−a 混进去，
    // 于是既没有空洞、也没有硬切（旧实现只有"淡入新的"，等于压出一个小洞）。
    // 两份 buffer 的读位置都由同一个 playhead_seconds 决定，无需跨块状态。
    //==========================================================================
    const juce::AudioBuffer<float>* xfade = clip.xfade_buffer.get();
    const int xfade_src_samples = xfade != nullptr ? xfade->getNumSamples() : 0;
    const int xfade_channels = xfade != nullptr ? xfade->getNumChannels() : 0;
    const double xfade_rate = clip.xfade_source_sample_rate > 0.0
                                 ? clip.xfade_source_sample_rate
                                 : clip.source_sample_rate;
    const bool use_xfade = xfade != nullptr && clip.declick_samples > 0
                           && declick < 1.0;
    // 旧 buffer 是按它自己的 start_bpm（或原始素材的等效基准）生成的，
    // 交叉淡化时必须用它自己的拍→秒映射来读，不能拿新 buffer 的 start_bpm 去读
    // —— 否则新旧两份内容不在同一段源素材位置上，跳变时反而混出更强的噪声。
    const double xfade_bpm = clip.xfade_start_bpm > 0.0 ? clip.xfade_start_bpm
                                                          : clip_bpm;
    double xfade_pos = 0.0;
    double xfade_step = 0.0;
    if (use_xfade)
    {
        xfade_pos = ((playhead_beat - clip.start_beat) * (60.0 / juce::jmax (1.0, xfade_bpm))
                     + clip.source_offset_beats * (60.0 / juce::jmax (1.0, xfade_bpm)))
                    * xfade_rate;
        xfade_step = (juce::jmax (1.0, bpm) / juce::jmax (1.0, xfade_bpm))
                     * (xfade_rate / juce::jmax (1.0, sample_rate));
    }

    for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
    {
        const int src_index = (int) src_pos;
        if (src_index >= num_src_samples)
            break;

        // 淡变合成增益走到头（1 或 0）就不再步进，省掉后续样本的乘加。
        if (fade_step != 0.0)
        {
            const double next = fade_gain + fade_step;
            fade_gain = fade_step > 0.0 ? juce::jmin (1.0, next) : juce::jmax (0.0, next);
            if (fade_gain <= 0.0 || fade_gain >= 1.0)
                fade_step = 0.0;
        }
        // 有旧 buffer 时：两份内容按 a 交叉混合，**不再额外乘 a**（否则等于平方，
        // 中间会掉电平）。没有旧 buffer（比如探针手建的快照、或旧工程）时退回
        // 的淡入兜底 —— 虽有个小洞，但总比硬切的一声响好。
        const float sample_gain = base_gain * (float) fade_gain
                                 * (use_xfade ? 1.0f : (float) juce::jmin (1.0, declick));
        const float effective_gain = sample_gain;
        if (declick_step > 0.0 && declick < 1.0)
            declick = juce::jmin (1.0, declick + declick_step);

        float sinc_weights[SincKernelTable::kTaps];
        if (! unity_resample && mix_channels > 0)
            resample_kernel.GetWeights (src_pos - (double) src_index, sinc_weights);
        for (int c = 0; c < mix_channels; ++c)
        {
            const float* src_ptr = src_ptrs[c];
            float value = 0.0f;
            if (unity_resample)
            {
                const int idx = juce::jlimit (0, num_src_samples - 1, src_index);
                value = src_ptr[idx];
            }
            else
            {
                for (int t = 0; t < SincKernelTable::kTaps; ++t)
                {
                    const int idx = src_index + t - (SincKernelTable::kRadius - 1);
                    if (idx >= 0 && idx < num_src_samples)
                        value += src_ptr[idx] * sinc_weights[t];
                }
            }
            value *= effective_gain;

            // 交叉淡化段里把"切换前那份内容"按同一条时间轴读出来混合。
            if (use_xfade)
            {
                const int old_index = (int) xfade_pos;
                if (old_index >= 0 && old_index < xfade_src_samples)
                {
                    const int old_ch = juce::jmin (c, juce::jmax (0, xfade_channels - 1));
                    const float old_a = xfade->getSample (old_ch, old_index);
                    const float old_b = old_index + 1 < xfade_src_samples
                                            ? xfade->getSample (old_ch, old_index + 1)
                                            : old_a;
                    const float old_frac = (float) (xfade_pos - (double) old_index);
                    const float old_value = (old_a + (old_b - old_a) * old_frac) * effective_gain;
                    const float a = (float) declick;
                    value = value * a + old_value * (1.0f - a);
                }
            }

            dst_ptrs[c][sample] += value;
        }

        src_pos += ratio;
        if (use_xfade)
            xfade_pos += xfade_step;
    }
    return true;
}

//==============================================================================
// TrackOutProcessor
//==============================================================================
TrackOutProcessor::TrackOutProcessor()
{
    setBusesLayout ({ { juce::AudioChannelSet::stereo() }, { juce::AudioChannelSet::stereo() } });
}

const juce::String TrackOutProcessor::getName() const
{
    return "Track Audio Out";
}

void TrackOutProcessor::prepareToPlay (double sample_rate, int samples_per_block)
{
    ignoreUnused (sample_rate);
    _last_left_gain = 1.0f;
    _last_right_gain = 1.0f;
    // （PDC）：补偿延迟线的缓冲在这里分配并清零（按块大小，不按延迟值）；
    // 采样率/块大小变化时重新分配 = 自动清零，跨块状态从干净处重新开始。
    _latency_line.Prepare (samples_per_block);
}

void TrackOutProcessor::releaseResources()
{
}

// 选出本块生效的音符表情。
// 多个音符重叠时取"起点最晚且仍在响"的那个——它是最新按下、听感上占主导的音符；
// 这也让同块内先后开始的多个音符在块粒度上自然收敛到最后一个。
bool TrackOutProcessor::PickExpressionForBlock (double block_start_beat, double samples_per_beat,
                                                float& velocity_out, float& pan_out,
                                                bool& is_onset_out) const
{
    velocity_out = 1.0f;
    pan_out = 0.0f;
    is_onset_out = false;

    if (! _expression_enabled.load (std::memory_order_relaxed))
        return false;

    const juce::ScopedTryLock lock (_expression_lock);
    if (! lock.isLocked())
        return false;   // 快照正在重建：本块不给表情（下块即恢复），绝不阻塞音频线程
    if (_expression_notes.empty() || samples_per_beat <= 0.0)
        return false;

    const double block_length_beats = 1.0 / samples_per_beat;   // 每采样拍数 = 1/samples_per_beat
    const double block_end_beat = block_start_beat + block_length_beats;

    const ExpressionNote* picked = nullptr;
    // 快照按 start_beat 升序：可以提前退出。
    for (const auto& note : _expression_notes)
    {
        if (note.start_beat > block_end_beat)
            break;
        if (note.start_beat <= block_end_beat && note.end_beat > block_start_beat)
        {
            if (picked == nullptr || note.start_beat >= picked->start_beat)
                picked = &note;
        }
    }

    if (picked == nullptr)
        return false;

    velocity_out = juce::jlimit (0.0f, 1.0f, picked->velocity);
    pan_out = juce::jlimit (-1.0f, 1.0f, picked->pan);
    // 本块内起音（含回绕/跳转后正好落在块首的情况）→ 立即取目标值，不做斜坡。
    is_onset_out = picked->start_beat >= block_start_beat - 1.0e-9;
    return true;
}

void TrackOutProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    ignoreUnused (midi);

    // （MCP 单轨电平）：离开本函数时把"本块输出峰值"写进原子量。
    // 用 RAII 是因为下面有多处 return（推子归零 / 0 通道）—— 每一处都要计到。
    // 音频线程只做一次 atomic store：不加锁、不分配、不抛异常。
    struct PeakProbe
    {
        std::atomic<float>* sink = nullptr;
        const juce::AudioBuffer<float>& buffer;
        PeakProbe (std::atomic<float>* s, const juce::AudioBuffer<float>& b) : sink (s), buffer (b) {}
        ~PeakProbe()
        {
            if (sink == nullptr)
                return;
            float peak = 0.0f;
            const int samples = buffer.getNumSamples();
            for (int c = 0; c < buffer.getNumChannels(); ++c)
                peak = juce::jmax (peak, buffer.getMagnitude (c, 0, samples));
            sink->store (peak, std::memory_order_relaxed);
        }
    };
    PeakProbe peak_probe { _peak_sink.load (std::memory_order_relaxed), buffer };

    // （频谱）：把本块输出推进轨道波形抽头。与峰值探针同理用 RAII ——
    // 下面有多处 return（推子归零 / 0 通道），每一处都要写（归零也要写，
    // 否则频谱会停在"最后一次有声"的样子）。
    struct TapProbe
    {
        TrackAudioTap* tap = nullptr;
        const juce::AudioBuffer<float>& buffer;
        TapProbe (TrackAudioTap* t, const juce::AudioBuffer<float>& b) : tap (t), buffer (b) {}
        ~TapProbe()
        {
            if (tap != nullptr)
                tap->Push (buffer);
        }
    };
    TapProbe tap_probe { _tap_sink.load (std::memory_order_relaxed), buffer };

    //==========================================================================
    // （PDC）：把本轨额外延迟补偿量补上（对齐到全局最大延迟）。
    // 位置放在增益之前：纯延迟与增益可交换（delay(g·x) = g·delay(x)），而放在
    // 前面能保证下面的每一条早退路径（推子归零 / 0 通道）**都**已经让延迟线
    // 正常流过——流水线不会因为"这段时间静音"就停住、然后在恢复时把老样本
    // 又放一遍（静音期间被延迟的那 20 多毫秒本来就该继续往前走）。
    // 延迟 = 0（工程里没有任何插件延迟）时本调用**立即返回**：
    // 零开销、零行为变化（老工程与加 PDC 之前逐样本一致）。
    //==========================================================================
    _latency_line.Process (buffer);

    // 音量 / 声像 DSP（FaderInsertionPoint：位于本节点内、输出总线之前））
    // 再叠一层 CC 曲线调制（gain 乘上去、pan 相加后夹住）。
    const float gain = _gain.load (std::memory_order_relaxed)
                       * _curve_gain.load (std::memory_order_relaxed);
    const float pan = juce::jlimit (-1.0f, 1.0f,
                                    _pan.load (std::memory_order_relaxed)
                                        + _curve_pan.load (std::memory_order_relaxed));

    if (gain <= 0.0f)
    {
        buffer.clear();
        // 推子归零时也要把平滑状态拉平，否则重新推起时第一块会从旧值渐变。
        _last_left_gain = 0.0f;
        _last_right_gain = 0.0f;
        return;
    }

    const int num_samples = buffer.getNumSamples();
    const int num_channels = buffer.getNumChannels();
    if (num_channels == 0)
        return;

    // 两级声像独立叠加（互不干扰）：
    // ① 轨道声像：常数功率，但**归一化到中心单位增益**（pan=0 → 左右各乘 1.0）。
    // 之前中心是 gain*cos45 = gain*0.7071（−3dB），与"推子 0dB 应该是原音量"
    // 的直觉不符，也让用户在中心位置凭空少 3dB（一并修掉）。
    // ② 音符表情声像：同样常数功率、同样归一化（pan=0 → 左右各 1.0）。
    // 极左/极右仍是"一侧满、另一侧零"。
    const float track_angle = (pan + 1.0f) * juce::MathConstants<float>::pi / 4.0f;
    const float pan_normalize = juce::MathConstants<float>::sqrt2;
    const float track_left = gain * std::cos (track_angle) * pan_normalize;
    const float track_right = gain * std::sin (track_angle) * pan_normalize;

    // 音符表情：在轨道推子之上再叠加该音符自己的力度增益与声像。
    // 力度同时保留在 MIDI 里发给插件（愿意响应的插件照旧），所以这里只做宿主侧兜底。
    bool expression_is_onset = false;
    const bool has_expression = PickExpressionForBlock (
        _block_start_beat.load (std::memory_order_relaxed),
        _samples_per_beat.load (std::memory_order_relaxed),
        _expression_velocity, _expression_pan, expression_is_onset);

    // 表情归一化增益（无表情 = 1.0/1.0，即完全不改变信号）。
    float expr_left = 1.0f;
    float expr_right = 1.0f;
    if (has_expression)
    {
        const float expr_angle = (_expression_pan + 1.0f) * juce::MathConstants<float>::pi / 4.0f;
        expr_left = _expression_velocity * std::cos (expr_angle) * pan_normalize;
        expr_right = _expression_velocity * std::sin (expr_angle) * pan_normalize;

        // 音头：立即切到目标，不做斜坡（此时还没有该音符的音频，斜坡只会削弱音头，
        // 反而让不同力度听起来一样响）。块间同音符变化/音符切换才走斜坡防爆音。
        if (expression_is_onset)
        {
            _last_left_gain = 0.0f;
            _last_right_gain = 0.0f;
        }
    }

    const float target_left = track_left * expr_left;
    const float target_right = track_right * expr_right;

    // 平滑：从上一次的目标值线性过渡到本块目标值，避免音符切换处出现咔哒声。
    // 只有表情启用（第三方插件轨）时才走逐采样路径，其余情况保持原来的整块加速路径。
    const bool needs_ramp = IsExpressionEnabled()
                            && (std::abs (target_left - _last_left_gain) > 1.0e-6f
                                || std::abs (target_right - _last_right_gain) > 1.0e-6f);

    if (needs_ramp && num_channels >= 2)
    {
        const float step_left = (target_left - _last_left_gain) / (float) num_samples;
        const float step_right = (target_right - _last_right_gain) / (float) num_samples;
        float left = _last_left_gain;
        float right = _last_right_gain;
        auto* left_data = buffer.getWritePointer (0);
        auto* right_data = buffer.getWritePointer (1);
        for (int s = 0; s < num_samples; ++s)
        {
            left += step_left;
            right += step_right;
            left_data[s] *= left;
            right_data[s] *= right;
        }
        _last_left_gain = target_left;
        _last_right_gain = target_right;
        for (int c = 2; c < num_channels; ++c)
            buffer.applyGain (c, 0, num_samples, gain);
        return;
    }

    if (num_channels >= 2)
    {
        buffer.applyGain (0, 0, num_samples, target_left);
        buffer.applyGain (1, 0, num_samples, target_right);
        for (int c = 2; c < num_channels; ++c)
            buffer.applyGain (c, 0, num_samples, gain);
        _last_left_gain = target_left;
        _last_right_gain = target_right;
    }
    else if (num_channels == 1)
    {
        buffer.applyGain (gain);
        _last_left_gain = gain;
        _last_right_gain = gain;
    }
}double TrackOutProcessor::getTailLengthSeconds() const
{
    return 0.0;
}

bool TrackOutProcessor::hasEditor() const
{
    return false;
}

juce::AudioProcessorEditor* TrackOutProcessor::createEditor()
{
    return nullptr;
}

bool TrackOutProcessor::acceptsMidi() const
{
    return false;
}

bool TrackOutProcessor::producesMidi() const
{
    return false;
}

int TrackOutProcessor::getNumPrograms()
{
    return 0;
}

int TrackOutProcessor::getCurrentProgram()
{
    return 0;
}

void TrackOutProcessor::setCurrentProgram (int index)
{
    ignoreUnused (index);
}

const juce::String TrackOutProcessor::getProgramName (int index)
{
    ignoreUnused (index);
    return {};
}

void TrackOutProcessor::changeProgramName (int index, const juce::String& new_name)
{
    ignoreUnused (index, new_name);
}

void TrackOutProcessor::getStateInformation (juce::MemoryBlock& dest_data)
{
    ignoreUnused (dest_data);
}

void TrackOutProcessor::setStateInformation (const void* data, int size_in_bytes)
{
    ignoreUnused (data, size_in_bytes);
}

//==============================================================================
// TrackSourceProcessor
//==============================================================================
TrackSourceProcessor::TrackSourceProcessor (TrackSourceState* state)
    : _state (state)
{
    // 立体声布局：输出连接合法性（连接校验依赖通道数））
    setBusesLayout ({ { juce::AudioChannelSet::stereo() }, { juce::AudioChannelSet::stereo() } });
}

const juce::String TrackSourceProcessor::getName() const
{
    return "Track Source (Audio In)";
}

void TrackSourceProcessor::prepareToPlay (double sample_rate, int samples_per_block)
{
    ignoreUnused (samples_per_block);
    _sample_rate = sample_rate > 0.0 ? sample_rate : 44100.0;
}

void TrackSourceProcessor::releaseResources()
{
}

void TrackSourceProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    ignoreUnused (midi);
    buffer.clear();

    if (_state == nullptr
        || _state->playhead_beats == nullptr || _state->bpm == nullptr
        || _state->playing == nullptr || ! _state->playing->load (std::memory_order_relaxed))
        return;
    // 父级门控（P3-8 pattern 内轨道路由链）：pattern 轨道不可听时整链静音）
    if (_state->parent_gate != nullptr
        && ! _state->parent_gate->load (std::memory_order_relaxed))
        return;

    // 的初衷不变：只短锁取一份片段快照的 shared_ptr（拷贝一个引用计数，
    // 微秒级），之后整个渲染过程不再持锁 —— 消息线程的编辑不会等音频块，
    // 也不会造成 _snapshot_lock 与 _graph_lock 反向获取。
    // 快照是**不可变**的（重建时换新对象），所以拿到之后不加锁渲染是安全的。
    // 修的是**取法**（这是"刺耳噪声 + 随机崩溃"的真身）：
    // 旧代码 `const auto clips_snapshot = *_state->clips;` 读的是
    // AudioEngine `_source_snapshots` 这个 map 节点里的 shared_ptr —— 而
    // RebuildPlaybackSnapshot 每次重建都会 erase 那些节点，于是这里读的是
    // **已释放的 shared_ptr**，拷贝引用计数时踩野指针。
    // 证据：mix_engine.log 崩溃栈
    // `TrackSourceProcessor::processBlock+343 → _Ptr_base::_Copy_construct_from
    // → _Incref`（0xC0000005）。坏指针混进的垃圾样本被主限幅器压成满幅方波
    // = 用户听到的"持续刺耳噪声"。
    // 现在快照槽由 TrackSourceState 自己持有（地址稳定），读侧持 snapshot_lock 拷贝。
    // （堆损坏根因修复）：**无条件**持锁拷贝。
    // 锁是状态对象自带的成员（永不为空），所以"处理器先建好、快照后注入"这段
    // 启动窗口期也不会退化成无锁读。上一版的
    // if (_state->snapshot_lock != nullptr) {…} else { 无锁拷贝 }
    // 正是 heap corruption（0xC0000374 / "wrote to memory after end of heap buffer"）
    // 的根因：无锁读与消息线程的发布写并发 → 撕裂的 shared_ptr → 引用计数
    // 自增到失效的控制块上。
    std::shared_ptr<const TrackClipSnapshot> clips_snapshot;
    std::shared_ptr<const TempoCurve> tempo_curve_snapshot;
    std::shared_ptr<EnvTriggerState> env_trigger_snapshot;
    {
        const juce::CriticalSection::ScopedLockType clips_lock (_state->clips_lock);
        clips_snapshot = _state->clips;
        tempo_curve_snapshot = _state->tempo_curve;
        env_trigger_snapshot = _state->env_trigger;
    }
    if (clips_snapshot == nullptr || clips_snapshot->empty())
        return;

    // 按播放头混音该轨道片段（原始信号；音量/声像在 TrackAudioOut 处理）
    const double playhead = _state->playhead_beats->load (std::memory_order_relaxed);
    const double bpm = _state->bpm->load (std::memory_order_relaxed);
    // 焦点片段（ Pattern/Segment 模式）：focus_clip_id > 0 时只播放该片段的内容）
    const int focus_clip_id = _state->focus_clip_id != nullptr
                                  ? _state->focus_clip_id->load (std::memory_order_relaxed)
                                  : 0;
    int mixed = 0;
    // env 触发（音频片段开始播放）。判据：本块播放头跨入片段起点
    // （上一块 < 起点 <= 当前），pattern 片段另加循环回绕判据。整块只触发一次
    // （多个片段同时开始也只触发一次，符合"多片段同拍只触发一次"）。
    bool clip_started = false;

    for (const auto& clip : *clips_snapshot)
    {
        if (clip.buffer == nullptr && clip.pattern_clips.empty())
            continue;
        if (focus_clip_id > 0 && clip.clip_id != focus_clip_id)
 continue;   // 焦点模式：非焦点片段静音

        if (clip.pattern_length > 0.0)
        {
            // Pattern 片段：按 pattern 循环长度循环内部内容）
            const double clip_end = clip.start_beat + clip.length_beats;
            if (playhead < clip.start_beat || playhead >= clip_end)
                continue;

            double internal_beat = std::fmod (playhead - clip.start_beat, clip.pattern_length);
            if (internal_beat < 0.0)
                internal_beat += clip.pattern_length;

            if (_last_playhead < clip.start_beat)
                clip_started = true;   // 片段首次进入
            else if (_last_playhead >= clip.start_beat && _last_playhead < clip_end)
            {
                const double prev_internal = std::fmod (_last_playhead - clip.start_beat,
                                                        clip.pattern_length);
                if (internal_beat < prev_internal)
                    clip_started = true;   // pattern 循环回绕 = 内容重新开始
            }

            // 嵌套片段的起点是**绝对拍**（展平时已加上父片段起点），
            // 所以这里传绝对播放头 = 父起点 + pattern 内相对拍。
            // 旧实现传相对拍，none 片段的读指针会用"第 0 小节的速度"积分，
            // pattern 摆在别处时素材就被拉长/变调（听感 = 扭曲）。
            const double abs_playhead = clip.start_beat + internal_beat;
            for (const auto& nested : clip.pattern_clips)
            {
                // 嵌套片段跟随父 pattern 片段的增益（片段音量整块缩放）。
                if (MixClipIntoBuffer (buffer, nested, abs_playhead, bpm, _sample_rate,
                                       clip.gain, tempo_curve_snapshot.get()))
                    ++mixed;
            }
        }
        else if (clip.is_drum_clip)
        {
            // 音频鼓机 —— 每个触发声部自己判断"播放头是否落在它的
            // 采样时长内"，落在就叠一份。无状态，seek/循环都正确。
            for (const auto& voice : clip.drum_voices)
                if (MixClipIntoBuffer (buffer, voice, playhead, bpm, _sample_rate, clip.gain,
                                           tempo_curve_snapshot.get()))
                    ++mixed;
        }
        else
        {
            if (MixClipIntoBuffer (buffer, clip, playhead, bpm, _sample_rate, clip.gain,
                                   tempo_curve_snapshot.get()))
            {
                ++mixed;
                // 本块播放头跨入片段起点（_last_playhead 为 -1 = 首次渲染块，也触发）。
                if (_last_playhead < clip.start_beat && playhead >= clip.start_beat)
                    clip_started = true;
            }
        }
    }

    // 本块有音频片段开始播放：触发一次 env（多片段同拍合并为一次）。
    // 改用本块开头在锁内拷贝下来的 env_trigger_snapshot。
    // 旧写法 `*_state->env_trigger` 与片段快照是同一类野指针问题
    // （槽位指向 AudioEngine 的 map 节点，erase 后失效）。
    if (clip_started && env_trigger_snapshot != nullptr)
        env_trigger_snapshot->Trigger (playhead);
    _last_playhead = playhead;

    if (_state->mixed_clip_count != nullptr)
        _state->mixed_clip_count->fetch_add (mixed, std::memory_order_relaxed);
}
double TrackSourceProcessor::getTailLengthSeconds() const
{
    return 0.0;
}

bool TrackSourceProcessor::hasEditor() const
{
    return false;
}

juce::AudioProcessorEditor* TrackSourceProcessor::createEditor()
{
    return nullptr;
}

bool TrackSourceProcessor::acceptsMidi() const
{
    return false;
}

bool TrackSourceProcessor::producesMidi() const
{
    return false;
}

int TrackSourceProcessor::getNumPrograms()
{
    return 0;
}

int TrackSourceProcessor::getCurrentProgram()
{
    return 0;
}

void TrackSourceProcessor::setCurrentProgram (int index)
{
    ignoreUnused (index);
}

const juce::String TrackSourceProcessor::getProgramName (int index)
{
    ignoreUnused (index);
    return {};
}

void TrackSourceProcessor::changeProgramName (int index, const juce::String& new_name)
{
    ignoreUnused (index, new_name);
}

void TrackSourceProcessor::getStateInformation (juce::MemoryBlock& dest_data)
{
    ignoreUnused (dest_data);
}

void TrackSourceProcessor::setStateInformation (const void* data, int size_in_bytes)
{
    ignoreUnused (data, size_in_bytes);
}

//==============================================================================
// TrackMidiSourceProcessor
//==============================================================================
TrackMidiSourceProcessor::TrackMidiSourceProcessor (TrackMidiState* state)
    : _state (state)
{
    // 双声道占位布局（音频通道不使用；仅经 midiChannelIndex 连接下游））
    setBusesLayout ({ { juce::AudioChannelSet::stereo() }, { juce::AudioChannelSet::stereo() } });
}

const juce::String TrackMidiSourceProcessor::getName() const
{
    return "Track MIDI Source (Midi In)";
}

void TrackMidiSourceProcessor::prepareToPlay (double sample_rate, int samples_per_block)
{
    ignoreUnused (sample_rate, samples_per_block);
}

void TrackMidiSourceProcessor::releaseResources()
{
}

void TrackMidiSourceProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    ignoreUnused (buffer);
    if (_state == nullptr)
        return;

    // 消费该轨道待调度的 MIDI（AudioEngine 在 ProcessBlock 前投递）
    const juce::ScopedLock lock (_state->midi_lock);
    midi.addEvents (_state->pending, 0, -1, 0);
    _state->pending.clear();
}double TrackMidiSourceProcessor::getTailLengthSeconds() const
{
    return 0.0;
}

bool TrackMidiSourceProcessor::hasEditor() const
{
    return false;
}

juce::AudioProcessorEditor* TrackMidiSourceProcessor::createEditor()
{
    return nullptr;
}

bool TrackMidiSourceProcessor::acceptsMidi() const
{
    return false;
}

bool TrackMidiSourceProcessor::producesMidi() const
{
    return true;
}

int TrackMidiSourceProcessor::getNumPrograms()
{
    return 0;
}

int TrackMidiSourceProcessor::getCurrentProgram()
{
    return 0;
}

void TrackMidiSourceProcessor::setCurrentProgram (int index)
{
    ignoreUnused (index);
}

const juce::String TrackMidiSourceProcessor::getProgramName (int index)
{
    ignoreUnused (index);
    return {};
}

void TrackMidiSourceProcessor::changeProgramName (int index, const juce::String& new_name)
{
    ignoreUnused (index, new_name);
}

void TrackMidiSourceProcessor::getStateInformation (juce::MemoryBlock& dest_data)
{
    ignoreUnused (dest_data);
}

void TrackMidiSourceProcessor::setStateInformation (const void* data, int size_in_bytes)
{
    ignoreUnused (data, size_in_bytes);
}

//==============================================================================

} // namespace august
