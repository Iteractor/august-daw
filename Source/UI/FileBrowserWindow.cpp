#include "FileBrowserWindow.h"
#include "Theme.h"
#include "SpaceKeyHandler.h"
#include "Audio/AudioFilePreview.h"
#include "Plugins/PluginDragHint.h"   // 拖拽带上插件名
#include "FileSearch.h"      // 递归搜索的纯函数实现   // 点音频文件试听
#include "ManualButton.h"               // 右上角「书」按钮
#include "Plugins/PluginLibrary.h"   // 插件库（扫描 + 分类）
#include "AppLog.h"
#include "AppSettings.h"   // 插件库分类栏折叠状态

#include <algorithm>

namespace august {
static juce::Colour kSelectedColour() { return august::ui::Theme::Current().selection; }
static juce::Colour kDimTextColour() { return august::ui::Theme::Current().dim_text; }
static juce::Colour kTextColour() { return august::ui::Theme::Current().text; }
static juce::Colour kRowLight() { return august::ui::Theme::Current().lane_b; }
static juce::Colour kRowDark() { return august::ui::Theme::Current().lane_a; }

namespace {






const juce::Colour kFolderColour { 0xffd8b04a };
const juce::Colour kAudioColour { 0xff5fd08a };
const juce::Colour kPluginColour { 0xffff8a3d };

// 收藏态的颜色走主题"警告/注意"槽位 —— 以前是另一个写死的金色，
// 和全局状态色不是同一套。
static juce::Colour kStarColour() { return august::ui::Theme::Current().warning; }

// 设置文件（收藏夹 + 上次所在目录）。
// 放在 %APPDATA%/August/August.settings（Windows）/ ~/Library/...（macOS）。
// 为什么用 PropertiesFile 而不是自己拼文件：JUCE 已经处理了原子写、
// 路径差异与 XML 转义，一个"收藏夹"不值得自己造一套。
constexpr const char* kKeyBookmarks = "fileBrowser.bookmarks";
constexpr const char* kKeyLastDir = "fileBrowser.lastDir";

std::unique_ptr<juce::PropertiesFile> OpenSettings()
{
    juce::PropertiesFile::Options options;
    options.applicationName = "August";
    options.filenameSuffix = "settings";
    options.folderName = "August";
    options.osxLibrarySubFolder = "Application Support";
    options.storageFormat = juce::PropertiesFile::storeAsXML;
    return std::make_unique<juce::PropertiesFile> (options);
}

// 列表项（层序：目录 -> 音频/插件/其它文件）。
struct FileBrowserEntry
{
    juce::File file;
    bool is_parent = false;    // ".."（回到上级目录）
    bool is_dir = false;       // 可进入的目录
    bool is_plugin = false;    // .vst3 包（Windows 上是目录，视作"文件"拖出）
    bool is_audio = false;

    // 递归搜索的结果行显示"相对当前目录"的路径（否则满屏同名文件分不清）。
    juce::String relative_path;

    // **插件库模式**下的补充信息（文件模式下一律为空）。
    // 用 plugin_group 非空来判断"这是插件库的一行"。
    juce::String plugin_display_name;   // 插件真实名字（一个包常含多个类型，不能只显示文件名）
    juce::String plugin_vendor;
    juce::String plugin_group;      // 乐器 / 效果
    juce::String plugin_subgroup;   // Synth / Reverb / …
    // 插件库里那一行的大小（`.vst3` 在 Windows 上是目录，
    // `File::getSize()` 恒为 0 —— 之前整列都显示 "0 bytes"）。
    juce::int64 plugin_bytes = 0;

    bool IsLibraryRow() const noexcept { return plugin_group.isNotEmpty(); }
};

// 可拖出的项：音频文件 + .vst3 包（判据与时间线/节点图完全一致）。
bool CanDragOut (const FileBrowserEntry& entry)
{
    if (entry.is_parent)
        return false;
    const auto path = entry.file.getFullPathName();
    return entry.is_audio || entry.is_plugin || path.endsWithIgnoreCase (".sf2")
           || (! entry.file.isDirectory() && IsAudioFilePath (path));
}

// 修改时间（相对表述，比裸时间戳更容易扫）。目录不显示时间。
juce::String DescribeModified (const juce::File& file)
{
    const auto modified = file.getLastModificationTime();
    if (modified == juce::Time()) return {};
    const auto age_days = (juce::Time::getCurrentTime() - modified).inDays();
    if (age_days <= 0) return juce::String (u8"今天");
    if (age_days == 1) return juce::String (u8"昨天");
    if (age_days < 30) return juce::String ((int) age_days) + juce::String (u8" 天前");
    return modified.formatted ("%Y-%m-%d");
}

// （C19）：路径标签本身不吃"点击回上级"的语义，挂一个 MouseListener
// 把单击转成一个回调（Label 默认拦截鼠标，见 JUCE Label 构造器）。
class ClickablePathListener final : public juce::MouseListener
{
public:
    explicit ClickablePathListener (std::function<void()> on_click)
        : _on_click (std::move (on_click)) {}

    void mouseUp (const juce::MouseEvent& event) override
    {
        if (event.getNumberOfClicks() == 1 && _on_click)
            _on_click();
    }

private:
    std::function<void()> _on_click;
};

} // namespace

class FileBrowserContent;

//==============================================================================
// 列表行：自绘 + 自己处理鼠标。
// 为什么不用 ListBox 自带的行绘制：ListBox 的默认行不是组件，鼠标事件由 ListBox
// 统一处理，拿不到"开始拖拽"的时机；而外部文件拖放必须在 drag 里调用
// performExternalDragDropOfFiles。用 refreshComponentForRow 换成本组件即可。
// 副作用：行被本组件接管后，ListBox 自己也收不到鼠标事件了，多选（Ctrl/Shift 点击）
// 必须由本组件转发给 ListBox::selectRowsBasedOnModifierKeys —— 这样修饰键语义
// 仍由 JUCE 决定，不会和各平台习惯打架。
class FileRowComponent final : public juce::Component
{
public:
    FileRowComponent (FileBrowserContent& content, int row);

    void SetRow (int row, bool selected) { _row = row; _selected = selected; repaint(); }

    void paint (juce::Graphics& g) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent& event) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;

private:
    const FileBrowserEntry* GetEntry() const;

    FileBrowserContent& _content;
    int _row = -1;
    bool _selected = false;
    bool _drag_started = false;
};

//==============================================================================
// 内容组件：快速位置 / 收藏 / 上级 / 筛选 / 路径 / 列表 / 提示。
//==============================================================================
// 插件扫描线程。
// 刻意**不引用 FileBrowserContent 类型** —— 只吃"目录列表 + 两个回调"，
// 回调里由调用方用 SafePointer 兜住"扫描期间窗口被关掉"的情况。
// 这样线程类可以放在内容组件定义之前，避免 unique_ptr 需要完整类型的老问题。
//==============================================================================
class PluginScanThread final : public juce::Thread
{
public:
    using DoneFn = std::function<void (august::PluginScanResult)>;
    using ProgressFn = std::function<bool (int done, int total, const juce::String& cur)>;

    PluginScanThread (std::vector<juce::File> dirs, DoneFn on_done, ProgressFn on_progress)
        : juce::Thread ("August plugin scan"),
          _dirs (std::move (dirs)), _on_done (std::move (on_done)),
          _on_progress (std::move (on_progress))
    {
    }

    void run() override
    {
        auto result = august::ScanAllPlugins (
            _dirs, [this] (int done, int total, const juce::String& cur) -> bool
            {
                if (threadShouldExit())
                    return false;   // 用户取消/窗口关闭
                return _on_progress ? _on_progress (done, total, cur) : true;
            });

        if (threadShouldExit())
            return;
        if (_on_done)
            _on_done (std::move (result));
    }

private:
    std::vector<juce::File> _dirs;
    DoneFn _on_done;
    ProgressFn _on_progress;
};

//==============================================================================
// （用户："给文件加上搜索…"）：**递归搜索**线程。
// 只在勾了「含子目录」且关键词 ≥2 字时启动：当前目录 + 子目录（深度上限 8、
// 结果上限 600）。不这么做的话，一个"鼓"可能散落在十几个素材子目录里，
// 靠逐层点进去找不现实。
// 刻意不引用 FileBrowserContent：回调放消息线程前由调用方用 SafePointer 兜住。
class FileSearchThread final : public juce::Thread
{
public:
    using DoneFn = std::function<void (std::vector<juce::File>, bool truncated)>;

    FileSearchThread (juce::File root, juce::String needle, FileSearchOptions options, DoneFn on_done)
        : juce::Thread ("August file search"),
          _root (std::move (root)), _needle (std::move (needle)),
          _options (std::move (options)), _on_done (std::move (on_done))
    {
    }
    void run() override
    {
        // 真正的遍历逻辑抽到 `FileSearch.cpp`（纯函数，可 headless 测）。
        auto result = august::SearchFiles (_root, _needle, _options,
                                           [this] { return threadShouldExit(); });

        if (threadShouldExit())
            return;
        if (_on_done)
            _on_done (std::move (result.hits), result.truncated);
    }

private:
    juce::File _root;
    juce::String _needle;
    FileSearchOptions _options;    // 默认：深度 8 层 / 结果 600 条 / 不进 .vst3 包
    DoneFn _on_done;
};

