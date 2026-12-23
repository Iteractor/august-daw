//==============================================================================
// ProjectModel · 片段与音符（从 ProjectModel.cpp 拆出）
// 职责：音频片段 / MIDI 片段 / pattern 片段的增删与属性（起点拍、长度、音量增益），
// 以及音符节点的增删改（音高、起点、时值、力度、声像）。
// 这是"编辑操作"落到 ValueTree 上的唯一入口——所有编辑都要能撤销。
//==============================================================================

#include "ProjectModelInternal.h"
#include <functional>

namespace august {

//==============================================================================
juce::ValueTree ProjectModel::GetClipsTree (int track_id) const noexcept
{
    // 主树 → pattern 内嵌轨道（FindTrackTree 会两级都找）。
    // 旧实现只认主树，于是 pattern 内轨道调 GetNumClips/GetClipsTree 永远得到 0 ——
    // "内外一视同仁"在查询这一层也得成立。
    const auto track = FindTrackTree (track_id);
    if (! track.isValid())
        return {};
    return track.getChildWithName (kNodeClips);
}

int ProjectModel::GetNumClips (int track_id) const noexcept
{
    const auto clips = GetClipsTree (track_id);
    return clips.isValid() ? clips.getNumChildren() : 0;
}

void ProjectModel::RebuildClipIndex() const
{
    // 调用方已持锁。遍历顺序与原 GetClip 一致：先顶层片段，再进 pattern 嵌套；
    // 同一个 id 出现多次时保留**第一个**（与原实现的"先撞先返回"等价）。
    _clip_index.clear();
    const auto tracks = _state.getChildWithName (kNodeTracks);
    if (tracks.isValid())
    {
        for (const auto& track : tracks)
        {
            const auto clips = track.getChildWithName (kNodeClips);
            if (! clips.isValid())
                continue;

            for (const auto& clip : clips)
            {
                const int id = (int) clip.getProperty (kPropClipId);
                if (id > 0 && _clip_index.find (id) == _clip_index.end())
                    _clip_index.emplace (id, clip);

                const auto pattern_data = clip.getChildWithName (juce::Identifier ("PatternData"));
                if (! pattern_data.isValid())
                    continue;
                const auto pattern_tracks = pattern_data.getChildWithName (kNodeTracks);
                if (! pattern_tracks.isValid())
                    continue;
                for (const auto& pattern_track : pattern_tracks)
                {
                    const auto pattern_clips = pattern_track.getChildWithName (kNodeClips);
                    if (! pattern_clips.isValid())
                        continue;
                    for (const auto& pattern_clip : pattern_clips)
                    {
                        const int pid = (int) pattern_clip.getProperty (kPropClipId);
                        if (pid > 0 && _clip_index.find (pid) == _clip_index.end())
                            _clip_index.emplace (pid, pattern_clip);
                    }
                }
            }
        }
    }
    _clip_index_dirty = false;
}

juce::ValueTree ProjectModel::GetClip (int clip_id) const noexcept
{
    if (clip_id <= 0)
        return {};

    const juce::ScopedLock sl (_clip_index_lock);
    if (_clip_index_dirty)
        RebuildClipIndex();

    const auto it = _clip_index.find (clip_id);
    return it != _clip_index.end() ? it->second : juce::ValueTree();
}

//==============================================================================
// 主树与 pattern 内共用的"建片段"实现（见 ProjectModel.h 注释）。
//==============================================================================
int ProjectModel::AddClipToTrackTree (juce::ValueTree track, double start_beat,
                                      double length_beats, const juce::File& file_path,
                                      bool midi)
{
    if (! track.isValid())
        return -1;

    auto clips = track.getOrCreateChildWithName (kNodeClips, nullptr);
    if (! clips.isValid())
        return -1;

    juce::ValueTree new_clip (juce::Identifier ("Clip"));
    new_clip.setProperty (kPropClipId, _next_clip_id, nullptr);
    new_clip.setProperty (kPropClipStartBeat, juce::jmax (0.0, start_beat), nullptr);
    new_clip.setProperty (kPropClipLengthBeats, juce::jmax (0.25, length_beats), nullptr);
    if (midi)
    {
        new_clip.setProperty (kPropClipFileName, "MIDI", nullptr);
        // pattern 内钢琴窗/主钢琴窗都依赖 Notes 子树存在（不判空）。
        new_clip.appendChild (juce::ValueTree (kNodeNotes), nullptr);
    }
    else
    {
        new_clip.setProperty (kPropClipFilePath, file_path.getFullPathName(), nullptr);
        new_clip.setProperty (kPropClipFileName, file_path.getFileName(), nullptr);
    }

    clips.appendChild (new_clip, &_undo_manager);
    return _next_clip_id++;
}

//==============================================================================
// 按 id 找轨道树（主树 → pattern 内嵌轨道）。
//==============================================================================
namespace
{
juce::ValueTree FindTrackByIdIn (const juce::ValueTree& tracks, int track_id)
{
    if (! tracks.isValid())
        return {};
    for (const auto& track : tracks)
    {
        if ((int) track.getProperty (juce::Identifier ("id")) == track_id)
            return track;

        // pattern 片段下面可能还挂着 PatternData/Tracks（递归，深度有限）。
        const auto clips = track.getChildWithName (juce::Identifier ("Clips"));
        if (! clips.isValid())
            continue;
        for (const auto& clip : clips)
        {
            const auto pattern_data = clip.getChildWithName (juce::Identifier ("PatternData"));
            if (! pattern_data.isValid())
                continue;
            const auto found = FindTrackByIdIn (
                pattern_data.getChildWithName (juce::Identifier ("Tracks")), track_id);
            if (found.isValid())
                return found;
        }
    }
    return {};
}
} // namespace

juce::ValueTree ProjectModel::FindTrackTree (int track_id) const noexcept
{
    if (track_id <= 0)
        return {};
    auto direct = GetTrack (track_id);
    if (direct.isValid())
        return direct;
    return FindTrackByIdIn (_state.getChildWithName (juce::Identifier ("Tracks")), track_id);
}

int ProjectModel::AddAudioClip (int track_id, double start_beat, double length_beats,
                                const juce::File& file_path)
{
    return AddClipToTrackTree (FindTrackTree (track_id), start_beat, length_beats, file_path, false);
}

void ProjectModel::RemoveClip (int clip_id)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;

    auto clips = clip.getParent();
    if (clips.isValid())
        clips.removeChild (clip, &_undo_manager);
}

void ProjectModel::SetClipStartBeat (int clip_id, double start_beat)
{
    auto clip = GetClip (clip_id);
    if (clip.isValid())
        clip.setProperty (kPropClipStartBeat, juce::jmax (0.0, start_beat), &_undo_manager);
}

