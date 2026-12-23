//==============================================================================
// AudioEngine · 输入链路（建立；补全 MIDI 键盘适配）
// 这一块的设计目标只有一个：**把"输入"这条边接上，同时不破坏音频线程的硬约束**。
// 铁律：
// · 音频线程只读原子量 / 只读预分配缓冲；不加锁、不分配、不碰模型、不碰 UI；
// · 系统的 MIDI 回调来自**另一个线程**，它只能写一个无锁 SPSC 环形缓冲；
// · 所有开关/参数都是原子量，消息线程随时可改。
// 补的三件事（原实现的关键缺口）：
// ① 设备回调原来是 `openDevice(id, nullptr)` —— 没人接收消息，MIDI 键盘
// 实际上完全无效。现在 AudioEngine 自己继承 juce::MidiInputCallback；
// ② 支持**多设备**（键盘 + 控制器 + 打击垫可同时开），设置界面按需勾选；
// ③ 力度曲线（线性/软/硬/固定）+ CC -> 内部参数映射（MIDI Learn）。
// 为什么不用 juce::MidiMessageCollector（常见做法）：
// 它内部用 CriticalSection，等于在音频线程上加锁 —— 本工程明令禁止
// （历史上"随机崩溃/卡顿"的根因都出在跨线程共享 + 锁。）
// 节拍器为什么不做成节点图里的节点：
// 节点图会被序列化进工程、参与导出，而 click 是"监听辅助"，
// 不应该出现在导出结果里。直接叠加在设备输出上最干净。
//==============================================================================

#include "AudioEngineInternal.h"
#include <cmath>   // 力度曲线用的 sqrt/pow/lround
#include <vector>  // 录制落片段时的临时音符表
#include <algorithm>  //  e：MIDI 捕获快照还原时间正序用 std::reverse

