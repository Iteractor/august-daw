#include "DrumGridWindow.h"
#include "Theme.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace august {

namespace {

const juce::Identifier kPropNoteId { "id" };
const juce::Identifier kPropNotePitch { "pitch" };
const juce::Identifier kPropNoteStartBeat { "startBeat" };
const juce::Identifier kPropNoteVelocity { "velocity" };
const juce::Identifier kPropClipStartBeat { "startBeat" };
const juce::Identifier kPropClipLengthBeats { "lengthBeats" };

constexpr int kCellH = 88;          // 单音高鼓机只有一行，格子做大一点
constexpr int kMinCellW = 30;
constexpr int kMaxCellW = 110;
constexpr int kLabelW = 168;
constexpr int kStepsPerScreen = 16;

// 一格默认力度；滚轮 / 拖拽都从它或当前值出发。
constexpr double kDefaultVelocity = 0.8;
constexpr double kMinVelocity = 1.0 / 127.0;   // MIDI 力度 0 = NoteOff

struct CellNote
{
    int note_id = -1;
    double velocity = kDefaultVelocity;
};

// Viewport 默认会把滚轮用于滚动 —— 这里滚轮专门留给格子调音量，
// 只有 Shift+滚轮才横向平移（否则调音量时视图会跟着跑）。
class DrumGridViewport final : public juce::Viewport
{
public:
    void mouseWheelMove (const juce::MouseEvent& event,
                         const juce::MouseWheelDetails& wheel) override
    {
        if (event.mods.isShiftDown())
            juce::Viewport::mouseWheelMove (event, wheel);
    }
};

} // namespace

//==============================================================================
class DrumGridContent;

class DrumGridCells final : public juce::Component
{
public:
    explicit DrumGridCells (DrumGridContent& owner) : _owner (owner) {}

    void paint (juce::Graphics& g) override;
    void mouseDown (const juce::MouseEvent& event) override;
    void mouseDrag (const juce::MouseEvent& event) override;
    void mouseUp (const juce::MouseEvent& event) override;
    void mouseWheelMove (const juce::MouseEvent& event,
                         const juce::MouseWheelDetails& wheel) override;

private:
    DrumGridContent& _owner;
};

