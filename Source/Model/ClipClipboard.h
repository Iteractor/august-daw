#pragma once

#include <JuceHeader.h>

#include <tuple>
#include <utility>
#include <vector>

namespace august {

class ProjectModel;

//==============================================================================
// （用户："这些说明你还是没有真的把 pattern 内和 pattern 外一视同仁"）：
// 片段剪贴板从 TimelineComponent 的私有成员搬出来，做成**工程级共享**的一份。
// 旧实现里剪贴板只是 TimelineComponent 的私有 vector —— pattern 编辑器是另一个
// 窗口/另一个组件，既看不见它也写不进它，于是"复制外面的片段、粘到 pattern 里"
// 根本没有实现路径（用户的实际观感就是"内外不是一回事"）。
// 剪贴板里的 start_beat 保留**来源坐标系**的拍位：主树片段 = 绝对拍，
// pattern 内片段 = 相对 pattern 起点的拍。粘贴方各自换算（粘贴点 − 最早起点）。
//==============================================================================
struct ClipClipboardEntry
{
    int track_id = -1;              // 来源轨道（主树轨道 id 或 pattern 内嵌轨道 id）
    double start_beat = 0.0;        // 来源坐标系里的起点
    double length_beats = 1.0;
    juce::String file_path;
    juce::String file_name;
    // 片段音量随复制/粘贴/重复一起带走。
    double gain = 1.0;
    // 鼓机标记一起带走（否则复制出来的鼓机片段变成普通音频片段）。
    bool is_drum = false;
    std::vector<std::tuple<int, double, double, double, int>> notes;   // pitch/start/length/velocity/channel
    // MPE 表情事件串随片段一起复制/粘贴，不丢数据。
    juce::String mpe_data;
    // 自动化片段：目标/插值模式/关键点。
    juce::String automation_target;
    int automation_curve_mode = 0;
    std::vector<std::pair<double, double>> automation_points;      // (beat, value)
    // 与 automation_points 一一对应的段内张力。
    std::vector<double> automation_tensions;
};

class ClipClipboard
{
public:
    // 全局唯一的一份（消息线程访问；音频线程从不读剪贴板）。
    static std::vector<ClipClipboardEntry>& Items();
    static bool HasContent();
    static void Clear();
    static void SetSingle (const ClipClipboardEntry& entry);
    // 由片段节点生成剪贴板条目（主树与 pattern 内片段同一套字段）。
    static ClipClipboardEntry MakeEntry (ProjectModel& model, const juce::ValueTree& clip);
};

} // namespace august
