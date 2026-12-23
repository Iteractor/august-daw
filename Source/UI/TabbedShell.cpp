#include "TabbedShell.h"
#include "Theme.h"
#include "AppSettings.h"
#include "UiAnim.h"

#include <cmath>
#include <map>
#include <set>
#include <vector>

namespace august::ui
{

namespace
{
constexpr int kGap = 8;        // 分隔线更宽一点，好抓
constexpr int kRail = 24;      // 标题条收窄（24px 竖条 / 标题栏）
constexpr int kTitleBar = 24;
constexpr int kAnimMs = 150;   // 撑满 / 还原的过渡时长
constexpr int kFlashMs = 420;  // 闪两下
const juce::String kSettingsKey ("ui_tabbed_layout");

// 标题条配色统一从中性控件底色派生（绘制与探针查询共用）。
struct HeaderPalette
{
    juce::Colour bg;
    juce::Colour fg;
};
HeaderPalette ComputeHeaderPalette (const ThemePalette& t, bool active, bool hovered)
{
    const auto base_bg = t.control_bg;
    HeaderPalette p;
    // 同一中性色系的三个档位：常态向窗口底色压暗（退后），悬停回到控件底，
    // 选中向文字色提一档（前进）—— 深浅主题下都靠明度差分辨，不靠色相。
    p.bg = active ? base_bg.interpolatedWith (t.text, 0.16f)
                  : (hovered ? base_bg
                             : base_bg.interpolatedWith (t.window_bg, 0.35f));
    p.fg = active ? t.text : t.dim_text;
    return p;
}

struct TabData
{
    juce::String type, title;
    juce::Component* content = nullptr;
    std::function<void()> on_close;
    float weight = 1.0f;
    bool collapsed = false;
    bool closable = true;
};

struct BrowserData
{
    juce::String id;
    juce::String title;                       // 区域名（设置里显示/改名）
    juce::String dock = "right";              // left / right / top / bottom / center
    bool horizontal = true;
    std::vector<TabData> tabs;
    int active = -1;
    int maximized = -1;
    std::vector<float> saved_weights;
    std::vector<bool> saved_collapsed;
    juce::Rectangle<int> rect;
    std::vector<juce::Rectangle<int>> tab_rects, header_rects, body_rects;
};

struct PendingTab
{
    float weight = 1.0f;
    bool collapsed = false;
};
} // namespace

//==============================================================================
struct TabbedShell::Impl : private juce::Timer
{
    explicit Impl (TabbedShell& o) : owner (o) {}

    TabbedShell& owner;
    std::vector<BrowserData> browsers;
    float split_v = 0.755f;
    float split_left = 0.19f;
    float split_center = 0.80f;
    float split_top = 0.245f;                 // 顶部带高度占比
    bool sides_first = false;                 // 左右通高优先（默认 false = 顶底优先）
    juce::String fullscreen_id;               // 全屏显示的浏览器 id（空 = 无）
    juce::String last_active_type;            // 最近点过/激活的标签（快捷键用）
    juce::Rectangle<int> gap_v, gap_l, gap_r, gap_top;

    struct Header final : public juce::Component
    {
        Impl* impl = nullptr;
        juce::String type;
        int hover_zone = 0;          // 0 = 无，1 = 折叠按钮，2 = 关闭按钮
        bool armed_close = false;
        bool drag_pending = false;
        bool dragging = false;
        juce::Point<int> press_pos;

        bool isRail() const;
        bool canClose() const;
        juce::Rectangle<int> closeZone() const;
        juce::Rectangle<int> collapseZone() const;
        int zoneAt (juce::Point<int> p) const;
        void paint (juce::Graphics& g) override;
        void mouseMove (const juce::MouseEvent& e) override;
        void mouseExit (const juce::MouseEvent& e) override;
        void mouseDown (const juce::MouseEvent& e) override;
        void mouseDrag (const juce::MouseEvent& e) override;
        void mouseUp (const juce::MouseEvent& e) override;
        void mouseDoubleClick (const juce::MouseEvent& e) override;
        void showContextMenu();
    };

    std::vector<std::unique_ptr<Header>> headers;
    std::map<juce::String, PendingTab> pending_tabs;
    std::map<juce::String, juce::String> pending_active;
    // 上次保存布局时"还没打开"的标签页所在区域；下次打开按记住的
    // 区域恢复（旧实现只记权重/折叠，标签拖到别区保存后重开又回默认区域）。
    std::map<juce::String, juce::String> pending_home;

    // 撑满 / 还原过渡动画（按矩形插值，避免整棵主题重排）。
    struct SnapshotRect
    {
        juce::Rectangle<int> header, body;
        bool body_visible = false;
    };
    struct AnimItem
    {
        juce::String type;
        juce::Rectangle<float> h0, h1, b0, b1;
        bool bvis0 = false, bvis1 = false;
    };
    bool anim_active = false;
    double anim_start_ms = 0.0;
    std::vector<AnimItem> anim_items;

    // 被联动触发时闪两下。
    juce::String flash_type;
    double flash_start_ms = 0.0;
    bool flashing() const noexcept { return flash_type.isNotEmpty(); }
    float flashAlpha (const juce::String& type) const noexcept
    {
        if (flash_type != type)
            return 0.0f;
        const double t = juce::Time::getMillisecondCounterHiRes() - flash_start_ms;
        if (t < 0.0 || t >= (double) kFlashMs)
            return 0.0f;
        const double local = std::fmod (t, (double) kFlashMs * 0.5);
        const double pulse = juce::jlimit (0.0, 1.0, local / 170.0);
        return (float) (std::sin (pulse * juce::MathConstants<double>::pi) * 0.42);
    }

    // 内容组件要是被别的路径销毁了，立刻把标签摘掉，绝不留悬垂指针。
    struct ContentWatcher final : private juce::ComponentListener
    {
        explicit ContentWatcher (Impl& i) : impl (i) {}
        Impl& impl;
        void componentBeingDeleted (juce::Component& c) override { impl.forgetDeletedContent (&c); }
        void watch (juce::Component* c) { if (c != nullptr) c->addComponentListener (this); }
        void unwatch (juce::Component* c) { if (c != nullptr) c->removeComponentListener (this); }
    };
    std::unique_ptr<ContentWatcher> watcher;
    void watchContent (juce::Component* c) { if (watcher != nullptr) watcher->watch (c); }
    void unwatchContent (juce::Component* c) { if (watcher != nullptr) watcher->unwatch (c); }
    void forgetDeletedContent (juce::Component* c);

    // 拖动状态
    bool dragging_tab = false;
    juce::String drag_type, drag_target_id;
    int drag_target_index = 0;
    int drag_kind = 0;      // 0 = 无，1 = 区域分割线，2 = 标签分隔线
    int drag_which = 0;
    int drag_browser = -1, drag_index = -1;
    juce::Point<int> drag_start;
    float drag_start_a = 0.0f, drag_start_b = 0.0f;
    float drag_total_w = 1.0f;
    int drag_avail_px = 1;

    //--------------------------------------------------------------------------
    BrowserData* findBrowser (const juce::String& id)
    {
        for (auto& b : browsers)
            if (b.id == id)
                return &b;
        return nullptr;
    }
    const BrowserData* findBrowser (const juce::String& id) const
    {
        for (const auto& b : browsers)
            if (b.id == id)
                return &b;
        return nullptr;
    }
    BrowserData* browserOf (const juce::String& type, int* idx_out = nullptr)
    {
        for (auto& b : browsers)
            for (int i = 0; i < (int) b.tabs.size(); ++i)
                if (b.tabs[(size_t) i].type == type)
                {
                    if (idx_out != nullptr)
                        *idx_out = i;
                    return &b;
                }
        return nullptr;
    }
    const BrowserData* browserOf (const juce::String& type, int* idx_out = nullptr) const
    {
        for (const auto& b : browsers)
            for (int i = 0; i < (int) b.tabs.size(); ++i)
                if (b.tabs[(size_t) i].type == type)
                {
                    if (idx_out != nullptr)
                        *idx_out = i;
                    return &b;
                }
        return nullptr;
    }
    TabData* findTab (const juce::String& type, BrowserData** b_out = nullptr, int* idx_out = nullptr)
    {
        int idx = -1;
        if (auto* b = browserOf (type, &idx))
        {
            if (b_out != nullptr)
                *b_out = b;
            if (idx_out != nullptr)
                *idx_out = idx;
            return &b->tabs[(size_t) idx];
        }
        return nullptr;
    }

    Header* headerFor (const juce::String& type)
    {
        for (auto& h : headers)
            if (h->type == type)
                return h.get();
        return nullptr;
    }

    Header* ensureHeader (const juce::String& type)
    {
        if (auto* h = headerFor (type))
            return h;
        auto h = std::make_unique<Header>();
        h->impl = this;
        h->type = type;
        auto* raw = h.get();
        headers.push_back (std::move (h));
        owner.addAndMakeVisible (raw);
        raw->toFront (false);
        return raw;
    }

    void dropHeader (const juce::String& type)
    {
        for (int i = (int) headers.size() - 1; i >= 0; --i)
            if (headers[(size_t) i]->type == type)
                headers.erase (headers.begin() + i);
    }

    bool effCollapsed (const BrowserData& b, int i) const
    {
        if (i < 0 || i >= (int) b.tabs.size())
            return true;
        // （顶满浏览器修复）：顶满时目标浏览器不论原来是否折叠/区域撑满，
        // 都把它的标签全部展开并铺满整个窗口；其它浏览器压成它们的标题条
        // （不是缩到空矩形、也不是继续用原来的大矩形盖住目标内容）。
        if (fullscreen_id.isNotEmpty())
            return b.id != fullscreen_id;
        return b.tabs[(size_t) i].collapsed || (b.maximized >= 0 && b.maximized != i);
    }

    float avgWeight (const BrowserData& b) const
    {
        if (b.tabs.empty())
            return 1.0f;
        float s = 0.0f;
        for (const auto& t : b.tabs)
            s += juce::jmax (0.01f, t.weight);
        return s / (float) b.tabs.size();
    }

