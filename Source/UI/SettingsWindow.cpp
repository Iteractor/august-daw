#include "SettingsWindow.h"
#include "../AppSettings.h"
#include "ManualButton.h"
#include "Theme.h"
#include "AugustLookAndFeel.h"
#include "Audio/AudioEngine.h"
#include "AppSettings.h"
#include "AppLog.h"
// MIDI 映射行左侧的"最近更改"与自动化绑定共用同一份列表。
#include "UI/AutomationEditorWindow.h"
#include "Plugins/PluginLibrary.h"

namespace august {

//==============================================================================
// （用户："对于各种主题颜色要能正确适配"）：
// 这些原来是文件级 `const juce::Colour`（进程启动时定死），选亮色主题时
// 主界面就会"半黑半白"。改成函数：每次 paint 现取主题槽位。
//==============================================================================
namespace {
juce::Colour kBg()
{
    return august::ui::Theme::Current().window_bg;
}

juce::Colour kPanel()
{
    return august::ui::Theme::Current().panel_bg;
}

juce::Colour kText()
{
    return august::ui::Theme::Current().text;
}

juce::Colour kDim()
{
    return august::ui::Theme::Current().dim_text;
}

juce::Colour kAccent()
{
    return august::ui::Theme::Current().accent;
}
} // namespace



namespace {






// （用户 24："设置界面现在不能滚动"）：常规页从上往下排的完整高度。
// BasicPanel::resized() 是一串 removeFromTop 累加出来的，给 Viewport 一个明确的
// 内容高度，窗口矮了就能滚。
// ⑤：MCP 区块整体删除后内容缩到约 480px，这里同步调小（否则底部留一大片空白）。
constexpr int kBasicPanelContentHeight = 620;   // 加「外观」区

// 曲线名（索引 = MidiVelocityCurve）。
juce::String CurveName (int c)
{
    switch (c)
    {
        case 1: return juce::String (u8"软（提升弱奏）");
        case 2: return juce::String (u8"硬（压低弱奏）");
        case 3: return juce::String (u8"固定力度");
        case 0:
        default: return juce::String (u8"线性（原样）");
    }
}

// 映射目标的显示名。
// 目标串改成与**自动化**共用一套语法（`track:<id>:volume|pan`、
// `plugin:<轨>:<节点>:<参数>`），这里相应扩展；旧写法（track_volume:/track_pan:）
// 仍要认得，否则老设置文件里的行会显示成一串裸数字。
juce::String DescribeTarget (const juce::String& target)
{
    if (target == "master_volume")    return juce::String (u8"主输出音量");
    if (target == "metronome_volume") return juce::String (u8"节拍器音量");

    if (target.startsWith ("track_volume:"))
        return juce::String (u8"轨道 ") + target.fromFirstOccurrenceOf (":", false, false)
               + juce::String (u8" · 推子");
    if (target.startsWith ("track_pan:"))
        return juce::String (u8"轨道 ") + target.fromFirstOccurrenceOf (":", false, false)
               + juce::String (u8" · 声像");

    juce::StringArray tk;
    tk.addTokens (target, ":", "");
    if (tk.size() >= 3 && tk[0] == "track" && (tk[2] == "volume" || tk[2] == "pan"))
        return juce::String (u8"轨道 ") + tk[1]
               + (tk[2] == "volume" ? juce::String (u8" · 推子") : juce::String (u8" · 声像"));
    if (tk.size() >= 4 && tk[0] == "plugin")
        return juce::String (u8"节点 ") + tk[2] + juce::String (u8" · 参数 ") + tk[3];
    return target;
}

// 常见 CC 的名字（"检测最近改变"里显示成"CC 1 · 调制"比裸编号好认）。
juce::String CcName (int cc)
{
    switch (cc)
    {
        case 1:  return juce::String (u8"调制");
        case 2:  return juce::String (u8"呼吸");
        case 7:  return juce::String (u8"音量");
        case 10: return juce::String (u8"声像");
        case 11: return juce::String (u8"表情");
        case 64: return juce::String (u8"延音");
        case 65: return juce::String (u8"滑音");
        case 71: return juce::String (u8"共鸣");
        case 74: return juce::String (u8"亮度");
        case 91: return juce::String (u8"混响");
        case 93: return juce::String (u8"合唱");
        default: return {};
    }
}

juce::String DescribeControl (int channel, int cc)
{
    if (cc <= 0)
        return juce::String (u8"（未选择 · 点这里挑控制器）");
    juce::String s = juce::String ("CC ") + juce::String (cc);
    const auto name = CcName (cc);
    if (name.isNotEmpty())
        s += " · " + name;
    if (channel > 0)
        s += juce::String (u8"  (通道 ") + juce::String (channel) + ")";
    return s;
}

} // namespace

//==============================================================================
// （用户："在设置里加入一些控制字体大小、分辨率、轨道高度等的界面参数"）：
// 独立一页，改动即时写入 AppSettings（下次启动沿用；行高/字号即时生效）。
//==============================================================================
class InterfacePanel final : public juce::Component
{
public:
    InterfacePanel()
    {
        const auto setup_label = [] (juce::Label& l, const juce::String& t)
        {
            l.setText (t, juce::dontSendNotification);
            l.setJustificationType (juce::Justification::centredLeft);
        };
        setup_label (_font_label,   juce::String (u8"字体缩放"));
        setup_label (_height_label, juce::String (u8"轨道高度"));
        setup_label (_size_label,   juce::String (u8"窗口分辨率"));
        setup_label (_bits_label,   juce::String (u8"WAV 位深"));
        setup_label (_quality_label, juce::String (u8"OGG 质量"));

        _font_slider.setRange (0.75, 1.50, 0.05);
        _font_slider.setValue (august::GetUiFontScale(), juce::dontSendNotification);
        _font_slider.onValueChange = [this]
        { august::SetUiFontScale (_font_slider.getValue()); };

        _height_slider.setRange (48, 112, 8);
        _height_slider.setValue (august::GetTrackHeightSetting(), juce::dontSendNotification);
        _height_slider.onValueChange = [this]
        { august::SetTrackHeightSetting ((int) _height_slider.getValue()); };

        _size_combo.addItem ("1000 x 600", 1);
        _size_combo.addItem ("1280 x 800", 2);
        _size_combo.addItem ("1600 x 900", 3);
        _size_combo.addItem ("1920 x 1080", 4);
        const auto sz = august::GetUiWindowSize();
        _size_combo.setSelectedId (sz.x >= 1800 ? 4 : sz.x >= 1500 ? 3
                                  : sz.x >= 1200 ? 2 : 1, juce::dontSendNotification);
        _size_combo.onChange = [this]
        {
            static const int kSizes[][2] = { {1000,600}, {1280,800}, {1600,900}, {1920,1080} };
            const int i = juce::jlimit (0, 3, _size_combo.getSelectedId() - 1);
            august::SetUiWindowSize (kSizes[i][0], kSizes[i][1]);
        };

        _bits_combo.addItem ("16 bit", 16);
        _bits_combo.addItem ("24 bit", 24);
        _bits_combo.addItem ("32 bit float", 32);
        _bits_combo.setSelectedId (august::GetExportBitsPerSample(), juce::dontSendNotification);
        _bits_combo.onChange = [this]
        { august::SetExportBitsPerSample (_bits_combo.getSelectedId()); };

        _quality_slider.setRange (0, 10, 1);
        _quality_slider.setValue (august::GetExportOggQuality(), juce::dontSendNotification);
        _quality_slider.onValueChange = [this]
        { august::SetExportOggQuality ((int) _quality_slider.getValue()); };

        _loop_only.setButtonText (juce::String (u8"只导出循环片段"));
        _loop_only.setToggleState (august::GetExportLoopOnly(), juce::dontSendNotification);
        _loop_only.onClick = [this]
        { august::SetExportLoopOnly (_loop_only.getToggleState()); };

        addAndMakeVisible (_font_label);
        addAndMakeVisible (_height_label);
        addAndMakeVisible (_size_label);
        addAndMakeVisible (_bits_label);
        addAndMakeVisible (_quality_label);
        addAndMakeVisible (_font_slider);
        addAndMakeVisible (_height_slider);
        addAndMakeVisible (_size_combo);
        addAndMakeVisible (_bits_combo);
        addAndMakeVisible (_quality_slider);
        addAndMakeVisible (_loop_only);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (16, 12);
        const int row_h = 30;
        const auto row = [&] (juce::Component& label, juce::Component& control)
        {
            auto r = area.removeFromTop (row_h);
            label.setBounds (r.removeFromLeft (120));
            control.setBounds (r.reduced (2, 3));
            area.removeFromTop (4);
        };
        row (_font_label, _font_slider);
        row (_height_label, _height_slider);
        row (_size_label, _size_combo);
        row (_bits_label, _bits_combo);
        row (_quality_label, _quality_slider);
        _loop_only.setBounds (area.removeFromTop (row_h).withTrimmedLeft (120));
    }

private:
    juce::Label _font_label, _height_label, _size_label, _bits_label, _quality_label;
    juce::Slider _font_slider, _height_slider, _quality_slider;
    juce::ComboBox _size_combo, _bits_combo;
    juce::ToggleButton _loop_only;
};

//==============================================================================
// 常规栏目
//==============================================================================
class BasicPanel final : public juce::Component,
                        private juce::Timer
{
public:
    // ⑤（用户："把设置里的 MCP 那块删掉"）：
    // MCP 的开关/端口/复制配置/打开说明**整块移除**（服务端与持久化仍保留在
    // AppSettings / MainComponent 里，只是设置界面不再暴露）。
    BasicPanel (AudioEngine& engine, ProjectModel& model)
        : _engine (engine), _model (model)
    {
        auto setup_slider = [] (juce::Slider& s, double lo, double hi, double step)
        {
            s.setSliderStyle (juce::Slider::LinearHorizontal);
            s.setTextBoxStyle (juce::Slider::TextBoxRight, false, 70, 20);
            s.setRange (lo, hi, step);
        };

        //==========================================================================
        // 外观（配色预设）——「整理设置布局」后的第一块：先"长什么样"，
        // 再"输入怎么响应"，最后"播放/监听"。
        // （用户："把所有和界面颜色等有关的在设置里新开一个选项卡「主题」放"）：
        // 预设/自定义颜色/氛围灯整体搬去「主题」栏（ThemePanel）。这里只留一句指路。
        //==========================================================================
        _look_title.setText (u8"外观", juce::dontSendNotification);
        _look_title.setFont (juce::Font (august::ui::UiFontOptions (15.0f, juce::Font::bold)));
        addAndMakeVisible (_look_title);


        // ---- 输入：力度曲线 ----
        _sec_input.setText (u8"输入", juce::dontSendNotification);
        _sec_input.setFont (juce::Font (august::ui::UiFontOptions (15.0f, juce::Font::bold)));
        addAndMakeVisible (_sec_input);

        _vel_title.setText (u8"MIDI 力度", juce::dontSendNotification);
        _vel_title.setFont (juce::Font (august::ui::UiFontOptions (15.0f, juce::Font::bold)));
        addAndMakeVisible (_vel_title);

        for (int i = 0; i < 4; ++i)
            _curve.addItem (CurveName (i), i + 1);
        _curve.setSelectedId ((int) GetMidiVelocityCurveSetting() + 1, juce::dontSendNotification);
        _curve.onChange = [this] { CommitVelocity(); };
        addAndMakeVisible (_curve);

        _fixed_l.setText (u8"固定力度值", juce::dontSendNotification);
        addAndMakeVisible (_fixed_l);
        setup_slider (_fixed, 1.0, 127.0, 1.0);
        _fixed.setValue (GetMidiVelocityFixedSetting(), juce::dontSendNotification);
        _fixed.onValueChange = [this] { CommitVelocity(); };
        addAndMakeVisible (_fixed);


        // ---- 播放：节拍器 / 主输出 ----
        _sec_play.setText (u8"播放与输出", juce::dontSendNotification);
        _sec_play.setFont (juce::Font (august::ui::UiFontOptions (15.0f, juce::Font::bold)));
        addAndMakeVisible (_sec_play);

        _metro_title.setText (u8"节拍器", juce::dontSendNotification);
        _metro_title.setFont (juce::Font (august::ui::UiFontOptions (15.0f, juce::Font::bold)));
        addAndMakeVisible (_metro_title);

        _metro_default.setButtonText (u8"启动时默认打开");
        _metro_default.setToggleState (GetMetronomeDefaultEnabled(), juce::dontSendNotification);
        _metro_default.onClick = [this] { CommitMetronome(); };
        addAndMakeVisible (_metro_default);

        _metro_l.setText (u8"音量", juce::dontSendNotification);
        addAndMakeVisible (_metro_l);
        setup_slider (_metro_gain, 0.0, 0.5, 0.005);
        _metro_gain.setValue (GetMetronomeGainSetting(), juce::dontSendNotification);
        _metro_gain.onValueChange = [this] { CommitMetronome(); };
        addAndMakeVisible (_metro_gain);

        // ---- 主输出 ----
        _master_title.setText (u8"主输出", juce::dontSendNotification);
        _master_title.setFont (juce::Font (august::ui::UiFontOptions (15.0f, juce::Font::bold)));
        addAndMakeVisible (_master_title);

        _master_l.setText (u8"音量", juce::dontSendNotification);
        addAndMakeVisible (_master_l);
        setup_slider (_master_gain, 0.0, 1.5, 0.01);
        _master_gain.setValue (GetMasterGainSetting(), juce::dontSendNotification);
        _master_gain.onValueChange = [this] { CommitMaster(); };
        addAndMakeVisible (_master_gain);

        // 总门限（限幅器）开关 —— 默认关闭。
        _master_limiter.setButtonText (u8"主总线总门限（限幅器）");
        _master_limiter.setToggleState (GetMasterLimiterEnabledSetting(),
                                        juce::dontSendNotification);
        _master_limiter.onClick = [this] { CommitLimiter(); };
        addAndMakeVisible (_master_limiter);

        // （用户要求）：启动时全屏（默认开）。运行中改这项要下次启动才生效。
        _start_fullscreen.setButtonText (u8"启动时全屏（下次启动生效）");
        _start_fullscreen.setToggleState (GetFullscreenOnStartupSetting(),
                                          juce::dontSendNotification);
        _start_fullscreen.onClick = [this]
        {
            SetFullscreenOnStartupSetting (_start_fullscreen.getToggleState());
        };
        addAndMakeVisible (_start_fullscreen);

        // ---- （补齐 DAW 差距）：监听工具 ----
        // 只影响实时监听；导出走非实时路径，不受这两个开关影响。
        _monitor_mono.setButtonText (u8"单声道折叠");
        _monitor_mono.setToggleState (GetMonitorMonoSetting(), juce::dontSendNotification);
        _monitor_mono.onClick = [this] { CommitMonitorTools(); };
        addAndMakeVisible (_monitor_mono);

        _monitor_dim.setButtonText (u8"Dim −20 dB");
        _monitor_dim.setToggleState (GetMonitorDimSetting(), juce::dontSendNotification);
        _monitor_dim.onClick = [this] { CommitMonitorTools(); };
        addAndMakeVisible (_monitor_dim);

        // （用户要求）：导出是否经过主限幅器（默认开）。
        // 关掉 = 导出不限幅，改为"整段峰值归一化"（把最高点压到合法上限、整段同倍率）。
        _export_limiter.setButtonText (u8"导出时使用限幅器防削顶");
        _export_limiter.setToggleState (GetExportLimiterEnabledSetting(),
                                        juce::dontSendNotification);
        _export_limiter.onClick = [this] { CommitExportLimiter(); };
        addAndMakeVisible (_export_limiter);


        // 主限幅器增益衰减实时显示（回答"为什么下面的轨道一响，
        // 上面的轨道就往下掉"——那是主限幅器在全局压限，不只是某一轨）。
        _gr_label.setFont (juce::Font (august::ui::UiFontOptions (13.0f)));
        addAndMakeVisible (_gr_label);

        //--------------------------------------------------------------------------
        // ⑤：MCP 服务区块（之前的 `_mcp_*` 控件）**从常规页整体删除**。
        // 用户要删的就是这一块；AppSettings 里的端口读写继续保留（服务端还在用）。
        //--------------------------------------------------------------------------

        // 初始化时把持久化值推给引擎（保证"设置里的值"和"引擎里的值"一致）。
        CommitVelocity();
        CommitMetronome();
        CommitMaster();
        CommitLimiter();   // 把持久化的总门限开关推给引擎
        CommitMonitorTools();   // 把持久化的监听开关推给引擎
        startTimerHz (5);
    }

    ~BasicPanel() override { stopTimer(); }

    void paint (juce::Graphics& g) override { g.fillAll (kBg()); }

    void resized() override
    {
        auto area = getLocalBounds().reduced (16, 12);

        area.removeFromTop (2);
        _look_title.setBounds (area.removeFromTop (24));
        area.removeFromTop (2);
        area.removeFromTop (8);

        _sec_input.setBounds (area.removeFromTop (24));
        area.removeFromTop (2);
        _vel_title.setBounds (area.removeFromTop (24));
        area.removeFromTop (4);
        _curve.setBounds (area.removeFromTop (26).removeFromLeft (260));
        area.removeFromTop (6);
        auto fixed_row = area.removeFromTop (26);
        _fixed_l.setBounds (fixed_row.removeFromLeft (110));
        _fixed.setBounds (fixed_row.removeFromLeft (260));
        area.removeFromTop (4);
        area.removeFromTop (10);

        _sec_play.setBounds (area.removeFromTop (24));
        area.removeFromTop (2);
        _metro_title.setBounds (area.removeFromTop (24));
        area.removeFromTop (4);
        _metro_default.setBounds (area.removeFromTop (24).removeFromLeft (200));
        area.removeFromTop (6);
        auto metro_row = area.removeFromTop (26);
        _metro_l.setBounds (metro_row.removeFromLeft (110));
        _metro_gain.setBounds (metro_row.removeFromLeft (260));
        area.removeFromTop (10);

        _master_title.setBounds (area.removeFromTop (24));
        area.removeFromTop (4);
        auto master_row = area.removeFromTop (26);
        _master_l.setBounds (master_row.removeFromLeft (110));
        _master_gain.setBounds (master_row.removeFromLeft (260));
        area.removeFromTop (4);
        // 总门限开关（放在音量下面、说明文字上面）。
        _master_limiter.setBounds (area.removeFromTop (24));
        area.removeFromTop (4);
        _start_fullscreen.setBounds (area.removeFromTop (24));
        area.removeFromTop (2);
        // 监听工具（单声道折叠 / Dim）。
        _monitor_mono.setBounds (area.removeFromTop (24).removeFromLeft (260));
        area.removeFromTop (2);
        _monitor_dim.setBounds (area.removeFromTop (24).removeFromLeft (260));
        area.removeFromTop (2);
        // 导出限幅器开关。
        _export_limiter.setBounds (area.removeFromTop (24));
        area.removeFromTop (2);
        _gr_label.setBounds (area.removeFromTop (20));

        // ⑤：MCP 区块已删除（原来这里排 `_mcp_*`）。

        UpdateFixedEnabled();
    }

private:
    void timerCallback() override
    {
        // 主限幅器增益衰减：0 = 没在压；负值 = 正在全局压限（听感上的"侧链"来源）。
        const float gr_db = _engine.GetMasterLimiterGainReductionDb();
        const juce::String text = gr_db < -0.05f
            ? juce::String (u8"主限幅器正在压限  ") + juce::String (gr_db, 1)
                  + juce::String (u8" dB  ← 把主音量拉下来可避免轨道互相闪避")
            : juce::String (u8"主限幅器：未压限（混音未超过 0 dBFS）");
        if (text != _gr_label.getText())
            _gr_label.setText (text, juce::dontSendNotification);
        // ★ 颜色原来写在上面这个"文字变了"的 if **里面** ——
        // 换主题时文字没变，于是留着浅色主题的深灰字压在深底上
        // （探针实测对比度 1.45）。颜色必须每帧按当前主题/状态重算。
        _gr_label.setColour (juce::Label::textColourId,
                             gr_db < -0.05f ? august::ui::Theme::Current().warning : kDim());
    }
    void UpdateFixedEnabled()
    {
        const bool is_fixed = _curve.getSelectedId() == 4;
        _fixed.setEnabled (is_fixed);
        _fixed_l.setEnabled (is_fixed);
    }

    // ⑤：CommitMcp / CopyMcpConfig（MCP 区块的持久化与一键复制）随之删除。

    void CommitVelocity()
    {
        const int curve = juce::jlimit (0, 3, _curve.getSelectedId() - 1);
        const int fixed_value = (int) _fixed.getValue();
        _engine.SetMidiVelocityCurve (curve);
        _engine.SetMidiVelocityFixed (fixed_value);
        SetMidiVelocitySettings ((MidiVelocityCurve) curve, fixed_value);
        UpdateFixedEnabled();
    }

    void CommitMetronome()
    {
        const bool enabled = _metro_default.getToggleState();
        const double gain = _metro_gain.getValue();
        SetMetronomeDefaultEnabled (enabled);
        SetMetronomeGainSetting (gain);
        // 立即生效（引擎侧）。默认开关只影响"启动时"，但也顺手同步当前值。
        _engine.SetMetronomeGain ((float) gain);
        _engine.SetMetronomeEnabled (enabled);
    }

    void CommitMaster()
    {
        const double gain = _master_gain.getValue();
        SetMasterGainSetting (gain);
        _engine.SetMasterGain ((float) gain);
    }

    // （用户要求）：主总线总门限（限幅器）开关 —— **默认关闭**。
    void CommitLimiter()
    {
        const bool enabled = _master_limiter.getToggleState();
        SetMasterLimiterEnabledSetting (enabled);
        if (auto* limiter = _engine.GetMixEngine().GetMasterLimiterProcessor())
            limiter->SetLimiterEnabled (enabled);
        _master_hint.setText (
            enabled ? juce::String (u8"总门限已开启：超过 0dBFS 时压住峰值；但一轨重音会压低"
                                    u8"总线，其余轨道跟着掉（轨道间“闪避”）。")
                    : juce::String (u8"总门限已关闭（默认）：不做任何压限，轨道之间不会互相"
                                    u8"“闪避”；超过 0dBFS 会硬削顶，需要防爆音时再打开。"),
            juce::dontSendNotification);
    }

    // （用户要求）：导出限幅器开关。关掉后导出走"整段峰值归一化"。
    void CommitExportLimiter()
    {
        SetExportLimiterEnabledSetting (_export_limiter.getToggleState());
    }

    // 监听工具（单声道折叠 / Dim）—— 立即生效 + 持久化。
    void CommitMonitorTools()
    {
        const bool mono = _monitor_mono.getToggleState();
        const bool dim = _monitor_dim.getToggleState();
        SetMonitorMonoSetting (mono);
        SetMonitorDimSetting (dim);
        _engine.GetMixEngine().SetMonitorMono (mono);
        _engine.GetMixEngine().SetMonitorDim (dim);
    }

    AudioEngine& _engine;
    ProjectModel& _model;

    // （用户："让用户可以个性化 Daw 界面的配色，现在这个设为一个预设"）
    juce::Label _look_title, _look_hint;
    juce::Label _sec_input, _sec_play;   // 分节标题（整理布局）

    juce::Label _vel_title, _fixed_l, _vel_hint;
    juce::ComboBox _curve;
    juce::Slider _fixed;

    juce::Label _metro_title, _metro_l;
    juce::ToggleButton _metro_default;
    juce::Slider _metro_gain;

    juce::Label _master_title, _master_l, _master_hint, _gr_label;
    juce::Slider _master_gain;
    juce::ToggleButton _master_limiter;   // 总门限开关（默认关）
    juce::ToggleButton _start_fullscreen;  // 启动时全屏（默认开）
    juce::ToggleButton _export_limiter;    // 导出限幅器（默认开）
    juce::ToggleButton _monitor_mono;      // 监听单声道折叠
    juce::ToggleButton _monitor_dim;       // 监听 Dim −20dB

    // ⑤：原 `_mcp_*` 控件与 MCP 回调成员已随区块一并移除。
};

//==============================================================================
// MIDI 设备栏目
//==============================================================================
class MidiPanel;   // 前置

//==============================================================================
// 一条映射行（重做，用户要求）：
// ┌─ 参数（左）───────────┬─ MIDI 控制器（右）───┬ 学习 ┬ × ┐
// │ 选中轨道 · 推子        │ CC 1 · 调制 (通道1)  │      │   │
// └──────────────────────┴─────────────────────┴──────┴───┘
// 左边点开 = 挑参数：主输出/节拍器 / 选中轨推子·声像 / **最近更改（同自动化绑定）**
// / **本轨节点参数**（内置 + 插件，归一化 0..1）—— 与自动化绑定同一套目标串。
// 右边点开 = 挑控制器：**检测最近改变**（你刚推过的那个推子/旋钮）+ 最近控制器列表。
//==============================================================================
class MappingRow final : public juce::Component
{
public:
    MappingRow (MidiPanel& owner, int index);

