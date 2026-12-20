#include "AppSettings.h"
#include "ShortcutActions.h"

namespace august {

namespace {

// ── 设置键（统一前缀，便于以后在文件里一眼看清归属） ─────────────────────────
constexpr const char* kKeyMidiDevices      = "midi.inputDevices";     // 多设备 identifier，换行分隔
constexpr const char* kKeyVelocityCurve    = "midi.velocityCurve";    // 0..3（MidiVelocityCurve）
constexpr const char* kKeyVelocityFixed    = "midi.velocityFixed";    // 1..127
constexpr const char* kKeyCcMappings       = "midi.ccMappings";       // "ch,cc,target" 按行
constexpr const char* kKeyMetronomeDefault = "ui.metronomeDefault";
constexpr const char* kKeyMetronomeGain    = "ui.metronomeGain";
constexpr const char* kKeyMasterGain       = "ui.masterGain";
// 第 40 轮：主总线总门限（限幅器）开关；默认关闭。
constexpr const char* kKeyMasterLimiterEnabled = "ui.masterLimiterEnabled";
// 第 46 轮：启动时是否全屏（默认开）。
constexpr const char* kKeyFullscreenOnStartup = "ui.fullscreenOnStartup";
// 第 49 轮：导出是否经过主限幅器（默认开）。关闭 = 导出不限幅 + 整段峰值归一化。
constexpr const char* kKeyExportLimiterEnabled = "export.limiterEnabled";
// 第 49 轮：主输出频谱窗口的频段数（默认 32；可 32/48/64/96/128/160）。
constexpr const char* kKeySpectrumBands = "ui.spectrumBands";
// 第 125 轮：界面参数与导出参数。
constexpr const char* kKeyUiFontScale   = "ui.fontScale";
constexpr const char* kKeyUiTrackHeight = "ui.trackHeight";
constexpr const char* kKeyUiWindowSize  = "ui.windowSize";
constexpr const char* kKeyExportBits    = "export.bitsPerSample";
constexpr const char* kKeyExportQuality = "export.oggQuality";
// 第 178 轮：MP3 导出 —— 记住用户选过的 LAME 编码器位置与音质档位（索引 0..23）。
constexpr const char* kKeyExportMp3Quality = "export.mp3Quality";
constexpr const char* kKeyMp3LamePath      = "export.mp3LamePath";
constexpr const char* kKeyExportLoopOnly = "export.loopOnly";
// 第 51 轮：监听工具（单声道折叠 / Dim），默认都关。
constexpr const char* kKeyMonitorMono = "ui.monitorMono";
constexpr const char* kKeyMonitorDim = "ui.monitorDim";
// 第 53 轮：上次退出时在"卸载插件"阶段崩过的插件名（空串 = 正常退出）。
constexpr const char* kKeyLastTeardownCrashPlugin = "diag.lastTeardownCrashPlugin";
// 第 138 轮：插件状态恢复的"卡死标记"（进入前写、正常返回后清；残留 = 上次被强杀）
// 与"跳过名单"（换行分隔的 "插件名|UID"）。
constexpr const char* kKeyPendingPluginStateRestore = "diag.pendingPluginStateRestore";
constexpr const char* kKeySkipPluginStateRestore    = "diag.skipPluginStateRestore";
// 第 161 轮：插件**实例化**卡死隔离（与上面那对键同构）。
constexpr const char* kKeyPendingPluginCreate      = "diag.pendingPluginCreate";
constexpr const char* kKeySkipPluginCreate         = "diag.skipPluginCreate";

// 第 54 轮：可折叠工具组的展开状态（逗号分隔组名）。
constexpr const char* kKeyToolbarGroups = "ui.toolbarGroups";
// 第 83 轮：顶栏播放头读数格式（小节.拍 / 分:秒.毫秒）。
constexpr const char* kKeyPlayheadFormatBars = "ui.playheadFormatBars";
constexpr const char* kKeyThemePreset = "ui.themePreset";   // 第 106 轮：配色预设
// 第 108 轮：自定义配色的 19 个槽位（"%08x" 逗号分隔）+ 氛围灯参数。
constexpr const char* kKeyThemeCustom       = "ui.themeCustom";
constexpr const char* kKeyAmbienceEnabled   = "ui.ambienceEnabled";
constexpr const char* kKeyAmbienceMode      = "ui.ambienceMode";
constexpr const char* kKeyAmbienceThreshold = "ui.ambienceThresholdDb";
constexpr const char* kKeyAmbienceMaxDb     = "ui.ambienceMaxDb";
constexpr const char* kKeyAmbienceCurve     = "ui.ambienceCurve";
constexpr const char* kKeyAmbienceEase      = "ui.ambienceEaseMs";
constexpr const char* kKeyAmbienceColourA   = "ui.ambienceColourA";
constexpr const char* kKeyAmbienceColourB   = "ui.ambienceColourB";
constexpr const char* kKeyAmbienceGradient  = "ui.ambienceGradient";
constexpr const char* kKeyAmbienceBand      = "ui.ambienceBand";

// 第 171 轮（用户："让浏览器布局可以改（在设置里）"）：
// 每个工具默认开在哪个"标签页浏览器"（left / bottom / right / center）。
// 存成 "type=home;type=home" 一条，读写都简单，清空一键完成。
constexpr const char* kKeyToolHomes = "ui.toolHomes";

// 第 66 轮：应用内 AI 助手（OpenAI 兼容 /chat/completions）。
constexpr const char* kKeyAiBaseUrl          = "ai.baseUrl";
constexpr const char* kKeyAiApiKey           = "ai.apiKey";
constexpr const char* kKeyAiModel            = "ai.model";
constexpr const char* kKeyAiAllowDestructive = "ai.allowDestructive";

constexpr const char* kDefaultAiBaseUrl = "https://api.deepseek.com/v1";
constexpr const char* kDefaultAiModel   = "deepseek-chat";

juce::PropertiesFile& Settings()
{
    static juce::PropertiesFile::Options options = []
    {
        juce::PropertiesFile::Options o;
        o.applicationName = "August";
        o.filenameSuffix = "settings";
        o.folderName = "August";
        o.osxLibrarySubFolder = "Application Support";
        o.storageFormat = juce::PropertiesFile::storeAsXML;
        return o;
    }();

    // 静态实例：进程内唯一，避免每次读取都重新解析文件。
    static juce::PropertiesFile file (options);
    return file;
}

} // namespace

juce::PropertiesFile& GetAppSettings()
{
    return Settings();
}

//==============================================================================
// MIDI 力度
//==============================================================================
MidiVelocityCurve GetMidiVelocityCurveSetting()
{
    const int curve = Settings().getIntValue (kKeyVelocityCurve, 0);
    return (MidiVelocityCurve) juce::jlimit (0, 3, curve);
}

int GetMidiVelocityFixedSetting()
{
    return juce::jlimit (1, 127, Settings().getIntValue (kKeyVelocityFixed, 100));
}

void SetMidiVelocitySettings (MidiVelocityCurve curve, int fixed_value)
{
    auto& s = Settings();
    s.setValue (kKeyVelocityCurve, juce::jlimit (0, 3, (int) curve));
    s.setValue (kKeyVelocityFixed, juce::jlimit (1, 127, fixed_value));
    s.saveIfNeeded();
}

//==============================================================================
// MIDI 输入设备
//==============================================================================
juce::StringArray GetMidiInputDeviceIdentifiers()
{
    const auto stored = Settings().getValue (kKeyMidiDevices);
    return juce::StringArray::fromLines (stored);
}

void SetMidiInputDeviceIdentifiers (const juce::StringArray& identifiers)
{
    juce::StringArray cleaned;
    for (const auto& id : identifiers)
        if (id.isNotEmpty())
            cleaned.addIfNotAlreadyThere (id);

    auto& s = Settings();
    s.setValue (kKeyMidiDevices, cleaned.joinIntoString ("\n"));
    s.saveIfNeeded();
}

//==============================================================================
// MIDI CC 映射
//
// 序列化格式：每行 "channel,cc,target"。target 里不会出现逗号（都是
// "master_volume" / "track_volume:3" 这类），所以用逗号分隔是安全的。
//==============================================================================
juce::Array<MidiCcMapping> GetMidiCcMappings()
{
    juce::Array<MidiCcMapping> result;
    const auto stored = Settings().getValue (kKeyCcMappings);
    const auto lines = juce::StringArray::fromLines (stored);
    for (const auto& line : lines)
    {
        const auto trimmed = line.trim();
        if (trimmed.isEmpty())
            continue;
        // 第一个逗号分 channel，第二个逗号分 cc，其余为 target。
        const int first = trimmed.indexOfChar (',');
        if (first < 0)
            continue;
        const int second = trimmed.indexOfChar (first + 1, ',');
        if (second < 0)
            continue;

        MidiCcMapping m;
        m.channel = juce::jlimit (0, 16, trimmed.substring (0, first).getIntValue());
        m.cc = juce::jlimit (0, 127, trimmed.substring (first + 1, second).getIntValue());
        m.target = trimmed.substring (second + 1).trim();
        if (m.target.isNotEmpty())
            result.add (m);
    }
    return result;
}

void SetMidiCcMappings (const juce::Array<MidiCcMapping>& mappings)
{
    juce::StringArray lines;
    for (const auto& m : mappings)
    {
        if (m.target.isEmpty())
            continue;
        lines.add (juce::String (juce::jlimit (0, 16, m.channel)) + ","
                   + juce::String (juce::jlimit (0, 127, m.cc)) + ","
                   + m.target);
    }
    auto& s = Settings();
    s.setValue (kKeyCcMappings, lines.joinIntoString ("\n"));
    s.saveIfNeeded();
}

//==============================================================================
// 界面"基本"设置
//==============================================================================
bool GetMetronomeDefaultEnabled()
{
    return Settings().getBoolValue (kKeyMetronomeDefault, false);
}

void SetMetronomeDefaultEnabled (bool enabled)
{
    auto& s = Settings();
    s.setValue (kKeyMetronomeDefault, enabled);
    s.saveIfNeeded();
}

double GetMetronomeGainSetting()
{
    return juce::jlimit (0.0, 0.5, Settings().getDoubleValue (kKeyMetronomeGain, 0.25));
}

void SetMetronomeGainSetting (double gain)
{
    auto& s = Settings();
    s.setValue (kKeyMetronomeGain, juce::jlimit (0.0, 0.5, gain));
    s.saveIfNeeded();
}

double GetMasterGainSetting()
{
    return juce::jlimit (0.0, 1.5, Settings().getDoubleValue (kKeyMasterGain, 1.0));
}

void SetMasterGainSetting (double gain)
{
    auto& s = Settings();
    s.setValue (kKeyMasterGain, juce::jlimit (0.0, 1.5, gain));
    s.saveIfNeeded();
}

bool GetMasterLimiterEnabledSetting()
{
    // 第 40 轮：默认**关闭**（见 AppSettings.h 的说明）。
    return Settings().getBoolValue (kKeyMasterLimiterEnabled, false);
}

void SetMasterLimiterEnabledSetting (bool enabled)
{
    auto& s = Settings();
    s.setValue (kKeyMasterLimiterEnabled, enabled);
    s.saveIfNeeded();
}

bool GetFullscreenOnStartupSetting()
{
    // 第 46 轮：默认**开启**（用户要求"默认打开全屏"）。
    return Settings().getBoolValue (kKeyFullscreenOnStartup, true);
}

void SetFullscreenOnStartupSetting (bool enabled)
{
    auto& s = Settings();
    s.setValue (kKeyFullscreenOnStartup, enabled);
    s.saveIfNeeded();
}

// 第 49 轮：导出是否经过主限幅器（默认**开**）。
bool GetExportLimiterEnabledSetting()
{
    return Settings().getBoolValue (kKeyExportLimiterEnabled, true);
}

void SetExportLimiterEnabledSetting (bool enabled)
{
    auto& s = Settings();
    s.setValue (kKeyExportLimiterEnabled, enabled);
    s.saveIfNeeded();
}

// 第 49 轮：主输出频谱窗口的频段数（细分频段用）。合法值见白名单。
// 第 124 轮（用户："让波形的频段最高可选 320，最低可选 4"）：
// 白名单改成连续范围，菜单与设置共用同一个上下限。
int GetSpectrumBandCountSetting()
{
    const int v = Settings().getIntValue (kKeySpectrumBands, 64);
    return juce::jlimit (4, 320, v);
}

void SetSpectrumBandCountSetting (int bands)
{
    auto& s = Settings();
    s.setValue (kKeySpectrumBands, juce::jlimit (4, 320, bands));
    s.saveIfNeeded();
}

// 第 51 轮：监听工具（单声道折叠 / Dim）—— 随会话保存，重启沿用。
bool GetMonitorMonoSetting()
{
    return Settings().getBoolValue (kKeyMonitorMono, false);
}
void SetMonitorMonoSetting (bool mono)
{
    auto& s = Settings();
    s.setValue (kKeyMonitorMono, mono);
    s.saveIfNeeded();
}
bool GetMonitorDimSetting()
{
    return Settings().getBoolValue (kKeyMonitorDim, false);
}
void SetMonitorDimSetting (bool dim)
{
    auto& s = Settings();
    s.setValue (kKeyMonitorDim, dim);
    s.saveIfNeeded();
}

//==============================================================================
// 第 53 轮（用户报告"关闭程序时会崩溃"）：上次退出时"卸载插件崩了"的那个插件名。
// 写它必须**立刻落盘**（saveIfNeeded）：写的时候进程正处在崩溃边缘，
// 不落盘就白写了 —— 那条信息正是下次启动要提示用户的。
//==============================================================================
//==============================================================================
// 第 54 轮：可折叠工具组（顶栏 / 钢琴窗工具条共用）。
// 一个字符串存所有组的展开状态，避免每加一个组就多一个键。
//==============================================================================
juce::String GetToolbarGroupsSetting()
{
    return Settings().getValue (kKeyToolbarGroups, juce::String());
}
void SetToolbarGroupsSetting (const juce::String& names)
{
    auto& s = Settings();
    s.setValue (kKeyToolbarGroups, names);
    s.saveIfNeeded();
}

// 第 58 轮：插件搜索目录（用户自定义）。
juce::String GetPluginSearchPathsSetting()
{
    return Settings().getValue ("plugins.searchPaths", juce::String());
}

void SetPluginSearchPathsSetting (const juce::String& paths)
{
    auto& s = Settings();
    s.setValue ("plugins.searchPaths", paths);
    s.saveIfNeeded();
}

// 第 64 轮（MCP P4）：TCP 服务开关 + 端口。
bool GetMcpEnabledSetting()
{
    return Settings().getBoolValue ("mcp.enabled", false);
}

void SetMcpEnabledSetting (bool enabled)
{
    auto& s = Settings();
    s.setValue ("mcp.enabled", enabled);
    s.saveIfNeeded();
}

int GetMcpPortSetting()
{
    return juce::jlimit (1024, 65535, Settings().getIntValue ("mcp.port", 8723));
}

void SetMcpPortSetting (int port)
{
    auto& s = Settings();
    s.setValue ("mcp.port", juce::jlimit (1024, 65535, port));
    s.saveIfNeeded();
}

bool IsToolGroupExpanded (const juce::String& group)
{
    const auto raw = GetToolbarGroupsSetting();

    //==========================================================================
    // 第 93 轮（用户第 2 项）：撤销/重做/切割都在「编辑」组里，但组默认是折叠的，
    // 用户会**找不到**（"把切割放到编辑里"之后点不到）。
    //
    // 这里区分两种情况：
    //   · 从来没记过任何分组状态（空串）→ 「编辑」默认展开，其它保持折叠；
    //   · 用户主动点过组头（串非空）→ 完全按记录走（他把编辑折起来就折不展开）。
    // 这样既不覆盖用户偏好，又保证第一次能看见新按钮。
    //==========================================================================
    if (raw.isEmpty())
        return group == "edit";

    const auto list = juce::StringArray::fromTokens (raw, ",", "");
    return list.contains (group);
}

void SetToolGroupExpanded (const juce::String& group, bool expanded)
{
    auto list = juce::StringArray::fromTokens (GetToolbarGroupsSetting(), ",", "");
    list.removeEmptyStrings();
    list.removeString (group);
    if (expanded)
        list.add (group);
    SetToolbarGroupsSetting (list.joinIntoString (","));
}

//==============================================================================
// 第 83 轮 A16：顶栏播放头读数格式（默认「分:秒.毫秒」）。
//==============================================================================
bool GetPlayheadFormatBarsSetting()
{
    return Settings().getBoolValue (kKeyPlayheadFormatBars, false);
}

void SetPlayheadFormatBarsSetting (bool bars)
{
    auto& s = Settings();
    s.setValue (kKeyPlayheadFormatBars, bars);
    s.saveIfNeeded();
}

int GetThemePresetSetting()
{
    return juce::jlimit (0, 32, Settings().getIntValue (kKeyThemePreset, 0));
}

void SetThemePresetSetting (int index)
{
    auto& s = Settings();
    s.setValue (kKeyThemePreset, juce::jlimit (0, 32, index));
    s.saveIfNeeded();
}

//==============================================================================
// 第 108 轮：自定义配色 + 氛围灯
//==============================================================================
juce::String GetThemeCustomSetting()
{
    return Settings().getValue (kKeyThemeCustom, juce::String());
}

void SetThemeCustomSetting (const juce::String& value)
{
    auto& s = Settings();
    s.setValue (kKeyThemeCustom, value);
    s.saveIfNeeded();
}

bool GetAmbienceEnabledSetting() { return Settings().getBoolValue (kKeyAmbienceEnabled, false); }
void SetAmbienceEnabledSetting (bool on)
{
    auto& s = Settings(); s.setValue (kKeyAmbienceEnabled, on); s.saveIfNeeded();
}
int GetAmbienceModeSetting()
{
    return juce::jlimit (0, 1, Settings().getIntValue (kKeyAmbienceMode, 0));
}
void SetAmbienceModeSetting (int mode)
{
    auto& s = Settings(); s.setValue (kKeyAmbienceMode, juce::jlimit (0, 1, mode)); s.saveIfNeeded();
}
float GetAmbienceThresholdSetting()
{
    return juce::jlimit (-60.0f, 0.0f, (float) Settings().getDoubleValue (kKeyAmbienceThreshold, -12.0));
}
void SetAmbienceThresholdSetting (float db)
{
    auto& s = Settings(); s.setValue (kKeyAmbienceThreshold, (double) db); s.saveIfNeeded();
}
float GetAmbienceMaxDbSetting()
{
    return juce::jlimit (-40.0f, 0.0f, (float) Settings().getDoubleValue (kKeyAmbienceMaxDb, 0.0));
}
void SetAmbienceMaxDbSetting (float db)
{
    auto& s = Settings(); s.setValue (kKeyAmbienceMaxDb, (double) db); s.saveIfNeeded();
}
float GetAmbienceCurveSetting()
{
    return juce::jlimit (0.2f, 4.0f, (float) Settings().getDoubleValue (kKeyAmbienceCurve, 1.0));
}
void SetAmbienceCurveSetting (float v)
{
    auto& s = Settings(); s.setValue (kKeyAmbienceCurve, (double) v); s.saveIfNeeded();
}
int GetAmbienceEaseSetting()
{
    return juce::jlimit (40, 4000, Settings().getIntValue (kKeyAmbienceEase, 400));
}
void SetAmbienceEaseSetting (int ms)
{
    auto& s = Settings(); s.setValue (kKeyAmbienceEase, juce::jlimit (40, 4000, ms)); s.saveIfNeeded();
}
int GetAmbienceColourASetting()
{
    return (int) (juce::uint32) Settings().getIntValue (kKeyAmbienceColourA, (int) 0xffe8ecf1u);
}
void SetAmbienceColourASetting (int argb)
{
    auto& s = Settings(); s.setValue (kKeyAmbienceColourA, argb); s.saveIfNeeded();
}
int GetAmbienceColourBSetting()
{
    return (int) (juce::uint32) Settings().getIntValue (kKeyAmbienceColourB, (int) 0xffc2c9d2u);
}
void SetAmbienceColourBSetting (int argb)
{
    auto& s = Settings(); s.setValue (kKeyAmbienceColourB, argb); s.saveIfNeeded();
}
int GetAmbienceGradientSetting()
{
    return juce::jlimit (0, 2, Settings().getIntValue (kKeyAmbienceGradient, 1));
}
void SetAmbienceGradientSetting (int type)
{
    auto& s = Settings(); s.setValue (kKeyAmbienceGradient, juce::jlimit (0, 2, type)); s.saveIfNeeded();
}
//==============================================================================
// 第 171 轮：标签页浏览器布局 —— 每个工具的默认浏览器归属。
//==============================================================================
namespace
{
// 第 173 轮：归属可以是四个默认区域、float，也可以是用户自建浏览器的 id（如 b1）。
bool IsValidToolHomeToken (const juce::String& home)
{
    if (home.isEmpty() || home.length() > 32)
        return false;
    for (int i = 0; i < home.length(); ++i)
    {
        const auto c = home[i];
        if (c == ';' || c == '=' || c == ' ' || c == '\t')
            return false;
    }
    return true;
}
} // namespace

juce::String GetToolBrowserHomeSetting (const juce::String& type, const juce::String& default_home)
{
    const auto raw = Settings().getValue (kKeyToolHomes, juce::String());
    for (const auto& pair : juce::StringArray::fromTokens (raw, ";", ""))
    {
        const int eq = pair.indexOfChar ('=');
        if (eq <= 0 || pair.substring (0, eq) != type)
            continue;
        const auto home = pair.substring (eq + 1).trim();
        if (IsValidToolHomeToken (home))
            return home;
    }
    return default_home;
}

void SetToolBrowserHomeSetting (const juce::String& type, const juce::String& home)
{
    auto arr = juce::StringArray::fromTokens (Settings().getValue (kKeyToolHomes, juce::String()), ";", "");
    arr.removeEmptyStrings();
    for (int i = arr.size() - 1; i >= 0; --i)
        if (arr[i].startsWith (type + "="))
            arr.remove (i);
    if (type.isNotEmpty() && IsValidToolHomeToken (home))
        arr.add (type + "=" + home);
    auto& s = Settings();
    s.setValue (kKeyToolHomes, arr.joinIntoString (";"));
    s.saveIfNeeded();
}

void ClearToolBrowserHomeSettings()
{
    auto& s = Settings();
    s.setValue (kKeyToolHomes, juce::String());
    s.saveIfNeeded();
}

int GetAmbienceBandSetting()
{
    return juce::jlimit (0, 3, Settings().getIntValue (kKeyAmbienceBand, 0));
}
void SetAmbienceBandSetting (int band)
{
    auto& s = Settings(); s.setValue (kKeyAmbienceBand, juce::jlimit (0, 3, band)); s.saveIfNeeded();
}

juce::String GetLastTeardownCrashPlugin()
{
    return Settings().getValue (kKeyLastTeardownCrashPlugin, juce::String());
}
void SetLastTeardownCrashPlugin (const juce::String& plugin_name)
{
    auto& s = Settings();
    s.setValue (kKeyLastTeardownCrashPlugin, plugin_name);
    s.saveIfNeeded();   // ← 必须立即落盘
}

//==============================================================================
// 第 138 轮：插件状态恢复卡死防护（细节见 AppSettings.h 的说明）。
//==============================================================================
juce::String GetPendingPluginStateRestore()
{
    return Settings().getValue (kKeyPendingPluginStateRestore, juce::String());
}
void SetPendingPluginStateRestore (const juce::String& token)
{
    auto& s = Settings();
    if (s.getValue (kKeyPendingPluginStateRestore, juce::String()) == token)
        return;
    s.setValue (kKeyPendingPluginStateRestore, token);
    s.saveIfNeeded();   // ← 必须立即落盘：下一秒进程可能就被结束了
}

namespace
{
juce::StringArray SplitTokens (const juce::String& raw)
{
    juce::StringArray out;
    out.addLines (raw);
    out.trim();
    out.removeEmptyStrings();
    return out;
}
} // namespace

juce::String ConsumePendingPluginStateRestoreHang()
{
    const auto token = GetPendingPluginStateRestore();
    if (token.isEmpty())
        return {};
    SetPendingPluginStateRestore (juce::String());   // 只处理一次
    SetPluginStateRestoreSkipped (token, true);
    return token;
}

bool IsPluginStateRestoreSkipped (const juce::String& token)
{
    if (token.isEmpty())
        return false;
    return SplitTokens (Settings().getValue (kKeySkipPluginStateRestore, juce::String()))
        .contains (token);
}

void SetPluginStateRestoreSkipped (const juce::String& token, bool skipped)
{
    if (token.isEmpty())
        return;
    auto& s = Settings();
    auto list = SplitTokens (s.getValue (kKeySkipPluginStateRestore, juce::String()));
    if (skipped)
    {
        if (list.contains (token))
            return;
        list.add (token);
    }
    else
    {
        if (! list.contains (token))
            return;
        list.removeString (token);
    }
    s.setValue (kKeySkipPluginStateRestore, list.joinIntoString ("\n"));
    s.saveIfNeeded();
}

//==============================================================================
// 第 162 轮：快捷键覆盖。
//==============================================================================
namespace
{
constexpr const char* kKeyShortcuts = "ui.shortcuts";

juce::StringArray ParseShortcutLines()
{
    juce::StringArray out;
    out.addLines (Settings().getValue (kKeyShortcuts, juce::String()));
    out.trim();
    out.removeEmptyStrings();
    return out;
}
} // namespace

juce::String GetShortcutOverride (const juce::String& action)
{
    for (const auto& line : ParseShortcutLines())
        if (line.upToFirstOccurrenceOf ("|", false, false).trim() == action)
            return line.fromFirstOccurrenceOf ("|", false, false).trim();
    return {};
}

void SetShortcutOverride (const juce::String& action, const juce::String& key_description)
{
    if (action.isEmpty() || key_description.isEmpty())
        return;
    auto lines = ParseShortcutLines();
    for (int i = 0; i < lines.size(); ++i)
        if (lines[i].upToFirstOccurrenceOf ("|", false, false).trim() == action)
        {
            lines.set (i, action + "|" + key_description);
            Settings().setValue (kKeyShortcuts, lines.joinIntoString ("\n"));
            Settings().saveIfNeeded();
            return;
        }
    lines.add (action + "|" + key_description);
    Settings().setValue (kKeyShortcuts, lines.joinIntoString ("\n"));
    Settings().saveIfNeeded();
}

void ClearShortcutOverride (const juce::String& action)
{
    auto lines = ParseShortcutLines();
    for (int i = lines.size(); --i >= 0;)
        if (lines[i].upToFirstOccurrenceOf ("|", false, false).trim() == action)
            lines.remove (i);
    Settings().setValue (kKeyShortcuts, lines.joinIntoString ("\n"));
    Settings().saveIfNeeded();
}

juce::StringArray GetAllShortcutActions()
{
    juce::StringArray out;
    for (const auto& a : GetShortcutActions())
        out.add (juce::String (a.key));
    return out;
}

//==============================================================================
// 第 161 轮：插件实例化卡死隔离（与"音色恢复跳过"同构，见 AppSettings.h）。
//==============================================================================
juce::String GetPendingPluginCreate()
{
    return Settings().getValue (kKeyPendingPluginCreate, juce::String());
}

void SetPendingPluginCreate (const juce::String& token)
{
    auto& s = Settings();
    if (s.getValue (kKeyPendingPluginCreate, juce::String()) == token)
        return;
    s.setValue (kKeyPendingPluginCreate, token);
    s.saveIfNeeded();   // 必须立即落盘：下一瞬间进程可能就被结束了
}

bool IsPluginCreateSkipped (const juce::String& token)
{
    if (token.isEmpty())
        return false;
    return SplitTokens (Settings().getValue (kKeySkipPluginCreate, juce::String()))
        .contains (token);
}

void SetPluginCreateSkipped (const juce::String& token, bool skipped)
{
    if (token.isEmpty())
        return;
    auto& s = Settings();
    auto list = SplitTokens (s.getValue (kKeySkipPluginCreate, juce::String()));
    if (skipped)
    {
        if (list.contains (token))
            return;
        list.add (token);
    }
    else
    {
        if (! list.contains (token))
            return;
        list.removeString (token);
    }
    s.setValue (kKeySkipPluginCreate, list.joinIntoString ("\n"));
    s.saveIfNeeded();
}

juce::String ConsumePendingPluginCreateHang()
{
    const auto token = GetPendingPluginCreate();
    if (token.isEmpty())
        return {};
    SetPendingPluginCreate (juce::String());   // 只处理一次
    SetPluginCreateSkipped (token, true);
    return token;
}

//==============================================================================
// 第 66 轮：应用内 AI 助手设置。
//==============================================================================
namespace
{
// 归一成"可以被 BuildChatEndpoint 直接追加 /chat/completions"的形式。
juce::String NormaliseAiBaseUrl (juce::String value)
{
    value = value.trim();
    if (value.isEmpty())
        value = kDefaultAiBaseUrl;

    while (value.endsWithChar ('/'))
        value = value.dropLastCharacters (1);
    // 允许用户只填主机名（https://api.deepseek.com）：补齐 /v1，避免请求打到
    // 一个不存在的路径上（OpenAI 兼容服务几乎都把接口挂在 /v1 下）。
    if (! value.containsIgnoreCase ("/v1") && ! value.containsIgnoreCase ("/v2")
        && ! value.containsIgnoreCase ("/openai")
        && ! value.containsIgnoreCase ("/chat/completions"))
        value += "/v1";
    return value;
}
} // namespace

juce::String GetAiBaseUrlSetting()
{
    // 环境变量优先：CI / 临时切换服务 / 本地 Ollama 都省得改设置文件。
    const auto env = juce::SystemStats::getEnvironmentVariable ("AUGUST_AI_BASE_URL", {}).trim();
    if (env.isNotEmpty())
        return NormaliseAiBaseUrl (env);

    return NormaliseAiBaseUrl (Settings().getValue (kKeyAiBaseUrl, kDefaultAiBaseUrl));
}

void SetAiBaseUrlSetting (const juce::String& url)
{
    auto& s = Settings();
    s.setValue (kKeyAiBaseUrl, url.trim());
    s.saveIfNeeded();
}

juce::String GetAiApiKeySetting()
{
    auto key = Settings().getValue (kKeyAiApiKey, juce::String()).trim();

    // 环境变量回退：命令行 / CI 用起来不必把 Key 写进设置文件。
    if (key.isEmpty())
    {
        for (const char* name : { "AUGUST_AI_API_KEY", "DEEPSEEK_API_KEY", "OPENAI_API_KEY" })
        {
            const auto env = juce::SystemStats::getEnvironmentVariable (name, {}).trim();
            if (env.isNotEmpty())
                return env;
        }
    }
    return key;
}

void SetAiApiKeySetting (const juce::String& key)
{
    auto& s = Settings();
    s.setValue (kKeyAiApiKey, key.trim());
    s.saveIfNeeded();
}

juce::String GetAiModelSetting()
{
    const auto env = juce::SystemStats::getEnvironmentVariable ("AUGUST_AI_MODEL", {}).trim();
    if (env.isNotEmpty())
        return env;

    auto model = Settings().getValue (kKeyAiModel, kDefaultAiModel).trim();
    return model.isEmpty() ? juce::String (kDefaultAiModel) : model;
}

void SetAiModelSetting (const juce::String& model)
{
    auto& s = Settings();
    s.setValue (kKeyAiModel, model.trim());
    s.saveIfNeeded();
}

bool GetAiAllowDestructiveSetting()
{
    return Settings().getBoolValue (kKeyAiAllowDestructive, false);
}

void SetAiAllowDestructiveSetting (bool allow)
{
    auto& s = Settings();
    s.setValue (kKeyAiAllowDestructive, allow);
    s.saveIfNeeded();
}


//==============================================================================
// 第 125 轮：界面 / 导出参数
//==============================================================================
double GetUiFontScale()
{
    return juce::jlimit (0.75, 1.50, Settings().getDoubleValue (kKeyUiFontScale, 1.0));
}
void SetUiFontScale (double scale)
{
    Settings().setValue (kKeyUiFontScale, juce::jlimit (0.75, 1.50, scale));
    Settings().saveIfNeeded();
}
int GetTrackHeightSetting()
{
    return juce::jlimit (48, 112, Settings().getIntValue (kKeyUiTrackHeight, 64));
}
void SetTrackHeightSetting (int h)
{
    Settings().setValue (kKeyUiTrackHeight, juce::jlimit (48, 112, h));
    Settings().saveIfNeeded();
}
juce::Point<int> GetUiWindowSize()
{
    const auto v = Settings().getValue (kKeyUiWindowSize, "1000x600");
    const int w = v.upToFirstOccurrenceOf ("x", false, false).getIntValue();
    const int h = v.fromFirstOccurrenceOf ("x", false, false).getIntValue();
    return { juce::jlimit (800, 3840, w > 0 ? w : 1000),
             juce::jlimit (500, 2160, h > 0 ? h : 600) };
}
void SetUiWindowSize (int w, int h)
{
    Settings().setValue (kKeyUiWindowSize,
        juce::String (juce::jlimit (800, 3840, w)) + "x"
            + juce::String (juce::jlimit (500, 2160, h)));
    Settings().saveIfNeeded();
}
int GetExportBitsPerSample()
{
    const int v = Settings().getIntValue (kKeyExportBits, 24);
    return (v == 16 || v == 32) ? v : 24;
}
void SetExportBitsPerSample (int bits)
{
    Settings().setValue (kKeyExportBits, (bits == 16 || bits == 32) ? bits : 24);
    Settings().saveIfNeeded();
}
int GetExportOggQuality()
{
    return juce::jlimit (0, 10, Settings().getIntValue (kKeyExportQuality, 6));
}
void SetExportOggQuality (int q)
{
    Settings().setValue (kKeyExportQuality, juce::jlimit (0, 10, q));
    Settings().saveIfNeeded();
}
juce::String GetMp3LamePath()
{
    return Settings().getValue (kKeyMp3LamePath, juce::String());
}
void SetMp3LamePath (const juce::String& path)
{
    Settings().setValue (kKeyMp3LamePath, path);
    Settings().saveIfNeeded();
}
int GetExportMp3Quality()
{
    return juce::jlimit (0, 23, Settings().getIntValue (kKeyExportMp3Quality, 20));
}
void SetExportMp3Quality (int option_index)
{
    Settings().setValue (kKeyExportMp3Quality, juce::jlimit (0, 23, option_index));
    Settings().saveIfNeeded();
}
bool GetExportLoopOnly()
{
    return Settings().getBoolValue (kKeyExportLoopOnly, false);
}
void SetExportLoopOnly (bool on)
{
    Settings().setValue (kKeyExportLoopOnly, on);
    Settings().saveIfNeeded();
}

} // namespace august

