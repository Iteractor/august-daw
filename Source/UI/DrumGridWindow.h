#pragma once

#include <JuceHeader.h>

#include "Model/ProjectModel.h"

#include <functional>

namespace august {

class DrumGridContent;

//==============================================================================
// 第 114 轮：鼓机改成「单音色 / 单固定音高」音序器。
//
//   · 声音只来自当前轨道：格子触发一条固定音高的 MIDI NoteOn，走节点图 / 乐器链，
//     宿主自己不解码 wav、不绑定音频文件。
//   · 格子只存两件事：什么时候触发（startBeat）、这次多响（velocity）。
//   · 1 行 x N 步；与钢琴窗共用同一份 Notes（pitch 固定），切视图不丢数据。
//   · 试听复用钢琴窗：点格子即时出声、试听按钮 / 空格循环播当前片段、播放头跟随。
//   · 手势：空格子按下 = 放下，按住按"相对按下点的位移"设音量，松手结束；
//           已亮格子按下 = 直接熄灭；滚轮 = 增减音量（向上滚增大）。
//==============================================================================
struct DrumGridCallbacks
{
    std::function<void()> on_closed;
    std::function<void (int track_id, int clip_id, int pattern_parent_clip_id)> on_switch_to_piano_roll;
    std::function<void (int pitch, float velocity)> on_preview_note_on;
    std::function<void (int pitch)> on_preview_note_off;
    std::function<double()> on_get_playhead_beats;
    std::function<void (int track_id, int clip_id, int pattern_parent_clip_id)> on_toggle_audition;
    std::function<bool()> on_is_playing;
};

class DrumGridWindow final : public juce::DocumentWindow
{
public:
    DrumGridWindow (ProjectModel& model, int track_id, int clip_id,
                    double pattern_loop_beats, int pattern_parent_clip_id,
                    DrumGridCallbacks callbacks);
    void closeButtonPressed() override;

private:
    void ApplyThemeColours();

    DrumGridContent* _content = nullptr;   // setContentOwned 持有
    DrumGridCallbacks _callbacks;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DrumGridWindow)
};

} // namespace august
