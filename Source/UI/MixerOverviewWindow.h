#pragma once

#include "../Model/ProjectModel.h"
#include "Theme.h"
#include "../Mix/NodeGraphModel.h"
#include "../Mix/MixModels.h"
#include "ManualButton.h"

#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace august
{

class AudioEngine;
class NodeGraphEditorComponent;

//==============================================================================
// MixerOverviewComponent —— 第 104 轮（用户："做一个大的混音界面"）。
//
// 第 145 轮（用户："总览升级为可操作，就像普通轨道的混音界面一样"）：
// 从"只读拓扑图"升级成**可操作的调音台**，内部两个视图（顶部 32px 工具条切换）：
//
//   · 通道条（默认）：横向滚动的通道条列表。每条轨道一条（104 宽），
//     自顶向下 = 轨道色条 + 轨名 / 4 个插入槽（点一下打开该轨节点图）/
//     声像 / 推子 + 电平表 + dB 读数 / M·S / 输出目标。末尾是主输出条。
//   · 路由拓扑：**完全保留**第 104~111 轮的绘制与布局逻辑（节点/连线/广播虚线/
//     MasterBus 钉右边缘），数据与通道条视图共用同一份 _nodes/_edges。
//
// 拓扑视图的历史说明（第 104 轮原文）：
//   · MasterBus 永远在最右；
//   · 所有组、所有轨道（含 pattern 内嵌套轨）的所有节点都显示；
//   · 轨道输出与目标组/MasterBus 直接相连成链；
//   · 分层 = 信号流最长路径（迭代松弛，环安全）。
//==============================================================================
class MixerOverviewComponent final : public juce::Component,
                                     private juce::Timer,
                                     public juce::SettableTooltipClient
{
public:
    // 第 145 轮：两个视图（工具条上的一对单选按钮）。
    enum class View
    {
        kStrips = 0,     // 通道条
        kTopology = 1    // 路由拓扑
    };

    // 第 145 轮：后两个参数是电平来源（线性峰值 0..1）。
    // 不传时自动从宿主 MainComponent 的 MixEngine 取（见 .cpp 的 ResolveEngine）；
    // 离屏探针/测试可以注入固定值，不依赖宿主窗口。
    MixerOverviewComponent (ProjectModel& model,
                            std::function<void (int owner_id)> on_open_graph,
                            // 第 107 轮（用户："混音台里可以右键打开那个插件界面"）：
                            // (所属图 id, 节点 id) -> 打开该节点的插件编辑器。
                            std::function<void (int owner_id, MixNodeID node_id)> on_open_plugin = {},
                            std::function<float (int track_id)> track_peak_provider = {},
                            std::function<float()> master_peak_provider = {},
                            // 第 151 轮：总览内直接改图（增删/移动/连线/路由）后的引擎同步回调。
                            // 宿主传 AudioEngine::SyncTrackToMixGraph(owner)。不传时只改模型，
                            // 下次宿主重建快照才生效（离屏探针不需要引擎）。
                            std::function<void (int owner_id)> on_graph_edited = {},
                            // 第 152 轮：宿主注入引擎，仅用于"打开插件界面"等需要引擎的入口；
                            // 路由页的编辑同步仍走 on_graph_edited（离屏探针可不传）。
                            AudioEngine* engine = nullptr);
    ~MixerOverviewComponent() override;

    void paint (juce::Graphics& g) override;
    void resized() override;
    // 第 145 轮：电平表只在可见时跑 30Hz 定时器（关窗就停，不白烧 CPU）。
    void visibilityChanged() override;
    void parentHierarchyChanged() override;
    void timerCallback() override;

    // 第 145 轮：视图切换（工具条按钮与调试入口共用）。
    void SetView (View view);
    View GetView() const noexcept { return _view; }
    // 第 145 轮：让定时器跟随"窗口是否真的显示"（窗口自身 visibilityChanged 里调）。
    void RefreshTimerState() { UpdateTimerState(); }

    // 第 104 轮诊断（探针用）：拓扑概要 —— 节点/连线数量、master 是否最右、
    // 有无"轨 -> 组 -> Master"链。
    juce::String DebugTopologyInfo() const;
    // 第 157 轮：逐节点 / 逐连线的文本快照（诊断"轨道直接到设备"这类路由问题）。
    juce::String DebugTopologyDump() const;
    // 跨图路由虚线（R 页）数量，0 表示"轨道看起来直连设备"的回归。
    int DebugExternalRouteCount() const;
    void mouseMove (const juce::MouseEvent& event) override;
    void mouseDown (const juce::MouseEvent& event) override;
    void mouseDrag (const juce::MouseEvent& event) override;
    void mouseUp (const juce::MouseEvent& event) override;
    // 第 106 轮（用户："让混音台可以用水平滚动事件和竖直滚动事件滚动"）：
    // 现在滚的是**当前视图**的滚动容器；当前视图不需要这个方向的滚动时
    // （例如通道条不纵向滚），退回外层窗口 Viewport —— 第 106 轮探针的行为不变。
    void mouseWheelMove (const juce::MouseEvent& event,
                         const juce::MouseWheelDetails& wheel) override;
    // 第 106 轮诊断（探针用）：按给定增量走一次滚轮处理，返回滚动后的视口位置。
    juce::Point<int> DebugWheel (float delta_x, float delta_y, bool shift);
    // 第 107 轮诊断（Round107Probe 用）：
    //   · 连线着色统计 "edges=N colours=M owner_edges=K"（colours = 不同源色数量）；
    //   · 第一个非 master 节点的中心点与所属图（右键开插件那条路径要靠坐标命中）。
    juce::String DebugColourInfo() const;
    struct DebugNodePoint
    {
        bool valid = false;
        int owner = 0;
        int x = 0;
        int y = 0;
        juce::String detail;
    };
    // 第 145 轮：返回值已换算成**组件坐标系**（拓扑画布在内部视口里，
    // 坐标要加上工具条高度）。探针把它喂给 mouseDown 仍然能命中同一个节点。
    DebugNodePoint DebugFirstNodePointAndOwner() const;
    // 第 145 轮诊断（探针用）：通道条概要
    //   "strips=N tracks=id:name:db:pan:M S ..."。master 用 id=0 表示。
    juce::String DebugStripInfo() const;
    // 第 151 轮诊断（探针用）：直接驱动拓扑编辑动作，验证"新建/删除/连线"。
    void DebugAddTopologyNode (int owner, MixNodeType type, juce::Point<float> canvas_pos)
    {
        AddTopologyNode (owner, type, canvas_pos);
    }
    void DebugDeleteTopologyNode (int index) { DeleteTopologyNode (index); }
    juce::String DebugTopologyCounts() const;
    // 第 152 轮诊断：路由页是否用了 R 编辑器本体 + 合并图规模。
    juce::String DebugRouteEditorInfo() const;
    bool DebugRouteEditorHitNode (int owner, MixNodeID node_id) const;
    // 第 152 轮：驱动 R 编辑器改合并图里的一个参数（走真实 ApplyNodeParamValue + 回写）。
    void DebugRouteEditorSetParam (int owner, MixNodeID source_id, int index, double value);
    double DebugMergedParam (MixNodeID node_id, int index) const;
    juce::String DebugRouteNodeBounds() const;
    juce::Component* DebugRouteEditorComponent() const noexcept;
    // 合并布局断言：每列 x 唯一、同列节点纵向间距足够（不重叠）。
    juce::String DebugMergedLayout() const;
    // 第 155 轮：能解析出两端引脚坐标的连线数（= 画得出来的连线数）。
    int DebugMergedResolvedWires() const;
    void DebugRefreshRouteEditor();

private:
    //--------------------------------------------------------------------------
    // 第 145 轮：数据与绘制（拓扑，原样保留）
    //--------------------------------------------------------------------------
    struct Node
    {
        int owner = 0;              // 所属图（轨道 id / 组 id；master 合成节点 owner = -1）
        MixNodeID id = kInvalidNodeID;
        juce::String title;         // 节点标题（插件名/类型缩写）
        juce::String owner_name;    // 所属轨道/组名
        MixNodeType type = MixNodeType::kAudioIn;
        int layer = 0;
        juce::Rectangle<float> bounds;
        bool master = false;
        // 第 107 轮：所属轨道/组的颜色 —— 连线按**源节点**的这个色画。
        juce::Colour tint { 0xff8090a0 };
    };
    struct Edge
    {
        int from = -1;
        int to = -1;
        bool dashed = false;        // 广播发送 -> 接收
        juce::String label;         // "pre" 抽头标注
    };

    //--------------------------------------------------------------------------
    // 第 145 轮：通道条 / 拓扑画布（定义在 .cpp，避免头文件拖进 Slider 等实现细节）
    //--------------------------------------------------------------------------
    class ChannelStrip;
    class TopologyCanvas;

    void rebuild();
    // 结构刷新（轨道增删/顺序/改名/换色）+ 控件回填。永远走 callAsync 排队。
    void ScheduleRefresh();
    void RefreshStrips();
    void LayoutStrips();
    void UpdateMeters();
    // 拓扑画布（内部视口里那块），与组件坐标互相换算。
    void paintTopology (juce::Graphics& g);
    void mouseMoveTopology (const juce::MouseEvent& event);
    void mouseDownTopology (const juce::MouseEvent& event);
    // 第 151 轮：拓扑视图 = 可编辑节点图（拖节点 / 拖引脚连线 / 右键菜单）。
    void mouseDragTopology (const juce::MouseEvent& event);
    void mouseUpTopology (const juce::MouseEvent& event);
    bool keyPressed (const juce::KeyPress& key) override;
    void ShowTopologyNodeMenu (int node_index, juce::Point<float> canvas_pos);
    void ShowTopologyParamMenu (int owner, MixNodeID node_id);
    // 第 152 轮：把所有源图的节点/连线合并进一张图，喂给 R 编辑器本体。
    void RebuildMergedGraph();
    // 编辑后按 node_id -> owner 回写各自源图（节点全字段 + 连线）。
    void CommitMergedGraph();
    NodeGraphModel& GetModelGraph (int owner);
    void ApplyTopologyParam (int owner, MixNodeID node_id, int idx,
                             const NodeParamDef& def, double value);
    void ShowTopologyBlankMenu (juce::Point<float> canvas_pos);
    void AddTopologyNode (int owner, MixNodeType type, juce::Point<float> canvas_pos);
    void DeleteTopologyNode (int node_index);
    // 命中节点上的引脚（左=输入，右=输出）。返回 node 下标与引脚序号。
    bool HitTestPin (juce::Point<float> pos, int& node_index, bool& is_output,
                     MixPinID& pin) const;
    void NotifyGraphEdited (int owner);
    juce::Rectangle<float> EffectiveBounds (int node_index) const;
    juce::String NodeLabel (const Node& n) const;
    juce::Colour TypeColour (MixNodeType type) const;
    juce::Colour OwnerColour (int owner) const;
    juce::Point<int> CanvasToComponent (juce::Point<float> canvas_point) const;
    juce::Point<float> ComponentToCanvas (juce::Point<float> component_point) const;
    // 把视图坐标钉回所属图的模型坐标（拖动结束后调用）。
    void CommitNodePosition (int node_index, juce::Point<float> canvas_pos);

    juce::Viewport* ActiveViewport() noexcept;
    // 返回真正被滚动的那个 Viewport（滚动量被夹住时退回外层）。
    juce::Viewport* ScrollWheel (const juce::MouseWheelDetails& wheel, bool shift);

    // 第 145 轮：电平（线性 0..1）。优先用注入的 provider，否则问宿主引擎。
    float PeakOfTrack (int track_id) const;
    float PeakOfMaster() const;
    class MixEngine* ResolveEngine() const;
    void OpenGraphOf (int owner) const;

    ProjectModel& _model;
    std::function<void (int)> _on_open_graph;
    std::function<void (int, MixNodeID)> _on_open_plugin;
    std::function<float (int)> _track_peak_provider;
    std::function<float()> _master_peak_provider;
    std::function<void (int)> _on_graph_edited;

    //---- 拓扑数据（两个视图共用）----
    std::vector<Node> _nodes;
    std::vector<Edge> _edges;
    std::map<std::pair<int, MixNodeID>, int> _index;   // (owner, node) -> 下标
    int _hover_node = -1;
    juce::uint32 _topology_signature = 0;
    // 第 151 轮：编辑手势状态。
    int _selected_node = -1;
    int _drag_node = -1;
    juce::Point<float> _drag_offset;
    bool _dragging_pin = false;
    MixPinID _pin_from {};
    juce::Point<float> _pin_cursor;
    // 手动拖动后的画布坐标（拓扑是"多图合并视图"，自动布局会重算；
    // 这里记住用户钉住的位置，直到节点被删或工程重载）。
    std::map<std::pair<int, MixNodeID>, juce::Point<float>> _manual_positions;

    // 第 152 轮：路由页复用 R 编辑器本体（同一套节点卡片/旋钮/连线/缩放平移）。
    AudioEngine* _engine_ptr = nullptr;
    std::unique_ptr<NodeGraphModel> _merged_graph;
    std::unique_ptr<NodeGraphEditorComponent> _route_editor;
    // 合并图 node_id -> (源图 owner, 源 node_id)。跨图 ID 可能撞号，必须显式映射！
    struct MergedKey { int owner = 0; MixNodeID source_id = kInvalidNodeID; };
    std::map<MixNodeID, MergedKey> _merged_map;
    std::map<std::pair<int, MixNodeID>, MixNodeID> _source_to_merged;
    juce::uint32 _merged_signature = 0;

    //---- 第 145 轮：视图 / 通道条 ----
    View _view = View::kStrips;
    juce::TextButton _strips_button { juce::String (u8"通道条") };
    juce::TextButton _topology_button { juce::String (u8"路由拓扑") };

    juce::Viewport _strip_viewport;
    juce::Component _strip_host;
    std::vector<std::unique_ptr<ChannelStrip>> _strips;
    std::vector<int> _strip_track_ids;      // 结构签名（顺序敏感）

    juce::Viewport _topology_viewport;
    std::unique_ptr<TopologyCanvas> _canvas;

    int _tick = 0;
    bool _refresh_pending = false;
    // 宿主组件缓存（取 MixEngine 用；析构自动置空）。
    mutable juce::Component::SafePointer<juce::Component> _host;

    void UpdateViewButtons();
    void UpdateTimerState();

    static constexpr int kToolbarHeight = 32;

    static constexpr int kNodeWidth = 128;
    static constexpr int kNodeHeight = 40;
    static constexpr int kColGap = 56;
    static constexpr int kRowGap = 10;
    static constexpr int kMargin = 24;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MixerOverviewComponent)
};

