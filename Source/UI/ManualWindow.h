#pragma once

#include <JuceHeader.h>
#include "ManualBody.h"

#include <vector>

namespace august {

//==============================================================================
// 第 55 轮（用户要求"把说明书也放到程序主界面"）：内嵌**使用说明书**。
//
// 为什么不是"点开 .md 文件"：
//   · 用户装了软件不一定去找 docs/ 目录；
//   · 用系统默认程序打开 .md，Windows 上多半没有合适的查看器（变成记事本乱码）。
// 所以做成程序内窗口：左侧目录（按 ## 标题自动生成）+ 右侧正文 + 顶部搜索框。
//
// 渲染策略：
//   第 75 轮之前是"Markdown 原样塞进 TextEditor"—— `#`、`**`、`|` 全露出来，
//   而且中文表格靠原文空格对齐**永远对不齐**（中文字宽是英文两倍）。
//   现在由 `ManualBody` 解析成块（标题/段落/列表/表格/代码/引用/分割线）后自绘排版，
//   见 `Source/UI/ManualBody.h`。
//==============================================================================
class ManualWindow final : public juce::DocumentWindow
{
public:
    // 第 65 轮（用户："让用户能更简单地使用 MCP"）：可以指定要打开哪一份文档。
    //   默认 = 主说明书（使用说明书-各界面详解.md）；
    //   设置窗口的「打开使用说明」传 "MCP使用说明.md"。
    // 第 79 轮：`initial_section` = 打开后直接跳到哪一节
    // （各窗口右上角的「书」按钮会传当前界面对应的章节标题）。
    explicit ManualWindow (juce::String doc_file_name = juce::String(),
                           juce::String initial_section = juce::String());
    ~ManualWindow() override;

    void closeButtonPressed() override;

    // 跳到指定章节（标题做"包含"匹配；空串 = 不动）。窗口已开时也能用。
    void JumpToSection (const juce::String& section_title);

    static constexpr int kDefaultWidth = 980;
    static constexpr int kDefaultHeight = 700;

public:
    //==========================================================================
    // 说明：Content 是 public —— 目录数据源 ManualContentsModel 在 .cpp 里定义，
    // 需要访问它的私有成员（_sections / _filtered_sections / JumpToLine）。
    class Content final : public juce::Component,
                          private juce::Timer,
                          private juce::TextEditor::Listener
    {
    public:
        // 目录数据源（.cpp 里的 ManualContentsModel）需要直接读章节表。
        friend class ManualContentsModel;

        explicit Content (juce::String doc_file_name = juce::String(),
                          juce::String initial_section = juce::String());

        // 跳到指定章节（文档还没读完时先记下来，读完再跳）。
        void JumpToSection (const juce::String& section_title);
        void resized() override;
        void paint (juce::Graphics& g) override;

        // 第 66 轮：**先把窗口显示出来，再读文档**。
        // 以前所有工作都在构造函数里做，18 KB 的正文 + TextEditor 排版会把
        // 消息线程占住 2~3 秒 —— 用户点「使用说明」后看起来毫无反应
        //（又一次"打不开"的体感）。现在窗口立刻出现，正文稍后填入。
        void LoadDocumentAsync();

        // 第 75 轮：同步加载。探针（没有消息循环，callAsync 永不派发）用它才能截到
        // 真实排版；正常路径仍然走 LoadDocumentAsync（窗口先出现，文档后填）。
        void LoadDocumentNow();

    private:
        void textEditorTextChanged (juce::TextEditor& editor) override;
        void timerCallback() override;

        void LoadDocument();
        void BuildOutline();
        void JumpToLine (int line_index);
        void ApplyFilter (const juce::String& query);

        juce::String _doc_file_name;

        juce::TextEditor _search;
        juce::Label _hint;
        juce::ListBox _outline;
        juce::Viewport _body_view;   // 第 75 轮：正文改成自绘富文本（不再用 TextEditor）
        ManualBody _body;
        juce::Label _status;

        std::vector<juce::String> _lines;              // 全文
        struct Section { juce::String title; int line = 0; };
        std::vector<Section> _sections;                // 目录（## 及以上）
        std::vector<int> _filtered_sections;           // 搜索命中（存 _sections 下标）
        bool _loaded = false;
        juce::String _pending_section;   // 读完文档后要跳的章节（第 79 轮）


        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Content)
    };

    Content _content;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ManualWindow)
};

} // namespace august