    void layoutAll();
    void layoutBrowser (BrowserData& b);
    void persist();
    void changed() { layoutAll(); persist(); owner.repaint(); }
    // 动画 / 闪烁
    std::map<juce::String, SnapshotRect> captureRects() const;
    void startAnimFrom (const std::map<juce::String, SnapshotRect>& old);
    void stopAnim (bool snap_to_final);
    void timerCallback() override;
    void ensureTimerRunning()
    {
        if ((anim_active || flashing()) && ! isTimerRunning())
            startTimerHz (60);
        if (! anim_active && ! flashing() && isTimerRunning())
            stopTimer();
    }
    // 标签分隔线命中（光标反馈与按下共用）。
    bool hitTabGap (juce::Point<int> p, int* bi_out = nullptr, int* idx_out = nullptr) const;
    void restoreMax (BrowserData& b);
    void maximize (BrowserData& b, int idx);
    void handleHeaderClick (const juce::String& type);
    void toggleMax (const juce::String& type);
    void requestClose (const juce::String& type);
    void doCloseTabInternal (const juce::String& type);
    void doMoveTab (const juce::String& type, const juce::String& target_id, int target_idx);
    void beginTabDrag (const juce::String& type);
    void updateTabDrag (juce::Point<int> shell_pos);
    void finishTabDrag();
    void repaintHeaders()
    {
        for (auto& h : headers)
            h->repaint();
    }
};

//==============================================================================
// Header
//==============================================================================
bool TabbedShell::Impl::Header::isRail() const
{
    int idx = -1;
    auto* b = impl->browserOf (type, &idx);
    // 横向排布区域里的标题默认就是竖条（展开/折叠都一样），
    // 不再只有折叠时才竖着。
    return b != nullptr && b->horizontal;
}
bool TabbedShell::Impl::Header::canClose() const
{
    int idx = -1;
    auto* b = impl->browserOf (type, &idx);
    // 允许把浏览器关空 —— 最后一个标签也能关。
    return b != nullptr && b->tabs[(size_t) idx].closable;
}

juce::Rectangle<int> TabbedShell::Impl::Header::closeZone() const
{
    auto b = getLocalBounds();
    if (isRail())
    {
        // （用户："浏览器竖向排布时，让 x 显示在便签页最上方"）：
        // 竖标题条上的关闭 × 从底部挪到最上方；折叠箭头排在它下面。
        if (! canClose())
            return {};
        return b.removeFromTop (18).reduced (3, 0);
    }
    if (! canClose())
        return {};
    return b.removeFromRight (19).reduced (2, 2);
}
juce::Rectangle<int> TabbedShell::Impl::Header::collapseZone() const
{
    auto b = getLocalBounds();
    if (isRail())
    {
        if (canClose())
            b.removeFromTop (18);
        return b.removeFromTop (18).reduced (3, 0);
    }
    // （用户："主编辑区横向排布时展开和名字重合了"）：没有关闭按钮时
    // 折叠箭头只占最右一格；旧实现无条件先让掉一格，箭头落在 w-38..w-19，
    // 而标题只预留 22px，于是文字与箭头重叠。现在箭头与标题预留区严格一致。
    if (canClose())
        b.removeFromRight (19);
    return b.removeFromRight (19).reduced (2, 2);
}
int TabbedShell::Impl::Header::zoneAt (juce::Point<int> p) const
{
    int idx = -1;
    auto* b = impl->browserOf (type, &idx);
    if (b == nullptr)
        return 0;
    if (canClose() && closeZone().contains (p))
        return 2;
    if (collapseZone().contains (p))
        return 1;
    return 0;
}

void TabbedShell::Impl::Header::paint (juce::Graphics& g)
{
    int idx = -1;
    auto* b = impl->browserOf (type, &idx);
    if (b == nullptr)
        return;
    const auto& tab = b->tabs[(size_t) idx];
    const auto& t = Theme::Current();
    const bool active = (b->active == idx);
    const bool rail = isRail();
    const bool col = impl->effCollapsed (*b, idx);

    // （用户："现在标签页标题颜色不统一，不要用蓝色"）：
    // 所有标题条统一从中性控件底色派生（同一套底、同一套字），不再混用
    // "选中=蓝 / 未选=蓝灰 / 折叠=更暗"三种颜色；选中只靠底色微亮 + 加粗文字
    // + 中性细线标出，完全不用强调蓝，亮色/暖色主题下也天然协调。
    const auto header_pal = ComputeHeaderPalette (t, active, hover_zone > 0);
    const auto tab_bg = header_pal.bg;
    const auto tab_fg = header_pal.fg;
    g.fillAll (tab_bg);

    // 与正文之间留一条中性细线（不靠色偏区分）
    g.setColour (t.grid_line);
    if (rail)
        g.fillRect (getWidth() - 1, 0, 1, getHeight());
    else
        g.fillRect (0, getHeight() - 1, getWidth(), 1);

    if (active)
    {
        g.setColour (t.text.withAlpha (0.72f));
        if (rail)
            g.fillRect (getWidth() - 2, 0, 2, getHeight());
        else
            g.fillRect (0, getHeight() - 2, getWidth(), 2);
    }

    const auto col_zone = collapseZone();
    const auto cls_zone = closeZone();

    g.setColour (tab_fg);
    if (! rail)
    {
        auto text_area = getLocalBounds();
        text_area.removeFromRight (canClose() ? 40 : 22);
        auto text = text_area.reduced (8, 0);
        g.setFont (august::ui::UiFontOptions (11.5f, active ? juce::Font::bold : juce::Font::plain));
        if (text.getWidth() > 0)
            g.drawText (tab.title, text, juce::Justification::centredLeft, true);
    }
    else
    {
        const auto font_opts = august::ui::UiFontOptions (11.0f, active ? juce::Font::bold
                                                                        : juce::Font::plain);
        g.setFont (font_opts);
        // 字距跟着字号缩放（1.5x 字号时仍按 12px 排会叠在一起）。
        const int step = juce::jmax (12, juce::roundToInt (juce::Font (font_opts).getHeight()));
        // 竖标题：顶部先留给关闭 × / 折叠箭头，标题从它们下面开始画。
        const int top_limit = collapseZone().getBottom() + 4;
        int y = top_limit;
        const auto str = tab.title;
        for (int i = 0; i < str.length() && y + step <= getHeight() - 1;)
        {
            const auto c = str[i];
            const int len = (c >= 0x10000) ? 2 : 1;
            g.drawText (str.substring (i, i + len),
                        juce::Rectangle<int> (0, y, getWidth(), step),
                        juce::Justification::centred, false);
            y += step;
            i += len;
        }
    }

    // 联动触发时标题条闪两下（盖在底色上、图标之下）。
    // 闪烁也改中性亮色，不再用蓝。
    const float fl = impl->flashAlpha (type);
    if (fl > 0.0f)
    {
        g.setColour (t.text.withAlpha (fl * 0.85f));
        g.fillRect (getLocalBounds());
    }

    // 折叠 / 展开箭头
    {
        const bool expanded = ! col;
        g.setColour (hover_zone == 1 ? t.text : tab_fg.withAlpha (0.82f));
        const float cx = (float) col_zone.getCentreX();
        const float cy = (float) col_zone.getCentreY();
        juce::Path p;
        if (expanded)
        {
            p.startNewSubPath (cx - 3.5f, cy - 1.8f);
            p.lineTo (cx, cy + 1.8f);
            p.lineTo (cx + 3.5f, cy - 1.8f);
        }
        else
        {
            p.startNewSubPath (cx - 1.8f, cy - 3.5f);
            p.lineTo (cx + 1.8f, cy);
            p.lineTo (cx - 1.8f, cy + 3.5f);
        }
        g.strokePath (p, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved,
                                               juce::PathStrokeType::rounded));
    }

    // 关闭 ×
    if (canClose())
    {
        g.setColour (hover_zone == 2 ? t.text : tab_fg.withAlpha (0.82f));
        const float cx = (float) cls_zone.getCentreX();
        const float cy = (float) cls_zone.getCentreY();
        const float r = 3.5f;
        g.drawLine (cx - r, cy - r, cx + r, cy + r, 1.5f);
        g.drawLine (cx + r, cy - r, cx - r, cy + r, 1.5f);
    }

}

void TabbedShell::Impl::Header::mouseMove (const juce::MouseEvent& e)
{
    const int z = zoneAt (e.getPosition());
    if (z != hover_zone)
    {
        hover_zone = z;
        repaint();
    }
}
void TabbedShell::Impl::Header::mouseExit (const juce::MouseEvent&)
{
    if (hover_zone != 0)
    {
        hover_zone = 0;
        repaint();
    }
}

void TabbedShell::Impl::Header::showContextMenu()
{
    int idx = -1;
    auto* b = impl->browserOf (type, &idx);
    if (b == nullptr)
        return;
    const auto& tab = b->tabs[(size_t) idx];
    const bool col = impl->effCollapsed (*b, idx);
    const bool maxed = (b->maximized == idx);

    juce::PopupMenu m;
    if (maxed)
        m.addItem (100, juce::String (u8"还原"));
    else
        m.addItem (101, juce::String (u8"在本区域撑满"));
    m.addItem (102, col ? juce::String (u8"展开") : juce::String (u8"折叠成标题条"));
    // 右键标签页 → 将这个浏览器全屏 / 退出全屏。
    const bool browser_fs = impl->fullscreen_id == b->id;
    m.addItem (105, browser_fs ? juce::String (u8"退出顶满浏览器")
                               : juce::String (u8"顶满浏览器（整个窗口）"));
    m.addSeparator();
    // 区域可增删/改名，右键菜单动态列出「移到 <区域名>」。
    juce::StringArray menu_browser_ids;
    for (const auto& mb : impl->browsers)
    {
        const int idx_in_menu = menu_browser_ids.size();
        menu_browser_ids.add (mb.id);
        m.addItem (200 + idx_in_menu,
                   juce::String (u8"移到「") + mb.title + juce::String (u8"」"), mb.id != b->id);
    }
    m.addSeparator();
    m.addItem (120, b->horizontal ? juce::String (u8"改为纵向排布")
                                  : juce::String (u8"改为横向排布"));
    if (canClose())
    {
        m.addSeparator();
        m.addItem (130, juce::String (u8"关闭"));
    }

    auto safe = juce::Component::SafePointer<TabbedShell> (&impl->owner);
    const juce::String type_copy = type;
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                     [safe, type_copy, menu_browser_ids] (int r)
                     {
                         auto* self = safe.getComponent();
                         if (self == nullptr || r == 0)
                             return;
                         auto& im = *self->_impl;
                         if (r == 100 || r == 101) { im.toggleMax (type_copy); return; }
                         if (r == 102) { self->toggleCollapse (type_copy); return; }
                         if (r == 105)
                         {
                             int bi = -1;
                             if (auto* bb = im.browserOf (type_copy, &bi))
                                 self->setBrowserFullscreen (bb->id, im.fullscreen_id != bb->id);
                             return;
                         }
                         if (r >= 200 && r - 200 < menu_browser_ids.size())
                         {
                             im.doMoveTab (type_copy, menu_browser_ids[r - 200], 9999);
                             return;
                         }
                         if (r == 120)
                         {
                             int idx2 = -1;
                             if (auto* bb = im.browserOf (type_copy, &idx2))
                             {
                                 bb->horizontal = ! bb->horizontal;
                                 im.changed();
                             }
                             return;
                         }
                         if (r == 130) { im.requestClose (type_copy); return; }
                     });
}

void TabbedShell::Impl::Header::mouseDown (const juce::MouseEvent& e)
{
    if (e.mods.isPopupMenu())
    {
        showContextMenu();
        return;
    }
    if (e.mods.isLeftButtonDown() == false)
        return;
    hover_zone = zoneAt (e.getPosition());
    press_pos = e.getPosition();
    armed_close = (hover_zone == 2);
    drag_pending = (hover_zone == 0);
    dragging = false;
    if (hover_zone == 1)
    {
        impl->owner.toggleCollapse (type);
        drag_pending = false;
    }
}

void TabbedShell::Impl::Header::mouseDrag (const juce::MouseEvent& e)
{
    if (! drag_pending && ! dragging)
        return;
    auto shell_pos = e.getEventRelativeTo (&impl->owner).getPosition();
    if (! dragging)
    {
        if (e.getDistanceFromDragStart() < 7)
            return;
        dragging = true;
        drag_pending = false;
        impl->beginTabDrag (type);
    }
    impl->updateTabDrag (shell_pos);
}

void TabbedShell::Impl::Header::mouseUp (const juce::MouseEvent& e)
{
    if (dragging)
    {
        dragging = false;
        drag_pending = false;
        impl->finishTabDrag();
        return;
    }
    if (armed_close)
    {
        armed_close = false;
        if (zoneAt (e.getPosition()) == 2)
        {
            impl->requestClose (type);
            return;
        }
    }
    if (drag_pending)
    {
        drag_pending = false;
        if (getLocalBounds().contains (e.getPosition()))
            impl->handleHeaderClick (type);
    }
}

void TabbedShell::Impl::Header::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (e.mods.isPopupMenu())
        return;
    if (zoneAt (e.getPosition()) != 0)
        return;
    impl->toggleMax (type);
}

