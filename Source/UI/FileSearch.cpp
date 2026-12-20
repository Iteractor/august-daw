#include "FileSearch.h"
#include "DroppedFileKinds.h"

namespace august {

FileSearchResult SearchFiles (const juce::File& root,
                              const juce::String& needle,
                              const FileSearchOptions& options,
                              const std::function<bool()>& should_exit)
{
    FileSearchResult result;
    if (needle.isEmpty() || ! root.isDirectory())
        return result;

    const int max_hits = juce::jmax (1, options.max_hits);
    const int max_depth = juce::jmax (0, options.max_depth);

    // 广度优先：`(目录, 深度)`，用游标遍历避免反复 pop_front。
    std::vector<std::pair<juce::File, int>> pending;
    pending.emplace_back (root, 0);
    size_t cursor = 0;

    while (cursor < pending.size())
    {
        const auto dir = pending[cursor].first;
        const int depth = pending[cursor].second;
        ++cursor;
        ++result.directories_visited;

        if (should_exit && should_exit())
            return result;

        if (options.on_progress && options.progress_interval_dirs > 0
            && (result.directories_visited % options.progress_interval_dirs) == 0)
            options.on_progress (result.directories_visited, (int) result.hits.size());

        if (depth >= max_depth)
            continue;

        juce::Array<juce::File> children;
        dir.findChildFiles (children,
                            juce::File::findFilesAndDirectories | juce::File::ignoreHiddenFiles,
                            false);

        for (const auto& child : children)
        {
            if (should_exit && should_exit())
                return result;

            if (child.isDirectory())
            {
                // 插件包本身是目录 —— 里面没有用户素材，不进去翻。
                if (options.skip_plugin_bundles && IsPluginPath (child.getFullPathName()))
                    continue;
                pending.emplace_back (child, depth + 1);
                continue;
            }

            if (! child.getFileName().containsIgnoreCase (needle))
                continue;

            result.hits.push_back (child);
            if ((int) result.hits.size() >= max_hits)
            {
                result.truncated = true;
                return result;
            }
        }
    }

    return result;
}

} // namespace august
