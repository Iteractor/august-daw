//==============================================================================
// CLAP 插件宿主适配（JUCE AudioPluginFormat / AudioPluginInstance）。
// CLAP 1.x C ABI 是唯一依赖，头文件在 third_party/clap（MIT）。
//==============================================================================
#include "ClapPluginFormat.h"
#include <clap/clap.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

namespace august
{
namespace
{

//==============================================================================
struct ClapLibrary
{
    std::unique_ptr<juce::DynamicLibrary> library;
    const clap_plugin_entry_t* entry = nullptr;
    const clap_plugin_factory_t* factory = nullptr;
    juce::String path;
};

juce::CriticalSection& LibraryLock()
{
    static juce::CriticalSection lock;
    return lock;
}

std::map<juce::String, std::shared_ptr<ClapLibrary>>& LibraryCache()
{
    // 故意让缓存活到进程结束（与 JUCE 的 VST3 宿主一样，不卸载已加载的插件 DLL）。
    static auto* cache = new std::map<juce::String, std::shared_ptr<ClapLibrary>>();
    return *cache;
}

std::shared_ptr<ClapLibrary> GetClapLibrary (const juce::File& file)
{
    const auto path = file.getFullPathName();
    const auto key = path.toLowerCase();
    const juce::ScopedLock lock (LibraryLock());
    auto& cache = LibraryCache();
    if (const auto it = cache.find (key); it != cache.end())
        return it->second;

    auto lib = std::make_unique<juce::DynamicLibrary> (path);
    if (lib->getNativeHandle() == nullptr)
        return {};
    auto* entry = reinterpret_cast<const clap_plugin_entry_t*> (lib->getFunction ("clap_entry"));
    if (entry == nullptr || ! clap_version_is_compatible (entry->clap_version))
        return {};
    if (entry->init == nullptr || entry->get_factory == nullptr)
        return {};
    if (! entry->init (path.toRawUTF8()))
        return {};
    auto* factory = reinterpret_cast<const clap_plugin_factory_t*> (
        entry->get_factory (CLAP_PLUGIN_FACTORY_ID));
    if (factory == nullptr)
        return {};

    auto result = std::make_shared<ClapLibrary>();
    result->library = std::move (lib);
    result->entry = entry;
    result->factory = factory;
    result->path = path;
    cache[key] = result;
    return result;
}

juce::uint32 HashClapId (const juce::String& id) noexcept
{
    // 稳定、跨进程的 FNV-1a 32 位哈希：保存到 PluginDescription::uniqueId。
    juce::uint32 h = 2166136261u;
    for (const char* p = id.toRawUTF8(); p != nullptr && *p != 0; ++p)
    {
        h ^= (juce::uint32) (juce::uint8) *p;
        h *= 16777619u;
    }
    return h == 0 ? 1u : h;
}

bool FeaturesContain (const clap_plugin_descriptor_t& desc, const char* wanted) noexcept
{
    if (desc.features == nullptr)
        return false;
    for (int i = 0; desc.features[i] != nullptr; ++i)
        if (juce::String (desc.features[i]).equalsIgnoreCase (wanted))
            return true;
    return false;
}

bool DescriptorIsInstrument (const clap_plugin_descriptor_t& desc) noexcept
{
    if (FeaturesContain (desc, CLAP_PLUGIN_FEATURE_INSTRUMENT))
        return true;
    if (desc.features == nullptr)
        return false;
    for (int i = 0; desc.features[i] != nullptr; ++i)
    {
        const juce::String f (desc.features[i]);
        if (f.containsIgnoreCase ("synth") || f.containsIgnoreCase ("drum")
            || f.containsIgnoreCase ("sampler") || f.containsIgnoreCase ("piano")
            || f.containsIgnoreCase ("organ"))
            return true;
    }
    return false;
}

juce::String DescriptorCategory (const clap_plugin_descriptor_t& desc, bool is_instrument)
{
    juce::String sub;
    if (desc.features != nullptr)
    {
        static const char* kIgnored[] = { "instrument", "audio-effect", "stereo", "mono",
                                          "surround", "ambisonic", "utility", "note-effect" };
        for (int i = 0; desc.features[i] != nullptr && sub.isEmpty(); ++i)
        {
            const juce::String f (desc.features[i]);
            bool skip = false;
            for (const auto* ig : kIgnored)
                if (f.equalsIgnoreCase (ig)) { skip = true; break; }
            if (! skip)
                sub = f.replaceCharacter ('-', ' ');
        }
    }
    auto title = [] (juce::String s)
    {
        if (s.isNotEmpty()) s = s.substring (0, 1).toUpperCase() + s.substring (1);
        return s;
    };
    return ((is_instrument ? juce::String ("Instrument") : juce::String ("Fx"))
            + (sub.isNotEmpty() ? juce::String ("|") + title (sub) : juce::String()));
}

class ClapPluginInstance;
class ClapEditor;
// AudioProcessor::BusesProperties 是 protected 嵌套类型；借这个不实例化的派生声明
// 把同一类型公开给本文件的构建辅助函数。
struct ClapBusExposer : public juce::AudioPluginInstance
{
    using BusesProperties = juce::AudioProcessor::BusesProperties;
};
struct ClapHostState
{
    clap_host_t host {};
    clap_host_params_t host_params {};
    clap_host_state_t host_state {};
    clap_host_latency_t host_latency {};
    clap_host_gui_t host_gui {};
    clap_host_note_ports_t host_note_ports {};
    ClapPluginInstance* owner = nullptr;
    std::atomic<bool> wants_callback { false };
    std::atomic<bool> wants_restart { false };
    std::atomic<bool> wants_process { false };
    std::atomic<bool> wants_flush { false };
    std::atomic<bool> latency_changed { false };
    std::atomic<bool> pending_resize { false };
    std::atomic<bool> pending_show { false };
    std::atomic<bool> pending_hide { false };
    std::atomic<uint32_t> resize_w { 0 };
    std::atomic<uint32_t> resize_h { 0 };
};

struct ClapSetup
{
    std::unique_ptr<ClapHostState> state;
    std::shared_ptr<ClapLibrary> library;
    const clap_plugin_t* plugin = nullptr;
    juce::PluginDescription description;
    ClapBusExposer::BusesProperties buses;
    int audio_input_ports = 0;
    int audio_output_ports = 0;
    int total_input_channels = 0;
    int total_output_channels = 0;
    int midi_input_ports = 0;
    int midi_output_ports = 0;
    bool use_clap_note_events = true;
    const clap_plugin_audio_ports_t* audio_ports = nullptr;
};

//==============================================================================
// Host 回调：全部通过 host->host_data 找回 ClapHostState；消息线程上的实际动作由
// 插件实例的 30Hz 定时器完成，避免在音频线程碰 JUCE 生命周期/窗口。
const void* CLAP_ABI HostGetExtension (const clap_host_t* host, const char* id);
void CLAP_ABI HostRequestRestart (const clap_host_t* host);
void CLAP_ABI HostRequestProcess (const clap_host_t* host);
void CLAP_ABI HostRequestCallback (const clap_host_t* host);
void CLAP_ABI HostParamsRescan (const clap_host_t*, clap_param_rescan_flags);
void CLAP_ABI HostParamsClear (const clap_host_t*, clap_id, clap_param_clear_flags);
void CLAP_ABI HostParamsRequestFlush (const clap_host_t*);
void CLAP_ABI HostStateMarkDirty (const clap_host_t*);
void CLAP_ABI HostLatencyChanged (const clap_host_t*);
void CLAP_ABI HostGuiResizeHintsChanged (const clap_host_t*);
bool CLAP_ABI HostGuiRequestResize (const clap_host_t*, uint32_t, uint32_t);
bool CLAP_ABI HostGuiRequestShow (const clap_host_t*);
bool CLAP_ABI HostGuiRequestHide (const clap_host_t*);
void CLAP_ABI HostGuiClosed (const clap_host_t*, bool);
uint32_t CLAP_ABI HostNotePortsSupportedDialects (const clap_host_t*);
void CLAP_ABI HostNotePortsRescan (const clap_host_t*, uint32_t);

ClapHostState* StateOf (const clap_host_t* host) noexcept
{
    return host != nullptr ? static_cast<ClapHostState*> (host->host_data) : nullptr;
}

void InitHost (ClapHostState& s)
{
    auto& h = s.host;
    h.clap_version = CLAP_VERSION;
    h.host_data = &s;
    h.name = "August";
    h.vendor = "August";
    h.url = "https://github.com/Iteractor/august-daw";
    h.version = "0.1.0";
    h.get_extension = HostGetExtension;
    h.request_restart = HostRequestRestart;
    h.request_process = HostRequestProcess;
    h.request_callback = HostRequestCallback;

    s.host_params = { HostParamsRescan, HostParamsClear, HostParamsRequestFlush };
    s.host_state = { HostStateMarkDirty };
    s.host_latency = { HostLatencyChanged };
    s.host_gui = { HostGuiResizeHintsChanged, HostGuiRequestResize, HostGuiRequestShow,
                   HostGuiRequestHide, HostGuiClosed };
    s.host_note_ports = { HostNotePortsSupportedDialects, HostNotePortsRescan };
}

const void* CLAP_ABI HostGetExtension (const clap_host_t* host, const char* id)
{
    auto* s = StateOf (host);
    if (s == nullptr || id == nullptr)
        return nullptr;
    if (std::strcmp (id, CLAP_EXT_PARAMS) == 0) return &s->host_params;
    if (std::strcmp (id, CLAP_EXT_STATE) == 0) return &s->host_state;
    if (std::strcmp (id, CLAP_EXT_LATENCY) == 0) return &s->host_latency;
    if (std::strcmp (id, CLAP_EXT_GUI) == 0) return &s->host_gui;
    if (std::strcmp (id, CLAP_EXT_NOTE_PORTS) == 0) return &s->host_note_ports;
    return nullptr;
}

void CLAP_ABI HostRequestRestart (const clap_host_t* host) { if (auto* s = StateOf (host)) s->wants_restart = true; }
void CLAP_ABI HostRequestProcess (const clap_host_t* host) { if (auto* s = StateOf (host)) s->wants_process = true; }
void CLAP_ABI HostRequestCallback (const clap_host_t* host) { if (auto* s = StateOf (host)) s->wants_callback = true; }
void CLAP_ABI HostParamsRescan (const clap_host_t*, clap_param_rescan_flags) {}
void CLAP_ABI HostParamsClear (const clap_host_t*, clap_id, clap_param_clear_flags) {}
void CLAP_ABI HostParamsRequestFlush (const clap_host_t* host) { if (auto* s = StateOf (host)) s->wants_flush = true; }
void CLAP_ABI HostStateMarkDirty (const clap_host_t*) {}
void CLAP_ABI HostLatencyChanged (const clap_host_t* host) { if (auto* s = StateOf (host)) s->latency_changed = true; }
void CLAP_ABI HostGuiResizeHintsChanged (const clap_host_t*) {}
bool CLAP_ABI HostGuiRequestResize (const clap_host_t* host, uint32_t w, uint32_t h)
{
    auto* s = StateOf (host);
    if (s == nullptr || s->owner == nullptr || w == 0 || h == 0 || w > 16384 || h > 16384)
        return false;
    s->resize_w = w;
    s->resize_h = h;
    s->pending_resize = true;
    return true;
}
bool CLAP_ABI HostGuiRequestShow (const clap_host_t* host)
{
    auto* s = StateOf (host);
    if (s == nullptr) return false;
    s->pending_show = true;
    return true;
}
bool CLAP_ABI HostGuiRequestHide (const clap_host_t* host)
{
    auto* s = StateOf (host);
    if (s == nullptr) return false;
    s->pending_hide = true;
    return true;
}
void CLAP_ABI HostGuiClosed (const clap_host_t*, bool) {}
uint32_t CLAP_ABI HostNotePortsSupportedDialects (const clap_host_t*)
{
    return CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI | CLAP_NOTE_DIALECT_MIDI_MPE;
}
void CLAP_ABI HostNotePortsRescan (const clap_host_t*, uint32_t) {}

const clap_plugin_descriptor_t* FindDescriptor (const clap_plugin_factory_t* factory,
                                                 juce::uint32 unique_id)
{
    if (factory == nullptr)
        return nullptr;
    const auto count = factory->get_plugin_count (factory);
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto* d = factory->get_plugin_descriptor (factory, i);
        if (d != nullptr && d->id != nullptr && HashClapId (juce::String (d->id)) == unique_id)
            return d;
    }
    return nullptr;
}

void FillDescription (juce::PluginDescription& out, const juce::File& file,
                      const clap_plugin_descriptor_t& desc)
{
    out.fileOrIdentifier = file.getFullPathName();
    out.lastFileModTime = file.getLastModificationTime();
    out.lastInfoUpdateTime = juce::Time::getCurrentTime();
    out.pluginFormatName = ClapPluginFormat::getFormatName();
    out.name = desc.name != nullptr ? juce::String (desc.name) : file.getFileNameWithoutExtension();
    out.descriptiveName = desc.description != nullptr ? juce::String (desc.description) : juce::String();
    out.manufacturerName = desc.vendor != nullptr ? juce::String (desc.vendor) : juce::String();
    out.version = desc.version != nullptr ? juce::String (desc.version) : juce::String();
    out.uniqueId = (int) HashClapId (juce::String (desc.id != nullptr ? desc.id : ""));
    out.isInstrument = DescriptorIsInstrument (desc);
    out.category = DescriptorCategory (desc, out.isInstrument);
    // 扫描时只读工厂描述（不实例化插件）；实际端口在实例创建后按 audio-ports/note-ports
    // 重新读取并写回节点。这里给 JUCE 一个保守的立体声占位。
    out.numInputChannels = 2;
    out.numOutputChannels = 2;
}

//==============================================================================
ClapBusExposer::BusesProperties MakeBusesProperties (
    const clap_plugin_t* plugin, const clap_plugin_audio_ports_t* audio_ports,
    int& total_inputs, int& total_outputs)
{
    ClapBusExposer::BusesProperties props;
    total_inputs = total_outputs = 0;
    if (plugin == nullptr || audio_ports == nullptr)
        return props;

    auto add_ports = [&] (bool is_input, int& total)
    {
        const auto count = audio_ports->count (plugin, is_input);
        for (uint32_t i = 0; i < count; ++i)
        {
            clap_audio_port_info_t info {};
            if (! audio_ports->get (plugin, i, is_input, &info) || info.channel_count == 0
                || info.channel_count > 64)
                continue;
            const int n = (int) info.channel_count;
            auto set = n == 1 ? juce::AudioChannelSet::mono()
                              : (n == 2 ? juce::AudioChannelSet::stereo()
                                        : juce::AudioChannelSet::discreteChannels (n));
            const auto name = info.name[0] != 0 ? juce::String (info.name)
                                                : (juce::String (is_input ? "Input " : "Output ")
                                                   + juce::String ((int) i + 1));
            props = is_input ? props.withInput (name, set, true)
                             : props.withOutput (name, set, true);
            total += n;
        }
    };
    add_ports (true, total_inputs);
    add_ports (false, total_outputs);
    return props;
}

//==============================================================================
class ClapPluginInstance;

class ClapParameter final : public juce::HostedAudioProcessorParameter
{
public:
    ClapParameter (const clap_plugin_t* plugin, const clap_plugin_params_t* params,
                   const clap_param_info_t& info, double initial_plain)
        : _plugin (plugin), _params_ext (params), _info (info)
    {
        _normalized.store (PlainToNormalized (initial_plain), std::memory_order_relaxed);
    }

