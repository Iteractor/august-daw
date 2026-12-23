//==============================================================================
// AudioEngine · 播放快照与自动化（从 AudioEngine.cpp 拆出）
// 职责：RebuildPlaybackSnapshot —— 为音频线程构建**不可变**的音符/片段快照
// （音频线程只读快照，绝不碰模型）；PushNoteExpressionToGraph；
// ResolveAutomationTargets / ApplyAutomationForBlock —— 把自动化曲线在
// 每块开头应用到推子与插件参数（实时与导出共用同一条路径）。
//==============================================================================

#include "AudioEngineInternal.h"
#include "Mix/TimeStretchVocoder.h"

#include <atomic>

namespace august {

//==============================================================================
//==============================================================================
// WSOLA 时间伸缩（变速不变调）。
// 输出长度 = 输入长度 / ratio；每帧 N 个样本、合成跳 Hs、分析跳 Ha = Hs*ratio。
// 在 natural 位置 ±kSearch 内挑一个与"上一帧自然延续段"最相似的起点（SAD 判据），
// 加 Hann 窗重叠相加并按重叠增益归一化 —— 这一步是 WSOLA 与朴素 OLA 的区别，
// 没有它会有明显梳状滤波/颤音。
// 只在消息线程调用（RebuildPlaybackSnapshot），结果放进不可变快照给音频线程读。
//==============================================================================
static std::shared_ptr<juce::AudioBuffer<float>> MakeTimeStretchedWsola (
    const juce::AudioBuffer<float>& src, double ratio) noexcept
{
    constexpr int kFrame = 1024;
    constexpr int kSynthHop = 512;

    //--------------------------------------------------------------------------
    // （用户："内置的音频倍速效果不佳，没有其他的流畅顺滑"）：
    // 旧实现的三个问题，全部出在"帧间对齐"这一步：
    // ① 搜索范围 ±128 样本（44.1k 下 2.9ms）。低频（<150Hz）一个周期就有
    // 7ms 以上，窗口里根本找不到正确的相位 → 相邻帧反相叠加 → 低音发虚、
    // 鼓的底鼓"抽气"。现在按**周期**给范围：±512 样本（≈11.6ms，覆盖到 86Hz），
    // 并且范围随 |ratio-1| 放大（倍率越极端越需要更大的搜索自由度）。
    // ② 判据是"每 4 个样本取 1 个、只比前半个合成跳"的 SAD，噪声大 → 选点抖动，
    // 听感是持续的"沙沙/抖动"。现在改成**归一化误差**（对电平不敏感），
    // 在单声道参考上做**粗搜 + 细搜**两遍，粗搜 step 8、细搜 step 1。
    // ③ 没有偏移惩罚：误差曲面平坦时会在候选之间随机跳。现在给"离自然位置越远
    // 越贵"的惩罚项，倾向于选最接近自然延续的那个 —— 这是 WSOLA 保持
    // 时间轴不漂、听感平顺的关键。
    // 顺带：ratio ≈ 1 直接返回拷贝（旧实现照样跑一遍搜索，纯增益 0、只有副作用）。
    //--------------------------------------------------------------------------
    constexpr int kSearchBase = 512;
    constexpr int kCoarseStep = 8;

    const int n = src.getNumSamples();
    const int nch = src.getNumChannels();
    if (n < kFrame * 2 || nch <= 0)
        return nullptr;

    const double r = juce::jlimit (0.25, 4.0, ratio);

    // ratio = 1：内容一个样本都不用改（交给调用方的判据也拦不到 1.000001 这种）。
    if (std::abs (r - 1.0) < 1.0e-4)
    {
        auto copy = std::make_shared<juce::AudioBuffer<float>> (src);
        return copy;
    }

    const int out_n = juce::jmax (kFrame, (int) std::round ((double) n / r));
    const int analysis_hop = juce::jmax (1, (int) std::round (kSynthHop * r));

    // 搜索范围：倍率离 1 越远，需要补偿的相位漂移越大。
    const double stretch_amount = std::abs (r - 1.0);
    const int search = juce::jlimit (64, 1024,
                                     (int) std::round (kSearchBase * (1.0 + stretch_amount)));

    auto out = std::make_shared<juce::AudioBuffer<float>> (nch, out_n);
    out->clear();

    // 搜索用的单声道参考（左右用同一个对齐点，否则立体声像会左右抖）。
    std::vector<float> mono ((size_t) n, 0.0f);
    for (int ch = 0; ch < nch; ++ch)
        for (int i = 0; i < n; ++i)
            mono[(size_t) i] += src.getSample (ch, i);
    if (nch > 1)
    {
        const float inv = 1.0f / (float) nch;
        for (auto& s : mono)
            s *= inv;
    }

    std::vector<float> window ((size_t) kFrame);
    for (int i = 0; i < kFrame; ++i)
        window[(size_t) i] = 0.5f - 0.5f * (float) std::cos (
            2.0 * 3.14159265358979323846 * (double) i / (double) (kFrame - 1));
    std::vector<float> norm ((size_t) out_n, 0.0f);

    // 归一化误差（0 = 完全一致，2 = 反相）。step 是取样间隔（粗搜省时间）。
    auto matchError = [&mono, n] (int a, int b, int len, int step) -> double
    {
        double diff = 0.0, energy = 1.0e-9;
        for (int i = 0; i < len; i += step)
        {
            const float x = mono[(size_t) juce::jlimit (0, n - 1, a + i)];
            const float y = mono[(size_t) juce::jlimit (0, n - 1, b + i)];
            const double d = (double) x - (double) y;
            diff += d * d;
            energy += (double) x * (double) x + (double) y * (double) y;
        }
        return diff / energy;
    };

    const int max_start = juce::jmax (0, n - kFrame);
    int prev_best = 0;
    for (int out_pos = 0, k = 0; out_pos < out_n; out_pos += kSynthHop, ++k)
    {
        const int natural = juce::jlimit (0, max_start, k * analysis_hop);
        const int lo = juce::jmax (0, natural - search);
        const int hi = juce::jmin (max_start, natural + search);

        // 参考 = 上一帧起点往后一个合成跳（"如果什么都不做，这里本来该接什么"）。
        const int ref = juce::jlimit (0, juce::jmax (0, n - kSynthHop), prev_best + kSynthHop);
        const int match_len = juce::jmin (kSynthHop, n - ref);

        int best = natural;
        if (match_len > 8 && hi > lo)
        {
            double best_err = 1.0e30;

            auto consider = [&] (int cand, int step, double penalty_scale)
            {
                if (cand < lo || cand > hi)
                    return;
                // 惩罚项：离自然位置越远越贵（误差量纲 0..2，惩罚最多 0.06）。
                const double penalty = penalty_scale
                                       * (double) std::abs (cand - natural) / (double) search;
                const double err = matchError (cand, ref, match_len, step) + penalty;
                if (err < best_err)
                {
                    best_err = err;
                    best = cand;
                }
            };

            // 粗搜（step 8 取样，候选位置 step 8 步进）。
            for (int cand = lo; cand <= hi; cand += kCoarseStep)
                consider (cand, 8, 0.06);
            // 细搜（在粗搜结果附近 ±kCoarseStep，逐样本）。
            const int coarse_best = best;
            for (int cand = coarse_best - kCoarseStep; cand <= coarse_best + kCoarseStep; ++cand)
                consider (cand, 2, 0.06);
        }

        for (int ch = 0; ch < nch; ++ch)
            for (int i = 0; i < kFrame && out_pos + i < out_n; ++i)
                out->addSample (ch, out_pos + i,
                                src.getSample (ch, best + i) * window[(size_t) i]);
        for (int i = 0; i < kFrame && out_pos + i < out_n; ++i)
            norm[(size_t) (out_pos + i)] += window[(size_t) i];
        prev_best = best;
    }

    for (int ch = 0; ch < nch; ++ch)
        for (int i = 0; i < out_n; ++i)
            if (norm[(size_t) i] > 1.0e-5f)
                out->setSample (ch, i, out->getSample (ch, i) / norm[(size_t) i]);

    //--------------------------------------------------------------------------
    // 首尾淡入淡出。
    // ★ 必须放在**归一化之后**：缓冲区最开头那几个样本的窗权重趋近 0，
    // 归一化（除以 norm）会把它直接还原成满幅 —— 于是"0 → 满幅"就是一记
    // 低频"嗒"声（探针里 55Hz 素材的最大步进 0.44 就是这么来的）。
    // 淡入淡出各 256 样本（44.1k 下 5.8ms），两端都从 0 平滑起落。
    //--------------------------------------------------------------------------
    const int fade = juce::jmin (256, out_n / 4);
    for (int ch = 0; ch < nch; ++ch)
        for (int i = 0; i < fade; ++i)
        {
            const float w = (float) (i + 1) / (float) fade;
            out->setSample (ch, i, out->getSample (ch, i) * w);
            out->setSample (ch, out_n - 1 - i, out->getSample (ch, out_n - 1 - i) * w);
        }
    return out;
}

// 探针入口（音质回归用）。非成员，不动类布局。
// 默认走新的相位声码器；旧的 WSOLA 保留为 A/B 对照入口 —— 探针必须
// 能证明"旧实现在放慢时会怎样"，否则只是自证清白（纯音探针就是假绿）。
std::shared_ptr<juce::AudioBuffer<float>> AudioDebugStretchForTest (
    const juce::AudioBuffer<float>& src, double ratio)
{
    return MakeVocoderStretched (src, ratio, 44100.0);
}

std::shared_ptr<juce::AudioBuffer<float>> AudioDebugStretchForTestOld (
    const juce::AudioBuffer<float>& src, double ratio)
{
    return MakeTimeStretchedWsola (src, ratio);
}

//==============================================================================
// 音频片段跟随工程 BPM（warp 第一步）—— 有效伸缩率。
// 有效伸缩率 = 手动倍率 × (工程 BPM / 导入时 BPM)
// 工程 BPM 升高 → 片段按同比例变快（WSOLA 变速不变调），鼓组 loop 因此跟拍；
// BPM 相同（或片段不跟随）时退化为纯手动倍率 —— 语义原样保留。
// 读取全部容错：
// · followTempo 缺失 = false（老工程语义："改 BPM 不跟"，升级不改变行为）；
// · sourceBpm 缺失或 <= 0 = 未知源速（老片段没记过）→ 跟随无法计算，
// 退化为手动倍率，不算错误；
// · 超出 WSOLA 量程（0.25x ~ 4x）时夹住 —— 与其它三处夹取一致，
// 并按片段记一次日志（回到量程内清除记录，再出界再提示，拖 BPM 不刷屏）。
//==============================================================================
double AudioEngine::ComputeClipEffectiveStretchRatio (const juce::ValueTree& clip,
                                                       double base_beat)
{
    static constexpr double kMinRatio = 0.25;
    static constexpr double kMaxRatio = 4.0;

    const double manual = juce::jlimit (kMinRatio, kMaxRatio,
        (double) clip.getProperty (kPropClipStretchRatio, 1.0));

    // （用户定稿）：三模式。
    // none  = 不变速：不乘 BPM 比例（手动倍率仍生效 —— 那是用户显式拖的）。
    // wsola = 变速不变调 / tape = 变速变调：有效倍率相同，只是下游处理不同
    // （wsola 预伸缩、tape 交给重采样）。
    const int clip_id = (int) clip.getProperty (kPropClipId);
    const juce::String mode = _model.GetClipAudioMode (clip_id);
    if (mode == "none")
        return manual;

    const double source_bpm = (double) clip.getProperty (kPropClipSourceBpm, 0.0);
    if (source_bpm <= 0.0)
        return manual;   // 导入时没记源速：跟速退化成手动倍率

    //==========================================================================
    // （用户："一个变速自动化和一个音频开头重合会产生基础速度不同问题，
    // 开始重合时基准速度要用 Auto 外的速度"）。
    // 基准速度 = 片段起点处的速度。若某个 BPM 自动化片段**恰好从这一点开始**，
    // 旧实现取到的是自动化第一个点的值 → 基准速度被改掉 → 同一个音频素材在
    // 衔接处按另一比例播放（基础速度不同 / 音高跳一下）。
    // 重合时改用"Auto 之外"的速度（速度标记 > 根值），片段先按原速进入，
    // 自动化从下一段再生效。
    //==========================================================================
    // base_beat 由调用方给（pattern 内嵌套片段必须传**绝对拍**，
    // 否则会拿相对拍去查工程速度曲线 → 同一个素材在不同位置的伸缩率不一样）。
    const double start_beat = base_beat >= 0.0
                                  ? base_beat
                                  : (double) clip.getProperty (kPropClipStartBeat, 0.0);
    bool automation_starts_here = false;
    for (const auto& track : _model.GetTracksTree())
    {
        for (const auto& other : track.getChildWithName ("Clips"))
        {
            if (other.getProperty (juce::Identifier ("target")).toString() != "bpm")
                continue;
            if (std::fabs ((double) other.getProperty (juce::Identifier ("startBeat"), 0.0)
                          - start_beat) > 1.0e-6)
                continue;
            const auto pts = other.getChildWithName (juce::Identifier ("Points"));
            if (pts.getNumChildren() > 0)
            {
                automation_starts_here = true;
                break;
            }
        }
        if (automation_starts_here)
            break;
    }

    // wsola 改为按整条 BPM 曲线一次映射（见 ApplyStretchToClipData），
    // 这里恢复"片段起点有效 BPM / 起始处自动化让位"的静态合成倍率语义；
    // tape 的实际读指针已直接使用源 BPM + 手动倍率 + 当前块 BPM，不依赖此值。
    const double local_bpm = juce::jmax (1.0, automation_starts_here
        ? _model.GetBpmIgnoringAutomationAt (start_beat)
        : _model.GetEffectiveBpmAt (start_beat));
    const double effective = manual * (local_bpm / source_bpm);

    if (effective < kMinRatio || effective > kMaxRatio)
    {
        if (_stretch_clamp_warned.insert (clip_id).second)
            AppLog::Log (juce::String ("tempo follow: clip ") + juce::String (clip_id)
                         + " effective ratio " + juce::String (effective, 2)
                         + "x outside WSOLA range 0.25..4.0, clamped");
    }
    else
    {
        _stretch_clamp_warned.erase (clip_id);
    }

    return juce::jlimit (kMinRatio, kMaxRatio, effective);
}

bool AudioEngine::ApplyStretchToClipData (TrackClipPlaybackData& data)
{
    // tape（变速变调）不预伸缩 —— 倍率留在 stretch_ratio 上，
    // 由读指针重采样（音高跟着变，正是"改 BPM 音频被加速升调"的直觉）。
    if (data.audio_mode == 2)
        return false;

    if (data.buffer == nullptr || data.buffer->getNumSamples() < 2048)
        return false;
    //==========================================================================
    // （用户："有 BPM 变速时，同时有变速不变调音频会导致播放一段一续"）：
    // wsola 不再靠播放中反复重建来追 BPM：按当前速度自动化曲线**一次**把整段素材
    // 映射到项目真实秒轴。播放时读指针 = 速度曲线积分秒，块内恒定 1:1 读取，
    // 既保持音高，又不会每 100ms 抢快照锁做一次相位声码器（那会把音频回调饿成
    // "一段一续"）。曲线/片段编辑触发快照重建时缓存键变化才会重算。
    //==========================================================================
    if (data.audio_mode == 1 && data.source_bpm > 0.0)
    {
        const int n = data.buffer->getNumSamples();
        const double src_rate = data.source_sample_rate > 0.0 ? data.source_sample_rate : 44100.0;
        const double src_bpm = data.source_bpm;
        const double manual = juce::jlimit (0.25, 4.0, data.manual_stretch > 0.0 ? data.manual_stretch : 1.0);
        const double content_beats = (double) n / src_rate * src_bpm / 60.0 / manual;
        const auto& curve = _model.GetTempoCurve();
        const double t0 = curve.SecondsAt (data.start_beat);
        bool tempo_varies = false;
        for (const double f : { 0.13, 0.31, 0.57, 0.83 })
        {
            const double expected = content_beats * f * 60.0 / src_bpm * manual;
            const double actual = curve.SecondsAt (data.start_beat + content_beats * f) - t0;
            if (std::fabs (actual - expected) > juce::jmax (1.0e-4, expected * 1.0e-3))
            {
                tempo_varies = true;
                break;
            }
        }
        // 完全等速且倍率为 1：原缓冲直接 1:1 播放，不跑声码器、不损失任何样本。
        if (! tempo_varies && std::fabs (manual * data.start_bpm / src_bpm - 1.0) < 1.0e-4)
            return false;

        const double end_seconds = curve.SecondsAt (data.start_beat + content_beats);
        const int out_n = juce::jmax (2048, (int) std::llround (juce::jmax (0.0, end_seconds - t0) * src_rate));
        const void* key = (const void*) data.buffer.get();
        auto& cache = _stretched_clips[data.clip_id];
        const bool cache_ok = cache.buffer != nullptr && cache.tempo_mapped
                              && cache.tempo_revision == curve.revision
                              && cache.source_key == key && cache.source_samples == n
                              && std::fabs (cache.tempo_start_beat - data.start_beat) < 1.0e-9
                              && std::fabs (cache.tempo_content_beats - content_beats) < 1.0e-9
                              && std::fabs (cache.tempo_source_bpm - src_bpm) < 1.0e-9
                              && std::fabs (cache.tempo_manual - manual) < 1.0e-9
                              && std::fabs (cache.tempo_offset_beats - data.source_offset_beats) < 1.0e-9;
        if (! cache_ok)
        {
            const auto diag = GetVocoderStretchDiagnostics (1.0, juce::jmax (8000.0, src_rate));
            const int half = diag.fft_size / 2;
            const int hs = juce::jmax (1, diag.synthesis_hop);
            const double offset_sec = data.source_offset_beats * 60.0 / juce::jmax (1.0, data.start_bpm);
            const double start_beat = data.start_beat;
            auto warped = MakeVocoderTempoMapped (
                *data.buffer, juce::jmax (8000.0, src_rate), out_n,
                [&curve, t0, start_beat, src_bpm, manual, offset_sec, src_rate, half, hs] (int k) -> int
                {
                    // 输出帧的中心在 out_pos + N/2 = k*hs（不是帧起点）。
                    const double out_seconds = ((double) k * hs) / src_rate;
                    const double beat = curve.BeatAtSeconds (t0 + out_seconds);
                    const double delta_beats = juce::jmax (0.0, beat - start_beat);
                    const double src_seconds = offset_sec + delta_beats * 60.0 / src_bpm * manual;
                    return (int) std::llround (src_seconds * src_rate);
                });
            if (warped == nullptr)
                return false;
            cache.ratio = manual * data.start_bpm / src_bpm;
            cache.start_bpm = data.start_bpm;
            cache.tempo_mapped = true;
            cache.tempo_revision = curve.revision;
            cache.tempo_start_beat = data.start_beat;
            cache.tempo_content_beats = content_beats;
            cache.tempo_source_bpm = src_bpm;
            cache.tempo_manual = manual;
            cache.tempo_offset_beats = data.source_offset_beats;
            cache.source_key = key;
            cache.source_samples = n;
            cache.buffer = std::move (warped);
        }
        data.buffer = cache.buffer;
        data.buffer_prestretched = true;
        data.tempo_mapped_wsola = true;
        data.stretch_ratio = 1.0;
        data.source_offset_beats = 0.0;   // 偏移已折进映射缓冲
        data.declick_samples = 0;         // 不在播放中重建；无需旧曲线映射的交叉淡化
        data.declick_start_beat = 0.0;
        data.xfade_buffer = nullptr;
        data.xfade_start_bpm = 0.0;
        return true;
    }
    const double ratio = juce::jlimit (0.25, 4.0, data.stretch_ratio);
    if (std::fabs (ratio - 1.0) < 1.0e-6)
        return false;

    const void* key = (const void*) data.buffer.get();
    const int n = data.buffer->getNumSamples();
    auto& cache = _stretched_clips[data.clip_id];
    if (cache.buffer == nullptr || cache.tempo_mapped || std::fabs (cache.ratio - ratio) > 1.0e-9
        || cache.source_key != key || cache.source_samples != n)
    {
        // 先抓住"切换前那份 buffer"（可能是原声，也可能是上一版伸缩
        // 结果）—— 交叉淡化要同时有两份内容才叫真淡化。
        auto previous_buffer = data.buffer;
        const double previous_rate = data.source_sample_rate;
        // 旧 buffer 按它生成时的 BPM 读；第一次从原始素材交叉淡化时，原始素材
        // 等效于按 sourceBpm / manual 生成（没有预伸缩）。
        const double previous_start_bpm = cache.buffer != nullptr && cache.start_bpm > 0.0
                                              ? cache.start_bpm
                                              : (data.source_bpm > 0.0
                                                     ? data.source_bpm / juce::jmax (0.25, data.manual_stretch)
                                                     : data.start_bpm);

        // 换用相位声码器（identity + 谐波锁相）。WSOLA 在
        // ratio>1（放慢）时帧间相位对齐不可靠，听感"抽气/发虚"，纯音探针测不出来。
        auto stretched = MakeVocoderStretched (*data.buffer, ratio, data.source_sample_rate);
        if (stretched == nullptr)
            return false;               // 太短：退回磁带式，绝不静音
        cache.ratio = ratio;
        cache.start_bpm = data.start_bpm;
        cache.tempo_mapped = false;
        cache.source_key = key;
        cache.source_samples = n;
        cache.buffer = std::move (stretched);
        // 窗口从 5ms 放宽到 25ms —— 交叉淡化期间是**两份内容叠加**，
        // 不会掉电平，宽一点能把大跳变（2 倍速）的相位差也糊过去。
        data.declick_samples = juce::jlimit (32, 4096,
            (int) std::lround (0.025 * juce::jmax (8000.0, data.source_sample_rate)));
        // 必须记下"换 buffer 的那一刻"在拍轴上的位置。音频线程每块
        // 重新进入 MixClipIntoBuffer，不能靠局部变量跨块累计；用 tempo_curve
        // 做 拍→秒 的差，BPM 自动化中途变化也不会把淡入长度算错。
        data.declick_start_beat = _playhead_beats.load (std::memory_order_relaxed);

        if (previous_buffer != nullptr && previous_buffer != cache.buffer)
        {
            data.xfade_buffer = std::move (previous_buffer);
            data.xfade_source_sample_rate = previous_rate > 0.0 ? previous_rate
                                                                : data.source_sample_rate;
            data.xfade_start_bpm = previous_start_bpm;
        }
        else
        {
            data.xfade_buffer = nullptr;
            data.xfade_source_sample_rate = 0.0;
            data.xfade_start_bpm = 0.0;
        }
    }

    data.buffer = cache.buffer;
    data.buffer_prestretched = true;
    data.tempo_mapped_wsola = false;
    data.stretch_ratio = 1.0;           // 读指针按原速 -> 音高不变
    // 源内偏移也要按同一比例映射到伸缩后的时间轴（切开的右半段内容位置不变）。
    data.source_offset_beats /= ratio;
    return true;
}

void AudioEngine::ApplyStretchToSnapshots()
{
    for (auto& entry : _source_snapshots)
    {
        if (! entry.second)
            continue;

        // shared_ptr 指向 const 快照：需要改就拷一份新的再整体替换（不可变快照纪律）。
        auto copy = std::make_shared<TrackClipSnapshot> (*entry.second);
        bool changed = false;
        for (auto& clip : *copy)
        {
            if (ApplyStretchToClipData (clip))
                changed = true;
            for (auto& nested : clip.pattern_clips)
                if (ApplyStretchToClipData (nested))
                    changed = true;
        }
        if (changed)
            entry.second = std::move (copy);
    }

    // 片段已删除 / 解码被清掉：顺手清掉死缓存，避免只增不减。
    for (auto it = _stretched_clips.begin(); it != _stretched_clips.end();)
        if (_decoded_clips.find (it->first) == _decoded_clips.end())
            it = _stretched_clips.erase (it);
        else
            ++it;
}

// RebuildPlaybackSnapshot 调用计数（探针用，非成员避免 ABI 变更；
// 定义与声明见 AudioEngine.h 底部）。
static std::atomic<int> g_debug_snapshot_rebuilds { 0 };

int AudioDebugSnapshotRebuildCount() { return g_debug_snapshot_rebuilds.load (std::memory_order_relaxed); }
void AudioDebugSnapshotRebuildReset() { g_debug_snapshot_rebuilds.store (0, std::memory_order_relaxed); }

void AudioEngine::RebuildPlaybackSnapshot()
{
    ++g_debug_snapshot_rebuilds;
    // 本函数是快照的**唯一发布方**（UI 线程）。锁只在写这批
    // map/vector 期间持有，且音频线程只会短锁拷贝 shared_ptr，
    // 不再有"音频线程持锁渲染整块"的情形。
    const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);

