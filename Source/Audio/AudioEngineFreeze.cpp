//==============================================================================
// AudioEngine · 冻结 / 冻结轨播放（第 146 轮 · 批次 2）
//
// 语义（第一版，保守）：
//   · 冻结 = 把该轨（乐器 + 插入效果，**推子前**）离线渲染成一个 WAV；
//   · 冻结后图内该轨"没有声音"：片段源置空（AudioIn）+ MIDI 不调度（乐器），
//     于是插入效果/乐器都不再产生信号；
//   · 播放时把冻结 WAV 直接叠加到主输出，并施加**模型推子/声像**；
//   · 这样"改推子还有效"，但组路由/发送不参与（见文件末尾的降级说明）。
//
// 为什么不用"图内注入"：AudioIn 节点只存在于音频轨（乐器轨默认图里没有），
// 而 MixEngine 没有节点旁路接口（本批不允许改 Mix/*）。在 AudioEngine 的输出
// 级叠加是唯一不越界、且与文件试听（AudioFilePreview）同一套已验证路径的做法。
//==============================================================================

#include "AudioEngineInternal.h"

#include <algorithm>
#include <cmath>

namespace august {

namespace {

// 冻结元数据（轨道属性）。与 ProjectModelSerialization 里的字符串必须一字不差。
const juce::Identifier kPropTrackFrozen    { "frozen" };
const juce::Identifier kPropTrackFreezePath{ "freezePath" };
const juce::Identifier kPropTrackFreezeBpm { "freezeBpm" };
const juce::Identifier kPropTrackFreezeSr  { "freezeSampleRate" };
const juce::Identifier kPropTrackFreezeHash{ "freezeHash" };

// FNV-1a 64 位：把"该轨节点图 + 插件 + 参数"压成一个短指纹。
// 只用于"冻结后是不是改过东西"的判断，不做安全用途。
juce::String Fnv1aHex (const juce::String& text)
{
    juce::uint64 hash = 1469598103934665603ULL;
    const auto* data = text.toRawUTF8();
    for (size_t i = 0; i < text.getNumBytesAsUTF8(); ++i)
    {
        hash ^= (juce::uint64) (juce::uint8) data[i];
        hash *= 1099511628211ULL;
    }
    return juce::String::toHexString ((juce::int64) hash);
}

} // namespace

//==============================================================================
bool AudioEngine::IsTrackFrozenModel (int track_id) const
{
    // ValueTree 是句柄类型：拷贝仍指向同一棵树。这里要写属性，所以不能 const。
    auto track = _model.GetTrackAnywhere (track_id);
    return track.isValid() && (bool) track.getProperty (kPropTrackFrozen, false);
}

bool AudioEngine::IsTrackFrozen (int track_id) const
{
    return IsTrackFrozenModel (track_id);
}

juce::File AudioEngine::GetFrozenFilePath (int track_id) const
{
    const auto track = _model.GetTrackAnywhere (track_id);
    if (! track.isValid())
        return {};
    const auto path = track.getProperty (kPropTrackFreezePath, juce::String()).toString();
    return path.isNotEmpty() ? juce::File (path) : juce::File();
}

bool AudioEngine::IsFrozenTrackStale (int track_id) const
{
    const auto it = _frozen_stale.find (track_id);
    return it != _frozen_stale.end() && it->second;
}

//==============================================================================
juce::String AudioEngine::ComputeTrackFingerprint (const ProjectModel& model, int track_id)
{
    const auto* graph = model.GetTrackGraph (track_id);
    if (graph == nullptr)
        return {};

    juce::String text;
    text << "bpm=" << juce::String (model.GetBpm(), 6)
         << ";num=" << model.GetTimeSigNum() << ";den=" << model.GetTimeSigDen() << ";";

    // 节点按 id 升序（std::map）—— 同一张图每次序列化结果稳定。
    for (const auto& entry : graph->GetNodes())
    {
        const auto& node = entry.second;
        text << "n" << (juce::int64) entry.first
             << ":" << (int) node.type
             << ":" << node.title
             << ":" << node.plugin.name
             << ":" << node.plugin.identifier
             << ":" << node.plugin.format
             << ":" << (int) node.num_input_pins << "/" << (int) node.num_output_pins
             << "[";
        for (const double v : node.param_values)
            text << juce::String (v, 6) << ",";
        text << "]";
        for (const auto& p : node.env_points)
            text << juce::String (p.beat, 6) << "/" << juce::String (p.value, 6) << ",";
        text << ";";
    }

    for (const auto& conn : graph->GetConnections())
        text << "c" << (juce::int64) conn.source.node_id << ":" << (int) conn.source.pin_index
             << ">" << (juce::int64) conn.dest.node_id << ":" << (int) conn.dest.pin_index
             << ":" << (int) conn.data_type << ";";

    return Fnv1aHex (text);
}

//==============================================================================
bool AudioEngine::LoadFrozenBufferForTrack (int track_id)
{
    if (_frozen_buffers.find (track_id) != _frozen_buffers.end())
        return true;

    const auto file = GetFrozenFilePath (track_id);
    if (! file.existsAsFile())
        return false;

    std::unique_ptr<juce::AudioFormatReader> reader (_format_manager.createReaderFor (file));
    if (reader == nullptr || reader->lengthInSamples <= 0)
        return false;

    const int channels = juce::jlimit (1, 2, (int) reader->numChannels);
    auto buffer = std::make_shared<juce::AudioBuffer<float>> (channels,
                                                              (int) reader->lengthInSamples);
    buffer->clear();
    if (! reader->read (buffer.get(), 0, (int) reader->lengthInSamples, 0, true, true))
        return false;

    _frozen_buffers[track_id] = buffer;
    _frozen_buffer_rates[track_id] = reader->sampleRate;
    return true;
}

void AudioEngine::ReleaseFrozenBuffer (int track_id)
{
    _frozen_buffers.erase (track_id);
    _frozen_buffer_rates.erase (track_id);
}

//==============================================================================
// 发布"冻结轨渲染快照"。调用方：
//   · RebuildPlaybackSnapshot 末尾（持 _snapshot_lock）→ PublishFrozenSnapshotLocked；
//   · UpdateTrackOutParams / 冻结、解冻操作 → RefreshFrozenSnapshot（自己取锁）。
//==============================================================================
void AudioEngine::PublishFrozenSnapshotLocked()
{
    auto renders = std::make_shared<std::vector<FrozenTrackRender>>();
    auto frozen_ids = std::make_shared<std::set<int>>();

    _frozen_stale.clear();

    for (const auto& track : _model.GetTracksTree())
    {
        const int track_id = (int) track.getProperty (kPropTrackId);
        if (track_id <= 0 || ! (bool) track.getProperty (kPropTrackFrozen, false))
            continue;

        frozen_ids->insert (track_id);

        // 指纹失配：用户改过插件/参数（或插件被删）→ 不自动重渲，只标 "❄?"。
        const auto stored_hash = track.getProperty (kPropTrackFreezeHash, juce::String()).toString();
        const auto now_hash = ComputeTrackFingerprint (_model, track_id);
        _frozen_stale[track_id] = stored_hash.isNotEmpty() && now_hash.isNotEmpty()
                                  && stored_hash != now_hash;

        const auto buffer_it_initial = _frozen_buffers.find (track_id);
        if (buffer_it_initial == _frozen_buffers.end())
            LoadFrozenBufferForTrack (track_id);   // 打开工程后第一次：按 freezePath 解码

        const auto buffer_it = _frozen_buffers.find (track_id);
        if (buffer_it == _frozen_buffers.end() || buffer_it->second == nullptr)
            continue;

        FrozenTrackRender render;
        render.track_id = track_id;
        render.buffer = buffer_it->second;
        const auto rate_it = _frozen_buffer_rates.find (track_id);
        render.sample_rate = (rate_it != _frozen_buffer_rates.end() && rate_it->second > 0.0)
                                 ? rate_it->second : 44100.0;
        render.length_seconds = (double) render.buffer->getNumSamples() / render.sample_rate;
        render.gain = (float) juce::jlimit (0.0, 1.0,
                                           (double) track.getProperty (kPropTrackVolume, 0.8));
        render.pan = (float) juce::jlimit (-1.0, 1.0,
                                          (double) track.getProperty (kPropTrackPan, 0.0));
        render.audible = IsTrackAudible (track);
        renders->push_back (std::move (render));
    }

    _frozen_render_snapshot = renders;
    _frozen_track_set = frozen_ids;
}

void AudioEngine::RefreshFrozenSnapshot()
{
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
    PublishFrozenSnapshotLocked();
}

//==============================================================================
// 音频线程：把冻结轨叠加到主输出。
//
// 位置换算：冻结 WAV 是从 0 拍整曲渲染的，所以
//   源采样 = 当前播放头换算成秒 × 冻结文件采样率
// 速度地图改变后会有偏差 —— 这正是指纹里带 BPM、失配时显示 "❄?" 的原因。
//==============================================================================
void AudioEngine::RenderFrozenTracks (float* const* output_channel_data,
                                      int num_output_channels, int num_samples) noexcept
{
    if (output_channel_data == nullptr || num_output_channels <= 0 || num_samples <= 0)
        return;
    // 停止态不叠加：冻结音频是按播放头"取一段"，不走带时会变成持续的单音。
    if (! _render_playing.load (std::memory_order_relaxed))
        return;

    std::shared_ptr<const std::vector<FrozenTrackRender>> snapshot;
    std::shared_ptr<const TempoMap> tempo;
    {
        const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
        snapshot = _frozen_render_snapshot;
        tempo = _tempo_map_snapshot;
    }
    if (snapshot == nullptr || snapshot->empty())
        return;

    const double device_rate = _sample_rate.load (std::memory_order_relaxed);
    if (! (device_rate > 0.0))
        return;

    const double playhead_beat = _playhead_beats.load (std::memory_order_relaxed)
                                 + _frozen_beat_offset.load (std::memory_order_relaxed);
    if (! std::isfinite (playhead_beat) || playhead_beat < 0.0)
        return;

    const double seconds = tempo != nullptr
                               ? tempo->SecondsAt (playhead_beat)
                               : playhead_beat * 60.0
                                     / juce::jmax (1.0, _render_bpm.load (std::memory_order_relaxed));

    const int solo_track = _render_solo_track_id.load (std::memory_order_relaxed);
    constexpr float kPanNorm = juce::MathConstants<float>::sqrt2;

    for (const auto& frozen : *snapshot)
    {
        if (frozen.buffer == nullptr)
            continue;
        if (solo_track != 0 && frozen.track_id != solo_track)
            continue;
        if (solo_track == 0 && ! frozen.audible)
            continue;

        const int src_length = frozen.buffer->getNumSamples();
        const int src_channels = frozen.buffer->getNumChannels();
        if (src_length <= 1 || src_channels <= 0)
            continue;

        const double src_rate = frozen.sample_rate > 0.0 ? frozen.sample_rate : 44100.0;
        const double start = seconds * src_rate;
        if (! (start >= 0.0) || start >= (double) (src_length - 1))
            continue;

        const double step = src_rate / device_rate;

        const float angle = (frozen.pan + 1.0f) * juce::MathConstants<float>::pi / 4.0f;
        const float gain_left = frozen.gain * std::cos (angle) * kPanNorm;
        const float gain_right = frozen.gain * std::sin (angle) * kPanNorm;

        const float* src_l = frozen.buffer->getReadPointer (0);
        const float* src_r = frozen.buffer->getReadPointer (src_channels > 1 ? 1 : 0);

        for (int i = 0; i < num_samples; ++i)
        {
            const double pos = start + (double) i * step;
            if (pos >= (double) (src_length - 1))
                break;
            const int index = (int) pos;
            const float frac = (float) (pos - (double) index);
            const float l = src_l[index] + frac * (src_l[index + 1] - src_l[index]);
            const float r = src_r[index] + frac * (src_r[index + 1] - src_r[index]);

            if (num_output_channels >= 2)
            {
                if (output_channel_data[0] != nullptr)
                    output_channel_data[0][i] += l * gain_left;
                if (output_channel_data[1] != nullptr)
                    output_channel_data[1][i] += r * gain_right;
            }
            else if (output_channel_data[0] != nullptr)
            {
                output_channel_data[0][i] += 0.5f * (l * gain_left + r * gain_right);
            }
        }
    }
}

//==============================================================================
juce::String AudioEngine::FreezeTrack (int track_id, const juce::File& freeze_folder)
{
    // ValueTree 是句柄类型：拷贝仍指向同一棵树。这里要写冻结属性，不能 const。
    auto track = _model.GetTrackAnywhere (track_id);
    if (! track.isValid())
        return juce::String (u8"轨道不存在。");
    if ((TrackType) (int) track.getProperty (kPropTrackType) == TrackType::kPattern)
        return juce::String (u8"pattern 轨道是循环容器，不能冻结（请冻结里面的乐器/音频轨）。");

    if (! freeze_folder.isDirectory() && ! freeze_folder.createDirectory().wasOk())
        return juce::String (u8"无法创建 Freeze 目录：") + freeze_folder.getFullPathName();

    // 已经冻结 → 先解冻（让节点图重新出声），再按当前状态重渲。
    if (IsTrackFrozenModel (track_id))
        UnfreezeTrack (track_id);

    const double bpm = _model.GetBpm();
    const double sample_rate = _sample_rate.load (std::memory_order_relaxed) > 0.0
                                   ? _sample_rate.load (std::memory_order_relaxed)
                                   : 44100.0;
    const juce::String file_name = "track_" + juce::String (track_id)
                                   + "_" + juce::String (bpm, 3)
                                   + "_" + juce::String ((int) std::lround (sample_rate))
                                   + ".wav";
    const auto freeze_file = freeze_folder.getChildFile (file_name);
    freeze_file.deleteFile();

    // ---- 保存输出静音门（结束恢复；与分轨导出同一套做法） ----
    struct GateSave
    {
        int track_id = 0;
        TrackOutProcessor* proc = nullptr;
        float gain = 1.0f;
        float pan = 0.0f;
    };
    std::vector<GateSave> gates;

    for (const auto& t : _model.GetTracksTree())
    {
        const int id = (int) t.getProperty (kPropTrackId);
        if (id <= 0)
            continue;
        const auto* graph = _model.GetTrackGraph (id);
        if (graph == nullptr)
            continue;
        for (const auto& entry : graph->GetNodes())
        {
            const auto type = entry.second.type;
            if (type != MixNodeType::kTrackAudioOut && type != MixNodeType::kGroupAudioOut)
                continue;
            if (auto* proc = dynamic_cast<TrackOutProcessor*> (
                    _mix_engine.GetTrackOutProcessor (entry.first)))
            {
                GateSave save;
                save.track_id = id;
                save.proc = proc;
                save.gain = proc->GetGain();
                save.pan = proc->GetPan();
                gates.push_back (save);
            }
        }
    }

    // 推子归零（推子前渲染）：有推子节点就临时把音量设 0 dB、声像居中。
    const auto* graph = _model.GetTrackGraph (track_id);
    const MixNodeID fader_node = graph != nullptr ? graph->FindFaderNode() : kInvalidNodeID;
    bool fader_saved = false;
    double fader_prev_volume_db = 0.0;
    double fader_prev_pan = 0.0;
    if (fader_node != kInvalidNodeID && graph != nullptr)
    {
        const auto it = graph->GetNodes().find (fader_node);
        if (it != graph->GetNodes().end() && it->second.param_values.size() >= 2)
        {
            fader_prev_volume_db = it->second.param_values[0];
            fader_prev_pan = it->second.param_values[1];
            fader_saved = true;
            _mix_engine.SetNodeParam (fader_node, 0, 0.0);
            _mix_engine.SetNodeParam (fader_node, 1, 0.0);
        }
    }

    for (auto& gate : gates)
    {
        if (gate.track_id == track_id)
        {
            gate.proc->SetGain (1.0f);   // 推子前：输出门全开
            gate.proc->SetPan (0.0f);
        }
        else
        {
            gate.proc->SetGain (0.0f);
        }
    }

    // ---- 渲染开关：raw（不限幅、不归一化）+ 整曲 + 只算这一轨 ----
    const bool prev_raw = _export_raw_mode.exchange (true);
    const bool prev_full = _export_force_full_song.exchange (true);
    const double prev_target = _export_loudness_target.exchange (0.0);
    const int prev_solo = _render_solo_track_id.exchange (track_id);
    auto* limiter = _mix_engine.GetMasterLimiterProcessor();
    const bool prev_limiter = limiter != nullptr ? limiter->IsLimiterEnabled() : false;
    if (limiter != nullptr)
        limiter->SetLimiterEnabled (false);

    const auto error = RenderProjectToFile (freeze_file);

    // ---- 恢复 ----
    if (limiter != nullptr)
        limiter->SetLimiterEnabled (prev_limiter);
    _render_solo_track_id.store (prev_solo);
    _export_raw_mode.store (prev_raw);
    _export_force_full_song.store (prev_full);
    _export_loudness_target.store (prev_target);

    for (auto& gate : gates)
    {
        gate.proc->SetGain (gate.gain);
        gate.proc->SetPan (gate.pan);
    }
    if (fader_saved)
    {
        _mix_engine.SetNodeParam (fader_node, 0, fader_prev_volume_db);
        _mix_engine.SetNodeParam (fader_node, 1, fader_prev_pan);
    }

    if (error.isNotEmpty())
    {
        freeze_file.deleteFile();
        return error;
    }
    if (! freeze_file.existsAsFile() || freeze_file.getSize() <= 44)
    {
        freeze_file.deleteFile();
        return juce::String (u8"冻结渲染没有产生有效音频（工程是空的？）。");
    }

    // ---- 写模型属性（不改节点图；老工程没有这些属性 = 未冻结） ----
    const juce::String fingerprint = ComputeTrackFingerprint (_model, track_id);
    track.setProperty (kPropTrackFrozen, true, nullptr);
    track.setProperty (kPropTrackFreezePath, freeze_file.getFullPathName(), nullptr);
    track.setProperty (kPropTrackFreezeBpm, bpm, nullptr);
    track.setProperty (kPropTrackFreezeSr, (int) std::lround (sample_rate), nullptr);
    track.setProperty (kPropTrackFreezeHash, fingerprint, nullptr);

    ReleaseFrozenBuffer (track_id);
    if (! LoadFrozenBufferForTrack (track_id))
        MixLog::Log ("freeze: track " + juce::String (track_id)
                     + " rendered but buffer failed to decode: " + freeze_file.getFullPathName());

    // 让在响音符立刻收掉（该轨 MIDI 从此不再调度），并重建快照发布冻结态。
    _layout_version.fetch_add (1);
    RebuildPlaybackSnapshot();
    UpdateTrackOutParams (track_id);

    MixLog::Log ("freeze: track " + juce::String (track_id) + " -> "
                 + freeze_file.getFullPathName() + " (bpm " + juce::String (bpm, 3)
                 + ", sr " + juce::String ((int) std::lround (sample_rate)) + ")");
    return {};
}

juce::String AudioEngine::UnfreezeTrack (int track_id)
{
    auto track = _model.GetTrackAnywhere (track_id);
    if (! track.isValid())
        return juce::String (u8"轨道不存在。");
    if (! (bool) track.getProperty (kPropTrackFrozen, false))
        return {};   // 本来就没冻结：静默成功

    track.removeProperty (kPropTrackFrozen, nullptr);
    track.removeProperty (kPropTrackFreezePath, nullptr);
    track.removeProperty (kPropTrackFreezeBpm, nullptr);
    track.removeProperty (kPropTrackFreezeSr, nullptr);
    track.removeProperty (kPropTrackFreezeHash, nullptr);

    // 保留 WAV（用户可能还想手动用）；下次冻结会覆盖同名文件。
    ReleaseFrozenBuffer (track_id);

    _layout_version.fetch_add (1);
    RebuildPlaybackSnapshot();
    UpdateTrackOutParams (track_id);

    MixLog::Log ("unfreeze: track " + juce::String (track_id));
    return {};
}

//==============================================================================
// 降级说明（v1）：
//   · 冻结轨的播放信号直接进主输出 —— **不经过组路由 / 发送 / 主总线处理**，
//     推子与声像照常生效（在 RenderFrozenTracks 里按模型值施加）；
//   · 推子自动化不驱动冻结轨（快照里的 gain 是模型静态值）；
//   · Bounce in place（在时间线上生成真实音频片段）本批未做 —— 冻结已经覆盖
//     "省 CPU + 锁定音色"的核心用途，生成片段还牵扯片段/撤销/路径管理。
//==============================================================================

} // namespace august
