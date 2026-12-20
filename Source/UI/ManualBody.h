#pragma once

//==============================================================================
// 第 75 轮（用户："使用说明格式全是乱的"）：**说明书正文的富文本渲染**。
//
// 以前的做法是把 Markdown 原文直接塞进 `juce::TextEditor`（等宽字体）：
//   · `#`、`**`、`|` 全部原样露出；
//   · 表格靠"原文空格对齐"—— 中文字宽是英文两倍，**永远对不齐**；
//   · 没有层级，扫不到重点。
//
// 现在：解析成块（标题/段落/列表/表格/代码/引用/分割线），用 `TextLayout` 排版后自绘。
// 刻意只支持说明书里**真实出现**的语法（统计过：标题 36、表格 135 行、列表 90、粗体 163、
// 代码块 4、引用 19、分割线 20），不做完整的 CommonMark（那是引第三方库的活）。
//==============================================================================

#include <JuceHeader.h>

#include <memory>
#include <vector>

namespace august {

class ManualBody final : public juce::Component,
                         private juce::Timer
{
public:
    ManualBody();

    // 解析 + 重排（line 数组来自 .md 文件）。空数组 = 清空。
    void SetSource (const juce::StringArray& lines);

    // 宿主在 resized() 里给可用宽度；宽度变了才重排。
    void SetViewWidth (int width);

    // 目录跳转：返回某个源行所在的 y（找不到返回 0）。
    int GetYForSourceLine (int line) const;

    //==========================================================================
    // 第 155 轮（用户："打开使用说明加载太慢"）：
    //
    // 以前 SetSource 里把 700 多个块**同步**排完，实测 1283 行 / 4.3 万字符要
    // 2.6 秒（逐字形解析中文约 26µs/字，Debug 下更慢），点开说明书窗口就是
    // 两秒多的白屏。
    //
    // 现在分片：SetSource 只解析 + 同步排开头一小片（保证窗口一出来就有内容），
    // 其余交给 60Hz 定时器，每片约 10ms。
    //   ★ 块的位置在**排完那一刻**才固定，总高度单调增长 —— 已显示的内容
    //     永远不会因为后面的块排完而跳动（用"估算高度"的做法就会回跳）。
    //   ★ 目录跳转/截图探针需要完整布局，先调 FinishLayoutNow()。
    //==========================================================================
    void FinishLayoutNow();
    bool IsLayoutComplete() const noexcept { return _layout_complete; }
    int GetLaidOutBlockCount() const noexcept { return (int) _next_block; }
    int GetBlockCount() const noexcept { return (int) _blocks.size(); }

    int GetContentHeight() const noexcept { return _height; }

    void paint (juce::Graphics& g) override;

private:
    enum class Kind { kH1, kH2, kH3, kH4, kText, kBullet, kNumbered, kQuote, kCode, kTable, kDivider };

    struct Block
    {
        Kind kind = Kind::kText;
        juce::String text;
        juce::String marker;                              // 列表符号/编号（• / 3.）
        int indent = 0;                                   // 列表缩进级
        int text_indent = 0;                              // 列表文字缩进像素
        std::vector<juce::StringArray> rows;              // 表格：每行的单元格
        std::vector<int> col_widths;
        std::vector<std::vector<std::unique_ptr<juce::TextLayout>>> cells;   // [row][col]
        std::vector<int> row_heights;
        int src_line = 0;
        int y = 0;
        int height = 0;
        std::unique_ptr<juce::TextLayout> layout;
        bool header = false;                              // 表格首行
    };

    void Parse (const juce::StringArray& lines);
    void Relayout();
    void LayOutBlock (Block& block, int width);
    void LayOutTable (Block& block, int width);

    // 分片排版：排到时间预算用完或块排完；返回 true 表示还有剩余。
    bool LayOutNextChunk (double budget_ms);
    void PublishSize();

    // 第 155 轮：Timer（60Hz 把剩下的块排完）。
    void timerCallback() override;

    static juce::String StripInline (const juce::String& text);
    static void AppendInline (juce::AttributedString& out, const juce::String& text);
    static void AppendWithColour (juce::AttributedString& out, const juce::String& text,
                                  const juce::Font& base, juce::Colour colour);

    std::vector<Block> _blocks;
    juce::StringArray _source;
    int _view_width = 600;
    int _height = 1;

    // 增量排版状态（第 155 轮）。
    int _laid_width = -1;              // 当前这轮排版用的内容宽度（-1 = 还没排过）
    std::size_t _next_block = 0;       // 下一个要排的块下标
    int _cursor_y = 0;                 // 下一块的 y（只累加已排完的块）
    bool _layout_complete = true;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ManualBody)
};

} // namespace august
