#include "McpToolRegistry.h"

#include "McpSession.h"

namespace august::mcp
{

//==============================================================================
juce::String McpToolRegistry::NormaliseName (const juce::String& name)
{
    // 冒号/斜杠也归一：有些客户端会自己重写工具名（把 `.` 换成 `-` 之类）。
    return name.trim().toLowerCase().replaceCharacter ('.', '_');
}

void McpToolRegistry::Add (McpTool tool)
{
    jassert (tool.name.isNotEmpty());
    jassert (tool.run != nullptr);

    tool.name = NormaliseName (tool.name);
    for (auto& existing : _tools)
    {
        if (existing.name == tool.name)
        {
            // 重名 = 覆盖（注册时的笔误不该让整个服务起不来）。
            existing = std::move (tool);
            return;
        }
    }
    _tools.push_back (std::move (tool));
}

const McpTool* McpToolRegistry::Find (const juce::String& name) const noexcept
{
    const auto key = NormaliseName (name);
    for (const auto& tool : _tools)
        if (tool.name == key)
            return &tool;
    return nullptr;
}

juce::var McpToolRegistry::BuildToolsListJson() const
{
    auto tools = Arr();
    for (const auto& tool : _tools)
    {
        auto entry = Obj();
        Set (entry, "name", tool.name);
        Set (entry, "description", tool.description);
        Set (entry, "inputSchema", tool.input_schema);
        // annotations 是 MCP 规范里的可选提示，客户端用它在"执行前确认"上做区分。
        auto annotations = Obj();
        Set (annotations, "readOnlyHint", tool.read_only);
        Set (annotations, "destructiveHint", tool.destructive);
        Set (entry, "annotations", annotations);
        Push (tools, entry);
    }

    auto result = Obj();
    Set (result, "tools", tools);
    return result;
}

juce::var McpToolRegistry::Call (McpSession& session,
                                 const juce::String& name,
                                 const juce::var& arguments)
{
    const auto* tool = Find (name);
    if (tool == nullptr)
    {
        auto fail = Obj();
        Set (fail, "ok", false);
        Set (fail, "error", "unknown_tool");
        Set (fail, "message",
             juce::String (u8"没有这个工具：") + name + juce::String (u8"。用 tools/list 看不明白的清单。"));
        return fail;
    }

    const juce::var args = (arguments.isObject() && ! arguments.isArray()) ? arguments : Obj();

    session.NoteCall();

    //--------------------------------------------------------------------------
    // 第 61 轮：一次工具调用 = **一个 undo 事务**。
    //
    //   · 调用前 beginNewTransaction("MCP: xxx") —— 期间所有模型修改归到这一步；
    //   · 失败时 undoCurrentTransactionOnly() 把这半截撤掉（不留"改了一半"）；
    //   · 成功时结果里带 "undo" 名字，用户 Ctrl+Z 就退回这一整步。
    //
    // 只对 undoable 的工具做（只读/走带/undo 自身不该开事务）。
    //--------------------------------------------------------------------------
    const bool wrap_undo = tool->undoable;
    const juce::String transaction_name = juce::String ("MCP: ") + tool->name;
    if (wrap_undo)
        session.GetModel().BeginUndoTransaction (transaction_name);

    auto rollback = [&session, wrap_undo]()
    {
        if (wrap_undo)
            session.GetModel().UndoCurrentTransactionOnly();
    };

    juce::var result;
    try
    {
        result = tool->run (session, args);
    }
    catch (const McpFailure& failure)
    {
        rollback();
        auto fail = Obj();
        Set (fail, "ok", false);
        Set (fail, "error", failure.code);
        Set (fail, "message", failure.message);
        return fail;
    }
    catch (const std::exception& e)
    {
        rollback();
        auto fail = Obj();
        Set (fail, "ok", false);
        Set (fail, "error", "internal");
        Set (fail, "message", juce::String (u8"工具内部异常：") + juce::String (e.what()));
        return fail;
    }
    catch (...)
    {
        rollback();
        auto fail = Obj();
        Set (fail, "ok", false);
        Set (fail, "error", "internal");
        Set (fail, "message", juce::String (u8"工具内部异常（未知类型）。"));
        return fail;
    }

    if (! result.isObject() || result.isArray())
    {
        // 工具实现忘了返回对象：包一层，别让客户端拿到裸数组。
        auto wrapped = Ok();
        Set (wrapped, "result", result);
        result = wrapped;
    }

    if (! Has (result, "ok"))
        Set (result, "ok", true);

    // 工具自己报了失败（既没抛异常、也没真改成功）：同样回滚。
    if (wrap_undo)
    {
        if (! GetBool (result, "ok", true))
            rollback();
        else
            Set (result, "undo", transaction_name);
    }
    return result;
}

} // namespace august::mcp