void ProjectModel::SetClipLengthBeats (int clip_id, double length_beats, bool record_undo)
{
    auto clip = GetClip (clip_id);
    if (clip.isValid())
        clip.setProperty (kPropClipLengthBeats, juce::jmax (0.25, length_beats),
                          record_undo ? &_undo_manager : nullptr);
}

//==============================================================================
// 片段音量（，用户问题 2）。
void ProjectModel::SetClipGain (int clip_id, double gain, bool record_undo)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    const double clamped = juce::jlimit (kMinClipGain, kMaxClipGain, gain);
    // 恰好 1.0（原始音量）= 移除属性，保持 .jhost 干净。
    if (std::fabs (clamped - 1.0) < 1.0e-6)
        clip.removeProperty (kPropClipGain, record_undo ? &_undo_manager : nullptr);
    else
        clip.setProperty (kPropClipGain, clamped, record_undo ? &_undo_manager : nullptr);
}

double ProjectModel::GetClipGain (int clip_id) const noexcept
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return 1.0;
    return juce::jlimit (kMinClipGain, kMaxClipGain,
                         (double) clip.getProperty (kPropClipGain, 1.0));
}

//==============================================================================
// 多 take 录音（循环录制）。
// takes 存成单字符串属性（"path1|path2|…"，'|' 分隔 —— Windows 文件名不允许
// 出现 '|'）；缺属性 = 没有 take（老工程读取容错，行为与单 take 时代一致）。
//==============================================================================
static juce::StringArray ParseClipTakes (const juce::ValueTree& clip)
{
    juce::StringArray takes;
    takes.addTokens (clip.getProperty (kPropClipTakePaths).toString(), "|", "");
    takes.removeEmptyStrings();
    return takes;
}

int ProjectModel::GetClipTakeCount (int clip_id) const noexcept
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid() || ! clip.hasProperty (kPropClipTakePaths))
        return 0;
    return ParseClipTakes (clip).size();
}

juce::String ProjectModel::GetClipTakePath (int clip_id, int take_index) const noexcept
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return {};
    const auto takes = ParseClipTakes (clip);
    if (take_index < 0 || take_index >= takes.size())
        return {};
    return takes.getReference (take_index);
}

int ProjectModel::AppendClipTake (int clip_id, const juce::String& take_path)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid() || take_path.isEmpty())
        return -1;
    auto takes = ParseClipTakes (clip);
    takes.add (take_path);
    clip.setProperty (kPropClipTakePaths, takes.joinIntoString ("|"), nullptr);
    return takes.size() - 1;
}

void ProjectModel::SetClipActiveTake (int clip_id, int take_index)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    if (take_index < -1 || take_index >= ParseClipTakes (clip).size())
        return;   // 越界不改（防御：属性损坏时不会把选中态写飞）
    if (take_index < 0)
        clip.removeProperty (kPropClipActiveTake, nullptr);
    else
        clip.setProperty (kPropClipActiveTake, take_index, nullptr);
}

int ProjectModel::GetClipActiveTake (int clip_id) const noexcept
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return -1;
    return (int) clip.getProperty (kPropClipActiveTake, -1);
}

juce::String ProjectModel::CommitTake (int clip_id, int take_index)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid() || ! clip.hasProperty (kPropClipFilePath))
        return juce::String (u8"片段不存在或不是音频片段。");
    const juce::String take_path = GetClipTakePath (clip_id, take_index);
    if (take_path.isEmpty())
        return juce::String (u8"没有这个 take：编号越界，或该片段没有 take 列表。");

    // 选定 take 升格为片段本体：替换 filePath/fileName，清 take 列表与选中态。
    // 旧主音频文件**不删除**（用户后悔药：文件还在录音目录里，可手动找回）。
    const juce::File take_file (take_path);
    clip.setProperty (kPropClipFilePath, take_file.getFullPathName(), nullptr);
    clip.setProperty (kPropClipFileName, take_file.getFileName(), nullptr);
    clip.removeProperty (kPropClipTakePaths, nullptr);
    clip.removeProperty (kPropClipActiveTake, nullptr);
    // take 是从头录的完整素材：源内偏移清零（主片段此前被切开过的情况）。
    if (clip.hasProperty (kPropClipSourceOffsetBeats))
        clip.removeProperty (kPropClipSourceOffsetBeats, nullptr);
    return {};   // 成功；长度由引擎按解码出的实际时长修正。
}

//==============================================================================
// 【】音频片段基础编辑（切开 / 相位反转 / 淡入淡出 / 源内偏移）。
bool ProjectModel::IsAudioClip (int clip_id) const noexcept
{
    const auto clip = GetClip (clip_id);
    return clip.isValid() && clip.hasProperty (kPropClipFilePath);
}

double ProjectModel::BeatsForSecondsAtBeat (double start_beat, double seconds) const noexcept
{
    const double s = juce::jmax (0.0, start_beat);
    const double dur = juce::jmax (0.0, seconds);
    const auto& curve = GetTempoCurve();
    return juce::jmax (0.0, curve.BeatAtSeconds (curve.SecondsAt (s) + dur) - s);
}

double ProjectModel::GetClipSourceOffsetBeats (int clip_id) const noexcept
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return 0.0;
    return juce::jmax (0.0, (double) clip.getProperty (kPropClipSourceOffsetBeats, 0.0));
}

void ProjectModel::SetClipSourceOffsetBeats (int clip_id, double offset_beats)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    const double clamped = juce::jmax (0.0, offset_beats);
    // 0 = 移除属性，保持 .jhost 干净（与 gain 同一约定）。
    if (clamped < 1.0e-9)
        clip.removeProperty (kPropClipSourceOffsetBeats, &_undo_manager);
    else
        clip.setProperty (kPropClipSourceOffsetBeats, clamped, &_undo_manager);
}

bool ProjectModel::GetClipPolarityInvert (int clip_id) const noexcept
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return false;
    return (int) clip.getProperty (kPropClipPolarityInvert, 0) != 0;
}

void ProjectModel::SetClipPolarityInvert (int clip_id, bool invert)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    // false = 移除属性，保持 .jhost 干净。
    if (! invert)
        clip.removeProperty (kPropClipPolarityInvert, &_undo_manager);
    else
        clip.setProperty (kPropClipPolarityInvert, 1, &_undo_manager);
}

double ProjectModel::GetClipFadeInBeats (int clip_id) const noexcept
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return 0.0;
    return juce::jmax (0.0, (double) clip.getProperty (kPropClipFadeInBeats, 0.0));
}

