#include "ManualLink.h"

namespace august::ui {

namespace {

std::function<void (const juce::String&)>& Handler()
{
    static std::function<void (const juce::String&)> handler;
    return handler;
}

} // namespace

void SetManualOpenHandler (std::function<void (const juce::String&)> handler)
{
    Handler() = std::move (handler);
}

void OpenManualSection (const juce::String& section_title)
{
    if (Handler())
    {
        Handler()(section_title);
        return;
    }

    // 没注册（探针 / 单元测试里没有 MainComponent）：什么也不做，别崩。
    juce::Logger::writeToLog ("manual: 没有注册打开回调，忽略请求（section=" + section_title + "）");
}

} // namespace august::ui
