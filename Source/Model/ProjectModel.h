#pragma once

#include <JuceHeader.h>
#include "Mix/NodeGraphModel.h"
#include "Model/MacroModel.h"
#include "Model/CcCurves.h"
#include "Model/TempoMap.h"
#include "Model/AutomationCurve.h"
#include <map>
#include <unordered_map>

namespace august {

//==============================================================================
// 轨道类型：音频轨 / 乐器轨 / Pattern 轨道 / 自动化曲线轨道（第 9 轮 P2-6）。
// kGroup 已废弃（第 8 轮：组不再是轨道，由 Groups 树管理；枚举值保留兼容旧工程）。
enum class TrackType : int
{
    kAudio = 0,
    kInstrument,
    kGroup,
    kPattern,
    kAutomation = 4
};

//==============================================================================
// 网格细分：控制编辑区/钢琴窗的网格线与吸附粒度。
// 第 15 轮修正（用户问题 1）：取值改为"音值"语义——分母为 4 的音符（四分音符）
// 等于 1 拍。此前 kGrid1_4 = 0.25 拍（= 十六分音符），导致 UI 上写 "1/4" 却
// 显示/吸附成十六分音符网格，且没有比 1/64 拍更细的档位可供小于十六分音符的吸附。
// 枚举顺序（= 序列化到 .jhost 的整数值）保持不变，仅重新解释拍值。
enum class GridDivision : int
{
    kGrid1_2 = 0,      // 二分音符（2 拍）
    kGrid1_4,          // 四分音符（1 拍）
    kGrid1_8,          // 八分音符（0.5 拍）
    kGrid1_16,         // 十六分音符（0.25 拍）
    kGrid1_32,         // 三十二分音符（0.125 拍）
    kGridTriplet,      // 八分三连音（1/3 拍）
    kGridDotted,       // 附点八分音符（0.75 拍）
    kGrid1_64,         // 六十四分音符（0.0625 拍，第 9 轮 P3-9）
    kGrid1_32T,        // 十六分三连音（1/6 拍，第 15 轮：补全三连音细分）
    // ---- 第 24 轮（用户要求"允许使用更细的网格"）：只追加在末尾，保持旧工程序列化稳定 ----
    kGrid1_128,        // 一百二十八分音符（1/32 拍 = 0.03125）——快速 hi-hat / 鼓花
    kGrid1_64T,        // 六十四分三连音（1/24 拍 ≈ 0.041667）
    kGrid1_128T,       // 一百二十八分三连音（1/48 拍 ≈ 0.020833）——最细三连音档
    // ---- 第 170 轮（用户："删掉 swing 系列，只留二分 / 三分，再加五分音"）：追加在末尾 ----
    kGrid1_8Q,         // 八分五连音（5 个占 4 个八分 = 0.4 拍）
    kGrid1_16Q,        // 十六分五连音（0.2 拍）
    kGrid1_32Q         // 三十二分五连音（0.1 拍）
};

//==============================================================================
// 工程核心模型，基于 ValueTree 保存，便于后续序列化与 Undo/Redo。
// 顶层属性：
//   bpm              : double   当前 BPM
//   timeSigNum       : int      拍号分子
//   timeSigDen       : int      拍号分母
//   playing          : bool     是否处于播放状态
//   playheadBeats    : double   播放头位置（拍，音频线程更新，UI 线程读取）
// 顶层子节点：
//   Tracks           : 轨道列表，每个子节点为一条轨道。
//   轨道属性：
//     id             : int      唯一轨道编号
//     name           : String   轨道名称
//     type           : int      轨道类型（TrackType）
//     colour         : int      轨道颜色（ARGB）
//     volume         : double   音量 0..1
//     pan            : double   Pan -1..1
//   轨道子节点：
//     Clips          : 片段列表，每个子节点为一个 Clip（音频或 MIDI 片段共用）。
//   片段属性：
//     id             : int      唯一片段编号
//     startBeat      : double   开始拍
//     lengthBeats    : double   长度（拍）
//     filePath       : String   音频文件路径（MIDI 片段为空）
//     fileName       : String   原始文件名（MIDI 片段为 "MIDI"）
//   片段子节点（MIDI 片段才有）：
//     Notes          : 音符列表，每个子节点为一个 Note。
//   音符属性：
//     id             : int      唯一音符编号
//     pitch          : int      MIDI 音高 0..127
//     startBeat      : double   相对片段起点的开始拍
//     lengthBeats    : double   长度（拍）
//     velocity       : double   力度 0..1
class ProjectModel final : public juce::ValueTree::Listener
{
public:
    ProjectModel();
    ~ProjectModel() override;

    juce::ValueTree GetState() const noexcept { return _state; }

    void SetBpm(double bpm);
    double GetBpm() const noexcept { return _bpm.load(); }

    //==========================================================================
    // 第 141 轮：速度 / 拍号标记（时间轴上的标记）。
    //
    // 语义：根属性 bpm / timeSigNum / timeSigDen 仍然是"0 拍那一段"的速度与拍号
    // （旧工程、旧代码路径全部照旧）；TempoMap 子节点里只存**拍 > 0 的标记**。
    // 因此没有标记时下面所有查询都退化成"整首一个速度"，与旧行为完全一致。
    //==========================================================================
    const TempoMap& GetTempoMap() const noexcept { return _tempo_map; }
    // 第 157 轮：把 BPM 自动化也积分进去的拍↔秒曲线。时间轴、秒轴小节线和
    // none 片段的读指针都必须走它，不能直接用 TempoMap::SecondsAt（那只含标记）。
    const TempoCurve& GetTempoCurve() const noexcept { return _tempo_curve; }
    // 第 174 轮：从 start_beat 起经过 seconds 秒后对应的拍数（按速度曲线积分，不是根 BPM）。
    // 音频片段长度换算统一走这里 —— 落点在有 BPM 标记/自动化的段落时才不会算短。
    double BeatsForSecondsAtBeat (double start_beat, double seconds) const noexcept;
    // 标记（拍 > 0）列表，给 UI 直接遍历。
    std::vector<TempoPoint> GetTempoMarkers() const;
    // 在 beat 处放/改一个标记（beat <= 0 会被夹到 1/64 拍）。
    void SetTempoMarker (double beat, double bpm, int num, int den);
    void RemoveTempoMarker (double beat);
    // 把标记从 from 移到 to（拖动用；to 已存在时合并到 to）。
    void MoveTempoMarker (double from, double to);

    //==========================================================================
    // 第 147 轮：结构标记（Markers）—— 工程级"段落"标记（副歌从 32 小节开始…）。
    // 存储照抄 TempoMarker 的模式：根下 Markers 子节点，每项一个 Marker 子节点
    // （id / beat / name / colour）。没有标记的工程没有这个节点，所有查询返回空。
    //==========================================================================
    struct MarkerPoint
    {
        int id = 0;
        double beat = 0.0;
        juce::String name;
        int colour_index = 0;   // 0..5 识别色
    };
    // 添加标记，返回 id。name 为空时自动填默认名（"标记 N"，N = 全局计数）。
    int AddMarker (double beat, const juce::String& name, int colour_index = 0);
    void RemoveMarker (int marker_id);
    void MoveMarker (int marker_id, double new_beat);
    void SetMarkerName (int marker_id, const juce::String& name);
    void SetMarkerColour (int marker_id, int colour_index);
    int GetMarkerCount() const;
    // 按 beat 升序返回全部标记。名字可能为空（UI 显示时回退"标记 <id>"）。
    std::vector<MarkerPoint> GetMarkers() const;
    // 命中测试：beat 附近（± tolerance_beats）最近的标记 id；没有返回 -1。
    int GetMarkerIdAt (double beat, double tolerance_beats) const;