//==============================================================================
class FileBrowserContent final : public juce::Component,
                                 private juce::ListBoxModel,
                                 private juce::Timer
{
public:
    explicit FileBrowserContent (FileBrowserWindow& owner);
    ~FileBrowserContent() override;

    void resized() override;
    bool keyPressed (const juce::KeyPress& key) override;
    void Refresh();
    void OpenEntry (int row);
    // （用户："在文件浏览器或者插件库右键要可以打开系统文件管理器"）。
    void ShowEntryContextMenu (int row);
    void ShowHint (const juce::String& text);
    // 按工程恢复目录（和用户自己点进去走同一条 SetDirectory 路径）。
    void NavigateToDirectoryExternal (const juce::File& dir) { SetDirectory (dir); }

    //==========================================================================
    // （用户："给文件加上搜索和试听功能（点击一个文件自动播放）"）
    //==========================================================================
    // 试听由 AudioEngine 提供（混进主输出）；空指针 = 没有音频引擎（测试/宿主死亡）。
    void SetPreviewPlayer (AudioFilePreview* preview) noexcept { _preview = preview; }
    // 窗口关闭 / 切工程：停试听、停搜索（否则隐藏的窗口还在响、还在扫盘）。
    void StopPreview();
    // 单击某一行：音频文件 = 开始/停止试听；其它类型什么都不做（不抢双击/拖拽）。
    void PreviewEntryOnClick (int row);
    // 异步解码完成（消息线程）。
    void OnPreviewLoaded (const juce::File& file, bool ok, const juce::String& error);
    bool IsPreviewingFile (const juce::File& file) const;
    double GetPreviewProgress() const;      // 0..1，供行内进度条
    void RepaintPreviewRow();               // 只重画"正在试听"那一行

    // 路径栏可直接输入（回车跳转；文件/目录都认）。
    void CommitTypedPath();
    void RestorePathText();
    void DebugSetPathText (const juce::String& text) { _path_editor.setText (text, juce::dontSendNotification); }
    juce::String DebugGetPathText() const { return _path_editor.getText(); }
    void DebugCommitTypedPath() { CommitTypedPath(); }
    bool DebugHasPreviewPlayer() const noexcept { return _preview != nullptr; }

    // 探针：分类栏折叠 / 宽度。
    bool DebugIsCategoryCollapsed() const noexcept { return _category_collapsed; }
    void DebugSetCategoryCollapsed (bool collapsed) { SetCategoryCollapsed (collapsed, false); }
    int DebugGetCategoryWidth() const noexcept
    {
        return _category_list.isVisible() ? _category_list.getWidth() : 0;
    }
    int DebugGetListWidth() const noexcept { return _list.getWidth(); }

    // 递归搜索（勾了「含子目录」时生效）。
    void StartSearch (const juce::String& needle);
    void CancelSearch();
    void OnSearchFinished (const juce::File& root, const juce::String& needle,
                           std::vector<juce::File> hits, bool truncated);
    // 取消搜索时**不阻塞**消息线程（见 CancelSearch 的注释）。
    void ReapRetiredSearches();


    const std::vector<FileBrowserEntry>& GetEntries() const noexcept { return _entries; }
    juce::ListBox& GetList() noexcept { return _list; }

    //==========================================================================
    // （用户要求："让用户可以扫描所有 VST3，并且在文件里可以按照类别列出
    // 所有插件（即使不在一个目录）"）：**插件库模式**。
    // · 一次扫描所有标准/自定义 VST3 目录，结果按类别列出（不关心它们在哪个目录）；
    // · 左侧选类别（全部 / 乐器 / 效果 + 细分），右侧是插件；
    // · 扫描在后台线程（几百个插件要几十秒），界面先显示缓存、扫完自动刷新。
    //==========================================================================
    enum class Mode { kFiles, kPlugins };

    void SetMode (Mode mode);
    void SetDedicatedMode (bool plugins);
    Mode GetMode() const noexcept { return _mode; }
    void StartPluginScan();          // 后台扫描（可重复调用）
    void ChooseAdditionalPluginDir();  // 多选文件夹加入扫描目录
    void CancelPluginScan();
    void timerCallback() override;   // 扫描期间刷新进度文字（节流，别每个插件都刷）
    void RebuildCategoryList();      // 左栏：全部 / 乐器 / 效果 + 细分
    void ApplyPluginFilter();        // 右栏：按类别 + 关键词过滤
    bool IsScanning() const noexcept { return _scan_thread != nullptr; }

    // 双击插件 -> 交给 MainComponent 加到当前轨道。
    std::function<void (const juce::String& plugin_path, const juce::String& plugin_name)>
        OnPluginChosen;

    // 左栏类别列表的数据源。做成**嵌套类**：天然能访问本组件的私有成员，
    // 不必再到处 friend，也不用担心"同一个 model 被两个 ListBox 共用"时
    // getNumRows() 分不清是谁在问。
    class CategoryModel final : public juce::ListBoxModel
    {
    public:
        explicit CategoryModel (FileBrowserContent& owner) : _owner (owner) {}

        int getNumRows() override { return _owner._category_rows.size(); }

        void paintListBoxItem (int row, juce::Graphics& g, int width, int height,
                               bool row_is_selected) override
        {
            if (row < 0 || row >= _owner._category_rows.size())
                return;
            g.setColour (row_is_selected ? kSelectedColour()
                                         : august::ui::Theme::Current().row_alt);
            g.fillRect (0, 0, width, height);

            const auto text = _owner._category_rows[row];
            const bool is_all = row == 0;
            g.setColour (is_all ? kTextColour() : kDimTextColour());
            // 分类栏收窄后字也跟着收一档，长分类名能多露几个字。
            g.setFont (august::ui::UiFontOptions (11.5f, is_all ? juce::Font::bold : juce::Font::plain));
            g.drawText (text, juce::Rectangle<int> (5, 0, width - 8, height),
                        juce::Justification::centredLeft, true);
        }

        void listBoxItemClicked (int row, const juce::MouseEvent&) override
        {
            _owner.SelectCategoryRow (row);
        }

    private:
        FileBrowserContent& _owner;
    };

    void SelectCategoryRow (int row);
    // 分类栏折叠（宽 96..116，可收起让列表占满整栏）。
    void SetCategoryCollapsed (bool collapsed, bool persist);
    void UpdateCategoryVisibility();

    // 拖动"任意一个已选中行"时要把**全部**已选中的可拖项一起拖出去
    // （与资源管理器一致）；返回空数组表示这次不该启动拖拽。
    juce::StringArray GetDraggablePaths (int fallback_row) const;

private:
    void SetDirectory (const juce::File& dir);
    void ApplyFilter();
    void LoadBookmarks();
    void RebuildPlacesMenu();
    void ToggleBookmarkOfCurrentDir();
    bool IsCurrentDirBookmarked() const;
    void UpdateBookmarkButtonState();
    void GoUp();
    // （C19）：目录历史后退/前进。
    void NavigateHistory (int delta);
    void UpdateHistoryButtons();

    int getNumRows() override;
    juce::Component* refreshComponentForRow (int row, bool is_selected,
                                             juce::Component* existing) override;
    void paintListBoxItem (int, juce::Graphics&, int, int, bool) override {}
    void returnKeyPressed (int last_row_selected) override { OpenEntry (last_row_selected); }

    FileBrowserWindow& _owner;
    juce::ListBox _list;
    juce::ComboBox _places;
    juce::TextButton _up_button { u8"↑ 上级" };
    juce::TextButton _star_button { u8"★ 收藏" };
    juce::TextEditor _filter;
    // （C19）：后退/前进按钮 + 可点击的完整路径（回上级）。
    juce::TextButton _back_button { juce::String (u8"←") };
    juce::TextButton _forward_button { juce::String (u8"→") };
    // 声明在 _path_label 之前 -> 析构晚于它，监听器不会先于被监听者失效。
    std::unique_ptr<ClickablePathListener> _path_click_listener;
    juce::Label _path_label;
    juce::TextEditor _path_editor;             // 直接输入路径
    bool _path_editing = false;
    juce::Array<juce::File> _history;
    int _history_index = -1;
    bool _navigating_history = false;
    // 右上角「书」按钮（原来底行那句常驻操作提示已改成一闪即消的状态）。
    august::ui::ManualButton _manual_button { juce::String (u8"11. 文件管理器") };
    juce::Label _hint_label;

    // ---- 插件库模式 ----
    Mode _mode = Mode::kFiles;
    bool _dedicated = false;
    juce::TextButton _mode_files_button { u8"文件" };
    juce::TextButton _mode_plugins_button { u8"插件库" };
    juce::TextButton _rescan_button { u8"重新扫描" };
    juce::TextButton _add_dir_button { juce::String (u8"添加目录…") };
    std::unique_ptr<juce::FileChooser> _dir_chooser;
    juce::Label _scan_status;
    juce::ListBox _category_list;                 // 左栏：类别
    std::unique_ptr<CategoryModel> _category_model;
    bool _category_collapsed = false;             // 分类栏折叠状态
    juce::TextButton _category_toggle { juce::String (u8"\u2039") };   // 折叠开关
    august::PluginScanResult _scan_result;        // 当前结果（缓存或扫描所得）
    juce::String _category_filter;                // 选中的一级类别（空 = 全部）
    juce::String _subgroup_filter;                // 选中的细分（空 = 不限）
    juce::StringArray _category_rows;             // 左栏内容（带前缀标记，见 Refresh）

    // 后台扫描线程：扫描期间界面照常可用（只读缓存）。
    // ⚠ 析构时必须 stopThread，否则线程还在读 this 的成员。
    std::unique_ptr<juce::Thread> _scan_thread;
    // 扫描进度（工作线程写、界面线程读 —— 用原子量，不加锁）。
    std::atomic<int> _scan_done { 0 };
    std::atomic<int> _scan_total { 0 };

    std::unique_ptr<juce::PropertiesFile> _settings;
    juce::StringArray _bookmarks;               // 收藏的绝对路径（有序）
    std::vector<FileBrowserEntry> _all_entries; // 磁盘上的全部条目
    // 插件库双击的转发函数（存成成员，生命周期与本组件一致）。
    std::function<void (const juce::String&, const juce::String&)> _plugin_chosen_forwarder;

    std::vector<FileBrowserEntry> _entries;     // 经过筛选后的可见条目

    // ---- 试听 + 递归搜索 ----
    AudioFilePreview* _preview = nullptr;
    juce::File _preview_file;                   // 正在试听的文件（画 ▶ 标记用）
    juce::TextButton _deep_search { u8"含子目录" };   // 改用按钮（按下就变绿，看得见）
    juce::TextButton _clear_search { u8"✕" };   // 一键清空关键词
    juce::String _default_hint;                 // 临时提示过期后回到这句
    double _hint_reset_ms = 0.0;                // 0 = 不需要恢复
    void UpdateClearSearchVisibility();
    std::unique_ptr<juce::Thread> _search_thread;
    // 已取消但可能还在跑的搜索线程：只发退出信号，不 join（打字时卡 2 秒是真实体感）。
    // 跑完后由 ReapRetiredSearches() 清掉 —— 只销毁 isThreadRunning()==false 的对象。
    std::vector<std::unique_ptr<juce::Thread>> _retired_search_threads;
    juce::String _search_needle;                // 当前搜索关键词（同词不重开线程）
    // 搜索进度（工作线程写、界面读；只用于显示"已扫 N 个目录"）。
    std::shared_ptr<std::atomic<int>> _search_dirs { std::make_shared<std::atomic<int>> (0) };
    std::shared_ptr<std::atomic<int>> _search_hits_seen { std::make_shared<std::atomic<int>> (0) };
    bool _filter_debounce = false;              // 输入防抖（避免每敲一个字扫一次盘）
};

//==============================================================================
FileRowComponent::FileRowComponent (FileBrowserContent& content, int row)
    : _content (content), _row (row)
{
}

const FileBrowserEntry* FileRowComponent::GetEntry() const
{
    const auto& entries = _content.GetEntries();
    if (_row < 0 || _row >= (int) entries.size())
        return nullptr;
    return &entries[(size_t) _row];
}

void FileRowComponent::mouseDown (const juce::MouseEvent& event)
{
    _drag_started = false;
    // 修饰键语义交给 ListBox：Ctrl = 切换本行，Shift = 区间选择，无修饰 = 只选本行。
    _content.GetList().selectRowsBasedOnModifierKeys (_row, event.mods, false);
}

void FileRowComponent::mouseUp (const juce::MouseEvent& event)
{
    // 拖动过（拖文件出去）就不要再当成"点击试听"。
    if (_drag_started)
    {
        _drag_started = false;
        return;
    }

    if (event.mods.isPopupMenu())
    {
        _content.ShowEntryContextMenu (_row);
        return;
    }

    // mouseUp 再转发一次：JUCE 用它收尾"Shift 拖选"的锚点语义。
    _content.GetList().selectRowsBasedOnModifierKeys (_row, event.mods, true);

    // （用户："点击一个文件自动播放"）：单击音频文件 = 试听/停止。
    // 带修饰键 / 右键不算（那些是选择与菜单语义）。
    if (! event.mods.isPopupMenu() && ! event.mods.isShiftDown()
        && ! event.mods.isCtrlDown() && ! event.mods.isCommandDown())
        _content.PreviewEntryOnClick (_row);
}

void FileRowComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (_drag_started || event.getDistanceFromDragStart() < 5)
        return;

    const auto paths = _content.GetDraggablePaths (_row);
    if (paths.isEmpty())
        return;

    _drag_started = true;

    // 外部拖放只带路径，而一个 .vst3 包里可能有几百个插件。
    // 拖拽开始时把"用户点的那个插件名"记进进程内的提示里，节点图落点再取用
    // （否则拖谁进来都变成包里第一个 = "A/B Tester x2 Mono"）。
    if (const auto* entry = GetEntry())
        if (entry->is_plugin && entry->plugin_display_name.isNotEmpty())
            august::PluginDragHint::Begin (entry->file.getFullPathName(),
                                           entry->plugin_display_name);

    // 外部文件拖放：时间线/节点图只需实现 juce::FileDragAndDropTarget，
    // 于是"从本窗口拖" 与 "从 Windows 资源管理器拖进来" 是同一条代码路径。
    juce::DragAndDropContainer::performExternalDragDropOfFiles (paths, false, this);
}

void FileRowComponent::mouseDoubleClick (const juce::MouseEvent&)
{
    // 双击 = 导入 / 进目录：先停掉单击触发的试听，别一边导入一边响。
    _content.StopPreview();
    _content.OpenEntry (_row);
}

void FileBrowserContent::ShowEntryContextMenu (int row)
{
    if (row < 0 || row >= (int) _entries.size())
        return;
    const auto entry = _entries[(size_t) row];   // PopupMenu 是异步的：值拷贝，别存 _entries 指针
    if (! entry.file.exists())
        return;

    const bool enter_folder = entry.is_parent || (entry.is_dir && ! entry.is_plugin);
    juce::PopupMenu menu;
    menu.addItem (1, enter_folder
                         ? juce::String (u8"在文件资源管理器中打开")
                         : juce::String (u8"在文件资源管理器中显示"));
    menu.addItem (2, juce::String (u8"复制路径"));

    juce::Component::SafePointer<FileBrowserContent> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [safe, entry, enter_folder] (int result)
                        {
                            if (result == 1)
                            {
                                if (enter_folder)
                                    entry.file.startAsProcess();
                                else
                                    entry.file.revealToUser();
                            }
                            else if (result == 2)
                            {
                                juce::SystemClipboard::copyTextToClipboard (
                                    entry.file.getFullPathName());
                            }
                            juce::ignoreUnused (safe);
                        });
}

void FileRowComponent::paint (juce::Graphics& g)
{
    g.fillAll (_selected ? kSelectedColour() : (_row % 2 == 0 ? kRowDark() : kRowLight()));

    const auto* entry = GetEntry();
    if (entry == nullptr)
        return;

    auto area = getLocalBounds().reduced (4, 0);

    // 正在试听的那一行 —— 左侧画 ▶（替代圆点），底部画进度条。
    const bool previewing = _content.IsPreviewingFile (entry->file);

    juce::Colour dot = kDimTextColour();
    if (entry->is_plugin)
        dot = kPluginColour;
    else if (entry->is_parent || entry->is_dir)
        dot = kFolderColour;
    else if (entry->is_audio)
        dot = kAudioColour;

    const auto dot_area = area.removeFromLeft (8).withSizeKeepingCentre (7, 7);
    if (previewing)
    {
        juce::Path triangle;
        triangle.addTriangle ((float) dot_area.getX(), (float) dot_area.getY(),
                              (float) dot_area.getX(), (float) dot_area.getBottom(),
                              (float) dot_area.getRight(), (float) dot_area.getCentreY());
        g.setColour (kAudioColour);
        g.fillPath (triangle);
    }
    else
    {
        g.setColour (dot);
        g.fillEllipse (dot_area.toFloat());
    }
    area.removeFromLeft (6);

    // ---- 插件库行 —— 名称优先 ----
    if (entry->IsLibraryRow())
    {
        // 用户："插件库窗口应该优先显示名称再是其他的"。
        // 旧实现让插件行复用文件行的"大小 / 修改时间 / VST3 / 厂商类别"四列，
        // 窄栏里名字被挤到只剩几个像素。现在插件行只画：
        // 名字（第一优先、亮色、占主宽度）  +  厂商 · 类别（灰字，次要）
        // 空间不够时先省掉次要信息；拖拽把手留最右。
        if (CanDragOut (*entry))
        {
            const auto handle = area.removeFromRight (16);
            g.setColour (kDimTextColour());
            g.setFont (august::ui::UiFontOptions (11.0f));
            g.drawText (juce::String::charToString ((juce::juce_wchar) 0x28FF),
                        handle, juce::Justification::centredRight);
        }
        juce::String meta;
        if (entry->plugin_vendor.isNotEmpty())
            meta << entry->plugin_vendor;
        if (entry->plugin_subgroup.isNotEmpty())
            meta << (meta.isEmpty() ? "" : "  \u00b7  ") << entry->plugin_subgroup;
        else if (entry->plugin_group.isNotEmpty())
            meta << (meta.isEmpty() ? "" : "  \u00b7  ") << entry->plugin_group;

        const int total_w = area.getWidth();
        const int meta_w = (total_w >= 230 && meta.isNotEmpty())
                               ? juce::jmin (juce::jmax (84, total_w * 2 / 5), total_w - 120)
                               : 0;
        if (meta_w > 0)
        {
            const auto meta_area = area.removeFromRight (meta_w);
            // 选中行是实色底：灰字压蓝底几乎看不见，按底色明度换成可读的前景。
            g.setColour (_selected ? august::ui::Theme::ReadableTextOn (
                                         august::ui::Theme::Current().selection).withAlpha (0.82f)
                                   : kDimTextColour());
            g.setFont (august::ui::UiFontOptions (10.5f));
            g.drawText (meta, meta_area.reduced (6, 0), juce::Justification::centredRight, true);
        }

        const auto name = entry->plugin_display_name.isNotEmpty()
                              ? entry->plugin_display_name
                              : entry->file.getFileName();
        g.setColour (kTextColour());
        g.setFont (august::ui::UiFontOptions (12.0f, _selected ? juce::Font::bold
                                                               : juce::Font::plain));
        g.drawText (name, area, juce::Justification::centredLeft, true);

        if (previewing)
        {
            const auto progress = (float) _content.GetPreviewProgress();
            g.setColour (kAudioColour.withAlpha (0.9f));
            g.fillRect (0, getHeight() - 2, juce::roundToInt ((float) getWidth() * progress), 2);
        }
        return;
    }

    // 右侧元信息：可拖标记 · 大小 · 修改时间。
    if (CanDragOut (*entry))
    {
        g.setColour (kDimTextColour());
        g.drawText (juce::String::charToString ((juce::juce_wchar) 0x28FF), // ⠿
                    area.removeFromRight (14), juce::Justification::centredRight);
    }

    if (! entry->is_dir && ! entry->is_parent)
    {
        g.setColour (kDimTextColour());
        g.drawText (DescribeModified (entry->file), area.removeFromRight (78),
                    juce::Justification::centredRight);
        const juce::int64 bytes = entry->file.getSize();
        g.drawText (bytes > 0 ? juce::File::descriptionOfSizeInBytes (bytes)
                              : juce::String (juce::String::charToString ((juce::juce_wchar) 0x2014)),
                    area.removeFromRight (74), juce::Justification::centredRight);
    }

    juce::String suffix;
    if (entry->is_parent)
        suffix = u8"上级目录";
    else if (entry->is_plugin)
#if AUGUST_VST2_ENABLED
        suffix = IsVST2Path (entry->file.getFullPathName()) ? "VST2"
                 : (IsClapPath (entry->file.getFullPathName()) ? "CLAP" : "VST3");
#else
        suffix = IsClapPath (entry->file.getFullPathName()) ? "CLAP" : "VST3";
#endif
    else if (entry->is_dir)
        suffix = u8"目录";
    if (suffix.isNotEmpty())
    {
        g.setColour (kDimTextColour());
        g.drawText (suffix, area.removeFromRight (56), juce::Justification::centredRight);
    }

    const bool bright = entry->is_dir || entry->is_plugin || entry->is_audio;
    g.setColour (bright ? kTextColour() : kDimTextColour());
    juce::String label;
    if (entry->is_parent)
        label = juce::String (u8"..  (上级)");
    else if (entry->relative_path.isNotEmpty())
        label = entry->relative_path;      // 递归搜索结果：显示相对路径
    else
        label = entry->file.getFileName();
    g.drawText (label, area, juce::Justification::centredLeft, true);

    // 试听进度：行底部一条细线（不占布局，不干扰别的列）。
    if (previewing)
    {
        const auto progress = (float) _content.GetPreviewProgress();
        g.setColour (kAudioColour.withAlpha (0.9f));
        g.fillRect (0, getHeight() - 2, juce::roundToInt ((float) getWidth() * progress), 2);
    }
}

