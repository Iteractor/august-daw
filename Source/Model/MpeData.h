#pragma once

#include <JuceHeader.h>

#include <vector>

namespace august {

//==============================================================================
// （用户："支持 MPE 数据，只是支持数据，无需支持编辑"）。
// MPE = MIDI Polyphonic Expression：每个音符可以有自己的通道，并用该通道的
// 弯音（Pitch Bend，14 位）、通道压力（Channel Pressure）、CC（默认 CC74 音色）
// 做逐音符表情。这里只做数据层：导入的 MPE 原样存进片段、播放时按拍发给插件、
// 导出 MIDI 时原样写回；不提供 MPE 编辑界面。
// 数据挂在片段属性 `mpeEvents` 上（紧凑字符串，空 = 没有 MPE 数据），
// 时间单位为拍（片段内相对拍）；音符自己的通道存在音符属性 `channel`。
//==============================================================================
enum class MpeEventType : int
{
    pitch_bend = 0,        // data 未用，value 0..16383（8192 = 中心）
    channel_pressure = 1,  // data 未用，value 0..127
    controller = 2,        // data = CC 号，value 0..127（MPE 音色默认 CC74）
    poly_aftertouch = 3    // data = 音高，value 0..127
};

struct MpeEvent
{
    double beat = 0.0;
    int channel = 1;
    MpeEventType type = MpeEventType::controller;
    int data = 0;
    int value = 0;
};

inline juce::String SerializeMpeEvents (const std::vector<MpeEvent>& events)
{
    juce::String out;
    for (const auto& e : events)
    {
        out += juce::String::formatted ("%.6f:%d:%d:%d:%d;",
                                        e.beat,
                                        juce::jlimit (1, 16, e.channel),
                                        juce::jlimit (0, 3, (int) e.type),
                                        juce::jlimit (0, 127, e.data),
                                        juce::jlimit (0, 16383, e.value));
    }
    return out;
}

inline std::vector<MpeEvent> ParseMpeEvents (const juce::String& text)
{
    std::vector<MpeEvent> events;
    if (text.isEmpty())
        return events;
    for (const auto& token : juce::StringArray::fromTokens (text, ";", ""))
    {
        if (token.isEmpty())
            continue;
        const auto parts = juce::StringArray::fromTokens (token, ":", "");
        if (parts.size() != 5)
            continue;
        MpeEvent e;
        e.beat = parts[0].getDoubleValue();
        e.channel = juce::jlimit (1, 16, parts[1].getIntValue());
        e.type = (MpeEventType) juce::jlimit (0, 3, parts[2].getIntValue());
        e.data = juce::jlimit (0, 127, parts[3].getIntValue());
        e.value = juce::jlimit (0, 16383, parts[4].getIntValue());
        if (! std::isfinite (e.beat))
            continue;
        events.push_back (e);
    }
    return events;
}

inline juce::MidiMessage MakeMpeMidiMessage (const MpeEvent& e)
{
    switch (e.type)
    {
        case MpeEventType::pitch_bend:
            return juce::MidiMessage::pitchWheel (e.channel, juce::jlimit (0, 16383, e.value));
        case MpeEventType::channel_pressure:
            return juce::MidiMessage::channelPressureChange (
                e.channel, juce::jlimit (0, 127, e.value));
        case MpeEventType::controller:
            return juce::MidiMessage::controllerEvent (
                e.channel, juce::jlimit (0, 127, e.data), juce::jlimit (0, 127, e.value));
        case MpeEventType::poly_aftertouch:
            return juce::MidiMessage::aftertouchChange (
                e.channel, juce::jlimit (0, 127, e.data), juce::jlimit (0, 127, e.value));
    }
    return {};
}

} // namespace august
