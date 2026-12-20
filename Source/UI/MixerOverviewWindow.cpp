#include "MixerOverviewWindow.h"
#include "Theme.h"
#include "../Model/ProjectModelInternal.h"
// 第 145 轮：电平表要问宿主引擎拿峰值。本轮只允许改两个文件，
// 没法让 MainComponent 把 MixEngine 传进来 —— 见 ResolveEngine()。
#include "../MainComponent.h"
#include "NodeGraphEditor.h"
#include "../Audio/AudioEngine.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace august
{

namespace
{
juce::String TypeShort (MixNodeType type, const juce::String& title, const juce::String& label)
{
    switch (type)
    {
        case MixNodeType::kAudioIn:           return juce::String (u8"AudioIn");
        case MixNodeType::kMidiIn:            return juce::String (u8"MidiIn");
        case MixNodeType::kTrackAudioOut:     return juce::String (u8"TrackOut");
        case MixNodeType::kGroupAudioIn:      return juce::String (u8"GroupIn");
        case MixNodeType::kGroupAudioOut:     return juce::String (u8"GroupOut");
        case MixNodeType::kPluginFX:
        case MixNodeType::kPluginInstrument:  return title.isNotEmpty() ? title : juce::String ("VST3");
        case MixNodeType::kBroadcastSender:   return juce::String (u8"发送: ") + label;
        case MixNodeType::kBroadcastReceiver: return juce::String (u8"接收: ") + label;
        case MixNodeType::kCombine:           return "com";
        case MixNodeType::kSplit:             return "sep";
        case MixNodeType::kCrossover:         return "spl";
        case MixNodeType::kSwap:              return "chg";
        case MixNodeType::kMonoFold:          return "mono";
        case MixNodeType::kVolumeLin:
        case MixNodeType::kVolumeDB:          return "vol";
        case MixNodeType::kBalance:           return "bal";
        case MixNodeType::kPan:               return "pan";
        case MixNodeType::kDelayMs:
        case MixNodeType::kDelayBeats:        return "delay";
        case MixNodeType::kHoldMs:
        case MixNodeType::kHoldBeats:         return "hold";
        case MixNodeType::kMidiTranspose:     return "trans";
        case MixNodeType::kMidiNormalize:     return "norm";
        case MixNodeType::kMidiSender:        return juce::String (u8"MIDI 发送: ") + label;
        case MixNodeType::kMidiReceiver:      return juce::String (u8"MIDI 接收: ") + label;
        case MixNodeType::kMeter:             return "meter";
        case MixNodeType::kProbe:             return "probe";
        case MixNodeType::kEnv:               return "env";
        default:                              return title.isNotEmpty() ? title : juce::String ("node");
    }
}

// 推子读数：0 显示 "0.0"，<= -60 显示 "-∞"，其余保留 1 位小数。
juce::String FormatFaderDb (double db)
{
    if (db <= -59.95)
        return juce::String (u8"-∞");
    if (std::abs (db) < 0.05)
        return "0.0";
    return juce::String (db, 1);
}
} // namespace

//==============================================================================
// 第 145 轮：通道条（每轨一条 / 末尾一条主输出）。
//==============================================================================
class MixerOverviewComponent::ChannelStrip final : public juce::Component
{
public:
    ChannelStrip (MixerOverviewComponent& owner, ProjectModel& model, int track_id, bool master);
    ~ChannelStrip() override = default;

    void paint (juce::Graphics& g) override;
    void resized() override;
    void mouseEnter (const juce::MouseEvent& event) override;
    void mouseExit (const juce::MouseEvent& event) override;

    int GetTrackId() const noexcept { return _track_id; }
    bool IsMaster() const noexcept { return _master; }
    int GetStripWidth() const noexcept { return _master ? kMasterStripWidth : kStripWidth; }

    // 名称 / 颜色 / 音量 / 声像 / 静音独奏 / 输出目标 全部回填。
    void SyncFromModel();
    void SetPeak (float linear_peak, double now_ms);
    juce::String DebugSummary() const;

private:
    void ApplyThemeColours();
    void UpdateReadout();
    void OnFaderChanged();
    void OnPanChanged();
    void ToggleMute();
    void ToggleSolo();
    juce::String OutputTargetName() const;

    static constexpr int kStripWidth = 104;
    static constexpr int kMasterStripWidth = 116;

    static constexpr int kNameHeight = 24;
    static constexpr int kPanHeight = 20;
    static constexpr int kMSHeight = 22;
    static constexpr int kOutputHeight = 18;
    static constexpr int kReadoutHeight = 16;

    static constexpr double kMinDb = -60.0;
    static constexpr double kMaxDb = 6.0206;   // 第 176 轮：推子量程 0%–200%（线性 ×2）

    MixerOverviewComponent& _owner;
    ProjectModel& _model;
    const int _track_id = 0;
    const bool _master = false;

    juce::Slider _fader;
    juce::Slider _pan;
    juce::TextButton _mute { "M" };
    juce::TextButton _solo { "S" };

    juce::String _name;
    juce::String _output_name;
    juce::Colour _track_colour;
    juce::Rectangle<int> _meter_bounds, _db_bounds, _pan_label_bounds;
    bool _hover = false;
    bool _updating = false;

    float _meter_db = -60.0f;
    float _hold_db = -60.0f;
    double _hold_until_ms = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ChannelStrip)
};

MixerOverviewComponent::ChannelStrip::ChannelStrip (MixerOverviewComponent& owner, ProjectModel& model,
                                                    int track_id, bool master)
    : _owner (owner), _model (model), _track_id (track_id), _master (master)
{
    setOpaque (true);

    _fader.setSliderStyle (juce::Slider::LinearVertical);
    _fader.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    _fader.setRange (kMinDb, kMaxDb, 0.1);
    _fader.setValue (0.0, juce::dontSendNotification);
    _fader.setDoubleClickReturnValue (true, 0.0);
    // 第 167 轮：推子读数换成百分比（0 dB = 100%），提示语跟着改口径。
    _fader.setTooltip (_master ? juce::String (u8"主输出电平（总线推子在图里控制）")
                               : juce::String (u8"音量 0% .. 200%（0 dB = 100%，双击复位 100%）"));
    _fader.setEnabled (! _master);
    // 第 157 轮：Master 电平由总线推子在图里控制，这条通道条上的推子永远不可操作，
    // 显示它只会让人误以为点了有用 —— 直接隐藏，保留电平表和 dB 读数。
    _fader.setVisible (! _master);
    _fader.onValueChange = [this] { OnFaderChanged(); };
    addAndMakeVisible (_fader);

    _pan.setSliderStyle (juce::Slider::LinearHorizontal);
    _pan.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    _pan.setRange (-1.0, 1.0, 0.01);
    _pan.setValue (0.0, juce::dontSendNotification);
    _pan.setDoubleClickReturnValue (true, 0.0);
    _pan.setTooltip (juce::String (u8"声像：-1 = 左，+1 = 右（双击复位居中）"));
    _pan.setEnabled (! _master);
    _pan.onValueChange = [this] { OnPanChanged(); };
    addAndMakeVisible (_pan);

    _mute.setTooltip (juce::String (u8"静音这条轨道"));
    _mute.onClick = [this] { ToggleMute(); };
    addAndMakeVisible (_mute);

    _solo.setTooltip (juce::String (u8"独奏这条轨道"));
    _solo.onClick = [this] { ToggleSolo(); };
    addAndMakeVisible (_solo);

    if (_master)
    {
        _mute.setVisible (false);
        _solo.setVisible (false);
        _pan.setVisible (false);
    }

    // 推子/声像的配色是单一槽位 —— 直接绑定，换主题自动跟着走。
    august::ui::Theme::BindColour (_fader, juce::Slider::thumbColourId, august::ui::ThemeSlot::accent);
    august::ui::Theme::BindColour (_fader, juce::Slider::trackColourId, august::ui::ThemeSlot::control_on);
    august::ui::Theme::BindColour (_fader, juce::Slider::backgroundColourId, august::ui::ThemeSlot::grid_line);
    august::ui::Theme::BindColour (_pan, juce::Slider::thumbColourId, august::ui::ThemeSlot::accent);
    august::ui::Theme::BindColour (_pan, juce::Slider::trackColourId, august::ui::ThemeSlot::control_on);
    august::ui::Theme::BindColour (_pan, juce::Slider::backgroundColourId, august::ui::ThemeSlot::grid_line);

    // M/S 的底色依赖开关状态 —— 走 BindRefresh，换主题按当前状态重算。
    august::ui::Theme::BindRefresh (*this, [this] { ApplyThemeColours(); });

    SyncFromModel();
}

void MixerOverviewComponent::ChannelStrip::ApplyThemeColours()
{
    const bool muted = ! _master && _model.IsTrackMuted (_track_id);
    const bool soloed = ! _master && _model.IsTrackSoloed (_track_id);

    // 关：control_bg + 主题主文字（第 144 轮配色巡检要求"control_bg 上的字 = 主文字"）；
    // 开：状态色底 + 按底色明度自动选的黑/白字（warning 底上压深字才读得清）。
    const auto apply = [] (juce::TextButton& b, bool on, august::ui::ThemeSlot slot)
    {
        const auto& t = august::ui::Theme::Current();
        const auto bg = on ? august::ui::Theme::GetSlotColour (t, slot) : t.control_bg;
        const auto fg = on ? august::ui::Theme::ReadableTextOn (bg) : t.text;
        b.setColour (juce::TextButton::buttonColourId, bg);
        b.setColour (juce::TextButton::buttonOnColourId, bg);
        b.setColour (juce::TextButton::textColourOffId, fg);
        b.setColour (juce::TextButton::textColourOnId, fg);
    };
    apply (_mute, muted, august::ui::ThemeSlot::warning);
    apply (_solo, soloed, august::ui::ThemeSlot::accent);

    repaint();
}

juce::String MixerOverviewComponent::ChannelStrip::OutputTargetName() const
{
    if (_master)
        return juce::String (u8"全部信号的终点");

    // 第 151 轮（用户："总览通道条显示的路由目标不正确"）：
    // 旧版只读图级 GetTrackTargetGroups()，而引擎里真正生效的是**每个输出节点**
    // 各自的 route_targets（多 AudioOut 可各送不同组），外加广播 send。图级目标
    // 只是老工程的回退值。现在逐个输出节点读真实目标，节点多个时带序号；
    // 一个目标都没有 = 该输出节点送主输出（引擎约定）。
    const auto* graph = _model.GetTrackGraph (_track_id);
    if (graph == nullptr)
        return juce::String (u8"主输出");

    auto nameOfGroup = [this] (int g) -> juce::String
    {
        return g == 0 ? juce::String (u8"主输出") : _model.GetGroupName (g);
    };

    juce::StringArray lines;
    int out_index = 0;
    for (const auto& entry : graph->GetNodes())
    {
        if (entry.second.type == MixNodeType::kBroadcastSender)
        {
            const juce::String label = entry.second.broadcast_label;
            if (label.isNotEmpty())
                lines.add (juce::String (u8"发送→") + label);
            continue;
        }
        if (entry.second.type != MixNodeType::kTrackAudioOut
            && entry.second.type != MixNodeType::kGroupAudioOut)
            continue;

        ++out_index;
        juce::StringArray targets;
        const auto& node_targets = graph->GetNodeRouteTargets (entry.first);
        if (node_targets.empty())
        {
            // 回退：节点没单独设目标时读图级目标；图级也空 = 主输出。
            const auto fallback = graph->GetTargetGroupIds();
            if (fallback.empty())
                targets.add (juce::String (u8"主输出"));
            else
                for (const int g : fallback)
                    targets.add (nameOfGroup (g));
        }
        else
        {
            for (const int g : node_targets)
                targets.add (nameOfGroup (g));
        }

        juce::String line = targets.joinIntoString (", ");
        if (out_index > 1)
            line = juce::String (u8"输出") + juce::String (out_index)
                       + juce::String (u8"：") + line;
        lines.add (line);
    }

    if (lines.isEmpty())
        return juce::String (u8"主输出");
    return lines.joinIntoString (" | ");
}

void MixerOverviewComponent::ChannelStrip::SyncFromModel()
{
    if (_master)
    {
        _name = juce::String (u8"主输出");
        _output_name = OutputTargetName();
        _updating = true;
        _fader.setValue (0.0, juce::dontSendNotification);
        _pan.setValue (0.0, juce::dontSendNotification);
        _updating = false;
        UpdateReadout();
        ApplyThemeColours();
        repaint();
        return;
    }

    const auto track = _model.GetTrack (_track_id);
    if (! track.isValid())
        return;

    _name = track.getProperty (kPropTrackName).toString();
    if (_name.isEmpty())
        _name = juce::String (u8"轨道 ") + juce::String (_track_id);

    const juce::uint32 argb = (juce::uint32) (int) track.getProperty (kPropTrackColour, 0);
    // theme-ok: 轨道自定义颜色属于数据（用户选的颜色），不随主题变。
    _track_colour = argb != 0 ? juce::Colour (argb | 0xff000000u)
                              : august::ui::Theme::Current().accent;

    _output_name = OutputTargetName();

    // 值回填：拖动中的控件不抢（模型值与控件值本来就一致）；
    // 用 dontSendNotification 避免"回填 -> onValueChange -> 再写模型"的回环。
    _updating = true;
    if (! _fader.isMouseButtonDown())
    {
        const double gain = (double) track.getProperty (kPropTrackVolume, 1.0);
        const double db = gain > 0.0 ? juce::Decibels::gainToDecibels (gain, kMinDb) : kMinDb;
        _fader.setValue (juce::jlimit (kMinDb, kMaxDb, db), juce::dontSendNotification);
    }
    if (! _pan.isMouseButtonDown())
        _pan.setValue (juce::jlimit (-1.0, 1.0, (double) track.getProperty (kPropTrackPan, 0.0)),
                       juce::dontSendNotification);
    _updating = false;

    UpdateReadout();
    ApplyThemeColours();
    repaint();
}

