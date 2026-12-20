#include "MixEngine.h"
#include "MixPitchDsp.h"
#include "MixPitchVocoder.h"
#include "MixLog.h"
#include "Osc3Wave.h"
#include <algorithm>
#include <cmath>

namespace august {

namespace {
constexpr int kMaxRenderSamples = 8192;   // render buffer preset capacity
constexpr int kSidechainMinInputs = 4;    // plugin needs >= 4 inputs for sidechain
} // namespace

//==============================================================================
// 第 148 轮（批次 4）：采样文件解码（**消息线程**调用）。
// 每次调用临时建一个 AudioFormatManager（registerBasicFormats：WAV/AIFF，
// 以及编译开关打开时的 MP3/OGG/FLAC）——解码是低频操作（加载工程 / 用户选
// 文件时各一次），临时对象的构造成本可忽略，不值得为它维护全局单例。
// 输出统一 ≤ 2 通道（单声道保留 1 通道，渲染时复制到左右）。
//==============================================================================
std::shared_ptr<juce::AudioBuffer<float>> DecodeSampleFileForSampler (
    const juce::File& file, double& out_sample_rate)
{
    out_sample_rate = 44100.0;
    if (! file.existsAsFile())
        return nullptr;

    juce::AudioFormatManager format_manager;
    format_manager.registerBasicFormats();

    std::unique_ptr<juce::AudioFormatReader> reader (format_manager.createReaderFor (file));
    if (reader == nullptr)
        return nullptr;

    const juce::int64 num_samples_64 = reader->lengthInSamples;
    if (num_samples_64 <= 0)
        return nullptr;
    // int 容量保护（> 2^31 样本 ≈ 12 小时 @48k 的"采样"不存在于现实）。
    const int num_samples = (int) juce::jmin<juce::int64> (num_samples_64, 2147483000);
    const int num_channels = juce::jlimit (1, 2, (int) reader->numChannels);

    auto buffer = std::make_shared<juce::AudioBuffer<float>> (num_channels, num_samples);
    reader->read (buffer.get(), 0, num_samples, 0, true, true);
    out_sample_rate = reader->sampleRate > 0.0 ? reader->sampleRate : 44100.0;
    return buffer;
}

//==============================================================================
// 第 12 轮：内置 DSP 节点（com/sep/spl/chg/mono/vol/vol-dB/bal/pan/delay/meter/probe）
//==============================================================================
UtilityKind UtilityKindForType (MixNodeType type)
{
    switch (type)
    {
        case MixNodeType::kCombine:      return UtilityKind::kCombine;
        case MixNodeType::kSplit:        return UtilityKind::kSplit;
        case MixNodeType::kCrossover:    return UtilityKind::kCrossover;
        case MixNodeType::kSwap:         return UtilityKind::kSwap;
        case MixNodeType::kMonoFold:     return UtilityKind::kMonoFold;
        case MixNodeType::kVolumeLin:    return UtilityKind::kVolumeLin;
        case MixNodeType::kVolumeDB:     return UtilityKind::kVolumeDB;
        case MixNodeType::kBalance:      return UtilityKind::kBalance;
        case MixNodeType::kPan:          return UtilityKind::kPan;
        case MixNodeType::kDelayMs:      return UtilityKind::kDelayMs;
        case MixNodeType::kDelayBeats:   return UtilityKind::kDelayBeats;
        case MixNodeType::kMeter:        return UtilityKind::kMeter;
        case MixNodeType::kProbe:        return UtilityKind::kProbe;
        case MixNodeType::kEnv:          return UtilityKind::kEnv;
        // 第 19 轮（用户问题 6）：变调（音分）/ 图内音频进出口。
        case MixNodeType::kPitch:        return UtilityKind::kPitch;
        case MixNodeType::kAudioInput:   return UtilityKind::kAudioInput;
        case MixNodeType::kAudioOutput:  return UtilityKind::kAudioOutput;
        // 第 38 轮：推子（音量 + 声像）。
        case MixNodeType::kFader:        return UtilityKind::kGainPan;
        case MixNodeType::kPolarity:     return UtilityKind::kPolarity;
        // 第 112 轮。
        case MixNodeType::kHoldMs:       return UtilityKind::kHoldMs;
        case MixNodeType::kHoldBeats:    return UtilityKind::kHoldBeats;
        case MixNodeType::kMidiTranspose: return UtilityKind::kMidiTranspose;
        case MixNodeType::kMidiNormalize: return UtilityKind::kMidiNormalize;
        case MixNodeType::kMidiSender:   return UtilityKind::kMidiSender;
        case MixNodeType::kMidiReceiver: return UtilityKind::kMidiReceiver;
        // 第 145 轮（批次 1）：内置混音处理三件套。
        case MixNodeType::kEq:           return UtilityKind::kEq;
        case MixNodeType::kCompressor:   return UtilityKind::kCompressor;
        case MixNodeType::kReverb:       return UtilityKind::kReverb;
        // 第 176 轮：内置限幅器。
        case MixNodeType::kLimiter:      return UtilityKind::kLimiter;
        // 第 148 轮（批次 4）：内置采样器。
        case MixNodeType::kSampler:      return UtilityKind::kSampler;
        // 第 153 轮：原生 SF2 采样器。
        case MixNodeType::kSf2:          return UtilityKind::kSf2;
        // 第 154 轮：内置乐器 3x Osc。
        case MixNodeType::kOsc3:         return UtilityKind::kOsc3;
        // 第 156 轮：内置乐器 Bit Invader（手绘波表）。
        case MixNodeType::kBitInvader:   return UtilityKind::kBitInvader;
        default:                         return UtilityKind::kMeter;
    }
}

bool UtilityHasParam (MixNodeType type) noexcept
{
    switch (type)
    {
        // 第 19 轮：新节点各带一个参数（音分 / 增益 dB）。
        case MixNodeType::kPitch:
        case MixNodeType::kAudioInput:
        case MixNodeType::kAudioOutput:
        case MixNodeType::kCombine:
        case MixNodeType::kCrossover:
        case MixNodeType::kVolumeLin:
        case MixNodeType::kVolumeDB:
        case MixNodeType::kBalance:
        case MixNodeType::kPan:
        case MixNodeType::kDelayMs:
        case MixNodeType::kDelayBeats:
        case MixNodeType::kHoldMs:
        case MixNodeType::kHoldBeats:
        case MixNodeType::kMidiTranspose:
        case MixNodeType::kMidiNormalize:
        case MixNodeType::kProbe:
        // 第 145 轮（批次 1）：EQ / 压缩器 / 混响都带参数。
        case MixNodeType::kEq:
        case MixNodeType::kCompressor:
        case MixNodeType::kReverb:
        // 第 148 轮（批次 4）：采样器带 6 个参数。
        case MixNodeType::kSampler:
        // 第 153 轮：SF2 采样器带 2 个参数（增益 / 释音倍率）。
        case MixNodeType::kSf2:
        // 第 154 轮：3x Osc 带 14 个参数（三路波形/音量/半音 + ADSR + 增益）。
        case MixNodeType::kOsc3:
        // 第 156 轮：Bit Invader 带 11 个参数（周期/插值/音量/声像/移调/微调 + ADSR + 增益）。
        case MixNodeType::kBitInvader:
        // 第 176 轮：限幅器带 3 个参数（阈值 / 释放 / 补偿增益）。
        case MixNodeType::kLimiter:
            return true;
        default:
            return false;
    }
}

//------------------------------------------------------------------------------
UtilityNodeProcessor::UtilityNodeProcessor (UtilityKind kind, int pin_count,
                                            const std::vector<NodeParamDef>& defs,
                                            ProbeTapState* tap)
    : _kind (kind), _pin_count (juce::jlimit (2, 16, pin_count)), _defs (defs), _tap (tap)
{
    _param_count = (int) juce::jmin<size_t> (_defs.size(), 16);
    for (size_t i = 0; i < (size_t) _param_count; ++i)
        _params[i].store ((float) _defs[i].default_value, std::memory_order_relaxed);

    // 第 13 轮：标准参数树（JUCE 8 自动化经 getParameters() 读写；
    // 参数对象持有处理器指针，setValue 写穿到 _params）。
    {
        juce::AudioProcessorParameterGroup group ("utility", getName(), {});
        for (int i = 0; i < _param_count; ++i)
            group.addChild (std::make_unique<UtilityParam> (this, i, _defs[(size_t) i]));
        setParameterTree (std::move (group));
    }

    juce::AudioProcessor::BusesLayout layout;
    switch (_kind)
    {
        case UtilityKind::kCombine:
            layout.inputBuses.add (juce::AudioChannelSet::canonicalChannelSet (2 * _pin_count));
            layout.outputBuses.add (juce::AudioChannelSet::stereo());
            break;
        case UtilityKind::kCrossover:
            layout.inputBuses.add (juce::AudioChannelSet::stereo());
            layout.outputBuses.add (juce::AudioChannelSet::canonicalChannelSet (2 * _pin_count));
            break;
        case UtilityKind::kMonoFold:
            layout.inputBuses.add (juce::AudioChannelSet::stereo());
            layout.outputBuses.add (juce::AudioChannelSet::mono());
            break;
        default:
            layout.inputBuses.add (juce::AudioChannelSet::stereo());
            layout.outputBuses.add (juce::AudioChannelSet::stereo());
            break;
    }
    setBusesLayout (layout);
}

const juce::String UtilityNodeProcessor::getName() const
{
    switch (_kind)
    {
        case UtilityKind::kCombine:     return "com";
        case UtilityKind::kSplit:       return "sep";
        case UtilityKind::kCrossover:   return "spl";
        case UtilityKind::kSwap:        return "chg";
        case UtilityKind::kMonoFold:    return "mono";
        case UtilityKind::kVolumeLin:   return "vol";
        case UtilityKind::kVolumeDB:    return "vol";
        case UtilityKind::kBalance:     return "bal";
        case UtilityKind::kPan:         return "pan";
        case UtilityKind::kDelayMs:     return "delay";
        case UtilityKind::kDelayBeats:  return "delay";
        case UtilityKind::kMeter:       return "meter";
        case UtilityKind::kEnv:         return "env";
        // 第 21 轮修复：这三个节点以前落进 default 分支、被当成 "probe"
        // （自动化菜单里 pitch 节点显示成 "probe: Pitch"）。
        case UtilityKind::kPitch:       return "pitch";
        case UtilityKind::kAudioInput:  return "a-in";
        case UtilityKind::kAudioOutput: return "a-out";
        // 第 38 轮：推子（自动化目标里显示为 fader: Volume / Pan）。
        case UtilityKind::kGainPan:     return "fader";
        case UtilityKind::kPolarity:    return "inv";
        case UtilityKind::kHoldMs:      return "hold";
        case UtilityKind::kHoldBeats:   return "hold";
        case UtilityKind::kMidiTranspose: return "trans";
        case UtilityKind::kMidiNormalize: return "norm";
        case UtilityKind::kMidiSender:  return "m-send";
        case UtilityKind::kMidiReceiver: return "m-recv";
        // 第 145 轮（批次 1）：混音处理三件套（自动化目标里显示 eq / comp / rvrb）。
        case UtilityKind::kEq:          return "eq";
        case UtilityKind::kCompressor:  return "comp";
        case UtilityKind::kReverb:      return "rvrb";
        // 第 176 轮：限幅器（自动化显示 limiter）。
        case UtilityKind::kLimiter:     return "limiter";
        // 第 148 轮（批次 4）：内置采样器。
        case UtilityKind::kSampler:     return "sampler";
        // 第 153 轮：原生 SF2 采样器（自动化目标里显示 sf2）。
        case UtilityKind::kSf2:         return "sf2";
        // 第 154 轮：3x Osc（自动化目标里显示 osc3）。
        case UtilityKind::kOsc3:        return "osc3";
        // 第 156 轮：Bit Invader（自动化目标里显示 bwave）。
        case UtilityKind::kBitInvader:  return "bwave";
        default:                        return "probe";
    }
}

// 第 20 轮（用户问题 5）：析构在 .cpp 里定义，因为 _pitch 是
// unique_ptr<PitchShifter>，而头文件里 PitchShifter 只有前置声明。
// 放在这里也保证 PitchShifter 的完整定义只出现在真正用它的编译单元。
UtilityNodeProcessor::~UtilityNodeProcessor() = default;

void UtilityNodeProcessor::prepareToPlay (double sample_rate, int samples_per_block)
{
    ignoreUnused (samples_per_block);
    _sample_rate = sample_rate > 0.0 ? sample_rate : 48000.0;

    // 第 20 轮（用户问题 5）：pitch 节点的延迟线移到自包含的 PitchShifter
    // （Source/Mix/MixPitchDsp.{h,cpp}）。这里只创建/准备它——pitch 的状态
    // 再也不会与其它 IO 节点共用同一处理器状态，出错也只影响这一个节点。
    // 第 40 轮：推子节点（kGainPan）也要变调器 —— 它多了第 3 个参数 Pitch（半音），
    // 由弯音轮推动。0 半音时 PitchShifter 自己真旁通，所以默认轨道**零开销、零延迟、
    // 零伪影**（这和"给每轨无条件挂一个变调器"完全是两回事）。
    if (_kind == UtilityKind::kPitch || _kind == UtilityKind::kGainPan)
    {
        // 第 60 轮：改用**相位声码器**变调（旧的延迟线变调有固有"颤"）。
        if (_pitch == nullptr)
            _pitch = std::make_unique<PhaseVocoderPitchShifter>();
        _pitch->Prepare (_sample_rate, juce::jmax (64, samples_per_block));
    }
    else
    {
        _pitch.reset();
    }

    // 第 176 轮：限幅器包络复位（重新 prepare 时不要带着旧增益）。
    if (_kind == UtilityKind::kLimiter)
    {
        _lim_gain_env = 1.0f;
        _lim_release_coef = 0.0;
        _lim_release_ms_cached = -1.0;
    }

    // 分频滤波器重建（LR4：两级 Butterworth 级联，24dB/oct）
    _xover_lp.clear();
    _xover_hp.clear();
    if (_kind == UtilityKind::kCrossover)
    {
        _xover_bands = _pin_count;
        _xover_lp.resize ((size_t) _pin_count);
        _xover_hp.resize ((size_t) _pin_count);
        for (int b = 0; b < _pin_count; ++b)
        {
            for (int c = 0; c < 2; ++c)
            {
                for (auto& bq : _xover_lp[(size_t) b][(size_t) c])
                    bq.Reset();
                for (auto& bq : _xover_hp[(size_t) b][(size_t) c])
                    bq.Reset();
            }
        }
        // 输入暂存（band0 输出会覆写输入通道 0/1）。
        if (_xover_input.getNumChannels() < 2 || _xover_input.getNumSamples() < samples_per_block)
            _xover_input.setSize (2, juce::jmax (64, samples_per_block));
    }

    // 延迟线：毫秒节点按 5000ms 上限；节拍节点按 32 拍 @ 最慢 40 BPM 上限
    if (_kind == UtilityKind::kDelayMs || _kind == UtilityKind::kDelayBeats
        || _kind == UtilityKind::kHoldMs || _kind == UtilityKind::kHoldBeats)
    {
        const bool ms_kind = _kind == UtilityKind::kDelayMs || _kind == UtilityKind::kHoldMs;
        const int max_ms = ms_kind ? 5000 : (int) (32.0 * 60.0 / 40.0 * 1000.0);
        const int max_samples = (int) (_sample_rate * max_ms / 1000.0) + 64;
        _delay_line.setSize (2, max_samples);
        _delay_line.clear();
        _delay_write = 0;
        // 第 13 轮：初始延迟直接按当前参数设定（静态延迟无需斜坡；
        // 平滑只负责播放中参数变化，50ms 时间常数）。
        _delay_samples_current = 0.0;
        if (_param_count > 0)
        {
            const double param_value = GetParamPhysical (0);
            if (ms_kind)
                _delay_samples_current = param_value * _sample_rate / 1000.0;
            else
                _delay_samples_current = param_value * 60.0 / 120.0 * _sample_rate;   // 默认 120 BPM
        }
        _hold_phase_samples = 0;
    }

    // 第 112 轮：MIDI 事件暂存预分配 4KB（足够一个渲染块的事件量），
    // 之后音频线程只 clear/addEvent/swapWith，不再分配。
    if (_kind == UtilityKind::kMidiTranspose || _kind == UtilityKind::kMidiNormalize)
        _midi_scratch.ensureSize (4096);

    //==========================================================================
    // 第 145 轮（批次 1）：混音处理三件套的状态准备。
    // ★ Eq：先给每个滤波器一份**真实**系数（分配发生在这里，不在音频线程），
    //   之后 processBlock 只做「栈上算 array -> 原地赋值」。
    //==========================================================================
    if (_kind == UtilityKind::kEq)
    {
        for (int c = 0; c < 2; ++c)
        {
            // 先分配一次系数对象（容量 8），processBlock 原地改写就不再分配。
            _eq_low[c].coefficients =
                juce::dsp::IIR::Coefficients<float>::makeLowShelf (_sample_rate, 120.0f, 0.707f, 1.0f);
            _eq_mid[c].coefficients =
                juce::dsp::IIR::Coefficients<float>::makePeakFilter (_sample_rate, 1200.0f, 0.9f, 1.0f);
            _eq_high[c].coefficients =
                juce::dsp::IIR::Coefficients<float>::makeHighShelf (_sample_rate, 8000.0f, 0.707f, 1.0f);
            _eq_low[c].reset();
            _eq_mid[c].reset();
            _eq_high[c].reset();
        }
        _eq_coef_ready = false;
        UpdateEqCoefficients();   // 按当前参数重建（内部会 reset）
    }

    if (_kind == UtilityKind::kCompressor)
    {
        _comp_env_db = 0.0;
        _comp_attack_ms_cached = -1.0;
        _comp_release_ms_cached = -1.0;
    }

    if (_kind == UtilityKind::kReverb)
    {
        // 预延迟环形缓冲：0.2s（参数上限 200ms）+ 余量。
        _predelay_len = (int) std::ceil (0.2 * _sample_rate) + 4;
        _predelay_buffer.setSize (2, juce::jmax (8, _predelay_len), false, false, true);
        _predelay_buffer.clear();
        _predelay_write = 0;
        // 干声暂存（预延迟只作用于湿声，干声必须保持原样）。
        _reverb_dry.setSize (2, juce::jmax (64, samples_per_block), false, false, true);
        _reverb_dry.clear();
        _reverb.setSampleRate (_sample_rate);
        _reverb.reset();
        _reverb_cached = { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f };
    }

    //==========================================================================
    // 第 148 轮（批次 4）：采样器 —— voice 全部复位 + ADSR 采样率。
    // voice 是固定 8 个的 std::array（构造时就位，无堆分配）；
    // 采样数据本身由消息线程 SetSamplerSample 发布，这里不碰。
    //==========================================================================
    if (_kind == UtilityKind::kSampler)
    {
        for (auto& voice : _sampler_voices)
        {
            voice.active = false;
            voice.note = -1;
            voice.start_sample = 0;
            voice.read_pos = 0.0;
            voice.rate = 1.0;
            voice.gain = 1.0f;
            voice.order = 0;
            voice.adsr.reset();
            voice.adsr.setSampleRate (_sample_rate);
        }
        _sampler_voice_seq = 0;
    }

    //==========================================================================
    // 第 154 轮：3x Osc —— 8 个 voice 全部复位（固定 std::array，无堆分配）。
    //==========================================================================
    if (_kind == UtilityKind::kOsc3)
    {
        for (auto& voice : _osc3_voices)
        {
            voice.active = false;
            voice.note = -1;
            voice.start_sample = 0;
            for (int o = 0; o < 3; ++o)
            {
                voice.phase[o] = 0.0;
                voice.dt[o] = 0.0;
                voice.noise[o] = (juce::uint32) (o + 1);
            }
            voice.gain = 1.0f;
            voice.order = 0;
            voice.adsr.reset();
            voice.adsr.setSampleRate (_sample_rate);
        }
        _osc3_voice_seq = 0;
    }

    //==========================================================================
    // 第 153 轮：SF2 采样器 —— 32 个 voice 全部复位；预置数据由消息线程发布。
    //==========================================================================
    if (_kind == UtilityKind::kSf2)
    {
        for (auto& voice : _sf2_voices)
            voice = Sf2Voice();
        _sf2_voice_seq = 0;
    }

    //==========================================================================
    // 第 156 轮：Bit Invader —— 8 个 voice 全部复位（固定 std::array，无堆分配）。
    //   波表本身由消息线程 SetBitInvaderWave 发布，这里不碰（采样率变了也不用重读）。
    //==========================================================================
    if (_kind == UtilityKind::kBitInvader)
    {
        for (auto& voice : _bwave_voices)
        {
            voice.active = false;
            voice.note = -1;
            voice.start_sample = 0;
            voice.phase = 0.0;
            voice.dt = 0.0;
            voice.gain = 1.0f;
            voice.pan_l = voice.pan_r = 1.0f;
            voice.order = 0;
            voice.adsr.reset();
            voice.adsr.setSampleRate (_sample_rate);
        }
        _bwave_voice_seq = 0;
        // 重采样缓冲：1024 = 「周期」参数上限；一次分配，之后只写不扩容。
        _bwave_render.assign (1024, 0.0f);
    }

    _pan_energy_r = 0.0f;
    _rms_acc_l = _rms_acc_r = 0.0;
    _rms_count = 0;
    _block_peak_l = _block_peak_r = 0.0f;
}

void UtilityNodeProcessor::releaseResources()
{
}

// 2 阶 Butterworth 低通（双线性变换 + 预翘）
void UtilityNodeProcessor::MakeButterworthLP (Biquad& b, double freq_hz, double sample_rate)
{
    const double w = 2.0 * juce::MathConstants<double>::pi * freq_hz / sample_rate;
    const double C = 1.0 / std::tan (w / 2.0);
    const double a0 = C * C + std::sqrt (2.0) * C + 1.0;
    b.b0 = 1.0 / a0;
    b.b1 = 2.0 / a0;
    b.b2 = 1.0 / a0;
    b.a1 = 2.0 * (1.0 - C * C) / a0;
    b.a2 = (C * C - std::sqrt (2.0) * C + 1.0) / a0;
    b.Reset();
}

// 2 阶 Butterworth 高通（双线性变换 + 预翘）
void UtilityNodeProcessor::MakeButterworthHP (Biquad& b, double freq_hz, double sample_rate)
{
    const double w = 2.0 * juce::MathConstants<double>::pi * freq_hz / sample_rate;
    const double C = 1.0 / std::tan (w / 2.0);
    const double a0 = C * C + std::sqrt (2.0) * C + 1.0;
    const double c2 = C * C;
    b.b0 = c2 / a0;
    b.b1 = -2.0 * c2 / a0;
    b.b2 = c2 / a0;
    b.a1 = 2.0 * (1.0 - c2) / a0;
    b.a2 = (c2 - std::sqrt (2.0) * C + 1.0) / a0;
    b.Reset();
}

//==============================================================================
// 第 145 轮（批次 1）：EQ 三段系数重建。
// ★ 音频线程零分配：ArrayCoefficients::makeXxx 返回 std::array（栈上），
//   再原地写进已分配的 Coefficients（容量 8，5 个系数不会触发扩容）。
//==============================================================================
void UtilityNodeProcessor::UpdateEqCoefficients() noexcept
{
    using ArrayCoef = juce::dsp::IIR::ArrayCoefficients<float>;

    const auto param_or = [this] (int index, double fallback)
    {
        const double v = GetParamPhysical (index);
        return std::isfinite (v) ? v : fallback;
    };

    const double nyquist_limit = _sample_rate * 0.49;
    const double low_db   = juce::jlimit (-18.0, 18.0, param_or (0, 0.0));
    const double low_hz   = juce::jlimit (20.0, nyquist_limit, param_or (1, 120.0));
    const double mid_db   = juce::jlimit (-18.0, 18.0, param_or (2, 0.0));
    const double mid_hz   = juce::jlimit (20.0, nyquist_limit, param_or (3, 1200.0));
    const double mid_q    = juce::jlimit (0.05, 20.0, param_or (4, 0.9));
    const double high_db  = juce::jlimit (-18.0, 18.0, param_or (5, 0.0));
    const double high_hz  = juce::jlimit (20.0, nyquist_limit, param_or (6, 8000.0));

    // 第 176 轮（性能）：pow(10, x) == exp2(x * log2(10))；exp2 在 MSVC 上比 pow 快一个量级。
    const auto db_to_gain = [] (double db) { return (float) std::exp2 (db * 0.16609640474436813); };

    const auto low_coef  = ArrayCoef::makeLowShelf   (_sample_rate, (float) low_hz, 0.707f,
                                                      db_to_gain (low_db));
    const auto mid_coef  = ArrayCoef::makePeakFilter (_sample_rate, (float) mid_hz, (float) mid_q,
                                                      db_to_gain (mid_db));
    const auto high_coef = ArrayCoef::makeHighShelf  (_sample_rate, (float) high_hz, 0.707f,
                                                      db_to_gain (high_db));

    for (int c = 0; c < 2; ++c)
    {
        if (_eq_low[c].coefficients == nullptr || _eq_mid[c].coefficients == nullptr
            || _eq_high[c].coefficients == nullptr)
            continue;   // 未 prepare（防御：此处绝不分配）
        *_eq_low[c].coefficients = low_coef;
        *_eq_mid[c].coefficients = mid_coef;
        *_eq_high[c].coefficients = high_coef;
        _eq_low[c].reset();
        _eq_mid[c].reset();
        _eq_high[c].reset();
    }

    _eq_cached = { low_db, low_hz, mid_db, mid_hz, mid_q, high_db, high_hz };
    _eq_coef_ready = true;
}

void UtilityNodeProcessor::SetParamPhysical (int index, double value)
{
    if (index < 0 || index >= (int) _param_count)
        return;
    double clamped = value;
    if (index < (int) _defs.size())
    {
        clamped = juce::jlimit (_defs[(size_t) index].min_value, _defs[(size_t) index].max_value, value);
        if (_defs[(size_t) index].step > 0.0)
            clamped = std::round (clamped / _defs[(size_t) index].step) * _defs[(size_t) index].step;
    }
    _params[(size_t) index].store ((float) clamped, std::memory_order_relaxed);
}

double UtilityNodeProcessor::GetParamPhysical (int index) const
{
    if (index < 0 || index >= (int) _param_count)
        return 0.0;
    return _params[(size_t) index].load (std::memory_order_relaxed);
}

void UtilityNodeProcessor::GetMeterData (float& peak_l, float& peak_r,
                                         float& rms_l, float& rms_r) const noexcept
{
    peak_l = _ui_peak_l.load (std::memory_order_relaxed);
    peak_r = _ui_peak_r.load (std::memory_order_relaxed);
    rms_l = _ui_rms_l.load (std::memory_order_relaxed);
    rms_r = _ui_rms_r.load (std::memory_order_relaxed);
}

// 第 13 轮：env 包络数据注入（模型 -> 处理器；同步时调用）。
void UtilityNodeProcessor::SetEnvData (const std::vector<NodeEnvPoint>& points, int curve_mode)
{
    _env_points = points;
    // 按拍排序（求值需要有序关键点）。
    std::sort (_env_points.begin(), _env_points.end(),
               [] (const NodeEnvPoint& a, const NodeEnvPoint& b) { return a.beat < b.beat; });
    _env_curve_mode = juce::jlimit (0, 1, curve_mode);
}

// 求值：相对触发时刻的拍 -> 归一化包络值（Step/Linear；播完保持最后值）。
double UtilityNodeProcessor::EvaluateEnvValue (double beat) const noexcept
{
    if (_env_points.empty())
        return 1.0;
    if (beat <= _env_points.front().beat)
        return _env_points.front().value;
    if (beat >= _env_points.back().beat)
        return _env_points.back().value;

    if (_env_curve_mode == 0)
    {
        // Step：取最后一个 beat <= 当前拍的关键点。
        double value = _env_points.front().value;
        for (const auto& point : _env_points)
        {
            if (point.beat <= beat)
                value = point.value;
            else
                break;
        }
        return value;
    }

    // Linear：相邻关键点线性插值。
    for (size_t i = 1; i < _env_points.size(); ++i)
    {
        const auto& prev = _env_points[i - 1];
        const auto& next = _env_points[i];
        if (beat <= next.beat)
        {
            const double span = juce::jmax (1e-9, next.beat - prev.beat);
            const double t = (beat - prev.beat) / span;
            return prev.value + (next.value - prev.value) * t;
        }
    }
    return _env_points.back().value;
}

int UtilityNodeProcessor::getNumParameters()
{
    return (int) _param_count;
}

float UtilityNodeProcessor::getParameter (int index)
{
    if (index < 0 || index >= (int) _param_count)
        return 0.0f;
    if (index >= (int) _defs.size())
        return 0.0f;
    const auto& def = _defs[(size_t) index];
    const double v = _params[(size_t) index].load (std::memory_order_relaxed);
    if (def.max_value <= def.min_value)
        return 0.0f;
    return (float) ((v - def.min_value) / (def.max_value - def.min_value));
}

void UtilityNodeProcessor::setParameter (int index, float new_value)
{
    // 自动化/宿主写入（归一化 -> 物理值）
    if (index < 0 || index >= (int) _param_count || index >= (int) _defs.size())
        return;
    const auto& def = _defs[(size_t) index];
    const double normalized = juce::jlimit (0.0f, 1.0f, new_value);
    SetParamPhysical (index, def.min_value + (def.max_value - def.min_value) * normalized);
}

const juce::String UtilityNodeProcessor::getParameterName (int index)
{
    if (index >= 0 && index < (int) _defs.size())
        return _defs[(size_t) index].name;
    return {};
}

const juce::String UtilityNodeProcessor::getParameterText (int index)
{
    if (index < 0 || index >= (int) _param_count)
        return {};
    const double v = _params[(size_t) index].load (std::memory_order_relaxed);
    const juce::String unit = (index < (int) _defs.size()) ? _defs[(size_t) index].unit : juce::String();
    return juce::String (v, index >= 0 && index < (int) _defs.size() && _defs[(size_t) index].step >= 1.0
                               ? 0 : 2)
           + (unit.isNotEmpty() ? juce::String (" ") + unit : juce::String());
}

//------------------------------------------------------------------------------
// UtilityParam：参数树条目，写穿到 _params（与 setParameter 同一存储）。
UtilityNodeProcessor::UtilityParam::UtilityParam (UtilityNodeProcessor* owner, int index,
                                                  const NodeParamDef& def)
    : juce::AudioProcessorParameterWithID (
          juce::ParameterID (juce::String ("param") + juce::String (index), 1), def.name,
          juce::AudioProcessorParameterWithIDAttributes().withLabel (def.unit)),
      _owner (owner), _index (index), _def (def)
{
}

float UtilityNodeProcessor::UtilityParam::getValue() const
{
    if (_def.max_value <= _def.min_value)
        return 0.0f;
    const double v = _owner->GetParamPhysical (_index);
    return (float) ((v - _def.min_value) / (_def.max_value - _def.min_value));
}

void UtilityNodeProcessor::UtilityParam::setValue (float new_value)
{
    const double normalized = juce::jlimit (0.0f, 1.0f, new_value);
    _owner->SetParamPhysical (_index, _def.min_value + (_def.max_value - _def.min_value) * normalized);
}

float UtilityNodeProcessor::UtilityParam::getDefaultValue() const
{
    if (_def.max_value <= _def.min_value)
        return 0.0f;
    return (float) ((_def.default_value - _def.min_value) / (_def.max_value - _def.min_value));
}

juce::String UtilityNodeProcessor::UtilityParam::getText (float normalised_value,
                                                          int maximum_string_length) const
{
    ignoreUnused (maximum_string_length);
    const double physical = _def.min_value
                            + (_def.max_value - _def.min_value) * juce::jlimit (0.0f, 1.0f, normalised_value);
    return juce::String (physical, _def.step >= 1.0 ? 0 : 2)
           + (_def.unit.isNotEmpty() ? juce::String (" ") + _def.unit : juce::String());
}

float UtilityNodeProcessor::UtilityParam::getValueForText (const juce::String& text) const
{
    if (_def.max_value <= _def.min_value)
        return 0.0f;
    const double physical = juce::jlimit (_def.min_value, _def.max_value, text.getDoubleValue());
    return (float) ((physical - _def.min_value) / (_def.max_value - _def.min_value));
}

bool UtilityNodeProcessor::UtilityParam::isBoolean() const
{
    return _def.step >= 1.0 && _def.min_value == 0.0 && _def.max_value == 1.0;
}

bool UtilityNodeProcessor::UtilityParam::isDiscrete() const
{
    return ! isBoolean() && _def.step >= 1.0;
}

int UtilityNodeProcessor::UtilityParam::getNumSteps() const
{
    if (isBoolean())
        return 2;
    if (_def.step >= 1.0 && _def.max_value > _def.min_value)
        return (int) ((_def.max_value - _def.min_value) / _def.step) + 1;
    return juce::AudioProcessorParameter::getNumSteps();
}

void UtilityNodeProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int num_samples = buffer.getNumSamples();
    const int in_channels = juce::jmin (2, buffer.getNumChannels());

