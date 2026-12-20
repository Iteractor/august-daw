#include "TrackListComponent.h"
#include "../AppSettings.h"
#include "Theme.h"
#include <typeinfo>
#include <map>

#include <algorithm>
#include "AppLog.h"
#include "UI/AutomationEditorWindow.h"
#include "Mix/MixModels.h"
#include "Model/PluginHealth.h"   // 第 139 轮：轨道头红色感叹号判据

#include <cmath>
#include <set>

namespace august {

//==============================================================================
// 第 108 轮（用户："对于各种主题颜色要能正确适配"）：
// 这些原来是文件级 `const juce::Colour`（进程启动时定死），选亮色主题时
// 主界面就会"半黑半白"。改成函数：每次 paint 现取主题槽位。
//==============================================================================
namespace {
juce::Colour kBackgroundColour()
{
    return august::ui::Theme::Current().panel_bg;
}

juce::Colour kBorderColour()
{
    return august::ui::Theme::Current().grid_line;
}

juce::Colour kSelectedColour()
{
    return august::ui::Theme::Current().selection;
}

juce::Colour kRowBackgroundColour()
{
    return august::ui::Theme::Current().track_header_bg;
}
} // namespace



namespace {




const juce::Identifier kPropTrackId { "id" };
const juce::Identifier kPropTrackName { "name" };
const juce::Identifier kPropTrackType { "type" };
// 第 24 轮（用户要求）：轨道头两个旋钮的绑定目标串（与自动化目标同一套语法）。
const juce::Identifier kPropTrackVolume { "volume" };
const juce::Identifier kPropTrackPan { "pan" };
const juce::Identifier kPropKnobA { "knobA" };
const juce::Identifier kPropKnobB { "knobB" };
// 第 27 轮：静音/独奏属性也要按名字匹配（原来这里没有，因为静音从来没被
// 单独特判过——它会走到 RebuildRows()。现在改成"只重画那一行"，需要按名比较）。
const juce::Identifier kPropTrackMuted { "muted" };
const juce::Identifier kPropTrackSoloed { "soloed" };
// 第 35 轮（MIDI 录制）：录音预备（armed）也必须按名匹配 —— 否则它会掉进
// RebuildRows()，也就是"在 ● 按钮自己的 onClick 里重建整行、把按钮自己 delete 掉"
// （用户实测：每次开关录音预备必崩）。与 muted/soloed 同理，只重画那一行。
const juce::Identifier kPropTrackArmed { "armed" };

// 轨道头两个旋钮的边长，以及它们连同间隙占掉的横向空间
// （轨道名/类型文字要从可用宽度里减掉这么多，并用省略号截断）。
constexpr int kKnobSize = 30;
constexpr int kKnobBlockWidth = kKnobSize * 2 + 10;

// 旋钮槽位的默认绑定：A = 轨道音量，B = 轨道声像。
// 用户右键换成任意节点参数后，属性被写进工程，默认值只在属性为空时生效。
juce::String DefaultKnobTarget (int slot, int track_id)
{
    return juce::String (slot == 0 ? "track:" : "track:") + juce::String (track_id)
           + (slot == 0 ? ":volume" : ":pan");
}

// 目标串的"人话"显示（菜单项与 tooltip 用）。
juce::String DescribeKnobTarget (const juce::StringArray& tokens)
{
    if (tokens.size() >= 3 && tokens[0] == "track")
        return tokens[2] == "pan" ? juce::String (u8"轨道声像 (Pan)")
                                  : juce::String (u8"轨道音量 (Volume)");
    if (tokens.size() >= 4 && tokens[0] == "plugin")
    {
        const auto node_id = (august::MixNodeID) tokens[2].getLargeIntValue();
        const int param_index = tokens[3].getIntValue();
        return juce::String (u8"节点 ") + juce::String ((int) node_id)
               + juce::String (u8" 参数 #") + juce::String (param_index);
    }
    return {};
}
const juce::Identifier kPropTrackColour { "colour" };
const juce::Identifier kPropPluginName { "pluginName" };

//==============================================================================
// 第 84 轮⑧（用户："颜色选择 UI 被遮挡，且要能输入颜色代码"）：
// 旧的 CallOutBox 弹层会被轨道栏/窗口边缘裁掉、还会被面板挡住 —— 改成
// **固定大小的 AlertWindow**（模态、总在最前），里面是 ColourSelector
// + 一个 #RRGGBB 输入框（边打边预览）。
//
// 语义：确定才写回模型；取消一律不改；输入非法时按钮"保持上一次合法颜色"
// 并给输入框红底提示（不把坏字符串变成黑色写进工程）。
//==============================================================================
class ColourPickerComponent final : public juce::Component,
                                    private juce::ChangeListener
{
public:
    explicit ColourPickerComponent (juce::Colour initial)
        : _colour (initial)
    {
        _selector.setCurrentColour (initial, juce::dontSendNotification);
        _selector.addChangeListener (this);
        addAndMakeVisible (_selector);

        _hex.setText (initial.toDisplayString (false), juce::dontSendNotification);
        _hex.setJustification (juce::Justification::centredLeft);
        _hex.setTooltip (juce::String (u8"颜色代码：支持 #RRGGBB 或 RRGGBB"));
        _hex.onTextChange = [this] { ApplyHexText(); };
        addAndMakeVisible (_hex);

        _hint.setJustificationType (juce::Justification::centredLeft);
        _hint.setFont (august::ui::UiFontOptions (11.5f));
        addAndMakeVisible (_hint);
        SetHint (true);
    }

    juce::Colour GetColour() const noexcept { return _colour; }
    // 输入框里是非法字符串时，调用方**不要**写回模型（按钮保持原色）。
    bool IsValidInput() const noexcept { return _hex_valid; }

    void resized() override
    {
        auto area = getLocalBounds();
        _selector.setBounds (area.removeFromTop (210));
        area.removeFromTop (4);
        auto row = area.removeFromTop (24);
        _hex.setBounds (row.removeFromLeft (120));
        row.removeFromLeft (8);
        _hint.setBounds (row);
    }

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override
    {
        _colour = _selector.getCurrentColour();
        _hex_valid = true;
        _syncing = true;
        _hex.setText (_colour.toDisplayString (false), juce::dontSendNotification);
        _syncing = false;
        SetHint (true);
    }

    void ApplyHexText()
    {
        if (_syncing)
            return;

        auto text = _hex.getText().trim().toUpperCase();
        if (text.startsWithChar ('#'))
            text = text.substring (1);
        const bool ok = text.length() == 6
                        && text.containsOnly ("0123456789ABCDEF");
        _hex_valid = ok;
        if (ok)
        {
            const juce::uint32 rgb = (juce::uint32) text.getHexValue32();
            _colour = juce::Colour (0xff000000u | (rgb & 0x00ffffffu));  // theme-ok: 用户数据色
            // 只更新色轮，不要再触发 changeListener 把光标位置打断。
            _selector.setCurrentColour (_colour, juce::dontSendNotification);
        }
        SetHint (ok);
    }

    void SetHint (bool ok)
    {
        const juce::String text = ok
            ? juce::String (u8"输入 #RRGGBB 或 RRGGBB（实时预览）")
            : juce::String (u8"\u26a0 格式不对：需要 6 位十六进制，确定不会采用这次输入");
        _hint.setText (text, juce::dontSendNotification);
        const auto& t = august::ui::Theme::Current();
        _hint.setColour (juce::Label::textColourId, ok ? t.dim_text : t.danger);
        _hex.setColour (juce::TextEditor::backgroundColourId,
                        ok ? t.control_bg : t.danger.withAlpha (0.18f));
        _hex.setColour (juce::TextEditor::outlineColourId, ok ? t.grid_line : t.danger);
    }

    juce::ColourSelector _selector { juce::ColourSelector::showColourAtTop
                                     | juce::ColourSelector::showSliders
                                     | juce::ColourSelector::showColourspace };
    juce::TextEditor _hex;
    juce::Label _hint;
    juce::Colour _colour;
    bool _hex_valid = true;
    bool _syncing = false;
};

juce::String GetTypeText (TrackType type)
{
    // 第 118 轮（用户："轨道类型等等也用英文术语"）：类型名保持英文。
    if (type == TrackType::kAudio)
        return "Audio";
    if (type == TrackType::kGroup)
        return "Group";
    if (type == TrackType::kPattern)
        return "Pattern";
    if (type == TrackType::kAutomation)
        return "Automation";
    return "Instrument";
}

// 第 15 轮（用户问题 5）：轨道绑定组（模块）头行。
// 整行 = 一个 lane 高度：折叠时组内轨道全部隐藏，本行即代表整组
// （显示用户设定的名称）。单击折叠/展开，双击重命名，右键更多操作。
class ModuleRowComponent final : public juce::Component,
                                public juce::SettableTooltipClient,
                                public TrackListComponent::RowHeightProvider
{
public:
    // 绑定组头高度 = 普通轨道高度的一半（用户问题 6）。
    int GetRowHeight() const override { return kModuleRowHeight; }

    ModuleRowComponent (int module_id, juce::String name, int colour_argb, int member_count,
                        bool folded,
                        std::function<void()> on_toggle,
                        std::function<void()> on_rename,
                        std::function<void()> on_context_menu)
        : _module_id (module_id), _name (std::move (name)), _colour (colour_argb),
          _member_count (member_count), _folded (folded),
          _on_toggle (std::move (on_toggle)), _on_rename (std::move (on_rename)),
          _on_context_menu (std::move (on_context_menu))
    {
        setTooltip (u8"点击折叠/展开；双击改名；右键更多操作");
    }

    void paint (juce::Graphics& g) override
    {
        const auto colour = juce::Colour ((juce::uint32) _colour);
        // 第 110 轮：亮主题下调淡模块色，别让深色块压在浅色轨道栏上。
        const auto module_fill = august::ui::Theme::IsLight()
                                     ? august::ui::Theme::Current().track_header_bg
                                           .interpolatedWith (colour.withAlpha (1.0f), 0.22f)
                                     : colour.withMultipliedBrightness (_hover ? 0.42f : 0.34f);
        august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(), module_fill);

        // 顶部/底部细边，把整组在视觉上"括起来"。
        g.setColour (colour.withAlpha (0.85f));
        g.fillRect (0, 0, getWidth(), 2);
        g.fillRect (0, getHeight() - 2, getWidth(), 2);
        g.fillRect (0, 0, 5, getHeight());

        // 折叠箭头（画三角形，避免字体缺字形）。
        const float cx = 16.0f;
        const float cy = (float) getHeight() * 0.5f;
        juce::Path arrow;
        if (_folded)
        {
            arrow.addTriangle (cx - 4.0f, cy - 6.0f, cx - 4.0f, cy + 6.0f, cx + 5.0f, cy);
        }
        else
        {
            arrow.addTriangle (cx - 6.0f, cy - 4.0f, cx + 6.0f, cy - 4.0f, cx, cy + 5.0f);
        }
        g.setColour (august::ui::Theme::ReadableTextOn (module_fill).withAlpha (0.92f));
        g.fillPath (arrow);

        g.setColour (august::ui::Theme::ReadableTextOn (module_fill));
        g.setFont (august::ui::UiFontOptions (13.0f, juce::Font::bold));
        g.drawText (_name,
                    juce::Rectangle<int> (28, 0, getWidth() - 100, getHeight()),
                    juce::Justification::centredLeft);

        g.setColour (august::ui::Theme::Current().dim_text.withAlpha (0.75f));
        g.setFont (august::ui::UiFontOptions (11.0f));
        g.drawText (_folded ? juce::String (_member_count) + juce::String (u8" 轨 · 已折叠")
                            : juce::String (_member_count) + juce::String (u8" 轨"),
                    juce::Rectangle<int> (getWidth() - 100, 0, 94, getHeight()),
                    juce::Justification::centredRight);
    }

    void mouseEnter (const juce::MouseEvent&) override { _hover = true; repaint(); }
    void mouseExit (const juce::MouseEvent&) override { _hover = false; repaint(); }

    void mouseDown (const juce::MouseEvent& event) override
    {
        if (event.mods.isPopupMenu())
        {
            if (_on_context_menu)
                _on_context_menu();
            return;
        }
        _down_position = event.position;
        _dragged = false;
    }

    // 第 20 轮（用户问题 13）：折叠头也能拖动——拖动 = 整组上下移动。
    void mouseDrag (const juce::MouseEvent& event) override
    {
        if (event.mods.isPopupMenu())
            return;
        if (! _dragged)
        {
            if (event.position.getDistanceFromOrigin() < 4.0f
                && (event.position - _down_position).getDistanceFromOrigin() < 4.0f)
                return;
            _dragged = true;
            if (_on_drag_start)
                _on_drag_start (event);
            return;
        }
        if (_on_drag_move)
            _on_drag_move (event);
    }

    void mouseUp (const juce::MouseEvent& event) override
    {
        if (event.mods.isPopupMenu())
            return;

        //======================================================================
        // 第 56 轮：与 TrackRowComponent::mouseUp **同一个坑** ——
        // `on_drag_end` / `on_rename` / `on_toggle` 都可能写模型 → `RebuildRows()`
        // 把本行销毁。旧代码在 `on_drag_end(event)` 之后还去写 `_dragged = false`
        // （访问已释放的 this）。修法一致：**先取局部量 → 先复位自己 → 再执行**。
        //======================================================================
        const bool dragged = _dragged;
        const int clicks = event.getNumberOfClicks();
        auto on_drag_end = _on_drag_end;
        auto on_rename = _on_rename;
        auto on_toggle = _on_toggle;

        _dragged = false;      // ← 先复位（此刻 this 还活着）

        if (dragged)
        {
            if (on_drag_end)
                on_drag_end (event);
            return;
        }
        // 没拖动 = 普通的单击/双击（折叠/重命名）。
        if (clicks >= 2)
        {
            if (on_rename)
                on_rename();
            return;
        }
        if (on_toggle)
            on_toggle();
    }

    // 第 20 轮（用户问题 13）：折叠头的拖动回调（由 TrackListComponent 注入）。
    std::function<void (const juce::MouseEvent&)> _on_drag_start;
    std::function<void (const juce::MouseEvent&)> _on_drag_move;
    std::function<void (const juce::MouseEvent&)> _on_drag_end;

private:
    int _module_id = 0;
    juce::String _name;
    int _colour = 0;
    int _member_count = 0;
    bool _folded = false;
    bool _hover = false;
    juce::Point<float> _down_position;
    bool _dragged = false;
    std::function<void()> _on_toggle;
    std::function<void()> _on_rename;
    std::function<void()> _on_context_menu;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ModuleRowComponent)
};
} // namespace

//==============================================================================
// 折叠组的占位行（用户问题 7）：**完全空白**，但必须占满一个轨道高度，
// 否则左侧行数与右侧 lane 数不一致 → 展开后整体错位。
void TrackListComponent::PlaceholderRowComponent::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(), kRowBackgroundColour());
    // 只保留模块竖条（让用户看出这一段属于哪个折叠组），其余全部留空。
    if (_show_group_spine)
    {
        g.setColour (_colour.withAlpha (0.55f));
        g.fillRect (0, 0, 4, getHeight());
    }
}

//==============================================================================
TrackListComponent::TrackListComponent(ProjectModel& model)
    : _model (model)
{
    // 第 18 轮（用户问题 4）：不再使用独立标题行——标题行会把左侧顶部区域
    // 撑高、让右侧 lane 整体错位。按钮文字已自解释，顶部区域只放按钮。
    _new_track_button.setButtonText (u8"新建");
    _new_track_button.setTooltip (u8"新建轨道");
    _new_track_button.onClick = [this] { ShowAddTrackMenu(); };
    addAndMakeVisible (_new_track_button);

    // 第 15 轮（用户问题 5）：一键把选中的多条轨道绑定成一组（可折叠）。
    _link_button.setButtonText (u8"绑定");
    _link_button.setTooltip (u8"把选中的多条轨道绑定成一组（Ctrl+点击可多选）");
    _link_button.onClick = [this] { BindSelectedTracks(); };
    addAndMakeVisible (_link_button);

    _delete_button.setButtonText (u8"删除");
    _delete_button.setTooltip (u8"删除选中的轨道");
    _delete_button.onClick = [this] { RemoveSelectedTrack(); };
    addAndMakeVisible (_delete_button);

    // 第 28 轮（用户要求）："主组"按钮**已从轨道栏工具条移除**，挪到组管理器窗口里
    // （`GroupManagerWindow` 的用户要求：那个按钮做的是"把 Master Bus 变成一个普通组"，
    //  属于"组"的操作，放在组管理器才找得到）。实现仍是本类的
    //  `ConvertMasterBusToGroup()`（第 800 行附近），由 MainComponent 从组管理器回调过来。

    _empty_label.setText (u8"暂无轨道", juce::dontSendNotification);
    _empty_label.setJustificationType (juce::Justification::centred);
    august::ui::Theme::BindColour (_empty_label, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    addAndMakeVisible (_empty_label);

    addAndMakeVisible (_viewport);
    // 第 119 轮（用户："点击轨道头区域空白处要取消选中所有轨道"）：
    // 行容器铺满整个视口，点在行下方的空白处时事件落在容器上，
    // 不转发给本组件 → 选中永远清不掉。加一个非递归鼠标监听即可。
    _rows_container.addMouseListener (this, false);
    _viewport.setViewedComponent (&_rows_container, false);
    _viewport.setScrollBarsShown (true, false);

    _model.AddModelListener (this);
    RebuildRows();
    august::AppLog::CheckHeap ("05: TrackListComponent 构造完成");

    // 第 97 轮：30Hz。轨道头闪白的"变淡"过程原来只有 15 帧/秒，看起来一顿一顿；
    // 配合下面的局部重绘（不再整行刷），频率翻倍反而更省 CPU。
    // 旋钮/绑定刷新仍只每 4 tick 做一次（≈132ms），不受影响。
    startTimer (33);
}

TrackListComponent::~TrackListComponent()
{
    stopTimer();
    _model.RemoveModelListener (this);
}

void TrackListComponent::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(), kBackgroundColour());
    g.setColour (kBorderColour());
    g.drawRect (getLocalBounds());
    // 第 20 轮（用户问题 13）：拖动重排时的落点指示线。
    PaintDragIndicator (g);
}

