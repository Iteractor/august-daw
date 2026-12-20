#include "Sf2PresetBrowserWindow.h"

#include "Audio/AudioEngine.h"
#include "Mix/MixEngine.h"
#include "UI/Theme.h"

#include <algorithm>

namespace august {

juce::String Sf2PresetBrowserWindow::Entry::Display() const
{
    if (builtin)
        return name;   // 内置名本身已带「内置音色 · 」前缀，别再叠一层
    return juce::String (bank) + " / " + juce::String (program).paddedLeft ('0', 3)
           + "   " + name;
}

//==============================================================================
class Sf2PresetBrowserWindow::Content final : public juce::Component,
                                               public juce::ListBoxModel,
                                               private juce::TextEditor::Listener
{
public:
    Content (Sf2PresetBrowserWindow& owner, const juce::String& initial_library)
        : _owner (owner)
    {
        const auto node = _owner._graph.GetNode (_owner._node_id);
        if (node != nullptr)
        {
            _original_plugin = node->plugin;
            _original_path.clear();
            _original_bank = 0;
            _original_program = 0;
            ParseSf2NodeIdentifier (_original_plugin.identifier, _original_path,
                                    _original_bank, _original_program);
        }

        addAndMakeVisible (_library_label);
        addAndMakeVisible (_browse);
        addAndMakeVisible (_search);
        addAndMakeVisible (_list);
        addAndMakeVisible (_status);
        addAndMakeVisible (_preview);
        addAndMakeVisible (_ok);
        addAndMakeVisible (_cancel);

        _search.addListener (this);
        _browse.onClick = [this] { ChooseLibrary(); };
        _preview.onClick = [this] { PreviewSelected(); };
        _ok.onClick = [this] { _owner.RequestClose (true); };
        _cancel.onClick = [this] { _owner.RequestClose (false); };
        _list.setModel (this);
        _list.setRowHeight (26);
        _list.setMultipleSelectionEnabled (false);

        SetLibrary (initial_library.isNotEmpty() ? initial_library : _original_path);
    }

    ~Content() override { _search.removeListener (this); }

    void resized() override
    {
        const auto& th = ui::Theme::Current();
        ignoreUnused (th);
        _library_label.setBounds (10, 8, getWidth() - 130, 24);
        _browse.setBounds (getWidth() - 112, 8, 102, 24);
        _search.setBounds (10, 38, getWidth() - 20, 26);
        _list.setBounds (10, 72, getWidth() - 20, juce::jmax (80, getHeight() - 158));
        _status.setBounds (10, getHeight() - 78, getWidth() - 20, 22);
        _preview.setBounds (10, getHeight() - 50, 110, 28);
        _cancel.setBounds (getWidth() - 120, getHeight() - 50, 110, 28);
        _ok.setBounds (getWidth() - 238, getHeight() - 50, 110, 28);
    }

    void paint (juce::Graphics& g) override
    {
        const auto& th = ui::Theme::Current();
        g.fillAll (th.panel_bg);
    }

    //---- ListBoxModel --------------------------------------------------------
    int getNumRows() override { return (int) _filtered.size(); }

    void paintListBoxItem (int row, juce::Graphics& g, int width, int height,
                           bool selected) override
    {
        const auto& th = ui::Theme::Current();
        if (row < 0 || row >= (int) _filtered.size())
            return;
        if (selected)
            g.fillAll (th.accent.withAlpha (0.30f));
        else if (row % 2 == 0)
            g.fillAll (th.panel_bg.brighter (0.02f));
        g.setColour (selected ? th.text : th.dim_text);
        g.setFont (august::ui::UiFontOptions (13.0f));
        g.drawText (_filtered[(size_t) row].Display(), 8, 0, width - 16, height,
                    juce::Justification::centredLeft, true);
    }

    void selectedRowsChanged (int last_row) override
    {
        if (last_row >= 0 && last_row < (int) _filtered.size())
            Apply (_filtered[(size_t) last_row], true);
    }

    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override
    {
        if (row >= 0 && row < (int) _filtered.size())
        {
            Apply (_filtered[(size_t) row], false);
            _owner.RequestClose (true);
        }
    }

    //---- TextEditor::Listener ------------------------------------------------
    void textEditorTextChanged (juce::TextEditor&) override { RebuildFilter(); }

    //---- 对外（探针）---------------------------------------------------------
    int GetEntryCount() const noexcept { return (int) _filtered.size(); }
    juce::String GetStatus() const { return _status.getText(); }
    void SetSearch (const juce::String& text)
    {
        // 显式重建一次：离屏探针/程序化 setText 不保证走 TextEditor 的变更通知路径。
        _search.setText (text, false);
        RebuildFilter();
    }
    void SelectRow (int row)
    {
        _list.selectRow (row);
        if (row >= 0 && row < (int) _filtered.size())
            Apply (_filtered[(size_t) row], true);
    }

    void PreviewSelected()
    {
        const int row = _list.getSelectedRow();
        if (row >= 0 && row < (int) _filtered.size())
            Apply (_filtered[(size_t) row], true);
        else
            _status.setText (juce::String (u8"先在列表里选一个预置"),
                             juce::dontSendNotification);
    }

    void RestoreOriginal()
    {
        if (_owner._graph.GetNode (_owner._node_id) == nullptr)
            return;
        // 第 174 轮：走统一的 SetNodePlugin（同时恢复标题），再通知节点图刷新。
        _owner._graph.SetNodePlugin (_owner._node_id, _original_plugin);
        if (_original_path.isNotEmpty())
        {
            _owner._engine.GetMixEngine().LoadSf2Preset (
                _owner._node_id, _original_path, _original_bank, _original_program);
        }
        _owner.NotifyChanged();
    }

    void StopPreview() { _owner._engine.StopTestNote (_owner._track_id); }

private:
    void SetLibrary (const juce::String& path)
    {
        _library = path;
        _entries.clear();
        _bank.reset();

        if (path.startsWith ("builtin:"))
        {
            for (int i = 0; i < BuiltinSf2PresetCount(); ++i)
                _entries.push_back ({ true, i, 0, i, BuiltinSf2PresetName (i) });
            _library_label.setText (juce::String (u8"内置音色（不需要文件）"),
                                    juce::dontSendNotification);
        }
        else if (path.isNotEmpty())
        {
            auto parsed = std::make_shared<august::Sf2Bank>();
            juce::String error;
            const juce::File file (path);
            if (! file.existsAsFile() || ! parsed->Load (file, error))
            {
                _status.setText (juce::String (u8"音色库读取失败：") + error,
                                 juce::dontSendNotification);
            }
            else
            {
                _bank = parsed;
                for (const auto& p : parsed->GetPresets())
                    _entries.push_back ({ false, 0, p.bank, p.program, p.name });
                std::stable_sort (_entries.begin(), _entries.end(),
                                  [] (const Entry& a, const Entry& b)
                                  {
                                      if (a.bank != b.bank) return a.bank < b.bank;
                                      return a.program < b.program;
                                  });
                _library_label.setText (juce::String (u8"音色库：") + file.getFileName()
                                        + juce::String (u8"  ·  ")
                                        + juce::String ((int) _entries.size())
                                        + juce::String (u8" 个预置"),
                                        juce::dontSendNotification);
            }
        }
        else
        {
            _library_label.setText (juce::String (u8"尚未选择音色库 —— 点右上「更换音色库…」"),
                                    juce::dontSendNotification);
        }
        RebuildFilter();
    }

    void RebuildFilter()
    {
        _filtered.clear();
        const juce::String needle = _search.getText().trim().toLowerCase();
        for (const auto& e : _entries)
            if (needle.isEmpty() || e.name.toLowerCase().contains (needle)
                || e.Display().toLowerCase().contains (needle))
                _filtered.push_back (e);
        _list.updateContent();
        _list.repaint();
    }

    void Apply (const Entry& e, bool preview)
    {
        const juce::String path = e.builtin ? BuiltinSf2PathForIndex (e.builtin_index) : _library;
        august::MixNodePluginInfo info;
        info.name = e.name;
        info.format = "sf2";
        info.identifier = MakeSf2NodeIdentifier (path, e.bank, e.program);
        info.valid = true;

        if (_owner._graph.GetNode (_owner._node_id) == nullptr)
            return;
        // 第 174 轮（测评报告 6.4：节点标题停留在「内置音色 · 正弦」、缩略图不刷新）：
        // 旧实现直接改 `node->plugin`，绕过了 SetNodePlugin 的标题同步，也没有
        // 通知节点图重画 -> 标题永远是旧音色，波形缩略图也不刷新。
        _owner._graph.SetNodePlugin (_owner._node_id, info);
        const auto error = _owner._engine.GetMixEngine().LoadSf2Preset (
            _owner._node_id, path, e.bank, e.program);
        if (error.isNotEmpty())
        {
            _owner._graph.SetNodePluginValid (_owner._node_id, false);
            _owner.NotifyChanged();
            _status.setText (error, juce::dontSendNotification);
            return;
        }
        _owner.NotifyChanged();
        _status.setText (juce::String (preview ? u8"已试听："
                                               : u8"已载入：")
                         + e.Display(), juce::dontSendNotification);
        if (preview)
        {
            _owner._engine.StopTestNote (_owner._track_id);
            _owner._engine.TriggerTestNote (_owner._track_id, 60, 0.85f);
            _owner.StartPreviewTimer();
        }
    }

    void ChooseLibrary()
    {
        auto chooser = std::make_unique<juce::FileChooser> (
            juce::String (u8"选择 SoundFont 2 音色库"),
            juce::File::getSpecialLocation (juce::File::userHomeDirectory), "*.sf2");
        auto* ptr = chooser.get();
        _chooser = std::move (chooser);
        ptr->launchAsync (juce::FileBrowserComponent::openMode
                              | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc)
                          {
                              const auto file = fc.getResult();
                              _chooser.reset();
                              if (file.existsAsFile())
                                  SetLibrary (file.getFullPathName());
                          });
    }