    //==========================================================================
    // 第 147 轮：用户循环选区（标尺上拖出的**持久**循环区）。
    // 与引擎的"焦点循环"（PlayPattern/PlaySegment 隐式，非持久）分开：
    // 选区存进工程（保存/加载），引擎侧由 AudioEngine 同步到 SetLoopRegion。
    //==========================================================================
    // 设置选区（start > end 时自动交换；夹到 [0, 工程内容末尾]）。
    // 长度 < 0.25 拍或夹取后非法 → 视为非法，清除选区。
    void SetUserLoopRegion (double start_beat, double end_beat);
    void ClearUserLoopRegion();
    bool HasUserLoopRegion() const;
    // 返回 {start, end}；无选区时返回 {0, 0}。
    std::pair<double,double> GetUserLoopRegion() const;

    double GetBpmAtBeat (double beat) const noexcept { return _tempo_map.BpmAt (beat); }
    double GetBeatsPerBarAt (double beat) const noexcept { return _tempo_map.BeatsPerBarAt (beat); }
    // 控制播放头所在那一段的速度/拍号（顶栏输入框改的就是它）。
    void SetBpmAtPlayhead (double bpm);
    void SetTimeSigAtPlayhead (int num, int den);

    // 渲染 BPM（第 12 轮）：播放期间 BPM 自动化驱动的实时值，仅原子写入
    // （音频线程调用，不碰 value tree / undo），UI 线程定时读取反馈到输入框。
    void SetRenderBpm (double bpm) noexcept { _render_bpm.store (juce::jlimit (1.0, 999.0, bpm)); }
    double GetRenderBpm() const noexcept { return _render_bpm.load(); }

    void SetTimeSigNum(int num);
    int GetTimeSigNum() const noexcept { return _time_sig_num; }

    void SetTimeSigDen(int den);
    int GetTimeSigDen() const noexcept { return _time_sig_den; }

    void SetGridDivision (GridDivision division);
    GridDivision GetGridDivision() const noexcept { return _grid_division; }

    // 网格单元对应的拍数（用于吸附与网格绘制）。
    double GetGridUnitBeats() const noexcept;

    // 网格档位的显示名（音值 + 拍数，第 15 轮）。
    // 全部网格 UI（时间线/钢琴窗/自动化/env）共用本函数，避免各处各写一份标签
    // 导致显示与实际吸附粒度不一致（用户问题 1 的根因之一）。
    static juce::String GetGridDivisionName (GridDivision division);
    // 指定档位对应的拍数（钢琴窗本地网格用；与 GetGridUnitBeats 同一实现）。
    static double GetGridUnitBeatsFor (GridDivision division) noexcept;
    // 网格档位总数（下拉框编号 = 枚举值 + 1）。
    static int GetNumGridDivisions() noexcept;
    // 第 170 轮：菜单里只显示二分 / 三分 / 五分音；旧的附点档保留给老工程读取，不再列出。
    static bool IsGridDivisionVisible (GridDivision division) noexcept;

    void SetPlaying(bool playing);
    bool IsPlaying() const noexcept { return _playing.load(); }

    // 播放头由音频线程更新，用原子量避免数据竞争。
    void SetPlayheadBeats(double beats) noexcept { _playhead_beats.store(beats); }
    double GetPlayheadBeats() const noexcept { return _playhead_beats.load(); }

    //==============================================================================
    // 轨道管理
    juce::ValueTree GetTracksTree() const noexcept { return _state.getChildWithName ("Tracks"); }
    int GetNumTracks() const noexcept;
    juce::ValueTree GetTrack (int track_id) const noexcept;
    // 任意位置查找轨道（主树 + pattern 嵌套轨道；组/主树轨道优先）。
    // pattern 内轨道与外部轨道一致（第 10 轮）：有完整节点图/混音能力。
    juce::ValueTree GetTrackAnywhere (int track_id) const noexcept;
    // 该嵌套轨道所属的 pattern 片段 id（主树轨道/组返回 0）。
    int GetPatternClipOfTrack (int track_id) const noexcept;
    // 片段所属的主树轨道 id（pattern 内片段返回其父 pattern 轨道；找不到返回 -1）。
    int GetTrackOfClip (int clip_id) const noexcept;
    int AddTrack (TrackType type);
    void RemoveTrack (int track_id);
    //==========================================================================
    // 第 156 轮（用户："让我可以复制轨道，会一并复制上面的所有片段和节点图"）：
    // 复制一条轨道（片段 + 节点图 + 参数 + 自动化绑定），返回新轨道 id（失败 0）。
    //   · 新轨道插在源轨道**后面**，名字加"副本"；
    //   · 片段 id 全部重新分配（全局唯一），automation 目标串按新轨/新节点重写；
    //   · 节点图深拷贝（NodeGraphModel::CloneInto，节点与引脚 ID 全部重分配）。
    // pattern 轨道不支持（它自带一个关联组与内嵌轨道图，复制会牵出组 ID 空间问题）——
    // 调用方拿到 0 时应提示用户"pattern 轨道请复制片段"。
    //==========================================================================
    int DuplicateTrack (int track_id);

    //==========================================================================
    // 第 161 轮（用户 P0-1：MIDI 循环录音要像音频一样"每圈一条新轨"）：
    // 复制一条轨道（节点图/乐器/效果器全带上）**但不带片段**。
    // 复用 DuplicateTrack 的成熟路径（节点 ID 重分配、引脚重写、撤销事务），
    // 然后清空片段并改名 —— 这样新轨上有同一个乐器，录进来的音符立刻有声。
    // track 类型不支持复制（pattern/automation）时返回 0。
    //==========================================================================
    int AddTrackCopyWithoutClips (int source_track_id, const juce::String& new_name);
    // 上移/下移轨道（列表与 lane 顺序）。
    void MoveTrack (int track_id, int delta);
    // 第 20 轮（用户问题 13）：把轨道移动到主树的**绝对序号**（拖动重排用）。
    // 顺序是左右两侧（轨道行 / 时间线 lane）共同的几何来源，因此这里只改主树。
    void MoveTrackToIndex (int track_id, int target_index);
    // 轨道是否可见（第 7 轮起：所在模块折叠则隐藏）。
    bool IsTrackVisible (int track_id) const noexcept;
    void SetTrackName (int track_id, const juce::String& new_name);
    void SetTrackColour (int track_id, int new_colour_argb);
    void SetTrackVolume (int track_id, double new_volume);
    void SetTrackPan (int track_id, double new_pan);
    void SetTrackMuted (int track_id, bool muted);
    void SetTrackSoloed (int track_id, bool soloed);
    bool IsTrackMuted (int track_id) const noexcept;
    bool IsTrackSoloed (int track_id) const noexcept;
    // 第 34 轮（MIDI 录制）：录音预备（armed）。录音开启且走带运行时，实时输入
    // 的音符会写进工程（引擎侧预分配缓冲 -> 停止时落成 MIDI 片段）。
    void SetTrackArmed (int track_id, bool armed);
    // 第 113 轮：鼓机模式（用 GetTrackAnywhere，pattern 内乐器轨也支持）。
    void SetTrackDrumMode (int track_id, bool enabled);
    // 第 125 轮：片段级鼓机标记。
    void SetClipDrum (int clip_id, bool enabled);
    bool IsDrumClip (int clip_id) const noexcept;
    int  FindDrumClipId (int track_id) const noexcept;
    // 第 125 轮修正：音频片段**原地**转成鼓机片段（保留 clip id / 位置，
    // 只清掉音频属性并挂上 Notes 子树）。旧实现先删后建，在音频轨上
    // AddMIDIClip 会失败（它只接受 Instrument 轨）→ 片段直接失踪。
    void ConvertAudioClipToDrumClip (int clip_id, double length_beats);
    //==========================================================================
    // 第 126 轮：片段级 CC 曲线（每条 CC 一条曲线，带关键点与缓动）。
    //==========================================================================
    CcLaneMap GetClipCcLanes (int clip_id) const;
    void SetClipCcLanes (int clip_id, const CcLaneMap& lanes);
    void SetCcCurvePoint (int clip_id, int cc, double beat, double value, int ease);
    void RemoveCcCurvePoint (int clip_id, int cc, double beat);
    //==========================================================================
    // 第 127 轮（用户："原来的声相没有被加载到曲线显示部分，但是依然生效"）：
    // 旧工程/旧操作写在**音符**上的 pan / expression 没有曲线，所以曲线区是空的，
    // 但播放侧还认得那些属性。这里把它们**搬成 CC 曲线**（CC10 / CC11）：
    //   · 只在"该 CC 还没有曲线"时迁移（不覆盖用户已经画的曲线）；
    //   · 音符属性原样保留（旧版程序读回去仍然一致）。
    //==========================================================================
    // 第 128 轮：CC 曲线的插值模式（1 = 阶梯 / 0 = 线性）。改模式会把该条曲线
    // 上所有关键点的缓动一起改成新模式（与自动化"整条曲线一个模式"一致）。
    int GetCcCurveMode (int clip_id, int cc) const;
    void SetCcCurveMode (int clip_id, int cc, int mode);