    double PlainToNormalized (double plain) const noexcept
    {
        if (! (_info.max_value > _info.min_value))
            return 0.0;
        return (float) juce::jlimit (0.0, 1.0, (plain - _info.min_value) / (_info.max_value - _info.min_value));
    }

    double NormalizedToPlain (float normalized) const noexcept
    {
        double plain = _info.min_value + (double) juce::jlimit (0.0f, 1.0f, normalized)
                                            * (_info.max_value - _info.min_value);
        if ((_info.flags & CLAP_PARAM_IS_STEPPED) != 0)
            plain = std::round (plain);
        return juce::jlimit (_info.min_value, _info.max_value, plain);
    }

    juce::String getParameterID() const override { return juce::String ((int) _info.id); }
    float getValue() const override { return _normalized.load (std::memory_order_relaxed); }
    void setValue (float newValue) override
    {
        newValue = juce::jlimit (0.0f, 1.0f, newValue);
        if (std::fabs (newValue - _normalized.load (std::memory_order_relaxed)) < 1.0e-9f)
            return;
        _normalized.store (newValue, std::memory_order_relaxed);
        _host_version.fetch_add (1, std::memory_order_release);
    }
    float getDefaultValue() const override { return (float) PlainToNormalized (_info.default_value); }
    juce::String getName (int) const override { return juce::String (_info.name); }
    juce::String getLabel() const override
    {
        return _info.module[0] != 0 ? juce::String (_info.module) : juce::String();
    }
    juce::String getText (float value, int maxLength) const override
    {
        if (_params_ext == nullptr || _plugin == nullptr) return {};
        std::vector<char> text ((size_t) juce::jmax (32, maxLength) + 1, 0);
        if (! _params_ext->value_to_text (_plugin, _info.id, NormalizedToPlain (value),
                                          text.data(), (uint32_t) text.size()))
            return {};
        return juce::String (text.data()).substring (0, juce::jmax (0, maxLength));
    }
    float getValueForText (const juce::String& text) const override
    {
        if (_params_ext == nullptr || _plugin == nullptr) return 0.0f;
        double plain = _info.min_value;
        if (! _params_ext->text_to_value (_plugin, _info.id, text.toRawUTF8(), &plain))
            plain = _info.default_value;
        return (float) PlainToNormalized (juce::jlimit (_info.min_value, _info.max_value, plain));
    }
    bool isAutomatable() const override { return (_info.flags & CLAP_PARAM_IS_AUTOMATABLE) != 0; }
    bool isDiscrete() const override { return (_info.flags & CLAP_PARAM_IS_STEPPED) != 0; }
    int getNumSteps() const override
    {
        if ((_info.flags & CLAP_PARAM_IS_STEPPED) != 0 && _info.max_value >= _info.min_value)
            return juce::jlimit (2, 100000, (int) std::llround (_info.max_value - _info.min_value) + 1);
        return juce::AudioProcessorParameter::getNumSteps();
    }
    bool isBoolean() const override
    {
        return (_info.flags & CLAP_PARAM_IS_STEPPED) != 0
               && std::llround (_info.min_value) == 0 && std::llround (_info.max_value) == 1;
    }
    juce::AudioProcessorParameter::Category getCategory() const override
    {
        return juce::AudioProcessorParameter::genericParameter;
    }