//==============================================================================
FileBrowserContent::FileBrowserContent (FileBrowserWindow& owner) : _owner (owner)
{
    _settings = OpenSettings();
    LoadBookmarks();

    _places.onChange = [this]
    {
        const int id = _places.getSelectedId();
        juce::File target;
        if (id >= 100)
        {
            target = juce::File (_bookmarks[id - 100]);
        }
        else
        {
            switch (id)
            {
                case 2: target = juce::File::getSpecialLocation (juce::File::userHomeDirectory); break;
                case 3: target = juce::File::getSpecialLocation (juce::File::userDesktopDirectory); break;
                case 4: target = juce::File::getSpecialLocation (juce::File::userMusicDirectory); break;
                case 5: target = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory); break;
                case 6: target = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory); break;
                default: break;
            }
        }
        if (target != juce::File() && target.isDirectory())
            SetDirectory (target);
        _places.setSelectedId (1, juce::dontSendNotification);
    };
    addAndMakeVisible (_places);

    _up_button.onClick = [this] { GoUp(); };
    addAndMakeVisible (_up_button);

    _star_button.setTooltip (juce::String (u8"把当前目录加入/移出收藏（收藏会记住，下次打开还在）"));
    _star_button.onClick = [this] { ToggleBookmarkOfCurrentDir(); };
    addAndMakeVisible (_star_button);

    _filter.setTextToShowWhenEmpty (juce::String (u8"搜索文件名…（Ctrl+F）"), kDimTextColour());
    _filter.setFont (august::ui::UiFontOptions (12.5f));
    august::ui::Theme::BindColour (_filter, juce::TextEditor::backgroundColourId, august::ui::ThemeSlot::control_bg);
    august::ui::Theme::BindColour (_filter, juce::TextEditor::outlineColourId, august::ui::ThemeSlot::grid_line);
    // 文字色原来是一次性取的（浅色主题下建窗、再切深色 → 深字压深底）。
    august::ui::Theme::BindColour (_filter, juce::TextEditor::textColourId, august::ui::ThemeSlot::text);
    // 占位文字的颜色没有独立的 colourId（是 setTextToShowWhenEmpty 的参数），
    // 只能换主题时重设一次。
    august::ui::Theme::AddChangeListener (
        [safe = juce::Component::SafePointer<FileBrowserContent> (this)]
        {
            if (auto* self = safe.getComponent())
                self->_filter.setTextToShowWhenEmpty (
                    juce::String (u8"搜索文件名…（Ctrl+F）"), kDimTextColour());
        }, this);
    // 勾了「含子目录」时，每敲一个字都会触发一次磁盘遍历 → 做 350ms 防抖；
    // 未勾选时仍是原来的即时过滤（内存里筛，零成本）。
    _filter.onTextChange = [this]
    {
        UpdateClearSearchVisibility();
        if (_deep_search.getToggleState())
        {
            _filter_debounce = true;
            startTimer (350);
            return;
        }
        CancelSearch();
        ApplyFilter();
    };
    _filter.onEscapeKey = [this]
    {
        _filter.clear();
        _list.grabKeyboardFocus();
    };
    _filter.onReturnKey = [this] { _list.grabKeyboardFocus(); };
    addAndMakeVisible (_filter);

    // 递归搜索开关（勾上后关键词会连子目录一起找）。
    _deep_search.setTooltip (juce::String (u8"按下后连**子目录**一起搜（素材散在多层文件夹里时用）"));
    _deep_search.setClickingTogglesState (true);
    august::ui::Theme::BindColour (_deep_search, juce::TextButton::buttonOnColourId, august::ui::ThemeSlot::control_on);
    _deep_search.setWantsKeyboardFocus (false);
    _deep_search.onClick = [this]
    {
        CancelSearch();
        ApplyFilter();
    };
    addAndMakeVisible (_deep_search);

    // 清除按钮（有内容才显示；Esc 也行，但按钮更容易被发现）。
    _clear_search.setTooltip (juce::String (u8"清空关键词（Esc）"));
    _clear_search.setWantsKeyboardFocus (false);
    _clear_search.onClick = [this]
    {
        _filter.clear();       // 会触发 onTextChange -> ApplyFilter
        _filter.grabKeyboardFocus();
    };
    addAndMakeVisible (_clear_search);
    _clear_search.setVisible (false);   // addAndMakeVisible 会置 true，隐藏必须放它后面

    august::ui::Theme::BindColour (_path_label, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    _path_label.setFont (august::ui::UiFontOptions (12.0f));
    _path_label.setJustificationType (juce::Justification::centredLeft);
    _path_label.setTooltip (juce::String (u8"当前完整路径 · 单击回到上级目录"));
    addAndMakeVisible (_path_label);

    // （C19）：完整路径可点击回上级 + 后退/前进历史导航。
    _path_click_listener = std::make_unique<ClickablePathListener> ([this] { GoUp(); });
    _path_label.addMouseListener (_path_click_listener.get(), false);

    // （用户："让文件浏览器可以直接输入路径"）：
    // 路径栏就是输入框，回车跳转；不再要求一层层点进去。
    _path_editor.setFont (august::ui::UiFontOptions (12.0f));
    august::ui::Theme::BindColour (_path_editor, juce::TextEditor::textColourId,
                                   august::ui::ThemeSlot::text);
    _path_editor.setJustification (juce::Justification::centredLeft);
    _path_editor.onReturnKey = [this] { CommitTypedPath(); };
    _path_editor.onEscapeKey = [this]
    {
        RestorePathText();
        _path_editor.giveAwayKeyboardFocus();
    };
    _path_editor.onFocusLost = [this]
    {
        _path_editing = false;
        RestorePathText();
    };
    addAndMakeVisible (_path_editor);
    _path_label.setVisible (false);
    _back_button.setTooltip (juce::String (u8"后退（Alt+←）"));
    _back_button.setWantsKeyboardFocus (false);
    _back_button.onClick = [this] { NavigateHistory (-1); };
    addAndMakeVisible (_back_button);
    _forward_button.setTooltip (juce::String (u8"前进（Alt+→）"));
    _forward_button.setWantsKeyboardFocus (false);
    _forward_button.onClick = [this] { NavigateHistory (1); };
    addAndMakeVisible (_forward_button);
    UpdateHistoryButtons();

    _list.setRowHeight (22);
    _list.setModel (this);
    _list.setMultipleSelectionEnabled (true);
    august::ui::Theme::BindColour (_list, juce::ListBox::backgroundColourId, august::ui::ThemeSlot::panel_bg);
    august::ui::Theme::BindColour (_list, juce::ListBox::outlineColourId, august::ui::ThemeSlot::grid_line);
    _list.setOutlineThickness (1);
    addAndMakeVisible (_list);

    august::ui::Theme::BindColour (_hint_label, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    _hint_label.setFont (august::ui::UiFontOptions (11.5f));
    _hint_label.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (_hint_label);
    addAndMakeVisible (_manual_button);

    //==========================================================================
    // 插件库模式的控件与接线。
    //==========================================================================
    _mode_files_button.setClickingTogglesState (false);
    _mode_plugins_button.setClickingTogglesState (false);
    _mode_files_button.setTooltip (juce::String (u8"浏览磁盘目录"));
    _mode_plugins_button.setTooltip (
        u8"插件库：一次列出所有目录里的 VST3 / CLAP，按乐器 / 效果分类");
    _mode_files_button.onClick = [this] { SetMode (Mode::kFiles); };
    _mode_plugins_button.onClick = [this] { SetMode (Mode::kPlugins); };
    _mode_files_button.setWantsKeyboardFocus (false);
    _mode_plugins_button.setWantsKeyboardFocus (false);
    addAndMakeVisible (_mode_files_button);
    addAndMakeVisible (_mode_plugins_button);

    _rescan_button.setTooltip (juce::String (u8"重新扫描 VST3 / CLAP 目录"));
    _rescan_button.setWantsKeyboardFocus (false);
    _rescan_button.onClick = [this] { StartPluginScan(); };
    addChildComponent (_rescan_button);

    // （用户："让插件库可以扫描的更全面"）：可以自己添加扫描目录
    //（多选文件夹，加入后立刻重新扫描；以后一直记住）。
    _add_dir_button.setTooltip (juce::String (u8"添加自定义 VST3 / CLAP 扫描目录（可多选）"));
    _add_dir_button.setWantsKeyboardFocus (false);
    _add_dir_button.onClick = [this] { ChooseAdditionalPluginDir(); };
    addChildComponent (_add_dir_button);

    august::ui::Theme::BindColour (_scan_status, juce::Label::textColourId, august::ui::ThemeSlot::dim_text);
    _scan_status.setFont (august::ui::UiFontOptions (11.5f));
    _scan_status.setJustificationType (juce::Justification::centredLeft);
    addChildComponent (_scan_status);
    addChildComponent (_add_dir_button);

    _category_list.setRowHeight (22);
    august::ui::Theme::BindColour (_category_list, juce::ListBox::backgroundColourId, august::ui::ThemeSlot::canvas_bg);
    august::ui::Theme::BindColour (_category_list, juce::ListBox::outlineColourId, august::ui::ThemeSlot::grid_line);
    _category_list.setOutlineThickness (1);
    _category_model = std::make_unique<CategoryModel> (*this);
    _category_list.setModel (_category_model.get());
    _category_list.setWantsKeyboardFocus (false);
    addChildComponent (_category_list);

    // （用户："分类栏再窄一点而且要可折叠"）：行首小箭头折叠/展开，
    // 状态记在本机设置里，下次打开插件库仍按上次的折叠习惯。
    _category_collapsed = august::GetAppSettings().getValue ("ui.pluginCategoryCollapsed", "0") == "1";
    _category_toggle.setWantsKeyboardFocus (false);
    _category_toggle.setTooltip (juce::String (u8"折叠 / 展开分类栏"));
    _category_toggle.onClick = [this] { SetCategoryCollapsed (! _category_collapsed, true); };
    _category_toggle.setButtonText (_category_collapsed ? juce::String (u8"\u203a")
                                                        : juce::String (u8"\u2039"));
    addChildComponent (_category_toggle);

    // 先显示上次的缓存（秒开），再后台重扫（几百个插件要几十秒）。
    _scan_result = august::LoadPluginCache();
    RebuildCategoryList();

    setWantsKeyboardFocus (true);
    // 不再常驻那句操作提示（用户反馈小字碍事）。
    // 底行只显示**临时反馈**（正在试听 / 无法试听：原因 / 已停止），3.5 秒后自动清空。
    _default_hint = {};
    // 插件库双击 -> 转发给主窗口（主窗口知道当前选中轨）。
    _plugin_chosen_forwarder = [this] (const juce::String& path, const juce::String& name)
    {
        if (_owner.OnPluginChosen)
            _owner.OnPluginChosen (path, name);
        else
            ShowHint (juce::String (u8"把插件拖到节点图即可加载：") + name);
    };
    OnPluginChosen = _plugin_chosen_forwarder;

    RebuildPlacesMenu();
    Refresh();

    // 有缓存就先不自动重扫（用户按「重新扫描」即可）；没有缓存且确实装了插件时，
    // 自动扫一次 —— 否则用户点进"插件库"看到的是空白，以为功能坏了。
    if (_scan_result.IsEmpty())
    {
        const auto dirs = august::GetPluginSearchDirectories();
        if (! dirs.empty())
            juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<FileBrowserContent> (this)]
            {
                if (safe.getComponent() != nullptr)
                    safe->StartPluginScan();
            });
    }
}

FileBrowserContent::~FileBrowserContent()
{
    stopTimer();
    CancelPluginScan();

    // 窗口关了就别再响（试听缓冲直接丢掉），搜索线程也要收掉。
    if (_preview != nullptr)
        _preview->Stop();
    CancelSearch();
}

