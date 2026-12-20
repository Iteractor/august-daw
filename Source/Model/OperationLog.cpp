#include "OperationLog.h"

namespace august
{

namespace
{

juce::File GetFallbackFolder()
{
    const auto folder = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                            .getChildFile ("August")
                            .getChildFile ("history");
    folder.createDirectory();
    return folder;
}

} // namespace

//==============================================================================
juce::File GetOperationLogFile (const juce::File& project_file)
{
    if (project_file != juce::File() && project_file.getFullPathName().isNotEmpty())
    {
        auto name = project_file.getFileNameWithoutExtension() + ".august-history.jsonl";
        if (name.startsWith (".august-history"))
            name = "project" + name;
        return project_file.getParentDirectory().getChildFile (name);
    }
    return GetFallbackFolder().getChildFile ("untitled.jsonl");
}

bool AppendOperationLogToFile (const juce::File& file, const juce::String& text, juce::int64 ms)
{
    const auto trimmed = text.trim();
    if (trimmed.isEmpty())
        return false;

    file.getParentDirectory().createDirectory();

    juce::var entry (new juce::DynamicObject());
    auto* obj = entry.getDynamicObject();
    obj->setProperty ("ms", ms > 0 ? ms : juce::Time::currentTimeMillis());
    obj->setProperty ("text", trimmed);

    // ★ 第二个参数必须是 true（allOnOneLine）—— false 会输出带缩进的多行 JSON，
    //   那就不叫 JSONL 了（读的时候每行都是半截，一条也读不出来）。
    const auto line = juce::JSON::toString (entry, true) + "\n";
    if (! file.existsAsFile())
        return file.replaceWithText (line, false, false, "\n");

    // 追加而不是重写：日志的语义就是"往后加"，崩溃最多丢最后一行。
    std::unique_ptr<juce::FileOutputStream> stream (file.createOutputStream());
    if (stream == nullptr || ! stream->openedOk())
        return false;
    stream->setPosition (file.getSize());
    const bool ok = stream->writeText (line, false, false, "\n");
    stream->flush();
    return ok;
}

bool AppendOperationLog (const juce::File& project_file, const juce::String& text, juce::int64 ms)
{
    const auto file = GetOperationLogFile (project_file);
    if (AppendOperationLogToFile (file, text, ms))
        return true;

    // 工程目录只读：退回 AppData（按工程名区分，仍然能看）。
    if (project_file != juce::File())
    {
        const auto fallback = GetFallbackFolder().getChildFile (
            project_file.getFileNameWithoutExtension() + "-" + juce::String (project_file.getFullPathName().hashCode64())
            + ".jsonl");
        return AppendOperationLogToFile (fallback, text, ms);
    }
    return false;
}

std::vector<OperationLogEntry> LoadOperationLogFile (const juce::File& file, int max_entries)
{
    std::vector<OperationLogEntry> out;
    if (! file.existsAsFile())
        return out;

    juce::StringArray lines;
    lines.addLines (file.loadFileAsString());

    for (const auto& line : lines)
    {
        const auto trimmed = line.trim();
        if (trimmed.isEmpty())
            continue;

        juce::var parsed;
        if (juce::JSON::parse (trimmed, parsed).failed() || ! parsed.isObject())
            continue;   // 半截行 / 坏行：跳过，不影响其它条目

        OperationLogEntry entry;
        entry.ms = (juce::int64) parsed.getProperty ("ms", (juce::int64) 0);
        entry.text = parsed.getProperty ("text", juce::String()).toString();
        if (entry.text.isEmpty())
            continue;
        out.push_back (entry);
    }

    if (max_entries > 0 && (int) out.size() > max_entries)
        out.erase (out.begin(), out.begin() + ((int) out.size() - max_entries));
    return out;
}

std::vector<OperationLogEntry> LoadOperationLog (const juce::File& project_file, int max_entries)
{
    auto entries = LoadOperationLogFile (GetOperationLogFile (project_file), max_entries);
    if (! entries.empty() || project_file == juce::File())
        return entries;
    return {};   // 主文件没有就当作"没有记录"（fallback 只保证写入不丢）
}

bool ClearOperationLogFile (const juce::File& project_file)
{
    const auto file = GetOperationLogFile (project_file);
    if (! file.existsAsFile())
        return true;
    return file.deleteFile();
}

//==============================================================================
// 事务名大多来自代码里的英文（"move clip" / "audio recording"…）。面板上直接显示
// 英文会显得半成品，这里做一张映射表；未知名字原样返回（不做猜测式翻译）。
//==============================================================================
juce::String DescribeOperation (const juce::String& raw)
{
    const auto key = raw.trim();
    if (key.isEmpty())
        return {};

    struct Entry { const char* raw; juce::String shown; };
    static const Entry kMap[] = {
        { "move clip",         juce::String (u8"\u79fb\u52a8\u7247\u6bb5") },
        { "resize clip",       juce::String (u8"\u6539\u7247\u6bb5\u957f\u5ea6") },
        { "split clip",        juce::String (u8"\u5207\u5f00\u7247\u6bb5") },
        { "delete clip",       juce::String (u8"\u5220\u9664\u7247\u6bb5") },
        { "duplicate clip",    juce::String (u8"\u590d\u5236\u7247\u6bb5") },
        { "duplicate track",   juce::String (u8"\u590d\u5236\u8f68\u9053") },
        { "audio recording",   juce::String (u8"\u97f3\u9891\u5f55\u97f3") },
        { "MIDI recording",    juce::String (u8"MIDI \u5f55\u97f3") },
        { "tempo marker",      juce::String (u8"\u901f\u5ea6\u6807\u8bb0") },
        { "set record target", juce::String (u8"\u8bbe\u7f6e\u5f55\u97f3\u76ee\u6807") },
        { "paste",             juce::String (u8"\u7c98\u8d34") },
        { "notes",             juce::String (u8"\u7f16\u8f91\u97f3\u7b26") },
    };

    for (const auto& item : kMap)
        if (key == item.raw)
            return item.shown;
    return key;
}

} // namespace august
