//==============================================================================
// AudioEngine · 离线导出（从 AudioEngine.cpp 拆出）
// 职责：RenderProjectToFile —— 摘下设备回调、按离线块大小重备图、逐块
// （自动化 -> 播放头累加 -> 宿主播放头 -> MIDI 调度 -> 图渲染）
// 渲染到文件，含 NaN/Inf 净化、插件延迟尾部冲刷与块级诊断日志。
// 导出与实时必须走同一套语义，否则"导出听感 != 实时听感"。
//==============================================================================

#include "AudioEngineInternal.h"
#include "AppSettings.h"
#include "Mp3Export.h"

namespace august {

//==============================================================================
// （用户要求）：导出成品的"合法峰值上限"。
// 与主限幅器阈值同源（MixEngine.cpp 的 kThreshold = 10^(-0.1/20) = −0.1 dBFS）：
// 24bit WAV 写入时超过 1.0 会被**硬削顶**，所以留 0.1 dB 余量到满幅之下。
constexpr float kExportLegalPeak = 0.988553094f;

//==============================================================================
void AudioEngine::SetRenderRangeBeats (double start, double end) noexcept
{
    if (! std::isfinite (start) || ! std::isfinite (end) || end <= start || start < 0.0)
    {
        _render_range_start.store (-1.0, std::memory_order_relaxed);
        _render_range_end.store (-1.0, std::memory_order_relaxed);
        return;
    }
    _render_range_start.store (start, std::memory_order_relaxed);
    _render_range_end.store (end, std::memory_order_relaxed);
}

juce::String AudioEngine::RenderProjectToFile (const juce::File& file)
{
    // 上一次导出的统计作废：本次若中途失败，UI 不应拿到旧结果。
    _last_export_stats = ExportStats{};
    // （测评报告 P1：-14 LUFS 标准化"假生效"）：
    // 目标必须在渲染开始时锁进局部量 —— 渲染过程中可能有别的路径（冻结/分轨
    // 辅助）临时把引擎目标换成 0，收尾时再去读引擎就变成"没开标准化"。
    const double loudness_target_requested =
        _export_loudness_target.load (std::memory_order_relaxed);

    const juce::String extension = file.getFileExtension().toLowerCase();

    juce::AudioFormat* format = nullptr;
    static juce::WavAudioFormat wav_format;
    static juce::OggVorbisAudioFormat ogg_format;
    // MP3 由外部 LAME 编码器完成（JUCE 的 LAMEEncoderAudioFormat 先写
    // 临时 WAV，Writer 析构时调用 lame.exe；因此它必须比 writer 活得更久）。
    std::unique_ptr<juce::LAMEEncoderAudioFormat> mp3_format;

    if (extension == ".wav")
        format = &wav_format;
    else if (extension == ".ogg")
        format = &ogg_format;
    else if (extension == ".mp3")
    {
        const auto lame = august::FindLameExecutable();
        if (! lame.existsAsFile())
            return juce::String (u8"未找到 MP3 编码器（LAME）：请把 lame.exe 放到程序目录、"
                                 u8"加入系统 PATH，或在导出时指定它的位置。");
        mp3_format = std::make_unique<juce::LAMEEncoderAudioFormat> (lame);
        format = mp3_format.get();
    }
    else
        return "Unsupported export format: " + extension;

    // 离线渲染期间暂停设备回调与播放，避免与实时处理并发。
    const bool was_playing = _playing.load (std::memory_order_relaxed);
    // 实时渲染标志也要保存/恢复（导出期间强制为 true；结束后若工程
    // 处于停止态必须还原，否则 TrackSourceProcessor 会继续按播放头混音）。
    const bool prev_render_playing = _render_playing.load (std::memory_order_relaxed);
    // 调试开关：置位后跳过"导出开头写模型"（二分用，详见导出循环处的说明）。
    static const bool skip_presetup = std::getenv ("AUGUST_EXPORT_SKIP_PRESETUP") != nullptr;
    if (! skip_presetup)
    {
        _model.SetPlaying (false);
    }
    _device_manager.removeAudioCallback (this);

    // 导出始终渲染整首歌曲（一致性）：临时禁用用户循环区、Song 停止语义
    // 与焦点片段（ Pattern/Segment 模式不参与导出）。
    const bool prev_user_loop = _user_loop_enabled.load (std::memory_order_relaxed);
    const bool prev_stop_at_end = _stop_at_end.load (std::memory_order_relaxed);
    const int prev_focus_clip = _focus_clip_id.load (std::memory_order_relaxed);
    _user_loop_enabled.store (false);
    _stop_at_end.store (false);
    _focus_clip_id.store (0);

    const double current_sample_rate = _sample_rate.load (std::memory_order_relaxed);
    const double sample_rate = current_sample_rate > 0.0 ? current_sample_rate : 44100.0;
    const double bpm = _model.GetBpm();
    // 只导出循环片段时，渲染范围收成 [循环起点, 循环终点)。
    // 冻结/分轨渲染强制整曲（_export_force_full_song），不跟随该设置。
    double export_start_beat = 0.0;
    double total_beats = _loop_length_beats.load (std::memory_order_relaxed);
    if (august::GetExportLoopOnly() && _loop_region_enabled.load (std::memory_order_relaxed)
        && ! _export_force_full_song.load (std::memory_order_relaxed))
    {
        const double ls = _loop_region_start.load (std::memory_order_relaxed);
        const double le = _loop_region_end.load (std::memory_order_relaxed);
        if (le > ls)
        {
            export_start_beat = ls;
            total_beats = le - ls;
            SetPlayheadBeats (ls);
        }
    }
    // （用户 #12）：bounce 范围覆盖导出设置（不写模型）。
    if (HasRenderRange())
    {
        export_start_beat = juce::jmax (0.0, _render_range_start.load (std::memory_order_relaxed));
        total_beats = juce::jmax (0.05, _render_range_end.load (std::memory_order_relaxed)
                                       - export_start_beat);
        SetPlayheadBeats (export_start_beat);
    }
    // （有 BPM 自动化时导出与直接播放不一致）：内容长度必须按速度
    // 自动化积分出的真实秒数来算，不能拿根 BPM 线性乘总拍数 —— 自动化变快会
    // 导出多余静音尾巴，变慢则可能提前进入"尾音"截断判断。
    double export_content_seconds = total_beats / juce::jmax (1.0, bpm) * 60.0;
    {
        const auto& export_tempo_curve = _model.GetTempoCurve();
        const double curve_seconds = export_tempo_curve.SecondsAt (export_start_beat + total_beats)
                                     - export_tempo_curve.SecondsAt (export_start_beat);
        if (std::isfinite (curve_seconds) && curve_seconds > 0.0)
            export_content_seconds = curve_seconds;
    }
    const int64 total_samples = (int64) std::llround (
        juce::jmax (0.0, export_content_seconds) * sample_rate);

    // 冻结轨注入的拍偏移（见 AudioEngine.h 里的成员说明）。
    _frozen_beat_offset.store (export_start_beat);

    // （用户问题 7）：导出前把渲染 BPM 强制对齐工程 BPM。
    // _render_bpm 可能是上一次实时播放期间被 BPM 自动化改写的残值，
    // 若与模型 BPM 不一致：① 宿主播放头（Vital 等依赖 Tempo 的插件）拿到错误 BPM；
    // ② ScheduleMidiForBlock 的 samples_per_beat 与实际渲染速度不符 →
    // 音符被挤在错误的位置触发 = 刺耳的金属摩擦声。
    _render_bpm.store (bpm, std::memory_order_relaxed);
    _root_bpm.store (bpm, std::memory_order_relaxed);
    if (! skip_presetup)
        _model.SetRenderBpm (bpm);
    // 强制下一块重置全部在响音符（导出从 0 开始，不能带上实时播放的残留音符）。
    _last_layout_version_seen = _layout_version.load (std::memory_order_relaxed) ^ 0xffffffffu;

    // P0-3（Bug #14）+ 修复（Bug：导出仍为噪音）：
    // 导出前必须无条件按离线块大小重备图——设备块大小 != kOfflineBlockSize 时
    // （如 128/256/1024/480），graph->processBlock 会把 512 采样视图按设备块切片
    // 多次渲染（TrackSourceProcessor 同一播放头重复混音 16x），导出即为刺耳噪音。
    // 旧代码只在采样率变化时重备，块大小不一致时完全没走离线路径。
    const double prev_sample_rate = _mix_engine.GetSampleRate();
    const int prev_block_size = _mix_engine.GetBlockSize();
    _mix_engine.Prepare (sample_rate, kOfflineBlockSize);
    MixLog::Log ("export: re-prepared mix graph at sample rate "
                 + juce::String (sample_rate) + ", block " + juce::String (kOfflineBlockSize));

    // 导出期间限幅器的强制开关（导出结束在 restore_device 里恢复）。
    // 加入**"导出不限幅"选项**（AppSettings: export.limiterEnabled）。
    // · 打开（默认）：导出期间强制打开主限幅器，保证写盘不超满幅；
    // · 关闭        ：限幅器**真旁通**，导出后在内存里做"整段峰值归一化"
    // （见循环结尾），把成品压到合法上限而不改变动态。
    bool limiter_was_enabled = true;
    // 分轨与冻结渲染用"原始信号"——主限幅器旁通、也不做峰值归一化
    // （否则每条 stem 都被单独压一次，拼回去和整曲对不上）。
    const bool export_raw_mode = _export_raw_mode.load (std::memory_order_relaxed);
    const bool export_use_limiter = GetExportLimiterEnabledSetting() && ! export_raw_mode;

    //==========================================================================
    // 【·导出削顶（"困扰许久的导出噪声"）修复】
    // 症状（实测，真实工程 bluesky.jhost）：导出 peak=2.7990、clipped=1.64%，
    // 而同一条引擎的**离线播放**渲染同工程 peak 完全一致（说明导出路径本身没错），
    // 只是**混音总和超过了满幅** —— 24bit WAV 写盘时把 >1.0 的部分**硬削顶**，
    // 听感就是那声"刺啦"。
    // 为什么以前不明显：主总线总门限（限幅器）**默认关闭**
    // （为的是实时监听不再"轨道间闪避"）。但**渲染成文件之后再也不能减** ——
    // 实时监听削顶还能忍，导出的文件削顶就是损坏的成品。
    // 修法：导出期间**强制打开主限幅器**，保证写盘不超满幅；导出结束恢复用户设置。
    // 实测同一工程：2.7990 / 1.64%  ->  1.0694 / 0.02%。
    //==========================================================================
    if (auto* limiter = _mix_engine.GetMasterLimiterProcessor())
    {
        limiter_was_enabled = limiter->IsLimiterEnabled();
        limiter->SetLimiterEnabled (export_use_limiter);
    }

    // P0-1（Bug #13）导出强制刷新：非实时标记 + 每块写入播放头状态。
    _mix_engine.SetNonRealtime (true);
    _mix_engine.UpdatePlayHead (sample_rate, bpm, 0.0, 0.0,
                                true, false, export_start_beat,
                                export_start_beat + total_beats, 0);

    // 插件延迟（PDC）尾部：主循环结束后继续渲染 latency 个采样，
    // 捕获插件延迟线中的残余数据，避免导出开头/结尾被"吞掉"。
    int max_latency_samples = juce::jmax (0, _mix_engine.GetLatencySamples());
    _mix_engine.ForEachPlugin ([&] (MixNodeID, juce::AudioProcessor* plugin)
    {
        max_latency_samples = juce::jmax (max_latency_samples,
                                          juce::jmax (0, plugin->getLatencySamples()));
    });
    const int64 total_render_samples = total_samples + max_latency_samples;

    //==========================================================================
    // （用户第 7 项）：导出结尾不能"看最后一个片段在哪"，那会把混响/延迟
    // 尾巴直接切掉（听感是被硬切一刀）。
    // 新语义：先按内容长度渲染到 total_render_samples，**然后继续渲染**最多
    // kExportTailBudgetSeconds 秒，逐块看峰值；连续 kExportTailSilenceBlocks 块
    // 都低于 -80dB 就停 —— 也就是"渲染到声音真的消失为止"。
    // 注意：不限幅模式（norm_mode）会把整段攒进内存再归一化，所以那两块缓冲必须
    // 跟着**一起**扩容，否则扩展后的循环会写越界（堆写坏，最难查的一类）。
    //==========================================================================
    constexpr double kExportTailBudgetSeconds = 20.0;
    constexpr float  kExportTailSilence = 1.0e-4f;      // ≈ -80 dBFS
    constexpr int    kExportTailSilenceBlocks = 8;      // 512@48k ≈ 85ms
    const int64 tail_budget_samples = (int64) (sample_rate * kExportTailBudgetSeconds);
    const int64 hard_end_samples = total_render_samples + tail_budget_samples;

    auto restore_device = [&]
    {
        // 恢复用户原来的主限幅器开关（导出只是临时强制打开）。
        if (auto* limiter = _mix_engine.GetMasterLimiterProcessor())
            limiter->SetLimiterEnabled (limiter_was_enabled);
        _device_manager.addAudioCallback (this);
        // 把实时渲染标志也恢复（导出期间置为 true，导出结束后必须还原，
        // 否则导出完"停止"状态下 TrackSourceProcessor 会继续按播放头混音）。
        _render_playing.store (prev_render_playing, std::memory_order_relaxed);
        _playback_finished.store (false, std::memory_order_relaxed);
        if (was_playing)
            _model.SetPlaying (true);
    };

    if (total_samples <= 0)
    {
        restore_device();
        return "Nothing to render (project is empty)";
    }

    std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
    if (stream == nullptr)
    {
        restore_device();
        return "Failed to create output file: " + file.getFullPathName();
    }

    // MP3 编码器只接受 16-bit（LAME 质量索引 0..23 与 OGG 的 0..10 不同）。
    const int export_bits = extension == ".mp3" ? 16 : august::GetExportBitsPerSample();
    const int quality_index = extension == ".mp3" ? august::GetExportMp3Quality()
                                                   : august::GetExportOggQuality();
    auto writer = format->createWriterFor (stream,
                                           juce::AudioFormatWriterOptions{}
                                               .withSampleRate (sample_rate)
                                               .withNumChannels (2)
                                               .withBitsPerSample (export_bits)
                                               .withQualityOptionIndex (quality_index));
    if (writer == nullptr)
    {
        restore_device();
        return "Failed to create audio writer for: " + file.getFullPathName();
    }

    juce::String render_error;

    // 以"播放中"语义调度（回调已暂停，无并发）。
    _render_playing.store (true, std::memory_order_relaxed);

    juce::AudioBuffer<float> block_buffer (2, kOfflineBlockSize);
    float* output_channels[2] = { block_buffer.getWritePointer (0),
                                  block_buffer.getWritePointer (1) };

    // （导出不限幅）：在内存里累积**原始混音总和**，循环结束后统一做
    // "整段峰值归一化"再写盘。限幅模式不需要这块内存（仍是边渲边写，零额外占用）。
    // 内存上限保护：超过约 800MB 或分配失败则退回限幅模式（宁可保稳，不要 OOM）。
    std::vector<float> norm_left, norm_right;
    bool norm_mode = ! export_use_limiter && ! export_raw_mode;
    if (norm_mode)
    {
        constexpr int64 kMaxNormSamples = 200LL * 1024 * 1024;   // 单声道样本数上限
        if (total_render_samples <= 0 || total_render_samples > kMaxNormSamples)
        {
            norm_mode = false;
        }
        else
        {
            try
            {
                // 为"尾音延长"留出空间（否则扩展后的循环写越界）。
                norm_left.resize ((size_t) hard_end_samples);
                norm_right.resize ((size_t) hard_end_samples);
            }
            catch (...)
            {
                norm_mode = false;
            }
        }
        if (! norm_mode)
        {
            MixLog::Log ("export: no-limiter requested but buffer too large / alloc failed - "
                         "falling back to master limiter for this export");
            if (auto* limiter = _mix_engine.GetMasterLimiterProcessor())
                limiter->SetLimiterEnabled (true);
        }
    }

    // 【·导出刺耳噪声修复】播放头必须**逐块累加**，不能"用绝对采样位置
    // 除以当前 BPM 反算"。
    // 已经识别出这个问题类别，但实现仍留了一半：block_start/end_beat 依旧
    // 由 `pos / samples_per_beat_now` 反算，而 samples_per_beat_now 用的是**本块**
    // 的 BPM。只要 BPM 被自动化改过一次（ApplyAutomationForBlock 会写 _render_bpm），
    // 反算就会把**此前已经渲染的全部时长**按新 BPM 重新换算 → 播放头瞬间跳到别处
    // → 音符被挤在错误的位置触发 = 整段刺耳的金属摩擦声。实时路径不会有这个问题：
    // AdvancePlayhead 是"当前位置 += 本块采样数 × 本块拍/采样"（累加，不反算）。
    // 这里改成与实时路径同一套语义（累加 + 先应用自动化再取 BPM），只去掉循环回绕
    // （导出始终渲染整首，不受常驻循环区影响——那由 _user_loop_enabled /
    // _loop_region_* 只在 AdvancePlayhead 里生效来保证）。
    double export_beat = 0.0;
    _diag_midi_events_total.store (0, std::memory_order_relaxed);
    _diag_expected_sound_midi_events_total.store (0, std::memory_order_relaxed);
    int64 blocks_rendered = 0;
    // 整段统计（导出后写日志 + 交给 UI 显示）。
    double stat_sum = 0.0;
    double stat_sq = 0.0;
    float stat_peak = 0.0f;
    int64 stat_clipped = 0;
    int64 stat_samples = 0;
    int stat_sanitized = 0;
    int tail_silent_blocks = 0;
    // 不限幅模式攒进内存的样本数（含尾音），写盘/归一化按它来。
    int64 norm_used = 0;
    // 内容区长度的结束拍。越过它之后的"尾音区"只允许已有声音衰减，
    // 不能继续调度后面的 MIDI 音符（否则渲染循环片段时，循环结束后仍在工程里的
    // 其它片段会被一路录进尾音，文件被拖到很晚才静音）。
    const double content_end_beat = export_start_beat + total_beats;
    for (int64 pos = 0; pos < hard_end_samples; pos += kOfflineBlockSize)
    {
        const int num_block_samples = (int) juce::jmin<int64> (kOfflineBlockSize,
                                                               hard_end_samples - pos);
        const double block_start_beat = export_beat;

        // 【导出循环步骤开关（调试设施，默认全开）】
        // 为了定位"导出过载 6 倍满幅"（见 docs/导出噪声-headless复现报告.md）
        // 加的环境变量开关：置位后跳过对应步骤再导出，用二分法排除嫌疑步骤。
        // 已排除：自动化 / 宿主播放头 / 块上下文 / 播放头 store / 前置写模型 ——
        // 全部置位后依旧过载，说明根因不在这几步。留着供后续继续二分。
        static const bool skip_auto = std::getenv ("AUGUST_EXPORT_SKIP_AUTOMATION") != nullptr;
        static const bool skip_host = std::getenv ("AUGUST_EXPORT_SKIP_HOSTPLAYHEAD") != nullptr;
        static const bool skip_ctx = std::getenv ("AUGUST_EXPORT_SKIP_BLOCKCTX") != nullptr;
        static const bool skip_playhead = std::getenv ("AUGUST_EXPORT_SKIP_PLAYHEAD") != nullptr;

        // 离线播放头 + 音符调度（尾部区域无新音符，只冲刷延迟线）。
        if (! skip_playhead)
            _playhead_beats.store (block_start_beat);
        // 音频片段源 / 包络 / 冻结轨都读“本块开头拍位”，
        // 与实时回调、导出共用同一个原子量，不能再用实时路径里已经推进到块尾的值。
        _block_start_beat.store (block_start_beat, std::memory_order_relaxed);
        // 自动化曲线（P2-6）：导出同样应用（BPM/推子/插件参数）。
        // 先应用自动化，再取 BPM —— 与实时回调的顺序完全一致
        // （实时：ApplyAutomationForBlock -> AdvancePlayhead 读 _render_bpm）。
        if (! skip_auto)
            ApplyAutomationForBlock (block_start_beat);
        // 块末拍 = 按速度地图分段积分（与实时 AdvancePlayhead 同一份
        // 算法）。旧写法用"本块 BPM × 块长"线性外推，遇到时间轴上的速度标记就会
        // 从标记处开始整体偏移 —— 导出的音频比实时听到的越来越早/越来越晚。
        const double block_end_beat = AdvanceBeatBySamples (block_start_beat,
                                                           num_block_samples, sample_rate);
        // （BPM 自动化下实时播放与导出不一致）：宿主播放头必须在自动化
        // 求值之后更新（与实时同序），否则按 BPM 同步的插件拿到上一块的 BPM。
        if (! skip_playhead)
            _playhead_beats.store (block_end_beat, std::memory_order_relaxed);
        if (! skip_host)
            UpdateHostPlayHead (block_start_beat);
        // wsola 缓冲已在快照期按整条 BPM 曲线映射，导出时不再逐段
        // 重建快照（与实时播放同一份映射缓冲，逐块一致且不卡音频线程）。

        if (block_start_beat < content_end_beat - 1.0e-9)
            ScheduleMidiForBlock (block_start_beat, block_end_beat, num_block_samples, true);
        // 音符表情块上下文（与实时回调同路径，导出听感与实时一致）。
        if (! skip_ctx)
            UpdateTrackBlockContext (block_start_beat, block_end_beat, num_block_samples);
        export_beat = block_end_beat;

        // 【·导出噪声根因修复】清零统一走【循环外快照指针】，不再用
        // block_buffer.clear()（对象方法）。
        // 现象（headless 复现，两次独立运行 WAV 逐 bit 相同 = 确定性）：对象方法
        // clear() 之后，用快照指针 output_channels[] 读回的是"上一块 add 后的
        // 内容"（guard page 只读保护 5ms 内无任何写入、值却已存在 = clear() 根本
        // 没有写到这块内存）。同一 exe 里，只要在 clear 与 ProcessBlock 之间调用
        // 过一次 getWritePointer()（读对象指针字段），噪声即消失 —— 观测本身
        // 改变行为，与"加日志就干净"同类，但当前 ABI 全量一致，是真实的
        // 观测者效应；极简整数侦测（零分配）显示指针全程未分叉，"clear() 为何
        // 失效"的最后一层机制未闭环（怀疑 Debug CRT 堆的 store 转发/别名行为，
        // 详见 docs/-看门狗与导出噪声报告.md）。
        // 修复不依赖那层机制：清零、NaN 净化、块统计、写盘全部统一走同一组
        // 快照指针 output_channels[] —— "清零的内存 = add 的目标 = 统计的内存
        // = 写盘的内存"四点合一，无论对象内部状态如何都正确。
        juce::FloatVectorOperations::fill (output_channels[0], 0.0f, num_block_samples);
        juce::FloatVectorOperations::fill (output_channels[1], 0.0f, num_block_samples);
        // 【·导出过载定位】清空后立刻测量：验证"清空"与"ProcessBlock 看到的
        // 缓冲"是不是同一块内存（若这里非 0 或地址不一致，问题就在缓冲本身）。
        static const bool diag_overload = std::getenv ("AUGUST_DIAG_OVERLOAD") != nullptr;
        if (diag_overload)
            MixLog::Log ("export pre-clear blk " + juce::String (blocks_rendered)
                         + " size=" + juce::String (block_buffer.getNumSamples())
                         + " mag=" + juce::String (block_buffer.getMagnitude (0, 0, num_block_samples), 6)
                         + " ptrA=" + juce::String::toHexString ((juce::int64) (intptr_t) output_channels[0])
                         + " ptrB=" + juce::String::toHexString ((juce::int64) (intptr_t) block_buffer.getWritePointer (0)));
        _mix_engine.ProcessBlock (nullptr, 0, output_channels, 2, num_block_samples);

        // 冻结轨（图内已被置空）的音频在这里叠加进主输出。
        // 与实时回调同一条路径语义：位置由播放头换算，导出/试听听到的是同一段音频。
        RenderFrozenTracks (output_channels, 2, num_block_samples);

        // P0-3（Bug #14）NaN/Inf 净化：写入文件前检查导出块是否有效浮点。
        // （MasterLimiter 已做实时净化；此处为最后的防御与诊断。）
        // 与清零统一走快照指针（见循环顶部注释）。
        bool block_non_finite = false;
        for (int c = 0; c < 2; ++c)
        {
            for (int s = 0; s < num_block_samples; ++s)
            {
                if (! std::isfinite (output_channels[c][s]))
                {
                    output_channels[c][s] = 0.0f;
                    block_non_finite = true;
                }
            }
        }
        if (block_non_finite)
            MixLog::Log ("export: sanitized NaN/Inf at sample " + juce::String (pos));

        // 【·导出刺耳噪声诊断】块级统计（两个通道一起算），
        // 既累积成全曲汇总（给日志与 UI），也每 64 块（约 0.7 秒）打一行。
        // 目的：把"刺耳噪声"归因到可验证的数字上，而不是继续猜。
        // 峰值恒为 1.0 + 满幅占比极高  -> 主限幅器输入端已严重过载（电平问题）；
        // DC 逐块单调增长              -> 有信号只叠加不释放（音符缺 NoteOff / 声部堆积）；
        // MIDI 事件数随块数线性增长    -> 音符被重复触发（调度问题）。
        // 与清零统一走快照指针。
        ++blocks_rendered;
        float blk_peak = 0.0f;
        double blk_sum = 0.0;
        double blk_sq = 0.0;
        int blk_clipped = 0;
        for (int c = 0; c < 2; ++c)
        {
            const float* ch_data = output_channels[c];
            for (int s = 0; s < num_block_samples; ++s)
            {
                const float v = ch_data[s];
                blk_peak = juce::jmax (blk_peak, std::fabs (v));
                blk_sum += (double) v;
                blk_sq += (double) v * (double) v;
                if (std::fabs (v) >= 0.9999f)
                    ++blk_clipped;
            }
        }
        stat_peak = juce::jmax (stat_peak, blk_peak);
        stat_sum += blk_sum;
        stat_sq += blk_sq;
        stat_clipped += blk_clipped;
        stat_samples += (int64) num_block_samples * 2;
        if (block_non_finite)
            stat_sanitized += 1;

        static const bool diag_every = std::getenv ("AUGUST_DIAG_EVERY") != nullptr;
        if (diag_every || blocks_rendered % 64 == 0 || pos == 0)
        {
            const double blk_rms = std::sqrt (blk_sq / juce::jmax (1, num_block_samples * 2));
            // 【·决定性诊断】把**主限幅器的输入/输出/增益**也打出来。
            // 目的：判断过载发生在限幅器的**上游**（插件输出本来就 6 倍）还是
            // **下游/旁路**（限幅器看不到 6 倍，说明信号根本没经过它）。
            // blk_peak ≈ 6 且 limiter_in ≈ 6   -> 上游过载（插件/声部叠加）
            // blk_peak ≈ 6 且 limiter_in ≈ 0.3 -> **信号绕过限幅器**（图接线/输出级问题）
            const auto lim = TestGetLimiterDiag();
            MixLog::Log ("export blk " + juce::String (blocks_rendered)
                         + " pos=" + juce::String (pos)
                         + " beat=" + juce::String (block_start_beat, 4)
                         + " peak=" + juce::String (blk_peak, 4)
                         + " rms=" + juce::String (blk_rms, 4)
                         + " dc=" + juce::String (blk_sum / juce::jmax (1, num_block_samples * 2), 4)
                         + " clipped=" + juce::String (blk_clipped)
                         + " lim_in=" + juce::String (lim.last_in_peak, 4)
                         + " lim_out=" + juce::String (lim.last_out_peak, 4)
                         + " lim_gain=" + juce::String (lim.last_gain_env, 4)
                         + " lim_win=" + juce::String (lim.last_window_peak, 4)
                         + " graph_out=" + juce::String (_mix_engine.GetLastGraphOutPeak(), 4)
                         + " rb_samples=" + juce::String (_mix_engine.GetLastRenderBufferSamples())
                         + " midi_total="
                         + juce::String (_diag_midi_events_total.load (std::memory_order_relaxed)));
        }

        // 写盘同样走快照指针（writeFromFloatArrays），与清零/统计同一条
        // 数据路径 —— 排除"对象 channels 与快照指针分叉"时写盘读到旧内存的可能。
        // 不限幅模式先攒进内存（循环后统一归一化再写盘）。
        if (norm_mode)
        {
            float* dl = norm_left.data() + (size_t) pos;
            float* dr = norm_right.data() + (size_t) pos;
            for (int s = 0; s < num_block_samples; ++s)
            {
                dl[s] = output_channels[0][s];
                dr[s] = output_channels[1][s];
            }
            norm_used = pos + num_block_samples;
        }
        else if (! writer->writeFromFloatArrays (output_channels, 2, num_block_samples))
        {
            render_error = "Failed while writing audio data (disk full?)";
            break;
        }

        // （用户第 7 项）：越过"内容结尾"之后，用峰值判断尾巴是否真的结束。
        // 连续 kExportTailSilenceBlocks 块低于阈值才停 —— 单个静音块可能只是
        // 混响/延迟的一个"零交叉"，提前截断会听到咔哒声。
        if (pos + num_block_samples >= total_render_samples)
        {
            if (blk_peak < kExportTailSilence)
            {
                if (++tail_silent_blocks >= kExportTailSilenceBlocks)
                    break;
            }
            else
            {
                tail_silent_blocks = 0;
            }
        }
    }

    //==========================================================================
    // （导出不限幅）：整段峰值归一化 + 写盘。
    // 策略（用户要求）：找出整段里**最高的越界位置**，算出一个缩小倍率把最高点恰好
    // 压到合法上限，然后**整段乘同一个倍率** —— 各时刻的相对关系完全保持，听感上
    // 只是整体略小一点，不像限幅器那样"这一下压、那一下松"改变动态质感。
    // 峰值没越界时增益 = 1.0（不做任何放大/压小）。
    //==========================================================================
    // norm_left 容量是 hard_end_samples（含尾音预算），实际只用了
    // norm_used 个样本；旧条件拿容量去比 total_render_samples 永远不相等，
    // 导致关闭限幅器导出时整段没有写盘（文件近似空）。
    if (norm_mode && render_error.isEmpty() && norm_used > 0
        && norm_used <= (int64) norm_left.size())
    {
        float raw_peak = 0.0f;
        for (int64 i = 0; i < norm_used; ++i)
        {
            raw_peak = juce::jmax (raw_peak, std::fabs (norm_left[(size_t) i]));
            raw_peak = juce::jmax (raw_peak, std::fabs (norm_right[(size_t) i]));
        }
        const float gain = (raw_peak > kExportLegalPeak) ? (kExportLegalPeak / raw_peak) : 1.0f;
        if (gain != 1.0f)
        {
            const int n = (int) norm_used;
            juce::FloatVectorOperations::multiply (norm_left.data(), gain, n);
            juce::FloatVectorOperations::multiply (norm_right.data(), gain, n);
        }

        // 统计改以"写进文件的样本"为准（重算：峰值/RMS/直流/削顶）。
        stat_peak = 0.0f;
        stat_sum = 0.0;
        stat_sq = 0.0;
        stat_clipped = 0;
        stat_samples = norm_used * 2;
        for (int64 i = 0; i < norm_used; ++i)
        {
            const double vl = (double) norm_left[(size_t) i];
            const double vr = (double) norm_right[(size_t) i];
            stat_peak = juce::jmax (stat_peak, (float) juce::jmax (std::fabs (vl), std::fabs (vr)));
            stat_sum += vl + vr;
            stat_sq += vl * vl + vr * vr;
            if (std::fabs (vl) >= 0.9999f) ++stat_clipped;
            if (std::fabs (vr) >= 0.9999f) ++stat_clipped;
        }

        // 逐块写盘。
        for (int64 p = 0; p < norm_used; p += kOfflineBlockSize)
        {
            const int n = (int) juce::jmin<int64> (kOfflineBlockSize, norm_used - p);
            const float* ch[2] = { norm_left.data() + (size_t) p, norm_right.data() + (size_t) p };
            if (! writer->writeFromFloatArrays (ch, 2, n))
            {
                render_error = "Failed while writing audio data (disk full?)";
                break;
            }
        }

        MixLog::Log ("export: no-limiter peak-normalized raw_peak=" + juce::String (raw_peak, 6)
                     + " gain=" + juce::String (gain, 6)
                     + " -> peak=" + juce::String (stat_peak, 6)
                     + " clipped_pct=" + juce::String (
                           stat_samples > 0 ? 100.0 * (double) stat_clipped / (double) stat_samples : 0.0, 3));
    }

    _render_playing.store (prev_render_playing, std::memory_order_relaxed);
    _playhead_beats.store (0.0);
    _block_start_beat.store (0.0, std::memory_order_relaxed);

    // 【·导出诊断】汇总：全曲统计 + MIDI 事件总数 + 主限幅器末次状态。
    // 事件数远大于"工程内音符数 × 2"即说明音符被重复触发（调度 bug）；
    // 限幅器 last_in_peak 远大于 1 而 last_gain_env 已压到很小，
    // 则说明"噪声"其实是限幅器在满负荷工作——真正的问题在过载的上游。
    _last_export_stats.valid = true;
    // 时长按**实际写出的样本数**（含尾音/补零）算，不再只报内容拍长。
    _last_export_stats.seconds = stat_samples > 0
                                     ? (double) (stat_samples / 2) / juce::jmax (1.0, sample_rate)
                                     : (double) total_samples / juce::jmax (1.0, sample_rate);
    _last_export_stats.peak = stat_peak;
    _last_export_stats.rms = stat_samples > 0 ? std::sqrt (stat_sq / (double) stat_samples) : 0.0;
    _last_export_stats.dc_offset = stat_samples > 0 ? stat_sum / (double) stat_samples : 0.0;
    _last_export_stats.clipped_percent = stat_samples > 0
                                            ? 100.0 * (double) stat_clipped / (double) stat_samples
                                            : 0.0;
    _last_export_stats.total_samples = stat_samples;
    _last_export_stats.midi_events = (int64) _diag_midi_events_total.load (std::memory_order_relaxed);
    _last_export_stats.sanitized_samples = stat_sanitized;

    {
        const auto lim_diag = TestGetLimiterDiag();
        juce::String limiter_msg = juce::String ("export: master limiter ");
        if (export_use_limiter || ! norm_mode)
            limiter_msg += juce::String ("FORCED ON during export (was ")
                           + (limiter_was_enabled ? "on" : "off")
                           + ") - prevents hard clipping of the rendered file";
        else
            limiter_msg += juce::String ("BYPASSED (no-limiter export) - whole-file peak "
                                         "normalization applied instead");
        MixLog::Log (limiter_msg);
    MixLog::Log ("export summary: blocks=" + juce::String (blocks_rendered)
                     + " seconds=" + juce::String (_last_export_stats.seconds, 3)
                     + " peak=" + juce::String (stat_peak, 4)
                     + " rms=" + juce::String (_last_export_stats.rms, 4)
                     + " dc=" + juce::String (_last_export_stats.dc_offset, 4)
                     + " clipped_pct=" + juce::String (_last_export_stats.clipped_percent, 2)
                     + " midi_events=" + juce::String (_last_export_stats.midi_events)
                     + " sanitized_blocks=" + juce::String (stat_sanitized)
                     + " limiter_last_in_peak=" + juce::String (lim_diag.last_in_peak, 4)
                     + " limiter_last_window_peak=" + juce::String (lim_diag.last_window_peak, 4)
                     + " limiter_last_out_peak=" + juce::String (lim_diag.last_out_peak, 4)
                     + " limiter_last_gain=" + juce::String (lim_diag.last_gain_env, 4));
        if (ExportStatsLookBroken (_last_export_stats))
            MixLog::Log ("export summary: SUSPECT OVERLOAD / SILENCE - see numbers above");
    }

    // 恢复实时渲染状态（P0-1：导出结束取消非实时标记）。
    _mix_engine.SetNonRealtime (false);
    _mix_engine.Prepare (prev_sample_rate, prev_block_size);

    _user_loop_enabled.store (prev_user_loop);
    _stop_at_end.store (prev_stop_at_end);
    _focus_clip_id.store (prev_focus_clip);
    _frozen_beat_offset.store (0.0);

    writer->flush();
    writer.reset();
    // LAME 是在 Writer 析构时真正跑子进程编码的；它失败时不会抛错，
    // 输出文件只会是 0 字节 —— 这里必须把失败显式报出来。
    if (extension == ".mp3" && render_error.isEmpty()
        && (! file.existsAsFile() || file.getSize() <= 0))
        render_error = juce::String (u8"MP3 编码失败：LAME 编码器没有生成有效文件，"
                                     u8"请确认 lame.exe 可以正常运行。");

    //==========================================================================
    // 写出后回读一遍，给用户"能交付"的客观指标。
    // · 未开标准化：只测量（LUFS / 真峰值 / LRA）填进 ExportStats；
    // · 开了标准化（SetExportLoudnessTarget）：按目标做线性增益并重写文件，
    // 实际结果由 NormalizeExportedFileToLufs 回填（真峰值优先于响度）。
    //==========================================================================
    if (render_error.isEmpty() && file.existsAsFile()
        && (std::abs (loudness_target_requested) > 1.0e-6
            || _render_solo_track_id.load (std::memory_order_relaxed) == 0))
    {
        const double loudness_target = loudness_target_requested;
        const bool want_norm = std::abs (loudness_target) > 1.0e-6;
        if (want_norm && extension == ".wav")
        {
            const auto norm_error = NormalizeExportedFileToLufs (file, loudness_target, -1.0);
            if (norm_error.isNotEmpty())
            {
                MixLog::Log ("export: loudness normalize skipped - " + norm_error);
                _last_export_stats.loudness = MeasureLoudnessOfFile (file, _format_manager);
            }
        }
        else
        {
            if (want_norm)
                MixLog::Log ("export: loudness normalize not applied to " + extension);
            _last_export_stats.loudness = MeasureLoudnessOfFile (file, _format_manager);
        }

        const auto& l = _last_export_stats.loudness;
        if (l.valid)
            MixLog::Log ("export loudness: integrated=" + juce::String (l.integrated_lufs, 2)
                         + " LUFS, true peak=" + juce::String (l.true_peak_dbtp, 2)
                         + " dBTP, LRA=" + juce::String (l.lra, 2) + " LU");
    }

    restore_device();
    AppLog::Log ("render export: " + file.getFullPathName()
                 + (render_error.isNotEmpty() ? " ERROR: " + render_error : " OK"));
    return render_error;
}

//==============================================================================
// 导出结果"看起来坏了"的判据（给 UI 决定要不要弹警告）。
// 三条互相独立的坏味道，任一条成立就值得提醒用户：
// ① 削顶比例 > 1%     —— 输出被压成方波，听感就是"刺耳噪声"（本次症状）；
// ② |直流| > 0.02     —— 音乐信号不该有这种偏移，常见于声部只叠加不释放；
// ③ 峰值 < -60dBFS    —— 整段基本是静音，多半是音符没送到插件或图被打死。
// 阈值刻意宽松（宁可少报），因为这是给用户看的提示，不是断言。
bool AudioEngine::ExportStatsLookBroken (const ExportStats& stats) noexcept
{
    if (! stats.valid)
        return false;
    if (stats.clipped_percent > 1.0)
        return true;
    if (std::fabs (stats.dc_offset) > 0.02)
        return true;
    constexpr float kSilencePeak = 0.001f;   // -60dBFS
    if (stats.peak < kSilencePeak)
        return true;
    return false;
}

// （测评报告 6.3）：母带红线提示 —— 样本没削顶不代表母带安全。
// 与"严重问题"判定分开：这是提示级红线（弹窗用警告标题并给出建议），
// 不改变导出本身的行为。
bool AudioEngine::ExportStatsHasMasterRedline (const ExportStats& stats) noexcept
{
    if (! stats.valid || ! stats.loudness.valid)
        return false;
    return stats.loudness.true_peak_dbtp > -0.1;
}

//==============================================================================
// 分轨导出（Stems）。
// 实现要点（不改模型、不留撤销记录）：
// · 复用 RenderProjectToFile 的完整离线渲染骨架（自动化/MIDI/插件延迟尾部/
// 冻结轨注入都走同一条路径），每导一轨只是**临时关掉其他轨的输出静音门**；
// · 主总线处理（限幅器）只出现在 00_Master.wav；单轨 stem 用 raw 模式
// （限幅器旁通、不做峰值归一化），否则每条 stem 被单独压一次，拼回去对不上；
// · 冻结轨在图内本来就是静音，它的声音来自 RenderFrozenTracks，
// 由 _render_solo_track_id 控制"这次只算哪一轨"。
//==============================================================================
namespace {

// 分轨文件名用的轨道名属性（Internal.h 里没有这个名字）。
const juce::Identifier kPropTrackNameStem { "name" };

// 文件名清洗：去掉 Windows 非法字符，保证同一目录里不重名。
juce::String SanitizeStemName (const juce::String& raw)
{
    juce::String out;
    for (auto c : raw)
    {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?'
            || c == '"' || c == '<' || c == '>' || c == '|' || c < 32)
            continue;
        out += juce::String::charToString (c);
    }
    out = out.trim();
    return out.isEmpty() ? juce::String ("Track") : out;
}

} // namespace

