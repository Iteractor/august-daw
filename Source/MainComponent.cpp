#include "MainComponent.h"
#include "UI/MacroWindow.h"
#include "UI/HistoryPanelWindow.h"
#include "UI/ShortcutSettingsWindow.h"
#include "ShortcutActions.h"
#include "Model/OperationLog.h"
#include "UI/ManualButton.h"
#include "UI/DrumGridWindow.h"
#include "UI/Sf2PresetBrowserWindow.h"   // 托管时关窗回调不 let it self-delete
#include "UI/InstrumentWindow.h"   // 独立窗口关闭接管
#include "Plugins/MissingPluginFinder.h"
#include <thread>
#include "Mix/TrackKnobMath.h"
#include "UI/Theme.h"
#include "UI/AugustLookAndFeel.h"

#include <set>
#include <algorithm>
#include "UI/ManualLink.h"   // 全局「书」按钮回调
#include "UI/SpaceKeyHandler.h"   // 空格先统一暂停
#include "UI/UiAnim.h"
#include "AppLog.h"
#include "UI/LoadingOverlay.h"
#include "UI/MissingPluginDialog.h"   // 丢失插件清单
#include "AppSettings.h"
#include "Audio/Mp3Export.h"
#include "MidiExport.h"
// （MCP P4）：把 MCP 服务挂到正在运行的宿主上（本机 TCP）。
#include "Mcp/McpServer.h"
#include "Mcp/McpSession.h"
#include "Mcp/McpTcpServer.h"
#include "Mix/MixEngine.h"
#include "Mix/MixLog.h"
#include "Mix/MixModels.h"
#include "UI/AutomationEditorWindow.h"
#include "UI/ChooserLifetime.h"

namespace {
//==============================================================================
// （用户："让浏览器布局可以改（在设置里）"）：
// 可停靠工具清单 = 设置「布局」栏的数据源，也是"默认归属区域"的唯一表。
// 新加工具时只改这里 + 打开处传的默认 home 即可。
//==============================================================================
struct ToolHomeDef
{
    const char* type;
    const char8_t* title;
    const char* default_home;
};

const ToolHomeDef* ToolHomeDefs (int& count_out)
{
    static const ToolHomeDef kDefs[] = {
        { "files",          u8"文件浏览器",     "left" },
        { "plugins",        u8"插件库",         "left" },
        { "sf2",            u8"SF2 预置浏览器", "left" },
        { "manual",         u8"说明书",         "right" },
        { "mcp_manual",     u8"MCP 说明",       "right" },
        { "settings",       u8"设置",           "right" },
        { "shortcuts",      u8"快捷键设置",     "right" },
        { "history",        u8"操作清单",       "right" },
        { "aichat",         u8"AI 助手",        "right" },
        { "waveform",       u8"波形",           "right" },
        { "piano",          u8"钢琴窗",         "center" },
        { "automation",     u8"自动化编辑器",   "center" },
        { "pattern",        u8"片段编辑器",     "center" },
        { "audioclip",      u8"音频片段编辑器", "center" },
        { "drumgrid",       u8"鼓机网格",       "center" },
        { "env",            u8"包络编辑器",     "bottom" },
        { "nodegraph",      u8"混音节点图",     "bottom" },
        { "mixer_overview", u8"混音总览",       "bottom" },
        { "macro",          u8"宏",             "bottom" },
        { "group",          u8"编组",           "bottom" },
        { "instrument",     u8"内置乐器",       "bottom" },
    };
    count_out = (int) (sizeof (kDefs) / sizeof (kDefs[0]));
    return kDefs;
}

juce::String ToolDefaultHome (const juce::String& type)
{
    int n = 0;
    const auto* defs = ToolHomeDefs (n);
    for (int i = 0; i < n; ++i)
        if (type == defs[i].type)
            return juce::String (defs[i].default_home);
    return {};
}

//==============================================================================
// 命名布局方案的存取（AppSettings 的 ui_layout_schemes，JSON 数组）。
// 每个方案 = { name, layout: 标签外壳完整状态 JSON 字符串, homes: { 工具: 归属 } }。
//==============================================================================
juce::Array<juce::var> ReadLayoutSchemes()
{
    juce::Array<juce::var> out;
    juce::var parsed;
    const auto raw = august::GetAppSettings().getValue ("ui_layout_schemes");
    if (raw.isNotEmpty() && juce::JSON::parse (raw, parsed).wasOk())
        if (auto* arr = parsed.getArray())
            out = *arr;
    return out;
}

void WriteLayoutSchemes (const juce::Array<juce::var>& arr)
{
    auto& s = august::GetAppSettings();
    s.setValue ("ui_layout_schemes", juce::JSON::toString (juce::var (arr), false));
    s.saveIfNeeded();
}

std::vector<juce::String> ListLayoutSchemes()
{
    std::vector<juce::String> names;
    for (const auto& v : ReadLayoutSchemes())
        if (auto* o = v.getDynamicObject())
        {
            const auto name = o->getProperty ("name").toString();
            if (name.isNotEmpty())
                names.push_back (name);
        }
    return names;
}

void DeleteLayoutScheme (const juce::String& name)
{
    auto arr = ReadLayoutSchemes();
    for (int i = arr.size() - 1; i >= 0; --i)
        if (auto* o = arr[i].getDynamicObject(); o != nullptr && o->getProperty ("name").toString() == name)
            arr.remove (i);
    WriteLayoutSchemes (arr);
}

std::vector<august::BrowserLayoutTool> MakeBrowserLayoutToolList()
{
    std::vector<august::BrowserLayoutTool> out;
    int n = 0;
    const auto* defs = ToolHomeDefs (n);
    for (int i = 0; i < n; ++i)
    {
        august::BrowserLayoutTool t;
        t.type = defs[i].type;
        t.title = juce::String (defs[i].title);
        t.home = august::GetToolBrowserHomeSetting (t.type, juce::String (defs[i].default_home));
        out.push_back (std::move (t));
    }
    return out;
}

// 探针用：离屏截图时注入的固定频段数据（仅测试路径，正常为 0）。
std::vector<std::vector<float>> g_debug_spectrum_bands;
int g_debug_spectrum_num_bands = 0;


// A4：关闭询问里选了「保存」但工程还没存过盘时，另存为是异步
// FileChooser，保存成功后要接着退出；成功/失败/取消都在保存流程里清掉。
bool g_quit_after_save = false;

const juce::Identifier kNodeNotes { "Notes" };
const juce::Identifier kPropClipId { "id" };
const juce::Identifier kPropTrackId { "id" };
const juce::Identifier kPropTrackType { "type" };

//==============================================================================
// 插件编辑器窗口：显示 AudioProcessor 的 GUI，关闭按钮回调销毁。
// 内容（编辑器）由窗口持有，窗口销毁即编辑器销毁（先于插件实例）。
class PluginEditorWindow final : public juce::DocumentWindow
{
public:
    PluginEditorWindow (juce::AudioProcessor* plugin, std::function<void()> on_closed)
        : juce::DocumentWindow (plugin->getName(), august::ui::Theme::GetWindowBackground(),
                                juce::DocumentWindow::allButtons),
          _on_closed (std::move (on_closed))
    {
        setUsingNativeTitleBar (false);   // 统一深色自绘标题栏
        setResizable (true, true);

        auto* editor = plugin->createEditorIfNeeded();
        if (editor != nullptr)
        {
            setContentOwned (editor, true);
            centreWithSize (juce::jmax (editor->getWidth(), 500),
                            juce::jmax (editor->getHeight(), 400));
        }
        else
        {
            setContentOwned (new juce::Label ("no-editor", "Plugin has no editor UI"), true);
            setSize (320, 80);
        }

        // （MT-PowerDrumKit 黑屏）：这类第三方插件编辑器常带自己的原生子窗口，
        // 对承载它们的顶层窗口做 alpha 淡入会把整个客户区画成黑色（标题栏还在）。
        // 插件界面不该套宿主窗口动效：直接显示并置前，窗口内容由插件自己绘制。
        setAlpha (1.0f);
        setVisible (true);
        toFront (true);
    }

    void closeButtonPressed() override
    {
        // 不能在窗口自身的回调中删除自身：JUCE 在 closeButtonPressed 返回后仍会
        // 继续使用窗口对象，同步 reset() 会 use-after-free 崩溃。
        // 延后到消息循环执行（此时回调已返回，销毁安全）。
        juce::MessageManager::callAsync ([on_closed = _on_closed] { on_closed(); });
    }

private:
    std::function<void()> _on_closed;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginEditorWindow)
};

//==============================================================================
// 主输出波形显示：定时读取引擎最近一块输出并绘制。
// 上方：左右声道波形叠加（同中线）；下方：频谱（对数频段响度）。
class WaveformDisplayComponent final : public juce::Component, private juce::Timer
{
public:
    WaveformDisplayComponent (august::AudioEngine& engine, august::ProjectModel& model)
        : _engine (engine), _model (&model), _left (8192, 0.0f), _right (8192, 0.0f),
          // performRealOnlyForwardTransform 要求 2 * getSize() 个 float
          // （输出为 size 个交错复数 re/im），8192 点 FFT 需 16384 个 float。
          _spectrum_data (1 << (kFFTOrder + 1), 0.0f), _fft (kFFTOrder),
          _loudness_history ((size_t) kLoudnessHistorySize, -100.0f)
    {
        addAndMakeVisible (_manual_button);
        // 频谱频段数可配置（右键菜单切换），初值取持久化设置。
        _num_bands = august::GetSpectrumBandCountSetting();
        _band_levels.assign ((size_t) _num_bands, 0.0f);
        _pin_button.setTooltip (juce::String (u8"窗口置顶显示"));
        _pin_button.onClick = [this]
        {
            if (OnPinChanged)
                OnPinChanged (_pin_button.getToggleState());
        };
        addAndMakeVisible (_pin_button);
        startTimerHz (30);
    }


    ~WaveformDisplayComponent() override { stopTimer(); }

    void timerCallback() override
    {
        // 图渲染连续崩溃（SEH 已拦截，宿主存活）——提示用户
        // 移除/重载出问题的第三方插件。只提示一次，不重复打扰。
        const int crashes = _engine.GetMixEngine().GetGraphCrashCount();
        if (crashes >= 20 && ! _crash_warning_shown)
        {
            _crash_warning_shown = true;
            juce::MessageManager::callAsync ([]
            {
                juce::AlertWindow::showMessageBoxAsync (
                    juce::MessageBoxIconType::WarningIcon,
                    juce::String (u8"插件崩溃"),
                    "An audio plugin crashed repeatedly during playback. The host "
                    "protected itself (the affected output is muted). Try removing or "
                    "reloading the third-party plugin on your tracks.");
            });
        }
        // 每个 timer tick 采一次电平（30Hz × 600 = 约 20 秒历史）。
        PushLoudnessSample();
        repaint();
    }

    void PushLoudnessSample() noexcept
    {
        if (_loudness_history.empty())
            return;
        // 取当前主输出波形（与 paint 同源）；不播放时 GetMasterWaveform 返回 0 条，
        // 此时记 -100dB（静音），历史自然往下走。
        _engine.GetMasterWaveform (_left.data(), _right.data(), (int) _left.size());
        double sum = 0.0;
        int count = 0;
        for (size_t i = 0; i < _left.size(); ++i)
        {
            const double l = _left[i];
            const double r = i < _right.size() ? _right[i] : 0.0;
            sum += l * l + r * r;
            ++count;
        }
        const double rms = count > 0 ? std::sqrt (sum / (double) count) : 0.0;
        const double db = rms > 1.0e-7 ? 20.0 * std::log10 (rms) : -100.0;
        _loudness_history[(size_t) _loudness_head] = (float) juce::jlimit (-100.0, 6.0, db);
        _loudness_head = (_loudness_head + 1) % kLoudnessHistorySize;
    }

    void paint (juce::Graphics& g) override
    {
        august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().panel_bg);

        const int w = getWidth();
        const int h = getHeight();
        //==========================================================================
        // （用户 #16 + "电平和主输出的分界线也要可拖"）：
        // 三栏 = 主输出波形 / 电平历史 / 频谱。**两条**分界线都可拖；
        // 拖其中一条时，另外两栏按它们当前的比例**等比压缩/扩张**
        //（见 mouseDown/mouseDrag 的 _divider_drag_index）。
        //==========================================================================
        const auto areas = ComputeWaveformAreas (w, h);
        const auto waveform_area = areas[0];
        const auto loudness_area = areas[1];
        const auto spectrum_area = areas[2];
        // 命中测试与绘制共用这两个 y（旧写法只算了区域，没回写分界线位置 ——
        // 结果两条线都画在 y=0，鼠标也永远抓不到）。
        _divider_wave_y = waveform_area.getBottom();
        _divider_loud_y = loudness_area.getBottom();

        // 分界线 + 标题。
        g.setColour (august::ui::Theme::Current().grid_line);
        g.drawHorizontalLine (waveform_area.getBottom(), 0.0f, (float) w);
        g.setColour (august::ui::Theme::Current().dim_text);
        g.setFont (august::ui::UiFontOptions (12.0f));
        g.drawText (juce::String (u8"主输出（") + juce::String (_engine.GetWaveformSampleRate()) + " Hz)",
                    juce::Rectangle<int> (6, 4, w - 12, 18), juce::Justification::topLeft);
        // 右上角「书」按钮占 w-28..w-6，置顶开关要排在它左边，
        // 以前两者重叠成"□ 置顶▤"。
        _pin_button.setBounds (w - 96, 2, 58, 18);
        g.drawText (juce::String (juce::String (u8"频谱（")) + juce::String (_num_bands)
                        + juce::String (u8" 段 · 右键改段数/模式)"),
                    juce::Rectangle<int> (6, spectrum_area.getY() + 4, w - 12, 18),
                    juce::Justification::topLeft);
        // 第三栏标题（与波形、频谱平级）。
        g.drawText (juce::String (u8"电平历史（近 20 秒 · RMS dBFS）"),
                    juce::Rectangle<int> (6, loudness_area.getY() + 2, w - 12, 16),
                    juce::Justification::topLeft);

        const int num = _engine.GetMasterWaveform (_left.data(), _right.data(), (int) _left.size());
        // f：★ 绝不在这里 `if (num <= 0) return;` —— 没有主输出波形
        // 数据（未播放 / 无设备）时，整个频谱区与来源表会跟着一起消失，用户连
        // "有哪些来源、能不能勾选"都看不到（ e 的滚动探针正是撞上这个）。
        // 下面的波形绘制循环都是 `i < num`，num=0 时自然不执行，安全。
        // e：不再计算 master 总图频谱（ComputeSpectrum 保留供以后复用）。

        const float amp = waveform_area.getHeight() / 2.0f - 14.0f;
        const float cy = (float) waveform_area.getCentreY();

        // 中线。
        g.setColour (august::ui::Theme::Current().grid_line);
        g.drawHorizontalLine ((int) cy, 0.0f, (float) w);

        // ---- （用户要求）：削波检测 —— 采样幅度贴到满幅即视为削波。 ----
        // 监听链路里 |v| ≥ 1.0 就是硬削顶（写 24bit 时被截成方波）。这里用略低的阈值
        // 提前预警；一旦发现削波，波形整体转红并画 ±满幅标线 + 标签。
        constexpr float kClipLevel = 0.999f;
        bool clipped = false;
        for (int i = 0; i < num; ++i)
        {
            if (std::fabs (_left[i]) >= kClipLevel || std::fabs (_right[i]) >= kClipLevel)
            {
                clipped = true;
                break;
            }
        }

        // 左右声道叠加（同一中线，分色）。削波时一律画红（提示"这里已经超满幅"）。
        for (int c = 0; c < 2; ++c)
        {
            const auto* data = c == 0 ? _left.data() : _right.data();
            // 左右声道用两个可区分的识别色（数据色）；削波一律 danger。
            // （浅色主题）：「亮绿 + 浅蓝」压在浅灰上几乎看不见 —— 浅色主题
            // 改用同一色相的深色版，深色主题保持鲜亮。
            const auto& th = august::ui::Theme::Current();
            const bool light = august::ui::Theme::IsLight();
            const auto left_col  = (light ? juce::Colour (0xff1f7a36)   // theme-ok: 左声道
                                          : juce::Colour (0xff8fe36a)).withAlpha (0.92f); // theme-ok
            const auto right_col = (light ? juce::Colour (0xff1f5fa0)   // theme-ok: 右声道
                                          : juce::Colour (0xff7cc8ff)).withAlpha (0.92f); // theme-ok
            g.setColour (clipped ? (c == 0 ? th.danger : th.danger.brighter (0.35f))
                                 : (c == 0 ? left_col : right_col));

            juce::Path path;
            for (int i = 0; i < num; ++i)
            {
                const float x = (float) i / (float) (num - 1) * (float) w;
                const float y = cy + juce::jlimit (-1.0f, 1.0f, data[i]) * amp;
                if (i == 0)
                    path.startNewSubPath (x, y);
                else
                    path.lineTo (x, y);
            }
            g.strokePath (path, juce::PathStrokeType (1.0f));
        }

        if (clipped)
        {
            // 上下限（±满幅）标线 + 醒目标签。
            g.setColour (august::ui::Theme::Current().danger.withAlpha (0.7f));
            g.drawLine (0.0f, cy - amp, (float) w, cy - amp, 1.0f);
            g.drawLine (0.0f, cy + amp, (float) w, cy + amp, 1.0f);
            g.setColour (august::ui::Theme::Current().danger);
            g.setFont (juce::Font (august::ui::UiFontOptions (13.0f, juce::Font::bold)));
            g.drawText (u8"削波 CLIP", juce::Rectangle<int> (w - 130, 4, 124, 18),
                        juce::Justification::centredRight);
        }

        //==========================================================================
        // （用户第 11 项）+ 重写：来源表 + 表格图例 +
        // 叠加/堆叠双模式。见 DrawTrackSpectrum。
        //==========================================================================
        DrawTrackSpectrum (g, spectrum_area);

        //==========================================================================
        // （用户 #16）：电平历史曲线（与波形/频谱并列的第三栏）。
        // 横轴 = 最近 600 次 30Hz 采样（约 20 秒），纵轴 = -60..0 dBFS。
        // 全静态数据：没有播放时画一条 -100dB 的底线，仍能看出"这是第三栏"。
        //==========================================================================
        {
            const auto& th = august::ui::Theme::Current();
            const int top = loudness_area.getY() + 18;
            const int bottom = loudness_area.getBottom() - 2;
            const int plot_h = juce::jmax (4, bottom - top);
            g.setColour (th.grid_line);
            for (int db = -60; db <= 0; db += 20)
            {
                const int y = bottom - (int) ((double) (db + 60) / 60.0 * (double) plot_h);
                g.drawHorizontalLine (y, 34.0f, (float) (w - 6));
            }
            g.setColour (th.dim_text);
            g.setFont (august::ui::UiFontOptions (10.0f));
            g.drawText ("0", juce::Rectangle<int> (4, bottom - plot_h, 28, 12),
                        juce::Justification::centredLeft);
            g.drawText ("-60", juce::Rectangle<int> (4, bottom - 12, 28, 12),
                        juce::Justification::centredLeft);

            juce::Path path;
            for (int i = 0; i < kLoudnessHistorySize; ++i)
            {
                const float db = DebugLoudnessAt ((_loudness_head + i) % kLoudnessHistorySize);
                const float x = 34.0f + (float) i / (float) (kLoudnessHistorySize - 1)
                                * (float) juce::jmax (1, w - 40);
                const float y = (float) bottom
                                - juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f) * (float) plot_h;
                if (i == 0) path.startNewSubPath (x, y);
                else path.lineTo (x, y);
            }
            g.setColour (th.success);
            g.strokePath (path, juce::PathStrokeType (1.5f));
        }

        // 分界线（**两条**都可拖）：波形/电平、电平/频谱。拖动中的那条高亮。
        for (int i = 0; i < 2; ++i)
        {
            const int dy = (i == 0) ? _divider_wave_y : _divider_loud_y;
            const bool active = (_divider_drag_index == i);
            const auto& th = august::ui::Theme::Current();
            // grid_line 本来就很暗，两条分界线在深色主题下几乎看不见。
            // 提亮到"能看见但不抢内容"的程度，拖动中的那条用 accent。
            g.setColour (active ? th.accent : th.grid_line.brighter (0.65f));
            g.drawHorizontalLine (dy, 0.0f, (float) w);
            // 抓手提示：中间三小点（离得近一点，两条分开时也能各自抓到）。
            g.setColour (active ? th.accent : th.dim_text);
            for (int dx = -8; dx <= 8; dx += 8)
                g.fillEllipse ((float) w / 2.0f + (float) dx - 2.0f,
                               (float) dy - 2.0f, 4.0f, 4.0f);
        }
    }

private:
    //==========================================================================
    // （用户第 11 项）：某轨最近输出 -> 对数频段电平。
    // 复用 _fft（FFT 对象本身无状态）；缓冲用独立的 _track_fft_data，
    // 避免和 master 那条路径（_spectrum_data）互相覆盖。
    //==========================================================================
    bool ComputeTrackBands (int track_id, std::vector<float>& out_levels)
    {
        const int fft_size = 1 << kFFTOrder;
        if ((int) _track_samples.size() < fft_size)
            _track_samples.assign ((size_t) fft_size, 0.0f);
        if ((int) _track_fft_data.size() < 2 * fft_size)
            _track_fft_data.assign ((size_t) (2 * fft_size), 0.0f);

        const int got = _engine.GetTrackWaveform (track_id, _track_samples.data(), fft_size);
        if (got < fft_size / 4)
            return false;

        const double sample_rate = _engine.GetWaveformSampleRate() > 0.0
                                       ? _engine.GetWaveformSampleRate() : 44100.0;

        std::fill (_track_fft_data.begin(), _track_fft_data.end(), 0.0f);
        for (int i = 0; i < fft_size; ++i)
        {
            const float window = 0.5f - 0.5f * std::cos (
                2.0f * juce::MathConstants<float>::pi * (float) i / (float) (fft_size - 1));
            _track_fft_data[(size_t) i] = _track_samples[(size_t) i] * window;
        }
        _fft.performRealOnlyForwardTransform (_track_fft_data.data(), false);

        const double nyquist = sample_rate / 2.0;
        const double f_min = juce::jmin (40.0, nyquist / 2.0);
        const double f_max = juce::jmin (20000.0, nyquist);
        const double log_min = std::log (f_min);
        const double log_max = std::log (f_max);
        const int num_bands = juce::jmax (4, _num_bands);
        const double bins_per_hz = (double) fft_size / sample_rate;

        out_levels.assign ((size_t) num_bands, 0.0f);
        for (int band = 0; band < num_bands; ++band)
        {
            const double f0 = std::exp (log_min + (log_max - log_min) * (double) band / (double) num_bands);
            const double f1 = std::exp (log_min + (log_max - log_min) * (double) (band + 1) / (double) num_bands);
            const int bin0 = juce::jmax (1, (int) (f0 * bins_per_hz));
            const int bin1 = juce::jmin (fft_size / 2, (int) (f1 * bins_per_hz) + 1);

            double sum = 0.0;
            int count = 0;
            for (int bin = bin0; bin < bin1 && bin < fft_size / 2; ++bin)
            {
                const float re = _track_fft_data[(size_t) (2 * bin)];
                const float im = _track_fft_data[(size_t) (2 * bin + 1)];
                sum += std::sqrt ((double) re * re + (double) im * im);
                ++count;
            }
            const double average = count > 0 ? sum / count : 0.0;
            // 归一化：8192 点 / 4（单边谱），再取 dB，60dB 动态范围映射到 0..1。
            const double norm = average / (double) fft_size * 4.0;
            const float db = juce::Decibels::gainToDecibels ((float) norm, -60.0f);
            out_levels[(size_t) band] = juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f);
        }
        return true;
    }

    //==========================================================================
    // 画一路频谱面积（轨道/组通用）。levels 已归一化 0..1。
    //==========================================================================
    void DrawSpectrumArea (juce::Graphics& g, const juce::Rectangle<int>& plot,
                           const std::vector<float>& levels, const juce::Colour& colour)
    {
        const int n = (int) levels.size();
        if (n < 2)
            return;

        const float h = (float) plot.getHeight() - 2.0f;
        juce::Path path;
        path.startNewSubPath ((float) plot.getX(), (float) plot.getBottom());
        for (int i = 0; i < n; ++i)
        {
            const float x = august::SpectrumBandX (plot.getX(), plot.getWidth(), i, n);
            const float y = (float) plot.getBottom() - levels[(size_t) i] * h;
            path.lineTo (x, y);
        }
        path.lineTo ((float) plot.getRight(), (float) plot.getBottom());
        path.closeSubPath();

        // 填充半透明：多路叠在同一频段时颜色会混出来，"谁更高"一眼可辨。
        g.setColour (colour.withAlpha (0.30f));
        g.fillPath (path);
        g.setColour (colour.withAlpha (0.85f));
        g.strokePath (path, juce::PathStrokeType (1.2f));
    }

    //==========================================================================
    // （用户第 11 项）：画出各轨频谱（填充面积叠加）+ 右侧图例。
    //==========================================================================
    //==========================================================================
    // 频谱重写。
    // · 来源（轨道/组）先收集成表，再统一画曲线 + 表格图例（可滚动）；
    // · 图例 = 勾选框 + 色块 + 名字的**表格**（表头 + 行分隔线）；
    // · 两种模式：叠加（默认，半透明叠色）/ 堆叠（不重叠依次叠放，
    // 最上层边界 = 总频谱）；右键菜单切换；
        // · 颜色每帧从模型现读（轨道改色立即生效）。
    //==========================================================================
    struct SpectrumSource
    {
        int id = 0;                 // 轨道 / 组 id
        juce::Colour colour;
        juce::String name;
        bool has_data = false;
        std::vector<float> levels;  // 0..1
        bool enabled = true;
    };

    void DrawTrackSpectrum (juce::Graphics& g, juce::Rectangle<int> area)
    {
        auto plot = area.reduced (8, 4);
        plot.removeFromTop (18);                    // 标题占位
        auto legend = plot.removeFromRight (150);

        g.setColour (august::ui::Theme::Current().grid_line);
        g.drawHorizontalLine (plot.getBottom() - 1, (float) plot.getX(), (float) plot.getRight());

        if (_model == nullptr)
            return;

        static const juce::Identifier kId ("id");
        static const juce::Identifier kName ("name");
        static const juce::Identifier kColour ("colour");
        static const juce::Identifier kType ("type");

        std::vector<SpectrumSource> sources;

        // e（用户："波形不要再接受 master 的信号了，从来源那里去掉总图"）：
        // 来源表不再有 "总图 (Master)" 这一项，也不再从 master 输出波形取信号算频谱。
        // 下面只收集**真实轨道/组**的来源；叠加模式里的白色总图曲线、堆叠模式
        // 顶层的"总频谱"白线一并删除。上半的 master 输出波形仍保留（窗口主体）。

        // ---- 轨道 ----
        const auto tracks = _model->GetTracksTree();
        if (tracks.isValid())
        {
            for (const auto& track : tracks)
            {
                const int type = (int) track.getProperty (kType, juce::var (0));
                // 音频/乐器/组轨才做 master bus 路由过滤（容器轨直接跳过）。
                if (type == (int) august::TrackType::kAudio
                    || type == (int) august::TrackType::kInstrument
                    || type == (int) august::TrackType::kGroup)
                {
                    const int route_tid = (int) track.getProperty (kId, juce::var (0));
                    if (! _engine.DoesTrackReachMasterBus (route_tid))
                        continue;
                }
                if (type == (int) august::TrackType::kPattern
                    || type == (int) august::TrackType::kAutomation)
                    continue;

                const int tid = (int) track.getProperty (kId, juce::var (0));
                if (tid <= 0)
                    continue;

                SpectrumSource src;
                src.id = tid;
                src.name = track.getProperty (kName).toString();
                src.enabled = _disabled_sources.count (tid) == 0;
                // 颜色每帧现读：轨道改色立刻生效。
                src.colour = juce::Colour ((juce::uint32) (int) track.getProperty (
                    kColour, juce::var ((int) 0xff4a90d9)));
                if (src.colour.getPerceivedBrightness() < 0.35f)
                    src.colour = src.colour.withBrightness (0.62f);
                src.colour = src.colour.withSaturation (juce::jmax (0.45f, src.colour.getSaturation()));

                std::vector<float> levels;
                if (ComputeTrackBands (tid, levels))
                {
                    src.has_data = true;
                    src.levels = std::move (levels);
                }
                sources.push_back (std::move (src));
            }
        }

        // ---- 组总线（GroupAudioOut 与轨道同一条创建路径，tap 键 = 组 id）----
        // 修复：禁用的组不再直接跳过 —— 否则图例里消失、无法重新勾上。
        for (const int gid : _model->GetGroupIds())
        {
            if (gid <= 0 || ! _engine.DoesTrackReachMasterBus (gid))
                continue;

            SpectrumSource src;
            src.id = gid;
            src.name = _model->GetGroupName (gid) + juce::String (u8"（组）");
            src.enabled = _disabled_sources.count (gid) == 0;
            src.colour = juce::Colour ((juce::uint32) _model->GetGroupColour (gid));
            if (src.colour.getPerceivedBrightness() < 0.35f)
                src.colour = src.colour.withBrightness (0.62f);
            src.colour = src.colour.withSaturation (juce::jmax (0.45f, src.colour.getSaturation()));

            std::vector<float> levels;
            if (ComputeTrackBands (gid, levels))
            {
                src.has_data = true;
                src.levels = std::move (levels);
            }
            sources.push_back (std::move (src));
        }

        // 探针用：文件级静态假数据（真实数据来自音频设备，探针没有）。
        if (g_debug_spectrum_num_bands > 0 && ! g_debug_spectrum_bands.empty())
        {
            sources.clear();
            static const juce::Colour fake_cols[] = {   // theme-ok-begin: 调试假数据识别色
                juce::Colour (0xff3fbf4f), juce::Colour (0xff2f8fff),
                juce::Colour (0xffb0b028), juce::Colour (0xffd050d0) };   // theme-ok-end
            for (size_t k = 0; k < g_debug_spectrum_bands.size(); ++k)
            {
                SpectrumSource fs;
                fs.enabled = true;
                fs.has_data = true;
                fs.levels = g_debug_spectrum_bands[k];
                fs.colour = fake_cols[k % 4];
                fs.name = "Source " + juce::String ((int) k + 1);
                sources.push_back (std::move (fs));
            }
            _num_bands = g_debug_spectrum_num_bands;
            _stacked = true;
        }

        //======================================================================
        // 曲线：叠加模式 = 各自半透明叠色；堆叠模式 = 依次向上叠放（不重叠），
        // 最上层边界即总频谱。禁用/无数据的来源不参与曲线。
        //======================================================================
        if (_stacked)
        {
            std::vector<float> cumulative ((size_t) _num_bands, 0.0f);
            bool any_drawn = false;
            for (const auto& src : sources)
            {
                if (! src.enabled || ! src.has_data)
                    continue;
                std::vector<float> next ((size_t) _num_bands, 0.0f);
                for (int b = 0; b < _num_bands; ++b)
                    next[(size_t) b] = cumulative[(size_t) b] + src.levels[(size_t) b];
                DrawStackedLayer (g, plot, cumulative, next, src.colour);
                cumulative = std::move (next);
                any_drawn = true;
            }
            // g（用户："波形堆叠时最上端仍要有白线描出总频谱"）：
            // 恢复前的顶层白线 —— cumulative 此时就是"各层累加后的总频谱"，
            // 沿它描一条白色边界 = 所有来源叠起来能到达的总量轮廓。
            if (any_drawn)
            {
                juce::Path top;
                top.startNewSubPath ((float) plot.getX(), (float) plot.getBottom());
                for (int b2 = 0; b2 < _num_bands; ++b2)
                {
                    // （用户："有地方没有被正确填充"）：频段中心那种算法会让
                    // 最后一个频段停在内侧（右边留一条空白）。改成"首段贴左边、
                    // 末段贴右边"，曲线铺满整个绘图区。
                    const float x = august::SpectrumBandX (plot.getX(), plot.getWidth(), b2, _num_bands);
                    const float y = (float) plot.getBottom()
                                    - juce::jlimit (0.0f, 1.0f, cumulative[(size_t) b2])
                                          * ((float) plot.getHeight() - 2.0f);
                    top.lineTo (x, y);
                }
                g.setColour (august::ui::Theme::Current().text.withAlpha (0.9f));
                g.strokePath (top, juce::PathStrokeType (1.6f));
            }
        }
        else
        {
            for (const auto& src : sources)
            {
                if (! src.enabled || ! src.has_data)
                    continue;
                DrawSpectrumArea (g, plot, src.levels, src.colour);
            }
        }

        //======================================================================
        // 图例 = 表格：表头（"来源" + 模式提示）+ 每行 [勾选框][色块][名字]。
        //======================================================================
        _legend_hits.clear();
        const int row_h = 16;
        const int header_h = 16;
        g.setFont (juce::Font (august::ui::UiFontOptions (11.0f)));

        auto header = legend.removeFromTop (header_h);
        g.setColour (august::ui::Theme::Current().control_bg);
        g.fillRect (header);
        // 图例表头字比次要说明再亮一点（深/浅主题都读得清）。
        g.setColour (august::ui::Theme::Current().text.withAlpha (0.88f));
        g.drawText (juce::String (u8"来源") + juce::String (_stacked ? u8"（堆叠）" : u8"（叠加）"),
                    header.reduced (4, 0), juce::Justification::centredLeft);
        g.setColour (august::ui::Theme::Current().grid_line);
        g.drawHorizontalLine (header.getBottom(), (float) header.getX(), (float) header.getRight());

        // e（用户："波形来源列表要能滚动，不然一部分会看不到"）：
        // 旧实现超出表格高度就 break —— 多出来的来源既不画也点不到。现在整体
        // 上移 `_legend_scroll` 像素、裁剪到图例区；滚轮改偏移。命中框用平移
        // 后的真实 y，勾选照样准确。滚动条只是视觉指示，滚轮/拖动条都能滚。
        _last_source_count = (int) sources.size();
        _legend_area = legend;
        const int total_h = (int) sources.size() * row_h;
        _legend_content_h = total_h;
        _legend_scroll = juce::jlimit (0, juce::jmax (0, total_h - legend.getHeight()),
                                       _legend_scroll);

        {
            juce::Graphics::ScopedSaveState clip (g);
            g.reduceClipRegion (legend);
            int ly = legend.getY() - _legend_scroll;
            for (int i = 0; i < (int) sources.size(); ++i, ly += row_h)
            {
                if (ly + row_h <= legend.getY() || ly >= legend.getBottom())
                    continue;
                const auto& src = sources[(size_t) i];
                auto row = juce::Rectangle<int> (legend.getX(), ly, legend.getWidth(), row_h);

                g.setColour (august::ui::Theme::Current().row_alt);
                g.fillRect (row);

                const auto box = juce::Rectangle<int> (legend.getX() + 3, ly + 2, 12, 12);
                g.setColour (august::ui::Theme::Current().control_bg);
                g.fillRect (box);
                g.setColour (august::ui::Theme::Current().grid_line);
                g.drawRect (box);
                if (src.enabled)
                {
                    g.setColour (src.colour);
                    g.fillRect (box.reduced (2));
                }
                _legend_hits.emplace_back (box, src.id);

                g.setColour (src.has_data ? src.colour : src.colour.withAlpha (0.35f));
                g.fillRoundedRectangle ((float) (legend.getX() + 19), (float) (ly + 4), 9.0f, 9.0f, 2.0f);
                g.setColour (src.enabled ? august::ui::Theme::Current().text
                                         : august::ui::Theme::Current().dim_text);
                juce::String label = src.name;
                if (! src.has_data)
                    label += juce::String (u8"（无信号）");
                g.drawText (label, legend.getX() + 31, ly, legend.getWidth() - 33, row_h,
                            juce::Justification::centredLeft, true);

                g.setColour (august::ui::Theme::Current().grid_line);
                g.drawHorizontalLine (row.getBottom(), (float) row.getX(), (float) row.getRight());
            }
        }

        if (total_h > legend.getHeight())
        {
            const int track_x = legend.getRight() - 5;
            g.setColour (august::ui::Theme::Current().canvas_bg);
            g.fillRect (track_x, legend.getY(), 5, legend.getHeight());
            const float vis = (float) legend.getHeight() / (float) total_h;
            const int thumb_h = juce::jmax (14, (int) (vis * legend.getHeight()));
            const int max_scroll = total_h - legend.getHeight();
            const int thumb_y = legend.getY()
                + (int) ((float) _legend_scroll / (float) juce::jmax (1, max_scroll)
                         * (float) (legend.getHeight() - thumb_h));
            g.setColour (august::ui::Theme::Shade (august::ui::Theme::Current().grid_line, 0.4f));
            g.fillRect (track_x, thumb_y, 5, thumb_h);
        }
    }

    //==========================================================================
    // 堆叠模式的一层 —— 在 prev..next 两条曲线之间填充。
    //==========================================================================
    void DrawStackedLayer (juce::Graphics& g, const juce::Rectangle<int>& plot,
                           const std::vector<float>& prev, const std::vector<float>& next,
                           const juce::Colour& colour)
    {
        const int n = (int) juce::jmin (prev.size(), next.size());
        if (n < 2)
            return;
        const float h = (float) plot.getHeight() - 2.0f;
        juce::Path path;
        for (int i = 0; i < n; ++i)
        {
            const float x = august::SpectrumBandX (plot.getX(), plot.getWidth(), i, n);
            const float y = (float) plot.getBottom()
                            - juce::jlimit (0.0f, 1.0f, prev[(size_t) i]) * h;
            if (i == 0)
                path.startNewSubPath (x, y);
            else
                path.lineTo (x, y);
        }
        for (int i = n - 1; i >= 0; --i)
        {
            const float x = august::SpectrumBandX (plot.getX(), plot.getWidth(), i, n);
            const float y = (float) plot.getBottom()
                            - juce::jlimit (0.0f, 1.0f, next[(size_t) i]) * h;
            path.lineTo (x, y);
        }
        path.closeSubPath();
        g.setColour (colour.withAlpha (0.55f));
        g.fillPath (path);
        g.setColour (colour.withAlpha (0.9f));
        g.strokePath (path, juce::PathStrokeType (1.0f));
    }


    void ComputeSpectrum (int num_samples)
    {
        if (num_samples <= 0)
            return;

        const double sample_rate = _engine.GetWaveformSampleRate() > 0.0
                                       ? _engine.GetWaveformSampleRate() : 44100.0;

        // 取左声道（或左右平均）填充 FFT 缓冲并加 Hann 窗。
        const int fft_size = 1 << kFFTOrder;
        const int num_to_copy = juce::jmin (num_samples, fft_size);
        std::copy (_left.begin(), _left.begin() + num_to_copy, _spectrum_data.begin());
        for (int i = num_to_copy; i < fft_size; ++i)
            _spectrum_data[i] = 0.0f;
        for (int i = 0; i < num_to_copy; ++i)
        {
            const float window = 0.5f * (1.0f - std::cos (2.0f * juce::MathConstants<float>::pi
                                                          * (float) i / (float) (num_to_copy - 1)));
            _spectrum_data[i] *= window;
        }

        // 输出为 fft_size 个交错复数（re/im 成对），缓冲必须为 2 * fft_size。
        _fft.performRealOnlyForwardTransform (_spectrum_data.data(), false);

        // 对数频段：40Hz ~ 20kHz（或奈奎斯特）。
        const double nyquist = sample_rate / 2.0;
        const double f_min = juce::jmin (40.0, nyquist / 2.0);
        const double f_max = juce::jmin (20000.0, nyquist);
        const double log_min = std::log (f_min);
        const double log_max = std::log (f_max);
        const int num_bands = (int) _band_levels.size();
        const double bins_per_hz = (double) fft_size / sample_rate;

        for (int band = 0; band < num_bands; ++band)
        {
            const double f0 = std::exp (log_min + (log_max - log_min) * (double) band / (double) num_bands);
            const double f1 = std::exp (log_min + (log_max - log_min) * (double) (band + 1) / (double) num_bands);
            const int bin0 = juce::jmax (1, (int) (f0 * bins_per_hz));
            const int bin1 = juce::jmin (fft_size / 2, (int) (f1 * bins_per_hz) + 1);

            double sum = 0.0;
            int count = 0;
            for (int bin = bin0; bin < bin1 && bin < fft_size / 2; ++bin)
            {
                // 交错复数输出：实部 data[2*bin]，虚部 data[2*bin+1]。
                const float re = _spectrum_data[2 * bin];
                const float im = _spectrum_data[2 * bin + 1];
                sum += std::sqrt ((double) re * re + (double) im * im);
                ++count;
            }
            const double average = count > 0 ? sum / count : 0.0;
            // 幅度先按经验阈值归一，再转 dB，最后把 -60..0 dB 映射成 0..1 高度。
            // 这就是"高度用对数"—— 小信号不再被线性压成贴地的一条线，低频/高次谐波
            // 的相对强弱也能看清。
            const double norm = average / (fft_size * 0.35);
            const float db = juce::Decibels::gainToDecibels ((float) norm, -60.0f);
            _band_levels[(size_t) band] = juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f);
        }
    }

    // 右键菜单切换频谱频段数（更细分频段的分割），并持久化。
    // 左键点图例勾选框 = 显示/隐藏对应来源。
    // 左键点分界线 = 上下拖；右键菜单加"叠加/堆叠"切换。
    // e：滚轮在图例区 = 滚来源列表；点在滚动条轨道上 = 跳到对应比例。
    // 鼠标靠近分界线时换成上下拖动光标，先告诉用户"这里能拖"。
    void mouseMove (const juce::MouseEvent& event) override
    {
        const auto areas = ComputeWaveformAreas (getWidth(), getHeight());
        const bool near_divider = std::abs (event.position.y - (float) areas[0].getBottom()) <= 6.0f
                                  || std::abs (event.position.y - (float) areas[1].getBottom()) <= 6.0f;
        setMouseCursor (near_divider ? juce::MouseCursor::UpDownResizeCursor
                                     : juce::MouseCursor::NormalCursor);
    }

    void mouseWheelMove (const juce::MouseEvent& event,
                         const juce::MouseWheelDetails& wheel) override
    {
        if (! _legend_area.contains (event.getPosition().toInt()))
            return;
        const int step = (int) (wheel.deltaY * -3.0f * 16.0f);   // 每次约 3 行
        _legend_scroll = juce::jmax (0, _legend_scroll + step);
        repaint();
    }

    void mouseDown (const juce::MouseEvent& event) override
    {
        if (event.mods.isLeftButtonDown())
        {
            // e：点滚动条轨道 = 直接跳到该比例（图例勾选框优先）。
            if (_legend_area.contains (event.getPosition().toInt())
                && event.position.x >= (float) (_legend_area.getRight() - 5))
            {
                _dragging_legend_thumb = true;
                _legend_scroll = juce::jmax (0, (int) ((event.position.y
                    - (float) _legend_area.getY()) / (float) juce::jmax (1, _legend_area.getHeight())
                    * (float) _legend_content_h));
                repaint();
                return;
            }
            // 分界线抓手（±6px，两条都认；先命中的那条优先，不看顺序）。
            // 位置按当前尺寸现算，不用上次 paint 留下的缓存（未 paint /
            // 刚缩放时缓存是旧位置，会出现"看着能抓、点不到"或抓错线）。
            const auto areas = ComputeWaveformAreas (getWidth(), getHeight());
            const int wave_y = areas[0].getBottom();
            const int loud_y = areas[1].getBottom();
            const float hit_wave = std::abs (event.position.y - (float) wave_y);
            const float hit_loud = std::abs (event.position.y - (float) loud_y);
            if (juce::jmin (hit_wave, hit_loud) <= 6.0f)
            {
                _divider_drag_index = (hit_wave <= hit_loud) ? 0 : 1;
                _dragging_divider = true;
                return;
            }
            for (const auto& hit : _legend_hits)
            {
                if (! hit.first.contains (event.getPosition().toInt()))
                    continue;
                if (_disabled_sources.count (hit.second) != 0)
                    _disabled_sources.erase (hit.second);
                else
                    _disabled_sources.insert (hit.second);
                repaint();
                return;
            }
            return;   // 左键点其它区域不做事（保留给未来的交互）
        }

        if (! event.mods.isPopupMenu())
            return;

        static const int kChoices[] = { 4, 8, 16, 24, 32, 48, 64, 96, 128, 160, 224, 320 };
        juce::PopupMenu menu;
        menu.addSectionHeader (juce::String (u8"显示模式"));
        menu.addItem (900, juce::String (u8"叠加"), true, ! _stacked);
        menu.addItem (901, juce::String (u8"堆叠"), true, _stacked);
        menu.addSeparator();
        menu.addSectionHeader (juce::String (u8"频段数"));
        for (int i = 0; i < (int) juce::numElementsInArray (kChoices); ++i)
            menu.addItem (i + 1, juce::String (kChoices[i]) + juce::String (u8" 频段"),
                          true, kChoices[i] == _num_bands);

        juce::Component::SafePointer<WaveformDisplayComponent> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                            [safe] (int result)
                            {
                                if (result <= 0 || safe.getComponent() == nullptr)
                                    return;
                                if (result == 900) { safe->_stacked = false; safe->repaint(); return; }
                                if (result == 901) { safe->_stacked = true;  safe->repaint(); return; }
                                static const int kChoices2[] = { 4, 8, 16, 24, 32, 48, 64, 96, 128, 160, 224, 320 };
                                safe->SetBandCount (kChoices2[result - 1]);
                            });
    }

    void SetBandCount (int bands)
    {
        _num_bands = juce::jlimit (4, 320, bands);
        _band_levels.assign ((size_t) _num_bands, 0.0f);
        august::SetSpectrumBandCountSetting (_num_bands);
        repaint();
    }

    // 分界线上下拖。
    void mouseDrag (const juce::MouseEvent& event) override
    {
        // e：拖图例滚动条拇指。
        if (_dragging_legend_thumb)
        {
            const float frac = (event.position.y - (float) _legend_area.getY())
                               / (float) juce::jmax (1, _legend_area.getHeight());
            _legend_scroll = juce::jmax (0, (int) (frac * (float) _legend_content_h));
            repaint();
            return;
        }
        if (! _dragging_divider)
            return;
        //==========================================================================
        // 拖一条分界线，另外两栏按当前比例等比分配剩余空间。
        // 索引 0（波形/电平）：前三栏里"波形"变，电平+频谱按 现值比例缩放；
        // 索引 1（电平/频谱）：波形不动，"电平+频谱"的总额变，二者按比例缩放。
        // 比例存成三个 float（和为 1），resize 后折算出像素 —— 窗口缩放不会跑偏。
        //==========================================================================
        // （用户："波形界面的分界线拖拽有问题"）：
        // 直接按"鼠标想让分界线停在哪"算三栏像素，用与 ComputeWaveformAreas
        // 完全相同的最小高度约束夹住，再写回比例 —— 分界线始终跟着鼠标，
        // 拖到边缘只会在合法范围内顶住，不再错位/回弹/两栏乱跳。
        const int w = getWidth();
        const int h = getHeight();
        if (h <= 0)
            return;
        const auto cur = ComputeWaveformAreas (w, h);
        int min_wave = 0, min_loud = 0, min_spec = 0;
        ComputePaneMins (h, min_wave, min_loud, min_spec);
        int wave_h = cur[0].getHeight();
        int loud_h = cur[1].getHeight();
        int spec_h = cur[2].getHeight();
        const int y = juce::jlimit (0, h, (int) std::lround (event.position.y));
        if (_divider_drag_index == 0)
        {
            const int lo = min_wave;
            const int hi = juce::jmax (lo, h - min_loud - min_spec);
            wave_h = juce::jlimit (lo, hi, y);
            const int rest = h - wave_h;
            const float weight = (float) loud_h / (float) juce::jmax (1, loud_h + spec_h);
            loud_h = juce::jlimit (min_loud, juce::jmax (min_loud, rest - min_spec),
                                   (int) std::lround ((float) rest * weight));
            spec_h = rest - loud_h;
        }
        else
        {
            const int lo = wave_h + min_loud;
            const int hi = juce::jmax (lo, h - min_spec);
            const int bottom = juce::jlimit (lo, hi, y);
            loud_h = bottom - wave_h;
            spec_h = h - bottom;
        }
        ApplyPaneHeights (wave_h, loud_h, juce::jmax (0, spec_h));
        repaint();
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        _dragging_divider = false;
        _divider_drag_index = -1;
        _dragging_legend_thumb = false;
        setMouseCursor (juce::MouseCursor::NormalCursor);
        repaint();
    }

    void mouseExit (const juce::MouseEvent&) override
    {
        if (! _dragging_divider)
            setMouseCursor (juce::MouseCursor::NormalCursor);
    }