//==============================================================================
// Impl：布局 / 状态
//==============================================================================
void TabbedShell::Impl::layoutAll()
{
    const auto area = owner.getLocalBounds();
    const int W = area.getWidth();
    const int H = area.getHeight();
    if (W <= kGap * 2 || H <= kGap * 2)
        return;

    auto* bc = findBrowser ("center");
    if (bc == nullptr)
        return;

    auto collect = [this] (const char* dock)
    {
        std::vector<BrowserData*> v;
        for (auto& b : browsers)
            if (b.dock == dock && ! b.tabs.empty())
                v.push_back (&b);
        return v;
    };
    auto lefts = collect ("left");
    auto rights = collect ("right");
    auto tops = collect ("top");
    auto bottoms = collect ("bottom");
    const bool has_center = ! bc->tabs.empty();
    const bool has_left = ! lefts.empty();
    const bool has_right = ! rights.empty();
    const bool has_top_strip = ! tops.empty();
    const bool has_bottom = ! bottoms.empty();
    // 窗口分成三层竖带（顶部带 / 中间带 / 底部带），
    // 中间带再横分成若干左列 + 中央 + 若干右列；同一侧多个区域平分该侧空间。
    // 默认配置（无顶部带、左右中各一个、底部一个）的几何与旧版逐像素一致。
    const bool has_middle = has_left || has_center || has_right;

    juce::Rectangle<int> top_strip, middle, bottom_strip;
    gap_v = {}; gap_l = {}; gap_r = {}; gap_top = {};

    // （用户："全屏浏览器应为顶满整个窗口，其他浏览器仍旧显示而不是完全覆盖"）：
    // 先照常算出所有区域的位置；布局末尾再让目标浏览器铺满整个外壳，其它浏览器
    // 只隐藏正文、保留标题条叠在上面（仍可看见 / 点击切换），不再把其它浏览器
    // 的几何清零藏起来。下面先只处理失效的全屏标记。
    if (fullscreen_id.isNotEmpty())
    {
        auto* fb = findBrowser (fullscreen_id);
        if (fb != nullptr && ! fb->tabs.empty())
        {
            // 正常布局会在下面照常执行。
        }
        else
        {
        // 全屏的浏览器暂时没有标签：如果布局里还有它的待打开标签（例如刚恢复
        // 布局、标签还没重新打开），保留全屏标记；否则清掉。
        bool has_pending = false;
        for (const auto& kv : pending_home)
            if (kv.second == fullscreen_id)
            {
                has_pending = true;
                break;
            }
        if (fb == nullptr || ! has_pending)
            fullscreen_id.clear();
        }
    }

    // 左右优先（左右侧栏通高，顶/底只在中间列）—— 与默认的
    // "顶底优先（顶/底横跨全宽、左右只在中间带）" 互为镜像。
    if (sides_first && has_center && (has_left || has_right) && (has_top_strip || has_bottom))
    {
        const int left_n = (int) lefts.size();
        const int right_n = (int) rights.size();
        int left_total = 0, center_w = 0, right_total = 0;
        if (left_n > 0)
        {
            left_total = juce::roundToInt ((float) (W - kGap) * split_left);
            left_total = juce::jlimit (110, juce::jmax (110, W - kGap - 260), left_total);
        }
        if (right_n > 0)
        {
            if (left_n > 0)
            {
                const int rest = W - left_total - kGap;
                center_w = juce::roundToInt ((float) (rest - kGap) * split_center);
                const int cmin = juce::jmin (200, juce::jmax (40, rest - kGap - 110));
                center_w = juce::jlimit (cmin, juce::jmax (cmin, rest - kGap - 110), center_w);
                right_total = juce::jmax (0, rest - kGap - center_w);
            }
            else
            {
                right_total = juce::roundToInt ((float) (W - kGap) * (1.0f - split_center));
                right_total = juce::jlimit (110, juce::jmax (110, W - kGap - 260), right_total);
                center_w = juce::jmax (0, W - right_total - kGap);
            }
        }
        else
        {
            center_w = juce::jmax (0, W - left_total - (left_n > 0 ? kGap : 0));
        }
        const int cx0 = left_n > 0 ? left_total + kGap : 0;

        juce::Rectangle<int> col_top, col_mid, col_bot;
        if (has_top_strip && has_bottom)
        {
            const int avail = juce::jmax (120, H - 2 * kGap);
            int top_h = juce::roundToInt ((float) avail * juce::jlimit (0.08f, 0.45f, split_top));
            int bot_h = juce::roundToInt ((float) avail * juce::jlimit (0.08f, 0.9f, 1.0f - split_v));
            top_h = juce::jlimit (60, juce::jmax (60, avail - 120), top_h);
            bot_h = juce::jlimit (60, juce::jmax (60, avail - top_h - 60), bot_h);
            const int mid_h = juce::jmax (0, avail - top_h - bot_h);
            col_top = { cx0, 0, center_w, top_h };
            gap_top = { cx0, top_h, center_w, kGap };
            col_mid = { cx0, top_h + kGap, center_w, mid_h };
            gap_v = { cx0, col_mid.getBottom(), center_w, kGap };
            col_bot = { cx0, col_mid.getBottom() + kGap, center_w,
                        H - col_mid.getBottom() - kGap };
        }
        else if (has_bottom)
        {
            int top_h = juce::roundToInt ((float) (H - kGap) * split_v);
            top_h = juce::jlimit (juce::jmin (80, H - kGap), juce::jmax (80, H - kGap - 50), top_h);
            col_mid = { cx0, 0, center_w, top_h };
            gap_v = { cx0, top_h, center_w, kGap };
            col_bot = { cx0, top_h + kGap, center_w, H - top_h - kGap };
        }
        else
        {
            const int avail = H - kGap;
            int top_h = juce::roundToInt ((float) avail * (1.0f - split_v));
            top_h = juce::jlimit (juce::jmin (80, avail), juce::jmax (80, avail - 50), top_h);
            col_top = { cx0, 0, center_w, top_h };
            gap_v = { cx0, top_h, center_w, kGap };
            col_mid = { cx0, top_h + kGap, center_w, H - top_h - kGap };
        }

        auto layout_strip_col = [this] (const juce::Rectangle<int>& strip,
                                        std::vector<BrowserData*>& list)
        {
            const int n = (int) list.size();
            if (n <= 0 || strip.isEmpty())
                return;
            const int inner = juce::jmax (0, strip.getWidth() - (n - 1) * kGap);
            int x = strip.getX();
            for (int i = 0; i < n; ++i)
            {
                const int w = (i == n - 1) ? juce::jmax (0, strip.getRight() - x)
                                           : juce::jmax (0, inner / n);
                const int ww = juce::jmin (w, juce::jmax (0, strip.getRight() - x));
                list[(size_t) i]->rect = { x, strip.getY(), ww, strip.getHeight() };
                x += ww + kGap;
            }
        };
        layout_strip_col (col_top, tops);
        layout_strip_col (col_bot, bottoms);

        if (left_n > 0)
        {
            const int inner = juce::jmax (0, left_total - (left_n - 1) * kGap);
            int cx = 0;
            for (int i = 0; i < left_n; ++i)
            {
                const int w = (i == left_n - 1) ? juce::jmax (0, left_total - cx)
                                                 : juce::jmax (0, inner / left_n);
                const int ww = juce::jmin (w, juce::jmax (0, left_total - cx));
                lefts[(size_t) i]->rect = { cx, 0, ww, H };
                cx += ww + kGap;
            }
            gap_l = { left_total, 0, kGap, H };
        }
        if (right_n > 0)
        {
            const int rx = W - right_total;
            const int inner = juce::jmax (0, right_total - (right_n - 1) * kGap);
            int cx = rx;
            for (int i = 0; i < right_n; ++i)
            {
                const int w = (i == right_n - 1) ? juce::jmax (0, W - cx)
                                                 : juce::jmax (0, inner / right_n);
                const int ww = juce::jmin (w, juce::jmax (0, W - cx));
                rights[(size_t) i]->rect = { cx, 0, ww, H };
                cx += ww + kGap;
            }
            gap_r = { rx - kGap, 0, kGap, H };
        }
        bc->rect = col_mid;
        for (auto& b : browsers)
            layoutBrowser (b);
        for (auto& h : headers)
            if (h->isVisible())
                h->toFront (false);
        return;
    }

    if (! has_middle)
    {
        if (has_top_strip && has_bottom)
        {
            const int avail = juce::jmax (0, H - kGap);
            int top_h = juce::roundToInt ((float) avail * juce::jlimit (0.08f, 0.9f, split_top));
            top_h = juce::jlimit (juce::jmin (60, avail), juce::jmax (60, avail - 60), top_h);
            top_strip = { 0, 0, W, top_h };
            gap_v = { 0, top_h, W, kGap };
            bottom_strip = { 0, top_h + kGap, W, H - top_h - kGap };
        }
        else if (has_top_strip) top_strip = { 0, 0, W, H };
        else if (has_bottom) bottom_strip = { 0, 0, W, H };
    }
    else if (has_top_strip && has_bottom)
    {
        const int avail = juce::jmax (120, H - 2 * kGap);
        int top_h = juce::roundToInt ((float) avail * juce::jlimit (0.08f, 0.45f, split_top));
        int bot_h = juce::roundToInt ((float) avail * juce::jlimit (0.08f, 0.9f, 1.0f - split_v));
        top_h = juce::jlimit (60, juce::jmax (60, avail - 120), top_h);
        bot_h = juce::jlimit (60, juce::jmax (60, avail - top_h - 60), bot_h);
        const int mid_h = juce::jmax (0, avail - top_h - bot_h);
        top_strip = { 0, 0, W, top_h };
        gap_top = { 0, top_h, W, kGap };
        middle = { 0, top_h + kGap, W, mid_h };
        gap_v = { 0, middle.getBottom(), W, kGap };
        bottom_strip = { 0, middle.getBottom() + kGap, W, H - middle.getBottom() - kGap };
    }
    else if (has_bottom)
    {
        // 与旧版完全一致：默认只有底部带时，上带高度 = (H-gap)*split_v。
        int top_h = juce::roundToInt ((float) (H - kGap) * split_v);
        top_h = juce::jlimit (juce::jmin (80, H - kGap), juce::jmax (80, H - kGap - 50), top_h);
        middle = { 0, 0, W, top_h };
        gap_v = { 0, top_h, W, kGap };
        bottom_strip = { 0, top_h + kGap, W, H - top_h - kGap };
    }
    else if (has_top_strip)
    {
        // 只有顶部带：占原底部带那份高度（"底部改到顶部" 只是换个位置）。
        const int avail = H - kGap;
        int top_h = juce::roundToInt ((float) avail * (1.0f - split_v));
        top_h = juce::jlimit (juce::jmin (80, avail), juce::jmax (80, avail - 50), top_h);
        top_strip = { 0, 0, W, top_h };
        gap_v = { 0, top_h, W, kGap };
        middle = { 0, top_h + kGap, W, H - top_h - kGap };
    }
    else
    {
        middle = { 0, 0, W, H };
    }

    for (auto& b : browsers)
        b.rect = {};

    // 顶部 / 底部带：同侧多个浏览器左右并排、平分宽度。
    auto layout_strip = [this] (const juce::Rectangle<int>& strip, std::vector<BrowserData*>& list)
    {
        const int n = (int) list.size();
        if (n <= 0 || strip.isEmpty())
            return;
        const int inner = juce::jmax (0, strip.getWidth() - (n - 1) * kGap);
        int x = strip.getX();
        for (int i = 0; i < n; ++i)
        {
            const int w = (i == n - 1) ? juce::jmax (0, strip.getRight() - x)
                                       : juce::jmax (0, inner / n);
            const int ww = juce::jmin (w, juce::jmax (0, strip.getRight() - x));
            list[(size_t) i]->rect = { x, strip.getY(), ww, strip.getHeight() };
            x += ww + kGap;
        }
    };
    layout_strip (top_strip, tops);
    layout_strip (bottom_strip, bottoms);

    if (has_middle)
    {
        const int band_x = middle.getX();
        const int band_y = middle.getY();
        const int band_w = middle.getWidth();
        const int band_h = middle.getHeight();
        const int left_n = (int) lefts.size();
        const int right_n = (int) rights.size();
        int left_total = 0, center_w = 0;

        if (left_n > 0)
        {
            left_total = juce::roundToInt ((float) (band_w - kGap) * split_left);
            left_total = juce::jlimit (110, juce::jmax (110, band_w - kGap - 260), left_total);
        }
        if (right_n > 0)
        {
            if (left_n > 0)
            {
                const int rest = band_w - left_total - kGap;
                center_w = juce::roundToInt ((float) (rest - kGap) * split_center);
                const int cmin = juce::jmin (200, juce::jmax (40, rest - kGap - 110));
                center_w = juce::jlimit (cmin, juce::jmax (cmin, rest - kGap - 110), center_w);
            }
            else
            {
                const int right_total = juce::roundToInt ((float) (band_w - kGap) * (1.0f - split_center));
                const int rt = juce::jlimit (110, juce::jmax (110, band_w - kGap - 260), right_total);
                center_w = juce::jmax (0, band_w - rt - kGap);
            }
        }

        int x = band_x;
        if (left_n > 0)
        {
            const int inner = juce::jmax (0, left_total - (left_n - 1) * kGap);
            int cx = band_x;
            for (int i = 0; i < left_n; ++i)
            {
                const int w = (i == left_n - 1) ? juce::jmax (0, band_x + left_total - cx)
                                                 : juce::jmax (0, inner / left_n);
                const int ww = juce::jmin (w, juce::jmax (0, band_x + left_total - cx));
                lefts[(size_t) i]->rect = { cx, band_y, ww, band_h };
                cx += ww + kGap;
            }
            x = band_x + left_total;
            if (has_center || right_n > 0)
            {
                gap_l = { x, band_y, kGap, band_h };
                x += kGap;
            }
        }
        if (has_center)
        {
            const int remaining = juce::jmax (0, band_x + band_w - x);
            int cw = (right_n > 0) ? center_w : remaining;
            if (right_n > 0)
                cw = juce::jmax (0, juce::jmin (cw, remaining - kGap));
            bc->rect = { x, band_y, cw, band_h };
            x += cw;
            if (right_n > 0)
            {
                gap_r = { x, band_y, kGap, band_h };
                x += kGap;
            }
        }
        if (right_n > 0)
        {
            const int rx = x;
            const int rw_total = juce::jmax (0, band_x + band_w - rx);
            const int inner = juce::jmax (0, rw_total - (right_n - 1) * kGap);
            int cx = rx;
            for (int i = 0; i < right_n; ++i)
            {
                const int w = (i == right_n - 1) ? juce::jmax (0, rx + rw_total - cx)
                                                 : juce::jmax (0, inner / right_n);
                const int ww = juce::jmin (w, juce::jmax (0, rx + rw_total - cx));
                rights[(size_t) i]->rect = { cx, band_y, ww, band_h };
                cx += ww + kGap;
            }
        }
    }

    for (auto& b : browsers)
        layoutBrowser (b);

    if (fullscreen_id.isNotEmpty())
    {
        if (auto* fb = findBrowser (fullscreen_id); fb != nullptr && ! fb->tabs.empty())
        {
            fb->rect = { 0, 0, W, H };
            layoutBrowser (*fb);
            for (auto& b : browsers)
                if (&b != fb)
                    for (auto& t : b.tabs)
                        if (t.content != nullptr)
                            t.content->setVisible (false);
        }
    }

    for (auto& h : headers)
        if (h->isVisible())
            h->toFront (false);
}

