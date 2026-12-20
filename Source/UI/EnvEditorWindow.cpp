#include "EnvEditorWindow.h"
#include "Theme.h"
#include "Audio/AudioEngine.h"
#include <cmath>

namespace august {

namespace {
const juce::Identifier kPropClipLengthBeats { "lengthBeats" };
} // namespace

//==============================================================================
EnvEditorWindow::EnvEditorWindow (ProjectModel& model, AudioEngine& engine, int track_id,
                                  MixNodeID node_id, std::function<void()> on_closed)
    : juce::DocumentWindow (juce::String (u8"包络编辑器 · August"), august::ui::Theme::GetWindowBackground(),
                            juce::DocumentWindow::allButtons, true),
      _on_closed (std::move (on_closed))
{
    setUsingNativeTitleBar (false);   // 第 105 轮：统一深色自绘标题栏
    setResizable (true, false);
    setContentOwned (new EnvEditorComponent (model, engine, track_id, node_id), true);
    centreWithSize (760, 500);
    setVisible (true);
}

void EnvEditorWindow::closeButtonPressed()
{
    // 与其他窗口一致：延迟销毁（不能在窗口自身回调中删除自身）。
    if (_on_closed)
        juce::MessageManager::callAsync ([on_closed = _on_closed] { on_closed(); });
}

//==============================================================================
EnvEditorWindow::EnvEditorComponent::EnvEditorComponent (ProjectModel& model,
                                                        AudioEngine& engine,
                                                        int track_id, MixNodeID node_id)
    : _model (model), _engine (engine), _track_id (track_id), _node_id (node_id)
{
    const auto* graph = _model.GetTrackGraph (track_id);
    const auto* node = graph != nullptr ? graph->GetNode (node_id) : nullptr;
    _title_label.setText (juce::String (u8"包络：") + juce::String (node != nullptr ? node->title
                                                                       : juce::String ("env")),
                          juce::dontSendNotification);
    august::ui::Theme::BindColour (_title_label, juce::Label::textColourId, august::ui::ThemeSlot::text);
    addAndMakeVisible (_title_label);
    addAndMakeVisible (_manual_button);

    _curve_button.setButtonText (u8"曲线：线性");
    _curve_button.onClick = [this] { ShowCurveModeMenu(); };
    addAndMakeVisible (_curve_button);

    // 第 135 轮：横向滚动条（AutoHide 关掉，由 UpdateScrollBarRange 决定显隐）。
    _h_scroll.setAutoHide (false);
    _h_scroll.addListener (this);
    addAndMakeVisible (_h_scroll);

    _grid_unit_beats = model.GetGridUnitBeats();
    RefreshContentSizes();
    _model.AddModelListener (this);
}

EnvEditorWindow::EnvEditorComponent::~EnvEditorComponent()
{
    _model.RemoveModelListener (this);
}

void EnvEditorWindow::EnvEditorComponent::resized()
{
    _title_label.setBounds (8, 4, 320, 20);
    _manual_button.setBounds (getWidth() - 28, 3,
                              august::ui::ManualButton::kPreferredSize,
                              august::ui::ManualButton::kPreferredSize);
    _curve_button.setBounds (340, 4, 110, 20);
    _h_scroll.setBounds (0, getHeight() - kScrollHeight, getWidth(), kScrollHeight);

    // 窗口大小变了 = 可视宽变了，滚动范围要跟着重算（首次 layout 也走这里）。
    UpdateScrollBarRange();
}

// 第 135 轮（用户："让我在轨道的曲线编辑窗也可以左右滚动"）：
// 旧实现是 `setSize(needed, ...)` —— 把**窗口本身**越撑越宽。内容一长（或者缩放
// 放大）窗口就超出屏幕，右侧那截既看不到也够不着，用户看到的"不能左右滚动"就是它。
// 现在窗口尺寸完全交给用户拖，超出可视宽的部分靠底部横向滚动条 + Shift 滚轮。
void EnvEditorWindow::EnvEditorComponent::RefreshContentSizes()
{
    UpdateScrollBarRange();
}

void EnvEditorWindow::EnvEditorComponent::UpdateScrollBarRange()
{
    // 内容长度 = 关键点最右 + 余量，至少 4 拍（与绘制用的 length_beats 同一套算法）。
    double max_beat = 0.0;
    if (const auto* graph = _model.GetTrackGraph (_track_id))
        for (const auto& point : graph->GetNodeEnvPoints (_node_id))
            max_beat = juce::jmax (max_beat, point.beat);
    const double length_beats = juce::jmax (4.0, max_beat + 2.0);

    const double content_width = length_beats * _pixels_per_beat + 64.0;
    const double visible_width = juce::jmax (1.0, (double) getWidth());

    _scroll_x = juce::jlimit (0.0, juce::jmax (0.0, content_width - visible_width), _scroll_x);
    _h_scroll.setRangeLimits (0.0, juce::jmax (content_width, visible_width));
    _h_scroll.setCurrentRange (_scroll_x, visible_width, juce::dontSendNotification);
    _h_scroll.setVisible (content_width > visible_width + 1.0);
    _h_scroll.setSingleStepSize (juce::jmax (8.0, visible_width * 0.1));
}

void EnvEditorWindow::EnvEditorComponent::scrollBarMoved (juce::ScrollBar* scroll_bar,
                                                          double new_range_start)
{
    if (scroll_bar != &_h_scroll)
        return;
    _scroll_x = new_range_start;
    repaint();
}

double EnvEditorWindow::EnvEditorComponent::BeatToX (double beat) const noexcept
{
    // 第 135 轮：减去横向滚动偏移。绘制与命中**必须**共用这一个函数，
    // 否则滚动后"看到的点"和"点得到的点"会错开。
    return 8.0 + beat * _pixels_per_beat - _scroll_x;
}

double EnvEditorWindow::EnvEditorComponent::XToBeat (double x) const noexcept
{
    return (x + _scroll_x - 8.0) / _pixels_per_beat;
}

double EnvEditorWindow::EnvEditorComponent::SnapBeatToGrid (double beat) const noexcept
{
    return std::round (beat / _grid_unit_beats) * _grid_unit_beats;
}

int EnvEditorWindow::EnvEditorComponent::HitTestPoint (juce::Point<float> pos) const
{
    const auto& points = _model.GetTrackGraph (_track_id)->GetNodeEnvPoints (_node_id);
    for (const auto& point : points)
    {
        const float px = (float) BeatToX (point.beat);
        const float py = (float) (kAxisHeight + 22 + (1.0 - point.value) * kGridHeight);
        if (std::fabs (px - pos.x) < 16.0f && std::fabs (py - pos.y) < 16.0f)
            return point.id;
    }
    return -1;
}

void EnvEditorWindow::EnvEditorComponent::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().panel_bg);

    const auto* graph = _model.GetTrackGraph (_track_id);
    if (graph == nullptr)
        return;
    const auto& points = graph->GetNodeEnvPoints (_node_id);
    const int curve_mode = graph->GetNodeEnvCurveMode (_node_id);

    double max_beat = 0.0;
    for (const auto& point : points)
        max_beat = juce::jmax (max_beat, point.beat);
    const double length_beats = juce::jmax (4.0, max_beat + 2.0);

    const double grid_top = kAxisHeight + 22;
    const double grid_bottom = kAxisHeight + 22 + kGridHeight;

    // 纵轴：包络值为归一化增益 0..1。
    g.setColour (august::ui::Theme::Current().dim_text);
    g.setFont (august::ui::UiFontOptions (11.0f));
    g.drawText ("1.0", 8, (int) grid_top - 16, 160, 14, juce::Justification::centredLeft);
    g.drawText ("0.0", 8, (int) grid_bottom + 2, 160, 14, juce::Justification::centredLeft);

    // 拍网格线（细分跟随钢琴窗网格设置）。
    g.setColour (august::ui::Theme::Current().canvas_bg);
    for (double beat = 0.0; beat <= length_beats + 0.5; beat += _grid_unit_beats)
        g.fillRect ((float) BeatToX (beat), (float) grid_top, 1.0f, (float) kGridHeight);

    // 小节线。
    g.setColour (august::ui::Theme::Current().dim_text);
    for (double beat = 0.0; beat <= length_beats + 0.5; beat += 4.0)
        g.fillRect ((float) BeatToX (beat), (float) grid_top, 2.0f, (float) kGridHeight);

    // 10 等分横向辅助线（仅视觉参考）。
    g.setColour (august::ui::Theme::Current().grid_line);
    for (int i = 0; i <= 10; ++i)
    {
        const float y = (float) (grid_top + i * kGridHeight / 10);
        g.fillRect (0.0f, y, (float) getWidth(), 1.0f);
    }

    _curve_button.setButtonText (curve_mode == 0
                                     ? juce::String (u8"曲线：阶梯")
                                     : juce::String (u8"曲线：线性"));

    // 曲线。
    if (points.size() >= 2)
    {
        juce::Path path;
        constexpr int kSamples = 256;
        for (int i = 0; i <= kSamples; ++i)
        {
            const double beat = length_beats * i / kSamples;
            double value = 0.0;
            // 与处理器一致的求值。
            const NodeEnvPoint* prev_point = &points.front();
            const NodeEnvPoint* next_point = &points.back();
            for (size_t p = 0; p < points.size(); ++p)
            {
                if (points[p].beat <= beat)
                    prev_point = &points[p];
                else
                {
                    next_point = &points[p];
                    break;
                }
            }
            value = prev_point->value;
            if (curve_mode == 1 && next_point != prev_point && next_point->beat > prev_point->beat
                && prev_point->beat < beat)
            {
                const double t = (beat - prev_point->beat) / (next_point->beat - prev_point->beat);
                value = prev_point->value + (next_point->value - prev_point->value) * t;
            }
            const float x = (float) BeatToX (beat);
            const float y = (float) (grid_top + (1.0 - value) * kGridHeight);
            if (i == 0)
                path.startNewSubPath (x, y);
            else
                path.lineTo (x, y);
        }
        g.setColour (juce::Colour (0xffd500f9));   // theme-ok: Env 曲线识别色
        g.strokePath (path, juce::PathStrokeType (2.0f));
    }

    // 关键点 + 数值标签。
    for (const auto& point : points)
    {
        const float px = (float) BeatToX (point.beat);
        const float py = (float) (grid_top + (1.0 - point.value) * kGridHeight);
        g.setColour (august::ui::Theme::Current().text);
        g.fillEllipse (px - 4.0f, py - 4.0f, 8.0f, 8.0f);
        g.setColour (juce::Colour (0xffd500f9));   // theme-ok: Env 曲线识别色
        g.drawEllipse (px - 4.0f, py - 4.0f, 8.0f, 8.0f, 1.5f);
        g.setColour (august::ui::Theme::Current().dim_text);
        g.setFont (august::ui::UiFontOptions (10.0f));
        g.drawText (juce::String (point.value, 2),
                    juce::Rectangle<float> (px + 6.0f, py - 10.0f, 80.0f, 14.0f),
                    juce::Justification::centredLeft);
    }
}