    void SetFromPlugin (double plain)
    {
        const auto n = (float) PlainToNormalized (plain);
        _normalized.store (n, std::memory_order_relaxed);
        _notify_pending.store (true, std::memory_order_release);
    }
    void NotifyHostIfNeeded()
    {
        if (_notify_pending.exchange (false, std::memory_order_acq_rel))
            sendValueChangedMessageToListeners (_normalized.load (std::memory_order_relaxed));
    }

    clap_param_info_t _info {};
    std::atomic<float> _normalized { 0.0f };
    std::atomic<int> _host_version { 0 };
    int _sent_version = 0;
    std::atomic<bool> _notify_pending { false };

private:
    const clap_plugin_t* _plugin = nullptr;
    const clap_plugin_params_t* _params_ext = nullptr;
};

//==============================================================================
class ClapPluginInstance final : public juce::AudioPluginInstance,
                                 private juce::Timer
{
public:
    explicit ClapPluginInstance (std::unique_ptr<ClapSetup> setup);
    ~ClapPluginInstance() override;

    // ---- AudioPluginInstance / AudioProcessor ----
    const juce::String getName() const override { return _description.name; }
    void prepareToPlay (double sampleRate, int estimatedSamplesPerBlock) override;
    void releaseResources() override;
    void reset() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override;
    void processBlock (juce::AudioBuffer<double>&, juce::MidiBuffer&) override {}
    bool acceptsMidi() const override { return _midi_input_ports > 0; }
    bool producesMidi() const override { return _midi_output_ports > 0; }
    bool isMidiEffect() const override { return _midi_input_ports > 0 && _total_output_channels == 0; }
    double getTailLengthSeconds() const override
    {
        // CLAP 插件只能在激活后（知道采样率时）查询尾音；初始化阶段不要打扰它。
        if (_tail == nullptr || _plugin == nullptr || getSampleRate() <= 0.0) return 0.0;
        const auto frames = _tail->get (_plugin);
        if (frames >= (uint32_t) std::numeric_limits<int32_t>::max()) return 1.0e9;
        const double sr = getSampleRate() > 0.0 ? getSampleRate() : 48000.0;
        return (double) frames / sr;
    }
    bool hasEditor() const override
    {
        return _gui != nullptr && _plugin != nullptr
               && _gui->is_api_supported (_plugin, CLAP_WINDOW_API_WIN32, false);
    }
    juce::AudioProcessorEditor* createEditor() override;
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;
    void fillInPluginDescription (juce::PluginDescription& d) const override { d = _description; }
    bool canAddBus (bool) const override { return false; }
    bool canRemoveBus (bool) const override { return false; }
    bool isBusesLayoutSupported (const BusesLayout&) const override { return true; }
    bool supportsDoublePrecisionProcessing() const override { return false; }
    juce::AudioProcessorParameter* getBypassParameter() const override { return _bypass_param; }

    // 供参数类调用（CLAP 的 value_to_text / text_to_value 只能在主线程调用；
    // 参数文本显示本来就在消息线程）。
    juce::String ParamText (const clap_param_info_t& info, double plain, int maxLength) const
    {
        if (_params_ext == nullptr || _plugin == nullptr) return {};
        std::vector<char> text ((size_t) juce::jmax (32, maxLength) + 1, 0);
        if (! _params_ext->value_to_text (_plugin, info.id, plain, text.data(), (uint32_t) text.size()))
            return {};
        return juce::String (text.data()).substring (0, juce::jmax (0, maxLength));
    }
    double ParamValueForText (const clap_param_info_t& info, const juce::String& text) const
    {
        if (_params_ext == nullptr || _plugin == nullptr) return info.min_value;
        double value = info.min_value;
        if (! _params_ext->text_to_value (_plugin, info.id, text.toRawUTF8(), &value))
            return info.default_value;
        return juce::jlimit (info.min_value, info.max_value, value);
    }

    const clap_host_state_t* GetHostState() const noexcept { return &_setup->state->host_state; }
    ClapHostState& HostState() noexcept { return *_setup->state; }

private:
    friend class ClapEditor;

    void timerCallback() override;
    void HandleOutputEvents (juce::MidiBuffer& midiMessages, int numSamples);
    void RefreshParameterValues();
    void UpdateLatency();

    std::unique_ptr<ClapSetup> _setup;
    const clap_plugin_t* _plugin = nullptr;
    const clap_plugin_params_t* _params_ext = nullptr;
    const clap_plugin_state_t* _state_ext = nullptr;
    const clap_plugin_gui_t* _gui = nullptr;
    const clap_plugin_latency_t* _latency = nullptr;
    const clap_plugin_tail_t* _tail = nullptr;
    const clap_plugin_audio_ports_t* _audio_ports = nullptr;
    const clap_plugin_note_ports_t* _note_ports = nullptr;

    juce::PluginDescription _description;
    int _audio_input_ports = 0, _audio_output_ports = 0;
    int _total_input_channels = 0, _total_output_channels = 0;
    int _midi_input_ports = 0, _midi_output_ports = 0;
    bool _use_clap_notes = true;
    bool _active = false;
    bool _processing = false;
    int _prepared_block_size = 0;
    double _prepared_sample_rate = 0.0;

    std::vector<ClapParameter*> _param_list;
    std::unordered_map<clap_id, ClapParameter*> _param_map;
    ClapParameter* _bypass_param = nullptr;
    ClapEditor* _active_editor = nullptr;

    // 每块复用的输入/输出音频缓冲描述。
    std::vector<clap_audio_buffer_t> _clap_inputs, _clap_outputs;
    std::vector<std::vector<float*>> _input_ptrs, _output_ptrs;
    juce::AudioBuffer<float> _input_scratch;

    // 事件列表（在 prepareToPlay 里预留容量，音频线程只 push 不扩容时零分配）。
    std::vector<const clap_event_header_t*> _event_ptrs;
    std::vector<clap_event_note_t> _note_events;
    std::vector<clap_event_midi_t> _midi_events;
    std::vector<clap_event_param_value_t> _param_events;
    struct InListState { const clap_event_header_t* const* events = nullptr; size_t count = 0; };
    struct OutListState
    {
        static constexpr size_t kMaxEvents = 4096;
        static constexpr size_t kMaxEventSize = 96;
        std::array<std::array<uint8_t, kMaxEventSize>, kMaxEvents> data {};
        size_t count = 0;
        size_t overflow = 0;
    };
    InListState _in_state;
    OutListState _out_state;
    clap_input_events_t _in_events {};
    clap_output_events_t _out_events {};
    int64_t _steady_time = 0;

    static const clap_event_header_t* CLAP_ABI InputGet (const clap_input_events_t* list, uint32_t index)
    {
        if (list == nullptr || list->ctx == nullptr) return nullptr;
        auto* st = static_cast<InListState*> (list->ctx);
        return index < st->count ? st->events[index] : nullptr;
    }
    static uint32_t CLAP_ABI InputSize (const clap_input_events_t* list)
    {
        if (list == nullptr || list->ctx == nullptr) return 0;
        return (uint32_t) static_cast<InListState*> (list->ctx)->count;
    }
    static bool CLAP_ABI OutputTryPush (const clap_output_events_t* list, const clap_event_header_t* event)
    {
        if (list == nullptr || list->ctx == nullptr || event == nullptr)
            return false;
        auto* st = static_cast<OutListState*> (list->ctx);
        if (event->size == 0 || event->size > OutListState::kMaxEventSize || st->count >= OutListState::kMaxEvents)
        {
            ++st->overflow;
            return false;
        }
        std::memcpy (st->data[st->count].data(), event, event->size);
        ++st->count;
        return true;
    }

};

//==============================================================================
static constexpr int kClapWindowScaleMode = 0;

class ClapEditor final : public juce::AudioProcessorEditor
{
public:
    ClapEditor (ClapPluginInstance& owner, const clap_plugin_gui_t* gui)
        : juce::AudioProcessorEditor (&owner), _owner (owner), _gui (gui)
    {
        setWantsKeyboardFocus (true);
        addAndMakeVisible (_view);
        _view.setWantsKeyboardFocus (false);
        setResizable (false, false);
    }