    void MigrateNoteParamsToCcCurves (int clip_id);
    void MigrateNoteParamsToCcCurves();

    // 第 117 轮：轨道纵向折叠（行高减半），与组的"折叠"是两件事。
    void SetTrackCollapsed (int track_id, bool collapsed);
    // 第 118 轮（用户："绑定成组后应该是一个整体，不能被组外的轨道插入进去"）：
    // 把任意夹在某个组中间的**非成员**轨道挪到该组块尾之后，保证组成员始终连续。
    void NormalizeModuleContiguity();
    bool IsTrackCollapsed (int track_id) const noexcept;
    bool IsTrackDrumMode (int track_id) const noexcept;
    // 第 114 轮：鼓机固定音高（0..127，缺省 36 = GM 底鼓）。
    void SetTrackDrumPitch (int track_id, int pitch);
    int GetTrackDrumPitch (int track_id) const noexcept;
    bool IsTrackArmed (int track_id) const noexcept;
    //==========================================================================
    // 第 103 轮 e（用户："拖动录音按钮到轨道头创建标记…目标只能有一个"）：
    // 全局唯一的录音目标。先把**所有**轨道（主树 + pattern 内嵌套轨）的 armed
    // 清掉，再给 track_id 打上；track_id <= 0 表示清空全部（删除标记）。
    // 返回真正被点亮的那条轨 id（0 = 现在没有目标）。
    //==========================================================================
    int  SetExclusiveArmedTrack (int track_id);
    int  GetArmedTrackId() const noexcept;
    // 第 35 轮：第一支"已点亮录音预备"的乐器轨（0 = 没有）。
    // 为什么需要：点 ● 只是开开关、**不会**选中轨道，而 MIDI 输入/录制目标原来
    // 只跟"选中轨道"走 —— 于是用户点亮了 ● 按录音，仍然被提示"请先选择轨道"。
    // 引擎在解析录制目标时用它兜底（见 AudioEngine::ResolveRecordTargetTrack）。
    int GetFirstArmedInstrumentTrackId() const noexcept;

    // 乐器轨插件信息（乐器轨专用；音频轨调用无效）。
    // record_undo=false 供引擎内部写入（加载/状态捕获），避免撤销与引擎状态不一致。
    void SetTrackPlugin (int track_id, const juce::String& plugin_name,
                         const juce::String& plugin_format_name,
                         const juce::String& plugin_identifier, int plugin_uid,
                         const juce::String& plugin_state, bool record_undo = true);
    void ClearTrackPlugin (int track_id, bool record_undo = true);
    bool HasTrackPlugin (int track_id) const noexcept;
    juce::String GetTrackPluginName (int track_id) const noexcept;
    // 插件有效性（加载失败标记为无效，之后不再自动重试加载）。
    void SetTrackPluginValid (int track_id, bool valid, bool record_undo = false);
    bool IsTrackPluginValid (int track_id) const noexcept;

    //==============================================================================
    // 片段管理（音频轨）
    juce::ValueTree GetClipsTree (int track_id) const noexcept;
    int GetNumClips (int track_id) const noexcept;
    juce::ValueTree GetClip (int clip_id) const noexcept;
    //==========================================================================
    // 第 164 轮（用户："这些说明你还是没有真的把 pattern 内和 pattern 外一视同仁"）：
    // 按 id 找轨道树 —— 主树找不到就继续找 pattern 内嵌轨道。
    //
    // 旧实现里 AddAudioClip / AddMIDIClip 只认主树（GetTrack），pattern 内必须换
    // 一套专用 API（AddAudioClipToPattern…）：于是"往哪条轨道放片段"在调用点
    // 就分叉了，粘贴/拖放/导入每条路径都要各写一遍。现在通用入口也能落到
    // pattern 内轨道，pattern 编辑器与主时间线可以共用同一段代码。
    //==========================================================================
    juce::ValueTree FindTrackTree (int track_id) const noexcept;
    int AddAudioClip (int track_id, double start_beat, double length_beats,
                      const juce::File& file_path);
    void RemoveClip (int clip_id);
    void SetClipStartBeat (int clip_id, double start_beat);
    // record_undo=false 供引擎内部写入（加载时按实际时长修正）。
    void SetClipLengthBeats (int clip_id, double length_beats, bool record_undo = true);
    //==========================================================================
    // 片段音量（第 18 轮，用户问题 2）：音频片段的声音大小。
    // 取值 0..kMaxClipGain（线性，1 = 原始音量）；缺省 1。
    // 与轨道推子（TrackAudioOut::gain）独立：片段音量只影响该片段本身，
    // 在 AudioIn 混音时逐片段乘上去；静音（0）时该片段仍完整可见、可继续调整。
    // UI：片段上滚轮 / 右键 "Clip Volume..." 输入 dB 值。
    static constexpr double kMinClipGain = 0.0;
    static constexpr double kMaxClipGain = 2.0;   // +6 dB 上限

    //==========================================================================
    // 第 59 轮（用户："Audio 的默认 fader 在调整后会被调回 0"）：
    // 轨道音量的**最大线性增益**，与推子节点 `kFader` 的 Volume 参数上限（+24 dB）对齐。
    //
    // 原来 `SetTrackVolume` 夹到 `[0, 1]`（= 0 dB），而推子节点的 Volume 量程是
    // `-60..+24` dB —— 把推子推到 0 dB 以上时，`decibelsToGain(+6)` ≈ 2.0 被夹回 1.0，
    // 推子旋钮的 30Hz 反向同步再把旋钮拉回 **0 dB**：看起来就是"调上去自己弹回 0"。
    //==========================================================================
    static constexpr double kMaxTrackVolumeDb = 24.0;
    // 第 176 轮（用户："让Fader的音量是0%到200%"）：轨道推子/模型音量上限
    // 从 +24 dB（15.85 = 1585%）收到线性 2.0（= +6.02 dB = 200%）。
    static constexpr double kMaxTrackVolumeGain = 2.0;

