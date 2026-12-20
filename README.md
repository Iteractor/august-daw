# August

August 是一个基于 [JUCE 8](https://juce.com/) 的 Windows 桌面 DAW（数字音频工作站）原型，使用 C++20 编写，采用 CMake 构建。

> 当前为开发阶段原型（v0.1.0），功能持续完善中。
> 由于开发者时间有限，本项目主要由生成式大语言模型辅助完成，仅用于个人学习与实验，不保证长期维护或生产可用。（详见AI_ASSISTANCE.md）

![August 主界面](docs/images/screenshot-main.png)

## 主要功能

- **顶栏**：BPM / 拍号（分子 1–127 直接输入）、播放/停止、工程保存/加载（`.jhost`）、混音导出（WAV / OGG / MP3）、节拍器、波形监视、快捷键自定义
- **轨道与时间线**：音频轨、乐器轨、组轨（混音总线）、Pattern 轨；音频片段导入（WAV/MP3/FLAC/OGG）/切割/淡入淡出/相位反转/音量/变速变调；MIDI 片段与钢琴窗；撤销/重做
- **钢琴窗**：绘制/移动/改长音符、框选群组编辑、量化/切分/人性化、力度/表情、和弦分组、跟拍滚动、试听
- **鼓机 / Pattern 编辑器**：步进网格、每格触发完整采样、嵌套音频轨道
- **节点图**：每轨独立信号链（音源 → 效果器 → 推子 → 输出 → 组/Master），可拖拽连线、自动排版、环路保护；支持 VST3 插件节点
- **内置乐器**：3x Osc（三振荡器）、Bit Invader（手绘波表）、内置音色（SF2 引擎，可载入外部 `.sf2` 音色库）、采样器
- **内置效果器**：EQ 三段均衡、压缩器、混响、**限幅器（Limiter）**；推子（音量 0%–200% / 声像 / 音高）
- **混音与导出**：轨道推子/电平表/静音独奏/录音臂；离线渲染导出（WAV / OGG / MP3）、分轨导出、响度（LUFS）标准化、导出限幅器、渲染循环片段/选中片段到新轨
- **AI 助手与 MCP**：可选接入任意 OpenAI 兼容服务（DeepSeek / OpenAI / 本地 Ollama / LM Studio），通过内置 MCP 工具读写当前工程；也可作为 MCP 服务端供外部客户端调用（默认不执行删除类操作）
- **界面**：标签页式工作区、可自定义浏览器布局与命名布局方案、深色/浅色主题、中文界面与内置使用说明书（`F1` / `Ctrl+H`）

## 构建

### 环境要求

- Windows 10/11（x64）
- Visual Studio 2022（MSVC，含 Windows SDK）
- CMake ≥ 3.22
- JUCE 8（需要先安装 JUCE 并生成 `JUCEConfig.cmake`，例如通过 JUCE 的 CMake `install` 目标）

### 编译

```bat
cmake -B build -G "Visual Studio 17 2022" -A x64 ^
      -DJUCE_INSTALL_DIR="D:/path/to/JUCE-install"
cmake --build build --config Debug --target August
```

- `JUCE_INSTALL_DIR` 也可以不传：CMake 会读取同名环境变量；若也找不到，配置阶段会报错提示（本仓库不附带 JUCE 源码）。
- 可执行文件输出在 `build/August_artefacts/Debug/August.exe`（Release 同理）。
- 程序运行时会从 `docs/` 读取使用说明书（`使用说明书-各界面详解.md`）与 MCP 使用说明（`MCP使用说明.md`），请保持 `docs/` 与可执行文件的相对位置，或把 `docs/` 复制到程序目录旁。
- 仓库还附带 `build/cc.sh`、`build/link.sh`、`build/release.sh`、`build/stale.py` 四个手工构建脚本。运行前需设置 `JUCE_INSTALL_DIR` 或 `JUCE_MODULES_DIR`；MSVC 与 SDK 路径可用 `VCDIR`、`SDK`、`SDKVER` 覆盖。这些脚本沿用已有的 JuceLibraryCode 与资源库，新用户建议优先使用上面的 CMake 步骤。

## 使用

1. 启动后在开始界面新建或打开工程；左侧轨道栏可添加音频轨 / 乐器轨 / 组 / Pattern 轨。
2. 音频轨：在时间线空白处左键导入音频片段；乐器轨：右键轨道行加载 VST3 插件或内置乐器，再添加 MIDI 片段编辑音符。
3. 节点图（`R`）：调整每轨信号链、插入效果器与推子。
4. 更多操作请查看程序内使用说明书（`F1`），或阅读 [`docs/使用说明书-各界面详解.md`](docs/使用说明书-各界面详解.md)。

## 目录结构

```
Source/            应用源码（MainComponent、Model、Audio、Mix、UI、Ai、Mcp、Plugins）
build/             手工构建脚本（构建产物不入库）
docs/              使用说明书、内置插件手册、MCP 说明
third_party/       第三方说明（VST2 SDK 未随仓库分发）
CMakeLists.txt     构建配置
```

更多文档：

- [`docs/使用说明书-各界面详解.md`](docs/使用说明书-各界面详解.md) —— 各界面、快捷键与工作流
- [`docs/MCP使用说明.md`](docs/MCP使用说明.md) —— MCP 接入说明
- [`docs/AI-内置插件手册.md`](docs/AI-内置插件手册.md) —— 内置插件参考

## 已知限制

- 仅提供 Windows 构建配置（源码主体为跨平台 JUCE 代码，其他平台未验证）。
- 默认构建不支持 VST2：未随仓库分发 VST2 SDK，软件界面中也不显示任何 VST2 入口或文案。如自行取得 Steinberg 许可与 SDK 头，可用 CMake 选项 `-DAUGUST_ENABLE_VST2=ON -DAUGUST_VST2_SDK_DIR=<SDK 目录>` 启用 VST2 构建（说明见 `Source/BuildFeatures.h`），届时节点图菜单会单独出现「加载 VST2 插件…」。VST3 插件需要用户自行安装并拥有相应授权。
- 导出 MP3 需要本机有 LAME 编码器：本仓库不分发 `lame.exe`。可自行下载 LAME，把 `lame.exe` 放到程序所在目录或加入系统 PATH，也可以在第一次导出 MP3 时通过文件选择框指定（软件会记住位置）。MP3 导入/播放不需要 LAME（内置解码器已启用）。
- 音频与 MIDI 以实时演奏/离线渲染为主，暂不支持 MIDI 输出到外部设备。

## 许可证

本项目以 **GNU Affero General Public License v3.0（AGPL-3.0）** 发布，详见 [`LICENSE`](LICENSE)。

- Copyright (C) 2026 August contributors
- 源码仓库：https://github.com/Iteractor/august-daw
- 本项目使用 JUCE 8（JUCE 采用 AGPLv3 / 商业双许可）——本项目基于其 AGPLv3 许可使用。
- 第三方组件与致谢见 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。
- AI 参与开发的范围与责任说明见 [`AI_ASSISTANCE.md`](AI_ASSISTANCE.md)。
- 如果你分发本程序的二进制版本，需要同时遵守 AGPLv3 的源码提供等义务。
- 本程序按“原样”提供，不附带任何明示或暗示的担保。
