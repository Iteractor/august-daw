#include "HistoryPanelWindow.h"
#include "Theme.h"
#include "UiAnim.h"

#include <algorithm>

namespace august
{

namespace
{
constexpr int kRowHeight = 26;
constexpr int kDefaultWidth = 560;
constexpr int kDefaultHeight = 460;
} // namespace

//==============================================================================
class HistoryPanelWindow::Content final : public juce::Component,
                                           private juce::ListBoxModel
{
public:
    Content (juce::File project_file,
             const std::vector<OperationLogEntry>& live_entries,
             std::function<void()> on_closed)
        : _project_file (std::move (project_file)),
          _on_closed (std::move (on_closed))
    {
        Rebuild (live_entries);

        _title.setFont (august::ui::UiFontOptions (13.0f, juce::Font::bold));
        _title.setColour (juce::Label::textColourId, ui::Theme::Current().text);
        addAndMakeVisible (_title);

        _hint.setFont (august::ui::UiFontOptions (11.0f));
        _hint.setColour (juce::Label::textColourId, ui::Theme::Current().dim_text);
        addAndMakeVisible (_hint);

        _list.setModel (this);
        _list.setRowHeight (kRowHeight);
        _list.setColour (juce::ListBox::backgroundColourId, ui::Theme::Current().canvas_bg);
        _list.setColour (juce::ListBox::outlineColourId, ui::Theme::Current().grid_line);
        _list.setOutlineThickness (1);
        addAndMakeVisible (_list);

        setup_button (_refresh, juce::String (u8"刷新"), juce::String (u8"重新读一遍磁盘上的记录"));
        _refresh.onClick = [this]
        {
            Rebuild ({});
            _list.updateContent();
            _list.repaint();
            UpdateTitle();
        };

        setup_button (_clear, juce::String (u8"清空记录"),
                      juce::String (u8"删掉这个工程的操作清单文件（不影响工程本身）"));
        _clear.onClick = [this]
        {
            august::ClearOperationLogFile (_project_file);
            _entries.clear();
            _list.updateContent();
            _list.repaint();
            UpdateTitle();
        };

        setup_button (_close, juce::String (u8"关闭"), {});
        _close.onClick = [this]
        {
            if (_on_closed)
                _on_closed();
        };

        UpdateTitle();
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (10, 8);
        auto header = area.removeFromTop (24);
        _title.setBounds (header.removeFromLeft (juce::jmax (200, header.getWidth() - 200)));
        _close.setBounds (header.removeFromRight (66).reduced (2, 1));
        _clear.setBounds (header.removeFromRight (84).reduced (2, 1));
        _refresh.setBounds (header.removeFromRight (60).reduced (2, 1));

        area.removeFromTop (4);
        _hint.setBounds (area.removeFromTop (16));
        area.removeFromTop (4);
        _list.setBounds (area);
    }

    void paint (juce::Graphics& g) override
    {
        ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                   ui::Theme::Current().panel_bg);
    }

    int getNumRows() override { return (int) _entries.size(); }

    void paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool selected) override
    {
        if (row < 0 || row >= (int) _entries.size())
            return;

        const auto& th = ui::Theme::Current();
        if (selected)
            g.fillAll (th.selection.withAlpha (0.25f));

        const auto& entry = _entries[(size_t) row];
        const auto time = juce::Time (entry.ms).toString (false, true, true, true);

        g.setColour (th.dim_text);
        g.setFont (august::ui::UiFontOptions (11.0f));
        g.drawText (time, juce::Rectangle<int> (8, 0, 150, height),
                    juce::Justification::centredLeft, true);

        g.setColour (th.text);
        g.setFont (august::ui::UiFontOptions (12.5f));
        g.drawText (august::DescribeOperation (entry.text),
                    juce::Rectangle<int> (162, 0, width - 170, height),
                    juce::Justification::centredLeft, true);
    }

    juce::String DebugGetRowText (int row) const
    {
        if (row < 0 || row >= (int) _entries.size())
            return {};
        const auto& entry = _entries[(size_t) row];
        return juce::Time (entry.ms).toString (false, true, true, true)
               + "  " + august::DescribeOperation (entry.text);
    }

    int DebugGetRowCount() const noexcept { return (int) _entries.size(); }

