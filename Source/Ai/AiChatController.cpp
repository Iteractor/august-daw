#include "AiChatController.h"

#include "AiChatHistory.h"
#include "Mcp/McpJson.h"

namespace august::ai
{

using namespace august::mcp;   // JSON 小工具（Obj / Set / Arr / Push / GetString / GetBool）

//==============================================================================
bool IsToolExcludedFromModel (const juce::String& name)
{
    // 活宿主里换工程会把 MainComponent 持有的窗口/引用全打乱（第 64 轮的同一条约定）。
    const auto normalised = name.trim().toLowerCase().replaceCharacter ('.', '_');
    return normalised == "project_load";
}

std::vector<AiToolSpec> FilterToolsForModel (const std::vector<AiToolSpec>& tools,
                                             bool include_destructive)
{
    std::vector<AiToolSpec> out;
    out.reserve (tools.size());
    for (const auto& tool : tools)
    {
        if (tool.name.isEmpty() || IsToolExcludedFromModel (tool.name))
            continue;
        if (tool.destructive && ! include_destructive)
            continue;
        out.push_back (tool);
    }
    return out;
}

juce::var BuildOpenAiToolsJson (const std::vector<AiToolSpec>& tools, bool include_destructive)
{
    auto array = Arr();
    for (const auto& tool : FilterToolsForModel (tools, include_destructive))
    {
        auto function = Obj();
        Set (function, "name", tool.name);
        Set (function, "description", tool.description);

        // OpenAI 要求 parameters 必须是对象；缺省时给一个"无参数"的合法 schema。
        auto parameters = tool.parameters;
        if (! parameters.isObject() || parameters.isArray())
        {
            parameters = Obj();
            Set (parameters, "type", "object");
            Set (parameters, "properties", Obj());
        }
        Set (function, "parameters", parameters);

        auto entry = Obj();
        Set (entry, "type", "function");
        Set (entry, "function", function);
        Push (array, entry);
    }
    return array;
}

//==============================================================================
void AiChatController::Configure (PostFn post, ToolsFn tools, CallFn call,
                                  ContextFn context, EventFn event)
{
    _post = std::move (post);
    _tools = std::move (tools);
    _call = std::move (call);
    _context = std::move (context);
    _event = std::move (event);
}

//==============================================================================
void AiChatController::ResetHistory()
{
    Cancel();
    _messages.clearQuick();
    _tool_round = 0;
}

void AiChatController::RestoreHistory (const juce::Array<juce::var>& messages)
{
    Cancel();
    _messages = messages;
    TrimHistory (_messages, 200, kMaxToolResultChars);
    _tool_round = 0;
    _busy = false;
}

void AiChatController::Cancel()
{
    if (_job != nullptr)
        _job->cancelled.store (true);
    _job.reset();

    if (_busy)
    {
        _busy = false;
        Emit ({ EventType::kBusyChanged, juce::String (u8"已停止"), {}, false });
    }
}

//==============================================================================
juce::String AiChatController::BuildSystemPrompt() const
{
    juce::String prompt;
    if (_system_prompt.isNotEmpty())
    {
        prompt = _system_prompt;
    }
    else
    {
        prompt =
            juce::String (u8"你是 August（一个 Windows 桌面 DAW 宿主）内置的 AI 助手。\n"
                          u8"你可以通过工具**直接读写用户当前打开的工程**。请遵守：\n"
                          u8"1. 需要轨道/片段/音符/节点的 id 时，先用对应的 list 工具查出来，不要猜。\n"
                          u8"2. 一次只做一件明确的事；工具返回后，用一两句话说明结果（中文）。\n"
                          u8"3. 不要编造工具没有返回的数据；工具报错就如实说明并给出下一步。\n"
                          u8"4. 删除类工具默认不可用。用户要删除时，请让他在「AI 助手 → 设置」里"
                          u8"打开「允许删除类操作」，不要反复重试。\n"
                          u8"5. 导出/分析这类重动作可能花几秒到几十秒，调用前先说一句在做什么。\n"
                          u8"6. 插件：用户问「有什么插件 / 换个合成器 / 加个混响」时，先 plugin_list_installed"
                          u8"（可用 query / instrument_only 过滤）；加载用 plugin_add_to_track"
                          u8"（path 或 name；乐器插件只能加到乐器轨，效果器默认自动接线）。"
                          u8"要调插件参数：先 plugin_get_params 找 index（大插件先 query），"
                          u8"再 plugin_set_param 写 0..1；拿不准参数名时先 get_params。"
                          u8"加载/接线后可 mix_get_graph 核对节点与连线。\n"
                          u8"7. 你操作的是**用户眼前这个工程**，不要要求换工程。\n"
                          u8"8. 独立作曲：用户只给风格/长度时，自己把整首做完，不要每一步都问："
                          u8"定 BPM/拍号 → 建鼓/贝斯/和弦/旋律轨（乐器优先用插件库里的 VSTi）→"
                          u8"写 4~8 小节动机（一次 notes_add_many 写一批）→ 用 clip_duplicate 复制成段落"
                          u8"（主歌/副歌）→ 调音量/声像/插件参数 → export_audio → 用 analysis_* 检查响度/削顶。"
                          u8"只在删除、覆盖用户已有内容、或需要用户提供外部素材时才停下来问。\n"
                          //--------------------------------------------------------------------------
                          // 第 67 轮（用户："让它可以联网搜索 / 它可能有点傻傻的"）：
                          // 联网纪律 + 反死循环。都是"工具调用"这一层最容易翻车的地方。
                          //--------------------------------------------------------------------------
                          u8"9. **联网**：工具里有 web_search / web_fetch（走 DeepSeek 官方搜索）。\n"
                          u8"   · 只要涉及**时效**（新闻、价格、版本、比赛、\"最近/今年/最新\"）"
                          u8"或你自己不确定的事实，**先 web_search 再回答**，绝不用训练数据猜；\n"
                          u8"   · query 用**关键词**（≤128 字），可用 site: / lang:zh / after:2025 等语法；"
                          u8"问题很短时把原话放进 ori_question；\n"
                          u8"   · 先要 5~10 条看 snippet/summary；**只对最相关的 1~2 条**用 web_fetch 读正文，"
                          u8"不要对列表里每条都 fetch；\n"
                          u8"   · 回答里**给出 URL**，并说明信息来源的时间；搜不到就直说搜不到，别编。\n"
                          u8"10. **别陷入死循环**：同一个工具**同样的参数**连续失败两次，就停下来，"
                          u8"换做法（换个查询、换参数、或直接问用户），不要第三次重试；\n"
                          u8"   超时/限流（rate_limited）时不要立刻重试，先告诉用户在等什么。\n"
                          u8"11. 工具结果是 JSON 文本；**不要把长结果整段贴回给用户**，"
                          u8"只摘取与问题相关的部分（用户要的是结论，不是日志）。\n"
                          //--------------------------------------------------------------------------
                          // 第 155 轮（用户："让 AI 学会用内置插件"）：
                          // 内置节点不依赖任何插件文件，是最稳的路径，AI 必须先想到它们。
                          // 完整参数表在 docs/AI-内置插件手册.md（说明书里也有引用）。
                          //--------------------------------------------------------------------------
                          u8"12. **优先用内置节点**（August 自带，不需要装任何插件）：\n"
                          u8"   · 内置乐器：3x Osc（mix_add_node type=osc3）、采样器（sampler）、"
                          u8"SF2（sf2）。乐器类节点会**替换该轨现有乐器**并沿用原来的接线位置；\n"
                          u8"   · 内置效果：eq / compressor / reverb / limiter / pitch / hold_ms / hold_beats / "
                          u8"midi_transpose / meter / probe —— mix_add_node 默认自动串到「推子/输出」之前，"
                          u8"加完就能听；\n"
                          u8"   · mix_add_node 返回 **params 表**（index / min / max / default / unit），"
                          u8"接着用 mix_set_param 写**物理值**（dB、Hz、ms、半音…不是 0..1）；\n"
                          u8"   · 3x Osc 下标固定：0/3/6=三路波形（0 正弦 1 三角 2 锯齿 3 方波 4 噪声），"
                          u8"1/4/7=音量，2/5/8=半音，9..12=ADSR，13=总增益；"
                          u8"EQ 6 个参数（低架/中峰/高架 增益与频率 + Q）、压缩 6 个、混响 5 个；\n"
                          u8"   · 采样器 / SF2 还要选文件或音色库，**这一步必须让用户在节点卡上右键选**，"
                          u8"工具代不了；\n"
                          u8"   · 只有需要「插件级音色」（Vital / Serum 之类）时才走 plugin_* 工具链。\n");
    }

    if (_context)
    {
        const auto context = TruncateText (_context(), 4000);
        if (context.isNotEmpty())
            prompt += juce::String (u8"\n当前工程快照：\n") + context;
    }
    return prompt;
}

//==============================================================================
juce::var AiChatController::BuildRequestJson() const
{
    auto messages = Arr();
    Push (messages, BuildChatMessage ("system", BuildSystemPrompt()));
    for (const auto& message : _messages)
        Push (messages, message);

    auto root = Obj();
    Set (root, "model", _model);
    Set (root, "messages", messages);
    Set (root, "stream", false);

    const auto tools = BuildOpenAiToolsJson (_tools ? _tools() : std::vector<AiToolSpec>(),
                                             _include_destructive);
    if (tools.isArray() && tools.size() > 0)
    {
        Set (root, "tools", tools);
        Set (root, "tool_choice", "auto");
    }
    return root;
}

//==============================================================================
juce::var AiChatController::ParseToolArguments (const juce::String& arguments_json)
{
    const auto text = arguments_json.trim();
    if (text.isEmpty())
        return Obj();

    juce::var parsed;
    if (juce::JSON::parse (text, parsed).failed())
        return Obj();
    if (! parsed.isObject() || parsed.isArray())
        return Obj();
    return parsed;
}

//==============================================================================
void AiChatController::Emit (Event event) const
{
    if (_event)
        _event (event);
}

void AiChatController::FinishTurn (const juce::String& error_text)
{
    if (error_text.isNotEmpty())
        Emit ({ EventType::kError, error_text, {}, false });

    _busy = false;
    _job.reset();
    _tool_round = 0;
    Emit ({ EventType::kBusyChanged, {}, {}, false });
}

//==============================================================================
void AiChatController::SendUserMessage (const juce::String& text)
{
    const auto trimmed = text.trim();
    if (trimmed.isEmpty() || _busy)
        return;

    if (_endpoint.isEmpty())
    {
        FinishTurn (juce::String (u8"还没有配置 AI 服务地址。点右上角「设置」填服务地址、"
                                   u8"API Key（本地 Ollama 可留空）和模型名。"));
        return;
    }

    Emit ({ EventType::kUserMessage, trimmed, {}, true });

    _messages.add (BuildChatMessage ("user", trimmed));
    _tool_round = 0;
    PostNext();
}

void AiChatController::PostNext()
{
    if (_post == nullptr)
    {
        FinishTurn (juce::String (u8"内部错误：没有网络发送器。"));
        return;
    }

    auto job = std::make_shared<Job>();
    _job = job;

    if (! _busy)
    {
        _busy = true;
        Emit ({ EventType::kBusyChanged, {}, {}, true });
    }

    // 上下文有界：40 轮工具调用 + 大段 tool 结果很容易把模型上下文撑爆。
    TrimHistory (_messages, kMaxContextMessages, kMaxToolResultChars);

    const auto body = juce::JSON::toString (BuildRequestJson(), true);

    // PostFn 的契约：body 在工作线程发送；on_done 必须回到**消息线程**。
    // 这里用 shared_from_this 不适用（本类可能被窗口析构），所以窗口侧用
    // SafePointer 兜底；控制器自身通过 job 代际检查抵御迟到回调。
    _post (body, [this, job] (const ChatHttpResponse& response)
    {
        HandleResponse (job, response);
    });
}

void AiChatController::HandleResponse (const std::shared_ptr<Job>& job,
                                       const ChatHttpResponse& response)
{
    // 迟到的回调 / 已被取消的请求：直接丢弃（不能拿它改当前对话）。
    if (job == nullptr || job != _job || job->cancelled.load())
        return;

    _job.reset();

    const auto reply = ParseChatCompletion (response);
    if (! reply.ok)
    {
        FinishTurn (reply.error.isNotEmpty() ? reply.error
                                             : juce::String (u8"请求失败（未知原因）。"));
        return;
    }

    HandleReply (reply);
}

void AiChatController::HandleReply (const ChatReply& reply)
{
    if (reply.assistant_message.isObject())
        _messages.add (reply.assistant_message);

    if (reply.content.isNotEmpty())
        Emit ({ EventType::kAssistantMessage, reply.content, {}, true });

    if (reply.tool_calls.empty())
    {
        if (reply.content.isEmpty())
            FinishTurn (juce::String (u8"模型没有给出可显示的回复。"));
        else
            FinishTurn();
        return;
    }

    if (_tool_round >= kMaxToolRounds)
    {
        FinishTurn (juce::String (u8"工具调用次数超过上限（")
                    + juce::String (kMaxToolRounds)
                    + juce::String (u8" 轮）。已停止，避免无休止执行。"));
        return;
    }

    ++_tool_round;

    auto tools = _tools ? _tools() : std::vector<AiToolSpec>();

    for (const auto& call : reply.tool_calls)
    {
        const auto arguments = ParseToolArguments (call.arguments_json);
        Emit ({ EventType::kToolStarted, OneLinePreview (call.arguments_json, 160),
                call.name, true });

        juce::var result;
        if (_call != nullptr)
        {
            try
            {
                result = _call (call.name, arguments);
            }
            catch (const std::exception& e)
            {
                result = Obj();
                Set (result, "ok", false);
                Set (result, "error", "internal");
                Set (result, "message", juce::String (u8"工具执行异常：") + juce::String (e.what()));
            }
            catch (...)
            {
                result = Obj();
                Set (result, "ok", false);
                Set (result, "error", "internal");
                Set (result, "message", juce::String (u8"工具执行异常（未知类型）。"));
            }
        }
        else
        {
            result = Obj();
            Set (result, "ok", false);
            Set (result, "error", "no_executor");
            Set (result, "message", juce::String (u8"当前没有接上工具执行器。"));
        }

        const bool ok = GetBool (result, "ok", false);
        const auto text = juce::JSON::toString (result, false);
        Emit ({ EventType::kToolFinished, OneLinePreview (text, 240), call.name, ok });

        // 工具结果原样回填（截断保护：一个 list_notes 可能几十 KB，全塞回去会
        // 把上下文窗口瞬间打满，反而让模型失去判断力）。
        auto tool_message = Obj();
        Set (tool_message, "role", "tool");
        Set (tool_message, "tool_call_id", call.id);
        Set (tool_message, "content", TruncateText (text, kMaxToolResultChars));
        _messages.add (tool_message);
    }

    // 让模型看到工具结果后继续（它可能再调工具，也可能给最终答复）。
    PostNext();
}

} // namespace august::ai