    Sf2PresetBrowserWindow& _owner;
    juce::Label _library_label;
    juce::TextButton _browse { u8"更换音色库…" };
    juce::TextEditor _search;
    juce::ListBox _list;
    juce::Label _status;
    juce::TextButton _preview { u8"试听 C4" };
    juce::TextButton _ok { u8"载入" };
    juce::TextButton _cancel { u8"取消" };
    std::unique_ptr<juce::FileChooser> _chooser;
    std::shared_ptr<august::Sf2Bank> _bank;
    std::vector<Entry> _entries, _filtered;
    juce::String _library;
    MixNodePluginInfo _original_plugin;
    juce::String _original_path;
    int _original_bank = 0, _original_program = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Content)
};

//==============================================================================
Sf2PresetBrowserWindow::Sf2PresetBrowserWindow (NodeGraphModel& graph, AudioEngine& engine,
                                                int track_id, MixNodeID node_id,
                                                const juce::String& initial_library,
                                                std::function<void()> on_closed,
                                                std::function<void()> on_changed)
    : juce::DocumentWindow (juce::String (u8"SF2 音色浏览器 · August"),
                            ui::Theme::Current().window_bg, juce::DocumentWindow::allButtons),
      _graph (graph), _engine (engine), _track_id (track_id), _node_id (node_id),
      _on_closed (std::move (on_closed)), _on_changed (std::move (on_changed)),
      _content (new Content (*this, initial_library))
{
    setUsingNativeTitleBar (false);
    setContentOwned (_content, true);
    setResizable (true, false);
    setSize (620, 480);
    setVisible (true);
}

