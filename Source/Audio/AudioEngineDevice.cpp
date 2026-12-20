//==============================================================================
// AudioEngine · 音频设备与健康自愈（第 23 轮从 AudioEngine.cpp 拆出）
//
// 职责：默认设备选择与重开（InitializeDevice / ShouldFollowSystemDefault /
//       ReopenDefaultDevice / changeListenerCallback）、设备回调
//       （audioDeviceAboutToStart/Stopped/Error / audioDeviceIOCallbackWithContext）、
//       音频路径看门狗与自愈（PollAudioHealth / RecoverAudioPath，含指数退避）、
//       主输出波形捕获（CaptureWaveform / GetMasterWaveform）。
//       注意：设备回调里有 SEH 防护，改动务必保留。
//==============================================================================

#include "AudioEngineInternal.h"

namespace august {

//==============================================================================
void AudioEngine::InitializeDevice()
{
    ReopenDefaultDevice();
}

bool AudioEngine::ShouldFollowSystemDefault()
{
    // 仅比较当前设备类型下的默认设备名（WASAPI/DirectSound 各自的
    // "default" 项都不同，跨类型比较会永远返回 true 导致循环重开）。
    auto* current = _device_manager.getCurrentAudioDevice();
    auto* current_type = _device_manager.getCurrentDeviceTypeObject();
    if (current == nullptr || current_type == nullptr)
        return false;

    const auto default_devices = current_type->getDeviceNames (false);
    if (default_devices.isEmpty())
        return false;

    // 列表首项为系统默认设备；与当前打开的设备名不同则需跟随。
    return _last_device_name != default_devices.getReference (0);
}

void AudioEngine::ReopenDefaultDevice()
{
    if (_reopening_device)
        return;

    _reopening_device = true;
    ++_device_reopen_count;

    const auto& devices = _device_manager.getAvailableDeviceTypes();
    if (devices.isEmpty())
    {
        _last_device_error = "No audio device types available";
        _device_open = false;
        // 第 22 轮：重开失败也要"武装看门狗"，否则再没人重试（永久静默）。
        // 不会造成风暴：PollAudioHealth 的间隔是指数退避的（上限 30 秒）。
        _last_device_stop_ms = juce::Time::getMillisecondCounter();
        _reopening_device = false;
        return;
    }

    // 第 28 轮：打开 2 个**输入**通道（录音 / 输入监听 / 图里的"音频输入"节点要用）。
    // 设备不支持输入时 JUCE 会返回错误信息，此时自动回退成"只输出"（不影响播放）。
    //
    // 为什么现在才补：这段（以及下面的 MIDI 输入/节拍器接线）原本属于第 26 轮，
    // 但那一轮被限流打断，补丁没落地 —— 表现就是"顶栏的节拍器开关点了没反应"
    // （`RenderMetronome` 从来没被调用过）。
    auto result = _device_manager.initialiseWithDefaultDevices (2, 2);
    if (result.isNotEmpty())
    {
        AppLog::Log ("audio device: input channels unavailable (" + result
                     + "), falling back to output-only");
        result = _device_manager.initialiseWithDefaultDevices (0, 2);
    }
    if (auto* opened = _device_manager.getCurrentAudioDevice())
        _device_input_channels.store (opened->getActiveInputChannels().countNumberOfSetBits(),
                                      std::memory_order_relaxed);
    if (result.isNotEmpty())
    {
        _last_device_error = result;
        _device_open = false;
        _last_device_stop_ms = juce::Time::getMillisecondCounter();   // 同上：留给看门狗重试
    }
    else
    {
        _last_device_error.clear();
        _device_open = true;
        _last_device_stop_ms = 0;   // 成功：清掉停机标记（双保险，aboutToStart 也会清）
    }

    // 记录当前输出设备名，供 changeListenerCallback 判断是否真正变化。
    if (auto* current = _device_manager.getCurrentAudioDevice())
        _last_device_name = current->getName();
    else
        _last_device_name.clear();

    AppLog::Log ("audio device open: " + _last_device_name
                 + (result.isNotEmpty() ? " (error: " + result + ")" : juce::String()));

    _reopening_device = false;
}

void AudioEngine::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    // AudioDeviceManager 的 sendChangeMessage() 是异步投递：
    // initialiseWithDefaultDevices 内部会再次触发 change 消息。
    // 用时间防抖 + 设备名对比双重保护，避免"重开 -> 触发 change -> 再重开"循环。
    if (source != &_device_manager)
        return;

