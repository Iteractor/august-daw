#include "NodeGraphEditor.h"
#include "AppLog.h"
#include "Theme.h"
#include "SpaceKeyHandler.h"
#include "Plugins/PluginDragHint.h"   // 拖拽带插件名
#include "ManualButton.h"               // 右上角「书」按钮
#include "ChooserLifetime.h"
#include "LoadingOverlay.h"   // 插件加载的真实进度界面
#include "Audio/AudioEngine.h"
#include "Model/PluginHealth.h"   // 插件"有问题"的统一判据 + 红色感叹号
#include "Mix/MixModels.h"
#include "Mix/Osc3Wave.h"   // 振荡器波形（与 DSP 同一份定义）
#include "Mix/Sf2Bank.h"    // SF2 音色库（选预置菜单要用到预设列表）
#include "AutomationEditorWindow.h"
#include "InstrumentWindow.h"   // 内置乐器图形界面
#include "Sf2PresetBrowserWindow.h"  // 选库 → 挑预置 → 试听 → 载入
#include "NodeGraphLayout.h"         // 整理节点（分层 + 重心排序，纯函数）
#include "UiAnim.h"              // ShowWindowFaded（乐器窗口淡入）
// 拖放文件的类型判据（与文件管理器/时间线共用同一份）。
#include "DroppedFileKinds.h"
#include <algorithm>
#include <cmath>
#include <set>
#include <vector>

