//==============================================================================
// ProjectModel · 速度 / 拍号标记（第 141 轮）
//
// 用户要求："让 BPM 和拍号的更改用在时间轴上标记的方法"。
//
// 存储分两处，**刻意不合并**：
//   · 根属性 bpm / timeSigNum / timeSigDen = 0 拍那一段（旧工程、旧代码、TAP、
//     自动化回写全部照旧写这三个值，一行都不用改）；
//   · TempoMap 子节点 = 拍 > 0 的标记，每项一个 Tempo 子节点（beat/bpm/num/den）。
//
// 好处：没有标记的工程，所有查询退化成"整首一个速度"，行为与改动前完全一致；
// 有标记时，标记之前的部分也仍然由根属性决定，不会因为"多了一个节点"而变味。
//==============================================================================

#include "ProjectModelInternal.h"
#include "AppLog.h"

namespace august
{

juce::ValueTree ProjectModel::GetTempoMapNode() const
{
    return _state.getChildWithName (kNodeTempoMap);
}

juce::ValueTree ProjectModel::GetOrCreateTempoMapNode()
{
    auto node = _state.getChildWithName (kNodeTempoMap);
    if (! node.isValid())
    {
        node = juce::ValueTree (kNodeTempoMap);
        _state.appendChild (node, &_undo_manager);
    }
    return node;
}

void ProjectModel::RebuildTempoMap()
{
    std::vector<TempoPoint> points;

    TempoPoint base;
    base.beat = 0.0;
    base.bpm = TempoMap::ClampBpm (_bpm.load());
    base.num = TempoMap::ClampNum (_time_sig_num);
    base.den = TempoMap::ClampDen (_time_sig_den);
    points.push_back (base);

    const auto node = _state.getChildWithName (kNodeTempoMap);
    if (node.isValid())
    {
        for (const auto& child : node)
        {
            if (child.getType() != kTypeTempoMarker)
                continue;
            TempoPoint p;
            p.beat = (double) child.getProperty (kPropTempoBeat, 0.0);
            p.bpm = (double) child.getProperty (kPropTempoBpm, base.bpm);
            p.num = (int) child.getProperty (kPropTempoNum, base.num);
            p.den = (int) child.getProperty (kPropTempoDen, base.den);
            // 0 拍上的标记并入根属性（不重复存两份）。
            if (p.beat <= TempoMap::kEps)
                continue;
            points.push_back (p);
        }
    }

    TempoMap rebuilt;
    rebuilt.points = std::move (points);
    rebuilt.Normalise();
    _tempo_map = std::move (rebuilt);
    RebuildTempoCurve();
}

//==============================================================================
// 第 157 轮：有效 BPM 曲线的采样式积分。
//
// 只含标记的 TempoMap::SecondsAt 不够 —— BPM 自动化命中时它完全没有那一段，
// 于是"秒轴的小节线间隔 / 片段起点 / none 片段的真实秒数"全都会错。
// 这里把 GetEffectiveBpmAt（唯一权威）在消息线程采样；采样点额外包含
// 自动化片段首尾与每个控制点，保证曲线拐点不丢。
//==============================================================================
void ProjectModel::RebuildTempoCurve()
{
    //==========================================================================
    // 第 163 轮（用户："一个 BPM 自动化新建第一个关键点会卡一下"）：
    // 旧实现每采一个点都调 GetEffectiveBpmAt() —— 那个函数**逐个轨道/片段扫树**
    // 并**现建一个 std::vector**。曲线按 0.25 拍采到 4096 拍 ≈ 1.6 万个点，
    // 于是"第一次出现控制点"的瞬间要做 1.6 万次树遍历 + 分配，直接卡一下。
    //
    // 现在先把所有 BPM 自动化片段（区间 + 键）收集一次，再在 lambda 里纯算；
    // 与 GetEffectiveBpmAt 的优先级、映射（0..1 → 1..999 BPM）逐字一致，
    // 只是不再重复扫模型。
    //==========================================================================
    struct CurveEntry
    {
        double start = 0.0;
        double end = 0.0;
        int mode = 0;
        std::vector<august::AutomationKey> keys;
    };

    std::vector<CurveEntry> curves;
    std::vector<double> extra;
    for (const auto& p : _tempo_map.points)
        if (p.beat > 0.0)
            extra.push_back (p.beat);

    const auto tracks = _state.getChildWithName (kNodeTracks);
    for (const auto& track : tracks)
    {
        const auto clips = track.getChildWithName (kNodeClips);
        for (const auto& clip : clips)
        {
            if (clip.getProperty (kPropAutomationTarget).toString() != "bpm")
                continue;
            CurveEntry entry;
            entry.start = (double) clip.getProperty (kPropClipStartBeat, 0.0);
            entry.end = entry.start + (double) clip.getProperty (kPropClipLengthBeats, 0.0);
            entry.mode = (int) clip.getProperty (kPropAutomationCurveMode, 0);
            for (const auto& pt : clip.getChildWithName (kNodeAutomationPoints))
                entry.keys.push_back ({ (double) pt.getProperty (kPropAutomationPointBeat, 0.0),
                                        (double) pt.getProperty (kPropAutomationPointValue, 0.0),
                                        (double) pt.getProperty (kPropAutomationPointTension, 0.0) });
            extra.push_back (entry.start);
            extra.push_back (entry.end);
            for (const auto& key : entry.keys)
                extra.push_back (entry.start + key.beat);
            curves.push_back (std::move (entry));
        }
    }

    const double limit = juce::jlimit (576.0, 4096.0, GetContentEndBeat() + 64.0);
    _tempo_curve.Build (limit, 0.25,
                        [this, &curves] (double beat) -> double
                        {
                            for (const auto& c : curves)
                            {
                                if (beat < c.start - TempoMap::kEps
                                    || beat >= c.end - TempoMap::kEps)
                                    continue;
                                if (c.keys.empty())
                                    continue;   // 空曲线 = 这条曲线还不存在
                                const double v = juce::jlimit (0.0, 1.0,
                                    EvaluateAutomationKeys (c.mode, c.keys, beat - c.start));
                                return TempoMap::ClampBpm (1.0 + v * 998.0);
                            }
                            const auto& point = _tempo_map.At (beat);
                            if (point.beat > TempoMap::kEps)
                                return TempoMap::ClampBpm (point.bpm);
                            return TempoMap::ClampBpm (_bpm.load());
                        },
                        extra);
}

std::vector<TempoPoint> ProjectModel::GetTempoMarkers() const
{
    std::vector<TempoPoint> out;
    const auto& all = _tempo_map.points;
    for (std::size_t i = 1; i < all.size(); ++i)   // 跳过 0 拍那段
        out.push_back (all[i]);
    return out;
}

void ProjectModel::SetTempoMarker (double beat, double bpm, int num, int den)
{
    if (! std::isfinite (beat))
        return;
    beat = juce::jmax (1.0 / 64.0, beat);
    bpm = TempoMap::ClampBpm (bpm);
    num = TempoMap::ClampNum (num);
    den = TempoMap::ClampDen (den);

    // 与上一段完全相同 = 没有意义的标记（不写进工程，避免拖动时堆一堆空标记）。
    const auto prev = _tempo_map.At (beat - 1.0e-6);
    const bool same_as_prev = std::fabs (prev.bpm - bpm) < 1.0e-6
                              && prev.num == num && prev.den == den;

    auto node = GetOrCreateTempoMapNode();

    juce::ValueTree existing;
    for (const auto& child : node)
        if (child.getType() == kTypeTempoMarker
            && std::fabs ((double) child.getProperty (kPropTempoBeat, 0.0) - beat) <= 1.0e-6)
        {
            existing = child;
            break;
        }

    if (same_as_prev)
    {
        if (existing.isValid())
            node.removeChild (existing, &_undo_manager);
        RebuildTempoMap();
        return;
    }

    if (existing.isValid())
    {
        existing.setProperty (kPropTempoBpm, bpm, &_undo_manager);
        existing.setProperty (kPropTempoNum, num, &_undo_manager);
        existing.setProperty (kPropTempoDen, den, &_undo_manager);
    }
    else
    {
        juce::ValueTree marker (kTypeTempoMarker);
        marker.setProperty (kPropTempoBeat, beat, nullptr);
        marker.setProperty (kPropTempoBpm, bpm, nullptr);
        marker.setProperty (kPropTempoNum, num, nullptr);
        marker.setProperty (kPropTempoDen, den, nullptr);
        node.appendChild (marker, &_undo_manager);
    }

    RebuildTempoMap();
}

void ProjectModel::RemoveTempoMarker (double beat)
{
    auto node = _state.getChildWithName (kNodeTempoMap);
    if (! node.isValid())
        return;

    for (int i = node.getNumChildren(); --i >= 0;)
    {
        const auto child = node.getChild (i);
        if (child.getType() != kTypeTempoMarker)
            continue;
        if (std::fabs ((double) child.getProperty (kPropTempoBeat, 0.0) - beat) <= 1.0e-6)
            node.removeChild (i, &_undo_manager);
    }

    RebuildTempoMap();
}

void ProjectModel::MoveTempoMarker (double from, double to)
{
    if (! std::isfinite (to))
        return;
    to = juce::jmax (1.0 / 64.0, to);
    if (std::fabs (to - from) <= 1.0e-6)
        return;

    auto node = _state.getChildWithName (kNodeTempoMap);
    if (! node.isValid())
        return;

    juce::ValueTree moving;
    for (const auto& child : node)
        if (child.getType() == kTypeTempoMarker
            && std::fabs ((double) child.getProperty (kPropTempoBeat, 0.0) - from) <= 1.0e-6)
        {
            moving = child;
            break;
        }
    if (! moving.isValid())
        return;

    // 落点上已经有一个标记 → 移动的那个覆盖它（与"拖到同一位置合并"的直觉一致）。
    for (int i = node.getNumChildren(); --i >= 0;)
    {
        const auto child = node.getChild (i);
        if (child == moving)
            continue;
        if (child.getType() == kTypeTempoMarker
            && std::fabs ((double) child.getProperty (kPropTempoBeat, 0.0) - to) <= 1.0e-6)
            node.removeChild (i, &_undo_manager);
    }

    moving.setProperty (kPropTempoBeat, to, &_undo_manager);
    RebuildTempoMap();
}

void ProjectModel::SetBpmAtPlayhead (double bpm)
{
    const double playhead = GetPlayheadBeats();
    const auto& point = _tempo_map.At (playhead);
    if (point.beat <= TempoMap::kEps)
        SetBpm (bpm);
    else
        SetTempoMarker (point.beat, bpm, point.num, point.den);
}

void ProjectModel::SetTimeSigAtPlayhead (int num, int den)
{
    const double playhead = GetPlayheadBeats();
    const auto& point = _tempo_map.At (playhead);
    if (point.beat <= TempoMap::kEps)
    {
        SetTimeSigNum (num);
        SetTimeSigDen (den);
    }
    else
    {
        SetTempoMarker (point.beat, point.bpm, num, den);
    }
}


//==============================================================================
// 有效 BPM 唯一权威。
//
// 第 156 轮（用户："让 BPM 优先级为 Auto > 标记 > 根"）：
// 第 150 轮曾把速度标记完全踢出 BPM（"BPM 只由自动化决定"），结果是
// "在变拍标记上调 BPM 不影响播放速度，只改显示" —— 用户要的是标记真的生效。
// 现在的优先级是三级：
//   ① 该拍落在某个 "bpm" 自动化片段内 → 曲线值（0..1 → 1..999）；
//   ② 否则该拍处有速度标记（>0 拍）→ 标记的 bpm；
//   ③ 否则 → 顶栏根属性。
// 引擎侧 ApplyAutomationForBlock 每块复位 _render_bpm 时用的是同一条规则
//（先取地图的 BpmAt，自动化命中再覆盖），两边不会打架。
//
// 映射与引擎 ApplyAutomationForBlock 完全一致：曲线值 0..1 -> BPM 1..999。
//==============================================================================
double ProjectModel::GetBpmIgnoringAutomationAt (double beat) const
{
    const auto& point = _tempo_map.At (beat);
    if (point.beat > TempoMap::kEps)
        return TempoMap::ClampBpm (point.bpm);
    return TempoMap::ClampBpm (_bpm.load());
}

double ProjectModel::GetEffectiveBpmAt (double beat) const
{
    const auto tracks = _state.getChildWithName (kNodeTracks);
    for (const auto& track : tracks)
    {
        const auto clips = track.getChildWithName (kNodeClips);
        for (const auto& clip : clips)
        {
            if (clip.getProperty (kPropAutomationTarget).toString() != "bpm")
                continue;

            const double start = (double) clip.getProperty (kPropClipStartBeat, 0.0);
            const double length = (double) clip.getProperty (kPropClipLengthBeats, 0.0);
            if (beat < start - TempoMap::kEps || beat >= start + length - TempoMap::kEps)
                continue;

            const int curve_mode = (int) clip.getProperty (kPropAutomationCurveMode, 0);
            // 第 158 轮：BPM 曲线也可能带分段张力（拖控制点），必须走带张力的求值，
            // 否则"画出来的 BPM 曲线"和"真正跑的速度"会不一致。
            std::vector<august::AutomationKey> keys;
            const auto pts = clip.getChildWithName (kNodeAutomationPoints);
            for (const auto& point : pts)
                keys.push_back ({ (double) point.getProperty (kPropAutomationPointBeat, 0.0),
                                  (double) point.getProperty (kPropAutomationPointValue, 0.0),
                                  (double) point.getProperty (kPropAutomationPointTension, 0.0) });

            //==========================================================================
            // 第 160 轮（用户："自动化一绑定 BPM 就崩"）：**空曲线必须当作"没有"**。
            //
            // 刚绑定、还没画任何控制点的 BPM 曲线，求值返回 0（没有任何点可用），
            // 映射成 BPM 就是 `1 + 0×998 = 1` —— 整个工程变成"一拍 60 秒"。
            // 于是 TempoCurve 积分出天文数字的秒数，下游按秒算样本数时直接溢出
            // （十几 GB 的缓冲 / 整数回绕），表现就是"一绑定就崩"。
            //
            // 正确语义：没有控制点 = 这条曲线还不存在，落到下一级（速度标记 / 根值）。
            //==========================================================================
            if (keys.empty())
                continue;

            const double v = juce::jlimit (0.0, 1.0,
                                           EvaluateAutomationKeys (curve_mode, keys, beat - start));
            return TempoMap::ClampBpm (1.0 + v * 998.0);
        }
    }

    // ② 速度标记：points[0] 是根值的镜像（beat = 0），所以 > 0 拍的点才是"标记"。
    //    BpmAt 会返回该拍所在那一段的 bpm（段起点就是这个标记）。
    const auto& point = _tempo_map.At (beat);
    if (point.beat > TempoMap::kEps)
        return TempoMap::ClampBpm (point.bpm);

    // ③ 根属性。
    return TempoMap::ClampBpm (_bpm.load());
}

} // namespace august
