#pragma once

#include <JuceHeader.h>
#include <map>
#include <vector>

//==============================================================================
// 混音节点图模型（混音数据模型 + 全局 DSP 图基础）。
// 模型层只描述拓扑（节点 / 引脚 / 连线 / 广播注册表），
// 实际 DSP 由 MixEngine 解释执行（Model 与 Engine 严格分离）。

namespace august {

//==============================================================================
// 全局唯一节点 ID（模型层）。引擎层将其映射到 AudioProcessorGraph::NodeID。
using MixNodeID = juce::int64;
constexpr MixNodeID kInvalidNodeID = 0;
constexpr int kAudioChannelsPerPin = 2;   // 音频引脚默认 = 立体声（2 个连续物理通道）

//==============================================================================
// 节点类型。
enum class MixNodeType : int
{
    kAudioIn = 0,          // 设备音频输入（轨道图入口）
    kMidiIn,               // 设备 MIDI 输入（乐器轨图入口）
    kTrackAudioOut,        // 轨道输出（音量/声像固定位于其内部，FaderInsertionPoint）
    kPluginFX,             // VST3 效果器
    kPluginInstrument,     // VST3 乐器
    kBroadcastSender,      // 广播发送器
    kBroadcastReceiver,    // 广播接收器
    kGroupAudioIn,         // 组轨道输入（汇总子级轨道信号，）
    kGroupAudioOut,        // 组轨道输出（等价于 TrackAudioOut，）
    // ---- 内置 DSP 节点（枚举值必须追加在末尾，保持旧工程序列化稳定）----
    kCombine,              // com  合并（n 入 1 出，每入独立增益权重）
    kSplit,                // sep  分离（立体声 -> L/R 两个单声道）
    kCrossover,            // spl  分频（1 入 n 出，Linkwitz-Riley 24dB/oct）
    kSwap,                 // chg  交换（左右声道互换）
    kMonoFold,             // mono 折叠（(L+R)×0.5）
    kVolumeLin,            // vol  线性音量（倍率 0..2）
    kVolumeDB,             // vol  分贝音量（-inf..+24dB）
    kBalance,              // bal  衰减式立体声平衡
    kPan,                  // pan  声相（单声道恒功率 / 立体声位移）
    kDelayMs,                // delay 毫秒延迟
    kDelayBeats,             // delay 节拍同步延迟
    kMeter,                  // meter 电平表（真峰值 + RMS，直通）
    kProbe,                  // probe 探针（直通 + 监听开关）
    kEnv,                    // env 包络（音符/片段触发的一次性增益包络，）
    // ---- （用户问题 6）：追加在末尾，保持旧工程序列化稳定 ----
    kPitch,                  // pitch 变调（1 入 1 出，参数：音分 -2400..+2400）
    kAudioInput,             // a-in 图内音频入口（参数：输入增益 dB）
    kAudioOutput,            // a-out 图内音频出口（参数：输出增益 dB）
    // ---- 追加在末尾 ----
    kFader,                  // fader 音量 + 声像（1 入 1 出；每轨的推子就是这个节点）
    // ---- 追加在末尾，保持旧工程序列化稳定 ----
    kPolarity,               // inv 极性翻转（1 入 1 出；把波形整体乘 -1 = 相位翻转 180°）
    // ---- Delay 语义修正。旧 kDelayMs/kDelayBeats 的值**保持不动** ----
    // 用户：Delay 是"把音频信号存起来、等一段时间再释放"，不是常规 Delay（回声）效果。
    // 旧的回声节点在加载时迁移成 kHoldMs/kHoldBeats（见 ProjectModel.cpp 的 MigrateLegacyNodes）。
    kHoldMs,                 // hold 暂存释放（毫秒）
    kHoldBeats,              // hold 暂存释放（拍）
    // ---- MIDI 事件处理节点族（枚举值一律追加在末尾）----
    kMidiTranspose,          // 升降半音（NoteOn/NoteOff 成对移调，避免挂音）
    kMidiNormalize,          // 归一化：统一所有输入 MIDI 的音高与力度
    kMidiSender,             // 按标签广播 MIDI 信号（跨图/跨轨）
    kMidiReceiver,           // 按标签接收 MIDI 信号
    // ---- （批次 1）：内置混音处理三件套。追加在末尾，保持旧工程序列化稳定 ----
    kEq,                     // eq   三段均衡（低架 / 中峰 / 高架）
    kCompressor,             // comp 压缩器（阈值/比率/启动/释放/拐点/补偿增益，零延迟）
    kReverb,                 // rvrb 混响（房间/阻尼/预延迟/宽度/干湿）
    // ---- （批次 4）：内置采样器。追加在末尾，保持旧工程序列化稳定 ----
    kSampler,                // samp 采样器（单采样槽 + 键位映射 + 移调 + ADSR + 循环）
    // ---- 原生 SF2 采样器（多 zone 键位/力度分区 + 循环 + 音量包络）----
    kSf2,                    // sf2  SoundFont 2 播放器（bank/program 存在节点 plugin）
    // ---- 内置乐器 3x Osc（三振荡器 + ADSR）。追加在末尾，保持存盘稳定 ----
    kOsc3,                   // osc3 三振荡器（波形 / 音量 / 半音偏移各一路 + ADSR）
    // ---- 内置乐器 Bit Invader（手绘波表 + 采样保持量化）。追加在末尾 ----
    kBitInvader,             // bwave 波表合成器（画波形、周期量化）
    // ---- （用户："做内置limiter"）：内置限幅器。追加在末尾，保持旧工程序列化稳定 ----
    kLimiter                 // limiter 限幅器（阈值/释放/补偿增益，零延迟砖墙限幅）
};

// 内置 DSP 节点（非插件/非 IO 骨架节点）。
bool IsUtilityNodeType (MixNodeType type) noexcept;

// 内置 DSP 节点参数定义：名称 / 物理值域 / 步进 / 默认值 / 单位。
struct NodeParamDef
{
    juce::String name;
    double min_value = 0.0;
    double max_value = 1.0;
    double step = 0.01;
    double default_value = 0.0;
    juce::String unit;
};

// 该类型节点的参数定义表（无参数返回空）。参数数量对同类型固定：
// com 恒为 16 个增益槽（前 num_input_pins 个有效）；spl 恒为 15 个频率槽。
std::vector<NodeParamDef> GetNodeParamDefs (MixNodeType type);

// env 节点包络关键点（拍相对触发时刻；值 0..1 归一化增益）。
struct NodeEnvPoint
{
    int id = 0;
    double beat = 0.0;    // 相对触发时刻的拍
    double value = 0.0;   // 0..1 增益
};

// 节点标题默认名（UI 用）。
juce::String MixNodeTypeDefaultTitle (MixNodeType type);

//==============================================================================
// 引脚。
enum class PinKind : int
{
    kInput = 0,
    kOutput
};

// 引脚数据类型（连接校验的唯一依据）。
enum class PinDataType : int
{
    kAudio = 0,
    kMidi
};

// 引脚视觉类型（只影响 UI 绘制位置/形状，不参与类型校验）。
// 侧链输入物理上属于 Audio 通道，与主 Audio 在数据类型上等价，但 UI 上区分。
enum class PinVisualType : int
{
    kMainAudio = 0,      // 主音频（实心圆）
    kSidechainAudio,     // 侧链音频（空心圆，位于节点上方）
    kMidi                // MIDI（紫色方形）
};

// 引脚 ID：所属节点 + 节点内引脚序号。
struct MixPinID
{
    MixNodeID node_id = kInvalidNodeID;
    int pin_index = 0;