public:
    // 置顶开关（由 WaveformWindow 接线到 setAlwaysOnTop）。
    std::function<void (bool)> OnPinChanged;
    // e 探针用：来源列表滚动/内容/命中框状态。
    int  DebugLegendScroll() const noexcept { return _legend_scroll; }
    int  DebugLegendContentHeight() const noexcept { return _legend_content_h; }
    int  DebugLegendViewportHeight() const noexcept { return _legend_area.getHeight(); }
    int  DebugLegendHitCount() const noexcept { return (int) _legend_hits.size(); }
    int  DebugLegendSourceCount() const noexcept { return _last_source_count; }
    // 探针：当前三栏分界线的像素位置（与绘制/命中共用同一份几何）。
    int DebugDividerY (int which) const
    {
        const auto a = ComputeWaveformAreas (juce::jmax (1, getWidth()), juce::jmax (1, getHeight()));
        return which == 0 ? a[0].getBottom() : a[1].getBottom();
    }
    // delta_y 正数 = 向下滚（与真实滚轮相反，这里按直觉给探针用）。
    void DebugScrollLegend (float delta_y)
    {
        _legend_scroll = juce::jmax (0, _legend_scroll + (int) (delta_y * 3.0f * 16.0f));
        repaint();
    }
private:

    august::AudioEngine& _engine;
    // （频谱按轨着色）：需要轨道名/颜色才能画图例。
    august::ProjectModel* _model = nullptr;
    std::vector<float> _left;
    std::vector<float> _right;
    // （用户 #16）：电平历史。30Hz 采样，环形缓冲存约 20 秒的 dBFS。
    // 与波形/频谱并列的第三栏；只读引擎波形，不改引擎状态。
    std::vector<float> _loudness_history;
    int _loudness_head = 0;
    static constexpr int kLoudnessHistorySize = 600;
    float DebugLoudnessAt (int i) const noexcept
    {
        if (i < 0 || i >= kLoudnessHistorySize || _loudness_history.empty())
            return -100.0f;
        return _loudness_history[(size_t) i];
    }
    std::vector<float> _spectrum_data;
    std::vector<float> _band_levels;
    static constexpr int kFFTOrder = 13;   // 8192 点 FFT
    juce::dsp::FFT _fft { kFFTOrder };
    // 每轨频谱的临时缓冲（与 master 的分开，避免 paint 里互相踩）。
    std::vector<float> _track_samples;
    std::vector<float> _track_fft_data;
    // 插件崩溃提示只显示一次。
    bool _crash_warning_shown = false;
    // 频谱频段数（右键可改；高度固定用对数刻度）。
    int _num_bands = 32;
    // 堆叠 / 分界拖动 / 置顶； e：来源列表滚动。
    bool _stacked = true;   //  g（用户）：波形窗口默认堆叠模式
    bool _dragging_divider = false;
    int _divider_drag_index = -1;     // 0 = 波形/电平，1 = 电平/频谱
    // 三栏占比（和为 1）：波形 / 电平历史 / 频谱。默认 55% / 15% / 30%。
    float _ratio_wave = 0.55f;
    float _ratio_loud = 0.15f;
    float _ratio_spec = 0.30f;
    int _divider_wave_y = 0;
    int _divider_loud_y = 0;

    // 三栏最小高度（和恒 <= h —— 矮窗口也按顺序让步，绝不出现负高度）。
    static void ComputePaneMins (int h, int& min_wave, int& min_loud, int& min_spec) noexcept
    {
        min_wave = juce::jmin (120, juce::jmax (1, h / 3));
        min_loud = juce::jmin (40, juce::jmax (1, h / 4));
        min_spec = juce::jmin (60, juce::jmax (1, h / 4));
        if (min_wave + min_loud + min_spec > h)
        {
            min_wave = juce::jmax (1, h - min_loud - min_spec);
            if (min_wave + min_loud + min_spec > h)
            {
                min_loud = juce::jmax (1, h - min_wave - min_spec);
                if (min_wave + min_loud + min_spec > h)
                {
                    min_wave = juce::jmax (1, h / 4);
                    min_loud = juce::jmax (1, h / 4);
                    min_spec = juce::jmax (1, h - min_wave - min_loud);
                }
            }
        }
    }

    // 三栏矩形（paint 与命中测试共用同一份几何，避免"画在这里、抓在那里"）。
    std::array<juce::Rectangle<int>, 3> ComputeWaveformAreas (int w, int h) const
    {
        std::array<juce::Rectangle<int>, 3> out {};
        const int safe_h = juce::jmax (3, h);
        const float sum = juce::jmax (1.0e-4f, _ratio_wave + _ratio_loud + _ratio_spec);
        int min_wave = 0, min_loud = 0, min_spec = 0;
        ComputePaneMins (safe_h, min_wave, min_loud, min_spec);

        // （用户："波形界面的分界线拖拽有问题"）：
        // 旧实现按比例四舍五入后各栏各自夹最小值 —— 夹完三栏总和不再等于 h，
        // 分界线的真实位置和鼠标差一截（拖向边缘时还会回弹）。现在统一在这里
        // 算：先按比例，再守最小值，缺少的高度从"有余量"的栏扣，保证和 = h。
        int wave_h = juce::jlimit (min_wave,
                                   juce::jmax (min_wave, safe_h - min_loud - min_spec),
                                   (int) std::lround ((float) safe_h * (_ratio_wave / sum)));
        int loud_h = juce::jlimit (min_loud,
                                   juce::jmax (min_loud, safe_h - wave_h - min_spec),
                                   (int) std::lround ((float) safe_h * (_ratio_loud / sum)));
        int spec_h = safe_h - wave_h - loud_h;
        if (spec_h < min_spec)
        {
            int need = min_spec - spec_h;
            const int take_l = juce::jmin (need, loud_h - min_loud);
            loud_h -= take_l;
            need -= take_l;
            const int take_w = juce::jmin (need, wave_h - min_wave);
            wave_h -= take_w;
            spec_h = safe_h - wave_h - loud_h;
        }
        out[0] = { 0, 0, w, wave_h };
        out[1] = { 0, wave_h, w, loud_h };
        out[2] = { 0, wave_h + loud_h, w, juce::jmax (0, spec_h) };
        return out;
    }

    void ApplyPaneHeights (int wave_h, int loud_h, int spec_h) noexcept
    {
        const float total = (float) juce::jmax (1, wave_h + loud_h + spec_h);
        _ratio_wave = juce::jmax (0.001f, (float) wave_h / total);
        _ratio_loud = juce::jmax (0.001f, (float) loud_h / total);
        _ratio_spec = juce::jmax (0.001f, (float) spec_h / total);
        const float sum = _ratio_wave + _ratio_loud + _ratio_spec;
        _ratio_wave /= sum;
        _ratio_loud /= sum;
        _ratio_spec /= sum;
    }
    juce::ToggleButton _pin_button { juce::String (u8"置顶") };
    // 来源勾选（用户可关掉任意来源的曲线；track id 为键）。
    std::set<int> _disabled_sources;
    std::vector<std::pair<juce::Rectangle<int>, int>> _legend_hits;
    // e：来源列表滚动（图例区 / 内容总高 / 当前偏移 / 拇指拖动）。
    juce::Rectangle<int> _legend_area;
    int _legend_content_h = 0;
    int _legend_scroll = 0;
    int _last_source_count = 0;
    bool _dragging_legend_thumb = false;
    // 「书」→ 说明书 §13（波形 / 频谱监视窗口）。
    august::ui::ManualButton _manual_button { juce::String (u8"13. 波形"), true };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (WaveformDisplayComponent)
};

//==============================================================================
// 主输出波形窗口。
class WaveformWindow final : public juce::DocumentWindow
{
public:
    WaveformWindow (august::AudioEngine& engine, august::ProjectModel& model,
                    std::function<void()> on_closed)
        : juce::DocumentWindow (juce::String (u8"波形 · August"), august::ui::Theme::GetWindowBackground(),
                                juce::DocumentWindow::allButtons),
          _on_closed (std::move (on_closed))
    {
        setUsingNativeTitleBar (false);   // 统一深色自绘标题栏
        setResizable (true, true);
        auto* display = new WaveformDisplayComponent (engine, model);
        display->OnPinChanged = [this] (bool on) { setAlwaysOnTop (on); };
        setContentOwned (display, true);
        setSize (720, 420);
        august::ui::ShowWindowFaded (*this);
    }

    void closeButtonPressed() override
    {
        // 同 PluginEditorWindow：延迟销毁，避免在自身回调中删除自身。
        juce::MessageManager::callAsync ([on_closed = _on_closed] { on_closed(); });
    }

private:
    std::function<void()> _on_closed;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (WaveformWindow)
};

} // namespace

MainComponent::MainComponent()
    : _audio_engine (_model),
      _transport_bar (_model),
      _track_list (_model),
      _timeline (_model, _audio_engine)
{
    august::AppLog::CheckHeap ("10: MainComponent 构造开始（成员已构造完）");

    //==========================================================================
    // 配色主题。启动时读回预设；换预设时刷新 LookAndFeel 的颜色表
    // 并让所有顶层窗口重绘（时间线/钢琴窗在 paint 里直接读主题，重绘即换色）。
    //==========================================================================
    august::ui::Theme::LoadFromSettings();
    // 这个监听是**全局**注册的，主界面析构后仍会被调用 ——
    // 以前直接捕获 this，关窗后换主题（或程序退出时定时器触发）就是野指针。
    august::ui::Theme::AddChangeListener ([safe = juce::Component::SafePointer<MainComponent> (this)]
    {
        auto* self = safe.getComponent();
        if (self == nullptr)
            return;
        if (auto* laf = dynamic_cast<august::ui::AugustLookAndFeel*> (&self->getLookAndFeel()))
            laf->ApplyTheme();
        august::ui::AugustLookAndFeel::BroadcastRepaint();
        // 顶栏的分组头/按钮颜色是按种类显式设的（不走 LookAndFeel），
        // 换主题必须让它重算一遍，否则还是上一套颜色（硬约束 6）。
        self->_transport_bar.RefreshThemeColours();
        self->repaint();
    });
    juce::ignoreUnused (this);

    // 各窗口右上角的「书」按钮都通过这个回调打开说明书对应章节。
    // 用进程级回调而不是给每个窗口加 OnOpenManual —— 说明书是全局唯一的，
    // 8 个窗口各注入一遍容易漏（硬约束 6：只存新值不补刷已有实例）。
    august::ui::SetManualOpenHandler ([this] (const juce::String& section)
    {
        OpenManual (section);
    });
    // （用户："空格键有时不能暂停，特别是在不同标签页切换后"）：
    // 各标签页按空格时若主走带/试听正在响，先统一停掉。
    august::ui::SetSpacePlaybackStopHandler ([this] () -> bool
    {
        const bool playing = _audio_engine.IsPlaying();
        const bool auditioning = _audio_engine.IsAuditioning();
        if (! playing && ! auditioning)
            return false;
        if (auditioning)
            _audio_engine.StopAudition();
        if (playing)
            _audio_engine.SetPlaying (false);
        return true;
    });
    setSize (1000, 600);

    addAndMakeVisible (_transport_bar);

    // 轨道栏 + 分界条 + 时间线装进主编辑区容器，作为中央区域的常驻标签页。
    _main_editor_host.addAndMakeVisible (_track_list);
    _main_editor_host.addAndMakeVisible (_timeline);
    _main_editor_host.addAndMakeVisible (_header_divider);
    _main_editor_host.onResized = [this] { LayoutMainEditor(); };

    _tabbed_shell = std::make_unique<august::ui::TabbedShell>();
    addAndMakeVisible (*_tabbed_shell);
    _saved_tab_layout = august::GetAppSettings().getValue ("ui_tabbed_layout");
    _tabbed_shell->restoreLayoutState (_saved_tab_layout);
    _tabbed_shell->setMainContent (&_main_editor_host, juce::String (u8"主编辑区"));

    // 提示标签初始隐藏，addChildComponent 保证它盖在其它控件之上。
    addChildComponent (_toast_label);
    _header_divider.OnResize = [this] (int new_width)
    {
        const int max_w = juce::jmin (kTrackListWidthMax, juce::jmax (kTrackListWidthMin, _main_editor_host.getWidth() - 260));
        const int clamped = juce::jlimit (kTrackListWidthMin, max_w, new_width);
        if (clamped == _track_list_width)
            return;
        _track_list_width = clamped;
        LayoutMainEditor();
    };

    // 预热引擎日志（音频线程在插件崩溃时才写日志，懒初始化必须在 UI 线程完成，
    // 避免音频线程首次调用发生堆分配/文件打开的竞态）。
    august::AppLog::CheckHeap ("11: addAndMakeVisible 三个主组件之后");
    august::MixLog::WarmUp();

    august::AppLog::CheckHeap ("12: MixLog::WarmUp 之后");
    _audio_engine.InitializeDevice();

    // 套用持久化的音频 / MIDI 设置（%APPDATA%/August/August.settings）。
    // 放在设备就绪之后 —— MIDI 设备只能由消息线程打开（此处正是消息线程）。
    {
        const auto wanted_devices = august::GetMidiInputDeviceIdentifiers();
        if (! wanted_devices.isEmpty())
            _audio_engine.SetMidiInputDevices (wanted_devices);   // 自动恢复上次用的键盘
        _audio_engine.SetMidiVelocityCurve ((int) august::GetMidiVelocityCurveSetting());
        _audio_engine.SetMidiVelocityFixed (august::GetMidiVelocityFixedSetting());
        _audio_engine.SetMidiCcMappings (august::GetMidiCcMappings());
        _audio_engine.SetMetronomeGain ((float) august::GetMetronomeGainSetting());
        _audio_engine.SetMetronomeEnabled (august::GetMetronomeDefaultEnabled());
        _audio_engine.SetMasterGain ((float) august::GetMasterGainSetting());
        _transport_bar.SetMidiInputToggleState (_audio_engine.IsMidiInputEnabled());
        _transport_bar.SetMetronomeToggleState (_audio_engine.IsMetronomeEnabled());
    }

    // 左侧轨道栏与右侧时间线垂直滚动同步，保证轨道头与 lane 始终对齐。
    august::AppLog::CheckHeap ("13: InitializeDevice 之后（设备已开）");
    _track_list.GetViewport().OnVerticalScroll = [this] (double new_range_start)
    {
        _timeline.GetViewport().SyncFrom (new_range_start);
    };
    _timeline.GetViewport().OnVerticalScroll = [this] (double new_range_start)
    {
        _track_list.GetViewport().SyncFrom (new_range_start);
    };

    // 钢琴窗入口：轨道栏右键 / 时间线双击 MIDI 片段。
    august::AppLog::CheckHeap ("14: 滚动同步回调之后");
    _track_list.OnOpenPianoRoll = [this] (int track_id) { OpenPianoRoll (track_id); };
    // MIDI 输入的投递目标跟随"当前选中的轨道"。
    _track_list.OnTrackSelected = [this] (int track_id)
    {
        _audio_engine.SetMidiInputTargetTrack (track_id);
        // 目标轨变了，"它是否 armed"的镜像也要跟着刷。
        _audio_engine.RefreshRecordTargetArmed();
    };
    // （MIDI 录制）：轨道上的「●」被切换 -> 刷新引擎侧镜像。
    _track_list.OnTrackArmedChanged = [this] (int track_id)
    {
        _audio_engine.RefreshRecordTargetArmed();
        ignoreUnused (track_id);
    };
    august::AppLog::CheckHeap ("15: 轨道栏回调之后");
    _timeline.OnOpenPianoRoll = [this] (int track_id, int clip_id)
    {
        OpenPianoRollForClip (track_id, clip_id);
    };

    // Pattern 编辑器入口（时间线双击 Pattern 片段）。
    _timeline.OnOpenPatternEditor = [this] (int track_id, int clip_id)
    {
        OpenPatternEditor (track_id, clip_id);
    };

    // 自动化编辑器入口（时间线双击自动化片段， P2-6）。
    _timeline.OnOpenAutomationEditor = [this] (int track_id, int clip_id)
    {
        OpenAutomationEditor (track_id, clip_id);
    };

    // （用户要求）：双击音频片段 → 打开音频片段编辑器。
    _timeline.OnOpenAudioClipEditor = [this] (int track_id, int clip_id)
    {
        ignoreUnused (track_id);
        OpenAudioClipEditor (clip_id);
    };

    // 自动化目标拖拽落下（ P2-6）：Ctrl+从 BPM/拍号拖到自动化片段。
    august::AppLog::CheckHeap ("16: 时间线回调之后");
    _transport_bar.OnAutomationTargetDropped = [this] (juce::Point<int> screen_pos,
                                                       const juce::String& target)
    {
        HandleAutomationTargetDrop (screen_pos, target);
    };
    // 录音按钮拖放已移除（目标 = 选中轨）；MIDI 找回绑定保留。
    _transport_bar.OnCaptureMidi = [this] { HandleCaptureMidi(); };

    // 插件编辑器入口（节点图编辑器双击插件节点 / 卸载节点前关闭窗口）。
    august::AppLog::CheckHeap ("17: 自动化拖放回调之后");
    _audio_engine.OnPluginNodeRemoved = [this] (int track_id)
    {
        ClosePluginEditorForTrack (track_id);
    };

    // （Bug：改 VST3 插件参数未进入"最近控件"列表）：
    // 插件任意参数被修改（含插件原生界面旋钮）→ 记录到最近控件，
    // 自动化片段右键菜单即可快捷绑定。参数可能在音频线程变化，
    // 用 callAsync 跳回 UI 线程后再解析目标描述（只读模型/引擎）。
    _audio_engine.GetMixEngine().SetOnPluginParamChanged (
        [this] (august::MixNodeID node_id, int param_index)
        {
            juce::MessageManager::callAsync ([this, node_id, param_index]
            {
                if (node_id == august::kInvalidNodeID)
                    return;
                const int track_id = _audio_engine.GetTrackOfNode (node_id);
                if (track_id <= 0)
                    return;
                const juce::String target = "plugin:" + juce::String (track_id) + ":"
                                            + juce::String ((juce::int64) node_id) + ":"
                                            + juce::String (param_index);
                const auto desc = august::DescribeAutomationTarget (_model, _audio_engine, target);
                if (desc.valid)
                    august::RecentAutomationTargets::Record (desc.display_name, target);
            });
        });

    // 节点图编辑器入口（每轨"路由"按钮）；删除轨道时自动关闭对应窗口。
    august::AppLog::CheckHeap ("18: 插件参数回调之后");
    _track_list.OnOpenNodeGraph = [this] (int track_id) { OpenNodeGraph (track_id); };
    // （交付管线）：冻结 / 解冻 + 轨道行 ❄ 状态。
    _track_list.OnFreezeTrack = [this] (int track_id) { FreezeTrackFromUi (track_id); };
    _track_list.OnUnfreezeTrack = [this] (int track_id) { UnfreezeTrackFromUi (track_id); };
    _track_list.IsTrackFrozenProvider = [this] (int track_id)
    {
        return _audio_engine.IsTrackFrozen (track_id);
    };
    _track_list.IsTrackFrozenStaleProvider = [this] (int track_id)
    {
        return _audio_engine.IsFrozenTrackStale (track_id);
    };
    _track_list.OnTrackDeleted = [this] (int track_id)
    {
        CloseNodeGraphForTrack (track_id);
        ClosePluginEditorForTrack (track_id);
        ClosePatternEditorForTrack (track_id);
        CloseEnvEditorForTrack (track_id);
        if (_automation_editor_track_id == track_id)
            CloseAutomationEditorForClip (track_id, _automation_editor_clip_id);
    };

    // 组管理器入口（移到顶栏导入导出区域）。
    august::AppLog::CheckHeap ("19: 节点图/删轨道回调之后");
    _transport_bar.OnOpenGroupManager = [this] { OpenGroupManager(); };
    // 操作清单（顶栏「清单」按钮）。
    _transport_bar.OnOpenHistory = [this] { OpenOperationLog(); };
    // 快捷键设置 / 渲染到新轨。
    _transport_bar.OnOpenShortcuts = [this] { OpenShortcutSettings(); };
    _transport_bar.OnBounceClip = [this] { BounceSelectedClipToTrack(); };
    _transport_bar.OnRenderLoopToTrack = [this] { RenderLoopToNewTrack(); };
    _transport_bar.OnOpenMcpAccess = [this] { OpenMcpAccess(); };
    // 大混音界面入口（编辑组）。
    _transport_bar.OnOpenMixerOverview = [this] { OpenMixerOverview(); };
    _transport_bar.OnOpenMacros = [this] { OpenMacros(); };
    // 顶栏读数点击输入 -> 播放头跳到该位置（同时把时间线滚到那里）。
    _transport_bar.OnSeekToBeat = [this] (double beats)
    {
        const double target = juce::jmax (0.0, beats);
        _audio_engine.SetPlayheadBeats (target);
        _timeline.ScrollToBeat (target);
        august::AppLog::Log ("seek: to beat " + juce::String (target, 3));
    };
    // （用户要求）：文件管理器窗口（拖音频到音轨 / 拖 .vst3 到节点图）。
    august::AppLog::CheckHeap ("20: 组管理器回调之后");
    _transport_bar.OnOpenFileBrowser = [this] { OpenFileBrowser(); };
    // （用户要求）：设置窗口（常规 / MIDI 设备）。
    _transport_bar.OnOpenSettings = [this] { OpenSettings(); };
    // 说明书（顶栏常驻按钮 + Ctrl+H / F1）。
    _transport_bar.OnOpenManual = [this] { OpenManual(); };

    //==========================================================================
    // （用户第 1 项）：撤销 / 重做正式接通。
    // 顶栏按钮与 Ctrl+Z / Ctrl+Y 走同一个入口；撤销可能整棵子树被替换，
    // 所以执行后必须 ① 让引擎按新模型重建播放快照 ② 重建轨道/时间线显示
    // ③ 刷新按钮可用状态。少了任何一步都会出现"撤销了但界面/声音还是旧的"。
    //==========================================================================
    _transport_bar.OnUndo = [this] { PerformUndoRedo (true); };
    // （用户第 9 项）：轨道头闪白的数据来源（每轨实时峰值）。
    _track_list.SetTrackPeakProvider ([this] (int track_id)
    {
        //======================================================================
        // （用户"pattern 内的音频片段/MIDI 按键激发，主界面显示的
        // 主轨也会变白"）：pattern 容器轨没有自己的混音链（峰值恒 0），
        // 闪白门槛会把它永远挡掉。这里对容器轨取**其内部所有轨道峰值的最大值**
        // —— 内部任何一条轨在响，容器轨头就跟着亮（与 onset 归属一致：
        // RebuildOnsetCache 本来就把嵌套起音记在容器轨名下）。
        //======================================================================
        float peak = _audio_engine.GetTrackPeak (track_id);
        if (peak > 0.008f)
            return peak;

        //======================================================================
        // （用户："我希望整体播放也有效果"）：撤销 e 的收紧 ——
        // 容器轨"因内部轨道发声而变亮"在**任何播放方式**下都生效
        // （主时间线播放 / pattern 循环 / 内部试听一视同仁）。
        // 容器轨本身没有混音链、引擎峰值恒 0，下面"取内部轨峰值最大值"就是
        // **因内部产生**的联动变亮。pattern 编辑器里**内部轨自己**的闪白不走这里。
        //======================================================================

        const auto track = _model.GetTrack (track_id);
        if (! track.isValid()
            || (august::TrackType) (int) track.getProperty (kPropTrackType)
                   != august::TrackType::kPattern)
            return peak;

        const auto clips = track.getChildWithName (juce::Identifier ("Clips"));
        if (! clips.isValid())
            return peak;
        for (const auto& clip : clips)
        {
            const auto pattern_tracks = clip.getChildWithName (juce::Identifier ("PatternData"))
                                               .getChildWithName (juce::Identifier ("Tracks"));
            for (const auto& pt : pattern_tracks)
            {
                const int pid = (int) pt.getProperty (juce::Identifier ("id"), 0);
                if (pid > 0)
                    peak = juce::jmax (peak, _audio_engine.GetTrackPeak (pid));
            }
        }
        return peak;
    });
    // （用户第 2 项）：轨道头闪白不再看电平，改成"音符/片段开头"。
    // 每 66ms 取一次"这一段时间内出现的开头"，命中就全亮、之后自行衰减。
    _track_list.SetOnsetTracksProvider ([this] ()
    {
        std::vector<int> out;
        const double now_beat = _audio_engine.GetPlayheadBeats();
        if (! _audio_engine.IsPlaying())
        {
            _last_onset_check_beat = now_beat;
            return out;
        }

        const double from_beat = _last_onset_check_beat;
        _last_onset_check_beat = now_beat;
        if (now_beat >= from_beat)
            out = CollectOnsetTracksForRange (from_beat, now_beat);
        else
        {
            // 循环回绕：分两段扫（到末尾 + 从 0 到新位置）。
            out = CollectOnsetTracksForRange (from_beat, from_beat + 1.0e6);
            const auto tail = CollectOnsetTracksForRange (0.0, now_beat);
            out.insert (out.end(), tail.begin(), tail.end());
        }
        return out;
    });

    _transport_bar.OnRedo = [this] { PerformUndoRedo (false); };
    // （用户第 2 项）：工具栏「编辑 → 切割」= 时间线的片段切割模式。
    _transport_bar.OnToggleClipCut = [this] (bool on)
    {
        _timeline.SetClipCutMode (on);
        // 进入切割模式时顺手把焦点给时间线，Esc 才能立刻退出。
        if (on)
            _timeline.grabKeyboardFocus();
    };
    // （用户要求"做一个界面让用户可以和 AI 工具对话和指派任务"）。
    _transport_bar.OnOpenAiChat = [this] { OpenAiChat(); };

    // （用户："让用户能更简单地使用 MCP"）：顶栏「AI / MCP」直接打开设置，
    // 里面就是"开关 + 一键复制配置 + 使用说明"三件套；还没存过盘时顺带提醒一下
    // （复制出来的配置里工程路径是占位的，用户会困惑"为什么连上了却不是我的工程"）。
    _transport_bar.OnOpenMcp = [this]
    {
        OpenSettings();
        if (_current_project_file == juce::File())
            august::AppLog::Log ("mcp: project not saved yet -> copied config uses a placeholder "
                                 "path (save with Ctrl+S, then copy again)");
    };
    // MIDI 输入 / 节拍器开关（设备开关本身必须在消息线程做）。
    // 开关状态同步持久化 —— 下次启动自动恢复"上次用的键盘"。
    _transport_bar.OnToggleMidiInput = [this] (bool enabled)
    {
        _audio_engine.SetMidiInputEnabled (enabled);
        august::SetMidiInputDeviceIdentifiers (_audio_engine.GetMidiInputDeviceIdentifiers());
    };
    _transport_bar.OnToggleMetronome = [this] (bool enabled)
    {
        _audio_engine.SetMetronomeEnabled (enabled);
    };
    // （用户要求）：电脑键盘当钢琴键盘的开关。
    //==========================================================================
    // （用户要求）：**轨道头两个旋钮可以自绑到任意节点参数**。
    // · 值域统一**归一化 0..1**：内置节点与第三方插件都能表达，且与自动化的
    // `plugin:` 曲线同量纲 —— 旋钮 / 曲线 / 参数三者一套语言。
    // · 内置节点（august::UtilityNodeProcessor）写值前要映射回物理量（用它的参数定义范围，
    // 加的 GetParamRangeForAutomation）；第三方插件参数本身就是归一化值。
    // · 这三个回调必须由本类提供 —— 只有这里持有 AudioEngine。
    //==========================================================================
    const auto push_node_param = [this] (int node_id, int param_index, double value01)
    {
        august::MixEngine& mix = _audio_engine.GetMixEngine();
        const double v = juce::jlimit (0.0, 1.0, value01);
        august::UtilityNodeProcessor* utility = mix.GetCachedUtilityProcessor ((august::MixNodeID) node_id);
        if (utility != nullptr)
        {
            double lo = 0.0, hi = 1.0, step = 0.0;
            if (! utility->GetParamRangeForAutomation (param_index, lo, hi, step))
                return;
            double physical = lo + (hi - lo) * v;
            if (step > 0.0 && step < (hi - lo))
                physical = std::round (physical / step) * step;
            utility->SetParamPhysical (param_index, juce::jlimit (lo, hi, physical));
            return;
        }
        juce::AudioProcessor* processor = mix.GetPluginProcessor ((august::MixNodeID) node_id);
        if (processor == nullptr)
        {
            // 静默失败是这一路的头号坑（节点 ID 过期/节点不存在时
            // 旋钮"转了没反应"且毫无提示）—— 这里至少把原因写进日志。
            juce::Logger::writeToLog ("knob->plugin: 找不到节点处理器 node=" + juce::String (node_id));
            return;
        }
        const auto& params = processor->getParameters();
        if (param_index < 0 || param_index >= (int) params.size())
        {
            juce::Logger::writeToLog ("knob->plugin: 参数下标越界 node=" + juce::String (node_id)
                                      + " idx=" + juce::String (param_index)
                                      + " / " + juce::String ((int) params.size()));
            return;
        }
        // 用 setValueNotifyingHost（= setValue + 通知）。
        // 有些插件（JUCE/APVTS 系）只对"参数变更通知"作出反应，纯 setValue 时
        // 宿主侧缓存变了、插件**内部**却没变 —— 正是用户看到的"改不到插件内部的值"。
        params[(size_t) param_index]->setValueNotifyingHost ((float) v);
    };

    //==========================================================================
    // 列出/读写节点参数的逻辑**移到 AudioEngine**
    //（GetBindableNodeParams / GetNodeParamNormalized / SetNodeParamNormalized）——
    // 这样设置里的 MIDI 映射行与轨道头旋钮共用同一份枚举，不会再各写一遍。
    //==========================================================================
    _track_list.SetNodeParamCallbacks (
        [this] (int track_id)
        {
            // 引擎返回 BindableParamRef；轨道头旋钮用的是等价的 KnobParamEntry
            // （字段名不同：index / param_index），这里转一下即可。
            std::vector<august::TrackListComponent::KnobParamEntry> out;
            for (const auto& p : _audio_engine.GetBindableNodeParams (track_id))
                out.push_back ({ p.node_id, p.param_index, p.name });
            return out;
        },
        [this] (int node_id, int param_index, double& value01)
        {
            return _audio_engine.GetNodeParamNormalized (node_id, param_index, value01);
        },
        push_node_param);

    //==========================================================================
    // （用户反馈"旋钮被钳制 / 不跟自动化走"）：
    // 取**实时值**——自动化写的是引擎里推子节点的参数，模型的手动值不会跟着变；
    // 读模型的话旋钮就永远停在手动值上。
    //==========================================================================
    _track_list.SetTrackParamQuery ([this] (int track_id, int param_index, double& value01) -> bool
    {
        const auto* track_graph = _model.GetTrackGraph (track_id);
        if (track_graph == nullptr)
            return false;
        const august::MixNodeID fader = track_graph->FindFaderNode();
        if (fader == august::kInvalidNodeID)
            return false;
        august::UtilityNodeProcessor* util =
            _audio_engine.GetMixEngine().GetCachedUtilityProcessor (fader);
        if (util == nullptr)
            return false;
        const double physical = util->GetParamPhysical (param_index);
        if (param_index == 0)
        {
            // （用户："每个轨道的音量旋钮调完以后就弹回默认值了"）：
            // ★ 真因：这里把 dB 换成线性后**夹到 0..1**（= 0 dB），而轨道头旋钮的
            // 量程是 0..kMaxTrackVolumeGain（+24 dB ≈ 15.85）。于是用户把旋钮推到
            // 0 dB 以上，30Hz 的值同步一读回就被夹成 1.0 —— 看起来就是"一松手弹回
            // 默认值（1.00）"。这里按旋钮/模型的真实上限夹。
            // 换算收在 Mix/TrackKnobMath.h 里（旋钮量程 = 模型上限 = +24 dB）。
            value01 = august::mix::FaderDbToKnobValue (physical);
        }
        else                    // 声像：-1..+1
            value01 = juce::jlimit (-1.0, 1.0, physical);

        //==========================================================================
        // （用户："如果只能让 DAW 来处理，应该动 Fader 上的参数让用户能看见，
        // 而不是藏起来让用户以为是插件的反馈"）：
        // CC 曲线（CC10 声像 / CC7·CC11 音量/表情）是**宿主**在推子之后叠加的。
        // 这里把调制量也叠进"旋钮当前值"，于是播放时轨道头的音量/声像旋钮会
        // 跟着曲线动 —— 用户看得见是宿主在做，而不是怀疑插件。
        // 旋钮本身仍是"基础值"：拖动它改基础值，曲线继续叠加在上面（trim + 自动化）。
        //==========================================================================
        float curve_gain = 1.0f;
        float curve_pan = 0.0f;
        if (_audio_engine.GetTrackCurveModulation (track_id, curve_gain, curve_pan))
        {
            if (param_index == 0)
                value01 = value01 * (double) juce::jlimit (0.0f, 1.0f, curve_gain);
            else
                value01 = juce::jlimit (-1.0, 1.0, value01 + (double) curve_pan);
        }
        return true;
    });

    //==========================================================================
    // （用户要求"录制自动化"）——**最简操作**：
    // ① 先把参数绑到自动化（既有流程）；② 点顶栏「● 写自动化」；③ 播放；
    // ④ 动旋钮（轨道头 / 节点图参数旋钮 / 插件自己界面）→ 当前拍位被写入控制点。
    // 实际写入抽到 WriteAutomationFromManualEdit()，三个入口共用。
    //==========================================================================
    _track_list.SetAutomationWriteCallback ([this] (const juce::String& target, double value01)
    {
        WriteAutomationFromManualEdit (target, value01);
    });

    //==========================================================================
    // （"写入控制点时手动不应该被控制"）+ （松手保持）：
    // 手正拧着某个控件时，把它的自动化**临时摘掉**（DAW 的 Touch 模式语义）。
    // 松手不立刻撤销：刷新时间戳，由定时器在静默 400ms 后交还自动化 ——
    // 否则松手那一瞬曲线就把值拽回去，正是用户说的"旋钮一直被自动化片段控制"。
    //==========================================================================
    _track_list.SetAutomationOverrideCallback ([this] (const juce::String& target)
    {
        if (target.isNotEmpty())
            _audio_engine.SetAutomationOverrideForTarget (target);
        _manual_touch_last_ms = (double) juce::Time::getMillisecondCounter();
    });

    // （Tap Tempo）：点顶栏 TAP 敲出的速度直接设成工程 BPM。
    _transport_bar.OnTapTempo = [this] (double bpm)
    {
        _model.SetBpm (bpm);
    };

    _transport_bar.OnToggleAutomationWrite = [this] (bool enabled)
    {
        _automation_write_enabled = enabled;
        //======================================================================
        // （用户要求"录制自动化时应该不设置参数"）：
        // 开着「● 写自动化」时，引擎**完全不应用**自动化曲线 —— 参数只由手决定，
        // 自动化只负责"被记录"。关掉即恢复普通回放（Read）。
        // 关掉时同时清掉可能残留的遮挡（不能让某个参数永远不跟自动化）。
        //======================================================================
        _audio_engine.SetAutomationWriting (enabled);
        if (! enabled)
            _audio_engine.ClearAutomationOverride();
        august::AppLog::Log (enabled
                                 ? "automation: WRITE MODE ON (no curve is applied at all)"
                                 : "automation: write mode off (curves applied; a manual touch "
                                   "still overrides them for 1.5 s)");
    };

    _transport_bar.OnToggleKeyboardPiano = [this] (bool enabled)
    {
        SetKeyboardPianoEnabled (enabled);
    };
    _transport_bar.SetKeyboardPianoInfo (_keyboard_piano_enabled,
                                         _keyboard_piano.GetBaseNoteName());
    // （用户问题 11）：调音台（MixConsoleWindow）已删除——它只是各路推子/
    // 电平的只读总览，与实际混音路径（每轨节点图 + 组）重复，用户反馈"什么用都没有"。
    // 轨道推子/声像的调整入口在轨道行右键与节点图的 TrackAudioOut 节点参数上。

    // 工程保存/加载/导出/波形窗口。
    august::AppLog::CheckHeap ("21: 文件管理器回调之后");
    // A16：顶栏位置读数取引擎播放头拍数（TransportBar 不依赖 AudioEngine，
    // 数据由回调注入；15Hz timerCallback 复用现成的刷新）。
    _transport_bar.OnGetPlayheadBeats = [this] { return _audio_engine.GetPlayheadBeats(); };

    // A4：模型一有工程数据变动就给主窗口标题加 *；保存/加载成功后清掉。
    _model.OnProjectDirtyChanged = [this] (bool dirty)
    {
        auto* window = findParentComponentOfClass<juce::DocumentWindow>();
        auto* app = juce::JUCEApplication::getInstance();
        if (window == nullptr || app == nullptr)
            return;
        juce::String title = app->getApplicationName();
        if (dirty)
            title += " *";
        window->setName (title);
    };
    // A4：关闭询问选「保存」时走这里 —— 标记"保存成功后退出"，
    // 再走日常保存（没存过盘会退化成另存为）；成功/失败/取消都在保存流程里收尾。
    _model.OnSaveBeforeQuit = [this]
    {
        g_quit_after_save = true;
        SaveProjectToCurrent();
    };

    //==========================================================================
    // （用户 P0-5 + "让操作清单能够持久化"）：
    // 模型每做完一个动作（= 新开一个撤销事务）就把动作名追加到工程旁边的
    // `<工程名>.august-history.jsonl`。追加写，崩溃最多丢最后一行。
    // 这里读的是 `_current_project_file` 的**当前值**，换工程后自动跟着换。
    //==========================================================================
    _model.OnOperationRecorded = [this] (const juce::String& text, juce::int64 ms)
    {
        august::AppendOperationLog (_current_project_file, text, ms);
    };

    // （用户要求）：顶栏"保存"= **另存为**（显式选路径 / 换名字）。
    // "存回当前工程"走 Ctrl+S（见 keyPressed），这样日常保存不弹对话框。
    _transport_bar.OnSaveProject = [this] { SaveProjectAs(); };
    _transport_bar.OnLoadProject = [this] { LoadProject(); };
    // （用户："给「文件」下新增「新建」"）。
    _transport_bar.OnNewProject = [this] { NewProject(); };
    // 文件 →「最近打开…」随时把启动面板叫回来。
    _transport_bar.OnShowRecentProjects = [this] { ShowStartupPanel(); };
    _transport_bar.OnOpenRecoveryFolder = [this] { OpenRecoveryFolder(); };
    _transport_bar.OnToggleMinimap = [this] { ToggleTimelineMinimap(); };
    _transport_bar.OnExportProject = [this] { ExportProject(); };
    // 精简顶栏的复制/粘贴/插件库/另存为/导出分轨/MIDI/MCP 说明。
    _transport_bar.OnCopy = [this] { _timeline.CopySelectionToClipboard(); };
    _transport_bar.OnPaste = [this] { _timeline.PasteFromClipboard(); };
    _transport_bar.OnOpenPluginLibrary = [this] { OpenPluginLibrary(); };
    _transport_bar.OnSaveProjectAs = [this] { SaveProjectAs(); };
    _transport_bar.OnExportStems = [this] { ExportProjectStems(); };
    _transport_bar.OnExportMidi = [this] { ExportProjectToMidi(); };
    _transport_bar.OnOpenMcpManual = [this] { OpenMcpManual(); };
    _transport_bar.OnResetTabLayout = [this]
    {
        ResetBrowserLayout();
        ShowToast (juce::String (u8"已恢复默认布局"));
    };
    august::AppLog::CheckHeap ("22: 保存/加载/导出回调之后");
    _transport_bar.OnShowWaveform = [this] { ShowWaveformWindow(); };
    // 顶栏播放按钮 = 整曲语义（清除 Pattern/Segment 焦点与循环区，）。
    _transport_bar.OnPlayToggled = [this] (bool playing)
    {
        if (playing)
            _audio_engine.ClearFocusMode();
        _audio_engine.SetPlaying (playing);
        // 停止走带 = 结束录制并落片段（"录着就停"是最常见的收尾动作）。
        if (! playing && _audio_engine.IsRecordEnabled())
            _audio_engine.SetRecordEnabled (false);
    };

    // （MIDI 录制）：录音按钮。
    // 校验链（任一不满足就弹说明，不进入"假录制"）：
    // ① 有目标轨且该轨 armed（用户明确点名了要录哪一轨）；
    // ② MIDI 输入是开的（录音必须有输入源；没开就按"上次记住的设备"打开）；
    // ③ 开录音 + 未播放则自动起播（DAW 惯例：按录音就该开始走带）。
    // 关闭录音 = 停止采集，片段由引擎在排空后落盘（不打断播放）。
    _transport_bar.OnRecordToggled = [this] (bool recording)
    {
        if (! recording)
        {
            const bool was_audio = _audio_engine.IsRecordingAudio();
            _audio_engine.SetRecordEnabled (false);
            // 音频录制停止是同步落片段的 -> 立即走统一的结果提示；
            // MIDI 录制异步排空后的完成提示由 timer 按完成序号统一弹出。
            if (was_audio)
                ReportAudioRecordingResult();
            return;
        }

        //==========================================================================
        // （用户："不再让录音拖动来决定录制哪些。录制会同时给所有选中的
        // inst 和 audio 轨录制，允许多个同类型同时录制…允许多个不同类型的同时
        // 录制（边录 midi 边录音）"）：录制目标 = **当前选中的**乐器/音频轨；
        // 目标列表在按录音那一刻冻结，落片段时逐轨创建相同内容。
        //==========================================================================
        std::vector<int> midi_targets;
        std::vector<int> audio_targets;
        for (const int tid : _track_list.GetSelectedTrackIds())
        {
            const auto track = _model.GetTrack (tid);
            if (! track.isValid())
                continue;
            const auto type = (august::TrackType) (int) track.getProperty (kPropTrackType);
            if (type == august::TrackType::kInstrument)
                midi_targets.push_back (tid);
            else if (type == august::TrackType::kAudio)
                audio_targets.push_back (tid);
        }
        auto refuse_record = [this] (const juce::String& why)
        {
            _transport_bar.RefreshRecordState (false);
            _transport_bar.SetRecordAvailable (false);
            august::AppLog::Log ("record: refused (" + why + ")");
            juce::AlertWindow::showMessageBoxAsync (
                juce::MessageBoxIconType::InfoIcon, juce::String (u8"无法开始录音"), why);
        };
        if (midi_targets.empty() && audio_targets.empty())
        {
            refuse_record (juce::String (
                u8"请先在轨道列表中选中至少一条音频轨或乐器轨。\n"
                u8"音频轨录音频输入；乐器轨录 MIDI 演奏或电脑键盘。可同时选中多轨。"));
            return;
        }

        if (! audio_targets.empty() && _audio_engine.GetDeviceInputChannelCount() <= 0)
        {
            refuse_record (juce::String (
                u8"当前没有可用的音频输入通道。\n"
                u8"请在「设置 → 音频设备」中选择带输入的设备（麦克风 / 线路输入）后再试。"));
            return;
        }

        // A25：电脑键盘钢琴（虚拟 MIDI）开启时，录音走引擎的
        // SendVirtualMidi 通道（见 FlushKeyboardPianoMidi），本来就不受"MIDI 输入"
        // 设备开关影响；此时跳过"没有可用的 MIDI 输入设备"报错，允许录制。
        if (! midi_targets.empty()
            && ! _audio_engine.IsMidiInputEnabled() && ! _keyboard_piano_enabled)
        {
            _audio_engine.SetMidiInputEnabled (true);
            _transport_bar.SetMidiInputToggleState (_audio_engine.IsMidiInputEnabled());
            if (! _audio_engine.IsMidiInputEnabled())
            {
                refuse_record (juce::String (
                    u8"没有可用的 MIDI 输入设备。\n"
                    u8"请在「设置 → MIDI 设备」里选择键盘，或打开电脑键盘弹奏后再试。"));
                return;
            }
        }

        _audio_engine.SetRecordTargets (midi_targets, audio_targets);
        _audio_engine.SetRecordEnabled (true);
        if (! _audio_engine.IsPlaying())
        {
            _audio_engine.ClearFocusMode();
            _audio_engine.SetPlaying (true);
        }
        _transport_bar.RefreshRecordState (true);
        ShowToast (juce::String (u8"开始录音：")
                   + (midi_targets.empty() ? juce::String()
                        : juce::String (u8"MIDI ") + juce::String ((int) midi_targets.size()) + juce::String (u8" 轨"))
                   + (! midi_targets.empty() && ! audio_targets.empty() ? juce::String (u8"、") : juce::String())
                   + (audio_targets.empty() ? juce::String()
                        : juce::String (u8"音频 ") + juce::String ((int) audio_targets.size()) + juce::String (u8" 轨")));
        august::AppLog::Log ("record: started (midi targets "
                             + juce::String ((int) midi_targets.size()) + ", audio targets "
                             + juce::String ((int) audio_targets.size()) + ")");
    };

    // 音频设备打开失败给出明确提示（不崩溃）。
    august::AppLog::CheckHeap ("23: 波形窗口回调之后");
    if (! _audio_engine.IsDeviceOpen() && _audio_engine.GetLastDeviceError().isNotEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::WarningIcon, juce::String (u8"音频设备错误"),
            _audio_engine.GetLastDeviceError());
    }

    // 引擎 -> 模型 单向同步（消息线程）。
    august::AppLog::CheckHeap ("24: 设备错误提示分支之前");


    // （用户要求）：崩溃保护。
    // ① 注册"紧急保存"钩子：崩溃处理器（SEH / std::terminate / bad_alloc）
    // 会回调它再写一次恢复文件 —— 用户即使崩了也最多丢几秒的编辑。
    // 这里刻意只做"序列化 + 写文件"，不碰 UI（崩溃时 UI 已经不可信）。
    august::AppLog::SetEmergencySaveHandler ([this]
    {
        return WriteRecoverySnapshot (true);
    });
    // ② 先判断上次进程有没有正常退出（session.lock 还在 = 崩过），
    // 再把"最近打开"面板摊开 —— 最近工程、未保存就关闭的工程、崩溃恢复
    // 都在里面，双击即开。不再弹"上次运行没有正常退出"那种模态框
    // （那东西在"改了没存就关窗口"时也会弹，用户以为是程序崩了）。
    _previous_run_crashed = ArmSessionLock();
    ShowStartupPanel();

    // 如果用户在设置里打开了 MCP 服务，就把它挂在这个正在运行的宿主上
    //（AI 改的就是眼前这份工程，播放与电平都是活的）。
    RefreshMcpTcpService();

    // 默认工作区——左侧文件浏览器 / 插件库，右侧说明书，中间主编辑区；
    // 混音区等第一次打开节点图/总览时再出现。
    OpenFileBrowser();
    OpenPluginLibrary();
    OpenManual();
    if (_tabbed_shell != nullptr && _saved_tab_layout.isEmpty())
    {
        // 没有记住的布局：默认把文件浏览器和说明书摊开，左侧停在插件库。
        _tabbed_shell->activateTab ("files", false);
        _tabbed_shell->activateTab ("manual", false);
        _tabbed_shell->activateTab ("plugins", false);
    }
    _saved_tab_layout.clear();

    startTimerHz (60);
}

