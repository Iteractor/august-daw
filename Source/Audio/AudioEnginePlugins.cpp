//==============================================================================
// AudioEngine · 插件生命周期（从 AudioEngine.cpp 拆出）
// 职责：VST3 插件的加载/卸载/恢复、节点级插件加载、插件状态与模型的往返
// （CapturePluginStatesToModel / ReloadPluginsFromModel）、以及
// 试听与钢琴窗用的单音触发（TriggerTestNote / PreviewNoteOn 等）。
//==============================================================================

#include "AudioEngineInternal.h"

namespace august {

namespace {
// 该轨道图的乐器节点上是否已经有"真正的插件配置"。
// 用来判定**谁权威**：节点级有配置 → 节点图说话（新式工程，后的做法）；
// 没有（或只有内置占位）→ 才回退到轨道级旧属性（前的工程）。
// 见 ReloadPluginsFromModel 里那处"Vital 变成 Reverb"的说明。
bool GraphHasConfiguredInstrumentNode (const NodeGraphModel* graph)
{
    if (graph == nullptr)
        return false;

    for (const auto& entry : graph->GetNodes())
    {
        if (entry.second.type != MixNodeType::kPluginInstrument)
            continue;
        const auto* info = graph->GetNodePlugin (entry.first);
        if (info != nullptr && info->IsSet() && ! info->IsBuiltin())
            return true;
    }
    return false;
}
} // namespace

//==============================================================================
//==============================================================================
// 把"按文件找描述"做成公共入口。
// （用户："去除所有 VST2 相关内容"）：宿主只支持 VST3，不再有
// .dll / VST2 的兜底分支，也不再提示"VST2 没启用"—— 直接说这个文件里没找到插件。
// 在一个 .vst3 包（可能有几百个类型）里挑出"用户点的那个"。
// 找不到同名才退回第一个 —— 单插件包（Bouncer 之类）行为不变。
static juce::PluginDescription* PickDescription (juce::OwnedArray<juce::PluginDescription>& found,
                                                 const juce::String& preferred_name)
{
    if (found.isEmpty())
        return nullptr;
    const auto wanted = preferred_name.trim();
    if (wanted.isNotEmpty())
    {
        for (auto* candidate : found)
            if (candidate != nullptr && candidate->name.equalsIgnoreCase (wanted))
                return candidate;
        for (auto* candidate : found)
            if (candidate != nullptr && candidate->name.containsIgnoreCase (wanted))
                return candidate;
    }
    return found.getFirst();
}

bool AudioEngine::ScanPluginFileForDescription (const juce::File& plugin_file,
                                                juce::PluginDescription& out_description,
                                                const juce::String& preferred_plugin_name) const
{
    const juce::String path = plugin_file.getFullPathName();

    // 先用扩展名/后缀快速排除（只认 .vst3 包），避免对每个格式都去 LoadLibrary
    // 一把（慢，遇到坏插件还可能弹窗）。
    auto try_format = [&] (juce::AudioPluginFormat* format) -> bool
    {
        if (format == nullptr)
            return false;
        if (! format->fileMightContainThisPluginType (path))
            return false;
        juce::OwnedArray<juce::PluginDescription> found;
        format->findAllTypesForFile (found, path);
        auto* picked = PickDescription (found, preferred_plugin_name);
        if (picked == nullptr)
            return false;
        out_description = *picked;
        return true;
    };
    auto try_index = [&] (int index) -> bool
    {
        return index >= 0 && try_format (_plugin_format_manager.getFormat (index));
    };

    if (try_index (_plugin_format_vst3_index))
        return true;

    // 兜底：其余已注册格式（顺序与 addDefaultFormatsToManager 一致）。
    for (int i = 0; i < _plugin_format_manager.getNumFormats(); ++i)
    {
        if (i == _plugin_format_vst3_index)
            continue;
        if (try_index (i))
            return true;
    }
    return false;
}

//==============================================================================
// 节点参数的可绑定抽象（轨道头旋钮 + MIDI 映射行共用）。
// 这段"列出某轨可绑参数"的逻辑原来只写在 MainComponent 的一个 lambda 里，只有
// 轨道头旋钮能用。抽到引擎后 MIDI 映射行与旋钮绑定走**同一份**枚举，
// 两边看到的参数名与值域（归一化 0..1，与自动化 `plugin:` 曲线同量纲）不可能不一致。
std::vector<AudioEngine::BindableParamRef> AudioEngine::GetBindableNodeParams (int track_id) const
{
    std::vector<BindableParamRef> out;
    const auto* graph = _model.GetTrackGraph (track_id);
    if (graph == nullptr)
        return out;

    for (const auto& entry : graph->GetNodes())
    {
        const auto type = entry.second.type;
        if (IsUtilityNodeType (type))
        {
            const auto defs = GetNodeParamDefs (type);
            int slots = (int) defs.size();
            // com / spl 的有效参数个数受引脚数限制（与节点图 UI 的显示保持一致）。
            if (type == MixNodeType::kCombine)
                slots = juce::jmin (slots, entry.second.num_input_pins);
            else if (type == MixNodeType::kCrossover)
                slots = juce::jmin (slots, entry.second.num_output_pins - 1);
            for (int p = 0; p < slots; ++p)
                out.push_back ({ (int) entry.first, p,
                                 entry.second.title + " · " + defs[(size_t) p].name });
            continue;
        }
        if (type != MixNodeType::kPluginFX && type != MixNodeType::kPluginInstrument)
            continue;
        juce::AudioProcessor* plugin = _mix_engine.GetPluginProcessor (entry.first);
        if (plugin == nullptr)
            continue;
        const auto& params = plugin->getParameters();
        for (int p = 0; p < (int) params.size(); ++p)
            out.push_back ({ (int) entry.first, p,
                             entry.second.title + " · " + params[(size_t) p]->getName (40) });
    }
    return out;
}

bool AudioEngine::GetNodeParamNormalized (int node_id, int param_index, double& value01) const
{
    if (node_id <= 0 || param_index < 0)
        return false;
    const auto node = (MixNodeID) node_id;

    if (auto* utility = _mix_engine.GetCachedUtilityProcessor (node))
    {
        double lo = 0.0, hi = 1.0, step = 0.0;
        if (! utility->GetParamRangeForAutomation (param_index, lo, hi, step) || hi <= lo)
            return false;
        value01 = juce::jlimit (0.0, 1.0,
                                (utility->GetParamPhysical (param_index) - lo) / (hi - lo));
        return true;
    }

    if (auto* processor = _mix_engine.GetPluginProcessor (node))
    {
        const auto& params = processor->getParameters();
        if (param_index >= (int) params.size())
            return false;
        value01 = juce::jlimit (0.0, 1.0, (double) params[(size_t) param_index]->getValue());
        return true;
    }
    return false;
}

bool AudioEngine::SetNodeParamNormalized (int node_id, int param_index, double value01)
{
    if (node_id <= 0 || param_index < 0)
        return false;
    const auto node = (MixNodeID) node_id;
    const double v = juce::jlimit (0.0, 1.0, value01);

    // 内置节点：直写它自己的参数存储（不走参数树，见的说明）。
    if (auto* utility = _mix_engine.GetCachedUtilityProcessor (node))
    {
        double lo = 0.0, hi = 1.0, step = 0.0;
        if (! utility->GetParamRangeForAutomation (param_index, lo, hi, step))
            return false;
        double physical = lo + (hi - lo) * v;
        if (step > 0.0 && step < (hi - lo))
            physical = std::round (physical / step) * step;
        utility->SetParamPhysical (param_index, juce::jlimit (lo, hi, physical));
        return true;
    }

    // 第三方插件：必须 setValueNotifyingHost（部分 JUCE/APVTS 系插件只认变更通知）。
    if (auto* processor = _mix_engine.GetPluginProcessor (node))
    {
        const auto& params = processor->getParameters();
        if (param_index >= (int) params.size())
            return false;
        params[(size_t) param_index]->setValueNotifyingHost ((float) v);
        return true;
    }
    return false;
}

// 当前已注册的插件格式名（诊断/回归用）。
juce::StringArray AudioEngine::GetPluginFormatNames() const
{
    juce::StringArray names;
    for (int i = 0; i < _plugin_format_manager.getNumFormats(); ++i)
        if (auto* format = _plugin_format_manager.getFormat (i))
            names.add (format->getName());
    return names;
}

juce::AudioPluginFormat* AudioEngine::FindPluginFormatByName (
    const juce::String& format_name) const
{
    if (format_name.isEmpty())
        return nullptr;

    // （用户："去除所有 VST2 相关内容"）：只认 VST3。
    if (format_name.containsIgnoreCase ("VST3") && _plugin_format_vst3_index >= 0)
        return _plugin_format_manager.getFormat (_plugin_format_vst3_index);

    for (int i = 0; i < _plugin_format_manager.getNumFormats(); ++i)
    {
        auto* format = _plugin_format_manager.getFormat (i);
        if (format != nullptr && format->getName().equalsIgnoreCase (format_name))
            return format;
    }
    return nullptr;
}

//==============================================================================
juce::String AudioEngine::LoadPluginToTrack (int track_id, const juce::PluginDescription& description)
{
    // 报错文案跟随构建开关 —— 没编入 VST2 时明确说只支持 VST3。
    if (! description.pluginFormatName.isEmpty()
        && FindPluginFormatByName (description.pluginFormatName) == nullptr)
#if AUGUST_VST2_ENABLED
        return juce::String (u8"插件格式不支持：") + description.pluginFormatName;
#else
        return juce::String (u8"插件格式不支持（本宿主只支持 VST3）：")
               + description.pluginFormatName;
#endif

    juce::String error_message;
    auto instance = _plugin_format_manager.createPluginInstance (
        description, _sample_rate.load (std::memory_order_relaxed), 512, error_message);
    if (instance == nullptr)
        return error_message.isNotEmpty() ? error_message : "Failed to load plugin: " + description.name;

    if (! instance->acceptsMidi())
        return "Selected plugin does not accept MIDI input";

    // 找到（或创建）该轨的 PluginInstrument 节点并接入默认路由。
    auto& graph = _model.GetOrCreateTrackGraph (track_id);
    const MixNodeID node_id = FindOrCreateInstrumentNode (track_id, graph, description.name);

    // 移除旧实例（如内置乐器），把插件信息写入节点；
    // 实例由 SyncTrackToMixGraph 的预加载步骤统一创建（含状态恢复），避免二次注册。
    _mix_engine.RemoveNodeFromGraph (node_id);

    MixNodePluginInfo info;
    info.name = description.name;
    info.format = description.pluginFormatName;
    info.identifier = description.fileOrIdentifier;
    info.uid = description.uniqueId;
    info.state = {};
    info.valid = true;
    graph.SetNodePlugin (node_id, info);

    AppLog::Log ("restore: track " + juce::String (track_id) + " syncing graph");
    const auto sync_error = SyncTrackToMixGraph (track_id);
    AppLog::Log ("restore: track " + juce::String (track_id) + " graph synced, err="
                 + (sync_error.IsError() ? sync_error.message : juce::String ("none")));
    if (sync_error.IsError())
    {
        // （用户："拖入插件有时明明能正常使用却报告未加载"）：
        // sync_error 也可能只是自动接线前的拓扑/连线校验失败，而插件实例
        // 其实已经装进节点图并能发声。只在"引擎里确实没有这个插件实例"时
        // 才标成无效并报未加载；实例有效则让调用方继续自动接线并再同步一次。
        const bool actually_loaded = _mix_engine.HasNode (node_id)
                                     && _mix_engine.GetPluginProcessor (node_id) != nullptr;
        if (! actually_loaded)
        {
            graph.SetNodePluginValid (node_id, false);
            return sync_error.message;
        }
        AppLog::Log ("plugin node loaded but first graph sync warned: " + sync_error.message);
        graph.SetNodePluginValid (node_id, true);
    }

    // 捕获加载后的默认状态（随工程保存；旧轨道属性兼容）。
    CaptureNodePluginState (node_id, track_id, graph, description.name, description.pluginFormatName,
                            description.fileOrIdentifier, description.uniqueId);

    AppLog::Log ("plugin loaded on track " + juce::String (track_id) + ": " + description.name
                 + " (" + description.pluginFormatName + ")");

    return {};
}

void AudioEngine::CaptureNodePluginState (MixNodeID node_id, int track_id, NodeGraphModel& graph_model,
                                          const juce::String& plugin_name,
                                          const juce::String& plugin_format,
                                          const juce::String& plugin_identifier, int plugin_uid)
{
    auto* plugin = _mix_engine.GetPluginProcessor (node_id);
    if (plugin == nullptr)
        return;

    void* state_data = nullptr;
    size_t state_size = 0;
    if (! CapturePluginStateSafely (plugin, &state_data, &state_size))
    {
        // （测评 §6.6）：内置乐器（如 August Instrument / 3x Osc）本身不提供
        // 插件状态（参数都在图模型的节点属性里），捕获为空是预期行为 —— 以前每条内置
        // 乐器每次保存都打印一句 "plugin state capture FAILED"，看起来像保存失败。
        if (plugin_format != "builtin")
            AppLog::Log ("plugin state capture FAILED (node " + juce::String (node_id) + ")");
        return;
    }
    const juce::String state_b64 = juce::Base64::toBase64 (state_data, state_size);
    std::free (state_data);

    graph_model.SetNodePluginState (node_id, state_b64);

    // 旧轨道级插件属性（保存/加载兼容；内置乐器不写）。
    // （用户报告"midiin→vital→reverb→audioout 重新加载后变成 midiin→reverb→reverb→audioout"）：
    // **这里原来对任何插件节点都写**，而"轨道级"只有一个槽位 —— 于是一条"乐器 + FX"的轨道
    // 上，最后被捕获的那个插件（该轨的 Reverb 效果器）会把轨道级属性整个顶掉。下次加载工程时
    // 那段残留又反过来覆盖乐器节点（见 ReloadPluginsFromModel），Vital 就被静默换成了 Reverb。
    // 旧属性的语义本来就是"这条**乐器轨**的乐器"，所以只允许乐器节点写它。
    if (plugin_format != "builtin")
    {
        const auto* node = graph_model.GetNode (node_id);
        if (node != nullptr && node->type == MixNodeType::kPluginInstrument)
            _model.SetTrackPlugin (track_id, plugin_name, plugin_format, plugin_identifier,
                                   plugin_uid, state_b64, false);
    }
}

juce::String AudioEngine::LoadPluginToTrack (int track_id, const juce::File& plugin_file)
{
    // 需要先扫描文件获得完整的 PluginDescription（name/uid/version 等），
    // 手工构造的描述缺少必要字段会导致加载失败。
    // 文案跟随构建开关（开 VST2 时不再写死 VST3）。
    juce::PluginDescription description;
    if (! ScanPluginFileForDescription (plugin_file, description))
#if AUGUST_VST2_ENABLED
        return "No supported plugin found in file: " + plugin_file.getFileName();
#else
        return "No VST3 plugin found in file: " + plugin_file.getFileName();
#endif

    const auto result = LoadPluginToTrack (track_id, description);
    return result;
}

//==============================================================================
// （用户要求"直接把 .vst3 拖进节点图"）：判断插件是乐器还是效果器，
// 由它决定新建节点的类型（用户不该被要求"先选菜单再选文件"）。
// 与 LoadPluginToNode 用同一个 VST3 格式实例扫描，判据一致；
// 扫描不出描述时按效果器处理（FX 节点对输入输出的校验更宽松）。
bool AudioEngine::IsPluginFileInstrument (const juce::File& plugin_file) const
{
    return IsPluginFileInstrument (plugin_file, {});
}

bool AudioEngine::IsPluginFileInstrument (const juce::File& plugin_file,
                                          const juce::String& preferred_plugin_name) const
{
    if (! plugin_file.exists())
        return false;

    // 不再只问 VST3 —— VST2 的 .dll 同样能判出是否乐器。
    // 按**用户点的那一个**判断（包里含乐器 ≠ 这个插件是乐器）。
    juce::PluginDescription description;
    if (! ScanPluginFileForDescription (plugin_file, description, preferred_plugin_name))
        return false;
    return description.isInstrument;
}

//==============================================================================
// 节点级插件加载（节点图编辑器双击插件节点 / 新建插件节点用）。
juce::String AudioEngine::LoadPluginToNode (int track_id, MixNodeID node_id,
                                            const juce::File& plugin_file)
{
    return LoadPluginToNode (track_id, node_id, plugin_file, {});
}

juce::String AudioEngine::LoadPluginToNode (int track_id, MixNodeID node_id,
                                            const juce::File& plugin_file,
                                            const juce::String& preferred_plugin_name)
{
    auto& graph = _model.GetOrCreateTrackGraph (track_id);
    const auto* node = graph.GetNode (node_id);
    if (node == nullptr)
        return "Node not found: " + juce::String (node_id);

    // 需要先扫描文件获得完整的 PluginDescription。
    // 格式无关（VST3 的 .vst3 / VST2 的 .dll 都走这里）。
    juce::PluginDescription description;
    if (! ScanPluginFileForDescription (plugin_file, description, preferred_plugin_name))
        return "No plugins found in file: " + plugin_file.getFileName();

    // （用户选择"按真实接口适配任意插件"）：不再用"乐器/效果器"
    // 两个类型去判定插件该不该装 —— 插件真实有哪些音频/MIDI 输入输出口，
    // 同步时按实例能力写到节点引脚上。这里只做实例化，不再按节点类型拒绝。
    juce::String error_message;
    auto instance = _plugin_format_manager.createPluginInstance (
        description, _sample_rate.load (std::memory_order_relaxed), 512, error_message);
    if (instance == nullptr)
        return error_message.isNotEmpty() ? error_message
                                          : "Failed to load plugin: " + description.name;

    const bool has_any_port = instance->acceptsMidi() || instance->producesMidi()
                              || instance->getTotalNumInputChannels() > 0
                              || instance->getTotalNumOutputChannels() > 0;
    if (! has_any_port)
        return "Selected plugin exposes no audio or MIDI inputs/outputs";
    instance.reset();   // 实际实例由同步预加载步骤创建

    // （按真实接口适配）：替换插件可能改变端口布局。旧连线按旧引脚
    // 下标保存，继续保留会接到错误的口上；先摘掉与该节点相关的线，加载成功后
    // 由节点图按新口重新自动接入（新节点本来就没有连线，此步是空操作）。
    {
        const auto old_connections = graph.GetConnections();
        for (const auto& conn : old_connections)
            if (conn.source.node_id == node_id || conn.dest.node_id == node_id)
                graph.RemoveConnection (conn.source, conn.dest);
    }

    // 替换旧实例，写入插件信息。
    _mix_engine.RemoveNodeFromGraph (node_id);

    MixNodePluginInfo info;
    info.name = description.name;
    info.format = description.pluginFormatName;
    info.identifier = description.fileOrIdentifier;
    info.uid = description.uniqueId;
    info.state = {};
    info.valid = true;
    graph.SetNodePlugin (node_id, info);

    AppLog::Log ("restore: track " + juce::String (track_id) + " syncing graph");
    const auto sync_error = SyncTrackToMixGraph (track_id);
    AppLog::Log ("restore: track " + juce::String (track_id) + " graph synced, err="
                 + (sync_error.IsError() ? sync_error.message : juce::String ("none")));
    if (sync_error.IsError())
    {
        graph.SetNodePluginValid (node_id, false);
        return sync_error.message;
    }

    CaptureNodePluginState (node_id, track_id, graph, description.name,
                            description.pluginFormatName, description.fileOrIdentifier,
                            description.uniqueId);
    return {};
}

// 卸载节点插件：乐器恢复内置乐器；效果器移除节点。
void AudioEngine::UnloadPluginFromNode (int track_id, MixNodeID node_id)
{
    auto& graph = _model.GetOrCreateTrackGraph (track_id);
    const auto* node = graph.GetNode (node_id);
    if (node == nullptr)
        return;

    if (OnPluginNodeRemoved && node->type == MixNodeType::kPluginInstrument)
        OnPluginNodeRemoved (track_id);

    if (node->type == MixNodeType::kPluginInstrument)
    {
        _mix_engine.RemoveNodeFromGraph (node_id);
        MixNodePluginInfo builtin;
        builtin.name = "August Instrument";
        builtin.format = "builtin";
        builtin.identifier = "builtin:august-instrument";
        builtin.valid = true;
        graph.SetNodePlugin (node_id, builtin);
        _model.ClearTrackPlugin (track_id, false);
    }
    else
    {
        // 效果器节点：移除节点及其连线。先通知 UI 关闭插件编辑器窗口，
        // 否则窗口持有的处理器指针在实例销毁后悬垂（删除挂载插件的节点崩溃）。
        NotifyPluginNodeRemoved (track_id);
        _mix_engine.RemoveNodeFromGraph (node_id);
        graph.RemoveNode (node_id);
    }

    SyncTrackToMixGraph (track_id);
}

// 把工程保存的音色重新灌进**现有**插件实例（不卸载、不重建）。
// 失败时把该插件重新拉回"跳过名单"，避免用户反复点着一颗会卡死的按钮。
juce::String AudioEngine::ReloadPluginStateForNode (int track_id, MixNodeID node_id)
{
    auto& graph = _model.GetOrCreateTrackGraph (track_id);
    const auto* info = graph.GetNodePlugin (node_id);
    if (info == nullptr)
        return juce::String (u8"这个节点上没有插件。");

    if (info->state.isEmpty())
        return juce::String (u8"工程里没有保存过这个插件的音色。");

    auto* plugin = _mix_engine.GetPluginProcessor (node_id);
    if (plugin == nullptr)
        return juce::String (u8"插件当前没有运行，请重新打开工程再试。");

    juce::MemoryOutputStream state_stream;
    if (! juce::Base64::convertFromBase64 (state_stream, info->state))
        return juce::String (u8"保存的音色数据已损坏，无法恢复。");

    const juce::String token = august::MakePluginStateRestoreToken (info->name, info->uid);
    august::SetPluginStateRestoreSkipped (token, false);   // 用户明确重试：先移出跳过名单

    AppLog::Log ("plugin state reload begin: " + info->name);
    august::SetPendingPluginStateRestore (token);
    const bool ok = RestorePluginStateSafely (plugin, state_stream.getData(),
                                              (size_t) state_stream.getDataSize());
    august::SetPendingPluginStateRestore (juce::String());
    AppLog::Log (juce::String ("plugin state reload ") + (ok ? "done: " : "FAILED: ") + info->name);

    if (! ok)
    {
        august::SetPluginStateRestoreSkipped (token, true);
        return juce::String (u8"这个插件没有接受恢复的音色，已保持原样。");
    }

    // 音色变了：这里**不**重建链路、也不动通道数镜像 —— 只把"可播放"这件事做对。
    // （旧实现整条走 SyncTrackToMixGraph，会按模型把刚恢复好的实例再拆一遍。）
    return {};
}

void AudioEngine::UnloadPluginFromTrack (int track_id)
{
    // 先通知 UI 关闭插件编辑器窗口（编辑器由窗口持有，必须先于插件实例销毁）。
    if (OnPluginNodeRemoved)
        OnPluginNodeRemoved (track_id);

    // 移除 VST3 实例，恢复默认内置乐器。
    auto& graph = _model.GetOrCreateTrackGraph (track_id);
    for (const auto& entry : graph.GetNodes())
    {
        if (entry.second.type != MixNodeType::kPluginInstrument)
            continue;
        if (! entry.second.plugin.IsSet() || entry.second.plugin.IsBuiltin())
            continue;

        _mix_engine.RemoveNodeFromGraph (entry.first);

        MixNodePluginInfo builtin;
        builtin.name = "August Instrument";
        builtin.format = "builtin";
        builtin.identifier = "builtin:august-instrument";
        builtin.valid = true;
        graph.SetNodePlugin (entry.first, builtin);
        break;
    }

    SyncTrackToMixGraph (track_id);
    _model.ClearTrackPlugin (track_id, false);
    AppLog::Log ("plugin unloaded from track " + juce::String (track_id));
}

//==============================================================================
// SEH 包装（见 AudioEngineInternal.h 的 CallWithSehGuard 说明）。
// 外部插件在实例化/找回 UID/恢复状态时可能直接读坏指针（用户工程里的 Vital 就是），
// 一次崩溃会带走整个加载流程。这里兜住：崩了就标记该插件无效、继续加载其它轨道。
//==============================================================================
juce::String AudioEngine::RestorePluginToTrack (int track_id)
{
    _last_restore_error.clear();

    const bool ok = CallWithSehGuard ([this, track_id]
    {
        _last_restore_error = RestorePluginToTrackImpl (track_id);
    });

    if (! ok)
    {
        const juce::String message =
            "Plugin on track " + juce::String (track_id)
            + " crashed the host while restoring (SEH). It has been marked invalid; "
              "right-click the track to clear or replace it.";
        AppLog::Log (message);
        _model.SetTrackPluginValid (track_id, false, false);
        return message;
    }

    return _last_restore_error;
}

juce::String AudioEngine::RestorePluginToTrackImpl (int track_id)
{
    const auto track = _model.GetTrack (track_id);
    if (! track.isValid() || ! _model.HasTrackPlugin (track_id))
        return {};

    const juce::String plugin_name = _model.GetTrackPluginName (track_id);
    const juce::String format_name = track.getProperty (kPropPluginFormatName).toString();
    const juce::String identifier = track.getProperty (kPropPluginIdentifier).toString();
    const int plugin_uid = (int) track.getProperty (kPropPluginUid);
    const juce::String saved_state = track.getProperty (kPropPluginState).toString();
    AppLog::Log ("restore: track " + juce::String (track_id) + " plugin \"" + plugin_name
                 + "\" format=" + format_name + " state=" + juce::String (saved_state.length()));

    // 把插件信息写到该轨 PluginInstrument 节点，由 SyncTrackToMixGraph 创建实例并恢复状态。
    auto& graph = _model.GetOrCreateTrackGraph (track_id);
    const MixNodeID node_id = FindOrCreateInstrumentNode (track_id, graph, plugin_name);

    // 兜底：节点上已有**真正的插件配置**时绝不覆盖。
    // 这条兼容路径的语义是"给还没有插件的旧工程补上乐器"，不是"替换现有乐器"；
    // 以前它会无条件覆盖，于是 Vital 被同轨 FX 的残留属性换成了 Reverb（不可逆，音色状态一起丢）。
    if (const auto* existing = graph.GetNodePlugin (node_id);
        existing != nullptr && existing->IsSet() && ! existing->IsBuiltin())
    {
        AppLog::Log ("track " + juce::String (track_id) + ": keep node-level plugin \""
                     + existing->name + "\", ignore legacy track-level \"" + plugin_name + "\"");
        return {};
    }

    MixNodePluginInfo info;
    info.name = plugin_name;
    info.format = format_name;
    info.identifier = identifier;
    info.uid = plugin_uid;
    info.state = saved_state;
    info.valid = true;
    graph.SetNodePlugin (node_id, info);

    AppLog::Log ("restore: track " + juce::String (track_id) + " syncing graph");
    const auto sync_error = SyncTrackToMixGraph (track_id);
    AppLog::Log ("restore: track " + juce::String (track_id) + " graph synced, err="
                 + (sync_error.IsError() ? sync_error.message : juce::String ("none")));
    if (sync_error.IsError())
    {
        // 插件缺失/损坏：标记无效，后续加载工程不再自动重试（可右键清除）。
        _model.SetTrackPluginValid (track_id, false, false);
        AppLog::Log ("plugin restore FAILED on track " + juce::String (track_id) + ": "
                     + sync_error.message);
        return "Plugin \"" + plugin_name + "\" missing or failed to load: " + sync_error.message;
    }

    return {};
}

void AudioEngine::ReportPluginLoadDetail (const juce::String& text)
{
    if (_plugin_load_detail_hook)
        _plugin_load_detail_hook (text);
}

//==============================================================================
// （P0-4）：把某个插件从"实例化卡死"跳过名单里拿掉（右键菜单用）。
//==============================================================================
bool AudioEngine::ClearPluginCreateSkip (const juce::String& name, int uid)
{
    const juce::String token = MakePluginStateRestoreToken (name, uid);
    if (token.isEmpty() || ! IsPluginCreateSkipped (token))
        return false;
    SetPluginCreateSkipped (token, false);
    AppLog::Log ("plugin create skip CLEARED: " + token);
    return true;
}

std::unique_ptr<juce::AudioProcessor> AudioEngine::CreatePluginInstanceFromInfo (
    const MixNodePluginInfo& info, juce::String& error)
{
    if (info.IsBuiltin())
        return std::make_unique<BuiltInInstrumentProcessor>();

    //==========================================================================
    // （用户 P0-4："插件沙箱缺失"）：实例化隔离。
    // 第三方 createPluginInstance 是同步调用，宿主没法设超时；它一旦不返回，
    // 整个进程就卡在那里（用户只能强杀，下次打开工程又卡在同一处 —— 死循环）。
    // 这里用"落盘标记 + 跳过名单"把死循环打断：
    // ① 进 create 之前写 pending 标记（立刻落盘）；
    // ② 正常返回就清掉；
    // ③ 下次启动若标记还在 → 说明上次就是这个插件把进程带走了 →
    // 拉黑，本次**直接不实例化**（节点留空 + 说明），工程因此能打开。
    // 用户想再试：右键节点 →「允许重新尝试加载这个插件」。
    //==========================================================================
    const juce::String create_token = MakePluginStateRestoreToken (info.name, info.uid);
    if (IsPluginCreateSkipped (create_token))
    {
        error = "Plugin \"" + info.name + "\" was skipped: it did not return while loading last "
                "time (the app had to be killed). The node has been left empty - right-click it "
                "and choose \"Try loading this plugin again\" after reinstalling or updating it.";
        AppLog::Log ("plugin create SKIPPED (known hang): " + create_token);
        return nullptr;
    }

    juce::PluginDescription description;
    description.name = info.name;
    description.pluginFormatName = info.format;
    description.fileOrIdentifier = info.identifier;
    description.uniqueId = info.uid;

    // VST3 需要完整描述（版本/uid 等），按文件路径重新扫描并匹配。
    // Bug #5：必须用全局唯一标识符（UID）精确匹配，禁止按名称
    // 回退——名称相似/同名不同版本会"张冠李戴"（Vital 被加载成 Bouncer 的根源）。
    // 匹配不到时返回空（节点置灰 + 提示用户手动替换），绝不自动替代。
    // 改成按**格式名**找格式（VST3 与 VST2 都能走这条精确匹配）。
    // 以前这里写死 VST3，于是保存过的 VST2 插件重开工程时不会被重新扫描/校验。
    auto* known_format = FindPluginFormatByName (info.format);
    if (known_format != nullptr && info.identifier.isNotEmpty())
    {
        juce::OwnedArray<juce::PluginDescription> found;
        // 扫包本身就可能很慢（一个 .vst3 包里几百个类型，每次加载都重扫），
        // 记下耗时才能判断"卡住"是扫包还是实例化。
        const double scan_t0 = juce::Time::getMillisecondCounterHiRes();
        AppLog::Log ("plugin scan begin: " + info.identifier);
        known_format->findAllTypesForFile (found, info.identifier);
        AppLog::Log ("plugin scan done in "
                     + juce::String (juce::Time::getMillisecondCounterHiRes() - scan_t0, 1)
                     + " ms, " + juce::String (found.size()) + " type(s)");
        bool found_exact = false;
        // （用户："有的插件死活找不到，它明明就在那里"）：
        // 只在**同一个文件内部**按名字兜底一次。这不是"张冠李戴"——
        // 文件路径就是工程里记的那一个，名字也对得上，只是 UID 变了
        // （插件升级/重编译后 UID 会变，VST3 规范允许）。旧代码遇到这种情况
        // 直接判"找不到"，于是用户看着插件明明装着却用不了。
        juce::PluginDescription name_fallback;
        int name_candidates = 0;
        bool adopted_by_name = false;
        for (auto* candidate : found)
        {
            // UID 精确匹配；候选 UID 为 0（罕见）且名称完全一致时视为同一插件。
            if (candidate->uniqueId == info.uid
                && (candidate->uniqueId != 0 || candidate->name == info.name))
            {
                description = *candidate;
                found_exact = true;
                break;
            }
            if (candidate->name.equalsIgnoreCase (info.name.trim()))
            {
                ++name_candidates;
                name_fallback = *candidate;
            }
        }
        if (! found_exact && name_candidates == 1)
        {
            description = name_fallback;
            found_exact = true;
            adopted_by_name = true;
        }
        if (! found_exact)
        {
            error = "Plugin \"" + info.name
                    + "\" (UID " + juce::String (info.uid)
                    + ") was not found or its UID changed. "
                      "The node has been left empty - right-click it and choose a replacement.";
            AppLog::Log ("plugin UID mismatch: " + info.name + " uid="
                         + juce::String (info.uid) + " file=" + info.identifier
                         + " candidates=" + juce::String (found.size())
                         + " name_matches=" + juce::String (name_candidates));
            return nullptr;
        }
        if (adopted_by_name)
        {
            AppLog::Log ("plugin matched by name (uid " + juce::String (info.uid) + " -> "
                         + juce::String (description.uniqueId) + "): " + info.name);
            const auto note = juce::String (u8"插件「") + info.name
                              + juce::String (u8"」的标识变了（多半升级过），已按名字重新对上。");
            if (! _load_warnings.contains (note))
                _load_warnings.add (note);
        }
    }
    else if (info.format.isNotEmpty() && ! info.identifier.isEmpty())
    {
        // 非 VST3（如 AU 等格式）：仅当保存的 UID 非 0 时校验；UID 为 0 的旧文件
        // 直接尝试按描述加载（无法精确校验，失败即置灰）。
    }

    // 实例化同样可能卡死（大采样器几十秒）。进去之前先把名字画到界面上。
    ReportPluginLoadDetail (juce::String (u8"实例化插件：") + info.name);

    const double create_t0 = juce::Time::getMillisecondCounterHiRes();
    AppLog::Log ("plugin create begin: " + info.name + " (uid " + juce::String (info.uid) + ")");
    // 这一行必须紧贴 create 之前 —— 它才是"卡死"能留下的唯一线索。
    SetPendingPluginCreate (create_token);
    auto instance = _plugin_format_manager.createPluginInstance (
        description, _sample_rate.load (std::memory_order_relaxed), 512, error);
    SetPendingPluginCreate (juce::String());
    AppLog::Log ("plugin create done in "
                 + juce::String (juce::Time::getMillisecondCounterHiRes() - create_t0, 1)
                 + " ms: " + info.name
                 + (instance != nullptr ? juce::String (" ok") : juce::String (" null")));
    if (instance == nullptr)
    {
        if (error.isEmpty())
            error = "Failed to load plugin: " + info.name;
        return nullptr;
    }

    // 恢复保存的插件状态（失败则保留默认状态）。
    if (info.state.isNotEmpty())
    {
        // 状态恢复是**第三方同步调用，宿主没法设超时**（详见 AppSettings.h）。
        // 因此走"标记 + 跳过名单"：上次在它身上卡死过就跳过；用户选安全模式也跳过。
        const juce::String state_token = MakePluginStateRestoreToken (info.name, info.uid);
        const bool safe_mode = _skip_all_plugin_state;
        const bool skip_state = ShouldSkipPluginStateRestore (safe_mode, state_token);
        if (skip_state)
        {
            AppLog::Log ("plugin state restore SKIPPED ("
                         + juce::String (safe_mode ? "safe mode" : "known hang")
                         + "): " + info.name);
            // 同一个插件可能被**多个节点**引用（多乐器轨/多个 FX 节点），
            // 不去重的话用户会在提示框里看到一模一样的第 3 行。
            const auto skip_warning =
                juce::String (u8"插件「") + info.name + juce::String (u8"」本次未恢复状态（")
                + (safe_mode ? juce::String (u8"安全模式")
                             : juce::String (u8"上次恢复时卡死过"))
                + juce::String (u8"）：插件照常加载、照常出声，但音色是默认值。"
                                u8"要重新带入原来的音色：在节点图里右键该插件 →「重新载入插件音色」。");
            if (! _load_warnings.contains (skip_warning))
                _load_warnings.add (skip_warning);
            ReportPluginLoadDetail (juce::String (u8"跳过插件音色：") + info.name);
        }
        else
        {
            const double state_t0 = juce::Time::getMillisecondCounterHiRes();
            AppLog::Log ("plugin state restore begin: " + info.name + " ("
                         + juce::String (info.state.length()) + " chars)");
            // ★ 卡死标记：**先落盘再进去**。进程若被强杀，这条标记会留在设置里，
            // 下次启动据此把它拉进跳过名单（否则工程永远打不开）。
            SetPendingPluginStateRestore (state_token);
            ReportPluginLoadDetail (juce::String (u8"恢复插件音色：") + info.name);
            juce::MemoryOutputStream state_stream;
            if (juce::Base64::convertFromBase64 (state_stream, info.state))
            {
                if (! RestorePluginStateSafely (instance.get(), state_stream.getData(),
                                                (size_t) state_stream.getDataSize()))
                {
                    AppLog::Log ("plugin state restore FAILED: " + info.name);
                }
            }
            // 正常返回：清掉标记。之后的崩溃与"状态恢复"无关。
            SetPendingPluginStateRestore (juce::String());
            AppLog::Log ("plugin state restore done in "
                         + juce::String (juce::Time::getMillisecondCounterHiRes() - state_t0, 1)
                         + " ms: " + info.name);
        }
    }

    return instance;
}

MixNodeID AudioEngine::FindOrCreateInstrumentNode (int track_id, NodeGraphModel& graph_model,
                                                   const juce::String& title)
{
    ignoreUnused (track_id);
    for (const auto& entry : graph_model.GetNodes())
    {
        if (entry.second.type == MixNodeType::kPluginInstrument)
            return entry.first;
    }

    const MixNodeID node_id = graph_model.AddNode (MixNodeType::kPluginInstrument, title);
    graph_model.SetNodePosition (node_id, 220, 140);

    // （用户复测："新建 vsti 节点还是直接连到输出"）：
    // 这里原来手写 `node(1) -> track_out(0)`，**跳过默认 Fader** —— 轨道音量/声像
    // 对这个乐器完全不生效，而且和 UI 那条路径是两套逻辑。现在共用同一个 helper。
    graph_model.InsertNodeIntoDefaultChain (node_id);
    return node_id;
}

int AudioEngine::FindTrackOfNode (MixNodeID node_id) const noexcept
{
    const auto tracks = _model.GetTracksTree();
    for (const auto& track : tracks)
    {
        const int track_id = (int) track.getProperty (kPropTrackId);
        const auto* graph = _model.GetTrackGraph (track_id);
        if (graph != nullptr && graph->GetNode (node_id) != nullptr)
            return track_id;
    }
    // pattern 内嵌套轨道也有插件节点（状态捕获需能定位归属）。
    for (const auto& track : tracks)
    {
        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;
        for (const auto& clip : clips)
        {
            if (! _model.IsPatternClip ((int) clip.getProperty (kPropClipId)))
                continue;
            const auto p_tracks = _model.GetPatternTracks ((int) clip.getProperty (kPropClipId));
            if (! p_tracks.isValid())
                continue;
            for (const auto& p_track : p_tracks)
            {
                const int p_track_id = (int) p_track.getProperty (kPropTrackId);
                const auto* p_graph = _model.GetTrackGraph (p_track_id);
                if (p_graph != nullptr && p_graph->GetNode (node_id) != nullptr)
                    return p_track_id;
            }
        }
    }
    return -1;
}

void AudioEngine::CapturePluginStatesToModel()
{
    // 先暂停设备回调：确保插件不在处理中（部分插件内部线程也会与
    // getStateInformation 并发，配合 SEH 防护避免插件导致宿主崩溃）。
    _device_manager.removeAudioCallback (this);

    int captured_count = 0;
    _mix_engine.ForEachPlugin ([&] (MixNodeID node_id, juce::AudioProcessor* plugin)
    {
        if (plugin == nullptr)
            return;

        const int track_id = FindTrackOfNode (node_id);
        if (track_id < 0)
            return;

        auto& graph = _model.GetOrCreateTrackGraph (track_id);
        const MixNodePluginInfo* info = graph.GetNodePlugin (node_id);
        if (info == nullptr)
            return;

        CaptureNodePluginState (node_id, track_id, graph, info->name, info->format,
                                info->identifier, info->uid);
        ++captured_count;
    });

    _device_manager.addAudioCallback (this);
    AppLog::Log ("plugin states captured: " + juce::String (captured_count));
}

void AudioEngine::ReloadAudioClipsFromModel (
    std::function<void (int done, int total, const juce::String& label)> on_progress)
{
    // 先数一遍"有文件路径的音频片段"，解码时才能报 done/total。
    // 只读树、不解码，开销可以忽略。
    // 失败清单在这里重置 —— 每次重新加载工程都是全新解码。
    _failed_audio_clip_ids.clear();
    int progress_total = 0;
    int progress_done = 0;
    {
        std::function<void (const juce::ValueTree&)> count_clips;
        count_clips = [&] (const juce::ValueTree& clips)
        {
            if (! clips.isValid())
                return;
            for (const auto& clip : clips)
            {
                if (clip.getProperty (kPropClipFilePath).toString().isNotEmpty())
                    ++progress_total;
                const auto pattern_data = clip.getChildWithName (juce::Identifier ("PatternData"));
                if (pattern_data.isValid())
                    for (const auto& p_track : pattern_data.getChildWithName (kNodeTracks))
                        count_clips (p_track.getChildWithName (kNodeClips));
            }
        };
        const auto tracks_for_count = _model.GetTracksTree();
        if (tracks_for_count.isValid())
            for (const auto& track : tracks_for_count)
                count_clips (track.getChildWithName (kNodeClips));
    }

    // 递归解码一条轨道的全部片段；pattern 片段还会递归其内部嵌套片段
    // （Bug #6：前只解码顶层片段，pattern 内部音频片段从未解码，
    // 保存后重新加载 pattern 全部静音）。
    std::function<void (const juce::ValueTree&)> decode_clips;
    decode_clips = [&] (const juce::ValueTree& clips)
    {
        if (! clips.isValid())
            return;
        for (const auto& clip : clips)
        {
            // 多 take —— 片段选中了 take（activeTake >= 0）时，加载/
            // 重解码用 take 的文件；老工程没有该属性 = 用片段本体，行为不变。
            juce::String file_path = clip.getProperty (kPropClipFilePath).toString();
            const int active_take = (int) clip.getProperty (kPropClipActiveTake, -1);
            if (active_take >= 0)
            {
                juce::StringArray takes;
                takes.addTokens (clip.getProperty (kPropClipTakePaths).toString(), "|", "");
                takes.removeEmptyStrings();
                if (active_take < takes.size())
                    file_path = takes.getReference (active_take);
            }
            if (file_path.isNotEmpty())
            {
                const int clip_id = (int) clip.getProperty (kPropClipId);
                const double length_seconds = LoadAudioClip (clip_id, file_path);
                if (length_seconds <= 0.0)
                {
                    _failed_audio_clip_ids.insert (clip_id);   // 时间线画感叹号
                    _load_warnings.add (juce::String (u8"音频片段「") + clip.getProperty (kPropClipFileName).toString()
                                        + juce::String (u8"」没能读取：") + _last_load_error);
                }
                else if (! (bool) clip.getProperty (kPropClipDrum, false))
                {
                    // 按实际时长修正片段长度（与导入流程一致）。
                    // 用片段起点所在段的速度（有速度标记时不能再用 0 拍那个）。
                    // （用户："音频鼓机片段重新导入就只有一开始那个起音了"）：
                    // 音频鼓机片段的长度是**格子循环的长度**（转鼓机时=4 小节），
                    // 不是源采样的长度。旧实现重新打开工程时拿源采样秒数覆盖片段
                    // 长度 -> 1 秒的鼓采样把 4 小节片段截成 2 拍，后面的格子全部
                    // 落到片段外，听起来只剩开头那一下。鼓机片段一律保留存盘长度。
                    const double clip_start_beat =
                        (double) clip.getProperty (kPropClipStartBeat, 0.0);
                    const double length_beats =
                        _model.BeatsForSecondsAtBeat (clip_start_beat, length_seconds);
                    _model.SetClipLengthBeats (clip_id, length_beats, false);
                }

                // 每解码完一个片段报一次进度（消息线程；调用方负责泵消息）。
                ++progress_done;
                if (on_progress)
                    on_progress (progress_done, progress_total,
                                 clip.getProperty (kPropClipFileName).toString());
            }

            // Pattern 片段：递归解码内部嵌套片段（pattern 内音频）。
            const auto pattern_data = clip.getChildWithName (juce::Identifier ("PatternData"));
            if (pattern_data.isValid())
            {
                const auto p_tracks = pattern_data.getChildWithName (kNodeTracks);
                for (const auto& p_track : p_tracks)
                    decode_clips (p_track.getChildWithName (kNodeClips));
            }
        }
    };

    const auto tracks = _model.GetTracksTree();
    if (! tracks.isValid())
        return;

    for (const auto& track : tracks)
        decode_clips (track.getChildWithName (kNodeClips));
}

void AudioEngine::ReloadPluginsFromModel (
    std::function<void (int done, int total, const juce::String& label)> on_progress)
{
    // 工程加载：旧引擎图整体清空（Bug #5/#9：旧节点 ID/广播标签/插件实例
    // 若残留，会与新工程冲突——"标签已被占用"与插件张冠李戴的根源）。
    _mix_engine.ResetAll();
    // 失效插件的"跳过"日志每个工程重新记录一次（防跨工程刷屏，也防漏报）。
    _invalid_plugin_nodes_logged.clear();
    // 新工程 = 重新给每个失效节点一次机会（插件可能已被装回来）。
    _plugin_retry_attempted.clear();

    const auto tracks = _model.GetTracksTree();
    if (! tracks.isValid())
        return;

    // 进度基数（每组轨道都会推进一次）。
    const int progress_total = juce::jmax (1, tracks.getNumChildren());
    int progress_done = 0;

    for (const auto& track : tracks)
    {
        const int track_id = (int) track.getProperty (kPropTrackId);
        const auto type = (TrackType) (int) track.getProperty (kPropTrackType);
        if (type == TrackType::kGroup)
            continue;

        // 报进度 + 记日志：大工程崩溃时，日志里最后一条就是"崩在哪个插件"。
        ++progress_done;
        if (on_progress)
            on_progress (progress_done, progress_total,
                         juce::String (u8"恢复轨道 ") + juce::String (track_id) + " / "
                             + juce::String (progress_total));
        AppLog::Log ("load: restoring track " + juce::String (track_id) + " ("
                     + juce::String (progress_done) + "/" + juce::String (progress_total) + ")");

        // 乐器轨兼容路径（**轨道级**插件属性；前的工程只有这里存插件）。
        // （用户报告 "midiin→vital→reverb→audioout" 重载后变成 "midiin→reverb→reverb→audioout"）：
        // 旧条件只看 `HasTrackPlugin()`，于是"节点图里明明有 Vital"的工程也会走这条兼容路径 ——
        // 而轨道级属性早被同轨 FX 节点的状态写脏（该轨的 August Reverb，见 CaptureNodePluginState），
        // 结果 `RestorePluginToTrack` 把**乐器节点**的插件信息覆盖成 Reverb，并且
        // `continue` 掉了本该负责恢复节点图的通用路径。表现就是两个 Reverb、乐器消失、
        // Vital 的音色状态被 Reverb 的状态顶掉（不可逆）。
        // 现在：**节点图里有插件配置时节点图优先**，兼容路径只服务真正的旧工程。
        const bool graph_owns_instrument_plugin = GraphHasConfiguredInstrumentNode (_model.GetTrackGraph (track_id));

        if (graph_owns_instrument_plugin && _model.HasTrackPlugin (track_id))
        {
            // 节点图权威 → 轨道级属性是残留（很可能记着同轨某个 FX）。清掉这台"地雷"，
            // 免得以后某次加载又拿它覆盖乐器节点。数据不会丢：下次保存会按乐器节点的
            // 实际插件重新写一份（见 CaptureNodePluginState）。
            AppLog::Log ("track " + juce::String (track_id)
                         + ": stale track-level plugin props cleared (\"" + _model.GetTrackPluginName (track_id)
                         + "\"); node-graph instrument plugin wins");
            _model.ClearTrackPlugin (track_id, false);
        }

        if (type == TrackType::kInstrument && _model.HasTrackPlugin (track_id) && ! graph_owns_instrument_plugin)
        {
            // 上次加载失败的无效插件不再自动重试（避免每次加载工程都报错）。
            if (! _model.IsTrackPluginValid (track_id))
            {
                _load_warnings.add (juce::String (u8"插件「") + _model.GetTrackPluginName (track_id)
                                    + juce::String (u8"」上次没能加载，本次已跳过。"
                                                    u8"可以在节点图里重新加载这个插件。"));
                // 节点图仍要同步（内置乐器占位）。
                SyncTrackToMixGraph (track_id);
                continue;
            }

            const auto error = RestorePluginToTrack (track_id);
            if (error.isNotEmpty())
            {
                _load_warnings.add (error);
                if (OnPluginLoadError)
                    OnPluginLoadError (track_id, error);
            }
            continue;
        }

        // 通用路径：按节点图模型同步整条轨道——节点级插件配置
        // （含 FX 节点、状态字符串、失效标记）由 SyncTrackToMixGraphRecursive
        // 预加载步骤恢复；缺文件时节点标记无效（UI 红色保留）。
        const auto sync_error = SyncTrackToMixGraph (track_id);
        if (sync_error.IsError())
        {
            _load_warnings.add ("Track " + juce::String (track_id) + " mix sync: "
                                + sync_error.message);
        }
    }

    // 组图：组不是轨道，独立同步（组内可有插件/路由）。
    for (const int group_id : _model.GetGroupIds())
    {
        const auto group_error = SyncTrackToMixGraph (group_id);
        if (group_error.IsError())
        {
            _load_warnings.add ("Group " + juce::String (group_id) + " mix sync: "
                                + group_error.message);
        }
    }

    // pattern 内嵌套轨道图（嵌套轨道 = 完整混音轨；pattern 轨道不参与）。
    SyncAllPatternTrackGraphs();

    // Bug 修复：纯 MIDI 工程加载后没有音频片段可解码，
    // RebuildPlaybackSnapshot 从未被调用——音符/自动化快照为空，播放静音。
    // 这里显式重建（快照构建在 UI 线程；与 valueTree 抑制期错开）。
    RebuildPlaybackSnapshot();
    RefreshAllTrackOutParams();
}

void AudioEngine::RefreshPlaybackStateAfterLoad()
{
    RebuildPlaybackSnapshot();
    RefreshAllTrackOutParams();
}

//==============================================================================
juce::AudioProcessor* AudioEngine::GetPlugin (int track_id) const noexcept
{
    const auto* graph = _model.GetTrackGraph (track_id);
    if (graph == nullptr)
        return nullptr;

    for (const auto& entry : graph->GetNodes())
    {
        if (entry.second.type == MixNodeType::kPluginInstrument)
            return _mix_engine.GetPluginProcessor (entry.first);
    }
    return nullptr;
}

void AudioEngine::TriggerTestNote (int track_id, int note_number, float velocity)
{
    juce::MidiBuffer midi;
    midi.addEvent (juce::MidiMessage::noteOn (1, note_number, velocity), 0);
    _mix_engine.QueueTrackMidi (track_id, midi);
    _active_test_notes[track_id] = note_number;
}

void AudioEngine::StopTestNote (int track_id)
{
    const auto it = _active_test_notes.find (track_id);
    if (it == _active_test_notes.end())
        return;

    juce::MidiBuffer midi;
    midi.addEvent (juce::MidiMessage::noteOff (1, it->second), 0);
    _mix_engine.QueueTrackMidi (track_id, midi);
    _active_test_notes.erase (it);
}

void AudioEngine::PreviewNoteOn (int track_id, int note_number, float velocity)
{
    juce::MidiBuffer midi;
    midi.addEvent (juce::MidiMessage::noteOn (1, note_number, velocity), 0);
    _mix_engine.QueueTrackMidi (track_id, midi);
    _preview_notes[track_id] = note_number;
}

void AudioEngine::PreviewNoteOff (int track_id, int note_number)
{
    const auto it = _preview_notes.find (track_id);
    if (it == _preview_notes.end() || it->second != note_number)
        return;

    juce::MidiBuffer midi;
    midi.addEvent (juce::MidiMessage::noteOff (1, note_number), 0);
    _mix_engine.QueueTrackMidi (track_id, midi);
    _preview_notes.erase (it);
}

// 把还按住的预览音全部收掉。
// 为什么必须逐个发 noteOff 而不是"清空 map"：map 只是"我记得按了哪个音"，
// 真正让声音停下的是音符关断消息；只清 map 会留下一辈子不停的音。
void AudioEngine::ReleaseAllPreviewNotes()
{
    for (const auto& entry : _preview_notes)
    {
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOff (1, entry.second), 0);
        _mix_engine.QueueTrackMidi (entry.first, midi);
    }
    _preview_notes.clear();
}

std::unique_ptr<juce::AudioProcessor> AudioEngine::DebugCreatePluginForProbe (
    const MixNodePluginInfo& info, juce::String& error)
{
    return CreatePluginInstanceFromInfo (info, error);
}

} // namespace august
