#pragma once

//==============================================================================
// 第 177 轮：VST2 宿主是否编入本次构建（整个工程唯一开关）。
//
// 默认关闭：VST2 SDK 受 Steinberg 授权限制，本仓库不分发 SDK 头文件。
// 启用方式（因为这是全局宏，必须全量重编）：
//   · CMake：-DAUGUST_ENABLE_VST2=ON -DAUGUST_VST2_SDK_DIR=<含 pluginterfaces/vst2.x 的目录>；
//   · 如使用自己的本地构建脚本，则自行添加 JUCE_PLUGINHOST_VST=1 与 SDK 头文件包含路径
//     （本地快速构建脚本不随公开仓库提供）。
//
// 界面与扫描逻辑全部据此二选一：
//   · 关闭时：软件里不出现任何 VST2 / .dll 插件文案、筛选器与入口；
//   · 开启时：节点图菜单单独提供「加载 VST2 插件…」，文件筛选器才接受 .dll。
//==============================================================================
#if defined (JUCE_PLUGINHOST_VST) && JUCE_PLUGINHOST_VST
 #define AUGUST_VST2_ENABLED 1
#else
 #define AUGUST_VST2_ENABLED 0
#endif