// 电平：线性峰值 -> dB（-60 以下算静音）-> 0..1 高度。
// 峰值保持 1.5 s，之后按 20 dB/s（30Hz 下约 0.67 dB/帧）回落。
void MixerOverviewComponent::ChannelStrip::SetPeak (float linear_peak, double now_ms)
{
    const float db = juce::Decibels::gainToDecibels (juce::jmax (0.0f, linear_peak), (float) kMinDb);
    const bool meter_moved = std::abs (db - _meter_db) > 0.05f;
    _meter_db = db;

    const float hold_before = _hold_db;
    if (db >= _hold_db)
    {
        _hold_db = db;
        _hold_until_ms = now_ms + 1500.0;
    }
    else if (now_ms >= _hold_until_ms)
    {
        _hold_db = juce::jmax ((float) kMinDb, _hold_db - 0.67f);
    }
    const bool hold_moved = std::abs (_hold_db - hold_before) > 0.05f;

    if (meter_moved || hold_moved)
    {
        if (! _meter_bounds.isEmpty())
            repaint (_meter_bounds.expanded (1));
        if (_master && ! _db_bounds.isEmpty())
            repaint (_db_bounds.expanded (1));   // 主输出的读数就是电平
    }
}

void MixerOverviewComponent::ChannelStrip::UpdateReadout()
{
    if (! _db_bounds.isEmpty())
        repaint (_db_bounds.expanded (1));
}

void MixerOverviewComponent::ChannelStrip::OnFaderChanged()
{
    if (_updating || _master)
        return;

    const double db = _fader.getValue();
    const double gain = juce::Decibels::decibelsToGain (db, kMinDb);
    // 一次拖动 = 一个撤销事务（连续回调 < 300ms 不切事务）。
    _model.BeginUndoTransactionIfIdle ("mixer fader");
    _model.SetTrackVolume (_track_id, gain);
    repaint (_db_bounds.expanded (1));
}

void MixerOverviewComponent::ChannelStrip::OnPanChanged()
{
    if (_updating || _master)
        return;

    _model.BeginUndoTransactionIfIdle ("mixer pan");
    _model.SetTrackPan (_track_id, _pan.getValue());
}

void MixerOverviewComponent::ChannelStrip::ToggleMute()
{
    if (_master)
        return;

    _model.BeginUndoTransactionIfIdle ("mixer mute");
    _model.SetTrackMuted (_track_id, ! _model.IsTrackMuted (_track_id));
    ApplyThemeColours();
}

void MixerOverviewComponent::ChannelStrip::ToggleSolo()
{
    if (_master)
        return;

    _model.BeginUndoTransactionIfIdle ("mixer solo");
    _model.SetTrackSoloed (_track_id, ! _model.IsTrackSoloed (_track_id));
    ApplyThemeColours();
}

void MixerOverviewComponent::ChannelStrip::resized()
{
    auto r = getLocalBounds();

    r.removeFromTop (kNameHeight);
    r.removeFromTop (4);

    auto pan_row = r.removeFromTop (kPanHeight);
    _pan_label_bounds = pan_row.removeFromLeft (26);
    _pan.setBounds (pan_row.withTrimmedRight (6).reduced (0, 2));
    r.removeFromTop (4);

    r.removeFromBottom (kOutputHeight);
    auto ms_row = r.removeFromBottom (kMSHeight);
    const int total_ms = 40 * 2 + 4;
    ms_row = ms_row.withSizeKeepingCentre (juce::jmin (total_ms, ms_row.getWidth()), 20);
    _mute.setBounds (ms_row.removeFromLeft (40));
    ms_row.removeFromLeft (4);
    _solo.setBounds (ms_row.removeFromLeft (40));

    auto fader_area = r.reduced (0, 2);
    auto meter_col = fader_area.removeFromRight (16);
    _meter_bounds = meter_col.reduced (4, 0);
    auto readout = fader_area.removeFromBottom (kReadoutHeight);
    _db_bounds = readout;
    _fader.setBounds (fader_area.reduced (10, 2));
}

void MixerOverviewComponent::ChannelStrip::paint (juce::Graphics& g)
{
    const auto& t = august::ui::Theme::Current();

    auto bg = _master ? t.control_bg : t.panel_bg;
    if (_hover && ! _master)
        bg = august::ui::Theme::Shade (bg, 0.15f);

    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(), bg);

    auto r = getLocalBounds();

    // ① 顶部：轨道色条 + 轨名
    auto name_band = r.removeFromTop (kNameHeight);
    {
        const auto bar_colour = _master ? t.accent : _track_colour;
        g.setColour (bar_colour);
        g.fillRect (name_band.removeFromTop (4));
        g.setColour (august::ui::Theme::ReadableTextOn (bg));
        g.setFont (juce::Font (august::ui::UiFontOptions (12.0f)));
        g.drawText (_name, name_band.reduced (6, 0), juce::Justification::centred, true);
    }

    // ② 声像标签（全名只在 tooltip 里，见 _pan 的 setTooltip）
    g.setColour (t.dim_text);
    g.setFont (juce::Font (august::ui::UiFontOptions (9.0f)));
    g.drawText (juce::String (u8"声像"), _pan_label_bounds, juce::Justification::centredLeft, true);

    // ③ 电平表
    if (! _meter_bounds.isEmpty())
    {
        g.setColour (t.canvas_bg);
        g.fillRect (_meter_bounds);
        g.setColour (t.grid_line.withAlpha (0.7f));
        g.drawRect (_meter_bounds, 1);

        auto inner = _meter_bounds.reduced (1);
        const float db = juce::jlimit ((float) kMinDb, 0.0f, _meter_db);
        const float frac = juce::jlimit (0.0f, 1.0f, (db - (float) kMinDb) / (float) -kMinDb);
        const int bar_h = juce::roundToInt (inner.getHeight() * frac);
        auto bar = inner.removeFromBottom (bar_h);

        juce::Colour fill = t.success;
        if (db >= -1.0f)       fill = t.danger;    // 削波边缘
        else if (db >= -6.0f)  fill = t.warning;   // 接近 0 dB

        if (bar.getWidth() > 2)
        {
            // 双声道两段（引擎只给单声道峰值，左右同值 —— 见 .h 第 145 轮说明）
            auto left = bar.removeFromLeft (bar.getWidth() / 2);
            g.setColour (fill);
            g.fillRect (left.withTrimmedRight (1));
            g.fillRect (bar.withTrimmedLeft (1));
        }

        // 刻度：-48 / -24 / -6 dB
        g.setColour (t.grid_line);
        for (const float tick_db : { -48.0f, -24.0f, -6.0f })
        {
            const float y = (float) _meter_bounds.getBottom()
                            - (_meter_bounds.getHeight() - 2) * ((tick_db - (float) kMinDb) / (float) -kMinDb) - 1.0f;
            g.fillRect (juce::Rectangle<float> ((float) _meter_bounds.getX() + 1.0f, y,
                                                (float) _meter_bounds.getWidth() - 2.0f, 1.0f));
        }

        // 峰值保持线
        if (_hold_db > -59.5f)
        {
            const float hy = (float) _meter_bounds.getBottom()
                             - (_meter_bounds.getHeight() - 2) * ((_hold_db - (float) kMinDb) / (float) -kMinDb) - 1.0f;
            g.setColour (t.text);
            g.fillRect (juce::Rectangle<float> ((float) _meter_bounds.getX(), hy,
                                                (float) _meter_bounds.getWidth(), 1.0f));
        }
    }

    // ④ dB 读数（等宽，1 位小数）
    if (! _db_bounds.isEmpty())
    {
        const double shown = _master ? (double) _meter_db : _fader.getValue();
        g.setColour (august::ui::Theme::ReadableTextOn (bg));
        g.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(),
                                                  12.0f, juce::Font::plain)));
        // 第 167 轮：普通轨读百分比；主输出那条读的是**电平表**（表用 dB 才看得出
        // 动态余量），保持 dB 不变 —— 用户说的"fader 上的 vol"是推子，不是电平表。
        g.drawText (_master ? FormatFaderDb (shown) : august::FormatFaderPercent (shown),
                    _db_bounds, juce::Justification::centred, false);
    }

    // ⑤ 底部：输出目标
    {
        auto bottom = getLocalBounds().removeFromBottom (kOutputHeight);
        g.setColour (t.dim_text);
        g.setFont (juce::Font (august::ui::UiFontOptions (10.0f)));
        g.drawText (juce::String (u8"→ ") + _output_name, bottom.reduced (6, 0),
                    juce::Justification::centred, true);
    }

    // 条与条之间 1px 分隔线
    g.setColour (t.grid_line);
    g.fillRect (getWidth() - 1, 0, 1, getHeight());
}

void MixerOverviewComponent::ChannelStrip::mouseEnter (const juce::MouseEvent&)
{
    _hover = true;
    if (! _master)
        repaint();
}

void MixerOverviewComponent::ChannelStrip::mouseExit (const juce::MouseEvent&)
{
    _hover = false;
    if (! _master)
        repaint();
}

juce::String MixerOverviewComponent::ChannelStrip::DebugSummary() const
{
    const double db = _master ? (double) _meter_db : _fader.getValue();
    return juce::String (_track_id) + ":" + _name + ":" + FormatFaderDb (db)
           + ":" + juce::String (_pan.getValue(), 2)
           + ":" + (_master ? juce::String ("-") : juce::String (_model.IsTrackMuted (_track_id) ? 1 : 0))
           + juce::String (_master ? "-" : juce::String (_model.IsTrackSoloed (_track_id) ? 1 : 0))
           // 第 152 轮：效果器链预览已删，摘要不再有槽位字段。
           // 第 151 轮：路由目标进摘要（探针验"多输出节点各送不同组"显示正确）。
           + ":out=" + _output_name;
}

//==============================================================================
// 第 145 轮：拓扑画布（放在内部 Viewport 里，工具条才能钉住）。
// 绘制/命中全部转交 MixerOverviewComponent —— 第 104~111 轮的逻辑一行没改。
//==============================================================================
class MixerOverviewComponent::TopologyCanvas final : public juce::Component,
                                                     public juce::SettableTooltipClient
{
public:
    explicit TopologyCanvas (MixerOverviewComponent& owner) : _owner (owner) { setOpaque (true); }

    void paint (juce::Graphics& g) override
    {
        august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                          august::ui::Theme::Current().canvas_bg);
        _owner.paintTopology (g);
    }
    void mouseMove (const juce::MouseEvent& e) override { _owner.mouseMoveTopology (e); }
    void mouseDown (const juce::MouseEvent& e) override { _owner.mouseDownTopology (e); }
    void mouseDrag (const juce::MouseEvent& e) override { _owner.mouseDragTopology (e); }
    void mouseUp (const juce::MouseEvent& e) override { _owner.mouseUpTopology (e); }
    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        _owner.mouseWheelMove (e, w);
    }

private:
    MixerOverviewComponent& _owner;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TopologyCanvas)
};

