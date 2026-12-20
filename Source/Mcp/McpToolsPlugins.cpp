#include "McpTools.h"

//==============================================================================
// 第 66 轮（用户："现在 AI 知道电脑上有什么插件吗"）：
// **插件感知工具**。之前 AI 只能看到"当前工程里已经加载的插件节点"
// （`mix_get_graph`），完全不知道这台电脑装了什么 —— 也就无法回答
// "有没有混响 / 换个合成器"这类问题，更没法自己加插件。
//
// 本文件加两个工具：
//   · plugin_list_installed  —— 读插件库缓存（第 58 轮的扫描结果），按关键词/类别过滤；
//   · plugin_add_to_track    —— 按 path 或 name 把插件加载到某轨：
//                                乐器 → 替换该轨乐器；
//                                效果 → 新建 FX 节点，并（默认）自动插到推子/输出之前。
//
// ★ 为什么不在这里顺手扫一遍插件库：扫描要**真的把每个插件加载起来**读元数据，
//   几百个插件几十秒、还可能被第三方插件带崩。插件库的扫描在后台线程/界面里做
//   （文件管理器 → 插件库 → 重新扫描），这里只读缓存。
//==============================================================================

#include "McpSession.h"

#include "AppLog.h"
#include "Audio/AudioEngine.h"
#include "Mix/MixModels.h"
#include "Mix/NodeGraphModel.h"
#include "Model/ProjectModel.h"
#include "Plugins/PluginLibrary.h"

#include <algorithm>

namespace august::mcp
{

namespace
{

//==============================================================================
// JSON Schema 小助手（与 McpToolsRead.cpp 同款；那边在匿名命名空间里，不跨文件）。
//==============================================================================
juce::var Schema (juce::var properties)
{
    auto s = Obj();
    Set (s, "type", "object");
    Set (s, "properties", (properties.isObject() && ! properties.isArray()) ? properties : Obj());
    Set (s, "additionalProperties", true);
    return s;
}

juce::var Prop (const juce::String& type, const juce::String& description)
{
    auto p = Obj();
    Set (p, "type", type);
    Set (p, "description", description);
    return p;
}

juce::var IntProp (const juce::String& description, int min_value, int max_value)
{
    auto p = Prop ("integer", description);
    Set (p, "minimum", min_value);
    Set (p, "maximum", max_value);
    return p;
}

juce::var WithRequired (juce::var schema, std::initializer_list<const char*> names)
{
    auto arr = Arr();
    for (const auto* name : names)
        Push (arr, name);
    Set (schema, "required", arr);
    return schema;
}

//==============================================================================
bool MatchesQuery (const PluginEntry& entry, const juce::String& query)
{
    if (query.isEmpty())
        return true;

    const auto q = query.toLowerCase();
    return entry.name.toLowerCase().contains (q)
           || entry.manufacturer.toLowerCase().contains (q)
           || entry.category.toLowerCase().contains (q)
           || entry.subgroup.toLowerCase().contains (q)
           || entry.path.toLowerCase().contains (q);
}

juce::var PluginRow (const PluginEntry& entry)
{
    auto row = Obj();
    Set (row, "name", entry.name);
    Set (row, "manufacturer", entry.manufacturer);
    Set (row, "category", entry.category);
    Set (row, "subgroup", entry.subgroup);
    Set (row, "instrument", entry.is_instrument);
    Set (row, "path", entry.path);
    return row;
}

bool EntryPathExists (const PluginEntry& entry)
{
    return juce::File (entry.path).exists();
}

// 缓存里的条目按名字排序（扫描顺序 = 目录顺序，对 AI 不友好）。
std::vector<PluginEntry> LoadSortedPluginCache (PluginScanResult& result_out)
{
    result_out = LoadPluginCache();
    auto entries = result_out.entries;
    std::sort (entries.begin(), entries.end(),
               [] (const PluginEntry& a, const PluginEntry& b)
               {
                   const int cmp = a.name.compareIgnoreCase (b.name);
                   return cmp != 0 ? cmp < 0 : a.path.compareIgnoreCase (b.path) < 0;
               });
    return entries;
}

juce::String TrackTypeLabel (int type)
{
    switch ((TrackType) type)
    {
        case TrackType::kAudio:      return juce::String (u8"音频轨");
        case TrackType::kInstrument: return juce::String (u8"乐器轨");
        case TrackType::kGroup:      return juce::String (u8"组轨");
        case TrackType::kPattern:    return juce::String (u8"Pattern 轨");
        case TrackType::kAutomation: return juce::String (u8"自动化轨");
        default:                     return juce::String (u8"未知类型");
    }
}

// 插件节点的公共校验：轨道/图/节点存在，且节点真的是插件节点。
MixNode& RequirePluginNode (ProjectModel& model, int track_id, int node_id, const char* what)
{
    if (track_id <= 0 || node_id <= 0)
        Fail ("invalid_argument",
              juce::String (u8"track_id / node_id 必须是正整数（") + juce::String (what)
                  + juce::String (u8"）。"));

    const auto track = model.GetTrack (track_id);
    if (! track.isValid())
        Fail ("track_not_found",
              juce::String (u8"轨道 ") + juce::String (track_id)
                  + juce::String (u8" 不存在。先用 project_list_tracks 查 id。"));

    if (model.GetTrackGraph (track_id) == nullptr)
        Fail ("graph_not_found",
              juce::String (u8"轨道 ") + juce::String (track_id) + juce::String (u8" 还没有节点图。"));

    auto& graph = model.GetOrCreateTrackGraph (track_id);
    auto* node = graph.GetNode ((MixNodeID) node_id);
    if (node == nullptr)
        Fail ("node_not_found",
              juce::String (u8"节点 ") + juce::String (node_id) + juce::String (u8" 不在轨道 ")
                  + juce::String (track_id) + juce::String (u8" 的图里；用 mix_get_graph 查。"));

    if (node->type != MixNodeType::kPluginFX && node->type != MixNodeType::kPluginInstrument)
        Fail ("not_a_plugin_node",
              juce::String (u8"节点 ") + juce::String (node_id) + juce::String (u8" 是内置节点（")
                  + MixNodeTypeName (node->type)
                  + juce::String (u8"），没有 VST 参数。用 mix_set_param 调内置参数。"));

    return *node;
}

juce::AudioProcessor* RequirePluginProcessor (McpSession& session, int node_id, MixNode& node)
{
    auto* engine = session.GetEngine();
    if (engine == nullptr)
        Fail ("no_audio_engine",
              juce::String (u8"当前会话没有音频引擎，读不到插件参数。"));

    auto* processor = engine->GetMixEngine().GetPluginProcessor ((MixNodeID) node_id);
    if (processor == nullptr)
        Fail ("plugin_not_loaded",
              juce::String (u8"节点 ") + juce::String (node_id)
                  + juce::String (u8" 没有已加载的插件实例（") + node.plugin.name
                  + juce::String (u8"）。先用 mix_get_graph 看 plugin.valid；"
                                  u8"加载失败的话重新 plugin_add_to_track。"));
    return processor;
}

// Fail() 是 [[noreturn]]（抛异常），没法"带候选一起返回"。
// 名字找不到时把候选列表拼进错误对象，AI 下一轮就不用再猜。
juce::var ErrorWithCandidates (const juce::String& code,
                               const juce::String& message,
                               juce::var candidates)
{
    auto out = Ok();
    Set (out, "ok", false);
    Set (out, "error", code);
    Set (out, "message", message);
    Set (out, "candidates", candidates);
    return out;
}

} // namespace

//==============================================================================
void RegisterPluginTools (McpToolRegistry& registry)
{
    //--------------------------------------------------------------------------
    // 只读：列出已安装插件（来自插件库缓存）。
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "query", Prop ("string",
                                   juce::String (u8"关键词（插件名 / 厂商 / 类别 / 路径，"
                                                   u8"不区分大小写）。可省略 = 全部。")));
        Set (props, "instrument_only", Prop ("boolean",
                                             juce::String (u8"只看乐器插件（默认 false）。")));
        Set (props, "limit", IntProp (juce::String (u8"最多返回多少条（默认 50，最大 200）。"),
                                      1, 200));

