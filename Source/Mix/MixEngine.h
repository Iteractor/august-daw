#pragma once

#include <JuceHeader.h>
#include "MixModels.h"
#include "NodeGraphModel.h"
#include "Sf2Bank.h"
#include "Model/TempoMap.h"
#include <map>
#include <memory>
#include <set>

namespace august {

// 第 20 轮（用户问题 5）：pitch 变调的 DSP 拆到独立文件（MixPitchDsp.{h,cpp}）。
// 这里只前置声明：UtilityNodeProcessor 用 unique_ptr 持有它，析构函数在
// MixProcDsp.cpp 里**显式定义**（见 UtilityNodeProcessor::~UtilityNodeProcessor），
// 因此本头文件不需要 PitchShifter 的完整定义——这样 MixEngine.h 不会把
// PitchShifter（以及它依赖的音频模块）扩散给只用到模型/节点图的测试目标。
class PitchShifter;
// 第 60 轮：变调改用相位声码器（MixPitchVocoder.{h,cpp}）——同样只前置声明，
// 析构仍在 MixProcDsp.cpp 里显式定义。
class PhaseVocoderPitchShifter;


//==============================================================================
// 插件参数监听器前置声明（实现见 MixEngine.cpp 的匿名命名空间）。
struct PluginParamListener;

// 本路径仅对**第三方插件乐器轨**启用（见 SetExpressionEnabled）。
//==============================================================================
// 第 94 轮（用户第 11 项：频谱按轨道着色、叠在一起看混音）。
//
// 每条轨的 TrackOut 在音频线程里把最近一小段输出（单声道混合）推进这个环形缓冲，
// 消息线程按轨取出来做 FFT —— 不加锁、不分配、音频线程只做 plain 写入。
//
// 为什么允许"读到半新半旧"：频谱是 30Hz 刷新的视觉量，一帧里个别样本来自上一块
// 完全看不出来；为此加一把锁反而会把音频线程卡在消息线程的 FFT 上。
//==============================================================================
struct TrackAudioTap
{
    static constexpr int kSize = 8192;   // 2048 点 FFT 用不到这么多，留余量给更低频的窗

    float data[kSize] = {};
    std::atomic<int> write_pos { 0 };

    void Push (const juce::AudioBuffer<float>& buffer) noexcept
    {
        const int n = juce::jmin (buffer.getNumSamples(), kSize);
        if (n <= 0)
            return;

        int w = write_pos.load (std::memory_order_relaxed);
        const int ch = buffer.getNumChannels();
        const int src_start = buffer.getNumSamples() - n;   // 只取最后 n 个（最多 kSize）

        for (int i = 0; i < n; ++i)
        {
            float v = 0.0f;
            if (ch >= 2)
                v = 0.5f * (buffer.getSample (0, src_start + i) + buffer.getSample (1, src_start + i));
            else if (ch == 1)
                v = buffer.getSample (0, src_start + i);

            data[w] = v;
            if (++w >= kSize)
                w = 0;
        }
        write_pos.store (w, std::memory_order_relaxed);
    }

    // 按时间顺序拷出最近 num 个样本（最旧 -> 最新）。
    int CopyLatest (float* dest, int num) const noexcept
    {
        if (dest == nullptr || num <= 0)
            return 0;
        num = juce::jmin (num, kSize);
        const int w = write_pos.load (std::memory_order_relaxed);
        int idx = w - num;
        while (idx < 0)
            idx += kSize;
        for (int i = 0; i < num; ++i)
        {
            dest[i] = data[idx];
            if (++idx >= kSize)
                idx = 0;
        }
        return num;
    }
};

//==============================================================================
// 第 146 轮（批次 2）：插件延迟补偿（PDC）用的**轨道延迟线**。
//
// 为什么放在 TrackAudioOut 里：它是每条轨道路径上**唯一的、必经过的**节点，
// 而且位于插件链之后、进组/进主总线之前 —— 要"对齐多轨"就只能在这里补，
// 补在总线里等于所有轨一起晚，等于没补。
//
// 设计要点：
//   · 延迟 0 → Process() 直接返回（**完全直通**）。老工程（没有任何插件延迟）
//     因此一丝行为变化都没有，也没有额外 CPU 开销。
//   · 缓冲容量按**块大小**算（max(block*4, 8192)），不按延迟值算 —— 延迟会随
//     插件加载/卸载变大，若按延迟值分配就等于在音频线程里重新分配（铁律禁止）。
//   · 缓冲在 prepareToPlay 分配并清零；采样率/块大小变化时重新分配 = 自动清零。
//   · 跨块连续：只用一个 _write 成员（不是每块清零）。
//   · 上限 = 容量 − 一块：保证读指针永远落在"本块写指针之前"，不会读到本块
//     尚未写入的槽（那会读到上一圈的历史数据 = 错位而不是延迟）。
//==============================================================================
class TrackLatencyLine
{
public:
    // ★ 会被 prepareToPlay 调用（消息线程）：这里可能分配内存，所以**不加 noexcept**，
    //   也绝不从音频线程调用。
    void Prepare (int samples_per_block)
    {
        const int capacity = juce::jmax (samples_per_block * 4, 8192);
        if (_buffer.getNumChannels() != 2 || _buffer.getNumSamples() != capacity)
            _buffer.setSize (2, capacity, false, true, true);
        _buffer.clear();
        _write = 0;
        _capacity = capacity;
        _max_delay = juce::jmax (0, capacity - juce::jmax (1, samples_per_block));
        const int delay = _delay.load (std::memory_order_relaxed);
        _delay.store (juce::jlimit (0, _max_delay, delay), std::memory_order_relaxed);
    }

    // 消息线程：设置补偿样本数（>0 才真正启用；0 = 直通）。
    void SetDelay (int samples) noexcept
    {
        int delay = juce::jmax (0, samples);
        if (_max_delay > 0)
            delay = juce::jmin (delay, _max_delay);
        _delay.store (delay, std::memory_order_relaxed);
    }
    int GetDelay() const noexcept { return _delay.load (std::memory_order_relaxed); }
    // 缓冲能接受的最大延迟（超出的补偿会被夹住 —— 上层据此打警告）。
    int GetMaxDelay() const noexcept { return _max_delay; }
    bool IsActive() const noexcept { return _delay.load (std::memory_order_relaxed) > 0; }

    // 音频线程：原地延迟。零延迟 / 未准备 → 立即返回（直通）。
    void Process (juce::AudioBuffer<float>& buffer) noexcept
    {
        const int delay = _delay.load (std::memory_order_relaxed);
        if (delay <= 0 || _capacity < 2 || _buffer.getNumChannels() < 2)
            return;

        const int num_samples = juce::jmin (buffer.getNumSamples(), _capacity);
        const int num_channels = juce::jmin (2, buffer.getNumChannels());
        if (num_samples <= 0 || num_channels <= 0)
            return;

        float* ring_l = _buffer.getWritePointer (0);
        float* ring_r = _buffer.getWritePointer (1);

        if (num_channels >= 2)
        {
            float* out_l = buffer.getWritePointer (0);
            float* out_r = buffer.getWritePointer (1);
            for (int s = 0; s < num_samples; ++s)
            {
                const int w = _write;
                int r = w - delay;
                if (r < 0)
                    r += _capacity;

                ring_l[w] = out_l[s];
                ring_r[w] = out_r[s];
                out_l[s] = ring_l[r];
                out_r[s] = ring_r[r];

                if (++_write >= _capacity)
                    _write = 0;
            }
            return;
        }

        float* out = buffer.getWritePointer (0);
        for (int s = 0; s < num_samples; ++s)
        {
            const int w = _write;
            int r = w - delay;
            if (r < 0)
                r += _capacity;

            ring_l[w] = ring_r[w] = out[s];
            out[s] = ring_l[r];

            if (++_write >= _capacity)
                _write = 0;
        }
    }

private:
    juce::AudioBuffer<float> _buffer;
    int _capacity = 0;
    int _max_delay = 0;
    int _write = 0;                    // 只由音频线程推进（跨块连续）
    std::atomic<int> _delay { 0 };     // 消息线程写、音频线程读
};

class TrackOutProcessor final : public juce::AudioProcessor
{
public:
    TrackOutProcessor();
    ~TrackOutProcessor() override = default;

    //==========================================================================
    // 第 146 轮（批次 2）：插件延迟补偿（PDC）。
    // 引擎在**消息线程**算好"本轨该补多少采样"，写进这里的原子量；
    // 音频线程在 processBlock 开头过一遍延迟线（0 = 直通，零开销）。
    //==========================================================================
    void SetCompensationDelay (int samples) noexcept { _latency_line.SetDelay (samples); }
    int GetCompensationDelay() const noexcept { return _latency_line.GetDelay(); }
    // 缓冲上界（引擎据此判断"补偿被夹住"并打警告）。
    int GetCompensationLimit() const noexcept { return _latency_line.GetMaxDelay(); }

    void SetGain (float gain) noexcept { _gain.store (juce::jlimit (0.0f, 1.0f, gain)); }
    float GetGain() const noexcept { return _gain.load(); }
    void SetPan (float pan) noexcept { _pan.store (juce::jlimit (-1.0f, 1.0f, pan)); }
    float GetPan() const noexcept { return _pan.load(); }

    // 音符表情（velocity/pan）区间。start_beat/end_beat 为整曲绝对拍。
    struct ExpressionNote
    {
        double start_beat = 0.0;
        double end_beat = 0.0;
        float velocity = 1.0f;
        float pan = 0.0f;
    };

    // 是否启用宿主侧音符表情增益（第三方插件乐器轨 = true，内置乐器/音频轨 = false）。
    void SetExpressionEnabled (bool enabled) noexcept
    {
        _expression_enabled.store (enabled, std::memory_order_relaxed);
    }
    bool IsExpressionEnabled() const noexcept
    {
        return _expression_enabled.load (std::memory_order_relaxed);
    }

    // 第 64 轮（MCP 单轨电平）：本节点输出块的峰值写到哪里。
    // **指针在消息线程设置一次，音频线程只做一次原子 store** —— 不加锁、不分配。
    // nullptr = 不计量（老路径零开销）。
    void SetPeakSink (std::atomic<float>* sink) noexcept
    {
        _peak_sink.store (sink, std::memory_order_relaxed);
    }

    // 第 94 轮（频普）：波形抽头。指针在消息线程设置一次，音频线程只读它。
    void SetTapSink (TrackAudioTap* tap) noexcept
    {
        _tap_sink.store (tap, std::memory_order_relaxed);
    }

    // 推入该轨的音符表情区间（UI 线程；音频线程经锁读取）。
    // 必须按 start_beat 升序（快照构建方保证），音频线程据此一次线性扫描。
    void SetExpressionNotes (std::vector<ExpressionNote> notes)
    {
        const juce::ScopedLock lock (_expression_lock);
        _expression_notes = std::move (notes);
    }
    // 本块上下文（第 16 轮）：AudioEngine 在渲染前写入，processBlock 选表情用。
    // 单独用原子而不是读 HostPlayHead，是为了让本处理器在没有播放头（导出/未开始）
    // 时也能明确"无表情"而不是读到 0 拍导致第一个音符的表情错位。
    void SetBlockContext (double block_start_beat, double samples_per_beat) noexcept
    {
        _block_start_beat.store (block_start_beat, std::memory_order_relaxed);
        _samples_per_beat.store (samples_per_beat, std::memory_order_relaxed);
    }

    //==========================================================================
    // 第 126 轮：CC 曲线（声像 / 表情 / 自定义 CC）的**宿主侧**应用。
    // 插件的 CC 支持五花八门（很多合成器根本不响应 CC10），光发 MIDI 会出现
    // "曲线画得出来、听不出变化"。这里额外在推子之后叠一层增益/声像，
    // 保证曲线一定可听；同时 MIDI 照旧发出去（愿意响应的插件不受影响）。
    //==========================================================================
    float GetCurveGain() const noexcept { return _curve_gain.load(); }
    float GetCurvePan() const noexcept { return _curve_pan.load(); }
    void SetCurveModulation (float gain, float pan) noexcept
    {
        _curve_gain.store (juce::jlimit (0.0f, 1.0f, gain), std::memory_order_relaxed);
        _curve_pan.store (juce::jlimit (-1.0f, 1.0f, pan), std::memory_order_relaxed);
    }

    // 音频线程在渲染本块前调用：传入本块起点拍与每拍采样数，选出块内生效的表情。
    // 返回 false = 本块无有效表情（调用方把表情增益复位为 1.0/居中）。
    // is_onset_out = 本块选中的音符是"刚开始"的（其 start_beat 落在本块内）。
    //   音头必须**立即**取到目标增益，不能从上一块的值渐变——否则线性斜坡会把
    //   音头那一块的增益拉成 (上一值+目标值)/2，力度越小衰减越多，
    //   实测会让"力度 0.2"和"力度 0.9"听起来一样响（本参数就是为修这个而加）。
    bool PickExpressionForBlock (double block_start_beat, double samples_per_beat,
                                 float& velocity_out, float& pan_out,
                                 bool& is_onset_out) const;

