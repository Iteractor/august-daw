#include "McpServer.h"

#include "AppLog.h"
#include "McpTools.h"

#include <chrono>
#include <future>
#include <iostream>
#include <string>

namespace august::mcp
{

namespace
{
// JSON-RPC 2.0 标准错误码（客户端按这些码判断该不该重试/改参数）。
constexpr int kParseError = -32700;
constexpr int kInvalidRequest = -32600;
constexpr int kMethodNotFound = -32601;
constexpr int kInvalidParams = -32602;
constexpr int kInternalError = -32603;
} // namespace

//==============================================================================
McpServer::McpServer (McpSession& session)
    : _session (session),
      _alive (std::make_shared<std::atomic<bool>> (true))
{
}

McpServer::~McpServer()
{
    _stop.store (true);
    _alive->store (false);   // 已投递但还没跑的 lambda 会看到这个并直接返回
}

void McpServer::RegisterBuiltinTools()
{
    RegisterReadTools (_tools);
    RegisterWriteTools (_tools);
    RegisterRenderTools (_tools);
    RegisterAnalysisTools (_tools);
    RegisterWebTools (_tools);
    RegisterPluginTools (_tools);   // 插件库感知 + 加载插件
    RegisterComposeTools (_tools);  // 独立作曲（复制段落）
    RegisterArrangementTools (_tools);   // 速度标记 / 倍速 / 淡变 / 切开 / 循环 / 网格
}

//==============================================================================
juce::var McpServer::SuccessResponse (const juce::var& id, const juce::var& result)
{
    auto out = Obj();
    Set (out, "jsonrpc", "2.0");
    Set (out, "id", id);
    Set (out, "result", result);
    return out;
}

juce::var McpServer::ErrorResponse (const juce::var& id, int code, const juce::String& message)
{
    auto error = Obj();
    Set (error, "code", code);
    Set (error, "message", message);

    auto out = Obj();
    Set (out, "jsonrpc", "2.0");
    // 规范：无法确定 id 时用 null（而不是省略）。
    Set (out, "id", id.isVoid() ? juce::var() : id);
    Set (out, "error", error);
    return out;
}

//==============================================================================
juce::var McpServer::HandleToolsCall (const juce::var& id, const juce::var& params)
{
    const auto name = GetString (params, "name").trim();
    if (name.isEmpty())
        return ErrorResponse (id, kInvalidParams,
                              juce::String (u8"tools/call 缺少 name 参数。"));

    const auto arguments = Get (params, "arguments");
    auto payload = _tools.Call (_session, name, arguments);

    const bool ok = GetBool (payload, "ok", false);
    AppLog::Log ("mcp: " + McpToolRegistry::NormaliseName (name) + (ok ? " ok" : " fail")
                 + (ok ? juce::String() : " (" + GetString (payload, "error") + ")"));

    // MCP 的 tools/call 结果形状：content 数组 + isError。
    // 我们把**结构化结果整体**塞进一个 text block（AI 直接读 JSON），
    // 同时给 2025-06-18 起支持的 structuredContent 留一份（老客户端忽略）。
    auto text_block = Obj();
    Set (text_block, "type", "text");
    Set (text_block, "text", ToPrettyText (payload));

    auto content = Arr();
    Push (content, text_block);

    auto result = Obj();
    Set (result, "content", content);
    Set (result, "isError", ! ok);
    Set (result, "structuredContent", payload);
    return SuccessResponse (id, result);
}

//==============================================================================
juce::var McpServer::HandleRequest (const juce::var& request)
{
    // ★ JUCE 的**数组也是一种 DynamicObject**（isObject() 对数组同样返回 true），
    // 所以"是不是 JSON 对象"必须两个一起判：isObject() && ! isArray()。
    // （踩过：只判 isObject() 时，客户端发来一个顶层数组会被当成"没有 method 的
    // 通知"静默吞掉，客户端就一直等不到回包。）
    if (! request.isObject() || request.isArray())
        return ErrorResponse ({}, kInvalidRequest,
                              juce::String (u8"请求必须是一个 JSON 对象。"));

    const bool has_id = Has (request, "id");
    const auto id = Get (request, "id");

    const auto jsonrpc = GetString (request, "jsonrpc");
    const auto method = GetString (request, "method").trim();

    if (method.isEmpty())
    {
        if (! has_id)
            return {};   // 非法通知：规范要求不回包
        return ErrorResponse (id, kInvalidRequest, juce::String (u8"缺少 method。"));
    }

    // 通知（没有 id）：按规范一律不回包。我们只需要记住 initialized。
    if (! has_id)
    {
        if (method == "notifications/initialized")
            _initialised = true;
        return {};
    }

    if (jsonrpc.isNotEmpty() && jsonrpc != "2.0")
        return ErrorResponse (id, kInvalidRequest,
                              juce::String (u8"jsonrpc 必须是 \"2.0\"。"));

    if (method == "initialize")
    {
        const auto params = Get (request, "params");
        // 协议版本协商：客户端报什么就回什么（本服务只用 2024-11-05 之后都有的
        // 那部分能力：initialize / tools/list / tools/call / ping），
        // 客户端没报就用我们的默认值。
        auto version = GetString (params, "protocolVersion").trim();
        if (version.isEmpty())
            version = kDefaultProtocolVersion;
        _client_protocol = version;

        auto tools_cap = Obj();
        Set (tools_cap, "listChanged", false);
        auto capabilities = Obj();
        Set (capabilities, "tools", tools_cap);

        auto server_info = Obj();
        Set (server_info, "name", kServerName);
        Set (server_info, "title", "August DAW");
        Set (server_info, "version", kServerVersion);

        auto result = Obj();
        Set (result, "protocolVersion", version);
        Set (result, "capabilities", capabilities);
        Set (result, "serverInfo", server_info);
        //======================================================================
        // （用户："让别的连上 1313 的 Agent 至少知道怎么使用"）。
        // instructions 是外部 Agent 握手后**第一个**读到的东西，以前只有四句
        // 泛泛的约定，它照样不知道怎么发第一条调用。现在把"最小可运行流程"
        // 和自助工具 server_help 明确写进来 —— 哪怕客户端只把 instructions
        // 塞进 system prompt，也足以让它把这件事做完。
        //======================================================================
        Set (result, "instructions",
             juce::String (u8"August DAW 的本机 MCP 工具服务。握手顺序：initialize → "
                           u8"notifications/initialized（通知不回包）→ tools/call。"
                           u8"**第一次连接请先调 server_help 工具**：它返回连接格式、"
                           u8"可直接照抄的 JSON 示例、推荐工作流、全部工具的动态分组清单与常见坑。"
                           u8"TCP 是本机裸 TCP、一行一条 JSON-RPC（不是 HTTP/SSE），"
                           u8"端口在宿主「MCP」设置里配置（例如 1313）。"
                           u8"工具名用下划线（project_list_tracks），也接受点号写法。"
                           u8"所有 id 都要先用对应的 list 工具查出来再用；"
                           u8"加第三方插件（VST3 / CLAP）后优先 plugin_get_presets + plugin_load_preset 选它自带的预设音色，"
                           u8"再用 plugin_set_param 微调（没有预设才逐个调参数）；"
                           u8"每个工具都是同一套口径：下划线分组（project_ / clip_ / note_ / plugin_ / mix_ / automation_ / transport_ / export_ / analysis_ / web_）；"
                           u8"成功返回 {ok:true,...}，失败返回 {ok:false,error,message}；"
                           u8"参数固定用 track_id / clip_id / note_id / node_id / param_index / start_beat / length_beats / beat / value；"
                           u8"读取类工具不改工程，写入类工具每次调用都是一个可撤销事务；"
                           u8"TCP 活会话禁止 project_load（换工程要走界面）。"));
        return SuccessResponse (id, result);
    }

    if (method == "ping")
        return SuccessResponse (id, Obj());

    if (method == "tools/list")
    {
        auto result = _tools.BuildToolsListJson();
        return SuccessResponse (id, result);
    }

    if (method == "tools/call")
        return HandleToolsCall (id, Get (request, "params"));

    return ErrorResponse (id, kMethodNotFound,
                          juce::String (u8"未实现的方法：") + method);
}

//==============================================================================
juce::String McpServer::HandleLine (const juce::String& line)
{
    const auto trimmed = line.trim();
    if (trimmed.isEmpty())
        return {};

    juce::var parsed;
    const auto status = juce::JSON::parse (trimmed, parsed);
    if (status.failed())
        return juce::JSON::toString (ErrorResponse ({}, kParseError,
                                           juce::String (u8"JSON 解析失败：")
                                                       + status.getErrorMessage()), true);

    const auto response = HandleRequest (parsed);
    if (response.isVoid())
        return {};   // 通知：不回包

    // ★ stdio 的帧格式是"一行一条 JSON-RPC"：这里必须**紧凑输出**
    // （缩进版会把一条消息拆成几十行，客户端按行读 → 解析失败）。
    // 注意：`JSON::toString (v, allOnOneLine)` 的第二个参数是 **true = 单行**。
    return juce::JSON::toString (response, true);
}

//==============================================================================
juce::String McpServer::DispatchOnMessageThread (const juce::String& line)
{
    // 测试直通（见头文件说明）：控制台测试没有消息循环。
    if (_direct_dispatch_for_test)
        return HandleLine (line);

    // 测试与"已在消息线程"的调用走直通（不依赖消息循环活着）。
    if (juce::MessageManager::existsAndIsCurrentThread())
        return HandleLine (line);

    auto promise = std::make_shared<std::promise<juce::String>>();
    auto future = promise->get_future();
    auto alive = _alive;
    McpServer* self = this;

    juce::MessageManager::callAsync ([self, line, promise, alive]
    {
        if (! alive->load())
        {
            promise->set_value ({});
            return;
        }

        juce::String out;
        try
        {
            out = self->HandleLine (line);
        }
        catch (...)
        {
            out = juce::JSON::toString (ErrorResponse ({}, kInternalError,
                                                      juce::String (u8"处理请求时发生内部异常。")), true);
        }
        promise->set_value (out);
    });

    // 超时保护：工具卡住时不能让客户端无限等待（也不要把消息线程等死）。
    // ★ （用户："经常未响应，卡"）：原来固定 30 秒，而 `export_audio` /
    // `analysis_*` / `file_import_audio` / `project_load` 是**离线渲染整个工程**
    // （长曲子轻松几十秒）。30 秒一到就回"超时"，可渲染其实还在跑 ——
    // 客户端看到失败就重试，于是请求越堆越多，界面被一路堵死，表现就是"卡死"。
    // 现在：普通工具 180 秒；重工具（导出/分析/导入/换工程）600 秒。
    const bool heavy = line.contains ("export_") || line.contains ("analysis_")
                       || line.contains ("file_import_audio")
                       || line.contains ("project_load");
    const int timeout_seconds = heavy ? 600 : 180;

    if (future.wait_for (std::chrono::seconds (timeout_seconds)) != std::future_status::ready)
    {
        august::AppLog::Log ("mcp: request TIMEOUT after " + juce::String (timeout_seconds)
                             + "s (heavy=" + juce::String ((int) heavy) + ")");
        return juce::JSON::toString (ErrorResponse ({}, kInternalError,
                                                   juce::String (u8"工具执行超时（")
                                                       + juce::String (timeout_seconds)
                                                       + juce::String (u8" 秒）。导出/分析是离线"
                                                                       u8"渲染整段工程，工程太长就会超；"
                                                                       u8"可先缩短工程或改用命令行模式。")),
                                     true);
    }
    return future.get();
}

//==============================================================================
void McpServer::WriteOut (const juce::String& text)
{
    if (text.isEmpty())
        return;

    // 一条消息一行（MCP stdio 的帧格式）。必须立刻 flush：
    // 客户端是"发一条等一条"，缓冲住就等于死锁。
    std::cout << text.toStdString() << '\n';
    std::cout.flush();
}

int McpServer::RunStdioLoop()
{
    AppLog::Log ("mcp: stdio loop started (" + juce::String (_tools.GetNumTools())
                 + " tools)");

    std::string line;
    while (! _stop.load())
    {
        if (! std::getline (std::cin, line))
            break;   // EOF：客户端关了管道，正常退出

        if (line.empty())
            continue;

        const auto text = juce::String::fromUTF8 (line.c_str(), (int) line.size());
        WriteOut (DispatchOnMessageThread (text));
    }

    AppLog::Log ("mcp: stdio loop finished");
    return 0;
}

} // namespace august::mcp