namespace august {

//==============================================================================
// 第 140 轮（用户："打开程序时显示一个最近打开列表"）。
// 存成换行分隔的绝对路径（路径里不会出现换行，比 JSON 省事、肉眼可读）。
//==============================================================================
namespace {
constexpr const char* kKeyRecentProjects = "ui.recentProjects";

juce::StringArray ReadRecentProjects()
{
    juce::StringArray out;
    for (const auto& line : juce::StringArray::fromLines (
             Settings().getValue (kKeyRecentProjects, juce::String())))
    {
        const auto trimmed = line.trim();
        if (trimmed.isNotEmpty() && ! out.contains (trimmed))
            out.add (trimmed);
    }
    return out;
}

void WriteRecentProjects (const juce::StringArray& paths)
{
    juce::StringArray capped;
    for (const auto& p : paths)
    {
        if (capped.size() >= kMaxRecentProjects)
            break;
        capped.add (p);
    }
    Settings().setValue (kKeyRecentProjects, capped.joinIntoString ("\n"));
    Settings().saveIfNeeded();
}
} // namespace

juce::StringArray GetRecentProjectPaths()
{
    return ReadRecentProjects();
}

void AddRecentProjectPath (const juce::String& path)
{
    const auto trimmed = path.trim();
    if (trimmed.isEmpty())
        return;

    auto paths = ReadRecentProjects();
    paths.removeString (trimmed, true);            // 忽略大小写去重
    paths.insert (0, trimmed);
    WriteRecentProjects (paths);
}

void RemoveRecentProjectPath (const juce::String& path)
{
    auto paths = ReadRecentProjects();
    paths.removeString (path.trim(), true);
    WriteRecentProjects (paths);
}

} // namespace august