    //==========================================================================
    // 第 112 轮：MIDI 事件处理（移调 / 归一化）。
    // ★ 音频线程不分配：_midi_scratch 在 prepareToPlay 里已预分配，
    //   clear() 只重置写指针，addEvent 在容量内不分配，最后 swapWith 交换。
    // ★ NoteOn 与 NoteOff 必须**成对**改音高，否则合成器收不到对应松键 -> 挂音。
    // ★ 力度 0 的 NoteOn 语义就是 NoteOff（见 MidiMessage::isNoteOff）。
    //==========================================================================
    if (_kind == UtilityKind::kMidiTranspose || _kind == UtilityKind::kMidiNormalize)
    {
        _midi_scratch.clear();
        juce::MidiBuffer::Iterator it (midi);
        juce::MidiMessage msg;
        int sample_pos = 0;
        while (it.getNextEvent (msg, sample_pos))
        {
            if (msg.isNoteOnOrOff())
            {
                const int channel = juce::jlimit (1, 16, msg.getChannel());
                int note = msg.getNoteNumber();
                juce::uint8 velocity = (juce::uint8) msg.getVelocity();

                if (_kind == UtilityKind::kMidiTranspose)
                {
                    const int semis = juce::roundToInt (GetParamPhysical (0));
                    note = juce::jlimit (0, 127, note + semis);
                }
                else
                {
                    if (GetParamPhysical (2) >= 0.5)
                        note = juce::jlimit (0, 127, juce::roundToInt (GetParamPhysical (0)));
                    if (GetParamPhysical (3) >= 0.5 && velocity > 0)
                        velocity = (juce::uint8) juce::jlimit (1, 127,
                                        juce::roundToInt (GetParamPhysical (1)));
                }

                const bool off = msg.isNoteOff();
                _midi_scratch.addEvent (
                    off ? juce::MidiMessage::noteOff (channel, note, velocity)
                        : juce::MidiMessage::noteOn  (channel, note, velocity),
                    sample_pos);
            }
            else
            {
                _midi_scratch.addEvent (msg, sample_pos);
            }
        }
        midi.swapWith (_midi_scratch);
    }

