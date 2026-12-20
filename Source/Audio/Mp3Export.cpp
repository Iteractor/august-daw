#include "Mp3Export.h"
#include "AppSettings.h"

namespace august {

namespace {

#if JUCE_WINDOWS
constexpr const char* kLameExeName = "lame.exe";
#else
constexpr const char* kLameExeName = "lame";
#endif

bool IsUsableLameFile (const juce::File& f)
{
    if (! f.existsAsFile())
        return false;
#if JUCE_WINDOWS
    return f.hasFileExtension ("exe");
#else
    return true;
#endif
}

} // namespace

//==============================================================================
juce::File FindLameExecutable()
{
    // ① 设置里记住的路径（用户手动选过一次）。
    const auto saved = GetMp3LamePath().trim();
    if (saved.isNotEmpty())
    {
        const juce::File f (saved);
        if (IsUsableLameFile (f))
            return f;
    }

    // ② 程序所在目录（绿色版：把 lame.exe 放到 August.exe 旁边即可）。
    const auto exe_dir = juce::File::getSpecialLocation (juce::File::currentExecutableFile)
                             .getParentDirectory();
    if (auto beside = exe_dir.getChildFile (kLameExeName); IsUsableLameFile (beside))
        return beside;

    // ③ 系统 PATH 里的各个目录。
    const auto path_value = juce::SystemStats::getEnvironmentVariable ("PATH", {});
#if JUCE_WINDOWS
    const auto separator = juce::String (";");
#else
    const auto separator = juce::String (":");
#endif
    for (const auto& raw_dir : juce::StringArray::fromTokens (path_value, separator, "\""))
    {
        const auto dir = raw_dir.trim().unquoted();
        if (dir.isEmpty())
            continue;
        if (auto candidate = juce::File (dir).getChildFile (kLameExeName);
            IsUsableLameFile (candidate))
            return candidate;
    }

    return {};
}

//==============================================================================
juce::String Mp3QualityOptionLabel (int option_index)
{
    const int idx = juce::jlimit (0, 23, option_index);
    if (idx <= 9)
    {
        juce::String label = "VBR " + juce::String (idx);
        if (idx == 0)
            label += juce::String (u8"（最佳）");
        else if (idx == 9)
            label += juce::String (u8"（最小体积）");
        return label;
    }

    static const int kCbrRates[] = { 32, 40, 48, 56, 64, 80, 96, 112,
                                     128, 160, 192, 224, 256, 320 };
    const int rate = kCbrRates[juce::jlimit (0, 13, idx - 10)];
    return "CBR " + juce::String (rate) + " kbps";
}

} // namespace august
