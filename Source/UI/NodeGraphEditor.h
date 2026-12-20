#pragma once

#include <JuceHeader.h>
#include "Model/ProjectModel.h"
#include "Mix/MixModels.h"
#include "Mix/NodeGraphModel.h"
#include "AugustKnob.h"
#include "ManualButton.h"   // 第 79 轮：右上角「书」按钮
#include "Theme.h"          // 第 144 轮：头文件里的框选绘制要取强调色
#include <set>
#include <vector>

namespace august::ui { class ScopedBusyOverlay; }

namespace august {

class AudioEngine;

//==============================================================================
// 节点图编辑器顶层窗口（轨道路由窗口）：点击关闭按钮时延迟销毁
// （与 PianoRollWindow 相同的安全模式，避免在自身回调中删除自身）。
class NodeGraphWindow final : public juce::DocumentWindow
{
public:
    NodeGraphWindow (std::function<void()> on_closed);
    void closeButtonPressed() override;

private:
    std::function<void()> _on_closed;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NodeGraphWindow)
};

//==============================================================================
// 节点图编辑器（第 2 轮：节点图编辑器 UI 基础）。
// - 画布：滚轮缩放（以鼠标位置为中心）、空格/中键拖拽平移。
// - 节点：按类型着色/标题/引脚位置；左键拖拽移动；双击打开配置（本轮为空弹窗）。
// - 引脚：主音频实心圆、侧链空心圆（节点上方）、MIDI 紫色方块；拖拽引脚创建连线。
// - 连线：拖拽时虚线临时线，松手按数据类型校验；失败红色闪烁 + 状态栏错误；
//   成功写入模型并同步引擎（SyncTrackToMixGraph）；选中连线按 Delete 删除。
// - 所有编辑直接作用于模型（NodeGraphModel），关闭再打开同一轨道状态保留。
class NodeGraphEditorComponent final : public juce::Component,
                                       public juce::FileDragAndDropTarget,
                                       private juce::Timer
{
public:
    NodeGraphEditorComponent (ProjectModel& model, AudioEngine& engine, int track_id,
                              // 第 152 轮：总览路由页复用本编辑器 —— 传入"外部合并图"。
                              // 为空 = 原来的单轨模式（行为完全不变）。
                              NodeGraphModel* external_graph = nullptr,
                              // 外部图被编辑后的回调（宿主负责按 node_id 反查 owner 回写源图）。
                              std::function<void()> on_external_edit = {},
                              // node_id -> 所属源图 owner（推子镜像/路由写回要用）。
                              std::function<int (MixNodeID)> node_owner = {});
    ~NodeGraphEditorComponent() override;

    // 插件节点双击回调（MainComponent 注入：打开插件原生编辑器）。
    std::function<void (int track_id, MixNodeID node_id)> OnOpenPluginEditor;
    // 第 13 轮：env 节点双击回调（MainComponent 注入：打开包络编辑器）。
    std::function<void (int track_id, MixNodeID node_id)> OnOpenEnvEditor;
    // 广播源定位（第 4 轮）：源在另一轨道时由 MainComponent 打开该轨道的节点图窗口。
    std::function<void (int track_id)> OnLocateSourceTrack;

    //==========================================================================
    // 第 154 轮（用户："把编组和宏放到工具里。把总览放到那个分割线上面"）：
    // 右键菜单里的三个"窗口入口"由 MainComponent 注入 —— 编辑器只持有模型/引擎，
    // 这些窗口归主窗口管（单例、快捷键、关闭回收都在那边）。
    // 未注入时菜单项仍然可见，点了不做任何事（离屏探针/嵌入式用例）。
    //==========================================================================
    std::function<void()> OnOpenGroupManager;
    std::function<void()> OnOpenMacros;
    std::function<void()> OnOpenOverview;
    // 第 169 轮：内置乐器 / SF2 预置浏览器交给主窗口接进标签页（窗口壳由主窗口托管）。
    std::function<void (const juce::String& type, const juce::String& title,
                        std::unique_ptr<juce::DocumentWindow> window,
                        const juce::String& home, bool stretch)> OnDockOwnedWindow;

    // 第 58 轮（配合“插件库”：主窗口双击插件时调用）：
    // 把某个插件**直接加进本轨的节点图**，自动判断乐器/效果。
    void AddPluginByPath (const juce::File& plugin_file);
    // 第 78 轮：一个 .vst3 包里可能有几百个插件（lsp-plugins = 198），
    // 界面上点的是哪一个必须传进来，否则装进去的是包里第一个（甚至类型都判错）。
    void AddPluginByPath (const juce::File& plugin_file,
                          const juce::String& preferred_plugin_name);

    // 第 157 轮（总览 R 页）：跨图路由不是模型里的连线（输出节点只有输入脚），
    // 由外部注入"源节点 → 目标组 GroupIn 节点"的虚线对，画在节点卡之间。
    void SetExternalRouteProvider (
        std::function<std::vector<std::pair<MixNodeID, MixNodeID>>()> provider)
    {
        _external_routes = std::move (provider);
    }
    int CountExternalRoutesForTest() const
    {
        return _external_routes != nullptr ? (int) _external_routes().size() : -1;
    }

    // 第 170 轮探针：走与菜单项完全相同的 SF2 默认创建路径。
    void DebugAddDefaultSf2Node (juce::Point<float> world_pos);
    void DebugOpenSf2Browser (MixNodeID node_id);

    // 第 134 轮：探针用 —— 走**真实**的 CreatePluginNode 路径（不加载插件文件），
    // 用来断言"新建 VST 节点默认接到本轨默认 Fader"。
    MixNodeID DebugCreatePluginNode (MixNodeType type, juce::Point<float> pos)
    {
        return CreatePluginNode (type, pos);
    }

    // 第 136 轮探针用：选中一个节点 / 手动同步到引擎（跨窗口剪贴板回归要用）。
    void SelectNodeForTest (MixNodeID id)
    {
        _selected_node_ids.clear();
        _selected_node_ids.insert (id);
        _selected_node_id = id;
    }
    void SyncToEngineForTest() { SyncToEngine(); }
    // 第 145 轮探针用：按信号流自动排版（截图里节点必须按真实链路从左到右，
    // 否则"按 id 顺序摆"会排出与连线不一致的假象）。
    void DebugArrangeNodes() { ArrangeNodes(); }
    // 第 152 轮：外部合并图被重建后，让编辑器重建节点组件（总览路由页用）。
    void RefreshNodeLayoutForTest() { RefreshNodeLayout(); }
    // 第 155 轮探针用：有多少条连线能**查到两端的引脚世界坐标**。
    // 这是"连线画得出来"的充要条件 —— 第 152 轮的合并图因为引脚 ID 没改写，
    // 模型里连线齐全但两端都解析成 (0,0)，画出来是零长度曲线（用户看到的是"没连线"）。
    int CountResolvedConnectionsForTest() const
    {
        int resolved = 0;
        for (const auto& conn : _graph.GetConnections())
        {
            bool has_src = false, has_dst = false;
            for (const auto& layout : _pin_layouts)
            {
                if (layout.id == conn.source) has_src = true;
                if (layout.id == conn.dest)   has_dst = true;
            }
            if (has_src && has_dst)
                ++resolved;
        }
        return resolved;
    }

    void resized() override;
    void paint (juce::Graphics& g) override;
    void mouseDown (const juce::MouseEvent& event) override;
    void mouseDrag (const juce::MouseEvent& event) override;
    void mouseUp (const juce::MouseEvent& event) override;
    void mouseWheelMove (const juce::MouseEvent& event,
                         const juce::MouseWheelDetails& wheel) override;
    bool keyPressed (const juce::KeyPress& key) override;

    // 第 80 轮：开始框选（mouseDown 与测试入口共用；世界坐标）。
    void StartMarquee (juce::Point<float> start_world);

    // 第 19 轮（用户问题 5）：节点上的参数旋钮被拖动时调用——记录到"最近控件"，
    // 让自动化片段可以右键快捷绑定这个参数（与插件参数同一套机制）。
    void NotifyNodeParamChanged (MixNodeID node_id, int param_index);

    //==========================================================================
    // 第 52 轮（用户反馈"录制自动化时旋钮一直被自动化片段控制"）：
    // 节点图里的参数旋钮才是用户真正拧的地方（插件参数都长在这），
    // 但它既没有"让自动化让位"，也没有"写控制点"。这三个回调补上：
    //   · TouchBegin/End —— 拖动开始/结束（MainComponent 转成手动遮挡）；
    //   · Edited         —— 值真的变了（MainComponent 在开着"写自动化"时写控制点）。
    //==========================================================================
    std::function<void (MixNodeID, int)> OnParamTouchBegin;
    std::function<void (MixNodeID, int)> OnParamTouchEnd;
    std::function<void (MixNodeID, int)> OnParamEdited;
    void NotifyParamTouchBegin (MixNodeID node_id, int param_index);
    void NotifyParamTouchEnd (MixNodeID node_id, int param_index);
    void NotifyParamEdited (MixNodeID node_id, int param_index);

    // 第 39 轮（测试用）：读某个节点参数旋钮**当前显示的值**（验证双向同步）。
    double GetNodeParamKnobValueForTest (MixNodeID node_id, int param_index) const;

    // 第 39 轮：节点参数改动的统一入口 —— 推子节点（kFader）额外把值镜像进轨道模型
    //（否则"在节点上调完就被引擎覆盖回去"，用户反馈的"调整没有映射到内部"）。
    void ApplyNodeParamValue (MixNodeID node_id, int param_index, double value);
    // 第 39 轮：把轨道 volume/pan 刷到推子节点的旋钮上（30Hz 定时器调用；也供测试直接调）。
    void RefreshFaderParamsFromModel();

    // 第 37 轮（测试用）：取某个节点的组件，用于离屏绘制验证"推子模块看得见"。
    // 返回 juce::Component*（而不是 NodeComponent*）—— 后者是私有嵌套类，不泄漏给测试。
    juce::Component* GetNodeComponentForTest (MixNodeID node_id) const noexcept;

    //==========================================================================
    // 第 22 轮（用户要求）：**把 .vst3 直接拖进节点图窗口** = 就地新建插件节点并加载。
    // 同样走外部文件拖放（juce::FileDragAndDropTarget），因此从 Windows 资源管理器
    // 拖 .vst3 进来也有效。节点类型（乐器 / 效果器）由插件自己的
    // PluginDescription::isInstrument 决定，而不是让用户先选菜单。
    //==========================================================================
    //==========================================================================
    // 第 76 轮（用户："让我可以 ctrl 加框选多个节点，移动它们，或复制，或保存为节点预设"）
    //==========================================================================
    // 只选这一个（清空其他）。
    void SelectOnly (MixNodeID node_id);
    // 框选：把世界矩形内的节点加入选择（add=false 时先清空）。
    void SelectNodesInRect (juce::Rectangle<float> world_rect, bool add);
    // 当前选中集合（主选中 = _selected_node_id，见 SelectOnly）。
    const std::set<MixNodeID>& GetSelectedNodeIds() const noexcept { return _selected_node_ids; }
    // 把选中节点存成预设（不给名字就自动生成）。
    void SaveSelectionAsPreset (const juce::String& preset_name = juce::String());
    // 复制/粘贴/删除（键盘 Ctrl+C/V、Delete 走的就是这三个；脚本与测试直接用）。
    void CopySelectedNodes();
    void PasteCopiedNodes();
    void DeleteSelectedNodes();
    // 插入一个预设文件到指定世界坐标。
    void InsertPresetFile (const juce::File& file, juce::Point<float> world_pos);

    //==========================================================================
    // 测试用（第 80 轮）：框选框提示的回归入口。
    // 用户在 r80 报"节点图框选没有框选框提示" —— 真因是覆盖层用 addChildComponent
    // 加进来（默认不可见）且被后添加的节点压在下面；这两个入口把"开始框选"和
    // "覆盖层现在可不可见"暴露出来，好让回归测试能在没有真实鼠标的条件下断言。
    void TestBeginMarquee (juce::Point<float> screen_pos);
    bool TestIsMarqueeOverlayVisible() const noexcept;

    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void fileDragEnter (const juce::StringArray& files, int x, int y) override;
    void fileDragMove (const juce::StringArray& files, int x, int y) override;
    void fileDragExit (const juce::StringArray& files) override;
    void filesDropped (const juce::StringArray& files, int x, int y) override;

private:
    //==============================================================================
    // 单节点 UI：标题 + 引脚（PinComponent 子组件），左键拖拽移动，双击打开配置。
    class NodeComponent final : public juce::Component
    {
    public:
        NodeComponent (NodeGraphEditorComponent& owner, MixNodeID node_id);
        void paint (juce::Graphics& g) override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
        void mouseUp (const juce::MouseEvent& event) override;
        void mouseDoubleClick (const juce::MouseEvent& event) override;
        void SetSelected (bool selected) noexcept { _selected = selected; repaint(); }
        MixNodeID GetNodeId() const noexcept { return _node_id; }
        // 同步引脚/参数子组件并计算节点尺寸（缩放后屏幕像素）。
        void UpdatePins();
        // 第 39 轮：推子节点 —— 把轨道的 volume/pan 刷到自己的两个旋钮上
        //（"在轨道头调音量 → 节点图上的推子跟着动"，用户反馈的另一个方向）。
        void SyncFaderParamsFromModel();
        // 第 39 轮：某个参数旋钮当前显示的值（没有该参数返回 NAN）。
        double GetParamKnobValue (int param_index) const;
        // 第 154 轮：乐器节点的图形预览带高度（世界坐标像素；0 = 该类型没有预览）。
        static int PreviewHeightForType (MixNodeType type) noexcept;
        // 预览带的组件内矩形（屏幕像素，随缩放）。
        juce::Rectangle<int> GetPreviewBounds() const;
        // 第 154 轮：采样器节点卡上的「选采样…」按钮（悬停提示 + 缺样时高亮）。
        void UpdatePickButtonState();
    private:
        //==========================================================================
        // 第 19 轮（用户问题 5）：节点参数直接做成**可见的旋钮**，
        // 不再要求用户"右键 -> Parameters..."才能调。
        //
        // 每个参数 = 一个 AugustKnob（第 35 轮）旋钮 + 右侧数值框：
        //   - 拖旋钮 = 连续调（最常见的操作，必须一眼可见）；
        //   - **Shift 精调 / Ctrl 超精调、滚轮 1%（Shift 0.2%）、底部死区外观**；
        //   - 点数值框可以直接**输入数值**（保留原有的直接输入模式）；
        //   - 双击数值框 = 恢复默认值。
        // com/spl 这类"参数数量 = 引脚数量"的节点只显示**已启用**的那几个：
        // 单类节点的参数表恒为上限（com 16 个、spl 15 个），但只有前
        // (启用输入数 / 启用输出数-1) 个是真正生效的，把未启用的也画出来
        // 只会让节点长得离谱且让人以为"这些通道在工作"。
        class ParamWidget final : public juce::Component
        {
        public:
            ParamWidget (NodeGraphEditorComponent& owner, MixNodeID node_id,
                         int param_index, const NodeParamDef& def);
            void paint (juce::Graphics& g) override;
            // 旋钮/数值框尺寸随缩放变化。
            void LayoutForZoom (float zoom);
            // 第 40 轮：行高（= 旋钮直径）随缩放的**唯一来源** —— 摆放与节点高度
            // 都用它，避免"节点高度按 26 算、控件按 34 摆"这种不一致（会溢出节点）。
            static int GetRowHeightForZoom (float zoom);
            int GetParamIndex() const noexcept { return _index; }
            // 第 39 轮：旋钮当前显示的值（测试用）。
            double GetDisplayValue() const noexcept { return _slider.getValue(); }
            // 第 39 轮：把模型的值刷到旋钮上（推子节点用；拖动/输入时不抢用户的手）。
            void RefreshFromValue (double value);
        private:
            NodeGraphEditorComponent& _owner;
            MixNodeID _node_id;
            int _index = 0;
            NodeParamDef _def;
            // 第 35 轮：统一手感旋钮（含数值框）。
            AugustKnob _slider;
            JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ParamWidget)
        };

        NodeGraphEditorComponent& _owner;
        MixNodeID _node_id;
        bool _selected = false;
        std::vector<ParamWidget*> _param_widgets;
        // 第 154 轮：采样器"选采样…"按钮（只有 kSampler 节点建它）。
        std::unique_ptr<juce::TextButton> _pick_button;
        // 参数控件重建判据（引脚数变化 = com/spl 的启用通道数变化）。
        int _params_input_rows = -1;
        int _params_output_rows = -1;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NodeComponent)
    };

    //==============================================================================
    // 单引脚：按数据类型/视觉类型绘制；左键拖拽创建连线。
    class PinComponent final : public juce::Component
    {
    public:
        PinComponent (NodeGraphEditorComponent& owner, const MixPin& pin);
        void paint (juce::Graphics& g) override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
        void mouseUp (const juce::MouseEvent& event) override;
        const MixPin& GetPin() const noexcept { return _pin; }
    private:
        NodeGraphEditorComponent& _owner;
        MixPin _pin;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PinComponent)
    };

    // 引脚布局：世界坐标下的引脚中心（连线绘制与命中检测用）。
    struct PinLayout
    {
        MixPinID id;
        juce::Point<float> world_pos;
    };

    // 坐标换算（世界坐标 = 模型节点坐标；屏幕 = 世界 * 缩放 + 平移）。
    juce::Point<float> ScreenToWorld (juce::Point<float> screen) const noexcept;
    juce::Point<float> WorldToScreen (juce::Point<float> world) const noexcept;

    // 节点几何。
    // 第 40 轮：150 -> 176。参数行现在是"旋钮(34) + 数值框(54) + 参数名"三段并列，
    // 150 宽时参数名只剩 ~50px（"Volume" 会被挤到挨着数值框）。176 留出余量。
    static constexpr int kNodeWidth = 176;
    static constexpr int kHeaderHeight = 24;
    static constexpr int kPinRowHeight = 20;
    static constexpr int kPinSize = 12;
    // 节点内引脚偏移（世界坐标，缩放前）。
    static juce::Point<float> GetPinOffsetWithinNode (const MixPin& pin, int input_row,
                                                      int output_row) noexcept;

    juce::Colour GetNodeColour (MixNodeType type) const noexcept;
    void RefreshNodeLayout();
    // 第 83 轮（C12）：首次打开时把"出厂默认图"的紧凑坐标重排成 220px 步长 /
    // 两行错开，并给末端输出节点补中文标题「主输出」。只认默认图，不碰自定义图。
    void TidyDefaultGraphLayout();
    // 第 103 轮 c（用户第 6 项）：一键按连线整理节点 —— 输入列最左、输出列最右、
    // 完全没有连线的节点放在输入列更左边；同列按 id 上下堆叠、不重叠。
    void ArrangeNodes();

    //==========================================================================
    // 第 76 轮：多选 / 复制 / 预设
    //==========================================================================
    bool IsNodeSelected (MixNodeID node_id) const noexcept;
    void ToggleNodeSelection (MixNodeID node_id);
    void ClearNodeSelection();
    void UpdateNodeSelectionVisuals();     // 把选中态刷到各 NodeComponent（不重排布局）

    void ShowInsertPresetMenu (juce::Point<float> world_pos);
    static juce::File GetPresetDirectory();

    // 复制/预设共用：把一组节点（按选中集合）序列化成 JSON 对象。
    juce::var BuildSelectionSnapshot() const;
    // 把快照写进图（base = 落点；返回新建的节点 ID 列表，按快照顺序）。
    std::vector<MixNodeID> InstantiateSnapshot (const juce::var& snapshot,
                                                juce::Point<int> base) const;
    // 第 39 轮：30Hz 把轨道的 volume/pan 刷到推子节点的旋钮上（窗口关掉就停）。
    void timerCallback() override;
    void ComputePinLayouts();

    void StartPanning (const juce::MouseEvent& event);
    void UpdatePanning (const juce::MouseEvent& event);
    void EndPanning();

    // 连线交互。
    void StartPinDrag (const MixPinID& pin_id, juce::Point<float> world_pos);
    void UpdatePinDrag (juce::Point<float> world_pos);
    void EndPinDrag (juce::Point<float> world_pos);
    const MixPin* HitTestPin (juce::Point<float> world_pos) const;
    juce::Point<float> GetPinWorldPosition (const MixPinID& pin_id) const;

    // 连接命中（选中后 Delete 删除）。
    bool HitTestConnection (juce::Point<float> world_pos, MixConnection& out_connection) const;

    // 节点/画布操作菜单。
    void ShowAddNodeMenu (juce::Point<float> world_pos);
    void ShowNodeContextMenu (MixNodeID node_id);
    void AddBasicNode (MixNodeType type, const juce::Point<float>& world_pos);
    // 第 12 轮：内置 DSP 节点参数对话框（滑块实时写模型 + 引擎）。
    void ShowUtilityParamDialog (MixNodeID node_id, const std::vector<NodeParamDef>& defs);
    // 第 177 轮：want_vst2 = true 时只选 VST2（.dll）文件；仅在开启 VST2 的构建里有入口。
    void AddPluginNode (MixNodeType type, const juce::Point<float>& world_pos,
                        bool want_vst2 = false);
    // 只建节点（含乐器默认路由），不弹选择框；返回新节点 id。
    MixNodeID CreatePluginNode (MixNodeType type, const juce::Point<float>& world_pos);

    // 第 134 轮（用户："让新建的 vst 节点默认连接到默认的 Fader"）：
    // 把新节点串进「输出节点（= 本轨默认 Fader）之前」；输出节点没有上游时
    // 退化为「图输入 → 新节点 → 输出」。内置节点与 VST 插件共用这一条路径。
    // 第 166 轮：返回 true = 真的接进了链路（false = 插入点输入口被占，未改线）。
    bool AutoInsertIntoOutputChain (MixNodeID node_id);
    // 第 22 轮：拖放 .vst3 进来时的"建节点 + 直接加载该文件"（不弹选择框）。
    void AddPluginNodeFromFile (MixNodeType type, const juce::Point<float>& world_pos,
                               const juce::File& plugin_file);
    // 第 78 轮：同上，多一个"包里装哪一个"。
    void AddPluginNodeFromFile (MixNodeType type, const juce::Point<float>& world_pos,
                               const juce::File& plugin_file,
                               const juce::String& preferred_plugin_name);
    // 第 137 轮（用户："给可能花长时间的加载插件加上真加载界面"）：
    // 内层实现。busy 非空时复用调用方已建好的遮罩 —— 否则"读取插件信息"与
    // "实例化插件"会连着闪两个遮罩（第一个还没画出来就被销毁）。
    void AddPluginNodeFromFileInternal (MixNodeType type, const juce::Point<float>& world_pos,
                                        const juce::File& plugin_file,
                                        const juce::String& preferred_plugin_name,
                                        august::ui::ScopedBusyOverlay* busy);
    // 选择插件加载到节点（launchAsync 生命周期由 _pending_choosers 保证）。
    // 第 177 轮：want_vst2 = true 时弹 VST2（.dll）选择框，否则弹 VST3 选择框。
    void ChoosePluginForNode (MixNodeID node_id, bool want_vst2 = false);
    // 第 154 轮：给采样器节点选采样文件（右键菜单 / 节点卡按钮共用）。
    void ChooseSampleFileForNode (MixNodeID node_id);
    // 第 156 轮：给 SF2 节点选音色库并挑预置（第 153 轮做了引擎侧读取，
    // 但菜单里一直没有入口 —— 用户："现在根本没有 SF2"）。
    void ChooseSf2FileForNode (MixNodeID node_id);
    // 第 159 轮：选库与挑预置分开 —— 打开 SF2 音色浏览器（可试听、可反复换预置）。
    void OpenSf2BrowserForNode (MixNodeID node_id, const juce::String& library_path = {});
    // 第 154 轮：打开内置乐器的图形界面（双击乐器节点 / 右键"打开乐器界面"）。
    void OpenInstrumentWindow (MixNodeID node_id);

    // 广播（第 4 轮）：设置发送器标签 / 接收器标签（含输出类型跟随源）。
    void SetSenderBroadcastLabel (MixNodeID node_id);
    void SetReceiverBroadcastLabel (MixNodeID node_id);
    // 渲染底部广播检查器（选中接收器时显示）。
    void PaintBroadcastInspector (juce::Graphics& g);
    // 定位到广播源：源在同轨道时平移画布居中源节点；否则回调打开源轨道图。
    void LocateBroadcastSource (MixNodeID receiver_node_id);
    // 检查接收器广播源是否丢失（红框提示）。
    bool IsReceiverSourceMissing (MixNodeID node_id) const;

    void SetStatus (const juce::String& message, bool is_error);
    void TriggerErrorFlash (const juce::Point<float>& start_world, const juce::Point<float>& end_world);
    void SyncToEngine();

    ProjectModel& _model;
    AudioEngine& _engine;
    int _track_id;
    NodeGraphModel& _graph;
    // 第 152 轮：外部合并图模式（总览路由页）。
    NodeGraphModel* _external_graph = nullptr;
    std::function<void()> _on_external_edit;
    std::function<int (MixNodeID)> _node_owner;
    std::function<std::vector<std::pair<MixNodeID, MixNodeID>>()> _external_routes;
    int OwnerOf (MixNodeID node_id) const noexcept
    {
        return _node_owner != nullptr ? _node_owner (node_id) : _track_id;
    }
    juce::Label _title_label;
    juce::Label _status_label;
    // 第 79 轮：右上角「书」按钮（原文那行英文操作提示已删——用户嫌小字碍事）。
    august::ui::ManualButton _manual_button { juce::String (u8"6. 节点图编辑器") };
    juce::Label _hint_label;
    juce::TextButton _add_node_button;
    // 第 154 轮：内置乐器图形界面（单例；关闭时异步 reset）。
    MixNodeID CreateDefaultSf2Node (juce::Point<float> world_pos);
    std::unique_ptr<class InstrumentWindow> _instrument_window;
    // launchAsync 要求 FileChooser 存活到回调结束。
    std::vector<std::unique_ptr<juce::FileChooser>> _pending_choosers;

    // 视图变换。
    double _zoom = 1.0;
    juce::Point<float> _pan { 120.0f, 60.0f };
    bool _panning = false;
    juce::Point<float> _pan_start_mouse;
    juce::Point<float> _pan_start_value;

    // 节点拖拽。
    MixNodeID _dragged_node_id = kInvalidNodeID;
    juce::Point<float> _node_drag_offset;

    // 连线拖拽。
    bool _dragging_pin = false;
    MixPinID _drag_start_pin;
    juce::Point<float> _drag_current_world;

    // 错误闪烁（红线 700ms）。
    bool _flash_active = false;
    juce::Point<float> _flash_start;
    juce::Point<float> _flash_end;
    juce::Time _flash_until;

    // 选中连线（Delete 删除）。
    MixConnection _selected_connection;

    // 缓存引脚布局（世界坐标）。
    std::vector<PinLayout> _pin_layouts;

    // 选中的节点（广播检查器用；点击节点设置）。
    MixNodeID _selected_node_id = kInvalidNodeID;
    // 第 76 轮：多选集合（_selected_node_id 是其中的"主选中"）。
    std::set<MixNodeID> _selected_node_ids;
    //==========================================================================
    // 第 136 轮（用户："让我可以跨窗口复制粘贴剪切音符/节点"）：
    // 原来是**每个编辑器实例一个**剪贴板 —— 在 A 窗口 Ctrl+C、到 B 窗口 Ctrl+V
    // 拿到的是空快照。改成 static（全应用共用一份），语义与"系统剪贴板"一致：
    // 复制的是节点参数快照（含插件标识/状态），粘贴到另一个轨道图时会重新建节点。
    //==========================================================================
    static juce::var _clipboard;   // 第 76 轮：Ctrl+C 的快照（节点 + 内部连接）

    // 批量拖动：按下时记录所有选中节点的起始位置 + 指针世界坐标。
    juce::Point<float> _drag_origin_world;
    std::map<MixNodeID, juce::Point<int>> _drag_start_positions;

    // 框选（世界坐标矩形 + 一个不抢鼠标的顶层绘制层）。
    bool _marquee_active = false;
    bool _marquee_xor = false;   // 第 85 轮：Ctrl 框选 = 异或反选
    juce::Point<float> _marquee_start_world;
    juce::Rectangle<float> _marquee_world;
    class MarqueeOverlay final : public juce::Component
    {
    public:
        explicit MarqueeOverlay (NodeGraphEditorComponent& owner) : _owner (owner)
        {
            setInterceptsMouseClicks (false, false);
            setAlwaysOnTop (true);
        }
        void paint (juce::Graphics& g) override
        {
            if (! _owner._marquee_active || _owner._marquee_world.isEmpty())
                return;
            const auto tl = _owner.WorldToScreen (_owner._marquee_world.getTopLeft());
            const auto br = _owner.WorldToScreen (_owner._marquee_world.getBottomRight());
            const juce::Rectangle<float> r (tl, br);
            // 第 144 轮：框选色跟随强调色（浅色主题下原来的亮青几乎看不见）。
            const auto accent = august::ui::Theme::Current().accent;
            g.setColour (accent.withAlpha (0.14f));
            g.fillRect (r);
            g.setColour (accent.withAlpha (0.85f));
            g.drawRect (r, 1.0f);
        }
    private:
        NodeGraphEditorComponent& _owner;
    };
    std::unique_ptr<MarqueeOverlay> _marquee_overlay;

    // 第 22 轮：拖放 .vst3 时的高亮位置（世界坐标；_drop_active = 有拖入）。
    bool _drop_active = false;
    juce::Point<float> _drop_world;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NodeGraphEditorComponent)
};

} // namespace august
