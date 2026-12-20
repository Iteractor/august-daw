#pragma once

#include <JuceHeader.h>

namespace august {

//==============================================================================
// 混音引擎日志（第 6 轮）：写入工程目录 mix_engine.log。
// 记录环路熔断、同步错误、类型错误等关键事件；懒初始化（首次 Log 时创建）。
class MixLog final
{
public:
    static void Log (const juce::String& message);
    // 第 14 轮：UI 线程预热日志（音频线程首次 Log 前调用，避免懒初始化竞态）。
    static void WarmUp() { GetLogger(); }

private:
    static juce::FileLogger* GetLogger();
    static juce::FileLogger* s_logger;
};

} // namespace august