    // juce::AudioProcessor
    const juce::String getName() const override;
    void prepareToPlay (double sample_rate, int samples_per_block) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    double getTailLengthSeconds() const override;
    bool hasEditor() const override;
    juce::AudioProcessorEditor* createEditor() override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& new_name) override;
    void getStateInformation (juce::MemoryBlock& dest_data) override;
    void setStateInformation (const void* data, int size_in_bytes) override;

private:
    std::atomic<float> _gain { 1.0f };
    std::atomic<float> _pan { 0.0f };
    // 第 126 轮：CC 曲线的宿主侧调制（推子之后叠加）。
    std::atomic<float> _curve_gain { 1.0f };
    std::atomic<float> _curve_pan { 0.0f };

    // 第 64 轮：输出峰值去向（nullptr = 不计）。消息线程设置，音频线程只读一次。
    std::atomic<std::atomic<float>*> _peak_sink { nullptr };
    // 第 94 轮（频谱）：轨道波形抽头（消息线程设置，音频线程只读）。
    std::atomic<TrackAudioTap*> _tap_sink { nullptr };

    std::atomic<bool> _expression_enabled { false };
    mutable juce::CriticalSection _expression_lock;
    std::vector<ExpressionNote> _expression_notes;   // 按 start_beat 升序
    std::atomic<double> _block_start_beat { 0.0 };
    std::atomic<double> _samples_per_beat { 0.0 };
    // 上一块实际生效的表情（用于只在实际有表情时才逐采样平滑）。
    float _expression_velocity = 1.0f;
    float _expression_pan = 0.0f;
    // 块间平滑：上一块末尾的左右增益（避免音符切换处爆音）。
    float _last_left_gain = 1.0f;
    float _last_right_gain = 1.0f;

    // 第 146 轮：PDC 补偿延迟线（延迟 0 时完全直通）。
    TrackLatencyLine _latency_line;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TrackOutProcessor)
};

//==============================================================================
// 第 13 轮：env 包络触发状态（每轨一份，MixEngine 持有；AudioEngine 注入
// 播放头/播放状态指针）。触发方（音符调度 / 音频片段源）置位 generation+beat，
// env 处理器每块轮询 generation 变化即从头重放包络（未播完中断重来）。
struct EnvTriggerState
{
    std::atomic<int> generation { 0 };          // 触发代数（每次触发 +1）
    std::atomic<double> beat { 0.0 };           // 触发时刻（拍）
    std::atomic<double>* playhead_beats = nullptr;   // AudioEngine 播放头（注入）
    std::atomic<bool>* playing = nullptr;             // AudioEngine 播放状态（注入）

    // 触发一次：从 beat 时刻开始重放包络（覆盖播放头指针后必须由 MixEngine 注入）。
    void Trigger (double trigger_beat) noexcept
    {
        beat.store (trigger_beat, std::memory_order_relaxed);
        generation.fetch_add (1, std::memory_order_relaxed);
    }
};

//==============================================================================
// 轨道音频源（AudioIn 节点）的渲染状态：由 AudioEngine 注入（稳定生存期）。
//
// 第 18 轮（崩溃修复）：clips / env_trigger 一律用 shared_ptr 发布。
// 旧实现把这两个状态存成裸指针（指向 AudioEngine 快照 map 里的 vector、
// MixEngine 的 env 状态 map 条目），音频线程在渲染期间直接解引用。问题是
// UI 线程重建快照时会 clear / erase 同一批容器（增删轨道、加载工程、删片段），
// 音频线程读到已释放的容器缓冲 = 随机地址访问违例（用户日志中的
// "audio callback crashed in phase 'schedulemidi', fault_addr=0x7ff77..."）。
// 现在音频线程只做"原子/短锁拷贝 shared_ptr"，对象由引用计数保证活到用完，
// 发布方（UI 线程）换指针即可，不再需要把锁持有到整个渲染结束。
struct TrackClipPlaybackData
{
    int clip_id = 0;
    double start_beat = 0.0;
    double length_beats = 0.0;
    // 第 142 轮（用户："让时间轴实际上是时间……保证音频显示不出错"）：
    // 音频片段的"每拍多少秒"用**它自己起点处的 BPM**锁住，不再用块 BPM。
    //   · 时间轴改成真实时间之后，播放头在一个块里跨过 BPM 标记时块 BPM 是变的，
    //     拿它换算读指针会让音频在标记处**跳一下**（听起来像爆音/丢音）；
    //   · 用片段起点 BPM = 这段音频不随速度地图变形（音频不 warp 的常识行为），
    //     而且与画面宽度（length_beats × 该段每拍像素）严格一致。
    double start_bpm = 120.0;
    std::shared_ptr<juce::AudioBuffer<float>> buffer;
    double source_sample_rate = 44100.0;
    // Pattern 片段（第 6 轮）：pattern_length > 0 时按循环播放内部内容，
    // pattern_clips 为相对 pattern 起点的嵌套音频片段（已展平）。
    double pattern_length = 0.0;
    std::vector<TrackClipPlaybackData> pattern_clips;
    // 第 18 轮（用户问题 2）：片段增益（线性 0..4，1 = 原始音量）。
    // 片段级音量，独立于轨道推子（TrackAudioOut 的 gain），保存进工程。
    float gain = 1.0f;
    // 【第 31 轮】音频片段基础编辑（第 30+ 轮"切开/相位反转/淡入淡出"）：
    // 全部非破坏式属性，播放时由 MixClipIntoBuffer 应用。
    double source_offset_beats = 0.0;   // 源内偏移（拍）：播放从源文件该位置开始
    bool polarity_invert = false;       // 相位反转：输出取反
    double fade_in_beats = 0.0;         // 淡入（拍）：片段头线性增益
    double fade_out_beats = 0.0;        // 淡出（拍）：片段尾线性增益
    // 第 94 轮（用户 4）：磁带式变速倍率（1 = 原速）。
    // 读指针步长乘以它：>1 读得更快 = 时长变短且音高升高（像磁带加速）。
    double stretch_ratio = 1.0;
    // 第 150 轮（用户定稿）：音频片段三模式。
    //   0 = none （不变速：一个采样不扭）
    //   1 = wsola（变速不变调：预伸缩，ratio 归 1）
    //   2 = tape （变速变调：不预伸缩，ratio 交给读指针重采样）
    // 0 = none（不变速，默认）/ 1 = wsola（变速不变调）/ 2 = tape（变速变调）。
    // 第 163 轮：默认从 1 改成 0 —— 任何没显式赋值的构造路径都不该"偷偷伸缩"。
    int audio_mode = 0;
    //==========================================================================
    // 第 125 轮（用户："audio 轨道的鼓机根本发不出声音，应该在那个点发出
    // 转化源的声音"）：
    // 音频鼓机片段不再"连续播放"，而是每个格子在它那一拍**触发一次完整采样**。
    // drum_voices 是快照构建期就展开好的"伪片段"（start_beat = 触发拍，
    // length = 采样总长），音频线程只遍历、不分配、不拷贝。
    //==========================================================================
    bool is_drum_clip = false;
    std::vector<TrackClipPlaybackData> drum_voices;

    //==========================================================================
    // 第 158 轮（用户："音频选择变速，也会在变 BPM 时发生一点小小的撕裂"）：
    // 变速片段换了伸缩倍率 = 换了**另一份 buffer**（长度不同），而读指针仍是
    // "片段内拍 × 采样率" —— 换的那一刻读到的内容会跳一截，听起来就是一声轻响。
    // 这里给"刚换过 buffer"的片段一个极短的淡入，把跳变按在 5ms 里盖住。
    // 只在换 buffer 的那一次置位，稳态播放不受影响（不衰减、不改音色）。
    //==========================================================================
    int declick_samples = 0;
    // 第 159 轮：第 158 轮的 declick 是**死代码**——混音函数里每块都从 1.0 起，
    // `jmin(1.0, declick)` 恒等于 1，淡入从未发生过（真因就是撕裂点不掉）。
    // 现在记录"换 buffer 那一刻的播放头拍位"，音频线程用 tempo_curve 把
    // 当前拍反算成已过去的秒数 → 跨 audio block 也能连续地淡入，且无可变状态。
    double declick_start_beat = 0.0;

    //==========================================================================
    // 第 161 轮（用户 P0-2："极端 BPM 跳变还能听出接缝"）：
    // 上一版只是"淡入新的" —— 那 5ms 里新 buffer 的输出本身还不是旧内容，
    // 于是声音被压低一下（一个 5ms 的小洞），快的跳变听起来仍是一声"啪"。
    //
    // 真正的交叉淡化需要**同时有两份内容**：这里存下切换前那份 buffer
    //（原声或上一版伸缩结果）与它的采样率。两份的读位置都由同一个
    // `playhead_seconds` 决定（纯函数），所以音频线程不需要额外状态：
    //   out = new(pos) × a + old(pos) × (1 − a)
    // a 在 declick 窗口内从 0 线性走到 1 —— 没有空洞，也没有硬切。
    // 只保留一次快照，下一次重建就自然释放。
    //==========================================================================
    std::shared_ptr<const juce::AudioBuffer<float>> xfade_buffer;
    double xfade_source_sample_rate = 0.0;
};

// 轨道片段快照：音频线程读的是一份**不可再被修改**的 vector（每次重建换新对象）。
using TrackClipSnapshot = std::vector<TrackClipPlaybackData>;

struct TrackSourceState
{
    std::atomic<double>* playhead_beats = nullptr;   // AudioEngine 播放头
    std::atomic<double>* bpm = nullptr;              // AudioEngine 渲染 BPM 镜像
    std::atomic<bool>* playing = nullptr;            // AudioEngine 渲染播放状态
    // 片段快照 / env 触发状态（第 22 轮修正：**由状态对象自己持有** shared_ptr，
    // 不再指向 AudioEngine map 里的槽位）。
    //
    // 旧实现是 `std::shared_ptr<const TrackClipSnapshot>* clips`，指向
    // `AudioEngine::_source_snapshots[track_id]` 这个 **map 节点**；而
    // RebuildPlaybackSnapshot 每次重建都会 erase / clear 这些节点 —— 音频线程在
    // `TrackSourceProcessor::processBlock` 里 `*_state->clips` 直接拷贝这个
    // shared_ptr，读到的就是**已释放的对象**，拷贝引用计数时踩野指针。
    // 证据：`mix_engine.log` 的崩溃栈
    //   `TrackSourceProcessor::processBlock+343 → _Ptr_base<...>::_Copy_construct_from
    //    → _Incref`（0xC0000005，实时回调与导出渲染都会中招）。
    // 后果不只是崩溃：坏指针混进来的垃圾样本会被主限幅器压成满幅方波，
    // 听感就是"持续的刺耳噪声"（导出尤其明显，因为离线渲染跑满整首）。
    //
    // 现在：地址属于状态对象（只随状态销毁），读侧一律在 snapshot_lock 内
    // 拷贝一份 shared_ptr 再渲染（锁内只做一次引用计数自增，微秒级）。
    std::shared_ptr<const TrackClipSnapshot> clips;
    // 第 157 轮：BPM 自动化积分曲线。none（不变速）片段的读指针必须按
    // "真实秒 = ∫60/BPM dbeat"推进，否则 Auto 变速时听起来就是磁带式变调。
    std::shared_ptr<const TempoCurve> tempo_curve;
    std::shared_ptr<EnvTriggerState> env_trigger;   // 第 13 轮：env 触发状态
    // 第 25 轮（堆损坏根因修复）：这把锁**由状态对象自己持有**，从对象出生起就有效，
    // **永远不可能是 nullptr**。
    //
    // 旧实现是 `juce::CriticalSection* snapshot_lock`，由 AudioEngine::InjectSourceState
    // 事后注入；而"处理器 + 状态"是**先建好、后注入**的，中间这段时间里音频回调
    // （设备在启动阶段就已经打开）会走进读侧这个分支：
    //     if (_state->snapshot_lock != nullptr) { 加锁拷贝 } else { 不加锁拷贝 }
    // —— 音频线程就在**不加锁**的情况下拷贝 shared_ptr，而消息线程正拿着
    // AudioEngine::_snapshot_lock 写同一个 shared_ptr（发布新快照）。
    // 撕裂的 shared_ptr 会把引用计数自增到一个已失效/已释放的控制块上，
    // 直接写坏堆块尾 —— 即用户看到的
    //   `HEAP CORRUPTION DETECTED: ... wrote to memory after end of heap buffer`
    // 以及 0xC0000374 / 0xC0000005（同一根因的两种表现）。
    // 自带锁之后读侧**无条件加锁**，注入顺序不再影响正确性。
    juce::CriticalSection clips_lock;
    std::atomic<int>* mixed_clip_count = nullptr;    // 本块混音片段计数（诊断）
    // 焦点片段（第 8 轮 Pattern/Segment 模式）：非 0 时只混音该片段的片段（其他全静音）。
    std::atomic<int>* focus_clip_id = nullptr;
    // 父级门控（第 9 轮 P3-8 pattern 内轨道路由链）：非空且为 false 时整链静音
    // （父 pattern 轨道被静音/独奏抑制时置 false，与主界面轨道静音语义对等）。
    std::atomic<bool>* parent_gate = nullptr;
};

//==============================================================================
// TrackSourceProcessor：AudioIn 节点的 DSP——按播放头混音该轨道的片段（原始信号，
// 不带音量/声像；音量/声像固定位于 TrackAudioOut 内）。由 MixEngine 创建并管理。
class TrackSourceProcessor final : public juce::AudioProcessor
{
public:
    explicit TrackSourceProcessor (TrackSourceState* state);
    ~TrackSourceProcessor() override = default;