//==============================================================================
class DrumGridContent final : public juce::Component,
                              private juce::Timer
{
public:
    DrumGridContent (ProjectModel& model, int track_id, int clip_id,
                     double loop_beats, int parent_clip_id, DrumGridCallbacks callbacks)
        : _model (model), _track_id (track_id), _clip_id (clip_id),
          _loop_beats (loop_beats), _parent_clip_id (parent_clip_id),
          _cb (std::move (callbacks)), _grid (*this)
    {
        _to_piano.setButtonText (juce::String (u8"钢琴窗"));
        _to_piano.setTooltip (juce::String (u8"切回钢琴窗视图"));
        _to_piano.onClick = [this]
        {
            if (_cb.on_switch_to_piano_roll)
                _cb.on_switch_to_piano_roll (_track_id, _clip_id, _parent_clip_id);
        };
        addAndMakeVisible (_to_piano);

        _audition.setButtonText (juce::String (u8"试听"));
        _audition.setTooltip (juce::String (u8"循环试听当前片段（与钢琴窗播放按钮同一条路径）"));
        _audition.onClick = [this]
        {
            if (_cb.on_toggle_audition)
                _cb.on_toggle_audition (_track_id, _clip_id, _parent_clip_id);
        };
        addAndMakeVisible (_audition);

        _step_box.addItem (juce::String (u8"1/4 拍"), 1);
        _step_box.addItem (juce::String (u8"1/8 拍"), 2);
        _step_box.addItem (juce::String (u8"1/16 拍"), 3);
        _step_box.addItem (juce::String (u8"1/32 拍"), 4);
        _step_box.setSelectedId (3, juce::dontSendNotification);
        _step_box.setTooltip (juce::String (u8"每一格的时值"));
        _step_box.onChange = [this] { UpdateUnit(); };
        addAndMakeVisible (_step_box);

        _pitch_lbl.setText (juce::String (u8"固定音高"), juce::dontSendNotification);
        addAndMakeVisible (_pitch_lbl);
        _pitch = _model.GetTrackDrumPitch (_track_id);
        _pitch_editor.setInputRestrictions (3, "0123456789");
        _pitch_editor.setText (juce::String (_pitch), false);
        _pitch_editor.setTooltip (juce::String (u8"0..127，默认 36；旧工程里其它音高的音符不删除"));
        _pitch_editor.onTextChange = [this]
        {
            const int p = juce::jlimit (0, 127, _pitch_editor.getText().getIntValue());
            if (p == _pitch)
                return;
            _model.SetTrackDrumPitch (_track_id, p);
            _pitch = p;
            _grid.repaint();
            repaint();
        };
        addAndMakeVisible (_pitch_editor);

        _hint.setText (juce::String (u8""),
                       juce::dontSendNotification);
        _hint.setFont (juce::Font (august::ui::UiFontOptions (12.0f)));
        addAndMakeVisible (_hint);

        _viewport.setViewedComponent (&_grid, false);
        _viewport.setScrollBarsShown (true, true);
        _viewport.setScrollBarThickness (10);
        addAndMakeVisible (_viewport);

        const auto clip = _model.GetClip (_clip_id);
        _clip_start = clip.isValid() ? (double) clip.getProperty (kPropClipStartBeat, 0.0) : 0.0;
        _clip_length = clip.isValid() ? (double) clip.getProperty (kPropClipLengthBeats, 16.0) : 16.0;
        if (_loop_beats > 0.0)
            _clip_length = juce::jmin (_clip_length, _loop_beats);
        if (_clip_length < 0.25)
            _clip_length = 16.0;

        ApplyThemeColours();
        RebuildSize();
        startTimerHz (12);
    }

    void ApplyThemeColours()
    {
        const auto& t = ui::Theme::Current();
        _to_piano.setColour (juce::TextButton::textColourOffId, t.text);
        _to_piano.setColour (juce::TextButton::buttonColourId, t.control_bg);
        _audition.setColour (juce::TextButton::textColourOffId, t.text);
        _audition.setColour (juce::TextButton::buttonColourId, t.control_bg);
        _step_box.setColour (juce::ComboBox::textColourId, t.text);
        _step_box.setColour (juce::ComboBox::backgroundColourId, t.control_bg);
        _step_box.setColour (juce::ComboBox::outlineColourId, t.grid_line);
        _pitch_lbl.setColour (juce::Label::textColourId, t.dim_text);
        _pitch_editor.setColour (juce::TextEditor::textColourId, t.text);
        _pitch_editor.setColour (juce::TextEditor::backgroundColourId, t.control_bg);
        _pitch_editor.setColour (juce::TextEditor::outlineColourId, t.grid_line);
        _pitch_editor.applyColourToAllText (t.text, false);   // 已有文字按字符缓存颜色
        _hint.setColour (juce::Label::textColourId, t.dim_text);
        repaint();
    }

    // ---- 供格子组件读取 -----------------------------------------------------
    int NumSteps() const noexcept { return _steps; }
    int CellW() const noexcept { return _cell_w; }
    int CurrentStep() const noexcept { return _current_step; }
    int Pitch() const noexcept { return _pitch; }

    const CellNote& Cell (int col) const noexcept
    {
        static const CellNote empty {};
        if (col < 0 || col >= (int) _note_cache.size())
            return empty;
        return _note_cache[(size_t) col];
    }

    // 空格子按下 = 放下并开始拖动手势；已亮格子按下 = 直接熄灭。
    void CellMouseDown (int col, int local_y)
    {
        if (col < 0 || col >= _steps)
            return;
        const CellNote before = Cell (col);
        if (before.note_id >= 0)
        {
            _model.BeginUndoTransactionIfIdle (juce::String (u8"熄灭鼓机格"));
            _model.RemoveNote (_clip_id, before.note_id);
            RebuildCache();
            _grid.repaint();
            return;
        }

        _model.BeginUndoTransactionIfIdle (juce::String (u8"放置鼓机格"));
        const int id = _model.AddNote (_clip_id, _pitch, (double) col * _unit,
                                       _unit * 0.9, kDefaultVelocity);
        if (id < 0)
            return;
        _drag_note_id = id;
        _drag_col = col;
        _drag_pitch = _pitch;
        _drag_start_y = local_y;
        _drag_start_velocity = kDefaultVelocity;
        _dragging = true;
        if (_cb.on_preview_note_on)
            _cb.on_preview_note_on (_pitch, (float) kDefaultVelocity);
        RebuildCache();
        _grid.repaint();
    }

    // 相对按下点的 Y 位移：上拖增大、下拖减小；整段手势只开一个撤销事务。
    void CellMouseDrag (int local_y)
    {
        if (! _dragging || _drag_note_id < 0)
            return;
        const double delta = (double) (_drag_start_y - local_y) / 120.0;
        const double v = juce::jlimit (kMinVelocity, 1.0, _drag_start_velocity + delta);
        const CellNote now = Cell (_drag_col);
        if (now.note_id != _drag_note_id || std::abs (v - now.velocity) < 1.0e-6)
            return;
        _model.SetNoteVelocity (_clip_id, _drag_note_id, v);
        RebuildCache();
        _grid.repaint();
    }

    void CellMouseUp()
    {
        if (_dragging && _drag_pitch >= 0 && _cb.on_preview_note_off)
            _cb.on_preview_note_off (_drag_pitch);
        _dragging = false;
        _drag_note_id = -1;
        _drag_pitch = -1;
    }

    // 滚轮：★ 用户实测 deltaY > 0 = 向下滚，这里取反保证「向上滚 = 增大」。
    void AdjustCell (int col, double wheel_delta)
    {
        if (col < 0 || col >= _steps || std::abs (wheel_delta) < 1.0e-6)
            return;
        const CellNote before = Cell (col);
        if (before.note_id < 0)
            return;
        const double delta = wheel_delta > 0.0 ? -0.05 : 0.05;
        const double v = juce::jlimit (kMinVelocity, 1.0, before.velocity + delta);
        if (std::abs (v - before.velocity) < 1.0e-6)
            return;
        const auto now = juce::Time::getMillisecondCounter();
        if (_last_wheel_ms == 0 || now - _last_wheel_ms > 600)
            _model.BeginUndoTransactionIfIdle (juce::String (u8"鼓机音量"));
        _last_wheel_ms = now;
        _model.SetNoteVelocity (_clip_id, before.note_id, v);
        RebuildCache();
        _grid.repaint();
    }

    // ---- Component ---------------------------------------------------------
    void paint (juce::Graphics& g) override
    {
        const auto& t = ui::Theme::Current();
        g.fillAll (t.panel_bg);
        if (_labels_area.isEmpty())
            return;
        auto box = _labels_area.reduced (2);
        g.setColour (t.control_bg);
        august::ui::FillThemeShape (g, box.toFloat(), august::ui::kCornerPanel);
        g.setColour (t.grid_line);
        august::ui::StrokeThemeShape (g, box.toFloat(), august::ui::kCornerPanel, 1.0f);
        auto text = box.reduced (12, 10);
        g.setFont (juce::Font (august::ui::UiFontOptions (14.0f, juce::Font::bold)));
        g.setColour (t.text);
        g.drawText (juce::String (u8"单音色鼓机"), text.removeFromTop (22),
                    juce::Justification::centredLeft, false);
        g.setFont (juce::Font (august::ui::UiFontOptions (11.0f)));
        g.setColour (t.dim_text);
        g.drawText (juce::String (u8"声音：本轨道节点图"), text.removeFromTop (18),
                    juce::Justification::centredLeft, false);
        g.drawText (juce::String (u8"触发：MIDI #") + juce::String (_pitch),
                    text.removeFromTop (18), juce::Justification::centredLeft, false);
        g.drawText (juce::String (u8"格子：时刻 + 音量"), text.removeFromTop (18),
                    juce::Justification::centredLeft, false);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (10, 8);
        auto tools = area.removeFromTop (30);
        _to_piano.setBounds (tools.removeFromLeft (90).reduced (1, 2));
        tools.removeFromLeft (6);
        _audition.setBounds (tools.removeFromLeft (72).reduced (1, 2));
        tools.removeFromLeft (8);
        _step_box.setBounds (tools.removeFromLeft (100).reduced (1, 2));
        tools.removeFromLeft (10);
        _pitch_lbl.setBounds (tools.removeFromLeft (64));
        _pitch_editor.setBounds (tools.removeFromLeft (48).reduced (1, 2));
        tools.removeFromLeft (8);
        _hint.setBounds (tools);
        area.removeFromTop (6);
        _labels_area = area.removeFromLeft (kLabelW);
        area.removeFromLeft (4);
        _viewport.setBounds (area);

        _cell_w = juce::jlimit (kMinCellW, kMaxCellW,
                                (area.getWidth() - 16) / kStepsPerScreen);
        _grid.setSize (juce::jmax (240, _steps * _cell_w), kCellH);
    }

    void timerCallback() override
    {
        if (getPeer() != nullptr && ! isShowing())
            return;
        const int sig = ComputeSignature();
        if (sig != _last_signature)
        {
            _last_signature = sig;
            RebuildCache();
            _grid.repaint();
        }
        if (_cb.on_get_playhead_beats)
        {
            const double local = _cb.on_get_playhead_beats() - _clip_start;
            const int step = local >= 0.0 ? (int) std::floor (local / _unit) : -1;
            const int clamped = step < _steps ? step : -1;
            if (clamped != _current_step)
            {
                _current_step = clamped;
                _grid.repaint();
            }
        }
        if (_cb.on_is_playing)
        {
            const bool playing = _cb.on_is_playing();
            if (playing != _last_playing)
            {
                _last_playing = playing;
                _audition.setButtonText (playing ? juce::String (u8"停止")
                                                 : juce::String (u8"试听"));
            }
        }
    }

private:
    void UpdateUnit()
    {
        const int id = _step_box.getSelectedId();
        _unit = id == 1 ? 1.0 : id == 2 ? 0.5 : id == 4 ? 0.125 : 0.25;
        RebuildSize();
        repaint();
    }

    void RebuildSize()
    {
        _steps = juce::jlimit (1, 256, (int) std::ceil (_clip_length / _unit - 1.0e-6));
        RebuildCache();
        resized();
        _grid.repaint();
    }

    int ComputeSignature() const noexcept
    {
        auto notes = _model.GetNotesTree (_clip_id);
        if (! notes.isValid())
            return 0;
        int sig = 17;
        for (const auto& n : notes)
            sig = sig * 31 + (int) n.getProperty (kPropNoteId, 0)
                  + (int) ((double) n.getProperty (kPropNoteVelocity, 0.8) * 1000.0)
                  + (int) ((double) n.getProperty (kPropNoteStartBeat, 0.0) * 1000.0);
        return sig;
    }

    void RebuildCache()
    {
        _note_cache.assign ((size_t) juce::jmax (1, _steps), CellNote{});
        auto notes = _model.GetNotesTree (_clip_id);
        if (! notes.isValid())
            return;
        for (const auto& note : notes)
        {
            // 只显示当前固定音高那一行的格子；其它音高的音符原样保留（旧工程不丢）。
            if ((int) note.getProperty (kPropNotePitch, 0) != _pitch)
                continue;
            const double sb = (double) note.getProperty (kPropNoteStartBeat, 0.0);
            const int col = (int) std::floor (sb / _unit + 1.0e-6);
            if (col < 0 || col >= _steps)
                continue;
            auto& cell = _note_cache[(size_t) col];
            if (cell.note_id < 0)
            {
                cell.note_id = (int) note.getProperty (kPropNoteId, -1);
                cell.velocity = (double) note.getProperty (kPropNoteVelocity, kDefaultVelocity);
            }
        }
        _last_signature = ComputeSignature();
    }

    ProjectModel& _model;
    int _track_id, _clip_id;
    double _loop_beats, _clip_start = 0.0, _clip_length = 16.0;
    int _parent_clip_id;
    DrumGridCallbacks _cb;
    int _pitch = 36;
    double _unit = 0.25;
    int _steps = 16;
    int _cell_w = kMinCellW;
    int _current_step = -1;
    int _last_signature = 0;
    bool _last_playing = false;
    juce::uint32 _last_wheel_ms = 0;
    std::vector<CellNote> _note_cache;

    // 一次「放下 -> 拖动设音量 -> 松手」手势。
    bool _dragging = false;
    int _drag_note_id = -1;
    int _drag_col = -1;
    int _drag_pitch = -1;
    int _drag_start_y = 0;
    double _drag_start_velocity = kDefaultVelocity;

    juce::TextButton _to_piano, _audition;
    juce::ComboBox _step_box;
    juce::Label _pitch_lbl, _hint;
    juce::TextEditor _pitch_editor;
    DrumGridViewport _viewport;
    DrumGridCells _grid;
    juce::Rectangle<int> _labels_area;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DrumGridContent)
};