namespace august {
static juce::Colour kConnectionColour() { return august::ui::Theme::Current().dim_text; }
static juce::Colour kGridMajorColour() { return august::ui::Theme::Current().grid_line; }
static juce::Colour kGridMinorColour() { return august::ui::Theme::Current().grid_line; }
static juce::Colour kBackgroundColour() { return august::ui::Theme::Current().canvas_bg; }

namespace {




const juce::Colour kMidiConnectionColour { 0xff9b59d0 };
// 连线：选中/临时/错误 —— 三种状态，跟主题状态色同源。
const juce::Colour& kSelectedConnectionColour() { return august::ui::Theme::Current().warning; }
const juce::Colour& kTempWireColour()           { return august::ui::Theme::Current().dim_text; }
const juce::Colour& kErrorFlashColour()         { return august::ui::Theme::Current().danger; }
const juce::Colour kPinColour { 0xffcfcfcf };
const juce::Colour kMidiPinColour { 0xff9b59d0 };
const juce::Identifier kPropTrackName { "name" };

constexpr double kMinZoom = 0.4;
constexpr double kMaxZoom = 2.5;
constexpr double kWorldGridSize = 40.0;

juce::Colour GetNodeTypeColour (MixNodeType type)
{
    switch (type)
    {
        // theme-ok-begin: 节点类型识别色（数据语义，不随主题变）
        case MixNodeType::kAudioIn:           return juce::Colour (0xff2e8b57);   // seagreen
        case MixNodeType::kMidiIn:            return juce::Colour (0xff8a2be2);   // blueviolet
        case MixNodeType::kTrackAudioOut:     return juce::Colour (0xffff8c00);   // darkorange
        case MixNodeType::kPluginFX:          return juce::Colour (0xff1e90ff);   // dodgerblue
        case MixNodeType::kPluginInstrument:  return juce::Colour (0xff20b2aa);   // lightseagreen
        case MixNodeType::kBroadcastSender:   return juce::Colour (0xffff6347);   // tomato
        case MixNodeType::kBroadcastReceiver: return juce::Colour (0xffdaa520);   // goldenrod
        case MixNodeType::kGroupAudioIn:      return juce::Colour (0xff4169e1);   // royalblue
        case MixNodeType::kGroupAudioOut:     return juce::Colour (0xff4169e1);   // royalblue
        // 内置 DSP 节点。
        case MixNodeType::kCombine:           return juce::Colour (0xff00bcd4);   // cyan-ish
        case MixNodeType::kSplit:             return juce::Colour (0xff26c6da);
        case MixNodeType::kCrossover:         return juce::Colour (0xff4dd0e1);
        case MixNodeType::kSwap:              return juce::Colour (0xff4fc3f7);
        case MixNodeType::kMonoFold:          return juce::Colour (0xff81d4fa);
        case MixNodeType::kVolumeLin:         return juce::Colour (0xff7cb342);   // green
        case MixNodeType::kVolumeDB:          return juce::Colour (0xff8bc34a);
        case MixNodeType::kBalance:           return juce::Colour (0xff9ccc65);
        case MixNodeType::kPan:               return juce::Colour (0xffaed581);
        case MixNodeType::kDelayMs:           return juce::Colour (0xffffa726);   // orange
        case MixNodeType::kDelayBeats:        return juce::Colour (0xffffb74d);
        case MixNodeType::kMeter:             return juce::Colour (0xffab47bc);   // purple
        case MixNodeType::kProbe:             return juce::Colour (0xffce93d8);
        case MixNodeType::kEnv:               return juce::Colour (0xffd500f9);   // magenta
        // （用户问题 6）：变调（橙）/ 图内音频进出口（绿）。
        case MixNodeType::kPitch:             return juce::Colour (0xffff8a3d);
        case MixNodeType::kPolarity:          return juce::Colour (0xffb07ad0);   // 极性：紫
        case MixNodeType::kAudioInput:        return juce::Colour (0xff4caf50);
        case MixNodeType::kAudioOutput:       return juce::Colour (0xff4caf50);
        // 暂存释放（琥珀）/ MIDI 事件节点（紫罗兰系）。
        case MixNodeType::kHoldMs:            return juce::Colour (0xffd98a20);
        case MixNodeType::kHoldBeats:         return juce::Colour (0xffdba54a);
        case MixNodeType::kMidiTranspose:     return juce::Colour (0xff9b59d0);
        case MixNodeType::kMidiNormalize:     return juce::Colour (0xff8e6bd0);
        case MixNodeType::kMidiSender:        return juce::Colour (0xffc05ad0);
        case MixNodeType::kMidiReceiver:      return juce::Colour (0xffb06ad0);
        // （批次 1）：混音处理三件套（EQ 青 / 压缩 橙 / 混响 紫）。
        case MixNodeType::kEq:                return juce::Colour (0xff00acc1);
        case MixNodeType::kCompressor:        return juce::Colour (0xffef6c00);
        case MixNodeType::kReverb:            return juce::Colour (0xff7e57c2);
        // （批次 4）：内置采样器（青绿，与插件乐器 0xff20b2aa 同族但更深）。
        case MixNodeType::kSampler:           return juce::Colour (0xff26a69a);
        // （用户："SF2 采样器…现在还是无法换色"）：
        // 这三个内置乐器以前没登记，落到 default = 灰 —— 和别的节点放一起
        // 显得"没有主题"，而且完全看不出是乐器。现在给它们乐器族颜色
        // （下面 GetNodeColour 还会再让它们跟随轨道颜色，那才是真正"能换色"）。
        case MixNodeType::kSf2:               return juce::Colour (0xff2cb1a6);
        case MixNodeType::kOsc3:              return juce::Colour (0xff3fb6a0);
        case MixNodeType::kBitInvader:        return juce::Colour (0xff5cc98f);
        // 内置限幅器（砖红，与压缩器的橙区分开）。
        case MixNodeType::kLimiter:           return juce::Colour (0xffe05555);
        default:                              return juce::Colours::grey;   // theme-ok-end
    }
}
} // namespace

//==============================================================================
NodeGraphWindow::NodeGraphWindow (std::function<void()> on_closed)
    : juce::DocumentWindow (juce::String (u8"混音节点图 · August"), august::ui::Theme::GetWindowBackground(),
                            juce::DocumentWindow::allButtons),
      _on_closed (std::move (on_closed))
{
    setUsingNativeTitleBar (false);   // 统一深色自绘标题栏
    setResizable (true, true);
}

void NodeGraphWindow::closeButtonPressed()
{
    // 不能在窗口自身的回调中删除自身；延后到消息循环执行（与 PianoRollWindow 相同）。
    juce::MessageManager::callAsync ([on_closed = _on_closed] { on_closed(); });
}

//==============================================================================
NodeGraphEditorComponent::NodeGraphEditorComponent (ProjectModel& model, AudioEngine& engine,
                                                   int track_id, NodeGraphModel* external_graph,
                                                   std::function<void()> on_external_edit,
                                                   std::function<int (MixNodeID)> node_owner)
    : _model (model), _engine (engine), _track_id (track_id),
      _graph (external_graph != nullptr ? *external_graph
                                        : _model.GetOrCreateTrackGraph (track_id)),
      _external_graph (external_graph),
      _on_external_edit (std::move (on_external_edit)),
      _node_owner (std::move (node_owner))
{
    setWantsKeyboardFocus (true);

    // 15Hz 对账推子节点的旋钮与轨道音量/声像（窗口关掉就 stopTimer）。
    startTimerHz (8);   // 加侧链后节点/引脚变多，15Hz 全图遍历偏卡

    // 框选矩形画在**最上层的透明子组件**上（节点是子组件，直接画在本组件的
    // paint 里会被它们盖住）。它不接收鼠标，事件照旧落到本组件/节点上。
    _marquee_overlay = std::make_unique<MarqueeOverlay> (*this);
    addChildComponent (*_marquee_overlay);

    // pattern 内嵌套轨道也有节点图编辑器（标题用任意位置查找）。
    if (_external_graph != nullptr)
    {
        _title_label.setText (juce::String (u8"全部轨道路由（与单轨 R 编辑器同一套操作）"),
                              juce::dontSendNotification);
    }
    else
    {
        const auto track = _model.GetTrackAnywhere (_track_id);
        // 组（含 Master=组 0）也有自己的图，标题要写组名，
        // 否则 Master 的混音图会显示成"轨道 0 Routing - Unknown"。
        juce::String owner_name;
        if (_model.IsGroup (_track_id))
            owner_name = _model.GetGroupName (_track_id);
        else if (track.isValid())
            owner_name = track.getProperty (kPropTrackName).toString();
        else
            owner_name = "Unknown";

        if (_track_id == 0)
            _title_label.setText (juce::String (u8"Master 混音图（主输出，直接进音频设备）"),
                                  juce::dontSendNotification);
        else if (_model.IsGroup (_track_id))
            _title_label.setText (juce::String (u8"组 ") + owner_name + juce::String (u8" Routing"),
                                  juce::dontSendNotification);
        else
            _title_label.setText (juce::String (u8"轨道 ") + juce::String (_track_id) + " Routing - "
                                  + owner_name,
                                  juce::dontSendNotification);
    }
    _title_label.setJustificationType (juce::Justification::centredLeft);
    // 原来写死浅灰字，浅色预设下压在浅色画布上几乎看不见。
    august::ui::Theme::BindColour (_title_label, juce::Label::textColourId,
                                   august::ui::ThemeSlot::dim_text);
    addAndMakeVisible (_title_label);

    // 那行英文操作提示（Drag nodes / drag a pin ...）已删除 ——
    // 用户反馈"小字影响使用"。要查操作方式点右上角的「书」按钮，直接跳到说明书对应章节。
    addAndMakeVisible (_manual_button);

    _status_label.setText ({}, juce::dontSendNotification);   // 默认不显示小字
    _status_label.setJustificationType (juce::Justification::centredLeft);
    august::ui::Theme::BindLabelTextColour (_status_label, true);
    addAndMakeVisible (_status_label);

    _add_node_button.setButtonText (u8"添加节点");
    _add_node_button.setTooltip (u8"添加节点");
    _add_node_button.onClick = [this]
    {
        // 以画布可见中心为放置位置。
        ShowAddNodeMenu (ScreenToWorld (juce::Point<float> ((float) getWidth() / 2.0f,
                                                            (float) getHeight() / 2.0f)));
    };
    addAndMakeVisible (_add_node_button);

    // （C12）：先把出厂默认图的重叠坐标重排好，再建可视化节点。
    if (_external_graph == nullptr)
        TidyDefaultGraphLayout();
    RefreshNodeLayout();
}

NodeGraphEditorComponent::~NodeGraphEditorComponent()
{
    stopTimer();
}

//==============================================================================
juce::Point<float> NodeGraphEditorComponent::ScreenToWorld (juce::Point<float> screen) const noexcept
{
    return (screen - _pan) / (float) _zoom;
}

juce::Point<float> NodeGraphEditorComponent::WorldToScreen (juce::Point<float> world) const noexcept
{
    return world * (float) _zoom + _pan;
}

juce::Colour NodeGraphEditorComponent::GetNodeColour (MixNodeType type) const noexcept
{
    //==========================================================================
    // （用户："SF2 采样器…而且现在还是无法换色"）。
    // 节点卡原来的颜色完全由类型决定，轨道颜色在节点图里一点体现都没有 ——
    // 用户右键轨道「更改颜色」之后，节点还是那片死色，看起来就是"换不了色"。
    // 现在**乐器类节点跟随轨道颜色**（采样器 / SF2 / 3x Osc / BitInvader / VSTi）：
    // 改轨道颜色 = 节点卡立刻换色；没设过颜色（0）才退回类型色。
    // 其它节点（效果 / MIDI / 路由）保持类型色 —— 它们靠颜色区分功能，不能被
    // 轨道色统一掉。
    //==========================================================================
    const bool is_instrument = (type == MixNodeType::kSf2 || type == MixNodeType::kSampler
                                || type == MixNodeType::kOsc3 || type == MixNodeType::kBitInvader
                                || type == MixNodeType::kPluginInstrument);
    if (is_instrument && _track_id > 0)
    {
        const auto track = _model.GetTrack (_track_id);
        if (track.isValid())
        {
            const auto argb = (juce::uint32) (int) track.getProperty (juce::Identifier ("colour"), 0);
            if (argb != 0)
                return juce::Colour (argb);
        }
    }
    return GetNodeTypeColour (type);
}

void NodeGraphEditorComponent::resized()
{
    _title_label.setBounds (8, 4, getWidth() - 150, 20);
    _status_label.setBounds (8, getHeight() - 24, getWidth() - 16, 18);
    _add_node_button.setBounds (getWidth() - 104, 4, 96, 22);
    _manual_button.setBounds (getWidth() - 134, 3, august::ui::ManualButton::kPreferredSize,
                              august::ui::ManualButton::kPreferredSize);
    if (_marquee_overlay != nullptr)
        _marquee_overlay->setBounds (getLocalBounds());
    RefreshNodeLayout();
}

void NodeGraphEditorComponent::paint (juce::Graphics& g)
{
    g.fillAll (kBackgroundColour());

    // 网格（世界坐标，随缩放/平移）。
    const auto top_left = ScreenToWorld (juce::Point<float> (0.0f, 0.0f));
    const auto bottom_right = ScreenToWorld (juce::Point<float> ((float) getWidth(), (float) getHeight()));
    const float grid_step = (float) kWorldGridSize;

    g.setColour (kGridMinorColour());
    for (float x = std::floor (top_left.x / grid_step) * grid_step; x <= bottom_right.x; x += grid_step)
        g.drawVerticalLine ((int) WorldToScreen ({ x, 0.0f }).x, 0.0f, (float) getHeight());
    for (float y = std::floor (top_left.y / grid_step) * grid_step; y <= bottom_right.y; y += grid_step)
        g.drawHorizontalLine ((int) WorldToScreen ({ 0.0f, y }).y, 0.0f, (float) getWidth());

    // 连线（世界坐标 -> 屏幕）。
    g.setColour (kGridMajorColour());
    g.drawRect (getLocalBounds());

    for (const auto& connection : _graph.GetConnections())
    {
        const auto start = WorldToScreen (GetPinWorldPosition (connection.source));
        const auto end = WorldToScreen (GetPinWorldPosition (connection.dest));
        const bool selected = connection.source == _selected_connection.source
                              && connection.dest == _selected_connection.dest;
        g.setColour (selected ? kSelectedConnectionColour()
                              : (connection.data_type == PinDataType::kMidi
                                     ? kMidiConnectionColour : kConnectionColour()));
        // 三次贝塞尔曲线（水平切线），比直线美观。
        juce::Path path;
        path.startNewSubPath (start);
        const float dx = juce::jmax (32.0f, std::fabs (end.x - start.x) * 0.45f);
        path.cubicTo (start.x + dx, start.y,
                      end.x - dx, end.y,
                      end.x, end.y);
        g.strokePath (path, juce::PathStrokeType (selected ? 3.0f : 2.0f));
    }

    // 跨图路由（轨道 / 组 → 目标组的 GroupAudioIn）。
    // 这些不是模型里的连线（TrackAudioOut 只有输入脚），总览 R 页必须显式画出来，
    // 否则用户看到的就是"轨道直接插到设备输出、Master 链路不在中间"。
    if (_external_routes != nullptr)
    {
        const auto routes = _external_routes();
        const float dash[] = { 9.0f, 6.0f };
        juce::Path route_path;
        for (const auto& route : routes)
        {
            const auto* src_node = _graph.GetNode (route.first);
            const auto* dst_node = _graph.GetNode (route.second);
            if (src_node == nullptr || dst_node == nullptr)
                continue;
            const float y_off = (float) (kHeaderHeight + 10);
            const auto a = WorldToScreen ({ (float) src_node->pos_x + (float) kNodeWidth,
                                            (float) src_node->pos_y + y_off });
            const auto b = WorldToScreen ({ (float) dst_node->pos_x,
                                            (float) dst_node->pos_y + y_off });
            const float dx = juce::jmax (32.0f, std::fabs (b.x - a.x) * 0.45f);
            juce::Path one;
            one.startNewSubPath (a);
            one.cubicTo (a.x + dx, a.y, b.x - dx, b.y, b.x, b.y);
            route_path.addPath (one);
        }
        juce::Path dashed;
        juce::PathStrokeType (2.0f).createDashedStroke (dashed, route_path, dash, 2);
        g.setColour (august::ui::Theme::Current().accent.withAlpha (0.80f));
        g.strokePath (dashed, juce::PathStrokeType (2.0f));
    }

    // 拖拽中的临时虚线（贝塞尔曲线）。
    if (_dragging_pin)
    {
        const auto start = WorldToScreen (GetPinWorldPosition (_drag_start_pin));
        const auto end = WorldToScreen (_drag_current_world);
        const float dash[] = { 8.0f, 6.0f };
        juce::Path source_path;
        source_path.startNewSubPath (start);
        const float dx = juce::jmax (32.0f, std::fabs (end.x - start.x) * 0.45f);
        source_path.cubicTo (start.x + dx, start.y,
                             end.x - dx, end.y,
                             end.x, end.y);
        juce::Path dashed_path;
        juce::PathStrokeType (2.0f).createDashedStroke (dashed_path, source_path, dash, 2);
        g.setColour (kTempWireColour());
        g.strokePath (dashed_path, juce::PathStrokeType (2.0f));
    }

    // 连接失败的红色闪烁（700ms）。
    if (_flash_active && juce::Time::getCurrentTime() < _flash_until)
    {
        const auto start = WorldToScreen (_flash_start);
        const auto end = WorldToScreen (_flash_end);
        const float dash[] = { 6.0f, 4.0f };
        juce::Path source_path;
        source_path.startNewSubPath (start);
        const float dx = juce::jmax (32.0f, std::fabs (end.x - start.x) * 0.45f);
        source_path.cubicTo (start.x + dx, start.y,
                             end.x - dx, end.y,
                             end.x, end.y);
        juce::Path dashed_path;
        juce::PathStrokeType (3.0f).createDashedStroke (dashed_path, source_path, dash, 2);
        g.setColour (kErrorFlashColour());
        g.strokePath (dashed_path, juce::PathStrokeType (3.0f));
    }

    // 广播检查器：选中接收器节点时底部显示标签/源信息。
    PaintBroadcastInspector (g);

    // 拖 .vst3 进来时的落点提示（会在这里建成插件节点）。
    if (_drop_active)
    {
        const auto screen = WorldToScreen (_drop_world);
        const int width = (int) ((float) kNodeWidth * (float) _zoom);
        const int height = (int) ((float) (kHeaderHeight + kPinRowHeight * 3) * (float) _zoom);
        juce::Rectangle<float> outline ((float) screen.x, (float) screen.y,
                                        (float) width, (float) height);
        g.setColour (august::ui::Theme::Current().accent.withAlpha (0.4f));
        august::ui::FillThemeShape (g, outline, august::ui::kCornerPanel);
        g.setColour (august::ui::Theme::Current().accent);
        august::ui::StrokeThemeShape (g, outline, august::ui::kCornerPanel, 2.0f);
        g.setFont (august::ui::UiFontOptions (12.0f));
        g.drawText (juce::String (u8"松手 = 在此新建插件节点"),
                    outline.withHeight (16.0f).translated (0.0f, -18.0f),
                    juce::Justification::centredLeft);
    }
}

//==============================================================================
void NodeGraphEditorComponent::mouseDown (const juce::MouseEvent& event)
{
    grabKeyboardFocus();

    // 中键或空格 + 左键：平移画布。
    if (event.mods.isMiddleButtonDown())
    {
        StartPanning (event);
        return;
    }

    if (! event.mods.isLeftButtonDown())
    {
        // 右键：命中连线则删除；否则弹出"新建节点"菜单。
        if (event.mods.isPopupMenu())
        {
            MixConnection hit;
            if (HitTestConnection (ScreenToWorld (event.position.toFloat()), hit))
            {
                _graph.RemoveConnection (hit.source, hit.dest);
                _selected_connection = MixConnection();
                SyncToEngine();
                SetStatus (juce::String (u8"连线已断开"), false);
                RefreshNodeLayout();
            }
            else
            {
                ShowAddNodeMenu (ScreenToWorld (event.position.toFloat()));
            }
        }
        return;
    }

    // 左键点击背景：命中连线则选中（Delete 删除），否则取消选中。
    MixConnection hit;
    if (HitTestConnection (ScreenToWorld (event.position.toFloat()), hit))
    {
        _selected_connection = hit;
        repaint();
    }
    else
    {
        _selected_connection = MixConnection();

        //==========================================================================
        // （用户 4："流程图 Ctrl+拖动框选，不按 Ctrl 拖动是拖动视图"）：
        // 旧行为是空白处直接框选、平移只能靠中键 —— 与用户要的手感相反。
        // 现在：Ctrl+拖动 = 框选（**异或**：对已选中的节点取反，与音符框选一致）；
        // 不按 Ctrl 拖动 = 平移画布；单击空白仍然只清选择。
        //==========================================================================
        _marquee_xor = event.mods.isCtrlDown();

        if (_marquee_xor)
        {
            // 框选 = 异或语义，所以按下时**不清**现有选择（基准要保留）。
            StartMarquee (ScreenToWorld (event.position.toFloat()));
        }
        else
        {
            if (! event.mods.isCommandDown() && ! event.mods.isShiftDown())
                ClearNodeSelection();
            StartPanning (event);
        }
        repaint();
    }

    // 点击底部广播检查器区域：定位到源节点。
    if (_selected_node_id != kInvalidNodeID && event.position.y > getHeight() - 44)
        LocateBroadcastSource (_selected_node_id);
}

void NodeGraphEditorComponent::mouseDrag (const juce::MouseEvent& event)
{
    // 拖出选择框
    if (_marquee_active)
    {
        const auto p = ScreenToWorld (event.position.toFloat());
        _marquee_world = juce::Rectangle<float>::leftTopRightBottom (
            juce::jmin (_marquee_start_world.x, p.x),
            juce::jmin (_marquee_start_world.y, p.y),
            juce::jmax (_marquee_start_world.x, p.x),
            juce::jmax (_marquee_start_world.y, p.y));

        if (_marquee_overlay != nullptr)
            _marquee_overlay->repaint();
        return;
    }

    UpdatePanning (event);
}

void NodeGraphEditorComponent::mouseUp (const juce::MouseEvent& event)
{
    // 框选结算（小于 4px 当"点了一下空白"，只清选择）。
    if (_marquee_active)
    {
        _marquee_active = false;
        const bool additive = event.mods.isCommandDown() || event.mods.isShiftDown();

        if (_marquee_world.getWidth() >= 4.0f || _marquee_world.getHeight() >= 4.0f)
        {
            if (_marquee_xor)
            {
                // 异或 —— 框内已选中的取消，未选中的加上（与音符框选一致）。
                const auto before = _selected_node_ids;
                SelectNodesInRect (_marquee_world, false);   // 临时得到"框内集合"
                const auto inside = _selected_node_ids;
                _selected_node_ids = before;
                for (const auto id : inside)
                {
                    if (before.count (id) != 0)
                        _selected_node_ids.erase (id);
                    else
                        _selected_node_ids.insert (id);
                }
                _selected_node_id = _selected_node_ids.empty()
                                        ? kInvalidNodeID
                                        : *_selected_node_ids.begin();
                UpdateNodeSelectionVisuals();
            }
            else
            {
                SelectNodesInRect (_marquee_world, additive);
            }
        }
        _marquee_xor = false;

        _marquee_world = juce::Rectangle<float>();
        if (_marquee_overlay != nullptr)
        {
            // 结算后收起覆盖层（否则最后一帧的选框会一直留在屏幕上）。
            // 必须同时重画本组件：覆盖层消失后那块背景要重新画出来。
            _marquee_overlay->setVisible (false);
            _marquee_overlay->repaint();
        }
        repaint();

        SetStatus (juce::String (u8"选中 ") + juce::String ((int) _selected_node_ids.size())
                       + juce::String (u8" 个节点（拖动任一选中节点可整组移动）"),
                   false);
    }

    EndPanning();
}

void NodeGraphEditorComponent::mouseWheelMove (const juce::MouseEvent& event,
                                               const juce::MouseWheelDetails& wheel)
{
    // 以鼠标位置为中心缩放：保持鼠标下的世界坐标不动。
    const double zoom_factor = wheel.deltaY > 0.0f ? 1.15 : (wheel.deltaY < 0.0f ? 1.0 / 1.15 : 1.0);
    if (zoom_factor == 1.0)
        return;

    const auto mouse_screen = event.position.toFloat();
    const auto world_anchor = ScreenToWorld (mouse_screen);
    _zoom = juce::jlimit (kMinZoom, kMaxZoom, _zoom * zoom_factor);
    _pan = mouse_screen - world_anchor * (float) _zoom;
    RefreshNodeLayout();
}

bool NodeGraphEditorComponent::keyPressed (const juce::KeyPress& key)
{
    // 空格 = 播放/停止。
    if (key == juce::KeyPress::spaceKey)
    {
        // 主走带/试听在响时，空格先暂停。
        if (august::ui::TryConsumeSpaceForPlaybackStop())
            return true;
        _engine.SetPlaying (! _engine.IsPlaying());
        SetStatus (_engine.IsPlaying() ? juce::String (u8"正在播放") : juce::String (u8"已停止"), false);
        return true;
    }

    // Escape：取消拖拽中的临时连线。
    if (key == juce::KeyPress::escapeKey && _dragging_pin)
    {
        _dragging_pin = false;
        SetStatus (juce::String (u8"已取消连线"), false);
        repaint();
        return true;
    }

    if ((key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey)
        && _selected_connection.source.node_id != kInvalidNodeID)
    {
        const auto& source = _selected_connection.source;
        const auto& dest = _selected_connection.dest;
        _graph.RemoveConnection (source, dest);
        _selected_connection = MixConnection();
        SyncToEngine();
        SetStatus (juce::String (u8"连线已断开"), false);
        RefreshNodeLayout();
        return true;
    }

    //==========================================================================
    // 复制 / 粘贴 / 删除选中节点
    //==========================================================================
    const bool cmd = key.getModifiers().isCommandDown();
    if (cmd && (key.getKeyCode() == 'C' || key.getKeyCode() == 'c'))
    {
        CopySelectedNodes();
        return true;
    }
    if (cmd && (key.getKeyCode() == 'V' || key.getKeyCode() == 'v'))
    {
        PasteCopiedNodes();
        return true;
    }
    // 剪切（复制 + 删除），与音符的 Ctrl+X 对齐。
    if (cmd && (key.getKeyCode() == 'X' || key.getKeyCode() == 'x'))
    {
        CopySelectedNodes();
        DeleteSelectedNodes();
        SetStatus (juce::String (u8"已剪切节点（Ctrl+V 可粘贴到任意窗口）"), false);
        return true;
    }
    if (cmd && (key.getKeyCode() == 'A' || key.getKeyCode() == 'a'))
    {
        // 全选（方便"整体挪一下"或"存成预设"）。
        _selected_node_ids.clear();
        for (const auto& entry : _graph.GetNodes())
            _selected_node_ids.insert (entry.first);
        _selected_node_id = _selected_node_ids.empty() ? kInvalidNodeID
                                                       : *_selected_node_ids.begin();
        UpdateNodeSelectionVisuals();
        SetStatus (juce::String (u8"已全选 ") + juce::String ((int) _selected_node_ids.size()) + juce::String (u8" 个节点"),
                   false);
        return true;
    }
    if ((key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey)
        && ! _selected_node_ids.empty())
    {
        DeleteSelectedNodes();
        return true;
    }

    return false;
}

//==============================================================================
void NodeGraphEditorComponent::StartPanning (const juce::MouseEvent& event)
{
    _panning = true;
    _pan_start_mouse = event.source.getScreenPosition().toFloat();
    _pan_start_value = _pan;
}

void NodeGraphEditorComponent::UpdatePanning (const juce::MouseEvent& event)
{
    if (! _panning)
        return;
    const auto delta = event.source.getScreenPosition().toFloat() - _pan_start_mouse;
    _pan = _pan_start_value + delta;
    RefreshNodeLayout();
}

void NodeGraphEditorComponent::EndPanning()
{
    _panning = false;
}

//==============================================================================
//==============================================================================
juce::Point<float> NodeGraphEditorComponent::GetPinOffsetWithinNode (const MixPin& pin,
                                                                     int input_row,
                                                                     int output_row) noexcept
{
    // ★ 侧链输入原来画在"节点上方居中"（y = 0），正好被标题栏压住 ——
    // 用户加载带侧链的插件后看不到这条线。现在它就是一个普通输入：占左侧下一行。
    // （顺序由 pins 顺序决定：主输入在前、侧链在后 → row0 / row1）
    if (pin.kind == PinKind::kInput)
        return { 0.0f, (float) (kHeaderHeight + 10 + input_row * kPinRowHeight) };
    return { (float) kNodeWidth, (float) (kHeaderHeight + 10 + output_row * kPinRowHeight) };
}

// （测试用）：按节点 ID 找它的组件（离屏绘制验证用）。
juce::Component* NodeGraphEditorComponent::GetNodeComponentForTest (MixNodeID node_id) const noexcept
{
    for (int i = 0; i < getNumChildComponents(); ++i)
    {
        auto* child = getChildComponent (i);
        if (auto* node_component = dynamic_cast<NodeComponent*> (child))
            if (node_component->GetNodeId() == node_id)
                return node_component;
    }
    return nullptr;
}

// （C12）：出厂默认图（ProjectModel::CreateTrackGraph 里给的坐标）
// 横向只有 80~180px 步长，而节点宽 kNodeWidth=176 —— Midi In / 乐器 /
// Fader / 输出会互相压框。模型那段在别人负责的文件里，不动；这里在编辑器
// 首次打开时，只针对"仍是出厂紧凑坐标"的图重新排一次：220px 横向步长 +
// 上下两行错开，并给末端输出节点补一个可见标题「主输出」。
// 只认默认图的节点类型组合且整体挤在左上角，自定义图一律不碰；重排后坐标
// 已错开，下次打开 gate 自然失效。这里只改已有节点的坐标/标题，不 AddNode、
// 不删节点 —— 默认图里本来的 kTrackAudioOut 原样保留，IsCopyableType 那套
// "选中数 != 可复制数"的逻辑完全不受影响。
void NodeGraphEditorComponent::TidyDefaultGraphLayout()
{
    const auto& nodes = _graph.GetNodes();
    const int count = (int) nodes.size();
    if (count < 3 || count > 4)
        return;

    int min_x = 1000000;
    int max_x = -1000000;
    for (const auto& entry : nodes)
    {
        const auto& node = entry.second;
        // 出厂坐标都落在 x∈[0,420]、y∈[100,220] 的左上角小块里。
        if (node.pos_x < 0 || node.pos_x > 420 || node.pos_y < 100 || node.pos_y > 220)
            return;

        const bool is_default_type =
            node.type == MixNodeType::kMidiIn || node.type == MixNodeType::kAudioIn
            || node.type == MixNodeType::kGroupAudioIn
            || node.type == MixNodeType::kPluginInstrument || node.type == MixNodeType::kFader
            || node.type == MixNodeType::kTrackAudioOut || node.type == MixNodeType::kGroupAudioOut;
        if (! is_default_type)
            return;

        min_x = juce::jmin (min_x, node.pos_x);
        max_x = juce::jmax (max_x, node.pos_x);
    }

    // 已经按 >= kNodeWidth 的步长错开的图不算默认图（别动用户的自定义布局）。
    if (max_x - min_x >= kNodeWidth * (count - 1))
        return;

    // 按当前 x 排序 = 出厂的信号流顺序（输入 -> 乐器 -> 推子 -> 输出）。
    std::vector<MixNodeID> ordered;
    for (const auto& entry : nodes)
        ordered.push_back (entry.first);
    std::sort (ordered.begin(), ordered.end(), [&nodes] (MixNodeID a, MixNodeID b)
    {
        return nodes.at (a).pos_x < nodes.at (b).pos_x;
    });

    for (int i = 0; i < (int) ordered.size(); ++i)
    {
        _graph.SetNodePosition (ordered[(size_t) i], 60 + i * 220, 140 + (i % 2) * 150);

        const auto* node = _graph.GetNode (ordered[(size_t) i]);
        if (node != nullptr
            && (node->type == MixNodeType::kTrackAudioOut
                || node->type == MixNodeType::kGroupAudioOut))
            _graph.SetNodeTitle (ordered[(size_t) i], juce::String (u8"主输出"));
    }
}

//==============================================================================
// 一键按连线整理节点（ c 引入，**重写**）。
// 算法细节全部搬进 `UI/NodeGraphLayout.h`（纯函数，探针可直接断言）：
// 分层最长路径 + 同列重心排序（左右各扫两遍）+ 每列垂直居中 + 孤立节点不再
// 跑出画布。这里只负责"取当前高度 → 算 → 写回模型"。
//==============================================================================
void NodeGraphEditorComponent::ArrangeNodes()
{
    const auto& nodes = _graph.GetNodes();
    if (nodes.empty())
        return;

    const float zoom = juce::jmax (0.25f, (float) _zoom);

    std::vector<august::NodeLayoutItem> items;
    items.reserve (nodes.size());
    for (const auto& entry : nodes)
    {
        august::NodeLayoutItem item;
        item.id = (int) entry.first;
        item.height = 120;
        if (auto* comp = dynamic_cast<NodeComponent*> (GetNodeComponentForTest (entry.first)))
            item.height = juce::jmax (60, (int) ((float) comp->getHeight() / zoom));
        items.push_back (item);
    }

    std::vector<august::NodeLayoutEdge> edges;
    for (const auto& conn : _graph.GetConnections())
    {
        august::NodeLayoutEdge edge;
        edge.source = (int) conn.source.node_id;
        edge.dest = (int) conn.dest.node_id;
        edges.push_back (edge);
    }

    august::NodeLayoutOptions options;
    options.column_step = kNodeWidth + 64;
    options.row_gap = 28;
    options.origin_x = 40;
    options.origin_y = 40;

    for (const auto& placement : august::ComputeNodeLayout (items, edges, options))
        _graph.SetNodePosition ((MixNodeID) placement.id, placement.x, placement.y);

    RefreshNodeLayout();
}

void NodeGraphEditorComponent::RefreshNodeLayout()
{
    // 同步节点子组件与模型节点列表。
    std::set<MixNodeID> model_node_ids;
    for (const auto& entry : _graph.GetNodes())
        model_node_ids.insert (entry.first);

    for (int i = getNumChildComponents() - 1; i >= 0; --i)
    {
        auto* child = getChildComponent (i);
        if (child == &_title_label || child == &_hint_label || child == &_status_label
            || child == &_add_node_button)
            continue;

        auto* node_component = dynamic_cast<NodeComponent*> (child);
        if (node_component == nullptr)
            continue;

        if (model_node_ids.find (node_component->GetNodeId()) == model_node_ids.end())
            removeChildComponent (node_component);
    }

    for (const auto& entry : _graph.GetNodes())
    {
        NodeComponent* node_component = nullptr;
        for (int i = getNumChildComponents() - 1; i >= 0; --i)
        {
            auto* child = getChildComponent (i);
            auto* candidate = dynamic_cast<NodeComponent*> (child);
            if (candidate != nullptr && candidate->GetNodeId() == entry.first)
            {
                node_component = candidate;
                break;
            }
        }

        if (node_component == nullptr)
        {
            node_component = new NodeComponent (*this, entry.first);
            addAndMakeVisible (node_component);
        }
        // 选中态来自多选集合（以前是"只有正在拖的那个"会高亮）。
        node_component->SetSelected (IsNodeSelected (entry.first));
        node_component->UpdatePins();
        node_component->setBounds (juce::Rectangle<int> (
            (int) WorldToScreen (juce::Point<float> ((float) entry.second.pos_x,
                                                     (float) entry.second.pos_y)).x,
            (int) WorldToScreen (juce::Point<float> ((float) entry.second.pos_x,
                                                     (float) entry.second.pos_y)).y,
            node_component->getWidth(),
            node_component->getHeight()));
    }

    ComputePinLayouts();
    repaint();
}

void NodeGraphEditorComponent::ComputePinLayouts()
{
    _pin_layouts.clear();

    for (const auto& entry : _graph.GetNodes())
    {
        const auto& node = entry.second;
        int input_row = 0;
        int output_row = 0;

        for (const auto& pin : node.pins)
        {
            const auto offset = GetPinOffsetWithinNode (pin, input_row, output_row);
            _pin_layouts.push_back ({ pin.id,
                                      { (float) node.pos_x + offset.x, (float) node.pos_y + offset.y } });

            if (pin.kind == PinKind::kInput && pin.visual_type != PinVisualType::kSidechainAudio)
                ++input_row;
            else if (pin.kind == PinKind::kOutput)
                ++output_row;
        }
    }
}

juce::Point<float> NodeGraphEditorComponent::GetPinWorldPosition (const MixPinID& pin_id) const
{
    for (const auto& layout : _pin_layouts)
    {
        if (layout.id == pin_id)
            return layout.world_pos;
    }
    return {};
}

const MixPin* NodeGraphEditorComponent::HitTestPin (juce::Point<float> world_pos) const
{
    const float hit_radius = 8.0f / (float) _zoom;
    const MixPin* best = nullptr;
    float best_distance = hit_radius;

    for (const auto& layout : _pin_layouts)
    {
        const float distance = layout.world_pos.getDistanceFrom (world_pos);
        if (distance <= best_distance)
        {
            best_distance = distance;
            best = _graph.GetPin (layout.id);
        }
    }
    return best;
}

bool NodeGraphEditorComponent::HitTestConnection (juce::Point<float> world_pos,
                                                  MixConnection& out_connection) const
{
    const auto mouse_screen = WorldToScreen (world_pos);
    // （用户要求"线的碰撞箱大一点"）：12 -> 22 屏幕像素。
    // 线本身只有 1.5~3px 粗，12px 的命中半径实际上要点得很准；
    // 22px 大约等于一个引脚半径 + 8，视觉上"顺着线点过去"就能中。
    constexpr float kHitDistance = 22.0f;

    // 同时改成**取最近的一条**而不是"第一条落在范围内的"：
    // 多条线交叉/并行时，旧实现会命中遍历顺序靠前的那条（与鼠标实际指向无关），
    // 表现为"点这条却选中了那条"。
    float best_distance = kHitDistance;
    bool found = false;
    for (const auto& connection : _graph.GetConnections())
    {
        const auto start = WorldToScreen (GetPinWorldPosition (connection.source));
        const auto end = WorldToScreen (GetPinWorldPosition (connection.dest));
        juce::Point<float> nearest_point;
        const float distance = juce::Line<float> (start, end)
                                   .getDistanceFromPoint (mouse_screen, nearest_point);
        if (distance <= best_distance)
        {
            best_distance = distance;
            out_connection = connection;
            found = true;
        }
    }
    return found;
}

//==============================================================================
void NodeGraphEditorComponent::StartPinDrag (const MixPinID& pin_id, juce::Point<float> world_pos)
{
    _dragging_pin = true;
    _drag_start_pin = pin_id;
    _drag_current_world = world_pos;
    _selected_connection = MixConnection();
    repaint();
}

void NodeGraphEditorComponent::UpdatePinDrag (juce::Point<float> world_pos)
{
    if (! _dragging_pin)
        return;
    _drag_current_world = world_pos;
    repaint();
}

void NodeGraphEditorComponent::EndPinDrag (juce::Point<float> world_pos)
{
    if (! _dragging_pin)
        return;
    _dragging_pin = false;
    repaint();

    const MixPin* target = HitTestPin (world_pos);
    if (target == nullptr || target->id == _drag_start_pin)
        return;

    const MixPin* start_pin = _graph.GetPin (_drag_start_pin);
    if (start_pin == nullptr)
        return;

    // 源必须是输出引脚；从输入引脚拖出时自动交换方向。
    MixPinID source;
    MixPinID dest;
    if (start_pin->kind == PinKind::kOutput)
    {
        source = _drag_start_pin;
        dest = target->id;
    }
    else
    {
        source = target->id;
        dest = _drag_start_pin;
    }

    const auto error = _graph.AddConnection (source, dest);
    if (error.IsError())
    {
        TriggerErrorFlash (GetPinWorldPosition (_drag_start_pin), world_pos);
        SetStatus (error.message, true);
    }
    else
    {
        SyncToEngine();
        SetStatus (juce::String (u8"已连接"), false);
        RefreshNodeLayout();
    }
}

void NodeGraphEditorComponent::SetStatus (const juce::String& message, bool is_error)
{
    // 状态栏只保留错误；"Connected / Node added" 这类成功小字全部不显示。
    _status_label.setText (is_error ? message : juce::String(), juce::dontSendNotification);
    august::ui::Theme::BindColour (_status_label, juce::Label::textColourId, august::ui::ThemeSlot::danger);
}

void NodeGraphEditorComponent::TriggerErrorFlash (const juce::Point<float>& start_world,
                                                  const juce::Point<float>& end_world)
{
    _flash_active = true;
    _flash_start = start_world;
    _flash_end = end_world;
    _flash_until = juce::Time::getCurrentTime() + juce::RelativeTime::milliseconds (700);
    // 闪烁结束自动停止绘制（paint 内比较时间）。
    repaint();
}

void NodeGraphEditorComponent::SyncToEngine()
{
    // 合并图不属于任何单条轨道 —— 交给宿主按 node_id 反查 owner 回写。
    if (_external_graph != nullptr)
    {
        if (_on_external_edit != nullptr)
            _on_external_edit();
        return;
    }

    const auto error = _engine.SyncTrackToMixGraph (_track_id);
    if (error.IsError())
        SetStatus (error.message, true);
}

//==============================================================================
// （用户："自带 sampler 的节点要能在节点上选择采样文件"）：
// "选采样"原来在两处菜单回调里各写了一遍。现在收敛成一个入口 ——
// 右键菜单、节点卡上的「选采样…」按钮都调它。
// launchAsync 生命周期由 _pending_choosers 保证（与 ChoosePluginForNode 同一模式）；
// 路径存进模型节点 plugin（format "sampler"），序列化走通用 plugin 字段。
//==============================================================================
void NodeGraphEditorComponent::ChooseSampleFileForNode (MixNodeID sampler_id)
{
    auto chooser = std::make_unique<juce::FileChooser> (
        juce::String (u8"选择采样文件 (WAV/AIFF/FLAC/MP3)"),
        juce::File::getSpecialLocation (juce::File::userHomeDirectory),
        "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg");
    auto* chooser_ptr = chooser.get();
    _pending_choosers.push_back (std::move (chooser));
    chooser_ptr->launchAsync (juce::FileBrowserComponent::openMode
                                  | juce::FileBrowserComponent::canSelectFiles,
                              [this, sampler_id] (const juce::FileChooser& fc)
                              {
                                  const auto file = fc.getResult();
                                  if (file.existsAsFile())
                                  {
                                      MixNodePluginInfo info;
                                      info.name = file.getFileName();
                                      info.format = "sampler";
                                      info.identifier = file.getFullPathName();
                                      info.valid = true;
                                      _graph.SetNodePlugin (sampler_id, info);
                                      const juce::String error =
                                          _engine.GetMixEngine().LoadSamplerSample (
                                              sampler_id, file.getFullPathName());
                                      if (error.isNotEmpty())
                                      {
                                          // 解码失败：节点保留、按缺失警示显示。
                                          _graph.SetNodePluginValid (sampler_id, false);
                                          SetStatus (error, true);
                                      }
                                      else
                                      {
                                          SetStatus (juce::String (u8"采样已载入"), false);
                                      }
                                      RefreshNodeLayout();
                                  }
                                  august::ClearChoosersLater (this, _pending_choosers);
                              });
}

//==============================================================================
// （用户："现在根本没有 SF2，为什么使用说明在写"）：
// 把 SF2 播放器（Sf2Bank + kSf2 节点）做完了，但**菜单里没有创建入口**
// —— 只有导入转换和 MCP 能建出来，普通用户右键翻遍菜单也找不到，
// 所以"根本没有 SF2"是实话。这里补上：选 .sf2 → 选预置 → 写节点标识并载入。
// 两步异步（文件选择器 → 预置菜单），生命周期与采样器同一个模式：
// FileChooser 由 _pending_choosers 托管，回调里先 ClearChoosersLater 再继续。
//==============================================================================
void NodeGraphEditorComponent::OpenSf2BrowserForNode (MixNodeID node_id,
                                                       const juce::String& library_path)
{
    juce::String path = library_path;
    if (path.isEmpty())
    {
        const auto* node = _graph.GetNode (node_id);
        if (node != nullptr && node->plugin.identifier.isNotEmpty())
        {
            juce::String parsed;
            int bank = 0, program = 0;
            august::ParseSf2NodeIdentifier (node->plugin.identifier, parsed, bank, program);
            path = parsed;
        }
    }
    // 预置变更后刷新节点卡的标题与波形缩略图（节点模型改完要重画）。
    juce::Component::SafePointer<NodeGraphEditorComponent> safe_self (this);
    std::unique_ptr<juce::DocumentWindow> window (new Sf2PresetBrowserWindow (
        _graph, _engine, _track_id, node_id, path, [] {},
        [safe_self] ()
        {
            if (auto* self = safe_self.getComponent())
            {
                self->RefreshNodeLayout();
                self->repaint();
            }
        }));
    window->centreWithSize (window->getWidth(), window->getHeight());
    if (OnDockOwnedWindow)
        OnDockOwnedWindow ("sf2", juce::String (u8"SF2 预置浏览器"), std::move (window), "left", false);
}

void NodeGraphEditorComponent::ChooseSf2FileForNode (MixNodeID node_id)
{
    auto chooser = std::make_unique<juce::FileChooser> (
        juce::String (u8"选择 SoundFont 2 音色库"),
        juce::File::getSpecialLocation (juce::File::userHomeDirectory),
        "*.sf2");
    auto* chooser_ptr = chooser.get();
    _pending_choosers.push_back (std::move (chooser));
    chooser_ptr->launchAsync (juce::FileBrowserComponent::openMode
                                  | juce::FileBrowserComponent::canSelectFiles,
                              [this, node_id] (const juce::FileChooser& fc)
                              {
                                  const auto file = fc.getResult();
                                  august::ClearChoosersLater (this, _pending_choosers);
                                  if (! file.existsAsFile())
                                      return;

                                  // 只读 pdta 头（毫秒级，不碰 1.8GB 的 sdta）。
                                  auto bank = std::make_shared<august::Sf2Bank>();
                                  juce::String error;
                                  if (! bank->Load (file, error))
                                  {
                                      SetStatus (juce::String (u8"无法读取 SF2：") + error, true);
                                      return;
                                  }

                                  const auto& presets = bank->GetPresets();
                                  if (presets.empty())
                                  {
                                      SetStatus (juce::String (u8"这个音色库里没有预置"), true);
                                      return;
                                  }

                                  auto apply = [this, node_id, file] (int bank_index, int program,
                                                                      const juce::String& preset_name)
                                  {
                                      august::MixNodePluginInfo info;
                                      info.name = preset_name.isNotEmpty()
                                                      ? preset_name
                                                      : (juce::String (u8"SF2 ") + juce::String (program));
                                      info.format = "sf2";
                                      info.identifier = august::MakeSf2NodeIdentifier (
                                          file.getFullPathName(), bank_index, program);
                                      info.valid = true;
                                      _graph.SetNodePlugin (node_id, info);

                                      const auto load_error = _engine.GetMixEngine().LoadSf2Preset (
                                          node_id, file.getFullPathName(), bank_index, program);
                                      if (load_error.isNotEmpty())
                                      {
                                          _graph.SetNodePluginValid (node_id, false);
                                          SetStatus (load_error, true);
                                      }
                                      else
                                      {
                                          SetStatus (juce::String (u8"SF2 已载入：") + info.name, false);
                                      }
                                      RefreshNodeLayout();
                                  };

                                  if (presets.size() == 1)
                                  {
                                      apply (presets[0].bank, presets[0].program, presets[0].name);
                                      return;
                                  }

                                  // 多预置：按 "bank/program  名字" 列出来（最多 400 条，
                                  // 1.8GB 的库有 132 个预置，够用且不会把菜单撑爆）。
                                  auto menu = std::make_shared<juce::PopupMenu>();
                                  auto entries = std::make_shared<std::vector<august::Sf2PresetInfo>>();
                                  const int limit = juce::jmin (400, (int) presets.size());
                                  for (int i = 0; i < limit; ++i)
                                  {
                                      const auto& p = presets[(size_t) i];
                                      menu->addItem (i + 1,
                                                     juce::String (p.bank) + "/"
                                                         + juce::String (p.program) + "   " + p.name);
                                      entries->push_back (p);
                                  }

                                  auto* menu_ptr = menu.get();
                                  menu_ptr->showMenuAsync (
                                      juce::PopupMenu::Options().withTargetComponent (this),
                                      [this, entries, apply] (int result)
                                      {
                                          if (result <= 0
                                              || result > (int) entries->size())
                                              return;
                                          const auto& p = (*entries)[(size_t) (result - 1)];
                                          apply (p.bank, p.program, p.name);
                                      });
                              });
}

//==============================================================================
// 打开内置乐器的图形界面。
// · 波形峰值由引擎提供（采样器 / SF2 各一份）；3x Osc 不读采样，界面自己画。
// · 参数改动走与节点卡旋钮**同一条**路径（ApplyNodeParamValue + 无锁 SetNodeParamFast
// + NotifyParamEdited），所以自动化录制、撤销、推子镜像全都一致。
//==============================================================================
void NodeGraphEditorComponent::OpenInstrumentWindow (MixNodeID node_id)
{
    const auto* node = _graph.GetNode (node_id);
    if (node == nullptr)
        return;

    // 标签页单例由主窗口负责替换；这里不再自己关旧窗。
    const auto type = node->type;

    auto peaks = [this, node_id, type] (float* out, int bins) -> int
    {
        if (type == MixNodeType::kSampler)
            return _engine.GetMixEngine().GetSamplerWaveformPeaks (node_id, out, bins);
        if (type == MixNodeType::kSf2)
            return _engine.GetMixEngine().GetSf2WaveformPeaks (node_id, out, bins);
        return 0;
    };

    auto on_param = [this, node_id] (int index, double value)
    {
        ApplyNodeParamValue (node_id, index, value);
        _engine.GetMixEngine().SetNodeParamFast (node_id, index, value);
        NotifyParamEdited (node_id, index);
    };

    std::function<void()> pick_sample;
    if (type == MixNodeType::kSampler)
        pick_sample = [this, node_id] { ChooseSampleFileForNode (node_id); };
    std::function<void()> pick_preset;
    if (type == MixNodeType::kSf2)
        pick_preset = [this, node_id] { OpenSf2BrowserForNode (node_id); };

    // BitInvader 画波形 —— 模型 + DSP 一起写，且整段拖动合成一个撤销事务。
    auto on_wave = [this, node_id] (const std::vector<float>& table)
    {
        _model.BeginUndoTransactionIfIdle (juce::String (u8"绘制 BitInvader 波表"));
        _graph.SetNodeWavetable (node_id, table);
        _engine.GetMixEngine().SetBitInvaderWave (node_id, table);
        // 合并图（总览）里改的是临时合并图，必须显式回写源图。
        if (_external_graph != nullptr && _on_external_edit != nullptr)
            _on_external_edit();
        _model.MarkDirtyAfterExternalEdit();
        if (auto* nc = GetNodeComponentForTest (node_id))
            nc->repaint();
    };

    //==========================================================================
    // （用户："让 BitInvader 支持自己导入单周期波表"）。
    // 规则：读第一条声道，**整个文件视为一个周期**（单周期波表就是这么用的），
    // 元素数上限 65536（防止误选一个 10 分钟的文件把内存撑爆），峰值归一化到
    // 1.0（否则一个 -20 dB 的素材导入后听起来像坏了），再交给 on_wave ——
    // 它负责写模型 + 推 DSP + 开撤销事务，与"用鼠标画"走完全同一条路。
    // 落盘由 SetNodeWavetable 写 `wavetable` 属性，加载工程时自动恢复。
    //==========================================================================
    std::function<void()> import_wave;
    if (type == MixNodeType::kBitInvader)
        import_wave = [this, on_wave]
        {
            auto chooser = std::make_unique<juce::FileChooser> (
                juce::String (u8"选择单周期波表（WAV / AIFF）"),
                juce::File::getSpecialLocation (juce::File::userMusicDirectory),
                "*.wav;*.aif;*.aiff");
            auto* chooser_ptr = chooser.get();
            _pending_choosers.push_back (std::move (chooser));

            chooser_ptr->launchAsync (
                juce::FileBrowserComponent::openMode
                    | juce::FileBrowserComponent::canSelectFiles,
                [this, on_wave] (const juce::FileChooser& fc)
                {
                    const auto file = fc.getResult();
                    august::ClearChoosersLater (this, _pending_choosers);
                    if (! file.existsAsFile())
                        return;

                    juce::AudioFormatManager formats;
                    formats.registerBasicFormats();
                    std::unique_ptr<juce::AudioFormatReader> reader (
                        formats.createReaderFor (file));
                    if (reader == nullptr || reader->lengthInSamples < 2)
                    {
                        SetStatus (juce::String (u8"打不开这个文件（需要一个单周期音频）"), true);
                        return;
                    }

                    const int n = (int) juce::jlimit ((juce::int64) 2, (juce::int64) 65536,
                                                      reader->lengthInSamples);
                    juce::AudioBuffer<float> buffer (1, n);
                    reader->read (&buffer, 0, n, 0, true, false);

                    const float* src = buffer.getReadPointer (0);
                    float peak = 0.0f;
                    for (int i = 0; i < n; ++i)
                        peak = juce::jmax (peak, std::fabs (src[i]));
                    if (peak < 1.0e-5f)
                    {
                        SetStatus (juce::String (u8"这个文件是静音（峰值几乎为 0）"), true);
                        return;
                    }

                    std::vector<float> table ((size_t) n, 0.0f);
                    const float scale = 1.0f / peak;
                    for (int i = 0; i < n; ++i)
                        table[(size_t) i] = juce::jlimit (-1.0f, 1.0f, src[i] * scale);

                    on_wave (table);
                    SetStatus (juce::String (u8"波表已导入：") + file.getFileName()
                                   + juce::String (u8"（") + juce::String (n)
                                   + juce::String (u8" 点 → 规整为 ")
                                   + juce::String (august::kBitInvaderTableSize) + juce::String (u8" 点）"),
                               false);
                });
        };

    juce::Component::SafePointer<NodeGraphEditorComponent> safe_this (this);
    auto window = std::make_unique<InstrumentWindow> (
        _graph, node_id, on_param, peaks, pick_sample,
        pick_preset,
        [safe_this]
        {
            // 关闭：异步回收（不能在窗口自己的 closeButtonPressed 栈里 delete 自己）。
            juce::MessageManager::callAsync ([safe_this]
            {
                if (auto* self = safe_this.getComponent())
                    self->_instrument_window.reset();
            });
        },
        on_wave, import_wave);

    if (OnDockOwnedWindow)
    {
        window->centreWithSize (window->getWidth(), window->getHeight());
        OnDockOwnedWindow ("instrument", juce::String (u8"内置乐器"), std::move (window), "bottom", false);
        return;
    }
    _instrument_window = std::move (window);
    _instrument_window->centreWithSize (_instrument_window->getWidth(),
                                        _instrument_window->getHeight());
    august::ui::ShowWindowFaded (*_instrument_window);
}

//==============================================================================
MixNodeID NodeGraphEditorComponent::CreateDefaultSf2Node (juce::Point<float> world_pos)
{
    const MixNodeID sf2_id = _graph.AddNode (MixNodeType::kSf2);
    _graph.SetNodePosition (sf2_id, juce::jmax (0, (int) world_pos.x),
                            juce::jmax (0, (int) world_pos.y));
    const juce::String builtin_path = august::BuiltinSf2PathForIndex (0);
    august::MixNodePluginInfo info;
    info.name = august::BuiltinSf2PresetName (0);
    info.format = "sf2";
    info.identifier = august::MakeSf2NodeIdentifier (builtin_path, 0, 0);
    info.valid = true;
    _graph.SetNodePlugin (sf2_id, info);
    _graph.InsertNodeIntoDefaultChain (sf2_id);
    SyncToEngine();
    const auto load_error = _engine.GetMixEngine().LoadSf2Preset (sf2_id, builtin_path, 0, 0);
    RefreshNodeLayout();
    SetStatus (load_error.isNotEmpty()
                   ? load_error
                   : juce::String (u8"已新建 SF2 采样器（默认内置音色）：") + info.name,
               load_error.isNotEmpty());
    OpenInstrumentWindow (sf2_id);
    return sf2_id;
}

void NodeGraphEditorComponent::DebugAddDefaultSf2Node (juce::Point<float> world_pos)
{
    CreateDefaultSf2Node (world_pos);
}

void NodeGraphEditorComponent::DebugOpenSf2Browser (MixNodeID node_id)
{
    OpenSf2BrowserForNode (node_id);
}

void NodeGraphEditorComponent::ShowAddNodeMenu (juce::Point<float> world_pos)
{
    //==========================================================================
    // （用户给了完整分组结构）：
    // 乐器 / 效果器 / 信号处理 / MIDI 处理 / 路由 / 调试与工具（重分类），
    // 最后是分割线 + 节点预设 + 系统。
    // ★ 同一节点出现在两处是允许的（同一个 id = 同一个动作）。
    // （用户："hold 暂存放到路由里 / 移调改名为 MIDI 移调 /
    // 现在树形结构卡，你需要保持树形结构解决卡的问题"）：
    // ① hold（501/502）从「内置效果」与「分析监测」两处同时撤掉，只在
    // 「路由」出现一次 —— 暂存释放本质是延迟/挂起，属于路由语义。
    // ② 1101 文案 → MIDI 移调（它处理的是 MIDI 事件流的半音偏移，不是音频变调）。
    // ③ **保留树形结构**，卡顿的真正原因不在层级本身：
    // 整个工程只有这里用裸 `juce::PopupMenu::Options()`，其余十几处菜单都带
    // `withTargetComponent`。按 JUCE 8 `MenuWindow` 的构造逻辑，顶层菜单缺少
    // target component 时 `scaleFactor` 恒取 1.0（不走
    // `getApproximateScaleFactorForComponent`），高 DPI 下菜单会被系统 DPI
    // 虚拟化拉伸 → 每次悬停开子菜单都要重算布局/重建窗口，表现为"树形结构卡"。
    // 修法见下方 `showMenuAsync`：补 `withTargetComponent(this)`。
    // ④ 「调试与工具」原来套了两层（工具 → 分析监测 → 节点），三级悬停明显比
    // 两级慢，摊平成一层：meter / probe / 编组管理器 / 宏 直接列出。
    //==========================================================================
    juce::PopupMenu menu;

    //---- 插件（按真实接口适配任意类型，不再预分乐器/效果器）----
    menu.addSectionHeader (juce::String (u8"插件"));
    menu.addItem (701, juce::String (u8"加载插件…"));
#if AUGUST_VST2_ENABLED
    menu.addItem (703, juce::String (u8"加载 VST2 插件…"));
#endif

    //---- 乐器 ----------------------------------------------------------------
    {
        juce::PopupMenu builtin;
        builtin.addItem (1304, juce::String (u8"采样器…"));
        builtin.addItem (1305, juce::String (u8"三路振荡器"));
        // Bit Invader（手绘波表合成器）。
        builtin.addItem (1307, juce::String (u8"波表合成器（手绘波形）"));
        // （用户："去掉新建节点里单独的那个 SF2（方波/正弦/三角/锯齿），
        // 而是让新建的 SF2 默认使用这个"）：
        // 不再把 4 个内置波形各列一项；只保留一个「SF2 采样器…」入口，
        // 新建时默认就带内置正弦音色（立刻有声），预置浏览器里仍可换成
        // 三角 / 锯齿 / 方波或载入外部 .sf2。
        builtin.addItem (1306, juce::String (u8"SF2 采样器…"));

        menu.addSectionHeader (juce::String (u8"乐器"));
        menu.addSubMenu (juce::String (u8"内置乐器"), builtin);
    }

    //---- 效果器 --------------------------------------------------------------
    {
        juce::PopupMenu builtin;
        // （用户："把fader移到信号处理而不是…"）：fader 归到「信号处理」，
        // 不再放在「效果器 → 内置效果」里。
        builtin.addItem (1301, juce::String (u8"均衡器（三段 EQ）"));
        builtin.addItem (1302, juce::String (u8"压缩器"));
        builtin.addItem (1303, juce::String (u8"混响"));
        // （用户："做内置limiter"）：内置限幅器。
        builtin.addItem (1308, juce::String (u8"限幅器"));
        // hold 暂存释放已挪到「路由」（分组名简称「路由」）。

        menu.addSectionHeader (juce::String (u8"效果器"));
        menu.addSubMenu (juce::String (u8"内置效果"), builtin);
    }

    menu.addSeparator();

    //---- 信号处理（用户要的三分法）------------------------------
    // 用户原话："把这里的重新分类为「信号处理」（包含 pitch，音量，声像等等），
    // 「MIDI 处理」（包含归一化移调等等），「路由」"。
    // 所以「电平与声像」+「MIDI 与音高」里属于音频域的 pitch 合并成「信号处理」，
    // MIDI 事件域的四件留「MIDI 处理」，「路由与声道」改名为「路由」。
    menu.addSectionHeader (juce::String (u8"信号处理"));
    menu.addItem (401, juce::String (u8"线性音量"));
    menu.addItem (402, juce::String (u8"分贝音量"));
    menu.addItem (404, juce::String (u8"声像"));
    menu.addItem (403, juce::String (u8"平衡"));
    // pitch 是音频域变调（改音高不改时值）→ 归信号处理，且排在最前（用户按
    // "改音高"的思路找它）。
    menu.addItem (801, juce::String (u8"音高（变调）"));
    // fader 从「效果器」挪到「信号处理」。
    menu.addItem (405, juce::String (u8"推子（音量 / 声像 / 音高）"));

    //---- MIDI 处理 -----------------------------------------------------------
    menu.addSectionHeader (juce::String (u8"MIDI 处理"));
    menu.addItem (1101, juce::String (u8"MIDI 移调"));
    menu.addItem (1102, juce::String (u8"MIDI 归一化"));
    menu.addItem (1103, juce::String (u8"MIDI 发送"));
    menu.addItem (1104, juce::String (u8"MIDI 接收"));

    //---- 路由 ----------------------------------------------------------------
    {
        juce::PopupMenu io;
        io.addItem (101, juce::String (u8"音频输入（设备 / 片段）"));
        io.addItem (103, juce::String (u8"MIDI 输入（设备）"));
        io.addItem (802, juce::String (u8"音频入口"));
        io.addItem (803, juce::String (u8"音频出口"));
        io.addItem (102, juce::String (u8"轨道输出"));

        juce::PopupMenu sidechain;
        sidechain.addItem (201, juce::String (u8"侧链发送"));
        sidechain.addItem (202, juce::String (u8"侧链接收"));

        juce::PopupMenu matrix;
        matrix.addItem (301, juce::String (u8"声道合并"));
        matrix.addItem (302, juce::String (u8"声道拆分"));
        matrix.addItem (303, juce::String (u8"分频"));
        matrix.addItem (304, juce::String (u8"交换左右"));
        matrix.addItem (305, juce::String (u8"合并单声道"));
        matrix.addItem (306, juce::String (u8"极性反转"));

        menu.addSectionHeader (juce::String (u8"路由"));
        menu.addSubMenu (juce::String (u8"音频与侧链"), io);
        menu.addSubMenu (juce::String (u8"侧链（发送 / 接收）"), sidechain);
        menu.addSubMenu (juce::String (u8"声道矩阵"), matrix);
        // （用户："hold 暂存放到路由里"）：暂存释放 = 把信号压住一段
        // 时间再放行，属于时间/路由语义，不属于音色处理，所以放在路由分组里，
        // 顶层直接列出（不再藏进二级菜单，免得又被问"hold 在哪"）。
        menu.addItem (501, juce::String (u8"暂存（毫秒）"));
        menu.addItem (502, juce::String (u8"暂存（拍）"));
    }

    //---- 调试与工具（摊平成一层，原来是"工具 → 分析监测 → 节点"三层）--
    {
        menu.addSectionHeader (juce::String (u8"工具"));
        menu.addItem (601, juce::String (u8"电平表"));
        menu.addItem (602, juce::String (u8"探针"));
        menu.addSeparator();
        menu.addItem (9101, juce::String (u8"编组管理器…"));
        menu.addItem (9102, juce::String (u8"宏…"));
    }

    // （用户："把总览放到那个分割线上面"）：总览是"看全局"的入口，
    // 单独一条放在最后一条分割线之上，不和节点创建混在一起。
    menu.addItem (9103, juce::String (u8"总览…"));

    menu.addSeparator();

    //---- 节点预设 / 系统 -----------------------------------------------------
    {
        juce::PopupMenu preset;
        preset.addItem (901, juce::String (u8"插入节点预设…"));
        preset.addItem (902, juce::String (u8"把选中节点存为预设…"));

        juce::PopupMenu system;
        system.addItem (903, juce::String (u8"整理节点（按连线自动排版）"));
        system.addItem (904, juce::String (u8"重新计算插件延迟（")
                        + _engine.GetMixEngine().GetLatencySummary() + "）");

        menu.addSubMenu (juce::String (u8"节点预设"), preset);
        menu.addSubMenu (juce::String (u8"系统"), system);
    }

    // （批次 4）：为采样器节点选采样文件。launchAsync 的生命周期由
    // _pending_choosers 保证（与 ChoosePluginForNode 同一模式）。
    // 路径存进模型节点 plugin（format "sampler"，identifier = 绝对路径）：
    // 工程序列化走通用 plugin 字段，无需新增字段。

    // （"树形结构卡"）：**必须**给 target component。
    // JUCE 8 `MenuWindow` 构造里：`parentWindow == nullptr` 时只有拿到
    // `Options::getTargetComponent()` 才会 `getApproximateScaleFactorForComponent()`
    // 算缩放；裸 `Options()` 的 scaleFactor 恒 1.0，高 DPI 下顶层菜单按 1.0 排版、
    // 随后被系统 DPI 虚拟化拉伸，每次悬停开子菜单都要重排 → 视觉上就是"卡"。
    // 本工程其余十几处菜单（钢琴卷帘 / 轨道头 / 顶栏 …）全都带 target，只有这里漏了。
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [this, world_pos] (int result)
                        {
                            switch (result)
                            {
                                case 101: AddBasicNode (MixNodeType::kAudioIn, world_pos); break;
                                case 102: AddBasicNode (MixNodeType::kTrackAudioOut, world_pos); break;
                                case 103: AddBasicNode (MixNodeType::kMidiIn, world_pos); break;
                                case 201: AddBasicNode (MixNodeType::kBroadcastSender, world_pos); break;
                                case 202: AddBasicNode (MixNodeType::kBroadcastReceiver, world_pos); break;
                                case 301: AddBasicNode (MixNodeType::kCombine, world_pos); break;
                                case 302: AddBasicNode (MixNodeType::kSplit, world_pos); break;
                                case 303: AddBasicNode (MixNodeType::kCrossover, world_pos); break;
                                case 304: AddBasicNode (MixNodeType::kSwap, world_pos); break;
                                case 305: AddBasicNode (MixNodeType::kMonoFold, world_pos); break;
                                case 306: AddBasicNode (MixNodeType::kPolarity, world_pos); break;
                                case 401: AddBasicNode (MixNodeType::kVolumeLin, world_pos); break;
                                case 402: AddBasicNode (MixNodeType::kVolumeDB, world_pos); break;
                                case 403: AddBasicNode (MixNodeType::kBalance, world_pos); break;
                                case 404: AddBasicNode (MixNodeType::kPan, world_pos); break;
                                case 405: AddBasicNode (MixNodeType::kFader, world_pos); break;
                                case 501: AddBasicNode (MixNodeType::kHoldMs, world_pos); break;
                                case 502: AddBasicNode (MixNodeType::kHoldBeats, world_pos); break;
                                case 1101: AddBasicNode (MixNodeType::kMidiTranspose, world_pos); break;
                                case 1102: AddBasicNode (MixNodeType::kMidiNormalize, world_pos); break;
                                case 1103: AddBasicNode (MixNodeType::kMidiSender, world_pos); break;
                                case 1104: AddBasicNode (MixNodeType::kMidiReceiver, world_pos); break;
                                case 601: AddBasicNode (MixNodeType::kMeter, world_pos); break;
                                case 602: AddBasicNode (MixNodeType::kProbe, world_pos); break;
                                case 603: AddBasicNode (MixNodeType::kEnv, world_pos); break;
                                // （用户问题 6）：pitch 变调（音分）与节点图内的
                                // 音频入口/出口（各带一个增益参数）。
                                case 801: AddBasicNode (MixNodeType::kPitch, world_pos); break;
                                case 802: AddBasicNode (MixNodeType::kAudioInput, world_pos); break;
                                case 803: AddBasicNode (MixNodeType::kAudioOutput, world_pos); break;
                                case 701: case 702: AddPluginNode (MixNodeType::kPluginFX, world_pos, false); break;
#if AUGUST_VST2_ENABLED
                                case 703: case 704: AddPluginNode (MixNodeType::kPluginFX, world_pos, true); break;
#endif
                                // （批次 1）：EQ / 压缩器 / 混响。
                                case 1301: AddBasicNode (MixNodeType::kEq, world_pos); break;
                                case 1302: AddBasicNode (MixNodeType::kCompressor, world_pos); break;
                                case 1303: AddBasicNode (MixNodeType::kReverb, world_pos); break;
                                // 内置限幅器。
                                case 1308: AddBasicNode (MixNodeType::kLimiter, world_pos); break;
                                // （批次 4）：内置采样器 —— 建节点（乐器式
                                // 插入链路：MidiIn -> Sampler -> Fader）后立刻选采样。
                                case 1304:
                                {
                                    const MixNodeID sampler_id = _graph.AddNode (MixNodeType::kSampler);
                                    _graph.SetNodePosition (sampler_id,
                                                            juce::jmax (0, (int) world_pos.x),
                                                            juce::jmax (0, (int) world_pos.y));
                                    _graph.InsertNodeIntoDefaultChain (sampler_id);
                                    SyncToEngine();
                                    RefreshNodeLayout();
                                    OpenInstrumentWindow (sampler_id);
                                    break;
                                }
                                // 内置乐器 3x Osc（三振荡器 + ADSR）。
                                // 与采样器同一条"乐器式插入链路"（MidiIn -> 乐器 -> Fader）。
                                case 1305:
                                {
                                    const MixNodeID osc_id = _graph.AddNode (MixNodeType::kOsc3);
                                    _graph.SetNodePosition (osc_id,
                                                            juce::jmax (0, (int) world_pos.x),
                                                            juce::jmax (0, (int) world_pos.y));
                                    _graph.InsertNodeIntoDefaultChain (osc_id);
                                    SyncToEngine();
                                    RefreshNodeLayout();
                                    break;
                                }
                                // Bit Invader（建节点 + 插链路 + 打开图形界面画波形）。
                                case 1307:
                                {
                                    const MixNodeID bwave_id = _graph.AddNode (MixNodeType::kBitInvader);
                                    _graph.SetNodePosition (bwave_id,
                                                            juce::jmax (0, (int) world_pos.x),
                                                            juce::jmax (0, (int) world_pos.y));
                                    // 默认给一张锯齿波表，这样建出来立刻有声，不是静音。
                                    _graph.SetNodeWavetable (bwave_id, BitInvaderDefaultWave());
                                    _graph.InsertNodeIntoDefaultChain (bwave_id);
                                    SyncToEngine();
                                    RefreshNodeLayout();
                                    break;
                                }
                                // 唯一的 SF2 新建入口。建节点时默认用内置正弦音色
                                //（立刻有声），随后打开预置浏览器让用户换波形/外部库。
                                case 1306:
                                {
                                    CreateDefaultSf2Node (world_pos);
                                    break;
                                }
                                // 工具里的三个外部窗口入口。
                                case 9101:
                                    if (OnOpenGroupManager != nullptr)
                                        OnOpenGroupManager();
                                    break;
                                case 9102:
                                    if (OnOpenMacros != nullptr)
                                        OnOpenMacros();
                                    break;
                                case 9103:
                                    if (OnOpenOverview != nullptr)
                                        OnOpenOverview();
                                    break;
                                case 903: ArrangeNodes(); break;
                                case 904: _engine.GetMixEngine().RefreshLatencyCompensation(); break;
                                case 901: ShowInsertPresetMenu (world_pos); break;
                                case 902:
                                {
                                    // 起名字：默认给个时间戳，用户可以直接回车。
                                    auto* window = new juce::AlertWindow (
                                        juce::String (u8"保存节点预设"), juce::String (u8"给这组节点起个名字："),
                                        juce::MessageBoxIconType::NoIcon);
                                    window->addTextEditor (
                                        "name",
                                        juce::String ("preset-")
                                            + juce::Time::getCurrentTime().formatted (
                                                  "%Y%m%d-%H%M%S"),
                                        juce::String (u8"名称"));
                                    window->addButton (juce::String (u8"保存"), 1,
                                                       juce::KeyPress (juce::KeyPress::returnKey));
                                    window->addButton (juce::String (u8"取消"), 0,
                                                       juce::KeyPress (juce::KeyPress::escapeKey));

                                    juce::Component::SafePointer<NodeGraphEditorComponent> safe_self (this);
                                    window->enterModalState (
                                        true,
                                        juce::ModalCallbackFunction::create (
                                            [safe_self, window] (int result)
                                            {
                                                if (result != 1
                                                    || safe_self.getComponent() == nullptr)
                                                    return;
                                                safe_self->SaveSelectionAsPreset (
                                                    window->getTextEditorContents ("name"));
                                            }),
                                        true);
                                    break;
                                }
                                default: break;
                            }
                        });
}

