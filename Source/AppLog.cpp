#include "AppLog.h"

#include <windows.h>
#include <dbghelp.h>
#include <exception>
#include <cstdlib>
#include <ctime>
// 第 27 轮：栈回溯用裸字符缓冲（见 FormatBacktrace 的说明），需要这几样。
#include <cstdio>
#include <cstring>

#pragma comment (lib, "dbghelp.lib")

#if defined(_DEBUG) || defined(DEBUG)
 #include <crtdbg.h>
 #define AUGUST_HAS_CRT_DEBUG_HEAP 1
#endif

namespace august {

namespace {

std::unique_ptr<juce::FileLogger> s_file_logger;
juce::String s_log_file_path;

// 崩溃时的紧急保存回调（由 MainComponent 注册，见 AppLog::SetEmergencySaveHandler）。
std::function<bool()> s_emergency_save;
// 防重入：崩溃处理器自己再崩（常见于堆损坏）时不允许递归进来。
volatile LONG s_crash_depth = 0;

// 自己走一遍调用栈，每一帧都打印"模块 + 偏移"（第 27 轮）。
//
// 为什么不直接用 juce::SystemStats::getStackBacktrace()：它依赖 DbgHelp
// （SymInitialize / SymFromAddr），**找不到 PDB 时一帧都不打印**（返回空串），
// 而崩溃现场恰恰最需要能用的线索。这里只用 RtlCaptureStackBackTrace +
// GetModuleHandleExA，不依赖任何符号文件；输出的 "August.exe + 0xNNNNN"
// 可以直接拿去对 link /MAP 生成的 .map 查出函数名
// （工程里已备好 build/resolve.py，用法：python resolve.py August.map 10fc2b）。
//
// 为什么写成 char 缓冲区而不是返回 juce::String：调用它的地方要用 __try 兜住
// （栈损坏时走栈本身也可能出错），而 MSVC 不允许在"需要对象展开"的函数里用
// __try（error C2712）—— 只要函数里有 juce::String 这样的局部对象就过不了编译。
// 往调用方的缓冲区里写裸字符，就没有任何对象需要展开。
void FormatBacktrace (char* out, int out_size) noexcept
{
    if (out == nullptr || out_size <= 0)
        return;

    out[0] = 0;
    int written = 0;

    void* frames[64] = {};
    const USHORT count = ::RtlCaptureStackBackTrace (0, (DWORD) 64, frames, nullptr);

    for (USHORT i = 0; i < count; ++i)
    {
        char line[320] = {};
        HMODULE module = nullptr;
        if (::GetModuleHandleExA (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                      | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  (LPCSTR) frames[i], &module)
            && module != nullptr)
        {
            char path[MAX_PATH] = {};
            ::GetModuleFileNameA (module, path, MAX_PATH);
            const char* name = std::strrchr (path, '\\');
            name = name != nullptr ? name + 1 : path;
            ::sprintf_s (line, sizeof (line), "%2u: %p  [%s + 0x%llx]\n", (unsigned) i,
                         frames[i], name,
                         (unsigned long long) ((uintptr_t) frames[i] - (uintptr_t) module));
        }
        else
        {
            ::sprintf_s (line, sizeof (line), "%2u: %p\n", (unsigned) i, frames[i]);
        }

        const int len = (int) std::strlen (line);
        if (written + len >= out_size - 1)
            break;
        std::memcpy (out + written, line, (size_t) len);
        written += len;
        out[written] = 0;
    }
}

// 在崩溃处理器里尝试"最后保存一次工程"。
//
// 崩溃常常正是堆损坏引起的，序列化本身可能再踩一次 —— 所以用 SEH 兜住：
// 保存失败只是少一层保险，绝不能让"兜底"再崩一次进程。
//
// 为什么拆成这个小函数：MSVC 不允许在"需要对象展开"的函数里用 __try
// （error C2712）。所以真正的 __try 必须放在一个**不含任何带析构局部对象**的
// 小函数里，调用方再拿返回值去做日志/字符串拼接。
int RunEmergencySaveNoUnwind()
{
    __try
    {
        return s_emergency_save() ? 1 : 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 2;
    }
}

// 同理：栈回溯也可能在栈已损坏时出错，同样用"无析构局部对象"的小函数兜住。
// 通过 char 缓冲区回传，避免在本函数里创建任何 juce::String。
int CaptureBacktraceNoUnwind (char* out, int out_size)
{
    __try
    {
        FormatBacktrace (out, out_size);
        return 1;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}

void RunEmergencySave()
{
    if (s_emergency_save == nullptr)
        return;

    const int result = RunEmergencySaveNoUnwind();   // 0=失败  1=成功  2=处理器内部又崩了

    if (result == 1)
        juce::Logger::writeToLog ("emergency save: OK (recovery file written)");
    else if (result == 2)
        juce::Logger::writeToLog ("emergency save: faulted inside the handler, skipped");
    else
        juce::Logger::writeToLog ("emergency save: FAILED");
}

juce::String GetExceptionText (EXCEPTION_POINTERS* info)
{
    if (info == nullptr)
        return "unknown exception";

    const auto* record = info->ExceptionRecord;
    const auto* context = info->ContextRecord;
    if (record == nullptr)
        return "unknown exception record";

    juce::String text = "SEH exception: code=0x" + juce::String::toHexString ((int64) record->ExceptionCode)
                        + " at 0x" + juce::String::toHexString ((int64) record->ExceptionAddress);

    // 第 25 轮：把"绝对地址"换算成"模块 + 偏移"。绝对地址每次运行都不同（ASLR），
    // 而模块+偏移是稳定的 —— 拿它去对 `link /MAP` 生成的 .map 文件就能直接查出
    // 崩在哪个函数（不用调试器，也不用崩溃转储）。
    {
        HMODULE module = nullptr;
        if (::GetModuleHandleExA (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                      | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  (LPCSTR) (uintptr_t) record->ExceptionAddress, &module)
            && module != nullptr)
        {
            char path[MAX_PATH] = {};
            ::GetModuleFileNameA (module, path, MAX_PATH);
            const juce::String module_name = juce::File (juce::String (path)).getFileName();
            text += "  [" + module_name + " + 0x"
                    + juce::String::toHexString ((juce::int64) ((uintptr_t) record->ExceptionAddress
                                                                - (uintptr_t) module))
                    + "]";
        }
    }

    if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2)
    {
        text += " (access violation, "
                + juce::String ((int64) record->ExceptionInformation[0] == 0 ? "read" : "write")
                + " at 0x" + juce::String::toHexString ((int64) record->ExceptionInformation[1]) + ")";
    }

    if (context != nullptr)
    {
        text += "  rip=0x" + juce::String::toHexString ((int64) context->Rip);
        text += "  rax=0x" + juce::String::toHexString ((int64) context->Rax);
        text += "  rbx=0x" + juce::String::toHexString ((int64) context->Rbx);
        text += "  rcx=0x" + juce::String::toHexString ((int64) context->Rcx);
        text += "  rdx=0x" + juce::String::toHexString ((int64) context->Rdx);
        text += "  rsi=0x" + juce::String::toHexString ((int64) context->Rsi);
        text += "  rdi=0x" + juce::String::toHexString ((int64) context->Rdi);
        text += "  rsp=0x" + juce::String::toHexString ((int64) context->Rsp);
    }

    return text;
}

// 【第 31 轮·用户要求】崩溃转储：程序自己写 minidump，文件名 = "时间戳 + 进程号"，
// **每次崩溃都是新文件，绝不覆盖之前的**。
// （WER 系统默认的 %LOCALAPPDATA%\CrashDumps\August.exe.<pid>.dmp 在进程号复用
//   或超出 DumpCount 时会悄悄覆盖旧转储 —— 排查历史崩溃时现场就没了。）
// 只用 Win32 API + getenv + 栈缓冲，**不碰 CRT 堆 / JUCE 字符串** ——
// 崩溃现场（尤其堆损坏）里任何分配都可能二次崩溃。
static char s_last_dump_path[MAX_PATH] = {};   // 供崩溃弹窗展示（裸数组，无堆）

void WriteCrashMiniDump (EXCEPTION_POINTERS* info) noexcept
{
    const char* appdata = ::getenv ("APPDATA");
    if (appdata == nullptr || appdata[0] == 0)
        return;

    char dir[MAX_PATH] = {};
    ::snprintf (dir, sizeof (dir), "%s\\August\\crash", appdata);
    ::CreateDirectoryA (dir, nullptr);   // 已存在时失败返回，无所谓

    char stamp[20] = {};
    const std::time_t now = std::time (nullptr);
    std::tm tm_buf = {};
    ::localtime_s (&tm_buf, &now);
    ::strftime (stamp, sizeof (stamp), "%Y%m%d-%H%M%S", &tm_buf);

    char path[MAX_PATH] = {};
    ::snprintf (path, sizeof (path), "%s\\august-crash-%s-%lu.dmp",
                dir, stamp, (unsigned long) ::GetCurrentProcessId());

    HANDLE file = ::CreateFileA (path, GENERIC_WRITE, 0, nullptr,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;

    MINIDUMP_EXCEPTION_INFORMATION exception_info;
    exception_info.ThreadId = ::GetCurrentThreadId();
    exception_info.ExceptionPointers = info;
    exception_info.ClientPointers = FALSE;

    // MiniDumpNormal：线程栈 + 模块列表，体积小、崩溃现场最安全。
    // 需要更深的堆信息时再手动升级为 MiniDumpWithDataSegs（体积大几个量级）。
    const BOOL ok = ::MiniDumpWriteDump (::GetCurrentProcess(), ::GetCurrentProcessId(),
                                         file, MiniDumpNormal,
                                         info != nullptr ? &exception_info : nullptr,
                                         nullptr, nullptr);
    ::CloseHandle (file);

    if (ok)
        ::snprintf (s_last_dump_path, sizeof (s_last_dump_path), "%s", path);
}

void WriteCrashInfo (const juce::String& details, EXCEPTION_POINTERS* info = nullptr)
{
    // 防重入：如果写崩溃信息的过程中又崩了（堆损坏时很常见），直接放弃，
    // 否则会无限递归把栈耗光，连一行日志都留不下。
    if (::InterlockedIncrement (&s_crash_depth) > 1)
        return;

    // ① 必须先落盘的、最便宜的信息：异常码 + 模块偏移 + 寄存器。
    juce::Logger::writeToLog ("================== CRASH ==================");
    juce::Logger::writeToLog (details);
    juce::Logger::outputDebugString (details);

    // ② 调用栈（自己走栈，不依赖 PDB；每一帧都是 "模块 + 偏移"，
    //    可直接用 build/resolve.py + August.map 翻成函数名）。
    {
        char buf[8192] = {};
        const bool ok = CaptureBacktraceNoUnwind (buf, (int) sizeof (buf)) == 1;
        if (ok && buf[0] != 0)
        {
            juce::Logger::writeToLog (juce::String ("--- stack trace (module + offset) ---\n")
                                      + juce::String (buf));
            juce::Logger::outputDebugString (juce::String (buf));
        }
        else
        {
            juce::Logger::writeToLog ("(stack trace unavailable)");
        }
    }

    // ②b 【第 31 轮】minidump：文件名带时间戳+进程号，每次崩溃独立成档，
    //     不覆盖之前的（路径同时写进日志与弹窗）。
    WriteCrashMiniDump (info);

    // ③ 紧急保存：让用户即使崩了也不丢工程（最多丢几秒的编辑）。
    RunEmergencySave();

    // ④ 崩溃弹窗：给出日志路径、dump 路径与恢复文件位置，便于定位与找回工作。
    const juce::String path = AppLog::GetLogFilePath();
    const juce::String dump = s_last_dump_path[0] != 0
                                  ? "\n\nMinidump written to:\n" + juce::String (s_last_dump_path)
                                  : juce::String();
    const juce::String message = "August has crashed.\n\n" + details
                                 + dump
                                 + (path.isNotEmpty() ? "\n\nDetails written to:\n" + path : juce::String());
    MessageBoxA (nullptr, message.toRawUTF8(), "August Crash", MB_ICONERROR | MB_OK);
}

LONG WINAPI SehExceptionFilter (EXCEPTION_POINTERS* info)
{
    WriteCrashInfo (GetExceptionText (info), info);   // 异常指针传给 minidump
    return EXCEPTION_CONTINUE_SEARCH;
}

void TerminateHandler()
{
    juce::String what = "unknown";
    if (std::current_exception() != nullptr)
    {
        try
        {
            std::rethrow_exception (std::current_exception());
        }
        catch (const std::exception& e)
        {
            what = e.what();
        }
        catch (...)
        {
        }
    }

    WriteCrashInfo ("std::terminate called: " + what);
    std::abort();
}

void NewHandler()
{
    WriteCrashInfo ("out of memory (std::bad_alloc)");
    std::abort();
}

} // namespace

//==============================================================================
void AppLog::Init()
{
    if (s_file_logger != nullptr)
        return;

    // 日志写到系统日志目录 August/log-*.log。
    s_file_logger.reset (juce::FileLogger::createDateStampedLogger (
        "August", "log", ".log", "August log started"));
    if (s_file_logger != nullptr)
    {
        juce::Logger::setCurrentLogger (s_file_logger.get());
        s_log_file_path = s_file_logger->getLogFile().getFullPathName();
        juce::Logger::writeToLog ("August started");
    }

    SetUnhandledExceptionFilter (SehExceptionFilter);
    std::set_terminate (TerminateHandler);
    std::set_new_handler (NewHandler);
}

juce::String AppLog::GetLogFilePath()
{
    return s_log_file_path;
}

void AppLog::Log (const juce::String& message)
{
    juce::Logger::writeToLog (message);
}

void AppLog::SetEmergencySaveHandler (std::function<bool()> handler)
{
    s_emergency_save = std::move (handler);
}

bool AppLog::CheckHeap (const char* tag)
{
#if AUGUST_HAS_CRT_DEBUG_HEAP
    // _CrtCheckMemory() 逐个校验调试堆里的每个块（含块尾的 0xFD 哨兵）。
    // 它很慢（毫秒级），所以只用在启动/关闭这种一次性路径上，绝不在音频线程里调。
    const bool ok = _CrtCheckMemory() != FALSE;
    // tag == nullptr = 静默模式：完好时不写日志（给高频的周期性检查用），
    // 只在堆已经坏掉时记录——那正是我们要抓的时刻。
    if (ok && tag == nullptr)
        return true;
    juce::Logger::writeToLog ((ok ? juce::String ("heap ok  : ")
                                 : juce::String ("[堆损坏] heap BAD : "))
                              + juce::String (tag != nullptr ? tag : "(periodic)"));
    return ok;
#else
    ignoreUnused (tag);
    return true;
#endif
}

} // namespace august