    ~ClapEditor() override
    {
        detach();
        _owner._active_editor = nullptr;
    }

    void parentHierarchyChanged() override
    {
        tryAttach();
    }

    void resized() override
    {
        if (_view.getParentComponent() == this)
            _view.setBounds (getLocalBounds());
    }

    void applyHostResize (int w, int h)
    {
        if (! _attached || w <= 0 || h <= 0) return;
        // 把宿主认可的尺寸写回插件，再按插件的返回尺寸更新 JUCE 组件。
        _gui->set_size (_owner._plugin, (uint32_t) w, (uint32_t) h);
        uint32_t aw = (uint32_t) w, ah = (uint32_t) h;
        if (_gui->get_size (_owner._plugin, &aw, &ah) && aw > 0 && ah > 0)
            setSize ((int) aw, (int) ah);
    }

    void applyHostVisible (bool show)
    {
        if (_attached) _gui->show (_owner._plugin);
        juce::ignoreUnused (show);
        setVisible (true);
    }

    void paint (juce::Graphics& g) override { g.fillAll (juce::Colours::black); }

private:
    void tryAttach()
    {
        if (_attached || _gui == nullptr || _owner._plugin == nullptr)
            return;
        auto* top = getTopLevelComponent();
        if (top == nullptr || top == this || top->getWindowHandle() == nullptr)
            return;
        if (! _gui->is_api_supported (_owner._plugin, CLAP_WINDOW_API_WIN32, false))
            return;
        if (! _gui->create (_owner._plugin, CLAP_WINDOW_API_WIN32, false))
            return;

        _view.addToDesktop (0, top->getWindowHandle());
        clap_window_t window {};
        window.api = CLAP_WINDOW_API_WIN32;
        window.win32 = (clap_hwnd) _view.getWindowHandle();
        if (window.win32 == nullptr || ! _gui->set_parent (_owner._plugin, &window))
        {
            _view.removeFromDesktop();
            _gui->destroy (_owner._plugin);
            return;
        }
        uint32_t w = 0, h = 0;
        if (! _gui->get_size (_owner._plugin, &w, &h) || w == 0 || h == 0) { w = 500; h = 300; }
        setSize ((int) w, (int) h);
        _view.setBounds (getLocalBounds());
        _gui->show (_owner._plugin);
        const bool resizable = _gui->can_resize (_owner._plugin);
        setResizable (resizable, false);
        _attached = true;
        _owner._active_editor = this;
    }