    _note_snapshots.clear();
    _mpe_snapshots.clear();
    _cc_curve_snapshots.clear();
    _track_host_cc_snapshot.clear();
    _last_cc_sent.clear();
    _track_expected_sound_snapshot.clear();
    _instrument_track_ids.clear();
    _automation_snapshots.clear();
    _track_out_processors.clear();
    _track_env_triggers.clear();

    //==========================================================================
    // 宏在**快照构建期**编译成扁平求值程序 + 虚拟自动化快照。
    // ★ 音频线程绝不解析字符串 / 不碰模型 / 不分配：每条绑定在这里就
    // ResolveAutomationTargets 成节点 ID，运行时只做数值映射 + 一次原子写。
    //==========================================================================
    _macro_program = _model.GetMacroBank().Compile();
    for (int i = 0; i < _macro_program.count; ++i)
        _macro_values[(size_t) i].store (_macro_program.nodes[(size_t) i].base,
                                          std::memory_order_relaxed);

    const auto tracks = _model.GetTracksTree();
    if (! tracks.isValid())
        return;

    //==========================================================================
    // 定稿：BPM 的唯一权威 = GetEffectiveBpmAt（bpm 自动化片段内覆盖根值）。
    // 速度标记不再控制 BPM，所以引擎里任何"某个拍上的速度"都必须走这里，
    // 不能再读标记的 BPM（那条路径在定稿作废后只剩"根值"一个答案，读它就是错口径）。
    // ★ 开销：GetEffectiveBpmAt 每次要扫一遍 tracks/clips，鼓机的逐音符展开会把它
    // 放大成 O(音符 × 片段)。这里用"同拍缓存"把连读同拍折成一次 —— 缓存命中时
    // 连比较都省掉，音频事件顺序下命中率极高。
    double cached_bpm_beat = -1.0e18;
    double cached_bpm_value = 0.0;
    auto eff_bpm_at = [this, &cached_bpm_beat, &cached_bpm_value] (double beat) -> double
    {
        if (std::abs (beat - cached_bpm_beat) > 1.0e-9)
        {
            cached_bpm_beat = beat;
            cached_bpm_value = _model.GetEffectiveBpmAt (beat);
        }
        return cached_bpm_value;
    };