void TrackListComponent::resized()
{
    auto area = getLocalBounds().reduced (kTrackListSideMargin, 0);

    // 用户问题 4（第 18 轮）：**顶部区域高度必须与右侧时间线一致**，
    // 否则左侧轨道行与右侧 lane 整体错位（旧实现是 22px 标题 + 84px 按钮 = 106px，
    // 而右侧是 24 + 112 = 136px，差 30px）。
    // 现在：标题行去掉（按钮自解释），按钮直接占满 kTopAreaHeight 的 2 行 × 3 列，
    // 左右两侧第一个轨道行/第一条 lane 都从 y = kTopAreaHeight 开始。
    auto toolbar = area.removeFromTop (kTrackToolbarHeight);
    auto toolbar_top = toolbar.removeFromTop (toolbar.getHeight() / 2);
    // 第 20 轮（用户问题 11）：调音台按钮删除后，顶部区域改为 2 行 × 2 列
    // （2 行 × 3 列会留下一个空位，视觉上像"少了一个按钮"）。
    const int half_top = toolbar_top.getWidth() / 2;
    _new_track_button.setBounds (toolbar_top.removeFromLeft (half_top).reduced (3, 2));
    _link_button.setBounds (toolbar_top.reduced (3, 2));
    // 第 28 轮："主组"按钮已挪到组管理器，底行只剩"删除轨道" → 让它占满整行
    // （原来 2 列布局会在左边留一个空位，看起来像少了个按钮）。
    _delete_button.setBounds (toolbar.reduced (3, 2));
    _viewport.setBounds (area);

    // 第 19 轮：内容高度 = 共享 lane 列表总高。行高不固定（组头半高），
    // 且折叠后成员行**不占位**（空间彻底取消，下面内容上移）。
    const int content_height = GetLaneListHeight (_lanes);
    _rows_container.setSize (_viewport.getWidth(),
                             juce::jmax (content_height, _viewport.getHeight()));
    // 第 116 轮（用户参考图 2："拖动分界，所有轨道头同步变长变短"）：
    // 行只在 RebuildRows 里排过一次，窗口/轨道栏宽度变化后行宽会**停在旧值**。
    // 这里只把各行（轨道行 / 组头 / 占位行）的宽度同步到新值 ——
    // 不重建组件（重建会销毁正在拖动的行，还会闪一下）。
    if (_rows_container.getWidth() != _last_row_width)
    {
        _last_row_width = _rows_container.getWidth();
        for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
            if (auto* child = _rows_container.getChildComponent (i))
                child->setBounds (0, child->getY(), _last_row_width, child->getHeight());
    }
    _empty_label.setBounds (area);
}

//==============================================================================
TrackListComponent::TrackRowComponent::TrackRowComponent (int track_id,
                                                         ProjectModel& model,
                                                         std::function<void (int, bool)> on_select,
                                                         std::function<void (int)> on_context_menu,
                                                         std::function<void (int)> on_route,
                                                         std::function<void (int)> on_arm_changed,
                                                         DragCallbacks drag)
    : _track_id (track_id),
      _model (model),
      _on_select (std::move (on_select)),
      _on_context_menu (std::move (on_context_menu)),
      _on_arm_changed (std::move (on_arm_changed)),
      _drag (std::move (drag))
{
    // 第 10 轮：pattern 轨道是纯循环容器，不拥有混音图。
    // 第 12 轮：自动化轨道同样无法混音。
    // 第 49 轮（用户要求"去掉 Auto 轨道上的 MSR 按钮、去掉 pattern 轨道上的 R 按钮"）：
    //   这两类轨道**没有混音总线**（没有推子/声像/静音/独奏），所以 M / S / R 三个按钮
    //   对它们全都没有意义 —— 一并隐藏（而不是只藏 R）。判据统一用这一个布尔量。
    const auto route_type = (TrackType) (int) _model.GetTrack (_track_id).getProperty (kPropTrackType);
    const bool has_mixer_bus = route_type != TrackType::kPattern
                               && route_type != TrackType::kAutomation;
    // 第 103 轮 c（用户："pattern 本体的混音图本质上是一个组的混音图……点击
    // pattern 的 R 会打开它"）：pattern 行现在有混音本体（关联组）—— R 打开
    // 那个组的图，两个旋钮默认拧组里 Fader 的音量/声像。M/S 仍然没有
    //（静音/独奏是 pattern 内每个轨道各自的，见 pattern 编辑器）。
    const bool is_pattern_row = (route_type == TrackType::kPattern);
    const bool show_route = has_mixer_bus || is_pattern_row;

    // ★ 第 103 轮 c：`addAndMakeVisible()` 等价于 addChildComponent + setVisible(true)
    // —— 它在上面每个按钮的 `setVisible(...)` **之后**调用，把 M/S/R/● 又全部显示出来
    // （自动化轨道因此一直带着 M/S/R，与第 49 轮的要求矛盾）。这里在构造末尾统一
    // 重设一次可见性，保证"按类型隐藏"真的生效。
    const bool show_arm = route_type == TrackType::kInstrument || route_type == TrackType::kAudio;

    // 第 103 轮 d（用户："让 pattern 可以 M/S"）：pattern 本体行也要 M/S。
    // 面板的语义 = **整个 pattern**（静音/独奏它这一路）—— 引擎按"父 pattern 轨
    // 可听性"把结果传给内部每条轨道（IsNestedTrackAudible 已在用 IsTrackAudible）。
    const bool show_mute_solo = has_mixer_bus || is_pattern_row;

    _mute_button.setButtonText ("M");   // 第 117 轮：通用术语不译
    _mute_button.setTooltip (is_pattern_row ? juce::String (u8"静音整个 pattern")
                                            : juce::String (u8"静音"));
    _mute_button.setVisible (show_mute_solo);
    // 第 35 轮：同 ●（读成员 -> 写模型），避免"写模型触发重建后还用 this"。
    _mute_button.onClick = [this]
    {
        const int id = _track_id;
        _model.BeginUndoTransactionIfIdle ("mute track");   // 第 98 轮
        _model.SetTrackMuted (id, ! _model.IsTrackMuted (id));
    };
    addAndMakeVisible (_mute_button);

    _solo_button.setButtonText ("S");
    _solo_button.setTooltip (is_pattern_row ? juce::String (u8"独奏整个 pattern")
                                            : juce::String (u8"独奏"));
    _solo_button.setVisible (show_mute_solo);
    _solo_button.onClick = [this]
    {
        const int id = _track_id;
        _model.BeginUndoTransactionIfIdle ("solo track");   // 第 98 轮
        _model.SetTrackSoloed (id, ! _model.IsTrackSoloed (id));
    };
    addAndMakeVisible (_solo_button);

    _route_button.setButtonText ("R");
    _route_button.setVisible (show_route);
    _route_button.setTooltip (juce::String (u8"路由"));
    _route_button.onClick = [on_route, track_id] { on_route (track_id); };
    addAndMakeVisible (_route_button);

    // ---- 第 34 轮（MIDI 录制）：录音预备（●） ----
    // 第 54 轮：**音频轨也显示**（用户要求"音频录制"）——
    // 点亮音频轨的 ● = 录音频输入；点亮乐器轨的 ● = 录 MIDI 演奏。
    _arm_button.setButtonText (u8"●");
    _arm_button.setTooltip (u8"录音预备：点亮后，开录音时本轨会采集"
                            u8"（音频轨 = 音频输入；乐器轨 = MIDI 演奏）并落成片段");
    // 第 103 轮 g（用户："让轨道头不再默认显示没有被点亮的录制标记"）：
    // ● 只在**已点亮**（本轨是录音目标）时显示；创建标记 = 把录音按钮拖到本轨，
    // 删除 = 点亮着的 ●。未点亮时轨道头不再出现灰色的 ●。
    _arm_button.setVisible ((route_type == TrackType::kInstrument
                             || route_type == TrackType::kAudio)
                            && _model.IsTrackArmed (track_id));
    _arm_button.setWantsKeyboardFocus (false);
    // 第 35 轮（崩溃修复）：回调里**先把要用的东西全部读进局部量**，模型写入之后
    // 绝不再碰 this 的成员、也不再自己 repaint（重画由模型监听器负责）。
    // 为什么：写模型会同步触发监听器链，一旦某个监听器重建了行，this 就已经失效
    // （用户实测"每次开关录音预备必崩"就是这一条）。
    // 第 103 轮 e（用户："点击轨道头上的指示可以删除这个标记，这时它不再为
    // 录音目标"）：● 不再用来**创建**标记（创建 = 把录音按钮拖到本轨），
    // 点击只做"删除"。仍然是先把要用的都读进局部量再写模型（第 35 轮 UAF 坑）。
    _arm_button.onClick = [this]
    {
        const int id = _track_id;
        const bool was_armed = _model.IsTrackArmed (id);
        const auto notify = _on_arm_changed;      // 拷贝一份（之后不再读成员）
        if (was_armed)
            _model.SetTrackArmed (id, false);     // 触发监听器 -> 只重画本行
        if (was_armed && notify)
            notify (id);
    };
    addAndMakeVisible (_arm_button);

    // ---- 第 103 轮 g（用户："给 Auto 轨道加一个开关，关闭时不再影响参数"）----
    // 只在自动化轨道行显示；关 = 该轨曲线不进播放快照（引擎侧过滤），
    // 参数彻底不被它驱动；开 = 恢复。属性持久化（旧工程默认开）。
    if (route_type == TrackType::kAutomation)
    {
        // 第 105 轮（用户："旁通按钮应该只显示 M，且默认关闭，打开才禁用，可以对应
        // 其他轨道的操作"）：按钮语义 = **旁通自动化**（对齐 M/S 的操作直觉）。
        // 默认不点亮 = 自动化生效；点亮（橙） = 本轨曲线暂停驱动参数。
        _auto_switch_button.setButtonText ("M");
        _auto_switch_button.setWantsKeyboardFocus (false);
        _auto_switch_button.setTooltip (juce::String (u8"旁通自动化"));
        _auto_switch_button.onClick = [this]
        {
            // 第 35 轮铁律：先把要用的读进局部量，写模型后绝不再碰 this。
            const int id = _track_id;
            const bool now_on = _model.IsTrackAutoEnabled (id);
            _model.BeginUndoTransactionIfIdle ("toggle automation track");
            _model.SetTrackAutoEnabled (id, ! now_on);
        };
        addAndMakeVisible (_auto_switch_button);
    }

    // ---- 第 117 轮：纵向折叠按钮 ----
    // 语义 = "这条轨道在轨道栏/编辑区里只占半高"，与组的折叠是两件事。
    // 参考图：展开时箭头在行尾最下方（▲），折叠后变成一行（▼）。
    {
        const bool collapsed = _model.IsTrackCollapsed (_track_id);
        _fold_button.setButtonText (juce::String::charToString (collapsed ? (juce_wchar) 0x25bc : (juce_wchar) 0x25b2));
        _fold_button.setTooltip (collapsed ? juce::String (u8"展开轨道（恢复整行高度）")
                                           : juce::String (u8"折叠轨道（只占半行）"));
        _fold_button.setWantsKeyboardFocus (false);
        // 第 35 轮铁律：先读局部量，写模型后不再碰 this。
        _fold_button.onClick = [this]
        {
            const int id = _track_id;
            const bool now = _model.IsTrackCollapsed (id);
            _model.BeginUndoTransactionIfIdle (juce::String (u8"折叠轨道"));
            _model.SetTrackCollapsed (id, ! now);
        };
        addAndMakeVisible (_fold_button);
    }

    // ---- 第 24 轮（用户要求）：轨道头两个可绑定旋钮 ----
    // 纯容器轨道（pattern / 自动化）没有混音链，不显示旋钮。
    // 第 44 轮（用户要求）：**打开轨道头旋钮** —— 它们现在是"用户可自绑的通用旋钮"
    // （绑定菜单里可选轨道音量/声像，也可选本轨任意节点的任意参数）。
    // 第 24 轮那次"疑似启动崩溃"关掉开关的临时措施到此结束：本轮已做启动冒烟验证。
    constexpr bool kEnableTrackHeaderKnobs = true;
    // 第 103 轮 c：pattern 行也显示两个旋钮（默认拧关联组的 Fader）。
    const bool has_mixer = kEnableTrackHeaderKnobs && (has_mixer_bus || is_pattern_row);
    for (int slot = 0; slot < 2; ++slot)
    {
        auto& knob = slot == 0 ? _knob_a : _knob_b;
        knob.setVisible (has_mixer);
        // 第 35 轮：外观/手感统一由 AugustKnob 的构造函数负责（底部死区 300°、
        // Shift 精调、滚轮 1%）。这里只设颜色与回调。
        knob.setColour (juce::Slider::rotarySliderFillColourId,
                        slot == 0 ? juce::Colour (0xff5fd08a) : juce::Colour (0xff4a90d9));  // theme-ok: A/B 旋钮识别色
        knob.setColour (juce::Slider::rotarySliderOutlineColourId,
                        august::ui::Theme::Current().grid_line);  // theme-ok: 每帧由主题取
        knob.setVelocityBasedMode (false);
        knob.setTooltip (slot == 0 ? juce::String (u8"轨道旋钮 A（右键换绑定；Shift 精调）")
                                   : juce::String (u8"轨道旋钮 B（右键换绑定；Shift 精调）"));
        knob.onValueChange = [this, slot] { ApplyKnobValue (slot, slot == 0 ? _knob_a.getValue()
                                                                           : _knob_b.getValue()); };
        knob.onDragStart = [this] { _model.BeginUndoTransaction ("track knob"); };
        knob.OnRightClick = [this, slot] { ShowKnobMenu (slot); };
        // 第 50 轮（"写入控制点时手动不应该被控制"）：松手 / 滚轮结束 = 手动操作结束。
        // 传空串给引擎 = 撤销遮挡，自动化重新接管（拖动期间由 ApplyKnobValue 声明）。
        knob.OnEditingFinished = [this]
        {
            if (_on_automation_override != nullptr)
                _on_automation_override (juce::String());
        };
        addAndMakeVisible (knob);
    }
    // 第 103 轮 c：统一重设可见性（见上面 show_route 处的说明）。
    _mute_button.setVisible (show_mute_solo);
    _solo_button.setVisible (show_mute_solo);
    _route_button.setVisible (show_route);
    UpdateArmAndAutoVisibility();
    _knob_a.setVisible (has_mixer);
    _knob_b.setVisible (has_mixer);

    RefreshKnobs();

}

void TrackListComponent::TrackRowComponent::resized()
{
    //==========================================================================
    // 第 123 轮：按用户复核意见收紧
    //   · 名字条**始终 16px**（= 折叠行高 32 的一半），两种状态都一样；
    //     其余控件占满剩下的位置（展开 48 / 折叠 16）。
    //   · 右列 R 比 ▲/▼ 高（结构按钮是主操作，箭头只是折叠）；
    //   · 纯 M/S/R（隐藏旋钮）的阈值更短：要拖得更窄才切换；
    //   · 折叠行本身始终 32px（= 普通行 64 的一半），见 LaneLayout。
    //==========================================================================
    const int w = getWidth();
    const int h = getHeight();
    const bool tall = h >= LaneHeight() * 3 / 4;   // 第 125 轮：动态行高

    constexpr int kLeftPad = 10;
    constexpr int kRightPad = 3;
    constexpr int kGap = 3;
    constexpr int kNameH = 16;              // 折叠行高 32 的一半
    const int content_y = kNameH;
    const int content_h = h - kNameH;
    const int usable = juce::jmax (0, w - kLeftPad - kRightPad);

    _button_block_x = w;

    constexpr int kKnobGap = 14;
    constexpr int kLabelH = 11;

    if (tall)
    {
        // 第 123 轮起阈值 130（比 122 轮的 150 更短）；第 124 轮轨道栏
        // 最小宽度放宽到 96，因此"最短长度"状态在拖到最窄时一定会出现。
        const bool compact = usable < 130;
        const int col_w = compact ? juce::jmax (18, (usable - kGap) / 2) : 30;
        const int block_w = col_w * 2 + kGap;
        const int block_x = compact ? kLeftPad : w - block_w - kRightPad;
        const int col1_x = block_x;
        const int col2_x = block_x + col_w + kGap;

        // 左列 M/S 等分；右列 R 占 62%、箭头占其余。
        const int left_cell_h = juce::jmax (8, (content_h - kGap * 3) / 2);
        const int r_h = juce::jmax (10, (int) ((content_h - kGap * 3) * 0.62f));
        const int fold_h = juce::jmax (8, content_h - kGap * 3 - r_h);
        const int row1_y = content_y + kGap;

        _mute_button.setBounds (col1_x, row1_y, col_w, left_cell_h);
        _solo_button.setBounds (col1_x, row1_y + left_cell_h + kGap, col_w, left_cell_h);
        _route_button.setBounds (col2_x, row1_y, col_w, r_h);
        _fold_button.setBounds (col2_x, row1_y + r_h + kGap, col_w, fold_h);
        _auto_switch_button.setBounds (col1_x, row1_y, col_w, left_cell_h);
        _button_block_x = block_x;

        // 第 124 轮（用户："主界面轨道旋钮有点小" + "在名字栏的中间至最右边显示"）：
        // A/B 标签搬进名字条右半（paint 里画），内容区不再被两条标签切掉，
        // 旋钮因此能吃满整个 48px 高度；两个旋钮从名字栏中部起并排到按钮块左边。
        // 第 134 轮（用户："让轨道头旋钮离左端再远一点"）：旋钮单独用一个更大的
        // 左边距（kKnobLeftPad），不再复用按钮区的 kLeftPad —— 以前旋钮几乎贴着
        // 轨道栏左边缘，和名字条上的录音圆点/拖动手柄挤在一起。
        constexpr int kKnobLeftPad = 16;
        const int knob_area_w = juce::jmax (0, block_x - kKnobLeftPad - 6);
        // 第 125 轮：旋钮再大一丢丢（32 -> 36）并**向左对齐**。
        int knob_size = juce::jmin (36, content_h - 6);
        knob_size = juce::jlimit (0, 36, juce::jmin (knob_size, (knob_area_w - kKnobGap) / 2));

        if (! compact && knob_size >= 16)
        {
            const int knob_left = kKnobLeftPad;
            const int knob_y = content_y + (content_h - knob_size) / 2;
            _knob_a.setBounds (knob_left, knob_y, knob_size, knob_size);
            _knob_b.setBounds (knob_left + knob_size + kKnobGap, knob_y, knob_size, knob_size);
        }
        else
        {
            _knob_a.setBounds (0, -30, 20, 20);
            _knob_b.setBounds (0, -30, 20, 20);
        }
    }
    else
    {
        // 折叠：名字 16px 在上，一行按钮占满剩下的 16px。
        const int row_y = content_y + 1;
        const int row_h = juce::jmax (10, content_h - 2);
        const int fold_w = 24;
        const int three_w = juce::jmax (0, w - kLeftPad - kRightPad - fold_w - kGap);
        const int cell_w = juce::jlimit (16, 44, (three_w - kGap * 2) / 3);

        int x = kLeftPad;
        _mute_button.setBounds (x, row_y, cell_w, row_h); x += cell_w + kGap;
        _solo_button.setBounds (x, row_y, cell_w, row_h); x += cell_w + kGap;
        _route_button.setBounds (x, row_y, cell_w, row_h);
        _fold_button.setBounds (w - fold_w - kRightPad, row_y, fold_w, row_h);
        _auto_switch_button.setBounds (_mute_button.getX(), row_y, cell_w, row_h);
        _button_block_x = _fold_button.getX();

        _knob_a.setBounds (0, -30, 20, 20);
        _knob_b.setBounds (0, -30, 20, 20);
    }

    // 录音预备（●）：名字左侧的小圆点。
    _arm_button.setBounds (8, 2, 14, 14);
}