void FileBrowserContent::resized()
{
    auto area = getLocalBounds().reduced (6);

    // ---- 顶行：模式切换（常驻）+ 该模式的工具 ----
    auto top = area.removeFromTop (24);
    if (! _dedicated)
    {
        _mode_files_button.setBounds (top.removeFromLeft (64).reduced (0, 1));
        top.removeFromLeft (4);
        _mode_plugins_button.setBounds (top.removeFromLeft (72).reduced (0, 1));
        top.removeFromLeft (8);
    }

    if (_mode == Mode::kPlugins)
    {
        // 插件库：最左=分类栏折叠开关，右侧=「添加目录…」+「重新扫描」，中间留路径说明。
        _rescan_button.setBounds (top.removeFromRight (86).reduced (0, 1));
        top.removeFromRight (4);
        _add_dir_button.setBounds (top.removeFromRight (84).reduced (0, 1));
        _category_toggle.setBounds (top.removeFromLeft (22).reduced (0, 1));
        top.removeFromLeft (4);
        _path_label.setBounds (top);
    }
    else
    {
        _places.setBounds (top.removeFromLeft (104).reduced (0, 1));
        top.removeFromLeft (4);
        _up_button.setBounds (top.removeFromLeft (60).reduced (0, 1));
        top.removeFromLeft (4);
        _star_button.setBounds (top.removeFromLeft (62).reduced (0, 1));
        // （C19）：完整路径移到下面的导航行，别再挤在这 40px 里。
    }

    area.removeFromTop (4);
    // （C19）：文件模式的导航行 = [←][→][完整路径(可点回上级)]。
    // 单独占一行，路径才有足够宽度显示全，而不是被顶行挤成省略号。
    if (_mode == Mode::kFiles)
    {
        auto nav_row = area.removeFromTop (22);
        _back_button.setBounds (nav_row.removeFromLeft (30).reduced (0, 1));
        nav_row.removeFromLeft (2);
        _forward_button.setBounds (nav_row.removeFromLeft (30).reduced (0, 1));
        nav_row.removeFromLeft (8);
        _path_editor.setBounds (nav_row);
        area.removeFromTop (4);
    }
    {
        // 搜索行 = 关键词框 + 「含子目录」（后者只在文件模式出现）
        auto search_row = area.removeFromTop (24);
        if (_mode == Mode::kFiles)
        {
            _deep_search.setBounds (
                search_row.removeFromRight (juce::jmax (78, search_row.getWidth() / 5)));
            search_row.removeFromRight (4);
        }
        if (_clear_search.isVisible())
        {
            _clear_search.setBounds (search_row.removeFromRight (24));
            search_row.removeFromRight (4);
        }
        _filter.setBounds (search_row);
    }

    // ---- 底行：文件模式=临时状态；插件库=扫描状态 ----
    auto bottom = area.removeFromBottom (18);
    {
        // 底行最右侧放「书」按钮（常驻提示那行小字已删）。
        auto button_area = bottom.removeFromRight (24);
        _manual_button.setBounds (button_area.withSizeKeepingCentre (
            august::ui::ManualButton::kPreferredSize,
            august::ui::ManualButton::kPreferredSize));
    }
    if (_mode == Mode::kPlugins)
    {
        _scan_status.setBounds (bottom);
        _hint_label.setBounds ({});
    }
    else
    {
        _hint_label.setBounds (bottom);
        _scan_status.setBounds ({});
    }
    area.removeFromBottom (4);

    // ---- 主体：插件库左侧多一栏"类别" ----
    if (_mode == Mode::kPlugins && ! _category_collapsed)
    {
        // （用户："分类栏再窄一点"）：宽度 = 可用宽度的 38%，夹在
        // 76..116 —— 宽窗口约 100px（旧 150+），窄窗口跟着收，列表仍有空间。
        const int cat_w = juce::jlimit (76, 116,
                                        juce::roundToInt ((float) area.getWidth() * 0.38f));
        _category_list.setBounds (area.removeFromLeft (cat_w));
        area.removeFromLeft (6);
    }
    _list.setBounds (area);
}

bool FileBrowserContent::keyPressed (const juce::KeyPress& key)
{
    // 回到上级目录（Backspace / Alt+↑）——与大多数文件管理器一致。
    if (key.getKeyCode() == juce::KeyPress::backspaceKey
        || (key.getKeyCode() == juce::KeyPress::upKey && key.getModifiers().isAltDown()))
    {
        GoUp();
        return true;
    }
    // （C19）：历史导航快捷键 Alt+← / Alt+→（仅文件模式）。
    if (key.getModifiers().isAltDown() && _mode == Mode::kFiles
        && (key.getKeyCode() == juce::KeyPress::leftKey
            || key.getKeyCode() == juce::KeyPress::rightKey))
    {
        NavigateHistory (key.getKeyCode() == juce::KeyPress::leftKey ? -1 : 1);
        return true;
    }
    if (key.getKeyCode() == juce::KeyPress::upKey && key.getModifiers().isCommandDown())
    {
        GoUp();
        return true;
    }
    // 空格 = 试听/停止**选中**的那一项（键盘操作不用来回摸鼠标）。
    if (key.getKeyCode() == juce::KeyPress::spaceKey && _mode == Mode::kFiles)
    {
        // 主走带/试听在响时，空格先暂停（不再只是试听文件）。
        if (august::ui::TryConsumeSpaceForPlaybackStop())
            return true;
        const int row = _list.getSelectedRow();
        if (row >= 0)
            PreviewEntryOnClick (row);
        return true;
    }
    // 聚焦筛选框。
    if (key.getKeyCode() == 'F' && key.getModifiers().isCommandDown())
    {
        _filter.grabKeyboardFocus();
        _filter.selectAll();
        return true;
    }
    if (key.getKeyCode() == juce::KeyPress::escapeKey)
    {
        if (! _filter.getText().isEmpty())
        {
            _filter.clear();
            return true;
        }
        return false;
    }
    // Delete 明确不做（见头文件"不做的事"）；给个提示避免用户以为坏了。
    if (key.getKeyCode() == juce::KeyPress::deleteKey)
    {
        ShowHint (juce::String (u8"本窗口不做删除 —— 破坏性操作请用系统的资源管理器"));
        return true;
    }
    return false;
}

void FileBrowserContent::GoUp()
{
    const auto parent = _owner.GetCurrentDirectory().getParentDirectory();
    if (parent != juce::File() && parent.isDirectory())
        SetDirectory (parent);
    else
        ShowHint (juce::String (u8"已经在最顶层了"));
}

// （C19）：后退/前进。delta = -1 后退、+1 前进。
void FileBrowserContent::NavigateHistory (int delta)
{
    const int target = _history_index + delta;
    if (target < 0 || target >= _history.size())
        return;
    if (! _history[target].isDirectory())
    {
        ShowHint (juce::String (u8"历史里的目录已不存在：") + _history[target].getFullPathName());
        return;
    }

    _navigating_history = true;
    _history_index = target;
    SetDirectory (_history[target]);
    _navigating_history = false;
    UpdateHistoryButtons();
}

// （C19）：没有可去的方向时把按钮置灰，避免点了没反应。
void FileBrowserContent::UpdateHistoryButtons()
{
    const bool usable = _mode == Mode::kFiles;
    _back_button.setEnabled (usable && _history_index > 0);
    _forward_button.setEnabled (usable && _history_index >= 0
                                && _history_index < _history.size() - 1);
}

//==============================================================================
// 插件库模式
//==============================================================================
void FileBrowserContent::SetMode (Mode mode)
{
    if (_mode == mode)
        return;
    _mode = mode;

    const bool plugins = (_mode == Mode::kPlugins);
    // 文件模式控件
    _places.setVisible (! plugins);
    _up_button.setVisible (! plugins);
    _star_button.setVisible (! plugins);
    _path_label.setVisible (plugins);
    _path_editor.setVisible (! plugins);
    // （C19）：历史导航只在文件模式出现。
    _back_button.setVisible (! plugins);
    _forward_button.setVisible (! plugins);
    UpdateHistoryButtons();
    // 插件库控件
    _rescan_button.setVisible (plugins);
    _scan_status.setVisible (plugins);
    UpdateCategoryVisibility();

    // 两种模式数据源完全不同 —— 切走时停试听、作废递归搜索，
    // 否则会听到一个"当前列表里根本看不到"的文件在响。
    if (_preview != nullptr && _preview->IsPlaying())
        _preview->Stop();
    _preview_file = juce::File();
    CancelSearch();
    _filter_debounce = false;
    _deep_search.setVisible (! plugins);

    Refresh();
    resized();
    repaint();
}

void FileBrowserContent::SetDedicatedMode (bool plugins)
{
    _dedicated = true;
    SetMode (plugins ? Mode::kPlugins : Mode::kFiles);
    _mode_files_button.setVisible (false);
    _mode_plugins_button.setVisible (false);
    resized();
    repaint();
}

void FileBrowserContent::UpdateCategoryVisibility()
{
    const bool show = (_mode == Mode::kPlugins) && ! _category_collapsed;
    _category_list.setVisible (show);
    if (! show)
        _category_list.setBounds ({});
    _category_toggle.setVisible (_mode == Mode::kPlugins);
}

void FileBrowserContent::SetCategoryCollapsed (bool collapsed, bool persist)
{
    _category_collapsed = collapsed;
    if (persist)
    {
        auto& s = august::GetAppSettings();
        s.setValue ("ui.pluginCategoryCollapsed", collapsed ? "1" : "0");
        s.saveIfNeeded();
    }
    _category_toggle.setButtonText (collapsed ? juce::String (u8"\u203a")
                                              : juce::String (u8"\u2039"));
    UpdateCategoryVisibility();
    resized();
    repaint();
}

void FileBrowserContent::CancelPluginScan()
{
    if (_scan_thread != nullptr)
    {
        _scan_thread->stopThread (3000);
        _scan_thread.reset();
    }
    stopTimer();
}

void FileBrowserContent::ChooseAdditionalPluginDir()
{
    // 多选目录（用户可能把不同厂商的插件放在好几个文件夹里）。
    const auto start = juce::File::getSpecialLocation (juce::File::userHomeDirectory);
    _dir_chooser = std::make_unique<juce::FileChooser> (
        juce::String (u8"选择额外要扫描的 VST3 / CLAP 目录（可多选）"), start);
    _dir_chooser->launchAsync (
        juce::FileBrowserComponent::openMode
            | juce::FileBrowserComponent::canSelectDirectories
            | juce::FileBrowserComponent::canSelectMultipleItems,
        [safe = juce::Component::SafePointer<FileBrowserContent> (this)] (
            const juce::FileChooser& fc)
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            auto results = fc.getResults();
            self->_dir_chooser.reset();
            if (results.isEmpty())
                return;
            auto dirs = august::GetUserPluginDirectories();
            bool added = false;
            for (const auto& r : results)
            {
                if (! r.isDirectory())
                    continue;
                bool exists = false;
                for (const auto& d : dirs)
                    if (d.getFullPathName().equalsIgnoreCase (r.getFullPathName()))
                        exists = true;
                if (! exists)
                {
                    dirs.push_back (r);
                    added = true;
                }
            }
            if (! added)
                return;
            august::SetUserPluginDirectories (dirs);
            self->ShowHint (juce::String (u8"已添加扫描目录，正在重新扫描…"));
            self->StartPluginScan();
        });
}

void FileBrowserContent::StartPluginScan()
{
    if (IsScanning())
        return;   // 已经在扫

    const auto dirs = august::GetPluginSearchDirectories();
    _scan_done.store (0, std::memory_order_relaxed);
    _scan_total.store (0, std::memory_order_relaxed);
        _scan_status.setText (juce::String (u8"正在扫描插件 …（共 ")
                              + juce::String ((int) dirs.size()) + juce::String (u8" 个目录）"),
                          juce::dontSendNotification);
    startTimerHz (5);   // 进度刷新（节流，别每个插件都重画）

    // 回调里用 SafePointer：扫描期间窗口可能被关掉。
    auto on_progress = [safe = juce::Component::SafePointer<FileBrowserContent> (this)] (
                           int done, int total, const juce::String&) -> bool
    {
        auto* self = safe.getComponent();
        if (self == nullptr)
            return false;   // 窗口没了 -> 让线程退出
        self->_scan_done.store (done, std::memory_order_relaxed);
        self->_scan_total.store (total, std::memory_order_relaxed);
        return true;
    };

    auto on_done = [safe = juce::Component::SafePointer<FileBrowserContent> (this)] (
                       august::PluginScanResult result)
    {
        // 回到消息线程再碰界面/成员。
        juce::MessageManager::callAsync (
            [safe, result = std::move (result)]() mutable
            {
                auto* self = safe.getComponent();
                if (self == nullptr)
                    return;
                self->stopTimer();
                self->_scan_result = std::move (result);
                august::SavePluginCache (self->_scan_result);
                self->_scan_thread.reset();     // 线程已结束，这里只是释放对象
                self->RebuildCategoryList();
                self->ApplyPluginFilter();
                self->resized();
                self->repaint();
                int instrument_count = 0;
                for (const auto& pe : self->_scan_result.entries)
                    if (pe.is_instrument)
                        ++instrument_count;
                self->_scan_status.setText (
                    juce::String (u8"扫描完成：") + juce::String (self->_scan_result.Size())
                        + juce::String (u8" 个（乐器 ") + juce::String (instrument_count)
                        + juce::String (u8" / 效果 ") + juce::String (self->_scan_result.Size() - instrument_count)
                        + juce::String (u8"）· 扫了 ") + juce::String (self->_scan_result.bundle_count)
                        + juce::String (u8" 个包（失败 ") + juce::String (self->_scan_result.failed_count)
                        + juce::String (u8"）· 目录 ") + juce::String ((int) self->_scan_result.scanned_dirs.size())
                        + juce::String (u8" 个"),
                    juce::dontSendNotification);
            });
    };

    _scan_thread = std::make_unique<PluginScanThread> (dirs, std::move (on_done),
                                                       std::move (on_progress));
    _scan_thread->startThread();
}