//==============================================================================
// MixerOverviewWindow：DocumentWindow 壳（与其它工具窗口同款）。
// 内容 = Viewport 包住总览组件（第 145 轮：内容尺寸跟随视口，两侧滚动条只在
// 内容真的超出时才出现；拓扑视图的滚动由组件内部的画布视口负责）。
//==============================================================================
class MixerOverviewWindow final : public juce::DocumentWindow
{
public:
    MixerOverviewWindow (ProjectModel& model, std::function<void (int)> on_open_graph,
                         std::function<void (int, MixNodeID)> on_open_plugin = {},
                         std::function<void (int)> on_graph_edited = {},
                         AudioEngine* engine = nullptr)
        : juce::DocumentWindow (u8"混音总览 · August",
                                august::ui::Theme::GetWindowBackground(),
                                juce::DocumentWindow::allButtons),
          _content (model, std::move (on_open_graph), std::move (on_open_plugin),
                    {}, {}, std::move (on_graph_edited), engine)
    {
        setUsingNativeTitleBar (false);
        _viewport.addAndMakeVisible (_manual_button);   // 第 122 轮：「书」→ 说明书 §19B
        _viewport.setViewedComponent (&_content, false);
        _viewport.setScrollBarsShown (true, true);
        setContentNonOwned (&_viewport, juce::dontSendNotification);
        setResizable (true, false);
        setResizeLimits (640, 360, 8192, 8192);
        _content.setSize (1100, 640);
        setOpaque (true);
    }