//==============================================================================
// （用户 4：让音频编辑可以改变倍速）。
// 只存一个倍率，播放时作用于读指针步长 —— 非破坏式，随时可改回 1.0。
// 范围 0.25~4：再极端就没法听了（而且会让片段明显"对不上拍"）。
//==============================================================================
void ProjectModel::SetClipStretchRatio (int clip_id, double ratio)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;

    // 始终 setProperty（而不是 1.0 时 removeProperty）：
    // removeProperty 在属性不存在时是空操作、不产生 undo 步骤，会让"改回原速"这一步
    // 无法被撤销。工程文件里的"干净"由序列化侧（值 != 1 才写出）保证。
    const double clamped = juce::jlimit (0.25, 4.0, ratio);
    const double old_ratio = juce::jlimit (0.25, 4.0,
        (double) clip.getProperty (kPropClipStretchRatio, 1.0));

    //==========================================================================
    // （用户："更改速度…外面片段的长度也不会改"）：
    // 倍率与长度联动 —— 内容量不变，播放越快片段越短。
    // 旧实现只改倍率、不动长度：wsola 预伸缩把 buffer 变成 源/ratio，
    // 片段却还占原来的拍数 -> 后面全是静音，画面上也完全看不出变化
    //（用户的原话是"长度不会改"）。
    // 现在 length_new = length_old × ratio_old / ratio_new：
    // · 改回原速能精确还原（往返只差浮点噪声）；
    // · 0.25 拍的下限夹取，避免极端倍率把片段压成一条线。
    //==========================================================================
    if (std::abs (clamped - old_ratio) > 1.0e-9)
    {
        const double old_length = juce::jmax (0.25,
            (double) clip.getProperty (kPropClipLengthBeats, 1.0));
        const double new_length = juce::jmax (0.25, old_length * old_ratio / clamped);
        clip.setProperty (kPropClipLengthBeats, new_length, &_undo_manager);
    }

    clip.setProperty (kPropClipStretchRatio, clamped, &_undo_manager);
}

double ProjectModel::GetClipStretchRatio (int clip_id) const noexcept
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return 1.0;
    return juce::jlimit (0.25, 4.0, (double) clip.getProperty (kPropClipStretchRatio, 1.0));
}

//==============================================================================
// （用户定稿）：音频片段三模式。
// wsola = 变速不变调（WSOLA，占拍数恒定）
// tape  = 变速变调（重采样，音调跟着 BPM 走）
// none  = 不变速（一个采样不扭，长度按秒 -> s = v x t）
// 读顺序：audioMode 属性 ->  followTempo 迁移 -> 默认 none。
// 旧版工程两个属性都没有 = "改 BPM 不跟"，迁移成 none 不会改变听感。
//==============================================================================
juce::String ProjectModel::GetClipAudioMode (int clip_id) const noexcept
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return juce::String ("none");

    const juce::String mode = clip.getProperty (kPropClipAudioMode, juce::String()).toString();
    if (mode == "wsola" || mode == "tape" || mode == "none")
        return mode;

    if (clip.hasProperty (kPropClipFollowTempo))
        return (bool) clip.getProperty (kPropClipFollowTempo) ? juce::String ("wsola")
                                                              : juce::String ("none");
    return juce::String ("none");
}

void ProjectModel::SetClipAudioMode (int clip_id, const juce::String& mode)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;

    const juce::String m = (mode == "tape" || mode == "none") ? mode : juce::String ("wsola");
    clip.setProperty (kPropClipAudioMode, m, &_undo_manager);
    // 兼容层：的布尔语义（true = 跟速）。none 之外都算"跟速"，
    // 引擎/序列化里仍读 followTempo 的旧路径因此不会读到过期值。
    clip.setProperty (kPropClipFollowTempo, m != "none", &_undo_manager);
}

void ProjectModel::SetClipFadeInBeats (int clip_id, double beats)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    if (beats < 1.0e-9)
        clip.removeProperty (kPropClipFadeInBeats, &_undo_manager);
    else
        clip.setProperty (kPropClipFadeInBeats, beats, &_undo_manager);
}

double ProjectModel::GetClipFadeOutBeats (int clip_id) const noexcept
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return 0.0;
    return juce::jmax (0.0, (double) clip.getProperty (kPropClipFadeOutBeats, 0.0));
}

void ProjectModel::SetClipFadeOutBeats (int clip_id, double beats)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    if (beats < 1.0e-9)
        clip.removeProperty (kPropClipFadeOutBeats, &_undo_manager);
    else
        clip.setProperty (kPropClipFadeOutBeats, beats, &_undo_manager);
}

int ProjectModel::SplitAudioClip (int clip_id, double cut_beat)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid() || ! clip.hasProperty (kPropClipFilePath))
        return -1;

    const double start = (double) clip.getProperty (kPropClipStartBeat);
    const double length = (double) clip.getProperty (kPropClipLengthBeats);
    const double end = start + length;
    // 切点必须在片段内部（开区间），且切完两侧都 >= 最小片段长度。
    constexpr double kEps = 1.0e-6;
    if (! (cut_beat > start + 0.25 + kEps && cut_beat < end - 0.25 - kEps))
        return -1;

    const double left_length = cut_beat - start;
    const double right_length = end - cut_beat;
    const double old_offset = GetClipSourceOffsetBeats (clip_id);

    // 右段：新片段，源内偏移自动接续（旧偏移 + 左段时长）。
    // clip 层级：Track > "clips" > Clip → 父的父即轨道。
    const auto file = juce::File (clip.getProperty (kPropClipFilePath).toString());
    const int track_id = (int) clip.getParent().getParent().getProperty (kPropTrackId, -1);
    int new_id = AddAudioClip (track_id, cut_beat, right_length, file);
    if (new_id <= 0)
    {
        //==========================================================================
        // （用户："让我能切割 pattern 里的片段"）：pattern 内的嵌套音频
        // 片段不在主树里，AddAudioClip(track_id) 找不到轨道 -> 返回 -1（切开"没反应"）。
        // 这里往上找它所属的 **pattern 片段**，改走 AddAudioClipToPattern。
        //==========================================================================
        juce::ValueTree node = clip;
        int pattern_clip_id = 0;
        while (node.isValid())
        {
            const int cid = (int) node.getProperty (kPropClipId, 0);
            if (cid > 0 && IsPatternClip (cid))
            {
                pattern_clip_id = cid;
                break;
            }
            node = node.getParent();
        }
        if (pattern_clip_id > 0)
            new_id = AddAudioClipToPattern (pattern_clip_id, track_id, cut_beat, right_length, file);
    }
    if (new_id <= 0)
        return -1;

    // 继承非默认属性（增益 / 相位 / 淡出保留在左段）。
    SetClipSourceOffsetBeats (new_id, old_offset + left_length);
    SetClipGain (new_id, GetClipGain (clip_id));
    if (GetClipPolarityInvert (clip_id))
        SetClipPolarityInvert (new_id, true);
    // 切口处不带淡变：左段淡出清零、右段淡入清零（其余淡入/淡出保留）。
    SetClipFadeOutBeats (clip_id, 0.0);
    SetClipFadeInBeats (new_id, 0.0);
    SetClipFadeOutBeats (new_id, GetClipFadeOutBeats (clip_id));

    // 左段截断（放最后，cut_beat 越界保护已在上面做过）。
    SetClipLengthBeats (clip_id, left_length);
    return new_id;
}