    bool operator== (const MixPinID& other) const noexcept
    {
        return node_id == other.node_id && pin_index == other.pin_index;
    }
    bool operator!= (const MixPinID& other) const noexcept { return ! (*this == other); }
    bool operator< (const MixPinID& other) const noexcept
    {
        return node_id != other.node_id ? node_id < other.node_id : pin_index < other.pin_index;
    }
};

// 引脚模型。
// physical_channel：物理通道起始索引，由引擎层解释——
// 音频引脚 = 立体声（占用 physical_channel 与 +1 两个连续通道）；
// 主输入 L/R = 0/1，侧链输入 L/R = 2/3；
// MIDI 引脚不使用该值（引擎固定使用 AudioProcessorGraph::midiChannelIndex）。
struct MixPin
{
    MixPinID id;
    MixNodeID node_id = kInvalidNodeID;   // 所属节点（与 id.node_id 一致）
    PinKind kind = PinKind::kInput;
    PinDataType data_type = PinDataType::kAudio;
    PinVisualType visual_type = PinVisualType::kMainAudio;
    int physical_channel = 0;
    // 引脚通道数（立体声引脚 = 2；sep 的输出为单声道引脚 = 1，
    // 物理通道逐引脚错开）。连接映射按此值逐通道建立。
    int num_channels = kAudioChannelsPerPin;
};

//==============================================================================
// 插件节点信息：PluginDescription 等价字段 + 状态字符串。
// 内置乐器使用 format "builtin"（identifier "builtin:august-instrument"）。
struct MixNodePluginInfo
{
    juce::String name;               // 插件名（节点标题默认用它）
    juce::String format;             // "VST3" / "builtin"
    juce::String identifier;         // 文件路径或内置标识
    int uid = 0;
    juce::String state;              // base64 插件状态（保存/恢复用）
    bool valid = true;               // 加载失败标记（节点红色保留）