juce::String AudioEngine::RenderStemsToFolder (
    const juce::File& folder,
    std::function<void (int done, int total, const juce::String& label)> progress,
    juce::StringArray* out_files)
{
    if (! folder.isDirectory() && ! folder.createDirectory().wasOk())
        return juce::String (u8"无法创建导出文件夹：") + folder.getFullPathName();

    struct StemItem
    {
        int track_id = 0;
        juce::String label;
    };

    std::vector<StemItem> items;
    for (const auto& track : _model.GetTracksTree())
    {
        // pattern 轨道是容器（本身不出声），它的成员各自是一条独立轨道。
        if ((TrackType) (int) track.getProperty (kPropTrackType) == TrackType::kPattern)
            continue;
        StemItem item;
        item.track_id = (int) track.getProperty (kPropTrackId);
        item.label = SanitizeStemName (track.getProperty (kPropTrackNameStem).toString());
        if (item.track_id > 0)
            items.push_back (std::move (item));
    }

    if (items.empty())
        return juce::String (u8"工程里没有可导出的轨道。");

    // ---- 保存所有输出节点的静音门（导出后原样恢复） ----
    struct GateSave
    {
        int track_id = 0;
        TrackOutProcessor* proc = nullptr;
        float gain = 1.0f;
    };
    std::vector<GateSave> gates;

    const auto collect_gates = [this, &gates] (int track_id)
    {
        const auto* graph = _model.GetTrackGraph (track_id);
        if (graph == nullptr)
            return;
        for (const auto& entry : graph->GetNodes())
        {
            const auto type = entry.second.type;
            if (type != MixNodeType::kTrackAudioOut && type != MixNodeType::kGroupAudioOut)
                continue;
            if (auto* proc = dynamic_cast<TrackOutProcessor*> (
                    _mix_engine.GetTrackOutProcessor (entry.first)))
            {
                GateSave save;
                save.track_id = track_id;
                save.proc = proc;
                save.gain = proc->GetGain();
                gates.push_back (save);
            }
        }
    };

    for (const auto& item : items)
        collect_gates (item.track_id);

    // 该轨"打开"时输出门应该是多少：
    // · 有推子节点 → 门只管静音（1.0），音量在推子上；
    // · 没有推子   → 音量就写在输出上，用模型音量（不跟随静音状态：
    // 用户要的是"每轨都有内容"，静音的轨也照样导出声）。
    const auto open_gain_for = [this] (int track_id, float fallback)
    {
        const auto* graph = _model.GetTrackGraph (track_id);
        if (graph != nullptr && graph->FindFaderNode() != kInvalidNodeID)
            return 1.0f;
        const auto track = _model.GetTrackAnywhere (track_id);
        if (track.isValid())
            return (float) juce::jlimit (0.0, 1.0,
                                         (double) track.getProperty (kPropTrackVolume, 0.8));
        return fallback;
    };

    const auto apply_gates = [this, &gates, &open_gain_for] (int solo_track_id, bool master)
    {
        for (auto& gate : gates)
        {
            if (master)
            {
                gate.proc->SetGain (gate.gain);
                continue;
            }
            if (gate.track_id == solo_track_id)
            {
                // 冻结轨的图内输出必须保持关死（声音来自 RenderFrozenTracks，
                // 打开输出门会让插件空转/残音混进 stem）。
                gate.proc->SetGain (IsTrackFrozenModel (gate.track_id)
                                        ? 0.0f
                                        : open_gain_for (gate.track_id, gate.gain));
            }
            else
                gate.proc->SetGain (0.0f);
        }
    };

    // ---- 保存/覆盖导出相关开关（结束时恢复） ----
    const bool prev_raw = _export_raw_mode.exchange (true);
    const bool prev_full = _export_force_full_song.exchange (true);
    const double prev_target = _export_loudness_target.exchange (0.0);
    auto* limiter = _mix_engine.GetMasterLimiterProcessor();
    const bool prev_limiter = limiter != nullptr ? limiter->IsLimiterEnabled() : false;
    if (limiter != nullptr)
        limiter->SetLimiterEnabled (false);

    const int total = (int) items.size() + 1;
    juce::String first_error;
    juce::StringArray written;
    // 主总线的统计（含 LUFS/真峰值）在全部 stem 导完后会被最后一轨覆盖，
    // 所以这里先留一份，结束时放回 _last_export_stats 供结果对话框显示。
    ExportStats master_stats;

    // ---- 00_Master.wav：整曲 + 主总线处理 ----
    {
        const auto master_file = folder.getChildFile ("00_Master.wav");
        apply_gates (0, true);
        _render_solo_track_id.store (0);
        _export_raw_mode.store (false);      // 主总线处理照常
        const auto error = RenderProjectToFile (master_file);
        master_stats = _last_export_stats;
        _export_raw_mode.store (true);
        if (error.isNotEmpty())
        {
            if (first_error.isEmpty())
                first_error = error;
        }
        else
        {
            written.add (master_file.getFullPathName());
            if (out_files != nullptr)
                out_files->add (master_file.getFullPathName());
        }
        if (progress)
            progress (1, total, juce::String (u8"主总线 00_Master.wav"));
    }

    // ---- NN_轨道名.wav ----
    int index = 0;
    for (const auto& item : items)
    {
        ++index;
        apply_gates (item.track_id, false);
        _render_solo_track_id.store (item.track_id);

        const juce::String prefix = juce::String (index).paddedLeft ('0', 2);
        auto file = folder.getChildFile (prefix + "_" + item.label + ".wav");
        // 重名（例如两条轨道同名）→ 加后缀 `_2`、`_3`…
        int suffix = 2;
        while (file.existsAsFile())
        {
            const juce::String base = prefix + "_" + item.label + "_" + juce::String (suffix);
            auto candidate = folder.getChildFile (base + ".wav");
            if (! candidate.existsAsFile())
            {
                file = candidate;
                break;
            }
            ++suffix;
        }

        const auto error = RenderProjectToFile (file);
        if (error.isNotEmpty())
        {
            if (first_error.isEmpty())
                first_error = error;
        }
        else
        {
            written.add (file.getFullPathName());
            if (out_files != nullptr)
                out_files->add (file.getFullPathName());
        }

        if (progress)
            progress (index + 1, total, item.label);
    }

    // ---- 恢复运行期状态 ----
    _render_solo_track_id.store (0);
    apply_gates (0, true);
    if (limiter != nullptr)
        limiter->SetLimiterEnabled (prev_limiter);
    _export_raw_mode.store (prev_raw);
    _export_force_full_song.store (prev_full);
    _export_loudness_target.store (prev_target);

    _last_export_stats = master_stats;

    MixLog::Log ("stems: wrote " + juce::String (written.size()) + "/" + juce::String (total)
                 + " files to " + folder.getFullPathName()
                 + (first_error.isNotEmpty() ? " (first error: " + first_error + ")" : juce::String()));

    return first_error;
}

