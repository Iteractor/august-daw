#include "MixLog.h"

namespace august {

juce::FileLogger* MixLog::s_logger = nullptr;

juce::FileLogger* MixLog::GetLogger()
{
    // 第 25 轮（并发修复）：懒初始化必须加锁。
    //
    // 旧实现没有任何同步：
    //   if (s_logger == nullptr) { s_logger = new FileLogger (...); 若不可写就 delete ... }
    // 音频线程（图/插件崩溃时写日志）与消息线程可能**同时**走到这里 →
    //   ① 两个线程各自 new 一个 FileLogger（juce::FileLogger 的构造函数里还会做
    //      `trimFileSize`：读旧日志、建临时文件、替换原文件 —— 两个线程同时改写
    //      同一个文件）；
    //   ② `delete s_logger` 把**另一个线程正在用**的对象删掉，调用方接着
    //      `logMessage()` 就是在已释放对象上锁/写堆 = HEAP CORRUPTION。
    // 用一把静态锁把"检查 + 创建 + 发布"变成原子的。
    static juce::CriticalSection logger_lock;
    const juce::ScopedLock lock (logger_lock);

    if (s_logger == nullptr)
    {
        // 工作目录下的 mix_engine.log（工程目录）。
        const juce::File log_file = juce::File::getCurrentWorkingDirectory().getChildFile ("mix_engine.log");
        auto* logger = new juce::FileLogger (log_file, "=== August Mix Engine ===");
        if (! logger->getLogFile().hasWriteAccess())
        {
            delete logger;
            logger = nullptr;
        }
        s_logger = logger;   // 失败时写回 nullptr，下次调用可以重试
    }
    return s_logger;
}

void MixLog::Log (const juce::String& message)
{
    auto* logger = GetLogger();
    if (logger != nullptr)
        logger->logMessage (message);
}

} // namespace august