    // juce::AudioProcessor
    const juce::String getName() const override;
    void prepareToPlay (double sample_rate, int samples_per_block) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    double getTailLengthSeconds() const override;
    bool hasEditor() const override;
    juce::AudioProcessorEditor* createEditor() override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& new_name) override;
    void getStateInformation (juce::MemoryBlock& dest_data) override;
    void setStateInformation (const void* data, int size_in_bytes) override;

private:
    TrackSourceState* _state;
    double _sample_rate = 44100.0;
    // 第 13 轮：上一块的播放头拍（片段开始检测：本块跨入片段起点 = 触发 env）。
    double _last_playhead = -1.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TrackSourceProcessor)
};

//==============================================================================
// 轨道 MIDI 源（MidiIn 节点）的状态：AudioEngine 每块投递音符事件（QueueTrackMidi）。
struct TrackMidiState
{
    juce::CriticalSection midi_lock;
    juce::MidiBuffer pending;
};

//==============================================================================
// TrackMidiSourceProcessor：MidiIn 节点的 DSP——把该轨道待调度的 MIDI 事件
// 输出到图中（下游插件消费）。由 MixEngine 创建并管理。
class TrackMidiSourceProcessor final : public juce::AudioProcessor
{
public:
    explicit TrackMidiSourceProcessor (TrackMidiState* state);
    ~TrackMidiSourceProcessor() override = default;

    // juce::AudioProcessor
    const juce::String getName() const override;
    void prepareToPlay (double sample_rate, int samples_per_block) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    double getTailLengthSeconds() const override;
    bool hasEditor() const override;
    juce::AudioProcessorEditor* createEditor() override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& new_name) override;
    void getStateInformation (juce::MemoryBlock& dest_data) override;
    void setStateInformation (const void* data, int size_in_bytes) override;

private:
    TrackMidiState* _state;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TrackMidiSourceProcessor)
};

//==============================================================================
// 内置乐器（默认 VSTi，乐器轨默认节点图的 PluginInstrument 节点使用）：
// 简单复音正弦合成器（juce::Synthesiser），无需外部插件即可发声。
class BuiltInInstrumentProcessor final : public juce::AudioProcessor
{
public:
    BuiltInInstrumentProcessor();
    ~BuiltInInstrumentProcessor() override = default;

    // juce::AudioProcessor
    const juce::String getName() const override;
    void prepareToPlay (double sample_rate, int samples_per_block) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    double getTailLengthSeconds() const override;
    bool hasEditor() const override;
    juce::AudioProcessorEditor* createEditor() override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& new_name) override;
    void getStateInformation (juce::MemoryBlock& dest_data) override;
    void setStateInformation (const void* data, int size_in_bytes) override;

private:
    juce::Synthesiser _synth;
    // 第 14 轮：最近的声像 CC10（0..127；音频线程 processBlock 预扫描写入，
    // 音头 startNote 读取——每个音符前必有 CC10，故得该音符自己的声像）。
    int _pan_cc = 64;

    //==========================================================================
    // 第 39 轮（用户要求）：**内置乐器支持完整的 MIDI 功能** —— 弯音 / 调制轮 /
    // 延音踏板 / 通道音量与表情 / 触后 / 程序变更，且**不在主界面显示任何控件**。
    // 这些值只在音频线程 processBlock 里写、在音色 renderNextBlock 里读（同一线程），
    // 所以普通成员即可，不需要原子量。
    //==========================================================================
    float _channel_volume = 1.0f;   // CC7  通道音量
    float _expression = 1.0f;       // CC11 表情
    float _aftertouch = 0.0f;       // 通道压力 / 复音触后（0..1）
    int _bend_value = 8192;         // 弯音轮原始值（中心 0x2000 = 8192）
    int _mod_cc = 0;                // CC1 调制轮（0..127）
    int _program = 0;               // 程序变更 → 波形（0..3）

public:
    int GetLastPanCc() const noexcept { return _pan_cc; }

    // 弯音范围固定 ±2 半音（最常见默认值；用户要求"不在主界面显示"，故不给控件）。
    static constexpr float kBendRangeSemitones = 2.0f;

    // 下面三个 getter 由音色在 renderNextBlock 内调用（音频线程）。
    float GetBendSemitones() const noexcept
    {
        return ((float) _bend_value - 8192.0f) / 8192.0f * kBendRangeSemitones;
    }
    // 颤音深度（半音）：调制轮最多 ±0.5 半音，触后再叠 ±0.5。
    float GetVibratoSemitones() const noexcept
    {
        return ((float) _mod_cc / 127.0f) * 0.5f + _aftertouch * 0.5f;
    }
    int GetWaveformIndex() const noexcept { return juce::jlimit (0, 3, _program % 4); }
    // 通道音量 × 表情（作用在整条乐器输出上）。
    float GetChannelGain() const noexcept
    {
        return juce::jlimit (0.0f, 1.0f, _channel_volume) * juce::jlimit (0.0f, 1.0f, _expression);
    }

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BuiltInInstrumentProcessor)
};

//==============================================================================
// GroupInProcessor：GroupAudioIn 节点的 DSP（第 5 轮）。
// 直通节点：子级轨道的 TrackAudioOut 信号经图内求和叠加到其输入，再送入组链。
class GroupInProcessor final : public juce::AudioProcessor
{
public:
    GroupInProcessor();
    ~GroupInProcessor() override = default;

    // juce::AudioProcessor
    const juce::String getName() const override;
    void prepareToPlay (double sample_rate, int samples_per_block) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    double getTailLengthSeconds() const override;
    bool hasEditor() const override;
    juce::AudioProcessorEditor* createEditor() override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& new_name) override;
    void getStateInformation (juce::MemoryBlock& dest_data) override;
    void setStateInformation (const void* data, int size_in_bytes) override;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GroupInProcessor)
};

//==============================================================================
// 广播总线状态（第 4 轮）：每个标签一份双缓冲（音频 + MIDI）。
// sender 写入 audio_write/midi_write；ProcessBlock 开头交换双缓冲，
// receiver 读取上一块的 audio_read/midi_read（图内无锁，单音频线程）。
struct BroadcastBusState
{
    juce::AudioBuffer<float> audio_write;
    juce::AudioBuffer<float> audio_read;
    juce::MidiBuffer midi_write;
    juce::MidiBuffer midi_read;
};

//==============================================================================
// BroadcastSenderProcessor：BroadcastSender 节点的 DSP（第 4 轮）。
// 输入信号（音频 + MIDI）写入标签总线；输出为输入直通（输出引脚通常不接线）。
class BroadcastSenderProcessor final : public juce::AudioProcessor
{
public:
    explicit BroadcastSenderProcessor (BroadcastBusState* bus);
    ~BroadcastSenderProcessor() override = default;

    void SetBus (BroadcastBusState* bus) noexcept { _bus = bus; }

    // juce::AudioProcessor
    const juce::String getName() const override;
    void prepareToPlay (double sample_rate, int samples_per_block) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    double getTailLengthSeconds() const override;
    bool hasEditor() const override;
    juce::AudioProcessorEditor* createEditor() override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& new_name) override;
    void getStateInformation (juce::MemoryBlock& dest_data) override;
    void setStateInformation (const void* data, int size_in_bytes) override;

private:
    BroadcastBusState* _bus;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BroadcastSenderProcessor)
};

//==============================================================================
// BroadcastReceiverProcessor：BroadcastReceiver 节点的 DSP（第 4 轮）。
// 从标签总线读取上一块数据（音频 + MIDI）输出；输出引脚类型跟随源信号类型。
// 总线不存在（广播源丢失）时输出静音。
class BroadcastReceiverProcessor final : public juce::AudioProcessor
{
public:
    explicit BroadcastReceiverProcessor (BroadcastBusState* bus);
    ~BroadcastReceiverProcessor() override = default;

    void SetBus (BroadcastBusState* bus) noexcept { _bus = bus; }

    // juce::AudioProcessor
    const juce::String getName() const override;
    void prepareToPlay (double sample_rate, int samples_per_block) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    double getTailLengthSeconds() const override;
    bool hasEditor() const override;
    juce::AudioProcessorEditor* createEditor() override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& new_name) override;
    void getStateInformation (juce::MemoryBlock& dest_data) override;
    void setStateInformation (const void* data, int size_in_bytes) override;

private:
    BroadcastBusState* _bus;
    int _block_size = 512;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BroadcastReceiverProcessor)
};


//==============================================================================

//==============================================================================
// 宿主播放头（第 9 轮 P0-1）：把宿主节拍/采样率/PPQ/循环区喂给图中的所有插件。
// AudioProcessorGraph 在 processBlock 时会把本对象分发给每个节点处理器，
// 插件（Vital 等依赖宿主节拍的）在 ProcessContext 中即可读到正确的时间线。
// 状态由 AudioEngine 在每块渲染前写入（原子量），实时与离线导出共用。
class HostPlayHead final : public juce::AudioPlayHead
{
public:
    void SetPosition (double sample_rate, double bpm, double ppq, double ppq_last_bar_start,
                      bool playing, bool looping, double loop_start_ppq, double loop_end_ppq,
                      int64 time_in_samples)
    {
        _sample_rate = sample_rate > 0.0 ? sample_rate : 44100.0;
        _bpm = bpm;
        _ppq = ppq;
        _ppq_last_bar_start = ppq_last_bar_start;
        _playing = playing;
        _looping = looping;
        _loop_start = loop_start_ppq;
        _loop_end = loop_end_ppq;
        _time_in_samples = time_in_samples;
    }

    // 导出/离线渲染开始前强制刷新（导出采样率可能与实时设备不同）。
    void SetNonRealtime (bool is_non_realtime) noexcept { _non_realtime = is_non_realtime; }

    // 拍号（第 16 轮 bug 修复）：此前 getPosition() 硬编码 {4,4}，与调用方
    // 按工程拍号算出的 ppqPositionOfLastBarStart 自相矛盾——非 4/4 工程里
    // 插件拿到的小节线位置是错的（Vital 等按小节同步的插件会整体错位）。
    void SetTimeSignature (int numerator, int denominator) noexcept
    {
        _time_sig_numerator.store (numerator > 0 ? numerator : 4, std::memory_order_relaxed);
        _time_sig_denominator.store (denominator > 0 ? denominator : 4, std::memory_order_relaxed);
    }

    juce::Optional<juce::AudioPlayHead::PositionInfo> getPosition() const override
    {
        if (_sample_rate <= 0.0)
            return {};

        juce::AudioPlayHead::PositionInfo info;
        info.setTimeInSamples (_time_in_samples);
        info.setTimeInSeconds ((double) _time_in_samples / _sample_rate);
        info.setPpqPosition (_ppq);
        info.setPpqPositionOfLastBarStart (_ppq_last_bar_start);
        info.setBpm (_bpm);
        info.setTimeSignature (juce::AudioPlayHead::TimeSignature {
            _time_sig_numerator.load (std::memory_order_relaxed),
            _time_sig_denominator.load (std::memory_order_relaxed) });
        info.setIsPlaying (_playing);
        info.setIsLooping (_looping);
        info.setLoopPoints (juce::AudioPlayHead::LoopPoints { _loop_start, _loop_end });
        return info;
    }

private:
    std::atomic<double> _sample_rate { 44100.0 };
    std::atomic<double> _bpm { 120.0 };
    std::atomic<double> _ppq { 0.0 };
    std::atomic<double> _ppq_last_bar_start { 0.0 };
    std::atomic<int> _time_sig_numerator { 4 };
    std::atomic<int> _time_sig_denominator { 4 };
    std::atomic<bool> _playing { false };
    std::atomic<bool> _looping { false };
    std::atomic<double> _loop_start { 0.0 };
    std::atomic<double> _loop_end { 16.0 };
    std::atomic<int64> _time_in_samples { 0 };
    std::atomic<bool> _non_realtime { false };
};

//==============================================================================
// 第 12 轮：内置 DSP 节点处理器（com/sep/spl/chg/mono/vol/vol-dB/bal/pan/
// delay-ms/delay-beats/meter/probe）。单类多形态：按 UtilityKind 切换 DSP。
// 参数实现 AudioProcessor 标准参数 API（归一化 0..1），宿主自动化可直接绑定。
enum class UtilityKind : int
{
    kCombine, kSplit, kCrossover, kSwap, kMonoFold,
    kVolumeLin, kVolumeDB, kBalance, kPan,
    kDelayMs, kDelayBeats, kMeter, kProbe, kEnv,
    // 第 19 轮（用户问题 6）：变调（音分）/ 音频输入 / 音频输出。
    kPitch, kAudioInput, kAudioOutput,
    // 第 38 轮：推子（音量 dB + 声像）—— 与 TrackOutProcessor 里的推子同一套数学。
    kGainPan,
    // 第 40 轮：极性翻转（波形乘 -1）。
    kPolarity,
    // 第 112 轮：暂存释放（Delay 语义修正）+ MIDI 事件处理节点族。
    kHoldMs, kHoldBeats,
    kMidiTranspose, kMidiNormalize, kMidiSender, kMidiReceiver,
    // 第 145 轮（批次 1）：内置混音处理三件套（EQ / 压缩 / 混响）。
    kEq, kCompressor, kReverb,
    // 第 148 轮（批次 4）：内置采样器（收 MIDI 的内置乐器；枚举追加在末尾）。
    kSampler,
    // 第 153 轮：原生 SF2 采样器（SoundFont 2；同样收 MIDI 的内置乐器）。
    kSf2,
    // 第 154 轮：3x Osc（三振荡器内置乐器；同样收 MIDI）。
    kOsc3,
    // 第 156 轮：Bit Invader（可画波表的位反转合成器；同样收 MIDI）。
    kBitInvader,
    // 第 176 轮：内置限幅器（阈值 / 释放 / 补偿增益）。
    kLimiter
};

