#pragma once

#include <JuceHeader.h>
#include "DroppedFileKinds.h"

namespace august {

class FileBrowserContent;   // 内容组件定义在 .cpp（只被本窗口使用）
class AudioFilePreview;     // 第 71 轮：文件试听（AudioEngine 持有，窗口只借用）

//==============================================================================
// 文件管理器窗口（第 22 轮，用户要求）：
//   ① 浏览磁盘目录（目录 / 音频文件 / .vst3 插件包）；
//   ② **把音频文件拖到时间线的音频轨**上 = 在该位置生成音频片段；
//   ③ **把 .vst3 拖到节点图窗口**里 = 就地新建插件节点并加载该插件；
//   ④ 双击音频文件 = 兜底导入（拖不动时也能用）。
//
// 拖出用的是 `performExternalDragDropOfFiles`（外部文件拖放），因此：
//   · 跨顶层窗口有效（独立窗口 -> 主窗口时间线）；
//   · **从 Windows 资源管理器往应用里拖**也走同一条路，天然一起支持。
//
// 不做的事（刻意）：
//   · 不提供删除/重命名/新建 —— 这是 DAW，不是文件管理器，
//     破坏性文件操作留给系统资源管理器（避免误删用户的素材）。
class FileBrowserWindow final : public juce::DocumentWindow
{
public:
    FileBrowserWindow (std::function<void()> on_closed);
    ~FileBrowserWindow() override;

    void closeButtonPressed() override;

    // 双击音频文件的兜底导入（MainComponent 注入：放到第一条音频轨的播放头处）。
    std::function<void (const juce::File&)> OnImportAudioFile;

    // 第 58 轮：插件库里**双击插件** -> 交给主窗口加到当前轨的节点图。
    std::function<void (const juce::String& plugin_path, const juce::String& plugin_name)>
        OnPluginChosen;

    // 第 71 轮（用户："给文件加上搜索和试听功能（点击一个文件自动播放）"）：
    // 把 AudioEngine 的试听通道借给本窗口（点音频文件就播）。
    // ⚠️ 生命周期：MainComponent 的 `_file_browser_window` 声明在 `_audio_engine` **之后**，
    // 析构顺序是窗口先、引擎后，所以这个裸指针在窗口活着的时候一直有效。
    void SetPreviewPlayer (AudioFilePreview* preview);

    juce::File GetCurrentDirectory() const noexcept { return _current_dir; }
    juce::File GetCurrentFolder() const noexcept { return _current_dir; }
    // 第 175 轮：每个工程记住文件浏览器当前目录（切工程时恢复）。
    void RestoreDirectoryState (const juce::File& dir);
    void DebugNavigateTo (const juce::File& dir) { RestoreDirectoryState (dir); }
    std::function<void (const juce::File&)> OnDirectoryChanged;

    // 第 170 轮探针：路径输入 + 试听通道。
    void DebugSetPathText (const juce::String& text);
    juce::String DebugGetPathText() const;
    void DebugCommitTypedPath();
    bool DebugHasPreviewPlayer() const noexcept;
    // 第 171 轮探针：插件库分类栏折叠 / 宽度。
    bool DebugIsCategoryCollapsed() const;
    void DebugSetCategoryCollapsed (bool collapsed);
    int DebugGetCategoryWidth() const;
    int DebugGetListWidth() const;

    // 第 169 轮：标签页化后把「文件浏览器」和「插件库」拆成两个独立标签页，
    // 各自的窗口实例固定成一种模式，不再在窗口里来回切换。
    void SetDedicatedMode (bool plugins);

private:
    friend class FileBrowserContent;

    // 切换目录（含非法/不存在时的回退），并刷新列表与标题。
    void SetCurrentDirectory (const juce::File& dir);
    void RefreshTitle();

    std::function<void()> _on_closed;
    juce::File _current_dir;
    FileBrowserContent* _content = nullptr;   // 生命周期由 setContentOwned 持有

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FileBrowserWindow)
};

} // namespace august