void TabbedShell::Impl::layoutBrowser (BrowserData& b)
{
    const int n = (int) b.tabs.size();
    b.tab_rects.assign ((size_t) n, {});
    b.header_rects.assign ((size_t) n, {});
    b.body_rects.assign ((size_t) n, {});
    if (n == 0)
        return;

    const bool h = b.horizontal;
    const int total_len = h ? b.rect.getWidth() : b.rect.getHeight();
    if (total_len <= 0)
    {
        // 区域没有空间（空浏览器 / 别的浏览器全屏）时，把标题条和内容藏掉。
        for (auto& tab : b.tabs)
        {
            if (auto* hd = headerFor (tab.type))
                hd->setVisible (false);
            if (tab.content != nullptr)
                tab.content->setVisible (false);
        }
        return;
    }

    // （用户："让标签页最小化不要飞出屏幕外"）：
    // 所有标签（尤其是折叠成标题条的）都必须落在本区域矩形内。
    // 旧实现用 min_needed = 48 * max(1, n_exp) + fixed + gaps 兜底，
    // 全折叠 / 区域很窄时会把末尾标题条顶出区域，甚至顶出窗口。
    int n_col = 0, n_exp = 0;
    for (int i = 0; i < n; ++i)
    {
        if (effCollapsed (b, i))
            ++n_col;
        else
            ++n_exp;
    }
    const int unit = h ? kRail : kTitleBar;
    const int min_open = 48;

    std::vector<int> lengths ((size_t) n, 0);
    const int gap_full = (n > 1) ? kGap : 0;
    const int gaps_full = (n - 1) * gap_full;
    const int need_full = n_col * unit + n_exp * min_open + gaps_full;
    const int need_min = n_col * unit + n_exp * min_open;

    // 展开的标签按权重分 avail，每格至少 min_open；按比例不足的格先钉到下限，
    // 再把余量分给其它格，保证总长恰好 = avail、绝不溢出。
    auto distribute_open = [&] (int avail)
    {
        std::vector<double> weights ((size_t) n, 1.0);
        std::vector<int> active;
        for (int i = 0; i < n; ++i)
            if (! effCollapsed (b, i))
            {
                weights[(size_t) i] = juce::jmax (0.01, (double) b.tabs[(size_t) i].weight);
                active.push_back (i);
            }
        if (active.empty())
            return;
        int remaining = juce::jmax (0, avail);
        for (;;)
        {
            double sum_w = 0.0;
            for (int i : active)
                sum_w += weights[(size_t) i];
            std::vector<int> still;
            bool pinned = false;
            for (int i : active)
            {
                const double share = (double) remaining * weights[(size_t) i]
                                     / juce::jmax (0.0001, sum_w);
                if (share < (double) min_open - 0.001)
                {
                    lengths[(size_t) i] = min_open;
                    remaining -= min_open;
                    pinned = true;
                }
                else
                {
                    still.push_back (i);
                }
            }
            if (still.empty())
                break;
            active = still;
            if (pinned)
                continue;

            std::vector<double> frac ((size_t) n, 0.0);
            int used = 0;
            for (int i : active)
            {
                const double exact = (double) remaining * weights[(size_t) i]
                                     / juce::jmax (0.0001, sum_w);
                lengths[(size_t) i] = (int) std::floor (exact + 1.0e-9);
                frac[(size_t) i] = exact - (double) lengths[(size_t) i];
                used += lengths[(size_t) i];
            }
            int rem = remaining - used;
            while (rem > 0)
            {
                int best = -1;
                for (int i : active)
                    if (best < 0 || frac[(size_t) i] > frac[(size_t) best])
                        best = i;
                if (best < 0)
                    break;
                ++lengths[(size_t) best];
                frac[(size_t) best] = -1.0;
                --rem;
            }
            break;
        }
    };

    int gap = gap_full;
    if (total_len >= need_full)
    {
        for (int i = 0; i < n; ++i)
            if (effCollapsed (b, i))
                lengths[(size_t) i] = unit;
        if (n_exp > 0)
            distribute_open (total_len - gaps_full - n_col * unit);
    }
    else if (total_len >= need_min)
    {
        // 空间不够留完整空隙：先把空隙压小，再分给展开的标签（每格仍至少 48）。
        gap = (n > 1) ? juce::jlimit (0, kGap, (total_len - need_min) / (n - 1)) : 0;
        for (int i = 0; i < n; ++i)
            if (effCollapsed (b, i))
                lengths[(size_t) i] = unit;
        if (n_exp > 0)
            distribute_open (total_len - (n - 1) * gap - n_col * unit);
    }
    else
    {
        // 区域窄到连标题条都放不下：不留空隙，按最小宽度等比压缩，绝不超过区域。
        gap = 0;
        std::vector<double> wants ((size_t) n, 0.0);
        double sum = 0.0;
        for (int i = 0; i < n; ++i)
        {
            wants[(size_t) i] = effCollapsed (b, i) ? (double) unit : (double) min_open;
            sum += wants[(size_t) i];
        }
        int used = 0;
        std::vector<double> frac ((size_t) n, 0.0);
        for (int i = 0; i < n; ++i)
        {
            const double exact = (double) total_len * wants[(size_t) i] / juce::jmax (1.0, sum);
            lengths[(size_t) i] = (int) std::floor (exact + 1.0e-9);
            frac[(size_t) i] = exact - (double) lengths[(size_t) i];
            used += lengths[(size_t) i];
        }
        int rem = total_len - used;
        while (rem > 0)
        {
            int best = -1;
            for (int i = 0; i < n; ++i)
                if (best < 0 || frac[(size_t) i] > frac[(size_t) best])
                    best = i;
            if (best < 0)
                break;
            ++lengths[(size_t) best];
            frac[(size_t) best] = -1.0;
            --rem;
        }
    }

    const int start = h ? b.rect.getX() : b.rect.getY();
    const int limit = start + total_len;
    int pos = start;
    for (int i = 0; i < n; ++i)
    {
        const bool col = effCollapsed (b, i);
        int len = juce::jmax (0, lengths[(size_t) i]);
        // 硬边界：任何情况下都不越过本区域
        len = juce::jmin (len, juce::jmax (0, limit - pos));
        juce::Rectangle<int> r = h
            ? juce::Rectangle<int> (pos, b.rect.getY(), len, b.rect.getHeight())
            : juce::Rectangle<int> (b.rect.getX(), pos, b.rect.getWidth(), len);
        b.tab_rects[(size_t) i] = r;
        auto inner = r;
        if (h)
        {
            // 横向排布（标签并排）→ 标题条默认就是竖着的左侧竖条；
            // 折叠时整块只剩这条竖条。
            b.header_rects[(size_t) i] = inner.removeFromLeft (juce::jmin (kRail, inner.getWidth()));
            b.body_rects[(size_t) i] = col ? juce::Rectangle<int>() : inner;
        }
        else
        {
            // 纵向排布（上下堆叠）→ 标题条在上方，横排文字。
            b.header_rects[(size_t) i] = inner.removeFromTop (juce::jmin (kTitleBar, inner.getHeight()));
            b.body_rects[(size_t) i] = col ? juce::Rectangle<int>() : inner;
        }
        pos += len + gap;
        if (pos > limit)
            pos = limit;
    }

    for (int i = 0; i < n; ++i)
    {
        auto& tab = b.tabs[(size_t) i];
        if (auto* hd = headerFor (tab.type))
        {
            hd->setBounds (b.header_rects[(size_t) i]);
            hd->setVisible (true);
        }
        if (tab.content != nullptr)
        {
            const bool show = ! effCollapsed (b, i) && ! b.body_rects[(size_t) i].isEmpty();
            tab.content->setVisible (show);
            if (show)
                tab.content->setBounds (b.body_rects[(size_t) i]);
        }
    }
}

//==============================================================================
// 动效与内容守护
//==============================================================================
std::map<juce::String, TabbedShell::Impl::SnapshotRect> TabbedShell::Impl::captureRects() const
{
    std::map<juce::String, SnapshotRect> out;
    for (const auto& b : browsers)
        for (int i = 0; i < (int) b.tabs.size(); ++i)
        {
            const auto& t = b.tabs[(size_t) i];
            SnapshotRect s;
            if ((size_t) i < b.header_rects.size())
                s.header = b.header_rects[(size_t) i];
            if ((size_t) i < b.body_rects.size())
                s.body = b.body_rects[(size_t) i];
            s.body_visible = t.content != nullptr && t.content->isVisible();
            out[t.type] = s;
        }
    return out;
}

void TabbedShell::Impl::startAnimFrom (const std::map<juce::String, SnapshotRect>& old)
{
    anim_items.clear();
    if (! AnimationsEnabled() || old.empty())
        return;
    for (const auto& b : browsers)
        for (int i = 0; i < (int) b.tabs.size(); ++i)
        {
            const auto& t = b.tabs[(size_t) i];
            const auto it = old.find (t.type);
            if (it == old.end())
                continue;
            SnapshotRect now;
            if ((size_t) i < b.header_rects.size())
                now.header = b.header_rects[(size_t) i];
            if ((size_t) i < b.body_rects.size())
                now.body = b.body_rects[(size_t) i];
            now.body_visible = t.content != nullptr && t.content->isVisible();
            if (now.header == it->second.header && now.body == it->second.body
                && now.body_visible == it->second.body_visible)
                continue;
            AnimItem ai;
            ai.type = t.type;
            ai.h0 = it->second.header.toFloat();
            ai.h1 = now.header.toFloat();
            ai.b0 = it->second.body.toFloat();
            ai.b1 = now.body.toFloat();
            ai.bvis0 = it->second.body_visible;
            ai.bvis1 = now.body_visible;
            anim_items.push_back (std::move (ai));
        }
    if (anim_items.empty())
        return;
    anim_active = true;
    anim_start_ms = juce::Time::getMillisecondCounterHiRes();
    ensureTimerRunning();
}

void TabbedShell::Impl::stopAnim (bool snap_to_final)
{
    if (! anim_active)
        return;
    anim_active = false;
    anim_items.clear();
    if (snap_to_final)
    {
        layoutAll();
        repaintHeaders();
        owner.repaint();
    }
    ensureTimerRunning();
}

void TabbedShell::Impl::timerCallback()
{
    const double now = juce::Time::getMillisecondCounterHiRes();
    if (anim_active)
    {
        const double t = (now - anim_start_ms) / (double) kAnimMs;
        if (t >= 1.0)
        {
            anim_active = false;
            anim_items.clear();
            layoutAll();
            repaintHeaders();
            owner.repaint();
        }
        else
        {
            const float e = 1.0f - (float) std::pow (1.0 - juce::jlimit (0.0, 1.0, t), 3.0);
            const auto lerpRect = [] (const juce::Rectangle<float>& a,
                                       const juce::Rectangle<float>& bb, float k)
            {
                const auto lerp = [k] (float x, float y) { return x + (y - x) * k; };
                return juce::Rectangle<int> (
                    juce::roundToInt (lerp (a.getX(), bb.getX())),
                    juce::roundToInt (lerp (a.getY(), bb.getY())),
                    juce::roundToInt (lerp (a.getWidth(), bb.getWidth())),
                    juce::roundToInt (lerp (a.getHeight(), bb.getHeight())));
            };
            for (const auto& ai : anim_items)
            {
                int idx = -1;
                auto* b = browserOf (ai.type, &idx);
                if (b == nullptr || idx < 0 || idx >= (int) b->tabs.size())
                    continue;
                if (auto* hd = headerFor (ai.type))
                    hd->setBounds (lerpRect (ai.h0, ai.h1, e));
                auto& tab = b->tabs[(size_t) idx];
                if (tab.content != nullptr)
                {
                    const bool vis = ai.bvis1 || (ai.bvis0 && t < 0.999);
                    tab.content->setVisible (vis);
                    const auto r = lerpRect (ai.b0, ai.b1, e);
                    if (vis && ! r.isEmpty())
                        tab.content->setBounds (r);
                }
            }
            owner.repaint();
        }
    }
    if (flash_type.isNotEmpty())
    {
        if (now - flash_start_ms >= (double) kFlashMs)
        {
            flash_type.clear();
            repaintHeaders();
            owner.repaint();
        }
        else
        {
            repaintHeaders();
        }
    }
    ensureTimerRunning();
}

bool TabbedShell::Impl::hitTabGap (juce::Point<int> p, int* bi_out, int* idx_out) const
{
    for (int bi = 0; bi < (int) browsers.size(); ++bi)
    {
        const auto& b = browsers[(size_t) bi];
        if (b.rect.isEmpty() || ! b.rect.contains (p))
            continue;
        for (int i = 0; i + 1 < (int) b.tabs.size(); ++i)
        {
            if (effCollapsed (b, i) || effCollapsed (b, i + 1))
                continue;
            const auto& r0 = b.tab_rects[(size_t) i];
            const auto& r1 = b.tab_rects[(size_t) i + 1];
            const auto gap = b.horizontal
                ? juce::Rectangle<int> (r0.getRight(), b.rect.getY(),
                                        juce::jmax (1, r1.getX() - r0.getRight()), b.rect.getHeight())
                : juce::Rectangle<int> (b.rect.getX(), r0.getBottom(), b.rect.getWidth(),
                                        juce::jmax (1, r1.getY() - r0.getBottom()));
            if (gap.contains (p))
            {
                if (bi_out != nullptr) *bi_out = bi;
                if (idx_out != nullptr) *idx_out = i;
                return true;
            }
        }
    }
    return false;
}

void TabbedShell::Impl::forgetDeletedContent (juce::Component* c)
{
    for (auto& b : browsers)
        for (int i = 0; i < (int) b.tabs.size(); ++i)
        {
            if (b.tabs[(size_t) i].content != c)
                continue;
            const auto type = b.tabs[(size_t) i].type;
            // 组件已经在析构中：绝不碰它，只把标签与标题条摘掉，避免悬垂指针。
            if (b.maximized >= 0)
                restoreMax (b);
            b.tabs.erase (b.tabs.begin() + i);
            dropHeader (type);
            if (b.tabs.empty())
                b.active = -1;
            else
            {
                if (b.active == i)
                    b.active = juce::jmin (i, (int) b.tabs.size() - 1);
                else if (b.active > i)
                    --b.active;
                bool any = false;
                for (const auto& t : b.tabs)
                    if (! t.collapsed)
                    {
                        any = true;
                        break;
                    }
                if (! any)
                    b.tabs[0].collapsed = false;
            }
            if (anim_active)
            {
                anim_items.erase (std::remove_if (anim_items.begin(), anim_items.end(),
                                                  [&type] (const AnimItem& a) { return a.type == type; }),
                                  anim_items.end());
                if (anim_items.empty())
                    anim_active = false;
            }
            if (flash_type == type)
                flash_type.clear();
            changed();
            return;
        }
}

void TabbedShell::Impl::persist()
{
    auto& s = august::GetAppSettings();
    s.setValue (kSettingsKey, owner.saveLayoutState());
    s.saveIfNeeded();
}

void TabbedShell::Impl::restoreMax (BrowserData& b)
{
    if (b.maximized < 0)
        return;
    if (b.saved_weights.size() == b.tabs.size() && b.saved_collapsed.size() == b.tabs.size())
    {
        for (size_t i = 0; i < b.tabs.size(); ++i)
        {
            b.tabs[i].weight = juce::jmax (0.01f, b.saved_weights[i]);
            b.tabs[i].collapsed = b.saved_collapsed[i];
        }
    }
    b.maximized = -1;
    b.saved_weights.clear();
    b.saved_collapsed.clear();
}