    void detach()
    {
        if (! _attached) return;
        _attached = false;
        _gui->hide (_owner._plugin);
        _gui->destroy (_owner._plugin);
        _view.removeFromDesktop();
    }

    struct View final : public juce::Component
    {
        void paint (juce::Graphics& g) override { g.fillAll (juce::Colours::black); }
    };
    ClapPluginInstance& _owner;
    const clap_plugin_gui_t* _gui = nullptr;
    View _view;
    bool _attached = false;
};

//==============================================================================
std::unique_ptr<ClapSetup> CreateClapSetup (const std::shared_ptr<ClapLibrary>& lib,
                                            const juce::PluginDescription& description,
                                            juce::String& error)
{
    if (lib == nullptr || lib->factory == nullptr)
    {
        error = "无法加载 CLAP 插件库";
        return {};
    }
    const auto* desc = FindDescriptor (lib->factory, (juce::uint32) description.uniqueId);
    if (desc == nullptr)
    {
        error = "CLAP 文件里找不到这个插件：" + description.name;
        return {};
    }
    auto setup = std::make_unique<ClapSetup>();
    setup->library = lib;
    setup->description = description;
    setup->state = std::make_unique<ClapHostState>();
    InitHost (*setup->state);

    const auto* plugin = lib->factory->create_plugin (lib->factory, &setup->state->host, desc->id);
    if (plugin == nullptr || plugin->init == nullptr || plugin->destroy == nullptr)
    {
        error = "CLAP 插件实例创建失败：" + description.name;
        return {};
    }
    if (! plugin->init (plugin))
    {
        plugin->destroy (plugin);
        error = "CLAP 插件初始化失败：" + description.name;
        return {};
    }
    setup->plugin = plugin;

    setup->audio_ports = reinterpret_cast<const clap_plugin_audio_ports_t*> (
        plugin->get_extension (plugin, CLAP_EXT_AUDIO_PORTS));
    setup->buses = MakeBusesProperties (plugin, setup->audio_ports,
                                        setup->total_input_channels, setup->total_output_channels);
    for (uint32_t i = 0; i < (setup->audio_ports != nullptr ? setup->audio_ports->count (plugin, true) : 0); ++i)
    {
        clap_audio_port_info_t info {};
        if (setup->audio_ports->get (plugin, i, true, &info) && info.channel_count > 0) ++setup->audio_input_ports;
    }
    for (uint32_t i = 0; i < (setup->audio_ports != nullptr ? setup->audio_ports->count (plugin, false) : 0); ++i)
    {
        clap_audio_port_info_t info {};
        if (setup->audio_ports->get (plugin, i, false, &info) && info.channel_count > 0) ++setup->audio_output_ports;
    }

    const auto* note_ports = reinterpret_cast<const clap_plugin_note_ports_t*> (
        plugin->get_extension (plugin, CLAP_EXT_NOTE_PORTS));
    if (note_ports != nullptr)
    {
        setup->midi_input_ports = (int) note_ports->count (plugin, true);
        setup->midi_output_ports = (int) note_ports->count (plugin, false);
        setup->use_clap_note_events = true;
        for (uint32_t i = 0; i < note_ports->count (plugin, true); ++i)
        {
            clap_note_port_info_t ni {};
            if (note_ports->get (plugin, i, true, &ni)
                && (ni.supported_dialects & CLAP_NOTE_DIALECT_CLAP) == 0)
                setup->use_clap_note_events = false;
        }
    }
    return setup;
}

} // namespace

//==============================================================================
ClapPluginInstance::ClapPluginInstance (std::unique_ptr<ClapSetup> setup)
    : juce::AudioPluginInstance (setup != nullptr ? setup->buses
                                                 : juce::AudioProcessor::BusesProperties{}),
      _setup (std::move (setup))
{
    if (_setup == nullptr || _setup->plugin == nullptr)
        return;
    _plugin = _setup->plugin;
    _setup->state->owner = this;
    _description = _setup->description;
    _audio_input_ports = _setup->audio_input_ports;
    _audio_output_ports = _setup->audio_output_ports;
    _total_input_channels = _setup->total_input_channels;
    _total_output_channels = _setup->total_output_channels;
    _midi_input_ports = _setup->midi_input_ports;
    _midi_output_ports = _setup->midi_output_ports;
    _use_clap_notes = _setup->use_clap_note_events;
    _audio_ports = reinterpret_cast<const clap_plugin_audio_ports_t*> (
        _plugin->get_extension (_plugin, CLAP_EXT_AUDIO_PORTS));
    _note_ports = reinterpret_cast<const clap_plugin_note_ports_t*> (
        _plugin->get_extension (_plugin, CLAP_EXT_NOTE_PORTS));
    _params_ext = reinterpret_cast<const clap_plugin_params_t*> (
        _plugin->get_extension (_plugin, CLAP_EXT_PARAMS));
    _state_ext = reinterpret_cast<const clap_plugin_state_t*> (
        _plugin->get_extension (_plugin, CLAP_EXT_STATE));
    _gui = reinterpret_cast<const clap_plugin_gui_t*> (
        _plugin->get_extension (_plugin, CLAP_EXT_GUI));
    _latency = reinterpret_cast<const clap_plugin_latency_t*> (
        _plugin->get_extension (_plugin, CLAP_EXT_LATENCY));
    _tail = reinterpret_cast<const clap_plugin_tail_t*> (
        _plugin->get_extension (_plugin, CLAP_EXT_TAIL));

    _in_events.ctx = &_in_state;
    _in_events.size = &ClapPluginInstance::InputSize;
    _in_events.get = &ClapPluginInstance::InputGet;
    _out_events.ctx = &_out_state;
    _out_events.try_push = &ClapPluginInstance::OutputTryPush;

    if (_params_ext != nullptr)
    {
        const auto count = _params_ext->count (_plugin);
        _param_list.reserve (count);
        for (uint32_t i = 0; i < count; ++i)
        {
            clap_param_info_t info {};
            if (! _params_ext->get_info (_plugin, i, &info))
                continue;
            double initial = info.default_value;
            _params_ext->get_value (_plugin, info.id, &initial);
            auto param = std::make_unique<ClapParameter> (_plugin, _params_ext, info, initial);
            auto* raw = param.get();
            _param_map[info.id] = raw;
            _param_list.push_back (raw);
            if ((info.flags & CLAP_PARAM_IS_BYPASS) != 0)
                _bypass_param = raw;
            addHostedParameter (std::move (param));
        }
    }
    startTimerHz (30);
}

