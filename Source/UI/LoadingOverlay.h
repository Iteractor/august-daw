#pragma once

#include <JuceHeader.h>

#include <memory>

#include "Theme.h"   // 第 144 轮：遮罩底色/文字跟随主题
// 第 91 轮：Pump() 用 Win32 原生消息泵，需要 MSG / PeekMessage 等类型。
#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

namespace august::ui {

//==============================================================================
// 第 87 轮（用户："给部分可能的长耗时操作加加载条，现在会未响应"）。
//
// 为什么是"遮罩 + 泵消息"而不是真后台线程：
//   · 工程加载里最贵的两件事是**音频解码**和**插件实例化**。后者（createPluginInstance）
//     必须在消息线程做 —— 大量插件内部依赖主线程（GUI/资源/COM），挪到后台会直接崩；
//   · 模型（ValueTree）也不是线程安全的，跨线程改模型会踩到引擎的监听器。
// 所以这里采用"分步 + 每步刷新界面"：把加载拆成若干段，每段结束 `Pump()` 一次，
// 让 Windows 认为程序在响应（不再"未响应"），并显示当前进度与正在做的事。
// 真正的后台化需要把模型/引擎的线程边界整体重构（见差距清单 P0）。
//
//==============================================================================
// ★ 第 91 轮（用户："一打开大工程我的主窗口就关闭了"）—— 这里修掉一个致命错误。
//
// 旧实现用 `Timer::callAfterDelay (1, stopDispatchLoop) + runDispatchLoop()` 造限时泵。
// 但 JUCE 的 `MessageManager::stopDispatchLoop()` 会：
//   ① post 一个 QuitMessage → 其 messageCallback 置位 `quitMessageReceived = true`；
//   ② 置位 `quitMessagePosted = true`。
// **这两个标志 JUCE 从不复位**，而且它们是全局的：
//   · `JUCEApplicationBase::main()` 的主循环就是 `runDispatchLoop()`，
//     判据正是 `while (quitMessageReceived == 0)` → 加载一结束立刻退出整个应用；
//   · `MessageBase::post()` 里 `if (quitMessagePosted != 0) return false` →
//     之后所有 callAsync / Timer 消息都发不出去（日志在 "audio device stopped" 后戛然而止）。
// 现场日志：7 轨全部恢复、current project 写入、接着 audio device stopped（退出析构）、
// 没有 dump（不是崩溃）—— 完全吻合"应用被自己关掉"。
//
// 现改为 **Win32 原生 PeekMessage/DispatchMessage 泵**（JUCE 在 Windows 上的
// `InternalMessageQueue::dispatchNextMessage` 本质就是这套），带条数预算防止一次泵太久；
// 绝不调用 `stopDispatchLoop` / `runDispatchLoop`，因此不会污染任何 JUCE 退出标志。
// 注意：独立控制台程序也可以用 stopDispatchLoop 造泵（自己就是主循环、马上结束），
// 标志置位无害；生产代码绝不能照抄。
//
//==============================================================================
// 第 137 轮（用户："给可能花长时间的打开工程/加载插件加上真加载界面"）。
//
// 之前这块遮罩"像假的"：
//   · 只显示一句固定文案，用户看不出卡在哪、还要多久；
//   · 没有计时，5 秒和 50 秒长得一模一样 —— 只能猜程序是不是死了；
//   · 大插件实例化期间消息线程被占住（这无法避免），但至少要把
//     "正在加载什么、可能多久、别关"说明白。
//
// 本轮补上：**步骤计数**（第 N/M 步）、**明细行**（当前轨道/插件/文件名）、
// **已用时间**（每帧按真实时钟重算）、以及大插件场景的提示行。
// 新增 `ScopedBusyOverlay` 把"建遮罩 → 干活 → 收遮罩"收敛成一处，
// 避免每个调用点各写一遍。
//==============================================================================
class LoadingOverlay final : public juce::Component
{
public:
    LoadingOverlay (juce::Component& parent, const juce::String& title)
        : _title (title)
    {
        setInterceptsMouseClicks (true, true);   // 加载期间别让用户点到后面的控件
        setAlwaysOnTop (true);
        parent.addAndMakeVisible (this);
        setBounds (parent.getLocalBounds());
        _started_ms = juce::Time::getMillisecondCounterHiRes();

        // 至少画一帧，避免"点了打开之后一片空白"。
        Refresh();
    }

    ~LoadingOverlay() override
    {
        if (auto* parent = getParentComponent())
            parent->removeChildComponent (this);
    }

