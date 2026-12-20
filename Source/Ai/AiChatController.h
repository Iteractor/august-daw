#pragma once

//==============================================================================
// 第 66 轮：**AI 对话状态机**（不碰 UI、不碰网络实现）。
//
// 一次"指派任务"的完整回合：
//   用户消息 → POST 给模型 → 模型要调工具 → 在**消息线程**执行工具
//   → 把工具结果回填给模型 → 再 POST …… 直到模型给出最终文字。
//
// 把循环抽出来（而不是写在窗口里）有两个理由：
//   ① 可以 headless 测试：注入假的 PostFn / 工具执行器，就能验证多轮工具调用；
//   ② 窗口只负责显示 Event、收集输入 —— 逻辑与界面互不缠绕。
//
// ★ 线程约定：本类所有方法都只在消息线程调用。`PostFn` 负责把 HTTP 放到
//   工作线程，并在**消息线程**上调用 done 回调（窗口用 MessageManager::callAsync）。
//==============================================================================

#include "AiChatClient.h"

#include <functional>
#include <vector>

namespace august::ai
{

//==============================================================================
// 一个可交给模型的工具（从 MCP 工具注册表映射而来）。
struct AiToolSpec
{
    juce::String name;
    juce::String description;
    juce::var parameters;          // JSON Schema（type: object）
    bool read_only = true;
    bool destructive = false;
};

// 过滤 + 转成 OpenAI `tools` 数组的元素。
//   · `include_destructive=false` 时剔除删除类工具（默认）；
//   · `project_load` **永远剔除** —— 运行中的宿主换工程会打乱界面引用
//     （与 MCP TCP 活会话同一条约定）。
juce::var BuildOpenAiToolsJson (const std::vector<AiToolSpec>& tools, bool include_destructive);
std::vector<AiToolSpec> FilterToolsForModel (const std::vector<AiToolSpec>& tools,
                                             bool include_destructive);
bool IsToolExcludedFromModel (const juce::String& name);

//==============================================================================
class AiChatController
{
public:
    AiChatController() = default;

    //==========================================================================
    enum class EventType
    {
        kUserMessage,      // text = 用户输入（窗口自己已经显示过，可选忽略）
        kAssistantMessage, // text = 模型的话
        kToolStarted,      // tool_name，text = 参数预览
        kToolFinished,     // tool_name，ok，text = 结果预览
        kError,            // text = 中文错误
        kBusyChanged,      // ok = 是否忙
        kRoundLimit        // 工具调用轮数超限（text = 说明）
    };

    struct Event
    {
        EventType type = EventType::kError;
        juce::String text;
        juce::String tool_name;
        bool ok = false;
    };

    using PostFn = std::function<void (const juce::String& body_json,
                                       std::function<void (const ChatHttpResponse&)> on_done)>;
    using ToolsFn = std::function<std::vector<AiToolSpec>()>;
    using CallFn = std::function<juce::var (const juce::String& name, const juce::var& arguments)>;
    using ContextFn = std::function<juce::String()>;
    using EventFn = std::function<void (const Event&)>;

    //==========================================================================
    void Configure (PostFn post, ToolsFn tools, CallFn call, ContextFn context, EventFn event);

    void SetEndpoint (const juce::String& endpoint) { _endpoint = endpoint; }
    void SetApiKey (const juce::String& api_key) { _api_key = api_key; }
    void SetModel (const juce::String& model) { _model = model; }
    void SetIncludeDestructive (bool include) { _include_destructive = include; }
    void SetSystemPrompt (const juce::String& prompt) { _system_prompt = prompt; }

    juce::String GetEndpoint() const { return _endpoint; }
    juce::String GetApiKey() const { return _api_key; }
    juce::String GetModel() const { return _model; }
    bool GetIncludeDestructive() const { return _include_destructive; }

    //==========================================================================
    // 指派任务（用户按发送）。
    void SendUserMessage (const juce::String& text);

    // 停止当前请求；已经发出去的 HTTP 结果会被丢弃（job 代际检查）。
    void Cancel();

    bool IsBusy() const noexcept { return _busy; }
    // 地址填了就能发：**API Key 可以为空** —— 本地 Ollama / LM Studio 不需要 Key，
    // 云端服务没 Key 会在 HTTP 层返回 401（错误信息会原样显示给用户）。
    bool IsConfigured() const noexcept { return _endpoint.isNotEmpty(); }

    void ResetHistory();
    // 第 66 轮（每个工程一份对话历史）：把磁盘上的历史装回状态机。
    void RestoreHistory (const juce::Array<juce::var>& messages);
    int GetHistorySize() const noexcept { return _messages.size(); }
    juce::Array<juce::var> GetHistory() const { return _messages; }

    // 当前这次回合用到的请求体（测试断言 + 日志）。
    juce::var BuildRequestJson() const;

    // 工具调用里 arguments 是 JSON 文本；解析失败按空对象处理（不中断对话）。
    static juce::var ParseToolArguments (const juce::String& arguments_json);

    static constexpr int kMaxToolRounds = 40;
    static constexpr int kMaxToolResultChars = 12000;
    // 发给模型的上下文上限（条数；超出时从最老的 user 边界整段丢弃）。
    static constexpr int kMaxContextMessages = 160;

private:
    struct Job
    {
        std::atomic<bool> cancelled { false };
    };

    void PostNext();
    void HandleResponse (const std::shared_ptr<Job>& job, const ChatHttpResponse& response);
    void HandleReply (const ChatReply& reply);
    void FinishTurn (const juce::String& error_text = {});
    void Emit (Event event) const;
    juce::String BuildSystemPrompt() const;

    PostFn _post;
    ToolsFn _tools;
    CallFn _call;
    ContextFn _context;
    EventFn _event;

    juce::String _endpoint;
    juce::String _api_key;
    juce::String _model = "deepseek-chat";
    juce::String _system_prompt;
    bool _include_destructive = false;

    juce::Array<juce::var> _messages;   // 不含 system（每轮现拼）
    std::shared_ptr<Job> _job;
    bool _busy = false;
    int _tool_round = 0;

    JUCE_DECLARE_NON_COPYABLE (AiChatController)
};

} // namespace august::ai
