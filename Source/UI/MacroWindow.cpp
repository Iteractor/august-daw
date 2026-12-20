#include "MacroWindow.h"
#include "UI/Theme.h"
#include "../Audio/AudioEngine.h"
#include "../Mix/MixModels.h"
#include "../Model/ProjectModelInternal.h"
#include "../Model/MacroExpression.h"

#include <algorithm>
#include <cmath>

namespace august {

//==============================================================================
namespace
{
// 第 112 轮截图自查：Label / TextEditor / Slider 的文字色不能靠默认 LnF
// （浅色主题下会是白字压浅底，直接看不见）。统一按当前主题设。
inline void ApplyTextColours (juce::Component& host, const ui::ThemePalette& t)
{
    for (auto* child : host.getChildren())
    {
        if (auto* label = dynamic_cast<juce::Label*> (child))
            label->setColour (juce::Label::textColourId, t.text);
        if (auto* editor = dynamic_cast<juce::TextEditor*> (child))
        {
            editor->setColour (juce::TextEditor::textColourId, t.text);
            editor->setColour (juce::TextEditor::backgroundColourId, t.control_bg);
            editor->setColour (juce::TextEditor::outlineColourId, t.grid_line);
            // JUCE 的 TextEditor 把颜色按字符缓存（insert 时取 findColour）；
            // 只 setColour 不会给已有文字换色，必须显式全量重着色。
            editor->applyColourToAllText (t.text, false);
        }
        if (auto* slider = dynamic_cast<juce::Slider*> (child))
        {
            slider->setColour (juce::Slider::textBoxTextColourId, t.text);
            slider->setColour (juce::Slider::textBoxBackgroundColourId, t.control_bg);
            slider->setColour (juce::Slider::textBoxOutlineColourId, t.grid_line);
            slider->setColour (juce::Slider::thumbColourId, t.accent);
            slider->setColour (juce::Slider::trackColourId, t.accent.withAlpha (0.65f));
        }
        if (auto* button = dynamic_cast<juce::TextButton*> (child))
        {
            button->setColour (juce::TextButton::textColourOffId, t.text);
            button->setColour (juce::TextButton::buttonColourId, t.control_bg);
        }
        // 第 112 轮：宏行里还有动态生成的调制/绑定行，必须递归下去。
        ApplyTextColours (*child, t);
    }
}

constexpr int kRowHeightBase = 74;
constexpr int kLineHeight = 26;
constexpr int kLabelWidth = 92;

//==============================================================================
// 第 116 轮（用户："宏绑定参数要用和自动化绑定参数一样的方式，不要全部列出"）。
//
// 原来这里把所有轨道、所有节点的所有参数拍平成一个长菜单（几十上百条，
// 插件参数一多就根本找不到）。现在改成**与自动化编辑器同一套分组**：
//   最近使用 / 轨道推子（音量·声像）/ 每条轨道一个「插件：xxx」子菜单。
// 枚举口径仍然和自动化一致（主树 + pattern 内嵌套轨道），只是多带了
// track / 是否推子的信息，用来决定放进哪个子菜单，显示文本只保留参数名。
//
// 菜单 id 规则（整个菜单树共用一套 id 空间，必须全局唯一）：
//   100 + 该目标在 items 里的下标 = 所有可绑定目标（推子与插件参数共用同一空间）
//   100000 + i                   = 最近使用列表里的第 i 条
//
// ★ 第 151 轮修复：旧版推子用 100+i、插件用 200+i，i 是同一个 items 的下标。
//   目标一多（items.size() > 100，VST3 参数几十上百条很常见）两段区间就重叠：
//   后面轨道的推子 id 落进 >=200，被回调的插件分支先吃掉 —— 表现为
//   "除了乐器1以外的轨道推子都绑不上"。现在两类共用 100+i，下标即 id，不再分段。
//==============================================================================
struct TargetItem
{
    juce::String target;
    juce::String display;      // 只放参数自己的名字（分组标题由菜单负责）
    juce::String track_name;
    int track_id = 0;
    bool is_fader = false;
};

// 最近绑定过的 5 个目标：菜单顶部单列一组（与自动化的 Recent Controls 对齐）。
std::vector<TargetItem>& RecentMacroTargets()
{
    static std::vector<TargetItem> s_recent;
    return s_recent;
}

void RecordRecentMacroTarget (const TargetItem& item)
{
    auto& recent = RecentMacroTargets();
    recent.erase (std::remove_if (recent.begin(), recent.end(),
                                  [&item] (const TargetItem& t) { return t.target == item.target; }),
                  recent.end());
    recent.insert (recent.begin(), item);
    if (recent.size() > 5)
        recent.resize (5);
}

void CollectBindTargets (ProjectModel& model, AudioEngine& engine,
                         std::vector<TargetItem>& out)
{
    const auto tracks = model.GetTracksTree();
    if (! tracks.isValid())
        return;

    for (const auto& track : tracks)
    {
        const int track_id = (int) track.getProperty (kPropTrackId);
        const auto type = (TrackType) (int) track.getProperty (kPropTrackType);
        if (type == TrackType::kAutomation || type == TrackType::kPattern)
            continue;
        const juce::String track_name = track.getProperty (kPropTrackName).toString();

        out.push_back ({ "track:" + juce::String (track_id) + ":volume",
                         juce::String (u8"音量"), track_name, track_id, true });
        out.push_back ({ "track:" + juce::String (track_id) + ":pan",
                         juce::String (u8"声像"), track_name, track_id, true });

        const auto* graph = model.GetTrackGraph (track_id);
        if (graph == nullptr)
            continue;
        for (const auto& entry : graph->GetNodes())
        {
            const auto node_type = entry.second.type;
            const MixNodeID node_id = entry.first;
            const juce::String prefix = "plugin:" + juce::String (track_id)
                                        + ":" + juce::String ((juce::int64) node_id) + ":";
            const juce::String node_title = entry.second.title.isNotEmpty()
                                               ? entry.second.title
                                               : MixNodeTypeName (node_type);

            if (IsUtilityNodeType (node_type))
            {
                const auto defs = GetNodeParamDefs (node_type);
                for (int p = 0; p < (int) defs.size(); ++p)
                    out.push_back ({ prefix + juce::String (p),
                                     node_title + ": " + defs[(size_t) p].name,
                                     track_name, track_id, false });
            }
            else if (node_type == MixNodeType::kPluginFX
                     || node_type == MixNodeType::kPluginInstrument)
            {
                auto* proc = engine.GetMixEngine().GetPluginProcessor (node_id);
                if (proc == nullptr)
                    continue;
                const auto& params = proc->getParameters();
                for (int p = 0; p < (int) params.size(); ++p)
                    out.push_back ({ prefix + juce::String (p),
                                     node_title + ": " + params[(size_t) p]->getName (48),
                                     track_name, track_id, false });
            }
        }
    }
}

//==============================================================================
// 单个宏的一行（含调制项与绑定项）。
//==============================================================================
class MacroRow final : public juce::Component,
                       private juce::Timer
{
public:
    MacroRow (MacroWindowContent& owner, int macro_id)
        : _owner (owner), _id (macro_id)
    {
        // 第 123 轮：勾选框无意义，改成显示固定编号（改名不变）。
        _id_label.setText (juce::String (u8"#") + juce::String (_id), juce::dontSendNotification);
        _id_label.setJustificationType (juce::Justification::centredLeft);
        addAndMakeVisible (_id_label);

        _base_lbl.setJustificationType (juce::Justification::centredRight);
        _value_lbl.setJustificationType (juce::Justification::centredRight);
        addAndMakeVisible (_base_lbl);
        addAndMakeVisible (_value_lbl);
        addAndMakeVisible (_value);

        _name.setTooltip (juce::String (u8"名称"));
        _name.onTextChange = [this]
        {
            _owner.GetModel().GetMacroBank().SetName (_id, _name.getText());
            _owner.NotifyChanged();
        };
        addAndMakeVisible (_name);

        _base.setRange (0.0, 100.0, 0.5);
        _base.setTextValueSuffix ("%");
        _base.setSliderStyle (juce::Slider::LinearHorizontal);
        _base.setTextBoxStyle (juce::Slider::TextBoxRight, false, 62, 22);
        _base.onValueChange = [this]
        {
            if (_syncing)
                return;
            _owner.GetModel().GetMacroBank().SetBase (_id, _base.getValue() / 100.0);
            _owner.NotifyChanged();
        };
        addAndMakeVisible (_base);

        _value.setText (juce::String (u8"—"), juce::dontSendNotification);
        _value.setJustificationType (juce::Justification::centredRight);
        addAndMakeVisible (_value);

        // 第 114 轮：被调制 = 一条函数表达式（#编号变量，改名不变编号）。
        _expr_lbl.setText (juce::String (u8"表达式"), juce::dontSendNotification);
        _expr_lbl.setJustificationType (juce::Justification::centredRight);
        addAndMakeVisible (_expr_lbl);
        _expr.setTooltip (juce::String (u8"表达式"));
        _expr.onTextChange = [this] { OnExprChanged(); };
        addAndMakeVisible (_expr);
        _expr_err.setFont (juce::Font (august::ui::UiFontOptions (11.0f)));
        addAndMakeVisible (_expr_err);

        _mod_add.setButtonText (juce::String (u8"清空"));
        _mod_add.setTooltip (juce::String (u8"清空表达式 → 回到「自动化 > 默认值」"));
        _mod_add.onClick = [this] { _expr.setText (juce::String(), true); };
        addAndMakeVisible (_mod_add);

        _bind_add.setButtonText (juce::String (u8"＋ 绑定参数"));
        _bind_add.onClick = [this] { ShowAddBindMenu(); };
        addAndMakeVisible (_bind_add);

        ApplyTextColours (*this, ui::Theme::Current());
        SyncFromModel();
        startTimerHz (12);
    }

    void mouseDown (const juce::MouseEvent& event) override
    {
        // 第 123 轮：勾选框删掉后，点行的空白处也能选中这个宏。
        // 子控件（名称输入框 / 滑杆 / 按钮）自己会消费事件，不会误触。
        if (! event.mods.isPopupMenu())
            _owner.SetSelected (_id);
    }

    void SetSelectedVisual (bool selected)
    {
        _selected = selected;
        repaint();
    }

    int GetMacroId() const noexcept { return _id; }

    void paint (juce::Graphics& g) override
    {
        const auto& t = ui::Theme::Current();
        auto b = getLocalBounds().toFloat().reduced (1.0f);
        g.setColour (_selected ? t.selection.withAlpha (0.30f)
                                              : t.panel_bg.brighter (0.05f));
        august::ui::FillThemeShape (g, b, august::ui::kCornerPanel);
        g.setColour (t.grid_line);
        august::ui::StrokeThemeShape (g, b, august::ui::kCornerPanel, 1.0f);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (8, 6);
        auto head = area.removeFromTop (26);
        _id_label.setBounds (head.removeFromLeft (30).reduced (2, 1));
        _name.setBounds (head.removeFromLeft (150).reduced (2, 1));
        head.removeFromLeft (6);
        _base_lbl.setBounds (head.removeFromLeft (kLabelWidth - 30));
        _base.setBounds (head.removeFromLeft (210).reduced (2, 1));
        head.removeFromLeft (8);
        _value.setBounds (head.removeFromRight (150));
        _value_lbl.setBounds (head.removeFromRight (54));

        area.removeFromTop (4);
        auto expr_line = area.removeFromTop (26);
        _expr_lbl.setBounds (expr_line.removeFromLeft (kLabelWidth - 30));
        _mod_add.setBounds (expr_line.removeFromRight (60).reduced (1));
        _expr.setBounds (expr_line.reduced (2, 1));
        area.removeFromTop (2);
        _expr_err.setBounds (area.removeFromTop (18).reduced (kLabelWidth - 30, 0));
        area.removeFromTop (2);
        auto actions = area.removeFromTop (24);
        _bind_add.setBounds (actions.removeFromLeft (120).reduced (1));

        for (auto* line : _mod_lines)
        {
            area.removeFromTop (2);
            line->setBounds (area.removeFromTop (kLineHeight));
        }
        for (auto* line : _bind_lines)
        {
            area.removeFromTop (2);
            line->setBounds (area.removeFromTop (kLineHeight));
        }
    }

    int GetPreferredHeight() const
    {
        return 6 + 26 + 4 + 26 + 2 + 18 + 2 + 24 + 6
               + ((int) _bind_lines.size()) * (kLineHeight + 2);
    }

    void SyncFromModel()
    {
        const auto* macro = _owner.GetModel().GetMacroBank().Find (_id);
        if (macro == nullptr)
            return;
        _syncing = true;
        _name.setText (macro->name, juce::dontSendNotification);
        _base.setValue (macro->base * 100.0, juce::dontSendNotification);
        _expr.setText (macro->expression, false);   // false = 不触发 onTextChange
        _syncing = false;
        RefreshExprStatus();
        RebuildLines();
    }

private:
    void OnExprChanged()
    {
        if (_syncing)
            return;
        _owner.GetModel().GetMacroBank().SetExpression (_id, _expr.getText());
        RefreshExprStatus();
        _owner.NotifyChanged();   // 重新编译求值程序
    }

    void RefreshExprStatus()
    {
        const auto& t = ui::Theme::Current();
        const auto result = CompileMacroExpression (_expr.getText());
        juce::String msg;
        bool error = false;

        if (! result.error.isEmpty())
        {
            msg = result.error;
            error = true;
        }
        else if (result.References (_id))
        {
            msg = juce::String (u8"表达式不能引用自己");
            error = true;
        }
        else
        {
            // 第 123 轮：不显示常驻语法说明（说明书里有）；只在出错时给红字。
        }
        _expr_err.setText (msg, juce::dontSendNotification);
        _expr_err.setColour (juce::Label::textColourId,
                             error ? t.danger : t.dim_text);
    }

    void timerCallback() override
    {
        const auto& t = ui::Theme::Current();
        if (_last_text_colour != t.text)
        {
            _last_text_colour = t.text;
            ApplyTextColours (*this, t);
            for (auto* line : _mod_lines)  ApplyTextColours (*line, t);
            for (auto* line : _bind_lines) ApplyTextColours (*line, t);
            RefreshExprStatus();
            repaint();
        }
        const double v = _owner.GetEngine().GetMacroValue (_id);
        if (v < 0.0)
            _value.setText (juce::String (u8"—"), juce::dontSendNotification);
        else
            _value.setText (juce::String (v * 100.0, 1) + "%", juce::dontSendNotification);
    }

    //--------------------------------------------------------------------------
    void ShowAddModMenu()
    {
        juce::PopupMenu menu;
        menu.addSectionHeader (juce::String (u8"受哪个宏影响"));
        const auto& macros = _owner.GetModel().GetMacroBank().GetMacros();
        int id = 1;
        for (const auto& m : macros)
        {
            if (m.id == _id)
                continue;
            menu.addItem (id++, juce::String (u8"＋ ") + m.name
                                + juce::String (u8"（可设倍数 / 负号=减）"));
        }
        menu.addSeparator();
        menu.addItem (900, juce::String (u8"＋ 常数（加/减一个固定百分比）"));
        menu.showMenuAsync (juce::PopupMenu::Options(), [this, &macros] (int r)
        {
            juce::ignoreUnused (macros);
            if (r <= 0)
                return;
            MacroModulation mod;
            if (r == 900)
            {
                mod.source_macro_id = 0;
                mod.scale = 0.0;
                mod.offset = 0.1;
            }
            else
            {
                int idx = 1;
                for (const auto& m : _owner.GetModel().GetMacroBank().GetMacros())
                {
                    if (m.id == _id)
                        continue;
                    if (idx++ == r)
                    {
                        mod.source_macro_id = m.id;
                        mod.scale = 1.0;
                        mod.offset = 0.0;
                        break;
                    }
                }
                if (mod.source_macro_id == 0)
                    return;
            }
            _owner.GetModel().GetMacroBank().AddModulation (_id, mod);
            _owner.NotifyChanged();
            RebuildLines();
            _owner.RebuildRowsPublic();
        });
    }

    void ShowAddBindMenu()
    {
        // 第 116 轮：与自动化绑定同一套分组菜单（最近使用 / 轨道推子 / 每轨插件）。
        std::vector<TargetItem> items;
        CollectBindTargets (_owner.GetModel(), _owner.GetEngine(), items);

        juce::PopupMenu menu;

        // 第 123 轮：与旋钮绑定菜单同一套逻辑 —— 最近控制直接列在第一层，
        // 不用再进一层子菜单。
        const auto& recent = RecentMacroTargets();
        if (! recent.empty())
        {
            menu.addSeparator();
            menu.addSectionHeader (juce::String (u8"最近控制"));
            for (int i = 0; i < (int) recent.size(); ++i)
                menu.addItem (100000 + i, recent[(size_t) i].track_name
                                                    + juce::String (u8" · ") + recent[(size_t) i].display);
        }

        {
            juce::PopupMenu fader_menu;
            for (int i = 0; i < (int) items.size(); ++i)
                if (items[(size_t) i].is_fader)
                    fader_menu.addItem (100 + i, items[(size_t) i].display
                                                    + juce::String (u8"：") + items[(size_t) i].track_name);
            if (fader_menu.containsAnyActiveItems())
                menu.addSubMenu (juce::String (u8"轨道推子"), fader_menu);
        }

        // 第 123 轮（用户："展示全部参数的入口深一点，太卡了"）：
        // 插件参数不再按轨道直接铺在第一层，统一收进「全部参数」里再按轨道分组。
        {
            std::vector<int> track_order;
            for (const auto& item : items)
            {
                if (item.is_fader)
                    continue;
                if (std::find (track_order.begin(), track_order.end(), item.track_id)
                    == track_order.end())
                    track_order.push_back (item.track_id);
            }
            juce::PopupMenu all_params;
            for (const int tid : track_order)
            {
                juce::PopupMenu track_menu;
                juce::String track_name;
                for (int i = 0; i < (int) items.size(); ++i)
                {
                    const auto& item = items[(size_t) i];
                    if (item.is_fader || item.track_id != tid)
                        continue;
                    if (track_name.isEmpty())
                        track_name = item.track_name;
                    track_menu.addItem (100 + i, item.display);
                }
                if (track_menu.containsAnyActiveItems())
                    all_params.addSubMenu (track_name, track_menu);
            }
            if (all_params.containsAnyActiveItems())
            {
                menu.addSeparator();
                menu.addSubMenu (juce::String (u8"全部参数"), all_params);
            }
        }

        if (! menu.containsAnyActiveItems())
        {
            juce::PopupMenu empty;
            empty.addItem (1, juce::String (u8"暂无可绑定参数"), false);
            menu.addSubMenu (juce::String (u8"（空）"), empty);
        }

        menu.showMenuAsync (juce::PopupMenu::Options(), [this, items] (int r)
        {
            if (r <= 0)
                return;

            TargetItem picked;
            bool found = false;

            if (r >= 100000)
            {
                const auto& recent = RecentMacroTargets();
                const int idx = r - 100000;
                if (idx < (int) recent.size())
                {
                    picked = recent[(size_t) idx];
                    found = true;
                }
            }
            else if (r >= 100)
            {
                // 第 151 轮：推子与插件参数共用 100+i。旧版这里按 200/100 分段，
                // 目标数超过 100 时后面轨道的推子会被插件分支误吞。
                const int idx = r - 100;
                if (idx >= 0 && idx < (int) items.size())
                {
                    picked = items[(size_t) idx];
                    found = true;
                }
            }

            if (! found)
                return;

            RecordRecentMacroTarget (picked);
            _owner.GetModel().GetMacroBank().AddBinding (_id, picked.target);
            _owner.NotifyChanged();
            RebuildLines();
            _owner.RebuildRowsPublic();
        });
    }

    //--------------------------------------------------------------------------
    // 调制项一行：源名 + 倍数滑杆 + 常数滑杆 + 删除。
    class ModLine final : public juce::Component
    {
    public:
        ModLine (MacroRow& row, int index, const MacroModulation& mod)
            : _row (row), _index (index), _mod (mod)
        {
            const auto& bank = _row._owner.GetModel().GetMacroBank();
            juce::String src_name = juce::String (u8"常数");
            if (const auto* m = bank.Find (mod.source_macro_id))
                src_name = m->name;
            _src.setText (src_name, juce::dontSendNotification);
            _src.setJustificationType (juce::Justification::centredLeft);
            addAndMakeVisible (_src);

            _scale.setRange (-4.0, 4.0, 0.05);
            _scale.setSliderStyle (juce::Slider::LinearHorizontal);
            _scale.setTextBoxStyle (juce::Slider::TextBoxRight, false, 54, 20);
            _scale.setValue (mod.scale, juce::dontSendNotification);
            _scale.setEnabled (mod.source_macro_id != 0);
            _scale.onValueChange = [this] { Write(); };
            addAndMakeVisible (_scale);
            addAndMakeVisible (_scale_lbl);
            _scale_lbl.setText (juce::String (u8"倍"), juce::dontSendNotification);

            _offset.setRange (-100.0, 100.0, 1.0);
            _offset.setTextValueSuffix ("%");
            _offset.setSliderStyle (juce::Slider::LinearHorizontal);
            _offset.setTextBoxStyle (juce::Slider::TextBoxRight, false, 58, 20);
            _offset.setValue (mod.offset * 100.0, juce::dontSendNotification);
            _offset.onValueChange = [this] { Write(); };
            addAndMakeVisible (_offset);
            addAndMakeVisible (_offset_lbl);
            _offset_lbl.setText ("+", juce::dontSendNotification);

            _del.setButtonText (juce::String (u8"×"));
            _del.setTooltip (juce::String (u8"删除这条调制"));
            _del.onClick = [this]
            {
                _row._owner.GetModel().GetMacroBank().RemoveModulation (_row._id, _index);
                _row._owner.NotifyChanged();
                _row._owner.RebuildRowsPublic();
            };
            addAndMakeVisible (_del);
            ApplyTextColours (*this, ui::Theme::Current());
        }

        void resized() override
        {
            auto a = getLocalBounds().reduced (26, 1);
            _src.setBounds (a.removeFromLeft (110));
            a.removeFromLeft (4);
            _scale_lbl.setBounds (a.removeFromLeft (26));
            _scale.setBounds (a.removeFromLeft (150));
            a.removeFromLeft (8);
            _offset_lbl.setBounds (a.removeFromLeft (26));
            _offset.setBounds (a.removeFromLeft (160));
            a.removeFromLeft (6);
            _del.setBounds (a.removeFromLeft (24).reduced (2));
        }

        void paint (juce::Graphics& g) override
        {
            g.setColour (ui::Theme::Current().dim_text.withAlpha (0.85f));
            g.setFont (juce::Font (august::ui::UiFontOptions (11.0f)));
            g.drawText (juce::String (u8"×"), 8, 0, 16, getHeight(),
                        juce::Justification::centredLeft);
        }

    private:
        void Write()
        {
            MacroModulation m = _mod;
            m.scale = _scale.getValue();
            m.offset = _offset.getValue() / 100.0;
            _row._owner.GetModel().GetMacroBank().SetModulation (_row._id, _index, m);
            _row._owner.NotifyChanged();
        }

        MacroRow& _row;
        int _index;
        MacroModulation _mod;
        juce::Label _src, _scale_lbl, _offset_lbl;
        juce::Slider _scale, _offset;
        juce::TextButton _del;
    };

    class BindLine final : public juce::Component
    {
    public:
        BindLine (MacroRow& row, int index, const juce::String& target)
            : _row (row), _index (index)
        {
            _text.setText (target, juce::dontSendNotification);
            _text.setJustificationType (juce::Justification::centredLeft);
            _text.setFont (juce::Font (august::ui::UiFontOptions (11.0f)));
            addAndMakeVisible (_text);
            _del.setButtonText (juce::String (u8"×"));
            _del.onClick = [this]
            {
                _row._owner.GetModel().GetMacroBank().RemoveBinding (_row._id, _index);
                _row._owner.NotifyChanged();
                _row._owner.RebuildRowsPublic();
            };
            addAndMakeVisible (_del);
            ApplyTextColours (*this, ui::Theme::Current());
        }

        void resized() override
        {
            auto a = getLocalBounds().reduced (26, 1);
            _del.setBounds (a.removeFromRight (24).reduced (2));
            _text.setBounds (a);
        }

        void paint (juce::Graphics& g) override
        {
            g.setColour (ui::Theme::Current().accent.withAlpha (0.8f));
            g.setFont (juce::Font (august::ui::UiFontOptions (11.0f)));
            g.drawText (juce::String (u8"→"), 8, 0, 16, getHeight(),
                        juce::Justification::centredLeft);
        }

    private:
        MacroRow& _row;
        int _index;
        juce::Label _text;
        juce::TextButton _del;
    };

    void RebuildLines()
    {
        _mod_lines.clear();
        _bind_lines.clear();
        const auto* macro = _owner.GetModel().GetMacroBank().Find (_id);
        if (macro == nullptr)
            return;
        // 第 114 轮：调制行已由表达式输入框取代；旧 ModLine 类保留但不再实例化。
        for (int i = 0; i < (int) macro->bindings.size(); ++i)
        {
            auto* line = new BindLine (*this, i, macro->bindings[(size_t) i].target);
            _bind_lines.add (line);
            addAndMakeVisible (line);
        }
        for (auto* line : _mod_lines)  ApplyTextColours (*line, ui::Theme::Current());
        for (auto* line : _bind_lines) ApplyTextColours (*line, ui::Theme::Current());
        resized();
    }

    MacroWindowContent& _owner;
    int _id;
    bool _syncing = false;
    juce::Colour _last_text_colour;
    bool _selected = false;
    juce::Label _id_label;
    juce::TextEditor _name;
    juce::Label _base_lbl { {}, juce::String (u8"设定值") }, _value_lbl { {}, juce::String (u8"当前") };
    juce::Slider _base;
    juce::Label _value;
    juce::TextButton _mod_add, _bind_add;
    juce::Label _expr_lbl, _expr_err;
    juce::TextEditor _expr;
    juce::OwnedArray<ModLine> _mod_lines;
    juce::OwnedArray<BindLine> _bind_lines;
};
} // namespace

//==============================================================================
MacroWindowContent::MacroWindowContent (ProjectModel& model, AudioEngine& engine,
                                        std::function<void()> on_changed)
    : _model (model), _engine (engine), _on_changed (std::move (on_changed))
{
    const auto& t = ui::Theme::Current();
    _title.setText (juce::String (u8"宏 · 用一个旋钮同时控制多个参数"), juce::dontSendNotification);
    _title.setFont (juce::Font (august::ui::UiFontOptions (17.0f, juce::Font::bold)));
    _title.setColour (juce::Label::textColourId, t.text);
    addAndMakeVisible (_title);
    addAndMakeVisible (_manual_button);

    // 第 119 轮（用户：解释性小字全部删掉，说明书里有）：这一行不再显示。

    _add_button.onClick = [this] { AddMacro(); };
    _remove_button.onClick = [this] { RemoveSelected(); };
    addAndMakeVisible (_add_button);
    addAndMakeVisible (_remove_button);
    ApplyTextColours (*this, t);

    // 第 112 轮：不能只靠 timer —— 离屏 / 隐藏窗口不跑消息循环时 timer 不触发，
    // 换主题后控件会留着上一套配色（浅色输入框压深色底）。主题变更即时回调 + SafePointer。
    juce::Component::SafePointer<MacroWindowContent> safe (this);
    ui::Theme::AddChangeListener ([safe]() mutable
    {
        if (auto* c = safe.getComponent())
            c->ApplyThemeColours();
    });

    _viewport.setViewedComponent (&_rows_host, false);
    _viewport.setScrollBarsShown (true, false);
    _viewport.setScrollBarThickness (10);
    addAndMakeVisible (_viewport);

    RebuildRows();
    startTimerHz (5);
}

void MacroWindowContent::paint (juce::Graphics& g)
{
    g.fillAll (ui::Theme::Current().panel_bg);
}

void MacroWindowContent::resized()
{
    auto area = getLocalBounds().reduced (14, 12);
    auto title_row = area.removeFromTop (26);
    _manual_button.setBounds (title_row.removeFromRight (22).withSizeKeepingCentre (22, 22));
    _title.setBounds (title_row);
    area.removeFromTop (2);
    area.removeFromTop (0);
    area.removeFromTop (8);
    {
        auto tools = area.removeFromTop (26);
        _add_button.setBounds (tools.removeFromLeft (110).reduced (1));
        tools.removeFromLeft (6);
        _remove_button.setBounds (tools.removeFromLeft (110).reduced (1));
    }
    area.removeFromTop (8);
    _viewport.setBounds (area);

    int y = 4;
    for (auto* row : _rows)
    {
        auto* r = dynamic_cast<MacroRow*> (row);
        const int h = r != nullptr ? r->GetPreferredHeight() : kRowHeightBase;
        row->setBounds (4, y, juce::jmax (400, _viewport.getMaximumVisibleWidth() - 12), h);
        y += h + 6;
    }
    _rows_host.setSize (juce::jmax (400, _viewport.getMaximumVisibleWidth()),
                        juce::jmax (100, y + 8));
}

void MacroWindowContent::NotifyChanged()
{
    // 宏设定值/拓扑变了，音频线程的扁平求值程序必须重新编译。
    _engine.RebuildPlaybackSnapshot();
    if (_on_changed)
        _on_changed();
}

int MacroWindowContent::ComputeSignature() const
{
    int sig = 0;
    const auto& macros = _model.GetMacroBank().GetMacros();
    for (const auto& m : macros)
        sig = sig * 31 + m.id * 7 + (int) m.mods.size() * 13 + (int) m.bindings.size() * 3;
    return sig ^ (int) macros.size();
}

void MacroWindowContent::RebuildRows()
{
    _rows.clear();
    const auto& macros = _model.GetMacroBank().GetMacros();
    for (const auto& m : macros)
    {
        auto* row = new MacroRow (*this, m.id);
        row->SetSelectedVisual (m.id == _selected_id);
        _rows.add (row);
        _rows_host.addAndMakeVisible (row);
    }
    _last_signature = ComputeSignature();
    resized();
    repaint();
}

void MacroWindowContent::AddMacro()
{
    const int id = _model.GetMacroBank().Add (
        juce::String (u8"宏 ") + juce::String (_model.GetMacroBank().GetNumMacros() + 1), 0.5);
    if (id == 0)
        return;
    _selected_id = id;
    NotifyChanged();
    RebuildRows();
}

void MacroWindowContent::RemoveSelected()
{
    if (_selected_id == 0)
        return;
    _model.GetMacroBank().Remove (_selected_id);
    const auto& macros = _model.GetMacroBank().GetMacros();
    _selected_id = macros.empty() ? 0 : macros.front().id;
    NotifyChanged();
    RebuildRows();
}

void MacroWindowContent::ApplyThemeColours()
{
    const auto& t = ui::Theme::Current();
    _last_text_colour = t.text;
    _title.setColour (juce::Label::textColourId, t.text);
    _hint.setColour (juce::Label::textColourId, t.dim_text);
    ApplyTextColours (*this, t);   // 递归：含所有宏行与动态子行
    repaint();
}

void MacroWindowContent::timerCallback()
{
    if (_last_text_colour != ui::Theme::Current().text)
        ApplyThemeColours();
    const int sig = ComputeSignature();
    if (sig != _last_signature)
    {
        RebuildRows();
        return;
    }
    for (auto* row : _rows)
        if (auto* r = dynamic_cast<MacroRow*> (row))
            r->SetSelectedVisual (r->GetMacroId() == _selected_id);
}

void MacroWindowContent::RefreshNow()
{
    timerCallback();
    for (auto* row : _rows)
        if (auto* r = dynamic_cast<MacroRow*> (row))
            r->SyncFromModel();
    repaint();
}

void MacroWindowContent::SetSelected (int id)
{
    _selected_id = id;
    for (auto* row : _rows)
        if (auto* r = dynamic_cast<MacroRow*> (row))
            r->SetSelectedVisual (r->GetMacroId() == id);
    repaint();
}

} // namespace august