    void SetClipGain (int clip_id, double gain, bool record_undo = true);
    double GetClipGain (int clip_id) const noexcept;
    // 线性增益（0..kMaxClipGain）-> dB 显示文本（0 = "-inf dB"）。
    static juce::String GainToDbText (double gain);

    //==========================================================================
    // 【第 31 轮】音频片段基础编辑（切开 / 相位反转 / 淡入淡出 / 源内偏移）。
    // 全部是非破坏式属性（不改音频数据，播放时由 MixClipIntoBuffer 应用）。
    // 判定：片段是否为音频片段（有 filePath 属性）。
    bool IsAudioClip (int clip_id) const noexcept;
    // 源内偏移（拍）：播放从源文件的该位置开始（切开右半段的实现基础）。
    double GetClipSourceOffsetBeats (int clip_id) const noexcept;
    void SetClipSourceOffsetBeats (int clip_id, double offset_beats);
    // 相位反转（polarity invert）：输出取反，用于对齐反相录音/合并叠加。
    bool GetClipPolarityInvert (int clip_id) const noexcept;
    void SetClipPolarityInvert (int clip_id, bool invert);
    // 淡入/淡出（拍）：按片段内相对位置做线性增益，0 = 关闭。
    double GetClipFadeInBeats (int clip_id) const noexcept;
    void SetClipFadeInBeats (int clip_id, double beats);
    // 第 94 轮（用户 4）：磁带式变速倍率（0.25 ~ 4，1 = 原速）。
    void SetClipStretchRatio (int clip_id, double ratio);
    double GetClipStretchRatio (int clip_id) const noexcept;
    double GetClipFadeOutBeats (int clip_id) const noexcept;
    void SetClipFadeOutBeats (int clip_id, double beats);

    //==============================================================================
    // 第 150 轮（用户定稿）：音频片段时间基准三模式 + 速度权威唯一入口。
    //   audioMode："wsola"（变速不变调，默认）/ "tape"（变速变调）/ "none"（不变速）。
    //   缺失时按第 148 轮 followTempo 迁移；SetClipAudioMode 同时回写 followTempo，
    //   让旧代码路径（引擎 148 轮分支、序列化）读到的布尔与新模式一致。
    juce::String GetClipAudioMode (int clip_id) const noexcept;
    void SetClipAudioMode (int clip_id, const juce::String& mode);

    // 有效 BPM 唯一权威：BPM 自动化片段（target == "bpm"）在其时间范围内覆盖，
    // 范围外 = 根属性 BPM。播放（引擎 _render_bpm）、网格、伸缩率、长度换算、
    // 顶栏读数一律以它为准 —— 速度标记不再参与 BPM（标记只管拍号）。
    double GetEffectiveBpmAt (double beat) const;
    // 第 163 轮：**不含自动化**的速度（速度标记 > 根值）。用于"BPM 自动化的
    // 第一个点和音频片段起点重合"时的基准速度 —— 否则基准被自动化值改掉，
    // 片段一开播就按另一个比例变速变调。
    double GetBpmIgnoringAutomationAt (double beat) const;
    // 切开音频片段：cut_beat 必须落在片段内部（开区间），返回新（右段）片段 id；
    // 左段保留原 id、长度截断，右段继承源文件/增益/相位，源内偏移自动接续，
    // 两段的淡出/淡入清零（避免切口处意外的淡变）。非音频片段或越界返回 -1。
    int SplitAudioClip (int clip_id, double cut_beat);
    // 线性增益 -> 片段绘制不透明度（用户问题 2：要有透明度视觉效果，
    // 但**最低也不完全透明**——见 kClipMinOpacity）。
    static float GainToOpacity (double gain);
    // 片段绘制不透明度的下限（永远看得见、点得到）。
    static constexpr float kClipMinOpacity = 0.28f;

    //==============================================================================
    // 第 149 轮：多 take 录音（循环录制）。
    // 语义：片段本体永远是第一版录音（第一圈）；循环录音的第 2、3… 圈各存成
    // 独立 WAV，追加进该片段的 take 列表（takePaths，"|" 分隔的单字符串）。
    // activeTake：-1 = 播片段本体；0..N-1 = 播对应 take。
    //==============================================================================
    // take 数量（0 = 没有 take；非音频片段 / 老工程也是 0）。
    int GetClipTakeCount (int clip_id) const noexcept;
    // 取第 take_index 个 take 的文件路径（越界返回空串）。
    juce::String GetClipTakePath (int clip_id, int take_index) const noexcept;
    // 追加一个 take（引擎循环录音收尾时调用），返回它的 index（失败 -1）。
    int AppendClipTake (int clip_id, const juce::String& take_path);
    // 选中态（UI 切 take 用；越界不改）。-1 = 回到片段本体。
    void SetClipActiveTake (int clip_id, int take_index);
    int GetClipActiveTake (int clip_id) const noexcept;
    // 把选定 take 升格为片段本体：替换 filePath/fileName、清 take 列表与选中态、
    // 源内偏移清零。旧主音频文件**不删除**（用户后悔药）。
    // 长度由引擎按解码出的实际时长修正（模型不做音频解码）。
    // 返回错误说明；空串 = 成功。
    juce::String CommitTake (int clip_id, int take_index);

    //==============================================================================
    // MIDI 片段与音符（钢琴窗数据，仅乐器轨）
    // MIDI 片段复用 Clip 节点（filePath 为空），其下挂 Notes 子树存放音符。
    // AddMIDIClip 仅对乐器轨生效，失败返回 -1。
    int AddMIDIClip (int track_id, double start_beat, double length_beats);
    bool IsMIDIClip (int clip_id) const noexcept;
    juce::ValueTree GetNotesTree (int clip_id) const noexcept;
    int GetNumNotes (int clip_id) const noexcept;
    juce::ValueTree GetNote (int note_id) const noexcept;
    int AddNote (int clip_id, int pitch, double start_beat, double length_beats,
                           double velocity, bool one_shot = false);
    void RemoveNote (int clip_id, int note_id);
    void SetNotePitch (int clip_id, int note_id, int pitch);
    void SetNoteStartBeat (int clip_id, int note_id, double start_beat);
    void SetNoteLengthBeats (int clip_id, int note_id, double length_beats);
    void SetNoteVelocity (int clip_id, int note_id, double velocity);
    // 第 14 轮：音符声像 -1（左）.. +1（右），经 MIDI CC10 发送。
    void SetNotePan (int clip_id, int note_id, double pan);
    //==========================================================================
    // 第 54 轮（用户要求"表现力层"）：**音符表情**（0..1，默认 1.0 = 不衰减）。
    // 播放时在该音符的 NoteOn **之前**作为一条 CC 发出，CC 号由片段的
    // `expressionCc` 决定（默认 11 = Expression；可选 1 = 调制轮、74 = 亮度…）。
    // 与力度/声像同一条"宿主侧音符表情"链路（第 16 轮那套），因此：
    //   · 内置乐器与第三方插件都会收到这条 CC；
    //   · 值按**音符起点**施加（一条音符一个值），不是连续曲线 —— 这是本项目的
    //     既有取舍（力度/声像同样如此），连续曲线留给自动化轨道。
    //==========================================================================
    void SetNoteExpression (int clip_id, int note_id, double value);
    // 片段级表情 CC 号（默认 11）。合法 0..127。
    void SetClipExpressionCc (int clip_id, int cc);
    int GetClipExpressionCc (int clip_id) const noexcept;

