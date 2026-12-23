#include "ManualWindow.h"
#include "Theme.h"

#include "AppLog.h"

#include <algorithm>

namespace august {

namespace {

// 说明书正文：`docs/使用说明书-各界面详解.md`。
// 优先读磁盘上的文件（这样改了文档不用重编）；找不到就退回内置的一份摘要，
// 保证"点了说明书一定看得到东西"。
const char* kBuiltinFallback =
    "# August 使用说明书\n\n"
    "（未能找到 docs/使用说明书-各界面详解.md，下面是最小说明）\n\n"
    "## 基本操作\n\n"
    "- 顶栏：BPM / 拍号 / 播放 / 录音 / 保存 / 打开 / 导出 / 设置\n"
    "- 顶栏右侧的可折叠组（自动化 / 输入 / 文件）点头部展开，状态会被记住\n"
    "- 轨道左侧的 ● = 录音预备：音频轨录音频输入，乐器轨录 MIDI 演奏\n"
    "- 双击 MIDI 片段 = 钢琴窗；双击音频片段 = 波形编辑器；双击自动化片段 = 曲线编辑器\n\n"
    "## 快捷键\n\n"
    "- 空格 = 播放 / 停止\n"
    "- Ctrl+Z / Ctrl+Y = 撤销 / 重做\n"
    "- 字母键 = 电脑键盘弹琴（开启⌨键盘开关时）\n";

juce::File FindManualFile (const juce::String& doc_file_name)
{
    //==========================================================================
    // ① 从可执行文件所在目录**一路向上**找 docs/。
    // （用户报告"说明书没反应"）：窗口其实打开了，只是**读不到文档**，
    // 退回了内置摘要 —— 日志里 `manual: docs file not found` 就是铁证。
    // 真因：exe 在 `build/August_artefacts/Debug/`，docs 在项目根 `August/docs/`，
    // 中间隔 4 级，旧代码只向上找 3 级，永远找不到。
    //==========================================================================
    const juce::String kName = doc_file_name.isNotEmpty()
                                   ? doc_file_name
                                   // ★ （用户："使用说明还是无法打开"）：
                                   // 这个字面量原先**少了 u8** —— `juce::String (const char*)`
                                   // 按 Latin-1 解释，文件名变成乱码，existsAsFile() 永远 false，
                                   // 于是"窗口开了、正文却退回内置摘要"（状态栏那句
                                   // "未找到 docs/ 下的说明书文件"就是证据）。
                                   : juce::String (u8"使用说明书-按标签页.md");
    const auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
    {
        juce::File dir = exe.getParentDirectory();
        for (int level = 0; level < 8; ++level)
        {
            if (dir.getFullPathName().isEmpty() || dir.isRoot())
                break;
            const auto candidate = dir.getChildFile ("docs").getChildFile (kName);
            if (candidate.existsAsFile())
            {
                AppLog::Log ("manual: found docs " + juce::String (level) + " level(s) up -> "
                             + candidate.getFullPathName());
                return candidate;
            }
            dir = dir.getParentDirectory();
        }
    }

    // ② 开发期：源码树（相对当前工作目录）
    for (const auto& rel : { juce::String ("docs/") + kName,
                              juce::String ("../docs/") + kName,
                              juce::String ("../../docs/") + kName })
    {
        const juce::File f = juce::File::getCurrentWorkingDirectory().getChildFile (rel);
        if (f.existsAsFile())
            return f;
    }
    return {};
}

} // namespace

//==============================================================================
// 目录列表的数据源
//==============================================================================
class ManualContentsModel final : public juce::ListBoxModel
{
public:
    ManualContentsModel (ManualWindow::Content& owner) : _owner (owner) {}

    int getNumRows() override
    {
        return (int) (_owner._filtered_sections.empty() ? _owner._sections.size()
                                                       : _owner._filtered_sections.size());
    }

