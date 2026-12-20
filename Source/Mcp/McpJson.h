#pragma once

//==============================================================================
// 第 61 轮：MCP 服务的 JSON 小工具（**不引第三方库**）。
//
// 宿主已经有 juce::var / juce::JSON，够用；这里只补三个缺的东西：
//   ① 建对象/数组的简写（juce::var 的构造写法太啰嗦，工具实现里几百处）；
//   ② 从 arguments 里**带默认值**地取参数（MCP 的参数全是可选的，缺字段是常态）；
//   ③ 数字输出**抹掉浮点尾巴**（0.30000000000000004 这种，AI 读起来会误判）。
//
// 约定：本文件只做数据整形，不碰模型、不碰音频线程。
//==============================================================================

#include <JuceHeader.h>

namespace august::mcp
{

//==============================================================================
// 构造
//==============================================================================
inline juce::var Obj()
{
    return juce::var (new juce::DynamicObject());
}

inline juce::var Arr()
{
    return juce::var (juce::Array<juce::var>());
}

// 往对象里塞一个字段（不是对象就什么也不做 —— 调用方保证是 Obj() 建的）。
inline juce::var& Set (juce::var& object, const char* key, const juce::var& value)
{
    if (auto* o = object.getDynamicObject())
        o->setProperty (juce::Identifier (key), value);
    return object;
}

inline void Push (juce::var& array, const juce::var& value)
{
    if (auto* a = array.getArray())
        a->add (value);
}

//==============================================================================
// 取值（缺字段/类型不对一律回默认值 —— MCP 客户端少传字段是常态）
//==============================================================================
inline bool Has (const juce::var& v, const char* key)
{
    if (auto* o = v.getDynamicObject())
        return o->hasProperty (juce::Identifier (key));
    return false;
}

inline juce::var Get (const juce::var& v, const char* key)
{
    if (auto* o = v.getDynamicObject())
        return o->getProperty (juce::Identifier (key));
    return {};
}

inline juce::String GetString (const juce::var& v, const char* key,
                               const juce::String& def = {})
{
    const auto value = Get (v, key);
    if (value.isVoid() || value.isUndefined())
        return def;
    return value.toString();
}

inline int GetInt (const juce::var& v, const char* key, int def)
{
    const auto value = Get (v, key);
    if (value.isVoid() || value.isUndefined() || value.isString())
        return (value.isString() && value.toString().isNotEmpty())
                   ? value.toString().getIntValue()
                   : def;
    return (int) value;
}

inline double GetDouble (const juce::var& v, const char* key, double def)
{
    const auto value = Get (v, key);
    if (value.isVoid() || value.isUndefined())
        return def;
    if (value.isString())
    {
        const auto text = value.toString().trim();
        return text.isEmpty() ? def : text.getDoubleValue();
    }
    return (double) value;
}

inline bool GetBool (const juce::var& v, const char* key, bool def)
{
    const auto value = Get (v, key);
    if (value.isVoid() || value.isUndefined())
        return def;
    if (value.isString())
        return value.toString().trim().equalsIgnoreCase ("true")
               || value.toString().trim() == "1";
    return (bool) value;
}

//==============================================================================
// 输出整形
//==============================================================================

// 抹掉浮点尾巴（6 位有效小数足够描述拍位/增益；多余的位数只会让 AI 误判精度）。
inline double Num (double value)
{
    if (! std::isfinite (value))
        return 0.0;
    const double scaled = std::round (value * 1.0e6) / 1.0e6;
    // -0 归一成 0（JSON 里 "-0" 会让某些客户端显示异常）。
    return scaled == 0.0 ? 0.0 : scaled;
}

// 增益 → dB 文本（-inf 用 "-inf" 表示，AI 能懂）。
inline juce::String DbText (double gain)
{
    if (gain <= 0.0)
        return "-inf";
    return juce::String (juce::Decibels::gainToDecibels (gain, -120.0), 2);
}

// 结构化的"成功"结果（工具返回值统一长这样，方便 AI 稳定解析）。
inline juce::var Ok()
{
    auto out = Obj();
    Set (out, "ok", true);
    return out;
}

// 序列化成"人 + 机器都能读"的文本（缩进 2 空格）。
inline juce::String ToPrettyText (const juce::var& v)
{
    return juce::JSON::toString (v, false);
}

} // namespace august::mcp
