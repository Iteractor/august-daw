#pragma once

#include <JuceHeader.h>

#include "Mix/MixModels.h"
#include "Mix/NodeGraphModel.h"
#include "Mix/Sf2Bank.h"

#include <functional>
#include <memory>
#include <vector>

namespace august {

class AudioEngine;
class ProjectModel;

//==============================================================================
// 第 159 轮：SF2 音色浏览器（贴近主流 DAW 的"选库 → 挑预置 → 试听 → 载入"）。
//
// 旧实现的两处别扭：
//   · 「载入音色库…」选完文件**立刻**弹一个 400 项的裸菜单，点一下就定死；
//   · 想只换同一库里的另一个预置，只能重新走一遍文件选择器（等于"选完就固定"）。
// 本窗口把三件事分开：**库**是一次性资源、**预置**是列表里可反复挑的条目、
// **试听**是点一下就给节点发一个短音符（借用 TriggerTestNote，不另起音频图）。
// 点"取消"会把节点插件信息与已载入音色**原样回滚**，所以浏览是无副作用的。
//
// 内置音色（builtin:<n>）与磁盘库共用同一张列表和同一套试听路径。
//==============================================================================
class Sf2PresetBrowserWindow final : public juce::DocumentWindow, private juce::Timer
{
public:
    struct Entry
    {
        bool builtin = false;
        int builtin_index = 0;
        int bank = 0;
        int program = 0;
        juce::String name;
        juce::String Display() const;
    };

    Sf2PresetBrowserWindow (NodeGraphModel& graph, AudioEngine& engine, int track_id,
                            MixNodeID node_id, const juce::String& initial_library,
                            std::function<void()> on_closed,
                            // 第 174 轮：选中/载入预置后通知节点图刷新（标题 + 波形缩略图）。
                            std::function<void()> on_changed = {});
    ~Sf2PresetBrowserWindow() override;

    void closeButtonPressed() override;

    // 第 170 轮：被主窗口接管为标签页时，点「确定/取消」不能 delete this
    //（窗口归 _docked_owned_windows 所有，自删会在标签页里留下悬垂内容指针 -> 拖动时崩溃）。
    // 由 MainComponent 注入：关标签页，并异步回收窗口。
    void SetCloseHandler (std::function<void()> cb);

    // 探针 / 截图用。
    juce::Component* DebugGetContent() noexcept;
    int DebugGetEntryCount() const noexcept;
    juce::String DebugGetStatus() const;
    void DebugSelectRow (int row);
    void DebugSetSearch (const juce::String& text);
    void DebugClose (bool commit) { RequestClose (commit); }

private:
    class Content;

    void timerCallback() override;
    void RequestClose (bool commit);
    void StartPreviewTimer();
    void NotifyChanged();

    // ★ 声明顺序 = 初始化顺序：Content 在构造时就要读 _graph/_engine/_node_id，
    //   所以必须先声明这些依赖，最后才声明 _content（否则拿到未初始化的引用 → 崩溃）。
    NodeGraphModel& _graph;
    AudioEngine& _engine;
    const int _track_id;
    const MixNodeID _node_id;
    std::function<void()> _on_closed;
    std::function<void()> _on_changed;
    bool _closing = false;
    bool _self_deleting = true;   // 独立使用时维持旧行为；托管时由 SetCloseHandler 关掉
    Content* _content = nullptr;   // DocumentWindow 接管所有权（setContentOwned）

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Sf2PresetBrowserWindow)
};

} // namespace august
