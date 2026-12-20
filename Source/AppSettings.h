#pragma once

#include <JuceHeader.h>

namespace august {

//==============================================================================
// 应用级设置（第 33 轮）
//
// 与工程文件（.jhost）的分工：
//   · .jhost     —— "这个曲子"的东西（轨道、片段、音符、插件状态）；
//   · AppSettings —— "这台机器 / 这个人"的偏好（选哪块 MIDI 键盘、力度曲线、
//                    节拍器默认值、CC 映射），换一个工程不应该被改掉。
//
// 存 %APPDATA%/August/August.settings（Windows）/ ~/Library/Application Support/...
// 用 juce::PropertiesFile：JUCE 已处理原子写、跨平台路径与 XML 转义，不值得自造。
// （FileBrowserWindow 的收藏夹用的是同名 options，会命中同一份文件与内存缓存。）
//==============================================================================

// MIDI 输入的力度曲线：把键盘发来的**原始力度**映射成**实际使用力度**。
// 不同键盘的力度手感差异很大（轻触型 vs 重锤型），曲线就是补偿这件事。
enum class MidiVelocityCurve
{
    kLinear = 0,   // 原样：v -> v
    kSoft   = 1,   // 软：提升弱奏 —— v' = 127 * sqrt(v/127)
    kHard   = 2,   // 硬：压低下弱奏 —— v' = 127 * (v/127)^2
    kFixed  = 3    // 固定：一律用 fixed 值（画"等力度"素材时省力）
};

// MIDI CC -> 内部参数 的一条映射（MIDI Learn 的产物）。
//   target 取值：
//     "master_volume"       主输出音量
//     "metronome_volume"    节拍器音量
//     "track_volume:<轨道id>" 指定轨道推子
//     "track_pan:<轨道id>"    指定轨道声像
struct MidiCcMapping
{
    int channel = 0;        // 0 = 任意通道；1..16 = 只看该通道
    int cc = 0;             // CC 编号 0..127
    juce::String target;    // 见上（空/无法识别 = 无效映射，忽略）
};

// 一个 MIDI 输入设备的状态（设置界面"MIDI 设备"栏目用）。
struct MidiDeviceStatus
{
    juce::String identifier;
    juce::String name;
    juce::String manufacturer;
    bool open = false;      // 当前是否已打开
};

//==============================================================================
// 全局设置对象（首次调用时惰性创建；线程安全交给 JUCE 的 PropertiesFile）。
juce::PropertiesFile& GetAppSettings();

// --- MIDI 力度 ---------------------------------------------------------------
MidiVelocityCurve GetMidiVelocityCurveSetting();
int GetMidiVelocityFixedSetting();
void SetMidiVelocitySettings (MidiVelocityCurve curve, int fixed_value);

// --- MIDI 输入设备（identifier 列表；空 = 不自动打开） -----------------------
juce::StringArray GetMidiInputDeviceIdentifiers();
void SetMidiInputDeviceIdentifiers (const juce::StringArray& identifiers);

// --- MIDI CC 映射表 ----------------------------------------------------------
juce::Array<MidiCcMapping> GetMidiCcMappings();
void SetMidiCcMappings (const juce::Array<MidiCcMapping>& mappings);

// --- 界面"基本"栏目 ----------------------------------------------------------
bool GetMetronomeDefaultEnabled();
void SetMetronomeDefaultEnabled (bool enabled);
double GetMetronomeGainSetting();                 // 0 .. 0.5
void SetMetronomeGainSetting (double gain);

// 主输出音量（线性 0..1.5），随会话保存，重启后恢复。
double GetMasterGainSetting();
void SetMasterGainSetting (double gain);

//==============================================================================
// 第 40 轮（用户要求）：**主总线总门限（限幅器）开关，默认关闭**。
//
// 为什么默认关：限幅器作用于**混音总和**，任何一轨重音都会压低总线增益，
// 于是其余轨道跟着掉（第 33 轮量化为 -2.82dB）—— 用户听到的"轨道间互相闪避"
// 就是它。作为**默认行为**它等于替用户做决定，所以默认关；需要防爆音时再打开。
//==============================================================================
bool GetMasterLimiterEnabledSetting();
void SetMasterLimiterEnabledSetting (bool enabled);

//==============================================================================
// 第 46 轮（用户要求）：**启动时全屏，可在设置里关掉**。
//   · 这是"启动时"的行为（运行中切换全屏可用系统快捷键，见窗口标题栏）；
//   · 默认 **true**（用户要求默认打开全屏）。
//==============================================================================
bool GetFullscreenOnStartupSetting();
void SetFullscreenOnStartupSetting (bool enabled);

//==============================================================================
// 第 49 轮（用户要求）：**导出是否经过主限幅器**。
//   · true（默认）= 导出期间强制打开主限幅器 —— 保证成品绝不削顶（第 48 轮的取舍）；
//   · false       = 导出**不经过**限幅器（真旁通），改为"整段峰值归一化"：
//                   扫描整段渲染结果的峰值，若超过合法上限，就把**整段**乘以同一个
//                   缩小倍率，把最高点恰好压到合法上限 —— 各时刻相对关系完全保持，
//                   不会像限幅器那样"压一下松一下"改变动态质感。
//   用户原话："根据让最高的越界位置缩小到最高的合法位置，其他时间一样应用这个缩小
//   倍率，保持相对一致" —— 即此归一化。试听时不削顶就别开限幅器，用这个出无损成品。
//==============================================================================
bool GetExportLimiterEnabledSetting();
void SetExportLimiterEnabledSetting (bool enabled);

//==============================================================================
// 第 49 轮（用户要求）：主输出**频谱窗口的频段数**（"用选项更细分频段的分割"）。
// 合法值 32 / 48 / 64 / 96 / 128 / 160，默认 32。频谱高度一律按对数（dB）刻度，
// 本设置只控制把 40Hz..20kHz 切成多少段。
//==============================================================================
int GetSpectrumBandCountSetting();
void SetSpectrumBandCountSetting (int bands);

//==============================================================================
// 第 51 轮（补齐 DAW 差距 · 监听工具）：主输出**单声道折叠**与 **Dim（−20 dB）**。
// 只影响实时监听（导出不受影响，见 MixEngine 的说明）。随会话保存，重启沿用。
//==============================================================================
bool GetMonitorMonoSetting();
void SetMonitorMonoSetting (bool mono);
bool GetMonitorDimSetting();
void SetMonitorDimSetting (bool dim);

//==============================================================================
// 第 53 轮（用户报告"关闭程序时会崩溃"）：**上次退出时在"卸载插件"阶段崩过的插件名**。
//
// 退出时某个插件的析构函数崩了（实测：Shortcircuit XT 在
// `VST3ComponentHolder::terminate()` 里读空指针），宿主已经用 SEH 把它兜住
// （见 `DestroyGraphSafely`），所以**进程不再崩**；但用户需要知道"是哪个插件干的"，
// 否则他永远不知道该修/删哪个。因此记一条，下次启动提示一次，提示后就清掉。
// 空串 = 上次退出正常。
//==============================================================================
juce::String GetLastTeardownCrashPlugin();
void SetLastTeardownCrashPlugin (const juce::String& plugin_name);

//==============================================================================
// 第 138 轮（用户："加载 Awe of the Bloom.jhost 就炸了，卡在这里"）：
// **插件状态恢复卡死**的防护。
//
// 事实：`AudioProcessor::setStateInformation` 是第三方 DLL 里的同步调用，
// 宿主没有任何办法给它设超时 —— 不能在消息线程打断别人，也不能把插件挪到
// 后台线程去恢复状态（大量插件依赖主线程/COM，挪了就从"卡"变成"崩"）。
// 实测 DSK SFz player 恢复 3716 字符的状态时**永远不返回**，用户只能结束进程；
// 更糟的是下次打开同一个工程还会卡在同一个地方 —— 工程等于永久打不开。
//
// 所以采用"死过一次就别再踩同一个坑"：
//   · 进 `setStateInformation` **之前**把 "插件名|UID" 写进设置并立刻落盘；
//   · 正常返回后清空；
//   · 进程被强杀 -> 标记残留 -> 下次启动读到它，就知道是哪个插件干的，
//     自动把它塞进"跳过名单"，本次加载**不再恢复它的状态**
//     （插件照常创建、照常出声，只是音色回到默认值），并明确告诉用户。
// 结果是"工程能打开、某个插件要重选音色"，而不是"工程打不开"。
//==============================================================================
// 键格式："<插件名>|<UID>"（UID 变了就是另一个插件，必须分开记）。
inline juce::String MakePluginStateRestoreToken (const juce::String& name, int uid)
{
    return name + "|" + juce::String (uid);
}
// 空串 = 当前没有正在恢复的插件（上次是正常结束/正常返回）。
juce::String GetPendingPluginStateRestore();
void SetPendingPluginStateRestore (const juce::String& token);
// "跳过名单"：这些插件恢复状态时卡死过，默认跳过（可右键节点重新载入来试）。
bool IsPluginStateRestoreSkipped (const juce::String& token);
void SetPluginStateRestoreSkipped (const juce::String& token, bool skipped);

// 加载插件状态前到底要不要跳过？**这是唯一判据**（引擎与探针共用，避免两套逻辑）。
// safe_mode = 用户选了"本次打开跳过全部插件音色"。
inline bool ShouldSkipPluginStateRestore (bool safe_mode, const juce::String& token)
{
    return safe_mode || IsPluginStateRestoreSkipped (token);
}

// 读走"上次卡死"的残留标记：返回被拉黑的 token（空 = 没有残留），
// 并顺手把该插件写进跳过名单、清掉标记（只处理一次）。
// 抽成纯设置操作是为了能单测 —— 弹窗留给调用方。
juce::String ConsumePendingPluginStateRestoreHang();

//==============================================================================
//==============================================================================
// 第 162 轮（用户 #11）：快捷键自定义。
// 一个动作一行："action|KeyPress description"（如 "play|Space"）。
// 未设置的动作走内置默认值，安全向后兼容。
juce::String GetShortcutOverride (const juce::String& action);
void SetShortcutOverride (const juce::String& action, const juce::String& key_description);
void ClearShortcutOverride (const juce::String& action);
juce::StringArray GetAllShortcutActions();

// 第 161 轮（用户 P0-4："插件沙箱缺失"）：
// **实例化隔离**。真正的进程外宿主这一轮不做（那是整条插件宿主重写），
// 但"卡死一次就再也打不开工程"这件事可以在宿主侧根治 —— 用的是与"音色恢复"
// 完全相同的一套落盘标记法，只是把风险点从 setStateInformation 前移到
// createPluginInstance 前：
//   · 实例化**之前**把 "插件名|UID" 写进设置并落盘；
//   · 返回（成功/失败）后清空；
//   · 进程被强杀/卡死 → 标记残留 → 下次启动 Consume 把它拉黑；
//   · 之后这个插件**直接不实例化**（节点留空 + 一句可读的说明），
//     用户想再试：右键节点 →「允许重新尝试加载这个插件」。
// 这是"沙箱"在用户能感知到的层面（不再反复崩溃、能打开工程）的最小实现。
//==============================================================================
juce::String GetPendingPluginCreate();
void SetPendingPluginCreate (const juce::String& token);
bool IsPluginCreateSkipped (const juce::String& token);
void SetPluginCreateSkipped (const juce::String& token, bool skipped);
// 返回被拉黑的 token（空 = 没有残留），并顺手写进跳过名单、清掉标记。
juce::String ConsumePendingPluginCreateHang();

//==============================================================================
// 第 66 轮（用户要求"做一个界面让用户可以和 AI 工具对话和指派任务"）：
// **应用内 AI 助手**的模型服务设置。
//
// 设计取舍：
//   · 只支持 **OpenAI 兼容**的 /chat/completions 接口 —— DeepSeek、OpenAI、
//     Moonshot、本地 Ollama/LM Studio 都是这一套，不需要为每家写适配；
//   · API Key 存在本地设置文件里（%APPDATA%/August/August.settings），**不联网存储**；
//     留空时回退读环境变量（AUGUST_AI_API_KEY / DEEPSEEK_API_KEY / OPENAI_API_KEY），
//     这样 CI / 命令行用户不必把 Key 写进设置；
//   · 默认 DeepSeek（国内可直连、中文好），用户可以改成任何兼容服务。
//==============================================================================
juce::String GetAiBaseUrlSetting();          // 默认 https://api.deepseek.com/v1
void SetAiBaseUrlSetting (const juce::String& url);
juce::String GetAiApiKeySetting();           // 设置里为空时回退环境变量
void SetAiApiKeySetting (const juce::String& key);
juce::String GetAiModelSetting();            // 默认 deepseek-chat
void SetAiModelSetting (const juce::String& model);
// 是否允许 AI 调用**删除类**工具（remove_track / clip_delete 等）。
// 默认 false：聊天里让 AI 去删东西时，它会被告知"需要用户在设置里显式打开"。
bool GetAiAllowDestructiveSetting();
void SetAiAllowDestructiveSetting (bool allow);

//==============================================================================
// 第 54 轮（用户要求"按钮划到一块、可以折叠"）：可折叠工具组的展开状态。
// 存成逗号分隔的组名（如 "input,files"）；不在列表里 = 折叠。
//==============================================================================
juce::String GetToolbarGroupsSetting();

//==============================================================================
// 第 140 轮（用户："打开程序时显示一个最近打开列表，可以直接双击打开那个工程"）：
// 最近打开过的工程路径（最新的在前，最多 kMaxRecentProjects 条）。
// 只存路径；读出来时逐条检查是否还存在（不存在的会被跳过）。
//==============================================================================
constexpr int kMaxRecentProjects = 10;
juce::StringArray GetRecentProjectPaths();
// 把一条路径推到最前（去重 + 截断）。
void AddRecentProjectPath (const juce::String& path);
// 从列表里删掉一条（用户点"从列表移除"时用）。
void RemoveRecentProjectPath (const juce::String& path);
// 第 58 轮：用户自定义的 VST3 搜索目录（换行分隔的绝对路径）。
// "即使不在一个目录"也能一次列全 —— 用户把自己的插件目录加进来即可。
juce::String GetPluginSearchPathsSetting();
// 第 64 轮（MCP P4）：本机 TCP 传输开关（默认关）+ 端口（默认 8723）。
// 打开后，正在运行的宿主会在 127.0.0.1:<port> 上接受 MCP 客户端连接 ——
// AI 改的就是你眼前这份工程，播放与电平都是活的。
bool GetMcpEnabledSetting();
void SetMcpEnabledSetting (bool enabled);
int GetMcpPortSetting();
void SetMcpPortSetting (int port);
void SetPluginSearchPathsSetting (const juce::String& paths);
void SetToolbarGroupsSetting (const juce::String& names);
bool IsToolGroupExpanded (const juce::String& group);
void SetToolGroupExpanded (const juce::String& group, bool expanded);

//==============================================================================
// 第 83 轮 A16：顶栏播放头读数格式（true = 小节.拍，false = 分:秒.毫秒）。
// 随会话保存，下次打开沿用。
//==============================================================================
bool GetPlayheadFormatBarsSetting();
void SetPlayheadFormatBarsSetting (bool bars);

//==============================================================================
// 第 106 轮：界面配色预设（0 = 默认深灰）。见 UI/Theme.h。
// 第 108 轮：索引 == 预设数量 = **自定义**；自定义的 19 个槽位颜色另存一串
// "%08x" ARGB（逗号分隔，顺序 = ThemeSlot 顺序，只往后追加）。
//==============================================================================
int GetThemePresetSetting();
void SetThemePresetSetting (int index);
juce::String GetThemeCustomSetting();
void SetThemeCustomSetting (const juce::String& value);

// 第 108 轮：氛围灯（按主输出响度把配色渐变到另一个颜色）。
bool GetAmbienceEnabledSetting();
void SetAmbienceEnabledSetting (bool on);
int GetAmbienceModeSetting();          // 0 = 阈值触发 / 1 = 曲线渐变
void SetAmbienceModeSetting (int mode);
float GetAmbienceThresholdSetting();   // dBFS（-60..0）
void SetAmbienceThresholdSetting (float db);
float GetAmbienceMaxDbSetting();       // dBFS（-40..0）
void SetAmbienceMaxDbSetting (float db);
float GetAmbienceCurveSetting();       // 0.2..4
void SetAmbienceCurveSetting (float v);
int GetAmbienceEaseSetting();          // ms（40..4000）
void SetAmbienceEaseSetting (int ms);
int GetAmbienceColourASetting();       // ARGB
void SetAmbienceColourASetting (int argb);
int GetAmbienceColourBSetting();
void SetAmbienceColourBSetting (int argb);
int GetAmbienceGradientSetting();      // 0 单色 / 1 垂直 / 2 水平
void SetAmbienceGradientSetting (int type);
int GetAmbienceBandSetting();          // 第 110 轮：0 全频段 / 1 低 / 2 中 / 3 高
void SetAmbienceBandSetting (int band);

// 第 125 轮：界面 / 导出参数
double GetUiFontScale();
void SetUiFontScale (double scale);
int GetTrackHeightSetting();
void SetTrackHeightSetting (int h);
juce::Point<int> GetUiWindowSize();
void SetUiWindowSize (int w, int h);
int GetExportBitsPerSample();
void SetExportBitsPerSample (int bits);
int GetExportOggQuality();
void SetExportOggQuality (int q);
// 第 178 轮：MP3 导出（外部 LAME 编码器；路径为空 = 未指定，自动在程序目录/PATH 找）。
juce::String GetMp3LamePath();
void SetMp3LamePath (const juce::String& path);
int GetExportMp3Quality();
void SetExportMp3Quality (int option_index);
bool GetExportLoopOnly();
void SetExportLoopOnly (bool on);

// 第 171 轮：标签页浏览器布局 —— 工具默认开在哪个区域（left/bottom/right/center）。
juce::String GetToolBrowserHomeSetting (const juce::String& type, const juce::String& default_home);
void SetToolBrowserHomeSetting (const juce::String& type, const juce::String& home);
void ClearToolBrowserHomeSettings();

} // namespace august
