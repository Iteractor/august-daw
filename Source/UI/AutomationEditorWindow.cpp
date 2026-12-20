#include "AutomationEditorWindow.h"
#include "Theme.h"
#include "AutomationHandle.h"
#include "Audio/AudioEngine.h"
#include "PathFill.h"

namespace august {

namespace {
const juce::Identifier kPropClipLengthBeats { "lengthBeats" };
const juce::Identifier kPropClipId { "id" };
const juce::Identifier kPropTrackId { "id" };
const juce::Identifier kPropTrackType { "type" };
const juce::Identifier kPropTrackName { "name" };
} // namespace

juce::String AutomationTargetDrag::s_pending;
bool AutomationTargetDrag::s_active = false;

std::vector<RecentAutomationTargets::Entry> RecentAutomationTargets::s_entries;

//==============================================================================
void RecentAutomationTargets::Record (const juce::String& display_name, const juce::String& target)
{
    if (target.isEmpty())
        return;
    for (auto it = s_entries.begin(); it != s_entries.end(); ++it)
    {
        if (it->target == target)
        {
            s_entries.erase (it);
            break;
        }
    }
    s_entries.insert (s_entries.begin(), Entry { display_name, target });
    if (s_entries.size() > 3)
        s_entries.resize (3);
}

//==============================================================================
juce::String AutomationTargetDescriptor::Format (double normalized) const
{
    if (format_value)
        return format_value (juce::jlimit (0.0, 1.0, normalized));
    if (is_toggle)
        return normalized >= 0.5 ? juce::String (u8"开") : juce::String (u8"关");
    const double physical = ToPhysical (normalized);
    return juce::String (physical, is_integer ? 0 : 2)
           + (unit.isNotEmpty() ? juce::String (" ") + unit : juce::String());
}

double AutomationTargetDescriptor::ToPhysical (double normalized) const
{
    return min_value + (max_value - min_value) * juce::jlimit (0.0, 1.0, normalized);
}

double AutomationTargetDescriptor::ToNormalized (double physical) const
{
    if (max_value <= min_value)
        return 0.0;
    return juce::jlimit (0.0, 1.0, (physical - min_value) / (max_value - min_value));
}

double AutomationTargetDescriptor::SnapNormalized (double normalized) const
{
    const double n = juce::jlimit (0.0, 1.0, normalized);
    if (is_toggle)
        return n >= 0.5 ? 1.0 : 0.0;
    if (is_integer)
    {
        const double steps = juce::jmax (1.0, std::round (max_value - min_value));
        return std::round (n * steps) / steps;
    }
    return n;
}

//==============================================================================
// 解析目标规格为物理值域（第 10 轮规格：数值映射安全适配）。
AutomationTargetDescriptor DescribeAutomationTarget (ProjectModel& model, AudioEngine& engine,
                                                     const juce::String& target)
{
    AutomationTargetDescriptor desc;
    desc.valid = false;

    juce::StringArray tokens;
    tokens.addTokens (target, ":", "");
    if (tokens.isEmpty())
        return desc;

    const juce::String kind = tokens[0];
    // 第 112 轮：宏目标（曲线值 = 宏的值，单位 %）。
    if (kind == "macro" && tokens.size() >= 2)
    {
        const int macro_id = tokens[1].getIntValue();
        const auto* macro = model.GetMacroBank().Find (macro_id);
        desc.valid = macro != nullptr;
        desc.min_value = 0.0;
        desc.max_value = 100.0;
        desc.unit = "%";
        desc.display_name = juce::String (u8"宏: ")
                            + (macro != nullptr ? macro->name : juce::String (macro_id));
        desc.format_value = [] (double normalized)
        {
            return juce::String (juce::jlimit (0.0, 1.0, normalized) * 100.0, 1) + "%";
        };
        desc.parse_value = [] (const juce::String& text)
        {
            return juce::jlimit (0.0, 1.0, text.getDoubleValue() / 100.0);
        };
        return desc;
    }
    if (kind == "bpm")
    {
        desc.valid = true;
        desc.is_integer = true;
        desc.min_value = 1.0;
        desc.max_value = 999.0;
        desc.unit = "BPM";
        desc.display_name = juce::String (u8"速度（BPM）");
    }
    else if (kind == "timesig" && tokens.size() >= 2)
    {
        desc.valid = true;
        desc.is_integer = true;
        if (tokens[1] == "num")
        {
            desc.min_value = 1.0;
            desc.max_value = 16.0;
            desc.unit = "";
            desc.display_name = juce::String (u8"拍号（分子）");
        }
        else
        {
            desc.min_value = 2.0;
            desc.max_value = 16.0;
            desc.unit = "";
            desc.display_name = juce::String (u8"拍号（分母）");
        }
    }
    else if (kind == "track" && tokens.size() >= 3)
    {
        const int track_id = tokens[1].getIntValue();
        const juce::String param = tokens[2];
        const auto track = model.GetTrackAnywhere (track_id);
        if (! track.isValid())
            return desc;

        const auto* graph = model.GetTrackGraph (track_id);
        if (graph == nullptr)
            return desc;
        const MixNodeID out_node = graph->GetOutputNode();
        if (out_node == kInvalidNodeID)
            return desc;

        if (param == "volume")
        {
            desc.valid = true;
            desc.min_value = 0.0;
            desc.max_value = 1.0;
            desc.display_name = juce::String (u8"音量：") + track.getProperty (kPropTrackName).toString();
        }
        else if (param == "pan")
        {
            desc.valid = true;
            desc.min_value = -1.0;
            desc.max_value = 1.0;
            desc.display_name = juce::String (u8"声像：") + track.getProperty (kPropTrackName).toString();
        }
    }
    else if (kind == "plugin" && tokens.size() >= 4)
    {
        const MixNodeID node_id = (MixNodeID) tokens[2].getLargeIntValue();
        const int param_index = tokens[3].getIntValue();
        // 第 12 轮：内置 DSP 节点参数也可绑定自动化（回退到通用节点处理器）。
        auto* plugin = engine.GetMixEngine().GetPluginProcessor (node_id);
        const bool is_utility = plugin == nullptr;
        if (plugin == nullptr)
            plugin = engine.GetMixEngine().GetNodeProcessor (node_id);
        if (plugin == nullptr || param_index < 0)
            return desc;

        if (is_utility)
        {
            // 内置 DSP 节点：参数定义表驱动（名称/值域/单位）。
            auto* graph = model.GetTrackGraph (tokens[1].getIntValue());
            const auto* node = graph != nullptr ? graph->GetNode (node_id) : nullptr;
            const auto defs = GetNodeParamDefs (node != nullptr ? node->type : MixNodeType::kMeter);
            if (param_index >= (int) defs.size())
                return desc;
            const auto& def = defs[(size_t) param_index];
            desc.valid = true;
            desc.min_value = def.min_value;
            desc.max_value = def.max_value;
            desc.unit = def.unit;
            desc.is_integer = def.step >= 1.0;
            desc.display_name = plugin->getName() + ": " + def.name;
            // 第 13 轮：显示物理值（旧实现显示归一化百分比，无法与参数滑块对账）。
            desc.format_value = [def] (double normalized)
            {
                const double v = def.min_value
                                 + (def.max_value - def.min_value) * juce::jlimit (0.0, 1.0, normalized);
                return juce::String (v, def.step >= 1.0 ? 0 : 2)
                       + (def.unit.isNotEmpty() ? juce::String (" ") + def.unit : juce::String());
            };
            desc.parse_value = [def] (const juce::String& text)
            {
                // 输入的是物理值 -> 归一化（编辑器写回前按 SnapNormalized 吸附）。
                if (def.max_value <= def.min_value)
                    return 0.0;
                return (text.getDoubleValue() - def.min_value) / (def.max_value - def.min_value);
            };
            return desc;
        }

        const auto& params = plugin->getParameters();
        if (param_index >= (int) params.size())
            return desc;
        auto* param = params[(size_t) param_index];
        if (param == nullptr)
            return desc;

        desc.valid = true;
        desc.unit = param->getLabel();
        desc.display_name = plugin->getName() + ": " + param->getName (64)
                            + (desc.unit.isNotEmpty() ? " (" + desc.unit + ")" : juce::String());

        // 控件类型判定（JUCE 8 API）：布尔开关 / 离散步进 / 连续浮点。
        desc.is_toggle = param->isBoolean();
        desc.is_integer = ! desc.is_toggle && param->isDiscrete();
        const int num_steps = param->getNumSteps();
        if (desc.is_toggle)
        {
            desc.min_value = 0.0;
            desc.max_value = 1.0;
        }
        else if (desc.is_integer && num_steps > 1)
        {
            desc.min_value = 0.0;
            desc.max_value = (double) (num_steps - 1);
        }
        else
        {
            desc.min_value = 0.0;
            desc.max_value = 1.0;
        }

        // 数值显示/解析用插件自身文本 API（如 "-6.0 dB"、"120 BPM"）。
        desc.format_value = [param] (double normalized)
        {
            return param->getText ((float) juce::jlimit (0.0, 1.0, normalized), 64);
        };
        desc.parse_value = [param] (const juce::String& text)
        {
            const float parsed = param->getValueForText (text);
            if (std::isnan (parsed))
                return 0.0;
            return (double) parsed;
        };
    }

    return desc;
}

//==============================================================================
AutomationEditorWindow::AutomationEditorWindow (ProjectModel& model, AudioEngine& engine,
                                                int track_id, int clip_id,
                                                std::function<void()> on_closed)
    : juce::DocumentWindow (juce::String (u8"自动化编辑器 · August"), august::ui::Theme::GetWindowBackground(),
                            juce::DocumentWindow::allButtons, true),
      _on_closed (std::move (on_closed))
{
    setUsingNativeTitleBar (false);   // 第 105 轮：统一深色自绘标题栏
    setResizable (true, false);
    setContentOwned (new AutomationEditorComponent (model, engine, track_id, clip_id), true);
    centreWithSize (760, 500);
    setVisible (true);
}

void AutomationEditorWindow::closeButtonPressed()
{
    // 不能在窗口自身的回调中删除自身：JUCE 在 closeButtonPressed 返回后仍会
    // 继续使用窗口对象，同步回调 _on_closed()（MainComponent 内 reset 窗口）
    // 会 use-after-free 崩溃（SEH 0xc0000005，rax=0xdddddddd 释放内存填充）。
    // 延后到消息循环执行（回调已返回，销毁安全；与其他窗口一致）。
    if (_on_closed)
        juce::MessageManager::callAsync ([on_closed = _on_closed] { on_closed(); });
}

//==============================================================================
AutomationEditorWindow::AutomationEditorComponent::AutomationEditorComponent (
    ProjectModel& model, AudioEngine& engine, int track_id, int clip_id)
    : _model (model), _engine (engine), _track_id (track_id), _clip_id (clip_id)
{
    _title_label.setText (juce::String (u8"自动化片段"), juce::dontSendNotification);
    august::ui::Theme::BindColour (_title_label, juce::Label::textColourId, august::ui::ThemeSlot::text);
    addAndMakeVisible (_title_label);
    addAndMakeVisible (_manual_button);

    _bind_button.setButtonText (u8"绑定目标…");
    _bind_button.onClick = [this] { ShowBindTargetMenu(); };
    addAndMakeVisible (_bind_button);

    _curve_button.setButtonText (u8"曲线：阶梯");
    _curve_button.onClick = [this] { ShowCurveModeMenu(); };
    addAndMakeVisible (_curve_button);

    // 第 17 轮（用户问题 12）：网格细分按钮（此前网格只能靠右键菜单改，
    // 而且 _grid_unit_beats 只在用户手动改过之后才与工程设置同步，
    // 打开窗口时可能用的是旧粒度 → 看起来"没法调整关键点网格"）。
    _grid_button.setTooltip (u8"关键点网格细分");
    _grid_button.onClick = [this]
    {
        juce::PopupMenu menu;
        constexpr int kGridIdBase = 400;
        for (int i = 0; i < ProjectModel::GetNumGridDivisions(); ++i)
        {
            const auto div = (GridDivision) i;
            if (! ProjectModel::IsGridDivisionVisible (div))
                continue;
            menu.addItem (kGridIdBase + i, ProjectModel::GetGridDivisionName (div), true,
                          _local_grid_division == div);
        }
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&_grid_button),
                            [this, kGridIdBase] (int result)
                            {
                                if (result >= kGridIdBase
                                    && result < kGridIdBase + ProjectModel::GetNumGridDivisions())
                                {
                                    // 第 105 轮：只改本窗口的档位，不写模型。
                                    _local_grid_division = (GridDivision) (result - kGridIdBase);
                                    _grid_unit_beats = juce::jmax (
                                        1.0e-4, ProjectModel::GetGridUnitBeatsFor (_local_grid_division));
                                    UpdateGridButtonText();
                                    repaint();
                                }
                            });
    };
    addAndMakeVisible (_grid_button);

    // 横向滚动条（缩放后查看全曲）。
    // juce::ScrollBar 需要 Listener 回调（没有 onScroll std::function）。
    // 第 166 轮（用户："拖动条视觉效果不统一（大小）"）：厚度与
    // 包络编辑器 / 包络窗一致（12px，原来是 14 会比其他视图粗一圈），
    // 并给滑块一个最小长度 —— 内容很长时滑块不至于被压成一条线。
    _h_scroll.setAutoHide (false);
    _h_scroll.addListener (this);
    addAndMakeVisible (_h_scroll);

    _target_label.setText (juce::String (u8"目标：（未绑定）"), juce::dontSendNotification);
    august::ui::Theme::BindColour (_target_label, juce::Label::textColourId, august::ui::ThemeSlot::accent);
    // 第 156 轮：目标行颜色随绑定状态变；换主题时按当前状态重算（只注册一次）。
    august::ui::Theme::BindRefresh (*this, [this]
    {
        _target_label.setColour (juce::Label::textColourId,
                                 august::ui::Theme::GetSlotColour (
                                     august::ui::Theme::Current(), _target_slot));
    });
    addAndMakeVisible (_target_label);

    // 网格跟随钢琴窗设置（第 10 轮规格：网格细分跟随 Piano Roll 当前设置）。
    // 第 17 轮（用户问题 12）：构造时就必须从模型同步（旧代码只设了注释没赋值，
    // 于是窗口打开后用的是成员默认值，网格与工程设置不一致 = "网格没法调"）。
    // 第 105 轮：初值取自模型（打开那一刻），之后与本窗口之外的网格彻底解耦。
    _local_grid_division = model.GetGridDivision();
    _grid_unit_beats = juce::jmax (1.0e-4, ProjectModel::GetGridUnitBeatsFor (_local_grid_division));
    UpdateGridButtonText();

    RefreshTitle();
    _model.AddModelListener (this);
}

