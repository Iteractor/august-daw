#pragma once

//==============================================================================
// 第 66 轮（用户要求"做一个界面让用户可以和 AI 工具对话和指派任务"）：
// **应用内 AI 助手窗口**。
//
// 它和外部 MCP 客户端是同一套能力，区别只在入口：
//   · 这里：程序内聊天，模型通过工具直接改你眼前这个工程（不需要另装客户端）；
//   · 外部：设置里开「MCP 服务」，DeepSeek/Claude 等客户端连 127.0.0.1:8723。
//
// 窗口只负责 UI；多轮工具调用逻辑在 `Ai/AiChatController`，HTTP 在
// `Ai/AiChatClient` —— 两者都能 headless 测试。
//==============================================================================

#include <JuceHeader.h>

#include "Ai/AiChatController.h"

namespace august
{

class AiChatWindow final : public juce::DocumentWindow
{
public:
    using ListToolsFn = std::function<std::vector<ai::AiToolSpec>()>;
    using CallToolFn = std::function<juce::var (const juce::String&, const juce::var&)>;
    using ContextFn = std::function<juce::String()>;

    AiChatWindow (ListToolsFn list_tools, CallToolFn call_tool, ContextFn project_context,
                  juce::File project_file = {});
    ~AiChatWindow() override;

    void closeButtonPressed() override;

    // 设置窗口里改了 AI 配置后（或工程换了一个）刷新一次。
    void ReloadSettings();
    // 第 66 轮：工程切换 → 保存旧工程的对话历史、载入新工程的历史。
    void SwitchProject (const juce::File& project_file);

    static constexpr int kDefaultWidth = 1000;
    static constexpr int kDefaultHeight = 780;

private:
    class Content;
    std::unique_ptr<Content> _content;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AiChatWindow)
};

} // namespace august
