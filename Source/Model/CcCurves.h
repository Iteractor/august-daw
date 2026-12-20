#pragma once

//==============================================================================
// 第 126 轮（用户："让 pan/express 等 CC 参数的改变变成唯一的曲线，可以在每个
// 横向网格上设置关键点并可以设置缓动模式（多个 CC 分开），让我可以自定义 CC"）。
//
// 一条 CC 曲线 = 某个 CC 号 + 一串关键点（拍位 / 0..1 值 / 缓动模式）。
// 曲线以**字符串属性**存在片段上（`ccLanes`），格式：
//     "10:0.000000=0.500000@0;2.000000=0.800000@1|11:0.000000=1.000000@0"
//   · 多条曲线用 '|' 分隔（每个 CC 一条，互不影响）；
//   · 同一条曲线内关键点用 ';' 分隔，按拍位升序；
//   · 每个点 = 拍=值@缓动。
// 用单个字符串（而不是子节点树）是为了让工程读写只多一个属性，
// 旧工程（没有这个属性）自然读成"没有曲线"，不需要迁移逻辑。
//==============================================================================

#include <JuceHeader.h>
#include <cmath>
#include <map>
#include <vector>

namespace august
{

// 缓动模式：0 = 线性，1 = 保持（前值持续到下一个点），2 = 缓入，3 = 缓出。
enum CcEaseMode
{
    kCcEaseLinear = 0,
    kCcEaseHold = 1,
    kCcEaseIn = 2,
    kCcEaseOut = 3
};

struct CcPoint
{
    double beat = 0.0;    // 相对片段起点的拍位
    double value = 0.0;   // 0..1
    int ease = kCcEaseLinear;
};

using CcPointList = std::vector<CcPoint>;
using CcLaneMap = std::map<int, CcPointList>;

// 当前点到下一个点之间的插值（t = 0..1）。
inline double CcEaseInterpolate (int ease, double from, double to, double t) noexcept
{
    t = juce::jlimit (0.0, 1.0, t);
    switch (ease)
    {
        case kCcEaseHold:    return from;
        case kCcEaseIn:      return from + (to - from) * (t * t);
        case kCcEaseOut:     return from + (to - from) * (1.0 - (1.0 - t) * (1.0 - t));
        case kCcEaseLinear:
        default:             return from + (to - from) * t;
    }
}

// 在拍位 beat 上取值；空曲线返回 -1（= 没有曲线，调用方不要发 CC）。
inline double EvaluateCcCurve (const CcPointList& points, double beat) noexcept
{
    if (points.empty())
        return -1.0;
    if (beat <= points.front().beat)
        return points.front().value;
    if (beat >= points.back().beat)
        return points.back().value;

    for (size_t i = 1; i < points.size(); ++i)
    {
        const auto& b = points[(size_t) i];
        if (beat > b.beat)
            continue;
        const auto& a = points[i - 1];
        const double span = juce::jmax (1.0e-9, b.beat - a.beat);
        return CcEaseInterpolate (a.ease, a.value, b.value, (beat - a.beat) / span);
    }
    return points.back().value;
}

inline juce::String CcEaseName (int ease)
{
    switch (ease)
    {
        case kCcEaseHold:  return juce::String (u8"保持");
        case kCcEaseIn:    return juce::String (u8"缓入");
        case kCcEaseOut:   return juce::String (u8"缓出");
        case kCcEaseLinear:
        default:           return juce::String (u8"线性");
    }
}

inline juce::String SerializeCcLanes (const CcLaneMap& lanes)
{
    juce::StringArray lane_texts;
    for (const auto& entry : lanes)
    {
        if (entry.second.empty())
            continue;
        juce::StringArray point_texts;
        for (const auto& point : entry.second)
        {
            point_texts.add (juce::String (point.beat, 6) + "="
                             + juce::String (juce::jlimit (0.0, 1.0, point.value), 6) + "@"
                             + juce::String (point.ease));
        }
        lane_texts.add (juce::String (entry.first) + ":" + point_texts.joinIntoString (";"));
    }
    return lane_texts.joinIntoString ("|");
}

inline CcLaneMap ParseCcLanes (const juce::String& text)
{
    CcLaneMap lanes;
    if (text.isEmpty())
        return lanes;

    juce::StringArray lane_texts;
    lane_texts.addTokens (text, "|", "");
    lane_texts.removeEmptyStrings();

    for (const auto& lane_text : lane_texts)
    {
        const int colon = lane_text.indexOfChar (':');
        if (colon <= 0)
            continue;
        const int cc = juce::jlimit (0, 127, lane_text.substring (0, colon).getIntValue());
        juce::StringArray point_texts;
        point_texts.addTokens (lane_text.substring (colon + 1), ";", "");
        point_texts.removeEmptyStrings();

        CcPointList points;
        for (const auto& point_text : point_texts)
        {
            const int eq = point_text.indexOfChar ('=');
            if (eq <= 0)
                continue;
            CcPoint point;
            point.beat = juce::jmax (0.0, point_text.substring (0, eq).getDoubleValue());
            juce::String value_text = point_text.substring (eq + 1);
            const int at = value_text.indexOfChar ('@');
            if (at >= 0)
            {
                point.ease = juce::jlimit (0, 3, value_text.substring (at + 1).getIntValue());
                value_text = value_text.substring (0, at);
            }
            point.value = juce::jlimit (0.0, 1.0, value_text.getDoubleValue());
            points.push_back (point);
        }

        if (points.empty())
            continue;
        std::sort (points.begin(), points.end(),
                   [] (const CcPoint& a, const CcPoint& b) { return a.beat < b.beat; });
        lanes[cc] = std::move (points);
    }
    return lanes;
}

// 常用 CC 的短名（菜单用）。
inline juce::String CcNumberName (int cc)
{
    switch (cc)
    {
        case 1:   return "Mod";
        case 7:   return "Volume";
        case 10:  return "Pan";
        case 11:  return "Expression";
        case 64:  return "Sustain";
        case 71:  return "Resonance";
        case 74:  return "Cutoff";
        case 91:  return "Reverb";
        case 93:  return "Chorus";
        default:  return "CC " + juce::String (cc);
    }
}

} // namespace august