void EnvEditorWindow::EnvEditorComponent::mouseDown (const juce::MouseEvent& event)
{
    if (event.y < kAxisHeight + 22)
        return;

    const int hit = HitTestPoint (event.position);
    if (hit > 0)
    {
        _drag_mode = DragMode::kMove;
        _drag_point_id = hit;
    }
    else if (event.mods.isRightButtonDown() || event.mods.isAltDown())
    {
        // 右键：命中关键点删该点；未命中删除该节拍线上的全部关键点。
        if (hit > 0)
            _model.GetOrCreateTrackGraph (_track_id).RemoveNodeEnvPoint (_node_id, hit);
        else
            _model.GetOrCreateTrackGraph (_track_id).RemoveNodeEnvPointsAtBeat (
                _node_id, SnapBeatToGrid (XToBeat (event.x)));
        _drag_mode = DragMode::kNone;
        _drag_point_id = -1;
        SyncToEngine();
        RefreshContentSizes();
        repaint();
    }
    else
    {
        // 左键：创建关键点（拖拽跨过节拍线逐格生成）。
        _drag_mode = DragMode::kCreate;
        const double beat = SnapBeatToGrid (XToBeat (event.x));
        const double value = juce::jlimit (0.0, 1.0, 1.0 - (event.y - kAxisHeight - 22) / kGridHeight);
        _drag_point_id = _model.GetOrCreateTrackGraph (_track_id).AddNodeEnvPoint (_node_id, beat, value);
        _last_created_beat = beat;
        SyncToEngine();
        RefreshContentSizes();
        repaint();
    }
}

