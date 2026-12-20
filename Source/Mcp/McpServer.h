#pragma once

//==============================================================================
// 第 61 轮：MCP 服务端（协议层）。
//
// 只负责任务无关的三件事：**帧（一行一条 JSON-RPC）→ 分发 → 回包**。
// 不认任何业务名词 —— 所有工具都在注册表里，这里一个工具名都不出现。
//
// 传输：stdio（默认）。消息按 MCP 规范以**换行**分隔，一条消息一行 JSON。
// 线程：读循环在独立线程（阻塞读 stdin），每条请求**投到消息线程执行**
//      （ProjectModel 是 ValueTree + UndoManager，非线程安全，UI 也在用它）。
//      已经在消息线程时直接执行（测试就是这样调的，避免依赖消息循环）。
//==============================================================================

#include "McpJson.h"
#include "McpSession.h"
#include "McpToolRegistry.h"

#include <atomic>
#include <memory>

namespace august::mcp
{

class McpServer
{
public:
    explicit McpServer (McpSession& session);
    ~McpServer();

    // 注册内置工具（实现见 McpToolsRead.cpp；后续阶段会追加写工具）。
    void RegisterBuiltinTools();

    McpToolRegistry& GetTools() noexcept { return _tools; }

    //--------------------------------------------------------------------------
    // 协议
    //--------------------------------------------------------------------------
    // 单条请求 → 响应（通知返回 Void var：**不回包**）。
    juce::var HandleRequest (const juce::var& request);

    // 文本进 / 文本出。解析失败也返回一条合法的 -32700 错误响应。
    // 通知 / 无回复的请求返回空字符串。
    juce::String HandleLine (const juce::String& line);

    // 第 64 轮（TCP 传输）：同一套协议处理，但保证在**消息线程**执行
    //（内部 callAsync + promise，30s 超时）。stdio 与 TCP 共用这一条路径，
    // 所以"模型只被消息线程碰"对两种传输都成立。
    juce::String HandleLineThreadSafe (const juce::String& line)
    {
        return DispatchOnMessageThread (line);
    }

    // **只给 headless 回归测试用**：控制台测试里没有消息循环，
    // callAsync 投递的消息永远不会被派发（会 30s 超时）。
    // 打开后直接在调用线程执行 —— 生产路径（stdio / TCP）永远不要打开。
    void SetDirectDispatchForTest (bool direct) noexcept { _direct_dispatch_for_test = direct; }

    //--------------------------------------------------------------------------
    // stdio 循环（阻塞；stdin EOF 或 stop 后返回）
    //--------------------------------------------------------------------------
    int RunStdioLoop();
    void RequestStop() noexcept { _stop.store (true); }

    bool IsInitialised() const noexcept { return _initialised; }
    juce::String GetClientProtocolVersion() const { return _client_protocol; }

    static constexpr const char* kServerName = "august";
    static constexpr const char* kServerVersion = "0.1.0";
    static constexpr const char* kDefaultProtocolVersion = "2025-06-18";

private:
    juce::var HandleToolsCall (const juce::var& id, const juce::var& params);

    juce::String DispatchOnMessageThread (const juce::String& line);
    static void WriteOut (const juce::String& text);

    static juce::var SuccessResponse (const juce::var& id, const juce::var& result);
    static juce::var ErrorResponse (const juce::var& id, int code, const juce::String& message);

    McpSession& _session;
    McpToolRegistry _tools;

    bool _initialised = false;
    juce::String _client_protocol;

    std::atomic<bool> _stop { false };
    bool _direct_dispatch_for_test = false;   // 见 SetDirectDispatchForTest
    // 异步投递时用来判断"服务还在不在"（析构后不再碰 this）。
    std::shared_ptr<std::atomic<bool>> _alive;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (McpServer)
};

} // namespace august::mcp