        registry.Add ({
            "plugin_list_installed",
            juce::String (u8"列出这台电脑上**已安装的 VST3 插件**（来自插件库的扫描缓存）。"
                            u8"用户问「有没有 xx 插件」「有什么混响/合成器」时先调这个。"
                            u8"返回 name / manufacturer / category / subgroup / instrument / path；"
                            u8"path 可以直接传给 plugin_add_to_track。"
                            u8"注意：只读缓存 —— 没扫描过会返回 no_plugin_cache，"
                            u8"需要用户在 文件管理器 → 插件库 点一次「重新扫描」。"),
            Schema (props),
            true, false,   // read_only, destructive（与其它只读工具同签名）
            [] (McpSession&, const juce::var& args) -> juce::var
            {
                PluginScanResult scan;
                const auto entries = LoadSortedPluginCache (scan);
                if (entries.empty())
                {
                    Fail ("no_plugin_cache",
                          juce::String (u8"插件库还没有扫描结果。请让用户打开 文件管理器 → 插件库，"
                                          u8"点一次「重新扫描」（会真的加载每个插件读元数据，约几十秒），"
                                          u8"之后 AI 就能看到完整列表。"));
                }

                // 缓存可能是旧的（插件卸载/移动）：**只把磁盘上真实存在的条目交给 AI**，
                // 否则 AI 会推荐一个加不进来的插件。
                std::vector<PluginEntry> available;
                available.reserve (entries.size());
                int stale = 0;
                for (const auto& entry : entries)
                {
                    if (EntryPathExists (entry))
                        available.push_back (entry);
                    else
                        ++stale;
                }

                if (available.empty())
                {
                    Fail ("plugin_cache_stale",
                          juce::String (u8"插件库缓存里有 ") + juce::String ((int) entries.size())
                              + juce::String (u8" 条记录，但对应的文件都不在了"
                                              u8"（可能换过安装目录/卸载过）。"
                                              u8"请让用户在 文件管理器 → 插件库 点一次「重新扫描」。"));
                }

                const auto query = GetString (args, "query").trim();
                const bool instrument_only = GetBool (args, "instrument_only", false);
                const int limit = juce::jlimit (1, 200, GetInt (args, "limit", 50));

                auto plugins = Arr();
                int matched = 0;
                int instruments = 0;
                int effects = 0;

                for (const auto& entry : available)
                {
                    if (instrument_only && ! entry.is_instrument)
                        continue;
                    if (! MatchesQuery (entry, query))
                        continue;

                    ++matched;
                    if (entry.is_instrument)
                        ++instruments;
                    else
                        ++effects;

                    if (plugins.size() < limit)
                        Push (plugins, PluginRow (entry));
                }

                if (matched == 0)
                {
                    auto out = Ok();
                    Set (out, "total", (int) available.size());
                    Set (out, "plugins", plugins);
                    Set (out, "hint", juce::String (u8"没有匹配「") + query
                                           + juce::String (u8"」的插件。可以去掉 query 看全部，"
                                                           u8"或用更短的关键词（如 reverb / synth）。"));
                    return out;
                }

                auto out = Ok();
                Set (out, "total", (int) available.size());
                Set (out, "cache_total", (int) entries.size());
                Set (out, "stale", stale);
                Set (out, "matched", matched);
                Set (out, "returned", (int) plugins.size());
                Set (out, "instruments", instruments);
                Set (out, "effects", effects);
                Set (out, "scanned_at", scan.scanned_at.toISO8601 (true));
                Set (out, "plugins", plugins);
                if (matched > limit)
                    Set (out, "note", juce::String (u8"只返回前 ") + juce::String (limit)
                                           + juce::String (u8" 条；用 query / limit 收窄。"));
                return out;
            }
        });
    }

    //--------------------------------------------------------------------------
    // 写入：把插件加载到轨道。
    //
    // ★ 刻意**不标 undoable**：节点图的新增节点/连线不走 UndoManager（界面上
    //   加节点同样不可撤销），若套一个 undo 事务再告诉用户"可以 Ctrl+Z"就是撒谎。
    //   失败时本工具自己回滚（删掉刚建的节点）。
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"目标轨道 id（先 project_list_tracks 查）。"),
                                         1, 1000000));
        Set (props, "path", Prop ("string",
                                  juce::String (u8"插件文件路径（plugin_list_installed 返回的 path）。"
                                                  u8"与 name 二选一，优先 path。")));
        Set (props, "name", Prop ("string",
                                  juce::String (u8"插件名（与 path 二选一）；同名多个会返回"
                                                  u8" ambiguous_plugin 和候选列表。")));
        Set (props, "connect", Prop ("boolean",
                                     juce::String (u8"效果器是否自动串到推子/输出之前（默认 true）。"
                                                     u8"乐器插件忽略此参数。")));

        McpTool tool;
        tool.name = "plugin_add_to_track";
        tool.description =
            juce::String (u8"把已安装的插件加载到某条轨道的节点图。"
                            u8"乐器插件（is_instrument=true）会**替换该轨的乐器**（轨道必须是乐器轨）；"
                            u8"效果器会新建一个 FX 节点，默认自动插到「推子/输出」之前，立刻可听。"
                            u8"path 与 name 二选一（优先 path）；不确定名字时先 plugin_list_installed。"
                            u8"节点图改动**不是** undo 步骤（和界面手动加节点一致），"
                            u8"返回里会带 undoable:false。");
        tool.input_schema = WithRequired (Schema (props), { "track_id" });
        tool.read_only = false;
        tool.destructive = false;
        tool.undoable = false;
        tool.run = [] (McpSession& session, const juce::var& args) -> juce::var
        {
            auto& model = session.GetModel();
            auto* engine = session.GetEngine();

            const int track_id = GetInt (args, "track_id", 0);
            const auto track = model.GetTrack (track_id);
            if (! track.isValid())
                Fail ("track_not_found",
                      juce::String (u8"轨道 ") + juce::String (track_id)
                          + juce::String (u8" 不存在。先用 project_list_tracks 查 id。"));

            const int track_type = (int) track.getProperty (juce::Identifier ("type"), 0);
            if (track_type == (int) TrackType::kPattern
                || track_type == (int) TrackType::kAutomation)
                Fail ("no_node_graph",
                      juce::String (u8"这条轨是") + TrackTypeLabel (track_type)
                          + juce::String (u8"，没有可加载插件的节点图。"
                                          u8"请用音频轨 / 乐器轨 / 组轨。"));

            juce::String requested_path = GetString (args, "path").trim();
            juce::String requested_name = GetString (args, "name").trim();
            if (requested_path.isEmpty() && requested_name.isEmpty())
                Fail ("invalid_argument",
                      juce::String (u8"path 和 name 至少要给一个（建议先用 plugin_list_installed）。"));

            juce::File plugin_file;
            juce::String plugin_name = requested_name;
            bool is_instrument = false;
            bool instrument_known = false;

            if (requested_path.isNotEmpty())
            {
                plugin_file = juce::File (requested_path);
                if (! plugin_file.exists())
                    Fail ("plugin_not_found",
                          juce::String (u8"插件路径不存在：") + requested_path
                              + juce::String (u8"。路径请用 plugin_list_installed 返回的原值。"));
                if (plugin_name.isEmpty())
                    plugin_name = plugin_file.getFileNameWithoutExtension();
                // 乐器/效果判定要问引擎（会读元数据）；headless 无引擎时留到下面报错。
                if (engine != nullptr)
                {
                    is_instrument = engine->IsPluginFileInstrument (plugin_file);
                    instrument_known = true;
                }
            }
            else
            {
                // 按名字在缓存里找：先精确、再包含。
                PluginScanResult scan;
                const auto entries = LoadSortedPluginCache (scan);
                if (entries.empty())
                    Fail ("no_plugin_cache",
                          juce::String (u8"插件库还没有扫描结果，无法按名字查。"
                                          u8"请让用户先在 文件管理器 → 插件库 扫描一次，"
                                          u8"或直接给 path。"));

                std::vector<const PluginEntry*> exact;
                std::vector<const PluginEntry*> partial;
                bool any_existing = false;
                for (const auto& entry : entries)
                {
                    if (! EntryPathExists (entry))
                        continue;
                    any_existing = true;
                    if (entry.name.equalsIgnoreCase (requested_name))
                        exact.push_back (&entry);
                    else if (entry.name.containsIgnoreCase (requested_name))
                        partial.push_back (&entry);
                }

                if (! any_existing)
                    Fail ("plugin_cache_stale",
                          juce::String (u8"插件库缓存里的文件都不在了（缓存过期）。"
                                          u8"请让用户在 文件管理器 → 插件库 重新扫描，"
                                          u8"或直接给 path。"));

                const auto& candidates = exact.empty() ? partial : exact;

                if (candidates.empty())
                    Fail ("plugin_not_found",
                          juce::String (u8"插件库里没有叫「") + requested_name
                              + juce::String (u8"」的插件。先用 plugin_list_installed 看可用名字。"));

                if (candidates.size() > 1)
                {
                    // 同名多个（同一插件不同版本 / 包内多个类型）：把候选列给 AI，让它选。
                    auto list = Arr();
                    for (size_t i = 0; i < candidates.size() && i < 8; ++i)
                    {
                        auto row = Obj();
                        Set (row, "name", candidates[i]->name);
                        Set (row, "path", candidates[i]->path);
                        Set (row, "instrument", candidates[i]->is_instrument);
                        Push (list, row);
                    }
                    auto out = Obj();
                    Set (out, "ok", false);
                    Set (out, "error", "ambiguous_plugin");
                    Set (out, "message",
                         juce::String (u8"有 ") + juce::String ((int) candidates.size())
                             + juce::String (u8" 个同名插件，请改用 path（见 candidates）。"));
                    Set (out, "candidates", list);
                    return out;
                }

                plugin_file = juce::File (candidates.front()->path);
                plugin_name = candidates.front()->name;
                is_instrument = candidates.front()->is_instrument;
                instrument_known = true;
            }

            if (! plugin_file.exists())
                Fail ("plugin_not_found",
                      juce::String (u8"插件文件不存在：") + plugin_file.getFullPathName());

            // 先做"用错轨道类型"的判断（缓存里已知乐器时不需要引擎），
            // 再报"没有音频引擎" —— 否则 headless 里所有参数错误都会被这一个错误盖住。
            if (instrument_known && is_instrument && track_type != (int) TrackType::kInstrument)
                Fail ("wrong_track_type",
                      juce::String (u8"「") + plugin_name
                          + juce::String (u8"」是乐器插件，只能加载到乐器轨；当前是")
                          + TrackTypeLabel (track_type)
                          + juce::String (u8"。要新建一条乐器轨请用 project_add_track。"));

            if (engine == nullptr)
                Fail ("no_audio_engine",
                      juce::String (u8"当前会话没有音频引擎（headless --mcp 模式）。"
                                      u8"插件列表可以查，但加载插件要在界面运行中的会话里做。"));

            if (! instrument_known)
            {
                is_instrument = engine->IsPluginFileInstrument (plugin_file);
                if (is_instrument && track_type != (int) TrackType::kInstrument)
                    Fail ("wrong_track_type",
                          juce::String (u8"「") + plugin_name
                              + juce::String (u8"」是乐器插件，只能加载到乐器轨；当前是")
                              + TrackTypeLabel (track_type)
                              + juce::String (u8"。要新建一条乐器轨请用 project_add_track。"));
            }

            //------------------------------------------------------------------
            // 乐器：走"替换该轨乐器"的成熟路径（LoadPluginToTrack 内部会同步图 + 恢复状态）。
            //------------------------------------------------------------------
            if (is_instrument)
            {
                if (track_type != (int) TrackType::kInstrument)
                    Fail ("wrong_track_type",
                          juce::String (u8"「") + plugin_name
                              + juce::String (u8"」是乐器插件，只能加载到乐器轨；当前是")
                              + TrackTypeLabel (track_type)
                              + juce::String (u8"。要新建一条乐器轨请用 project_add_track。"));

                const auto error = engine->LoadPluginToTrack (track_id, plugin_file);
                if (error.isNotEmpty())
                    Fail ("plugin_load_failed", error);

                // 把乐器节点 id 找出来给 AI（下一步调 plugin_get_params 要用）。
                int instrument_node_id = 0;
                if (const auto* graph = model.GetTrackGraph (track_id))
                {
                    for (const auto& item : graph->GetNodes())
                    {
                        const auto& candidate = item.second;
                        if (candidate.type == MixNodeType::kPluginInstrument
                            && candidate.plugin.IsSet()
                            && (candidate.plugin.name.equalsIgnoreCase (plugin_name)
                                || candidate.plugin.identifier.containsIgnoreCase (
                                       plugin_file.getFileNameWithoutExtension())))
                        {
                            instrument_node_id = (int) item.first;
                            break;
                        }
                    }
                }

                auto out = Ok();
                Set (out, "track_id", track_id);
                if (instrument_node_id > 0)
                    Set (out, "node_id", instrument_node_id);
                Set (out, "plugin_name", plugin_name);
                Set (out, "path", plugin_file.getFullPathName());
                Set (out, "instrument", true);
                Set (out, "connected", true);
                Set (out, "mode", "replaced_track_instrument");
                Set (out, "undoable", false);
                Set (out, "hint", juce::String (u8"已替换该轨乐器。先调 plugin_get_presets 看它自带音色，"
                                                        u8"优先用 plugin_load_preset 选一个现成预设，"
                                                        u8"再按需 plugin_set_param 微调；也可以直接 note_add 写音符。")
                                        + (instrument_node_id > 0
                                               ? juce::String (u8"这个乐器的 node_id 是 ")
                                                     + juce::String (instrument_node_id) + juce::String (u8"。")
                                               : juce::String (u8"用 mix_get_graph 查乐器节点 id。")));
                AppLog::Log ("mcp: plugin_add_to_track (instrument) "
                             + plugin_name + " -> track " + juce::String (track_id));
                return out;
            }

            //------------------------------------------------------------------
            // 效果器：新建 FX 节点 → 加载 → 自动串到推子/输出之前。
            //------------------------------------------------------------------
            auto& graph = model.GetOrCreateTrackGraph (track_id);
            const MixNodeID node_id = graph.AddNode (MixNodeType::kPluginFX);
            if (node_id == kInvalidNodeID)
                Fail ("internal", juce::String (u8"新建 FX 节点失败（模型拒绝）。"));

            graph.SetNodePosition (node_id, 320, 160);

            // 第 78 轮：带上工具参数里的插件名 —— 一个 .vst3 包可能有几百个插件，
            // 只给路径会装成包里第一个（AI 说"加了 Sidechain Compressor"，实际不是）。
            const auto load_error = engine->LoadPluginToNode (track_id, node_id, plugin_file,
                                                              plugin_name);
            if (load_error.isNotEmpty())
            {
                // 回滚：别留一个加载失败的红节点。
                graph.RemoveNode (node_id);
                engine->SyncTrackToMixGraph (track_id);
                Fail ("plugin_load_failed", load_error);
            }

            bool connected = false;
            juce::String warning;
            if (GetBool (args, "connect", true))
            {
                MixNodeID target = graph.FindFaderNode();
                if (target == kInvalidNodeID)
                    target = graph.GetOutputNode();

                if (target == kInvalidNodeID)
                {
                    warning = juce::String (u8"图里没有推子/输出节点，FX 暂未接线。");
                }
                else
                {
                    // ★ 引脚下标不是恒定的：1 进 1 出的节点通常是 **输入 0 / 输出 1**，
                    //   不是"输入 0 / 输出 0"。必须按 kind 查真实引脚，否则会得到
                    //   「源必须是输出引脚」的接线失败（实测踩到）。
                    auto find_audio_pin = [&graph] (MixNodeID id, PinKind kind) -> int
                    {
                        const auto* pins = graph.GetPins (id);
                        if (pins == nullptr)
                            return -1;
                        for (const auto& pin : *pins)
                            if (pin.kind == kind && pin.data_type == PinDataType::kAudio)
                                return pin.id.pin_index;
                        return -1;
                    };

                    const int fx_in = find_audio_pin (node_id, PinKind::kInput);
                    const int fx_out = find_audio_pin (node_id, PinKind::kOutput);
                    const int target_in = find_audio_pin (target, PinKind::kInput);

                    if (fx_in < 0 || fx_out < 0 || target_in < 0)
                    {
                        warning = juce::String (u8"找不到可用的音频引脚（FX 输入/输出或目标输入），暂未接线。");
                    }
                    else
                    {
                        const MixPinID target_input { target, target_in };
                        MixPinID source;
                        bool found = false;
                        for (const auto& connection : graph.GetConnections())
                        {
                            if (connection.dest == target_input)
                            {
                                source = connection.source;
                                found = true;
                                break;
                            }
                        }

                        if (! found)
                        {
                            warning = juce::String (u8"目标节点没有上游连接（图可能是空的），"
                                                    u8"FX 暂未接线。");
                        }
                        else
                        {
                            graph.RemoveConnection (source, target_input);
                            const auto error1 = graph.AddConnection (source, MixPinID { node_id, fx_in });
                            const auto error2 = error1.IsError()
                                                    ? error1
                                                    : graph.AddConnection (MixPinID { node_id, fx_out },
                                                                           target_input);
                            if (error1.IsError() || error2.IsError())
                            {
                                // 接线失败：把原来的连接恢复，别让轨道断链。
                                graph.RemoveConnection (source, MixPinID { node_id, fx_in });
                                graph.RemoveConnection (MixPinID { node_id, fx_out }, target_input);
                                graph.AddConnection (source, target_input);
                                warning = juce::String (u8"自动接线失败：")
                                          + (error1.IsError() ? error1.message : error2.message);
                            }
                            else
                            {
                                connected = true;
                                engine->SyncTrackToMixGraph (track_id);
                                engine->RefreshPlaybackStateAfterLoad();
                            }
                        }
                    }
                }
            }

            auto out = Ok();
            Set (out, "track_id", track_id);
            Set (out, "node_id", (int) node_id);
            Set (out, "plugin_name", plugin_name);
            Set (out, "path", plugin_file.getFullPathName());
            Set (out, "instrument", false);
            Set (out, "connected", connected);
            Set (out, "mode", "fx_node");
            Set (out, "undoable", false);
            if (warning.isNotEmpty())
                Set (out, "warning", warning);
            Set (out, "hint",
                 connected
                     ? juce::String (u8"已插到推子/输出之前，立刻可听。先调 plugin_get_presets 看自带预设，"
                                     u8"优先用 plugin_load_preset 选一个，再按需 plugin_set_param 微调。")
                     : juce::String (u8"节点已加载但没接线：让用户在节点图里把上游连到它、"
                                       u8"再连到推子；或用 plugin_add_to_track 的 connect=true 重试。"));

            AppLog::Log ("mcp: plugin_add_to_track (fx) " + plugin_name + " -> node "
                         + juce::String (node_id) + " on track " + juce::String (track_id)
                         + (connected ? " (connected)" : " (not connected)"));
            return out;
        };

        registry.Add (std::move (tool));
    }

    //--------------------------------------------------------------------------
    // 只读：列出某个插件节点的**真实 VST 参数**（不是内置节点参数表）。
    //
    // 用户要"换合成器 / 调混响"时，AI 需要先知道这个插件有哪些参数、当前值是什么。
    // `mix_get_graph` 只回内置节点参数（插件节点的 params 是空的），所以必须单开一个。
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"轨道 id。"), 1, 1000000));
        Set (props, "node_id", IntProp (juce::String (u8"插件节点 id（mix_get_graph / "
                                                         u8"plugin_add_to_track 返回）。"),
                                        1, 1000000));
        Set (props, "query", Prop ("string",
                                   juce::String (u8"按参数名过滤（不区分大小写）。"
                                                   u8"大插件（如 Vital）有上千个参数，"
                                                   u8"先 query 再 set。")));
        Set (props, "limit", IntProp (juce::String (u8"最多返回多少条（默认 64，最大 512）。"),
                                      1, 512));

        registry.Add ({
            "plugin_get_params",
            juce::String (u8"列出一个**已加载插件节点**的参数：index / name / value01（归一化 0..1）"
                            u8"/ text（插件显示值）/ default01 / label，以及可用的物理量程。"
                            u8"AI 要调插件（滤波器、混响时间、振荡器波形…）时先调这个，"
                            u8"再用 plugin_set_param 按 index 写。"
                            u8"内置节点请用 mix_get_graph / mix_set_param。"),
            WithRequired (Schema (props), { "track_id", "node_id" }),
            true, false,
            [] (McpSession& session, const juce::var& args) -> juce::var
            {
                auto& model = session.GetModel();
                const int track_id = GetInt (args, "track_id", 0);
                const int node_id = GetInt (args, "node_id", 0);
                auto& node = RequirePluginNode (model, track_id, node_id, "plugin_get_params");
                auto* processor = RequirePluginProcessor (session, node_id, node);

                const auto& parameters = processor->getParameters();
                const auto query = GetString (args, "query").trim();
                const int limit = juce::jlimit (1, 512, GetInt (args, "limit", 64));

                auto rows = Arr();
                int matched = 0;

                for (int i = 0; i < parameters.size(); ++i)
                {
                    auto* parameter = parameters[i];
                    if (parameter == nullptr)
                        continue;

                    const auto name = parameter->getName (128);
                    const auto label = parameter->getLabel();
                    if (query.isNotEmpty()
                        && ! name.containsIgnoreCase (query)
                        && ! label.containsIgnoreCase (query))
                        continue;

                    ++matched;
                    if (rows.size() >= limit)
                        continue;

                    const float value01 = juce::jlimit (0.0f, 1.0f, parameter->getValue());
                    auto row = Obj();
                    Set (row, "index", i);
                    Set (row, "name", name);
                    Set (row, "value01", Num (value01));
                    Set (row, "default01", Num (parameter->getDefaultValue()));
                    Set (row, "text", parameter->getText (value01, 64));
                    if (label.isNotEmpty())
                        Set (row, "label", label);

                    if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (parameter))
                    {
                        const auto range = ranged->getNormalisableRange();
                        Set (row, "min", Num (range.start));
                        Set (row, "max", Num (range.end));
                        Set (row, "value", Num (range.convertFrom0to1 (value01)));
                        if (range.interval > 0.0f)
                            Set (row, "step", Num (range.interval));
                    }
                    Push (rows, row);
                }

                auto out = Ok();
                Set (out, "track_id", track_id);
                Set (out, "node_id", node_id);
                Set (out, "plugin_name", node.plugin.name);
                Set (out, "plugin_format", node.plugin.format);
                Set (out, "total", (int) parameters.size());
                Set (out, "matched", matched);
                Set (out, "returned", (int) rows.size());
                Set (out, "params", rows);
                if (matched > limit)
                    Set (out, "note", juce::String (u8"只返回前 ") + juce::String (limit)
                                           + juce::String (u8" 个匹配参数；用 query 精确定位。"));
                if (parameters.isEmpty())
                    Set (out, "hint", juce::String (u8"这个插件没有暴露可调参数"
                                                    u8"（内置乐器就是这种）。"));
                return out;
            }
        });
    }

    //--------------------------------------------------------------------------
    // 写入：调插件参数（归一化 0..1，与旋钮绑定 / 自动化同一量纲）。
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"轨道 id。"), 1, 1000000));
        Set (props, "node_id", IntProp (juce::String (u8"插件节点 id。"), 1, 1000000));
        Set (props, "param_index", IntProp (juce::String (u8"参数下标（plugin_get_params 的 index）。"
                                                            u8"和 param_name 二选一。"),
                                            0, 100000));
        Set (props, "param_name", Prop ("string",
                                        juce::String (u8"参数名（不区分大小写的子串匹配，"
                                                        u8"例如 cutoff / mix / release）。"
                                                        u8"给了 index 就忽略名字。")));
        auto value01 = Prop ("number", juce::String (u8"归一化值 0..1（0=最小，1=最大；"
                                                       u8"物理值见 plugin_get_params 的 min/max）。"
                                                       u8"和 value 二选一。"));
        Set (value01, "minimum", 0.0);
        Set (value01, "maximum", 1.0);
        Set (props, "value01", value01);
        Set (props, "value", Prop ("number",
                                   juce::String (u8"物理值（Hz / dB / ms…，量程见 plugin_get_params"
                                                   u8" 的 min/max）。给了它就不看 value01。")));

        McpTool tool;
        tool.name = "plugin_set_param";
        tool.description =
            juce::String (u8"设置插件参数：可以按 index 或按参数名定位，值可以给归一化 value01 "
                            u8"或物理值 value。先用 plugin_get_params 找 index / 量程。"
                            u8"内部用 setValueNotifyingHost，插件界面会同步。"
                            u8"参数改动**不进入 undo 历史**（和用户在插件界面里拧一样），返回 undoable:false。");
        tool.input_schema = WithRequired (Schema (props), { "track_id", "node_id" });
        tool.read_only = false;
        tool.destructive = false;
        tool.undoable = false;
        tool.run = [] (McpSession& session, const juce::var& args) -> juce::var
        {
            auto& model = session.GetModel();
            const int track_id = GetInt (args, "track_id", 0);
            const int node_id = GetInt (args, "node_id", 0);
            auto& node = RequirePluginNode (model, track_id, node_id, "plugin_set_param");
            auto* processor = RequirePluginProcessor (session, node_id, node);
            auto& parameters = processor->getParameters();

            // 定位参数：index 优先，其次按名字（AI 说"把 cutoff 调到 800"更自然）。
            int index = args.hasProperty ("param_index") ? GetInt (args, "param_index", -1) : -1;
            const auto wanted_name = GetString (args, "param_name").trim();
            if (index < 0 && wanted_name.isNotEmpty())
            {
                int found = 0;
                for (int i = 0; i < parameters.size(); ++i)
                    if (parameters[i] != nullptr
                        && parameters[i]->getName (128).containsIgnoreCase (wanted_name))
                    {
                        index = i;
                        ++found;
                        if (found == 1)
                            break;      // 取第一个匹配；下面把候选数报出来，让 AI 知道有歧义
                    }
                if (found == 0)
                {
                    auto names = Arr();
                    const int show = juce::jmin (24, parameters.size());
                    for (int i = 0; i < show; ++i)
                        if (parameters[i] != nullptr)
                            Push (names, parameters[i]->getName (64));
                    return ErrorWithCandidates (
                        "param_not_found",
                        juce::String (u8"没有名字含「") + wanted_name
                            + juce::String (u8"」的参数（共 ")
                            + juce::String (parameters.size()) + juce::String (u8" 个）。"),
                        names);
                }
            }

            if (index < 0)
                Fail ("invalid_argument",
                      juce::String (u8"要给 param_index 或 param_name 之一"
                                      u8"（用 plugin_get_params 查）。"));

            if (index >= parameters.size())
                Fail ("param_out_of_range",
                      juce::String (u8"插件 ") + node.plugin.name + juce::String (u8" 只有 ")
                          + juce::String (parameters.size()) + juce::String (u8" 个参数（收到 ")
                          + juce::String (index) + juce::String (u8"）。"));

            auto* parameter = parameters[index];
            if (parameter == nullptr)
                Fail ("param_out_of_range", juce::String (u8"该参数不存在。"));

            if (! args.hasProperty ("value01") && ! args.hasProperty ("value"))
                Fail ("invalid_argument",
                      juce::String (u8"要给 value01（0..1）或 value（物理值）之一。"));

            float value01 = juce::jlimit (0.0f, 1.0f,
                                          (float) GetDouble (args, "value01", 0.0));
            if (args.hasProperty ("value"))
            {
                // 物理值 → 归一化：用参数自己的量程换算，别让 AI 手算 0..1。
                if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (parameter))
                {
                    const auto range = ranged->getNormalisableRange();
                    value01 = juce::jlimit (0.0f, 1.0f,
                                            range.convertTo0to1 ((float) GetDouble (args, "value", 0.0)));
                }
                else
                {
                    Fail ("not_ranged_param",
                          juce::String (u8"这个参数没有数值量程，只能用 value01 写。"));
                }
            }
            parameter->setValueNotifyingHost (value01);

            // ★ 第 66 轮（用户："让 AI 参数持久化保存"）：插件参数只改在**运行中的实例**里，
            //   不写回模型的话，自动保存 / 崩溃恢复 / 关闭时都不会带上它（只有手动
            //   Ctrl+S 才会 CapturePluginStatesToModel）。这里立刻捕获一次，
            //   让 AI 调过的音色从这一秒起就是"工程的一部分"。
            bool persisted = false;
            if (auto* engine = session.GetEngine())
            {
                engine->CapturePluginStatesToModel();
                persisted = true;
            }

            auto out = Ok();
            Set (out, "track_id", track_id);
            Set (out, "node_id", node_id);
            Set (out, "plugin_name", node.plugin.name);
            Set (out, "param_index", index);
            Set (out, "name", parameter->getName (128));
            Set (out, "value01", Num (parameter->getValue()));
            Set (out, "text", parameter->getText (parameter->getValue(), 64));
            Set (out, "persisted", persisted);
            Set (out, "undoable", false);
            Set (out, "hint", juce::String (u8"已写入插件并立即同步进工程模型；"
                                            u8"自动保存/下次打开工程都会带上这个值。"
                                            u8"（参数改动本身不进 undo 历史。）"));
            return out;
        };

        AppLog::Log ("mcp: plugin tools registered (list / add / get_params / set_param / presets)");
        registry.Add (std::move (tool));
    }

    //--------------------------------------------------------------------------
    // 第 143 轮（用户："AI 要会改插件参数 / 尝试加载预设"）：
    //   · plugin_set_param 支持按**参数名**写 + 按**物理值**写（AI 更常说"Cutoff 设 800Hz"，
    //     而不是"第 37 个参数设成 0.63"）；
    //   · plugin_get_presets / plugin_load_preset —— 枚举并切换插件自带的预设。
    //     VST3 的预设有两套：插件内部的 program（UnitInfo/ProgramList，JUCE 映射为
    //     getNumPrograms / setCurrentProgram）和磁盘上的 .vstpreset 文件。
    //     后者是 VST3 SDK 的私有容器格式（要按 SDK 版本解析 chunk 头），宿主侧
    //     自己解析会写错；这里只做能可靠做到的那一套，并把"这个插件没有自带预设"
    //     如实报出来，而不是假装成功。
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"轨道 id。"), 1, 1000000));
        Set (props, "node_id", IntProp (juce::String (u8"插件节点 id。"), 1, 1000000));

        registry.Add ({
            "plugin_get_presets",
            juce::String (u8"【换音色优先用这个】列出第三方插件自带的预设（program）：index / name / 当前是否在用。"
                            u8"返回 total；total<=1 表示这个插件没有暴露预设（很多合成器把"
                            u8"音色放在自己的界面里），此时不要反复试，改用 plugin_set_param 调参数。"),
            WithRequired (Schema (props), { "track_id", "node_id" }),
            true, false,
            [] (McpSession& session, const juce::var& args) -> juce::var
            {
                auto& model = session.GetModel();
                const int track_id = GetInt (args, "track_id", 0);
                const int node_id = GetInt (args, "node_id", 0);
                auto& node = RequirePluginNode (model, track_id, node_id, "plugin_get_presets");
                auto* processor = RequirePluginProcessor (session, node_id, node);

                const int total = juce::jmax (0, processor->getNumPrograms());
                const int current = processor->getCurrentProgram() >= 0
                                        ? processor->getCurrentProgram() : 0;
                auto rows = Arr();
                for (int i = 0; i < total; ++i)
                {
                    auto row = Obj();
                    Set (row, "index", i);
                    Set (row, "name", processor->getProgramName (i));
                    if (i == current)
                        Set (row, "current", true);
                    Push (rows, row);
                }

                auto out = Ok();
                Set (out, "track_id", track_id);
                Set (out, "node_id", node_id);
                Set (out, "plugin_name", node.plugin.name);
                Set (out, "total", total);
                Set (out, "current_index", current);
                Set (out, "presets", rows);
                if (total <= 1)
                    Set (out, "hint",
                         juce::String (u8"这个插件没有暴露预设列表（或只有一个）。"
                                         u8"想换音色请用 plugin_get_params + plugin_set_param。"));
                else
                    Set (out, "hint", juce::String (u8"用 plugin_load_preset 按 index 切换；"
                                                    u8"切换后音色会立即写回工程模型。"));
                return out;
            }
        });
    }

    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"轨道 id。"), 1, 1000000));
        Set (props, "node_id", IntProp (juce::String (u8"插件节点 id。"), 1, 1000000));
        Set (props, "preset_index", IntProp (juce::String (u8"预设下标（plugin_get_presets 的 index）。"),
                                             0, 100000));
        Set (props, "preset_name", Prop ("string",
                                         juce::String (u8"按名字切换（不区分大小写，取第一个匹配）。"
                                                         u8"给了 index 就忽略名字。")));

        McpTool tool;
        tool.name = "plugin_load_preset";
        tool.description =
            juce::String (u8"切换插件自带的预设并立即把新音色写回工程模型"
                            u8"（自动保存 / 下次打开工程都会带上）。"
                            u8"先用 plugin_get_presets 拿 index 或名字。"
                            u8"预设切换不进 undo 历史。");
        tool.input_schema = WithRequired (Schema (props), { "track_id", "node_id" });
        tool.read_only = false;
        tool.destructive = false;
        tool.undoable = false;
        tool.run = [] (McpSession& session, const juce::var& args) -> juce::var
        {
            auto& model = session.GetModel();
            const int track_id = GetInt (args, "track_id", 0);
            const int node_id = GetInt (args, "node_id", 0);
            auto& node = RequirePluginNode (model, track_id, node_id, "plugin_load_preset");
            auto* processor = RequirePluginProcessor (session, node_id, node);

            const int total = juce::jmax (0, processor->getNumPrograms());
            if (total <= 0)
                Fail ("no_presets", juce::String (u8"插件 ") + node.plugin.name
                                        + juce::String (u8" 不提供预设。"));

            int index = -1;
            const auto wanted_name = GetString (args, "preset_name").trim();
            if (! args.hasProperty ("preset_index") && wanted_name.isEmpty())
                Fail ("invalid_argument",
                      juce::String (u8"要给 preset_index 或 preset_name 之一"
                                      u8"（用 plugin_get_presets 查）。"));

            if (args.hasProperty ("preset_index"))
            {
                index = GetInt (args, "preset_index", -1);
            }
            else
            {
                for (int i = 0; i < total; ++i)
                    if (processor->getProgramName (i).equalsIgnoreCase (wanted_name))
                    {
                        index = i;
                        break;
                    }
                if (index < 0)
                {
                    // 报错要带候选，否则 AI 只能瞎猜下一轮。
                    auto names = Arr();
                    const int show = juce::jmin (24, total);
                    for (int i = 0; i < show; ++i)
                        Push (names, processor->getProgramName (i));
                    auto out = ErrorWithCandidates (
                        "preset_not_found",
                        juce::String (u8"没有叫「") + wanted_name
                            + juce::String (u8"」的预设（共 ") + juce::String (total)
                            + juce::String (u8" 个）。"),
                        names);
                    if (total > show)
                        Set (out, "note", juce::String (u8"只列了前 ")
                                              + juce::String (show) + juce::String (u8" 个。"));
                    return out;
                }
            }

            if (index < 0 || index >= total)
                Fail ("preset_out_of_range",
                      juce::String (u8"预设下标越界：收到 ") + juce::String (index)
                          + juce::String (u8"，插件只有 ") + juce::String (total)
                          + juce::String (u8" 个。"));

            processor->setCurrentProgram (index);

            bool persisted = false;
            if (auto* engine = session.GetEngine())
            {
                engine->CapturePluginStatesToModel();
                persisted = true;
            }

            auto out = Ok();
            Set (out, "track_id", track_id);
            Set (out, "node_id", node_id);
            Set (out, "plugin_name", node.plugin.name);
            Set (out, "preset_index", index);
            Set (out, "preset_name", processor->getProgramName (index));
            Set (out, "persisted", persisted);
            Set (out, "undoable", false);
            return out;
        };
        registry.Add (std::move (tool));
    }

    //--------------------------------------------------------------------------
    // 第 155 轮（用户："让 AI 学会用内置插件"）：
    // **内置节点**也要能被 AI 加进来。之前只有 plugin_add_to_track（第三方 VST），
    // AI 想"加个混响 / 换个合成器"只能去翻插件库 —— 而 August 自带 EQ / 压缩 /
    // 混响 / 3x Osc / 采样器 / SF2，不依赖任何外部文件，最稳也最该先用。
    //
    // 语义与 plugin_add_to_track 对齐：
    //   · 乐器类（osc3 / sampler / sf2）= **替换该轨的乐器**（沿用原来的接线位置）；
    //   · 效果类 = 新建节点并（默认）串到"推子/输出"之前，立刻可听；
    //   · 返回值里带上该节点的**参数表**（index / name / 量程 / 默认值），
    //     下一步直接用 mix_set_param 调，不用再猜。
    //--------------------------------------------------------------------------
    {
        auto props = Obj();
        Set (props, "track_id", IntProp (juce::String (u8"目标轨道 id（project_list_tracks 查）。"),
                                         1, 1000000));
        Set (props, "type", Prop ("string",
                                  juce::String (u8"内置节点类型："
                                                  "osc3 / bitinvader / sampler / sf2（乐器）；"
                                                  "eq / compressor / reverb / pitch / "
                                                  "hold_ms / hold_beats / midi_transpose / "
                                                  "meter / probe（效果与工具）；"
                                                  "fader（推子，每图只能一个）。")));
        Set (props, "connect", Prop ("boolean",
                                     juce::String (u8"是否自动接线（默认 true）。"
                                                     u8"效果器串到推子之前；乐器替换原乐器并沿用接线。")));

        McpTool tool;
        tool.name = "mix_add_node";
        tool.description =
            juce::String (u8"在轨道节点图里新建一个 **August 内置** 节点（不需要任何插件文件）。"
                            u8"乐器（osc3 / bitinvader / sampler / sf2）会替换该轨现有乐器并把接线接到原位置；"
                            u8"效果器（eq / compressor / reverb / pitch / hold_ms / hold_beats / "
                            u8"midi_transpose / meter / probe）默认自动插到推子/输出之前。"
                            u8"返回 node_id 与参数表；改参数用 mix_set_param"
                            u8"（index 用参数表里的下标），核对连线用 mix_get_graph。"
                            u8"采样器 / SF2 还要选文件：用 mix_set_param 不行，"
                            u8"让用户在节点上右键选，或用 plugin 工具加载 VST 乐器。");
        // McpTool 的字段名是 input_schema / run（run 的第一个参数是会话）。
        tool.input_schema = WithRequired (Schema (props), { "track_id", "type" });
        tool.read_only = false;
        tool.undoable = false;   // 与 plugin_add_to_track 一致：自己管理，不独占事务
        tool.run = [] (McpSession& session, const juce::var& args) -> juce::var
        {
            auto& model = session.GetModel();

            const juce::String key = GetString (args, "type").trim().toLowerCase();
            struct Entry { const char* key; MixNodeType type; bool instrument; };
            static const Entry kEntries[] = {
                { "osc3",          MixNodeType::kOsc3,           true  },
                { "bitinvader",    MixNodeType::kBitInvader,     true  },
                { "bwave",         MixNodeType::kBitInvader,     true  },
                { "sampler",       MixNodeType::kSampler,        true  },
                { "sf2",           MixNodeType::kSf2,            true  },
                { "eq",            MixNodeType::kEq,             false },
                { "compressor",    MixNodeType::kCompressor,     false },
                { "comp",          MixNodeType::kCompressor,     false },
                { "reverb",        MixNodeType::kReverb,         false },
                { "limiter",       MixNodeType::kLimiter,        false },
                { "lim",           MixNodeType::kLimiter,        false },
                { "pitch",         MixNodeType::kPitch,          false },
                { "hold_ms",       MixNodeType::kHoldMs,         false },
                { "hold_beats",    MixNodeType::kHoldBeats,      false },
                { "midi_transpose",MixNodeType::kMidiTranspose,  false },
                { "transpose",     MixNodeType::kMidiTranspose,  false },
                { "meter",         MixNodeType::kMeter,          false },
                { "probe",         MixNodeType::kProbe,          false },
                { "fader",         MixNodeType::kFader,          false }
            };

            const Entry* entry = nullptr;
            for (const auto& candidate : kEntries)
                if (key == candidate.key)
                    entry = &candidate;
            if (entry == nullptr)
                Fail ("unknown_builtin_type",
                      juce::String (u8"没有叫「") + key
                          + juce::String (u8"」的内置节点。可用：osc3 / sampler / sf2 / "
                                          "eq / compressor / reverb / limiter / pitch / hold_ms / "
                                          "hold_beats / midi_transpose / meter / probe / fader。"));

            const int track_id = GetInt (args, "track_id", 0);
            const auto track = model.GetTrack (track_id);
            if (! track.isValid())
                Fail ("track_not_found",
                      juce::String (u8"没有 id=") + juce::String (track_id) + juce::String (u8" 的轨道。"));
            const int track_type = (int) track.getProperty (juce::Identifier ("type"), 0);
            if (entry->instrument && track_type != (int) TrackType::kInstrument)
                Fail ("wrong_track_type",
                      juce::String (u8"内置乐器只能放进乐器轨；这条轨道是")
                          + TrackTypeLabel (track_type)
                          + juce::String (u8"。要新建乐器轨请用 project_add_track。"));

            auto* engine = session.GetEngine();
            if (engine == nullptr)
                Fail ("no_audio_engine",
                      juce::String (u8"当前会话没有音频引擎（headless --mcp 模式）。"
                                      u8"内置节点的增删要在界面运行中的会话里做。"));

            // ★ 必须用 GetOrCreateTrackGraph（返回可写引用）：GetTrackGraph 返回的是
            //   const 指针，拿它去 AddNode/AddConnection 会编译不过。
            auto& graph = model.GetOrCreateTrackGraph (track_id);

            const bool connect = GetBool (args, "connect", true);

            // 1 进 1 出节点的引脚不是"输入 0 / 输出 0"，必须按 kind 查（踩过）。
            auto find_pin = [&graph] (MixNodeID id, PinKind kind, PinDataType data) -> int
            {
                const auto* pins = graph.GetPins (id);
                if (pins == nullptr)
                    return -1;
                for (const auto& pin : *pins)
                    if (pin.kind == kind && pin.data_type == data)
                        return pin.id.pin_index;
                return -1;
            };

            juce::String warning;
            bool connected = false;
            MixNodeID node_id = kInvalidNodeID;

            if (entry->instrument)
            {
                //------------------------------------------------------------------
                // 乐器：替换现有乐器，沿用它的位置与上下游接线。
                //------------------------------------------------------------------
                MixNodeID old_id = kInvalidNodeID;
                for (const auto& item : graph.GetNodes())
                {
                    const auto type = item.second.type;
                    if (type == MixNodeType::kSampler || type == MixNodeType::kOsc3
                        || type == MixNodeType::kBitInvader || type == MixNodeType::kSf2
                        || type == MixNodeType::kPluginInstrument)
                    {
                        old_id = item.first;
                        break;
                    }
                }

                double pos_x = 260.0, pos_y = 60.0;
                MixPinID upstream {}, downstream {};
                bool has_upstream = false, has_downstream = false;
                if (old_id != kInvalidNodeID)
                {
                    if (const auto* old_node = graph.GetNode (old_id))
                    {
                        pos_x = old_node->pos_x;
                        pos_y = old_node->pos_y;
                    }
                    for (const auto& conn : graph.GetConnections())
                    {
                        if (conn.dest.node_id == old_id && ! has_upstream)
                        {
                            upstream = conn.source;
                            has_upstream = true;
                        }
                        else if (conn.source.node_id == old_id && ! has_downstream)
                        {
                            downstream = conn.dest;
                            has_downstream = true;
                        }
                    }
                    graph.RemoveNode (old_id);   // 连线会一并清掉
                }

                node_id = graph.AddNode (entry->type);
                graph.SetNodePosition (node_id, pos_x, pos_y);
                // 第 156 轮：BitInvader 建出来就要有波形（空表虽然会兜底锯齿，
                // 但模型里没表 = 保存后仍没表， UI 上会一直显示"默认波形"）。
                if (entry->type == MixNodeType::kBitInvader)
                    graph.SetNodeWavetable (node_id, BitInvaderDefaultWave());

                if (connect)
                {
                    const int midi_in = find_pin (node_id, PinKind::kInput, PinDataType::kMidi);
                    const int audio_out = find_pin (node_id, PinKind::kOutput, PinDataType::kAudio);
                    const bool ok_a = has_upstream && midi_in >= 0
                                      && ! graph.AddConnection (upstream,
                                                                MixPinID { node_id, midi_in }).IsError();
                    const bool ok_b = has_downstream && audio_out >= 0
                                      && ! graph.AddConnection (MixPinID { node_id, audio_out },
                                                                downstream).IsError();
                    connected = ok_a && ok_b;
                    if (! connected)
                        warning = juce::String (u8"乐器已替换，但没接回原来的上下游"
                                                u8"（图可能没有 MIDI 输入 / 推子），"
                                                u8"请在节点图里手动连线。");
                }
            }
            else
            {
                //------------------------------------------------------------------
                // 效果：新建节点，串到「推子/输出」之前（与 plugin_add_to_track 同款）。
                //------------------------------------------------------------------
                node_id = graph.AddNode (entry->type);
                if (const auto* created = graph.GetNode (node_id))
                {
                    // 放到现有节点右侧，避免与别的节点完全重叠。
                    double max_x = 0.0;
                    for (const auto& item : graph.GetNodes())
                        max_x = juce::jmax (max_x, (double) item.second.pos_x);
                    graph.SetNodePosition (node_id, max_x, created->pos_y);
                }

                if (connect)
                {
                    MixNodeID target = graph.FindFaderNode();
                    if (target == kInvalidNodeID)
                        target = graph.GetOutputNode();

                    const int fx_in = find_pin (node_id, PinKind::kInput, PinDataType::kAudio);
                    const int fx_out = find_pin (node_id, PinKind::kOutput, PinDataType::kAudio);
                    const int target_in = target != kInvalidNodeID
                                              ? find_pin (target, PinKind::kInput, PinDataType::kAudio)
                                              : -1;

                    if (target == kInvalidNodeID || fx_in < 0 || fx_out < 0 || target_in < 0)
                    {
                        warning = juce::String (u8"节点已新建，但找不到可用的音频引脚/推子，暂未接线。");
                    }
                    else
                    {
                        const MixPinID target_input { target, target_in };
                        MixPinID source {};
                        bool found = false;
                        for (const auto& conn : graph.GetConnections())
                            if (conn.dest == target_input)
                            {
                                source = conn.source;
                                found = true;
                                break;
                            }

                        if (! found)
                        {
                            warning = juce::String (u8"目标节点没有上游连接（图可能是空的），暂未接线。");
                        }
                        else
                        {
                            graph.RemoveConnection (source, target_input);
                            const auto error1 = graph.AddConnection (source,
                                                                     MixPinID { node_id, fx_in });
                            const auto error2 = error1.IsError()
                                                    ? error1
                                                    : graph.AddConnection (MixPinID { node_id, fx_out },
                                                                           target_input);
                            if (error1.IsError() || error2.IsError())
                            {
                                graph.RemoveConnection (source, MixPinID { node_id, fx_in });
                                graph.RemoveConnection (MixPinID { node_id, fx_out }, target_input);
                                graph.AddConnection (source, target_input);   // 恢复原链路
                                warning = juce::String (u8"自动接线失败：")
                                          + (error1.IsError() ? error1.message : error2.message);
                            }
                            else
                            {
                                connected = true;
                            }
                        }
                    }
                }
            }

            engine->SyncTrackToMixGraph (track_id);
            engine->RefreshPlaybackStateAfterLoad();

            auto out = Ok();
            Set (out, "track_id", track_id);
            Set (out, "node_id", (int) node_id);
            Set (out, "type", key);
            Set (out, "instrument", entry->instrument);
            Set (out, "connected", connected);
            Set (out, "undoable", false);

            // 参数表：AI 下一步调参数要用 index，别让它猜。
            auto params = Arr();
            const auto defs = GetNodeParamDefs (entry->type);
            for (int i = 0; i < (int) defs.size(); ++i)
            {
                auto row = Obj();
                Set (row, "index", i);
                Set (row, "name", defs[(size_t) i].name);
                Set (row, "min", defs[(size_t) i].min_value);
                Set (row, "max", defs[(size_t) i].max_value);
                Set (row, "default", defs[(size_t) i].default_value);
                Set (row, "unit", defs[(size_t) i].unit);
                Push (params, row);
            }
            Set (out, "params", params);
            if (entry->type == MixNodeType::kBitInvader)
                Set (out, "hint",
                     juce::String (u8"Bit Invader 参数下标：0 周期（量化档数 4..1024）"
                                     " 1 插值 2 音量 3 声像 4 移调 5 微调，6..9 = ADSR，"
                                     "10 = 总增益。波表在乐器界面里用鼠标画（64 点）。"));
            else if (entry->type == MixNodeType::kOsc3)
                Set (out, "hint",
                     juce::String (u8"3x Osc 参数下标固定：0/3/6 = 三路波形"
                                     "（0 正弦 1 三角 2 锯齿 3 方波 4 噪声），"
                                     "1/4/7 = 音量，2/5/8 = 半音，9..12 = ADSR，13 = 总增益。"));
            else if (entry->type == MixNodeType::kSampler || entry->type == MixNodeType::kSf2)
                Set (out, "hint",
                     juce::String (u8"采样器 / SF2 还需要选文件（或音色库），"
                                     "这一步必须让用户在节点卡上右键选 —— 工具没法代选。"));
            if (warning.isNotEmpty())
                Set (out, "warning", warning);

            AppLog::Log ("mcp: mix_add_node " + key + " -> node " + juce::String (node_id)
                         + " on track " + juce::String (track_id)
                         + (connected ? " (connected)" : " (not connected)"));
            return out;
        };
        registry.Add (std::move (tool));
    }
}

} // namespace august::mcp
