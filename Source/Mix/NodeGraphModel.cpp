#include "NodeGraphModel.h"
#include <cmath>
#include <set>
#include <vector>

namespace august {

//==============================================================================
NodeGraphModel::NodeGraphModel (IDGenerator id_generator)
    : _id_generator (std::move (id_generator))
{
}

MixNodeID NodeGraphModel::AllocateNodeId()
{
    if (_id_generator != nullptr)
        return _id_generator();
    return _next_node_id++;
}

//==============================================================================
MixNodeID NodeGraphModel::AddNode (MixNodeType type, const juce::String& title)
{
    return AddNodeWithId (AllocateNodeId(), type, title);
}

// 用指定 ID 建节点（加载工程时恢复原 ID —— 自动化绑定串里存的是它）。
MixNodeID NodeGraphModel::AddNodeWithId (MixNodeID id, MixNodeType type,
                                         const juce::String& title)
{
    MixNode node;
    // 非法 / 撞号 -> 退回自动分配（旧文件或被手工改过的文件也不能互相覆盖）。
    const bool id_usable = (id != kInvalidNodeID && id > 0 && _nodes.find (id) == _nodes.end());
    node.id = id_usable ? id : AllocateNodeId();
    node.type = type;
    node.title = title.isEmpty() ? MixNodeTypeDefaultTitle (type) : title;
    // 内置 DSP 节点参数按定义初始化默认值。
    const auto defs = GetNodeParamDefs (type);
    for (const auto& def : defs)
        node.param_values.push_back (def.default_value);
    // com/spl 的默认引脚数。
    if (type == MixNodeType::kCombine)
        node.num_input_pins = 2;
    if (type == MixNodeType::kCrossover)
        node.num_output_pins = 2;
    node.pins = CreatePinsForNode (node);
    const MixNodeID new_id = node.id;
    _nodes[new_id] = std::move (node);
    return new_id;
}

void NodeGraphModel::SetNodeParamValue (MixNodeID node_id, int param_index, double value)
{
    auto* node = GetNode (node_id);
    if (node == nullptr || param_index < 0 || param_index >= (int) node->param_values.size())
        return;
    const auto defs = GetNodeParamDefs (node->type);
    if (param_index < (int) defs.size())
        node->param_values[(size_t) param_index] = juce::jlimit (defs[(size_t) param_index].min_value,
                                                                 defs[(size_t) param_index].max_value,
                                                                 value);
    else
        node->param_values[(size_t) param_index] = value;
}

double NodeGraphModel::GetNodeParamValue (MixNodeID node_id, int param_index) const noexcept
{
    const auto it = _nodes.find (node_id);
    if (it == _nodes.end() || param_index < 0 || param_index >= (int) it->second.param_values.size())
        return 0.0;
    return it->second.param_values[(size_t) param_index];
}

const std::vector<double>& NodeGraphModel::GetNodeParamValues (MixNodeID node_id) const noexcept
{
    static const std::vector<double> kEmpty;
    const auto it = _nodes.find (node_id);
    return it != _nodes.end() ? it->second.param_values : kEmpty;
}

void NodeGraphModel::SetNodeInputCount (MixNodeID node_id, int count)
{
    auto* node = GetNode (node_id);
    if (node == nullptr)
        return;
    const int clamped = juce::jlimit (2, 16, count);
    if (node->num_input_pins == clamped)
        return;
    node->num_input_pins = clamped;
    node->pins = CreatePinsForNode (*node);
}

void NodeGraphModel::SetNodeOutputCount (MixNodeID node_id, int count)
{
    auto* node = GetNode (node_id);
    if (node == nullptr)
        return;
    const int clamped = juce::jlimit (2, 16, count);
    if (node->num_output_pins == clamped)
        return;
    node->num_output_pins = clamped;
    node->pins = CreatePinsForNode (*node);
}

int NodeGraphModel::GetNodeInputCount (MixNodeID node_id) const noexcept
{
    const auto it = _nodes.find (node_id);
    return it != _nodes.end() ? it->second.num_input_pins : 0;
}

int NodeGraphModel::GetNodeOutputCount (MixNodeID node_id) const noexcept
{
    const auto it = _nodes.find (node_id);
    return it != _nodes.end() ? it->second.num_output_pins : 0;
}

bool NodeGraphModel::RemoveNode (MixNodeID node_id)
{
    const auto it = _nodes.find (node_id);
    if (it == _nodes.end())
        return false;

    // （用户："Track out 节点现在无法删除了"）：
    // 只有**输入节点**仍然不可删除（它是"这条轨的声音从哪来"的定义）。
    // 输出节点可以删：删的若是"声明的输出"，就把声明改指向本图里另一个
    // TrackAudioOut / GroupAudioOut（没有就置空 —— 此时该轨暂时不外送，
    // 用户重新加一个输出节点即可恢复，AddBasicNode 会自动声明它）。
    if (node_id == _input_node_id)
        return false;

    // / （用户要求）：**只有"每轨默认那个推子"不可删除**，
    // 用户自己新建的推子可以删。
    // · 默认推子 = `FindFaderNode()` 返回的那个（`_nodes` 是 std::map，按 ID 升序，
    // 也就是**最早创建**的那个：新建轨道时自动串进链路、或老工程迁移时补上的那个）。
    // 它就是"主界面那两个旋钮"在图上的落点，删掉对应关系就断了。
    // · 用户后来从菜单加的 fader 拿到更大的 ID → **可删**（不妨碍随手加/拆电平节点）。
    // 想把这一个拿出电路请**断开连线**（它是普通节点，线照样能拆），不是删除。
    if (it->second.type == MixNodeType::kFader && ! _allow_fader_removal_for_test
        && IsDefaultFader (node_id))
        return false;

    // 移除与该节点相关的所有连线。
    for (auto conn_it = _connections.begin(); conn_it != _connections.end();)
    {
        if (conn_it->source.node_id == node_id || conn_it->dest.node_id == node_id)
            conn_it = _connections.erase (conn_it);
        else
            ++conn_it;
    }

    _nodes.erase (it);

    if (node_id == _output_node_id)
    {
        MixNodeID replacement = kInvalidNodeID;
        for (const auto& entry : _nodes)
            if (entry.second.type == MixNodeType::kTrackAudioOut
                || entry.second.type == MixNodeType::kGroupAudioOut)
                replacement = entry.first;      // std::map 升序 → 取最后一个（ID 最大）
        _output_node_id = replacement;
    }
    return true;
}

// 本图里的推子节点（音量+声像）。
MixNodeID NodeGraphModel::FindFaderNode() const noexcept
{
    for (const auto& entry : _nodes)
        if (entry.second.type == MixNodeType::kFader)
            return entry.first;
    return kInvalidNodeID;
}

// 该节点收到的信号是否已经过推子（推子节点在它的上游祖先里；没有推子则退化为输出节点）。
// 用反向 DFS：从"喂给它的那些节点"往上找，命中推子节点即为推子后。
bool NodeGraphModel::IsInputPostFader (MixNodeID node_id) const
{
    // 推子成了普通节点 → 取点判定的参照物优先用推子节点；
    // 旧工程 / 用户删掉推子节点时退回输出节点（那时推子确实在输出节点内部）。
    MixNodeID fader = FindFaderNode();
    if (fader == kInvalidNodeID)
        fader = _output_node_id;

    if (fader == kInvalidNodeID || node_id == kInvalidNodeID || node_id == fader)
        return false;

    std::set<MixNodeID> seen;
    std::vector<MixNodeID> stack;
    for (const auto& conn : _connections)
        if (conn.dest.node_id == node_id)
            stack.push_back (conn.source.node_id);

    while (! stack.empty())
    {
        const MixNodeID current = stack.back();
        stack.pop_back();

        if (current == fader)
            return true;                       // 信号已经过推子
        if (! seen.insert (current).second)
            continue;                          // 防环（图上不该有环，但别死循环）

        for (const auto& conn : _connections)
            if (conn.dest.node_id == current)
                stack.push_back (conn.source.node_id);
    }
    return false;
}

MixNodeID NodeGraphModel::GetDefaultFaderNode() const noexcept
{
    // 登记过的优先（建图时 / pattern 组初始化时写入）。
    if (_default_fader_resolved && _default_fader_id != kInvalidNodeID
        && GetNode (_default_fader_id) != nullptr)
        return _default_fader_id;

    // 旧工程没有登记 → 和历史行为一致：最早创建的那个推子。
    return FindFaderNode();
}

//==============================================================================
// 输出链路里"最靠近输出"的推子（见头文件说明）。
// 做法：从输出节点沿**反向**连线做 BFS，第一个遇到的 kFader 就是答案
// （BFS 保证层数最少 = 离输出最近 = 链路里最后一个处理环节）。
//==============================================================================
MixNodeID NodeGraphModel::FindOutputFaderNode() const noexcept
{
    if (_output_node_id == kInvalidNodeID || GetNode (_output_node_id) == nullptr)
        return kInvalidNodeID;

    std::set<MixNodeID> seen { _output_node_id };
    std::vector<MixNodeID> frontier { _output_node_id };
    while (! frontier.empty())
    {
        std::vector<MixNodeID> next;
        for (const auto source_id : frontier)
        {
            for (const auto& conn : _connections)
            {
                if (conn.dest.node_id != source_id)
                    continue;
                const MixNodeID up = conn.source.node_id;
                if (! seen.insert (up).second)
                    continue;
                const auto* up_node = GetNode (up);
                if (up_node == nullptr)
                    continue;
                if (up_node->type == MixNodeType::kFader)
                    return up;                 // 最近的推子
                next.push_back (up);
            }
        }
        frontier.swap (next);
    }
    return kInvalidNodeID;
}

bool NodeGraphModel::InsertNodeIntoDefaultChain (MixNodeID node_id)
{
    if (node_id == kInvalidNodeID || GetNode (node_id) == nullptr)
        return false;

    //==========================================================================
    // 插入点（加固）：优先"输出链路上最靠近输出的推子"，
    // 其次"登记过的默认推子"，最后才是输出端点。
    // 旧顺序是先取默认推子 —— 一旦这个登记值不在当前链路上（改过线/旧工程），
    // 节点就被插到输出端点前面，等于插到了推子**之后**（推子不再是最后一步）。
    //==========================================================================
    MixNodeID target = FindOutputFaderNode();
    if (target == kInvalidNodeID || GetNode (target) == nullptr)
        target = GetDefaultFaderNode();
    if (target == kInvalidNodeID || GetNode (target) == nullptr)
        target = _output_node_id;
    if (target == kInvalidNodeID || GetNode (target) == nullptr || target == node_id)
        return false;

    const std::vector<MixPin>* pins = GetPins (node_id);
    if (pins == nullptr)
        return false;

    // （用户选择"按真实接口适配任意插件"）：自动接线不再看节点类型，
    // 只看插件实际暴露出来的口：音频入/出、MIDI 入/出可以任意组合。
    int in_pin = -1;
    int out_pin = -1;
    int audio_in = -1, audio_out = -1, midi_in = -1, midi_out = -1;
    for (size_t i = 0; i < pins->size(); ++i)
    {
        const auto& pin = (*pins)[i];
        if (pin.kind == PinKind::kInput)
        {
            if (in_pin < 0) in_pin = (int) i;
            if (pin.data_type == PinDataType::kAudio && audio_in < 0) audio_in = (int) i;
            if (pin.data_type == PinDataType::kMidi && midi_in < 0) midi_in = (int) i;
        }
        if (pin.kind == PinKind::kOutput)
        {
            if (out_pin < 0) out_pin = (int) i;
            if (pin.data_type == PinDataType::kAudio && audio_out < 0) audio_out = (int) i;
            if (pin.data_type == PinDataType::kMidi && midi_out < 0) midi_out = (int) i;
        }
    }
    // 常用的音频节点：按音频口插入（MIDI 口只作附加连接，不能把音频链打断）。
    if (audio_out >= 0)
        out_pin = audio_out;
    if (audio_in >= 0)
        in_pin = audio_in;
    else if (midi_in >= 0)
        in_pin = midi_in;
    if (in_pin < 0 || out_pin < 0)
        return false;

    auto find_midi_source = [this, node_id]() -> MixNodeID
    {
        MixNodeID source_node = _input_node_id;
        const MixNode* src = GetNode (source_node);
        if (src == nullptr || src->type != MixNodeType::kMidiIn)
        {
            source_node = kInvalidNodeID;
            for (const auto& entry : _nodes)
                if (entry.second.type == MixNodeType::kMidiIn && entry.first != node_id)
                {
                    source_node = entry.first;
                    break;
                }
        }
        return source_node;
    };

    // 纯 MIDI 效果（MIDI 入 -> MIDI 出，没有任何音频口）：串到已有的 MIDI 链路里。
    // 例：MidiIn -> 琶音器 -> 合成器。把原先从 MidiIn 出发的 MIDI 连接改由本节点输出。
    if (audio_in < 0 && audio_out < 0 && midi_in >= 0 && midi_out >= 0)
    {
        const MixNodeID source_node = find_midi_source();
        if (source_node == kInvalidNodeID || source_node == node_id)
            return false;
        std::vector<MixConnection> outgoing;
        for (const auto& conn : _connections)
            if (conn.source.node_id == source_node && conn.dest.node_id != node_id)
                outgoing.push_back (conn);
        AddConnection ({ source_node, 0 }, { node_id, midi_in });
        for (const auto& conn : outgoing)
        {
            if (! RemoveConnection (conn.source, conn.dest))
                continue;
            AddConnection ({ node_id, midi_out }, conn.dest);
        }
        return true;
    }

    // 有音频输入的普通插件：若还带 MIDI 输入（声码器、MIDI 控制的滤波器等），
    // 同时把设备 MIDI 接到它的 MIDI 口；没有就什么都不加。
    if (audio_in >= 0 && midi_in >= 0)
    {
        const MixNodeID midi_source = find_midi_source();
        if (midi_source != kInvalidNodeID && midi_source != node_id)
            AddConnection ({ midi_source, 0 }, { node_id, midi_in });
    }

    const bool input_is_midi = audio_in < 0 && midi_in >= 0;

    const MixPinID target_in { target, 0 };

    //==========================================================================
    // ① 乐器（MIDI 入 / 音频出）
    // （用户："新建节点不要断开已有连线"）：
    // 旧实现为了给新乐器腾出推子的输入口，会把 `原乐器 -> 推子` 整根删掉 ——
    // 用户看到的就是"我只是加了个乐器，原来那个乐器的线却没了"。
    // 新规则（**两条链都保留、新乐器也立刻有声**）：
    // · 推子输入口空着 → `MidiIn -> 新乐器 -> 推子`（纯新增）；
    // · 已被占用 → 自动加一个 `com` 合并节点：
    // 原上游 -> com -> 推子        （原信号路径没丢，只是经过 com）
    // MidiIn -> 新乐器 -> com      （新乐器也进同一条链）
    // com 的输入脚按需扩到 `原上游数 + 1`，失败时整张图回滚并删掉 com。
    // 为什么不"让新乐器悬空等用户手动接"：那样虽然没删线，但新乐器是哑的，
    // 用户会以为"加了没声"，之前就是为这个问题才加的自动串联。
    //==========================================================================
    if (input_is_midi)
    {
        std::vector<MixConnection> into_target;
        for (const auto& conn : _connections)
            if (conn.dest.node_id == target && conn.source.node_id != node_id)
                into_target.push_back (conn);

        MixNodeID source_node = find_midi_source();

        if (source_node != kInvalidNodeID && source_node != node_id)
            AddConnection ({ source_node, 0 }, { node_id, in_pin });

        if (into_target.empty())
            return AddConnection ({ node_id, out_pin }, target_in).IsError() == false;

        //---- 输入口被占：建 com，把新旧两路都送进推子 ----
        const std::vector<MixConnection> before = _connections;
        const auto before_nodes = _nodes;
        const MixNodeID com = AddNode (MixNodeType::kCombine);
        const auto* com_node = GetNode (com);
        if (com_node == nullptr)
            return false;

        int com_in = -1, com_out = -1;
        const auto* com_pins = GetPins (com);
        if (com_pins != nullptr)
            for (int i = 0; i < (int) com_pins->size(); ++i)
            {
                if ((*com_pins)[(size_t) i].kind == PinKind::kInput && com_in < 0)
                    com_in = i;
                if ((*com_pins)[(size_t) i].kind == PinKind::kOutput && com_out < 0)
                    com_out = i;
            }
        if (com_in < 0 || com_out < 0)
        {
            RemoveNode (com);
            return false;
        }

        const int need_inputs = juce::jmax (2, (int) into_target.size() + 1);
        SetNodeInputCount (com, need_inputs);
        // ★ 扩输入脚会整张重建 pins 数组 → 输出脚的下标跟着后移，必须重扫。
        com_pins = GetPins (com);
        com_in = -1; com_out = -1;
        if (com_pins != nullptr)
            for (int i = 0; i < (int) com_pins->size(); ++i)
            {
                if ((*com_pins)[(size_t) i].kind == PinKind::kInput && com_in < 0)
                    com_in = i;
                if ((*com_pins)[(size_t) i].kind == PinKind::kOutput && com_out < 0)
                    com_out = i;
            }
        if (com_in < 0 || com_out < 0)
        {
            _connections = before;
            _nodes = before_nodes;
            return false;
        }
        int next_input = com_in;
        auto pick_free_input = [&]() -> int
        {
            if (com_pins == nullptr || next_input >= (int) com_pins->size())
                return -1;
            const int pin = next_input;
            ++next_input;
            return pin;
        };

        bool ok = true;
        for (const auto& conn : into_target)
        {
            const int pin = pick_free_input();
            if (pin < 0 || ! RemoveConnection (conn.source, conn.dest))
            { ok = false; break; }
            if (AddConnection (conn.source, { com, pin }).IsError())
            { ok = false; break; }
        }
        if (ok && AddConnection ({ com, com_out }, target_in).IsError())
            ok = false;
        if (ok)
        {
            const int new_pin = pick_free_input();
            if (new_pin < 0 || AddConnection ({ node_id, out_pin }, { com, new_pin }).IsError())
                ok = false;
        }

        if (! ok)
        {
            _connections = before;
            _nodes = before_nodes;      // 连自动建的 com 一起撤销
            return false;
        }
        return true;
    }

    //==========================================================================
    // ② 效果器 / 内置 DSP（音频入 / 音频出）：插进插入点的上游，逐根改线。
    // 先收集再改（不能边遍历 _connections 边删）。
    // 整套改线做成**事务** —— 只要有一根接不回去，就把整张图的
    // 连线恢复到改线之前。旧实现只还原"当前这一根"，前面已经改掉的几根留在
    // 半截状态里（典型表现：插一个效果器，轨道上原来那几条线全乱了）。
    //==========================================================================
    std::vector<MixConnection> into_target;
    for (const auto& conn : _connections)
        if (conn.dest.node_id == target && conn.source.node_id != node_id)
            into_target.push_back (conn);

    if (! into_target.empty())
    {
        const std::vector<MixConnection> before = _connections;

        int done = 0;
        for (const auto& conn : into_target)
        {
            if (! RemoveConnection (conn.source, conn.dest))
                continue;
            if (AddConnection (conn.source, { node_id, in_pin }).IsError())
                continue;               // 类型不匹配：整体回滚
            if (AddConnection ({ node_id, out_pin }, conn.dest).IsError())
                continue;
            ++done;
        }

        // 全部改接成功才算插入成功；任何一根失败 → 一张图都不改（返回 false，
        // 由 UI 提示"未接入链路"，用户想怎么连自己决定）。
        if (done != (int) into_target.size())
        {
            _connections = before;
            return false;
        }
        return true;
    }

    // ③ 插入点没有上游（空图 / 只有推子）：用图输入兜底，保证节点一定在链路上。
    MixNodeID source_node = _input_node_id;
    if (source_node == kInvalidNodeID || source_node == node_id)
    {
        AddConnection ({ node_id, out_pin }, target_in);
        return true;
    }

    // 源节点的输出脚按类型找（MidiIn 只有 1 个 MIDI 输出脚）。
    int src_out = 0;
    if (const std::vector<MixPin>* src_pins = GetPins (source_node))
        for (size_t i = 0; i < src_pins->size(); ++i)
        {
            const auto& pin = (*src_pins)[i];
            if (pin.kind == PinKind::kOutput && pin.data_type == PinDataType::kAudio)
            {
                src_out = (int) i;
                break;
            }
        }

    if (AddConnection ({ source_node, src_out }, { node_id, in_pin }).IsError())
        AddConnection ({ node_id, out_pin }, target_in);   // 入不进去就至少接上输出
    else
        AddConnection ({ node_id, out_pin }, target_in);

    return true;
}

const MixNode* NodeGraphModel::GetNode (MixNodeID node_id) const noexcept
{
    const auto it = _nodes.find (node_id);
    return it != _nodes.end() ? &it->second : nullptr;
}

MixNode* NodeGraphModel::GetNode (MixNodeID node_id) noexcept
{
    const auto it = _nodes.find (node_id);
    return it != _nodes.end() ? &it->second : nullptr;
}

//==============================================================================
// 深拷贝整张图（复制轨道用）。
// 三个必须做对的地方（都是本项目踩过的坑）：
// ① **节点 ID 重新分配**：引擎的 `_engine_nodes` 不分轨，同号会互相覆盖
// （"只有一条轨出声"就是这么来的）；
// ② **引脚 ID 重写**：UI 的 `_pin_layouts` 按 pin.id 建键，拷旧 id 会让连线
// 世界坐标查不到 → 零长度曲线（总览"没有连线"）；
// ③ 连线、输入/输出、默认推子、目标组、节点级路由都要按 id 映射搬过去，
// 否则复制出来的轨道"有节点但没声音"。
//==============================================================================
void NodeGraphModel::CloneInto (NodeGraphModel& dst,
                                std::map<MixNodeID, MixNodeID>* out_id_map) const
{
    std::map<MixNodeID, MixNodeID> id_map;

    for (const auto& kv : _nodes)
    {
        const auto& src = kv.second;
        const MixNodeID new_id = dst.AddNode (src.type, src.title);
        if (new_id == kInvalidNodeID)
            continue;
        id_map[src.id] = new_id;

        dst.SetNodePosition (new_id, src.pos_x, src.pos_y);
        dst.SetNodeTitle (new_id, src.title);
        dst.SetNodeColour (new_id, src.colour_argb);
        dst.SetNodePreFader (new_id, src.pre_fader);

        // 引脚：先按数量重建，再把每一根的 kind/类型/通道/视觉类型原样覆盖，
        // 同时把 id.node_id 改成新节点。
        dst.SetNodeInputCount (new_id, src.num_input_pins);
        dst.SetNodeOutputCount (new_id, src.num_output_pins);
        {
            std::vector<MixPin> pins = src.pins;
            for (auto& pin : pins)
            {
                pin.id.node_id = new_id;
                pin.node_id = new_id;
            }
            if (! pins.empty())
                dst.SetNodePins (new_id, pins);
        }

        if (src.plugin.IsSet())
            dst.SetNodePlugin (new_id, src.plugin);
        if (src.broadcast_label.isNotEmpty())
            dst.SetNodeBroadcastLabel (new_id, src.broadcast_label);

        for (int i = 0; i < (int) src.param_values.size(); ++i)
            dst.SetNodeParamValue (new_id, i, src.param_values[(size_t) i]);

        dst.SetNodeEnvCurveMode (new_id, src.env_curve_mode);
        for (const auto& point : src.env_points)
            dst.AddNodeEnvPoint (new_id, point.beat, point.value);

        // Bit Invader 的波表也要一起复制（否则复制出来的轨道音色变了）。
        if (! src.wavetable.empty())
            dst.SetNodeWavetable (new_id, src.wavetable);
    }

    for (const auto& conn : _connections)
    {
        const auto s = id_map.find (conn.source.node_id);
        const auto d = id_map.find (conn.dest.node_id);
        if (s == id_map.end() || d == id_map.end())
            continue;
        dst.AddConnection ({ s->second, conn.source.pin_index },
                           { d->second, conn.dest.pin_index });
    }

    if (const auto it = id_map.find (_input_node_id); it != id_map.end())
        dst.SetInputNode (it->second);
    if (const auto it = id_map.find (_output_node_id); it != id_map.end())
        dst.SetOutputNode (it->second);
    if (const auto it = id_map.find (_default_fader_id); it != id_map.end())
        dst.MarkDefaultFader (it->second);

    dst.SetTargetGroups (_target_group_ids);
    dst.SetPreFxTargetGroups (_prefx_target_group_ids);
    for (const auto& kv : _node_route_targets)
    {
        const auto it = id_map.find (kv.first);
        if (it != id_map.end())
            dst.SetNodeRouteTargets (it->second, kv.second);
    }

    if (out_id_map != nullptr)
        *out_id_map = id_map;
}

void NodeGraphModel::SetNodePosition (MixNodeID node_id, int pos_x, int pos_y)
{
    auto* node = GetNode (node_id);
    if (node != nullptr)
    {
        node->pos_x = pos_x;
        node->pos_y = pos_y;
    }
}

void NodeGraphModel::SetNodeColour (MixNodeID node_id, int colour_argb)
{
    auto* node = GetNode (node_id);
    if (node != nullptr)
        node->colour_argb = colour_argb;
}

void NodeGraphModel::SetNodePins (MixNodeID node_id, const std::vector<MixPin>& pins)
{
    auto* node = GetNode (node_id);
    if (node != nullptr)
        node->pins = pins;
}

void NodeGraphModel::SetNodeTitle (MixNodeID node_id, const juce::String& title)
{
    auto* node = GetNode (node_id);
    if (node != nullptr && title.isNotEmpty())
        node->title = title;
}

void NodeGraphModel::SetNodePlugin (MixNodeID node_id, const MixNodePluginInfo& plugin_info)
{
    auto* node = GetNode (node_id);
    if (node != nullptr)
    {
        node->plugin = plugin_info;
        if (plugin_info.name.isNotEmpty())
            node->title = plugin_info.name;
    }
}

void NodeGraphModel::SetNodePluginState (MixNodeID node_id, const juce::String& state)
{
    auto* node = GetNode (node_id);
    if (node != nullptr)
        node->plugin.state = state;
}

void NodeGraphModel::SetNodePluginValid (MixNodeID node_id, bool valid)
{
    auto* node = GetNode (node_id);
    if (node != nullptr)
        node->plugin.valid = valid;
}

bool NodeGraphModel::HasNodePlugin (MixNodeID node_id) const noexcept
{
    const auto* node = GetNode (node_id);
    return node != nullptr && node->plugin.IsSet();
}

const MixNodePluginInfo* NodeGraphModel::GetNodePlugin (MixNodeID node_id) const noexcept
{
    const auto* node = GetNode (node_id);
    return node != nullptr && node->plugin.IsSet() ? &node->plugin : nullptr;
}

void NodeGraphModel::SetNodeBroadcastLabel (MixNodeID node_id, const juce::String& label)
{
    auto* node = GetNode (node_id);
    if (node != nullptr)
        node->broadcast_label = label.trim();
}

juce::String NodeGraphModel::GetNodeBroadcastLabel (MixNodeID node_id) const noexcept
{
    const auto* node = GetNode (node_id);
    return node != nullptr ? node->broadcast_label : juce::String();
}

void NodeGraphModel::SetNodePreFader (MixNodeID node_id, bool pre_fader)
{
    auto* node = GetNode (node_id);
    if (node != nullptr)
        node->pre_fader = pre_fader;
}

bool NodeGraphModel::GetNodePreFader (MixNodeID node_id) const noexcept
{
    const auto* node = GetNode (node_id);
    return node != nullptr && node->pre_fader;
}

//==============================================================================
// Bit Invader 手绘波表（纯数据；不在这里推引擎 —— 引擎侧由
// UI 显式调 MixEngine::SetBitInvaderWave，加载期由 MixNodesInternal 推）。
//==============================================================================
void NodeGraphModel::SetNodeWavetable (MixNodeID node_id, const std::vector<float>& table)
{
    auto* node = GetNode (node_id);
    if (node == nullptr)
        return;
    node->wavetable = table;
    for (auto& v : node->wavetable)
        v = juce::jlimit (-1.0f, 1.0f, v);
}

const std::vector<float>& NodeGraphModel::GetNodeWavetable (MixNodeID node_id) const noexcept
{
    static const std::vector<float> empty;
    const auto* node = GetNode (node_id);
    return node != nullptr ? node->wavetable : empty;
}

void NodeGraphModel::SetNodePinDataType (MixNodeID node_id, int pin_index, PinDataType data_type,
                                         PinVisualType visual_type)
{
    auto* node = GetNode (node_id);
    if (node == nullptr)
        return;

    for (auto& pin : node->pins)
    {
        if (pin.id.pin_index == pin_index)
        {
            pin.data_type = data_type;
            pin.visual_type = visual_type;
            // 引脚类型变化后，旧连线类型校验可能已失效：移除涉及该引脚的全部连线。
            for (auto conn_it = _connections.begin(); conn_it != _connections.end();)
            {
                if (conn_it->source == MixPinID { node_id, pin_index }
                    || conn_it->dest == MixPinID { node_id, pin_index })
                    conn_it = _connections.erase (conn_it);
                else
                    ++conn_it;
            }
            return;
        }
    }
}

bool NodeGraphModel::RemovePin (MixNodeID node_id, int pin_index)
{
    auto* node = GetNode (node_id);
    if (node == nullptr)
        return false;

    for (auto it = node->pins.begin(); it != node->pins.end(); ++it)
    {
        if (it->id.pin_index == pin_index)
        {
            node->pins.erase (it);
            // 移除相关连线。
            for (auto conn_it = _connections.begin(); conn_it != _connections.end();)
            {
                if (conn_it->source == MixPinID { node_id, pin_index }
                    || conn_it->dest == MixPinID { node_id, pin_index })
                    conn_it = _connections.erase (conn_it);
                else
                    ++conn_it;
            }
            return true;
        }
    }
    return false;
}

//==============================================================================
const MixPin* NodeGraphModel::GetPin (const MixPinID& pin_id) const noexcept
{
    const auto* pins = GetPins (pin_id.node_id);
    if (pins == nullptr)
        return nullptr;

    for (const auto& pin : *pins)
    {
        if (pin.id.pin_index == pin_id.pin_index)
            return &pin;
    }
    return nullptr;
}

const std::vector<MixPin>* NodeGraphModel::GetPins (MixNodeID node_id) const noexcept
{
    const auto* node = GetNode (node_id);
    return node != nullptr ? &node->pins : nullptr;
}

//==============================================================================
MixError NodeGraphModel::AddConnection (const MixPinID& source, const MixPinID& dest)
{
    const MixPin* source_pin = GetPin (source);
    if (source_pin == nullptr)
        return MixError::PinNotFound (source.node_id, source.pin_index);

    const MixPin* dest_pin = GetPin (dest);
    if (dest_pin == nullptr)
        return MixError::PinNotFound (dest.node_id, dest.pin_index);

    // 方向：源必须是输出，目标必须是输入。
    if (source_pin->kind != PinKind::kOutput)
        return MixError::PinDirection();
    if (dest_pin->kind != PinKind::kInput)
        return MixError::PinDirection();

    // 类型校验：Audio 只能连 Audio；Midi 只能连 Midi。
    const auto type_error = ValidateConnectionTypes (source_pin->data_type, dest_pin->data_type);
    if (type_error.IsError())
        return type_error;

    if (HasConnection (source, dest))
        return MixError::ConnectionExists (source, dest);

    MixConnection connection;
    connection.source = source;
    connection.dest = dest;
    connection.data_type = source_pin->data_type;
    _connections.push_back (connection);
    return MixError::Ok();
}

//==============================================================================
// env 节点包络关键点（拍/值；同拍去重 = 后添加生效）。
int NodeGraphModel::AddNodeEnvPoint (MixNodeID node_id, double beat, double value)
{
    auto* node = GetNode (node_id);
    if (node == nullptr)
        return -1;
    RemoveNodeEnvPointsAtBeat (node_id, beat);
    NodeEnvPoint point;
    point.id = _next_env_point_id++;
    point.beat = beat;
    point.value = juce::jlimit (0.0, 1.0, value);
    node->env_points.push_back (point);
    return point.id;
}

bool NodeGraphModel::SetNodeEnvPoint (MixNodeID node_id, int point_id, double beat, double value)
{
    auto* node = GetNode (node_id);
    if (node == nullptr)
        return false;
    for (auto& point : node->env_points)
    {
        if (point.id == point_id)
        {
            point.beat = beat;
            point.value = juce::jlimit (0.0, 1.0, value);
            return true;
        }
    }
    return false;
}

bool NodeGraphModel::RemoveNodeEnvPoint (MixNodeID node_id, int point_id)
{
    auto* node = GetNode (node_id);
    if (node == nullptr)
        return false;
    for (auto it = node->env_points.begin(); it != node->env_points.end(); ++it)
    {
        if (it->id == point_id)
        {
            node->env_points.erase (it);
            return true;
        }
    }
    return false;
}

void NodeGraphModel::RemoveNodeEnvPointsAtBeat (MixNodeID node_id, double beat)
{
    auto* node = GetNode (node_id);
    if (node == nullptr)
        return;
    for (auto it = node->env_points.begin(); it != node->env_points.end();)
    {
        if (std::fabs (it->beat - beat) < 1e-9)
            it = node->env_points.erase (it);
        else
            ++it;
    }
}

const std::vector<NodeEnvPoint>& NodeGraphModel::GetNodeEnvPoints (MixNodeID node_id) const noexcept
{
    static const std::vector<NodeEnvPoint> kEmpty;
    const auto it = _nodes.find (node_id);
    return it != _nodes.end() ? it->second.env_points : kEmpty;
}

void NodeGraphModel::SetNodeEnvCurveMode (MixNodeID node_id, int curve_mode)
{
    auto* node = GetNode (node_id);
    if (node != nullptr)
        node->env_curve_mode = juce::jlimit (0, 1, curve_mode);
}

int NodeGraphModel::GetNodeEnvCurveMode (MixNodeID node_id) const noexcept
{
    const auto it = _nodes.find (node_id);
    return it != _nodes.end() ? it->second.env_curve_mode : 1;
}

//==============================================================================
bool NodeGraphModel::RemoveConnection (const MixPinID& source, const MixPinID& dest)
{
    for (auto it = _connections.begin(); it != _connections.end(); ++it)
    {
        if (it->source == source && it->dest == dest)
        {
            _connections.erase (it);
            return true;
        }
    }
    return false;
}

bool NodeGraphModel::HasConnection (const MixPinID& source, const MixPinID& dest) const noexcept
{
    for (const auto& connection : _connections)
    {
        if (connection.source == source && connection.dest == dest)
            return true;
    }
    return false;
}

} // namespace august