juce::String ProjectModel::GainToDbText (double gain)
{
    if (gain <= 1.0e-6)
        return "-inf dB";
    const double db = 20.0 * std::log10 (gain);
    return (db >= 0.0 ? "+" : "") + juce::String (db, 1) + " dB";
}

float ProjectModel::GainToOpacity (double gain)
{
    // 用户问题 2：片段音量要有"透明度"视觉反馈，但最低也不准完全透明。
    // 线性映射到 [kClipMinOpacity, 1]：gain = 1（原始音量）完全不透明，
    // gain = 0（静音）仍保留 kClipMinOpacity —— 始终看得见、点得到、能再调回来。
    const double normalised = juce::jlimit (0.0, 1.0, gain / 1.0);
    return (float) (kClipMinOpacity + (1.0 - kClipMinOpacity) * normalised);
}

//==============================================================================
int ProjectModel::AddMIDIClip (int track_id, double start_beat, double length_beats)
{
    // 主树与 pattern 内嵌轨道同一判据（都要乐器轨）。
    auto track = FindTrackTree (track_id);
    if (! track.isValid() || (TrackType) (int) track.getProperty (kPropTrackType) != TrackType::kInstrument)
        return -1;

    return AddClipToTrackTree (track, start_beat, length_beats, juce::File(), true);
}

//==============================================================================
// 修正：音频片段原地转鼓机。
//==============================================================================
void ProjectModel::ConvertAudioClipToDrumClip (int clip_id, double length_beats)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;

    clip.setProperty (kPropClipLengthBeats, juce::jmax (0.25, length_beats), &_undo_manager);
    // 修正：**保留音频数据**（filePath / sourceOffset 等）——
    // 音频鼓机的格子要发的是"转化源的声音"，清掉音频就彻底没声了。
    // 这里只加 Notes 子树当触发点，长度改成 4 小节。
    clip.setProperty (kPropClipDrum, true, &_undo_manager);
    if (! clip.getChildWithName (kNodeNotes).isValid())
        clip.appendChild (juce::ValueTree (kNodeNotes), &_undo_manager);
}

bool ProjectModel::IsMIDIClip (int clip_id) const noexcept
{
    auto clip = GetClip (clip_id);
    return clip.isValid() && clip.getChildWithName (kNodeNotes).isValid();
}

juce::ValueTree ProjectModel::GetNotesTree (int clip_id) const noexcept
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return {};
    return clip.getChildWithName (kNodeNotes);
}

int ProjectModel::GetNumNotes (int clip_id) const noexcept
{
    const auto notes = GetNotesTree (clip_id);
    return notes.isValid() ? notes.getNumChildren() : 0;
}

juce::ValueTree ProjectModel::GetNote (int note_id) const noexcept
{
    const auto tracks = _state.getChildWithName (kNodeTracks);
    if (! tracks.isValid())
        return {};

    // 必须递归 pattern 嵌套子树（pattern 钢琴窗内移动/拉长/删除音符
    // 都经 GetNote -> GetNoteInClip 定位；此前只搜主树导致这些操作全部无效）。
    for (const auto& track : tracks)
    {
        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;

        for (const auto& clip : clips)
        {
            const auto notes = clip.getChildWithName (kNodeNotes);
            if (notes.isValid())
            {
                for (const auto& note : notes)
                {
                    if ((int) note.getProperty (kPropNoteId) == note_id)
                        return note;
                }
            }

            // pattern 嵌套片段：递归其 PatternData 子树。
            const auto pattern_data = clip.getChildWithName (juce::Identifier ("PatternData"));
            if (! pattern_data.isValid())
                continue;
            const auto pattern_tracks = pattern_data.getChildWithName (kNodeTracks);
            if (! pattern_tracks.isValid())
                continue;
            for (const auto& pattern_track : pattern_tracks)
            {
                const auto pattern_clips = pattern_track.getChildWithName (kNodeClips);
                if (! pattern_clips.isValid())
                    continue;
                for (const auto& pattern_clip : pattern_clips)
                {
                    const auto p_notes = pattern_clip.getChildWithName (kNodeNotes);
                    if (! p_notes.isValid())
                        continue;
                    for (const auto& note : p_notes)
                    {
                        if ((int) note.getProperty (kPropNoteId) == note_id)
                            return note;
                    }
                }
            }
        }
    }
    return {};
}

juce::ValueTree ProjectModel::GetNoteInClip (int clip_id, int note_id) const noexcept
{
    if (clip_id < 0)
        return GetNote (note_id);

    const auto note = GetNote (note_id);
    if (! note.isValid())
        return {};

    const auto notes = note.getParent();
    const auto clip = notes.isValid() ? notes.getParent() : juce::ValueTree();
    if (! clip.isValid() || (int) clip.getProperty (kPropClipId) != clip_id)
        return {};

    return note;
}

