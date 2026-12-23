//==============================================================================
// 工程级片段剪贴板（主树与 pattern 内共用一份）。
//==============================================================================

#include "ClipClipboard.h"

#include "ProjectModel.h"

namespace august {

std::vector<ClipClipboardEntry>& ClipClipboard::Items()
{
    // 函数内静态：跨窗口、跨组件共享，且不需要任何初始化顺序保证。
    static std::vector<ClipClipboardEntry> items;
    return items;
}

bool ClipClipboard::HasContent()
{
    return ! Items().empty();
}

void ClipClipboard::Clear()
{
    Items().clear();
}

void ClipClipboard::SetSingle (const ClipClipboardEntry& entry)
{
    auto& items = Items();
    items.clear();
    items.push_back (entry);
}

ClipClipboardEntry ClipClipboard::MakeEntry (ProjectModel& model, const juce::ValueTree& clip)
{
    ClipClipboardEntry entry;
    if (! clip.isValid())
        return entry;

    const auto track = clip.getParent().isValid() ? clip.getParent().getParent()
                                                  : juce::ValueTree();
    entry.track_id = track.isValid()
                         ? (int) track.getProperty (juce::Identifier ("id"))
                         : -1;
    entry.start_beat = (double) clip.getProperty (juce::Identifier ("startBeat"));
    entry.length_beats = (double) clip.getProperty (juce::Identifier ("lengthBeats"));
    entry.file_path = clip.getProperty (juce::Identifier ("filePath")).toString();
    entry.file_name = clip.getProperty (juce::Identifier ("fileName")).toString();
    entry.gain = model.GetClipGain ((int) clip.getProperty (juce::Identifier ("id")));
    // 鼓机片段标记随复制/粘贴带走（内外一视同仁）。
    entry.is_drum = (bool) clip.getProperty (juce::Identifier ("drumClip"), false);

    // 自动化片段：复制目标/插值模式/关键点。
    if (clip.getChildWithName (juce::Identifier ("Points")).isValid())
    {
        entry.automation_target = clip.getProperty (juce::Identifier ("target")).toString();
        entry.automation_curve_mode = (int) clip.getProperty (juce::Identifier ("curveMode"), 0);
        const int clip_id = (int) clip.getProperty (juce::Identifier ("id"));
        for (const auto& info : model.GetAutomationKeyInfos (clip_id))
        {
            entry.automation_points.emplace_back (info.beat, info.value);
            entry.automation_tensions.push_back (info.tension);
        }
        return entry;
    }

    const auto notes = clip.getChildWithName (juce::Identifier ("Notes"));
    if (notes.isValid())
    {
        for (const auto& note : notes)
        {
            entry.notes.emplace_back ((int) note.getProperty (juce::Identifier ("pitch")),
                                      (double) note.getProperty (juce::Identifier ("startBeat")),
                                      (double) note.getProperty (juce::Identifier ("lengthBeats")),
                                      (double) note.getProperty (juce::Identifier ("velocity")),
                                      (int) note.getProperty (juce::Identifier ("channel"), 1));
        }
    }
    entry.mpe_data = clip.getProperty (juce::Identifier ("mpeEvents"), juce::String()).toString();
    return entry;
}

} // namespace august