    // 轨道输出处理器解析（音频线程读缓存而不是图）：所有轨道图都建好后才准确。
    // 解析成**处理器指针**（见 AudioEngine.h 的成员注释——缓存节点 ID 会让
    // 音频线程每块去图里查，与 UI 线程的增删轨道并发 = 悬垂指针随机崩溃）。
    const auto resolve_out_processor = [this] (int track_id) -> TrackOutProcessor*
    {
        const auto* graph = _model.GetTrackGraph (track_id);
        if (graph == nullptr)
            return nullptr;
        return dynamic_cast<TrackOutProcessor*> (
            _mix_engine.GetTrackOutProcessor (graph->GetOutputNode()));
    };
    const auto resolve_env_trigger = [this] (int track_id) -> std::shared_ptr<EnvTriggerState>
    {
        auto trigger = _mix_engine.GetEnvTriggerState (track_id);
        if (trigger != nullptr)
        {
            // 播放头/播放状态指针：TrackSourceProcessor 与 env 处理器都要读。
            trigger->playhead_beats = &_playhead_beats;
            trigger->playing = &_render_playing;
        }
        return trigger;
    };

    double max_end_beat = 16.0;

    // 独奏规则：只要存在任一独奏轨道，则只播放独奏轨道。
    bool any_solo = false;
    for (const auto& track : tracks)
    {
        const bool muted = (bool) track.getProperty (kPropTrackMuted);
        const bool soloed = (bool) track.getProperty (kPropTrackSoloed);
        if (soloed && ! muted)
            any_solo = true;
    }

    // 当前轨道集合：主树 + pattern 内嵌套轨道（删除后源快照清理）。
    std::set<int> current_track_ids;
    for (const auto& track : tracks)
        current_track_ids.insert ((int) track.getProperty (kPropTrackId));

