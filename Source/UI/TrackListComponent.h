#pragma once

#include <JuceHeader.h>
#include "Model/ProjectModel.h"
#include "SharedLayout.h"
#include "LaneLayout.h"
#include "AugustKnob.h"
#include "Theme.h"

namespace august {

//==============================================================================
// 第 24 轮（用户要求）：轨道头上的**可绑定旋钮**。
//
// 设计要点：
//   · 只做"旋钮"外观（无文字框），32px 见方，轨道行 64px 高放得下两个；
//   · **右键弹绑定菜单**（与自动化目标同一套目标串：`track:<id>:volume` /
//     `track:<id>:pan` / `plugin:<track>:<node>:<param>`）——所以用户往节点图里
//     拖一个 vol / pan 节点，再把它绑到轨道头旋钮上，就得到了"自己的推子"；
//   · 默认绑定 = 轨道音量 / 轨道声像（开箱即用，不必先建节点）。
//
// 为什么单独一个类而不是直接用 juce::Slider：Slider 默认不吃右键，
// 而右键正是"换绑定"的入口；override mouseDown 拦掉右键即可，
// 其余行为（拖动、精调、双击回默认）全部沿用 AugustKnob 的实现。
// 第 35 轮：基类从 juce::Slider 换成 AugustKnob —— 前者其实**没有**精调
// （Shift 只作用于 two-value 滑条），这里连同滚轮/死区/数值气泡一起补齐。
class TrackKnobSlider final : public AugustKnob
{
public:
    TrackKnobSlider()
    {
        // 轨道头旋钮没有文字框，必须靠气泡看当前值。
        EnableValuePopup (true);
    }

    std::function<void()> OnRightClick;
    // 第 50 轮：手动操作**结束**（鼠标松开 / 滚轮结束）。
    // 用它是为了让"自动化让位"有个明确的结束点（拖动中手动赢，一松手自动化接管）。
    std::function<void()> OnEditingFinished;

    // 第 47 轮（用户反馈"绑定到别的东西时音量被归零"）：
    // 只有**用户真的在操作这个旋钮**（按下拖动/滚轮）时，值变化才允许写回模型/DSP。
    // 否则任何"程序性 setValue"（刷新、重建、范围调整）一旦漏出通知，
    // 就会被当成用户输入写进去 —— 最典型的就是把轨道音量写成 0。
    bool IsUserEditing() const noexcept { return _interacting; }

    void mouseDown (const juce::MouseEvent& event) override
    {
        if (event.mods.isPopupMenu())
        {
            if (OnRightClick)
                OnRightClick();
            return;
        }
        _interacting = true;
        AugustKnob::mouseDown (event);
    }

    void mouseUp (const juce::MouseEvent& event) override
    {
        AugustKnob::mouseUp (event);
        _interacting = false;
        // 第 50 轮：松手 = 手动操作结束（自动化接管回来）。
        if (OnEditingFinished)
            OnEditingFinished();
    }

    void mouseWheelMove (const juce::MouseEvent& event,
                         const juce::MouseWheelDetails& wheel) override
    {
        _interacting = true;
        AugustKnob::mouseWheelMove (event, wheel);
        _interacting = false;
        // 滚轮是"一次就结束"的操作，同样要收尾。
        if (OnEditingFinished)
            OnEditingFinished();
    }

    //==========================================================================
    // 第 136 轮（用户："给轨道头旋钮中间加字（VOL，PAN），旋钮含义改变就改成
    // 连接到的那个东西的简写"）：
    // 36px 的旋钮中央是空的（AugustKnob 只画圆弧 + 指针），把绑定名压成 3~4 个
    // 字母画在正中间 —— 一眼看得出这个旋钮现在拧的是什么，不占额外布局。
    //==========================================================================
    void SetCenteredText (const juce::String& text)
    {
        if (_center_text == text)
            return;
        _center_text = text;
        repaint();
    }
    const juce::String& GetCenteredText() const noexcept { return _center_text; }