    if (num_samples <= 0)
        return;

    switch (_kind)
    {
        case UtilityKind::kCombine:
        {
            // n 个立体声输入（通道 2i/2i+1）加权求和 -> 立体声输出
            const int n = juce::jmin (_pin_count, buffer.getNumChannels() / 2);
            const float* const* data = buffer.getArrayOfReadPointers();
            float* out_l = buffer.getWritePointer (0);
            float* out_r = in_channels > 1 ? buffer.getWritePointer (1) : out_l;
            for (int s = 0; s < num_samples; ++s)
            {
                float acc_l = 0.0f, acc_r = 0.0f;
                for (int i = 0; i < n; ++i)
                {
                    const float g = juce::Decibels::decibelsToGain ((float) GetParamPhysical (i));
                    acc_l += data[2 * i][s] * g;
                    acc_r += data[2 * i + 1][s] * g;
                }
                out_l[s] = acc_l;
                out_r[s] = acc_r;
            }
            break;
        }
        case UtilityKind::kSplit:
        {
            // 立体声 -> 输出通道 0 = L、通道 1 = R（两个单声道引脚）
            if (in_channels < 1)
                break;
            const float* in_l = buffer.getReadPointer (0);
            const float* in_r = in_channels > 1 ? buffer.getReadPointer (1) : in_l;
            float* out_l = buffer.getWritePointer (0);
            float* out_r = buffer.getWritePointer (1);
            for (int s = 0; s < num_samples; ++s)
            {
                out_l[s] = in_l[s];
                out_r[s] = in_r[s];
            }
            break;
        }
        case UtilityKind::kCrossover:
        {
            // Linkwitz-Riley 24dB/oct 分频：band0 = LR4 LP(f0)；中间带 =
            // LR4 HP(f[k-1]) × LR4 LP(f[k])；末带 = LR4 HP(f[n-2])
            // 第 13 轮修复：系数只在分频点变化时重建——旧实现每块都重建并把
            // 滤波器状态清零，每块起点产生阶跃瞬态（高通 b0≈0.91 使首样本
            // 近乎原样通过 = 每块起点咔哒声 + 分频频带测量严重失真）。
            const int bands = _xover_bands;
            const int max_freqs = bands - 1;
            std::array<double, 15> freqs { 1000.0 };
            bool freqs_changed = false;
            for (int i = 0; i < max_freqs; ++i)
            {
                freqs[(size_t) i] = juce::jlimit (20.0, 20000.0, GetParamPhysical (i));
                if (std::fabs (freqs[(size_t) i] - _xover_freqs[(size_t) i]) > 0.5)
                    freqs_changed = true;
            }
            if (freqs_changed || _xover_freqs[0] == 0.0)
            {
                _xover_freqs = freqs;
                for (int b = 0; b < bands; ++b)
                {
                    for (int c = 0; c < 2; ++c)
                    {
                        auto& lp = _xover_lp[(size_t) b][(size_t) c];
                        auto& hp = _xover_hp[(size_t) b][(size_t) c];
                        if (b == 0)
                        {
                            MakeButterworthLP (lp[0], freqs[0], _sample_rate);
                            MakeButterworthLP (lp[1], freqs[0], _sample_rate);
                            hp[0].Reset(); hp[1].Reset(); hp[2].Reset(); hp[3].Reset();
                        }
                        else if (b == bands - 1)
                        {
                            MakeButterworthHP (hp[0], freqs[(size_t) (bands - 2)], _sample_rate);
                            MakeButterworthHP (hp[1], freqs[(size_t) (bands - 2)], _sample_rate);
                            lp[0].Reset(); lp[1].Reset(); lp[2].Reset(); lp[3].Reset();
                        }
                        else
                        {
                            MakeButterworthHP (hp[0], freqs[(size_t) (b - 1)], _sample_rate);
                            MakeButterworthHP (hp[1], freqs[(size_t) (b - 1)], _sample_rate);
                            MakeButterworthLP (lp[0], freqs[(size_t) b], _sample_rate);
                            MakeButterworthLP (lp[1], freqs[(size_t) b], _sample_rate);
                        }
                    }
                }
            }
            // 每通道独立滤波（输入通道 0/1 复制到每带输出通道 2b/2b+1）。
            // 第 13 轮修复：band0 的输出会覆写输入通道 0/1（缓冲原位处理），
            // 后续频带读到的是已滤波信号 -> 所有输出变成同一个信号。
            // 先拷贝输入到暂存缓冲，各频带一律从暂存读取；
            // 滤波器状态按通道独立（[band][channel]），避免跨通道状态污染。
            const int cap = juce::jmin (num_samples, _xover_input.getNumSamples());
            for (int c = 0; c < 2; ++c)
                _xover_input.copyFrom (c, 0, buffer, c, 0, cap);
            for (int c = 0; c < 2; ++c)
            {
                const float* in = _xover_input.getReadPointer (c);
                for (int b = 0; b < bands; ++b)
                {
                    float* out = buffer.getWritePointer (2 * b + c);
                    auto& lp = _xover_lp[(size_t) b][(size_t) c];
                    auto& hp = _xover_hp[(size_t) b][(size_t) c];
                    for (int s = 0; s < num_samples; ++s)
                    {
                        double x = in[s];
                        double y = hp[0].Process (x);
                        y = hp[1].Process (y);
                        y = lp[0].Process (y);
                        y = lp[1].Process (y);
                        out[s] = (float) y;
                    }
                }
            }
            break;
        }
        case UtilityKind::kSwap:
        {
            // 逐样本先暂存再写（out 与 in 同缓冲，直接赋值会读到自己刚写的值）。
            const float* in_l = buffer.getReadPointer (0);
            const float* in_r = in_channels > 1 ? buffer.getReadPointer (1) : in_l;
            float* out_l = buffer.getWritePointer (0);
            float* out_r = buffer.getWritePointer (1);
            for (int s = 0; s < num_samples; ++s)
            {
                const float l = in_l[s];
                const float r = in_r[s];
                out_l[s] = r;
                out_r[s] = l;
            }
            break;
        }
        //==========================================================================
        // 第 40 轮（用户要求）：极性翻转（相位翻转 180°）—— 波形整体乘 -1。
        // 它不是延迟/滤波，正负掉个头而已。用途：与另一路同源信号相减（互消）、
        // 纠正反相录音、或做"相位打点"的前置。
        // 无参数（节点本身即开关）；要旁通就把上游直连出去（断开本节点）。
        //==========================================================================
        case UtilityKind::kPolarity:
        {
            for (int c = 0; c < in_channels; ++c)
                buffer.applyGain (c, 0, num_samples, -1.0f);
            break;
        }
        case UtilityKind::kMonoFold:
        {
            const float* in_l = buffer.getReadPointer (0);
            const float* in_r = in_channels > 1 ? buffer.getReadPointer (1) : in_l;
            float* out = buffer.getWritePointer (0);
            for (int s = 0; s < num_samples; ++s)
                out[s] = (in_l[s] + in_r[s]) * 0.5f;
            break;
        }
        case UtilityKind::kVolumeLin:
        {
            const float g = (float) GetParamPhysical (0);
            buffer.applyGain (g);
            break;
        }
        case UtilityKind::kVolumeDB:
        {
            const float g = juce::Decibels::decibelsToGain ((float) GetParamPhysical (0));
            buffer.applyGain (g);
            break;
        }
        //==========================================================================
        // 第 38 轮：推子（音量 dB + 声像）—— **与 TrackOutProcessor 里的推子
        // 完全同一套数学**（常数功率、中心归一化到单位增益、硬声像那侧 +3dB），
        // 这样"轨道推子挪到节点里"之后声音不会变。
        //   param 0 = 音量 dB（-60..+24；-60 视为静音）
        //   param 1 = 声像 -1..+1
        //==========================================================================
        case UtilityKind::kGainPan:
        {
            const float vol_db = (float) GetParamPhysical (0);
            const float pan = (float) GetParamPhysical (1);

            if (vol_db <= -60.0f)
            {
                buffer.clear();          // 归零：与推子拉到 -inf 一致
                break;
            }

            const float gain = juce::Decibels::decibelsToGain (vol_db);
            const float pan_normalize = juce::MathConstants<float>::sqrt2;
            const float track_angle = (pan + 1.0f) * juce::MathConstants<float>::pi / 4.0f;
            const float g_l = gain * std::cos (track_angle) * pan_normalize;
            const float g_r = gain * std::sin (track_angle) * pan_normalize;

            if (buffer.getNumChannels() >= 2)
            {
                buffer.applyGain (0, 0, num_samples, g_l);
                buffer.applyGain (1, 0, num_samples, g_r);
                for (int c = 2; c < buffer.getNumChannels(); ++c)
                    buffer.applyGain (c, 0, num_samples, gain);
            }
            else if (buffer.getNumChannels() == 1)
            {
                buffer.applyGain (gain);
            }

            //==================================================================
            // 第 40 轮（用户要求）：推子节点第 3 个参数 = 音高（半音），由弯音轮推动。
            // 第 60 轮：改用相位声码器（不再有"颤"）；0 半音时它内部**真旁通**
            //（直通、零延迟），所以没调 pitch 的轨道既不耗 CPU 也不加延迟。
            //==================================================================
            if (_pitch != nullptr)
            {
                const double semitones = GetParamPhysical (2);
                if (std::isfinite (semitones) && std::fabs (semitones) > 1.0e-6)
                {
                    _pitch->SetSemitones (semitones);
                    _pitch->Process (buffer, num_samples);
                }
            }
            break;
        }
        case UtilityKind::kBalance:
        {
            const float x = (float) GetParamPhysical (0);
            const float g_l = 1.0f - juce::jmax (0.0f, x);
            const float g_r = 1.0f - juce::jmax (0.0f, -x);
            buffer.applyGain (0, 0, num_samples, g_l);
            if (in_channels > 1)
                buffer.applyGain (1, 0, num_samples, g_r);
            break;
        }
        case UtilityKind::kPan:
        {
            const float x = (float) GetParamPhysical (0);
            // 第 13 轮修复：旧实现只检测右通道能量判单声道——L==R 的"单声道立体声"
            // （最常见：单声道源复制到两声道）被判成立体声，交叉混合后声像完全不动
            // （x=±1 时两通道都输出同一信号）= "pan 效果奇怪"。
            // 新判定：右通道无能量（真单声道）或左右一致（L==R 复制）都算单声道；
            // 立体声内容改用平衡式声像（衰减对侧，不做交叉混合）。
            float energy_r = 0.0f, energy_diff = 0.0f;
            const float* in_l = buffer.getReadPointer (0);
            const float* in_r = in_channels > 1 ? buffer.getReadPointer (1) : in_l;
            for (int s = 0; s < num_samples; s += 4)
            {
                energy_r += in_r[s] * in_r[s];
                const float d = in_l[s] - in_r[s];
                energy_diff += d * d;
            }
            const float n = juce::jmax (1.0f, (float) (num_samples / 4));
            energy_r = std::sqrt (energy_r / n);
            energy_diff = std::sqrt (energy_diff / n);
            _pan_energy_r = 0.9f * _pan_energy_r + 0.1f * energy_r;
            _pan_energy_diff = 0.9f * _pan_energy_diff + 0.1f * energy_diff;
            const bool mono_mode = _pan_energy_r < 0.00001f || _pan_energy_diff < 0.00001f;

            float* out_l = buffer.getWritePointer (0);
            float* out_r = buffer.getWritePointer (1);
            if (mono_mode)
            {
                // 单声道：恒功率真声相（-3dB 中心补偿：cos/sin(π/4)=0.707）
                const double angle = (x + 1.0) * juce::MathConstants<double>::pi / 4.0;
                const float c = (float) std::cos (angle);
                const float s = (float) std::sin (angle);
                for (int i = 0; i < num_samples; ++i)
                {
                    const float v = in_l[i];
                    out_l[i] = v * c;
                    out_r[i] = v * s;
                }
            }
            else
            {
                // 立体声：平衡式声像——pan 向右衰减左通道、pan 向左衰减右通道，
                // 对侧通道保持不变（无交叉泄漏，听感与主流 DAW 一致）。
                const float g_left = 1.0f - juce::jmax (0.0f, x);
                const float g_right = 1.0f - juce::jmax (0.0f, -x);
                for (int i = 0; i < num_samples; ++i)
                {
                    out_l[i] = in_l[i] * g_left;
                    out_r[i] = in_r[i] * g_right;
                }
            }
            break;
        }
        case UtilityKind::kDelayMs:
        case UtilityKind::kDelayBeats:
        {
            // 目标延迟（样本））
            double target = 0.0;
            if (_kind == UtilityKind::kDelayMs)
                target = GetParamPhysical (0) * _sample_rate / 1000.0;
            else
            {
                double bpm = 120.0;
                if (auto* playhead = getPlayHead())
                {
                    const auto info = playhead->getPosition();
                    if (info.hasValue() && info->getBpm().hasValue())
                        bpm = *info->getBpm();
                }
                target = GetParamPhysical (0) * 60.0 / bpm * _sample_rate;
            }
            // 第 13 轮修复：旧平滑系数 0.001/块 = 时间常数约 10 秒——改参数后
            // 延迟几乎不动（"delay 有问题"的直接表现）。改为按块时间（50ms 平滑）。
            const double block_seconds = juce::jmax (1.0, (double) num_samples) / _sample_rate;
            const double alpha = 1.0 - std::exp (-block_seconds / 0.05);
            _delay_samples_current += (target - _delay_samples_current) * alpha;

            const int delay_samples = (int) juce::jmax (0.0, _delay_samples_current);
            const int max_samples = _delay_line.getNumSamples();
            const int clamped_delay = juce::jmin (delay_samples, max_samples - 1);

            // 第 26 轮（用户报告"delay 完全没效果"）：原来是**纯延迟线**——
            // 输出只有延迟后的信号，没有干/湿混合，也没有反馈。
            // 默认 0ms 时输出 === 输入（毫无区别）；对持续音源即使 300ms 也几乎听不出
            // "整体后移"。这就是"delay 完全没效果"的真正原因（DSP 本身是对的，
            // DelayProbe 单元探针已验证 2000ms 时冲激落在 95999/96000）。
            // 现在改成主流 DAW 的回声延迟：
            //   out = dry * in + wet * delayed
            //   line[write] = in + delayed * feedback（有重复回声）
            // 参数 1 = Mix（0..1），参数 2 = Feedback（0..0.95，故意 <1 防自激）。
            const float mix = juce::jlimit (0.0f, 1.0f, (float) GetParamPhysical (1));
            const float feedback = juce::jlimit (0.0f, 0.95f, (float) GetParamPhysical (2));
            const float dry = 1.0f - mix;

            // 第 13 轮修复：旧实现每通道各跑一遍整块循环，共享 _delay_write——
            // 第二通道的写指针从第一通道结束位置继续，两通道环形缓冲错位
            // （右声道读到未写区域/延迟与左声道不一致）。改为逐样本跨通道交错。
            for (int s = 0; s < num_samples; ++s)
            {
                for (int c = 0; c < in_channels; ++c)
                {
                    const float in_value = buffer.getSample (c, s);
                    float* line = _delay_line.getWritePointer (c);
                    int read = _delay_write - clamped_delay;
                    if (read < 0)
                        read += max_samples;
                    const float delayed = line[read];
                    // 先读后写：反馈环取的是**上一圈**的值，不会本块内自激。
                    line[_delay_write] = in_value + delayed * feedback;
                    buffer.setSample (c, s, dry * in_value + mix * delayed);
                }
                if (++_delay_write >= max_samples)
                    _delay_write = 0;
            }
            break;
        }
        case UtilityKind::kHoldMs:
        case UtilityKind::kHoldBeats:
        {
            //======================================================================
            // 第 112 轮（用户："Delay 是指把一个音频信号存在那里，等一段时间
            // 再释放，而不是像常规语境的 Delay 效果"）：
            //
            // 旧 delay = 回声效果（干声立即输出 + 干湿混合 + 反馈重复）。
            // hold = 两阶段状态机：
            //   · 暂存期（Hold 时长）：输入写进环形缓冲，**输出静音**（存起来）；
            //   · 释放期（Hold 时长）：输出 = Hold 时长之前写进去的那段信号，
            //     原样放出来一次（无反馈、无重复、无干声直通）。
            // 释放期读到的正是同周期暂存期存下的那 H 个样本；释放期间写入的
            // 样本不会被下一周期读出（读指针偏移恒为 H，会跳过它们）——
            // 这是"攒一段、放一段"的门控语义，不是无损时间平移。
            // 冲激输入只会在 t=Hold 处出现**一次**，不会像回声那样重复衰减。
            // ★ Hold=0 视为直通（防止周期 0 导致全静音/除零）。
            //======================================================================
            double target = 0.0;
            if (_kind == UtilityKind::kHoldMs)
                target = GetParamPhysical (0) * _sample_rate / 1000.0;
            else
            {
                double bpm = 120.0;
                if (auto* playhead = getPlayHead())
                {
                    const auto info = playhead->getPosition();
                    if (info.hasValue() && info->getBpm().hasValue())
                        bpm = *info->getBpm();
                }
                target = GetParamPhysical (0) * 60.0 / bpm * _sample_rate;
            }
            const double block_seconds = juce::jmax (1.0, (double) num_samples) / _sample_rate;
            const double alpha = 1.0 - std::exp (-block_seconds / 0.05);
            _delay_samples_current += (target - _delay_samples_current) * alpha;

            const int max_samples = _delay_line.getNumSamples();
            if (max_samples < 2)
                break;
            const int hold_samples = juce::jlimit (
                0, max_samples - 1, (int) juce::jmax (0.0, _delay_samples_current));
            const float level = juce::jlimit (0.0f, 1.0f, (float) GetParamPhysical (1));

            if (hold_samples == 0)
                break;   // 直通：buffer 保持输入原样

            const int period = juce::jmax (2, hold_samples * 2);
            int phase = _hold_phase_samples % period;

            for (int s = 0; s < num_samples; ++s)
            {
                const bool releasing = phase >= hold_samples;
                for (int c = 0; c < in_channels; ++c)
                {
                    const float in_value = buffer.getSample (c, s);
                    float* line = _delay_line.getWritePointer (c);
                    line[_delay_write] = in_value;
                    if (releasing)
                    {
                        int read = _delay_write - hold_samples;
                        if (read < 0)
                            read += max_samples;
                        buffer.setSample (c, s, line[read] * level);
                    }
                    else
                    {
                        buffer.setSample (c, s, 0.0f);
                    }
                }
                if (++_delay_write >= max_samples)
                    _delay_write = 0;
                if (++phase >= period)
                    phase = 0;
            }
            _hold_phase_samples = phase;
            break;
        }
        case UtilityKind::kPitch:
        {
            //==========================================================================
            // 第 20 轮（用户问题 5）：pitch 变调，参数单位 = 音分（cent）。
            // 100 音分 = 半音，1200 音分 = 一个八度。
            //
            // **实际的 DSP 在 PitchShifter 里**（Source/Mix/MixPitchDsp.cpp）——
            // 刻意与 IO 节点分开：旧实现把跨块累积的读指针放在本处理器里，
            // 一旦该指针变成 NaN / 越界，`(int)NaN` = INT_MIN 就会越界读，
            // 表现为"一加载 pitch 就崩溃"，而且因为状态与 IO 节点共用，
            // 崩溃会连着影响同一处理器形态的其它节点。
            // 现在这里只做参数搬运；指针为空（未 prepare）时直通不处理，绝不越界。
            // 第 60 轮：实际 DSP 换成**相位声码器**（Source/Mix/MixPitchVocoder.cpp）。
            // 参数仍是音分（100 音分 = 半音）；内部换算成半音。
            // 这里只做参数搬运；指针为空（未 prepare）时直通不处理，绝不越界。
            if (_pitch != nullptr)
            {
                _pitch->SetSemitones (GetParamPhysical (0) / 100.0);
                _pitch->Process (buffer, num_samples);
            }
            break;
        }
        case UtilityKind::kAudioInput:
        case UtilityKind::kAudioOutput:
        {
            // 第 19 轮（用户问题 6）：图内音频入口/出口，各带一个增益参数（dB）。
            // a-in 把进入该图的信号摆到合适电平再进链路；a-out 在送往下一级之前
            // 做最后一级电平修正（不替代轨道推子）。
            const float gain = juce::Decibels::decibelsToGain ((float) GetParamPhysical (0));
            for (int c = 0; c < in_channels; ++c)
                buffer.applyGain (c, 0, num_samples, gain);
            break;
        }
        //==========================================================================
        // 第 145 轮（批次 1）：EQ 三段均衡（低架 / 中峰 / 高架）。
        // 参数：0 低频增益 1 低频频率 2 中频增益 3 中频频率 4 中频 Q
        //       5 高频增益 6 高频频率。
        // 增益 ≈ 0 dB 的频段**直通**（并把状态清零），避免"全零也带染色"。
        //==========================================================================
        case UtilityKind::kEq:
        {
            // 未 prepare 时直通（防御：UpdateEqCoefficients 里的 reset 可能重排
            // 滤波器内部状态内存，绝不能在音频线程首次发生）。
            if (! _eq_coef_ready)
                break;

            bool changed = false;
            for (int i = 0; i < 7 && ! changed; ++i)
            {
                const double v = GetParamPhysical (i);
                if (! std::isfinite (v) || std::fabs (v - _eq_cached[(size_t) i]) > 1.0e-6)
                    changed = true;
            }
            if (changed)
                UpdateEqCoefficients();   // 只改系数（栈上算 + 原地赋值），不分配

            const bool low_active  = std::fabs (_eq_cached[0]) > 0.001;
            const bool mid_active  = std::fabs (_eq_cached[2]) > 0.001;
            const bool high_active = std::fabs (_eq_cached[5]) > 0.001;

            const int eq_channels = juce::jmin (2, in_channels);
            for (int c = 0; c < eq_channels; ++c)
            {
                float* data = buffer.getWritePointer (c);
                if (! low_active)  _eq_low[c].reset();
                if (! mid_active)  _eq_mid[c].reset();
                if (! high_active) _eq_high[c].reset();

                for (int s = 0; s < num_samples; ++s)
                {
                    float x = data[s];
                    if (low_active)  x = _eq_low[c].processSample (x);
                    if (mid_active)  x = _eq_mid[c].processSample (x);
                    if (high_active) x = _eq_high[c].processSample (x);
                    data[s] = std::isfinite (x) ? x : 0.0f;   // 坏值清零
                }

                _eq_low[c].snapToZero();
                _eq_mid[c].snapToZero();
                _eq_high[c].snapToZero();
            }
            break;
        }
        //==========================================================================
        // 第 145 轮（批次 1）：压缩器（前馈、**零延迟**，第 2 批才做 lookahead+PDC）。
        //   参数：0 阈值 dB 1 压缩比 2 启动 ms 3 释放 ms 4 拐点 dB 5 补偿增益 dB
        //   检波：max(|L|,|R|) 立体声链接；attack/release 平滑的是**增益衰减量（dB）**。
        //==========================================================================
        case UtilityKind::kCompressor:
        {
            const auto comp_or = [] (double v, double fallback)
            {
                return std::isfinite (v) ? v : fallback;
            };

            const double threshold = juce::jlimit (-60.0, 0.0, comp_or (GetParamPhysical (0), -18.0));
            const double ratio     = juce::jlimit (1.0, 20.0, comp_or (GetParamPhysical (1), 4.0));
            const double attack_ms = juce::jlimit (0.1, 100.0, comp_or (GetParamPhysical (2), 10.0));
            const double release_ms = juce::jlimit (10.0, 1000.0, comp_or (GetParamPhysical (3), 120.0));
            const double knee      = juce::jlimit (0.0, 24.0, comp_or (GetParamPhysical (4), 6.0));
            const double makeup_db = juce::jlimit (0.0, 24.0, comp_or (GetParamPhysical (5), 0.0));

            // 时间常数只在参数变化时重算（exp 不进逐样本循环）。
            if (attack_ms != _comp_attack_ms_cached)
            {
                _comp_attack_ms_cached = attack_ms;
                _comp_attack_coef = std::exp (-1.0 / juce::jmax (1.0e-6, 0.001 * attack_ms * _sample_rate));
            }
            if (release_ms != _comp_release_ms_cached)
            {
                _comp_release_ms_cached = release_ms;
                _comp_release_coef = std::exp (-1.0 / juce::jmax (1.0e-6, 0.001 * release_ms * _sample_rate));
            }

            const double inv_ratio = 1.0 / ratio;
            const double slope = 1.0 - inv_ratio;          // 压缩段：gr = -x * slope
            const double knee_half = knee * 0.5;
            const bool soft_knee = knee > 1.0e-6;

            float* out_l = buffer.getWritePointer (0);
            float* out_r = in_channels > 1 ? buffer.getWritePointer (1) : nullptr;

            for (int s = 0; s < num_samples; ++s)
            {
                const float l_in = out_l[s];
                const float r_in = out_r != nullptr ? out_r[s] : l_in;
                float det = juce::jmax (std::fabs (l_in), std::fabs (r_in));
                if (! std::isfinite (det))
                    det = 0.0f;

                const double level_db = juce::Decibels::gainToDecibels (det, -100.0f);
                const double x = level_db - threshold;

                // 软拐点（标准公式）；knee = 0 退化成硬拐点。
                double gr_db = 0.0;
                if (soft_knee)
                {
                    if (x <= -knee_half)
                        gr_db = 0.0;
                    else if (x >= knee_half)
                        gr_db = -x * slope;
                    else
                    {
                        const double t = x + knee_half;
                        gr_db = (inv_ratio - 1.0) * t * t / (2.0 * knee);
                    }
                }
                else if (x > 0.0)
                {
                    gr_db = -x * slope;
                }

                // attack 作用在"增益变小"（gr 更负）的方向，release 作用在回升方向。
                const double coef = gr_db < _comp_env_db ? _comp_attack_coef : _comp_release_coef;
                _comp_env_db = coef * _comp_env_db + (1.0 - coef) * gr_db;

                // 第 176 轮（性能）：压缩器逐样本求增益，pow → exp2（每样本省掉一次 pow）。
                double gain = std::exp2 ((_comp_env_db + makeup_db) * 0.16609640474436813);
                if (! std::isfinite (gain))
                    gain = 0.0;

                const float g = (float) gain;
                out_l[s] = std::isfinite (l_in * g) ? l_in * g : 0.0f;
                if (out_r != nullptr)
                    out_r[s] = std::isfinite (r_in * g) ? r_in * g : 0.0f;
            }
            break;
        }
        //==========================================================================
        // 第 176 轮（用户："做内置limiter"）：内置限幅器。
        //   参数：0 阈值 dB（= 输出上限） 1 释放 ms 2 补偿增益 dB
        //   零延迟：先乘补偿增益，再按"每样本跨声道峰值"瞬时压下到阈值以内，
        //   增益按 Release 指数回升。逐样本峰值绝不会超过阈值（样本峰值意义上
        //   的砖墙；采样间真峰值由主输出/导出限幅器负责）。
        //==========================================================================
        case UtilityKind::kLimiter:
        {
            const double thresh_db = juce::jlimit (-36.0, 0.0, GetParamPhysical (0));
            const double release_ms = juce::jlimit (1.0, 2000.0, GetParamPhysical (1));
            const double makeup_db = juce::jlimit (0.0, 24.0, GetParamPhysical (2));
            const float ceiling = (float) juce::Decibels::decibelsToGain (thresh_db);
            const float makeup = (float) juce::Decibels::decibelsToGain (makeup_db);

            if (release_ms != _lim_release_ms_cached)
            {
                _lim_release_ms_cached = release_ms;
                _lim_release_coef = std::exp (-1.0 / (release_ms * 0.001 * _sample_rate));
            }
            const float rel = (float) _lim_release_coef;
            const int channels = juce::jmin (2, buffer.getNumChannels());
            if (channels <= 0)
                break;

            if (ceiling <= 1.0e-6f || makeup <= 1.0e-6f)
            {
                buffer.clear();
                _lim_gain_env = 1.0f;
                break;
            }

            float env = _lim_gain_env;
            for (int s = 0; s < num_samples; ++s)
            {
                float peak = 0.0f;
                for (int c = 0; c < channels; ++c)
                    peak = juce::jmax (peak, std::abs (buffer.getReadPointer (c)[s] * makeup));

                float target = 1.0f;
                if (peak > ceiling)
                    target = ceiling / peak;

                if (target < env)
                    env = target;                         // 瞬时压下（砖墙）
                else
                    env = target + (env - target) * rel;  // 指数回升

                const float g = env * makeup;
                for (int c = 0; c < channels; ++c)
                    buffer.getWritePointer (c)[s] *= g;
            }
            _lim_gain_env = env;
            break;
        }
        //==========================================================================
        // 第 145 轮（批次 1）：混响（Freeverb + 预延迟）。
        //   参数：0 房间大小 1 阻尼 2 预延迟 ms 3 宽度 4 干湿
        //   ★ 预延迟只作用于**湿声**：干声先备份，Freeverb 只算湿声（dryLevel=0），
        //     最后手动交叉 out = dry*(1-mix) + wet*mix。这样 mix=0 是绝对直通，
        //     不会因为预延迟把干声也推后。
        //   ★ Freeverb 的 wet/dry 内部按 wet×3 / dry×2 缩放，直接传 0..1 会让
        //     mix=0 时干声变成 2 倍（+6dB），所以这里折算成 wetLevel = mix/3。
        //==========================================================================
        case UtilityKind::kReverb:
        {
            const float room = juce::jlimit (0.0f, 1.0f, (float) GetParamPhysical (0));
            const float damping = juce::jlimit (0.0f, 1.0f, (float) GetParamPhysical (1));
            const float predelay_ms = (float) juce::jlimit (0.0, 200.0, GetParamPhysical (2));
            const float width = juce::jlimit (0.0f, 1.0f, (float) GetParamPhysical (3));
            const float mix = juce::jlimit (0.0f, 1.0f, (float) GetParamPhysical (4));

            // 干湿 ≈ 0：完全直通（连预延迟都不做）——"加节点不调参 = 声音不变"。
            // 但仍然把输入写进预延迟环形缓冲（只写不读），避免重新启用干湿时
            // 读到旁通期间遗留的旧样本（会放出一小段陈旧音频）。
            if (mix <= 1.0e-4f)
            {
                if (_predelay_len > 0 && _predelay_buffer.getNumSamples() >= _predelay_len)
                {
                    if (_predelay_write < 0 || _predelay_write >= _predelay_len)
                        _predelay_write = 0;
                    const int keep_channels = juce::jmin (2, buffer.getNumChannels());
                    for (int s = 0; s < num_samples; ++s)
                    {
                        for (int c = 0; c < keep_channels; ++c)
                            _predelay_buffer.getWritePointer (c)[_predelay_write]
                                = buffer.getSample (c, s);
                        if (++_predelay_write >= _predelay_len)
                            _predelay_write = 0;
                    }
                }
                break;
            }

            if (room != _reverb_cached[0] || damping != _reverb_cached[1]
                || width != _reverb_cached[2] || mix != _reverb_cached[3])
            {
                juce::Reverb::Parameters params;
                params.roomSize = room;
                params.damping = damping;
                params.wetLevel = mix / 3.0f;   // Freeverb 湿声增益 = wetLevel × 3 = mix
                params.dryLevel = 0.0f;         // 干声由本函数末尾手动混合
                params.width = width;
                params.freezeMode = 0.0f;
                _reverb.setParameters (params);
                _reverb_cached = { room, damping, width, mix, predelay_ms };
            }
            else
            {
                _reverb_cached[4] = predelay_ms;
            }

            // 预延迟：每声道一条环形缓冲；delay = 0 时读指针 = 写指针（等价直连），
            // 仍然写入历史，避免"从 0 切到有预延迟"时读到陈旧样本。
            if (_predelay_len > 0 && _predelay_buffer.getNumSamples() >= _predelay_len
                && _predelay_buffer.getNumChannels() >= 1)
            {
                const int len = _predelay_len;
                if (_predelay_write < 0 || _predelay_write >= len)
                    _predelay_write = 0;

                const int delay_samples = juce::jlimit (
                    0, len - 1, (int) std::lround (predelay_ms * _sample_rate / 1000.0));
                const int pre_channels = juce::jmin (2, buffer.getNumChannels());

                for (int s = 0; s < num_samples; ++s)
                {
                    for (int c = 0; c < pre_channels; ++c)
                    {
                        float* line = _predelay_buffer.getWritePointer (c);
                        const float in_value = buffer.getSample (c, s);
                        line[_predelay_write] = in_value;
                        int read = _predelay_write - delay_samples;
                        if (read < 0)
                            read += len;
                        buffer.setSample (c, s, line[read]);
                    }
                    if (++_predelay_write >= len)
                        _predelay_write = 0;
                }
            }

            // 干声备份（预延迟/混响只作用于湿声）。
            const int dry_channels = juce::jmin (2, buffer.getNumChannels());
            const int n = juce::jmin (num_samples, _reverb_dry.getNumSamples());
            if (n <= 0 || dry_channels <= 0 || _reverb_dry.getNumChannels() < dry_channels)
                break;
            for (int c = 0; c < dry_channels; ++c)
                _reverb_dry.copyFrom (c, 0, buffer, c, 0, n);

            if (buffer.getNumChannels() >= 2)
                _reverb.processStereo (buffer.getWritePointer (0), buffer.getWritePointer (1), n);
            else
                _reverb.processMono (buffer.getWritePointer (0), n);

            // 干湿交叉。
            const float dry_gain = 1.0f - mix;
            for (int c = 0; c < dry_channels; ++c)
            {
                float* out = buffer.getWritePointer (c);
                const float* dry = _reverb_dry.getReadPointer (c);
                for (int s = 0; s < n; ++s)
                {
                    const float v = dry[s] * dry_gain + out[s] * mix;
                    out[s] = std::isfinite (v) ? v : 0.0f;
                }
            }
            break;
        }
        case UtilityKind::kMeter:
        {
            // 真峰值 + RMS（0.1s 窗口累积后快照到 UI 原子）
            float peak_l = 0.0f, peak_r = 0.0f;
            const float* in_l = buffer.getReadPointer (0);
            const float* in_r = in_channels > 1 ? buffer.getReadPointer (1) : in_l;
            for (int s = 0; s < num_samples; ++s)
            {
                const float l = in_l[s];
                const float r = in_r[s];
                peak_l = juce::jmax (peak_l, std::fabs (l));
                peak_r = juce::jmax (peak_r, std::fabs (r));
                _rms_acc_l += (double) l * l;
                _rms_acc_r += (double) r * r;
            }
            _rms_count += num_samples;
            const int window = (int) (_sample_rate * 0.1);
            if (_rms_count >= window)
            {
                const double n = (double) _rms_count;
                _ui_rms_l.store ((float) std::sqrt (_rms_acc_l / n), std::memory_order_relaxed);
                _ui_rms_r.store ((float) std::sqrt (_rms_acc_r / n), std::memory_order_relaxed);
                _rms_acc_l = _rms_acc_r = 0.0;
                _rms_count = 0;
            }
            _block_peak_l = juce::jmax (_block_peak_l, peak_l);
            _block_peak_r = juce::jmax (_block_peak_r, peak_r);
            // 峰值约 1.5s 衰减一次快照）
            static thread_local int peak_hold = 0;
            if (++peak_hold >= (int) (_sample_rate * 1.5 / juce::jmax (1, num_samples)))
            {
                _ui_peak_l.store (_block_peak_l, std::memory_order_relaxed);
                _ui_peak_r.store (_block_peak_r, std::memory_order_relaxed);
                _block_peak_l = _block_peak_r = 0.0f;
                peak_hold = 0;
            }
            break;
        }
        case UtilityKind::kProbe:
        {
            const bool listen = GetParamPhysical (0) >= 0.5f;
            if (_tap != nullptr)
            {
                if (listen)
                {
                    const int n = juce::jmin (num_samples, _tap->buffer.getNumSamples());
                    for (int c = 0; c < 2; ++c)
                    {
                        if (c < in_channels)
                            _tap->buffer.copyFrom (c, 0, buffer.getReadPointer (c), n);
                        else
                            _tap->buffer.clear (c, 0, n);
                    }
                    _tap->samples.store (n, std::memory_order_relaxed);
                    _tap->listening.store (true, std::memory_order_relaxed);
                }
                else
                {
                    _tap->samples.store (0, std::memory_order_relaxed);
                    _tap->listening.store (false, std::memory_order_relaxed);
                }
            }
            break;
        }
        case UtilityKind::kEnv:
        {
            // 第 13 轮：一次性包络增益。触发（音符开始/音频片段开始）由
            // 引擎触发状态传递；generation 变化 -> 从头重放（未播完中断重来）。
            double env_value = 1.0;
            if (_env_trigger != nullptr)
            {
                const int generation = _env_trigger->generation.load (std::memory_order_relaxed);
                if (generation != _env_last_generation)
                {
                    _env_last_generation = generation;
                    _env_trigger_beat = _env_trigger->beat.load (std::memory_order_relaxed);
                }
                if (_env_last_generation > 0 && _env_trigger->playing != nullptr
                    && _env_trigger->playhead_beats != nullptr
                    && _env_trigger->playing->load (std::memory_order_relaxed))
                {
                    const double now = _env_trigger->playhead_beats->load (std::memory_order_relaxed);
                    const double rel = now - _env_trigger_beat;
                    if (rel < 0.0)
                        env_value = 1.0;   // 触发拍在未来（回绕前）：未开始
                    else
                        env_value = EvaluateEnvValue (rel);   // 播完保持最后值
                }
            }
            // 包络作为增益施加到输入信号（两通道）。
            if (std::fabs (env_value - 1.0) > 1e-9f)
            {
                for (int c = 0; c < in_channels; ++c)
                    buffer.applyGain (c, 0, num_samples, (float) env_value);
            }
            break;
        }
        //======================================================================
        // 第 148 轮（批次 4）：内置采样器（kSampler）。
        // ★ 音频线程纪律：本 case 零分配 / 不加锁（除块开头拷贝采样 shared_ptr
        //   的一次微秒级短锁）/ 不抛异常。
        //   · NoteOn -> 按 (音符 - 根音) 与"音高跨度"夹住的半音差算速率
        //     （rate = pow(2, st/12) × 源/引擎采样率换算）；从空闲 voice 起音，
        //     没有空闲就偷触发序号最老的（复音上限 8）。
        //   · NoteOff（力度 0 的 NoteOn 同义）-> 全部同音 voice 进 ADSR 释放。
        //   · 循环开 = 整个采样回环（第一版不做 loop 点 / crossfade）。
        //   · 输出立体声（单声道采样复制到左右两声道）。
        //======================================================================
        case UtilityKind::kSampler:
        {
            buffer.clear();

            // 采样数据：块开头短锁拷贝 shared_ptr（发布方只换指针，不改内容）。
            std::shared_ptr<const juce::AudioBuffer<float>> sample;
            {
                const juce::ScopedLock sl (_sampler_lock);
                sample = _sampler_buffer;
            }
            if (sample == nullptr || sample->getNumSamples() <= 0)
                break;

            const int sample_channels = juce::jmin (2, sample->getNumChannels());
            const float* src_l = sample->getReadPointer (0);
            const float* src_r = sample_channels > 1 ? sample->getReadPointer (1) : nullptr;
            const int sample_length = sample->getNumSamples();

            // 参数快照（原子量；块内保持不变）。
            const int root_note = juce::jlimit (24, 96, juce::roundToInt (GetParamPhysical (0)));
            const int span = juce::jlimit (1, 48, juce::roundToInt (GetParamPhysical (1)));
            const double rate_ratio = _sampler_source_rate / juce::jmax (1.0, _sample_rate);
            const bool loop = GetParamPhysical (5) >= 0.5;
            juce::ADSR::Parameters adsr_params;
            adsr_params.attack = (float) juce::jmax (0.0, GetParamPhysical (2) / 1000.0);
            adsr_params.decay = 0.001f;
            adsr_params.sustain = 1.0f;   // 只有 A / R：按住时保持满幅
            adsr_params.release = (float) juce::jmax (0.001, GetParamPhysical (3) / 1000.0);

            //------------------------------------------------------------------
            // 1) MIDI 事件（按块内样本偏移生效；只消费 NoteOn / NoteOff）。
            //------------------------------------------------------------------
            for (const auto metadata : midi)
            {
                const auto& message = metadata.getMessage();
                const int position = metadata.samplePosition;

                if (message.isNoteOn())
                {
                    if (message.getVelocity() == 0)
                    {
                        // 力度 0 的 NoteOn = NoteOff（MIDI 惯例，见 kMidiTranspose 注释）。
                        for (auto& voice : _sampler_voices)
                            if (voice.active && voice.note == message.getNoteNumber())
                                voice.adsr.noteOff();
                        continue;
                    }

                    // 起音：先找空闲 voice；没有就偷触发序号最老的（被偷音重头播）。
                    SamplerVoice* voice = nullptr;
                    for (auto& v : _sampler_voices)
                        if (! v.active) { voice = &v; break; }
                    if (voice == nullptr)
                    {
                        for (auto& v : _sampler_voices)
                            if (voice == nullptr || v.order < voice->order)
                                voice = &v;
                    }

                    voice->active = true;
                    voice->note = message.getNoteNumber();
                    voice->start_sample = juce::jlimit (0, num_samples, position);
                    voice->read_pos = 0.0;
                    voice->order = ++_sampler_voice_seq;
                    const int semitones = juce::jlimit (-span, span, voice->note - root_note);
                    voice->rate = std::pow (2.0, (double) semitones / 12.0) * rate_ratio;
                    // 第 154 轮：力度参与音量（vel/127 的 1.5 次幂；1.0 次幂太"软"，
                    // 2.0 次幂轻触几乎听不见，1.5 是常见的折中）。
                    const double vel01 = (double) juce::jlimit (1, 127,
                                                                (int) message.getVelocity())
                                          / 127.0;
                    voice->gain = (float) std::pow (vel01, 1.5);
                    voice->adsr.reset();
                    voice->adsr.setSampleRate (_sample_rate);
                    voice->adsr.setParameters (adsr_params);
                    voice->adsr.noteOn();
                }
                else if (message.isNoteOff())
                {
                    for (auto& voice : _sampler_voices)
                        if (voice.active && voice.note == message.getNoteNumber())
                            voice.adsr.noteOff();
                }
            }

            // 活跃 voice 的包络参数随块刷新（起音/释音旋钮即时生效；
            // setParameters 只写结构体字段，无分配）。
            for (auto& voice : _sampler_voices)
                if (voice.active)
                    voice.adsr.setParameters (adsr_params);

            //------------------------------------------------------------------
            // 2) 渲染 voice（线性插值重采样；直接累加进输出缓冲）。
            //------------------------------------------------------------------
            float* out_l = buffer.getWritePointer (0);
            float* out_r = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : out_l;
            const float gain = juce::Decibels::decibelsToGain ((float) GetParamPhysical (4));

            for (auto& voice : _sampler_voices)
            {
                if (! voice.active)
                    continue;

                const int begin = juce::jmin (voice.start_sample, num_samples);
                double pos = voice.read_pos;
                for (int s = begin; s < num_samples; ++s)
                {
                    if (pos >= (double) sample_length)
                    {
                        if (! loop)
                        {
                            voice.active = false;   // 不循环：一播完就回收 voice
                            break;
                        }
                        pos -= (double) sample_length;   // 整采样回环
                    }
                    const int i0 = (int) pos;
                    const int i1 = juce::jmin (i0 + 1, sample_length - 1);
                    const float frac = (float) (pos - (double) i0);
                    const float env = voice.adsr.getNextSample();
                    const float l = src_l[i0] + (src_l[i1] - src_l[i0]) * frac;
                    const float r = src_r != nullptr
                                        ? src_r[i0] + (src_r[i1] - src_r[i0]) * frac
                                        : l;   // 单声道采样复制到左右
                    out_l[s] += l * env * gain * voice.gain;
                    out_r[s] += r * env * gain * voice.gain;
                    pos += voice.rate;
                }
                voice.read_pos = pos;
                voice.start_sample = 0;   // 块内偏移只对起始块生效
                // 包络已走完（释放结束）的 voice 回收。
                if (voice.active && ! voice.adsr.isActive())
                    voice.active = false;
            }
            break;
        }

        //======================================================================
        // 第 153 轮：原生 SF2 采样器（kSf2）。
        //   · 预置 = 若干 zone（键位/力度分区）+ 扁平 PCM；一个 NoteOn 可能命中
        //     多个 zone（力度分层），每个 zone 起一个 voice（64 复音，偷最老）。
        //   · 包络按 SF2 的 delay/attack/hold/decay/sustain/release 六段自己算
        //     （juce::ADSR 没有 delay/hold，直接用会让音色"提前进衰减"）。
        //   · 循环：sampleModes bit0；mode==3 表示"按住循环、松键后直放到结尾"。
        //   · 全局 zone（预置层 / 乐器层各可有一个）在 Sf2Bank::BuildPreset 里
        //     已经摊平进每个 zone，渲染端不用关心。
        //   · 力度 → 衰减按 SF2 默认调制器（每差 1 级 0.4 dB）。
        // ★ 音频线程纪律同 kSampler：零分配 / 短锁拷贝 shared_ptr / 不碰模型。
        //======================================================================
        case UtilityKind::kSf2:
        {
            buffer.clear();

            std::shared_ptr<const Sf2PresetData> preset;
            {
                const juce::ScopedLock sl (_sf2_lock);
                preset = _sf2_preset;
            }
            if (preset == nullptr || preset->zones.empty() || preset->samples.empty())
                break;

            const float out_gain = juce::Decibels::decibelsToGain ((float) GetParamPhysical (0));
            const double release_scale = juce::jlimit (0.1, 10.0, GetParamPhysical (1));

            //--------------------------------------------------------------------------
            // 第 166 轮（用户："SF2 采样器没有和其他有统一标准（ADSR）"）：
            // 参数 2..5 = 起音 / 衰减 / 持续 / 释音（与 3x Osc、Bit Invader 同名同量纲）。
            // 语义是**叠加在音色库自带包络之上**（默认 0/0/1/0 = 完全跟随音色）：
            //   起音  = 音色起音 + 这里的毫秒（想让音头更软就往右拧）；
            //   衰减  = 音色衰减 + 这里的毫秒；
            //   持续  = 音色持续电平 × 这里的比例（100% = 原样）；
            //   释音  = 音色释音 × 释音倍率 + 这里的毫秒。
            // 这样既"统一了标准"（四个旋钮人人都有），又不会把一个精心做好的
            // SF2 音色的包络一把抹平。
            //--------------------------------------------------------------------------
            const double ui_attack = juce::jmax (0.0, GetParamPhysical (2) / 1000.0);
            const double ui_decay = juce::jmax (0.0, GetParamPhysical (3) / 1000.0);
            const float ui_sustain = (float) juce::jlimit (0.0, 1.0, GetParamPhysical (4));
            const double ui_release = juce::jmax (0.0, GetParamPhysical (5) / 1000.0);
            const int zone_count = (int) preset->zones.size();

            //------------------------------------------------------------------
            // 1) MIDI（块内偏移生效；只消费 NoteOn / NoteOff）
            //------------------------------------------------------------------
            for (const auto metadata : midi)
            {
                const auto& message = metadata.getMessage();
                const int position = juce::jlimit (0, num_samples, metadata.samplePosition);

                if (message.isNoteOff()
                    || (message.isNoteOn() && message.getVelocity() == 0))
                {
                    const int note = message.getNoteNumber();
                    for (auto& voice : _sf2_voices)
                    {
                        if (! voice.active || voice.note != note || voice.released)
                            continue;
                        voice.released = true;
                        voice.release_start = voice.env;
                        voice.stage = 5;
                        voice.stage_time = 0.0;
                    }
                    continue;
                }

                if (! message.isNoteOn())
                    continue;

                const int note = juce::jlimit (0, 127, (int) message.getNoteNumber());
                const int velocity = juce::jlimit (1, 127, (int) message.getVelocity());

                // 力度 → 衰减：SF2 默认调制器（0.4 dB / 级）。
                const float vel_gain = (float) juce::Decibels::decibelsToGain (
                    -(double) (127 - velocity) * 0.4);

                for (int zi = 0; zi < zone_count; ++zi)
                {
                    const auto& zone = preset->zones[(size_t) zi];
                    if (! zone.Matches (note, velocity))
                        continue;

                    // 起音：先找空闲 voice；没有就偷触发序号最老的。
                    Sf2Voice* voice = nullptr;
                    for (auto& v : _sf2_voices)
                        if (! v.active) { voice = &v; break; }
                    if (voice == nullptr)
                    {
                        for (auto& v : _sf2_voices)
                            if (voice == nullptr || v.order < voice->order)
                                voice = &v;
                    }

                    voice->active = true;
                    voice->released = false;
                    voice->note = note;
                    voice->zone = zi;
                    voice->start_sample = position;
                    voice->pos = 0.0;
                    voice->order = ++_sf2_voice_seq;
                    voice->stage = 0;
                    voice->stage_time = 0.0;
                    voice->env = 0.0f;
                    voice->release_start = 0.0f;

                    // 速率 = 采样率换算 × 2^((音高差×scale + 调音音分)/12)
                    // 公式只有一处权威（Sf2Bank.h 的 ComputeSf2PlaybackRate）。
                    voice->rate = ComputeSf2PlaybackRate (zone, note, _sample_rate,
                                                          preset->sample_rate);

                    const float theta = (juce::jlimit (-1.0f, 1.0f, zone.pan) + 1.0f)
                                        * (juce::MathConstants<float>::pi * 0.25f);
                    voice->gain_l = std::cos (theta) * zone.gain * vel_gain * out_gain;
                    voice->gain_r = std::sin (theta) * zone.gain * vel_gain * out_gain;
                }
            }

            //------------------------------------------------------------------
            // 2) 渲染（线性插值重采样 + 六段包络）
            //------------------------------------------------------------------
            float* out_l = buffer.getWritePointer (0);
            float* out_r = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : out_l;
            const double dt = 1.0 / juce::jmax (1.0, _sample_rate);

            for (auto& voice : _sf2_voices)
            {
                if (! voice.active)
                    continue;

                const auto& zone = preset->zones[(size_t) voice.zone];
                const float* src = preset->samples.data() + (size_t) zone.offset;
                const int zone_len = juce::jmin (zone.length,
                                                 (int) preset->samples.size() - zone.offset);
                if (zone_len <= 1)
                {
                    voice.active = false;
                    continue;
                }

                const bool looping = zone.loop && (! voice.released || ! zone.loop_until_release);
                const double release_sec = juce::jmax (0.001,
                                                       zone.release_sec * release_scale + ui_release);
                // 第 166 轮：统一 ADSR 的四段有效时长/电平（音色值 + 界面叠加）。
                const double env_attack = zone.attack_sec + ui_attack;
                const double env_decay = zone.decay_sec + ui_decay;
                const float env_sustain = juce::jlimit (0.0f, 1.0f,
                                                        zone.sustain_level * ui_sustain);

                const int begin = juce::jmin (voice.start_sample, num_samples);
                double pos = voice.pos;

                for (int s = begin; s < num_samples; ++s)
                {
                    // ---- 包络 ----
                    switch (voice.stage)
                    {
                        case 0:   // delay
                            voice.stage_time += dt;
                            if (voice.stage_time >= zone.delay_sec)
                            {
                                voice.stage = 1;
                                voice.stage_time = 0.0;
                            }
                            break;
                        case 1:   // attack
                            if (env_attack <= 0.0005)
                            {
                                voice.env = 1.0f;
                                voice.stage = 2;
                                voice.stage_time = 0.0;
                            }
                            else
                            {
                                voice.env += (float) (dt / env_attack);
                                if (voice.env >= 1.0f)
                                {
                                    voice.env = 1.0f;
                                    voice.stage = 2;
                                    voice.stage_time = 0.0;
                                }
                            }
                            break;
                        case 2:   // hold
                            voice.stage_time += dt;
                            if (voice.stage_time >= zone.hold_sec)
                            {
                                voice.stage = 3;
                                voice.stage_time = 0.0;
                            }
                            break;
                        case 3:   // decay
                            if (env_decay <= 0.0005)
                            {
                                voice.env = env_sustain;
                                voice.stage = 4;
                            }
                            else
                            {
                                voice.env -= (float) (dt * (1.0 - (double) env_sustain)
                                                      / env_decay);
                                if (voice.env <= env_sustain)
                                {
                                    voice.env = env_sustain;
                                    voice.stage = 4;
                                }
                            }
                            break;
                        case 4:   // sustain
                            voice.env = env_sustain;
                            break;
                        case 5:   // release（从松键瞬间的幅度线性落到 0）
                            voice.env -= (float) ((double) voice.release_start / release_sec * dt);
                            if (voice.env <= 0.0f)
                            {
                                voice.env = 0.0f;
                                voice.active = false;
                            }
                            break;
                        default:
                            break;
                    }

                    if (! voice.active)
                        break;

                    // ---- 循环 / 结尾 ----
                    if (looping && zone.loop_end > zone.loop_start
                        && pos >= (double) zone.loop_end)
                    {
                        const double span = (double) (zone.loop_end - zone.loop_start);
                        pos = (double) zone.loop_start
                              + std::fmod (pos - (double) zone.loop_end, span);
                    }
                    else if (pos >= (double) zone_len)
                    {
                        voice.active = false;   // 不循环（或已松键的循环到释音）：播完回收
                        break;
                    }

                    const int i0 = juce::jlimit (0, zone_len - 1, (int) pos);
                    const int i1 = juce::jmin (i0 + 1, zone_len - 1);
                    const float frac = (float) (pos - (double) i0);
                    const float sample = src[i0] + (src[i1] - src[i0]) * frac;
                    const float value = sample * voice.env;

                    out_l[s] += value * voice.gain_l;
                    out_r[s] += value * voice.gain_r;
                    pos += voice.rate;
                }

                voice.pos = pos;
                voice.start_sample = 0;   // 块内偏移只对起始块生效
            }
            break;
        }

        //======================================================================
        // 第 154 轮：内置乐器 3x Osc（三振荡器 + ADSR）。
        //   · 三路独立：波形 / 音量 / 半音偏移；波形定义在 Mix/Osc3Wave.h，
        //     与节点卡预览、乐器界面窗口共用同一份函数（否则界面上的曲线是假的）。
        //   · 锯齿 / 方波走 polyBLEP 抗混叠；每 voice 三路相位累加器。
        //   · 力度：vel/127 的 1.5 次幂（比线性更接近听感），再乘总增益。
        //   · 包络：juce::ADSR（A/D/S/R）—— 这次的 衰减/持续 真的参与渲染。
        //   · 音频线程纪律：零分配、无锁、不碰模型。
        //======================================================================
        case UtilityKind::kOsc3:
        {
            buffer.clear();

            const int shape[3] = {
                juce::jlimit (0, 4, juce::roundToInt (GetParamPhysical (0))),
                juce::jlimit (0, 4, juce::roundToInt (GetParamPhysical (3))),
                juce::jlimit (0, 4, juce::roundToInt (GetParamPhysical (6)))
            };
            const float osc_gain[3] = {
                (float) juce::jlimit (0.0, 1.0, GetParamPhysical (1)),
                (float) juce::jlimit (0.0, 1.0, GetParamPhysical (4)),
                (float) juce::jlimit (0.0, 1.0, GetParamPhysical (7))
            };
            const double osc_semi[3] = {
                juce::jlimit (-24.0, 24.0, GetParamPhysical (2)),
                juce::jlimit (-24.0, 24.0, GetParamPhysical (5)),
                juce::jlimit (-24.0, 24.0, GetParamPhysical (8))
            };

            juce::ADSR::Parameters adsr_params;
            adsr_params.attack = (float) juce::jmax (0.0, GetParamPhysical (9) / 1000.0);
            adsr_params.decay = (float) juce::jmax (0.0, GetParamPhysical (10) / 1000.0);
            adsr_params.sustain = (float) juce::jlimit (0.0, 1.0, GetParamPhysical (11));
            adsr_params.release = (float) juce::jmax (0.001, GetParamPhysical (12) / 1000.0);
            const float out_gain = juce::Decibels::decibelsToGain ((float) GetParamPhysical (13));

            //------------------------------------------------------------------
            // 1) MIDI（块内偏移生效；NoteOff / 力度 0 的 NoteOn 都进释音）
            //------------------------------------------------------------------
            for (const auto metadata : midi)
            {
                const auto& message = metadata.getMessage();
                const int position = juce::jlimit (0, num_samples, metadata.samplePosition);

                if (message.isNoteOff()
                    || (message.isNoteOn() && message.getVelocity() == 0))
                {
                    const int note = message.getNoteNumber();
                    for (auto& voice : _osc3_voices)
                        if (voice.active && voice.note == note)
                            voice.adsr.noteOff();
                    continue;
                }

                if (! message.isNoteOn())
                    continue;

                const int note = juce::jlimit (0, 127, (int) message.getNoteNumber());
                const int velocity = juce::jlimit (1, 127, (int) message.getVelocity());

                // 起音：先找空闲 voice；没有就偷触发序号最老的。
                Osc3Voice* voice = nullptr;
                for (auto& v : _osc3_voices)
                    if (! v.active) { voice = &v; break; }
                if (voice == nullptr)
                {
                    for (auto& v : _osc3_voices)
                        if (voice == nullptr || v.order < voice->order)
                            voice = &v;
                }

                voice->active = true;
                voice->note = note;
                voice->start_sample = position;
                voice->order = ++_osc3_voice_seq;
                for (int o = 0; o < 3; ++o)
                {
                    voice->phase[o] = 0.0;
                    voice->noise[o] = (juce::uint32) (o + 1) + (voice->order << 3);
                }

                const double vel01 = (double) velocity / 127.0;
                voice->gain = (float) (std::pow (vel01, 1.5) * (double) out_gain);

                // 音高 -> 每样本相位增量（块内不再算 pow）。
                const double base_freq = 440.0 * std::pow (2.0, ((double) note - 69.0) / 12.0);
                const double sr = juce::jmax (1.0, _sample_rate);
                for (int o = 0; o < 3; ++o)
                    voice->dt[o] = juce::jlimit (0.0, 0.49,
                                                 base_freq * std::pow (2.0, osc_semi[o] / 12.0) / sr);

                voice->adsr.reset();
                voice->adsr.setSampleRate (_sample_rate);
                voice->adsr.setParameters (adsr_params);
                voice->adsr.noteOn();
            }

            //------------------------------------------------------------------
            // 2) 渲染（三路求和 × ADSR × 力度增益）
            //------------------------------------------------------------------
            float* out_l = buffer.getWritePointer (0);
            float* out_r = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : out_l;

            for (auto& voice : _osc3_voices)
            {
                if (! voice.active)
                    continue;

                // 包络参数随块刷新（起音/衰减/持续/释音旋钮即时生效）。
                voice.adsr.setParameters (adsr_params);

                const int begin = juce::jmin (voice.start_sample, num_samples);
                for (int s = begin; s < num_samples; ++s)
                {
                    const float env = voice.adsr.getNextSample();
                    float value = 0.0f;
                    for (int o = 0; o < 3; ++o)
                    {
                        value += Osc3WaveSample (shape[o], voice.phase[o], voice.dt[o],
                                                 voice.noise[o])
                                 * osc_gain[o];
                        double next = voice.phase[o] + voice.dt[o];
                        if (next >= 1.0)
                            next -= 1.0;
                        voice.phase[o] = next;
                    }
                    const float v = value * env * voice.gain;
                    out_l[s] += v;
                    out_r[s] += v;
                }

                voice.start_sample = 0;   // 块内偏移只对起始块生效
                if (! voice.adsr.isActive())
                    voice.active = false;
            }
            break;
        }

        //======================================================================
        // 第 156 轮：内置乐器 Bit Invader（手绘波表）。
        //   · 波形是**用户画的一张表**（64 点，消息线程发布）；块开头短锁拷一份
        //     shared_ptr 后只读，画波形不会让音频线程读到半张表。
        //   · 「周期」= 一个波形周期被量化成多少档（4..1024）。越小越"糙"：
        //     相当于把整张表重采样到 steps 个点，产生阶梯/位反转的 8-bit 味。
        //     表长固定，周期越短越糙。
        //   · 「插值」关掉就是纯阶梯（零阶保持），打开是线性插值 —— 两者的
        //     高频含量差别很大，是这类乐器的核心音色旋钮。
        //   · 没有发布过表时用解析锯齿（2*phase-1）兜底：**零分配**，绝不
        //     在音频线程里构造 vector。
        //   · 音频线程纪律：零分配（重采样缓冲在 prepareToPlay 就位）、无锁、
        //     不碰模型；音高在 NoteOn 时算成每样本增量，块内不做 pow。
        //======================================================================
        case UtilityKind::kBitInvader:
        {
            buffer.clear();

            const int steps = juce::jlimit (4, 1024, juce::roundToInt (GetParamPhysical (0)));
            const bool interp = GetParamPhysical (1) >= 0.5;
            const float vol = (float) juce::jlimit (0.0, 1.0, GetParamPhysical (2));
            const float pan = (float) juce::jlimit (-1.0, 1.0, GetParamPhysical (3));
            const double semi = juce::jlimit (-24.0, 24.0, GetParamPhysical (4));
            const double cents = juce::jlimit (-100.0, 100.0, GetParamPhysical (5));

            juce::ADSR::Parameters adsr_params;
            adsr_params.attack = (float) juce::jmax (0.0, GetParamPhysical (6) / 1000.0);
            adsr_params.decay = (float) juce::jmax (0.0, GetParamPhysical (7) / 1000.0);
            adsr_params.sustain = (float) juce::jlimit (0.0, 1.0, GetParamPhysical (8));
            adsr_params.release = (float) juce::jmax (0.001, GetParamPhysical (9) / 1000.0);
            const float out_gain = juce::Decibels::decibelsToGain ((float) GetParamPhysical (10));

            // 等功率声像（与 TrackOut 同一套数学）。
            const float pan_angle = (pan + 1.0f) * 0.25f * juce::MathConstants<float>::pi;
            const float pan_l = std::cos (pan_angle) * vol;
            const float pan_r = std::sin (pan_angle) * vol;

            //------------------------------------------------------------------
            // 0) 取表 + 重采样到 steps 档（成员缓冲，零分配）。
            //    每块重建：steps 最大 1024，48kHz/512 下每秒不到 10 万次写 ——
            //    比任何缓存失效判断都便宜，也不会出现"表换了没重建"的坑。
            //------------------------------------------------------------------
            std::shared_ptr<const std::vector<float>> table;
            {
                const juce::ScopedLock sl (_bwave_lock);
                table = _bwave_table;
            }
            const int table_len = (table != nullptr) ? (int) table->size() : 0;
            const bool use_table = table_len >= 2
                                   && (int) _bwave_render.size() >= steps;
            if (use_table)
            {
                const float* src = table->data();
                for (int i = 0; i < steps; ++i)
                {
                    // steps 档第 i 档 -> 表坐标（浮点，线性取样表本身）
                    const double tp = (double) i / (double) steps * (double) table_len;
                    const int t0 = juce::jlimit (0, table_len - 1, (int) tp);
                    const int t1 = juce::jmin (t0 + 1, table_len - 1);
                    const float f = (float) (tp - (double) t0);
                    _bwave_render[(size_t) i] = src[t0] + (src[t1] - src[t0]) * f;
                }
            }

            //------------------------------------------------------------------
            // 1) MIDI（块内偏移生效；NoteOff / 力度 0 的 NoteOn 都进释音）
            //------------------------------------------------------------------
            for (const auto metadata : midi)
            {
                const auto& message = metadata.getMessage();
                const int position = juce::jlimit (0, num_samples, metadata.samplePosition);

                if (message.isNoteOff()
                    || (message.isNoteOn() && message.getVelocity() == 0))
                {
                    const int note = message.getNoteNumber();
                    for (auto& voice : _bwave_voices)
                        if (voice.active && voice.note == note)
                            voice.adsr.noteOff();
                    continue;
                }

                if (! message.isNoteOn())
                    continue;

                const int note = juce::jlimit (0, 127, (int) message.getNoteNumber());
                const int velocity = juce::jlimit (1, 127, (int) message.getVelocity());

                BitInvaderVoice* voice = nullptr;
                for (auto& v : _bwave_voices)
                    if (! v.active) { voice = &v; break; }
                if (voice == nullptr)
                {
                    for (auto& v : _bwave_voices)
                        if (voice == nullptr || v.order < voice->order)
                            voice = &v;
                }

                voice->active = true;
                voice->note = note;
                voice->start_sample = position;
                voice->order = ++_bwave_voice_seq;
                voice->phase = 0.0;

                const double vel01 = (double) velocity / 127.0;
                voice->gain = (float) (std::pow (vel01, 1.5) * (double) out_gain);
                voice->pan_l = pan_l;
                voice->pan_r = pan_r;

                // 音高 -> 每样本相位增量（移调 + 微调都在这里一次性算完）。
                const double base_freq = 440.0 * std::pow (2.0, ((double) note - 69.0) / 12.0);
                const double freq = base_freq * std::pow (2.0, (semi + cents / 100.0) / 12.0);
                const double sr = juce::jmax (1.0, _sample_rate);
                voice->dt = juce::jlimit (0.0, 0.49, freq / sr);

                voice->adsr.reset();
                voice->adsr.setSampleRate (_sample_rate);
                voice->adsr.setParameters (adsr_params);
                voice->adsr.noteOn();
            }

            //------------------------------------------------------------------
            // 2) 渲染（查表 × ADSR × 力度增益 × 声像）
            //------------------------------------------------------------------
            float* out_l = buffer.getWritePointer (0);
            float* out_r = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : out_l;

            for (auto& voice : _bwave_voices)
            {
                if (! voice.active)
                    continue;

                voice.adsr.setParameters (adsr_params);

                const int begin = juce::jmin (voice.start_sample, num_samples);
                for (int s = begin; s < num_samples; ++s)
                {
                    const float env = voice.adsr.getNextSample();

                    // 查表：phase ∈ [0,1) -> 档位 [0, steps)
                    const double pos = voice.phase * (double) steps;
                    int i0 = (int) pos;
                    if (i0 < 0) i0 = 0;
                    if (i0 >= steps) i0 = steps - 1;
                    const float frac = (float) (pos - (double) i0);

                    float value;
                    if (use_table)
                    {
                        const float a = _bwave_render[(size_t) i0];
                        if (interp)
                        {
                            const int i1 = (i0 + 1) % steps;
                            value = a + (_bwave_render[(size_t) i1] - a) * frac;
                        }
                        else
                        {
                            value = a;
                        }
                    }
                    else
                    {
                        // 兜底：解析锯齿（与 BitInvaderDefaultWave 同形），零分配。
                        const double saw = 2.0 * voice.phase - 1.0;
                        value = (float) (interp ? saw : (2.0 * ((double) i0 + 0.5) / (double) steps - 1.0));
                    }

                    const float v = value * env * voice.gain;
                    out_l[s] += v * voice.pan_l;
                    out_r[s] += v * voice.pan_r;

                    double next = voice.phase + voice.dt;
                    if (next >= 1.0)
                        next -= 1.0;
                    voice.phase = next;
                }

                voice.start_sample = 0;
                if (! voice.adsr.isActive())
                    voice.active = false;
            }
            break;
        }
    }
}