//==============================================================================
MixerOverviewComponent::MixerOverviewComponent (ProjectModel& model,
                                                std::function<void (int)> on_open_graph,
                                                std::function<void (int, MixNodeID)> on_open_plugin,
                                                std::function<float (int)> track_peak_provider,
                                                std::function<float()> master_peak_provider,
                                                std::function<void (int)> on_graph_edited,
                                                AudioEngine* engine)
    : _model (model), _on_open_graph (std::move (on_open_graph)),
      _on_open_plugin (std::move (on_open_plugin)),
      _track_peak_provider (std::move (track_peak_provider)),
      _master_peak_provider (std::move (master_peak_provider)),
      _engine_ptr (engine),
      _on_graph_edited (std::move (on_graph_edited))
{
    setOpaque (true);

    //---- 工具条：两个视图按钮（单选）+ 一句提示 ----
    for (auto* b : { &_strips_button, &_topology_button })
    {
        b->setClickingTogglesState (true);
        b->setRadioGroupId (0x1457, juce::dontSendNotification);
        addAndMakeVisible (*b);
    }
    _strips_button.setTooltip (juce::String (u8"通道条：每条轨道一个推子"));
    _topology_button.setTooltip (juce::String (u8"路由拓扑：全部节点与连线"));
    _strips_button.onClick = [this] { SetView (View::kStrips); };
    _topology_button.onClick = [this] { SetView (View::kTopology); };
    august::ui::Theme::BindRefresh (*this, [this] { UpdateViewButtons(); });

    //---- 通道条 ----
    _strip_viewport.setScrollBarsShown (false, true);   // 只横向滚，纵向按视口高度铺满
    _strip_viewport.setViewedComponent (&_strip_host, false);
    addAndMakeVisible (_strip_viewport);

    //---- 拓扑 ----
    _canvas = std::make_unique<TopologyCanvas> (*this);
    _topology_viewport.setScrollBarsShown (true, true);
    _topology_viewport.setViewedComponent (_canvas.get(), false);
    addAndMakeVisible (_topology_viewport);
    _topology_viewport.setVisible (false);

    // 第 152 轮：路由页直接用 R 编辑器本体（同一套节点卡片/旋钮/连线/缩放平移）。
    RebuildMergedGraph();
    if (_engine_ptr != nullptr)
    {
        _route_editor = std::make_unique<NodeGraphEditorComponent> (
            _model, *_engine_ptr, 0, _merged_graph.get(),
            [this] { CommitMergedGraph(); },
            [this] (MixNodeID id) -> int
            {
                const auto it = _merged_map.find (id);
                return it != _merged_map.end() ? it->second.owner : 0;
            });
        // 第 157 轮：轨道 → 目标组 GroupAudioIn 的路由线。模型里它是"目标组"
        // 元数据而不是连线，所以 R 页必须单独画，否则看起来像直连设备输出。
        _route_editor->SetExternalRouteProvider ([this]
        {
            std::vector<std::pair<MixNodeID, MixNodeID>> out;
            if (_merged_graph == nullptr)
                return out;
            std::map<std::pair<int, MixNodeID>, MixNodeID> merged_of;
            for (const auto& kv : _merged_map)
                merged_of[std::make_pair (kv.second.owner, kv.second.source_id)] = kv.first;

            const auto add_for = [&] (int owner)
            {
                const auto* graph = _model.GetTrackGraph (owner);
                if (graph == nullptr)
                    return;
                const auto graph_targets = graph->GetTargetGroupIds();
                for (const auto& entry : graph->GetNodes())
                {
                    const bool is_out = entry.second.type == MixNodeType::kTrackAudioOut
                                        || entry.second.type == MixNodeType::kGroupAudioOut;
                    const bool node_targets = graph->HasNodeRouteTargets (entry.first);
                    if (! is_out && ! node_targets)
                        continue;
                    // 组 0 自己的输出走 MasterBus，不算跨图输入。
                    if (owner == 0 && ! node_targets)
                        continue;
                    std::vector<int> targets = node_targets
                        ? graph->GetNodeRouteTargets (entry.first)
                        : graph_targets;
                    if (targets.empty())
                        targets = { 0 };
                    const auto src_it = merged_of.find (std::make_pair (owner, entry.first));
                    if (src_it == merged_of.end())
                        continue;
                    for (const int g : targets)
                    {
                        const auto* dest_graph = _model.GetTrackGraph (g);
                        if (dest_graph == nullptr)
                            continue;
                        const auto dst_it = merged_of.find (
                            std::make_pair (g, dest_graph->GetInputNode()));
                        if (dst_it == merged_of.end())
                            continue;
                        out.push_back ({ src_it->second, dst_it->second });
                    }
                }
            };

            add_for (0);
            for (const int g : _model.GetGroupIds())
                add_for (g);
            for (const auto& tr : _model.GetTracksTree())
            {
                const auto type = (TrackType) (int) tr.getProperty (kPropTrackType);
                if (type == TrackType::kPattern || type == TrackType::kAutomation)
                    continue;
                add_for ((int) tr.getProperty (kPropTrackId, 0));
            }
            return out;
        });
        _route_editor->OnOpenPluginEditor = [this] (int owner, MixNodeID id)
        {
            if (_on_open_plugin != nullptr)
                _on_open_plugin (owner, id);
        };
        addAndMakeVisible (*_route_editor);
        _route_editor->setVisible (false);
    }

    rebuild();          // 拓扑数据先就绪（两个视图共用）
    RefreshStrips();    // 通道条构造时就建好 —— 探针立刻可查
    SetView (View::kStrips);
    UpdateTimerState();
}

MixerOverviewComponent::~MixerOverviewComponent()
{
    stopTimer();
    _strip_viewport.setViewedComponent (nullptr, false);
    _topology_viewport.setViewedComponent (nullptr, false);
}

void MixerOverviewComponent::UpdateTimerState()
{
    if (isShowing())
    {
        if (! isTimerRunning())
            startTimerHz (30);
    }
    else
    {
        stopTimer();
    }
}

void MixerOverviewComponent::visibilityChanged()
{
    UpdateTimerState();
}

void MixerOverviewComponent::parentHierarchyChanged()
{
    UpdateTimerState();
}

void MixerOverviewComponent::UpdateViewButtons()
{
    // 与通道条 M/S 同一套规则（第 144 轮）：未选中 = control_bg + 主文字，
    // 选中 = control_on + 按底色取色。
    auto style = [] (juce::TextButton& b, bool on)
    {
        const auto& t = august::ui::Theme::Current();
        const auto bg = on ? t.control_on : t.control_bg;
        const auto fg = on ? august::ui::Theme::ReadableTextOn (bg) : t.text;
        b.setColour (juce::TextButton::buttonColourId, bg);
        b.setColour (juce::TextButton::buttonOnColourId, bg);
        b.setColour (juce::TextButton::textColourOffId, fg);
        b.setColour (juce::TextButton::textColourOnId, fg);
    };
    _strips_button.setToggleState (_view == View::kStrips, juce::dontSendNotification);
    _topology_button.setToggleState (_view == View::kTopology, juce::dontSendNotification);
    style (_strips_button, _view == View::kStrips);
    style (_topology_button, _view == View::kTopology);
}

void MixerOverviewComponent::SetView (View view)
{
    _view = view;
    _strip_viewport.setVisible (view == View::kStrips);
    _topology_viewport.setVisible (view == View::kTopology && _route_editor == nullptr);
    if (_route_editor != nullptr)
    {
        _route_editor->setVisible (view == View::kTopology);
        if (view == View::kTopology)
        {
            RebuildMergedGraph();
            _route_editor->RefreshNodeLayoutForTest();
        }
    }
    UpdateViewButtons();
    resized();
    repaint();
}

void MixerOverviewComponent::resized()
{
    auto area = getLocalBounds();
    auto toolbar = area.removeFromTop (kToolbarHeight);

    auto btn_area = toolbar.reduced (8, 5);
    _strips_button.setBounds (btn_area.removeFromLeft (76));
    btn_area.removeFromLeft (4);
    _topology_button.setBounds (btn_area.removeFromLeft (88));

    _strip_viewport.setBounds (area);
    _topology_viewport.setBounds (area);
    if (_route_editor != nullptr)
        _route_editor->setBounds (area);
    LayoutStrips();
}

void MixerOverviewComponent::paint (juce::Graphics& g)
{
    auto full = getLocalBounds();
    auto bar = full.removeFromTop (kToolbarHeight);

    august::ui::Theme::FillBackground (*this, g, full.toFloat(),
                                      august::ui::Theme::Current().panel_bg);

    const auto& t = august::ui::Theme::Current();
    g.setColour (t.panel_bg);
    g.fillRect (bar);
    g.setColour (t.grid_line);
    g.fillRect (0, kToolbarHeight - 1, getWidth(), 1);

    g.setColour (t.dim_text);
    g.setFont (juce::Font (august::ui::UiFontOptions (12.0f)));
    // 右侧留出 34px：窗口的「书」按钮（ManualButton）浮在视口右上角。
    // 第 151 轮：让用户看得见"总览本身就是编辑器"。
    g.drawText (_view == View::kTopology
                    ? juce::String (u8"同单轨 R：拖节点/引脚连线 · 右键菜单 · 中键平移 · 滚轮缩放")
                    : juce::String (u8"双击推子复位 100%（0 dB）"),
                bar.withTrimmedLeft (190).withTrimmedRight (34),
                juce::Justification::centredRight, true);
}

//==============================================================================
void MixerOverviewComponent::timerCallback()
{
    ++_tick;

    // 结构（轨道增删/顺序/改名/换色）与拓扑 2Hz 刷新；电平 30Hz。
    if (_tick % 15 == 1)
    {
        rebuild();
        ScheduleRefresh();
    }

    UpdateMeters();
}

void MixerOverviewComponent::ScheduleRefresh()
{
    if (_refresh_pending)
        return;
    _refresh_pending = true;

    // 结构重建永远排队到消息循环：在行/按钮的 mouseUp 栈里同步销毁控件会 UAF。
    juce::Component::SafePointer<MixerOverviewComponent> safe (this);
    juce::MessageManager::callAsync ([safe]() mutable
    {
        if (auto* self = safe.getComponent())
        {
            self->_refresh_pending = false;
            self->RefreshStrips();
        }
    });
}

void MixerOverviewComponent::RefreshStrips()
{
    // 轨道顺序 = 主树顺序（pattern 是纯容器、automation 无引擎节点 → 跳过）。
    std::vector<int> ids;
    for (const auto& track : _model.GetTracksTree())
    {
        const auto type = (TrackType) (int) track.getProperty (kPropTrackType);
        if (type == TrackType::kPattern || type == TrackType::kAutomation)
            continue;
        const int tid = (int) track.getProperty (kPropTrackId, 0);
        if (tid > 0)
            ids.push_back (tid);
    }

    if (ids != _strip_track_ids)
    {
        _strip_track_ids = ids;
        _strips.clear();

        for (const int tid : ids)
        {
            auto strip = std::make_unique<ChannelStrip> (*this, _model, tid, false);
            _strip_host.addAndMakeVisible (*strip);
            _strips.push_back (std::move (strip));
        }
        // 末尾追加主输出条（accent 强调，与普通轨区分）。
        auto master = std::make_unique<ChannelStrip> (*this, _model, 0, true);
        _strip_host.addAndMakeVisible (*master);
        _strips.push_back (std::move (master));

        LayoutStrips();
    }

    for (auto& strip : _strips)
        strip->SyncFromModel();
}

void MixerOverviewComponent::LayoutStrips()
{
    int x = 0;
    int total = 0;
    for (const auto& strip : _strips)
        total += strip->GetStripWidth() + 1;

    const int view_w = _strip_viewport.getWidth();
    const int view_h = _strip_viewport.getHeight();
    const bool hbar = total > view_w;
    // 140 是通道条自身布局的下限（名称/槽/声像/推子/读数/M·S/输出）。
    // 视口暂时为 0（构造期/未布局）时不要算出负高度。
    const int host_h = juce::jmax (220, view_h - (hbar ? _strip_viewport.getScrollBarThickness() : 0) - 8);

    for (auto& strip : _strips)
    {
        strip->setBounds (x, 0, strip->GetStripWidth(), host_h);
        x += strip->GetStripWidth() + 1;
    }

    _strip_host.setSize (juce::jmax (x, view_w), host_h);
}

void MixerOverviewComponent::UpdateMeters()
{
    if (_view != View::kStrips)
        return;   // 拓扑视图下没有表可画

    const double now = juce::Time::getMillisecondCounterHiRes();
    const juce::Rectangle<int> visible (_strip_viewport.getViewPositionX(),
                                        _strip_viewport.getViewPositionY(),
                                        _strip_viewport.getViewWidth(),
                                        _strip_viewport.getViewHeight());
    for (auto& strip : _strips)
    {
        if (! strip->getBounds().intersects (visible))
            continue;   // 只喂可见的通道条（横向滚出去的不用算）
        strip->SetPeak (strip->IsMaster() ? PeakOfMaster() : PeakOfTrack (strip->GetTrackId()), now);
    }
}

float MixerOverviewComponent::PeakOfTrack (int track_id) const
{
    if (_track_peak_provider != nullptr)
        return _track_peak_provider (track_id);
    if (auto* engine = ResolveEngine())
        return engine->GetTrackPeak (track_id);
    return 0.0f;
}

float MixerOverviewComponent::PeakOfMaster() const
{
    if (_master_peak_provider != nullptr)
        return _master_peak_provider();
    if (auto* engine = ResolveEngine())
        return engine->GetLastGraphOutPeak();
    return 0.0f;
}

