#include "McpTools.h"

#include "McpJson.h"
#include "McpToolRegistry.h"

//==============================================================================
// 第 67 轮（用户："我使用 deepseekAPI，让它可以联网搜索"）：
// **联网搜索 / 读网页**。
//
// 关键事实（第 67 轮核实）：
//   · DeepSeek **网页版**有联网开关，但 **API 本身不带联网** —— 用 API 自建的应用
//     问"今天大盘多少点"，模型只能拿训练数据编。
//   · DeepSeek 已经出了**官方的 Search / Fetch 两个工具端点**（与 chat 共用同一个
//     Bearer Key，5 元 / 千次成功请求，5 QPS）：
//        POST <base>/tools/search   { "query": "...", "max_results": 10 }
//        POST <base>/tools/fetch    { "url": "https://..." }
//     返回结构化结果（title / url / snippet / summary / date / rank / authority），
//     fetch 直接把网页转成 Markdown。
//   所以**不需要第三方搜索 API**（Tavily 之类中文时效差，还要跨境部署）。
//
// 设计要点（都来自"工具调用踩坑"的通行经验）：
//   · **返回必须短**：把网页正文/搜索结果原样塞回模型会挤爆上下文 —— 这里结果只留
//     title/url/snippet（+可选 summary），网页正文截断到 8000 字符。
//   · **工具要"语义化"**：给 AI 的是 `web_search(query)`，而不是"你自己拼 URL"。
//   · **失败要可读**：没有 Key / 网络失败 / 429 限流，分别给不同错误码 + 中文原因，
//     模型看到之后能自己改正（换关键词、别再重试）。
//   · **不配置就不注册**：没填 API Key 时这两个工具不出现，避免模型反复调用然后失败。
//==============================================================================

#include "AppLog.h"
#include "AppSettings.h"

#include <memory>

namespace august::mcp
{

namespace
{

juce::var Schema (juce::var properties)
{
    auto s = Obj();
    Set (s, "type", "object");
    Set (s, "properties", (properties.isObject() && ! properties.isArray()) ? properties : Obj());
    Set (s, "additionalProperties", true);
    return s;
}

juce::var Prop (const juce::String& type, const juce::String& description)
{
    auto p = Obj();
    Set (p, "type", type);
    Set (p, "description", description);
    return p;
}

juce::var WithRequired (juce::var schema, std::initializer_list<const char*> names)
{
    auto arr = Arr();
    for (const auto* name : names)
        Push (arr, name);
    Set (schema, "required", arr);
    return schema;
}

// base_url 形如 `https://api.deepseek.com/v1` → 拼出工具端点。
// 用户若把 base 写成 `.../v1/` 或带 `/chat/completions`，这里都兜住。
juce::String ToolEndpoint (const juce::String& tool_name)
{
    auto base = GetAiBaseUrlSetting().trim();
    while (base.endsWithChar ('/'))
        base = base.dropLastCharacters (1);
    if (base.endsWithIgnoreCase ("/chat/completions"))
        base = base.upToLastOccurrenceOf ("/chat/completions", false, true);
    if (! base.endsWithIgnoreCase ("/v1") && ! base.containsIgnoreCase ("/v1/"))
        base << "/v1";
    return base + "/tools/" + tool_name;
}

// 同步 POST（工具本身就要求同步返回）。超时 15 秒 —— 搜索不该等更久。
// 返回：ok / error(机器码) / message(中文) / body(解析后的 var)
struct HttpResult
{
    bool ok = false;
    int status = 0;
    juce::String error;
    juce::String message;
    juce::var body;
};

HttpResult PostJson (const juce::String& url, const juce::String& api_key, const juce::var& payload)
{
    HttpResult out;

    juce::URL u (url);
    u = u.withPOSTData (juce::JSON::toString (payload, true));

    const juce::String headers =
        "Content-Type: application/json\r\n"
        "Authorization: Bearer " + api_key + "\r\n";

    int status = 0;
    auto stream = std::unique_ptr<juce::InputStream> (
        u.createInputStream (
            juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inPostData)
                .withExtraHeaders (headers)
                .withConnectionTimeoutMs (15000)
                .withStatusCode (&status)));

    out.status = status;

    if (stream == nullptr)
    {
        out.error = "network_error";
        out.message = juce::String (u8"连不上 ") + url
                      + juce::String (u8"（网络/代理/防火墙）。可先用浏览器确认该地址可达。");
        return out;
    }

    const auto text = stream->readEntireStreamAsString();