    //==============================================================================
    // Pattern 片段（第 6 轮）：Pattern 轨道上的片段，内部嵌套一个迷你工程
    // （PatternData -> Tracks -> Track -> Clips）。播放时内部内容按
    // pattern 循环长度循环（拉长片段 = 内容循环）。
    // AddPatternClip 仅对 Pattern 轨道生效，失败返回 -1。
    int AddPatternClip (int track_id, double start_beat, double length_beats);
    bool IsPatternClip (int clip_id) const noexcept;
    // 第 93 轮（用户第 2 项）：片段级切割。在 `at_song_beat`（**整曲拍位**）把片段一分为二。
    // 成功返回右半片段 id，失败返回 -1（切点不在片段内部 / 片段无效）。
    // 语义：
    //   · 左半长度收到切点；跨界音符被截断；落在切点之后的音符/自动化点删除；
    //   · 右半是整棵子树复制：内部坐标减 shift，音频 source_offset += shift
    //     （否则右半会重播同一段音频），pattern 内嵌片段整体左移；
    //   · 整个操作是一个 undo 步骤。
    int SplitClipAt (int clip_id, double at_song_beat);

    //==============================================================================
    // 自动化曲线（第 9 轮 P2-6，Bug #0）：自动化轨道（kAutomation）上的片段。
    // 片段属性：
    //   target          : String  目标规格（见 AutomationTarget 解析注释）
    //   curveMode       : int     插值模式（0=Step 阶梯，1=Linear 线性，2=Spline 样条）
    //   Points          : 子节点  关键点列表（Point: id/beat/value，beat 相对片段起点）
    // 目标规格格式："bpm"（节拍）、"timesig"（拍号）、
    //               "track:<trackId>:volume|pan|mute"（轨道推子）、
    //               "plugin:<trackId>:<nodeId>:<paramIndex>"（插件参数，归一化 0..1）。
    // AddAutomationClip 仅对自动化轨道生效，失败返回 -1。
    int AddAutomationTrack();
    bool IsAutomationTrack (int track_id) const noexcept;
    int AddAutomationClip (int track_id, double start_beat, double length_beats);
    // 嵌套 pattern 内自动化片段（第 10 轮）：仅对 pattern 内自动化轨道生效。
    int AddAutomationClipToPattern (int clip_id, int pattern_track_id,
                                    double start_beat, double length_beats);
    bool IsAutomationClip (int clip_id) const noexcept;
    void SetAutomationTarget (int clip_id, const juce::String& target);
    juce::String GetAutomationTarget (int clip_id) const noexcept;
    // 第 47 轮（录制自动化）：按目标串找自动化片段的 clip_id（找不到返回 0）。
    int FindAutomationClipForTarget (const juce::String& target) const noexcept;
    // 第 49 轮（录制自动化修正）：把"当前值"写到该目标**在播放头处所在的**自动化片段里。
    //   · 只写**已有**片段，绝不新建片段；
    //   · 仅当播放头落在片段时间范围内（start <= beat < start+length）才写，范围外返回 false；
    //   · 关键点拍位以**片段起点为参照**存储（与 EvaluateAutomation 的约定一致，
    //     旧实现误存全局拍位 → 片段不在 0 拍时曲线错位）。
    bool WriteAutomationPointAtBeat (const juce::String& target, double global_beat, double value);
    void SetAutomationCurveMode (int clip_id, int curve_mode);
    int GetAutomationCurveMode (int clip_id) const noexcept;
    int AddAutomationPoint (int clip_id, double beat, double value);
    void RemoveAutomationPoint (int clip_id, int point_id);
    // 删除落在指定拍上的全部关键点（右键删除节拍线上的点用）。
    void RemoveAutomationPointsAtBeat (int clip_id, double beat);
    void SetAutomationPoint (int clip_id, int point_id, double beat, double value);
    // 第 158 轮：本关键点到下一关键点这一段的张力（-1..1，0 = 直线）。
    void SetAutomationPointTension (int clip_id, int point_id, double tension);
    int GetNumAutomationPoints (int clip_id) const noexcept;
    juce::ValueTree GetAutomationPoint (int clip_id, int point_id) const noexcept;
    // 按拍序取全部关键点（(beat, value) 列表；beat 相对片段起点）。
    std::vector<std::pair<double, double>> GetAutomationPoints (int clip_id) const;
    // 第 158 轮：带张力的关键点（绘制 / 求值统一用这个）。
    std::vector<august::AutomationKey> GetAutomationKeys (int clip_id) const;
    // 第 158 轮：带 point_id 的关键点（UI 拖控制点必须能写回张力）。
    struct AutomationKeyInfo
    {
        int id = 0;
        double beat = 0.0;
        double value = 0.0;
        double tension = 0.0;
    };
    std::vector<AutomationKeyInfo> GetAutomationKeyInfos (int clip_id) const;
    double GetAutomationPointTension (int clip_id, int point_id) const;
    // 求值：给定片段内相对拍，按插值模式计算曲线值（0..1）。
    // 无关键点返回 0；单点返回该点值；Start/End 之外按最近端点延伸。
    static double EvaluateAutomation (int curve_mode, const std::vector<std::pair<double, double>>& points,
                                      double beat);
    // 第 158 轮：带张力的求值（每段自己的渐变）。UI 与引擎都该走这个。
    static double EvaluateAutomationKeys (int curve_mode,
                                          const std::vector<august::AutomationKey>& keys,
                                          double beat);

    //==========================================================================
    // 第 112 轮：宏（Macro）。宏是工程级数据，随工程 JSON 保存。
    //   · 自动化目标 "macro:<id>" 可覆盖某个宏的设定值（0..1 = 0..100%）；
    //   · 宏的绑定把宏值线性映射到参数量程（复用自动化写值路径）；
    //   · 宏之间可以互相影响（加/减其它宏 × 倍数、加减常数）。
    // 改完宏后调用 AudioEngine::RebuildPlaybackSnapshot() 重新编译求值程序。
    //==========================================================================
    const MacroBank& GetMacroBank() const noexcept { return _macros; }
    MacroBank& GetMacroBank() noexcept { return _macros; }

    // 嵌套工程数据：PatternData（含 Tracks）。
    juce::ValueTree GetPatternData (int clip_id) noexcept;
    const juce::ValueTree GetPatternData (int clip_id) const noexcept;
    juce::ValueTree GetPatternTracks (int clip_id) noexcept;
    const juce::ValueTree GetPatternTracks (int clip_id) const noexcept;
    // 嵌套轨道管理（音频轨）。
    //==========================================================================
    // 第 100 轮（用户第 8 项："新建 pattern 自动建一个组，内部轨道默认出口是
    // 这个组"）：pattern -> 组 的关联与便捷操作。
    // 读取/写入片段上的关联组 id（0 = 未关联）。
    int  GetPatternGroupId (int clip_id) const noexcept;
    void SetPatternGroupId (int clip_id, int group_id);
    // 给 pattern 建一个同名组（已关联则直接返回原组）；名字取 pattern 容器轨名。
    int  CreateGroupForPattern (int clip_id);
    //==========================================================================
    // 第 103 轮 c（用户："pattern 本体的混音图本质上是一个组的混音图，这个组
    // 要在 pattern 本体轨道创建时创建，名称跟随 pattern 轨道，点击 pattern 的
    // R 会打开它"）：
    //   · 组粒度 = **pattern 轨道**（一个组，该轨道下所有 pattern 片段共用）；
    //   · 该组默认图：GroupAudioIn -> Fader -> GroupAudioOut（Fader = 主界面
    //     pattern 行那两个旋钮的落点）；普通组的默认图**没有** Fader。
    //==========================================================================
    int  GetPatternGroupIdOfTrack (int track_id) const noexcept;
    void SetPatternGroupIdOfTrack (int track_id, int group_id);
    bool IsPatternGroup (int group_id) const noexcept;
    // 保证"GroupAudioIn -> Fader -> GroupAudioOut"这条链存在（幂等）。
    void EnsurePatternGroupFader (int group_id);
    // pattern 内轨道默认出口 = 所在 pattern 的组（新轨创建时调用；幂等）。
    void RoutePatternTrackToGroup (int clip_id, int pattern_track_id);
    //==========================================================================
    // 第 103 轮 d（用户："对于旧工程的 pattern 的处理不够完善"）：
    // 打开旧工程后补全 pattern 的混音结构（幂等、不产生撤销步骤）：
    //   · 每个 pattern 轨道都要有一个关联组（旧工程只在片段上有 groupId，或根本没有）；
    //   · pattern 内音频/乐器轨道的输出如果没有目标，默认指向该组；
    //   · 组图里要有默认 Fader（两个旋钮的落点）。
    //==========================================================================
    void MigrateLegacyPatterns();

