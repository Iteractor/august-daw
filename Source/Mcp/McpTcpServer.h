#pragma once

//==============================================================================
// 第 64 轮（MCP P4）：**本机 TCP 传输**。
// 第 67 轮：修「MCP 经常未响应 / 卡」—— 见下。
//
// 为什么需要它：stdio 模式（`August.exe --mcp`）是"一个客户端一个进程"，
// 它拿到的是**磁盘上的工程**，编不了"你正开着的这个工程"，也听不到声音。
// TCP 模式把 MCP 挂到**正在运行的宿主**上 —— AI 改的就是你眼前这份工程，
// 播放/电平都是活的。
//
// 约束（安全第一）：
//   · 只绑 `127.0.0.1`（不暴露到局域网）；
//   · 默认**关闭**，必须用户在「设置 → MCP」里显式打开。
//
// ★ 第 67 轮的两个致命问题（用户："经常未响应，卡"）：
//   ① **原来只服务一个客户端**（`ServeClient` 在 accept 循环里同步跑）。
//      客户端一旦留着一个**半开连接**（进程被杀/网络断/或者它自己开了第二个连接
//      做健康检查），服务器就永远卡在那条死连接的读循环里 —— 后来的连接全在
//      系统 backlog 里排队，表现出来就是"连上了但没有任何响应"。
//   ② **没有空闲/死连接检测**：半开连接永远不会被回收。
//   现在：每个客户端**独立线程**（上限 4 个）+ 空闲超时（10 分钟无数据即关）
//   + 每条请求记"开始/耗时"，卡在哪个工具一眼能看出来。
//
// 线程：接受连接/读写在各自的客户端线程；请求转 `McpServer::HandleLineThreadSafe`
// （内部投到消息线程），所以模型永远只在消息线程被碰。
//==============================================================================

#include "McpServer.h"

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

namespace juce
{
class StreamingSocket;
}

namespace august::mcp
{

class McpTcpServer
{
public:
    McpTcpServer (McpServer& server, int port);
    ~McpTcpServer();

    // 绑定端口并起监听线程。失败返回 false，原因见 GetLastError()。
    bool Start();
    void Stop();

    bool IsRunning() const noexcept { return _running.load(); }
    int GetPort() const noexcept { return _port; }
    juce::String GetLastError() const { return _last_error; }
    int GetTotalConnections() const noexcept { return _total_connections.load(); }
    // 诊断：收到并处理过的请求行数（用来区分"没收到"还是"回了但客户端没读到"）。
    int GetTotalRequests() const noexcept { return _total_requests.load(); }
    // 诊断：当前还挂着的客户端数（滞留不降 = 有半开连接）。
    int GetActiveClients() const noexcept { return _active_clients.load(); }

    // 能监听就返回端口号（测试里用 0 让系统分配，再读回来）。
    static constexpr const char* kBindAddress = "127.0.0.1";

    // 同时服务的客户端上限（超出的连接直接关掉并记日志）。
    static constexpr int kMaxClients = 4;
    // 空闲多久算死连接（毫秒）。客户端不发任何东西这么久，就回收掉。
    static constexpr int kIdleTimeoutMs = 10 * 60 * 1000;

private:
    struct Client
    {
        std::unique_ptr<juce::StreamingSocket> socket;
        std::thread thread;
        std::atomic<bool> finished { false };
    };

    void RunLoop();
    void ServeClient (Client& client);
    void ReapFinishedClients();
    void SetError (const juce::String& error);

    McpServer& _mcp;
    int _port = 8723;
    std::atomic<bool> _running { false };
    std::atomic<bool> _stop { false };
    std::atomic<int> _total_connections { 0 };
    std::atomic<int> _total_requests { 0 };
    std::atomic<int> _active_clients { 0 };
    juce::String _last_error;
    juce::CriticalSection _error_lock;

    std::unique_ptr<juce::StreamingSocket> _listener;
    std::thread _thread;

    // 客户端会话（含线程）。只在监听线程 / Stop() 里增删，锁保护。
    juce::CriticalSection _clients_lock;
    std::vector<std::unique_ptr<Client>> _clients;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (McpTcpServer)
};

} // namespace august::mcp