//==============================================================================
// 响度标准化（只做线性增益）。
// 为什么坚持"只乘一个常数"：用户要的是"把成品推到流媒体平台的目标响度"，
// 不是再压一道限幅。增益不改变动态关系；唯一约束是写盘不能过 0 dBFS，
// 所以真峰值会顶到 tp_ceiling 时以真峰值为准，并如实报告实际响度。
//==============================================================================
juce::String AudioEngine::NormalizeExportedFileToLufs (const juce::File& file,
                                                       double target_lufs, double tp_ceiling)
{
    const auto extension = file.getFileExtension().toLowerCase();
    if (extension != ".wav")
        return juce::String (u8"响度标准化目前只支持 WAV（本次是 ") + extension
               + juce::String (u8"）；OGG/MP3 重新编码会二次损伤，请先导出 WAV。");

    if (! file.existsAsFile())
        return juce::String (u8"文件不存在：") + file.getFullPathName();

    const auto measured = MeasureLoudnessOfFile (file, _format_manager);
    _last_export_stats.loudness = measured;
    if (! measured.valid)
        return juce::String (u8"无法测量该文件的响度（文件为空或不可读）。");

    double out_lufs = measured.integrated_lufs;
    double out_tp = measured.true_peak_dbtp;
    const double gain = GainToReachLoudness (measured, target_lufs, tp_ceiling, out_lufs, out_tp);

    if (std::abs (gain - 1.0) < 1.0e-4)
    {
        _last_export_stats.loudness_normalized = true;
        _last_export_stats.loudness_gain_db = 0.0;
        MixLog::Log ("loudness: already at target (" + juce::String (measured.integrated_lufs, 2)
                     + " LUFS) - no rewrite needed");
        return {};
    }

    std::unique_ptr<juce::AudioFormatReader> reader (_format_manager.createReaderFor (file));
    if (reader == nullptr)
        return juce::String (u8"无法重新打开导出文件：") + file.getFullPathName();

    const int num_channels = juce::jlimit (1, 2, (int) reader->numChannels);
    const double sample_rate = reader->sampleRate;
    const int bits = reader->bitsPerSample > 0 ? (int) reader->bitsPerSample
                                               : august::GetExportBitsPerSample();

    const auto temp = file.getSiblingFile (file.getFileNameWithoutExtension()
                                           + "_loudness_tmp.wav");
    temp.deleteFile();

    std::unique_ptr<juce::OutputStream> stream (temp.createOutputStream());
    if (stream == nullptr)
        return juce::String (u8"无法写入临时文件：") + temp.getFullPathName();

    juce::WavAudioFormat wav_format;
    auto writer = wav_format.createWriterFor (stream,
                                              juce::AudioFormatWriterOptions{}
                                                  .withSampleRate (sample_rate)
                                                  .withNumChannels (num_channels)
                                                  .withBitsPerSample (bits));
    if (writer == nullptr)
    {
        temp.deleteFile();
        return juce::String (u8"无法创建临时 WAV 写入器。");
    }

    constexpr int kChunk = 16384;
    juce::AudioBuffer<float> buffer (num_channels, kChunk);

    bool ok = true;
    int64 remaining = reader->lengthInSamples;
    int64 position = 0;
    while (remaining > 0)
    {
        const int n = (int) juce::jmin<int64> (kChunk, remaining);
        buffer.clear();
        if (! reader->read (&buffer, 0, n, position, true, true))
        {
            ok = false;
            break;
        }
        buffer.applyGain ((float) gain);
        if (! writer->writeFromAudioSampleBuffer (buffer, 0, n))
        {
            ok = false;
            break;
        }
        position += n;
        remaining -= n;
    }

    writer->flush();
    writer.reset();
    reader.reset();

    if (! ok)
    {
        temp.deleteFile();
        return juce::String (u8"响度标准化重写失败（磁盘空间？）。");
    }

    // 用临时文件替换原文件（先删后改名的窗口内失败就保留临时文件并报告）。
    if (! file.deleteFile())
    {
        temp.deleteFile();
        return juce::String (u8"无法覆盖原文件（可能被其它程序占用）：") + file.getFullPathName();
    }
    if (! temp.moveFileTo (file))
        return juce::String (u8"无法写回目标文件，标准化结果在：") + temp.getFullPathName();

    // 结果按"测量值 + 线性增益"回填（不需要再测一遍；增益是严格的）。
    _last_export_stats.loudness.integrated_lufs = out_lufs;
    _last_export_stats.loudness.true_peak_dbtp = out_tp;
    _last_export_stats.loudness.lra = measured.lra;
    _last_export_stats.loudness.valid = true;
    // 峰值/RMS/直流也按实际施加的增益同步，界面显示的就是写进文件的数值。
    const float gain_f = (float) gain;
    _last_export_stats.peak *= gain_f;
    _last_export_stats.rms *= gain_f;
    _last_export_stats.dc_offset *= gain_f;
    _last_export_stats.loudness_normalized = true;
    _last_export_stats.loudness_gain_db =
        juce::Decibels::gainToDecibels (gain_f, -120.0f);

    MixLog::Log ("loudness: normalized " + juce::String (measured.integrated_lufs, 2)
                 + " -> " + juce::String (out_lufs, 2) + " LUFS, true peak "
                 + juce::String (out_tp, 2) + " dBTP, gain "
                 + juce::String (juce::Decibels::gainToDecibels (gain), 2) + " dB");
    return {};
}


} // namespace august
