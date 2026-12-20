#pragma once

#include <JuceHeader.h>

#include <functional>
#include <vector>

namespace august {

//==============================================================================
// 第 58 轮（用户要求："让用户可以扫描所有 VST3，并且在文件里可以按照类别列出
// 所有插件（即使不在一个目录）"）。
//
// 设计要点：
//   · **把"找插件"和"显示插件"分开** —— 本文件只做扫描/缓存/分类（纯逻辑，
//     headless 可测）；界面在 FileBrowserWindow 里。
//   · **多目录聚合**：插件可能散落在若干标准位置（Program Files / 用户目录 /
//     第三方安装器自己的目录），这里一次全扫，界面按类别列出 —— 用户不需要知道
//     它们在哪。
//   · **缓存**：读元数据要真的把插件加载起来（每个几十毫秒到几百毫秒），
//     几百个插件要几十秒。所以结果写 JSON 缓存，下次秒开、后台再刷新。
//   · 扫描**必须在后台线程**（界面线程只读缓存/收结果）。
//==============================================================================

struct PluginEntry
{
    juce::String name;               // 插件名（可能一个 .vst3 包里有多个）
    juce::String manufacturer;
    juce::String category;           // VST3 原始类别串，如 "Fx" / "Instrument" / "Fx|Reverb"
    juce::String group;              // 归并后的大类：乐器 / 效果（界面左侧一级）
    juce::String subgroup;           // 细分（如 Reverb / Synth / …）—— 来自 category 的 `|` 后半段
    juce::String path;               // .vst3 包路径
    bool is_instrument = false;
    bool is_vst3 = true;
    // 第 81 轮（用户："插件库插件大小显示都是 0 bytes"）：
    // Windows 上 `.vst3` 是**目录**，`File::getSize()` 对目录返回 0 —— 所以界面上
    // 每个插件都显示 "0 bytes"。这里在扫描/读缓存时把包内文件总大小算出来。
    juce::int64 bundle_bytes = 0;
};

// 扫描结果（含统计，界面用来显示"共 N 个 / 失败 M 个"）。
struct PluginScanResult
{
    std::vector<PluginEntry> entries;
    juce::StringArray scanned_dirs;
    int bundle_count = 0;
    int failed_count = 0;
    juce::Time scanned_at;

    bool IsEmpty() const noexcept { return entries.empty(); }
    int Size() const noexcept { return (int) entries.size(); }
};

// 按类别归并后的分组（界面左侧目录用）。
struct PluginCategory
{
    juce::String name;                        // 一级：全部 / 乐器 / 效果
    std::vector<const PluginEntry*> items;     // 该类别下的插件（指向 result.entries）
};

// 扫描进度回调：done/total + 当前正在读的插件名。返回 false 表示用户取消。
using PluginScanProgress = std::function<bool (int done, int total, const juce::String& current)>;

// --- 路径 ---------------------------------------------------------------------
// 所有"可能放着 VST3"的目录（标准位置 + 常见第三方位置 + 用户自定义）。
// 只返回**实际存在的目录**，去重。
std::vector<juce::File> GetPluginSearchDirectories();

// 把用户自定义目录加进设置（"即使不在一个目录"—— 用户可以自己加）。
std::vector<juce::File> GetUserPluginDirectories();
void SetUserPluginDirectories (const std::vector<juce::File>& dirs);

// --- 扫描 ---------------------------------------------------------------------
// 递归找出目录下所有 `.vst3` 包（Windows 上是目录，里面才是真正的二进制）。
std::vector<juce::File> FindVst3Bundles (const juce::File& dir);

// 同步扫描（**调用方负责放到后台线程**）。progress 可为 nullptr。
PluginScanResult ScanAllPlugins (const std::vector<juce::File>& dirs,
                                 const PluginScanProgress& progress);

// --- 缓存 ---------------------------------------------------------------------
juce::File GetPluginCacheFile();
// 第 66 轮：测试用缓存路径覆盖（默认空 = %APPDATA%/August/plugin-cache.json）。
// ★ 为什么需要：PluginLibraryTest 原本直接写**真实缓存**，把用户扫好的 309 个插件
//   覆盖成 2 个假条目（AI 的 plugin_list_installed 也跟着看到假数据）。
//   测试进程改成写临时文件，不再污染用户数据。
void SetPluginCacheFileForTest (const juce::File& file);
bool SavePluginCache (const PluginScanResult& result);
PluginScanResult LoadPluginCache();

// --- 分类 ---------------------------------------------------------------------
// 按一级类别归并（全部 / 乐器 / 效果）。结果顺序固定：全部 → 乐器 → 效果。
std::vector<PluginCategory> GroupPluginsByCategory (const PluginScanResult& result);

// 某一级类别下的细分列表（去重、字典序）—— 界面用来做二级筛选。
juce::StringArray GetSubgroups (const PluginScanResult& result, const juce::String& group);

} // namespace august
