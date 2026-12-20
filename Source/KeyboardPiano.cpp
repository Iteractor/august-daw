#include "KeyboardPiano.h"

namespace august {

//==============================================================================
// 键位表（用户给定方案；key_code 大小写都接受，因为不同平台/输入法的
// KeyPress::getKeyCode() 可能给出大写或小写）。
//
//   中排白键（基准八度）   上排黑键（基准八度）
//   A S D F G H J K L ; '   W E T Y U O P [ ]
//   0 2 4 5 7 9 11 12 14 16 17   1 3 6 8 10 13 15 18 20
//
//   下排低八度（比基准低一个八度）
//   Z X C V B N M
//   -12 -10 -8 -7 -5 -3 -1
//==============================================================================
int KeyboardPiano::SemitoneOffsetForKey (int key_code) noexcept
{
    if (key_code <= 0)
        return kNotMapped;

    const auto upper = (int) juce::CharacterFunctions::toUpperCase ((juce_wchar) key_code);
    switch (upper)
    {
        // 中排白键
        case 'A': return 0;
        case 'S': return 2;
        case 'D': return 4;
        case 'F': return 5;
        case 'G': return 7;
        case 'H': return 9;
        case 'J': return 11;
        case 'K': return 12;
        case 'L': return 14;
        case ';': return 16;
        case '\'': return 17;
        // 上排黑键
        case 'W': return 1;
        case 'E': return 3;
        case 'T': return 6;
        case 'Y': return 8;
        case 'U': return 10;
        case 'O': return 13;
        case 'P': return 15;
        case '[': return 18;
        case ']': return 20;
        // 下排低八度白键
        case 'Z': return -12;
        case 'X': return -10;
        case 'C': return -8;
        case 'V': return -7;
        case 'B': return -5;
        case 'N': return -3;
        case 'M': return -1;
        default: return kNotMapped;
    }
}

bool KeyboardPiano::IsHandledKey (int key_code) noexcept
{
    if (IsNoteKey (key_code))
        return true;
    return key_code == juce::KeyPress::F1Key
           || key_code == juce::KeyPress::F2Key
           || key_code == juce::KeyPress::returnKey   // 第 46 轮：延音踏板 = 回车
           // 注意：**空格不在列表里** —— 它要留给主界面的播放/停止。
           || key_code == juce::KeyPress::upKey
           || key_code == juce::KeyPress::downKey
           || key_code == juce::KeyPress::leftKey
           || key_code == juce::KeyPress::rightKey;
}

juce::String KeyboardPiano::GetBaseNoteName() const
{
    // 最后一个参数 = "中央 C 算作第几八度"：取 4 → MIDI 60 显示为 "C4"、
    // 72 显示为 "C5"（与用户给的说法一致；JUCE 默认的 3 会把 60 叫成 C3）。
    return juce::MidiMessage::getMidiNoteName (GetBaseNote(), true, true, 4);
}

//==============================================================================
bool KeyboardPiano::KeyDown (int key_code, bool shift_down, juce::MidiBuffer& out)
{
    const int offset = SemitoneOffsetForKey (key_code);
    if (offset == kNotMapped)
        return false;

    // 同一个键按住不放（系统会重复投递 keyDown）：不重复触发 NoteOn。
    if (_held.find (key_code) != _held.end())
        return true;

    const int note = GetBaseNote() + offset;
    if (note < 0 || note > 127)
        return true;   // 越界：按约定不发（换八度到边界时会走到这里）

    const int velocity = shift_down ? kAccentVelocity : kDefaultVelocity;
    out.addEvent (juce::MidiMessage::noteOn (kChannel, note, (juce::uint8) velocity), 0);
    _held[key_code] = note;
    return true;
}

bool KeyboardPiano::KeyUp (int key_code, juce::MidiBuffer& out)
{
    const auto it = _held.find (key_code);
    if (it == _held.end())
        return IsNoteKey (key_code) ? true : false;

    out.addEvent (juce::MidiMessage::noteOff (kChannel, it->second), 0);
    _held.erase (it);
    return true;
}

bool KeyboardPiano::OctaveKeyDown (int key_code, juce::MidiBuffer& out)
{
    int delta = 0;
    if (key_code == juce::KeyPress::F1Key)
        delta = -1;
    else if (key_code == juce::KeyPress::F2Key)
        delta = 1;
    else
        return false;

    // 切换八度前：先把当前按下的音全部关掉（避免"换了八度旧音还挂着"）。
    ReleaseAll (out);

    _octave_shift = juce::jlimit (kMinOctaveShift, kMaxOctaveShift, _octave_shift + delta);
    return true;
}

bool KeyboardPiano::SustainKeyDown (juce::MidiBuffer& out)
{
    if (_sustain_down)
        return true;
    _sustain_down = true;
    out.addEvent (juce::MidiMessage::controllerEvent (kChannel, 64, 127), 0);
    return true;
}

bool KeyboardPiano::SustainKeyUp (juce::MidiBuffer& out)
{
    if (! _sustain_down)
        return true;
    _sustain_down = false;
    out.addEvent (juce::MidiMessage::controllerEvent (kChannel, 64, 0), 0);
    return true;
}

bool KeyboardPiano::PitchBendKeyDown (int key_code, juce::MidiBuffer& out)
{
    int delta = 0;
    if (key_code == juce::KeyPress::leftKey)
        delta = -kPitchBendStep;
    else if (key_code == juce::KeyPress::rightKey)
        delta = kPitchBendStep;
    else
        return false;

    _pitch_bend = juce::jlimit (0, 16383, _pitch_bend + delta);
    out.addEvent (juce::MidiMessage::pitchWheel (kChannel, _pitch_bend), 0);
    return true;
}

bool KeyboardPiano::PitchBendKeyUp (juce::MidiBuffer& out)
{
    // 弯音轮是"弹簧回中"：松手就回中心，避免留下一个听不出来的走音状态。
    if (_pitch_bend == kPitchBendCentre)
        return true;
    _pitch_bend = kPitchBendCentre;
    out.addEvent (juce::MidiMessage::pitchWheel (kChannel, _pitch_bend), 0);
    return true;
}

bool KeyboardPiano::ModWheelKeyDown (int key_code, juce::MidiBuffer& out)
{
    int delta = 0;
    if (key_code == juce::KeyPress::upKey)
        delta = kModWheelStep;
    else if (key_code == juce::KeyPress::downKey)
        delta = -kModWheelStep;
    else
        return false;

    const int previous = _mod_wheel;
    _mod_wheel = juce::jlimit (0, 127, _mod_wheel + delta);
    if (_mod_wheel != previous)
        out.addEvent (juce::MidiMessage::controllerEvent (kChannel, 1, _mod_wheel), 0);
    return true;
}

void KeyboardPiano::ReleaseAll (juce::MidiBuffer& out)
{
    for (const auto& entry : _held)
        out.addEvent (juce::MidiMessage::noteOff (kChannel, entry.second), 0);
    _held.clear();

    // 延音与弯音也复位（否则"退出/失焦"之后踏板或弯音还挂着）。
    if (_sustain_down)
    {
        _sustain_down = false;
        out.addEvent (juce::MidiMessage::controllerEvent (kChannel, 64, 0), 0);
    }
    if (_pitch_bend != kPitchBendCentre)
    {
        _pitch_bend = kPitchBendCentre;
        out.addEvent (juce::MidiMessage::pitchWheel (kChannel, _pitch_bend), 0);
    }
}

} // namespace august
