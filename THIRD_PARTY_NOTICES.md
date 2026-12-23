# 第三方组件与致谢

本项目以 AGPL-3.0 许可证发布（见 `LICENSE`）。以下第三方组件的权利归各自权利人所有；如本项目与以下条款存在冲突，以相应第三方许可证为准。

## JUCE 8

- 权利方：Raw Material Software Limited
- 许可：AGPLv3 / 商业许可双授权（https://juce.com/legal/juce-8-licence/）
- 使用方式：通过 `find_package(JUCE CONFIG REQUIRED)` 链接系统已安装的 JUCE 8 库，仓库本身不再分发 JUCE 源码。
- 本项目依据 JUCE 的 AGPLv3 授权使用其音频、GUI、DSP 等模块，整体以 AGPL-3.0 发布。

## VST3 SDK

- 权利方：Steinberg Media Technologies GmbH
- 说明：VST3 宿主支持经由 JUCE 的 `juce_audio_processors` 模块实现，调用 Steinberg VST3 SDK（双许可 GPLv3 / Steinberg 专有许可）。本仓库不包含 VST3 SDK 源码；构建时由 JUCE 提供相应头文件。
- “VST” 是 Steinberg Media Technologies GmbH 的商标，本项目仅在兼容性说明中指名使用。

## VST2

- 本项目**不分发** VST2 SDK 头文件（`third_party/vst2sdk/README.md` 仅作说明），默认构建也不启用 VST2 宿主，软件界面中不显示任何 VST2 入口与文案（开关见 `Source/BuildFeatures.h`）。如需自行启用 VST2 构建，请自行取得 Steinberg 的书面许可与相应 SDK。

## CLAP 头文件

- 权利方：CLAP contributors（https://github.com/free-audio/clap）
- 许可：MIT（见 `third_party/clap/LICENSE`）
- 说明：本项目在 `third_party/clap/include` 分发 CLAP 1.x 的官方 C ABI 头文件，用于宿主/扫描 `.clap` 插件；宿主适配代码为本项目独立实现。CLAP 名称及相关标识为其各自权利人的名称/商标。

## MP3 编码器（LAME，可选外部程序）

- 权利方：The LAME Project（https://lame.sourceforge.io/）
- 许可：LGPL（具体以 LAME 自身发布文件为准）
- 说明：导出 MP3 时程序会调用用户自行安装的 `lame.exe` 完成编码；本仓库**不分发** LAME 可执行文件或源码，也不把 MP3 编码算法内置进程序。
- MP3 相关专利已到期；LAME 本身按 LGPL 发布，用户安装/分发 LAME 时请遵守其许可证。

## 混响与音频算法

- 混响效果使用 JUCE 提供的 `juce::Reverb`（基于 Freeverb 算法；Freeverb 由 Jezar at Dreampoint 置于公有领域）。本项目不另行分发 Freeverb 源码。
- 3x Osc、Bit Invader 等内置乐器的波形生成、DSP 与控制逻辑均为本项目独立实现。
- SF2（SoundFont 2）播放器为本项目独立实现的格式解析与播放逻辑；仓库**不分发任何 `.sf2` 音色库文件**。SoundFont 及相关名称为其各自权利人的商标/名称。

## 字体与界面资源

- 界面使用系统字体（Windows 下为 Microsoft YaHei UI 等），仓库不分发任何字体文件。
- 仓库内截图均为本项目界面的自行截取，不含第三方软件界面或素材。

## AI 服务

- AI 助手为可选功能，不内置任何 API Key；由用户自行配置并连接兼容 OpenAI Chat Completions 的服务（DeepSeek、OpenAI、Ollama、LM Studio 等）。与这些服务的交互受其各自条款约束。

## 音频与示例素材

- 仓库不包含受版权保护的音频采样、SoundFont、工程文件或他人作品。测试代码中的音频均在运行时以正弦波等方式即时生成。