//==============================================================================
void DrumGridCells::paint (juce::Graphics& g)
{
    const auto& t = ui::Theme::Current();
    const int steps = _owner.NumSteps();
    const int cw = _owner.CellW();
    const int h = kCellH;
    g.fillAll (t.canvas_bg);

    const int cur = _owner.CurrentStep();
    if (cur >= 0 && cur < steps)
    {
        g.setColour (t.accent.withAlpha (0.13f));
        g.fillRect (cur * cw, 0, cw, h);
    }

    for (int c = 0; c <= steps; ++c)
    {
        g.setColour (c % 4 == 0 ? t.accent.withAlpha (0.45f) : t.grid_line);
        g.drawVerticalLine (c * cw, 0.0f, (float) h);
    }
    g.setColour (t.grid_line);
    g.drawHorizontalLine (0, 0.0f, (float) (steps * cw));
    g.drawHorizontalLine (h - 1, 0.0f, (float) (steps * cw));

    g.setFont (juce::Font (august::ui::UiFontOptions (11.0f)));
    for (int c = 0; c < steps; ++c)
    {
        auto box = juce::Rectangle<int> (c * cw + 2, 3, cw - 4, h - 6);
        const auto& cell = _owner.Cell (c);
        if (cell.note_id < 0)
        {
            // 空格子：淡色小圆点，暗示可点。
            g.setColour (t.dim_text.withAlpha (0.28f));
            g.fillEllipse ((float) (box.getCentreX() - 3), (float) (box.getCentreY() - 3), 6.0f, 6.0f);
            continue;
        }

        g.setColour (t.accent.withAlpha ((float) (0.22 + 0.68 * cell.velocity)));
        august::ui::FillThemeShape (g, box.toFloat(), august::ui::kCornerPanel);
        // 底部音量条：一眼看出这一格多响。
        auto bar = box.removeFromBottom (8).reduced (4, 2).toFloat();
        g.setColour (t.window_bg.withAlpha (0.35f));
        g.fillRoundedRectangle (bar, august::ui::kCornerTiny);
        g.setColour (t.accent);
        g.fillRoundedRectangle (bar.withWidth ((float) (bar.getWidth() * cell.velocity)), august::ui::kCornerTiny);
        // 深字压在 accent 上，明暗两套主题都读得清。
        g.setColour (t.text.getBrightness() > 0.5f ? t.window_bg : t.text);
        g.setFont (juce::Font (august::ui::UiFontOptions (13.0f, juce::Font::bold)));
        g.drawText (juce::String ((int) std::lround (cell.velocity * 100.0)) + "%",
                    box, juce::Justification::centred, false);
    }
}

