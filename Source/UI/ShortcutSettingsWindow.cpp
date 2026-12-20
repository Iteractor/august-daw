#include "ShortcutSettingsWindow.h"
#include "Theme.h"
#include "AppSettings.h"
#include "UiAnim.h"
#include "ShortcutActions.h"

#include <algorithm>

namespace august
{

namespace
{
// 第 174 轮（重构）：动作表与默认键统一放在 ShortcutActions.h，界面和主窗口共用。
const std::vector<ShortcutActionInfo>& Actions() { return GetShortcutActions(); }

juce::String CurrentKey (const ShortcutActionInfo& info)
{
    const auto custom = GetShortcutOverride (info.key);
    return custom.isNotEmpty() ? custom : juce::String (info.default_key);
}

juce::String LabelOf (const juce::String& key)
{
    for (const auto& info : Actions())
        if (key == info.key)
            return juce::String (info.label);
    return key;
}
} // namespace

class ShortcutSettingsWindow::Content final : public juce::Component,
                                                private juce::ListBoxModel
{
public:
    explicit Content (std::function<void()> on_closed) : _on_closed (std::move (on_closed))
    {
        _title.setFont (august::ui::UiFontOptions (13.0f, juce::Font::bold));
        _title.setColour (juce::Label::textColourId, ui::Theme::Current().text);
        _title.setText (juce::String (u8"快捷键设置"), juce::dontSendNotification);
        addAndMakeVisible (_title);

        _hint.setFont (august::ui::UiFontOptions (11.0f));
        _hint.setColour (juce::Label::textColourId, ui::Theme::Current().dim_text);
        _hint.setText (juce::String (u8"\u70b9\u4e00\u884c\u7684\u300c\u6539\u2026\u300d\uff0c\u7136\u540e\u76f4\u63a5\u6309\u7ec4\u5408\u952e\uff1b"
                                     u8"Ctrl+Z / Ctrl+S \u7b49\u6838\u5fc3\u952e\u4e0d\u53ef\u6539\uff0c\u907f\u514d\u7834\u574f\u7f16\u8f91\u4e60\u60ef\u3002"),
                       juce::dontSendNotification);
        addAndMakeVisible (_hint);

        _list.setModel (this);
        _list.setRowHeight (34);
        _list.setColour (juce::ListBox::backgroundColourId, ui::Theme::Current().canvas_bg);
        addAndMakeVisible (_list);

        _close.setButtonText (juce::String (u8"\u5173\u95ed"));
        _close.onClick = [this] { if (_on_closed) _on_closed(); };
        addAndMakeVisible (_close);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (10, 8);
        auto header = area.removeFromTop (24);
        _title.setBounds (header.removeFromLeft (200));
        _close.setBounds (header.removeFromRight (66).reduced (2, 1));
        area.removeFromTop (4);
        _hint.setBounds (area.removeFromTop (20));
        area.removeFromTop (4);
        _list.setBounds (area);
    }

    void paint (juce::Graphics& g) override
    {
        ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                   ui::Theme::Current().panel_bg);
    }

    int getNumRows() override { return (int) Actions().size(); }

    void paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool selected) override
    {
        if (row < 0 || row >= getNumRows())
            return;
        const auto& info = Actions()[(size_t) row];
        const auto& th = ui::Theme::Current();
        const auto primary = selected ? ui::Theme::ReadableTextOn (th.selection) : th.text;
        const auto secondary = selected ? primary.withMultipliedAlpha (0.82f) : th.dim_text;
        if (selected)
        {
            g.setColour (th.selection);
            g.fillRect (0, 0, width, height);
        }
        g.setColour (secondary);
        g.setFont (august::ui::UiFontOptions (11.0f));
        g.drawText (juce::String (info.key), juce::Rectangle<int> (8, 0, 110, height / 2),
                    juce::Justification::centredLeft);
        g.setColour (primary);
        g.setFont (august::ui::UiFontOptions (13.0f));
        g.drawText (juce::String (info.label), juce::Rectangle<int> (8, height / 2, width - 170, height / 2),
                    juce::Justification::centredLeft);
        g.setColour (selected ? primary : th.accent);
        g.drawText (CurrentKey (info), juce::Rectangle<int> (width - 160, 0, 100, height),
                    juce::Justification::centredRight);
        g.setColour (secondary);
        g.setFont (august::ui::UiFontOptions (11.0f));
        g.drawText (juce::String (u8"\u70b9\u53f3\u4fa7\u6539 / \u53cc\u51fb\u6062\u590d\u9ed8\u8ba4"),
                    juce::Rectangle<int> (width - 58, 0, 54, height),
                    juce::Justification::centredRight);
    }

    void listBoxItemClicked (int row, const juce::MouseEvent& event) override
    {
        if (row < 0 || row >= getNumRows() || ! event.mods.isLeftButtonDown())
            return;
        if (event.getNumberOfClicks() >= 2)
        {
            ClearShortcutOverride (Actions()[(size_t) row].key);
            _list.updateContent();
            return;
        }
        if (event.position.x > _list.getWidth() - 170)
            Capture (row);
    }

    juce::String DebugRowText (int row) const
    {
        if (row < 0 || row >= (int) Actions().size())
            return {};
        return LabelOf (Actions()[(size_t) row].key) + "  " + CurrentKey (Actions()[(size_t) row]);
    }