    for (const auto& track : tracks)
    {
        const int track_id = (int) track.getProperty (kPropTrackId);
        const TrackType track_type = (TrackType) (int) track.getProperty (kPropTrackType);

        const bool muted = (bool) track.getProperty (kPropTrackMuted);
        const bool soloed = (bool) track.getProperty (kPropTrackSoloed);
        const bool audible = ! muted && (! any_solo || soloed);
        // （看门狗误伤修复）：快照语义从"可听"升级为"**预期出声**"——
        // 音量推到 0 的轨同样不会出声。看门狗据此区分"该响却没响"（真故障）
        // 与"本来就不会响"（静音轨/零音量轨在放音符；此前这类轨会让
        // `silent output for 96~152 blocks` 反复触发自愈，重建整图 + 重开设备）。
        const double volume = (double) track.getProperty (kPropTrackVolume, 1.0);
        _track_expected_sound_snapshot[track_id] = audible && volume > 0.0;

        if (track_type == TrackType::kInstrument)
            _instrument_track_ids.push_back (track_id);

        _track_out_processors[track_id] = resolve_out_processor (track_id);
        _track_env_triggers[track_id] = resolve_env_trigger (track_id);

        //======================================================================
        // 把"本轨是否需要宿主折算 CC 曲线"真正算出来。
        // 只在 RebuildPlaybackSnapshot 开头 clear 了这张表，却从没写入，
        // 于是 UpdateTrackBlockContext 里 `host_it != end()` 永远为假 —— 声称的
        // "第三方插件轨宿主不折算"是死代码，宿主对所有轨都折算（会双重作用）。
        // 判据不是"插件支不支持 CC"（VST3 没有这种查询接口，宿主查不到），
        // 而是"这轨有没有挂有效的第三方插件乐器"：有 -> CC 全交给插件；
        // 没有（内置乐器 / 空轨）-> 宿主兜底折算，保证曲线听得到、旋钮看得见。
        //======================================================================
        bool host_apply_cc = true;
        if (const auto* cc_graph = _model.GetTrackGraph (track_id))
        {
            for (const auto& node_entry : cc_graph->GetNodes())
            {
                const auto& cc_node = node_entry.second;
                if (cc_node.type == MixNodeType::kPluginInstrument
                    && cc_node.plugin.IsSet() && ! cc_node.plugin.IsBuiltin()
                    && cc_node.plugin.valid)
                {
                    host_apply_cc = false;
                    break;
                }
            }
        }
        _track_host_cc_snapshot[track_id] = host_apply_cc;

        // 源快照：本轨片段先收集到**新**的 vector，最后整体发布（见函数末尾）。
        std::vector<TrackClipPlaybackData> new_clips;

        const auto clips = track.getChildWithName (kNodeClips);
        if (! clips.isValid())
        {
            _source_snapshots[track_id] =
                std::make_shared<const TrackClipSnapshot> (std::move (new_clips));
            continue;
        }

        for (const auto& clip : clips)
        {
            const int clip_id = (int) clip.getProperty (kPropClipId);
            TrackClipPlaybackData clip_data;
            clip_data.clip_id = clip_id;
            clip_data.start_beat = (double) clip.getProperty (kPropClipStartBeat);
            clip_data.length_beats = (double) clip.getProperty (kPropClipLengthBeats);
            // 锁住片段起点处的 BPM（读指针换算用；见 MixEngine.h 注释）。
            clip_data.start_bpm = eff_bpm_at (clip_data.start_beat);
            clip_data.source_bpm = juce::jmax (0.0, (double) clip.getProperty ("sourceBpm", 0.0));
            clip_data.manual_stretch = juce::jlimit (
                0.25, 4.0, (double) clip.getProperty (kPropClipStretchRatio, 1.0));
            // （用户问题 2）：片段音量（线性，缺省 1 = 原始音量）。
            // 修复：上限原来写死 1.0 —— 而 `ProjectModel::kMaxClipGain` 是 2.0
            //（+6 dB），时间线滚轮/右键输入 dB 都能写到 2.0。夹在 1.0 的结果是
            // **"把片段增益推上去却没变响"**（用户录音只有 -25 dBFS，正需要这点提升）。
            clip_data.gain = (float) juce::jlimit (0.0, ProjectModel::kMaxClipGain,
                                                   (double) clip.getProperty (kPropClipGain, 1.0));
            // 【】音频片段编辑属性（仅音频片段会设置，MIDI 片段读默认值）。
            clip_data.source_offset_beats =
                juce::jmax (0.0, (double) clip.getProperty (kPropClipSourceOffsetBeats, 0.0));
            clip_data.polarity_invert =
                (int) clip.getProperty (kPropClipPolarityInvert, 0) != 0;
            clip_data.fade_in_beats =
                juce::jmax (0.0, (double) clip.getProperty (kPropClipFadeInBeats, 0.0));
            clip_data.fade_out_beats =
                juce::jmax (0.0, (double) clip.getProperty (kPropClipFadeOutBeats, 0.0));
            // 音频模式（0=none / 1=wsola / 2=tape），决定下游是
            // 预伸缩、重采样还是不动。老工程按 followTempo 迁移（见模型层）。
            {
                const juce::String am = _model.GetClipAudioMode (clip_id);
                clip_data.audio_mode = am == "none" ? 0 : (am == "tape" ? 2 : 1);
            }
            // （用户 4）：变速倍率（0.25x ~ 4x，缺失 = 1）。
            // 跟速片段的有效伸缩率 = 手动倍率 × (片段起点处有效 BPM /
            // 导入时 BPM)；计算、容错与出界提示见 ComputeClipEffectiveStretchRatio。
            clip_data.stretch_ratio = ComputeClipEffectiveStretchRatio (clip);

            max_end_beat = juce::jmax (max_end_beat, clip_data.start_beat + clip_data.length_beats);

            //==========================================================================
            // 片段级 CC 曲线（pan / expression / 自定义 CC）。
            // 拍位换算成绝对拍，播放侧每块起点求值 —— 一条 CC 一条曲线，互不覆盖。
            //==========================================================================
            {
                const auto lane_text = clip.getProperty (kPropClipCcLanes, juce::String()).toString();
                if (lane_text.isNotEmpty())
                {
                    auto lanes = ParseCcLanes (lane_text);
                    for (auto& lane : lanes)
                    {
                        CcCurveSnapshot curve;
                        curve.cc = juce::jlimit (0, 127, lane.first);
                        curve.points = lane.second;
                        for (auto& point : curve.points)
                            point.beat += clip_data.start_beat;
                        if (! curve.points.empty())
                            _cc_curve_snapshots[track_id].push_back (std::move (curve));
                    }
                }
            }

            // MIDI 片段音符（绝对拍）
            const auto notes = clip.getChildWithName (kNodeNotes);
            if (notes.isValid())
            {
                auto& note_list = _note_snapshots[track_id];
                // （用户："pan/express 等 CC 参数的改变变成唯一的曲线"）：
                // 逐音符 pan/expression 不再各自发 CC，也**不再分通道** ——
                // 所有音符回到通道 1，声像/表情由片段级 CC 曲线驱动。
                for (const auto& note : notes)
                {
                    NoteSnapshot note_snapshot;
                    note_snapshot.clip_id = clip_id;
                    note_snapshot.note_id = (int) note.getProperty (kPropNoteId);
                    note_snapshot.pitch = (int) note.getProperty (kPropNotePitch);
                    note_snapshot.start_beat = clip_data.start_beat
                                               + (double) note.getProperty (kPropNoteStartBeat);
                    note_snapshot.length_beats = (double) note.getProperty (kPropNoteLengthBeats);
                    // （用户："同一位置有多个音符…每个音符音量都是独立的，
                    // 按照音符记而不是位置"）：**逐音符**读力度，缺属性时给 0.8（旧工程/
                    // 录制残留的 Note 可能没有 velocity 属性，无默认读回 0 = 静音）。
                    // 播放侧再兜一个可听下限 1/127 —— MIDI 力度 0 等于 NoteOff，
                    // 0~0.007 会被量化成 0，听上去就是"这个音符不发声"。
                    note_snapshot.velocity = juce::jlimit (
                        1.0f / 127.0f, 1.0f,
                        (float) (double) note.getProperty (kPropNoteVelocity, 0.8));
                    note_snapshot.pan = (float) (double) note.getProperty (kPropNotePan, 0.0);
                    // （表现力层）：表情值 + 本片段的表情 CC 号。
                    note_snapshot.expression = (float) juce::jlimit (
                        0.0, 1.0, (double) note.getProperty (kPropNoteExpression, 1.0));
                    note_snapshot.expression_cc =
                        juce::jlimit (0, 127, (int) clip.getProperty (kPropClipExpressionCc, 11));
                    note_snapshot.track_id = track_id;
                    note_snapshot.one_shot = (bool) note.getProperty (kPropNoteOneShot, false);
                    note_snapshot.channel = juce::jlimit (
                        1, 16, (int) note.getProperty (kPropNoteChannel, 1));

                    note_list.push_back (note_snapshot);
                }
            }
            // （MPE 数据）：片段里的弯音 / 通道压力 / CC / 复音触后事件
            // 转成绝对拍进快照；播放时按通道原样发给插件。空属性 = 普通片段。
            {
                const auto mpe_text = clip.getProperty (kPropClipMpeEvents, juce::String()).toString();
                for (auto ev : august::ParseMpeEvents (mpe_text))
                {
                    if (ev.beat < -1.0e-6 || ev.beat > clip_data.length_beats + 1.0e-6)
                        continue;
                    ev.beat += clip_data.start_beat;
                    _mpe_snapshots[track_id].push_back (ev);
                }
            }

            //==========================================================================
            // 音频鼓机 —— 把每个格子展开成一个"采样触发声部"。
            // 展开逻辑搬到 AudioEngine::BuildDrumVoicesForClip，
            // 与 pattern 内嵌片段共用同一份实现（用户："pattern 内的鼓机只有
            // 第一个格子有声音" —— 根因就是 pattern 路径另有一套、且不知道鼓机）。
            //==========================================================================
            if ((bool) clip.getProperty (kPropClipDrum, false)
                && clip.getProperty (kPropClipFilePath, juce::String()).toString().isNotEmpty())
            {
                BuildDrumVoicesForClip (clip_id, clip_data, clip_data.start_beat,
                                        eff_bpm_at (clip_data.start_beat),
                                        clip_data.drum_voices);
                // 只有真的展开出声部才走鼓机渲染；否则回落到普通播放（不再静音）。
                clip_data.is_drum_clip = ! clip_data.drum_voices.empty();
            }

            // 查找已解码数据
            const auto decoded_it = _decoded_clips.find (clip_id);
            if (decoded_it != _decoded_clips.end())
            {
                clip_data.buffer = decoded_it->second;
                const auto rate_it = _clip_sample_rates.find (clip_id);
                clip_data.source_sample_rate = rate_it != _clip_sample_rates.end()
                                                   ? rate_it->second : 44100.0;
            }

            // Pattern 片段：pattern 轨道是纯循环容器，不参与混音图——
            // 内容由嵌套轨道各自独立混音（见下方嵌套轨道收集）。
            if (! _model.IsPatternClip (clip_id))
                new_clips.push_back (clip_data);
        }

        _source_snapshots[track_id] =
            std::make_shared<const TrackClipSnapshot> (std::move (new_clips));

        // 自动化曲线（ P2-6）：自动化轨道的片段收集进快照，每块求值应用。
        // 片段长度 = 有效时间——超出片段长度的关键点不生效
        // （与外界关键点的插值也不跨出片段范围）。
        // （用户问题 14）：**不再要求 audible**。
        // 旧实现的 `&& audible` 把"静音/被独奏抑制"的轨道排除在自动化之外——
        // 但"被折叠"的轨道在旧代码里同样被判成不可听，于是"折叠起来的轨道
        // 自动化也不生效"。折叠只是**显示**状态（LaneLayout 隐藏行），
        // 与声音无关；真正的可听性由 TrackAudioOut 的推子处理
        // （UpdateTrackOutParams 已经把 mute/solo 折成 gain=0）。
        // 保留自动化快照可以让"折叠轨道的曲线照常驱动参数"，
        // 展开时立刻就是正确值，不会出现"展开后参数停在旧值"。
        if (track_type == TrackType::kAutomation)
        {
            // g（用户："给 Auto 轨道加一个开关，关闭时不再影响参数"）：
            // 关闭的自动化轨，曲线根本不进快照 —— 播放头走过去也不驱动参数；
            // 重新打开（属性变化 -> valueTreePropertyChanged 触发重建）立刻恢复。
            if (! (bool) track.getProperty (kPropAutoEnabled, true))
            {
                _source_snapshots[track_id] =
                    std::make_shared<const TrackClipSnapshot> (std::move (new_clips));
                continue;
            }
            for (const auto& clip : clips)
            {
                const int clip_id = (int) clip.getProperty (kPropClipId);
                double length_beats = juce::jmax (0.25,
                    (double) clip.getProperty (kPropClipLengthBeats));
                const auto all_keys = _model.GetAutomationKeys (clip_id);
                // 自动化片段有效长度至少到最后一个关键点。
                for (const auto& key : all_keys)
                    length_beats = juce::jmax (length_beats, key.beat);
                std::vector<august::AutomationKey> in_range_keys;
                for (const auto& key : all_keys)
                {
                    if (key.beat <= length_beats)
                        in_range_keys.push_back (key);
                }
                if (in_range_keys.empty())
                    continue;
                const juce::String target = _model.GetAutomationTarget (clip_id);
                if (target.isEmpty())
                    continue;

                AutomationSnapshot snap;
                snap.clip_id = clip_id;
                snap.start_beat = (double) clip.getProperty (kPropClipStartBeat);
                snap.length_beats = length_beats;
                snap.target = target;
                snap.curve_mode = _model.GetAutomationCurveMode (clip_id);
                snap.keys = std::move (in_range_keys);
                ResolveAutomationTargets (snap);
                _automation_snapshots.push_back (std::move (snap));
            }
        }
    }

