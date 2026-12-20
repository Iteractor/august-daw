#pragma once

#include <JuceHeader.h>

#include <functional>

namespace august::ui {

//==============================================================================
// 第 79 轮（用户："去掉所有界面中的小字……每个界面放一个书标识的按钮，
// 点击直接打开说明书并跳到对应部分"）。
//
// 为什么要一个全局回调：
//   这些窗口分别属于 MainComponent / 节点图 / 钢琴窗……如果每个窗口都加一个
//   `std::function<void()> OnOpenManual`，就要改 8 个窗口的类 + 8 处注入
//   （而且"忘了补刷已有的实例"就是硬约束 6 里的老坑）。
//   说明书是**全局唯一**的，所以这里放一个进程级回调，MainComponent 构造时注册一次。
//==============================================================================
void SetManualOpenHandler (std::function<void (const juce::String&)> handler);
void OpenManualSection (const juce::String& section_title);

} // namespace august::ui