//==============================================================================
// 第 93 轮（用户第 9 项）：轨道"发声即变白、随后慢慢恢复"。
//
// 阈值取 0.02（≈ -34 dBFS）：正常演奏一定超过它，而底噪/混响尾巴不会一直点亮。
// 变白是**瞬间**的（`jmax` 直接拉到 1），恢复是逐帧乘 0.90（66ms 一拍 ≈ 0.4 秒
// 从全亮回到看不见），与用户给的参考图"闪一下再缓出"一致。
//==============================================================================
void TrackListComponent::TrackRowComponent::TickOnset (bool has_onset) noexcept
{
    //==========================================================================
    // 第 94 轮（用户第 2 项）：闪白只由**音符开头 / 音频片段开头**触发。
    //
    // 旧实现看 GetTrackPeak()：长音持续时电平一直在阈值之上，轨道头就一直亮着，
    // 完全看不出"这是第几个音的起音"。用户要的是：每个开头瞬间最亮、随后快速衰减；
    // 衰减途中如果又来了一个开头，立刻重新拉到最亮。
    //
    // 0.82 / 66ms ≈ 0.55 秒从全亮回落到看不见 —— 比"慢慢恢复"快，但肉眼看得到下落。
    //==========================================================================
    // 第 97 轮：timer 提到 30Hz，衰减系数按 sqrt(0.82) 换算，
    // 保证"全亮 -> 看不见"的总时长与 15Hz 版一致，但帧数翻倍、过渡更顺滑。
    constexpr float kDecayPerTick = 0.905f;
    const float before = _flash;

    if (has_onset)
        _flash = 1.0f;
    else
        _flash *= kDecayPerTick;

    // 尾部直接归零：旧版在变化 < 0.02 后就不再 repaint，但 _flash 还停在 ~0.1，
    // 于是轨道头会长期挂着一层擦不掉的淡白（父行因其它原因重绘时又画出来）。
    // 第 99 轮（用户"缓出后有颜色跳跃"）：归零阈值 0.05 -> 0.008。
    // 最后一帧叠白 alpha = 0.62 * 0.008 ≈ 0.5%，与默认肉眼无差，不再跳变。
    if (_flash < 0.008f)
        _flash = 0.0f;

    //--------------------------------------------------------------------------
    // 第 97 轮（本项性能核心）：**只重绘左侧信息区**。
    // 旧实现 repaint() 无参数 = 整行脏区，JUCE 会把右侧 5 个子控件
    //（mute/solo/route + 两个自绘旋钮）连同父行 paint 一起重绘，7 轨 × 30Hz
    // 时消息线程明显发涩，这就是"变淡帧率低"。
    // 这里取所有右侧控件的最小 x 作为脏区右边界，只刷名称/颜色条/类型文字。
    //--------------------------------------------------------------------------
    const int flash_w = FlashOverlayWidth();
    // 名字条不闪，脏区从它下面开始（避免文字被擦成白底）。
    // 第 99 轮：亮度判据同步降到 0.004，衰减尾巴连续（不再"卡住一截再突然消失"）。
    const bool changed = has_onset || std::abs (_flash - before) > 0.004f
                         || (before > 0.0f && _flash <= 0.0f);
    if (changed)
        repaint (0, kNameHeight, flash_w, getHeight() - kNameHeight);
}

int TrackListComponent::TrackRowComponent::FlashOverlayWidth() const noexcept
{
    // 第 123 轮：闪白改为"名字条以下整行"，所以脏区宽度就是整行宽。
    return getWidth();
}

float TrackListComponent::TrackRowComponent::DebugMeasureBodyBrightness()
{
    if (getWidth() <= 0 || getHeight() <= kNameHeight + 2)
        return 0.0f;
    const auto img = createComponentSnapshot (getLocalBounds(), false);
    // 名字条下面第 1~2px 还没摆按钮/旋钮，是整条连续的背景：取这里最能直接
    // 反映"闪白有没有画出来"（控件盖住的中间区域会稀释平均值）。
    const int y = kNameHeight + 1;
    double sum = 0.0;
    int count = 0;
    for (int x = 7; x < getWidth() - 7; x += 2)
    {
        const auto c = img.getPixelAt (x, y);
        sum += (double) (c.getRed() + c.getGreen() + c.getBlue()) / (3.0 * 255.0);
        ++count;
    }
    return count > 0 ? (float) (sum / (double) count) : 0.0f;
}

void TrackListComponent::TrackRowComponent::paintOverChildren (juce::Graphics&)
{
    // 第 125 轮：闪白已移到 paint()，这里不再覆盖子控件。
}

void TrackListComponent::TrackRowComponent::UpdateNameTooltip (
    const juce::String& name, const juce::ValueTree& node)
{
    juce::String tip = name;
    if (node.isValid())
    {
        const auto type_text = GetTypeText ((TrackType) (int) node.getProperty (kPropTrackType));
        if (type_text.isNotEmpty())
            tip += "  |  " + type_text;
        if (node.hasProperty (kPropPluginName))
            tip += "  |  " + node.getProperty (kPropPluginName).toString();
    }
    // setTooltip 是 SettableTooltipClient 的非 const 方法；这里只在文本真的变了
    // 才写，避免每次 paint 都触发 tooltip 更新（TooltipWindow 会重排）。
    if (getTooltip() != tip)
        setTooltip (tip);
}

void TrackListComponent::TrackRowComponent::paint (juce::Graphics& g)
{
    // ---- 第 99 轮：pattern 行模式（与主树行同一套视觉，只是数据源不同）----
    if (_pattern_clip_id != 0)
    {
        if (! _pattern_track_node.isValid())
            return;

        august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                        _selected ? kSelectedColour() : kRowBackgroundColour());

    // 第 125 轮（用户："让轨道头闪白在控件下方"）：闪白从 paintOverChildren
    // 搬进 paint —— paint 先于所有子控件绘制，白底自然落在旋钮/按钮下面，
    // 不会再把控件蒙成一片白。
    if (_flash > 0.0f)
    {
        g.setColour (august::ui::Theme::Shade (kRowBackgroundColour(), 0.9f).withAlpha (0.62f * _flash));
        g.fillRect (0, kNameHeight, getWidth(), getHeight() - kNameHeight);
    }
    // 第 125 轮（参考图 1："不要出现这种 UI 紧贴的情况"）：每行顶部留一条
    // 1px 分隔线，组头行 / 相邻轨道行不再糊在一起。
    g.setColour (august::ui::Theme::Current().group_header.withAlpha (0.45f));
    g.fillRect (0, 0, getWidth(), 1);

        const auto colour = juce::Colour ((juce::uint32) (int)
            _pattern_track_node.getProperty (kPropTrackColour));
        g.setColour (colour);
        g.fillRect (0, 0, 6, getHeight());

        const bool muted = _model.IsPatternTrackMuted (_pattern_clip_id, _pattern_track_id);
        const bool soloed = _model.IsPatternTrackSoloed (_pattern_clip_id, _pattern_track_id);
        juce::String name = _pattern_track_node.getProperty (kPropTrackName).toString();
        if (soloed)
            name += "  [S]";
        else if (muted)
            name += "  [M]";

        g.setColour (muted ? august::ui::Theme::Current().dim_text : august::ui::Theme::Current().text);
        g.setFont (august::ui::UiFontOptions (12.0f));
        g.drawText (name, juce::Rectangle<int> (10, 0, getWidth() - 16, getHeight() / 2),
                    juce::Justification::centredLeft, true);
        UpdateNameTooltip (name, _pattern_track_node);   // 第 103 轮 e

        g.setColour (august::ui::Theme::Current().dim_text);
        g.setFont (august::ui::UiFontOptions (9.0f));
        const auto type = (TrackType) (int) _pattern_track_node.getProperty (kPropTrackType);
        g.drawText (GetTypeText (type),
                    juce::Rectangle<int> (10, getHeight() / 2, getWidth() - 16, getHeight() / 2),
                    juce::Justification::centredLeft, true);

        // 第 103 轮（用户"S/M 有效但没有像主界面一样的显示"）：
        // 主树行的按钮状态色画在 paint 尾部 —— pattern 分支提前 return 漏掉了。
        // 这里补上同一套着色（按下 = 橙/金，未按 = 深灰）。
        const auto& t = august::ui::Theme::Current();
        _mute_button.setColour (juce::TextButton::buttonColourId,
                                muted ? t.warning : t.control_bg);
        _solo_button.setColour (juce::TextButton::buttonColourId,
                                soloed ? t.accent : t.control_bg);
        return;
    }

    const auto track = _model.GetTrack (_track_id);
    if (! track.isValid())
        return;

    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                        _selected ? kSelectedColour() : kRowBackgroundColour());

    // 第 172 轮（用户："轨道头闪白消失了"）：主树轨道行也在这里画闪白。
    // 第 125 轮把闪白从 paintOverChildren 搬进 paint 时只搬进了 pattern 分支，
    // 主轨道分支漏掉了 —— TickOnset 一直在衰减、repaint 也在跑，但画不出来。
    if (_flash > 0.0f)
    {
        g.setColour (august::ui::Theme::Shade (kRowBackgroundColour(), 0.9f).withAlpha (0.62f * _flash));
        g.fillRect (0, kNameHeight, getWidth(), getHeight() - kNameHeight);
    }

    // 模块竖条（第 7 轮）：轨道前侧显示所属模块颜色的竖条。
    const int module_id = _model.GetModuleIdOfTrack (_track_id);
    if (module_id > 0)
    {
        g.setColour (juce::Colour ((juce::uint32) _model.GetModuleColour (module_id)));
        g.fillRect (0, 0, 4, getHeight());
    }

    // 第 116 轮（用户参考图 2："组内轨道头块区…合起来与正常轨道等宽"）：
    // 属于某个组的轨道行整块铺一层很淡的组色 —— 组归属一眼可见，
    // 又不会盖掉按钮/旋钮（只染底色，文字色彩不变）。
    if (module_id > 0 && ! _selected)
    {
        g.setColour (juce::Colour ((juce::uint32) _model.GetModuleColour (module_id))
                         .withAlpha (0.10f));
        g.fillRect (getLocalBounds());
    }

    const auto colour = juce::Colour ((juce::uint32) (int) track.getProperty (kPropTrackColour));
    const auto type = (TrackType) (int) track.getProperty (kPropTrackType);
    // 组轨道特殊颜色（第 5 轮）。
    g.setColour (type == TrackType::kGroup ? juce::Colour (0xff7a8fa3) : colour);  // theme-ok: 轨道数据色
    g.fillRect (module_id > 0 ? 4 : 0, 0, 6, getHeight());

    // 第 103 轮（用户"给 module 加下分界线"）：本行是模块块的**最后一个成员**
    //（下一行不是同一模块）时，在行底画一条模块色分隔线，块与块的边界一目了然。
    {
        const auto all_tracks = _model.GetTracksTree();
        bool found = false;
        bool is_last_member = false;
        for (int i = 0; i < all_tracks.getNumChildren(); ++i)
        {
            const auto t = all_tracks.getChild (i);
            const int tid = (int) t.getProperty (kPropTrackId);
            if (! _model.IsTrackVisible (tid))
                continue;
            if (tid == _track_id)
            {
                found = true;
                continue;
            }
            if (found)
            {
                is_last_member = _model.GetModuleIdOfTrack (tid) != module_id;
                break;
            }
        }
        if (found && is_last_member && module_id > 0)
        {
            g.setColour (juce::Colour ((juce::uint32) _model.GetModuleColour (module_id))
                             .withAlpha (0.8f));
            g.fillRect (0, getHeight() - 2, getWidth(), 2);
        }
    }

    //==========================================================================
    // 第 116 轮（用户参考图）：名字在最上一行、类型缩成第二行小字，
    // 下半区整块留给两个旋钮与右侧按钮块；文字区宽度按按钮块左边界收，
    // 按钮块变化时文字自动跟着变宽变窄（参考图"最短长度"那条）。
    //==========================================================================
    //--------------------------------------------------------------------------
    // 第 118 轮（用户："展开版的旋钮和轨道类型文字重合"、"小字太多"）：
    // 名字与类型**同一行**（名字左、类型右对齐），行里不再有第二行小字，
    // 插件名只在 tooltip 里。这样下半区整块留给旋钮，绝不会压到类型文字。
    //--------------------------------------------------------------------------
    // 第 122 轮：名字独占最上面一条，横跨整行（按钮在下一行，不挤名字）。
    const auto name = track.getProperty (kPropTrackName).toString();
    const bool muted = _model.IsTrackMuted (_track_id);
    // 第 146 轮（冻结）：冻结轨在名字前加 ❄（指纹失配 = ❄?），颜色走主题 accent。
    const bool frozen = _is_frozen && _is_frozen (_track_id);
    const bool frozen_stale = frozen && _is_frozen_stale && _is_frozen_stale (_track_id);
    const juce::String display_name =
        frozen ? (frozen_stale ? juce::String (u8"❄? ") : juce::String (u8"❄ ")) + name
               : name;
    const int text_x = _arm_button.isVisible() ? 26 : 10;
    const bool tall_row = getHeight() >= LaneHeight() * 3 / 4;
    const int name_h = kNameHeight;

    // 第 124 轮：能显示旋钮时，名字只占名字条**左半**，右半让给 A/B 标签。
    // 第 125 轮：不再在轨道头显示 A/B 绑定的参数名，名字条整条都给名字。
    const int name_right = getWidth() - 4;
    g.setColour (frozen ? august::ui::Theme::Current().accent
                        : (muted ? august::ui::Theme::Current().dim_text
                                 : august::ui::Theme::Current().text));
    g.setFont (juce::FontOptions (12.5f * (float) august::GetUiFontScale()));
    g.drawText (display_name, juce::Rectangle<int> (text_x, 0, juce::jmax (0, name_right - text_x), name_h),
                juce::Justification::centredLeft, true);
    UpdateNameTooltip (display_name, track);   // 第 103 轮 e：悬停显示完整名称

    // 第 139 轮（用户："在内部有问题插件的轨道的 R 的右上角显示红色感叹号"）：
    // 该轨（含组）的节点图里只要有一个插件加载失败 / 音色恢复被跳过，就在这一行
    // 右上角钉一个红色感叹号 —— 用户不必进节点图才知道"这轨有问题"。
    if (august::TrackHasPluginProblem (_model, _track_id))
    {
        const float d = 12.0f;
        const juce::Rectangle<float> badge ((float) getWidth() - d - 4.0f, 1.0f, d, d);
        const auto& t = august::ui::Theme::Current();
        g.setColour (t.danger);
        g.fillEllipse (badge);
        g.setColour (august::ui::Theme::ReadableTextOn (t.danger));
        g.setFont (juce::Font (august::ui::UiFontOptions (9.5f)).boldened());
        g.drawText ("!", badge.toNearestInt(), juce::Justification::centred);
    }

    // M/S 按钮状态色（按下时高亮）。
    // 第 144 轮：M/S/A 与 pattern 分支、走带条、混音台共用同一套状态色。
    {
        const auto& t = august::ui::Theme::Current();
        const bool muted = _model.IsTrackMuted (_track_id);
        const bool soloed = _model.IsTrackSoloed (_track_id);
        const bool armed = _model.IsTrackArmed (_track_id);
        _mute_button.setColour (juce::TextButton::buttonColourId, muted ? t.warning : t.control_bg);
        _solo_button.setColour (juce::TextButton::buttonColourId, soloed ? t.accent : t.control_bg);
        _arm_button.setColour (juce::TextButton::buttonColourId, armed ? t.danger : t.control_bg);
        _arm_button.setColour (juce::TextButton::textColourOffId,
                               august::ui::Theme::ReadableTextOn (armed ? t.danger : t.control_bg));
    }
    // 第 125 轮：轨道头不再显示 A/B 控制参数名（旋钮绑定在右键菜单里看）。


}

//==============================================================================
// 第 24 轮（用户要求）：轨道头旋钮 —— 取值 / 刷新 / 应用 / 绑定菜单。
//
// 目标串语法**与自动化完全一致**（见 AudioEngine::ResolveAutomationTargets）：
//   track:<track_id>:volume | :pan        —— 轨道输出推子 / 声像
//   plugin:<track_id>:<node_id>:<param>   —— 该轨节点图里任意带参数的节点
// 于是"用户自己拖一个 vol / pan 节点再绑到轨道头"与"用默认的音量/声像"
// 走的是同一条代码路径，没有特例。
juce::String TrackListComponent::TrackRowComponent::GetKnobTargetString (int slot) const
{
    const auto track = _model.GetTrack (_track_id);
    const auto key = slot == 0 ? kPropKnobA : kPropKnobB;
    if (track.isValid() && track.hasProperty (key))
    {
        const auto stored = track.getProperty (key).toString();
        if (stored.isNotEmpty())
            return stored;
    }
    // 第 103 轮 c：pattern 行没有自己的推子 —— 两个旋钮默认拧的是关联组里
    // 那个 Fader（音量 / 声像）。用户仍可右键改绑到别的目标。
    if (IsPatternTrackRow())
    {
        const auto pattern_target = PatternKnobTarget (slot);
        if (pattern_target.isNotEmpty())
            return pattern_target;
    }
    return DefaultKnobTarget (slot, _track_id);
}

bool TrackListComponent::TrackRowComponent::IsPatternTrackRow() const
{
    const auto track = _model.GetTrack (_track_id);
    return track.isValid()
           && (TrackType) (int) track.getProperty (kPropTrackType) == TrackType::kPattern;
}

juce::String TrackListComponent::TrackRowComponent::PatternKnobTarget (int slot) const
{
    if (! IsPatternTrackRow())
        return {};
    const int group_id = _model.GetPatternGroupIdOfTrack (_track_id);
    if (group_id <= 0)
        return {};
    const auto* graph = _model.GetTrackGraph (group_id);
    if (graph == nullptr)
        return {};
    const auto fader = graph->FindFaderNode();
    if (fader == august::kInvalidNodeID)
        return {};
    // Fader 参数：0 = 音量，1 = 声像（与 MainComponent 的 track 旋钮查询一致）。
    return juce::String ("plugin:") + juce::String (group_id) + ":"
           + juce::String ((juce::int64) fader) + ":" + juce::String (slot == 0 ? 0 : 1);
}

