#pragma once

#include <JuceHeader.h>
#include "MixModels.h"
#include <map>
#include <vector>

namespace august {

//==============================================================================
// TrackNodeGraphModel：单条轨道的节点图模型（拓扑事实来源）。
// - 包含该轨道节点图中的 Node 列表、Connection 列表、当前输入/输出节点。
// - 通向全局 MixEngine 的映射由引擎在 SyncTrackFromModel 时建立。
// - 模型只描述拓扑；DSP 由 MixEngine 解释执行（模型/引擎严格分离）。
// - 节点 ID 由注入的生成器分配（ProjectModel 提供全局唯一 ID，
//   避免多轨道节点 ID 冲突导致引擎映射互相覆盖）。
class NodeGraphModel final
{
public:
    using IDGenerator = std::function<MixNodeID()>;

    NodeGraphModel (IDGenerator id_generator = nullptr);

    //==============================================================================
    // 节点管理
    // 创建节点并按类型生成标准引脚；成功返回节点 ID，失败返回 kInvalidNodeID。
    MixNodeID AddNode (MixNodeType type, const juce::String& title = juce::String());
    // 第 36 轮：用**指定的** ID 建节点（加载工程时原样恢复）。
    //
    // 为什么必须这样：自动化片段（以及轨道头旋钮 A/B）的绑定目标串是
    // `plugin:<轨道>:<节点ID>:<参数>` —— 里面装着**模型节点 ID**。旧实现在加载时
    // 把节点 ID **全部重新分配**，于是文件里存的目标串指向了不存在的节点，绑定
    // 就"掉"了。掉不掉还取决于"本次会话里 ID 计数器走到哪了"（创建过又删掉轨道/
    // 节点就会错位）→ 表现成**有时候**掉。详见 docs/第36轮-加载后自动化绑定丢失报告.md。
    //
    // id 非法（<= 0）或已被本图占用时**退回自动分配**，绝不破坏已有图。
    MixNodeID AddNodeWithId (MixNodeID id, MixNodeType type,
                             const juce::String& title = juce::String());
    bool RemoveNode (MixNodeID node_id);
    const MixNode* GetNode (MixNodeID node_id) const noexcept;
    MixNode* GetNode (MixNodeID node_id) noexcept;
    int GetNumNodes() const noexcept { return (int) _nodes.size(); }
    const std::map<MixNodeID, MixNode>& GetNodes() const noexcept { return _nodes; }

    //==========================================================================
    // 第 156 轮（用户："让我可以复制轨道，会一并复制上面的所有片段和节点图"）：
    // 把本图**深拷贝**进 dst（dst 必须是空图）。
    //   · 节点 ID 一律由 dst 自己的 IDGenerator 重新分配（全工程唯一）；
    //   · 引脚 ID 同步重写成新节点 ID —— 只拷 pin.id 会让 UI 的引脚布局表查不到
    //     （第 155 轮总览"没有连线"就是这个坑）；
    //   · 连线按 id 映射重建，类型/方向由 AddConnection 自己校验；
    //   · 输入/输出节点、默认推子、目标组、节点级路由、参数、包络、插件信息全带上。
    // out_id_map（可选）回填"源节点 ID -> 新节点 ID"，调用方用它重写自动化目标串
    // （`plugin:<轨>:<节点>:<参数>` 里的节点号必须跟着变，否则复制出来的绑定是悬空的）。
    //==========================================================================
    void CloneInto (NodeGraphModel& dst,
                    std::map<MixNodeID, MixNodeID>* out_id_map = nullptr) const;

    void SetNodePosition (MixNodeID node_id, int pos_x, int pos_y);
    void SetNodeTitle (MixNodeID node_id, const juce::String& title);
    // 节点颜色（0 = 按类型默认色；持久化用）。
    void SetNodeColour (MixNodeID node_id, int colour_argb);
    // 替换节点引脚列表（工程加载用：引脚可能已被调整过类型/通道）。
    void SetNodePins (MixNodeID node_id, const std::vector<MixPin>& pins);