    // ---- pattern 内嵌套轨道（与外部轨道规格一致，各自独立混音）----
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
            const double clip_start = (double) clip.getProperty (kPropClipStartBeat);
            const double clip_length = (double) clip.getProperty (kPropClipLengthBeats);
            const double pattern_length = _model.GetPatternLoopLength (clip_id);
            const auto p_tracks = _model.GetPatternTracks (clip_id);
            if (! p_tracks.isValid())
                continue;

            for (const auto& p_track : p_tracks)
            {
                const int p_track_id = (int) p_track.getProperty (kPropTrackId);
                current_track_ids.insert (p_track_id);
                const TrackType p_type = (TrackType) (int) p_track.getProperty (kPropTrackType);

                //==========================================================================
                // （用户 3：pattern 里的音频要能编辑/播放）：
                // pattern 内轨道也要登记 out 处理器与 env 触发状态。
                // 旧实现只在主树循环里做这件事，pattern 内轨道虽然拿到了
                // `_source_snapshots`，但 SyncAllClipStates 是**按 _track_out_processors
                // 遍历**的 —— 没登记就永远不会把片段快照推给它的 AudioIn 处理器，
                // 结果是"模型里有片段、图也连好了，但播放时一片静音"。
                //==========================================================================
                _track_out_processors[p_track_id] = resolve_out_processor (p_track_id);
                _track_env_triggers[p_track_id] = resolve_env_trigger (p_track_id);
                _track_expected_sound_snapshot[p_track_id] =
                    ! (bool) p_track.getProperty (kPropTrackMuted)
                    && (double) p_track.getProperty (kPropTrackVolume, 1.0) > 0.0;
                const auto p_clips = p_track.getChildWithName (kNodeClips);

                if (p_type == TrackType::kAudio)
                {
                    // 嵌套音频轨：源 = 合成父级片段（绝对起点/覆盖长度/循环语义）。
                    std::vector<TrackClipPlaybackData> nested_clips;
                    if (p_clips.isValid())
                    {
                        TrackClipPlaybackData parent;
                        parent.clip_id = clip_id;   // 焦点模式（Pattern/Segment）过滤用
                        parent.start_beat = clip_start;
                        parent.length_beats = clip_length;
                        parent.start_bpm = eff_bpm_at (clip_start);
                        parent.pattern_length = pattern_length;
                        // offset 用**父片段的绝对起点** —— 展平出来的
                        // 嵌套片段挂在绝对拍上，读指针才能用工程速度曲线积分，
                        // 也才能和"片段被挪到别的拍位"对得上。
                        FlattenPatternTrackClips (clip_id, p_track_id, clip_start,
                                                  parent.pattern_clips, 0,
                                                  eff_bpm_at (clip_start));
                        nested_clips.push_back (std::move (parent));
                    }
                    _source_snapshots[p_track_id] =
                        std::make_shared<const TrackClipSnapshot> (std::move (nested_clips));
                }
                else if (p_type == TrackType::kInstrument)
                {
                    // 嵌套乐器轨：音符按嵌套轨道 id 收集（含 pattern 循环重复），
                    // 经该轨自己的 MidiIn -> 乐器 -> TrackAudioOut 链播放。
                    auto& note_list = _note_snapshots[p_track_id];
                    FlattenPatternTrackNotes (clip_id, p_track_id, clip_start, clip_length,
                                              pattern_length, note_list, 0);
                    // pattern 的 MPE 表情事件也按同样循环语义展开。
                    if (p_clips.isValid())
                    {
                        const int repeats = juce::jmax (1, (int) std::ceil (clip_length / pattern_length));
                        const double clip_end_abs = clip_start + clip_length;
                        for (const auto& p_clip : p_clips)
                        {
                            const double pc_start = (double) p_clip.getProperty (kPropClipStartBeat, 0.0);
                            const auto events = august::ParseMpeEvents (
                                p_clip.getProperty (kPropClipMpeEvents, juce::String()).toString());
                            if (events.empty())
                                continue;
                            for (int k = 0; k < repeats; ++k)
                            {
                                const double base = clip_start + k * pattern_length + pc_start;
                                if (base >= clip_end_abs)
                                    break;
                                for (auto ev : events)
                                {
                                    const double abs_beat = base + ev.beat;
                                    if (abs_beat < clip_end_abs)
                                    {
                                        ev.beat = abs_beat;
                                        _mpe_snapshots[p_track_id].push_back (ev);
                                    }
                                }
                            }
                        }
                    }
                    if (! note_list.empty()
                        && std::find (_instrument_track_ids.begin(), _instrument_track_ids.end(),
                                      p_track_id) == _instrument_track_ids.end())
                    {
                        _instrument_track_ids.push_back (p_track_id);
                    }
                }
                else if (p_type == TrackType::kAutomation && p_clips.isValid())
                {
                    // 嵌套自动化片段：绝对起点 = pattern 起点 + 片段起点，
                    // 按 pattern 循环重复（与音符循环语义一致）。
                    // 与主树自动化轨道一致：自动化轨不可听时其片段不生效。
                    // g：开关关闭的嵌套自动化轨同样不生效。
                    if (! (bool) p_track.getProperty (kPropAutoEnabled, true))
                        continue;
                    if (! IsNestedTrackAudible (p_track, clip_id))
                        continue;
                    const int repeats = juce::jmax (1, (int) std::ceil (clip_length / pattern_length));
                    const double clip_end = clip_start + clip_length;
                    for (const auto& a_clip : p_clips)
                    {
                        const int a_clip_id = (int) a_clip.getProperty (kPropClipId);
                        const auto all_keys = _model.GetAutomationKeys (a_clip_id);
                        double a_len = juce::jmax (0.25,
                                                   (double) a_clip.getProperty (kPropClipLengthBeats));
                        // 有效长度至少到最后一个关键点。
                        for (const auto& key : all_keys)
                            a_len = juce::jmax (a_len, key.beat);
                        std::vector<august::AutomationKey> keys;
                        for (const auto& key : all_keys)
                        {
                            if (key.beat <= a_len)
                                keys.push_back (key);
                        }
                        if (keys.empty())
                            continue;
                        const juce::String target = _model.GetAutomationTarget (a_clip_id);
                        if (target.isEmpty())
                            continue;
                        const double a_start_rel = (double) a_clip.getProperty (kPropClipStartBeat);
                        for (int k = 0; k < repeats; ++k)
                        {
                            const double abs_start = clip_start + k * pattern_length + a_start_rel;
                            if (abs_start >= clip_end)
                                break;
                            AutomationSnapshot snap;
                            snap.clip_id = clip_id;
                            snap.start_beat = abs_start;
                            snap.length_beats = juce::jmin (a_len,
                                                            juce::jmax (0.25, clip_end - abs_start));
                            snap.target = target;
                            snap.curve_mode = _model.GetAutomationCurveMode (a_clip_id);
                            snap.keys = keys;
                            ResolveAutomationTargets (snap);
                            _automation_snapshots.push_back (std::move (snap));
                        }
                    }
                }
            }
        }
    }

    // 清理已消失轨道（主树或嵌套）的源快照（其处理器已由调用方先行移除）。
    // 现在 erase 是**安全**的 —— 音频线程不再持有指向 map 节点的指针
    // （快照槽已改为 TrackSourceState 自己持有，见 InjectSourceState 与本函数末尾的
    // 发布步骤）。之前留在这里的 "TEMP snapshot erase" 诊断日志随之移除。
    for (auto it = _source_snapshots.begin(); it != _source_snapshots.end();)
    {
        if (current_track_ids.find (it->first) == current_track_ids.end())
            it = _source_snapshots.erase (it);
        else
            ++it;
    }

    // 嵌套轨道（pattern 内）的音频线程缓存也要补齐——它们的输出处理器
    // 与 env 触发状态同样在同步后才有；音频线程只读这批缓存，不读模型。
    for (const int track_id : current_track_ids)
    {
        if (_track_out_processors.find (track_id) == _track_out_processors.end())
            _track_out_processors[track_id] = resolve_out_processor (track_id);
        if (_track_env_triggers.find (track_id) == _track_env_triggers.end())
            _track_env_triggers[track_id] = resolve_env_trigger (track_id);
    }

    // 发布之前把变速片段换成 WSOLA 伸缩 buffer（消息线程生成 + 缓存）。
    ApplyStretchToSnapshots();

    // （冻结轨）：冻结 WAV 已经包含该轨的全部声音，图内片段源必须置空，
    // 否则原音频片段会和冻结音频叠在一起（听感是双份）。乐器轨的 MIDI 调度
    // 另由 _frozen_track_set 拦住（见 ScheduleMidiForBlock）。
    for (auto& entry : _source_snapshots)
        if (IsTrackFrozenModel (entry.first))
            entry.second = std::make_shared<const TrackClipSnapshot>();

    // （"刺耳噪声/随机崩溃"根因修复）：**把快照发布进各轨的源状态对象**。
    // 音频线程读的是 TrackSourceState 自己持有的 shared_ptr（地址稳定）。
    // 补充：发布时持的是**状态自带的那把锁**（clips_lock），而不是
    // AudioEngine::_snapshot_lock —— 因为读侧（音频回调）只认 clips_lock。
    // 两者不一致时，读侧会在"处理器已建好、锁还没注入"的启动窗口里无锁读，
    // 与这里的写并发 = 撕裂 shared_ptr = 堆损坏（见 MixEngine.h 里
    // TrackSourceState 的注释）。锁序固定为 _snapshot_lock -> clips_lock
    // （读侧只拿 clips_lock），不会死锁。
    //==========================================================================
    // （pattern 内音频静音）：entry.first 是 **track_id**，
    // 而 GetSourceState 要的是**模型节点 id**。旧代码直接传 track_id，
    // 主树轨道偶尔靠 InjectSourceState 兜住，pattern 内轨道的 node id 不在
    // 同一段编号里 → 发布永远落空，音频线程一直读旧/空快照 = 全程静音。
    //==========================================================================
    // BPM 自动化积分曲线随片段快照一起发布（同一把 clips_lock）。
    // none（不变速）片段在音频线程按"真实秒 = ∫60/BPM dbeat"推进读指针，
    // 否则 Auto 变速会把它变成磁带式变速变调。
    auto tempo_curve_snapshot = std::make_shared<TempoCurve> (_model.GetTempoCurve());
    for (const auto& entry : _source_snapshots)
        if (auto* state = _mix_engine.GetSourceStateForTrack (entry.first))
        {
            const juce::CriticalSection::ScopedLockType clips_lock (state->clips_lock);
            state->clips = entry.second;
            state->tempo_curve = tempo_curve_snapshot;
        }
    for (const auto& entry : _track_env_triggers)
        if (auto* state = _mix_engine.GetSourceStateForTrack (entry.first))
        {
            const juce::CriticalSection::ScopedLockType clips_lock (state->clips_lock);
            state->env_trigger = entry.second;
        }

    _loop_length_beats.store (max_end_beat);
    // 节拍器的重音周期跟随工程拍号（音频线程只读原子量）。
    _metronome_beats_per_bar.store (juce::jmax (1, _model.GetTimeSigNum()),
                                    std::memory_order_relaxed);
    // 速度/拍号地图随快照一起发布（打开工程、撤销、改标记都会走到这里）。
    PublishTempoMap();

    PushNoteExpressionToGraph();
    // 宏绑定 -> 虚拟自动化快照（必须在快照发布的最后一步，
    // 此时图/插件缓存都已就绪，ResolveAutomationTargets 才能解析到节点）。
    BuildMacroSnapshots();

    // （性能）：音符快照已定型，顺手把"音高 -> 音符"索引建出来，
    // 音频线程就不用每块重建了（见 _note_pitch_index 的说明）。
    BuildNotePitchIndex();

    // 冻结轨的播放快照（音频线程叠加到主输出用）。
    PublishFrozenSnapshotLocked();
}

