#pragma once

//==============================================================================
// 第 61 轮：一次 MCP 会话的"上下文"。
//
// 只持有**引用/指针**，不拥有任何东西 —— 生命周期由调用方（Main.cpp 或测试）决定。
// 这样同一套工具实现既能在 `August.exe --mcp` 的 headless 进程里跑，
// 也能在回归测试里对着一份临时 ProjectModel 跑，不需要任何 UI。
//
// ★ 线程约定：所有工具执行必须在**消息线程**（模型非线程安全、UI 也在用它）。
//   会话本身不做线程检查 —— 调度是 McpServer 的责任（见 McpServer::RunStdioLoop）。
//==============================================================================

#include "McpJson.h"
#include "McpToolRegistry.h"

#include "Model/ProjectModel.h"

namespace august
{
class AudioEngine;
}

namespace august::mcp
{

class McpSession
{
public:
    McpSession (ProjectModel& model, AudioEngine* engine = nullptr)
        : _model (model), _engine (engine)
    {
    }

    ProjectModel& GetModel() noexcept { return _model; }
    AudioEngine* GetEngine() noexcept { return _engine; }
    const AudioEngine* GetEngine() const noexcept { return _engine; }

    void SetProjectPath (const juce::File& file) { _project_path = file; }
    juce::File GetProjectPath() const { return _project_path; }

    // 第 64 轮（TCP 活会话）：**禁止换工程**。
    // 运行中的宿主里 `LoadFromFile` 会把模型整体换掉，界面持有的引用/窗口全乱；
    // 换工程必须走界面。stdio 会话（一次性进程）保持允许。
    void SetAllowProjectLoad (bool allow) noexcept { _allow_project_load = allow; }
    bool IsProjectLoadAllowed() const noexcept { return _allow_project_load; }

    // 审计：本次会话执行了多少次工具（日志与测试用）。
    void NoteCall() noexcept { ++_num_calls; }
    int GetNumCalls() const noexcept { return _num_calls; }

private:
    ProjectModel& _model;
    AudioEngine* _engine = nullptr;
    juce::File _project_path;
    bool _allow_project_load = true;
    int _num_calls = 0;
};

//==============================================================================
// 共用的小工具（工具实现里反复要用，放一处避免各写一份）。
//==============================================================================
inline juce::String TrackTypeName (int type)
{
    switch ((TrackType) type)
    {
        case TrackType::kAudio:      return "audio";
        case TrackType::kInstrument: return "instrument";
        case TrackType::kGroup:      return "group";
        case TrackType::kPattern:    return "pattern";
        case TrackType::kAutomation: return "automation";
        default:                     return "unknown";
    }
}

// 片段的种类：音频 / MIDI / pattern / 自动化。**判定顺序有讲究**：
// 自动化片段也有 Notes 之外的树，先判自动化/pattern，再判音频/MIDI。
inline juce::String ClipKindName (ProjectModel& model, int clip_id)
{
    if (model.IsAutomationClip (clip_id))
        return "automation";
    if (model.IsPatternClip (clip_id))
        return "pattern";
    if (model.IsAudioClip (clip_id))
        return "audio";
    if (model.IsMIDIClip (clip_id))
        return "midi";
    return "unknown";
}

// 遍历主树上的轨道（不含 pattern 内的嵌套轨道）。
inline std::vector<int> GetAllTrackIds (ProjectModel& model)
{
    std::vector<int> ids;
    const auto tracks = model.GetTracksTree();
    for (int i = 0; i < tracks.getNumChildren(); ++i)
    {
        const auto track = tracks.getChild (i);
        const int id = (int) track.getProperty ("id", 0);
        if (id > 0)
            ids.push_back (id);
    }
    return ids;
}

// 遍历主树上全部片段（按轨道顺序）。返回 (track_id, clip_id)。
inline std::vector<std::pair<int, int>> GetAllClips (ProjectModel& model)
{
    std::vector<std::pair<int, int>> out;
    for (const int track_id : GetAllTrackIds (model))
    {
        const auto clips = model.GetClipsTree (track_id);
        for (int i = 0; i < clips.getNumChildren(); ++i)
        {
            const int clip_id = (int) clips.getChild (i).getProperty ("id", 0);
            if (clip_id > 0)
                out.emplace_back (track_id, clip_id);
        }
    }
    return out;
}

} // namespace august::mcp