    const auto now = juce::Time::getMillisecondCounter();
    if (now - _last_device_change_reopen < kMinReopenIntervalMs)
        return;

    juce::MessageManager::callAsync ([this]
    {
        const auto now = juce::Time::getMillisecondCounter();
        if (now - _last_device_change_reopen < kMinReopenIntervalMs)
            return;

        if (! ShouldFollowSystemDefault())
            return;

        _last_device_change_reopen = now;
        ReopenDefaultDevice();
    });
}

void AudioEngine::SetPlaying(bool playing) noexcept
{
    // 两个标志必须同时可见（第 15 轮）：音频线程分别读它们决定"是否推进播放头"
    // 与"是否调度音符"，先后写入会产生一个块级的"在推进但不发声/在发声但不推进"。
    _render_playing.store (playing, std::memory_order_relaxed);
    _playing.store (playing, std::memory_order_relaxed);
    _model.SetPlaying (playing);

    // 第 28 轮：开始播放时让节拍器**重新对齐拍点** —— 这样第一拍立刻响 click，
    // 而不是干等到下一个整数拍（否则用户会觉得"开了节拍器但第一拍没声音"）。
    if (playing)
    {
        _metronome_reset_requested.store (true, std::memory_order_relaxed);
        // 第 83 轮：把变拍自动化的原子量初始化成**当前工程拍号**。
        // 否则上一次播放遗留的（比如 7/8）会在下一次播放开始时被
        // SyncModelFromEngine 回写，用户看到拍号莫名其妙自己变了。
        _render_time_sig_num.store (_model.GetTimeSigNum(), std::memory_order_relaxed);
        _render_time_sig_den.store (_model.GetTimeSigDen(), std::memory_order_relaxed);
    }

    // 停止 = 退出焦点模式（Pattern/Segment 只影响本次播放）。
    if (! playing)
    {
        _focus_clip_id.store (0, std::memory_order_relaxed);
        _user_loop_enabled.store (false, std::memory_order_relaxed);
        _stop_at_end.store (false, std::memory_order_relaxed);
    }
}


//==============================================================================
void AudioEngine::audioDeviceAboutToStart(juce::AudioIODevice* device)
{
    const double new_sample_rate = device != nullptr ? device->getCurrentSampleRate() : 44100.0;
    _sample_rate.store (new_sample_rate > 0.0 ? new_sample_rate : 44100.0,
                        std::memory_order_relaxed);
    _device_open = true;
    // 第 22 轮（重开风暴修复）：设备真的起来了 → 清掉"设备已停"标记。
    // audioDeviceStopped 在"主动重开"路径上也会被调用（拆旧设备），旧实现让它
    // 武装了看门狗：500ms 后 PollAudioHealth 判 device_stopped 又恢复一次 →
    // 无限重开风暴。这里在新设备启动成功时统一清零，双保险。
    _last_device_stop_ms = 0;

    // 第 28 轮：设备（重）开后恢复输入通道数（自愈路径会重建设备，
    // 不恢复的话"输入通道数"会一直是 0），并让节拍器重新对齐拍点
    // （设备重建后块边界变了，不重对齐会漏一拍）。
    _device_input_channels.store (
        device != nullptr ? device->getActiveInputChannels().countNumberOfSetBits() : 0,
        std::memory_order_relaxed);
    _metronome_reset_requested.store (true, std::memory_order_relaxed);

    // 全局混音图按设备参数准备（采样率变化自动重建）。
    _mix_engine.Prepare (_sample_rate.load (std::memory_order_relaxed),
                         device != nullptr ? device->getDefaultBufferSize() : 512);

    // 第 71 轮：文件试听要和设备采样率对齐（不一致时在 Render 里线性插值）。
    _file_preview.Prepare (_sample_rate.load (std::memory_order_relaxed),
                           device != nullptr ? device->getDefaultBufferSize() : 512);
}

