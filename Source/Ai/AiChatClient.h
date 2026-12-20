#pragma once

//==============================================================================
// 第 66 轮（用户要求"做一个界面让用户可以和 AI 工具对话和指派任务"）：
// **OpenAI 兼容聊天接口**的最小客户端。
//
// 只做三件事：
//   ① 把 base url 归一成 /chat/completions 的完整地址；
//   ② 在**工作线程**上发一次阻塞 POST（绝不碰 UI / 模型）；
//   ③ 把返回的 JSON 解析成"一条助手消息 + 若干 tool_calls"。
//
// 为什么不引第三方 HTTP 库：工程从第 1 轮起就只有 JUCE 一个依赖，
// juce::URL 已经能发 HTTPS（Windows 上走 WinInet），够用。
// 为什么不流式（SSE）：流式只影响"字一个个蹦出来"的观感，却要自己实现
// chunked 读取 + 逐行 SSE 解析；本功能的主体是**工具调用**，一次等 5~30 秒
// 完全可接受，不值得为此增加一条容易出错的 IO 路径。
//==============================================================================

#include <JuceHeader.h>

#include <vector>

namespace august::ai
{

//==============================================================================
// 一次 HTTP 往返的原始结果（线程之间传递，只含值类型）。
struct ChatHttpResponse
{
    bool transport_ok = false;    // 是否拿到了 HTTP 响应（不保证 200）
    int status_code = 0;
    juce::String body;
    juce::String error;           // transport_ok=false 时的中文原因
};

//==============================================================================
// 模型要求执行的一个工具（OpenAI `message.tool_calls[]` 的一项）。
struct AiToolCall
{
    juce::String id;              // 回填 tool 消息时必须原样带回
    juce::String name;
    juce::String arguments_json;  // 模型给的参数（JSON 文本；可能是空串）
};

//==============================================================================
// 解析后的一条助手回复。
struct ChatReply
{
    bool ok = false;
    juce::String error;

    juce::String content;         // 给用户看的自然语言（可能为空）
    juce::String finish_reason;   // stop / tool_calls / length ...
    juce::var assistant_message;  // **原样**回声给下一轮（含 tool_calls 结构）
    std::vector<AiToolCall> tool_calls;
};

//==============================================================================
// base url → 完整端点。规则：
//   https://api.deepseek.com            → https://api.deepseek.com/v1/chat/completions
//   https://api.deepseek.com/v1         → https://api.deepseek.com/v1/chat/completions
//   http://127.0.0.1:11434/v1           → http://127.0.0.1:11434/v1/chat/completions
//   .../v1/chat/completions             → 原样返回
juce::String BuildChatEndpoint (const juce::String& base_url);

//==============================================================================
// 阻塞 POST。**只允许在工作线程调用**（WinInet 的同步读会阻塞调用线程）。
ChatHttpResponse PostChatCompletion (const juce::String& endpoint,
                                     const juce::String& api_key,
                                     const juce::String& body_json,
                                     int timeout_ms = 120000);

//==============================================================================
// 解析 /chat/completions 的响应。永不抛异常：任何异常输入都变成 ok=false + error。
ChatReply ParseChatCompletion (const ChatHttpResponse& response);

//==============================================================================
// 小工具（测试与 UI 共用）。
juce::var BuildChatMessage (const juce::String& role, const juce::String& content);
juce::var BuildChatMessage (const juce::String& role, const juce::var& content);
juce::String TruncateText (const juce::String& text, int max_chars);
juce::String OneLinePreview (const juce::String& text, int max_chars);

} // namespace august::ai
