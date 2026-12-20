#pragma once

//==============================================================================
// 第 153 轮：原生 SF2（SoundFont 2）音色库读取。
//
// 目的：外部导入的工程里有轨道使用 sf2player 音色库（大型 .sf2 文件）。
// 宿主原本没有任何 SF2 能力，只能把每条轨映射成第三方 VSTi —— 那样
// bank/program 选不进去、也不可批量转换。这里手搓一个只读的 SF2 解析器：
//
//   · **只读头部**（pdta 列表 460 KB）→ 132 个预置的名字/bank/program；
//   · 选定预置后才按 zone 从 sdta 里**精确读区间**（1.8 GB 文件不整体载入）；
//   · 输出一张扁平的预设数据（单声道 PCM + zone 表），交给音频线程的
//     UtilityNodeProcessor（kSf2）做多采样复音渲染。
//
// 支持：keyRange / velRange / overridingRootKey / coarseTune / fineTune /
//       scaleTuning / initialAttenuation / pan / start(loop, end)AddrsOffset /
//       sampleModes（循环、循环到释音）/ 音量包络（delay, attack, hold,
//       decay, sustain, release）。
// 不支持（记录在文档里）：pmod/imod 调制器矩阵、立体声样本对（当作单声道）、
//       滤波器包络（initialFilterFc 只用固定低通近似，见 Sf2Bank.cpp）。
//==============================================================================

#include <JuceHeader.h>

#include <memory>
#include <vector>

namespace august
{

// 一个 zone = 一段键位/力度区间 → 一个样本区间 + 一套音高/包络参数。
struct Sf2Zone
{
    int key_low = 0;
    int key_high = 127;
    int vel_low = 0;
    int vel_high = 127;
    int root_key = 60;              // 已含 overridingRootKey（没有则用 shdr 原值）
    double tune_cents = 0.0;        // coarseTune*100 + fineTune（预置层累加）
    double scale_tuning = 1.0;      // scaleTuning/100（0.01..1.2 倍率）
    float gain = 1.0f;              // 线性幅度（已含 initialAttenuation）
    float pan = 0.0f;               // -1..+1（SF2 pan 0.1% 单位换算）

    bool loop = false;              // sampleModes bit0
    bool loop_until_release = false;// sampleModes == 3
    int offset = 0;                 // 相对 Sf2PresetData::samples
    int length = 0;
    int loop_start = 0;             // 相对 offset
    int loop_end = 0;

    double delay_sec = 0.0;
    double attack_sec = 0.001;
    double hold_sec = 0.0;
    double decay_sec = 0.1;
    double release_sec = 0.05;
    float sustain_level = 1.0f;     // 0..1

    bool Matches (int note, int velocity) const noexcept
    {
        return note >= key_low && note <= key_high
            && velocity >= vel_low && velocity <= vel_high;
    }
};

// 音高 → 重采样率：2^((音高差 × scaleTuning + 调音音分) / 12) × 源率/目标率。
// 引擎（MixProcDsp 的 kSf2 分支）和探针共用这一处公式 —— 原来内联在渲染循环
// 里，探针只能靠"过零率"间接验证，噪声重的音色根本测不出来。
inline double ComputeSf2PlaybackRate (const Sf2Zone& zone, int note,
                                      double target_sample_rate,
                                      double source_sample_rate)
{
    const double semitones = (double) (note - zone.root_key) * zone.scale_tuning;
    return std::pow (2.0, (semitones + zone.tune_cents / 100.0) / 12.0)
           * source_sample_rate / juce::jmax (1.0, target_sample_rate);
}

// 一张已选定的预置（音频线程只读；消息线程构建后整体发布）。
struct Sf2PresetData
{
    std::vector<float> samples;     // 单声道 PCM，44.1k（或 shdr 自带采样率）
    double sample_rate = 44100.0;
    std::vector<Sf2Zone> zones;
    juce::String name;
    int bank = 0;
    int program = 0;
};

struct Sf2PresetInfo
{
    int bank = 0;
    int program = 0;
    juce::String name;
};

class Sf2Bank
{
public:
    Sf2Bank() = default;

    // 只解析头部（INFO/pdta），不碰 sdta 的 PCM。失败返回 false + error。
    bool Load (const juce::File& file, juce::String& error);

    bool IsLoaded() const noexcept { return _loaded; }
    const std::vector<Sf2PresetInfo>& GetPresets() const noexcept { return _presets; }
    juce::String GetPresetName (int bank, int program) const;
    juce::String GetFileName() const { return _file.getFileName(); }

    // 构建预置（**消息线程**；会从磁盘读样本区间）。找不到 bank/program 时：
    // 先按 program 单独匹配，再失败则返回 nullptr。空预置（0 zone）返回 nullptr。
    std::shared_ptr<const Sf2PresetData> BuildPreset (int bank, int program,
                                                      juce::String& error) const;

private:
    struct Header
    {
        juce::String name;
        int start = 0, end = 0, start_loop = 0, end_loop = 0;
        int sample_rate = 44100;
        int root_key = 60;
        int pitch_correction = 0;
        int sample_type = 0;
    };

    juce::File _file;
    bool _loaded = false;
    double _sample_rate = 44100.0;
    juce::int64 _smpl_offset = 0;      // smpl 数据在文件中的字节偏移
    juce::int64 _smpl_bytes = 0;

    std::vector<Sf2PresetInfo> _presets;
    std::vector<int> _phdr_bag;        // 每个预置的起始 pbag
    std::vector<int> _pbag_gen;        // 每个 pbag 的起始 pgen
    std::vector<int> _pgen;            // 每项 2 个 int：oper, amount
    std::vector<juce::String> _inst_name;
    std::vector<int> _inst_bag;
    std::vector<int> _ibag_gen;
    std::vector<int> _igen;
    std::vector<Header> _shdr;
    // 第 153 轮：generator 编号基准 —— 见 Sf2Bank.cpp 的 DetectGeneratorBase()。
    int _gen_key_range_oper = 42;
};

// 解析节点 plugin.identifier 里的 "路径|bank|program"（路径里可能有 '|'？
// Windows 路径不会，所以按最后一个/两个 '|' 切）。失败时 bank/program 用默认 0。
bool ParseSf2NodeIdentifier (const juce::String& identifier, juce::String& out_path,
                             int& out_bank, int& out_program);
juce::String MakeSf2NodeIdentifier (const juce::String& path, int bank, int program);

//==============================================================================
// 第 158 轮（用户："内置要真集成，像已有的采样器等等，而不是让用户自己去下"）：
// **内置基础音色**。不依赖任何外部 .sf2 文件 —— 在内存里现生成单周期波形样本，
// 直接组装成 Sf2PresetData，交给与真实 SF2 完全相同的渲染路径（循环、包络、
// 多复音、力度衰减全部照旧）。这样新建 SF2 节点立刻有声。
//
// 标识约定：节点 plugin.identifier 的 path 段写成 "builtin:<序号>"，
// GetSf2PresetCached 看到这个前缀就走这里，不碰磁盘。
//==============================================================================
int BuiltinSf2PresetCount() noexcept;
juce::String BuiltinSf2PresetName (int index);
std::shared_ptr<const Sf2PresetData> BuildBuiltinSf2Preset (int index);

inline juce::String BuiltinSf2PathForIndex (int index)
{
    return "builtin:" + juce::String (juce::jlimit (0, juce::jmax (0, BuiltinSf2PresetCount() - 1),
                                                    index));
}

} // namespace august