void EnvEditorWindow::EnvEditorComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (_drag_mode == DragMode::kNone || event.y < kAxisHeight + 22)
        return;

    const double beat = juce::jmax (0.0, SnapBeatToGrid (XToBeat (event.x)));
    const double value = juce::jlimit (0.0, 1.0, 1.0 - (event.y - kAxisHeight - 22) / kGridHeight);

    if (_drag_mode == DragMode::kCreate)
    {
        // 拖拽绘制：每次跨过一条新节拍线就在该位置生成新关键点。
        if (_drag_point_id > 0 && std::fabs (beat - _last_created_beat) > 1e-9)
        {
            const int new_point_id = _model.GetOrCreateTrackGraph (_track_id).AddNodeEnvPoint (
                _node_id, beat, value);
            if (new_point_id > 0)
                _drag_point_id = new_point_id;
            _last_created_beat = beat;
        }
        if (_drag_point_id > 0)
            _model.GetOrCreateTrackGraph (_track_id).SetNodeEnvPoint (
                _node_id, _drag_point_id, beat, value);
    }
    else if (_drag_mode == DragMode::kMove && _drag_point_id > 0)
    {
        _model.GetOrCreateTrackGraph (_track_id).SetNodeEnvPoint (
            _node_id, _drag_point_id, beat, value);
    }
    SyncToEngine();
    RefreshContentSizes();
    repaint();
}

