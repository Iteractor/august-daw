#include "ShortcutActions.h"

namespace august
{

const std::vector<ShortcutActionInfo>& GetShortcutActions()
{
    static const std::vector<ShortcutActionInfo> kActions = {
        { "play",        juce::String (u8"播放 / 停止"),              "Space" },
        { "manual",      juce::String (u8"说明书"),                    "F1" },
        { "minimap",     juce::String (u8"显隐全局概览条"),            "`" },
        { "bounce",      juce::String (u8"渲染选中片段到新轨"),        "Ctrl+B" },
        { "render_loop", juce::String (u8"渲染循环片段到新轨"),        "Ctrl+Shift+R" },
        { "export_stems",juce::String (u8"分轨导出（每轨一个 WAV）"),  "Ctrl+Shift+E" },
        { "history",     juce::String (u8"打开操作清单"),              "Ctrl+Shift+H" },
        { "macros",      juce::String (u8"打开宏界面"),                "Ctrl+M" },
        { "waveform",    juce::String (u8"打开波形监视"),              "Ctrl+W" },
        { "ai_chat",     juce::String (u8"打开 AI 助手"),              "Ctrl+Shift+A" },
        { "files",       juce::String (u8"打开文件管理器"),            "Ctrl+E" },
        { "plugins",     juce::String (u8"打开插件库"),                "Ctrl+Shift+P" },
        { "settings",    juce::String (u8"打开设置"),                  "Ctrl+," },
        { "cut_tool",    juce::String (u8"切换切割工具"),              "Ctrl+Shift+X" },
        { "metronome",   juce::String (u8"节拍器开 / 关"),             "Ctrl+Shift+K" },
    };
    return kActions;
}

juce::String GetShortcutDefaultKey (const juce::String& action)
{
    for (const auto& a : GetShortcutActions())
        if (action == a.key)
            return a.default_key;
    return {};
}

} // namespace august
