#include "NodeGraphEditor.h"

#include "AppLog.h"
#include "Mix/NodeGraphModel.h"

#include <algorithm>

namespace august {

namespace {

// 轨道/组输出节点是"这条轨的出口"：复制或存预设都没有意义（会多出一个出口）。
bool IsCopyableType (MixNodeType type)
{
    return type != MixNodeType::kTrackAudioOut && type != MixNodeType::kGroupAudioOut;
}

juce::String MakeDefaultPresetName()
{
    return juce::String ("preset-")
           + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");
}

} // namespace

//==============================================================================
bool NodeGraphEditorComponent::IsNodeSelected (MixNodeID node_id) const noexcept
{
    return _selected_node_ids.find (node_id) != _selected_node_ids.end();
}

void NodeGraphEditorComponent::SelectOnly (MixNodeID node_id)
{
    _selected_node_ids.clear();
    if (node_id != kInvalidNodeID)
        _selected_node_ids.insert (node_id);

    _selected_node_id = node_id;
    _selected_connection = MixConnection();
    UpdateNodeSelectionVisuals();
}

void NodeGraphEditorComponent::ToggleNodeSelection (MixNodeID node_id)
{
    if (node_id == kInvalidNodeID)
        return;

    if (_selected_node_ids.erase (node_id) > 0)
    {
        _selected_node_id = _selected_node_ids.empty() ? kInvalidNodeID
                                                       : *_selected_node_ids.begin();
    }
    else
    {
        _selected_node_ids.insert (node_id);
        _selected_node_id = node_id;
    }

    UpdateNodeSelectionVisuals();
}

void NodeGraphEditorComponent::ClearNodeSelection()
{
    SelectOnly (kInvalidNodeID);
}

void NodeGraphEditorComponent::UpdateNodeSelectionVisuals()
{
    for (auto* child : getChildren())
        if (auto* node = dynamic_cast<NodeComponent*> (child))
            node->SetSelected (IsNodeSelected (node->GetNodeId()));
    repaint();
}

//==============================================================================
// 开始框选（mouseDown 与测试入口共用）
// 覆盖层是用 `addChildComponent` 加进来的 —— 它**默认不可见**，所以旧代码
// 只 setBounds + repaint 等于"画了但没人看得见"（用户："节点图框选没有框选框提示"）。
// 另外节点是之后才 addAndMakeVisible 的子组件，z 序在覆盖层之上，
// 所以每次开始框选都要重新提到最上层。
//==============================================================================
void NodeGraphEditorComponent::StartMarquee (juce::Point<float> start_world)
{
    _marquee_active = true;
    _marquee_start_world = start_world;
    _marquee_world = juce::Rectangle<float>();

    if (_marquee_overlay != nullptr)
    {
        _marquee_overlay->setBounds (getLocalBounds());
        _marquee_overlay->setVisible (true);
        _marquee_overlay->toFront (false);
    }
}

void NodeGraphEditorComponent::TestBeginMarquee (juce::Point<float> screen_pos)
{
    StartMarquee (ScreenToWorld (screen_pos));
}

bool NodeGraphEditorComponent::TestIsMarqueeOverlayVisible() const noexcept
{
    return _marquee_overlay != nullptr && _marquee_overlay->isVisible();
}

void NodeGraphEditorComponent::SelectNodesInRect (juce::Rectangle<float> world_rect, bool add)
{
    if (! add)
    {
        _selected_node_ids.clear();
        _selected_node_id = kInvalidNodeID;
    }

    // 在**世界坐标**里做相交（节点自己的 bounds 是屏幕坐标，换算容易错）。
    // 节点高度随引脚/参数变化：组件存在就用它的真实高度，否则按 120 估。
    for (const auto& entry : _graph.GetNodes())
    {
        const auto& node = entry.second;

        float height = 120.0f;
        for (auto* child : getChildren())
            if (auto* component = dynamic_cast<NodeComponent*> (child))
                if (component->GetNodeId() == entry.first && _zoom > 0.01)
                    height = (float) component->getHeight() / (float) _zoom;

        const juce::Rectangle<float> node_rect ((float) node.pos_x, (float) node.pos_y,
                                               (float) kNodeWidth, height);
        if (! world_rect.intersects (node_rect))
            continue;

        _selected_node_ids.insert (entry.first);
        _selected_node_id = entry.first;
    }

    UpdateNodeSelectionVisuals();
}

//==============================================================================
// 复制 / 粘贴 / 删除
//==============================================================================
juce::var NodeGraphEditorComponent::BuildSelectionSnapshot() const
{
    std::vector<MixNodeID> ordered;
    int origin_x = 0;
    int origin_y = 0;
    bool has_origin = false;

    for (const auto& entry : _graph.GetNodes())
    {
        if (! IsNodeSelected (entry.first) || ! IsCopyableType (entry.second.type))
            continue;

        ordered.push_back (entry.first);
        if (! has_origin)
        {
            origin_x = entry.second.pos_x;
            origin_y = entry.second.pos_y;
            has_origin = true;
        }
        else
        {
            origin_x = juce::jmin (origin_x, entry.second.pos_x);
            origin_y = juce::jmin (origin_y, entry.second.pos_y);
        }
    }

    if (ordered.empty())
        return juce::var();

    juce::Array<juce::var> nodes;

    for (auto id : ordered)
    {
        const auto* node = _graph.GetNode (id);
        if (node == nullptr)
            continue;

        auto* o = new juce::DynamicObject();
        o->setProperty ("type", (int) node->type);
        o->setProperty ("title", node->title);
        o->setProperty ("x", node->pos_x - origin_x);
        o->setProperty ("y", node->pos_y - origin_y);
        o->setProperty ("colour", node->colour_argb);
        o->setProperty ("label", node->broadcast_label);
        o->setProperty ("prefader", node->pre_fader);
        o->setProperty ("inputs", node->num_input_pins);
        o->setProperty ("outputs", node->num_output_pins);

        if (node->plugin.IsSet())
        {
            auto* p = new juce::DynamicObject();
            p->setProperty ("name", node->plugin.name);
            p->setProperty ("format", node->plugin.format);
            p->setProperty ("identifier", node->plugin.identifier);
            p->setProperty ("uid", node->plugin.uid);
            p->setProperty ("state", node->plugin.state);
            p->setProperty ("valid", node->plugin.valid);
            o->setProperty ("plugin", juce::var (p));
        }

        juce::Array<juce::var> params;
        for (auto v : node->param_values)
            params.add (v);
        o->setProperty ("params", params);

        // 引脚（视觉类型/通道数都要带上：侧链引脚、广播接收器的数据类型都靠它）
        juce::Array<juce::var> pins;
        for (const auto& pin : node->pins)
        {
            auto* po = new juce::DynamicObject();
            po->setProperty ("kind", (int) pin.kind);
            po->setProperty ("data", (int) pin.data_type);
            po->setProperty ("visual", (int) pin.visual_type);
            po->setProperty ("ch", pin.physical_channel);
            po->setProperty ("n", pin.num_channels);
            pins.add (juce::var (po));
        }
        o->setProperty ("pins", pins);

        nodes.add (juce::var (o));
    }

    // 连接：只保留"两端都在这批节点里"的（跨出去的线留在原图）
    juce::Array<juce::var> connections;
    auto index_of = [&ordered] (MixNodeID id) -> int
    {
        const auto it = std::find (ordered.begin(), ordered.end(), id);
        return it == ordered.end() ? -1 : (int) std::distance (ordered.begin(), it);
    };

    for (const auto& c : _graph.GetConnections())
    {
        const int a = index_of (c.source.node_id);
        const int b = index_of (c.dest.node_id);
        if (a < 0 || b < 0)
            continue;

        auto* o = new juce::DynamicObject();
        o->setProperty ("from", a);
        o->setProperty ("fromPin", c.source.pin_index);
        o->setProperty ("to", b);
        o->setProperty ("toPin", c.dest.pin_index);
        connections.add (juce::var (o));
    }

    auto* root = new juce::DynamicObject();
    root->setProperty ("version", 1);
    root->setProperty ("nodes", nodes);
    root->setProperty ("connections", connections);
    return juce::var (root);
}

std::vector<MixNodeID> NodeGraphEditorComponent::InstantiateSnapshot (const juce::var& snapshot,
                                                                     juce::Point<int> base) const
{
    std::vector<MixNodeID> created;
    const auto* root = snapshot.getDynamicObject();
    if (root == nullptr)
        return created;

    if (auto* arr = root->getProperty ("nodes").getArray())
    {
        for (const auto& item : *arr)
        {
            const auto* o = item.getDynamicObject();
            if (o == nullptr)
            {
                created.push_back (kInvalidNodeID);
                continue;
            }

            const auto type = (MixNodeType) (int) o->getProperty ("type");
            if (! IsCopyableType (type))
            {
                created.push_back (kInvalidNodeID);
                continue;
            }

            const auto title = o->getProperty ("title").toString();
            const auto new_id = _graph.AddNode (type, title);
            if (new_id == kInvalidNodeID)
            {
                created.push_back (kInvalidNodeID);
                continue;
            }

            _graph.SetNodePosition (new_id, base.x + (int) o->getProperty ("x"),
                                    base.y + (int) o->getProperty ("y"));
            _graph.SetNodeColour (new_id, (int) o->getProperty ("colour"));

            // 引脚整份替换（AddNode 生成的是标准引脚，这里覆盖成快照里的）
            if (auto* pin_arr = o->getProperty ("pins").getArray())
            {
                std::vector<MixPin> pins;
                for (const auto& pv : *pin_arr)
                {
                    const auto* po = pv.getDynamicObject();
                    if (po == nullptr)
                        continue;

                    MixPin pin;
                    pin.node_id = new_id;
                    pin.id = MixPinID { new_id, (int) pins.size() };
                    pin.kind = (PinKind) (int) po->getProperty ("kind");
                    pin.data_type = (PinDataType) (int) po->getProperty ("data");
                    pin.visual_type = (PinVisualType) (int) po->getProperty ("visual");
                    pin.physical_channel = (int) po->getProperty ("ch");
                    pin.num_channels = juce::jmax (1, (int) po->getProperty ("n"));
                    pins.push_back (pin);
                }

                if (! pins.empty())
                    _graph.SetNodePins (new_id, pins);
            }

            if (auto* po = o->getProperty ("plugin").getDynamicObject())
            {
                MixNodePluginInfo info;
                info.name = po->getProperty ("name").toString();
                info.format = po->getProperty ("format").toString();
                info.identifier = po->getProperty ("identifier").toString();
                info.uid = (int) po->getProperty ("uid");
                info.state = po->getProperty ("state").toString();
                info.valid = (bool) po->getProperty ("valid");
                _graph.SetNodePlugin (new_id, info);
            }

            if (auto* pv = o->getProperty ("params").getArray())
                for (int i = 0; i < pv->size(); ++i)
                    _graph.SetNodeParamValue (new_id, i, (double) (*pv)[i]);

            const auto label = o->getProperty ("label").toString();
            if (label.isNotEmpty())
                _graph.SetNodeBroadcastLabel (new_id, label);

            _graph.SetNodePreFader (new_id, (bool) o->getProperty ("prefader"));

            created.push_back (new_id);
        }
    }

    if (auto* arr = root->getProperty ("connections").getArray())
    {
        for (const auto& item : *arr)
        {
            const auto* o = item.getDynamicObject();
            if (o == nullptr)
                continue;

            const int a = (int) o->getProperty ("from");
            const int b = (int) o->getProperty ("to");
            if (a < 0 || b < 0 || a >= (int) created.size() || b >= (int) created.size())
                continue;
            if (created[(size_t) a] == kInvalidNodeID || created[(size_t) b] == kInvalidNodeID)
                continue;

            _graph.AddConnection (MixPinID { created[(size_t) a], (int) o->getProperty ("fromPin") },
                                  MixPinID { created[(size_t) b], (int) o->getProperty ("toPin") });
        }
    }

    return created;
}

// 跨窗口共用一份节点剪贴板（见头文件说明）。
juce::var NodeGraphEditorComponent::_clipboard;

void NodeGraphEditorComponent::CopySelectedNodes()
{
    const auto snapshot = BuildSelectionSnapshot();
    if (! snapshot.isObject())
    {
        SetStatus (juce::String (u8"没有可复制的节点（轨道输出节点不能复制）"), true);
        return;
    }

    _clipboard = snapshot;
    const auto* nodes_array = snapshot.getDynamicObject()->getProperty ("nodes").getArray();
    const int count = nodes_array != nullptr ? nodes_array->size() : 0;
    SetStatus (juce::String (u8"已复制 ") + juce::String (count) + juce::String (u8" 个节点（Ctrl+V 粘贴）"), false);
}

void NodeGraphEditorComponent::PasteCopiedNodes()
{
    if (! _clipboard.isObject())
    {
        // 剪贴板是全局的：这里为空说明**任何窗口**都还没复制过节点。
        SetStatus (juce::String (u8"剪贴板是空的（先框选节点再 Ctrl+C）"), true);
        return;
    }

    // 落在当前视图中央附近
    const auto centre = ScreenToWorld (getLocalBounds().toFloat().getCentre());
    const auto created = InstantiateSnapshot (_clipboard,
                                              { (int) centre.x, (int) centre.y });

    _selected_node_ids.clear();
    for (auto id : created)
        if (id != kInvalidNodeID)
            _selected_node_ids.insert (id);
    _selected_node_id = _selected_node_ids.empty() ? kInvalidNodeID
                                                   : *_selected_node_ids.begin();

    SyncToEngine();
    RefreshNodeLayout();
    SetStatus (juce::String (u8"已粘贴 ") + juce::String ((int) _selected_node_ids.size()) + juce::String (u8" 个节点"), false);
}

void NodeGraphEditorComponent::DeleteSelectedNodes()
{
    if (_selected_node_ids.empty())
        return;

    // 拷贝一份：RemoveNode 会改图（推子节点会被拒绝删除，这没关系）。
    const auto ids = _selected_node_ids;
    int removed = 0;
    for (auto id : ids)
        if (_graph.RemoveNode (id))
            ++removed;

    ClearNodeSelection();
    SyncToEngine();
    RefreshNodeLayout();

    if (removed > 0)
        SetStatus (juce::String (u8"已删除 ") + juce::String (removed) + juce::String (u8" 个节点"), false);
    else
        SetStatus (juce::String (u8"这些节点不能删除（推子/输出节点）"), true);
}

//==============================================================================
// 节点预设
//==============================================================================
juce::File NodeGraphEditorComponent::GetPresetDirectory()
{
    auto dir = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                   .getChildFile ("August")
                   .getChildFile ("node-presets");
    if (! dir.isDirectory())
        dir.createDirectory();
    return dir;
}

void NodeGraphEditorComponent::SaveSelectionAsPreset (const juce::String& preset_name)
{
    const auto snapshot = BuildSelectionSnapshot();
    if (! snapshot.isObject())
    {
        SetStatus (juce::String (u8"选中的节点里没有可保存的（轨道输出节点不能进预设）"), true);
        return;
    }

    const auto name = preset_name.isNotEmpty() ? preset_name.trim()
                                               : MakeDefaultPresetName();

    auto* root = snapshot.getDynamicObject();
    if (root == nullptr)
        return;

    root->setProperty ("name", name);
    root->setProperty ("savedAt", juce::Time::getCurrentTime().toISO8601 (true));

    const auto file = GetPresetDirectory()
                          .getChildFile (juce::File::createLegalFileName (name) + ".json");
    file.replaceWithText (juce::JSON::toString (snapshot, false));

    AppLog::Log ("node preset saved: " + file.getFullPathName());
    SetStatus (juce::String (u8"预设已保存：") + file.getFileNameWithoutExtension()
                   + juce::String (u8"（右键 → 插入节点预设… 可再放回来）"), false);
}

void NodeGraphEditorComponent::InsertPresetFile (const juce::File& file,
                                                 juce::Point<float> world_pos)
{
    juce::var snapshot;
    if (! juce::JSON::parse (file.loadFileAsString(), snapshot).wasOk()
        || ! snapshot.isObject())
    {
        SetStatus (juce::String (u8"预设文件读不了：") + file.getFileName(), true);
        return;
    }

    const auto created = InstantiateSnapshot (snapshot, { (int) world_pos.x, (int) world_pos.y });

    _selected_node_ids.clear();
    for (auto id : created)
        if (id != kInvalidNodeID)
            _selected_node_ids.insert (id);
    _selected_node_id = _selected_node_ids.empty() ? kInvalidNodeID
                                                   : *_selected_node_ids.begin();

    SyncToEngine();
    RefreshNodeLayout();
    SetStatus (juce::String (u8"已插入预设 ") + file.getFileNameWithoutExtension() + juce::String (u8"（")
                   + juce::String ((int) _selected_node_ids.size()) + juce::String (u8" 个节点）"),
               false);
}

void NodeGraphEditorComponent::ShowInsertPresetMenu (juce::Point<float> world_pos)
{
    const auto files = GetPresetDirectory().findChildFiles (juce::File::findFiles, false, "*.json");
    if (files.isEmpty())
    {
        SetStatus (juce::String (u8"还没有节点预设：先框选几个节点 → 右键「存为节点预设…」"), true);
        return;
    }

    juce::PopupMenu menu;
    menu.addSectionHeader (juce::String (u8"节点预设"));
    for (int i = 0; i < files.size(); ++i)
        menu.addItem (i + 1, files[i].getFileNameWithoutExtension());

    juce::Component::SafePointer<NodeGraphEditorComponent> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [safe, files, world_pos] (int result)
                        {
                            if (result <= 0 || result > files.size())
                                return;
                            if (auto* self = safe.getComponent())
                                self->InsertPresetFile (files[result - 1], world_pos);
                        });
}

} // namespace august