    bool IsSet() const noexcept { return name.isNotEmpty(); }
    bool IsBuiltin() const noexcept { return format == "builtin"; }
};

//==============================================================================
// Bit Invader 波表常量与默认波形。
// 波表点数固定 64：足够画出一个可辨认的波形，又小到能在节点卡上逐点绘制、
// 在乐器界面里逐点拖动（点数过多会太密，鼠标画不准）。
//==============================================================================
constexpr int kBitInvaderTableSize = 64;

// 默认波形 = 锯齿（有谐波、一听就知道在响；正弦太"素"，用户会以为没接上）。
inline std::vector<float> BitInvaderDefaultWave()
{
    std::vector<float> table ((size_t) kBitInvaderTableSize, 0.0f);
    for (int i = 0; i < kBitInvaderTableSize; ++i)
        table[(size_t) i] = 2.0f * (float) i / (float) (kBitInvaderTableSize - 1) - 1.0f;
    return table;
}

//==============================================================================
// （用户："让 fader 上的 vol 是百分比而不是分贝"）。
// 内部一律保持 dB 运算与存储：DSP 数学、自动化曲线、老工程的 param_values
// 都不动（改量纲 = 老工程全部走音）。只在**界面读数**上换成线性增益百分比：
// 0 dB = 100%      +6 dB = 200%      -60 dB（下限）= 0%
// 为什么不做成"参数单位改成 %"：推子的量程上下限、自动化关键点、MCP 工具
// 全按 dB 存的，换单位会让这些全部对不上。
//==============================================================================
inline bool IsFaderVolumeParam (MixNodeType type, int param_index) noexcept
{
    return type == MixNodeType::kFader && param_index == 0;
}

inline double FaderPercentFromDb (double db) noexcept
{
    if (db <= -59.95)
        return 0.0;
    return juce::jlimit (0.0, 200.0, juce::Decibels::decibelsToGain (db, -60.0) * 100.0);
}

inline double FaderDbFromPercent (double pct) noexcept
{
    if (pct <= 0.0)
        return -60.0;
    return juce::jlimit (-60.0, 6.0206,
                         juce::Decibels::gainToDecibels (
                             juce::jlimit (0.0, 2.0, pct / 100.0), -60.0));
}

inline juce::String FormatFaderPercent (double db)
{
    const double pct = FaderPercentFromDb (db);
    if (pct < 0.05)
        return juce::String ("0%");
    if (pct < 1.0)
        return juce::String (pct, 1) + "%";      // 极小音量保留一位小数，否则全是 0%
    // 推子量程 0%..200%（上限 +6.02 dB）；显示也同步夹到 200%。
    return juce::String ((int) std::lround (juce::jlimit (0.0, 200.0, pct))) + "%";
}

// 反向：用户在数值框里敲百分数 → 换回 dB（不设它的话，敲 "50" 会被当成 50 dB）。
// 超过 200% 一律按 200%（+6.02 dB）处理。
inline double FaderPercentToDb (const juce::String& text)
{
    const double pct = text.retainCharacters ("0123456789.-").getDoubleValue();
    return FaderDbFromPercent (pct);
}

//==============================================================================
// 节点。
struct MixNode
{
    MixNodeID id = kInvalidNodeID;
    MixNodeType type = MixNodeType::kAudioIn;
    juce::String title;          // 显示标题（插件节点默认用插件名）
    int pos_x = 0;               // 画布坐标（UI 用，模型持久化）
    int pos_y = 0;
    int colour_argb = 0;         // 0 = 按类型默认色
    std::vector<MixPin> pins;
    // 插件节点信息（PluginFX / PluginInstrument；其他类型为空）。
    MixNodePluginInfo plugin;
    // 广播标签：BroadcastSender 的输出标签 / BroadcastReceiver 绑定的标签。
    // 空字符串 = 未设置（发送器未启用广播；接收器为直通空节点）。
    juce::String broadcast_label;
    // PreFader/PostFader 开关（默认 PreFader，保留开关数据）。
    bool pre_fader = true;
    // 内置 DSP 节点参数值（与 GetNodeParamDefs 顺序对应；持久化）。
    std::vector<double> param_values;
    // env 节点包络关键点（拍/值）+ 插值模式（0=Step 1=Linear）。
    std::vector<NodeEnvPoint> env_points;
    int env_curve_mode = 1;
    // 可调引脚数（com = 输入数 2..16；spl = 输出数 2..16；其余固定）。
    int num_input_pins = 2;
    int num_output_pins = 1;
    //==========================================================================
    // Bit Invader 的波表（kBitInvader 专用，值域 -1..+1）。
    // 为什么不像其它参数那样塞进 param_values：波表是**一张表**（默认 64 点），
    // 塞进参数列表会让 GetNodeParamDefs 生成 64 个旋钮，节点卡和乐器界面都废了。
    // 空表 = 用内置的默认波形（见 BitInvaderDefaultWave）。
    //==========================================================================
    std::vector<float> wavetable;
};

//==============================================================================
// 连接。
struct MixConnection
{
    MixPinID source;             // 源（输出）引脚
    MixPinID dest;               // 目标（输入）引脚
    PinDataType data_type = PinDataType::kAudio;   // 模型校验后确定的信号类型
};

//==============================================================================
// 结构化错误。
enum class MixErrorKind : int
{
    kNone = 0,
    kTypeMismatch,             // 数据类型不匹配（Audio 连 Midi）
    kPinNotFound,
    kPinDirection,             // 源/目标方向错误
    kNodeNotFound,
    kPluginNodeNotLoaded,      // 插件节点未注册实例
    kConnectionExists,
    kLayoutError,              // 图连接失败（通道非法 / 图拒绝）
    kBroadcastConflict,        // 广播标签冲突
    kBroadcastSourceMissing,   // 广播源不存在
    kUnsupportedNodeType,      // 引擎暂不支持该节点类型
    kInvalidArgument
};

struct MixError
{
    MixErrorKind kind = MixErrorKind::kNone;
    juce::String message;

