#pragma once

#include <JuceHeader.h>
#include "Model/ProjectModel.h"
#include "AutomationEditorWindow.h"
#include "TapTempo.h"   // 第 51 轮：Tap Tempo（纯逻辑，头文件内联）
#include "ToolGroup.h"  // 第 54 轮：可折叠工具组（顶栏 / 钢琴窗共用）
#include "AppSettings.h"

namespace august {

//==============================================================================
// 顶栏：BPM 编辑、拍号（分子/分母）、播放/停止按钮。
// 第 9 轮 P2-6：Ctrl+按住 BPM/拍号控件并拖到自动化片段上 = 绑定自动化目标
// （AutomationTargetDrag 静态状态；时间线在自动化片段上松开时消费）。
class TransportBar final : public juce::Component,
                           private juce::Timer,
                           private juce::TextEditor::Listener,
                           private juce::ComboBox::Listener,
                           private juce::Button::Listener
{
public:
    TransportBar(ProjectModel& model);
    ~TransportBar() override;

    // 第 107 轮诊断（Round107Probe 用）：时间读数编辑器的状态与强制刷新。
    // ShowPositionEditor / CommitPositionEditor 是私有实现，探针没消息循环也点不到
    // Label —— 用这两个小钩子把"可编辑 + 不冻结"变成可断言的事实。
    void DebugCommitPositionText (const juce::String& text);
    void DebugRefreshPosition();
    juce::String DebugPositionState() const;

    // 第 155 轮探针用：强制刷新 BPM / 拍号读数并读回。
    // 验证"改拍号标记的 BPM 之后顶栏跟着变"，以及"BPM 输入框有焦点时拍号仍然跟随"。
    void DebugRefreshBpmSig() { RefreshBpmSigReadings(); }
    juce::String DebugBpmSigState() const;
    // 第 175 轮：拍号分子直接输入（探针可读回/模拟确认）。
    void DebugSetTimeSigNumText (const juce::String& text) { _time_sig_num.setText (text, false); }
    void DebugCommitTimeSigNum() { ApplyTimeSigNumFromEditor(); }
    int GetTimeSigNumFieldValue() const { return _time_sig_num.getText().getIntValue(); }

    void resized() override;
    // juce::Component 的鼠标回调（配合 addMouseListener(this, true) 接收子控件事件）。
    void mouseDown (const juce::MouseEvent& event) override;
    void mouseUp (const juce::MouseEvent& event) override;

    // 从模型刷新控件（工程加载后调用）。
    void RefreshFromModel();
    // 第 18 轮：只刷新"播放/停止"按钮状态（MainComponent 的同步定时器调用；
    // Song 模式播完时引擎会在消息线程把模型 playing 置 false，按钮需跟随）。
    void RefreshPlayState() { UpdatePlayButtonText(); }
    // 第 34 轮：录音按钮状态（MainComponent 的同步定时器调用）。
    void RefreshRecordState (bool recording);
    // 第 56 轮：没有 armed 轨道时把录音按钮置灰（提示见 tooltip）。
    void SetRecordAvailable (bool available);
    // 第 33 轮：从引擎同步"MIDI 输入 / 节拍器"两个开关的外观（启动套用持久设置后调用）。
    void SetMidiInputToggleState (bool enabled);
    void SetMetronomeToggleState (bool enabled);
    // 第 39 轮：电脑键盘钢琴开关的外观 + 当前八度（"⌨ 键盘 C4"）。
    void SetKeyboardPianoInfo (bool enabled, const juce::String& base_note_name);
    void SetAutomationWriteToggleState (bool on);

    // 第 107 轮（用户："无法区分顶栏的按钮是一个分类还是单个按钮，需要适当细分
    // 颜色种类"）：按"控件种类"重新上色 ——
    //   · 分组头（输入/文件/工具/编辑）= ThemePalette::group_header（偏面板标题色，
    //     比普通按钮暗一档、带一点强调色），文字用 group_header_text；
    //   · 普通命令按钮 = 控件底色 + 主文字色（保持原样，只跟随主题）；
    //   · 走带（播放/录音）保留绿/红语义色；
    //   · 开关（ToggleButton）由 LookAndFeel 按主题画。
    // 主题切换时 MainComponent 会调这个（见 MainComponent 的 Theme 监听）。
    void RefreshThemeColours();

    // 工程保存/加载请求（MainComponent 注入实现，含文件选择器与引擎恢复）。
    std::function<void()> OnSaveProject;
    std::function<void()> OnLoadProject;
    // 第 139 轮（用户："给「文件」下新增「新建」"）：新建空工程。
    std::function<void()> OnNewProject;
    // 第 140 轮：重新打开"最近打开"面板（关掉之后可以随时叫回来）。
    std::function<void()> OnShowRecentProjects;
    // 第 167 轮（用户："让我可以打开崩溃恢复目录"）：系统文件管理器定位到
    // %APPDATA%/August/recovery —— 工程崩了时用户能自己把快照捞出来。
    std::function<void()> OnOpenRecoveryFolder;
    // 第 167 轮：全局概览（minimap）的**可见入口**。用户反复反馈 `~` 不好使，
    // 所以除了快捷键还留一个菜单项，任何输入法/键盘布局下都能点开。
    std::function<void()> OnToggleMinimap;
    // 导出音频 / 打开主输出波形窗口（MainComponent 注入实现）。
    std::function<void()> OnExportProject;
    std::function<void()> OnShowWaveform;
    // 组管理器（第 8 轮：组管理界面移到导入导出区域）。
    std::function<void()> OnOpenGroupManager;
    // 第 104 轮：大混音界面（全部节点总览）。
    std::function<void()> OnOpenMixerOverview;
    // 第 112 轮：宏功能界面。
    std::function<void()> OnOpenMacros;
    // 第 161 轮：操作清单（“我在这个工程里做过什么”，每个工程一份、可持久化）。
    std::function<void()> OnOpenHistory;
    // 第 162 轮：快捷键自定义 / 渲染到新轨。
    std::function<void()> OnOpenShortcuts;
    std::function<void()> OnBounceClip;
    // 第 172 轮：把当前循环选区渲染到新音轨（带混响/延迟尾音）。
    std::function<void()> OnRenderLoopToTrack;
    std::function<void()> OnOpenMcpAccess;
    // 第 106 轮（用户："让主界面上方的时间可以直接跳转"）：读数改成可直接输入的
    // 跳转框。格式：
    //   · "3.2"   = 第 3 小节的第 2 拍（按当前拍号换算）
    //   · "12"    = 第 12 拍（从 1 数）
    //   · "1:23.4"= 1 分 23.4 秒（按当前 BPM 换成拍）
    //
    // 第 107 轮（用户："现在时间显示不能更改了"）★ 真因：
    //   第 106 轮用 `Label::setEditable(true,...)` 实现"点一下输入"。Label 的编辑器
    //   内部走 `enterModalState(...)`（模态 + 禁用兄弟组件）；顶栏里有 15Hz timer 和
    //   一堆 ToggleButton，模态一进去就退不回来 —— Label 永远 isBeingEdited()==true，
    //   于是 RefreshPositionLabel 每帧早退，读数永久冻结、输入框也再点不开。
    //   改为**自建 TextEditor** 覆盖在读数上（不碰模态状态，与 _bpm_editor 同类）。
    std::function<void (double beats)> OnSeekToBeat;
    // 第 22 轮：文件管理器窗口（浏览磁盘、拖音频/插件进工程）。
    std::function<void()> OnOpenFileBrowser;
    // 第 169 轮：精简顶栏新增的入口。
    std::function<void()> OnCopy;
    std::function<void()> OnPaste;
    std::function<void()> OnOpenPluginLibrary;
    std::function<void()> OnSaveProjectAs;
    std::function<void()> OnExportStems;
    std::function<void()> OnExportMidi;
    std::function<void()> OnOpenMcpManual;
    // 第 169 轮：标签页工作区的默认布局 / 清除布局记忆。
    std::function<void()> OnResetTabLayout;
    // 第 33 轮：设置窗口（常规 / MIDI 设备）。
    std::function<void()> OnOpenSettings;
    // 第 55 轮（用户要求）：程序内使用说明书。
    std::function<void()> OnOpenManual;
    // 第 65 轮：顶栏「AI / MCP」入口（原先打开设置里的 MCP 区）。
    // 第 84 轮⑤：设置里的 MCP 区块删掉了，按钮改为直接打开 docs/MCP使用说明.md，
    // 这个注入点仅为兼容 MainComponent 的接线而保留（不再被调用）。
    std::function<void()> OnOpenMcp;
    // 第 66 轮（用户要求"做一个界面让用户可以和 AI 工具对话和指派任务"）：
    // **常驻**入口 —— 不再藏进可折叠组，否则用户找不到（说明书就吃过这个亏）。
    std::function<void()> OnOpenAiChat;
    // 第 26 轮（输入链路）：MIDI 输入设备开关 / 节拍器开关。
    std::function<void (bool enabled)> OnToggleMidiInput;
    std::function<void (bool enabled)> OnToggleMetronome;
    // 第 39 轮：电脑键盘钢琴开关（开=字母键盘弹琴、空格变延音踏板）。
    std::function<void (bool enabled)> OnToggleKeyboardPiano;
    // 第 47 轮（用户要求"录制自动化"）：**写自动化**开关。
    // 打开后播放时手动动旋钮，就在当前拍位写入控制点（详见 MainComponent 的实现）。
    std::function<void (bool enabled)> OnToggleAutomationWrite;
    // 播放按钮（MainComponent 注入：整曲语义，先清焦点模式）。
    std::function<void (bool playing)> OnPlayToggled;
    // 第 51 轮（Tap Tempo）：敲出的速度（BPM），由 MainComponent 写进模型。
    std::function<void (double bpm)> OnTapTempo;
    // 第 34 轮：录音按钮（MainComponent 注入：armed 轨校验 + 自动开 MIDI 输入 + 起播）。
    std::function<void (bool recording)> OnRecordToggled;
    // 第 83 轮 A16：播放头位置（拍）。MainComponent 注入引擎读数，
    // TransportBar 不直接依赖 AudioEngine。
    std::function<double()> OnGetPlayheadBeats;
    // 第 83 轮 A3：撤销 / 重做。MainComponent 目前没有 Ctrl+Z / Ctrl+Y 入口，
    // 本轮按钮禁用 + TODO（见 TransportBar.cpp），回调暂不注入，留待接入时复用同一入口。
    std::function<void()> OnUndo;
    std::function<void()> OnRedo;
    // 第 93 轮（用户第 2 项）：片段切割模式开关（「编辑」组里的 toggle）。
    std::function<void (bool)> OnToggleClipCut;
    // 由 MainComponent 反向同步（例如 Esc 退出切割模式时按钮要跟着弹起）。
    void SetClipCutToggleState (bool on);
    // 第 93 轮（用户第 1 项）：撤销/重做正式接入 —— 按钮启用状态随模型可用性走，
    // 避免"能点但没效果"的假按钮。
    void SetUndoRedoState (bool can_undo, bool can_redo);
    // 自动化目标拖拽落下（第 9 轮 P2-6）：鼠标屏幕坐标 + 目标规格。
    // MainComponent 注入：把屏幕坐标换算到时间线并命中自动化片段完成绑定。
    std::function<void (juce::Point<int> screen_pos, const juce::String& target)> OnAutomationTargetDropped;
    //==========================================================================
    // 第 103 轮 e（用户："拖动录音按钮到轨道头上会创建一个标记…目标只能有一个"）：
    // 录音按钮不再是"点了就开始"，而是**拖动源**：拖到某个轨道头松开 ->
    // 该轨成为唯一录音目标（点亮它的 ●）。落点用屏幕坐标交给 MainComponent 命中。
    // 没有目标时按钮仍可拖（不能 setEnabled(false)，否则收不到鼠标事件），
    // 但点击不会开始录音 —— 见 SetRecordAvailable / onClick。
    //==========================================================================
    std::function<void (juce::Point<int> screen_pos)> OnRecordTargetDropped;
    // 第 103 轮 e：MIDI 捕获（后台持续记录最近演奏，事后一键回收）。
    std::function<void()> OnCaptureMidi;
    // 是否有录音目标（决定点击录音按钮是否真的开始录）。
    bool IsRecordTargetReady() const noexcept { return _record_target_ready; }

private:
    void textEditorTextChanged (juce::TextEditor& editor) override;
    void textEditorReturnKeyPressed (juce::TextEditor& editor) override;
    void textEditorEscapeKeyPressed (juce::TextEditor& editor) override;
    void comboBoxChanged (juce::ComboBox* comboBoxThatHasChanged) override;
    void buttonClicked (juce::Button* button) override;

    void ApplyBpmFromEditor();
    void ApplyTimeSigNumFromEditor();
    int GetTimeSigNumForEdit() const;
    void UpdatePlayButtonText();
    // 第 83 轮 A16：按当前格式把播放头拍数渲染成读数（timerCallback 15Hz 刷新）。
    void RefreshPositionLabel();
    // 第 155 轮：BPM / 拍号读数的刷新体（timerCallback 与探针共用）。
    void RefreshBpmSigReadings();
    void TogglePositionFormat();
    // 第 106 轮：把用户输入的位置文本换算成拍并跳转（解析失败 = 只刷新读数）。
    void SeekFromPositionText (const juce::String& text);
    // 第 107 轮：时间读数的就地编辑器（替代 Label::setEditable 的模态实现）。
    void ShowPositionEditor();
    void CommitPositionEditor();
    void HidePositionEditor();
    void timerCallback() override;

    ProjectModel& _model;

    juce::Label _bpm_label;
    juce::TextEditor _bpm_editor;
    // 第 51 轮（补齐 DAW 差距）：Tap Tempo —— 点几下敲出速度。
    juce::TextButton _tap_button;
    august::TapTempo::Collector _tap_collector;
    juce::Label _bpm_unit;
    double _last_bpm = 0.0;   // 上次反馈到输入框的渲染 BPM（去抖）

    juce::Label _time_sig_label;
    juce::TextEditor _time_sig_num;   // 第 175 轮：直接输入（1–127）
    juce::Label _time_sig_separator;
    juce::ComboBox _time_sig_den;

    // 第 83 轮 A16：播放头位置读数（点击切换「分:秒.毫秒」/「小节.拍」）。
    juce::Label _position_label;
    // 第 124 轮：主界面上方常驻的显示格式切换（不再只藏在右键里）。
    juce::TextButton _position_format_button;
    bool _position_format_bars = false;
    // 第 107 轮：读数上覆盖的输入框（懒创建，见 ShowPositionEditor）。
    std::unique_ptr<juce::TextEditor> _position_editor;
    bool _hiding_position_editor = false;   // 防止 setVisible(false) -> onFocusLost 递归

    juce::TextButton _play_button;
    // 第 34 轮：录音（armed 轨 + MIDI 输入 + 走带运行时采集音符）。
    juce::TextButton _record_button;
    // 第 103 轮 e：录音按钮的拖放状态（不引入 DragAndDropContainer 继承）。
    juce::Point<int> _record_press_screen;
    bool _record_dragging = false;
    bool _suppress_record_click = false;
    bool _record_target_ready = false;
    // 第 103 轮 e：MIDI 捕获按钮。
    juce::TextButton _capture_midi_button;
    juce::TextButton _save_button;
    juce::TextButton _load_button;
    juce::TextButton _export_button;
    juce::TextButton _wave_button;
    juce::TextButton _groups_button;
    juce::TextButton _mixer_overview_button;
    // 第 112 轮：宏。
    juce::TextButton _macros_button;
    juce::TextButton _history_button;   // 第 161 轮：操作清单
    // 第 83 轮 A3：编辑组里的撤销 / 重做。本轮按钮置灰（MainComponent 无
    // Ctrl+Z / Ctrl+Y 入口），待接入后一起启用。
    juce::TextButton _undo_button;
    juce::TextButton _cut_button;   // 第 93 轮：片段切割模式
    juce::TextButton _redo_button;
    // 第 22 轮：文件管理器。
    juce::TextButton _files_button;
    // 第 26 轮：MIDI 输入 / 节拍器开关。
    juce::ToggleButton _midi_in_button;
    juce::ToggleButton _metronome_button;
    // 第 39 轮：电脑键盘钢琴（文本里带当前八度，如"⌨ 键盘 C4"）。
    juce::ToggleButton _keyboard_button;
    juce::ToggleButton _automation_write_button;   // 第 47 轮：写自动化
    // 第 33 轮：设置窗口入口。
    juce::TextButton _settings_button;
    // 第 66 轮：常驻「使用说明」。
    // 第 83 轮 A3：「AI 助手」挪进「工具」组；使用说明保持常驻
    //（第 55 轮它藏在默认折叠的组里，用户根本点不到）。
    juce::TextButton _manual_button;
    juce::TextButton _ai_button;

    //==========================================================================
    // 第 54 轮：可折叠组（头部按钮与子控件都仍是本类成员，ToolGroup 只做布局助手）。
    // 第 83 轮 A2/A3：按用途重排成四组 ——
    //   输入（MIDI/节拍器/键盘/写自动化）· 文件（存/开/导出/MCP）
    //   工具（波形/AI 助手/文件管理器）· 编辑（撤销/重做/编组）。
    // 删掉原「录制」「视图」两组；持久化 key 用 tools / edit（files 保留，auto/view 丢弃）。
    // 组头文字的小白点/箭头装饰由 ToolGroup::UpdateHeader 统一去掉。
    //==========================================================================
    juce::TextButton _group_header_input { juce::String (u8"输入") };
    juce::TextButton _group_header_files { juce::String (u8"文件") };
    juce::TextButton _group_header_tools { juce::String (u8"工具") };
    juce::TextButton _group_header_edit  { juce::String (u8"编辑") };
    august::ToolGroup _group_input;
    august::ToolGroup _group_files;
    august::ToolGroup _group_tools;
    august::ToolGroup _group_edit;

    //==========================================================================
    // 第 139 轮（用户："让主界面顶部栏也用列表式"）：
    // 四个折叠组换成四个下拉列表（与钢琴窗顶栏同一套交互）。组本身与全部命令按钮
    // 仍是成员、逻辑一行没动 —— 菜单项只是替用户去点那颗（隐藏的）按钮，
    // 所以不存在"菜单里能做、按钮做不到"的两套行为。
    //==========================================================================
    juce::TextButton _menu_input { juce::String (u8"输入 ▾") };
    juce::TextButton _menu_files { juce::String (u8"文件 ▾") };
    juce::TextButton _menu_tools { juce::String (u8"工具 ▾") };
    juce::TextButton _menu_edit  { juce::String (u8"编辑 ▾") };
    void ShowTopMenu (int which);   // 0=输入 1=文件 2=工具 3=编辑

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TransportBar)
};

} // namespace august
