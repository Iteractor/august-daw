#include "AiChatWindow.h"
#include "Theme.h"

#include "Ai/AiChatHistory.h"
#include "AppLog.h"
#include "AppSettings.h"
#include "Mcp/McpJson.h"
#include "UI/ManualWindow.h"
#include "UiAnim.h"
#include "ManualButton.h"   // 第 79 轮：右上角「书」按钮

#include <atomic>
#include <thread>

namespace august
{

namespace
{

//==============================================================================
// 聊天记录（可滚动的富文本区域）。
//
// 为什么不用 TextEditor：JUCE 的 TextEditor **不支持自动换行**，中文长句会变成
// 一条横向滚动的长线；而且它只能整篇一个颜色。这里用 AttributedString +
// TextLayout 自己排版：按字符换行（中文没有空格，byWord 会溢出），每条消息
// 一个颜色，超长聊天只保留最近若干条。
//==============================================================================
class TranscriptComponent final : public juce::Component
{
public:
    enum class Role { kUser, kAssistant, kTool, kError, kSystem };

    void Clear()
    {
        _entries.clear();
        setSize (juce::jmax (1, _width), 1);
    }

    // rebuild_now=false：批量灌历史时用（见 EndBatch）——每次都全量重排是 O(N²)。
    void Add (Role role, const juce::String& text, bool rebuild_now = true)
    {
        Entry entry;
        entry.role = role;
        entry.text = text;
        _entries.push_back (std::move (entry));

        // 聊天太长会拖慢排版：只留最近 200 条（工具返回的预览本来就有截断）。
        constexpr size_t kMaxEntries = 60;   // 第 73 轮：200 条一次排版在 Debug 下要好几秒
        if (_entries.size() > kMaxEntries)
            _entries.erase (_entries.begin(), _entries.begin() + (long) (_entries.size() - kMaxEntries));

        if (rebuild_now)
            Rebuild();
    }

    void EndBatch() { Rebuild(); }

    // 由窗口在布局时调用：宽度变了要重新排版（换行位置会变）。
    void SetWidth (int width)
    {
        const int clamped = juce::jmax (40, width);
        if (clamped == _width && _layout_ready)
            return;
        _width = clamped;
        _layout_ready = true;   // 有真实宽度了，之后才允许排版
        Rebuild();
    }

    void paint (juce::Graphics& g) override
    {
        august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().panel_bg);

        for (const auto& entry : _entries)
        {
            if (entry.layout == nullptr)
                continue;
            entry.layout->draw (g, juce::Rectangle<float> (
                                       (float) kPadding, (float) entry.y,
                                       (float) juce::jmax (10, _width - 2 * kPadding),
                                       (float) entry.height));
        }
    }

    int GetTotalHeight() const noexcept { return getHeight(); }

private:
    struct Entry
    {
        Role role = Role::kAssistant;
        juce::String text;
        std::unique_ptr<juce::TextLayout> layout;
        int y = 0;
        int height = 0;
    };

    // 第 144 轮：角色色改成主题语义色 —— 以前这里的红/橙/灰是另一套值，
    // 和「错误用 danger、提示用 warning」的全局约定对不上。
    static juce::Colour ColourFor (Role role)
    {
        const auto& t = august::ui::Theme::Current();
        switch (role)
        {
            case Role::kUser:      return t.accent;
            case Role::kAssistant: return t.text;
            case Role::kTool:      return t.warning;
            case Role::kError:     return t.danger;
            case Role::kSystem:    return t.dim_text;
        }
        return t.dim_text;
    }

    static juce::String PrefixFor (Role role)
    {
        switch (role)
        {
            case Role::kUser:      return juce::String (u8"你\n");
            case Role::kAssistant: return juce::String (u8"AI\n");
            case Role::kTool:      return juce::String (u8"⚙ ");
            case Role::kError:     return juce::String (u8"⚠ ");
            case Role::kSystem:    return juce::String (u8"· ");
        }
        return {};
    }

    void Rebuild()
    {
        // 窗口还没布局（viewport 宽 <= 0）时不要排版：否则会拿 40px 这种病态宽度
        // 把 200 条历史竖排成长度十几万的文本，一次 Rebuild 就要几秒（第 73 轮崩溃真因）。
        if (! _layout_ready)
        {
            setSize (juce::jmax (40, _width), 1);
            return;
        }

        const int width = juce::jmax (40, _width);
        int y = kPadding;

        juce::Font font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 13.0f,
                                           juce::Font::plain));
        juce::Font bold (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 13.0f,
                                           juce::Font::bold));

        for (auto& entry : _entries)
        {
            const auto colour = ColourFor (entry.role);

            juce::AttributedString text;
            text.setWordWrap (juce::AttributedString::byChar);
            text.append (PrefixFor (entry.role), bold, colour);
            text.append (entry.text, font, colour);

            auto layout = std::make_unique<juce::TextLayout>();
            layout->createLayout (text, (float) (width - 2 * kPadding));

            entry.y = y;
            entry.height = (int) std::ceil (layout->getHeight());
            entry.layout = std::move (layout);

            y += entry.height + kEntryGap;
        }

        setSize (width, juce::jmax (1, y + kPadding));
        repaint();
    }

    static constexpr int kPadding = 12;
    static constexpr int kEntryGap = 10;

    std::vector<Entry> _entries;
    int _width = 400;
    bool _layout_ready = false;   // 窗口布局给出真实宽度之前不排版
};

//==============================================================================
// 输入框：Enter 发送、Shift+Enter 换行。
// （JUCE 的多行 TextEditor 默认 Enter = 插入换行；聊天窗里必须反过来。）
//==============================================================================
class ChatInputEditor final : public juce::TextEditor
{
public:
    ChatInputEditor()
    {
        setMultiLine (true, true);
        setReturnKeyStartsNewLine (true);
        setScrollbarsShown (true);
        setTabKeyUsedAsCharacter (false);
        setFont (august::ui::UiFontOptions (14.0f));
    }

    std::function<void()> OnSend;

    bool keyPressed (const juce::KeyPress& key) override
    {
        if (key == juce::KeyPress::returnKey && ! key.getModifiers().isShiftDown())
        {
            if (OnSend)
                OnSend();
            return true;
        }
        return juce::TextEditor::keyPressed (key);
    }
};

juce::String MakeWelcomeText()
{
    return juce::String (u8"在这里直接告诉 AI 要做什么，例如：\n"
                         u8"  · 先看看这个工程，再告诉我它是什么风格\n"
                         u8"  · 新建一条乐器轨，写 8 小节 C 大调的钢琴，然后导出 WAV\n"
                         u8"  · 把鼓轨音量降 3 dB，并给我三条混音建议\n\n"
                         u8"第一次使用先点右上角「设置」：\n"
                         u8"  · 云端（DeepSeek / OpenAI 等）：填服务地址、模型名和 API Key；\n"
                         u8"  · 本地 Ollama / LM Studio：地址填 http://127.0.0.1:11434/v1，"
                         u8"API Key 可留空。\n"
                         u8"也可以点「MCP 说明」，用外部 AI 客户端连接本机 MCP 服务。");
}

} // namespace

