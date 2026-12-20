#include "MissingPluginDialog.h"

#include "ChooserLifetime.h"
#include "DroppedFileKinds.h"
#include "LoadingOverlay.h"
#include "Theme.h"

#include <thread>

namespace august::ui {

namespace {

juce::String ShortenPath (const juce::String& path, int max_chars = 72)
{
    if (path.length() <= max_chars)
        return path;
    // 保留尾部（文件名/包名比盘符有意义），前面用省略号。
    return juce::String (u8"…") + path.substring (path.length() - max_chars + 1);
}

} // namespace

//==============================================================================
class MissingPluginDialog::Content final : public juce::Component,
                                           private juce::ListBoxModel
{
public:
    Content (MissingPluginDialog& owner, ProjectModel& model, AudioEngine& engine,
             std::vector<august::MissingPluginRef> missing)
        : _owner (owner),
          _model (model),
          _engine (engine),
          _list ("missing plugins", this),
          _auto (juce::String (u8"自动寻找")),
          _manual (juce::String (u8"手动匹配…")),
          _apply (juce::String (u8"应用并继续")),
          _abandon (juce::String (u8"全部放弃"))
    {
        _items.reserve (missing.size());
        for (const auto& ref : missing)
        {
            Item item;
            item.ref = ref;
            _items.push_back (std::move (item));
        }

        _title.setText (juce::String (u8"发现 ") + juce::String ((int) _items.size())
                            + juce::String (u8" 个插件没能加载"),
                        juce::dontSendNotification);
        _title.setFont (august::ui::UiFontOptions (16.0f).withStyle ("Bold"));
        _title.setColour (juce::Label::textColourId, august::ui::Theme::Current().text);
        addAndMakeVisible (_title);

        _subtitle.setJustificationType (juce::Justification::topLeft);
        _subtitle.setFont (august::ui::UiFontOptions (12.5f));
        _subtitle.setColour (juce::Label::textColourId, august::ui::Theme::Current().dim_text);
        _subtitle.setText (juce::String (
                               u8"这些插件在工程里保留了位置和参数，但本机没能加载。\n"
                               u8"可以「自动寻找」（在插件目录里按文件名/插件名找），也可以选中某一条「手动匹配…」\n"
                               u8"指定具体文件。自动没找到的条目会标出来，仍然可以手动匹配或全部放弃。"),
                           juce::dontSendNotification);
        addAndMakeVisible (_subtitle);

        _list.setRowHeight (56);
        _list.setColour (juce::ListBox::backgroundColourId, august::ui::Theme::Current().panel_bg);
        _list.setColour (juce::ListBox::outlineColourId, august::ui::Theme::Current().grid_line);
        _list.setOutlineThickness (1);
        _list.selectRow (0);
        addAndMakeVisible (_list);

        _status.setFont (august::ui::UiFontOptions (12.0f));
        _status.setColour (juce::Label::textColourId, august::ui::Theme::Current().dim_text);
        _status.setText (juce::String (u8"选择一种处理方式。什么都不改就点「全部放弃」。"),
                         juce::dontSendNotification);
        addAndMakeVisible (_status);

        _auto.onClick = [this] { StartAutoSearch(); };
        _manual.onClick = [this] { ManualMatchSelected(); };
        _apply.onClick = [this] { ApplyAndClose (true); };
        _abandon.onClick = [this] { FinishAndClose (false); };
        addAndMakeVisible (_auto);
        addAndMakeVisible (_manual);
        addAndMakeVisible (_apply);
        addAndMakeVisible (_abandon);

        RefreshButtons();
    }

    ~Content() override
    {
        _list.setModel (nullptr);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (august::ui::Theme::Current().window_bg);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (16, 12);

        _title.setBounds (area.removeFromTop (24));
        area.removeFromTop (4);
        _subtitle.setBounds (area.removeFromTop (52));
        area.removeFromTop (8);

        auto buttons = area.removeFromBottom (30);
        _status.setBounds (area.removeFromBottom (20));
        area.removeFromBottom (6);
        _list.setBounds (area);

        buttons.removeFromRight (8);
        _abandon.setBounds (buttons.removeFromRight (96));
        buttons.removeFromRight (8);
        _apply.setBounds (buttons.removeFromRight (110));
        // 从左到右：自动寻找 → 手动匹配（主动作在左，与其它窗口的操作区一致）。
        _auto.setBounds (buttons.removeFromLeft (96));
        buttons.removeFromLeft (8);
        _manual.setBounds (buttons.removeFromLeft (110));
    }

    //--- ListBoxModel ---------------------------------------------------------
    int getNumRows() override { return (int) _items.size(); }

    void paintListBoxItem (int row, juce::Graphics& g, int width, int height,
                           bool selected) override
    {
        if (row < 0 || row >= (int) _items.size())
            return;
        const auto& item = _items[(size_t) row];
        const auto& palette = august::ui::Theme::Current();

        if (selected)
            g.fillAll (palette.selection.withAlpha (0.35f));
        else
            g.fillAll ((row % 2) == 0 ? palette.panel_bg : palette.window_bg);

        auto area = juce::Rectangle<int> (0, 0, width, height).reduced (10, 6);
        const int left_w = juce::jlimit (120, juce::jmax (120, width - 10), width - 250);
        auto left = area.removeFromLeft (left_w);

        g.setColour (palette.text);
        g.setFont (august::ui::UiFontOptions (13.0f).withStyle ("Bold"));
        g.drawText (item.ref.name, left.removeFromTop (20), juce::Justification::centredLeft, true);

        // 原路径（找不到就说明"原本也没有路径" —— 老工程只有插件名）。
        const juce::String original = item.ref.identifier.isNotEmpty()
                                          ? item.ref.identifier
                                          : juce::String (u8"（工程里没有记录路径）");
        g.setColour (palette.dim_text);
        g.setFont (august::ui::UiFontOptions (11.0f));
        g.drawText (ShortenPath (original), left.removeFromTop (16),
                    juce::Justification::centredLeft, true);

        // 状态行：颜色区分"已解决 / 未解决"。
        g.setColour (StatusColour (item.state));
        g.setFont (august::ui::UiFontOptions (11.5f));
        g.drawText (StatusText (item), left.removeFromTop (16),
                    juce::Justification::centredLeft, true);

        // 右侧：轨道归属，让用户知道该去哪找这个插件。
        g.setColour (palette.dim_text.withAlpha (0.8f));
        g.setFont (august::ui::UiFontOptions (11.0f));
        juce::String where = juce::String (u8"轨道 ") + juce::String (item.ref.track_id);
        if (item.ref.node_based)
            where += juce::String (u8" · 节点 ") + juce::String ((int) item.ref.node_id);
        g.drawText (where, area, juce::Justification::topRight, true);
    }

    void listBoxItemClicked (int row, const juce::MouseEvent&) override { _selected = row; }
    void selectedRowsChanged (int last_row_selected) override { _selected = last_row_selected; }

    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override
    {
        _selected = row;
        ManualMatchSelected();
    }

    //--- 动作 -----------------------------------------------------------------
    void StartAutoSearch()
    {
        if (_busy)
            return;

        std::vector<august::MissingPluginRef> refs;
        for (const auto& item : _items)
            if (item.candidate.isEmpty())
                refs.push_back (item.ref);
        if (refs.empty())
        {
            SetStatus (juce::String (u8"每一条都已经有候选路径了 —— 点「应用并继续」。"), false);
            return;
        }

        _busy = true;
        RefreshButtons();
        SetStatus (juce::String (u8"正在搜索插件目录…"), false);

        juce::Component::SafePointer<Content> safe (this);
        std::thread ([safe, refs]() mutable
        {
            auto progress = [safe] (int done, int total, const juce::String& current) -> bool
            {
                // 后台线程只投递文本；UI 是否还在由 SafePointer 把关。
                juce::MessageManager::callAsync ([safe, done, total, current]
                {
                    if (auto* self = safe.getComponent())
                        if (self->_busy)
                            self->SetStatus (juce::String (u8"正在搜索：") + current
                                                 + juce::String (u8"（") + juce::String (done)
                                                 + "/" + juce::String (total) + juce::String (u8"）"),
                                             false);
                });
                return true;
            };

            auto found = august::FindRelocations (refs, progress);

            juce::MessageManager::callAsync ([safe, found]
            {
                if (auto* self = safe.getComponent())
                    self->OnAutoSearchFinished (found);
            });
        }).detach();
    }

    void ManualMatchSelected()
    {
        const int row = _selected;
        if (row < 0 || row >= (int) _items.size())
        {
            SetStatus (juce::String (u8"先在列表里选中一条，再点「手动匹配…」。"), true);
            return;
        }

        // 第 177 轮：筛选器与标题跟随构建开关与缺失插件自己的格式（关闭 VST2 时连
        // VST2 文案都不会编译进程序）。
        juce::String chooser_title = juce::String (u8"选择这个插件对应的 VST3 文件");
        juce::String chooser_wildcard = GetVst3FileWildcard();
#if AUGUST_VST2_ENABLED
        if (_items[(size_t) row].ref.format.containsIgnoreCase ("VST")
            && ! _items[(size_t) row].ref.format.containsIgnoreCase ("VST3"))
        {
            chooser_title = juce::String (u8"选择这个插件对应的 VST2 文件");
            chooser_wildcard = GetVst2FileWildcard();
        }
#endif
        auto chooser = std::make_unique<juce::FileChooser> (
            chooser_title,
            juce::File::getSpecialLocation (juce::File::userHomeDirectory),
            chooser_wildcard);
        auto* chooser_ptr = chooser.get();
        _pending_choosers.push_back (std::move (chooser));

        chooser_ptr->launchAsync (juce::FileBrowserComponent::openMode,
                                  [this, row] (const juce::FileChooser& fc)
                                  {
                                      const auto file = fc.getResult();
                                      if (file.existsAsFile() || file.isDirectory())
                                          VerifyManualCandidate (row, file);
                                      august::ClearChoosersLater (this, _pending_choosers);
                                  });
    }

    void ApplyAndClose (bool reload_plugins)
    {
        if (_busy || _finished)
            return;

        std::vector<august::RelocatedPlugin> found;
        for (const auto& item : _items)
        {
            if (item.candidate.isEmpty())
                continue;
            august::RelocatedPlugin r;
            r.ref = item.ref;
            r.new_identifier = item.candidate;
            r.matched_by_name = (item.state == RowState::kAutoFound);
            r.manually_picked = (item.state == RowState::kManualFound
                                 || item.state == RowState::kManualNewUid);
            r.new_uid = item.new_uid;
            r.clear_state = item.clear_state;
            found.push_back (std::move (r));
        }

        if (found.empty())
        {
            SetStatus (juce::String (u8"一条候选都没有 —— 没东西可应用。"), true);
            return;
        }

        const int applied = august::ApplyRelocations (_model, found);
        if (reload_plugins && applied > 0)
        {
            // 第 137 轮：重新加载插件同样是长耗时（每个插件都要实例化一次）。
            // 这里是"应用"的直接后果，用户必须看到进度，否则会以为点完没反应。
            august::ui::ScopedBusyOverlay busy (*this, juce::String (u8"正在重新加载插件"),
                                               juce::String (u8"准备中…"));
            busy.Hint (juce::String (u8"大型采样器可能需要十几秒，请勿关闭程序"));
            _engine.ReloadPluginsFromModel (
                [&busy] (int done, int total, const juce::String& label)
                {
                    busy.Step (juce::String (u8"恢复插件与连线…"),
                               0.05 + 0.9 * (double) done / (double) juce::jmax (1, total));
                    busy.Detail (label);
                });
        }

        _finished = true;
        _owner.Finish (applied > 0);
    }

    void FinishAndClose (bool applied)
    {
        if (_finished)
            return;
        _finished = true;
        _owner.Finish (applied);
    }

    //--- 探针接口 -------------------------------------------------------------
    int DebugRowCount() const { return (int) _items.size(); }

    juce::String DebugRowStatus (int row) const
    {
        if (row < 0 || row >= (int) _items.size())
            return "<bad row>";
        return StatusText (_items[(size_t) row]);
    }

    juce::String DebugRowCandidate (int row) const
    {
        if (row < 0 || row >= (int) _items.size())
            return "<bad row>";
        return _items[(size_t) row].candidate;
    }

    void DebugSetCandidate (int row, const juce::String& path, int new_uid)
    {
        if (row < 0 || row >= (int) _items.size())
            return;
        auto& item = _items[(size_t) row];
        item.candidate = path;
        item.new_uid = new_uid;
        item.clear_state = (new_uid != 0);
        item.state = (new_uid != 0) ? RowState::kManualNewUid : RowState::kManualFound;
        item.note = juce::String (u8"手动指定（探针）");
        _list.repaint();
        int remaining = 0;
        for (const auto& it : _items)
            if (it.candidate.isEmpty())
                ++remaining;
        SetStatus (remaining == 0
                       ? juce::String (u8"每一条都有候选了 —— 点「应用并继续」。")
                       : juce::String (u8"已指定；还有 ") + juce::String (remaining)
                             + juce::String (u8" 个没解决。"),
                   false);
        RefreshButtons();
    }

    int DebugApplyWithoutReload() { return ApplyAndReportOnly(); }

private:
    enum class RowState
    {
        kMissing = 0,       // 还没处理
        kAutoFound,         // 自动找到候选（加载时才做 UID 校验）
        kManualFound,       // 用户手动指定，UID 一致
        kManualNewUid       // 用户手动指定，UID 不同（已二次确认）
    };

    struct Item
    {
        august::MissingPluginRef ref;
        juce::String candidate;     // 候选文件路径（空 = 还没解决）
        int new_uid = 0;            // 非 0 = 应用时改用它
        bool clear_state = false;
        RowState state = RowState::kMissing;
        juce::String note;
    };

    // 与 ApplyAndClose 的区别：不重新加载插件（探针里路径是假的），只回报应用条数。
    int ApplyAndReportOnly()
    {
        std::vector<august::RelocatedPlugin> found;
        for (const auto& item : _items)
        {
            if (item.candidate.isEmpty())
                continue;
            august::RelocatedPlugin r;
            r.ref = item.ref;
            r.new_identifier = item.candidate;
            r.matched_by_name = (item.state == RowState::kAutoFound);
            r.manually_picked = (item.state == RowState::kManualFound
                                 || item.state == RowState::kManualNewUid);
            r.new_uid = item.new_uid;
            r.clear_state = item.clear_state;
            found.push_back (std::move (r));
        }
        return august::ApplyRelocations (_model, found);
    }

    void OnAutoSearchFinished (const std::vector<august::RelocatedPlugin>& found)
    {
        _busy = false;
        int matched = 0;
        for (auto& item : _items)
        {
            if (! item.candidate.isEmpty())
                continue;
            for (const auto& r : found)
            {
                if (! SameRef (r.ref, item.ref))
                    continue;
                item.candidate = r.new_identifier;
                item.state = RowState::kAutoFound;
                item.note = r.same_path
                                ? juce::String (u8"文件就在原处，加载时按名字重新对上（多半是插件升级过）")
                                : (r.matched_by_name
                                       ? juce::String (u8"自动找到（按插件名匹配，加载时做精确 UID 校验）")
                                       : juce::String (u8"自动找到（同名文件）"));
                ++matched;
                break;
            }
        }

        int remaining = 0;
        for (const auto& item : _items)
            if (item.candidate.isEmpty())
                ++remaining;

        if (remaining == 0)
            SetStatus (juce::String (u8"全部找到候选 —— 点「应用并继续」；不确定就点「全部放弃」。"),
                       false);
        else
            SetStatus (juce::String (u8"自动找到 ") + juce::String (matched)
                           + juce::String (u8" 个；还有 ") + juce::String (remaining)
                           + juce::String (u8" 个没找到 —— 选中它点「手动匹配…」，或「全部放弃」。"),
                       remaining > 0);

        _list.repaint();
        RefreshButtons();
    }

    static bool SameRef (const august::MissingPluginRef& a, const august::MissingPluginRef& b)
    {
        if (a.track_id != b.track_id || a.node_based != b.node_based)
            return false;
        if (a.node_based && a.node_id != b.node_id)
            return false;
        return a.name == b.name;
    }

    void VerifyManualCandidate (int row, const juce::File& file)
    {
        auto& item = _items[(size_t) row];

        // 扫描文件 = 真的要读插件 DLL（消息线程，可能几百毫秒）。
        august::ui::ScopedBusyOverlay busy (*this, juce::String (u8"正在检查插件文件"),
                                           juce::String (u8"读取插件信息…"));
        busy.Detail (file.getFileName());

        juce::PluginDescription desc;
        if (! _engine.ScanPluginFileForDescription (file, desc, item.ref.name))
        {
            SetStatus (juce::String (u8"这个文件里没有可用的插件：") + file.getFileName(), true);
            return;
        }

        const auto check = august::CheckManualPluginCandidate (desc, item.ref);
        if (! check.requires_confirmation)
        {
            AcceptManualCandidate (row, file, 0, false, check.message);
            return;
        }

        // UID 不一致：必须让用户明确确认，绝不静默换成另一个插件。
        juce::Component::SafePointer<Content> safe (this);
        const juce::String ref_name = item.ref.name;
        juce::AlertWindow::showOkCancelBox (
            juce::MessageBoxIconType::QuestionIcon,
            juce::String (u8"确认手动匹配"),
            juce::String (u8"工程里的插件：") + ref_name + juce::String (u8"\n")
                + juce::String (u8"你选的文件：") + desc.name + juce::String (u8"（")
                + file.getFileName() + juce::String (u8"）\n\n") + check.message,
            juce::String (u8"就用它"), juce::String (u8"取消"), this,
            juce::ModalCallbackFunction::create (
                [safe, row, file, desc, check] (int ok)
                {
                    if (auto* self = safe.getComponent())
                        if (ok == 1)
                            self->AcceptManualCandidate (row, file,
                                                         check.uid_matches ? 0 : desc.uniqueId,
                                                         ! check.uid_matches, check.message);
                }));
    }

    void AcceptManualCandidate (int row, const juce::File& file, int new_uid, bool clear_state,
                                const juce::String& note)
    {
        if (row < 0 || row >= (int) _items.size())
            return;
        auto& item = _items[(size_t) row];
        item.candidate = file.getFullPathName();
        item.new_uid = new_uid;
        item.clear_state = clear_state;
        item.state = (new_uid != 0) ? RowState::kManualNewUid : RowState::kManualFound;
        item.note = note;
        _list.repaint();

        int remaining = 0;
        for (const auto& it : _items)
            if (it.candidate.isEmpty())
                ++remaining;
        SetStatus (remaining == 0
                       ? juce::String (u8"每一条都有候选了 —— 点「应用并继续」。")
                       : juce::String (u8"已指定；还有 ") + juce::String (remaining)
                             + juce::String (u8" 个没解决。"),
                   false);
        RefreshButtons();
    }

    juce::String StatusText (const Item& item) const
    {
        switch (item.state)
        {
            case RowState::kAutoFound:
                return juce::String (u8"自动找到：") + ShortenPath (item.candidate, 60);
            case RowState::kManualFound:
                return juce::String (u8"手动指定：") + ShortenPath (item.candidate, 60);
            case RowState::kManualNewUid:
                return juce::String (u8"手动指定（UID 不同，已确认）：")
                       + ShortenPath (item.candidate, 48);
            case RowState::kMissing:
            default:
                return juce::String (u8"未处理 —— 自动没找到的话可手动匹配，或全部放弃");
        }
    }

    juce::Colour StatusColour (RowState state) const
    {
        const auto& palette = august::ui::Theme::Current();
        switch (state)
        {
            case RowState::kAutoFound:
            case RowState::kManualFound:
            case RowState::kManualNewUid:
                return palette.accent.withAlpha (0.95f);
            case RowState::kMissing:
            default:
                return palette.dim_text;
        }
    }

    void SetStatus (const juce::String& text, bool error)
    {
        _status.setText (text, juce::dontSendNotification);
        _status.setColour (juce::Label::textColourId,
                           error ? august::ui::Theme::Current().danger : august::ui::Theme::Current().dim_text);
    }

    void RefreshButtons()
    {
        _auto.setEnabled (! _busy);
        _manual.setEnabled (! _busy);
        _apply.setEnabled (! _busy);
        _abandon.setEnabled (! _busy);

        bool any = false;
        for (const auto& item : _items)
            if (! item.candidate.isEmpty())
                any = true;
        _apply.setEnabled (! _busy && any);
    }

    MissingPluginDialog& _owner;
    ProjectModel& _model;
    AudioEngine& _engine;

    std::vector<Item> _items;
    juce::Label _title;
    juce::Label _subtitle;
    juce::Label _status;
    juce::ListBox _list;
    juce::TextButton _auto;
    juce::TextButton _manual;
    juce::TextButton _apply;
    juce::TextButton _abandon;

    std::vector<std::unique_ptr<juce::FileChooser>> _pending_choosers;
    int _selected = 0;
    bool _busy = false;
    bool _finished = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Content)
};