void NodeGraphEditorComponent::ShowNodeContextMenu (MixNodeID node_id)
{
    const auto* node = _graph.GetNode (node_id);
    if (node == nullptr)
        return;

    const bool is_plugin = node->type == MixNodeType::kPluginFX
                           || node->type == MixNodeType::kPluginInstrument;
    const bool has_plugin = is_plugin && node->plugin.IsSet()
                            && ! node->plugin.IsBuiltin() && node->plugin.valid;
    // （用户："没有出现问题的插件不要显示『重新载入插件状态』选项"）：
    // 只有上次**音色没恢复成功**（卡死被跳过）的插件才需要这个入口。
    const bool plugin_state_skipped =
        has_plugin && august::IsPluginStateRestoreSkipped (
                          august::MakePluginStateRestoreToken (node->plugin.name,
                                                               node->plugin.uid));
    // （P0-4）：上次**实例化**卡死被拉黑的插件 —— 给一个"再试一次"的出口。
    // 它不依赖 has_plugin：节点已被清空（valid=false）时也要能点，否则用户没路可走。
    const bool plugin_create_skipped =
        is_plugin && node->plugin.IsSet() && ! node->plugin.IsBuiltin()
        && august::IsPluginCreateSkipped (
               august::MakePluginStateRestoreToken (node->plugin.name, node->plugin.uid));
    const bool is_track_out = node->type == MixNodeType::kTrackAudioOut
                              || node->type == MixNodeType::kGroupAudioOut;
    const bool is_sender = node->type == MixNodeType::kBroadcastSender;
    const bool is_receiver = node->type == MixNodeType::kBroadcastReceiver;
    // 内置 DSP 节点（参数/引脚数/meter/probe）。
    const bool is_utility = IsUtilityNodeType (node->type);
    const bool is_env = node->type == MixNodeType::kEnv;
    const auto utility_defs = is_utility ? GetNodeParamDefs (node->type) : std::vector<NodeParamDef>();
    // 内置采样器 —— 右键"载入采样…"（首次载入 / 更换 / 缺失重新指认）。
    const bool is_sampler = node->type == MixNodeType::kSampler;
    // SF2 节点 —— 右键"更换音色库…"（与采样器同一个模式）。
    const bool is_sf2 = node->type == MixNodeType::kSf2;
    // launchAsync 生命周期由 _pending_choosers 保证（与 ChoosePluginForNode 同一模式）；
    // 路径存进模型节点 plugin（format "sampler"），序列化走通用 plugin 字段。
    // （用户："Track out 节点现在无法删除了"）：只保护**输入节点**。
    // 输出节点以前也被当成"推子模块"一并不许删 —— 但推子已经是独立
    // 的 kFader 节点，输出节点只剩"这轨往哪去"这一件事，多接错接时用户需要能删。
    // 删掉声明的输出后模型会自动把声明改指向本图另一个输出（见 RemoveNode）。
    const bool is_endpoint = node->id == _graph.GetInputNode();

    juce::PopupMenu menu;
    if (is_plugin)
    {
        menu.addItem (1, juce::String (u8"加载插件…"));
#if AUGUST_VST2_ENABLED
        menu.addItem (10, juce::String (u8"加载 VST2 插件…"));
#endif
        if (has_plugin)
        {
            menu.addItem (2, juce::String (u8"打开插件界面"));
            menu.addItem (3, juce::String (u8"卸载插件"));
            // 音色恢复卡死过、本次被跳过的插件要有地方重试。
            // 只在真出过问题的插件上出现（正常插件不该有这一项）。
            if (plugin_state_skipped)
                menu.addItem (5, juce::String (u8"重新载入插件音色"));
        }
        // 实例化卡死被跳过的插件 —— 节点此时是"空"的（has_plugin 为假），
        // 所以这一项必须挂在 has_plugin 之外，否则用户根本没地方点。
        if (plugin_create_skipped)
            menu.addItem (9, juce::String (u8"允许重新尝试加载这个插件"));
    }

    // 内置 DSP 节点：参数对话框 + com/spl 引脚数调整。
    if (is_utility)
    {
        menu.addSeparator();
        if (! utility_defs.empty())
            menu.addItem (50, juce::String (juce::String (u8"参数…（"))
                              + juce::String ((int) utility_defs.size()) + juce::String (")"));
        // env 节点右键直接编辑包络（与双击一致）。
        if (node->type == MixNodeType::kEnv)
            menu.addItem (51, juce::String (juce::String (u8"编辑包络…")));
        // 内置乐器的图形界面（与双击一致）。
        if (node->type == MixNodeType::kSampler
            || node->type == MixNodeType::kOsc3
            || node->type == MixNodeType::kBitInvader
            || node->type == MixNodeType::kSf2)
            menu.addItem (54, juce::String (u8"打开乐器界面…"));
        if (node->type == MixNodeType::kCombine)
        {
            juce::PopupMenu pins_menu;
            for (int n = 2; n <= 16; ++n)
                pins_menu.addItem (60 + n, juce::String (n) + juce::String (u8" 个输入"),
                                   true, n == node->num_input_pins);
            menu.addSubMenu (juce::String (u8"输入数量（2–16）"), pins_menu);
        }
        else if (node->type == MixNodeType::kCrossover)
        {
            juce::PopupMenu pins_menu;
            for (int n = 2; n <= 16; ++n)
                pins_menu.addItem (80 + n, juce::String (n) + juce::String (u8" 个频段"),
                                   true, n == node->num_output_pins);
            menu.addSubMenu (juce::String (u8"频段数量（2–16）"), pins_menu);
        }
    }

    // （用户）：采样器的「选择采样…」与 SF2 的「选择音色…」都放在
    // 内置插件界面里；节点右键不再另设采样/预置入口，也去掉了 SF2 的
    // "改用第三方采样器插件"选项。

    // 轨道输出节点：目标组路由菜单（单目标；扇出； P1-4 起
    // 纯图谱路由——轨道连接到组 = 完整当前音频信号（含自身 FX）直接流向组，
    // 广播复制到任意多个组；每个组的信号在组内 32bit 浮点算术求和。
    // P1-5：每个输出节点实例独立路由（多 Audio Out 节点互不污染）。
    if (is_track_out)
    {
        juce::PopupMenu route_menu;
        const auto current_targets = _model.GetNodeRouteTargets (_track_id, node_id);
        const bool has_master = current_targets.isEmpty();
        route_menu.addItem (100, juce::String (u8"主总线"), true, has_master);
        int item_index = 101;
        for (const int group_id : _model.GetGroupIds())
        {
            if (group_id == _track_id)
                continue;   // 组不能路由到自身
            route_menu.addItem (item_index, juce::String (u8"分组 ") + juce::String (group_id),
                                true, current_targets.contains (group_id));
            ++item_index;
        }
        menu.addSubMenu (juce::String (u8"输出到编组"), route_menu);
    }

    // 广播发送器：设置标签。
    if (is_sender)
    {
        menu.addSeparator();
        // 删掉解释性长标题与状态说明，菜单只留动作 + 术语。
        menu.addItem (30, juce::String (u8"设置标签…"));
        // （用户："去掉这个愚蠢的 PreFader 标签，它根本没有实际作用"）：
        // 这个开关写进模型（pre_fader）后**没有任何代码读它** —— 广播总线没有
        // 推子前/推子后两条路径，勾上也不会改变信号。纯装饰的菜单项只会误导，
        // 直接删掉；数据字段保留（旧工程读入不报错，导出仍是默认值）。
    }

    // 广播接收器：绑定标签子菜单（列出全部已注册标签）。
    if (is_receiver)
    {
        menu.addSeparator();
        juce::PopupMenu label_menu;
        // （图 5 的乱码）：这里原来写成裸 "(未绑定)"，
        // juce::String(const char*) 按 ASCII 解释 UTF-8 字节 → 显示成
        // "(æ°ç»®(□)" 之类的乱码。中文一律走 u8。
        label_menu.addItem (40, juce::String (u8"清除绑定"), true,
                            node->broadcast_label.isEmpty());
        int item_index = 41;
        const auto& entries = _engine.GetMixEngine().GetBroadcastRegistry().GetEntries();
        for (const auto& entry : entries)
        {
            label_menu.addItem (item_index, entry.first, true,
                                node->broadcast_label == entry.first);
            ++item_index;
        }
        menu.addSubMenu (juce::String (u8"绑定标签"), label_menu);
    }

    // （用户："不要显示无意义的提示"）：端点 / 默认推子原来各挂一行
    // 禁用的"不可删除"说明，属于给开发过程写的解释文字，全部去掉。
    if (! is_endpoint && ! (node->type == MixNodeType::kFader
                            && _graph.IsDefaultFader (node_id)))
        menu.addItem (4, juce::String (u8"删除节点"));

    // 节点右键菜单也补上 target component —— 与「添加节点」菜单同一个
    // 高 DPI 坑（裸 Options() 的 scaleFactor 恒 1.0，菜单被虚拟化拉伸后变卡）。
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [this, node_id, has_plugin, plugin_state_skipped,
                         plugin_create_skipped, is_track_out,
                         is_sender, is_receiver, is_utility, is_env, utility_defs,
                         is_sampler, is_sf2] (int result)
                        {
                            if (result == 1)
                            {
                                ChoosePluginForNode (node_id, false);
                            }
#if AUGUST_VST2_ENABLED
                            else if (result == 10)
                            {
                                ChoosePluginForNode (node_id, true);
                            }
#endif
                            else if (result == 9 && plugin_create_skipped)
                            {
                                // （P0-4）：把"实例化卡死"的拉黑记录清掉，
                                // 然后重新同步这一轨 —— 引擎会真的再创建一次实例。
                                const auto* node = _graph.GetNode (node_id);
                                if (node != nullptr)
                                {
                                    const bool cleared = _engine.ClearPluginCreateSkip (
                                        node->plugin.name, node->plugin.uid);
                                    _engine.SyncTrackToMixGraph (OwnerOf (node_id));
                                    RefreshNodeLayout();
                                    SetStatus (cleared ? juce::String (u8"已允许重新尝试加载该插件")
                                                       : juce::String (u8"没有找到该插件的跳过记录"),
                                              ! cleared);
                                }
                            }
                            else if (result == 2 && has_plugin && OnOpenPluginEditor)
                            {
                                OnOpenPluginEditor (_track_id, node_id);
                            }
                            else if (result == 3 && has_plugin)
                            {
                                _engine.UnloadPluginFromNode (OwnerOf (node_id), node_id);
                                SetStatus (juce::String (u8"插件已卸载"), false);
                                RefreshNodeLayout();
                            }
                            else if (result == 5 && plugin_state_skipped)
                            {
                                // **不再卸载重建**。旧实现调用
                                // UnloadPluginFromNode，而它对乐器节点的语义是
                                // "换回内置乐器" —— 点一次重载就把 VST 换成
                                // August Instrument。现在只把保存的音色重新灌进
                                // 当前实例；失败则原样保留并提示原因。
                                const auto error = _engine.ReloadPluginStateForNode (OwnerOf (node_id),
                                                                                    node_id);
                                SetStatus (error.isEmpty()
                                               ? juce::String (u8"插件音色已重新载入")
                                               : error,
                                           error.isNotEmpty());
                                RefreshNodeLayout();
                            }
                            else if (result == 50 && is_utility)
                            {
                                ShowUtilityParamDialog (node_id, utility_defs);
                            }
                            else if (result == 6 && is_sampler)
                            {
                                // 载入 / 更换采样器采样。
                                ChooseSampleFileForNode (node_id);
                            }
                            else if (result == 7 && is_sf2)
                            {
                                // 进浏览器（选库 / 挑预置 / 试听 / 载入）。
                                OpenSf2BrowserForNode (node_id);
                            }
                            else if (result >= 20 && result < 20 + august::BuiltinSf2PresetCount()
                                     && is_sf2)
                            {
                                // 把这个节点的音色换成内置音色（不碰磁盘）。
                                const int preset_index = result - 20;
                                august::MixNodePluginInfo info;
                                info.name = august::BuiltinSf2PresetName (preset_index);
                                info.format = "sf2";
                                info.identifier = august::MakeSf2NodeIdentifier (
                                    august::BuiltinSf2PathForIndex (preset_index), 0, preset_index);
                                info.valid = true;
                                _graph.SetNodePlugin (node_id, info);
                                const auto load_error = _engine.GetMixEngine().LoadSf2Preset (
                                    node_id, august::BuiltinSf2PathForIndex (preset_index), 0,
                                    preset_index);
                                RefreshNodeLayout();
                                SetStatus (load_error.isNotEmpty()
                                               ? load_error
                                               : juce::String (u8"已换成：") + info.name,
                                           load_error.isNotEmpty());
                            }
                            else if (result == 8 && is_sf2)
                            {
                                // 把内置 SF2 节点换成外部 VST3 采样器。
                                const auto* old_node = _graph.GetNode (node_id);
                                if (old_node == nullptr)
                                    return;
                                const juce::Point<int> pos (old_node->pos_x, old_node->pos_y);
                                const MixNodeID replacement =
                                    _graph.AddNode (MixNodeType::kPluginInstrument);
                                _graph.SetNodePosition (replacement, pos.x, pos.y);
                                _graph.InsertNodeIntoDefaultChain (replacement);
                                _graph.RemoveNode (node_id);
                                SyncToEngine();
                                RefreshNodeLayout();
                                ChoosePluginForNode (replacement);
                                SetStatus (juce::String (
                                    u8"选好插件后，在插件自己的界面里载入 .sf2 / .sfz 音色"), false);
                            }
                            else if (result == 51 && is_env)
                            {
                                if (OnOpenEnvEditor)
                                    OnOpenEnvEditor (_track_id, node_id);
                            }
                            else if (result == 54)
                            {
                                OpenInstrumentWindow (node_id);
                            }
                            else if (result >= 61 && result <= 76)
                            {
                                // com 输入数调整（2..16）。
                                _graph.SetNodeInputCount (node_id, result - 60);
                                SyncToEngine();
                                SetStatus (juce::String (u8"输入端数量已更改"), false);
                                RefreshNodeLayout();
                            }
                            else if (result >= 81 && result <= 96)
                            {
                                // spl 频段数调整（2..16）。
                                _graph.SetNodeOutputCount (node_id, result - 80);
                                SyncToEngine();
                                SetStatus (juce::String (u8"频段数量已更改"), false);
                                RefreshNodeLayout();
                            }
                            else if (result == 4)
                            {
                                // 删除节点：插件节点先通知关闭其编辑器窗口，防止悬垂崩溃。
                                if (has_plugin)
                                    _engine.NotifyPluginNodeRemoved (OwnerOf (node_id));
                                _graph.RemoveNode (node_id);
                                SyncToEngine();
                                SetStatus (juce::String (u8"节点已删除"), false);
                                RefreshNodeLayout();
                            }
                            else if (result >= 100 && is_track_out)
                            {
                                // Route To（扇出； P1-4 纯图谱路由 +
                                // P1-5 每节点独立目标）：Master(100) 清空该节点目标；
                                // 组 = 101 + 索引，勾选切换（广播复制，信号强度不变）。
                                if (result == 100)
                                {
                                    const auto error = _model.SetNodeRouteTargets (
                                        _track_id, node_id, {});
                                    if (error.isNotEmpty())
                                    {
                                        SetStatus (error, true);
                                        juce::AlertWindow::showMessageBoxAsync (
                                            juce::MessageBoxIconType::WarningIcon,
                                            juce::String (u8"路由错误"), error);
                                    }
                                    else
                                    {
                                        SetStatus (juce::String (u8"已路由到主总线"), false);
                                        SyncToEngine();
                                        RefreshNodeLayout();
                                    }
                                }
                                else
                                {
                                    const int group_ids_size = _model.GetGroupIds().size();
                                    const int group_index = result - 101;
                                    if (group_index < 0 || group_index >= group_ids_size)
                                        return;
                                    const int group_id = _model.GetGroupIds()[group_index];

                                    std::vector<int> new_targets;
                                    for (const int t : _model.GetNodeRouteTargets (_track_id, node_id))
                                        new_targets.push_back (t);
                                    const auto existing = std::find (new_targets.begin(),
                                                                     new_targets.end(), group_id);
                                    if (existing != new_targets.end())
                                        new_targets.erase (existing);
                                    else
                                        new_targets.push_back (group_id);

                                    const auto error = _model.SetNodeRouteTargets (
                                        _track_id, node_id, new_targets);
                                    if (error.isNotEmpty())
                                    {
                                        SetStatus (error, true);
                                        juce::AlertWindow::showMessageBoxAsync (
                                            juce::MessageBoxIconType::WarningIcon,
                                            juce::String (u8"路由错误"), error);
                                    }
                                    else
                                    {
                                        SetStatus (juce::String (u8"已路由到 Group ")
                                                   + juce::String (group_id), false);
                                        SyncToEngine();
                                        RefreshNodeLayout();
                                    }
                                }
                            }
                            else if (result == 30 && is_sender)
                            {
                                SetSenderBroadcastLabel (node_id);
                            }
                            else if (result >= 40 && is_receiver)
                            {
                                // Broadcast Label：(40 = 未绑定；41 + 索引 = 标签)。
                                juce::String label;
                                if (result > 40)
                                {
                                    const auto& entries =
                                        _engine.GetMixEngine().GetBroadcastRegistry().GetEntries();
                                    int index = 0;
                                    for (const auto& entry : entries)
                                    {
                                        if (index == result - 41)
                                        {
                                            label = entry.first;
                                            break;
                                        }
                                        ++index;
                                    }
                                }
                                _graph.SetNodeBroadcastLabel (node_id, label);

                                // 接收器输出引脚类型跟随源信号类型。
                                BroadcastSourceInfo source_info;
                                if (label.isNotEmpty()
                                    && _engine.GetMixEngine().GetBroadcastRegistry()
                                           .GetSource (label, source_info))
                                {
                                    _graph.SetNodePinDataType (
                                        node_id, 0, source_info.signal_type,
                                        source_info.signal_type == PinDataType::kMidi
                                            ? PinVisualType::kMidi : PinVisualType::kMainAudio);
                                }
                                else
                                {
                                    // 源丢失：默认音频输出（节点红色提示）。
                                    _graph.SetNodePinDataType (node_id, 0, PinDataType::kAudio,
                                                               PinVisualType::kMainAudio);
                                }
                                SyncToEngine();
                                RefreshNodeLayout();
                            }
                        });
}