AutomationEditorWindow::AutomationEditorComponent::~AutomationEditorComponent()
{
    _model.RemoveModelListener (this);
}

void AutomationEditorWindow::AutomationEditorComponent::resized()
{
    // 第 156 轮：目标行从 kAxisHeight+6 上移到 +2 —— 原来的 +6 与纵轴
    // 上限标签（grid_top-16 = kAxisHeight+6）完全重叠，文字互相压住。
    const int top = kAxisHeight + 2;
    _title_label.setBounds (8, 4, 220, 20);
    _manual_button.setBounds (getWidth() - 28, 3,
                              august::ui::ManualButton::kPreferredSize,
                              august::ui::ManualButton::kPreferredSize);
    _bind_button.setBounds (236, 4, 110, 20);
    _curve_button.setBounds (352, 4, 110, 20);
    _grid_button.setBounds (468, 4, 130, 20);
    _target_label.setBounds (8, top, getWidth() - 16, 18);

    // 第 17 轮（用户问题 12）：底部横向滚动条。
    // 第 166 轮：厚度 14 → 12（与包络编辑器同规格），视觉上与其它视图一致。
    constexpr int kScrollHeight = 12;
    _h_scroll.setBounds (0, getHeight() - kScrollHeight, getWidth(), kScrollHeight);
    UpdateScrollBarRange();
}

void AutomationEditorWindow::AutomationEditorComponent::RefreshTitle()
{
    const juce::String target = _model.GetAutomationTarget (_clip_id);
    const auto desc = DescribeAutomationTarget (_model, _engine, target);
    _title_label.setText (desc.valid
                              ? "Automation: " + desc.display_name
                              : (target.isNotEmpty() ? juce::String ("Automation: ") + target
                                                     + juce::String ("  (target missing)")
                                                     : "Automation (unbound)"),
                          juce::dontSendNotification);

    //==========================================================================
    // 第 156 轮（用户："自动化明明绑定了还是会显示 unbound"）：
    // 根因不在标题（标题绑定后会刷新），而是下面这行 `_target_label` ——
    // 它只在构造函数里被写成常量「目标：（未绑定）」，之后**从来没被更新过**。
    // 于是用户绑好目标、标题也变成了 "Automation: Volume: Bass"，
    // 紧跟其下的那行仍然写着"未绑定"，看起来就像绑定没生效。
    // 现在两处共用同一份 desc：有效 -> 显示名字与物理量程；无效 -> 区分
    // "目标缺失"（串还在，但节点/参数被删了）与"未绑定"（串为空）。
    //==========================================================================
    if (desc.valid)
    {
        _target_label.setText (juce::String (u8"目标：") + desc.display_name
                                   + juce::String (u8"    量程 ")
                                   + desc.Format (0.0) + " ~ " + desc.Format (1.0),
                               juce::dontSendNotification);
        _target_slot = august::ui::ThemeSlot::text;
    }
    else if (target.isNotEmpty())
    {
        _target_label.setText (juce::String (u8"目标：") + target
                                   + juce::String (u8"（找不到这个控件，可能已被删除）"),
                               juce::dontSendNotification);
        _target_slot = august::ui::ThemeSlot::danger;
    }
    else
    {
        _target_label.setText (juce::String (u8"目标：（未绑定）—— 点右边「绑定目标…」选一个控件"),
                               juce::dontSendNotification);
        _target_slot = august::ui::ThemeSlot::dim_text;
    }

    // 立即生效（换主题时由构造时的 BindRefresh 重算）。
    _target_label.setColour (juce::Label::textColourId,
                             august::ui::Theme::GetSlotColour (
                                 august::ui::Theme::Current(), _target_slot));
}

