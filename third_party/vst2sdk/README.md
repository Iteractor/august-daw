# VST2 SDK

本仓库**不分发 VST2 SDK 头文件**。August 默认构建不启用 VST2 宿主，只支持 VST3（经由 JUCE 的 VST3 支持）。

VST2 SDK 的版权与分发条款归 Steinberg Media Technologies GmbH 所有。如需在本地启用 VST2，请自行从 Steinberg 取得 SDK 与书面许可，并在自己的副本中按 `Source/BuildFeatures.h` 的说明用 CMake 选项 `-DAUGUST_ENABLE_VST2=ON -DAUGUST_VST2_SDK_DIR=<SDK 目录>` 配置（默认关闭时界面不显示任何 VST2 入口；开启后节点图菜单会多出「加载 VST2 插件…」），不要将 SDK 头文件提交到本仓库。
