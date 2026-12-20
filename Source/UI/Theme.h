#pragma once

#include <JuceHeader.h>
#include "../AppSettings.h"
#include <functional>
#include <vector>

//==============================================================================
// 第 106 轮（用户："整理设置布局。让用户可以个性化 Daw 界面的配色，现在这个设为
// 一个预设。"）：全局配色表。当前界面用的那套深灰配色固定为**预设 0「默认（深灰）」**，
// 其余预设是同一套"语义槽位"的不同取值 —— 组件只问语义（画布底色/面板底色/
// 控件底色/文字/强调色…），不写死具体色值。
//
// 第 107 轮：新增分组头两色（顶栏"分类"与"单按钮"要能分辨）。
//
// 第 108 轮（用户三连）：
//   ① "让界面主题色可以自己定义，随意选择" —— 预设之外新增**自定义**（最后一个
//      索引），每个槽位都能用取色器/十六进制改，改完存进设置；
//   ② "对于各种主题颜色要能正确适配，现在非常不协调" —— 主界面还有一批写死的
//      深色（轨道头、行交替色、标尺、选中…），全部提升为语义槽位；否则选亮色
//      主题时就是"半黑半白"；
//   ③ "氛围灯效果" —— 按主输出响度把整套配色渐变到另一个（可渐变的）颜色。
//
// 覆盖范围：LookAndFeel 里的标准控件 + 时间线/钢琴窗画布 + 轨道行 + 顶栏 + 各窗口底色。
// 轨道自身的颜色仍属于数据（kPropTrackColour），不随主题变。
//==============================================================================
namespace august::ui {

//==============================================================================
// 第 170 轮：全局字号入口。系统中文界面统一换成 Microsoft YaHei UI（见 LookAndFeel），
// 字号统一走这里：默认 0.92 倍，用户仍可在「设置 → 界面 → 字体缩放」里调。
// 这样各个窗口塞进标签页后不会挤成一团小字/大字混排。
//==============================================================================
inline juce::FontOptions UiFontOptions (float height,
                                        int style_flags = juce::Font::plain)
{
    return juce::FontOptions (height * 0.92f * (float) august::GetUiFontScale(),
                              style_flags);
}

// 第 108 轮：语义槽位（设置「主题」页按这张表自动生成取色器，加槽位只改这里）。
enum class ThemeSlot
{
    window_bg = 0,
    panel_bg,
    control_bg,
    control_on,
    text,
    dim_text,
    accent,
    canvas_bg,
    lane_a,
    lane_b,
    grid_line,
    row_tint,
    group_header,
    group_header_text,
    track_header_bg,   // 轨道行头底
    row_alt,           // 轨道行交替底
    selection,         // 选中高亮（行 / 片段 / 节点）
    ruler_bg,          // 标尺底
    clip_wave,         // 片段内波形/音符的次要色
    // 第 144 轮（用户："好多界面配色不统一，全部界面配色统一"）：
    // 这三种"状态色"以前散落在各文件里各写一遍 —— 录音红有 0xffe0342b /
    // 0xffff3b30 / 0xffd93a3a 三个值，静音橙有 orange / 0xffe0862f / gold 三种，
    // 播放绿有 0xff2f6b3f / 0xff3fbf4f / lime。同一个语义必须是同一个颜色，
    // 所以提升成槽位（用户也能改）。追加在末尾 = 老的自定义配色串仍能读。
    danger,            // 录音 / 削波 / 错误 / 删除
    warning,           // 静音 / 未保存 / 需要注意
    success,           // 播放 / 正常 / 已启用
};

//==============================================================================
// 第 153 轮（用户："美化界面，圆角不要太多太过分"）：
// 圆角只有三档，全部从这里取。以前 6 / 8 / 10 混用，面板套面板时圆角层层
// 叠加，看起来"到处是胶囊"。小控件 2px、常规控件 3px、面板 4px 就够。
//==============================================================================
constexpr float kCornerTiny = 2.0f;
constexpr float kCornerSmall = 3.0f;
constexpr float kCornerPanel = 4.0f;

//==============================================================================
// 第 163 轮（用户："这个软件的主题图形是左上角方角，其他三个角圆角。
// 把一些纯圆角纠正一下。"）：
// 统一形状语言 —— **左上角直角，右上/右下/左下圆角**。
// 与 AugustLookAndFeel::MakeButtonShape 用同一条路径规则（一条 addRoundedRectangle
// 的 4 个 curve 开关，绝不"圆角矩形 + 补角小块"，那会留伪影）。
//==============================================================================
inline juce::Path MakeThemeShape (juce::Rectangle<float> bounds, float radius)
{
    const float r = juce::jlimit (0.0f, juce::jmin (bounds.getWidth(),
                                                    bounds.getHeight()) * 0.5f, radius);
    juce::Path path;
    path.addRoundedRectangle (bounds.getX(), bounds.getY(),
                              bounds.getWidth(), bounds.getHeight(),
                              r, r,
                              /*cornerTopLeft*/ false,
                              /*cornerTopRight*/ true,
                              /*cornerBottomLeft*/ true,
                              /*cornerBottomRight*/ true);
    return path;
}

inline void FillThemeShape (juce::Graphics& g, juce::Rectangle<float> bounds, float radius)
{
    g.fillPath (MakeThemeShape (bounds, radius));
}

inline void StrokeThemeShape (juce::Graphics& g, juce::Rectangle<float> bounds,
                              float radius, float thickness)
{
    g.strokePath (MakeThemeShape (bounds, radius), juce::PathStrokeType (thickness));
}

struct ThemePalette
{
    juce::String name;
    juce::Colour window_bg;    // 窗口底
    juce::Colour panel_bg;     // 面板/工具条底
    juce::Colour control_bg;   // 按钮/输入框底（常态）
    juce::Colour control_on;   // 点亮/选中态
    juce::Colour text;         // 主文字
    juce::Colour dim_text;     // 次要文字
    juce::Colour accent;       // 强调（播放头/选中边）
    juce::Colour canvas_bg;    // 时间线/钢琴窗画布底
    juce::Colour lane_a;       // lane 交替色 A
    juce::Colour lane_b;       // lane 交替色 B
    juce::Colour grid_line;    // 网格线
    juce::Colour row_tint;     // 钢琴窗"调内行"底色（半透明）
    juce::Colour group_header;      // 可折叠工具组的分组头
    juce::Colour group_header_text;
    juce::Colour track_header_bg;   // 第 108 轮：轨道行头底
    juce::Colour row_alt;           // 第 108 轮：轨道行交替底
    juce::Colour selection;         // 第 108 轮：选中高亮
    juce::Colour ruler_bg;          // 第 108 轮：标尺底
    juce::Colour clip_wave;         // 第 108 轮：片段内次要图形
    juce::Colour danger;            // 第 144 轮：录音 / 削波 / 错误
    juce::Colour warning;           // 第 144 轮：静音 / 未保存
    juce::Colour success;           // 第 144 轮：播放 / 正常
};

//==============================================================================
// 第 108 轮：氛围灯（按响度把配色推到另一个颜色）。
//
//   模式 0（阈值）：响度 >= threshold_db → 完全变成 target 色；跌下去后按
//                   ease_ms 缓动回原色（用户原话："直到响度跌下阈值，缓动跌倒
//                   原来的主题颜色"）。
//   模式 1（曲线）：把当前响度按 ["静音 floor", max_db] 归一化，再取 curve_exp
//                   次幂 —— 得到 0..1 的渐变程度（曲线上的值决定混合比例）。
//
// target 可以是**渐变**：gradient = 0 单色（colour_a）/ 1 垂直（上→下）/ 2 水平（左→右）。
// ★ 第 109 轮：渐变是**空间上的** —— 画在窗口上的覆盖层按窗口坐标取渐变，
//   而不是按调色板槽位序号（那是"随配色变化"不是"空间分布"）。
//==============================================================================
struct AmbienceSettings
{
    bool enabled = false;
    int mode = 0;                 // 0 = 阈值；1 = 曲线
    float threshold_db = -12.0f;  // 模式 0 的触发阈值
    float max_db = 0.0f;          // 模式 1 的最高响度（= 完全变色）
    float curve_exp = 1.0f;       // 模式 1 的衰减曲线指数（>1 更晚变色）
    int ease_ms = 400;            // 回落缓动时间（毫秒）
    // 第 109 轮（用户："氛围灯固定用更浅的灰色"）：默认目标色就用浅灰，
    // 不再是蓝/粉 —— 浅灰提亮整块界面而不抢色，用户仍可自己改。
    juce::Colour colour_a { 0xffe8ecf1 };
    juce::Colour colour_b { 0xffc2c9d2 };
    int gradient = 1;             // 0 单色 / 1 垂直 / 2 水平
    int band = 0;                 // 0 全频段峰值 / 1 低频 / 2 中频 / 3 高频
};

class Theme final
{
public:
    static int GetPresetCount();
    static const ThemePalette& GetPreset (int index);
    static juce::String GetPresetName (int index);