//==============================================================================
class AiChatWindow::Content final : public juce::Component,
                                    private juce::Timer,
                                    private juce::ListBoxModel
{
public:
    Content (ListToolsFn list_tools, CallToolFn call_tool, ContextFn project_context,
             juce::File project_file)
        : _list_tools (std::move (list_tools)),
          _call_tool (std::move (call_tool)),
          _project_context (std::move (project_context)),
          _project_file (std::move (project_file))
    {
        //----------------------------------------------------------------------
        // 顶部
        //----------------------------------------------------------------------
        _title.setText (u8"AI 助手", juce::dontSendNotification);
        _title.setFont (august::ui::UiFontOptions (17.0f, juce::Font::bold));
        august::ui::Theme::BindColour (_title, juce::Label::textColourId, august::ui::ThemeSlot::text);
        addAndMakeVisible (_title);

        _status.setFont (august::ui::UiFontOptions (12.0f));
        august::ui::Theme::BindColour (_status, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
        addAndMakeVisible (_status);

        auto setup_button = [this] (juce::TextButton& button, const juce::String& text,
                                    const juce::String& tooltip)
        {
            button.setButtonText (text);
            button.setTooltip (tooltip);
            button.setWantsKeyboardFocus (false);
            addAndMakeVisible (button);
        };

        setup_button (_settings_button, u8"⚙ 设置",
                      u8"填写服务地址 / API Key / 模型；可打开「允许删除类操作」");
        setup_button (_clear_button, u8"清空", u8"清空当前对话（不影响工程）");
        addAndMakeVisible (_manual_button);   // 第 79 轮：「书」→ 说明书「2A. AI 助手」
        setup_button (_help_button, u8"MCP 说明",
                      u8"用外部 AI 客户端（Claude / DeepSeek / Cursor…）连接本机 MCP 服务");

        _settings_button.onClick = [this] { SetSettingsOpen (! _settings_open); };
        _clear_button.onClick = [this]
        {
            _controller.Cancel();
            _controller.ResetHistory();
            _transcript.Clear();
            _transcript.Add (TranscriptComponent::Role::kSystem, MakeWelcomeText());
            // 第 160 轮：清空是**显式**动作 —— 直接把这段会话的消息清掉再存
            //（SyncActiveSessionFromController 现在会拒绝"用空控制器覆盖非空记录"，
            //  那条保护是给"还没装回来"用的，用户主动清空不能走它）。
            const int index = ActiveIndex();
            if (index >= 0)
                _sessions[(size_t) index].messages.clear();
            SaveHistoryNow();   // 只清当前这段（其它对话原样保留）
            RefreshSessionList();
            ScrollToBottom();
            UpdateStatus();
        };
        _help_button.onClick = [this] { OpenMcpManual(); };

        //----------------------------------------------------------------------
        // 第 68 轮（用户："让每个工程可以开很多对话，对话记录要保存下来"）：
        // 左侧对话列表。一段对话 = 一个独立上下文（互不污染），
        // 全部跟着工程存盘（见 AiChatHistory 的 v2 格式）。
        //----------------------------------------------------------------------
        setup_button (_new_chat_button, u8"＋ 新对话",
                      u8"开一段新对话（当前对话会先保存）。每一段有独立的上下文与工具调用记录");
        setup_button (_delete_chat_button, u8"删除",
                      u8"删除选中的这段对话记录（不可恢复）");
        _new_chat_button.onClick = [this] { StartNewChat(); };
        _delete_chat_button.onClick = [this] { DeleteActiveChat(); };

        _session_list.setModel (this);
        _session_list.setRowHeight (30);
        august::ui::Theme::BindColour (_session_list, juce::ListBox::backgroundColourId, august::ui::ThemeSlot::canvas_bg);
        august::ui::Theme::BindColour (_session_list, juce::ListBox::outlineColourId, august::ui::ThemeSlot::grid_line);
        _session_list.setOutlineThickness (1);
        addAndMakeVisible (_session_list);

        //----------------------------------------------------------------------
        // 设置面板
        //----------------------------------------------------------------------
        auto setup_label = [this] (juce::Label& label, const juce::String& text)
        {
            label.setText (text, juce::dontSendNotification);
            label.setFont (august::ui::UiFontOptions (12.0f));
            august::ui::Theme::BindColour (label, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
            addAndMakeVisible (label);
        };

        setup_label (_base_url_label, u8"服务地址");
        setup_label (_api_key_label, u8"API Key");
        setup_label (_model_label, u8"模型");

        _base_url.setFont (august::ui::UiFontOptions (12.0f));
        _base_url.setTextToShowWhenEmpty (u8"https://api.deepseek.com/v1",
                                          august::ui::Theme::Current().dim_text);
        addAndMakeVisible (_base_url);

        _api_key.setFont (august::ui::UiFontOptions (12.0f));
        _api_key.setPasswordCharacter ('*');
        _api_key.setTextToShowWhenEmpty (u8"sk-…（云服务必填；本地 Ollama 可留空）",
                                        august::ui::Theme::Current().dim_text);
        addAndMakeVisible (_api_key);

        _model.setFont (august::ui::UiFontOptions (12.0f));
        _model.setTextToShowWhenEmpty (u8"deepseek-chat", august::ui::Theme::Current().dim_text);
        addAndMakeVisible (_model);

        _allow_destructive.setButtonText (u8"允许删除类操作（删轨道 / 删片段）");
        _allow_destructive.setTooltip (u8"默认关闭：AI 只会改参数、加内容，不会删东西。"
                                       u8"打开后每次删除仍可用 Ctrl+Z 一步撤回。");
        _allow_destructive.setWantsKeyboardFocus (false);
        addAndMakeVisible (_allow_destructive);

        setup_button (_save_settings_button, u8"保存设置", u8"写入 %APPDATA%/August/August.settings");
        setup_button (_test_button, u8"测试连接", u8"用当前地址/Key/模型发一条最小请求");

        _save_settings_button.onClick = [this] { SaveSettingsAndApply(); };
        _test_button.onClick = [this] { TestConnection(); };

        _settings_hint.setFont (august::ui::UiFontOptions (11.0f));
        august::ui::Theme::BindColour (_settings_hint, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
        _settings_hint.setText (juce::String (u8""),
                                juce::dontSendNotification);
        addAndMakeVisible (_settings_hint);

        //----------------------------------------------------------------------
        // 快捷任务（"指派任务"的最短路径：一句话就是一条工单）
        //----------------------------------------------------------------------
        const juce::StringArray quick_titles {
            juce::String (u8"工程概览"), juce::String (u8"写 8 小节鼓"),
            juce::String (u8"混音体检"), juce::String (u8"编一首 16 小节"),
            juce::String (u8"导出 WAV"), juce::String (u8"撤销上一步")
        };
        const juce::StringArray quick_prompts {
            juce::String (u8"先读一下当前工程（轨道、片段、BPM），用三句话告诉我它现在是什么状态，"
                          u8"再问我下一步想做什么。"),
            juce::String (u8"新建一条 8 小节的乐器轨当鼓（轨道名 Drum），写一个 4/4 的基础节奏"
                          u8"（底鼓在 1、3 拍，军鼓在 2、4 拍，八分音符踩镲），BPM 跟随工程，"
                          u8"然后告诉我做好了。"),
            juce::String (u8"给当前工程做一次混音体检：读每轨电平，再算整曲响度/频谱，"
                          u8"列出 3 条最值得改的，并把能直接改的先改掉。"),
            juce::String (u8"独立编一首 16 小节的曲子：你定风格和调性，自己建鼓/贝斯/和弦/旋律轨"
                          u8"（乐器优先用插件库里合适的 VSTi，效果器按需加），写动机后用 clip_duplicate"
                          u8"拼成主歌/副歌，调好混音，最后导出 WAV 并用分析工具检查响度/削顶。"
                          u8"过程中不用每一步问我，完成后告诉我结构、用了哪些插件、导出在哪。"),
            juce::String (u8"把当前工程导出成 WAV 放到桌面，导出后报告峰值、RMS 和削顶百分比。"),
            juce::String (u8"撤销上一步操作。")
        };

        for (int i = 0; i < quick_titles.size(); ++i)
        {
            auto* button = new juce::TextButton (quick_titles[i]);
            button->setWantsKeyboardFocus (false);
            button->setTooltip (quick_prompts[i]);
            button->onClick = [this, prompt = quick_prompts[i]] { SendPrompt (prompt); };
            addAndMakeVisible (button);
            _quick_buttons.add (button);
        }

        //----------------------------------------------------------------------
        // 对话区 + 输入区
        //----------------------------------------------------------------------
        _viewport.setViewedComponent (&_transcript, false);
        _viewport.setScrollBarsShown (true, false);
        addAndMakeVisible (_viewport);

        _input.setFont (august::ui::UiFontOptions (14.0f));
        _input.setTextToShowWhenEmpty (u8"描述你想让 AI 做什么…",
                                       august::ui::Theme::Current().dim_text);
        august::ui::Theme::BindColour (_input, juce::TextEditor::backgroundColourId, august::ui::ThemeSlot::canvas_bg);
        august::ui::Theme::BindColour (_input, juce::TextEditor::textColourId, august::ui::ThemeSlot::text);
        august::ui::Theme::BindColour (_input, juce::TextEditor::outlineColourId, august::ui::ThemeSlot::grid_line);
        _input.OnSend = [this] { SendCurrentInput(); };
        addAndMakeVisible (_input);

        setup_button (_send_button, u8"发送", u8"发送给 AI（Enter）");
        _send_button.onClick = [this] { SendCurrentInput(); };
        august::ui::Theme::BindEmphasisButton (_send_button, august::ui::ThemeSlot::control_on);

        setup_button (_stop_button, u8"停止", u8"取消正在进行的请求（已经执行的工具不会回滚，可用 Ctrl+Z）");
        _stop_button.onClick = [this]
        {
            _controller.Cancel();
            _transcript.Add (TranscriptComponent::Role::kSystem,
                             juce::String (u8"已停止当前请求。"));
            ScrollToBottom();
            UpdateStatus();
        };

        _footer.setFont (august::ui::UiFontOptions (11.0f));
        august::ui::Theme::BindColour (_footer, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
        addAndMakeVisible (_footer);

        //----------------------------------------------------------------------
        // 控制器
        //----------------------------------------------------------------------
        _controller.Configure (
            [this] (const juce::String& body, std::function<void (const ai::ChatHttpResponse&)> done)
            {
                PostJsonAsync (body, _controller.GetEndpoint(), _controller.GetApiKey(), false,
                               std::move (done));
            },
            [this] { return _list_tools ? _list_tools() : std::vector<ai::AiToolSpec>(); },
            [this] (const juce::String& name, const juce::var& arguments)
            {
                return _call_tool ? _call_tool (name, arguments) : juce::var();
            },
            [this] { return _project_context ? _project_context() : juce::String(); },
            [this] (const ai::AiChatController::Event& event) { HandleEvent (event); });

        LoadSettingsFromApp();

        // 第 66 轮：每个工程一份对话历史 —— 打开时先装回来，没有历史才显示欢迎语。
        // 第 160 轮：改成**延后**装（窗口先出来，下一轮消息循环再读文件/建组件）。
        ScheduleHistoryLoad();

        UpdateStatus();
        startTimer (1500);   // 历史落盘节流（工具调用密集时不要每条都写盘）

        // 没填 Key == 用户第一次打开（默认 DeepSeek 需要 Key）：直接把设置展开，
        // 别让他猜"为什么不能聊"。本地模型用户填一次地址后就会记住。
        SetSettingsOpen (_controller.GetApiKey().isEmpty());
    }

    ~Content() override
    {
        // 析构期间绝不能再回调进 UI（Cancel 会发 kBusyChanged 事件，
        // 而事件处理会碰已经开始拆的成员/主窗口回调）。
        _closing = true;      // 先立旗：后面的 SaveHistoryNow 不要再刷新列表
        SaveHistoryNow();
        _controller.Cancel();
        _doc_window.reset();
    }

    // 工程切换：先把旧工程的对话存掉，再载入新工程的。
    void SwitchProject (const juce::File& project_file)
    {
        if (project_file.getFullPathName() == _project_file.getFullPathName())
        {
            // 路径没变也要保证"还没装回来"的那一次被补上（窗口是延后载入的）。
            if (! _history_loaded && ! _history_load_pending)
                ScheduleHistoryLoad();
            return;
        }

        SaveHistoryNow();
        _project_file = project_file;
        _sessions.clear();
        _active_session_id.clear();
        _history_loaded = false;
        ScheduleHistoryLoad();
        UpdateStatus();
    }

    //==========================================================================
    // 第 160 轮（用户："在有对话的情况下打开 AI 助手十分慢"）：
    // 历史**延后到首帧之后**再读。
    //
    // 旧实现在 Content 构造函数里同步 LoadChatSessions()：读整个 JSON（长对话
    // 里 tool 结果动辄几十 KB × 上百条）+ 建首屏消息组件，全在窗口显示之前做，
    // 于是"打开 AI 助手"要等一秒以上才出画面。
    // 现在构造完先返回（窗口立刻出现），下一轮消息循环再读；
    // 读到之后再 ShowActiveSession / 刷新侧栏。
    //==========================================================================
    void ScheduleHistoryLoad()
    {
        if (_history_load_pending)
            return;
        _history_load_pending = true;

        juce::Component::SafePointer<Content> safe (this);
        juce::MessageManager::callAsync ([safe]
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            self->_history_load_pending = false;
            if (self->_closing)
                return;
            self->LoadHistoryForProject();
            self->UpdateStatus();
        });
    }

    // 关窗 / 退出前立刻落盘（不等 Timer）。
    void SaveHistoryNow()
    {
        const bool title_changed = SyncActiveSessionFromController();

        //==========================================================================
        // 第 160 轮：只有"用户真的把所有对话清空了"才删文件。
        // 载入还没跑完（_history_loaded == false）时一律不删 —— 那时 sessions
        // 本来就是空的，一删就等于开机即丢历史。
        //==========================================================================
        bool all_empty = true;
        for (const auto& session : _sessions)
            if (! session.messages.isEmpty())
            {
                all_empty = false;
                break;
            }

        if (_history_loaded && all_empty)
            ai::DeleteChatSessions (_project_file);
        else
            ai::SaveChatSessions (_project_file, _sessions, _active_session_id);

        _history_dirty = false;

        // 标题是"第一条提问"自动生成的：第一次有消息后要让侧栏立刻显示出来。
        if (title_changed && ! _closing)
            RefreshSessionList();
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (10, 8);

        auto header = area.removeFromTop (32);
        _title.setBounds (header.removeFromLeft (92));
        _help_button.setBounds (header.removeFromRight (84).reduced (2, 1));
        _manual_button.setBounds (header.removeFromRight (24).withSizeKeepingCentre (
            august::ui::ManualButton::kPreferredSize,
            august::ui::ManualButton::kPreferredSize));
        _clear_button.setBounds (header.removeFromRight (58).reduced (2, 1));
        _settings_button.setBounds (header.removeFromRight (78).reduced (2, 1));
        header.removeFromRight (6);
        _status.setBounds (header);

        area.removeFromTop (6);

        if (_settings_open)
            LayoutSettingsPanel (area.removeFromTop (kSettingsHeight));

        // 第 68 轮：左侧对话列表（占满设置面板以下的高度）
        {
            auto sidebar = area.removeFromLeft (196);
            sidebar.removeFromRight (8);

            auto buttons = sidebar.removeFromBottom (26);
            _new_chat_button.setBounds (
                buttons.removeFromLeft (juce::jmax (60, buttons.getWidth() / 2)).reduced (1));
            _delete_chat_button.setBounds (buttons.reduced (1));
            sidebar.removeFromBottom (6);
            _session_list.setBounds (sidebar);
        }

        auto quick = area.removeFromTop (30);
        const int quick_width = juce::jmax (76, quick.getWidth() / juce::jmax (1, _quick_buttons.size()));
        for (auto* button : _quick_buttons)
            button->setBounds (quick.removeFromLeft (quick_width).reduced (2, 1));

        area.removeFromTop (6);
        _footer.setBounds (area.removeFromBottom (18));
        auto input_area = area.removeFromBottom (86);
        _send_button.setBounds (input_area.removeFromRight (78).removeFromTop (36).reduced (2, 1));
        _stop_button.setBounds (input_area.removeFromRight (78).removeFromTop (36).reduced (2, 1));
        _input.setBounds (input_area.reduced (2, 1));

        area.removeFromBottom (6);
        _viewport.setBounds (area);

        // 未布局时 getMaximumVisibleWidth() 返回负数 -> jmax(40) 得到 40，
        // 内容会被挤成一条竖线（高度爆炸）。所以：没宽度就不设，宽度下限 200。
        if (_viewport.getWidth() > 0)
            _transcript.SetWidth (juce::jmax (200, _viewport.getMaximumVisibleWidth()));
        ScrollToBottom();
    }

    void paint (juce::Graphics& g) override
    {
        august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().panel_bg);
    }

    // 设置窗口 / 主窗口改了 AI 配置后刷新（不动当前对话）。
    void ReloadSettings()
    {
        LoadSettingsFromApp();
        UpdateStatus();
    }

private:
    //==========================================================================
    // 第 68 轮（用户："让每个工程可以开很多对话，对话记录要保存下来"）
    //==========================================================================
    void LoadHistoryForProject()
    {
        _sessions = ai::LoadChatSessions (_project_file, _active_session_id);

        if (_sessions.empty())
        {
            _sessions.push_back (MakeFreshSession());
            _active_session_id = _sessions.front().id;
        }

        // 打开工程时先按"最近使用"排一次（此时没有鼠标手势在进行，可以同步排）。
        ai::SortSessionsByRecentUse (_sessions);

        // activeId 可能指向已被删掉的对话 → 退回最近用过的那段。
        if (ActiveIndex() < 0)
            _active_session_id = _sessions.front().id;

        ShowActiveSession (true);
        _history_dirty = false;
        _history_loaded = true;
    }

    // 新对话：标题留空 = 等第一条提问自动生成（占位符"新对话"由列表绘制时兜底）。
    static ai::ChatSession MakeFreshSession()
    {
        ai::ChatSession fresh;
        fresh.id = ai::MakeSessionId();
        fresh.created_at = juce::Time::getCurrentTime().toISO8601 (true);
        // updatedAt = now：新建的对话排在最前（否则会被排到列表末尾）。
        fresh.updated_at = fresh.created_at;
        return fresh;
    }

    int FindSessionIndex (const juce::String& id) const
    {
        for (int i = 0; i < (int) _sessions.size(); ++i)
            if (_sessions[(size_t) i].id == id)
                return i;
        return -1;
    }

    int ActiveIndex() const { return FindSessionIndex (_active_session_id); }

    // 把控制器里的消息同步回当前这段对话（切换 / 存盘前必做）。
    // 返回 true = 这次补出了标题（侧栏需要重画）。
    bool SyncActiveSessionFromController()
    {
        const int index = ActiveIndex();
        if (index < 0)
            return false;

        auto& session = _sessions[(size_t) index];
        const int previous_count = session.messages.size();
        auto history = _controller.GetHistory();

        //==========================================================================
        // 第 160 轮（用户："AI 旧对话全部消失了"）：**控制器为空不代表对话为空**。
        //
        // 旧写法先 `session.messages = _controller.GetHistory();` 再判空 —— 判空的
        // 时候记录已经被清掉了。而"控制器暂时是空的"有很多正常时机：刚 ResetHistory、
        // 工程切换的中间态、LoadHistoryForProject 还没跑完…… 任何一次这样的存盘
        // （1.5 秒定时器就在跑）都会把当前这段的真实记录擦成空，随后保存时被当成
        // "空对话"丢弃 —— 用户看到的就是"旧对话全没了"。
        //
        // 新规则：控制器空、而这段本来有内容 → 判定为"还没装回来"，不动它。
        //==========================================================================
        if (history.isEmpty() && ! session.messages.isEmpty())
            return false;

        session.messages = history;

        if (session.messages.isEmpty())
            return false;

        // ★ 只有「真的产生了新消息」才动 updatedAt：Sync 在每次存盘（1.5s 定时）都会跑，
        //   若无条件刷新，"最近使用排序"会退化成"最近被保存过的排最前"，切换就乱跳。
        if (session.messages.size() != previous_count)
            session.updated_at = juce::Time::getCurrentTime().toISO8601 (true);

        // 用户手动改过名的（非占位标题）永远不覆盖。
        bool title_changed = false;
        if (ai::IsPlaceholderSessionTitle (session.title))
        {
            const auto generated = ai::MakeSessionTitle (session.messages);
            if (generated.isNotEmpty() && generated != session.title)
            {
                session.title = generated;
                title_changed = true;
            }
        }
        return title_changed;
    }

    // 把当前选中的那段对话装进界面。
    void ShowActiveSession (bool replay_into_transcript)
    {
        const int index = ActiveIndex();
        _controller.ResetHistory();
        _transcript.Clear();

        if (index < 0 || _sessions[(size_t) index].messages.isEmpty())
        {
            _transcript.Add (TranscriptComponent::Role::kSystem, MakeWelcomeText());
        }
        else
        {
            const auto& messages = _sessions[(size_t) index].messages;
            _controller.RestoreHistory (messages);
            // 摘要也走批量：整段重放只允许 Rebuild 一次（见 ReplayHistory 的注释）。
            _transcript.Add (TranscriptComponent::Role::kSystem,
                             juce::String (u8"这段对话有 ") + juce::String (messages.size())
                                 + juce::String (u8" 条消息 · ")
                                 + ai::GetProjectDisplayName (_project_file),
                             false);
            if (replay_into_transcript)
            {
                //==========================================================================
                // 第 103 轮 d（用户："打开 AI 助手会卡很久，不要一次性加载所有聊天记录"）：
                // 整段重放很贵（每条消息 = 若干子组件 + 一次布局；长对话上百条就是
                // 上百个组件，窗口还没布局时每次 setSize 都打到 Viewport 重排）。
                // 首屏只重放**最近 kInitialReplayLimit 条**，完整记录仍然留在会话里
                // （继续聊、保存都不受影响），并在顶部说明"更早的多少条没有展开"。
                //==========================================================================
                constexpr int kInitialReplayLimit = 40;
                const int total = messages.size();
                const int from = juce::jmax (0, total - kInitialReplayLimit);
                if (from > 0)
                    _transcript.Add (TranscriptComponent::Role::kSystem,
                                     juce::String (u8"更早的 ") + juce::String (from)
                                         + juce::String (u8" 条消息未展开（完整记录仍保存在这段对话里）"),
                                     false);
                juce::Array<juce::var> tail;
                for (int i = from; i < total; ++i)
                    tail.add (messages[i]);
                ReplayHistory (tail);   // 内部 EndBatch
            }
            else
                _transcript.EndBatch();
        }

        RefreshSessionList();
        ScheduleSortByRecent();
        ScrollToBottom();
        UpdateStatus();
    }

    // ★ 第 69 轮：按「最近使用」排序必须是**延迟**的 —— 点击事件里同步重排，
    //   ListBox 在 mouseUp 里还会按旧行号再 selectRow 一次 → 高亮落到别的对话上。
    void ScheduleSortByRecent()
    {
        if (_sort_pending)
            return;
        _sort_pending = true;

        juce::Component::SafePointer<Content> safe (this);
        juce::MessageManager::callAsync ([safe]
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            self->_sort_pending = false;
            if (self->_closing)
                return;
            ai::SortSessionsByRecentUse (self->_sessions);
            self->RefreshSessionList();
        });
    }

    void RefreshSessionList()
    {
        _session_list.updateContent();
        const int index = ActiveIndex();
        if (index >= 0 && index < (int) _sessions.size())
            _session_list.selectRow (index, juce::dontSendNotification);
        _delete_chat_button.setEnabled (_sessions.size() > 1);
        _session_list.repaint();
    }

    //--------------------------------------------------------------------------
    // 列表：切换 / 新建 / 删除
    //--------------------------------------------------------------------------
    int getNumRows() override { return (int) _sessions.size(); }

    void paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool selected) override
    {
        if (row < 0 || row >= (int) _sessions.size())
            return;

        const auto& session = _sessions[(size_t) row];
        const auto& th = august::ui::Theme::Current();
        // 第 176 轮：选中行用 selection 实底 + 自动对比文字（旧实现选中/当前会话/底
        // 三者在浅色下几乎同色，完全看不出选中了哪一条）。
        if (selected)
        {
            g.setColour (th.selection);
            g.fillRect (0, 0, width, height);
        }
        else if (session.id == _active_session_id)
        {
            g.setColour (th.panel_bg);
            g.fillRect (0, 0, width, height);   // 当前对话（列表失焦时也能看出来）
        }

        g.setColour (selected ? august::ui::Theme::ReadableTextOn (th.selection) : th.dim_text);
        g.setFont (august::ui::UiFontOptions (12.5f));
        g.drawFittedText (DisplayTitle (row),
                          juce::Rectangle<int> (8, 0, width - 14, height),
                          juce::Justification::centredLeft, 1);
    }

    // 侧栏上显示的一行（占位标题统一显示成"新对话"）。
    juce::String DisplayTitle (int row) const
    {
        if (row < 0 || row >= (int) _sessions.size())
            return {};
        const auto& title = _sessions[(size_t) row].title;
        return ai::IsPlaceholderSessionTitle (title) ? juce::String (u8"新对话") : title;
    }

    // ★ 第 69 轮补：右键菜单（重命名 / 删除 / 新开一段）。行号会因排序变化，
    //   所以菜单回调里只记 **对话 id**，回来再查一次下标。
    void listBoxItemClicked (int row, const juce::MouseEvent& event) override
    {
        if (row < 0 || row >= (int) _sessions.size())
            return;

        if (event.mods.isPopupMenu())
        {
            const auto session_id = _sessions[(size_t) row].id;

            juce::PopupMenu menu;
            menu.addItem (1, juce::String (u8"重命名…"));
            menu.addItem (2, juce::String (u8"删除这段对话"), _sessions.size() > 1);
            menu.addSeparator();
            menu.addItem (3, juce::String (u8"开一段新对话"));

            juce::Component::SafePointer<Content> safe (this);
            menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&_session_list),
                                [safe, session_id] (int result)
            {
                auto* self = safe.getComponent();
                if (self == nullptr || result == 0)
                    return;

                const int index = self->FindSessionIndex (session_id);
                if (index < 0)
                    return;

                if (result == 1)
                {
                    self->RenameChat (index);
                }
                else if (result == 2)
                {
                    self->SwitchToSession (index);
                    self->DeleteActiveChat();
                }
                else if (result == 3)
                {
                    self->StartNewChat();
                }
            });
            return;
        }

        SwitchToSession (row);
    }

    // 双击 = 重命名（最自然的动作，不用去翻右键菜单）。
    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override
    {
        RenameChat (row);
    }

    void RenameChat (int row)
    {
        if (row < 0 || row >= (int) _sessions.size())
            return;

        const auto session_id = _sessions[(size_t) row].id;
        const auto current = DisplayTitle (row);
        const auto seed = (current == juce::String (u8"新对话")) ? juce::String() : current;

        auto* window = new juce::AlertWindow (juce::String (u8"重命名对话"),
                                              juce::String (u8"留空 = 自动用第一条提问当标题。"),
                                              juce::MessageBoxIconType::NoIcon);
        window->addTextEditor ("title", seed, juce::String (u8"名称"));
        window->addButton (juce::String (u8"确定"), 1, juce::KeyPress (juce::KeyPress::returnKey));
        window->addButton (juce::String (u8"取消"), 0, juce::KeyPress (juce::KeyPress::escapeKey));

        juce::Component::SafePointer<Content> safe (this);
        window->enterModalState (true, juce::ModalCallbackFunction::create (
            [safe, window, session_id] (int result)
            {
                const auto text = window->getTextEditorContents ("title").trim();
                delete window;      // deleteWhenDismissed = false：只在回调里销毁

                auto* self = safe.getComponent();
                if (self == nullptr || result != 1)
                    return;

                const int index = self->FindSessionIndex (session_id);
                if (index < 0)
                    return;

                auto& session = self->_sessions[(size_t) index];
                session.title = text;
                if (ai::IsPlaceholderSessionTitle (session.title))
                    session.title = ai::MakeSessionTitle (session.messages);

                self->RefreshSessionList();
                self->SaveHistoryNow();
                self->UpdateStatus();
            }), false);
    }

    void SwitchToSession (int row)
    {
        if (row < 0 || row >= (int) _sessions.size())
            return;
        if (_sessions[(size_t) row].id == _active_session_id)
            return;

        // 正在请求中：先取消 —— 否则这次的回复会落进另一段对话的上下文里。
        if (_controller.IsBusy())
            _controller.Cancel();

        SyncActiveSessionFromController();
        _active_session_id = _sessions[(size_t) row].id;
        ShowActiveSession (true);
        SaveHistoryNow();
    }

    void StartNewChat()
    {
        if (_controller.IsBusy())
            _controller.Cancel();

        SyncActiveSessionFromController();

        auto fresh = MakeFreshSession();
        const auto fresh_id = fresh.id;
        _sessions.push_back (std::move (fresh));
        _active_session_id = fresh_id;

        ShowActiveSession (false);
        _input.grabKeyboardFocus();
        SaveHistoryNow();
    }

    void DeleteActiveChat()
    {
        const int index = ActiveIndex();
        if (index < 0)
            return;

        const auto& target = _sessions[(size_t) index];
        const auto title = DisplayTitle (index);
        const int message_count = target.messages.size();
        // ★ 只记 id：确认框期间可能发生异步排序 / 用户又点了别的对话，
        //   index 早就不指向它了（那会删错一段）。
        const auto target_id = target.id;

        juce::Component::SafePointer<Content> safe (this);
        juce::AlertWindow::showOkCancelBox (
            juce::MessageBoxIconType::WarningIcon,
            juce::String (u8"删除这段对话"),
            juce::String (u8"确定删除「") + title + juce::String (u8"」吗？")
                + (message_count > 0
                       ? juce::String (u8"\n\n共 ") + juce::String (message_count)
                             + juce::String (u8" 条消息，删除后不可恢复（工程内容不受影响）。")
                       : juce::String()),
            juce::String (u8"删除"), juce::String (u8"取消"), nullptr,
            juce::ModalCallbackFunction::create ([safe, target_id] (int ok)
            {
                auto* self = safe.getComponent();
                if (ok != 1 || self == nullptr)
                    return;

                const int index = self->FindSessionIndex (target_id);
                if (index < 0)
                    return;

                self->_controller.Cancel();
                const bool was_active = (self->_sessions[(size_t) index].id
                                         == self->_active_session_id);
                self->_sessions.erase (self->_sessions.begin() + index);

                if (self->_sessions.empty())
                    self->_sessions.push_back (MakeFreshSession());

                if (was_active)
                {
                    const int next = juce::jlimit (0, (int) self->_sessions.size() - 1, index);
                    self->_active_session_id = self->_sessions[(size_t) next].id;
                }

                self->ShowActiveSession (true);
                self->SaveHistoryNow();
            }));
    }

    // 把历史消息"画"回对话区（自定义绘制的 transcript 不会自己重建）。
    void ReplayHistory (const juce::Array<juce::var>& messages)
    {

        // ★ 批量灌：每次 Add 都会 Rebuild（重排全部条目 + setSize）。
        //   129 条历史 = 129 次全量重排（O(N²)），而且窗口还没布局时每次 setSize
        //   都会打到 Viewport 重排上 → 改成"先收集、最后只排一次"。
        for (const auto& message : messages)
        {
            const auto role = mcp::GetString (message, "role");

            if (role == "user")
            {
                _transcript.Add (TranscriptComponent::Role::kUser,
                                 mcp::GetString (message, "content"), false);
            }
            else if (role == "assistant")
            {
                const auto content = mcp::GetString (message, "content");
                if (content.isNotEmpty())
                    _transcript.Add (TranscriptComponent::Role::kAssistant, content, false);

                const auto calls = mcp::Get (message, "tool_calls");
                for (int i = 0; calls.isArray() && i < calls.size(); ++i)
                {
                    const auto function = mcp::Get (calls[i], "function");
                    _transcript.Add (TranscriptComponent::Role::kTool,
                                     juce::String (u8"调用 ") + mcp::GetString (function, "name")
                                         + juce::String (u8" · ")
                                         + ai::OneLinePreview (
                                               mcp::GetString (function, "arguments"), 120),
                                     false);
                }
            }
            else if (role == "tool")
            {
                _transcript.Add (TranscriptComponent::Role::kTool,
                                 juce::String (u8"工具返回：")
                                     + ai::OneLinePreview (mcp::GetString (message, "content"), 240),
                                 false);
            }
        }

        _transcript.EndBatch();
    }

    void timerCallback() override
    {
        if (_history_dirty)
            SaveHistoryNow();
    }

    void MarkHistoryDirty() { _history_dirty = true; }

    void HandleEvent (const ai::AiChatController::Event& event)
    {
        if (_closing)
            return;

        switch (event.type)
        {
            case ai::AiChatController::EventType::kUserMessage:
                break;   // 发送时已经显示过
            case ai::AiChatController::EventType::kAssistantMessage:
                _transcript.Add (TranscriptComponent::Role::kAssistant, event.text);
                break;
            case ai::AiChatController::EventType::kToolStarted:
                _transcript.Add (TranscriptComponent::Role::kTool,
                                 juce::String (u8"调用 ") + event.tool_name
                                     + (event.text.isNotEmpty() ? juce::String (u8" · ") + event.text
                                                                : juce::String()));
                break;
            case ai::AiChatController::EventType::kToolFinished:
                _transcript.Add (TranscriptComponent::Role::kTool,
                                 (event.ok ? juce::String (u8"✓ ") : juce::String (u8"✗ "))
                                     + event.tool_name + juce::String (u8" → ") + event.text);
                break;
            case ai::AiChatController::EventType::kError:
                _transcript.Add (TranscriptComponent::Role::kError, event.text);
                break;
            case ai::AiChatController::EventType::kRoundLimit:
                _transcript.Add (TranscriptComponent::Role::kError, event.text);
                break;
            case ai::AiChatController::EventType::kBusyChanged:
                break;   // 状态在 UpdateStatus 里统一算
        }

        MarkHistoryDirty();
        ScrollToBottom();
        UpdateStatus();
    }

    void SendCurrentInput()
    {
        const auto text = _input.getText().trim();
        if (text.isEmpty())
            return;
        _input.clear();
        SendPrompt (text);
    }

    void SendPrompt (const juce::String& prompt)
    {
        if (_controller.IsBusy())
        {
            _transcript.Add (TranscriptComponent::Role::kSystem,
                             juce::String (u8"上一个任务还没结束。等它完成，或点「停止」。"));
            ScrollToBottom();
            return;
        }
        if (! _controller.IsConfigured())
        {
            _transcript.Add (TranscriptComponent::Role::kUser, prompt);
            _transcript.Add (TranscriptComponent::Role::kError,
                             juce::String (u8"还没有配置服务地址 —— 先在「设置」里填好再发。"));
            SetSettingsOpen (true);
            ScrollToBottom();
            return;
        }

        _transcript.Add (TranscriptComponent::Role::kUser, prompt);
        ScrollToBottom();
        _controller.SendUserMessage (prompt);
        MarkHistoryDirty();
        UpdateStatus();
    }

    //==========================================================================
    // 设置面板里的 10 个控件（展开/收起、淡入都用这一份清单）。
    void ForEachSettingsControl (const std::function<void (juce::Component&)>& fn)
    {
        for (juce::Component* child : { static_cast<juce::Component*> (&_base_url_label),
                                        static_cast<juce::Component*> (&_api_key_label),
                                        static_cast<juce::Component*> (&_model_label),
                                        static_cast<juce::Component*> (&_base_url),
                                        static_cast<juce::Component*> (&_api_key),
                                        static_cast<juce::Component*> (&_model),
                                        static_cast<juce::Component*> (&_allow_destructive),
                                        static_cast<juce::Component*> (&_save_settings_button),
                                        static_cast<juce::Component*> (&_test_button),
                                        static_cast<juce::Component*> (&_settings_hint) })
            fn (*child);
    }

    void SetSettingsOpen (bool open)
    {
        _settings_open = open;
        _settings_button.setButtonText (open ? juce::String (u8"⚙ 收起")
                                             : juce::String (u8"⚙ 设置"));

        ForEachSettingsControl ([open] (juce::Component& c) { c.setVisible (open); });
        resized();

        // 第 74 轮：展开时原地淡入（面板里不做横向位移，否则会显得晃）。
        if (open)
            ForEachSettingsControl ([] (juce::Component& c)
                                    { august::ui::FadeInChild (c, 160, 0); });
    }

    void LayoutSettingsPanel (juce::Rectangle<int> area)
    {
        auto row1 = area.removeFromTop (28);
        _base_url_label.setBounds (row1.removeFromLeft (72));
        _base_url.setBounds (row1.reduced (0, 2));

        area.removeFromTop (4);
        auto row2 = area.removeFromTop (28);
        _api_key_label.setBounds (row2.removeFromLeft (72));
        _api_key.setBounds (row2.removeFromLeft (juce::jmax (180, row2.getWidth() * 2 / 3))
                                .reduced (0, 2));
        row2.removeFromLeft (8);
        _model_label.setBounds (row2.removeFromLeft (44));
        _model.setBounds (row2.reduced (0, 2));

        area.removeFromTop (6);
        auto row3 = area.removeFromTop (26);
        _allow_destructive.setBounds (row3.removeFromLeft (300));
        _save_settings_button.setBounds (row3.removeFromLeft (92).reduced (2, 1));
        _test_button.setBounds (row3.removeFromLeft (92).reduced (2, 1));

        area.removeFromTop (4);
        _settings_hint.setBounds (area.removeFromTop (20));
    }

    void LoadSettingsFromApp()
    {
        _base_url.setText (GetAiBaseUrlSetting(), juce::dontSendNotification);
        _api_key.setText (GetAiApiKeySetting(), juce::dontSendNotification);
        _model.setText (GetAiModelSetting(), juce::dontSendNotification);
        _allow_destructive.setToggleState (GetAiAllowDestructiveSetting(),
                                           juce::dontSendNotification);
        ApplySettingsToController();
    }

    void ApplySettingsToController()
    {
        _controller.SetEndpoint (ai::BuildChatEndpoint (_base_url.getText()));
        _controller.SetApiKey (_api_key.getText().trim());
        _controller.SetModel (_model.getText().trim().isEmpty()
                                  ? juce::String ("deepseek-chat")
                                  : _model.getText().trim());
        _controller.SetIncludeDestructive (_allow_destructive.getToggleState());
    }

    void SaveSettingsAndApply()
    {
        SetAiBaseUrlSetting (_base_url.getText());
        SetAiApiKeySetting (_api_key.getText());
        SetAiModelSetting (_model.getText());
        SetAiAllowDestructiveSetting (_allow_destructive.getToggleState());

        ApplySettingsToController();

        const int num_tools = (int) ai::FilterToolsForModel (
                                      _list_tools ? _list_tools() : std::vector<ai::AiToolSpec>(),
                                      _controller.GetIncludeDestructive())
                                      .size();
        _transcript.Add (TranscriptComponent::Role::kSystem,
                         juce::String (u8"设置已保存：") + _controller.GetModel()
                             + juce::String (u8" · ") + juce::String (num_tools)
                             + juce::String (u8" 个工具可用"));
        AppLog::Log ("ai: settings saved (model=" + _controller.GetModel()
                     + ", destructive=" + (_controller.GetIncludeDestructive() ? "on" : "off")
                     + ", tools=" + juce::String (num_tools) + ")");
        ScrollToBottom();
        UpdateStatus();
    }

    //==========================================================================
    // 网络：工作线程发请求，消息线程回调（窗口可能已关闭，必须 SafePointer）。
    //==========================================================================
    void PostJsonAsync (const juce::String& body, const juce::String& endpoint,
                        const juce::String& api_key, bool is_test,
                        std::function<void (const ai::ChatHttpResponse&)> done)
    {
        juce::Component::SafePointer<Content> safe (this);
        const auto api_endpoint = endpoint;

        _worker_count.fetch_add (1);
        if (is_test)
            _testing = true;

        std::thread ([safe, body, api_endpoint, api_key, is_test, done = std::move (done)]()
        {
            const auto response = ai::PostChatCompletion (api_endpoint, api_key, body);

            if (is_test)
            {
                // 测试连接也要回到消息线程改 UI。
                juce::MessageManager::callAsync ([safe, response]()
                {
                    if (auto* self = safe.getComponent())
                        self->HandleTestResult (response);
                });
                return;
            }

            juce::MessageManager::callAsync ([safe, response, done]()
            {
                if (auto* self = safe.getComponent())
                    self->HandleNetworkDone();
                if (safe.getComponent() != nullptr)
                    done (response);   // done 内部捕获的是 Content/Controller，safe 活着才安全
            });
        }).detach();
    }

    void HandleNetworkDone()
    {
        _worker_count.fetch_sub (1);
        UpdateStatus();
    }

    void HandleTestResult (const ai::ChatHttpResponse& response)
    {
        _testing = false;
        _worker_count.fetch_sub (1);
        _test_button.setEnabled (true);

        const auto reply = ai::ParseChatCompletion (response);
        if (reply.ok)
        {
            _transcript.Add (TranscriptComponent::Role::kSystem,
                             juce::String (u8"连接成功：") + ai::OneLinePreview (reply.content, 120));
            _test_button.setButtonText (u8"测试连接");
        }
        else
        {
            _transcript.Add (TranscriptComponent::Role::kError,
                             juce::String (u8"连接失败：") + reply.error);
        }
        ScrollToBottom();
        UpdateStatus();
    }

    void TestConnection()
    {
        if (_testing)
            return;

        ApplySettingsToController();
        if (_controller.GetEndpoint().isEmpty())
        {
            _transcript.Add (TranscriptComponent::Role::kError, juce::String (u8"服务地址为空。"));
            ScrollToBottom();
            return;
        }

        auto messages = juce::Array<juce::var>();
        auto message = ai::BuildChatMessage ("user", juce::String (u8"只回复两个字：可用"));
        messages.add (message);

        auto request = juce::var (new juce::DynamicObject());
        auto* object = request.getDynamicObject();
        object->setProperty ("model", _controller.GetModel());
        object->setProperty ("messages", messages);
        object->setProperty ("max_tokens", 16);

        _testing = true;
        _test_button.setEnabled (false);
        _test_button.setButtonText (u8"测试中…");

        PostJsonAsync (juce::JSON::toString (request, true), _controller.GetEndpoint(),
                       _controller.GetApiKey(), true, {});
    }

    //==========================================================================
    void UpdateStatus()
    {
        const int num_tools = (int) ai::FilterToolsForModel (
                                      _list_tools ? _list_tools() : std::vector<ai::AiToolSpec>(),
                                      _controller.GetIncludeDestructive())
                                      .size();

        juce::String status;
        if (_controller.IsBusy())
            status << juce::String (u8"● 请求中…");
        else if (! _controller.IsConfigured())
            status << juce::String (u8"○ 未配置服务地址");
        else if (_controller.GetApiKey().isEmpty())
            status << juce::String (u8"● 就绪（未填 Key，本地模型可留空）");
        else
            status << juce::String (u8"● 就绪");

        status << juce::String (u8" · ") << _controller.GetModel()
               << juce::String (u8" · ") << juce::String (num_tools)
               << juce::String (u8" 个工具")
               << juce::String (u8" · 对话 ") << juce::String ((int) _sessions.size());
        _status.setText (status, juce::dontSendNotification);

        _send_button.setEnabled (! _controller.IsBusy());
        _stop_button.setEnabled (_controller.IsBusy());

        _footer.setText (
            juce::String (u8"AI 的每次写操作都是一个可撤销步骤（Ctrl+Z 可退回）；"
                          u8"删除类操作默认关闭。"),
            juce::dontSendNotification);
    }

    void ScrollToBottom()
    {
        // 未布局时 getMaximumVisibleWidth() 返回负数 -> jmax(40) 得到 40，
        // 内容会被挤成一条竖线（高度爆炸）。所以：没宽度就不设，宽度下限 200。
        if (_viewport.getWidth() > 0)
            _transcript.SetWidth (juce::jmax (200, _viewport.getMaximumVisibleWidth()));
        const int content_height = _transcript.GetTotalHeight();
        const int visible_height = _viewport.getViewHeight();
        _viewport.setViewPosition (0, juce::jmax (0, content_height - visible_height));
    }

    void OpenMcpManual()
    {
        if (_doc_window != nullptr)
        {
            _doc_window->setVisible (true);
            _doc_window->toFront (true);
            return;
        }
        _doc_window = std::make_unique<ManualWindow> (juce::String (u8"MCP使用说明.md"));
    }

    //==========================================================================
    ListToolsFn _list_tools;
    CallToolFn _call_tool;
    ContextFn _project_context;

    ai::AiChatController _controller;

    juce::Label _title;
    juce::Label _status;
    juce::TextButton _settings_button;
    juce::TextButton _clear_button;
    august::ui::ManualButton _manual_button { juce::String (u8"2A. AI 助手") };
    juce::TextButton _help_button;

    juce::Label _base_url_label;
    juce::Label _api_key_label;
    juce::Label _model_label;
    juce::TextEditor _base_url;
    juce::TextEditor _api_key;
    juce::TextEditor _model;
    juce::ToggleButton _allow_destructive;
    juce::TextButton _save_settings_button;
    juce::TextButton _test_button;
    juce::Label _settings_hint;

    juce::Viewport _viewport;
    TranscriptComponent _transcript;
    ChatInputEditor _input;
    juce::TextButton _send_button;
    juce::TextButton _stop_button;
    juce::Label _footer;

    juce::OwnedArray<juce::TextButton> _quick_buttons;

    // 第 68 轮：一个工程多段对话
    juce::ListBox _session_list;
    juce::TextButton _new_chat_button, _delete_chat_button;
    std::vector<ai::ChatSession> _sessions;
    juce::String _active_session_id;
    bool _sort_pending = false;   // 第 69 轮：延迟排序防重入
    std::unique_ptr<juce::DocumentWindow> _doc_window;

    std::atomic<int> _worker_count { 0 };
    bool _testing = false;
    bool _settings_open = false;
    bool _closing = false;
    // 第 66 轮：每个工程一份对话历史（文件在工程旁边，见 AiChatHistory）。
    juce::File _project_file;
    bool _history_dirty = false;
    // 第 160 轮：历史是否已经装进来（延后到首帧之后加载，见 ScheduleHistoryLoad）。
    // 没装完之前 SaveHistoryNow 一律不删文件 —— 那时 sessions 天然是空的。
    bool _history_loaded = false;
    bool _history_load_pending = false;

    static constexpr int kSettingsHeight = 138;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Content)
};