//==============================================================================
// 第 154 轮：波形预览（消息线程；界面绘制用）。
//   把 [0, length) 切成 max_bins 段，每段取绝对值最大的一个样本 —— 峰值包络
//   比"隔点抽样"更能看出瞬态（抽样会整段漏掉鼓的尖头）。
//   锁只包住 shared_ptr 拷贝与指针获取；样本发布后不可变，读的时候不用一直持锁。
//==============================================================================
int UtilityNodeProcessor::CopySamplerWaveformPeaks (float* out, int max_bins) const
{
    if (out == nullptr || max_bins <= 0)
        return 0;

    std::shared_ptr<const juce::AudioBuffer<float>> sample;
    {
        const juce::ScopedLock sl (_sampler_lock);
        sample = _sampler_buffer;
    }
    if (sample == nullptr || sample->getNumSamples() <= 0 || sample->getNumChannels() <= 0)
        return 0;

    const int total = sample->getNumSamples();
    const float* data = sample->getReadPointer (0);
    const int bins = juce::jmin (max_bins, total);
    for (int b = 0; b < bins; ++b)
    {
        const int i0 = (int) ((juce::int64) b * total / bins);
        const int i1 = juce::jmax (i0 + 1, (int) ((juce::int64) (b + 1) * total / bins));
        float peak = 0.0f;
        for (int i = i0; i < i1; ++i)
            peak = juce::jmax (peak, std::fabs (data[i]));
        out[b] = peak;
    }
    return bins;
}