    void resized() override;
    void paint (juce::Graphics& g) override;

    void SetFromMapping (const MidiCcMapping& m, bool learning);
    void SetLearning (bool learning);

    int GetIndex() const noexcept { return _index; }

private:
    void ShowParamMenu();
    void ShowControlMenu();
    // 三个小转接：菜单回调里只碰 _owner，避免在异步回调里读已失效的行状态。
    void OnTargetPicked (const juce::String& target);
    void OnControllerPicked (int channel, int cc);
    void OnLearnRequested();

    MidiPanel& _owner;
    int _index;
    bool _learning = false;       // 换主题时按这个状态重算按钮底色
    juce::TextButton _param;      // 左：参数
    juce::TextButton _ctrl;       // 右：MIDI 控制器
    juce::TextButton _learn { u8"学习" };
    juce::TextButton _remove { u8"×" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MappingRow)
};

//------------------------------------------------------------------------------
class MidiPanel final : public juce::Component,
                        private juce::Timer
{
public:
    MidiPanel (AudioEngine& engine, ProjectModel& model)
        : _engine (engine), _model (model)
    {

        _refresh.setButtonText (u8"刷新设备");
        _refresh.onClick = [this]
        {
            // 记住"当前勾选"，重扫后按新枚举结果重建（拔掉的会自动消失）。
            _engine.RescanMidiInputDevices();
            RefreshDevices();
        };
        addAndMakeVisible (_refresh);

        _device_viewport.setViewedComponent (&_device_list, false);
        _device_viewport.setScrollBarsShown (true, false);
        addAndMakeVisible (_device_viewport);

        _activity.setFont (juce::Font (august::ui::UiFontOptions (13.0f)));
        addAndMakeVisible (_activity);

        // ---- CC 映射（MIDI Learn） ----
        _map_title.setText (u8"MIDI 映射（把控制器旋钮绑到内部参数）", juce::dontSendNotification);
        _map_title.setFont (juce::Font (august::ui::UiFontOptions (15.0f, juce::Font::bold)));
        addAndMakeVisible (_map_title);

        _add.setButtonText (u8"添加映射");
        _add.onClick = [this]
        {
            MidiCcMapping m;
            m.channel = 0;
            m.cc = 0;
            m.target = "master_volume";
            _mappings.add (m);
            RefreshMappings();
            StartLearn (_mappings.size() - 1);   // 新行直接进入学习状态
        };
        addAndMakeVisible (_add);

        // 删掉常驻说明小字（说明书里有），不再 add / 占位。
        _map_hint.setFont (juce::Font (august::ui::UiFontOptions (12.0f)));

        _map_viewport.setViewedComponent (&_map_list, false);
        _map_viewport.setScrollBarsShown (true, false);
        addAndMakeVisible (_map_viewport);

        // 载入持久化映射并推给引擎。
        _mappings = GetMidiCcMappings();
        CommitMappings();

        RefreshDevices();
        RefreshMappings();
        startTimerHz (20);
    }

    ~MidiPanel() override { stopTimer(); }

    void paint (juce::Graphics& g) override { g.fillAll (kBg()); }

    void resized() override
    {
        auto area = getLocalBounds().reduced (16, 12);

        area.removeFromTop (4);
        auto dev_head = area.removeFromTop (26);
        dev_head.removeFromLeft (320);   // 让出左侧空白，按钮靠右
        _refresh.setBounds (dev_head.removeFromRight (100).reduced (0, 1));
        area.removeFromTop (4);
        _device_viewport.setBounds (area.removeFromTop (juce::jlimit (60, 132, area.getHeight() / 3)));
        area.removeFromTop (4);
        _activity.setBounds (area.removeFromTop (22));
        area.removeFromTop (10);

        _map_title.setBounds (area.removeFromTop (24));
        area.removeFromTop (4);
        auto map_head = area.removeFromTop (26);
        _add.setBounds (map_head.removeFromRight (100).reduced (0, 1));
        area.removeFromTop (2);
        // 说明行已删除，不占高度。
        _map_viewport.setBounds (area);
    }

    // 设备列表重建（勾选状态由引擎的 identifier 列表决定）。
    void RefreshDevices()
    {
        _device_toggles.clear();
        _device_list.removeAllChildren();

        const auto statuses = _engine.GetMidiDeviceStatuses();
        if (statuses.isEmpty())
        {
            auto* none = new juce::Label ({}, u8"（未检测到 MIDI 输入设备）");
            // 改绑定 —— 原来一次性取当时主题的灰色，浅色下建窗再切深色
            // 就变成"深灰字压深灰底"（探针对比度 1.45）。
            august::ui::Theme::BindColour (*none, juce::Label::textColourId,
                                           august::ui::ThemeSlot::dim_text);
            _device_list.addAndMakeVisible (none);
            _device_list.setSize (juce::jmax (100, _device_viewport.getWidth() - 14),
                                  juce::jmax (24, _device_viewport.getHeight()));
            return;
        }

        int y = 0;
        for (const auto& status : statuses)
        {
            auto* toggle = new juce::ToggleButton (status.name);
            toggle->setToggleState (status.open, juce::dontSendNotification);
            august::ui::Theme::BindColour (*toggle, juce::ToggleButton::textColourId,
                                           august::ui::ThemeSlot::text);
            toggle->setTooltip (status.identifier);
            const juce::String identity = status.identifier;
            toggle->onClick = [this, identity]
            {
                // 由当前所有勾选状态推出新的 identifier 列表。
                juce::StringArray wanted;
                for (int i = 0; i < _device_toggles.size(); ++i)
                    if (_device_toggles[i]->getToggleState())
                        wanted.add (_device_toggles[i]->getTooltip());
                juce::ignoreUnused (identity);
                _engine.SetMidiInputDevices (wanted);
                SetMidiInputDeviceIdentifiers (wanted);
            };
            _device_list.addAndMakeVisible (toggle);
            _device_toggles.add (toggle);
            y += 24;
        }

        _device_list.setSize (juce::jmax (100, _device_viewport.getWidth() - 14),
                              juce::jmax (24, y));
        int ty = 0;
        for (auto* t : _device_toggles)
        {
            t->setBounds (0, ty, _device_list.getWidth(), 24);
            ty += 24;
        }
    }

    // 映射行重建（按 _mappings 现状）。
    void RefreshMappings()
    {
        _rows.clear();
        _map_list.removeAllChildren();

        for (int i = 0; i < _mappings.size(); ++i)
        {
            auto* row = new MappingRow (*this, i);
            row->SetFromMapping (_mappings[i], false);
            row->setBounds (0, i * 30, juce::jmax (100, _map_viewport.getWidth() - 14), 30);
            _map_list.addAndMakeVisible (row);
            _rows.add (row);
        }
        _map_list.setSize (juce::jmax (100, _map_viewport.getWidth() - 14),
                           juce::jmax (30, _mappings.size() * 30));
        if (_learning_row >= _rows.size())
            _learning_row = -1;
    }

    // ---- 供 MappingRow 使用 ----
    int GetSelectedTrack() const noexcept { return _engine.GetMidiInputTargetTrack(); }

    void OnTargetChanged (int row, const juce::String& target)
    {
        if (row < 0 || row >= _mappings.size())
            return;
        _mappings.getReference (row).target = target;
        CommitMappings();
    }

    // 控制器（通道/CC）由右侧 UI 选定。
    void OnControllerChanged (int row, int channel, int cc)
    {
        if (row < 0 || row >= _mappings.size())
            return;
        auto& m = _mappings.getReference (row);
        m.channel = juce::jlimit (0, 16, channel);
        m.cc = juce::jlimit (0, 127, cc);
        CommitMappings();
        if (row < _rows.size())
            _rows[row]->SetFromMapping (_mappings[row], false);
    }

    // 本行左侧"参数"菜单要用到的两批数据（都在这里取好，菜单是异步的）。
    juce::String DescribeParam (const juce::String& target) const { return DescribeTarget (target); }
    juce::String DescribeControlFor (int channel, int cc) const { return DescribeControl (channel, cc); }
    std::vector<AudioEngine::BindableParamRef> ListParamsForSelectedTrack() const
    {
        return _engine.GetBindableNodeParams (GetSelectedTrack());
    }
    juce::Array<AudioEngine::RecentMidiControl> RecentControls() const
    {
        return _engine.GetRecentMidiControls();
    }
    // 直接写控制器（菜单里点"最近改变"的那一条时用；不走学习状态机）。
    void SetControllerDirect (int row, int channel, int cc) { OnControllerChanged (row, channel, cc); }
    // 进入学习态（菜单里点"检测最近改变"时用）。
    void BeginLearn (int row) { StartLearn (row); }

    void OnLearnClicked (int row)
    {
        if (_learning_row == row)
            CancelLearn();
        else
            StartLearn (row);
    }

    void OnRemoveClicked (int row)
    {
        if (row < 0 || row >= _mappings.size())
            return;
        if (_learning_row == row)
            CancelLearn();
        _mappings.remove (row);
        CommitMappings();
        RefreshMappings();
    }

private:
    void timerCallback() override
    {
        // 活动指示：最近一次输入的力度/音符/CC。
        const auto last_ms = _engine.GetMidiInputActivityMs();
        const auto now_ms = juce::Time::getMillisecondCounter();
        juce::String activity;
        if (last_ms != 0 && now_ms - last_ms < 1500)
        {
            activity = juce::String (u8"● 最近输入：音符 ") + juce::String (_engine.GetLastMidiNote())
                       + juce::String (u8" · 力度 ") + juce::String (_engine.GetLastMidiVelocity());
            if (_engine.GetLastMidiCcNumber() >= 0)
                activity += juce::String (u8" · CC ") + juce::String (_engine.GetLastMidiCcNumber())
                            + "=" + juce::String (_engine.GetLastMidiCcValue());
        }
        else if (last_ms == 0)
        {
            activity = juce::String (u8"○ 等待 MIDI 输入…");
        }
        else
        {
            activity = juce::String (u8"○ 无输入");
        }
        if (activity != _activity.getText())
            _activity.setText (activity, juce::dontSendNotification);

        // 学习：捕获到任意新 CC 就绑定。
        if (_learning_row >= 0)
        {
            if (_engine.GetMidiCcCaptureCount() != _learn_seen)
            {
                const int row = _learning_row;
                if (row < _mappings.size())
                {
                    _mappings.getReference (row).channel = _engine.GetLastMidiCcChannel();
                    _mappings.getReference (row).cc = _engine.GetLastMidiCcNumber();
                    CommitMappings();
                    if (row < _rows.size())
                        _rows[row]->SetFromMapping (_mappings[row], false);
                }
                _learning_row = -1;
            }
        }
    }

    void StartLearn (int row)
    {
        if (row < 0 || row >= _mappings.size())
            return;
        CancelLearn();
        _learning_row = row;
        _learn_seen = _engine.GetMidiCcCaptureCount();
        if (row < _rows.size())
            _rows[row]->SetLearning (true);
    }

    void CancelLearn()
    {
        if (_learning_row >= 0 && _learning_row < _rows.size())
            _rows[_learning_row]->SetLearning (false);
        _learning_row = -1;
    }

    void CommitMappings()
    {
        _engine.SetMidiCcMappings (_mappings);
        SetMidiCcMappings (_mappings);
    }

    AudioEngine& _engine;
    ProjectModel& _model;

    juce::Label _device_hint;
    juce::TextButton _refresh;
    juce::Viewport _device_viewport;
    juce::Component _device_list;
    juce::OwnedArray<juce::ToggleButton> _device_toggles;
    juce::Label _activity;

    juce::Label _map_title, _map_hint;
    juce::TextButton _add;
    juce::Viewport _map_viewport;
    juce::Component _map_list;
    juce::OwnedArray<MappingRow> _rows;

    juce::Array<MidiCcMapping> _mappings;
    int _learning_row = -1;
    juce::uint32 _learn_seen = 0;

    friend class MappingRow;
};

//==============================================================================
// MappingRow 实现
//==============================================================================
MappingRow::MappingRow (MidiPanel& owner, int index)
    : _owner (owner), _index (index)
{
    // 左：参数。点开是菜单（选项在弹出那一刻才取，所以看到的永远是最新的"最近更改"）。
    _param.setTooltip (juce::String (u8"绑定参数"));
    _param.onClick = [this] { ShowParamMenu(); };
    addAndMakeVisible (_param);

    // 右：MIDI 控制器。点开是菜单（"检测最近改变" + 最近控制器列表）。
    _ctrl.setTooltip (juce::String (u8"MIDI 控制器"));
    _ctrl.onClick = [this] { ShowControlMenu(); };
    addAndMakeVisible (_ctrl);

    // 「学习」按钮保留**开关**语义（再点一次取消）—— 与原来的行为一致。
    _learn.onClick = [this] { _owner.OnLearnClicked (_index); };
    addAndMakeVisible (_learn);

    _remove.onClick = [this] { _owner.OnRemoveClicked (_index); };
    addAndMakeVisible (_remove);

    // 按钮底色跟着"是否在学习中"变（平时是控件底、学习中是强调色）——
    // 换主题时要按当前状态重算一遍，否则浅色下建的行切到深色会留一块浅底。
    august::ui::Theme::BindRefresh (*this, [this] { SetLearning (_learning); });
}

// 左侧"参数"菜单 —— 目标串与**自动化绑定**共用一套语法，所以"最近更改"里
// 你刚在节点图/插件里动过的那个参数，这里点一下就能绑给 MIDI 控制器。
void MappingRow::ShowParamMenu()
{
    const int track = juce::jmax (0, _owner.GetSelectedTrack());

    // 菜单是异步的：数据先全部拷出来，回调里只碰拷贝 + SafePointer。
    const auto recent = august::RecentAutomationTargets::Get();   // 拷贝（原 Get 返回引用）

    juce::PopupMenu menu;
    menu.addSectionHeader (juce::String (u8"常规"));
    menu.addItem (1, juce::String (u8"主输出音量"));
    menu.addItem (2, juce::String (u8"节拍器音量"));
    menu.addItem (3, juce::String (u8"选中轨道 · 推子"));
    menu.addItem (4, juce::String (u8"选中轨道 · 声像"));

    if (! recent.empty())
    {
        menu.addSeparator();
        menu.addSectionHeader (juce::String (u8"最近控制"));
        for (int i = 0; i < (int) recent.size() && i < 6; ++i)
            menu.addItem (1000 + i, recent[(size_t) i].display_name);
    }

    juce::Array<juce::String> param_targets;
    juce::Array<juce::String> param_names;
    for (const auto& p : _owner.ListParamsForSelectedTrack())
    {
        param_targets.add ("plugin:" + juce::String (track) + ":"
                           + juce::String ((juce::int64) p.node_id) + ":"
                           + juce::String (p.param_index));
        param_names.add (p.name);
    }
    if (! param_names.isEmpty())
    {
        // 全部参数收进子菜单，第一层不再铺几十项。
        juce::PopupMenu all_params;
        for (int i = 0; i < param_names.size() && i < 60; ++i)
            all_params.addItem (2000 + i, param_names[i]);
        menu.addSeparator();
        menu.addSubMenu (juce::String (u8"全部参数"), all_params);
    }

    juce::Component::SafePointer<MappingRow> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&_param),
                        [safe, recent, param_targets, track] (int result)
                        {
                            if (result <= 0 || safe.getComponent() == nullptr)
                                return;
                            juce::String target;
                            if (result <= 4)
                            {
                                if (result == 1)      target = "master_volume";
                                else if (result == 2) target = "metronome_volume";
                                else if (result == 3) target = "track:" + juce::String (track) + ":volume";
                                else if (result == 4) target = "track:" + juce::String (track) + ":pan";
                            }
                            else if (result >= 1000 && result < 2000)
                            {
                                const int i = result - 1000;
                                if (i < (int) recent.size())
                                    target = recent[(size_t) i].target;
                            }
                            else if (result >= 2000)
                            {
                                const int i = result - 2000;
                                if (i < param_targets.size())
                                    target = param_targets[i];
                            }
                            if (target.isNotEmpty())
                                safe->OnTargetPicked (target);
                        });
}