    void paintListBoxItem (int row, juce::Graphics& g, int width, int height,
                           bool row_is_selected) override
    {
        juce::ignoreUnused (row_is_selected);
        if (row < 0)
            return;
        const int index = _owner._filtered_sections.empty()
                              ? row : _owner._filtered_sections[(size_t) row];
        if (index < 0 || index >= (int) _owner._sections.size())
            return;

        const auto& section = _owner._sections[(size_t) index];
        const auto& th = august::ui::Theme::Current();
        g.setColour (row_is_selected ? th.selection : th.row_alt);
        g.fillRect (0, 0, width, height);

        // 缩进体现层级（标题行自带 # 个数，这里用去掉 # 后的前导空格判断）。
        const int level = juce::jlimit (0, 3, section.title.indexOf ("#"));
        // 选中行文字按底色明暗自动取黑/白（旧实现深色主题下只有 1.9:1）。
        g.setColour (row_is_selected ? august::ui::Theme::ReadableTextOn (th.selection)
                                     : th.dim_text);
        g.setFont (august::ui::UiFontOptions (13.0f, level == 0 ? juce::Font::bold : juce::Font::plain));
        juce::String text = section.title;
        while (text.startsWith ("#"))
            text = text.substring (1);
        g.drawText (text.trim(), juce::Rectangle<int> (6 + level * 10, 0, width - 10, height),
                    juce::Justification::centredLeft, true);
    }

