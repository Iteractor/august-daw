#include "TransportBar.h"
#include "Theme.h"   // 第 107 轮：分组头/按钮配色细分

// 第 54 轮：控件宽度从 resized() 内部提升为文件级 —— 构造里注册可折叠组的
// 子控件时也要用同一组数字（两处各写一遍必然对不上）。
namespace {
constexpr int kLabelWidth = 40;
constexpr int kBpmWidth = 64;
constexpr int kUnitWidth = 36;
constexpr int kSigNumWidth = 54;
constexpr int kSigDenWidth = 54;
constexpr int kGap = 6;
constexpr int kPlayWidth = 84;
constexpr int kRecordWidth = 60;          // 第 34 轮：录音按钮
constexpr int kCaptureMidiWidth = 76;      // 第 103 轮 e：MIDI 捕获按钮
constexpr int kSaveLoadWidth = 56;
constexpr int kExportWidth = 60;
constexpr int kWaveWidth = 56;
constexpr int kGroupsWidth = 60;
constexpr int kMixerOverviewWidth = 60;   // 第 104 轮：混音台
constexpr int kMacrosWidth = 46;           // 第 112 轮：宏
constexpr int kFilesWidth = 52;
constexpr int kMidiInWidth = 74;          // 第 26 轮
constexpr int kMetronomeWidth = 64;       // 第 26 轮
constexpr int kSettingsWidth = 52;        // 第 33 轮
constexpr int kKeyboardWidth = 96;        // 第 39 轮
constexpr int kAutomationWriteWidth = 92; // 第 47 轮
constexpr int kTapWidth = 46;             // 第 51 轮
constexpr int kManualWidth = 88;          // 第 55/66 轮：使用说明（常驻）
constexpr int kAiWidth = 88;              // 第 66 轮：AI 助手（常驻）
constexpr int kMcpWidth = 64;             // 第 65 轮：MCP 服务入口（第 83 轮起归「文件」组）
constexpr int kUndoWidth = 52;            // 第 83 轮 A3：撤销
constexpr int kRedoWidth = 52;            // 第 83 轮 A3：重做
constexpr int kCutWidth = 52;             // 第 93 轮：片段切割模式
constexpr int kPositionWidth = 96;        // 第 83 轮 A16：播放头读数
} // namespace
#include "AppLog.h"

namespace {
// 第 84 轮⑤：设置里的 MCP 区块已删除，「MCP」按钮不再是"打开设置里的那一块"，
// 而是**直接打开** docs/MCP使用说明.md。定位规则与 ManualWindow 一致：
// 先按 exe 所在目录一路向上找 docs/（exe 在 build/... 下，docs 在工程根），
// 再退回"相对当前工作目录"的开发期写法。
juce::File FindMcpDocFile()
{
    const juce::String kName = juce::String (u8"MCP使用说明.md");

    juce::File dir = juce::File::getSpecialLocation (juce::File::currentExecutableFile)
                         .getParentDirectory();
    for (int level = 0; level < 8; ++level)
    {
        if (dir.getFullPathName().isEmpty() || dir.isRoot())
            break;
        const auto candidate = dir.getChildFile ("docs").getChildFile (kName);
        if (candidate.existsAsFile())
            return candidate;
        dir = dir.getParentDirectory();
    }

    for (const auto& rel : { juce::String ("docs/") + kName,
                             juce::String ("../docs/") + kName,
                             juce::String ("../../docs/") + kName })
    {
        const auto f = juce::File::getCurrentWorkingDirectory().getChildFile (rel);
        if (f.existsAsFile())
            return f;
    }
    return {};
}
} // namespace