void AudioEngine::audioDeviceStopped()
{
    // 第 20 轮（用户问题 6）：设备在"重操作"期间被系统停掉（WASAPI 共享模式在
    // 一次长回调/超时后会直接停止回调）时，旧实现只是 Release() 图，没人再管——
    // 界面还在、播放头还停在那里，用户听到的就是"突然全哑了"。
    // 这里记下时刻，由消息线程 PollAudioHealth 决定是否重开（音频/设备线程
    // 不能自己重建设备）。
    _mix_engine.Release();

    // 第 71 轮：设备停了就别再"播放中"（否则重开设备会从旧位置继续响）。
    _file_preview.ReleaseResources();

    // 第 22 轮（重开风暴修复）：**我们主动重开设备时，JUCE 也会回调到这里**
    // （setAudioDeviceSetup 先拆掉旧设备）。旧实现无条件把 _last_device_stop_ms
    // 写成当前时刻，于是 500ms 后 PollAudioHealth 又判定"设备被系统停掉"→ 再恢复
    // → 再重开……自我维持的无限循环（用户日志 recovery #1..#52、期间持续卡顿）。
    // 自己引起的停机不算故障：不武装看门狗，只记录。
    if (_reopening_device)
    {
        AppLog::Log ("audio device stopped (deliberate reopen, watchdog not armed)");
        return;
    }

    _last_device_stop_ms = juce::Time::getMillisecondCounter();
    AppLog::Log ("audio device stopped (callback halted)");
}

void AudioEngine::PollAudioHealth()
{
    const auto now_ms = juce::Time::getMillisecondCounter();

    // ---- ① 回调看门狗：设备打开着，却在播放时长时间没有回调 ----
    // 阈值 300ms：正常块大小下回调间隔是个位数毫秒，300ms 无回调只可能是停了。
    const auto last_callback = _last_callback_ms.load (std::memory_order_relaxed);
    const bool callback_stalled = _device_open && _playing.load (std::memory_order_relaxed)
                                  && last_callback != 0
                                  && (now_ms - last_callback) > 300;
    // 设备刚被系统停掉（500ms 宽限期，避免设备切换时误判）。
    // 第 22 轮：**不再要求 _device_open** —— 重开失败时 _device_open 会是 false，
    // 把它当前提条件的话"设备打不开"就再没人重试（音频永久静默）。
    // 启动阶段不会误伤：那时 _last_device_stop_ms == 0，判定不成立。
    const bool device_stopped = _last_device_stop_ms != 0
                                && (now_ms - _last_device_stop_ms) > 500;

    // 第 22 轮：音频路径健康（最近 300ms 内有回调）→ 连续自愈计数清零，
    // 下一次真出故障时重新从最小间隔开始退避。
    if (_device_open && last_callback != 0 && (now_ms - last_callback) < 300)
        _consecutive_recoveries.store (0, std::memory_order_relaxed);

    // ---- ② 静音看门狗：播放头持续前进 + 输出持续静音 + 确实有音符该响 ----
    const int silent_streak = _silent_block_streak.load (std::memory_order_relaxed);
    const bool silent_too_long = _playing.load (std::memory_order_relaxed)
                                 && silent_streak >= kSilentBlocksBeforeRecovery;

    if (! callback_stalled && ! device_stopped && ! silent_too_long)
        return;

    // 自愈节流 + 退避（第 22 轮起为指数退避）：两次恢复之间至少间隔一段时间，
    // 且**连续恢复**时间隔翻倍（上限 30 秒）。
    //
    // 旧实现只有固定 1500ms：一旦出现"恢复动作本身又把看门狗武装起来"的环路
    // （重开设备必然触发 audioDeviceStopped 拆旧设备 —— 见 audioDeviceStopped），
    // 就会以 1.5 秒一轮无限重开设备 + 重建整图，用户听到的就是持续卡顿/断音，
    // 日志里表现为 recovery #1..#52。指数退避保证即使再出现同类误判，
    // 也不会形成风暴。恢复本身要重建图，过于频繁反而制造卡顿。
    const int consecutive = juce::jlimit (0, 5, _consecutive_recoveries.load (std::memory_order_relaxed));
    const juce::uint32 backoff_ms = (juce::uint32) juce::jlimit<int> (
        kMinRecoveryIntervalMs, kMaxRecoveryBackoffMs,
        kMinRecoveryIntervalMs * (1 << consecutive));
    const auto last_recovery = _last_recovery_ms.load (std::memory_order_relaxed);
    if (last_recovery != 0 && (now_ms - last_recovery) < backoff_ms)
        return;
    _last_recovery_ms.store (now_ms, std::memory_order_relaxed);
    _consecutive_recoveries.store (consecutive + 1, std::memory_order_relaxed);

    juce::String reason;
    if (callback_stalled)
        reason = "audio callback stalled for " + juce::String (now_ms - last_callback) + " ms";
    else if (device_stopped)
        reason = "audio device stopped by system";
    else
        reason = "silent output for " + juce::String (silent_streak) + " blocks while playing";

    RecoverAudioPath (reason);
}