    //==========================================================================
    // 第 38 轮（用户澄清）：**推子就是一个普通节点** —— 音量 + 声像组合成一个
    // 效果器（类型 `MixNodeType::kFader`），1 进 1 出，可以接线、可以断开、可以删。
    // 它是每轨图表里的"推子"，位置决定了发送取的是推子前还是推子后。
    //
    // 约定：
    //   · 图里**有**推子节点 → 轨道音量/声像由它施加（引擎把模型值写进它的参数）；
    //   · 图里**没有**（用户删了，或旧工程）→ 回退到"推子仍在输出节点内部"的老行为，
    //     音量/声像照样生效（不会因为删个节点就失去音量控制）。
    // 本图里的推子节点（多个时取第一个）。没有则返回 kInvalidNodeID。
    MixNodeID FindFaderNode() const noexcept;

    //==========================================================================
    // 第 103 轮 c（用户："应该只有默认 Fader 不能删除，但是现在所有 Fader 都
    // 不能删除了"）：
    // 「默认 Fader」= 建图时（或 pattern 组初始化时）自动串进链路的那个。
    // 建图时用 MarkDefaultFader() 显式登记；**没有**默认推子的图（普通组
    // 默认图 = 输入 -> 输出）登记 kInvalidNodeID = 一个都不保护，
    // 用户后来加的 Fader 全部可删。
    // 旧工程（没有登记）回退到"最小 id 的那个 Fader"= 历史行为。
    //==========================================================================
    void MarkDefaultFader (MixNodeID node_id) noexcept
    {
        _default_fader_resolved = true;
        _default_fader_id = node_id;
    }
    bool IsDefaultFader (MixNodeID node_id) const noexcept
    {
        if (node_id == kInvalidNodeID)
            return false;
        if (_default_fader_resolved)
            return _default_fader_id != kInvalidNodeID && node_id == _default_fader_id;
        return node_id == FindFaderNode();
    }

    // 该节点收到的信号**是否已经过推子**（推子节点在它的上游祖先里；没有推子节点时
    // 退化为输出节点）。UI 用它给 BroadcastSender 标注「推子前 / 推子后」。
    bool IsInputPostFader (MixNodeID node_id) const;

    //==========================================================================
    // 第 135 轮（用户："新建 vsti 节点还是直接连到输出，应该默认连到默认 Fader"）：
    // 默认推子节点 = 建图时 MarkDefaultFader() 登记的那个；没登记（旧工程）退回
    // FindFaderNode()（最早创建的那个推子）；都没有返回 kInvalidNodeID。
    //==========================================================================
    MixNodeID GetDefaultFaderNode() const noexcept;

    // 第 136 轮（用户："新建 vstfx 也要在 fader 的前面，fader 是最后的步骤"）：
    // 在**输出节点的上游**里找离输出最近的那个推子。插入点必须用它 ——
    // 登记过的默认推子有可能不在当前链路上（用户改过线、旧工程迁移、ID 复用），
    // 那时照着它插会把节点插到输出端点前面（= 推子后面），用户看到的就是
    // "FX 跑到 Fader 之后了"。返回 kInvalidNodeID = 这条轨没有推子。
    MixNodeID FindOutputFaderNode() const noexcept;