int UtilityNodeProcessor::CopySf2WaveformPeaks (float* out, int max_bins) const
{
    if (out == nullptr || max_bins <= 0)
        return 0;

    std::shared_ptr<const Sf2PresetData> preset;
    {
        const juce::ScopedLock sl (_sf2_lock);
        preset = _sf2_preset;
    }
    if (preset == nullptr || preset->zones.empty() || preset->samples.empty())
        return 0;

    // 取第一个有样本的 zone 当代表（界面只需要"长什么样"）。
    const Sf2Zone* zone = nullptr;
    for (const auto& z : preset->zones)
        if (z.length > 8 && z.offset >= 0
            && (size_t) z.offset + (size_t) z.length <= preset->samples.size())
        {
            zone = &z;
            break;
        }
    if (zone == nullptr)
        return 0;

    const float* data = preset->samples.data() + (size_t) zone->offset;
    const int total = zone->length;
    const int bins = juce::jmin (max_bins, total);
    for (int b = 0; b < bins; ++b)
    {
        const int i0 = (int) ((juce::int64) b * total / bins);
        const int i1 = juce::jmax (i0 + 1, (int) ((juce::int64) (b + 1) * total / bins));
        float peak = 0.0f;
        for (int i = i0; i < i1; ++i)
            peak = juce::jmax (peak, std::fabs (data[i]));
        out[b] = peak;
    }
    return bins;
}