void TabbedShell::Impl::maximize (BrowserData& b, int idx)
{
    if (idx < 0 || idx >= (int) b.tabs.size())
        return;
    if (b.maximized == idx)
    {
        b.active = idx;
        return;
    }
    if (b.maximized >= 0)
        restoreMax (b);
    b.saved_weights.clear();
    b.saved_collapsed.clear();
    for (auto& t : b.tabs)
    {
        b.saved_weights.push_back (juce::jmax (0.01f, t.weight));
        b.saved_collapsed.push_back (t.collapsed);
    }
    for (int i = 0; i < (int) b.tabs.size(); ++i)
        b.tabs[(size_t) i].weight = (i == idx ? 100.0f : 1.0f);
    b.maximized = idx;
    b.active = idx;
}

void TabbedShell::Impl::handleHeaderClick (const juce::String& type)
{
    // 点了标签头就把键盘焦点交给外壳（随后传给主窗口），
    // 避免焦点留在旧标签的按钮/输入框上把空格吃掉。
    owner.grabKeyboardFocus();
    int idx = -1;
    auto* b = browserOf (type, &idx);
    if (b == nullptr)
        return;
    last_active_type = type;
    if (fullscreen_id.isNotEmpty() && b->id != fullscreen_id)
    {
        // 顶满浏览器时其它浏览器的标题条仍显示；点它们 = 把顶满切到那个浏览器。
        fullscreen_id = b->id;
        changed();
        return;
    }
    if (effCollapsed (*b, idx))
    {
        stopAnim (true);
        auto old = captureRects();
        if (b->maximized >= 0)
            restoreMax (*b);
        b->tabs[(size_t) idx].collapsed = false;
        b->active = idx;
        changed();
        startAnimFrom (old);
        return;
    }
    if (b->active != idx)
    {
        b->active = idx;
        repaintHeaders();
        persist();
    }
}

void TabbedShell::Impl::toggleMax (const juce::String& type)
{
    int idx = -1;
    auto* b = browserOf (type, &idx);
    if (b == nullptr)
        return;
    stopAnim (true);
    auto old = captureRects();
    if (b->maximized == idx)
        restoreMax (*b);
    else
        maximize (*b, idx);
    changed();
    startAnimFrom (old);   // 撑满 / 还原有过渡动画
}

void TabbedShell::Impl::requestClose (const juce::String& type)
{
    int idx = -1;
    auto* b = browserOf (type, &idx);
    if (b == nullptr)
        return;
    auto* tab = &b->tabs[(size_t) idx];
    // 允许把浏览器关空 —— 只剩不可关闭的主编辑区时仍然挡住。
    if (! tab->closable)
        return;
    auto cb = tab->on_close;
    auto safe = juce::Component::SafePointer<TabbedShell> (&owner);
    juce::MessageManager::callAsync ([safe, cb, type]
    {
        if (cb)
            cb();
        else if (safe.getComponent() != nullptr)
            safe.getComponent()->_impl->doCloseTabInternal (type);
    });
}

void TabbedShell::Impl::doCloseTabInternal (const juce::String& type)
{
    int idx = -1;
    auto* b = browserOf (type, &idx);
    if (b == nullptr)
        return;
    stopAnim (true);
    if (b->maximized >= 0)
        restoreMax (*b);
    auto tab = b->tabs[(size_t) idx];
    if (tab.content != nullptr)
        unwatchContent (tab.content);
    if (tab.content != nullptr && tab.content->getParentComponent() == &owner)
        owner.removeChildComponent (tab.content);
    if (tab.content != nullptr)
        tab.content->setVisible (false);
    b->tabs.erase (b->tabs.begin() + idx);
    dropHeader (type);
    if (b->active == idx)
        b->active = b->tabs.empty() ? -1 : juce::jmin (idx, (int) b->tabs.size() - 1);
    else if (b->active > idx)
        --b->active;
    if (! b->tabs.empty())
    {
        bool any = false;
        for (const auto& t : b->tabs)
            if (! t.collapsed)
            {
                any = true;
                break;
            }
        if (! any)
            b->tabs[0].collapsed = false;
    }
    changed();
}

void TabbedShell::Impl::doMoveTab (const juce::String& type, const juce::String& target_id, int target_idx)
{
    int si = -1;
    auto* src = browserOf (type, &si);
    auto* tgt = findBrowser (target_id);
    if (src == nullptr || tgt == nullptr)
        return;
    stopAnim (true);

    if (src == tgt)
    {
        if (src->maximized >= 0)
            restoreMax (*src);
        TabData tab = src->tabs[(size_t) si];
        src->tabs.erase (src->tabs.begin() + si);
        const int ti = juce::jlimit (0, (int) src->tabs.size(), target_idx);
        tab.collapsed = false;
        src->tabs.insert (src->tabs.begin() + ti, std::move (tab));
        src->active = ti;
        changed();
        return;
    }

    // 允许把源区域拖空（空区域自动收起，之后还能再打开）。
    if (src->tabs.empty())
        return;
    if (src->maximized >= 0)
        restoreMax (*src);
    if (tgt->maximized >= 0)
        restoreMax (*tgt);

    TabData tab = src->tabs[(size_t) si];
    src->tabs.erase (src->tabs.begin() + si);
    if (src->active == si)
        src->active = src->tabs.empty() ? -1 : juce::jmin (si, (int) src->tabs.size() - 1);
    else if (src->active > si)
        --src->active;

    tab.collapsed = false;
    tab.weight = avgWeight (*tgt);
    const int ti = juce::jlimit (0, (int) tgt->tabs.size(), target_idx);
    tgt->tabs.insert (tgt->tabs.begin() + ti, std::move (tab));
    tgt->active = ti;

    // 源区域全是折叠条时展开第一个，避免整块区域空掉。
    if (! src->tabs.empty())
    {
        bool any = false;
        for (const auto& t : src->tabs)
            if (! t.collapsed)
            {
                any = true;
                break;
            }
        if (! any)
            src->tabs[0].collapsed = false;
    }
    changed();
}

void TabbedShell::Impl::beginTabDrag (const juce::String& type)
{
    dragging_tab = true;
    drag_type = type;
    drag_target_id.clear();
    drag_target_index = 0;
}

void TabbedShell::Impl::updateTabDrag (juce::Point<int> shell_pos)
{
    if (! dragging_tab)
        return;
    drag_target_id.clear();
    auto* src = browserOf (drag_type);
    BrowserData* target = nullptr;
    for (auto& b : browsers)
        if (b.rect.contains (shell_pos))
        {
            target = &b;
            break;
        }
    if (target != nullptr)
    {
        const bool escape_single = (src != nullptr && target != src && src->tabs.size() <= 1);
        if (! escape_single)
        {
            int idx = 0;
            for (int i = 0; i < (int) target->tabs.size(); ++i)
            {
                if (target->tabs[(size_t) i].type == drag_type)
                    continue;
                const auto& r = target->tab_rects[(size_t) i];
                const int mid = target->horizontal ? r.getCentreX() : r.getCentreY();
                const int p = target->horizontal ? shell_pos.x : shell_pos.y;
                if (p < mid)
                    break;
                ++idx;
            }
            drag_target_id = target->id;
            drag_target_index = idx;
        }
    }
    owner.repaint();
}

void TabbedShell::Impl::finishTabDrag()
{
    if (! dragging_tab)
        return;
    dragging_tab = false;
    const auto tid = drag_target_id;
    const int idx = drag_target_index;
    drag_target_id.clear();
    owner.repaint();
    if (tid.isNotEmpty())
        doMoveTab (drag_type, tid, idx);
    drag_type.clear();
}

//==============================================================================
// TabbedShell 公共接口
//==============================================================================
TabbedShell::TabbedShell()
    : _impl (std::make_unique<Impl> (*this))
{
    setOpaque (true);
    // 切标签后把键盘焦点抓回外壳，保证空格等快捷键仍能到主窗口
    // （以前焦点留在上一个标签里的按钮上，空格被按钮吃掉，无法暂停）。
    setWantsKeyboardFocus (true);
    _impl->watcher = std::make_unique<Impl::ContentWatcher> (*_impl);
    auto add_browser = [this] (const juce::String& id, const char8_t* title, const char* dock,
                               bool horizontal)
    {
        BrowserData b;
        b.id = id;
        b.title = juce::String (title);
        b.dock = dock;
        b.horizontal = horizontal;
        _impl->browsers.push_back (std::move (b));
    };
    add_browser ("left", u8"左侧", "left", false);
    add_browser ("bottom", u8"底部", "bottom", true);
    add_browser ("right", u8"右侧", "right", false);
    add_browser ("center", u8"中央", "center", true);
}

TabbedShell::~TabbedShell()
{
    // 内容组件由调用方持有；窗口成员可能已经被先析构（内容随之销毁时守护器会把标签摘掉），
    // 这里只解绑仍然活着的内容，绝不主动销毁它们。
    for (const auto& b : _impl->browsers)
        for (const auto& t : b.tabs)
            if (t.content != nullptr)
                _impl->unwatchContent (t.content);
    _impl->stopAnim (false);
    _impl.reset();
}

void TabbedShell::setMainContent (juce::Component* content, const juce::String& title)
{
    openTab ("main", title, content, "center", false, false, {});
}

void TabbedShell::openTab (const juce::String& type, const juce::String& title, juce::Component* content,
                           const juce::String& home, bool stretch, bool closable,
                           std::function<void()> onCloseRequest)
{
    auto& im = *_impl;
    im.stopAnim (true);
    im.last_active_type = type;
    auto old = im.captureRects();
    int idx = -1;
    if (auto* eb = im.browserOf (type, &idx))
    {
        auto& tab = eb->tabs[(size_t) idx];
        if (eb->maximized >= 0)
            im.restoreMax (*eb);
        if (content != nullptr && content != tab.content)
        {
            if (tab.content != nullptr)
                im.unwatchContent (tab.content);
            if (tab.content != nullptr && tab.content->getParentComponent() == this)
                removeChildComponent (tab.content);
            if (content->getParentComponent() != nullptr)
                content->getParentComponent()->removeChildComponent (content);
            addChildComponent (content);
            tab.content = content;
            im.watchContent (content);
        }
        tab.title = title;
        tab.closable = closable;
        tab.on_close = std::move (onCloseRequest);
        tab.collapsed = false;
        im.pending_home.erase (type);
        eb->active = idx;
        if (stretch)
            im.maximize (*eb, idx);
        im.ensureHeader (type);
        im.changed();
        im.startAnimFrom (old);
        flashTab (type);
        return;
    }

    auto* b = im.findBrowser (home);
    if (auto ph = im.pending_home.find (type); ph != im.pending_home.end())
    {
        if (auto* saved = im.findBrowser (ph->second))
            b = saved;
        im.pending_home.erase (ph);
    }
    if (b == nullptr)
        b = im.findBrowser ("center");
    if (b == nullptr)
        return;
    if (b->maximized >= 0)
        im.restoreMax (*b);

    TabData tab;
    tab.type = type;
    tab.title = title;
    tab.content = content;
    tab.on_close = std::move (onCloseRequest);
    tab.closable = closable;
    tab.weight = im.avgWeight (*b);
    tab.collapsed = false;

    auto pit = im.pending_tabs.find (type);
    if (pit != im.pending_tabs.end())
    {
        tab.weight = juce::jmax (0.01f, pit->second.weight);
        tab.collapsed = pit->second.collapsed;
        im.pending_tabs.erase (pit);
    }
    if (content != nullptr)
    {
        if (content->getParentComponent() != nullptr)
            content->getParentComponent()->removeChildComponent (content);
        addChildComponent (content);
        im.watchContent (content);
    }
    b->tabs.push_back (std::move (tab));
    const int new_idx = (int) b->tabs.size() - 1;
    // 记住的激活项：它自己打开时才切过去；别的标签先打开时先不抢。
    auto act = im.pending_active.find (b->id);
    if (act != im.pending_active.end())
    {
        if (act->second == type)
        {
            b->active = new_idx;
            im.pending_active.erase (act);
        }
        else if (b->active < 0 || b->active >= new_idx)
        {
            b->active = new_idx;
        }
    }
    else
    {
        b->active = new_idx;
    }

    im.ensureHeader (type);
    if (stretch)
        im.maximize (*b, new_idx);
    im.changed();
    im.startAnimFrom (old);
}

void TabbedShell::closeTab (const juce::String& type)
{
    _impl->doCloseTabInternal (type);
}

void TabbedShell::requestCloseTab (const juce::String& type)
{
    _impl->requestClose (type);
}

void TabbedShell::activateTab (const juce::String& type, bool stretch)
{
    auto& im = *_impl;
    im.stopAnim (true);
    im.last_active_type = type;
    auto old = im.captureRects();
    int idx = -1;
    auto* b = im.browserOf (type, &idx);
    if (b == nullptr)
        return;
    if (im.fullscreen_id.isNotEmpty() && b->id != im.fullscreen_id)
    {
        im.fullscreen_id = b->id;
        im.changed();
    }
    if (b->maximized >= 0)
        im.restoreMax (*b);
    b->tabs[(size_t) idx].collapsed = false;
    b->active = idx;
    if (stretch)
        im.maximize (*b, idx);
    im.changed();
    im.startAnimFrom (old);
    flashTab (type);   // 联动打开已有标签页时标题条闪两下
}

