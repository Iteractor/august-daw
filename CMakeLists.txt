cmake_minimum_required(VERSION 3.22)

project(August VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/W4 /utf-8)
else()
    add_compile_options(-Wall -Wextra)
endif()

# 第 14 轮：替换 juce_recommended_config_flags（其注入 /EHsc，与 SEH 防护需要的
# /EHa 冲突——/EHsc 不展开 C++ 栈，插件崩溃后 JUCE 图内 callback lock 永占 =
# 下块死锁）。本库等价内容但用 /EHa（SEH 异常触发 C++ 栈展开，锁正常释放）。
add_library(august_config_flags INTERFACE)
if(MSVC)
    target_compile_options(august_config_flags INTERFACE
        $<IF:$<CONFIG:Debug>,/Od,/Ox> /MP /EHa)
    if(NOT (POLICY CMP0141 AND NOT CMP0141-NEW))
        target_compile_options(august_config_flags INTERFACE $<IF:$<CONFIG:Debug>,/Zi,>)
    endif()
endif()

# JUCE 8 安装目录：优先 -DJUCE_INSTALL_DIR=...，其次同名环境变量；
# 都没有时仅在 third_party/JUCE 已存在时回退，否则明确报错（本仓库不附带 JUCE 源码）。
if(NOT JUCE_INSTALL_DIR OR "${JUCE_INSTALL_DIR}" STREQUAL "")
    if(DEFINED ENV{JUCE_INSTALL_DIR} AND NOT "$ENV{JUCE_INSTALL_DIR}" STREQUAL "")
        set(JUCE_INSTALL_DIR "$ENV{JUCE_INSTALL_DIR}")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/JUCE")
        set(JUCE_INSTALL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/JUCE")
    else()
        message(FATAL_ERROR "未找到 JUCE 8：请传 -DJUCE_INSTALL_DIR=<含 JUCEConfig.cmake 的目录>，或设置同名环境变量（本仓库不附带 JUCE 源码）。")
    endif()
endif()
set(JUCE_INSTALL_DIR "${JUCE_INSTALL_DIR}" CACHE PATH "JUCE 8 install directory (contains JUCEConfig.cmake)")
set(CMAKE_PREFIX_PATH ${CMAKE_PREFIX_PATH} "${JUCE_INSTALL_DIR}")
find_package(JUCE CONFIG REQUIRED)

# 第 23 轮（用户要求"拆分超长文件"）：AudioEngine.cpp 原先 4000+ 行，
# 现在按职责拆成多个翻译单元。这里集中定义一次，供所有需要 AudioEngine 的
# 目标复用，避免多处清单各自维护、容易漏文件。
set(AUGUST_AUDIO_SOURCES
    Source/Audio/AudioEngine.cpp            # 核心：构造/析构 + 模型变更监听
    Source/Audio/AudioEnginePlugins.cpp     # 插件加载/卸载/状态往返
    Source/Audio/AudioEngineMidi.cpp        # 音符调度（每轨每块 MIDI 事件）
    Source/Audio/AudioEngineAudition.cpp    # 片段试听
    Source/Audio/AudioFilePreview.cpp       # 第 71 轮：文件浏览器试听（解码进内存 + 混进主输出）
    Source/Audio/AudioEngineRouteSync.cpp   # 模型 -> 混音图同步 + 片段装载
    Source/Audio/AudioEngineSnapshot.cpp    # 播放快照 + 自动化
    Source/Audio/AudioEngineTrackParams.cpp # 轨道推子/声像/可听性 + pattern 展开
    Source/Audio/AudioEngineDevice.cpp
    Source/Audio/AudioEngineInput.cpp        # 输入链路：MIDI 输入 / 节拍器（第 26 轮）      # 设备生命周期 + 健康自愈 + 波形
    Source/Audio/AudioEngineTestHooks.cpp   # 离线确定性渲染测试钩子
    Source/Audio/AudioEngineTransport.cpp   # 播放头 / 焦点模式 / 循环区间
    Source/Audio/AudioEngineExport.cpp      # 离线导出
    Source/Audio/Mp3Export.cpp              # 第 178 轮：MP3 导出（查找外部 LAME 编码器）
    Source/Mix/TimeStretchVocoder.cpp        # 音频片段时间伸缩（离线变速）
    Source/Audio/AudioEngineLoudness.cpp    # 第 146 轮：LUFS / 真峰值 / LRA 测量
    Source/Audio/AudioEngineFreeze.cpp      # 第 146 轮：冻结 / 冻结轨播放
    Source/AppSettings.cpp                  # 应用级设置（第 33 轮：MIDI 设备 / 力度曲线 / CC 映射）
    Source/AppLog.cpp
    Source/ShortcutActions.cpp
    # 第 58 轮：插件库（扫描所有 VST3 + 按类别归并）。
    Source/Plugins/PluginLibrary.cpp
    Source/Plugins/PluginDragHint.cpp        # 第 79 轮：拖拽时带上插件名
    Source/UI/ManualButton.cpp               # 第 79 轮：各窗口的「书」按钮
    Source/UI/ManualLink.cpp                 # 第 79 轮：全局打开说明书回调
    Source/UI/AugustLookAndFeel.cpp          # 第 79 轮：按钮两个对角方角
    Source/UI/Theme.cpp                      # 主题（界面辅助文件依赖）
)

# 第 61 轮：MCP 服务端（宿主自带，编进 exe；`August.exe --mcp` 起 stdio 服务）。
#   · McpServer        = 协议层（JSON-RPC 2.0：initialize / tools/list / tools/call）
#   · McpToolRegistry  = 工具注册表 + 统一包装（永不把异常抛给协议层）
#   · McpToolsRead     = 只读工具（P1）
set(AUGUST_MCP_SOURCES
    Source/Mcp/McpServer.cpp
    Source/Mcp/McpToolRegistry.cpp
    Source/Mcp/McpToolsRead.cpp
    Source/Mcp/McpToolsWrite.cpp
    Source/Mcp/McpToolsRender.cpp
    Source/Mcp/McpToolsAnalysis.cpp
    Source/Mcp/McpToolsWeb.cpp
    Source/Mcp/McpAudioAnalysis.cpp
    Source/Mcp/McpTcpServer.cpp
    # 第 66 轮（用户："现在 AI 知道电脑上有什么插件吗"）：插件库感知 + 加载插件。
    Source/Mcp/McpToolsPlugins.cpp
    # 第 66 轮（用户："确保 AI 现在拥有独立作曲能力"）：复制 MIDI 片段成段落。
    Source/Mcp/McpToolsCompose.cpp
    Source/Mcp/McpToolsArrangement.cpp
)

# 第 66 轮（用户要求"做一个界面让用户可以和 AI 工具对话和指派任务"）：
#   · AiChatClient     = OpenAI 兼容 /chat/completions 的 HTTP + 响应解析（纯值类型，可 headless 测）；
#   · AiChatController = 多轮工具调用状态机（注入 PostFn / 工具执行器，可 headless 测）；
#   · AiChatWindow     = 聊天界面（只依赖上面两个 + 注入的三个回调）。
set(AUGUST_AI_SOURCES
    Source/Ai/AiChatClient.cpp
    Source/Ai/AiChatController.cpp
    Source/Ai/AiChatHistory.cpp
    Source/UI/AiChatWindow.cpp
)

# 第 23 轮：ProjectModel.cpp 原先 3361 行，同样按职责拆分（纯代码搬家）。
set(AUGUST_PROJECT_MODEL_SOURCES
    Source/Model/ProjectModel.cpp               # 核心：构造 + 工程参数 + 轨道/节点图 + 属性监听
    Source/Model/ProjectModelRouting.cpp        # 组 / 组路由 / 模块 / 轨道属性
    Source/Model/ProjectModelClips.cpp          # 片段与音符编辑
    Source/Model/ProjectModelPattern.cpp        # 自动化曲线 + pattern 内容 + 监听器注册
    Source/Model/ProjectModelSerialization.cpp  # JSON 读写（SaveToFile / LoadFromFile）
    Source/Model/ProjectModelTempo.cpp
    Source/Model/ClipClipboard.cpp
    Source/Model/MacroExpression.cpp
    Source/Model/MacroModel.cpp
    Source/Model/OperationLog.cpp
    Source/AppLog.cpp
    Source/AppSettings.cpp
    Source/ShortcutActions.cpp
)

juce_add_gui_app(August
    PRODUCT_NAME "August"
    COMPANY_NAME "August"
    VERSION "0.1.0"
    FORMATS CONSOLE
    NEEDS_MIDI_INPUT OFF
    COPY_PLUGIN_AFTER_BUILD OFF
)

juce_generate_juce_header(August)

target_sources(August PRIVATE
    Source/Main.cpp
    Source/MainComponent.cpp
    ${AUGUST_PROJECT_MODEL_SOURCES}
    ${AUGUST_AUDIO_SOURCES}
    ${AUGUST_MCP_SOURCES}
    ${AUGUST_AI_SOURCES}
    Source/UI/TransportBar.cpp
    # 第 54 轮：可折叠工具组（顶栏 / 钢琴窗工具条共用）。
    Source/UI/ToolGroup.cpp
    Source/UI/TrackListComponent.cpp
    Source/UI/LaneLayout.cpp
    Source/UI/NoteEditOps.cpp
    Source/UI/TimelineComponent.cpp
    Source/UI/PianoRollComponent.cpp
    Source/UI/NodeGraphEditor.cpp
    Source/UI/NodeGraphSelection.cpp       # 第 76 轮：节点多选/框选/复制/预设
    # 第 35 轮：统一旋钮手感（底部死区 / Shift 精调 / 滚轮 1% / 数值气泡）。
    Source/UI/AugustKnob.cpp
    Source/UI/GroupManagerWindow.cpp
    Source/UI/PatternEditorWindow.cpp
    Source/UI/AutomationEditorWindow.cpp
    Source/UI/EnvEditorWindow.cpp
    # 第 154 轮：内置乐器图形界面（采样器 / 3x Osc / SF2）。
    Source/UI/InstrumentWindow.cpp
    # 第 54 轮：音频片段编辑器（双击音频片段打开）。
    Source/UI/AudioClipEditorWindow.cpp
    # 第 55 轮：程序内使用说明书窗口。
    Source/UI/ManualWindow.cpp
    Source/UI/ManualBody.cpp                # 第 75 轮：说明书富文本排版
    Source/UI/FileBrowserWindow.cpp
    Source/UI/FileSearch.cpp             # 第 72 轮：递归搜索（纯函数，可测）
    Source/UI/SettingsWindow.cpp
    Source/UI/StartupPanel.cpp
    Source/UI/TabbedShell.cpp
    Source/UI/Theme.cpp
    Source/UI/ShortcutSettingsWindow.cpp
    Source/UI/SpaceKeyHandler.cpp
    Source/UI/DrumGridWindow.cpp
    Source/UI/HistoryPanelWindow.cpp
    Source/UI/MacroWindow.cpp
    Source/UI/MissingPluginDialog.cpp
    Source/UI/MixerOverviewWindow.cpp
    Source/UI/Sf2PresetBrowserWindow.cpp
    Source/UI/TimelineMinimap.cpp
    Source/Mix/MixModels.cpp
    Source/Mix/NodeGraphModel.cpp
    Source/Mix/MixNodes.cpp
    Source/Mix/MixNodesInternal.cpp
    Source/Mix/MixPitchDsp.cpp
    Source/Mix/MixPitchVocoder.cpp
    Source/Mix/MixEngine.cpp
    Source/Mix/MixProcDsp.cpp
    Source/Mix/Sf2Bank.cpp
    Source/Mix/TrackProcessors.cpp
    Source/Mix/MixInstrumentDsp.cpp
    Source/Mix/MixLog.cpp
    Source/MidiImport.cpp
    Source/MidiExport.cpp
    Source/Plugins/MissingPluginFinder.cpp
    # 第 39 轮：电脑键盘当钢琴（键位映射纯逻辑）。
    Source/KeyboardPiano.cpp
    Source/AppLog.cpp
)

# ============================================================================
# 第 58 轮（用户问：“现在 .exe 可以单文件运行吗”）：**静态 CRT**。
#
# 默认的 /MDd 会让 exe 依赖 MSVCP140D.dll / VCRUNTIME140D.dll，而这两个
# **只有装了 Visual Studio 的机器才有** —— 换一台干净的 Windows 就直接
# 报“找不到 MSVCP140D.dll”。改成静态 CRT 后，C++ 运行时被编进 exe，
# 剩下的依赖只有 Windows 自带的系统 DLL → **真正的单文件**。
#
# 只对 August 目标生效：静态 CRT 让 exe 可在干净 Windows 上单文件运行。
# 代价：产物体积变大（约 +3~5MB）。
# ============================================================================
if(MSVC)
    set_target_properties(August PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

target_include_directories(August PRIVATE Source)

target_compile_definitions(August PRIVATE JUCE_WEB_BROWSER=0)
# 启用 JUCE 内置软件 MP3 解码器（默认关闭，不启用则导入 MP3 后无声）。
target_compile_definitions(August PRIVATE JUCE_USE_MP3AUDIOFORMAT=1)
# 第 178 轮：启用 JUCE 的 LAME 编码器封装（导出 MP3 时调用用户自备的 lame.exe；
# 仓库不分发 LAME）。
add_compile_definitions(JUCE_USE_LAME_AUDIO_FORMAT=1)

target_link_libraries(August
    PRIVATE
        juce::juce_audio_devices
        juce::juce_audio_formats
        juce::juce_audio_processors
        juce::juce_audio_utils
        juce::juce_data_structures
        juce::juce_dsp
        juce::juce_gui_extra
    PUBLIC
        august_config_flags
        juce::juce_recommended_warning_flags)

if(MSVC)
    add_compile_options(/utf-8)
endif()

# VST3 插件宿主支持。
add_compile_definitions(JUCE_PLUGINHOST_VST3=1)

# 第 177 轮：VST2 宿主默认关闭（SDK 授权限制，仓库不分发 SDK 头）。
# 如需启用：cmake -DAUGUST_ENABLE_VST2=ON -DAUGUST_VST2_SDK_DIR=<含 pluginterfaces\vst2.x 的目录>
# 界面与扫描逻辑全部跟随这个开关（见 Source/BuildFeatures.h）。
option(AUGUST_ENABLE_VST2 "Enable VST2 hosting (requires your own VST2 SDK headers and Steinberg licence)" OFF)
set(AUGUST_VST2_SDK_DIR "" CACHE PATH "Directory containing pluginterfaces/vst2.x (only when AUGUST_ENABLE_VST2=ON)")
if(AUGUST_ENABLE_VST2)
    if(NOT EXISTS "${AUGUST_VST2_SDK_DIR}/pluginterfaces/vst2.x/aeffect.h")
        message(FATAL_ERROR "AUGUST_ENABLE_VST2=ON requires -DAUGUST_VST2_SDK_DIR=<dir with pluginterfaces/vst2.x>")
    endif()
    add_compile_definitions(JUCE_PLUGINHOST_VST=1)
    include_directories("${AUGUST_VST2_SDK_DIR}")
endif()