//==============================================================================
// （用户第 2 项）：在整曲拍位处把片段切成两半。
// 为什么必须"复制整棵子树再改坐标"，而不是"建两个新片段各自搬内容"：
// 片段下面可能挂着 Notes / Points / PatternData 三种子树，逐个搬等于把
// 序列化结构再实现一遍，漏一种就是"切完音频/自动化丢了"。
//==============================================================================
int ProjectModel::SplitClipAt (int clip_id, double at_song_beat)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return -1;

    const double start = (double) clip.getProperty (kPropClipStartBeat);
    const double length = (double) clip.getProperty (kPropClipLengthBeats);
    const double end = start + length;
    // 切点必须严格在片段内部：贴边切只会造出 0 长度片段。
    if (! (at_song_beat > start + 1.0e-3 && at_song_beat < end - 1.0e-3))
        return -1;

    auto parent = clip.getParent();
    if (! parent.isValid())
        return -1;

    const double shift = at_song_beat - start;

    auto right = clip.createCopy();
    const int right_id = _next_clip_id++;
    right.setProperty (kPropClipId, right_id, nullptr);
    right.setProperty (kPropClipStartBeat, at_song_beat, &_undo_manager);
    right.setProperty (kPropClipLengthBeats, end - at_song_beat, &_undo_manager);

    // 音频片段：右半从源里的 shift 处开始（否则会重播同一段）。
    if (IsAudioClip (clip_id))
        right.setProperty (kPropClipSourceOffsetBeats,
                           (double) clip.getProperty (kPropClipSourceOffsetBeats, 0.0) + shift,
                           nullptr);

    // ---- 右半：内部坐标减 shift，越界的删掉 ----
    {
        auto notes = right.getChildWithName (kNodeNotes);
        if (notes.isValid())
            for (int i = notes.getNumChildren(); --i >= 0;)
            {
                auto note = notes.getChild (i);
                const double p = (double) note.getProperty (kPropNoteStartBeat);
                if (p < shift - 1.0e-6)
                {
                    notes.removeChild (i, nullptr);
                    continue;
                }
                note.setProperty (kPropNoteStartBeat, p - shift, nullptr);
            }

        auto points = right.getChildWithName (kNodeAutomationPoints);
        if (points.isValid())
            for (int i = points.getNumChildren(); --i >= 0;)
            {
                auto point = points.getChild (i);
                const double p = (double) point.getProperty (kPropAutomationPointBeat);
                if (p < shift - 1.0e-6)
                {
                    points.removeChild (i, nullptr);
                    continue;
                }
                point.setProperty (kPropAutomationPointBeat, p - shift, nullptr);
            }

        // pattern 内嵌片段：位置整体左移（内容仍是循环，不重排）。
        auto pattern_data = right.getChildWithName (juce::Identifier ("PatternData"));
        if (pattern_data.isValid())
            for (const auto& p_track : pattern_data)
            {
                auto p_clips = p_track.getChildWithName (kNodeClips);
                if (! p_clips.isValid())
                    continue;
                for (auto p_clip : p_clips)   // 按值取句柄：ValueTree 是共享指针，const 引用不能写
                {
                    const double s0 = (double) p_clip.getProperty (kPropClipStartBeat);
                    p_clip.setProperty (kPropClipStartBeat, juce::jmax (0.0, s0 - shift), nullptr);
                }
            }
    }

    // ---- 左半：长度收到切点，越界内容删掉 / 跨界音符截断 ----
    clip.setProperty (kPropClipLengthBeats, shift, &_undo_manager);
    {
        auto notes = clip.getChildWithName (kNodeNotes);
        if (notes.isValid())
            for (int i = notes.getNumChildren(); --i >= 0;)
            {
                auto note = notes.getChild (i);
                const double p = (double) note.getProperty (kPropNoteStartBeat);
                if (p >= shift - 1.0e-6)
                {
                    notes.removeChild (i, &_undo_manager);
                    continue;
                }
                const double len = (double) note.getProperty (kPropNoteLengthBeats);
                if (p + len > shift + 1.0e-6)
                    note.setProperty (kPropNoteLengthBeats,
                                      juce::jmax (0.015625, shift - p), &_undo_manager);
            }

        auto points = clip.getChildWithName (kNodeAutomationPoints);
        if (points.isValid())
            for (int i = points.getNumChildren(); --i >= 0;)
                if ((double) points.getChild (i).getProperty (kPropAutomationPointBeat)
                        > shift + 1.0e-6)
                    points.removeChild (i, &_undo_manager);
    }

    parent.appendChild (right, &_undo_manager);
    return right_id;
}

int ProjectModel::AddNote (int clip_id, int pitch, double start_beat, double length_beats,
                           double velocity, bool one_shot, int channel)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return -1;

    auto notes = clip.getOrCreateChildWithName (kNodeNotes, nullptr);

    juce::ValueTree new_note (juce::Identifier ("Note"));
    new_note.setProperty (kPropNoteId, _next_note_id, nullptr);
    new_note.setProperty (kPropNotePitch, juce::jlimit (0, 127, pitch), nullptr);
    new_note.setProperty (kPropNoteStartBeat, juce::jmax (0.0, start_beat), nullptr);
    // （用户问题 9）：长度下限由 0.25 拍（十六分音符）放宽到 1/64 拍。
    // 旧下限会让"1/32、1/64 网格下拖出的短音符"在写入模型时被抬高到 0.25 拍，
    // 用户看到的就是"放置后长度自己变了"（时值被真正改写）。
    // 真正的合理性下限由 UI 侧按当前网格单元决定（见 PianoRollComponent）。
    new_note.setProperty (kPropNoteLengthBeats, juce::jmax (0.015625, length_beats), nullptr);
    new_note.setProperty (kPropNoteVelocity, juce::jlimit (0.0, 1.0, velocity), nullptr);
    new_note.setProperty (kPropNotePan, 0.0, nullptr);   // 音符声像 -1..1
    // 表情显式写 1.0 —— 缺省属性在保存时会写成 null，读回来变 0 就把音符压成静音了。
    new_note.setProperty (kPropNoteExpression, 1.0, nullptr);
    // 显式写默认值（可空属性保存/读取都要容错，见工程规范）。
    new_note.setProperty (kPropNoteOneShot, one_shot, nullptr);
    // 音符通道（普通音符 1；MPE 导入保留成员通道）。
    new_note.setProperty (kPropNoteChannel, juce::jlimit (1, 16, channel), nullptr);

    notes.appendChild (new_note, &_undo_manager);
    return _next_note_id++;
}

void ProjectModel::SetClipMpeData (int clip_id, const juce::String& data)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    if (data.isEmpty())
        clip.removeProperty (kPropClipMpeEvents, &_undo_manager);
    else
        clip.setProperty (kPropClipMpeEvents, data, &_undo_manager);
}

juce::String ProjectModel::GetClipMpeData (int clip_id) const
{
    const auto clip = GetClip (clip_id);
    return clip.isValid() ? clip.getProperty (kPropClipMpeEvents, juce::String()).toString()
                          : juce::String();
}

void ProjectModel::RemoveNote (int clip_id, int note_id)
{
    auto note = GetNoteInClip (clip_id, note_id);
    if (! note.isValid())
        return;

    auto notes = note.getParent();
    if (notes.isValid())
        notes.removeChild (note, &_undo_manager);
}

void ProjectModel::SetNotePitch (int clip_id, int note_id, int pitch)
{
    auto note = GetNoteInClip (clip_id, note_id);
    if (note.isValid())
        note.setProperty (kPropNotePitch, juce::jlimit (0, 127, pitch), &_undo_manager);
}

void ProjectModel::SetNoteStartBeat (int clip_id, int note_id, double start_beat)
{
    auto note = GetNoteInClip (clip_id, note_id);
    if (note.isValid())
        note.setProperty (kPropNoteStartBeat, juce::jmax (0.0, start_beat), &_undo_manager);
}