// 内置 DSP 节点参数对话框（每个参数一个滑块；实时写模型 + 引擎）。
void NodeGraphEditorComponent::ShowUtilityParamDialog (MixNodeID node_id,
                                                      const std::vector<NodeParamDef>& defs)
{
    if (defs.empty())
        return;

    auto* dialog = new juce::AlertWindow (juce::String (juce::String (u8"节点参数")), juce::String (u8"Adjust parameters:"),
                                          juce::MessageBoxIconType::NoIcon);
    struct ParamSlider
    {
        juce::Slider slider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
        int index = 0;
    };
    const auto* param_node = _graph.GetNode (node_id);
    const MixNodeType type_of_node = param_node != nullptr ? param_node->type : MixNodeType::kFader;
    auto* container = new juce::Component();
    const int row_h = 26;
    const int width = 320;
    container->setSize (width, (int) defs.size() * row_h);
    std::vector<ParamSlider*> sliders;
    for (int i = 0; i < (int) defs.size(); ++i)
    {
        const auto& def = defs[(size_t) i];
        auto* ps = new ParamSlider();
        ps->index = i;
        const bool fader_percent = august::IsFaderVolumeParam (type_of_node, i);
        if (fader_percent)
        {
            ps->slider.setRange (0.0, 200.0, 0.1);
            ps->slider.setValue (august::FaderPercentFromDb (
                                     _graph.GetNodeParamValue (node_id, i)),
                                 juce::dontSendNotification);
            ps->slider.setDoubleClickReturnValue (true, 100.0);
        }
        else
        {
            ps->slider.setRange (def.min_value, def.max_value, def.step);
            ps->slider.setValue (_graph.GetNodeParamValue (node_id, i), juce::dontSendNotification);
        }
        ps->slider.setTooltip (def.name + (def.unit.isNotEmpty() ? juce::String (" [") + def.unit + "]" : juce::String()));
        // 推子音量按百分比显示（内部 dB）。
        if (fader_percent)
        {
            ps->slider.textFromValueFunction = [] (double pct)
            {
                return august::FormatFaderPercent (august::FaderDbFromPercent (pct));
            };
            ps->slider.valueFromTextFunction = [] (const juce::String& t)
            {
                return juce::jlimit (0.0, 200.0, t.retainCharacters ("0123456789.-").getDoubleValue());
            };
            ps->slider.setTooltip (juce::String (u8"音量（百分比：0 dB = 100%）"));
        }
        ps->slider.onValueChange = [this, node_id, ps, fader_percent]
        {
            const double physical = fader_percent
                                        ? august::FaderDbFromPercent (ps->slider.getValue())
                                        : ps->slider.getValue();
            // 走统一入口 —— 推子节点的 Volume/Pan 会镜像进轨道模型。
            ApplyNodeParamValue (node_id, ps->index, physical);
            // 与节点上的旋钮同一条无锁路径（不再阻塞音频线程的图锁）。
            _engine.GetMixEngine().SetNodeParamFast (node_id, ps->index, physical);
            // 内置节点参数改动进入"最近控件"列表（自动化片段右键
            // 快捷绑定；目标串与插件参数一致：plugin:<track>:<node>:<param>）。
            const juce::String target = "plugin:" + juce::String (OwnerOf (node_id)) + ":"
                                        + juce::String ((juce::int64) node_id) + ":"
                                        + juce::String (ps->index);
            const auto desc = DescribeAutomationTarget (_model, _engine, target);
            RecentAutomationTargets::Record (desc.valid ? desc.display_name : target, target);
        };
        ps->slider.setBounds (0, i * row_h, width - 10, 22);
        container->addAndMakeVisible (&ps->slider);
        sliders.push_back (ps);
    }
    dialog->addCustomComponent (container);
    dialog->addButton (u8"关闭", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([dialog] (int) { delete dialog; });
    dialog->enterModalState (true, callback, false);
}

void NodeGraphEditorComponent::AddBasicNode (MixNodeType type, const juce::Point<float>& world_pos)
{    const MixNodeID node_id = _graph.AddNode (type);
    _graph.SetNodePosition (node_id, juce::jmax (0, (int) world_pos.x),
                            juce::jmax (0, (int) world_pos.y));
    //==========================================================================
    // （用户："新建节点不要断开已有连线"）。
    // 旧实现无条件 SetInputNode / SetOutputNode：图里已经有一个音频输入（或输出）
    // 节点时，新节点会把"角色"抢走 —— 旧节点和它那串连线还在，但整条链从此
    // 没有声音源 / 到不了输出。用户看到的就是"新建一个节点，我的线全废了"。
    // 现在：只在**还没有**同类角色节点时才接管，否则只建节点（旧链路原样保留）。
    //==========================================================================
    if (type == MixNodeType::kAudioIn || type == MixNodeType::kMidiIn)
    {
        const auto* current = _graph.GetNode (_graph.GetInputNode());
        if (current == nullptr)
            _graph.SetInputNode (node_id);
    }
    if (type == MixNodeType::kTrackAudioOut)
    {
        if (_graph.GetNode (_graph.GetOutputNode()) == nullptr)
            _graph.SetOutputNode (node_id);
    }

    // （用户报告"delay 完全没效果"）：**效果节点自动串进链路**。
    // 这段逻辑抽成 AutoInsertIntoOutputChain()，VST 节点也走同一条。
    const bool is_io_node = (type == MixNodeType::kAudioIn || type == MixNodeType::kMidiIn
                             || type == MixNodeType::kTrackAudioOut
                             || type == MixNodeType::kGroupAudioIn);
    bool inserted = false;
    if (! is_io_node)
        inserted = AutoInsertIntoOutputChain (node_id);

    SyncToEngine();
    // 没接进链路要明确说出来（否则用户以为"加了没效果"）。
    if (is_io_node)
        SetStatus (juce::String (u8"节点已添加（接口节点不自动改线）"), false);
    else if (inserted)
        SetStatus (juce::String (u8"节点已添加并接入链路"), false);
    else
        SetStatus (juce::String (u8"节点已添加，但插入点的输入口已被占用 —— 请手动接线"),
                   true);
    RefreshNodeLayout();
}

//==============================================================================
// （用户："让新建的 vst 节点默认连接到默认的 Fader"）：
// VST 节点以前只走 CreatePluginNode()，而那条路径**不连线**：
// · 效果器节点建出来是孤立的 → 声音根本不经过它（用户以为"插件没用"）；
// · 乐器节点只接了 MidiIn / 输出，图里还没有输入节点时完全没有上游。
// 统一规则（与内置效果节点一致，主流 DAW 的"插入式"行为）：
// ① 插入点 = **本轨默认 Fader**（`kFader` 节点，不是 `kTrackAudioOut`）；
// 没有推子（普通组）才退回输出节点。
// ② 插入点有上游 X：效果器 = `X → 新节点 → 插入点`；
// 乐器（MIDI 入）= 摘掉插入点原上游，`MidiIn → 新节点 → 插入点`。
// ③ 插入点没有上游：图输入 → 新节点 → 插入点。
// 这套规则已下沉到 `NodeGraphModel::InsertNodeIntoDefaultChain()`，
// UI 与引擎（`AudioEngine::FindOrCreateInstrumentNode`）共用同一份实现。
//==============================================================================
bool NodeGraphEditorComponent::AutoInsertIntoOutputChain (MixNodeID node_id)
{
    //==========================================================================
    // （用户复测："新建 vsti 节点还是直接连到输出"）：
    // 本函数原来自己改线，插入点取 `GetOutputNode()` —— 有推子的轨上结果就是
    // `... -> Fader -> 新节点 -> 输出端点`，等于把节点插到了推子**后面**，
    // 用户看到的就是"VST 输出直连输出"。
    // 规则（按引脚类型找脚、插入点 = 默认 Fader、乐器摘掉原上游）现在只存在于
    // NodeGraphModel::InsertNodeIntoDefaultChain()，UI 与引擎共用一份。
    // 这里**只做转发** —— 不要再在本函数里手写连线，否则又会出现两套行为。
    //==========================================================================
    return _graph.InsertNodeIntoDefaultChain (node_id);
}

// 建节点与"选哪个插件"拆开——拖放路径只想建节点后直接加载指定文件，
// 不该弹文件选择框。
MixNodeID NodeGraphEditorComponent::CreatePluginNode (MixNodeType type,
                                                      const juce::Point<float>& world_pos)
{
    // （用户选择"按真实接口适配任意插件"）：所有新插件都建同一种通用节点。
    // 真实端口要等实例化后才知道，所以这里先不接线；加载成功后按实际口类型自动接入。
    juce::ignoreUnused (type);
    const MixNodeID node_id = _graph.AddNode (MixNodeType::kPluginFX);
    _graph.SetNodePosition (node_id, juce::jmax (0, (int) world_pos.x),
                            juce::jmax (0, (int) world_pos.y));
    RefreshNodeLayout();
    return node_id;
}

void NodeGraphEditorComponent::AddPluginNode (MixNodeType type, const juce::Point<float>& world_pos,
                                              bool want_vst2)
{
    const MixNodeID node_id = CreatePluginNode (type, world_pos);
    if (node_id != kInvalidNodeID)
        ChoosePluginForNode (node_id, want_vst2);
}

// 拖放 .vst3 进来 —— 建节点 + 直接加载该文件（无选择框）。
// 插件库双击 -> 就地加进本轨的节点图。
// 乐器/效果自动判断（读一次 VST3 元数据；读不到就当效果，用户可以自己改）。
void NodeGraphEditorComponent::AddPluginByPath (const juce::File& plugin_file)
{
    AddPluginByPath (plugin_file, {});
}

void NodeGraphEditorComponent::AddPluginByPath (const juce::File& plugin_file,
                                                const juce::String& preferred_plugin_name)
{
    if (! plugin_file.exists())
    {
        SetStatus (juce::String (u8"插件文件不存在：") + plugin_file.getFullPathName(), true);
        return;
    }

    // 识别插件（要读 DLL 元数据）和实例化插件（真的要加载采样库）
    // 都在消息线程上阻塞。这里建**一个**遮罩覆盖两段，先告诉用户在干什么。
    august::ui::ScopedBusyOverlay busy (*this, juce::String (u8"正在加载插件"));
    busy.Step (juce::String (u8"读取插件信息…"));
    busy.Detail (plugin_file.getFileName());
    busy.Hint (juce::String (u8"大型采样器可能需要十几秒，请勿关闭程序"));

    // 放在画布中心偏下：避开默认的输入/推子/输出一排。
    const auto centre = ScreenToWorld (getLocalBounds().getCentre().toFloat());
    const juce::Point<float> pos (centre.x, centre.y + 160.0f);

    // 不再预先猜"乐器还是效果器"；统一用通用插件节点，
    // 实例化后按实际音频/MIDI 端口自动接线。
    AddPluginNodeFromFileInternal (MixNodeType::kPluginFX, pos, plugin_file,
                                   preferred_plugin_name, &busy);
}

void NodeGraphEditorComponent::AddPluginNodeFromFile (MixNodeType type,
                                                      const juce::Point<float>& world_pos,
                                                      const juce::File& plugin_file)
{
    AddPluginNodeFromFile (type, world_pos, plugin_file, {});
}

void NodeGraphEditorComponent::AddPluginNodeFromFile (MixNodeType type,
                                                      const juce::Point<float>& world_pos,
                                                      const juce::File& plugin_file,
                                                      const juce::String& preferred_plugin_name)
{
    // 没有外部遮罩（拖放路径）时自己建一个，覆盖面只到"实例化插件"这一段。
    AddPluginNodeFromFileInternal (type, world_pos, plugin_file, preferred_plugin_name, nullptr);
}

void NodeGraphEditorComponent::AddPluginNodeFromFileInternal (
    MixNodeType type, const juce::Point<float>& world_pos, const juce::File& plugin_file,
    const juce::String& preferred_plugin_name, august::ui::ScopedBusyOverlay* external_busy)
{
    const MixNodeID node_id = CreatePluginNode (type, world_pos);
    if (node_id == kInvalidNodeID)
        return;

    std::unique_ptr<august::ui::ScopedBusyOverlay> own_busy;
    if (external_busy == nullptr)
    {
        own_busy = std::make_unique<august::ui::ScopedBusyOverlay> (
            *this, juce::String (u8"正在加载插件"), juce::String (u8"实例化插件…"));
        own_busy->Detail (plugin_file.getFileName());
        own_busy->Hint (juce::String (u8"大型采样器可能需要十几秒，请勿关闭程序"));
        external_busy = own_busy.get();
    }
    external_busy->Step (juce::String (u8"实例化插件…"));
    external_busy->Detail (plugin_file.getFileName());

    auto error = _engine.LoadPluginToNode (_track_id, node_id, plugin_file,
                                           preferred_plugin_name);
    if (error.isNotEmpty()
        && _engine.GetMixEngine().HasNode (node_id)
        && _engine.GetMixEngine().GetPluginProcessor (node_id) != nullptr)
    {
        // 插件实例已经存在且能出声，错误只是首次图同步的接线校验；
        // 继续走成功路径（自动接线 + 再同步），不让节点误报"未加载"。
        AppLog::Log ("plugin drag: ignoring stale graph-sync warning: " + error);
        _graph.SetNodePluginValid (node_id, true);
        error.clear();
    }
    external_busy->Step (juce::String (u8"同步节点图…"), 1.0);
    if (error.isNotEmpty())
    {
        SetStatus (error, true);
        // 加载失败：保留节点并红色显示（插件信息无效），与菜单路径一致。
        _graph.SetNodePluginValid (node_id, false);
    }

    if (error.isEmpty())
    {
        // 新节点成功加载后，插件真实端口已同步到模型；此时才能按端口类型
        // （音频入/出、MIDI 入/出）把它接进默认链路。替换已接好的节点则不重复插线。
        bool already_connected = false;
        for (const auto& conn : _graph.GetConnections())
            if (conn.source.node_id == node_id || conn.dest.node_id == node_id)
            {
                already_connected = true;
                break;
            }
        if (! already_connected)
            _graph.InsertNodeIntoDefaultChain (node_id);
        SyncToEngine();
        RefreshNodeLayout();

        // bundle 里文件名不等于插件名（lsp-plugins.vst3 里有 198 个），
        // 状态栏必须报**真正装进去的那个**，否则用户没法确认点对没有。
        // 侧链判断放在 SyncToEngine() 之后 —— 引擎会把"不支持侧链"的引脚删掉。
        const auto* loaded = _graph.GetNodePlugin (node_id);
        auto text = juce::String (u8"已加载插件：")
                    + (loaded != nullptr ? loaded->name : plugin_file.getFileName());

        bool has_sidechain = false;
        if (const auto* pins = _graph.GetPins (node_id))
            for (const auto& pin : *pins)
                if (pin.visual_type == PinVisualType::kSidechainAudio)
                {
                    has_sidechain = true;
                    break;
                }

        // 状态栏只报插件名，不再追加"含侧链输入（左侧第二个引脚）"
        // 这类给开发过程写的说明。
        (void) has_sidechain;

        SetStatus (text, false);
    }
    else
    {
        SyncToEngine();
        RefreshNodeLayout();
    }
}

//==============================================================================
// （用户要求）：把 .vst3 拖进节点图 = 就地建节点并加载。
// 同样接受 VST2 的 .dll（插件判据统一用 IsPluginPath）。
// 与时间线接音频文件是同一套机制（外部文件拖放），所以从 Windows 资源管理器
// 直接拖插件进来同样有效。
bool NodeGraphEditorComponent::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (const auto& path : files)
        if (IsPluginPath (path) || IsAudioFilePath (path)
            || path.endsWithIgnoreCase (".aif") || path.endsWithIgnoreCase (".aiff")
            || path.endsWithIgnoreCase (".sf2"))
            return true;
    return false;
}

