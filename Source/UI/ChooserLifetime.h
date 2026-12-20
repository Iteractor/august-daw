#pragma once

#include <JuceHeader.h>

#include <memory>
#include <vector>

namespace august {

//==============================================================================
// "在途 FileChooser"的安全释放（第 24 轮）。
//
// 背景：本工程到处是这种写法 ——
//
//     _pending_choosers.push_back (std::move (chooser));      // 活着，等回调
//     chooser_ptr->launchAsync (mode, [this] (const juce::FileChooser& fc)
//     {
//         ...
//         _pending_choosers.clear();                          // ← 问题在这里
//     });
//
// `launchAsync` 的回调是**由 FileChooser 自己派发**的：在回调里 `clear()` 就等于
// 在对象的成员函数执行期间把它 delete 掉，回调返回后 JUCE 仍会继续使用该
// FileChooser 与它的内部组件 —— 典型症状就是用户看到的
//
//     HEAP CORRUPTION DETECTED: after Normal block (#NNNN) ...
//     wrote to memory after end of heap buffer
//
// （破坏往往发生在"关窗/退出"时才被 CRT 检测到，因此很难定位。）
//
// 正确做法：把清理丢到消息循环的下一次迭代。这里用 SafePointer 保证"清理时
// 宿主组件可能已经被销毁"（用户直接退出程序）也不会踩空指针；
// 容器地址只在 owner 仍存活时才被解引用，所以捕获裸指针是安全的。
template <typename OwnerType>
void ClearChoosersLater (OwnerType* owner,
                         std::vector<std::unique_ptr<juce::FileChooser>>& choosers)
{
    // target 存的是**指针值**（不是引用）：即使 owner 之后被销毁，
    // 这个捕获本身也不会变成悬垂引用；是否解引用由 SafePointer 把关。
    auto* target = &choosers;
    juce::MessageManager::callAsync (
        [safe = juce::Component::SafePointer<OwnerType> (owner), target]() mutable
        {
            if (safe.getComponent() != nullptr)
                target->clear();
        });
}

} // namespace august