//==============================================================================
// 第 156 轮：Bit Invader 波表读写（消息线程）。
//   · Set：接受任意长度（>= 2），重采样到 kBitInvaderTableSize 点并夹到 -1..+1。
//     为什么要重采样：界面按控件像素宽度给出点数（可能 300+ 点），音频线程
//     却只想读定长表；在这里一次性规整，音频线程永远只面对 64 点。
//   · 发布后不可变（shared_ptr<const vector>），音频线程短锁拷指针后只读。
//==============================================================================
void UtilityNodeProcessor::SetBitInvaderWave (const std::vector<float>& table)
{
    if (table.size() < 2)
        return;

    auto copy = std::make_shared<std::vector<float>> ((size_t) kBitInvaderTableSize, 0.0f);
    const int n = (int) table.size();
    for (int i = 0; i < kBitInvaderTableSize; ++i)
    {
        const double tp = (double) i / (double) kBitInvaderTableSize * (double) n;
        const int i0 = juce::jlimit (0, n - 1, (int) tp);
        const int i1 = juce::jmin (i0 + 1, n - 1);
        const float f = (float) (tp - (double) i0);
        const float v = table[(size_t) i0] + (table[(size_t) i1] - table[(size_t) i0]) * f;
        (*copy)[(size_t) i] = juce::jlimit (-1.0f, 1.0f, v);
    }

    const juce::ScopedLock lock (_bwave_lock);
    _bwave_table = std::move (copy);
}