void FileBrowserContent::timerCallback()
{
    // 试听进度 —— 每 100ms 重画行内进度条；播完自动清标记。
    if (_preview != nullptr && _preview_file != juce::File())
    {
        if (_preview->IsPlaying() || _preview->IsLoading())
        {
            RepaintPreviewRow();
        }
        else
        {
            _preview_file = juce::File();
            RepaintPreviewRow();
            _list.repaint();
            ShowHint (juce::String (u8"试听结束"));
        }
    }

    // 清掉已经退出的搜索线程（不 join，见 CancelSearch）。
    if (! _retired_search_threads.empty())
        ReapRetiredSearches();

    // 递归搜索动辄 2~3 秒（VST3 那种目录 895 个子目录），
    // 必须让用户看到"在动"，否则会以为卡死。
    if (_search_thread != nullptr)
    {
        const int dirs = _search_dirs->load (std::memory_order_relaxed);
        const int seen = _search_hits_seen->load (std::memory_order_relaxed);
        if (dirs > 0)
        {
            ShowHint (juce::String (u8"搜索中… 已扫 ") + juce::String (dirs)
                      + juce::String (u8" 个目录 / 找到 ") + juce::String (seen)
                      + juce::String (u8" 个（含子目录）"));
        }
    }

    // 递归搜索防抖 —— 只有这里才真的去扫盘（不是每敲一个字）。
    if (_filter_debounce)
    {
        _filter_debounce = false;
        ApplyFilter();
    }

    if (IsScanning())
    {
        const int total = _scan_total.load (std::memory_order_relaxed);
        const int done = _scan_done.load (std::memory_order_relaxed);
        _scan_status.setText (juce::String (u8"正在扫描插件 … ") + juce::String (done)
                                  + (total > 0 ? juce::String (" / ") + juce::String (total) : juce::String())
                                  + juce::String (u8"（界面可继续使用）"),
                              juce::dontSendNotification);
    }

    // 临时提示到期 -> 回到默认提示。
    if (_hint_reset_ms > 0.0
        && (double) juce::Time::getMillisecondCounter() >= _hint_reset_ms)
    {
        _hint_reset_ms = 0.0;
        _hint_label.setText (_default_hint, juce::dontSendNotification);
    }

    const bool previewing = _preview != nullptr && _preview_file != juce::File();
    const bool searching = (_search_thread != nullptr);
    if (! IsScanning() && ! previewing && ! searching && _hint_reset_ms <= 0.0)
        stopTimer();
}

void FileBrowserContent::RebuildCategoryList()
{
    _category_rows.clear();
    _category_rows.add (juce::String (u8"全部插件（") + juce::String (_scan_result.Size()) + juce::String (u8"）"));

    const auto groups = august::GroupPluginsByCategory (_scan_result);
    for (const auto& g : groups)
    {
        if (g.name == juce::String (u8"全部插件"))
            continue;
        _category_rows.add (g.name + juce::String (u8"（") + juce::String ((int) g.items.size()) + juce::String (u8"）"));

        // 二级：细分（Synth / Reverb / …）—— 缩进显示。
        for (const auto& sub : august::GetSubgroups (_scan_result, g.name))
        {
            int count = 0;
            for (const auto& e : _scan_result.entries)
                if (e.group == g.name && e.subgroup == sub)
                    ++count;
            _category_rows.add (juce::String (u8"    ") + sub + juce::String (u8"（") + juce::String (count) + juce::String (u8"）"));
        }
    }

    _category_list.updateContent();   // 行数/内容变了就重算（幂等）

    if (_category_list.getSelectedRow() < 0 && ! _category_rows.isEmpty())
    {
        _category_list.selectRow (0, false, true);
        _category_filter.clear();
        _subgroup_filter.clear();
    }
}

// 点左栏的类别行：解析出"一级类别 / 细分"并重新过滤右栏。
// 行文本形如 "全部插件（309）" / "乐器（30）" / "    Synth（12）" ——
// 带前导缩进的就是细分。
void FileBrowserContent::SelectCategoryRow (int row)
{
    if (row < 0 || row >= _category_rows.size())
        return;

    auto text = _category_rows[row];
    const bool is_subgroup = text.startsWith ("    ");
    text = text.trim();
    const auto name = text.upToFirstOccurrenceOf (juce::String (u8"\uff08"), false, false).trim();

    if (row == 0)
    {
        _category_filter.clear();
        _subgroup_filter.clear();
    }
    else if (is_subgroup)
    {
        // 细分行：**必须同时锁定它归属的一级类别**。否则"先点『乐器』、再点效果下的
        // 『Reverb』"会变成「乐器 AND Reverb」→ 右栏空掉，用户以为插件丢了。
        // 细分行紧跟在它的一级行下面，向上找第一个"不带缩进"的行即为父类别。
        _subgroup_filter = name;
        _category_filter.clear();
        for (int r = row - 1; r >= 1; --r)
        {
            if (! _category_rows[r].startsWith ("    "))
            {
                _category_filter = _category_rows[r].trim()
                                       .upToFirstOccurrenceOf (juce::String (u8"\uff08"), false, false)
                                       .trim();
                break;
            }
        }
    }
    else
    {
        _category_filter = name;
        _subgroup_filter.clear();
    }

    ApplyPluginFilter();
    resized();
    repaint();
}

void FileBrowserContent::ApplyPluginFilter()
{
    _all_entries.clear();
    _entries.clear();

    const auto needle = _filter.getText().trim();
    for (const auto& e : _scan_result.entries)
    {
        // 一级类别
        if (_category_filter.isNotEmpty() && e.group != _category_filter)
            continue;
        // 二级细分
        if (_subgroup_filter.isNotEmpty() && e.subgroup != _subgroup_filter)
            continue;
        // 关键词（名称 / 厂商 / 类别 都命中）
        if (needle.isNotEmpty()
            && ! e.name.containsIgnoreCase (needle)
            && ! e.manufacturer.containsIgnoreCase (needle)
            && ! e.category.containsIgnoreCase (needle))
            continue;

        FileBrowserEntry row;
        row.file = juce::File (e.path);
        row.is_plugin = true;
        row.plugin_display_name = e.name.isNotEmpty() ? e.name : row.file.getFileName();
        row.plugin_vendor = e.manufacturer;
        row.plugin_group = e.group;
        row.plugin_subgroup = e.subgroup;
        row.plugin_bytes = e.bundle_bytes;
        _all_entries.push_back (std::move (row));
    }

    // 名称排序（按**插件显示名**，命名更自然；同一插件有多个变体时会挨在一起）。
    const auto sort_key = [] (const FileBrowserEntry& e)
    { return e.plugin_display_name.isNotEmpty() ? e.plugin_display_name : e.file.getFileName(); };
    std::sort (_all_entries.begin(), _all_entries.end(),
               [&sort_key] (const FileBrowserEntry& a, const FileBrowserEntry& b)
               { return sort_key (a).compareIgnoreCase (sort_key (b)) < 0; });

    _entries = _all_entries;
    _list.updateContent();
    if (! _entries.empty())
        _list.selectRow (0, false, true);
    repaint();
}

void FileBrowserContent::Refresh()
{
    // 插件库模式有自己的数据源（扫描结果），不走磁盘目录。
    if (_mode == Mode::kPlugins)
    {
        _path_label.setText (juce::String (u8"插件库（VST3 / CLAP 目录）"), juce::dontSendNotification);
        ApplyPluginFilter();
        return;
    }

    _all_entries.clear();
    const auto dir = _owner.GetCurrentDirectory();
    if (! _path_editing)
        _path_editor.setText (dir.getFullPathName(), juce::dontSendNotification);

    const auto parent = dir.getParentDirectory();
    if (parent != juce::File() && parent.isDirectory())
    {
        FileBrowserEntry entry;
        entry.file = parent;
        entry.is_parent = true;
        entry.is_dir = true;
        _all_entries.push_back (entry);
    }

    juce::Array<juce::File> children;
    dir.findChildFiles (children,
                        juce::File::findFilesAndDirectories | juce::File::ignoreHiddenFiles,
                        false);

    std::vector<FileBrowserEntry> dirs, files;
    for (const auto& child : children)
    {
        FileBrowserEntry entry;
        entry.file = child;
        // VST2 的 .dll 也算插件（与拖放/节点图用同一份判据）。
        entry.is_plugin = IsPluginPath (child.getFullPathName());
        entry.is_dir = child.isDirectory() && ! entry.is_plugin;
        entry.is_audio = ! child.isDirectory() && IsAudioFilePath (child.getFullPathName());
        if (entry.is_dir)
            dirs.push_back (entry);
        else
            files.push_back (entry);
    }

    const auto by_name = [] (const FileBrowserEntry& a, const FileBrowserEntry& b)
    {
        return a.file.getFileName().compareIgnoreCase (b.file.getFileName()) < 0;
    };
    std::sort (dirs.begin(), dirs.end(), by_name);
    std::sort (files.begin(), files.end(), by_name);

    _all_entries.insert (_all_entries.end(), dirs.begin(), dirs.end());
    _all_entries.insert (_all_entries.end(), files.begin(), files.end());

    ApplyFilter();
}

void FileBrowserContent::UpdateClearSearchVisibility()
{
    const bool show = _filter.getText().isNotEmpty();
    if (_clear_search.isVisible() == show)
        return;
    _clear_search.setVisible (show);
    resized();   // 关键词框要让出/收回 24px
}

void FileBrowserContent::ApplyFilter()
{
    if (_mode == Mode::kPlugins)
    {
        ApplyPluginFilter();   // 插件库：按类别 + 关键词过滤
        return;
    }

    const auto needle = _filter.getText().trim();

    // 勾了「含子目录」+ 关键词 ≥2 字 → 走后台递归搜索。
    // （一个字就搜整个子树，既扫出几百个无关结果、又容易把磁盘拖住。）
    if (_deep_search.getToggleState() && needle.length() >= 2)
    {
        StartSearch (needle);
        return;
    }

    CancelSearch();

    _entries.clear();
    for (const auto& entry : _all_entries)
    {
        if (entry.is_parent || needle.isEmpty()
            || entry.file.getFileName().containsIgnoreCase (needle))
            _entries.push_back (entry);
    }

    _list.updateContent();
    if (! _entries.empty())
        _list.selectRow (0);

    // （C19）：搜索结果计数 + 空结果明确提示（".." 占位行不计入命中）。
    // 写进 _default_hint，让计数一直挂着，而不是 3.5 秒后消失。
    int hits = 0;
    for (const auto& entry : _entries)
        if (! entry.is_parent)
            ++hits;
    juce::String count_text;
    if (needle.isEmpty())
        count_text = juce::String (u8"共 ") + juce::String (hits) + juce::String (u8" 项");
    else if (hits == 0)
        count_text = juce::String (u8"没有匹配「") + needle + juce::String (u8"」的条目（命中 0 项）");
    else
        count_text = juce::String (u8"命中 ") + juce::String (hits) + juce::String (u8" 项：") + needle;
    _default_hint = count_text;
    ShowHint (count_text);

    repaint();
}

