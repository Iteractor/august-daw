#pragma once
//==============================================================================
// 操作清单面板（第 161 轮，用户 P0-5）。
//
// 只读窗口：列出"这个工程做过哪些动作"，最新的在最上面 —— 时间 + 动作名。
// 数据有两路来源，合并显示：
//   ① 内存：本会话里 ProjectModel 记录的最新条目（实时）；
//   ② 磁盘：`<工程名>.august-history.jsonl` 里的历史（跨重启，见 Model/OperationLog.h）。
// 磁盘那份是权威（含本会话已落盘的），所以打开时直接读文件 + 追加内存里更新的部分。
// 不提供"跳到某一步"：清单是日志，不是撤销栈（撤销栈是 juce::UndoManager 的
// 单链结构，跨重启无法还原，硬做会得到"点了没反应"的假功能）。
//==============================================================================

#include <JuceHeader.h>
#include <vector>

#include "Model/OperationLog.h"

namespace august
{

class HistoryPanelWindow final : public juce::DocumentWindow
{
public:
    HistoryPanelWindow (juce::File project_file,
                        const std::vector<OperationLogEntry>& live_entries,
                        std::function<void()> on_closed);
    ~HistoryPanelWindow() override;

    void closeButtonPressed() override;

    // 探针用。
    juce::Component* DebugGetContent() noexcept;
    int DebugGetRowCount() const noexcept;
    juce::String DebugGetRowText (int row) const;

private:
    class Content;
    Content* _content = nullptr;   // DocumentWindow 接管所有权（setContentOwned）
    std::function<void()> _on_closed;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (HistoryPanelWindow)
};

} // namespace august