MainComponent::~MainComponent()
{
    // 退出前把当前工程的浏览器状态记下来（下次打开恢复）。
    SaveBrowserStateForCurrentProject();
    stopTimer();

    // A4：退出过程中模型还可能被写入（窗口销毁 / 引擎收尾），
    // 先把这两个捕获 this 的回调清掉，避免回调打到正在析构的 MainComponent。
    _model.OnProjectDirtyChanged = nullptr;
    _model.OnSaveBeforeQuit = nullptr;

    // 退出前把电脑键盘上还按着的音全部关掉（并复位延音/弯音），
    // 避免"退出时声音卡住"或下次进来状态不对。
    {
        juce::MidiBuffer release;
        _keyboard_piano.ReleaseAll (release);
        if (! release.isEmpty())
            _audio_engine.SendVirtualMidi (release);
    }
    // 退出时**故意不删恢复文件**。
    // 如果用户是"改了没存就关窗口"，那份恢复文件正是他下次启动时能找回工作的唯一依据；
    // 删除它等于替用户决定"这些改动不要了"。只在显式保存成功后（或用户点"丢弃"时）
    // 才清理（见 SaveModelToFile / ClearRecoveryFiles）。
    august::AppLog::SetEmergencySaveHandler (nullptr);

    // 走到这里说明进程**正常**退出了（崩溃时根本到不了析构）。
    // · 删 session.lock → 下次启动不会再误判成"崩溃恢复"；
    // · 没有未保存改动 → 顺手把恢复快照也删掉，不然启动面板里会堆一堆
    // "未保存"的旧条目（用户看着像丢了东西，其实什么都没丢）。
    ClearSessionLock();
    // 只在"确实在某份工程里"且没有未保存改动时清快照 ——
    // 否则空会话退出会把词干 `crash-recovery-untitled` 的快照一起删掉，
    // 而那份可能正是用户上次"没命名就崩溃"的唯一救兵。
    if (! _model.IsProjectDirty() && _current_project_file.getFullPathName().isNotEmpty())
        ClearRecoveryFiles();
}

// （崩溃修复）：把引擎的播放头/播放状态搬进模型。
// 音频线程不再写模型（旧实现在音频回调里调用 _model.SetPlayheadBeats /
// SetPlaying，会同步触发 ValueTree 监听器链，与消息线程的编辑操作并发 = 崩溃）。
//==============================================================================
// （用户第 2 项）：扫描 [from, to) 内出现的"开头"（音符起点 / 音频片段起点）。
// 为什么不用电平：长音、持续和弦、带混响的音频都会让电平**一直**高于阈值，
// 轨道头就变成常亮，看不出"第几个音进来了"。而开头是离散事件，视觉更准。
// 递归：clip 可能嵌套（pattern 里的片段），子节点的 startBeat 相对父节点，
// 所以一路累加 offset。音符的 startBeat 相对它所在的 clip。
//==============================================================================
//==============================================================================
// （用户："轨道头变亮很卡顿"）：
// 旧实现每 66ms 递归遍历整棵模型树（所有轨道 / 片段 / 嵌套 pattern / 每个音符），
// 大工程里播放时每秒要做十几万次 getProperty —— 消息线程被拖住，界面就卡。
// 现在：把所有"开头事件"（拍位, 轨道 id）预先展平成一张按拍位排序的表，
// 每秒重建一次（模型编辑后最多 1 秒生效）；每 tick 的区间查询退化成
// lower_bound + 顺序扫命中项，O(log N + K)。
//==============================================================================
void MainComponent::RebuildOnsetCache() const
{
    _onset_cache.clear();
    _onset_cache_built_ms = juce::Time::getMillisecondCounterHiRes();

    static const juce::Identifier kNotes ("Notes");
    static const juce::Identifier kStartBeat ("startBeat");
    static const juce::Identifier kFilePath ("filePath");
    static const juce::Identifier kId ("id");

    const auto tracks = _model.GetTracksTree();
    if (! tracks.isValid())
        return;

    //==========================================================================
    // c：同一次起音要记**两个**归属 ——
    // · 所在的最内层轨道（pattern 内嵌套轨道的 id）→ pattern 编辑器的轨头闪白；
    // · 最外层的容器轨 → 主界面 pattern 容器轨的闪白（语义）。
    // 所以 walk 多带一个 container_track，进到嵌套 Track 节点时切换 owner。
    //==========================================================================
    static const juce::Identifier kTrackType ("Track");
    // cap_beat = 记录上限（pattern 循环展开时 = 本循环与片段终点的较小者）。
    std::function<void (const juce::ValueTree&, double, int, int, double)> walk;
    walk = [&] (const juce::ValueTree& node, double offset, int owner_track, int container_track,
                double cap_beat)
    {
        int owner = owner_track;
        if (node.hasType (kTrackType))
        {
            const int nested_id = (int) node.getProperty (kId, 0);
            if (nested_id > 0)
                owner = nested_id;
        }

        auto record = [&] (double beat)
        {
            if (beat >= cap_beat)
                return;   // 超出片段有效范围（循环尾部越界）不记
            _onset_cache.push_back ({ beat, owner });
            if (owner != container_track)
                _onset_cache.push_back ({ beat, container_track });
        };

        if (node.hasType (kNotes))
        {
            for (const auto& n : node)
                record (offset + (double) n.getProperty (kStartBeat, 0.0));
            return;
        }

        // 音频片段：片段自身开头就是一次起音。
        if (node.hasProperty (kFilePath)
            && offset >= 0.0 && offset < 1.0e6)
            record (offset);

        //======================================================================
        // （用户："pattern 的整体闪白只有在第一个循环才会触发，应该
        // 所有循环都要触发"）：pattern 片段里的音符按**循环**重复播放，但旧
        // walk 每个片段只记一次起音。进到 pattern 片段（有 PatternData 子树）
        // 时按 `repeats = ceil(片段长 / 循环长)` 把子树展开到每个循环。
        //======================================================================
        static const juce::Identifier kPatternData ("PatternData");
        if (node.getChildWithName (kPatternData).isValid())
        {
            const int clip_id = (int) node.getProperty (kPropClipId, 0);
            const double loop = _model.GetPatternLoopLength (clip_id);
            static const juce::Identifier kClipLengthBeats ("lengthBeats");
            const double len = (double) node.getProperty (kClipLengthBeats, 0.0);
            const int repeats = juce::jlimit (1, 4096,
                                              (int) std::ceil (juce::jmax (0.25, len)
                                                               / juce::jmax (0.25, loop)));
            const int num_children = node.getNumChildren();
            for (int k = 0; k < repeats; ++k)
            {
                const double loop_base = offset + k * loop;
                // 本循环的有效终点：循环边界与片段终点取小（尾循环被截断）。
                const double cap_k = loop_base + juce::jmin (loop, juce::jmax (0.0, len - k * loop));
                for (int ci = 0; ci < num_children; ++ci)
                {
                    const auto child = node.getChild (ci);
                    double child_offset = loop_base;
                    if (child.hasProperty (kStartBeat))
                        child_offset += (double) child.getProperty (kStartBeat, 0.0);
                    walk (child, child_offset, owner, container_track, cap_k);
                }
            }
            return;   // pattern 片段已按循环展开，不再走通用递归
        }

        for (int k = 0; k < node.getNumChildren(); ++k)
        {
            const auto child = node.getChild (k);
            double child_offset = offset;
            if (child.hasProperty (kStartBeat))
                child_offset += (double) child.getProperty (kStartBeat, 0.0);
            walk (child, child_offset, owner, container_track, cap_beat);
        }
    };

    for (const auto& t : tracks)
    {
        const int tid = (int) t.getProperty (kId, 0);
        if (tid <= 0)
            continue;
        const auto clips = _model.GetClipsTree (tid);
        if (clips.isValid())
            walk (clips, 0.0, tid, tid, 1.0e9);
    }

    std::sort (_onset_cache.begin(), _onset_cache.end(),
               [] (const OnsetEvent& a, const OnsetEvent& b)
               { return a.beat < b.beat; });
}

std::vector<int> MainComponent::CollectOnsetTracksForRange (double from_beat,
                                                           double to_beat) const
{
    std::vector<int> out;
    if (! (to_beat > from_beat))
        return out;

    const double now_ms = juce::Time::getMillisecondCounterHiRes();
    if (_onset_cache_built_ms == 0.0 || now_ms - _onset_cache_built_ms > 1000.0)
        RebuildOnsetCache();

    auto it = std::lower_bound (_onset_cache.begin(), _onset_cache.end(), from_beat,
                                [] (const OnsetEvent& e, double b)
                                { return e.beat < b; });
    for (; it != _onset_cache.end() && it->beat < to_beat; ++it)
        out.push_back (it->track_id);

    return out;
}

double MainComponent::DebugOnsetQueryMs (int iterations) const
{
    const double t0 = juce::Time::getMillisecondCounterHiRes();
    int sink = 0;
    for (int i = 0; i < juce::jmax (1, iterations); ++i)
    {
        const double from = (double) (i % 128) * 0.25;
        sink += (int) CollectOnsetTracksForRange (from, from + 0.25).size();
    }
    juce::ignoreUnused (sink);
    return juce::Time::getMillisecondCounterHiRes() - t0;
}

//==============================================================================
// （用户："新增氛围灯效果"）：
// · 模式 1（阈值）：响度到达阈值 -> 整套配色变成目标色；跌下去按缓动时间退回；
// · 模式 2（曲线）：按曲线把响度映射成 0..1 的渐变程度。
// 目标色可以是渐变（august::ui::Theme::AmbienceColourAt 按槽位取样）。
// ★ 电平读的是引擎的**主输出峰值原子量**（音频线程一次 store，消息线程 load），
// 不碰模型、不加锁。
// ★ 只在"配色真的变了"（Theme 内部量化到 1/20）时才重绘，且**不做**
// sendLookAndFeelChange —— 20Hz 全树换肤会明显掉帧，而组件 paint 时本来就会
// 重新 findColour。
//==============================================================================
void MainComponent::UpdateAmbienceTheme()
{
    const bool enabled = august::ui::Theme::Ambience().enabled;
    // 按设置选"看哪个频段"的响度（0 = 全频段峰值）。
    const float peak = enabled
                           ? _audio_engine.GetBandLevel (august::ui::Theme::Ambience().band)
                           : 0.0f;
    const float db = juce::Decibels::gainToDecibels (juce::jmax (peak, 1.0e-6f), -100.0f);

    // 混合量变化时**只重画覆盖层**（Theme 内部做），
    // 不再 ApplyTheme + 全树重绘 —— 那正是"颜色刷新不及时 / 一跳一跳"的来源。
    august::ui::Theme::UpdateAmbienceLevelDb (db);
}

// （用户："Ctrl+S 提示一下已保存让用户放心，各种快捷键都给一个小提示"）：
// 底部居中、1.1 秒后自动消失的浮层，不抢焦点、不弹对话框。
void MainComponent::ShowToast (const juce::String& text)
{
    _toast_label.setText (text, juce::dontSendNotification);
    _toast_label.setJustificationType (juce::Justification::centred);
    _toast_label.setFont (august::ui::UiFontOptions (13.0f));
    // Toast 以前是写死的黑底白字 —— 浅色主题下像一块异物。
    // 跟随主题的面板底色 + 主文字 + 网格描边。
    const auto& th = august::ui::Theme::Current();
    _toast_label.setColour (juce::Label::backgroundColourId, th.panel_bg.withAlpha (0.94f));
    _toast_label.setColour (juce::Label::textColourId, th.text);
    _toast_label.setColour (juce::Label::outlineColourId, th.grid_line);
    const int w = juce::jlimit (120, 300, 40 + (int) text.length() * 14);
    _toast_label.setBounds ((getWidth() - w) / 2, getHeight() - 56, w, 28);
    _toast_label.setVisible (true);
    _toast_until_ms = juce::Time::getMillisecondCounter() + 1100;
}

void MainComponent::timerCallback()
{
    // 轨道高度在设置里改了以后，左右两侧的行高立刻跟着变。
    {
        static int last_lane_height = august::LaneHeight();
        const int lh = august::LaneHeight();
        if (lh != last_lane_height)
        {
            last_lane_height = lh;
            _track_list.RefreshRowsFromModel();
            _timeline.RefreshLanesFromSettings();
            resized();
        }
    }

    // 提示到时自动收起。
    if (_toast_until_ms > 0 && juce::Time::getMillisecondCounter() > _toast_until_ms)
    {
        _toast_until_ms = 0;
        _toast_label.setVisible (false);
    }

    // 窗口尺寸只在定时器里节流写入设置（resized 会随拖动高频触发，
    // 在那里 saveIfNeeded 会反复写盘 = 卡顿）。
    {
        static juce::Point<int> last_saved {};
        const juce::Point<int> now_size (getWidth(), getHeight());
        if (now_size != last_saved && now_size.x > 800 && now_size.y > 500
            && getPeer() != nullptr)
        {
            last_saved = now_size;
            august::SetUiWindowSize (now_size.x, now_size.y);
        }
    }

    // 上次退出时若有插件在"卸载"阶段崩过，启动后提示一次
    //（只提示一次；窗口此时已可见，弹窗位置正常）。
    MaybeWarnAboutTeardownCrash();

    // 上次若死在"恢复插件音色"里（用户结束进程），这次先把那个插件
    // 拉黑，否则再打开同一个工程还是同一个卡死点。
    // ★ 这段代码在 timerCallback() 里（每秒一次），必须靠 `_hung_restore_checked`
    // 只做一次 —— 否则每 tick 都会把"此刻正在恢复的那个插件"的待定标记消费掉，
    // 把从未卡过的插件全拉进黑名单（实测一次加载就把 8 个插件全拉黑了）。
    RecoverFromHungPluginStateRestore();

    _audio_engine.SyncModelFromEngine();

    // （用户："按下试听键的同时最小化窗口，声音不停止"）：
    // 程序整体退到后台（Win+D / 切到别的应用）时也把试听音收掉 ——
    // 鼠标松开的消息会被别的窗口吃掉，永远不会传到钢琴窗。
    {
        const bool foreground = juce::Process::isForegroundProcess();
        if (_was_foreground && ! foreground)
            ReleasePreviewNotes();
        _was_foreground = foreground;
    }

    // c（用户第 7 项：轻微卡顿/掉帧）：**纯 UI 的活只在窗口可见时做**
    // （撤销可用性、键盘轮询 —— 隐藏/最小化时没有意义）。引擎侧的同步/看门狗在
    // 下面照常跑：窗口不可见时声音还得正常。
    // ★ 无 peer（离屏探针/嵌入式）时照常做：那里 isShowing() 恒为 false。
    if (getPeer() == nullptr || isShowing())
    {
        // 撤销/重做的可用性只在变化时刷新（setEnabled 会触发重绘）。
        RefreshUndoRedoState();

        // 电脑键盘钢琴 —— 轮询物理按键状态；按下/松开都从这一条路走
        //（keyPressed 只负责把这些键从现有快捷键里"吃掉"）。
        PollKeyboardPiano();

        // 氛围灯（按响度把配色渐变到目标色）。
        UpdateAmbienceTheme();
    }

    // （用户问题 6）：音频路径健康检查（回调看门狗 + 静音看门狗）。
    // 加载大工程 / 大音色库 / 大量连续操作之后"突然全哑"的场景由它自愈：
    // 设备停了就重开、图被打死了就重建（全部在消息线程做，不碰音频线程）。
    _audio_engine.PollAudioHealth();

    //==========================================================================
    // （用户要求"在插件里动一下推子就进最近队列"）：
    // 音频线程只往原子量里塞 (node, index)，这里在消息线程找它属于哪条轨道、
    // 参数叫什么名字，然后登记进"最近更改"（自动化绑定与旋钮绑定共用这一份列表）。
    //==========================================================================
    {
        int edited_node = -1;
        int edited_index = -1;
        if (_audio_engine.TakePendingPluginParamEdit (edited_node, edited_index))
        {
            const auto tracks = _model.GetTracksTree();
            for (const auto& track : tracks)
            {
                const int track_id = (int) track.getProperty (juce::Identifier ("id"));   // kPropTrackId
                const auto* track_graph = _model.GetTrackGraph (track_id);
                if (track_graph == nullptr)
                    continue;

                juce::String node_title;
                for (const auto& entry : track_graph->GetNodes())
                    if ((int) entry.first == edited_node)
                        node_title = entry.second.title;
                if (node_title.isEmpty())
                    continue;

                juce::String param_name;
                if (auto* proc = _audio_engine.GetMixEngine().GetPluginProcessor (
                        (august::MixNodeID) edited_node))
                {
                    const auto& params = proc->getParameters();
                    if (edited_index >= 0 && edited_index < (int) params.size())
                        param_name = params[(size_t) edited_index]->getName (48);
                }
                august::RecentAutomationTargets::Record (
                    node_title + (param_name.isNotEmpty() ? juce::String (" · ") + param_name
                                                          : juce::String()),
                    juce::String ("plugin:") + juce::String (track_id) + ":"
                        + juce::String (edited_node) + ":" + juce::String (edited_index));

                //==================================================================
                // （用户反馈"录制自动化时旋钮一直被自动化片段控制"）：
                // 插件**自己界面**里的旋钮被拧时，也照样"跟着手写"。
                // 判据必须干净：宿主写自动化用的是 setValueNotifyingHost，它同样会
                // 触发这里的参数变化回调；如果拿"参数变了"当手动，自动化每写一次就
                // 被当成一次手动，自己跟自己打架。
                // 所以只在**该参数正有插件手势在进行**时才算手动 —— 手势是插件界面
                // 上真实用户操作才会发的（我们自己的写入永远不发）。
                //==================================================================
                august::MixNodeID g_node = august::kInvalidNodeID;
                int g_index = -1;
                // 去掉 `&& _automation_write_enabled` —— 与轨道头旋钮 /
                // 节点图旋钮两个手动面保持一致（播放中动手就录，不必先开开关）。
                if (_audio_engine.IsPluginParamGestureActive (g_node, g_index)
                    && (int) g_node == edited_node && g_index == edited_index)
                {
                    double value01 = 0.0;
                    if (_audio_engine.GetNodeParamNormalized (edited_node, edited_index, value01))
                    {
                        const auto target = juce::String ("plugin:") + juce::String (track_id)
                                            + ":" + juce::String (edited_node) + ":"
                                            + juce::String (edited_index);
                        WriteAutomationFromManualEdit (target, juce::jlimit (0.0, 1.0, value01));
                    }
                }
                break;
            }
        }
    }

    //==========================================================================
    // 插件原生界面的参数手势（VST3 begin/endChangeGesture）。
    // 音频线程只把它塞进原子量（手势可能在音频线程被触发），这里在消息线程
    // 取出并转成"手动遮挡"—— 让自动化给人手让位。
    //==========================================================================
    _audio_engine.HandlePendingPluginGestures();

    // 松手保持：最后一次手动操作之后静默 kManualTouchHoldMs，才把自动化交还。
    // （没有这个"保持"，松手那一瞬曲线就把值拽回去 —— 用户原话
    // "旋钮一直被正在录制的自动化片段控制"。）
    {
        const double now_ms = (double) juce::Time::getMillisecondCounter();
        august::MixNodeID active_node = august::kInvalidNodeID;
        int active_index = -1;
        if (_audio_engine.IsPluginParamGestureActive (active_node, active_index))
            _manual_touch_last_ms = now_ms;   // 手势进行中 = 手一直在动 → 一直算"刚操作过"

        if (_manual_touch_last_ms > 0.0 && now_ms - _manual_touch_last_ms > kManualTouchHoldMs)
        {
            _audio_engine.ClearAutomationOverride();
            _manual_touch_last_ms = 0.0;
        }
    }

    // MIDI CC 映射落地（系统 MIDI 线程排队 → 这里在消息线程写内部参数）。
    // 轨道推子/声像要走模型，所以必须在这一侧做，不能直接在 MIDI 线程改。
    _audio_engine.ProcessMidiCcMappings();

    // 顶栏播放按钮状态跟随（Song 模式自然播完时按钮要回到"播放"）。
    _transport_bar.RefreshPlayState();

    // （MIDI 录制）：录音按钮状态跟随 + 兜底收尾。
    // 兜底：走带已停（可能是 Song 自然播完 / 快捷键停止）但引擎还在录制 ->
    // 主动结束录制并落片段，避免"按钮亮着、其实早就没在录"的假象。
    if (_audio_engine.IsRecordEnabled() && ! _audio_engine.IsPlaying())
    {
        const bool was_audio = _audio_engine.IsRecordingAudio();
        _audio_engine.SetRecordEnabled (false);
        if (was_audio)
            ReportAudioRecordingResult();
    }
    if (const int record_serial = _audio_engine.GetRecordResultSerial();
        record_serial != _last_seen_record_serial)
    {
        _last_seen_record_serial = record_serial;
        const int clip = _audio_engine.GetLastRecordedClipId();
        if (clip > 0)
            ShowToast (juce::String (u8"录音完成：已生成片段 #") + juce::String (clip));
    }
    _transport_bar.RefreshRecordState (_audio_engine.IsRecordEnabled());
    // 录音按钮的"可点性"跟随"有没有 armed 的轨道" —— 在按之前就看得见。
    // （正在录的时候按钮当然要保持可点，否则停不下来。）
    if (! _audio_engine.IsRecordEnabled())
    {
        // 能不能录 = **当前选中的**轨道里有乐器/音频轨（不再看 armed）。
        bool recordable = false;
        for (const int tid : _track_list.GetSelectedTrackIds())
        {
            const auto track = _model.GetTrack (tid);
            if (! track.isValid())
                continue;
            const auto type = (august::TrackType) (int) track.getProperty (kPropTrackType);
            if (type == august::TrackType::kInstrument || type == august::TrackType::kAudio)
            {
                recordable = true;
                break;
            }
        }
        _transport_bar.SetRecordAvailable (recordable);
    }

    // （自我迭代 ②）：自动保存（内部自带节流与"播放中不写"判断）。
    MaybeAutosave();

    // （用户要求）：崩溃恢复快照。
    // 与自动保存的区别：自动保存 5 分钟一次、保留多份、是"归档"；
    // 恢复快照 20 秒一次、固定文件名、是"崩溃兜底"——
    // 真崩了的时候，用户最多丢 20 秒的工作，而且下次启动会被主动提示恢复。
    WriteRecoverySnapshot (false);

    // （堆损坏定位）：60Hz 定时器每 120 拍（约 2 秒）做一次堆校验，
    // 静默模式（只在堆已经坏掉时才写日志）。这样日志里最后一次 "heap ok"
    // 与第一次 "[堆损坏]" 之间就只差 2 秒，能确定是哪一动作踩坏的。
    if (++_heap_check_tick >= 120)
    {
        _heap_check_tick = 0;
        august::AppLog::CheckHeap (nullptr);
    }
}