void AudioEngine::RecoverAudioPath (const juce::String& reason)
{
    // 只允许在消息线程调用（MainComponent 的定时器 / 测试主线程）。
    // 恢复顺序刻意是"先修图、再修设备"：
    //   ① 复位音频线程侧的残留状态（在响音符、调度器、限幅器/包络状态）——
    //      插件崩溃后这些状态可能是坏的，不清理会立刻再次静音；
    //   ② 从模型重建整张混音图（等价于"重新加载一次所有轨道的信号链"）；
    //   ③ 设备没在跑就重开（重开会触发 audioDeviceAboutToStart -> 图重新 prepare）。
    ++_audio_path_recoveries;
    _last_recovery_reason = reason;
    AppLog::Log ("audio path recovery #" + juce::String (_audio_path_recoveries.load())
                 + ": " + reason);

    _silent_block_streak.store (0, std::memory_order_relaxed);
    _callback_crash_blocks.store (0, std::memory_order_relaxed);

    // ① 清空"在响音符"表：崩溃后这张表可能与插件实际状态不一致，
    //    不清就会出现"所有音符都被认为在响，于是再也不发 NoteOn"的持续静音。
    //
    // 【第 22 轮·schedulemidi 崩溃修复】这两张表**音频线程也在改**：
    //   · `_active_clip_notes[track_id]`（BuildTrackMidiForBlock，持 _snapshot_lock）；
    //   · `_audition_active_notes[note_id]`（ScheduleAuditionMidi，持 _snapshot_lock）。
    // 消息线程这里原来**完全没上锁**就 clear()：std::map 的并发 clear/insert
    // 必然踩坏内部指针 —— 用户日志里的
    // `audio callback crashed in phase 'schedulemidi', code=0xc0000005`。
    // 更糟的是重开风暴让本函数每 1.5 秒被调用一次 = 每秒一次踩踏机会。
    // 因此这里必须与音频线程持**同一把锁**（锁内只做两次 clear，不调用任何会
    // 反向上锁的函数）。
    {
        const juce::CriticalSection::ScopedLockType notes_lock (_snapshot_lock);
        _active_clip_notes.clear();
        _active_one_shot_pitches.clear();
        _audition_active_notes.clear();
    }

    // ② 重建整张混音图（消息线程；内部会重新装载/重连所有节点）。
    _synced_pattern_track_ids.clear();
    const auto tracks = _model.GetTracksTree();
    if (tracks.isValid())
    {
        std::set<int> visited;
        for (const auto& track : tracks)
        {
            const int track_id = (int) track.getProperty (kPropTrackId);
            SyncTrackToMixGraphRecursive (track_id, visited);
        }
    }
    SyncAllPatternTrackGraphs();
    RebuildPlaybackSnapshot();

    // ③ 设备没在跑（或刚被系统停掉）就重开。
    const auto now_ms = juce::Time::getMillisecondCounter();
    const bool forced = _forced_recovery.exchange (false, std::memory_order_relaxed);
    const bool device_needs_reopen = forced || ! _device_open
                                     || (_last_device_stop_ms != 0
                                         && (now_ms - _last_device_stop_ms) < 5000)
                                     || _last_callback_ms.load (std::memory_order_relaxed) == 0;
    if (device_needs_reopen)
    {
        _last_device_stop_ms = 0;
        ReopenDefaultDevice();
    }

    _last_callback_ms.store (juce::Time::getMillisecondCounter(), std::memory_order_relaxed);
}

