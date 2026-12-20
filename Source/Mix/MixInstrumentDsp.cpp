#include "MixEngine.h"
#include "MixLog.h"
#include <algorithm>
#include <deque>

#include <windows.h>

#include <cmath>
//==============================================================================
// 内置乐器 / 组输入 / 广播收发 处理器实现（第 20 轮从 MixEngine.cpp 拆出）。
//
// BuiltInInstrumentProcessor：默认内置 VSTi（正弦合成，供没有 VST3 的乐器轨试听）
// 及其音色/发声类；GroupInProcessor：把子级轨道汇总到组；
// Broadcast 收发：跨轨共享音频/MIDI 的总线（双缓冲，见 MixEngine 的
// _broadcast_buses），用于把一路信号送到另一条轨道的链路上。
//==============================================================================

namespace august {

namespace {

//==============================================================================
// 内置乐器音色（简单复音正弦：起音满幅，带指数衰减）
class BuiltInInstrumentSound final : public juce::SynthesiserSound
{
public:
    bool appliesToNote (int) override { return true; }
    bool appliesToChannel (int) override { return true; }
};

class BuiltInInstrumentVoice final : public juce::SynthesiserVoice
{
public:
    explicit BuiltInInstrumentVoice (BuiltInInstrumentProcessor* owner) : _owner (owner) {}

    bool canPlaySound (juce::SynthesiserSound* sound) override
    {
        return dynamic_cast<BuiltInInstrumentSound*> (sound) != nullptr;
    }

    void startNote (int midi_note_number, float velocity, juce::SynthesiserSound*, int) override
    {
        const double frequency = juce::MidiMessage::getMidiNoteInHertz (midi_note_number);
        _phase_step = juce::MathConstants<double>::twoPi * frequency
                      / juce::jmax (1.0, getSampleRate());
        _level = velocity * 0.25f;
        _phase = 0.0;
        _lfo_phase = 0.0;
        _env = 0.0f;        // 第 39 轮：起音斜坡（防硬起咔哒）
        _releasing = false;
        // 第 14 轮：音符声像（CC10，在 NoteOn 之前同块写入 _owner->_pan_cc）。
        if (_owner != nullptr)
            _pan = juce::jlimit (-1.0f, 1.0f, (_owner->GetLastPanCc() - 64) / 63.0f);
        _active = true;
    }

    // 第 39 轮：延音踏板/换音用**尾音释放**（5ms 斜坡），不再硬切（会咔哒）。
    void stopNote (float, bool allow_tail_off) override
    {
        if (allow_tail_off)
        {
            _releasing = true;      // 由 renderNextBlock 收尾后 clearCurrentNote()
            return;
        }
        _active = false;
        _releasing = false;
        clearCurrentNote();
    }

    // 弯音/调制轮不在这里缓存：renderNextBlock 每块直接从 owner 读，
    // 避免"两处状态不同步"（同一音频线程，读取是安全的）。
    void pitchWheelMoved (int) override {}
    void controllerMoved (int, int) override {}