//==============================================================================
// （用户要求）：电脑键盘钢琴
//==============================================================================
void MainComponent::FlushKeyboardPianoMidi (juce::MidiBuffer& buffer)
{
    if (buffer.isEmpty())
        return;
    // 走引擎的"虚拟 MIDI 源"通道：力度曲线 / CC 映射 / 送往当前选中的乐器轨 /
    // 录音采集，与真实 MIDI 键盘完全一致（只是不受"MIDI 输入"设备开关影响）。
    _audio_engine.SendVirtualMidi (buffer);
    buffer.clear();
}

// 键盘钢琴轮询用的是"物理按键状态"（KeyPress::isKeyCurrentlyDown），
// 不区分焦点在哪个控件上。所以必须自己排除"正在文本框里打字"的情况，
// 否则改轨道名 / 搜文件时敲的字母会顺带弹出音符。
static bool IsTypingInTextField()
{
    auto* focused = juce::Component::getCurrentlyFocusedComponent();
    if (focused == nullptr)
        return false;
    if (dynamic_cast<juce::TextEditor*> (focused) != nullptr)
        return true;
    return focused->findParentComponentOfClass<juce::TextEditor>() != nullptr;
}

void MainComponent::PollKeyboardPiano()
{
    //==========================================================================
    // （用户："让机械键盘输入也能录制"）：
    // 旧判据是 `TopLevelWindow::getActiveTopLevelWindow() == 本主窗口`。
    // 但钢琴窗 / Pattern 编辑器 / 节点图 / 音频片段编辑器都是**独立顶层窗口**，
    // 一旦点进去，主窗口就不再是"活动窗口" —— 于是电脑键盘**既不出声、也录不进去**。
    // 而实际弹奏/录音的时候，恰恰经常是开着编辑器在弹（在本机实测：
    // 引擎侧虚拟 MIDI 的录制链路是通的，`VirtualMidiRecordTest` 12/0，
    // 问题只在这一道 UI 闸门）。
    // 现在：只要 August 的**任一**窗口在前台就可以弹（失焦到别的程序仍然全部放掉，
    // 不会挂音）；另外排除"焦点在文本框里"的情况 —— 改名/搜索时敲字母不该弹出音符。
    //==========================================================================
    const bool any_own_window_active
        = juce::TopLevelWindow::getActiveTopLevelWindow() != nullptr;
    const bool window_active = ! IsTypingInTextField()
                               && (any_own_window_active
                                   || juce::Process::isForegroundProcess());
    if (! _keyboard_piano_enabled || ! isShowing() || ! window_active)
    {
        if (! _keyboard_piano_key_state.empty())
        {
            // 全部视为"已松开"：下一拍就会把所有音关掉。
            for (auto& entry : _keyboard_piano_key_state)
                entry.second = false;
        }
        else
        {
            return;
        }
    }

    // 轮询的键 = 音符键 + F1/F2 + 回车（延音）+ 四个箭头（与 KeyboardPiano 的映射一致）。
    static const int kLetterKeys[] = {
        'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ';', '\'',
        'W', 'E', 'T', 'Y', 'U', 'O', 'P', '[', ']',
        'Z', 'X', 'C', 'V', 'B', 'N', 'M'
    };

    juce::MidiBuffer produced;

    const auto poll_one = [this, &produced, window_active] (int key_code)
    {
        // 字母统一成大写再查物理状态（Windows 下 VkKeyScan 两种都认，统一更稳）。
        const int code = (key_code >= 'a' && key_code <= 'z')
                             ? (int) juce::CharacterFunctions::toUpperCase ((juce_wchar) key_code)
                             : key_code;
        const bool down = _keyboard_piano_enabled && window_active
                          && juce::KeyPress::isKeyCurrentlyDown (code);
        const bool was_down = _keyboard_piano_key_state[code];
        if (down == was_down)
            return;
        _keyboard_piano_key_state[code] = down;

        const auto mods = juce::ModifierKeys::getCurrentModifiers();
        if (down)
        {
            // 音符键（Shift = 重音 127）
            if (_keyboard_piano.KeyDown (code, mods.isShiftDown(), produced))
                return;
            if (_keyboard_piano.OctaveKeyDown (code, produced))
                return;
            if (code == juce::KeyPress::returnKey)
            {
                _keyboard_piano.SustainKeyDown (produced);
                return;
            }
            if (_keyboard_piano.PitchBendKeyDown (code, produced))
                return;
            if (_keyboard_piano.ModWheelKeyDown (code, produced))
                return;
        }
        else
        {
            if (_keyboard_piano.KeyUp (code, produced))
                return;
            if (code == juce::KeyPress::returnKey)
            {
                _keyboard_piano.SustainKeyUp (produced);
                return;
            }
            if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey)
            {
                _keyboard_piano.PitchBendKeyUp (produced);
                return;
            }
        }
    };

    for (const int key : kLetterKeys)
        poll_one (key);
    poll_one (juce::KeyPress::F1Key);
    poll_one (juce::KeyPress::F2Key);
    poll_one (juce::KeyPress::returnKey);   // 延音踏板改成回车
    poll_one (juce::KeyPress::upKey);
    poll_one (juce::KeyPress::downKey);
    poll_one (juce::KeyPress::leftKey);
    poll_one (juce::KeyPress::rightKey);

    FlushKeyboardPianoMidi (produced);

    // 顶栏按钮上显示当前八度（"⌨ 键盘 C4"），换八度时立刻更新。
    const int base_note = _keyboard_piano.GetBaseNote();
    if (base_note != _keyboard_last_base_note)
    {
        _keyboard_last_base_note = base_note;
        _transport_bar.SetKeyboardPianoInfo (_keyboard_piano_enabled,
                                             _keyboard_piano.GetBaseNoteName());
    }
}

void MainComponent::SetKeyboardPianoEnabled (bool enabled)
{
    if (_keyboard_piano_enabled == enabled)
        return;
    _keyboard_piano_enabled = enabled;
    if (! enabled)
    {
        // 关掉键盘弹奏：把还按着的音全部放掉（否则会一直响）。
        juce::MidiBuffer release;
        _keyboard_piano.ReleaseAll (release);
        FlushKeyboardPianoMidi (release);
        _keyboard_piano_key_state.clear();
    }
    _transport_bar.SetKeyboardPianoInfo (_keyboard_piano_enabled,
                                         _keyboard_piano.GetBaseNoteName());
}

//==============================================================================
// 自动保存。间隔与保留份数是本文件内的实现细节。
namespace {
// 5 分钟：短到"崩溃不心疼"，长到不会打断编辑手感（写盘本身在消息线程上）。
constexpr juce::int64 kAutosaveIntervalMs = 5 * 60 * 1000;
constexpr int kAutosaveKeepCount = 5;
const juce::String kAutosavePrefix { "autosave-" };
} // namespace

void MainComponent::MaybeAutosave()
{
    // 目录懒初始化（只试一次；建不出来就永久安静放弃）。
    if (_autosave_folder == juce::File())
    {
        _autosave_folder =
            juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                .getChildFile ("August")
                .getChildFile ("autosave");
        if (! _autosave_folder.isDirectory())
            _autosave_folder.createDirectory();
    }
    if (! _autosave_folder.isDirectory())
        return;

    const auto now = juce::Time::currentTimeMillis();
    if (_last_autosave_ms != 0 && now - _last_autosave_ms < kAutosaveIntervalMs)
        return;

    // 播放中不写盘（见头文件说明），空工程也不写。
    if (_model.IsPlaying() || _model.GetNumTracks() <= 0)
        return;

    _last_autosave_ms = now;
    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");
    const auto file = _autosave_folder.getChildFile (kAutosavePrefix + stamp + ".jhost");

    const auto error = _model.SaveToFile (file);
    if (error.isNotEmpty())
    {
        august::AppLog::Log ("autosave FAILED: " + file.getFullPathName() + " : " + error);
        return;
    }
    august::AppLog::Log ("autosave: " + file.getFullPathName());
    PruneAutosaveFolder (_autosave_folder);
}

void MainComponent::ClearFinishedChoosersAsync()
{
    // 统一的延迟释放实现见 Source/UI/ChooserLifetime.h（含"为什么不能在回调里清"）。
    august::ClearChoosersLater (this, _pending_choosers);
}

void MainComponent::PruneAutosaveFolder (const juce::File& folder) const
{
    juce::Array<juce::File> snapshots;
    folder.findChildFiles (snapshots, juce::File::findFiles, false,
                           kAutosavePrefix + "*.jhost");
    if (snapshots.size() <= kAutosaveKeepCount)
        return;

    // 新的在前（文件名里的时间戳是定长的，按名字倒序即按时间倒序）。
    std::sort (snapshots.begin(), snapshots.end(),
               [] (const juce::File& a, const juce::File& b)
               { return a.getFileName() > b.getFileName(); });
    for (int i = kAutosaveKeepCount; i < snapshots.size(); ++i)
        snapshots[i].deleteFile();
}

void MainComponent::OpenPianoRoll (int track_id)
{
    // 优先打开已有 MIDI 片段；没有则创建一个空片段。
    int clip_id = -1;
    const auto clips = _model.GetClipsTree (track_id);
    if (clips.isValid())
    {
        for (const auto& clip : clips)
        {
            if (clip.getChildWithName (kNodeNotes).isValid())
            {
                clip_id = (int) clip.getProperty (kPropClipId);
                break;
            }
        }
    }

    if (clip_id < 0)
        clip_id = _model.AddMIDIClip (track_id, 0.0, 16.0);

    OpenPianoRollForClip (track_id, clip_id);
}

void MainComponent::OpenPatternEditor (int track_id, int clip_id)
{
    if (_pattern_editor_window != nullptr && _pattern_editor_track_id == track_id)
    {
        ActivateToolTabOrWindow ("pattern", true);
        return;
    }

    if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("pattern");
    _pattern_editor_window.reset();
    _pattern_editor_track_id = track_id;
    _pattern_editor_window = std::make_unique<august::PatternEditorWindow> (
        _model, _audio_engine, track_id, clip_id,
        [this]
        {
            if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("pattern");
            _pattern_editor_window.reset();
            _pattern_editor_track_id = -1;
        });
    auto* pattern_content = dynamic_cast<august::PatternEditorWindow*> (_pattern_editor_window.get());
    if (pattern_content != nullptr)
    {
        // 双击 pattern 内乐器轨 lane：打开钢琴窗编辑音符。
        pattern_content->OnOpenPianoRoll = [this, clip_id] (int editor_track_id, int nested_clip_id)
        {
            OpenPianoRollForClip (editor_track_id, nested_clip_id, clip_id);
        };
        // 空格：试听当前 pattern（只播放当前打开的那个试听）。
        pattern_content->OnToggleAudition = [this] (int audition_track_id, int audition_clip_id)
        {
            _audio_engine.ToggleAudition (audition_track_id, audition_clip_id);
        };
        // 播放按钮（；无模式参数——窗口决定模式）。
        pattern_content->OnPlayClicked = [this] (int t, int c)
        {
            // Pattern 编辑器 = Pattern 模式（循环 1 个 pattern 单位）。
            HandlePlayRequest (august::AudioEngine::PlayMode::kPattern, t, c);
        };
        // pattern 内轨道与外部轨道一致——打开其节点图（混音）编辑器。
        pattern_content->OnOpenMixWindow = [this] (int pattern_track_id)
        {
            OpenNodeGraph (pattern_track_id);
        };
        // pattern 内自动化片段打开曲线编辑器。
        pattern_content->OnOpenAutomationEditor = [this] (int pattern_track_id, int pattern_clip_id)
        {
            OpenAutomationEditor (pattern_track_id, pattern_clip_id);
        };
        //======================================================================
        // 修复（用户"双击无法打开编辑界面 / 点 R 打不开路由图"）：
        // 这两个回调之前只在**组件内部**接好线，窗口级的注入漏了 ——
        // content->OnOpenAudioClipEditor 转发到的 window->OnOpenAudioClipEditor
        // 一直是空的；OnOpenGroupMix 则因为注入守卫撞上了组管理器里同名的
        // `OnOpenGroupMix = [this]` 而被跳过。这里补齐两条链。
        //======================================================================
        pattern_content->OnOpenAudioClipEditor = [this] (int nested_clip_id)
        {
            OpenAudioClipEditor (nested_clip_id);
        };
        pattern_content->OnOpenGroupMix = [this] (int group_id)
        {
            OpenNodeGraph (group_id);
        };
        // d：pattern 内轨道的 ●（录音预备）—— 刷新引擎侧 armed 镜像。
        pattern_content->OnPatternTrackArmChanged = [this] (int)
        {
            _audio_engine.RefreshRecordTargetArmed();
        };
        // c：pattern 内轨道的轨头闪白改用离散起音（与主界面同一份缓存）。
        pattern_content->OnCollectOnsets = [this] (double from_beat, double to_beat)
        {
            return CollectOnsetTracksForRange (from_beat, to_beat);
        };
    }
    DockWindowContent ("pattern", juce::String (u8"片段编辑器"), *_pattern_editor_window, "center", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("pattern");
                           _pattern_editor_window.reset();
                           _pattern_editor_track_id = -1;
                       });
}

void MainComponent::ClosePatternEditorForTrack (int track_id)
{
    if (_pattern_editor_track_id == track_id)
    {
        if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("pattern");
        _pattern_editor_window.reset();
        _pattern_editor_track_id = -1;
    }
}

void MainComponent::OpenAutomationEditor (int track_id, int clip_id)
{
    if (_automation_editor_window != nullptr && _automation_editor_clip_id == clip_id)
    {
        ActivateToolTabOrWindow ("automation", true);
        return;
    }

    if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("automation");
    _automation_editor_window.reset();
    _automation_editor_track_id = track_id;
    _automation_editor_clip_id = clip_id;
    _automation_editor_window = std::make_unique<august::AutomationEditorWindow> (
        _model, _audio_engine, track_id, clip_id,
        [this]
        {
            if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("automation");
            _automation_editor_window.reset();
            _automation_editor_track_id = -1;
            _automation_editor_clip_id = -1;
        });
    DockWindowContent ("automation", juce::String (u8"自动化编辑器"), *_automation_editor_window, "center", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("automation");
                           _automation_editor_window.reset();
                           _automation_editor_track_id = -1;
                           _automation_editor_clip_id = -1;
                       });
}

void MainComponent::CloseAutomationEditorForClip (int track_id, int clip_id)
{
    ignoreUnused (track_id);
    if (_automation_editor_clip_id == clip_id)
    {
        if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("automation");
        _automation_editor_window.reset();
        _automation_editor_track_id = -1;
        _automation_editor_clip_id = -1;
    }
}

// env 节点包络编辑器（双击 env 节点 / 右键 Edit Envelope...）。
void MainComponent::OpenEnvEditor (int track_id, august::MixNodeID node_id)
{
    if (_env_editor_window != nullptr && _env_editor_track_id == track_id
        && _env_editor_node_id == (int) node_id)
    {
        ActivateToolTabOrWindow ("env", false);
        return;
    }

    if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("env");
    _env_editor_window.reset();
    _env_editor_track_id = track_id;
    _env_editor_node_id = (int) node_id;
    _env_editor_window = std::make_unique<august::EnvEditorWindow> (
        _model, _audio_engine, track_id, node_id,
        [this]
        {
            if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("env");
            _env_editor_window.reset();
            _env_editor_track_id = -1;
            _env_editor_node_id = -1;
        });
    DockWindowContent ("env", juce::String (u8"包络编辑器"), *_env_editor_window, "bottom", false, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("env");
                           _env_editor_window.reset();
                           _env_editor_track_id = -1;
                           _env_editor_node_id = -1;
                       });
}

//==============================================================================
// （用户要求）：双击音频片段 → 打开该片段的波形编辑器。
// 与其它编辑器窗口同一套安全模式：同时只开一个；关闭走 callAsync（不能在窗口
// 自身回调里 reset 它）。
//==============================================================================
void MainComponent::OpenAudioClipEditor (int clip_id)
{
    if (clip_id <= 0 || ! _model.IsAudioClip (clip_id))
        return;

    if (_audio_clip_editor_window != nullptr && _audio_clip_editor_clip_id == clip_id)
    {
        ActivateToolTabOrWindow ("audioclip", true);
        return;
    }

    if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("audioclip");
    _audio_clip_editor_window.reset();
    _audio_clip_editor_clip_id = clip_id;
    _audio_clip_editor_window = std::make_unique<august::AudioClipEditorWindow> (
        _model, _audio_engine, clip_id,
        [this]
        {
            if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("audioclip");
            _audio_clip_editor_window.reset();
            _audio_clip_editor_clip_id = -1;
        });
    DockWindowContent ("audioclip", juce::String (u8"音频片段编辑器"), *_audio_clip_editor_window, "center", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("audioclip");
                           _audio_clip_editor_window.reset();
                           _audio_clip_editor_clip_id = -1;
                       });
}

void MainComponent::CloseEnvEditorForTrack (int track_id)
{    if (_env_editor_track_id == track_id)
    {
        if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("env");
        _env_editor_window.reset();
        _env_editor_track_id = -1;
        _env_editor_node_id = -1;
    }
}

//==============================================================================
// e（用户："拖动录音按钮到轨道头上会创建一个标记…目标只能有一个"）：
// 落点先在主界面轨道栏命中，没命中再看打开的 pattern 编辑器窗口（它里面的
// 轨道头用的是同一个 TrackRowComponent）。命中后 SetExclusiveArmedTrack 会
// 清掉其它所有 armed，只留这一条 —— "目标只能有一个"。
//==============================================================================
void MainComponent::HandleRecordTargetDrop (juce::Point<int> screen_pos)
{
    int track_id = _track_list.HitTestTrackRowAtScreen (screen_pos);
    if (track_id <= 0 && _pattern_editor_window != nullptr)
    {
        if (auto* pattern = dynamic_cast<august::PatternEditorWindow*> (
                _pattern_editor_window.get()))
            track_id = pattern->HitTestTrackRowAtScreen (screen_pos);
    }
    if (track_id <= 0)
    {
        august::AppLog::Log ("record target: drop missed any track header");
        return;
    }

    const int result = _model.SetExclusiveArmedTrack (track_id);
    _audio_engine.RefreshRecordTargetArmed();
    _track_list.repaint();
    if (_pattern_editor_window != nullptr)
        _pattern_editor_window->repaint();
    august::AppLog::Log ("record target: track " + juce::String (result)
                         + " marked (exclusive)");
}

int MainComponent::ResolveCaptureTargetTrack() const
{
    // ① 当前录音目标（拖放标记 / ● 点亮的那一条）。
    const int armed = _model.GetArmedTrackId();
    if (armed > 0)
        return armed;
    // ② 第一支乐器轨（捕获是 MIDI 乐句，落到乐器轨才有意义）。
    const auto tracks = _model.GetTracksTree();
    if (tracks.isValid())
        for (const auto& tr : tracks)
            if ((august::TrackType) (int) tr.getProperty (kPropTrackType)
                    == august::TrackType::kInstrument)
                return (int) tr.getProperty (juce::Identifier ("id"), 0);
    return 0;
}

void MainComponent::HandleCaptureMidi()
{
    const int target = ResolveCaptureTargetTrack();
    if (target <= 0)
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::InfoIcon, u8"无法捕获 MIDI",
            u8"没有可用的乐器轨。请先新建一条乐器轨，或把录音按钮拖到某条乐器轨头。");
        return;
    }

    const int clip_id = _audio_engine.CaptureRecentMidi (target, 30.0);
    const int notes = _audio_engine.GetLastCapturedNoteCount();
    if (clip_id <= 0 || notes <= 0)
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::InfoIcon, u8"没有捕获到演奏",
            u8"最近 30 秒内没有记录到 MIDI 音符。弹一段后马上点「捕获 MIDI」即可回收。");
        return;
    }

    _timeline.repaint();
    juce::AlertWindow::showMessageBoxAsync (
        juce::MessageBoxIconType::InfoIcon, u8"已捕获 MIDI",
        juce::String (u8"已把最近演奏的 ") + juce::String (notes)
            + juce::String (u8" 个音符捕获到轨道 ") + juce::String (target)
            + juce::String (u8" 的新片段中。"));
}

void MainComponent::HandleAutomationTargetDrop (juce::Point<int> screen_pos,
                                                const juce::String& target)
{
    // 屏幕坐标 -> 时间线编辑区局部坐标；命中自动化片段则绑定目标并打开编辑器。
    const auto local_pos = _timeline.getLocalPoint (nullptr, screen_pos);
    if (! _timeline.getBounds().contains (local_pos))
        return;

    const auto visible_tracks = _timeline.GetVisibleTracks();
    const int lane_index = local_pos.getY() / 56;
    if (lane_index < 0 || lane_index >= (int) visible_tracks.size())
        return;

    const auto& track = visible_tracks[lane_index];
    const auto track_type = (august::TrackType) (int) track.getProperty (kPropTrackType);
    const double beat = _timeline.XToBeat ((double) local_pos.getX());
    const int hit_clip_id = _timeline.HitTestClip (track, beat);

    if (hit_clip_id <= 0 || track_type != august::TrackType::kAutomation)
        return;
    if (! _model.IsAutomationClip (hit_clip_id))
        return;

    _model.SetAutomationTarget (hit_clip_id, target);
    // 拖拽绑定的控件进入"最近控件"列表（右键菜单快捷绑定）。
    if (target == "bpm")
        august::RecentAutomationTargets::Record ("BPM (tempo)", "bpm");
    else if (target == "timesig:num")
        august::RecentAutomationTargets::Record ("Time Signature (numerator)", "timesig:num");
    else if (target == "timesig:den")
        august::RecentAutomationTargets::Record ("Time Signature (denominator)", "timesig:den");
    OpenAutomationEditor ((int) track.getProperty (kPropTrackId), hit_clip_id);
}

void MainComponent::OpenDrumGrid (int track_id, int clip_id, int pattern_parent_clip_id)
{
    if (_tabbed_shell != nullptr)
    {
        _tabbed_shell->closeTab ("piano");
        _tabbed_shell->closeTab ("drumgrid");
    }
    _piano_roll_window.reset();
    _drum_grid_window.reset();
    if (_audio_engine.IsAuditioning())
        _audio_engine.StopAudition();

    double loop_beats = 0.0;
    if (pattern_parent_clip_id > 0)
        loop_beats = _model.GetPatternLoopLength (pattern_parent_clip_id);

    august::DrumGridCallbacks cb;
    cb.on_closed = [this]
    {
        if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("drumgrid");
        _drum_grid_window.reset();
    };
    // ★「钢琴窗」按钮是在鼓机窗口自己的 onClick 栈里调用的，同步重建窗口 = 删掉自己
    // （use-after-free）。与切片段同理，必须延后到下一次消息循环。
    cb.on_switch_to_piano_roll = [this] (int t, int c, int parent)
    {
        _model.BeginUndoTransactionIfIdle (juce::String (u8"鼓机模式"));
        _model.SetTrackDrumMode (t, false);
        _model.SetClipDrum (c, false);
        juce::MessageManager::callAsync ([this, t, c, parent]
        {
            OpenPianoRollForClip (t, c, parent);
        });
    };
    cb.on_preview_note_on = [this, track_id] (int pitch, float velocity)
    {
        _audio_engine.PreviewNoteOn (track_id, pitch, velocity);
    };
    cb.on_preview_note_off = [this, track_id] (int pitch)
    {
        _audio_engine.PreviewNoteOff (track_id, pitch);
    };
    cb.on_get_playhead_beats = [this] { return _audio_engine.GetPlayheadBeats(); };
    // 与钢琴窗「播放」按钮完全同一条路径：主时间线片段 = Segment，
    // pattern 内 = Pattern 循环；再按一次 HandlePlayRequest 会自己停播。
    cb.on_toggle_audition = [this] (int t, int c, int parent)
    {
        if (parent > 0)
            HandlePlayRequest (august::AudioEngine::PlayMode::kPattern, t, parent);
        else
            HandlePlayRequest (august::AudioEngine::PlayMode::kSegment, t, c);
    };
    cb.on_is_playing = [this] { return _audio_engine.IsPlaying(); };

    _drum_grid_window = std::make_unique<august::DrumGridWindow> (
        _model, track_id, clip_id, loop_beats, pattern_parent_clip_id, cb);
    DockWindowContent ("drumgrid", juce::String (u8"鼓机网格"), *_drum_grid_window, "center", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("drumgrid");
                           _drum_grid_window.reset();
                       });
}

void MainComponent::OpenPianoRollForClip (int track_id, int clip_id, int pattern_parent_clip_id)
{
    // 打开钢琴窗时把该片段音符上的 pan / 表情搬进曲线（幂等，
    // 已有曲线不动）。这样旧工程的声像能在曲线区显示出来，播放也走同一条通路。
    if (clip_id > 0 && _model.GetClip (clip_id).isValid())
        _model.MigrateNoteParamsToCcCurves (clip_id);

    // （用户："打开钢琴窗时也能按 MIDI 键盘 / 机械键盘试听"）：
    // 试听投递目标跟随当前打开的钢琴窗，而不是"最后点过的轨道头"。
    // 弯音轮 / CC7 / CC10 也用同一个目标轨去改参数。
    _audio_engine.SetMidiInputTargetTrack (track_id);
    _audio_engine.RefreshRecordTargetArmed();

    // 鼓机不再有单独窗口 —— 格子直接画在主界面时间线 lane 上。
    // 双击仍可打开钢琴窗做精细编辑；两种视图共用同一份 Notes。
    if (_tabbed_shell != nullptr)
    {
        _tabbed_shell->closeTab ("drumgrid");
        _tabbed_shell->closeTab ("piano");
    }
    _drum_grid_window.reset();
    _piano_roll_window.reset();

    // 切换窗口时停止上一窗口的试听（只播放目前打开的那个试听）。
    if (_audio_engine.IsAuditioning())
        _audio_engine.StopAudition();

    _piano_roll_pattern_parent_clip_id = pattern_parent_clip_id;

    // pattern 内钢琴窗：传入 pattern 循环长度（超出部分忽略，）。
    double pattern_loop_beats = 0.0;
    if (pattern_parent_clip_id > 0)
        pattern_loop_beats = _model.GetPatternLoopLength (pattern_parent_clip_id);

    auto* content = new august::PianoRollComponent (_model, track_id, clip_id, pattern_loop_beats);
    // 钢琴窗内点击/操作移动播放指针时，同步到引擎与时间线。
    content->OnSeekPlayhead = [this] (double beats)
    {
        _audio_engine.SetPlayheadBeats (beats);
    };
    // 放置音符试听。
    content->OnPreviewNoteOn = [this, track_id] (int pitch, float velocity)
    {
        _audio_engine.PreviewNoteOn (track_id, pitch, velocity);
    };
    content->OnPreviewNoteOff = [this, track_id] (int pitch)
    {
        _audio_engine.PreviewNoteOff (track_id, pitch);
    };
    // （用户："空格和开始键试听不同步，会同时播放"）：
    // 空格与 ▶ 现在都走 HandlePlayRequest 这一条路径，不再用引擎的"片段试听"。
    // 下面这个仍保留（试听在其它地方还有入口），但钢琴窗的播放会先把它停掉。
    content->OnToggleAudition = [this, track_id, clip_id] (int, int)
    {
        _audio_engine.ToggleAudition (track_id, clip_id);
    };
    content->OnStopAudition = [this]
    {
        _audio_engine.StopAudition();
    };
    // （用户要求）：钢琴窗"听全部"打开时，空格 = 从播放头开始播整曲，
    // 于是预览当前片段时能同时听到其它轨道（原来的单独试听方式仍保留）。
    content->OnPlayAllTracks = [this] (int, int clip_id)
    {
        // （用户第 6 项）：把当前片段 id 传下去 —— 听全部仍按这个片段循环。
        HandlePlayRequest (august::AudioEngine::PlayMode::kSong, -1, clip_id, true);
    };
    // 播放按钮（；模式由窗口决定：
    // 主时间线片段 = Segment（只播本片段音符）；pattern 内 = Pattern（循环该 pattern 单位））。
    content->OnPlayClicked = [this] (int t, int c)
    {
        if (_piano_roll_pattern_parent_clip_id > 0)
            HandlePlayRequest (august::AudioEngine::PlayMode::kPattern, t,
                               _piano_roll_pattern_parent_clip_id);
        else
            HandlePlayRequest (august::AudioEngine::PlayMode::kSegment, t, c);
    };
    // 播放头实时跟随（pattern 内钢琴窗指针显示在 pattern 内）。
    content->OnGetPlayheadBeats = [this] { return _audio_engine.GetPlayheadBeats(); };
    // A 模式优先把主界面里选中的自动化片段设为正在编辑的那一条。
    content->OnGetSelectedClipIds = [this] { return _timeline.GetSelectedClipIds(); };
    // （用户要求）：钢琴窗里按上下键 = 切到相邻轨道。
    // **必须异步**：OpenPianoRollForClip 会 reset 掉当前钢琴窗，而本回调是在
    // 钢琴窗自己的 keyPressed 栈里被调用的 —— 同步重建 = 在成员函数里删掉自己
    // （use-after-free，随后 return 就会踩已释放内存）。
    content->OnRequestOpenClip = [this] (int track_id, int clip_id)
    {
        juce::MessageManager::callAsync ([this, track_id, clip_id]
        {
            // （用户："幽灵音符切换要无缝，不重新开窗口"）：
            // 钢琴窗已经开着就**原地**换片段（保留缩放/网格/滚动位置），
            // 只有没开时才新建窗口。
            if (_piano_roll_window != nullptr)
            {
                if (auto* roll = dynamic_cast<august::PianoRollComponent*> (
                        _piano_roll_window->getContentComponent()))
                {
                    roll->SetCurrentClip (track_id, clip_id, 0.0);
                    ActivateToolTabOrWindow ("piano", true);
                    return;
                }
            }
            OpenPianoRollForClip (track_id, clip_id);
        });
    };
    _piano_roll_window = std::make_unique<august::PianoRollWindow> (
        [this]
        {
            if (_audio_engine.IsAuditioning())
                _audio_engine.StopAudition();
            if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("piano");
            _piano_roll_window.reset();
        });
    _piano_roll_window->setContentOwned (content, true);
    DockWindowContent ("piano", juce::String (u8"钢琴窗"), *_piano_roll_window, "center", true, true,
                       [this]
                       {
                           if (_audio_engine.IsAuditioning())
                               _audio_engine.StopAudition();
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("piano");
                           _piano_roll_window.reset();
                       });
}

// 播放按钮：Pattern / Song / Segment 三种模式。
void MainComponent::HandlePlayRequest (august::AudioEngine::PlayMode mode, int track_id, int clip_id,
                                      bool loop_whole)
{
    if (_audio_engine.IsPlaying())
    {
        _audio_engine.SetPlaying (false);
        return;
    }

    _audio_engine.SetPlayMode (mode);
    switch (mode)
    {
        case august::AudioEngine::PlayMode::kPattern:
        {
            // Pattern 模式：循环当前选中的那一个 Pattern。
            // 钢琴窗内：片段属于 pattern 则循环该 pattern，否则把片段本身当 pattern 循环。
            if (_piano_roll_pattern_parent_clip_id > 0)
                _audio_engine.PlayPattern (track_id, _piano_roll_pattern_parent_clip_id);
            else
                _audio_engine.PlayPattern (track_id, clip_id);
            break;
        }
        case august::AudioEngine::PlayMode::kSong:
            // loop_whole + 有效 clip_id = 钢琴窗「听全部」，
            // 所有轨道出声但仍在当前片段区间内循环（用户第 6 项）。
            if (loop_whole && clip_id > 0)
                _audio_engine.PlaySongWithClipLoop (clip_id);
            else
                _audio_engine.PlaySong (loop_whole);
            break;
        case august::AudioEngine::PlayMode::kSegment:
            _audio_engine.PlaySegment (track_id, clip_id);
            break;
    }
}

void MainComponent::OpenNodeGraphPluginEditor (int track_id, august::MixNodeID node_id)
{
    auto* plugin = _audio_engine.GetMixEngine().GetPluginProcessor (node_id);
    if (plugin == nullptr)
        return;

    // 同一节点编辑器已打开：聚焦即可。
    if (_plugin_editor_window != nullptr && _plugin_editor_node_id == node_id)
    {
        _plugin_editor_window->toFront (true);
        return;
    }

    _plugin_editor_window.reset();
    _plugin_editor_track_id = track_id;
    _plugin_editor_node_id = (int) node_id;
    _plugin_editor_window = std::make_unique<PluginEditorWindow> (
        plugin, [this]
        {
            _plugin_editor_window.reset();
            _plugin_editor_track_id = -1;
            _plugin_editor_node_id = -1;
        });
    AttachShortcuts (*_plugin_editor_window);   // 把快捷键监听挂到窗口上
}

void MainComponent::ClosePluginEditorForTrack (int track_id)
{
    if (_plugin_editor_track_id == track_id)
    {
        _plugin_editor_window.reset();
        _plugin_editor_track_id = -1;
        _plugin_editor_node_id = -1;
    }
}

//==========================================================================
// （用户要求“插件库”）：双击插件 -> 加到当前选中轨的节点图。
// 为什么用“当前 MIDI 输入目标轨”作为“当前选中轨”：
// 它已经跟随用户选中的轨道（接的 OnTrackSelected），
// 而且点中一个插件就该装在“你正在弄的那一轨”上。
//==========================================================================
void MainComponent::AddPluginFromLibrary (const juce::String& plugin_path,
                                          const juce::String& plugin_name)
{
    const int track = _audio_engine.GetMidiInputTargetTrack();
    if (track <= 0)
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::InfoIcon, juce::String (u8"先选中一条轨道"),
            juce::String (u8"请先在左侧轨道列表里点一条轨道，再双击插件——插件会加到那一轨的节点图里。"));
        return;
    }

    // 打开（或聚焦）该轨的节点图，然后把插件加进去。
    OpenNodeGraph (track);

    if (_node_graph_editor == nullptr)
        return;   // 窗口没开成（比如正在关）

    // 把**用户点的那个插件名**一起传进去（一个 .vst3 包里可能有几百个）。
    _node_graph_editor->AddPluginByPath (juce::File (plugin_path), plugin_name);
    august::AppLog::Log ("plugin library: add \"" + plugin_name + "\" to track "
                         + juce::String (track));
}