// 右侧"控制器"菜单 —— "检测最近改变"（进学习态：转哪个就绑哪个），
// 或直接从"最近改变的控制器"列表里挑一条。
void MappingRow::ShowControlMenu()
{
    const auto recent = _owner.RecentControls();   // 拷贝（菜单异步）

    juce::PopupMenu menu;
    menu.addSectionHeader (juce::String (u8"选择 MIDI 控制器"));
    menu.addItem (1, juce::String (u8"检测最近改变（点完转动你要绑的推子 / 旋钮）"));
    if (! recent.isEmpty())
    {
        menu.addSeparator();
        menu.addSectionHeader (juce::String (u8"最近改变的控制器"));
        for (int i = 0; i < recent.size(); ++i)
            menu.addItem (100 + i, DescribeControl (recent[i].channel, recent[i].cc));
    }
    menu.addSeparator();
    menu.addItem (2, juce::String (u8"清除（CC = 未学习）"));

    juce::Component::SafePointer<MappingRow> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&_ctrl),
                        [safe, recent] (int result)
                        {
                            if (result <= 0 || safe.getComponent() == nullptr)
                                return;
                            if (result == 1)
                            {
                                safe->OnLearnRequested();
                                return;
                            }
                            if (result == 2)
                            {
                                safe->OnControllerPicked (0, 0);
                                return;
                            }
                            const int i = result - 100;
                            if (i >= 0 && i < recent.size())
                                safe->OnControllerPicked (recent[i].channel, recent[i].cc);
                        });
}

// 三个小转接（回调里只碰 _owner，且都是消息线程）。
void MappingRow::OnTargetPicked (const juce::String& target)
{
    _owner.OnTargetChanged (_index, target);
    _param.setButtonText (_owner.DescribeParam (target));
}

void MappingRow::OnControllerPicked (int channel, int cc)
{
    _owner.OnControllerChanged (_index, channel, cc);
    _ctrl.setButtonText (_owner.DescribeControlFor (channel, cc));
}

void MappingRow::OnLearnRequested()
{
    _owner.BeginLearn (_index);
}

void MappingRow::resized()
{
    auto area = getLocalBounds().reduced (0, 3);
    _remove.setBounds (area.removeFromRight (28));
    area.removeFromRight (4);
    _learn.setBounds (area.removeFromRight (84));
    area.removeFromRight (6);
    // 右侧"控制器"窄一点，剩余全给左侧"参数"（参数名通常更长）。
    _ctrl.setBounds (area.removeFromRight (juce::jmax (130, area.getWidth() * 2 / 5)));
    area.removeFromRight (6);
    _param.setBounds (area);
}

void MappingRow::paint (juce::Graphics& g)
{
    g.setColour (kPanel());
    august::ui::FillThemeShape (g, getLocalBounds().toFloat().reduced (1.0f), august::ui::kCornerSmall);
}

void MappingRow::SetFromMapping (const MidiCcMapping& m, bool learning)
{
    // 两端都用"当前值"当按钮文字 —— 不用下拉，因为可选项是动态的（最近更改 / 最近控制器）。
    _param.setButtonText (_owner.DescribeParam (m.target));
    _ctrl.setButtonText (_owner.DescribeControlFor (m.channel, m.cc));
    SetLearning (learning);
}

void MappingRow::SetLearning (bool learning)
{
    _learning = learning;
    _learn.setButtonText (learning ? juce::String (u8"转动旋钮…") : juce::String (u8"学习"));
    _learn.setColour (juce::TextButton::buttonColourId,
                      learning ? kAccent() : august::ui::Theme::Current().control_bg);
    _ctrl.setColour (juce::TextButton::buttonColourId,
                     learning ? kAccent() : august::ui::Theme::Current().control_bg);
}