    void closeButtonPressed() override
    {
        setVisible (false);   // 单例复用：只隐藏，不销毁
    }

    // 第 145 轮：内容永远铺满视口（工具条钉在顶上、通道条按视口高度伸展）。
    // 探针手动把内容调大时不会被改回来 —— 那条路径要靠外层 Viewport 滚动。
    void resized() override
    {
        juce::DocumentWindow::resized();
        const int w = juce::jmax (1, _viewport.getWidth());
        const int h = juce::jmax (1, _viewport.getHeight());
        if (_content.getWidth() != w || _content.getHeight() != h)
            _content.setSize (w, h);
    }

    void visibilityChanged() override
    {
        juce::DocumentWindow::visibilityChanged();
        // 子组件的 visibilityChanged 不会因为父窗口显示而触发 —— 电平表定时器
        // 由窗口这一层负责开/关。
        _content.RefreshTimerState();
    }

    MixerOverviewComponent& getContent() noexcept { return _content; }

private:
    MixerOverviewComponent _content;
    juce::Viewport _viewport;
    // 第 122 轮：按钮挂在 Viewport 上（不是被滚动的总览组件），滚动时不会跟着跑。
    august::ui::ManualButton _manual_button { juce::String (u8"19B. 总览"), true };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MixerOverviewWindow)
};

} // namespace august