void MainComponent::OpenNodeGraph (int track_id)
{
    //==========================================================================
    // c（用户："点击 pattern 的 R 会打开它"）：pattern 轨道没有自己的
    // 混音图 —— 它本体就是"一个组"。R 打开的是与它关联的那个组的图。
    //==========================================================================
    if ((august::TrackType) (int) _model.GetTrack (track_id).getProperty (kPropTrackType)
        == august::TrackType::kPattern)
    {
        const int group_id = _model.GetPatternGroupIdOfTrack (track_id);
        if (group_id > 0)
            track_id = group_id;
    }

    // 同一轨道编辑器已打开：聚焦即可。
    if (_node_graph_window != nullptr && _node_graph_track_id == track_id)
    {
        ActivateToolTabOrWindow ("nodegraph", false);
        return;
    }

    if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("nodegraph");
    _node_graph_window.reset();
    _node_graph_track_id = track_id;

    auto* content = new august::NodeGraphEditorComponent (_model, _audio_engine, track_id);
    // 记下弱引用（插件库双击时要用它加节点）。
    _node_graph_editor = content;
    content->OnOpenPluginEditor = [this] (int editor_track_id, august::MixNodeID node_id)
    {
        OpenNodeGraphPluginEditor (editor_track_id, node_id);
    };
    //==========================================================================
    // （用户反馈"录制自动化时旋钮一直被自动化片段控制"）：
    // 节点图里的参数旋钮是用户真正拧的地方（插件参数都长在节点上）。
    // · 按下 → 该参数的手动遮挡（自动化让位）；
    // · 松开 → 刷新时间戳（定时器静默 400ms 后交还自动化）；
    // · 值变 → 开着「● 写自动化」时写控制点（与轨道头旋钮同一条录制路径）。
    //==========================================================================
    content->OnParamTouchBegin = [this] (august::MixNodeID node_id, int param_index)
    {
        _audio_engine.SetAutomationOverrideForNodeParam (node_id, param_index);
        _manual_touch_last_ms = (double) juce::Time::getMillisecondCounter();
    };
    content->OnParamTouchEnd = [this] (august::MixNodeID, int)
    {
        _manual_touch_last_ms = (double) juce::Time::getMillisecondCounter();
    };
    content->OnParamEdited = [this] (august::MixNodeID node_id, int param_index)
    {
        const int node_track = _audio_engine.GetTrackOfNode (node_id);
        if (node_track <= 0)
            return;
        double value01 = 0.0;
        if (! _audio_engine.GetNodeParamNormalized ((int) node_id, param_index, value01))
            return;
        const auto target = juce::String ("plugin:") + juce::String (node_track) + ":"
                            + juce::String ((juce::int64) node_id) + ":"
                            + juce::String (param_index);
        WriteAutomationFromManualEdit (target, juce::jlimit (0.0, 1.0, value01));
    };
    // env 节点双击/右键打开包络编辑器。
    content->OnOpenEnvEditor = [this] (int editor_track_id, august::MixNodeID node_id)
    {
        OpenEnvEditor (editor_track_id, node_id);
    };
    // 广播检查器"定位到源"：源在另一轨道时切换到该轨道的节点图窗口。
    // （**崩溃修复**）：这里必须**延迟**切换窗口。
    // 这个回调是在 NodeGraphEditorComponent 自己的成员函数里被调用的，
    // 而 OpenNodeGraph 会 `_node_graph_window.reset()` —— 同步执行就等于
    // "在自己的回调里把正在调用自己的组件 delete 掉"，回调返回后访问
    // 已释放内存。推到消息队列下一拍，调用栈已经展开、旧窗口可安全析构。
    // （与钢琴窗 OnRequestOpenClip 是同一个手法。）
    content->OnLocateSourceTrack =
        [safe = juce::Component::SafePointer<MainComponent> (this)] (int source_track_id)
    {
        juce::MessageManager::callAsync ([safe, source_track_id]
        {
            if (auto* self = safe.getComponent())
                self->OpenNodeGraph (source_track_id);
        });
    };
    // 右键菜单「工具」里的编组 / 宏，以及分割线之上的「总览」。
    content->OnOpenGroupManager = [this] { OpenGroupManager(); };
    content->OnOpenMacros = [this] { OpenMacros(); };
    content->OnOpenOverview = [this] { OpenMixerOverview(); };
    // 节点图里打开的内置乐器 / SF2 预置浏览器也进标签页（由主窗口托管窗口壳）。
    content->OnDockOwnedWindow = [this] (const juce::String& type, const juce::String& title,
                                         std::unique_ptr<juce::DocumentWindow> window,
                                         const juce::String& home, bool stretch)
    {
        DockOwnedWindow (type, title, std::move (window), home, stretch);
    };
    _node_graph_window = std::make_unique<august::NodeGraphWindow> (
        [this]
        {
            _node_graph_editor = nullptr;   // 窗口没了，弱引用同步清掉
            if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("nodegraph");
            _node_graph_window.reset();
            _node_graph_track_id = -1;
        });
    _node_graph_window->setContentOwned (content, true);
    DockWindowContent ("nodegraph", juce::String (u8"混音节点图"), *_node_graph_window, "bottom", false, true,
                       [this]
                       {
                           _node_graph_editor = nullptr;
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("nodegraph");
                           _node_graph_window.reset();
                           _node_graph_track_id = -1;
                       });
}

//==============================================================================
// 大混音界面（单例窗口；再点一次 = 聚焦/收起）。
//==============================================================================
void MainComponent::OpenMixerOverview()
{
    if (_mixer_overview_window != nullptr)
    {
        ActivateToolTabOrWindow ("mixer_overview", true);
        return;
    }

    _mixer_overview_window = std::make_unique<august::MixerOverviewWindow> (
        _model, [this] (int owner_id) { OpenNodeGraph (owner_id); },
        // （用户："混音台里可以右键打开那个插件界面"）：
        // 有插件就开插件编辑器；vol/pan/收发器这类内置节点没有 UI ——
        // 退回它所属图的节点图，别让右键"点了没反应"。
        [this] (int owner_id, august::MixNodeID node_id)
        {
            if (_audio_engine.GetMixEngine().GetPluginProcessor (node_id) != nullptr)
                OpenNodeGraphPluginEditor (owner_id, node_id);
            else
                OpenNodeGraph (owner_id);
        },
        // 在总览里直接改图后立刻同步引擎（增删/移动/连线/路由）。
        [this] (int owner_id) { _audio_engine.SyncTrackToMixGraph (owner_id); },
        // 路由页复用 R 编辑器本体，需要引擎（打开插件界面/电平）。
        &_audio_engine);
    DockWindowContent ("mixer_overview", juce::String (u8"混音总览"), *_mixer_overview_window, "bottom", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("mixer_overview");
                           _mixer_overview_window.reset();
                       });
}

//==============================================================================
// 宏窗口。单例复用（与其它工具窗同款），关闭只隐藏。
// 宏数据改了会调 RebuildPlaybackSnapshot 重新编译音频线程用的扁平求值程序。
//==============================================================================
void MainComponent::OpenMacros()
{
    if (_macro_window != nullptr)
    {
        _macro_window->getContent().RefreshNow();
        ActivateToolTabOrWindow ("macro", true);
        return;
    }

    _macro_window = std::make_unique<august::MacroWindow> (
        _model, _audio_engine, [this] { /* 快照已由窗口内部重建 */ });
    DockWindowContent ("macro", juce::String (u8"宏"), *_macro_window, "bottom", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("macro");
                           _macro_window.reset();
                       });
}

//==============================================================================
// （用户 P0-5）：操作清单面板。
// 窗口里显示两路合并的数据：磁盘上的历史（跨重启）+ 本会话内存里更新的条目。
//==============================================================================
//==============================================================================
// MCP 对本机其它 agent 开放。
// 给两条路：
// ① stdio（各主流 MCP 客户端都支持）：直接复制配置；
// ② TCP（连当前正在跑的工程，可同时最多 4 个 agent）：
// 点一下开启，只绑 127.0.0.1，不暴露到局域网。
//==============================================================================
void MainComponent::OpenMcpAccess()
{
    const bool enabled = august::GetMcpEnabledSetting();
    const int port = august::GetMcpPortSetting();

    juce::String body;
    body << juce::String (u8"MCP \u670d\u52a1\u72b6\u6001\uff1a")
         << (enabled ? juce::String (u8"\u5df2\u542f\u52a8") : juce::String (u8"\u672a\u542f\u52a8"))
         << juce::String (u8"  \u00b7  TCP 127.0.0.1:") << juce::String (port)
         << juce::String (u8"\n\n")
         << juce::String (u8"stdio \u914d\u7f6e\uff08\u590d\u5236\u5230 Claude Desktop / Cursor / \u5176\u5b83 MCP \u5ba2\u6237\u7aef\uff09\uff1a\n")
         << MakeMcpClientConfig()
         << juce::String (u8"\n\u8bf4\u660e\uff1a\u672c\u673a\u5176\u5b83 agent \u901a\u8fc7\u4e0a\u9762\u7684 command/args \u542f\u52a8\u72ec\u7acb August \u8fdb\u7a0b\uff1b")
         << juce::String (u8"\u8981\u63a7\u5236\u201c\u5f53\u524d\u6b63\u6253\u5f00\u7684\u5de5\u7a0b\u201d\uff0c\u8bf7\u70b9\u4e0b\u65b9\u6309\u94ae\u542f\u52a8 TCP \u670d\u52a1\u540e\uff0c")
         << juce::String (u8"\u8ba9 agent \u8fde 127.0.0.1:") << juce::String (port) << juce::String (u8" \u5373\u53ef\u3002");

    auto* window = new juce::AlertWindow (juce::String (u8"MCP \u63a5\u5165\uff08\u672c\u673a agent\uff09"),
                                          body, juce::MessageBoxIconType::InfoIcon);
    window->addTextEditor ("config", juce::String(), juce::String());
    if (auto* editor = window->getTextEditor ("config"))
    {
        editor->setText (MakeMcpClientConfig(), false);
        editor->setMultiLine (true, false);
        editor->setReadOnly (true);
    }
    window->addButton (enabled ? juce::String (u8"\u505c\u6b62 TCP \u670d\u52a1")
                               : juce::String (u8"\u542f\u52a8 TCP \u670d\u52a1"), 1,
                      juce::KeyPress (juce::KeyPress::F4Key));
    window->addButton (juce::String (u8"\u590d\u5236\u914d\u7f6e"), 2,
                      juce::KeyPress (juce::KeyPress::F2Key));
    window->addButton (juce::String (u8"\u4f7f\u7528\u8bf4\u660e"), 3,
                      juce::KeyPress (juce::KeyPress::F3Key));
    window->addButton (juce::String (u8"\u5173\u95ed"), 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::Component::SafePointer<MainComponent> safe (this);
    window->enterModalState (true, juce::ModalCallbackFunction::create ([safe, window] (int result)
    {
        if (result == 1 && safe != nullptr)
        {
            const bool now = ! august::GetMcpEnabledSetting();
            august::SetMcpEnabledSetting (now);
            safe->RefreshMcpTcpService();
            safe->ShowToast (now ? juce::String (u8"MCP TCP \u670d\u52a1\u5df2\u542f\u52a8")
                                 : juce::String (u8"MCP TCP \u670d\u52a1\u5df2\u505c\u6b62"));
        }
        else if (result == 2)
            juce::SystemClipboard::copyTextToClipboard (window->getTextEditor ("config")->getText());
        else if (result == 3 && safe != nullptr)
            safe->OpenMcpManual();
        delete window;
    }));
}

//==============================================================================
// （用户 #11）：快捷键自定义。
//==============================================================================
void MainComponent::OpenShortcutSettings()
{
    if (_shortcut_window != nullptr)
    {
        ActivateToolTabOrWindow ("shortcuts", true);
        return;
    }
    _shortcut_window = std::make_unique<august::ShortcutSettingsWindow> ([this]
    {
        juce::Component::SafePointer<MainComponent> safe (this);
        juce::MessageManager::callAsync ([safe]
        {
            if (safe != nullptr)
            {
                if (safe->_tabbed_shell != nullptr) safe->_tabbed_shell->closeTab ("shortcuts");
                safe->_shortcut_window.reset();
            }
        });
    });
    DockWindowContent ("shortcuts", juce::String (u8"快捷键设置"), *_shortcut_window, "right", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("shortcuts");
                           _shortcut_window.reset();
                       });
}

bool MainComponent::HandleConfiguredShortcut (const juce::KeyPress& key)
{
    auto run_action = [this] (const juce::String& action) -> bool
    {
        if (action == "play")
        {
            const bool was_playing = _audio_engine.IsPlaying();
            if (_audio_engine.IsAuditioning())
                _audio_engine.StopAudition();
            const bool will_play = ! was_playing;
            if (will_play) _audio_engine.ClearFocusMode();
            _audio_engine.SetPlaying (will_play);
        }
        else if (action == "manual") OpenManual();
        else if (action == "minimap") { ToggleTimelineMinimap(); }
        else if (action == "bounce") BounceSelectedClipToTrack();
        else if (action == "render_loop") RenderLoopToNewTrack();
        else if (action == "maximize_tab")
        {
            if (_tabbed_shell != nullptr)
            {
                const auto type = _tabbed_shell->getActiveTabType();
                if (type.isNotEmpty())
                    _tabbed_shell->toggleTabMaximized (type);
            }
        }
        else if (action == "maximize_browser")
        {
            if (_tabbed_shell != nullptr)
            {
                const auto browser = _tabbed_shell->getActiveBrowserId();
                const bool already = _tabbed_shell->getBrowserFullscreenId() == browser;
                _tabbed_shell->setBrowserFullscreen (browser, ! already);
            }
        }
        else if (action == "export_stems") ExportProjectStems();
        else if (action == "history") OpenOperationLog();
        else if (action == "macros") OpenMacros();
        else if (action == "waveform") ShowWaveformWindow();
        else if (action == "ai_chat") OpenAiChat();
        else if (action == "files") OpenFileBrowser();
        else if (action == "plugins") OpenPluginLibrary();
        else if (action == "settings") OpenSettings();
        else if (action == "cut_tool")
        {
            const bool now = ! _timeline.IsClipCutMode();
            _timeline.SetClipCutMode (now);
            _transport_bar.SetClipCutToggleState (now);
            ShowToast (now ? juce::String (u8"切割工具") : juce::String (u8"选择工具"));
        }
        else if (action == "metronome")
        {
            const bool now = ! _audio_engine.IsMetronomeEnabled();
            _audio_engine.SetMetronomeEnabled (now);
            _transport_bar.SetMetronomeToggleState (now);
            ShowToast (now ? juce::String (u8"节拍器：开") : juce::String (u8"节拍器：关"));
        }
        else return false;
        return true;
    };

    // 动作表来自 ShortcutActions.h；**默认键也在这里生效**
    //（旧实现只检查用户覆盖，没改过的动作按默认键没反应）。
    for (const auto& info : august::GetShortcutActions())
    {
        const juce::String action (info.key);
        auto desc = august::GetShortcutOverride (action);
        if (desc.isEmpty())
            desc = juce::String (info.default_key);
        if (desc.isEmpty())
            continue;
        const auto configured = juce::KeyPress::createFromDescription (desc);
        if (configured.getKeyCode() != 0 && key == configured)
            return run_action (action);
    }
    return false;
}

//==============================================================================
// （用户 #12）：渲染到新轨（bounce in place）。
// 把当前选中片段的 [起点, 终点) 离线渲染成 WAV，然后新建一条音频轨放进去。
// 渲染范围只放在引擎的一次性标志里，**不改循环区/不写模型状态**；
// 整个过程是一次撤销事务，Ctrl+Z 一步回退。
//==============================================================================
void MainComponent::BounceSelectedClipToTrack()
{
    const auto selected = _timeline.GetSelectedClipIds();
    if (selected.empty())
    {
        ShowToast (juce::String (u8"先选中一个片段再渲染"));
        return;
    }

    int chosen = 0;
    for (int id : selected)
        if (_model.IsAudioClip (id) || _model.IsMIDIClip (id)
            || _model.IsPatternClip (id) || _model.IsDrumClip (id))
        {
            chosen = id;
            break;
        }
    if (chosen <= 0)
    {
        ShowToast (juce::String (u8"选中的片段没有可渲染的声音"));
        return;
    }

    const auto clip = _model.GetClip (chosen);
    if (! clip.isValid())
        return;
    const double start = (double) clip.getProperty (juce::Identifier ("startBeat"), 0.0);
    const double len = juce::jmax (0.05,
        (double) clip.getProperty (juce::Identifier ("lengthBeats"), 0.0));
    const double end = start + len;

    auto dir = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                   .getChildFile ("August").getChildFile ("bounces");
    dir.createDirectory();
    const auto file = dir.getChildFile ("bounce-" + juce::String (chosen) + "-"
                                        + juce::String (juce::Time::currentTimeMillis()) + ".wav");
    file.deleteFile();

    _audio_engine.SetRenderRangeBeats (start, end);
    const auto error = _audio_engine.RenderProjectToFile (file);
    _audio_engine.SetRenderRangeBeats (-1.0, -1.0);   // 一次性的，必须清掉
    if (error.isNotEmpty() || ! file.existsAsFile())
    {
        ShowToast (juce::String (u8"渲染失败：") + error);
        return;
    }

    // （测评报告：渲染片段长度判定）：新片段长度必须按**实际写出的音频
    // 时长**（含尾音）用速度曲线折算成拍，不能只写原片段拍数 —— 否则渲染出
    // 来的 WAV 比模型长度长，画面后半段点不到/拖不动/切不开。
    double file_seconds = 0.0;
    {
        juce::AudioFormatManager fmt;
        fmt.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (fmt.createReaderFor (file));
        if (reader != nullptr && reader->sampleRate > 0.0)
            file_seconds = (double) reader->lengthInSamples / reader->sampleRate;
    }
    const double clip_beats = file_seconds > 0.0
                                  ? juce::jmax (len, _model.BeatsForSecondsAtBeat (start, file_seconds))
                                  : len;

    _model.BeginUndoTransaction (juce::String (u8"渲染到新轨"));
    const int new_track = _model.AddTrack (august::TrackType::kAudio);
    if (new_track <= 0)
    {
        ShowToast (juce::String (u8"新建音轨失败"));
        return;
    }
    _model.SetTrackName (new_track, juce::String (u8"渲染 · 片段 ")
                         + juce::String (chosen));

    const int new_clip = _model.AddAudioClip (new_track, start, clip_beats, file.getFullPathName());
    if (new_clip <= 0 || _audio_engine.LoadAudioClip (new_clip, file.getFullPathName()) < 0.0)
    {
        ShowToast (juce::String (u8"新轨片段解码失败"));
        return;
    }
    ShowToast (juce::String (u8"已渲染到新轨：") + juce::String (clip_beats, 2) + juce::String (u8" 拍"));
}

//==============================================================================
// （用户："增加渲染功能，可以直接在内部渲染目前循环片段的部分，
// 放到一个新的 audio 轨上；只渲染循环片段不代表音频末尾就到那，因为可能有混响"）：
// 离线渲染 [循环起点, 循环终点) 到 WAV（引擎本身会在内容结束后继续渲染直到
// 声音消失，所以混响/延迟尾巴自然保留），再新建一条音频轨放进去；新片段长度
// 按**实际写出的文件时长**换算，不能只写循环本身的拍数，否则尾巴被切掉。
//==============================================================================
void MainComponent::RenderLoopToNewTrack()
{
    double loop_start = -1.0, loop_end = -1.0;
    if (_model.HasUserLoopRegion())
    {
        const auto region = _model.GetUserLoopRegion();
        loop_start = region.first;
        loop_end = region.second;
    }
    else if (_audio_engine.IsLoopRegionEnabled())
    {
        loop_start = _audio_engine.GetLoopRegionStart();
        loop_end = _audio_engine.GetLoopRegionEnd();
    }
    if (! (loop_end > loop_start) || loop_start < 0.0)
    {
        ShowToast (juce::String (u8"先在时间线上拖出循环选区，再渲染循环片段"));
        return;
    }

    auto dir = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                   .getChildFile ("August").getChildFile ("bounces");
    dir.createDirectory();
    const auto file = dir.getChildFile ("loop-" + juce::String (juce::Time::currentTimeMillis())
                                        + ".wav");
    file.deleteFile();

    _audio_engine.SetRenderRangeBeats (loop_start, loop_end);
    const auto error = _audio_engine.RenderProjectToFile (file);
    _audio_engine.SetRenderRangeBeats (-1.0, -1.0);   // 一次性的，必须清掉
    if (error.isNotEmpty() || ! file.existsAsFile())
    {
        ShowToast (juce::String (u8"渲染失败：") + error);
        return;
    }

    // 读回真实写出的音频长度（含尾音）。
    double file_seconds = 0.0;
    {
        juce::AudioFormatManager fmt;
        fmt.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (fmt.createReaderFor (file));
        if (reader != nullptr && reader->sampleRate > 0.0)
            file_seconds = (double) reader->lengthInSamples / reader->sampleRate;
    }
    // 按循环起点所在速度曲线折算（有 BPM 标记/自动化时不能拿根 BPM 乘），
    // 并且长度就是"实际写出的文件时长"（循环 + 尾音），与画面宽度/命中同源。
    const double loop_beats = loop_end - loop_start;
    const double clip_beats = juce::jmax (loop_beats,
                                           _model.BeatsForSecondsAtBeat (loop_start, file_seconds));
    const double tail_beats = juce::jmax (0.0, clip_beats - loop_beats);

    _model.BeginUndoTransaction (juce::String (u8"渲染循环片段到新轨"));
    const int new_track = _model.AddTrack (august::TrackType::kAudio);
    if (new_track <= 0)
    {
        ShowToast (juce::String (u8"新建音轨失败"));
        return;
    }
    _model.SetTrackName (new_track, juce::String (u8"渲染 · 循环片段"));
    const int new_clip = _model.AddAudioClip (new_track, loop_start, clip_beats,
                                              file.getFullPathName());
    if (new_clip <= 0 || _audio_engine.LoadAudioClip (new_clip, file.getFullPathName()) < 0.0)
    {
        ShowToast (juce::String (u8"新轨片段解码失败"));
        return;
    }
    ShowToast (juce::String (u8"已渲染循环片段到新轨")
               + (tail_beats > 0.01 ? juce::String (u8"（含 ")
                                          + juce::String (tail_beats, 2)
                                          + juce::String (u8" 拍尾音）")
                                    : juce::String()));
}

void MainComponent::OpenOperationLog()
{
    if (_history_window != nullptr)
    {
        ActivateToolTabOrWindow ("history", true);
        return;
    }

    std::vector<august::OperationLogEntry> live;
    live.reserve (_model.GetOperationLog().size());
    for (const auto& entry : _model.GetOperationLog())
        live.push_back ({ entry.ms, entry.text });

    _history_window = std::make_unique<august::HistoryPanelWindow> (
        _current_project_file, live,
        // 回调来自窗口内部的按钮/关闭键 —— **必须异步销毁宿主侧对象**，
        // 否则在它自己的回调栈里 delete 自己（UAF）。
        [this]
        {
            juce::Component::SafePointer<MainComponent> safe (this);
            juce::MessageManager::callAsync ([safe]
            {
                if (safe != nullptr)
                {
                    if (safe->_tabbed_shell != nullptr) safe->_tabbed_shell->closeTab ("history");
                    safe->_history_window.reset();
                }
            });
        });
    DockWindowContent ("history", juce::String (u8"操作清单"), *_history_window, "right", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("history");
                           _history_window.reset();
                       });
}

void MainComponent::OpenGroupManager(){
    if (_group_manager_window != nullptr)
    {
        ActivateToolTabOrWindow ("group", true);
        return;
    }

    _group_manager_window = std::make_unique<august::GroupManagerWindow> (
        _model, [this]
        {
            if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("group");
            _group_manager_window.reset();
        });
    auto* content = dynamic_cast<august::GroupManagerWindow*> (_group_manager_window.get());
    if (content != nullptr)
    {
        content->OnOpenGroupMix = [this] (int group_track_id)
        {
            OpenNodeGraph (group_track_id);
        };
        // （用户要求）："主组→普通组"的按钮从轨道栏工具条搬到了组管理器。
        // 实现在 TrackListComponent（那里有本地属性名与行重建），这里转发过去。
        content->OnConvertMasterToGroup = [this]
        {
            _track_list.ConvertMasterBusToGroup();
        };
    }
    DockWindowContent ("group", juce::String (u8"编组"), *_group_manager_window, "bottom", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("group");
                           _group_manager_window.reset();
                       });
}

//==============================================================================
// （MCP P4）：按设置启停本机 TCP 服务。
// 设计取舍：
// · 只在**设置里显式打开**时才监听（默认关，避免"任何进程都能改你的工程"）；
// · 只绑 127.0.0.1；
// · 同一个 McpServer 复用给所有连接（工具注册一次）；
// · 这个会话**禁止 project_load** —— 换工程会把界面里的引用全打乱，
// 在运行中的宿主上必须走界面（McpSession::SetAllowProjectLoad(false)）。
void MainComponent::RefreshMcpTcpService()
{
    const bool want = august::GetMcpEnabledSetting();
    const int port = august::GetMcpPortSetting();

    if (! want)
    {
        if (_mcp_tcp != nullptr)
        {
            _mcp_tcp->Stop();
            _mcp_tcp.reset();
        }
        _mcp_server.reset();
        _mcp_session.reset();
        return;
    }

    if (_mcp_tcp != nullptr && _mcp_tcp->IsRunning() && _mcp_tcp->GetPort() == port)
        return;   // 已经是想要的状态

    if (_mcp_tcp != nullptr)
    {
        _mcp_tcp->Stop();
        _mcp_tcp.reset();
    }

    if (_mcp_server == nullptr)
    {
        _mcp_session = std::make_unique<mcp::McpSession> (_model, &_audio_engine);
        _mcp_session->SetAllowProjectLoad (false);   // 见上面的说明
        _mcp_session->SetProjectPath (_current_project_file);
        _mcp_server = std::make_unique<mcp::McpServer> (*_mcp_session);
        _mcp_server->RegisterBuiltinTools();
    }
    else
    {
        _mcp_session->SetProjectPath (_current_project_file);
    }

    _mcp_tcp = std::make_unique<mcp::McpTcpServer> (*_mcp_server, port);
    if (! _mcp_tcp->Start())
    {
        const auto error = _mcp_tcp->GetLastError();
        august::AppLog::Log ("mcp-tcp: start failed: " + error);
        _mcp_tcp.reset();
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::WarningIcon,
            juce::String (u8"MCP 服务启动失败"), error);
        return;
    }

    august::AppLog::Log ("mcp-tcp: serving live session on 127.0.0.1:"
                         + juce::String (port));
}

//==============================================================================
// 设置 →「布局」两项动作（与菜单「恢复默认布局」共用）。
//==============================================================================
void MainComponent::ApplyToolBrowserHome (const juce::String& type, const juce::String& home)
{
    august::SetToolBrowserHomeSetting (type, home);
    if (_tabbed_shell == nullptr)
        return;
    _tabbed_shell->forgetSavedTabHome (type);
    // 「独立窗口」也是一个归属。开着的标签页立刻切出去 / 切回来；
    // 没开的只记住默认位置，下次打开时由 DockWindowContent 统一生效。
    if (home == "float")
    {
        if (_tabbed_shell->hasTab (type))
            DetachToolToStandalone (type);
        return;
    }
    DockExistingTool (type, home);
}

//==============================================================================
// 浏览器布局 —— 工具实际归属解析 / 一键预设 / 命名布局方案。
//==============================================================================
juce::String MainComponent::ResolveToolBrowserHome (const juce::String& type,
                                                    const juce::String& default_home) const
{
    const auto raw = august::GetToolBrowserHomeSetting (type, default_home);
    if (raw == "float")
        return raw;
    if (_tabbed_shell != nullptr && _tabbed_shell->hasBrowser (raw))
        return raw;
    // 记忆里的区域被删了：退回这个工具的出厂默认区域；出厂区域也不在就回中央。
    if (_tabbed_shell != nullptr && _tabbed_shell->hasBrowser (default_home))
        return default_home;
    if (_tabbed_shell != nullptr && _tabbed_shell->hasBrowser ("center"))
        return "center";
    return default_home;
}

juce::String MainComponent::DebugResolveToolBrowserHome (const juce::String& type)
{
    return ResolveToolBrowserHome (type, ToolDefaultHome (type));
}

void MainComponent::ApplyLayoutPreset (const juce::String& preset_id)
{
    if (_tabbed_shell == nullptr)
        return;
    _tabbed_shell->applyBrowserPreset (preset_id);
    // 区域结构换了之后，把仍开着的标签按各自的工具归属放回对应区域
    //（例如从「仅中央」切回「默认四区」：文件浏览器回左侧、设置回右侧）。
    int n = 0;
    const auto* defs = ToolHomeDefs (n);
    for (int i = 0; i < n; ++i)
    {
        const juce::String type (defs[i].type);
        if (! _tabbed_shell->hasTab (type))
            continue;
        const auto raw = august::GetToolBrowserHomeSetting (type, juce::String (defs[i].default_home));
        if (raw == "float")
            continue;
        const auto home = ResolveToolBrowserHome (type, juce::String (defs[i].default_home));
        if (home == "float" || home.isEmpty())
            continue;
        if (_tabbed_shell->getTabBrowser (type) != home)
            _tabbed_shell->moveTabToBrowser (type, home);
    }
    if (_tabbed_shell->hasTab ("settings"))
    {
        const auto b = _tabbed_shell->getTabBrowser ("settings");
        if (b.isNotEmpty() && b != "float")
            _tabbed_shell->ensureBrowserMinWidth (b, 380);
    }
    if (auto* sw = dynamic_cast<august::SettingsWindow*> (_settings_window.get()))
        sw->RefreshFromEngine();
}

void MainComponent::SaveLayoutScheme (const juce::String& name_in)
{
    const auto name = name_in.trim();
    if (name.isEmpty() || _tabbed_shell == nullptr)
        return;
    auto arr = ReadLayoutSchemes();
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty ("name", name);
    obj->setProperty ("layout", _tabbed_shell->saveLayoutState());
    juce::DynamicObject::Ptr homes = new juce::DynamicObject();
    int n = 0;
    const auto* defs = ToolHomeDefs (n);
    for (int i = 0; i < n; ++i)
    {
        const juce::String type (defs[i].type);
        homes->setProperty (type, august::GetToolBrowserHomeSetting (type, juce::String (defs[i].default_home)));
    }
    obj->setProperty ("homes", juce::var (homes.get()));
    bool replaced = false;
    for (int i = arr.size() - 1; i >= 0; --i)
        if (auto* o = arr[i].getDynamicObject(); o != nullptr && o->getProperty ("name").toString() == name)
        {
            arr.set (i, juce::var (obj.get()));
            replaced = true;
            break;
        }
    if (! replaced)
        arr.add (juce::var (obj.get()));
    WriteLayoutSchemes (arr);
}

void MainComponent::ApplyLayoutScheme (const juce::String& name)
{
    if (_tabbed_shell == nullptr)
        return;
    for (const auto& v : ReadLayoutSchemes())
    {
        auto* o = v.getDynamicObject();
        if (o == nullptr || o->getProperty ("name").toString() != name)
            continue;
        const auto layout = o->getProperty ("layout").toString();
        auto* homes = o->getProperty ("homes").getDynamicObject();
        int n = 0;
        const auto* defs = ToolHomeDefs (n);
        // ① 先写回工具默认位置（只写设置，不逐个搬窗口，下面统一按方案搬）。
        for (int i = 0; i < n; ++i)
        {
            const juce::String type (defs[i].type);
            juce::String home (defs[i].default_home);
            if (homes != nullptr && homes->hasProperty (type))
            {
                const auto vh = homes->getProperty (type).toString();
                if (vh.isNotEmpty())
                    home = vh;
            }
            august::SetToolBrowserHomeSetting (type, home);
        }
        // ② 恢复区域结构、比例，以及方案记录下来的打开标签位置。
        _tabbed_shell->restoreLayoutState (layout);
        // ③ 独立窗口 ↔ 标签页与本方案一致：方案里是独立窗口的就切出去，
        // 方案里不是独立窗口但当前是独立窗的就收回来。
        for (int i = 0; i < n; ++i)
        {
            const juce::String type (defs[i].type);
            const auto home = ResolveToolBrowserHome (type, juce::String (defs[i].default_home));
            if (home == "float")
            {
                if (_tabbed_shell->hasTab (type))
                    DetachToolToStandalone (type);
            }
            else if (! _tabbed_shell->hasTab (type))
            {
                DockExistingTool (type, home);
            }
        }
        if (_tabbed_shell->hasTab ("settings"))
        {
            const auto b = _tabbed_shell->getTabBrowser ("settings");
            if (b.isNotEmpty() && b != "float")
                _tabbed_shell->ensureBrowserMinWidth (b, 380);
        }
        if (auto* sw = dynamic_cast<august::SettingsWindow*> (_settings_window.get()))
            sw->RefreshFromEngine();
        return;
    }
}

//==============================================================================
// （用户："每个工程的浏览器状态也要保存"）：
// 每个工程各自记住一套浏览器状态：
// · 标签页/浏览器区域布局（saveLayoutState：区域结构、比例、标签落位、全屏、优先级）；
// · 文件浏览器当前目录（下次打开这个工程还停在原来那个素材目录）。
// 存在 AppSettings 的 ui_project_browser_states（JSON：工程路径 → {layout, files_dir}），
// 不往工程文件里塞 UI 字段（工程 JSON 保持纯粹、老工程完全兼容）。
//==============================================================================
juce::String MainComponent::GetProjectBrowserStateStoreKey() const
{
    const auto p = _current_project_file.getFullPathName();
    return p.isEmpty() ? juce::String ("__untitled__") : p.toLowerCase();
}

void MainComponent::SaveBrowserStateForCurrentProject()
{
    if (_tabbed_shell == nullptr)
        return;
    auto& s = august::GetAppSettings();
    auto parsed = juce::JSON::parse (s.getValue ("ui_project_browser_states", juce::String ("{}")));
    juce::DynamicObject::Ptr root = parsed.getDynamicObject();
    if (root == nullptr)
        root = new juce::DynamicObject();
    const auto key = GetProjectBrowserStateStoreKey();
    juce::DynamicObject::Ptr entry = root->getProperty (key).getDynamicObject();
    if (entry == nullptr)
        entry = new juce::DynamicObject();
    entry->setProperty ("layout", _tabbed_shell->saveLayoutState());
    if (auto* fb = dynamic_cast<august::FileBrowserWindow*> (_file_browser_window.get()))
        entry->setProperty ("files_dir", fb->GetCurrentFolder().getFullPathName());
    else if (! entry->hasProperty ("files_dir"))
        entry->setProperty ("files_dir", juce::String());
    root->setProperty (key, juce::var (entry.get()));
    s.setValue ("ui_project_browser_states", juce::JSON::toString (juce::var (root.get()), false));
    s.saveIfNeeded();
}

void MainComponent::RestoreBrowserStateForCurrentProject()
{
    if (_tabbed_shell == nullptr)
        return;
    auto& s = august::GetAppSettings();
    auto parsed = juce::JSON::parse (s.getValue ("ui_project_browser_states", juce::String ("{}")));
    auto* root = parsed.getDynamicObject();
    if (root == nullptr)
        return;
    auto* entry = root->getProperty (GetProjectBrowserStateStoreKey()).getDynamicObject();
    if (entry == nullptr)
        return;   // 这个工程没存过浏览器状态：保持当前布局
    const auto layout = entry->getProperty ("layout").toString();
    if (layout.isNotEmpty())
        _tabbed_shell->restoreLayoutState (layout);
    const auto dir = entry->getProperty ("files_dir").toString();
    if (dir.isNotEmpty())
        if (auto* fb = dynamic_cast<august::FileBrowserWindow*> (_file_browser_window.get()))
            fb->RestoreDirectoryState (juce::File (dir));
}

void MainComponent::ResetBrowserLayout()
{
    august::ClearToolBrowserHomeSettings();
    auto& s = august::GetAppSettings();
    s.setValue ("ui_tabbed_layout", juce::String());
    s.saveIfNeeded();
    if (_tabbed_shell == nullptr)
        return;
    _tabbed_shell->resetLayoutToDefault();
    int n = 0;
    const auto* defs = ToolHomeDefs (n);
    for (int i = 0; i < n; ++i)
    {
        // 设为独立窗口的工具也一并收回默认浏览器。
        if (_tabbed_shell->hasTab (defs[i].type))
            _tabbed_shell->moveTabToBrowser (defs[i].type, defs[i].default_home);
        else
            DockExistingTool (defs[i].type, defs[i].default_home);
    }
    // 恢复默认后设置窗口若正开着，仍要保证它的六个栏目放得下。
    if (_tabbed_shell->hasTab ("settings"))
    {
        auto browser = _tabbed_shell->getTabBrowser ("settings");
        if (browser.isEmpty())
            browser = "right";
        _tabbed_shell->ensureBrowserMinWidth (browser, 380);
    }
    // 菜单里点「恢复默认布局」时设置页若开着，下拉框也要同步回默认。
    if (auto* sw = dynamic_cast<august::SettingsWindow*> (_settings_window.get()))
        sw->RefreshFromEngine();
}