UtilityKind UtilityKindForType (MixNodeType type);
bool UtilityHasParam (MixNodeType type) noexcept;

// 第 148 轮（批次 4）：解码采样文件进内存（**消息线程**调用；WAV/AIFF 等
// 按 AudioFormatManager 注册的基础格式）。失败返回 nullptr。
std::shared_ptr<juce::AudioBuffer<float>> DecodeSampleFileForSampler (
    const juce::File& file, double& out_sample_rate);

// 探针监听目标（MixEngine 持有；probe 处理器写入，ProcessBlock 叠加到设备输出）。
struct ProbeTapState
{
    juce::AudioBuffer<float> buffer;   // 2 通道
    std::atomic<int> samples { 0 };
    std::atomic<bool> listening { false };
};

//==============================================================================
// UtilityNodeProcessor：所有内置 DSP 节点的统一处理器。
class UtilityNodeProcessor final : public juce::AudioProcessor
{
public:
    UtilityNodeProcessor (UtilityKind kind, int pin_count,
                          const std::vector<NodeParamDef>& defs, ProbeTapState* tap);
    // 第 20 轮：析构必须**在 .cpp 里**定义——成员 _pitch 是
    // unique_ptr<PitchShifter>，而 PitchShifter 在本头文件里只有前置声明
    // （隐式内联析构会要求完整类型，见 MixProcDsp.cpp 的实现）。
    ~UtilityNodeProcessor() override;

    // 物理值写入（引擎 SetNodeParam / 同步用；自动化经 setParameter 归一化进入）。
    void SetParamPhysical (int index, double value);
    double GetParamPhysical (int index) const;
    // 第 13 轮：env 包络数据注入（模型 -> 处理器；触发状态由引擎注入）。
    void SetEnvData (const std::vector<NodeEnvPoint>& points, int curve_mode);
    // 第 18 轮：shared_ptr 持有触发状态——引擎 map 条目被 erase 时状态仍活着
    // （音频线程可能在 erase 之后仍在渲染该处理器）。
    void SetEnvTriggerState (std::shared_ptr<EnvTriggerState> state) noexcept
    {
        _env_trigger = std::move (state);
    }
    // meter 数据（UI 读取；UI 线程安全：读原子快照）。
    void GetMeterData (float& peak_l, float& peak_r, float& rms_l, float& rms_r) const noexcept;

    // juce::AudioProcessor
    const juce::String getName() const override;
    void prepareToPlay (double sample_rate, int samples_per_block) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    double getTailLengthSeconds() const override;
    bool hasEditor() const override;
    juce::AudioProcessorEditor* createEditor() override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& new_name) override;
    int getNumParameters() override;
    float getParameter (int index) override;
    void setParameter (int index, float new_value) override;
    const juce::String getParameterName (int index) override;
    const juce::String getParameterText (int index) override;
    // 第 13 轮：标准参数树（JUCE 8 自动化/宿主经 getParameters() 访问；
    // 构造时 setParameterTree；参数对象写穿到 _params）。
    void getStateInformation (juce::MemoryBlock& dest_data) override;
    void setStateInformation (const void* data, int size_in_bytes) override;

    //==========================================================================
    // 第 42 轮（用户反馈"绑定到 fader 的自动化没反应"）：取某个参数的**定义范围**。
    // 自动化的 `plugin:<轨>:<节点>:<参数>` 目标用的是**归一化 0..1** 曲线，
    // 写值前必须映射回物理量（dB / 半音 / 毫秒…），映射就需要 min/max/step。
    // 直接读本处理器自己的 `_defs`：**不访问模型、不分配内存、不加锁**，
    // 所以音频线程可以直接调用（ApplyAutomationForBlock 就在音频线程）。
    //==========================================================================
    bool GetParamRangeForAutomation (int index, double& min_value, double& max_value,
                                     double& step) const noexcept
    {
        if (index < 0 || index >= _param_count || index >= (int) _defs.size())
            return false;
        const auto& def = _defs[(size_t) index];
        min_value = def.min_value;
        max_value = def.max_value;
        step = def.step;
        return true;
    }

    //==========================================================================
    // 第 148 轮（批次 4）：kSampler 采样数据发布（**消息线程**调用；
    // 解码在 MixEngine::LoadSamplerSample / 节点创建路径完成，这里只发布）。
    // 音频线程 processBlock 内**短锁拷贝一份 shared_ptr**（锁内只有一次引用
    // 计数自增，微秒级 —— 与 TrackSourceState::clips_lock 同一模式）；
    // 采样缓冲发布后不可再修改，音频线程读到的永远是完整数据。
    //==========================================================================
    void SetSamplerSample (std::shared_ptr<juce::AudioBuffer<float>> buffer,
                           double source_sample_rate, const juce::String& path)
    {
        const juce::ScopedLock lock (_sampler_lock);
        juce::ignoreUnused (path);
        _sampler_buffer = std::move (buffer);
        _sampler_source_rate = source_sample_rate > 0.0 ? source_sample_rate : 44100.0;
    }

    //==========================================================================
    // 第 153 轮：kSf2 预置数据发布（**消息线程**调用；解析/读样本在
    // MixEngine::LoadSf2Preset 完成）。与采样器同款：发布后数据不可变，
    // 音频线程块开头短锁拷一份 shared_ptr。
    //==========================================================================
    void SetSf2Preset (std::shared_ptr<const Sf2PresetData> preset)
    {
        const juce::ScopedLock lock (_sf2_lock);
        _sf2_preset = std::move (preset);
    }

    //==========================================================================
    // 第 154 轮（用户："自带各个乐器最好有图形化显示界面（……使用文件波形……）"）：
    // 界面预览用 —— 把采样 / 预置的波形压成 max_bins 个"绝对值峰值"。
    //   · **消息线程**调用；短锁内只读 shared_ptr + 只读样本，不分配（out 由调用方给）。
    //   · 只取前 max_bins 份里每份的一个绝对值最大点（8192 长的采样也只要
    //     max_bins 次扫描），绘制一帧的开销可忽略。
    //   · 返回写入的 bin 数（0 = 还没有数据）。
    //==========================================================================
    int CopySamplerWaveformPeaks (float* out, int max_bins) const;
    int CopySf2WaveformPeaks (float* out, int max_bins) const;

    //==========================================================================
    // 第 156 轮：kBitInvader 波表发布 / 读取（**消息线程**调用）。
    //   · 波表是 UI 上"用鼠标画"出来的，长度固定 kBitInvaderTableSize（64 点）。
    //   · 与采样器同款：发布后不可变；音频线程块开头短锁拷 shared_ptr 再读，
    //     所以画波形（每秒可能几十次）不会让音频线程读到半张表。
    //   · Set 接受任意长度（>2），内部重采样到 64 点并夹到 -1..+1。
    //==========================================================================
    void SetBitInvaderWave (const std::vector<float>& table);
    // 返回写入的点数（0 = 还没有表；此时音频线程用内置锯齿）。
    int CopyBitInvaderWave (float* out, int max_points) const;