    void listBoxItemClicked (int row, const juce::MouseEvent&) override
    {
        if (row < 0)
            return;
        const int index = _owner._filtered_sections.empty()
                              ? row : _owner._filtered_sections[(size_t) row];
        if (index < 0 || index >= (int) _owner._sections.size())
            return;
        _owner.JumpToLine (_owner._sections[(size_t) index].line);
    }

private:
    ManualWindow::Content& _owner;
};

// 让 ManualContentsModel 能访问 Content 的私有成员（它已是 friend 类）。
static_assert (true, "");

//==============================================================================
ManualWindow::Content::Content (juce::String doc_file_name, juce::String initial_section)
    : _doc_file_name (std::move (doc_file_name)),
      _pending_section (std::move (initial_section))
{
    _search.setTextToShowWhenEmpty (u8"搜索（例如：导出 / 快捷键 / 音频）",
                                    august::ui::Theme::Current().dim_text);
    _search.addListener (this);
    addAndMakeVisible (_search);

    _hint.setText (u8"点左侧目录跳转；上面搜索框可按关键词过滤章节。",
                   juce::dontSendNotification);
    august::ui::Theme::BindColour (_hint, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    _hint.setFont (august::ui::UiFontOptions (11.0f));
    addAndMakeVisible (_hint);

    _outline.setModel (nullptr);
    august::ui::Theme::BindColour (_outline, juce::ListBox::backgroundColourId, august::ui::ThemeSlot::panel_bg);
    addAndMakeVisible (_outline);

    // 正文 = 自绘富文本 + Viewport 滚动。
    _body_view.setViewedComponent (&_body, false);
    _body_view.setScrollBarsShown (true, false);
    _body_view.setScrollBarThickness (10);
    // 说明书窗口以前整片写死深色 —— 浅色主题下"黑字压黑底"整页不可读。
    // 滚动条颜色不是单一槽位（要压暗一档），所以走 BindRefresh。
    august::ui::Theme::BindRefresh (*this, [this]
    {
        const auto& pal = august::ui::Theme::Current();
        _body_view.setColour (juce::ScrollBar::thumbColourId,
                              august::ui::Theme::Shade (pal.grid_line, 0.35f));
        _body_view.setColour (juce::ScrollBar::backgroundColourId, pal.panel_bg);
    });
    addAndMakeVisible (_body_view);

    august::ui::Theme::BindColour (_status, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    _status.setFont (august::ui::UiFontOptions (11.0f));
    _status.setText (juce::String (u8"正在加载说明书…"), juce::dontSendNotification);
    addAndMakeVisible (_status);

    _outline.setModel (new ManualContentsModel (*this));
}

// 窗口显示之后再读文档：正文排版（18 KB 中文，TextEditor 在 Debug 下要 2~3 秒）
// 不再挡住"窗口出现"这一步。SafePointer 兜住"窗口在加载前就被关掉"。
void ManualWindow::Content::LoadDocumentAsync()
{
    juce::Component::SafePointer<Content> safe (this);
    juce::MessageManager::callAsync ([safe]
    {
        if (auto* content = safe.getComponent())
            content->LoadDocument();
    });
}

void ManualWindow::Content::LoadDocumentNow()
{
    LoadDocument();
}

void ManualWindow::Content::LoadDocument()
{
    auto file = FindManualFile (_doc_file_name);
    if (file == juce::File() && _doc_file_name.isEmpty())
        file = FindManualFile (juce::String (u8"使用说明书-各界面详解.md"));
    juce::String text;
    if (file != juce::File())
    {
        text = file.loadFileAsString();
        AppLog::Log ("manual: loaded " + file.getFullPathName());
    }
    else
    {
        text = juce::String::fromUTF8 (kBuiltinFallback);
        AppLog::Log ("manual: docs file not found, using builtin fallback");
    }

    _lines.clear();
    for (const auto& line : juce::StringArray::fromLines (text))
        _lines.push_back (line);

    {
        juce::StringArray source;
        for (const auto& line : _lines)
            source.add (line);
        _body.SetSource (source);
    }

    _status.setText (file != juce::File()
                         ? file.getFullPathName()
                         : juce::String (u8"（内置摘要：未找到 docs/ 下的说明书文件）"),
                     juce::dontSendNotification);

    BuildOutline();
    _outline.updateContent();
    _outline.repaint();
    _loaded = true;

    // 正文回到顶部（富文本没有"光标"，直接设滚动位置）。
    _body_view.setViewPosition (0, 0);
    resized();

    // 带着"跳到某节"的请求打开的，读完立刻跳过去。
    if (_pending_section.isNotEmpty())
    {
        const auto wanted = _pending_section;
        _pending_section = {};
        JumpToSection (wanted);
    }
}

void ManualWindow::Content::JumpToSection (const juce::String& section_title)
{
    const auto wanted = section_title.trim();
    if (wanted.isEmpty())
        return;

    if (! _loaded)
    {
        _pending_section = wanted;   // 文档还没读完：记下来
        return;
    }

    // 章节标题形如 "## 6. 节点图编辑器（Node Graph）"；
    // 调用方传 "节点图" 这类片段即可（先精确再包含，都能命中）。
    int best_line = -1;
    for (const auto& section : _sections)
    {
        if (section.title.containsIgnoreCase (wanted))
        {
            best_line = section.line;
            break;
        }
    }

    if (best_line < 0)
    {
        AppLog::Log ("manual: section not found: " + wanted);
        return;
    }

    JumpToLine (best_line);
    _outline.selectRow (0, false);   // 目录高亮至少回到顶部，避免"跳了但目录还停在上一条"
    AppLog::Log ("manual: jumped to section \"" + wanted + "\"");
}

void ManualWindow::Content::BuildOutline()
{
    _sections.clear();
    for (int i = 0; i < (int) _lines.size(); ++i)
    {
        const auto& line = _lines[(size_t) i];
        if (! line.startsWith ("#"))
            continue;
        Section s;
        s.title = line;
        s.line = i;
        _sections.push_back (s);
    }
}

void ManualWindow::Content::JumpToLine (int line_index)
{
    if (line_index < 0 || line_index >= (int) _lines.size())
        return;
    // 富文本：按"源行 -> 块 y"跳转，再让 Viewport 滚过去（上面留 12px 余量）。
    // ★ 排版是分片的，目标块可能还没排到（y 还是 0）——先排完再算，
    // 否则点目录会跳到文档顶部。
    _body.FinishLayoutNow();
    const int y = juce::jmax (0, _body.GetYForSourceLine (line_index) - 12);
    _body_view.setViewPosition (0, y);
}

void ManualWindow::Content::ApplyFilter (const juce::String& query)
{
    _filtered_sections.clear();
    const auto q = query.trim().toLowerCase();
    if (q.isNotEmpty())
    {
        for (int i = 0; i < (int) _sections.size(); ++i)
        {
            if (_sections[(size_t) i].title.toLowerCase().contains (q))
                _filtered_sections.push_back (i);
        }
        // 标题没命中时，退一步：搜正文，命中行所在的**上一个标题**算命中章节。
        if (_filtered_sections.empty())
        {
            for (int i = 0; i < (int) _lines.size(); ++i)
            {
                if (! _lines[(size_t) i].toLowerCase().contains (q))
                    continue;
                int owner = -1;
                for (int s = 0; s < (int) _sections.size(); ++s)
                    if (_sections[(size_t) s].line <= i)
                        owner = s;
                if (owner >= 0
                    && std::find (_filtered_sections.begin(), _filtered_sections.end(), owner)
                           == _filtered_sections.end())
                    _filtered_sections.push_back (owner);
            }
        }
    }
    _outline.updateContent();
    _outline.repaint();
}

void ManualWindow::Content::textEditorTextChanged (juce::TextEditor& editor)
{
    if (&editor == &_search)
        ApplyFilter (editor.getText());
}

void ManualWindow::Content::timerCallback()
{
    // 正文改成自绘后不再需要"把光标挪回开头"，这里只负责收尾。
    stopTimer();
}

void ManualWindow::Content::resized()
{
    auto area = getLocalBounds().reduced (8);

    // （用户："把各个窗口的适配性改好一点"）：
    // 说明书被停靠到窄标签页（如右侧栏）时，旧的"目录 200px + 正文"会把正文
    // 挤成十几像素的一条残列（只剩几个字和滚动条）。窄宽度下让正文占满，
    // 目录与提示收起；搜索框仍可过滤/定位章节，宽窗口（≥ 480px）恢复双栏。
    const bool narrow = getWidth() < 480;

    auto top = area.removeFromTop (30);
    if (narrow)
    {
        _search.setBounds (top);
        _hint.setVisible (false);
    }
    else
    {
        _search.setBounds (top.removeFromLeft (juce::jmax (220, area.getWidth() / 3)));
        top.removeFromLeft (10);
        _hint.setBounds (top);
        _hint.setVisible (true);
    }

    _status.setBounds (area.removeFromBottom (20));
    area.removeFromBottom (6);

    if (narrow)
    {
        _outline.setVisible (false);
        _body_view.setBounds (area);
    }
    else
    {
        _outline.setVisible (true);
        _outline.setBounds (area.removeFromLeft (juce::jmax (200, area.getWidth() / 4)));
        area.removeFromLeft (8);
        _body_view.setBounds (area);
    }
    _body.SetViewWidth (_body_view.getMaximumVisibleWidth());
}

void ManualWindow::Content::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().panel_bg);

    // 正文自己的底色（Viewport 背景透出来会是纯黑，和正文形成的对比太硬）。
    g.setColour (august::ui::Theme::Current().canvas_bg);
    g.fillRect (_body_view.getBounds());
}

//==============================================================================
ManualWindow::ManualWindow (juce::String doc_file_name, juce::String initial_section)
    : juce::DocumentWindow (
          doc_file_name.containsIgnoreCase ("MCP")
              ? juce::String (u8"MCP 使用说明 · August")
              : juce::String (u8"使用说明书 · August"),
          august::ui::Theme::GetWindowBackground(), juce::DocumentWindow::allButtons,
          // ★ （用户："使用说明还是无法打开"）：最后一个参数是
          // **addToDesktop**，原先写的是 false —— 窗口对象建出来了、
          // 文档也读进来了（日志里 "manual: loaded / window opened" 全有），
          // 但它**从未被添加到桌面**，所以用户永远看不见。
          // 探针证据：isVisible()=1 而 isOnDesktop()=0。
          true),
      _content (doc_file_name, initial_section)
{
    setUsingNativeTitleBar (false);   // 与其他窗口统一深色自绘标题栏
    setContentNonOwned (&_content, false);
    setResizable (true, false);
    setResizeLimits (640, 420, 2400, 1600);
    centreWithSize (kDefaultWidth, kDefaultHeight);
    setVisible (true);

    // ★ 顺序：先让窗口出现在屏幕上，再读/排版文档（见 Content::LoadDocumentAsync）。
    _content.LoadDocumentAsync();
}

void ManualWindow::JumpToSection (const juce::String& section_title)
{
    _content.JumpToSection (section_title);
}

ManualWindow::~ManualWindow()
{
    clearContentComponent();
}

void ManualWindow::closeButtonPressed()
{
    // 的老规矩：closeButtonPressed 里**绝不同步销毁自己**。
    juce::Component::SafePointer<ManualWindow> safe (this);
    juce::Timer::callAfterDelay (0, [safe]
    {
        if (safe.getComponent() != nullptr)
            safe->setVisible (false);
    });
}

} // namespace august
