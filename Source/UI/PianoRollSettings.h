#pragma once

#include <JuceHeader.h>

namespace august {

//==============================================================================
// 第 83 轮 B7：钢琴窗本地设置的持久化（header-only）。
//
// 为什么单独一个头文件、不动 AppSettings.*：
//   AppSettings.* 由别的组占用，本轮只允许改钢琴窗独占的文件；
//   这些设置只服务钢琴窗，用一份独立的 JSON 最省事、也不会和别组抢键。
// 存储位置：%APPDATA%/August/piano-roll.json（Windows 下即
//   File::userApplicationDataDirectory/August/piano-roll.json）。
//
// 只存"下次打开应当一致"的可配置状态（至少 3 项）：
//   grid_division   网格单位（GridDivision 的枚举整数值）
//   pixels_per_beat 横向缩放（拍宽）
//   key_height      纵向缩放（键高）
//   lane_mode       当前工具：底部 lane 模式（0=力度 1=声像 2=表情）
//   scale_root      音阶根音（0..11，C=0）      —— 第 84 轮 ④
//   scale_type      音阶类型索引（0..25）        —— 第 84 轮 ④
//
// 字段是**朴素数值**，读写都不依赖 ProjectModel / PianoRollComponent，
// 由调用方负责把数值钳到各自的合法范围（脏文件不会让界面崩）。
struct PianoRollSettingsData
{
    // -1 = 文件里没有这一项：构造时用钢琴窗自己的固定默认网格。
    // 第 84 轮 ③：网格**不再**从 ProjectModel 初始化（三窗口各自独立），
    // 所以这里 -1 的含义从"保留模型值"变成"用本地默认 kGrid1_4"。
    int grid_division = -1;
    double pixels_per_beat = 64.0;
    int key_height = 12;
    int lane_mode = 0;
    // 第 84 轮 ④：音阶（根音 + 类型）也随钢琴窗记住；-1 = 文件里没有。
    int scale_root = -1;
    int scale_type = -1;
};

//==============================================================================
class PianoRollSettings
{
public:
    static juce::File GetFile()
    {
        return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
            .getChildFile ("August")
            .getChildFile ("piano-roll.json");
    }

    // 第 83 轮 B7：构造时读。文件不存在/损坏/缺字段都退回默认值（逐字段兜底），
    // 绝不因为一份坏 JSON 让钢琴窗打不开。
    static PianoRollSettingsData Load()
    {
        PianoRollSettingsData data;
        const juce::File file = GetFile();
        if (! file.existsAsFile())
            return data;

        const juce::var root = juce::JSON::parse (file.loadFileAsString());
        if (! root.isObject())
            return data;
        juce::DynamicObject* obj = root.getDynamicObject();
        if (obj == nullptr)
            return data;

        const juce::Identifier kGridDivision ("gridDivision");
        const juce::Identifier kPixelsPerBeat ("pixelsPerBeat");
        const juce::Identifier kKeyHeight ("keyHeight");
        const juce::Identifier kLaneMode ("laneMode");
        // 第 84 轮 ④：音阶根音 / 类型。
        const juce::Identifier kScaleRoot ("scaleRoot");
        const juce::Identifier kScaleType ("scaleType");

        if (obj->hasProperty (kGridDivision))
            data.grid_division = (int) obj->getProperty (kGridDivision);
        if (obj->hasProperty (kPixelsPerBeat))
            data.pixels_per_beat = (double) obj->getProperty (kPixelsPerBeat);
        if (obj->hasProperty (kKeyHeight))
            data.key_height = (int) obj->getProperty (kKeyHeight);
        if (obj->hasProperty (kLaneMode))
            data.lane_mode = (int) obj->getProperty (kLaneMode);
        if (obj->hasProperty (kScaleRoot))
            data.scale_root = (int) obj->getProperty (kScaleRoot);
        if (obj->hasProperty (kScaleType))
            data.scale_type = (int) obj->getProperty (kScaleType);
        return data;
    }

    // 第 83 轮 B7：用户改动（网格 / 缩放 / lane 模式）时写。整份覆盖，
    // 一次写一个短 JSON，开销可忽略；目录不存在时先建目录。
    static void Save (const PianoRollSettingsData& data)
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty (juce::Identifier ("gridDivision"), data.grid_division);
        obj->setProperty (juce::Identifier ("pixelsPerBeat"), data.pixels_per_beat);
        obj->setProperty (juce::Identifier ("keyHeight"), data.key_height);
        obj->setProperty (juce::Identifier ("laneMode"), data.lane_mode);
        // 第 84 轮 ④：音阶（根音 + 类型）一并持久化。
        obj->setProperty (juce::Identifier ("scaleRoot"), data.scale_root);
        obj->setProperty (juce::Identifier ("scaleType"), data.scale_type);

        const juce::File file = GetFile();
        if (file.getParentDirectory().createDirectory().failed())
            return;   // 建目录失败就别写、也别假装写成功
        juce::var root (obj.get());
        file.replaceWithText (juce::JSON::toString (root));
    }

private:
    PianoRollSettings() = delete;
};

} // namespace august