int UtilityNodeProcessor::CopyBitInvaderWave (float* out, int max_points) const
{
    if (out == nullptr || max_points <= 0)
        return 0;

    std::shared_ptr<const std::vector<float>> table;
    {
        const juce::ScopedLock sl (_bwave_lock);
        table = _bwave_table;
    }
    if (table == nullptr || table->empty())
        return 0;

    const int n = juce::jmin (max_points, (int) table->size());
    for (int i = 0; i < n; ++i)
        out[i] = (*table)[(size_t) i];
    return n;
}

//==============================================================================
// 第 154 轮：MixEngine 转发（界面拿不到处理器，只能从节点 id 反查）。
//==============================================================================
int MixEngine::GetSamplerWaveformPeaks (MixNodeID node_id, float* out, int max_bins) const
{
    const auto it = _utility_processors.find (node_id);
    if (it == _utility_processors.end() || it->second == nullptr)
        return 0;
    return it->second->CopySamplerWaveformPeaks (out, max_bins);
}

int MixEngine::GetSf2WaveformPeaks (MixNodeID node_id, float* out, int max_bins) const
{
    const auto it = _utility_processors.find (node_id);
    if (it == _utility_processors.end() || it->second == nullptr)
        return 0;
    return it->second->CopySf2WaveformPeaks (out, max_bins);
}