//==============================================================================
MissingPluginDialog::MissingPluginDialog (ProjectModel& model, AudioEngine& engine,
                                          std::vector<august::MissingPluginRef> missing,
                                          FinishCallback on_finish)
    : juce::DocumentWindow (juce::String (u8"丢失的插件 · August"), august::ui::Theme::GetWindowBackground(),
                            juce::DocumentWindow::closeButton),
      _on_finish (std::move (on_finish))
{
    setUsingNativeTitleBar (false);
    setResizable (false, false);

    _content = std::make_unique<Content> (*this, model, engine, std::move (missing));
    // ★ 必须用**非拥有式**：所有权在 unique_ptr 手里，setContentOwned 会双方各删一次。
    setContentNonOwned (_content.get(), false);
    setSize (780, 440);
}

MissingPluginDialog::~MissingPluginDialog()
{
    // 内容组件由 unique_ptr 拥有：窗口析构前必须摘掉引用，
    // 否则 DocumentWindow 的 contentComponent 会指向已销毁的对象。
    if (_content != nullptr)
        clearContentComponent();
}

void MissingPluginDialog::closeButtonPressed()
{
    // 与其它窗口一致：延迟回调，避免在自身回调里删除自身（MainComponent 会 reset 指针）。
    auto cb = _on_finish;
    const bool applied = _applied_any;
    _on_finish = nullptr;
    juce::MessageManager::callAsync ([cb, applied]
    {
        if (cb)
            cb (applied);
    });
}

void MissingPluginDialog::Finish (bool applied)
{
    _applied_any = applied;
    closeButtonPressed();
}

int MissingPluginDialog::DebugRowCount() const
{
    return _content != nullptr ? _content->DebugRowCount() : 0;
}

juce::String MissingPluginDialog::DebugRowStatus (int row) const
{
    return _content != nullptr ? _content->DebugRowStatus (row) : juce::String();
}

juce::String MissingPluginDialog::DebugRowCandidate (int row) const
{
    return _content != nullptr ? _content->DebugRowCandidate (row) : juce::String();
}

void MissingPluginDialog::DebugSetCandidate (int row, const juce::String& path, int new_uid)
{
    if (_content != nullptr)
        _content->DebugSetCandidate (row, path, new_uid);
}

int MissingPluginDialog::DebugApplyWithoutReload()
{
    return _content != nullptr ? _content->DebugApplyWithoutReload() : 0;
}

} // namespace august::ui
