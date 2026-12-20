#pragma once

//==============================================================================
// 第 72 轮：文件搜索（从 `FileBrowserWindow.cpp` 里的匿名线程抽出来）。
//
// 为什么抽：① 抽成**纯函数**才能 headless 测（深度上限、结果上限、跳过 .vst3 包、
// 大小写不敏感、相对路径）；② 之后 MCP/AI 也能直接用同一份搜索（不必复制逻辑）。
//
// 约定：
//   · 广度优先（先浅层，命中更快出现在前面）；
//   · 跳过隐藏文件/目录；**不进入 `.vst3` 包**（那是插件，不是素材）；
//   · `should_exit` 每处理一个目录/文件调用一次，返回 true 立即停（界面取消）。
//==============================================================================

#include <JuceHeader.h>

#include <functional>
#include <vector>

namespace august {

struct FileSearchOptions
{
    int max_hits = 600;        // 结果上限（够了就停，别把整块盘扫穿）
    int max_depth = 8;         // 子目录深度上限（0 = 只看当前目录）
    bool skip_plugin_bundles = true;

    // 第 72 轮：进度回调（在工作线程上调用，**不要**直接碰 UI）。
    // 大目录要扫 3 秒以上，没有进度用户会以为卡死。
    std::function<void (int directories_visited, int hits_found)> on_progress;
    int progress_interval_dirs = 64;   // 每扫这么多个目录报一次
};

struct FileSearchResult
{
    std::vector<juce::File> hits;
    bool truncated = false;    // 是否因为 max_hits 提前结束
    int directories_visited = 0;
};

// `needle` 为空 → 返回空（不搜索）；比较是**大小写不敏感的子串**。
FileSearchResult SearchFiles (const juce::File& root,
                              const juce::String& needle,
                              const FileSearchOptions& options = {},
                              const std::function<bool()>& should_exit = {});

} // namespace august