    //==========================================================================
    // 把新节点**插入本轨默认链路**：所有"喂给插入点"的连线改成经过新节点。
    //
    // 插入点 = GetDefaultFaderNode()（没有推子才退回输出节点）。**不是**输出节点：
    // 有推子的轨上插到输出之前，等于绕过推子（音量/声像对该节点失效），用户看到的
    // 就是"VST 节点直连输出"。
    //
    // 引脚一律按 PinKind 找（插件效果器 = [主输入0 / 侧链1 / 主输出2]，乐器 =
    // [MIDI 入0 / 音频出1]，内置节点 = [入0 / 出1]）。照抄对面连线里的 pin_index
    // 会把输入脚当输出脚 → AddConnection 静默失败 = "看着连上了但声音不过去"。
    //
    // 插入点没有上游时用图输入兜底；需要 MIDI 的节点优先找图里的 MidiIn。
    // 返回 true = 已接入链路；false = 无处可插（新节点自己就是插入点 / 没有输出节点 /
    // 节点不存在 / 插入点的输入口已被占用且腾不出来）。UI 与引擎两条创建路径都必须
    // 调它，不要各自手写连线。
    //
    // 第 166 轮（用户："新建节点不要断开已有连线"）：本函数**绝不删除用户已有连线**。
    //   · 效果器：只在"插入点上游 → 新节点 → 插入点"整体改接成功时才动手，任何
    //     一根接不回去就整张图回滚（一根都不改）；
    //   · 乐器：不再摘掉插入点的原上游（那是旧实现"加个乐器，前一个乐器的线就没了"
    //     的来源）。输入口被占时只接 MidiIn → 新节点，返回 false 让 UI 提示；
    //   · 输入 / 输出节点的角色抢占在 UI 侧处理（见 AddBasicNode），不在这里改。
    //==========================================================================
    bool InsertNodeIntoDefaultChain (MixNodeID node_id);

    // 第 40 轮（**仅供测试**）：临时允许删除推子节点。
    // 产品规则是"推子节点不可删除"（见 RemoveNode），但引擎的**回退路径**
    //（图里没有推子 -> 音量/声像回到输出节点内部施加）仍然必须被测到：
    // 老工程迁移前、手搭的图都可能没有推子。所以留一个显式的测试开关来构造
    // "没有推子的图"，而不是把这条覆盖删掉。
    void SetAllowFaderRemovalForTest (bool allow) noexcept
    {
        _allow_fader_removal_for_test = allow;
    }

    // 插件节点信息（PluginFX / PluginInstrument）。
    void SetNodePlugin (MixNodeID node_id, const MixNodePluginInfo& plugin_info);
    void SetNodePluginState (MixNodeID node_id, const juce::String& state);
    void SetNodePluginValid (MixNodeID node_id, bool valid);
    bool HasNodePlugin (MixNodeID node_id) const noexcept;
    const MixNodePluginInfo* GetNodePlugin (MixNodeID node_id) const noexcept;

    // 广播标签（第 4 轮）：BroadcastSender 的输出标签 / BroadcastReceiver 绑定的标签。
    void SetNodeBroadcastLabel (MixNodeID node_id, const juce::String& label);
    juce::String GetNodeBroadcastLabel (MixNodeID node_id) const noexcept;
    // PreFader/PostFader 开关（第 4 轮：默认 PreFader）。
    void SetNodePreFader (MixNodeID node_id, bool pre_fader);
    bool GetNodePreFader (MixNodeID node_id) const noexcept;
    // 第 156 轮：Bit Invader 手绘波表（值域 -1..+1；长度不限，DSP 侧重采样到 64 点）。
    void SetNodeWavetable (MixNodeID node_id, const std::vector<float>& table);
    const std::vector<float>& GetNodeWavetable (MixNodeID node_id) const noexcept;
    // 修改节点引脚的数据类型（广播接收器输出类型跟随源；广播发送器输入可 Audio/Midi）。
    void SetNodePinDataType (MixNodeID node_id, int pin_index, PinDataType data_type,
                             PinVisualType visual_type);

    // 移除节点引脚（如插件输入通道不足时移除侧链引脚；第 3 轮侧链映射）。
    bool RemovePin (MixNodeID node_id, int pin_index);