    void renderNextBlock (juce::AudioBuffer<float>& output, int start_sample, int num_samples) override
    {
        if (! _active)
            return;

        // 第 14 轮：恒定功率声像（pan=-1 全左，+1 全右）。
        const float angle = (_pan + 1.0f) * juce::MathConstants<float>::pi / 4.0f;
        const float gain_l = std::cos (angle);
        const float gain_r = std::sin (angle);

        // 第 39 轮：弯音 + 颤音（调制轮/触后）+ 波形（程序变更）——每块读一次。
        const float bend = _owner != nullptr ? _owner->GetBendSemitones() : 0.0f;
        const float vibrato = _owner != nullptr ? _owner->GetVibratoSemitones() : 0.0f;
        const int waveform = _owner != nullptr ? _owner->GetWaveformIndex() : 0;
        const double bend_ratio = std::pow (2.0, (double) bend / 12.0);
        const double sr = juce::jmax (1.0, getSampleRate());
        const double lfo_inc = juce::MathConstants<double>::twoPi * 5.5 / sr;
        // 颤音深度：半音 → 频率比近似（每半音 ≈ 5.946%）。
        const double vibrato_ratio = (double) vibrato * 0.0578;

        const float attack_inc = (float) (1.0 / juce::jmax (1.0, 0.002 * sr));    // 2ms
        const float release_inc = (float) (1.0 / juce::jmax (1.0, 0.005 * sr));   // 5ms

        for (int i = 0; i < num_samples; ++i)
        {
            double step = _phase_step * bend_ratio;
            if (vibrato_ratio > 0.0)
            {
                step *= 1.0 + vibrato_ratio * std::sin (_lfo_phase);
                _lfo_phase += lfo_inc;
                if (_lfo_phase > juce::MathConstants<double>::twoPi)
                    _lfo_phase -= juce::MathConstants<double>::twoPi;
            }

            double value = std::sin (_phase);
            switch (waveform)
            {
                case 1:   // 三角
                    value = 2.0 / juce::MathConstants<double>::pi * std::asin (value);
                    break;
                case 2:   // 锯齿（由相位归一化）
                {
                    double normalised = std::fmod (_phase, juce::MathConstants<double>::twoPi);
                    if (normalised < 0.0)
                        normalised += juce::MathConstants<double>::twoPi;
                    value = normalised / juce::MathConstants<double>::pi - 1.0;
                    break;
                }
                case 3:   // 方波
                    value = value >= 0.0 ? 1.0 : -1.0;
                    break;
                default:  // 0 = 正弦（默认音色，与旧版本一致）
                    break;
            }

            if (_releasing)
            {
                _env -= release_inc;
                if (_env <= 0.0f)
                {
                    _env = 0.0f;
                    _active = false;
                    _releasing = false;
                    clearCurrentNote();
                    break;
                }
            }
            else if (_env < 1.0f)
            {
                _env = juce::jmin (1.0f, _env + attack_inc);
            }

            const float sample = (float) (value * _level * (double) _env);
            if (output.getNumChannels() >= 1)
                output.addSample (0, start_sample + i, sample * gain_l);
            if (output.getNumChannels() >= 2)
                output.addSample (1, start_sample + i, sample * gain_r);
            _phase += step;
        }
    }

private:
    BuiltInInstrumentProcessor* _owner = nullptr;
    double _phase = 0.0;
    double _phase_step = 0.0;
    double _lfo_phase = 0.0;    // 第 39 轮：颤音 LFO
    float _level = 0.0f;
    float _env = 0.0f;          // 第 39 轮：起音/释放包络（0..1）
    bool _releasing = false;    // 第 39 轮：尾音释放中
    float _pan = 0.0f;   // 第 14 轮：声像 -1..1
    bool _active = false;
};

} // namespace (anon)

//==============================================================================
// BuiltInInstrumentProcessor（内置默认 VSTi：正弦合成，供没有 VST3 的乐器轨试听）
//==============================================================================
BuiltInInstrumentProcessor::BuiltInInstrumentProcessor()
{
    setBusesLayout ({ { juce::AudioChannelSet::stereo() }, { juce::AudioChannelSet::stereo() } });
    _synth.addSound (new BuiltInInstrumentSound());
}

const juce::String BuiltInInstrumentProcessor::getName() const
{
    return "August Instrument";
}

void BuiltInInstrumentProcessor::prepareToPlay (double sample_rate, int samples_per_block)
{
    ignoreUnused (samples_per_block);
    _synth.setCurrentPlaybackSampleRate (sample_rate);
    // 第 39 轮：**复音**（旧实现只加 1 个 voice = 单音，弹和弦会互相抢音）。
    // 16 个足够弹和弦/多指，且只在真的同时按下时才占 CPU。
    if (_synth.getNumVoices() == 0)
        for (int i = 0; i < 16; ++i)
            _synth.addVoice (new BuiltInInstrumentVoice (this));
}

void BuiltInInstrumentProcessor::releaseResources()
{
}

void BuiltInInstrumentProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    //==========================================================================
    // 第 39 轮：**完整 MIDI 支持**的控制器预扫描（音符事件仍交给 Synthesiser 的
    // renderNextBlock 分发，这里只处理它不管的：弯音 / 调制 / 延音 / 音量 / 表情 /
    // 触后 / 程序变更 / 全音符关）。
    //   · 弯音       0xE0（中心 0x2000）→ ±2 半音
    //   · CC1  调制轮 → 颤音（最多 ±0.5 半音）
    //   · CC64 延音踏板（>=64 踩下）：交给 Synthesiser，NoteOff 后延迟停音
    //   · CC7 / CC11  → 通道音量 / 表情（作用在整条输出上）
    //   · CC10        → 声像（既有，每音符在 startNote 读取）
    //   · CC120/123   → 全音符关；CC121 → 复位控制器
    //   · 通道压力/复音触后 → 颤音；程序变更 → 波形（0..3）
    //==========================================================================
    for (const auto metadata : midi)
    {
        const auto message = metadata.getMessage();

        if (message.isPitchWheel())
        {
            _bend_value = message.getPitchWheelValue();
            continue;
        }
        if (message.isController())
        {
            const int cc = message.getControllerNumber();
            const int value = message.getControllerValue();
            switch (cc)
            {
                case 1:  _mod_cc = value; break;
                case 7:  _channel_volume = (float) value / 127.0f; break;
                case 10: _pan_cc = value; break;   // 既有：每音符声像
                case 11: _expression = (float) value / 127.0f; break;
                case 64: _synth.handleSustainPedal (message.getChannel(), value >= 64); break;
                case 120:   // All Sound Off（立即静音）
                    _synth.allNotesOff (message.getChannel(), false);
                    break;
                case 123:   // All Notes Off（走正常释放，不咔哒）
                    _synth.allNotesOff (message.getChannel(), true);
                    break;
                case 121:   // Reset All Controllers
                    _bend_value = 8192;
                    _mod_cc = 0;
                    _expression = 1.0f;
                    _channel_volume = 1.0f;
                    _aftertouch = 0.0f;
                    break;
                default: break;
            }
            continue;
        }
        if (message.isChannelPressure())
        {
            _aftertouch = (float) message.getChannelPressureValue() / 127.0f;
            continue;
        }
        if (message.isAftertouch())
        {
            _aftertouch = (float) message.getAfterTouchValue() / 127.0f;
            continue;
        }
        if (message.isProgramChange())
        {
            // 程序变更 → 波形（0 正弦 / 1 三角 / 2 锯齿 / 3 方波；其余取模）。
            _program = message.getProgramChangeNumber();
            continue;
        }
    }