    // 父容器尺寸变化时保持铺满（加载期间用户拖窗口不算常见，但不能留缝）。
    void parentSizeChanged() override
    {
        if (auto* parent = getParentComponent())
            setBounds (parent->getLocalBounds());
    }

    void SetTitle (const juce::String& title) { _title = title; Refresh(); }

    // progress 0..1（< 0 = 不确定进度，画成来回滚动的条）。
    void SetProgress (double progress, const juce::String& message)
    {
        _progress = progress;
        _message = message;
        Refresh();
    }

    // 明细行：当前在处理的条目（轨道名 / 插件名 / 文件名）。可留空。
    void SetDetail (const juce::String& detail) { _detail = detail; Refresh(); }

    // 步骤计数：total <= 0 表示不显示。
    void SetStep (int step, int total)
    {
        _step = step;
        _step_total = total;
        Refresh();
    }

    // 底部提示（例如"大插件可能要十几秒，请勿关闭程序"）。可留空。
    void SetHint (const juce::String& hint) { _hint = hint; Refresh(); }

    void paint (juce::Graphics& g) override
    {
        // 半透明黑罩：既能压住后面的界面，又能让用户看到"程序还在"。
        g.fillAll (august::ui::Theme::Current().window_bg.withAlpha (0.85f));

        const bool has_detail = _detail.isNotEmpty();
        const bool has_hint = _hint.isNotEmpty();
        const int box_h = 122 + (has_detail ? 20 : 0) + (has_hint ? 18 : 0);

        auto area = getLocalBounds().withSizeKeepingCentre (500, box_h);
        g.setColour (august::ui::Theme::Current().panel_bg);
        g.fillRoundedRectangle (area.toFloat(), 8.0f);
        g.setColour (august::ui::Theme::Current().grid_line);
        g.drawRoundedRectangle (area.toFloat(), 8.0f, 1.0f);

        auto content = area.reduced (20, 16);
        g.setColour (august::ui::Theme::Current().text);
        g.setFont (august::ui::UiFontOptions (15.0f).withStyle ("Bold"));
        g.drawText (_title, content.removeFromTop (24), juce::Justification::centredLeft);

        g.setColour (august::ui::Theme::Current().text);
        g.setFont (august::ui::UiFontOptions (13.0f));
        g.drawText (_message, content.removeFromTop (22), juce::Justification::centredLeft);

        if (has_detail)
        {
            g.setColour (august::ui::Theme::Current().dim_text);
            g.setFont (august::ui::UiFontOptions (11.5f));
            g.drawText (_detail, content.removeFromTop (18),
                        juce::Justification::centredLeft, true);
        }

        // 进度条
        auto bar = content.removeFromTop (12).toFloat();
        g.setColour (august::ui::Theme::Current().control_bg);
        g.fillRoundedRectangle (bar, 6.0f);
        g.setColour (august::ui::Theme::Current().accent);
        if (_progress >= 0.0)
        {
            const float w = juce::jmax (6.0f, bar.getWidth() * (float) juce::jlimit (0.0, 1.0, _progress));
            g.fillRoundedRectangle (bar.withWidth (w), 6.0f);
        }
        else
        {
            // 不确定进度：画一段来回滑动的块。
            const float w = bar.getWidth() * 0.3f;
            const float t = (float) (juce::Time::getMillisecondCounterHiRes() * 0.0008);
            const float phase = std::fmod (t, 1.0f);
            const float x = bar.getX() + (bar.getWidth() - w) * (phase < 0.5f ? phase * 2.0f
                                                                            : (1.0f - phase) * 2.0f);
            g.fillRoundedRectangle (bar.withX (x).withWidth (w), 6.0f);
        }

        // 底部：左=步骤 / 右=已用时（按真实时钟，暂停后重新泵也能立刻对上）。
        auto footer = content.removeFromTop (18);
        g.setFont (august::ui::UiFontOptions (11.5f));
        g.setColour (august::ui::Theme::Current().dim_text);
        if (_step_total > 0)
            g.drawText (juce::String (u8"第 ") + juce::String (_step) + juce::String (u8" / ")
                            + juce::String (_step_total) + juce::String (u8" 步"),
                        footer, juce::Justification::centredLeft, false);

        const double elapsed_ms = juce::Time::getMillisecondCounterHiRes() - _started_ms;
        g.drawText (juce::String (u8"已用 ") + juce::String (elapsed_ms / 1000.0, 1)
                        + juce::String (u8" 秒"),
                    footer, juce::Justification::centredRight, false);

        if (has_hint)
        {
            g.setColour (august::ui::Theme::Current().warning);
            g.drawText (_hint, content.removeFromTop (16),
                        juce::Justification::centredLeft, true);
        }
    }