//==============================================================================
// （用户："把所有和界面颜色等有关的在设置里新开一个选项卡「主题」放"）。
// 这一页集中三件事：
// ① 预设（最后一个 = 「自定义」）；
// ② 自定义的**每一个**语义槽位都能单独取色（19 个），改完立即生效并存盘
// —— 用户原话"让界面主题色可以自己定义，随意选择"；
// ③ 氛围灯（阈值 / 曲线两种模式 + 可渐变的目标色）。
// ★ 这里的控件**不写死颜色**，一律交给 LookAndFeel —— 否则"在设置里把主题切到
// 亮色、设置窗口自己还是黑底黑字"，正是用户说的"非常不协调"。
//==============================================================================
namespace {

// 颜色样本按钮：点一下弹 ColourSelector 气泡，选完回调。
class ColourSwatch final : public juce::Button,
                            private juce::ChangeListener
{
public:
    explicit ColourSwatch (juce::Colour initial)
        : juce::Button ("swatch"), _colour (initial)
    {
        setWantsKeyboardFocus (false);
        setTooltip (juce::String (u8"点击选择颜色（可拖动取色 / 输入十六进制）"));

        //======================================================================
        // （用户："氛围灯颜色要能让我调"）★ 真因：
        // 旧版只给色块挂了 `OnColourPicked` 回调，**从来没绑 onClick 打开取色器**
        // —— 所以点它一点反应都没有，看起来就是"颜色不能调"。
        // 这里用 CallOutBox 弹一个 ColourSelector，改一次回调一次（即时生效）。
        //======================================================================
        onClick = [this]
        {
            auto* selector = new juce::ColourSelector (
                juce::ColourSelector::showColourAtTop
                    | juce::ColourSelector::showSliders
                    | juce::ColourSelector::showColourspace);
            selector->setName (juce::String (u8"选择颜色"));
            selector->setCurrentColour (_colour);
            selector->setColour (juce::ColourSelector::backgroundColourId,
                                 august::ui::Theme::Current().panel_bg);
            selector->addChangeListener (this);
            selector->setSize (320, 300);
            _open_selector = selector;

            juce::CallOutBox::launchAsynchronously (
                std::unique_ptr<juce::Component> (selector), getScreenBounds(), nullptr);
        };
    }

    ~ColourSwatch() override
    {
        // 取色器由 CallOutBox 持有，可能比本组件活得久 —— 析构前必须解绑监听，
        // 否则气泡还在时关掉设置窗口就会回调到已销毁的对象。
        if (auto* comp = _open_selector.getComponent())
            if (auto* selector = dynamic_cast<juce::ColourSelector*> (comp))
                selector->removeChangeListener (this);
    }

    juce::Colour GetColour() const noexcept { return _colour; }
    void SetColourValue (juce::Colour c) { _colour = c; repaint(); }

    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        auto b = getLocalBounds().toFloat().reduced (1.0f);
        g.setColour (_colour);
        august::ui::FillThemeShape (g, b, august::ui::kCornerSmall);
        // 色块本身可以是任意颜色：描边要按色块自身明度取对比色，不能用固定黑白。
        g.setColour (_colour.contrasting (over || down ? 0.85f : 0.45f));
        august::ui::StrokeThemeShape (g, b, august::ui::kCornerSmall, 1.0f);
    }

    std::function<void (juce::Colour)> OnColourPicked;

private:
    void changeListenerCallback (juce::ChangeBroadcaster* source) override
    {
        if (auto* selector = dynamic_cast<juce::ColourSelector*> (source))
        {
            _colour = selector->getCurrentColour();
            repaint();
            if (OnColourPicked)
                OnColourPicked (_colour);
        }
    }

    juce::Colour _colour;
    juce::Component::SafePointer<juce::Component> _open_selector;
};

} // namespace

//==============================================================================
// （用户："氛围灯调阈值、曲线等等不直观"）：
// 一张小图把这件事画出来 —— 横轴是响度（-60..0 dB），
// · 底部：实时电平条；
// · 模式 1：阈值线 + "会变色"的区域底色；
// · 模式 2：从"静音"到"最高响度"的变色曲线；
// · 橙点：当前响度 ↔ 当前变色程度（= 你在界面上看到的效果）。
// 曲线用的公式和引擎是同一个（august::ui::Theme::AmbienceAmountForDb），所见即生效。
//==============================================================================
class AmbiencePreview final : public juce::Component,
                              private juce::Timer
{
public:
    AmbiencePreview() { startTimerHz (20); }

    void paint (juce::Graphics& g) override
    {
        const auto& a = august::ui::Theme::Ambience();
        const auto& pal = august::ui::Theme::Current();
        const auto bounds = getLocalBounds().toFloat();

        g.setColour (pal.panel_bg.brighter (0.06f));
        august::ui::FillThemeShape (g, bounds, august::ui::kCornerPanel);
        g.setColour (pal.grid_line);
        august::ui::StrokeThemeShape (g, bounds.reduced (0.5f), august::ui::kCornerPanel, 1.0f);

        auto plot = bounds.reduced (10.0f, 10.0f);
        auto level_band = plot.removeFromBottom (10.0f);
        plot.removeFromBottom (10.0f);
        if (plot.getHeight() < 10.0f)
            return;

        auto db_to_x = [&plot] (float db)
        {
            return plot.getX() + plot.getWidth()
                       * juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f);
        };

        // 每 12 dB 一条竖线（-60 / -48 / … / 0）。
        g.setColour (pal.grid_line.withAlpha (0.55f));
        for (int db = -60; db <= 0; db += 12)
            g.drawVerticalLine ((int) db_to_x ((float) db), plot.getY(), plot.getBottom());

        const float amount = august::ui::Theme::GetAmbienceBlend();
        const float level = august::ui::Theme::GetAmbienceLevelDb();

        if (a.mode == 0)
        {
            const float tx = db_to_x (a.threshold_db);
            g.setColour (pal.accent.withAlpha (0.16f));
            g.fillRect (juce::Rectangle<float> (tx, plot.getY(),
                                                plot.getRight() - tx, plot.getHeight()));
            g.setColour (pal.accent);
            g.drawVerticalLine ((int) tx, plot.getY() - 2.0f, plot.getBottom() + 2.0f);
        }
        else
        {
            juce::Path curve;
            for (int i = 0; i <= 60; ++i)
            {
                const float db = -60.0f + (float) i;
                const float v = august::ui::Theme::AmbienceAmountForDb (db);
                const juce::Point<float> p (db_to_x (db), plot.getBottom() - v * plot.getHeight());
                if (i == 0)
                    curve.startNewSubPath (p);
                else
                    curve.lineTo (p);
            }
            g.setColour (pal.accent);
            g.strokePath (curve, juce::PathStrokeType (1.6f));

            g.setColour (pal.dim_text.withAlpha (0.8f));
            g.drawVerticalLine ((int) db_to_x (a.max_db), plot.getY(), plot.getBottom());
        }

        // 当前工作点
        const auto point = juce::Point<float> (db_to_x (level),
                                               plot.getBottom() - amount * plot.getHeight());
        g.setColour (august::ui::Theme::Current().warning);
        g.fillEllipse (point.x - 3.5f, point.y - 3.5f, 7.0f, 7.0f);

        // 电平条
        g.setColour (pal.control_bg);
        g.fillRoundedRectangle (level_band, august::ui::kCornerSmall);
        if (level > -59.0f)
        {
            g.setColour (august::ui::Theme::Current().success.withAlpha (0.75f));
            g.fillRoundedRectangle (level_band.withRight (db_to_x (level)), august::ui::kCornerSmall);
        }

        g.setColour (pal.text);
        g.setFont (juce::Font (august::ui::UiFontOptions (11.0f)));
        g.drawText (juce::String (u8"响度 ") + juce::String (level, 1) + juce::String (u8" dB")
                        + juce::String (u8"　变色 ") + juce::String (juce::roundToInt (amount * 100.0f))
                        + "%",
                    getLocalBounds().reduced (10, 6), juce::Justification::topRight);
    }

private:
    void timerCallback() override { repaint(); }
};

class ThemePanel final : public juce::Component
{
public:
    ThemePanel()
    {
        _sec_look.setText (u8"配色", juce::dontSendNotification);
        _sec_look.setFont (juce::Font (august::ui::UiFontOptions (15.0f, juce::Font::bold)));
        addAndMakeVisible (_sec_look);

        // 预设 + 「自定义」（自定义索引 = GetPresetCount()）。
        for (int i = 0; i <= august::ui::Theme::GetPresetCount(); ++i)
            _preset.addItem (august::ui::Theme::GetPresetName (i), i + 1);
        _preset.setSelectedId (august::ui::Theme::GetCurrentIndex() + 1,
                               juce::dontSendNotification);
        _preset.onChange = [this]
        {
            august::ui::Theme::SetCurrentIndex (_preset.getSelectedId() - 1);
            RefreshSwatches();
        };
        addAndMakeVisible (_preset);

        _hint.setText (u8"",
                       juce::dontSendNotification);
        _hint.setFont (juce::Font (august::ui::UiFontOptions (12.0f)));
        addAndMakeVisible (_hint);

        for (int i = 0; i < august::ui::Theme::GetSlotCount(); ++i)
        {
            const auto slot = august::ui::Theme::SlotAt (i);

            auto* name = new juce::Label();
            name->setText (august::ui::Theme::GetSlotName (slot), juce::dontSendNotification);
            name->setFont (juce::Font (august::ui::UiFontOptions (13.0f)));
            addAndMakeVisible (name);
            _slot_names.add (name);

            auto* swatch = new ColourSwatch (
                august::ui::Theme::GetSlotColour (august::ui::Theme::Base(), slot));
            swatch->OnColourPicked = [this, slot] (juce::Colour c)
            {
                august::ui::Theme::SetSlotColour (slot, c);
                RefreshSwatches();
            };
            addAndMakeVisible (swatch);
            _swatches.add (swatch);

            auto* hex = new juce::Label();
            hex->setFont (juce::Font (august::ui::UiFontOptions (12.0f)));
            addAndMakeVisible (hex);
            _hex_labels.add (hex);
        }

        RefreshSwatches();

        //----------------------------------------------------------------------
        // 氛围灯
        //----------------------------------------------------------------------
        _sec_amb.setText (u8"氛围灯效果", juce::dontSendNotification);
        _sec_amb.setFont (juce::Font (august::ui::UiFontOptions (15.0f, juce::Font::bold)));
        addAndMakeVisible (_sec_amb);

        _amb_on.setButtonText (u8"开启氛围灯（按主输出响度改变整套配色）");
        _amb_on.setToggleState (august::ui::Theme::Ambience().enabled, juce::dontSendNotification);
        _amb_on.onClick = [this] { CommitAmbience(); };
        addAndMakeVisible (_amb_on);

        // （用户："让我可以选择触发氛围灯看的响度看的频段"）。
        _amb_band_lbl.setText (u8"触发依据（看哪个频段）", juce::dontSendNotification);
        _amb_band_lbl.setFont (juce::Font (august::ui::UiFontOptions (13.0f)));
        addAndMakeVisible (_amb_band_lbl);
        _amb_band.addItem (u8"全频段峰值", 1);
        _amb_band.addItem (u8"低频（< 约 140 Hz，鼓 / 贝斯）", 2);
        _amb_band.addItem (u8"中频", 3);
        _amb_band.addItem (u8"高频（> 约 1.8 kHz，镲片 / 空气感）", 4);
        _amb_band.setSelectedId (august::ui::Theme::Ambience().band + 1,
                                  juce::dontSendNotification);
        _amb_band.onChange = [this] { CommitAmbience(); };
        addAndMakeVisible (_amb_band);

        _amb_mode.addItem (u8"模式 1：到达阈值就整体变色", 1);
        _amb_mode.addItem (u8"模式 2：按曲线渐变（越响越接近目标色）", 2);
        _amb_mode.setSelectedId (august::ui::Theme::Ambience().mode + 1,
                                 juce::dontSendNotification);
        _amb_mode.onChange = [this] { CommitAmbience(); };
        addAndMakeVisible (_amb_mode);

        setup_slider (_amb_thresh, -60.0, 0.0, 1.0);
        _amb_thresh.setValue (august::ui::Theme::Ambience().threshold_db, juce::dontSendNotification);
        _amb_thresh.setTextValueSuffix (juce::String (u8" dB"));
        _amb_thresh.onValueChange = [this] { CommitAmbience(); };
        addAndMakeVisible (_amb_thresh);

        setup_slider (_amb_max, -40.0, 0.0, 1.0);
        _amb_max.setValue (august::ui::Theme::Ambience().max_db, juce::dontSendNotification);
        _amb_max.setTextValueSuffix (juce::String (u8" dB"));
        _amb_max.onValueChange = [this] { CommitAmbience(); };
        addAndMakeVisible (_amb_max);

        setup_slider (_amb_curve, 0.2, 4.0, 0.05);
        _amb_curve.setValue (august::ui::Theme::Ambience().curve_exp, juce::dontSendNotification);
        _amb_curve.onValueChange = [this] { CommitAmbience(); };
        addAndMakeVisible (_amb_curve);

        setup_slider (_amb_ease, 40.0, 4000.0, 10.0);
        _amb_ease.setValue (august::ui::Theme::Ambience().ease_ms, juce::dontSendNotification);
        _amb_ease.setTextValueSuffix (juce::String (u8" ms"));
        _amb_ease.onValueChange = [this] { CommitAmbience(); };
        addAndMakeVisible (_amb_ease);

        _amb_grad.addItem (u8"单色（只用颜色 A）", 1);
        _amb_grad.addItem (u8"渐变：上 A → 下 B（垂直）", 2);
        _amb_grad.addItem (u8"渐变：左 A → 右 B（水平）", 3);
        _amb_grad.setSelectedId (august::ui::Theme::Ambience().gradient + 1,
                                  juce::dontSendNotification);
        _amb_grad.onChange = [this] { CommitAmbience(); };
        addAndMakeVisible (_amb_grad);

        _amb_a_lbl.setText (u8"目标色 A（点击色块可调）", juce::dontSendNotification);
        _amb_b_lbl.setText (u8"目标色 B（渐变终点）", juce::dontSendNotification);
        _amb_a_hex.setText ("#" + august::ui::Theme::Ambience().colour_a.toDisplayString (false),
                            juce::dontSendNotification);
        _amb_b_hex.setText ("#" + august::ui::Theme::Ambience().colour_b.toDisplayString (false),
                            juce::dontSendNotification);
        for (auto* l : { &_amb_a_hex, &_amb_b_hex })
        {
            l->setFont (juce::Font (august::ui::UiFontOptions (12.0f)));
            addAndMakeVisible (l);
        }
        for (auto* l : { &_amb_thresh_l, &_amb_max_l, &_amb_curve_l, &_amb_ease_l,
                         &_amb_a_lbl, &_amb_b_lbl })
        {
            l->setFont (juce::Font (august::ui::UiFontOptions (13.0f)));
            addAndMakeVisible (l);
        }
        _amb_thresh_l.setText (u8"触发阈值（模式 1）", juce::dontSendNotification);
        _amb_max_l.setText (u8"最高响度（模式 2）", juce::dontSendNotification);
        _amb_curve_l.setText (u8"衰减曲线（>1 更晚变色）", juce::dontSendNotification);
        _amb_ease_l.setText (u8"回落缓动", juce::dontSendNotification);

        _amb_a = std::make_unique<ColourSwatch> (august::ui::Theme::Ambience().colour_a);
        _amb_a->OnColourPicked = [this] (juce::Colour c)
        {
            august::ui::Theme::Ambience().colour_a = c;
            _amb_a->SetColourValue (c);
            _amb_a_hex.setText ("#" + c.toDisplayString (false), juce::dontSendNotification);
            CommitAmbience();
        };
        addAndMakeVisible (*_amb_a);

        _amb_b = std::make_unique<ColourSwatch> (august::ui::Theme::Ambience().colour_b);
        _amb_b->OnColourPicked = [this] (juce::Colour c)
        {
            august::ui::Theme::Ambience().colour_b = c;
            _amb_b->SetColourValue (c);
            _amb_b_hex.setText ("#" + c.toDisplayString (false), juce::dontSendNotification);
            CommitAmbience();
        };
        addAndMakeVisible (*_amb_b);

        _amb_hint.setText (u8"",
                           juce::dontSendNotification);
        _amb_hint.setFont (juce::Font (august::ui::UiFontOptions (12.0f)));
        addAndMakeVisible (_amb_hint);

        // 把"阈值/曲线到底在干什么"画出来。
        addAndMakeVisible (_preview);

        setSize (640, GetPreferredHeight());
    }