    buffer.clear();
    _synth.renderNextBlock (buffer, midi, 0, buffer.getNumSamples());

    // 通道音量 × 表情（CC7/CC11）；默认 1.0 → 与旧版本完全一致。
    const float channel_gain = GetChannelGain();
    if (channel_gain < 0.999f)
        buffer.applyGain (channel_gain);
}

double BuiltInInstrumentProcessor::getTailLengthSeconds() const
{
    return 0.0;
}

bool BuiltInInstrumentProcessor::hasEditor() const
{
    return false;
}

juce::AudioProcessorEditor* BuiltInInstrumentProcessor::createEditor()
{
    return nullptr;
}

bool BuiltInInstrumentProcessor::acceptsMidi() const
{
    return true;
}

bool BuiltInInstrumentProcessor::producesMidi() const
{
    return false;
}

int BuiltInInstrumentProcessor::getNumPrograms()
{
    return 0;
}

int BuiltInInstrumentProcessor::getCurrentProgram()
{
    return 0;
}

void BuiltInInstrumentProcessor::setCurrentProgram (int index)
{
    ignoreUnused (index);
}

const juce::String BuiltInInstrumentProcessor::getProgramName (int index)
{
    ignoreUnused (index);
    return {};
}

void BuiltInInstrumentProcessor::changeProgramName (int index, const juce::String& new_name)
{
    ignoreUnused (index, new_name);
}