private:
    void setup_button (juce::TextButton& button, const juce::String& text,
                       const juce::String& tooltip)
    {
        button.setButtonText (text);
        if (tooltip.isNotEmpty())
            button.setTooltip (tooltip);
        addAndMakeVisible (button);
    }

    void Rebuild (const std::vector<OperationLogEntry>& live_entries)
    {
        _entries = august::LoadOperationLog (_project_file, 500);

        // 内存里比磁盘更新的条目（1.5 秒节流前就打开的窗口）也要显示，
        // 判据是"时间戳晚于磁盘最后一条"，避免重复。
        const juce::int64 last_on_disk = _entries.empty() ? 0 : _entries.back().ms;
        for (const auto& entry : live_entries)
            if (entry.ms > last_on_disk)
                _entries.push_back (entry);

        // 最新在最上面。
        std::stable_sort (_entries.begin(), _entries.end(),
                          [] (const OperationLogEntry& a, const OperationLogEntry& b)
                          {
                              return a.ms > b.ms;
                          });
    }

    void UpdateTitle()
    {
        _title.setText (juce::String (u8"操作清单 · ") + juce::String ((int) _entries.size())
                            + juce::String (u8" 条（最新在上）"),
                        juce::dontSendNotification);
        _hint.setText (juce::String (u8"这是「我在这个工程里做过什么」的日志（存盘到 ")
                           + august::GetOperationLogFile (_project_file).getFileName()
                           + juce::String (u8"）。它不是撤销栈 —— 撤销仍然用 Ctrl+Z。"),
                       juce::dontSendNotification);
    }

    juce::File _project_file;
    std::function<void()> _on_closed;
    std::vector<OperationLogEntry> _entries;

    juce::Label _title;
    juce::Label _hint;
    juce::ListBox _list;
    juce::TextButton _refresh;
    juce::TextButton _clear;
    juce::TextButton _close;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Content)
};

//==============================================================================
HistoryPanelWindow::HistoryPanelWindow (juce::File project_file,
                                        const std::vector<OperationLogEntry>& live_entries,
                                        std::function<void()> on_closed)
    : juce::DocumentWindow (juce::String (u8"操作清单 · August"),
                            ui::Theme::GetWindowBackground(),
                            juce::DocumentWindow::closeButton, true)
{
    setUsingNativeTitleBar (false);   // 第 174 轮：与其他窗口统一深色自绘标题栏
    _on_closed = std::move (on_closed);
    // Content 只负责画；关窗统一回到窗口的 closeButtonPressed（宿主据此 reset）。
    auto notify = [this] { if (_on_closed) _on_closed(); };
    _content = new Content (std::move (project_file), live_entries, std::move (notify));
    setContentOwned (_content, true);
    setResizable (true, false);
    setResizeLimits (420, 300, 1200, 1000);
    centreWithSize (kDefaultWidth, kDefaultHeight);
    setVisible (true);
}

HistoryPanelWindow::~HistoryPanelWindow()
{
    clearContentComponent();
    _content = nullptr;
}

void HistoryPanelWindow::closeButtonPressed()
{
    // 窗口规矩：不在自己的回调里同步销毁自己 —— 先隐藏，宿主在 callAsync 里 reset。
    juce::Component::SafePointer<HistoryPanelWindow> safe (this);
    juce::Timer::callAfterDelay (0, [safe]
    {
        if (safe.getComponent() != nullptr)
            safe->setVisible (false);
    });
    if (_on_closed)
        _on_closed();
}

juce::Component* HistoryPanelWindow::DebugGetContent() noexcept { return _content; }

int HistoryPanelWindow::DebugGetRowCount() const noexcept
{
    return _content != nullptr ? _content->DebugGetRowCount() : 0;
}

juce::String HistoryPanelWindow::DebugGetRowText (int row) const
{
    return _content != nullptr ? _content->DebugGetRowText (row) : juce::String();
}

} // namespace august