    //==============================================================================
    // 内置 DSP 节点参数（第 12 轮）：值按 GetNodeParamDefs 顺序索引。
    void SetNodeParamValue (MixNodeID node_id, int param_index, double value);
    double GetNodeParamValue (MixNodeID node_id, int param_index) const noexcept;
    const std::vector<double>& GetNodeParamValues (MixNodeID node_id) const noexcept;
    // com/spl 可调引脚数（2..16）；调整后重建引脚。
    void SetNodeInputCount (MixNodeID node_id, int count);
    void SetNodeOutputCount (MixNodeID node_id, int count);
    int GetNodeInputCount (MixNodeID node_id) const noexcept;
    int GetNodeOutputCount (MixNodeID node_id) const noexcept;

    //==============================================================================
    // 第 13 轮：env 节点包络关键点（拍/值；同拍去重 = 后添加生效）。
    // 新增关键点（同拍旧点先移除）；返回新点 id（失败返回 -1）。
    int AddNodeEnvPoint (MixNodeID node_id, double beat, double value);
    // 按 id 修改关键点（不存在返回 false）。
    bool SetNodeEnvPoint (MixNodeID node_id, int point_id, double beat, double value);
    // 按 id 删除关键点。
    bool RemoveNodeEnvPoint (MixNodeID node_id, int point_id);
    // 删除指定拍上的全部关键点（编辑器右键橡皮擦用）。
    void RemoveNodeEnvPointsAtBeat (MixNodeID node_id, double beat);
    const std::vector<NodeEnvPoint>& GetNodeEnvPoints (MixNodeID node_id) const noexcept;
    // 插值模式（0=Step 1=Linear）。
    void SetNodeEnvCurveMode (MixNodeID node_id, int curve_mode);
    int GetNodeEnvCurveMode (MixNodeID node_id) const noexcept;

    //==============================================================================
    // 引脚访问
    const MixPin* GetPin (const MixPinID& pin_id) const noexcept;
    const std::vector<MixPin>* GetPins (MixNodeID node_id) const noexcept;

    //==============================================================================
    // 连接管理（模型内先做类型校验，失败返回结构化错误）
    MixError AddConnection (const MixPinID& source, const MixPinID& dest);
    bool RemoveConnection (const MixPinID& source, const MixPinID& dest);
    bool HasConnection (const MixPinID& source, const MixPinID& dest) const noexcept;
    int GetNumConnections() const noexcept { return (int) _connections.size(); }
    const std::vector<MixConnection>& GetConnections() const noexcept { return _connections; }

    //==============================================================================
    // 当前输入/输出节点（UI 高亮与引擎快速定位用；AddNode 时不自动设置）
    void SetInputNode (MixNodeID node_id) noexcept { _input_node_id = node_id; }
    MixNodeID GetInputNode() const noexcept { return _input_node_id; }
    void SetOutputNode (MixNodeID node_id) noexcept { _output_node_id = node_id; }
    MixNodeID GetOutputNode() const noexcept { return _output_node_id; }

    // 目标组（第 7 轮起支持扇出到多个组）：Group 路由列表；空 = Master Bus
    // （固定存在不可删除）。第 5 轮的单目标 API 保留为"仅保留该目标"的语义。
    // 第 8 轮起目标分两种抽头：Post（TrackAudioOut 输出）与 Pre-FX（AudioIn 干信号）。
    void SetTargetGroupId (int group_id) noexcept { SetTargetGroups ({ group_id }); }
    int GetTargetGroupId() const noexcept
    {
        return _target_group_ids.empty() ? 0 : _target_group_ids.front();
    }
    // 替换全部 Post 目标（工程加载/单目标设置用）。
    void SetTargetGroups (const std::vector<int>& group_ids) noexcept { _target_group_ids = group_ids; }
    // 追加 Post 目标（已存在则忽略）。
    void AddTargetGroup (int group_id) noexcept
    {
        if (group_id > 0 && ! HasTargetGroup (group_id))
            _target_group_ids.push_back (group_id);
    }
    void RemoveTargetGroup (int group_id) noexcept
    {
        for (auto it = _target_group_ids.begin(); it != _target_group_ids.end(); ++it)
        {
            if (*it == group_id)
            {
                _target_group_ids.erase (it);
                return;
            }
        }
    }
    bool HasTargetGroup (int group_id) const noexcept
    {
        return std::find (_target_group_ids.begin(), _target_group_ids.end(), group_id)
               != _target_group_ids.end();
    }
    const std::vector<int>& GetTargetGroupIds() const noexcept { return _target_group_ids; }

