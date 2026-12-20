#pragma once

#include <JuceHeader.h>

#include "Audio/AudioEngine.h"
#include "Model/ProjectModel.h"
#include "Plugins/MissingPluginFinder.h"

#include <functional>
#include <memory>
#include <vector>

namespace august::ui {

//==============================================================================
// 第 137 轮（用户："让程序在打开工程时让用户选择自动寻找匹配丢失插件还是手动匹配，
// 自动匹配有配不到的也要让手动匹配/放弃"）。
//
// 之前的行为是"一问一答"：先弹一个 Yes/No「要自动寻找吗」，找完再弹一个结果框，
// 没找到的只能自己去节点图里右键换 —— 用户既看不到"还有哪几个没解决"，也不能
// 逐条指定文件。这一版把它做成一张**清单**：
//
//   ┌ 发现 3 个插件没能加载 ─────────────────────────────┐
//   │ · Example EQ     原路径 …\Example\Example EQ.vst3  │
//   │   状态：自动找到 → …\VST3\Example EQ.vst3           │
//   │ · Example Synth  原路径 …                           │
//   │   状态：自动没找到 —— 可手动匹配或放弃               │
//   │ …                                                   │
//   │ [自动寻找] [手动匹配…]        [应用并继续] [全部放弃] │
//   └─────────────────────────────────────────────────────┘
//
// 关键约束：
//   · **自动寻找只在后台枚举文件**（插件 DLL 不能在后台线程实例化，见
//     MissingPluginFinder.h），真正的 UID 校验发生在应用之后的加载阶段；
//   · 手动匹配会**当场**把用户选的文件扫出描述来做 UID 比对（消息线程 + 遮罩），
//     UID 不一致时必须二次确认，绝不静默替换成另一个插件；
//   · 用户点「全部放弃」= 工程保持原样，一个字节都不改。
//==============================================================================
class MissingPluginDialog final : public juce::DocumentWindow
{
public:
    // applied_any = 是否真的改写了工程（调用方据此决定要不要刷新提示）。
    using FinishCallback = std::function<void (bool applied_any)>;

    MissingPluginDialog (ProjectModel& model, AudioEngine& engine,
                         std::vector<august::MissingPluginRef> missing,
                         FinishCallback on_finish);
    ~MissingPluginDialog() override;

    void closeButtonPressed() override;

    //--- 探针接口（不弹任何对话框，直接走内部状态机）----------------------------
    int DebugRowCount() const;
    juce::String DebugRowStatus (int row) const;
    juce::String DebugRowCandidate (int row) const;
    // 模拟"用户手动指定了这个文件"（uid = 0 表示不改 UID）。
    void DebugSetCandidate (int row, const juce::String& path, int new_uid);
    // 应用但不重新加载插件（探针里路径是假的，重载只会刷一屏警告）。
    int DebugApplyWithoutReload();

private:
    class Content;

    // 子组件（Content）在"应用"或"放弃"时调它：把结果交给一次性的完成回调。
    void Finish (bool applied);

    std::unique_ptr<Content> _content;
    FinishCallback _on_finish;
    bool _applied_any = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MissingPluginDialog)
};

} // namespace august::ui