void AutomationEditorWindow::AutomationEditorComponent::RefreshContentSizes()
{
    const auto clip = _model.GetClip (_clip_id);
    if (! clip.isValid())
        return;

    // 第 17 轮（用户问题 12）：这里以前是 setSize(...) —— 缩放时把**整个窗口**
    // 越撑越宽（"缩放会导致 windows 窗口变化"）。现在组件始终铺满窗口，
    // 内容宽度超出时靠底部横向滚动条（_h_scroll）查看。
    UpdateScrollBarRange();
}

// 第 17 轮（用户问题 12）：按"内容总宽 vs 可见宽"更新横向滚动条范围。
double AutomationEditorWindow::AutomationEditorComponent::ContentWidth() const
{
    const auto clip = _model.GetClip (_clip_id);
    const double length_beats = clip.isValid()
                                    ? juce::jmax (1.0, (double) clip.getProperty (kPropClipLengthBeats))
                                    : 16.0;
    return length_beats * _pixels_per_beat + 32.0;
}

void AutomationEditorWindow::AutomationEditorComponent::UpdateScrollBarRange()
{
    const double content_width = ContentWidth();
    const double visible_width = juce::jmax (1.0, (double) getWidth());

    _scroll_x = juce::jlimit (0.0, juce::jmax (0.0, content_width - visible_width), _scroll_x);
    _h_scroll.setRangeLimits (0.0, juce::jmax (content_width, visible_width));
    _h_scroll.setCurrentRange (_scroll_x, visible_width, juce::dontSendNotification);
    _h_scroll.setVisible (content_width > visible_width + 1.0);
    _h_scroll.setSingleStepSize (juce::jmax (8.0, visible_width * 0.1));
    repaint();
}

double AutomationEditorWindow::AutomationEditorComponent::BeatToX (double beat) const noexcept
{
    // 第 17 轮（用户问题 12）：减去横向滚动偏移，缩放后可用滚动条查看全曲。
    return 8.0 + beat * _pixels_per_beat - _scroll_x;
}

double AutomationEditorWindow::AutomationEditorComponent::XToBeat (double x) const noexcept
{
    return (x + _scroll_x - 8.0) / _pixels_per_beat;
}

double AutomationEditorWindow::AutomationEditorComponent::ValueToY (double value) const noexcept
{
    return kAxisHeight + 22 + (1.0 - value) * kGridHeight;
}

double AutomationEditorWindow::AutomationEditorComponent::YToValue (double y) const noexcept
{
    return juce::jlimit (0.0, 1.0, 1.0 - (y - kAxisHeight - 22) / kGridHeight);
}

double AutomationEditorWindow::AutomationEditorComponent::SnapBeatToGrid (double beat) const noexcept
{
    return std::round (beat / _grid_unit_beats) * _grid_unit_beats;
}

// 按当前目标控件类型吸附归一化值（Toggle/整数/浮点；第 10 轮规格）。
double AutomationEditorWindow::AutomationEditorComponent::SnapValueForTarget (double normalized) const
{
    const juce::String target = _model.GetAutomationTarget (_clip_id);
    const auto desc = DescribeAutomationTarget (_model, _engine, target);
    return desc.valid ? desc.SnapNormalized (normalized) : juce::jlimit (0.0, 1.0, normalized);
}

bool AutomationEditorWindow::AutomationEditorComponent::IsBeatSelected (double beat) const noexcept
{
    for (const double b : _selected_beats)
        if (std::abs (b - beat) < 1.0e-4)
            return true;
    return false;
}

void AutomationEditorWindow::AutomationEditorComponent::ToggleBeatSelection (double beat)
{
    for (auto it = _selected_beats.begin(); it != _selected_beats.end(); ++it)
        if (std::abs (*it - beat) < 1.0e-4)
        {
            _selected_beats.erase (it);
            repaint();
            return;
        }
    _selected_beats.push_back (beat);
    repaint();
}

void AutomationEditorWindow::AutomationEditorComponent::DeletePointsAtBeats (
    const std::vector<double>& beats)
{
    for (const double beat : beats)
        _model.RemoveAutomationPointsAtBeat (_clip_id, beat);
}

int AutomationEditorWindow::AutomationEditorComponent::HitTestPoint (juce::Point<float> pos) const
{
    const auto points = _model.GetAutomationPoints (_clip_id);
    for (const auto& entry : points)
    {
        const float px = (float) BeatToX (entry.first);
        const float py = (float) ValueToY (entry.second);
        if (std::fabs (px - pos.x) < 16.0f && std::fabs (py - pos.y) < 16.0f)
        {
            // 需要 point_id：线性扫描 Points 子树。
            const auto clip = _model.GetClip (_clip_id);
            const auto points_node = clip.getChildWithName ("Points");
            for (const auto& point : points_node)
            {
                if (std::fabs ((double) point.getProperty ("beat") - entry.first) < 1e-9)
                    return (int) point.getProperty ("id");
            }
            return -1;
        }
    }
    return -1;
}

int AutomationEditorWindow::AutomationEditorComponent::HitTestTensionHandle (
    juce::Point<float> pos) const
{
    const int curve_mode = _model.GetAutomationCurveMode (_clip_id);
    if (curve_mode == 0)
        return -1;   // Step 没有渐变，也就不该有手柄

    const auto infos = _model.GetAutomationKeyInfos (_clip_id);
    for (size_t i = 0; i + 1 < infos.size(); ++i)
    {
        const august::AutomationKey a { infos[i].beat, infos[i].value, infos[i].tension };
        const august::AutomationKey b { infos[i + 1].beat, infos[i + 1].value, infos[i + 1].tension };
        august::ui::AutomationTensionHandle handle;
        if (! august::ui::MakeAutomationTensionHandle (a, b, infos[i].id, handle))
            continue;
        const float hx = (float) BeatToX (handle.mid_beat);
        const float hy = (float) ValueToY (handle.mid_value);
        // 菱形手柄比关键点小，命中半径给 10px（12px 会跟关键点的 16px 抢）。
        if (std::fabs (hx - pos.x) < 10.0f && std::fabs (hy - pos.y) < 10.0f)
            return handle.point_id;
    }
    return -1;
}