private:
    // 标准参数树条目：读写 _params（与 setParameter/setParameter 同一存储）。
    class UtilityParam final : public juce::AudioProcessorParameterWithID
    {
    public:
        UtilityParam (UtilityNodeProcessor* owner, int index, const NodeParamDef& def);
        float getValue() const override;
        void setValue (float new_value) override;
        float getDefaultValue() const override;
        juce::String getText (float normalised_value, int maximum_string_length) const override;
        float getValueForText (const juce::String& text) const override;
        bool isDiscrete() const override;
        bool isBoolean() const override;
        int getNumSteps() const override;

    private:
        UtilityNodeProcessor* _owner;
        int _index;
        NodeParamDef _def;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UtilityParam)
    };
    friend class UtilityParam;
    struct Biquad
    {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double z1 = 0.0, z2 = 0.0;
        double Process (double x)
        {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
        void Reset() { z1 = z2 = 0.0; }
    };
    static void MakeButterworthLP (Biquad& b, double freq_hz, double sample_rate);
    static void MakeButterworthHP (Biquad& b, double freq_hz, double sample_rate);

    UtilityKind _kind;
    int _pin_count = 2;   // com 输入数 / spl 输出数
    std::vector<NodeParamDef> _defs;
    // 固定 16 槽（MSVC 的 vector 扩容需要 atomic 可移动；参数最多 16 个）。
    std::array<std::atomic<float>, 16> _params;
    int _param_count = 0;
    ProbeTapState* _tap = nullptr;
    double _sample_rate = 48000.0;

    // 分频：LR4（两级 Butterworth）每频段每通道独立滤波器状态
    // [band][channel][cascade]（第 13 轮：共享状态会导致通道间状态污染，
    // 每块边界相位跳变瞬态 = 分频输出周期性的高频爆音/频带泄漏）。
    std::vector<std::array<std::array<Biquad, 4>, 2>> _xover_lp;   // 低通链
    std::vector<std::array<std::array<Biquad, 4>, 2>> _xover_hp;   // 高通链
    int _xover_bands = 2;
    // 第 13 轮：当前生效的分频点（系数只在频率变化时重建；避免每块重建
    // 清零滤波器状态 = 每块起点阶跃瞬态（高频咔哒声/分频测试失真））。
    std::array<double, 15> _xover_freqs { 0.0 };
    // 第 13 轮：分频输入暂存（band0 输出覆盖输入通道 0/1，处理前必须拷贝）。
    juce::AudioBuffer<float> _xover_input;

    // 延迟：环形缓冲（2 通道）。
    juce::AudioBuffer<float> _delay_line;
    int _delay_write = 0;
    double _delay_samples_current = 0.0;
    // 第 112 轮 hold：暂存/释放两阶段状态机的相位累加（样本数）。
    int _hold_phase_samples = 0;
    // 第 112 轮 MIDI：改写事件用的预分配暂存（prepareToPlay 里 ensureSize；
    // 音频线程只 clear/addEvent/swapWith，绝不分配）。
    juce::MidiBuffer _midi_scratch;

    // 电平表状态（进程内累积 + UI 原子快照）。
    double _rms_acc_l = 0.0, _rms_acc_r = 0.0;
    int _rms_count = 0;
    float _block_peak_l = 0.0f, _block_peak_r = 0.0f;
    std::atomic<float> _ui_peak_l { 0.0f }, _ui_peak_r { 0.0f };
    std::atomic<float> _ui_rms_l { 0.0f }, _ui_rms_r { 0.0f };
    // 声相立体声/单声道判定（通道能量检测）。
    float _pan_energy_r = 0.0f;
    float _pan_energy_diff = 0.0f;

    // 第 13 轮：env 包络状态（触发轮询 + 包络求值）。
    std::shared_ptr<EnvTriggerState> _env_trigger;
    int _env_last_generation = 0;
    double _env_trigger_beat = 0.0;
    std::vector<NodeEnvPoint> _env_points;
    int _env_curve_mode = 1;
    // 求值：相对触发时刻的拍 -> 归一化包络值（Step/Linear；播完保持最后值）。
    double EvaluateEnvValue (double beat) const noexcept;

    //==========================================================================
    // 第 20 轮（用户问题 5）：pitch 节点的变调延迟线已**移出**本类。
    //
    // 拆分原因：pitch 的读指针是跨块累积的浮点状态，一旦 NaN/越界就会在音频线程
    // 越界读（`(int)NaN` = INT_MIN），表现为"一加载 pitch 就崩溃"。
    // 第 60 轮（用户："Audio 轨道上的 pitch 还是会造成颤音"）：
    // 旧的 PitchShifter（双抽头延迟线）有**固有**的梳状干涉伪影（实测最坏 52% 包络
    // 调制），改用相位声码器（Source/Mix/MixPitchVocoder.{h,cpp}）：最坏 4.4%。
    // 指针只对 kPitch / kGainPan（推子的 Pitch 参数）创建。
    std::unique_ptr<PhaseVocoderPitchShifter> _pitch;

    //==========================================================================
    // 第 145 轮（批次 1）：内置混音处理三件套（EQ / 压缩 / 混响）。
    // ★ 音频线程纪律：所有缓冲/对象在 prepareToPlay 里准备；processBlock 内
    //   **零分配**（EQ 系数用 ArrayCoefficients 算到栈上数组，再原地写进
    //   已分配的 Coefficients，见 MixProcDsp.cpp 的 UpdateEqCoefficients）。
    //==========================================================================
    // EQ：每声道 低架 / 中峰 / 高架 各一个。
    juce::dsp::IIR::Filter<float> _eq_low[2], _eq_mid[2], _eq_high[2];
    // 系数缓存（物理参数：低增益/低频率/中增益/中频率/中Q/高增益/高频率）。
    std::array<double, 7> _eq_cached { 1.0e30, 1.0e30, 1.0e30, 1.0e30,
                                       1.0e30, 1.0e30, 1.0e30 };
    bool _eq_coef_ready = false;
    // 参数 -> 滤波器系数（参数变化时调用；只在 prepareToPlay 之外原地改系数）。
    void UpdateEqCoefficients() noexcept;

    // 压缩器：增益衰减量（dB，≤0）的平滑状态 + attack/release 系数缓存。
    double _comp_env_db = 0.0;
    double _comp_attack_coef = 0.0, _comp_release_coef = 0.0;
    double _comp_attack_ms_cached = -1.0, _comp_release_ms_cached = -1.0;

    // 第 176 轮：内置限幅器（kLimiter）状态。
    //   立体声联动：每样本取各声道峰值算一个目标增益，所有声道乘同一个增益。
    //   瞬时压下（保证输出 ≤ 阈值），按 Release 指数回升。
    float _lim_gain_env = 1.0f;
    double _lim_release_coef = 0.0;
    double _lim_release_ms_cached = -1.0;

    // 混响：Freeverb（参数平滑由 juce::Reverb 内部完成）+ 每声道预延迟环形缓冲。
    juce::Reverb _reverb;
    juce::AudioBuffer<float> _predelay_buffer;   // 2 x (0.2s + 4)
    int _predelay_write = 0;
    int _predelay_len = 0;
    juce::AudioBuffer<float> _reverb_dry;        // 干声暂存（预延迟只作用于湿声）
    // 上一次推给 Freeverb 的参数（变化才 setParameters，避免反复重置平滑目标）。
    std::array<float, 5> _reverb_cached { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f };

    //==========================================================================
    // 第 148 轮（批次 4）：内置采样器（kSampler）。
    // ★ 音频线程纪律：voice 固定 8 个在 prepareToPlay 就位（std::array，无堆）；
    //   processBlock 只做原子读参 / 短锁拷贝 shared_ptr / 逐样本渲染，零分配。
    //==========================================================================
    // 采样数据（消息线程 SetSamplerSample 发布，发布后只读）。
    juce::CriticalSection _sampler_lock;
    std::shared_ptr<const juce::AudioBuffer<float>> _sampler_buffer;
    double _sampler_source_rate = 44100.0;   // 采样文件自身的采样率
    // 复音 voice（音频线程专用状态；消息线程绝不触碰）。
    struct SamplerVoice
    {
        bool active = false;        // 占用中
        int note = -1;              // 触发音高（NoteOff 按它匹配）
        int start_sample = 0;       // 块内起始样本（音符事件的块内偏移）
        double read_pos = 0.0;      // 读指针（源采样坐标，含速率推进）
        double rate = 1.0;          // 播放速率（移调 × 采样率换算）
        // 第 154 轮（用户："自带 sampler 的节点……要能支持 vel 数据"）：
        // 力度增益在起音时算好（vel/127 的 1.5 次幂），块内只做一次乘法。
        float gain = 1.0f;
        juce::uint32 order = 0;     // 触发序号（偷音时抢最老）
        juce::ADSR adsr;            // 每 voice 独立包络
    };
    std::array<SamplerVoice, 8> _sampler_voices;
    juce::uint32 _sampler_voice_seq = 0;

    //==========================================================================
    // 第 154 轮：3x Osc（三振荡器内置乐器）。
    //   与采样器同一套纪律：voices 固定 8 个 std::array，processBlock 零分配；
    //   区别是"每 voice 三路相位累加器"，音高在 NoteOn 时算成每样本增量（dt），
    //   块内不再做 pow —— 三路 × 64 音符同时响也不会算出浮点热点。
    //==========================================================================
    struct Osc3Voice
    {
        bool active = false;
        int note = -1;                    // 触发音高（NoteOff 按它匹配）
        int start_sample = 0;             // 块内起始样本（只对起音块有效）
        double phase[3] { 0.0, 0.0, 0.0 };  // 归一化相位 0..1
        double dt[3] { 0.0, 0.0, 0.0 };     // 每样本相位增量 = 频率 / 采样率
        juce::uint32 noise[3] { 1u, 2u, 3u };
        float gain = 1.0f;                // 力度 × 总增益（起音时算好）
        juce::uint32 order = 0;           // 触发序号（偷音抢最老）
        juce::ADSR adsr;                  // 每 voice 独立 ADSR
    };
    std::array<Osc3Voice, 8> _osc3_voices;
    juce::uint32 _osc3_voice_seq = 0;

    //==========================================================================
    // 第 156 轮：Bit Invader（可画波表的合成器）。
    //   与 kOsc3 同一套纪律：voice 固定 8 个 std::array、processBlock 零分配、
    //   音高在 NoteOn 时算成每样本相位增量。区别只有一个：
    //   波形不是解析函数，而是**用户画的一张表**（消息线程发布，见
    //   SetBitInvaderWave），音频线程块开头拷一份 shared_ptr 后只读。
    //==========================================================================
    juce::CriticalSection _bwave_lock;
    std::shared_ptr<const std::vector<float>> _bwave_table;

    struct BitInvaderVoice
    {
        bool active = false;
        int note = -1;
        int start_sample = 0;
        double phase = 0.0;      // 归一化相位 0..1（= 表内位置 / 表长）
        double dt = 0.0;         // 每样本相位增量
        float gain = 1.0f;       // 力度 × 总增益
        float pan_l = 1.0f, pan_r = 1.0f;
        juce::uint32 order = 0;
        juce::ADSR adsr;
    };
    std::array<BitInvaderVoice, 8> _bwave_voices;
    juce::uint32 _bwave_voice_seq = 0;
    // 「周期」把表重采样到 steps 档的临时缓冲（prepareToPlay 里一次性 1024 点，
    // processBlock 只写不扩容 —— 音频线程零分配）。
    std::vector<float> _bwave_render;

    //==========================================================================
    // 第 153 轮：原生 SF2 采样器（kSf2）。
    //   预置数据由消息线程发布（不可变）；voice 只在音频线程动。
    //   与 kSampler 的区别：一个音符可能命中多个 zone（键位/力度分层），
    //   所以 NoteOn 会为**每个匹配 zone** 起一个 voice。
    //==========================================================================
    juce::CriticalSection _sf2_lock;
    std::shared_ptr<const Sf2PresetData> _sf2_preset;

    struct Sf2Voice
    {
        bool active = false;
        bool released = false;      // NoteOff 已到（包络进释音 / 循环到释音要停循环）
        int note = -1;
        int zone = -1;              // 预置 zones 下标
        int start_sample = 0;       // 块内起始样本
        double pos = 0.0;           // 读指针（zone 内相对坐标）
        double rate = 1.0;
        float gain_l = 1.0f, gain_r = 1.0f;
        juce::uint32 order = 0;
        int stage = 0;              // 0 delay,1 attack,2 hold,3 decay,4 sustain,5 release
        double stage_time = 0.0;
        float env = 0.0f;
        float release_start = 0.0f;
    };
    // 64 复音：一个音符命中多个 zone 时每个 zone 一个 voice（打击乐/分层弦乐
    // 常见 3~8 层），32 会让一个和弦就吃光整个池子。
    static constexpr int kSf2MaxVoices = 64;
    std::array<Sf2Voice, kSf2MaxVoices> _sf2_voices;
    juce::uint32 _sf2_voice_seq = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UtilityNodeProcessor)
};

//==============================================================================
// MasterGainProcessor（第 33 轮）：主输出音量，**放在主限幅器之前**。
//
// 为什么必须是独立节点、且必须在限幅器之前？
//
//   用户反馈："感觉程序自带一个下面轨道给上面轨道侧链的效果"。
//   根因：整张图只有一级**全局**增益衰减（MasterLimiter）。任何一条轨道把
//   总和峰值顶过阈值，**所有轨道一起被压**，并在 release（100ms）内慢慢恢复
//   —— 听感就是"下面那轨一响，上面那轨跟着往下掉"。
//
//   如果在设备回调里"乘在限幅器之后"（第 33 轮早先的实现），只能把已经被压扁
//   的整体再调小：限幅器该压还是压，轨道之间依旧互相牵连。
//   把主音量放到限幅器**之前**，主推子才真正等价于"把整个混音以多大电平送进
//   限幅器"——往下拉，限幅器即退出工作，轨道之间不再互相牵连。
//   这正是调音台主推子的标准位置。
class MasterGainProcessor final : public juce::AudioProcessor
{
public:
    MasterGainProcessor();

    void SetGain (float gain) noexcept { _gain.store (juce::jlimit (0.0f, 4.0f, gain)); }
    float GetGain() const noexcept { return _gain.load(); }

    // juce::AudioProcessor
    const juce::String getName() const override;
    void prepareToPlay (double sample_rate, int samples_per_block) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    double getTailLengthSeconds() const override;
    bool hasEditor() const override;
    juce::AudioProcessorEditor* createEditor() override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& new_name) override;
    void getStateInformation (juce::MemoryBlock& dest_data) override;
    void setStateInformation (const void* data, int size_in_bytes) override;

private:
    std::atomic<float> _gain { 1.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MasterGainProcessor)
};

//==============================================================================
// MasterLimiterProcessor：Master 总线最后一级（P4-10，Bug #15 + 第 12 轮重构）。
// 阈值 +0.1dB、前瞻 10ms + 平滑 attack 0.5ms / release 100ms；仅在超过 0dBFS 时
// 启动增益衰减，低于阈值完全旁通（不影响正常混音动态）。同时做 NaN/Inf 净化
// （Bug #14：导出电锯声防御）。
// 第 12 轮：旧实现逐样本即时 attack 在重限幅下把输出切成全幅方波（高频刺耳
// 噪音根源）；新实现输出 = 原波形按平滑包络缩放（无音频率增益调制）。
// 实时监听与离线导出共用同一节点（Master 输出路径唯一）。
class MasterLimiterProcessor final : public juce::AudioProcessor
{
public:
    MasterLimiterProcessor();

    // juce::AudioProcessor
    const juce::String getName() const override;
    void prepareToPlay (double sample_rate, int samples_per_block) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    double getTailLengthSeconds() const override;
    bool hasEditor() const override;
    juce::AudioProcessorEditor* createEditor() override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& new_name) override;
    void getStateInformation (juce::MemoryBlock& dest_data) override;
    void setStateInformation (const void* data, int size_in_bytes) override;

private:
    // 前瞻 1ms（第 16 轮由 10ms 下调）。
    // 旧实现之所以需要 10ms，是因为增益由**当前样本**驱动——只有很长的前瞻才能
    // 让增益在峰值到达前大致就位。新实现由**滑动窗口峰值**驱动（增益在整个窗口内
    // 保持不变、且在峰值滑出前绝不抬升），1ms 已足够让增益提前就位，同时把
    // 上报给图/导出的延迟从 480 样本降到 48 样本（@48k），
    // 显著减少 A/D 往返与导出尾部冲刷的开销。
    static constexpr double kLookaheadSeconds = 0.001;
    static constexpr double kAttackSeconds = 0.0005;     // 平滑 attack 0.5ms
    static constexpr double kReleaseSeconds = 0.1;       // release 100ms

    double _sample_rate = 44100.0;
    // 增益包络（前瞻驱动 + attack/release 平滑；旧版即时 attack 已废除）。
    float _gain_env = 1.0f;
    int _nan_count = 0;   // NaN/Inf 样本计数（诊断日志用）
    // 诊断（第 16 轮定位"图内静音"）：记录 processBlock 调用次数 / 输入峰值 /
    // 窗口峰值 / 增益，并可用 SetBypassForTest 强制直通，判断静音是否出在本节点。
public:
    struct LimiterDiag
    {
        int64 blocks_processed = 0;
        int64 samples_processed = 0;
        int last_block_samples = 0;
        float last_in_peak = 0.0f;
        float last_window_peak = 0.0f;
        float last_gain_env = 1.0f;
        float last_out_peak = 0.0f;
        int ring_size = 0;
        int latency_reported = 0;
    };
    LimiterDiag GetLimiterDiag() const noexcept { return _diag; }
    void SetBypassForTest (bool bypass) noexcept { _bypass_for_test = bypass; }
    bool IsBypassedForTest() const noexcept { return _bypass_for_test; }

    // 第 40 轮（用户要求）：**总门限开关**，默认关闭（设置项 ui.masterLimiterEnabled）。
    // 关闭 = 真旁通：不衰减、不进前瞻延迟线（延迟归零），只保留 NaN/Inf 净化。
    // 原子量：消息线程改设置，音频线程读。
    void SetLimiterEnabled (bool enabled) noexcept
    {
        _enabled.store (enabled, std::memory_order_release);
    }
    bool IsLimiterEnabled() const noexcept { return _enabled.load (std::memory_order_acquire); }