void NodeGraphEditorComponent::fileDragEnter (const juce::StringArray& files, int x, int y)
{
    fileDragMove (files, x, y);
}

void NodeGraphEditorComponent::fileDragMove (const juce::StringArray&, int x, int y)
{
    _drop_active = true;
    _drop_world = ScreenToWorld (juce::Point<float> ((float) x, (float) y));
    repaint();
}

void NodeGraphEditorComponent::fileDragExit (const juce::StringArray&)
{
    if (_drop_active)
    {
        _drop_active = false;
        repaint();
    }
}

void NodeGraphEditorComponent::filesDropped (const juce::StringArray& files, int x, int y)
{
    _drop_active = false;
    repaint();

    auto world = ScreenToWorld (juce::Point<float> ((float) x, (float) y));

    for (const auto& raw_path : files)
    {
        // （用户："把文件浏览器的音频或 sf2 拖进乐器的混音图中时
        // 生成对应的自带节点自动加载它"）：落点决定生成哪一种内置乐器节点。
        // 音频 -> 采样器节点并载入采样；.sf2 -> SF2 节点并载入库里的第一个预置。
        if (raw_path.endsWithIgnoreCase (".sf2"))
        {
            const juce::File sf2_file (raw_path);
            if (! sf2_file.existsAsFile())
            {
                SetStatus (juce::String (u8"找不到 SF2 音色库：") + raw_path, true);
                continue;
            }
            auto bank = std::make_shared<august::Sf2Bank>();
            juce::String bank_error;
            if (! bank->Load (sf2_file, bank_error) || bank->GetPresets().empty())
            {
                SetStatus (bank_error.isNotEmpty() ? bank_error
                                                   : juce::String (u8"这个音色库里没有预置"),
                           true);
                continue;
            }
            const auto& preset = bank->GetPresets().front();
            const MixNodeID sf2_id = _graph.AddNode (MixNodeType::kSf2);
            _graph.SetNodePosition (sf2_id, juce::jmax (0, (int) world.x),
                                    juce::jmax (0, (int) world.y));
            august::MixNodePluginInfo info;
            info.name = preset.name;
            info.format = "sf2";
            info.identifier = august::MakeSf2NodeIdentifier (
                sf2_file.getFullPathName(), preset.bank, preset.program);
            info.valid = true;
            _graph.SetNodePlugin (sf2_id, info);
            _graph.InsertNodeIntoDefaultChain (sf2_id);
            SyncToEngine();
            const auto load_error = _engine.GetMixEngine().LoadSf2Preset (
                sf2_id, sf2_file.getFullPathName(), preset.bank, preset.program);
            if (load_error.isNotEmpty())
            {
                _graph.SetNodePluginValid (sf2_id, false);
                SetStatus (load_error, true);
            }
            else
            {
                SetStatus (juce::String (u8"SF2 已载入：") + info.name, false);
            }
            RefreshNodeLayout();
            world += juce::Point<float> (0.0f, 200.0f);
            continue;
        }

        const bool is_dropped_audio = IsAudioFilePath (raw_path)
                                      || raw_path.endsWithIgnoreCase (".aif")
                                      || raw_path.endsWithIgnoreCase (".aiff");
        if (is_dropped_audio)
        {
            const juce::File audio_file (raw_path);
            if (! audio_file.existsAsFile())
            {
                SetStatus (juce::String (u8"找不到音频：") + raw_path, true);
                continue;
            }
            const MixNodeID sampler_id = _graph.AddNode (MixNodeType::kSampler);
            _graph.SetNodePosition (sampler_id, juce::jmax (0, (int) world.x),
                                    juce::jmax (0, (int) world.y));
            august::MixNodePluginInfo info;
            info.name = audio_file.getFileName();
            info.format = "sampler";
            info.identifier = audio_file.getFullPathName();
            info.valid = true;
            _graph.SetNodePlugin (sampler_id, info);
            _graph.InsertNodeIntoDefaultChain (sampler_id);
            SyncToEngine();
            const auto load_error = _engine.GetMixEngine().LoadSamplerSample (
                sampler_id, audio_file.getFullPathName());
            if (load_error.isNotEmpty())
            {
                _graph.SetNodePluginValid (sampler_id, false);
                SetStatus (load_error, true);
            }
            else
            {
                SetStatus (juce::String (u8"采样已载入：") + info.name, false);
            }
            RefreshNodeLayout();
            world += juce::Point<float> (0.0f, 200.0f);
            continue;
        }

        if (! IsPluginPath (raw_path))
            continue;

        // 资源管理器有时会把包**内部**的文件作为拖拽项 —— 统一回退到 .vst3 包路径。
        juce::String path = raw_path;
        const int bundle_index = path.indexOfIgnoreCase (".vst3");
        if (bundle_index >= 0)
            path = path.substring (0, bundle_index + 5);

        const juce::File plugin_file (path);
        if (! plugin_file.exists())
        {
            SetStatus (juce::String (u8"找不到插件：") + path, true);
            continue;
        }

        // 从插件库拖过来的知道自己是谁（包里几百个插件，只给路径就会装错）。
        // 从资源管理器拖过来的没有提示，退回"包里第一个"。
        const auto hinted_name = PluginDragHint::Take (path);

        // 不预设乐器/效果器，统一通用节点；加载后按真实端口自动接线。
        AddPluginNodeFromFile (MixNodeType::kPluginFX, world, plugin_file, hinted_name);
        // 多个插件纵向错开摆放，避免叠在一起。
        world += juce::Point<float> (0.0f, 200.0f);
    }
}

