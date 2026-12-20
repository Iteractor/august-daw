#pragma once

//==============================================================================
// 第 66 轮（用户："每个工程保存一个对话历史"）：
// AI 对话历史的**按工程持久化**。
//
// 存储位置（优先工程旁边，跟着工程走）：
//   <工程目录>/<工程名>.august-chat.json
//   —— 例：D:\work\song.jhost → D:\work\song.august-chat.json
// 没存过盘的新工程：%APPDATA%/August/ai-chats/untitled.json
// 工程目录不可写时：退回 %APPDATA%/August/ai-chats/<工程名>-<路径哈希>.json
//
// 文件格式：
//   {
//     "version": 1,
//     "project": "D:\\work\\song.jhost",
//     "updatedAt": "2026-…",
//     "messages": [ {role, content, …}, … ]   // 与 OpenAI 消息同构，可原样回放
//   }
//
// ★ 只存"消息"，不存工具表/系统提示（它们每次请求现拼）。
// ★ 裁剪在 **user 消息边界**上做：不会把 assistant(tool_calls) 和它的 tool 结果拆散。
//==============================================================================

#include <JuceHeader.h>

namespace august::ai
{

// 工程文件 → 对话历史文件（空工程 = AppData/untitled.json）。
juce::File GetChatHistoryFile (const juce::File& project_file);

// 读写整个历史（失败不抛；返回空 = 没有历史 / 读失败）。
bool SaveChatHistory (const juce::File& project_file, const juce::Array<juce::var>& messages);
juce::Array<juce::var> LoadChatHistory (const juce::File& project_file);

// 直接读写指定文件（测试 / 诊断用）。
bool SaveChatHistoryFile (const juce::File& file, const juce::File& project_file,
                          const juce::Array<juce::var>& messages);
juce::Array<juce::var> LoadChatHistoryFile (const juce::File& file);

// 裁剪：① 截断过长的 tool 结果；② 超量时从最老的 **user 消息边界** 整段丢弃。
// 返回丢掉的条数。messages 里的 tool content 会被就地截断。
int TrimHistory (juce::Array<juce::var>& messages,
                 int max_messages = 200,
                 int max_tool_chars = 12000);

// 工程在界面上的短名（"未保存工程" / 文件名）。
juce::String GetProjectDisplayName (const juce::File& project_file);

//==============================================================================
// 第 68 轮（用户："让每个工程可以开很多对话，对话记录要保存下来"）：
// **一个工程 = 多段对话**。
//
// 旧格式（v1，一个工程一份 messages 数组）继续能读 —— 载入时自动升级成"一段对话"，
// 下次保存写成 v2。这样老用户的记录不会丢。
//
// v2 格式：
//   {
//     "version": 2,
//     "project": "D:\\work\\song.jhost",
//     "updatedAt": "…",
//     "activeId": "c-1730000000-3",        // 上次停在哪个对话
//     "conversations": [
//       { "id": "...", "title": "写 8 小节鼓", "createdAt": "…", "updatedAt": "…",
//         "messages": [ … ] },
//       …
//     ]
//   }
//
// 空对话不写盘：一段没有任何消息的对话 = 不产生记录。
//==============================================================================
struct ChatSession
{
    juce::String id;
    juce::String title;         // 界面上显示的一行；空 = 用第一条用户消息自动生成
    juce::String created_at;
    juce::String updated_at;
    juce::Array<juce::var> messages;
};

// 新对话 id（时间戳 + 序号，保证同一毫秒内也不撞）。
juce::String MakeSessionId();

// 从消息里生成标题：第一条 user 消息的前 24 个字；没有则返回空。
juce::String MakeSessionTitle (const juce::Array<juce::var>& messages);

// ★ 第 69 轮：侧栏按「最近使用」排序 —— updatedAt 降序（新的在上）。
// 空时间 / 解析失败当作最旧（排最后）。稳定排序：同一时间的相对次序不变。
// 纯函数（不碰磁盘），便于回归。
void SortSessionsByRecentUse (std::vector<ChatSession>& sessions);

// 「新对话」是**占位标题**（不是用户起的名字）：用它判断标题是否能被自动生成。
bool IsPlaceholderSessionTitle (const juce::String& title);

// 读写"整个工程的所有对话"。active_id 读回上次选中的那段。
bool SaveChatSessions (const juce::File& project_file,
                       const std::vector<ChatSession>& sessions,
                       const juce::String& active_id);
std::vector<ChatSession> LoadChatSessions (const juce::File& project_file,
                                           juce::String& active_id_out);

// 指定文件（测试/诊断用）。
bool SaveChatSessionsFile (const juce::File& file, const juce::File& project_file,
                           const std::vector<ChatSession>& sessions,
                           const juce::String& active_id);
std::vector<ChatSession> LoadChatSessionsFile (const juce::File& file,
                                               juce::String& active_id_out);

//==============================================================================
// 第 160 轮（用户："AI 旧对话全部消失了"）：
// 保存语义改成"**绝不因为算不出内容就删文件**"：
//   · sessions 全空 → 保留原文件（旧实现是直接 deleteFile，一次中间态就把
//     整份历史抹掉，不可恢复）；
//   · 覆盖前先留一份 `<文件>.bak`；
//   · 读失败（JSON 坏了）→ 改名成 `.corrupt-<时间>`，下次保存不会把它覆盖掉。
//
// 真要清空必须**显式**调这两个（"清空当前对话" / "删除最后一段" 走这里）。
//==============================================================================
bool DeleteChatSessionsFile (const juce::File& file);
bool DeleteChatSessions (const juce::File& project_file);

} // namespace august::ai
