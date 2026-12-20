#include "PluginDragHint.h"

namespace august {

namespace {

juce::CriticalSection& HintLock()
{
    static juce::CriticalSection lock;
    return lock;
}

juce::String& HintPath()
{
    static juce::String path;
    return path;
}

juce::String& HintName()
{
    static juce::String name;
    return name;
}

juce::uint32& HintMillis()
{
    static juce::uint32 stamp = 0;
    return stamp;
}

// 拖拽最长也就几秒；超过这个时间还留着说明是"上次没落到任何地方"，
// 不能让它污染下一次从资源管理器拖同一个包。
constexpr juce::uint32 kHintLifetimeMs = 30000;

juce::String NormalisePath (const juce::String& path)
{
    // 资源管理器可能给出包**内部**的路径（.../xxx.vst3/Contents/...），
    // 统一截到 .vst3 为止，和 filesDropped 里的处理保持一致。
    const int bundle_index = path.indexOfIgnoreCase (".vst3");
    auto result = bundle_index >= 0 ? path.substring (0, bundle_index + 5) : path;
    return result.replaceCharacter ('\\', '/').toLowerCase();
}

} // namespace

void PluginDragHint::Begin (const juce::String& path, const juce::String& plugin_name)
{
    const juce::ScopedLock lock (HintLock());
    HintPath() = NormalisePath (path);
    HintName() = plugin_name;
    HintMillis() = juce::Time::getMillisecondCounter();
}

juce::String PluginDragHint::Take (const juce::String& path)
{
    const juce::ScopedLock lock (HintLock());

    if (HintMillis() == 0 || juce::Time::getMillisecondCounter() - HintMillis() > kHintLifetimeMs)
    {
        HintPath() = {};
        HintName() = {};
        HintMillis() = 0;
        return {};
    }

    if (HintName().isEmpty() || NormalisePath (path) != HintPath())
        return {};

    auto name = HintName();
    HintPath() = {};       // 一次性：同一次拖拽里的其余文件不再复用
    HintName() = {};
    HintMillis() = 0;
    return name;
}

void PluginDragHint::Clear()
{
    const juce::ScopedLock lock (HintLock());
    HintPath() = {};
    HintName() = {};
    HintMillis() = 0;
}

} // namespace august