bool TrackListComponent::TrackRowComponent::ResolveKnobTarget (int slot, double& min_v, double& max_v,
                                                               double& step, double& value,
                                                               juce::String& display) const
{
    const auto track = _model.GetTrack (_track_id);
    if (! track.isValid())
        return false;

    const auto tokens = juce::StringArray::fromTokens (GetKnobTargetString (slot), ":", "");
    if (tokens.size() >= 3 && tokens[0] == "track")
    {
        const bool is_pan = (tokens[2] == "pan");
        if (is_pan)
        {
            min_v = -1.0;
            max_v = 1.0;
        }
        else
        {
            // 第 59 轮：音量上限放到 +24 dB（与推子节点 kFader 的 Volume 参数一致）。
            // 原来夹在 1.0（= 0 dB），既和推子/模型矛盾，也让"推上去"永远到不了 0 dB 以上。
            min_v = 0.0;
            max_v = ProjectModel::kMaxTrackVolumeGain;
        }
        step = 0.01;
        // 第 47 轮：**优先取引擎里的实时值**（自动化写的是推子参数，模型不会跟着变）。
        // 查不到（没有推子节点 / 引擎侧还没建好）才回退到模型值。
        double live = 0.0;
        if (_on_query_track_param != nullptr
            && _on_query_track_param (_track_id, is_pan ? 1 : 0, live))
            value = live;
        else
            value = (double) track.getProperty (is_pan ? kPropTrackPan : kPropTrackVolume);
        display = DescribeKnobTarget (tokens);
        return true;
    }

    // 第 44 轮（用户要求）：**节点参数绑定**（内置节点 + 第三方插件）——
    // 统一用归一化 0..1（与自动化的 plugin: 曲线同量纲）。值从引擎问（由
    // MainComponent 注入的回调），因为插件参数的当前值只有处理器自己知道。
    if (tokens.size() >= 4 && tokens[0] == "plugin")
    {
        const auto node_id = (MixNodeID) tokens[2].getLargeIntValue();
        const int param_index = tokens[3].getIntValue();
        if (_on_query_knob_param == nullptr || param_index < 0)
            return false;
        double value01 = 0.0;
        if (! _on_query_knob_param ((int) node_id, param_index, value01))
            return false;
        min_v = 0.0;
        max_v = 1.0;
        step = 0.001;
        value = juce::jlimit (0.0, 1.0, value01);
        display = DescribeKnobTarget (tokens);
        // 完整刷新时（不是 30Hz 的值同步）顺便把参数名查出来，tooltip 更好读。
        if (_on_list_knob_params != nullptr)
            for (const auto& entry : _on_list_knob_params (_track_id))
                if (entry.node_id == (int) node_id && entry.index == param_index
                    && ! entry.name.isEmpty())
                {
                    display = entry.name;
                    break;
                }

        // 第 116 轮：pattern 行的两个旋钮默认拧的是关联组 Fader 的音量/声像，
        // 轨道头位置只有几十像素，显示"节点 10 参数 #0"没法看 —— 直接写中文短名。
        if (IsPatternTrackRow() && param_index <= 1)
        {
            const int group_id = _model.GetPatternGroupIdOfTrack (_track_id);
            const auto* group_graph = group_id > 0 ? _model.GetTrackGraph (group_id) : nullptr;
            if (group_graph != nullptr && group_graph->FindFaderNode() == node_id)
                display = param_index == 0 ? juce::String (u8"音量") : juce::String (u8"声像");
        }
        return true;
    }

    return false;
}

//==============================================================================
// 第 136 轮：旋钮中央的短标签。
//   · 轨道音量 / 声像        -> "VOL" / "PAN"
//   · 绑定到推子节点 0/1 号参数 -> 同上（它就是音量/声像）
//   · 绑定到别的节点/插件参数 -> 节点标题（插件名优先）压成 3~4 个大写字母
// 目的只有一个：**旋钮自己说明它现在拧的是什么**，用户改绑后不用右键才知道。
//==============================================================================
juce::String TrackListComponent::TrackRowComponent::KnobCenterText (int slot) const
{
    const auto tokens = juce::StringArray::fromTokens (GetKnobTargetString (slot), ":", "");
    if (tokens.size() >= 3 && tokens[0] == "track")
        return tokens[2] == "pan" ? juce::String ("PAN") : juce::String ("VOL");

    if (tokens.size() >= 4 && tokens[0] == "plugin")
    {
        const auto node_id = (MixNodeID) tokens[2].getLargeIntValue();
        const int param_index = tokens[3].getIntValue();
        const auto* graph = _model.GetTrackGraph (_track_id);
        const auto* node = graph != nullptr ? graph->GetNode (node_id) : nullptr;
        if (node != nullptr)
        {
            if (node->type == august::MixNodeType::kFader && param_index >= 0 && param_index <= 1)
                return param_index == 0 ? juce::String ("VOL") : juce::String ("PAN");

            juce::String base;
            if (node->plugin.IsSet() && node->plugin.name.isNotEmpty())
                base = node->plugin.name;
            else if (node->title.isNotEmpty())
                base = node->title;
            else
                base = august::MixNodeTypeDefaultTitle (node->type);

            // 压成 3~4 个大写字母：先去空格/连字符，再截断。
            base = base.retainCharacters ("abcdefghijklmnopqrstuvwxyz"
                                          "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789");
            base = base.toUpperCase();
            if (base.length() > 4)
                base = base.substring (0, 4);
            return base.isNotEmpty() ? base : juce::String ("PARAM");
        }
    }
    return {};
}

void TrackListComponent::TrackRowComponent::RefreshKnobs()
{
    for (int slot = 0; slot < 2; ++slot)
    {
        auto& knob = slot == 0 ? _knob_a : _knob_b;
        double min_v = 0.0, max_v = 1.0, step = 0.01, value = 0.0;
        juce::String display;
        const bool ok = ResolveKnobTarget (slot, min_v, max_v, step, value, display);

        _updating_knobs = true;
        // 第 45 轮：绑定名存进成员，供 paint 在旋钮下方显示（paint 里不查询）。
        (slot == 0 ? _knob_a_label : _knob_b_label) = ok ? display : juce::String (u8"未绑定");
        // 第 136 轮：旋钮中央那三个字母（VOL / PAN / 目标简写）。
        knob.SetCenteredText (ok ? KnobCenterText (slot) : juce::String (u8"—"));
        if (ok)
        {
            knob.setRange (min_v, max_v, step);
            // 第 59 轮：音量范围放宽到 +24 dB（线性 15.85）后，**线性刻度会把 0 dB
            // 挤到行程 6% 处**，衰减段几乎没有手感。用 skew 把 1.0（= 0 dB）放到
            // 行程中点附近：下半程 = 衰减（-inf..0 dB），上半程 = 提升（0..+24 dB）。
            if (max_v > min_v)   // 退化范围（min == max）不设 skew，避免除零
            {
                const auto t = juce::StringArray::fromTokens (GetKnobTargetString (slot), ":", "");
                const bool is_volume = (t.size() >= 3 && t[0] == "track" && t[2] == "volume");
                knob.setSkewFactorFromMidPoint (is_volume ? 1.0 : (min_v + max_v) * 0.5);
            }
            knob.setValue (value, juce::dontSendNotification);
            knob.setEnabled (true);
            knob.setTooltip (juce::String (slot == 0 ? juce::String (u8"A：") : "B: ") + display
                             + juce::String (u8"  ·  左键拖动调节，右键换绑定"));
        }
        else
        {
            // 第 103 轮 g（用户："轨道头悬停…看不见 A 旋钮的 [提示]"）：
            // 旧实现把解析失败的旋钮 setEnabled(false) —— JUCE 的鼠标事件会
            // 穿过 disabled 组件落到父行，于是悬停显示的是**行级**的轨道信息
            // 提示，旋钮自己的提示永远出不来。改成保持 enabled（悬停能看到
            // "目标已失效"提示 + 右键重绑），失效率由 _knob_*_resolved 记录，
            // 拖动的 ApplyKnobValue 解析失败本来就是无害 no-op。
            knob.setEnabled (true);
            knob.setTooltip (juce::String (u8"绑定目标已失效（右键重新绑定）"));
        }
        (slot == 0 ? _knob_a_resolved : _knob_b_resolved) = ok;
        _updating_knobs = false;
        knob.repaint();
    }
}

void TrackListComponent::TrackRowComponent::RefreshKnobValues()
{
    for (int slot = 0; slot < 2; ++slot)
    {
        auto& knob = slot == 0 ? _knob_a : _knob_b;
        if (! knob.isEnabled())
            continue;
        // 第 50 轮：手正在拧这个旋钮时**不要**把引擎值刷回来 ——
        // 否则录制自动化时旋钮会被曲线拽着跳，用户拧不动。
        if (knob.IsUserEditing())
            continue;
        double min_v = 0.0, max_v = 1.0, step = 0.01, value = 0.0;
        juce::String display;
        if (! ResolveKnobTarget (slot, min_v, max_v, step, value, display))
            continue;
        // 只在真的变了才设值，避免"设值 -> repaint -> 再设值"的抖动。
        if (std::abs (knob.getValue() - value) < 1.0e-9)
            continue;
        _updating_knobs = true;
        knob.setValue (value, juce::dontSendNotification);
        _updating_knobs = false;
        knob.repaint();
    }
}

// 第 47 轮：15Hz 周期刷新。两件事：
//  ① 值同步 —— 参数被自动化/插件自身改动时，旋钮跟着走（用户要求）；
//  ② 绑定重解析 —— 插件可能晚于轨道行加载，那时 ResolveKnobTarget 会失败、
//     旋钮被置灰显示"未绑定"；这里一旦解析成功就自动恢复（用户报告"重开工程绑定掉了"
//     多数是这个：绑定串其实还在，只是没人再解析一次）。
//==============================================================================
// 第 103 轮 g：● / Auto 开关的可见性同步。
//   · ●（录音标记）：只有**已点亮**（本轨是录音目标）才显示 —— 创建走拖放，
//     删除点 ●；没被选为目标时轨道头不再挂着灰色的 ●。
//   · Auto 开关：只在自动化轨道行显示，颜色跟随开关状态。
// 主列表由 30Hz 周期刷新（RefreshKnobValuesPeriodic）调用，拖放设完目标最迟
// ~130ms 后 ● 出现；pattern 编辑器在 RebuildTrackHeaderRows 里调用。
//==============================================================================
int TrackListComponent::s_debug_timer_ticks = 0;

void TrackListComponent::TrackRowComponent::UpdateArmAndAutoVisibility()
{
    const auto track = _model.GetTrackAnywhere (_track_id);
    if (! track.isValid())
        return;
    const auto type = (TrackType) (int) track.getProperty (kPropTrackType);

    const bool recordable = type == TrackType::kInstrument || type == TrackType::kAudio;
    _arm_button.setVisible (recordable && _model.IsTrackArmed (_track_id));

    const bool is_auto = type == TrackType::kAutomation;
    _auto_switch_button.setVisible (is_auto);
    if (is_auto)
    {
        // 第 105 轮：语义 = 旁通。enabled(生效) = 熄灭（深灰，同 M/S 底色）；
        // 旁通 = 点亮（橙，同静音的点亮色）。
        const bool enabled = _model.IsTrackAutoEnabled (_track_id);
        const auto& t = august::ui::Theme::Current();
        _auto_switch_button.setColour (juce::TextButton::buttonColourId,
                                       enabled ? t.control_bg : t.warning);
        _auto_switch_button.setColour (juce::TextButton::textColourOffId,
                                       august::ui::Theme::ReadableTextOn (enabled ? t.control_bg
                                                                                 : t.warning));
        _auto_switch_button.setTooltip (enabled
                                            ? juce::String (u8"旁通自动化（M）：点亮后本轨曲线暂停驱动参数")
                                            : juce::String (u8"自动化已旁通：点击恢复本轨曲线驱动参数"));
    }
}

void TrackListComponent::TrackRowComponent::RefreshKnobValuesPeriodic()
{
    for (int slot = 0; slot < 2; ++slot)
    {
        auto& knob = slot == 0 ? _knob_a : _knob_b;
        if (! knob.isVisible())
            continue;
        // 第 50 轮：手正在拧这个旋钮时不刷值（见 RefreshKnobValues 的说明）。
        if (knob.IsUserEditing())
            continue;

        double min_v = 0.0, max_v = 1.0, step = 0.01, value = 0.0;
        juce::String display;
        const bool ok = ResolveKnobTarget (slot, min_v, max_v, step, value, display);

        // 绑定"从无效变有效"（或名字变了）-> 走一次完整刷新（重建值域/提示/标签）。
        if (ok != (slot == 0 ? _knob_a_resolved : _knob_b_resolved)
            || (ok && display.isNotEmpty()
                && display != (slot == 0 ? _knob_a_label : _knob_b_label)))
        {
            RefreshKnobs();
            return;
        }
        if (! ok)
            continue;
        if (std::abs (knob.getValue() - value) < 1.0e-9)
            continue;

        _updating_knobs = true;
        knob.setValue (value, juce::dontSendNotification);
        _updating_knobs = false;
        knob.repaint();
    }
}

void TrackListComponent::TrackRowComponent::ApplyKnobValue (int slot, double value)
{
    if (_updating_knobs)
        return;

    // 第 47 轮（用户反馈"绑定到别的东西时音量被归零"）：
    // **只有用户真的在操作这个旋钮**才允许写下去。否则任何程序性 setValue
    // （刷新/重建/换绑定时的 setRange）一旦漏出通知，就会被误当成用户输入写进去。
    {
        auto& knob = slot == 0 ? _knob_a : _knob_b;
        if (! knob.IsUserEditing())
            return;
    }

    const auto tokens = juce::StringArray::fromTokens (GetKnobTargetString (slot), ":", "");
    if (tokens.size() >= 3 && tokens[0] == "track")
    {
        // 第 98 轮：一次拖动 = 一个事务（连续回调间隔 < 300ms 不切事务）。
        _model.BeginUndoTransactionIfIdle ("track knob");
        if (tokens[2] == "pan")
            _model.SetTrackPan (_track_id, value);
        else
            _model.SetTrackVolume (_track_id, value);

        // 第 42 轮（用户反馈"调整主轨道界面不会记录到最近更改中"）：
        // 轨道头旋钮调的**就是** `track:<id>:volume|pan` —— 这正是自动化能绑的目标，
        // 所以必须登记进"最近控件"，否则在自动化片段上右键时看不到它。
        // （节点图里的旋钮由 NodeGraphEditor 登记，这里补上主界面这一路。）
        const auto target = juce::String ("track:") + juce::String (_track_id) + ":" + tokens[2];
        RecentAutomationTargets::Record (
            (tokens[2] == "pan" ? juce::String ("Pan: Track ") : juce::String ("Volume: Track "))
                + juce::String (_track_id),
            target);
        // 第 50 轮：手正摸着这个目标 —— 让它的自动化暂时让位（不被曲线拽回去）。
        if (_on_automation_override != nullptr)
            _on_automation_override (target);
        // 第 47 轮：录制自动化（MainComponent 决定要不要真写）。
        if (_on_automation_write != nullptr)
            _on_automation_write (target, juce::jlimit (0.0, 1.0, value));
        return;
    }

    //==========================================================================
    // 第 44 轮（用户要求）：**节点参数绑定**（内置节点 + 第三方插件）。
    // 先推给 DSP（立刻听到），再登记进"最近控件"——这样自动化能直接侦测到
    // "主界面这个旋钮调的是哪个参数"，右键自动化片段就能绑它。
    // 值域是归一化 0..1（见 ResolveKnobTarget 的说明）。
    //==========================================================================
    if (tokens.size() >= 4 && tokens[0] == "plugin")
    {
        const auto node_id = (int) tokens[2].getLargeIntValue();
        const int param_index = tokens[3].getIntValue();
        if (param_index >= 0 && _on_push_node_param != nullptr)
            _on_push_node_param (node_id, param_index, juce::jlimit (0.0, 1.0, value));

        const auto target = juce::String ("plugin:") + juce::String (_track_id) + ":"
                            + juce::String ((juce::int64) node_id) + ":"
                            + juce::String (param_index);
        RecentAutomationTargets::Record (DescribeKnobTarget (tokens), target);
        // 第 50 轮：同上，手动优先。
        if (_on_automation_override != nullptr)
            _on_automation_override (target);
        // 第 47 轮：录制自动化。
        if (_on_automation_write != nullptr)
            _on_automation_write (target, juce::jlimit (0.0, 1.0, value));
        return;
    }
}