void BuiltInInstrumentProcessor::getStateInformation (juce::MemoryBlock& dest_data)
{
    ignoreUnused (dest_data);
}

void BuiltInInstrumentProcessor::setStateInformation (const void* data, int size_in_bytes)
{
    ignoreUnused (data, size_in_bytes);
}

//==============================================================================
// GroupInProcessor
//==============================================================================
GroupInProcessor::GroupInProcessor()
{
    setBusesLayout ({ { juce::AudioChannelSet::stereo() }, { juce::AudioChannelSet::stereo() } });
}

const juce::String GroupInProcessor::getName() const
{
    return "Group Audio In";
}

void GroupInProcessor::prepareToPlay (double sample_rate, int samples_per_block)
{
    ignoreUnused (sample_rate, samples_per_block);
}

void GroupInProcessor::releaseResources()
{
}

void GroupInProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    ignoreUnused (buffer, midi);
    // 直通：子级轨道信号已在图内叠加到本节点输入缓冲，原样送入组链）
}

double GroupInProcessor::getTailLengthSeconds() const
{
    return 0.0;
}

bool GroupInProcessor::hasEditor() const
{
    return false;
}

juce::AudioProcessorEditor* GroupInProcessor::createEditor()
{
    return nullptr;
}

bool GroupInProcessor::acceptsMidi() const
{
    return false;
}

bool GroupInProcessor::producesMidi() const
{
    return false;
}

int GroupInProcessor::getNumPrograms()
{
    return 0;
}

int GroupInProcessor::getCurrentProgram()
{
    return 0;
}

void GroupInProcessor::setCurrentProgram (int index)
{
    ignoreUnused (index);
}

const juce::String GroupInProcessor::getProgramName (int index)
{
    ignoreUnused (index);
    return {};
}

void GroupInProcessor::changeProgramName (int index, const juce::String& new_name)
{
    ignoreUnused (index, new_name);
}

void GroupInProcessor::getStateInformation (juce::MemoryBlock& dest_data)
{
    ignoreUnused (dest_data);
}

void GroupInProcessor::setStateInformation (const void* data, int size_in_bytes)
{
    ignoreUnused (data, size_in_bytes);
}

//==============================================================================
// BroadcastSenderProcessor（第 4 轮）
//==============================================================================
BroadcastSenderProcessor::BroadcastSenderProcessor (BroadcastBusState* bus)
    : _bus (bus)
{
    setBusesLayout ({ { juce::AudioChannelSet::stereo() }, { juce::AudioChannelSet::stereo() } });
}

const juce::String BroadcastSenderProcessor::getName() const
{
    return "Broadcast Sender";
}

void BroadcastSenderProcessor::prepareToPlay (double sample_rate, int samples_per_block)
{
    ignoreUnused (sample_rate, samples_per_block);
}

void BroadcastSenderProcessor::releaseResources()
{
}

void BroadcastSenderProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    if (_bus != nullptr)
    {
        // 写入标签总线（双缓冲：本块写入，下块交换后 receiver 读取）
        const int num_samples = juce::jmin (buffer.getNumSamples(),
                                            _bus->audio_write.getNumSamples());
        _bus->audio_write.clear();
        for (int c = 0; c < juce::jmin (2, buffer.getNumChannels()); ++c)
            _bus->audio_write.copyFrom (c, 0, buffer, c, 0, num_samples);
        _bus->midi_write.clear();
        _bus->midi_write.addEvents (midi, 0, -1, 0);
    }
    // 输出 = 输入直通（输出引脚通常不接线，直通保证误接时行为可预期））
}

double BroadcastSenderProcessor::getTailLengthSeconds() const
{
    return 0.0;
}