    int GetPreferredHeight() const
    {
        const int slots = august::ui::Theme::GetSlotCount();
        return 12 + 24 + 6 + 26 + 22 + 10 + slots * kRowHeight
               + 18 + 24 + 8 + 24 + 6 + 26 + 6 + 26 + 6 + kPreviewHeight + 8
               + (26 + 6) * 4
               + 26 + 10 + (26 + 6) * 2 + 8 + 40 + 16;
    }

    //==========================================================================
    // （用户："左侧设置窗口的文字因为背景没正常变而看不清"）★ 真因：
    // 本页原来**没有 paint()**，背景全靠 TabbedComponent 的 tab 背景色 ——
    // 那是 addTab 时（窗口构造那一刻）传进去的常量，换预设后不会更新。
    // 于是切到浅灰预设：Label 按新 LookAndFeel 变成深色字，底色却还是旧的深色，
    // 文字直接消失。自己用当前主题铺底，问题根除。
    //==========================================================================
    void paint (juce::Graphics& g) override
    {
        g.fillAll (august::ui::Theme::Current().panel_bg);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (16, 12);

        _sec_look.setBounds (area.removeFromTop (24));
        area.removeFromTop (6);
        _preset.setBounds (area.removeFromTop (26).removeFromLeft (260));
        area.removeFromTop (4);
        _hint.setBounds (area.removeFromTop (22));
        area.removeFromTop (10);

        for (int i = 0; i < _swatches.size(); ++i)
        {
            auto row = area.removeFromTop (kRowHeight);
            _slot_names[i]->setBounds (row.removeFromLeft (kLabelWidth));
            _swatches[i]->setBounds (row.removeFromLeft (54).reduced (0, 4));
            row.removeFromLeft (8);
            _hex_labels[i]->setBounds (row.removeFromLeft (90));
        }

        area.removeFromTop (18);
        _sec_amb.setBounds (area.removeFromTop (24));
        area.removeFromTop (8);
        _amb_on.setBounds (area.removeFromTop (24));
        area.removeFromTop (6);
        {
            auto row = area.removeFromTop (26);
            _amb_band_lbl.setBounds (row.removeFromLeft (kLabelWidth));
            _amb_band.setBounds (row.removeFromLeft (320));
        }
        area.removeFromTop (6);
        _amb_mode.setBounds (area.removeFromTop (26).removeFromLeft (320));
        area.removeFromTop (8);

        // 预览图放在模式下面：先看到"怎么映射"，再调参数。
        _preview.setBounds (area.removeFromTop (kPreviewHeight).removeFromLeft (420));
        area.removeFromTop (10);

        auto slider_row = [&area] (juce::Label& label, juce::Slider& slider)
        {
            auto row = area.removeFromTop (26);
            label.setBounds (row.removeFromLeft (kLabelWidth));
            slider.setBounds (row.removeFromLeft (280));
            area.removeFromTop (6);
        };
        slider_row (_amb_thresh_l, _amb_thresh);
        slider_row (_amb_max_l, _amb_max);
        slider_row (_amb_curve_l, _amb_curve);
        slider_row (_amb_ease_l, _amb_ease);

        _amb_grad.setBounds (area.removeFromTop (26).removeFromLeft (320));
        area.removeFromTop (10);

        {
            auto row = area.removeFromTop (26);
            _amb_a_lbl.setBounds (row.removeFromLeft (kLabelWidth));
            _amb_a->setBounds (row.removeFromLeft (54).reduced (0, 4));
            row.removeFromLeft (8);
            _amb_a_hex.setBounds (row.removeFromLeft (90));
            area.removeFromTop (6);
        }
        {
            auto row = area.removeFromTop (26);
            _amb_b_lbl.setBounds (row.removeFromLeft (kLabelWidth));
            _amb_b->setBounds (row.removeFromLeft (54).reduced (0, 4));
            row.removeFromLeft (8);
            _amb_b_hex.setBounds (row.removeFromLeft (90));
            area.removeFromTop (6);
        }

        area.removeFromTop (8);
        _amb_hint.setBounds (area.removeFromTop (40));
    }

private:
    static void setup_slider (juce::Slider& s, double lo, double hi, double step)
    {
        s.setSliderStyle (juce::Slider::LinearHorizontal);
        s.setTextBoxStyle (juce::Slider::TextBoxRight, false, 78, 20);
        s.setRange (lo, hi, step);
    }

    void RefreshSwatches()
    {
        const auto& base = august::ui::Theme::Base();
        for (int i = 0; i < _swatches.size(); ++i)
        {
            const auto slot = august::ui::Theme::SlotAt (i);
            const auto c = august::ui::Theme::GetSlotColour (base, slot);
            _swatches[i]->SetColourValue (c);
            _hex_labels[i]->setText ("#" + c.toDisplayString (false),
                                     juce::dontSendNotification);
        }
        _preset.setSelectedId (august::ui::Theme::GetCurrentIndex() + 1,
                               juce::dontSendNotification);
    }

    void CommitAmbience()
    {
        auto& a = august::ui::Theme::Ambience();
        a.enabled = _amb_on.getToggleState();
        a.mode = juce::jmax (0, _amb_mode.getSelectedId() - 1);
        a.threshold_db = (float) _amb_thresh.getValue();
        a.max_db = (float) _amb_max.getValue();
        a.curve_exp = (float) _amb_curve.getValue();
        a.ease_ms = (int) _amb_ease.getValue();
        a.gradient = juce::jmax (0, _amb_grad.getSelectedId() - 1);
        a.band = juce::jmax (0, _amb_band.getSelectedId() - 1);
        august::ui::Theme::SaveAmbience();   // 内部会 NotifyChanged
    }

    static constexpr int kRowHeight = 26;
    static constexpr int kLabelWidth = 190;
    static constexpr int kPreviewHeight = 116;

    juce::Label _sec_look, _hint;
    juce::ComboBox _preset;
    juce::OwnedArray<juce::Label> _slot_names, _hex_labels;
    juce::OwnedArray<ColourSwatch> _swatches;

    juce::Label _sec_amb, _amb_hint;
    juce::ToggleButton _amb_on;
    juce::ComboBox _amb_mode, _amb_grad, _amb_band;
    juce::Label _amb_band_lbl, _amb_a_hex, _amb_b_hex;
    juce::Label _amb_thresh_l, _amb_max_l, _amb_curve_l, _amb_ease_l;
    juce::Slider _amb_thresh, _amb_max, _amb_curve, _amb_ease;
    juce::Label _amb_a_lbl, _amb_b_lbl;
    std::unique_ptr<ColourSwatch> _amb_a, _amb_b;
    AmbiencePreview _preview;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ThemePanel)
};

//==============================================================================
// MCP 栏目（原来在「查看」菜单里的「MCP 说明 / MCP 接入配置」搬到这里）。
//==============================================================================
class McpPanel final : public juce::Component
{
public:
    McpPanel (std::function<juce::String()> make_config,
              std::function<void()> open_manual,
              std::function<void()> apply_settings)
        : _make_config (std::move (make_config)),
          _open_manual (std::move (open_manual)),
          _apply_settings (std::move (apply_settings))
    {
        auto label_setup = [] (juce::Label& l, const juce::String& text, float size, bool bold = false)
        {
            l.setText (text, juce::dontSendNotification);
            l.setFont (juce::Font (juce::FontOptions (size, bold ? juce::Font::bold : juce::Font::plain)));
            l.setJustificationType (juce::Justification::centredLeft);
            august::ui::Theme::BindLabelTextColour (l, ! bold);
        };
        label_setup (_title, juce::String (u8"MCP · 本机 AI 工具服务"), 16.0f, true);
        label_setup (_status, {}, 13.0f);
        label_setup (_port_label, juce::String (u8"TCP 端口"), 13.0f);
        label_setup (_hint, juce::String (u8"开启后本机 AI 可读写当前工程（改动可撤销）。"), 12.0f);
        label_setup (_feedback, {}, 12.0f);
        addAndMakeVisible (_title);
        addAndMakeVisible (_status);
        addAndMakeVisible (_port_label);
        addAndMakeVisible (_hint);
        addAndMakeVisible (_feedback);

        _enable.setButtonText (juce::String (u8"启用本机 MCP 服务（127.0.0.1）"));
        _enable.setToggleState (august::GetMcpEnabledSetting(), juce::dontSendNotification);
        _enable.onClick = [this] { Commit(); };
        addAndMakeVisible (_enable);

        _port.setText (juce::String (august::GetMcpPortSetting()), juce::dontSendNotification);
        _port.setJustification (juce::Justification::centred);
        august::ui::Theme::BindColour (_port, juce::TextEditor::textColourId,
                                       august::ui::ThemeSlot::text);
        _port.onReturnKey = [this] { Commit(); };
        _port.onFocusLost = [this]
        {
            _port.setText (juce::String (august::GetMcpPortSetting()), juce::dontSendNotification);
        };
        addAndMakeVisible (_port);

        _copy.setButtonText (juce::String (u8"复制配置"));
        _copy.setTooltip (juce::String (u8"复制可直接粘到 MCP 客户端的 stdio 配置"));
        _copy.onClick = [this]
        {
            const auto config = _make_config != nullptr ? _make_config() : juce::String();
            if (config.isNotEmpty())
            {
                juce::SystemClipboard::copyTextToClipboard (config);
                _feedback.setText (juce::String (u8"配置已复制到剪贴板"), juce::dontSendNotification);
            }
            else
                _feedback.setText (juce::String (u8"当前没有可用的配置"), juce::dontSendNotification);
        };
        addAndMakeVisible (_copy);

        _manual.setButtonText (juce::String (u8"MCP 说明"));
        _manual.onClick = [this]
        {
            if (_open_manual != nullptr)
                _open_manual();
        };
        addAndMakeVisible (_manual);
        RefreshStatus();
    }

    void paint (juce::Graphics& g) override { g.fillAll (kBg()); }

    void resized() override
    {
        auto area = getLocalBounds().reduced (20, 16);
        _title.setBounds (area.removeFromTop (30));
        area.removeFromTop (8);
        _status.setBounds (area.removeFromTop (26));
        area.removeFromTop (12);
        _enable.setBounds (area.removeFromTop (30).removeFromLeft (juce::jmin (420, area.getWidth())));
        area.removeFromTop (8);
        auto row = area.removeFromTop (30);
        _port_label.setBounds (row.removeFromLeft (100));
        _port.setBounds (row.removeFromLeft (100).reduced (0, 2));
        area.removeFromTop (14);
        if (area.getWidth() < 300)
        {
            _copy.setBounds (area.removeFromTop (30).withTrimmedRight (juce::jmax (0, area.getWidth() - 140)));
            area.removeFromTop (6);
            _manual.setBounds (area.removeFromTop (30).withTrimmedRight (juce::jmax (0, area.getWidth() - 140)));
        }
        else
        {
            auto btn = area.removeFromTop (32);
            _copy.setBounds (btn.removeFromLeft (140));
            btn.removeFromLeft (10);
            _manual.setBounds (btn.removeFromLeft (130));
        }
        area.removeFromTop (10);
        _hint.setBounds (area.removeFromTop (24));
        _feedback.setBounds (area.removeFromTop (24));
    }

private:
    void Commit()
    {
        august::SetMcpEnabledSetting (_enable.getToggleState());
        august::SetMcpPortSetting (_port.getText().getIntValue());
        _port.setText (juce::String (august::GetMcpPortSetting()), juce::dontSendNotification);
        if (_apply_settings != nullptr)
            _apply_settings();
        RefreshStatus();
        _feedback.setText (juce::String (u8"已保存并生效"), juce::dontSendNotification);
    }
    void RefreshStatus()
    {
        _status.setText (juce::String (u8"当前状态：")
                             + (august::GetMcpEnabledSetting() ? juce::String (u8"已启动")
                                                               : juce::String (u8"未启动"))
                             + juce::String (u8"  ·  127.0.0.1:")
                             + juce::String (august::GetMcpPortSetting()),
                         juce::dontSendNotification);
    }

    juce::Label _title, _status, _port_label, _hint, _feedback;
    juce::ToggleButton _enable;
    juce::TextEditor _port;
    juce::TextButton _copy, _manual;
    std::function<juce::String()> _make_config;
    std::function<void()> _open_manual;
    std::function<void()> _apply_settings;
};