void AutomationEditorWindow::AutomationEditorComponent::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().panel_bg);

    const auto clip = _model.GetClip (_clip_id);
    if (! clip.isValid())
        return;
    const double clip_length = juce::jmax (1.0, (double) clip.getProperty (kPropClipLengthBeats));

    // 目标描述（纵轴物理值映射；无效目标红色提示）。
    const juce::String target = _model.GetAutomationTarget (_clip_id);
    const auto desc = DescribeAutomationTarget (_model, _engine, target);
    const double grid_top = kAxisHeight + 22;
    const double grid_bottom = kAxisHeight + 22 + kGridHeight;

    // 纵轴：物理最高/最低值标签（第 10 轮规格：显示真实数值而非百分比）。
    if (desc.valid)
    {
        g.setColour (august::ui::Theme::Current().dim_text);
        g.setFont (august::ui::UiFontOptions (11.0f));
        const juce::String max_text = desc.Format (1.0);
        const juce::String min_text = desc.Format (0.0);
        // 纵轴上限：原来画在 grid_top-16（= 目标行那一行），与目标行重叠；
        // 移到网格内顶部，和目标行彻底分开。
        g.drawText (max_text, 8, (int) grid_top + 2, 160, 14, juce::Justification::centredLeft);
        g.drawText (min_text, 8, (int) grid_bottom + 2, 160, 14, juce::Justification::centredLeft);
    }
    else if (target.isNotEmpty())
    {
        g.setColour (august::ui::Theme::Current().danger);
        g.setFont (august::ui::UiFontOptions (11.0f));
        g.drawText (juce::String (u8"目标缺失：") + target, 8, (int) grid_top - 16, getWidth() - 16, 14,
                    juce::Justification::centredLeft);
    }

    // 背景网格：拍线 + 小节线（第 105 轮：合并成单个 Path 一次描边 —— 密网格
    // 时几千次 fillRect 会把消息线程拖死；现在只在 (档位/长度/缩放/宽度) 变化
    // 时重建 Path，绘制成本与网格密度无关地低）。
    EnsureGridPaths (clip_length);
    g.setColour (august::ui::Theme::Current().canvas_bg);
    g.fillPath (_grid_lines_path);
    g.setColour (august::ui::Theme::Current().dim_text);
    g.fillPath (_grid_bar_path);

    // 10 等分横向辅助线（仅视觉参考，不吸附）。
    g.setColour (august::ui::Theme::Current().grid_line);
    for (int i = 0; i <= 10; ++i)
    {
        const float y = (float) (grid_top + i * kGridHeight / 10);
        g.fillRect (0.0f, y, (float) getWidth(), 1.0f);
    }

    // 第 156 轮：旧代码在这里又画了一遍「目标：<串>」，与 _target_label 是
    // 同一行的两份文字 —— 绑定后两行叠在一起（截图核对发现）。目标行现在
    // 只由 _target_label 负责（带名字 / 量程 / danger 状态），paint 不再画。
    const juce::String mode_text = _model.GetAutomationCurveMode (_clip_id) == 0 ? "Step"
                                   : _model.GetAutomationCurveMode (_clip_id) == 1 ? juce::String (u8"线性")
                                                                                   : "Spline";
    _curve_button.setButtonText (juce::String (u8"曲线：") + mode_text);

    // 曲线 + 关键点（曲线按归一化值绘制）。
    // 第 12 轮：片段长度 = 有效时间——曲线只按片段内关键点求值；
    // 超出片段长度的关键点淡色显示（不生效，拉短片段后可保留数据）。
    const auto all_points = _model.GetAutomationPoints (_clip_id);
    std::vector<std::pair<double, double>> points;
    for (const auto& point : all_points)
    {
        if (point.first <= clip_length)
            points.push_back (point);
    }
    // 第 158 轮：曲线求值要带每段的张力 → 另取一份带 id / tension 的关键点，
    // 并按片段长度裁掉不生效的点（与 points 同序同判据）。
    std::vector<august::AutomationKey> keys;
    std::vector<int> key_ids;
    for (const auto& info : _model.GetAutomationKeyInfos (_clip_id))
    {
        if (info.beat <= clip_length)
        {
            keys.push_back ({ info.beat, info.value, info.tension });
            key_ids.push_back (info.id);
        }
    }
    if (points.size() >= 2)
    {
        const int curve_mode = _model.GetAutomationCurveMode (_clip_id);

        // 第 17 轮（用户问题 3）：Step 模式必须画成**真正的直角阶梯**。
        // 旧实现统一按 256 个采样点连线，Step 的相邻采样点之间被连成**斜线**
        // ——画面上就出现了"一丢丢上升的过程"，看起来像线性插值。
        // 求值本身（ProjectModel::EvaluateAutomation，curve_mode==0 → return y0）
        // 一直是瞬间跳变的，所以这是纯绘制问题。
        if (curve_mode == 0)
        {
            juce::Path step_path;
            // 起点：第一个关键点之前保持它的值。
            step_path.startNewSubPath ((float) BeatToX (0.0), (float) ValueToY (points.front().second));
            for (size_t i = 0; i < points.size(); ++i)
            {
                const double x = BeatToX (points[i].first);
                const float y = (float) ValueToY (points[i].second);
                // 水平保持到本关键点，然后垂直跳到它的值。
                step_path.lineTo ((float) x, step_path.getCurrentPosition().y);
                step_path.lineTo ((float) x, y);
            }
            // 最后一个关键点之后保持到片段末尾。
            step_path.lineTo ((float) BeatToX (clip_length), step_path.getCurrentPosition().y);
            g.setColour (august::ui::Theme::Current().accent);
            g.strokePath (step_path, juce::PathStrokeType (2.0f));
        }
        else
        {
            juce::Path path;
            constexpr int kSamples = 256;
            for (int i = 0; i <= kSamples; ++i)
            {
                const double beat = clip_length * i / kSamples;
                const double value = ProjectModel::EvaluateAutomationKeys (curve_mode, keys, beat);
                if (i == 0)
                    path.startNewSubPath ((float) BeatToX (beat), (float) ValueToY (value));
                else
                    path.lineTo ((float) BeatToX (beat), (float) ValueToY (value));
            }
            g.setColour (august::ui::Theme::Current().accent);
            g.strokePath (path, juce::PathStrokeType (2.0f));
        }

        // Step 模式的真实时间粒度说明（诚实标注）：求值是瞬间跳变，但
        // 应用于 DSP 的时机是**每个音频块一次**（512 样本 ≈ 44.1k 下 11.6ms），
        // 因此听感上仍可能有一格一格的台阶感。这是块处理架构的固有粒度，
        // 不是插值算法的问题（线性/样条同样按块应用）。
        if (curve_mode == 0)
        {
            g.setColour (august::ui::Theme::Current().dim_text.withAlpha (0.85f));
            g.setFont (august::ui::UiFontOptions (10.0f));
            g.drawText (juce::String (u8"Step"),
                        8, kAxisHeight + 18, getWidth() - 16, 14,
                        juce::Justification::centredLeft);
        }
    }

    for (const auto& entry : all_points)
    {
        const bool in_range = entry.first <= clip_length;
        const float px = (float) BeatToX (entry.first);
        const float py = (float) ValueToY (entry.second);
        g.setColour (in_range ? august::ui::Theme::Current().text
                              : august::ui::Theme::Current().dim_text.withAlpha (0.5f));
        g.fillEllipse (px - 4.0f, py - 4.0f, 8.0f, 8.0f);
        g.setColour (in_range ? august::ui::Theme::Current().accent
                              : august::ui::Theme::Shade (august::ui::Theme::Current().grid_line, 0.5f));
        g.drawEllipse (px - 4.0f, py - 4.0f, 8.0f, 8.0f, 1.5f);

        // 第 129 轮：选中的点套一圈浅蓝环（整组拖动时一眼看出选中了哪些）。
        if (in_range && IsBeatSelected (entry.first))
        {
            g.setColour (august::ui::Theme::Current().accent.withAlpha (0.55f));
            g.drawEllipse (px - 7.0f, py - 7.0f, 14.0f, 14.0f, 1.5f);
        }

        // 关键点物理值标签（第 10 轮规格：实时显示真实数值）。
        if (desc.valid && in_range)
        {
            g.setColour (august::ui::Theme::Current().dim_text);
            g.setFont (august::ui::UiFontOptions (10.0f));
            g.drawText (desc.Format (entry.second),
                        juce::Rectangle<float> (px + 6.0f, py - 10.0f, 140.0f, 14.0f),
                        juce::Justification::centredLeft);
        }
    }

    // 第 158 轮：段内渐变控制点（FL 风格）。每两个相邻关键点之间一个菱形手柄，
    // 横坐标 = 段中点，纵坐标 = 当前张力下的曲线中点值。上下拖动它把这一段掰弯，
    // 两个端点的值完全不动（张力存在段起点关键点上）。
    {
        const int handle_curve_mode = _model.GetAutomationCurveMode (_clip_id);
        for (size_t i = 0; handle_curve_mode != 0 && i + 1 < keys.size(); ++i)
        {
            august::ui::AutomationTensionHandle handle;
            if (! august::ui::MakeAutomationTensionHandle (keys[i], keys[i + 1], key_ids[i], handle))
                continue;

            const float hx = (float) BeatToX (handle.mid_beat);
            const float hy = (float) ValueToY (handle.mid_value);
            if (hx < -8.0f || hx > (float) getWidth() + 8.0f)
                continue;

            const bool dragging = _drag_mode == DragMode::kTension
                                  && _drag_point_id == handle.point_id;
            const auto& th = august::ui::Theme::Current();

            // 掰弯后画一根竖线连到"直线位置"，一眼看出偏离了多少。
            if (std::fabs (handle.tension) > 0.02)
            {
                const float straight_y = (float) ValueToY ((handle.y0 + handle.y1) * 0.5);
                g.setColour (th.dim_text.withAlpha (0.35f));
                g.drawLine (hx, straight_y, hx, hy, 1.0f);
            }

            juce::Path diamond;
            const float r = dragging ? 6.0f : 4.5f;
            diamond.startNewSubPath (hx, hy - r);
            diamond.lineTo (hx + r, hy);
            diamond.lineTo (hx, hy + r);
            diamond.lineTo (hx - r, hy);
            diamond.closeSubPath();
            g.setColour (th.accent.withAlpha (dragging ? 1.0f : 0.6f));
            g.fillPath (diamond);
            g.setColour (th.canvas_bg.withAlpha (0.9f));
            g.strokePath (diamond, juce::PathStrokeType (1.0f));
        }
    }

    // 第 129 轮：框选矩形
    if (_marquee)
    {
        const auto r = juce::Rectangle<float> (_marquee_a, _marquee_b);
        g.setColour (august::ui::Theme::Current().accent.withAlpha (0.12f));
        g.fillRect (r);
        g.setColour (august::ui::Theme::Current().accent.withAlpha (0.6f));
        g.drawRect (r, 1.0f);
    }
}