void TrackListComponent::TrackRowComponent::ShowKnobMenu (int slot)
{
    // 第 45 轮（用户要求）：把"最近更改"的三个目标也列出来 —— 与自动化绑定用同一份
    // 列表（RecentAutomationTargets），所以"你刚刚拧过哪个参数"两处看到的是同一批。
    const auto recent = RecentAutomationTargets::Get();   // 拷贝一份（菜单是异步的）

    juce::PopupMenu menu;
    const auto current = GetKnobTargetString (slot);

    menu.addSectionHeader (juce::String (slot == 0 ? u8"旋钮 A 的绑定" : u8"旋钮 B 的绑定"));
    // 第 26 轮（用户明确要求）：轨道头旋钮**只允许**调轨道音量/声像，
    // 不再提供"绑定到节点参数"。要控制节点图里的效果参数，去节点图窗口调。
    menu.addItem (1, juce::String (u8"轨道音量 (Volume)"), true, current.endsWith (":volume"));
    menu.addItem (2, juce::String (u8"轨道声像 (Pan)"), true, current.endsWith (":pan"));
    {
        int shown = 0;
        for (int i = 0; i < (int) recent.size() && shown < 3; ++i)
        {
            if (i == 0)
            {
                menu.addSeparator();
                menu.addSectionHeader (u8"最近控制");
            }
            menu.addItem (2000 + i, recent[(size_t) i].display_name);
            ++shown;
        }
    }

    menu.addSeparator();
    menu.addItem (4, juce::String (u8"恢复默认"));

    //==========================================================================
    // 第 44 轮（用户要求）：**本轨任意节点参数**都可以绑到这两个旋钮上
    // （内置节点 + 第三方插件）。列表由 MainComponent 注入的回调提供
    //（它持有 AudioEngine，才问得到插件参数名与当前值）。
    // 值域统一归一化 0..1，与自动化的 plugin: 曲线同量纲。
    //==========================================================================
    //==========================================================================
    // 第 45 轮（用户要求）：**把"最近更改"的三个目标也列出来** ——
    // 与自动化绑定用的是同一份列表（RecentAutomationTargets），
    // 所以"你刚刚拧过哪个参数"在自动化菜单和这里看到的是同一批。
    //==========================================================================

    std::vector<TrackListComponent::KnobParamEntry> bindable;
    if (_on_list_knob_params != nullptr)
        bindable = _on_list_knob_params (_track_id);
    if (! bindable.empty())
    {
        // 第 123 轮：全部参数收进「全部参数」→ 按节点分组，第一层不再铺几百项。
        juce::PopupMenu all_params;
        std::vector<int> node_order;
        for (const auto& entry : bindable)
            if (std::find (node_order.begin(), node_order.end(), entry.node_id) == node_order.end())
                node_order.push_back (entry.node_id);
        for (const int node_id : node_order)
        {
            juce::PopupMenu node_menu;
            for (int i = 0; i < (int) bindable.size(); ++i)
                if (bindable[(size_t) i].node_id == node_id)
                    node_menu.addItem (1000 + i, bindable[(size_t) i].name);
            if (node_menu.containsAnyActiveItems())
                all_params.addSubMenu (juce::String (u8"节点 #") + juce::String (node_id), node_menu);
        }
        menu.addSeparator();
        menu.addSubMenu (juce::String (u8"全部参数"), all_params);
    }

    // SafePointer：菜单是异步的，期间轨道行可能被重建（删轨道/折叠）。
    juce::Component::SafePointer<TrackRowComponent> safe (this);
    menu.showMenuAsync (
        juce::PopupMenu::Options().withTargetComponent (slot == 0 ? &_knob_a : &_knob_b),
        [safe, slot, bindable, recent] (int result)
        {
            auto* self = safe.getComponent();
            if (self == nullptr || result <= 0)
                return;

            const auto key = slot == 0 ? kPropKnobA : kPropKnobB;
            if (result == 1 || result == 2)
            {
                self->_model.BeginUndoTransaction ("bind track knob");
                auto track = self->_model.GetTrack (self->_track_id);
                if (track.isValid())
                {
                    // 第 103 轮 c：pattern 行的"音量/声像"= 关联组里 Fader 的那两项。
                    const auto target = self->IsPatternTrackRow()
                                            ? self->PatternKnobTarget (result == 1 ? 0 : 1)
                                            : DefaultKnobTarget (result == 1 ? 0 : 1, self->_track_id);
                    if (target.isNotEmpty())
                        track.setProperty (key, target, nullptr);
                }
                self->RefreshKnobs();
                if (self->_on_deselect_tracks)
                    self->_on_deselect_tracks();   // 第 46 轮：绑定后取消选中
                return;
            }
            // 最近更改：直接套用那一条的目标串（与自动化绑定完全同一个目标）。
            if (result >= 2000 && result < 2000 + (int) recent.size())
            {
                const auto& entry = recent[(size_t) (result - 2000)];
                self->_model.BeginUndoTransaction ("bind track knob to recent target");
                auto track = self->_model.GetTrack (self->_track_id);
                if (track.isValid() && entry.target.isNotEmpty())
                    track.setProperty (key, entry.target, nullptr);
                self->RefreshKnobs();
                if (self->_on_deselect_tracks)
                    self->_on_deselect_tracks();   // 第 46 轮：绑定后取消选中
                return;
            }
            if (result >= 1000 && result < 1000 + (int) bindable.size())
            {
                const auto& entry = bindable[(size_t) (result - 1000)];
                self->_model.BeginUndoTransaction ("bind track knob to node param");
                auto track = self->_model.GetTrack (self->_track_id);
                if (track.isValid())
                    track.setProperty (key,
                                       juce::String ("plugin:") + juce::String (self->_track_id)
                                           + ":" + juce::String ((juce::int64) entry.node_id)
                                           + ":" + juce::String (entry.index),
                                       nullptr);
                self->RefreshKnobs();
                if (self->_on_deselect_tracks)
                    self->_on_deselect_tracks();   // 第 46 轮：绑定后取消选中
                return;
            }
            if (result == 4)
            {
                self->_model.BeginUndoTransaction ("reset track knob");
                auto track = self->_model.GetTrack (self->_track_id);
                if (track.isValid())
                    track.removeProperty (key, nullptr);
                self->RefreshKnobs();
                if (self->_on_deselect_tracks)
                    self->_on_deselect_tracks();   // 第 46 轮：绑定后取消选中
                return;
            }
            // 第 26 轮：其余菜单项已移除 —— 旋钮只允许 音量/声像。
        });
}

void TrackListComponent::SetNodeParamCallbacks (
    std::function<std::vector<KnobParamEntry> (int)> list_params,
    std::function<bool (int, int, double&)> query_param,
    std::function<void (int, int, double)> push_param)
{
    OnListKnobParams = std::move (list_params);
    OnQueryKnobParam = std::move (query_param);
    OnPushNodeParam = std::move (push_param);
    // 刷到**已存在**的行（新建的行在实例化时用上面这三个字段）。
    // 第 46 轮：`push` 必须一起刷 —— 旧代码只刷了 list/query，导致
    // "轨道行先建好、回调后注入"时 `push` 是空的 → 转旋钮**完全没反应**（且静默）。
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
        {
            row->SetPushNodeParam (OnPushNodeParam);
            row->SetKnobParamCallbacks (OnListKnobParams, OnQueryKnobParam);
        }
}

void TrackListComponent::RefreshRowKnobs (int track_id, bool full_refresh)
{
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
    {
        auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i));
        if (row == nullptr || row->GetTrackId() != track_id)
            continue;
        if (full_refresh)
            row->RefreshKnobsForce();
        else
            row->RefreshKnobValues();
        row->repaint();
        return;
    }
}

void TrackListComponent::RefreshRowRepaint (int track_id)
{
    // 第 27 轮（崩溃加固）：静音/独奏按钮的视觉状态由 TrackRowComponent::paint
    // 直接从模型推导（看 IsTrackMuted/IsTrackSoloed 改按钮颜色），所以属性变化时
    // 只要那一行重画就够，**不需要** RebuildRows()。
    //
    // 旧实现让 muted/soloed 落到 RebuildRows()，也就是在静音按钮自己的 onClick
    // 里把整行（连同这个按钮）deleteAllChildren + 重建 —— 属于"在自己的回调里
    // 删除自己"。当前靠 JUCE 8 Button::mouseUp 的 BailOutChecker / WeakReference
    // 兜住才没崩，但 setTriggeredOnMouseDown(true) 或键盘触发路径没有这层保护。
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
    {
        auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i));
        if (row == nullptr || row->GetTrackId() != track_id)
            continue;
        row->repaint();
        return;
    }
}


//==============================================================================
// 第 99 轮：进入 pattern 行模式。
// 视觉与主树行同一套（本类 paint / paintOverChildren / resized）；
// 差异只有数据源：名字/颜色直接用 pattern 轨的 ValueTree，
// 静音/独奏走 pattern 专属 API，旋钮/路由/录音按钮隐藏（pattern 轨没有混音总线）。
//==============================================================================
void TrackListComponent::TrackRowComponent::ConfigureAsPatternTrack (
    int clip_id, int pattern_track_id, const juce::ValueTree& track_node)
{
    _pattern_clip_id = clip_id;
    _pattern_track_id = pattern_track_id;
    _pattern_track_node = track_node;
    _track_id = pattern_track_id;          // 选中回调等按 pattern_track_id 报告

    // 第 100 轮：R 按钮保留 —— pattern 的 R = 打开关联组的混音图
    //（onClick 在行重建时已由 PatternEditor 注入）。
    _route_button.setTooltip (u8"打开本 pattern 关联组的混音图");
    // 第 103 轮 d（用户："pattern 内部轨道也要能录制"）：音频/乐器轨显示 ●。
    // 自动化轨没有可录的内容，仍隐藏。
    {
        const auto nested_type = (TrackType) (int) _pattern_track_node.getProperty (kPropTrackType);
        // 第 103 轮 g：与主树行一致 —— ● 只在已点亮时显示。
        _arm_button.setVisible ((nested_type == TrackType::kAudio
                                 || nested_type == TrackType::kInstrument)
                                && _model.IsTrackArmed (_pattern_track_id));
        _arm_button.setTooltip (u8"录音预备");
        // 第 103 轮 g：嵌套自动化轨同样有"影响参数"开关。
        if (nested_type == TrackType::kAutomation)
        {
            _auto_switch_button.setButtonText ("M");
            _auto_switch_button.setWantsKeyboardFocus (false);
            _auto_switch_button.onClick = [this]
            {
                const int pid = _pattern_track_id;
                const bool now_on = _model.IsTrackAutoEnabled (pid);
                _model.BeginUndoTransactionIfIdle ("toggle automation track");
                _model.SetTrackAutoEnabled (pid, ! now_on);
            };
            if (! _auto_switch_button.isShowing() && _auto_switch_button.getParentComponent() == nullptr)
                addAndMakeVisible (_auto_switch_button);
        }
        // 第 103 轮 e：同样只做"删除标记"，创建由拖放完成。
        _arm_button.onClick = [this]
        {
            const int pid = _pattern_track_id;
            const bool was_armed = _model.IsTrackArmed (pid);
            const auto notify = _on_arm_changed;
            if (was_armed)
                _model.SetTrackArmed (pid, false);
            if (was_armed && notify)
                notify (pid);
        };
    }
    _knob_a.setVisible (false);
    _knob_b.setVisible (false);

    _mute_button.onClick = [this]
    {
        _model.BeginUndoTransactionIfIdle ("mute pattern track");
        _model.SetPatternTrackMuted (_pattern_clip_id, _pattern_track_id,
                                     ! _model.IsPatternTrackMuted (_pattern_clip_id,
                                                                   _pattern_track_id));
    };
    _solo_button.onClick = [this]
    {
        _model.BeginUndoTransactionIfIdle ("solo pattern track");
        _model.SetPatternTrackSoloed (_pattern_clip_id, _pattern_track_id,
                                      ! _model.IsPatternTrackSoloed (_pattern_clip_id,
                                                                     _pattern_track_id));
    };
    repaint();
}

void TrackListComponent::TrackRowComponent::mouseDown (const juce::MouseEvent& event)
{
    if (event.mods.isLeftButtonDown())
    {
        _drag_origin = event.position;
        _dragging = false;

        // 第 46 轮（用户要求）：**左侧色条 = 拖动重排的抓手**。
        // 关键点：按在色条上时**不立刻选中** —— `SetSelectedTrack` 会 `RebuildRows()`
        // 把所有行销毁重建，而当前这一行正被按下 → 拖动事件再也收不到 →
        // "拖动不灵/像卡住"。所以色条按下只当拖动候选，松开时若没拖过再补一次选中。
        _on_colour_bar = (event.x < 10);
        if (_on_colour_bar)
        {
            // 抓手光标，明确告诉用户"这里能拖"。
            setMouseCursor (juce::MouseCursor::DraggingHandCursor);
        }
        else if (_on_select)
        {
            _on_select (_track_id, event.mods.isCtrlDown());
        }
    }
    else if (event.mods.isPopupMenu())
    {
        if (_on_context_menu)
            _on_context_menu (_track_id);
    }
}

// 第 20 轮（用户问题 13）：拖动轨道头 = 快速上下移动（含跨绑定组）。
// 4px 阈值区分"点击选中"与"拖动重排"——单击不会意外挪动轨道。
void TrackListComponent::TrackRowComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (! event.mods.isLeftButtonDown())
        return;
    if (! _dragging)
    {
        // 色条抓手:阈值更小(2px)——拖它就是奔着重排去的;其它区域保持 4px,
        // 免得"想点选却把轨道挪了"。
        const float threshold = _on_colour_bar ? 2.0f : 4.0f;
        if ((event.position - _drag_origin).getDistanceFromOrigin() < threshold)
            return;
        _dragging = true;
        if (_drag.on_drag_start)
            _drag.on_drag_start (_track_id, event);
        return;
    }
    if (_drag.on_drag_move)
        _drag.on_drag_move (event);
}

void TrackListComponent::TrackRowComponent::mouseUp (const juce::MouseEvent& event)
{
    //==========================================================================
    // 第 56 轮（用户报告"尝试拖动轨道时崩溃"——**真因就在这里**）：
    //
    // 崩溃栈（实测，日志 + resolve.py 翻译）：
    //   std::_Ref_count_base::_Decref()            ← shared_ptr 引用计数，读到了 0xDDDD…
    //   shared_ptr<juce::MouseCursor::SharedCursorHandle> 赋值
    //   juce::Component::setMouseCursor()
    //   TrackRowComponent::mouseUp()               ← 我们这行
    //
    // 为什么：`on_drag_end` / `_on_select` 都会**写模型**（MoveTrackToIndex），
    // 写模型 → `RebuildRows()` → **本行（this）被销毁**。旧代码在这之后还去
    // `setMouseCursor(...)` —— 于是访问了一块已经被 delete 的内存（0xDD 是
    // MSVC 调试堆给"已释放"填的标记，正好对上 rax=0xdddddddddddddde5）。
    //
    // 修法（本工程铁律 6-② / 9：**回调里不同步销毁自己；写模型后绝不再碰 this**）：
    //   ① 先把要用的东西全部读进局部量；
    //   ② **先**把手势状态与光标复位（此时 this 还活着）；
    //   ③ **再**执行会写模型/重建的动作；
    //   ④ 之后一行代码都不碰 this。
    //==========================================================================
    const bool was_dragging = _dragging;
    const bool on_colour_bar = _on_colour_bar;
    const int track_id = _track_id;
    const bool ctrl_down = event.mods.isCtrlDown();
    auto on_drag_end = _drag.on_drag_end;      // 拷贝一份（之后不再读成员）
    auto on_select = _on_select;

    // ---- ② 先复位自己（this 仍然有效）----
    _dragging = false;
    _on_colour_bar = false;
    if (on_colour_bar)
        setMouseCursor (juce::MouseCursor::NormalCursor);

    // ---- ③ 再执行会写模型 / 重建行的动作 ----
    if (was_dragging)
    {
        if (on_drag_end)
            on_drag_end (event);
    }
    else if (on_colour_bar)
    {
        // 第 46 轮：色条上只是点了一下（没拖）→ 当作普通选中，不会"点了没反应"。
        if (on_select)
            on_select (track_id, ctrl_down);
    }
    // ---- ④ 之后绝不再碰 this ----
}

//==============================================================================
void TrackListComponent::timerCallback()
{
    // 第 118 轮：拖动落点指示线的平滑跟随（约 30Hz 下 0.35 系数 ≈ 100ms 收敛）。
    {
        int target = -1000;
        if (_drag_state.active && _drag_state.drop_display_index >= 0 && ! _lanes.empty())
        {
            const int index = juce::jlimit (0, (int) _lanes.size() - 1,
                                            _drag_state.drop_display_index);
            target = _lanes[(size_t) index].y - _viewport.getViewPositionY() + kTrackToolbarHeight;
        }
        if (target > -900)
        {
            if (_indicator_y < -900.0f)
                _indicator_y = (float) target;
            else
                _indicator_y += ((float) target - _indicator_y) * 0.35f;
            repaint();
        }
        else if (_indicator_y > -900.0f)
        {
            _indicator_y = -1000.0f;
            repaint();
        }
    }

    // 只在真的显示时刷（隐藏/最小化时白花 CPU）。
    // ★ 判据是「有 peer 且不可见」——离屏探针/无 peer 嵌入必须照常跑
    //   （裸 !isShowing() 恒 false 会打死整个周期刷新，第 103 轮 g 踩实）。
    if (getPeer() != nullptr && ! isShowing())
        return;
    // 第 94 轮（用户第 2 项）：**每 tick 只取一次** onset 集合（而不是每行查一次），
    // 然后按 track_id 命中与否驱动闪白。开头命中立刻全亮，之后自行衰减。
    std::vector<int> onsets;
    if (OnsetTracksProvider)
        onsets = OnsetTracksProvider();
    // 第 103 轮 c（用户第 7 项：轻微卡顿）：O(n·m) 的 std::find 换成 set，
    // 轨道多了（几十条）时每 tick 少掉一串线性扫描。
    const std::set<int> onset_set (onsets.begin(), onsets.end());

    static int s_tick = 0;
    ++s_tick;
    s_debug_timer_ticks = s_tick;   // 诊断（103g）：证明/证伪 timer 在跑
    const bool refresh_knobs = (s_tick % 4) == 0;   // 第 97 轮：30Hz timer 下仍约 132ms
    // 第 103 轮 c：可见区间（滚出视口的行不必每 132ms 去引擎问两次参数）。
    const auto visible = getLocalBounds().expanded (0, 120);
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
        {
            // 第 103 轮 g：● / Auto 开关的可见性无条件同步（拖放建标记后最迟
            // ~130ms 出现）。不能放进下面的"可见区裁剪"里 —— row->getBounds()
            // 是 _rows_container 坐标，与列表本地坐标不可比（会整列漏刷）。
            row->UpdateArmAndAutoVisibility();
            if (refresh_knobs && visible.intersects (row->getBounds()))
                row->RefreshKnobValuesPeriodic();
            const bool track_sounding = GetTrackPeak
                && GetTrackPeak (row->GetTrackId()) > 0.008f;
            // 第 99 轮（用户"只让实际能发出声音的在轨道头变白"）：onset 只说明
            // "有音符起点落在这一小段"，不代表这轨在响 —— 钢琴窗片段试听时别的轨
            // 不该亮；pattern 试听时主树轨不该亮。用引擎**实际输出峰值**做门槛。
            row->TickOnset (track_sounding && onset_set.count (row->GetTrackId()) > 0);
        }
}

// 第 103 轮 g 诊断：A 旋钮中心处真正命中的组件是谁、它的提示是什么。
// （用户报告"悬停只见轨道信息和 B 旋钮，看不见 A 旋钮的"——用它定位。）
juce::String TrackListComponent::TrackRowComponent::DebugKnobHitTest()
{
    const auto pa = _knob_a.getBounds().getCentre();
    const auto pb = _knob_b.getBounds().getCentre();
    auto describe = [this] (juce::Point<int> p) -> juce::String
    {
        auto* hit = getComponentAt (p);
        if (hit == nullptr)
            return "<none>";
        juce::String tip;
        if (auto* ttc = dynamic_cast<juce::TooltipClient*> (hit))
            tip = ttc->getTooltip();
        return juce::String (typeid (*hit).name()) + " enabled=" + juce::String (hit->isEnabled() ? 1 : 0)
               + " tip='" + tip + "'";
    };
    return "A: " + describe (pa) + " | B: " + describe (pb);
}

juce::String TrackListComponent::TrackRowComponent::DebugRowSummary() const
{
    return "id=" + juce::String (_track_id)
           + " M=" + juce::String (_mute_button.isVisible() ? 1 : 0)
           + " S=" + juce::String (_solo_button.isVisible() ? 1 : 0)
           + " R=" + juce::String (_route_button.isVisible() ? 1 : 0)
           + " knob=" + juce::String (_knob_a.isVisible() ? 1 : 0)
           + " labelA='" + _knob_a_label + "'"
           + " enabledA=" + juce::String (_knob_a.isEnabled() ? 1 : 0);
}

