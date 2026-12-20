#include "AudioClipEditorWindow.h"
#include "Theme.h"
#include "SpaceKeyHandler.h"
#include "Audio/AudioEngine.h"
#include <cmath>

namespace august {

namespace {

// 片段属性 Identifier 的本 TU 副本（工程既有模式：各 TU 持同名 Identifier，按字符串等价）。
const juce::Identifier kPropClipId { "id" };
const juce::Identifier kPropClipStartBeat { "startBeat" };
const juce::Identifier kPropClipLengthBeats { "lengthBeats" };
const juce::Identifier kPropClipGain { "gain" };
const juce::Identifier kPropClipFileName { "fileName" };
// 第 56 轮：音频文件的完整路径（用于"按需解码"，见 ReloadBufferFromEngine）。
const juce::Identifier kPropClipFilePath { "filePath" };

// C++20 的 u8"..." 是 const char8_t[]，不能直接与 juce::String 相加/拼接（C2666）。
// 本文件所有中文字面量统一走这个包一层（第 49 轮踩过同款坑）。
inline juce::String U (const char8_t* text) { return juce::String (text); }

constexpr int kToolbarRowHeight = 26;
constexpr int kToolbarGap = 4;
constexpr int kInfoHeight = 34;
constexpr double kMinSamplesPerPixel = 0.05;   // 放到底 = 20 像素/采样

juce::String FormatSeconds (double seconds)
{
    return juce::String (seconds, 3) + " s";
}

juce::String DescribeRange (const juce::Range<int>& range, double sample_rate)
{
    const double start_s = sample_rate > 0.0 ? range.getStart() / sample_rate : 0.0;
    const double length_s = sample_rate > 0.0 ? range.getLength() / sample_rate : 0.0;
    return juce::String (U (u8"区间 ")) + FormatSeconds (start_s) + U (u8"–")
           + FormatSeconds (start_s + length_s) + U (u8"（长 ") + FormatSeconds (length_s) + U (u8"）");
}

} // namespace

//==============================================================================
AudioClipEditorWindow::AudioClipEditorWindow (ProjectModel& model, AudioEngine& engine,
                                              int clip_id, std::function<void()> on_closed)
    : juce::DocumentWindow (juce::String (u8"音频片段编辑器 · August"), august::ui::Theme::GetWindowBackground(),
                            juce::DocumentWindow::allButtons, true),
      _on_closed (std::move (on_closed))
{
    setUsingNativeTitleBar (false);   // 第 105 轮：统一深色自绘标题栏
    setResizable (true, true);
    setResizeLimits (720, 420, 4000, 2000);
    setContentOwned (new EditorComponent (model, engine, clip_id), true);
    centreWithSize (980, 620);
    setVisible (true);

    // 第 84 轮⑦：窗口一打开就能按空格试听 —— 焦点给内容组件（keyPressed 在它上面）。
    if (auto* content = getContentComponent())
        content->grabKeyboardFocus();
}

void AudioClipEditorWindow::closeButtonPressed()
{
    // 与其他窗口一致：延迟销毁（不能在窗口自身回调中删除自身）。
    if (_on_closed)
        juce::MessageManager::callAsync ([on_closed = _on_closed] { on_closed(); });
}

//==============================================================================
AudioClipEditorWindow::EditorComponent::EditorComponent (ProjectModel& model, AudioEngine& engine,
                                                        int clip_id)
    : _model (model), _engine (engine), _clip_id (clip_id)
{
    addAndMakeVisible (_manual_button);   // 第 122 轮：「书」→ 说明书 §19C
    august::ui::Theme::BindColour (_title_label, juce::Label::textColourId, august::ui::ThemeSlot::text);
    _title_label.setFont (august::ui::UiFontOptions (13.0f));
    addAndMakeVisible (_title_label);

    august::ui::Theme::BindColour (_info_label, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    _info_label.setFont (august::ui::UiFontOptions (11.5f));
    _info_label.setJustificationType (juce::Justification::topLeft);
    _info_label.setMinimumHorizontalScale (0.6f);
    addAndMakeVisible (_info_label);

    //==========================================================================
    // 第 84 轮⑦：空格 / 这个按钮 = 试听本片段（从选区起点开始）。
    // 按钮放在标题行右侧（不挤占下面三行处理按钮的位置）。
    // - 播放中文字变「■ 停止」、底色变红，旁边显示当前播放位置（相对片段头，秒）；
    // - 空格要能收到，EditorComponent 必须 setWantsKeyboardFocus(true)（见窗口构造）。
    //==========================================================================
    _audition_button.setButtonText (U (u8"▶ 试听"));
    _audition_button.setTooltip (U (u8"试听这个片段（空格）：从选区起点开始；"
                                   u8"没有选区就用播放头，再按一次暂停"));
    _audition_button.setWantsKeyboardFocus (false);   // 空格留给 keyPressed
    _audition_button.onClick = [this] { ToggleAudition(); };
    addAndMakeVisible (_audition_button);

    august::ui::Theme::BindColour (_audition_label, juce::Label::textColourId, august::ui::ThemeSlot::text);
    _audition_label.setFont (august::ui::UiFontOptions (11.5f));
    _audition_label.setJustificationType (juce::Justification::centredRight);
    addAndMakeVisible (_audition_label);
    UpdateAuditionUi();
    // 第 144 轮：试听按钮的底色跟着"是否在试听"变（平时控件底、试听中警示色）——
    // 换主题要按当前状态重算一遍，否则浅色下开的窗切深色会留一块浅底。
    august::ui::Theme::BindRefresh (*this, [this] { UpdateAuditionUi(); });

    // ---- 第 0 行：选区 + 音量 ----
    AddButton (0, U (u8"全选"), [this]
    {
        if (_num_samples > 0)
            SetSelection (0, _num_samples);
    });
    AddButton (0, U (u8"取消选区"), [this] { SetSelection (0, 0); });
    AddRangeButton (0, U (u8"−12 dB"), [this] { ApplyOp (U (u8"音量 −12 dB"), [] (auto& b, auto r)
                                                 { audioclipops::ApplyGainDb (b, r, -12.0); }); });
    AddRangeButton (0, U (u8"−6 dB"), [this] { ApplyOp (U (u8"音量 −6 dB"), [] (auto& b, auto r)
                                                { audioclipops::ApplyGainDb (b, r, -6.0); }); });
    AddRangeButton (0, U (u8"−3 dB"), [this] { ApplyOp (U (u8"音量 −3 dB"), [] (auto& b, auto r)
                                                { audioclipops::ApplyGainDb (b, r, -3.0); }); });
    AddRangeButton (0, U (u8"+3 dB"), [this] { ApplyOp (U (u8"音量 +3 dB"), [] (auto& b, auto r)
                                                { audioclipops::ApplyGainDb (b, r, 3.0); }); });
    AddRangeButton (0, U (u8"+6 dB"), [this] { ApplyOp (U (u8"音量 +6 dB"), [] (auto& b, auto r)
                                                { audioclipops::ApplyGainDb (b, r, 6.0); }); });
    AddRangeButton (0, U (u8"+12 dB"), [this] { ApplyOp (U (u8"音量 +12 dB"), [] (auto& b, auto r)
                                                 { audioclipops::ApplyGainDb (b, r, 12.0); }); });
    AddRangeButton (0, U (u8"自定义 dB…"), [this] { ShowCustomGainDialog(); });

    // ---- 第 1 行：处理 ----
    AddRangeButton (1, U (u8"相位反转"), [this] { ApplyOp (U (u8"相位反转"), [] (auto& b, auto r)
                                                    { audioclipops::InvertPolarity (b, r); }); });
    AddRangeButton (1, U (u8"时间反转"), [this] { ApplyOp (U (u8"时间反转"), [] (auto& b, auto r)
                                                    { audioclipops::Reverse (b, r); }); });
    AddRangeButton (1, U (u8"归一化"), [this] { ApplyOp (U (u8"归一化到 −0.1 dBFS"), [] (auto& b, auto r)
                                                  { audioclipops::Normalize (b, r, -0.1); }); });
    AddRangeButton (1, U (u8"静音"), [this] { ApplyOp (U (u8"静音"), [] (auto& b, auto r)
                                                { audioclipops::Silence (b, r); }); });
    AddRangeButton (1, U (u8"去直流"), [this] { ApplyOp (U (u8"去除直流偏移"), [] (auto& b, auto r)
                                                  { audioclipops::RemoveDcOffset (b, r); }); });
    AddRangeButton (1, U (u8"淡入"), [this] { ApplyOp (U (u8"淡入（选区）"), [] (auto& b, auto r)
                                                { audioclipops::ApplyLinearFade (b, r, true); }); });
    AddRangeButton (1, U (u8"淡出"), [this] { ApplyOp (U (u8"淡出（选区）"), [] (auto& b, auto r)
                                                { audioclipops::ApplyLinearFade (b, r, false); }); });

    // ---- 第 2 行：声道 + 切开 + 撤销 ----
    AddButton (2, U (u8"交换左右"), [this] { ApplyOp (U (u8"交换左右声道"), [] (auto& b, auto r)
                                                    { audioclipops::SwapChannels (b, r); }); });
    AddButton (2, U (u8"折叠单声道"), [this] { ApplyOp (U (u8"折叠单声道"), [] (auto& b, auto r)
                                                      { audioclipops::FoldToMono (b, r); }); });
    AddButton (2, U (u8"只留左"), [this] { ApplyOp (U (u8"只保留左声道"), [] (auto& b, auto r)
                                                  { audioclipops::KeepChannelOnly (b, r, 0); }); });
    AddButton (2, U (u8"只留右"), [this] { ApplyOp (U (u8"只保留右声道"), [] (auto& b, auto r)
                                                  { audioclipops::KeepChannelOnly (b, r, 1); }); });
    // 第 94 轮（用户 4：让音频编辑可以改变倍速）：
    // 倍速是"非破坏式"属性（模型里只存一个倍率），所以放在按钮行里当菜单，
    // 不参与 ApplyOp（不克隆 buffer，也不进 undo 的波形快照）。
    AddButton (2, U (u8"变速…"), [this]
    {
        //==========================================================================
        // 第 165 轮（用户："让音频编辑也可以变速变调" / "变速倍率精确到后三位"）：
        //   ① 菜单顶部先选**变速方式**：不变调（wsola 时间伸缩）/ 变调（tape 磁带式）；
        //   ② 倍率一律显示 3 位小数，自定义输入也按 3 位；
        //   ③ 菜单标题直接写出当前倍率，不用点开才知道自己在什么状态。
        //==========================================================================
        static const double kRates[] = { 0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 3.0, 4.0 };
        constexpr int kNumRates = (int) (sizeof (kRates) / sizeof (kRates[0]));
        const double cur = _model.GetClipStretchRatio (_clip_id);
        const juce::String mode = _model.GetClipAudioMode (_clip_id);

        juce::PopupMenu menu;
        menu.addSectionHeader (U (u8"变速方式"));
        menu.addItem (100, U (u8"变速不变调（时间伸缩，跟速）"), true, mode == "wsola");
        menu.addItem (101, U (u8"变速变调（磁带式，音高跟着变）"), true,
                      mode == "tape" || mode == "none");
        menu.addSeparator();
        menu.addSectionHeader (U (u8"倍率（当前 ") + juce::String (cur, 3) + "x）");
        for (int i = 0; i < kNumRates; ++i)
            menu.addItem (i + 1, juce::String (kRates[i], 3) + "x", true,
                          std::abs (cur - kRates[i]) < 1.0e-3);
        menu.addSeparator();
        menu.addItem (kNumRates + 1,
                      U (u8"自定义倍率…（当前 ") + juce::String (cur, 3) + "x）");

        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                            [this] (int result)
                            {
                                static const double rates[] = { 0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 3.0, 4.0 };
                                constexpr int num_rates = (int) (sizeof (rates) / sizeof (rates[0]));
                                if (result <= 0)
                                    return;
                                if (result == 100)
                                {
                                    SetStretchMode ("wsola");
                                    return;
                                }
                                if (result == 101)
                                {
                                    SetStretchMode ("tape");
                                    return;
                                }
                                if (result == num_rates + 1)
                                {
                                    ShowCustomStretchDialog();
                                    return;
                                }
                                if (result > num_rates)
                                    return;
                                ApplyStretchRatio (rates[result - 1]);
                            });
    });
    AddButton (2, U (u8"在选区起点切开"), [this] { SplitAtSelectionStart(); });
    AddButton (2, U (u8"撤销"), [this] { Undo(); });

    ReloadBufferFromEngine();
    FitViewToBuffer();
    _model.AddModelListener (this);
    RefreshInfo();

    // 第 84 轮⑦：空格键试听 —— 本组件要能拿键盘焦点；
    // 15Hz 刷新播放位置（用引擎的播放头读数，不自己维护计时）。
    setWantsKeyboardFocus (true);
    startTimerHz (15);
}

AudioClipEditorWindow::EditorComponent::~EditorComponent()
{
    stopTimer();
    // 第 84 轮⑦：窗口被关掉时不能把播放留在后台（只停自己起的播放）。
    if (_auditioning)
        _engine.SetPlaying (false);
    _model.RemoveModelListener (this);
}

juce::TextButton& AudioClipEditorWindow::EditorComponent::AddButton (
    int row, const juce::String& text, std::function<void()> action)
{
    auto button = std::make_unique<juce::TextButton> (text);
    auto* raw = button.get();
    raw->onClick = std::move (action);
    addAndMakeVisible (*raw);
    _buttons.push_back (std::move (button));
    if (row >= 0 && row < 3)
        _row_buttons[row].push_back (raw);
    return *raw;
}

void AudioClipEditorWindow::EditorComponent::LayoutButtons (
    juce::Rectangle<int>& row_area, const std::vector<juce::TextButton*>& buttons)
{
    const int n = (int) buttons.size();
    if (n <= 0 || row_area.getHeight() <= 0)
        return;
    const int gap = kToolbarGap;
    const int width = juce::jmax (40, (row_area.getWidth() - gap * (n - 1)) / n);
    for (auto* button : buttons)
    {
        button->setBounds (row_area.removeFromLeft (width));
        row_area.removeFromLeft (gap);
    }
}

void AudioClipEditorWindow::EditorComponent::resized()
{
    auto area = getLocalBounds().reduced (6);

    // 第 84 轮⑦：标题行右侧放「试听」按钮 + 播放位置读数。
    {
        auto title_row = area.removeFromTop (20);
        _audition_button.setBounds (title_row.removeFromRight (92));
        title_row.removeFromRight (4);
        _audition_label.setBounds (title_row.removeFromRight (96));
        _title_label.setBounds (title_row);
    }

    for (int row = 0; row < 3; ++row)
    {
        auto row_area = area.removeFromTop (kToolbarRowHeight);
        LayoutButtons (row_area, _row_buttons[row]);
        area.removeFromTop (3);
    }

    area.removeFromTop (4);
    _info_label.setBounds (area.removeFromBottom (kInfoHeight));
    area.removeFromBottom (4);
    _wave_area = area;

    // 第 80 轮：窗口尺寸定下来后才能算出正确的"每像素采样数"。
    // （构造函数里 FitViewToBuffer 跑在布局之前，会把整段挤成 1 像素 —— 见 SyncViewToBuffer。）
    SyncViewToBuffer();
    repaint();
}

//==============================================================================
void AudioClipEditorWindow::EditorComponent::ReloadBufferFromEngine()
{
    //==========================================================================
    // 第 56 轮（用户报告"切开后右半段显示'没有可编辑的数据'"）：**按需解码**。
    //
    // 真因：`ProjectModel::SplitAudioClip` 只 `AddAudioClip` 建了新片段，
    // **没有解码** —— 而"导入 / 拖放 / 录制"三条路径在创建后都会紧接着调
    // `AudioEngine::LoadAudioClip`。于是新片段不在 `_decoded_clips` 里：
    //   · 时间线上画不出波形；
    //   · 打开编辑器 -> GetDecodedClipBufferCopy 返回 nullptr -> 提示"没有可编辑的数据"；
    //   · 更糟的是 `CommitDecodedClip` 要求"片段曾解码过"，所以右半段**连编辑都做不了**。
    //
    // 修法：Model 层不该依赖引擎（分层），所以**不**在 SplitAudioClip 里解码；
    // 改在"打开编辑器时按需解码一次"—— 这样任何来源的未解码片段都能编辑，
    // 且不破坏分层。
    //==========================================================================
    const auto clip = _model.GetClip (_clip_id);
    if (_engine.GetDecodedClipBufferCopy (_clip_id) == nullptr && clip.isValid()
        && clip.hasProperty (kPropClipFilePath))
    {
        _engine.LoadAudioClip (_clip_id, clip.getProperty (kPropClipFilePath).toString());
    }

    _buffer = _engine.GetDecodedClipBufferCopy (_clip_id);
    _undo_stack.clear();
    _selection = {};

    const double sr = _engine.GetDecodedClipSampleRate (_clip_id);
    _sample_rate = sr > 0.0 ? sr : 44100.0;
    _num_channels = _buffer != nullptr ? _buffer->getNumChannels() : 0;
    _num_samples = _buffer != nullptr ? _buffer->getNumSamples() : 0;

    // 第 106 轮：先把工作窗口定下来（之后所有换算都相对它）。
    RefreshWindowFromClip (true);

    if (const auto clip = _model.GetClip (_clip_id); clip.isValid())
        _title_label.setText (juce::String (U (u8"音频片段编辑："))
                                  + clip.getProperty (kPropClipFileName).toString()
                                  + juce::String (U (u8"   （")) + juce::String (_num_samples)
                                  + U (u8" 采样 · ") + juce::String (_num_channels) + U (u8" 声道 · ")
                                  + juce::String (_sample_rate, 0) + U (u8" Hz）"),
                              juce::dontSendNotification);
    else
        _title_label.setText (U (u8"音频片段编辑：（片段已不存在）"), juce::dontSendNotification);

    RebuildEnvelope();
    UpdateRangeButtonLabels();   // 第 56 轮：按当前选区标出作用范围
}

juce::String AudioClipEditorWindow::EditorComponent::DebugWindowInfo() const
{
    return juce::String ("win=") + juce::String (_win_start) + ":"
           + juce::String (_win_len) + " samples=" + juce::String (_num_samples)
           + " spp=" + juce::String (_samples_per_pixel, 4)
           + " viewStart=" + juce::String (_view_start_sample, 2)
           + " sel=" + juce::String (_selection.getStart()) + "-"
           + juce::String (_selection.getEnd())
           + " eff=" + juce::String (GetEffectiveRange().getStart()) + "-"
           + juce::String (GetEffectiveRange().getEnd());
}

void AudioClipEditorWindow::EditorComponent::TestHorizontalWheel (float delta_x)
{
    juce::MouseEvent event (juce::Desktop::getInstance().getMainMouseSource(),
                            juce::Point<float> ((float) _wave_area.getCentreX(),
                                                (float) _wave_area.getCentreY()),
                            juce::ModifierKeys(), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                            this, nullptr,
                            juce::Time::getCurrentTime(),
                            juce::Point<float> ((float) _wave_area.getCentreX(),
                                                (float) _wave_area.getCentreY()),
                            juce::Time::getCurrentTime(), 1, false);
    juce::MouseWheelDetails wheel;
    wheel.deltaX = delta_x;
    wheel.deltaY = 0.0f;
    wheel.isReversed = false;
    wheel.isSmooth = false;
    wheel.isInertial = false;
    mouseWheelMove (event, wheel);
}

void AudioClipEditorWindow::EditorComponent::RefreshWindowFromClip (bool reset_view)
{
    const auto used = GetClipUsedRange();
    const int start = juce::jlimit (0, juce::jmax (0, _num_samples), used.getStart());
    const int end = juce::jlimit (start, juce::jmax (start, _num_samples), used.getEnd());
    const bool changed = (start != _win_start) || (juce::jmax (1, end - start) != _win_len);

    _win_start = start;
    _win_len = juce::jmax (1, end - start);

    if (changed)
    {
        // 窗口换了（被切开 / 拉长 / 改源内偏移）：选区作废，视图回到"整窗铺满"。
        _selection = {};
        if (reset_view || changed)
        {
            _view_start_sample = 0.0;
            FitViewToBuffer();
        }
    }
}

void AudioClipEditorWindow::EditorComponent::RebuildEnvelope()
{
    if (_buffer == nullptr || _num_samples <= 0 || _win_len <= 0)
    {
        _env_mins.clear();
        _env_maxs.clear();
        return;
    }
    // 第 106 轮：包络只算"本片段用到的那一段"（窗口外的波形不显示，也没必要算）。
    audioclipops::BuildEnvelope (*_buffer, { _win_start, _win_start + _win_len },
                                 kEnvelopeColumns, _env_mins, _env_maxs);
}

void AudioClipEditorWindow::EditorComponent::FitViewToBuffer()
{
    const int width = juce::jmax (1, _wave_area.getWidth());
    // 第 106 轮：铺满的是**窗口长度**，不是整个文件。
    _samples_per_pixel = _win_len > 0
                             ? juce::jmax (kMinSamplesPerPixel, (double) _win_len / (double) width)
                             : 1.0;
    _view_start_sample = 0.0;
}

void AudioClipEditorWindow::EditorComponent::SyncViewToBuffer()
{
    // 片段长度可能被切开改动：把视图夹进合法范围（不重置缩放，避免打断用户）。
    const int width = juce::jmax (1, _wave_area.getWidth());

    //==========================================================================
    // 第 80 轮（用户："音频编辑中现在无法选中片段"）：**先夹缩放，再夹起点**。
    //
    // 真因：构造函数里 `FitViewToBuffer()` 跑在 `resized()` **之前**，
    // 那时 `_wave_area` 还是空的（宽 0）→ `jmax(1, 0)` = 1 →
    // `_samples_per_pixel = 采样数 / 1 = 整段塞进一个像素`。
    // 结果：
    //   · 波形区几乎全空（每列都换算成同一个采样）；
    //   · 鼠标按下的位置换算成采样后**全部被钳到 `_num_samples`**，
    //     拖出来的选区 a == b → `SetSelection` 判定为"没有选区" —— 就是用户说的"选不中"。
    // 这里把缩放夹回"整段刚好铺满"到"20 像素/采样"之间的合法区间，
    // 并在 `resized()` 里也调一次（窗口尺寸定下来后自然就回到正常视图）。
    //==========================================================================
    if (_win_len > 0)
    {
        const double fit = (double) _win_len / (double) width;
        _samples_per_pixel = juce::jlimit (kMinSamplesPerPixel,
                                           juce::jmax (fit, kMinSamplesPerPixel),
                                           _samples_per_pixel);
    }

    // 第 106 轮：可视范围夹在**窗口**内（窗口外的采样永远滚不出来）。
    const double max_start = juce::jmax (0.0, (double) _win_len - width * _samples_per_pixel);
    _view_start_sample = juce::jlimit (0.0, max_start, _view_start_sample);
}

//==============================================================================
double AudioClipEditorWindow::EditorComponent::SampleToX (int sample) const noexcept
{
    // sample 是**源文件绝对下标**；先减掉窗口起点，再按视图偏移换算。
    return _wave_area.getX()
           + ((double) (sample - _win_start) - _view_start_sample) / _samples_per_pixel;
}

int AudioClipEditorWindow::EditorComponent::XToSample (double x) const noexcept
{
    // 返回值同样是绝对下标，并夹在窗口内（窗口外不可选、不可编辑）。
    const double rel = _view_start_sample + (x - _wave_area.getX()) * _samples_per_pixel;
    const double abs_s = (double) _win_start + rel;
    return (int) std::llround (juce::jlimit ((double) _win_start,
                                             (double) (_win_start + _win_len), abs_s));
}

juce::Range<int> AudioClipEditorWindow::EditorComponent::GetEffectiveRange() const noexcept
{
    // 第 106 轮：没有选区 = **本片段用到的那一段**（不再是整个源文件）。
    const juce::Range<int> window { _win_start, _win_start + _win_len };
    if (_selection.getLength() <= 0)
        return window;
    const int a = juce::jlimit (window.getStart(), window.getEnd(), _selection.getStart());
    const int b = juce::jlimit (window.getStart(), window.getEnd(), _selection.getEnd());
    return b > a ? juce::Range<int> (a, b) : window;
}

juce::Range<int> AudioClipEditorWindow::EditorComponent::GetClipUsedRange() const noexcept
{
    const auto clip = _model.GetClip (_clip_id);
    if (! clip.isValid() || _num_samples <= 0)
        return { 0, _num_samples };

    const double bpm = juce::jmax (1.0, _model.GetBpm());
    const double samples_per_beat = _sample_rate * 60.0 / bpm;
    const double offset_beats = _model.GetClipSourceOffsetBeats (_clip_id);
    const double length_beats = (double) clip.getProperty (kPropClipLengthBeats, 0.0);

    const int start = juce::jlimit (0, _num_samples,
                                    (int) std::llround (offset_beats * samples_per_beat));
    const int end = juce::jlimit (start, _num_samples,
                                  (int) std::llround ((offset_beats + length_beats) * samples_per_beat));
    return { start, end };
}

//==============================================================================
void AudioClipEditorWindow::EditorComponent::PushUndo (juce::Range<int> range)
{
    if (_buffer == nullptr)
        return;

    const auto r = audioclipops::NormalizeRange (range, _num_samples);
    if (r.getLength() <= 0)
        return;

    UndoEntry entry;
    entry.range = r;
    entry.num_channels = _num_channels;
    entry.samples.resize ((size_t) r.getLength() * (size_t) _num_channels);
    for (int ch = 0; ch < _num_channels; ++ch)
        std::copy (_buffer->getReadPointer (ch) + r.getStart(),
                   _buffer->getReadPointer (ch) + r.getEnd(),
                   entry.samples.begin() + (size_t) ch * (size_t) r.getLength());

    _undo_stack.push_back (std::move (entry));

    // 只保留最近 kMaxUndo 条，且总样本量受限（否则长片段上连点十次会把内存吃光）。
    auto total = (size_t) 0;
    for (const auto& e : _undo_stack)
        total += e.samples.size();
    while (_undo_stack.size() > 1
           && (_undo_stack.size() > (size_t) kMaxUndo || total > kMaxUndoTotalSamples))
    {
        total -= _undo_stack.front().samples.size();
        _undo_stack.erase (_undo_stack.begin());
    }
}

void AudioClipEditorWindow::EditorComponent::Undo()
{
    if (_undo_stack.empty() || _buffer == nullptr)
    {
        RefreshInfo (U (u8"没有可撤销的操作了"));
        return;
    }

    UndoEntry entry = std::move (_undo_stack.back());
    _undo_stack.pop_back();

    // 同样"克隆 -> 改克隆 -> 提交"：当前的 _buffer 已经提交给引擎，不能原地改。
    auto working = std::make_shared<juce::AudioBuffer<float>> (_num_channels, _num_samples);
    for (int ch = 0; ch < _num_channels; ++ch)
        working->copyFrom (ch, 0, *_buffer, ch, 0, _num_samples);

    const int len = juce::jmin (entry.range.getLength(), working->getNumSamples() - entry.range.getStart());
    for (int ch = 0; ch < _num_channels && ch < entry.num_channels; ++ch)
        std::copy (entry.samples.begin() + (size_t) ch * (size_t) entry.range.getLength(),
                   entry.samples.begin() + (size_t) ch * (size_t) entry.range.getLength() + len,
                   working->getWritePointer (ch) + entry.range.getStart());

    _buffer = std::move (working);
    _engine.CommitDecodedClip (_clip_id, _buffer);
    RebuildEnvelope();
    RefreshInfo (U (u8"已撤销：") + DescribeRange (entry.range, _sample_rate));
    repaint();
}

void AudioClipEditorWindow::EditorComponent::ApplyOp (
    const juce::String& label,
    std::function<void (juce::AudioBuffer<float>&, juce::Range<int>)> op)
{
    if (_buffer == nullptr || _num_samples <= 0)
    {
        RefreshInfo (U (u8"没有可编辑的音频数据"));
        return;
    }

    const auto range = GetEffectiveRange();
    PushUndo (range);

    // ★ 克隆 -> 改克隆 -> 提交。
    // 绝不原地改已经提交给引擎的那一份：音频线程正通过播放快照读它。
    auto working = std::make_shared<juce::AudioBuffer<float>> (_num_channels, _num_samples);
    for (int ch = 0; ch < _num_channels; ++ch)
        working->copyFrom (ch, 0, *_buffer, ch, 0, _num_samples);

    op (*working, range);

    _buffer = std::move (working);
    _engine.CommitDecodedClip (_clip_id, _buffer);
    RebuildEnvelope();
    RefreshInfo (label + U (u8" 已应用 · ") + DescribeRange (range, _sample_rate));
    repaint();
}

void AudioClipEditorWindow::EditorComponent::ApplyStretchRatio (double ratio)
{
    ratio = juce::jlimit (0.25, 4.0, ratio);
    // 第 98 轮：一次点选 = 一个可撤销步骤。
    _model.BeginUndoTransactionIfIdle ("clip stretch");

    //==========================================================================
    // 第 165 轮（用户："让音频编辑也可以变速变调"）：
    // none 的语义是"一个采样不扭"，在这种状态下拖倍率，用户想听的显然是
    // 磁带式变速变调（音高跟着变）；想要不变调就在菜单里选「变速不变调」。
    // 所以这里显式改倍率时，把 none 提升成 tape（并写进同一撤销步骤）。
    //==========================================================================
    if (_model.GetClipAudioMode (_clip_id) == "none")
        _model.SetClipAudioMode (_clip_id, "tape");

    // 倍率联动长度（模型层做）：改完片段的拍长立即变，时间线上的宽度跟着变。
    _applying_stretch = true;
    _model.SetClipStretchRatio (_clip_id, ratio);
    _applying_stretch = false;

    // 第 165 轮：3 位小数读数（用户："精确到后三位"）。
    RefreshInfo (U (u8"倍率 ") + juce::String (_model.GetClipStretchRatio (_clip_id), 3)
                 + "x（" + DescribeStretchMode() + U (u8"）"));
    RebuildEnvelope();
    SyncViewToBuffer();
    repaint();
}

//==============================================================================
// 第 165 轮：在编辑器里直接切换变速方式（不改变倍率，只改下游处理）。
//==============================================================================
void AudioClipEditorWindow::EditorComponent::SetStretchMode (const juce::String& mode)
{
    const juce::String want = (mode == "wsola") ? juce::String ("wsola") : juce::String ("tape");
    _model.BeginUndoTransactionIfIdle (U (u8"变速方式"));
    _model.SetClipAudioMode (_clip_id, want);
    RefreshInfo (want == "tape" ? U (u8"已切换：变速变调（磁带式）")
                                : U (u8"已切换：变速不变调（时间伸缩）"));
    repaint();
}

juce::String AudioClipEditorWindow::EditorComponent::DescribeStretchMode() const
{
    const juce::String mode = _model.GetClipAudioMode (_clip_id);
    if (mode == "wsola")
        return U (u8"变速不变调");
    if (mode == "tape")
        return U (u8"变速变调");
    return U (u8"不变速");
}

void AudioClipEditorWindow::EditorComponent::ShowCustomStretchDialog()
{
    const double cur = _model.GetClipStretchRatio (_clip_id);

    auto* dialog = new juce::AlertWindow (U (u8"自定义倍率"),
                                          // 第 165 轮：3 位小数。
                                          U (u8"输入播放倍率（0.250 – 4.000；1.000 = 原速）："),
                                          juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("ratio", juce::String (cur, 3));
    dialog->addButton (U (u8"确定"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (U (u8"取消"), 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::Component::SafePointer<EditorComponent> safe (this);
    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([safe, dialog] (int result)
                                             {
                                                 const double ratio =
                                                     dialog->getTextEditorContents ("ratio")
                                                         .getDoubleValue();
                                                 delete dialog;
                                                 if (result != 1 || safe.getComponent() == nullptr)
                                                     return;
                                                 safe->ApplyStretchRatio (ratio);
                                             });
    dialog->enterModalState (true, callback, false);
}

void AudioClipEditorWindow::EditorComponent::ShowCustomGainDialog()
{
    auto* dialog = new juce::AlertWindow (U (u8"自定义增益"),
                                          U (u8"输入要施加的 dB（正 = 变响，负 = 变轻）："),
                                          juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor ("db", "0.0");
    dialog->addButton (u8"确定", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton (u8"取消", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    // 弹窗是异步的：用 SafePointer，窗口可能在等输入时被关掉。
    juce::Component::SafePointer<EditorComponent> safe (this);
    juce::ModalComponentManager::Callback* callback =
        juce::ModalCallbackFunction::create ([safe, dialog] (int result)
                                             {
                                                 if (result == 1 && safe.getComponent() != nullptr)
                                                 {
                                                     const double db =
                                                         dialog->getTextEditorContents ("db")
                                                             .getDoubleValue();
                                                     safe->ApplyOp (U (u8"自定义增益"),
                                                                    [db] (auto& b, auto r)
                                                                    { audioclipops::ApplyGainDb (b, r, db); });
                                                 }
                                                 delete dialog;
                                             });
    dialog->enterModalState (true, callback, false);
}

void AudioClipEditorWindow::EditorComponent::SplitAtSelectionStart()
{
    const auto clip = _model.GetClip (_clip_id);
    if (! clip.isValid() || ! _model.IsAudioClip (_clip_id))
        return;

    //==========================================================================
    // 第 55 轮（用户报告"音频分割根本没有起作用"——**切点算错了**）：
    //
    // 旧公式 `src_beats = cut_sample / samples_per_beat` 隐含了一个前提：
    //   **buffer 的长度 == 片段在时间上的长度**。
    // 前提不成立时切点就整体错位 —— 例如探针实测：片段 8 拍（需 176400 采样 @120BPM）
    // 但文件只有 2 秒（88200 采样），旧公式把"buffer 中点"算成第 2 拍，
    // 于是一切两半变成 0..2 / 2..8，而用户看到的波形中点在**第 4 拍**。
    //
    // 正确做法：波形显示的是"used 区间"（片段在时间轴上实际播放的那一段），
    // 它**映射**到片段的 [0, length_beats]。所以切点应按**比例**换算：
    //     相对拍 = (cut_sample - used.start) / (used.end - used.start) * length_beats
    // 这样无论文件比片段长还是短，切点都落在用户鼠标指着的位置。
    //==========================================================================
    const double length_beats = (double) clip.getProperty (kPropClipLengthBeats, 0.0);

    // 切点 = 选区起点；没有选区就取"片段实际使用段"的中点（并如实说明）。
    const bool has_selection = _selection.getLength() > 0;
    const auto used = GetClipUsedRange();
    const int cut_sample = has_selection ? _selection.getStart()
                                              : (used.getStart() + used.getEnd()) / 2;

    const double used_span = (double) juce::jmax (1, used.getEnd() - used.getStart());
    const double ratio = juce::jlimit (0.0, 1.0,
                                       ((double) cut_sample - (double) used.getStart()) / used_span);
    const double cut_beat = (double) clip.getProperty (kPropClipStartBeat, 0.0)
                            + ratio * length_beats;

    const int new_id = _model.SplitAudioClip (_clip_id, cut_beat);
    if (new_id <= 0)
    {
        // 第 55 轮：失败要**说得清、看得见**。旧版只在底部状态栏写一行小字，
        // 用户很容易当成"按钮没反应"。
        RefreshInfo (U (u8"切开失败：切点必须落在片段内部，且两侧各留 ≥0.25 拍"
                     u8"（先把选区挪进片段中段再试）"));
        juce::AlertWindow::showMessageBoxAsync (
            juce::MessageBoxIconType::WarningIcon, U (u8"无法切开"),
            juce::String (U (u8"切点落在了片段外面或太靠近两端。\n\n"))
                + juce::String (U (u8"片段：")) + juce::String (length_beats, 2)
                + juce::String (U (u8" 拍\n算出的切点：")) + juce::String (cut_beat, 2)
                + juce::String (U (u8" 拍\n\n请先在波形上拖出一段选区（选区起点就是切口），"
                                u8"再点「在选区起点切开」。")));
        return;
    }

    RefreshInfo (juce::String (U (u8"已切开：右半段是新片段 #")) + juce::String (new_id)
                 + (has_selection ? juce::String() : juce::String (U (u8"（无选区，按中点切）")))
                 + U (u8" · 本窗口继续编辑左半段"));
    SyncViewToBuffer();
    repaint();
}

// 第 56 轮：受选区影响的按钮（淡入/淡出/增益/静音/反相/去直流/归一化…）。
juce::TextButton& AudioClipEditorWindow::EditorComponent::AddRangeButton (
    int row, const juce::String& base_text, std::function<void()> action)
{
    auto& button = AddButton (row, base_text, std::move (action));
    _range_buttons.emplace_back (&button, base_text);
    return button;
}

// 把"作用范围"写进按钮文案。没选区 = 整段（这正是用户误以为"只影响选区"的地方）。
void AudioClipEditorWindow::EditorComponent::UpdateRangeButtonLabels()
{
    const bool has_sel = _selection.getLength() > 0;
    const juce::String suffix = has_sel ? juce::String (U (u8" · 选区"))
                                        : juce::String (U (u8" · 整段"));
    for (auto& entry : _range_buttons)
    {
        if (entry.first == nullptr)
            continue;
        entry.first->setButtonText (entry.second + suffix);
        entry.first->setTooltip (has_sel
            ? juce::String (U (u8"只作用于当前选区（")) + DescribeRange (_selection, _sample_rate)
                  + juce::String (U (u8"）"))
            : juce::String (U (u8"当前没有选区 → 作用于**整段**。"
                                 u8"在波形上拖出一段选区就只改那一段。")));
    }
}

void AudioClipEditorWindow::EditorComponent::SetSelection (int a, int b)
{
    if (a > b)
        std::swap (a, b);
    // 第 106 轮：选区只能落在本片段的窗口内。
    a = juce::jlimit (_win_start, _win_start + _win_len, a);
    b = juce::jlimit (_win_start, _win_start + _win_len, b);
    _selection = (b - a) > 1 ? juce::Range<int> (a, b) : juce::Range<int>();
    RefreshInfo();
    repaint();
    UpdateRangeButtonLabels();   // 第 56 轮：作用范围随选区实时反映在按钮上
}

//==============================================================================
// 第 84 轮⑦：试听（空格 / 标题行按钮）
//==============================================================================
void AudioClipEditorWindow::EditorComponent::ToggleAudition()
{
    if (_auditioning)
        StopClipAudition();
    else
        StartClipAudition();
}

void AudioClipEditorWindow::EditorComponent::StartClipAudition()
{
    const auto clip = _model.GetClip (_clip_id);
    if (! clip.isValid())
    {
        RefreshInfo (U (u8"片段已不存在，无法试听"));
        return;
    }

    const int track_id = _model.GetTrackOfClip (_clip_id);
    if (track_id <= 0)
    {
        RefreshInfo (U (u8"找不到片段所属的轨道，无法试听"));
        return;
    }

    const double clip_start = (double) clip.getProperty (kPropClipStartBeat, 0.0);
    const double length_beats = juce::jmax (0.25, (double) clip.getProperty (kPropClipLengthBeats, 0.25));

    // 起点（片段内的拍）：
    //   ① 有选区 -> 选区起点（采样按"实际使用段 -> 片段长度"的比例换成拍，与切开同一套换算）；
    //   ② 没选区 -> 播放头在片段范围内就沿用（"继续听"），否则片段头。
    double from_beat = 0.0;
    if (_selection.getLength() > 0 && _num_samples > 0)
    {
        const auto used = GetClipUsedRange();
        const double span = (double) juce::jmax (1, used.getEnd() - used.getStart());
        const double ratio = juce::jlimit (0.0, 1.0,
                                           ((double) _selection.getStart() - (double) used.getStart())
                                               / span);
        from_beat = ratio * length_beats;
    }
    else
    {
        const double playhead = _engine.GetPlayheadBeats();
        if (playhead > clip_start && playhead < clip_start + length_beats)
            from_beat = playhead - clip_start;
    }

    // 先收掉上一次（连按不叠加）：模型停止会让引擎同时清掉焦点片段/焦点循环。
    _model.SetPlaying (false);
    _engine.PlaySegment (track_id, _clip_id);        // 焦点 = 本片段（只播它，循环）
    _engine.SetPlayheadBeats (clip_start + from_beat);   // 从选区起点开始
    _engine.SetPlaying (true);

    _auditioning = true;
    UpdateAuditionUi();
    RefreshInfo (U (u8"试听中：从 ") + juce::String (from_beat, 2) + U (u8" 拍开始（空格暂停）"));
}

void AudioClipEditorWindow::EditorComponent::StopClipAudition()
{
    if (! _auditioning)
        return;

    _auditioning = false;
    _engine.SetPlaying (false);   // 播放头停在原处 = 暂停（再按空格会从选区起点重来）
    UpdateAuditionUi();
    RefreshInfo (U (u8"试听已暂停"));
}

void AudioClipEditorWindow::EditorComponent::UpdateAuditionUi()
{
    _audition_button.setButtonText (_auditioning ? U (u8"■ 停止") : U (u8"▶ 试听"));
    _audition_button.setColour (juce::TextButton::buttonColourId,
                               _auditioning ? august::ui::Theme::Current().warning : august::ui::Theme::Current().control_bg);

    if (! _auditioning)
    {
        _audition_label.setText ({}, juce::dontSendNotification);
        return;
    }

    // 当前位置 = 引擎播放头相对片段头的秒数（BPM 变了也跟着对）。
    const auto clip = _model.GetClip (_clip_id);
    const double clip_start = clip.isValid() ? (double) clip.getProperty (kPropClipStartBeat, 0.0) : 0.0;
    const double bpm = juce::jmax (1.0, _model.GetBpm());
    const double pos_s = juce::jmax (0.0, (_engine.GetPlayheadBeats() - clip_start) * 60.0 / bpm);
    _audition_label.setText (U (u8"播放中 ") + juce::String (pos_s, 2) + U (u8" s"),
                             juce::dontSendNotification);
}

void AudioClipEditorWindow::EditorComponent::timerCallback()
{
    if (! _auditioning)
        return;

    // 播放在别处被停掉（主窗口的播放键 / 走带结束）：把按钮弹回去，别留假状态。
    if (! _engine.IsPlaying())
    {
        _auditioning = false;
        UpdateAuditionUi();
        return;
    }
    UpdateAuditionUi();
}

//==============================================================================
bool AudioClipEditorWindow::EditorComponent::keyPressed (const juce::KeyPress& key)
{
    // 第 84 轮⑦（键盘闸门，同第 39/80 轮的写法）：焦点链上有文本框时不抢空格 ——
    // 否则用户在输入框里打空格会变成"开始/停止试听"。
    for (auto* focused = juce::Component::getCurrentlyFocusedComponent(); focused != nullptr;
         focused = focused->getParentComponent())
        if (dynamic_cast<juce::TextEditor*> (focused) != nullptr)
            return false;

    if (key == juce::KeyPress::spaceKey)
    {
        // 第 175 轮：主走带/试听在响时，空格先暂停。
        if (august::ui::TryConsumeSpaceForPlaybackStop())
            return true;
        ToggleAudition();
        return true;
    }
    return false;
}

//==============================================================================
void AudioClipEditorWindow::EditorComponent::RefreshInfo (const juce::String& message)
{
    juce::StringArray lines;

    if (message.isNotEmpty())
        lines.add (message);

    if (_buffer == nullptr || _num_samples <= 0)
    {
        lines.add (U (u8"⚠ 没有可编辑的音频数据（文件可能未加载或已丢失）"));
    }
    else
    {
        const auto effective = GetEffectiveRange();
        float peak = 0.0f;
        float rms = 0.0f;
        audioclipops::Measure (*_buffer, effective, peak, rms);

        const bool has_selection = _selection.getLength() > 0;
        lines.add (juce::String (U (u8"作用范围：")) + (has_selection ? DescribeRange (_selection, _sample_rate)
                                                                 : juce::String (U (u8"整段")))
                   + U (u8"   ·   峰值 ") + juce::String (juce::Decibels::gainToDecibels (peak, -100.0f), 1)
                   + U (u8" dBFS / RMS ") + juce::String (juce::Decibels::gainToDecibels (rms, -100.0f), 1)
                   + U (u8" dBFS"));
        lines.add (U (u8"本片段范围：") + FormatSeconds (_win_len / _sample_rate)
                   + U (u8"   ·   撤销可用 ") + juce::String ((int) _undo_stack.size()) + U (u8" 步")
                   + U (u8"   ·   滚轮缩放 / 按住中键或 Shift 拖动平移 / 左键拖拽框选"));
        // 非破坏式属性提醒（第 31 轮的老功能，与这里的破坏式编辑叠加）。
        juce::StringArray props;
        if (std::abs (_model.GetClipGain (_clip_id) - 1.0) > 1.0e-6)
            props.add (U (u8"增益 ") + ProjectModel::GainToDbText (_model.GetClipGain (_clip_id)));
        if (_model.GetClipPolarityInvert (_clip_id))
            props.add (U (u8"相位反转"));
        // 第 141 轮：倍速也列出来（自定义倍率看不到菜单勾选，必须有个读数）。
        // 第 165 轮：3 位小数 + 变速方式（用户要"精确到后三位"，也要看得出会不会变调）。
        // 模式不是 none 时也显示（哪怕倍率=1）—— 否则切了"变速变调"却没有任何提示。
        if (std::abs (_model.GetClipStretchRatio (_clip_id) - 1.0) > 1.0e-6
            || _model.GetClipAudioMode (_clip_id) != "none")
            props.add (U (u8"倍率 ") + juce::String (_model.GetClipStretchRatio (_clip_id), 3)
                       + "x（" + DescribeStretchMode() + U (u8"）"));
        if (_model.GetClipFadeInBeats (_clip_id) > 0.0)
            props.add (U (u8"淡入 ") + juce::String (_model.GetClipFadeInBeats (_clip_id), 2) + U (u8" 拍"));
        if (_model.GetClipFadeOutBeats (_clip_id) > 0.0)
            props.add (U (u8"淡出 ") + juce::String (_model.GetClipFadeOutBeats (_clip_id), 2) + U (u8" 拍"));
        if (! props.isEmpty())
            lines.add (U (u8"片段属性（非破坏式，叠加生效）：") + props.joinIntoString (U (u8" · ")));
    }

    _info_label.setText (lines.joinIntoString ("\n"), juce::dontSendNotification);
}

//==============================================================================
void AudioClipEditorWindow::EditorComponent::paint (juce::Graphics& g)
{
    august::ui::Theme::FillBackground (*this, g, getLocalBounds().toFloat(),
                                    august::ui::Theme::Current().panel_bg);

    auto wave = _wave_area;
    if (wave.isEmpty())
        return;

    g.setColour (august::ui::Theme::Current().canvas_bg);
    g.fillRect (wave);

    if (_buffer == nullptr || _num_samples <= 0)
    {
        g.setColour (august::ui::Theme::Current().dim_text);
        g.setFont (august::ui::UiFontOptions (14.0f));
        g.drawFittedText (U (u8"这段音频没有可编辑的数据。\n"
                          u8"（文件缺失或未解码；可先在时间线里右键该片段 → 重新选择文件）"),
                          wave, juce::Justification::centred, 3);
        return;
    }

    constexpr int kRulerHeight = 18;
    auto ruler = wave.removeFromTop (kRulerHeight);
    auto body = wave;

    // ---- 时间标尺（秒，自适应步长）----
    g.setColour (august::ui::Theme::Current().panel_bg);
    g.fillRect (ruler);
    const double visible_seconds = body.getWidth() * _samples_per_pixel / _sample_rate;
    const double rough_step = juce::jmax (0.001, visible_seconds / 10.0);
    double step = 0.001;
    while (step < rough_step)
        step *= (step < 0.01 ? 2.0 : (step < 0.1 ? 2.0 : (step < 1.0 ? 2.0 : 5.0)));
    g.setFont (august::ui::UiFontOptions (10.0f));
    // 第 106 轮：标尺 0s = **本片段窗口**的起点（不是源文件开头）。
    for (double t = 0.0; t * _sample_rate <= (double) _win_len; t += step)
    {
        const double x = SampleToX (_win_start + (int) std::llround (t * _sample_rate));
        if (x < ruler.getX() - 40.0 || x > ruler.getRight() + 40.0)
            continue;
        g.setColour (august::ui::Theme::Current().grid_line);
        g.fillRect ((float) x, (float) ruler.getBottom() - 5.0f, 1.0f, 5.0f);
        g.setColour (august::ui::Theme::Current().dim_text);
        g.drawText (juce::String (t, t < 1.0 ? 3 : 2) + "s",
                    juce::Rectangle<float> ((float) x + 2.0f, (float) ruler.getY(),
                                            60.0f, (float) ruler.getHeight()),
                    juce::Justification::centredLeft);
    }

    // 第 106 轮：视图本身就是"本片段用到的那一段"，不再需要"窗口外压暗"。
    const auto used = GetClipUsedRange();   // 只用于下面的淡入淡出斜坡
    const float body_top = (float) body.getY();
    const float body_h = (float) body.getHeight();

    // ---- 波形（每屏幕列取缓存包络的 min/max）----
    const float mid_y = body_top + body_h * 0.5f;
    const float half_h = juce::jmax (1.0f, body_h * 0.5f - 2.0f);
    const int columns = (int) _env_mins.size();
    // 第 144 轮：波形色与时间线里的片段波形共用同一槽位（以前这里是绿、时间线是浅灰）。
    g.setColour (august::ui::Theme::Current().clip_wave);
    for (int px = body.getX(); px < body.getRight(); ++px)
    {
        const int s0 = XToSample (px);
        const int s1 = XToSample (px + 1);
        if (s1 <= _win_start || s0 >= _win_start + _win_len || columns <= 0 || _win_len <= 0)
            continue;
        // 第 106 轮：包络只覆盖窗口，列号按**窗口内偏移**算。
        const juce::int64 rel0 = (juce::int64) juce::jmax (0, s0 - _win_start);
        const juce::int64 rel1 = (juce::int64) juce::jmax (1, s1 - _win_start);
        const int c0 = juce::jlimit (0, columns - 1,
                                     (int) (rel0 * columns / (juce::int64) _win_len));
        const int c1 = juce::jlimit (c0 + 1, columns,
                                     (int) (rel1 * columns / (juce::int64) _win_len));
        float lo = 0.0f;
        float hi = 0.0f;
        for (int c = c0; c < c1; ++c)
        {
            lo = juce::jmin (lo, _env_mins[(size_t) c]);
            hi = juce::jmax (hi, _env_maxs[(size_t) c]);
        }
        const float y0 = mid_y - juce::jlimit (-1.0f, 1.0f, hi) * half_h;
        const float y1 = mid_y - juce::jlimit (-1.0f, 1.0f, lo) * half_h;
        g.fillRect ((float) px, y0, 1.0f, juce::jmax (1.0f, y1 - y0));
    }

    // 中线。
    g.setColour (august::ui::Theme::Current().grid_line);
    g.fillRect ((float) body.getX(), mid_y, (float) body.getWidth(), 1.0f);

    // ---- 选区高亮（第 80 轮：挪到波形**之后**画）----
    // 原来画在波形之前，而波形是不透明的实心绿，于是"选中了"和"没选中"肉眼几乎分不出
    //（用户本来就报"选不中"，再看不见选区只会更以为功能坏了）。
    // 现在改成半透明叠色 + 两条亮边界线，盖在波形上也一眼看得见。
    if (_selection.getLength() > 0)
    {
        const float x0 = (float) SampleToX (_selection.getStart());
        const float x1 = (float) SampleToX (_selection.getEnd());
        const auto accent = august::ui::Theme::Current().accent;
        g.setColour (accent.withAlpha (0.28f));
        g.fillRect (x0, body_top, juce::jmax (1.0f, x1 - x0), body_h);
        g.setColour (accent);
        g.fillRect (x0, body_top, 1.0f, body_h);
        g.fillRect (x1 - 1.0f, body_top, 1.0f, body_h);
    }

    // ---- 淡入/淡出斜坡（非破坏式属性，只做提示）----
    {
        const double bpm = juce::jmax (1.0, _model.GetBpm());
        const double samples_per_beat = _sample_rate * 60.0 / bpm;
        const double fade_in = _model.GetClipFadeInBeats (_clip_id) * samples_per_beat;
        const double fade_out = _model.GetClipFadeOutBeats (_clip_id) * samples_per_beat;
        g.setColour (august::ui::Theme::Current().warning.withAlpha (0.75f));
        if (fade_in > 0.5)
        {
            const float x0 = (float) SampleToX (used.getStart());
            const float x1 = (float) SampleToX (used.getStart() + (int) fade_in);
            g.drawLine (x0, (float) body.getBottom(), x1, body_top, 2.0f);
        }
        if (fade_out > 0.5)
        {
            const float x0 = (float) SampleToX (used.getEnd() - (int) fade_out);
            const float x1 = (float) SampleToX (used.getEnd());
            g.drawLine (x0, body_top, x1, (float) body.getBottom(), 2.0f);
        }
    }

    // 边框。
    g.setColour (august::ui::Theme::Current().grid_line);
    g.drawRect (_wave_area);
}

//==============================================================================
void AudioClipEditorWindow::EditorComponent::mouseDown (const juce::MouseEvent& event)
{
    if (! _wave_area.contains (event.getPosition()) || _buffer == nullptr)
        return;

    // 中键 / Shift+左键 = 平移视图；左键 = 框选。
    if (event.mods.isMiddleButtonDown() || event.mods.isShiftDown())
    {
        _panning = true;
        _pan_start_x = event.x;
        _pan_start_view = _view_start_sample;
        return;
    }

    _dragging_selection = true;
    _drag_anchor_sample = juce::jlimit (0, _num_samples, XToSample (event.position.x));
    SetSelection (_drag_anchor_sample, _drag_anchor_sample);
}

void AudioClipEditorWindow::EditorComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (_panning)
    {
        const int width = juce::jmax (1, _wave_area.getWidth());
        const double max_start = juce::jmax (0.0, (double) _num_samples - width * _samples_per_pixel);
        _view_start_sample = juce::jlimit (0.0, max_start,
                                           _pan_start_view
                                               - (event.x - _pan_start_x) * _samples_per_pixel);
        repaint();
        return;
    }

    if (_dragging_selection)
        SetSelection (_drag_anchor_sample, XToSample (event.position.x));
}

void AudioClipEditorWindow::EditorComponent::mouseUp (const juce::MouseEvent&)
{
    _dragging_selection = false;
    _panning = false;
}

//==============================================================================
// 第 80 轮：测试入口 —— 与 mouseDown/mouseDrag 完全相同的换算路径
// （按下 = 锚点，拖到 x1 = 另一端），用来把"拖不出选区"这个 bug 钉成回归。
//==============================================================================
void AudioClipEditorWindow::EditorComponent::TestSelectByPixels (int x0, int x1)
{
    _drag_anchor_sample = juce::jlimit (0, _num_samples, XToSample ((double) x0));
    SetSelection (_drag_anchor_sample, XToSample ((double) x1));
}

void AudioClipEditorWindow::TestDragSelection (int x0, int x1)
{
    if (auto* editor = dynamic_cast<EditorComponent*> (getContentComponent()))
        editor->TestSelectByPixels (x0, x1);
}

double AudioClipEditorWindow::TestGetSamplesPerPixel() const
{
    if (auto* editor = dynamic_cast<EditorComponent*> (getContentComponent()))
        return editor->TestSamplesPerPixel();
    return 0.0;
}

int AudioClipEditorWindow::TestGetSelectionStart() const
{
    if (auto* editor = dynamic_cast<EditorComponent*> (getContentComponent()))
        return editor->TestSelection().getStart();
    return -1;
}

juce::String AudioClipEditorWindow::DebugWindowInfo() const
{
    if (auto* content = dynamic_cast<EditorComponent*> (getContentComponent()))
        return content->DebugWindowInfo();
    return "<no content>";
}

void AudioClipEditorWindow::TestHorizontalWheel (float delta_x)
{
    if (auto* content = dynamic_cast<EditorComponent*> (getContentComponent()))
        content->TestHorizontalWheel (delta_x);
}

int AudioClipEditorWindow::TestGetSelectionEnd() const
{
    if (auto* editor = dynamic_cast<EditorComponent*> (getContentComponent()))
        return editor->TestSelection().getEnd();
    return -1;
}

void AudioClipEditorWindow::EditorComponent::mouseWheelMove (const juce::MouseEvent& event,
                                                            const juce::MouseWheelDetails& wheel)
{
    if (! _wave_area.contains (event.getPosition()) || _win_len <= 0)
        return;

    const int width = juce::jmax (1, _wave_area.getWidth());

    //==========================================================================
    // 第 106 轮（用户："让音频编辑界面可以用水平滚动事件横向移动"）：
    //   · 水平滚轮（deltaX）→ 横向平移；
    //   · Shift + 竖直滚轮   → 横向平移（常见笔记本/鼠标习惯）；
    //   · 其余竖直滚轮       → 缩放（原有行为）。
    //==========================================================================
    const bool pan_horizontal = std::abs (wheel.deltaX) > 0.001f
                                || (event.mods.isShiftDown() && std::abs (wheel.deltaY) > 0.001f);
    if (pan_horizontal)
    {
        const double delta_px = (std::abs (wheel.deltaX) > 0.001f ? wheel.deltaX : wheel.deltaY)
                                * (double) width;
        _view_start_sample -= delta_px * _samples_per_pixel;
        SyncViewToBuffer();
        repaint();
        return;
    }

    if (std::abs (wheel.deltaY) < 0.01f)
        return;

    const int anchor_sample = XToSample (event.position.x);
    const double factor = wheel.deltaY > 0.0f ? (1.0 / 1.6) : 1.6;
    const double fit = (double) juce::jmax (1, _win_len) / (double) width;
    _samples_per_pixel = juce::jlimit (kMinSamplesPerPixel,
                                       juce::jmax (fit, kMinSamplesPerPixel),
                                       _samples_per_pixel * factor);

    // 以鼠标位置为锚点缩放（缩放前后该点屏幕位置不变）。
    _view_start_sample = (double) anchor_sample
                         - (event.position.x - _wave_area.getX()) * _samples_per_pixel;
    SyncViewToBuffer();
    repaint();
}

//==============================================================================
void AudioClipEditorWindow::EditorComponent::valueTreePropertyChanged (
    juce::ValueTree& tree, const juce::Identifier& property)
{
    // 只关心本片段：切开/改属性/改长度都要让界面跟上。
    if (tree.getType() != juce::Identifier ("Clip"))
        return;
    if ((int) tree.getProperty (kPropClipId, -1) != _clip_id)
        return;

    ignoreUnused (property);
    //==========================================================================
    // 第 165 轮（用户："音频现在在编辑速度时，不会及时刷新"）：
    // 只改"播放方式"的属性不碰源数据 —— 不需要重建包络、更不能把视图重置回整段
    //（重置会让用户以为"刚才的缩放/选区姿势被吃了"）。只刷读数 + 重绘。
    //==========================================================================
    if (property == juce::Identifier ("stretchRatio")
        || property == juce::Identifier ("audioMode")
        || property == juce::Identifier ("followTempo")
        || property == juce::Identifier ("sourceBpm"))
    {
        RefreshInfo();
        UpdateRangeButtonLabels();
        repaint();
        return;
    }
    // 倍率联动长度触发的 lengthBeats：源窗口跟着变（片段在源文件里用到的段变短/变长），
    // 但**不要**重置缩放（reset_view=false）—— 否则用户刚调好的视图会跳回整段。
    if (_applying_stretch && property == juce::Identifier ("lengthBeats"))
    {
        RefreshWindowFromClip (false);
        RebuildEnvelope();
        SyncViewToBuffer();
        RefreshInfo();
        repaint();
        return;
    }

    // 第 106 轮：长度/源内偏移变了 -> 工作窗口跟着变（否则切开后还显示原窗口）。
    RefreshWindowFromClip (true);
    RebuildEnvelope();
    SyncViewToBuffer();
    RefreshInfo();
    repaint();
}

} // namespace august