    // 当前索引：0..GetPresetCount()-1 = 预设；GetPresetCount() = **自定义**。
    static int GetCurrentIndex();
    static void SetCurrentIndex (int index);
    // 从设置读回（启动时用一次）。
    static void LoadFromSettings();

    // 当前实际使用的调色板 = Base() 叠加氛围灯。组件一律用这个。
    static const ThemePalette& Current();
    // 不含氛围灯的"原色"（设置页预览 / 探针基准）。
    static const ThemePalette& Base();

    // 自定义调色版（可改；改完 SetSlotColour 会存盘并通知）。
    static ThemePalette& Custom();
    static void SetSlotColour (ThemeSlot slot, juce::Colour colour, bool notify = true);
    static juce::Colour GetSlotColour (const ThemePalette& palette, ThemeSlot slot);
    static juce::String GetSlotName (ThemeSlot slot);
    static int GetSlotCount();
    static ThemeSlot SlotAt (int index);

    //--------------------------------------------------------------------------
    // 氛围灯
    //--------------------------------------------------------------------------
    static AmbienceSettings& Ambience();
    static void SaveAmbience();
    static void LoadAmbience();
    // 主输出电平（dBFS）。内部做"快起慢落"平滑 + 量化，返回 true = 配色变了
    // （调用方据此重绘；量化是为了别 30Hz 满速刷新整个界面）。
    static bool UpdateAmbienceLevelDb (float level_db);
    // 当前混合量 0..1（探针/设置页预览用）。
    static float GetAmbienceBlend() noexcept;
    // 第 109 轮：平滑后的响度（dBFS）——设置页的电平表/曲线预览要用。
    static float GetAmbienceLevelDb() noexcept;
    // 第 109 轮：某个响度对应的变色程度（0..1）。设置页曲线预览与引擎共用。
    static float AmbienceAmountForDb (float db);
    // 第 109 轮：氛围灯渐变（离屏探针 / 参考实现用）。
    static void PaintAmbienceOverlay (juce::Graphics& g, juce::Rectangle<float> area);
    // 第 110 轮（用户："氛围灯颜色不要是简单的蒙版"）：
    // 组件铺背景时调它 —— 只把**这块背景的底色**按窗口位置染上渐变，
    // 文字/图标/片段一律不盖任何东西，清晰度不受影响。
    static void FillBackground (juce::Component& comp, juce::Graphics& g,
                                juce::Rectangle<float> area, juce::Colour base);
    // 显式给定"这块区域在窗口里的 0..1 起止位置"（离屏组件没有 peer，
    // getScreenBounds 不可靠 —— 探针用这个入口断言空间渐变）。
    static void FillBackgroundRange (juce::Graphics& g, juce::Rectangle<float> area,
                                     juce::Colour base, float from01, float to01);
    // 给每个顶层工具窗挂上/同步覆盖层，并按当前混合量重绘它们。
    static void RepaintOverlays();
    // 按 0..1 取渐变上的颜色（gradient = 0/1/2）。
    static juce::Colour AmbienceColourAt (float position01);