// 第 145 轮：宿主引擎的取用。
// ★ 妥协：本轮只允许改 MixerOverviewWindow.{h,cpp}，无法让 MainComponent 把
//   MixEngine 注入进来。这里沿"主窗口内容组件 = MainComponent"这个既有事实
//   反查一次并缓存（SafePointer 在宿主销毁后自动置空）。离屏探针没有主窗口时
//   返回 nullptr，电平表保持 0（不崩、不刷错误日志）。
//   MainComponent 的文件一旦可以改，改成构造时传入 provider 即可删掉这段。
MixEngine* MixerOverviewComponent::ResolveEngine() const
{
    auto* host = _host.getComponent();
    if (host == nullptr)
    {
        for (int i = 0; i < juce::TopLevelWindow::getNumTopLevelWindows(); ++i)
        {
            auto* doc = dynamic_cast<juce::DocumentWindow*> (juce::TopLevelWindow::getTopLevelWindow (i));
            if (doc == nullptr)
                continue;
            if (auto* mc = dynamic_cast<MainComponent*> (doc->getContentComponent()))
            {
                _host = mc;
                host = mc;
                break;
            }
        }
    }

    if (auto* mc = dynamic_cast<MainComponent*> (host))
        return &mc->DebugEngine().GetMixEngine();
    return nullptr;
}

void MixerOverviewComponent::OpenGraphOf (int owner) const
{
    if (_on_open_graph != nullptr)
        _on_open_graph (owner);
}

//==============================================================================
// 拓扑：绘制与命中的坐标换算
//==============================================================================
juce::Point<int> MixerOverviewComponent::CanvasToComponent (juce::Point<float> p) const
{
    const auto offset = _topology_viewport.getPosition() - _topology_viewport.getViewPosition();
    return (p + offset.toFloat()).roundToInt();
}

juce::Point<float> MixerOverviewComponent::ComponentToCanvas (juce::Point<float> p) const
{
    const auto offset = _topology_viewport.getPosition() - _topology_viewport.getViewPosition();
    return p - offset.toFloat();
}

juce::Viewport* MixerOverviewComponent::ActiveViewport() noexcept
{
    return _view == View::kTopology ? &_topology_viewport : &_strip_viewport;
}

juce::Viewport* MixerOverviewComponent::ScrollWheel (const juce::MouseWheelDetails& wheel, bool shift)
{
    // JUCE 只给"归一化"的 delta（一格约 0.1~0.2），乘以像素系数换算成滚动量。
    constexpr double kPixelsPerDelta = 420.0;
    double dx = 0.0;
    double dy = 0.0;

    if (std::abs (wheel.deltaX) > 0.0001f)
        dx -= (double) wheel.deltaX * kPixelsPerDelta;          // 水平滚轮 = 左右
    if (std::abs (wheel.deltaY) > 0.0001f)
    {
        if (shift)
            dx -= (double) wheel.deltaY * kPixelsPerDelta;      // Shift + 滚轮 = 左右
        else
            dy -= (double) wheel.deltaY * kPixelsPerDelta;      // 普通滚轮 = 上下
    }

    if (dx == 0.0 && dy == 0.0)
        return ActiveViewport();

    auto* vp = ActiveViewport();
    const auto before = vp->getViewPosition();
    vp->setViewPosition (before.x + (int) std::lround (dx),
                         before.y + (int) std::lround (dy));
    if (vp->getViewPosition() != before)
        return vp;

    // 当前视图不需要这个方向的滚动（通道条不纵向滚）→ 交给外层窗口的 Viewport。
    if (auto* outer = findParentComponentOfClass<juce::Viewport>())
    {
        const auto outer_before = outer->getViewPosition();
        outer->setViewPosition (outer_before.x + (int) std::lround (dx),
                                outer_before.y + (int) std::lround (dy));
        if (outer->getViewPosition() != outer_before)
            return outer;
    }
    return vp;
}

void MixerOverviewComponent::mouseWheelMove (const juce::MouseEvent& event,
                                             const juce::MouseWheelDetails& wheel)
{
    ScrollWheel (wheel, event.mods.isShiftDown());
}

juce::Point<int> MixerOverviewComponent::DebugWheel (float delta_x, float delta_y, bool shift)
{
    juce::MouseEvent event (juce::Desktop::getInstance().getMainMouseSource(),
                            juce::Point<float> (10.0f, 10.0f),
                            shift ? juce::ModifierKeys (juce::ModifierKeys::shiftModifier)
                                  : juce::ModifierKeys(),
                            1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                            this, nullptr,
                            juce::Time::getCurrentTime(), juce::Point<float> (10.0f, 10.0f),
                            juce::Time::getCurrentTime(), 1, false);

    juce::MouseWheelDetails wheel;
    wheel.deltaX = delta_x;
    wheel.deltaY = delta_y;
    wheel.isReversed = false;
    wheel.isSmooth = false;
    wheel.isInertial = false;

    auto* vp = ScrollWheel (wheel, shift);
    if (vp == nullptr)
        return { -1, -1 };

    const auto pos = vp->getViewPosition();
    return { pos.x, pos.y };
}

//==============================================================================
void MixerOverviewComponent::rebuild()
{
    std::vector<Node> nodes;
    std::vector<Edge> edges;
    auto addEdge = [&edges] (int from, int to, bool dashed, const juce::String& label)
    {
        if (from < 0 || to < 0)
            return;
        for (const auto& e : edges)
            if (e.from == from && e.to == to && e.dashed == dashed && e.label == label)
                return;
        edges.push_back ({ from, to, dashed, label });
    };
    std::map<std::pair<int, MixNodeID>, int> index;
    juce::uint32 sig = 0x9e3779b9u;

    auto addNode = [&] (int owner, MixNodeID id, const juce::String& title,
                        const juce::String& ownerName, MixNodeType type, bool master)
    {
        auto key = std::make_pair (owner, id);
        if (index.count (key) != 0)
            return index[key];
        Node n;
        n.owner = owner;
        n.id = id;
        n.title = title;
        n.owner_name = ownerName;
        n.type = type;
        n.master = master;
        n.tint = OwnerColour (owner);   // 第 107 轮：连线/色条按所属轨道·组着色
        nodes.push_back (n);
        index[key] = (int) nodes.size() - 1;
        return index[key];
    };

    auto ownerName = [&] (int owner) -> juce::String
    {
        if (_model.IsGroup (owner))
            return _model.GetGroupName (owner);
        const auto track = _model.GetTrack (owner);
        return track.isValid() ? track.getProperty (kPropTrackName).toString() : juce::String();
    };

    //------------------------------------------------------------------------
    // ① 收集图：全部组（含 master 的合成终点）+ 主树轨道 + pattern 嵌套轨。
    //------------------------------------------------------------------------
    struct GraphRef { int owner; const NodeGraphModel* graph; juce::String name; };
    std::vector<GraphRef> graphs;

    //==========================================================================
    // 第 156 轮（用户："现在一个轨道明明应该先发给 Master 再经过 master 的链路
    // 再输出，但是现在在总览里看起来直接就到音频设备了，而且我打开总览
    // Master 链路上的效果器都消失了"）：
    //
    // 真因：`GetGroupIds()` **跳过组 0**（Master 是特殊组，由 EnsureMasterGroup
    // 单独维护），所以这里收集图时 Master 的图从来没进 graphs ——
    //   · Master 上挂的 EQ/压缩/混响节点不在 nodes 里 → 画不出来（"消失了"）；
    //   · 所有轨道/组的输出都直接连到下面合成的 `MasterBus` 终点
    //     → 看起来"绕过 Master 直接到设备"。
    // 修法：把组 0 的图也收进来（名字固定 "Master"），并把"终点"改成
    // "组 0 的 GroupAudioOut → MasterBus（设备）"这一段真实链路。
    //==========================================================================
    if (const auto* master_graph = _model.GetTrackGraph (0);
        master_graph != nullptr && master_graph->GetNumNodes() > 0)
        graphs.push_back ({ 0, master_graph, juce::String ("Master") });

    for (const int g : _model.GetGroupIds())
    {
        if (const auto* graph = _model.GetTrackGraph (g); graph != nullptr && graph->GetNumNodes() > 0)
            graphs.push_back ({ g, graph, ownerName (g) });
    }

    const auto tracks = _model.GetTracksTree();
    for (const auto& track : tracks)
    {
        const auto type = (TrackType) (int) track.getProperty (kPropTrackType);
        if (type == TrackType::kPattern || type == TrackType::kAutomation)
            continue;
        const int tid = (int) track.getProperty (kPropTrackId);
        if (const auto* graph = _model.GetTrackGraph (tid); graph != nullptr && graph->GetNumNodes() > 0)
            graphs.push_back ({ tid, graph,
                                    [&] { const auto tr = _model.GetTrack (tid); return tr.isValid() ? tr.getProperty (kPropTrackName).toString() : juce::String(); }() });
    }

    for (const auto& track : tracks)
    {
        const auto clips = track.getChildWithName (juce::Identifier ("Clips"));
        if (! clips.isValid())
            continue;
        for (const auto& clip : clips)
        {
            const auto pattern_tracks = clip.getChildWithName (juce::Identifier ("PatternData"))
                                               .getChildWithName (juce::Identifier ("Tracks"));
            for (const auto& pt : pattern_tracks)
            {
                const auto pt_type = (TrackType) (int) pt.getProperty (kPropTrackType);
                if (pt_type == TrackType::kAutomation)
                    continue;
                const int pid = (int) pt.getProperty (juce::Identifier ("id"), 0);
                if (pid <= 0)
                    continue;
                if (const auto* graph = _model.GetTrackGraph (pid); graph != nullptr && graph->GetNumNodes() > 0)
                    graphs.push_back ({ pid, graph, pt.getProperty (kPropTrackName).toString() });
            }
        }
    }

    //------------------------------------------------------------------------
    // ② 节点入表。
    //------------------------------------------------------------------------
    for (const auto& gr : graphs)
        for (const auto& entry : gr.graph->GetNodes())
        {
            const juce::String label = entry.second.broadcast_label;
            addNode (gr.owner, entry.first,
                     TypeShort (entry.second.type, entry.second.title, label),
                     gr.name, entry.second.type, false);
        }

    const int master_idx = addNode (-1, MixNodeID (1), u8"MasterBus", juce::String(),
                                    MixNodeType::kGroupAudioOut, true);
    sig = sig * 31u + (juce::uint32) nodes.size();

    // 第 156 轮：Master 组的输出节点 -> MasterBus（设备）。这一条边就是
    // "Master 链路的终点"，没有它，Master 的节点会孤零零地挂在图上。
    if (const auto* master_graph = _model.GetTrackGraph (0); master_graph != nullptr)
        for (const auto& entry : master_graph->GetNodes())
            if (entry.second.type == MixNodeType::kGroupAudioOut)
            {
                const auto key = std::make_pair (0, entry.first);
                if (index.count (key) != 0)
                    addEdge (index[key], master_idx, false, {});
            }

    auto findGroupInNode = [&] (int group_id) -> int
    {
        if (const auto* graph = _model.GetTrackGraph (group_id); graph != nullptr)
            for (const auto& entry : graph->GetNodes())
                if (entry.second.type == MixNodeType::kGroupAudioIn)
                {
                    // 第 156 轮：组 0（Master）现在也进 index 了，但仍要容错 ——
                    // 组图可能只建了一半（没有 in 节点）或刚被删。
                    const auto it = index.find (std::make_pair (group_id, entry.first));
                    return it != index.end() ? it->second : -1;
                }
        return -1;
    };

    //------------------------------------------------------------------------
    // ③ 连线：图内 + 跨图路由（Post / 节点级 / Pre-FX）。
    //------------------------------------------------------------------------
    for (const auto& gr : graphs)
    {
        const auto* graph = gr.graph;

        for (const auto& conn : graph->GetConnections())
        {
            const auto from_key = std::make_pair (gr.owner, conn.source.node_id);
            const auto to_key = std::make_pair (gr.owner, conn.dest.node_id);
            if (index.count (from_key) != 0 && index.count (to_key) != 0)
                addEdge (index[from_key], index[to_key], false, {});
        }

        for (const auto& entry : graph->GetNodes())
        {
            const bool is_out = entry.second.type == MixNodeType::kTrackAudioOut
                                || entry.second.type == MixNodeType::kGroupAudioOut;
            const bool node_targets = graph->HasNodeRouteTargets (entry.first);
            if (! is_out && ! node_targets)
                continue;

            std::vector<int> targets = node_targets
                                           ? graph->GetNodeRouteTargets (entry.first)
                                           : graph->GetTargetGroupIds();
            if (targets.empty())
                targets = { 0 };   // 空 = Master Bus

            for (const int g : targets)
            {
                int dest = -1;
                if (g == 0)
                {
                    // 第 156 轮：0 = Master。组 0 有图时先接它的 GroupAudioIn，
                    // 这样 Master 上的效果器才会出现在信号流中间；没有图才直连设备。
                    // 组 0 自己的输出节点不能接自己的输入（成环）—— 那条边在上面
                    // 单独连到 master_idx 了。
                    const bool self_out = (gr.owner == 0)
                                          && (entry.second.type == MixNodeType::kGroupAudioOut);
                    dest = self_out ? master_idx : findGroupInNode (0);
                    if (dest < 0)
                        dest = master_idx;
                }
                else
                {
                    dest = findGroupInNode (g);
                }
                if (dest < 0)
                    continue;
                const auto from_key = std::make_pair (gr.owner, entry.first);
                if (index.count (from_key) == 0 || index[from_key] == dest)
                    continue;
                addEdge (index[from_key], dest, false, {});
            }
        }

        for (const int g : graph->GetPreFxTargetGroupIds())
        {
            const int dest = findGroupInNode (g);
            const auto in_key = std::make_pair (gr.owner, graph->GetInputNode());
            if (dest < 0 || index.count (in_key) == 0)
                continue;
            addEdge (index[in_key], dest, false, u8"pre");
        }
    }

    //------------------------------------------------------------------------
    // ④ 广播发送 -> 接收（同标签；虚线）。
    //------------------------------------------------------------------------
    {
        std::map<juce::String, int> senders, receivers;
        for (const auto& gr : graphs)
            for (const auto& entry : gr.graph->GetNodes())
            {
                if (entry.second.broadcast_label.isEmpty())
                    continue;
                const int idx = index.at (std::make_pair (gr.owner, entry.first));
                if (entry.second.type == MixNodeType::kBroadcastSender)
                    senders[entry.second.broadcast_label] = idx;
                else if (entry.second.type == MixNodeType::kBroadcastReceiver)
                    receivers[entry.second.broadcast_label] = idx;
            }
        for (const auto& kv : senders)
            if (receivers.count (kv.first) != 0)
                addEdge (kv.second, receivers[kv.first], true, kv.first);
    }

    //------------------------------------------------------------------------
    // ⑤ 分层（信号流最长路径；虚线广播边不参与分层）。
    //------------------------------------------------------------------------
    const int n = (int) nodes.size();
    std::vector<int> layer ((size_t) n, 0);
    for (int pass = 0; pass <= n + 1; ++pass)
    {
        bool changed = false;
        for (const auto& e : edges)
        {
            if (e.dashed)
                continue;
            if (layer[(size_t) e.to] < layer[(size_t) e.from] + 1)
            {
                layer[(size_t) e.to] = layer[(size_t) e.from] + 1;
                changed = true;
            }
        }
        if (! changed)
            break;
    }
    {
        int max_layer = 0;
        for (int i = 0; i < n; ++i)
            if (i != master_idx)
                max_layer = juce::jmax (max_layer, layer[(size_t) i]);
        layer[(size_t) master_idx] = juce::jmax (layer[(size_t) master_idx], max_layer + 1);
    }

    // 摆位：同列先按插入序堆叠，再做**两遍重心排序**（左→右、右→左）——
    // 第 105 轮（用户："尽可能减少混音台的线的相交"）。
    std::map<int, std::vector<int>> columns;
    for (int i = 0; i < n; ++i)
        columns[layer[(size_t) i]].push_back (i);

    std::map<int, std::vector<int>> pred, succ;
    for (const auto& e : edges)
    {
        if (e.dashed || e.from < 0 || e.to < 0)
            continue;
        succ[(size_t) e.from].push_back (e.to);
        pred[(size_t) e.to].push_back (e.from);
    }
    auto avg_pos = [&] (const std::vector<int>& neighbor_ids,
                        const std::map<int, std::vector<int>>& cols) -> double
    {
        if (neighbor_ids.empty())
            return -1.0;
        double sum = 0.0;
        int cnt = 0;
        for (const int nb : neighbor_ids)
        {
            const auto nl = layer[(size_t) nb];
            const auto it = cols.find (nl);
            if (it == cols.end())
                continue;
            for (size_t k = 0; k < it->second.size(); ++k)
                if (it->second[k] == nb)
                {
                    sum += (double) k;
                    ++cnt;
                    break;
                }
        }
        return cnt > 0 ? sum / (double) cnt : -1.0;
    };
    for (int pass = 0; pass < 2; ++pass)
    {
        const bool forward = pass == 0;
        for (auto& kv : columns)
        {
            const int col = kv.first;
            auto& ids = kv.second;
            if (ids.empty())
                continue;
            const int neighbor_col = forward ? col - 1 : col + 1;
            if (columns.find (neighbor_col) == columns.end())
                continue;
            std::vector<double> keys (ids.size(), 0.0);
            for (size_t k = 0; k < ids.size(); ++k)
            {
                const auto& neighbors = forward ? pred[(size_t) ids[k]] : succ[(size_t) ids[k]];
                keys[k] = avg_pos (neighbors, columns);
            }
            std::vector<int> order (ids.size());
            for (size_t k = 0; k < order.size(); ++k)
                order[k] = (int) k;
            std::stable_sort (order.begin(), order.end(),
                              [&keys] (int a, int b) { return keys[(size_t) a] < keys[(size_t) b]; });
            std::vector<int> sorted;
            sorted.reserve (ids.size());
            for (const int o : order)
                sorted.push_back (ids[(size_t) o]);
            ids = std::move (sorted);
        }
    }

    int content_w = kMargin * 2, content_h = kMargin * 2;
    for (auto& kv : columns)
    {
        int y = kMargin;
        const int x = kMargin + kv.first * (kNodeWidth + kColGap);
        for (const int i : kv.second)
        {
            nodes[(size_t) i].layer = kv.first;
            juce::Rectangle<float> bounds ((float) x, (float) y,
                                           (float) kNodeWidth, (float) kNodeHeight);
            // 第 151 轮：用户拖过的节点保留其画布位置，不被 2Hz 自动布局冲掉。
            const auto manual = _manual_positions.find (
                std::make_pair (nodes[(size_t) i].owner, nodes[(size_t) i].id));
            if (manual != _manual_positions.end())
                bounds.setPosition (manual->second);
            nodes[(size_t) i].bounds = bounds;
            y += kNodeHeight + kRowGap;
        }
        content_w = juce::jmax (content_w, x + kNodeWidth + kMargin);
        content_h = juce::jmax (content_h, y + kMargin);
    }

    for (const auto& e : edges)
        sig = sig * 31u + (juce::uint32) (e.from * 100003 + e.to + (e.dashed ? 7 : 0));
    if (sig == _topology_signature && ! _nodes.empty())
    {
        _index = std::move (index);
        return;
    }
    _topology_signature = sig;
    _nodes = std::move (nodes);
    _edges = std::move (edges);
    _index = std::move (index);
    _hover_node = -1;

    // 第 145 轮：拓扑画布在内部 Viewport 里 —— 尺寸给画布，不再撑大本组件
    // （否则顶部工具条会跟着滚走）。
    if (_canvas != nullptr)
    {
        _canvas->setSize (content_w, content_h);
        _canvas->repaint();
    }
    repaint();
}