ClapPluginInstance::~ClapPluginInstance()
{
    stopTimer();
    // 宿主约定：删除插件实例前必须先删除所有编辑器。
    jassert (getActiveEditor() == nullptr);
    if (_active_editor != nullptr)
        _active_editor = nullptr;
    releaseResources();
    if (_plugin != nullptr && _plugin->destroy != nullptr)
    {
        _setup->state->owner = nullptr;
        _plugin->destroy (_plugin);
    }
    _plugin = nullptr;
    _setup.reset();
}

void ClapPluginInstance::timerCallback()
{
    if (_plugin == nullptr || _setup == nullptr) return;
    auto& s = *_setup->state;

    if (s.wants_callback.exchange (false, std::memory_order_acq_rel) && _plugin->on_main_thread != nullptr)
        _plugin->on_main_thread (_plugin);

    if (s.wants_restart.exchange (false, std::memory_order_acq_rel))
    {
        if (_active || _processing)
        {
            const auto sr = getSampleRate();
            const auto bs = _prepared_block_size > 0 ? _prepared_block_size : 512;
            releaseResources();
            prepareToPlay (sr > 0.0 ? sr : _prepared_sample_rate, bs);
        }
    }
    if (s.latency_changed.exchange (false, std::memory_order_acq_rel))
        UpdateLatency();
    if (s.wants_flush.exchange (false, std::memory_order_acq_rel) && _params_ext != nullptr
        && ! _processing && _active)
    {
        // 主动请求 flush：把待发送的参数变化通过 flush 送达插件（不用等下一块音频）。
        _param_events.clear();
        for (auto* p : _param_list)
        {
            const int version = p->_host_version.load (std::memory_order_acquire);
            if (version == p->_sent_version) continue;
            p->_sent_version = version;
            clap_event_param_value_t ev {};
            ev.header.size = sizeof (ev);
            ev.header.type = CLAP_EVENT_PARAM_VALUE;
            ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            ev.param_id = p->_info.id;
            ev.cookie = p->_info.cookie;
            ev.note_id = -1; ev.port_index = -1; ev.channel = -1; ev.key = -1;
            ev.value = p->NormalizedToPlain (p->getValue());
            _param_events.push_back (ev);
        }
        _event_ptrs.clear();
        for (auto& ev : _param_events) _event_ptrs.push_back (&ev.header);
        _in_state.events = _event_ptrs.data();
        _in_state.count = _event_ptrs.size();
        _out_state.count = 0;
        _params_ext->flush (_plugin, &_in_events, &_out_events);
        juce::MidiBuffer dummy;
        HandleOutputEvents (dummy, 0);
    }

    if (s.pending_resize.exchange (false, std::memory_order_acq_rel))
    {
        if (auto* ed = getActiveEditor())
            if (auto* clap_ed = dynamic_cast<ClapEditor*> (ed))
                clap_ed->applyHostResize ((int) s.resize_w.load(), (int) s.resize_h.load());
    }
    if (s.pending_show.exchange (false, std::memory_order_acq_rel))
        if (auto* ed = getActiveEditor()) ed->setVisible (true);
    if (s.pending_hide.exchange (false, std::memory_order_acq_rel))
        if (auto* ed = getActiveEditor()) ed->setVisible (false);

    for (auto* p : _param_list)
        p->NotifyHostIfNeeded();
}

void ClapPluginInstance::UpdateLatency()
{
    if (_latency != nullptr && _plugin != nullptr && _active)
        setLatencySamples (juce::jmax (0, (int) _latency->get (_plugin)));
    else if (_latency == nullptr)
        setLatencySamples (0);
}

void ClapPluginInstance::prepareToPlay (double sampleRate, int estimatedSamplesPerBlock)
{
    if (_plugin == nullptr) return;
    if (_active || _processing)
        releaseResources();

    _prepared_sample_rate = sampleRate > 0.0 ? sampleRate : 48000.0;
    _prepared_block_size = juce::jmax (1, estimatedSamplesPerBlock);
    setRateAndBufferSizeDetails (_prepared_sample_rate, _prepared_block_size);

    _clap_inputs.clear();
    _clap_outputs.clear();
    _input_ptrs.clear();
    _output_ptrs.clear();
    _input_ptrs.resize ((size_t) _audio_input_ports);
    _output_ptrs.resize ((size_t) _audio_output_ports);
    _clap_inputs.resize ((size_t) _audio_input_ports);
    _clap_outputs.resize ((size_t) _audio_output_ports);
    if (_total_input_channels > 0)
        _input_scratch.setSize (_total_input_channels, _prepared_block_size, false, true, false);
    else
        _input_scratch.setSize (0, 0);

    _event_ptrs.reserve (16384);
    _note_events.reserve (8192);
    _midi_events.reserve (8192);
    _param_events.reserve (_param_list.size() + 256);

    _in_state = {};
    _out_state.count = 0;
    _out_state.overflow = 0;
    _steady_time = 0;

    // 与插件实际端口数一致（构造函数里按端口建的 bus）；这里不需要重新 set 布局。
    if (_audio_ports != nullptr)
    {
        int in_port_index = 0, out_port_index = 0;
        juce::ignoreUnused (in_port_index, out_port_index);
    }

    const bool ok = _plugin->activate != nullptr
                    && _plugin->activate (_plugin, _prepared_sample_rate, 1,
                                          (uint32_t) _prepared_block_size);
    _active = ok;
    if (_active && _plugin->start_processing != nullptr)
        _processing = _plugin->start_processing (_plugin);
    UpdateLatency();
}

void ClapPluginInstance::releaseResources()
{
    if (_plugin == nullptr) return;
    if (_processing && _plugin->stop_processing != nullptr)
        _plugin->stop_processing (_plugin);
    _processing = false;
    if (_active && _plugin->deactivate != nullptr)
        _plugin->deactivate (_plugin);
    _active = false;
}

void ClapPluginInstance::reset()
{
    _steady_time = 0;
    if (_plugin != nullptr && _active && _plugin->reset != nullptr)
        _plugin->reset (_plugin);
}

