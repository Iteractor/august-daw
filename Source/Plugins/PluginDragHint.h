#pragma once

#include <JuceHeader.h>

namespace august {

//==============================================================================
// 第 79 轮：**"这次拖的是哪个插件"的进程内提示**。
//
// 问题：插件库（文件管理器）用的是 JUCE 的**外部文件拖放**
// （`performExternalDragDropOfFiles`），它只能传**文件路径**。
// 而一个 `.vst3` 包里可能有几百个插件（lsp-plugins.vst3 = 198 个），
// 所以节点图收到 drop 时根本不知道用户拖的是哪一个 ——
// 结果所有拖进来的插件都变成包里第一个（"A/B Tester x2 Mono"）。
//
// 做法：拖拽开始时（FileBrowserWindow）把 `(路径, 插件名)` 记在这里，
// 落点（NodeGraphEditorComponent::filesDropped）按路径取一次就用掉（Take）。
// 用完即清 —— 不会影响"从资源管理器拖进来"（那里没有提示，退回包里第一个）。
// 只在消息线程使用，但加锁以防以后别处调用。
//==============================================================================
class PluginDragHint
{
public:
    // 开始拖拽（插件行按下并移动时调用）。
    static void Begin (const juce::String& path, const juce::String& plugin_name);

    // 取出并消费：路径匹配返回插件名，否则返回空串。
    static juce::String Take (const juce::String& path);

    static void Clear();
};

} // namespace august