void ProjectModel::SetNoteLengthBeats (int clip_id, int note_id, double length_beats)
{
    auto note = GetNoteInClip (clip_id, note_id);
    if (note.isValid())
        note.setProperty (kPropNoteLengthBeats, juce::jmax (0.25, length_beats), &_undo_manager);
}

void ProjectModel::SetNoteVelocity (int clip_id, int note_id, double velocity)
{
    auto note = GetNoteInClip (clip_id, note_id);
    if (note.isValid())
        note.setProperty (kPropNoteVelocity, juce::jlimit (0.0, 1.0, velocity), &_undo_manager);
}

// 音符声像 -1（左）.. +1（右）。
void ProjectModel::SetNotePan (int clip_id, int note_id, double pan)
{
    auto note = GetNoteInClip (clip_id, note_id);
    if (note.isValid())
        note.setProperty (kPropNotePan, juce::jlimit (-1.0, 1.0, pan), &_undo_manager);
}

//==============================================================================
// （表现力层）：音符表情（0..1）+ 片段级表情 CC 号（默认 11）。
//==============================================================================
void ProjectModel::SetNoteExpression (int clip_id, int note_id, double value)
{
    auto note = GetNoteInClip (clip_id, note_id);
    if (note.isValid())
        note.setProperty (kPropNoteExpression, juce::jlimit (0.0, 1.0, value), &_undo_manager);
}

void ProjectModel::SetClipExpressionCc (int clip_id, int cc)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    const int clamped = juce::jlimit (0, 127, cc);
    // 与 gain / sourceOffset 同一约定：默认值（11 = Expression）不写盘，保持 .jhost 干净。
    if (clamped == 11)
        clip.removeProperty (kPropClipExpressionCc, &_undo_manager);
    else
        clip.setProperty (kPropClipExpressionCc, clamped, &_undo_manager);
}

int ProjectModel::GetClipExpressionCc (int clip_id) const noexcept
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return 11;
    return juce::jlimit (0, 127, (int) clip.getProperty (kPropClipExpressionCc, 11));
}

//==============================================================================
// Pattern 片段
int ProjectModel::AddPatternClip (int track_id, double start_beat, double length_beats)
{
    auto track = GetTrack (track_id);
    if (! track.isValid()
        || (TrackType) (int) track.getProperty (kPropTrackType) != TrackType::kPattern)
        return -1;

    auto clips = track.getOrCreateChildWithName (kNodeClips, nullptr);

    juce::ValueTree new_clip (juce::Identifier ("Clip"));
    new_clip.setProperty (kPropClipId, _next_clip_id, nullptr);
    new_clip.setProperty (kPropClipStartBeat, juce::jmax (0.0, start_beat), nullptr);
    new_clip.setProperty (kPropClipLengthBeats, juce::jmax (0.25, length_beats), nullptr);
    new_clip.setProperty (kPropClipFileName, "Pattern", nullptr);
    // pattern 单循环长度独立于片段长度（片段可拉长成多个循环）。
    new_clip.setProperty (kKeyPatternLength, juce::jmax (4.0, length_beats), nullptr);
    juce::ValueTree pattern_data (juce::Identifier ("PatternData"));
    pattern_data.appendChild (juce::ValueTree (kNodeTracks), nullptr);
    new_clip.appendChild (pattern_data, nullptr);

    clips.appendChild (new_clip, &_undo_manager);
    return _next_clip_id++;
}

int ProjectModel::GetPatternGroupId (int clip_id) const noexcept
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return 0;

    // c：组粒度改为**pattern 轨道**（一个轨道一个组）。
    // 读取顺序：轨道上的关联组优先（新语义），片段上的属性作为旧工程兼容。
    if (const int from_track = GetPatternGroupIdOfTrack (GetTrackOfClip (clip_id)); from_track > 0)
        return from_track;
    return (int) clip.getProperty (kPropPatternGroupId, 0);
}

void ProjectModel::SetPatternGroupId (int clip_id, int group_id)
{
    auto clip = GetClip (clip_id);
    if (clip.isValid())
        clip.setProperty (kPropPatternGroupId, group_id, &_undo_manager);
}

//==============================================================================
// c：pattern 轨道 <-> 组 的关联（组由 pattern 轨道拥有）。
//==============================================================================
int ProjectModel::GetPatternGroupIdOfTrack (int track_id) const noexcept
{
    const auto track = GetTrack (track_id);
    if (! track.isValid())
        return 0;
    return (int) track.getProperty (kPropPatternGroupId, 0);
}

void ProjectModel::SetPatternGroupIdOfTrack (int track_id, int group_id)
{
    auto track = GetTrack (track_id);
    if (track.isValid())
        track.setProperty (kPropPatternGroupId, group_id, &_undo_manager);
}

bool ProjectModel::IsPatternGroup (int group_id) const noexcept
{
    if (group_id <= 0)
        return false;
    const auto tracks = GetTracksTree();
    for (const auto& t : tracks)
        if ((int) t.getProperty (kPropPatternGroupId, 0) == group_id)
            return true;
    return false;
}

//==============================================================================
// 保证 pattern 组的图上存在"输入 -> Fader -> 输出"链（幂等）。
// 旧工程/新建的组默认图是 输入 -> 输出（无 Fader），这里把 Fader 插进去。
//==============================================================================
void ProjectModel::EnsurePatternGroupFader (int group_id)
{
    if (group_id <= 0 || ! IsGroup (group_id))
        return;

    auto& graph = GetOrCreateTrackGraph (group_id);
    const MixNodeID in = graph.GetInputNode();
    const MixNodeID out = graph.GetOutputNode();
    if (in == kInvalidNodeID || out == kInvalidNodeID)
        return;   // 用户把端点删过（异常工程）：不动它

    MixNodeID fader = graph.FindFaderNode();
    if (fader != kInvalidNodeID)
        return;   // 已经有了

    fader = graph.AddNode (MixNodeType::kFader);
    graph.SetNodePosition (fader, 230, 160);

    // 拆掉"输入 -> 输出"直连，改成"输入 -> Fader -> 输出"。
    graph.RemoveConnection ({ in, 1 }, { out, 0 });
    graph.AddConnection ({ in, 1 }, { fader, 0 });
    graph.AddConnection ({ fader, 1 }, { out, 0 });
    // 这个 Fader 就是 pattern 行两个旋钮的落点 = 该图的"默认 Fader"（不可删）。
    graph.MarkDefaultFader (fader);
}

