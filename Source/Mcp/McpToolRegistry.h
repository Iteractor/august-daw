#pragma once

//==============================================================================
// 第 61 轮：MCP 工具注册表。
//
// 一个工具 = 名字 + 描述 + JSON Schema + 执行体。注册表只做三件事：
//   ① 存/查（名字里的 `.` 与 `_` 视为等价 —— 规划文档用 `project.get_summary`，
//      但 MCP 规范的推荐字符集是 [a-zA-Z0-9_-]，所以对外用下划线，两种都收）；
//   ② 生成 `tools/list` 的 JSON；
//   ③ 执行时**统一包装**：捕获 McpFailure → {ok:false, error, message}，
//      捕获其它异常 → {ok:false, error:"internal"}，**保证永不把异常抛给协议层**
//      （抛出去会让一个坏工具把整个连接打死）。
//
// 约定：工具实现**不打印、不弹窗、不碰音频线程**，只调 ProjectModel / AudioEngine。
//==============================================================================

#include "McpJson.h"

#include <functional>
#include <vector>

namespace august
{
class ProjectModel;
class AudioEngine;
} // namespace august

namespace august::mcp
{

class McpSession;

//==============================================================================
// 工具执行失败：带机器可读的 code 和给人看的中文 message。
struct McpFailure
{
    juce::String code;
    juce::String message;
};

[[noreturn]] inline void Fail (const juce::String& code, const juce::String& message)
{
    throw McpFailure { code, message };
}

//==============================================================================
struct McpTool
{
    juce::String name;
    juce::String description;
    juce::var input_schema = Obj();   // JSON Schema（type: object）
    bool read_only = true;
    bool destructive = false;
    std::function<juce::var (McpSession&, const juce::var&)> run;
    // 第 61 轮：这个工具要不要**独占一个 undo 事务**。
    //   true  → 调用前 BeginUndoTransaction，失败时 UndoCurrentTransactionOnly 回滚，
    //           成功时结果里带 "undo": "<事务名>"（用户按 Ctrl+Z 就退回这一整步）。
    //   false → 只读工具、走带控制、undo/redo 自身。
    bool undoable = false;
};

// 写工具的构造助手：read_only=false / undoable=true。
inline McpTool WriteTool (const char* name,
                          const juce::String& description,
                          juce::var input_schema,
                          std::function<juce::var (McpSession&, const juce::var&)> run,
                          bool destructive = false)
{
    McpTool tool;
    tool.name = name;
    tool.description = description;
    tool.input_schema = input_schema;
    tool.read_only = false;
    tool.destructive = destructive;
    tool.undoable = true;
    tool.run = std::move (run);
    return tool;
}

//==============================================================================
class McpToolRegistry
{
public:
    void Add (McpTool tool);

    const McpTool* Find (const juce::String& name) const noexcept;
    int GetNumTools() const noexcept { return (int) _tools.size(); }

    // 第 66 轮（应用内 AI 助手）：把工具表交给"模型工具描述"的适配层。
    // 只读；顺序 = 注册顺序（读 / 写 / 重动作 / 分析）。
    const std::vector<McpTool>& GetAllTools() const noexcept { return _tools; }

    // tools/list 的 result（{"tools":[...]}）。
    juce::var BuildToolsListJson() const;

    // 执行一个工具。**永不抛**：失败一律是 {ok:false, error, message}。
    juce::var Call (McpSession& session, const juce::String& name, const juce::var& arguments);

    // `project.list_tracks` / `project_list_tracks` → `project_list_tracks`
    static juce::String NormaliseName (const juce::String& name);

private:
    std::vector<McpTool> _tools;
};

} // namespace august::mcp