void ClapPluginInstance::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
{
    juce::ScopedNoDenormals noDenormals;
    if (_plugin == nullptr || ! _active || ! _processing || _plugin->process == nullptr)
    {
        midiMessages.clear();
        buffer.clear();
        return;
    }

    const int num_samples = buffer.getNumSamples();
    if (num_samples <= 0) { midiMessages.clear(); return; }

    _out_state.count = 0;
    _out_state.overflow = 0;
    _event_ptrs.clear();
    _note_events.clear();
    _midi_events.clear();
    _param_events.clear();

    // 1) 把宿主参数变化（UI/自动化）做成 CLAP_EVENT_PARAM_VALUE @ frame 0。
    for (auto* p : _param_list)
    {
        const int version = p->_host_version.load (std::memory_order_acquire);
        if (version == p->_sent_version) continue;
        p->_sent_version = version;
        clap_event_param_value_t ev {};
        ev.header.size = sizeof (ev);
        ev.header.type = CLAP_EVENT_PARAM_VALUE;
        ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        ev.param_id = p->_info.id;
        ev.cookie = p->_info.cookie;
        ev.note_id = -1; ev.port_index = -1; ev.channel = -1; ev.key = -1;
        ev.value = p->NormalizedToPlain (p->getValue());
        _param_events.push_back (ev);
    }
    for (auto& ev : _param_events) _event_ptrs.push_back (&ev.header);

    // 2) MIDI 输入：音符用 CLAP note 事件（若插件支持 CLAP 方言），其余照原样走 raw MIDI。
    for (const auto meta : midiMessages)
    {
        const auto& m = meta.getMessage();
        if (m.isSysEx())
            continue;
        const int sample = juce::jlimit (0, num_samples - 1, meta.samplePosition);
        if ((m.isNoteOn() || m.isNoteOff()) && _use_clap_notes && _midi_input_ports > 0)
        {
            const bool on = m.isNoteOn();
            clap_event_note_t ev {};
            ev.header.size = sizeof (ev);
            ev.header.time = (uint32_t) sample;
            ev.header.type = on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF;
            ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            ev.note_id = -1;
            ev.port_index = 0;
            ev.channel = (int16_t) (juce::jlimit (1, 16, m.getChannel()) - 1);
            ev.key = (int16_t) m.getNoteNumber();
            ev.velocity = on ? (double) m.getFloatVelocity() : 0.0;
            _note_events.push_back (ev);
            _event_ptrs.push_back (&_note_events.back().header);
        }
        else
        {
            for (int i = 0; i < (int) _midi_input_ports; ++i)
            {
                clap_event_midi_t ev {};
                ev.header.size = sizeof (ev);
                ev.header.time = (uint32_t) sample;
                ev.header.type = CLAP_EVENT_MIDI;
                ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                ev.port_index = (uint16_t) i;
                const int bytes = juce::jmin (3, m.getRawDataSize());
                for (int b = 0; b < bytes; ++b) ev.data[b] = m.getRawData()[b];
                _midi_events.push_back (ev);
                _event_ptrs.push_back (&_midi_events.back().header);
            }
        }
    }
    midiMessages.clear();

    std::sort (_event_ptrs.begin(), _event_ptrs.end(),
               [] (const clap_event_header_t* a, const clap_event_header_t* b)
               { return a->time < b->time; });
    _in_state.events = _event_ptrs.data();
    _in_state.count = _event_ptrs.size();

    // 3) 音频端口：输入先复制到独立 scratch（避免不允许 in-place 时输入被输出覆盖），
    // 输出直接写进 JUCE 的 processBlock 缓冲。
    const int juce_channels = buffer.getNumChannels();
    for (int ch = 0; ch < _total_input_channels; ++ch)
        if (ch < juce_channels)
            _input_scratch.copyFrom (ch, 0, buffer, ch, 0, num_samples);

    int in_offset = 0;
    for (int port = 0; port < _audio_input_ports; ++port)
    {
        clap_audio_buffer_t b {};
        uint32_t chans = 0;
        if (_audio_ports != nullptr)
        {
            clap_audio_port_info_t info {};
            if (_audio_ports->get (_plugin, (uint32_t) port, true, &info)) chans = info.channel_count;
        }
        chans = juce::jmin (chans, (uint32_t) juce::jmax (0, _total_input_channels - in_offset));
        _input_ptrs[(size_t) port].clear();
        for (uint32_t c = 0; c < chans; ++c)
            _input_ptrs[(size_t) port].push_back (
                _input_scratch.getNumChannels() > 0
                    ? _input_scratch.getWritePointer (in_offset + (int) c) : nullptr);
        b.channel_count = chans;
        b.data32 = chans > 0 ? _input_ptrs[(size_t) port].data() : nullptr;
        b.constant_mask = 0;
        _clap_inputs[(size_t) port] = b;
        in_offset += (int) chans;
    }
    int out_offset = 0;
    for (int port = 0; port < _audio_output_ports; ++port)
    {
        clap_audio_buffer_t b {};
        uint32_t chans = 0;
        if (_audio_ports != nullptr)
        {
            clap_audio_port_info_t info {};
            if (_audio_ports->get (_plugin, (uint32_t) port, false, &info)) chans = info.channel_count;
        }
        chans = juce::jmin (chans, (uint32_t) juce::jmax (0, juce::jmin (_total_output_channels, juce_channels) - out_offset));
        _output_ptrs[(size_t) port].clear();
        for (uint32_t c = 0; c < chans; ++c)
            _output_ptrs[(size_t) port].push_back (buffer.getWritePointer (out_offset + (int) c));
        b.channel_count = chans;
        b.data32 = chans > 0 ? _output_ptrs[(size_t) port].data() : nullptr;
        b.constant_mask = 0;
        _clap_outputs[(size_t) port] = b;
        out_offset += (int) chans;
    }

    clap_process_t process {};
    process.steady_time = _steady_time;
    process.frames_count = (uint32_t) num_samples;
    process.transport = nullptr;
    process.audio_inputs = _clap_inputs.empty() ? nullptr : _clap_inputs.data();
    process.audio_outputs = _clap_outputs.empty() ? nullptr : _clap_outputs.data();
    process.audio_inputs_count = (uint32_t) _clap_inputs.size();
    process.audio_outputs_count = (uint32_t) _clap_outputs.size();
    process.in_events = &_in_events;
    process.out_events = &_out_events;

    _steady_time += num_samples;
    const auto status = _plugin->process (_plugin, &process);
    juce::ignoreUnused (status);

    HandleOutputEvents (midiMessages, num_samples);
}

void ClapPluginInstance::HandleOutputEvents (juce::MidiBuffer& midiMessages, int numSamples)
{
    for (size_t i = 0; i < _out_state.count; ++i)
    {
        const auto* header = reinterpret_cast<const clap_event_header_t*> (_out_state.data[i].data());
        const int sample = numSamples > 0
            ? juce::jlimit (0, numSamples - 1, (int) header->time) : 0;
        switch (header->type)
        {
            case CLAP_EVENT_NOTE_ON:
            case CLAP_EVENT_NOTE_OFF:
            case CLAP_EVENT_NOTE_CHOKE:
            {
                const auto* ev = reinterpret_cast<const clap_event_note_t*> (header);
                if (ev->channel < 0 || ev->key < 0) break;
                if (header->type == CLAP_EVENT_NOTE_ON)
                    midiMessages.addEvent (juce::MidiMessage::noteOn (
                        juce::jlimit (1, 16, (int) ev->channel + 1), (int) ev->key,
                        (juce::uint8) juce::jlimit (1, 127, (int) std::lround (ev->velocity * 127.0))), sample);
                else
                    midiMessages.addEvent (juce::MidiMessage::noteOff (
                        juce::jlimit (1, 16, (int) ev->channel + 1), (int) ev->key), sample);
                break;
            }
            case CLAP_EVENT_MIDI:
            {
                const auto* ev = reinterpret_cast<const clap_event_midi_t*> (header);
                const int bytes = juce::jmin (3, (int) header->size - (int) sizeof (clap_event_header_t));
                if (bytes > 0)
                    midiMessages.addEvent (juce::MidiMessage (ev->data, bytes), sample);
                break;
            }
            case CLAP_EVENT_MIDI_SYSEX:
            {
                const auto* ev = reinterpret_cast<const clap_event_midi_sysex_t*> (header);
                if (ev->buffer != nullptr && ev->size > 0)
                    midiMessages.addEvent (juce::MidiMessage (ev->buffer, (int) ev->size), sample);
                break;
            }
            case CLAP_EVENT_PARAM_VALUE:
            case CLAP_EVENT_PARAM_MOD:
            {
                const auto* ev = reinterpret_cast<const clap_event_param_value_t*> (header);
                if (const auto it = _param_map.find (ev->param_id); it != _param_map.end())
                    it->second->SetFromPlugin (
                        header->type == CLAP_EVENT_PARAM_VALUE ? ev->value
                                                               : it->second->NormalizedToPlain (it->second->getValue()) + ev->value);
                break;
            }
            default:
                break;
        }
    }
}