//==============================================================================
// （用户："让设置可以改浏览器布局"）：
// 「布局」栏目 —— 布局预设一键切换 / 命名布局方案保存·切换·删除 /
// 浏览器区域增删改名·改停靠边·调顺序·横纵排布 / 每个工具的默认位置 / 恢复默认。
// 改动即时生效并记住；放在 Viewport 里，窄区域/矮窗口都能滚。
//==============================================================================
class LayoutPanel final : public juce::Component,
                          private juce::AsyncUpdater
{
public:
    explicit LayoutPanel (BrowserLayoutCallbacks cb) : _cb (std::move (cb))
    {
        StyleLabel (_preset_title, juce::String (u8"布局预设"), true);
        addAndMakeVisible (_preset_title);
        if (_cb.list_presets)
        {
            for (const auto& p : _cb.list_presets())
            {
                auto b = std::make_unique<juce::TextButton>();
                b->setButtonText (p.title);
                const auto id = p.id;
                b->onClick = [this, id]
                {
                    if (_cb.apply_preset)
                        _cb.apply_preset (id);
                    triggerRefresh();
                };
                addAndMakeVisible (*b);
                _preset_btns.push_back (std::move (b));
            }
        }

        // ---- 我的布局方案 ----
        StyleLabel (_scheme_title, juce::String (u8"我的布局方案"), true);
        addAndMakeVisible (_scheme_title);
        _scheme_name.setFont (juce::Font (august::ui::UiFontOptions (12.0f, juce::Font::plain)));
        _scheme_name.setTextToShowWhenEmpty (juce::String (u8"输入方案名称"),
                                             august::ui::Theme::Current().dim_text);
        august::ui::Theme::BindColour (_scheme_name, juce::TextEditor::backgroundColourId,
                                       august::ui::ThemeSlot::control_bg);
        august::ui::Theme::BindColour (_scheme_name, juce::TextEditor::outlineColourId,
                                       august::ui::ThemeSlot::grid_line);
        august::ui::Theme::BindColour (_scheme_name, juce::TextEditor::textColourId,
                                       august::ui::ThemeSlot::text);
        addAndMakeVisible (_scheme_name);
        _scheme_save.setButtonText (juce::String (u8"保存当前为方案"));
        _scheme_save.onClick = [this] { SaveSchemeFromEditor(); };
        addAndMakeVisible (_scheme_save);
        _scheme_combo.setTextWhenNothingSelected (juce::String (u8"选择已保存的方案"));
        _scheme_combo.onChange = [this]
        {
            if (_scheme_combo.getSelectedId() > 0)
                _selected_scheme = _scheme_combo.getText();
        };
        addAndMakeVisible (_scheme_combo);
        _scheme_apply.setButtonText (juce::String (u8"应用"));
        _scheme_apply.onClick = [this] { ApplySelectedScheme(); };
        addAndMakeVisible (_scheme_apply);
        _scheme_delete.setButtonText (juce::String (u8"删除"));
        _scheme_delete.onClick = [this] { DeleteSelectedScheme(); };
        addAndMakeVisible (_scheme_delete);

        // ---- 浏览器区域 ----
        // 区域优先级（顶底优先 / 左右优先）。
        StyleLabel (_priority_label, juce::String (u8"区域优先级"), false);
        addAndMakeVisible (_priority_label);
        _priority_combo.addItem (juce::String (u8"顶底优先（顶/底通栏）"), 1);
        _priority_combo.addItem (juce::String (u8"左右优先（左右通高）"), 2);
        _priority_combo.setSelectedId (1, juce::dontSendNotification);
        _priority_combo.onChange = [this]
        {
            if (_cb.set_sides_first)
                _cb.set_sides_first (_priority_combo.getSelectedId() == 2);
        };
        addAndMakeVisible (_priority_combo);

        StyleLabel (_browser_title, juce::String (u8"浏览器区域"), true);
        addAndMakeVisible (_browser_title);
        _browser_add.setButtonText (juce::String (u8"+ 新建浏览器"));
        _browser_add.onClick = [this] { DoAddBrowser ({}, "right", false); };
        addAndMakeVisible (_browser_add);
        // 精简设置界面 —— 去掉冗长说明小字。

        // ---- 工具默认位置 ----
        StyleLabel (_tool_title, juce::String (u8"工具默认位置"), true);
        addAndMakeVisible (_tool_title);

        _reset.setButtonText (juce::String (u8"恢复默认布局"));
        _reset.onClick = [this]
        {
            if (_cb.reset_layout)
                _cb.reset_layout();
            RefreshFromCallbacks();
        };
        addAndMakeVisible (_reset);

        RefreshFromCallbacks();
    }

    ~LayoutPanel() override
    {
        cancelPendingUpdate();
    }

    int GetPreferredHeight() const
    {
        int h = 12;
        h += 24 + 4;                                   // 预设标题
        const int pn = (int) _preset_btns.size();
        const int pool = 3;
        const int rows = (pn + pool - 1) / pool;
        if (rows > 0)
            h += rows * 28 + (rows - 1) * 6;
        h += 10 + 28 + 12;                             // 区域优先级
        h += 24 + 4 + 28 + 4 + 28;                     // 方案：标题 + 输入行 + 选择行
        h += 14;
        h += 24 + 4;                                   // 浏览器标题
        const int bn = (int) _browser_rows.size();
        if (bn > 0)
            h += bn * 56 + (bn - 1) * 6;
        h += 6 + 28;                                   // 新建按钮
        h += 14;
        h += 24 + 4;                                   // 工具标题
        h += (int) _tool_combos.size() * 32;
        h += 12 + 32;                                  // 恢复默认布局
        h += 12;
        return h;
    }

    // 探针：区域方向 + 工具归属（旧格式保持兼容：left=v,bottom=h,...|type=comboId）。
    juce::String DebugSummary() const
    {
        juce::String out;
        for (size_t i = 0; i < _browser_rows.size(); ++i)
            out << (i ? "," : "") << _browser_rows[i].id << "="
                << (_browser_rows[i].dir != nullptr && _browser_rows[i].dir->getSelectedId() == 2
                        ? "h" : "v");
        out << "|";
        for (size_t i = 0; i < _tool_combos.size(); ++i)
            out << (i ? "," : "") << _tool_types[i] << "=" << _tool_combos[i]->getSelectedId();
        return out;
    }

    juce::String DebugBrowserSummary() const
    {
        juce::String out;
        for (size_t i = 0; i < _browser_rows.size(); ++i)
        {
            const auto& r = _browser_rows[i];
            if (i)
                out << ";";
            out << r.id << "|" << (r.name != nullptr ? r.name->getText() : juce::String())
                << "|" << (r.dock != nullptr ? IdToDock (r.dock->getSelectedId()) : juce::String())
                << "|" << ((r.dir != nullptr && r.dir->getSelectedId() == 2) ? "h" : "v");
        }
        return out;
    }

    juce::String DebugSchemeSummary() const
    {
        juce::StringArray arr;
        for (const auto& n : _scheme_names)
            arr.add (n);
        return arr.joinIntoString (",");
    }

    void RefreshFromCallbacks()
    {
        _infos.clear();
        if (_cb.list_browsers)
            _infos = _cb.list_browsers();
        RebuildBrowserRows();
        RebuildToolRows();
        RebuildSchemeCombo();
        if (_cb.get_sides_first)
            _priority_combo.setSelectedId (_cb.get_sides_first() ? 2 : 1,
                                           juce::dontSendNotification);
        const int want_h = GetPreferredHeight();
        if (getHeight() != want_h || getWidth() < 200)
            setSize (juce::jmax (200, getWidth()), want_h);
        resized();
        repaint();
    }

    void SetRegionHorizontal (int idx, bool horizontal)
    {
        if (idx >= 0 && idx < (int) _browser_rows.size())
            if (auto* c = _browser_rows[(size_t) idx].dir.get())
                c->setSelectedId (horizontal ? 2 : 1, juce::sendNotification);
    }
    void SetToolHome (const juce::String& type, int home_id)
    {
        for (size_t i = 0; i < _tool_types.size(); ++i)
            if (_tool_types[i] == type)
            {
                if (_tool_combos[i]->indexOfItemId (home_id) >= 0)
                    _tool_combos[i]->setSelectedId (home_id, juce::sendNotification);
                return;
            }
    }
    void SetToolHomeString (const juce::String& type, const juce::String& home)
    {
        const int code = HomeToCode (home);
        if (code > 0)
            SetToolHome (type, code);
    }
    void ClickReset()
    {
        if (_reset.onClick)
            _reset.onClick();
    }
    void DebugAddBrowser (const juce::String& title, const juce::String& dock, bool horizontal)
    {
        DoAddBrowser (title, dock, horizontal);
    }
    void DebugRemoveBrowser (const juce::String& id)
    {
        if (_cb.remove_browser)
            _cb.remove_browser (id);
        triggerRefresh();
    }
    void DebugRenameBrowser (const juce::String& id, const juce::String& title)
    {
        for (auto& r : _browser_rows)
            if (r.id == id)
            {
                if (r.name != nullptr)
                    r.name->setText (title, false);
                break;
            }
        if (_cb.rename_browser)
            _cb.rename_browser (id, title);
    }
    void DebugSetBrowserDock (const juce::String& id, const juce::String& dock)
    {
        const int code = DockToId (dock);
        if (code <= 0)
            return;
        for (auto& r : _browser_rows)
            if (r.id == id)
            {
                if (r.dock != nullptr && r.dock->isEnabled())
                    r.dock->setSelectedId (code, juce::sendNotification);
                return;
            }
    }
    void DebugMoveBrowser (const juce::String& id, int delta)
    {
        if (_cb.move_browser)
            _cb.move_browser (id, delta);
        triggerRefresh();
    }
    void DebugApplyPreset (const juce::String& id)
    {
        if (_cb.apply_preset)
            _cb.apply_preset (id);
        triggerRefresh();
    }
    void DebugSaveScheme (const juce::String& name)
    {
        _scheme_name.setText (name, false);
        SaveSchemeFromEditor();
    }
    void DebugApplyScheme (const juce::String& name)
    {
        SelectSchemeByName (name);
        ApplySelectedScheme();
    }
    void DebugDeleteScheme (const juce::String& name)
    {
        SelectSchemeByName (name);
        DeleteSelectedScheme();
    }
    void DebugSetSidesFirst (bool sides_first)
    {
        _priority_combo.setSelectedId (sides_first ? 2 : 1, juce::sendNotification);
    }
    bool DebugIsSidesFirst() const { return _priority_combo.getSelectedId() == 2; }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (august::ui::Theme::Current().panel_bg);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (14, 12);

        _preset_title.setBounds (area.removeFromTop (24));
        area.removeFromTop (4);
        LayoutPresetButtons (area);
        area.removeFromTop (10);
        {
            auto row = area.removeFromTop (28);
            _priority_label.setBounds (row.removeFromLeft (juce::jlimit (64, 104, row.getWidth() / 3)));
            _priority_combo.setBounds (row.reduced (2, 2));
        }
        area.removeFromTop (12);

        _scheme_title.setBounds (area.removeFromTop (24));
        area.removeFromTop (4);
        {
            auto row = area.removeFromTop (28);
            _scheme_save.setBounds (row.removeFromRight (juce::jmin (116, juce::jmax (60, row.getWidth() / 2))));
            row.removeFromRight (6);
            _scheme_name.setBounds (row);
        }
        area.removeFromTop (4);
        {
            auto row = area.removeFromTop (28);
            _scheme_apply.setBounds (row.removeFromRight (52));
            row.removeFromRight (6);
            _scheme_delete.setBounds (row.removeFromRight (48));
            row.removeFromRight (6);
            _scheme_combo.setBounds (row);
        }
        area.removeFromTop (14);

        _browser_title.setBounds (area.removeFromTop (24));
        area.removeFromTop (4);
        for (size_t i = 0; i < _browser_rows.size(); ++i)
        {
            auto& row = _browser_rows[i];
            auto box = area.removeFromTop (56);
            auto line1 = box.removeFromTop (26);
            box.removeFromTop (4);
            auto line2 = box;

            if (row.del->isVisible())
                row.del->setBounds (line1.removeFromRight (46));
            else
                line1.removeFromRight (16);
            line1.removeFromRight (4);
            row.down->setBounds (line1.removeFromRight (22));
            line1.removeFromRight (3);
            row.up->setBounds (line1.removeFromRight (22));
            line1.removeFromRight (5);
            row.name->setBounds (line1);

            const int gap = 6;
            const int half = juce::jmax (60, (line2.getWidth() - gap) / 2);
            row.dock->setBounds (line2.removeFromLeft (half));
            line2.removeFromLeft (gap);
            row.dir->setBounds (line2);
            if (i + 1 < _browser_rows.size())
                area.removeFromTop (6);
        }
        area.removeFromTop (6);
        {
            auto row = area.removeFromTop (28);
            _browser_add.setBounds (row.removeFromLeft (juce::jmin (row.getWidth(), 124)));
        }
        area.removeFromTop (14);

        _tool_title.setBounds (area.removeFromTop (24));
        area.removeFromTop (4);
        for (size_t i = 0; i < _tool_combos.size(); ++i)
        {
            auto row = area.removeFromTop (28);
            const int lw = juce::jlimit (64, 104, row.getWidth() / 3);
            _tool_labels[i]->setBounds (row.removeFromLeft (lw));
            _tool_combos[i]->setBounds (row.reduced (2, 2));
            area.removeFromTop (4);
        }
        area.removeFromTop (12);
        _reset.setBounds (area.removeFromTop (32).removeFromLeft (
            juce::jmin (164, juce::jmax (80, area.getWidth()))));
    }