juce::String TrackListComponent::DebugAllRowSummaries() const
{
    juce::String out;
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            out += juce::String ("  [") + row->DebugRowSummary() + row->DebugArmAutoState() + "]";
    return out;
}

void TrackListComponent::DebugForceArmAutoUpdate (int track_id)
{
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            if (row->GetTrackId() == track_id)
                row->UpdateArmAndAutoVisibility();
}

juce::String TrackListComponent::DebugRowSummaryForTrack (int track_id) const
{
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            if (row->GetTrackId() == track_id)
                return row->DebugRowSummary() + row->DebugArmAutoState();
    return "<no row>";
}

juce::String TrackListComponent::TrackRowComponent::DebugLayoutRects() const
{
    const auto r = [] (const juce::Component& comp)
    {
        return "(" + juce::String (comp.getX()) + "," + juce::String (comp.getY()) + ","
               + juce::String (comp.getWidth()) + "x" + juce::String (comp.getHeight()) + ")";
    };
    return "w=" + juce::String (getWidth()) + " h=" + juce::String (getHeight())
           + " block_x=" + juce::String (_button_block_x)
           + " mute=" + r (_mute_button) + " solo=" + r (_solo_button)
           + " route=" + r (_route_button)
           + " arm=" + r (_arm_button)
           + " knobA=" + r (_knob_a) + " knobB=" + r (_knob_b)
           + " knobVisible=" + juce::String (_knob_a.isVisible() ? 1 : 0);
}

juce::String TrackListComponent::DebugRowLayoutForTrack (int track_id) const
{
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            if (row->GetTrackId() == track_id)
                return row->DebugLayoutRects();
    return "<no row>";
}

juce::Rectangle<int> TrackListComponent::DebugRowControlBounds (int track_id, int slot) const
{
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            if (row->GetTrackId() == track_id)
                return row->DebugControlBounds (slot);
    return {};
}

bool TrackListComponent::DebugRowKnobsVisible (int track_id) const
{
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            if (row->GetTrackId() == track_id)
                return row->DebugKnobsVisible();
    return false;
}

juce::String TrackListComponent::DebugKnobHitTest (int track_id) const
{
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            if (row->GetTrackId() == track_id)
                return row->DebugKnobHitTest();
    return "<no row>";
}

juce::String TrackListComponent::DebugKnobTargetForTrack (int track_id, int slot) const
{
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            if (row->GetTrackId() == track_id)
            {
                const auto target = row->DebugGetKnobTarget (slot);
                double mn = 0.0, mx = 0.0, st = 0.0, val = 0.0;
                juce::String display;
                const bool ok = row->DebugResolveKnob (slot, mn, mx, st, val, display);
                return target + (ok ? "  [resolved: " + display + "]" : "  [UNRESOLVED]");
            }
    return "<no row>";
}

// 第 136 轮探针用：旋钮中央短标签（见 KnobCenterText）。
juce::String TrackListComponent::DebugKnobCenterTextForTrack (int track_id, int slot) const
{
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            if (row->GetTrackId() == track_id)
                return row->DebugKnobCenterText (slot);
    return "<no row>";
}

int TrackListComponent::HitTestTrackRowAtScreen (juce::Point<int> screen_pos) const
{
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
    {
        auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i));
        if (row == nullptr || ! row->isVisible())
            continue;
        if (row->getScreenBounds().contains (screen_pos))
            return row->GetTrackId();
    }
    return 0;
}

void TrackListComponent::SetTrackParamQuery (std::function<bool (int, int, double&)> cb)
{
    OnQueryTrackParam = std::move (cb);
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            row->SetTrackParamQuery (OnQueryTrackParam);
}

void TrackListComponent::SetAutomationWriteCallback (
    std::function<void (const juce::String&, double)> cb)
{
    OnAutomationWrite = std::move (cb);
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            row->SetAutomationWriteCallback (OnAutomationWrite);
}

// 第 50 轮："存新 + 补刷已有的"仍是硬规矩（第 46 轮）—— 行是动态重建的，
// 只存字段会让已经存在的行拿不到这个回调。
void TrackListComponent::SetAutomationOverrideCallback (
    std::function<void (const juce::String&)> cb)
{
    OnAutomationOverride = std::move (cb);
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            row->SetAutomationOverrideCallback (OnAutomationOverride);
}

void TrackListComponent::ClearTrackSelection()
{
    if (_selected_track_ids.empty() && _primary_selected_track_id < 0)
        return;
    _selected_track_ids.clear();
    _primary_selected_track_id = -1;
    _delete_button.setEnabled (false);
    RebuildRows();
}

void TrackListComponent::RebuildRows()
{
    // 第 35 轮：行重建计数 —— 只在测试里用，用来确定性断言"某操作没有重建整表"。
    // 为什么需要：重建会把正在执行回调的那一行销毁并按同尺寸重新分配，**指针地址
    // 往往还是原来那个**（分配器复用），所以"比较指针"根本判不出来；计数不会骗人。
    ++_row_rebuild_count;

    // 第 15 轮（Bug：轨道行组件永久泄漏）：addAndMakeVisible(row.release()) 让容器
    // 只持有裸指针，而 removeAllChildren() 只"脱挂"不删除（JUCE 文档明示
    // "this won't delete them!"）——每行含 3 个 TextButton，任何轨道属性变化
    // （改名/静音/独奏/颜色）都会整表重建，因此行组件无上限增长（"打开太久"的
    // 内存/性能劣化来源之一）。这里显式 deleteAllChildren() 后再重建。
    _rows_container.deleteAllChildren();

    // 第 19 轮（用户问题 1/2）：行列表**完全由共享的 lane 列表决定**。
    // 这样左侧行与右侧编辑区 lane 逐行同高同位，从结构上不可能错位：
    //   - 绑定组头 = 半高的组头行（自己也占位，不再"没占位"）；
    //   - 折叠时成员轨道**不占位**：行直接消失，下面内容上移顶到组头下面。
    _lanes = BuildLaneList (_model);

    for (const auto& lane : _lanes)
    {
        if (lane.kind == LaneKind::kModuleHeader)
        {
            auto module_row = std::make_unique<ModuleRowComponent> (
                lane.module_id, _model.GetModuleName (lane.module_id),
                _model.GetModuleColour (lane.module_id),
                (int) _model.GetTracksInModule (lane.module_id).size(),
                _model.IsModuleFolded (lane.module_id),
                [this, module_id = lane.module_id] { ToggleModuleFolded (module_id); },
                [this, module_id = lane.module_id] { RenameModule (module_id); },
                [this, module_id = lane.module_id] { ShowModuleContextMenu (module_id); });
            // 第 20 轮（用户问题 13）：折叠头拖动 = 整组上下移动。
            module_row->_on_drag_start = [this, mid = lane.module_id] (const juce::MouseEvent& e)
            {
                BeginModuleDrag (mid, e);
            };
            module_row->_on_drag_move = [this] (const juce::MouseEvent& e) { UpdateRowDrag (e); };
            module_row->_on_drag_end = [this] (const juce::MouseEvent& e)
            {
                FinishRowDrag (e, true);
            };
            module_row->setBounds (0, lane.y, _rows_container.getWidth(), lane.height);
            _rows_container.addAndMakeVisible (module_row.release());
            continue;
        }

        const int track_id = lane.track_id;
        TrackRowComponent::DragCallbacks drag;
        drag.on_drag_start = [this] (int id, const juce::MouseEvent& e) { BeginRowDrag (id, e); };
        drag.on_drag_move = [this] (const juce::MouseEvent& e) { UpdateRowDrag (e); };
        drag.on_drag_end = [this] (const juce::MouseEvent& e) { FinishRowDrag (e, true); };
        auto row = std::make_unique<TrackRowComponent> (
            track_id, _model,
            [this] (int id, bool ctrl) { SetSelectedTrack (id, ctrl); },
            [this] (int id) { ShowTrackContextMenu (id); },
            [this] (int id)
            {
                if (OnOpenNodeGraph)
                    OnOpenNodeGraph (id);
            },
            [this] (int id)
            {
                // 第 34 轮：录音预备开关变化 -> 让 MainComponent 刷新引擎侧镜像。
                if (OnTrackArmedChanged)
                    OnTrackArmedChanged (id);
            },
            std::move (drag));
        // 第 24 轮：旋钮绑定到节点参数时把值推给 DSP（实时可听）。
        row->SetPushNodeParam (OnPushNodeParam);
        // 第 44 轮：节点参数绑定的两个回调（列参数 / 查当前值）。
        row->SetKnobParamCallbacks (OnListKnobParams, OnQueryKnobParam);
        // 第 146 轮：冻结 / ❄? 状态（行画名字时用）。
        row->SetFreezeStateProviders (IsTrackFrozenProvider, IsTrackFrozenStaleProvider);
        row->SetDeselectTracksCallback ([this] { ClearTrackSelection(); });
        // 第 47 轮：实时值查询 + 手动操作旋钮的回调（录制自动化）。
        row->SetTrackParamQuery (OnQueryTrackParam);
        row->SetAutomationWriteCallback (OnAutomationWrite);
        // 第 50 轮：手动操作期间让自动化让位。
        row->SetAutomationOverrideCallback (OnAutomationOverride);
        const bool selected = std::find (_selected_track_ids.begin(),
                                         _selected_track_ids.end(), track_id)
                              != _selected_track_ids.end();
        row->setBounds (0, lane.y, _rows_container.getWidth(), lane.height);
        row->SetSelected (selected);
        _rows_container.addAndMakeVisible (row.release());
    }

    _empty_label.setVisible (_lanes.empty());
    _delete_button.setEnabled (! _selected_track_ids.empty());

    if (getWidth() > 0)
        resized();
}

void TrackListComponent::ShowAddTrackMenu()
{
    // 组不是轨道（第 8 轮）：这里不再提供 "Group Track" 项；组在组管理器（顶栏）创建。
    juce::PopupMenu menu;
    menu.addItem (1, juce::String ("Audio Track"));
    menu.addItem (2, juce::String ("Instrument Track"));
    menu.addItem (4, juce::String ("Pattern Track"));
    menu.addItem (8, juce::String ("Automation Track"));   // 第 9 轮 P2-6

    menu.showMenuAsync (juce::PopupMenu::Options(),
                        [this] (int result)
                        {
                            if (result == 1)
                            {
                                _model.BeginUndoTransactionIfIdle ("add track");   // 第 98 轮
                                _model.AddTrack (TrackType::kAudio);
                            }
                            else if (result == 2)
                                _model.AddTrack (TrackType::kInstrument);
                            else if (result == 4)
                                _model.AddTrack (TrackType::kPattern);
                            else if (result == 8)
                                _model.AddTrack (TrackType::kAutomation);
                        });
}

// 用户问题 5：一键把 Master Bus 变成一个普通组。
//
// 语义说明（重要）：本工程里 Master Bus 是**固定的组 0**（ProjectModel.h:290
// "组 0 = Master Bus 固定存在（不可创建/删除）"），它由混音器内部实现，
// 不是一个可重命名的实体，也没有节点图可供挂插件。因此"把 Master Bus 变成
// 一个普通组"的正确落地方式是：**新建一个普通组，把原本送往 Master Bus 的
// 所有连接原样改送到这个新组**——于是这个组在功能上就是原来的 Master Bus
// （所有轨道汇入它），但它现在是一个可以改名/改色/挂插件/再路由的真组。
// 新组自身输出仍送往 Master Bus（即"最终输出"这一环位置不变）。
void TrackListComponent::ConvertMasterBusToGroup()
{
    // 1. 收集当前 Post 目标为空（= 送往 Master Bus）的轨道。
    std::vector<int> master_targets;
    const auto tracks = _model.GetTracksTree();
    if (tracks.isValid())
    {
        for (const auto& track : tracks)
        {
            const int track_id = (int) track.getProperty (kPropTrackId);
            if ((TrackType) (int) track.getProperty (kPropTrackType) == TrackType::kGroup)
                continue;
            // 只搬迁"直接送往 Master"的轨道；已经送到别的组的轨道不动。
            if (_model.GetTrackTargetGroups (track_id).isEmpty())
                master_targets.push_back (track_id);
        }
    }

    if (master_targets.empty())
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::InfoIcon,
            juce::String (u8"变成普通组"),
            juce::String (u8"当前没有轨道直接送往 Master Bus，无需转换。"));
        return;
    }

    // 2. 新建组并改名（默认名带序号，用户可双击改）。
    const int group_id = _model.AddGroup (juce::String (u8"Master 组"));
    if (group_id <= 0)
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::WarningIcon,
            juce::String (u8"变成普通组"),
            juce::String (u8"创建组失败。"));
        return;
    }

    // 3. 把原本送往 Master 的轨道逐个改送到新组。
    int moved = 0;
    juce::StringArray failures;
    for (const int track_id : master_targets)
    {
        const juce::String error = _model.SetTrackTargetGroup (track_id, group_id);
        if (error.isEmpty())
            ++moved;
        else
            failures.add (juce::String (track_id) + ": " + error);
    }

    RebuildRows();

    juce::String message = juce::String (u8"已把 Master Bus 变成普通组 \"")
                           + _model.GetGroupName (group_id) + juce::String (u8"\"。\n\n")
                           + juce::String (u8"• ") + juce::String (moved)
                           + juce::String (u8" 条轨道已改送到该组\n")
                           + juce::String (u8"• 该组可改名/改色/挂插件/再路由到别的组\n")
                           + juce::String (u8"• 该组自身的输出仍送往 Master Bus（最终输出）\n\n")
                           + juce::String (u8"就在本窗口（组管理器）里管理它。");
    if (! failures.isEmpty())
        message << juce::String (u8"\n\n失败项：\n") << failures.joinIntoString ("\n");

    juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon,
                                            juce::String (u8"变成普通组"), message);
}

void TrackListComponent::ShowTrackContextMenu (int track_id)
{
    // 右键轨道行：若未选中则选中它。
    if (std::find (_selected_track_ids.begin(), _selected_track_ids.end(), track_id)
        == _selected_track_ids.end())
    {
        _selected_track_ids.clear();
        _selected_track_ids.push_back (track_id);
        _primary_selected_track_id = track_id;
    }
    RebuildRows();

    const auto track = _model.GetTrack (track_id);
    const auto type = track.isValid() ? (TrackType) (int) track.getProperty (kPropTrackType) : TrackType::kAudio;

    juce::PopupMenu menu;
    menu.addItem (1, juce::String (u8"重命名…"));
    // 第 108 轮（用户："删掉轨道头右键的 change color，现在统一用「颜色」了"）：
    // 原来同时挂着 "Change Colour..."（快捷色板）和「颜色…」（自由选色 + 十六进制），
    // 功能重叠、语言也不统一 —— 只保留能力更强的「颜色…」。
    menu.addItem (15, juce::String (u8"颜色…"));
    menu.addItem (9, juce::String (u8"上移"));
    menu.addItem (10, juce::String (u8"下移"));

    if (type == TrackType::kInstrument)
    {
        menu.addSeparator();
        menu.addItem (8, juce::String (u8"打开钢琴窗"));
        // 第 125 轮：鼓机改为片段属性，入口移到时间线片段右键。
        // 插件设置/编辑器入口已移至节点图编辑器（双击 VSTi 节点）。
    }

    // 多选轨道：分成一个模块（第 7 轮；第 8 轮起组在组管理器创建，不再走轨道栏）。
    if (_selected_track_ids.size() > 1)
    {
        menu.addSeparator();
        menu.addItem (13, juce::String (u8"放入轨道夹"));
    }
    else
    {
        // 单轨：若在模块内，可移出模块。
        const int module_id = _model.GetModuleIdOfTrack (track_id);
        if (module_id > 0)
        {
            menu.addSeparator();
            menu.addItem (14, juce::String (u8"移出轨道夹：\"")
                              + _model.GetModuleName (module_id) + juce::String (u8"\""));
        }
    }

    menu.addSeparator();
    // 第 146 轮（交付管线）：冻结 / 解冻。冻结 = 把该轨离线渲染成音频，
    // 播放时不再跑乐器与插入效果（省 CPU、锁定音色）。
    {
        const bool frozen = IsTrackFrozenProvider && IsTrackFrozenProvider (track_id);
        const bool stale = frozen && IsTrackFrozenStaleProvider
                           && IsTrackFrozenStaleProvider (track_id);
        if (frozen)
        {
            menu.addItem (20, juce::String (u8"解冻此轨"));
            if (stale)
                menu.addItem (21, juce::String (u8"重新冻结（音色/参数已改动）"));
        }
        else
        {
            menu.addItem (20, juce::String (u8"冻结此轨（渲染为音频）"));
        }
    }
    menu.addSeparator();
    // 第 156 轮（用户："让我可以复制轨道，会一并复制上面的所有片段和节点图"）。
    // 单轨才有意义（多选复制需要逐个分配新 ID，先不做半吊子版本）。
    if (_selected_track_ids.size() <= 1)
        menu.addItem (16, juce::String (u8"复制轨道（含片段与节点图）"));
    menu.addItem (7, juce::String (u8"删除轨道…"));

    menu.showMenuAsync (juce::PopupMenu::Options(),
                        [this, track_id] (int result)
                        {
                            if (result == 1)
                                RenameTrack (track_id);
                            else if (result == 16)
                            {
                                // 第 156 轮：复制轨道。pattern 轨道返回 0（它自带关联组
                                // 与内嵌轨道图，复制需要另建组，这里明确拒绝而不是做半套）。
                                const int new_id = _model.DuplicateTrack (track_id);
                                if (new_id > 0)
                                {
                                    // 选中新轨道，用户立刻能改名/拖动。
                                    if (OnTrackSelected != nullptr)
                                        OnTrackSelected (new_id);
                                }
                                else
                                {
                                    juce::AlertWindow::showMessageBoxAsync (
                                        juce::MessageBoxIconType::InfoIcon,
                                        juce::String (u8"无法复制这条轨道"),
                                        juce::String (u8"pattern 轨道自带一个关联组和内嵌轨道图，"
                                                        u8"整轨复制会牵出组 ID 冲突。\n\n"
                                                        u8"请改为在时间线上复制它的片段。"));
                                }
                            }
                            else if (result == 2)
                                ChangeTrackColour (track_id);
                            else if (result == 15)
                                ChooseTrackColour (track_id);  // 第 83 轮（C5）自由选色
                            else if (result == 7)
                            {
                                //==========================================================================
                                // 第 56 轮（用户要求"让删除轨道有一个提示"）：
                                // 删轨道会连片段一起删（不可逆的第一反应就是"我点错了"）。
                                // 这里给一次**带轨道名与片段数**的确认 —— 信息足够才问，
                                // 而不是笼统的"确定吗"。
                                //==========================================================================
                                const auto track = _model.GetTrack (track_id);
                                const juce::String name = track.isValid()
                                    ? track.getProperty (kPropTrackName).toString()
                                    : juce::String (track_id);
                                int clip_count = 0;
                                if (track.isValid())
                                {
                                    const auto clips = track.getChildWithName (juce::Identifier ("clips"));
                                    if (clips.isValid())
                                        clip_count = clips.getNumChildren();
                                }
                                juce::AlertWindow::showOkCancelBox (
                                    juce::MessageBoxIconType::WarningIcon,
                                    juce::String (u8"删除轨道"),
                                    juce::String (u8"确定要删除「") + name + juce::String (u8"」吗？")
                                        + (clip_count > 0
                                               ? juce::String (u8"\n\n这一轨上的 ")
                                                     + juce::String (clip_count)
                                                     + juce::String (u8" 个片段会一起删除。")
                                               : juce::String())
                                        + juce::String (u8"\n\n（可以按 Ctrl+Z 撤销）"),
                                    juce::String (u8"删除"), juce::String (u8"取消"),
                                    nullptr,
                                    // 异步回调：用 SafePointer 兜住"等确认时本组件被销毁"
                                    // （铁律 6-①：回调不按引用捕获局部量，也不用裸 this）。
                                    juce::ModalCallbackFunction::create (
                                        [safe = juce::Component::SafePointer<TrackListComponent> (this),
                                         track_id] (int ok)
                                        {
                                            if (ok == 1 && safe.getComponent() != nullptr)
                                            {
                                                safe.getComponent()->_model.BeginUndoTransactionIfIdle ("remove track");
                                                safe.getComponent()->_model.RemoveTrack (track_id);
                                            }
                                        }));
                            }
                            else if (result == 8 && OnOpenPianoRoll)
                                OnOpenPianoRoll (track_id);
                            else if (result == 20)
                            {
                                const bool frozen = IsTrackFrozenProvider
                                                    && IsTrackFrozenProvider (track_id);
                                if (frozen)
                                {
                                    if (OnUnfreezeTrack)
                                        OnUnfreezeTrack (track_id);
                                }
                                else if (OnFreezeTrack)
                                {
                                    OnFreezeTrack (track_id);
                                }
                            }
                            else if (result == 21)
                            {
                                if (OnFreezeTrack)
                                    OnFreezeTrack (track_id);
                            }
                            else if (result == 9 || result == 10)
                            {
                                _model.BeginUndoTransactionIfIdle (juce::String (u8"移动轨道"));
                                _model.MoveTrack (track_id, result == 9 ? -1 : 1);
                            }
                            else if (result == 13)
                            {
                                FormModuleFromSelection (track_id);
                            }
                            else if (result == 14)
                            {
                                _model.RemoveTrackFromModule (track_id);
                            }
                        });
}