void TabbedShell::flashTab (const juce::String& type)
{
    auto& im = *_impl;
    im.flash_type = type;
    im.flash_start_ms = juce::Time::getMillisecondCounterHiRes();
    im.ensureTimerRunning();
    im.repaintHeaders();
    repaint();
}

bool TabbedShell::isTabFlashing (const juce::String& type) const
{
    return _impl->flash_type == type;
}

bool TabbedShell::isLayoutAnimating() const noexcept { return _impl->anim_active; }

bool TabbedShell::isTabHeaderVertical (const juce::String& type) const
{
    int idx = -1;
    auto* b = _impl->browserOf (type, &idx);
    return b != nullptr && b->horizontal;
}

int TabbedShell::getTabHeaderThickness (const juce::String& type) const
{
    int idx = -1;
    auto* b = _impl->browserOf (type, &idx);
    if (b == nullptr || idx < 0 || (size_t) idx >= b->header_rects.size())
        return 0;
    const auto r = b->header_rects[(size_t) idx];
    return r.isEmpty() ? 0 : juce::jmin (r.getWidth(), r.getHeight());
}

juce::Colour TabbedShell::getTabHeaderBackgroundColour (const juce::String& type) const
{
    int idx = -1;
    auto* b = _impl->browserOf (type, &idx);
    if (b == nullptr)
        return {};
    return ComputeHeaderPalette (Theme::Current(), b->active == idx, false).bg;
}

juce::Colour TabbedShell::getTabHeaderTextColour (const juce::String& type) const
{
    int idx = -1;
    auto* b = _impl->browserOf (type, &idx);
    if (b == nullptr)
        return {};
    return ComputeHeaderPalette (Theme::Current(), b->active == idx, false).fg;
}

void TabbedShell::toggleCollapse (const juce::String& type)
{
    auto& im = *_impl;
    im.stopAnim (true);
    int idx = -1;
    auto* b = im.browserOf (type, &idx);
    if (b == nullptr)
        return;
    if (b->maximized >= 0)
        im.restoreMax (*b);
    auto& tab = b->tabs[(size_t) idx];
    tab.collapsed = ! tab.collapsed;
    if (! tab.collapsed)
        b->active = idx;
    // （用户："浏览器窗口最小化不要缩小动画"）：折叠/最小化立即生效，
    // 不再做布局插值动画（只保留撑满/还原的过渡）。
    im.changed();
}

void TabbedShell::setBrowserFullscreen (const juce::String& browser_id, bool fullscreen)
{
    auto& im = *_impl;
    juce::String target = fullscreen ? browser_id : juce::String();
    if (target.isNotEmpty())
    {
        auto* b = im.findBrowser (target);
        if (b == nullptr || b->tabs.empty())
            target.clear();
    }
    if (im.fullscreen_id == target)
        return;
    im.stopAnim (true);
    im.fullscreen_id = target;
    im.changed();
}

bool TabbedShell::isBrowserFullscreen() const
{
    return _impl->fullscreen_id.isNotEmpty();
}

juce::String TabbedShell::getBrowserFullscreenId() const
{
    return _impl->fullscreen_id;
}

void TabbedShell::setSidesFirst (bool sides_first)
{
    if (_impl->sides_first == sides_first)
        return;
    _impl->sides_first = sides_first;
    _impl->changed();
}

bool TabbedShell::isSidesFirst() const noexcept
{
    return _impl->sides_first;
}

bool TabbedShell::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey && _impl->fullscreen_id.isNotEmpty())
    {
        setBrowserFullscreen ({}, false);
        return true;
    }
    return false;
}

bool TabbedShell::hasTab (const juce::String& type) const
{
    return _impl->browserOf (type) != nullptr;
}

juce::Component* TabbedShell::getTabContent (const juce::String& type) const
{
    int idx = -1;
    if (auto* b = _impl->browserOf (type, &idx))
        return b->tabs[(size_t) idx].content;
    return nullptr;
}

void TabbedShell::setBrowserHorizontal (const juce::String& browser_id, bool horizontal)
{
    if (auto* b = _impl->findBrowser (browser_id))
    {
        if (b->horizontal != horizontal)
        {
            b->horizontal = horizontal;
            _impl->changed();
        }
    }
}

void TabbedShell::moveTabToBrowser (const juce::String& type, const juce::String& browser_id)
{
    _impl->doMoveTab (type, browser_id, 9999);
}

//==============================================================================
// 浏览器区域管理
//==============================================================================
std::vector<TabbedShell::BrowserInfo> TabbedShell::getBrowserInfos() const
{
    std::vector<BrowserInfo> out;
    for (const auto& b : _impl->browsers)
    {
        BrowserInfo info;
        info.id = b.id;
        info.title = b.title;
        info.dock = b.dock;
        info.horizontal = b.horizontal;
        out.push_back (std::move (info));
    }
    return out;
}

bool TabbedShell::hasBrowser (const juce::String& browser_id) const
{
    return _impl->findBrowser (browser_id) != nullptr;
}

juce::String TabbedShell::getBrowserTitle (const juce::String& browser_id) const
{
    if (auto* b = _impl->findBrowser (browser_id))
        return b->title;
    return {};
}

juce::String TabbedShell::getBrowserDock (const juce::String& browser_id) const
{
    if (auto* b = _impl->findBrowser (browser_id))
        return b->dock;
    return {};
}

juce::String TabbedShell::addBrowser (const juce::String& title_in, const juce::String& dock_in,
                                      bool horizontal)
{
    auto& im = *_impl;
    juce::String dock = dock_in;
    if (dock != "left" && dock != "right" && dock != "top" && dock != "bottom")
        dock = "right";
    int n = 1;
    juce::String id;
    for (;; ++n)
    {
        id = "b" + juce::String (n);
        if (im.findBrowser (id) == nullptr)
            break;
    }
    BrowserData b;
    b.id = id;
    b.title = title_in.trim();
    if (b.title.isEmpty())
        b.title = juce::String (u8"浏览器 ") + juce::String (n);
    b.dock = dock;
    b.horizontal = horizontal;
    im.browsers.push_back (std::move (b));
    im.changed();
    return id;
}

bool TabbedShell::removeBrowser (const juce::String& browser_id)
{
    auto& im = *_impl;
    auto* target = im.findBrowser (browser_id);
    if (target == nullptr || browser_id == "center" || target->dock == "center")
        return false;
    im.stopAnim (true);
    auto* center = im.findBrowser ("center");
    if (center == nullptr)
        return false;
    if (target->maximized >= 0)
        im.restoreMax (*target);
    if (center->maximized >= 0)
        im.restoreMax (*center);
    if (im.fullscreen_id == browser_id)
        im.fullscreen_id.clear();
    const float w = im.avgWeight (*center);
    for (auto& t : target->tabs)
    {
        t.collapsed = false;
        t.weight = w;
        center->tabs.push_back (std::move (t));
    }
    target->tabs.clear();
    if (! center->tabs.empty() && (center->active < 0 || center->active >= (int) center->tabs.size()))
        center->active = (int) center->tabs.size() - 1;
    for (int i = (int) im.browsers.size() - 1; i >= 0; --i)
        if (im.browsers[(size_t) i].id == browser_id)
            im.browsers.erase (im.browsers.begin() + i);
    im.pending_active.erase (browser_id);
    for (auto& kv : im.pending_home)
        if (kv.second == browser_id)
            kv.second = "center";
    im.changed();
    return true;
}

bool TabbedShell::renameBrowser (const juce::String& browser_id, const juce::String& title)
{
    auto& im = *_impl;
    auto* b = im.findBrowser (browser_id);
    if (b == nullptr)
        return false;
    const auto t = title.trim();
    if (t.isEmpty())
        return false;
    b->title = t;
    im.persist();
    return true;
}

bool TabbedShell::setBrowserDock (const juce::String& browser_id, const juce::String& dock)
{
    auto& im = *_impl;
    auto* b = im.findBrowser (browser_id);
    if (b == nullptr || browser_id == "center" || b->dock == "center")
        return false;
    if (dock != "left" && dock != "right" && dock != "top" && dock != "bottom")
        return false;
    if (b->dock == dock)
        return true;
    b->dock = dock;
    im.changed();
    return true;
}

bool TabbedShell::moveBrowser (const juce::String& browser_id, int delta)
{
    auto& im = *_impl;
    int idx = -1;
    for (int i = 0; i < (int) im.browsers.size(); ++i)
        if (im.browsers[(size_t) i].id == browser_id)
        {
            idx = i;
            break;
        }
    if (idx < 0 || delta == 0)
        return false;
    const int to = idx + delta;
    if (to < 0 || to >= (int) im.browsers.size())
        return false;
    std::swap (im.browsers[(size_t) idx], im.browsers[(size_t) to]);
    im.changed();
    return true;
}

void TabbedShell::applyBrowserPreset (const juce::String& preset_id)
{
    auto& im = *_impl;
    im.stopAnim (true);

    struct Spec { const char* id; const char8_t* title; const char* dock; bool horizontal; };
    static const Spec kLeft { "left", u8"左侧", "left", false };
    static const Spec kBottom { "bottom", u8"底部", "bottom", true };
    static const Spec kRight { "right", u8"右侧", "right", false };
    static const Spec kCenter { "center", u8"中央", "center", true };
    std::vector<Spec> specs;
    if (preset_id == "center_only")
        specs = { kCenter };
    else if (preset_id == "two_col")
        specs = { kLeft, kCenter };
    else if (preset_id == "two_rows")
        specs = { kBottom, kCenter };
    else if (preset_id == "three_col")
        specs = { kLeft, kRight, kCenter };
    else
        specs = { kLeft, kBottom, kRight, kCenter };

    std::vector<BrowserData> old = std::move (im.browsers);
    std::map<juce::String, std::vector<TabData>> kept_tabs;
    std::map<juce::String, int> kept_active;
    for (const auto& sp : specs)
    {
        const juce::String id (sp.id);
        for (auto& b : old)
            if (b.id == id)
            {
                kept_tabs[id] = std::move (b.tabs);
                kept_active[id] = b.active;
                break;
            }
    }
    std::vector<TabData> orphans;
    for (auto& b : old)
    {
        if (kept_tabs.find (b.id) != kept_tabs.end())
            continue;
        for (auto& t : b.tabs)
        {
            t.collapsed = false;
            orphans.push_back (std::move (t));
        }
    }
    std::vector<BrowserData> fresh;
    for (const auto& sp : specs)
    {
        BrowserData nb;
        nb.id = juce::String (sp.id);
        nb.title = juce::String (sp.title);
        nb.dock = juce::String (sp.dock);
        nb.horizontal = sp.horizontal;
        nb.tabs = std::move (kept_tabs[nb.id]);
        for (auto& t : nb.tabs)
        {
            t.weight = 1.0f;
            t.collapsed = false;
        }
        const auto ai = kept_active.find (nb.id);
        nb.active = nb.tabs.empty() ? -1
                                    : juce::jlimit (0, (int) nb.tabs.size() - 1,
                                                    ai != kept_active.end() ? ai->second : 0);
        fresh.push_back (std::move (nb));
    }
    for (auto& b : fresh)
        if (b.dock == "center")
        {
            const float w = im.avgWeight (b);
            for (auto& t : orphans)
            {
                t.weight = w;
                t.collapsed = false;
                b.tabs.push_back (std::move (t));
            }
            if (b.active < 0 && ! b.tabs.empty())
                b.active = 0;
            break;
        }
    im.browsers = std::move (fresh);
    im.split_v = 0.755f;
    im.split_left = 0.19f;
    im.split_center = 0.80f;
    im.split_top = 0.245f;
    im.fullscreen_id.clear();
    im.pending_tabs.clear();
    im.pending_active.clear();
    im.pending_home.clear();
    im.changed();
}

void TabbedShell::forgetSavedTabHome (const juce::String& type)
{
    _impl->pending_home.erase (type);
}

void TabbedShell::ensureBrowserMinWidth (const juce::String& browser_id, int min_px)
{
    auto& im = *_impl;
    const int W = getWidth();
    if (W <= 0 || min_px <= 0)
        return;
    auto* target = im.findBrowser (browser_id);
    if (target == nullptr)
        return;
    const int usable = W - kGap;
    if (usable <= 0)
        return;
    // 同侧可能有多个浏览器并列，每个都要分到 min_px，整条带要留够。
    int on_side = 0;
    for (const auto& b : im.browsers)
        if (b.dock == target->dock && ! b.tabs.empty())
            ++on_side;
    on_side = juce::jmax (1, on_side);
    const int need = min_px * on_side + (on_side - 1) * kGap;

    if (target->dock == "right")
    {
        auto* bl = im.findBrowser ("left");
        const bool has_left = bl != nullptr && ! bl->tabs.empty();
        if (! has_left)
        {
            const int right_now = juce::roundToInt ((float) W * (1.0f - im.split_center));
            if (right_now >= need)
                return;
            im.split_center = juce::jlimit (0.2f, 0.95f, 1.0f - (float) need / (float) W);
            im.changed();
            return;
        }
        int left_w = juce::roundToInt ((float) usable * im.split_left);
        left_w = juce::jlimit (110, juce::jmax (110, usable - 260), left_w);
        const int rest = W - left_w - kGap;
        const int inner = rest - kGap;
        if (inner <= 0)
            return;
        const int center_now = juce::roundToInt ((float) inner * im.split_center);
        const int right_now = inner - center_now;
        if (right_now >= need)
            return;
        const int max_center = juce::jmax (200, inner - need);
        const int new_center = juce::jmin (center_now, max_center);
        im.split_center = juce::jlimit (0.2f, 0.95f, (float) new_center / (float) inner);
        im.changed();
    }
    else if (target->dock == "left")
    {
        const int left_now = juce::roundToInt ((float) usable * im.split_left);
        if (left_now >= need)
            return;
        const int max_left = juce::jmax (110, usable - 260);
        const int want = juce::jmin (need, max_left);
        im.split_left = juce::jlimit (0.05f, 0.6f, (float) want / (float) usable);
        im.changed();
    }
    // 顶部/底部带的宽度 = 整窗宽按同侧个数平分，没有专门的宽度比例可调。
}