void MixEngine::SetBitInvaderWave (MixNodeID node_id, const std::vector<float>& table)
{
    const auto it = _utility_processors.find (node_id);
    if (it == _utility_processors.end() || it->second == nullptr)
        return;
    it->second->SetBitInvaderWave (table);
}

int MixEngine::GetBitInvaderWave (MixNodeID node_id, float* out, int max_points) const
{
    const auto it = _utility_processors.find (node_id);
    if (it == _utility_processors.end() || it->second == nullptr)
        return 0;
    return it->second->CopyBitInvaderWave (out, max_points);
}

double UtilityNodeProcessor::getTailLengthSeconds() const
{
    // 第 145 轮：混响有真实拖尾（其余内置节点都是零延迟/零拖尾）。
    if (_kind == UtilityKind::kReverb)
        return 2.0;
    // 第 148 轮：采样器的拖尾 = 释音时长（循环开启 + 不松键理论上无限；
    // 导出尾部冲刷按释音处理已经足够）。
    if (_kind == UtilityKind::kSampler)
        return juce::jmax (0.0, GetParamPhysical (3)) / 1000.0;
    // 第 154 轮：3x Osc 的拖尾 = 释音（参数 12）。
    if (_kind == UtilityKind::kOsc3)
        return juce::jmax (0.0, GetParamPhysical (12)) / 1000.0;
    // 第 156 轮：Bit Invader 的拖尾 = 释音（参数 9）。
    if (_kind == UtilityKind::kBitInvader)
        return juce::jmax (0.0, GetParamPhysical (9)) / 1000.0;
    // 第 153 轮：SF2 的拖尾按预置里最长的释音估（上限 30s，避免导出时无限冲刷）。
    if (_kind == UtilityKind::kSf2)
    {
        std::shared_ptr<const Sf2PresetData> preset;
        {
            const juce::ScopedLock sl (_sf2_lock);
            preset = _sf2_preset;
        }
        if (preset == nullptr)
            return 0.0;
        double longest = 0.0;
        for (const auto& zone : preset->zones)
            longest = juce::jmax (longest, zone.release_sec);
        return juce::jlimit (0.0, 30.0, longest * juce::jlimit (0.1, 10.0, GetParamPhysical (1)));
    }
    return 0.0;
}

bool UtilityNodeProcessor::hasEditor() const
{
    return false;
}

juce::AudioProcessorEditor* UtilityNodeProcessor::createEditor()
{
    return nullptr;
}

bool UtilityNodeProcessor::acceptsMidi() const
{
    // 第 112 轮：MIDI 事件处理器必须声明接收 MIDI，否则 JUCE 图拒绝
    // midiChannelIndex 连接（isConnectionLegal 检查 dest->acceptsMidi()）。
    // 第 148 轮：采样器同样收 MIDI（内置乐器）。
    return _kind == UtilityKind::kMidiTranspose
        || _kind == UtilityKind::kMidiNormalize
        || _kind == UtilityKind::kSampler
        || _kind == UtilityKind::kSf2
        || _kind == UtilityKind::kOsc3
        || _kind == UtilityKind::kBitInvader;
}

bool UtilityNodeProcessor::producesMidi() const
{
    return _kind == UtilityKind::kMidiTranspose
        || _kind == UtilityKind::kMidiNormalize;
}

int UtilityNodeProcessor::getNumPrograms()
{
    return 0;
}

int UtilityNodeProcessor::getCurrentProgram()
{
    return 0;
}

void UtilityNodeProcessor::setCurrentProgram (int)
{
}

const juce::String UtilityNodeProcessor::getProgramName (int)
{
    return {};
}

void UtilityNodeProcessor::changeProgramName (int, const juce::String&)
{
}

void UtilityNodeProcessor::getStateInformation (juce::MemoryBlock& dest_data)
{
    ignoreUnused (dest_data);
}

void UtilityNodeProcessor::setStateInformation (const void*, int)
{
}

} // namespace august