namespace august {

namespace {

// 环形缓冲一个槽最多存 3 字节（通道消息最长 3 字节；sysex 直接丢弃——
// 本工程只用 note/CC 这类通道消息）。
constexpr int kMaxRawMidiBytes = 3;

// click 参数：30ms 线性衰减正弦；重音用更高频率、更响。
constexpr double kClickSeconds = 0.030;
constexpr double kClickFreqNormal = 1000.0;
constexpr double kClickFreqAccent = 1600.0;
constexpr float kClickAccentGainScale = 1.4f;
// 一个块内最多处理多少个拍点（防止极端 BPM/块大小导致死循环）。
constexpr int kMaxClicksPerBlock = 16;

} // namespace

//==============================================================================
// MIDI 输入设备（消息线程）—— 多设备 + 真实回调
//==============================================================================
// ★ 遗留的致命缺口：旧实现用
// juce::MidiInput::openDevice (identifier, nullptr)
// 打开设备 —— 回调是 nullptr，等于"设备开着但没人接收消息"，于是
// HandleMidiInputMessage 从头到尾一次都没被调用过（MIDI 键盘完全无效）。
// 现在 AudioEngine 自己继承 juce::MidiInputCallback，打开设备时把自己注册
// 进去，系统 MIDI 线程会直接回调 handleIncomingMidiMessage。
juce::StringArray AudioEngine::GetAvailableMidiInputNames() const
{
    juce::StringArray names;
    for (const auto& device : juce::MidiInput::getAvailableDevices())
        names.add (device.name);
    return names;
}

juce::Array<MidiDeviceStatus> AudioEngine::GetMidiDeviceStatuses() const
{
    juce::Array<MidiDeviceStatus> result;
    for (const auto& d : juce::MidiInput::getAvailableDevices())
    {
        MidiDeviceStatus status;
        status.identifier = d.identifier;
        status.name = d.name;
        status.open = _midi_input_identifiers.contains (d.identifier);
        result.add (status);
    }
    return result;
}

void AudioEngine::CloseAllMidiInputDevices()
{
    // 先 stop 再释放：stop 会等在途回调返回，避免"回调正在跑、对象已析构"。
    for (auto& device : _midi_input_devices)
        if (device != nullptr)
            device->stop();
    _midi_input_devices.clear();
    _midi_input_device_names.clear();
}

void AudioEngine::SetMidiInputDevices (const juce::StringArray& identifiers)
{
    // 消息线程：先全关、再按新列表打开 —— 不留"旧设备还在回调里写"的窗口。
    CloseAllMidiInputDevices();

    _midi_input_identifiers.clear();
    for (const auto& id : identifiers)
        if (id.isNotEmpty())
            _midi_input_identifiers.addIfNotAlreadyThere (id);

    const auto available = juce::MidiInput::getAvailableDevices();
    for (const auto& id : _midi_input_identifiers)
    {
        const juce::MidiDeviceInfo* info = nullptr;
        for (const auto& d : available)
            if (d.identifier == id)
                info = &d;

        if (info == nullptr)
        {
            AppLog::Log ("midi input: device not found, skipped: " + id);
            continue;
        }

        // callback = this：系统 MIDI 线程会直接回调 handleIncomingMidiMessage。
        auto device = juce::MidiInput::openDevice (id, this);
        if (device == nullptr)
        {
            AppLog::Log ("midi input: failed to open " + info->name);
            continue;
        }
        device->start();
        _midi_input_device_names.add (device->getName());
        _midi_input_devices.push_back (std::move (device));
    }

    const bool any_open = ! _midi_input_devices.empty();
    _midi_input_enabled.store (any_open, std::memory_order_relaxed);
    if (! any_open)
    {
        // 清空环形缓冲，避免下次打开时投递"上次的残留事件"。
        _midi_in_read.store (0, std::memory_order_relaxed);
        _midi_in_write.store (0, std::memory_order_relaxed);
    }
    AppLog::Log ("midi input: opened " + juce::String ((int) _midi_input_devices.size())
                 + " device(s): " + _midi_input_device_names.joinIntoString (" | "));
}

void AudioEngine::SetMidiInputEnabled (bool enabled)
{
    if (! enabled)
    {
        SetMidiInputDevices ({});
        AppLog::Log ("midi input closed");
        return;
    }

    if (! _midi_input_devices.empty())
        return;   // 已经开着

    // 打开"上次记住的设备"（若仍存在）；没有记录时退化为第一个可用设备。
    juce::StringArray to_open;
    for (const auto& id : _midi_input_identifiers)
        to_open.add (id);
    if (to_open.isEmpty())
    {
        const auto devices = juce::MidiInput::getAvailableDevices();
        if (devices.isEmpty())
        {
            AppLog::Log ("midi input: no device available");
            return;
        }
        to_open.add (devices.getReference (0).identifier);
    }
    SetMidiInputDevices (to_open);
}

void AudioEngine::RescanMidiInputDevices()
{
    // 热插拔：把"当前要求打开的列表"重放一遍 —— 仍在的会重开、拔掉的自动跳过。
    const auto wanted = _midi_input_identifiers;
    SetMidiInputDevices (wanted);
}

//==============================================================================
// 系统 MIDI 线程回调（真正被调用的入口）
//==============================================================================
void AudioEngine::handleIncomingMidiMessage (juce::MidiInput* source,
                                             const juce::MidiMessage& message)
{
    ignoreUnused (source);
    // JUCE 消息自带秒级时间戳；本项目统一用系统毫秒时间戳折算块内采样偏移。
    HandleMidiInputMessage (message, juce::Time::getMillisecondCounterHiRes());
}

// 无锁写入环形缓冲（满了丢弃 —— 绝不阻塞系统 MIDI 回调）。
// 插件参数被改（可能来自音频线程）——只写一个打包原子量，不碰模型/UI。
void AudioEngine::NotifyPluginParamEdited (MixNodeID node, int param_index) noexcept
{
    const juce::int64 packed = ((juce::int64) node << 32)
                               | (juce::int64) (juce::uint32) param_index;
    _pending_plugin_param_edit.store (packed, std::memory_order_relaxed);
}

// 消息线程取走（取走即清空；同一时间只关心"最近那一个"）。
bool AudioEngine::TakePendingPluginParamEdit (int& node, int& param_index) noexcept
{
    const juce::int64 packed = _pending_plugin_param_edit.exchange (-1, std::memory_order_relaxed);
    if (packed < 0)
        return false;
    // 注意括号：原来写成 (int)(uint64)packed >> 32，强制转换先于移位 -> 结果全错。
    node = (int) (packed >> 32);
    param_index = (int) ((juce::uint32) packed & 0xffffffffu);
    return node > 0 && param_index >= 0;
}

void AudioEngine::PushRawMidi (const juce::MidiMessage& message, double timestamp_ms) noexcept
{
    const int raw_size = message.getRawDataSize();
    if (raw_size <= 0 || raw_size > kMaxRawMidiBytes)
        return;

    //==========================================================================
    // e（用户："即使你没有按录音键，它也会在后台持续记录最近的演奏"）：
    // 所有 MIDI 输入（真键盘 / 电脑键盘虚拟 MIDI）都经过这里，所以在这里**无条件**
    // 顺手记一份 note on/off 到独立的捕获环形 —— 不看 _record_enabled、不看 armed、
    // 不看是否在播放。只写预分配的 POD 槽 + 原子索引：不分配、不加锁、不碰模型、不抛。
    // 力度已经过 ApplyMidiVelocityCurve（与听到的一致）。
    //==========================================================================
    if (message.isNoteOn (false) || message.isNoteOff (true))
    {
        const auto n = _capture_write.fetch_add (1, std::memory_order_relaxed);
        auto& slot = _capture_ring[(size_t) (n & (juce::uint64) (kCaptureCapacity - 1))];
        slot.seq.store (0, std::memory_order_relaxed);   // 先标"正在写"
        slot.time_ms = timestamp_ms;
        slot.pitch = juce::jlimit (0, 127, message.getNoteNumber());
        slot.velocity = message.isNoteOn (false) ? message.getVelocity() : 0;
        slot.note_on = message.isNoteOn (false);
        // release：上面的数据对读侧（消息线程）可见；序号用 n+1（非 0 即有效）。
        slot.seq.store ((juce::uint32) (n + 1), std::memory_order_release);
    }

    const int write_index = _midi_in_write.load (std::memory_order_relaxed);
    const int next_index = (write_index + 1) % kMidiInputRingSize;
    if (next_index == _midi_in_read.load (std::memory_order_acquire))
        return;   // 满：丢弃（音频线程来不及消费，比阻塞系统回调好）

    auto& slot = _midi_in_ring[(size_t) write_index];
    slot.timestamp_ms = timestamp_ms;
    slot.size = juce::jmin (kMaxRawMidiBytes, raw_size);
    const auto* raw = message.getRawData();
    for (int i = 0; i < slot.size; ++i)
        slot.data[i] = raw[i];

    // release：保证上面的写入对读侧（音频线程）可见。
    _midi_in_write.store (next_index, std::memory_order_release);
}

// 力度曲线（纯函数；raw 1..127）。四种曲线见 MidiVelocityCurve。
int AudioEngine::ApplyMidiVelocityCurve (int raw_velocity) const noexcept
{
    const int v = juce::jlimit (1, 127, raw_velocity);
    switch (_midi_velocity_curve.load (std::memory_order_relaxed))
    {
        case (int) MidiVelocityCurve::kSoft:
            return juce::jlimit (1, 127, (int) std::lround (127.0 * std::sqrt ((double) v / 127.0)));
        case (int) MidiVelocityCurve::kHard:
            return juce::jlimit (1, 127,
                                 (int) std::lround (127.0 * std::pow ((double) v / 127.0, 2.0)));
        case (int) MidiVelocityCurve::kFixed:
            return juce::jlimit (1, 127, _midi_velocity_fixed.load (std::memory_order_relaxed));
        case (int) MidiVelocityCurve::kLinear:
        default:
            return v;
    }
}

//==============================================================================
// MIDI 输入消息解析（力度正确解析 + CC 映射）
//==============================================================================
void AudioEngine::HandleMidiInputMessage (const juce::MidiMessage& message,
                                          double timestamp_ms) noexcept
{
    // 设备来源：受"MIDI 输入"开关控制（关掉设备输入就不收）。
    if (! _midi_input_enabled.load (std::memory_order_relaxed))
        return;

    ProcessMidiMessageInternal (message, timestamp_ms);
}

// 虚拟 MIDI 源（电脑键盘钢琴）——同样的解析链路，但不受设备开关控制。
void AudioEngine::SendVirtualMidi (const juce::MidiBuffer& messages) noexcept
{
    //==========================================================================
    // （用户要求"让键盘模拟的 MIDI 也能录制"）：
    // 旧实现直接 `ProcessMidiMessageInternal`（同步投递）——发声没问题，但**绕过
    // 了 `_midi_in_ring` 环形缓冲**。而录制采集是在音频线程的
    // `DrainMidiInputToTrack` 里、排空环形缓冲时顺手做的（只有真 MIDI 输入走那条路）。
    // 结果：拿电脑键盘弹的东西**录不进去**，只有真 MIDI 键盘能录。
    // 修法：设备开着（有音频回调在消费）时，虚拟 MIDI 也**写进同一个环形缓冲** ——
    // 于是它和真 MIDI 输入走**完全同一条**链路（同样的力度曲线、同样的投递、
    // 同样的录制采集），只是来源不同。代价是多一个音频块的延迟（≈5–10ms，与真键盘一致）。
    // 设备没开时（没有回调来消费环形缓冲）退回直接投递：至少还能发声，
    // 否则"键盘弹琴"会在无设备环境下彻底没声音。
    //==========================================================================
    const double now_ms = juce::Time::getMillisecondCounterHiRes();
    if (_device_open)
    {
        for (const auto metadata : messages)
            PushRawMidi (metadata.getMessage(), now_ms);
        return;
    }
    for (const auto metadata : messages)
        ProcessMidiMessageInternal (metadata.getMessage(), now_ms);
}

void AudioEngine::ProcessMidiMessageInternal (const juce::MidiMessage& message,
                                              double timestamp_ms) noexcept
{
    _midi_last_activity_ms.store (juce::Time::getMillisecondCounter(), std::memory_order_relaxed);

    // （MPE 数据）：实时输入里跟踪 MPE 区域（设备/文件发来的 RPN 6）。
    // 成员通道上的弯音是逐音符表情，不改宿主推子参数；主通道/非 MPE 弯音照旧。
    bool mpe_member_pitch_bend = false;
    {
        const juce::ScopedLock lock (_mpe_input_lock);
        _mpe_input_layout.processNextMidiEvent (message);
        if (message.isPitchWheel())
        {
            const int ch = message.getChannel();
            const auto lower = _mpe_input_layout.getLowerZone();
            const auto upper = _mpe_input_layout.getUpperZone();
            mpe_member_pitch_bend = (lower.isActive() && lower.isUsingChannelAsMemberChannel (ch))
                                    || (upper.isActive() && upper.isUsingChannelAsMemberChannel (ch));
        }
    }

    // ① NoteOn（**力度 > 0**）：套力度曲线后转发。
    // 必须用 isNoteOn(false)：不能把"力度 0 的 NoteOn"（= 标准 NoteOff）
    // 放进来套曲线，否则会凭空产生一个响音（键盘松键会被当成按键）。
    if (message.isNoteOn (false))
    {
        const int mapped = ApplyMidiVelocityCurve (message.getVelocity());
        _midi_last_velocity.store (mapped, std::memory_order_relaxed);
        _midi_last_note.store (message.getNoteNumber(), std::memory_order_relaxed);
        _midi_last_channel.store (message.getChannel(), std::memory_order_relaxed);

        const auto remapped = juce::MidiMessage::noteOn (message.getChannel(),
                                                        message.getNoteNumber(),
                                                        (juce::uint8) mapped);
        PushRawMidi (remapped, timestamp_ms);
        return;
    }

    // ② NoteOff（isNoteOff(true) 同时覆盖 0x8n 与"力度 0 的 NoteOn"）：原样转发。
    if (message.isNoteOff (true))
    {
        _midi_last_note.store (message.getNoteNumber(), std::memory_order_relaxed);
        PushRawMidi (message, timestamp_ms);
        return;
    }

    // ③ CC：记录（供 MIDI Learn）→ 命中映射表则派发 → 原样转发给乐器。
    if (message.isController())
    {
        const int ch = message.getChannel();
        const int cc = message.getControllerNumber();
        const int value = message.getControllerValue();
        _midi_last_cc.store (cc, std::memory_order_relaxed);
        _midi_last_cc_channel.store (ch, std::memory_order_relaxed);
        _midi_last_cc_value.store (value, std::memory_order_relaxed);
        _midi_cc_capture_count.fetch_add (1, std::memory_order_relaxed);

        // CC7 / CC10 不依赖 MIDI Learn，直接改当前试听轨的参数。
        if (cc == 7)  _pending_cc7.store  (value, std::memory_order_release);
        if (cc == 10) _pending_cc10.store (value, std::memory_order_release);
        DispatchCcToMapping (ch, cc, value);
        PushRawMidi (message, timestamp_ms);
        return;
    }

    // ④ 其它通道消息（弯音 / 通道压力 / 程序变更…）原样转发。
    // 弯音轮**另外**记一笔，由消息线程落到推子节点的 Pitch 参数
    //（让"主界面/流程图上的那个节点"真的被弯音轮推动 —— 用户的要求）。
    if (message.isPitchWheel() && ! mpe_member_pitch_bend)
        _pending_pitch_wheel.store (message.getPitchWheelValue(),
                                    std::memory_order_release);

    PushRawMidi (message, timestamp_ms);
}

//==============================================================================
// CC 映射
//==============================================================================
void AudioEngine::DispatchCcToMapping (int channel, int cc, int value) noexcept
{
    int kind = -1;
    int track_id = 0;
    int node_id = 0;
    int param_index = -1;
    {
        // 锁很小：只读映射表 + 记一条"最近动过的控制器"。
        // **不是音频线程**（系统 MIDI 线程），加锁无碍。
        const juce::ScopedLock lock (_midi_map_lock);

        // （用户要求"检测最近改变"）：任何 CC 都记进最近列表（去重、最近在前、
        // 最多 8 条）。排除 ≥120 的模式消息（All Notes Off / Reset 之类不是"旋钮"）。
        if (cc < 120)
        {
            for (int i = _recent_midi_controls.size(); --i >= 0;)
                if (_recent_midi_controls.getReference (i).channel == channel
                    && _recent_midi_controls.getReference (i).cc == cc)
                    _recent_midi_controls.remove (i);
            _recent_midi_controls.insert (0, { channel, cc, value });
            while (_recent_midi_controls.size() > 8)
                _recent_midi_controls.removeLast();
        }

        for (const auto& m : _midi_cc_mappings)
        {
            if (m.cc != cc)
                continue;
            if (m.channel != 0 && m.channel != channel)
                continue;

            // 目标串与**自动化**共用一套语法（统一）：
            // master_volume / metronome_volume
            // track:<id>:volume|pan        （新写法，与自动化一致）
            // plugin:<轨>:<节点>:<参数>     （新：内置节点或第三方插件的归一化参数）
            // track_volume:<id> / track_pan:<id>（旧写法，老设置文件仍要能用）
            if (m.target == "master_volume")         { kind = 0; track_id = 0; }
            else if (m.target == "metronome_volume") { kind = 1; track_id = 0; }
            else if (m.target.startsWith ("track_volume:"))
            { kind = 2; track_id = m.target.fromFirstOccurrenceOf (":", false, false).getIntValue(); }
            else if (m.target.startsWith ("track_pan:"))
            { kind = 3; track_id = m.target.fromFirstOccurrenceOf (":", false, false).getIntValue(); }
            else
            {
                juce::StringArray tk;
                tk.addTokens (m.target, ":", "");
                if (tk.size() >= 3 && tk[0] == "track"
                    && (tk[2] == "volume" || tk[2] == "pan"))
                {
                    kind = (tk[2] == "volume") ? 2 : 3;
                    track_id = tk[1].getIntValue();
                }
                else if (tk.size() >= 4 && tk[0] == "plugin")
                {
                    node_id = (int) tk[2].getLargeIntValue();
                    param_index = tk[3].getIntValue();
                    if (node_id > 0 && param_index >= 0)
                        kind = 4;
                }
                else
                    continue;
            }
            break;
        }
    }
    if (kind < 0)
        return;

    const int write_index = _midi_cc_write.load (std::memory_order_relaxed);
    const int next_index = (write_index + 1) % kMidiCcQueueSize;
    if (next_index == _midi_cc_read.load (std::memory_order_acquire))
        return;   // 满：丢弃

    auto& ev = _midi_cc_queue[(size_t) write_index];
    ev.kind = kind;
    ev.track_id = track_id;
    ev.node_id = node_id;
    ev.param_index = param_index;
    ev.value = (float) value / 127.0f;
    _midi_cc_write.store (next_index, std::memory_order_release);
}

// 最近推动过的控制器（"检测最近改变"）。消息线程读，MIDI 线程写。
juce::Array<AudioEngine::RecentMidiControl> AudioEngine::GetRecentMidiControls() const
{
    const juce::ScopedLock lock (_midi_map_lock);
    return _recent_midi_controls;
}

void AudioEngine::SetMidiCcMappings (const juce::Array<MidiCcMapping>& mappings)
{
    const juce::ScopedLock lock (_midi_map_lock);
    _midi_cc_mappings = mappings;
}

juce::Array<MidiCcMapping> AudioEngine::GetMidiCcMappings() const
{
    const juce::ScopedLock lock (_midi_map_lock);
    return _midi_cc_mappings;
}

void AudioEngine::ProcessMidiCcMappings()
{
    // 消息线程：把 MIDI 线程排队的映射结果落到内部参数。
    int read_index = _midi_cc_read.load (std::memory_order_relaxed);
    const int write_index = _midi_cc_write.load (std::memory_order_acquire);
    while (read_index != write_index)
    {
        const auto ev = _midi_cc_queue[(size_t) read_index];
        read_index = (read_index + 1) % kMidiCcQueueSize;

        switch (ev.kind)
        {
            case 0:   // 主输出音量
                SetMasterGain (ev.value);
                break;
            case 1:   // 节拍器音量（增益上限 0.5 → 按比例映射）
                SetMetronomeGain (ev.value * 0.5f);
                break;
            case 2:   // 轨道推子（走模型，保证与工程/节点图的推子一致）
                if (ev.track_id > 0)
                {
                    _model.SetTrackVolume (ev.track_id, (double) ev.value);
                    UpdateTrackOutParams (ev.track_id);
                }
                break;
            case 3:   // 轨道声像（0..1 -> -1..+1）
                if (ev.track_id > 0)
                {
                    _model.SetTrackPan (ev.track_id, (double) ev.value * 2.0 - 1.0);
                    UpdateTrackOutParams (ev.track_id);
                }
                break;
            case 4:   // 节点参数（内置节点 / 第三方插件），归一化 0..1。
                SetNodeParamNormalized (ev.node_id, ev.param_index, (double) ev.value);
                break;
            default:
                break;
        }
    }
    _midi_cc_read.store (read_index, std::memory_order_release);

    //==========================================================================
    // （用户要求）：弯音轮 -> 推子节点的 Pitch 参数。
    // 在**消息线程**落地（音频/MIDI 线程只写一个原子量），写的是模型节点参数，
    // 所以它和节点图上那个 Pitch 旋钮是同一个值：推一下轮子，图上的旋钮跟着动。
    //==========================================================================
    const int wheel = _pending_pitch_wheel.exchange (-1, std::memory_order_acq_rel);
    if (wheel >= 0)
        ApplyPitchWheelToFader (wheel);
    ApplyPendingCcToTrackParams();
}

// （用户："弯音轮、音量等 MIDI 信号直接修改这个轨道的对应参数"）：
// 音频/MIDI 线程只写原子量，这里在消息线程落到模型，避免音频线程碰 ValueTree。
void AudioEngine::ApplyPendingCcToTrackParams()
{
    const int v7  = _pending_cc7.exchange  (-1, std::memory_order_acq_rel);
    const int v10 = _pending_cc10.exchange (-1, std::memory_order_acq_rel);
    if (v7 < 0 && v10 < 0)
        return;

    int track_id = _midi_input_target_track.load (std::memory_order_relaxed);
    if (track_id <= 0)
        track_id = GetRecordTargetTrack();
    if (track_id <= 0)
        return;

    if (v7 >= 0)
    {
        _model.SetTrackVolume (track_id, (double) v7 / 127.0);
        UpdateTrackOutParams (track_id);
    }
    if (v10 >= 0)
    {
        _model.SetTrackPan (track_id, (double) v10 / 63.5 - 1.0);
        UpdateTrackOutParams (track_id);
    }
}

void AudioEngine::ApplyPitchWheelToFader (int wheel_value)
{
    // 0x2000 = 中心（不弯）。两端映射到 ±kPitchWheelSemitones 半音。
    constexpr double kPitchWheelSemitones = 24.0;
    const double semitones = juce::jlimit (
        -24.0, 24.0, ((double) wheel_value / 8192.0 - 1.0) * kPitchWheelSemitones);

    // 目标轨：优先"录音预备（armed）"的那条 —— 那就是"你在弹哪条轨"的语义；
    // 没有 armed 时退到第一条带推子节点的轨道（仍然给得出反馈，不至于没反应）。
    int track_id = _midi_input_target_track.load (std::memory_order_relaxed);
    if (track_id <= 0)
        track_id = GetRecordTargetTrack();
    if (track_id <= 0)
    {
        for (const auto& track : _model.GetTracksTree())
        {
            const int tid = (int) track.getProperty ("id");
            if (_model.GetOrCreateTrackGraph (tid).FindFaderNode() != kInvalidNodeID)
            {
                track_id = tid;
                break;
            }
        }
    }
    if (track_id <= 0)
        return;

    auto& graph = _model.GetOrCreateTrackGraph (track_id);
    const MixNodeID fader = graph.FindFaderNode();
    if (fader == kInvalidNodeID)
        return;

    graph.SetNodeParamValue (fader, 2, semitones);
    _mix_engine.SetNodeParam (fader, 2, semitones);
}

//==============================================================================
// 音频线程：排空输入环形缓冲 -> 按采样偏移投递到目标轨道
// 与片段音符调度走同一条 _mix_engine.QueueTrackMidi 通路，于是"实时弹奏"
// 与"播放工程"对插件而言完全一样（不需要插件侧区分）。
// 同一次排空里顺带做**录制采集** —— 投递前先把事件按采样位置记进
// 预分配的录制缓冲（只记 NoteOn/NoteOff），于是录下来的就是你听到的那一份
// （力度已经过曲线映射，与插件收到的完全一致）。
//==============================================================================
void AudioEngine::DrainMidiInputToTrack (int num_samples, double block_start_beat) noexcept
{
    if (num_samples <= 0)
        return;

    const double sample_rate = _sample_rate.load (std::memory_order_relaxed);
    const int target_track = _midi_input_target_track.load (std::memory_order_relaxed);

    //--------------------------------------------------------------------------
    // 录制门控（每块只判一次；全部都是原子读）。
    // 走带运行 && 录音开着 && 目标轨已 armed && 目标轨没被换过 && 不在预备拍。
    // 预备拍期间播放头是冻结的，录进去会全挤在同一拍上，所以必须排除。
    //--------------------------------------------------------------------------
    const bool record_now =
        _record_enabled.load (std::memory_order_acquire)
        && _record_target_armed.load (std::memory_order_relaxed)
        && _render_playing.load (std::memory_order_relaxed)
        && _count_in_beats_left.load (std::memory_order_relaxed) <= 0
        && target_track > 0
        && target_track == _record_target_track.load (std::memory_order_relaxed);

    // 录制刚结束（上一块在录、这一块不录）：音频线程负责收尾 ——
    // 把还按着的音符在当前采样位置关掉，再置"已排空"（消息线程据此落片段）。
    if (_record_was_active && ! record_now)
        FlushRecording();

    if (record_now)
    {
        _record_was_active = true;
        const int block_index = _record_block_count.load (std::memory_order_relaxed);
        if (block_index < kRecordBlockCapacity)
        {
            _record_blocks[(size_t) block_index] = { _record_sample_pos, block_start_beat };
            _record_block_count.store (block_index + 1, std::memory_order_release);
        }
        else
        {
            _record_overflow.store (true, std::memory_order_relaxed);
        }
    }
    else
    {
        _record_was_active = false;
    }

    int read_index = _midi_in_read.load (std::memory_order_relaxed);
    const int write_index = _midi_in_write.load (std::memory_order_acquire);
    if (read_index == write_index)
    {
        if (record_now)
            _record_sample_pos += num_samples;
        return;
    }

    if (! (sample_rate > 0.0))
        return;

    // 事件时间戳是"系统时间"，这里把它折算成"本块内的采样偏移"。
    // 块尾时刻 = 现在；块首时刻 = 现在 - 块时长。
    const double now_ms = juce::Time::getMillisecondCounterHiRes();
    const double block_ms = (double) num_samples * 1000.0 / sample_rate;
    const double block_start_ms = now_ms - block_ms;

    juce::MidiBuffer incoming;
    while (read_index != write_index)
    {
        const auto& slot = _midi_in_ring[(size_t) read_index];
        read_index = (read_index + 1) % kMidiInputRingSize;

        if (target_track > 0 && slot.size > 0)
        {
            int offset = (int) ((slot.timestamp_ms - block_start_ms) * sample_rate / 1000.0);
            offset = juce::jlimit (0, num_samples - 1, offset);
            const auto message = juce::MidiMessage (slot.data, slot.size, slot.timestamp_ms / 1000.0);
            incoming.addEvent (message, offset);

            if (record_now)
                RecordMidiEvent (message, _record_sample_pos + (juce::int64) offset);
        }
    }
    // 无论有没有目标轨道都要把读指针推出去（否则缓冲会永久积压）。
    _midi_in_read.store (read_index, std::memory_order_release);

    if (record_now)
        _record_sample_pos += num_samples;

    if (! incoming.isEmpty())
    {
        _midi_input_event_count.fetch_add ((juce::uint64) incoming.getNumEvents(),
                                           std::memory_order_relaxed);
        _mix_engine.QueueTrackMidi (target_track, incoming);
    }
}

//==============================================================================
// 录制采集（音频线程；只写预分配缓冲，不分配/不加锁/不碰模型）
//==============================================================================
void AudioEngine::RecordMidiEvent (const juce::MidiMessage& message, juce::int64 sample_pos) noexcept
{
    if (message.isNoteOn (false))
    {
        const int pitch = juce::jlimit (0, 127, message.getNoteNumber());
        auto& open = _record_open_notes[(size_t) pitch];
        // 同音高被重复按下（没有对应的 NoteOff）：先把前一个收掉，否则会丢一个音。
        if (open.active)
            AppendRecordedNote (pitch, open.start_sample, sample_pos, open.velocity);
        open.active = true;
        open.start_sample = sample_pos;
        open.velocity = message.getVelocity();
        return;
    }

    if (message.isNoteOff (true))
    {
        const int pitch = juce::jlimit (0, 127, message.getNoteNumber());
        auto& open = _record_open_notes[(size_t) pitch];
        if (open.active)
        {
            AppendRecordedNote (pitch, open.start_sample, sample_pos, open.velocity);
            open.active = false;
        }
    }
}

void AudioEngine::AppendRecordedNote (int pitch, juce::int64 start_sample, juce::int64 end_sample,
                                      int velocity) noexcept
{
    const juce::int64 length = end_sample - start_sample;
    if (length <= 0)
        return;

    const int index = _record_note_count.load (std::memory_order_relaxed);
    if (index >= kRecordNoteCapacity)
    {
        _record_overflow.store (true, std::memory_order_relaxed);
        return;   // 满了丢弃：绝不为了录制去分配内存
    }

    auto& note = _record_notes[(size_t) index];
    note.start_sample = start_sample;
    note.length_samples = length;
    note.pitch = (juce::uint8) juce::jlimit (0, 127, pitch);
    note.velocity = (juce::uint8) juce::jlimit (0, 127, velocity);
    _record_note_count.store (index + 1, std::memory_order_release);
}

void AudioEngine::FlushRecording() noexcept
{
    // 停止录制后收尾：所有还按着的音符在当前采样位置结束（否则永远等不到 NoteOff，
    // 那个音符就丢了 —— 用户体感是"最后一个长音没录上"）。
    const juce::int64 end = _record_sample_pos;
    for (int pitch = 0; pitch < 128; ++pitch)
    {
        auto& open = _record_open_notes[(size_t) pitch];
        if (open.active)
        {
            AppendRecordedNote (pitch, open.start_sample, end, open.velocity);
            open.active = false;
        }
    }
    _record_was_active = false;
    _record_flushed.store (true, std::memory_order_release);
}

//==============================================================================
// 录制开关 / 落片段（消息线程）
//==============================================================================
void AudioEngine::RefreshRecordTargetArmed()
{
    _record_target_armed.store (GetRecordTargetTrack() > 0, std::memory_order_relaxed);
    // 音频录制目标同理（armed 的音频轨）。
    _audio_record_target_armed.store (GetAudioRecordTargetTrack() > 0,
                                      std::memory_order_relaxed);
}

//==============================================================================
// （用户要求"音频录制"）
//==============================================================================
int AudioEngine::GetAudioRecordTargetTrack() const
{
    // 音频录制目标 = UI 选中的音频轨；空列表回退旧 armed 逻辑。
    if (! _record_audio_target_ids.empty())
        return _record_audio_target_ids.front();
    // 第一支"已 armed 且是音频轨"的轨道（按轨道顺序，与 UI 的先后一致）。
    const auto tracks = _model.GetTracksTree();
    for (const auto& track : tracks)
    {
        if ((int) track.getProperty (kPropTrackArmed, 0) == 0)
            continue;
        if ((TrackType) (int) track.getProperty (kPropTrackType, (int) TrackType::kAudio)
            != TrackType::kAudio)
            continue;
        return (int) track.getProperty (juce::Identifier ("id"), 0);
    }
    return 0;
}

void AudioEngine::RecordAudioInput (const float* const* input, int num_input_channels,
                                    int num_samples, double block_start_beat) noexcept
{
    // **音频线程**：只读原子量、只写预分配缓冲 —— 不分配、不加锁、不碰模型。
    if (input == nullptr || num_samples <= 0 || num_input_channels <= 0)
        return;   // 设备没开输入通道：宁可不录，也不要录一整段静音
    if (! _audio_record_enabled.load (std::memory_order_acquire)
        || ! _audio_record_target_armed.load (std::memory_order_relaxed))
        return;
    // 与 MIDI 录制同一条门控：必须正在走带（停走带就不录），预备拍期间不录。
    if (! _render_playing.load (std::memory_order_relaxed) || _count_in_beats_left > 0)
        return;

    if (! _audio_record_started.load (std::memory_order_relaxed))
    {
        // 首次真正采到样本：把"起点拍"钉在此刻（比在消息线程预估准）。
        _audio_record_start_beat.store (block_start_beat, std::memory_order_relaxed);
        _audio_record_started.store (true, std::memory_order_release);
    }

    const juce::int64 pos = _audio_record_pos;

    //--------------------------------------------------------------------------
    // 循环录音圈边界标记（只写预分配 POD 数组 + 原子计数，不分配）。
    // 本块的拍区间按"匀速外推"估算（块内速度恒定；有 BPM 自动化时是近似，
    // 精度与 FinalizeAudioRecording 现有的秒->拍换算一致）。播放头已在
    // AdvancePlayhead 里回绕，所以每过一圈，总有一个块从"block_start < 循环尾"
    // 外推跨过循环尾 —— 每次跨越记一条边界采样位置。采集流本身**不断不切**，
    // 圈与圈天然无缝；消息线程停止后按边界把同一条流切成多份 WAV。
    // 超过 kMaxLoopRecordTakes 条后不再标记（剩余各圈并入最后一个 take）。
    //--------------------------------------------------------------------------
    if (_audio_record_loop_record.load (std::memory_order_acquire))
    {
        const double loop_start = _audio_record_loop_start_beat.load (std::memory_order_relaxed);
        const double loop_end   = _audio_record_loop_end_beat.load (std::memory_order_relaxed);
        const double sr = _sample_rate.load (std::memory_order_relaxed);
        if (loop_end > loop_start + 1.0e-6 && sr > 0.0)
        {
            const double bpm = juce::jmax (1.0, _render_bpm.load (std::memory_order_relaxed));
            const double samples_per_beat = sr * 60.0 / bpm;
            const double block_end_beat = block_start_beat
                                          + (double) num_samples / samples_per_beat;
            if (block_start_beat < loop_end && block_end_beat >= loop_end)
            {
                const int lap_index = _audio_record_lap_count.load (std::memory_order_relaxed);
                if (lap_index < kMaxLoopRecordTakes)
                {
                    const juce::int64 offset = (juce::int64) std::llround (
                        (loop_end - block_start_beat) * samples_per_beat);
                    // 边界必须落在本块内部（1..num_samples）：保证每圈文件非空、
                    // 且严格大于上一条边界（消息线程切圈时依赖单调性）。
                    _audio_record_lap_bounds[(size_t) lap_index] =
                        pos + juce::jlimit<juce::int64> (1, num_samples, offset);
                    _audio_record_lap_count.store (lap_index + 1, std::memory_order_release);
                }
            }
        }
    }

    const int room = kAudioRecordCapacitySamples - (int) juce::jlimit<juce::int64> (
                                                     0, kAudioRecordCapacitySamples, pos);
    const int to_copy = juce::jmin (num_samples, room);
    if (to_copy <= 0)
    {
        _audio_record_overflow.store (true, std::memory_order_relaxed);
        return;
    }

    auto* ch0 = _audio_record_ch0.data() + pos;
    auto* ch1 = _audio_record_ch1.data() + pos;
    if (num_input_channels >= 2 && input[0] != nullptr && input[1] != nullptr)
    {
        std::copy (input[0], input[0] + to_copy, ch0);
        std::copy (input[1], input[1] + to_copy, ch1);
    }
    else if (num_input_channels >= 1 && input[0] != nullptr)
    {
        // 单声道输入：两边都写同一份（录成立体声文件，播放时不偏一边）。
        std::copy (input[0], input[0] + to_copy, ch0);
        std::copy (input[0], input[0] + to_copy, ch1);
    }
    else
    {
        std::fill (ch0, ch0 + to_copy, 0.0f);
        std::fill (ch1, ch1 + to_copy, 0.0f);
    }

    _audio_record_pos += to_copy;
    _audio_record_length.store ((int) _audio_record_pos, std::memory_order_release);

    if (to_copy < num_samples)
        _audio_record_overflow.store (true, std::memory_order_relaxed);
}

void AudioEngine::FillAudioRecordPeaks (std::vector<float>& out_minmax, int columns) const
{
    const int cols = juce::jmax (0, columns);
    out_minmax.assign ((size_t) cols * 2, 0.0f);
    const int length = _audio_record_length.load (std::memory_order_acquire);
    if (cols <= 0 || length <= 0)
        return;

    for (int c = 0; c < cols; ++c)
    {
        const int a = (int) ((juce::int64) c * length / cols);
        const int b = (int) ((juce::int64) (c + 1) * length / cols);
        float lo = 0.0f;
        float hi = 0.0f;
        for (int i = a; i < b && i < length; ++i)
        {
            const float s = 0.5f * (_audio_record_ch0[(size_t) i] + _audio_record_ch1[(size_t) i]);
            lo = juce::jmin (lo, s);
            hi = juce::jmax (hi, s);
        }
        out_minmax[(size_t) c * 2] = lo;
        out_minmax[(size_t) c * 2 + 1] = hi;
    }
}

// 消息线程：把采集到的输入写成 WAV，再落成一个音频片段并解码上轨。
int AudioEngine::FinalizeAudioRecording()
{
    const int length = _audio_record_length.load (std::memory_order_acquire);
    const int target = _audio_record_target_track.load (std::memory_order_relaxed);

    //==========================================================================
    // 失败必须**说得出原因**。
    // 这里一律静默 `return -1` —— 用户按了录音、录了半天，最后什么都没发生、
    // 连个提示都没有，只能得出"录音无效"的结论。三种常见原因分别记日志，
    // 并写进 `_last_audio_record_error` 供 UI 弹窗。
    //==========================================================================
    if (length <= 0)
    {
        _last_audio_record_error =
            u8"没有采集到任何音频输入：请确认① 音频轨左侧的 ● 已点亮；"
            u8"② 系统默认输入设备是正确的（麦克风/线路输入）；"
            u8"③ 录音时走带在播放（按录音会自动起播）。";
        AppLog::Log ("audio record: nothing captured (length = 0). input channels = "
                     + juce::String (GetDeviceInputChannelCount())
                     + ", render_playing = "
                     + juce::String ((int) _render_playing.load (std::memory_order_relaxed)));
        return -1;
    }
    if (target <= 0 || ! _model.GetTrack (target).isValid())
    {
        _last_audio_record_error =
            u8"录音目标轨道无效（轨道可能已被删除）。请重新点亮某条音频轨的 ● 再录。";
        AppLog::Log ("audio record: invalid target track " + juce::String (target));
        return -1;
    }
    _last_audio_record_error.clear();

    const double sample_rate = _sample_rate.load (std::memory_order_relaxed) > 0.0
                                   ? _sample_rate.load (std::memory_order_relaxed)
                                   : 44100.0;
    const double start_beat = juce::jmax (0.0, _audio_record_start_beat.load (std::memory_order_relaxed));
    //==========================================================================
    // （用户："注意在变 BPM 时录音的适配"）：
    // 秒 → 拍**不能**用"录制当时那一个 BPM"乘 —— BPM 自动化在这段时间里变化时，
    // 真实秒数对应的拍数不是线性的（前面快后面慢，等长的 1 秒占的拍就不一样）。
    // 走 TempoCurve：拍长 = BeatAtSeconds(SecondsAt(起点) + 录制秒数) - 起点拍。
    // 这正是 none 音频片段"音头钉在起始拍线、按真实秒展开"的同一套换算。
    //==========================================================================
    const auto& record_curve = _model.GetTempoCurve();
    const double recorded_seconds = (double) length / sample_rate;
    const double record_start_seconds = record_curve.SecondsAt (start_beat);
    //==========================================================================
    // （用户："带循环录音时主录音会继续延长"）：
    // 这里的 length 是**整条采集流**（循环录音时含全部圈）。第 1 圈要落的片段
    // 只应覆盖第 1 圈，否则主片段会随着圈数一直变长（第 2 圈起本来就已经各自
    // 落到新轨了）。下面算完圈区间后用 region_lengths[0] 重算一次。
    // 非循环录音时 region_lengths[0] == length，与旧行为逐字节一致。
    //==========================================================================
    double length_beats = juce::jmax (
        0.05, record_curve.BeatAtSeconds (record_start_seconds + recorded_seconds) - start_beat);

    //==========================================================================
    // （用户："录音又没录了"）：**修正的过度拦截**。
    // 这里检测到全静音就 `return -1`（拒绝落片段）。但用户的真实反馈是
    // "录音又没录了" —— 因为他那台机器的默认输入设备（扬声器/空插孔的线路输入）
    // 本身没有信号，于是**每一次录音都被拦掉**，看起来就是"录音功能坏了"。
    // 要区分两件事：
    // · "采集/落片段链路坏了" —— 那是 bug，必须让人看见（仍然报错）；
    // · "设备没信号"        —— 那是**环境问题**，但链路是好的：
    // 必须**照常落片段**（用户能看到录音确实工作了），同时给出明确警告
    // 告诉他去哪里修（默认输入设备）。
    // 所以这里改成：**记录警告 + 继续落片段**（不再 return）。
    //==========================================================================
    // （用户："疑似录不到声音"）：**算出真实峰值并报出来**。
    // 原来一超过 1e-5 就 break，只能回答"有没有信号"；用户看到片段却听不清时，
    // 真正需要知道的是"电平到底多少 dBFS"。完整扫一遍（消息线程，几十万样本，可接受）。
    float recorded_peak = 0.0f;
    for (int i = 0; i < length; ++i)
        recorded_peak = juce::jmax (recorded_peak, std::fabs (_audio_record_ch0[(size_t) i]),
                                    std::fabs (_audio_record_ch1[(size_t) i]));
    const float peak_db = recorded_peak > 0.0f
                              ? juce::Decibels::gainToDecibels (recorded_peak, -100.0f)
                              : -100.0f;
    const bool all_silent = recorded_peak <= 1.0e-5f;
    // 一律记日志：链路是否工作、电平多少，一眼可查（"先扒现场"）。
    AppLog::Log ("audio record: captured " + juce::String (length) + " samples, peak = "
                 + juce::String (peak_db, 1) + " dBFS; input channels = "
                 + juce::String (GetDeviceInputChannelCount())
                 + (all_silent ? " [all silent, still writing the clip]" : ""));

    // ---- 写 WAV（放 %APPDATA%/August/recordings/，与导出/恢复快照同一处）----
    // 循环录音时这条采集流里可能含多圈 —— 圈边界由音频线程在采集时
    // 顺手标记（_audio_record_lap_bounds，见 RecordAudioInput）。第一圈照旧写
    // "片段本体"；第 2 圈起各写一份 take WAV，追加进片段的 take 列表。
    // 非循环录音（lap_count == 0）时圈区间 = 整段采集，与旧行为逐字节一致。
    const auto dir = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                         .getChildFile ("August").getChildFile ("recordings");
    if (! dir.exists() && ! dir.createDirectory().wasOk())
        return -1;

    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");

    // 把采集缓冲的一个区间写成 24-bit 立体声 WAV（消息线程；失败返回 false）。
    auto write_region_to_wav = [this, sample_rate] (int start_sample, int num_samples,
                                                    const juce::File& file) -> bool
    {
        std::unique_ptr<juce::FileOutputStream> stream (file.createOutputStream());
        if (stream == nullptr || ! stream->openedOk())
        {
            AppLog::Log ("audio record: cannot open file for writing: " + file.getFullPathName());
            return false;
        }

        juce::WavAudioFormat wav_format;
        std::unique_ptr<juce::AudioFormatWriter> writer (
            wav_format.createWriterFor (stream.get(),
                                        sample_rate, 2, 24, {}, 0));
        if (writer == nullptr)
        {
            AppLog::Log ("audio record: cannot create WAV writer for " + file.getFullPathName());
            return false;
        }
        stream.release();   // 成功后所有权归 writer

        const float* channels[2] = { _audio_record_ch0.data() + start_sample,
                                     _audio_record_ch1.data() + start_sample };
        if (! writer->writeFromFloatArrays (channels, 2, num_samples))
        {
            AppLog::Log ("audio record: write failed (" + file.getFullPathName() + ")");
            return false;
        }
        writer->flush();
        return true;
    };

    // 圈区间表：lap 0 = [0, b0)，lap i = [b_{i-1}, b_i)，最后一圈到 length。
    // 边界异常（越界/倒退）一律丢弃后续边界 —— 宁可少一个 take，不可写坏文件。
    const int raw_lap_count = _audio_record_loop_record.load (std::memory_order_relaxed)
                                  ? _audio_record_lap_count.load (std::memory_order_acquire)
                                  : 0;
    int region_starts[kMaxLoopRecordTakes + 1];
    int region_lengths[kMaxLoopRecordTakes + 1];
    int valid_laps = 0;
    {
        int prev = 0;
        for (int i = 0; i < raw_lap_count; ++i)
        {
            const juce::int64 b = _audio_record_lap_bounds[(size_t) i];
            if (b <= prev || b >= length)
                break;
            region_starts[valid_laps] = prev;
            region_lengths[valid_laps] = (int) (b - prev);
            ++valid_laps;
            prev = (int) b;
        }
        // 最后一圈（无边界时 = 整段采集，正是旧行为）。
        region_starts[valid_laps] = prev;
        region_lengths[valid_laps] = length - prev;
        ++valid_laps;
    }

    // 第 1 圈的片段长度只按第 1 圈的真实秒数算（见上面的注释）。
    if (raw_lap_count > 0 && region_lengths[0] > 0 && region_lengths[0] < length)
    {
        const double first_lap_seconds = (double) region_lengths[0] / sample_rate;
        length_beats = juce::jmax (
            0.05, record_curve.BeatAtSeconds (record_start_seconds + first_lap_seconds) - start_beat);
        AppLog::Log ("audio record: loop mode, first lap " + juce::String (region_lengths[0])
                     + " / " + juce::String (length) + " samples -> clip "
                     + juce::String (length_beats, 3) + " beats");
    }

    const auto file = dir.getChildFile ("audio-rec-" + stamp + ".wav");
    if (! write_region_to_wav (region_starts[0], region_lengths[0], file))
        return -1;

    // ---- 落片段 + 解码上轨（与"导入音频文件"完全同一条链路）----
    // 逐个选中的音频轨创建**相同内容**的片段（同一份 WAV）。
    _model.BeginUndoTransaction ("audio recording");
    std::vector<int> audio_targets = _record_audio_target_ids;
    if (audio_targets.empty())
        audio_targets.push_back (target);
    int clip_id = -1;
    int loop_record_takes = 0;   // 本次循环录音落下的 take 总数（诊断）
    for (const int rec_target : audio_targets)
    {
    const int target = rec_target;
    const int new_clip = _model.AddAudioClip (target, start_beat, length_beats, file);
    if (new_clip <= 0)
    {
        AppLog::Log ("audio record: AddAudioClip failed (track " + juce::String (target) + ")");
        continue;
    }
    clip_id = new_clip;

    // 录到全静音也要**如实告诉用户**（但片段已经落了，不算失败）。
    if (all_silent)
        _last_audio_record_warning =
            juce::String (u8"这段录音是**静音**的：设备已打开但没有信号。\n")
            + juce::String (u8"请到系统「声音设置」确认默认**输入**设备是麦克风 / 线路输入"
                            u8"（不是扬声器），并检查它是否被静音或被其它程序占用。");
    // （用户："疑似录不到声音"）：**录到了但电平很低**时也要说清楚。
    // 实测这类录音峰值常在 -25 dBFS 上下，回放听起来"几乎没声音"，
    // 但链路是好的 —— 直接给出电平数字与三条可操作建议，别让用户误判成"录音坏了"。
    else if (peak_db < -40.0f)
        _last_audio_record_warning =
            juce::String (u8"录到了，但**电平很低**（峰值 ") + juce::String (peak_db, 1)
            + juce::String (u8" dBFS）。\n"
                            u8"想听得清楚可以：① 提高系统「输入」音量或麦克风增益再录；"
                            u8"② 双击这个片段，用「+12 dB」按钮提升，"
                            u8"或在片段上滚轮 / 右键改「片段音量」（最高 +6 dB）；"
                            u8"③ 调高这条轨道的推子（最高 +24 dB）。");

    const double decoded_seconds = LoadAudioClip (clip_id, file.getFullPathName());
    if (decoded_seconds < 0.0)
    {
        AppLog::Log ("audio record: decode failed: " + GetLastLoadError());
        continue;
    }

    //----------------------------------------------------------------------
    // （用户："让循环录音符合直觉…第二遍开始每次新建一个轨道，把录音
    // 放到那个轨道上，防止片段重叠"）：
    // 旧实现把第 2..N 圈压成**同一个片段的 take**（全部落在同一个位置，
    // 画面上只有一格，用户完全看不出哪一圈在哪，切口也互相盖住）。
    // 现在每圈独立成一条新音频轨：轨道名沿用被录轨 + 「录音 N」，
    // 片段落在**循环区间起点**，长度按这一圈的样本数与 TempoCurve 换算。
    // 第 1 圈已经在上面落到选中轨了，所以这里从 lap = 1 开始。
    //----------------------------------------------------------------------
    for (int lap = 1; lap < valid_laps; ++lap)
    {
        if (region_lengths[lap] < 256)   // 停止刚好压线的碎圈：丢弃
            continue;
        const auto lap_file = dir.getChildFile ("audio-rec-" + stamp + "-lap"
                                                + juce::String (lap + 1) + ".wav");
        if (! write_region_to_wav (region_starts[lap], region_lengths[lap], lap_file))
            break;

        const int lap_track = _model.AddTrack (TrackType::kAudio);
        if (lap_track <= 0)
            break;
        const juce::String base_name
            = _model.GetTrack (target).getProperty (juce::Identifier ("name"), juce::String())
                  .toString();
        _model.SetTrackName (lap_track,
                             (base_name.isNotEmpty() ? base_name : juce::String (u8"音频"))
                                 + juce::String (u8" · 录音 ") + juce::String (lap + 1));

        // 每圈都从循环区间起点开始；长度 = 这一圈真实秒数换算出的拍数。
        const double lap_start_beat = _audio_record_loop_start_beat.load (std::memory_order_relaxed);
        const double lap_seconds = (double) region_lengths[lap] / sample_rate;
        const double lap_beats = juce::jmax (
            0.05, record_curve.BeatAtSeconds (record_curve.SecondsAt (lap_start_beat) + lap_seconds)
                      - lap_start_beat);

        const int lap_clip = _model.AddAudioClip (lap_track, lap_start_beat, lap_beats, lap_file);
        if (lap_clip <= 0)
        {
            AppLog::Log ("audio record: loop lap " + juce::String (lap + 1)
                         + " AddAudioClip failed on track " + juce::String (lap_track));
            continue;
        }
        if (LoadAudioClip (lap_clip, lap_file.getFullPathName()) < 0.0)
        {
            AppLog::Log ("audio record: loop lap decode failed: " + GetLastLoadError());
            continue;
        }
        ++loop_record_takes;
        AppLog::Log ("audio record: loop lap " + juce::String (lap + 1) + " -> track "
                     + juce::String (lap_track) + " clip " + juce::String (lap_clip));
    }
    if (loop_record_takes > 0)
    {
        const juce::String lap_info
            = juce::String (u8"循环录音：共 ") + juce::String (loop_record_takes + 1)
              + juce::String (u8" 圈；第 2 圈起各占一条新轨（同一位置叠放会互相遮挡）。");
        _last_audio_record_warning = _last_audio_record_warning.isEmpty()
                                         ? lap_info
                                         : (_last_audio_record_warning + "\n" + lap_info);
    }

    _last_recorded_clip_id.store (clip_id, std::memory_order_relaxed);
    _record_result_serial.fetch_add (1, std::memory_order_relaxed);
    AppLog::Log ("audio record: captured " + juce::String (length) + " samples -> clip "
                 + juce::String (clip_id) + " on track " + juce::String (target)
                 + (loop_record_takes > 0
                        ? " (" + juce::String (loop_record_takes) + " loop takes)"
                        : "")
                 + (DidAudioRecordOverflow() ? " (OVERFLOW: buffer was full)" : ""));
    }   // 逐音频目标循环结束

    // 复位，允许下一次录制。
    _record_is_audio = false;
    _audio_record_enabled.store (false, std::memory_order_relaxed);
    _audio_record_started.store (false, std::memory_order_relaxed);
    _audio_record_pos = 0;
    _audio_record_length.store (0, std::memory_order_relaxed);
    // 循环录音状态复位 + 诊断计数（非循环录音 = 0，语义不变）。
    _audio_record_loop_record.store (false, std::memory_order_relaxed);
    _audio_record_lap_count.store (0, std::memory_order_relaxed);
    _last_loop_record_takes.store (loop_record_takes, std::memory_order_relaxed);
    return clip_id;   // 最后一个成功落下的片段（循环里已逐轨创建）
}

//==============================================================================
// 多 take 应用 / 升格（消息线程）。
// 两者都是"先解码验证，再改模型"—— 解码失败时不做任何改动，用户可重试。
//==============================================================================
juce::String AudioEngine::ApplyClipTake (int clip_id, int take_index)
{
    // take_index < 0 = 回到主音频（片段本体）：解码本体文件，再把 activeTake 置 -1。
    // 早期版本这里直接查 takePaths，-1 会被判成"越界"，用户在菜单里点「主音频」
    // 就再也回不去了（只能存盘重开）。
    juce::String path;
    if (take_index < 0)
        path = _model.GetClip (clip_id).getProperty (kPropClipFilePath).toString();
    else
        path = _model.GetClipTakePath (clip_id, take_index);
    if (path.isEmpty())
        return juce::String (u8"没有这个 take：编号越界，或该片段不是循环录音产生的多 take 片段。");
    if (LoadAudioClip (clip_id, path) < 0.0)
        return juce::String (u8"take 音频读取失败：") + GetLastLoadError();
    _model.SetClipActiveTake (clip_id, take_index);
    AppLog::Log ("clip take: clip " + juce::String (clip_id) + " -> take "
                 + juce::String (take_index) + " (" + path + ")");
    return {};
}

juce::String AudioEngine::CommitClipTake (int clip_id, int take_index)
{
    const juce::String path = _model.GetClipTakePath (clip_id, take_index);
    if (path.isEmpty())
        return juce::String (u8"没有这个 take：编号越界，或该片段不是循环录音产生的多 take 片段。");
    const double decoded_seconds = LoadAudioClip (clip_id, path);
    if (decoded_seconds < 0.0)
        return juce::String (u8"take 音频读取失败：") + GetLastLoadError();

    const juce::String err = _model.CommitTake (clip_id, take_index);
    if (! err.isEmpty())
        return err;

    // 升格后按 take 的实际时长修正片段长度（与工程加载的解码修正同一换算：
    // 用片段起点所在段的速度，有速度标记时不是常量 BPM）。
    // 音频鼓机片段的长度是格子循环长度，不能被源采样时长截短。
    const auto clip = _model.GetClip (clip_id);
    if (clip.isValid() && ! _model.IsDrumClip (clip_id))
    {
        const double start_beat = (double) clip.getProperty (juce::Identifier ("startBeat"), 0.0);
        _model.SetClipLengthBeats (clip_id,
                                   _model.BeatsForSecondsAtBeat (start_beat, decoded_seconds), false);
    }
    AppLog::Log ("clip take: clip " + juce::String (clip_id) + " committed take "
                 + juce::String (take_index) + " (" + path + ")");
    return {};
}

// 解析"本次要录到哪一轨"（消息线程）。
// 优先当前 MIDI 输入目标（若它已 armed），否则兜底到第一支 armed 的乐器轨 ——
// 这样"点亮 ● 就能录"，不必先点轨道选中它（点 ● 不会选中轨道）。
int AudioEngine::GetRecordTargetTrack() const
{
    // 录制目标 = UI 选中的乐器轨（开始录音时注入）；空列表回退旧逻辑。
    if (! _record_midi_target_ids.empty())
        return _record_midi_target_ids.front();
    const int target = _midi_input_target_track.load (std::memory_order_relaxed);
    if (target > 0 && _model.IsTrackArmed (target))
        return target;
    return _model.GetFirstArmedInstrumentTrackId();
}

void AudioEngine::SetRecordEnabled (bool enabled)
{
    if (enabled)
    {
        // 上一段必须先排空才能复用缓冲（排空只差一个音频块，通常已经好了）。
        if (! _record_flushed.load (std::memory_order_acquire))
        {
            _record_start_pending = true;
            StopRecording();       // 让音频线程收尾，然后由延迟重试把录制开起来
            ScheduleRecordRetry();
            AppLog::Log ("record: start deferred (previous take not flushed yet)");
            return;
        }

        //==========================================================================
        // 先决定这次"录什么" —— **armed 的是音频轨就录音频**，否则录 MIDI。
        // 这样 UI 不需要第二个按钮（与主流 DAW 一致：点亮的轨道类型决定录什么）。
        // 音频录制没有"排空"阶段（样本在回调里已经写完），所以直接置 _record_flushed。
        //==========================================================================
        const int audio_target = GetAudioRecordTargetTrack();
        _record_is_audio = audio_target > 0;
        if (_record_is_audio)
        {
            _audio_record_target_track.store (audio_target, std::memory_order_relaxed);
            _audio_record_target_armed.store (true, std::memory_order_relaxed);
            // 关掉 MIDI 采集的门控（两条路不能同时采）。
            _record_target_track.store (0, std::memory_order_relaxed);
            _record_target_armed.store (false, std::memory_order_relaxed);
            _audio_record_started.store (false, std::memory_order_relaxed);
            _audio_record_start_beat.store (0.0, std::memory_order_relaxed);
            _audio_record_length.store (0, std::memory_order_relaxed);
            _audio_record_overflow.store (false, std::memory_order_relaxed);
            _audio_record_pos = 0;

            //------------------------------------------------------------------
            // 循环录音快照（本次录制期间冻结，用户中途改循环区不影响）。
            // 与下方 MIDI 采集的循环快照同一来源与优先级（用户循环区 > 常驻循环区）；
            // 这些写入发生在 _audio_record_enabled 置 true（release）之前，
            // 音频线程以 acquire 读它，可见性由同一对内存序保证。
            //------------------------------------------------------------------
            _audio_record_lap_count.store (0, std::memory_order_relaxed);
            // （用户："不用选择循环录音，在时间轴搞好循环区间，点击录音
            // 就是循环录"）：循环录音**不再需要一个独立开关** —— 只要时间轴上有
            // 循环区间（用户循环 / 选区循环任一），录音就按圈切。
            // 旧实现要求 _loop_record_enabled 也开着，菜单里那个开关用户根本
            // 想不到要去找，于是"设好循环区点录音"永远只录一圈。
            const bool audio_user_loop = _user_loop_enabled.load (std::memory_order_relaxed);
            const bool audio_region_loop = _loop_region_enabled.load (std::memory_order_acquire);
            if (audio_user_loop || audio_region_loop)
            {
                _audio_record_loop_record.store (true, std::memory_order_relaxed);
                if (audio_user_loop)
                {
                    const double s = _user_loop_start.load (std::memory_order_relaxed);
                    _audio_record_loop_start_beat.store (s, std::memory_order_relaxed);
                    _audio_record_loop_end_beat.store (
                        s + juce::jmax (0.25, _user_loop_length.load (std::memory_order_relaxed)),
                        std::memory_order_relaxed);
                }
                else
                {
                    _audio_record_loop_start_beat.store (
                        _loop_region_start.load (std::memory_order_relaxed),
                        std::memory_order_relaxed);
                    _audio_record_loop_end_beat.store (
                        _loop_region_end.load (std::memory_order_relaxed),
                        std::memory_order_relaxed);
                }
            }
            else
            {
                // 非循环录音：单 take，行为与以来完全一致。
                _audio_record_loop_record.store (false, std::memory_order_relaxed);
                _audio_record_loop_start_beat.store (0.0, std::memory_order_relaxed);
                _audio_record_loop_end_beat.store (0.0, std::memory_order_relaxed);
            }

            _record_was_active = false;
            _record_start_pending = false;
            _record_flushed.store (true, std::memory_order_relaxed);
            _audio_record_enabled.store (true, std::memory_order_release);
            AppLog::Log ("record: ARMED FOR AUDIO on track " + juce::String (audio_target));
            // 不再与 MIDI 采集互斥 —— 两类目标都选了就边录 MIDI 边录音
            //（音频采样在音频回调、MIDI 事件在输入链路，写的是不同的缓冲）。
            if (_record_midi_target_ids.empty())
                return;
        }

        // 冻结本次录制的目标轨与循环区间（录制期间用户改选区/循环不影响本次）。
        // 目标 = armed 的那一轨（见 GetRecordTargetTrack），并把它同时设为 MIDI 输入
        // 目标 —— 采集门控要求"实时投递的轨道 == 录制目标"，否则录不到东西；
        // 顺带这也符合直觉：录哪一轨，弹奏就监听哪一轨。
        const int target = GetRecordTargetTrack();
        if (target <= 0)
        {
            AppLog::Log ("record: no selected instrument track - MIDI capture off (audio-only take)");
            return;
        }
        _record_target_track.store (target, std::memory_order_relaxed);
        _record_target_armed.store (true, std::memory_order_relaxed);   // 选中即目标，无需 armed
        if (target > 0)
            _midi_input_target_track.store (target, std::memory_order_relaxed);
        RefreshRecordTargetArmed();

        const bool user_loop = _user_loop_enabled.load (std::memory_order_relaxed);
        const bool region_loop = _loop_region_enabled.load (std::memory_order_acquire);
        if (user_loop)
        {
            _record_loop_active = true;
            _record_loop_start = _user_loop_start.load (std::memory_order_relaxed);
            _record_loop_end = _record_loop_start
                             + juce::jmax (0.25, _user_loop_length.load (std::memory_order_relaxed));
        }
        else if (region_loop)
        {
            _record_loop_active = true;
            _record_loop_start = _loop_region_start.load (std::memory_order_relaxed);
            _record_loop_end = _loop_region_end.load (std::memory_order_relaxed);
        }
        else
        {
            _record_loop_active = false;
            _record_loop_start = 0.0;
            _record_loop_end = 0.0;
        }

        // 清空缓冲与音频线程私有状态（此时 _record_enabled 还是 false，音频线程不碰它们）。
        _record_note_count.store (0, std::memory_order_relaxed);
        _record_block_count.store (0, std::memory_order_relaxed);
        _record_overflow.store (false, std::memory_order_relaxed);
        _record_sample_pos = 0;
        for (auto& open : _record_open_notes)
            open.active = false;
        _record_was_active = false;
        _record_flushed.store (false, std::memory_order_relaxed);
        _record_start_pending = false;

        // release：上面所有写入（含循环快照）必须对音频线程可见后才允许采集。
        _record_enabled.store (true, std::memory_order_release);
        AppLog::Log ("record: armed on track " + juce::String (target)
                     + (_record_target_armed.load (std::memory_order_relaxed)
                            ? "" : " (NOT armed - nothing will be captured)"));
        return;
    }

    StopRecording();
}

void AudioEngine::StopRecording()
{
    //==========================================================================
    // （用户报告"录音根本无效"——**真因就在这三行**）：
    // 的音频录制分支只置位了 `_audio_record_enabled`，**没有**置位
    // `_record_enabled`（那是 MIDI 采集的门控，两条路互斥）。而这里的守卫只看
    // `_record_enabled` —— 于是"停止录音"在音频分支里**直接 return**：
    // · 不写 WAV；· 不 AddAudioClip；· 不调度落片段重试。
    // 用户侧看到的就是"按了录音、唱了半天、一点反应都没有"，日志里只有
    // `ARMED FOR AUDIO`、永远没有 `stop requested` / `captured`（实测如此）。
    // 修法：守卫 = 两条路**都**关着才算"没在录"。
    //==========================================================================
    if (! _record_enabled.load (std::memory_order_relaxed)
        && ! _audio_record_enabled.load (std::memory_order_relaxed))
    {
        _record_start_pending = false;
        return;
    }

    const bool midi_was_enabled = _record_enabled.load (std::memory_order_relaxed);
    _record_enabled.store (false, std::memory_order_release);
    _audio_record_enabled.store (false, std::memory_order_relaxed);

    //==========================================================================
    // 音频录制**同步落片段**，不走 120ms 的异步重试。
    // MIDI 录制必须等音频线程"排空"（还按着的音符要收尾），所以走
    // ScheduleRecordRetry 延迟重试 —— 那个异步环节对它是必需的。
    // 音频录制没有这个需求：样本在回调里早就写完了，停止的这一刻数据就是完整的。
    // 走异步反而有两个坏处：
    // · 用户按停止到片段出现之间有 120ms 的"什么都没发生"（正是"没反应"的观感）；
    // · 多一个异步环节就多一类 bug（消息循环没跑 / 引擎已析构…）。
    // 所以这里直接调 FinalizeAudioRecording()：停止即出结果。
    //==========================================================================
    if (_record_is_audio)
    {
        _record_flushed.store (true, std::memory_order_release);
        AppLog::Log ("record: stop requested (audio, " + juce::String (_audio_record_length.load (
                         std::memory_order_acquire)) + " samples captured)");
        FinalizeAudioRecording();
        // MIDI+音频同录时，MIDI 的收尾（排空 + 落片段）也要跑。
        if (midi_was_enabled && ! _record_midi_target_ids.empty())
            ScheduleRecordRetry();
        return;
    }

    AppLog::Log ("record: stop requested (notes so far: "
                 + juce::String (_record_note_count.load (std::memory_order_relaxed)) + ")");
    ScheduleRecordRetry();
}

void AudioEngine::ScheduleRecordRetry()
{
    // 音频块约 10ms 一块，120ms 足够排空；没排空就再等一次。
    if (_record_retry_alive == nullptr)
        _record_retry_alive = std::make_shared<std::atomic<bool>> (true);
    const auto alive = _record_retry_alive;
    juce::Timer::callAfterDelay (120, [this, alive]
    {
        if (! alive->load())
            return;   // 引擎已析构：回调不得再碰 this
        RecordRetryTick();
    });
}

void AudioEngine::RecordRetryTick()
{
    // ① 有"待开始"的录制：等上一段排空后再开。
    if (_record_start_pending)
    {
        if (_record_flushed.load (std::memory_order_acquire))
            SetRecordEnabled (true);
        else
            ScheduleRecordRetry();
        return;
    }

    // ② 停止后落片段：未排空则再等一次（排空后 FinalizeRecording 会返回 >= 0）。
    if (! _record_flushed.load (std::memory_order_acquire))
    {
        ScheduleRecordRetry();
        return;
    }

    FinalizeRecording();
}

int AudioEngine::FinalizeRecording()
{
    // 音频录制已在 StopRecording 里同步落片段（这条路径只收 MIDI）——
    // 旧实现"音频优先早退"会在 MIDI+音频同录时把 MIDI 收尾吞掉。

    if (! _record_flushed.load (std::memory_order_acquire))
        return -1;   // 音频线程还没收尾（可能仍有音符在响）

    const int note_count = _record_note_count.load (std::memory_order_acquire);
    const int block_count = _record_block_count.load (std::memory_order_acquire);
    const int target = _record_target_track.load (std::memory_order_relaxed);
    if (note_count <= 0 || block_count <= 0 || target <= 0)
        return -1;
    if (! _model.GetTrack (target).isValid())
        return -1;

    //--------------------------------------------------------------------------
    // 采样位置 -> 拍位置：在"每块一条"的标记之间线性插值。
    // 这样 BPM 自动化时也准；循环回绕由插值后的折返处理。
    //--------------------------------------------------------------------------
    auto sample_to_beat = [this, block_count] (juce::int64 sample) -> double
    {
        int lo = 0;
        int hi = block_count - 1;
        int idx = 0;
        while (lo <= hi)
        {
            const int mid = (lo + hi) / 2;
            if (_record_blocks[(size_t) mid].sample_pos <= sample) { idx = mid; lo = mid + 1; }
            else                                                   { hi = mid - 1; }
        }

        const auto& mark = _record_blocks[(size_t) idx];
        double beats_per_sample = 0.0;
        if (idx + 1 < block_count)
        {
            const auto& next = _record_blocks[(size_t) (idx + 1)];
            const juce::int64 span = next.sample_pos - mark.sample_pos;
            const double dbeat = next.beat_pos - mark.beat_pos;
            // 只信"正常前进"的斜率；回绕块（dbeat < 0）与坏值走 BPM 折算。
            if (span > 0 && dbeat >= 0.0 && dbeat < 4.0)
                beats_per_sample = dbeat / (double) span;
        }
        if (! (beats_per_sample > 0.0))
        {
            const double sr = _sample_rate.load (std::memory_order_relaxed);
            const double bpm = juce::jmax (1.0, _render_bpm.load (std::memory_order_relaxed));
            beats_per_sample = (sr > 0.0) ? bpm / 60.0 / sr : 0.0;
        }

        double beat = mark.beat_pos + (double) (sample - mark.sample_pos) * beats_per_sample;

        // 循环回绕：块标记是"回绕后"的播放头位置，插值可能越过循环尾 —— 折回区内。
        if (_record_loop_active && _record_loop_end > _record_loop_start + 1.0e-6)
        {
            const double span = _record_loop_end - _record_loop_start;
            if (beat >= _record_loop_end)
                beat = _record_loop_start + std::fmod (beat - _record_loop_start, span);
            else if (beat < _record_loop_start)
                beat = _record_loop_start;
        }
        return beat;
    };

    // 逐音符换算成拍；同时求整个采集内容的拍范围（决定片段起止）。
    // （用户 P0-1："MIDI 循环录音仍各圈合并"）：
    // 音频已经"每圈一条新轨"，MIDI 也要一样。
    // 判圈**不能**用"未折返的拍位置"去 floor —— `_record_blocks[].beat_pos` 存的是
    // **回绕后**的播放头，回绕那一块的插值斜率是负的（被下面的兜底改成 BPM 折算），
    // 拿它算圈数会算错。这里改用"回绕发生在哪个采样位置"这个事实来判：
    // · 扫一遍块标记，`beat_pos` 变小 = 刚刚回绕，记下该块的 sample_pos；
    // · 音符的圈号 = 落在它之前的回绕次数（0 = 第 1 圈）；
    // · 圈内位置 = 折返后的拍（sample_to_beat 已经折好）− 循环起点。
    // 这样与音频侧"按圈切"用的是同一个物理事实，不依赖 BPM 是否恒定。
    const bool loop_split = _record_loop_active
                            && _record_loop_end > _record_loop_start + 1.0e-6;
    const double loop_span = loop_split ? (_record_loop_end - _record_loop_start) : 0.0;

    std::vector<juce::int64> wrap_samples;
    if (loop_split)
    {
        for (int i = 1; i < block_count; ++i)
            if (_record_blocks[(size_t) i].beat_pos
                < _record_blocks[(size_t) (i - 1)].beat_pos - 1.0e-9)
                wrap_samples.push_back (_record_blocks[(size_t) i].sample_pos);
    }

    struct ConvertedNote
    {
        int pitch;
        double start_beat;     // 绝对拍（已按循环折返）—— 合并模式与 pattern 内嵌用
        double local_start;    // 圈内相对拍 —— 分圈模式（每圈一条轨）用
        double length_beats;
        double velocity;
        int lap;               // 第几圈（0 = 第 1 圈）
    };
    std::vector<ConvertedNote> converted;
    converted.reserve ((size_t) note_count);

    double first_beat = 1.0e30;
    double last_beat = -1.0e30;

    for (int i = 0; i < note_count; ++i)
    {
        const auto& note = _record_notes[(size_t) i];
        const double start_beat = sample_to_beat (note.start_sample);
        const double end_beat = sample_to_beat (note.start_sample + note.length_samples);
        double length_beats = end_beat - start_beat;

        // 跨回绕点的长音符：插值出来的长度会是负的 —— 夹到循环尾。
        if (length_beats <= 0.0 && _record_loop_active)
            length_beats = juce::jmax (0.0625, _record_loop_end - start_beat);
        if (! (length_beats > 0.0))
            length_beats = 0.0625;

        ConvertedNote out;
        out.pitch = (int) note.pitch;
        out.length_beats = length_beats;
        out.velocity = (double) note.velocity / 127.0;
        out.start_beat = start_beat;
        out.local_start = loop_split ? juce::jlimit (0.0, loop_span, start_beat - _record_loop_start)
                                     : start_beat;
        out.lap = 0;
        if (loop_split)
        {
            // 位于 note.start_sample 之前的回绕次数 = 圈号。
            out.lap = (int) (std::upper_bound (wrap_samples.begin(), wrap_samples.end(),
                                               note.start_sample)
                             - wrap_samples.begin());
        }
        converted.push_back (out);

        first_beat = juce::jmin (first_beat, start_beat);
        last_beat = juce::jmax (last_beat, start_beat + length_beats);
    }

    if (converted.empty())
        return -1;

    //--------------------------------------------------------------------------
    // 片段区间：循环录制 -> 正好覆盖循环区（后续回绕叠录都在同一片段里）；
    // 线性录制 -> 从第一个音符起、到最后一个音符结束。
    //--------------------------------------------------------------------------
    double clip_start = 0.0;
    double clip_length = 0.0;
    if (_record_loop_active && _record_loop_end > _record_loop_start + 1.0e-6)
    {
        clip_start = _record_loop_start;
        clip_length = _record_loop_end - _record_loop_start;
    }
    else
    {
        clip_start = first_beat;
        clip_length = juce::jmax (1.0, last_beat - clip_start);
    }

    // 落片段（一次撤销组：整段录音可一步撤销）。
    _model.BeginUndoTransaction ("MIDI recording");

    //==========================================================================
    // d（用户："pattern 内部轨道也要能录制"）：
    // target 可能是 pattern 内的嵌套乐器轨 —— 那种轨道不在主树里，
    // AddMIDIClip(track_id) 会直接返回 -1（录制"看起来没反应"）。
    // 改走 AddMIDIClipToPattern，并把时间换算到 **pattern 片段内部坐标**
    //（pattern 内片段用相对 pattern 起点的拍位，且长度不超过一个循环）。
    //==========================================================================
    //==========================================================================
    // （用户："允许多个同类型同时录制，只是录到的东西是相同的而已"）：
    // 逐个目标轨创建**相同内容**的片段（同一份 converted 音符表，逐轨落盘）。
    //==========================================================================
    std::vector<int> midi_targets = _record_midi_target_ids;
    if (midi_targets.empty())
        midi_targets.push_back (target);

    int max_lap = 0;
    for (const auto& note : converted)
        max_lap = juce::jmax (max_lap, note.lap);

    // 某一圈的音符写进 clip_id（clip_len = 该片段长度，坐标系 = 圈内相对拍）。
    auto write_notes_of_lap = [&] (int clip_id, int lap, double clip_len, bool use_local) -> int
    {
        int written = 0;
        for (const auto& note : converted)
        {
            if (note.lap != lap)
                continue;
            double rel_start = use_local ? note.local_start : (note.start_beat - clip_start);
            // 归入片段范围（循环叠录/回绕残差的双保险）。
            while (rel_start < 0.0)
                rel_start += clip_len;
            if (rel_start >= clip_len)
                rel_start = std::fmod (rel_start, clip_len);

            const double max_len = clip_len - rel_start;
            const double len = juce::jlimit (0.015625, juce::jmax (0.015625, max_len),
                                             note.length_beats);
            _model.AddNote (clip_id, note.pitch, rel_start, len, note.velocity);
            ++written;
        }
        return written;
    };

    int last_clip = -1;
    int added = 0;
    for (const int rec_target : midi_targets)
    {
    const int target = rec_target;
    if (! _model.GetTrackAnywhere (target).isValid())
        continue;
    int clip_id = -1;
    if (const int pattern_clip = _model.GetPatternClipOfTrack (target); pattern_clip > 0)
    {
        const auto p_clip = _model.GetClip (pattern_clip);
        const double p_start = p_clip.isValid()
                                   ? (double) p_clip.getProperty (juce::Identifier ("startBeat"), 0.0)
                                   : 0.0;
        const double loop_length = _model.GetPatternLoopLength (pattern_clip);
        double local_start = clip_start - p_start;
        if (loop_length > 1.0e-6)
        {
            while (local_start < 0.0)
                local_start += loop_length;
            local_start = std::fmod (local_start, loop_length);
        }
        else
            local_start = juce::jmax (0.0, local_start);
        const double local_length = loop_length > 1.0e-6
                                        ? juce::jmin (clip_length, juce::jmax (0.25, loop_length - local_start))
                                        : clip_length;
        clip_id = _model.AddMIDIClipToPattern (pattern_clip, target, local_start, local_length);
        if (clip_id > 0)
        {
            clip_start = local_start;      // 后面写音符用同一坐标系
            clip_length = local_length;
        }
    }
    else
    {
        clip_id = _model.AddMIDIClip (target, clip_start, clip_length);
    }
    if (clip_id < 0)
        continue;   // 该目标落片段失败（如轨道刚被删）—— 其余目标照常

    // 分圈模式下，目标轨只拿第 1 圈（其余圈由下面的"每圈一条新轨"接手）。
    // pattern 内嵌轨道不分圈（它只有一条时间线），仍然全并进一个片段。
    const bool merged = ! loop_split || _model.GetPatternClipOfTrack (target) > 0;
    if (merged)
        added += write_notes_of_lap (clip_id, 0, clip_length, false);
    else
        added += write_notes_of_lap (clip_id, 0, clip_length, true);

    last_clip = clip_id;
    }   // 逐目标落片段循环结束

    //==========================================================================
    // （用户 P0-1）：第 2 圈起**每圈一条新轨**，与音频录音一致。
    // · 新轨 = 源轨的完整复制（节点图/乐器/效果器都在），只是没有片段；
    // · 片段落在循环起点、长度 = 一圈；音符按圈内相对拍写入；
    // · 名字沿用音频那套「原名 · 录音 N」。
    // 选中多个目标轨时，每一圈给**每个目标**各复制一条（内容相同，与一致）。
    //==========================================================================
    if (loop_split && max_lap >= 1)
    {
        for (int lap = 1; lap <= max_lap; ++lap)
        {
            for (const int rec_target : midi_targets)
            {
                const auto src_track = _model.GetTrack (rec_target);
                if (! src_track.isValid())
                    continue;
                const juce::String base_name = src_track.getProperty (juce::Identifier ("name")).toString();
                const int lap_track = _model.AddTrackCopyWithoutClips (
                    rec_target, base_name + juce::String (u8" · 录音 ") + juce::String (lap + 1));
                if (lap_track <= 0)
                {
                    AppLog::Log ("record: MIDI lap " + juce::String (lap + 1)
                                 + " could not create a copy of track "
                                 + juce::String (rec_target));
                    continue;
                }
                const int lap_clip = _model.AddMIDIClip (lap_track, _record_loop_start, loop_span);
                if (lap_clip < 0)
                    continue;
                added += write_notes_of_lap (lap_clip, lap, loop_span, true);
                last_clip = lap_clip;
                AppLog::Log ("record: MIDI lap " + juce::String (lap + 1) + " -> track "
                             + juce::String (lap_track) + " clip " + juce::String (lap_clip));
            }
        }
    }

    if (last_clip <= 0)
        return -1;

    // 复位采集缓冲（下一次录制可立即开始）。
    _record_note_count.store (0, std::memory_order_relaxed);
    _record_block_count.store (0, std::memory_order_relaxed);
    _record_overflow.store (false, std::memory_order_relaxed);
    _last_recorded_clip_id.store (last_clip, std::memory_order_relaxed);
    _record_result_serial.fetch_add (1, std::memory_order_relaxed);

    AppLog::Log ("record: finalized " + juce::String (added) + " note(s) into "
                 + juce::String ((int) midi_targets.size()) + " clip(s); last clip "
                 + juce::String (last_clip) + " [" + juce::String (clip_start, 3) + " .. "
                 + juce::String (clip_start + clip_length, 3) + " beats]");
    return last_clip;
}

//==============================================================================
// e：MIDI 捕获（消息线程）。
// "即使没有按录音键也在后台持续记录，事后一键把刚才弹的乐句回收成片段"。
// 与正式录制完全解耦：不读 _record_notes / _record_blocks、不改 _record_enabled、
// 不动 _record_flushed，所以**正在进行的正式录音不受影响**（代理调研里指出的
// 单例缓冲互抢问题在这里被彻底绕开）。
// 线程：音频/MIDI 线程只写环形（见 PushRawMidi）；本函数只在消息线程被调用，
// 读快照时用 seq 双校验（写侧先置 0、填数据、再 release-store 序号），
// 因此并发写时也不会拿到半写的槽。
//==============================================================================
int AudioEngine::GetCaptureBufferEventCount() const noexcept
{
    // 统计最近一圈里 seq 有效的槽数（诊断/探针用；不是精确计数）。
    const auto w = _capture_write.load (std::memory_order_acquire);
    int count = 0;
    const juce::uint64 first = w > (juce::uint64) kCaptureCapacity
                                   ? w - (juce::uint64) kCaptureCapacity : 0;
    for (juce::uint64 n = first; n < w; ++n)
    {
        auto& slot = _capture_ring[(size_t) (n & (juce::uint64) (kCaptureCapacity - 1))];
        if (slot.seq.load (std::memory_order_acquire) == (juce::uint32) (n + 1))
            ++count;
    }
    return count;
}

int AudioEngine::CaptureRecentMidi (int target_track, double window_seconds)
{
    _last_captured_note_count.store (0, std::memory_order_relaxed);
    if (_capture_ring == nullptr || target_track <= 0)
        return -1;
    if (! _model.GetTrackAnywhere (target_track).isValid())
        return -1;

    const double now_ms = juce::Time::getMillisecondCounterHiRes();
    const double win_ms = juce::jlimit (1.0, 600.0, window_seconds) * 1000.0;
    const double from_ms = now_ms - win_ms;

    // ---- ① 快照：从最新往前扫最近一圈，只接受窗口内且 seq 前后一致的槽 ----
    struct RawEvent { double t; int pitch; int velocity; bool on; };
    std::vector<RawEvent> raw;
    const auto w = _capture_write.load (std::memory_order_acquire);
    const juce::uint64 first = w > (juce::uint64) kCaptureCapacity
                                   ? w - (juce::uint64) kCaptureCapacity : 0;
    for (juce::uint64 n = w; n > first; --n)
    {
        const juce::uint64 idx = n - 1;
        auto& slot = _capture_ring[(size_t) (idx & (juce::uint64) (kCaptureCapacity - 1))];
        const auto seq = slot.seq.load (std::memory_order_acquire);
        if (seq != (juce::uint32) (idx + 1))
            continue;                                  // 半写 / 已被覆盖
        const double t = slot.time_ms;
        const int pitch = slot.pitch;
        const int velocity = slot.velocity;
        const bool on = slot.note_on;
        if (slot.seq.load (std::memory_order_acquire) != seq)
            continue;                                  // 读期间被覆盖，丢弃
        if (t < from_ms || t > now_ms + 50.0)
            break;                                     // 按时间倒序，超出窗口即可停
        raw.push_back ({ t, pitch, velocity, on });
    }
    std::reverse (raw.begin(), raw.end());            // 还原成时间正序
    if (raw.empty())
        return -1;

    // ---- ② 配对 NoteOn/NoteOff -> (pitch, start, length, velocity) ----
    struct CapNote { int pitch; double start_ms; double end_ms; double velocity; };
    std::vector<CapNote> notes;
    struct Open { bool active = false; double t = 0.0; int velocity = 0; };
    Open open[128];
    for (const auto& e : raw)
    {
        if (e.pitch < 0 || e.pitch > 127)
            continue;
        if (e.on)
        {
            if (open[e.pitch].active)                 // 重复按下：先收掉前一个
                notes.push_back ({ e.pitch, open[e.pitch].t, e.t,
                                   (double) open[e.pitch].velocity / 127.0 });
            open[e.pitch] = { true, e.t, e.velocity };
        }
        else if (open[e.pitch].active)
        {
            notes.push_back ({ e.pitch, open[e.pitch].t, e.t,
                               (double) open[e.pitch].velocity / 127.0 });
            open[e.pitch].active = false;
        }
    }
    // 还按着的键：按"捕获时刻"收尾（给个最短 1/16 拍的占位长度，换算见下）。
    for (int p = 0; p < 128; ++p)
        if (open[p].active)
            notes.push_back ({ p, open[p].t, now_ms, (double) open[p].velocity / 127.0 });
    if (notes.empty())
        return -1;

    // ---- ③ 时间 -> 拍：以这段乐句的第一个音符为 0，按当前 BPM 换算 ----
    const double bpm = juce::jmax (1.0, _model.GetRenderBpm());
    const double beats_per_ms = bpm / 60000.0;
    // ★ 用配对后音符的最早起点，而不是 raw.front()：窗口前缘可能有一个
    // 孤立的 NoteOff（按键从窗口外开始），它会把整段乐句无谓地右移。
    double t0 = raw.front().t;
    for (const auto& n : notes)
        t0 = juce::jmin (t0, n.start_ms);

    // 片段落点 = 当前播放头（没在播放就是 0）；pattern 内轨要换算到 pattern 内部坐标。
    double clip_start = _playhead_beats.load (std::memory_order_relaxed);
    if (! (clip_start >= 0.0) || clip_start > 1.0e6)
        clip_start = 0.0;
    double max_end_beat = 0.0;
    for (const auto& n : notes)
        max_end_beat = juce::jmax (max_end_beat,
                                   (n.end_ms - t0) * beats_per_ms);
    const double clip_length = juce::jmax (1.0, std::ceil (max_end_beat + 0.25));

    _model.BeginUndoTransaction ("capture MIDI");
    int clip_id = -1;
    if (const int pattern_clip = _model.GetPatternClipOfTrack (target_track); pattern_clip > 0)
    {
        const auto p_clip = _model.GetClip (pattern_clip);
        const double p_start = p_clip.isValid()
            ? (double) p_clip.getProperty (juce::Identifier ("startBeat"), 0.0) : 0.0;
        const double loop_length = _model.GetPatternLoopLength (pattern_clip);
        double local_start = clip_start - p_start;
        if (loop_length > 1.0e-6)
        {
            while (local_start < 0.0)
                local_start += loop_length;
            local_start = std::fmod (local_start, loop_length);
        }
        else
            local_start = juce::jmax (0.0, local_start);
        const double local_length = loop_length > 1.0e-6
            ? juce::jmin (clip_length, juce::jmax (0.25, loop_length - local_start))
            : clip_length;
        clip_id = _model.AddMIDIClipToPattern (pattern_clip, target_track,
                                               local_start, local_length);
        if (clip_id > 0)
        {
            clip_start = local_start;
        }
    }
    else
    {
        clip_id = _model.AddMIDIClip (target_track, clip_start, clip_length);
    }
    if (clip_id < 0)
        return -1;

    int added = 0;
    for (const auto& n : notes)
    {
        const double rel_start = (n.start_ms - t0) * beats_per_ms;
        const double len = juce::jmax (0.015625,
                                       (n.end_ms - n.start_ms) * beats_per_ms);
        _model.AddNote (clip_id, n.pitch, rel_start, len,
                        juce::jlimit (0.0, 1.0, n.velocity));
        ++added;
    }

    _last_captured_note_count.store (added, std::memory_order_relaxed);
    AppLog::Log ("capture MIDI: " + juce::String (added) + " note(s) into clip "
                 + juce::String (clip_id) + " on track " + juce::String (target_track));
    return clip_id;
}


//==============================================================================
// 音频线程：节拍器 click（直接叠加在设备输出上，不进图、不进导出）
//==============================================================================
void AudioEngine::RenderMetronome (float* const* output_channel_data, int num_output_channels,
                                   int num_samples, double block_start_beat,
                                   bool counting_in) noexcept
{
    const bool enabled = _metronome_enabled.load (std::memory_order_relaxed);
    const int count_in_left = _count_in_beats_left.load (std::memory_order_relaxed);
    if (! enabled || num_samples <= 0 || num_output_channels <= 0)
    {
        // 关掉时复位，避免下次打开时从半截 click 开始响。
        _metronome_click_samples_left = 0;
        _metronome_last_beat = -1.0;
        return;
    }

    // 消息线程请求"重新对齐拍点"（预备拍开始/设备重开）时在这里生效：
    // _metronome_last_beat 是音频线程私有状态，只能由音频线程写。
    if (_metronome_reset_requested.exchange (false, std::memory_order_relaxed))
    {
        // "-1 拍" = 让第一个 while 立刻成立，于是**当前这块马上响一次 click**
        // （用户按下播放键后第一拍就该有声）。之后按整数拍继续。
        _metronome_last_beat = std::floor (block_start_beat) - 1.0;
        _metronome_click_samples_left = 0;
        _metronome_count_in_beat = std::floor (block_start_beat);
    }

    const double sample_rate = _sample_rate.load (std::memory_order_relaxed);
    const double bpm = juce::jmax (1.0, _render_bpm.load (std::memory_order_relaxed));
    if (! (sample_rate > 0.0))
        return;

    const double samples_per_beat = sample_rate * 60.0 / bpm;
    const float gain = _metronome_gain.load (std::memory_order_relaxed);
    const int channels = juce::jmin (num_output_channels, 2);
    const int click_total = (int) (kClickSeconds * sample_rate);

    // 预备拍期间"+1 拍"只响 click、不推进播放头（由回调那边冻结播放头）。
    // **预备拍时不能用 block_start_beat** —— 播放头被冻结了，它每块
    // 都是同一个值，拍点永远不会前进，click 只会响第一下。这里改用一个
    // 音频线程私有的虚拟游标，每块自己往前走一块的时值。
    const bool counting_in_now = counting_in || count_in_left > 0;
    double beat_base = block_start_beat;
    if (counting_in_now)
    {
        beat_base = _metronome_count_in_beat;
        _metronome_count_in_beat += (double) num_samples / samples_per_beat;
    }

    for (int s = 0; s < num_samples; ++s)
    {
        const double beat_pos = beat_base + (double) s / samples_per_beat;

        if (_metronome_last_beat < 0.0)
            _metronome_last_beat = std::floor (beat_pos);

        int clicks = 0;
        while (beat_pos >= _metronome_last_beat + 1.0 && clicks < kMaxClicksPerBlock)
        {
            _metronome_last_beat += 1.0;
            ++clicks;
            const auto beat_index = (juce::int64) std::llround (_metronome_last_beat);
            // 重音按"当前拍号段的小节起点"算，不能直接用
            // `beat % beats_per_bar` —— 拍号在时间轴中途变了以后，那个取模
            // 会把重音落在错的一拍上（6/8 段里本该每 3 拍重音，却继续每 4 拍）。
            {
                const double origin = _metronome_bar_origin.load (std::memory_order_relaxed);
                const double bar_len = juce::jmax (1.0, _metronome_bar_length.load (std::memory_order_relaxed));
                const double rel = (double) beat_index - origin;
                const double phase = rel - std::floor (rel / bar_len + 1.0e-9) * bar_len;
                _metronome_click_accent = std::fabs (phase) < 1.0e-6 || std::fabs (phase - bar_len) < 1.0e-6;
            }
            _metronome_click_samples_left = click_total;
            _metronome_click_elapsed = 0;
            _metronome_click_phase = 0.0;

            // 预备拍：每响一拍就减一；减到 0 时由回调结束预备状态。
            if (counting_in)
                _count_in_beats_left.store (juce::jmax (0, count_in_left - clicks),
                                            std::memory_order_relaxed);
        }

        if (_metronome_click_samples_left > 0)
        {
            const double freq = _metronome_click_accent ? kClickFreqAccent : kClickFreqNormal;
            const double progress = (double) _metronome_click_elapsed / (double) juce::jmax (1, click_total);
            const double env = juce::jmax (0.0, 1.0 - progress);
            const float amp = gain * (float) env * (_metronome_click_accent ? kClickAccentGainScale : 1.0f);
            const auto value = (float) (amp * std::sin (_metronome_click_phase));
            for (int c = 0; c < channels; ++c)
                if (output_channel_data[c] != nullptr)
                    output_channel_data[c][s] += value;

            _metronome_click_phase += juce::MathConstants<double>::twoPi * freq / sample_rate;
            ++_metronome_click_elapsed;
            --_metronome_click_samples_left;
        }
    }
}

//==============================================================================
// 预备拍（消息线程）
//==============================================================================
void AudioEngine::StartCountIn (int beats) noexcept
{
    _count_in_beats_left.store (juce::jmax (0, beats), std::memory_order_relaxed);
    // 从"下一拍"开始数：请求音频线程重新对齐拍点游标（不能跨线程直接写）。
    _metronome_reset_requested.store (true, std::memory_order_relaxed);
    // 同时把节拍器打开，否则预备拍听不到。
    _metronome_enabled.store (true, std::memory_order_relaxed);
    AppLog::Log ("count-in started: " + juce::String (beats) + " beat(s)");
}

void AudioEngine::CancelCountIn() noexcept
{
    _count_in_beats_left.store (0, std::memory_order_relaxed);
}

} // namespace august