    if (status == 401 || status == 403)
    {
        out.error = "unauthorized";
        out.message = juce::String (u8"API Key 无效或没权限（HTTP ") + juce::String (status)
                      + juce::String (u8"）。请到 设置 → AI 里检查 Key。");
        return out;
    }
    if (status == 429)
    {
        out.error = "rate_limited";
        out.message = juce::String (u8"被限流了（HTTP 429）。搜索端点限 5 次/秒，"
                                    u8"稍等一下再试，别连续重试。");
        return out;
    }
    if (status < 200 || status >= 300)
    {
        out.error = "http_error";
        out.message = juce::String (u8"服务返回 HTTP ") + juce::String (status)
                      + juce::String (u8"：") + text.substring (0, 300);
        return out;
    }

    const auto parsed = juce::JSON::parse (text);
    if (parsed.isVoid())
    {
        out.error = "bad_response";
        out.message = juce::String (u8"返回的不是 JSON：") + text.substring (0, 300);
        return out;
    }

    out.ok = true;
    out.body = parsed;
    return out;
}

juce::String RequireApiKey()
{
    const auto key = GetAiApiKeySetting().trim();
    if (key.isEmpty())
        Fail ("no_api_key",
              juce::String (u8"还没有配置 AI 的 API Key，联网搜索用不了。"
                              u8"请到 设置 → AI 里填入 DeepSeek 的 Key"
                              u8"（或用环境变量 DEEPSEEK_API_KEY）。"));
    return key;
}

} // namespace