bool BroadcastSenderProcessor::hasEditor() const
{
    return false;
}

juce::AudioProcessorEditor* BroadcastSenderProcessor::createEditor()
{
    return nullptr;
}

bool BroadcastSenderProcessor::acceptsMidi() const
{
    return true;
}

bool BroadcastSenderProcessor::producesMidi() const
{
    return true;
}

int BroadcastSenderProcessor::getNumPrograms()
{
    return 0;
}

int BroadcastSenderProcessor::getCurrentProgram()
{
    return 0;
}

void BroadcastSenderProcessor::setCurrentProgram (int index)
{
    ignoreUnused (index);
}

const juce::String BroadcastSenderProcessor::getProgramName (int index)
{
    ignoreUnused (index);
    return {};
}

void BroadcastSenderProcessor::changeProgramName (int index, const juce::String& new_name)
{
    ignoreUnused (index, new_name);
}

void BroadcastSenderProcessor::getStateInformation (juce::MemoryBlock& dest_data)
{
    ignoreUnused (dest_data);
}

void BroadcastSenderProcessor::setStateInformation (const void* data, int size_in_bytes)
{
    ignoreUnused (data, size_in_bytes);
}

//==============================================================================
// BroadcastReceiverProcessor（第 4 轮）
//==============================================================================
BroadcastReceiverProcessor::BroadcastReceiverProcessor (BroadcastBusState* bus)
    : _bus (bus)
{
    setBusesLayout ({ { juce::AudioChannelSet::stereo() }, { juce::AudioChannelSet::stereo() } });
}

const juce::String BroadcastReceiverProcessor::getName() const
{
    return "Broadcast Receiver";
}

void BroadcastReceiverProcessor::prepareToPlay (double sample_rate, int samples_per_block)
{
    ignoreUnused (sample_rate);
    _block_size = juce::jmax (32, samples_per_block);
    // 双缓冲 = 一块延迟（图延迟计算 + 导出尾部补偿用）
    setLatencySamples (_block_size);
}

void BroadcastReceiverProcessor::releaseResources()
{
}

void BroadcastReceiverProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();
    if (_bus == nullptr)
 return;   // 广播源丢失：输出静音

    // 读取上一块数据（双缓冲在 ProcessBlock 开头交换））
    const int num_samples = juce::jmin (buffer.getNumSamples(), _bus->audio_read.getNumSamples());
    for (int c = 0; c < juce::jmin (2, buffer.getNumChannels()); ++c)
        buffer.copyFrom (c, 0, _bus->audio_read, c, 0, num_samples);
    midi.addEvents (_bus->midi_read, 0, -1, 0);
}

double BroadcastReceiverProcessor::getTailLengthSeconds() const
{
    return 0.0;
}

bool BroadcastReceiverProcessor::hasEditor() const
{
    return false;
}

juce::AudioProcessorEditor* BroadcastReceiverProcessor::createEditor()
{
    return nullptr;
}

bool BroadcastReceiverProcessor::acceptsMidi() const
{
    return false;
}

bool BroadcastReceiverProcessor::producesMidi() const
{
    return true;
}

int BroadcastReceiverProcessor::getNumPrograms()
{
    return 0;
}

int BroadcastReceiverProcessor::getCurrentProgram()
{
    return 0;
}

void BroadcastReceiverProcessor::setCurrentProgram (int index)
{
    ignoreUnused (index);
}

const juce::String BroadcastReceiverProcessor::getProgramName (int index)
{
    ignoreUnused (index);
    return {};
}

void BroadcastReceiverProcessor::changeProgramName (int index, const juce::String& new_name)
{
    ignoreUnused (index, new_name);
}

void BroadcastReceiverProcessor::getStateInformation (juce::MemoryBlock& dest_data)
{
    ignoreUnused (dest_data);
}

void BroadcastReceiverProcessor::setStateInformation (const void* data, int size_in_bytes)
{
    ignoreUnused (data, size_in_bytes);
}

} // namespace august
