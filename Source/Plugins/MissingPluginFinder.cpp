#include "MissingPluginFinder.h"
#include "PluginLibrary.h"
#include "BuildFeatures.h"

#include <algorithm>
#include <set>

namespace august {

namespace {

const juce::Identifier kPropId { "id" };
const juce::Identifier kPropPluginName { "pluginName" };
const juce::Identifier kPropPluginFormat { "pluginFormatName" };
const juce::Identifier kPropPluginIdentifier { "pluginIdentifier" };
const juce::Identifier kPropPluginUid { "pluginUid" };
const juce::Identifier kPropPluginState { "pluginState" };
const juce::Identifier kPropPluginValid { "pluginValid" };
const juce::Identifier kNodeClips { "Clips" };

juce::String Normalise (const juce::String& s)
{
    return s.toLowerCase().removeCharacters (" -_.");
}

void CollectFromTrack (ProjectModel& model, const juce::ValueTree& track,
                       std::vector<MissingPluginRef>& out, std::set<juce::String>& seen)
{
    const int track_id = (int) track.getProperty (kPropId, 0);
    if (track_id <= 0)
        return;

    // ① 轨道级插件（第 9 轮前的旧工程；节点图权威时这里通常已被清掉）。
    if (track.hasProperty (kPropPluginName)
        && ! (bool) track.getProperty (kPropPluginValid, true))
    {
        MissingPluginRef ref;
        ref.track_id = track_id;
        ref.name = track.getProperty (kPropPluginName).toString();
        ref.format = track.getProperty (kPropPluginFormat).toString();
        ref.identifier = track.getProperty (kPropPluginIdentifier).toString();
        ref.state = track.getProperty (kPropPluginState, juce::String()).toString();
        ref.uid = (int) track.getProperty (kPropPluginUid, 0);
        const juce::String key = juce::String (track_id) + ":track:" + ref.name;
        if (seen.insert (key).second)
            out.push_back (ref);
    }

    // ② 节点图插件节点（当前工程的主要形态；含 FX 与乐器）。
    if (const auto* graph = model.GetTrackGraph (track_id))
    {
        for (const auto& entry : graph->GetNodes())
        {
            const auto& plugin = entry.second.plugin;
            if (! plugin.IsSet() || plugin.IsBuiltin() || plugin.valid)
                continue;
            MissingPluginRef ref;
            ref.track_id = track_id;
            ref.name = plugin.name;
            ref.format = plugin.format;
            ref.identifier = plugin.identifier;
            ref.state = plugin.state;
            ref.uid = plugin.uid;
            ref.node_based = true;
            ref.node_id = entry.first;
            const juce::String key = juce::String (track_id) + ":node:"
                                     + juce::String ((juce::int64) entry.first);
            if (seen.insert (key).second)
                out.push_back (ref);
        }
    }
}

std::vector<juce::File> CollectPluginFiles (const std::vector<juce::File>& dirs)
{
    std::vector<juce::File> files;
    std::set<juce::String> seen;
    auto add = [&] (const juce::File& f)
    {
        const juce::String path = f.getFullPathName().toLowerCase();
        if (seen.insert (path).second)
            files.push_back (f);
    };

    for (const auto& dir : dirs)
    {
        // 第 140 轮：VST3 包在 Windows 上是**目录**，但个别安装器会放单文件 .vst3 ——
        // 旧代码只找目录，单文件那种就永远"找不到"。这里两种都收。
        juce::Array<juce::File> bundles;
        dir.findChildFiles (bundles, juce::File::findFilesAndDirectories, true, "*.vst3");
        for (const auto& f : bundles)
        {
            // 排除包内部的同名二进制（Contents/x86_64-win/xxx.vst3）。
            if (f.getParentDirectory().getFileName().equalsIgnoreCase ("Contents")
                || f.getParentDirectory().getFileName().containsIgnoreCase ("win"))
                continue;
            add (f);
        }

#if AUGUST_VST2_ENABLED
        // VST2 / 旧格式：只收目录外层的 .dll，跳过 .vst3 包内部的二进制。
        // 第 177 轮：只在 VST2 构建里找 .dll（否则"寻找缺失插件"会列出永远装不进的候选）。
        juce::Array<juce::File> dlls;
        dir.findChildFiles (dlls, juce::File::findFiles, true, "*.dll");
        for (const auto& f : dlls)
            if (! f.getFullPathName().containsIgnoreCase (".vst3"))
                add (f);
#endif

        if (files.size() > 20000)
            break;
    }
    return files;
}

} // namespace

//==============================================================================
std::vector<MissingPluginRef> CollectMissingPlugins (ProjectModel& model)
{
    std::vector<MissingPluginRef> out;
    std::set<juce::String> seen;

    const auto tracks = model.GetTracksTree();
    if (! tracks.isValid())
        return out;

    for (const auto& track : tracks)
    {
        CollectFromTrack (model, track, out, seen);

        // pattern 片段里的嵌套乐器轨也各有自己的节点图与插件。
        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;
        for (const auto& clip : clips)
        {
            const int clip_id = (int) clip.getProperty (kPropId, 0);
            if (clip_id <= 0)
                continue;
            const auto nested = model.GetPatternTracks (clip_id);
            if (nested.isValid())
                for (const auto& ntrack : nested)
                    CollectFromTrack (model, ntrack, out, seen);
        }
    }
    return out;
}

//==============================================================================
std::vector<RelocatedPlugin> FindRelocations (
    const std::vector<MissingPluginRef>& missing,
    const std::function<bool (int done, int total, const juce::String& current)>& progress)
{
    return FindRelocationsIn (GetPluginSearchDirectories(), missing, progress);
}

std::vector<RelocatedPlugin> FindRelocationsIn (
    const std::vector<juce::File>& dirs,
    const std::vector<MissingPluginRef>& missing,
    const std::function<bool (int done, int total, const juce::String& current)>& progress)
{
    std::vector<RelocatedPlugin> found;
    if (missing.empty())
        return found;

    const auto files = CollectPluginFiles (dirs);
    const int total = (int) missing.size();

    for (int i = 0; i < total; ++i)
    {
        const auto& ref = missing[(size_t) i];
        if (progress && ! progress (i + 1, total, ref.name))
            break;

        juce::String base_name = juce::File (ref.identifier).getFileName();
        if (base_name.isEmpty())
            base_name = ref.name + ".vst3";

        // ① 精确文件名（插件被整体搬到另一个目录时最可靠）。
        std::vector<juce::File> exact;
        for (const auto& f : files)
            if (f.getFileName().equalsIgnoreCase (base_name))
                exact.push_back (f);

        bool by_name = false;
        std::vector<juce::File> matches = exact;
        if (matches.empty())
        {
            // ② 退一步按插件名猜（重装/换版本号时包名可能变了）。
            const juce::String needle = Normalise (ref.name);
            if (needle.length() >= 3)
                for (const auto& f : files)
                    if (Normalise (f.getFileNameWithoutExtension()).contains (needle))
                        matches.push_back (f);
            by_name = true;
        }

        // 多个候选绝不替用户选 —— 选错插件比不修更糟（第 9 轮 Vital→Bouncer）。
        if (matches.size() != 1)
            continue;

        RelocatedPlugin item;
        item.ref = ref;
        item.new_identifier = matches.front().getFullPathName();
        item.matched_by_name = by_name;

        // 第 140 轮：路径没变也要给候选 —— 文件就在原处却加载失败，
        // 最常见的原因是插件升级后内部 UID 变了。旧代码在这里 continue，
        // 于是"插件明明在那里"却永远对不上。回写后由引擎在同一文件内按名字重对。
        if (item.new_identifier.equalsIgnoreCase (ref.identifier))
        {
            if (! matches.front().exists())
                continue;
            item.same_path = true;
            item.matched_by_name = false;
        }
        found.push_back (item);
    }
    return found;
}

//==============================================================================
ManualMatchCheck CheckManualPluginCandidate (const juce::PluginDescription& desc,
                                             const MissingPluginRef& ref)
{
    ManualMatchCheck out;
    out.uid_matches = (ref.uid != 0 && desc.uniqueId != 0 && desc.uniqueId == ref.uid);

    const auto wanted = ref.name.trim();
    const auto found_name = desc.name.trim();
    out.name_matches = wanted.isEmpty()
                       || found_name.equalsIgnoreCase (wanted)
                       || found_name.containsIgnoreCase (wanted)
                       || wanted.containsIgnoreCase (found_name);

    if (out.uid_matches)
    {
        out.message = juce::String (u8"UID 与工程记录一致，可以直接使用。");
        return out;
    }

    out.requires_confirmation = true;
    if (out.name_matches)
        out.message = juce::String (u8"名字对得上，但 UID 与工程记录不同"
                                    u8"（常见于换了版本/发行版）。\n"
                                    u8"继续会按这个新插件重建，原来的参数状态可能丢失。");
    else
        out.message = juce::String (u8"UID 和名字都和工程记录不同，很可能不是同一个插件。\n"
                                    u8"继续会按这个新插件重建，原来的参数状态会丢失。");
    return out;
}

//==============================================================================
int ApplyRelocations (ProjectModel& model, const std::vector<RelocatedPlugin>& found)
{
    int applied = 0;
    for (const auto& item : found)
    {
        const auto& ref = item.ref;
        if (ref.node_based)
        {
            auto& graph = model.GetOrCreateTrackGraph (ref.track_id);
            const auto* current = graph.GetNodePlugin (ref.node_id);
            if (current == nullptr)
                continue;
            auto info = *current;      // 复制：状态/UID/名字一个都不能丢
            info.identifier = item.new_identifier;
            info.valid = true;
            // 第 137 轮：手动匹配到"不同 UID"的文件时，按用户的决定改写 UID；
            // 旧状态是给另一个插件写的，留着反而可能让新插件崩，直接清掉。
            if (item.new_uid != 0)
                info.uid = item.new_uid;
            if (item.clear_state)
                info.state.clear();
            graph.SetNodePlugin (ref.node_id, info);
            ++applied;
        }
        else
        {
            model.SetTrackPlugin (ref.track_id, ref.name, ref.format,
                                  item.new_identifier,
                                  item.new_uid != 0 ? item.new_uid : ref.uid,
                                  item.clear_state ? juce::String() : ref.state,
                                  false);
            ++applied;
        }
    }
    if (applied > 0)
        model.MarkDirtyAfterExternalEdit();
    return applied;
}

} // namespace august