private:
    LimiterDiag _diag;
    std::atomic<bool> _enabled { false };   // 第 40 轮：默认**关闭**
    bool _bypass_for_test = false;
    // 前瞻延迟线（环形，大小 = 前瞻 + 1；getLatencySamples 返回 前瞻）。
    juce::AudioBuffer<float> _delay_line;
    int _delay_write = 0;
    float _attack_coeff = 1.0f;
    float _release_coeff = 1.0f;

    // 第 16 轮（用户问题 13"整段金属摩擦声"的根因之二）：
    // 旧实现的增益包络由**当前样本**驱动（`future_peak = |buffer[s]|`），
    // 于是 release 的 100ms 指数平滑在信号过阈期间**逐样本**朝目标 1/peak 收敛——
    // 增益以信号周期波动 = 对信号做音频率幅度调制 = 互调失真，听感就是"金属摩擦声"。
    // 正确做法（所有商用限幅器）：增益由**窗内峰值**（滑动窗口最大值）驱动，
    // 窗内峰值只在真正的峰过去后才变化，增益包络因此平滑、不含信号频率成分。
    // 用单调双端队列维护滑动窗口最大值（O(1) 摊还，无分配、无锁）。
    struct WindowPeak
    {
        float value = 0.0f;
        // 单调递增的绝对样本序号（不是环绕索引！）。
        // 必须是 64 位：用 int 会在 2^31 个样本后回绕成负数（48kHz 约 12.4 小时），
        // 此时"滑出窗口"判定恒真 -> 队列每样本被清空 -> 窗口峰值退化成当前样本，
        // 增益重新按信号频率波动 = 金属摩擦声（本类诞生的那个 bug）在长会话里复发。
        int64 index = 0;
    };
    std::deque<WindowPeak> _peak_window;
    // 单调递增的绝对样本序号：延迟线索引是环绕的（每块结束回到 0），
    // 而"滑出窗口"判定必须基于不重复的序号，否则过期峰值永远不会弹出，
    // 窗口峰值会永久停在历史最大值上（表现为增益永不释放）。
    int64 _sample_counter = 0;
    // 窗口内峰值的环形缓冲（诊断 + 窗口未填满时扫描用）。
    std::vector<float> _window_ring;
    int _window_fill = 0;              // 已填充样本数（不足一窗时用已知最大值）

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MasterLimiterProcessor)
};

//==============================================================================
// MixEngine：全局 DSP 图（单一 AudioProcessorGraph）驱动所有轨道路由与播放。
// - 模型（NodeGraphModel）是拓扑事实来源；SyncTrackFromModel 把某条轨道的
//   模型图同步进全局图（增删节点 / 连线）。
// - 音频线程调用 ProcessBlock 渲染（设备回调内），UI 线程调用 SyncTrackFromModel。
// - 所有图操作与渲染由 _graph_lock 互斥（用户操作低频，短暂阻塞可接受）。
// - 第 3 轮起：AudioIn = 轨道片段源（TrackSourceProcessor，状态由 AudioEngine 注入），
//   MidiIn = 轨道 MIDI 源（TrackMidiSourceProcessor，事件由 QueueTrackMidi 投递），

//   PluginFX/PluginInstrument = VST3 实例或内置乐器；TrackAudioOut 内部 gain/pan。
class MixEngine final
{
public:
    MixEngine();
    ~MixEngine();

    //==============================================================================
    // 设备回调（音频线程）：把设备输入喂给图（audioInputNode），渲染全局图，
    // 再把图输出叠加到设备输出缓冲。图为空时输出全零。
    void ProcessBlock (const float* const* input_channel_data, int num_input_channels,
                       float* const* output_channel_data, int num_output_channels,
                       int num_samples) noexcept;

    // 设备启动/停止：设置采样率与块大小，prepare/release 全局图。
    void Prepare (double sample_rate, int block_size);
    void Release();

    // 宿主播放头（P0-1）：每块渲染前更新；导出开始前调用 SetNonRealtime 强制刷新。
    // 采样率参数仅用于 timeInSeconds 换算（插件经 prepareToPlay 获知真实采样率）。
    void UpdatePlayHead (double sample_rate, double bpm, double ppq, double ppq_last_bar_start,
                         bool playing, bool looping, double loop_start_ppq, double loop_end_ppq,
                         int64 time_in_samples) noexcept
    {
        _playhead.SetPosition (sample_rate, bpm, ppq, ppq_last_bar_start, playing, looping,
                               loop_start_ppq, loop_end_ppq, time_in_samples);
    }
    // 离线渲染标记（导出开始前 true，结束后 false）：图与插件收到非实时通知。
    void SetNonRealtime (bool is_non_realtime) noexcept
    {
        _non_realtime_flag.store (is_non_realtime, std::memory_order_relaxed);
        _playhead.SetNonRealtime (is_non_realtime);
        if (_graph != nullptr)
            _graph->setNonRealtime (is_non_realtime);
    }

    // 拍号（第 16 轮 bug 修复）：透传给宿主播放头。此前 HostPlayHead::getPosition()
    // 硬编码 {4,4}，与 AudioEngine 按工程拍号算出的 ppqPositionOfLastBarStart
    // 自相矛盾——非 4/4 工程里插件拿到的小节线位置是错的。
    void SetTimeSignature (int numerator, int denominator) noexcept
    {
        _playhead.SetTimeSignature (numerator, denominator);
    }

    //==============================================================================
    // 拓扑（UI 线程）
    MixError SyncTrackFromModel (int track_id, const NodeGraphModel& graph_model);
    void RemoveTrack (int track_id);
    // 整体清空全局图（工程加载前调用：旧工程节点/广播/路由全部移除，
    // 避免旧节点 ID 与新工程冲突导致"标签已被占用"与插件张冠李戴）。
    void ResetAll();

    // 为模型中的插件节点注册插件实例（AudioEngine 在同步前注入）。
    // 乐器节点要求插件 acceptsMidi；实例所有权随后转移给全局图（addNode 接管）。
    MixError LoadPluginNode (MixNodeID node_id, MixNodeType type,
                             std::unique_ptr<juce::AudioProcessor> plugin);

    // 插件参数变化回调（第 11 轮）：插件节点任意参数被修改时触发
    // （可能来自音频线程；回调内禁止访问模型，需自行跳 UI 线程）。
    // 参数 = (节点 ID, 参数索引)。
    void SetOnPluginParamChanged (std::function<void (MixNodeID, int)> fn) noexcept
    {
        _on_plugin_param_changed = std::move (fn);
    }

    // 第 52 轮：插件原生界面的参数手势回调（VST3 begin/endChangeGesture）。
    // 参数 = (节点 ID, 参数索引, 是否"开始")。**只有插件界面上的真实用户操作**
    // 才会发手势（宿主 setValueNotifyingHost 不会）—— 用来让自动化"让位给人手"。
    // ⚠️ 可能来自音频线程：回调内只许存原子量。
    void SetOnPluginParamGesture (std::function<void (MixNodeID, int, bool)> fn) noexcept
    {
        _on_plugin_param_gesture = std::move (fn);
    }

    //==========================================================================
    // 第 53 轮（用户报告"关闭程序时会崩溃"）：**插件在卸载阶段崩了**时的上报。
    //
    // 实测崩溃栈（`build/resolve.py` 解析）：
    //     VST3ComponentHolder::terminate()   <- 第三方插件在这里读空指针
    //     VST3PluginInstanceHeadless::cleanup()
    //     VST3PluginInstanceHeadless::~VST3PluginInstanceHeadless()
    // 即"插件自己的析构崩了"。宿主用 SEH 兜住（见 DestroyGraphSafely），
    // 并通过这个告诉上层**是哪个插件** —— 上层写进设置，下次启动提示用户去修/删它。
    // ⚠️ 会在**消息线程的销毁流程里**被调用：回调内只许做极简、不抛异常的事。
    //==========================================================================
    void SetOnPluginTeardownCrash (std::function<void (const juce::String& plugin_name)> fn) noexcept
    {
        _on_plugin_teardown_crash = std::move (fn);
    }

    // 直接图操作（供 UI/测试使用；模型改动后最终以 SyncTrackFromModel 生效）。
    MixNodeID AddNodeToGraph (MixNodeType type, const juce::String& title = juce::String());
    bool RemoveNodeFromGraph (MixNodeID node_id);
    MixError ConnectPins (const MixPinID& source, const MixPinID& dest);
    bool DisconnectPins (const MixPinID& source, const MixPinID& dest);
    bool HasNode (MixNodeID node_id) const noexcept;
    // 诊断：图内两个模型引脚（任意通道）之间是否已连接（测试/UI 状态查询用）。
    bool ArePinsConnected (const MixPinID& source, const MixPinID& dest) const noexcept;
    // 诊断：输出节点（TrackAudioOut/GroupAudioOut）的路由目标解析结果中是否
    // 包含指定组（P1-5 每节点独立目标校验用；TrackAudioOut 源端虚拟解析无法
    // 用 ArePinsConnected 验证，因为源与目标会解析到同一图节点）。
    bool IsOutputRoutedToGroup (MixNodeID output_node, int group_id) const noexcept;

    // 待消费的设备 MIDI 事件（下一块 ProcessBlock 时经 midiInputNode 进入图）。
    void QueueMidiEvents (const juce::MidiBuffer& midi) noexcept;
    void ClearQueuedMidi() noexcept;

    // 轨道 MIDI 投递（音频线程调度器 / UI 线程预览音符共用）。
    void QueueTrackMidi (int track_id, const juce::MidiBuffer& midi) noexcept;

    // 第 25 轮（堆损坏修复）：音频线程把"本块上下文"写进各轨输出处理器。
    //
    // 为什么必须放在 MixEngine 里做：**写入必须在 _graph_lock 内完成**。
    // 图的增删节点（会销毁处理器）全部持 _graph_lock，所以持锁写入期间对象
    // 不可能被释放。旧实现在 AudioEngine::UpdateTrackBlockContext 里先短锁
    // 拷一份裸指针、**解锁之后**再逐个 SetBlockContext —— 若这中间消息线程
    // 删了轨道/重同步了图，就是往已释放的内存里写 16 字节 = 堆损坏。
    // 顺带：不再需要临时 vector，音频线程少一次堆分配。
    void ApplyBlockContextToCachedProcessors (double block_start_beat, double samples_per_beat,
                                              const std::map<int, TrackOutProcessor*>& cache,
                                              const std::map<int, std::pair<float, float>>* curve_mods = nullptr) noexcept;

    //==============================================================================
    // 状态访问（AudioEngine 注入渲染状态）
    // AudioIn 节点 -> 轨道源渲染状态（无则返回 nullptr）。
    TrackSourceState* GetSourceState (MixNodeID node_id) noexcept;
    const TrackSourceState* GetSourceState (MixNodeID node_id) const noexcept;
    // 第 98 轮：按**轨道 id**取该轨 AudioIn 的源状态。
    // GetSourceState 的键是模型节点 id，两者不是同一个命名空间 ——
    // RebuildPlaybackSnapshot 的发布循环以前直接把 track_id 传进去，
    // pattern 内轨道因此永远收不到新快照。
    TrackSourceState* GetSourceStateForTrack (int track_id) const noexcept;
    // 插件节点通道数（Sync 后有效；输入 < 4 表示不支持侧链）。
    bool GetPluginChannelCounts (MixNodeID node_id, int& num_inputs, int& num_outputs) const noexcept;
    // 插件节点是否支持侧链（总线布局判定；未知/未同步返回 true 以保留引脚）。
    bool PluginSupportsSidechain (MixNodeID node_id) const noexcept;
    // 插件节点处理器（原生编辑器用；非拥有指针）。
    juce::AudioProcessor* GetPluginProcessor (MixNodeID node_id) const noexcept;
    // 第 12 轮：任意节点处理器（含内置 DSP 节点；非拥有指针）。
    juce::AudioProcessor* GetNodeProcessor (MixNodeID node_id) const noexcept;
    // 第 12 轮：内置 DSP 节点参数（物理值）写入（音频线程安全：图锁 + 原子）。
    void SetNodeParam (MixNodeID node_id, int param_index, double physical_value);
    //==========================================================================
    // 第 148 轮（批次 4）：为 kSampler 节点载入采样（**消息线程**调用）。
    // 解码在 _graph_lock **之外**进行（大采样可能要几百毫秒，不能卡音频线程的
    // 取锁），完成后短锁发布给处理器。采样路径由 UI 存进模型节点的
    // plugin.identifier（format "sampler"），本方法只负责"解码 + 发布"。
    // 返回空串 = 成功；非空 = 错误说明。
    //==========================================================================
    juce::String LoadSamplerSample (MixNodeID node_id, const juce::String& path);
    //==========================================================================
    // 第 154 轮：界面波形预览（**消息线程**；节点不存在/还没数据返回 0）。
    // 直接转发给该节点的 UtilityNodeProcessor（采样器 / SF2 各一份）。
    //==========================================================================
    int GetSamplerWaveformPeaks (MixNodeID node_id, float* out, int max_bins) const;
    int GetSf2WaveformPeaks (MixNodeID node_id, float* out, int max_bins) const;
    //==========================================================================
    // 第 156 轮：Bit Invader 波表（**消息线程**）。
    //   SetBitInvaderWave 由界面画波形时调用（节点不存在则静默忽略）；
    //   GetBitInvaderWave 给界面回读（返回点数，0 = 还没有表 → 显示默认锯齿）。
    //   两个都是转发：真正存储与音频线程纪律在 UtilityNodeProcessor 里。
    //==========================================================================
    void SetBitInvaderWave (MixNodeID node_id, const std::vector<float>& table);
    int GetBitInvaderWave (MixNodeID node_id, float* out, int max_points) const;
    //==========================================================================
    // 第 153 轮：为 kSf2 节点载入预置（**消息线程**）。
    //   · 音色库头部只解析一次（按路径缓存在 _sf2_banks）—— 1.8 GB 的库
    //     含 132 个预置，逐轨重复解析头部会让"打开工程"多花几百毫秒；
    //   · 样本数据按 zone 精确区间读取（不整体载入 sdta）。
    // 返回空串 = 成功；非空 = 错误说明（节点保持静音，不崩）。
    //==========================================================================
    juce::String LoadSf2Preset (MixNodeID node_id, const juce::String& path,
                                int bank, int program);
    // 音色库缓存（只在消息线程读写）。
    std::shared_ptr<Sf2Bank> GetSf2Bank (const juce::String& path);
    std::map<juce::String, std::shared_ptr<Sf2Bank>> _sf2_banks;
    // 第 153 轮：预置缓存 —— 同一首曲子里 5 条轨可能都用 Trumpet，
    // 不共享的话每条轨都会把同样的样本再读一遍（内存 ×5、加载时间 ×5）。
    // 预置数据发布后不可变，多条轨共享同一份 shared_ptr 是安全的。
    std::map<juce::String, std::shared_ptr<const Sf2PresetData>> _sf2_presets;
    std::shared_ptr<const Sf2PresetData> GetSf2PresetCached (const juce::String& path,
                                                             int bank, int program);
    //==========================================================================
    // 第 35 轮：旋钮拖动用的**无锁**参数写入。
    //--------------------------------------------------------------------------
    // 为什么需要它：`SetNodeParam` 要拿 `_graph_lock`，而音频线程在**整个图渲染
    // 期间**持着这把锁（MixEngine::ProcessBlock 开头就是 ScopedLock）。于是拖动
    // 旋钮时每个鼠标事件都会阻塞到当前音频块处理完（挂了 Vital 这类插件时是
    // 毫秒级）—— 表现为"旋钮发黏、跟不上手"。
    // 而 UtilityNodeProcessor 的参数**本身就是原子量**（见 MixProcDsp.cpp 的
    // SetParamPhysical），所以只要**能无锁拿到处理器指针**就可以直接写：
    //   · 指针缓存只由消息线程维护（建图/删图时填充与清除），调用方（UI 拖动）
    //     也在消息线程 —— 读缓存不需要加锁；
    //   · 缓存里没有该节点（罕见：刚建好还没来得及同步）时**回退**带锁路径，
    //     保证正确性不依赖缓存完整性。
    void SetNodeParamFast (MixNodeID node_id, int param_index, double physical_value) noexcept;
    // 缓存里的内置 DSP 处理器指针（没有则 nullptr；仅消息线程调用/仅测试断言）。
    UtilityNodeProcessor* GetCachedUtilityProcessor (MixNodeID node_id) const noexcept;
    // 第 12 轮：meter 节点电平数据（UI 读取）。
    bool GetNodeMeterData (MixNodeID node_id, float& peak_l, float& peak_r,
                           float& rms_l, float& rms_r) const noexcept;
    // 第 13 轮：env 触发状态（音符/片段触发用；不存在时创建）。
    // 第 18 轮：返回 shared_ptr——调用方（处理器 / 音频线程快照）持引用后，
    // UI 线程 erase 该条目也不会让状态变成悬垂指针。
    std::shared_ptr<EnvTriggerState> GetEnvTriggerState (int track_id) noexcept;
    // 触发一次指定轨道的 env（同一块内多次触发只算一次：generation 递增即可）。
    // 第 18 轮：改为**非音频线程友好**——音频线程请改用 ScheduleMidiForBlock
    // 中已解析好的 shared_ptr 直接 Trigger（见 AudioEngine::BuildTrackMidiForBlock），
    // 本函数仍会取内部锁（map 查找），只允许 UI 线程调用。
    void TriggerEnv (int track_id, double trigger_beat) noexcept;
    // 注入 env 触发状态所需的播放头/播放状态指针（AudioEngine 每轨同步时调用）。
    void SetEnvStatePointers (int track_id, std::atomic<double>* playhead_beats,
                              std::atomic<bool>* playing) noexcept;    // 遍历所有插件节点（状态捕获用）。
    void ForEachPlugin (const std::function<void (MixNodeID, juce::AudioProcessor*)>& fn) const;
    // 图总延迟（离线导出尾部补偿用）。
    int GetLatencySamples() const noexcept;