//==============================================================================
// （用户要求）：**设置窗口**（"常规" / "MIDI 设备" 两栏目）。
// 窗口单例：已开着就刷新设备列表并置前（用户可能刚插上键盘）。
void MainComponent::OpenSettings()
{
    if (_settings_window != nullptr)
    {
        if (auto* settings = dynamic_cast<august::SettingsWindow*> (_settings_window.get()))
            settings->RefreshFromEngine();
        ActivateToolTabOrWindow ("settings", true);
        if (_tabbed_shell != nullptr && _tabbed_shell->hasTab ("settings"))
        {
            // 设置页栏目多，所在侧栏太窄时先恢复到能放下全部栏目的宽度。
            auto browser = _tabbed_shell->getTabBrowser ("settings");
            if (browser.isEmpty())
                browser = ResolveToolBrowserHome ("settings", "right");
            if (browser != "float")
                _tabbed_shell->ensureBrowserMinWidth (browser, 380);
        }
        return;
    }

    // 把"复制配置"与"打开使用说明"交给设置窗口里的两个按钮。
    // （这两件事需要当前工程路径 / exe 位置，只有主窗口知道，所以用回调供给。）
    // 再加一组「布局」回调（区域横纵 + 工具默认归属 + 恢复默认布局）。
    august::BrowserLayoutCallbacks layout_cb;
    layout_cb.list_browsers = [this] () -> std::vector<august::BrowserLayoutInfo>
    {
        std::vector<august::BrowserLayoutInfo> out;
        if (_tabbed_shell == nullptr)
            return out;
        for (const auto& bi : _tabbed_shell->getBrowserInfos())
        {
            august::BrowserLayoutInfo info;
            info.id = bi.id;
            info.title = bi.title;
            info.dock = bi.dock;
            info.horizontal = bi.horizontal;
            info.can_delete = (bi.id != "center" && bi.dock != "center");
            out.push_back (std::move (info));
        }
        return out;
    };
    layout_cb.set_browser_horizontal = [this] (const juce::String& id, bool horizontal)
    {
        if (_tabbed_shell != nullptr)
            _tabbed_shell->setBrowserHorizontal (id, horizontal);
    };
    layout_cb.add_browser = [this] (const juce::String& title, const juce::String& dock,
                                    bool horizontal) -> juce::String
    {
        return _tabbed_shell != nullptr ? _tabbed_shell->addBrowser (title, dock, horizontal)
                                        : juce::String();
    };
    layout_cb.remove_browser = [this] (const juce::String& id)
    {
        if (_tabbed_shell != nullptr)
            _tabbed_shell->removeBrowser (id);
    };
    layout_cb.rename_browser = [this] (const juce::String& id, const juce::String& title)
    {
        if (_tabbed_shell != nullptr)
            _tabbed_shell->renameBrowser (id, title);
    };
    layout_cb.set_browser_dock = [this] (const juce::String& id, const juce::String& dock)
    {
        if (_tabbed_shell != nullptr)
            _tabbed_shell->setBrowserDock (id, dock);
    };
    layout_cb.move_browser = [this] (const juce::String& id, int delta)
    {
        if (_tabbed_shell != nullptr)
            _tabbed_shell->moveBrowser (id, delta);
    };
    layout_cb.list_presets = [] () -> std::vector<august::BrowserLayoutPreset>
    {
        return {
            { "default",    juce::String (u8"默认四区") },
            { "center_only", juce::String (u8"仅中央") },
            { "two_col",    juce::String (u8"左右两栏") },
            { "two_rows",   juce::String (u8"上下两栏") },
            { "three_col",  juce::String (u8"左中右三栏") } };
    };
    layout_cb.apply_preset = [this] (const juce::String& id) { ApplyLayoutPreset (id); };
    layout_cb.list_schemes = [] { return ListLayoutSchemes(); };
    layout_cb.save_scheme = [this] (const juce::String& name) { SaveLayoutScheme (name); };
    layout_cb.apply_scheme = [this] (const juce::String& name) { ApplyLayoutScheme (name); };
    layout_cb.delete_scheme = [] (const juce::String& name) { DeleteLayoutScheme (name); };
    layout_cb.get_home = [this] (const juce::String& type) -> juce::String
    {
        // 已打开的标签页要显示"它现在在哪"，否则用户手动拖到别区后
        // 下拉框还写着默认值、再选同一项不触发更改，拉不回来。
        if (_tabbed_shell != nullptr && _tabbed_shell->hasTab (type))
            return _tabbed_shell->getTabBrowser (type);
        // 区域可删，记忆里的归属若指向已不存在的区域，显示实际会去的区域。
        const auto raw = august::GetToolBrowserHomeSetting (type, ToolDefaultHome (type));
        if (raw == "float")
            return raw;
        return ResolveToolBrowserHome (type, ToolDefaultHome (type));
    };
    layout_cb.set_home = [this] (const juce::String& type, const juce::String& home)
    {
        ApplyToolBrowserHome (type, home);
    };
    layout_cb.reset_layout = [this] { ResetBrowserLayout(); };
    layout_cb.list_tools = [] { return MakeBrowserLayoutToolList(); };
    // 区域优先级（左右通高 / 顶底通栏）。
    layout_cb.get_sides_first = [this]
    {
        return _tabbed_shell != nullptr && _tabbed_shell->isSidesFirst();
    };
    layout_cb.set_sides_first = [this] (bool sides_first)
    {
        if (_tabbed_shell != nullptr)
            _tabbed_shell->setSidesFirst (sides_first);
    };
    _settings_window = std::make_unique<august::SettingsWindow> (
        _audio_engine, _model,
        [this]
        {
            if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("settings");
            _settings_window.reset();
            // 设置里可能改了「MCP 服务」开关/端口 —— 关窗口时立刻生效。
            RefreshMcpTcpService();
        },
        [this] { return MakeMcpClientConfig(); },
        [this] { OpenMcpManual(); },
        [this] { RefreshMcpTcpService(); },
        std::move (layout_cb),
        [this]
        {
            auto* fb = dynamic_cast<august::FileBrowserWindow*>(_plugin_library_window.get());
            if (fb == nullptr)
            {
                OpenPluginLibrary();
                fb = dynamic_cast<august::FileBrowserWindow*>(_plugin_library_window.get());
            }
            if (fb != nullptr)
                fb->RescanPlugins();
        });
    DockWindowContent ("settings", juce::String (u8"设置"), *_settings_window, "right", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("settings");
                           _settings_window.reset();
                           RefreshMcpTcpService();
                       });
    if (_tabbed_shell != nullptr && _tabbed_shell->hasTab ("settings"))
    {
        auto browser = _tabbed_shell->getTabBrowser ("settings");
        if (browser.isEmpty())
            browser = ResolveToolBrowserHome ("settings", "right");
        if (browser != "float")
            _tabbed_shell->ensureBrowserMinWidth (browser, 380);
    }
}

//==============================================================================
// （用户要求）：**文件管理器窗口**。
// 拖放的两条链路分别是：
// · 文件管理器（拖出：performExternalDragDropOfFiles）
// -> 时间线 EditAreaComponent（接音频文件）
// -> 节点图 NodeGraphEditorComponent（接 .vst3）
// 本函数只管：窗口单例 + "双击音频文件"的兜底导入（万一拖放不顺手也能用）。
void MainComponent::OpenFileBrowser()
{
    if (_file_browser_window != nullptr)
    {
        ActivateToolTabOrWindow ("files", true);
        return;
    }

    _file_browser_window = std::make_unique<august::FileBrowserWindow> (
        [this]
        {
            if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("files");
            _file_browser_window.reset();
        });

    if (auto* browser = dynamic_cast<august::FileBrowserWindow*> (_file_browser_window.get()))
    {
        // 把试听通道借给文件浏览器（点音频文件就播，混进主输出）。
        browser->SetPreviewPlayer (&_audio_engine.GetFilePreview());

        browser->OnPluginChosen = [this] (const juce::String& path, const juce::String& name)
        {
            AddPluginFromLibrary (path, name);
        };

        browser->OnImportAudioFile = [this] (const juce::File& file)
        {
            HandleFileBrowserImport (file);
        };
        // 用户切目录时更新当前工程的浏览器状态（只更新记录，不重建界面）。
        browser->OnDirectoryChanged = [this] (const juce::File&)
        {
            SaveBrowserStateForCurrentProject();
        };
        // 恢复当前工程记住的目录（若有）。
        {
            auto parsed = juce::JSON::parse (august::GetAppSettings().getValue (
                "ui_project_browser_states", juce::String ("{}")));
            if (auto* root = parsed.getDynamicObject())
                if (auto* entry = root->getProperty (GetProjectBrowserStateStoreKey()).getDynamicObject())
                {
                    const auto dir = entry->getProperty ("files_dir").toString();
                    if (dir.isNotEmpty())
                        browser->RestoreDirectoryState (juce::File (dir));
                }
        }
    }

    if (auto* browser = dynamic_cast<august::FileBrowserWindow*> (_file_browser_window.get()))
        browser->SetDedicatedMode (false);
    DockWindowContent ("files", juce::String (u8"文件浏览器"), *_file_browser_window, "left", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("files");
                           _file_browser_window.reset();
                       });
}

// 插件库 = 同一个 FileBrowserWindow 的另一个实例（独立标签页）。
void MainComponent::OpenPluginLibrary()
{
    if (_plugin_library_window != nullptr)
    {
        ActivateToolTabOrWindow ("plugins", true);
        return;
    }

    _plugin_library_window = std::make_unique<august::FileBrowserWindow> (
        [this]
        {
            if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("plugins");
            _plugin_library_window.reset();
        });
    if (auto* browser = dynamic_cast<august::FileBrowserWindow*> (_plugin_library_window.get()))
    {
        browser->SetPreviewPlayer (&_audio_engine.GetFilePreview());
        browser->OnPluginChosen = [this] (const juce::String& path, const juce::String& name)
        {
            AddPluginFromLibrary (path, name);
        };
        browser->OnImportAudioFile = [this] (const juce::File& file)
        {
            HandleFileBrowserImport (file);
        };
        browser->SetDedicatedMode (true);
    }
    DockWindowContent ("plugins", juce::String (u8"插件库"), *_plugin_library_window, "left", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("plugins");
                           _plugin_library_window.reset();
                       });
}

void MainComponent::CloseNodeGraphForTrack (int track_id)
{
    if (_node_graph_track_id == track_id)
    {
        _node_graph_editor = nullptr;
        if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("nodegraph");
        _node_graph_window.reset();
        _node_graph_track_id = -1;
    }
}

namespace {
// 恢复快照间隔。20 秒是"崩溃最多丢几秒～十几秒的手感"与"别太频繁写盘"之间的折中。
// 比自动保存的 5 分钟激进得多 —— 自动保存是"归档"，恢复快照是"防丢"。
constexpr juce::int64 kRecoveryIntervalMs = 20 * 1000;
// （**修一个数据丢失级的 bug**）：恢复文件**按工程分开命名**。
// 原来是一个固定名 `crash-recovery.jhost`。后果：只要"打开另一个工程"
// （或换个工程另存为），`WriteRecoverySnapshot` 就会**直接覆盖掉上一个工程
// 尚未保存的恢复快照** —— 那正是"崩溃了但没存盘"的唯一救命文件。
// 实测踩到：打开 ialsodk.jhost 就把另一份 22:53 的快照顶掉了。
// 现在文件名带上工程名（`crash-recovery-<工程名>.jhost`），工程之间互不干扰。
const juce::String kRecoveryPrefix { "crash-recovery-" };
const juce::String kRecoveryLegacyName { "crash-recovery.jhost" };   // 旧版固定名（兼容读取）
const juce::String kRecoveryLegacyMeta { "crash-recovery.txt" };

// 工程文件 → 恢复文件"词干"（不含扩展名）。
// 只保留可安全落到磁盘的字符（中文会被过滤 → 退化成 `crash-recovery-project`，也能用）。
juce::String RecoveryStemForFile (const juce::File& file)
{
    juce::String base = file.getFileNameWithoutExtension();
    if (base.isEmpty())
        base = "untitled";

    juce::String safe;
    for (int i = 0; i < base.length(); ++i)
    {
        const auto c = base[i];
        if (juce::CharacterFunctions::isLetterOrDigit (c) || c == '-' || c == '_')
            safe << juce::String::charToString (c);
    }
    if (safe.isEmpty())
        safe = "project";

    return kRecoveryPrefix + safe;
}

// 清掉"旧版固定名"恢复文件 —— **仅当它记的原工程就是 `original_path`**。
// 绝不能无条件删：它可能属于另一个工程，而"误删别的工程未保存的工作"
// 正是修的覆盖 bug 的另一面。
void ClearLegacyRecoveryIfOwnedBy (const juce::File& folder, const juce::String& original_path)
{
    if (original_path.isEmpty())
        return;

    const auto legacy = folder.getChildFile (kRecoveryLegacyName);
    if (! legacy.existsAsFile())
        return;

    juce::StringArray lines;
    lines.addLines (folder.getChildFile (kRecoveryLegacyMeta).loadFileAsString());
    const juce::String owner = lines.size() > 0 ? lines[0].trim() : juce::String();
    if (owner == original_path)
    {
        legacy.deleteFile();
        folder.getChildFile (kRecoveryLegacyMeta).deleteFile();
    }
}
} // namespace

//==============================================================================
// （用户要求）：保存拆成两条路 —— Ctrl+S 写当前工程，顶栏"保存"= 另存为。
//==============================================================================

bool MainComponent::SaveModelToFile (const juce::File& file, bool was_save_as)
{
    // 保存前把各插件实例的最新参数状态捕获到模型。
    _audio_engine.CapturePluginStatesToModel();

    const auto error = _model.SaveToFile (file);
    august::AppLog::Log ((was_save_as ? "project saved as: " : "project saved: ")
                         + file.getFullPathName()
                         + (error.isNotEmpty() ? " ERROR: " + error : juce::String()));
    if (error.isNotEmpty())
    {
        // A4：保存失败不退出，留在工程里（清掉"保存后退出"标记）。
        g_quit_after_save = false;
        // 失败也别接着执行"新建/打开"（否则等于把改动丢了）。
        _after_save_action = nullptr;
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                                                juce::String (u8"保存工程失败"), error);
        return false;
    }

    // 落盘成功 → 这份工程已在磁盘上，恢复文件不再需要（它只为"没存过盘的改动"兜底）。
    const auto previous_project_file = _current_project_file;
    _current_project_file = file;
    ClearRecoveryFiles();

    // 存过盘就进"最近打开"（另存为也算）。
    august::AddRecentProjectPath (_current_project_file.getFullPathName());

    // 把当前浏览器状态记到这个工程名下。
    SaveBrowserStateForCurrentProject();

    // （每个工程一份对话历史）：另存为 / 改名后，AI 窗切到新工程的历史。
    if (_ai_window != nullptr)
        _ai_window->SwitchProject (_current_project_file);

    // 另存为（文件名变了）：**旧文件名**下那份恢复快照也失去了意义（内容已经落到新文件里），
    // 顺手清掉，免得下次启动拿一个"其实早存过盘"的旧快照来问用户。
    if (previous_project_file.getFullPathName().isNotEmpty()
        && previous_project_file.getFullPathName() != file.getFullPathName()
        && EnsureRecoveryFolder())
    {
        ClearRecoveryFilesForStem (RecoveryStemForFile (previous_project_file));
        ClearLegacyRecoveryIfOwnedBy (_recovery_folder, previous_project_file.getFullPathName());
    }

    // A4：落盘成功 -> 清掉未保存标记（主窗口标题去掉 *）。
    _model.ClearProjectDirty();
    // 这次保存是「新建/打开前先存一下」触发的 → 现在继续那条动作。
    // 用 callAsync 推到下一次消息循环（动作里会再弹文件框 / 重建模型，
    // 不能在保存流程里同步销毁当前状态）。
    if (_after_save_action != nullptr)
    {
        auto pending = std::move (_after_save_action);
        _after_save_action = nullptr;
        juce::MessageManager::callAsync ([pending]
        {
            if (pending != nullptr)
                pending();
        });
    }
    // 关闭询问里选了「保存」：保存成功才退出，且用 callAsync 推到下一次消息循环，
    // 不在保存流程里同步销毁窗口链。
    if (g_quit_after_save)
    {
        g_quit_after_save = false;
        juce::MessageManager::callAsync ([]
        {
            if (auto* app = juce::JUCEApplication::getInstance())
                app->quit();
        });
    }
    return true;
}

void MainComponent::SaveProjectToCurrent()
{
    // 还没有"当前工程"（新建后从没存过盘）→ 退化成另存为，让用户选个地方。
    if (_current_project_file.getFullPathName().isEmpty())
    {
        SaveProjectAs();
        return;
    }

    SaveModelToFile (_current_project_file, false);
}

void MainComponent::SaveProjectAs()
{
    auto chooser = std::make_unique<juce::FileChooser> (
        "Save Project As",
        _current_project_file.getFullPathName().isNotEmpty()
            ? _current_project_file
            : juce::File::getSpecialLocation (juce::File::userHomeDirectory)
                  .getChildFile ("Untitled.jhost"),
        "*.jhost");
    auto* chooser_ptr = chooser.get();
    _pending_choosers.push_back (std::move (chooser));

    chooser_ptr->launchAsync (juce::FileBrowserComponent::saveMode,
                              [this] (const juce::FileChooser& fc)
                              {
                                  auto file = fc.getResult();
                                  if (file.getFullPathName().isNotEmpty())
                                  {
                                      if (file.getFileExtension().isEmpty())
                                          file = file.withFileExtension (".jhost");

                                      SaveModelToFile (file, true);
                                  }
                                  else
                                  {
                                      // A4：另存为被取消 -> 不退出，留在工程里。
                                      g_quit_after_save = false;
                                      // 同理，取消后不要再执行"新建/打开"。
                                      _after_save_action = nullptr;
                                  }
                                  ClearFinishedChoosersAsync();
                              });
}

//==============================================================================
// 崩溃保护（防工程丢失）
//==============================================================================

juce::String MainComponent::GetRecoveryStem() const
{
    return RecoveryStemForFile (_current_project_file);
}

juce::File MainComponent::GetRecoveryFolder() const
{
    // 与 autosave 同理：只写我们自己的目录，绝不碰用户的工程文件。
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("August")
        .getChildFile ("recovery");
}

//==============================================================================
// 把恢复快照目录摊给用户看。
// 为什么需要它：恢复快照在 %APPDATA%/August/recovery（我们自己的目录），
// 用户既不知道路径也没法自己去看 —— 崩溃之后想要那份快照只能靠启动面板，
// 面板一旦被点掉就再也找不回来了。这里直接调系统文件管理器定位过去。
// 目录不存在就先建（空目录也比"打不开"好）。
//==============================================================================
void MainComponent::OpenRecoveryFolder()
{
    EnsureRecoveryFolder();
    const auto folder = GetRecoveryFolder();
    if (! folder.isDirectory())
    {
        ShowToast (juce::String (u8"恢复目录建不出来：") + folder.getFullPathName());
        return;
    }

    folder.revealToUser();
    ShowToast (juce::String (u8"恢复目录：") + folder.getFullPathName());
}

//==============================================================================
// 概览条开关（快捷键 / 数字键 4 / 菜单三处共用）。
// 提示语里带上两条可用的入口 —— 用户上一次就是"按了没反应"才来问的。
//==============================================================================
void MainComponent::ToggleTimelineMinimap()
{
    _timeline.ToggleMinimap();
    const bool shown = _timeline.IsMinimapVisible();
    ShowToast (shown ? juce::String (u8"全局概览：显示（再按 ~ 隐藏）")
                     : juce::String (u8"全局概览：隐藏"));
}

bool MainComponent::EnsureRecoveryFolder()
{
    // 懒初始化（只试一次；建不出来就永久安静放弃，不必每 20 秒重试）。
    if (_recovery_folder == juce::File())
    {
        _recovery_folder = GetRecoveryFolder();
        if (! _recovery_folder.isDirectory())
            _recovery_folder.createDirectory();
    }
    return _recovery_folder.isDirectory();
}

bool MainComponent::WriteRecoverySnapshot (bool force)
{
    // 空工程没什么可救的。
    if (_model.GetNumTracks() <= 0)
        return false;

    // （用户："现在有时正常退出也会弹出崩溃恢复提示"）：
    // **没有未保存改动就不写**。恢复快照的用途是"救没存盘的工作"；
    // 工程本来就干净时写它，只会让下次启动多出一条假的"未保存/崩溃恢复"记录。
    if (! _model.IsProjectDirty())
        return false;

    if (! EnsureRecoveryFolder())
        return false;

    if (! force)
    {
        const auto now = juce::Time::currentTimeMillis();
        if (_last_recovery_ms != 0 && now - _last_recovery_ms < kRecoveryIntervalMs)
            return false;
        // 播放中不写盘（与自动保存同一套理由：SaveToFile 是整棵树的 JSON 序列化，
        // 跑在消息线程上会拖慢消息泵、影响音频实时性）。
        // 崩溃处理器那一路（force=true）不受这条限制 —— 那时宁可写盘也别丢工作。
        if (_model.IsPlaying())
            return false;
    }

    _last_recovery_ms = juce::Time::currentTimeMillis();

    // 写"本工程自己"的恢复文件（别的工程的快照一概不碰）。
    const auto stem = GetRecoveryStem();
    const auto recovery = _recovery_folder.getChildFile (stem + ".jhost");
    // 快照内部带版本号（用户无感；崩溃处理器走 force=true 时标 crash）。
    _model.SetRecoveryStamp (august::ProjectModel::kRecoverySnapshotVersion,
                             force ? "crash" : "auto");
    const auto error = _model.SaveToFile (recovery);
    _model.ClearRecoveryStamp();
    if (error.isNotEmpty())
    {
        august::AppLog::Log ("recovery snapshot FAILED: " + error);
        return false;
    }

    // 元信息：原工程路径 + 时间。恢复时用它把用户带回原来的工程文件
    // （以及判断"这份恢复文件是不是已经过期"）。
    juce::StringArray meta;
    meta.add (_current_project_file.getFullPathName());
    meta.add (juce::Time::getCurrentTime().toString (true, true, false, true));
    _recovery_folder.getChildFile (stem + ".txt")
        .replaceWithText (meta.joinIntoString ("\n"), false, false, "\n");

    // 旧版固定名如果还在，**且它记的原工程就是本工程**，说明它已被上面
    // 这份新快照取代 → 顺手清掉，免得下次启动拿旧快照再问一遍。
    ClearLegacyRecoveryIfOwnedBy (_recovery_folder, _current_project_file.getFullPathName());

    _recovery_written = true;
    return true;
}

void MainComponent::ClearRecoveryFilesForStem (const juce::String& stem)
{
    if (! EnsureRecoveryFolder())
        return;

    _recovery_folder.getChildFile (stem + ".jhost").deleteFile();
    _recovery_folder.getChildFile (stem + ".txt").deleteFile();
}

void MainComponent::ClearRecoveryFiles()
{
    // 只删"当前工程"的恢复文件（别的工程没存盘的工作不归我们处置）。
    ClearRecoveryFilesForStem (GetRecoveryStem());
    _last_recovery_ms = 0;
    _recovery_written = false;
}

//==============================================================================
// （用户："现在有时正常退出也会弹出崩溃恢复提示"）。
// 旧的判据是"恢复文件比原工程新"—— 但恢复快照每 20 秒无条件写一次、退出时又
// 故意不删，于是**完全正常的关窗口**也会被当成崩溃，下次启动弹一个吓人的框。
// 真正的判据是"进程有没有走完退出流程"：启动放 session.lock，正常退出删掉它，
// 下次还在才是真崩溃。而且不再弹框 —— 全部列进启动面板，由用户自己选。
//==============================================================================
juce::File MainComponent::GetSessionLockFile() const
{
    return GetRecoveryFolder().getChildFile ("session.lock");
}

bool MainComponent::ArmSessionLock()
{
    if (! EnsureRecoveryFolder())
        return false;

    const auto lock = GetSessionLockFile();
    const bool previous_run_crashed = lock.existsAsFile();

    juce::StringArray lines;
    lines.add (juce::Time::getCurrentTime().toISO8601 (true));
    lock.replaceWithText (lines.joinIntoString ("\n"));
    return previous_run_crashed;
}

void MainComponent::ClearSessionLock()
{
    if (_recovery_folder == juce::File())
        return;
    _recovery_folder.getChildFile ("session.lock").deleteFile();
}

std::vector<august::ui::StartupEntry> MainComponent::CollectStartupEntries()
{
    std::vector<august::ui::StartupEntry> out;
    juce::StringArray already_listed;   // 已经列过的原工程路径（同一工程不出现两遍）

    //==========================================================================
    // （用户："别让崩溃恢复工程置顶"）：
    // 以前恢复快照总是先被塞进列表 → 哪怕它是一周前的旧快照，也永远压在所有
    // "最近打开"上面。现在统一装进 timed，最后按**文件修改时间**从新到旧排一遍；
    // 同一时刻（毫秒相同）时恢复/未保存条目排前面（它们确实更该被看见）。
    //==========================================================================
    std::vector<std::pair<juce::int64, august::ui::StartupEntry>> timed;

    //--------------------------------------------------------------------------
    // ① 恢复快照优先：这些是"可能还没存盘的工作"，最该被看见。
    // · 上次进程没正常退出 → 「崩溃恢复」；
    // · 正常退出但还有未保存改动 → 「未保存」。
    //--------------------------------------------------------------------------
    if (EnsureRecoveryFolder())
    {
        juce::Array<juce::File> files;
        _recovery_folder.findChildFiles (files, juce::File::findFiles, false,
                                         kRecoveryPrefix + "*.jhost");
        const auto legacy = _recovery_folder.getChildFile (kRecoveryLegacyName);
        if (legacy.existsAsFile())
            files.add (legacy);

        struct Candidate
        {
            juce::File recovery;
            juce::File original;
            juce::String when;
        };
        std::vector<Candidate> candidates;

        for (const auto& recovery : files)
        {
            const auto meta_file = recovery.withFileExtension (".txt");
            juce::StringArray meta;
            meta.addLines (meta_file.loadFileAsString());
            const juce::File original = meta.size() > 0 ? juce::File (meta[0].trim()) : juce::File();
            const juce::String when =
                meta.size() > 1 ? meta[1].trim()
                                : recovery.getLastModificationTime().toString (true, true, false, true);

            // 原工程比快照还新 = 用户其实已经存过盘了 → 快照没价值，清掉。
            if (original.existsAsFile()
                && original.getLastModificationTime() >= recovery.getLastModificationTime())
            {
                august::AppLog::Log ("recovery: stale snapshot discarded: " + recovery.getFileName());
                recovery.deleteFile();
                meta_file.deleteFile();
                continue;
            }
            candidates.push_back ({ recovery, original, when });
        }

        // 最新的排在前面（同一批快照里最可能想恢复的就是最新那份）。
        std::sort (candidates.begin(), candidates.end(),
                   [] (const Candidate& a, const Candidate& b)
                   {
                       return a.recovery.getLastModificationTime()
                              > b.recovery.getLastModificationTime();
                   });

        for (const auto& c : candidates)
        {
            august::ui::StartupEntry entry;
            entry.kind = _previous_run_crashed ? august::ui::StartupEntry::Kind::kCrash
                                               : august::ui::StartupEntry::Kind::kUnsaved;
            entry.file = c.recovery;
            entry.original = c.original;
            entry.title = c.original.getFullPathName().isNotEmpty()
                              ? c.original.getFileNameWithoutExtension()
                              : juce::String (u8"未命名工程");
            entry.path = c.original.getFullPathName().isNotEmpty()
                             ? c.original.getFullPathName()
                             : juce::String (u8"（还没存过盘）") + c.recovery.getFileName();
            entry.when = c.when;
            timed.push_back ({ c.recovery.getLastModificationTime().toMilliseconds(),
                               std::move (entry) });

            if (c.original.getFullPathName().isNotEmpty())
                already_listed.add (c.original.getFullPathName().toLowerCase());
        }
    }

    //--------------------------------------------------------------------------
    // ② 最近打开过的工程（最新的在前）。文件已被删/移走的条目不显示。
    //--------------------------------------------------------------------------
    for (const auto& path : august::GetRecentProjectPaths())
    {
        const juce::File file (path);
        if (! file.existsAsFile())
        {
            august::RemoveRecentProjectPath (path);
            continue;
        }
        if (already_listed.contains (file.getFullPathName().toLowerCase()))
            continue;

        august::ui::StartupEntry entry;
        entry.kind = august::ui::StartupEntry::Kind::kRecent;
        entry.file = file;
        entry.title = file.getFileNameWithoutExtension();
        entry.path = file.getFullPathName();
        entry.when = file.getLastModificationTime().toString (true, true, false, true);
        timed.push_back ({ file.getLastModificationTime().toMilliseconds(), std::move (entry) });
        already_listed.add (file.getFullPathName().toLowerCase());
    }

    // 按"最近修改"统一排序：崩溃恢复不再无条件置顶。
    std::stable_sort (timed.begin(), timed.end(),
                      [] (const std::pair<juce::int64, august::ui::StartupEntry>& a,
                          const std::pair<juce::int64, august::ui::StartupEntry>& b)
                      {
                          if (a.first != b.first)
                              return a.first > b.first;
                          const bool a_recover = a.second.kind != august::ui::StartupEntry::Kind::kRecent;
                          const bool b_recover = b.second.kind != august::ui::StartupEntry::Kind::kRecent;
                          return a_recover && ! b_recover;   // 同一时刻：恢复条目优先
                      });
    out.reserve (timed.size());
    for (auto& item : timed)
        out.push_back (std::move (item.second));

    august::AppLog::Log ("startup panel: " + juce::String ((int) out.size())
                         + " entrie(s), previous run "
                         + (_previous_run_crashed ? "crashed" : "exited normally"));
    return out;
}

void MainComponent::ShowStartupPanel()
{
    HideStartupPanel();

    auto entries = CollectStartupEntries();

    // 打开动作一律异步：回调是从面板内部发起的，同步销毁面板 =
    // 回调返回后踩已释放对象（use-after-free）。
    auto open_entry = [this] (const august::ui::StartupEntry& entry)
    {
        const auto copy = entry;
        juce::MessageManager::callAsync (
            [safe = juce::Component::SafePointer<MainComponent> (this), copy]
            {
                if (safe == nullptr)
                    return;
                safe->HideStartupPanel();
                if (copy.kind == august::ui::StartupEntry::Kind::kRecent)
                    safe->LoadProjectFromFile (copy.file);
                else
                    safe->LoadProjectFromFile (copy.file, copy.original);
            });
    };

    _startup_panel = std::make_unique<august::ui::StartupPanel> (
        std::move (entries),
        std::move (open_entry),
        [this]
        {
            juce::MessageManager::callAsync (
                [safe = juce::Component::SafePointer<MainComponent> (this)]
                {
                    if (safe == nullptr)
                        return;
                    safe->HideStartupPanel();
                    safe->NewProject();
                });
        },
        [this]
        {
            juce::MessageManager::callAsync (
                [safe = juce::Component::SafePointer<MainComponent> (this)]
                {
                    if (safe == nullptr)
                        return;
                    safe->HideStartupPanel();
                    safe->LoadProject();
                });
        },
        [this]
        {
            juce::MessageManager::callAsync (
                [safe = juce::Component::SafePointer<MainComponent> (this)]
                {
                    if (safe != nullptr)
                        safe->HideStartupPanel();
                });
        },
        // 右键"从记录中移除"。只改最近工程列表，不动磁盘文件；
        // 面板重开一次即可刷新（面板是纯展示，重建比就地改行简单且不会错行）。
        [this] (const august::ui::StartupEntry& entry)
        {
            const auto copy = entry;
            juce::MessageManager::callAsync (
                [safe = juce::Component::SafePointer<MainComponent> (this), copy]
                {
                    if (safe == nullptr)
                        return;
                    if (copy.kind == august::ui::StartupEntry::Kind::kRecent)
                    {
                        // 最近工程：只从记录里移除，绝不碰磁盘上的工程文件。
                        const auto path = copy.file.getFullPathName();
                        august::RemoveRecentProjectPath (path);
                        august::AppLog::Log ("recent project removed from list: " + path);
                    }
                    else
                    {
                        // 恢复条目（未保存 / 崩溃恢复）也允许右键删除记录 ——
                        // 删记录 = 丢弃这份恢复快照（连同旁边的 .txt 元数据），
                        // 原工程文件同样不碰。
                        const auto snapshot = copy.file.getFullPathName();
                        copy.file.deleteFile();
                        juce::File (copy.file.withFileExtension ("txt")).deleteFile();
                        august::AppLog::Log ("recovery record removed: " + snapshot);
                    }
                    safe->ShowStartupPanel();      // 重开 = 刷新列表
                });
        });

    addAndMakeVisible (*_startup_panel);
    _startup_panel->setBounds (getLocalBounds());
    _startup_panel->toFront (true);
}

void MainComponent::HideStartupPanel()
{
    if (_startup_panel != nullptr)
    {
        removeChildComponent (_startup_panel.get());
        _startup_panel.reset();
    }
}

void MainComponent::OpenProjectFileOnStartup (const juce::File& file)
{
    // 命令行/双击 .jhost 启动时，用户已经选好工程了 —— 关掉启动面板。
    HideStartupPanel();
    if (! file.existsAsFile())
    {
        august::AppLog::Log ("startup open: file not found: " + file.getFullPathName());
        return;
    }
    august::AppLog::Log ("startup open: " + file.getFullPathName());
    LoadProjectFromFile (file);
}

// （用户："按下试听键的同时最小化窗口，声音不停止"）。
// 试听音是"按住鼠标才响"的：最小化 / Alt+Tab 之后 mouseUp 不会再来，
// 那一条 noteOn 就挂在那里永远不结束。这里两处一起收：
// ① 钢琴窗自己记的"正在试听的音高"（不清就会在下次点击时被当成还在响）；
// ② 引擎里所有还没收到 noteOff 的预览音。
void MainComponent::ReleasePreviewNotes()
{
    if (_piano_roll_window != nullptr)
        if (auto* window = dynamic_cast<juce::DocumentWindow*> (_piano_roll_window.get()))
            if (auto* piano_roll = dynamic_cast<august::PianoRollComponent*> (
                    window->getContentComponent()))
                piano_roll->ReleaseAllPreviews();

    _audio_engine.ReleaseAllPreviewNotes();
}

void MainComponent::ConfirmDiscardUnsaved (const juce::String& what,
                                           std::function<void()> action)
{
    if (action == nullptr)
        return;

    // 没有未保存改动：直接执行（用户无感）。
    if (! _model.IsProjectDirty())
    {
        action();
        return;
    }

    auto* alert = new juce::AlertWindow (
        juce::String (u8"未保存的改动"),
        juce::String (u8"当前工程有未保存的改动，") + what + juce::String (u8"前要保存吗？"),
        juce::MessageBoxIconType::QuestionIcon);
    alert->addButton (juce::String (u8"保存"), 1,
                      juce::KeyPress (juce::KeyPress::returnKey));
    alert->addButton (juce::String (u8"不保存"), 2);
    alert->addButton (juce::String (u8"取消"), 0,
                      juce::KeyPress (juce::KeyPress::escapeKey));

    // 只捕获 action（按值搬进 lambda），不捕获 this 的成员引用 —— 弹窗可能
    // 活过本对象（用 SafePointer 兜住）。
    juce::Component::SafePointer<MainComponent> safe_this (this);
    auto pending = std::make_shared<std::function<void()>> (std::move (action));
    alert->enterModalState (
        true,
        juce::ModalCallbackFunction::create (
            [safe_this, pending] (int result)
            {
                if (safe_this.getComponent() == nullptr || result <= 0)
                    return;                 // 取消：什么都不做，留在工程里
                if (result == 2)
                {
                    juce::MessageManager::callAsync ([pending]
                    {
                        if (*pending != nullptr)
                            (*pending)();
                    });
                    return;
                }
                // 保存：先挂起这条动作，保存成功后再执行（见 SaveModelToFile）。
                safe_this->_after_save_action = *pending;
                safe_this->SaveProjectToCurrent();
            }),
        true);
}

void MainComponent::LoadProject()
{
    // 脏工程先问保存（用户："新建工程/打开工程不提示工程未保存"）。
    ConfirmDiscardUnsaved (juce::String (u8"打开其它工程"),
                           [this] { ChooseAndOpenProject(); });
}

void MainComponent::ChooseAndOpenProject()
{
    auto chooser = std::make_unique<juce::FileChooser> (
        "Load Project",
        juce::File::getSpecialLocation (juce::File::userHomeDirectory),
        "*.jhost");
    auto* chooser_ptr = chooser.get();
    _pending_choosers.push_back (std::move (chooser));

    chooser_ptr->launchAsync (juce::FileBrowserComponent::openMode,
                              [this] (const juce::FileChooser& fc)
                              {
                                  const auto file = fc.getResult();
                                  if (file.existsAsFile())
                                      LoadProjectFromFile (file);
                                  ClearFinishedChoosersAsync();
                              });
}

// （用户："给「文件」下新增「新建」"）：
// 只写一份"出厂状态"的工程文件到临时目录，然后走既有加载流程 —— 停播、关编辑器窗口、
// 清解码缓存、清插件、清撤销，全都已经在 LoadProjectFromFile 里验证过。
// 不这么做就得再写一份"清空模型"的逻辑，两套清场代码以后必然跑偏。
void MainComponent::NewProject()
{
    // 同样先问未保存（见 ConfirmDiscardUnsaved）。
    ConfirmDiscardUnsaved (juce::String (u8"新建工程"),
                           [this] { CreateAndLoadNewProject(); });
}

void MainComponent::CreateAndLoadNewProject()
{
    const auto temp_file =
        juce::File::getSpecialLocation (juce::File::tempDirectory)
            .getChildFile ("august-new-project.jhost");

    // 用一份临时 ProjectModel 生成默认工程内容（构造函数就是"出厂状态"）。
    august::ProjectModel fresh;
    const auto error = fresh.SaveToFile (temp_file);
    if (error.isNotEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                                                juce::String (u8"新建工程失败"), error);
        return;
    }

    LoadProjectFromFile (temp_file, juce::File(), true);

    // 临时文件用完就删（工程内容已经在内存里）。
    temp_file.deleteFile();
}

