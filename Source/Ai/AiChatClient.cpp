#include "AiChatClient.h"

#include "Mcp/McpJson.h"

namespace august::ai
{

using namespace august::mcp;   // Obj / Set / Get / Arr / Push / GetString ...（纯 JSON 小工具）

juce::String BuildChatEndpoint (const juce::String& base_url)
{
    auto url = base_url.trim();
    while (url.endsWithChar ('/'))
        url = url.dropLastCharacters (1);
    if (url.isEmpty())
        return {};

    if (url.containsIgnoreCase ("/chat/completions"))
        return url;

    // 默认走 /v1：OpenAI 兼容服务（DeepSeek / OpenAI / Moonshot / Ollama / LM Studio）
    // 都把接口挂在 /v1 下。用户填了别的版本号（如 /v2）就尊重它。
    if (! url.containsIgnoreCase ("/v1") && ! url.containsIgnoreCase ("/v2")
        && ! url.containsIgnoreCase ("/openai"))
        url += "/v1";

    return url + "/chat/completions";
}

//==============================================================================
ChatHttpResponse PostChatCompletion (const juce::String& endpoint,
                                     const juce::String& api_key,
                                     const juce::String& body_json,
                                     int timeout_ms)
{
    ChatHttpResponse out;

    const juce::URL url (endpoint);
    if (! url.isWellFormed())
    {
        out.error = juce::String (u8"服务地址不合法：") + endpoint
                    + juce::String (u8"（应形如 https://api.deepseek.com/v1）");
        return out;
    }

    juce::String headers = "Content-Type: application/json\r\n"
                           "Accept: application/json\r\n";
    if (api_key.isNotEmpty())
        headers += "Authorization: Bearer " + api_key + "\r\n";

    int status_code = 0;

    try
    {
        auto options = juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                           .withConnectionTimeoutMs (juce::jmax (5000, timeout_ms))
                           .withNumRedirectsToFollow (3)
                           .withExtraHeaders (headers)
                           .withStatusCode (&status_code);

        std::unique_ptr<juce::InputStream> stream (url.withPOSTData (body_json)
                                                       .createInputStream (options));

        out.status_code = status_code;

        if (stream == nullptr && status_code >= 200 && status_code < 300)
        {
            // 少数情况下 WinInet 已经把响应读走：再试一次"只拿状态码"的请求代价太高，
            // 直接按失败上报（用户看到的是一条明确的错误，而不是无限等待）。
            out.error = juce::String (u8"网络请求失败（没有拿到响应体）。请检查网络 / 代理 / 服务地址。");
            return out;
        }

        if (stream == nullptr)
        {
            out.error = juce::String (u8"网络请求失败（HTTP ") + juce::String (status_code)
                        + juce::String (u8"）。请检查网络 / 代理 / 服务地址。");
            return out;
        }

        out.body = stream->readEntireStreamAsString();
        out.transport_ok = true;
        return out;
    }
    catch (const std::exception& e)
    {
        out.status_code = status_code;
        out.error = juce::String (u8"网络请求异常：") + juce::String (e.what());
        return out;
    }
    catch (...)
    {
        out.status_code = status_code;
        out.error = juce::String (u8"网络请求异常（未知类型）。");
        return out;
    }
}

//==============================================================================
ChatReply ParseChatCompletion (const ChatHttpResponse& response)
{
    ChatReply reply;

    if (! response.transport_ok)
    {
        reply.error = response.error.isNotEmpty()
                          ? response.error
                          : juce::String (u8"网络请求失败（未知原因）。");
        return reply;
    }

    if (response.status_code < 200 || response.status_code >= 300)
    {
        // 错误响应体通常长这样：{"error":{"message":"...","type":"..."}}
        juce::String detail;
        juce::var parsed_error;
        if (! juce::JSON::parse (response.body, parsed_error).failed())
        {
            const auto error = Get (parsed_error, "error");
            detail = GetString (error, "message");
            if (detail.isEmpty())
                detail = GetString (parsed_error, "message");
        }
        if (detail.isEmpty())
            detail = TruncateText (response.body, 400);

        reply.error = juce::String (u8"服务返回 HTTP ") + juce::String (response.status_code)
                      + (detail.isNotEmpty() ? juce::String (u8"：") + detail : juce::String());
        return reply;
    }

    juce::var parsed;
    const auto parse_result = juce::JSON::parse (response.body, parsed);
    if (parse_result.failed())
    {
        reply.error = juce::String (u8"响应不是合法 JSON：") + parse_result.getErrorMessage();
        return reply;
    }
    if (! parsed.isObject() || parsed.isArray())
    {
        reply.error = juce::String (u8"响应不是 JSON 对象（可能地址填成了别的接口）。");
        return reply;
    }

    // 个别服务即使 HTTP 200 也会把错误放在 error 字段里。
    const auto error = Get (parsed, "error");
    if (error.isObject() && ! error.isArray())
    {
        reply.error = juce::String (u8"服务报错：") + GetString (error, "message", "unknown");
        return reply;
    }

    const auto choices = Get (parsed, "choices");
    if (! choices.isArray() || choices.size() == 0)
    {
        reply.error = juce::String (u8"响应里没有 choices（地址/模型可能不对）：")
                      + TruncateText (response.body, 300);
        return reply;
    }

    const auto choice = choices[0];
    const auto message = Get (choice, "message");
    if (! message.isObject() || message.isArray())
    {
        reply.error = juce::String (u8"响应里没有 message 对象。");
        return reply;
    }

    reply.assistant_message = message;
    reply.finish_reason = GetString (choice, "finish_reason");

    // content 可能是 null（只调用工具、不说话的回合）。
    const auto content = Get (message, "content");
    if (content.isString())
        reply.content = content.toString();
    else if (! content.isVoid() && ! content.isUndefined())
        reply.content = content.toString();

    // tool_calls：数组，每项 {id, type:"function", function:{name, arguments}}
    const auto tool_calls = Get (message, "tool_calls");
    if (tool_calls.isArray())
    {
        for (int i = 0; i < tool_calls.size(); ++i)
        {
            const auto call = tool_calls[i];
            const auto function = Get (call, "function");
            AiToolCall parsed_call;
            parsed_call.id = GetString (call, "id");
            parsed_call.name = GetString (function, "name").trim();
            const auto arguments = Get (function, "arguments");
            if (arguments.isString())
                parsed_call.arguments_json = arguments.toString();
            else if (! arguments.isVoid() && ! arguments.isUndefined())
                parsed_call.arguments_json = juce::JSON::toString (arguments, true);

            if (parsed_call.name.isEmpty())
                continue;
            if (parsed_call.id.isEmpty())
                parsed_call.id = "call_" + juce::String (i + 1);
            reply.tool_calls.push_back (std::move (parsed_call));
        }
    }

    if (reply.content.isEmpty() && reply.tool_calls.empty())
    {
        reply.error = juce::String (u8"模型没有返回内容")
                      + (reply.finish_reason.isNotEmpty()
                             ? juce::String (u8"（finish_reason=") + reply.finish_reason + "）"
                             : juce::String());
        return reply;
    }

    reply.ok = true;
    return reply;
}

//==============================================================================
juce::var BuildChatMessage (const juce::String& role, const juce::String& content)
{
    auto message = Obj();
    Set (message, "role", role);
    Set (message, "content", content);
    return message;
}

juce::var BuildChatMessage (const juce::String& role, const juce::var& content)
{
    auto message = Obj();
    Set (message, "role", role);
    Set (message, "content", content);
    return message;
}

juce::String TruncateText (const juce::String& text, int max_chars)
{
    if (max_chars <= 0 || text.length() <= max_chars)
        return text;
    return text.substring (0, max_chars)
           + juce::String (u8"…（已截断，原文 ") + juce::String (text.length())
           + juce::String (u8" 字符）");
}

juce::String OneLinePreview (const juce::String& text, int max_chars)
{
    auto line = text.replace ("\r", " ").replace ("\n", " ").replace ("\t", " ");
    while (line.contains ("  "))
        line = line.replace ("  ", " ");
    line = line.trim();
    if (max_chars > 0 && line.length() > max_chars)
        line = line.substring (0, max_chars) + juce::String (u8"…");
    return line;
}

} // namespace august::ai