void AudioEngine::TestForceAudioPathRecovery()
{
    _last_recovery_ms.store (0, std::memory_order_relaxed);
    _forced_recovery.store (true, std::memory_order_relaxed);
    RecoverAudioPath ("forced by test");
}

void AudioEngine::audioDeviceError(const juce::String& errorMessage)
{
    _last_device_error = errorMessage;
    _device_open = false;
}

// SEH 防护（第 14 轮）：音频回调整体 __try 的过滤器——记录崩溃阶段/代码/地址，
// 返回 EXECUTE_HANDLER 让处理器把本块静音。GetExceptionInformation 只能在
// __except 过滤器表达式内调用，故在此处取值（过滤期内栈帧仍有效）。
static int LogAudioCallbackCrash (const char* phase_name, unsigned int code, void* info_ptr) noexcept
{
    juce::String message ("audio callback crashed in phase '");
    message << juce::String (phase_name != nullptr ? phase_name : "unknown")
            << "', code=0x" << juce::String::toHexString (code);
    if (info_ptr != nullptr)
    {
        const auto* info = static_cast<EXCEPTION_POINTERS*> (info_ptr);
        if (info->ExceptionRecord != nullptr)
            message << ", fault_addr=0x"
                    << juce::String::toHexString (
                        (juce::int64) (unsigned long long) info->ExceptionRecord->ExceptionAddress);
    }
    AppLog::Log (message);
    return EXCEPTION_EXECUTE_HANDLER;
}