//==============================================================================
// 第 152 轮（用户："路由预览完全按照我在一个轨道上打开 R 的编辑方式，
// 只是包含所有节点而已"）：
//
// 合并图不是"另画一张图"，而是把所有源图的节点/连线**平铺进一张
// NodeGraphModel**，原样交给 NodeGraphEditorComponent（R 本体）。因此节点卡片、
// 引脚、旋钮、贝塞尔连线、缩放平移、框选、右键菜单与单轨 R **逐像素同源**。
//
// 节点 ID 由 ProjectModel 全局分配（跨图唯一），所以一张合并图里不会撞 ID；
// 编辑后靠 _merged_node_owner 把每个节点写回它原本的图。
//==============================================================================
namespace
{
// 全字段复制：AddNodeWithId 只建骨架，插件状态/参数/包络/广播标签都要跟上。
void CopyMixNodeFields (const MixNode& src, NodeGraphModel& dst_graph, MixNodeID dst_id)
{
    dst_graph.SetNodePosition (dst_id, src.pos_x, src.pos_y);
    dst_graph.SetNodeTitle (dst_id, src.title);
    if (src.colour_argb != 0)
        dst_graph.SetNodeColour (dst_id, src.colour_argb);
    if (src.plugin.identifier.isNotEmpty())
    {
        dst_graph.SetNodePlugin (dst_id, src.plugin);
        dst_graph.SetNodePluginState (dst_id, src.plugin.state);
        dst_graph.SetNodePluginValid (dst_id, src.plugin.valid);
    }
    dst_graph.SetNodeBroadcastLabel (dst_id, src.broadcast_label);
    dst_graph.SetNodePreFader (dst_id, src.pre_fader);
    dst_graph.SetNodeInputCount (dst_id, src.num_input_pins);
    dst_graph.SetNodeOutputCount (dst_id, src.num_output_pins);
    // 引脚数会重建 pins，所以必须在最后恢复源图里被改过类型/通道的引脚。
    //
    // ★ 第 155 轮（用户："总览没有被连线"）：**引脚 ID 必须改写成新节点 ID**。
    //   MixPin.id 是 {node_id, pin_index}，合并图给每个节点重新分配了 ID，
    //   直接拷 src.pins 会把引脚仍指向**源图**的节点号。后果：
    //   `NodeGraphEditorComponent::ComputePinLayouts()` 按 `pin.id` 建 `_pin_layouts`，
    //   `GetPinWorldPosition(connection.source)` 按连线里的 ID（合并图 ID）去查 ——
    //   一个都查不到 → 返回 {0,0} → 每条线都是零长度曲线，**画不出来**；
    //   同时 HitTestPin 会拿错节点。模型层连线其实一直在（GetNumConnections 正常），
    //   所以第 152 轮的探针只断言节点、没断言连线，一直是假绿。
    //   迁移/粘贴那两处（ProjectModel.cpp / NodeGraphSelection.cpp）本来就会改写 ID，
    //   只有这里漏了。
    {
        std::vector<MixPin> pins = src.pins;
        for (auto& pin : pins)
        {
            pin.id = MixPinID { dst_id, pin.id.pin_index };
            pin.node_id = dst_id;
        }
        dst_graph.SetNodePins (dst_id, pins);
    }
    for (int i = 0; i < (int) src.param_values.size(); ++i)
        dst_graph.SetNodeParamValue (dst_id, i, src.param_values[(size_t) i]);
    for (const auto& p : src.env_points)
        dst_graph.AddNodeEnvPoint (dst_id, p.beat, p.value);
    dst_graph.SetNodeEnvCurveMode (dst_id, src.env_curve_mode);
}
} // namespace

void MixerOverviewComponent::RebuildMergedGraph()
{
    // ★ 必须原地复用同一个 NodeGraphModel 对象：编辑器持有它的引用，
    //   make_unique 换掉对象会让编辑器里的节点组件拿到悬空引用（切视图时静默崩）。
    if (_merged_graph == nullptr)
        _merged_graph = std::make_unique<NodeGraphModel>();
    else
    {
        for (const auto& c : _merged_graph->GetConnections())
            _merged_graph->RemoveConnection (c.source, c.dest);
        std::vector<MixNodeID> ids;
        for (const auto& entry : _merged_graph->GetNodes())
            ids.push_back (entry.first);
        for (const auto id : ids)
            _merged_graph->RemoveNode (id);
    }
    _merged_map.clear();
    _source_to_merged.clear();

    // 每条图的原始坐标各自从 0 起 —— 直接平铺会让不同轨的节点叠在一起。
    // 按 owner 顺序整体右移一格（R 编辑器里用户仍可自由拖动）。
    int graph_column = 0;
    auto addGraph = [this, &graph_column] (int owner, const NodeGraphModel* graph)
    {
        if (graph == nullptr)
            return;
        // 完全按"每张图一列、列内纵向排"摆放：源坐标在原图里是横向链，
        // 多图直接平铺会互相穿插。这里重排只为总览可读，用户拖过仍写回源图坐标。
        const int col_x = 60 + graph_column++ * 240;
        int row = 0;
        for (const auto& entry : graph->GetNodes())
        {
            // ★ 跨图 node_id 可能撞号（组图/探针手建图从 1 起）——合并图一律自己分配 ID。
            const auto id = _merged_graph->AddNode (entry.second.type, entry.second.title);
            CopyMixNodeFields (entry.second, *_merged_graph, id);
            _merged_graph->SetNodePosition (id, col_x, 30 + row++ * 380);
            _merged_map[id] = { owner, entry.first };
            _source_to_merged[std::make_pair (owner, entry.first)] = id;
        }
    };

    // 第 154 轮：Master（组 0）现在也有自己的图（group in -> group out -> 设备），
    // 总览里必须能看到它的节点，否则"在 Master 上挂的插件"在总览里凭空消失。
    _model.EnsureMasterGroup();
    addGraph (0, _model.GetTrackGraph (0));
    for (const int g : _model.GetGroupIds())
        addGraph (g, _model.GetTrackGraph (g));

    const auto tracks = _model.GetTracksTree();
    for (const auto& track : tracks)
    {
        const auto type = (TrackType) (int) track.getProperty (kPropTrackType);
        if (type == TrackType::kPattern || type == TrackType::kAutomation)
            continue;
        const int tid = (int) track.getProperty (kPropTrackId, 0);
        addGraph (tid, _model.GetTrackGraph (tid));
        for (const auto& clip : track.getChildWithName (juce::Identifier ("Clips")))
            for (const auto& pt : clip.getChildWithName ("PatternData").getChildWithName ("Tracks"))
                addGraph ((int) pt.getProperty (kPropTrackId, 0),
                          _model.GetTrackGraph ((int) pt.getProperty (kPropTrackId, 0)));
    }

    // 连线：引脚 ID 必须按 (owner, node) 重映射到合并图的新 ID。
    auto remapPin = [this] (int owner, const MixPinID& pin, MixPinID& out) -> bool
    {
        const auto it = _source_to_merged.find (std::make_pair (owner, pin.node_id));
        if (it == _source_to_merged.end())
            return false;
        out = { it->second, pin.pin_index };
        return true;
    };
    auto collectConnections = [this, &remapPin] (int owner, const NodeGraphModel* graph)
    {
        if (graph == nullptr)
            return;
        for (const auto& conn : graph->GetConnections())
        {
            MixPinID src, dst;
            if (remapPin (owner, conn.source, src) && remapPin (owner, conn.dest, dst))
                _merged_graph->AddConnection (src, dst);
        }
    };
    collectConnections (0, _model.GetTrackGraph (0));
    for (const int g : _model.GetGroupIds())
        collectConnections (g, _model.GetTrackGraph (g));
    for (const auto& track : tracks)
    {
        const int tid = (int) track.getProperty (kPropTrackId, 0);
        collectConnections (tid, _model.GetTrackGraph (tid));
        for (const auto& clip : track.getChildWithName (juce::Identifier ("Clips")))
            for (const auto& pt : clip.getChildWithName ("PatternData").getChildWithName ("Tracks"))
            {
                const int pid = (int) pt.getProperty (kPropTrackId, 0);
                collectConnections (pid, _model.GetTrackGraph (pid));
            }
    }

    juce::uint32 sig = (juce::uint32) _merged_graph->GetNumNodes();
    for (const auto& kv : _merged_map)
    {
        sig = sig * 31u + (juce::uint32) kv.first
              + (juce::uint32) kv.second.owner * 7u
              + (juce::uint32) kv.second.source_id;
    }
    sig = sig * 31u + (juce::uint32) _merged_graph->GetNumConnections();
    _merged_signature = sig;
}

