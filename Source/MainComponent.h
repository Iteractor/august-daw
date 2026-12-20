#pragma once

#include <JuceHeader.h>

#include <map>
#include <functional>
#include "Model/ProjectModel.h"
#include "Audio/AudioEngine.h"
#include "UI/TransportBar.h"
#include "UI/TrackListComponent.h"
#include "UI/MixerOverviewWindow.h"
// 第 112 轮：宏功能界面。
#include "UI/MacroWindow.h"
// 第 113 轮：丢失插件重寻（类型用在方法签名里，头文件需要完整定义）。
#include "Plugins/MissingPluginFinder.h"
#include "UI/TimelineComponent.h"
#include "UI/TabbedShell.h"   // 第 169 轮：标签页式工作区
#include "UI/PianoRollComponent.h"
#include "UI/NodeGraphEditor.h"
#include "UI/GroupManagerWindow.h"
#include "UI/PatternEditorWindow.h"
#include "UI/AutomationEditorWindow.h"
#include "UI/EnvEditorWindow.h"
// 第 54 轮：音频片段编辑器（双击音频片段打开）。
#include "UI/AudioClipEditorWindow.h"
// 第 55 轮：程序内使用说明书。
#include "UI/ManualWindow.h"
// 第 66 轮：应用内 AI 助手（对话 + 指派任务，直接改当前工程）。
#include "UI/AiChatWindow.h"
// 第 22 轮：文件管理器窗口（拖音频到音轨 / 拖 .vst3 到节点图）。
#include "UI/FileBrowserWindow.h"
// 第 33 轮：设置窗口（常规 / MIDI 设备）。
#include "UI/SettingsWindow.h"
// 第 39 轮：电脑字母键盘当钢琴（用户给定键位方案）。
#include "KeyboardPiano.h"

// 第 137 轮：丢失插件清单窗口（只用到指针，前置声明即可）。
namespace august::ui { class MissingPluginDialog; }
// 第 140 轮：启动时的"最近打开"面板（StartupEntry 用在方法签名里，需要完整定义）。
#include "UI/StartupPanel.h"

// 第 64 轮（MCP P4）：本机 TCP 服务（设置里打开后，AI 可连正在运行的宿主）。

namespace august::mcp
{
class McpServer;
class McpSession;
class McpTcpServer;
}

// MainComponent 在全局命名空间里，成员类型写 `mcp::Xxx` 需要这个别名。
namespace mcp = august::mcp;

// 第 161 轮：操作清单窗口（定义在 UI/HistoryPanelWindow.h）。
namespace august { class HistoryPanelWindow; class ShortcutSettingsWindow; }

//==============================================================================
// 第 130 轮：频谱横坐标的**唯一**真相源。
// 叠加层 / 堆叠层 / 顶层白线三处必须共用它 —— 第 129 轮只改了白线
// （首段贴左、末段贴右），另外两处仍是"段中心 (i+0.5)/n"，4 段时
// 横向错开整整 1/8 宽，蓝色堆叠层看起来戳出白线、右侧留白。
//==============================================================================
namespace august
{
inline float SpectrumBandX (int plot_x, int plot_w, int i, int n) noexcept
{
    return (float) plot_x
         + (float) i / (float) juce::jmax (1, n - 1) * (float) plot_w;
}

// 第 130 轮探针用：离屏截图时注入固定频段数据（正常运行时不调用）。
void DebugInjectSpectrumBands (std::vector<std::vector<float>> bands, int num_bands);
void DebugClearSpectrumBands();
}

//==============================================================================
// 主界面：顶栏 TransportBar，左侧轨道栏，右侧时间线。
// 同时持有钢琴窗窗口/节点图编辑器窗口（同一时间各最多一个），并注入打开回调。
//==============================================================================
// 第 116 轮（用户参考图 2："在任何轨道头的右侧可以拖动轨道头区与编辑区的分界，
// 所有轨道头同步变长变短"）。
//
// 只做一件事：在左侧轨道栏右缘放一条 6px 的拖拽条，拖动时把新宽度交给宿主，
// 由宿主重排（左侧轨道栏 + 右侧时间线一起变宽变窄）。
// 不做"双击复位/右键菜单"这类附加功能，保持与参考图一致的最小实现。
//==============================================================================
class HeaderDividerComponent final : public juce::Component
{
public:
    HeaderDividerComponent() { setMouseCursor (juce::MouseCursor::LeftRightResizeCursor); }

    // 拖动中：返回"按下的宽度 + 水平位移"的绝对值，由宿主夹住范围。
    std::function<void (int)> OnResize;
    // 宿主每次 resized 时把当前宽度同步进来（作为拖动的基准）。
    void SetCurrentWidth (int w) noexcept { _current_width = w; }

    void paint (juce::Graphics& g) override
    {
        // 默认只画一条极淡的分界线；鼠标悬停/拖动时变亮，提示"这里能拖"。
        const auto t = august::ui::Theme::Current();
        g.setColour (_hover ? t.accent.withAlpha (0.55f) : t.grid_line.withAlpha (0.35f));
        g.fillRect (getWidth() / 2 - 1, 0, 2, getHeight());
    }

    void mouseEnter (const juce::MouseEvent&) override { _hover = true; repaint(); }
    void mouseExit (const juce::MouseEvent&) override { _hover = false; repaint(); }

    void mouseDown (const juce::MouseEvent&) override
    {
        _hover = true;
        // 第 117 轮（用户："拉伸分界线完全不符合操作逻辑"）：
        // 旧实现每次拖动都拿 `_current_width + 位移`，而 `_current_width` 会在
        // resized() 里被改成新宽度 → 同一个位移被反复累加，越拖越快、鼠标和分界错位。
        // 现在按下时记住起始宽度，整个拖动过程只用 `起点 + 总位移`。
        _drag_start_width = _current_width;
        repaint();
    }

    void mouseDrag (const juce::MouseEvent& event) override
    {
        if (OnResize != nullptr)
            OnResize (_drag_start_width + event.getDistanceFromDragStartX());
    }

private:
    int _current_width = 0;
    int _drag_start_width = 0;
    bool _hover = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (HeaderDividerComponent)
};