//==============================================================================
// pattern 内轨道默认出口 = 所在 pattern 的组（用户："所有内部轨道的默认图……
// 只有一个区别：Audioout(Masterbus) 要变成 Audioout(所在 pattern 对应的组)"）。
// 只在新建轨道时调用 —— 用户之后可以像普通轨道一样改这个路由终点。
//==============================================================================
void ProjectModel::RoutePatternTrackToGroup (int clip_id, int pattern_track_id)
{
    const int group_id = CreateGroupForPattern (clip_id);
    if (group_id <= 0)
        return;

    auto& graph = GetOrCreateTrackGraph (pattern_track_id);
    if (const auto* check = GetTrackGraph (pattern_track_id); check == nullptr)
        return;
    const MixNodeID out = graph.GetOutputNode();
    if (out == kInvalidNodeID)
        return;
    graph.SetNodeRouteTargets (out, { group_id });
}

//==============================================================================
// 给 pattern 建同名组（重复调用返回原组，不重复建）。
// 名字取 pattern 所在容器轨的名字；组是混音实体（GroupAudioIn/Out），
// pattern 内轨道默认出口指向它 —— "pattern 是方便混音和循环的集合"。
// c：组粒度改为 pattern **轨道**（轨道创建时就已建好，这里只兜底
// 旧工程 / 手工删组后的重建），并且组里必须有 Fader（旋钮落点）。
//==============================================================================
int ProjectModel::CreateGroupForPattern (int clip_id)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return -1;

    // 轨道上已有组（新语义）→ 直接用，顺便补写片段属性保证旧代码能读到。
    const int track_id = GetTrackOfClip (clip_id);
    if (const int from_track = GetPatternGroupIdOfTrack (track_id);
        from_track > 0 && IsGroup (from_track))
    {
        if ((int) clip.getProperty (kPropPatternGroupId, 0) != from_track)
            clip.setProperty (kPropPatternGroupId, from_track, nullptr);
        EnsurePatternGroupFader (from_track);
        return from_track;
    }

    // 旧工程：片段属性里可能已经有一个组。
    if (const int existing = (int) clip.getProperty (kPropPatternGroupId, 0);
        existing > 0 && IsGroup (existing))
    {
        if (track_id > 0 && GetPatternGroupIdOfTrack (track_id) <= 0)
            SetPatternGroupIdOfTrack (track_id, existing);
        EnsurePatternGroupFader (existing);
        return existing;
    }

    juce::String name;
    const auto tracks = GetTracksTree();
    for (const auto& t : tracks)
    {
        const auto clips = t.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;
        for (const auto& c : clips)
            if ((int) c.getProperty (kPropClipId) == clip_id)
                name = t.getProperty (kPropTrackName).toString();
    }
    const int group_id = AddGroup (name.isEmpty()
                                       ? juce::String (u8"Pattern ") + juce::String (clip_id)
                                       : name);
    if (group_id > 0)
    {
        // 同 AddTrack：先插 Fader，再写关联属性（属性变化触发引擎重同步组图）。
        EnsurePatternGroupFader (group_id);
        if (track_id > 0)
            SetPatternGroupIdOfTrack (track_id, group_id);
        SetPatternGroupId (clip_id, group_id);
    }
    return group_id;
}

//==============================================================================
// d：旧工程补全 pattern 混音结构（幂等；不写撤销步骤）。
//==============================================================================
void ProjectModel::MigrateLegacyPatterns()
{
    const auto tracks = GetTracksTree();
    if (! tracks.isValid())
        return;

    for (const auto& track : tracks)
    {
        if ((TrackType) (int) track.getProperty (kPropTrackType) != TrackType::kPattern)
            continue;

        const int track_id = (int) track.getProperty (kPropTrackId);
        if (track_id <= 0)
            continue;
        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;

        // ---- ① 需要一个关联组 ----
        int group_id = GetPatternGroupIdOfTrack (track_id);
        if (group_id <= 0 || ! IsGroup (group_id))
        {
            group_id = 0;
            for (const auto& clip : clips)
            {
                const int clip_id = (int) clip.getProperty (kPropClipId);
                if (clip_id <= 0 || ! IsPatternClip (clip_id))
                    continue;
                // CreateGroupForPattern 会优先用片段上的旧属性，否则按轨道名新建。
                group_id = CreateGroupForPattern (clip_id);
                if (group_id > 0)
                    break;
            }
        }
        if (group_id <= 0)
            continue;

        if (GetPatternGroupIdOfTrack (track_id) != group_id)
        {
            auto mutable_track = GetTrack (track_id);
            if (mutable_track.isValid())
                mutable_track.setProperty (kPropPatternGroupId, group_id, nullptr);
        }
        EnsurePatternGroupFader (group_id);

        // ---- ② 内部轨道默认出口指向组（只在它没有任何目标时补） ----
        for (const auto& clip : clips)
        {
            const int clip_id = (int) clip.getProperty (kPropClipId);
            if (clip_id <= 0 || ! IsPatternClip (clip_id))
                continue;

            const auto p_tracks = GetPatternTracks (clip_id);
            if (! p_tracks.isValid())
                continue;

            for (const auto& p_track : p_tracks)
            {
                const auto p_type = (TrackType) (int) p_track.getProperty (kPropTrackType);
                if (p_type != TrackType::kAudio && p_type != TrackType::kInstrument)
                    continue;   // 自动化轨没有引擎节点
                const int pid = (int) p_track.getProperty (kPropTrackId);
                if (pid <= 0)
                    continue;

                auto& graph = GetOrCreateTrackGraph (pid);
                const auto out = graph.GetOutputNode();
                if (out == kInvalidNodeID)
                    continue;
                if (graph.GetNodeRouteTargets (out).empty())
                    graph.SetNodeRouteTargets (out, { group_id });
            }
        }
    }
}

bool ProjectModel::IsPatternClip (int clip_id) const noexcept
{
    auto clip = GetClip (clip_id);
    return clip.isValid() && clip.getChildWithName (juce::Identifier ("PatternData")).isValid();
}

//==============================================================================
// 片段级 CC 曲线（单字符串属性，旧工程读成"没有曲线"）。
//==============================================================================
CcLaneMap ProjectModel::GetClipCcLanes (int clip_id) const
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return {};
    return ParseCcLanes (clip.getProperty (kPropClipCcLanes, juce::String()).toString());
}

void ProjectModel::SetClipCcLanes (int clip_id, const CcLaneMap& lanes)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    const auto text = SerializeCcLanes (lanes);
    if (clip.getProperty (kPropClipCcLanes, juce::String()).toString() == text)
        return;
    if (text.isEmpty())
        clip.removeProperty (kPropClipCcLanes, &_undo_manager);
    else
        clip.setProperty (kPropClipCcLanes, text, &_undo_manager);
}