void MixerOverviewComponent::CommitMergedGraph()
{
    if (_merged_graph == nullptr)
        return;

    // 合并图里每个节点都带 (owner, source_id) —— 逐条写回，绝不使用合并 ID。
    for (const auto& kv : _merged_map)
    {
        const auto& key = kv.second;
        auto& src = _model.GetOrCreateTrackGraph (key.owner);
        const auto* mn = _merged_graph->GetNode (kv.first);
        if (mn == nullptr)
            continue;
        // 源节点被合并图里删掉的情况（R 里按 Delete）：反向找缺失。
        if (src.GetNode (key.source_id) == nullptr)
            src.AddNodeWithId (key.source_id, mn->type, mn->title);
        CopyMixNodeFields (*mn, src, key.source_id);
    }
    // 删节点：源图里有、但合并图映射里已经没有的（只处理本总览涉及的 owner）。
    std::set<int> owners;
    for (const auto& kv : _merged_map)
        owners.insert (kv.second.owner);
    for (const int owner : owners)
    {
        auto& src = _model.GetOrCreateTrackGraph (owner);
        std::vector<MixNodeID> gone;
        for (const auto& entry : src.GetNodes())
        {
            bool found = false;
            for (const auto& kv : _merged_map)
                if (kv.second.owner == owner && kv.second.source_id == entry.first)
                { found = true; break; }
            if (! found)
                gone.push_back (entry.first);
        }
        for (const auto id : gone)
            src.RemoveNode (id);
    }

    // 连线：按 (owner, source_id) 映射回各源图。
    for (const int owner : owners)
    {
        auto& src = _model.GetOrCreateTrackGraph (owner);
        auto mapPin = [this, owner] (const MixPinID& pin, MixPinID& out) -> bool
        {
            const auto it = _merged_map.find (pin.node_id);
            if (it == _merged_map.end() || it->second.owner != owner)
                return false;
            out = { it->second.source_id, pin.pin_index };
            return true;
        };
        std::vector<MixConnection> remove_conns;
        for (const auto& c : src.GetConnections())
        {
            MixPinID s, d;
            if (! (mapPin (c.source, s) && mapPin (c.dest, d))
                || ! _merged_graph->HasConnection ({ _source_to_merged[std::make_pair (owner, s.node_id)], s.pin_index },
                                                  { _source_to_merged[std::make_pair (owner, d.node_id)], d.pin_index }))
                remove_conns.push_back (c);
        }
        for (const auto& c : remove_conns)
            src.RemoveConnection (c.source, c.dest);

        for (const auto& c : _merged_graph->GetConnections())
        {
            MixPinID s, d;
            if (! mapPin (c.source, s) || ! mapPin (c.dest, d))
                continue;
            if (! src.HasConnection (s, d))
                src.AddConnection (s, d);
        }

        if (_on_graph_edited != nullptr)
            _on_graph_edited (owner);
    }
}

juce::String MixerOverviewComponent::DebugMergedLayout() const
{
    juce::String out;
    if (_merged_graph == nullptr)
        return "none";
    for (const auto& entry : _merged_graph->GetNodes())
        out += juce::String (entry.second.pos_x) + ":" + juce::String (entry.second.pos_y) + " ";
    return out;
}

juce::String MixerOverviewComponent::DebugRouteEditorInfo() const
{
    return juce::String ("editor=") + (_route_editor != nullptr ? "R" : "none")
           + " nodes=" + juce::String (_merged_graph == nullptr ? 0 : _merged_graph->GetNumNodes())
           + " conns=" + juce::String (_merged_graph == nullptr ? 0 : _merged_graph->GetNumConnections())
           + " owners=" + juce::String ((int) _merged_map.size());
}

int MixerOverviewComponent::DebugMergedResolvedWires() const
{
    if (_route_editor == nullptr)
        return -1;
    return _route_editor->CountResolvedConnectionsForTest();
}

bool MixerOverviewComponent::DebugRouteEditorHitNode (int owner, MixNodeID node_id) const
{
    const auto key = std::make_pair (owner, node_id);
    const auto it = _source_to_merged.find (key);
    return it != _source_to_merged.end()
        && _merged_graph != nullptr && _merged_graph->GetNode (it->second) != nullptr;
}

void MixerOverviewComponent::DebugRouteEditorSetParam (int owner, MixNodeID source_id,
                                                       int index, double value)
{
    const auto it = _source_to_merged.find (std::make_pair (owner, source_id));
    if (it != _source_to_merged.end() && _route_editor != nullptr)
        _route_editor->ApplyNodeParamValue (it->second, index, value);
}

juce::Component* MixerOverviewComponent::DebugRouteEditorComponent() const noexcept
{
    return _route_editor.get();
}

void MixerOverviewComponent::DebugRefreshRouteEditor()
{
    if (_route_editor != nullptr)
        _route_editor->RefreshNodeLayoutForTest();
}

juce::String MixerOverviewComponent::DebugRouteNodeBounds() const
{
    juce::String out;
    if (_route_editor == nullptr)
        return "none";
    for (int i = 0; i < _route_editor->getNumChildComponents(); ++i)
    {
        const auto* c = _route_editor->getChildComponent(i);
        if (c == nullptr || c->getWidth() < 100 || c->getHeight() < 50)
            continue;
        out += juce::String(c->getX()) + "," + juce::String(c->getY()) + " ";
    }
    return out;
}

double MixerOverviewComponent::DebugMergedParam (MixNodeID node_id, int index) const
{
    return _merged_graph == nullptr ? 0.0 : _merged_graph->GetNodeParamValue (node_id, index);
}

//==============================================================================
juce::Colour MixerOverviewComponent::OwnerColour (int owner) const
{
    juce::uint32 argb = 0;
    if (_model.IsGroup (owner))
    {
        argb = (juce::uint32) _model.GetGroupColour (owner);
    }
    else if (owner > 0)
    {
        const auto track = _model.GetTrack (owner);
        if (track.isValid())
            argb = (juce::uint32) (int) track.getProperty (kPropTrackColour, 0);
    }

    if (argb == 0)
        return juce::Colour (0xff8090a0);   // theme-ok: 节点类型识别色

    return juce::Colour (argb | 0xff000000u);   // 丢掉源色 alpha，连线自身决定透明度
}

juce::String MixerOverviewComponent::NodeLabel (const Node& n) const
{
    if (n.master)
        return juce::String (u8"MasterBus");
    return n.title;
}

juce::Colour MixerOverviewComponent::TypeColour (MixNodeType type) const
{
    // theme-ok-begin: 节点类型识别色（只作为"卡片底色的染色源"）
    switch (type)
    {
        case MixNodeType::kAudioIn:
        case MixNodeType::kMidiIn:            return juce::Colour (0xff3d6a8f);
        case MixNodeType::kTrackAudioOut:     return juce::Colour (0xff35543a);
        case MixNodeType::kGroupAudioIn:      return juce::Colour (0xff6a5a2d);
        case MixNodeType::kGroupAudioOut:     return juce::Colour (0xff7a6634);
        case MixNodeType::kPluginFX:          return juce::Colour (0xff4a3d6a);
        case MixNodeType::kPluginInstrument:  return juce::Colour (0xff34543d);
        case MixNodeType::kBroadcastSender:   return juce::Colour (0xff6a3545);
        case MixNodeType::kBroadcastReceiver: return juce::Colour (0xff54303a);
        default:                              return juce::Colour (0xff39424e);   // theme-ok-end
    }
}

//==============================================================================
// 第 111 轮：MasterBus 钉在可视区右边缘（现在可视区是内部拓扑视口）。
//==============================================================================
juce::Rectangle<float> MixerOverviewComponent::EffectiveBounds (int node_index) const
{
    if (node_index < 0 || node_index >= (int) _nodes.size())
        return {};

    const auto original = _nodes[(size_t) node_index].bounds;
    if (! _nodes[(size_t) node_index].master)
        return original;

    const int visible_right = _topology_viewport.getViewPositionX() + _topology_viewport.getViewWidth();
    if (_topology_viewport.getViewWidth() <= 0)
        return original;   // 还没布局（离屏/初次）→ 用原坐标

    const float x = (float) juce::jmax (kMargin, visible_right - kNodeWidth - kMargin);
    return juce::Rectangle<float> (x, original.getY(),
                                   (float) kNodeWidth, (float) kNodeHeight);
}