// 把当前选中的多条轨道分成一个模块（第 7 轮）：弹窗输入名称，模块可折叠。
void TrackListComponent::FormModuleFromSelection (int anchor_track_id)
{
    ignoreUnused (anchor_track_id);
    if (_selected_track_ids.size() < 2)
        return;

    // 组轨道不进模块（组由组管理器管理）。
    std::vector<int> ids;
    for (const int id : _selected_track_ids)
    {
        const auto track = _model.GetTrack (id);
        if (track.isValid()
            && (TrackType) (int) track.getProperty (kPropTrackType) != TrackType::kGroup)
            ids.push_back (id);
    }
    if (ids.size() < 2)
        return;

    auto* dialog = new juce::AlertWindow (u8"绑定轨道", u8"给这组轨道起个名字：",
                                          juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("name", juce::String (u8"轨道组"));
    dialog->addButton (u8"绑定", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (u8"取消", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([this, ids, dialog] (int result)
                                             {
                                                 if (result == 1)
                                                 {
                                                     _model.AddModule (dialog->getTextEditorContents ("name"),
                                                                       ids);
                                                     // 第 118 轮（用户："绑定成组后还是没有直接取消选中
                                                     // 所有被绑定的轨道"）：建完组立刻清空选中，
                                                     // 组已经是一个整体，不需要各行还亮着。
                                                     _selected_track_ids.clear();
                                                     _primary_selected_track_id = -1;
                                                     _delete_button.setEnabled (false);
                                                     RebuildRows();
                                                 }
                                                 delete dialog;
                                             });
    dialog->enterModalState (true, callback, false);
}

//==============================================================================
// 第 20 轮（用户问题 13）：轨道头 / 折叠头的拖动重排。
//
// 设计要点（为什么这样做）：
//   · **顺序的唯一事实来源是主树里 Track 子节点的顺序**。左侧行与右侧 lane
//     都由 BuildLaneList(_model) 生成，因此只要改主树顺序，两侧自动一致——
//     不需要（也不允许）任何一侧自己维护"行序"，那正是历史上"轨道与编辑区错位"
//     的根因。
//   · 落点用**可见行序号**表达（_lanes 的下标），换算成主树序号时跳过被折叠
//     隐藏的轨道（DisplayIndexToTreeIndex）——否则折叠状态下拖动会落到看不见的位置。
//   · 真实写入放在 mouseUp（commit）：拖动过程只画指示线，不写模型，
//     因此不会在拖动途中反复触发快照重建/整表重建（也不会灌满撤销栈）。
void TrackListComponent::BeginRowDrag (int track_id, const juce::MouseEvent& event)
{
    _drag_state = DragState();
    _drag_state.active = true;
    _drag_state.is_module = false;
    _drag_state.track_id = track_id;
    _drag_state.start_y = event.getMouseDownY();
    UpdateRowDrag (event);
}

void TrackListComponent::BeginModuleDrag (int module_id, const juce::MouseEvent& event)
{
    _drag_state = DragState();
    _drag_state.active = true;
    _drag_state.is_module = true;
    _drag_state.module_id = module_id;
    _drag_state.start_y = event.getMouseDownY();
    const auto members = _model.GetTracksInModule (module_id);
    for (const int member : members)
        _drag_state.module_members.push_back (member);
    UpdateRowDrag (event);
}

void TrackListComponent::UpdateRowDrag (const juce::MouseEvent& event)
{
    if (! _drag_state.active)
        return;

    // 事件坐标是"行组件内"坐标；这里统一换算到 _rows_container（= lane 坐标系）。
    // 行与 lane 一一对应，所以 y 直接落在同一套几何上（LaneIndexAtY）。
    const int container_y = event.getScreenY() - _rows_container.getScreenPosition().getY();
    _drag_state.drop_display_index = LaneIndexAtY (_lanes, (double) container_y);
    _drag_state.moved = true;
    repaint();
    _rows_container.repaint();
}

int TrackListComponent::DisplayIndexToTreeIndex (int display_index) const
{
    const auto tracks = _model.GetTracksTree();
    if (! tracks.isValid())
        return 0;
    if (_lanes.empty() || display_index >= (int) _lanes.size())
        return juce::jmax (0, tracks.getNumChildren() - 1);
    if (display_index < 0)
        return 0;

    // 目标行之前有多少个**可见**轨道。
    int visible_before = 0;
    for (int i = 0; i < (int) _lanes.size() && i < display_index; ++i)
        if (_lanes[(size_t) i].kind == LaneKind::kTrack)
            ++visible_before;

    // 在主树里数到第 visible_before 个可见轨道，它的树序号就是落点
    //（折叠隐藏的轨道不参与计数，因此折叠状态下拖动的落点仍然正确）。
    for (int i = 0; i < tracks.getNumChildren(); ++i)
    {
        const int id = (int) tracks.getChild (i).getProperty (kPropTrackId);
        if (! _model.IsTrackVisible (id))
            continue;
        if (visible_before == 0)
            return i;
        --visible_before;
    }
    return juce::jmax (0, tracks.getNumChildren() - 1);
}

void TrackListComponent::FinishRowDrag (const juce::MouseEvent& event, bool commit)
{
    ignoreUnused (event);
    if (! _drag_state.active)
        return;

    const DragState state = _drag_state;
    _drag_state = DragState();
    repaint();

    if (! commit || ! state.moved || state.drop_display_index < 0)
        return;

    const int target_tree_index = DisplayIndexToTreeIndex (state.drop_display_index);

    _model.BeginUndoTransaction (state.is_module ? "move module" : "move track");
    // 第 118 轮：拖动结束后保证每个组的成员连续（组外轨道不能插进组中间）。
    struct ContiguityFixup
    {
        ProjectModel& model;
        ~ContiguityFixup() { model.NormalizeModuleContiguity(); }
    } fixup { _model };

    if (state.is_module)
    {
        // 拖折叠头 = 整组一起挪：成员按原相对顺序依次插到落点之后。
        int insert_at = target_tree_index;
        for (const int member_id : state.module_members)
        {
            const auto tracks = _model.GetTracksTree();
            int current = -1;
            for (int i = 0; i < tracks.getNumChildren(); ++i)
            {
                if ((int) tracks.getChild (i).getProperty (kPropTrackId) == member_id)
                {
                    current = i;
                    break;
                }
            }
            if (current < 0)
                continue;
            if (current < insert_at)
                --insert_at;   // 前面的成员被移走，落点下标要跟着前移
            _model.MoveTrackToIndex (member_id, insert_at);
            ++insert_at;
        }
    }
    else
    {
        _model.MoveTrackToIndex (state.track_id, target_tree_index);

        //======================================================================
        // 第 100 轮（用户"轨道组不一定指定，把模块头和轨道完全统一"）：
        // 落点落在哪个模块块内，这条轨道就归哪个模块 ——
        //   · 落点行是模块头            → 插到块首 = 加入该模块；
        //   · 落点行是模块内的轨道      → 插到它上面 = 加入同一模块；
        //   · 落点在块外（无模块的轨道 / 列表末尾）→ 移出模块。
        // 拖动把别的轨道插进组里时，组内成员自然被"挤下去"—— 与拖普通行一致。
        //======================================================================
        // 第 103 轮（用户"module 依旧被指定了，我需要让它能移动"）：
        // 改成**按模块块的跨度**判定 —— 指示线落在 [块头, 块尾+1] 区间内
        // （含块末尾那条线）都算加入该模块；旧实现只看"落点那一行"，
        // 拖到块内最后一行的**下缘**（下一行是无模块轨道）会被误判成移出。
        int target_module = 0;
        const int drop_index = state.drop_display_index;
        if (drop_index < (int) _lanes.size())
        {
            const auto& lane = _lanes[(size_t) drop_index];
            if (lane.kind == LaneKind::kModuleHeader)
                target_module = lane.module_id;
        }
        if (target_module == 0)
        {
            // 扫描各模块块跨度（成员在树序上连续：BuildLaneList 按树序展开）。
            std::map<int, std::pair<int, int>> spans;   // module_id -> [first, last]
            for (int i = 0; i < (int) _lanes.size(); ++i)
            {
                const auto& lane = _lanes[(size_t) i];
                if (lane.kind != LaneKind::kTrack)
                    continue;
                const int m = _model.GetModuleIdOfTrack (lane.track_id);
                if (m <= 0)
                    continue;
                auto it = spans.find (m);
                if (it == spans.end())
                    spans.emplace (m, std::make_pair (i, i));
                else
                    it->second.second = i;
            }
            for (const auto& entry : spans)
            {
                if (drop_index >= entry.second.first
                    && drop_index <= entry.second.second + 1)
                {
                    target_module = entry.first;
                    break;
                }
            }
        }
        if (_model.GetModuleIdOfTrack (state.track_id) != target_module)
            _model.SetTrackModule (state.track_id, target_module);
    }

    RebuildRows();
}

void TrackListComponent::PaintDragIndicator (juce::Graphics& g)
{
    if (! _drag_state.active || _drag_state.drop_display_index < 0 || _lanes.empty())
        return;
    const int index = juce::jlimit (0, (int) _lanes.size() - 1, _drag_state.drop_display_index);
    // _lanes 的 y 是"行容器内"坐标；先减滚动偏移，再加上顶部工具条高度，
    // 才换成本组件的坐标（本组件 = 工具条 + 视口）。
    const int target_y = _lanes[(size_t) index].y - _viewport.getViewPositionY()
                         + kTrackToolbarHeight;
    // 第 118 轮：用平滑后的位置（timerCallback 里逐帧靠近），拖动时指示线是滑过去的。
    const int lane_y = _indicator_y < -900.0f ? target_y : (int) std::lround (_indicator_y);
    const int top = _viewport.getY();
    if (lane_y < top || lane_y > _viewport.getBottom())
        return;   // 落点在视口外：不画（避免画到工具条上）
    g.setColour (august::ui::Theme::Current().accent);
    g.fillRect (0, lane_y - 1, getWidth(), 3);
}

// 第 15 轮（用户问题 5）：工具条"绑定"按钮入口——把选中的轨道绑定成一组。
void TrackListComponent::BindSelectedTracks()
{
    if (_selected_track_ids.size() < 2)
    {
        // 选中不足：给出提示而不是静默失败。
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon,
                                                u8"绑定轨道",
                                                u8"请先选中两条以上轨道（Ctrl+点击可多选），"
                                                u8"再点\"绑定\"。");
        return;
    }

    const auto tracks = _model.GetTracksTree();
    const int num_tracks = tracks.getNumChildren();

    // 按主树顺序收集选中的轨道（组轨道由组管理器管理，不参与绑定）。
    std::vector<int> members;
    std::map<int, int> old_modules;   // 轨道 id -> 原组 id（绑定后用于清理空组）
    for (int i = 0; i < num_tracks; ++i)
    {
        const auto track = tracks.getChild (i);
        const int track_id = (int) track.getProperty (kPropTrackId);
        if (std::find (_selected_track_ids.begin(), _selected_track_ids.end(), track_id)
            == _selected_track_ids.end())
            continue;
        if ((TrackType) (int) track.getProperty (kPropTrackType) == TrackType::kGroup)
            continue;
        //==========================================================================
        // 【第 20 轮·用户问题 12】已经在某一个绑定组里的轨道，**不能**被静默地
        // 留在旧组里然后"绑定失败"——旧实现只把选中的轨道挂到新组，
        // 结果用户看到的是"新组里有旧组的轨道"（问他"绑定"却把别的轨道也带进来了）。
        //
        // 现在的语义（确定且可见）：先把选中的轨道从原组里**摘出来**（原组没有
        // 成员了就自动消失），再一起绑成新组。也就是"绑定 = 以当前选中集合为准
        // 重建一个组"，与用户的直觉一致；同时明确告诉用户动了哪些轨道。
        //==========================================================================
        const int existing_module = _model.GetModuleIdOfTrack (track_id);
        if (existing_module > 0)
            old_modules[track_id] = existing_module;
        members.push_back (track_id);
    }
    if (members.size() < 2)
    {
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon,
                                                u8"绑定轨道",
                                                u8"选中的轨道里可绑定的不足两条（组轨道不参与绑定）。");
        return;
    }

    // 把成员挪到一起（紧跟在"首个非成员之前"的位置），使折叠后的组头正好代表这一整块。
    const auto index_of = [&tracks, num_tracks] (int track_id)
    {
        for (int i = 0; i < num_tracks; ++i)
            if ((int) tracks.getChild (i).getProperty (kPropTrackId) == track_id)
                return i;
        return -1;
    };
    const auto is_member = [&members] (int track_id)
    {
        return std::find (members.begin(), members.end(), track_id) != members.end();
    };

    int target_index = 0;
    while (target_index < num_tracks
           && is_member ((int) tracks.getChild (target_index).getProperty (kPropTrackId)))
        ++target_index;   // 跳过已经在最前面的成员

    for (const int member_id : members)
    {
        const int current = index_of (member_id);
        if (current < 0)
            continue;
        if (current < target_index)
        {
            ++target_index;   // 该成员已在目标块内
            continue;
        }
        _model.MoveTrack (member_id, target_index - current);
        ++target_index;
    }

    const int module_id = _model.AddModule (juce::String(), members);
    // 绑定后默认折叠：整体高度立刻变成一个 lane（组头行显示组名与成员数）。
    _model.SetModuleFolded (module_id, true);
    // 第 118 轮：同一个"绑定成组"入口（多选 → 右键绑定）也要清掉选中。
    ClearTrackSelection();

    // 第 20 轮（用户问题 12）：清理"被搬空的旧组"——成员全被移走的模块定义
    // 会留下一个空组头（用户看到的就是"多了一个空组"）。
    {
        std::set<int> touched_old_modules;
        for (const auto& entry : old_modules)
            touched_old_modules.insert (entry.second);
        for (const int old_module : touched_old_modules)
        {
            if (old_module <= 0 || old_module == module_id)
                continue;
            if (_model.GetTracksInModule (old_module).isEmpty())
                _model.RemoveModule (old_module);
        }
    }
    RebuildRows();

    // 绑定完成后提示改名入口（用户问题 5：显示用户设定的名称）。
    // 第 20 轮（用户问题 12）：如果本次绑定把轨道从旧组里摘了出来，要如实说明——
    // 否则用户会以为"原来的组自己没了"。
    juce::String message (u8"已在轨道栏顶部生成组头（当前为折叠状态，"
                          u8"整体高度 = 一个轨道）。\n双击组头可改名，"
                          u8"单击组头可折叠/展开，右键组头可解绑。");
    if (! old_modules.empty())
    {
        // juce::String 的 operator<< 不接受 size_t：直接 << 会命中已删除的
        // operator<<(String&, bool) 重载（MSVC C2280），因此先显式转成 int 再拼。
        const int moved_count = static_cast<int> (old_modules.size());
        message += juce::String ("\n\n");
        message += juce::String (u8"注意：有 ") + juce::String (moved_count)
                   + juce::String (u8" 条轨道原本属于其它组，已从原组移入本组"
                                   u8"（原组若已无成员则自动消失）。");
    }
    juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon,
                                            u8"轨道组已创建", message);
}

void TrackListComponent::ToggleModuleFolded (int module_id)
{
    _model.SetModuleFolded (module_id, ! _model.IsModuleFolded (module_id));
}