void AudioEngine::audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                                   int numInputChannels,
                                                   float* const* outputChannelData,
                                                   int numOutputChannels,
                                                   int numSamples,
                                                   const juce::AudioIODeviceCallbackContext& context)
{
    ignoreUnused (context);

    // 第 14 轮：整个音频回调 SEH 防护（插件/第三方代码可能在任何阶段崩溃；
    // graph processBlock 内部另有防护，此处兜底 + 记录崩溃位置/地址）。
    // 注意：本函数内不得有带析构的自动对象（__try 约束）；阶段标记用 POD。
    enum class Phase { kClear, kAutomation, kAdvance, kHostPlayHead, kMidiInput, kAudition,
                       kScheduleMidi, kGraphRender, kAuditionAudio, kFilePreview, kFrozenTracks,
                       kPeak, kMetronome, kWaveform };
    static const char* const kPhaseNames[] = { "clear", "automation", "advance", "hostplayhead",
                                               "midiinput", "audition", "schedulemidi", "graph",
                                               "auditionaudio", "filepreview", "frozentracks",
                                               "peak", "metronome",
                                               "waveform" };
    Phase phase = Phase::kClear;

    __try
    {
        ClearOutput (outputChannelData, numOutputChannels, numSamples);

        const double block_start_beat = _playhead_beats.load (std::memory_order_relaxed);
        // 自动化曲线（第 9 轮 P2-6）：先按当前拍求值（BPM 自动化影响本块推进速度）。
        phase = Phase::kAutomation;
        ApplyAutomationForBlock (block_start_beat);
        phase = Phase::kAdvance;
        // 第 28 轮：预备拍（录音前空数）期间**冻结播放头**，只响 click
        // （否则"数拍"会把音乐一起往前推）。这段原本属于第 26 轮，被打断漏掉了。
        const bool counting_in = _count_in_beats_left.load (std::memory_order_relaxed) > 0;
        if (_playing.load (std::memory_order_relaxed) && ! counting_in)
            AdvancePlayhead (numSamples);
        const double block_end_beat = _playhead_beats.load (std::memory_order_relaxed);

        // 第 28 轮：系统 MIDI 输入 -> 选中的乐器轨（音频线程只读环形缓冲，
        // 投递动作与片段音符同一套 QueueTrackMidi）。
        // 第 34 轮：同一趟里顺带做录制采集（armed 轨 + 录音开启 + 走带运行时）。
        // 传 block_start_beat 是为了给采集到的音符打"本块起点拍位置"的时间戳。
        phase = Phase::kMidiInput;
        DrainMidiInputToTrack (numSamples, block_start_beat);

        // 第 54 轮（用户要求"音频录制"）：同一趟里采集**音频输入**。
        // 与 MIDI 采集共用门控与"停止后落片段"链路；这里只是把原始输入样本
        // 写进预分配缓冲（音频线程只写 + 原子游标，不分配不加锁）。
        RecordAudioInput (inputChannelData, numInputChannels, numSamples, block_start_beat);

        // 宿主播放头（P0-1）：每块渲染前写入 BPM/PPQ/循环区，插件经 ProcessContext 读取。
        phase = Phase::kHostPlayHead;
        UpdateHostPlayHead (block_start_beat);

        // 试听（第 4 轮）：试听 MIDI 音符在全局图渲染前投递。
        phase = Phase::kAudition;
        ScheduleAuditionMidi (numSamples);

        // 片段音符调度（播放/停止均投递：停止时发送 NoteOff 结束长鸣音符）。
        phase = Phase::kScheduleMidi;
        ScheduleMidiForBlock (block_start_beat, block_end_beat, numSamples);

        // 第 16 轮：音符表情（力度/声像）块上下文——必须在图渲染前写入，
        // TrackAudioOut 在 processBlock 内读取它决定本块生效的音符表情增益。
        UpdateTrackBlockContext (block_start_beat, block_end_beat, numSamples);

        // 全局混音图：渲染并叠加到主输出（播放/停止均渲染，保证图输出不断流）。
        phase = Phase::kGraphRender;
        _mix_engine.ProcessBlock (inputChannelData, numInputChannels,
                                  outputChannelData, numOutputChannels, numSamples);
        _last_mixed_clip_count.store (_mix_engine.GetMixedClipCountThisBlock());

        // 试听音频内容（音频片段/pattern 内容）叠加到主输出（图渲染后）。
        phase = Phase::kAuditionAudio;
        RenderAuditionAudio (outputChannelData, numOutputChannels, numSamples);

        // 第 71 轮：文件浏览器的试听（点音频文件即播）也叠加在这里。
        // 它自带锁与原子状态，只读内存缓冲、不碰模型/走带。
        phase = Phase::kFilePreview;
        _file_preview.Render (outputChannelData, numOutputChannels, numSamples);

        // 第 126 轮：鼓机格子试听（点格子时听一下转化源）。
        RenderDrumPreview (outputChannelData, numOutputChannels, numSamples);

        // 第 146 轮（冻结轨）：图内已静音，冻结 WAV 在这里按播放头叠加到主输出。
        // 与导出路径同一份实现（RenderFrozenTracks），听感与导出一致。
        phase = Phase::kFrozenTracks;
        RenderFrozenTracks (outputChannelData, numOutputChannels, numSamples);

        // 第 33 轮：主输出音量**不再**在这里乘 —— 已改为图内的 MasterGain 节点，
        // 且放在主限幅器**之前**（见 AudioEngine.h 的说明）。在这里乘会作用在
        // 限幅器之后，等于"先被压扁再整体调小"，轨道间的牵连（听感侧链）依旧。

        // 始终记录混音峰值供诊断（停止后应迅速回落，用于验证音符已结束）。
        phase = Phase::kPeak;
        float peak = 0.0f;
        for (int c = 0; c < numOutputChannels; ++c)
        {
            if (outputChannelData[c] == nullptr)
                continue;
            for (int s = 0; s < numSamples; ++s)
                peak = juce::jmax (peak, std::fabs (outputChannelData[c][s]));
        }
        _last_mix_peak.store (peak);

        // 第 110 轮（用户："让我可以选择触发氛围灯看的响度看的频段"）：
        // 在主输出上跑两条一阶低通，把信号拆成 低 / 中 / 高 三路 RMS。
        // 比 FFT 便宜得多（每采样 2 次乘加），音频线程无分配、无锁、不碰模型；
        // 更多频段/精确频率分割由设置里的"频段"选项决定取哪一路。
        {
            double low_sq = 0.0, mid_sq = 0.0, high_sq = 0.0;
            int band_samples = 0;
            for (int s = 0; s < numSamples; ++s)
            {
                double mono = 0.0;
                int channels = 0;
                for (int c = 0; c < numOutputChannels; ++c)
                    if (outputChannelData[c] != nullptr)
                    {
                        mono += outputChannelData[c][s];
                        ++channels;
                    }
                const float x = channels > 0 ? (float) (mono / channels) : 0.0f;

                // 低通边界 ≈ 140 Hz、带通上界 ≈ 1.8 kHz（44.1 kHz 采样率下）。
                _amb_lp += 0.02f * (x - _amb_lp);
                _amb_bp += 0.22f * (x - _amb_bp);
                const float low  = _amb_lp;
                const float mid  = _amb_bp - _amb_lp;
                const float high = x - _amb_bp;
                low_sq  += (double) low * low;
                mid_sq  += (double) mid * mid;
                high_sq += (double) high * high;
                ++band_samples;
            }
            if (band_samples > 0)
            {
                const float inv = 1.0f / (float) band_samples;
                _band_low.store  (juce::jlimit (0.0f, 1.0f, std::sqrt ((float) low_sq * inv)),
                                  std::memory_order_relaxed);
                _band_mid.store  (juce::jlimit (0.0f, 1.0f, std::sqrt ((float) mid_sq * inv)),
                                  std::memory_order_relaxed);
                _band_high.store (juce::jlimit (0.0f, 1.0f, std::sqrt ((float) high_sq * inv)),
                                  std::memory_order_relaxed);
            }
        }

        // 第 20 轮（用户问题 6）：音频路径健康心跳。
        // 音频线程这里**只做两次原子写**（无锁、无分配、无图操作）：
        //   · 回调时间戳：消息线程据此判断"设备打开着但回调不再发生"；
        //   · 连续静音块计数：播放中长时间静音 = 音频路径已死（插件崩溃残留 /
        //     图被打死），由消息线程 PollAudioHealth 触发自愈重建。
        _last_callback_ms.store (juce::Time::getMillisecondCounter(), std::memory_order_relaxed);
        _callback_blocks.fetch_add (1, std::memory_order_relaxed);

        // 第 27 轮（长时间运行稳定性）：静音计数必须带"本该有声"的门控。
        //
        // 为什么：旧实现只要峰值低就自增 _silent_block_streak，**完全不看这一段
        // 本来该不该有声音**。于是一段安静的间奏、纯鼓点的间隙，或者播放头停在
        // 空小节，累计 96 块（≈1.1 秒）就会触发 RecoverAudioPath —— 重建整图 +
        // 重开设备。用户听到的是"放着放着突然断一下"，日志里则是
        // `silent output for 346565 blocks`（计数器没人清，一路涨到几十万）。
        //
        // 判据：只有"最近 kMidiActivityWindowBlocks 块内确实投递过 MIDI 事件、
        // 却仍然持续静音"才算疑似故障。真正被打死的图（有音符要响却全静）
        // 照样会被抓到；本来就没音符的安静段落不再误判。
        // 这里仍然只做整数读写 + 一次原子读，无锁、无分配。
        //
        // 第 30 轮（现场误伤修复）：改看**预期出声轨**的计数器。旧门控用全部
        // MIDI 事件计数，静音轨/零音量轨在放音符时也被当成"该响却没响"——
        // 用户现场 `silent output for 96~152 blocks` 反复自愈（每次都重建整图 +
        // 重开设备，可听见卡顿），而插件其实全部加载正常。现在"本来就不会响"
        // 的轨不再武装看门狗；真正"该响的轨整段静音"仍然会被抓到。
        const auto expected_sound_total =
            _diag_expected_sound_midi_events_total.load (std::memory_order_relaxed);
        if (expected_sound_total != _expected_sound_midi_total_seen)
        {
            _expected_sound_midi_total_seen = expected_sound_total;
            _blocks_since_midi_activity = 0;
        }
        else if (_blocks_since_midi_activity < kMidiActivityWindowBlocks)
        {
            ++_blocks_since_midi_activity;
        }

        if (peak <= kSilentPeakThreshold)
        {
            if (_blocks_since_midi_activity < kMidiActivityWindowBlocks)
                _silent_block_streak.fetch_add (1, std::memory_order_relaxed);
            else
                _silent_block_streak.store (0, std::memory_order_relaxed);  // 本来就没声 → 不是故障
        }
        else
        {
            _silent_block_streak.store (0, std::memory_order_relaxed);
        }

        // 第 28 轮：节拍器 click 叠加在**图输出之后**（不进图、不进导出、
        // 不受主限幅器影响），幅度上限远低于满幅，不会把音乐压下去。
        // 这段同样属于第 26 轮漏掉的接线 —— 没有它，"节拍器"开关只是个空按钮。
        phase = Phase::kMetronome;
        RenderMetronome (outputChannelData, numOutputChannels, numSamples, block_start_beat,
                         counting_in);

        phase = Phase::kWaveform;
        CaptureWaveform (outputChannelData, numOutputChannels, numSamples);
    }
    __except (LogAudioCallbackCrash (phase >= Phase::kClear && phase <= Phase::kWaveform
                                         ? kPhaseNames[(int) phase] : "unknown",
                                     GetExceptionCode(), GetExceptionInformation()))
    {
        // 本块整体静音（宿主继续运行；崩溃详情已在过滤器内记录）。
        ClearOutput (outputChannelData, numOutputChannels, numSamples);
        // 崩溃块计数：连续崩溃块由消息线程的自愈逻辑消费（见 PollAudioHealth）。
        // 注意这里仍然只做原子自增与时间戳写入，不碰锁/图/模型。
        _callback_crash_blocks.fetch_add (1, std::memory_order_relaxed);
        _silent_block_streak.fetch_add (1, std::memory_order_relaxed);
        _last_callback_ms.store (juce::Time::getMillisecondCounter(), std::memory_order_relaxed);
    }
}