private:
    void Capture (int row)
    {
        auto* capture = new CaptureComponent (
            Actions()[(size_t) row].key, Actions()[(size_t) row].label,
            [this] { if (_content_ref != nullptr) _content_ref->_list.updateContent(); });
        capture->setSize (360, 150);
        capture->enterModalState (true, nullptr, true);
    }

    // \u6309\u952e\u6355\u83b7\uff1a\u4e00\u4e2a\u81ea\u5efa\u6a21\u6001\u5c0f\u7a97\uff0ckeyPressed \u91cc\u76f4\u63a5\u628a KeyPress \u5199\u8fdb\u8bbe\u7f6e\u3002
    class CaptureComponent final : public juce::Component
    {
    public:
        CaptureComponent (const juce::String& action, const juce::String& label,
                          std::function<void()> on_done)
            : _action (action), _on_done (std::move (on_done))
        {
            setWantsKeyboardFocus (true);
            _label.setText (juce::String (u8"\u7ed9\u300c") + label
                            + juce::String (u8"\u300d\u6309\u65b0\u5feb\u6377\u952e\uff08Esc \u53d6\u6d88\uff09"),
                            juce::dontSendNotification);
            _label.setJustificationType (juce::Justification::centred);
            addAndMakeVisible (_label);
        }
        void resized() override { _label.setBounds (getLocalBounds().reduced (16, 50)); }
        void paint (juce::Graphics& g) override
        {
            ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                       ui::Theme::Current().panel_bg);
        }
        bool keyPressed (const juce::KeyPress& key) override
        {
            if (key.getKeyCode() != juce::KeyPress::escapeKey)
                SetShortcutOverride (_action, key.getTextDescription());
            exitModalState (0);
            if (_on_done) _on_done();
            return true;
        }
    private:
        juce::String _action;
        std::function<void()> _on_done;
        juce::Label _label;
    };

    std::function<void()> _on_closed;
    juce::Label _title;
    juce::Label _hint;
    juce::ListBox _list;
    juce::TextButton _close;
    int _capture_row = -1;
    Content* _content_ref = this;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Content)
};

ShortcutSettingsWindow::ShortcutSettingsWindow (std::function<void()> on_closed)
    : juce::DocumentWindow (juce::String (u8"\u5feb\u6377\u952e \u00b7 August"),
                            ui::Theme::GetWindowBackground(),
                            juce::DocumentWindow::closeButton, true),
      _on_closed (std::move (on_closed))
{
    _content = new Content ([this] { if (_on_closed) _on_closed(); });
    setUsingNativeTitleBar (false);
    setContentOwned (_content, true);
    setResizable (true, false);
    setResizeLimits (420, 320, 900, 760);
    centreWithSize (580, 560);
    setVisible (true);
}

ShortcutSettingsWindow::~ShortcutSettingsWindow() { clearContentComponent(); }

void ShortcutSettingsWindow::closeButtonPressed()
{
    juce::Component::SafePointer<ShortcutSettingsWindow> safe (this);
    juce::Timer::callAfterDelay (0, [safe] { if (safe) safe->setVisible (false); });
    if (_on_closed) _on_closed();
}

juce::Component* ShortcutSettingsWindow::DebugGetContent() noexcept { return _content; }
int ShortcutSettingsWindow::DebugGetRowCount() const noexcept
{
    return _content ? (int) Actions().size() : 0;
}
juce::String ShortcutSettingsWindow::DebugGetRowText (int row) const
{
    return _content ? _content->DebugRowText (row) : juce::String();
}

} // namespace august
