# August

August 是一个基于 [JUCE 8](https://juce.com/) 的 Windows 桌面 DAW（数字音频工作站）原型，使用 C++20 编写，采用 CMake 构建。

> 当前为开发阶段原型（v0.1.0），功能持续完善中。
>
> 由于开发者时间有限，本项目主要由生成式大语言模型辅助完成，仅用于个人学习与实验，不保证长期维护或生产可用。（详见AI_ASSISTANCE.md）

## 主要功能

- **顶栏**：BPM / 拍号（分子 1–127 直接输入）、播放/停止、工程保存/加载（`.jhost`）、混音导出（WAV / OGG / MP3）、节拍器、波形监视、快捷键自定义
- **轨道与时间线**：音频轨、乐器轨、组轨（混音总线）、Pattern 轨；音频片段导入（WAV/MP3/FLAC/OGG）/切割/淡入淡出/相位反转/音量/变速变调；渐变色片段；MIDI 片段与钢琴窗；多选异或框选、Alt+拖画笔复制、右键新建绑定自动化轨道（音量/声像/音高）；撤销/重做
- **钢琴窗**：绘制/移动/改长音符、Alt+滑动画笔模式、框选群组编辑（异或）、量化/切分/人性化、力度/表情、和弦分组、跟拍滚动、试听
- **鼓机 / Pattern 编辑器**：步进网格、每格触发完整采样、嵌套音频轨道
- **节点图**：每轨独立信号链（音源 → 效果器 → 推子 → 输出 → 组/Master），可拖拽连线、自动排版、环路保护；支持 VST3 与 CLAP 插件节点，按插件真实的音频/MIDI 输入输出端口自动接线（任意类型：乐器、效果、MIDI 效果、混合型插件）
- **内置乐器**：3x Osc（三振荡器）、Bit Invader（手绘波表）、内置音色（SF2 引擎，可载入外部 `.sf2` 音色库）、采样器
- **内置效果器**：EQ 三段均衡、压缩器、混响、**限幅器（Limiter）**；推子（音量 0%–200% / 声像 / 音高）
- **混音与导出**：轨道推子/电平表/静音独奏/录音臂；离线渲染导出（WAV / OGG / MP3）、分轨导出、响度（LUFS）标准化、导出限幅器、渲染循环片段/选中片段到新轨
- **AI 助手与 MCP**：可选接入任意 OpenAI 兼容服务（DeepSeek / OpenAI / 本地 Ollama / LM Studio），通过内置 MCP 工具读写当前工程；也可作为 MCP 服务端供外部客户端调用（默认不执行删除类操作）
- **界面**：标签页式工作区、可自定义浏览器布局与命名布局方案、深色/浅色主题、中文界面与内置使用说明书（`F1` / `Ctrl+H`）；设置中可管理插件扫描路径
- **MPE 数据**：导入含 MPE 的 MIDI 文件时保留逐音符通道及弯音、通道压力、CC74 等表情数据，播放与导出原样保留（不提供 MPE 编辑界面）
- **自动化与速度**：BPM 自动化下实时播放与导出使用同一套速度曲线/块时序（导出长度按速度曲线积分）；急剧变速时 tape / wsola 音频片段保持读指针连续，并在有效 BPM 改变后刷新伸缩快照
- **MCP Skill**：`skills/august-mcp/SKILL.md` 提供标准 Agent Skills 格式的 MCP 使用技能与零依赖客户端脚本，供其它 harness 直接连接 August 的 MCP（TCP 或 stdio；MIT 许可）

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
- 使用说明书与 MCP 使用说明不随源代码仓库分发。程序运行时会从可执行文件旁的 `docs/` 目录读取使用说明书（优先按标签页新版，找不到时回退旧版）与 MCP 使用说明；缺少文档时显示内置的最小说明。完整文档随发布包提供。
- 仓库还附带 `build/cc.sh`、`build/link.sh`、`build/release.sh`、`build/stale.py` 四个手工构建脚本。运行前需设置 `JUCE_INSTALL_DIR` 或 `JUCE_MODULES_DIR`；MSVC 与 SDK 路径可用 `VCDIR`、`SDK`、`SDKVER` 覆盖。这些脚本沿用已有的 JuceLibraryCode 与资源库，新用户建议优先使用上面的 CMake 步骤。

## 使用

1. 启动后在开始界面新建或打开工程；左侧轨道栏可添加音频轨 / 乐器轨 / 组 / Pattern 轨。
2. 音频轨：在时间线空白处左键导入音频片段；乐器轨：右键轨道行加载插件或内置乐器，再添加 MIDI 片段编辑音符。节点图里可把音频或 `.sf2` 直接拖进去，自动生成并载入对应的内置采样器 / SF2 节点。
3. 节点图（`R`）：调整每轨信号链、插入效果器与推子。
4. 更多操作请查看程序内使用说明书（`F1`；完整说明书随发布包提供，源代码仓库不含 `docs/`）。

## 目录结构

```
Source/            应用源码（MainComponent、Model、Audio、Mix、UI、Ai、Mcp、Plugins）
build/             手工构建脚本（构建产物不入库）
skills/            august-mcp Skill（MIT 许可）
third_party/       CLAP 头文件（MIT）与 VST2 SDK 说明
CMakeLists.txt     构建配置
```

更多文档：

- [`CHANGELOG.md`](CHANGELOG.md) —— 自上一次 GitHub 提交以来的更新汇总
- [`skills/august-mcp/SKILL.md`](skills/august-mcp/SKILL.md) —— 给其它 harness 的 August MCP Skill（MIT 许可，见同目录 `LICENSE`）
- [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) —— 第三方组件与许可说明
- [`AI_ASSISTANCE.md`](AI_ASSISTANCE.md) —— AI 参与开发说明

`docs/` 目录（使用说明书、内置插件手册、MCP 使用说明与界面截图）不随源代码仓库分发，完整文档随发布包提供。

## 已知限制

- 仅提供 Windows 构建配置（源码主体为跨平台 JUCE 代码，其他平台未验证）。
- 公开源代码仓库不包含 `docs/` 文档与界面截图；从源码构建后程序仍会尝试从可执行文件旁的 `docs/` 读取说明书，找不到时显示内置的最小说明。
- AU（Audio Units）是 macOS 专用的插件格式，Windows 上不存在可加载的 AU 插件，因此本 Windows 版不支持 AU；当前支持的第三方插件格式为 VST3 与 CLAP（VST2 需自行开启构建开关）。
- CLAP 插件会从标准目录（`C:\Program Files\Common Files\CLAP`、用户目录等）和自定义扫描目录里自动发现 `.clap` 文件，也可以在节点图里直接拖入 `.clap` 文件加载。
- 默认构建不支持 VST2：未随仓库分发 VST2 SDK，软件界面中也不显示任何 VST2 入口或文案。如自行取得 Steinberg 许可与 SDK 头，可用 CMake 选项 `-DAUGUST_ENABLE_VST2=ON -DAUGUST_VST2_SDK_DIR=<SDK 目录>` 启用 VST2 构建（说明见 `Source/BuildFeatures.h`），届时节点图菜单会单独出现「加载 VST2 插件…」。VST3 插件需要用户自行安装并拥有相应授权。
- 导出 MP3 需要本机有 LAME 编码器：本仓库不分发 `lame.exe`。可自行下载 LAME，把 `lame.exe` 放到程序所在目录或加入系统 PATH，也可以在第一次导出 MP3 时通过文件选择框指定（软件会记住位置）。MP3 导入/播放不需要 LAME（内置解码器已启用）。
- 音频与 MIDI 以实时演奏/离线渲染为主，暂不支持 MIDI 输出到外部设备。

## 许可证

本项目以 **GNU Affero General Public License v3.0（AGPL-3.0）** 发布，详见 [`LICENSE`](LICENSE)。其中 `skills/august-mcp/` 目录（MCP Skill 与客户端脚本）以 **MIT** 许可提供，见 [`skills/august-mcp/LICENSE`](skills/august-mcp/LICENSE)。

- Copyright (C) 2026 August contributors
- 源码仓库：https://github.com/Iteractor/august-daw
- 本项目使用 JUCE 8（JUCE 采用 AGPLv3 / 商业双许可）——本项目基于其 AGPLv3 许可使用。
- 第三方组件与致谢见 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。
- AI 参与开发的范围与责任说明见 [`AI_ASSISTANCE.md`](AI_ASSISTANCE.md)。
- 如果你分发本程序的二进制版本，需要同时遵守 AGPLv3 的源码提供等义务。
- 本程序按“原样”提供，不附带任何明示或暗示的担保。

## 反馈

欢迎提交问题、功能建议或使用体验：

- 在 GitHub 仓库的 [Issues](https://github.com/Iteractor/august-daw/issues) 留言；
- 反馈问题时请附上 Windows 版本、August 版本、复现步骤，以及必要的截图或示例工程（请先去除隐私信息）。
- 要是嫌麻烦也可以直接忽略上一条，给出症状和August版本

## 赞赏

如果这个项目对你有帮助，欢迎请作者喝杯美味的Token，帮助作者鞭策Agent改善这个软件（扫码赞赏，完全自愿）：

![赞赏码](assets/sponsor-qr.jpg)