void NodeGraphEditorComponent::ChoosePluginForNode (MixNodeID node_id, bool want_vst2)
{
    // 按菜单入口分开筛选器 —— VST3 入口只列 *.vst3，VST2 入口只列 *.dll；
    // 未编入 VST2 的构建里 want_vst2 恒为 false，不存在 VST2 文案。
    (void) want_vst2;
    juce::String chooser_title = "Choose plugin (VST3 / CLAP)";
    juce::String chooser_wildcard = GetPluginFileWildcard();
#if AUGUST_VST2_ENABLED
    if (want_vst2)
    {
        chooser_title = "Choose VST2 plugin";
        chooser_wildcard = GetVst2FileWildcard();
    }
#endif
    auto chooser = std::make_unique<juce::FileChooser> (
        chooser_title,
        juce::File::getSpecialLocation (juce::File::userHomeDirectory),
        chooser_wildcard);
    auto* chooser_ptr = chooser.get();
    _pending_choosers.push_back (std::move (chooser));

    chooser_ptr->launchAsync (juce::FileBrowserComponent::openMode,
                              [this, node_id] (const juce::FileChooser& fc)
                              {
                                  const auto file = fc.getResult();
                                  if (file.exists())
                                  {
                                      // 替换插件同样是长耗时操作（实例化整包）。
                                      august::ui::ScopedBusyOverlay busy (
                                          *this, juce::String (u8"正在加载插件"),
                                          juce::String (u8"实例化插件…"));
                                      busy.Detail (file.getFileName());
                                      busy.Hint (juce::String (
                                          u8"大型采样器可能需要十几秒，请勿关闭程序"));
                                      const auto error = _engine.LoadPluginToNode (_track_id,
                                                                                   node_id, file);
                                      if (error.isNotEmpty())
                                      {
                                          SetStatus (error, true);
                                          // 加载失败：保留节点并红色显示（插件信息无效）。
                                          _graph.SetNodePluginValid (node_id, false);
                                      }
                                      else
                                      {
                                          // 新通用节点：加载成功后按真实口自动接入默认链路。
                                          bool already_connected = false;
                                          for (const auto& conn : _graph.GetConnections())
                                              if (conn.source.node_id == node_id
                                                  || conn.dest.node_id == node_id)
                                              {
                                                  already_connected = true;
                                                  break;
                                              }
                                          if (! already_connected)
                                              _graph.InsertNodeIntoDefaultChain (node_id);
                                          SetStatus (juce::String (u8"插件已加载"), false);
                                      }
                                      SyncToEngine();
                                      RefreshNodeLayout();
                                  }
                                  august::ClearChoosersLater (this, _pending_choosers);
                              });
}

//==============================================================================
// （用户问题 5）：节点参数旋钮。
// （用户反馈"旋钮手感太差"）：三处改动 ——
// ① 换成 AugustKnob：Shift 5× 精调 / Ctrl 20× 超精调、滚轮 1%（Shift 0.2%）、
// 底部死区 300° 外观（JUCE 默认：无精调、滚轮一格 15%、指针绕满一圈）；
// ② **写 DSP 改走 SetNodeParamFast（无锁）**：原来的 SetNodeParam 要抢
// _graph_lock，而音频线程在整个图渲染期间都持着它 —— 拖动时每个鼠标事件
// 都要等一个音频块（挂了插件就是几毫秒），手感直接变成"发黏/跟不上手"；
// ③ `NotifyNodeParamChanged`（要查模型 + 拼字符串）**移出每帧路径**，
// 改为拖动结束时记录一次。
// 其余取舍不变：
// - 用垂直拖动旋钮而不是横向滑条：节点宽度只有 150px，横滑条放不下
// "名称 + 滑条 + 数值"；旋钮 + 右侧数值框能在 22px 高度内说清"哪个参数、多少值"。
// - 数值框始终可编辑（点一下直接敲数字），双击回默认值。
// - 拖动时**同时**写模型与图：模型保证存盘/撤销一致，图保证立刻听得到。
NodeGraphEditorComponent::NodeComponent::ParamWidget::ParamWidget (
    NodeGraphEditorComponent& owner, MixNodeID node_id, int param_index,
    const NodeParamDef& def)
    : _owner (owner), _node_id (node_id), _index (param_index), _def (def)
{
    _slider.setRange (_def.min_value, _def.max_value, _def.step);
    _slider.setValue (_owner._graph.GetNodeParamValue (_node_id, _index),
                      juce::dontSendNotification);
    _slider.setDoubleClickReturnValue (true, _def.default_value);
    // 数值框缩小后必须限制小数位，否则 "2400.000000" 根本放不下。
    // 步进 ≥1 的参数（音量倍率、延迟毫秒、音分）不显示小数；
    // 更细的（声像、分频点）保留 2 位；极细的保留 3 位。
    _slider.setNumDecimalPlacesToDisplay (_def.step >= 1.0 ? 0
                                         : _def.step >= 0.01 ? 2
                                                             : 3);
    _slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 46, 26);
    _slider.setTooltip (_def.name
                        + (_def.unit.isNotEmpty() ? juce::String (" [") + _def.unit + juce::String ("]")
                                                  : juce::String())
                        + juce::String (u8"  ·  拖动调整（Shift 精调 / Ctrl 超精调），"
                                        u8"滚轮微调，也可点数值直接输入，双击回默认"));
    // 推子的音量在界面上读/写百分比（0 dB = 100%），内部仍是 dB。
    if (august::IsFaderVolumeParam (owner._graph.GetNode (_node_id) != nullptr
                                        ? owner._graph.GetNode (_node_id)->type
                                        : MixNodeType::kFader,
                                    _index))
    {
        // （用户："fader 的 volume 旋钮还是对数尺度的"）：
        // 旋钮本身直接走 0%..200% 的线性百分比行程（不再按 dB 行程），
        // 只在写入模型/DSP 时换算回 dB。这样 50% 就在旋钮正中，手感是线性的。
        _fader_volume_percent = true;
        _slider.setRange (0.0, 200.0, 0.1);
        _slider.setValue (august::FaderPercentFromDb (
                              _owner._graph.GetNodeParamValue (_node_id, _index)),
                          juce::dontSendNotification);
        _slider.setDoubleClickReturnValue (true, 100.0);
        _slider.setNumDecimalPlacesToDisplay (0);
        _slider.textFromValueFunction = [] (double pct)
        {
            return august::FormatFaderPercent (august::FaderDbFromPercent (pct));
        };
        _slider.valueFromTextFunction = [] (const juce::String& t)
        {
            return juce::jlimit (0.0, 200.0, t.retainCharacters ("0123456789.-").getDoubleValue());
        };
        _slider.setTooltip (juce::String (u8"音量（百分比：0 dB = 100%，+6 dB = 200%）")
                            + juce::String (u8"  ·  可直接输入百分数，双击回 100%"));
    }
    august::ui::Theme::BindColour (_slider, juce::Slider::rotarySliderFillColourId, august::ui::ThemeSlot::accent);
    august::ui::Theme::BindColour (_slider, juce::Slider::rotarySliderOutlineColourId, august::ui::ThemeSlot::grid_line);
    august::ui::Theme::BindColour (_slider, juce::Slider::textBoxTextColourId, august::ui::ThemeSlot::text);
    august::ui::Theme::BindColour (_slider, juce::Slider::textBoxBackgroundColourId, august::ui::ThemeSlot::control_bg);
    august::ui::Theme::BindColour (_slider, juce::Slider::textBoxOutlineColourId, august::ui::ThemeSlot::grid_line);
    _slider.onValueChange = [this]
    {
        const double value = _fader_volume_percent
                                 ? august::FaderDbFromPercent (_slider.getValue())
                                 : _slider.getValue();
        _owner.ApplyNodeParamValue (_node_id, _index, value);
        // 直接推给 DSP：实时可听（模型只负责存盘/撤销/自动化）。
        // 走**无锁**快路径 —— 拖动时不再阻塞在音频线程的图锁上。
        _owner._engine.GetMixEngine().SetNodeParamFast (_node_id, _index, value);
        // 值真的变了 -> 通知"手动改动"（开着"写自动化"时会写控制点）。
        _owner.NotifyParamEdited (_node_id, _index);
        // （用户："pitch现在无效了"）：排查发现 pitch 节点 / 推子 Pitch 本身
        // 都正常，用户当时在一条被「其他轨独奏」排除的轨道上调参数，所以完全听不到。
        // 调参时若所在轨道当前不可听，直接在节点图状态行说清楚，免得以为节点坏了。
        {
            if (! _owner._engine.IsTrackCurrentlyAudible (_owner._track_id))
                _owner.SetStatus (juce::String (u8"当前轨道被静音或被其他轨道的独奏排除，"
                                                  u8"参数改动暂时听不到"), true);
        }
        repaint();
    };
    // （用户反馈"录制自动化时旋钮一直被自动化片段控制"）：
    // 按下 = 手摸上了 -> 让这个参数的自动化退让；松开 = 交还给自动化
    //（由 MainComponent 的"松手保持"计时器统一收尾，避免松手瞬间被拽回）。
    _slider.onDragStart = [this] { _owner.NotifyParamTouchBegin (_node_id, _index); };
    // 把"记录最近控件"（要查模型/拼字符串）挪到拖动结束，不占每帧。
    _slider.onDragEnd = [this]
    {
        _owner.NotifyParamTouchEnd (_node_id, _index);
        _owner.NotifyNodeParamChanged (_node_id, _index);
    };
    addAndMakeVisible (_slider);
}

//==============================================================================
// 推子节点旋钮 ← 轨道模型（反向同步）
//==============================================================================
void NodeGraphEditorComponent::NodeComponent::ParamWidget::RefreshFromValue (double value)
{
    // 用户正在拖旋钮/在数值框里输入时不要抢（否则会跟手感打架）。
    if (_slider.isMouseButtonDown() || _slider.getThumbBeingDragged() >= 0)
        return;
    for (auto* focused = juce::Component::getCurrentlyFocusedComponent(); focused != nullptr;
         focused = focused->getParentComponent())
        if (focused == &_slider)
            return;
    const double shown = _fader_volume_percent ? august::FaderPercentFromDb (value) : value;
    if (std::abs (_slider.getValue() - shown) < 1.0e-6)
        return;
    _slider.setValue (shown, juce::dontSendNotification);
    repaint();
}

void NodeGraphEditorComponent::NodeComponent::SyncFaderParamsFromModel()
{
    if (_param_widgets.empty())
        return;
    // 只有"本图的推子节点"需要对账：它的两个参数就是轨道的 volume/pan。
    if (_owner._graph.FindFaderNode() != _node_id)
        return;

    const auto track = _owner._model.GetTrackAnywhere (_owner._track_id);
    if (! track.isValid())
        return;

    const double volume = (double) track.getProperty (juce::Identifier ("volume"), 0.8);
    const double pan = (double) track.getProperty (juce::Identifier ("pan"), 0.0);

    for (auto* widget : _param_widgets)
    {
        if (widget == nullptr)
            continue;
        if (widget->GetParamIndex() == 0)
            widget->RefreshFromValue (juce::Decibels::gainToDecibels (volume, -60.0));
        else if (widget->GetParamIndex() == 1)
            widget->RefreshFromValue (pan);
    }
}

void NodeGraphEditorComponent::timerCallback()
{
    // c：窗口不可见时不做（每 66ms 遍历全部节点也会积少成多）。
    // ★ 判据是「有 peer 且不可见」——离屏探针/嵌入式（没有 peer）必须照常跑，
    // 否则 isShowing() 恒为 false，所有 timer 逻辑都被跳过（ c 踩过）。
    if (getPeer() != nullptr && ! isShowing())
        return;

    // 15Hz：够跟手（拖轨道头旋钮时节点图上的推子几乎同步），又几乎不花 CPU。
    RefreshFaderParamsFromModel();
}

void NodeGraphEditorComponent::RefreshFaderParamsFromModel()
{
    for (int i = 0; i < getNumChildComponents(); ++i)
        if (auto* node_component = dynamic_cast<NodeComponent*> (getChildComponent (i)))
            node_component->SyncFaderParamsFromModel();
}

// （测试用）：节点参数旋钮当前显示的值。
double NodeGraphEditorComponent::NodeComponent::GetParamKnobValue (int param_index) const
{
    for (auto* widget : _param_widgets)
        if (widget != nullptr && widget->GetParamIndex() == param_index)
            return widget->GetDisplayValue();
    return std::numeric_limits<double>::quiet_NaN();
}

double NodeGraphEditorComponent::GetNodeParamKnobValueForTest (MixNodeID node_id,
                                                               int param_index) const
{
    for (int i = 0; i < getNumChildComponents(); ++i)
        if (auto* node_component = dynamic_cast<NodeComponent*> (getChildComponent (i)))
            if (node_component->GetNodeId() == node_id)
                return node_component->GetParamKnobValue (param_index);
    return std::numeric_limits<double>::quiet_NaN();
}

//==============================================================================
// （用户反馈"在主界面上调整没有映射到内部"）：节点参数改动的**统一入口**。
// 推子节点（`kFader`：1 进 1 出的"音量+声像"节点）的 Volume/Pan **就是这个轨道的
// 音量/声像**。它的旋钮如果只写节点参数，那么任何一次模型变化（拖轨道头旋钮、
// 自动化、加载）都会被引擎的 `UpdateTrackOutParams` 从模型覆盖回来 ——
// 表现就是"调了没用 / 自己弹回去"，而且轨道头旋钮不会跟着动。
// 所以推子节点的参数要**镜像进模型**（带撤销）：轨道头旋钮、节点旋钮、持久化、
// 自动化从此是同一个值。
// 参数 0 = Volume（dB）→ 模型 volume（0..1 线性；-60dB 视为 0）
// 参数 1 = Pan（-1..+1）→ 模型 pan（同量纲，直接用）
//==============================================================================
void NodeGraphEditorComponent::ApplyNodeParamValue (MixNodeID node_id, int param_index,
                                                    double value)
{
    _graph.SetNodeParamValue (node_id, param_index, value);

    // 合并图的参数旋钮不走 SyncToEngine（单轨模式下参数由引擎 30Hz 读），
    // 所以必须在这里显式触发回写，否则"总览里拧 EQ 旋钮"只改了临时合并图。
    if (_external_graph != nullptr && _on_external_edit != nullptr)
        _on_external_edit();

    // （用户："3xOSC 的波形显示没有实时更新，调整完再点击一下节点才更新。"）：
    // 节点卡里的预览带（三振荡器波形 / 采样器 ADSR / 循环标记）是 NodeComponent::paint
    // 里**现读 node->param_values** 画的，但改参数时只有旋钮自己 repaint() —— 卡片上
    // 那块显示区要等下一次重绘（点一下节点、切换选中）才跟上。
    // 统一入口在这里，所以只补这一处就能覆盖"图内旋钮 / 自动化回写 / 总览合并图"。
    if (auto* node_component = GetNodeComponentForTest (node_id))
        node_component->repaint();

    // 单轨：沿用 FindFaderNode()（首个推子）；合并图里那会找到**别的轨**的推子，
    // 所以直接按本节点类型判定，并按 node_id 反查 owner 写进正确的轨。
    if (_external_graph != nullptr)
    {
        const auto* node = _graph.GetNode (node_id);
        if (node == nullptr || node->type != MixNodeType::kFader)
            return;
    }
    else if (_graph.FindFaderNode() != node_id)
    {
        return;   // 普通节点：只写节点参数（与旧行为一致）
    }

    if (param_index == 0)
    {
        const double linear = value <= -60.0
                                  ? 0.0
                                  : juce::Decibels::decibelsToGain (value, -60.0);
        // 夹到 +24 dB（不是 1.0）—— 否则推子推到 0 dB 以上会被夹回 1.0，
        // 30Hz 反向同步再把旋钮拉回 0 dB（用户："调整后被调回 0"）。
        _model.SetTrackVolume (OwnerOf (node_id),
                               juce::jlimit (0.0, ProjectModel::kMaxTrackVolumeGain, linear));
    }
    else if (param_index == 1)
    {
        _model.SetTrackPan (OwnerOf (node_id), juce::jlimit (-1.0, 1.0, value));
    }
}

void NodeGraphEditorComponent::NodeComponent::ParamWidget::LayoutForZoom (float zoom)
{
    //==========================================================================
    // （用户反馈"旋钮太小且与节点文字重叠"）：
    // 旧布局把"参数名"画在**旋钮与数值框之间**的空档里，而 Slider 的旋转区
    // 是"整个宽度减去数值框"（JUCE 把旋钮**居中**画在这一整段里）——所以旋钮
    // 实际被画到参数名中间去了，两者必然重叠，而且旋钮被挤得很小。
    // 现在改成**三段互不重叠**：左边旋钮、中间参数名、右边数值框。
    // Slider 只占"旋钮 + 数值框"这两段（旋转区=左段、数值框=右段），
    // 参数名画在 Slider **右边**的独立区域里（见 paint）。
    //==========================================================================
    const int row_h = juce::jmax (20, (int) (34.0f * zoom));       // 行高 26 -> 34
    const int knob_w = row_h;                                      // 旋钮 = 行高（正方形）
    const int box_w = juce::jmax (34, (int) (54.0f * zoom));
    _slider.setBounds (0, 0, knob_w + box_w, row_h);
    _slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, box_w, row_h);
}

int NodeGraphEditorComponent::NodeComponent::ParamWidget::GetRowHeightForZoom (float zoom)
{
    return juce::jmax (20, (int) (34.0f * zoom));
}

void NodeGraphEditorComponent::NodeComponent::ParamWidget::paint (juce::Graphics& g)
{
    // 参数名画在 Slider **右侧**的独立区域（Slider 只占旋钮 + 数值框两段），
    // 与旋钮、数值框都不重叠。
    const int row_h = getHeight() > 0 ? getHeight() : 20;
    const int knob_w = row_h;
    const int box_w = juce::jmax (34, (int) ((float) row_h * 54.0f / 34.0f));
    const int label_x = knob_w + box_w + 6;
    const int label_w = juce::jmax (0, getWidth() - label_x - 2);
    if (label_w <= 10)
        return;
    g.setColour (august::ui::Theme::Current().dim_text);
    g.setFont (juce::FontOptions ((float) juce::jmax (8, (int) (row_h * 0.40f))));
    g.drawText (_def.name, juce::Rectangle<int> (label_x, 0, label_w, row_h),
                juce::Justification::centredLeft);
}

//==============================================================================
// （用户问题 5）：节点参数变化 -> 记录"最近控件"（自动化可绑定）。
// 目标串与插件参数一致：plugin:<track>:<node>:<param>，这样自动化编辑器
// 与片段右键菜单不需要区分"插件参数"和"内置 DSP 参数"。
void NodeGraphEditorComponent::NotifyNodeParamChanged (MixNodeID node_id, int param_index)
{
    if (_track_id <= 0 || node_id == kInvalidNodeID || param_index < 0)
        return;

    const auto* node = _graph.GetNode (node_id);
    const auto defs = node != nullptr ? GetNodeParamDefs (node->type) : std::vector<NodeParamDef>();
    const juce::String param_name = param_index < (int) defs.size()
                                        ? defs[(size_t) param_index].name
                                        : juce::String (param_index);

    const juce::String target = "plugin:" + juce::String (OwnerOf (node_id)) + ":"
                                + juce::String ((juce::int64) node_id) + ":"
                                + juce::String (param_index);
    const auto desc = DescribeAutomationTarget (_model, _engine, target);
    if (desc.valid)
        RecentAutomationTargets::Record (desc.display_name, target);
    else if (node != nullptr)
        RecentAutomationTargets::Record (node->title + " / " + param_name, target);
}