    //==========================================================================
    // 第 103 轮 g（用户："给 Auto 轨道加一个开关，关闭时不再影响参数"）。
    // 属性存在自动化轨道（主树或 pattern 内嵌套）上；引擎重建播放快照时，
    // 关闭的自动化轨的曲线不会被收集 —— 立刻停止驱动参数，重新打开即恢复。
    //==========================================================================
    bool IsTrackAutoEnabled (int track_id) const noexcept;
    void SetTrackAutoEnabled (int track_id, bool enabled);
    int AddPatternAudioTrack (int clip_id);
    // 嵌套乐器轨（第 4 轮补充）：创建 Instrument 类型嵌套轨道 + 一个覆盖 pattern 长度的 MIDI 片段。
    int AddPatternInstrumentTrack (int clip_id);
    // 嵌套自动化曲线轨道（第 10 轮）：与主树自动化轨道规格一致（片段/关键点）。
    int AddPatternAutomationTrack (int clip_id);
    void RemovePatternTrack (int clip_id, int pattern_track_id);
    juce::ValueTree GetPatternTrack (int clip_id, int pattern_track_id) noexcept;
    const juce::ValueTree GetPatternTrack (int clip_id, int pattern_track_id) const noexcept;
    // 重命名嵌套轨道（可撤销）。
    void SetPatternTrackName (int clip_id, int pattern_track_id, const juce::String& new_name);
    // 嵌套轨道颜色 / 上移下移 / 静音独奏（第 7 轮：与主轨道栏功能对齐）。
    void SetPatternTrackColour (int clip_id, int pattern_track_id, int colour_argb);
    void MovePatternTrack (int clip_id, int pattern_track_id, int delta);
    void SetPatternTrackMuted (int clip_id, int pattern_track_id, bool muted);
    void SetPatternTrackSoloed (int clip_id, int pattern_track_id, bool soloed);
    bool IsPatternTrackMuted (int clip_id, int pattern_track_id) const noexcept;
    bool IsPatternTrackSoloed (int clip_id, int pattern_track_id) const noexcept;
    // pattern 内轨道路由（第 9 轮 P3-8）：直接发送至外部 Group（与主界面轨道对等）。
    // 空列表 = 不路由（混入 pattern 内求和）；非空 = 该轨道独立发送至各 Group 输入。
    void SetPatternTrackTargetGroups (int clip_id, int pattern_track_id,
                                      const std::vector<int>& group_ids);
    std::vector<int> GetPatternTrackTargetGroups (int clip_id, int pattern_track_id) const;
    int GetPatternNumTracks (int clip_id) const noexcept;
    // 嵌套音频片段（全局 clip id；需配合引擎 LoadAudioClip 解码）。
    int AddAudioClipToPattern (int clip_id, int pattern_track_id, double start_beat,
                               double length_beats, const juce::File& file_path);
    // 嵌套 MIDI 片段（pattern 内乐器轨；全局 clip id，音符经 AddNote 添加）。
    int AddMIDIClipToPattern (int clip_id, int pattern_track_id, double start_beat,
                              double length_beats);
    // pattern 循环长度 = pattern 内容单个循环的拍数（第 8 轮起与片段长度分离：
    // 片段可拉长成多个循环，patternLength 固定为 1 个循环；旧工程无该属性时回退片段长度）。
    double GetPatternLoopLength (int clip_id) const noexcept;
    void SetPatternLoopLength (int clip_id, double beats);

    // 监听器必须通过这里注册：内部挂在长期存活的 _state 句柄上，
    // 直接对 GetState() 返回的临时句柄 addListener 会导致监听失效。
    void AddModelListener (juce::ValueTree::Listener* listener);
    void RemoveModelListener (juce::ValueTree::Listener* listener);

    //==============================================================================
    // 轨道节点图模型（混音路由拓扑，第 1 轮起；每轨一个）
    // 获取（不存在时按轨道类型创建默认输入/输出节点并返回）：
    //   音频轨 -> AudioIn + TrackAudioOut；乐器轨 -> MidiIn + 内置乐器 + TrackAudioOut；
    //   组轨道 -> GroupAudioIn + GroupAudioOut（汇总子级轨道信号）。
    NodeGraphModel& GetOrCreateTrackGraph (int track_id);
    const NodeGraphModel* GetTrackGraph (int track_id) const noexcept;
    bool HasTrackGraph (int track_id) const noexcept;
    void RemoveTrackGraph (int track_id) noexcept;

    //==============================================================================
    // 组（第 8 轮重构）：组不是轨道！组由独立的 Groups 树管理（id/name/colour）。
    // 组是纯路由实体：普通轨道/组可以把输出（Post-FX 或 Pre-FX 抽头）发送到组，
    // 组内部有独立节点图（GroupAudioIn -> 插件 -> GroupAudioOut）。
    // 组 0 = Master Bus 固定存在（不可创建/删除）；AddGroup 从 1 开始编号。
    int AddGroup (const juce::String& name);
    void RemoveGroup (int group_id);
    //==========================================================================
    // 第 154 轮（用户："给 Master 加上混音图（即把 Master 视为一个组，终点直接
    // 输出到音频设备上），在编组界面默认存在，不可删除"）：
    // Master 现在是**组 0**（Groups 树里的真实条目，带自己的 GroupAudioIn ->
    // GroupAudioOut 图）。本方法幂等：没有就建一个（新工程 / 旧工程加载后都会调）。
    //   · GetGroupIds() **不返回 0**：它是每个工程都有的固定总线，不该出现在
    //     "可选目标组"列表里（那些列表已经有单独的"主总线"项）；
    //   · RemoveGroup(0) 是空操作（不可删除）；
    //   · 组 0 的输出节点直接进设备（MasterGain -> Limiter），见 MixEngine。
    //==========================================================================
    void EnsureMasterGroup();
    bool IsMasterGroup (int group_id) const noexcept { return group_id == 0; }
    void SetGroupName (int group_id, const juce::String& new_name);
    void SetGroupColour (int group_id, int colour_argb);
    juce::String GetGroupName (int group_id) const noexcept;
    int GetGroupColour (int group_id) const noexcept;
    bool IsGroup (int group_id) const noexcept;
    // 全部组 ID（不含 Master）。
    juce::Array<int> GetGroupIds() const;

