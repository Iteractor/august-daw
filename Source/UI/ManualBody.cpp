#include "ManualBody.h"
#include "Theme.h"

namespace august {
static juce::Colour kDivider() { return august::ui::Theme::Current().grid_line; }
static juce::Colour kTableLine() { return august::ui::Theme::Current().grid_line; }
static juce::Colour kTableHeadBg() { return august::ui::Theme::Current().panel_bg; }
static juce::Colour kQuoteBar() { return august::ui::Theme::Current().grid_line; }
static juce::Colour kCodeBg() { return august::ui::Theme::Current().control_bg; }
static juce::Colour kCodeText() { return august::ui::Theme::Current().text; }
static juce::Colour kAccent() { return august::ui::Theme::Current().accent; }
static juce::Colour kDimText() { return august::ui::Theme::Current().dim_text; }
static juce::Colour kBodyText() { return august::ui::Theme::Current().text; }
static juce::Colour kTitle4() { return august::ui::Theme::Current().text; }
static juce::Colour kTitle3() { return august::ui::Theme::Current().text; }
static juce::Colour kTitle2() { return august::ui::Theme::Current().text; }
static juce::Colour kTitle1() { return august::ui::Theme::Current().text; }

namespace {

constexpr int kMargin = 20;          // 左右留白
constexpr int kCellPadX = 9;         // 表格单元格横向内边距
constexpr int kCellPadY = 6;         // 表格单元格纵向内边距
constexpr int kCodePad = 12;         // 代码块内边距














juce::Font MakeFont (float size, bool bold = false, bool mono = false)
{
    //==========================================================================
    // 第 81 轮（用户："使用说明书有格式不对的地方"）：
    // 说明书里有 `⌨` `⚙` `✓` `▶` 这类符号，默认无衬线字体里**没有字形** ——
    // 渲染出来是空白（"点右上角「⚙ 设置」"变成"点右上角「 设置」"）。
    // 给正文字体挂一串回退字体：中文走雅黑，符号/emoji 走 Segoe UI Symbol/Emoji。
    // 代码块不挂（框线字符要按等宽对齐）。
    //==========================================================================
    juce::FontOptions options (
        mono ? juce::Font::getDefaultMonospacedFontName()
             : juce::Font::getDefaultSansSerifFontName(),
        size, bold ? juce::Font::bold : juce::Font::plain);

    if (! mono)
        options = options.withFallbacks ({ "Microsoft YaHei UI", "Microsoft YaHei",
                                           "Segoe UI Symbol", "Segoe UI Emoji", "SimSun" });

    return juce::Font (options);
}

juce::String RemovePrefix (const juce::String& line)
{
    auto t = line.trimStart();
    int i = 0;
    while (i < t.length() && t[i] == '#')
        ++i;
    return t.substring (i).trimStart();
}

int CountHashes (const juce::String& line)
{
    int i = 0;
    while (i < line.length() && line[i] == '#')
        ++i;
    return i;
}

bool LooksLikeTableDivider (const juce::String& line)
{
    auto t = line.trim();
    if (! t.startsWith ("|"))
        return false;
    for (auto c : t)
        if (c != '|' && c != '-' && c != ':' && c != ' ')
            return false;
    return t.contains ("-");
}

// Font::getStringWidthFloat 在 JUCE 8 已弃用（会按整段文本算，忽略 kerning），
// 这里用 GlyphArrangement 精确量一下——只在排版时调用，开销可以接受。
float MeasureTextWidth (const juce::Font& font, const juce::String& text)
{
    juce::GlyphArrangement glyphs;
    glyphs.addLineOfText (font, text, 0.0f, 0.0f);
    // ★ 第二个参数是**字形数量**，不是"到末尾"（传 -1 会当成 0 个 -> 宽度恒为 0，
    //   所有列宽退化成 padding，表格被压成一条竖线 —— 第 75 轮踩过）。
    return glyphs.getBoundingBox (0, glyphs.getNumGlyphs(), true).getWidth();
}

juce::StringArray SplitTableRow (const juce::String& line)
{
    auto t = line.trim();
    if (t.startsWith ("|"))
        t = t.substring (1);
    if (t.endsWith ("|"))
        t = t.dropLastCharacters (1);

    juce::StringArray cells;
    cells.addTokens (t, "|", {});
    for (auto& c : cells)
        c = c.trim();
    return cells;
}

} // namespace

//==============================================================================
ManualBody::ManualBody()
{
    setWantsKeyboardFocus (false);
}

void ManualBody::SetSource (const juce::StringArray& lines)
{
    _source = lines;
    Parse (lines);
    // 换了一份文档：块全变了，_laid_width 的"已排完"判据作废。
    _laid_width = -1;
    _layout_complete = false;
    Relayout();
}

void ManualBody::SetViewWidth (int width)
{
    // 第 83 轮（用户 15："优化说明书渲染" / 评审 B 类："正文 880px 通栏、行宽过密"）：
    // 正文给一个阅读舒适的最大行宽。窗口再宽也不把一行拉到 1600px（眼睛来回扫很累），
    // 右侧留白由 Viewport 的背景填，组件本身宽度就是内容宽度。
    const int clamped = juce::jlimit (200, 840, width);
    if (clamped == _view_width)
        return;
    _view_width = clamped;
    Relayout();
}

//==============================================================================
void ManualBody::Parse (const juce::StringArray& lines)
{
    _blocks.clear();

    for (int i = 0; i < lines.size(); ++i)
    {
        const auto raw = lines[i];
        const auto trimmed = raw.trim();
        if (trimmed.isEmpty())
            continue;

        // ---- 代码块 ----
        if (trimmed.startsWith ("```"))
        {
            Block block;
            block.kind = Kind::kCode;
            block.src_line = i;
            juce::StringArray code;
            for (++i; i < lines.size(); ++i)
            {
                if (lines[i].trim().startsWith ("```"))
                    break;
                code.add (lines[i]);
            }
            block.text = code.joinIntoString ("\n");
            _blocks.push_back (std::move (block));
            continue;
        }

        // ---- 表格 ----
        if (trimmed.startsWith ("|"))
        {
            Block block;
            block.kind = Kind::kTable;
            block.src_line = i;
            for (; i < lines.size(); ++i)
            {
                const auto row = lines[i].trim();
                if (! row.startsWith ("|"))
                {
                    --i;   // 交还给外层循环
                    break;
                }
                if (LooksLikeTableDivider (row))
                    continue;   // 表头下面的 |---|---| 只是分隔
                block.rows.push_back (SplitTableRow (row));
            }
            if (i >= lines.size())
                --i;

            if (! block.rows.empty())
                _blocks.push_back (std::move (block));
            continue;
        }

        // ---- 标题 ----
        if (raw.startsWith ("#"))
        {
            const int level = CountHashes (raw);
            Block block;
            block.kind = level <= 1 ? Kind::kH1
                         : level == 2 ? Kind::kH2
                         : level == 3 ? Kind::kH3
                                      : Kind::kH4;
            block.text = RemovePrefix (raw);
            block.src_line = i;
            _blocks.push_back (std::move (block));
            continue;
        }

        // ---- 分割线 ----
        if (trimmed == "---" || trimmed == "***" || trimmed == "___")
        {
            Block block;
            block.kind = Kind::kDivider;
            block.src_line = i;
            _blocks.push_back (std::move (block));
            continue;
        }

        // ---- 引用 ----
        if (trimmed.startsWith (">"))
        {
            Block block;
            block.kind = Kind::kQuote;
            block.text = trimmed.substring (1).trimStart();
            block.src_line = i;
            _blocks.push_back (std::move (block));
            continue;
        }

        // ---- 列表（无序 / 有序）----
        {
            const int leading = raw.length() - raw.trimStart().length();
            const int indent = juce::jlimit (0, 4, leading / 2);
            const auto t = raw.trimStart();

            if (t.startsWith ("- ") || t.startsWith ("* ") || t.startsWith ("+ "))
            {
                Block block;
                block.kind = Kind::kBullet;
                block.indent = indent;
                block.marker = juce::String::fromUTF8 ("\xe2\x80\xa2");
                block.text = t.substring (2);
                block.src_line = i;
                _blocks.push_back (std::move (block));
                continue;
            }

            int digits = 0;
            while (digits < t.length() && juce::CharacterFunctions::isDigit (t[digits]))
                ++digits;
            if (digits > 0 && digits < 4 && t.substring (digits).startsWith (". "))
            {
                Block block;
                block.kind = Kind::kNumbered;
                block.indent = indent;
                block.marker = t.substring (0, digits) + ".";
                block.text = t.substring (digits + 1).trimStart();
                block.src_line = i;
                _blocks.push_back (std::move (block));
                continue;
            }
        }

        //==========================================================================
        // ---- 列表续行（第 81 轮）----
        // 说明书里列表项经常写成两行：
        //     2. **本地模型（Ollama / LM Studio）**：服务器地址 …
        //        API Key 留空：…
        // 第二行是"缩进的普通行"。旧解析把它当成一个独立段落 →
        // 缩进丢了、跟列表项断开、字号/颜色也变了（用户说的"格式不对"）。
        // Markdown 语义里这就是**同一个列表项的软换行**，这里并回上一项。
        //==========================================================================
        {
            const int leading = raw.length() - raw.trimStart().length();
            const bool previous_is_list = ! _blocks.empty()
                                          && (_blocks.back().kind == Kind::kBullet
                                              || _blocks.back().kind == Kind::kNumbered);
            if (leading >= 2 && previous_is_list
                && ! trimmed.startsWith ("|") && ! trimmed.startsWith (">")
                && ! trimmed.startsWith ("#") && ! trimmed.startsWith ("```"))
            {
                _blocks.back().text += " ";
                _blocks.back().text += trimmed;
                continue;
            }
        }

        // ---- 普通段落 ----
        Block block;
        block.kind = Kind::kText;
        block.text = raw.trim();
        block.src_line = i;
        _blocks.push_back (std::move (block));
    }
}

//==============================================================================
void ManualBody::Relayout()
{
    const int inner = juce::jmax (120, _view_width - 2 * kMargin);

    // 宽度没变且已经排完 → 什么都不用做。
    // ★ 以前这里无条件重排：说明书窗口每拖动一次大小就重排 2.6 秒（比打开还卡）。
    if (inner == _laid_width && _layout_complete)
        return;

    _laid_width = inner;
    _next_block = 0;
    _cursor_y = 14;
    _layout_complete = false;

    // 丢掉上一轮的排版结果（宽度变了，行数/列宽全部作废）。
    for (auto& block : _blocks)
    {
        block.y = 0;
        block.height = 0;
        block.layout.reset();
        block.cells.clear();
        block.row_heights.clear();
    }

    // 第一片同步排：窗口一出来就能看到开头一屏，不出现空白。
    LayOutNextChunk (12.0);

    if (! _layout_complete)
        startTimerHz (60);
    else
        stopTimer();
}

void ManualBody::FinishLayoutNow()
{
    stopTimer();
    while (! _layout_complete)
        LayOutNextChunk (1000.0);
}

bool ManualBody::LayOutNextChunk (double budget_ms)
{
    const int inner = juce::jmax (120, _view_width - 2 * kMargin);
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    const int start_y = _cursor_y;

    while (_next_block < _blocks.size())
    {
        auto& block = _blocks[_next_block];

        // 块间距：标题前面留得多，段落之间少。
        switch (block.kind)
        {
            case Kind::kH1: _cursor_y += 16; break;
            case Kind::kH2: _cursor_y += 20; break;
            case Kind::kH3: _cursor_y += 16; break;
            case Kind::kH4: _cursor_y += 12; break;
            case Kind::kDivider: _cursor_y += 10; break;
            default: _cursor_y += 6; break;
        }

        block.y = _cursor_y;
        LayOutBlock (block, inner);
        _cursor_y += block.height;
        ++_next_block;

        // 预算只在**排完一整块之后**检查：块的位置一旦写下去就不再变，
        // 中途放弃会让这一块的高度/位置和后面累加的 y 对不上。
        if (juce::Time::getMillisecondCounterHiRes() - t0 >= budget_ms)
            break;
    }

    if (_next_block >= _blocks.size())
        _layout_complete = true;

    PublishSize();
    repaint (0, juce::jmax (0, start_y - 8), getWidth(),
             juce::jmax (1, _cursor_y - start_y + 8));
    return ! _layout_complete;
}

void ManualBody::PublishSize()
{
    const int h = juce::jmax (1, _cursor_y + 26);
    if (h == _height && getWidth() == _view_width)
        return;
    _height = h;
    setSize (_view_width, _height);
}

void ManualBody::timerCallback()
{
    if (_layout_complete)
    {
        stopTimer();
        return;
    }

    // 每片 10ms：60Hz 下约 1.6 秒排完全文（Debug），且消息循环不被占死，
    // 窗口可以先画出来、能滚动、能点目录。
    if (! LayOutNextChunk (10.0))
        stopTimer();
}

void ManualBody::LayOutBlock (Block& block, int width)
{
    switch (block.kind)
    {
        case Kind::kDivider:
            block.height = 1;
            return;

        case Kind::kCode:
        {
            block.layout = std::make_unique<juce::TextLayout>();
            juce::AttributedString text;
            text.append (block.text, MakeFont (12.8f, false, true), kCodeText());
            // 第 83 轮：代码块按**字符**换行。默认按词换行时，没有空格的中文长行
            // 会一直往右伸出边界被裁掉（评审里"代码块长行裁切"就是这么来的）。
            text.setWordWrap (juce::AttributedString::byChar);
            block.layout->createLayout (text, (float) juce::jmax (60, width - 2 * kCodePad));
            block.height = (int) std::ceil (block.layout->getHeight()) + 2 * kCodePad;
            return;
        }

        case Kind::kTable:
            LayOutTable (block, width);
            return;

        default:
            break;
    }

    // 标题 / 段落 / 列表 / 引用
    juce::AttributedString text;

    if (block.kind == Kind::kBullet || block.kind == Kind::kNumbered)
    {
        const int indent = 12 + block.indent * 18;
        block.text_indent = indent;

        if (block.marker.isNotEmpty())
            text.append (block.marker + "  ", MakeFont (14.0f), kDimText());

        AppendInline (text, block.text);

        block.layout = std::make_unique<juce::TextLayout>();
        block.layout->createLayout (text, (float) juce::jmax (60, width - indent));
        block.height = (int) std::ceil (block.layout->getHeight());
        return;
    }

    if (block.kind == Kind::kQuote)
    {
        // 第 81 轮：引用块也要解析行内 **粗体** / `代码` ——
        // 之前直接 append 原文，于是说明书开头的注意事项满屏都是字面量 `**`。
        AppendWithColour (text, block.text, MakeFont (13.5f),
                          august::ui::Theme::Current().dim_text);
        block.layout = std::make_unique<juce::TextLayout>();
        block.layout->createLayout (text, (float) juce::jmax (60, width - 18));
        block.height = juce::jmax (18, (int) std::ceil (block.layout->getHeight()) + 4);
        return;
    }

    float size = 13.5f;
    bool bold = false;
    juce::Colour colour = kBodyText();

    switch (block.kind)
    {
        case Kind::kH1: size = 21.0f; bold = true; colour = kTitle1(); break;
        case Kind::kH2: size = 17.5f; bold = true; colour = kTitle2(); break;
        case Kind::kH3: size = 15.0f; bold = true; colour = kTitle3(); break;
        case Kind::kH4: size = 13.8f; bold = true; colour = kTitle4(); break;
        default: break;
    }

    juce::AttributedString heading;
    if (bold)
        heading.append (StripInline (block.text), MakeFont (size, true), colour);
    else
        AppendInline (heading, block.text);

    block.layout = std::make_unique<juce::TextLayout>();
    block.layout->createLayout (heading, (float) juce::jmax (60, width));
    block.height = (int) std::ceil (block.layout->getHeight());

    if (bold)
        block.height += 2;   // 大字收尾别贴下一行
}

void ManualBody::LayOutTable (Block& block, int width)
{
    if (block.rows.empty())
    {
        block.height = 1;
        return;
    }

    int columns = 0;
    for (const auto& row : block.rows)
        columns = juce::jmax (columns, row.size());
    if (columns <= 0)
    {
        block.height = 1;
        return;
    }

    const auto body_font = MakeFont (13.2f);
    const auto head_font = MakeFont (13.2f, true);

    // 1) 自然宽度：每列取最长单元格的文本宽度 + 内边距
    std::vector<float> natural ((size_t) columns, 0.0f);
    for (const auto& row : block.rows)
        for (int c = 0; c < row.size(); ++c)
            natural[(size_t) c] = juce::jmax (natural[(size_t) c],
                                              MeasureTextWidth (body_font, StripInline (row[c]))
                                                  + 2.0f * kCellPadX + 4.0f);

    float total = 0.0f;
    for (auto w : natural)
        total += w;

    // 2) 先按内容定宽：放得下用自然宽度，放不下按比例压缩（每列不小于 72）
    block.col_widths.assign ((size_t) columns, 0);
    if (total <= (float) width)
    {
        for (int c = 0; c < columns; ++c)
            block.col_widths[(size_t) c] = (int) std::ceil (natural[(size_t) c]);
    }
    else
    {
        const float scale = (float) width / juce::jmax (1.0f, total);
        for (int c = 0; c < columns; ++c)
            block.col_widths[(size_t) c] = juce::jmax (72, (int) (natural[(size_t) c] * scale));
    }

    // 2b) 第 81 轮（用户："使用说明书有格式不对的地方"）：
    //     按自然宽度排出来的表格常常只占页面一半（右半边大片空白、列被挤得换行，
    //     比如键盘表里 "A S D F G H J K L ; '" 被硬拆成两行）。
    //     把**剩余宽度按比例补到各列**，让表格右缘对齐页面、内容不再乱折行。
    {
        int used = 0;
        for (auto w : block.col_widths)
            used += w;
        const int spare = width - used;
        if (spare > 2 && columns > 0)
        {
            float natural_sum = 0.0f;
            for (auto w : natural)
                natural_sum += w;
            if (natural_sum <= 0.0f)
                natural_sum = (float) columns;

            int given = 0;
            for (int c = 0; c < columns - 1; ++c)
            {
                const int add = (int) ((float) spare * natural[(size_t) c] / natural_sum);
                block.col_widths[(size_t) c] += add;
                given += add;
            }
            block.col_widths[(size_t) (columns - 1)] += spare - given;   // 余数给最后一列
        }
    }

    // 3) 逐格排版（单元格内允许换行）
    // 注意：不能 assign(count, {}) —— vector<unique_ptr> 的 fill 版本要拷贝。
    block.cells.clear();
    block.cells.resize (block.rows.size());
    block.row_heights.assign (block.rows.size(), 0);

    for (size_t r = 0; r < block.rows.size(); ++r)
    {
        const auto& row = block.rows[r];
        // vector<unique_ptr> 不能 resize（要拷贝），用"整份替换"的方式初始化。
        block.cells[r] = std::vector<std::unique_ptr<juce::TextLayout>> ((size_t) columns);

        int row_height = 0;
        for (int c = 0; c < columns; ++c)
        {
            const auto cell_text = c < row.size() ? row[c] : juce::String();
            juce::AttributedString text;
            const bool is_head = (r == 0);
            AppendWithColour (text, cell_text, is_head ? head_font : body_font,
                              is_head ? august::ui::Theme::Current().text : kBodyText());

            auto layout = std::make_unique<juce::TextLayout>();
            layout->createLayout (text, (float) juce::jmax (30, block.col_widths[(size_t) c]
                                                                    - 2 * kCellPadX));
            row_height = juce::jmax (row_height, (int) std::ceil (layout->getHeight()));
            block.cells[r][(size_t) c] = std::move (layout);
        }

        block.row_heights[r] = row_height + 2 * kCellPadY;
        block.header = true;
    }

    int total_height = 0;
    for (auto h : block.row_heights)
        total_height += h;
    block.height = total_height;
}

//==============================================================================
juce::String ManualBody::StripInline (const juce::String& text)
{
    juce::String out;
    for (int i = 0; i < text.length(); ++i)
    {
        if (text[i] == '*' && i + 1 < text.length() && text[i + 1] == '*')
        {
            ++i;
            continue;
        }
        if (text[i] == '`')
            continue;
        out += text[i];
    }
    return out;
}

void ManualBody::AppendInline (juce::AttributedString& out, const juce::String& text)
{
    AppendWithColour (out, text, MakeFont (14.0f), kBodyText());
}

void ManualBody::AppendWithColour (juce::AttributedString& out, const juce::String& text,
                                   const juce::Font& base, juce::Colour colour)
{
    const auto bold = MakeFont (base.getHeight(), true);
    const auto code = MakeFont (juce::jmax (11.0f, base.getHeight() - 1.0f), false, true);

    juce::String plain;
    const auto flush = [&]
    {
        if (plain.isNotEmpty())
        {
            out.append (plain, base, colour);
            plain.clear();
        }
    };

    for (int i = 0; i < text.length();)
    {
        if (text[i] == '*' && i + 1 < text.length() && text[i + 1] == '*')
        {
            const int close = text.indexOf (i + 2, "**");
            if (close > i + 2)
            {
                flush();
                out.append (text.substring (i + 2, close), bold,
                            august::ui::Theme::Current().text);
                i = close + 2;
                continue;
            }
        }

        if (text[i] == '`')
        {
            const int close = text.indexOf (i + 1, "`");
            if (close > i + 1)
            {
                flush();
                out.append (text.substring (i + 1, close), code, kCodeText());
                i = close + 1;
                continue;
            }
        }

        plain += text[i];
        ++i;
    }

    flush();
}

//==============================================================================
int ManualBody::GetYForSourceLine (int line) const
{
    int best_y = 0;
    // 只认已经排完的块（未排的块 y 还是 0，拿它算会跳回顶部）。
    const std::size_t count = juce::jmin (_next_block, _blocks.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto& block = _blocks[i];
        if (block.src_line <= line)
            best_y = juce::jmax (0, block.y - 8);
        else
            break;
    }
    return best_y;
}

void ManualBody::paint (juce::Graphics& g)
{
    const int inner = juce::jmax (120, _view_width - 2 * kMargin);

    // 只画已经排完的块（分片排版期间后面的块还没有位置）。
    const std::size_t count = juce::jmin (_next_block, _blocks.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto& block = _blocks[i];
        const auto area = juce::Rectangle<int> (kMargin, block.y, inner, block.height);

        switch (block.kind)
        {
            case Kind::kDivider:
                g.setColour (kDivider());
                g.fillRect (kMargin, block.y, inner, 1);
                break;

            case Kind::kCode:
            {
                g.setColour (kCodeBg());
                g.fillRoundedRectangle (area.toFloat(), august::ui::kCornerPanel);
                if (block.layout != nullptr)
                    block.layout->draw (g, area.reduced (kCodePad).toFloat());
                break;
            }

            case Kind::kQuote:
            {
                g.setColour (kQuoteBar());
                g.fillRect (kMargin, block.y + 2, 3, juce::jmax (4, block.height - 4));
                if (block.layout != nullptr)
                    block.layout->draw (g, area.withTrimmedLeft (14).toFloat());
                break;
            }

            case Kind::kTable:
            {
                int y = block.y;
                int x = kMargin;
                int width_total = 0;
                for (auto w : block.col_widths)
                    width_total += w;

                // 表头底色
                if (! block.row_heights.empty())
                {
                    g.setColour (kTableHeadBg());
                    g.fillRect (kMargin, block.y, width_total, block.row_heights.front());
                }

                for (size_t r = 0; r < block.cells.size(); ++r)
                {
                    x = kMargin;
                    for (size_t c = 0; c < block.cells[r].size(); ++c)
                    {
                        const int cw = block.col_widths[c];
                        const auto cell = juce::Rectangle<int> (x, y, cw, block.row_heights[r]);
                        if (block.cells[r][c] != nullptr)
                            block.cells[r][c]->draw (
                                g, cell.reduced (kCellPadX, kCellPadY).toFloat());
                        x += cw;
                    }
                    y += block.row_heights[r];

                    g.setColour (kTableLine());
                    g.fillRect (kMargin, y - 1, width_total, 1);
                }

                // 竖线
                g.setColour (kTableLine());
                int vx = kMargin;
                g.fillRect (vx, block.y, 1, block.height);
                for (auto cw : block.col_widths)
                {
                    vx += cw;
                    g.fillRect (vx - 1, block.y, 1, block.height);
                }
                break;
            }

            case Kind::kBullet:
            case Kind::kNumbered:
                if (block.layout != nullptr)
                    block.layout->draw (g, area.withTrimmedLeft (block.text_indent).toFloat());
                break;

            default:
                if (block.layout != nullptr)
                    block.layout->draw (g, area.toFloat());
                break;
        }
    }
}

} // namespace august