void AudioEngine::CaptureWaveform (float* const* output_channel_data, int num_output_channels,
                                   int num_samples) noexcept
{
    const juce::ScopedLock lock (_waveform_lock);

    if (_waveform_left.size() != kWaveformBufferSize)
    {
        _waveform_left.resize (kWaveformBufferSize, 0.0f);
        _waveform_right.resize (kWaveformBufferSize, 0.0f);
    }

    const int num_to_copy = juce::jmin (num_samples, kWaveformBufferSize);
    if (num_to_copy > 0)
    {
        if (output_channel_data[0] != nullptr)
            std::copy (output_channel_data[0], output_channel_data[0] + num_to_copy,
                       _waveform_left.data());
        else
            juce::FloatVectorOperations::clear (_waveform_left.data(), num_to_copy);

        if (num_output_channels >= 2 && output_channel_data[1] != nullptr)
            std::copy (output_channel_data[1], output_channel_data[1] + num_to_copy,
                       _waveform_right.data());
        else
            juce::FloatVectorOperations::clear (_waveform_right.data(), num_to_copy);
    }
    _waveform_size = num_to_copy;
    _waveform_sample_rate = _sample_rate.load (std::memory_order_relaxed);
}

int AudioEngine::GetMasterWaveform (float* out_left, float* out_right, int max_samples) const
{
    const juce::ScopedLock lock (_waveform_lock);
    const int num_to_copy = juce::jmin (max_samples, _waveform_size);
    if (num_to_copy > 0)
    {
        std::copy (_waveform_left.begin(), _waveform_left.begin() + num_to_copy, out_left);
        std::copy (_waveform_right.begin(), _waveform_right.begin() + num_to_copy, out_right);
    }
    return num_to_copy;
}

} // namespace august