    //==============================================================================
    // 目标组路由（第 5 轮起；第 7 轮扇出；第 8 轮 Pre-FX 抽头）。
    // Post 目标：TrackAudioOut 输出（整条链路处理完的信号）；
    // Pre-FX 目标：轨道 AudioIn 输出（处理前的干信号，第 8 轮）。
    // 每个组最多以一种抽头出现；组 ID 列表为空 = Master Bus。
    // 组不能路由到自身或自身的子组（静态层级环）。成功返回空字符串，否则为错误信息。
    juce::String SetTrackTargetGroup (int track_id, int group_id);
    // 追加/移除一个 Post 目标（扇出用）。返回错误信息或空字符串。
    juce::String AddTrackTargetGroup (int track_id, int group_id);
    juce::String RemoveTrackTargetGroup (int track_id, int group_id);
    // Pre-FX 抽头目标。
    juce::String AddPreFxTrackTargetGroup (int track_id, int group_id);
    juce::String RemovePreFxTrackTargetGroup (int track_id, int group_id);
    // 移除任意抽头的目标（组删除时调用；不存在则忽略）。
    void RemoveTrackTargetAny (int track_id, int group_id);
    int GetTrackTargetGroup (int track_id) const noexcept;
    juce::Array<int> GetTrackTargetGroups (int track_id) const;
    juce::Array<int> GetTrackPreFxTargetGroups (int track_id) const;
    // 该组是否为轨道输出目标（任一抽头）。
    bool IsGroupTargetOfTrack (int track_id, int group_id) const noexcept;

    // 节点级路由（P1-5）：为轨道/组图中的指定输出节点设置独立的目标组列表
    // （空 = Master）。多输出节点各自独立，互不污染。返回错误信息或空字符串。
    juce::String SetNodeRouteTargets (int track_id, MixNodeID node_id,
                                       const std::vector<int>& group_ids);
    // 读取指定输出节点的路由目标（未设置时回退图级目标）。
    juce::Array<int> GetNodeRouteTargets (int track_id, MixNodeID node_id) const;

    //==============================================================================
    // 模块（第 7 轮）：把多条轨道分成可折叠/展开的模块。折叠时模块内轨道
    // 在轨道栏与时间线隐藏；展开时显示，轨道行前侧带模块色竖条。
    int AddModule (const juce::String& name, const std::vector<int>& track_ids);
    void RemoveModule (int module_id);
    void SetModuleName (int module_id, const juce::String& new_name);
    void SetModuleColour (int module_id, int colour_argb);
    void SetModuleFolded (int module_id, bool folded);
    bool IsModuleFolded (int module_id) const noexcept;
    juce::String GetModuleName (int module_id) const noexcept;
    int GetModuleColour (int module_id) const noexcept;
    juce::Array<int> GetModuleIds() const;
    juce::Array<int> GetTracksInModule (int module_id) const;
    // 轨道所属模块（0 = 不属于任何模块）。
    int GetModuleIdOfTrack (int track_id) const noexcept;
    void RemoveTrackFromModule (int track_id);
    void SetTrackModule (int track_id, int module_id, bool record_undo = true);

    //==============================================================================
    // 环路熔断（第 6 轮）：合并所有轨道连线与组路由构建全局有向图，DFS 检测环路；
    // 发现环路时自动切断"环内第一条连接/组路由"（按图遍历顺序）。
    // 返回 true 表示已切断（message 为状态栏输出），false 表示无环。
    bool BreakTopologyCycle (juce::String& message);

    //==============================================================================
    // 撤销/重做（基于 juce::UndoManager）
    // UI 在一次用户操作（如一次拖拽）开始前调用 BeginUndoTransaction，
    // 期间的所有模型修改会被归为一个可撤销组。
    void BeginUndoTransaction (const juce::String& name = juce::String());
    // 第 98 轮：按"用户动作"自动分组。连续拖动（同名、间隔 < 300ms）保持
    // 同一事务；换动作或间隔超时则开新事务，保证 Ctrl+Z 一次只撤一个动作。
    void BeginUndoTransactionIfIdle (const juce::String& name);
    // 第 113 轮：节点图是独立模型，改它不会触发 ValueTree 的标脏监听。
    // 外部模块（如丢失插件重寻）改完调用这个，标题才会出现未保存的 *。
    void MarkDirtyAfterExternalEdit() { MarkProjectDirty(); }
    bool CanUndo() const noexcept { return _undo_manager.canUndo(); }
    bool CanRedo() const noexcept { return _undo_manager.canRedo(); }
    void Undo() { _undo_manager.undo(); }
    void Redo() { _undo_manager.redo(); }
    // 第 61 轮（MCP 写工具）：**只回滚当前这一步没提交的部分**。
    // 用途：一次工具调用执行到一半失败（后面的参数校验不过、模型里找不到某条轨），
    // 把这半截状态撤掉 —— 不能让 AI 留下"改了一半"的工程。
    // 没有可撤销动作时什么也不做（返回 false）。
    bool UndoCurrentTransactionOnly() { return _undo_manager.undoCurrentTransactionOnly(); }
    void ClearUndoHistory() noexcept { _undo_manager.clearUndoHistory(); }

    //==========================================================================
    // 第 161 轮（用户 P0-5："撤销栈没有操作清单面板"，并追加"清单要能持久化"）：
    // 每次**新开**一个撤销事务（= 用户做完一个动作）就把动作名记进这份清单。
    //   · 只记名字与时间戳，不记内容，内存里最多保留 kMaxOperationLog 条；
    //   · 宿主通过 OnOperationRecorded 把每条追加写进工程旁边的
    //     `<工程名>.august-history.jsonl`（一行一条，断电也不丢）；
    //   · 撤销/重做**不改**清单 —— 它是"我做过什么"的日志，不是撤销栈的镜像。
    //==========================================================================
    struct OperationEntry
    {
        juce::int64 ms = 0;      // 本机时间（毫秒）
        juce::String text;       // 事务名（"move clip" 这类来自代码，UI 里再做中文化）
    };
    static constexpr int kMaxOperationLog = 500;
    const std::vector<OperationEntry>& GetOperationLog() const noexcept { return _operation_log; }
    void ClearOperationLog();
    // 加载工程时把磁盘上的旧记录灌回来（只用于展示）。
    void SeedOperationLog (const std::vector<OperationEntry>& entries);
    // 记录一条（宿主在写盘钩子里追加到 .jsonl）。
    std::function<void (const juce::String& text, juce::int64 ms)> OnOperationRecorded;

    //==============================================================================
    // 工程保存/加载（JSON，.jhost 文件）
    // 返回空字符串表示成功，否则为错误信息（失败时工程状态不变）。
    juce::String SaveToFile (const juce::File& file) const;
    juce::String LoadFromFile (const juce::File& file);

    //==========================================================================
    // 第 161 轮：恢复快照的内部版本号（**用户无感**，不显示在任何界面）。
    //   · 写盘前 SetRecoveryStamp()，快照 JSON 里就多出 recoveryVersion/At/Mode；
    //   · 普通保存不会带这些字段（默认 -1）；
    //   · 加载时只把它们读成诊断信息（GetLoadedRecoveryStamp），不参与任何判定，
    //     也不会被当成工程数据再写回。
    // 用途：以后改快照格式时能一眼看出"这份快照是老版本写的"，避免静默不兼容。
    //==========================================================================
    static constexpr int kRecoverySnapshotVersion = 1;
    void SetRecoveryStamp (int version, const juce::String& mode) const;
    void ClearRecoveryStamp() const;
    int GetLoadedRecoveryStamp() const noexcept { return _loaded_recovery_stamp; }

    std::function<void()> OnModelChanged;

    //==============================================================================
    // 第 83 轮 A4：未保存标记。任何工程数据变动（ValueTree 写入）都会置脏；
    // 保存 / 加载成功后由宿主 ClearProjectDirty() 清掉。
    //==============================================================================
    bool IsProjectDirty() const noexcept { return _project_dirty; }
    void ClearProjectDirty();
    // dirty 变化时通知宿主（主窗口据此在标题上加 / 去 *）。
    std::function<void (bool dirty)> OnProjectDirtyChanged;
    // 关闭询问里选「保存」时由宿主触发的保存流程（含保存成功后的退出）。
    std::function<void()> OnSaveBeforeQuit;