    // 监听（MainComponent 注册：刷新 LookAndFeel + 全窗口重绘）。
    // owner 可选：传了就在换主题时剔除"控件已经销毁"的条目。
    // ★ 第 144 轮：BindColour 每个控件注册一条，而轨道行/列表行会被反复重建，
    //   监听表以前从不清理 → 长会话里能攒到上万条（换一次主题要跑一遍空回调）。
    static void AddChangeListener (std::function<void()> cb, juce::Component* owner = nullptr);

    // 第 115 轮：Label 的文字色不要写成启动定值（juce::Colours::lightgrey 在
    // 浅色预设下几乎看不见）。绑定后每次主题变更都重设为 text / dim_text。
    static inline void BindLabelTextColour (juce::Label& label, bool dim = false)
    {
        const auto apply = [safe = juce::Component::SafePointer<juce::Label> (&label), dim]()
        {
            if (auto* l = safe.getComponent())
                l->setColour (juce::Label::textColourId,
                              dim ? Current().dim_text : Current().text);
        };
        apply();
        AddChangeListener (apply, &label);
    }

    // 第 144 轮（用户："全部界面配色统一"）：组件里显式 setColour 的主题色，
    // 以前是**构造时取一次** —— 换主题后仍然是旧值（浅色主题下会留一片深色控件）。
    // 而且同一个语义在不同文件里各写一个近似色，一眼就看得出不统一。
    // 统一入口：BindColour(控件, colourId, 槽位) —— 立刻设一次 + 每次换主题重设。
    static void BindColour (juce::Component& comp, int colour_id, ThemeSlot slot)
    {
        const auto apply = [safe = juce::Component::SafePointer<juce::Component> (&comp),
                            colour_id, slot]()
        {
            if (auto* c = safe.getComponent())
            {
                const auto col = GetSlotColour (Current(), slot);
                c->setColour (colour_id, col);
                // 第 171 轮：TextEditor 的已输入文字颜色是**插入时按字符缓存**的，
                // 只改 colourId 时旧文字不会跟着换 —— 浅色主题下从深色主题带过来的
                // 浅色字（如顶栏 BPM 读数）几乎看不见。这里统一把整段文字重刷。
                if (colour_id == juce::TextEditor::textColourId)
                    if (auto* te = dynamic_cast<juce::TextEditor*> (c))
                        te->applyColourToAllText (col, false);
            }
        };
        apply();
        AddChangeListener (apply, &comp);
    }