    bool IsError() const noexcept { return kind != MixErrorKind::kNone; }

    static MixError Ok() { return {}; }
    static MixError TypeMismatch (PinDataType source_type, PinDataType dest_type);
    static MixError PinNotFound (MixNodeID node_id, int pin_index);
    static MixError PinDirection();
    static MixError NodeNotFound (MixNodeID node_id);
    static MixError PluginNodeNotLoaded (MixNodeID node_id);
    static MixError ConnectionExists (const MixPinID& source, const MixPinID& dest);
    static MixError LayoutError (const juce::String& detail);
    static MixError BroadcastConflict (const juce::String& label, int existing_track_id);
    static MixError BroadcastSourceMissing (const juce::String& label);
    static MixError UnsupportedNodeType (MixNodeType type);
    static MixError InvalidArgument (const juce::String& detail);
};

juce::String MixNodeTypeName (MixNodeType type);
juce::String PinDataTypeName (PinDataType type);

//==============================================================================
// 类型校验规则：Audio 只能连 Audio；Midi 只能连 Midi。
// 侧链通道物理上属于 Audio 通道，与主 Audio 在数据类型上等价（UI 上区分）。
// 返回 kNone 表示合法，否则返回结构化错误。
MixError ValidateConnectionTypes (PinDataType source_type, PinDataType dest_type);

//==============================================================================
// 按节点类型创建标准引脚定义（引擎在 Sync 时对插件节点按实际通道调整）。
std::vector<MixPin> CreatePinsForType (MixNodeID node_id, MixNodeType type);
// 按节点实例创建引脚（com/spl 按可调引脚数生成）。
std::vector<MixPin> CreatePinsForNode (const MixNode& node);

//==============================================================================
// 广播注册表：全局广播标签表 label -> BroadcastSourceInfo（源轨道 ID / 源节点 ID / 信号类型）。
// 支持注册 / 注销 / 冲突检测；广播接收器保存 label（使用）。
struct BroadcastSourceInfo
{
    int source_track_id = 0;
    MixNodeID source_node_id = kInvalidNodeID;
    PinDataType signal_type = PinDataType::kAudio;
};

class BroadcastRegistry final
{
public:
    // 注册（更新）标签。标签已存在且源不同时：
    // allow_overwrite=false → 返回冲突错误，保留原条目；
    // allow_overwrite=true  → 覆盖（UI 提示"标签冲突"后由用户确认覆盖）。
    MixError Register (const juce::String& label, const BroadcastSourceInfo& info,
                       bool allow_overwrite = false);