void AutomationEditorWindow::AutomationEditorComponent::mouseDown (const juce::MouseEvent& event)
{
    if (event.y < kAxisHeight + 22)
        return;

    const int hit = HitTestPoint (event.position);
    // 第 158 轮：段中点渐变控制点。优先级低于关键点（重合时先动点），
    // 高于"在空白处新建点"。
    const int tension_hit = (hit > 0) ? -1 : HitTestTensionHandle (event.position);
    const bool ctrl = event.mods.isCtrlDown() || event.mods.isCommandDown();

    // 第 129 轮：Ctrl 的多选手势（异或框选 / 异或点选）。
    if (ctrl)
    {
        if (hit <= 0)
        {
            _marquee = true;
            _marquee_a = _marquee_b = event.position;
            _drag_mode = DragMode::kNone;
            return;
        }
        const double beat = SnapBeatToGrid (XToBeat (event.x));
        ToggleBeatSelection (beat);
        return;
    }

    if (hit > 0)
    {
        // 拖拽已有关键点：没被选中就先单选它，然后**整组**一起移动。
        const double hit_beat = SnapBeatToGrid (XToBeat (event.x));
        if (! IsBeatSelected (hit_beat))
        {
            _selected_beats.clear();
            _selected_beats.push_back (hit_beat);
        }
        _move_original.clear();
        _move_current.clear();
        const auto points = _model.GetAutomationPoints (_clip_id);
        for (const auto& entry : points)
            if (IsBeatSelected (entry.first))
            {
                _move_original.emplace_back (entry.first, entry.second);
                _move_current.emplace_back (entry.first, entry.second);
            }
        _move_anchor_px = XToBeat (event.x);
        _move_anchor_value = YToValue (event.y);
        _drag_mode = DragMode::kMove;
        _drag_point_id = hit;
    }
    else if (tension_hit > 0)
    {
        // 第 158 轮：拖段中点的渐变控制点。记下这一段的两个端点值，
        // 纵向拖动时换算成 t_mid 再反解张力（端点值一个都不动）。
        const auto infos = _model.GetAutomationKeyInfos (_clip_id);
        for (size_t i = 0; i + 1 < infos.size(); ++i)
        {
            if (infos[i].id != tension_hit)
                continue;
            _tension_y0 = infos[i].value;
            _tension_y1 = infos[i + 1].value;
            break;
        }
        _drag_mode = DragMode::kTension;
        _drag_point_id = tension_hit;
    }
    else if (event.mods.isRightButtonDown() || event.mods.isAltDown())
    {
        // 第 158 轮：右键点段中点手柄 = 这一段张力归零（恢复直线），
        // 不进扫掠擦除（否则会顺手把端点附近的点删掉，手感很糟）。
        if (tension_hit > 0)
        {
            _drag_mode = DragMode::kNone;
            _drag_point_id = -1;
            _model.SetAutomationPointTension (_clip_id, tension_hit, 0.0);
            repaint();
            return;
        }
        // 第 17 轮（用户问题 2）：右键按下 = 进入**扫掠橡皮擦**。
        // 旧实现只在按下那一刻删一次（命中点或该拍线），按下后拖动毫无反应，
        // 用户期望的是"按下右键后扫过的所有关键点都被删除"。
        // 现在：按下即删命中点/当前拍线，并进入 kEraseSweep；拖动时沿路径
        // 逐拍删除（见 mouseDrag），松开结束。
        if (hit > 0)
            _model.RemoveAutomationPoint (_clip_id, hit);
        const double erase_beat = SnapBeatToGrid (XToBeat (event.x));
        _model.RemoveAutomationPointsAtBeat (_clip_id, erase_beat);
        _drag_mode = DragMode::kEraseSweep;
        _drag_point_id = -1;
        _last_erase_beat = erase_beat;
    }
    else
    {
        // 创建新关键点（随鼠标移动预览值，松开固定；
        // 第 10 轮规格：拖拽经过的节拍线逐格生成关键点）。
        _drag_mode = DragMode::kCreate;
        const double beat = SnapBeatToGrid (XToBeat (event.x));
        const double value = SnapValueForTarget (YToValue (event.y));
        _drag_point_id = _model.AddAutomationPoint (_clip_id, beat, value);
        _model.SetAutomationPoint (_clip_id, _drag_point_id, beat, value);
        _last_created_beat = beat;
        // 第 18 轮：记住上一个落点的值，供路径插值用。
        _last_created_value = value;
    }
}

void AutomationEditorWindow::AutomationEditorComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (_drag_mode == DragMode::kNone)
        return;
    if (event.y < kAxisHeight + 22)
        return;

    // 第 129 轮：框选只更新矩形，松开时才异或结算。
    if (_marquee)
    {
        _marquee_b = event.position;
        repaint();
        return;
    }

    const double beat = juce::jmax (0.0, SnapBeatToGrid (XToBeat (event.x)));
    const double value = SnapValueForTarget (YToValue (event.y));

    // 第 158 轮：拖段中点手柄 → 只改张力。这里**不做**值吸附（张力是连续的），
    // 否则拉到一半会一格一格跳。
    if (_drag_mode == DragMode::kTension)
    {
        const double raw_value = juce::jlimit (0.0, 1.0, YToValue (event.y));
        const double tension = august::ui::AutomationTensionFromDrag (_tension_y0, _tension_y1, raw_value);
        _model.SetAutomationPointTension (_clip_id, _drag_point_id, tension);
        repaint();
        return;
    }

    // 第 129 轮：整组移动（先删当前这批，再按位移写回去）。
    if (_drag_mode == DragMode::kMove && ! _move_original.empty()
        && _selected_beats.size() > 1)
    {
        const double dbeat = juce::jmax (0.0, SnapBeatToGrid (XToBeat (event.x)))
                             - juce::jmax (0.0, SnapBeatToGrid (_move_anchor_px));
        const double dvalue = value - _move_anchor_value;

        {
            std::vector<double> current_beats;
            current_beats.reserve (_move_current.size());
            for (const auto& entry : _move_current)
                current_beats.push_back (entry.first);
            DeletePointsAtBeats (current_beats);
        }
        _move_current.clear();
        _selected_beats.clear();
        for (const auto& original : _move_original)
        {
            const double b = juce::jmax (0.0, original.first + dbeat);
            const double v = SnapValueForTarget (juce::jlimit (0.0, 1.0, original.second + dvalue));
            const int new_id = _model.AddAutomationPoint (_clip_id, b, v);
            if (new_id > 0)
                _model.SetAutomationPoint (_clip_id, new_id, b, v);
            _move_current.emplace_back (b, v);
            _selected_beats.push_back (b);
        }
        repaint();
        return;
    }

    if (_drag_mode == DragMode::kCreate)
    {
        // 第 18 轮（用户要求：把"沿路径逐格补点"用在画曲线上）：
        // 旧实现只在**事件落点**生成一个关键点，鼠标移动是离散事件，
        // 快速拖动会整段跳过中间的拍线 → 画出来的曲线是断续的点。
        // 现在用共享的 PathFill::Walk 在"上一次落点 → 本次落点"之间逐格补点，
        // 插值方式跟随当前曲线模式（Step = 阶梯、Linear = 线性斜坡），
        // 与 EvaluateAutomation 的语义完全一致，所见即所得。
        const double grid = juce::jmax (1.0e-6, _grid_unit_beats);
        const auto mode = _model.GetAutomationCurveMode (_clip_id) == 0
                              ? PathFill::Mode::kStep
                              : PathFill::Mode::kLinear;

        const auto steps = PathFill::Walk (_last_created_beat, _last_created_value,
                                          beat, value, grid, mode);

        for (const auto& step : steps)
        {
            const double b = juce::jmax (0.0, step.beat);
            const double v = SnapValueForTarget (juce::jlimit (0.0, 1.0, step.value));
            const int new_point_id = _model.AddAutomationPoint (_clip_id, b, v);
            if (new_point_id > 0)
                _drag_point_id = new_point_id;
            _model.SetAutomationPoint (_clip_id, new_point_id > 0 ? new_point_id : _drag_point_id,
                                       b, v);
        }

        // 本次落点本身：更新值为精确的鼠标值（路径插值的终点已含该格，
        // 这里再写一次保证"鼠标停在哪，哪一格的最终值就是它"）。
        if (_drag_point_id > 0)
            _model.SetAutomationPoint (_clip_id, _drag_point_id, beat, value);

        _last_created_beat = beat;
        _last_created_value = value;
    }
    else if (_drag_mode == DragMode::kMove && _drag_point_id > 0)
    {
        _model.SetAutomationPoint (_clip_id, _drag_point_id, beat, value);
    }
    else if (_drag_mode == DragMode::kEraseSweep)
    {
        // 第 17 轮（用户问题 2）：扫掠删除。鼠标移动是离散事件，快速拖动会
        // 跳过中间的拍线，因此在上次拍与本次拍之间**逐格**补删，
        // 保证"扫过的所有关键点"真的都被删掉（而不是漏掉中间的）。
        const double grid = juce::jmax (1.0e-6, juce::jmax (1.0e-4, ProjectModel::GetGridUnitBeatsFor (_local_grid_division)));
        double from = _last_erase_beat;
        double to = beat;
        if (to < from)
            std::swap (from, to);

        // 补齐起点：确保 from 本身也被删（按下那一刻已删过，重复删除是安全的）。
        _model.RemoveAutomationPointsAtBeat (_clip_id, SnapBeatToGrid (from));

        const int steps = juce::jlimit (1, 512, (int) std::ceil ((to - from) / grid) + 1);
        for (int i = 0; i <= steps; ++i)
        {
            const double b = from + (to - from) * (double) i / (double) steps;
            _model.RemoveAutomationPointsAtBeat (_clip_id, SnapBeatToGrid (b));
        }

        _last_erase_beat = beat;
    }
}

