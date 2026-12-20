#include "AiChatHistory.h"

#include "Mcp/McpJson.h"

#include <algorithm>
#include <atomic>
#include <vector>

namespace august::ai
{

using namespace august::mcp;   // Obj / Set / Get / GetString / Arr / Push ...

namespace
{

juce::File GetAiChatFolder()
{
    const auto folder = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                            .getChildFile ("August")
                            .getChildFile ("ai-chats");
    folder.createDirectory();
    return folder;
}

juce::String SafeStem (const juce::File& project_file)
{
    auto stem = project_file.getFileNameWithoutExtension();
    if (stem.isEmpty())
        stem = "untitled";
    // 文件名只留安全字符（工程名可能是中文/空格/符号，留着也能用，但统一一下更稳）。
    return stem.retainCharacters ("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-");
}

juce::File GetFallbackFile (const juce::File& project_file)
{
    auto stem = SafeStem (project_file);
    if (stem.isEmpty())
        stem = "project";
    const auto hash = juce::String (project_file.getFullPathName().hashCode64());
    return GetAiChatFolder().getChildFile (stem + "-" + hash + ".json");
}

juce::String RoleOf (const juce::var& message)
{
    return GetString (message, "role").trim().toLowerCase();
}

bool IsValidMessage (const juce::var& message)
{
    if (! message.isObject() || message.isArray())
        return false;
    const auto role = RoleOf (message);
    return role == "user" || role == "assistant" || role == "tool" || role == "system";
}

juce::Array<juce::var> ParseMessages (const juce::var& envelope)
{
    juce::Array<juce::var> messages;

    // 兼容两种格式：完整信封 {messages:[…]} / 裸数组 […]
    juce::var list;
    if (envelope.isObject() && ! envelope.isArray())
        list = Get (envelope, "messages");
    else
        list = envelope;

    if (! list.isArray())
        return messages;

    for (int i = 0; i < list.size(); ++i)
        if (IsValidMessage (list[i]))
            messages.add (list[i]);

    return messages;
}

juce::String MakeDisplayPath (const juce::File& project_file)
{
    return project_file == juce::File() ? juce::String() : project_file.getFullPathName();
}

} // namespace

//==============================================================================
juce::File GetChatHistoryFile (const juce::File& project_file)
{
    if (project_file != juce::File() && project_file.getFullPathName().isNotEmpty())
    {
        auto name = project_file.getFileNameWithoutExtension() + ".august-chat.json";
        if (name.startsWith (".august-chat"))
            name = "project" + name;
        return project_file.getParentDirectory().getChildFile (name);
    }

    return GetAiChatFolder().getChildFile ("untitled.json");
}

juce::String GetProjectDisplayName (const juce::File& project_file)
{
    return project_file == juce::File() ? juce::String (u8"未保存工程")
                                        : project_file.getFileName();
}

//==============================================================================
bool SaveChatHistoryFile (const juce::File& file, const juce::File& project_file,
                          const juce::Array<juce::var>& messages)
{
    if (messages.isEmpty())
    {
        // 空对话 = 删除历史文件（"清空"不该留下一份空记录）。
        if (file.existsAsFile())
            file.deleteFile();
        return true;
    }

    auto envelope = Obj();
    Set (envelope, "version", 1);
    Set (envelope, "project", MakeDisplayPath (project_file));
    Set (envelope, "updatedAt", juce::Time::getCurrentTime().toISO8601 (true));

    auto list = Arr();
    for (const auto& message : messages)
        Push (list, message);
    Set (envelope, "messages", list);

    const auto json = juce::JSON::toString (envelope, false);
    const auto parent = file.getParentDirectory();
    parent.createDirectory();

    // replaceWithText 会先写临时文件再替换，避免半截 JSON。
    return file.replaceWithText (json, false, false, "\n");
}

juce::Array<juce::var> LoadChatHistoryFile (const juce::File& file)
{
    if (! file.existsAsFile())
        return {};

    juce::var envelope;
    if (juce::JSON::parse (file.loadFileAsString(), envelope).failed())
        return {};

    auto messages = ParseMessages (envelope);
    TrimHistory (messages);
    return messages;
}

//==============================================================================
bool SaveChatHistory (const juce::File& project_file, const juce::Array<juce::var>& messages)
{
    const auto primary = GetChatHistoryFile (project_file);
    if (SaveChatHistoryFile (primary, project_file, messages))
        return true;

    // 工程目录只读 / 没有权限：退回 AppData（同一工程固定哈希，能读回来）。
    if (project_file != juce::File())
        return SaveChatHistoryFile (GetFallbackFile (project_file), project_file, messages);
    return false;
}

juce::Array<juce::var> LoadChatHistory (const juce::File& project_file)
{
    auto messages = LoadChatHistoryFile (GetChatHistoryFile (project_file));
    if (! messages.isEmpty())
        return messages;

    // 主文件不存在时试 fallback（工程目录当时不可写）。
    if (project_file != juce::File())
        messages = LoadChatHistoryFile (GetFallbackFile (project_file));
    return messages;
}

//==============================================================================
int TrimHistory (juce::Array<juce::var>& messages, int max_messages, int max_tool_chars)
{
    int removed = 0;

    // ① tool 结果可能几十 KB（list_notes / graph），上下文和 JSON 都受不了。
    if (max_tool_chars > 0)
    {
        for (auto& message : messages)
        {
            if (RoleOf (message) != "tool")
                continue;
            const auto content = GetString (message, "content");
            if (content.length() <= max_tool_chars)
                continue;
            if (auto* object = message.getDynamicObject())
                object->setProperty ("content",
                                     content.substring (0, max_tool_chars)
                                         + juce::String (u8"\n…（工具结果已截断）"));
        }
    }

    // ② 超量：从最老的 user 边界整段丢弃（保证 assistant(tool_calls) 与 tool 成对）。
    if (max_messages > 0)
    {
        while (messages.size() > max_messages)
        {
            int cut = -1;
            for (int i = 1; i < messages.size(); ++i)
            {
                if (RoleOf (messages[i]) == "user")
                {
                    cut = i;
                    break;
                }
            }
            if (cut <= 0)
                break;
            messages.removeRange (0, cut);
            removed += cut;
        }
    }

    return removed;
}

//==============================================================================
// 第 68 轮：多段对话（v2）
//==============================================================================
juce::String MakeSessionId()
{
    static std::atomic<int> counter { 0 };
    return "c-" + juce::String (juce::Time::currentTimeMillis())
               + "-" + juce::String (++counter);
}

juce::String MakeSessionTitle (const juce::Array<juce::var>& messages)
{
    for (const auto& message : messages)
    {
        if (RoleOf (message) != "user")
            continue;

        auto text = GetString (message, "content").trim();
        text = text.replaceCharacter ('\n', ' ').replaceCharacter ('\r', ' ');
        while (text.contains ("  "))
            text = text.replace ("  ", " ");
        if (text.isEmpty())
            continue;

        // 24 个字够在侧栏里分辨是哪一段，再长就"…"。
        return text.length() > 24 ? text.substring (0, 24) + juce::String (u8"…") : text;
    }
    return {};
}

//==============================================================================
// 第 69 轮（用户："补" —— 第 68 轮遗留的「重命名 / 按最近使用排序」）
//==============================================================================
bool IsPlaceholderSessionTitle (const juce::String& title)
{
    const auto trimmed = title.trim();
    return trimmed.isEmpty() || trimmed == juce::String (u8"新对话");
}

void SortSessionsByRecentUse (std::vector<ChatSession>& sessions)
{
    auto key = [] (const ChatSession& session) -> juce::int64
    {
        if (session.updated_at.isEmpty())
            return 0;
        // ISO8601 解析失败时 Time 为 0（= 1970）→ 自然排到最后。
        return juce::Time::fromISO8601 (session.updated_at).toMilliseconds();
    };

    std::stable_sort (sessions.begin(), sessions.end(),
                      [&key] (const ChatSession& a, const ChatSession& b)
                      {
                          return key (a) > key (b);
                      });
}

bool SaveChatSessionsFile (const juce::File& file, const juce::File& project_file,
                           const std::vector<ChatSession>& sessions,
                           const juce::String& active_id)
{
    // 空对话不落盘（否则每点一次"新建"就多一条垃圾记录）。
    auto list = Arr();
    int kept = 0;
    for (const auto& session : sessions)
    {
        if (session.messages.isEmpty())
            continue;

        auto object = Obj();
        Set (object, "id", session.id.isNotEmpty() ? session.id : MakeSessionId());
        // 占位标题（"新对话"）不写盘：留空让下次读回按第一条提问生成。
        Set (object, "title", IsPlaceholderSessionTitle (session.title)
                                  ? MakeSessionTitle (session.messages)
                                  : session.title);
        Set (object, "createdAt", session.created_at);
        Set (object, "updatedAt", session.updated_at);

        auto messages = Arr();
        for (const auto& message : session.messages)
            Push (messages, message);
        Set (object, "messages", messages);

        Push (list, object);
        ++kept;
    }

    if (kept == 0)
    {
        //==========================================================================
        // 第 160 轮（用户："AI 旧对话全部消失了"）：**不再因为"这次没东西可写"
        // 就删文件**。
        //
        // 旧实现是 `if (kept == 0) file.deleteFile()`。可"这次没东西可写"并不
        // 等于"用户想清空" —— 载入失败的瞬间、工程切换的中间态、控制器历史
        // 还没装回来的那一帧，都会算出 0 条。那一下就把几十段对话整份删掉，
        // 完全是不可恢复的数据丢失。
        //
        // 新规则：
        //   · 文件本来就没有 → 什么都不做；
        //   · 文件里有内容、这次要写 0 条 → **保留原文件**，只记日志；
        //   · 真的要清空 → 走 DeleteChatSessionsFile（显式删除）。
        //==========================================================================
        if (file.existsAsFile())
        {
            juce::Logger::writeToLog ("ai-chats: refuse to wipe '" + file.getFullPathName()
                                      + "' (0 conversations in memory)");
            return true;
        }
        return true;
    }

    // 覆盖前先留一份上一版（只留一份 .bak，够用来救"刚才那次保存搞坏了"）。
    if (file.existsAsFile())
    {
        const auto backup = file.getSiblingFile (file.getFileName() + ".bak");
        backup.deleteFile();
        file.copyFileTo (backup);
    }

    auto envelope = Obj();
    Set (envelope, "version", 2);
    Set (envelope, "project", MakeDisplayPath (project_file));
    Set (envelope, "updatedAt", juce::Time::getCurrentTime().toISO8601 (true));
    Set (envelope, "activeId", active_id);
    Set (envelope, "conversations", list);

    const auto json = juce::JSON::toString (envelope, false);
    const auto parent = file.getParentDirectory();
    parent.createDirectory();

    // replaceWithText 先写临时文件再替换：断电也不会留半截 JSON。
    return file.replaceWithText (json, false, false, "\n");
}

std::vector<ChatSession> LoadChatSessionsFile (const juce::File& file,
                                               juce::String& active_id_out)
{
    std::vector<ChatSession> out;
    active_id_out.clear();

    if (! file.existsAsFile())
        return out;

    juce::var envelope;
    if (juce::JSON::parse (file.loadFileAsString(), envelope).failed())
    {
        //==========================================================================
        // 第 160 轮：解析失败**不要静默当成"没有历史"** —— 那样下一次保存就会用
        // 新内容把坏文件覆盖掉，用户几十段对话就真没了。
        // 改名留档（`.corrupt-<毫秒>`），至少还能人工翻出来。
        //==========================================================================
        const auto quarantine = file.getSiblingFile (
            file.getFileName() + ".corrupt-" + juce::String (juce::Time::currentTimeMillis()));
        if (file.moveFileTo (quarantine))
            juce::Logger::writeToLog ("ai-chats: corrupt history moved to "
                                      + quarantine.getFullPathName());
        return out;
    }

    // ---- v2：conversations[] ----
    const auto conversations = Get (envelope, "conversations");
    if (conversations.isArray())
    {
        for (const auto& entry : *conversations.getArray())
        {
            ChatSession session;
            session.id = GetString (entry, "id");
            if (session.id.isEmpty())
                session.id = MakeSessionId();
            session.title = GetString (entry, "title");
            session.created_at = GetString (entry, "createdAt");
            session.updated_at = GetString (entry, "updatedAt");
            session.messages = ParseMessages (entry);
            TrimHistory (session.messages);

            if (session.messages.isEmpty())
                continue;   // 空对话不显示（可能被裁空）
            // ★ 第 69 轮：「新对话」是占位标题而非用户起的名 —— 第 68 轮误把它写成了
            //   非空 title，导致自动标题（第一条提问）永远不生效，侧栏里全是"新对话"。
            //   读回时清掉，让下面的自动生成接手。
            if (IsPlaceholderSessionTitle (session.title))
                session.title = MakeSessionTitle (session.messages);

            out.push_back (std::move (session));
        }

        active_id_out = GetString (envelope, "activeId");
        return out;
    }

    // ---- v1：整个文件就是一段对话（老用户的历史，不能丢）----
    auto messages = ParseMessages (envelope);
    TrimHistory (messages);
    if (! messages.isEmpty())
    {
        ChatSession legacy;
        legacy.id = "legacy";
        legacy.created_at = GetString (envelope, "updatedAt");
        legacy.updated_at = legacy.created_at;
        legacy.messages = messages;
        legacy.title = MakeSessionTitle (messages);
        out.push_back (std::move (legacy));
        active_id_out = "legacy";
    }
    return out;
}

bool SaveChatSessions (const juce::File& project_file,
                       const std::vector<ChatSession>& sessions,
                       const juce::String& active_id)
{
    if (SaveChatSessionsFile (GetChatHistoryFile (project_file), project_file, sessions, active_id))
        return true;

    // 工程目录只读 / 没权限：退回 AppData（同一工程固定哈希，能读回来）。
    if (project_file != juce::File())
        return SaveChatSessionsFile (GetFallbackFile (project_file), project_file,
                                     sessions, active_id);
    return false;
}

//==============================================================================
// 第 160 轮：显式清空（只有"清空当前对话 / 删除最后一段"会调到这里）。
//==============================================================================
bool DeleteChatSessionsFile (const juce::File& file)
{
    if (! file.existsAsFile())
        return true;
    return file.deleteFile();
}

bool DeleteChatSessions (const juce::File& project_file)
{
    bool ok = DeleteChatSessionsFile (GetChatHistoryFile (project_file));
    if (project_file != juce::File())
        DeleteChatSessionsFile (GetFallbackFile (project_file));
    return ok;
}

std::vector<ChatSession> LoadChatSessions (const juce::File& project_file,
                                           juce::String& active_id_out)
{
    auto sessions = LoadChatSessionsFile (GetChatHistoryFile (project_file), active_id_out);
    if (! sessions.empty())
        return sessions;

    if (project_file != juce::File())
        return LoadChatSessionsFile (GetFallbackFile (project_file), active_id_out);
    return sessions;
}

} // namespace august::ai
