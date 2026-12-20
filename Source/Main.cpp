#include <JuceHeader.h>
#include "MainComponent.h"
#include "UI/AugustLookAndFeel.h"   // 第 79 轮：按钮外观
#include "UI/UiAnim.h"
#include "AppLog.h"
#include "AppSettings.h"

#include "Audio/AudioEngine.h"
#include "Mcp/McpServer.h"
#include "Mcp/McpSession.h"
#include "Model/ProjectModel.h"

#include <atomic>
#include <memory>
#include <thread>

namespace august {

//==============================================================================
class AugustApplication final : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return "August"; }
    const juce::String getApplicationVersion() override { return "0.1.0"; }
    bool moreThanOneInstanceAllowed() override { return true; }

    void initialise (const juce::String& commandLine) override
    {
        ignoreUnused (commandLine);
        AppLog::Init();
        AppLog::CheckHeap ("01: AppLog::Init 之后（JUCE 初始化完成）");

        const auto params = getCommandLineParameterArray();

        // 第 61 轮（用户："开始搞 MCP"）：`August.exe --mcp [工程.jhost]`
        //   → 不建窗口，把这个进程变成一个 MCP 服务端（stdio 传输）。
        //   对客户端来说"像调用一个命令行工具"，不需要装任何运行时。
        if (StartMcpModeIfRequested (params))
            return;

        // 第 79 轮（用户要求"两个对角方角 + 更小的圆角"）：装一次默认 LookAndFeel，
        // 之后所有窗口的按钮都用同一套形状（不用逐个窗口设置）。
        _look_and_feel = std::make_unique<august::ui::AugustLookAndFeel>();
        juce::LookAndFeel::setDefaultLookAndFeel (_look_and_feel.get());

        _main_window.reset (new MainWindow (getApplicationName()));
        AppLog::CheckHeap ("99: MainWindow 构造完成（窗口可见）");

        // 第 27 轮：支持 `August.exe <工程.jhost>`（双击 .jhost 打开也走这条路）。
        // 用 getCommandLineParameterArray() 而不是自己 split —— 它会正确处理
        // 带空格的路径；Windows 传来的参数可能带引号，所以要去掉。
        if (! params.isEmpty())
        {
            const juce::File project (params[0].unquoted().trim());
            if (project.existsAsFile())
                if (auto* main_component =
                        dynamic_cast<MainComponent*> (_main_window->getContentComponent()))
                    main_component->OpenProjectFileOnStartup (project);
        }
    }

    void shutdown() override
    {
        ShutdownMcpMode();
        _main_window.reset();

        // 先撤掉默认 LookAndFeel，再销毁它 —— 否则残余组件析构时会用到悬垂指针。
        juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
        _look_and_feel.reset();
    }

    void systemRequestedQuit() override
    {
        quit();
    }

