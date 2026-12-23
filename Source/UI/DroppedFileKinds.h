#pragma once

#include <JuceHeader.h>
#include "BuildFeatures.h"

namespace august {

//==============================================================================
// 拖放文件的类型判据。
// 为什么单独一个头文件：文件管理器窗口（拖出）、时间线（接音频）、节点图
// （接 .vst3）三处都要用同一套判据。判据只依赖 juce_core，任何 UI 组件都能包含，
// 不需要为了一个字符串后缀判断去依赖某个具体窗口的头文件。
// 拖放链路刻意走 **juce::FileDragAndDropTarget（外部文件拖放）** 而不是 JUCE 的
// 内部 DragAndDropContainer：
// · 内部容器只在**同一个顶层窗口**内有效，而文件管理器是独立窗口，
// 拖到主窗口的时间线上就收不到了；
// · 外部文件拖放顺带把"从 Windows 资源管理器直接拖进来"也一次做好
// （用户直觉上就期待这个行为）。
inline bool IsAudioFilePath (const juce::String& path)
{
    return path.endsWithIgnoreCase (".wav") || path.endsWithIgnoreCase (".mp3")
           || path.endsWithIgnoreCase (".flac") || path.endsWithIgnoreCase (".ogg");
}

// （用户 20："支持拖入 midi 生成片段"）：.mid/.midi 也属于"可拖进时间线"，
// 落到轨道上会解析成 MIDI 片段（见 TimelineComponent::ImportMidiFileAt）。
inline bool IsMidiFilePath (const juce::String& path)
{
    return path.endsWithIgnoreCase (".mid") || path.endsWithIgnoreCase (".midi");
}

// .vst3 在 Windows 上是一个**目录包**，所以路径既可能以 .vst3 结尾，
// 也可能以 ".vst3/<某文件>" 的形式出现（资源管理器有时会把包内容作为拖拽项）。
inline bool IsVST3Path (const juce::String& path)
{
    return path.endsWithIgnoreCase (".vst3") || path.containsIgnoreCase (".vst3/")
           || path.containsIgnoreCase (".vst3\\");
}

// CLAP 插件（Windows 上是单个 .clap 文件；目录式包也按后缀识别）。
inline bool IsClapPath (const juce::String& path)
{
    return path.endsWithIgnoreCase (".clap") || path.containsIgnoreCase (".clap/")
           || path.containsIgnoreCase (".clap\\");
}

// （用户要求"支持 VST2"）：VST2 在 Windows 上就是一个 **.dll**。
// 是否接受 .dll 由构建开关 AUGUST_VST2_ENABLED 决定（见 BuildFeatures.h）——
// 关闭 VST2 的构建里 .dll 不算插件，拖放、文件浏览器、节点图菜单都不出现 VST2。
// 判据故意只做后缀判断 —— 是 .dll 不代表它真是插件（可能是运行库），
// 真正的判定交给引擎的 ScanPluginFileForDescription（扫不出会给出明确错误）。
inline bool IsVST2Path (const juce::String& path)
{
#if AUGUST_VST2_ENABLED
    return path.endsWithIgnoreCase (".dll");
#else
    (void) path;
    return false;
#endif
}

// 任何插件文件（VST3 或 VST2）。拖放 / 文件管理器 / 节点图三处统一用它，
// 免得某一处漏掉 .dll 变成"VST2 拖不进来"。
inline bool IsPluginPath (const juce::String& path)
{
    return IsVST3Path (path) || IsClapPath (path) || IsVST2Path (path);
}

inline juce::String GetAudioFileWildcard()
{
    return "*.wav;*.mp3;*.flac;*.ogg";
}

// 插件文件选择器的通配符（加入 *.dll；只在 VST2 构建里出现）。
inline juce::String GetVst3FileWildcard() { return "*.vst3"; }
inline juce::String GetClapFileWildcard() { return "*.clap"; }
inline juce::String GetVst2FileWildcard() { return "*.dll"; }
inline juce::String GetPluginFileWildcard()
{
#if AUGUST_VST2_ENABLED
    return "*.vst3;*.clap;*.dll";
#else
    return "*.vst3;*.clap";
#endif
}

} // namespace august