void EnvEditorWindow::EnvEditorComponent::mouseUp (const juce::MouseEvent& event)
{
    ignoreUnused (event);
    _drag_mode = DragMode::kNone;
    _drag_point_id = -1;
}

void EnvEditorWindow::EnvEditorComponent::mouseDoubleClick (const juce::MouseEvent& event)
{
    if (event.y < kAxisHeight + 22)
        return;

    int point_id = HitTestPoint (event.position);
    if (point_id <= 0)
    {
        const double beat = SnapBeatToGrid (XToBeat (event.x));
        const double value = juce::jlimit (0.0, 1.0, 1.0 - (event.y - kAxisHeight - 22) / kGridHeight);
        point_id = _model.GetOrCreateTrackGraph (_track_id).AddNodeEnvPoint (_node_id, beat, value);
        SyncToEngine();
        RefreshContentSizes();
        repaint();
    }
    if (point_id > 0)
        EditPointValueDialog (point_id);
}

void EnvEditorWindow::EnvEditorComponent::EditPointValueDialog (int point_id)
{
    auto* graph = _model.GetTrackGraph (_track_id);
    const auto& points = graph->GetNodeEnvPoints (_node_id);
    const NodeEnvPoint* found = nullptr;
    for (const auto& point : points)
    {
        if (point.id == point_id)
        {
            found = &point;
            break;
        }
    }
    if (found == nullptr)
        return;

    auto* dialog = new juce::AlertWindow (juce::String (u8"设置包络数值"),
                                          juce::String (u8"输入包络值（0.00 … 1.00）："),
                                          juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("value", juce::String (found->value, 2));
    dialog->addButton (u8"确定", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (u8"取消", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([this, point_id, dialog] (int result)
                                             {
                                                 if (result == 1)
                                                 {
                                                     const auto& pts = _model.GetTrackGraph (_track_id)
                                                                           ->GetNodeEnvPoints (_node_id);
                                                     // 保留原拍，只改值。
                                                     for (const auto& point : pts)
                                                     {
                                                         if (point.id == point_id)
                                                         {
                                                             const double v = juce::jlimit (
                                                                 0.0, 1.0,
                                                                 dialog->getTextEditorContents ("value")
                                                                     .getDoubleValue());
                                                             _model.GetOrCreateTrackGraph (_track_id)
                                                                 .SetNodeEnvPoint (_node_id, point_id,
                                                                                   point.beat, v);
                                                             break;
                                                         }
                                                     }
                                                     SyncToEngine();
                                                     repaint();
                                                 }
                                                 delete dialog;
                                             });
    dialog->enterModalState (true, callback, false);
}

void EnvEditorWindow::EnvEditorComponent::ShowCurveModeMenu()
{
    auto* graph = _model.GetTrackGraph (_track_id);
    const int current = graph->GetNodeEnvCurveMode (_node_id);
    juce::PopupMenu menu;
    menu.addItem (1, juce::String (u8"阶梯（保持到下一个点）"), true, current == 0);
    menu.addItem (2, juce::String (u8"线性"), true, current == 1);
    menu.showMenuAsync (juce::PopupMenu::Options(),
                        [this] (int result)
                        {
                            if (result >= 1 && result <= 2)
                            {
                                _model.GetOrCreateTrackGraph (_track_id).SetNodeEnvCurveMode (
                                    _node_id, result - 1);
                                SyncToEngine();
                                repaint();
                            }
                        });
}

void EnvEditorWindow::EnvEditorComponent::mouseWheelMove (
    const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel)
{
    // 第 135 轮：横向滚动。Shift+滚轮、触控板横向（deltaX）都走这条。
    // 判定"以横向为主"：|deltaX| 大于 |deltaY| 也算，避免触控板被当成缩放。
    const bool horizontal = event.mods.isShiftDown()
                            || std::fabs (wheel.deltaX) > std::fabs (wheel.deltaY);
    if (horizontal)
    {
        const double amount = (std::fabs (wheel.deltaX) > 0.001f ? wheel.deltaX : wheel.deltaY);
        if (std::fabs (amount) < 0.001)
            return;

        const double content_width = _h_scroll.getRangeLimit().getEnd();
        const double max_scroll = juce::jmax (0.0, content_width - (double) getWidth());
        // 方向：内容随滚轮反向走（与钢琴窗/自动化窗一致）。
        _scroll_x = juce::jlimit (0.0, max_scroll, _scroll_x - amount * 240.0);
        _h_scroll.setCurrentRangeStart (_scroll_x, juce::dontSendNotification);
        repaint();
        return;
    }

    if (std::fabs (wheel.deltaY) < 0.01f)
        return;
    _pixels_per_beat = juce::jlimit (kMinPixelsPerBeat, kMaxPixelsPerBeat,
                                     _pixels_per_beat * (wheel.deltaY > 0 ? 1.15 : 1.0 / 1.15));
    RefreshContentSizes();
    repaint();
}

void EnvEditorWindow::EnvEditorComponent::valueTreePropertyChanged (
    juce::ValueTree& tree, const juce::Identifier& property)
{
    ignoreUnused (tree);
    // 网格跟随钢琴窗设置（模型 gridDivision 变化时同步）。
    if (property == juce::Identifier ("gridDivision"))
        _grid_unit_beats = _model.GetGridUnitBeats();
    repaint();
}

void EnvEditorWindow::EnvEditorComponent::SyncToEngine()
{
    const auto error = _engine.SyncTrackToMixGraph (_track_id);
    ignoreUnused (error);
}

} // namespace august