//==============================================================================
// 节点图参数旋钮 —— "手动遮挡"与"录制"。
// 用户拧的其实多半是这里的旋钮（插件参数都长在节点上），所以：
// · 按下 → 通知开始（自动化让位）；
// · 值变 → 通知改动（开着"写自动化"时写控制点）；
// · 松开 → 通知结束（由 MainComponent 的"松手保持"统一收尾）。
//==============================================================================
void NodeGraphEditorComponent::NotifyParamTouchBegin (MixNodeID node_id, int param_index)
{
    if (_track_id <= 0 || node_id == kInvalidNodeID || param_index < 0)
        return;
    if (OnParamTouchBegin)
        OnParamTouchBegin (node_id, param_index);
}

void NodeGraphEditorComponent::NotifyParamTouchEnd (MixNodeID node_id, int param_index)
{
    if (_track_id <= 0 || node_id == kInvalidNodeID || param_index < 0)
        return;
    if (OnParamTouchEnd)
        OnParamTouchEnd (node_id, param_index);
}

void NodeGraphEditorComponent::NotifyParamEdited (MixNodeID node_id, int param_index)
{
    if (_track_id <= 0 || node_id == kInvalidNodeID || param_index < 0)
        return;
    if (OnParamEdited)
        OnParamEdited (node_id, param_index);
}

//==============================================================================
// NodeComponent
//==============================================================================
NodeGraphEditorComponent::NodeComponent::NodeComponent (NodeGraphEditorComponent& owner,
                                                       MixNodeID node_id)
    : _owner (owner), _node_id (node_id)
{
    //==========================================================================
    // （用户："自带 sampler 的节点要能在节点上选择采样文件"）：
    // 采样器节点卡上直接放一个「选采样…」按钮 —— 用户不必先知道"右键菜单里的
    // 载入采样"。按钮是子组件，点它不会触发节点拖动（TextButton 自己吃掉鼠标）。
    //==========================================================================
    const auto* node = _owner._graph.GetNode (_node_id);
    if (node != nullptr && node->type == MixNodeType::kSampler)
    {
        _pick_button = std::make_unique<juce::TextButton> (juce::String (u8"选采样…"));
        _pick_button->setTooltip (juce::String (u8"载入 / 更换这个采样器的采样文件"));
        _pick_button->setWantsKeyboardFocus (false);
        _pick_button->onClick = [this]
        {
            _owner.ChooseSampleFileForNode (_node_id);
        };
        addAndMakeVisible (*_pick_button);
    }

}

// 乐器预览带高度（世界坐标像素；0 = 该类型不画预览）。
// kSampler / kOsc3 给 46：够画一条波形 + 一条 ADSR 曲线；kSf2 给 40。
int NodeGraphEditorComponent::NodeComponent::PreviewHeightForType (MixNodeType type) noexcept
{
    switch (type)
    {
        case MixNodeType::kSampler:     return 46;
        case MixNodeType::kOsc3:        return 46;
        case MixNodeType::kBitInvader:  return 46;
        case MixNodeType::kSf2:         return 40;
        default:                    return 0;
    }
}

juce::Rectangle<int> NodeGraphEditorComponent::NodeComponent::GetPreviewBounds() const
{
    const auto* node = _owner._graph.GetNode (_node_id);
    if (node == nullptr)
        return {};
    const int world_h = PreviewHeightForType (node->type);
    if (world_h <= 0)
        return {};
    const float zoom = (float) _owner._zoom;
    const int x = (int) (4.0f * zoom);
    const int y = (int) ((float) (kHeaderHeight + 2) * zoom);
    const int w = getWidth() - 2 * x;
    // 纵向拉伸多出来的高度全给预览带 —— 波形 / ADSR 跟着变大，
    // 而参数行仍在原位，不会被挤开。
    const int h = (int) ((float) world_h * zoom) - (int) (4.0f * zoom);
    if (w <= 4 || h <= 4)
        return {};
    return { x, y, w, h };
}

void NodeGraphEditorComponent::NodeComponent::UpdatePickButtonState()
{
    if (_pick_button == nullptr)
        return;
    const auto* node = _owner._graph.GetNode (_node_id);
    if (node == nullptr)
        return;
    const bool missing = ! node->plugin.IsSet() || node->plugin.identifier.isEmpty()
                         || ! juce::File (node->plugin.identifier).existsAsFile();
    _pick_button->setButtonText (missing ? juce::String (u8"选采样…")
                                         : juce::String (u8"换采样…"));
}


void NodeGraphEditorComponent::NodeComponent::paint (juce::Graphics& g)
{
    const auto* node = _owner._graph.GetNode (_node_id);
    if (node == nullptr)
        return;

    const bool plugin_invalid = node->plugin.IsSet() && ! node->plugin.valid;
    // （用户："在出现问题的插件右上角显示红色感叹号"）：
    // 判据统一在 PluginHealth.h —— 加载失败、或音色恢复被跳过（音色是默认值）
    // 都算"有问题"。节点框变红不够醒目，右上角再钉一个红色感叹号。
    const bool plugin_problem = august::IsPluginNodeProblem (node->plugin);
    const bool source_missing = node->type == MixNodeType::kBroadcastReceiver
                                && _owner.IsReceiverSourceMissing (_node_id);
    // 采样器缺样警示（简化版 MissingPluginDialog：节点卡直接显示
    // 状态，右键"载入采样…"重新指认；不做弹窗清单）。
    bool sampler_missing = false;
    const auto& th = august::ui::Theme::Current();
    const bool sampler_no_sample = node->type == MixNodeType::kSampler
                                   && (! node->plugin.IsSet()
                                       || node->plugin.identifier.isEmpty());
    if (node->type == MixNodeType::kSampler && node->plugin.IsSet()
        && node->plugin.identifier.isNotEmpty())
        sampler_missing = ! juce::File (node->plugin.identifier).existsAsFile();
    const auto colour = plugin_invalid ? th.danger
                        : (source_missing || sampler_missing || sampler_no_sample)
                            ? th.warning
                            : _owner.GetNodeColour (node->type);
    const auto bounds = getLocalBounds().toFloat();
    g.setColour (th.panel_bg);
    august::ui::FillThemeShape (g, bounds, august::ui::kCornerPanel);
    // c（用户："给默认 fader 的边框颜色改为黄色，其他自己新建的还是
    // 原来的灰色"）：默认 Fader 用黄框标出来，一眼能认出哪个不能删。
    const bool default_fader = node->type == MixNodeType::kFader
                               && _owner._graph.IsDefaultFader (_node_id);
    g.setColour (default_fader ? august::ui::Theme::Current().warning : colour);
    august::ui::StrokeThemeShape (g, bounds, august::ui::kCornerPanel,
                                  default_fader ? 2.5f : (_selected ? 3.0f : 1.5f));

    // 标题与副标题**分行**，不再各占半栏互相压字。
    // 旧代码标题占 2..22、副标题占 14..22（重叠 8px），两个文字挤在一起。
    const bool has_subtitle = true;   // 先按有副标题排；没有时标题自然留白
    const int title_h = has_subtitle ? kHeaderHeight * 7 / 12 : kHeaderHeight - 4;
    g.setColour (august::ui::Theme::Current().text);
    g.setFont (juce::Font (juce::FontOptions (has_subtitle ? 11.0f : 12.0f)).boldened());
    // 标题右侧留出感叹号的位置（旧文案里的 " (invalid)" 是给开发者看的
    // 英文标记，改用图标表达）。
    const int title_right_pad = plugin_problem ? 22 : 12;
    g.drawText (node->title,
                juce::Rectangle<int> (6, 1, getWidth() - 6 - title_right_pad, title_h),
                juce::Justification::centredLeft);

    // 红色感叹号（右上角）。
    if (plugin_problem)
    {
        const float d = 13.0f;
        const juce::Rectangle<float> badge (bounds.getRight() - d - 3.0f, 3.0f, d, d);
        const auto& th2 = august::ui::Theme::Current();
        g.setColour (th2.danger);
        g.fillEllipse (badge);
        g.setColour (august::ui::Theme::ReadableTextOn (th2.danger));
        g.setFont (juce::Font (august::ui::UiFontOptions (10.0f)).boldened());
        g.drawText ("!", badge.toNearestInt(), juce::Justification::centred);
    }

    // 轨道输出节点：显示目标组（ P1-5：按节点实例显示各自目标）。
    // 广播节点：显示标签 / 源丢失提示。
    juce::String subtitle;
    if (node->type == MixNodeType::kTrackAudioOut || node->type == MixNodeType::kGroupAudioOut)
    {
        const auto targets = _owner._model.GetNodeRouteTargets (_owner._track_id, node->id);
        if (targets.isEmpty())
        {
            // Master 组自己的输出 = 设备输出，不是"再送回 Master"。
            subtitle = _owner._track_id == 0 ? juce::String (u8"→ 音频设备")
                                             : juce::String (u8"→ Master Bus");
        }
        else
        {
            juce::StringArray parts;
            for (const int target : targets)
                parts.add (juce::String (u8"Group ") + juce::String (target));
            subtitle = juce::String (u8"→ ") + parts.joinIntoString (juce::String (u8", "));
        }
    }
    else if (node->type == MixNodeType::kBroadcastSender)
    {
        // 直接标出取点在推子前还是推子后 —— 这就是"发送会不会被音量/声像
        // 影响"的答案，用户不必再靠猜（判据 = 输出节点是否在它的上游）。
        // （图 4）：不显示"推子后"与"(未绑定标签)"这类解释/状态文字。
        if (node->broadcast_label.isNotEmpty())
            subtitle = juce::String (u8"label: ") + node->broadcast_label;
    }
    else if (node->type == MixNodeType::kBroadcastReceiver)
    {
        if (node->broadcast_label.isNotEmpty())
            subtitle = (source_missing ? juce::String (u8"Missing: ")
                                       : juce::String (u8"label: "))
                       + node->broadcast_label;
    }
    else if (node->type == MixNodeType::kSampler)
    {
        // 采样器副标题 = 采样文件名 / 缺失状态。
        if (! node->plugin.IsSet() || node->plugin.identifier.isEmpty())
            subtitle = juce::String (u8"未载入采样");
        else if (sampler_missing)
            subtitle = juce::String (u8"采样缺失");
        else
            subtitle = node->plugin.name;
    }

    if (subtitle.isNotEmpty())
    {
        // 副标题紧接在标题**下面**一段（y = title_h 起），不再压在标题上。
        g.setColour ((source_missing || sampler_missing || sampler_no_sample)
                         ? august::ui::Theme::Current().danger
                         : august::ui::Theme::Current().dim_text);
        g.setFont (august::ui::UiFontOptions (9.0f));
        g.drawText (subtitle,
                    juce::Rectangle<int> (6, title_h + 1, getWidth() - 12,
                                          kHeaderHeight - title_h - 2),
                    juce::Justification::centredLeft);
    }

    //==========================================================================
    // （用户："自带各个乐器最好有图形化显示界面（ADSR，使用文件波形，
    // 使用振荡器波形，循环等）"）：
    // 乐器节点卡内的预览带 —— 波形（采样 / SF2 预置）或三振荡器波形，
    // 叠一条 ADSR 曲线，循环开启时标 LOOP。
    // · 波形数据来自引擎已发布的样本（消息线程读，短锁拷贝 shared_ptr），
    // 振荡器曲线用的是 Mix/Osc3Wave.h 里**和 DSP 同一个函数**；
    // · 不做中间缓存：一帧 72 个 bin 的读取远低于一次缓存失效判断的成本。
    //==========================================================================
    if (const auto band = GetPreviewBounds(); ! band.isEmpty())
    {
        const float zoom = (float) _owner._zoom;
        g.setColour (th.control_bg);
        g.fillRoundedRectangle (band.toFloat(), august::ui::kCornerTiny);
        // 边框：control_bg 和卡片底色很接近，不描边就看不出这里是一块"显示区"
        //（截图核对时发现的 —— 波形像是直接画在卡片上的）。
        g.setColour (th.grid_line.withAlpha (0.6f));
        g.drawRoundedRectangle (band.toFloat(), august::ui::kCornerTiny, 1.0f);

        auto wave_area = band.reduced (juce::jmax (1, (int) (2 * zoom)));
        const float mid = (float) wave_area.getCentreY();
        const float half = (float) wave_area.getHeight() * 0.44f;

        constexpr int kBins = 72;
        float peaks[kBins] { };
        int bins = 0;
        if (node->type == MixNodeType::kSampler)
            bins = _owner._engine.GetMixEngine().GetSamplerWaveformPeaks (_node_id, peaks, kBins);
        else if (node->type == MixNodeType::kSf2)
            bins = _owner._engine.GetMixEngine().GetSf2WaveformPeaks (_node_id, peaks, kBins);

        if (node->type == MixNodeType::kBitInvader)
        {
            // BitInvader 画的是**用户画的波表本身**（值域 -1..+1），
            // 不是采样器的"峰值包络"。没有表时画解析锯齿，与 DSP 兜底同形。
            float wave[kBitInvaderTableSize] { };
            const int n = _owner._engine.GetMixEngine().GetBitInvaderWave (
                _node_id, wave, kBitInvaderTableSize);

            // 「周期」把表量化成 steps 档 —— 把这一步也画出来，节点卡上看到的
            // 阶梯就是实际听到的声音（否则用户会问"我画的波形怎么听着不一样"）。
            const auto& pv = node->param_values;
            const int steps = pv.size() > 0
                ? juce::jlimit (4, 1024, (int) std::lround (pv[0])) : 100;
            const bool interp = pv.size() > 1 ? pv[1] >= 0.5 : true;

            juce::Path path;
            constexpr int kSteps = 72;
            for (int i = 0; i <= kSteps; ++i)
            {
                const double t = (double) i / (double) kSteps;
                const int raw = juce::jlimit (0, kBitInvaderTableSize - 1,
                                              (int) std::floor (t * kBitInvaderTableSize));
                const float raw_v = n > 0 ? wave[raw]
                                   : (2.0f * (float) raw / (float) (kBitInvaderTableSize - 1) - 1.0f);

                float v = raw_v;
                if (steps < kBitInvaderTableSize)
                {
                    const double pos = t * (double) steps;
                    const int i0 = juce::jlimit (0, steps - 1, (int) pos);
                    const double frac = pos - (double) i0;
                    const int a = juce::jlimit (0, kBitInvaderTableSize - 1,
                                                (int) ((double) i0 / steps * kBitInvaderTableSize));
                    const int b = juce::jlimit (0, kBitInvaderTableSize - 1,
                                                (int) ((double) (i0 + 1) / steps * kBitInvaderTableSize));
                    v = interp ? (wave[a] + (wave[b] - wave[a]) * (float) frac) : wave[a];
                    if (n <= 0)
                        v = interp ? (float) (2.0 * (pos - frac) / steps - 1.0)
                                   : (float) (2.0 * ((double) i0 + 0.5) / steps - 1.0);
                }
                const float x = (float) wave_area.getX()
                                + (float) i / (float) kSteps * (float) wave_area.getWidth();
                const float y = mid - v * half * 0.9f;
                if (i == 0)
                    path.startNewSubPath (x, y);
                else
                    path.lineTo (x, y);
            }
            g.setColour (august::ui::Theme::Current().dim_text.withAlpha (0.92f));
            g.strokePath (path, juce::PathStrokeType (juce::jmax (1.0f, 1.2f * zoom)));
        }
        else if (bins > 0)
        {
            g.setColour (colour.withAlpha (0.85f));
            for (int b = 0; b < bins; ++b)
            {
                const float x = (float) wave_area.getX()
                                + (float) b / (float) juce::jmax (1, bins - 1)
                                      * (float) juce::jmax (1, wave_area.getWidth() - 1);
                const float h = juce::jlimit (0.0f, 1.0f, peaks[b]) * half;
                g.drawVerticalLine ((int) x, mid - h, mid + h);
            }
        }
        else if (node->type == MixNodeType::kOsc3)
        {
            // 三路振荡器各画一个周期（音量做振幅）。
            const auto accent = august::ui::Theme::Current().accent;
            const auto& pv = node->param_values;
            for (int o = 0; o < 3; ++o)
            {
                const size_t base = (size_t) (o * 3);
                const int shape = juce::jlimit (0, 4, (int) std::lround (
                    pv.size() > base ? pv[base] : 0.0));
                const double vol = juce::jlimit (0.0, 1.0,
                    pv.size() > base + 1 ? pv[base + 1] : 0.0);
                juce::Path path;
                constexpr int kSteps = 48;
                juce::uint32 noise = (juce::uint32) (o + 1);
                for (int i = 0; i <= kSteps; ++i)
                {
                    const double phase = (double) i / (double) kSteps;
                    const float v = Osc3WaveSample (shape, phase, 0.01, noise);
                    const float x = (float) wave_area.getX()
                                    + (float) i / (float) kSteps * (float) wave_area.getWidth();
                    const float y = mid - v * half * (float) vol;
                    if (i == 0)
                        path.startNewSubPath (x, y);
                    else
                        path.lineTo (x, y);
                }
                //==================================================================
                // （用户："现在 3xOSC 的线为什么有一条是蓝色的？应该都是
                // 灰色的，ADSR 都是黄色的"）：
                // 旧实现第三条用主题 accent（蓝）、第二条用节点色提亮（也是蓝系），
                // 于是"三条振荡器"看起来像两种不同性质的曲线。
                // 现在三条一律**灰**，只用 alpha 区分前后（第一路最实）——
                // 颜色不再携带语义，避免与下方黄色的包络混淆。
                //==================================================================
                const auto grey = august::ui::Theme::Current().dim_text;
                g.setColour (grey.withAlpha (o == 0 ? 0.92f : (o == 1 ? 0.64f : 0.44f)));
                g.strokePath (path, juce::PathStrokeType (juce::jmax (1.0f, 1.2f * zoom)));
            }
        }
        else
        {
            // 缺什么由**副标题**说（副标题是 danger 色、就在标题下面）；
            // 这里只说"没有波形可画"，避免同一句话在一张卡上出现两遍，
            // 也避免 SF2 节点说"未载入采样"（它缺的是音色库，不是采样文件）。
            g.setColour (th.dim_text.withAlpha (0.55f));
            g.setFont (juce::FontOptions (juce::jmax (8.0f, 9.0f * zoom)));
            g.drawText (juce::String (u8"无波形"), band, juce::Justification::centred);
        }

        // ---- ADSR 曲线（采样器只有 A/R；3x Osc 是完整 A/D/S/R）----
        double a_sec = 0.0, d_sec = 0.0, s_level = 1.0, r_sec = 0.0;
        bool has_env = false;
        const auto& pv = node->param_values;
        if (node->type == MixNodeType::kSampler && pv.size() >= 4)
        {
            a_sec = pv[2] / 1000.0;
            r_sec = pv[3] / 1000.0;
            has_env = true;
        }
        else if (node->type == MixNodeType::kOsc3 && pv.size() >= 13)
        {
            a_sec = pv[9] / 1000.0;
            d_sec = pv[10] / 1000.0;
            s_level = juce::jlimit (0.0, 1.0, pv[11]);
            r_sec = pv[12] / 1000.0;
            has_env = true;
        }
        else if (node->type == MixNodeType::kBitInvader && pv.size() >= 10)
        {
            a_sec = pv[6] / 1000.0;
            d_sec = pv[7] / 1000.0;
            s_level = juce::jlimit (0.0, 1.0, pv[8]);
            r_sec = pv[9] / 1000.0;
            has_env = true;
        }
        if (has_env)
        {
            const double hold = 0.25;
            const double total = juce::jmax (0.05, a_sec + d_sec + hold + r_sec);
            const float left = (float) wave_area.getX();
            const float right = (float) wave_area.getRight();
            const float bottom = (float) wave_area.getBottom();
            const float top = (float) wave_area.getY() + 1.0f;
            auto x_at = [&] (double t)
            {
                return left + (float) (t / total) * (right - left);
            };
            auto y_at = [&] (double level)
            {
                return bottom - (float) level * (bottom - top);
            };
            juce::Path env;
            env.startNewSubPath (x_at (0.0), bottom);
            env.lineTo (x_at (a_sec), top);
            env.lineTo (x_at (a_sec + d_sec), y_at (s_level));
            env.lineTo (x_at (a_sec + d_sec + hold), y_at (s_level));
            env.lineTo (x_at (total), bottom);
            // 包络线改成**黄色**（用户明确要求"ADSR 都是黄色的"）。
            // 旧实现用 text.withAlpha(0.35) 的灰白，与上面灰色的振荡器波形几乎同色，
            // 一眼看不出"这是包络、那是波形"。warning 槽是全局统一的黄橙色。
            g.setColour (august::ui::Theme::Current().warning.withAlpha (0.90f));
            g.strokePath (env, juce::PathStrokeType (juce::jmax (1.0f, 1.2f * zoom)));
        }

        // ---- 循环标记 ----
        if (node->type == MixNodeType::kSampler && pv.size() >= 6 && pv[5] >= 0.5)
        {
            g.setColour (august::ui::Theme::Current().success);
            g.setFont (juce::Font (juce::FontOptions (juce::jmax (7.0f, 8.0f * zoom))).boldened());
            g.drawText ("LOOP", band.reduced (3), juce::Justification::bottomLeft);
        }
    }

    // meter 节点绘制电平条（真峰值 + RMS）；probe 显示监听状态。
    if (node->type == MixNodeType::kMeter)
    {
        float peak_l = 0.0f, peak_r = 0.0f, rms_l = 0.0f, rms_r = 0.0f;
        _owner._engine.GetMixEngine().GetNodeMeterData (_node_id, peak_l, peak_r, rms_l, rms_r);
        const int bar_top = kHeaderHeight + 8;
        const int bar_h = 8;
        const int bar_w = (getWidth() - 16) / 2;
        for (int ch = 0; ch < 2; ++ch)
        {
            const float peak = ch == 0 ? peak_l : peak_r;
            const float rms = ch == 0 ? rms_l : rms_r;
            const int x = 8 + ch * (bar_w + 4);
            const juce::Rectangle<int> bar (x, bar_top, bar_w, bar_h);
            const auto& th = august::ui::Theme::Current();
            g.setColour (th.control_bg);
            g.fillRect (bar);
            g.setColour (th.success);
            g.fillRect (bar.withWidth ((int) (bar.getWidth() * juce::jmin (1.0f, rms * 1.25f))));
            g.setColour (th.warning);
            g.fillRect (bar.withWidth ((int) (bar.getWidth() * juce::jmin (1.0f, peak))));
            g.setColour (th.grid_line);
            g.drawRect (bar);
        }
    }
    else if (node->type == MixNodeType::kProbe)
    {
        const bool listening = _owner._graph.GetNodeParamValue (_node_id, 0) >= 0.5;
        g.setColour (listening ? august::ui::Theme::Current().danger
                               : august::ui::Theme::Shade (august::ui::Theme::Current().grid_line, 0.5f));
        g.setFont (august::ui::UiFontOptions (9.0f));
        g.drawText (listening ? juce::String (u8"● listening") : juce::String (u8"○ off"),
                    juce::Rectangle<int> (6, kHeaderHeight + 8, getWidth() - 12, 14),
                    juce::Justification::centredLeft);
    }

    else if (node->type == MixNodeType::kEnv)
    {
        // env 节点绘制迷你包络预览（触发后播放的曲线形态）。
        const auto& points = _owner._graph.GetNodeEnvPoints (_node_id);
        if (! points.empty())
        {
            double max_beat = 0.0;
            for (const auto& point : points)
                max_beat = juce::jmax (max_beat, point.beat);
            max_beat = juce::jmax (0.5, max_beat);
            const juce::Rectangle<int> area (6, kHeaderHeight + 8, getWidth() - 12,
                                             juce::jmax (10, getHeight() - kHeaderHeight - 20));
            g.setColour (august::ui::Theme::Current().control_bg);
            g.fillRect (area);
            g.setColour (juce::Colour (0xffd500f9));  // theme-ok: Env 节点识别色
            constexpr int kSamples = 64;
            const bool step_mode = _owner._graph.GetNodeEnvCurveMode (_node_id) == 0;
            juce::Path path;
            for (int i = 0; i <= kSamples; ++i)
            {
                const double beat = max_beat * i / kSamples;
                // 与处理器一致的求值（Step：最后 <= 当前拍的点；Linear：相邻插值）。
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
                double value = prev_point->value;
                if (! step_mode && next_point != prev_point && next_point->beat > prev_point->beat
                    && prev_point->beat < beat)
                {
                    const double t = (beat - prev_point->beat) / (next_point->beat - prev_point->beat);
                    value = prev_point->value + (next_point->value - prev_point->value) * t;
                }
                const float x = (float) (area.getX() + beat / max_beat * area.getWidth());
                const float y = (float) (area.getBottom() - value * area.getHeight());
                if (i == 0)
                    path.startNewSubPath (x, y);
                else
                    path.lineTo (x, y);
            }
            g.strokePath (path, juce::PathStrokeType (1.5f));
        }
    }
}