void ProjectModel::SetCcCurvePoint (int clip_id, int cc, double beat, double value, int ease)
{
    auto lanes = GetClipCcLanes (clip_id);
    auto& points = lanes[juce::jlimit (0, 127, cc)];
    for (auto& point : points)
    {
        if (std::abs (point.beat - beat) < 1.0e-4)
        {
            point.value = juce::jlimit (0.0, 1.0, value);
            point.ease = juce::jlimit (0, 3, ease);
            SetClipCcLanes (clip_id, lanes);
            return;
        }
    }
    CcPoint created;
    created.beat = juce::jmax (0.0, beat);
    created.value = juce::jlimit (0.0, 1.0, value);
    created.ease = juce::jlimit (0, 3, ease);
    points.push_back (created);
    std::sort (points.begin(), points.end(),
               [] (const CcPoint& a, const CcPoint& b) { return a.beat < b.beat; });
    SetClipCcLanes (clip_id, lanes);
}

void ProjectModel::RemoveCcCurvePoint (int clip_id, int cc, double beat)
{
    auto lanes = GetClipCcLanes (clip_id);
    const auto it = lanes.find (juce::jlimit (0, 127, cc));
    if (it == lanes.end())
        return;
    auto& points = it->second;
    for (auto point_it = points.begin(); point_it != points.end(); ++point_it)
    {
        if (std::abs (point_it->beat - beat) < 1.0e-4)
        {
            points.erase (point_it);
            break;
        }
    }
    if (points.empty())
        lanes.erase (it);
    SetClipCcLanes (clip_id, lanes);
}

//==============================================================================
// 把"写在音符上"的 pan / expression 搬成片段级 CC 曲线。
//==============================================================================
void ProjectModel::MigrateNoteParamsToCcCurves (int clip_id)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;
    const auto notes = clip.getChildWithName (kNodeNotes);
    if (! notes.isValid() || notes.getNumChildren() == 0)
        return;

    auto lanes = ParseCcLanes (clip.getProperty (kPropClipCcLanes, juce::String()).toString());
    bool changed = false;

    // pan：-1..1 -> 0..1；缺省 0（居中）不生成点。
    if (lanes.find (10) == lanes.end())
    {
        std::map<long long, double> by_beat;
        for (const auto& note : notes)
        {
            const double pan = (double) note.getProperty (kPropNotePan, 0.0);
            if (std::abs (pan) < 1.0e-4)
                continue;
            const double beat = juce::jmax (0.0,
                                            (double) note.getProperty (kPropNoteStartBeat, 0.0));
            by_beat[(long long) std::llround (beat * 1000.0)]
                = juce::jlimit (0.0, 1.0, (pan + 1.0) * 0.5);
        }
        CcPointList pan_points;
        for (const auto& entry : by_beat)
        {
            CcPoint point;
            point.beat = (double) entry.first / 1000.0;
            point.value = entry.second;
            point.ease = kCcEaseHold;   // 旧工程的逐音符参数是离散值 → 阶梯
            pan_points.push_back (point);
        }
        if (! pan_points.empty())
        {
            lanes[10] = pan_points;
            changed = true;
        }
    }

    // expression：缺省 1 = 满值，不生成点。
    if (lanes.find (11) == lanes.end())
    {
        std::map<long long, double> by_beat;
        for (const auto& note : notes)
        {
            const double expr = juce::jlimit (0.0, 1.0,
                                              (double) note.getProperty (kPropNoteExpression, 1.0));
            if (expr > 0.999)
                continue;
            const double beat = juce::jmax (0.0,
                                            (double) note.getProperty (kPropNoteStartBeat, 0.0));
            by_beat[(long long) std::llround (beat * 1000.0)] = expr;
        }
        CcPointList expr_points;
        for (const auto& entry : by_beat)
        {
            CcPoint point;
            point.beat = (double) entry.first / 1000.0;
            point.value = entry.second;
            point.ease = kCcEaseHold;   // 旧工程的逐音符参数是离散值 → 阶梯
            expr_points.push_back (point);
        }
        if (! expr_points.empty())
        {
            lanes[11] = expr_points;
            changed = true;
        }
    }

    if (changed)
        clip.setProperty (kPropClipCcLanes, SerializeCcLanes (lanes), nullptr);
}

void ProjectModel::MigrateNoteParamsToCcCurves()
{
    std::vector<int> clip_ids;
    std::function<void (const juce::ValueTree&)> walk = [&] (const juce::ValueTree& tree)
    {
        if (tree.getType() == juce::Identifier ("Clip"))
            clip_ids.push_back ((int) tree.getProperty (kPropClipId, 0));
        for (int i = 0; i < tree.getNumChildren(); ++i)
            walk (tree.getChild (i));
    };
    walk (_state);

    for (const int id : clip_ids)
        if (id > 0)
            MigrateNoteParamsToCcCurves (id);
}

//==============================================================================
// CC 曲线的插值模式（阶梯 / 线性）。
//==============================================================================
int ProjectModel::GetCcCurveMode (int clip_id, int cc) const
{
    const auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return 1;   // 缺省 = 阶梯
    const juce::String text = clip.getProperty (kPropClipCcModes, juce::String()).toString();
    if (text.isEmpty())
        return 1;
    juce::StringArray items;
    items.addTokens (text, "|", "");
    for (const auto& item : items)
    {
        const int colon = item.indexOfChar (':');
        if (colon <= 0)
            continue;
        if (item.substring (0, colon).getIntValue() == cc)
            return juce::jlimit (0, 3, item.substring (colon + 1).getIntValue());
    }
    return 1;
}

void ProjectModel::SetCcCurveMode (int clip_id, int cc, int mode)
{
    auto clip = GetClip (clip_id);
    if (! clip.isValid())
        return;

    // 记录模式
    std::map<int, int> modes;
    const juce::String text = clip.getProperty (kPropClipCcModes, juce::String()).toString();
    juce::StringArray items;
    items.addTokens (text, "|", "");
    for (const auto& item : items)
    {
        const int colon = item.indexOfChar (':');
        if (colon <= 0)
            continue;
        modes[item.substring (0, colon).getIntValue()] = item.substring (colon + 1).getIntValue();
    }
    modes[cc] = juce::jlimit (0, 3, mode);

    juce::StringArray out;
    for (const auto& entry : modes)
        out.add (juce::String (entry.first) + ":" + juce::String (entry.second));
    clip.setProperty (kPropClipCcModes, out.joinIntoString ("|"), &_undo_manager);

    // 关键点一起改（整条曲线一个模式）
    auto lanes = ParseCcLanes (clip.getProperty (kPropClipCcLanes, juce::String()).toString());
    const auto it = lanes.find (cc);
    if (it == lanes.end() || it->second.empty())
        return;
    for (auto& point : it->second)
        point.ease = juce::jlimit (0, 3, mode);
    clip.setProperty (kPropClipCcLanes, SerializeCcLanes (lanes), &_undo_manager);
}

} // namespace august