//==============================================================================
// 把 _note_snapshots 整理成"音高 -> 音符指针（按开始拍升序）"。
// 只在快照重建末尾、持有 _snapshot_lock 的消息线程上调用一次。
//==============================================================================
void AudioEngine::BuildNotePitchIndex()
{
    _note_pitch_index.clear();
    for (const auto& entry : _note_snapshots)
    {
        auto& pitch_map = _note_pitch_index[entry.first];
        pitch_map.clear();
        for (const auto& note : entry.second)
            pitch_map[note.pitch].push_back (&note);
        for (auto& pitch_entry : pitch_map)
            std::stable_sort (pitch_entry.second.begin(), pitch_entry.second.end(),
                              [] (const NoteSnapshot* a, const NoteSnapshot* b)
                              {
                                  return a->start_beat < b->start_beat;
                              });
    }
}

// 把音符快照里的力度/声像转成各轨 TrackAudioOut 的表情区间表。
// 这是"力度/声像必须真的改变声音"的宿主侧兜底实现——见 TrackOutProcessor 注释。
// 在 _snapshot_lock 内、快照刚重建完时调用（只读本函数刚写好的 _track_out_processors）。
void AudioEngine::PushNoteExpressionToGraph()
{
    // 逐音符"宿主侧增益"整条停用（见 AudioEngineTrackParams.cpp 的说明）。
    // 保留函数与数据结构只为不破坏调用顺序；处理器侧已 SetExpressionEnabled(false)，
    // 即使这里填了表也不会被使用，索性直接返回，省掉每轨一次排序。
    return;

    for (const auto& entry : _note_snapshots)
    {
        const int track_id = entry.first;
        const auto out_it = _track_out_processors.find (track_id);
        if (out_it == _track_out_processors.end() || out_it->second == nullptr)
            continue;

        auto* processor = out_it->second;
        if (processor == nullptr)
            continue;

        std::vector<TrackOutProcessor::ExpressionNote> notes;
        notes.reserve (entry.second.size());
        for (const auto& note : entry.second)
        {
            // 声像阈值：只有明显偏离居中时才让表情声像接管，居中时完全不动信号。
            TrackOutProcessor::ExpressionNote expr;
            expr.start_beat = note.start_beat;
            expr.end_beat = note.start_beat + juce::jmax (0.0, note.length_beats);
            expr.velocity = note.velocity;
            expr.pan = note.pan;
            notes.push_back (expr);
        }

        // 引擎快照里的音符顺序不保证（主树按片段、pattern 按重复展开），
        // 而处理器按 start_beat 升序做提前退出扫描，所以这里显式排序。
        std::sort (notes.begin(), notes.end(),
                   [] (const TrackOutProcessor::ExpressionNote& a,
                       const TrackOutProcessor::ExpressionNote& b)
                   { return a.start_beat < b.start_beat; });

        processor->SetExpressionNotes (std::move (notes));
    }
}

// 身份键打包挪到 AudioEngine.h 的 `PackNodeParamKey()` ——
// 现在节点图旋钮 / 插件手势 / 自动化快照三处都要用同一套，不能再各写一份。

// 自动化快照目标解析（UI 线程，快照构建期调用）：仅缓存节点 ID——
// 音频线程不得读模型拓扑表（track 增删导致 _track_graphs map 重排 = 悬垂崩溃）。
//==============================================================================
// 把宏 -> 参数的绑定编译成虚拟自动化快照。
// 复用 ResolveAutomationTargets（消息线程解析目标串），所以宏值与普通自动化
// 走**完全相同**的写参数路径：内置节点 lo+(hi-lo)*v + 步进吸附、
// 第三方插件 setValueNotifyingHost、推子音量 dB / 声像映射、手动遮挡键。
// 例：pitch 节点参数 -2400..+2400，宏 0% -> -2400、50% -> 0、100% -> +2400。
//==============================================================================
void AudioEngine::BuildMacroSnapshots()
{
    const auto& bank = _model.GetMacroBank();
    for (int i = 0; i < _macro_program.count; ++i)
    {
        const int macro_id = _macro_program.nodes[(size_t) i].macro_id;
        const Macro* macro = bank.Find (macro_id);
        if (macro == nullptr)
            continue;

        for (const auto& binding : macro->bindings)
        {
            // 宏控制宏走"调制项"（mods），不是绑定；这里只接受参数目标。
            if (binding.target.startsWith ("macro:"))
                continue;
            AutomationSnapshot snap;
            snap.target = binding.target;
            snap.macro_index = i;
            snap.start_beat = -1.0e9;      // 全时段生效（宏没有片段范围）
            snap.length_beats = 2.0e9;
            snap.curve_mode = 1;
            ResolveAutomationTargets (snap);
            _automation_snapshots.push_back (std::move (snap));
        }
    }
}

//==============================================================================
// 宏当前值（UI 线程读）。
//==============================================================================
double AudioEngine::GetMacroValue (int macro_id) const noexcept
{
    const int idx = _macro_program.IndexOf (macro_id);
    if (idx < 0 || idx >= _macro_program.count)
        return -1.0;
    return (double) _macro_values[(size_t) idx].load (std::memory_order_relaxed);
}

