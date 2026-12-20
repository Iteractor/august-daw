//==============================================================================
// 时间轴全局概览（第 162 轮，用户 #26）。
//
// 需求原文："预览放在界面右下角，是一个长宽比较大的长方形，按下 ~ 时才显示"。
//
//   ① 默认隐藏，主界面 keyPressed 收到 `~`（KeyPress::backquoteKey / '`' 同码）时
//      调 TimelineComponent::ToggleMinimap()；
//   ② 贴在时间轴右下角，宽 ≈ 视口宽 × 0.42（下限 240，上限 720），高固定 64
//      —— 一个明显"扁长"的长方形；
//   ③ 全曲按拍映射到条宽：每行一条轨道，片段画成小色块；播放头一条竖线；
//      当前可见范围画成半透明框；
//   ④ 点击/拖动：把视口横向滚到对应的拍位（跳哪看哪）。
//
// 不写模型、不碰数据：纯读取 + 改 Viewport 的 viewPosition（消息线程）。
//==============================================================================

#include "TimelineMinimap.h"
#include "TimelineComponent.h"
#include "Theme.h"
#include "Model/ProjectModelInternal.h"

#include <algorithm>
#include <cmath>

namespace august
{


//==============================================================================
TimelineMinimap::TimelineMinimap (TimelineComponent& owner) : _owner (owner)
{
    setWantsKeyboardFocus (false);
}

double TimelineMinimap::TotalBeats() const noexcept
{
    // 第 163 轮：旧实现把下限设成 512 拍，内容只有几十拍时所有片段挤在最左
    // 几个像素里，看起来像"概览条什么也没有"。下限改成 32 拍，按真实内容铺满。
    double rightmost = 32.0;
    for (const auto& track : _owner.GetModelRef().GetTracksTree())
        for (const auto& clip : track.getChildWithName ("Clips"))
            rightmost = juce::jmax (rightmost,
                (double) clip.getProperty ("startBeat", 0.0)
                + (double) clip.getProperty ("lengthBeats", 0.0) + 8.0);
    return juce::jmax (rightmost, _owner.GetModelRef().GetPlayheadBeats() + 8.0);
}

void TimelineMinimap::paint (juce::Graphics& g)
{
    const auto& th = ui::Theme::Current();
    const auto area = getLocalBounds();

    // 第 163 轮：完全不透明 + 明确的边框。半透明时下面的 lane 网格会透出来，
    // 看起来像"概览条没画出来"（截图验收时就是这么误判的）。
    g.fillAll (th.panel_bg);
    g.setColour (th.grid_line.brighter (0.7f));
    g.drawRect (area.toFloat(), 1.0f);

    const int track_count = juce::jmax (1, (int) _owner.GetLanesRef().size());
    const float row_h = (float) getHeight() / (float) track_count;
    const double total_beats = TotalBeats();
    if (total_beats <= 0.0 || getWidth() <= 0)
        return;

    auto beat_to_x = [this, total_beats] (double beat) -> float
    {
        return (float) (juce::jlimit (0.0, total_beats, beat) / total_beats * (double) getWidth());
    };

    const auto tracks = _owner.GetModelRef().GetTracksTree();
    int lane_index = 0;
    for (const auto& track : tracks)
    {
        if (lane_index >= track_count)
            break;
        const juce::Colour colour = juce::Colour (
            (juce::uint32) (juce::int64) track.getProperty (
                "colour", (juce::int64) th.accent.getARGB()));

        const float y = row_h * (float) lane_index;
        g.setColour (th.row_alt.withAlpha (lane_index % 2 == 0 ? 0.20f : 0.08f));
        g.fillRect (0.0f, y, (float) getWidth(), juce::jmax (1.0f, row_h - 1.0f));

        g.setColour (colour.withAlpha (0.85f));
        for (const auto& clip : track.getChildWithName ("Clips"))
        {
            const double start = (double) clip.getProperty ("startBeat", 0.0);
            const double len = juce::jmax (0.05, (double) clip.getProperty ("lengthBeats", 0.0));
            const float x0 = beat_to_x (start);
            const float x1 = beat_to_x (start + len);
            g.fillRect (x0, y + 1.0f, juce::jmax (1.5f, x1 - x0),
                        juce::jmax (1.0f, row_h - 2.0f));
        }
        ++lane_index;
    }

    // 当前可见范围。
    const int view_w = juce::jmax (1, _owner.GetViewport().getViewWidth());
    const int content_w = juce::jmax (view_w, _owner.GetEditAreaRef().getWidth());
    const float vx = (float) _owner.GetViewport().getViewPositionX() / (float) content_w * (float) getWidth();
    const float vw = juce::jmax (4.0f, (float) view_w / (float) content_w * (float) getWidth());
    g.setColour (th.accent.withAlpha (0.20f));
    g.fillRect (vx, 0.0f, vw, (float) getHeight());
    g.setColour (th.accent);
    g.drawRect (vx, 0.0f, vw, (float) getHeight(), 1.5f);

    // 播放头。
    const float px = beat_to_x (_owner.GetModelRef().GetPlayheadBeats());
    g.setColour (th.warning);
    g.fillRect (px - 1.0f, 0.0f, 2.0f, (float) getHeight());
}

void TimelineMinimap::NavigateTo (float x)
{
    const double total = TotalBeats();
    if (total <= 0.0 || getWidth() <= 0)
        return;
    const double beat = juce::jlimit (0.0, total, (double) x / (double) getWidth() * total);
    const int content_w = juce::jmax (1, _owner.GetEditAreaRef().getWidth());
    const int target_x = (int) (beat / total * (double) content_w)
                         - _owner.GetViewport().getViewWidth() / 2;
    _owner.GetViewport().setViewPosition (juce::jmax (0, target_x),
                                      _owner.GetViewport().getViewPositionY());
}

void TimelineMinimap::mouseDown (const juce::MouseEvent& event)
{
    NavigateTo (event.position.x);
    _dragging = true;
}

void TimelineMinimap::mouseDrag (const juce::MouseEvent& event)
{
    if (_dragging)
        NavigateTo (event.position.x);
}

void TimelineMinimap::mouseUp (const juce::MouseEvent&)
{
    _dragging = false;
}

//==============================================================================
void TimelineComponent::ToggleMinimap() noexcept
{
    if (_minimap == nullptr)
        return;
    const bool show = ! _minimap->isVisible();
    _minimap->setVisible (show);
    // 第 167 轮：显示时提到最前。它虽然是在 _viewport 之后 addAndMakeVisible 的，
    // 但用户报"按了没反应"时也可能只是被后加的子控件盖住了 —— 显式置顶更稳。
    if (show)
        _minimap->toFront (false);
}

bool TimelineComponent::IsMinimapVisible() const noexcept
{
    return _minimap != nullptr && _minimap->isVisible();
}

juce::Component* TimelineComponent::DebugGetMinimap() noexcept
{
    return _minimap.get();
}

} // namespace august