void Sf2PresetBrowserWindow::NotifyChanged()
{
    if (_on_changed)
        _on_changed();
}

Sf2PresetBrowserWindow::~Sf2PresetBrowserWindow()
{
    _engine.StopTestNote (_track_id);
}

void Sf2PresetBrowserWindow::closeButtonPressed() { RequestClose (false); }

void Sf2PresetBrowserWindow::SetCloseHandler (std::function<void()> cb)
{
    _on_closed = std::move (cb);
    _self_deleting = false;
}

void Sf2PresetBrowserWindow::RequestClose (bool commit)
{
    if (_closing)
        return;
    _closing = true;
    if (! commit)
        _content->RestoreOriginal();
    _engine.StopTestNote (_track_id);
    stopTimer();
    if (_on_closed != nullptr)
        _on_closed();
    // 与工程里其它窗口一致：关闭走异步，不在自身回调栈里 delete this。
    // 托管（标签页）模式下窗口由主窗口持有，绝不自删。
    if (_self_deleting)
        juce::MessageManager::callAsync ([this] () { delete this; });
}

void Sf2PresetBrowserWindow::StartPreviewTimer()
{
    stopTimer();
    startTimer (550);
}

void Sf2PresetBrowserWindow::timerCallback()
{
    stopTimer();
    _engine.StopTestNote (_track_id);
}

juce::Component* Sf2PresetBrowserWindow::DebugGetContent() noexcept { return _content; }
int Sf2PresetBrowserWindow::DebugGetEntryCount() const noexcept
{
    return _content != nullptr ? _content->GetEntryCount() : 0;
}
juce::String Sf2PresetBrowserWindow::DebugGetStatus() const
{
    return _content != nullptr ? _content->GetStatus() : juce::String();
}
void Sf2PresetBrowserWindow::DebugSelectRow (int row)
{
    if (_content != nullptr) _content->SelectRow (row);
}
void Sf2PresetBrowserWindow::DebugSetSearch (const juce::String& text)
{
    if (_content != nullptr) _content->SetSearch (text);
}

} // namespace august
