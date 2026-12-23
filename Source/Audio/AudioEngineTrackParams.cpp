//==============================================================================
// AudioEngine · 轨道参数与可听性 / Pattern 展开（从 AudioEngine.cpp 拆出）
// 职责：轨道推子/声像写回处理器（RefreshAllTrackOutParams / UpdateTrackOutParams）、
// 可听性判定（IsTrackAudible / IsNestedTrackAudible，含 solo/mute 与组门控）、
// pattern 轨道的片段与音符展开（FlattenPattern*）、
// pattern 轨道图同步与"是否位于 pattern 数据内"的判定。
//==============================================================================

#include "AudioEngineInternal.h"

namespace august {

void AudioEngine::RefreshAllTrackOutParams()
{
    const auto tracks = _model.GetTracksTree();
    for (const auto& track : tracks)
    {
        const int track_id = (int) track.getProperty (kPropTrackId);
        UpdateTrackOutParams (track_id);

        // pattern 内嵌套轨道：与外部轨道一致，推子/静音独奏生效。
        if ((TrackType) (int) track.getProperty (kPropTrackType) != TrackType::kPattern)
            continue;
        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;
        for (const auto& clip : clips)
        {
            const int clip_id = (int) clip.getProperty (kPropClipId);
            if (! _model.IsPatternClip (clip_id))
                continue;
            const auto p_tracks = _model.GetPatternTracks (clip_id);
            if (! p_tracks.isValid())
                continue;
            for (const auto& p_track : p_tracks)
                UpdateTrackOutParams ((int) p_track.getProperty (kPropTrackId));
        }
    }
}

bool AudioEngine::IsTrackCurrentlyAudible (int track_id) const noexcept
{
    return IsTrackAudible (_model.GetTrackAnywhere (track_id));
}

bool AudioEngine::IsTrackAudible (const juce::ValueTree& track) const noexcept
{
    if (! track.isValid())
        return false;
    if ((bool) track.getProperty (kPropTrackMuted))
        return false;

    // 独奏规则：任一轨道独奏时，未独奏轨道不可听。
    const bool soloed = (bool) track.getProperty (kPropTrackSoloed);
    if (soloed)
        return true;

    const auto tracks = _model.GetTracksTree();
    for (const auto& other : tracks)
    {
        if ((bool) other.getProperty (kPropTrackSoloed) && ! (bool) other.getProperty (kPropTrackMuted))
            return false;
    }
    return true;
}

void AudioEngine::UpdateTrackOutParams (int track_id)
{
    auto& graph = _model.GetOrCreateTrackGraph (track_id);

    const auto track = _model.GetTrackAnywhere (track_id);
    if (! track.isValid())
        return;

    const double volume = (double) track.getProperty (kPropTrackVolume);
    const double pan = (double) track.getProperty (kPropTrackPan);

    // 可听性：主树轨道走全局独奏规则；pattern 内嵌套轨道再叠加
    // 嵌套静音/独奏 + 父 pattern 轨道可听性。
    bool audible;
    const int parent_clip_id = _model.GetPatternClipOfTrack (track_id);
    if (parent_clip_id > 0)
        audible = IsNestedTrackAudible (track, parent_clip_id);
    else
        audible = IsTrackAudible (track);

    //==========================================================================
    // （冻结轨）：图内输出一律关死。
    // 冻结轨的声音由 RenderFrozenTracks 直接叠加到主输出；图里如果再出声
    // （插件空转振荡 / 残音 / 片段）就是双份。MIDI 也已不再调度（见 Midi.cpp）。
    //==========================================================================
    if (IsTrackFrozenModel (track_id))
        audible = false;

    //==========================================================================
    // **推子是一个普通节点**（`MixNodeType::kFader`，音量+声像组合）。
    // · 图里有推子节点 → 音量/声像写进**它**的参数（输出节点只留静音门）；
    // 这样它在图上看得见、能改接、能删，也让"推子后发送"成为可能。
    // · 图里没有（用户删了，或工程来自"推子还在输出节点内部"的旧版本）
    // → 回退到老行为：音量/声像写进输出节点（音量控制不会因为删个节点就失效）。
    // 静音/独奏**始终**由输出节点的 gain 承担（0/1 门）—— 推子被删也还能静音。
    //==========================================================================
    const MixNodeID fader_node = graph.FindFaderNode();

    //==========================================================================
    // （用户："对于多乐器的轨道（midi 输入连接了多个 vsti），
    // M（禁音）和 S（独奏）不起作用了"）：
    // 一根轨道图里**可以有多个** TrackAudioOut / GroupAudioOut 节点（多乐器时
    // 最自然的接法就是每个 VSTi 各接一个输出，引擎也允许每个输出节点独立路由）。
    // 旧实现只对 `graph.GetOutputNode()`（"声明的"那一个）设静音门 —— 其它输出
    // 节点照旧 output，于是 M/S 只掐掉一条支路，别的 VSTi 还在响。
    // 现在：**遍历本轨图里所有输出节点处理器**，逐个设门。音量/声像仍然只写
    // 一个地方（有推子写推子；没推子写声明输出），否则同一轨的多个输出会
    // 各自乘一次音量 = 越加越响。
    //==========================================================================
    std::vector<std::pair<MixNodeID, TrackOutProcessor*>> out_processors;
    for (const auto& entry : graph.GetNodes())
    {
        const auto type = entry.second.type;
        if (type != MixNodeType::kTrackAudioOut && type != MixNodeType::kGroupAudioOut)
            continue;
        auto* p = dynamic_cast<TrackOutProcessor*> (_mix_engine.GetTrackOutProcessor (entry.first));
        if (p != nullptr)
            out_processors.emplace_back (entry.first, p);
    }

    if (out_processors.empty())
        return;

    TrackOutProcessor* declared_out = nullptr;
    for (auto& entry : out_processors)
        if (entry.first == graph.GetOutputNode())
            declared_out = entry.second;
    if (declared_out == nullptr)
        declared_out = out_processors.front().second;

    const float gate = audible ? 1.0f : 0.0f;

    if (fader_node != kInvalidNodeID)
    {
        auto* fader = _mix_engine.GetCachedUtilityProcessor (fader_node);
        if (fader == nullptr)
            fader = dynamic_cast<UtilityNodeProcessor*> (_mix_engine.GetNodeProcessor (fader_node));

        if (fader != nullptr)
        {
            // param 0 = 音量 dB（与推子同一量纲：模型 0..1 线性 → dB）
            fader->SetParamPhysical (0, juce::Decibels::gainToDecibels (volume, -60.0));
            // param 1 = 声像 -1..+1（模型同一量纲，直接用）
            fader->SetParamPhysical (1, pan);

            for (auto& entry : out_processors)
            {
                entry.second->SetGain (gate);   // 只做静音门
                entry.second->SetPan (0.0f);
            }
        }
        else
        {
            for (auto& entry : out_processors)
            {
                entry.second->SetGain (audible ? (float) volume : 0.0f);
                entry.second->SetPan ((float) pan);
            }
        }
    }
    else
    {
        // 没有推子：音量/声像写在声明输出上，其余输出只做静音门（不然重复乘音量）。
        for (auto& entry : out_processors)
        {
            if (entry.second == declared_out)
            {
                entry.second->SetGain (audible ? (float) volume : 0.0f);
                entry.second->SetPan ((float) pan);
            }
            else
            {
                entry.second->SetGain (gate);
                entry.second->SetPan (0.0f);
            }
        }
    }

    // 宿主侧音符表情（力度/声像）只对**第三方插件乐器轨**启用。
    // 内置乐器已在合成器内部按力度与 CC10 处理，若再叠加一层会双重衰减/双重声像。
    bool third_party_instrument = false;
    {
        const auto* graph_ptr = _model.GetTrackGraph (track_id);
        if (graph_ptr != nullptr)
        {
            for (const auto& node_entry : graph_ptr->GetNodes())
            {
                const auto& node = node_entry.second;
                if (node.type != MixNodeType::kPluginInstrument)
                    continue;
                if (node.plugin.IsSet() && ! node.plugin.IsBuiltin() && node.plugin.valid)
                {
                    third_party_instrument = true;
                    break;
                }
            }
        }
    }
    //==========================================================================
    // （用户："同一位置 C3 和 A3，我只改了 A3 的 V，C3 也被改了；
    // 而且同一位置两个 V 不同的音符会有音量闪烁"）：
    // 真因就在这条"宿主侧逐音符表情"链：TrackOut 每个音频块只**挑一个**音符
    // （按块起点落在哪个音符里），把它的 velocity/pan 当成整轨增益 ——
    // 同一拍位两个不同力度的音符必然互相覆盖（谁排在后面谁生效），
    // 于是"改一个变两个"，块与块之间挑中的音符还会来回切换 = 音量闪烁。
    // 力度本来就随 NoteOn 的 velocity 发给插件（插件侧是逐音符的），
    // 这条兜底反而制造了错误 —— 关掉它。声像现在走 CC 曲线 + 宿主声像，
    // 与力度无关。
    //==========================================================================
    juce::ignoreUnused (third_party_instrument);
    for (auto& entry : out_processors)
        entry.second->SetExpressionEnabled (false);

    // 冻结轨的推子/声像/静音是在 RenderFrozenTracks 里施加的
    // （它不走图），所以模型推子一变就要刷新那份快照 —— 否则拖推子不会变响。
    if (IsTrackFrozenModel (track_id))
        RefreshFrozenSnapshot();
}

// pattern 内嵌套轨道可听性：嵌套静音/独奏规则 + 父 pattern 轨道
// 在主树的可听性（父轨道静音/被全局独奏抑制时整条嵌套轨静音）。
bool AudioEngine::IsNestedTrackAudible (const juce::ValueTree& pattern_track,
                                        int pattern_clip_id) const noexcept
{
    if (! pattern_track.isValid())
        return false;
    if ((bool) pattern_track.getProperty (kPropTrackMuted))
        return false;

    // 嵌套独奏规则：pattern 内有任一嵌套轨道独奏时，只播独奏轨道。
    const bool soloed = (bool) pattern_track.getProperty (kPropTrackSoloed);
    if (soloed)
        return true;
    const auto p_tracks = _model.GetPatternTracks (pattern_clip_id);
    if (p_tracks.isValid())
    {
        for (const auto& other : p_tracks)
        {
            if ((bool) other.getProperty (kPropTrackSoloed)
                && ! (bool) other.getProperty (kPropTrackMuted))
                return false;
        }
    }

    // 父级：所属主树 pattern 轨道的可听性（全局独奏/静音规则）。
    const int parent_track_id = _model.GetTrackOfClip (pattern_clip_id);
    if (parent_track_id > 0)
    {
        const auto parent_track = _model.GetTrack (parent_track_id);
        if (parent_track.isValid() && ! IsTrackAudible (parent_track))
            return false;
    }
    return true;
}

// 展平 pattern 内部内容（相对 pattern 起点的嵌套片段；子 pattern 递归保留循环语义）。
void AudioEngine::FlattenPatternClips (int clip_id, double offset,
                                       std::vector<TrackClipPlaybackData>& out, int depth)
{
    if (depth > 3)
        return;

    const auto pattern_tracks = _model.GetPatternTracks (clip_id);
    if (! pattern_tracks.isValid())
        return;

    // 静音/独奏：有任一轨道独奏时只播放独奏轨道；静音轨道不播放。
    bool any_solo = false;
    for (const auto& track : pattern_tracks)
    {
        const int pattern_track_id = (int) track.getProperty (kPropTrackId);
        if (_model.IsPatternTrackSoloed (clip_id, pattern_track_id))
        {
            any_solo = true;
            break;
        }
    }

    for (const auto& track : pattern_tracks)
    {
        const int pattern_track_id = (int) track.getProperty (kPropTrackId);
        if (_model.IsPatternTrackMuted (clip_id, pattern_track_id))
            continue;
        if (any_solo && ! _model.IsPatternTrackSoloed (clip_id, pattern_track_id))
            continue;
        // 嵌套轨道不再有"隐藏路由链"——路由即该轨节点图输出
        // （TrackAudioOut -> 目标组），试听预览始终混合全部内容。

        FlattenPatternTrackClips (clip_id, pattern_track_id, offset, out, depth);
    }
}

//==============================================================================
// 音频鼓机的"每格触发一次完整采样"展开（主树与 pattern 内共用）。
//==============================================================================
double AudioEngine::BuildDrumVoicesForClip (int clip_id, const TrackClipPlaybackData& base,
                                            double abs_start_beat, double bpm,
                                            std::vector<TrackClipPlaybackData>& out)
{
    out.clear();

    const auto clip = _model.GetClip (clip_id);
    if (! clip.isValid() || ! (bool) clip.getProperty (kPropClipDrum, false))
        return 0.0;
    if (clip.getProperty (kPropClipFilePath, juce::String()).toString().isEmpty())
        return 0.0;

    const auto notes = clip.getChildWithName (kNodeNotes);
    const auto decoded = _decoded_clips.find (clip_id);
    if (! notes.isValid() || decoded == _decoded_clips.end() || decoded->second == nullptr)
        return 0.0;

    const double rate = [&] () -> double
    {
        const auto it = _clip_sample_rates.find (clip_id);
        return it != _clip_sample_rates.end() && it->second > 0.0 ? it->second : 44100.0;
    }();
    const double eff_bpm = juce::jmax (20.0, bpm > 0.0 ? bpm : 120.0);
    // 采样总长换算成拍：与下面每个声部的 start_bpm 用**同一个 BPM**，
    // 否则读指针速度与长度不一致（BPM 自动化时采样会被拉长/压短）。
    const double sample_beats = (double) decoded->second->getNumSamples() / rate
                                * (eff_bpm / 60.0);

    for (const auto& note : notes)
    {
        TrackClipPlaybackData voice = base;
        voice.clip_id = clip_id;
        voice.is_drum_clip = false;
        voice.drum_voices.clear();
        voice.pattern_clips.clear();
        voice.pattern_length = 0.0;
        voice.start_beat = abs_start_beat
                           + (double) note.getProperty (kPropNoteStartBeat, 0.0);
        voice.start_bpm = eff_bpm;
        // 触发一次完整采样：长度 = 采样总长，源内偏移/淡变/变速全部归零。
        voice.length_beats = juce::jmax (0.05, sample_beats);
        voice.source_offset_beats = 0.0;
        voice.fade_in_beats = 0.0;
        voice.fade_out_beats = 0.0;
        voice.polarity_invert = false;
        voice.stretch_ratio = 1.0;
        voice.declick_samples = 0;
        voice.declick_start_beat = 0.0;
        voice.xfade_buffer.reset();
        voice.buffer = decoded->second;
        voice.source_sample_rate = rate;
        out.push_back (std::move (voice));
    }
    return sample_beats;
}

// 展平单个 pattern 内轨道的片段（P3-8 路由链用；不含静音/独奏/路由过滤——
// 由调用方保证轨道有效）。offset 为相对 pattern 起点的偏移。
void AudioEngine::FlattenPatternTrackClips (int clip_id, int pattern_track_id, double offset,
                                            std::vector<TrackClipPlaybackData>& out, int depth,
                                            double bpm_override)
{
    if (depth > 3)
        return;

    // pattern 内的相对拍用父片段起点的 BPM 换算成秒（缺省 = 0 拍 BPM）。
    const double nested_bpm = bpm_override > 0.0 ? bpm_override : _model.GetBpmAtBeat (0.0);

    const auto track = _model.GetPatternTrack (clip_id, pattern_track_id);
    if (! track.isValid())
        return;

    const auto clips = track.getChildWithName (kNodeClips);
    if (! clips.isValid())
        return;

    for (const auto& clip : clips)
    {
        const int nested_id = (int) clip.getProperty (kPropClipId);
        const double start = offset + (double) clip.getProperty (kPropClipStartBeat);
        const double length = (double) clip.getProperty (kPropClipLengthBeats);

        TrackClipPlaybackData nested_data;
        nested_data.clip_id = nested_id;
        nested_data.start_beat = start;
        nested_data.length_beats = length;
        nested_data.start_bpm = nested_bpm;

        if (_model.IsPatternClip (nested_id))
        {
            // 子 pattern：保留循环语义（pattern_length + 递归展平）。
            nested_data.pattern_length = _model.GetPatternLoopLength (nested_id);
            // 子 pattern 的内容也要挂在**绝对拍**上（见下面的说明）。
            FlattenPatternClips (nested_id, start, nested_data.pattern_clips, depth + 1);
            out.push_back (nested_data);
            continue;
        }

        //==========================================================================
        // （用户："pattern 内的鼓机只有第一个格子有声音"）：
        // 鼓机片段在这里必须**展开成每格一个伪片段**，与主树同一套实现。
        // 旧代码直接把它当普通音频片段压进 out —— 一个 pattern 循环里只从片段
        // 起点播一次整段采样，所以听上去只有第一个格子响。
        //==========================================================================
        if ((bool) clip.getProperty (kPropClipDrum, false))
        {
            std::vector<TrackClipPlaybackData> voices;
            const TrackClipPlaybackData empty_base;
            if (BuildDrumVoicesForClip (nested_id, empty_base, start, nested_bpm, voices) > 0.0)
            {
                for (auto& voice : voices)
                {
                    // pattern 内的"拍 → 秒"以父片段起点 BPM 为基准（约定）。
                    voice.start_bpm = nested_bpm;
                    out.push_back (std::move (voice));
                }
                continue;
            }
            // 没解码数据（引擎还没加载）：落到下面的普通片段分支，
            // 至少不会因为"半截鼓机"变成完全静音。
        }

        //==========================================================================
        // （用户："我在 Pattern 里的音频也被扭曲了…我把它挪走程序好像
        // 还没意识到，还是播放扭曲版"）：
        // 旧实现只给嵌套片段填了 buffer / 采样率，**音频编辑参数一个都没搬**：
        // 音频模式恒 0、伸缩率恒 1、源内偏移/淡变/极性全丢 —— 于是
        // · pattern 内的音频按"相对拍 + 工程速度曲线"算读指针，摆到第 40 小节
        // 仍在用第 0 小节的速度 → 听起来被拉长/变调（用户说的"扭曲"）；
        // · 把片段挪走 / 改倍率 / 切模式之后，快照里读的还是老一套参数。
        // 现在与主树完全同一套字段（同一份 ComputeClipEffectiveStretchRatio）。
        //==========================================================================
        const auto decoded_it = _decoded_clips.find (nested_id);
        if (decoded_it != _decoded_clips.end())
        {
            nested_data.buffer = decoded_it->second;
            const auto rate_it = _clip_sample_rates.find (nested_id);
            nested_data.source_sample_rate = rate_it != _clip_sample_rates.end()
                                                 ? rate_it->second : 44100.0;
        }

        {
            const juce::String am = _model.GetClipAudioMode (nested_id);
            nested_data.audio_mode = am == "none" ? 0 : (am == "tape" ? 2 : 1);
        }
        nested_data.source_bpm = juce::jmax (0.0, (double) clip.getProperty ("sourceBpm", 0.0));
        nested_data.manual_stretch = juce::jlimit (
            0.25, 4.0, (double) clip.getProperty (kPropClipStretchRatio, 1.0));
        nested_data.source_offset_beats =
            juce::jmax (0.0, (double) clip.getProperty (kPropClipSourceOffsetBeats, 0.0));
        nested_data.polarity_invert =
            (int) clip.getProperty (kPropClipPolarityInvert, 0) != 0;
        nested_data.fade_in_beats =
            juce::jmax (0.0, (double) clip.getProperty (kPropClipFadeInBeats, 0.0));
        nested_data.fade_out_beats =
            juce::jmax (0.0, (double) clip.getProperty (kPropClipFadeOutBeats, 0.0));
        // 绝对拍基准 = 嵌套片段的绝对起点（= 父 pattern 起点 + 相对拍）。
        nested_data.stretch_ratio = ComputeClipEffectiveStretchRatio (clip, start);

        out.push_back (nested_data);
    }
}

// 展平单个 pattern 内乐器轨的音符（绝对拍，含 pattern 循环重复）。
// pattern 内乐器轨 = 独立混音轨（音符经该轨自己的 MidiIn 链播放），
// 因此只展平指定轨道；静音/独奏由该轨 TrackAudioOut 推子处理（与外部轨道一致）。
// base_beat：pattern 片段在主时间线上的起点；clip_span：该片段覆盖的拍数。
void AudioEngine::FlattenPatternTrackNotes (int clip_id, int pattern_track_id, double base_beat,
                                            double clip_span, double pattern_length,
                                            std::vector<NoteSnapshot>& out, int depth)
{
    if (depth > 3)
        return;

    const auto track = _model.GetPatternTrack (clip_id, pattern_track_id);
    if (! track.isValid()
        || (TrackType) (int) track.getProperty (kPropTrackType) != TrackType::kInstrument)
        return;

    const auto clips = track.getChildWithName (kNodeClips);
    if (! clips.isValid())
        return;

    // 按 pattern 循环重复：音符在片段覆盖范围内每隔 pattern_length 重复一次。
    // 超出片段覆盖范围的重复被丢弃（拉长的尾巴播到一半就终止），
    // 音符尾部超过片段结尾时截断（片段结束后不再发声）。
    const int repeats = juce::jmax (1, (int) std::ceil (clip_span / pattern_length));
    const double clip_end_abs = base_beat + clip_span;
    for (const auto& clip : clips)
    {
        const double clip_start = (double) clip.getProperty (kPropClipStartBeat);
        const auto notes = clip.getChildWithName (kNodeNotes);
        if (! notes.isValid())
            continue;

        for (const auto& note : notes)
        {
            const int note_id = (int) note.getProperty (kPropNoteId);
            const int pitch = (int) note.getProperty (kPropNotePitch);
            const double note_start = (double) note.getProperty (kPropNoteStartBeat);
            const double note_length = (double) note.getProperty (kPropNoteLengthBeats);
            // 逐音符力度（缺属性默认 0.8；播放下限 1/127，避免量化成 0）。
            const float velocity = juce::jlimit (
                1.0f / 127.0f, 1.0f,
                (float) (double) note.getProperty (kPropNoteVelocity, 0.8));
            const float pan = (float) (double) note.getProperty (kPropNotePan, 0.0);
            const bool one_shot = (bool) note.getProperty (kPropNoteOneShot, false);

            for (int k = 0; k < repeats; ++k)
            {
                const double abs_start = base_beat + k * pattern_length + clip_start + note_start;
                if (abs_start >= clip_end_abs)
                    break;   // 尾巴：片段已结束，不再调度新的重复

                NoteSnapshot ns;
                // 合成唯一 note_id（重复实例区分）。
                ns.clip_id = clip_id;   // pattern 音符归属 pattern 片段（焦点模式用）
                ns.note_id = note_id * 1000 + k;
                ns.pitch = pitch;
                ns.start_beat = abs_start;
                // 尾部截断：音符不能超过片段结尾。
                ns.length_beats = juce::jmin (note_length,
                                              juce::jmax (0.0, clip_end_abs - abs_start));
                ns.velocity = velocity;
                ns.pan = pan;   // pattern 音符声像
                ns.one_shot = one_shot;   // pattern 内鼓机格子同样完整触发
                ns.track_id = pattern_track_id;   // 投递到嵌套轨道自己的 MidiIn
                ns.channel = juce::jlimit (
                    1, 16, (int) note.getProperty (kPropNoteChannel, 1));
                out.push_back (ns);
            }
        }
    }
}

// 同步全部 pattern 内嵌套轨道的混音图。
// pattern 轨道自身是纯循环容器（无混音图/不参与全局图）；
// 嵌套轨道（音频/乐器）与外部轨道完全一致：各自有独立节点图，
// 同步进全局图（插件/连线/路由到组），静音独奏经 TrackAudioOut 推子生效。
void AudioEngine::SyncAllPatternTrackGraphs()
{
    const auto tracks = _model.GetTracksTree();
    if (! tracks.isValid())
        return;

    // 期望在引擎中存在的嵌套轨道集合。
    std::set<int> desired;

    for (const auto& track : tracks)
    {
        if ((TrackType) (int) track.getProperty (kPropTrackType) != TrackType::kPattern)
            continue;

        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
            continue;

        for (const auto& clip : clips)
        {
            const int clip_id = (int) clip.getProperty (kPropClipId);
            if (! _model.IsPatternClip (clip_id))
                continue;

            const auto p_tracks = _model.GetPatternTracks (clip_id);
            if (! p_tracks.isValid())
                continue;

            for (const auto& p_track : p_tracks)
            {
                const int p_track_id = (int) p_track.getProperty (kPropTrackId);
                const TrackType p_type = (TrackType) (int) p_track.getProperty (kPropTrackType);
                // 自动化轨道无需引擎节点（快照求值即可）；音频/乐器轨同步整条图。
                if (p_type != TrackType::kAudio && p_type != TrackType::kInstrument)
                    continue;

                desired.insert (p_track_id);
                const auto sync_error = SyncTrackToMixGraph (p_track_id);
                if (sync_error.IsError())
                {
                    MixLog::Log ("pattern track sync error (nested " + juce::String (p_track_id)
                                 + "): " + sync_error.message);
                }
            }
        }
    }

    // 清理不再存在的嵌套轨道引擎节点（pattern 片段被删等）。
    for (const int stale_id : _synced_pattern_track_ids)
    {
        if (desired.find (stale_id) == desired.end())
        {
            _mix_engine.RemoveTrack (stale_id);
            _model.RemoveTrackGraph (stale_id);
        }
    }
    _synced_pattern_track_ids = std::move (desired);
}

bool AudioEngine::IsInsidePatternData (const juce::ValueTree& tree)
{
    auto cursor = tree;
    while (cursor.isValid())
    {
        if (cursor.getType() == juce::Identifier ("PatternData"))
            return true;
        cursor = cursor.getParent();
    }
    return false;
}

//==============================================================================
// 读出"CC 曲线当前对本轨施加的调制"（给轨道头旋钮显示用）。
// 只在消息线程调用；读的是 TrackOut 上的两个原子量，不加锁渲染。
//==============================================================================
bool AudioEngine::GetTrackCurveModulation (int track_id, float& gain, float& pan) const
{
    gain = 1.0f;
    pan = 0.0f;
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    const auto it = _track_out_processors.find (track_id);
    if (it == _track_out_processors.end() || it->second == nullptr)
        return false;
    gain = it->second->GetCurveGain();
    pan = it->second->GetCurvePan();
    return true;
}

} // namespace august