    void valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property) override;
    // 第 83 轮 A4：子节点增删 / 顺序变化同样算工程变动。
    void valueTreeChildAdded (juce::ValueTree& parent_tree, juce::ValueTree& child) override;
    void valueTreeChildRemoved (juce::ValueTree& parent_tree, juce::ValueTree& child,
                                int index) override;
    void valueTreeChildOrderChanged (juce::ValueTree& parent_tree, int old_index,
                                     int new_index) override;
    void valueTreeParentChanged (juce::ValueTree& tree) override;

private:
    //==========================================================================
    // 第 164 轮（用户："这些说明你还是没有真的把 pattern 内和 pattern 外一视同仁"）：
    // **唯一**一处"往某条轨道里建片段"的实现。主树（AddAudioClip / AddMIDIClip）
    // 与 pattern 内（AddAudioClipToPattern / AddMIDIClipToPattern）都调它 ——
    // 以前是四份复制粘贴的建节点代码，属性一处改一处漏，内外行为就会慢慢分叉。
    // track 可以是主树轨道节点，也可以是 pattern 内嵌轨道节点。
    // midi=true 建 MIDI 片段（挂 Notes 子树，file_path 忽略）。
    //==========================================================================
    int AddClipToTrackTree (juce::ValueTree track, double start_beat, double length_beats,
                            const juce::File& file_path, bool midi);

    void MarkProjectDirty();
    bool _project_dirty = false;

    void LoadFromTree();
    juce::String MakeTrackName (TrackType type);
    juce::ValueTree GetNoteInClip (int clip_id, int note_id) const noexcept;
    juce::var BuildProjectJson() const;
    // 组节点查找（组 API 内部用）。
    juce::ValueTree GetGroupTree (int group_id) const noexcept;
    // 模块节点查找（模块 API 内部用）。
    juce::ValueTree GetModuleTree (int module_id) const noexcept;
    // 创建轨道节点图（with_defaults=false 供工程加载按 JSON 重建空图）。
    NodeGraphModel& CreateTrackGraph (int track_id, bool with_defaults);
    // 从 JSON 重建单条轨道的节点图（第 36 轮起：节点 ID 原样恢复）。
    void RebuildGraphFromJson (int track_id, const juce::var& graph_var);
    // 第 38 轮：老工程 → 推子节点（`kFader`）的两阶段迁移。
    // 恢复阶段只登记（`_graphs_to_migrate_fader`），等**所有图**的节点 ID 都恢复完之后
    // 再统一插入 —— 否则新分配的 ID 会与后面恢复出来的 ID 撞号（实测会整轨静音）。
    void ApplyPendingFaderMigration();
    void MigrateGraphToFaderNode (int track_id);
    std::vector<int> _graphs_to_migrate_fader;

    juce::ValueTree _state;
    //==========================================================================
    // 第 143 轮：片段 id → 节点索引。
    // GetClip 原来是"轨道 × 片段"的线性扫描，而时间线绘制里**每个片段**都要问
    // 4~6 次（是不是音频 / 源内偏移 / 倍速 / 包络），300 个片段就是每帧 9 万次
    // 遍历 + 每次带一次 PatternData 子节点查找 —— 中等工程"动一下就卡"的主因。
    // 索引只在结构变化（增删/换工程）时标脏，下次查询重建一次，其余 O(1)。
    // 只在消息线程使用（音频线程读快照，不碰模型树）。
    //==========================================================================
    juce::CriticalSection _clip_index_lock;
    mutable std::unordered_map<int, juce::ValueTree> _clip_index;
    mutable bool _clip_index_dirty = true;
    void MarkClipIndexDirty() const noexcept { _clip_index_dirty = true; }
    void RebuildClipIndex() const;
    // 第 112 轮：宏集合（独立数据结构，不进 ValueTree —— 音频线程不碰模型树，
    // 快照构建期由 MacroBank::Compile() 编译成扁平求值程序）。
    MacroBank _macros;
    std::atomic<double> _bpm { 120.0 };
    int _time_sig_num = 4;
    int _time_sig_den = 4;
    // 第 141 轮：速度/拍号地图（0 拍那一段来自上面三个值 + TempoMap 子节点里的标记）。
    // 缓存成扁平 vector：音频引擎每次快照重建都整份拷走，查询不再碰 ValueTree。
    TempoMap _tempo_map;
    // 从 ValueTree（TempoMap 子节点）+ 根属性重算 _tempo_map。
    void RebuildTempoMap();
    // 第 157 轮：RebuildTempoMap 的尾巴会顺手重算 _tempo_curve；
    // 自动化控制点/片段变化也单独调它。
    void RebuildTempoCurve();
    TempoCurve _tempo_curve;
    juce::ValueTree GetTempoMapNode() const;
    juce::ValueTree GetOrCreateTempoMapNode();
    // 第 147 轮：结构标记节点与 id 计数器（Markers 子节点；id 加载后重置为最大+1）。
    juce::ValueTree GetMarkersNode() const;
    juce::ValueTree GetOrCreateMarkersNode();
    juce::ValueTree GetMarkerTree (int marker_id) const noexcept;
    int _next_marker_id = 1;
    // 工程内容末尾（拍）= 最大片段结束位置（含 pattern 嵌套片段，至少 16 拍）。
    // 与引擎 RebuildPlaybackSnapshot 的 _loop_length_beats 同一语义，用户循环
    // 选区的右端点夹取用（模型层自己算，避免依赖引擎）。
    double GetContentEndBeat() const;
    GridDivision _grid_division = GridDivision::kGrid1_4;
    // 第 18 轮：播放状态改为原子量。播放状态由消息线程写（音频线程不再写模型），
    // 但可能被其它监听器/诊断在别的线程读取，原子量避免数据竞争。
    std::atomic<bool> _playing { false };
    std::atomic<double> _playhead_beats { 0.0 };
    std::atomic<double> _render_bpm { 120.0 };
    int _next_track_id = 1;
    int _next_clip_id = 1;
    int _next_note_id = 1;
    int _audio_track_counter = 0;
    int _instrument_track_counter = 0;
    int _pattern_track_counter = 0;
    int _automation_track_counter = 0;
    int _next_group_id = 1;
    // 轨道节点图模型：track_id -> NodeGraphModel（AddTrack 时自动创建）。
    std::map<int, NodeGraphModel> _track_graphs;
    // 全局唯一节点 ID（跨轨道分配，避免引擎映射冲突）。
    MixNodeID _next_node_id = 1;
    // 第 98 轮：自动事务分组的时间戳 / 上一次动作名（仅消息线程使用）。
    juce::uint32 _last_undo_action_ms = 0;
    juce::String _last_undo_action_name;
    juce::UndoManager _undo_manager;

    // 第 161 轮：操作清单（只在消息线程写）。
    std::vector<OperationEntry> _operation_log;
    void RecordOperation (const juce::String& text);

    // 第 161 轮：恢复快照标记（只在写盘那一刻生效，不进门树、不置脏）。
    // mutable：SaveToFile 是 const，但标记是"这一次写盘"的临时状态。
    mutable int _recovery_stamp_version = -1;
    mutable juce::String _recovery_stamp_mode;
    int _loaded_recovery_stamp = 0;   // 加载时读到的 snapshot 版本（诊断用）

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ProjectModel)
};

} // namespace august