void MixerOverviewComponent::paintTopology (juce::Graphics& g)
{
    // 连线（贝塞尔；广播虚线；pre 抽头带标注）。
    for (const auto& e : _edges)
    {
        if (e.from < 0 || e.from >= (int) _nodes.size()
            || e.to < 0 || e.to >= (int) _nodes.size())
            continue;
        const auto a = EffectiveBounds (e.from);
        const auto b = EffectiveBounds (e.to);
        const juce::Point<float> p1 (a.getRight(), a.getCentreY());
        const juce::Point<float> p2 (b.getX(), b.getCentreY());
        const float dx = juce::jmax (30.0f, (p2.x - p1.x) * 0.5f);

        juce::Path path;
        path.startNewSubPath (p1);
        path.cubicTo (p1.x + dx, p1.y, p2.x - dx, p2.y, p2.x, p2.y);

        const bool hot = _hover_node == e.from || _hover_node == e.to;
        const juce::Colour base = _nodes[(size_t) e.from].tint;
        if (e.dashed)
        {
            g.setColour (hot ? base.brighter (0.55f) : base.withAlpha (0.62f).darker (0.15f));
            const auto c1 = juce::Point<float> (p1.x + dx, p1.y);
            const auto c2 = juce::Point<float> (p2.x - dx, p2.y);
            const int steps = juce::jlimit (16, 128, (int) juce::jmax (p2.x - p1.x, 30.0f));
            bool on = true;
            juce::Line<float> seg;
            for (int i = 0; i <= steps; ++i)
            {
                const float t = (float) i / (float) steps;
                const float mt = 1.0f - t;
                const auto pt = mt*mt*mt * p1 + 3.0f*mt*mt*t * c1
                                + 3.0f*mt*t*t * c2 + t*t*t * p2;
                if (i == 0)
                {
                    seg = { pt, pt };
                    continue;
                }
                seg = { seg.getEnd(), pt };
                if (on)
                    g.drawLine (seg, 1.2f);
                if (i % 4 == 0)
                    on = ! on;
            }
        }
        else
        {
            g.setColour (hot ? base.brighter (0.45f) : base.withAlpha (0.85f));
            g.strokePath (path, juce::PathStrokeType (hot ? 2.2f : 1.5f));
        }
        if (e.label.isNotEmpty())
        {
            g.setColour (base.brighter (0.7f));
            g.setFont (juce::Font (august::ui::UiFontOptions (9.0f)));
            g.drawText (e.label, juce::Rectangle<float> ((p1.x + p2.x) * 0.5f - 20.0f,
                                                         (p1.y + p2.y) * 0.5f - 8.0f, 40.0f, 14.0f),
                        juce::Justification::centred);
        }
    }

    // 节点框。
    for (size_t i = 0; i < _nodes.size(); ++i)
    {
        const auto& nd = _nodes[i];
        const auto bounds = EffectiveBounds ((int) i);
        // 第 144 轮：卡片底色 = 主题控件底 + 类型色染色；文字按实际底色取色。
        const auto card = august::ui::Theme::Current().control_bg.interpolatedWith (
            TypeColour (nd.type), august::ui::Theme::IsLight() ? 0.30f : 0.60f);
        g.setColour (card);
        g.fillRoundedRectangle (bounds, august::ui::kCornerPanel);
        {
            juce::Graphics::ScopedSaveState state (g);
            juce::Path clip;
            clip.addRoundedRectangle (bounds, august::ui::kCornerPanel);
            g.reduceClipRegion (clip);
            g.setColour (nd.tint);
            g.fillRect (bounds.withWidth (5.0f));
        }
        g.setColour ((int) i == _hover_node ? august::ui::Theme::Current().accent
                                            : august::ui::Theme::Current().canvas_bg);
        g.drawRoundedRectangle (bounds, august::ui::kCornerPanel, (int) i == _hover_node ? 2.0f : 1.0f);

        g.setColour (august::ui::Theme::ReadableTextOn (card));
        g.setFont (juce::Font (august::ui::UiFontOptions (11.0f)));
        g.drawText (NodeLabel (nd), bounds.reduced (4.0f, 2.0f).withHeight (bounds.getHeight() * 0.55f),
                    juce::Justification::centredLeft, true);
        g.setColour (august::ui::Theme::ReadableTextOn (card).withAlpha (0.85f));
        g.setFont (juce::Font (august::ui::UiFontOptions (9.0f)));
        auto bottom_band = juce::Rectangle<float> (bounds)
                               .removeFromBottom (bounds.getHeight() * 0.38f)
                               .reduced (4.0f, 1.0f);
        g.drawText (nd.master ? juce::String (u8"总线终点")
                              : nd.owner_name,
                    bottom_band, juce::Justification::centredLeft, true);

        // 第 151 轮：选中高亮 + 左右引脚圆点（连线热区的视觉提示）。
        if (! nd.master && nd.owner > 0)
        {
            if ((int) i == _selected_node)
            {
                g.setColour (august::ui::Theme::Current().accent);
                g.drawRoundedRectangle (bounds.expanded (2.0f), august::ui::kCornerPanel, 2.0f);
            }
            const auto* graph = _model.GetTrackGraph (nd.owner);
            const auto* node = graph == nullptr ? nullptr : graph->GetNode (nd.id);
            if (node != nullptr)
            {
                g.setColour (august::ui::Theme::Current().accent);
                for (const auto& pin : node->pins)
                {
                    const float x = pin.kind == PinKind::kInput
                                        ? bounds.getX() + 4.0f : bounds.getRight() - 4.0f;
                    const float y = bounds.getCentreY();
                    g.fillEllipse (x - 3.0f, y - 3.0f, 6.0f, 6.0f);
                }
            }
        }
    }

    // 拖线中的临时连线。
    if (_dragging_pin)
    {
        int src_node = -1;
        for (size_t i = 0; i < _nodes.size(); ++i)
            if (_nodes[i].id == _pin_from.node_id)
            {
                src_node = (int) i;
                break;
            }
        if (src_node >= 0)
        {
            const auto from = EffectiveBounds (src_node).getRight() - 4.0f;
            const auto y = EffectiveBounds (src_node).getCentreY();
            g.setColour (august::ui::Theme::Current().accent);
            g.drawLine (from, y, _pin_cursor.x, _pin_cursor.y, 1.5f);
        }
    }
}

//==============================================================================
void MixerOverviewComponent::mouseMoveTopology (const juce::MouseEvent& event)
{
    const auto pos = (event.eventComponent == _canvas.get())
                         ? event.position
                         : ComponentToCanvas (event.position);

    int hit = -1;
    for (size_t i = 0; i < _nodes.size(); ++i)
        if (EffectiveBounds ((int) i).contains (pos))
        {
            hit = (int) i;
            break;
        }
    if (hit != _hover_node)
    {
        _hover_node = hit;
        if (_canvas != nullptr)
            _canvas->repaint();
    }
    setMouseCursor (hit >= 0 ? juce::MouseCursor::PointingHandCursor
                             : juce::MouseCursor::NormalCursor);
    if (_canvas != nullptr)
        _canvas->setMouseCursor (hit >= 0 ? juce::MouseCursor::PointingHandCursor
                                          : juce::MouseCursor::NormalCursor);

    juce::String tip;
    if (hit >= 0)
    {
        const auto& nd = _nodes[(size_t) hit];
        tip = nd.master
                  ? juce::String (u8"MasterBus —— 全部信号的终点")
                  : nd.owner_name + "  |  " + NodeLabel (nd)
                        + juce::String (u8"（拖动移动 · 左右圆点拖连线 · 右键开插件 · Delete 删除）");
    }
    setTooltip (tip);
    if (_canvas != nullptr)
        _canvas->setTooltip (tip);
}

void MixerOverviewComponent::mouseDownTopology (const juce::MouseEvent& event)
{
    const auto pos = (event.eventComponent == _canvas.get())
                         ? event.position
                         : ComponentToCanvas (event.position);

    // mouseDown 不一定有 mouseMove 的 hover 结果（离屏探针、快速点击），这里自己命中。
    int hit = _hover_node;
    if (hit < 0 || ! EffectiveBounds (hit).contains (pos))
    {
        hit = -1;
        for (size_t i = 0; i < _nodes.size(); ++i)
            if (EffectiveBounds ((int) i).contains (pos))
            {
                hit = (int) i;
                break;
            }
    }
    if (hit < 0 || hit >= (int) _nodes.size())
    {
        // 第 151 轮：右键空白 = 新建节点（落到当前选中节点所属的图；
        // 没有选中时落到第一条非主输出轨）。
        _selected_node = -1;
        if (event.mods.isRightButtonDown() || event.mods.isPopupMenu())
            ShowTopologyBlankMenu (pos);
        if (_canvas != nullptr)
            _canvas->repaint();
        return;
    }

    const auto& nd = _nodes[(size_t) hit];
    if (nd.master || nd.owner <= 0)
        return;

    // 第 107 轮兼容：右键节点 = 直接开这个节点的插件编辑器（没有插件时退回节点图）。
    if (event.mods.isRightButtonDown() || event.mods.isPopupMenu())
    {
        if (_on_open_plugin != nullptr)
            _on_open_plugin (nd.owner, nd.id);
        else if (_on_open_graph != nullptr)
            _on_open_graph (nd.owner);
        return;
    }

    // 第 151 轮：左键引脚 = 开始连线；左键节点体 = 选中并准备拖动。
    int pin_node = -1;
    bool pin_is_output = false;
    MixPinID pin {};
    if (HitTestPin (pos, pin_node, pin_is_output, pin))
    {
        _dragging_pin = true;
        _pin_from = pin;
        _pin_cursor = pos;
        if (_canvas != nullptr)
            _canvas->repaint();
        return;
    }

    _selected_node = hit;
    _drag_node = hit;
    _drag_offset = pos - nd.bounds.getPosition();
    if (_canvas != nullptr)
        _canvas->repaint();
}

void MixerOverviewComponent::mouseDragTopology (const juce::MouseEvent& event)
{
    const auto pos = (event.eventComponent == _canvas.get())
                         ? event.position
                         : ComponentToCanvas (event.position);

    if (_dragging_pin)
    {
        _pin_cursor = pos;
        if (_canvas != nullptr)
            _canvas->repaint();
        return;
    }
    if (_drag_node < 0 || _drag_node >= (int) _nodes.size())
        return;

    _manual_positions[std::make_pair (_nodes[(size_t) _drag_node].owner,
                                      _nodes[(size_t) _drag_node].id)] = pos - _drag_offset;
    if (_canvas != nullptr)
        _canvas->repaint();
}

void MixerOverviewComponent::mouseUpTopology (const juce::MouseEvent& event)
{
    const auto pos = (event.eventComponent == _canvas.get())
                         ? event.position
                         : ComponentToCanvas (event.position);

    if (_dragging_pin)
    {
        _dragging_pin = false;
        int target = -1;
        bool target_is_output = false;
        MixPinID dest_pin {};
        // 源在 mouseDown 时已是输出脚；这里要求目标是输入脚。
        if (HitTestPin (pos, target, target_is_output, dest_pin)
            && target >= 0 && ! target_is_output)
        {
            // 找到 _pin_from 所属节点，要求与目标同图（跨图连线属于 send/路由，不在这里做）。
            int src_index = -1;
            for (size_t i = 0; i < _nodes.size(); ++i)
                if (_nodes[i].id == _pin_from.node_id && _nodes[i].owner == _nodes[(size_t) target].owner)
                {
                    src_index = (int) i;
                    break;
                }
            if (src_index >= 0 && ! target_is_output)
            {
                auto& graph = _model.GetOrCreateTrackGraph (_nodes[(size_t) target].owner);
                const auto error = graph.AddConnection (_pin_from, dest_pin);
                if (! error.IsError())
                {
                    _model.MarkDirtyAfterExternalEdit();
                    NotifyGraphEdited (_nodes[(size_t) target].owner);
                    _topology_signature = 0;   // 强制重算边
                    rebuild();
                }
            }
        }
        if (_canvas != nullptr)
            _canvas->repaint();
        return;
    }

    if (_drag_node >= 0)
    {
        const auto& dragged = _nodes[(size_t) _drag_node];
        CommitNodePosition (_drag_node, pos - _drag_offset);
        NotifyGraphEdited (dragged.owner);
        _drag_node = -1;
        _topology_signature = 0;
        rebuild();
    }
}

void MixerOverviewComponent::CommitNodePosition (int node_index, juce::Point<float> canvas_pos)
{
    if (node_index < 0 || node_index >= (int) _nodes.size())
        return;
    const auto& nd = _nodes[(size_t) node_index];
    if (nd.master || nd.owner <= 0)
        return;
    auto& graph = _model.GetOrCreateTrackGraph (nd.owner);
    graph.SetNodePosition (nd.id, juce::jmax (0, (int) canvas_pos.x),
                                  juce::jmax (0, (int) canvas_pos.y));
    _manual_positions[std::make_pair (nd.owner, nd.id)] = canvas_pos;
    _model.MarkDirtyAfterExternalEdit();
}

void MixerOverviewComponent::NotifyGraphEdited (int owner)
{
    if (_on_graph_edited != nullptr && owner > 0)
        _on_graph_edited (owner);
}

//==============================================================================
// 第 151 轮：拓扑视图的编辑交互
//==============================================================================
NodeGraphModel& MixerOverviewComponent::GetModelGraph (int owner)
{
    return _model.GetOrCreateTrackGraph (owner);
}

void MixerOverviewComponent::ApplyTopologyParam (int owner, MixNodeID node_id, int idx,
                                                 const NodeParamDef& def, double value)
{
    const double clamped = juce::jlimit (def.min_value, def.max_value, value);
    auto& graph = _model.GetOrCreateTrackGraph (owner);
    graph.SetNodeParamValue (node_id, idx, clamped);
    _model.MarkDirtyAfterExternalEdit();
    NotifyGraphEdited (owner);
    repaint();
}

bool MixerOverviewComponent::HitTestPin (juce::Point<float> pos, int& node_index,
                                         bool& is_output, MixPinID& pin) const
{
    // 命中区域：节点框左右边缘各 14px 的竖条。真实引脚序号从模型里按 Kind 取，
    // 不硬编码 pin_index（插件的侧链脚/多脚节点会让固定下标连错脚）。
    for (size_t i = 0; i < _nodes.size(); ++i)
    {
        const auto& nd = _nodes[(size_t) i];
        if (nd.master || nd.owner <= 0)
            continue;
        const auto b = EffectiveBounds ((int) i);
        const bool left = pos.x >= b.getX() - 4.0f && pos.x <= b.getX() + 14.0f;
        const bool right = pos.x >= b.getRight() - 14.0f && pos.x <= b.getRight() + 4.0f;
        if ((! left && ! right) || pos.y < b.getY() || pos.y > b.getBottom())
            continue;

        const auto* graph = _model.GetTrackGraph (nd.owner);
        if (graph == nullptr)
            continue;
        const auto* node = graph->GetNode (nd.id);
        if (node == nullptr)
            continue;
        const auto want = left ? PinKind::kInput : PinKind::kOutput;
        for (const auto& p : node->pins)
        {
            if (p.kind == want)
            {
                node_index = (int) i;
                is_output = right;
                pin = p.id;
                return true;
            }
        }
    }
    return false;
}

void MixerOverviewComponent::AddTopologyNode (int owner, MixNodeType type,
                                              juce::Point<float> canvas_pos)
{
    if (owner <= 0)
        return;
    auto& graph = _model.GetOrCreateTrackGraph (owner);
    const auto id = graph.AddNode (type);
    if (id == kInvalidNodeID)
        return;
    graph.SetNodePosition (id, juce::jmax (0, (int) canvas_pos.x),
                                juce::jmax (0, (int) canvas_pos.y));
    // 内置效果/乐器节点自动串进默认链（与独立节点图编辑器同一条 helper，
    // 避免总览里建出来的节点"看着有、实际没接进信号链"）。
    if (type != MixNodeType::kTrackAudioOut && type != MixNodeType::kGroupAudioOut
        && type != MixNodeType::kBroadcastSender && type != MixNodeType::kBroadcastReceiver
        && type != MixNodeType::kAudioIn && type != MixNodeType::kMidiIn)
        graph.InsertNodeIntoDefaultChain (id);

    _manual_positions[std::make_pair (owner, id)] = canvas_pos;
    _model.MarkDirtyAfterExternalEdit();
    NotifyGraphEdited (owner);
    _topology_signature = 0;
    rebuild();
}

