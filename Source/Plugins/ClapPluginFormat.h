#pragma once

#include <JuceHeader.h>

namespace august {

//==============================================================================
// CLAP 插件格式（Windows / x64）。
// JUCE 8 官方不宿主 CLAP，这里按 CLAP 1.x 的 C ABI 实现一个 JUCE 的
// AudioPluginFormat + AudioPluginInstance 适配层。它把 CLAP 的音频端口、音符端口、
// 参数、状态（保存/读取）、延迟、尾音和原生 GUI 接到项目原有的插件宿主接口上，
// 因此扫描、插件库、通用节点、端口自动识别、自动化、预设和界面都能直接使用。
// CLAP 头文件是 MIT 许可，放在 third_party/clap/（见该目录 LICENSE）。
//==============================================================================
class ClapPluginFormat final : public juce::AudioPluginFormat
{
public:
    ClapPluginFormat() = default;
    ~ClapPluginFormat() override = default;

    static juce::String getFormatName() { return "CLAP"; }
    juce::String getName() const override { return getFormatName(); }
    bool canScanForPlugins() const override { return true; }
    bool isTrivialToScan() const override { return false; }

    void findAllTypesForFile (juce::OwnedArray<juce::PluginDescription>& results,
                              const juce::String& fileOrIdentifier) override;
    bool fileMightContainThisPluginType (const juce::String& fileOrIdentifier) override;
    juce::String getNameOfPluginFromIdentifier (const juce::String& fileOrIdentifier) override;
    bool pluginNeedsRescanning (const juce::PluginDescription&) override;
    juce::StringArray searchPathsForPlugins (const juce::FileSearchPath& directoriesToSearch,
                                             bool recursive, bool allowAsync) override;
    bool doesPluginStillExist (const juce::PluginDescription&) override;
    juce::FileSearchPath getDefaultLocationsToSearch() override;

private:
    void createPluginInstance (const juce::PluginDescription&, double initialSampleRate,
                               int initialBufferSize, PluginCreationCallback) override;
    bool requiresUnblockedMessageThreadDuringCreation (const juce::PluginDescription&) const override
    {
        // 宿主在消息线程同步实例化；返回 true 会被 JUCE 拒绝同步创建。
        return false;
    }

    static void recursiveFileSearch (juce::StringArray& results, const juce::File& directory,
                                     bool recursive);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ClapPluginFormat)
};

} // namespace august