    // 让 Windows 有机会处理消息 → 不再显示"未响应"。
    //
    // ★ 绝不能用 `stopDispatchLoop()`（见文件头第 91 轮说明）：它会永久置位
    //   JUCE 应用级退出标志，加载结束后主循环立即退出 = 主窗口被关掉。
    // 这里直接派发 Win32 消息，等价于 JUCE 自己的消息泵，但不碰 JUCE 的任何状态。
    void Pump()
    {
       #if JUCE_WINDOWS
        MSG msg {};
        // 条数预算：一次最多处理 48 条，避免把加载拖成"边加载边响应输入"。
        for (int i = 0; i < 48; ++i)
        {
            if (! PeekMessage (&msg, nullptr, 0, 0, PM_REMOVE))
                break;

            if (msg.message == WM_QUIT)
            {
                // 用户真的点了退出：把 WM_QUIT 放回去，交给 JUCE 主循环正常处理，
                // 不在这里吞掉、也不自己触发 quit。
                PostQuitMessage ((int) msg.wParam);
                break;
            }

            TranslateMessage (&msg);
            DispatchMessage (&msg);
        }
       #else
        // 非 Windows 平台没有可直接用的系统队列泵；退化为不泵（只重绘），
        // 至少不会引发退出。真要跨平台再补各平台的等价实现。
        juce::Thread::sleep (1);
       #endif
    }

    void Refresh()
    {
        repaint();
        // Win32 泵会派发 WM_PAINT，把这一帧真正画出来；这里不调用任何
        // JUCE dispatch loop（见文件头第 91 轮说明）。
        Pump();
    }

    // 该在哪个组件上铺遮罩：优先用顶层窗口的**内容组件**（标题栏仍在，
    // 用户能看到工程名），拿不到才退回调用方给的组件。
    static juce::Component* FindHostComponent (juce::Component& any)
    {
        if (auto* top = any.getTopLevelComponent())
            if (auto* window = dynamic_cast<juce::DocumentWindow*> (top))
                if (auto* content = window->getContentComponent())
                    return content;
        return &any;
    }

    // 探针用：已经过去了多少毫秒（验证计时确实在走，而不是静态文案）。
    double DebugElapsedMs() const
    {
        return juce::Time::getMillisecondCounterHiRes() - _started_ms;
    }

private:
    juce::String _title;
    juce::String _message;
    juce::String _detail;
    juce::String _hint;
    double _progress = -1.0;
    double _started_ms = 0.0;
    int _step = 0;
    int _step_total = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LoadingOverlay)
};

//==============================================================================
// 第 137 轮：把"建遮罩 → 干活 → 收遮罩"收敛成一处。
//
// 用法：
//     august::ui::ScopedBusyOverlay busy (*this, u8"正在加载插件");
//     busy.Step (u8"读取插件信息…");
//     ... 耗时的同步调用 ...
//     busy.Step (u8"实例化插件…", 0.6);
//
// 注意：它是**同步**的 —— 干活的函数在消息线程上阻塞时，遮罩停在这一帧。
// 这是插件实例化的硬约束（见文件头），能做的只有把"在做什么"提前画出来。
//==============================================================================
class ScopedBusyOverlay
{
public:
    ScopedBusyOverlay (juce::Component& parent,
                       const juce::String& title,
                       const juce::String& message = {})
    {
        if (auto* host = LoadingOverlay::FindHostComponent (parent))
        {
            _overlay = std::make_unique<LoadingOverlay> (*host, title);
            if (message.isNotEmpty())
                _overlay->SetProgress (-1.0, message);
        }
    }

    ~ScopedBusyOverlay()
    {
        if (_overlay != nullptr)
            _overlay->Refresh();   // 收之前再泵一帧，避免残影
        _overlay.reset();
    }

    void Step (const juce::String& message, double progress = -1.0)
    {
        if (_overlay != nullptr)
            _overlay->SetProgress (progress, message);
    }

    void Detail (const juce::String& text)
    {
        if (_overlay != nullptr)
            _overlay->SetDetail (text);
    }

    void Hint (const juce::String& text)
    {
        if (_overlay != nullptr)
            _overlay->SetHint (text);
    }

    LoadingOverlay* Get() const noexcept { return _overlay.get(); }

private:
    std::unique_ptr<LoadingOverlay> _overlay;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ScopedBusyOverlay)
};

} // namespace august::ui