void NodeGraphEditorComponent::NodeComponent::UpdatePins()
{
    // 同步引脚子组件（屏幕坐标 = 世界偏移 * 缩放）。
    const auto* node = _owner._graph.GetNode (_node_id);
    if (node == nullptr)
        return;

    // 引脚结构（数量/顺序）未变化时不重建组件，只重新摆放（平移/缩放每帧调用）。
    // 本组件现在**同时**持有引脚与参数旋钮两种子组件，
    // 因此判据必须按类型收集，不能再用"子组件总数 == 引脚数"（否则每次都会
    // 全量重建，缩放的每一帧都在 new/delete 控件）。
    std::vector<PinComponent*> existing_pins;
    for (int i = 0; i < getNumChildComponents(); ++i)
        if (auto* pin = dynamic_cast<PinComponent*> (getChildComponent (i)))
            existing_pins.push_back (pin);

    bool pins_unchanged = (int) existing_pins.size() == (int) node->pins.size();
    if (pins_unchanged)
    {
        for (int i = 0; i < (int) node->pins.size(); ++i)
        {
            auto* pin_component = existing_pins[(size_t) i];
            if (pin_component == nullptr || pin_component->GetPin().id != node->pins[i].id)
            {
                pins_unchanged = false;
                break;
            }
        }
    }
    if (! pins_unchanged)
    {
        for (auto* pin : existing_pins)
            removeChildComponent (pin);
        for (const auto& pin : node->pins)
            addAndMakeVisible (new PinComponent (_owner, pin));
    }

    const float zoom = (float) _owner._zoom;
    int input_row = 0;
    int output_row = 0;
    for (int i = 0; i < (int) node->pins.size(); ++i)
    {
        const auto& pin = node->pins[i];
        // 子组件里还混着参数旋钮，必须按类型取（不能用下标 i）。
        auto* pin_component = i < (int) existing_pins.size() ? existing_pins[(size_t) i] : nullptr;
        if (pin_component == nullptr)
            continue;

        const auto offset_world = _owner.GetPinOffsetWithinNode (pin, input_row, output_row);
        const juce::Point<int> offset_screen ((int) (offset_world.x * zoom),
                                              (int) (offset_world.y * zoom));
        pin_component->setBounds (offset_screen.x - _owner.kPinSize / 2,
                                  offset_screen.y - _owner.kPinSize / 2,
                                  _owner.kPinSize, _owner.kPinSize);

        // ★ （用户："加载一个带侧链输入的插件看看显示是否正常"）：
        // 这里原来排除了侧链引脚（`&& visual_type != kSidechainAudio`），结果侧链和主输入
        // **用同一个 input_row** → 两个引脚画在同一个坐标上完全重叠，节点高度也只按 1 行算。
        // 侧链本来就是"第 2 个输入"，必须占一行。
        if (pin.kind == PinKind::kInput)
            ++input_row;
        else if (pin.kind == PinKind::kOutput)
            ++output_row;
    }

    const int rows = juce::jmax (input_row, output_row, 1);

    //==========================================================================
    // （用户问题 5）：把该节点真正生效的参数做成可见旋钮。
    // 生效数量规则（与 DSP 一致，见 UtilityNodeProcessor::processBlock）：
    // com  合并：前 input_row 个增益（每个启用输入一个）
    // spl  分频：前 output_row-1 个分频点（n 个输出带需要 n-1 个分频点）
    // 其它：参数表里定义的全部（vol/pan/bal/delay/probe/pitch/a-in/a-out）
    // 未启用的通道**不显示控件**（用户要求）。
    std::vector<NodeParamDef> defs;
    int visible_params = 0;
    if (IsUtilityNodeType (node->type))
    {
        defs = GetNodeParamDefs (node->type);
        visible_params = (int) defs.size();
        if (node->type == MixNodeType::kCombine)
            visible_params = juce::jlimit (0, (int) defs.size(), input_row);
        else if (node->type == MixNodeType::kCrossover)
            visible_params = juce::jlimit (0, (int) defs.size(), output_row - 1);
    }

    // 只有"引脚数变化"才需要重建（参数数量随之变化）；平移/缩放只重排。
    const bool params_changed = (visible_params != (int) _param_widgets.size())
                                || input_row != _params_input_rows
                                || output_row != _params_output_rows;
    if (params_changed)
    {
        _param_widgets.clear();
        // 只删参数控件，保留引脚控件（引脚已在上面按需重建过）。
        for (int i = getNumChildComponents() - 1; i >= 0; --i)
        {
            auto* child = getChildComponent (i);
            if (dynamic_cast<ParamWidget*> (child) != nullptr)
                removeChildComponent (child);
        }
        for (int i = 0; i < visible_params; ++i)
        {
            auto* widget = new ParamWidget (_owner, _node_id, i, defs[(size_t) i]);
            addAndMakeVisible (widget);
            _param_widgets.push_back (widget);
        }
        _params_input_rows = input_row;
        _params_output_rows = output_row;
    }

    // 参数行高（= 旋钮直径）统一走 ParamWidget::GetRowHeightForZoom，
    // 摆放与节点高度用同一个数 —— 旧代码两处各写一遍 26，改成 34 时就会溢出节点。
    const int param_row_h = ParamWidget::GetRowHeightForZoom (zoom);
    const int params_height = (int) _param_widgets.size() * param_row_h
                              + ((_param_widgets.empty()) ? 0 : 6);
    //==========================================================================
    // （用户反馈"刚新建节点时旋钮和文字不显示，要移动节点才出来"）：
    // **先定尺寸、再摆子控件**。
    // 旧顺序是先摆子控件、最后才 setSize —— 而第一次调用时本组件还是 0×0，
    // 于是参数控件被摆成 jmax(20, 0-4) = **20px 宽**：旋钮（34px）被裁掉大半、
    // 数值框整块看不见、参数名画在可视区之外。只有等下一次重新布局
    //（拖动/缩放节点会再触发 UpdatePins）才恢复 —— 正是用户看到的现象。
    //==========================================================================
    // 乐器预览带占的竖直空间（采样器 / 3x Osc / SF2）。
    // 与 paint 里的 GetPreviewBounds() 用同一份高度定义，不会"画在参数旋钮上"。
    const int preview_h_px = (int) ((float) PreviewHeightForType (node->type) * zoom);

    setSize ((int) ((float) _owner.kNodeWidth * zoom),
             (int) ((float) (kHeaderHeight + rows * kPinRowHeight + 6) * zoom)
                 + params_height + preview_h_px);

    // 「选采样…」按钮钉在预览带右下角（只在 kSampler 上存在）。
    if (_pick_button != nullptr)
    {
        const auto band = GetPreviewBounds();
        const int bw = (int) (70.0f * zoom);
        const int bh = (int) (18.0f * zoom);
        _pick_button->setBounds (juce::jmax (band.getX(), band.getRight() - bw),
                                 juce::jmax (band.getY(), band.getBottom() - bh),
                                 juce::jmax (24, bw), juce::jmax (12, bh));
        _pick_button->setVisible (! band.isEmpty());
        UpdatePickButtonState();
    }

    int param_y = (int) ((float) (kHeaderHeight + 10 + rows * kPinRowHeight) * zoom) + 2
                  + preview_h_px;
    for (auto* widget : _param_widgets)
    {
        widget->setBounds (2, param_y, juce::jmax (20, getWidth() - 4), param_row_h);
        widget->LayoutForZoom (zoom);
        param_y += param_row_h;
    }

}

void NodeGraphEditorComponent::NodeComponent::mouseDown (const juce::MouseEvent& event)
{
    // 中键或空格：平移画布。
    if (event.mods.isMiddleButtonDown())
    {
        _owner.StartPanning (event);
        return;
    }

    if (! event.mods.isLeftButtonDown())
    {
        // 右键节点：节点操作菜单（加载插件/打开编辑器/卸载/删除）。
        if (event.mods.isPopupMenu())
            _owner.ShowNodeContextMenu (_node_id);
        return;
    }

    _owner.grabKeyboardFocus();
    _owner._selected_connection = MixConnection();

    // Ctrl/Shift + 点击 = 加选/减选（不启动拖动，避免"想多选却把节点拖走"）。
    const bool additive = event.mods.isCommandDown() || event.mods.isShiftDown();
    if (additive)
    {
        _owner.ToggleNodeSelection (_node_id);
        _owner._dragged_node_id = kInvalidNodeID;
        repaint();
        return;
    }

    if (! _owner.IsNodeSelected (_node_id))
        _owner.SelectOnly (_node_id);

    _owner._dragged_node_id = _node_id;

    const auto* node = _owner._graph.GetNode (_node_id);
    if (node != nullptr)
    {
        // 事件坐标须换算到编辑器本地空间（getScreenPosition 是全局坐标，会偏移窗口位置）。
        const auto editor_local = _owner.getLocalPoint (this, event.position.toFloat());
        const auto pointer_world = _owner.ScreenToWorld (editor_local);
        _owner._node_drag_offset = pointer_world
                                   - juce::Point<float> ((float) node->pos_x, (float) node->pos_y);

        // 批量拖动：记下"按下瞬间"所有选中节点的位置（拖动时统一施加位移）。
        _owner._drag_origin_world = pointer_world;
        _owner._drag_start_positions.clear();
        for (auto id : _owner._selected_node_ids)
            if (const auto* n = _owner._graph.GetNode (id))
                _owner._drag_start_positions[id] = { n->pos_x, n->pos_y };
    }
    repaint();
}

void NodeGraphEditorComponent::NodeComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (_owner._panning)
    {
        _owner.UpdatePanning (event);
        return;
    }
    if (_owner._dragged_node_id != _node_id)
        return;

    // 四方向无边际：不限制节点坐标（可拖到左上负区域）。
    const auto editor_local = _owner.getLocalPoint (this, event.position.toFloat());
    const auto pointer_world = _owner.ScreenToWorld (editor_local);

    // 多选时整组一起走 —— 用按下瞬间的位置快照 + 同一个位移，
    // 避免逐个累加误差（也让"拖到一半再拖回来"能精确回到原位）。
    if (_owner._selected_node_ids.size() > 1 && _owner.IsNodeSelected (_node_id))
    {
        const auto delta = pointer_world - _owner._drag_origin_world;
        for (const auto& entry : _owner._drag_start_positions)
            _owner._graph.SetNodePosition (entry.first,
                                           entry.second.x + (int) std::lround (delta.x),
                                           entry.second.y + (int) std::lround (delta.y));
    }
    else
    {
        const auto world_pos = pointer_world - _owner._node_drag_offset;
        _owner._graph.SetNodePosition (_node_id, (int) world_pos.x, (int) world_pos.y);
    }

    _owner.RefreshNodeLayout();
}

void NodeGraphEditorComponent::NodeComponent::mouseUp (const juce::MouseEvent& event)
{
    ignoreUnused (event);
    if (_owner._dragged_node_id == _node_id)
    {
        _owner._dragged_node_id = kInvalidNodeID;
        // 合并图里拖完节点要立刻写回源图（单轨模式不需要，位置只影响视觉）。
        if (_owner._external_graph != nullptr && _owner._on_external_edit != nullptr)
            _owner._on_external_edit();
    }
    _owner.EndPanning();
    repaint();
}

void NodeGraphEditorComponent::NodeComponent::mouseDoubleClick (const juce::MouseEvent& event)
{
    if (! event.mods.isLeftButtonDown())
        return;

    const auto* node = _owner._graph.GetNode (_node_id);
    if (node == nullptr)
        return;

    // 插件节点 / 广播节点：打开节点操作菜单（设置标签/插件、打开编辑器、卸载、删除）；
    // 其他节点：空配置弹窗（后续接入真实配置）。
    // 内置乐器双击 = 打开图形界面（波形 / ADSR / 循环 + 旋钮）。
    if (node->type == MixNodeType::kSampler
        || node->type == MixNodeType::kOsc3
        || node->type == MixNodeType::kBitInvader
        || node->type == MixNodeType::kSf2)
    {
        _owner.OpenInstrumentWindow (_node_id);
        return;
    }

    if (node->type == MixNodeType::kPluginFX || node->type == MixNodeType::kPluginInstrument
        || node->type == MixNodeType::kBroadcastSender
        || node->type == MixNodeType::kBroadcastReceiver)
    {
        _owner.ShowNodeContextMenu (_node_id);
        return;
    }

    // env 节点双击 = 打开包络编辑器（等价于打开一个自动化曲线编辑器）。
    if (node->type == MixNodeType::kEnv && _owner.OnOpenEnvEditor)
    {
        _owner.OnOpenEnvEditor (_owner._track_id, _node_id);
        return;
    }

    juce::AlertWindow::showMessageBoxAsync (
        juce::MessageBoxIconType::NoIcon, juce::String (u8"节点设置"),
        juce::String (u8"节点 ") + juce::String (_node_id) + " (" + MixNodeTypeName (node->type)
        + ")\nConfiguration UI will be available in a later round.");
}

//==============================================================================
// PinComponent
//==============================================================================
NodeGraphEditorComponent::PinComponent::PinComponent (NodeGraphEditorComponent& owner,
                                                     const MixPin& pin)
    : _owner (owner), _pin (pin)
{
}

void NodeGraphEditorComponent::PinComponent::paint (juce::Graphics& g)
{
    const auto bounds = getLocalBounds().toFloat();
    const bool is_midi = _pin.data_type == PinDataType::kMidi;

    if (is_midi)
    {
        // MIDI：紫色方块。
        g.setColour (kMidiPinColour);
        g.fillRect (bounds);
    }
    else if (_pin.visual_type == PinVisualType::kSidechainAudio)
    {
        // 侧链：空心圆。
        g.setColour (kPinColour);
        g.drawEllipse (bounds, 2.0f);
    }
    else
    {
        // 主音频：实心圆。
        g.setColour (kPinColour);
        g.fillEllipse (bounds);
    }
}

void NodeGraphEditorComponent::PinComponent::mouseDown (const juce::MouseEvent& event)
{
    if (event.mods.isMiddleButtonDown())
    {
        _owner.StartPanning (event);
        return;
    }
    if (! event.mods.isLeftButtonDown())
        return;

    _owner.grabKeyboardFocus();
    // 事件坐标须换算到编辑器本地空间（getScreenPosition 是全局坐标，会偏移窗口位置）。
    const auto editor_local = _owner.getLocalPoint (this, event.position.toFloat());
    _owner.StartPinDrag (_pin.id, _owner.ScreenToWorld (editor_local));
}

void NodeGraphEditorComponent::PinComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (_owner._panning)
    {
        _owner.UpdatePanning (event);
        return;
    }
    const auto editor_local = _owner.getLocalPoint (this, event.position.toFloat());
    _owner.UpdatePinDrag (_owner.ScreenToWorld (editor_local));
}

void NodeGraphEditorComponent::PinComponent::mouseUp (const juce::MouseEvent& event)
{
    const auto editor_local = _owner.getLocalPoint (this, event.position.toFloat());
    _owner.EndPinDrag (_owner.ScreenToWorld (editor_local));
}

//==============================================================================
// 广播
//==============================================================================
void NodeGraphEditorComponent::SetSenderBroadcastLabel (MixNodeID node_id)
{
    const auto* node = _graph.GetNode (node_id);
    if (node == nullptr)
        return;

    auto* dialog = new juce::AlertWindow (juce::String (u8"广播标签"),
                                          juce::String (u8"输入广播标签（全工程唯一）："),
                                          juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("label", node->broadcast_label);
    dialog->addButton (u8"确定", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (u8"取消", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([this, node_id, dialog] (int result)
                                             {
                                                 if (result == 1)
                                                 {
                                                     const juce::String label =
                                                         dialog->getTextEditorContents ("label").trim();
                                                     _graph.SetNodeBroadcastLabel (node_id, label);
                                                     SyncToEngine();
                                                     RefreshNodeLayout();
                                                     if (label.isNotEmpty())
                                                     {
                                                         BroadcastSourceInfo info;
                                                         if (! _engine.GetMixEngine()
                                                                  .GetBroadcastRegistry()
                                                                  .GetSource (label, info))
                                                             SetStatus (MixError::BroadcastSourceMissing (
                                                                         label).message,
                                                                        true);
                                                     }
                                                 }
                                                 delete dialog;
                                             });
    dialog->enterModalState (true, callback, false);
}

void NodeGraphEditorComponent::PaintBroadcastInspector (juce::Graphics& g)
{
    const auto* node = _graph.GetNode (_selected_node_id);
    if (node == nullptr || node->type != MixNodeType::kBroadcastReceiver)
        return;

    const juce::Rectangle<int> inspector (6, getHeight() - 44, getWidth() - 12, 38);
    g.setColour (august::ui::Theme::Current().control_bg);
    g.fillRect (inspector);
    g.setColour (august::ui::Theme::Current().grid_line);
    g.drawRect (inspector);

    BroadcastSourceInfo source_info;
    const bool has_source = node->broadcast_label.isNotEmpty()
                            && _engine.GetMixEngine().GetBroadcastRegistry()
                                   .GetSource (node->broadcast_label, source_info);

    // （用户截图 2）：不显示 "Receiver label=… source: …" 这类
    // 内部连线诊断文字；只用一个短色条表示"源是否连上"。
    g.setColour (has_source ? august::ui::Theme::Current().accent.withAlpha (0.7f)
                            : august::ui::Theme::Current().danger);
    g.fillRect (inspector.reduced (6, 4).removeFromLeft (4).reduced (0, 2));
}

void NodeGraphEditorComponent::LocateBroadcastSource (MixNodeID receiver_node_id)
{
    const auto* node = _graph.GetNode (receiver_node_id);
    if (node == nullptr || node->type != MixNodeType::kBroadcastReceiver
        || node->broadcast_label.isEmpty())
        return;

    BroadcastSourceInfo source_info;
    if (! _engine.GetMixEngine().GetBroadcastRegistry().GetSource (node->broadcast_label,
                                                                   source_info))
        return;

    // 源在同轨道：平移画布使源节点居中。
    if (source_info.source_track_id == _track_id)
    {
        const auto* source_node = _graph.GetNode (source_info.source_node_id);
        if (source_node != nullptr)
        {
            const auto world = juce::Point<float> ((float) source_node->pos_x,
                                                   (float) source_node->pos_y);
            const auto screen = WorldToScreen (world);
            _pan = juce::Point<float> ((float) getWidth() / 2.0f - screen.x + _pan.x,
                                       (float) getHeight() / 2.0f - screen.y + _pan.y);
            _zoom = juce::jmax (_zoom, 1.0);
            RefreshNodeLayout();
            SetStatus (juce::String (u8"已定位到发送节点"), false);
        }
        return;
    }

    // 源在另一轨道：回调打开该轨道的节点图窗口。
    if (OnLocateSourceTrack)
    {
        // （**崩溃修复**）：先 SetStatus，**然后**才调回调。
        // 这个回调在 MainComponent 里是 OpenNodeGraph(另一轨) —— 它会
        // `_node_graph_window.reset()` 再新建，也就是**同步销毁 this 所在的
        // 整个窗口**。旧代码把 SetStatus 放在回调之后，等价于在已释放的
        // this 上调用成员函数（use-after-free）。
        // 现在回调是函数里最后一条语句，返回前不再触碰任何成员。
        SetStatus (juce::String (u8"Opening Track ") + juce::String (source_info.source_track_id)
                   + juce::String (u8" node graph (source)"), false);
        OnLocateSourceTrack (source_info.source_track_id);
    }
}

bool NodeGraphEditorComponent::IsReceiverSourceMissing (MixNodeID node_id) const
{
    const auto* node = _graph.GetNode (node_id);
    if (node == nullptr || node->type != MixNodeType::kBroadcastReceiver
        || node->broadcast_label.isEmpty())
        return false;

    BroadcastSourceInfo source_info;
    return ! _engine.GetMixEngine().GetBroadcastRegistry().GetSource (node->broadcast_label,
                                                                      source_info);
}

} // namespace august