private:
    struct BrowserRow
    {
        juce::String id, title;
        bool is_center = false;
        std::unique_ptr<juce::TextEditor> name;
        std::unique_ptr<juce::ComboBox> dock, dir;
        std::unique_ptr<juce::TextButton> up, down, del;
    };

    static void StyleLabel (juce::Label& l, const juce::String& text, bool heading)
    {
        l.setText (text, juce::dontSendNotification);
        l.setJustificationType (juce::Justification::centredLeft);
        l.setFont (juce::Font (august::ui::UiFontOptions (
            heading ? 14.0f : 12.0f, heading ? juce::Font::bold : juce::Font::plain)));
        august::ui::Theme::BindLabelTextColour (l, false);
    }

    static int DockToId (const juce::String& dock)
    {
        return dock == "left" ? 1 : dock == "bottom" ? 2 : dock == "right" ? 3
             : dock == "top" ? 4 : dock == "center" ? 5 : 0;
    }
    static juce::String IdToDock (int id)
    {
        return id == 1 ? "left" : id == 2 ? "bottom" : id == 3 ? "right"
             : id == 4 ? "top" : id == 5 ? "center" : juce::String();
    }

    // 工具下拉项编号：沿用旧编号（左=1 底=2 右=3 中=4 独立窗口=5），自建浏览器从 6 起。
    static int BrowserCode (const std::vector<august::BrowserLayoutInfo>& infos, int idx)
    {
        const auto& id = infos[(size_t) idx].id;
        if (id == "left") return 1;
        if (id == "bottom") return 2;
        if (id == "right") return 3;
        if (id == "center") return 4;
        int custom = 0;
        for (int i = 0; i < idx; ++i)
        {
            const auto& oid = infos[(size_t) i].id;
            if (oid != "left" && oid != "bottom" && oid != "right" && oid != "center")
                ++custom;
        }
        return 6 + custom;
    }
    static void FillToolCombo (juce::ComboBox& combo,
                               const std::vector<august::BrowserLayoutInfo>& infos)
    {
        combo.clear (juce::dontSendNotification);
        for (int i = 0; i < (int) infos.size(); ++i)
            combo.addItem (infos[(size_t) i].title, BrowserCode (infos, i));
        combo.addItem (juce::String (u8"独立窗口"), 5);
    }
    int HomeToCode (const juce::String& home) const
    {
        if (home == "float")
            return 5;
        for (int i = 0; i < (int) _infos.size(); ++i)
            if (_infos[(size_t) i].id == home)
                return BrowserCode (_infos, i);
        for (int i = 0; i < (int) _infos.size(); ++i)
            if (_infos[(size_t) i].id == "center")
                return BrowserCode (_infos, i);
        return _infos.empty() ? 0 : BrowserCode (_infos, 0);
    }
    juce::String CodeToHome (int code) const
    {
        if (code == 5)
            return "float";
        for (int i = 0; i < (int) _infos.size(); ++i)
            if (BrowserCode (_infos, i) == code)
                return _infos[(size_t) i].id;
        return {};
    }

    void triggerRefresh() { triggerAsyncUpdate(); }
    void handleAsyncUpdate() override { RefreshFromCallbacks(); }

    void LayoutPresetButtons (juce::Rectangle<int>& area)
    {
        const int n = (int) _preset_btns.size();
        if (n <= 0)
            return;
        const int per_row = 3, gap = 6;
        int idx = 0;
        while (idx < n)
        {
            auto row = area.removeFromTop (28);
            const int count = juce::jmin (per_row, n - idx);
            const int w = juce::jmax (20, (row.getWidth() - (count - 1) * gap) / count);
            for (int k = 0; k < count; ++k)
            {
                _preset_btns[(size_t) idx]->setBounds (row.removeFromLeft (w));
                if (k + 1 < count)
                    row.removeFromLeft (gap);
                ++idx;
            }
            if (idx < n)
                area.removeFromTop (gap);
        }
    }

    void RebuildBrowserRows()
    {
        _browser_rows.clear();
        for (size_t i = 0; i < _infos.size(); ++i)
        {
            const auto info = _infos[i];
            BrowserRow row;
            row.id = info.id;
            row.title = info.title;
            row.is_center = (info.dock == "center" || info.id == "center");

            row.name = std::make_unique<juce::TextEditor>();
            row.name->setFont (juce::Font (august::ui::UiFontOptions (12.0f, juce::Font::plain)));
            row.name->setText (info.title, false);
            row.name->setMultiLine (false);
            row.name->setReturnKeyStartsNewLine (false);
            august::ui::Theme::BindColour (*row.name, juce::TextEditor::backgroundColourId,
                                           august::ui::ThemeSlot::control_bg);
            august::ui::Theme::BindColour (*row.name, juce::TextEditor::outlineColourId,
                                           august::ui::ThemeSlot::grid_line);
            august::ui::Theme::BindColour (*row.name, juce::TextEditor::textColourId,
                                           august::ui::ThemeSlot::text);
            const auto id_copy = row.id;
            const auto title_copy = info.title;
            juce::Component::SafePointer<juce::TextEditor> safe_ed (row.name.get());
            auto commit = [this, id_copy, title_copy, safe_ed]()
            {
                auto* ed = safe_ed.getComponent();
                if (ed == nullptr)
                    return;
                const auto t = ed->getText().trim();
                if (t.isEmpty())
                {
                    ed->setText (title_copy, false);
                    return;
                }
                if (t == title_copy)
                    return;
                if (_cb.rename_browser)
                    _cb.rename_browser (id_copy, t);
            };
            row.name->onFocusLost = commit;
            row.name->onReturnKey = [commit] { commit(); };
            addAndMakeVisible (*row.name);

            row.del = std::make_unique<juce::TextButton> (juce::String (u8"删除"));
            row.del->setEnabled (info.can_delete);
            // 中央区域永远保留：不显示删除按钮（免得点了没反应）。
            row.del->setVisible (info.can_delete);
            if (info.can_delete)
            {
                row.del->onClick = [this, id_copy]
                {
                    if (_cb.remove_browser)
                        _cb.remove_browser (id_copy);
                    triggerRefresh();
                };
            }
            addChildComponent (*row.del);

            row.up = std::make_unique<juce::TextButton> (juce::String (u8"↑"));
            row.down = std::make_unique<juce::TextButton> (juce::String (u8"↓"));
            row.up->setEnabled (i > 0);
            row.down->setEnabled (i + 1 < _infos.size());
            row.up->onClick = [this, id_copy]
            {
                if (_cb.move_browser)
                    _cb.move_browser (id_copy, -1);
                triggerRefresh();
            };
            row.down->onClick = [this, id_copy]
            {
                if (_cb.move_browser)
                    _cb.move_browser (id_copy, 1);
                triggerRefresh();
            };
            addAndMakeVisible (*row.up);
            addAndMakeVisible (*row.down);

            row.dock = std::make_unique<juce::ComboBox>();
            if (row.is_center)
            {
                row.dock->addItem (juce::String (u8"中央"), 5);
                row.dock->setSelectedId (5, juce::dontSendNotification);
                row.dock->setEnabled (false);
            }
            else
            {
                row.dock->addItem (juce::String (u8"左侧"), 1);
                row.dock->addItem (juce::String (u8"底部"), 2);
                row.dock->addItem (juce::String (u8"右侧"), 3);
                row.dock->addItem (juce::String (u8"顶部"), 4);
                row.dock->setSelectedId (DockToId (info.dock), juce::dontSendNotification);
                const auto id_c = row.id;
                row.dock->onChange = [this, id_c, raw = row.dock.get()]
                {
                    if (_cb.set_browser_dock && raw != nullptr)
                        _cb.set_browser_dock (id_c, IdToDock (raw->getSelectedId()));
                };
            }
            addAndMakeVisible (*row.dock);

            row.dir = std::make_unique<juce::ComboBox>();
            row.dir->addItem (juce::String (u8"纵向排列"), 1);
            row.dir->addItem (juce::String (u8"横向排列"), 2);
            row.dir->setSelectedId (info.horizontal ? 2 : 1, juce::dontSendNotification);
            const auto id_d = row.id;
            row.dir->onChange = [this, id_d, raw = row.dir.get()]
            {
                if (_cb.set_browser_horizontal && raw != nullptr)
                    _cb.set_browser_horizontal (id_d, raw->getSelectedId() == 2);
            };
            addAndMakeVisible (*row.dir);

            _browser_rows.push_back (std::move (row));
        }
    }

    void RebuildToolRows()
    {
        _tool_types.clear();
        _tool_labels.clear();
        _tool_combos.clear();
        if (! _cb.list_tools)
            return;
        for (const auto& t : _cb.list_tools())
        {
            auto label = std::make_unique<juce::Label>();
            StyleLabel (*label, t.title, false);
            addAndMakeVisible (*label);
            auto combo = std::make_unique<juce::ComboBox>();
            FillToolCombo (*combo, _infos);
            const auto cur = _cb.get_home ? _cb.get_home (t.type) : t.home;
            const int code = HomeToCode (cur);
            if (code > 0)
                combo->setSelectedId (code, juce::dontSendNotification);
            const auto type = t.type;
            combo->onChange = [this, raw = combo.get(), type]
            {
                if (_cb.set_home && raw != nullptr)
                {
                    const auto home = CodeToHome (raw->getSelectedId());
                    if (home.isNotEmpty())
                        _cb.set_home (type, home);
                }
            };
            addAndMakeVisible (*combo);
            _tool_types.push_back (t.type);
            _tool_labels.push_back (std::move (label));
            _tool_combos.push_back (std::move (combo));
        }
    }

    void RebuildSchemeCombo()
    {
        _scheme_names.clear();
        if (_cb.list_schemes)
            _scheme_names = _cb.list_schemes();
        _scheme_combo.clear (juce::dontSendNotification);
        int sel = 0;
        for (size_t i = 0; i < _scheme_names.size(); ++i)
        {
            const int id = (int) i + 1;
            _scheme_combo.addItem (_scheme_names[i], id);
            if (_scheme_names[i] == _selected_scheme)
                sel = id;
        }
        if (sel > 0)
            _scheme_combo.setSelectedId (sel, juce::dontSendNotification);
        else
        {
            _scheme_combo.setSelectedId (0, juce::dontSendNotification);
            _selected_scheme.clear();
        }
    }

    void DoAddBrowser (const juce::String& title, const juce::String& dock, bool horizontal)
    {
        if (_cb.add_browser)
            _cb.add_browser (title, dock, horizontal);
        RefreshFromCallbacks();
    }
    void SaveSchemeFromEditor()
    {
        const auto name = _scheme_name.getText().trim();
        if (name.isEmpty() || ! _cb.save_scheme)
            return;
        _cb.save_scheme (name);
        _selected_scheme = name;
        _scheme_name.clear();
        RefreshFromCallbacks();
    }
    void SelectSchemeByName (const juce::String& name)
    {
        for (size_t i = 0; i < _scheme_names.size(); ++i)
            if (_scheme_names[i] == name)
            {
                _scheme_combo.setSelectedId ((int) i + 1, juce::sendNotification);
                _selected_scheme = name;
                return;
            }
    }
    void ApplySelectedScheme()
    {
        const auto name = _scheme_combo.getText();
        if (name.isEmpty() || ! _cb.apply_scheme)
            return;
        _selected_scheme = name;
        _cb.apply_scheme (name);
        RefreshFromCallbacks();
    }
    void DeleteSelectedScheme()
    {
        const auto name = _scheme_combo.getText();
        if (name.isEmpty() || ! _cb.delete_scheme)
            return;
        _cb.delete_scheme (name);
        _selected_scheme.clear();
        RefreshFromCallbacks();
    }

    BrowserLayoutCallbacks _cb;
    std::vector<august::BrowserLayoutInfo> _infos;
    juce::Label _preset_title, _scheme_title, _browser_title, _tool_title, _browser_hint;
    juce::Label _priority_label;
    juce::ComboBox _priority_combo;
    std::vector<std::unique_ptr<juce::TextButton>> _preset_btns;
    juce::TextEditor _scheme_name;
    juce::TextButton _scheme_save, _scheme_apply, _scheme_delete;
    juce::ComboBox _scheme_combo;
    std::vector<juce::String> _scheme_names;
    juce::String _selected_scheme;
    std::vector<BrowserRow> _browser_rows;
    juce::TextButton _browser_add;
    std::vector<juce::String> _tool_types;
    std::vector<std::unique_ptr<juce::Label>> _tool_labels;
    std::vector<std::unique_ptr<juce::ComboBox>> _tool_combos;
    juce::TextButton _reset;
};

//==============================================================================
// 设置「插件」栏目 —— 自定义插件扫描路径的添加 / 删除 / 重新扫描。
// 标准 VST3 / CLAP 目录仍然始终自动扫描，这里只管用户额外添加的目录。
//==============================================================================
class PluginPanel final : public juce::Component,
                          public juce::ListBoxModel
{
public:
    explicit PluginPanel (std::function<void()> rescan)
        : _rescan (std::move (rescan))
    {
        _title.setText (juce::String (u8"插件扫描路径"), juce::dontSendNotification);
        _title.setFont (juce::Font (august::ui::UiFontOptions (16.0f, juce::Font::bold)));
        august::ui::Theme::BindLabelTextColour (_title, false);
        addAndMakeVisible (_title);

        _hint.setText (juce::String (u8"标准 VST3 / CLAP 目录始终自动扫描；这里管理额外添加的目录（也可在插件库里添加）。"),
                            juce::dontSendNotification);
        _hint.setFont (juce::Font (august::ui::UiFontOptions (12.0f)));
        august::ui::Theme::BindLabelTextColour (_hint, true);
        addAndMakeVisible (_hint);

        _list.setModel (this);
        _list.setRowHeight (28);
        _list.setMultipleSelectionEnabled (true);
        _list.setOutlineThickness (1);
        addAndMakeVisible (_list);

        _add.setButtonText (juce::String (u8"添加目录…"));
        _add.onClick = [this] { AddDirs(); };
        addAndMakeVisible (_add);
        _remove.setButtonText (juce::String (u8"删除选中"));
        _remove.onClick = [this] { RemoveSelected(); };
        addAndMakeVisible (_remove);
        _rescan_button.setButtonText (juce::String (u8"重新扫描插件库"));
        _rescan_button.onClick = [this]
        {
            if (_rescan != nullptr)
            {
                _rescan();
                _status.setText (juce::String (u8"已请求重新扫描插件库…"), juce::dontSendNotification);
            }
            else
                _status.setText (juce::String (u8"打开「插件库」标签页后点「重新扫描」。"), juce::dontSendNotification);
        };
        addAndMakeVisible (_rescan_button);

        _status.setFont (juce::Font (august::ui::UiFontOptions (12.0f)));
        august::ui::Theme::BindLabelTextColour (_status, true);
        addAndMakeVisible (_status);
        Reload();
    }

    void paint (juce::Graphics& g) override { g.fillAll (kBg()); }

    void resized() override
    {
        auto area = getLocalBounds().reduced (20, 16);
        _title.setBounds (area.removeFromTop (30));
        _hint.setBounds (area.removeFromTop (22));
        area.removeFromTop (8);
        _status.setBounds (area.removeFromBottom (22));
        area.removeFromBottom (6);
        auto btn = area.removeFromBottom (32);
        const int bw = juce::jmin (130, juce::jmax (84, (btn.getWidth() - 20) / 3));
        _add.setBounds (btn.removeFromLeft (bw));
        btn.removeFromLeft (8);
        _remove.setBounds (btn.removeFromLeft (bw));
        btn.removeFromLeft (8);
        _rescan_button.setBounds (btn.removeFromLeft (juce::jmin (160, btn.getWidth())));
        area.removeFromBottom (8);
        _list.setBounds (area);
    }

    int getNumRows() override { return (int) _dirs.size(); }

    void paintListBoxItem (int row, juce::Graphics& g, int width, int height,
                           bool row_is_selected) override
    {
        if (row < 0 || row >= (int) _dirs.size())
            return;
        if (row_is_selected)
            g.fillAll (august::ui::Theme::Current().selection);
        const auto& d = _dirs[(size_t) row];
        const bool exists = juce::File (d).isDirectory();
        g.setFont (juce::Font (august::ui::UiFontOptions (13.0f)));
        g.setColour (row_is_selected ? august::ui::Theme::ReadableTextOn (
                                           august::ui::Theme::Current().selection)
                                     : (exists ? kText() : kDim()));
        g.drawText (d + (exists ? juce::String() : juce::String (u8"  （目录不存在）")),
                    juce::Rectangle<int> (8, 0, width - 16, height),
                    juce::Justification::centredLeft, true);
    }

private:
    void Reload()
    {
        _dirs.clear();
        for (const auto& line : juce::StringArray::fromLines (august::GetPluginSearchPathsSetting()))
        {
            const auto t = line.trim();
            if (t.isNotEmpty())
                _dirs.push_back (t);
        }
        _list.updateContent();
        _list.repaint();
        RefreshStatus();
    }

    void SaveDirs()
    {
        juce::StringArray lines;
        for (const auto& d : _dirs)
            lines.add (d);
        august::SetPluginSearchPathsSetting (lines.joinIntoString ("\n"));
        if (_rescan != nullptr)
            _rescan();
    }

    void RefreshStatus()
    {
        _status.setText (juce::String (u8"当前自定义扫描目录：")
                             + juce::String ((int) _dirs.size()) + juce::String (u8" 个"),
                         juce::dontSendNotification);
    }

    void AddDirs()
    {
        const auto start = juce::File::getSpecialLocation (juce::File::userHomeDirectory);
        _chooser = std::make_unique<juce::FileChooser> (
            juce::String (u8"选择要扫描的 VST3 / CLAP 目录（可多选）"), start);
        _chooser->launchAsync (
            juce::FileBrowserComponent::openMode
                | juce::FileBrowserComponent::canSelectDirectories
                | juce::FileBrowserComponent::canSelectMultipleItems,
            [safe = juce::Component::SafePointer<PluginPanel> (this)] (const juce::FileChooser& fc)
            {
                auto* self = safe.getComponent();
                if (self == nullptr)
                    return;
                const auto results = fc.getResults();
                self->_chooser.reset();
                bool added = false;
                for (const auto& r : results)
                {
                    if (! r.isDirectory())
                        continue;
                    const auto path = r.getFullPathName();
                    bool exists = false;
                    for (const auto& d : self->_dirs)
                        if (d.equalsIgnoreCase (path))
                            exists = true;
                    if (! exists)
                    {
                        self->_dirs.push_back (path);
                        added = true;
                    }
                }
                if (added)
                {
                    self->SaveDirs();
                    self->Reload();
                    self->_status.setText (juce::String (u8"已添加，正在重新扫描插件库…"), juce::dontSendNotification);
                }
            });
    }

    void RemoveSelected()
    {
        auto rows = _list.getSelectedRows();
        if (rows.isEmpty())
        {
            _status.setText (juce::String (u8"先在列表里选中要删除的目录"), juce::dontSendNotification);
            return;
        }
        for (int i = rows.size() - 1; i >= 0; --i)
        {
            const int row = rows[i];
            if (row >= 0 && row < (int) _dirs.size())
                _dirs.erase (_dirs.begin() + row);
        }
        SaveDirs();
        Reload();
        _status.setText (juce::String (u8"已删除，正在重新扫描插件库…"), juce::dontSendNotification);
    }

    juce::Label _title, _hint, _status;
    juce::ListBox _list { "plugin_scan_dirs", this };
    juce::TextButton _add, _remove, _rescan_button;
    std::vector<juce::String> _dirs;
    std::unique_ptr<juce::FileChooser> _chooser;
    std::function<void()> _rescan;
};

