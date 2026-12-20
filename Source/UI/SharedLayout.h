#pragma once

#include <JuceHeader.h>
#include "LaneLayout.h"

namespace august {

//==============================================================================
// 共享布局常量：保证左侧轨道栏与右侧 lane 视觉对齐。
//
// 行高常量（kLaneHeight / kModuleRowHeight）定义在 LaneLayout.h —— 那里没有
// juce_gui_basics 依赖，纯模型测试也能用。这里做一次一致性静态断言，
// 防止两处定义漂移（历史上正是"左右各自算高度"导致轨道错位）。
// 第 125 轮：行高改为设置驱动，静态断言取消。
static_assert (kModuleRowHeight == 32, "default module row height");
// 右侧时间线工具栏高度（Grid 下拉框所在行）。
constexpr int kTimelineToolbarHeight = 24;
// 两侧**顶部区域**高度必须完全一致，否则左侧轨道行与右侧 lane 会整体错位
// （用户问题 4：「所有轨道都错位了，是那几个按钮的顶部栏太高的问题」）。
//
// 历史坑：左侧原本是「22px 标题 + 84px 两行按钮」= 106px，右侧是
// 「24px 工具栏 + 112px 标尺」= 136px。相差 30px，于是右边所有 lane 都比
// 左边的轨道行高 30px —— 看起来"所有轨道都错位"。
//
// 现在唯一事实来源是本常量：左右两侧都从各自顶部的 0 处切走 kTopAreaHeight，
// 第一个轨道行/第一条 lane 都从 y = kTopAreaHeight 开始。
constexpr int kTopAreaHeight = 64;
// 左侧轨道栏工具条高度 = 顶部区域高度（按钮直接占满，不再另加标题行）。
constexpr int kTrackToolbarHeight = kTopAreaHeight;
// 轨道栏左右边距（右侧时间线无此边距，只影响视觉不影响行对齐）。
constexpr int kTrackListSideMargin = 0;

//==============================================================================
// 可联动滚动条的 Viewport：垂直滚动同步给另一侧；水平滚动回调供标尺跟随。
// 内部带 _syncing 标志防止滚动事件互触发循环。
class LinkedViewport final : public juce::Viewport
{
public:
    LinkedViewport() = default;

    std::function<void (double)> OnVerticalScroll;
    std::function<void (double)> OnHorizontalScroll;

    void scrollBarMoved (juce::ScrollBar* scrollBarThatHasMoved, double newRangeStart) override
    {
        juce::Viewport::scrollBarMoved (scrollBarThatHasMoved, newRangeStart);
        // 垂直/水平的广播统一交给 visibleAreaChanged（滚轮、拖动、代码设置都会触发它）。
    }

    // 第 124 轮（用户："少时后轨道头和编辑区的位移可能出现偏移"）：
    // 旧实现只在 scrollBarMoved（拖滚动条）里同步；**滚轮滚动**走的是
    // Viewport::mouseWheelMove → 内部 setViewPosition，不会调 scrollBarMoved，
    // 于是左侧轨道头与右侧时间线各滚各的，越用越错开。
    // visibleAreaChanged 是任何滚动都会触发的虚回调，放在这里才不会漏。
    void visibleAreaChanged (const juce::Rectangle<int>& newVisibleArea) override
    {
        juce::Viewport::visibleAreaChanged (newVisibleArea);
        if (_syncing)
            return;
        if (OnVerticalScroll != nullptr)
            OnVerticalScroll ((double) newVisibleArea.getY());
        if (OnHorizontalScroll != nullptr)
            OnHorizontalScroll ((double) newVisibleArea.getX());
    }

    // 由对方调用：跳过本组件的同步回调，避免来回踢皮球。
    // 第 124 轮：垂直同步时**保留水平位置**（旧实现写死 x=0，会把时间线的
    // 横向滚动位置清掉，看起来也像"位移偏了"）。
    void SyncFrom (double new_range_start)
    {
        _syncing = true;
        const auto pos = getViewPosition();
        setViewPosition (pos.x, (int) new_range_start);
        _syncing = false;
    }

private:
    bool _syncing = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LinkedViewport)
};

} // namespace august