void TabbedShell::resized()
{
    _impl->stopAnim (false);
    _impl->layoutAll();
}

void TabbedShell::resetLayoutToDefault()
{
    auto& im = *_impl;
    im.stopAnim (true);
    // 除了恢复四个默认区域，也删掉用户自建的额外区域（里面的标签先回中央）。
    std::vector<TabData> orphans;
    for (auto& b : im.browsers)
    {
        const bool is_default = (b.id == "left" || b.id == "bottom" || b.id == "right" || b.id == "center");
        if (is_default)
            continue;
        for (auto& t : b.tabs)
        {
            t.collapsed = false;
            orphans.push_back (std::move (t));
        }
        b.tabs.clear();
    }
    std::vector<BrowserData> fresh;
    auto add_default = [&] (const juce::String& id, const char8_t* title, const char* dock, bool h)
    {
        BrowserData nb;
        nb.id = id;
        nb.title = juce::String (title);
        nb.dock = dock;
        nb.horizontal = h;
        for (auto& old : im.browsers)
            if (old.id == id)
            {
                nb.tabs = std::move (old.tabs);
                break;
            }
        for (auto& t : nb.tabs)
        {
            t.weight = 1.0f;
            t.collapsed = false;
        }
        nb.active = nb.tabs.empty() ? -1 : 0;
        fresh.push_back (std::move (nb));
    };
    add_default ("left", u8"左侧", "left", false);
    add_default ("bottom", u8"底部", "bottom", true);
    add_default ("right", u8"右侧", "right", false);
    add_default ("center", u8"中央", "center", true);
    for (auto& b : fresh)
        if (b.id == "center")
        {
            const float w = im.avgWeight (b);
            for (auto& t : orphans)
            {
                t.weight = w;
                t.collapsed = false;
                b.tabs.push_back (std::move (t));
            }
            if (b.active < 0 && ! b.tabs.empty())
                b.active = 0;
            break;
        }
    im.browsers = std::move (fresh);
    im.split_v = 0.755f;
    im.split_left = 0.19f;
    im.split_center = 0.80f;
    im.split_top = 0.245f;
    im.sides_first = false;
    im.fullscreen_id.clear();
    im.pending_tabs.clear();
    im.pending_active.clear();
    im.pending_home.clear();
    im.changed();
}

juce::String TabbedShell::saveLayoutState() const
{
    const auto& im = *_impl;
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty ("v", 2);
    root->setProperty ("sv", (double) im.split_v);
    root->setProperty ("sl", (double) im.split_left);
    root->setProperty ("sc", (double) im.split_center);
    root->setProperty ("st", (double) im.split_top);
    root->setProperty ("sides_first", im.sides_first);
    if (im.fullscreen_id.isNotEmpty())
        root->setProperty ("fs", im.fullscreen_id);
    juce::Array<juce::var> bs;
    for (const auto& b : im.browsers)
    {
        juce::DynamicObject::Ptr bo = new juce::DynamicObject();
        bo->setProperty ("id", b.id);
        bo->setProperty ("title", b.title);
        bo->setProperty ("dock", b.dock);
        bo->setProperty ("h", b.horizontal);
        if (b.active >= 0 && b.active < (int) b.tabs.size())
            bo->setProperty ("active", b.tabs[(size_t) b.active].type);
        juce::Array<juce::var> ts;
        for (const auto& t : b.tabs)
        {
            juce::DynamicObject::Ptr to = new juce::DynamicObject();
            to->setProperty ("type", t.type);
            to->setProperty ("w", (double) t.weight);
            to->setProperty ("c", t.collapsed);
            ts.add (juce::var (to.get()));
        }
        bo->setProperty ("tabs", ts);
        bs.add (juce::var (bo.get()));
    }
    root->setProperty ("browsers", bs);
    return juce::JSON::toString (juce::var (root.get()), false);
}

void TabbedShell::restoreLayoutState (const juce::String& state)
{
    if (state.isEmpty())
        return;
    auto& im = *_impl;
    juce::var parsed;
    if (juce::JSON::parse (state, parsed).failed())
        return;
    auto* root = parsed.getDynamicObject();
    if (root == nullptr || (int) root->getProperty ("v") <= 0)
        return;
    if (root->hasProperty ("sv"))
        im.split_v = juce::jlimit (0.15f, 0.92f, (float) (double) root->getProperty ("sv"));
    if (root->hasProperty ("sl"))
        im.split_left = juce::jlimit (0.05f, 0.6f, (float) (double) root->getProperty ("sl"));
    if (root->hasProperty ("sc"))
        im.split_center = juce::jlimit (0.2f, 0.95f, (float) (double) root->getProperty ("sc"));
    if (root->hasProperty ("st"))
        im.split_top = juce::jlimit (0.08f, 0.45f, (float) (double) root->getProperty ("st"));
    if (root->hasProperty ("sides_first"))
        im.sides_first = (bool) root->getProperty ("sides_first");
    im.fullscreen_id = root->hasProperty ("fs") ? root->getProperty ("fs").toString()
                                                : juce::String();

    auto* bs = root->getProperty ("browsers").getArray();
    if (bs == nullptr || bs->isEmpty())
        return;

    im.stopAnim (true);
    // 当前打开着的标签先记下来（按类型），重建浏览器列表时原样搬去记忆里的区域。
    std::map<juce::String, TabData> open_tabs;
    std::map<juce::String, juce::String> open_home;
    for (const auto& b : im.browsers)
        for (const auto& t : b.tabs)
        {
            open_tabs[t.type] = t;
            open_home[t.type] = b.id;
        }
    std::set<juce::String> placed;

    struct SavedTab { juce::String type; float w = 1.0f; bool c = false; };
    struct SavedBrowser
    {
        juce::String id, title, dock, active;
        bool horizontal = true;
        std::vector<SavedTab> tabs;
    };
    std::vector<SavedBrowser> saved;
    bool has_center_entry = false;
    for (const auto& bv : *bs)
    {
        auto* bo = bv.getDynamicObject();
        if (bo == nullptr)
            continue;
        SavedBrowser sb;
        sb.id = bo->getProperty ("id").toString();
        if (sb.id.isEmpty())
            continue;
        if (bo->hasProperty ("title"))
            sb.title = bo->getProperty ("title").toString();
        if (bo->hasProperty ("dock"))
            sb.dock = bo->getProperty ("dock").toString();
        if (sb.dock.isEmpty())
        {
            // 旧版本存下的旧状态没有 dock 字段，按默认四个区域推断。
            if (sb.id == "left") sb.dock = "left";
            else if (sb.id == "bottom") sb.dock = "bottom";
            else if (sb.id == "right") sb.dock = "right";
            else if (sb.id == "center") sb.dock = "center";
            else sb.dock = "right";
        }
        if (sb.dock != "left" && sb.dock != "right" && sb.dock != "top" && sb.dock != "bottom"
            && sb.dock != "center")
            sb.dock = "right";
        if (sb.id == "center")
            sb.dock = "center";
        if (sb.title.isEmpty())
        {
            if (sb.id == "left") sb.title = juce::String (u8"左侧");
            else if (sb.id == "bottom") sb.title = juce::String (u8"底部");
            else if (sb.id == "right") sb.title = juce::String (u8"右侧");
            else if (sb.id == "center") sb.title = juce::String (u8"中央");
            else sb.title = sb.id;
        }
        if (bo->hasProperty ("h"))
            sb.horizontal = (bool) bo->getProperty ("h");
        else
            sb.horizontal = (sb.id == "bottom" || sb.id == "center");
        if (sb.dock == "center")
        {
            if (has_center_entry)
                sb.dock = "right";
            else
                has_center_entry = true;
        }
        sb.active = bo->getProperty ("active").toString();
        if (auto* ts = bo->getProperty ("tabs").getArray())
        {
            for (const auto& tv : *ts)
            {
                auto* to = tv.getDynamicObject();
                if (to == nullptr)
                    continue;
                SavedTab st;
                st.type = to->getProperty ("type").toString();
                if (st.type.isEmpty())
                    continue;
                st.w = (float) (double) to->getProperty ("w");
                if (! (st.w > 0.0f))
                    st.w = 1.0f;
                st.c = (bool) to->getProperty ("c");
                sb.tabs.push_back (std::move (st));
            }
        }
        saved.push_back (std::move (sb));
    }
    if (saved.empty())
        return;
    if (! has_center_entry)
    {
        SavedBrowser sb;
        sb.id = "center";
        sb.title = juce::String (u8"中央");
        sb.dock = "center";
        sb.horizontal = true;
        saved.push_back (std::move (sb));
        has_center_entry = true;
    }

    // 按 JSON 顺序重建浏览器列表；只有实际打开着的标签才搬内容组件，
    // 没打开的标签只记 pending（下次打开按记忆落位）。
    std::vector<BrowserData> fresh;
    for (const auto& sb : saved)
    {
        BrowserData nb;
        nb.id = sb.id;
        nb.title = sb.title;
        nb.dock = sb.dock;
        nb.horizontal = sb.horizontal;
        nb.active = -1;
        for (const auto& st : sb.tabs)
        {
            auto it = open_tabs.find (st.type);
            if (it != open_tabs.end() && placed.find (st.type) == placed.end())
            {
                TabData t = it->second;
                t.weight = juce::jmax (0.01f, st.w);
                t.collapsed = st.c;
                nb.tabs.push_back (std::move (t));
                placed.insert (st.type);
            }
            else if (it == open_tabs.end())
            {
                PendingTab pt;
                pt.weight = juce::jmax (0.01f, st.w);
                pt.collapsed = st.c;
                im.pending_tabs[st.type] = pt;
                im.pending_home[st.type] = sb.id;
            }
        }
        if (sb.active.isNotEmpty())
            im.pending_active[sb.id] = sb.active;
        fresh.push_back (std::move (nb));
    }
    BrowserData* center_new = nullptr;
    for (auto& b : fresh)
        if (b.dock == "center") { center_new = &b; break; }
    // 记忆里没出现的已打开标签：留在原区域（区域没了就回中央），绝不丢。
    for (const auto& kv : open_tabs)
    {
        if (placed.find (kv.first) != placed.end())
            continue;
        const auto it = open_home.find (kv.first);
        BrowserData* dst = nullptr;
        if (it != open_home.end())
            for (auto& b : fresh)
                if (b.id == it->second) { dst = &b; break; }
        if (dst == nullptr)
            dst = center_new;
        if (dst != nullptr)
            dst->tabs.push_back (kv.second);
        placed.insert (kv.first);
    }

    im.browsers = std::move (fresh);

    // 激活项：记忆里的 active 若已打开就切过去；否则默认第一个。
    for (auto& b : im.browsers)
    {
        auto pa = im.pending_active.find (b.id);
        if (pa != im.pending_active.end())
        {
            bool matched = false;
            for (int i = 0; i < (int) b.tabs.size(); ++i)
                if (b.tabs[(size_t) i].type == pa->second)
                {
                    b.active = i;
                    matched = true;
                    break;
                }
            if (matched || b.tabs.empty())
                im.pending_active.erase (pa);
        }
        if (b.active < 0 && ! b.tabs.empty())
            b.active = 0;
    }
    im.changed();
}

//------------------------------------------------------------------------------
// 查询
//------------------------------------------------------------------------------
juce::String TabbedShell::getMaximizedType() const
{
    for (const auto& b : _impl->browsers)
        if (b.maximized >= 0 && b.maximized < (int) b.tabs.size())
            return b.tabs[(size_t) b.maximized].type;
    return {};
}
juce::String TabbedShell::getActiveTabType() const
{
    // 快捷键执行时以"键盘焦点所在的内容"为准。只更新最近点过的
    // 标题条会记错：用户点进主编辑区/钢琴窗内部后，最后点过的标题可能仍是说明书，
    // 于是 Ctrl+Shift+T/F 会顶满错误的标签/浏览器。
    if (auto* focused = juce::Component::getCurrentlyFocusedComponent(); focused != nullptr)
    {
        for (const auto& b : _impl->browsers)
            for (const auto& t : b.tabs)
                for (auto* p = focused; p != nullptr; p = p->getParentComponent())
                    if (t.content != nullptr && p == t.content)
                        return t.type;
    }
    if (hasTab (_impl->last_active_type))
        return _impl->last_active_type;
    // 兜底：取任意区域里最近的激活标签。
    for (const auto& b : _impl->browsers)
        if (b.active >= 0 && b.active < (int) b.tabs.size())
            return b.tabs[(size_t) b.active].type;
    return {};
}
juce::String TabbedShell::getActiveBrowserId() const
{
    const auto type = getActiveTabType();
    if (auto* b = _impl->browserOf (type))
        return b->id;
    return "center";
}
void TabbedShell::toggleTabMaximized (const juce::String& type)
{
    _impl->toggleMax (type);
}
juce::String TabbedShell::getTabBrowser (const juce::String& type) const
{
    if (auto* b = _impl->browserOf (type))
        return b->id;
    return {};
}
bool TabbedShell::isTabCollapsed (const juce::String& type) const
{
    int idx = -1;
    if (auto* b = _impl->browserOf (type, &idx))
        return _impl->effCollapsed (*b, idx);
    return false;
}
bool TabbedShell::isTabMaximized (const juce::String& type) const
{
    int idx = -1;
    auto* b = _impl->browserOf (type, &idx);
    return b != nullptr && b->maximized == idx;
}
int TabbedShell::getNumTabs() const
{
    int n = 0;
    for (const auto& b : _impl->browsers)
        n += (int) b.tabs.size();
    return n;
}
int TabbedShell::getNumTabsInBrowser (const juce::String& browser_id) const
{
    if (auto* b = _impl->findBrowser (browser_id))
        return (int) b->tabs.size();
    return 0;
}
bool TabbedShell::isBrowserHorizontal (const juce::String& browser_id) const
{
    if (auto* b = _impl->findBrowser (browser_id))
        return b->horizontal;
    return true;
}
float TabbedShell::getSplitRatio (int which) const
{
    if (which == 0) return _impl->split_v;
    if (which == 1) return _impl->split_left;
    if (which == 2) return _impl->split_center;
    if (which == 3) return _impl->split_top;
    return 0.0f;
}
juce::Rectangle<int> TabbedShell::getBrowserBounds (const juce::String& browser_id) const
{
    if (auto* b = _impl->findBrowser (browser_id))
        return b->rect;
    return {};
}
juce::Rectangle<int> TabbedShell::getTabBounds (const juce::String& type) const
{
    int idx = -1;
    if (auto* b = _impl->browserOf (type, &idx))
        return b->tab_rects[(size_t) idx];
    return {};
}