namespace august {

TransportBar::TransportBar(ProjectModel& model)
    : _model (model)
{
    // 第 15 轮（用户问题 4）：界面统一为中文标签、扁平配色；
    // 播放键作为主操作单独强调。
    _bpm_label.setText (u8"速度", juce::dontSendNotification);
    _bpm_label.setJustificationType (juce::Justification::centredRight);
    august::ui::Theme::BindColour (_bpm_label, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    addAndMakeVisible (_bpm_label);

    _bpm_editor.setText (juce::String (_model.GetBpm()), juce::dontSendNotification);
    _bpm_editor.setInputFilter (new juce::TextEditor::LengthAndCharacterRestriction (5, "0123456789."), true);
    _bpm_editor.setJustification (juce::Justification::centred);
    // 第 171 轮：BPM 输入框以前没绑定主题色，浅色主题下字/底都偏白（对比度极低）。
    august::ui::Theme::BindColour (_bpm_editor, juce::TextEditor::backgroundColourId,
                                   august::ui::ThemeSlot::control_bg);
    august::ui::Theme::BindColour (_bpm_editor, juce::TextEditor::textColourId,
                                   august::ui::ThemeSlot::text);
    august::ui::Theme::BindColour (_bpm_editor, juce::TextEditor::outlineColourId,
                                   august::ui::ThemeSlot::grid_line);
    august::ui::Theme::BindColour (_bpm_editor, juce::TextEditor::focusedOutlineColourId,
                                   august::ui::ThemeSlot::accent);
    _bpm_editor.addListener (this);
    _bpm_editor.setTooltip (u8"Ctrl+拖到自动化片段上可绑定速度自动化");
    addAndMakeVisible (_bpm_editor);

    // 第 9 轮 P2-6：Ctrl+按住 BPM / 拍号控件 = 开始自动化目标拖拽。
    _bpm_editor.addMouseListener (this, true);

    // 第 51 轮（Tap Tempo）：点一下记一次，间隔换算成 BPM 直接写进工程速度。
    _tap_button.setButtonText ("TAP");
    _tap_button.setTooltip (u8"Tap Tempo"
                            u8"（隔 >3 秒重新开始数）");
    _tap_button.onClick = [this]
    {
        const double now_ms = (double) juce::Time::getMillisecondCounter();
        const double bpm = _tap_collector.Tap (now_ms);
        if (bpm > 0.0 && OnTapTempo)
            OnTapTempo (bpm);
    };
    addAndMakeVisible (_tap_button);
    _time_sig_num.addMouseListener (this, true);
    _time_sig_den.addMouseListener (this, true);

    _bpm_unit.setText ("BPM", juce::dontSendNotification);
    _bpm_unit.setJustificationType (juce::Justification::centredLeft);
    august::ui::Theme::BindColour (_bpm_unit, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    addAndMakeVisible (_bpm_unit);

    _time_sig_label.setText (u8"拍号", juce::dontSendNotification);
    _time_sig_label.setJustificationType (juce::Justification::centredRight);
    august::ui::Theme::BindColour (_time_sig_label, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    addAndMakeVisible (_time_sig_label);

    // 第 175 轮（用户："拍号分子要直接输入，最高要支持127"）：
    // 分子从 1..16 的下拉改成可直接输入的数字框，范围 1–127。
    _time_sig_num.setText (juce::String (_model.GetTimeSigNum()), false);
    _time_sig_num.setInputFilter (new juce::TextEditor::LengthAndCharacterRestriction (3, "0123456789"), true);
    _time_sig_num.setJustification (juce::Justification::centred);
    august::ui::Theme::BindColour (_time_sig_num, juce::TextEditor::backgroundColourId,
                                   august::ui::ThemeSlot::control_bg);
    august::ui::Theme::BindColour (_time_sig_num, juce::TextEditor::textColourId,
                                   august::ui::ThemeSlot::text);
    august::ui::Theme::BindColour (_time_sig_num, juce::TextEditor::outlineColourId,
                                   august::ui::ThemeSlot::grid_line);
    august::ui::Theme::BindColour (_time_sig_num, juce::TextEditor::focusedOutlineColourId,
                                   august::ui::ThemeSlot::accent);
    _time_sig_num.onReturnKey = [this]
    {
        ApplyTimeSigNumFromEditor();
        _time_sig_num.giveAwayKeyboardFocus();
    };
    _time_sig_num.onFocusLost = [this] { ApplyTimeSigNumFromEditor(); };
    _time_sig_num.onEscapeKey = [this]
    {
        const auto& point = _model.GetTempoMap().At (_model.GetPlayheadBeats());
        _time_sig_num.setText (juce::String (point.num), false);
        _time_sig_num.giveAwayKeyboardFocus();
    };
    _time_sig_num.setTooltip (juce::String (u8"拍号分子（1–127）；直接输入后回车"));
    addAndMakeVisible (_time_sig_num);

    _time_sig_separator.setText ("/", juce::dontSendNotification);
    _time_sig_separator.setJustificationType (juce::Justification::centred);
    august::ui::Theme::BindColour (_time_sig_separator, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    addAndMakeVisible (_time_sig_separator);

    static const int kDenominators[] = { 2, 4, 8, 16 };
    for (int den : kDenominators)
        _time_sig_den.addItem (juce::String (den), den);
    _time_sig_den.setSelectedId (_model.GetTimeSigDen(), juce::dontSendNotification);
    _time_sig_den.addListener (this);
    addAndMakeVisible (_time_sig_den);

    // 第 83 轮 A16：播放头读数。点击 Label 在「分:秒.毫秒」/「小节.拍」间切换。
    _position_format_bars = august::GetPlayheadFormatBarsSetting();
    _position_label.setJustificationType (juce::Justification::centred);
    august::ui::Theme::BindColour (_position_label, juce::Label::textColourId, august::ui::ThemeSlot::text);
    august::ui::Theme::BindColour (_position_label, juce::Label::backgroundColourId, august::ui::ThemeSlot::control_bg);
    _position_label.setTooltip (juce::String (u8"播放头位置"));
    _position_label.addMouseListener (this, true);
    _position_format_button.setButtonText (juce::String (
        _position_format_bars ? u8"小节" : u8"时间"));
    _position_format_button.setTooltip (juce::String (u8"显示格式"));
    _position_format_button.onClick = [this] { TogglePositionFormat(); };
    addAndMakeVisible (_position_format_button);
    // 第 107 轮：**不再** setEditable —— Label 的编辑器会 enterModalState，顶栏里
    // 进了模态就出不来（读数永久冻结，用户看到的就是"时间不能改了"）。
    // 单击由 mouseDown 调 ShowPositionEditor() 自建输入框。
    addAndMakeVisible (_position_label);
    RefreshPositionLabel();

    _play_button.setButtonText (u8"播放");
    _play_button.setClickingTogglesState (true);
    _play_button.setTooltip (u8"播放/停止（空格）");
    august::ui::Theme::BindColour (_play_button, juce::TextButton::buttonColourId, august::ui::ThemeSlot::control_bg);
    august::ui::Theme::BindColour (_play_button, juce::TextButton::buttonOnColourId, august::ui::ThemeSlot::success);
    _play_button.addListener (this);
    addAndMakeVisible (_play_button);

    // 第 34 轮：录音按钮。语义 = "armed 轨在走带运行时采集 MIDI 输入并落成片段"。
    // 红 = 正在录；关闭即停止并落片段（引擎侧延迟一次音频块排空后执行）。
    _record_button.setButtonText (u8"录音");
    _record_button.setClickingTogglesState (true);
    // 第 103 轮 e：录音按钮同时是**拖动源** —— 拖到轨道头松开即指定录音目标。
    // addMouseListener(this,true) 让 TransportBar 收到按钮上的 down/drag/up。
    _record_button.addMouseListener (this, true);
    _record_button.setTooltip (juce::String (u8"录音：对**当前选中的**乐器轨录 MIDI、"
                            u8"音频轨录音频（可同时多轨 / 两类同录）"));
    august::ui::Theme::BindColour (_record_button, juce::TextButton::buttonColourId, august::ui::ThemeSlot::control_bg);
    august::ui::Theme::BindColour (_record_button, juce::TextButton::buttonOnColourId, august::ui::ThemeSlot::danger);
    _record_button.setWantsKeyboardFocus (false);
    _record_button.onClick = [this]
    {
        // 拖动结束后 JUCE 仍会给按钮补一次 click —— 吞掉，别误开录音。
        // 没有录音目标时点击不开始（按钮保持可拖，所以不能 setEnabled(false)）。
        if (! _record_target_ready)
        {
            _record_button.setToggleState (false, juce::dontSendNotification);
            _record_button.setTooltip (u8"还没有录音目标 —— 先把这个按钮拖到某条轨道头上");
            return;
        }
        if (OnRecordToggled)
            OnRecordToggled (_record_button.getToggleState());
    };
    addAndMakeVisible (_record_button);

    // 第 103 轮 e：MIDI 捕获 —— 不按录音键也在后台记最近演奏，事后一键回收。
    _capture_midi_button.setButtonText (u8"捕获 MIDI");
    _capture_midi_button.setTooltip (juce::String (u8"捕获最近演奏的 MIDI"));
    // 第 123 轮：与工具组里其它按钮同款主题色，不要专属蓝。
    _capture_midi_button.setWantsKeyboardFocus (false);
    _capture_midi_button.onClick = [this]
    {
        if (OnCaptureMidi)
            OnCaptureMidi();
    };
    // 第 103 轮 g：捕获 MIDI 按钮移进「工具」组（组内其它按钮同款：
    // 仍要 addAndMakeVisible —— ToolGroup::AddChild 只管可见性/布局）。
    addAndMakeVisible (_capture_midi_button);

    _save_button.setButtonText (u8"保存");
    _save_button.setTooltip (u8"保存工程为 .jhost");
    _save_button.onClick = [this] { if (OnSaveProject) OnSaveProject(); };
    addAndMakeVisible (_save_button);

    _load_button.setButtonText (u8"打开");
    _load_button.setTooltip (u8"加载 .jhost 工程");
    _load_button.onClick = [this] { if (OnLoadProject) OnLoadProject(); };
    addAndMakeVisible (_load_button);

    _export_button.setButtonText (u8"导出");
    _export_button.setTooltip (u8"导出整曲为 WAV / OGG");
    _export_button.onClick = [this] { if (OnExportProject) OnExportProject(); };
    addAndMakeVisible (_export_button);

    _wave_button.setButtonText (u8"波形");
    _wave_button.setTooltip (u8"主输出波形/频谱监视");
    _wave_button.onClick = [this] { if (OnShowWaveform) OnShowWaveform(); };
    addAndMakeVisible (_wave_button);

    _groups_button.setButtonText (u8"编组");
    _groups_button.setTooltip (u8"组管理器（组不是轨道）");
    _groups_button.onClick = [this] { if (OnOpenGroupManager) OnOpenGroupManager(); };
    addAndMakeVisible (_groups_button);

    // 第 104 轮（用户："做一个大的混音界面，在编辑里打开"）。
    _mixer_overview_button.setButtonText (u8"总览");
    _mixer_overview_button.setTooltip (u8"总览");
    _mixer_overview_button.onClick = [this] { if (OnOpenMixerOverview) OnOpenMixerOverview(); };
    addAndMakeVisible (_mixer_overview_button);

    // 第 112 轮（用户："加一个功能界面：宏"）。
    _macros_button.setButtonText (juce::String (u8"宏"));
    _macros_button.setTooltip (juce::String (u8"宏"));
    _macros_button.onClick = [this] { if (OnOpenMacros) OnOpenMacros(); };
    addAndMakeVisible (_macros_button);

    // 第 161 轮：操作清单面板。
    _history_button.setButtonText (juce::String (u8"清单"));
    _history_button.setTooltip (juce::String (u8"操作清单（本工程做过哪些动作，可跨重启查看）"));
    _history_button.onClick = [this] { if (OnOpenHistory) OnOpenHistory(); };
    addAndMakeVisible (_history_button);

    // 第 83 轮 A3：撤销 / 重做。
    // MainComponent 目前**没有** Ctrl+Z / Ctrl+Y 快捷键入口（见 keyPressed /
    // HandleSaveShortcut，只处理 Ctrl+S 系），按本轮约定不另造一套撤销实现 ——
    // 顶栏按钮先禁用，避免"点下去没反应"的假按钮；OnUndo / OnRedo 暂不注入。
    // 第 93 轮（用户第 1 项）：MainComponent 已注入 OnUndo / OnRedo 与 Ctrl+Z / Ctrl+Y，
    // 按钮的启用状态由 SetUndoRedoState() 跟随 `ProjectModel::CanUndo/CanRedo`。
    _undo_button.setButtonText (juce::String (u8"撤销"));
    _undo_button.setTooltip (juce::String (u8"撤销上一步（Ctrl+Z）"));
    _undo_button.setWantsKeyboardFocus (false);
    _undo_button.onClick = [this] { if (OnUndo) OnUndo(); };
    addAndMakeVisible (_undo_button);

    _redo_button.setButtonText (juce::String (u8"重做"));
    _redo_button.setTooltip (juce::String (u8"重做（Ctrl+Y）"));
    _redo_button.setWantsKeyboardFocus (false);
    _redo_button.onClick = [this] { if (OnRedo) OnRedo(); };
    addAndMakeVisible (_redo_button);
    SetUndoRedoState (false, false);

    //==========================================================================
    // 第 99 轮（用户："主界面的工具还是没有切开片段的工具"）：
    // 第 93 轮的批量脚本把 resized 里的 setBounds 和 SetClipCutToggleState 都写了，
    // 但**构造里的整块初始化丢失**（按钮从没 addAndMakeVisible、也没绑 onClick）——
    // 所以主界面上一直看不到切割。这里整块补回。
    //==========================================================================
    _cut_button.setButtonText (juce::String (u8"切割"));
    _cut_button.setTooltip (juce::String (u8"片段切割"));
    _cut_button.setWantsKeyboardFocus (false);
    _cut_button.setClickingTogglesState (true);
    // 第 102 轮（用户"不要给切割的边框变橙"）：去掉 toggle 时的橙色高亮。
    _cut_button.onClick = [this]
    {
        if (OnToggleClipCut)
            OnToggleClipCut (_cut_button.getToggleState());
    };
    addAndMakeVisible (_cut_button);

    // 第 22 轮：文件管理器（拖音频文件到音轨 / 拖 .vst3 到节点图）。
    _files_button.setButtonText (u8"文件");
    _files_button.setTooltip (u8"文件管理器");
    _files_button.onClick = [this] { if (OnOpenFileBrowser) OnOpenFileBrowser(); };
    addAndMakeVisible (_files_button);

    // 第 55 轮（用户要求"把说明书放到程序主界面"）：内嵌说明书窗口。
    // 第 66 轮（用户："使用说明还是无法打开"）：**移到常驻区**。
    //   真因：它原先属于可折叠的「工程」组，而组默认折叠 → ToolGroup 会把
    //   子控件 setVisible(false)，用户根本点不到；F1 又被电脑键盘钢琴占用
    //   （默认开启），于是"怎么都打不开"。
    _manual_button.setButtonText (u8"使用说明");
    _manual_button.setTooltip (u8"说明书"
                               u8"快捷键 Ctrl+H（任何时候）；未开启电脑键盘钢琴时 F1 也可以");
    _manual_button.setWantsKeyboardFocus (false);
    _manual_button.onClick = [this] { if (OnOpenManual) OnOpenManual(); };
    addAndMakeVisible (_manual_button);

    // 第 66 轮：AI 助手入口；第 83 轮 A3 起挪进「工具」组（常驻区只留使用说明）。
    _ai_button.setButtonText (u8"AI 助手");
    _ai_button.setTooltip (u8"和 AI 对话 / 指派任务：它可以直接改当前工程"
                           u8"（加轨道、写音符、调混音、导出），每一步都能 Ctrl+Z 撤回");
    _ai_button.setWantsKeyboardFocus (false);
    august::ui::Theme::BindEmphasisButton (_ai_button, august::ui::ThemeSlot::control_on);
    _ai_button.onClick = [this] { if (OnOpenAiChat) OnOpenAiChat(); };
    addAndMakeVisible (_ai_button);

    // 第 100 轮（用户）：「文件」组里的 MCP 按钮删除 —— MCP 使用说明归入
    // 「工具 → 使用说明」与 docs/MCP使用说明.md，不再单独占一个入口。

    // 第 33 轮：设置窗口（常规 / MIDI 设备两栏目）。
    _settings_button.setButtonText (u8"设置");
    _settings_button.setTooltip (u8"设置");
    _settings_button.setWantsKeyboardFocus (false);
    _settings_button.onClick = [this] { if (OnOpenSettings) OnOpenSettings(); };
    addAndMakeVisible (_settings_button);

    // 第 26 轮：MIDI 输入 / 节拍器开关。
    // 两个开关都 setWantsKeyboardFocus(false)：JUCE 的 Button 会用空格触发自己，
    // 抢了焦点之后空格就不再是"播放/停止"（与钢琴窗工具条同一类问题）。
    _midi_in_button.setButtonText (u8"MIDI输入");
    _midi_in_button.setTooltip (u8"打开 MIDI 输入设备；弹奏会送到当前选中的乐器轨");
    _midi_in_button.setClickingTogglesState (true);
    _midi_in_button.setWantsKeyboardFocus (false);
    _midi_in_button.onClick = [this]
    {
        if (OnToggleMidiInput)
            OnToggleMidiInput (_midi_in_button.getToggleState());
    };
    addAndMakeVisible (_midi_in_button);

    _metronome_button.setButtonText (u8"节拍器");
    _metronome_button.setTooltip (u8"播放时叠加节拍器 click（不进导出）");
    _metronome_button.setClickingTogglesState (true);
    _metronome_button.setWantsKeyboardFocus (false);
    _metronome_button.onClick = [this]
    {
        if (OnToggleMetronome)
            OnToggleMetronome (_metronome_button.getToggleState());
    };
    addAndMakeVisible (_metronome_button);

    // 第 39 轮（用户要求）：电脑键盘当钢琴键盘的开关。
    // 开着的时候：字母键弹音、F1/F2 换八度、空格 = 延音踏板、箭头 = 调制/弯音；
    // 关掉就完全回到原来的快捷键（空格 = 播放/停止）。
    _keyboard_button.setButtonText (u8"⌨ 键盘 C4");
    _keyboard_button.setTooltip (u8"键盘钢琴"
                                 u8"Shift = 重音 127；空格 = 延音踏板；"
                                 u8"↑↓ = 调制轮 CC1；←→ = 弯音）。开启时播放/停止用回车。");
    _keyboard_button.setClickingTogglesState (true);
    _keyboard_button.setWantsKeyboardFocus (false);
    _keyboard_button.onClick = [this]
    {
        if (OnToggleKeyboardPiano)
            OnToggleKeyboardPiano (_keyboard_button.getToggleState());
    };
    addAndMakeVisible (_keyboard_button);

    // 第 47 轮（用户要求"录制自动化"）：写自动化开关。
    // 操作：打开它 → 播放 → 动轨道头旋钮（已绑定到自动化目标）→ 曲线被写入。
    _automation_write_button.setButtonText (u8"● 写自动化");
    _automation_write_button.setTooltip (u8"打开后，播放时手动转动轨道头旋钮，"
                                          u8"会在当前拍位写入自动化控制点。");
    _automation_write_button.setClickingTogglesState (true);
    _automation_write_button.setWantsKeyboardFocus (false);
    _automation_write_button.onClick = [this]
    {
        if (OnToggleAutomationWrite)
            OnToggleAutomationWrite (_automation_write_button.getToggleState());
    };
    addAndMakeVisible (_automation_write_button);

    _model.OnModelChanged = [this]
    {
        UpdatePlayButtonText();
        // BPM 被改变（其他入口，如自动化求值/加载）时反馈到输入框（输入中不打扰）。
        if (! _bpm_editor.hasKeyboardFocus (true))
            _bpm_editor.setText (juce::String (_model.GetRenderBpm(), 1), juce::dontSendNotification);
    };

    //==========================================================================
    // 第 54 轮：三个可折叠组。展开状态从 AppSettings 读（持久化），
    // 点击头部 = 切换 + 写回设置。
    //==========================================================================
    auto init_group = [this] (august::ToolGroup& group, juce::TextButton& header,
                              const juce::String& name, const juce::String& display)
    {
        group.Init (&header, name, display, IsToolGroupExpanded (name));
        header.setWantsKeyboardFocus (false);
        august::ui::Theme::BindColour (header, juce::TextButton::buttonColourId, august::ui::ThemeSlot::control_bg);
        // 折叠时用户也看得见"这一组里有什么"（只靠一个"文件"字样太难猜）。
        juce::StringArray contents;
        for (const auto& e : group.GetContents())
            contents.add (e);
        header.setTooltip (juce::String (u8"点击展开/收起这一组（状态会记住）")
                           + juce::String (u8"组内：")
                           + contents.joinIntoString (juce::String (u8" / ")));
        header.onClick = [this, &group, &header, name]
        {
            const bool expanded = ! group.IsExpanded();
            group.SetExpanded (expanded, false);
            SetToolGroupExpanded (name, expanded);
            resized();
        };
        addAndMakeVisible (header);
        group.OnExpandedChanged = [this] (bool) { resized(); };
    };

    // 第 83 轮 A2/A3：四组。key 变化 —— auto / view 丢弃，新增 tools / edit，files 保留。
    init_group (_group_input, _group_header_input, "input", u8"输入");
    init_group (_group_files, _group_header_files, "files", u8"文件");
    init_group (_group_tools, _group_header_tools, "tools", u8"工具");
    init_group (_group_edit,  _group_header_edit,  "edit",  u8"编辑");

    // 第 83 轮 A2：写自动化并进「输入」组（原「录制」组删除，组名沿用「输入」）。
    _group_input.AddChild (&_midi_in_button, kMidiInWidth);
    // 第 106 轮（用户："把节拍器从输入挪到工具里"）：节拍器是"工具"属性，不是输入设备。
    _group_input.AddChild (&_keyboard_button, kKeyboardWidth);
    _group_input.AddChild (&_automation_write_button, kAutomationWriteWidth);
    // 第 83 轮 A3：「文件」组 = 存 / 开 / 导出 / MCP
    //（编组、文件管理器分别移到「编辑」「工具」组）。
    _group_files.AddChild (&_save_button, kSaveLoadWidth);
    _group_files.AddChild (&_load_button, kSaveLoadWidth);
    _group_files.AddChild (&_export_button, kExportWidth);
    // 第 83 轮 A3：「工具」组（原「视图」组删除）。
    // 第 84 轮⑥（用户："把「文件」放到最前面"）：文件管理器 → 波形 → AI 助手。
    // GetContents()/溢出菜单都按 AddChild 顺序生成，所以只改这里的注册顺序即可。
    _group_tools.AddChild (&_files_button, kFilesWidth);
    _group_tools.AddChild (&_wave_button, kWaveWidth);
    _group_tools.AddChild (&_metronome_button, kMetronomeWidth);   // 第 106 轮：从「输入」移来
    // 第 105 轮（用户："放在 AI 助手左侧"）：找回 MIDI 在「工具」组内、AI 左侧。
    _group_tools.AddChild (&_capture_midi_button, kCaptureMidiWidth);
    _group_tools.AddChild (&_ai_button, kAiWidth);
    // 第 83 轮 A3：「编辑」组 = 撤销 / 重做 / 编组。
    _group_edit.AddChild (&_undo_button, kUndoWidth);
    _group_edit.AddChild (&_redo_button, kRedoWidth);
    // 第 100 轮（用户"把切割按钮放到顶部编辑里，位于编组前面"）：
    _group_edit.AddChild (&_cut_button, kCutWidth);
    _group_edit.AddChild (&_groups_button, kGroupsWidth);
    _group_edit.AddChild (&_mixer_overview_button, kMixerOverviewWidth);
    _group_edit.AddChild (&_macros_button, kMacrosWidth);
    _group_edit.AddChild (&_history_button, kMacrosWidth);

    // 第 84 轮⑥：组头 tooltip 里的"组内：…"是按 AddChild 顺序生成的，
    // 必须等子控件注册完再写（init_group 跑在 AddChild 之前，那时列表还是空的，
    // 老实现生成的 tooltip 里"组内："后面什么都没有）。顺序变了这里自然跟着变。
    auto refresh_group_tooltip = [] (august::ToolGroup& group, juce::TextButton& header)
    {
        juce::StringArray contents;
        for (const auto& entry : group.GetContents())
            contents.add (entry);
        header.setTooltip (juce::String (u8"点击展开/收起这一组（状态会记住）")
                           + (contents.isEmpty() ? juce::String()
                                                 : juce::String (u8"· 组内：")
                                                       + contents.joinIntoString (juce::String (u8" / "))));
    };
    refresh_group_tooltip (_group_input, _group_header_input);
    refresh_group_tooltip (_group_files, _group_header_files);
    refresh_group_tooltip (_group_tools, _group_header_tools);
    refresh_group_tooltip (_group_edit,  _group_header_edit);

    //==========================================================================
    // 第 139 轮（用户："让主界面顶部栏也用列表式"）：
    // 四组折叠按钮 → 四个下拉列表。组头与组内按钮全部退出顶栏，但**成员与逻辑
    // 一个没删**：菜单项点下去等于点那颗按钮（`triggerClick()`），所以不存在
    // "菜单能做到、按钮做不到"的两套行为。
    //==========================================================================
    {
        // 文件管理器改名（用户："「工具」下的「文件」更名「文件管理器」"）。
        _files_button.setButtonText (juce::String (u8"文件管理器"));

        for (august::ToolGroup* group : { &_group_input, &_group_files,
                                          &_group_tools, &_group_edit })
            group->SetExpanded (false, false);   // 组内按钮一律隐藏
        for (juce::TextButton* header : { &_group_header_input, &_group_header_files,
                                          &_group_header_tools, &_group_header_edit })
            header->setVisible (false);

        auto setup_menu = [this] (juce::TextButton& button, const juce::String& tip, int which)
        {
            button.setWantsKeyboardFocus (false);
            button.setTooltip (tip);
            button.onClick = [this, &button, which]
            {
                button.setToggleState (false, juce::dontSendNotification);
                ShowTopMenu (which);
            };
            addAndMakeVisible (button);
        };
        setup_menu (_menu_input, juce::String (u8"MIDI 输入 / 键盘弹奏 / 写入自动化"), 0);
        setup_menu (_menu_files, juce::String (u8"新建 / 打开 / 保存 / 导出"), 1);
        setup_menu (_menu_tools, juce::String (u8"工具：文件管理器 / 插件库 / 波形 / 总览 / 清单 / AI 助手"), 2);
        setup_menu (_menu_edit,  juce::String (u8"撤销 / 重做 / 切割工具 / 编组 / 宏"), 3);

    }

    // 第 107 轮：按控件种类上一次色（分组头 vs 命令按钮 vs 走带）。
    RefreshThemeColours();

    // 第 12 轮：播放中 BPM 自动化实时反馈到输入框（音频线程原子量，UI 定时轮询）。
    startTimerHz (15);
    august::AppLog::CheckHeap ("04: TransportBar 构造完成");
}

TransportBar::~TransportBar()
{
    stopTimer();
    _model.OnModelChanged = nullptr;
}

// 第 83 轮 A16：按当前格式把播放头拍数渲染成读数。数据由 OnGetPlayheadBeats
// 注入（MainComponent 给的是引擎读数），本类因此不依赖 AudioEngine。
// 第 124 轮（用户："能从主界面上方跳转时间了但是没法切换显示模式"）：
// 原来只有位置读数上的右键能切格式，入口藏得太深。现在顶栏常驻一个
// 「小节 / 时间」按钮；右键与按钮走同一条路径。
void TransportBar::TogglePositionFormat()
{
    _position_format_bars = ! _position_format_bars;
    august::SetPlayheadFormatBarsSetting (_position_format_bars);
    _position_format_button.setButtonText (juce::String (
        _position_format_bars ? u8"小节" : u8"时间"));
    RefreshPositionLabel();
}

void TransportBar::RefreshPositionLabel()
{
    // 第 106/107 轮：读数正在被编辑时**不能**刷新文本 —— 15Hz 的 timer 会把用户
    // 正在输的内容覆盖掉。判据只看自建编辑器（Label 的 isBeingEdited 已不再使用）。
    if (_position_editor != nullptr && _position_editor->isVisible())
        return;

    const double beats = OnGetPlayheadBeats ? OnGetPlayheadBeats() : 0.0;
    const double safe_beats = juce::jmax (0.0, beats);
    juce::String text;
    if (_position_format_bars)
    {
        // 「小节.拍」：按当前拍号分子换算，如 3.2。
        const int num = juce::jmax (1, _model.GetTimeSigNum());
        const int whole = (int) safe_beats;
        text = juce::String (whole / num + 1) + "." + juce::String (whole % num + 1);
    }
    else
    {
        // 「分:秒.毫秒」：拍数 -> 秒 = 拍 / BPM * 60（用当前渲染 BPM）。
        const double bpm = juce::jmax (1.0, _model.GetRenderBpm());
        const int total_ms = (int) (safe_beats * 60000.0 / bpm);
        text = juce::String::formatted ("%d:%02d.%03d",
                                        total_ms / 60000,
                                        (total_ms / 1000) % 60,
                                        total_ms % 1000);
    }
    _position_label.setText (text, juce::dontSendNotification);
}

//==============================================================================
// 第 106 轮：把输入文本换算成播放位置（拍）。
// 容错：只保留数字 / '.' / ':'，其余（中文、空格、"第"等）一律忽略。
//==============================================================================
void TransportBar::SeekFromPositionText (const juce::String& text)
{
    juce::String clean;
    for (auto ch : text)
        if ((ch >= '0' && ch <= '9') || ch == '.' || ch == ':')
            clean += juce::String::charToString (ch);

    if (clean.isEmpty())
    {
        RefreshPositionLabel();   // 空输入 = 不改位置，只把读数刷回来
        return;
    }

    const int num = juce::jmax (1, _model.GetTimeSigNum());
    double beats = -1.0;

    if (clean.containsChar (':'))
    {
        // 分:秒（秒可带小数）-> 拍
        const auto parts = juce::StringArray::fromTokens (clean, ":", "");
        if (parts.size() >= 2)
        {
            const double seconds = parts[0].getDoubleValue() * 60.0 + parts[1].getDoubleValue();
            const double bpm = juce::jmax (1.0, _model.GetRenderBpm());
            beats = seconds * bpm / 60.0;
        }
    }
    else if (clean.containsChar ('.'))
    {
        // 小节.拍（都是 1 起）
        const auto parts = juce::StringArray::fromTokens (clean, ".", "");
        const int bar = juce::jmax (1, parts[0].getIntValue());
        const int beat = parts.size() > 1 ? juce::jmax (1, parts[1].getIntValue()) : 1;
        beats = (double) ((bar - 1) * num + (beat - 1));
    }
    else
    {
        // 纯数字 = 第 N 拍（1 起）
        beats = (double) juce::jmax (1, clean.getIntValue()) - 1.0;
    }

    if (beats >= 0.0 && OnSeekToBeat != nullptr)
        OnSeekToBeat (beats);

    RefreshPositionLabel();
}

//==============================================================================
// 第 107 轮：时间读数的就地编辑器。
// 为什么不用 Label::setEditable：见 TransportBar.h 的说明（enterModalState 把
// 15Hz 刷新的顶栏卡死）。这里自建 TextEditor，结构与 _bpm_editor 完全同类。
//==============================================================================
void TransportBar::ShowPositionEditor()
{
    if (_hiding_position_editor)
        return;
    if (_position_editor != nullptr && _position_editor->isVisible())
        return;

    if (_position_editor == nullptr)
    {
        _position_editor = std::make_unique<juce::TextEditor>();
        _position_editor->setJustification (juce::Justification::centred);
        _position_editor->setFont (august::ui::UiFontOptions (13.0f));
        _position_editor->setBorder (juce::BorderSize<int> (0));
        _position_editor->setIndents (4, 1);
        _position_editor->setMultiLine (false);
        _position_editor->setReturnKeyStartsNewLine (false);
        _position_editor->setSelectAllWhenFocused (true);
        _position_editor->setPopupMenuEnabled (false);
        _position_editor->setTooltip (juce::String (u8"跳转位置"));
    }

    const auto& pal = august::ui::Theme::Current();
    _position_editor->setColour (juce::TextEditor::backgroundColourId, pal.control_bg.brighter (0.10f));
    _position_editor->setColour (juce::TextEditor::textColourId, pal.text);
    _position_editor->setColour (juce::TextEditor::highlightColourId, pal.accent.withAlpha (0.45f));
    _position_editor->setColour (juce::TextEditor::outlineColourId, pal.accent);
    _position_editor->setColour (juce::TextEditor::focusedOutlineColourId, pal.accent);
    _position_editor->setColour (juce::CaretComponent::caretColourId, pal.text);

    _position_editor->onReturnKey  = [this] { CommitPositionEditor(); };
    _position_editor->onEscapeKey  = [this] { HidePositionEditor(); };
    _position_editor->onFocusLost  = [this] { HidePositionEditor(); };

    _position_editor->setText (_position_label.getText(), juce::dontSendNotification);
    addAndMakeVisible (*_position_editor);
    _position_editor->setBounds (_position_label.getBounds());
    _position_editor->toFront (true);
    _position_editor->grabKeyboardFocus();
    _position_editor->selectAll();
}

void TransportBar::CommitPositionEditor()
{
    if (_position_editor == nullptr || ! _position_editor->isVisible())
        return;

    // ★ 先收起编辑器再跳转：SeekFromPositionText 末尾会 RefreshPositionLabel，
    //   而它在"编辑器可见"时是早退的 —— 顺序反了读数就不会更新。
    const juce::String text = _position_editor->getText();
    HidePositionEditor();
    SeekFromPositionText (text);
}

void TransportBar::HidePositionEditor()
{
    if (_hiding_position_editor || _position_editor == nullptr)
        return;

    // setVisible(false) 会触发 onFocusLost -> 又回到这里（递归），用标志位闸住。
    _hiding_position_editor = true;
    _position_editor->setVisible (false);
    _hiding_position_editor = false;

    RefreshPositionLabel();
}

//==============================================================================
// 第 107 轮：按"控件种类"上色（用户："无法区分顶栏按钮是分类还是单个按钮"）。
//   · 分组头（输入/文件/工具/编辑）：group_header 底色 + group_header_text 文字，
//     比普通按钮暗一档 —— 一眼看出"这是一类，可折叠"；
//   · 普通命令按钮：控件底色 + 主文字色；
//   · 走带（播放/录音）保持绿/红语义色，不参与；
//   · 落单的强调按钮（AI 助手 / 找回 MIDI）保留自己的蓝调。
//==============================================================================
void TransportBar::RefreshThemeColours()
{
    const auto& pal = august::ui::Theme::Current();

    for (auto* header : { &_group_header_input, &_group_header_files,
                          &_group_header_tools, &_group_header_edit })
    {
        header->setColour (juce::TextButton::buttonColourId,   pal.group_header);
        header->setColour (juce::TextButton::buttonOnColourId, pal.group_header.brighter (0.16f));
        header->setColour (juce::TextButton::textColourOffId,  pal.group_header_text);
        header->setColour (juce::TextButton::textColourOnId,   pal.group_header_text);
    }

    for (auto* button : { &_save_button, &_load_button, &_export_button, &_wave_button,
                          &_groups_button, &_mixer_overview_button, &_files_button,
                          &_settings_button, &_manual_button, &_undo_button,
                          &_redo_button, &_cut_button })
    {
        button->setColour (juce::TextButton::buttonColourId,  pal.control_bg);
        button->setColour (juce::TextButton::textColourOffId, pal.text);
        // 点亮态底色是 control_on（实色蓝）—— 文字要按它取色，不能再用 control_on 本身。
        button->setColour (juce::TextButton::textColourOnId,
                           august::ui::Theme::ReadableTextOn (pal.control_on));
    }

    // 读数条：与面板同色系（原来写死 0xff1e1e1e / 0xffe0e0e0，换主题后是补丁色块）。
    _position_label.setColour (juce::Label::textColourId, pal.text);
    _position_label.setColour (juce::Label::backgroundColourId, pal.control_bg);
    _position_label.setColour (juce::Label::outlineColourId, pal.group_header);
    _bpm_unit.setColour (juce::Label::textColourId, pal.dim_text);
    _time_sig_separator.setColour (juce::Label::textColourId, pal.dim_text);

    repaint();
}

//==============================================================================
// 第 107 轮诊断（Round107Probe）：把"时间读数可编辑且不冻结"变成可断言事实。
//==============================================================================
void TransportBar::DebugCommitPositionText (const juce::String& text)
{
    ShowPositionEditor();
    if (_position_editor != nullptr)
        _position_editor->setText (text, juce::dontSendNotification);
    CommitPositionEditor();
}

void TransportBar::DebugRefreshPosition()
{
    RefreshPositionLabel();
}

juce::String TransportBar::DebugPositionState() const
{
    const bool visible = (_position_editor != nullptr && _position_editor->isVisible());
    return juce::String ("editor=") + (visible ? "visible" : "hidden")
           + ";label=" + _position_label.getText();
}

juce::String TransportBar::DebugBpmSigState() const
{
    return juce::String ("bpm=") + _bpm_editor.getText()
           + ";last=" + juce::String (_last_bpm, 2)
           + ";sig=" + _time_sig_num.getText()
           + "/" + juce::String (_time_sig_den.getSelectedId())
           + ";bpmFocus=" + (_bpm_editor.hasKeyboardFocus (true) ? "1" : "0");
}

void TransportBar::timerCallback()
{
    // 第 103 轮 c：不可见时不刷新。
    // ★ 判据是「有 peer 且不可见」——离屏探针/嵌入式（没有 peer）必须照常跑，
    //   否则 isShowing() 恒为 false，所有 timer 逻辑都被跳过（第 103 轮 c 踩过）。
    if (getPeer() != nullptr && ! isShowing())
        return;

    // 第 83 轮 A16：位置读数每 15Hz 刷新，不受「BPM 输入框正在编辑」影响。
    RefreshPositionLabel();
    RefreshBpmSigReadings();
}

// 第 155 轮（用户："变拍标记调 BPM 不会改左上角显示的 BPM"）：
// 旧实现在 `_bpm_editor.hasKeyboardFocus(true)` 时**整个函数 return** —— 一旦焦点
// 落在 BPM 输入框里（在顶栏点过一次、或从模态对话框把焦点还回来），
// 拍号下拉和 BPM 读数就都不再跟随模型了，看起来就是"改了没用"。
// 现在只跳过**正在输入的那一格的回填**，其余读数照常跟随。
void TransportBar::RefreshBpmSigReadings()
{
    // 第 84 轮⑭（第 83 轮的 timesig:num/den 自动化能改模型拍号）：
    // 顶栏的两个下拉必须跟着模型走，否则自动化变了拍号、界面还停在旧值。
    // ★ 必须 dontSendNotification：一发 comboBoxChanged 就 SetTimeSig* 回写模型，
    //   自动化再改一次 → 形成"互相覆盖"的环。
    //
    // 第 141 轮：读数改为"播放头所在那一段"的速度/拍号。
    //   · 时间轴上有速度标记时，播放头走进 6/8 段，顶栏就该显示 6/8 ——
    //     否则用户看到的永远是第 1 小节那个值，也没法判断自己改的是哪一段；
    //   · 播放中且 BPM 自动化在跑时，BPM 仍跟随渲染值（自动化优先）。
    const auto& tempo_point = _model.GetTempoMap().At (_model.GetPlayheadBeats());
    const int sig_num = tempo_point.num;
    if (! _time_sig_num.hasKeyboardFocus (true)
        && _time_sig_num.getText() != juce::String (sig_num))
        _time_sig_num.setText (juce::String (sig_num), false);
    const int sig_den = tempo_point.den;
    if (_time_sig_den.getSelectedId() != sig_den)
        _time_sig_den.setSelectedId (sig_den, juce::dontSendNotification);

    if (_bpm_editor.hasKeyboardFocus (true))
        return;   // 用户正在这一格里打字，别回填覆盖他刚敲的数字

    const double bpm = _model.IsPlaying() ? _model.GetRenderBpm() : tempo_point.bpm;
    if (std::fabs (bpm - _last_bpm) > 0.05)
    {
        _last_bpm = bpm;
        _bpm_editor.setText (juce::String (bpm, 1), juce::dontSendNotification);
    }
}

void TransportBar::resized()
{
    auto area = getLocalBounds().reduced (10, 6);

    // 第 83 轮 A8：TAP 放到 BPM 左边（TAP → 速度标签 → BPM 输入框 → BPM 单位）。
    _tap_button.setBounds (area.removeFromLeft (kTapWidth).reduced (2, 0));
    _bpm_label.setBounds (area.removeFromLeft (kLabelWidth));
    _bpm_editor.setBounds (area.removeFromLeft (kBpmWidth));
    _bpm_unit.setBounds (area.removeFromLeft (kUnitWidth));
    area.removeFromLeft (kGap * 3);

    _time_sig_label.setBounds (area.removeFromLeft (kLabelWidth));
    _time_sig_num.setBounds (area.removeFromLeft (kSigNumWidth));
    _time_sig_separator.setBounds (area.removeFromLeft (16));
    _time_sig_den.setBounds (area.removeFromLeft (kSigDenWidth));
    area.removeFromLeft (kGap * 2);
    // 第 83 轮 A16：播放头读数摆在拍号之后。
    _position_label.setBounds (area.removeFromLeft (kPositionWidth).reduced (2, 2));
    _position_format_button.setBounds (area.removeFromLeft (40).reduced (2, 2));
    // 第 107 轮：编辑器可见时跟随读数条一起移动（窗口缩放不该留下输入框在原地）。
    if (_position_editor != nullptr && _position_editor->isVisible())
        _position_editor->setBounds (_position_label.getBounds());

    // 右侧：先固定"走带 + 设置"（永远可见），再把四组从右往左排。
    _play_button.setBounds (area.removeFromRight (kPlayWidth).reduced (2, 0));
    // 第 34 轮：录音键紧挨播放键左侧（走带一组）。
    _record_button.setBounds (area.removeFromRight (kRecordWidth).reduced (2, 0));
    // 第 103 轮 e：MIDI 捕获键紧挨录音键左侧（常驻，不进折叠组）。
    // 第 103 轮 g：捕获 MIDI 已进「工具」组，布局由 ToolGroup::LayoutIn 负责。
    area.removeFromRight (kGap * 2);
    // 第 33 轮：设置按钮（永远可见，放最右）。
    _settings_button.setBounds (area.removeFromRight (kSettingsWidth).reduced (2, 0));
    // 第 83 轮 A3：AI 助手挪进「工具」组；使用说明保持常驻。
    _manual_button.setBounds (area.removeFromRight (kManualWidth).reduced (2, 0));
    // 第 100 轮：切割按钮已移入「编辑」组（编组之前），不再常驻右侧。

    // 第 139 轮：四组折叠按钮改成四个下拉列表（用户要求「列表式」）。
    // 从右往左排（输入 工具 编辑 文件），屏幕上从左到右就是
    // 「文件 编辑 工具 输入」—— 与常见桌面软件的菜单顺序一致。
    constexpr int kMenuWidth = 84;
    for (juce::TextButton* menu : { &_menu_input, &_menu_tools, &_menu_edit, &_menu_files })
    {
        const int w = juce::jmin (kMenuWidth, area.getWidth());
        if (w <= 0)
            break;
        menu->setBounds (area.removeFromRight (w).reduced (2, 0));
        area.removeFromRight (kGap);
    }
}

//==============================================================================
// 第 139 轮：顶栏四个下拉列表。每一项都转成"点那颗（已隐藏的）按钮"，
// 所以菜单与旧按钮行为严格一致；开关类用 ✓ 表示当前状态。
//==============================================================================
void TransportBar::ShowTopMenu (int which)
{
    juce::PopupMenu menu;
    auto add = [&menu] (int id, const juce::String& text, bool enabled = true,
                        bool ticked = false)
    {
        menu.addItem (id, text, enabled, ticked);
    };

    if (which == 0)          // 输入
    {
        add (1, juce::String (u8"MIDI 输入"), true, _midi_in_button.getToggleState());
        add (2, juce::String (u8"电脑键盘弹奏"), true, _keyboard_button.getToggleState());
        add (3, juce::String (u8"写入自动化"), true, _automation_write_button.getToggleState());
    }
    else if (which == 1)     // 文件
    {
        add (10, juce::String (u8"新建"));
        add (11, juce::String (u8"打开…"));
        add (12, juce::String (u8"保存"));
        add (16, juce::String (u8"另存为…"));
        menu.addSeparator();
        add (13, juce::String (u8"导出音频…"));
        add (17, juce::String (u8"导出分轨…"));
        add (18, juce::String (u8"导出 MIDI…"));
        add (19, juce::String (u8"渲染到新轨"));
        add (43, juce::String (u8"渲染循环片段到新轨"));
        menu.addSeparator();
        // 第 140 轮：启动面板随时可以再打开（关掉之后不用重启程序）。
        add (14, juce::String (u8"最近打开…"));
        menu.addSeparator();
        // 第 167 轮：崩溃恢复快照目录（不是工程文件，是崩溃兜底）。
        add (15, juce::String (u8"打开崩溃恢复目录…"));
    }
    else if (which == 2)     // 工具（第 170 轮：从「查看」改回来）
    {
        // 第 170 轮（用户）：「查看」改回「工具」；MCP 两项已经挪到「设置」里。
        add (20, juce::String (u8"文件管理器"));
        add (28, juce::String (u8"插件库"));
        add (21, juce::String (u8"波形"));
        add (24, juce::String (u8"总览"));
        add (38, juce::String (u8"操作清单"));
        menu.addSeparator();
        add (27, juce::String (u8"全局概览条（~）"));
        add (22, juce::String (u8"节拍器"), true, _metronome_button.getToggleState());
        add (23, juce::String (u8"捕获 MIDI"), true, _capture_midi_button.getToggleState());
        menu.addSeparator();
        add (25, juce::String (u8"AI 助手"));
        add (41, juce::String (u8"恢复默认布局"));
        add (42, juce::String (u8"清除记住的布局"));
    }
    else                     // 编辑
    {
        add (30, juce::String (u8"撤销"), _undo_button.isEnabled());
        add (31, juce::String (u8"重做"), _redo_button.isEnabled());
        menu.addSeparator();
        add (32, juce::String (u8"切割工具"), true, _cut_button.getToggleState());
        // 第 162 轮：从原「工具」搬过来的**编辑类**入口，单独一段。
        menu.addSeparator();
        add (33, juce::String (u8"编组…"));
        add (34, juce::String (u8"宏…"));
        add (35, juce::String (u8"快捷键设置…"));
    }

    juce::Component* target = which == 0 ? &_menu_input
                              : which == 1 ? &_menu_files
                              : which == 2 ? &_menu_tools
                                           : &_menu_edit;
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (target),
                        [this] (int result)
                        {
                            auto fire = [] (juce::Button& b) { b.triggerClick(); };
                            switch (result)
                            {
                                case 1: fire (_midi_in_button); break;
                                case 2: fire (_keyboard_button); break;
                                case 3: fire (_automation_write_button); break;
                                case 10: if (OnNewProject) OnNewProject(); break;
                                case 11: fire (_load_button); break;
                                case 12: fire (_save_button); break;
                                case 16: if (OnSaveProjectAs) OnSaveProjectAs(); break;
                                case 17: if (OnExportStems) OnExportStems(); break;
                                case 18: if (OnExportMidi) OnExportMidi(); break;
                                case 19: if (OnBounceClip) OnBounceClip(); break;
                                case 43: if (OnRenderLoopToTrack) OnRenderLoopToTrack(); break;
                                case 13: fire (_export_button); break;
                                case 14: if (OnShowRecentProjects) OnShowRecentProjects(); break;
                                case 15: if (OnOpenRecoveryFolder) OnOpenRecoveryFolder(); break;
                                case 20: fire (_files_button); break;
                                case 21: fire (_wave_button); break;
                                case 22: fire (_metronome_button); break;
                                case 23: fire (_capture_midi_button); break;
                                case 24: fire (_mixer_overview_button); break;
                                case 25: fire (_ai_button); break;
                                case 28: if (OnOpenPluginLibrary) OnOpenPluginLibrary(); break;
                                case 38: if (OnOpenHistory) OnOpenHistory(); break;
                                case 41: case 42: if (OnResetTabLayout) OnResetTabLayout(); break;
                                case 27: if (OnToggleMinimap) OnToggleMinimap(); break;
                                case 30: fire (_undo_button); break;
                                case 31: fire (_redo_button); break;
                                case 32: fire (_cut_button); break;
                                case 33: fire (_groups_button); break;
                                case 34: fire (_macros_button); break;
                                case 35: if (OnOpenShortcuts) OnOpenShortcuts(); break;
                                default: break;
                            }
                        });
}

// 第 33 轮：从引擎同步两个开关的外观（启动套用持久设置后调用；不触发回调）。
void TransportBar::SetMidiInputToggleState (bool enabled)
{
    _midi_in_button.setToggleState (enabled, juce::dontSendNotification);
}

void TransportBar::SetMetronomeToggleState (bool enabled)
{
    _metronome_button.setToggleState (enabled, juce::dontSendNotification);
}

// 第 39 轮：键盘弹奏开关的外观 + 当前八度（按钮文字里带八度，例如"⌨ 键盘 C4"）。
void TransportBar::SetAutomationWriteToggleState (bool on)
{
    _automation_write_button.setToggleState (on, juce::dontSendNotification);
}

void TransportBar::SetKeyboardPianoInfo (bool enabled, const juce::String& base_note_name)
{
    _keyboard_button.setToggleState (enabled, juce::dontSendNotification);
    _keyboard_button.setButtonText (juce::String (u8"⌨ 键盘 ") + base_note_name);
}

//==============================================================================
// 第 93 轮（用户第 1 项）：撤销/重做按钮的可用状态。
// 只有真的能撤销时才点亮 —— 用户点下去必须有效果，不能是假按钮。
//==============================================================================
void TransportBar::SetClipCutToggleState (bool on)
{
    if (_cut_button.getToggleState() == on)
        return;
    _cut_button.setToggleState (on, juce::dontSendNotification);
}

void TransportBar::SetUndoRedoState (bool can_undo, bool can_redo)
{
    _undo_button.setEnabled (can_undo);
    _redo_button.setEnabled (can_redo);
}

void TransportBar::RefreshFromModel()
{
    // 第 110 轮：刷新读数用**工程 BPM**（GetBpm），不是渲染 BPM —— 后者是播放时
    // 自动化使用的运行时值，加载完第二个工程时它可能还留着上一份工程的残值。
    // 第 141 轮：有速度标记时显示播放头所在那一段（否则永远看见 0 拍那个值）。
    const auto& point = _model.GetTempoMap().At (_model.GetPlayheadBeats());
    _last_bpm = point.bpm;
    _bpm_editor.setText (juce::String (point.bpm, 1), juce::dontSendNotification);
    _time_sig_num.setText (juce::String (point.num), false);
    _time_sig_den.setSelectedId (point.den, juce::dontSendNotification);
    UpdatePlayButtonText();
}

int TransportBar::GetTimeSigNumForEdit() const
{
    const int typed = _time_sig_num.getText().trim().getIntValue();
    if (typed >= 1 && typed <= 127)
        return typed;
    return juce::jlimit (1, 127, _model.GetTempoMap().At (_model.GetPlayheadBeats()).num);
}

void TransportBar::ApplyTimeSigNumFromEditor()
{
    const auto text = _time_sig_num.getText().trim();
    const int typed = text.getIntValue();
    const auto& point = _model.GetTempoMap().At (_model.GetPlayheadBeats());
    if (text.isEmpty() || typed < 1)
    {
        _time_sig_num.setText (juce::String (point.num), false);
        return;
    }
    const int num = juce::jlimit (1, 127, typed);
    if (num != point.num)
    {
        // 第 141 轮：改播放头所在那一段的拍号（有标记时改的是那个标记）。
        _model.SetTimeSigAtPlayhead (num, point.den);
        RecentAutomationTargets::Record ("Time Signature (numerator)", "timesig:num");
    }
    if (_time_sig_num.getText() != juce::String (num))
        _time_sig_num.setText (juce::String (num), false);
}

void TransportBar::ApplyBpmFromEditor()
{
    const auto text = _bpm_editor.getText().trim();
    if (text.isEmpty())
    {
        _bpm_editor.setText (juce::String (_model.GetBpm()), juce::dontSendNotification);
        return;
    }

    const double value = text.getDoubleValue();
    if (value <= 0.0)
    {
        _bpm_editor.setText (juce::String (_model.GetBpm()), juce::dontSendNotification);
        return;
    }

    // 第 141 轮：改的是**播放头所在那一段**的速度（时间轴上有标记时就是那个标记），
    // 没有标记时等价于改工程 BPM（与旧行为一致）。
    _model.SetBpmAtPlayhead (value);
    // 第 10 轮：BPM 进入"最近控件"（自动化片段右键菜单快捷绑定）。
    RecentAutomationTargets::Record ("BPM (tempo)", "bpm");
    const double shown = _model.GetBpmAtBeat (_model.GetPlayheadBeats());
    _last_bpm = shown;
    _bpm_editor.setText (juce::String (shown, 1), juce::dontSendNotification);
}

void TransportBar::textEditorTextChanged (juce::TextEditor& editor)
{
    // 输入过程中不做实时修改，避免用户敲小数点时被重置。
    ignoreUnused (editor);
}

void TransportBar::textEditorReturnKeyPressed (juce::TextEditor& editor)
{
    if (&editor == &_bpm_editor)
    {
        ApplyBpmFromEditor();
        _bpm_editor.giveAwayKeyboardFocus();
    }
}

void TransportBar::textEditorEscapeKeyPressed (juce::TextEditor& editor)
{
    if (&editor == &_bpm_editor)
    {
        _bpm_editor.setText (juce::String (_model.GetBpmAtBeat (_model.GetPlayheadBeats()), 1),
                             juce::dontSendNotification);
        _bpm_editor.giveAwayKeyboardFocus();
    }
}

void TransportBar::comboBoxChanged (juce::ComboBox* comboBoxThatHasChanged)
{
    if (comboBoxThatHasChanged == &_time_sig_den)
    {
        _model.SetTimeSigAtPlayhead (GetTimeSigNumForEdit(),
                                     _time_sig_den.getSelectedId());
        RecentAutomationTargets::Record ("Time Signature (denominator)", "timesig:den");
    }
}

void TransportBar::mouseDown (const juce::MouseEvent& event)
{
    // 第 103 轮 e：录音按钮按下 -> 记录起点（拖动到轨道头才真正指定目标）。
    if (event.eventComponent == &_record_button)
    {
        _record_press_screen = juce::Desktop::getMousePosition();
        _record_dragging = false;
        _suppress_record_click = false;
    }

    // 第 106/107 轮：左键 = 在读数上就地输入跳转；右键 = 在「小节.拍」/
    // 「分:秒.毫秒」两种读数格式间切换（保留第 83 轮的功能）。
    if (event.eventComponent == &_position_label)
    {
        if (event.mods.isRightButtonDown())
            TogglePositionFormat();
        else
        {
            ShowPositionEditor();
        }
        return;
    }

    // Ctrl+按下 BPM/拍号控件：启动自动化目标拖拽（时间线片段松开完成绑定）。
    if (event.mods.isCtrlDown())
    {
        if (event.eventComponent == &_bpm_editor)
        {
            AutomationTargetDrag::Begin ("bpm");
        }
        else if (event.eventComponent == &_time_sig_num)
        {
            AutomationTargetDrag::Begin ("timesig:num");
        }
        else if (event.eventComponent == &_time_sig_den)
        {
            AutomationTargetDrag::Begin ("timesig:den");
        }
    }
}



void TransportBar::mouseUp (const juce::MouseEvent&)
{
    // 第 105 轮：录音按钮拖动手势已移除（录制目标 = 当前选中的轨道）。
}

void TransportBar::buttonClicked (juce::Button* button)
{
    if (button == &_play_button)
    {
        if (OnPlayToggled)
            OnPlayToggled (_play_button.getToggleState());
        else
            _model.SetPlaying (_play_button.getToggleState());
    }
}

void TransportBar::UpdatePlayButtonText()
{
    // 第 18 轮：按钮文字与按下状态都以模型为准——Song 模式自然播完时，
    // 引擎在消息线程把模型 playing 置 false，这里同步把按钮弹回"播放"
    // （否则按钮停留在"停止"外观，再点一下反而会先"停止"再"播放"）。
    const bool playing = _model.IsPlaying();
    if (_play_button.getToggleState() != playing)
        _play_button.setToggleState (playing, juce::dontSendNotification);
    _play_button.setButtonText (playing ? juce::String (u8"停止") : juce::String (u8"播放"));
}

// 第 34 轮：录音按钮状态跟随引擎（MainComponent 的同步定时器调用）。
// 停止（可能来自"播放自然结束"或代码路径）时按钮必须弹回，否则下次点击语义反了。
void TransportBar::RefreshRecordState (bool recording)
{
    if (_record_button.getToggleState() != recording)
        _record_button.setToggleState (recording, juce::dontSendNotification);
    _record_button.setButtonText (recording ? juce::String (u8"停止录制") : juce::String (u8"录音"));
}

//==============================================================================
// 第 56 轮（用户："让录制按钮打开特定按钮才能开始"）：
// 录音前必须先点亮某一轨的「●」录音预备。**没有 armed 轨时把录音按钮置灰**，
// 并把原因写进 tooltip —— 用户不用"点了才知道不行"（也就省掉一个弹窗）。
//==============================================================================
void TransportBar::SetRecordAvailable (bool available)
{
    _record_target_ready = available;
    // ★ 绝不 setEnabled(false)：禁用组件收不到鼠标事件，录音按钮就没法被拖走了。
    // "不可用"只体现在视觉（变暗）+ tooltip，点击在 onClick 里被挡住。
    _record_button.setAlpha (available ? 1.0f : 0.55f);
    _record_button.setTooltip (
        available ? juce::String (u8"录音：录到已标记的那一轨"
                                  u8"（音频轨 = 音频输入；乐器轨 = MIDI 演奏 / 电脑键盘）")
                  : juce::String (u8"把「录音」按钮拖到某条轨道头上来创建录音目标；"
                                  u8"点轨道头上的 ● 可删除该标记"));
}

} // namespace august