void DrumGridCells::mouseDown (const juce::MouseEvent& event)
{
    if (! event.mods.isLeftButtonDown())
        return;
    const int col = event.x / _owner.CellW();
    _owner.CellMouseDown (col, event.y);
}

void DrumGridCells::mouseDrag (const juce::MouseEvent& event)
{
    _owner.CellMouseDrag (event.y);
}

void DrumGridCells::mouseUp (const juce::MouseEvent&)
{
    _owner.CellMouseUp();
}

void DrumGridCells::mouseWheelMove (const juce::MouseEvent& event,
                                    const juce::MouseWheelDetails& wheel)
{
    const int col = event.x / _owner.CellW();
    if (col >= 0 && col < _owner.NumSteps() && _owner.Cell (col).note_id >= 0)
    {
        _owner.AdjustCell (col, wheel.deltaY);
        return;
    }
    // 空格子：把事件交回父链（Shift+滚轮时 Viewport 才会平移）。
    juce::Component::mouseWheelMove (event, wheel);
}

//==============================================================================
DrumGridWindow::DrumGridWindow (ProjectModel& model, int track_id, int clip_id,
                                double pattern_loop_beats, int pattern_parent_clip_id,
                                DrumGridCallbacks callbacks)
    : juce::DocumentWindow (juce::String (u8"鼓机网格 · August"),
                            ui::Theme::GetWindowBackground(),
                            juce::DocumentWindow::allButtons),
      _callbacks (std::move (callbacks))
{
    setUsingNativeTitleBar (false);
    setResizable (true, false);
    setSize (1120, 320);

    _content = new DrumGridContent (model, track_id, clip_id,
                                    pattern_loop_beats, pattern_parent_clip_id, _callbacks);
    setContentOwned (_content, true);

    ui::Theme::AddChangeListener ([safe = juce::Component::SafePointer<DrumGridWindow> (this)]
    {
        if (auto* win = safe.getComponent())
            win->ApplyThemeColours();
    });
}

void DrumGridWindow::closeButtonPressed()
{
    juce::MessageManager::callAsync ([cb = _callbacks.on_closed]
    {
        if (cb)
            cb();
    });
}

void DrumGridWindow::ApplyThemeColours()
{
    setBackgroundColour (ui::Theme::Current().window_bg);
    if (_content != nullptr)
        _content->ApplyThemeColours();
    repaint();
}

} // namespace august