    //==========================================================================
    // 第 146 轮（批次 2）：插件延迟补偿（PDC）。
    //
    // 背景：自由路由 + 第三方插件之后，带 1024 采样前瞻的限幅器会让它所在的那条轨
    // 整体晚 23ms（@44.1k），多轨一叠就是"鼓和贝斯不在一个点上"。所有主流 DAW
    // 都靠"给别的轨补上同样的延迟"来对齐 —— 这就是 PDC。
    //
    // 本实现只做**轨道级**补偿（保守但正确）：
    //   · 每条轨的链路延迟 = 该轨子图里从输入到输出所有节点延迟的**最长路径**和
    //     （并行分支取 max，不求和）；
    //   · 组链上的插件对经过它的所有子轨同时生效，因此按组链累计后并入该轨的总延迟；
    //   · 全局目标值 = 所有轨总延迟的最大值；每条轨补 (目标值 − 本轨总延迟)。
    //==========================================================================
    struct LatencyReport
    {
        int project_max = 0;         // 全局对齐目标（采样）
        int tracks = 0;              // 参与统计的轨道数
        int compensated_tracks = 0;  // 实际补了 >0 采样的轨道数
        int max_track_latency = 0;   // 单轨链路延迟的最大值（不含组链）
    };
    // 单个节点的上报延迟（插件节点 = 插件的 getLatencySamples()；内置节点 = 0）。
    // ★ 消息线程调用（要拿图锁）。
    int GetNodeLatency (MixNodeID node_id) const;
    // 某轨链路延迟（采样）：本轨节点 + 下游组链，按最长路径累加。
    // 消息线程调用（要拿图锁）。
    int GetTrackChainLatency (int track_id) const;
    // 重算并应用全部补偿（**消息线程**）：① 图重建后 ② 插件加载/卸载后
    // ③ 用户手动点"重新计算延迟"。音频线程**不**会调用它。
    void RefreshLatencyCompensation();
    // 最近一次重算的结果（无锁读，UI/日志/导出端可用）。
    LatencyReport GetLatencyReport() const noexcept;
    // 给 UI 的一行摘要（例：`PDC 23.2 ms（8 轨，7 轨已补偿）`）。
    // 没有任何延迟时返回"PDC 未启用（无插件延迟）"。
    juce::String GetLatencySummary() const;

    // 诊断
    int GetGraphNodeCount() const noexcept;
    int GetEngineNodeCount() const noexcept { return (int) _engine_nodes.size(); }
    // 诊断（第 19 轮）：某轨道在引擎里的指定类型节点数（定位"处理器不在图里"）。
    int CountEngineNodesOfType (int track_id, MixNodeType type) const noexcept;
    // 诊断：图拓扑文本（节点 + 连接；调试反馈回路用）。
    void DebugDumpGraph (juce::String& out) const;
    // 诊断（第 90 轮）：某轨的引擎节点/连线/MIDI 状态（加载轨 vs 新建轨对比用）。
    void DumpTrackGraphForTest (int track_id) const;
    // 诊断：把最近一块渲染输出拷贝出来（导出异常定位）。
    void DebugCopyLastRender (float* out_l, float* out_r, int max_samples) const;
    bool IsEmpty() const noexcept { return _engine_nodes.empty(); }
    double GetSampleRate() const noexcept { return _sample_rate; }
    int GetBlockSize() const noexcept { return _block_size; }
    // 最近一块实际混音的片段数（TrackSourceProcessor 累计，诊断用）。
    int GetMixedClipCountThisBlock() const noexcept { return _mixed_clip_count_this_block.load(); }
    // 混合计数原子（供 TrackSourceState 注入）。
    std::atomic<int>& GetMixedClipCounter() noexcept { return _mixed_clip_count_this_block; }
    // 第 14 轮：图渲染连续崩溃块数（音频线程维护；正常块清零；UI 轮询诊断）。
    int GetGraphCrashCount() const noexcept { return _graph_crash_count.load (std::memory_order_relaxed); }

    // 第 25 轮（导出过载定位）：上一次 ProcessBlock 里**图渲染完那一刻**的峰值
    // （即叠加进设备缓冲**之前**、_render_buffer 的峰值）。
    // 用途：把"导出 6 倍过载"定位到"图输出本来就 6 倍"还是"叠加环节重复累加"。
    float GetLastGraphOutPeak() const noexcept { return _last_graph_out_peak.load (std::memory_order_relaxed); }

    // 第 64 轮（MCP 单轨电平）：某条轨道**最近一块**的输出峰值（0 = 静音/无该轨）。
    // 数据由该轨的 TrackAudioOut 处理器在音频线程写入（一次原子 store）。
    // ★ 只在消息线程调用（内部读的 map 只在消息线程维护）。
    float GetTrackPeak (int track_id) const noexcept;

    // 第 94 轮（用户第 11 项）：取某轨最近的输出样本（单声道、按时间顺序）。
    // 返回实际拷贝的样本数；轨道不存在 / 尚未建图时返回 0。
    int GetTrackWaveform (int track_id, float* dest, int num_samples) const noexcept;
    //==========================================================================
    // 第 99 轮（用户："波形界面应该能看到所有输出到 master bus 的音频"）：
    // 从该轨的所有图节点沿连线正向 BFS，能到 master bus（master gain / limiter）
    // 才算"在master 上"。组轨（把子轨汇总后再出去）天然被覆盖；没连到 master
    // 的轨（例如单独接到侧链/效果器就停了）返回 false —— 频谱界面据此过滤。
    //==========================================================================
    bool IsTrackReachingMasterBus (int track_id) const;
    // 上一次 ProcessBlock 里渲染缓冲的通道数/样本数（诊断：是否被按块切片多次渲染）。
    int GetLastRenderBufferSamples() const noexcept { return _last_render_samples.load (std::memory_order_relaxed); }
    // 第 14 轮：图渲染累计崩溃块数（进程内只增；诊断/统计用）。
    int GetGraphCrashTotal() const noexcept { return _graph_crash_total.load (std::memory_order_relaxed); }

    // 全局广播标签表（第 4 轮实现发送器/接收器时使用）。
    BroadcastRegistry& GetBroadcastRegistry() noexcept { return _broadcast_registry; }
    const BroadcastRegistry& GetBroadcastRegistry() const noexcept { return _broadcast_registry; }

    // 获取 TrackAudioOut 节点的处理器实例（推子参数控制；非拥有指针）。
    juce::AudioProcessor* GetTrackOutProcessor (MixNodeID node_id) const noexcept;
    // 组的 GroupAudioIn 图节点 ID（P3-8 路由链连接用；未同步返回无效节点）。
    juce::AudioProcessorGraph::NodeID GetGroupInputGraphNode (int group_id) const noexcept;

    // 诊断：广播总线数量（第 4 轮）。
    int GetBroadcastBusCount() const noexcept { return (int) _broadcast_buses.size(); }

private:
    // 引擎侧节点信息：模型节点 ID -> 图节点 + 通道信息。
    struct EngineNodeInfo
    {
        juce::AudioProcessorGraph::NodeID graph_node_id;
        MixNodeType type = MixNodeType::kAudioIn;
        int track_id = 0;          // 0 = 共享 IO 节点
        int num_inputs = 0;        // 音频输入通道数（连接合法性用）
        int num_outputs = 0;       // 音频输出通道数
        std::vector<MixPin> pins;  // 与模型一致的引脚定义（侧链按插件通道调整）
        juce::String broadcast_label;   // 广播标签（sender/receiver；第 4 轮）
        // 输出节点的路由目标组（P1-5）：每个 TrackAudioOut/GroupAudioOut 实例
        // 持有自己的目标 ID 列表（空 = Master）。反序列化时逐节点独立拷贝，
        // 禁止多个实例共享同一份列表（多 Audio Out 节点互不污染）。
        std::vector<int> route_targets;
        // 第 12 轮：引脚几何签名（com/spl 引脚数变化时节点需重建处理器）。
        int pin_signature = 0;
        // 第 16 轮 bug 修复（用户问题 13"导出整段金属摩擦声"的根因之一）：
        // 该输出节点是否是所属图**声明的**输出节点（NodeGraphModel::GetOutputNode）。
        // 旧实现里**每一个** TrackAudioOut/GroupAudioOut 在没有组目标时都会接到
        // Master Limiter——用户工程里每个乐器轨图都有两个 TrackAudioOut
        // （节点 3 与 4，都由 Vital 的输出扇出），于是同一路信号被接进主总线两次，
        // 整轨电平凭空 +6dB。5 轨叠加后主限幅器全程压限 → 刺耳的金属摩擦声。
        bool is_declared_output = false;
        // 是否有音频输入连线（判断"是否是死胡同分支"）。
        bool has_audio_input = false;
    };