void MainComponent::LoadProjectFromFile (const juce::File& file,
                                         const juce::File& associate_with,
                                         bool as_new_project)
{
    //==========================================================================
    // （用户："加载大工程会未响应，把解码/插件实例化挪到后台 + 进度回调"）。
    // 说明：**没有**真的挪到后台线程。插件实例化（createPluginInstance）必须在
    // 消息线程（大量插件依赖主线程资源/COM），模型 ValueTree 也不是线程安全的；
    // 硬挪会从"卡"变成"崩"。这里改成**分步 + 每步泵消息 + 进度遮罩**：
    // 界面持续刷新（Windows 不再判定"未响应"），并显示当前在做什么。
    // 音频解码同样在这条路径上分步报进度。
    //==========================================================================
    if (_project_loading)
        return;   // 泵消息期间可能重入（连点两次打开），直接忽略
    _project_loading = true;

    // 切工程前先把"当前工程"的浏览器状态存好（之后会重建标签布局）。
    SaveBrowserStateForCurrentProject();

    // 只要开始打开一个工程，"最近打开"面板就该退场。
    HideStartupPanel();

    juce::MouseCursor::showWaitCursor();
    auto* busy_window = findParentComponentOfClass<juce::DocumentWindow>();
    const juce::String title_before_load = busy_window != nullptr ? busy_window->getName()
                                                                  : juce::String();
    if (busy_window != nullptr)
        busy_window->setName (title_before_load + juce::String (u8"  —  正在加载工程…"));

    august::ui::LoadingOverlay overlay (*this, juce::String (u8"正在打开工程"));
    // 显式步骤（1/5…5/5）。之前只推进度百分比，用户看不出还要多久。
    overlay.SetStep (1, 5);
    overlay.SetProgress (0.03, juce::String (u8"停播并清理旧工程…"));

    // 先停播并清空解码缓存，再重建模型。
    _model.SetPlaying (false);
    _audio_engine.UnloadAllClips();

    // 关闭节点图/插件/钢琴窗：加载会重建模型与轨道图，
    // 编辑器持有的模型引用将失效（悬垂引用导致崩溃）。
    if (_tabbed_shell != nullptr)
    {
        for (const auto& t : { "nodegraph", "piano", "drumgrid", "pattern", "automation", "env",
                               "audioclip", "group", "history", "mixer_overview", "macro",
                               "settings", "aichat", "waveform", "instrument", "sf2" })
            _tabbed_shell->closeTab (t);
    }
    _docked_owned_windows.clear();
    _node_graph_editor = nullptr;
    _node_graph_window.reset();
    _node_graph_track_id = -1;
    _plugin_editor_window.reset();
    _plugin_editor_track_id = -1;
    _plugin_editor_node_id = -1;
    _piano_roll_window.reset();
    _drum_grid_window.reset();   // 鼓机窗口同样持有旧模型引用
    _piano_roll_pattern_parent_clip_id = -1;
    _pattern_editor_window.reset();
    _pattern_editor_track_id = -1;
    _automation_editor_window.reset();
    _automation_editor_track_id = -1;
    _automation_editor_clip_id = -1;
    _env_editor_window.reset();
    _env_editor_track_id = -1;
    _env_editor_node_id = -1;
    _audio_clip_editor_window.reset();
    _audio_clip_editor_clip_id = -1;
    _group_manager_window.reset();
    _mixer_overview_window.reset();
    _macro_window.reset();
    _settings_window.reset();
    _ai_window.reset();
    _waveform_window.reset();
    // 这个窗口的内容只对"刚打开的那个工程"有意义，
    // 换工程必须关掉，否则用户会在旧清单上点"应用"，把路径写进新工程。
    _missing_plugin_dialog.reset();
    // 操作清单窗口绑定的是"哪个工程"，换工程必须关掉。
    _history_window.reset();

    // 工程加载顺序（Bug #9）：加载期间抑制 valueTree 触发的增量同步
    // （轨道/组未全部反序列化前不允许抢先建节点/注册广播标签）；
    // ReloadPluginsFromModel 按"全部轨道+组 -> 连线矩阵 -> 发送量缓存"重建。
    overlay.SetStep (2, 5);
    overlay.SetProgress (0.12, juce::String (u8"读取工程文件…"));
    _audio_engine.SetModelLoading (true);
    const auto error = _model.LoadFromFile (file);
    august::AppLog::Log ("project load: " + file.getFullPathName()
                         + (error.isNotEmpty() ? " ERROR: " + error : juce::String()));
    if (error.isNotEmpty())
    {
        _audio_engine.SetModelLoading (false);
        _project_loading = false;
        juce::MouseCursor::hideWaitCursor();
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                                                juce::String (u8"打开工程失败"), error);
        return;
    }

    // A4：加载进来的就是磁盘上的工程，不算未保存改动
    //（LoadFromFile 期间的 ValueTree 写入会先标脏，这里清掉，标题不留 *）。
    _model.ClearProjectDirty();

    //==========================================================================
    // （P0-5）：把这份工程的**操作清单**从磁盘装回模型（只用于展示）。
    // 一定要在 LoadFromFile 之后：加载本身不产生事务，但迁移/补全会；
    // 装回时直接覆盖内存清单，避免把"刚才旧工程的记录"混进来。
    //==========================================================================
    {
        const auto saved_ops = august::LoadOperationLog (file, august::ProjectModel::kMaxOperationLog);
        std::vector<august::ProjectModel::OperationEntry> seeded;
        seeded.reserve (saved_ops.size());
        for (const auto& op : saved_ops)
            seeded.push_back ({ op.ms, op.text });
        _model.SeedOperationLog (seeded);
        august::AppLog::Log ("operation log: " + juce::String ((int) seeded.size())
                             + " entrie(s) restored for " + file.getFileName());
    }

    // 重新解码音频片段、重建插件并恢复状态（每步报进度 + 泵消息）。
    // 解码是打开工程里最慢的一步（几十个 WAV 要读盘 + 转浮点）。
    // 以前这里是一句 0.40 就不动了；现在每解码完一个片段报一次，并泵消息，
    // 窗口既不"未响应"，用户也能看到正在解哪个文件。
    overlay.SetStep (3, 5);
    overlay.SetProgress (0.30, juce::String (u8"解码音频片段…"));
    _audio_engine.ClearLoadWarnings();
    _audio_engine.ReloadAudioClipsFromModel (
        [&overlay] (int done, int total, const juce::String& label)
        {
            const double p = 0.30 + 0.25 * (double) done / (double) juce::jmax (1, total);
            juce::String detail = juce::String (u8"音频片段 ") + juce::String (done)
                                  + juce::String (u8" / ") + juce::String (total);
            if (label.isNotEmpty())
                detail += juce::String (u8"：") + label;
            overlay.SetDetail (detail);
            overlay.SetProgress (p, juce::String (u8"解码音频片段…"));
        });
    overlay.SetDetail ({});

    // d：旧工程补全 pattern 混音结构（关联组 / 默认 Fader / 内部轨道出口）。
    // 放在 ReloadPluginsFromModel 之前 —— 那时 _model_loading 还是 true，引擎不会
    // 增量同步；随后 ReloadPluginsFromModel 会按补全后的图统一重建。
    _model.MigrateLegacyPatterns();

    // 旧工程里写在音符上的 pan / 表情搬成 CC 曲线，
    // 这样曲线区能显示出来，播放也走同一条通路。
    _model.MigrateNoteParamsToCcCurves();

    overlay.SetStep (4, 5);
    // 插件实例化必须在消息线程做（见 LoadingOverlay.h 的文件头），所以这一步
    // 每个插件都要等它加载完才能刷新一次 —— 大采样器可能一停好几秒，提前说清楚。
    overlay.SetHint (juce::String (u8"正在恢复插件：大型采样器可能需要十几秒，请勿关闭程序"));
    // 把"当前是哪个插件"实时画到遮罩上（插件可以永远不返回，
    // 这一行就是用户唯一能看到的线索）。安全模式下所有插件都不恢复音色。
    _audio_engine.SetSkipAllPluginStateRestore (_skip_all_plugin_state_next_load);
    _audio_engine.SetPluginLoadDetailHook (
        [&overlay] (const juce::String& text)
        {
            overlay.SetDetail (text);
            overlay.SetHint (juce::String (u8"若此步超过 60 秒无响应：插件可能已卡死，"
                                           u8"请结束进程后重新打开 —— 下次会自动跳过它"));
        });
    _audio_engine.ReloadPluginsFromModel (
        [&overlay] (int done, int total, const juce::String& label)
        {
            const double p = 0.55 + 0.40 * (double) done / (double) juce::jmax (1, total);
            overlay.SetDetail (label);
            overlay.SetProgress (p, juce::String (u8"恢复插件与连线…"));
        });
    _audio_engine.SetPluginLoadDetailHook (nullptr);
    _audio_engine.SetSkipAllPluginStateRestore (false);
    _skip_all_plugin_state_next_load = false;   // 安全模式只作用于这一次打开
    overlay.SetHint ({});
    overlay.SetDetail ({});
    _audio_engine.SetModelLoading (false);
    // 加载期引擎不处理 bpm 属性变更，这里显式把渲染 BPM 对齐到新工程，
    // 否则 60Hz 的 SyncModelFromEngine 会把上一份工程的 BPM 写回模型/顶栏。
    _audio_engine.ResetRenderTempoFromModel();
    overlay.SetStep (5, 5);
    overlay.SetProgress (0.97, juce::String (u8"刷新界面…"));
    _transport_bar.RefreshFromModel();
    // 工程里的 armed 状态随文件恢复 —— 引擎侧镜像也要跟着刷新，
    // 否则"打开工程后点录音"会用上一份工程的 armed 判断。
    _audio_engine.RefreshRecordTargetArmed();

    // 记住"当前工程"，Ctrl+S 之后就能直接写它。
    // 恢复文件走这条路时会把 associate_with 传成"原工程路径"——
    // 恢复出来的内容应当存回用户原来的工程，而不是存回恢复文件。
    _current_project_file = associate_with.getFullPathName().isNotEmpty() ? associate_with : file;
    // "新建"走的是临时文件，绝不能把它记成当前工程
    //（否则 Ctrl+S 会静默覆盖一个临时文件，标题栏也会显示 august-new-project）。
    if (as_new_project)
        _current_project_file = juce::File();
    august::AppLog::Log ("current project = " + _current_project_file.getFullPathName());

    // 记进"最近打开"（新建工程没有路径，不算）。
    if (_current_project_file.getFullPathName().isNotEmpty())
        august::AddRecentProjectPath (_current_project_file.getFullPathName());

    // 恢复这个工程自己的浏览器状态（布局 + 文件浏览器目录）。
    RestoreBrowserStateForCurrentProject();

    // 从"恢复快照"打开时，内容其实还没落到原工程文件上 ——
    // 必须标成"未保存"。否则：① 关窗口时不会问要不要保存；
    // ② 退出时会把这份快照当成"已经存过盘"删掉 —— 等于把工作删了。
    if (associate_with.getFullPathName().isNotEmpty()
        && associate_with.getFullPathName() != file.getFullPathName())
        _model.MarkDirtyAfterExternalEdit();

    // （每个工程一份对话历史）：JSON 报告里说"每个工程一个对话历史"，
    // 打开工程后 AI 窗要换成这个工程的那份。
    if (_ai_window != nullptr)
        _ai_window->SwitchProject (_current_project_file);

    // 载入成功立刻建立一个恢复点：即使下一秒崩了，也有东西可救。
    WriteRecoverySnapshot (true);

    // 恢复光标与标题。
    if (busy_window != nullptr && title_before_load.isNotEmpty())
        busy_window->setName (title_before_load);
    juce::MouseCursor::hideWaitCursor();
    _project_loading = false;

    const auto warnings = _audio_engine.GetLoadWarnings();
    august::AppLog::Log ("project load warnings:\n" + warnings.joinIntoString ("\n"));

    // 插件丢失时先问，绝不擅自改工程；用户选"跳过"就只给原有警告。
    const auto missing = august::CollectMissingPlugins (_model);
    if (! missing.empty())
    {
        OfferMissingPluginSearch (warnings);
        return;
    }
    ShowLoadWarnings (warnings);
}

void MainComponent::ShowLoadWarnings (const juce::StringArray& warnings)
{
    if (warnings.isEmpty())
        return;
    juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                                            juce::String (u8"打开工程提示"),
                                            juce::String (u8"工程已打开，但有以下提示：\n")
                                            + warnings.joinIntoString ("\n"));
}

void MainComponent::OfferMissingPluginSearch (const juce::StringArray& load_warnings, int round)
{
    //==========================================================================
    // （用户："让程序在打开工程时让用户选择自动寻找匹配丢失插件还是手动匹配，
    // 自动匹配有配不到的也要让手动匹配/放弃"）。
    // 旧实现是"一问一答"：Yes/No 问要不要自动找 → 找完弹一个结果框，没找到的
    // 只能自己去节点图里右键换。用户既看不到"还剩哪几个"，也不能逐条指定文件。
    // 现在打开 MissingPluginDialog：一张清单，每条一个状态，
    // 「自动寻找 / 手动匹配… / 应用并继续 / 全部放弃」四个出口。
    // 自动没找到的条目在应用后仍然算缺失 —— 那时如果**有进展**就再开一次
    // （用户能继续手动匹配），一点进展都没有则只报告，不再打扰。
    //==========================================================================
    const auto missing = august::CollectMissingPlugins (_model);
    if (missing.empty())
    {
        ShowLoadWarnings (load_warnings);
        return;
    }

    // 已经开着一个（用户连点两次"打开工程"）就把它提到前面，别开第二个。
    if (_missing_plugin_dialog != nullptr)
    {
        _missing_plugin_dialog->toFront (true);
        return;
    }

    const int before = (int) missing.size();
    august::AppLog::Log ("missing plugins: " + juce::String (before)
                         + " (offering auto/manual match, round " + juce::String (round) + ")");

    _missing_plugin_dialog = std::make_unique<august::ui::MissingPluginDialog> (
        _model, _audio_engine, missing,
        [this, load_warnings, before, round] (bool applied)
        {
            // 窗口的关闭回调自己也走 callAsync；这里再延后一帧复位指针，
            // 保证不在窗口的关闭栈里 delete 它。
            juce::MessageManager::callAsync (
                [safe = juce::Component::SafePointer<MainComponent> (this),
                 load_warnings, before, round, applied]
                {
                    auto* self = safe.getComponent();
                    if (self == nullptr)
                        return;

                    self->_missing_plugin_dialog.reset();

                    int still = 0;
                    if (applied)
                    {
                        still = (int) august::CollectMissingPlugins (self->_model).size();
                        august::AppLog::Log ("missing plugins after apply: "
                                             + juce::String (still));
                    }

                    if (applied && still > 0 && still < before && round < 3)
                    {
                        // 修好了一部分：再开一次，让用户继续手动匹配剩下的。
                        self->OfferMissingPluginSearch (load_warnings, round + 1);
                        return;
                    }

                    if (still > 0)
                    {
                        juce::StringArray names;
                        for (const auto& ref : august::CollectMissingPlugins (self->_model))
                            names.add (juce::String (u8"· ") + ref.name);

                        juce::AlertWindow::showMessageBoxAsync (
                            juce::MessageBoxIconType::WarningIcon,
                            juce::String (u8"还有插件没能加载"),
                            juce::String (u8"仍有 ") + juce::String (still)
                                + juce::String (u8" 个插件无法加载：\n")
                                + names.joinIntoString ("\n")
                                + juce::String (u8"\n\n它们在图里已经标红；"
                                                u8"可以右键手动替换，或下次打开工程时再指定文件。"));
                        return;
                    }

                    self->ShowLoadWarnings (load_warnings);
                });
        });

    AttachShortcuts (*_missing_plugin_dialog);
    _missing_plugin_dialog->centreWithSize (780, 440);
    august::ui::ShowWindowFaded (*_missing_plugin_dialog);
}

void MainComponent::RecoverFromHungPluginStateRestore()
{
    //==========================================================================
    // （用户："加载 ...Awe of the Bloom.jhost 就炸了，卡在这里"）。
    // 现场：日志停在 `plugin state restore begin: DSK SFz player (3716 chars)`，
    // 进程 200 秒不返回 —— 第三方插件的 setStateInformation 卡死了。宿主没有
    // 任何手段给这种同步调用设超时（见 AppSettings.h），所以只能"事后补救"：
    // 引擎在进入恢复前会写一条待定标记（落盘），正常返回才清。
    // 这里读到标记 = 上次就是死在这件事上 → 拉黑该插件，本次照常打开工程。
    //==========================================================================
    if (_hung_restore_checked)
        return;
    // 加载中不消费：标记正是"当前正在恢复某插件"的临时状态，此刻读到它
    // 一定是误判（真正的残留标记只可能出现在"刚启动、还没加载工程"的时候）。
    if (_project_loading)
        return;
    _hung_restore_checked = true;

    //==========================================================================
    // （用户 P0-4）：**实例化**卡死的残留标记（与音色恢复同构）。
    // 上次 createPluginInstance 没返回 → 进程被杀 → 这个 token 拉黑，
    // 本次直接不实例化它（工程能打开、其余轨道正常），告知一次即可。
    //==========================================================================
    if (const auto create_token = august::ConsumePendingPluginCreateHang();
        create_token.isNotEmpty())
    {
        const auto create_name = create_token.upToFirstOccurrenceOf ("|", false, false);
        august::AppLog::Log ("startup: last run died while creating plugin '" + create_token
                             + "' -> added to create-skip list");
        juce::String body;
        body << juce::String (u8"上次加载工程时，插件「") << create_name
             << juce::String (u8"」在**创建实例**这一步没有返回（程序被强制结束）。\n\n"
                              u8"本次不再加载它：那个节点会留空并标红，其它轨道照常工作 —— "
                              u8"这样工程至少能打开。\n\n"
                              u8"需要重试：先更新 / 重装该插件，然后在节点图上右键它 →"
                              u8"「允许重新尝试加载这个插件」。");
        auto* create_window = new juce::AlertWindow (juce::String (u8"上次卡在创建插件"),
                                                     body,
                                                     juce::MessageBoxIconType::WarningIcon);
        create_window->addButton (juce::String (u8"知道了"), 1,
                                  juce::KeyPress (juce::KeyPress::returnKey));
        create_window->enterModalState (true, nullptr, true);
    }

    const auto token = august::ConsumePendingPluginStateRestoreHang();
    if (token.isEmpty())
        return;

    const auto name = token.upToFirstOccurrenceOf ("|", false, false);
    august::AppLog::Log ("startup: last run died while restoring plugin state of '" + token
                         + "' -> added to skip list");

    juce::String body;
    body << juce::String (u8"上次加载工程时，插件「") << name
         << juce::String (u8"」的音色恢复没有返回（程序被强制结束）。\n\n"
                          u8"本次已把它加入「跳过状态恢复」名单：插件照常加载、照常出声，"
                          u8"但音色会回到默认值。\n\n"
                          u8"需要重试：节点图里右键该插件 →「重新载入插件状态」。");

    auto* window = new juce::AlertWindow (juce::String (u8"上次卡在恢复插件音色"),
                                          body, juce::MessageBoxIconType::WarningIcon);
    window->addButton (juce::String (u8"知道了"), 1,
                       juce::KeyPress (juce::KeyPress::returnKey));
    // 一个工程里可能有多个插件都会卡死：给一次"全都别恢复"的出口，
    // 免得用户为了 5 个插件被强杀 5 次。
    window->addButton (juce::String (u8"下次打开跳过全部插件音色"), 0,
                       juce::KeyPress (juce::KeyPress::escapeKey));

    juce::Component::SafePointer<MainComponent> safe (this);
    window->enterModalState (true,
                             juce::ModalCallbackFunction::create (
                                 [safe] (int result)
                                 {
                                     if (result == 0 && safe != nullptr)
                                         safe->_skip_all_plugin_state_next_load = true;
                                 }),
                             true);
}

void MainComponent::MaybeWarnAboutTeardownCrash()
{
    if (_teardown_crash_warning_shown)
        return;
    _teardown_crash_warning_shown = true;

    const auto crashed_plugin = august::GetLastTeardownCrashPlugin();
    if (crashed_plugin.isEmpty())
        return;

    // 只提示一次：说完就清掉（下次退出若又崩，会重新写上）。
    august::SetLastTeardownCrashPlugin (juce::String());

    // ★ （用户截图）：旧版本把**内置节点**的析构失败也记成"插件崩溃"
    // （典型：`Track Audio Out`），于是每次启动都弹一次"请升级或移除插件" ——
    // 而它根本不是插件，用户无从处理。引擎侧已改成只上报第三方插件；
    // 这里再兜一层：遇到已知的内置节点名就**静默丢弃**，不再弹。
    const bool looks_internal =
        crashed_plugin.equalsIgnoreCase ("Track Audio Out")
        || crashed_plugin.equalsIgnoreCase ("Group Audio Out")
        || crashed_plugin.equalsIgnoreCase ("Audio In")
        || crashed_plugin.equalsIgnoreCase ("Midi In")
        || crashed_plugin.equalsIgnoreCase ("August Instrument")
        || crashed_plugin.startsWith ("node ")
        || crashed_plugin.containsIgnoreCase ("graph teardown");

    if (looks_internal)
    {
        august::AppLog::Log ("startup: dropped stale internal-node teardown record '"
                             + crashed_plugin + "' (not a plugin; nothing for the user to do)");
        return;
    }

    august::AppLog::Log ("startup: reported teardown crash of plugin '" + crashed_plugin + "'");

    juce::AlertWindow::showMessageBoxAsync (
        juce::MessageBoxIconType::WarningIcon,
        u8"上次退出：插件崩溃已被拦下",
        juce::String (u8"上次关闭程序时，插件「") + crashed_plugin
            + juce::String (u8"」在**卸载**阶段崩溃了。\n\n"
                            u8"这个崩溃发生在插件自己的卸载代码里（不是 August 的问题），"
                            u8"以前会连带把整个程序一起带崩；现在已被拦下，程序可以正常退出。\n\n"
                            u8"建议：把它**升级到最新版**，或从工程里把它**移除**——"
                            u8"否则每次退出都会走一次这个崩溃（虽然不会再影响程序退出）。"));
}


//==============================================================================
// 三个"手动面"共用的自动化录制入口。
// · 轨道头旋钮        -> target = "track:<id>:volume|pan" / "plugin:<轨>:<节点>:<参数>"
// · 节点图参数旋钮    -> target = "plugin:<轨>:<节点>:<参数>"（值取归一化 0..1）
// · 插件原生界面手势  -> 同上
// 行为与的约定完全一致：**只给已有片段赋值**（不新建片段），
// 只在播放头落在该片段时间范围内时写，拍位以片段起点为参照。
//==============================================================================
void MainComponent::WriteAutomationFromManualEdit (const juce::String& target, double value01)
{
    //==========================================================================
    // （用户："自动化依旧被控制，极小幅度变化后又被控制"）：
    // 旧实现要求**先打开「● 写自动化」**才会把手动操作录下来。用户没开这个开关时：
    // · 手动操作不写控制点 -> "录不进去"；
    // · 遮挡只在"识别出手动"时生效 400ms，然后曲线接管 -> "动一下又被拽回"。
    // 改成主流 DAW 的 **Touch 语义**：**播放中动手 = 想录下来**，不必先开开关。
    // 安全性由 `WriteAutomationPointAtBeat` 保证 —— 它**只给已存在的同目标片段赋值**，
    // 绝不凭空新建曲线，所以"试听时顺手拧一下"最多给已有曲线补一个点。
    // 「● 写自动化」开关仍然有用且更彻底：打开后**所有曲线都不再被应用**
    //（见 AudioEngine::SetAutomationWriting），适合"我想完全手动听一下"的场合。
    //==========================================================================
    if (target.isEmpty() || ! _audio_engine.IsPlaying())
        return;

    // 节流：拖动旋钮每秒几十个事件，每个事件都写会触发同样多的全量快照重建。
    const double now_ms = (double) juce::Time::getMillisecondCounter();
    if (now_ms - _last_automation_write_ms < 60.0)
        return;
    _last_automation_write_ms = now_ms;

    const double beat = juce::jmax (0.0, _audio_engine.GetPlayheadBeats());
    // 曲线量纲：音量/插件参数 = 0..1；声像的曲线是 0..1（内部再 ×2-1）。
    double curve = value01;
    if (target.startsWith ("track:") && target.endsWith (":pan"))
        curve = (value01 + 1.0) * 0.5;

    _model.BeginUndoTransaction ("record automation");
    _model.WriteAutomationPointAtBeat (target, beat, juce::jlimit (0.0, 1.0, curve));
}


// （补齐 DAW 差距 · MIDI 导出）：把工程写成标准 .mid。
// 只导**乐器轨**的 MIDI 片段（音频轨没有 MIDI；Pattern 嵌套内容 v1 不展开）。
// （用户："录音又没录了" + "减少不必要的弹窗"）：三档，
// **只在需要用户行动时**才打扰他。
// ① 真失败（链路坏了 / 目标轨没了）-> 弹错误（必须让人看见，否则又回到"没反应"）；
// ② 警告（片段已落，但录到的是静音）-> 弹一次，告诉用户去哪修默认输入设备；
// ③ 正常成功                        -> **不弹**（时间线上出现新片段就是反馈）。
//==========================================================================
void MainComponent::ReportAudioRecordingResult()
{
    const juce::String error = _audio_engine.TakeAudioRecordError();
    const juce::String warning = _audio_engine.TakeAudioRecordWarning();

    if (error.isNotEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::WarningIcon,
            juce::String (u8"录音提示 · 音频没有成功"),
            juce::String (u8"音频录制：") + error);
        return;
    }

    const int clip_id = _audio_engine.GetLastRecordedClipId();
    if (clip_id <= 0)
        return;   // 本次不是音频录制（MIDI 录制由另一条链路处理）

    const double seconds = _audio_engine.GetAudioRecordedSampleCount()
                           / juce::jmax (1.0, (double) _audio_engine.GetWaveformSampleRate());
    august::AppLog::Log ("audio record: clip " + juce::String (clip_id) + " ready ("
                         + juce::String (seconds, 1) + " s)"
                         + (warning.isNotEmpty() ? " [silent]" : ""));

    // 只有"录到了静音"才弹（片段已落，但要用户去修输入设备）。
    // 正常成功**不弹**：时间线上多了一个片段，用户看得见。
    if (warning.isNotEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::WarningIcon,
            juce::String (u8"录音提示 · 音频没有录到声音"),
            juce::String (u8"音频录制：") + warning + juce::String (u8"\n")
                         + juce::String (u8"（片段 #") + juce::String (clip_id)
                         + juce::String (u8" 仍然落在轨道上了，你可以先看看它有多长。）"));
    }
}

//==========================================================================
// （用户要求"把说明书也放到程序主界面"）：内嵌说明书窗口。
// 同时只开一个；关掉只是隐藏（下次打开不再重新读文件解析）。
//==========================================================================
void MainComponent::OpenManual (const juce::String& section)
{
    if (_manual_window != nullptr)
    {
        // _manual_window 的静态类型是 juce::DocumentWindow，跳章节要转成 ManualWindow。
        if (section.isNotEmpty())
            if (auto* manual = dynamic_cast<august::ManualWindow*> (_manual_window.get()))
                manual->JumpToSection (section);
        ActivateToolTabOrWindow ("manual", true);
        return;
    }
    _manual_window = std::make_unique<august::ManualWindow> (juce::String(), section);
    DockWindowContent ("manual", juce::String (u8"说明书"), *_manual_window, "right", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("manual");
                           _manual_window.reset();
                       });
    august::AppLog::Log ("manual: window opened"
                         + (section.isNotEmpty() ? " (section=" + section + ")" : juce::String()));
}

//==========================================================================
// （用户："让用户能更简单地使用 MCP"）：
// 不再要求用户自己去找文档、手写 JSON —— 设置窗口里两个按钮就能做完。
// MakeMcpClientConfig：生成**复制即可粘贴**的客户端配置，路径全部用真实值
// （exe 位置 + 当前工程；没存过盘就给占位路径，注释里说明要改）。
// 刻意只给 stdio 那一条（所有标准 MCP 客户端都支持）；TCP 连活宿主的写法
// 各客户端不同，放在使用说明里讲，避免"复制了却连不上"。
//==========================================================================
juce::String MainComponent::MakeMcpClientConfig() const
{
    // JSON 字符串里反斜杠要写成两个。
    auto jstr = [] (const juce::String& s)
    {
        return s.replace (juce::String (u8"\\"), juce::String (u8"\\\\"));
    };

    const auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
    const bool has_project = _current_project_file != juce::File();
    const juce::String project = has_project
                                     ? jstr (_current_project_file.getFullPathName())
                                     : juce::String (u8"D:\\\\work\\\\song.jhost");

    juce::String out;
    out << "{\n"
        << "  \"mcpServers\": {\n"
        << "    \"august\": {\n"
        << "      \"command\": \"" << jstr (exe.getFullPathName()) << "\",\n"
        << "      \"args\": [\"--mcp\", \"" << project << "\"]\n"
        << "    }\n"
        << "  }\n"
        << "}\n";

    august::AppLog::Log ("mcp: client config generated (project "
                         + (has_project ? _current_project_file.getFileName()
                                        : juce::String (u8"<未保存>"))
                         + ")");
    return out;
}

void MainComponent::OpenMcpManual()
{
    if (_mcp_manual_window != nullptr)
    {
        ActivateToolTabOrWindow ("mcp_manual", true);
        return;
    }
    _mcp_manual_window = std::make_unique<august::ManualWindow> (
        juce::String (u8"MCP使用说明.md"));
    DockWindowContent ("mcp_manual", juce::String (u8"MCP 说明"), *_mcp_manual_window, "right", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("mcp_manual");
                           _mcp_manual_window.reset();
                       });
    august::AppLog::Log ("mcp: manual window opened");
}

//==========================================================================
// （用户要求"做一个界面让用户可以和 AI 工具对话和指派任务"）。
// 复用 MCP 工具表（44 个）作为 AI 的"手"：模型给出 tool_calls → 我们在
// 消息线程里调 McpToolRegistry::Call → 结果回填给模型 → 继续。
// 因此 AI 能做的事和外部 MCP 客户端**完全一致**，没有第二套实现。
//==========================================================================
void MainComponent::EnsureAiServer()
{
    if (_ai_server == nullptr)
    {
        _ai_session = std::make_unique<mcp::McpSession> (_model, &_audio_engine);
        // 活宿主里禁止换工程（与 TCP 活会话同一条约定）。
        _ai_session->SetAllowProjectLoad (false);
        _ai_server = std::make_unique<mcp::McpServer> (*_ai_session);
        _ai_server->RegisterBuiltinTools();
        august::AppLog::Log ("ai: tool server ready ("
                             + juce::String (_ai_server->GetTools().GetNumTools()) + " tools)");
    }
    _ai_session->SetProjectPath (_current_project_file);
}

std::vector<august::ai::AiToolSpec> MainComponent::BuildAiToolSpecs()
{
    EnsureAiServer();

    std::vector<august::ai::AiToolSpec> specs;
    if (_ai_server == nullptr)
        return specs;

    const auto& tools = _ai_server->GetTools().GetAllTools();
    specs.reserve (tools.size());
    for (const auto& tool : tools)
    {
        august::ai::AiToolSpec spec;
        spec.name = tool.name;
        spec.description = tool.description;
        spec.parameters = tool.input_schema;
        spec.read_only = tool.read_only;
        spec.destructive = tool.destructive;
        specs.push_back (std::move (spec));
    }
    return specs;
}

juce::String MainComponent::BuildAiProjectContext()
{
    EnsureAiServer();
    if (_ai_server == nullptr)
        return {};

    // 让模型每次都拿到"现在的工程长什么样"：用户可能在聊天期间自己拖了片段。
    const auto summary = _ai_server->GetTools().Call (*_ai_session,
                                                      "project_get_summary", juce::var());
    return august::mcp::ToPrettyText (summary);
}

void MainComponent::OpenAiChat()
{
    EnsureAiServer();

    if (_ai_window != nullptr)
    {
        _ai_window->ReloadSettings();
        _ai_window->SwitchProject (_current_project_file);
        ActivateToolTabOrWindow ("aichat", true);
        return;
    }

    auto window = std::make_unique<august::AiChatWindow> (
        [this] { return BuildAiToolSpecs(); },
        [this] (const juce::String& name, const juce::var& arguments)
        {
            EnsureAiServer();   // 顺带刷新工程路径（可能刚另存为）
            if (_ai_server == nullptr)
            {
                auto fail = august::mcp::Obj();
                august::mcp::Set (fail, "ok", false);
                august::mcp::Set (fail, "error", "no_server");
                august::mcp::Set (fail, "message",
                                  juce::String (u8"AI 工具服务没有初始化。"));
                return fail;
            }
            return _ai_server->GetTools().Call (*_ai_session, name, arguments);
        },
        [this] { return BuildAiProjectContext(); },
        _current_project_file);

    _ai_window = std::move (window);
    DockWindowContent ("aichat", juce::String (u8"AI 助手"), *_ai_window, "right", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("aichat");
                           _ai_window.reset();
                       });
    august::AppLog::Log ("ai: chat window opened");
}

void MainComponent::ExportProjectToMidi()
{
    auto chooser = std::make_unique<juce::FileChooser> (
        juce::String (u8"导出 MIDI"),
        juce::File::getSpecialLocation (juce::File::userHomeDirectory).getChildFile ("export.mid"),
        "*.mid");
    auto* chooser_ptr = chooser.get();
    _pending_choosers.push_back (std::move (chooser));

    chooser_ptr->launchAsync (juce::FileBrowserComponent::saveMode,
                              [this] (const juce::FileChooser& fc)
                              {
                                  auto file = fc.getResult();
                                  if (file.getFullPathName().isEmpty())
                                      return;
                                  if (file.getFileExtension().isEmpty())
                                      file = file.withFileExtension (".mid");

                                  const auto notes = august::CollectProjectMidiNotes (_model);
                                  const auto mpe_events = august::CollectProjectMpeEvents (_model);
                                  juce::String message;
                                  bool warn = false;
                                  if (notes.empty() && mpe_events.empty())
                                  {
                                      message = juce::String (u8"这个工程里没有可导出的 MIDI 音符"
                                                              u8"（只有乐器轨上的 MIDI 片段会被导出）。");
                                      warn = true;
                                  }
                                  else
                                  {
                                      const auto err = august::WriteMidiFile (
                                          file, _model.GetBpm(), _model.GetTimeSigNum(),
                                          _model.GetTimeSigDen(), notes, mpe_events);
                                      warn = err.isNotEmpty();
                                      message = err.isNotEmpty()
                                          ? err
                                          : (juce::String (u8"已导出 ") + juce::String ((int) notes.size())
                                             + juce::String (u8" 个音符到：\n") + file.getFullPathName());
                                  }
                                  august::AppLog::Log ("export midi: " + file.getFullPathName()
                                                       + (warn ? " (warn)" : " OK"));
                                  juce::AlertWindow::showMessageBoxAsync (
                                      warn ? juce::MessageBoxIconType::WarningIcon
                                           : juce::MessageBoxIconType::InfoIcon,
                                      "Export MIDI", message);
                              });
}

//==============================================================================
// （重构）：导出结果对话框文案收拢到一处。
// · 只按**实际写出的文件指标**描述：勾了标准化但没生效/没到目标都如实写；
// · 真峰值贴近 0 dBTP 时不再给"正常"结论（测评报告 6.3）。
//==============================================================================
juce::String BuildExportSummaryMessage (const juce::String& path,
                                        const august::AudioEngine::ExportStats& stats,
                                        bool normalize_requested, bool limiter_enabled,
                                        const juce::String& extension, bool& warn_out)
{
    warn_out = august::AudioEngine::ExportStatsLookBroken (stats)
               || august::AudioEngine::ExportStatsHasMasterRedline (stats);
    juce::String message = "Exported: " + path + "\n\n";
    message << "时长 " << juce::String (stats.seconds, 2) << " 秒（含尾音）"
            << " · 峰值 " << juce::String (stats.peak, 4)
            << " · RMS " << juce::String (stats.rms, 4)
            << "\n削顶样本 " << juce::String (stats.clipped_percent, 2) << "%"
            << " · 直流 " << juce::String (stats.dc_offset, 4)
            << " · MIDI 事件 " << juce::String (stats.midi_events);
    if (! limiter_enabled)
        message << "\n\n不限幅导出：已按整段峰值归一化到合法上限"
                   "（各时刻相对动态保持不变）。";
    if (stats.loudness.valid)
    {
        message << "\n\nIntegrated "
                << juce::String (stats.loudness.integrated_lufs, 1)
                << " LUFS · True Peak "
                << juce::String (stats.loudness.true_peak_dbtp, 1)
                << " dBTP · LRA "
                << juce::String (stats.loudness.lra, 1) << " LU";
        if (normalize_requested)
        {
            if (extension == "wav" && stats.loudness_normalized)
            {
                const double actual = stats.loudness.integrated_lufs;
                if (std::abs (actual - (-14.0)) <= 0.3)
                    message << "\n（已做线性增益 " << juce::String (stats.loudness_gain_db, 2)
                            << " dB：实测 " << juce::String (actual, 1)
                            << " LUFS，真峰值 " << juce::String (stats.loudness.true_peak_dbtp, 1)
                            << " dBTP）";
                else
                    message << "\n（为不突破 -1 dBTP 真峰值上限，实际线性调整 "
                            << juce::String (stats.loudness_gain_db, 2)
                            << " dB：实测 " << juce::String (actual, 1)
                            << " LUFS，未完全到 -14 LUFS）";
            }
            else if (extension != "wav")
            {
                message << "\n\n响度标准化只支持 WAV，本次 " << extension.toUpperCase()
                        << " 导出未应用。";
            }
            else
            {
                message << "\n\n响度标准化未能应用（详见导出日志）。";
            }
        }
    }
    else if (normalize_requested)
    {
        message << "\n\n响度标准化只支持 WAV，本次未应用。";
    }

    if (warn_out)
    {
        message << "\n\n⚠ 结果需要留意：";
        if (stats.loudness.valid && stats.loudness.true_peak_dbtp > -0.1)
            message << "\n· 真峰值 " << juce::String (stats.loudness.true_peak_dbtp, 1)
                    << " dBTP 已贴近/超过 0 dBTP：样本即使没削顶，重采样/编码后仍可能削波；"
                       "建议把总线拉低 0.5–1 dB 或开限幅器";
        if (stats.clipped_percent > 1.0)
            message << "\n· 削顶样本偏高 = 插件输出电平太大（或声部只叠加不释放）";
        if (stats.peak < 0.001f)
            message << "\n· 峰值过低 = 音符可能没送到插件 / 音频路径被打死";
        if (std::fabs (stats.dc_offset) > 0.02)
            message << "\n· 直流偏移偏大 = 可能有声部只叠加不释放";
    }
    else
    {
        message << "\n\n峰值、真峰值与削顶都在安全范围。";
    }
    return message;
}

//==============================================================================
// 导出保存对话框 + 渲染（从 ExportProject 的菜单回调里抽出：
// MP3 需要先确认 LAME 编码器可用，再进入保存对话框）。
//==============================================================================
void MainComponent::LaunchExportSaveDialog (const juce::String& extension)
{
    auto chooser = std::make_unique<juce::FileChooser> (
        "Export " + extension.toUpperCase(),
        juce::File::getSpecialLocation (juce::File::userHomeDirectory)
            .getChildFile ("export." + extension),
        "*." + extension);
    auto* chooser_ptr = chooser.get();
    _pending_choosers.push_back (std::move (chooser));

    chooser_ptr->launchAsync (juce::FileBrowserComponent::saveMode,
                              [this, extension] (const juce::FileChooser& fc)
                              {
                                  auto file = fc.getResult();
                                  if (file.getFullPathName().isNotEmpty())
                                  {
                                      if (file.getFileExtension().isEmpty())
                                          file = file.withFileExtension ("." + extension);

                                      // 导出是同步长任务，至少让用户看到
                                      // "在渲染 / 在测响度"，不要界面一片死寂。
                                      juce::String error;
                                      {
                                          august::ui::ScopedBusyOverlay busy (
                                              *this, juce::String (u8"正在导出"),
                                              juce::String (u8"准备离线渲染…"));
                                          busy.Step (juce::String (u8"渲染整曲（导出期间音频设备暂停）…"));
                                          _audio_engine.SetExportLoudnessTarget (
                                              _export_normalize_lufs ? -14.0 : 0.0);
                                          error = _audio_engine.RenderProjectToFile (file);
                                          _audio_engine.SetExportLoudnessTarget (0.0);
                                          if (error.isEmpty())
                                              busy.Step (juce::String (u8"测量响度 / 真峰值…"));
                                      }
                                      august::AppLog::Log ("export: " + file.getFullPathName()
                                                           + (error.isNotEmpty() ? " ERROR: " + error : juce::String()));
                                      juce::String message;
                                      bool warn = error.isNotEmpty();
                                      if (error.isNotEmpty())
                                      {
                                          message = error;
                                      }
                                      else
                                      {
                                          // 把导出结果的客观指标直接给用户看
                                          //（文案统一在 BuildExportSummaryMessage，按实际指标如实描述）。
                                          const auto stats = _audio_engine.GetLastExportStats();
                                          message = BuildExportSummaryMessage (
                                              file.getFullPathName(), stats,
                                              _export_normalize_lufs,
                                              august::GetExportLimiterEnabledSetting(),
                                              extension, warn);
                                      }
                                      // 【】标题只用 ASCII：
                                      // 之前这里塞了中文窄字面量，用户在
                                      // AlertWindow 标题栏看到的是乱码
                                      // （"Export Done (a□èV/2a□□a/4□a,.)"）。
                                      // 中文说明一律放正文（正文显示正常）。
                                      const juce::String title =
                                          error.isNotEmpty()
                                              ? juce::String ("Export Failed")
                                              : (warn ? juce::String ("Export Done - POSSIBLE PROBLEM")
                                                      : juce::String ("Export Done"));
                                      juce::AlertWindow::showMessageBoxAsync (
                                          warn ? juce::MessageBoxIconType::WarningIcon
                                               : juce::MessageBoxIconType::InfoIcon,
                                          title,
                                          message);
                                  }
                                  ClearFinishedChoosersAsync();
                              });
}

