//==============================================================================
// 第 153 轮：SF2 音色库读取实现（详见 Sf2Bank.h 的说明）。
//
// 只用到 JUCE 的 File / FileInputStream；不依赖 juce_dsp，也不碰模型/UI。
// 所有索引都做上界裁剪 —— 音色库是外部文件，坏数据绝不能把宿主带崩。
//==============================================================================

#include "Sf2Bank.h"

#include "MixLog.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

namespace august
{

namespace
{
constexpr int kGenStartAddrsOffset = 0;
constexpr int kGenEndAddrsOffset = 1;
constexpr int kGenStartLoopAddrsOffset = 2;
constexpr int kGenEndLoopAddrsOffset = 3;
constexpr int kGenStartAddrsCoarseOffset = 4;
constexpr int kGenEndAddrsCoarseOffset = 12;
constexpr int kGenPan = 17;
// 音量包络：SF2 规范里就是 33..38。注意这一组**不能**跟着 keyRange 的基准
// 平移 —— 095.7 库的 keyRange 在 43（相对规范 42 后移一格），但 volEnv
// 仍是 33..38。按"+key_range_oper-42"去读会把 attack 读成 delay、
// sustain 读成 decay 的 timecent（cB 换算整段错掉，长音几乎立刻消失）。
constexpr int kGenDelayVolEnv = 33;
constexpr int kGenAttackVolEnv = 34;
constexpr int kGenHoldVolEnv = 35;
constexpr int kGenDecayVolEnv = 36;
constexpr int kGenSustainVolEnv = 37;
constexpr int kGenReleaseVolEnv = 38;
constexpr int kGenInstrument = 41;
// keyRange / velRange / sampleID / overridingRootKey 等不给固定值：
// 真实音色库有的整表后移一格（见 BuildPreset 的 key_range_oper）。

// 一张预置最多读进来多少采样（float 个数）：256 MB 上限，防止畸形库里
// 某个 zone 声称覆盖整个 1.8 GB。正常预置远小于这个数。
constexpr size_t kMaxPresetSamples = 64u * 1024u * 1024u;

juce::int16 ReadI16 (const void* p) noexcept
{
    juce::int16 v = 0;
    std::memcpy (&v, p, sizeof (v));
    return v;
}

juce::uint16 ReadU16 (const void* p) noexcept
{
    juce::uint16 v = 0;
    std::memcpy (&v, p, sizeof (v));
    return v;
}

juce::uint32 ReadU32 (const void* p) noexcept
{
    juce::uint32 v = 0;
    std::memcpy (&v, p, sizeof (v));
    return v;
}

juce::String ReadFixedString (const void* p, int max_len)
{
    const char* c = static_cast<const char*> (p);
    int n = 0;
    while (n < max_len && c[n] != '\0')
        ++n;
    return juce::String::fromUTF8 (c, n);
}

// 时间音分（timecents）→ 秒；-32768 是"未设置"（SF2 惯例）。
double TimecentsToSeconds (int tc)
{
    if (tc <= -32768)
        return 0.0;
    const double sec = std::pow (2.0, (double) tc / 1200.0);
    return juce::jlimit (0.0, 60.0, sec);
}

// 音量包络的 sustain 用"比满幅低多少 0.1 dB"表示。
float SustainCentibelsToGain (int cb)
{
    if (cb <= 0)
        return 1.0f;
    const double db = -(double) cb / 10.0;
    return (float) juce::jlimit (0.0, 1.0, juce::Decibels::decibelsToGain (db, -120.0));
}
} // namespace

//==============================================================================
juce::String MakeSf2NodeIdentifier (const juce::String& path, int bank, int program)
{
    return path + "|" + juce::String (bank) + "|" + juce::String (program);
}

bool ParseSf2NodeIdentifier (const juce::String& identifier, juce::String& out_path,
                             int& out_bank, int& out_program)
{
    out_bank = 0;
    out_program = 0;
    const int last = identifier.lastIndexOfChar ('|');
    if (last <= 0)
    {
        out_path = identifier;   // 只有路径：用 bank 0 / program 0
        return out_path.isNotEmpty();
    }
    const int prev = identifier.substring (0, last).lastIndexOfChar ('|');
    if (prev <= 0)
    {
        out_path = identifier.substring (0, last);
        out_program = identifier.substring (last + 1).getIntValue();
        return out_path.isNotEmpty();
    }
    out_path = identifier.substring (0, prev);
    out_bank = identifier.substring (prev + 1, last).getIntValue();
    out_program = identifier.substring (last + 1).getIntValue();
    return out_path.isNotEmpty();
}

//==============================================================================
bool Sf2Bank::Load (const juce::File& file, juce::String& error)
{
    _loaded = false;
    _file = file;
    _presets.clear();
    _phdr_bag.clear();
    _pbag_gen.clear();
    _pgen.clear();
    _inst_name.clear();
    _inst_bag.clear();
    _ibag_gen.clear();
    _igen.clear();
    _shdr.clear();
    _smpl_offset = 0;
    _smpl_bytes = 0;

    if (! file.existsAsFile())
    {
        error = "SF2 file not found: " + file.getFullPathName();
        return false;
    }

    std::unique_ptr<juce::FileInputStream> in (file.createInputStream());
    if (in == nullptr || ! in->openedOk())
    {
        error = "Cannot open SF2: " + file.getFullPathName();
        return false;
    }

    const juce::int64 file_size = in->getTotalLength();
    auto read_at = [&in] (juce::int64 offset, void* dest, int bytes) -> bool
    {
        if (offset < 0)
            return false;
        if (! in->setPosition (offset))
            return false;
        return in->read (dest, bytes) == bytes;
    };

    char riff[12] = {};
    if (! read_at (0, riff, 12) || std::memcmp (riff, "RIFF", 4) != 0
        || std::memcmp (riff + 8, "sfbk", 4) != 0)
    {
        error = "Not an SF2 file (RIFF/sfbk): " + file.getFileName();
        return false;
    }

    // sdta / pdta 两个 LIST 的定位（顶层 RIFF 顺序遍历）。
    juce::int64 pdta_offset = 0;
    juce::int64 pdta_end = 0;
    juce::int64 pos = 12;
    int guard = 0;
    while (pos + 8 <= file_size && guard++ < 64)
    {
        char header[8] = {};
        if (! read_at (pos, header, 8))
            break;
        const juce::uint32 size = ReadU32 (header + 4);
        const juce::int64 body = pos + 8;
        if (std::memcmp (header, "LIST", 4) == 0)
        {
            char list_type[4] = {};
            if (read_at (body, list_type, 4))
            {
                if (std::memcmp (list_type, "pdta", 4) == 0)
                {
                    pdta_offset = body + 4;
                    pdta_end = body + (juce::int64) size;
                }
                else if (std::memcmp (list_type, "sdta", 4) == 0)
                {
                    // sdta 里只有一个 smpl 子块。
                    char sub[8] = {};
                    if (read_at (body + 4, sub, 8) && std::memcmp (sub, "smpl", 4) == 0)
                    {
                        _smpl_offset = body + 4 + 8;
                        _smpl_bytes = (juce::int64) ReadU32 (sub + 4);
                    }
                }
            }
        }
        pos = body + (juce::int64) size + (juce::int64) (size & 1u);
    }

    if (pdta_offset <= 0 || pdta_end <= pdta_offset)
    {
        error = "SF2 has no pdta list: " + file.getFileName();
        return false;
    }
    if (_smpl_offset <= 0 || _smpl_bytes <= 0)
    {
        error = "SF2 has no sdta/smpl data: " + file.getFileName();
        return false;
    }

    // pdta 整段（约 460 KB）一次读进来，之后纯内存解析。
    const juce::int64 pdta_size = pdta_end - pdta_offset;
    std::vector<juce::uint8> pdta ((size_t) pdta_size);
    if (! read_at (pdta_offset, pdta.data(), (int) pdta_size))
    {
        error = "Cannot read pdta of SF2: " + file.getFileName();
        return false;
    }

    auto find_chunk = [&pdta, pdta_size] (const char* id, juce::int64& out_off, int& out_size) -> bool
    {
        juce::int64 p = 0;
        while (p + 8 <= pdta_size)
        {
            const char* c = (const char*) (pdta.data() + p);
            const juce::uint32 sz = ReadU32 (pdta.data() + p + 4);
            if (std::memcmp (c, id, 4) == 0)
            {
                out_off = p + 8;
                out_size = (int) juce::jmin ((juce::int64) sz, pdta_size - (p + 8));
                return true;
            }
            p += 8 + (juce::int64) sz + (juce::int64) (sz & 1u);
        }
        return false;
    };

    juce::int64 off = 0;
    int size = 0;

    // ---- phdr（38 字节/项，最后一项是终结符）----
    if (! find_chunk ("phdr", off, size) || size < 38 * 2)
    {
        error = "SF2 phdr missing";
        return false;
    }
    // phdr 的**最后一项是终结符**（名字为空、bank/program 无效），必须剔掉 ——
    // 否则预置表里会多一条，而且 _phdr_bag 与 _presets 的下标会错位一格
    // （选 Flute 时读到隔壁预置的 bag 区间，zone 全空 = 整轨静音）。
    const int phdr_n = size / 38;
    for (int i = 0; i + 1 < phdr_n; ++i)
    {
        const juce::uint8* e = pdta.data() + off + (size_t) i * 38;
        Sf2PresetInfo info;
        info.name = ReadFixedString (e, 20);
        info.program = ReadU16 (e + 20);
        info.bank = ReadU16 (e + 22);
        if (info.name.isEmpty())
            info.name = "Program " + juce::String (info.program);
        _presets.push_back (info);
        _phdr_bag.push_back (ReadU16 (e + 24));
    }
    if (_presets.empty())
    {
        error = "SF2 has no presets";
        return false;
    }

    // ---- pbag（4 字节/项）----
    if (! find_chunk ("pbag", off, size) || size < 4)
    {
        error = "SF2 pbag missing";
        return false;
    }
    const int pbag_n = size / 4;
    for (int i = 0; i < pbag_n; ++i)
        _pbag_gen.push_back (ReadU16 (pdta.data() + off + (size_t) i * 4));

    // ---- pgen（4 字节/项：oper, amount）----
    if (! find_chunk ("pgen", off, size) || size < 4)
    {
        error = "SF2 pgen missing";
        return false;
    }
    const int pgen_n = size / 4;
    _pgen.resize ((size_t) pgen_n * 2);
    for (int i = 0; i < pgen_n; ++i)
    {
        const juce::uint8* e = pdta.data() + off + (size_t) i * 4;
        _pgen[(size_t) i * 2] = ReadU16 (e);
        _pgen[(size_t) i * 2 + 1] = (int) ReadI16 (e + 2);
    }

    // ---- inst（22 字节/项）----
    if (! find_chunk ("inst", off, size) || size < 22)
    {
        error = "SF2 inst missing";
        return false;
    }
    const int inst_n = size / 22;
    for (int i = 0; i < inst_n; ++i)
    {
        const juce::uint8* e = pdta.data() + off + (size_t) i * 22;
        juce::String name = ReadFixedString (e, 20);
        _inst_name.push_back (name.isNotEmpty() ? name : juce::String ("instrument"));
        _inst_bag.push_back (ReadU16 (e + 20));
    }

    // ---- ibag（4 字节/项）----
    if (! find_chunk ("ibag", off, size) || size < 4)
    {
        error = "SF2 ibag missing";
        return false;
    }
    const int ibag_n = size / 4;
    for (int i = 0; i < ibag_n; ++i)
        _ibag_gen.push_back (ReadU16 (pdta.data() + off + (size_t) i * 4));

    // ---- igen（4 字节/项）----
    if (! find_chunk ("igen", off, size) || size < 4)
    {
        error = "SF2 igen missing";
        return false;
    }
    const int igen_n = size / 4;
    _igen.resize ((size_t) igen_n * 2);
    for (int i = 0; i < igen_n; ++i)
    {
        const juce::uint8* e = pdta.data() + off + (size_t) i * 4;
        _igen[(size_t) i * 2] = ReadU16 (e);
        _igen[(size_t) i * 2 + 1] = (int) ReadI16 (e + 2);
    }

    // ---- shdr（46 字节/项）----
    if (! find_chunk ("shdr", off, size) || size < 46 * 2)
    {
        error = "SF2 shdr missing";
        return false;
    }
    const int shdr_n = size / 46;
    for (int i = 0; i < shdr_n; ++i)
    {
        const juce::uint8* e = pdta.data() + off + (size_t) i * 46;
        Header h;
        h.name = ReadFixedString (e, 20);
        h.start = (int) ReadU32 (e + 20);
        h.end = (int) ReadU32 (e + 24);
        h.start_loop = (int) ReadU32 (e + 28);
        h.end_loop = (int) ReadU32 (e + 32);
        h.sample_rate = (int) juce::jlimit (4000u, 192000u, ReadU32 (e + 36));
        h.root_key = (int) * (const juce::uint8*) (e + 40);
        h.pitch_correction = (int) (signed char) * (const juce::uint8*) (e + 41);
        h.sample_type = ReadU16 (e + 44);
        if (h.sample_rate <= 0)
            h.sample_rate = 44100;
        _shdr.push_back (h);
    }

    // 采样率按第一个有效样本头（SF2 规范要求整库一致）。
    _sample_rate = 44100.0;
    for (const auto& h : _shdr)
        if (h.sample_rate > 0)
        {
            _sample_rate = (double) h.sample_rate;
            break;
        }

    // ---- generator 编号基准（见 BuildPreset 里 key_range_oper 的说明）----
    // 用出现次数决定，不能"遇到第一个 42/43 就定调"：后移基准的库里 42
    // 压根不出现，而规范库里 43 可能作为别的字段偶尔出现。
    {
        int n42 = 0, n43 = 0;
        for (size_t i = 0; i + 1 < _igen.size(); i += 2)
        {
            if (_igen[i] == 42)
                ++n42;
            else if (_igen[i] == 43)
                ++n43;
        }
        _gen_key_range_oper = (n42 >= n43) ? 42 : 43;
    }

    _loaded = true;
    return true;
}

juce::String Sf2Bank::GetPresetName (int bank, int program) const
{
    for (const auto& p : _presets)
        if (p.bank == bank && p.program == program)
            return p.name;
    for (const auto& p : _presets)
        if (p.program == program)
            return p.name;
    return {};
}

//==============================================================================
std::shared_ptr<const Sf2PresetData> Sf2Bank::BuildPreset (int bank, int program,
                                                           juce::String& error) const
{
    if (! _loaded)
    {
        error = "SF2 not loaded";
        return nullptr;
    }

    // ---- 选预置：先精确 bank+program，再只按 program，最后放弃 ----
    int preset_index = -1;
    for (int i = 0; i < (int) _presets.size(); ++i)
        if (_presets[(size_t) i].bank == bank && _presets[(size_t) i].program == program)
        {
            preset_index = i;
            break;
        }
    if (preset_index < 0)
        for (int i = 0; i < (int) _presets.size(); ++i)
            if (_presets[(size_t) i].program == program)
            {
                preset_index = i;
                break;
            }
    if (preset_index < 0)
    {
        error = "SF2 preset not found: bank " + juce::String (bank)
                + ", program " + juce::String (program);
        return nullptr;
    }

    //==========================================================================
    // 第 153 轮：generator 编号基准。
    //
    // SF2 规范把 keyRange 定为 42、velRange 43、sampleID 52…… 但真实音色库里
    // 有一批（本工程的 095.7 就是）**整表后移一格**：keyRange 43、velRange 44、
    // sampleID 53、overridingRootKey 58。按规范硬读会得到"zone 都没有 sampleID"
    // （只有 1685/7281 个 zone 恰好命中），整条轨静音。
    //
    // 判据：igen 里出现过 42 → 规范；否则 43 → 后移一格。后面的字段全部按
    // 相对偏移取（keyRange+1 = velRange … +15 = overridingRootKey）。
    //==========================================================================
    const int key_range_oper = _gen_key_range_oper;

    auto preset = std::make_shared<Sf2PresetData>();
    preset->name = _presets[(size_t) preset_index].name;
    preset->bank = _presets[(size_t) preset_index].bank;
    preset->program = _presets[(size_t) preset_index].program;
    preset->sample_rate = _sample_rate;

    std::unique_ptr<juce::FileInputStream> in (_file.createInputStream());
    if (in == nullptr || ! in->openedOk())
    {
        error = "Cannot reopen SF2 for reading samples";
        return nullptr;
    }

    // 同一个样本被多个 zone 引用时只读一次（键 = 起始帧/长度）。
    std::map<std::pair<int, int>, std::pair<int, int>> sample_cache;

    auto preset_bag_begin = _phdr_bag[(size_t) preset_index];
    auto preset_bag_end = (preset_index + 1 < (int) _phdr_bag.size())
                              ? _phdr_bag[(size_t) preset_index + 1]
                              : (int) _pbag_gen.size();

    // 取某个 bag 里指定 generator 的值；found 区分"没写"和"写了 0"。
    auto gen_value = [] (const std::vector<int>& gens, const std::vector<int>& pairs,
                         int bag_index, int oper, bool& found) -> int
    {
        found = false;
        if (bag_index < 0 || bag_index >= (int) gens.size())
            return 0;
        const int pair_count = (int) pairs.size() / 2;
        const int begin = gens[(size_t) bag_index];
        const int end = (bag_index + 1 < (int) gens.size()) ? gens[(size_t) bag_index + 1]
                                                            : pair_count;
        for (int g = begin; g < end && g < pair_count; ++g)
            if (pairs[(size_t) g * 2] == oper)
            {
                found = true;
                return pairs[(size_t) g * 2 + 1];
            }
        return 0;
    };

    auto pgen_at = [this, &gen_value] (int bag, int oper, bool& found) -> int
    {
        return gen_value (_pbag_gen, _pgen, bag, oper, found);
    };
    auto igen_at = [this, &gen_value] (int bag, int oper, bool& found) -> int
    {
        return gen_value (_ibag_gen, _igen, bag, oper, found);
    };

    //==========================================================================
    // 全局 zone：每一层的第一个 bag 如果不带 instrument（预置层）/ sampleID
    // （乐器层），它就是"全局 zone" —— 其中所有 generator 对该层**全部** zone
    // 生效。095.7 库两处都用到，漏读后果很直观：
    //   · 预置全局 initialAttenuation = 325（+32.5 dB）→ 漏读整体响 40 倍、削顶；
    //   · 乐器全局 sampleModes = 1 → 漏读长音不循环，半秒就断。
    //==========================================================================
    auto is_global_bag = [&] (bool preset_level, int bag, int zone_marker_oper) -> bool
    {
        bool found = false;
        if (preset_level)
            pgen_at (bag, zone_marker_oper, found);
        else
            igen_at (bag, zone_marker_oper, found);
        return ! found;
    };

    const int preset_global = (preset_bag_begin < preset_bag_end
                               && is_global_bag (true, preset_bag_begin, kGenInstrument))
                                  ? (int) preset_bag_begin : -1;
    const int preset_zone_begin = preset_global >= 0 ? preset_global + 1
                                                     : (int) preset_bag_begin;

    // ---- 预置层 zone ----
    for (int pb = preset_zone_begin; pb < preset_bag_end && pb < (int) _pbag_gen.size(); ++pb)
    {
        bool has_instrument = false;
        const int instrument = pgen_at (pb, kGenInstrument, has_instrument);
        if (! has_instrument || instrument < 0 || instrument >= (int) _inst_bag.size())
            continue;

        const int inst_bag_begin = _inst_bag[(size_t) instrument];
        const int inst_bag_end = (instrument + 1 < (int) _inst_bag.size())
                                     ? _inst_bag[(size_t) instrument + 1]
                                     : (int) _ibag_gen.size();
        const int ibag_global = (inst_bag_begin < inst_bag_end
                                 && is_global_bag (false, inst_bag_begin, key_range_oper + 10))
                                    ? inst_bag_begin : -1;
        const int ibag_zone_begin = ibag_global >= 0 ? ibag_global + 1 : inst_bag_begin;

        for (int ib = ibag_zone_begin; ib < inst_bag_end && ib < (int) _ibag_gen.size(); ++ib)
        {
            //------------------------------------------------------------------
            // 生效值 = 预置全局 + 预置 zone + 乐器全局 + 乐器 zone
            //   加性 generator（衰减 / 调音 / pan / 包络时间 / 采样地址）叠加；
            //   离散 generator（采样模式 / 根音 / 缩放）取最具体的一级；
            //   区间 generator（键位 / 力度）取交集，缺省算全范围。
            //------------------------------------------------------------------
            auto sum_oper = [&] (int oper, int fallback) -> int
            {
                int total = 0;
                bool any = false, f = false;
                int x = pgen_at (preset_global, oper, f);
                if (f) { total += x; any = true; }
                x = pgen_at (pb, oper, f);
                if (f) { total += x; any = true; }
                x = igen_at (ibag_global, oper, f);
                if (f) { total += x; any = true; }
                x = igen_at (ib, oper, f);
                if (f) { total += x; any = true; }
                return any ? total : fallback;
            };

            auto pick_oper = [&] (int oper, int fallback) -> int
            {
                bool f = false;
                int x = igen_at (ib, oper, f);
                if (f) return x;
                x = igen_at (ibag_global, oper, f);
                if (f) return x;
                x = pgen_at (pb, oper, f);
                if (f) return x;
                x = pgen_at (preset_global, oper, f);
                if (f) return x;
                return fallback;
            };

            auto shrink_range = [&] (int oper, int& lo, int& hi)
            {
                bool f = false;
                int x = pgen_at (preset_global, oper, f);
                if (f) { lo = juce::jmax (lo, x & 0xff); hi = juce::jmin (hi, (x >> 8) & 0xff); }
                x = pgen_at (pb, oper, f);
                if (f) { lo = juce::jmax (lo, x & 0xff); hi = juce::jmin (hi, (x >> 8) & 0xff); }
                x = igen_at (ibag_global, oper, f);
                if (f) { lo = juce::jmax (lo, x & 0xff); hi = juce::jmin (hi, (x >> 8) & 0xff); }
                x = igen_at (ib, oper, f);
                if (f) { lo = juce::jmax (lo, x & 0xff); hi = juce::jmin (hi, (x >> 8) & 0xff); }
            };

            int key_lo = 0, key_hi = 127, vel_lo = 0, vel_hi = 127;
            shrink_range (key_range_oper, key_lo, key_hi);
            shrink_range (key_range_oper + 1, vel_lo, vel_hi);
            if (key_hi < key_lo || vel_hi < vel_lo)
                continue;

            const int sample_id = pick_oper (key_range_oper + 10, -1);
            if (sample_id < 0 || sample_id >= (int) _shdr.size())
                continue;

            const auto& h = _shdr[(size_t) sample_id];

            // ---- 采样区间（frame = 16 bit 单位）----
            const juce::int64 start = (juce::int64) h.start
                                      + sum_oper (kGenStartAddrsOffset, 0)
                                      + (juce::int64) sum_oper (kGenStartAddrsCoarseOffset, 0) * 32768;
            const juce::int64 end = (juce::int64) h.end
                                    + sum_oper (kGenEndAddrsOffset, 0)
                                    + (juce::int64) sum_oper (kGenEndAddrsCoarseOffset, 0) * 32768;
            juce::int64 loop_start = (juce::int64) h.start_loop
                                     + sum_oper (kGenStartLoopAddrsOffset, 0)
                                     + (juce::int64) sum_oper (key_range_oper + 2, 0) * 32768;
            juce::int64 loop_end = (juce::int64) h.end_loop
                                   + sum_oper (kGenEndLoopAddrsOffset, 0)
                                   + (juce::int64) sum_oper (key_range_oper + 7, 0) * 32768;

            const juce::int64 total_frames = _smpl_bytes / 2;
            const juce::int64 s = juce::jlimit ((juce::int64) 0, total_frames, start);
            const juce::int64 e = juce::jlimit ((juce::int64) 0, total_frames, end);
            const int length = (int) juce::jmax ((juce::int64) 0, e - s);
            if (length < 16)
                continue;

            Sf2Zone zone;
            zone.key_low = key_lo;
            zone.key_high = key_hi;
            zone.vel_low = vel_lo;
            zone.vel_high = vel_hi;

            const int root_override = pick_oper (key_range_oper + 15, -1);
            zone.root_key = root_override >= 0 ? juce::jlimit (0, 127, root_override)
                                               : juce::jlimit (0, 127, h.root_key);
            zone.tune_cents = (double) (sum_oper (key_range_oper + 8, 0) * 100
                                        + sum_oper (key_range_oper + 9, 0)
                                        + h.pitch_correction);
            const int scale = pick_oper (key_range_oper + 13, 100);
            zone.scale_tuning = juce::jlimit (0.01, 1.2, (double) scale / 100.0);

            const int attenuation_cb = sum_oper (key_range_oper + 5, 0);
            zone.gain = (float) juce::jlimit (0.0, 4.0,
                juce::Decibels::decibelsToGain (-(double) juce::jmax (0, attenuation_cb) / 10.0,
                                                -120.0));

            const int pan_raw = juce::jlimit (-500, 500, sum_oper (kGenPan, 0));
            zone.pan = (float) pan_raw / 500.0f;

            const int modes = pick_oper (key_range_oper + 11, 0);
            zone.loop = (modes & 1) != 0;
            zone.loop_until_release = (modes & 3) == 3;

            zone.offset = (int) preset->samples.size();
            zone.length = length;

            // 样本帧 → 预设 samples 的下标（数据来自 sdta/smpl）
            const auto cache_key = std::make_pair ((int) s, length);
            const auto cached = sample_cache.find (cache_key);
            if (cached != sample_cache.end())
            {
                zone.offset = cached->second.first;
                zone.length = cached->second.second;
            }
            else
            {
                if (preset->samples.size() + (size_t) length > kMaxPresetSamples)
                {
                    error = "SF2 preset too large (samples limit reached)";
                    continue;
                }

                std::vector<juce::int16> pcm ((size_t) length);
                if (! in->setPosition (_smpl_offset + s * 2)
                    || in->read (pcm.data(), length * 2) != length * 2)
                {
                    error = "SF2 sample read failed at frame " + juce::String (s);
                    continue;
                }

                preset->samples.resize (preset->samples.size() + (size_t) length);
                float* dst = preset->samples.data() + zone.offset;
                for (int i = 0; i < length; ++i)
                    dst[i] = (float) pcm[(size_t) i] / 32768.0f;

                zone.length = length;
                sample_cache[cache_key] = std::make_pair (zone.offset, length);
            }

            // 循环点：相对 zone 起点，必须落在 [1, length-1] 之内。
            int ls = (int) juce::jlimit ((juce::int64) 0, (juce::int64) length - 1, loop_start - s);
            int le = (int) juce::jlimit ((juce::int64) 0, (juce::int64) length, loop_end - s);
            if (le - ls < 8)
            {
                ls = 0;
                le = length;
            }
            zone.loop_start = ls;
            zone.loop_end = le;
            if (! zone.loop)
            {
                zone.loop_start = 0;
                zone.loop_end = length;
            }

            // 包络：SF2 的 volEnv 编号是 33..38（delay/attack/hold/decay/sustain/release），
            // 与 keyRange(43) 那一组不是同一套基准 —— 这里必须用绝对编号。
            // 第 174 轮（测评报告 P1：Rubber Bass 载入成功却全程静音）：
            // SF2 规范里**预置层的包络时间 generator 是相对偏移**，乐器层才是绝对值
            //（乐器没写时用默认 -12000）。旧实现把四层一起当绝对值相加：
            // Rubber Bass 的乐器层没写 delayVolEnv、预置层写 -3986（≈0.1s 偏移），
            // 被读成"绝对延迟 0.1 秒" —— 174 BPM 的十六分音符只有 86 ms，
            // 松键时包络还停在 delay 段（env=0）-> 整段完全静音。
            // 现在：乐器层（zone + 全局，缺省 -12000）+ 预置层（zone + 全局偏移）。
            auto env_time_oper = [&] (int oper) -> int
            {
                bool f = false;
                int inst_sum = 0;
                bool any_inst = false;
                int x = igen_at (ib, oper, f);
                if (f) { inst_sum += x; any_inst = true; }
                x = igen_at (ibag_global, oper, f);
                if (f) { inst_sum += x; any_inst = true; }
                const int inst_val = any_inst ? inst_sum : -12000;
                int preset_add = 0;
                x = pgen_at (pb, oper, f);
                if (f) preset_add += x;
                x = pgen_at (preset_global, oper, f);
                if (f) preset_add += x;
                return juce::jlimit (-32768, 8000, inst_val + preset_add);
            };
            zone.delay_sec = TimecentsToSeconds (env_time_oper (kGenDelayVolEnv));
            zone.attack_sec = TimecentsToSeconds (env_time_oper (kGenAttackVolEnv));
            zone.hold_sec = TimecentsToSeconds (env_time_oper (kGenHoldVolEnv));
            zone.decay_sec = TimecentsToSeconds (env_time_oper (kGenDecayVolEnv));
            zone.release_sec = TimecentsToSeconds (env_time_oper (kGenReleaseVolEnv));
            zone.sustain_level = SustainCentibelsToGain (sum_oper (kGenSustainVolEnv, 0));
            if (zone.sustain_level <= 0.0f)
            {
                // sustain 低于 -100 dB：SF2 允许，但会让音符"响一下就没"——
                // 保留原值（这是真实的乐器行为），只夹到 >0 防止完全静音。
                zone.sustain_level = juce::jmax (0.0001f, zone.sustain_level);
            }

            preset->zones.push_back (zone);
        }
    }

    if (preset->zones.empty())
    {
        if (error.isEmpty())
            error = "SF2 preset has no playable zones";
        return nullptr;
    }

    //==========================================================================
    // 有些库把同一层**复制 N 份**（095.7 的 Flute 就是 7 份、Trumpet 2 份，
    // 键位/力度全范围且参数逐字段相同）。这几份 zone 的采样、起点、包络完全
    // 一致 → 输出是相干的 N 倍，合并成一个 zone 把增益相加**逐样本等价**，
    // 但省掉 N-1 个 voice —— 否则一个音符就吃掉复音池的 7/32。
    //==========================================================================
    {
        auto same_zone = [] (const Sf2Zone& a, const Sf2Zone& b) -> bool
        {
            return a.key_low == b.key_low && a.key_high == b.key_high
                && a.vel_low == b.vel_low && a.vel_high == b.vel_high
                && a.root_key == b.root_key
                && a.tune_cents == b.tune_cents
                && a.scale_tuning == b.scale_tuning
                && a.pan == b.pan
                && a.loop == b.loop
                && a.loop_until_release == b.loop_until_release
                && a.offset == b.offset && a.length == b.length
                && a.loop_start == b.loop_start && a.loop_end == b.loop_end
                && a.delay_sec == b.delay_sec && a.attack_sec == b.attack_sec
                && a.hold_sec == b.hold_sec && a.decay_sec == b.decay_sec
                && a.release_sec == b.release_sec
                && a.sustain_level == b.sustain_level;
        };

        std::vector<Sf2Zone> merged;
        merged.reserve (preset->zones.size());
        for (const auto& z : preset->zones)
        {
            bool duplicate = false;
            for (auto& m : merged)
            {
                if (! same_zone (m, z))
                    continue;
                m.gain = juce::jmin (4.0f, m.gain + z.gain);
                duplicate = true;
                break;
            }
            if (! duplicate)
                merged.push_back (z);
        }
        preset->zones = std::move (merged);
    }

    if (error.isNotEmpty())
        MixLog::Log ("SF2: " + error);

    return preset;
}

//==============================================================================
// 第 158 轮：内置基础音色（内存生成，无外部文件）
//==============================================================================

namespace
{
// 一个循环周期的样本数。44100 / 168 = 262.5 Hz，比中央 C（261.6256）高 5.78 音分，
// 用 zone.tune_cents 补回来 —— 这样循环点落在样本边界上，不会每圈"咔"一下。
constexpr int kBuiltinCycleSamples = 168;
constexpr int kBuiltinCycles = 8;
constexpr double kBuiltinSampleRate = 44100.0;
constexpr double kBuiltinTuneCents = -5.78;

float BuiltinWave (int index, double phase01) noexcept
{
    switch (index)
    {
        case 0:  // 正弦：纯净、也便于探针用自相关量音高
            return (float) std::sin (phase01 * juce::MathConstants<double>::twoPi);
        case 1:  // 三角
        {
            const double p = phase01 < 0.5 ? phase01 : 1.0 - phase01;
            return (float) (4.0 * p - 1.0);
        }
        case 2:  // 锯齿
            return (float) (2.0 * phase01 - 1.0);
        default: // 方波（带一点占空比偏移，避免完全直流对称的刺耳感）
            return phase01 < 0.45 ? 0.8f : -0.8f;
    }
}
} // namespace

int BuiltinSf2PresetCount() noexcept { return 4; }

juce::String BuiltinSf2PresetName (int index)
{
    switch (index)
    {
        case 0:  return juce::String (u8"内置音色 · 正弦");
        case 1:  return juce::String (u8"内置音色 · 三角");
        case 2:  return juce::String (u8"内置音色 · 锯齿");
        case 3:  return juce::String (u8"内置音色 · 方波");
        default: return juce::String (u8"内置音色");
    }
}

std::shared_ptr<const Sf2PresetData> BuildBuiltinSf2Preset (int index)
{
    const int wave = juce::jlimit (0, BuiltinSf2PresetCount() - 1, index);

    auto preset = std::make_shared<Sf2PresetData>();
    preset->sample_rate = kBuiltinSampleRate;
    preset->name = BuiltinSf2PresetName (wave);
    preset->bank = 0;
    preset->program = wave;

    const int total = kBuiltinCycleSamples * kBuiltinCycles;
    preset->samples.resize ((size_t) total);
    const float amp = wave >= 2 ? 0.45f : 0.6f;
    for (int i = 0; i < total; ++i)
    {
        const double phase = (double) (i % kBuiltinCycleSamples) / (double) kBuiltinCycleSamples;
        float v = amp * BuiltinWave (wave, phase);
        // 前 64 个样本淡入：循环点在 336，起音段落不进循环，但避免起音爆音。
        if (i < 64)
            v *= (float) i / 64.0f;
        preset->samples[(size_t) i] = v;
    }

    Sf2Zone zone;
    zone.key_low = 0;
    zone.key_high = 127;
    zone.vel_low = 0;
    zone.vel_high = 127;
    zone.root_key = 60;
    zone.tune_cents = kBuiltinTuneCents;
    zone.scale_tuning = 1.0;
    zone.gain = 1.0f;
    zone.pan = 0.0f;
    zone.loop = true;
    zone.loop_until_release = false;
    zone.offset = 0;
    zone.length = total;
    zone.loop_start = kBuiltinCycleSamples * 2;
    zone.loop_end = total;
    zone.delay_sec = 0.0;
    zone.attack_sec = 0.004;
    zone.hold_sec = 0.0;
    zone.decay_sec = 0.15;
    zone.sustain_level = 0.92f;
    zone.release_sec = 0.35;
    preset->zones.push_back (zone);

    return preset;
}

} // namespace august