void MixerOverviewComponent::DeleteTopologyNode (int node_index)
{
    if (node_index < 0 || node_index >= (int) _nodes.size())
        return;
    const auto& nd = _nodes[(size_t) node_index];
    if (nd.master || nd.owner <= 0)
        return;

    auto& graph = _model.GetOrCreateTrackGraph (nd.owner);
    // 与独立编辑器同规：默认推子 / 输入节点不可删（删了会让整轨静音）。
    if (graph.IsDefaultFader (nd.id) || nd.type == MixNodeType::kAudioIn
        || nd.type == MixNodeType::kMidiIn || nd.type == MixNodeType::kGroupAudioIn)
        return;
    if (! graph.RemoveNode (nd.id))
        return;

    _manual_positions.erase (std::make_pair (nd.owner, nd.id));
    _selected_node = -1;
    _model.MarkDirtyAfterExternalEdit();
    NotifyGraphEdited (nd.owner);
    _topology_signature = 0;
    rebuild();
}

void MixerOverviewComponent::ShowTopologyNodeMenu (int node_index, juce::Point<float> canvas_pos)
{
    if (node_index < 0 || node_index >= (int) _nodes.size())
        return;
    const auto& nd = _nodes[(size_t) node_index];
    if (nd.master || nd.owner <= 0)
        return;

    juce::PopupMenu menu;
    menu.addItem (1, juce::String (u8"打开这个节点的插件界面"));
    menu.addItem (2, juce::String (u8"打开所属轨道的节点图"));
    menu.addItem (4, juce::String (u8"调整参数…"));
    menu.addSeparator();
    menu.addItem (3, juce::String (u8"删除节点"));
    menu.showMenuAsync (juce::PopupMenu::Options(),
        [this, node_index, canvas_pos, owner = nd.owner, node_id = nd.id] (int r)
        {
            if (r == 1 && _on_open_plugin != nullptr)
                _on_open_plugin (owner, node_id);
            else if (r == 2 && _on_open_graph != nullptr)
                _on_open_graph (owner);
            else if (r == 3)
                DeleteTopologyNode (node_index);
            else if (r == 4)
                ShowTopologyParamMenu (owner, node_id);
        });
    ignoreUnused (canvas_pos);
}

void MixerOverviewComponent::ShowTopologyParamMenu (int owner, MixNodeID node_id)
{
    auto& graph = _model.GetOrCreateTrackGraph (owner);
    const auto* node = graph.GetNode (node_id);
    if (node == nullptr)
        return;

    const auto defs = GetNodeParamDefs (node->type);
    if (defs.empty())
    {
        // 插件节点：打开插件界面就是改参数（内置参数表为空）。
        if (_on_open_plugin != nullptr)
            _on_open_plugin (owner, node_id);
        return;
    }

    juce::PopupMenu menu;
    for (int i = 0; i < (int) defs.size(); ++i)
    {
        const auto& def = defs[(size_t) i];
        const double value = graph.GetNodeParamValue (node_id, i);
        const juce::String line = def.name + juce::String (u8" = ")
                                  + juce::String (value, 2) + def.unit;
        menu.addItem (100 + i, line);
    }
    menu.showMenuAsync (juce::PopupMenu::Options(),
        [this, owner, node_id, defs] (int r)
        {
            if (r < 100 || r >= 100 + (int) defs.size())
                return;
            const int idx = r - 100;
            const auto& def = defs[(size_t) idx];

            auto* window = new juce::AlertWindow (
                juce::String (u8"调整参数"), def.name,
                juce::MessageBoxIconType::NoIcon);
            window->addTextEditor (
                "value",
                juce::String (GetModelGraph (owner).GetNodeParamValue (node_id, idx), 4),
                def.name + def.unit);
            window->addButton (juce::String (u8"确定"), 1,
                               juce::KeyPress (juce::KeyPress::returnKey));
            window->addButton (juce::String (u8"取消"), 0,
                               juce::KeyPress (juce::KeyPress::escapeKey));

            juce::Component::SafePointer<MixerOverviewComponent> safe (this);
            window->enterModalState (
                true,
                juce::ModalCallbackFunction::create (
                    [safe, owner, node_id, idx, def, window] (int result)
                    {
                        if (result == 1)
                        {
                            const double value = window->getTextEditorContents ("value")
                                                     .getDoubleValue();
                            if (auto* self = safe.getComponent())
                                self->ApplyTopologyParam (owner, node_id, idx, def, value);
                        }
                    }),
                true);
        });
}

void MixerOverviewComponent::ShowTopologyBlankMenu (juce::Point<float> canvas_pos)
{
    // 目标图：优先选中的节点所属图，否则第一张有节点的非主输出图。
    int owner = 0;
    if (_selected_node >= 0 && _selected_node < (int) _nodes.size()
        && ! _nodes[(size_t) _selected_node].master)
        owner = _nodes[(size_t) _selected_node].owner;
    if (owner <= 0)
        for (const auto& nd : _nodes)
            if (! nd.master && nd.owner > 0)
            {
                owner = nd.owner;
                break;
            }
    if (owner <= 0)
        return;

    juce::PopupMenu menu;
    menu.addSectionHeader (juce::String (u8"在 ") + _nodes[0].owner_name
                           + juce::String (u8" 的图上新建节点"));
    menu.addItem (1, juce::String (u8"EQ 三段均衡"));
    menu.addItem (2, juce::String (u8"压缩器"));
    menu.addItem (3, juce::String (u8"混响"));
    menu.addItem (9, juce::String (u8"限幅器"));
    menu.addItem (4, juce::String (u8"音量 / 推子"));
    menu.addItem (5, juce::String (u8"声像"));
    menu.addItem (6, juce::String (u8"发送器（一路送多轨）"));
    menu.addItem (7, juce::String (u8"接收器"));
    menu.addSeparator();
    menu.addItem (8, juce::String (u8"音频输出（可再选目标组）"));

    menu.showMenuAsync (juce::PopupMenu::Options(),
        [this, owner, canvas_pos] (int r)
        {
            switch (r)
            {
                case 1: AddTopologyNode (owner, MixNodeType::kEq, canvas_pos); break;
                case 2: AddTopologyNode (owner, MixNodeType::kCompressor, canvas_pos); break;
                case 3: AddTopologyNode (owner, MixNodeType::kReverb, canvas_pos); break;
                case 4: AddTopologyNode (owner, MixNodeType::kFader, canvas_pos); break;
                case 5: AddTopologyNode (owner, MixNodeType::kPan, canvas_pos); break;
                case 6: AddTopologyNode (owner, MixNodeType::kBroadcastSender, canvas_pos); break;
                case 7: AddTopologyNode (owner, MixNodeType::kBroadcastReceiver, canvas_pos); break;
                case 8: AddTopologyNode (owner, MixNodeType::kTrackAudioOut, canvas_pos); break;
                case 9: AddTopologyNode (owner, MixNodeType::kLimiter, canvas_pos); break;
                default: break;
            }
        });
}

bool MixerOverviewComponent::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey)
    {
        if (_selected_node >= 0)
        {
            DeleteTopologyNode (_selected_node);
            return true;
        }
    }
    // Ctrl/右键菜单入口：选中节点后按 M 弹出节点菜单。
    if (key == juce::KeyPress ('m', juce::ModifierKeys::ctrlModifier, 0))
    {
        if (_selected_node >= 0)
        {
            ShowTopologyNodeMenu (_selected_node,
                                  _nodes[(size_t) _selected_node].bounds.getCentre());
            return true;
        }
    }
    return false;
}

// 第 145 轮：组件级 mouseMove/mouseDown 保留为拓扑入口 —— 第 107 轮探针直接用
// 组件坐标喂 mouseDown 验证"右键开插件"，这条路径不能断。
// 真实 UI 里通道条是子控件，点击不会冒泡到这里。
void MixerOverviewComponent::mouseMove (const juce::MouseEvent& event)
{
    mouseMoveTopology (event);
}

void MixerOverviewComponent::mouseDown (const juce::MouseEvent& event)
{
    mouseDownTopology (event);
}

void MixerOverviewComponent::mouseDrag (const juce::MouseEvent& event)
{
    mouseDragTopology (event);
}

void MixerOverviewComponent::mouseUp (const juce::MouseEvent& event)
{
    mouseUpTopology (event);
}

//==============================================================================
// 第 104 / 107 轮诊断
//==============================================================================
juce::String MixerOverviewComponent::DebugColourInfo() const
{
    std::set<juce::uint32> colours;
    int owner_edges = 0;
    for (const auto& e : _edges)
    {
        if (e.from < 0 || e.from >= (int) _nodes.size())
            continue;
        const auto& src = _nodes[(size_t) e.from];
        colours.insert ((juce::uint32) src.tint.getARGB());
        if (! src.master)
            ++owner_edges;
    }

    return "edges=" + juce::String ((int) _edges.size())
           + " colours=" + juce::String ((int) colours.size())
           + " owner_edges=" + juce::String (owner_edges)
           + " nodes=" + juce::String ((int) _nodes.size());
}

MixerOverviewComponent::DebugNodePoint MixerOverviewComponent::DebugFirstNodePointAndOwner() const
{
    DebugNodePoint p;
    for (size_t i = 0; i < _nodes.size(); ++i)
    {
        const auto& nd = _nodes[i];
        if (nd.master || nd.owner <= 0)
            continue;
        const auto centre = CanvasToComponent (nd.bounds.getCentre());
        p.valid = true;
        p.owner = nd.owner;
        p.x = centre.x;
        p.y = centre.y;
        p.detail = nd.owner_name + " / " + NodeLabel (nd)
                   + " @(" + juce::String (p.x) + "," + juce::String (p.y) + ")";
        break;
    }
    if (! p.valid)
        p.detail = "no non-master node";
    return p;
}

juce::String MixerOverviewComponent::DebugTopologyInfo() const
{
    int master_layer = -1, max_other_layer = -1;
    bool chain_track_to_group = false, chain_group_to_master = false, has_send = false;
    for (const auto& nd : _nodes)
        if (nd.master)
            master_layer = nd.layer;
        else
            max_other_layer = juce::jmax (max_other_layer, nd.layer);
    for (const auto& e : _edges)
    {
        if (e.from < 0 || e.to < 0 || e.from >= (int) _nodes.size() || e.to >= (int) _nodes.size())
            continue;
        const auto& from = _nodes[(size_t) e.from];
        const auto& to = _nodes[(size_t) e.to];
        if (from.type == MixNodeType::kTrackAudioOut
            && to.type == MixNodeType::kGroupAudioIn)
            chain_track_to_group = true;
        if (from.type == MixNodeType::kGroupAudioOut && to.master)
            chain_group_to_master = true;
        if (e.dashed)
            has_send = true;
    }
    return juce::String ("nodes=") + juce::String ((int) _nodes.size())
           + " edges=" + juce::String ((int) _edges.size())
           + " masterLayer=" + juce::String (master_layer)
           + " maxOtherLayer=" + juce::String (max_other_layer)
           + " trackToGroup=" + juce::String (chain_track_to_group ? 1 : 0)
           + " groupToMaster=" + juce::String (chain_group_to_master ? 1 : 0)
           + " send=" + juce::String (has_send ? 1 : 0);
}

juce::String MixerOverviewComponent::DebugTopologyDump() const
{
    juce::String out;
    for (std::size_t i = 0; i < _nodes.size(); ++i)
    {
        const auto& nd = _nodes[i];
        out += "N" + juce::String ((int) i) + ":" + juce::String (nd.owner) + "/"
               + juce::String ((int) nd.type) + "/" + NodeLabel (nd)
               + (nd.master ? "/master" : "") + " ";
    }
    out += "| ";
    for (const auto& e : _edges)
        out += "N" + juce::String (e.from) + ">N" + juce::String (e.to)
               + (e.dashed ? "(send)" : "") + " ";
    return out;
}

int MixerOverviewComponent::DebugExternalRouteCount() const
{
    return _route_editor != nullptr ? _route_editor->CountExternalRoutesForTest() : -1;
}

juce::String MixerOverviewComponent::DebugTopologyCounts() const
{
    return "nodes=" + juce::String ((int) _nodes.size())
           + " edges=" + juce::String ((int) _edges.size())
           + " selected=" + juce::String (_selected_node);
}

juce::String MixerOverviewComponent::DebugStripInfo() const
{
    juce::String info = "strips=" + juce::String ((int) _strips.size()) + " tracks=";
    for (size_t i = 0; i < _strips.size(); ++i)
    {
        if (i > 0)
            info << " | ";
        info << _strips[i]->DebugSummary();
    }
    return info;
}

} // namespace august
