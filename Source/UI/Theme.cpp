#include "Theme.h"
#include "AppSettings.h"

#include <algorithm>
#include <cmath>

namespace august::ui {

namespace {
// 当前预设索引（GetPresetCount() = 自定义）。用函数内静态，避免全局构造顺序问题。
int& CurrentRef()
{
    static int current = -1;
    return current;
}

// 自定义配色（进程内唯一）。
ThemePalette& CustomRef()
{
    static ThemePalette custom;
    static bool loaded = false;
    return custom;   // 由 LoadCustomFromSettings 填充（首次访问在 Base() 里保证）
}

bool& CustomLoadedRef()
{
    static bool loaded = false;
    return loaded;
}

AmbienceSettings& AmbienceRef()
{
    static AmbienceSettings s;
    return s;
}

// 氛围灯的运行状态。
struct AmbienceState
{
    float level_db = -100.0f;   // 平滑后的响度
    float amount = 0.0f;        // 平滑后的混合量 0..1
    float painted = -1.0f;      // 上次画到覆盖层上的混合量（变化才重绘）
    double last_ms = 0.0;
    bool loaded = false;
};
AmbienceState& StateRef()
{
    static AmbienceState s;
    return s;
}

//==============================================================================
// 第 109 轮：空间渐变覆盖层。每个顶层 DocumentWindow 挂一个（透明、不吃鼠标），
// paint 时按当前混合量画一层渐变 —— 这就是用户要的"空间上的渐变"。
//==============================================================================
class AmbienceOverlay final : public juce::Component
{
public:
    AmbienceOverlay()
    {
        setInterceptsMouseClicks (false, false);
        setOpaque (false);
        setWantsKeyboardFocus (false);
    }