//==============================================================================
// 内容容器（两个栏目）
//==============================================================================
class SettingsContent final : public juce::Component
{
public:
    SettingsContent (AudioEngine& engine, ProjectModel& model,
                     std::function<juce::String()> make_mcp_config,
                     std::function<void()> open_mcp_manual,
                     std::function<void()> apply_mcp_settings,
                     BrowserLayoutCallbacks layout,
                     std::function<void()> rescan_plugins = {})
    {
        addAndMakeVisible (_manual_button);   // 「书」→ 说明书 §12
        _tabs.setTabBarDepth (30);
        _basic = new BasicPanel (engine, model);
        _midi = new MidiPanel (engine, model);

        // （用户 24）：常规页装进 Viewport，窗口矮了能纵向滚动。
        // Viewport 拥有 BasicPanel（setViewedComponent 第二参 true），
        // 再把 Viewport 交给 Tab 管理（addTab 末参 true = tab 负责删除 Viewport），
        // 所有权链是闭合的，不会泄漏也不会双重 delete。
        auto* basic_viewport = new juce::Viewport();
        basic_viewport->setViewedComponent (_basic, true);
        basic_viewport->setScrollBarsShown (true, true);
        basic_viewport->setScrollBarThickness (10);
        _basic_viewport = basic_viewport;
        _tabs.addTab (juce::String (u8"常规"), august::ui::Theme::Current().panel_bg,
                      basic_viewport, true);

        // 栏目重新排序 —— 常规 / 界面 / 主题 / MIDI 设备 /
        // 插件 / 布局 / MCP（“界面”紧跟“常规”，插件路径单独一栏）。
        _tabs.addTab (juce::String (u8"界面"), august::ui::Theme::Current().panel_bg,
                      new InterfacePanel(), true);

        _theme_panel = new ThemePanel();
        auto* theme_viewport = new juce::Viewport();
        theme_viewport->setViewedComponent (_theme_panel, true);
        theme_viewport->setScrollBarsShown (true, true);
        theme_viewport->setScrollBarThickness (10);
        _theme_viewport = theme_viewport;
        _tabs.addTab (juce::String (u8"主题"), august::ui::Theme::Current().panel_bg,
                      theme_viewport, true);

        _tabs.addTab (juce::String (u8"MIDI 设备"), august::ui::Theme::Current().panel_bg,
                      _midi, true);

        _plugin_panel = new PluginPanel (std::move (rescan_plugins));
        _tabs.addTab (juce::String (u8"插件"), august::ui::Theme::Current().panel_bg,
                      _plugin_panel, true);

        _layout_panel = new LayoutPanel (std::move (layout));
        auto* layout_viewport = new juce::Viewport();
        layout_viewport->setViewedComponent (_layout_panel, true);
        layout_viewport->setScrollBarsShown (true, true);
        layout_viewport->setScrollBarThickness (10);
        _layout_viewport = layout_viewport;
        _tabs.addTab (juce::String (u8"布局"), august::ui::Theme::Current().panel_bg,
                      layout_viewport, true);

        _tabs.addTab (juce::String (u8"MCP"), august::ui::Theme::Current().panel_bg,
                      new McpPanel (std::move (make_mcp_config), std::move (open_mcp_manual),
                                    std::move (apply_mcp_settings)), true);
        addAndMakeVisible (_tabs);
        // 切主题时栏目条颜色无条件重算（不再依赖是否走到 lookAndFeelChanged）。
        august::ui::Theme::BindRefresh (*this, [this] { RefreshTabColours(); });
    }

    // 换主题时 TabbedComponent 的 tab 背景色也要跟着刷
    //（addTab 传进去的是构造时的颜色，之后不会自动更新）。
    void lookAndFeelChanged() override
    {
        RefreshTabColours();
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (august::ui::Theme::Current().panel_bg);
    }

    void RefreshTabColours()
    {
        const auto bg = august::ui::Theme::Current().panel_bg;
        for (int i = 0; i < _tabs.getNumTabs(); ++i)
            _tabs.setTabBackgroundColour (i, bg);
        repaint();
    }

    void resized() override
    {
        RefreshTabColours();
        _tabs.setBounds (getLocalBounds());
        // 内容宽度跟随视口（布局前 getMaximumVisibleWidth() 可能是负数，
        // 夹一个下限 400，见项目硬约束"布局前算出来的尺寸全是病态的"）。
        if (_basic_viewport != nullptr && _basic != nullptr)
        {
            const int w = juce::jmax (360, _basic_viewport->getMaximumVisibleWidth());
            _basic->setSize (w, kBasicPanelContentHeight);
        }
        if (_theme_viewport != nullptr && _theme_panel != nullptr)
        {
            const int w = juce::jmax (520, _theme_viewport->getMaximumVisibleWidth());
            _theme_panel->setSize (w, _theme_panel->GetPreferredHeight());
        }
        if (_layout_viewport != nullptr && _layout_panel != nullptr)
        {
            const int w = juce::jmax (210, _layout_viewport->getMaximumVisibleWidth());
            _layout_panel->setSize (w, _layout_panel->GetPreferredHeight());
        }
    }

    juce::String GetLayoutSummary() const
    {
        return _layout_panel != nullptr ? _layout_panel->DebugSummary() : juce::String();
    }
    void DebugSetRegionHorizontal (int idx, bool horizontal)
    {
        if (_layout_panel != nullptr)
            _layout_panel->SetRegionHorizontal (idx, horizontal);
    }
    void DebugSetToolHome (const juce::String& type, int home_id)
    {
        if (_layout_panel != nullptr)
            _layout_panel->SetToolHome (type, home_id);
    }
    void DebugSetToolHomeString (const juce::String& type, const juce::String& home)
    {
        if (_layout_panel != nullptr)
            _layout_panel->SetToolHomeString (type, home);
    }
    void DebugClickResetLayout()
    {
        if (_layout_panel != nullptr)
            _layout_panel->ClickReset();
    }
    juce::String DebugBrowserSummary() const
    {
        return _layout_panel != nullptr ? _layout_panel->DebugBrowserSummary() : juce::String();
    }
    void DebugAddBrowser (const juce::String& title, const juce::String& dock, bool horizontal)
    {
        if (_layout_panel != nullptr)
            _layout_panel->DebugAddBrowser (title, dock, horizontal);
    }
    void DebugRemoveBrowser (const juce::String& id)
    {
        if (_layout_panel != nullptr)
            _layout_panel->DebugRemoveBrowser (id);
    }
    void DebugRenameBrowser (const juce::String& id, const juce::String& title)
    {
        if (_layout_panel != nullptr)
            _layout_panel->DebugRenameBrowser (id, title);
    }
    void DebugSetBrowserDock (const juce::String& id, const juce::String& dock)
    {
        if (_layout_panel != nullptr)
            _layout_panel->DebugSetBrowserDock (id, dock);
    }
    void DebugMoveBrowser (const juce::String& id, int delta)
    {
        if (_layout_panel != nullptr)
            _layout_panel->DebugMoveBrowser (id, delta);
    }
    void DebugApplyPreset (const juce::String& id)
    {
        if (_layout_panel != nullptr)
            _layout_panel->DebugApplyPreset (id);
    }
    juce::String DebugSchemeSummary() const
    {
        return _layout_panel != nullptr ? _layout_panel->DebugSchemeSummary() : juce::String();
    }
    void DebugSaveScheme (const juce::String& name)
    {
        if (_layout_panel != nullptr)
            _layout_panel->DebugSaveScheme (name);
    }
    void DebugApplyScheme (const juce::String& name)
    {
        if (_layout_panel != nullptr)
            _layout_panel->DebugApplyScheme (name);
    }
    void DebugDeleteScheme (const juce::String& name)
    {
        if (_layout_panel != nullptr)
            _layout_panel->DebugDeleteScheme (name);
    }
    // 区域优先级。
    void DebugSetLayoutSidesFirst (bool sf)
    {
        if (_layout_panel != nullptr)
            _layout_panel->DebugSetSidesFirst (sf);
    }
    bool DebugLayoutSidesFirst() const
    {
        return _layout_panel != nullptr && _layout_panel->DebugIsSidesFirst();
    }

    void RefreshAll()
    {
        if (_midi != nullptr)
            _midi->RefreshDevices();
        if (_layout_panel != nullptr)
            _layout_panel->RefreshFromCallbacks();
    }

    // （截图探针）：把「主题」栏滚到指定位置（色块在页面下半部）。
    void ScrollTheme (int y)
    {
        if (_theme_viewport != nullptr)
            _theme_viewport->setViewPosition (0, y);
    }

    // （截图探针）：切栏目。
    void SelectTab (int index)
    {
        _tabs.setCurrentTabIndex (juce::jlimit (0, _tabs.getNumTabs() - 1, index));
        resized();
    }

private:
    juce::TabbedComponent _tabs { juce::TabbedButtonBar::TabsAtTop };
    august::ui::ManualButton _manual_button { juce::String (u8"12. 设置"), true };
    BasicPanel* _basic = nullptr;
    MidiPanel* _midi = nullptr;
    ThemePanel* _theme_panel = nullptr;          // 由 _theme_viewport 持有
    juce::Viewport* _basic_viewport = nullptr;   // 由 _tabs 持有（不 delete）
    juce::Viewport* _theme_viewport = nullptr;
    LayoutPanel* _layout_panel = nullptr;        // 由 _layout_viewport 持有
    PluginPanel* _plugin_panel = nullptr;        // 插件扫描路径栏目
    juce::Viewport* _layout_viewport = nullptr;
};

//==============================================================================
// 窗口
//==============================================================================
SettingsWindow::SettingsWindow (AudioEngine& engine, ProjectModel& model,
                                std::function<void()> on_closed,
                                std::function<juce::String()> make_mcp_config,
                                std::function<void()> open_mcp_manual,
                                std::function<void()> apply_mcp_settings,
                                BrowserLayoutCallbacks layout,
                                std::function<void()> rescan_plugins)
    : juce::DocumentWindow (juce::String (u8"设置 · August"), august::ui::Theme::GetWindowBackground(),
                            // 与其它工具窗统一（原来只有关闭按钮，
                            // 设置项一多就只能靠拖边框找高度）。
                            juce::DocumentWindow::allButtons),
      _on_closed (std::move (on_closed))
{
    setUsingNativeTitleBar (false);   // 统一深色自绘标题栏
    auto* content = new SettingsContent (engine, model, std::move (make_mcp_config),
                                         std::move (open_mcp_manual),
                                         std::move (apply_mcp_settings),
                                         std::move (layout),
                                         std::move (rescan_plugins));
    _content = content;
    setContentOwned (content, true);
    setResizable (true, false);
    setResizeLimits (600, 520, 1000, 900);
    setVisible (true);
}

SettingsWindow::~SettingsWindow() = default;

void SettingsWindow::DebugSelectTab (int index)
{
    if (_content != nullptr)
        _content->SelectTab (index);
}

void SettingsWindow::DebugScrollTheme (int y)
{
    if (_content != nullptr)
        _content->ScrollTheme (y);
}

juce::String SettingsWindow::DebugLayoutSummary() const
{
    return _content != nullptr ? _content->GetLayoutSummary() : juce::String();
}

void SettingsWindow::DebugSetLayoutOrientation (int region_index, bool horizontal)
{
    if (_content != nullptr)
        _content->DebugSetRegionHorizontal (region_index, horizontal);
}

void SettingsWindow::DebugSetLayoutToolHome (const juce::String& type, int home_id)
{
    if (_content != nullptr)
        _content->DebugSetToolHome (type, home_id);
}

void SettingsWindow::DebugSetLayoutToolHomeString (const juce::String& type, const juce::String& home)
{
    if (_content != nullptr)
        _content->DebugSetToolHomeString (type, home);
}

void SettingsWindow::DebugClickResetLayout()
{
    if (_content != nullptr)
        _content->DebugClickResetLayout();
}

juce::String SettingsWindow::DebugBrowserSummary() const
{
    return _content != nullptr ? _content->DebugBrowserSummary() : juce::String();
}
void SettingsWindow::DebugAddBrowser (const juce::String& title, const juce::String& dock, bool horizontal)
{
    if (_content != nullptr)
        _content->DebugAddBrowser (title, dock, horizontal);
}
void SettingsWindow::DebugRemoveBrowser (const juce::String& id)
{
    if (_content != nullptr)
        _content->DebugRemoveBrowser (id);
}
void SettingsWindow::DebugRenameBrowser (const juce::String& id, const juce::String& title)
{
    if (_content != nullptr)
        _content->DebugRenameBrowser (id, title);
}
void SettingsWindow::DebugSetBrowserDock (const juce::String& id, const juce::String& dock)
{
    if (_content != nullptr)
        _content->DebugSetBrowserDock (id, dock);
}
void SettingsWindow::DebugMoveBrowser (const juce::String& id, int delta)
{
    if (_content != nullptr)
        _content->DebugMoveBrowser (id, delta);
}
void SettingsWindow::DebugSetLayoutSidesFirst (bool sides_first)
{
    if (_content != nullptr)
        _content->DebugSetLayoutSidesFirst (sides_first);
}
bool SettingsWindow::DebugLayoutSidesFirst() const
{
    return _content != nullptr && _content->DebugLayoutSidesFirst();
}

void SettingsWindow::DebugApplyPreset (const juce::String& preset_id)
{
    if (_content != nullptr)
        _content->DebugApplyPreset (preset_id);
}
juce::String SettingsWindow::DebugSchemeSummary() const
{
    return _content != nullptr ? _content->DebugSchemeSummary() : juce::String();
}
void SettingsWindow::DebugSaveScheme (const juce::String& name)
{
    if (_content != nullptr)
        _content->DebugSaveScheme (name);
}
void SettingsWindow::DebugApplyScheme (const juce::String& name)
{
    if (_content != nullptr)
        _content->DebugApplyScheme (name);
}
void SettingsWindow::DebugDeleteScheme (const juce::String& name)
{
    if (_content != nullptr)
        _content->DebugDeleteScheme (name);
}

void SettingsWindow::RefreshFromEngine()
{
    if (_content != nullptr)
        _content->RefreshAll();
}

void SettingsWindow::closeButtonPressed()
{
    // 与其他窗口一致：延迟销毁（绝不在窗口自身回调里 delete 自己）。
    if (_on_closed)
        juce::MessageManager::callAsync ([on_closed = _on_closed] { on_closed(); });
}

} // namespace august