void AutomationEditorWindow::AutomationEditorComponent::mouseUp (const juce::MouseEvent& event)
{
    // 第 129 轮：框选结束 = 异或（框到的在选区里的移出，不在的加入）。
    if (_marquee)
    {
        _marquee = false;
        const auto x0 = juce::jmin (_marquee_a.x, _marquee_b.x);
        const auto x1 = juce::jmax (_marquee_a.x, _marquee_b.x);
        const auto y0 = juce::jmin (_marquee_a.y, _marquee_b.y);
        const auto y1 = juce::jmax (_marquee_a.y, _marquee_b.y);

        const auto points = _model.GetAutomationPoints (_clip_id);
        for (const auto& entry : points)
        {
            const float px = (float) BeatToX (entry.first);
            const float py = (float) ValueToY (entry.second);
            if (px < x0 - 4.0f || px > x1 + 4.0f || py < y0 - 4.0f || py > y1 + 4.0f)
                continue;
            bool removed = false;
            for (auto it = _selected_beats.begin(); it != _selected_beats.end(); ++it)
                if (std::abs (*it - entry.first) < 1.0e-4)
                {
                    _selected_beats.erase (it);
                    removed = true;
                    break;
                }
            if (! removed)
                _selected_beats.push_back (entry.first);
        }
        _move_original.clear();
        _move_current.clear();
        repaint();
        return;
    }

    ignoreUnused (event);
    _drag_mode = DragMode::kNone;
    _drag_point_id = -1;
}

void AutomationEditorWindow::AutomationEditorComponent::mouseDoubleClick (
    const juce::MouseEvent& event)
{
    // 双击：关键点 = 输入精确数值；空白 = 在该位置新建关键点并输入数值。
    if (event.y < kAxisHeight + 22)
        return;

    int point_id = HitTestPoint (event.position);
    if (point_id <= 0)
    {
        const double beat = SnapBeatToGrid (XToBeat (event.x));
        const double value = SnapValueForTarget (YToValue (event.y));
        point_id = _model.AddAutomationPoint (_clip_id, beat, value);
        if (point_id > 0)
            _model.SetAutomationPoint (_clip_id, point_id, beat, value);
    }
    if (point_id > 0)
        EditPointValueDialog (point_id);
}