    MixError CreateEngineNode (int track_id, const MixNode& model_node);
    // 第 12 轮：内置 DSP 节点引擎节点创建。
    MixError CreateUtilityEngineNode (int track_id, const MixNode& model_node);
    // 第 12 轮：com/spl 引脚几何签名（变化时引擎节点需重建）。
    int ComputePinSignature (const MixNode& model_node) const;
    MixError ConnectPinsLocked (const MixPinID& source, const MixPinID& dest);
    void EraseEngineNode (MixNodeID node_id);
    // 第 53 轮：某插件在**卸载**时崩溃（析构里 AV，已被 SEH 兜住）→
    // 记日志 + 通过 _on_plugin_teardown_crash 上报（上层写设置、下次启动提示用户）。
    void ReportPluginTeardownCrash (const juce::String& plugin_name) noexcept;
    // 从插件实例刷新插件节点的通道数（prepareToPlay 后调用才准确）；
    // 输入通道 < 4 时移除侧链引脚（引擎侧）。
    void RefreshPluginChannelCounts();
    // 解析轨道输出（TrackAudioOut/GroupAudioOut）节点的路由目标：
    // 每个输出节点按自己的 route_targets（P1-5）解析到对应组的 GroupAudioIn
    // 图节点；无目标时为 Master Limiter（P4-10，主总线最后一级）。
    std::vector<juce::AudioProcessorGraph::NodeID> ResolveTrackOutTarget (
        const EngineNodeInfo& out_node) const noexcept;
    // 按图节点 ID 查找模型节点 ID（连接清理用）。
    MixNodeID FindModelNodeByGraphNode (juce::AudioProcessorGraph::NodeID graph_node_id) const noexcept;
    const EngineNodeInfo* GetEngineNode (MixNodeID node_id) const noexcept;
    // 可变访问（广播标签 / 引脚类型更新用；调用方持有 _graph_lock）。
    EngineNodeInfo* GetMutableEngineNode (MixNodeID node_id) noexcept;
    const MixPin* FindPinInNode (const EngineNodeInfo& info, int pin_index) const noexcept;
    // 把模型引脚解析到图节点（TrackAudioOut 输出端 = 设备输出）。
    juce::AudioProcessorGraph::NodeID ResolveGraphNode (const EngineNodeInfo& info,
                                                        bool is_source) const noexcept;
    // 第 12 轮：任意节点处理器（调用方持有 _graph_lock）。
    juce::AudioProcessor* GetNodeProcessorLocked (MixNodeID node_id) const noexcept;

    //==========================================================================
    // 第 146 轮：PDC 内部工具（调用方持有 _graph_lock）。
    //==========================================================================
    // 图的一次性索引（每次重算建一次）：图节点 → 模型节点、图节点 → 下游图节点。
    // 不建索引而是每次递归都扫 _graph->getConnections() 的话，工程加载时
    // "每轨同步都重算一遍"会变成 O(轨 × 节点² × 连线) —— 30 轨就要跑几秒。
    struct LatencyGraphView
    {
        std::map<juce::uint32, MixNodeID> uid_to_model;
        std::map<juce::uint32, std::vector<juce::uint32>> downstream;
    };
    LatencyGraphView BuildLatencyGraphViewLocked() const;
    // 单节点延迟（插件节点上报的值；内置节点一律 0）。
    int GetNodeLatencyLocked (MixNodeID node_id) const noexcept;
    // 从某个图节点出发的**最长路径**延迟和（= 该节点自身 + 下游最大值）。
    //
    // origin_track：本轨 id。只有两类节点允许继续往下走：
    //   · 同轨节点；
    //   · 组（group）节点 —— 组链上的插件对经过它的所有子轨同时生效。
    // 主总线/IO 节点不在 _engine_nodes 里，自然被挡住（它们对所有轨一样延迟，
    // 补偿它们没有意义，而且会跟导出的尾部冲刷互相打架）。
    // 返回值含自身延迟；遇环（异常拓扑）直接截断为 0，绝不递归到爆栈。
    int LongestLatencyFromLocked (const LatencyGraphView& view, juce::uint32 graph_node_uid,
                                  int origin_track, bool follow_groups,
                                  std::map<juce::uint32, int>& memo,
                                  std::set<juce::uint32>& visiting) const;
    // 重算实现（调用方已持锁）。返回本次的报表（供 Refresh 记录/日志）。
    LatencyReport RefreshLatencyCompensationLocked();
    // 最近一次重算的结果（音频线程/UI 无锁读）。
    std::atomic<int> _pdc_project_max { 0 };
    std::atomic<int> _pdc_track_count { 0 };
    std::atomic<int> _pdc_compensated_tracks { 0 };
    std::atomic<int> _pdc_max_track_latency { 0 };
    // 上一次写日志时的两个关键量（只在最大延迟/补偿轨数变化时打日志，避免刷屏）。
    std::atomic<int> _pdc_logged_max { -1 };
    std::atomic<int> _pdc_logged_compensated { -1 };
    std::atomic<int> _pdc_logged_clamped { -1 };

    //==============================================================================
    // 广播（第 4 轮）
    // 注册本轨道模型中的广播发送器标签（冲突返回错误）；创建/复用标签总线。
    void RegisterBroadcastSenders (int track_id, const NodeGraphModel& graph_model,
                                   MixError& first_error);
    // 把本轨道模型中的广播接收器绑定到总线；同时让输出引脚类型跟随源。
    void BindBroadcastReceivers (int track_id, const NodeGraphModel& graph_model);
    // 清理已无任何发送器/接收器引用的广播总线。
    void CleanupBroadcastBuses();
    // 交换全部广播总线双缓冲（ProcessBlock 开头调用；音频线程，图锁内）。
    void SwapBroadcastBuses() noexcept;

    std::unique_ptr<juce::AudioProcessorGraph> _graph;
    juce::CriticalSection _graph_lock;
    // 第 26 轮（导出噪声修复）：离线渲染时每一块之间让出的毫秒数。
    // 插件（Vital）在 setNonRealtime(true) 下，宿主全速灌块它来不及消化，
    // 输出就是 6 倍满幅的垃圾（详见 docs/启动崩溃-堆损坏根因报告.md 的姊妹篇
    // 与 docs/导出噪声-headless复现报告.md）。每块让出 ~1ms（块时长的 ~9%）
    // 即完全修复；实时回调不经过这里，不受影响。
    std::atomic<bool> _non_realtime_flag { false };
    std::atomic<int> _offline_block_yield_ms { 1 };
    std::map<MixNodeID, EngineNodeInfo> _engine_nodes;
    // 第 35 轮：内置 DSP 节点处理器指针缓存（节点 ID -> UtilityNodeProcessor*）。
    // 只在消息线程维护（CreateUtilityEngineNode 填充、EraseEngineNode/ResetAll 清除），
    // 供 SetNodeParamFast 无锁写参数用 —— 与 _engine_nodes 同生命周期、同线程。
    std::map<MixNodeID, UtilityNodeProcessor*> _utility_processors;
    // 已注册待入图的插件实例（Sync 时把所有权转移给图）。
    std::map<MixNodeID, std::unique_ptr<juce::AudioProcessor>> _plugin_instances;
    // 插件参数监听器（第 11 轮）：节点 ID -> 监听器（随节点创建/销毁）。
    std::map<MixNodeID, std::unique_ptr<PluginParamListener>> _plugin_param_listeners;
    std::function<void (MixNodeID, int)> _on_plugin_param_changed;
    // 第 52 轮：插件原生界面的参数手势（begin/end）—— 见 SetOnPluginParamGesture。
    std::function<void (MixNodeID, int, bool)> _on_plugin_param_gesture;
    // 第 53 轮：插件在"卸载"阶段崩溃的上报 —— 见 SetOnPluginTeardownCrash。
    std::function<void (const juce::String&)> _on_plugin_teardown_crash;
    MixNodeID _next_engine_node_id = 1;

    // 轨道源渲染状态：AudioIn 节点 ID -> 状态（引擎所有，AudioEngine 注入指针）。
    std::map<MixNodeID, std::unique_ptr<TrackSourceState>> _source_states;
    // 第 13 轮：env 触发状态：track_id -> 状态。
    // 第 18 轮（崩溃修复）：值类型改为 shared_ptr，且**全部访问都在本锁内**
    // （音频线程只拿 shared_ptr 引用后立刻解锁；见 AudioEngine 的 scheduleMidi 路径）。
    // 旧实现是 std::map<int, EnvTriggerState>，音频线程直接 operator[] 触发
    // （写红黑树），而 UI 线程 RemoveTrack / ResetAll 同时 erase 同一棵树 ——
    // 并发改写容器结构 = 野指针/树损坏，正是用户日志里 schedulemidi 阶段的
    // 访问违例崩溃。
    std::map<int, std::shared_ptr<EnvTriggerState>> _env_trigger_states;
    mutable juce::CriticalSection _env_trigger_lock;
    // 轨道 MIDI 状态：track_id -> 状态（MidiIn 节点创建时建立）。
    std::map<int, std::unique_ptr<TrackMidiState>> _midi_states;
    // 组输入节点：group_id -> 该组图 GroupAudioIn 的模型节点 ID（Sync 时登记）。
    std::map<int, MixNodeID> _group_audio_in_nodes;
    // 宿主播放头（P0-1）：AudioProcessorGraph 在渲染时把它分发给所有插件节点。
    HostPlayHead _playhead;
    // Master Limiter（P4-10）：主总线最后一级；所有无目标组的路由经它进设备输出。
    juce::AudioProcessorGraph::NodeID _master_limiter_id;
    // 第 33 轮：主输出音量节点，**在限幅器之前**（主推子的标准位置）。
    // 所有 Master 路由先经过它、再进限幅器。
    juce::AudioProcessorGraph::NodeID _master_gain_node_id;
public:
    // 第 33 轮：主输出音量（消息线程写原子量；音频线程读）。
    void SetMasterGain (float gain) noexcept;
    float GetMasterGain() const noexcept;

    //==========================================================================
    // 第 51 轮（补齐 DAW 差距 · **监听工具**）：主输出监听段的两个开关。
    //   · **单声道折叠**：L = R = (L+R)/2 —— 检查相位抵消、混音是否"一fold 就塌"；
    //   · **Dim**：整体 −20 dB —— 临时压小监听音量（不动机器音量、不动设置）。
    // 只作用于**实时监听**：导出走 SetNonRealtime(true)，所以成品绝不受影响。
    // 原子量：消息线程写、音频线程读。
    //==========================================================================
    void SetMonitorMono (bool mono) noexcept { _monitor_mono.store (mono, std::memory_order_relaxed); }
    bool IsMonitorMono() const noexcept { return _monitor_mono.load (std::memory_order_relaxed); }
    void SetMonitorDim (bool dim) noexcept { _monitor_dim.store (dim, std::memory_order_relaxed); }
    bool IsMonitorDim() const noexcept { return _monitor_dim.load (std::memory_order_relaxed); }
    // Dim 的增益（公开常量，测试与 UI 提示共用一份）。
    static constexpr float kMonitorDimGain = 0.1f;   // ≈ −20 dB
    // 测试用：绕过"只在实时监听时生效"的门槛，让离线渲染也能验证监听 DSP。
    // 默认 false —— 生产行为不受影响（离线/导出永远不套监听处理）。
    void SetMonitorToolsForTest (bool force) noexcept
    {
        _monitor_force_for_test.store (force, std::memory_order_relaxed);
    }
    // 诊断（第 16 轮）：主限幅器处理器（不带锁读取，仅测试用）。
    MasterLimiterProcessor* GetMasterLimiterProcessor() const noexcept
    {
        if (_graph == nullptr || _master_limiter_id == juce::AudioProcessorGraph::NodeID())
            return nullptr;
        auto* node = _graph->getNodeForId (_master_limiter_id);
        return node != nullptr ? dynamic_cast<MasterLimiterProcessor*> (node->getProcessor())
                               : nullptr;
    }
private:
    // 第 51 轮：监听工具（单声道折叠 / Dim）的开关。
    std::atomic<bool> _monitor_mono { false };
    std::atomic<bool> _monitor_dim { false };
    std::atomic<bool> _monitor_force_for_test { false };
    // 主输出监听处理（实时才生效；见头文件上方说明）。定义在 MixEngine.cpp。
    void ApplyMonitorTools (float* const* out, int num_channels, int num_samples) noexcept;

    // 第 12 轮：probe 探针监听目标（ProbeProcessor 写入，ProcessBlock 叠加输出）。
    ProbeTapState _probe_tap;

    // 广播总线（第 4 轮）：label -> 双缓冲共享状态（sender/receiver 共用）。
    std::map<juce::String, std::unique_ptr<BroadcastBusState>> _broadcast_buses;

    juce::AudioProcessorGraph::NodeID _audio_input_id;
    juce::AudioProcessorGraph::NodeID _audio_output_id;
    juce::AudioProcessorGraph::NodeID _midi_input_id;

    double _sample_rate = 44100.0;
    int _block_size = 512;
    bool _prepared = false;

    // 渲染缓冲（复用，避免回调内反复分配）。
    juce::AudioBuffer<float> _render_buffer;
    // 待消费的设备 MIDI（QueueMidiEvents 写入，ProcessBlock 消费清空）。
    juce::MidiBuffer _render_midi;
    juce::CriticalSection _midi_lock;

    // 本块混音片段计数（诊断；ProcessBlock 开头清零，TrackSourceProcessor 累计）。
    std::atomic<int> _mixed_clip_count_this_block { 0 };

    // 第 14 轮：图渲染崩溃计数（SEH 捕获；consecutive/total，音频线程维护）。
    std::atomic<int> _graph_crash_count { 0 };
    std::atomic<float> _last_graph_out_peak { 0.0f };
    std::atomic<int> _last_render_samples { 0 };
    std::atomic<int> _graph_crash_total { 0 };

    // 第 64 轮：每轨输出峰值的存储槽（轨道 id -> 原子量）。
    // 只在**消息线程**增删（建图/重建时），音频线程通过 TrackOutProcessor 持有的裸指针写。
    // 用 shared_ptr：处理器被销毁后，槽仍然安全存活（不会悬垂）。
    std::map<int, std::shared_ptr<std::atomic<float>>> _track_peak_slots;
    // 第 94 轮：每轨波形抽头（音频线程写，消息线程读）。
    std::map<int, std::shared_ptr<TrackAudioTap>> _track_taps;

    BroadcastRegistry _broadcast_registry;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MixEngine)
};


} // namespace august