//==============================================================================
// 递归搜索
//==============================================================================
void FileBrowserContent::StartSearch (const juce::String& needle)
{
    CancelSearch();

    _search_needle = needle;
    const auto root = _owner.GetCurrentDirectory();

    // 先清空：否则旧结果会让人误以为"已经搜完"。
    _entries.clear();
    _list.updateContent();
    ShowHint (juce::String (u8"正在搜索「") + needle + juce::String (u8"」…（含子目录）"));
    startTimer (150);   // 刷新"已扫 N 个目录"进度

    _search_dirs->store (0, std::memory_order_relaxed);
    _search_hits_seen->store (0, std::memory_order_relaxed);

    FileSearchOptions options;
    {
        auto dirs = _search_dirs;
        auto seen = _search_hits_seen;
        options.on_progress = [dirs, seen] (int directories, int hits_found)
        {
            dirs->store (directories, std::memory_order_relaxed);
            seen->store (hits_found, std::memory_order_relaxed);
        };
    }

    juce::Component::SafePointer<FileBrowserContent> safe (this);
    auto thread = std::make_unique<FileSearchThread> (
        root, needle, options,
        [safe, root, needle] (std::vector<juce::File> hits, bool truncated) mutable
        {
            juce::MessageManager::callAsync (
                [safe, root, needle, hits = std::move (hits), truncated] () mutable
                {
                    if (auto* self = safe.getComponent())
                        self->OnSearchFinished (root, needle, std::move (hits), truncated);
                });
        });

    _search_thread = std::move (thread);
    _search_thread->startThread (juce::Thread::Priority::normal);
}

void FileBrowserContent::CancelSearch()
{
    // ★ 不 stopThread(2000)：搜索线程可能正卡在 findChildFiles（网络盘/大目录），
    // 等它就等于**把输入卡住**。只发退出信号，把对象移到"退休队列"，
    // 跑完后在 timerCallback 里删（只删 isThreadRunning()==false 的）。
    if (_search_thread != nullptr)
    {
        _search_thread->signalThreadShouldExit();
        _retired_search_threads.push_back (std::move (_search_thread));
    }
    _search_needle = {};
    ReapRetiredSearches();
}

void FileBrowserContent::ReapRetiredSearches()
{
    for (auto it = _retired_search_threads.begin(); it != _retired_search_threads.end();)
    {
        auto* thread = it->get();
        if (thread == nullptr || ! thread->isThreadRunning())
            it = _retired_search_threads.erase (it);
        else
            ++it;
    }
}

void FileBrowserContent::OnSearchFinished (const juce::File& root, const juce::String& needle,
                                           std::vector<juce::File> hits, bool truncated)
{
    // 线程 run() 已经走完（回调是它退出前发出的）—— 统一走"退休队列"，不 join。
    if (_search_thread != nullptr)
    {
        _search_thread->signalThreadShouldExit();
        _retired_search_threads.push_back (std::move (_search_thread));
    }
    ReapRetiredSearches();

    // 期间用户又改了关键词 / 切了目录：这次结果作废。
    if (needle != _search_needle)
        return;

    _entries.clear();
    for (const auto& file : hits)
    {
        FileBrowserEntry entry;
        entry.file = file;
        entry.is_plugin = IsPluginPath (file.getFullPathName());
        entry.is_dir = false;   // 搜索只返回文件
        entry.is_audio = IsAudioFilePath (file.getFullPathName());
        // 统一用 "/" 分隔（Windows 的 getRelativePathFrom 给的是反斜杠，混排很难看）。
        entry.relative_path = file.getRelativePathFrom (root).replaceCharacter ('\\', '/');
        _entries.push_back (entry);
    }

    _list.updateContent();
    if (! _entries.empty())
        _list.selectRow (0, false, true);

    // （C19）：递归搜索也给"命中 N 项"，空结果单独明确提示。
    juce::String count_text;
    if (_entries.empty())
        count_text = juce::String (u8"没有匹配「") + needle + juce::String (u8"」的文件（命中 0 项）");
    else
        count_text = juce::String (u8"命中 ") + juce::String ((int) _entries.size())
                     + juce::String (u8" 项：") + needle + juce::String (u8"（含子目录）")
                     + (truncated ? juce::String (u8" · 已达上限 600，请缩小范围") : juce::String())
                     + juce::String (u8" · 单击音频可试听");
    _default_hint = count_text;
    ShowHint (count_text);
    repaint();
}

//==============================================================================
// 文件试听
//==============================================================================
void FileBrowserContent::StopPreview()
{
    if (_preview != nullptr)
        _preview->Stop();
    _preview_file = juce::File();
    _filter_debounce = false;
    CancelSearch();
    // 不在这里 stopTimer：插件库扫描还要靠它刷新进度（timerCallback 自己会收尾）。
    _list.repaint();
}

void FileBrowserContent::PreviewEntryOnClick (int row)
{
    if (_preview == nullptr)
        return;
    if (row < 0 || row >= (int) _entries.size())
        return;

    const auto file = _entries[(size_t) row].file;
    const bool is_audio = _entries[(size_t) row].is_audio;
    if (! is_audio || file.isDirectory())
        return;

    // 再点同一个 = 停止（正在解码时也算"同一个"，否则点了没反应）。
    if (_preview_file == file && (_preview->IsPlaying() || _preview->IsLoading()))
    {
        _preview->Stop();
        _preview_file = juce::File();
        ShowHint (juce::String (u8"已停止试听"));
        _list.repaint();
        return;
    }

    // 改成**异步解码** —— 60 秒立体声同步解码要 ~110ms，
    // 点一下能明显感到顿一下（见 docs/-性能与易用性优化.md 的基线）。
    _preview_file = file;
    ShowHint (juce::String (u8"正在读取：") + file.getFileName() + juce::String (u8" …"));
    startTimer (100);   // 画进度 + 播完自动清标记 + 解码期间保持刷新

    juce::Component::SafePointer<FileBrowserContent> safe (this);
    _preview->StartAsync (file, [safe, file] (bool ok, juce::String error) mutable
    {
        if (auto* self = safe.getComponent())
            self->OnPreviewLoaded (file, ok, std::move (error));
    });

    _list.repaint();
}

void FileBrowserContent::OnPreviewLoaded (const juce::File& file, bool ok, const juce::String& error)
{
    // 解码期间用户又点了别的 / 已经 Stop —— 这次结果作废（不要抢回标记）。
    if (_preview == nullptr || _preview_file != file)
        return;

    if (! ok)
    {
        _preview_file = juce::File();
        ShowHint (juce::String (u8"无法试听：") + error);
        _list.repaint();
        return;
    }

    auto hint = juce::String (u8"▶ 试听：") + file.getFileName()
                + juce::String (u8"（再点一次停止）");
    if (_preview->WasTruncated())
        hint << juce::String (u8"  · 只试听前 ")
                    + juce::String ((int) AudioFilePreview::kMaxPreviewSeconds)
                    + juce::String (u8" 秒");
    ShowHint (hint);
    _list.repaint();
}

bool FileBrowserContent::IsPreviewingFile (const juce::File& file) const
{
    // 解码中也画 ▶（否则点了以后 100ms 内毫无反馈）。
    return _preview != nullptr && (_preview->IsPlaying() || _preview->IsLoading())
           && _preview_file == file;
}

void FileBrowserContent::RepaintPreviewRow()
{
    // 只重画正在试听的那一行：搜索结果 600 条时，整表 10Hz 重画是白花钱。
    for (int i = 0; i < (int) _entries.size(); ++i)
    {
        if (_entries[(size_t) i].file != _preview_file)
            continue;

        if (auto* row = _list.getComponentForRowNumber (i))
            row->repaint();
        else
            _list.repaint();
        return;
    }
    _list.repaint();
}

double FileBrowserContent::GetPreviewProgress() const
{
    if (_preview == nullptr || _preview_file == juce::File())
        return 0.0;
    const auto length = _preview->GetLengthSeconds();
    if (length <= 0.0)
        return 0.0;
    return juce::jlimit (0.0, 1.0, _preview->GetPositionSeconds() / length);
}

void FileBrowserContent::LoadBookmarks()
{
    _bookmarks.clear();
    if (_settings == nullptr)
        return;
    // 用 "|" 分隔存储（路径里不会出现 "|"，Windows 文件名禁止该字符）。
    const auto packed = _settings->getValue (kKeyBookmarks, {});
    _bookmarks.addTokens (packed, "|", {});
    _bookmarks.removeEmptyStrings();
}

void FileBrowserContent::RebuildPlacesMenu()
{
    _places.clear (juce::dontSendNotification);
    _places.addItem (juce::String (u8"快速位置…"), 1);
    _places.addItem (juce::String (u8"主目录"), 2);
    _places.addItem (juce::String (u8"桌面"), 3);
    _places.addItem (juce::String (u8"音乐"), 4);
    _places.addItem (juce::String (u8"文档"), 5);
    _places.addItem (juce::String (u8"应用数据"), 6);
    for (int i = 0; i < _bookmarks.size(); ++i)
    {
        juce::File f (_bookmarks[i]);
        _places.addItem (juce::String (u8"★ ")
                             + (f.getFileName().isEmpty() ? f.getFullPathName() : f.getFileName()),
                         100 + i);
    }
    _places.setSelectedId (1, juce::dontSendNotification);
}

bool FileBrowserContent::IsCurrentDirBookmarked() const
{
    return _bookmarks.contains (_owner.GetCurrentDirectory().getFullPathName());
}

void FileBrowserContent::UpdateBookmarkButtonState()
{
    const bool marked = IsCurrentDirBookmarked();
    _star_button.setButtonText (marked ? juce::String (u8"★ 已收藏") : juce::String (u8"★ 收藏"));
    _star_button.setColour (juce::TextButton::textColourOffId,
                            marked ? kStarColour() : kTextColour());
}

void FileBrowserContent::ToggleBookmarkOfCurrentDir()
{
    const auto path = _owner.GetCurrentDirectory().getFullPathName();
    if (path.isEmpty())
        return;

    if (_bookmarks.contains (path))
    {
        _bookmarks.removeString (path);
        ShowHint (juce::String (u8"已取消收藏：") + path);
    }
    else
    {
        _bookmarks.add (path);
        ShowHint (juce::String (u8"已收藏：") + path);
    }

    if (_settings != nullptr)
    {
        _settings->setValue (kKeyBookmarks, _bookmarks.joinIntoString ("|"));
        _settings->saveIfNeeded();
    }
    RebuildPlacesMenu();
    UpdateBookmarkButtonState();
}

