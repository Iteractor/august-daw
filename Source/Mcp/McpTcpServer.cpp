#include "McpTcpServer.h"

#include "AppLog.h"

#include <string>

namespace august::mcp
{

McpTcpServer::McpTcpServer (McpServer& server, int port)
    : _mcp (server), _port (port)
{
}

McpTcpServer::~McpTcpServer()
{
    Stop();
}

void McpTcpServer::SetError (const juce::String& error)
{
    const juce::ScopedLock lock (_error_lock);
    _last_error = error;
}

bool McpTcpServer::Start()
{
    if (_running.load())
        return true;

    _stop.store (false);
    SetError ({});

    _listener = std::make_unique<juce::StreamingSocket>();
    // ★ 只绑回环地址：这个端口能改工程，绝不能暴露到局域网。
    if (! _listener->createListener (_port, kBindAddress))
    {
        SetError (juce::String (u8"端口 ") + juce::String (_port)
                  + juce::String (u8" 监听失败（可能被别的程序占用）。"));
        _listener.reset();
        return false;
    }

    // port 传 0 时由系统分配 —— 读回来告诉调用方（测试用）。
    const int actual_port = _listener->getBoundPort();
    if (actual_port > 0)
        _port = actual_port;

    _running.store (true);
    _thread = std::thread ([this] { RunLoop(); });

    AppLog::Log ("mcp-tcp: listening on " + juce::String (kBindAddress) + ":"
                 + juce::String (_port));
    return true;
}

void McpTcpServer::Stop()
{
    _stop.store (true);
    _running.store (false);

    // 关监听 socket：让阻塞中的 accept 立刻返回。
    if (_listener != nullptr)
        _listener->close();

    if (_thread.joinable())
        _thread.join();

    // ★ 客户端的读循环每 2ms 检查一次 _stop，所以这里只需要 join，**不要**从
    //   别的线程强行 close() 它们的 socket（Windows 上"一个线程 recv 时另一个线程
    //   closesocket"是未定义行为，会偶发崩溃 —— 这正是旧代码的隐患）。
    {
        const juce::ScopedLock lock (_clients_lock);
        for (auto& client : _clients)
        {
            if (client == nullptr)
                continue;
            client->socket->close();
            if (client->thread.joinable())
                client->thread.join();
        }
        _clients.clear();
    }

    _active_clients.store (0);
    _listener.reset();
    _stop.store (false);
}

//==============================================================================
void McpTcpServer::ReapFinishedClients()
{
    // 在线程 join 之前不能销毁 Client（joinable 的 thread 析构 = std::terminate）。
    const juce::ScopedLock lock (_clients_lock);
    for (auto it = _clients.begin(); it != _clients.end();)
    {
        auto& client = *it;
        if (client != nullptr && client->finished.load())
        {
            if (client->thread.joinable())
                client->thread.join();
            it = _clients.erase (it);
        }
        else
        {
            ++it;
        }
    }
}

void McpTcpServer::RunLoop()
{
    while (! _stop.load())
    {
        if (_listener == nullptr)
            break;

        // 先回收上一轮结束的会话（否则 vector 会一直涨）。
        ReapFinishedClients();

        // 阻塞等连接；Stop() 里 close() 会让它返回 nullptr。
        std::unique_ptr<juce::StreamingSocket> client (_listener->waitForNextConnection());
        if (client == nullptr)
        {
            if (_stop.load())
                break;
            // 偶发失败（被信号打断）：轻让一下再等，避免忙等烧 CPU。
            juce::Thread::sleep (20);
            continue;
        }

        if (_active_clients.load() >= kMaxClients)
        {
            // 超过上限：立刻关掉并说清楚（否则客户端会一直等一个永远不回的地方）。
            AppLog::Log ("mcp-tcp: refused connection (already " + juce::String (kMaxClients)
                         + " clients)");
            client->close();
            continue;
        }

        const juce::ScopedLock lock (_clients_lock);
        _clients.push_back (std::make_unique<Client>());
        auto& session = *_clients.back();
        session.socket = std::move (client);

        ++_total_connections;
        ++_active_clients;

        const int number = _total_connections.load();
        AppLog::Log ("mcp-tcp: client connected (#" + juce::String (number)
                     + ", active " + juce::String (_active_clients.load()) + ")");

        // ★ 每个客户端一个线程：一条死连接不再堵住后面所有人。
        session.thread = std::thread ([this, &session]
        {
            ServeClient (session);
            session.finished.store (true);
            _active_clients.fetch_sub (1);
        });
    }
}

void McpTcpServer::ServeClient (Client& client)
{
    auto& socket = *client.socket;

    std::string pending;
    char chunk[4096];
    auto last_data_ms = juce::Time::getMillisecondCounter();

    while (! _stop.load())
    {
        const int bytes = socket.read (chunk, (int) sizeof (chunk), false);

        // ★ JUCE 的非阻塞 read() 在**没有数据时返回 0**，不是 -1（实测确认：
        //   空闲期 read 反复返回 0/负值，数据到达后正常返回字节数）。
        //   旧代码 `if (bytes == 0) break;` 把它当"对端关闭" → 客户端刚连上就被踢掉、
        //   一个包都收不到（表现为"连上了但握手超时"）。
        //   判"真的断了"只能看 isConnected()。
        if (bytes <= 0)
        {
            if (_stop.load() || ! socket.isConnected())
                break;

            // ★ 第 67 轮：空闲超时。半开连接（客户端进程被杀、Wi-Fi 断）在
            //   Windows 上可能要过很久 isConnected() 才变 false —— 不主动回收的话，
            //   它就永远占着一个客户端名额，用户看到的就是"连不上/没响应"。
            if (juce::Time::getMillisecondCounter() - last_data_ms > (juce::uint32) kIdleTimeoutMs)
            {
                AppLog::Log ("mcp-tcp: dropping idle client (no data for "
                             + juce::String (kIdleTimeoutMs / 1000) + "s)");
                break;
            }

            juce::Thread::sleep (2);
            continue;
        }

        last_data_ms = juce::Time::getMillisecondCounter();
        pending.append (chunk, (size_t) bytes);

        // 一行一条 JSON-RPC（与 stdio 同一套帧格式）。
        size_t newline = std::string::npos;
        while ((newline = pending.find ('\n')) != std::string::npos)
        {
            auto line = pending.substr (0, newline);
            pending.erase (0, newline + 1);

            if (! line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty())
                continue;

            ++_total_requests;

            const auto request = juce::String::fromUTF8 (line.c_str(), (int) line.size());

            // ★ 第 67 轮：**每条请求都记开始与耗时**。
            //   以后"卡住了"不用猜 —— 日志里最后一条只有 start 没有 done 的，就是它。
            const auto started = juce::Time::getMillisecondCounter();
            AppLog::Log ("mcp-tcp: -> request #" + juce::String (_total_requests.load())
                         + " (" + juce::String ((int) line.size()) + " bytes)");

            const auto response = _mcp.HandleLineThreadSafe (request);

            const auto elapsed = juce::Time::getMillisecondCounter() - started;
            AppLog::Log ("mcp-tcp: <- request #" + juce::String (_total_requests.load())
                         + " done in " + juce::String ((int) elapsed) + " ms"
                         + (elapsed > 3000 ? juce::String (u8"（慢！可能是离线渲染）")
                                           : juce::String()));

            if (response.isEmpty())
                continue;   // 通知：不回包

            const auto utf8 = response.toStdString();
            const auto payload = utf8 + "\n";
            socket.write (payload.c_str(), (int) payload.size());
        }
    }

    socket.close();
    AppLog::Log ("mcp-tcp: client disconnected");
}

} // namespace august::mcp