    void paint (juce::Graphics& g) override
    {
        august::ui::Theme::PaintAmbienceOverlay (g, getLocalBounds().toFloat());
    }
};

struct OverlayEntry
{
    juce::Component::SafePointer<juce::Component> window;
    std::unique_ptr<AmbienceOverlay> overlay;
};

std::vector<OverlayEntry>& OverlayList()
{
    static std::vector<OverlayEntry> list;
    return list;
}

float DbToNorm (float db)
{
    // 静音 floor：-60 dB。再低就当没声音。
    constexpr float floor_db = -60.0f;
    return juce::jlimit (0.0f, 1.0f, (db - floor_db) / (0.0f - floor_db));
}
} // namespace

//==============================================================================
bool august::ui::Theme::IsLight() noexcept
{
    return Current().canvas_bg.getBrightness() > 0.55f;
}

juce::Colour august::ui::Theme::ClipFill (juce::Colour data_colour) noexcept
{
    const auto opaque = data_colour.withAlpha (1.0f);
    if (! IsLight())
        return data_colour.withAlpha (0.55f);
    // 亮主题：以车道底色为主体，只掺 28% 数据色 —— 保留"这轨是什么颜色"的信息，
    // 但不再是一大块饱和蓝压在浅色画布上（用户截图里的"影响看"）。
    return Current().lane_a.interpolatedWith (opaque, 0.28f);
}

juce::Colour august::ui::Theme::ReadableTextOn (juce::Colour background) noexcept
{
    const float luma = 0.299f * background.getFloatRed()
                       + 0.587f * background.getFloatGreen()
                       + 0.114f * background.getFloatBlue();
    return luma > 0.55f ? juce::Colours::black.withAlpha (0.86f)
                        : juce::Colours::white.withAlpha (0.94f);
}

std::vector<ThemePalette>& august::ui::Theme::Presets()
{
    static std::vector<ThemePalette> presets = []
    {
        std::vector<ThemePalette> v;

        auto make = [] (juce::String name) { ThemePalette p; p.name = std::move (name); return p; };

        // 0 = 现在这套（用户要求"现在这个设为一个预设"）。改成主题后必须**完全
        // 保持原样**，否则老用户会觉得"一升级颜色就变了"。
        {
            auto p = make (juce::String (u8"默认（深灰）"));
            p.window_bg = juce::Colour (0xff1c1c1c);
            p.panel_bg = juce::Colour (0xff232323);
            p.control_bg = juce::Colour (0xff2b2b2b);
            p.control_on = juce::Colour (0xff3a6ea5);
            p.text = juce::Colour (0xffe0e0e0);
            p.dim_text = juce::Colour (0xff9a9a9a);
            p.accent = juce::Colour (0xff64c8ff);
            p.canvas_bg = juce::Colour (0xff161616);
            p.lane_a = juce::Colour (0xff1c1c1c);
            p.lane_b = juce::Colour (0xff202020);
            p.grid_line = juce::Colour (0xff2e2e2e);
            p.row_tint = juce::Colour (0x3a4a90d9);
            p.group_header = juce::Colour (0xff3a4450);
            p.group_header_text = juce::Colour (0xffc9d6e2);
            p.track_header_bg = juce::Colour (0xff252525);
            p.row_alt = juce::Colour (0xff1f1f1f);
            p.selection = juce::Colour (0xff3a6ea5);
            p.ruler_bg = juce::Colour (0xff1a1a1a);
            p.clip_wave = juce::Colour (0xffcfd8e3);
            p.danger = juce::Colour (0xffe0544a);
            p.warning = juce::Colour (0xffe0a23a);
            p.success = juce::Colour (0xff4caf6a);
            v.push_back (p);
        }

        // 1 = 午夜蓝（蓝灰，长时间盯屏更柔和）。
        {
            auto p = make (juce::String (u8"午夜蓝"));
            p.window_bg = juce::Colour (0xff141a24);
            p.panel_bg = juce::Colour (0xff1a2230);
            p.control_bg = juce::Colour (0xff243044);
            p.control_on = juce::Colour (0xff2f6ea8);
            p.text = juce::Colour (0xffdfe6ef);
            p.dim_text = juce::Colour (0xff8fa3bb);
            p.accent = juce::Colour (0xff6cc4ff);
            p.canvas_bg = juce::Colour (0xff101620);
            p.lane_a = juce::Colour (0xff161e2a);
            p.lane_b = juce::Colour (0xff1a2434);
            p.grid_line = juce::Colour (0xff2a3a4e);
            p.row_tint = juce::Colour (0x3a6cc4ff);
            p.group_header = juce::Colour (0xff31506e);
            p.group_header_text = juce::Colour (0xffcfe2f5);
            p.track_header_bg = juce::Colour (0xff1f2a38);
            p.row_alt = juce::Colour (0xff1d2531);
            p.selection = juce::Colour (0xff2f6ea8);
            p.ruler_bg = juce::Colour (0xff131a24);
            p.clip_wave = juce::Colour (0xffcfe2f5);
            p.danger = juce::Colour (0xffe0605a);
            p.warning = juce::Colour (0xffe2a94a);
            p.success = juce::Colour (0xff4fb383);
            v.push_back (p);
        }

        // 2 = 暖褐（低饱和暖色，晚上不刺眼）。
        {
            auto p = make (juce::String (u8"暖褐"));
            p.window_bg = juce::Colour (0xff221d19);
            p.panel_bg = juce::Colour (0xff2a231d);
            p.control_bg = juce::Colour (0xff352c24);
            p.control_on = juce::Colour (0xff8a6a3f);
            p.text = juce::Colour (0xffe6dccd);
            p.dim_text = juce::Colour (0xffa89680);
            p.accent = juce::Colour (0xffe0a44a);
            p.canvas_bg = juce::Colour (0xff1b1713);
            p.lane_a = juce::Colour (0xff221c17);
            p.lane_b = juce::Colour (0xff28211a);
            p.grid_line = juce::Colour (0xff3a2f24);
            p.row_tint = juce::Colour (0x3ac8994a);
            p.group_header = juce::Colour (0xff5a4a35);
            p.group_header_text = juce::Colour (0xfff0e4cf);
            p.track_header_bg = juce::Colour (0xff2b241d);
            p.row_alt = juce::Colour (0xff262019);
            p.selection = juce::Colour (0xff8a6a3f);
            p.ruler_bg = juce::Colour (0xff1d1813);
            p.clip_wave = juce::Colour (0xfff0e4cf);
            p.danger = juce::Colour (0xffd9604a);
            p.warning = juce::Colour (0xffdda24a);
            p.success = juce::Colour (0xff7aa858);
            v.push_back (p);
        }

        // 3 = 浅灰（亮色，强光环境下看得清）。
        {
            auto p = make (juce::String (u8"浅灰（亮）"));
            p.window_bg = juce::Colour (0xffd8d8d8);
            p.panel_bg = juce::Colour (0xffe6e6e6);
            p.control_bg = juce::Colour (0xfff2f2f2);
            // 第 176 轮（UI 评审 P1-A）：浅色选中态原来只有 ~1.02:1，选中行几乎看不出来。
            p.control_on = juce::Colour (0xffa9c9ec);
            p.text = juce::Colour (0xff1d1d1d);
            // 第 115 轮：浅色预设的次要文字再加深一档（用户："有的字体还是偏浅"）。
            p.dim_text = juce::Colour (0xff3d3d3d);
            p.accent = juce::Colour (0xff2a6fb0);
            p.canvas_bg = juce::Colour (0xffeaeaea);
            p.lane_a = juce::Colour (0xfff3f3f3);
            p.lane_b = juce::Colour (0xffe9e9e9);
            p.grid_line = juce::Colour (0xffbbbbbb);
            p.row_tint = juce::Colour (0x3a2a6fb0);
            p.group_header = juce::Colour (0xffb9cfe4);
            p.group_header_text = juce::Colour (0xff16324a);
            p.track_header_bg = juce::Colour (0xffececec);
            p.row_alt = juce::Colour (0xffe4e4e4);
            p.selection = juce::Colour (0xff6fa3d8);
            p.ruler_bg = juce::Colour (0xffe2e2e2);
            p.clip_wave = juce::Colour (0xff3a4a5a);
            // 亮色主题的状态色比暗色主题深一档（按 WCAG 对比度实测 3.5~4.4）。
            p.danger = juce::Colour (0xffc0392b);
            p.warning = juce::Colour (0xffa86a12);
            p.success = juce::Colour (0xff2e7d4f);
            v.push_back (p);
        }

        return v;
    }();
    return presets;
}

int august::ui::Theme::GetPresetCount()
{
    return (int) Presets().size();
}

const ThemePalette& august::ui::Theme::GetPreset (int index)
{
    auto& v = Presets();
    return v[(size_t) juce::jlimit (0, (int) v.size() - 1, index)];
}

juce::String august::ui::Theme::GetPresetName (int index)
{
    if (index >= GetPresetCount())
        return juce::String (u8"自定义");
    return GetPreset (index).name;
}

int august::ui::Theme::GetCurrentIndex()
{
    int& current = CurrentRef();
    if (current < 0)
    {
        // ★ 自定义 = GetPresetCount()，所以上限要放到 count（第 108 轮）。
        current = juce::jlimit (0, GetPresetCount(), GetThemePresetSetting());
        if (current >= GetPresetCount() && ! CustomLoadedRef())
            LoadCustomFromSettings();
    }
    return current;
}

void august::ui::Theme::SetCurrentIndex (int index)
{
    const int clamped = juce::jlimit (0, GetPresetCount(), index);
    CurrentRef() = clamped;
    if (clamped >= GetPresetCount())
        LoadCustomFromSettings();
    SetThemePresetSetting (clamped);

    NotifyChanged();
}

void august::ui::Theme::LoadFromSettings()
{
    CurrentRef() = juce::jlimit (0, GetPresetCount(), GetThemePresetSetting());
    if (CurrentRef() >= GetPresetCount())
        LoadCustomFromSettings();
    LoadAmbience();
}

//==============================================================================
// 自定义配色：序列化成一串 ARGB（顺序 = 槽位表顺序，加槽位要往后追加）。
//==============================================================================
int august::ui::Theme::GetSlotCount()
{
    return (int) august::ui::ThemeSlot::success + 1;
}

ThemeSlot august::ui::Theme::SlotAt (int index)
{
    return (ThemeSlot) juce::jlimit (0, GetSlotCount() - 1, index);
}

juce::String august::ui::Theme::GetSlotName (ThemeSlot slot)
{
    switch (slot)
    {
        case august::ui::ThemeSlot::window_bg:         return juce::String (u8"窗口底色");
        case august::ui::ThemeSlot::panel_bg:          return juce::String (u8"面板 / 工具条");
        case august::ui::ThemeSlot::control_bg:        return juce::String (u8"按钮 / 输入框");
        case august::ui::ThemeSlot::control_on:        return juce::String (u8"点亮 / 选中态");
        case august::ui::ThemeSlot::text:              return juce::String (u8"主文字");
        case august::ui::ThemeSlot::dim_text:          return juce::String (u8"次要文字");
        case august::ui::ThemeSlot::accent:            return juce::String (u8"强调色 / 播放头");
        case august::ui::ThemeSlot::canvas_bg:         return juce::String (u8"画布底色");
        case august::ui::ThemeSlot::lane_a:            return juce::String (u8"轨道底色 A");
        case august::ui::ThemeSlot::lane_b:            return juce::String (u8"轨道底色 B");
        case august::ui::ThemeSlot::grid_line:         return juce::String (u8"网格线");
        case august::ui::ThemeSlot::row_tint:          return juce::String (u8"调内行 / 高亮条");
        case august::ui::ThemeSlot::group_header:      return juce::String (u8"分组头");
        case august::ui::ThemeSlot::group_header_text: return juce::String (u8"分组头文字");
        case august::ui::ThemeSlot::track_header_bg:   return juce::String (u8"轨道行头");
        case august::ui::ThemeSlot::row_alt:           return juce::String (u8"轨道行交替");
        case august::ui::ThemeSlot::selection:         return juce::String (u8"选中高亮");
        case august::ui::ThemeSlot::ruler_bg:          return juce::String (u8"标尺底色");
        case august::ui::ThemeSlot::clip_wave:         return juce::String (u8"片段内图形");
        case august::ui::ThemeSlot::danger:            return juce::String (u8"危险 / 录音红");
        case august::ui::ThemeSlot::warning:           return juce::String (u8"警告 / 静音橙");
        case august::ui::ThemeSlot::success:           return juce::String (u8"正常 / 播放绿");
        default:                           return {};
    }
}

juce::Colour august::ui::Theme::GetSlotColour (const ThemePalette& p, ThemeSlot slot)
{
    switch (slot)
    {
        case august::ui::ThemeSlot::window_bg:         return p.window_bg;
        case august::ui::ThemeSlot::panel_bg:          return p.panel_bg;
        case august::ui::ThemeSlot::control_bg:        return p.control_bg;
        case august::ui::ThemeSlot::control_on:        return p.control_on;
        case august::ui::ThemeSlot::text:              return p.text;
        case august::ui::ThemeSlot::dim_text:          return p.dim_text;
        case august::ui::ThemeSlot::accent:            return p.accent;
        case august::ui::ThemeSlot::canvas_bg:         return p.canvas_bg;
        case august::ui::ThemeSlot::lane_a:            return p.lane_a;
        case august::ui::ThemeSlot::lane_b:            return p.lane_b;
        case august::ui::ThemeSlot::grid_line:         return p.grid_line;
        case august::ui::ThemeSlot::row_tint:          return p.row_tint;
        case august::ui::ThemeSlot::group_header:      return p.group_header;
        case august::ui::ThemeSlot::group_header_text: return p.group_header_text;
        case august::ui::ThemeSlot::track_header_bg:   return p.track_header_bg;
        case august::ui::ThemeSlot::row_alt:           return p.row_alt;
        case august::ui::ThemeSlot::selection:         return p.selection;
        case august::ui::ThemeSlot::ruler_bg:          return p.ruler_bg;
        case august::ui::ThemeSlot::clip_wave:         return p.clip_wave;
        case august::ui::ThemeSlot::danger:            return p.danger;
        case august::ui::ThemeSlot::warning:           return p.warning;
        case august::ui::ThemeSlot::success:           return p.success;
        default:                           return {};
    }
}

namespace {
void AssignSlot (ThemePalette& p, ThemeSlot slot, juce::Colour c)
{
    switch (slot)
    {
        case august::ui::ThemeSlot::window_bg:         p.window_bg = c; break;
        case august::ui::ThemeSlot::panel_bg:          p.panel_bg = c; break;
        case august::ui::ThemeSlot::control_bg:        p.control_bg = c; break;
        case august::ui::ThemeSlot::control_on:        p.control_on = c; break;
        case august::ui::ThemeSlot::text:              p.text = c; break;
        case august::ui::ThemeSlot::dim_text:          p.dim_text = c; break;
        case august::ui::ThemeSlot::accent:            p.accent = c; break;
        case august::ui::ThemeSlot::canvas_bg:         p.canvas_bg = c; break;
        case august::ui::ThemeSlot::lane_a:            p.lane_a = c; break;
        case august::ui::ThemeSlot::lane_b:            p.lane_b = c; break;
        case august::ui::ThemeSlot::grid_line:         p.grid_line = c; break;
        case august::ui::ThemeSlot::row_tint:          p.row_tint = c; break;
        case august::ui::ThemeSlot::group_header:      p.group_header = c; break;
        case august::ui::ThemeSlot::group_header_text: p.group_header_text = c; break;
        case august::ui::ThemeSlot::track_header_bg:   p.track_header_bg = c; break;
        case august::ui::ThemeSlot::row_alt:           p.row_alt = c; break;
        case august::ui::ThemeSlot::selection:         p.selection = c; break;
        case august::ui::ThemeSlot::ruler_bg:          p.ruler_bg = c; break;
        case august::ui::ThemeSlot::clip_wave:         p.clip_wave = c; break;
        case august::ui::ThemeSlot::danger:            p.danger = c; break;
        case august::ui::ThemeSlot::warning:           p.warning = c; break;
        case august::ui::ThemeSlot::success:           p.success = c; break;
        default: break;
    }
}
} // namespace

ThemePalette& august::ui::Theme::Custom()
{
    if (! CustomLoadedRef())
        LoadCustomFromSettings();
    return CustomRef();
}

const ThemePalette& august::ui::Theme::Base()
{
    if (GetCurrentIndex() >= GetPresetCount())
        return Custom();
    return GetPreset (GetCurrentIndex());
}

void august::ui::Theme::SetSlotColour (ThemeSlot slot, juce::Colour colour, bool notify)
{
    auto& custom = Custom();
    AssignSlot (custom, slot, colour);

    // 改自定义色 = 用户显然想用自定义配色（否则改了看不见，会被当成"没反应"）。
    if (GetCurrentIndex() < GetPresetCount())
    {
        CurrentRef() = GetPresetCount();
        SetThemePresetSetting (GetPresetCount());
    }

    SaveCustomToSettings();
    if (notify)
        NotifyChanged();
}

void august::ui::Theme::LoadCustomFromSettings()
{
    auto& custom = CustomRef();
    const auto base = GetPreset (0);   // 缺省值 = 默认深灰
    custom = base;
    custom.name = juce::String (u8"自定义");

    const auto raw = GetThemeCustomSetting();
    juce::StringArray parts;
    parts.addTokens (raw, ",", "");
    for (int i = 0; i < GetSlotCount() && i < parts.size(); ++i)
    {
        const auto token = parts[i].trim();
        if (token.isEmpty())
            continue;
        const juce::uint32 argb = (juce::uint32) token.getHexValue32();
        AssignSlot (custom, SlotAt (i), juce::Colour (argb));
    }

    CustomLoadedRef() = true;
}

void august::ui::Theme::SaveCustomToSettings()
{
    juce::StringArray parts;
    for (int i = 0; i < GetSlotCount(); ++i)
        parts.add (juce::String::formatted ("%08x",
                                            (unsigned) GetSlotColour (CustomRef(), SlotAt (i))
                                                .getARGB()));

    SetThemeCustomSetting (parts.joinIntoString (","));
}

//==============================================================================
// 氛围灯
//==============================================================================
AmbienceSettings& august::ui::Theme::Ambience()
{
    if (! StateRef().loaded)
        LoadAmbience();
    return AmbienceRef();
}

juce::Colour august::ui::Theme::AmbienceColourAt (float position01)
{
    const auto& a = Ambience();
    const float t = juce::jlimit (0.0f, 1.0f, position01);
    if (a.gradient == 0)
        return a.colour_a;
    if (a.gradient == 2)
    {
        // 水平：中间最亮（a→b→a），与"垂直"在观感上区分开。
        const float m = t <= 0.5f ? t * 2.0f : (1.0f - t) * 2.0f;
        return a.colour_a.interpolatedWith (a.colour_b, m);
    }
    // 垂直（按调色板顺序取样）。
    return a.colour_a.interpolatedWith (a.colour_b, t);
}

float august::ui::Theme::GetAmbienceBlend() noexcept
{
    return StateRef().amount;
}

float august::ui::Theme::GetAmbienceLevelDb() noexcept
{
    return StateRef().level_db;
}

// 第 109 轮：某个响度对应的"变色程度"。引擎（UpdateAmbienceLevelDb）与设置页的
// 曲线预览共用这一份公式。
float august::ui::Theme::AmbienceAmountForDb (float db)
{
    const auto& amb = Ambience();
    if (amb.mode == 0)
        return db >= amb.threshold_db ? 1.0f : 0.0f;

    const float norm = DbToNorm (db);
    const float hi = juce::jlimit (0.05f, 1.0f, DbToNorm (amb.max_db));
    const float scaled = juce::jlimit (0.0f, 1.0f, norm / juce::jmax (0.05f, hi));
    // "衰减曲线"：指数 > 1 = 只有很响才明显变色；< 1 = 稍响就变色。
    return std::pow (scaled, juce::jlimit (0.2f, 4.0f, amb.curve_exp));
}

//==============================================================================
// 第 109 轮（用户："渐变应该是空间上的，不是时间上的"）：
//
// 氛围灯 = **盖在所有窗口上的一层空间渐变**：
//   · gradient 0 = 单色（整块同色）；
//   · gradient 1 = 垂直（窗口顶部 A → 底部 B）；
//   · gradient 2 = 水平（左边 A → 右边 B）。
// 覆盖层是每个顶层 DocumentWindow 的一个透明子组件（不吃鼠标），只它自己重绘，
// 所以既"空间上成立"，也不会让整棵树跟着刷（上一版就是全树重绘 + 量化，看着一跳一跳）。
//==============================================================================
void august::ui::Theme::PaintAmbienceOverlay (juce::Graphics& g, juce::Rectangle<float> area)
{
    auto& a = Ambience();
    const float amount = juce::jlimit (0.0f, 1.0f, StateRef().amount);
    if (! a.enabled || amount <= 0.004f || area.isEmpty())
        return;

    // ★ JUCE 的 Graphics 没有任意混合模式（只有 alpha），所以强度必须克制：
    //   浅灰以普通 alpha 盖在"深底白字"上会一起提亮。alpha 上限 0.35 时，
    //   文字与底色的亮度差还剩 (1-0.35) ≈ 65%（探针里有断言），足够看清。
    const float alpha = 0.35f * amount;

    if (a.gradient == 0)
    {
        g.setColour (a.colour_a.withAlpha (alpha));
        g.fillRect (area);
        return;
    }

    const auto ca = a.colour_a.withAlpha (alpha);
    const auto cb = a.colour_b.withAlpha (alpha);

    if (a.gradient == 2)
        g.setGradientFill (juce::ColourGradient (ca, area.getX(), area.getCentreY(),
                                                 cb, area.getRight(), area.getCentreY(), false));
    else
        g.setGradientFill (juce::ColourGradient (ca, area.getCentreX(), area.getY(),
                                                 cb, area.getCentreX(), area.getBottom(), false));

    g.fillRect (area);
}

//==============================================================================
// 第 110 轮：氛围灯不再是一层盖在内容上的半透明蒙版。
//
// 之前：整个窗口上面盖一层 alpha 渐变 → 文字和底色被一起推向同一个颜色，
// 对比度按 (1-alpha) 缩水，用户说"影响观看其他地方的清晰度"。
//
// 现在：组件铺自己的背景时，把**那块底色**朝渐变上的对应位置混一点，
// 文字/图标/片段照常画在上面，一个像素都不覆盖。渐变仍是空间上的 ——
// 位置按组件在顶层窗口里的坐标算，所以从上到下（或左到右）是连续的。
//==============================================================================
void august::ui::Theme::FillBackgroundRange (juce::Graphics& g, juce::Rectangle<float> area,
                                 juce::Colour base, float from01, float to01)
{
    const float amount = Ambience().enabled
                             ? juce::jlimit (0.0f, 1.0f, StateRef().amount) : 0.0f;
    const float strength = 0.42f * amount;

    if (strength <= 0.002f || area.isEmpty())
    {
        g.setColour (base);
        g.fillRect (area);
        return;
    }

    auto tinted = [strength, &base] (float t)
    {
        return base.interpolatedWith (AmbienceColourAt (t).withAlpha (1.0f), strength);
    };

    const auto c0 = tinted (juce::jlimit (0.0f, 1.0f, from01));
    const auto c1 = tinted (juce::jlimit (0.0f, 1.0f, to01));

    if (Ambience().gradient == 2)
        g.setGradientFill (juce::ColourGradient (c0, area.getX(), area.getCentreY(),
                                                 c1, area.getRight(), area.getCentreY(), false));
    else
        g.setGradientFill (juce::ColourGradient (c0, area.getCentreX(), area.getY(),
                                                 c1, area.getCentreX(), area.getBottom(), false));

    g.fillRect (area);
}

void august::ui::Theme::FillBackground (juce::Component& comp, juce::Graphics& g,
                            juce::Rectangle<float> area, juce::Colour base)
{
    //==========================================================================
    // 第 111 轮性能：氛围灯没开时 **绝不去查屏幕坐标**。
    // getTopLevelComponent()/getScreenBounds() 在有 peer 的窗口上会走到 Win32，
    // 而时间线每个 lane 每帧都要铺一次底色（几十次/帧），亮色预设下重绘又更频繁，
    // 用户感受到的就是"白色模式比深色模式卡好多"。
    // 快路径：一次 setColour + fillRect，与改主题化之前的开销基本一致。
    //==========================================================================
    if (! Ambience().enabled || StateRef().amount <= 0.002f)
    {
        g.setColour (base);
        g.fillRect (area);
        return;
    }

    auto* top = comp.getTopLevelComponent();
    const auto screen = comp.getScreenBounds();
    const auto win = (top != nullptr ? top->getScreenBounds() : screen);
    const float h = (float) juce::jmax (1, win.getHeight());
    const float w = (float) juce::jmax (1, win.getWidth());

    const bool horizontal = Ambience().gradient == 2;
    const float from = horizontal
                           ? juce::jlimit (0.0f, 1.0f, (float) (screen.getX() - win.getX()) / w)
                           : juce::jlimit (0.0f, 1.0f, (float) (screen.getY() - win.getY()) / h);
    const float to = horizontal
                         ? juce::jlimit (0.0f, 1.0f, (float) (screen.getRight() - win.getX()) / w)
                         : juce::jlimit (0.0f, 1.0f, (float) (screen.getBottom() - win.getY()) / h);

    FillBackgroundRange (g, area, base, from, to);
}

bool august::ui::Theme::UpdateAmbienceLevelDb (float level_db)
{
    auto& st = StateRef();
    auto& amb = Ambience();

    const double now = juce::Time::getMillisecondCounterHiRes();
    const double dt = st.last_ms > 0.0 ? juce::jlimit (0.0, 200.0, now - st.last_ms) : 16.0;
    st.last_ms = now;

    // 电平平滑：快起（60ms）慢落（ease_ms）—— 鼓点要马上能看到，收尾要柔。
    if (level_db > st.level_db)
        st.level_db += (level_db - st.level_db) * juce::jlimit (0.0f, 1.0f, (float) (dt / 60.0));
    else
        st.level_db += (level_db - st.level_db)
                       * juce::jlimit (0.0f, 1.0f, (float) (dt / juce::jmax (40, amb.ease_ms)));

    if (! amb.enabled)
    {
        if (st.amount == 0.0f && st.painted == 0.0f)
            return false;
        st.amount = 0.0f;
        st.painted = 0.0f;
        RepaintOverlays();
        return true;
    }

    // 目标混合量（公式抽到 AmbienceAmountForDb，设置页的曲线预览用的是同一个函数
    // —— 否则"看到的不等于实际生效的"，用户没法调）。
    const float target = AmbienceAmountForDb (st.level_db);

    // 混合量平滑：上升快、回落按 ease_ms。
    const float rate = target > st.amount
                           ? (float) (dt / 60.0)
                           : (float) (dt / juce::jmax (40, amb.ease_ms));
    st.amount += (target - st.amount) * juce::jlimit (0.0f, 1.0f, rate);
    if (std::abs (target - st.amount) < 0.004f)
        st.amount = target;

    // 第 109 轮：混合量一变就重画覆盖层。覆盖层只是"一次渐变填充"，
    // 60Hz 也很便宜 —— 所以不再像之前那样量化到 1/20（那正是"刷新不及时、
    // 一跳一跳"的来源）。全树重绘才贵，这里根本不碰。
    // 背景重绘走 1/25 档（≈25 步跨全程），肉眼连续；不做 60Hz 全窗重绘。
    const int step = (int) std::lround (st.amount * 25.0f);
    if (step == (int) std::lround (st.painted * 25.0f))
        return false;

    st.painted = st.amount;
    RepaintOverlays();
    return true;
}

const ThemePalette& august::ui::Theme::Current()
{
    // 第 109 轮（用户："渐变应该是空间上的，不是时间上的"）：
    // 氛围灯不再是"把每个语义槽位都染一遍"（那看起来只是整套配色随时间变），
    // 改成**画在所有窗口上的空间渐变覆盖层**（见 PaintAmbienceOverlay）。
    // 调色板本身始终是用户选的那套。
    return Base();
}

void august::ui::Theme::LoadAmbience()
{
    auto& s = AmbienceRef();
    s.enabled = GetAmbienceEnabledSetting();
    s.mode = juce::jlimit (0, 1, GetAmbienceModeSetting());
    s.threshold_db = juce::jlimit (-60.0f, 0.0f, GetAmbienceThresholdSetting());
    s.max_db = juce::jlimit (-40.0f, 0.0f, GetAmbienceMaxDbSetting());
    s.curve_exp = juce::jlimit (0.2f, 4.0f, GetAmbienceCurveSetting());
    s.ease_ms = juce::jlimit (40, 4000, GetAmbienceEaseSetting());
    s.colour_a = juce::Colour ((juce::uint32) GetAmbienceColourASetting());
    s.colour_b = juce::Colour ((juce::uint32) GetAmbienceColourBSetting());

    // 第 109 轮：把上一版（蓝 #3aa0ff / 粉 #ff4d8d）的**默认值**迁到新的浅灰默认，
    // 老用户不手动改也能看到用户要的"更浅的灰色"。自己调过的颜色不动。
    if (s.colour_a == juce::Colour (0xff3aa0ff) && s.colour_b == juce::Colour (0xffff4d8d))
    {
        s.colour_a = juce::Colour (0xffe8ecf1);
        s.colour_b = juce::Colour (0xffc2c9d2);
        SaveAmbience();
    }
    s.gradient = juce::jlimit (0, 2, GetAmbienceGradientSetting());
    s.band = juce::jlimit (0, 3, GetAmbienceBandSetting());

    StateRef().loaded = true;
}

void august::ui::Theme::SaveAmbience()
{
    const auto& s = AmbienceRef();
    SetAmbienceEnabledSetting (s.enabled);
    SetAmbienceModeSetting (s.mode);
    SetAmbienceThresholdSetting (s.threshold_db);
    SetAmbienceMaxDbSetting (s.max_db);
    SetAmbienceCurveSetting (s.curve_exp);
    SetAmbienceEaseSetting (s.ease_ms);
    SetAmbienceColourASetting ((int) s.colour_a.getARGB());
    SetAmbienceColourBSetting ((int) s.colour_b.getARGB());
    SetAmbienceGradientSetting (s.gradient);
    SetAmbienceBandSetting (s.band);

    StateRef().loaded = true;
    StateRef().painted = -1.0f;   // 强制下一次 Update 重画覆盖层
    RepaintOverlays();
}

//==============================================================================
void august::ui::Theme::AddChangeListener (std::function<void()> cb, juce::Component* owner)
{
    if (cb)
        Listeners().push_back ({ std::move (cb), owner });
}

//==============================================================================
// 第 109 轮：给每个顶层工具窗/主窗挂上（或同步）氛围灯覆盖层。
// ★ 只认 DocumentWindow：弹出菜单 / 提示框是别的 TopLevelWindow 类型，
//   给它们挂覆盖层会把菜单也染色（而且菜单是临时窗口，登记表会越积越多）。
//==============================================================================
void august::ui::Theme::RepaintOverlays()
{
    // 第 110 轮：不再创建/绘制任何覆盖层（蒙版）。
    // 混合量变化时只让顶层窗口重绘一次 —— 背景组件在 paint 里调 FillBackground
    // 自己取当前渐变；文字/图标完全不被覆盖，清晰度不受影响。
    auto& desktop = juce::Desktop::getInstance();
    for (int i = 0; i < desktop.getNumComponents(); ++i)
        if (auto* comp = desktop.getComponent (i))
            if (dynamic_cast<juce::DocumentWindow*> (comp) != nullptr)
                comp->repaint();

    // 兼容：万一进程里还留着上一版的覆盖层，隐藏掉。
    for (auto& e : OverlayList())
        if (e.overlay != nullptr)
            e.overlay->setVisible (false);
}

void august::ui::Theme::NotifyChanged()
{
    // 窗口底色是 DocumentWindow 构造里定死的（setColour 是"显式属性"，不再查
    // LookAndFeel）—— 换主题/氛围灯必须挨个刷，否则就是"窗口黑、内容亮"。
    // 顶层窗口 = 桌面上的组件（工具窗都是 addToDesktop 的 DocumentWindow），
    // 遍历一轮即可，不需要每个窗口自己注册（注册表很容易漏登记）。
    const auto window_bg = Current().window_bg;

    // 第 111 轮：只遍历 Desktop 组件会漏 —— 单例工具窗隐藏时、离屏探针里的窗口
    // 都不在 Desktop 列表里（用户截图里"设置窗口标题栏还是深色"就是这个）。
    // TopLevelWindow 的注册表在构造时就登记，不依赖 addToDesktop。
    for (int i = 0; i < juce::TopLevelWindow::getNumTopLevelWindows(); ++i)
        if (auto* win = juce::TopLevelWindow::getTopLevelWindow (i))
            if (auto* resizable = dynamic_cast<juce::ResizableWindow*> (win))
            {
                resizable->setBackgroundColour (window_bg);   // 标题栏用这个值画渐变
                resizable->repaint();
            }

    auto& desktop = juce::Desktop::getInstance();
    for (int i = 0; i < desktop.getNumComponents(); ++i)
        if (auto* comp = desktop.getComponent (i))
            comp->setColour (juce::ResizableWindow::backgroundColourId, window_bg);

    // 第 109 轮：换主题时覆盖层也要重画（颜色/位置都跟主题走）。
    RepaintOverlays();

    // 第 144 轮：先剔除"所属控件已销毁"的条目。
    //   BindColour 会给每个控件注册一条，而轨道行/列表行/音符行都是反复重建的
    //   —— 以前这张表只增不减，开一晚上能攒到上万条（换主题时白跑一遍）。
    {
        auto& raw = Listeners();
        size_t w = 0;
        for (size_t i = 0; i < raw.size(); ++i)
            if (raw[i].cb && (raw[i].owner == nullptr || raw[i].owner.getComponent() != nullptr))
            {
                if (w != i)
                    raw[w] = std::move (raw[i]);
                ++w;
            }
        raw.resize (w);
    }

    const size_t listener_count = Listeners().size();
    for (size_t i = 0; i < listener_count; ++i)
    {
        const auto cb = Listeners()[i].cb;   // 按值拷贝：回调中重分配不影响这一份
        if (cb)
            cb();
    }
}

std::vector<august::ui::Theme::ThemeListener>& august::ui::Theme::Listeners()
{
    static std::vector<ThemeListener> listeners;
    return listeners;
}

} // namespace august::ui