void FileBrowserContent::OpenEntry (int row)
{
    // 插件库里双击（或回车）= 把这个插件加到当前轨道。
    // 文件模式下的"进入目录 / 导入音频"逻辑保持不变。
    if (_mode == Mode::kPlugins)
    {
        if (row >= 0 && row < (int) _entries.size())
        {
            const auto& e = _entries[(size_t) row];
            if (OnPluginChosen)
                OnPluginChosen (e.file.getFullPathName(), e.file.getFileName());
            else
                ShowHint (u8"当前没有可添加插件的轨道 —— 先在主窗口选中一条轨道");
        }
        return;
    }

    if (row < 0 || row >= (int) _entries.size())
        return;

    const auto entry = _entries[(size_t) row];
    if (entry.is_dir)
    {
        SetDirectory (entry.file);
        return;
    }
    if (entry.is_plugin)
    {
        ShowHint (juce::String (u8"把 ") + entry.file.getFileName()
                  + juce::String (u8" 拖到节点图窗口即可加载"));
        return;
    }
    if (entry.is_audio)
    {
        if (_owner.OnImportAudioFile)
            _owner.OnImportAudioFile (entry.file);
        else
            ShowHint (juce::String (u8"没有可用的导入目标（先新建一条音频轨）"));
        return;
    }
#if AUGUST_VST2_ENABLED
        ShowHint (juce::String (u8"这个文件不能拖到轨道/节点图（只有音频、.sf2 与插件文件可以）"));
#else
        ShowHint (juce::String (u8"这个文件不能拖到轨道/节点图（只有音频、.sf2 与插件文件可以）"));
#endif
}

juce::StringArray FileBrowserContent::GetDraggablePaths (int fallback_row) const
{
    juce::StringArray paths;

    auto add_row = [this, &paths] (int row)
    {
        if (row < 0 || row >= (int) _entries.size())
            return;
        const auto& entry = _entries[(size_t) row];
        if (CanDragOut (entry))
            paths.addIfNotAlreadyThere (entry.file.getFullPathName());
    };

    const auto selected = _list.getSelectedRows();
    if (selected.size() == 0 || ! selected.contains (fallback_row))
    {
        // 拖动一个"未选中"的行 = 只拖它自己（与资源管理器一致）。
        add_row (fallback_row);
        return paths;
    }

    for (int i = 0; i < selected.size(); ++i)
        add_row (selected[i]);
    return paths;
}

void FileBrowserContent::CommitTypedPath()
{
    const auto typed = _path_editor.getText().trim().unquoted();
    if (typed.isEmpty())
    {
        RestorePathText();
        _path_editor.giveAwayKeyboardFocus();
        return;
    }
    juce::File target (typed);
    if (target.isDirectory())
    {
        SetDirectory (target);
    }
    else if (target.existsAsFile())
    {
        SetDirectory (target.getParentDirectory());
        ShowHint (juce::String (u8"已定位到文件所在目录：") + target.getFileName());
    }
    else
    {
        ShowHint (juce::String (u8"目录不存在：") + typed);
        RestorePathText();
    }
    _path_editing = false;
    _path_editor.giveAwayKeyboardFocus();
}

void FileBrowserContent::RestorePathText()
{
    if (_mode != Mode::kFiles)
        return;
    _path_editing = false;
    _path_editor.setText (_owner.GetCurrentDirectory().getFullPathName(),
                          juce::dontSendNotification);
}

void FileBrowserContent::ShowHint (const juce::String& text)
{
    // 插件库模式下 `_hint_label` 是隐藏的（底行让给了扫描状态）——
    // 提示必须写到那个正在显示的标签上，否则用户看不到（“点了没反应”的典型成因）。
    if (_mode == Mode::kPlugins)
    {
        _scan_status.setText (text, juce::dontSendNotification);
        return;
    }
    _hint_label.setText (text, juce::dontSendNotification);

    // 临时提示（"无法试听：…"、"已停止试听"）3.5 秒后回到默认那句，
    // 否则一句错误/状态会一直挂在底栏，看起来像"卡在那里"。
    const bool is_default = _default_hint.isEmpty() || text == _default_hint;
    _hint_reset_ms = is_default ? 0.0
                                : (double) juce::Time::getMillisecondCounter() + 3500.0;
    if (! is_default && ! isTimerRunning())
        startTimer (600);
}

void FileBrowserContent::SetDirectory (const juce::File& dir)
{
    if (! dir.isDirectory())
    {
        ShowHint (juce::String (u8"目录不存在：") + dir.getFullPathName());
        return;
    }

    // （C19）：把这次跳转记进目录历史（后退/前进）。历史导航本身
    // 不再入栈，否则一点后退就把"未来"冲掉、还多出重复项。
    if (! _navigating_history)
    {
        if (_history_index < 0)
        {
            // 首次跳转：把"出发目录"也记进去，这样能一路后退回起点。
            _history.clear();
            _history.add (_owner.GetCurrentDirectory());
            _history_index = 0;
        }
        if (dir != _history[_history_index])
        {
            // 从当前位置往后的"前进"记录作废，再压入新目录。
            juce::Array<juce::File> trimmed;
            for (int i = 0; i <= _history_index; ++i)
                trimmed.add (_history[i]);
            trimmed.add (dir);
            _history = trimmed;
            _history_index = _history.size() - 1;
        }
    }
    UpdateHistoryButtons();

    _owner.SetCurrentDirectory (dir);
    if (_settings != nullptr)
    {
        _settings->setValue (kKeyLastDir, dir.getFullPathName());
        _settings->saveIfNeeded();
    }
    UpdateBookmarkButtonState();

    // 换了目录 —— 正在试听的东西跟这个目录无关了，停掉；
    // 递归搜索的结果也作废（否则列表里全是上一个目录的文件）。
    if (_preview != nullptr && _preview->IsPlaying())
        _preview->Stop();
    _preview_file = juce::File();
    CancelSearch();
    _filter_debounce = false;
    _filter.clear();

    Refresh();
}

int FileBrowserContent::getNumRows()
{
    return (int) _entries.size();
}

juce::Component* FileBrowserContent::refreshComponentForRow (int row, bool is_selected,
                                                             juce::Component* existing)
{
    if (auto* row_component = dynamic_cast<FileRowComponent*> (existing))
    {
        row_component->SetRow (row, is_selected);
        return row_component;
    }
    delete existing;
    auto* row_component = new FileRowComponent (*this, row);
    row_component->SetRow (row, is_selected);
    return row_component;
}

//==============================================================================
FileBrowserWindow::FileBrowserWindow (std::function<void()> on_closed)
    : juce::DocumentWindow (juce::String (u8"文件管理器 · August"), august::ui::Theme::GetWindowBackground(),
                            juce::DocumentWindow::allButtons),
      _on_closed (std::move (on_closed))
{
    setUsingNativeTitleBar (false);   // 统一深色自绘标题栏
    setResizable (true, true);

    // 上次离开的目录优先（用户多数时候是在同一个素材目录里反复拖）。
    juce::File start;
    if (auto settings = OpenSettings())
    {
        const auto last = settings->getValue (kKeyLastDir);
        if (last.isNotEmpty())
            start = juce::File (last);
    }
    if (! start.isDirectory())
        start = juce::File::getSpecialLocation (juce::File::userHomeDirectory);
    if (! start.isDirectory())
        start = juce::File::getSpecialLocation (juce::File::userDesktopDirectory);
    if (! start.isDirectory())
        start = juce::File::getCurrentWorkingDirectory();
    _current_dir = start;

    _content = new FileBrowserContent (*this);
    setContentOwned (_content, true);
    setSize (520, 560);
    RefreshTitle();
}

FileBrowserWindow::~FileBrowserWindow() = default;

void FileBrowserWindow::SetDedicatedMode (bool plugins)
{
    if (_content != nullptr)
        _content->SetDedicatedMode (plugins);
}

void FileBrowserWindow::RescanPlugins()
{
    if (_content != nullptr)
        _content->StartPluginScan();
}

void FileBrowserWindow::closeButtonPressed()
{
    // 【·退出时堆损坏修复】必须**延迟**销毁！
    // 本工程其余 6 个窗口（PianoRoll / NodeGraph / Pattern / Automation / Env /
    // GroupManager）都写成 `MessageManager::callAsync([on_closed]{...})`，只有本窗口
    // 是同步调用 `_on_closed()`；而 MainComponent 给的 `_on_closed` 里做的是
    // `_file_browser_window.reset()` —— 等于**在窗口自己的回调里 delete 自己**。
    // JUCE 在 `closeButtonPressed()` 返回后仍会继续使用该窗口对象（原生标题栏按钮
    // 的消息处理链路还在栈上），于是后续访问的是已释放内存。
    // 用户看到的就是退出时的：
    // HEAP CORRUPTION DETECTED: after Normal block (#1483) ...
    // wrote to memory after end of heap buffer
    // （破坏发生在关闭文件管理器窗口的那一刻，但 CRT 直到进程退出才检测到。）
    // 窗口只是隐藏（不是销毁），必须显式停掉试听与搜索线程。
    if (_content != nullptr)
        _content->StopPreview();

    if (_on_closed)
        juce::MessageManager::callAsync ([on_closed = _on_closed] { on_closed(); });
}

void FileBrowserWindow::DebugSetPathText (const juce::String& text)
{
    if (_content != nullptr)
        _content->DebugSetPathText (text);
}
juce::String FileBrowserWindow::DebugGetPathText() const
{
    return _content != nullptr ? _content->DebugGetPathText() : juce::String();
}
void FileBrowserWindow::DebugCommitTypedPath()
{
    if (_content != nullptr)
        _content->DebugCommitTypedPath();
}
bool FileBrowserWindow::DebugHasPreviewPlayer() const noexcept
{
    return _content != nullptr && _content->DebugHasPreviewPlayer();
}

bool FileBrowserWindow::DebugIsCategoryCollapsed() const
{
    return _content != nullptr && _content->DebugIsCategoryCollapsed();
}
void FileBrowserWindow::DebugSetCategoryCollapsed (bool collapsed)
{
    if (_content != nullptr)
        _content->DebugSetCategoryCollapsed (collapsed);
}
int FileBrowserWindow::DebugGetCategoryWidth() const
{
    return _content != nullptr ? _content->DebugGetCategoryWidth() : 0;
}
int FileBrowserWindow::DebugGetListWidth() const
{
    return _content != nullptr ? _content->DebugGetListWidth() : 0;
}

void FileBrowserWindow::SetPreviewPlayer (AudioFilePreview* preview)
{
    if (_content != nullptr)
        _content->SetPreviewPlayer (preview);
}

void FileBrowserWindow::SetCurrentDirectory (const juce::File& dir)
{
    if (! dir.isDirectory())
        return;
    _current_dir = dir;
    RefreshTitle();
    if (OnDirectoryChanged)
        OnDirectoryChanged (dir);
}

void FileBrowserWindow::RestoreDirectoryState (const juce::File& dir)
{
    if (! dir.isDirectory())
        return;
    if (_content != nullptr)
        _content->NavigateToDirectoryExternal (dir);
}

void FileBrowserWindow::RefreshTitle()
{
    const auto name = _current_dir.getFileName();
    setName (name.isEmpty() ? juce::String (u8"文件管理器")
                            : juce::String (u8"文件管理器 · ") + name);
}

} // namespace august