private:
    //==========================================================================
    // MCP 模式（headless）
    //==========================================================================
    struct McpHost
    {
        std::unique_ptr<ProjectModel> model;
        std::unique_ptr<AudioEngine> engine;
        std::unique_ptr<mcp::McpSession> session;
        std::unique_ptr<mcp::McpServer> server;
        std::thread thread;
        // 读循环是否已经正常结束（EOF）。决定 shutdown 是 join 还是 detach。
        std::atomic<bool> loop_finished { false };
    };

    bool StartMcpModeIfRequested (const juce::StringArray& params)
    {
        int flag_index = -1;
        for (int i = 0; i < params.size(); ++i)
            if (params[i].trim().equalsIgnoreCase ("--mcp"))
                flag_index = i;

        if (flag_index < 0)
            return false;

        _mcp_host = std::make_unique<McpHost>();

        // ① 模型（MCP 是"宿主的一个入口"：用同一套 ProjectModel，而不是另造数据通路）
        _mcp_host->model = std::make_unique<ProjectModel>();

        // ② 可选工程文件：`--mcp D:\xxx.jhost`
        //    · 文件存在 → 载入；
        //    · 文件不存在但后缀是 .jhost → 当作**保存目标**（"用这个路径开工"，
        //      否则客户端第一条 project_save 就会被 no_path 挡回来）。
        juce::File project;
        bool loaded_ok = false;
        for (int i = flag_index + 1; i < params.size(); ++i)
        {
            const auto candidate = juce::File (params[i].unquoted().trim());
            if (candidate.existsAsFile() || candidate.hasFileExtension ("jhost"))
            {
                project = candidate;
                break;
            }
        }

        if (project.existsAsFile())
        {
            const auto error = _mcp_host->model->LoadFromFile (project);
            if (error.isNotEmpty())
            {
                AppLog::Log ("mcp: 载入工程失败 " + project.getFullPathName()
                             + " -> " + error);
                // 载入失败仍然保留路径：用户可以 project_save 覆盖它，或另存。
            }
            else
            {
                // 引擎还没建（在 ③ 里建），所以重建快照要延后到那儿做 —— 见③。
                loaded_ok = true;
                AppLog::Log ("mcp: 已载入工程 " + project.getFullPathName());
            }
        }
        else if (project != juce::File())
        {
            AppLog::Log ("mcp: 保存目标 = " + project.getFullPathName()
                         + "（文件还不存在，第一次 project_save 时创建）");
        }

        // ③ 音频引擎：只为了 transport/meter 这类状态读取（**不开设备、不建插件**）。
        _mcp_host->engine = std::make_unique<AudioEngine> (*_mcp_host->model);

        // ★ 第 64 轮修的**真 bug**：`--mcp 工程.jhost` 只 LoadFromFile 而**不同步节点图**
        //   —— 乐器节点（哪怕是内置的 August Instrument）没有实例化，引擎快照里没有
        //   发声源，于是 `analysis_*` 一律报"整首没声音"、`export_audio` 导出静音，
        //   而模型里音符明明都在（用界面打开是有声的）。
        //
        //   正确收尾 = `ReloadPluginsFromModel()`（它内部 SyncTrackToMixGraph 建图 +
        //   末尾 RebuildPlaybackSnapshot）。但它**会加载第三方 VST3**，headless 里要避开。
        //   所以先扫一遍：工程里只要没有第三方插件节点就走完整重建；有则退化为
        //   "只解码音频片段 + 重建快照"，并如实记一条警告。
        if (loaded_ok)
        {
            bool has_third_party = false;
            for (const auto& track : _mcp_host->model->GetTracksTree())
            {
                const int track_id = (int) track.getProperty (juce::Identifier ("id"), 0);
                const auto* graph = _mcp_host->model->GetTrackGraph (track_id);
                if (graph == nullptr)
                    continue;
                for (const auto& entry : graph->GetNodes())
                    if (entry.second.plugin.IsSet() && ! entry.second.plugin.IsBuiltin())
                        has_third_party = true;
            }

            if (! has_third_party)
            {
                _mcp_host->engine->ReloadPluginsFromModel();
                AppLog::Log ("mcp: 节点图已同步 + 播放快照已重建（否则分析/导出会是静音）");
            }
            else
            {
                _mcp_host->engine->ReloadAudioClipsFromModel();
                _mcp_host->engine->RebuildPlaybackSnapshot();
                AppLog::Log ("mcp: 工程含第三方插件 → headless 不加载它们；"
                             "带插件的轨道在分析/导出里可能发不出声（界面里正常）");
            }
        }

        _mcp_host->session = std::make_unique<mcp::McpSession> (*_mcp_host->model,
                                                                _mcp_host->engine.get());
        if (project != juce::File())
            _mcp_host->session->SetProjectPath (project);

        _mcp_host->server = std::make_unique<mcp::McpServer> (*_mcp_host->session);
        _mcp_host->server->RegisterBuiltinTools();

        // ④ 读循环放后台线程；每条请求在消息线程执行（见 McpServer）。
        auto* host = _mcp_host.get();
        auto* server = host->server.get();
        host->thread = std::thread ([host, server]
        {
            server->RunStdioLoop();
            host->loop_finished.store (true);

            // 客户端关了管道 = 这次会话结束 → 整个进程退出
            // （stdio 模式的语义就是"一个客户端一个进程"）。
            juce::MessageManager::callAsync ([]
            {
                if (auto* app = JUCEApplication::getInstance())
                    app->quit();
            });
        });

        AppLog::Log ("mcp: 已进入 stdio 模式（" + juce::String (host->server->GetTools().GetNumTools())
                     + " 个工具，工程 = "
                     + (project != juce::File() ? project.getFullPathName()
                                                : juce::String ("<空工程>"))
                     + "）");
        return true;
    }

    void ShutdownMcpMode()
    {
        if (_mcp_host == nullptr)
            return;

        if (_mcp_host->server != nullptr)
            _mcp_host->server->RequestStop();

        if (_mcp_host->thread.joinable())
        {
            if (_mcp_host->loop_finished.load())
            {
                // 正常路径（EOF 后退出）：线程马上就结束，可以安全 join + 销毁。
                _mcp_host->thread.join();
                _mcp_host.reset();
                return;
            }

            // 异常路径（进程要退了但读线程还阻塞在 stdin）：detach 并**故意不销毁**
            // MCP 对象 —— 销毁会和"阻塞读返回后继续用 this"竞争。进程立刻结束，
            // 内存由操作系统回收，比 use-after-free 安全得多。
            _mcp_host->thread.detach();
            (void) _mcp_host.release();
        }
    }

    //==========================================================================
    class MainWindow final : public juce::DocumentWindow
    {
    public:
        MainWindow (juce::String name)
            : juce::DocumentWindow (name,
                                    juce::Desktop::getInstance().getDefaultLookAndFeel()
                                        .findColour (juce::ResizableWindow::backgroundColourId),
                                    juce::DocumentWindow::allButtons)
        {
            setUsingNativeTitleBar (false);   // 第 105 轮：统一深色自绘标题栏
            setContentOwned (new MainComponent(), true);

           #if JUCE_IOS || JUCE_ANDROID
            setFullScreen (true);
           #else
            setResizable (true, true);
            // 第 46 轮（用户要求）：**默认全屏启动**，可在"设置 → 主输出"里关掉。
            if (GetFullscreenOnStartupSetting())
                setFullScreen (true);
            else
            {
                const auto win_size = august::GetUiWindowSize();   // 第 125 轮
                centreWithSize (win_size.x, win_size.y);
            }
           #endif

            // 第 74 轮：启动淡入（全屏/窗口都适用）。
            august::ui::ShowWindowFaded (*this, 220);
        }

        // 第 140 轮（用户："按下试听键的同时最小化窗口，声音不停止"）：
        // 最小化 / 窗口失去激活时，把还在响的试听音收掉（mouseUp 不会再来）。
        void minimisationStateChanged (bool isNowMinimised) override
        {
            juce::DocumentWindow::minimisationStateChanged (isNowMinimised);
            if (isNowMinimised)
                if (auto* mc = dynamic_cast<MainComponent*> (getContentComponent()))
                    mc->ReleasePreviewNotes();
        }

        void activeWindowStatusChanged() override
        {
            juce::DocumentWindow::activeWindowStatusChanged();
            if (! isActiveWindow())
                if (auto* mc = dynamic_cast<MainComponent*> (getContentComponent()))
                    mc->ReleasePreviewNotes();
        }

        void closeButtonPressed() override
        {
            // 第 83 轮 A4：有未保存改动时先问「保存 / 不保存 / 取消」，不能直接 quit。
            // 模型通过 MainComponent 的 public DebugModel() 取（本轮不改 MainComponent.h，
            // 没有更合适的正式 getter）；dirty 由 ProjectModel 的 ValueTree 监听维护。
            auto* main_component = dynamic_cast<MainComponent*> (getContentComponent());
            auto* model = (main_component != nullptr) ? &main_component->DebugModel() : nullptr;
            if (model == nullptr || ! model->IsProjectDirty())
            {
                JUCEApplication::getInstance()->systemRequestedQuit();
                return;
            }

            auto* alert = new juce::AlertWindow (
                juce::String (u8"未保存的改动"),
                juce::String (u8"当前工程有未保存的改动，退出前要保存吗？"),
                juce::MessageBoxIconType::QuestionIcon);
            alert->addButton (juce::String (u8"保存"), 1,
                              juce::KeyPress (juce::KeyPress::returnKey));
            alert->addButton (juce::String (u8"不保存"), 2);
            alert->addButton (juce::String (u8"取消"), 0,
                              juce::KeyPress (juce::KeyPress::escapeKey));
            alert->enterModalState (
                true,
                juce::ModalCallbackFunction::create ([model] (int result)
                {
                    if (result == 1)
                    {
                        // 第 83 轮 A4：选「保存」交给宿主注入的保存流程，
                        // 保存成功后由它收尾退出（不在这里同步 quit）。
                        if (model->OnSaveBeforeQuit)
                            model->OnSaveBeforeQuit();
                    }
                    else if (result == 2)
                    {
                        // 第 83 轮 A4：不在弹窗回调里同步销毁窗口链 —— 用 callAsync
                        // 推到下一次消息循环再退出，避免踩正在销毁的 AlertWindow。
                        juce::MessageManager::callAsync ([]
                        {
                            if (auto* app = JUCEApplication::getInstance())
                                app->quit();
                        });
                    }
                    // result == 0 = 取消：什么都不做，留在工程里。
                }),
                true);
        }

    private:
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainWindow)
    };

    std::unique_ptr<MainWindow> _main_window;
    std::unique_ptr<august::ui::AugustLookAndFeel> _look_and_feel;
    std::unique_ptr<McpHost> _mcp_host;
};

} // namespace august

START_JUCE_APPLICATION (august::AugustApplication)