    // 注销：仅当当前源的 node_id 与 source_node_id 一致时移除（防误删其他源）。
    bool Unregister (const juce::String& label, MixNodeID source_node_id);

    // 注销某轨道上的全部标签（轨道删除时调用）。
    void UnregisterTrack (int track_id);

    bool GetSource (const juce::String& label, BroadcastSourceInfo& out_info) const noexcept;
    bool HasLabel (const juce::String& label) const noexcept;
    int GetNumLabels() const noexcept { return (int) _entries.size(); }
    juce::StringArray GetLabels() const;
    const std::map<juce::String, BroadcastSourceInfo>& GetEntries() const noexcept { return _entries; }
    void Clear() noexcept { _entries.clear(); }

private:
    std::map<juce::String, BroadcastSourceInfo> _entries;
};

//==============================================================================
// FaderInsertionPoint：每轨音量 / 声像在 DSP 链中固定位于 TrackAudioOut 节点之前
// （即 TrackAudioOut 内部、输出总线之前）。
// 仅定义常量与注释；在 TrackOutProcessor 内实现 gain/pan DSP，
// 由轨道头推子 / 属性面板双向控制其参数。
enum class FaderInsertionPoint : int
{
    kBeforeTrackAudioOut = 0
};

// TrackAudioOut 节点参数索引（TrackOutProcessor 内，生效）。
enum class TrackOutParam : int
{
    kGain = 0,   // 音量 0..1
    kPan         // 声像 -1..1
};

} // namespace august
