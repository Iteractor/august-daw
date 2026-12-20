#pragma once

#include <JuceHeader.h>

#include <map>

namespace august {

//==============================================================================
// 第 39 轮（用户要求）：**电脑字母键盘当钢琴键盘**。
//
// 键位（用户给定的完整方案）：
//   · 中排白键：A S D F G H J K L ; '  → C4 D4 E4 F4 G4 A4 B4 C5 D5 E5 F5（MIDI 60..77）
//   · 上排黑键：W E T Y U O P [ ]      → C#4 D#4 F#4 G#4 A#4 C#5 D#5 F#5 G#5
//   · 下排低八度：Z X C V B N M        → C3 D3 E3 F3 G3 A3 B3（MIDI 48..59）
//   · F1 降八度 / F2 升八度（切换八度前先把当前按下的音全部 NoteOff）
//   · Shift + 音符键 = 力度 127（重音），普通按键 = 100
//   · 回车 = 延音踏板（CC64：按下 127 / 松开 0）（第 46 轮由空格改成回车，
//     空格归还给播放/停止）
//   · 上/下箭头 = 调制轮（CC1）；左/右箭头 = 弯音（中心 0x2000，松开回中）
//   · 所有音符默认走 MIDI 通道 1；同一个键按住不放不重复 NoteOn；
//     音符编号超出 0..127 就不发（换八度换到边界时按键无效而不是发怪消息）。
//
// 本类只做「键盘按键 ↔ MIDI 消息」的**纯逻辑**（不碰 UI、不碰音频线程），
// 便于单元测试；UI 侧（MainComponent）定时轮询物理按键状态后把按键喂进来。
//==============================================================================
class KeyboardPiano
{
public:
    static constexpr int kBaseNote = 60;              // 基准音 C4（MIDI 60）
    static constexpr int kDefaultVelocity = 100;      // 普通按键力度
    static constexpr int kAccentVelocity = 127;       // Shift 重音
    static constexpr int kChannel = 1;                // 所有音符默认通道 1
    static constexpr int kPitchBendCentre = 0x2000;   // 弯音中心 8192
    static constexpr int kPitchBendStep = 512;        // 每次按箭头的弯音量
    static constexpr int kModWheelStep = 8;           // 每次按箭头的调制量
    // 可换的八度范围：范围给得比"安全区"宽 —— 最低/最高八度里越界的键按约定
    // **不发消息**（用户要求："音符编号如果超出 0 到 127 的范围，就不发送"）。
    static constexpr int kMinOctaveShift = -6;
    static constexpr int kMaxOctaveShift = 5;

    // ---- 键位查询（静态；供测试与 UI 提示）----------------------------------
    // 返回相对基准音的**半音偏移**；不在映射里返回 INT_MIN。
    static int SemitoneOffsetForKey (int key_code) noexcept;
    static bool IsNoteKey (int key_code) noexcept
    {
        return SemitoneOffsetForKey (key_code) != kNotMapped;
    }
    // 本模块要"吃掉"的键：音符键 / F1 / F2 / 空格 / 四个箭头。
    static bool IsHandledKey (int key_code) noexcept;

    static constexpr int kNotMapped = -1000000;

    // ---- 按键（返回 true = 已处理）------------------------------------------
    bool KeyDown (int key_code, bool shift_down, juce::MidiBuffer& out);
    bool KeyUp (int key_code, juce::MidiBuffer& out);
    bool OctaveKeyDown (int key_code, juce::MidiBuffer& out);   // F1 / F2
    bool SustainKeyDown (juce::MidiBuffer& out);                // 回车按下（第 46 轮）
    bool SustainKeyUp (juce::MidiBuffer& out);                  // 回车松开（第 46 轮）
    bool PitchBendKeyDown (int key_code, juce::MidiBuffer& out); // ← / →
    bool PitchBendKeyUp (juce::MidiBuffer& out);                 // 松开回中
    bool ModWheelKeyDown (int key_code, juce::MidiBuffer& out);  // ↑ / ↓

    // 关窗 / 失焦 / 关掉键盘弹奏时：把按下的音全部关掉，并让延音、弯音复位。
    void ReleaseAll (juce::MidiBuffer& out);

    // ---- 状态（供 UI 显示）--------------------------------------------------
    int GetOctaveShift() const noexcept { return _octave_shift; }
    int GetBaseNote() const noexcept { return kBaseNote + 12 * _octave_shift; }
    int GetModWheel() const noexcept { return _mod_wheel; }
    int GetPitchBend() const noexcept { return _pitch_bend; }
    bool IsSustainDown() const noexcept { return _sustain_down; }
    int GetHeldKeyCount() const noexcept { return (int) _held.size(); }
    // 当前基准音的音名（如 "C4" / "C3"）——给 UI 显示八度。
    juce::String GetBaseNoteName() const;

private:
    // 按键 → 已发出的音符编号（同一个键按住不放不重复 NoteOn）。
    std::map<int, int> _held;
    int _octave_shift = 0;                       // 相对 C4 的八度偏移
    int _mod_wheel = 0;                          // CC1（0..127）
    int _pitch_bend = kPitchBendCentre;          // 弯音（0..16383）
    bool _sustain_down = false;                  // CC64
};

} // namespace august
