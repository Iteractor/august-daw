#include "UI/InstrumentWindow.h"
#include "UI/Theme.h"

#include "Mix/Osc3Wave.h"

namespace august
{

namespace
{
constexpr int kDisplayHeight = 190;
constexpr int kParamCellW = 104;
constexpr int kParamCellH = 92;
constexpr int kParamCols = 4;
} // namespace

//==============================================================================
InstrumentPanel::InstrumentPanel (NodeGraphModel& graph, MixNodeID node_id,
                                  std::function<void (int, double)> on_param_changed,
                                  std::function<int (float*, int)> peaks_provider,
                                  std::function<void()> on_pick_sample,
                                  std::function<void()> on_pick_preset,
                                  std::function<void (const std::vector<float>&)> on_wave_changed,
                                  std::function<void()> on_import_wave)
    : _graph (graph), _node_id (node_id),
      _on_param_changed (std::move (on_param_changed)),
      _peaks (std::move (peaks_provider)),
      _on_pick_sample (std::move (on_pick_sample)),
      _on_pick_preset (std::move (on_pick_preset)),
      _on_wave_changed (std::move (on_wave_changed)),
      _on_import_wave (std::move (on_import_wave))
{
    setOpaque (true);
    // Bit Invader 的显示区是"画布"—— 鼠标移上去给十字光标，
    // 否则用户不知道那块波形是可以画的。
    if (NodeType() == MixNodeType::kBitInvader && _on_wave_changed != nullptr)
        setMouseCursor (juce::MouseCursor::CrosshairCursor);

    const auto defs = GetNodeParamDefs (NodeType());
    for (int i = 0; i < (int) defs.size(); ++i)
    {
        ParamUi ui;
        ui.index = i;
        ui.def = defs[(size_t) i];

        ui.knob = std::make_unique<AugustKnob>();
        auto* knob = ui.knob.get();
        knob->setRange (ui.def.min_value, ui.def.max_value, ui.def.step);
        knob->setValue (_graph.GetNodeParamValue (_node_id, i), juce::dontSendNotification);
        knob->setDoubleClickReturnValue (true, ui.def.default_value);
        knob->setNumDecimalPlacesToDisplay (ui.def.step >= 1.0 ? 0
                                             : ui.def.step >= 0.01 ? 2 : 3);
        knob->setTextBoxStyle (juce::Slider::TextBoxBelow, false, 76, 18);
        knob->EnableValuePopup (true);
        knob->setTooltip (ui.def.name
                          + (ui.def.unit.isNotEmpty()
                                 ? juce::String (" [") + ui.def.unit + juce::String ("]")
                                 : juce::String()));
        august::ui::Theme::BindColour (*knob, juce::Slider::rotarySliderFillColourId,
                                       august::ui::ThemeSlot::accent);
        august::ui::Theme::BindColour (*knob, juce::Slider::rotarySliderOutlineColourId,
                                       august::ui::ThemeSlot::grid_line);
        august::ui::Theme::BindColour (*knob, juce::Slider::textBoxTextColourId,
                                       august::ui::ThemeSlot::text);
        august::ui::Theme::BindColour (*knob, juce::Slider::textBoxBackgroundColourId,
                                       august::ui::ThemeSlot::control_bg);
        august::ui::Theme::BindColour (*knob, juce::Slider::textBoxOutlineColourId,
                                       august::ui::ThemeSlot::grid_line);
        const int index = i;
        knob->onValueChange = [this, knob, index]
        {
            if (_on_param_changed != nullptr)
                _on_param_changed (index, knob->getValue());
            repaint();
        };
        addAndMakeVisible (*knob);

        ui.name = std::make_unique<juce::Label>();
        ui.name->setText (ui.def.name, juce::dontSendNotification);
        ui.name->setJustificationType (juce::Justification::centred);
        ui.name->setFont (august::ui::UiFontOptions (10.5f));
        ui.name->setInterceptsMouseClicks (false, false);
        august::ui::Theme::BindColour (*ui.name, juce::Label::textColourId,
                                       august::ui::ThemeSlot::dim_text);
        addAndMakeVisible (*ui.name);

        _params.push_back (std::move (ui));
    }

    // 采样器「选择采样…」、SF2「选择音色…」都在内置插件界面里；
    // 不再要求用户去节点右键菜单找另一个入口。
    if (NodeType() == MixNodeType::kSampler && _on_pick_sample != nullptr)
    {
        _pick_button.setButtonText (juce::String (u8"选择采样…"));
        _pick_button.onClick = [this]
        {
            if (_on_pick_sample != nullptr)
                _on_pick_sample();
        };
        addAndMakeVisible (_pick_button);
    }
    else if (NodeType() == MixNodeType::kSf2 && _on_pick_preset != nullptr)
    {
        _pick_button.setButtonText (juce::String (u8"选择音色…"));
        _pick_button.onClick = [this]
        {
            if (_on_pick_preset != nullptr)
                _on_pick_preset();
        };
        _pick_button.setTooltip (juce::String (u8"选择音色库（.sf2）与预置；可试听后再载入"));
        addAndMakeVisible (_pick_button);
    }

    // BitInvader 的「导入波表…」—— 选一个单周期 WAV/AIFF 直接当波表用。
    if (NodeType() == MixNodeType::kBitInvader && _on_import_wave != nullptr)
    {
        _import_button.onClick = [this]
        {
            if (_on_import_wave != nullptr)
                _on_import_wave();
        };
        _import_button.setTooltip (juce::String (u8"把一个周期的采样（WAV/AIFF）当作波表；"
                                                 u8"导入后仍可用鼠标继续改"));
        addAndMakeVisible (_import_button);
    }

    _hint.setText (juce::String (u8"拖动旋钮调整（Shift 精调 / Ctrl 超精调）；"
                                 u8"上方曲线是真实的包络与波形"),
                   juce::dontSendNotification);
    _hint.setFont (august::ui::UiFontOptions (11.0f));
    august::ui::Theme::BindColour (_hint, juce::Label::textColourId,
                                   august::ui::ThemeSlot::dim_text);
    addAndMakeVisible (_hint);

    // 15Hz：波形载入后 / 自动化改参数后，界面自己跟上（不靠外部 push）。
    startTimerHz (15);
}

void InstrumentPanel::timerCallback()
{
    SyncFromGraph();
    repaint();
}

void InstrumentPanel::SyncFromGraph()
{
    for (auto& ui : _params)
    {
        if (ui.knob == nullptr || ui.knob->isMouseButtonDown())
            continue;   // 用户正在动它 —— 不要抢
        const double value = _graph.GetNodeParamValue (_node_id, ui.index);
        if (std::fabs (ui.knob->getValue() - value) > 1.0e-9)
            ui.knob->setValue (value, juce::dontSendNotification);
    }
}

MixNodeType InstrumentPanel::NodeType() const
{
    const auto* node = _graph.GetNode (_node_id);
    return node != nullptr ? node->type : MixNodeType::kSampler;
}

juce::String InstrumentPanel::DebugSummary() const
{
    const auto* node = _graph.GetNode (_node_id);
    if (node == nullptr)
        return "missing";
    int bins = 0;
    if (_peaks != nullptr)
    {
        float tmp[64] { };
        bins = _peaks (tmp, 64);
    }
    return juce::String ("type=") + juce::String ((int) node->type)
           + " params=" + juce::String ((int) _params.size())
           + " bins=" + juce::String (bins);
}

int InstrumentPanel::PreferredHeight() const
{
    const int rows = juce::jmax (1, ((int) _params.size() + kParamCols - 1) / kParamCols);
    // 12 上边距 + 显示区 + 提示行 20 + 间隔 4 + 旋钮网格 + 12 下边距
    return 12 + kDisplayHeight + 20 + 4 + rows * kParamCellH + 12;
}

//==============================================================================
juce::Rectangle<int> InstrumentPanel::DisplayBounds() const
{
    return getLocalBounds().reduced (12).removeFromTop (kDisplayHeight);
}

void InstrumentPanel::resized()
{
    auto area = getLocalBounds().reduced (12);
    auto display = area.removeFromTop (kDisplayHeight);
    juce::ignoreUnused (display);

    // 采样器：右上角一个「选择采样…」按钮（叠在波形显示区内）。
    if (_pick_button.isVisible())
    {
        const auto band = DisplayBounds();
        _pick_button.setBounds (band.getRight() - 116, band.getBottom() - 30, 104, 22);
    }
    else
    {
        _pick_button.setBounds ({});
    }

    // BitInvader 的「导入波表…」放在右上角（不与画布左下角的
    // 振幅基准线打架，也让"画"和"导入"两个动作都在显示区边缘）。
    if (_import_button.isVisible())
    {
        const auto band = DisplayBounds();
        _import_button.setBounds (band.getRight() - 100, band.getY() + 4, 96, 22);
    }
    else
    {
        _import_button.setBounds ({});
    }

    auto hint_row = area.removeFromTop (20);
    _hint.setBounds (hint_row);

    area.removeFromTop (4);
    int col = 0, row = 0;
    for (auto& ui : _params)
    {
        const int x = area.getX() + col * kParamCellW;
        const int y = area.getY() + row * kParamCellH;
        if (ui.name != nullptr)
            ui.name->setBounds (x, y, kParamCellW - 4, 14);
        if (ui.knob != nullptr)
            ui.knob->setBounds (x + 6, y + 14, kParamCellW - 16, kParamCellH - 20);
        if (++col >= kParamCols)
        {
            col = 0;
            ++row;
        }
    }
}

//==============================================================================
void InstrumentPanel::paint (juce::Graphics& g)
{
    const auto& th = august::ui::Theme::Current();
    g.fillAll (th.panel_bg);

    const auto display = DisplayBounds();
    g.setColour (th.control_bg);
    august::ui::FillThemeShape (g, display.toFloat(), august::ui::kCornerPanel);
    g.setColour (th.grid_line);
    august::ui::StrokeThemeShape (g, display.toFloat(), august::ui::kCornerPanel, 1.0f);

    // 内部网格（4 × 2），让"包络/波形"有个参照。
    {
        auto inner = display.reduced (6);
        g.setColour (th.grid_line.withAlpha (0.45f));
        for (int i = 1; i < 4; ++i)
            g.drawVerticalLine (inner.getX() + inner.getWidth() * i / 4,
                                (float) inner.getY(), (float) inner.getBottom());
        for (int i = 1; i < 2; ++i)
            g.drawHorizontalLine (inner.getY() + inner.getHeight() * i / 2,
                                  (float) inner.getX(), (float) inner.getRight());
    }

    // （截图核对后修正）：顶部一行留给"三路怎么配的"文字，
    // 曲线只在下面画 —— 之前文字是画在**已经画完曲线**的同一块区域上，两层叠在一起。
    auto wave_area = display.reduced (8);
    auto label_row = wave_area.removeFromTop (14);

    // 包络先画（半透明填充 + 虚线），波形盖在它上面：
    // 反过来画时那条橙色实线会压过振荡器曲线，看起来像"第四条波形"。
    PaintEnvelope (g, wave_area);

    if (NodeType() == MixNodeType::kOsc3)
        PaintOsc3 (g, wave_area);
    else if (NodeType() == MixNodeType::kBitInvader)
        PaintBitInvader (g, wave_area);
    else
        PaintWaveform (g, wave_area);

    if (NodeType() == MixNodeType::kBitInvader)
    {
        // 顶部标签行写清楚"这是可画的波表"，并给出正在用的量化档数。
        const double pv = _graph.GetNodeParamValue (_node_id, 0);
        g.setColour (th.dim_text);
        g.setFont (august::ui::UiFontOptions (10.5f));
        g.drawText (juce::String (u8"波表 64 点（拖动绘制 / 双击复位）   ")
                        + juce::String (u8"周期 ") + juce::String (pv, 0),
                    label_row, juce::Justification::topLeft);
    }
    else if (NodeType() == MixNodeType::kOsc3)
    {
        juce::StringArray parts;
        for (int o = 0; o < 3; ++o)
        {
            const int base = o * 3;
            const int shape = juce::jlimit (0, 4,
                                            (int) std::lround (_graph.GetNodeParamValue (_node_id, base)));
            const int semi = juce::roundToInt (_graph.GetNodeParamValue (_node_id, base + 2));
            parts.add (juce::String (o + 1) + ":" + Osc3ShapeName (shape)
                       + (semi >= 0 ? "+" : "") + juce::String (semi));
        }
        g.setColour (th.dim_text);
        g.setFont (august::ui::UiFontOptions (10.5f));
        g.drawText (parts.joinIntoString ("   "), label_row, juce::Justification::topLeft);
    }

    // 采样器：循环开 = 标 LOOP（第一版循环是整段回环，见 DSP 注释）。
    if (NodeType() == MixNodeType::kSampler
        && _graph.GetNodeParamValue (_node_id, 5) >= 0.5)
    {
        auto tag = display.reduced (10).removeFromTop (18).removeFromRight (54);
        g.setColour (th.success.withAlpha (0.25f));
        g.fillRoundedRectangle (tag.toFloat(), august::ui::kCornerTiny);
        g.setColour (th.success);
        g.setFont (juce::Font (august::ui::UiFontOptions (11.0f)).boldened());
        g.drawText ("LOOP", tag, juce::Justification::centred);
    }
}

void InstrumentPanel::PaintWaveform (juce::Graphics& g, juce::Rectangle<int> area)
{
    const auto& th = august::ui::Theme::Current();
    constexpr int kBins = 240;
    float peaks[kBins] { };
    int bins = 0;
    if (_peaks != nullptr)
        bins = _peaks (peaks, kBins);

    if (bins <= 0)
    {
        g.setColour (th.dim_text.withAlpha (0.8f));
        g.setFont (august::ui::UiFontOptions (12.0f));
    g.drawText (NodeType() == MixNodeType::kSf2
? juce::String (u8"还没有载入音色（点右上角「选择音色…」）")
                        : juce::String (u8"还没有载入采样文件（点右上角「选择采样…」）"),
                    area, juce::Justification::centred);
        return;
    }

    const float mid = (float) area.getCentreY();
    const float half = (float) area.getHeight() * 0.38f;
    g.setColour (th.accent.withAlpha (0.85f));
    for (int b = 0; b < bins; ++b)
    {
        const float x = (float) area.getX() + 2.0f
                        + (float) b / (float) juce::jmax (1, bins - 1)
                              * (float) juce::jmax (1, area.getWidth() - 5);
        const float h = juce::jlimit (0.0f, 1.0f, peaks[(size_t) b]) * half;
        g.drawVerticalLine ((int) x, mid - h, mid + h);
    }
}

void InstrumentPanel::PaintOsc3 (juce::Graphics& g, juce::Rectangle<int> area)
{
    const auto& th = august::ui::Theme::Current();
    const float mid = (float) area.getCentreY();
    const float half = (float) area.getHeight() * 0.42f;
    // （用户："3xOSC 的线应该都是灰色的，ADSR 都是黄色的"）：
    // 三条振荡器一律灰（只靠 alpha 分前后），包络另用黄色 —— 颜色不携带语义。
    const juce::Colour colours[3] { th.dim_text.withAlpha (0.92f),
                                    th.dim_text.withAlpha (0.64f),
                                    th.dim_text.withAlpha (0.44f) };

    for (int o = 0; o < 3; ++o)
    {
        const int base = o * 3;
        const int shape = juce::jlimit (0, 4,
                                        (int) std::lround (_graph.GetNodeParamValue (_node_id, base)));
        const double vol = juce::jlimit (0.0, 1.0, _graph.GetNodeParamValue (_node_id, base + 1));
        if (vol <= 0.001)
            continue;

        juce::Path path;
        constexpr int kSteps = 240;
        juce::uint32 noise = (juce::uint32) (o + 1);
        for (int i = 0; i <= kSteps; ++i)
        {
            const double phase = (double) i / (double) kSteps;
            const float v = Osc3WaveSample (shape, phase, 0.01, noise);
            const float x = (float) area.getX() + 2.0f
                            + (float) i / (float) kSteps * (float) area.getWidth() - 4.0f;
            const float y = mid - v * half * (float) vol;
            if (i == 0)
                path.startNewSubPath (x, y);
            else
                path.lineTo (x, y);
        }
        g.setColour (colours[o].withAlpha (0.9f));
        g.strokePath (path, juce::PathStrokeType (1.8f));
    }

    // 三路怎么配的 —— 光看曲线分不清是哪个振荡器；文字由 paint() 画在标签行上
    // （这里再画一次就会和曲线叠在一起，截图核对时发现的那处）。
}

void InstrumentPanel::PaintBitInvader (juce::Graphics& g, juce::Rectangle<int> area)
{
    const auto& th = august::ui::Theme::Current();
    const float mid = (float) area.getCentreY();
    const float half = (float) area.getHeight() * 0.42f;

    std::vector<float> table = _graph.GetNodeWavetable (_node_id);
    if (table.size() < 2)
        table = BitInvaderDefaultWave();   // 消息线程，这里分配无所谓

    // 中线（0 电平）—— 波形绕它上下摆。
    g.setColour (th.grid_line.withAlpha (0.7f));
    g.drawHorizontalLine ((int) mid, (float) area.getX(), (float) area.getRight());

    // 采样点（64 个点画成小方块）：让用户知道自己拖的到底是哪个点。
    g.setColour (th.control_bg);
    for (int i = 0; i < (int) table.size(); ++i)
    {
        const float x = (float) area.getX() + 2.0f
                        + (float) i / (float) ((int) table.size() - 1)
                              * (float) juce::jmax (1, area.getWidth() - 5);
        const float y = mid - table[(size_t) i] * half;
        g.fillRect (juce::Rectangle<float> (x - 1.5f, y - 1.5f, 3.0f, 3.0f));
    }

    // 波形折线（灰 —— 与 3x Osc 一致；黄色留给 ADSR）。
    juce::Path path;
    for (int i = 0; i < (int) table.size(); ++i)
    {
        const float x = (float) area.getX() + 2.0f
                        + (float) i / (float) ((int) table.size() - 1)
                              * (float) juce::jmax (1, area.getWidth() - 5);
        const float y = mid - table[(size_t) i] * half;
        if (i == 0)
            path.startNewSubPath (x, y);
        else
            path.lineTo (x, y);
    }
    g.setColour (th.dim_text.withAlpha (0.95f));
    g.strokePath (path, juce::PathStrokeType (1.8f));
}

void InstrumentPanel::EditWaveAt (const juce::MouseEvent& event, bool clear_neighbour)
{
    ignoreUnused (clear_neighbour);
    if (_on_wave_changed == nullptr)
        return;

    // 与 PaintBitInvader 同一套坐标（顶部 14px 标签行 + 8px 内边距）。
    auto wave_area = DisplayBounds().reduced (8);
    wave_area.removeFromTop (14);
    if (wave_area.isEmpty() || ! wave_area.contains (event.getPosition()))
        return;

    std::vector<float> table = _graph.GetNodeWavetable (_node_id);
    if (table.size() < 2)
        table = BitInvaderDefaultWave();

    const int n = (int) table.size();
    const float x = (float) event.x;
    const float t = juce::jlimit (0.0f, 1.0f, (x - (float) wave_area.getX() - 2.0f)
                                  / (float) juce::jmax (1, wave_area.getWidth() - 5));
    const int idx = juce::jlimit (0, n - 1, (int) std::lround (t * (float) (n - 1)));

    const float mid = (float) wave_area.getCentreY();
    const float half = (float) wave_area.getHeight() * 0.42f;
    const float value = juce::jlimit (-1.0f, 1.0f, (mid - (float) event.y) / half);

    // 画笔半径 1 点：单点太尖，拖起来很容易留下锯齿状的洞。
    table[(size_t) idx] = value;
    if (idx > 0)
        table[(size_t) (idx - 1)] = value;
    if (idx + 1 < n)
        table[(size_t) (idx + 1)] = value;

    _on_wave_changed (table);
    repaint();
}

void InstrumentPanel::mouseDown (const juce::MouseEvent& event)
{
    if (NodeType() == MixNodeType::kBitInvader && event.mods.isLeftButtonDown())
    {
        EditWaveAt (event, true);
        return;
    }
    juce::Component::mouseDown (event);
}

void InstrumentPanel::mouseDrag (const juce::MouseEvent& event)
{
    if (NodeType() == MixNodeType::kBitInvader && event.mouseWasDraggedSinceMouseDown())
    {
        EditWaveAt (event, true);
        return;
    }
    juce::Component::mouseDrag (event);
}

void InstrumentPanel::mouseDoubleClick (const juce::MouseEvent& event)
{
    if (NodeType() == MixNodeType::kBitInvader && _on_wave_changed != nullptr)
    {
        _on_wave_changed (BitInvaderDefaultWave());
        repaint();
        return;
    }
    juce::Component::mouseDoubleClick (event);
}

void InstrumentPanel::PaintEnvelope (juce::Graphics& g, juce::Rectangle<int> area)
{
    const auto type = NodeType();
    double a = 0.0, d = 0.0, s = 1.0, r = 0.0;
    if (type == MixNodeType::kSampler)
    {
        a = _graph.GetNodeParamValue (_node_id, 2) / 1000.0;
        r = _graph.GetNodeParamValue (_node_id, 3) / 1000.0;
    }
    else if (type == MixNodeType::kOsc3)
    {
        a = _graph.GetNodeParamValue (_node_id, 9) / 1000.0;
        d = _graph.GetNodeParamValue (_node_id, 10) / 1000.0;
        s = juce::jlimit (0.0, 1.0, _graph.GetNodeParamValue (_node_id, 11));
        r = _graph.GetNodeParamValue (_node_id, 12) / 1000.0;
    }
    else if (type == MixNodeType::kBitInvader)
    {
        a = _graph.GetNodeParamValue (_node_id, 6) / 1000.0;
        d = _graph.GetNodeParamValue (_node_id, 7) / 1000.0;
        s = juce::jlimit (0.0, 1.0, _graph.GetNodeParamValue (_node_id, 8));
        r = _graph.GetNodeParamValue (_node_id, 9) / 1000.0;
    }
    else if (type == MixNodeType::kSf2)
    {
        // （用户："SF2 采样器没有和其他有统一标准（ADSR）"）：
        // 参数 2..5 = 起音 / 衰减 / 持续 / 释音（与 3x Osc 同名同量纲），
        // 所以这里能像别的内置乐器一样把包络画出来 —— 不再"假装不知道"。
        // 音色库自带的包络在界面里看不到（它随预置变），这里画的是用户
        // 额外叠加的那一层，默认 0/0/1/0 = 一段方波（= 不改变音色）。
        a = _graph.GetNodeParamValue (_node_id, 2) / 1000.0;
        d = _graph.GetNodeParamValue (_node_id, 3) / 1000.0;
        s = juce::jlimit (0.0, 1.0, _graph.GetNodeParamValue (_node_id, 4));
        r = _graph.GetNodeParamValue (_node_id, 5) / 1000.0;
    }
    else
    {
        return;
    }

    // 显示比例：真实时长 + 一段固定的"按住"（0.3s），短的起音才不会看不见。
    const double hold = 0.3;
    const double total = juce::jmax (0.05, a + d + hold + r);
    const float left = (float) area.getX() + 2.0f;
    const float right = (float) area.getRight() - 2.0f;
    const float bottom = (float) area.getBottom() - 1.0f;
    const float top = (float) area.getY() + 6.0f;
    auto x_at = [&] (double t)
    {
        return left + (float) (t / total) * (right - left);
    };
    auto y_at = [&] (double level)
    {
        return bottom - (float) level * (bottom - top);
    };

    juce::Path env;
    env.startNewSubPath (x_at (0.0), bottom);
    env.lineTo (x_at (a), top);
    env.lineTo (x_at (a + d), y_at (s));
    env.lineTo (x_at (a + d + hold), y_at (s));
    env.lineTo (x_at (total), bottom);

    const auto& th = august::ui::Theme::Current();
    // 半透明填充 + 虚线：让它读起来是"包络"，不是第四条波形。
    {
        juce::Path filled (env);
        filled.lineTo (right, bottom);
        filled.closeSubPath();
        g.setColour (th.warning.withAlpha (0.10f));
        g.fillPath (filled);
    }
    {
        const float dash[] = { 5.0f, 4.0f };
        juce::Path dashed;
        juce::PathStrokeType (1.4f).createDashedStroke (dashed, env, dash, 2);
        g.setColour (th.warning.withAlpha (0.75f));
        g.fillPath (dashed);
    }

    // 曲线右端标一下总时长（用户能对上"释音旋钮"）。
    g.setColour (th.dim_text);
    g.setFont (august::ui::UiFontOptions (10.0f));
    g.drawText (juce::String (u8"A ") + juce::String (a * 1000.0, 0) + " ms   "
                    + juce::String (u8"R ") + juce::String (r * 1000.0, 0) + " ms",
                area.removeFromBottom (14), juce::Justification::bottomRight);
}

//==============================================================================
namespace
{
class InstrumentScrollViewport final : public juce::Viewport
{
public:
    explicit InstrumentScrollViewport (InstrumentPanel& panel) : _panel (panel) {}
    void resized() override
    {
        juce::Viewport::resized();
        // 内容高度按自然需要撑开，窗口/停靠区域不够高时滚动；
        // 宽度跟着可见区（窄于 520 时保留最小宽度，出现横向滚动条）。
        const int w = juce::jmax (520, getMaximumVisibleWidth());
        const int h = juce::jmax (getHeight(), _panel.PreferredHeight());
        if (_panel.getWidth() != w || _panel.getHeight() != h)
            _panel.setSize (w, h);
    }
private:
    InstrumentPanel& _panel;
};
}

//==============================================================================
InstrumentWindow::InstrumentWindow (NodeGraphModel& graph, MixNodeID node_id,
                                    std::function<void (int, double)> on_param_changed,
                                    std::function<int (float*, int)> peaks_provider,
                                    std::function<void()> on_pick_sample,
                                    std::function<void()> on_pick_preset,
                                    std::function<void()> on_closed,
                                    std::function<void (const std::vector<float>&)> on_wave_changed,
                                    std::function<void()> on_import_wave)
    : juce::DocumentWindow (juce::String (u8"内置乐器 · August"),
                            august::ui::Theme::GetWindowBackground(),
                            juce::DocumentWindow::allButtons),
      _panel (graph, node_id, std::move (on_param_changed), std::move (peaks_provider),
              std::move (on_pick_sample), std::move (on_pick_preset),
              std::move (on_wave_changed),
              std::move (on_import_wave)),
      _on_closed (std::move (on_closed))
{
    setUsingNativeTitleBar (false);
    _viewport = std::make_unique<InstrumentScrollViewport> (_panel);
    _viewport->setViewedComponent (&_panel, false);
    _viewport->setScrollBarsShown (true, true, true, true);
    _viewport->setScrollBarThickness (10);
    setContentNonOwned (_viewport.get(), juce::dontSendNotification);
    setResizable (true, false);
    setResizeLimits (520, 300, 1600, 1200);
    setSize (560, juce::jlimit (360, 900, _panel.PreferredHeight()));
    setOpaque (true);
}

void InstrumentWindow::closeButtonPressed()
{
    if (_on_closed != nullptr)
        _on_closed();
}

void InstrumentWindow::SetCloseHandler (std::function<void()> cb)
{
    _on_closed = std::move (cb);
}

} // namespace august