void AudioEngine::ResolveAutomationTargets (AutomationSnapshot& snap) const
{
    juce::StringArray tokens;
    tokens.addTokens (snap.target, ":", "");
    snap.key = 0;

    // 自动化 -> 宏。目标串 "macro:<id>"，曲线值覆盖该宏的设定值。
    // 标记 -2 让 ApplyAutomationForBlock 在宏求值阶段消费它、不写任何参数。
    if (tokens.size() >= 2 && tokens[0] == "macro")
    {
        snap.macro_index = -2;
        snap.macro_control_id = tokens[1].getIntValue();
        return;
    }

    if (tokens.size() >= 2 && tokens[0] == "track")
    {
        const int target_track_id = tokens[1].getIntValue();
        const auto* target_graph = _model.GetTrackGraph (target_track_id);
        if (target_graph != nullptr)
        {
            snap.target_out_node = target_graph->GetOutputNode();
            // 推子是普通节点（kFader）→ 音量/声像自动化优先写**它**。
            // 图里没有推子（用户删了 / 工程来自旧版本）时保持 target_fader_node 无效，
            // 应用阶段自然回退到"推子在输出节点内部"的老路径。
            const MixNodeID fader = target_graph->FindFaderNode();
            if (fader != kInvalidNodeID && tokens.size() >= 3)
            {
                const juce::String param = tokens[2];
                if (param == "volume" || param == "pan" || param == "pitch")
                {
                    snap.target_fader_node = fader;
                    snap.target_fader_param = (param == "volume") ? 0
                                              : (param == "pan" ? 1 : 2);
                    // 键取**实际被写的那个节点**（推子优先，与 Apply 的顺序一致）。
                    snap.key = PackNodeParamKey (fader, snap.target_fader_param);
                }
            }
            // 回退路径（图里没有推子）：写的是输出节点内部的 gain/pan。
            if (snap.key == 0 && snap.target_out_node != kInvalidNodeID && tokens.size() >= 3)
            {
                const juce::String param = tokens[2];
                if (param == "volume" || param == "pan")
                    snap.key = PackNodeParamKey (snap.target_out_node,
                                                  (param == "volume") ? 0 : 1);
            }
        }
    }
    else if (tokens.size() >= 4 && tokens[0] == "plugin")
    {
        const MixNodeID node_id = (MixNodeID) tokens[2].getLargeIntValue();
        if (node_id != kInvalidNodeID)
        {
            snap.target_plugin_node = node_id;
            snap.key = PackNodeParamKey (node_id, tokens[3].getIntValue());
        }
    }
    else if (tokens.size() >= 3 && tokens[0] == "plugin")
    {
        // 老格式/缺参数下标的写法：仍解析节点，但键取不到（不参与遮挡，安全降级）。
        const MixNodeID node_id = (MixNodeID) tokens[2].getLargeIntValue();
        if (node_id != kInvalidNodeID)
            snap.target_plugin_node = node_id;
    }
}

//==============================================================================
// 开始/结束"手动遮挡自动化"。
// 只在消息线程调用：复用 ResolveAutomationTargets（它本来就要读模型/图）把一个
// 目标串解析成身份键，之后音频线程就只比 int64。解析不出节点 → 键为 0 → 不遮挡
// （宁可什么都不挡，也不能误挡别的曲线）。
void AudioEngine::SetAutomationOverrideForTarget (const juce::String& target)
{
    if (target.isEmpty())
    {
        ClearAutomationOverride();
        return;
    }

    AutomationSnapshot probe;
    probe.target = target;
    ResolveAutomationTargets (probe);
    _automation_override_key.store (probe.key, std::memory_order_relaxed);
}

//==============================================================================
// 插件原生界面的参数手势（VST3 begin/endChangeGesture）。
// 为什么必须用"手势"而不是"参数变了"：宿主自己写自动化时用的是
// `setValueNotifyingHost`，那也会触发 `audioProcessorParameterChanged`。
// 如果拿"参数变了"当"用户在拧"，自动化每写一次就会被当成一次手动操作，
// 变成自己跟自己打架。手势（begin/endChangeGesture）**只有插件界面上的
// 真实用户操作**才会发 —— 我们的写入永远不发，所以判据干净。
//==============================================================================
void AudioEngine::NotifyPluginGesture (MixNodeID node, int param_index, bool begin) noexcept
{
    if (node == kInvalidNodeID || param_index < 0)
        return;

    // 打包成单个 int64（跨线程只传一个原子量）：bit63 = begin，
    // bit62..32 = 节点 ID，bit31..0 = 参数下标。0 = 无事件。
    const juce::int64 packed = (begin ? ((juce::int64) 1 << 63) : 0)
                             | ((juce::int64) (juce::uint32) node << 32)
                             | (juce::uint32) param_index;
    _pending_plugin_gesture.store (packed, std::memory_order_release);
}

void AudioEngine::HandlePendingPluginGestures()
{
    const juce::int64 packed = _pending_plugin_gesture.exchange (0, std::memory_order_acquire);
    if (packed == 0)
        return;

    const bool begin = packed < 0;
    const MixNodeID node = (MixNodeID) (((juce::uint64) packed >> 32) & 0x7FFFFFFFULL);
    const int param_index = (int) (juce::uint32) (packed & 0xFFFFFFFFLL);
    if (node == kInvalidNodeID || param_index < 0)
        return;

    if (begin)
    {
        // 手摸上了某个插件参数：本参数让自动化退让（与轨道头旋钮同一套遮挡键）。
        _plugin_gesture_active_key.store (PackNodeParamKey (node, param_index),
                                          std::memory_order_relaxed);
        SetAutomationOverrideForNodeParam (node, param_index);
        MixLog::Log ("plugin gesture BEGIN node " + juce::String ((int) node)
                     + " param " + juce::String (param_index) + " -> automation overridden");
    }
    else
    {
        // 手势结束：**不立刻撤销**遮挡 —— 交给 MainComponent 的"松手保持"计时器
        // 统一收尾（松手后短时间内仍然手动优先，避免松手瞬间被曲线拽回去）。
        _plugin_gesture_active_key.store (0, std::memory_order_relaxed);
        MixLog::Log ("plugin gesture END node " + juce::String ((int) node)
                     + " param " + juce::String (param_index));
    }
}

bool AudioEngine::IsPluginParamGestureActive (MixNodeID& node, int& index) const noexcept
{
    const juce::int64 key = _plugin_gesture_active_key.load (std::memory_order_relaxed);
    if (key == 0)
        return false;
    node = (MixNodeID) (juce::uint32) ((juce::uint64) key >> 32);
    index = (int) (juce::uint32) (key & 0xFFFFFFFFLL);
    return true;
}

