#pragma once

#include <JuceHeader.h>

namespace august {

//==============================================================================
// 运行日志 + 崩溃处理。
// 日志：用户数据目录 August/log-*.log，记录关键操作（保存/加载/插件/导出/设备等）；
// 崩溃：SEH 异常 / std::terminate / 内存不足 时把崩溃信息写入日志并弹窗提示。
class AppLog
{
public:
    // 启动时调用一次：创建日志文件、挂载到 juce::Logger、安装崩溃处理器。
    static void Init();

    // 日志文件完整路径（未初始化时为空）。
    static juce::String GetLogFilePath();

    // 写一行日志（带时间戳；未初始化时输出到调试台）。
    static void Log (const juce::String& message);

    // 调试堆校验检查点（只在 _DEBUG 下有效，Release 下是空操作）。
    //
    // 为什么需要它：CRT 调试堆只会在"下一次堆操作"时才报告"某个块被写坏了"——
    // 那时真正越界的代码早已返回，崩溃栈毫无价值（用户遇到的 0xC0000374 /
    // HEAP CORRUPTION 就是这样）。在启动流程的关键步骤之间插入检查点，就能把
    // "堆第一次变坏"锁定到**某一步之内**，而不必靠猜。
    // 返回 true = 堆完好；false = 已损坏（日志里会标 [堆损坏]）。
    static bool CheckHeap (const char* tag);

    // 崩溃时的"紧急保存"钩子（第 27 轮）。
    //
    // 为什么用钩子而不是直接在这里写工程：AppLog 不该知道 ProjectModel 的存在。
    // MainComponent 启动时注册一个"把当前工程写进恢复文件"的回调，
    // 崩溃处理器在弹窗前先调它一次 —— 用户即使崩了也最多丢几秒的工作。
    //
    // 回调里可能再次踩到坏内存（崩溃常常正是堆损坏造成的），所以调用点会用
    // SEH 包一层：保存失败只是少一次兜底，绝不能让"保存"本身再崩一次。
    // 返回 true = 已成功写出恢复文件。
    static void SetEmergencySaveHandler (std::function<bool()> handler);
};

} // namespace august