void TrackListComponent::RenameModule (int module_id)
{
    const auto current = _model.GetModuleName (module_id);
    auto* dialog = new juce::AlertWindow (u8"重命名轨道组", u8"组名：",
                                          juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("name", current);
    dialog->addButton (u8"确定", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (u8"取消", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([this, module_id, dialog] (int result)
                                             {
                                                 if (result == 1)
                                                     _model.SetModuleName (
                                                         module_id,
                                                         dialog->getTextEditorContents ("name"));
                                                 delete dialog;
                                             });
    dialog->enterModalState (true, callback, false);
}

void TrackListComponent::UnbindModule (int module_id)
{
    // 解绑 = 移除该组（成员轨道保留，只是不再成组）。
    _model.RemoveModule (module_id);
    RebuildRows();
}

void TrackListComponent::ShowModuleContextMenu (int module_id)
{
    juce::PopupMenu menu;
    menu.addItem (1, juce::String (u8"重命名…"));
    menu.addItem (2, _model.IsModuleFolded (module_id) ? juce::String (u8"展开")
                                                       : juce::String (u8"折叠"));
    menu.addSeparator();
    menu.addItem (3, juce::String (u8"解绑（保留轨道）"));

    menu.showMenuAsync (juce::PopupMenu::Options(),
                        [this, module_id] (int result)
                        {
                            if (result == 1)
                                RenameModule (module_id);
                            else if (result == 2)
                                ToggleModuleFolded (module_id);
                            else if (result == 3)
                                UnbindModule (module_id);
                        });
}

void TrackListComponent::RenameTrack (int track_id)
{
    const auto track = _model.GetTrack (track_id);
    if (! track.isValid())
        return;

    auto* dialog = new juce::AlertWindow (juce::String (u8"重命名轨道"), "Enter a new track name:",
                                          juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("name", track.getProperty (kPropTrackName).toString());
    dialog->addButton ("OK", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([this, track_id, dialog] (int result)
                                             {
                                                 if (result == 1)
                                                 {
                                                     _model.BeginUndoTransactionIfIdle ("rename track");
                                                     _model.SetTrackName (track_id, dialog->getTextEditorContents ("name"));
                                                 }
                                                 delete dialog;
                                             });

    dialog->enterModalState (true, callback, false);
}

void TrackListComponent::ChangeTrackColour (int track_id)
{
    const auto track = _model.GetTrack (track_id);
    if (! track.isValid())
        return;

    const auto current_colour = juce::Colour ((juce::uint32) (int) track.getProperty (kPropTrackColour));

    static const juce::Colour kPalette[] = {
        // theme-ok-begin: 新建轨道的取色板（数据色，不随主题变）
        juce::Colours::dodgerblue,
        juce::Colours::seagreen,
        juce::Colours::gold,
        juce::Colours::tomato,
        juce::Colours::mediumorchid,
        juce::Colours::cyan,
        juce::Colours::hotpink,
        juce::Colours::limegreen,
        juce::Colours::white,
        juce::Colours::silver   // theme-ok-end
    };

    juce::PopupMenu menu;
    for (int i = 0; i < (int) juce::numElementsInArray (kPalette); ++i)
    {
        menu.addCustomItem (i + 1,
                            std::make_unique<ColourMenuItemComponent> (kPalette[i]),
                            nullptr,
                            kPalette[i].toDisplayString (true));
    }

    menu.showMenuAsync (juce::PopupMenu::Options(),
                        [this, track_id] (int result)
                        {
                            if (result > 0 && result <= (int) juce::numElementsInArray (kPalette))
                                _model.SetTrackColour (track_id, (int) kPalette[result - 1].getARGB());
                        });
}

// 第 84 轮⑧：自由选色 —— 固定大小的 AlertWindow（不再用会被裁的 CallOutBox）。
//   · 只有「确定」才写回 track.colour；「取消」/输入非法 = 一个字都不改；
//   · AlertWindow 不拥有 addCustomComponent 传进来的组件（JUCE 文档明确写），
//     所以由下面这段在 callAsync 里连 dialog 一起 delete；
//   · 绝不在模态回调里同步销毁（项目硬约束），统一推到下一次消息循环。
void TrackListComponent::ChooseTrackColour (int track_id)
{
    const auto track = _model.GetTrack (track_id);
    if (! track.isValid())
        return;

    const auto current_colour = juce::Colour ((juce::uint32) (int) track.getProperty (kPropTrackColour));

    auto* picker = new ColourPickerComponent (current_colour);
    picker->setSize (300, 240);

    auto* dialog = new juce::AlertWindow (
        juce::String (u8"选择轨道颜色"),
        juce::String (u8"拖动色轮，或直接输入 #RRGGBB："),
        juce::MessageBoxIconType::NoIcon);
    dialog->addCustomComponent (picker);   // AlertWindow 不接管所有权（见上）
    dialog->addButton (juce::String (u8"确定"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (juce::String (u8"取消"), 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::Component::SafePointer<TrackListComponent> safe_this (this);
    auto* callback = juce::ModalCallbackFunction::create (
        [safe_this, dialog, picker, track_id] (int result)
        {
            const bool commit = (result == 1) && picker->IsValidInput();
            const juce::Colour picked = picker->GetColour();
            juce::MessageManager::callAsync ([safe_this, dialog, picker, track_id, commit, picked]
            {
                delete dialog;
                delete picker;
                if (commit && safe_this.getComponent() != nullptr)
                    safe_this->_model.SetTrackColour (track_id, (int) picked.getARGB());
            });
        });
    dialog->enterModalState (true, callback, false);
}

TrackListComponent::ColourMenuItemComponent::ColourMenuItemComponent (juce::Colour colour)
    : juce::PopupMenu::CustomComponent (true), _colour (colour)
{
}

void TrackListComponent::ColourMenuItemComponent::paint (juce::Graphics& g)
{
    if (isItemHighlighted())
    {
        g.fillAll (getLookAndFeel().findColour (juce::PopupMenu::highlightedBackgroundColourId));
    }

    const auto swatch = juce::Rectangle<int> (6, 6, getHeight() - 12, getHeight() - 12);
    g.setColour (_colour);
    g.fillRect (swatch);
    const auto popup_text = getLookAndFeel().findColour (juce::PopupMenu::textColourId);
    g.setColour (popup_text.withAlpha (0.8f));
    g.drawRect (swatch);

    g.setColour (popup_text);
    g.setFont (august::ui::UiFontOptions (13.0f));
    g.drawText (_colour.toDisplayString (true),
                juce::Rectangle<int> (swatch.getRight() + 8, 0, getWidth() - swatch.getRight() - 12, getHeight()),
                juce::Justification::centredLeft);
}

void TrackListComponent::ColourMenuItemComponent::getIdealSize (int& idealWidth, int& idealHeight)
{
    idealWidth = 160;
    idealHeight = 24;
}

void TrackListComponent::RemoveSelectedTrack()
{
    // 删除全部选中轨道（避免删一个重建一次）。
    // 第 15 轮（UB 修复）：必须按值拷贝——_model.RemoveTrack 会同步触发
    // valueTreeChildRemoved 回调，而该回调正是对 _selected_track_ids 做 erase，
    // 直接 range-for 遍历会在遍历中修改同一 vector（迭代器失效/未定义行为）。
    const auto ids_to_remove = _selected_track_ids;
    if (ids_to_remove.empty())
        return;

    // 第 56 轮（用户要求"删除轨道要有提示"）：多选删除同样要确认。
    // 一次问清"删几轨、共几个片段"，而不是每轨弹一次。
    int clip_total = 0;
    for (const int track_id : ids_to_remove)
    {
        const auto track = _model.GetTrack (track_id);
        if (! track.isValid())
            continue;
        const auto clips = track.getChildWithName (juce::Identifier ("clips"));
        if (clips.isValid())
            clip_total += clips.getNumChildren();
    }

    juce::String message = juce::String (u8"确定要删除选中的 ")
                           + juce::String ((int) ids_to_remove.size())
                           + juce::String (u8" 条轨道吗？");
    if (clip_total > 0)
        message += juce::String (u8"\n\n共 ") + juce::String (clip_total)
                   + juce::String (u8" 个片段会一起删除。");
    message += juce::String (u8"\n\n（可以按 Ctrl+Z 撤销）");

    juce::AlertWindow::showOkCancelBox (
        juce::MessageBoxIconType::WarningIcon,
        juce::String (u8"删除轨道"),
        message,
        juce::String (u8"删除"), juce::String (u8"取消"), nullptr,
        juce::ModalCallbackFunction::create (
            [safe = juce::Component::SafePointer<TrackListComponent> (this), ids_to_remove] (int ok)
            {
                if (ok != 1 || safe.getComponent() == nullptr)
                    return;
                for (const int track_id : ids_to_remove)
                    if (safe.getComponent()->_model.GetTrack (track_id).isValid())
                    {
                        safe.getComponent()->_model.BeginUndoTransactionIfIdle ("remove track");
                        safe.getComponent()->_model.RemoveTrack (track_id);
                    }
            }));
    // 由 valueTreeChildRemoved 回调统一清理选中状态与重建列表。
}

//==============================================================================
// 第 105 轮（用户："点击轨道头区域没有轨道的空白区域应该取消选中所有轨道"）。
//==============================================================================
void TrackListComponent::mouseDown (const juce::MouseEvent& event)
{
    // 第 123 轮（用户："轨道现在不能多选了"）：
    // 第 119 轮为了让"点空白处取消选中"生效，给 _rows_container 挂了鼠标监听，
    // 但 JUCE 也会把**行子组件**的事件转给这个 listener —— 于是 Ctrl+点击刚
    // 记下的选中立刻被 ClearSelection() 抹掉。只接受事件目标 == 容器自身。
    if (event.eventComponent != &_rows_container)
        return;
    // 只要落点还压在某条 lane（轨道行 / 组头）上，就交给行自己处理选中；
    // 只有真正落在所有行**下方**的空白区才清空，几何判据比监听传播更可靠。
    const int container_y = event.getEventRelativeTo (&_rows_container).getPosition().y;
    DebugClickContainerAt (container_y);
}

void TrackListComponent::ClearSelection()
{
    if (_selected_track_ids.empty() && _primary_selected_track_id < 0)
        return;
    _selected_track_ids.clear();
    _primary_selected_track_id = -1;

    //==========================================================================
    // 第 128 轮（用户："点击轨道头空白区域还是没法取消选中轨道"）：
    // 行的"已选中"高亮是 **RebuildRows 时按选中集写进行里的**（`_selected`）。
    // 旧实现这里只 `repaint()` —— 选中集确实清了，但每一行仍然画成选中态，
    // 删除按钮也还亮着，看起来就是"点了空白没反应"。
    // 现在把行逐个关掉（不重建行：这里还在鼠标事件里，重建会销毁刚被点的行）。
    //==========================================================================
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            row->SetSelected (false);
    _delete_button.setEnabled (false);
    repaint();
}

bool TrackListComponent::DebugRowSelected (int track_id) const noexcept
{
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (const auto* row = dynamic_cast<const TrackRowComponent*> (
                _rows_container.getChildComponent (i)))
            if (row->GetTrackId() == track_id)
                return row->DebugIsSelected();
    return false;
}

void TrackListComponent::SetSelectedTrack (int track_id, bool add_to_selection)
{
    if (add_to_selection)
    {
        // 第 15 轮：Ctrl+点击已选中轨道 = 取消选中（旧实现取消后若选区为空
        // 又把该轨道塞回去，导致永远无法用 Ctrl 清空选择）。
        const auto it = std::find (_selected_track_ids.begin(), _selected_track_ids.end(), track_id);
        if (it != _selected_track_ids.end())
            _selected_track_ids.erase (it);
        else
            _selected_track_ids.push_back (track_id);

        // primary 同步（旧实现只在非 Ctrl 分支更新，Ctrl 多选后 primary 会失真）。
        if (std::find (_selected_track_ids.begin(), _selected_track_ids.end(),
                       _primary_selected_track_id) == _selected_track_ids.end())
            _primary_selected_track_id = _selected_track_ids.empty() ? -1 : _selected_track_ids[0];
    }
    else
    {
        _selected_track_ids.clear();
        _selected_track_ids.push_back (track_id);
        _primary_selected_track_id = track_id;
    }
    _delete_button.setEnabled (! _selected_track_ids.empty());
    RebuildRows();
    // 第 26 轮：通知"主选中轨道变了"（MIDI 输入投递目标跟随它）。
    if (OnTrackSelected && _primary_selected_track_id > 0)
        OnTrackSelected (_primary_selected_track_id);
}

//==============================================================================
void TrackListComponent::valueTreeChildAdded (juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded)
{
    ignoreUnused (parentTree, childWhichHasBeenAdded);
    if (_selected_track_ids.empty() && _model.GetNumTracks() > 0)
    {
        // 选择第一个可见轨道。
        for (const auto& track : _model.GetTracksTree())
        {
            const int track_id = (int) track.getProperty (kPropTrackId);
            if (_model.IsTrackVisible (track_id))
            {
                _selected_track_ids.push_back (track_id);
                _primary_selected_track_id = track_id;
                break;
            }
        }
    }
    RebuildRows();
}

void TrackListComponent::valueTreeChildRemoved (juce::ValueTree& parentTree,
                                               juce::ValueTree& childWhichHasBeenRemoved,
                                               int indexFromWhichChildWasRemoved)
{
    ignoreUnused (parentTree, childWhichHasBeenRemoved, indexFromWhichChildWasRemoved);
    for (auto it = _selected_track_ids.begin(); it != _selected_track_ids.end();)
    {
        if (! _model.GetTrack (*it).isValid())
            it = _selected_track_ids.erase (it);
        else
            ++it;
    }
    if (std::find (_selected_track_ids.begin(), _selected_track_ids.end(),
                   _primary_selected_track_id) == _selected_track_ids.end())
        _primary_selected_track_id = _selected_track_ids.empty() ? -1 : _selected_track_ids[0];
    RebuildRows();

    // 删除轨道时通知 MainComponent 关闭对应节点图/钢琴窗等窗口。
    if (childWhichHasBeenRemoved.getType() == juce::Identifier ("Track") && OnTrackDeleted)
        OnTrackDeleted ((int) childWhichHasBeenRemoved.getProperty (kPropTrackId));
}

void TrackListComponent::valueTreeChildOrderChanged (juce::ValueTree& parentTree,
                                                        int oldIndex, int newIndex)
{
    ignoreUnused (oldIndex, newIndex);
    // 只在 Tracks 容器顺序变化时重排；片段 / 音符子树的顺序变化不该重建整表。
    if (parentTree.getType() != juce::Identifier ("Tracks"))
        return;
    // 拖放结束的 FinishRowDrag 自己会 RebuildRows；而且本回调可能在某一行的
    // mouseUp 栈里同步触发，当场 deleteAllChildren 会销毁正在执行回调的行（UAF）。
    if (_drag_state.active || _order_rebuild_pending)
        return;

    _order_rebuild_pending = true;
    juce::Component::SafePointer<TrackListComponent> safe (this);
    juce::MessageManager::callAsync ([safe]
    {
        if (safe == nullptr)
            return;
        safe->_order_rebuild_pending = false;
        if (safe->_drag_state.active)
            return;   // 用户又开始拖行了，交给拖放结束时的重建
        safe->RebuildRows();
    });
}

juce::String TrackListComponent::DebugTrackOrderByY() const
{
    std::vector<std::pair<int, int>> rows;   // (y, track_id)
    for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
        if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
            rows.push_back ({ row->getY(), row->GetTrackId() });
    std::sort (rows.begin(), rows.end());
    juce::String out;
    for (const auto& r : rows)
        out += (out.isEmpty() ? "" : ",") + juce::String (r.second) + "@" + juce::String (r.first);
    return out;
}

void TrackListComponent::valueTreePropertyChanged (juce::ValueTree& treeWhosePropertyHasChanged,
                                                  const juce::Identifier& property)
{
    // 仅轨道自身属性变化需要重建行（片段拖拽等不应重建）。
    if (treeWhosePropertyHasChanged.getType() == juce::Identifier ("Track"))
    {
        // 【第 24 轮·轨道头旋钮】音量/声像/旋钮绑定是**连续量**：按住旋钮拖动时
        // 每秒会写几十次属性。旧实现每次都 RebuildRows()（销毁并重建全部行组件），
        // 不仅卡，而且会**把正在被拖动的那个旋钮组件本身销毁掉**（拖拽中断）。
        // 这里只刷新那一行的旋钮（换绑定时才做完整刷新）。
        if (property == kPropTrackVolume || property == kPropTrackPan)
        {
            RefreshRowKnobs ((int) treeWhosePropertyHasChanged.getProperty (kPropTrackId), false);
            return;
        }
        if (property == kPropKnobA || property == kPropKnobB)
        {
            RefreshRowKnobs ((int) treeWhosePropertyHasChanged.getProperty (kPropTrackId), true);
            return;
        }
        // 第 27 轮（崩溃加固）：静音/独奏只改"按钮颜色"（paint 里从模型推导），
        // 行结构不变 → 只重画那一行，不重建整表。见 RefreshRowRepaint 的说明。
        if (property == kPropTrackMuted || property == kPropTrackSoloed)
        {
            RefreshRowRepaint ((int) treeWhosePropertyHasChanged.getProperty (kPropTrackId));
            return;
        }
        // 第 35 轮：录音预备同理 —— 行结构不变（● 的颜色在 paint 里从模型推导），
        // 只重画那一行。这一条同时是"开关录音预备必崩"的修复：旧路径会把正在
        // 执行 onClick 的行组件整行销毁。
        if (property == kPropTrackArmed)
        {
            RefreshRowRepaint ((int) treeWhosePropertyHasChanged.getProperty (kPropTrackId));
            return;
        }
        // 第 83 轮（C5）：颜色只改行内那根色条（TrackRowComponent::paint 里
        // 直接从模型读 "colour"），行结构不变 → 只重画那一行即可，不必
        // RebuildRows()；否则选色时（ColourSelector 拖动会连续写属性）整表反复
        // 销毁重建。补进"只重画那一行"白名单，界面才会立刻刷新（硬约束第 7 条）。
        // 时间线读的是同一个 "colour" 属性，其 valueTreePropertyChanged 会自行
        // NotifyModelChanged() 重绘，故这里一并刷新到位。
        if (property == kPropTrackColour)
        {
            RefreshRowRepaint ((int) treeWhosePropertyHasChanged.getProperty (kPropTrackId));
            return;
        }
        RebuildRows();
        return;
    }

    // 第 18 轮（用户问题 3「折叠后原来的两个轨道要隐藏」）：
    // 模块（绑定组）属性变化必须重建行——尤其是 folded。旧实现只监听 Track 节点，
    // 于是 SetModuleFolded() 之后没有任何东西重建行列表：折叠组头虽然画出了
    // "已折叠"字样，但被折叠的成员轨道**仍然留在轨道栏里**（只是组头之外照旧显示），
    // 用户看到的就是"折叠没用，原来的轨道还在"。
    // 折叠语义：成员轨道行隐藏，并各留一个等高空白占位行（右侧 lane 亦为空白占位），
    // 保证左右行序与高度完全一致（见 RebuildRows 的 PlaceholderRowComponent）。
    if (treeWhosePropertyHasChanged.getType() == juce::Identifier ("Module"))
        RebuildRows();
}

} // namespace august