    // 第 144 轮：颜色不是单一槽位（要做 Shade / 混色 / 按开关状态二选一）时用这个 ——
    // 传一个"重新算一遍颜色"的闭包，立刻跑一次，之后每次换主题再跑。
    // ★ 凡是 setColour 的值依赖运行时状态（开关、电平、选中）的地方，
    //   都必须走这里，否则浅色主题下建的窗切到深色就留一片旧色。
    static void BindRefresh (juce::Component& owner, std::function<void()> refresh)
    {
        if (! refresh)
            return;
        refresh();
        // ★ 闭包里那块 lambda 捕的是控件自己的 this（写起来最自然），所以**每次调用
        //   都要重新确认控件还活着** —— 换主题时前面的回调可能已经把行/面板重建掉了
        //   （第 144 轮：只在入口剔除一次，后面照样崩）。owner 参数负责"事后回收"。
        auto safe = juce::Component::SafePointer<juce::Component> (&owner);
        AddChangeListener ([safe, refresh]()
        {
            if (safe.getComponent() != nullptr)
                refresh();
        }, &owner);
    }
    // 第 144 轮：强调按钮（底色取某个实色槽位，例如 control_on / danger）。
    // 这类按钮的文字不能再用主题主文字 —— 浅色主题下"深蓝底 + 近黑字"只有
    // 2.0 的对比度（探针实测）。这里一并绑定文字为"按底色明度自动选黑白"。
    static void BindEmphasisButton (juce::Button& button, ThemeSlot background_slot)
    {
        BindColour (button, juce::TextButton::buttonColourId, background_slot);
        const auto apply = [safe = juce::Component::SafePointer<juce::Component> (&button),
                            background_slot]()
        {
            if (auto* c = safe.getComponent())
                c->setColour (juce::TextButton::textColourOffId,
                              ReadableTextOn (GetSlotColour (Current(), background_slot)));
        };
        apply();
        AddChangeListener (apply, &button);
    }
    static void NotifyChanged();

    // 第 108 轮：窗口底色。DocumentWindow 的背景色是构造里传死的显式属性，
    // NotifyChanged 会遍历桌面顶层窗口统一刷（不需要窗口自己注册）。
    static juce::Colour GetWindowBackground() { return Current().window_bg; }

    // 第 110 轮（用户："这个预设还是有影响看的地方"）：亮色主题下，数据色
    //（轨道颜色 / 模块颜色）和写死的白字会压在浅底上，一眼看不清。
    static bool IsLight() noexcept;
    // 第 144 轮：把颜色往"更显眼"方向推一档 —— 暗色主题提亮、亮色主题压暗。
    // 以前到处写 brighter()（scrollbar 滑块、按钮描边），浅色主题下越推越白、
    // 直接看不见。所有"要更明显一点"的地方统一走这里。
    static juce::Colour Shade (juce::Colour c, float amount) noexcept
    {
        return IsLight() ? c.darker (amount) : c.brighter (amount);
    }
    // 亮主题把数据色调淡后再铺（暗主题保持原样）。
    static juce::Colour ClipFill (juce::Colour data_colour) noexcept;
    // 按背景亮度自动选深字/浅字 —— 片段/组头文字不要写死白色。
    static juce::Colour ReadableTextOn (juce::Colour background) noexcept;

private:
    // 一条主题变更监听。owner 非空表示"控件销毁后这条就该剔除"。
    struct ThemeListener
    {
        std::function<void()> cb;
        juce::Component::SafePointer<juce::Component> owner;
    };

    static std::vector<ThemePalette>& Presets();
    static std::vector<ThemeListener>& Listeners();
    static void RebuildBlended();
    static void LoadCustomFromSettings();
    static void SaveCustomToSettings();
};


} // namespace august::ui