void ClapPluginInstance::getStateInformation (juce::MemoryBlock& destData)
{
    destData.reset();
    if (_state_ext == nullptr || _state_ext->save == nullptr || _plugin == nullptr)
        return;
    struct OutCtx { juce::MemoryBlock* block; size_t pos; } ctx { &destData, 0 };
    clap_ostream_t stream { &ctx, [] (const clap_ostream_t* s, const void* data, uint64_t size) -> int64_t
    {
        auto* c = static_cast<OutCtx*> (s->ctx);
        if (size == 0) return 0;
        if (c->pos + size > c->block->getSize())
            c->block->setSize (c->pos + size);
        std::memcpy ((char*) c->block->getData() + c->pos, data, (size_t) size);
        c->pos += (size_t) size;
        return (int64_t) size;
    } };
    if (! _state_ext->save (_plugin, &stream))
        destData.reset();
}

void ClapPluginInstance::setStateInformation (const void* data, int sizeInBytes)
{
    if (_state_ext == nullptr || _state_ext->load == nullptr || _plugin == nullptr
        || data == nullptr || sizeInBytes <= 0)
        return;
    struct InCtx { const void* data; size_t size; size_t pos; } ctx { data, (size_t) sizeInBytes, 0 };
    clap_istream_t stream { &ctx, [] (const clap_istream_t* s, void* buffer, uint64_t size) -> int64_t
    {
        auto* c = static_cast<InCtx*> (s->ctx);
        const size_t remaining = c->pos < c->size ? c->size - c->pos : 0;
        const size_t take = (size_t) juce::jmin<uint64_t> (size, remaining);
        if (take > 0)
        {
            std::memcpy (buffer, (const char*) c->data + c->pos, take);
            c->pos += take;
        }
        return (int64_t) take;
    } };
    if (_state_ext->load (_plugin, &stream))
        RefreshParameterValues();
}

void ClapPluginInstance::RefreshParameterValues()
{
    if (_params_ext == nullptr || _plugin == nullptr) return;
    for (auto* p : _param_list)
    {
        double v = p->NormalizedToPlain (p->getValue());
        if (_params_ext->get_value (_plugin, p->_info.id, &v))
            p->SetFromPlugin (v);
    }
}

juce::AudioProcessorEditor* ClapPluginInstance::createEditor()
{
    if (_gui == nullptr || _plugin == nullptr) return nullptr;
    if (! _gui->is_api_supported (_plugin, CLAP_WINDOW_API_WIN32, false)) return nullptr;
    return new ClapEditor (*this, _gui);
}

//==============================================================================
void ClapPluginFormat::findAllTypesForFile (juce::OwnedArray<juce::PluginDescription>& results,
                                            const juce::String& fileOrIdentifier)
{
    const juce::File file (fileOrIdentifier);
    if (! file.existsAsFile() || ! file.hasFileExtension ("clap")) return;
    auto lib = GetClapLibrary (file);
    if (lib == nullptr || lib->factory == nullptr) return;
    const auto count = lib->factory->get_plugin_count (lib->factory);
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto* d = lib->factory->get_plugin_descriptor (lib->factory, i);
        if (d == nullptr || d->id == nullptr || d->name == nullptr) continue;
        auto desc = std::make_unique<juce::PluginDescription>();
        FillDescription (*desc, file, *d);
        results.add (desc.release());
    }
}

bool ClapPluginFormat::fileMightContainThisPluginType (const juce::String& fileOrIdentifier)
{
    const juce::File file (fileOrIdentifier);
    return file.existsAsFile() && file.hasFileExtension ("clap");
}

juce::String ClapPluginFormat::getNameOfPluginFromIdentifier (const juce::String& fileOrIdentifier)
{
    return juce::File (fileOrIdentifier).getFileNameWithoutExtension();
}

bool ClapPluginFormat::pluginNeedsRescanning (const juce::PluginDescription& description)
{
    const juce::File file (description.fileOrIdentifier);
    return file.existsAsFile() && file.getLastModificationTime() != description.lastFileModTime;
}

bool ClapPluginFormat::doesPluginStillExist (const juce::PluginDescription& description)
{
    return juce::File (description.fileOrIdentifier).existsAsFile();
}

void ClapPluginFormat::recursiveFileSearch (juce::StringArray& results, const juce::File& directory,
                                            bool recursive)
{
    if (! directory.isDirectory()) return;
    juce::Array<juce::File> files;
    directory.findChildFiles (files, juce::File::findFiles, recursive, "*.clap");
    for (const auto& f : files)
        results.addIfNotAlreadyThere (f.getFullPathName());
}

juce::StringArray ClapPluginFormat::searchPathsForPlugins (const juce::FileSearchPath& directoriesToSearch,
                                                            bool recursive, bool)
{
    juce::StringArray results;
    for (int i = 0; i < directoriesToSearch.getNumPaths(); ++i)
        recursiveFileSearch (results, directoriesToSearch[i], recursive);
    // CLAP_PATH：与 PATH 同格式的目录列表。
    const auto clap_path = juce::SystemStats::getEnvironmentVariable ("CLAP_PATH", {});
    if (clap_path.isNotEmpty())
        for (const auto& dir : juce::StringArray::fromTokens (clap_path, ";", "\""))
            recursiveFileSearch (results, juce::File (dir.trim ().unquoted ()), true);
    return results;
}

juce::FileSearchPath ClapPluginFormat::getDefaultLocationsToSearch()
{
    juce::FileSearchPath path;
    auto add = [&path] (const juce::File& f) { if (f.isDirectory()) path.add (f); };
    add (juce::File ("C:/Program Files/Common Files/CLAP"));
    add (juce::File ("C:/Program Files/CLAP"));
    const auto app_data = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
    add (app_data.getChildFile ("August").getChildFile ("CLAP"));
    add (app_data.getChildFile ("CLAP"));
    add (juce::File::getSpecialLocation (juce::File::userHomeDirectory).getChildFile (".clap"));
    add (juce::File::getSpecialLocation (juce::File::globalApplicationsDirectory)
             .getChildFile ("Common Files").getChildFile ("CLAP"));
    return path;
}

void ClapPluginFormat::createPluginInstance (const juce::PluginDescription& description,
                                             double, int, PluginCreationCallback callback)
{
    const juce::File file (description.fileOrIdentifier);
    auto lib = GetClapLibrary (file);
    juce::String error;
    auto setup = CreateClapSetup (lib, description, error);
    if (setup == nullptr)
    {
        callback (nullptr, error.isNotEmpty() ? error : juce::String ("CLAP 插件加载失败"));
        return;
    }
    auto instance = std::make_unique<ClapPluginInstance> (std::move (setup));
    callback (std::move (instance), {});
}

} // namespace august