    void paint (juce::Graphics& g) override
    {
        AugustKnob::paint (g);
        if (_center_text.isEmpty() || getWidth() < 20 || getHeight() < 20)
            return;

        // 字太小会被 JUCE 抹成方块，10px 起；宽度不够就逐级缩，缩到 6px 还放不下就截断。
        const juce::Rectangle<int> area = getLocalBounds().reduced (3);
        float font_size = juce::jlimit (6.0f, 9.0f, (float) getHeight() * 0.26f);
        juce::Font font (juce::FontOptions (font_size).withStyle ("Bold"));
        // 近似字宽（Font::getStringWidthFloat 已弃用，且这里只需要一个缩小判据）。
        float text_w = (float) _center_text.length() * font_size * 0.62f;
        while (text_w > (float) area.getWidth() && font_size > 5.5f)
        {
            font_size -= 0.5f;
            font = juce::Font (juce::FontOptions (font_size).withStyle ("Bold"));
            text_w = (float) _center_text.length() * font_size * 0.62f;
        }

        g.setColour (august::ui::Theme::Current().dim_text.withAlpha (0.9f));
        g.setFont (font);
        g.drawText (_center_text, area, juce::Justification::centred, false);
    }

private:
    bool _interacting = false;
    juce::String _center_text;
};

//==============================================================================
// 左侧轨道栏：新建/删除轨道，显示轨道列表（名称、类型、颜色），支持选中。
// 右键轨道行可重命名、改颜色、删除；乐器轨可打开钢琴窗。
// 插件设置/编辑器入口位于节点图编辑器（双击 VSTi 节点）。轨道变化时自动刷新。
class TrackListComponent final : public juce::Component,
                                 private juce::ValueTree::Listener,
                                 private juce::Timer
{
public:
    TrackListComponent(ProjectModel& model);
    // 第 93 轮（撤销/重做）：撤销会整棵替换子树，行必须重建（不能只 repaint）。
    void RefreshRowsFromModel() { RebuildRows(); }
    // 第 97 轮探针用：第一行的闪白脏区宽度（必须明显小于行宽 = 局部重绘）。
    int DebugFlashOverlayWidth() const noexcept
    {
        for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
            if (const auto* row = dynamic_cast<const TrackRowComponent*> (
                    _rows_container.getChildComponent (i)))
                return row->FlashOverlayWidth();
        return -1;
    }
    // 第 172 轮探针：驱动指定轨道头闪白并量其名字条以下亮度。
    void DebugSetRowFlashForTrack (int track_id, float v)
    {
        for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
            if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
                if (row->GetTrackId() == track_id)
                    row->DebugSetFlash (v);
    }
    float DebugBodyBrightnessForTrack (int track_id)
    {
        for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
            if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
                if (row->GetTrackId() == track_id)
                    return row->DebugMeasureBodyBrightness();
        return 0.0f;
    }
    juce::Image DebugRowSnapshotForTrack (int track_id)
    {
        for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
            if (auto* row = dynamic_cast<TrackRowComponent*> (_rows_container.getChildComponent (i)))
                if (row->GetTrackId() == track_id)
                    return row->DebugSnapshot();
        return {};
    }
    // 第 118 轮（用户："拖动要加上动画"）：落点指示线的当前 y（浮点，逐帧靠近目标）。
    float _indicator_y = -1000.0f;
    // 第 116 轮：上一轮排布时用的行宽（宽度变化时只改行宽，不重建行）。
    int _last_row_width = -1;
    // 第 117 轮探针用：第一行的实际高度（验证纵向折叠 = 半高）。
    // 第 128 轮探针用：某条轨道的行是否还画成"选中"（空白点击清选中后必须为 false）。
    bool DebugRowSelected (int track_id) const noexcept;
    int DebugGetRowHeight() const noexcept
    {
        for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
            if (const auto* row = dynamic_cast<const TrackRowComponent*> (
                    _rows_container.getChildComponent (i)))
                return row->getHeight();
        return -1;
    }
    // 第 124 轮：Delete / Backspace 统一入口（与工具条「删除」同语义，含确认）。
    bool DeleteSelectedTracks()
    {
        if (_selected_track_ids.empty())
            return false;
        RemoveSelectedTrack();
        return true;
    }
    int DebugGetRowWidth() const noexcept
    {
        for (int i = 0; i < _rows_container.getNumChildComponents(); ++i)
            if (const auto* row = dynamic_cast<const TrackRowComponent*> (
                    _rows_container.getChildComponent (i)))
                return row->getWidth();
        return -1;
    }
    // 第 93 轮（用户第 9/10 项）：轨道头闪白需要每轨实时峰值。
    // 用注入而不是直接持有 AudioEngine —— 轨道栏不该知道引擎的存在，
    // 而且 pattern 内轨道（第 10 项）也复用同一套行组件。
    void SetTrackPeakProvider (std::function<float (int track_id)> cb)
    {
        GetTrackPeak = std::move (cb);
    }
    std::function<float (int)> GetTrackPeak;
    // 第 94 轮（用户第 2 项）：轨道头闪白改由**音符/音频片段开头**驱动，
    // 不再看输出电平 —— 长音持续时电平一直很高，用户看到的是"一直亮"。
    // 回调返回"本 tick 内出现开头"的轨道 id 集合（由 MainComponent 扫描模型得出）。
    std::function<std::vector<int>()> OnsetTracksProvider;
    //==========================================================================
    // 第 103 轮 e（用户："拖动录音按钮到轨道头上会创建一个标记"）：
    // 把屏幕坐标换算成"落在哪一条轨道头上"。拖放落点用它命中（主界面 + pattern
    // 编辑器窗口各自持有自己的 TrackListComponent/TrackRowComponent，都能用）。
    // 返回 track_id；0 = 没落在任何轨道头。
    //==========================================================================
    int HitTestTrackRowAtScreen (juce::Point<int> screen_pos) const;

    void SetOnsetTracksProvider (std::function<std::vector<int>()> cb)
    {
        OnsetTracksProvider = std::move (cb);
    }
    // 第 103 轮 c 诊断（探针用）：某一行的旋钮当前解析成什么（目标串 + 是否解析成功）。
    juce::String DebugKnobTargetForTrack (int track_id, int slot) const;
    // 第 136 轮探针用：旋钮中央那三个字母。
    juce::String DebugKnobCenterTextForTrack (int track_id, int slot) const;
    // 第 103 轮 g 诊断：某行 ● / Auto 开关的可见性概览。
    juce::String DebugRowSummaryForTrack (int track_id) const;
    // 第 103 轮 g 诊断：手动对某行跑一次可见性同步（定位"周期刷新没跑"用）。
    void DebugForceArmAutoUpdate (int track_id);
    static int s_debug_timer_ticks;   // 诊断：timerCallback 执行计数
    // 第 103 轮 g 诊断：A 旋钮中心处实际命中的组件与其提示（hover 问题定位）。
    juce::String DebugKnobHitTest (int track_id) const;
    // 第 103 轮 c 诊断：所有行的状态概览。
    juce::String DebugAllRowSummaries() const;
    // 第 116 轮探针用：某行控件的真实矩形概览。
    juce::String DebugRowLayoutForTrack (int track_id) const;
    // 第 116 轮探针用：按槽位取某行控件的真实矩形
    //（0=静 1=独 2=录 3=● 4=旋钮A 5=旋钮B）。找不到行返回空矩形。
    juce::Rectangle<int> DebugRowControlBounds (int track_id, int slot) const;
    bool DebugRowKnobsVisible (int track_id) const;
    ~TrackListComponent() override;

    void paint (juce::Graphics& g) override;
    void resized() override;

    LinkedViewport& GetViewport() noexcept { return _viewport; }
    // 第 35 轮（测试用）：整表重建次数 —— 用来确定性断言"点 ● 不该重建行"。
    int GetRowRebuildCountForTest() const noexcept { return _row_rebuild_count; }

    // 第 28 轮（用户要求）：把 Master Bus 变成一个普通组（原送往 Master 的轨道
    // 全部移入新建的组）。**按钮已挪到组管理器窗口**，实现留在本类
    // （需要本地的轨道属性标识符 + 行重建），由 MainComponent 从组管理器回调过来。
    void ConvertMasterBusToGroup();

    // 乐器轨右键 "Open Piano Roll"（由 MainComponent 注入）。
    std::function<void (int track_id)> OnOpenPianoRoll;
    // 每轨 "路由" 按钮：打开该轨道的节点图编辑器（第 2 轮）。
    std::function<void (int track_id)> OnOpenNodeGraph;
    // 第 146 轮（交付管线）：冻结 / 解冻轨道。轨道栏不持有 AudioEngine，
    // 由 MainComponent 注入（它负责渲染、遮罩与结果提示）。
    std::function<void (int track_id)> OnFreezeTrack;
    std::function<void (int track_id)> OnUnfreezeTrack;
    // 第 146 轮：轨道行显示 ❄ / ❄? 用（必须由注入方提供，轨道栏不碰引擎）。
    std::function<bool (int track_id)> IsTrackFrozenProvider;
    std::function<bool (int track_id)> IsTrackFrozenStaleProvider;
    // 轨道被删除时通知（MainComponent 借此关闭对应编辑器窗口）。
    std::function<void (int track_id)> OnTrackDeleted;
    // 第 26 轮：主选中轨道变化（MIDI 输入投递目标跟随它）。
    std::function<void (int track_id)> OnTrackSelected;
    // 第 34 轮（MIDI 录制）：某轨的"录音预备（armed）"开关被切换
    // （MainComponent 借此刷新引擎侧"目标轨是否 armed"的镜像）。
    std::function<void (int track_id)> OnTrackArmedChanged;
    // 第 24 轮：轨道头旋钮绑定到"节点参数"时，把值直接推给 DSP
    // （模型只负责存盘/撤销/自动化；与节点图上参数旋钮的做法一致，
    //  否则拖旋钮不会立刻听到变化）。由 MainComponent 注入。
    std::function<void (int node_id, int param_index, double value)> OnPushNodeParam;

    //==========================================================================
    // 第 44 轮（用户要求）：轨道头旋钮可以绑到**任意**节点参数（内置节点 + 第三方插件）。
    //
    // 值域统一用**归一化 0..1**：内置节点（UtilityNodeProcessor）与插件参数都能表达，
    // 而且与自动化的 `plugin:` 曲线是同一个量纲 —— 旋钮、曲线、参数三者一致，
    // 不会出现"自动化写 0.5 与旋钮显示 -18dB"这种两套语言。
    // 由 MainComponent 注入（它才持有 AudioEngine，能问到插件参数）。
    //==========================================================================
    struct KnobParamEntry
    {
        int node_id = 0;                // 节点 ID（构造 plugin:<轨>:<节点>:<参数> 用）
        int index = 0;                  // 参数下标
        juce::String name;              // 参数名（菜单显示）
    };
    // 列出某轨所有节点可供旋钮绑定的参数（内置节点 + 插件）。返回空 = 没有可绑的。
    std::function<std::vector<KnobParamEntry> (int track_id)> OnListKnobParams;
    // 取某个节点参数的当前**归一化**值（旋钮刷新用）。
    std::function<bool (int node_id, int param_index, double& normalised_value)> OnQueryKnobParam;
    // 第 46 轮（用户反馈"改旋钮改不到插件内部的值"）：把**三个**回调一次性注入。
    //   · 存下来给**以后新建的行**；
    //   · 并立刻刷到**已存在的行** —— 轨道行是动态重建的，只赋值字段会让已经建好的行
    //     拿不到回调（尤其是 `push`：它负责真正把值写进 DSP/插件，缺了就是"旋钮转不动"
    //     或"转了没反应"，而且**完全静默**）。
    //   旧代码只处理了 list/query 两个，`push` 仍靠直接赋值 —— 这正是漏网之鱼。
    void SetNodeParamCallbacks (std::function<std::vector<KnobParamEntry> (int)> list_params,
                                std::function<bool (int, int, double&)> query_param,
                                std::function<void (int, int, double)> push_param);

    //==========================================================================
    // 第 47 轮（用户要求："旋钮要跟着自动化曲线一起变"）：
    // 取"轨道音量/声像"的**实时值**（引擎里推子节点的当前值）。
    // 为什么不读模型：自动化写的是**引擎里的推子参数**，模型的手动值不会跟着变；
    // 读模型的话旋钮就一直停在手动值上（用户看到的"被旋钮钳制"）。
    // 参数：track_id、param_index（0=音量、1=声像）、输出**归一化**值（音量 0..1 线性）。
    //==========================================================================
    void SetTrackParamQuery (std::function<bool (int track_id, int param_index, double& value01)> cb);

    // 第 47 轮（用户要求"录制自动化"）：用户**手动**转动旋钮时的回调
    //（目标串 + 归一化值）。MainComponent 用它决定要不要往自动化曲线里写点。
    void SetAutomationWriteCallback (std::function<void (const juce::String& target, double value01)> cb);

    // 第 50 轮（用户要求"写入控制点时手动不应该被控制"）：用户**正在手动操作**哪个
    // 自动化目标（空串 = 松手/结束）。引擎据此让该目标的自动化暂时让位。
    void SetAutomationOverrideCallback (std::function<void (const juce::String& target)> cb);

    // 第 47 轮：注入的成员（也要能补刷到已存在的行）。
    std::function<bool (int, int, double&)> OnQueryTrackParam;
    std::function<void (const juce::String&, double)> OnAutomationWrite;
    // 第 50 轮：手动遮挡回调（同上，也要能补刷）。
    std::function<void (const juce::String&)> OnAutomationOverride;

    // 第 47 轮：15Hz 刷新旋钮的"当前值"（并重新解析一次绑定，解决
    //"插件晚于行加载导致旋钮显示未绑定"的问题）。
    void timerCallback() override;

private:
    // 行高提供者（第 17 轮）：绑定组头是普通轨道高度的一半（用户问题 6），
    // 因此布局不能再假设"每行 64px"。所有行组件实现本接口，
    // LayoutRows/resized 用累计偏移排布（否则组头之后的轨道会整体错位）。
    // 实现类定义在本 .cpp 的匿名命名空间里，所以这里必须是 public。
public:
    class RowHeightProvider
    {
    public:
        virtual ~RowHeightProvider() = default;
        virtual int GetRowHeight() const = 0;
    };

    // 单条轨道行：色块 + 名称 + 类型，右缘 M/S（静音/独奏）与"路由"按钮，
    // 左键选中，右键弹出菜单。
    // 第 99 轮：改为 public —— pattern 编辑器的轨道行复用同一个类
    //（"让 pattern 内的轨道完全和外面的轨道相等，直接用一个类"），
    // 通过 ConfigureAsPatternTrack 进入 pattern 模式；TrackListComponent 自身
    // 仍然只在内部创建它，不会泄漏可变状态。
public:
    // 第 103 轮 e：轨道头名称被省略号截断，鼠标悬停要能看全名。
    // juce::Component 本身**不**实现 TooltipClient（只有 Button/Label 等控件
    // 继承 SettableTooltipClient），所以这里显式加一个基类，才能用 setTooltip。
    class TrackRowComponent final : public juce::Component,
                                    public juce::SettableTooltipClient,
                                    public RowHeightProvider
    {
    public:
        // 第 20 轮（用户问题 13）：拖动回调组——轨道头/折叠头都要能拖动来快速上下移动。
        struct DragCallbacks
        {
            std::function<void (int track_id, const juce::MouseEvent&)> on_drag_start;
            std::function<void (const juce::MouseEvent&)> on_drag_move;
            std::function<void (const juce::MouseEvent&)> on_drag_end;
        };

        TrackRowComponent (int track_id,
                           ProjectModel& model,
                           std::function<void (int, bool)> on_select,
                           std::function<void (int)> on_context_menu,
                           std::function<void (int)> on_route,
                           std::function<void (int)> on_arm_changed,
                           DragCallbacks drag);
        void paint (juce::Graphics& g) override;
        // 第 103 轮 e（用户："轨道头文字鼠标悬停可以显示全程"）：
        // 名称在 paint 里带省略号绘制，长名字看不全。paint 时同步一次
        // setTooltip(完整名称)；子按钮各自有自己的 tooltip，优先级更高。
        void UpdateNameTooltip (const juce::String& name, const juce::ValueTree& node);
        // 第 93 轮（用户第 9 项）：轨道头发声闪白。
        // 声音一出来就"亮"（立刻），之后按帧衰减回默认（约 0.4 秒）。
        // 用 paintOverChildren 画在子控件之上 —— 用户看到的是整块轨道头被点亮，
        // 而按钮/旋钮的功能不受影响（只是短暂被白覆盖，alpha 很快降下去）。
        void paintOverChildren (juce::Graphics& g) override;
        void TickOnset (bool has_onset) noexcept;
        // 第 97 轮：闪白脏区宽度（取右侧控件的最小 x，避免整行重绘）。
        int FlashOverlayWidth() const noexcept;
        // 第 172 轮探针：直接设置闪白强度并量名字条以下的平均亮度（验证真画出来了）。
        void DebugSetFlash (float v) noexcept { _flash = v; repaint(); }
        float DebugMeasureBodyBrightness();
        juce::Image DebugSnapshot() { return createComponentSnapshot (getLocalBounds(), false); }
        void resized() override;
        void mouseDown (const juce::MouseEvent& event) override;
        void mouseDrag (const juce::MouseEvent& event) override;
        void mouseUp (const juce::MouseEvent& event) override;

        //======================================================================
        // 第 99 轮（用户："让 pattern 内的轨道完全和外面的轨道相等，直接用一个类，
        // 不然各个修改都要单独复制一遍不方便"）：
        // 构造后调用一次即进入"pattern 行"模式 —— 同一个类、同一套绘制，
        // 只有 静音/独奏 走 pattern 专属 API（pattern 轨没有混音总线/旋钮/录音）。
        //======================================================================
        void ConfigureAsPatternTrack (int clip_id, int pattern_track_id,
                                      const juce::ValueTree& track_node);
        bool IsPatternRow() const noexcept { return _pattern_clip_id != 0; }
        // 第 103 轮 c 诊断：公开一份 ResolveKnobTarget（探针/日志用）。
        bool DebugResolveKnob (int slot, double& min_v, double& max_v, double& step,
                               double& value, juce::String& display) const
        {
            return ResolveKnobTarget (slot, min_v, max_v, step, value, display);
        }
        juce::String DebugGetKnobTarget (int slot) const { return GetKnobTargetString (slot); }
        // 第 136 轮探针用：旋钮中央当前显示的短标签（VOL / PAN / 目标简写）。
        juce::String DebugKnobCenterText (int slot) const
        {
            return slot == 0 ? _knob_a.GetCenteredText() : _knob_b.GetCenteredText();
        }
        // 第 103 轮 c 诊断：行状态概览（M/S 是否可见 + 旋钮标签原文）。
        juce::String DebugRowSummary() const;
        juce::String DebugKnobHitTest();
        // 第 116 轮探针用：本行控件实际矩形（验证"按钮块右对齐 + 旋钮不越界"）。
        juce::String DebugLayoutRects() const;
        juce::Rectangle<int> DebugControlBounds (int slot) const
        {
            switch (slot)
            {
                case 0: return _mute_button.getBounds();
                case 1: return _solo_button.getBounds();
                case 2: return _route_button.getBounds();
                case 3: return _arm_button.getBounds();
                case 4: return _knob_a.getBounds();
                case 5: return _knob_b.getBounds();
                case 6: return _fold_button.getBounds();
                default: return {};
            }
        }
        bool DebugKnobsVisible() const noexcept { return _knob_a.isVisible(); }
        juce::String DebugArmAutoState() const
        {
            return " arm=" + juce::String (_arm_button.isVisible() ? 1 : 0)
                   + " auto=" + juce::String (_auto_switch_button.isVisible() ? 1 : 0);
        }

        int GetRowHeight() const override { return LaneHeight(); }

        void SetSelected (bool selected) noexcept { _selected = selected; repaint(); }
        bool DebugIsSelected() const noexcept { return _selected; }

        // 第 24 轮：轨道栏按轨道 id 找到行并刷新旋钮用。
        int GetTrackId() const noexcept { return _track_id; }
        // 只刷新旋钮的"数值"（不动绑定/值域）——连续量变化时避免重建整行。
        void RefreshKnobValues();
        // 按绑定重新解析值域并刷新（换绑定、或节点参数结构变化后调用）。
        void RefreshKnobsForce() { RefreshKnobs(); }
        // 第 47 轮：定时刷新 —— 值跟着参数/自动化走；绑定"从无效变有效"时自动重解析。
        void RefreshKnobValuesPeriodic();
        // 第 103 轮 g：按模型当前状态同步 ●（armed 才显示）与 Auto 开关。
        // 主列表由 30Hz 周期刷新调用；pattern 编辑器在 RebuildTrackHeaderRows 里调用。
        void UpdateArmAndAutoVisibility();
        void SetTrackParamQuery (std::function<bool (int, int, double&)> cb)
        {
            _on_query_track_param = std::move (cb);
        }
        void SetAutomationWriteCallback (std::function<void (const juce::String&, double)> cb)
        {
            _on_automation_write = std::move (cb);
        }
        // 第 50 轮（"写入控制点时手动不应该被控制"）：告知"用户正在手动操作哪个目标"
        //（传空串 = 松手/结束）。引擎据此让该目标的自动化暂时让位。
        void SetAutomationOverrideCallback (std::function<void (const juce::String&)> cb)
        {
            _on_automation_override = std::move (cb);
        }
        // 绑定到"节点参数"时需要把值直接推给 DSP（TrackListComponent 注入）。
        void SetPushNodeParam (std::function<void (int, int, double)> cb)
        {
            _on_push_node_param = std::move (cb);
        }
        // 第 146 轮（冻结）：行本身不知道引擎，冻结/失配状态由外层注入。
        void SetFreezeStateProviders (std::function<bool (int)> is_frozen,
                                      std::function<bool (int)> is_stale)
        {
            _is_frozen = std::move (is_frozen);
            _is_frozen_stale = std::move (is_stale);
            repaint();
        }
        // 第 46 轮（用户要求）：绑定旋钮之后**取消该轨行的选中态**
        //（选中高亮会盖住旋钮/标签，绑完就不需要它了）。
        void SetDeselectTracksCallback (std::function<void()> cb) { _on_deselect_tracks = std::move (cb); }
        // 第 44 轮（用户要求）：节点参数绑定用的两个回调 —— 由外层在实例化时注入。
        // 行是**动态重建**的，所以必须存在行自己身上，不能直接用外层的字段。
        void SetKnobParamCallbacks (std::function<std::vector<KnobParamEntry> (int)> list_params,
                                    std::function<bool (int, int, double&)> query_param)
        {
            _on_list_knob_params = std::move (list_params);
            _on_query_knob_param = std::move (query_param);
            // 第 103 轮 c：**注入后必须立刻重解析一次**。行的构造函数里就调过
            // RefreshKnobs，但那时这两个回调还是空的 → 绑定 plugin: 目标的行
            // （pattern 行默认绑组里 Fader）会停在"未绑定"，只能等 30Hz 周期刷新
            // 自愈；离屏/不可见时连周期刷新都不跑，就永远不显示。
            RefreshKnobs();
        }

    private:
        int _track_id;
        // 第 93 轮（用户第 9 项）：发声闪白的强度（0 = 默认，1 = 全亮），
        // 每 66ms 由 TrackListComponent::timerCallback 推进一次。
        float _flash = 0.0f;
        ProjectModel& _model;
        std::function<void (int, bool)> _on_select;
        std::function<void (int)> _on_context_menu;
        bool _selected = false;
        // 第 99 轮：pattern 行模式（0 = 主树行）。
        int _pattern_clip_id = 0;
        int _pattern_track_id = 0;
        juce::ValueTree _pattern_track_node;
        DragCallbacks _drag;
        juce::Point<float> _drag_origin;
        bool _dragging = false;
        // 第 46 轮（用户要求）：这次按下是否落在**左侧色条**上（= 拖动重排的抓手）。
        // 落在色条上时 mouseDown **不选中**（选中会 RebuildRows() 销毁本行 →
        // 正在拖的拖动直接断掉），改成松开时若没拖过再补选中。
        bool _on_colour_bar = false;
        juce::TextButton _mute_button;
        juce::TextButton _solo_button;
        juce::TextButton _route_button;
        // 第 117 轮（用户："我没法纵向折叠轨道"）：行尾的折叠箭头（▼ 折叠 / ▲ 展开）。
        juce::TextButton _fold_button;
        // 第 34 轮：录音预备（●）。仅乐器轨可见。
        juce::TextButton _arm_button;
        // 第 103 轮 g：自动化轨的"影响参数"开关（只对 kAutomation 轨显示）。
        juce::TextButton _auto_switch_button;
        std::function<void (int)> _on_arm_changed;

        // ---- 第 24 轮：轨道头两个可绑定旋钮（见 TrackKnobSlider 的说明）----
        // 槽位 0 = A，1 = B。绑定目标串存在轨道节点的 knobA / knobB 属性里。
        void RefreshKnobs();
        void ShowKnobMenu (int slot);
        void ApplyKnobValue (int slot, double value);
        // 解析某个槽位的目标串 -> 值域 + 当前值（无效目标返回 false）。
        bool ResolveKnobTarget (int slot, double& min_v, double& max_v, double& step,
                                double& value, juce::String& display) const;
        // 槽位当前的目标串（属性为空时回落到默认的 音量 / 声像）。
        juce::String GetKnobTargetString (int slot) const;
        // 第 103 轮 c：pattern 行旋钮的默认目标 = 关联组里默认 Fader 的音量/声像
        // （返回空串 = 该 pattern 还没有组）。目标串形如 plugin:<组>:<Fader>:0|1。
        juce::String PatternKnobTarget (int slot) const;
        juce::String KnobCenterText (int slot) const;
        // 第 103 轮 c：主树里“这一行是不是 pattern 轨道”（与上面的
        // IsPatternRow() = pattern 编辑器行模式，是两件事，别混）。
        bool IsPatternTrackRow() const;
        std::function<void (int, int, double)> _on_push_node_param;
        // 第 146 轮：冻结 / 指纹失配状态（由外层注入）。
        std::function<bool (int)> _is_frozen;
        std::function<bool (int)> _is_frozen_stale;
        // 第 46 轮：绑定后取消选中（由外层注入）。
        std::function<void()> _on_deselect_tracks;
        // 第 44 轮：节点参数绑定（列参数 / 查当前归一化值）。
        std::function<std::vector<KnobParamEntry> (int)> _on_list_knob_params;
        std::function<bool (int, int, double&)> _on_query_knob_param;
        // 第 47 轮：轨道音量/声像的实时值查询 + 手动操作旋钮的回调。
        std::function<bool (int, int, double&)> _on_query_track_param;
        std::function<void (const juce::String&, double)> _on_automation_write;
        // 第 50 轮：手动遮挡（传目标串 = 开始；空串 = 结束）。
        std::function<void (const juce::String&)> _on_automation_override;
        TrackKnobSlider _knob_a;
        TrackKnobSlider _knob_b;
        // 第 45 轮（用户要求"主界面节点下面显示这个是什么的旋钮"）：
        // 两个旋钮当前绑定目标的名字（由 RefreshKnobs 填好，paint 只负责画）。
        // 放在成员里是为了让 paint 不做查询（paint 里调引擎 = 每帧加锁，代价太大）。
        // 第 103 轮 g：两个旋钮当前的解析状态（enabled 不再用于表达它）。
        bool _knob_a_resolved = false;
        bool _knob_b_resolved = false;
        juce::String _knob_a_label;
        juce::String _knob_b_label;
        // 防止"程序化设值 -> onValueChange -> 再写模型"的回环。
        bool _updating_knobs = false;
        // 第 123 轮：名字条高度固定 16（= 折叠行高 32 的一半），两种状态一致。
        static constexpr int kNameHeight = 16;
        // 第 116 轮：右侧按钮块左边界（resized 里算、paint 里用来收窄文字区）。
        int _button_block_x = 0;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TrackRowComponent)
    };

