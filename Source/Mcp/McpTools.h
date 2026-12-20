#pragma once

namespace august::mcp
{

class McpToolRegistry;

// 注册"只读"工具（project_* / mix_get_* / transport_* / meter_*）。
// 实现见 McpToolsRead.cpp。
void RegisterReadTools (McpToolRegistry& registry);

// 注册"写入"工具（第 61 轮 P2）：每个都是一个 undo 事务，失败自动回滚。
// 实现见 McpToolsWrite.cpp。
void RegisterWriteTools (McpToolRegistry& registry);

// 注册"重动作"工具（第 63 轮 P3）：导出音频 / 导出 MIDI / 导入音频 / 换工程。
// 实现见 McpToolsRender.cpp。
void RegisterRenderTools (McpToolRegistry& registry);

// 注册"AI 专属分析"工具（第 64 轮 P4）：响度 / 频谱 / 调性。
// 实现见 McpToolsAnalysis.cpp（DSP 在 McpAudioAnalysis.{h,cpp}，纯函数可单测）。
void RegisterAnalysisTools (McpToolRegistry& registry);

// 注册"联网"工具（第 67 轮）：web_search / web_fetch。
// 没配 API Key 时**不注册**（避免模型反复调一个必然失败的工具）。
void RegisterWebTools (McpToolRegistry& registry);

// 注册"插件"工具（第 66 轮，用户："AI 知道电脑上有什么插件吗"）：
//   plugin_list_installed —— 读插件库缓存，按关键词/乐器过滤；
//   plugin_add_to_track   —— 按 path/name 把插件加载到轨道（乐器替换 / 效果器自动接线）。
// 实现见 McpToolsPlugins.cpp。
void RegisterPluginTools (McpToolRegistry& registry);

// 注册"作曲编排"工具（第 66 轮，用户："确保 AI 现在拥有独立作曲能力"）：
//   clip_duplicate —— 复制 MIDI 片段成段落（动机 → 主歌/副歌）。
// 实现见 McpToolsCompose.cpp。
void RegisterComposeTools (McpToolRegistry& registry);

// 注册"编排/微调"工具（第 142 轮，用户："功能不全面……AI 难以发挥全部实力"）：
//   project_list_tempo_markers / project_set_tempo_marker / project_remove_tempo_marker
//   clip_set_stretch / clip_set_gain / clip_set_fade / clip_split
//   transport_set_loop / project_set_grid
// 这些是"就地编辑已有工程"最常用的一圈；缺了它们，AI 只能整段重写。
// 返回体一律只给必要字段（AI 上下文很贵，逐字段回吐会让模型反而不会干活）。
// 实现见 McpToolsArrangement.cpp。
void RegisterArrangementTools (McpToolRegistry& registry);

} // namespace august::mcp