//------------------------------------------------------------------------------
// 绘制
//------------------------------------------------------------------------------
void TabbedShell::paint (juce::Graphics& g)
{
    const auto& t = Theme::Current();
    g.fillAll (t.window_bg);

    auto& im = *_impl;
    // （用户要求）：浏览器之间的分隔做成"微微金属质感"的灰色中细线 ——
    // 2px 主线（上/左暗、下/右亮，像一条拉丝金属边）+ 1px 淡阴影；
    // 中点仍保留拖动把手（下面接着画）。
    // （UI 评审）：三条线不再写死色值，改从主题槽位派生 ——
    // 主线上暗/下亮形成拉丝金属边，浅色主题下也保证清晰可见。
    const auto metal_line = t.grid_line.interpolatedWith (t.dim_text, 0.55f);
    const auto metal_hi = t.grid_line.interpolatedWith (t.text, 0.30f);
    const auto metal_shadow = t.grid_line.withAlpha (0.55f);
    auto draw_metal_h = [&g, &metal_line, &metal_hi, &metal_shadow] (juce::Rectangle<int> gap)
    {
        if (gap.isEmpty())
            return;
        const int y = gap.getCentreY();
        g.setColour (metal_line);
        g.fillRect (gap.getX(), y - 1, gap.getWidth(), 1);
        g.setColour (metal_hi);
        g.fillRect (gap.getX(), y, gap.getWidth(), 1);
        g.setColour (metal_shadow);
        g.fillRect (gap.getX(), y + 1, gap.getWidth(), 1);
    };
    auto draw_metal_v = [&g, &metal_line, &metal_hi, &metal_shadow] (juce::Rectangle<int> gap)
    {
        if (gap.isEmpty())
            return;
        const int x = gap.getCentreX();
        g.setColour (metal_line);
        g.fillRect (x - 1, gap.getY(), 1, gap.getHeight());
        g.setColour (metal_hi);
        g.fillRect (x, gap.getY(), 1, gap.getHeight());
        g.setColour (metal_shadow);
        g.fillRect (x + 1, gap.getY(), 1, gap.getHeight());
    };
    draw_metal_h (im.gap_v);
    draw_metal_h (im.gap_top);
    draw_metal_v (im.gap_l);
    draw_metal_v (im.gap_r);

    // 区域分割线中点画一小段把手，暗示可拖
    g.setColour (t.grid_line.withAlpha (0.9f));
    if (! im.gap_v.isEmpty())
        g.fillRect (im.gap_v.getCentreX() - 18, im.gap_v.getCentreY() - 1, 36, 2);
    if (! im.gap_top.isEmpty())
        g.fillRect (im.gap_top.getCentreX() - 18, im.gap_top.getCentreY() - 1, 36, 2);
    if (! im.gap_l.isEmpty())
        g.fillRect (im.gap_l.getCentreX() - 1, im.gap_l.getCentreY() - 14, 2, 28);
    if (! im.gap_r.isEmpty())
        g.fillRect (im.gap_r.getCentreX() - 1, im.gap_r.getCentreY() - 14, 2, 28);

    // 标签之间的分隔线给一小段抓手，明确“这里可以拖来拉伸”。
    g.setColour (Theme::Shade (t.grid_line, 0.22f));
    for (const auto& b : im.browsers)
    {
        for (int i = 0; i + 1 < (int) b.tabs.size(); ++i)
        {
            if (im.effCollapsed (b, i) || im.effCollapsed (b, i + 1))
                continue;
            const auto& r0 = b.tab_rects[(size_t) i];
            const auto& r1 = b.tab_rects[(size_t) i + 1];
            if (b.horizontal)
            {
                const int x = (r0.getRight() + r1.getX()) / 2;
                g.fillRect (x - 1, b.rect.getCentreY() - 12, 3, 24);
            }
            else
            {
                const int y = (r0.getBottom() + r1.getY()) / 2;
                g.fillRect (b.rect.getCentreX() - 12, y - 1, 24, 3);
            }
        }
    }

    if (im.dragging_tab && im.drag_target_id.isNotEmpty())
    {
        if (auto* tb = im.findBrowser (im.drag_target_id))
        {
            g.setColour (t.text.withAlpha (0.75f));
            g.drawRect (tb->rect, 1);
            std::vector<juce::Rectangle<int>> rects;
            for (int i = 0; i < (int) tb->tabs.size(); ++i)
                if (tb->tabs[(size_t) i].type != im.drag_type)
                    rects.push_back (tb->tab_rects[(size_t) i]);
            const int idx = im.drag_target_index;
            if (tb->horizontal)
            {
                int x;
                if (idx <= 0) x = tb->rect.getX() + 1;
                else if (idx - 1 < (int) rects.size()) x = rects[(size_t) (idx - 1)].getRight() + 3;
                else x = tb->rect.getRight() - 3;
                g.fillRect (x, tb->rect.getY(), 3, tb->rect.getHeight());
            }
            else
            {
                int y;
                if (idx <= 0) y = tb->rect.getY() + 1;
                else if (idx - 1 < (int) rects.size()) y = rects[(size_t) (idx - 1)].getBottom() + 3;
                else y = tb->rect.getBottom() - 3;
                g.fillRect (tb->rect.getX(), y, tb->rect.getWidth(), 3);
            }
        }
    }
}

//------------------------------------------------------------------------------
// 鼠标：区域分割线 + 标签分隔线
//------------------------------------------------------------------------------
void TabbedShell::mouseMove (const juce::MouseEvent& e)
{
    auto& im = *_impl;
    const auto p = e.getPosition();
    int bi = 0, ti = 0;
    if (im.gap_v.contains (p) || im.gap_top.contains (p))
        setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
    else if (im.gap_l.contains (p) || im.gap_r.contains (p))
        setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
    else if (im.hitTabGap (p, &bi, &ti))
        setMouseCursor (im.browsers[(size_t) bi].horizontal
                            ? juce::MouseCursor::LeftRightResizeCursor
                            : juce::MouseCursor::UpDownResizeCursor);
    else
        setMouseCursor (juce::MouseCursor::NormalCursor);
}
void TabbedShell::mouseExit (const juce::MouseEvent&)
{
    setMouseCursor (juce::MouseCursor::NormalCursor);
}

void TabbedShell::mouseDown (const juce::MouseEvent& e)
{
    if (! e.mods.isLeftButtonDown())
        return;
    auto& im = *_impl;
    im.stopAnim (true);
    const auto p = e.getPosition();
    if (im.gap_top.contains (p))
    {
        im.drag_kind = 1; im.drag_which = 3; im.drag_start = p;
        return;
    }
    if (im.gap_v.contains (p))
    {
        im.drag_kind = 1; im.drag_which = 0; im.drag_start = p;
        return;
    }
    if (im.gap_l.contains (p))
    {
        im.drag_kind = 1; im.drag_which = 1; im.drag_start = p;
        return;
    }
    if (im.gap_r.contains (p))
    {
        im.drag_kind = 1; im.drag_which = 2; im.drag_start = p;
        return;
    }
    int bi = -1, ti = -1;
    if (im.drag_kind == 0 && im.hitTabGap (p, &bi, &ti))
    {
        auto& b = im.browsers[(size_t) bi];
        im.drag_kind = 2;
        im.drag_browser = bi;
        im.drag_index = ti;
        im.drag_start = p;
        im.drag_start_a = b.tabs[(size_t) ti].weight;
        im.drag_start_b = b.tabs[(size_t) ti + 1].weight;
        float sum_w = 0.0f;
        int avail = 0;
        for (int k = 0; k < (int) b.tabs.size(); ++k)
        {
            if (im.effCollapsed (b, k))
                continue;
            sum_w += juce::jmax (0.01f, b.tabs[(size_t) k].weight);
            avail += b.horizontal ? b.tab_rects[(size_t) k].getWidth()
                                  : b.tab_rects[(size_t) k].getHeight();
        }
        im.drag_total_w = juce::jmax (0.01f, sum_w);
        im.drag_avail_px = juce::jmax (1, avail);
    }
}

void TabbedShell::mouseDrag (const juce::MouseEvent& e)
{
    auto& im = *_impl;
    if (im.drag_kind == 0)
        return;
    const auto p = e.getPosition();
    const auto area = getLocalBounds();

    if (im.drag_kind == 1)
    {
        auto has_dock_tabs = [&im] (const char* dock)
        {
            for (const auto& b : im.browsers)
                if (b.dock == dock && ! b.tabs.empty())
                    return true;
            return false;
        };
        const int H = area.getHeight();
        if (im.drag_which == 3)
        {
            // 顶部带与中间带之间的分界线（只有同时有顶带和底带时才有）。
            const int avail = juce::jmax (1, H - 2 * kGap);
            const int top_h = juce::jlimit (60, juce::jmax (60, avail - 60), p.y);
            im.split_top = juce::jlimit (0.08f, 0.45f, (float) top_h / (float) avail);
        }
        else if (im.drag_which == 0)
        {
            const bool has_t = has_dock_tabs ("top");
            const bool has_b = has_dock_tabs ("bottom");
            if (has_t && has_b)
            {
                const int avail = juce::jmax (1, H - 2 * kGap);
                const int bot_h = juce::jlimit (60, juce::jmax (60, avail - 60), H - (p.y + kGap));
                im.split_v = juce::jlimit (0.15f, 0.92f, 1.0f - (float) bot_h / (float) avail);
            }
            else if (has_t)
            {
                const int top_h = juce::jlimit (60, juce::jmax (60, H - kGap - 60), p.y);
                im.split_v = juce::jlimit (0.15f, 0.92f,
                                           1.0f - (float) top_h / (float) juce::jmax (1, H - kGap));
            }
            else
            {
                const int top_h = juce::jlimit (60, juce::jmax (60, H - kGap - 60), p.y);
                im.split_v = juce::jlimit (0.15f, 0.92f,
                                           (float) top_h / (float) juce::jmax (1, H - kGap));
            }
        }
        else if (im.drag_which == 1)
        {
            const int lw = juce::jlimit (100, juce::jmax (100, area.getWidth() - kGap - 280), p.x);
            im.split_left = (float) lw / (float) juce::jmax (1, area.getWidth() - kGap);
        }
        else
        {
            const int left_w = juce::jlimit (100, juce::jmax (100, area.getWidth() - kGap - 280),
                                             juce::roundToInt ((float) (area.getWidth() - kGap) * im.split_left));
            const int rest_w = area.getWidth() - left_w - kGap;
            const int cx = p.x - (left_w + kGap);
            const int cw = juce::jlimit (160, juce::jmax (160, rest_w - kGap - 100), cx);
            im.split_center = (float) cw / (float) juce::jmax (1, rest_w - kGap);
        }
        im.layoutAll();
        repaint();
        return;
    }

    if (im.drag_kind == 2 && im.drag_browser >= 0 && im.drag_browser < (int) im.browsers.size())
    {
        auto& b = im.browsers[(size_t) im.drag_browser];
        if (im.drag_index + 1 >= (int) b.tabs.size())
            return;
        const int delta = b.horizontal ? (p.x - im.drag_start.x) : (p.y - im.drag_start.y);
        const float sum_pair = im.drag_start_a + im.drag_start_b;
        float w1 = im.drag_start_a + (float) delta * (im.drag_total_w / (float) im.drag_avail_px);
        w1 = juce::jlimit (0.02f, juce::jmax (0.02f, sum_pair - 0.02f), w1);
        b.tabs[(size_t) im.drag_index].weight = w1;
        b.tabs[(size_t) im.drag_index + 1].weight = juce::jmax (0.02f, sum_pair - w1);
        im.layoutBrowser (b);
        repaint();
    }
}

void TabbedShell::mouseUp (const juce::MouseEvent&)
{
    auto& im = *_impl;
    if (im.drag_kind != 0)
    {
        im.drag_kind = 0;
        im.drag_browser = -1;
        im.drag_index = -1;
        im.persist();
    }
}

} // namespace august::ui