//==============================================================================
AiChatWindow::AiChatWindow (ListToolsFn list_tools, CallToolFn call_tool,
                            ContextFn project_context, juce::File project_file)
    : juce::DocumentWindow (juce::String (u8"AI 助手 · August"),
                            august::ui::Theme::GetWindowBackground(),
                            // 第 107 轮（用户："AI 助手界面没有最小化和最大化"）：
                            // 之前只给了 closeButton —— 标题栏上只有一颗叉，窗口既
                            // 不能收起也不能放大（对话面板一开就挡满工作区）。
                            juce::DocumentWindow::minimiseButton
                                | juce::DocumentWindow::maximiseButton
                                | juce::DocumentWindow::closeButton,
                            true)
{
    setUsingNativeTitleBar (false);   // 第 174 轮：与其他窗口统一深色自绘标题栏
    _content = std::make_unique<Content> (std::move (list_tools), std::move (call_tool),
                                          std::move (project_context), std::move (project_file));
    // Content 由本窗口的 unique_ptr 持有 —— 必须用 non-owned，否则 JUCE 也会 delete 一次。
    setContentNonOwned (_content.get(), false);
    setResizable (true, false);
    setResizeLimits (720, 520, 2200, 1600);
    centreWithSize (kDefaultWidth, kDefaultHeight);
    setVisible (true);
    AppLog::Log ("ai: chat window opened");
}

AiChatWindow::~AiChatWindow()
{
    clearContentComponent();
    _content.reset();
}

void AiChatWindow::closeButtonPressed()
{
    // 先落盘对话历史（关窗只是隐藏，下次打开还要接着聊）。
    if (_content != nullptr)
        _content->SaveHistoryNow();

    // 工程规矩（第 35 轮）：closeButtonPressed 里**绝不同步销毁自己**。
    juce::Component::SafePointer<AiChatWindow> safe (this);
    juce::Timer::callAfterDelay (0, [safe]
    {
        if (safe.getComponent() != nullptr)
            safe->setVisible (false);
    });
}

void AiChatWindow::ReloadSettings()
{
    if (_content != nullptr)
        _content->ReloadSettings();
}

void AiChatWindow::SwitchProject (const juce::File& project_file)
{
    if (_content != nullptr)
        _content->SwitchProject (project_file);
}

} // namespace august