    // Pre-FX 抽头目标（第 8 轮）：AudioIn 干信号直送组。
    void SetPreFxTargetGroups (const std::vector<int>& group_ids) noexcept
    {
        _prefx_target_group_ids = group_ids;
    }
    void AddPreFxTargetGroup (int group_id) noexcept
    {
        if (group_id > 0 && ! HasPreFxTargetGroup (group_id))
            _prefx_target_group_ids.push_back (group_id);
    }
    void RemovePreFxTargetGroup (int group_id) noexcept
    {
        for (auto it = _prefx_target_group_ids.begin(); it != _prefx_target_group_ids.end(); ++it)
        {
            if (*it == group_id)
            {
                _prefx_target_group_ids.erase (it);
                return;
            }
        }
    }
    bool HasPreFxTargetGroup (int group_id) const noexcept
    {
        return std::find (_prefx_target_group_ids.begin(), _prefx_target_group_ids.end(), group_id)
               != _prefx_target_group_ids.end();
    }
    const std::vector<int>& GetPreFxTargetGroupIds() const noexcept { return _prefx_target_group_ids; }

    //==============================================================================
    // 节点级路由目标（P1-5）：每个输出节点（TrackAudioOut/GroupAudioOut）持有
    // 独立的组目标列表（空 = Master），互不共享。未设置时回退到图级目标
    // （旧工程兼容：图级 targetGroups 应用到该图的输出节点）。
    void SetNodeRouteTargets (MixNodeID node_id, const std::vector<int>& group_ids)
    {
        if (group_ids.empty())
            _node_route_targets.erase (node_id);
        else
            _node_route_targets[node_id] = group_ids;
    }
    const std::vector<int>& GetNodeRouteTargets (MixNodeID node_id) const
    {
        const auto it = _node_route_targets.find (node_id);
        if (it != _node_route_targets.end())
            return it->second;
        // 回退：图级目标视为"输出节点"的路由（旧工程无节点级列表）。
        if (node_id == _output_node_id)
            return _target_group_ids;
        static const std::vector<int> kEmpty;
        return kEmpty;
    }
    bool HasNodeRouteTargets (MixNodeID node_id) const noexcept
    {
        return _node_route_targets.find (node_id) != _node_route_targets.end();
    }
    const std::map<MixNodeID, std::vector<int>>& GetNodeRouteTargetsMap() const noexcept
    {
        return _node_route_targets;
    }

private:
    MixNodeID AllocateNodeId();

    std::map<MixNodeID, MixNode> _nodes;
    std::vector<MixConnection> _connections;
    IDGenerator _id_generator;
    MixNodeID _next_node_id = 1;
    bool _allow_fader_removal_for_test = false;   // 第 40 轮：仅测试用
    // 第 103 轮 c：默认 Fader 登记（见 MarkDefaultFader / IsDefaultFader）。
    bool _default_fader_resolved = false;
    MixNodeID _default_fader_id = kInvalidNodeID;
    MixNodeID _input_node_id = kInvalidNodeID;
    MixNodeID _output_node_id = kInvalidNodeID;
    std::vector<int> _target_group_ids;
    std::vector<int> _prefx_target_group_ids;
    // 节点级路由目标（P1-5）：node_id -> 独立目标组列表（不共享）。
    std::map<MixNodeID, std::vector<int>> _node_route_targets;
    // 第 13 轮：env 关键点 id 生成器（每图一个计数器）。
    int _next_env_point_id = 1;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NodeGraphModel)
};

} // namespace august