void MainComponent::ExportProject()
{
    juce::PopupMenu menu;
    menu.addItem (1, juce::String (u8"WAV 波形…"));
    menu.addItem (2, juce::String (u8"OGG…"));
    // MP3 导出已支持（需要外部 LAME 编码器；首次使用会提示选 lame.exe）。
    menu.addItem (3, juce::String (u8"MP3…"));
    // （补齐 DAW 差距 · MIDI 导出）：把工程的乐器轨音符写成标准 .mid。
    menu.addSeparator();
    menu.addItem (4, juce::String (u8"MIDI (.mid)...  导出乐器轨音符"));
    // （交付管线）：分轨导出（Stems）。
    menu.addItem (5, juce::String (u8"分轨导出（每轨一个 WAV）…"));

    // 导出参数直接放在导出菜单里，不必绕到设置页。
    menu.addSeparator();
    juce::PopupMenu bits_menu;
    const int bits = august::GetExportBitsPerSample();
    bits_menu.addItem (80, juce::String ("16 bit"), true, bits == 16);
    bits_menu.addItem (81, juce::String ("24 bit"), true, bits == 24);
    bits_menu.addItem (82, juce::String ("32 bit float"), true, bits == 32);
    menu.addSubMenu (juce::String (u8"WAV 位深"), bits_menu);
    juce::PopupMenu ogg_menu;
    const int q = august::GetExportOggQuality();
    for (int i = 0; i <= 10; i += 2)
        ogg_menu.addItem (83 + i / 2, juce::String (i), true, q == i);
    menu.addSubMenu (juce::String (u8"OGG 质量"), ogg_menu);
    // MP3 质量（需要 LAME 编码器；选项索引与 JUCE LAME 选项表一致）。
    juce::PopupMenu mp3_menu;
    const int mp3_q = august::GetExportMp3Quality();
    static const int kMp3QuickOptions[] = { 0, 2, 4, 18, 20, 23 };
    for (int i = 0; i < 6; ++i)
        mp3_menu.addItem (170 + i, august::Mp3QualityOptionLabel (kMp3QuickOptions[i]), true,
                          mp3_q == kMp3QuickOptions[i]);
    menu.addSubMenu (juce::String (u8"MP3 质量"), mp3_menu);
    menu.addItem (95, juce::String (u8"只导出循环片段"), true,
                  august::GetExportLoopOnly());
    // 导出后按 -14 LUFS 做线性标准化（流媒体平台的常见交付目标）。
    menu.addItem (96, juce::String (u8"按 -14 LUFS 标准化（流媒体）"), true,
                  _export_normalize_lufs);

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [this] (int result)
                        {
                            if (result <= 0)
                                return;

                            if (result == 80 || result == 81 || result == 82)
                            {
                                august::SetExportBitsPerSample (result == 80 ? 16
                                                               : result == 81 ? 24 : 32);
                                ShowToast (juce::String (u8"已设定位深"));
                                return;
                            }
                            if (result >= 83 && result <= 88)
                            {
                                august::SetExportOggQuality ((result - 83) * 2);
                                ShowToast (juce::String (u8"已设定 OGG 质量"));
                                return;
                            }
                            if (result >= 170 && result <= 175)
                            {
                                static const int kMp3QuickOptions[] = { 0, 2, 4, 18, 20, 23 };
                                const int opt = kMp3QuickOptions[result - 170];
                                august::SetExportMp3Quality (opt);
                                ShowToast (juce::String (u8"已设定 MP3 质量：")
                                           + august::Mp3QualityOptionLabel (opt));
                                return;
                            }
                            if (result == 95)
                            {
                                const bool on = ! august::GetExportLoopOnly();
                                august::SetExportLoopOnly (on);
                                ShowToast (on ? juce::String (u8"只导出循环片段")
                                             : juce::String (u8"导出整曲"));
                                return;
                            }
                            // -14 LUFS 标准化开关（会话内记忆）。
                            if (result == 96)
                            {
                                _export_normalize_lufs = ! _export_normalize_lufs;
                                ShowToast (_export_normalize_lufs
                                               ? juce::String (u8"导出后按 -14 LUFS 标准化")
                                               : juce::String (u8"已关闭响度标准化"));
                                return;
                            }

                            if (result == 5)
                            {
                                ExportProjectStems();
                                return;
                            }

                            if (result == 4)
                            {
                                ExportProjectToMidi();
                                return;
                            }

                            if (result == 3 && ! august::FindLameExecutable().existsAsFile())
                            {
                                // MP3 导出需要外部 LAME 编码器。只提示一次并记住用户
                                // 选的 lame.exe 路径（之后直接进入保存对话框）。
                                auto lame_chooser = std::make_unique<juce::FileChooser> (
                                    juce::String (u8"选择 LAME 编码器 (lame.exe)"),
                                    juce::File::getSpecialLocation (juce::File::userHomeDirectory),
                                    "*.exe");
                                auto* lame_ptr = lame_chooser.get();
                                _pending_choosers.push_back (std::move (lame_chooser));
                                lame_ptr->launchAsync (
                                    juce::FileBrowserComponent::openMode
                                        | juce::FileBrowserComponent::canSelectFiles,
                                    [this] (const juce::FileChooser& fc)
                                    {
                                        const auto picked = fc.getResult();
                                        if (picked.existsAsFile())
                                        {
                                            august::SetMp3LamePath (picked.getFullPathName());
                                            ShowToast (juce::String (u8"已记住 LAME 编码器位置"));
                                            // 不在这里清 chooser：保存对话框接替它，等保存回调
                                            // 结束时再统一异步清理（ClearChoosersLater 会清空整个表）。
                                            LaunchExportSaveDialog ("mp3");
                                        }
                                        else
                                        {
                                            ShowToast (juce::String (
                                                u8"未指定 LAME 编码器，已取消导出 MP3"));
                                            ClearFinishedChoosersAsync();
                                        }
                                    });
                                return;
                            }

                            LaunchExportSaveDialog (result == 1 ? "wav"
                                                    : result == 2 ? "ogg" : "mp3");
                        });
}

//==============================================================================
// （交付管线）：分轨导出。
// 目录选择 → 遮罩（逐轨更新步骤/明细）→ 结果对话框（文件数、总时长、Master 响度）。
// 渲染本身完全在消息线程同步跑，遮罩每导完一轨泵一次消息。
//==============================================================================
void MainComponent::ExportProjectStems()
{
    const auto default_folder = _current_project_file != juce::File()
        ? _current_project_file.getParentDirectory()
              .getChildFile (_current_project_file.getFileNameWithoutExtension() + "_stems")
        : juce::File::getSpecialLocation (juce::File::userHomeDirectory)
              .getChildFile ("August Stems");

    auto chooser = std::make_unique<juce::FileChooser> (juce::String (u8"选择分轨导出文件夹"),
                                                        default_folder, juce::String());
    auto* chooser_ptr = chooser.get();
    _pending_choosers.push_back (std::move (chooser));

    chooser_ptr->launchAsync (juce::FileBrowserComponent::openMode
                                  | juce::FileBrowserComponent::canSelectDirectories,
                              [this] (const juce::FileChooser& fc)
                              {
                                  const auto folder = fc.getResult();
                                  if (folder.getFullPathName().isEmpty())
                                  {
                                      ClearFinishedChoosersAsync();
                                      return;
                                  }

                                  juce::StringArray files;
                                  juce::String error;
                                  {
                                      august::ui::ScopedBusyOverlay busy (
                                          *this, juce::String (u8"正在导出分轨"),
                                          juce::String (u8"逐轨离线渲染（主总线 + 每条轨道）…"));
                                      if (auto* overlay = busy.Get())
                                          overlay->SetHint (juce::String (
                                              u8"轨道越多越久；导出期间音频设备暂停，请勿关闭程序。"));

                                      error = _audio_engine.RenderStemsToFolder (
                                          folder,
                                          [&busy] (int done, int total, const juce::String& label)
                                          {
                                              if (auto* overlay = busy.Get())
                                              {
                                                  overlay->SetStep (done, total);
                                                  overlay->SetDetail (label);
                                              }
                                              busy.Step (juce::String (u8"已导出 ")
                                                             + juce::String (done) + " / "
                                                             + juce::String (total),
                                                         total > 0 ? (double) done / (double) total
                                                                   : -1.0);
                                          },
                                          &files);
                                  }

                                  august::AppLog::Log ("export stems: " + folder.getFullPathName()
                                                       + (error.isNotEmpty()
                                                              ? " ERROR: " + error
                                                              : " OK (" + juce::String (files.size()) + " files)"));

                                  const auto stats = _audio_engine.GetLastExportStats();
                                  juce::String message;
                                  if (error.isNotEmpty())
                                  {
                                      message = error;
                                  }
                                  else
                                  {
                                      message = juce::String (u8"已导出 ") + juce::String (files.size())
                                                + juce::String (u8" 个 WAV 到：\n")
                                                + folder.getFullPathName()
                                                + juce::String (u8"\n\n总时长 ")
                                                + juce::String (stats.seconds, 1) + juce::String (u8" 秒");
                                      if (stats.loudness.valid)
                                          message << "\nMaster: Integrated "
                                                  << juce::String (stats.loudness.integrated_lufs, 1)
                                                  << " LUFS · True Peak "
                                                  << juce::String (stats.loudness.true_peak_dbtp, 1)
                                                  << " dBTP · LRA "
                                                  << juce::String (stats.loudness.lra, 1) << " LU";
                                      message << juce::String (u8"\n\n单轨 stem 不带主总线处理（限幅器），"
                                                              u8"拼回去应与 Master 基本一致。");
                                      if (august::GetExportLoopOnly())
                                          message << juce::String (u8"\n注意：当前打开了「只导出循环片段」。");
                                  }

                                  juce::AlertWindow::showMessageBoxAsync (
                                      error.isNotEmpty() ? juce::MessageBoxIconType::WarningIcon
                                                         : juce::MessageBoxIconType::InfoIcon,
                                      error.isNotEmpty() ? juce::String ("Export Stems Failed")
                                                         : juce::String ("Export Stems Done"),
                                      message);
                                  ClearFinishedChoosersAsync();
                              });
}

//==============================================================================
// 冻结 / 解冻（UI 侧：遮罩 + 结果提示）。
//==============================================================================
void MainComponent::FreezeTrackFromUi (int track_id)
{
    const auto track = _model.GetTrackAnywhere (track_id);
    if (! track.isValid())
        return;

    // 冻结文件放在工程同目录的 Freeze/<工程名>/；未保存的工程放临时目录。
    juce::File freeze_folder;
    if (_current_project_file != juce::File())
        freeze_folder = _current_project_file.getParentDirectory()
                            .getChildFile ("Freeze")
                            .getChildFile (_current_project_file.getFileNameWithoutExtension());
    else
        freeze_folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                            .getChildFile ("AugustFreeze")
                            .getChildFile (juce::String (juce::Random::getSystemRandom().nextInt()));

    const bool unsaved_project = (_current_project_file == juce::File());

    juce::String error;
    {
        august::ui::ScopedBusyOverlay busy (*this, juce::String (u8"正在冻结轨道"),
                                            juce::String (u8"渲染该轨（乐器 + 插入效果，推子前）…"));
        if (auto* overlay = busy.Get())
        {
            overlay->SetDetail (track.getProperty (juce::Identifier ("name")).toString());
            if (unsaved_project)
                overlay->SetHint (juce::String (u8"工程还没保存：冻结文件放在临时目录，"
                                                u8"保存工程后建议重新冻结。"));
        }
        error = _audio_engine.FreezeTrack (track_id, freeze_folder);
    }

    august::AppLog::Log ("freeze track: " + juce::String (track_id)
                         + (error.isNotEmpty() ? " ERROR: " + error : " OK"));

    if (error.isNotEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                                                juce::String ("Freeze Failed"), error);
        return;
    }

    if (auto* overlay_parent = getTopLevelComponent())
        overlay_parent->repaint();
    ShowToast (juce::String (u8"已冻结：") + track.getProperty (juce::Identifier ("name")).toString());

    if (unsaved_project)
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::InfoIcon,
            juce::String ("Track Frozen"),
            juce::String (u8"工程尚未保存，冻结音频放在临时目录：\n")
                + _audio_engine.GetFrozenFilePath (track_id).getFullPathName()
                + juce::String (u8"\n\n保存工程后该路径会被记住；换机器/清临时目录会导致冻结失效。"));
    }
}

void MainComponent::UnfreezeTrackFromUi (int track_id)
{
    const auto error = _audio_engine.UnfreezeTrack (track_id);
    august::AppLog::Log ("unfreeze track: " + juce::String (track_id)
                         + (error.isNotEmpty() ? " ERROR: " + error : " OK"));
    if (error.isNotEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                                                juce::String ("Unfreeze Failed"), error);
        return;
    }

    // 冻结 WAV 保留在磁盘上（用户可能还要手动用）；不在这里删。
    if (auto* overlay_parent = getTopLevelComponent())
        overlay_parent->repaint();
    ShowToast (juce::String (u8"已解冻"));
}

int MainComponent::DebugWaveformDividerY (int which)
{
    if (_waveform_window == nullptr)
        return -1;
    if (auto* display = dynamic_cast<WaveformDisplayComponent*> (
            _waveform_window->getContentComponent()))
        return display->DebugDividerY (which);
    return -1;
}

// e 探针用：把波形显示组件的状态转出来（组件是本文件的私有类）。
juce::Component* MainComponent::DebugGetWaveformDisplay()
{
    if (_waveform_window == nullptr)
        return nullptr;
    return _waveform_window->getContentComponent();
}

juce::String MainComponent::DebugWaveformLegendInfo()
{
    if (_waveform_window == nullptr)
        return {};
    auto* display = dynamic_cast<WaveformDisplayComponent*> (
        _waveform_window->getContentComponent());
    if (display == nullptr)
        return {};
    return "scroll=" + juce::String (display->DebugLegendScroll())
         + " content=" + juce::String (display->DebugLegendContentHeight())
         + " view=" + juce::String (display->DebugLegendViewportHeight())
         + " hits=" + juce::String (display->DebugLegendHitCount())
         + " sources=" + juce::String (display->DebugLegendSourceCount());
}

void MainComponent::DebugWaveformScroll (float delta_y)
{
    if (_waveform_window == nullptr)
        return;
    if (auto* display = dynamic_cast<WaveformDisplayComponent*> (
            _waveform_window->getContentComponent()))
        display->DebugScrollLegend (delta_y);
}

void MainComponent::ShowWaveformWindow()
{
    if (_waveform_window != nullptr)
    {
        ActivateToolTabOrWindow ("waveform", true);
        return;
    }

    _waveform_window = std::make_unique<WaveformWindow> (
        _audio_engine, _model, [this]
        {
            if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("waveform");
            _waveform_window.reset();
        });
    DockWindowContent ("waveform", juce::String (u8"波形"), *_waveform_window, "right", true, true,
                       [this]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab ("waveform");
                           _waveform_window.reset();
                       });
}

void MainComponent::resized()
{
    auto area = getLocalBounds();
    _transport_bar.setBounds (area.removeFromTop (kTransportBarHeight));
    if (_tabbed_shell != nullptr)
        _tabbed_shell->setBounds (area);
    LayoutMainEditor();
}

void MainComponent::LayoutMainEditor()
{
    auto area = _main_editor_host.getLocalBounds();
    if (area.isEmpty())
        return;
    // 左侧轨道栏宽度可拖拽；夹在限定范围内，
    // 保证时间线始终留得下操作空间（窗口变窄时自动收回）。
    const int max_w = juce::jmin (kTrackListWidthMax, juce::jmax (kTrackListWidthMin, _main_editor_host.getWidth() - 260));
    _track_list_width = juce::jlimit (kTrackListWidthMin, max_w, _track_list_width);
    auto left = area.removeFromLeft (_track_list_width);
    _track_list.setBounds (left);
    _header_divider.SetCurrentWidth (_track_list_width);
    _header_divider.setBounds (left.getRight() - 3, area.getY(), 6, area.getHeight());
    _header_divider.toFront (false);
    _timeline.setBounds (area);
}

// 把一个现成的窗口内容接进标签页（窗口壳留在后台当内容的主人，不上桌面）。
void MainComponent::DockWindowContent (const juce::String& type, const juce::String& title,
                                       juce::DocumentWindow& win, const juce::String& home,
                                       bool stretch, bool closable, std::function<void()> onCloseRequest)
{
    auto* content = win.getContentComponent();
    _tool_windows[type] = &win;
    ToolDockInfo info;
    info.title = title;
    info.default_home = home;
    info.stretch = stretch;
    info.closable = closable;
    info.on_close = std::move (onCloseRequest);
    _tool_dock_info[type] = std::move (info);

    // 「独立窗口」作为每个工具的归属选项。新窗仍挂在桌面上、不搬内容；
    // 其余选项沿用原来的标签页路径。
    const auto resolved_home = ResolveToolBrowserHome (type, home);
    if (resolved_home == "float")
    {
        if (content != nullptr)
        {
            if (content->getParentComponent() != &win)
                win.juce::Component::addChildComponent (content);
            content->setVisible (true);
            win.resized();
        }
        ShowToolWindowStandalone (win, true);
        return;
    }

    win.removeFromDesktop();
    // 保持"可见"标志为真（壳仍持有内容、老探针据此判断窗口开着），但不挂到桌面。
    win.setVisible (true);
    if (content != nullptr)
    {
        win.removeChildComponent (content);
        content->setVisible (true);
    }
    if (_tabbed_shell != nullptr)
        _tabbed_shell->openTab (type, title, content, resolved_home, stretch, closable,
                                _tool_dock_info[type].on_close);
}

void MainComponent::DockOwnedWindow (const juce::String& type, const juce::String& title,
                                     std::unique_ptr<juce::DocumentWindow> window,
                                     const juce::String& home, bool stretch)
{
    if (window == nullptr)
        return;
    if (_tabbed_shell != nullptr)
        _tabbed_shell->closeTab (type);
    _docked_owned_windows[type] = std::move (window);
    auto* w = _docked_owned_windows[type].get();
    // （崩溃根因）：SF2 预置浏览器的「确定/取消」会调用自己的 RequestClose，
    // 旧实现里它靠 `delete this` 收尾 —— 托管成标签页后主窗口还持有它，这一删就在
    // 标签页里留下悬垂内容指针（之后一拖分割线 layout 调 setVisible 就崩）。
    // 这里接管关闭：关标签页 + 异步回收窗口（不在 RequestClose 自己的调用栈里 delete）。
    // 内置乐器 + 独立窗口也走同一套关闭接管。
    auto close_owned = [this, type, w]
    {
        if (_tabbed_shell != nullptr) _tabbed_shell->closeTab (type);
        juce::Component::SafePointer<MainComponent> safe (this);
        juce::MessageManager::callAsync ([safe, type, w]
        {
            if (safe == nullptr)
                return;
            auto it = safe->_docked_owned_windows.find (type);
            if (it != safe->_docked_owned_windows.end() && it->second.get() == w)
                safe->_docked_owned_windows.erase (it);
        });
    };
    if (auto* sf2 = dynamic_cast<august::Sf2PresetBrowserWindow*> (w))
        sf2->SetCloseHandler (close_owned);
    if (auto* inst = dynamic_cast<august::InstrumentWindow*> (w))
        inst->SetCloseHandler (close_owned);
    DockWindowContent (type, title, *w, home, stretch, true,
                       [this, type]
                       {
                           if (_tabbed_shell != nullptr) _tabbed_shell->closeTab (type);
                           _docked_owned_windows.erase (type);
                       });
}

//==============================================================================
// 「独立窗口」归属三项辅助
//==============================================================================
void MainComponent::ShowToolWindowStandalone (juce::DocumentWindow& win, bool recentre)
{
    if (! win.isOnDesktop())
        win.addToDesktop (juce::ComponentPeer::windowAppearsOnTaskbar
                          | juce::ComponentPeer::windowHasDropShadow
                          | juce::ComponentPeer::windowIsResizable);
    if (win.getWidth() < 120 || win.getHeight() < 80)
        win.setSize (juce::jmax (520, win.getWidth()), juce::jmax (360, win.getHeight()));
    const auto* display = juce::Desktop::getInstance().getDisplays()
                              .getDisplayForRect (win.getBounds());
    if (recentre || display == nullptr)
        win.centreWithSize (win.getWidth(), win.getHeight());
    win.setVisible (true);
    win.toFront (true);
}

void MainComponent::DetachToolToStandalone (const juce::String& type)
{
    if (_tabbed_shell == nullptr || ! _tabbed_shell->hasTab (type))
        return;
    auto* content = _tabbed_shell->getTabContent (type);
    auto it = _tool_windows.find (type);
    auto* win = it != _tool_windows.end() ? it->second.getComponent() : nullptr;
    _tabbed_shell->closeTab (type);
    if (win == nullptr)
        return;
    if (content != nullptr)
    {
        if (content->getParentComponent() != nullptr)
            content->getParentComponent()->removeChildComponent (content);
        if (content->getParentComponent() != win)
            win->juce::Component::addChildComponent (content);
        content->setVisible (true);
    }
    win->resized();
    ShowToolWindowStandalone (*win, true);
}

void MainComponent::DockExistingTool (const juce::String& type, const juce::String& home)
{
    auto info_it = _tool_dock_info.find (type);
    auto win_it = _tool_windows.find (type);
    auto* win = win_it != _tool_windows.end() ? win_it->second.getComponent() : nullptr;
    if (win == nullptr || info_it == _tool_dock_info.end() || _tabbed_shell == nullptr)
        return;
    juce::String target_home = home;
    if (! _tabbed_shell->hasBrowser (target_home))
        target_home = ResolveToolBrowserHome (type, info_it->second.default_home);
    if (target_home == "float" || ! _tabbed_shell->hasBrowser (target_home))
        target_home = "center";
    if (_tabbed_shell->hasTab (type))
    {
        _tabbed_shell->moveTabToBrowser (type, target_home);
        return;
    }
    if (auto* content = win->getContentComponent())
    {
        win->removeChildComponent (content);
        win->removeFromDesktop();
        win->setVisible (true);   // 老探针语义：窗口壳仍算打开
        content->setVisible (true);
        _tabbed_shell->openTab (type, info_it->second.title, content, target_home,
                                info_it->second.stretch, info_it->second.closable,
                                info_it->second.on_close);
    }
}

void MainComponent::ActivateToolTabOrWindow (const juce::String& type, bool stretch)
{
    if (_tabbed_shell != nullptr && _tabbed_shell->hasTab (type))
    {
        _tabbed_shell->activateTab (type, stretch);
        return;
    }
    auto it = _tool_windows.find (type);
    if (auto* win = it != _tool_windows.end() ? it->second.getComponent() : nullptr)
        ShowToolWindowStandalone (*win, false);
}

juce::String MainComponent::DebugTopBarState() const
{
    juce::StringArray names;
    for (int i = 0; i < _transport_bar.getNumChildComponents(); ++i)
        if (auto* b = dynamic_cast<juce::TextButton*> (_transport_bar.getChildComponent (i)))
            if (b->isVisible() && b->getButtonText().isNotEmpty())
                names.add (b->getButtonText());
    return names.joinIntoString (juce::String (" / "));
}

august::NodeGraphEditorComponent* MainComponent::DebugGetNodeGraphEditor() noexcept
{
    return _node_graph_editor.getComponent();
}

juce::DocumentWindow* MainComponent::DebugGetDockedOwnedWindow (const juce::String& type) noexcept
{
    auto it = _docked_owned_windows.find (type);
    return it == _docked_owned_windows.end() ? nullptr : it->second.get();
}

//==============================================================================
// （用户第 1 项）：撤销 / 重做。
// 设计取舍：
// · 只走 `ProjectModel::_undo_manager`，不自己维护命令栈 —— 模型里每一处写属性都
// 已经带了 `&_undo_manager`，重复实现必然与模型脱节；
// · 撤销会**整棵子树替换**（childAdded/childRemoved），所以执行后统一做一次
// "引擎按模型重建 + 轨道/时间线重建 + 按钮状态刷新"，不依赖增量同步的时序。
//==============================================================================
bool MainComponent::HandleUndoShortcut (const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    if (! (mods.isCommandDown() || mods.isCtrlDown()))
        return false;

    const int code = key.getKeyCode();
    const auto is_letter = [code] (juce_wchar L)
    {
        return code == (int) L || code == (int) juce::CharacterFunctions::toUpperCase (L);
    };

    if (is_letter ('z'))
    {
        // Ctrl+Z = 撤销；Ctrl+Shift+Z = 重做（macOS/Windows 双习惯都覆盖）。
        PerformUndoRedo (! mods.isShiftDown());
        ShowToast (mods.isShiftDown() ? juce::String (u8"已重做") : juce::String (u8"已撤销"));
        return true;
    }
    if (is_letter ('y'))
    {
        PerformUndoRedo (false);
        ShowToast (juce::String (u8"已重做"));
        return true;
    }
    return false;
}

void MainComponent::PerformUndoRedo (bool is_undo)
{
    if (is_undo)
    {
        if (! _model.CanUndo())
        {
            RefreshUndoRedoState();
            return;
        }
        _model.Undo();
    }
    else
    {
        if (! _model.CanRedo())
        {
            RefreshUndoRedoState();
            return;
        }
        _model.Redo();
    }

    // ① 引擎按新模型重建（片段/音符快照 + 各轨输出参数）。
    _audio_engine.RefreshPlaybackStateAfterLoad();
    // ② 界面：轨道行、时间线、走带栏都跟着模型走。
    _track_list.RefreshRowsFromModel();
    _timeline.repaint();   // 时间线是 ValueTree 监听器，模型换过之后 repaint 即可
    _transport_bar.RefreshFromModel();
    // ③ 按钮可用状态。
    RefreshUndoRedoState();
    repaint();
}

void MainComponent::RefreshUndoRedoState()
{
    const bool can_undo = _model.CanUndo();
    const bool can_redo = _model.CanRedo();
    if (can_undo == _last_can_undo && can_redo == _last_can_redo)
        return;

    _last_can_undo = can_undo;
    _last_can_redo = can_redo;
    _transport_bar.SetUndoRedoState (can_undo, can_redo);
}

bool MainComponent::HandleSaveShortcut (const juce::KeyPress& key)
{
    // （用户要求）：Ctrl+S = 存回**当前工程**（不弹对话框）；
    // Ctrl+Shift+S = 另存为。
    // 用 getKeyCode() 而不是 KeyPress::operator==：JUCE 把字母键的 keyCode 统一成
    // 大写，直接比字符更直观，也免得被"修饰键比较"的细节绊住。
    const auto code = key.getKeyCode();
    if (code == 'S' || code == 's')
    {
        const auto mods = key.getModifiers();
        if (mods.isCommandDown())          // Windows 上 command == Ctrl
        {
            if (mods.isShiftDown())
            {
                SaveProjectAs();
                ShowToast (juce::String (u8"另存为"));
            }
            else
            {
                SaveProjectToCurrent();
                ShowToast (juce::String (u8"已保存"));
            }
            return true;
        }
    }
    return false;
}

void MainComponent::AttachShortcuts (juce::Component& window)
{
    // 每个编辑器窗口都是独立的顶层窗口，按键只会在自己的窗口内冒泡，
    // 不会跨窗口跑到主界面 —— 所以要把同一个监听器挂到每个窗口上，
    // 否则"在钢琴窗里按 Ctrl+S"会没反应。
    window.addKeyListener (this);
}

bool MainComponent::keyStateChanged (bool isKeyDown)
{
    ignoreUnused (isKeyDown);
    // Tab 松开→恢复普通模式（常驻切割开关不受影响）。
    if (_tab_cut_held && ! juce::KeyPress::isKeyCurrentlyDown (juce::KeyPress::tabKey))
    {
        _tab_cut_held = false;
        _timeline.SetTabCutHeld (false);
        _transport_bar.SetClipCutToggleState (_timeline.IsCutActive());
    }
    return false;
}

bool MainComponent::keyPressed (const juce::KeyPress& key, juce::Component*)
{
    // 挂在编辑器窗口上的 KeyListener：只认 Ctrl+S 系与撤销/重做。
    // 别的键一律返回 false 放行 —— 一旦这里把空格也吃掉，
    // 钢琴窗/Pattern 的"空格试听"就失效了（监听器先于窗口自己的 keyPressed 被调用）。
    if (HandleUndoShortcut (key))
        return true;
    return HandleSaveShortcut (key);
}

bool MainComponent::keyPressed (const juce::KeyPress& key)
{
    //==========================================================================
    // （用户："现在 ~(·) 还是没用"）：
    // 我以为把它"提到钢琴分支之前"就好了，实际上它只是移到了
    // **键盘钢琴整段之后** —— 钢琴开着时那段会 `return false`，函数直接返回，
    // 后面的判定永远执行不到。而且它排在用户自定义快捷键之后：只要有人把某个
    // 动作绑到了 `~`，这里就被抢走。
    // 现在放在**函数第一行**、并接受 '`' / '~' / VK 192 / 文本字符四种来源。
    // 文本输入不受影响：TextEditor 有焦点时按键根本不会传到 MainComponent。
    //==========================================================================
    if (august::IsMinimapToggleKey (key.getKeyCode(), key.getTextCharacter()))
    {
        ToggleTimelineMinimap();
        return true;
    }

    // 按住 Tab = 临时切割模式（松开恢复普通）。
    // 文本输入框有焦点时不抢 Tab（保留焦点导航）。
    if (key.getKeyCode() == juce::KeyPress::tabKey && ! key.getModifiers().isAnyModifierKeyDown())
    {
        auto* focused = juce::Component::getCurrentlyFocusedComponent();
        if (focused != nullptr && dynamic_cast<juce::TextEditor*> (focused) != nullptr)
            return false;
        _tab_cut_held = true;
        _timeline.SetTabCutHeld (true);
        _transport_bar.SetClipCutToggleState (_timeline.IsCutActive());
        return true;
    }

    // 浏览器全屏时 Esc 退出（焦点不在外壳上也能退出）。
    if (key == juce::KeyPress::escapeKey && _tabbed_shell != nullptr
        && _tabbed_shell->isBrowserFullscreen())
    {
        _tabbed_shell->setBrowserFullscreen ({}, false);
        return true;
    }

    // 用户自定义键优先于内置默认（未配置的动作走下面原逻辑）。
    if (HandleConfiguredShortcut (key))
        return true;
    if (HandleUndoShortcut (key))
        return true;
    if (HandleSaveShortcut (key))
        return true;

    // （用户第 2 项）：Esc 退出片段切割模式，按钮跟着弹起
    //（否则用户会一直处于"点片段就切开"的状态，以为是 bug）。
    if (key.getKeyCode() == juce::KeyPress::escapeKey && _timeline.IsClipCutMode())
    {
        _timeline.SetClipCutMode (false);
        _transport_bar.SetClipCutToggleState (false);
        ShowToast (juce::String (u8"退出切割"));
        return true;
    }

    // （用户要求“把说明书放到程序主界面”）：**F1 = 说明书**（主流软件的帮助键）。
    // 若电脑键盘钢琴开着，F1/F2 已被占用为“降/升八度”，这里就不抢（避免两个功能互相打架）；
    // 那种情况用 Ctrl+H 或顶栏「文件」组里的「说明书」按钮。
    if (key == juce::KeyPress::F1Key && ! _keyboard_piano_enabled)
    {
        OpenManual();
        ShowToast (juce::String (u8"说明书"));
        return true;
    }
    if (key == juce::KeyPress ('h', juce::ModifierKeys::ctrlModifier, 0))
    {
        OpenManual();
        ShowToast (juce::String (u8"说明书"));
        return true;
    }


    // （用户要求）：空格 = 播放/停止（恢复原来的习惯），
    // 延音踏板改成回车（键盘钢琴的 IsHandledKey 里已把 spaceKey 换成 returnKey）。
    // 空格放在"钢琴吃键"之前，保证任何模式下空格都还能播放/停止。
    if (key == juce::KeyPress::spaceKey)
    {
        // 主界面空格 = 整曲播放语义：清除 Pattern/Segment 焦点与循环区。
        const bool was_playing = _audio_engine.IsPlaying();
        if (_audio_engine.IsAuditioning())
            _audio_engine.StopAudition();
        if (! was_playing)
            _audio_engine.ClearFocusMode();
        _audio_engine.SetPlaying (! was_playing);
        // （用户："停止/播放底下不用显示小弹窗"）：
        // 播放/停止按钮本身就会变字，空格再弹一条 1.1 秒提示纯属多余。
        return true;
    }

    //==========================================================================
    // （用户要求）：电脑键盘钢琴开着的时候，把它的键"吃掉" ——
    // 字母/箭头/回车（延音）等不触发别的快捷键。
    // 实际的 MIDI 由 timerCallback 里的 PollKeyboardPiano() 轮询生成
    //（按下与松开走同一条路，不会漏 keyUp）。
    // · 带 Ctrl/Alt 的组合键**不**吃（Ctrl+S / Ctrl+C 等照旧）；
    // · Shift 不吃（它正是"重音 127"的修饰键）。
    //==========================================================================
    if (_keyboard_piano_enabled)
    {
        const auto mods = key.getModifiers();
        if (! mods.isCommandDown() && ! mods.isAltDown()
            && august::KeyboardPiano::IsHandledKey (key.getKeyCode()))
            return true;
        return false;
    }

    //==========================================================================
    // （用户："看看数字键可不可以变成什么快捷键"）：
    // 数字键 = 最常用的"看一眼/换一手"动作，全部无修饰键、可重复按。
    // 1 选择工具   2 切割工具   3 节拍器     4 全局概览   5 波形
    // 6 总览       7 操作清单   8 快捷键设置 9 AI 助手    0 说明书
    // 文字输入时不会走到这里（TextEditor 自己吃掉按键）；键盘钢琴只吃字母，
    // 数字仍然可用 —— 但钢琴分支在其后，所以这里先于钢琴处理，开着钢琴也生效。
    //==========================================================================
    if (key.getModifiers().isAnyModifierKeyDown() == false)
    {
        const int digit = key.getKeyCode();
        if (digit >= '0' && digit <= '9')
        {
            switch (digit)
            {
                case '1':
                    _timeline.SetClipCutMode (false);
                    _transport_bar.SetClipCutToggleState (false);
                    ShowToast (juce::String (u8"选择工具"));
                    break;
                case '2': {
                    const bool now = ! _timeline.IsClipCutMode();
                    _timeline.SetClipCutMode (now);
                    _transport_bar.SetClipCutToggleState (now);
                    ShowToast (now ? juce::String (u8"切割工具") : juce::String (u8"选择工具"));
                    break; }
                case '3': {
                    const bool now = ! _audio_engine.IsMetronomeEnabled();
                    _audio_engine.SetMetronomeEnabled (now);
                    _transport_bar.SetMetronomeToggleState (now);
                    ShowToast (now ? juce::String (u8"节拍器：开") : juce::String (u8"节拍器：关"));
                    break; }
                case '4':
                    ToggleTimelineMinimap();
                    break;
                case '5': ShowWaveformWindow(); break;
                case '6': OpenMixerOverview(); break;
                case '7': OpenOperationLog(); break;
                case '8': OpenShortcutSettings(); break;
                case '9': OpenAiChat(); break;
                case '0': OpenManual(); break;
                default: break;
            }
            return true;
        }
    }


    // 主界面统一的 Delete/Backspace —— 先删选中的片段，
    // 没有片段选中时删选中的轨道（钢琴窗 / 节点图 / Pattern 各自有自己的
    // keyPressed，不会被这里抢走）。
    if (key.getKeyCode() == juce::KeyPress::deleteKey
        || key.getKeyCode() == juce::KeyPress::backspaceKey)
    {
        if (_timeline.DeleteSelectedClips())
        {
            ShowToast (juce::String (u8"已删除片段"));
            return true;
        }
        if (_track_list.DeleteSelectedTracks())
        {
            ShowToast (juce::String (u8"删除轨道"));
            return true;
        }
    }
    return false;
}

//==============================================================================
// 探针用：设置 / 清除固定频段假数据（跨 TU 可见）。
//==============================================================================
namespace august
{
void DebugInjectSpectrumBands (std::vector<std::vector<float>> bands, int num_bands)
{
    g_debug_spectrum_bands = std::move (bands);
    g_debug_spectrum_num_bands = num_bands;
}
void DebugClearSpectrumBands()
{
    g_debug_spectrum_bands.clear();
    g_debug_spectrum_num_bands = 0;
}
} // namespace august

// 文件浏览器 / 插件库共用的“双击音频文件 → 导入到目标轨”逻辑。
void MainComponent::HandleFileBrowserImport (const juce::File& file)
{
    // 目标轨道：第一条音频轨；没有则退到第一条 pattern 轨（它们都放音频片段）。
    int target_track = -1;
    int fallback_track = -1;
    const auto tracks = _model.GetTracksTree();
    if (tracks.isValid())
    {
        for (const auto& track : tracks)
        {
            const auto track_type = (august::TrackType) (int) track.getProperty (kPropTrackType);
            const int track_id = (int) track.getProperty (kPropTrackId);
            if (track_type == august::TrackType::kAudio)
            {
                target_track = track_id;
                break;
            }
            if (fallback_track < 0 && track_type == august::TrackType::kPattern)
                fallback_track = track_id;
        }
    }
    if (target_track < 0)
        target_track = fallback_track;

    if (target_track <= 0)
    {
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::WarningIcon, u8"没有可用的轨道",
            u8"先新建一条音频轨，或直接把文件拖到已有的音轨上。");
        return;
    }

    const double beat = juce::jmax (0.0, _audio_engine.GetPlayheadBeats());
    if (_timeline.ImportAudioFileAt (target_track, beat, file) <= 0)
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::WarningIcon, u8"导入失败",
            u8"无法解码该音频文件（详见运行日志）。");
}