//==============================================================================
void RegisterWebTools (McpToolRegistry& registry)
{
    // 没有 Key 就不注册：否则模型会反复调一个必然失败的工具，浪费一整轮推理。
    if (GetAiApiKeySetting().trim().isEmpty())
    {
        AppLog::Log ("mcp: web tools not registered (no API key configured)");
        return;
    }

    //--------------------------------------------------------------------------
    // 联网搜索
    //--------------------------------------------------------------------------
    registry.Add ({
        "web_search",
        juce::String (u8"**联网搜索**（实时网页结果）。用户问新闻、实时价格、"
                        u8"「最近/最新/今年有什么」、或任何你不确定的事实，先搜再答。"
                        u8"不要用训练数据猜时效性问题。"
                        u8"返回 results[]：title / url / snippet / summary / date / site / score；"
                        u8"summary 是给你读的长摘要（600~800 字），snippet 只适合展示。"
                        u8"需要整篇正文时再调 web_fetch（别对每条都 fetch）。"
                        u8"查国内中文内容时，query 里可直接用 site: 限定域名（如 site:bilibili.com）。"),
        WithRequired (Schema ([]
        {
            auto props = Obj();
            Set (props, "query", Prop ("string",
                                       juce::String (u8"搜索词（≤128 字）。用关键词，不要整段自然语言。"
                                                       u8"支持 site: / -site: / \"精确短语\" / after: 等语法。")));
            Set (props, "count", Prop ("integer",
                                       juce::String (u8"返回条数 1..50，默认 8。"
                                                       u8"只想要个大概就给 5，要多方核对给 10~20（默认字段名是 count）。")));
            Set (props, "ori_question", Prop ("string",
                                              juce::String (u8"（可选）用户的原始问题，≤128 字。"
                                                              u8"搜索词很短时带上它，能显著改善搜索意图的把握。")));
            return props;
        }()), { "query" }),
        true, false,
        [] (McpSession&, const juce::var& args) -> juce::var
        {
            const auto key = RequireApiKey();

            const auto query = GetString (args, "query").trim();
            if (query.isEmpty())
                Fail ("bad_argument", juce::String (u8"query 不能为空。"));

            // ★ 官方字段名是 **count**（不是 max_results）。未知字段会被服务端**静默忽略**，
            //   所以写错名字不会报错、只是永远拿默认 10 条 —— 那种 bug 最难查。
            //   这里同时接受老名字 max_results（模型/提示词里可能还这么写）。
            const int count = juce::jlimit (1, 50,
                                            GetInt (args, "count",
                                                    GetInt (args, "max_results", 8)));

            auto payload = Obj();
            Set (payload, "query", query.substring (0, 128));
            Set (payload, "count", count);
            // 把用户的原始问题也带上：官方说这有助于理解搜索意图（≤128 字）。
            const auto ori = GetString (args, "ori_question").trim();
            if (ori.isNotEmpty())
                Set (payload, "ori_question", ori.substring (0, 128));
            // 正文默认不取（省钱省上下文）；要正文就让模型改用 web_fetch 单页读。
            Set (payload, "need_content", false);

            const auto http = PostJson (ToolEndpoint ("search"), key, payload);
            if (! http.ok)
                Fail (http.error, http.message);

            // 结果字段名做**防御式**读取：官方是 results[]，万一改了名也不至于全空。
            juce::var list;
            for (const auto* key_name : { "results", "data", "items" })
            {
                const auto candidate = Get (http.body, key_name);
                if (candidate.isArray())
                {
                    list = candidate;
                    break;
                }
            }

            auto out = Ok();
            Set (out, "query", query);

            if (! list.isArray())
            {
                Set (out, "results", Arr());
                Set (out, "count", 0);
                Set (out, "message",
                     juce::String (u8"接口没返回 results[]。原始响应（前 500 字）：")
                         + juce::JSON::toString (http.body, true).substring (0, 500));
                return out;
            }

            auto rows = Arr();
            int n = 0;
            for (const auto& item : *list.getArray())
            {
                if (n >= count)
                    break;

                auto row = Obj();
                Set (row, "title", GetString (item, "title"));
                Set (row, "url", GetString (item, "url"));
                Set (row, "snippet", GetString (item, "snippet"));

                // ★ summary 是官方专门「给模型读」的长摘要（600~800 字），比 snippet 有用；
                //   但一条 800 字 × 10 条会把上下文吃掉一半 —— 截到 400 字。
                auto summary = GetString (item, "summary");
                if (summary.isNotEmpty())
                    Set (row, "summary", summary.substring (0, 400));

                const auto date = GetString (item, "date");
                if (date.isNotEmpty())
                    Set (row, "date", date.substring (0, 10));   // 只要日期，不要时分秒
                const auto site = GetString (item, "site_name");
                if (site.isNotEmpty())
                    Set (row, "site", site);

                // 权威度 ≥3 = 极权威；排序分 ≥1.5 = 优质（官方定义）。
                const double score = GetDouble (item, "rerank_score", 0.0);
                if (score > 0.0)
                    Set (row, "score", juce::roundToInt (score * 10.0) / 10.0);
                Push (rows, row);
                ++n;
            }

            Set (out, "results", rows);
            Set (out, "count", n);
            if (n == 0)
                Set (out, "message",
                     juce::String (u8"没有搜到结果：换个关键词（更短、更具体），"
                                     u8"或去掉 site: 限制再试一次。"));
            return out;
        } });

    //--------------------------------------------------------------------------
    // 读整页（搜索结果里的 snippet 不够时用）
    //--------------------------------------------------------------------------
    registry.Add ({
        "web_fetch",
        juce::String (u8"把**一个网页**读成 Markdown 正文（最多返回 8000 字，超出截断）。"
                        u8"只在 web_search 的 snippet 不够用时调用，别对列表里每一条都 fetch。"
                        u8"被墙/需要登录/纯前端渲染的页面会失败 —— 那就只能靠 snippet。"),
        WithRequired (Schema ([]
        {
            auto props = Obj();
            Set (props, "url", Prop ("string",
                                     juce::String (u8"完整 http/https 链接（一般是 web_search 返回的 url）。")));
            return props;
        }()), { "url" }),
        true, false,
        [] (McpSession&, const juce::var& args) -> juce::var
        {
            const auto key = RequireApiKey();

            auto url = GetString (args, "url").trim();
            if (url.isEmpty())
                Fail ("bad_argument", juce::String (u8"url 不能为空。"));
            if (! url.startsWithIgnoreCase ("http://") && ! url.startsWithIgnoreCase ("https://"))
                Fail ("bad_argument", juce::String (u8"url 必须是 http/https 开头的完整链接。"));

            auto payload = Obj();
            Set (payload, "url", url);

            const auto http = PostJson (ToolEndpoint ("fetch"), key, payload);
            if (! http.ok)
                Fail (http.error, http.message);

            auto title = GetString (http.body, "title");
            auto markdown = GetString (http.body, "markdown");
            if (markdown.isEmpty())
                markdown = GetString (http.body, "content");
            if (markdown.isEmpty())
                markdown = GetString (http.body, "text");

            if (markdown.isEmpty())
                Fail ("empty_page",
                      juce::String (u8"这个页面没取到正文（可能要登录、被反爬、或纯 JS 渲染）。"
                                      u8"改用 web_search 多找两个来源对比。"));

            auto out = Ok();
            Set (out, "url", url);
            Set (out, "title", title);

            constexpr int kMaxChars = 8000;
            const bool truncated = markdown.length() > kMaxChars;
            Set (out, "text", truncated ? markdown.substring (0, kMaxChars) : markdown);
            Set (out, "truncated", truncated);
            if (truncated)
                Set (out, "message",
                     juce::String (u8"正文超过 8000 字，已截断。需要后半段就换一个更具体的问题再搜。"));
            return out;
        } });

    AppLog::Log ("mcp: web tools registered (web_search / web_fetch)");
}

} // namespace august::mcp
