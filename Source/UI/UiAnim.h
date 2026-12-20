#pragma once

//==============================================================================
// 第 74 轮（用户："给各个界面加一些动效，优化各种使用体验"）：
// **界面动效的统一入口**。
//
// 设计原则（为什么这么克制）：
//   · 只用 JUCE 自带的 `ComponentAnimator` —— 它自带 WeakReference 保护，
//     动画途中组件被销毁也不会野指针；不需要我们为每个控件再写一个 Timer。
//   · 动效只做「出现」和「让位」，不做内容变形（不缩放文字、不做弹性回弹）：
//     这是 DAW，用户在看波形/音符，动效多一分就多一分干扰。
//   · 时长统一 110~180ms：短到不挡住操作，长到能被眼睛捕捉。
//
// 明确不做：列表滚动惯性、hover 追踪动画、弹窗抖动 —— 长时间工作时只会烦人。
//==============================================================================

#include <JuceHeader.h>

namespace august::ui
{

// 动画总开关。探针截图 / 自动化测试里关掉（否则截到的是 alpha=0 的窗口）。
inline bool& AnimationsEnabled()
{
    static bool enabled = true;
    return enabled;
}

// 窗口打开：先隐形显示，再淡入。
// 关键点是**先 setVisible 再动画** —— 否则窗口还没上桌面，animator 拿不到 peer。
inline void ShowWindowFaded (juce::Component& window, int ms = 170)
{
    if (! AnimationsEnabled())
    {
        window.setAlpha (1.0f);
        window.setVisible (true);
        window.toFront (true);
        return;
    }

    if (window.isVisible() && window.getAlpha() > 0.99f)
    {
        window.setAlpha (1.0f);
        window.toFront (true);
        return;
    }

    window.setAlpha (0.0f);
    window.setVisible (true);
    window.toFront (true);
    juce::Desktop::getInstance().getAnimator()
        .animateComponent (&window, window.getBounds(), 1.0f, ms, true, 0.0, 0.0);
}

// 子控件出现：淡入 + 从左侧滑入几像素（工具组展开、设置面板）。
// 必须在**宿主已经排好版**之后调用（否则 target 是旧 bounds）。
inline void FadeInChild (juce::Component& child, int ms = 150, int slide = 6)
{
    if (! AnimationsEnabled())
    {
        child.setAlpha (1.0f);
        return;
    }

    const auto target = child.getBounds();
    child.setAlpha (0.0f);
    juce::Desktop::getInstance().getAnimator()
        .animateComponent (&child, target.translated (-slide, 0), 1.0f, ms, false, 0.0, 0.0);
}

// 子控件消失：淡出 + 左移（调用方负责在动画结束后 setVisible(false)）。
inline void FadeOutChild (juce::Component& child, int ms = 110, int slide = 6)
{
    if (! AnimationsEnabled())
    {
        child.setVisible (false);
        return;
    }

    const auto target = child.getBounds();
    juce::Desktop::getInstance().getAnimator()
        .animateComponent (&child, target.translated (-slide, 0), 0.0f, ms, false, 0.0, 0.0);
}

//==============================================================================
// 第 134 轮（用户："增加一些提升手感的动画"）：按下脉冲。
//
// 点下去的那一帧先把控件压暗一点点再弹回（alpha 0.55 → 1），90ms 就结束：
// 它给的是"我确实点到了"的即时反馈，不做位移动画 —— DAW 里控件位置跳动会让人
// 误以为布局变了。ComboBox/TextButton 在 JUCE 里本身没有按下动画。
//==============================================================================
inline void Pulse (juce::Component& comp, float dip = 0.55f, int ms = 90)
{
    if (! AnimationsEnabled() || comp.getWidth() <= 0)
        return;

    // 回到 1.0（而不是"点下去那一刻的 alpha"）：连点时若把脉冲进行中的 0.55
    // 当成目标，按钮会一直停半透明。
    comp.setAlpha (juce::jmin (comp.getAlpha(), dip));
    juce::Desktop::getInstance().getAnimator()
        .animateComponent (&comp, comp.getBounds(), 1.0f, ms, false, 0.0, 0.0);
}

// 行 / 面板的"出现即高亮"：从 from 渐变到 to（用在选中行闪一下）。
inline void FlashAlpha (juce::Component& comp, float from, float to, int ms = 220)
{
    if (! AnimationsEnabled())
    {
        comp.setAlpha (to);
        return;
    }
    comp.setAlpha (from);
    juce::Desktop::getInstance().getAnimator()
        .animateComponent (&comp, comp.getBounds(), to, ms, false, 0.0, 0.0);
}

} // namespace august::ui