    // 完全空白的占位行（用户问题 7）：折叠的绑定组必须**始终**为每个被隐藏的
    // 成员轨道输出等高空白，否则左侧行数与右侧 lane 数不一致 → 展开后整体错位。
    class PlaceholderRowComponent final : public juce::Component,
                                          public RowHeightProvider
    {
    public:
        PlaceholderRowComponent (int module_id, bool show_group_spine, juce::Colour colour)
            : _module_id (module_id), _show_group_spine (show_group_spine), _colour (colour) {}

        void paint (juce::Graphics& g) override;
        int GetRowHeight() const override { return kLaneHeight; }
        // 占位行不接受任何鼠标操作（不选中、不右键）。
        void mouseDown (const juce::MouseEvent&) override {}

    private:
        int _module_id = 0;
        bool _show_group_spine = false;
        juce::Colour _colour;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PlaceholderRowComponent)
    };

    // 颜色菜单项：色块 + 颜色名。
    class ColourMenuItemComponent final : public juce::PopupMenu::CustomComponent
    {
    public:
        ColourMenuItemComponent (juce::Colour colour);
        void paint (juce::Graphics& g) override;
        void getIdealSize (int& idealWidth, int& idealHeight) override;
    private:
        juce::Colour _colour;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ColourMenuItemComponent)
    };

    void RebuildRows();
    // 第 46 轮（用户要求）：清空当前选中的轨道（绑完旋钮后自动调用）。
    void ClearTrackSelection();
    void ShowAddTrackMenu();
    void ShowTrackContextMenu (int track_id);
    // 第 24 轮：某个轨道的"连续量"属性（音量/声像/旋钮绑定）变化时，
    // 只刷新那一行的旋钮（避免重建整行——重建会销毁正在被拖动的旋钮）。
    void RefreshRowKnobs (int track_id, bool full_refresh);
    // 第 27 轮（崩溃加固）：静音/独奏这类"视觉状态由模型推导（paint 里看
    // IsTrackMuted/IsTrackSoloed 决定按钮颜色）"的属性变化时，只需要那一行
    // 重画，**不能** RebuildRows() —— 那等于在按钮自己的 onClick 里把整行
    // （含该按钮）销毁重建。
    void RefreshRowRepaint (int track_id);
    //==========================================================================
    // 第 20 轮（用户问题 13）：轨道头 / 折叠头**拖动重排**。
    //
    // 用户要求"轨道头和折叠头要可以拖动来快速上下移动，注意保证编辑区和轨道对应"。
    // 关于"对应"：左侧行与右侧 lane 都来自同一个 BuildLaneList(_model)，
    // 而列表顺序 = 主树里 Track 子节点的顺序。因此拖动只需要**改主树顺序**
    // （ProjectModel::MoveTrackToIndex），左右两侧下一次布局就自动对齐——
    // 不存在"两侧各维护一份行序"的错位风险。
    struct DragState
    {
        bool active = false;
        bool is_module = false;      // true = 拖的是折叠头（整组一起挪）
        int track_id = -1;           // 拖轨道时的目标轨道
        int module_id = 0;           // 拖折叠头时的目标组
        int drop_display_index = -1; // 落点（BuildLaneList 的可见行序号）
        int start_y = 0;             // 按下时的 y（3px 阈值，区分点击与拖动）
        bool moved = false;          // 是否真的拖动过（没拖动就别写模型）
        // 拖折叠头时记录成员轨道 id（按下瞬间的快照，拖动过程中不变）。
        std::vector<int> module_members;
    };

    void BeginRowDrag (int track_id, const juce::MouseEvent& event);
    void BeginModuleDrag (int module_id, const juce::MouseEvent& event);
    void UpdateRowDrag (const juce::MouseEvent& event);
    void FinishRowDrag (const juce::MouseEvent& event, bool commit);
    // 把"可见行落点序号"换算成主树里的子节点序号（跳过被折叠隐藏的轨道）。
    int DisplayIndexToTreeIndex (int display_index) const;
    void PaintDragIndicator (juce::Graphics& g);
    // 轨道绑定组（用户问题 5）：把选中的轨道绑定成一组，可整体折叠/展开。
    // 绑定后折叠：组内轨道全部隐藏，只剩组头行（一个 lane 高度，显示用户设定的名称）。
    void BindSelectedTracks();
    void FormModuleFromSelection (int anchor_track_id);
    void ToggleModuleFolded (int module_id);
    void RenameModule (int module_id);
    void ShowModuleContextMenu (int module_id);
    void UnbindModule (int module_id);
    // （ConvertMasterBusToGroup 是 public，见上面 —— 第 28 轮按钮挪到组管理器。）
    void RenameTrack (int track_id);
    void ChangeTrackColour (int track_id);
    // 第 83 轮（C5）：ColourSelector 自由选色（与色板版 ChangeTrackColour 并存）。
    void ChooseTrackColour (int track_id);
    void RemoveSelectedTrack();
    void SetSelectedTrack (int track_id, bool add_to_selection);
    // 第 105 轮：点击行以外空白 = 取消所有选中（见 ClearSelection）。
    void mouseDown (const juce::MouseEvent& event) override;
    // 第 123 轮探针用：模拟点在容器某个 y（行内不清选中，真正空白才清）。
    void DebugClickContainerAt (int container_y)
    {
        if (LaneIndexAtY (_lanes, (double) container_y) >= 0)
            return;
        ClearSelection();
    }
    void ClearSelection();
    // 第 105 轮：录制工作流读选中轨（inst/audio 同时录）。
    const std::vector<int>& GetSelectedTrackIds() const noexcept { return _selected_track_ids; }
    // 第 133 轮探针用：按实际行 y 升序输出 "id@y,id@y..."，与时间线同名接口比对。
    juce::String DebugTrackOrderByY() const;

    // juce::ValueTree::Listener
    void valueTreeChildAdded (juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded) override;
    void valueTreeChildRemoved (juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenRemoved,
                                int indexFromWhichChildWasRemoved) override;
    // 第 133 轮：MoveTrack / MoveTrackToIndex / NormalizeModuleContiguity 用的都是
    // ValueTree::moveChild —— 只发 orderChanged，不发 Added/Removed。右侧时间线
    // 早就有这个回调会 RefreshLanes，左侧缺了它 → 移动轨道后行序与 lane 序错开。
    void valueTreeChildOrderChanged (juce::ValueTree& parentTree, int oldIndex,
                                    int newIndex) override;
    void valueTreePropertyChanged (juce::ValueTree& treeWhosePropertyHasChanged,
                                   const juce::Identifier& property) override;

    ProjectModel& _model;

    // 第 18 轮（用户问题 4）：去掉独立标题行（"轨道"Label），
    // 顶部区域高度与右侧时间线严格一致（见 SharedLayout.h 的 kTopAreaHeight）。
    juce::TextButton _new_track_button;
    juce::TextButton _link_button;
    juce::TextButton _delete_button;
    // 第 28 轮：`_master_group_button` 已移除（"主组→普通组"按钮搬到组管理器窗口）。
    LinkedViewport _viewport;
    juce::Component _rows_container;
    juce::Label _empty_label;
    // 第 35 轮：行重建次数。测试用它做**确定性**断言（"某操作不该重建整表"）——
    // 比较组件指针不可靠（销毁+同尺寸重建常拿到同一个地址）。仅测试读取。
    int _row_rebuild_count = 0;
    // 第 19 轮（用户问题 1/2）：行列表 = 与右侧时间线编辑区**共享**的 lane 列表。
    // 每一行的 y/高度都取自此列表，因此左侧轨道行与右侧 lane 逐行对应；
    // 绑定组头是半高的组头行；折叠时成员行不占位（空间彻底取消，下面内容上移）。
    std::vector<LaneInfo> _lanes;
    // 拖动重排状态（第 20 轮，用户问题 13）。
    DragState _drag_state;

    // 多选轨道 ID（Ctrl+点击追加）。
    std::vector<int> _selected_track_ids;
    // 第 133 轮：连续多个 moveChild 只排队一次异步重建。
    bool _order_rebuild_pending = false;
    int _primary_selected_track_id = -1;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TrackListComponent)
};

} // namespace august