class MainComponent final : public juce::Component,
                            public juce::KeyListener,
                            private juce::Timer
{
public:
    MainComponent();
    ~MainComponent() override;

    void resized() override;
    // 空格 = 播放/停止（子组件未处理时冒泡到这里）。
    bool keyPressed (const juce::KeyPress& key) override;
    // 第 27 轮：同一个"快捷键表"也挂到每个编辑器窗口上（见 AttachShortcuts）。
    // 为什么需要：钢琴窗/节点图/Pattern 各自是**独立的顶层窗口**，按键只会冒泡到
    // 自己那个窗口的顶层，不会跨窗口跑到主界面来。不挂的话"在钢琴窗里按 Ctrl+S"
    // 就没反应 —— 而那恰好是用户最常按的时候。
    bool keyPressed (const juce::KeyPress& key, juce::Component* originating_component) override;

    // 第 27 轮：命令行 / 双击 .jhost 启动时直接打开一个工程（由 Main.cpp 调用）。
    // （也用于自动化测试：`August.exe <工程.jhost>` 就能把工程装载起来。）
    void OpenProjectFileOnStartup (const juce::File& file);

    // 第 140 轮（用户："按下试听键的同时最小化窗口，声音不停止"）：
    // 窗口最小化 / 程序退到后台时，把"按住鼠标才响"的试听音统一收掉
    // （鼠标松开的消息永远到不了，只能在这里兜）。
    void ReleasePreviewNotes();

private:
    // 第 18 轮（崩溃修复）：引擎 -> 模型 的单向同步定时器。
    // 音频线程只写原子量（播放头/播放状态），本回调在**消息线程**把值搬进模型，
    // 保证 ProjectModel 的 ValueTree 永远只被消息线程写（这是修掉
    // "播放中做任何编辑都崩溃" 的关键）。约 60Hz，肉眼无差别。
    void timerCallback() override;
    // 第 108 轮：氛围灯 —— 读主输出峰值，把整套主题色推向用户设置的目标色。
    void UpdateAmbienceTheme();

    // 第 23 轮（自我迭代 ②）：自动保存。
    //
    // 为什么需要：这个 DAW 曾经因为"音频线程踩模型"而随机崩溃；
    // 插件崩溃/设备异常也可能让进程直接死掉 ——
    // 用户手上一小时的编曲就没了。自动保存把损失上限压到"一个间隔"。
    //
    // 设计取舍（都是为了不打扰编辑）：
    //   · 只写 `%APPDATA%/August/autosave/`，**绝不**碰用户自己的工程文件
    //     （避免"我什么都没按，文件怎么被改了"的惊吓）；
    //   · **播放中不写**：SaveToFile 是整棵树的 JSON 序列化，跑在消息线程上，
    //     会拖慢当拍的消息泵、影响音频回调的实时性；
    //   · 空工程不写；
    //   · 只保留最近 kAutosaveKeepCount 份，磁盘占用有界；
    //   · 失败只记日志、不弹窗（后台任务不该打断用户）。
    // 恢复方式："打开工程"选 autosave 目录里最近一份即可。
    void MaybeAutosave();
    void PruneAutosaveFolder (const juce::File& folder) const;

    // 【第 24 轮·堆损坏修复】延迟释放已完成的 FileChooser。
    //
    // 为什么不能直接 `_pending_choosers.clear()`：这些 unique_ptr 持有的 FileChooser
    // **正在执行它自己的回调**（`launchAsync(callback)` 的 callback 就是调用点），
    // 在回调里销毁它 = 回调返回后 JUCE 继续使用已释放的对象 = use-after-free
    // （典型症状就是退出时 CRT 报 HEAP CORRUPTION）。
    // 这里改成丢到消息循环的下一次迭代再清，并用 SafePointer 兜住"此时
    // MainComponent 已被销毁"的情况。
    void ClearFinishedChoosersAsync();

    void OpenPianoRoll (int track_id);
    // pattern_parent_clip_id：钢琴窗片段所在 pattern 的片段 id（-1 = 非 pattern 内）。
    void OpenPianoRollForClip (int track_id, int clip_id, int pattern_parent_clip_id = -1);
    void OpenDrumGrid (int track_id, int clip_id, int pattern_parent_clip_id = -1);
        // 第 113 轮：丢失插件的处理入口。
    // 第 137 轮（用户："打开工程时让用户选择自动寻找还是手动匹配，自动配不到的
    // 也要让手动匹配/放弃"）：改成打开一张清单窗口，不再"一问一答"。
    // round 用来限制"应用后仍有缺失 → 再开一次"的轮数，避免无限循环。
    void OfferMissingPluginSearch (const juce::StringArray& load_warnings, int round = 0);
    void ShowLoadWarnings (const juce::StringArray& warnings);
    void OpenPatternEditor (int track_id, int clip_id);
    void ClosePatternEditorForTrack (int track_id);
    void OpenAutomationEditor (int track_id, int clip_id);
    void CloseAutomationEditorForClip (int track_id, int clip_id);
    // 第 13 轮：env 节点包络编辑器（节点图双击/右键打开）。
    void OpenEnvEditor (int track_id, august::MixNodeID node_id);
    // 第 54 轮（用户要求）：双击音频片段 → 打开该片段的波形编辑器。
    void OpenAudioClipEditor (int clip_id);
    // 第 55 轮：音频录制结束后的**结果答复**（成功/失败都要说清楚）。
    void ReportAudioRecordingResult();
    void CloseEnvEditorForTrack (int track_id);
    // 自动化目标拖拽落下：屏幕坐标 -> 时间线命中自动化片段 -> 绑定（第 9 轮 P2-6）。
    void HandleAutomationTargetDrop (juce::Point<int> screen_pos, const juce::String& target);
    // 第 103 轮 e：录音按钮拖到轨道头 -> 设为唯一录音目标。
    void HandleRecordTargetDrop (juce::Point<int> screen_pos);
    // 第 103 轮 e：「捕获 MIDI」按钮 -> 把后台记录的最近演奏落成片段（结果必须可见）。
    void HandleCaptureMidi();
    // 捕获目标轨：录音目标 > 主选中乐器轨 > 第一支乐器轨。
    int ResolveCaptureTargetTrack() const;
    void OpenNodeGraphPluginEditor (int track_id, august::MixNodeID node_id);
    void ClosePluginEditorForTrack (int track_id);
    void OpenNodeGraph (int track_id);
    // 第 58 轮（插件库双击）：把插件加到**当前选中轨**的节点图。
    void AddPluginFromLibrary (const juce::String& plugin_path, const juce::String& plugin_name);
    void CloseNodeGraphForTrack (int track_id);

    void OpenGroupManager();
    void OpenMixerOverview();   // 第 104 轮
    void OpenMacros();          // 第 112 轮：宏功能界面
    // 第 161 轮：操作清单面板（持久化在 <工程名>.august-history.jsonl）。
    void OpenOperationLog();
    // 第 162 轮（用户 #12）：把选中的片段范围离线渲染成新音轨。
    void BounceSelectedClipToTrack();
    // 第 172 轮：把当前循环选区（连同混响/延迟尾音）离线渲染成新音轨。
    void RenderLoopToNewTrack();
    // 第 162 轮（用户 #11）：快捷键自定义面板。
    void OpenShortcutSettings();
    // 第 162 轮：让本机其它 agent 可以接入 MCP。
    void OpenMcpAccess();
    bool HandleConfiguredShortcut (const juce::KeyPress& key);
    // 第 22 轮（用户要求）：文件管理器窗口（浏览磁盘 + 拖放导入）。
    void OpenFileBrowser();
    // 第 169 轮：插件库独立成标签页（与文件浏览器同一个窗口类，但各自一个实例）。
    void OpenPluginLibrary();
    void HandleFileBrowserImport (const juce::File& file);
    // 第 169 轮：标签页工作区辅助。
    void LayoutMainEditor();
    void DockWindowContent (const juce::String& type, const juce::String& title,
                            juce::DocumentWindow& win, const juce::String& home,
                            bool stretch, bool closable, std::function<void()> onCloseRequest);
    void DockOwnedWindow (const juce::String& type, const juce::String& title,
                          std::unique_ptr<juce::DocumentWindow> window,
                          const juce::String& home, bool stretch);
    // 第 172 轮：每个工具可设为「独立窗口」。这几个辅助负责
    // ① 把窗口显示成桌面独立窗 ② 标签页 ↔ 独立窗口 双向切换 ③ 重新置前。
    struct ToolDockInfo
    {
        juce::String title;
        juce::String default_home;
        bool stretch = true;
        bool closable = true;
        std::function<void()> on_close;
    };
    void ShowToolWindowStandalone (juce::DocumentWindow& win, bool recentre);
    void DetachToolToStandalone (const juce::String& type);
    void DockExistingTool (const juce::String& type, const juce::String& home);
    void ActivateToolTabOrWindow (const juce::String& type, bool stretch);
    // 第 33 轮（用户要求）：设置窗口（常规 / MIDI 设备两栏目）。
    void OpenSettings();
    // 第 171 轮：菜单 / 设置「恢复默认布局」共用；设置里改工具默认浏览器。
    void ResetBrowserLayout();
    // 第 175 轮：每个工程的浏览器状态（标签布局 + 文件浏览器当前目录）。
    juce::String GetProjectBrowserStateStoreKey() const;
    void SaveBrowserStateForCurrentProject();
    void RestoreBrowserStateForCurrentProject();
    void ApplyToolBrowserHome (const juce::String& type, const juce::String& home);
    // 第 173 轮：设置里改浏览器布局 —— 工具实际归属解析 / 预设 / 命名方案。
    juce::String ResolveToolBrowserHome (const juce::String& type, const juce::String& default_home) const;
    void ApplyLayoutPreset (const juce::String& preset_id);
    void SaveLayoutScheme (const juce::String& name);
    void ApplyLayoutScheme (const juce::String& name);

    // 第 64 轮：按设置启停本机 MCP TCP 服务（设置窗口关掉后调用一次）。
    void RefreshMcpTcpService();
    // 播放按钮（第 7 轮）：按模式启动/停止播放。
    // 第 8 轮：模式由所在窗口决定（钢琴窗：主时间线片段 = Segment、pattern 内 = Pattern；
    // Pattern 编辑器 = Pattern），MainComponent 只按窗口判断模式。
    // 第 92 轮：`loop_whole` = 钢琴窗"听全部"（整曲循环），其它入口保持原语义。
    void HandlePlayRequest (august::AudioEngine::PlayMode mode, int track_id, int clip_id,
                            bool loop_whole = false);
    void SaveProject();
    void LoadProject();
    //==========================================================================
    // 第 166 轮（用户："新建工程/打开工程不提示工程未保存"）。
    //
    // 以前只有「关窗口」会问保存（Main.cpp 的 closeButtonPressed），新建/打开
    // 直接把旧工程丢掉 —— 用户改了半小时，手滑点了「打开工程」，全没了。
    // 现在这两条入口都先过这道闸：脏 → 保存 / 不保存 / 取消；干净 → 直接执行。
    // 「保存」走完（含另存为）再执行 action；另存为被取消 / 保存失败 → **不执行**
    // （否则等于"点了取消却还是把工程换掉了"）。
    //==========================================================================
    void ConfirmDiscardUnsaved (const juce::String& what, std::function<void()> action);
    void ChooseAndOpenProject();
    void CreateAndLoadNewProject();
    // 「保存后继续」的挂起动作（SaveModelToFile 成功后在下一次消息循环执行）。
    std::function<void()> _after_save_action;
    // 第 139 轮（用户："给「文件」下新增「新建」"）：清成一份空工程。
    // 实现上走"临时默认工程文件 → 既有加载流程"，复用解码/停播/关窗/清撤销那一整套
    // 已经验证过的步骤，而不是再写一份"清空模型"的半套逻辑。
    void NewProject();
    void ExportProject();
    // 第 178 轮：导出保存对话框 + 渲染（wav / ogg / mp3；从 ExportProject 菜单回调抽出）。
    void LaunchExportSaveDialog (const juce::String& extension);
    // 第 146 轮（交付管线）：分轨导出（主总线 + 每轨一个 WAV）。
    void ExportProjectStems();
    // 第 146 轮（交付管线）：冻结 / 解冻一条轨道（含遮罩与结果提示）。
    void FreezeTrackFromUi (int track_id);
    void UnfreezeTrackFromUi (int track_id);
    // 第 51 轮（补齐 DAW 差距）：导出标准 MIDI 文件（乐器轨音符）。
    void ExportProjectToMidi();
    void ShowWaveformWindow();
    // 第 55 轮（用户要求）：打开内嵌的使用说明书。
    // 第 79 轮：`section` = 要跳到哪一节（各窗口右上角「书」按钮传入）。
    void OpenManual (const juce::String& section = juce::String());

    //==========================================================================
    // 第 66 轮（用户要求"做一个界面让用户可以和 AI 工具对话和指派任务"）：
    // 应用内 AI 助手 = 聊天窗 + **进程内 MCP 工具**（与 TCP 那套是同一份实现）。
    //
    //   · `_ai_server` 延迟创建：没人打开 AI 窗就不建工具表、不占资源；
    //   · 会话 `SetAllowProjectLoad(false)`：和 TCP 活会话同一条安全约定
    //     （运行中换工程会打乱界面持有的引用）；
    //   · 工具执行在**消息线程**（AI 窗的事件回调里）——模型非线程安全。
    //==========================================================================
    void OpenAiChat();
    void EnsureAiServer();
    std::vector<august::ai::AiToolSpec> BuildAiToolSpecs();
    juce::String BuildAiProjectContext();

    // 第 65 轮（用户："让用户能更简单地使用 MCP"）：
    //   OpenMcpManual        —— 直接打开 docs/MCP使用说明.md（复用说明书窗口）；
    //   MakeMcpClientConfig  —— 生成"复制即可粘贴"的客户端配置（含真实 exe 与工程路径）。
    void OpenMcpManual();
    juce::String MakeMcpClientConfig() const;

    //==========================================================================
    // 第 27 轮（用户要求）：保存语义拆成两条路。
    //
    //   · Ctrl+S       → SaveProjectToCurrent()：**直接写当前打开的那个工程文件**，
    //                    不弹对话框（改一点存一点时最顺手）；
    //   · 顶栏"保存"键 → SaveProjectAs()：永远是"另存为"（选路径 / 换名字）。
    //
    // "当前工程"记录在 _current_project_file：加载成功后填、另存成功后填。
    // 还没存过盘（或新建工程）时 Ctrl+S 会自动退化成另存为。
    void SaveProjectToCurrent();
    void SaveProjectAs();
    // Ctrl+S / Ctrl+Shift+S 的处理（主界面与编辑器窗口共用）。
    // 只认这两个组合，别的键一律返回 false 放行 —— 尤其是**不要**在这里吃空格，
    // 否则钢琴窗/Pattern 的"空格试听"会被主界面的全局监听抢先截走。
    bool HandleSaveShortcut (const juce::KeyPress& key);
    // 第 93 轮（用户第 1 项）：撤销/重做 —— Ctrl+Z / Ctrl+Shift+Z / Ctrl+Y。
    // 返回 true = 这个键被撤销系统吃掉，不要再往下传。
    bool HandleUndoShortcut (const juce::KeyPress& key);
    // 执行一次撤销/重做，并把界面/引擎同步到新模型（撤销可能整棵子树替换）。
    void PerformUndoRedo (bool is_undo);
    // 顶栏按钮的可用状态（只在变化时写，避免每帧 setEnabled 触发重绘）。
    void RefreshUndoRedoState();
    bool _last_can_undo = false;
    bool _last_can_redo = false;
    // 把一个编辑器窗口接上快捷键监听（窗口是独立顶层窗口，按键不跨窗口冒泡）。
    void AttachShortcuts (juce::Component& window);
    // 实际落盘（两条路共用）：捕获插件状态 → 写文件 → 成功则记录工程路径并清掉恢复文件。
    bool SaveModelToFile (const juce::File& file, bool was_save_as);

    // 从指定文件加载工程（把原来只存在于 FileChooser 回调里的一大段逻辑抽出来，
    // 这样"崩溃恢复"也能复用同一套加载流程）。
    // associate_with：加载成功后要记成"当前工程"的路径。留空 = 就用 file 本身。
    // （恢复文件不是用户的工程，需要把原工程路径记回去。）
    void LoadProjectFromFile (const juce::File& file,
                              const juce::File& associate_with = juce::File(),
                              bool as_new_project = false);
    // （OpenProjectFileOnStartup 是 public，见上面。）

    //==========================================================================
    // 第 27 轮：崩溃保护（防工程丢失）。
    //
    // 三层保险：
    //   ① **周期性恢复快照**：每 20 秒把工程写进固定名字的恢复文件
    //      （`%APPDATA%/August/recovery/crash-recovery-<工程名>.jhost`）—— 这是主力，
    //      即使进程被强杀 / 蓝屏，最多也只丢 20 秒的工作；
    //      **按工程分开命名**（第 28 轮修的覆盖 bug）：固定名会被"打开另一个工程"顶掉。
    //   ② **崩溃处理器里再存一次**：AppLog 的 SEH/terminate 处理器会回调
    //      WriteRecoverySnapshot(true)（见 AppLog::SetEmergencySaveHandler）；
    //   ③ **下次启动时提示恢复**：发现恢复文件比原工程新就弹窗问"恢复 / 丢弃"。
    // 正常保存成功后会把恢复文件删掉（②③ 都只在"真的没存盘"时才有意义）。
    bool WriteRecoverySnapshot (bool force);
    // 删除"当前工程"的恢复文件（只删它自己的，别的工程不碰）。
    void ClearRecoveryFiles();
    // 删除指定词干的恢复文件（另存为时清理旧文件名那一份）。
    void ClearRecoveryFilesForStem (const juce::String& stem);

    //==========================================================================
    // 第 140 轮（用户："现在有时正常退出也会弹出崩溃恢复提示"）。
    //
    // 旧实现只看"恢复文件比原工程新"，于是**正常关窗口**（改了没存 / 或者根本
    // 没改）也会被判成崩溃 —— 因为恢复快照每 20 秒无条件写一次，退出时又故意
    // 不删。真正的判据应该是"进程有没有走完退出流程"：
    //   · 启动时放一个 session.lock；
    //   · 正常退出（析构）时删掉它；
    //   · 下次启动如果它还在，才是真崩溃。
    // 无论哪种情况都不再弹模态窗，改为在启动面板里列出来（用户主动选才恢复）。
    //==========================================================================
    // 返回 true = 上次进程没有正常退出（session.lock 还在）。
    bool ArmSessionLock();
    void ClearSessionLock();
    juce::File GetSessionLockFile() const;

    // 启动面板的条目：最近工程 + 未保存就关闭的工程 + 崩溃恢复快照。
    std::vector<august::ui::StartupEntry> CollectStartupEntries();
    void ShowStartupPanel();
    void HideStartupPanel();
    juce::File GetRecoveryFolder() const;
    // 第 167 轮：把恢复快照目录在系统文件管理器里打开（菜单入口用）。
    void OpenRecoveryFolder();
    // 第 167 轮：全局概览条的唯一开关（快捷键 / 数字键 / 菜单都走这一个）。
    void ToggleTimelineMinimap();
    // 确保恢复目录已创建（懒初始化，只试一次）。返回"目录可用"。
    bool EnsureRecoveryFolder();
    // 第 28 轮：恢复文件的"词干" = `crash-recovery-<工程名>`。
    // 按工程分开命名，避免"打开另一个工程"把上一个工程尚未保存的恢复快照覆盖掉
    // （第 27 轮用固定名，实测踩到过这个数据丢失事故）。
    juce::String GetRecoveryStem() const;

    static constexpr int kTransportBarHeight = 44;
    // 第 116 轮：默认宽度不变，但改成可拖拽的成员（参考图 2 的分界拖拽）。
    static constexpr int kTrackListWidth = 200;
    static constexpr int kTrackListWidthMin = 96;   // 第 124 轮：可缩得更小
    static constexpr int kTrackListWidthMax = 460;
    int _track_list_width = kTrackListWidth;
    HeaderDividerComponent _header_divider;

    //==========================================================================
    // 第 169 轮：标签页式工作区。
    //   · 主编辑区（轨道栏 + 分界条 + 时间线）装进一个普通容器，作为常驻标签页；
    //   · 其它工具窗口不再各自弹顶层窗，而是把内容组件放进对应区域的标签页里。
    //==========================================================================
    struct MainEditorHost final : public juce::Component
    {
        std::function<void()> onResized;
        void resized() override { if (onResized != nullptr) onResized(); }
    };
    MainEditorHost _main_editor_host;
    std::unique_ptr<august::ui::TabbedShell> _tabbed_shell;
    juce::String _saved_tab_layout;   // 构造时读到的布局记忆（决定是否套用默认激活项）
    std::map<juce::String, std::unique_ptr<juce::DocumentWindow>> _docked_owned_windows;
    // 第 172 轮：工具窗口 → 停靠信息（用于标签页与独立窗口之间来回切换）。
    std::map<juce::String, ToolDockInfo> _tool_dock_info;
    std::map<juce::String, juce::Component::SafePointer<juce::DocumentWindow>> _tool_windows;

    august::ProjectModel _model;
    august::AudioEngine _audio_engine;
    juce::Label _toast_label;
    juce::uint32 _toast_until_ms = 0;
    august::TransportBar _transport_bar;
    august::TrackListComponent _track_list;
    // 第 103 轮 e：项目至今没有任何 TooltipWindow 实例 —— 所有 setTooltip()
    // 都是死代码（鼠标悬停从未显示过）。这里挂一个到主组件（Desktop 全局鼠标
    // 监听，独立窗口里的轨道头也能用到），500ms 弹出。
    juce::TooltipWindow _tooltip_window { this, 500 };
    august::TimelineComponent _timeline;

    //==========================================================================
    // 第 39 轮（用户要求）：电脑字母键盘当钢琴。
    //   · 键位映射在 `KeyboardPiano` 里（纯逻辑，可测）；
    //   · 这里用 60Hz 的 timerCallback **轮询物理按键状态**来判断按下/松开 ——
    //     比 keyPressed/keyStateChanged 更稳：不会漏 keyUp（JUCE 的
    //     keyStateChanged 在失焦/输入法切换时会丢事件），失焦时也会自动"全松开"；
    //   · keyPressed 只负责**吃掉**这些键（否则空格仍然是播放/停止、字母会触发别的快捷键）。
    //==========================================================================
    august::KeyboardPiano _keyboard_piano;
    // 第 47 轮（用户要求"录制自动化"）：写自动化开关（默认关）。
    bool _automation_write_enabled = false;
    // 写点节流（毫秒）—— 拖动旋钮每秒几十个事件，全写会每事件一次全量快照重建。
    double _last_automation_write_ms = 0.0;
    //==========================================================================
    // 第 52 轮（用户反馈"录制自动化时旋钮一直被自动化片段控制"）：
    // 把自动化写入抽成**共用方法**（原先只写在轨道头旋钮的回调里），
    // 这样节点图参数旋钮、插件原生界面手势都能走同一条录制路径。
    //   · target  —— 与自动化绑定一致的目标串；
    //   · value01 —— 曲线量纲（音量/插件参数 0..1；声像 0..1，内部再 ×2-1）。
    //==========================================================================
    void WriteAutomationFromManualEdit (const juce::String& target, double value01);
    // "手动遮挡"的松手保持：最后一次手动操作的时刻（毫秒）。
    // 松手后**不立刻**撤销遮挡，而是等 kManualTouchHoldMs 静默期再交还自动化 ——
    // 否则松手瞬间曲线就把值拽回去，听感/手感都像"没让位"。
    double _manual_touch_last_ms = 0.0;
    // 松手保持时长（毫秒）。够短（不耽误自动化接管），够长（不与手感打架）。
    // 第 57 轮（用户："极小幅度变化后又被控制"）：400ms 太短 —— 用户拧完旋钮、
    // 手还没离开鼠标，曲线就把它拽回去了。放宽到 1.5 秒，让手动值明显站得住。
    static constexpr double kManualTouchHoldMs = 1500.0;
    static constexpr double kNoPluginGesture = -1.0;   // 未使用（保留语义清晰）
    //==========================================================================
    // 第 53 轮（用户报告"关闭程序时会崩溃"）：上次退出时"卸载插件崩了"的那个插件。
    // 崩溃已被 SEH 兜住（进程不再崩），但用户需要知道是哪个插件 —— 启动后提示**一次**。
    //==========================================================================
    bool _teardown_crash_warning_shown = false;
    // 第 138 轮：上次在"恢复插件音色"时被强杀过 —— 启动时提示一次，并把那个插件
    // 拉进"跳过状态恢复"名单（详见 AppSettings.h）。用户可在弹窗里选"本次跳过全部"。
    void RecoverFromHungPluginStateRestore();
    bool _hung_restore_checked = false;   // 只查一次（同 _teardown_crash_warning_shown）
    bool _skip_all_plugin_state_next_load = false;
    // 第 87 轮：工程加载防重入（加载期间泵消息，用户可能又点一次"打开"）。
    bool _project_loading = false;
    void MaybeWarnAboutTeardownCrash();
    bool _keyboard_piano_enabled = true;          // 默认开启（可随时用顶栏按钮关掉）
    int _keyboard_last_base_note = 60;            // 顶栏按钮显示八度用（只在变化时刷）
    std::map<int, bool> _keyboard_piano_key_state;   // 按键 → 上一拍是否按下
    void PollKeyboardPiano();
    void SetKeyboardPianoEnabled (bool enabled);
    // 把键盘产生的 MIDI 送去引擎（与真实 MIDI 设备同一条通道）。
    void FlushKeyboardPianoMidi (juce::MidiBuffer& buffer);
    std::unique_ptr<juce::DocumentWindow> _piano_roll_window;
    // 第 113 轮：鼓机窗口（与钢琴窗互斥，同一时刻只开一个）。
    std::unique_ptr<juce::DocumentWindow> _drum_grid_window;
    std::unique_ptr<juce::DocumentWindow> _plugin_editor_window;
    std::unique_ptr<juce::DocumentWindow> _node_graph_window;
    // 第 58 轮（插件库）：节点图编辑器的弱引用。
    // SafePointer 在组件被销毁时自动置空 —— 不用担心悬垂。
    juce::Component::SafePointer<august::NodeGraphEditorComponent> _node_graph_editor;
    std::unique_ptr<juce::DocumentWindow> _group_manager_window;
    // 第 137 轮：丢失插件清单窗口（工程加载后可能弹出来）。
    std::unique_ptr<august::ui::MissingPluginDialog> _missing_plugin_dialog;
    // 第 22 轮：文件管理器窗口。
    std::unique_ptr<juce::DocumentWindow> _file_browser_window;
    std::unique_ptr<juce::DocumentWindow> _plugin_library_window;   // 第 169 轮：插件库标签页
    std::unique_ptr<juce::DocumentWindow> _pattern_editor_window;
    std::unique_ptr<juce::DocumentWindow> _waveform_window;
    // 第 104 轮：大混音界面（全部节点总览；单例复用，点编辑组「混音台」开关）。
    std::unique_ptr<august::MixerOverviewWindow> _mixer_overview_window;
    // 第 112 轮：宏窗口（单例，关闭只隐藏）。
    std::unique_ptr<august::MacroWindow> _macro_window;
    // 第 161 轮：操作清单窗口（同一时间只开一个）。
    std::unique_ptr<august::HistoryPanelWindow> _history_window;
    std::unique_ptr<august::ShortcutSettingsWindow> _shortcut_window;
    std::unique_ptr<juce::DocumentWindow> _automation_editor_window;
    std::unique_ptr<juce::DocumentWindow> _env_editor_window;
    // 第 54 轮：音频片段编辑器窗口（同时只开一个）。
    std::unique_ptr<juce::DocumentWindow> _audio_clip_editor_window;
    int _audio_clip_editor_clip_id = -1;
    // 第 33 轮：设置窗口（常规 / MIDI 设备两栏目）。
    std::unique_ptr<juce::DocumentWindow> _settings_window;
    // 第 64 轮（MCP P4）：TCP 服务（仅当设置里打开）。销毁顺序靠声明顺序保证：
    // tcp -> server -> session（反过来会用到已销毁的对象）。
    std::unique_ptr<mcp::McpSession> _mcp_session;
    std::unique_ptr<mcp::McpServer> _mcp_server;
    std::unique_ptr<mcp::McpTcpServer> _mcp_tcp;
    // 第 66 轮（应用内 AI 助手）：进程内会话 + 工具表 + 聊天窗。
    // 声明顺序 = 销毁的逆序：窗口先死，会话/工具表后死（回调不会碰到已销毁的工具）。
    std::unique_ptr<mcp::McpSession> _ai_session;
    std::unique_ptr<mcp::McpServer> _ai_server;
    std::unique_ptr<august::AiChatWindow> _ai_window;
    // 第 55 轮：使用说明书窗口（同时只开一个）。
    std::unique_ptr<juce::DocumentWindow> _manual_window;
    // 第 65 轮：MCP 使用说明窗口（与通用说明书分开持有，互不顶掉）。
    std::unique_ptr<juce::DocumentWindow> _mcp_manual_window;
    int _plugin_editor_track_id = -1;
    int _plugin_editor_node_id = -1;
    int _node_graph_track_id = -1;
    int _pattern_editor_track_id = -1;
    int _automation_editor_clip_id = -1;
    int _automation_editor_track_id = -1;
    int _env_editor_track_id = -1;
    int _env_editor_node_id = -1;
    // 钢琴窗片段所在 pattern 的片段 id（第 7 轮 Pattern 模式用；-1 = 非 pattern 内）。
    int _piano_roll_pattern_parent_clip_id = -1;

    // launchAsync 要求 FileChooser 存活到回调结束。
    std::vector<std::unique_ptr<juce::FileChooser>> _pending_choosers;

    // 第 146 轮：导出菜单里的"-14 LUFS 流媒体标准化"开关（会话内记忆）。
    bool _export_normalize_lufs = false;

    // 自动保存目录（懒初始化）与上次写入时刻（毫秒）。
    // 第 25 轮（堆损坏定位）：调试版下周期性校验堆，抓"堆第一次变坏"的时刻。
    int _heap_check_tick = 0;
    juce::File _autosave_folder;
    juce::int64 _last_autosave_ms = 0;

    //==========================================================================
    // 第 27 轮：当前工程 + 崩溃恢复文件。
    // _current_project_file：Ctrl+S 要写的目标；为空 = 还没存过盘（Ctrl+S 退化成另存为）。
    juce::File _current_project_file;
    // 恢复目录 / 恢复文件（固定名，永远保存"最新状态"）与上次写入时刻。
    juce::File _recovery_folder;
    juce::int64 _last_recovery_ms = 0;
    // "已经建立起恢复点了吗"——只有写过至少一次恢复文件，退出时才需要清理。
    bool _recovery_written = false;
    // 第 140 轮：上一次 tick 时程序是否在前台（用于"退到后台就收试听音"的边沿检测）。
    bool _was_foreground = true;
    // 第 140 轮：上次进程有没有正常退出（session.lock 是否残留）。
    bool _previous_run_crashed = false;
    // 第 140 轮：启动时的"最近打开"面板（打开工程 / 新建 / 关闭后销毁）。
    std::unique_ptr<august::ui::StartupPanel> _startup_panel;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainComponent)
    //==========================================================================
    // 第 77 轮：探针/测试专用钩子（`Debug*` 前缀）。
    // 为什么需要：MainComponent 的接口**整体是私有的**（默认 private），
    // 而"打开某条轨的混音图"这条路径以前没有任何测试能触达 ——
    // 第 76 轮的 ABI 不一致（加了类成员却只重编两个 TU）就是这样漏掉的。