// 每块渲染前应用自动化（ P2-6；实时回调与离线导出共用）。
// 目标解析：
// "bpm"                          -> 全局 BPM（节拍自动化）
// "timesig:num"/"timesig:den"    -> 拍号（真的会变，网格自动跟随）
// "track:<id>:volume|pan"        -> 目标轨道 TrackAudioOut 推子（volume 0..1 / pan -1..1）
// "plugin:<trackId>:<nodeId>:<param>" -> 插件归一化参数（0..1）
// 自动化曲线片段只在自身时间范围内生效；求值按关键点插值（Step/Linear/Spline）。
// 崩溃修复（用户报告："播放时修改音符/自动化曲线会崩溃"）：
// 旧实现直接遍历 _automation_snapshots，**完全没有加锁**；而 UI 线程在
// RebuildPlaybackSnapshot 里第一件事就是 `_automation_snapshots.clear()`。
// 播放中拖动自动化关键点 → UI 线程清空/重建 vector，音频线程正在遍历同一个
// vector（且它在重新 push_back 时会**释放旧堆缓冲**）→ use-after-free，
// 表现为随机崩溃（时序相关，所以"有时"才崩）。
// 修法：与 ScheduleMidiForBlock 一致，遍历期间持 _snapshot_lock。
// 锁序仍然满足 _snapshot_lock -> _graph_lock（本函数先取快照锁，
// 内部调用的 GetTrackOutProcessor/GetPluginProcessor 再取图锁）。
void AudioEngine::ApplyAutomationForBlock (double block_start_beat) noexcept
{
    //==========================================================================
    // （用户："让 BPM 优先级为 Auto > 标记 > 根"）：
    // 复位值不再直接取根 BPM，而是先取**速度地图在本块起点处的值**
    //（= 该拍所在那一段的标记 BPM；没有标记时地图的 0 拍段就是根值），
    // 下面的 bpm 曲线命中再覆盖它 —— 三级优先级：
    // 自动化片段 > 速度标记 > 顶栏根值。
    // 地图是消息线程整份换掉的 shared_ptr，这里在快照锁内取一次即可
    //（CriticalSection 可重入，后面遍历 _automation_snapshots 还会再取一次）。
    //==========================================================================
    double base_bpm = juce::jmax (1.0, _root_bpm.load (std::memory_order_relaxed));
    {
        const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
        if (_tempo_map_snapshot != nullptr)
            base_bpm = juce::jmax (1.0, _tempo_map_snapshot->BpmAt (block_start_beat));
    }
    _render_bpm.store (base_bpm, std::memory_order_relaxed);

    //==========================================================================
    // 宏表达式里的 rand(f, s) 需要一个"现在几秒"。
    // 用**速度地图积分出的真实秒**（不是拍 × BPM）：BPM 自动化时抖动速率
    // 也跟着时间走，和音频听到的速度一致；离线导出与实时播放同一条路径，
    // 因此同一段工程导出两次结果完全相同（rand 是纯函数，不是有状态 RNG）。
    //==========================================================================
    {
        const juce::CriticalSection::ScopedLockType lock (_snapshot_lock);
        const double seconds = _tempo_map_snapshot != nullptr
                                   ? _tempo_map_snapshot->SecondsAt (block_start_beat)
                                   : block_start_beat * 60.0 / juce::jmax (1.0, base_bpm);
        august::SetMacroExpressionSeconds (seconds);
    }

    //==========================================================================
    // （用户要求"录制自动化时应该**不设置参数**"）：
    // 上一版做法是"手动遮挡"（手摸着哪个、哪条曲线让位）。但用户实际录的时候
    // 仍然觉得"被硬控" —— 遮挡只在"识别得出手动操作"的那几个面上生效
    // （轨道头旋钮 / 节点图旋钮 / 插件手势），一旦漏判（不支持手势的插件、
    // 或拖动间隙），曲线就会在下一块把值写回去，手一拧就被拽。
    // 用户要的语义很直接：**开着「● 写自动化」录制时，参数只由手决定**。
    // 所以这里在"写自动化"模式下**完全不应用任何自动化曲线** ——
    // 录制期间自动化只负责"被记录"，不负责"被输出"。
    // 关掉写自动化后，回放立刻恢复正常（那就是普通 Read 模式）。
    //==========================================================================
    if (_automation_writing.load (std::memory_order_relaxed))
        return;

    const juce::CriticalSection::ScopedLockType snap_lock (_snapshot_lock);

    // 用户正在手动操作的那个目标 —— 自动化让位（详见 AudioEngine.h 的说明）。
    // 只读一次原子量，之后整个循环用这个局部值比较（音频线程不做字符串/模型访问）。
    const juce::int64 override_key = _automation_override_key.load (std::memory_order_relaxed);

    //==========================================================================
    // 宏求值（每块一次）。
    // ① 先把所有 "macro:<id>" 自动化曲线的值写进 base_override（栈上定长数组，
    // 零分配）—— 这就是"用自动化控制一个宏"；
    // ② 按拓扑序求值全部宏（宏可以影响宏：加/减其它宏×倍数、加减常数）；
    // ③ 结果写进原子数组供 UI 显示，虚拟快照在下面的循环里按 macro_index 取值。
    // ★ 全程不解析字符串、不碰模型、不分配。
    //==========================================================================
    float macro_base[kMaxMacros];
    float macro_values[kMaxMacros];
    for (int i = 0; i < kMaxMacros; ++i)
    {
        macro_base[i] = -1.0f;
        macro_values[i] = 0.0f;
    }

    if (_macro_program.count > 0)
    {
        for (const auto& snap : _automation_snapshots)
        {
            if (snap.macro_index != -2 || snap.macro_control_id == 0)
                continue;
            const double clip_end = snap.start_beat + snap.length_beats;
            if (block_start_beat < snap.start_beat || block_start_beat >= clip_end)
                continue;
            const double relative_beat = block_start_beat - snap.start_beat;
            const double v = ProjectModel::EvaluateAutomationKeys (snap.curve_mode, snap.keys,
                                                                   relative_beat);
            const int idx = _macro_program.IndexOf (snap.macro_control_id);
            if (idx >= 0 && idx < _macro_program.count)
                macro_base[idx] = (float) juce::jlimit (0.0, 1.0, v);
        }

        _macro_program.Evaluate (macro_base, macro_values);
        for (int i = 0; i < _macro_program.count; ++i)
            _macro_values[(size_t) i].store (macro_values[i], std::memory_order_relaxed);
    }

    for (const auto& snap : _automation_snapshots)
    {
        const double clip_end = snap.start_beat + snap.length_beats;
        if (block_start_beat < snap.start_beat || block_start_beat >= clip_end)
            continue;

        // 手正摸着的控件：这一块不写它，让手动值赢（写控制点期间不会被曲线拽回去）。
        if (override_key != 0 && snap.key == override_key)
            continue;

        // 自动化 -> 宏 的控制曲线已在上面求值，这里不写任何参数。
        if (snap.macro_index == -2)
            continue;

        const double relative_beat = block_start_beat - snap.start_beat;
        // 宏 -> 参数 的虚拟快照：值就是该宏的最终值（0..1 = 0..100%）。
        // 其余普通自动化曲线按片段内相对拍求值。
        const double value = snap.macro_index >= 0 && snap.macro_index < _macro_program.count
                                 ? (double) macro_values[snap.macro_index]
                                 : ProjectModel::EvaluateAutomationKeys (snap.curve_mode, snap.keys,
                                                                         relative_beat);

        // 目标前缀解析。
        juce::StringArray tokens;
        tokens.addTokens (snap.target, ":", "");
        if (tokens.isEmpty())
            continue;

        const juce::String kind = tokens[0];
        if (kind == "bpm")
        {
            // 值 0..1 -> BPM 1..999（范围）。
            const double bpm = 1.0 + value * 998.0;
            const double clamped = juce::jlimit (1.0, 999.0, bpm);
            _render_bpm.store (clamped, std::memory_order_relaxed);
            // **不再从这里写模型**。旧实现在音频线程调用
            // _model.SetRenderBpm()（虽然只是原子写，但把它当成"音频线程可以碰模型"
            // 的先例，配合 ValueTree 写入就会演变成崩溃）。BPM 反馈改由
            // SyncModelFromEngine（消息线程）读取 _render_bpm 后写入模型。
        }
        else if (kind == "timesig" && tokens.size() >= 2)
        {
            //==================================================================
            // （用户："Auto 不应该能改拍号"）：**不再应用**拍号自动化。
            // 曾让 timesig:num/den 真的改拍号（"让自动化能够实现变拍"），
            // 但拍号是网格/小节线/吸附/片段换算的基准：播放中每块都可能变一次，
            // 时间线与标尺会跟着抖，撤销栈里还混进实时写入。现在拍号只能由
            // 拍号标记（时间轴标尺双击 / 右键）改。
            // 这里保留分支（而不是删掉）是为了：旧工程里已存的 timesig 曲线
            // 仍然能解析、能显示，只是不再产生副作用 —— 直接删掉会让旧工程
            // 的自动化目标变成"未知"，用户反而找不到问题在哪。
            //==================================================================
        }
        else if (kind == "track" && snap.target_fader_node != kInvalidNodeID)
        {
            // 推子是普通节点 → 自动化写它的参数（0 = 音量 dB, 1 = 声像）。
            // 曲线值 0..1 映射到物理量：音量 = gainToDecibels(0..1)、声像 = -1..+1。
            const int param_index = snap.target_fader_param;
            const double physical = (param_index == 0)
                                        ? juce::Decibels::gainToDecibels (
                                              juce::jlimit (0.0, 1.0, value), -60.0)
                                        : (param_index == 1
                                               ? juce::jlimit (-1.0, 1.0, value * 2.0 - 1.0)
                                               // 推子第 3 参数 = 音高（半音 -24..+24）。
                                               : juce::jlimit (-24.0, 24.0, (value * 2.0 - 1.0) * 24.0));
            // 节点 ID 在快照构建期解析（音频线程不访问模型拓扑）；写值走 MixEngine
            // 的带锁 API —— 锁序 _snapshot_lock -> _graph_lock（本函数已持前者）✓，
            // 且节点被删掉时只是查不到条目、安全空操作，不会踩悬垂指针。
            _mix_engine.SetNodeParam (snap.target_fader_node, param_index, physical);
        }
        else if (kind == "track" && snap.target_out_node != kInvalidNodeID)
        {
            // 回退路径（图里没有推子节点：用户删了 / 旧工程）：
            // 目标节点在快照构建期解析（音频线程不访问模型拓扑，防悬垂崩溃）。
            const juce::String param = tokens[2];
            auto* processor = _mix_engine.GetTrackOutProcessor (snap.target_out_node);
            if (processor == nullptr)
                continue;
            auto* out_processor = static_cast<TrackOutProcessor*> (processor);

            if (param == "volume")
                out_processor->SetGain (juce::jlimit (0.0f, 1.0f, (float) value));
            else if (param == "pan")
                out_processor->SetPan (juce::jlimit (-1.0f, 1.0f, (float) (value * 2.0 - 1.0)));
        }
        else if (kind == "plugin" && snap.target_plugin_node != kInvalidNodeID)
        {
            const int param_index = tokens[3].getIntValue();
            if (param_index < 0)
                continue;

            auto* processor = _mix_engine.GetPluginProcessor (snap.target_plugin_node);
            if (processor == nullptr)
                continue;

            //==========================================================================
            // （用户反馈"绑定到 fader / 内置节点旋钮的自动化没反应"）：
            // 内置 DSP 节点（UtilityNodeProcessor）**直接写它自己的参数存储**，
            // 不再依赖 getParameters()。原因：那条路要求参数树被正确登记，一旦没登记，
            // `param_index >= params.size()` 就静默 `continue` —— 表现正是"绑了完全没反应"
            // 且不报任何错。直通路只有一次 dynamic_cast + 一次原子写，音频线程安全。
            //==========================================================================
            if (auto* utility = dynamic_cast<UtilityNodeProcessor*> (processor))
            {
                double lo = 0.0, hi = 1.0, step = 0.0;
                if (! utility->GetParamRangeForAutomation (param_index, lo, hi, step))
                    continue;
                // 自动化的 `plugin:` 曲线是**归一化 0..1** → 映射回物理量；
                // step > 0 时按参数步进吸附（与手动拖旋钮完全一致，
                // 避免"自动化值"和"手动值"看起来不一样）。
                double physical = lo + (hi - lo) * (double) juce::jlimit (0.0f, 1.0f, (float) value);
                if (step > 0.0 && step < (hi - lo))
                    physical = std::round (physical / step) * step;
                utility->SetParamPhysical (param_index, juce::jlimit (lo, hi, physical));
                continue;
            }

            // 插件参数（真正的第三方插件走标准参数树）。
            const auto& params = processor->getParameters();
            if (param_index >= (int) params.size())
                continue;
            // （用户反馈"自动化改不到插件内部的值"）：改用
            // setValueNotifyingHost（= setValue + 向监听者发变更通知）。
            // 部分插件（JUCE/APVTS 系）内部参数只响应"变更通知"——
            // 只调 setValue 时**宿主侧缓存变了、插件内部没变**，表现就是"自动化无效"。
            params[(size_t) param_index]->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, (float) value));
        }
    }
}

// 锁序安全：不在 _snapshot_lock 内调用（UpdateTrackOutParams 会取 _graph_lock，
// 音频线程 ProcessBlock 持 _graph_lock 等待 _snapshot_lock，若反向会死锁）。

} // namespace august
