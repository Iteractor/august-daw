#pragma once

#include <JuceHeader.h>
#include <vector>

namespace august::NoteEdit
{

//==============================================================================
// 钢琴窗量化 / 切分 / 人性化（第 19 轮，用户问题 7/8）。
// 第 83 轮 B6：本文件从来没有"统一音量/统一力度"的纯函数入口 —— 该功能一直
// 只在 PianoRollComponent::ApplyUniformVelocity 里（本轮连同按钮一起删除），
// 故此处没有可删的入口，所有纯函数保持不动、UI 也不再暴露该功能。
// 第 83 轮 B22：钢琴窗「切割」按钮复用下面的 SplitNoteAtGrid / SplitNoteAtBeat。
//
// 这些是**纯函数**：只做数学，不碰模型、不碰 UI。好处有两个：
//   1. 可以在 ModelTest 里做确定性回归（量化最容易在边界上出错）；
//   2. PianoRollComponent 只负责"取选中音符 -> 调用 -> 写回模型"，
//      交互代码不会被算法细节淹没。
//
// 约定：
//   - beat 一律是**相对片段起点**的拍（与 Note 节点的 startBeat 同义）；
//   - unit 是网格单位（拍），由 ProjectModel::GetGridUnitBeatsFor 提供；
//   - 所有输出的 beat 都被钳到 >= 0。

//==============================================================================
// 量化（用户问题 7）：把音符起点对齐到当前网格。
//
// strength（0..1）：量化强度。1 = 完全对齐到网格；0.5 = 只走一半距离
// （保留一点演奏的"人味"，主流 DAW 的 Quantize Strength）。
// quantize_lengths：是否把音符长度也按网格量化（至少一个网格单位）。
//
// 返回每个音符新的 start_beat（长度量化结果另见 QuantizeLengths）。
struct QuantizeResult
{
    double start_beat = 0.0;
    double length_beats = 0.0;
};

QuantizeResult QuantizeNote (double start_beat, double length_beats, double unit,
                             double strength, bool quantize_lengths);

//==============================================================================
// 按当前网格切分（用户问题 7 的"按照当前网格切分所有音符"）：
// 把音符按网格线拆成若干等长/不等长的小段。
//
// 例：unit = 0.25（十六分音符），note = [0.1, 0.9) 覆盖网格线 0.25/0.5/0.75，
// 于是拆成 [0.1,0.25) [0.25,0.5) [0.5,0.75) [0.75,0.9) 四段。
// 起点已经落在网格线上的音符不受影响（返回空 = 无需切分）。
//
// 返回切分后的片段列表（按时间升序）；不需要切分时返回只含原音符的一项。
struct NoteSegment
{
    double start_beat = 0.0;
    double length_beats = 0.0;
};

std::vector<NoteSegment> SplitNoteAtGrid (double start_beat, double length_beats, double unit);
// 在**指定拍**把音符切成两段（用户问题 8：点击音符就切开）。
// cut_beat 落在音符内部才切；否则返回只含原音符的一项。
std::vector<NoteSegment> SplitNoteAtBeat (double start_beat, double length_beats, double cut_beat);
// 最小可切分长度（短于此长度不再产生新的碎片，避免鼠标快移时炸出成百上千段）。
constexpr double kMinSegmentBeats = 0.015625;   // 1/64 拍

//==============================================================================
// 人性化（用户问题 7 的"人性化"）：给每个音符加一点确定的微偏移。
//
// 刻意**不用随机数**：同一组参数必须得到同一结果，否则
//   ① 撤销/重做、保存/重新加载后音符会"自己动"；
//   ② 回归测试无法断言。
// 因此用音符 id 做哈希当"伪随机源"——听起来像随机，但完全可复现。
//
// 【第 20 轮·用户问题 2】人性化必须可控、且**不得制造重叠**：
//   · strength 是 0..1 的总强度旋钮（0 = 完全不动）——用户要能控制人性化程度；
//   · 时间抖动会被"同音高邻居"的边界夹住：不再越过前一个同音高音符的结束，
//     也不越过后一个同音高音符的开始。旧实现只按 id 抖动，结果是把首尾相接的
//     同音高音符搓成重叠（合成器只认一个音，听起来就是丢音）。
//     这是"人性化不应该导致音符重叠"这条要求的落地点。
//
// timing_beats  ：时间抖动幅度（拍，±timing_beats/2 × strength）
// velocity_delta：力度抖动幅度（±velocity_delta/2 × strength，结果钳到 0..1）
// strength      ：0..1 整体强度（0 = 不变）
// prev_end_beat ：同音高前一个音符的结束拍（-inf = 没有前一个）；起点不得早于它
// next_start_beat：同音高后一个音符的开始拍（+inf = 没有后一个）；
//                  起点 + 长度不得超过它
struct HumanizeResult
{
    double start_beat = 0.0;
    double length_beats = 0.25;
    double velocity = 0.8;
    // 是否因为相邻音符而被迫放弃了时间抖动（UI 可据此提示"已保护不重叠"）。
    bool timing_clamped = false;
};

HumanizeResult HumanizeNote (int note_id, double start_beat, double length_beats,
                             double velocity, double timing_beats, double velocity_delta,
                             double strength,
                             double prev_end_beat = -1.0e18,
                             double next_start_beat = 1.0e18);

// 把"抖动值"限定在 [-1, 1] 的确定性伪随机（由 seed 与 salt 决定）。
double DeterministicNoise (int seed, int salt) noexcept;

//==============================================================================
// 第 84 轮（用户 9）：**结构化人性化**。
//
// 为什么不再用纯随机：研究（GrooVAE / Groove MIDI Dataset，ICML 2019）明确指出
// "对时间和力度加高斯噪声"在听感测试里几乎没有效果，真人演奏的偏差是**有结构**的：
//   · 拍位：强拍偏重、弱拍偏轻；on-beat 音符统计上略**晚**，off-beat 略**早**
//   · 音高：和弦/旋律里高音通常比低音轻一点；上行轮廓渐强、下行渐弱
//   · 和弦：钢琴/吉他的和弦几个音**很少同时发声** —— 按音高顺序依次延迟就是扫弦
//   · 力度：相邻重复音不会用完全相同的力度
// 下面的实现只用了这些**公开结论**，代码是自己写的（不引入任何第三方代码/数据，
// 与项目 AGPL-3.0 许可相容）。
//
// 参数分成"结构性"（拍位重音、音高轮廓、扫弦方向）和"抖动幅度"（timing / velocity），
// 用户可分别调，这正是用户要求的"单独可以修改声音、位置偏移的变化幅度"。
//==============================================================================
struct HumanizeParams
{
    double timing_beats = 0.02;      // 时间偏移幅度（拍，会再乘 strength）
    double velocity_amount = 0.10;   // 力度偏移幅度 0..1
    double strum_beats = 0.0;        // 和弦扫弦：相邻音的间隔（拍），0 = 不扫弦
    int direction = 0;               // 0 = 随机，1 = 上行（低音先），2 = 下行（高音先）
    bool accent_by_beat = true;      // 强拍加重、弱拍减轻
    bool shape_by_pitch = true;      // 上行渐强 / 下行渐弱
    bool offbeat_early = true;       // on-beat 稍晚 / off-beat 稍早（研究结论）
};

struct HumanizeContext
{
    double beats_per_bar = 4.0;
    int chord_index = 0;      // 同一开始拍上按音高排序后的序号（0 起）
    int chord_count = 1;      // 该和弦有几个音
    double pitch_center = 60.0;   // 片段内的中位音高（算轮廓用）
};

HumanizeResult HumanizeNoteExpressive (int note_id, double start_beat, double length_beats,
                                       double velocity, int pitch,
                                       const HumanizeParams& params, double strength,
                                       const HumanizeContext& context,
                                       double prev_end_beat = -1.0e18,
                                       double next_start_beat = 1.0e18);

} // namespace august::NoteEdit