void AutomationEditorWindow::AutomationEditorComponent::EditPointValueDialog (int point_id)
{
    const juce::String target = _model.GetAutomationTarget (_clip_id);
    const auto desc = DescribeAutomationTarget (_model, _engine, target);

    // 未绑定/目标缺失：只允许修改拍位置（数值框隐藏语义：直接弹普通输入）。
    const auto point = _model.GetAutomationPoint (_clip_id, point_id);
    if (! point.isValid())
        return;
    const double current_value = (double) point.getProperty ("value");

    if (desc.valid && desc.is_toggle)
    {
        // 开关：弹两态菜单（只存在 On/Off，无中间态）。
        const bool currently_on = current_value >= 0.5;
        juce::PopupMenu menu;
        menu.addItem (1, juce::String (u8"开"), true, currently_on);
        menu.addItem (2, juce::String (u8"关"), true, ! currently_on);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                            [this, point_id] (int result)
                            {
                                if (result == 1 || result == 2)
                                {
                                    const double value = result == 1 ? 1.0 : 0.0;
                                    const auto p = _model.GetAutomationPoint (_clip_id, point_id);
                                    if (p.isValid())
                                        _model.SetAutomationPoint (_clip_id, point_id,
                                                                   (double) p.getProperty ("beat"),
                                                                   value);
                                }
                            });
        return;
    }

    // 整数/浮点：输入物理值 -> 归一化写回（插件参数经 getValueForText 解析）。
    const juce::String current_text = desc.valid ? desc.Format (current_value)
                                                 : juce::String (current_value, 3);
    auto* dialog = new juce::AlertWindow (juce::String (u8"设置自动化数值"),
                                          desc.valid
                                              ? juce::String (u8"输入 ") + desc.display_name + ":"
                                              : "Enter normalized value (0..1):",
                                          juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("value", current_text);
    dialog->addButton (u8"确定", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (u8"取消", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([this, point_id, dialog, desc] (int result)
                                             {
                                                 if (result == 1)
                                                 {
                                                     double normalized;
                                                     if (desc.valid && desc.parse_value)
                                                     {
                                                         normalized = desc.parse_value (
                                                             dialog->getTextEditorContents ("value"));
                                                     }
                                                     else
                                                     {
                                                         const double physical =
                                                             dialog->getTextEditorContents ("value").getDoubleValue();
                                                         normalized = desc.valid
                                                                          ? desc.ToNormalized (physical)
                                                                          : physical;
                                                     }
                                                     const auto p = _model.GetAutomationPoint (
                                                         _clip_id, point_id);
                                                     if (p.isValid())
                                                     {
                                                         _model.SetAutomationPoint (
                                                             _clip_id, point_id,
                                                             (double) p.getProperty ("beat"),
                                                             desc.valid ? desc.SnapNormalized (normalized)
                                                                        : juce::jlimit (0.0, 1.0, normalized));
                                                     }
                                                 }
                                                 delete dialog;
                                             });
    dialog->enterModalState (true, callback, false);
}

void AutomationEditorWindow::AutomationEditorComponent::mouseWheelMove (
    const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel)
{
    //==========================================================================
    // 第 166 轮（用户："自动化现在无法用滚轮滚动视口"）。
    //
    // 旧实现把滚轮**全部**吃成"改缩放"（纵向增量直接加到每拍像素上），
    // 于是滚轮既不能滚视口、又会让整条曲线在脚下变宽变窄 —— 想找后面几小节
    // 只能去拖底部那根细滚动条。现在的分工与时间线/钢琴窗一致：
    //   滚轮 / Shift+滚轮 / 触控板横向 → 横向滚动视口（Shift 是 3 倍快滚）
    //   Ctrl+滚轮                      → 以鼠标所在拍为锚点缩放（那个拍不动）
    //==========================================================================
    const double content = ContentWidth();
    const double visible = juce::jmax (1.0, (double) getWidth());
    const bool can_scroll = content > visible + 1.0;

    if (event.mods.isCtrlDown() || event.mods.isCommandDown())
    {
        if (std::fabs (wheel.deltaY) > 0.01f)
        {
            // 鼠标下的拍要先记下来，缩放后再把它摆回同一个屏幕位置。
            const double anchor_beat = XToBeat (event.position.x);
            const double factor = wheel.deltaY > 0 ? 1.15 : 1.0 / 1.15;
            _pixels_per_beat = juce::jlimit (kMinPixelsPerBeat, kMaxPixelsPerBeat,
                                             _pixels_per_beat * factor);
            _scroll_x = 8.0 + anchor_beat * _pixels_per_beat - event.position.x;
            RefreshContentSizes();
            repaint();
        }
        return;
    }

    if (! can_scroll)
        return;

    double delta = 0.0;
    if (std::fabs (wheel.deltaX) > 0.01f)
        delta = -wheel.deltaX * visible * 0.8;          // 触控板横向
    else if (std::fabs (wheel.deltaY) > 0.01f)
        delta = -wheel.deltaY * juce::jmax (40.0, visible * 0.18)
                * (event.mods.isShiftDown() ? 3.0 : 1.0);

    if (std::abs (delta) < 0.5)
        return;

    _scroll_x = juce::jlimit (0.0, juce::jmax (0.0, content - visible), _scroll_x + delta);
    _h_scroll.setCurrentRange (_scroll_x, visible, juce::dontSendNotification);
    repaint();
}

void AutomationEditorWindow::AutomationEditorComponent::ShowCurveModeMenu()
{
    // 第 10 轮规格：提供两种插值算法（Step / Linear）；
    // Spline（模式 2）保留在模型/求值中兼容旧工程，不再出现在菜单。
    juce::PopupMenu menu;
    menu.addItem (1, juce::String (u8"阶梯（保持到下一个点）"), true,
                  _model.GetAutomationCurveMode (_clip_id) == 0);
    menu.addItem (2, juce::String (u8"线性"), true, _model.GetAutomationCurveMode (_clip_id) == 1);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [this] (int result)
                        {
                            if (result >= 1 && result <= 2)
                            {
                                _model.SetAutomationCurveMode (_clip_id, result - 1);
                                repaint();
                            }
                        });
}

//==============================================================================
// 第 105 轮：网格线 Path 缓存（见成员声明处的说明）。
//==============================================================================
void AutomationEditorWindow::AutomationEditorComponent::EnsureGridPaths (double clip_length)
{
    const double ppb = juce::jmax (1.0e-6, _pixels_per_beat);
    const int w = getWidth();
    if (_grid_path_key_unit == _grid_unit_beats && _grid_path_key_len == clip_length
        && _grid_path_key_ppb == ppb && _grid_path_key_w == w
        && _grid_path_key_scroll == _scroll_x
        && ! _grid_lines_path.isEmpty())
        return;
    _grid_path_key_unit = _grid_unit_beats;
    _grid_path_key_len = clip_length;
    _grid_path_key_ppb = ppb;
    _grid_path_key_w = w;
    _grid_path_key_scroll = _scroll_x;

    _grid_lines_path.clear();
    _grid_bar_path.clear();
    for (double beat = 0.0; beat <= clip_length + 0.5; beat += _grid_unit_beats)
    {
        const float x = (float) BeatToX (beat);
        _grid_lines_path.addRectangle (x, (float) kAxisHeight, 1.0f, (float) kGridHeight);
    }
    for (double beat = 0.0; beat <= clip_length + 0.5; beat += 4.0)
    {
        const float x = (float) BeatToX (beat);
        _grid_bar_path.addRectangle (x, (float) kAxisHeight, 2.0f, (float) kGridHeight);
    }
}

void AutomationEditorWindow::AutomationEditorComponent::SetGridDivision (double unit_beats)
{
    _grid_unit_beats = juce::jmax (1.0e-4, unit_beats);
    UpdateGridButtonText();
}

void AutomationEditorWindow::AutomationEditorComponent::UpdateGridButtonText()
{
    // 显示当前网格档位的正式名称（与时间线/钢琴窗同一套文案）。
    _grid_button.setButtonText (juce::String (u8"网格: ")
                                + ProjectModel::GetGridDivisionName (_local_grid_division));
}

void AutomationEditorWindow::AutomationEditorComponent::scrollBarMoved (juce::ScrollBar* scroll_bar,
                                                                       double new_range_start)
{
    if (scroll_bar != &_h_scroll)
        return;
    _scroll_x = juce::jmax (0.0, new_range_start);
    // 第 166 轮：网格 Path 的 x 含滚动偏移（缓存键里已加 _scroll_x），
    // 这里直接重绘即可让它跟上拖动。
    repaint();
}

void AutomationEditorWindow::AutomationEditorComponent::valueTreePropertyChanged (
    juce::ValueTree& tree, const juce::Identifier& property)
{
    ignoreUnused (tree);
    // 第 105 轮：模型 gridDivision 变化不再同步进来 —— 自动化窗口网格
    // 与主界面/钢琴窗互不影响（用户要求）。
    //
    // 第 156 轮：目标串在别处被改（时间线上右键绑最近控件、AI/MCP 写、
    // 撤销/重做）时，本窗口的标题与目标行必须跟着变，否则用户看到的是旧值。
    // ★ 属性名直接写字面量：kPropAutomationTarget 在 ProjectModelInternal.h 里，
    //   本文件不包含那个内部头（UI 只依赖 ProjectModel.h 的公开接口）。
    if (property == juce::Identifier ("target"))
        RefreshTitle();
    repaint();
}

void AutomationEditorWindow::AutomationEditorComponent::ShowBindTargetMenu()
{
    juce::PopupMenu menu;

    // 最近操作控件（第 10 轮规格：列出最近 3 个操作过的控件快速绑定）。
    const auto& recent = RecentAutomationTargets::Get();
    if (! recent.empty())
    {
        juce::PopupMenu recent_menu;
        for (int i = 0; i < (int) recent.size(); ++i)
            recent_menu.addItem (1 + i, recent[(size_t) i].display_name, true,
                                 _model.GetAutomationTarget (_clip_id) == recent[(size_t) i].target);
        menu.addSubMenu ("Recent Controls", recent_menu);
    }

    menu.addItem (10, juce::String (u8"速度（BPM）"));
    // 第 155 轮（用户："Auto 不应该能改拍号"）：拍号从可自动化目标里**撤掉**。
    // 拍号是网格/小节线的基准，播放中每块变一次会让时间线、标尺、吸附、片段换算
    // 全部跟着跳（撤销栈里还会混进实时写入）。BPM 可以自动化（第 150 轮定稿：
    // BPM 只由自动化决定），拍号只能由拍号标记改。
    // ★ 菜单里不再列这两项（灰条也去掉，免得看起来像"能用但坏了"）；
    //   旧工程里已存在的 timesig 曲线照常加载、回调分支保留，只是不再驱动拍号。
    // 第 123 轮：按轨道列出全部插件参数收进「全部参数」，第一层不再铺开。
    auto all_params_menu = std::make_shared<juce::PopupMenu>();

    // 第 112 轮：把自动化曲线绑到宏（曲线值就是宏的百分比）。
    // id 从 2000 起：插件参数 id 从 200 累加，参数多的工程可能到几百，
    // 用大段避免撞号（回调里先判 >=2000，不会掉进插件分支）。
    {
        const auto& macros = _model.GetMacroBank().GetMacros();
        if (! macros.empty())
        {
            juce::PopupMenu macro_menu;
            for (int i = 0; i < (int) macros.size(); ++i)
                macro_menu.addItem (2000 + i, juce::String (u8"宏: ") + macros[(size_t) i].name, true,
                                    _model.GetAutomationTarget (_clip_id)
                                        == "macro:" + juce::String (macros[(size_t) i].id));
            menu.addSubMenu (juce::String (u8"宏 (Macro)"), macro_menu);
        }
    }

    // 轨道推子（主树 + pattern 内嵌套轨道；第 10 轮规格一致）。
    std::vector<std::pair<int, juce::String>> fader_tracks;
    const auto add_fader_track = [&] (const juce::ValueTree& track)
    {
        const auto type = (TrackType) (int) track.getProperty (kPropTrackType);
        if (type == TrackType::kAutomation || type == TrackType::kPattern)
            return;
        fader_tracks.emplace_back ((int) track.getProperty (kPropTrackId),
                                   track.getProperty (kPropTrackName).toString());
    };
    const auto tracks = _model.GetTracksTree();
    if (tracks.isValid())
    {
        for (const auto& track : tracks)
            add_fader_track (track);
        for (const auto& track : tracks)
        {
            const auto clips = track.getChildWithName (juce::Identifier ("Clips"));
            if (! clips.isValid())
                continue;
            for (const auto& clip : clips)
            {
                if (! _model.IsPatternClip ((int) clip.getProperty (kPropClipId)))
                    continue;
                const auto p_tracks = _model.GetPatternTracks ((int) clip.getProperty (kPropClipId));
                if (! p_tracks.isValid())
                    continue;
                for (const auto& p_track : p_tracks)
                    add_fader_track (p_track);
            }
        }
    }
    if (! fader_tracks.empty())
    {
        juce::PopupMenu track_menu;
        for (int i = 0; i < (int) fader_tracks.size(); ++i)
        {
            track_menu.addItem (100 + i * 2, juce::String (u8"音量：") + fader_tracks[(size_t) i].second);
            track_menu.addItem (101 + i * 2, juce::String (u8"声像：") + fader_tracks[(size_t) i].second);
        }
        menu.addSubMenu ("Track Fader", track_menu);
    }

    // 插件参数 + 内置 DSP 节点参数（主树 + 嵌套轨道节点图内全部节点；
    // id 从 200 起，与推子区不冲突）。第 13 轮：内置节点参数也可绑定自动化。
    int plugin_track_offset = 200;
    const auto add_plugin_params = [&] (int track_id, const juce::String& track_name,
                                        juce::PopupMenu& out_menu, int& out_base)
    {
        const auto* graph = _model.GetTrackGraph (track_id);
        if (graph == nullptr)
            return;
        juce::PopupMenu track_plugin_menu;
        bool any = false;
        for (const auto& entry : graph->GetNodes())
        {
            const auto type = entry.second.type;
            const bool is_utility = IsUtilityNodeType (type);
            if (type != MixNodeType::kPluginFX && type != MixNodeType::kPluginInstrument
                && ! is_utility)
                continue;
            if (is_utility)
            {
                // 内置 DSP 节点：参数定义表驱动（com/spl 只列有效槽位：
                // com = 输入数，spl = 频段数-1，避免 16/15 个无用参数刷屏）。
                auto* plugin = _engine.GetMixEngine().GetNodeProcessor (entry.first);
                if (plugin == nullptr)
                    continue;
                const auto defs = GetNodeParamDefs (type);
                int valid_slots = (int) defs.size();
                if (type == MixNodeType::kCombine)
                    valid_slots = juce::jmin (valid_slots, entry.second.num_input_pins);
                else if (type == MixNodeType::kCrossover)
                    valid_slots = juce::jmin (valid_slots, entry.second.num_output_pins - 1);
                if (valid_slots <= 0)
                    continue;   // 无参数节点（env/meter/sep/mono 等）不出菜单项
                for (int p = 0; p < valid_slots; ++p)
                {
                    track_plugin_menu.addItem (out_base + p,
                                               plugin->getName() + ": " + defs[(size_t) p].name
                                                   + "  [" + juce::String (track_id) + "]");
                }
                out_base += valid_slots;
                any = true;
                continue;
            }
            auto* plugin = _engine.GetMixEngine().GetPluginProcessor (entry.first);
            if (plugin == nullptr)
                continue;
            const auto& params = plugin->getParameters();
            if (params.isEmpty())
                continue;   // 无参数插件不出菜单项（避免 ID 偏移）
            for (int p = 0; p < (int) params.size(); ++p)
            {
                auto* param = params[(size_t) p];
                if (param == nullptr)
                    continue;
                const juce::String label = param->getName (64);
                track_plugin_menu.addItem (out_base + p,
                                           plugin->getName() + ": " + label + "  ["
                                               + juce::String (track_id) + "]");
            }
            out_base += (int) params.size();
            any = true;
        }
        if (any)
            all_params_menu->addSubMenu (track_name, track_plugin_menu);
    };
    if (tracks.isValid())
    {
        for (const auto& track : tracks)
        {
            const int track_id = (int) track.getProperty (kPropTrackId);
            const auto type = (TrackType) (int) track.getProperty (kPropTrackType);
            if (type == TrackType::kAutomation)
                continue;
            add_plugin_params (track_id, track.getProperty (kPropTrackName).toString(),
                               menu, plugin_track_offset);
        }
        for (const auto& track : tracks)
        {
            const auto clips = track.getChildWithName (juce::Identifier ("Clips"));
            if (! clips.isValid())
                continue;
            for (const auto& clip : clips)
            {
                if (! _model.IsPatternClip ((int) clip.getProperty (kPropClipId)))
                    continue;
                const auto p_tracks = _model.GetPatternTracks ((int) clip.getProperty (kPropClipId));
                if (! p_tracks.isValid())
                    continue;
                for (const auto& p_track : p_tracks)
                {
                    const int p_track_id = (int) p_track.getProperty (kPropTrackId);
                    add_plugin_params (p_track_id,
                                       p_track.getProperty (kPropTrackName).toString(),
                                       menu, plugin_track_offset);
                }
            }
        }
    }

    // 第 123 轮（用户："不要让我能控制网格毫无意义"）：网格档位不属于"绑定目标"，
    // 从绑定菜单里移除（窗口里本来就有独立的网格选择器）。
    menu.addSeparator();
    menu.addSubMenu ("Plugins", *all_params_menu);

    // 收集回调所需的数据（菜单关闭后模型仍可读）。
    struct BindData
    {
        std::vector<std::pair<int, juce::String>> fader_tracks;
        std::vector<std::tuple<int, MixNodeID, int>> plugin_params;  // (track, node, param)
    };
    auto bind_data = std::make_shared<BindData>();
    {
        // 与上方相同的枚举（回调时按同样顺序解析）。
        const auto add_fader_data = [&] (const juce::ValueTree& t)
        {
            const auto type = (TrackType) (int) t.getProperty (kPropTrackType);
            if (type == TrackType::kAutomation || type == TrackType::kPattern)
                return;
            bind_data->fader_tracks.emplace_back ((int) t.getProperty (kPropTrackId),
                                                  t.getProperty (kPropTrackName).toString());
        };
        for (const auto& track : tracks)
            add_fader_data (track);
        for (const auto& track : tracks)
        {
            const auto clips = track.getChildWithName (juce::Identifier ("Clips"));
            if (! clips.isValid())
                continue;
            for (const auto& clip : clips)
            {
                if (! _model.IsPatternClip ((int) clip.getProperty (kPropClipId)))
                    continue;
                const auto p_tracks = _model.GetPatternTracks ((int) clip.getProperty (kPropClipId));
                if (! p_tracks.isValid())
                    continue;
                for (const auto& p_track : p_tracks)
                    add_fader_data (p_track);
            }
        }
        const auto add_plugin_data = [&] (int track_id)
        {
            const auto* graph = _model.GetTrackGraph (track_id);
            if (graph == nullptr)
                return;
            for (const auto& entry : graph->GetNodes())
            {
                const auto type = entry.second.type;
                const bool is_utility = IsUtilityNodeType (type);
                if (type != MixNodeType::kPluginFX && type != MixNodeType::kPluginInstrument
                    && ! is_utility)
                    continue;
                if (is_utility)
                {
                    const auto defs = GetNodeParamDefs (type);
                    int valid_slots = (int) defs.size();
                    if (type == MixNodeType::kCombine)
                        valid_slots = juce::jmin (valid_slots, entry.second.num_input_pins);
                    else if (type == MixNodeType::kCrossover)
                        valid_slots = juce::jmin (valid_slots, entry.second.num_output_pins - 1);
                    if (valid_slots <= 0)
                        continue;
                    for (int p = 0; p < valid_slots; ++p)
                        bind_data->plugin_params.emplace_back (track_id, entry.first, p);
                    continue;
                }
                auto* plugin = _engine.GetMixEngine().GetPluginProcessor (entry.first);
                if (plugin == nullptr)
                    continue;
                const int num = (int) plugin->getParameters().size();
                if (num <= 0)
                    continue;
                for (int p = 0; p < num; ++p)
                    bind_data->plugin_params.emplace_back (track_id, entry.first, p);
            }
        };
        for (const auto& track : tracks)
        {
            const int track_id = (int) track.getProperty (kPropTrackId);
            if ((TrackType) (int) track.getProperty (kPropTrackType) == TrackType::kAutomation)
                continue;
            add_plugin_data (track_id);
        }
        for (const auto& track : tracks)
        {
            const auto clips = track.getChildWithName (juce::Identifier ("Clips"));
            if (! clips.isValid())
                continue;
            for (const auto& clip : clips)
            {
                if (! _model.IsPatternClip ((int) clip.getProperty (kPropClipId)))
                    continue;
                const auto p_tracks = _model.GetPatternTracks ((int) clip.getProperty (kPropClipId));
                if (! p_tracks.isValid())
                    continue;
                for (const auto& p_track : p_tracks)
                    add_plugin_data ((int) p_track.getProperty (kPropTrackId));
            }
        }
    }

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [this, bind_data, recent] (int result)
                        {
                            auto bind = [this] (const juce::String& target,
                                                const juce::String& display)
                            {
                                _model.SetAutomationTarget (_clip_id, target);
                                RecentAutomationTargets::Record (display, target);
                                RefreshTitle();
                                repaint();
                            };

                            // 第 112 轮：宏 id 段（2000+）先判，绝不会被
                            // "插件 200+n"或"网格 300+n"这些累加段吃掉。
                            if (result >= 2000)
                            {
                                const auto& macros = _model.GetMacroBank().GetMacros();
                                const int idx = result - 2000;
                                if (idx < (int) macros.size())
                                {
                                    const auto& m = macros[(size_t) idx];
                                    bind ("macro:" + juce::String (m.id),
                                          juce::String (u8"宏: ") + m.name);
                                }
                            }
                            else if (result >= 1 && result <= 3 && (int) recent.size() >= result)
                            {
                                const auto& entry = recent[(size_t) (result - 1)];
                                bind (entry.target, entry.display_name);
                            }
                            else if (result == 10)
                                bind ("bpm", "BPM (tempo)");
                            // 第 155 轮：11 / 12 已停用（拍号不再可自动化），
                            // 回调保留分支只为兼容旧工程里已存在的 timesig 曲线。
                            else if (result == 11)
                                bind ("timesig:num", "Time Signature (numerator)");
                            else if (result == 12)
                                bind ("timesig:den", "Time Signature (denominator)");
                            else if (result >= 100 && result < 100 + (int) bind_data->fader_tracks.size() * 2)
                            {
                                const int idx = (result - 100) / 2;
                                const int param_idx = (result - 100) % 2;
                                const auto& entry = bind_data->fader_tracks[(size_t) idx];
                                const juce::String param = param_idx == 0 ? "volume" : "pan";
                                const juce::String target = "track:" + juce::String (entry.first)
                                                            + ":" + param;
                                bind (target, (param_idx == 0 ? "Volume: " : "Pan: ") + entry.second);
                            }
                            else if (result >= 200 && result < 200 + (int) bind_data->plugin_params.size())
                            {
                                const auto& entry = bind_data->plugin_params[(size_t) (result - 200)];
                                const juce::String target = "plugin:" + juce::String (std::get<0> (entry))
                                                            + ":" + juce::String ((juce::int64) std::get<1> (entry))
                                                            + ":" + juce::String (std::get<2> (entry));
                                const auto desc = DescribeAutomationTarget (_model, _engine, target);
                                bind (target, desc.valid ? desc.display_name : target);
                            }
                            else if (result >= 300
                                     && result < 300 + ProjectModel::GetNumGridDivisions())
                            {
                                // 第 105 轮：只改本窗口档位，不写模型。
                                _local_grid_division = (GridDivision) (result - 300);
                                _grid_unit_beats = juce::jmax (
                                    1.0e-4, ProjectModel::GetGridUnitBeatsFor (_local_grid_division));
                                repaint();
                            }
                        });
}

} // namespace august
