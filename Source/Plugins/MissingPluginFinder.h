#pragma once

#include <JuceHeader.h>

#include "Model/ProjectModel.h"

#include <functional>
#include <vector>

namespace august {

//==============================================================================
// 第 113 轮（用户 2）：打开工程时插件丢失 → **先问过用户**，再尝试自动重新寻找。
//
// 设计约束（很重要）：
//   · 这里**只做文件枚举**，绝不在后台线程里实例化插件。插件 DLL 的加载有崩过
//     的历史（引擎侧有 SEH 包装），后台线程加载一旦炸就是整个进程退出。
//     真正的 UID 精确校验仍然由 AudioEngine::CreatePluginInstanceFromInfo 在
//     消息线程完成 —— 找到的只是"候选路径"，绝不会张冠李戴。
//   · 旧工程可能只有轨道级插件属性（第 9 轮前），新工程是节点图插件节点；
//     两条路径都要能收集、都要能回写。
//==============================================================================
struct MissingPluginRef
{
    int track_id = 0;
    juce::String name;
    juce::String format;
    juce::String identifier;     // 保存时的文件路径（可能已失效）
    juce::String state;          // 插件状态 base64（回写时必须原样保留）
    int uid = 0;
    bool node_based = false;     // true = 节点图插件节点；false = 轨道级旧属性
    MixNodeID node_id = 0;
};

struct RelocatedPlugin
{
    MissingPluginRef ref;
    juce::String new_identifier;
    bool matched_by_name = false;    // true = 只按插件名猜的（精确文件名没找到）

    // 第 140 轮（用户："有的插件死活找不到，它明明就在那里"）：
    // 文件就在工程记录的那个路径上，只是插件内部的 UID 变了（升级/重编译）。
    // 这种情况旧代码直接"跳过"，于是用户看着插件装着却永远对不上。
    // 现在仍然给一条候选：回写后由引擎在**同一个文件内部**按名字重新对上。
    bool same_path = false;

    // 第 137 轮（用户："自动匹配有配不到的也要让手动匹配/放弃"）：
    // 手动匹配允许用户指定**不同 UID** 的文件（换了版本、换了发行版），
    // 这时必须把这个决定显式记下来，不能偷偷沿用旧 UID。
    bool manually_picked = false;    // true = 用户在对话框里手动选的
    int new_uid = 0;                 // 非 0 = 回写时改用它（UID 不一致但用户确认）
    bool clear_state = false;        // UID 变了 → 旧参数状态不保证兼容，清掉
};

//==============================================================================
// 第 137 轮：手动匹配的一条候选"能不能用"的判据。
//
// 纯函数（只看 PluginDescription + 缺失引用），不碰文件系统、不实例化插件 ——
// 所以探针可以直接断言，而不需要真的装一个 VST3。
//==============================================================================
struct ManualMatchCheck
{
    bool uid_matches = false;         // 工程记录的 UID 与文件里的一致
    bool name_matches = false;        // 名字能对上（允许包含关系）
    bool requires_confirmation = false;   // true = 需要用户二次确认才能应用
    juce::String message;             // 直接显示给用户的一句话
};

ManualMatchCheck CheckManualPluginCandidate (const juce::PluginDescription& desc,
                                             const MissingPluginRef& ref);

// 收集所有被标记为"加载失败"的插件（主树轨道 + pattern 内嵌套轨道 + 节点图）。
std::vector<MissingPluginRef> CollectMissingPlugins (ProjectModel& model);

// 后台线程调用：在标准目录 + 用户自定义目录里递归找同名 / 同插件名的包。
// 返回可以自动替换的候选（每条至多一个，多个候选时**不猜**，留给人工处理）。
std::vector<RelocatedPlugin> FindRelocations (
    const std::vector<MissingPluginRef>& missing,
    const std::function<bool (int done, int total, const juce::String& current)>& progress = {});

// 可注入搜索目录的版本（探针用；FindRelocations 内部就是调它）。
std::vector<RelocatedPlugin> FindRelocationsIn (
    const std::vector<juce::File>& dirs,
    const std::vector<MissingPluginRef>& missing,
    const std::function<bool (int done, int total, const juce::String& current)>& progress = {});

// 消息线程调用：把候选路径写回模型和节点图，并清掉 invalid 标记。
// 返回成功回写的条数；调用方随后要 ReloadPluginsFromModel() 才会真正重新加载。
int ApplyRelocations (ProjectModel& model, const std::vector<RelocatedPlugin>& found);

} // namespace august
