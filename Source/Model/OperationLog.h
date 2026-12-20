#pragma once
//==============================================================================
// 操作清单的**落盘**（第 161 轮，用户 P0-5："让操作清单能够持久化"）。
//
// 为什么不用 JSON 数组：日志是"追加"语义，一秒钟可能来好几条；每次重写整份 JSON
// 既慢又容易在崩溃时留下半截文件。这里用 **JSONL**（一行一个 JSON 对象，追加写），
// 天然满足"断电只丢最后一行"。
//
// 文件位置：
//   · 存过盘的工程 → `<工程名>.august-history.jsonl`（跟工程走，一起被复制/备份）；
//   · 没存过盘 → `%APPDATA%/August/history/untitled.jsonl`。
//
// 条目字段：{ "ms": 1733…（毫秒时间戳）, "text": "move clip" }
// 读的时候：
//   · 坏行（半截 JSON）跳过，不影响其余条目；
//   · 超过 max_entries 时只保留最新的。
//==============================================================================

#include <JuceHeader.h>
#include <vector>

namespace august
{

struct OperationLogEntry
{
    juce::int64 ms = 0;
    juce::String text;
};

// 该工程的操作日志文件（工程没存盘 → AppData 下的 untitled.jsonl）。
juce::File GetOperationLogFile (const juce::File& project_file);

// 追加一条（失败不抛；返回是否写成功）。
bool AppendOperationLog (const juce::File& project_file, const juce::String& text,
                         juce::int64 ms = 0);

// 读全部（最多 max_entries 条，按文件顺序 = 旧 → 新）。
std::vector<OperationLogEntry> LoadOperationLog (const juce::File& project_file,
                                                 int max_entries = 500);

// 直接读写指定文件（测试用）。
bool AppendOperationLogToFile (const juce::File& file, const juce::String& text, juce::int64 ms);
std::vector<OperationLogEntry> LoadOperationLogFile (const juce::File& file, int max_entries);

// 清空（面板上的「清空记录」）。
bool ClearOperationLogFile (const juce::File& project_file);

// 事务名 → 界面上显示的中文（"move clip" → "移动片段"）。未知名字原样返回。
juce::String DescribeOperation (const juce::String& raw);

} // namespace august