public:
    // 建一条轨道（探针用它准备场景）。
    int DebugAddTrack (august::TrackType type) { return _model.AddTrack (type); }
    void DebugOpenNodeGraph (int track_id) { OpenNodeGraph (track_id); }
    void DebugCloseNodeGraph (int track_id) { CloseNodeGraphForTrack (track_id); }
    bool DebugIsNodeGraphOpenFor (int track_id) const noexcept
    {
        return _node_graph_track_id == track_id && _node_graph_window != nullptr;
    }
    // 探针截图用（返回当前混音图窗口，没开就是 nullptr）。
    juce::DocumentWindow* DebugGetNodeGraphWindow() noexcept { return _node_graph_window.get(); }
    // 第 169 轮：标签页式工作区探针入口。
    august::ui::TabbedShell* DebugGetTabbedShell() noexcept { return _tabbed_shell.get(); }
    // 第 170 轮：顶栏按钮文案（验证已恢复原顶栏）与托管窗口/SF2 入口。
    juce::String DebugTopBarState() const;
    august::NodeGraphEditorComponent* DebugGetNodeGraphEditor() noexcept;
    juce::DocumentWindow* DebugGetDockedOwnedWindow (const juce::String& type) noexcept;
    juce::Component* DebugGetMainEditorHost() noexcept { return &_main_editor_host; }
    void DebugOpenPluginLibrary() { OpenPluginLibrary(); }
    void DebugOpenEnvEditor (int track_id, august::MixNodeID node_id) { OpenEnvEditor (track_id, node_id); }
    void DebugOpenGroupManager() { OpenGroupManager(); }
    void DebugOpenShortcutSettings() { OpenShortcutSettings(); }

    // 第 140 轮探针用：启动面板的条目数 / 是否显示（不打开任何工程）。
    int DebugStartupPanelEntries() const noexcept
    {
        return _startup_panel != nullptr ? _startup_panel->DebugNumEntries() : -1;
    }
    bool DebugStartupPanelVisible() const noexcept { return _startup_panel != nullptr; }
    // 第 141 轮截图探针用：把启动面板收掉，否则它盖住时间线，截不到标尺。
    void DebugHideStartupPanel() { HideStartupPanel(); }

    //==========================================================================
    // 第 82 轮：**离线 GUI 走查**用（不创建桌面窗口、不抢焦点、不碰用户屏幕）。
    // 目的：在没有鼠标键盘、且不能打扰用户的前提下，把每个界面按真实代码路径
    // 开出来、渲染成 1:1 PNG，用来做"好不好看 / 好不好用"的评审。
    // 这些入口只做"打开窗口 / 取指针"，不改工程数据。
    //==========================================================================
    august::ProjectModel& DebugModel() noexcept { return _model; }
    // 第 96 轮探针用：测 onset 区间查询的耗时（验证缓存是否消除全树扫描）。
    double DebugOnsetQueryMs (int iterations) const;
    // 第 94 轮（用户第 2 项）：轨道头闪白改由**音符/音频片段开头**驱动。
    // 返回 [from_beat, to_beat) 内有开头事件的轨道 id（可能重复，调用方只做命中判断）。
    std::vector<int> CollectOnsetTracksForRange (double from_beat, double to_beat) const;
    // 第 96 轮（用户："轨道头变亮很卡顿"）：原来每 66ms 递归遍历整棵模型树
    // （所有轨/片段/音符）找开头。改成缓存一份按拍位排序的 onset 表，
    // 每秒重建一次，查询用二分 —— 播放时不再每帧全树扫描。
    struct OnsetEvent { double beat = 0.0; int track_id = 0; };
    mutable std::vector<OnsetEvent> _onset_cache;
    mutable double _onset_cache_built_ms = 0.0;
    void RebuildOnsetCache() const;
    double _last_onset_check_beat = 0.0;
    // 第 125 轮：短暂浮现的快捷键反馈（不弹窗、不需确认）。
    void ShowToast (const juce::String& text);
    // 第 125 轮探针用。
    void DebugShowToast (const juce::String& text) { ShowToast (text); }
    bool DebugToastVisible() const noexcept { return _toast_label.isVisible(); }
    void DebugConvertClipToDrum (int track_id, int clip_id)
    { _timeline.ConvertClipToDrum (track_id, clip_id); }
    august::AudioEngine& DebugEngine() noexcept { return _audio_engine; }
    // 第 97 轮探针用：直接渲染主界面时间线（验证"播放头经过片段"的特效）。
    august::TimelineComponent& DebugTimeline() noexcept { return _timeline; }
    // 第 116 轮探针用：直接设定左侧轨道栏宽度（验证三种宽度下的排版）。
    void DebugSetTrackListWidth (int w)
    {
        _track_list_width = juce::jlimit (kTrackListWidthMin, kTrackListWidthMax, w);
        resized();
    }
    int DebugGetTrackListWidth() const noexcept { return _track_list_width; }
    // 第 124 轮探针用：两侧垂直滚动是否真的联动（滚轮路径）。
    int DebugGetHeaderScrollY() noexcept { return _track_list.GetViewport().getViewPositionY(); }
    int DebugGetTimelineScrollY() noexcept { return _timeline.GetViewport().getViewPositionY(); }
    void DebugScrollHeaderTo (int y)
    {
        _track_list.GetViewport().setViewPosition (_track_list.GetViewport().getViewPositionX(), y);
    }
    // 第 124 轮探针用：顶栏是否常驻「小节 / 时间」显示格式按钮。
    bool DebugHasPositionFormatButton() const
    {
        for (int i = 0; i < _transport_bar.getNumChildComponents(); ++i)
            if (const auto* b = dynamic_cast<const juce::TextButton*> (
                    _transport_bar.getChildComponent (i)))
                if (b->getButtonText() == juce::String (u8"小节")
                    || b->getButtonText() == juce::String (u8"时间"))
                    return b->isVisible();
        return false;
    }
    // 第 97 轮探针用：轨道头闪白脏区宽度。
    august::TrackListComponent& DebugTrackList() noexcept { return _track_list; }
    void DebugOpenPianoRoll (int track_id, int clip_id) { OpenPianoRollForClip (track_id, clip_id); }
    // 第 131 轮探针用：pattern 内片段需要带上父 pattern clip 才能以 Pattern 模式打开。
    void DebugOpenPianoRollInPattern (int track_id, int clip_id, int parent_clip_id)
    {
        OpenPianoRollForClip (track_id, clip_id, parent_clip_id);
    }
    // 第 90 轮：走**真实加载路径**（含进度遮罩/泵消息），用来验证"大工程打不开"。
    void DebugLoadProject (const juce::File& f) { LoadProjectFromFile (f); }
    juce::DocumentWindow* DebugGetPianoRollWindow() noexcept { return _piano_roll_window.get(); }
    juce::DocumentWindow* DebugGetDrumGridWindow() noexcept { return _drum_grid_window.get(); }
    // 第 113 轮截图探针：跳过整个加载流程，直接弹"是否自动寻找"询问框。
    void DebugOfferMissingPluginSearch() { OfferMissingPluginSearch (juce::StringArray()); }
    // 第 102 轮探针用：直接打开波形窗口（回归"打开即崩"）。
    void DebugShowWaveformWindow() { ShowWaveformWindow(); }
    // 第 103 轮 e 探针用：波形来源列表滚动状态。
    juce::String DebugWaveformLegendInfo();
    // 第 163 轮：截图探针用 —— 直接拿到波形显示组件（三栏 + 两条分界线）。
    juce::Component* DebugGetWaveformDisplay();
    void DebugWaveformScroll (float delta_y);
    // 离屏探针用：repaint 在无 peer 的组件上不会触发 paint —— 这里用
    // createComponentSnapshot 强制整棵树离屏绘制一次（GuiTour 同款手段）。
    void DebugForceWaveformPaint()
    {
        if (_waveform_window == nullptr)
            return;
        if (auto* c = _waveform_window->getContentComponent())
            c->createComponentSnapshot (c->getLocalBounds(), true);
    }
    void DebugOpenManual (const juce::String& section = juce::String()) { OpenManual (section); }
    juce::DocumentWindow* DebugGetManualWindow() noexcept { return _manual_window.get(); }
    void DebugOpenSettings() { OpenSettings(); }
    // 第 171 轮探针：走与设置「布局」栏目相同的路径。
    void DebugSetToolBrowserHome (const juce::String& type, const juce::String& home)
    {
        ApplyToolBrowserHome (type, home);
    }
    void DebugResetBrowserLayout() { ResetBrowserLayout(); }
    // 第 175 轮：每个工程的浏览器状态（探针用）。
    void DebugSaveBrowserStateForCurrentProject() { SaveBrowserStateForCurrentProject(); }
    void DebugRestoreBrowserStateForCurrentProject() { RestoreBrowserStateForCurrentProject(); }
    juce::String DebugGetProjectBrowserStateKey() const { return GetProjectBrowserStateStoreKey(); }
    // 第 173 轮探针：布局预设 / 命名方案 / 工具归属解析。
    void DebugApplyLayoutPreset (const juce::String& id) { ApplyLayoutPreset (id); }
    void DebugSaveLayoutScheme (const juce::String& name) { SaveLayoutScheme (name); }
    void DebugApplyLayoutScheme (const juce::String& name) { ApplyLayoutScheme (name); }
    juce::String DebugResolveToolBrowserHome (const juce::String& type);
    // 第 172 轮探针：直接走「渲染循环片段到新轨」入口。
    void DebugRenderLoopToNewTrack() { RenderLoopToNewTrack(); }
    juce::DocumentWindow* DebugGetSettingsWindow() noexcept { return _settings_window.get(); }
    void DebugOpenFileBrowser() { OpenFileBrowser(); }
    juce::DocumentWindow* DebugGetFileBrowserWindow() noexcept { return _file_browser_window.get(); }
    // 第 171 轮探针：插件库窗口 + 波形三栏分界线的当前像素位置。
    juce::DocumentWindow* DebugGetPluginLibraryWindow() noexcept { return _plugin_library_window.get(); }
    int DebugWaveformDividerY (int which);
    void DebugOpenAudioClipEditor (int clip_id) { OpenAudioClipEditor (clip_id); }
    juce::DocumentWindow* DebugGetAudioClipEditorWindow() noexcept
    {
        return _audio_clip_editor_window.get();
    }
    // 第 107 轮：混音台（连线着色 / 右键开插件）与 AI 助手窗口（最小化·最大化）
    // 都要能用同一套离屏走查截图核对。
    void DebugOpenMixerOverview() { OpenMixerOverview(); }
    juce::DocumentWindow* DebugGetMixerOverviewWindow() noexcept
    {
        return _mixer_overview_window.get();
    }
    juce::DocumentWindow* DebugGetMacroWindow() noexcept { return _macro_window.get(); }
    void DebugOpenMacros() { OpenMacros(); }
    void DebugOpenAiChat() { OpenAiChat(); }
    juce::DocumentWindow* DebugGetAiChatWindow() noexcept { return _ai_window.get(); }
private:

};
