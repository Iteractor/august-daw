#!/usr/bin/env bash
# 手工编译脚本（在 build/ 目录下执行）。
#   bash cc.sh <相对项目根的源文件...>              # 编译到 August.dir/Debug/
#   bash cc.sh --all                               # 全量重编 Source/**/*.cpp
#   bash cc.sh --objs <目标obj目录> <源文件...>     # 编译到指定目录
# 可配置环境变量（无本机硬编码）：
#   VCDIR             MSVC x64 工具链目录
#   SDK               Windows SDK 根目录
#   SDKVER            Windows SDK 版本号
#   JUCE_INSTALL_DIR  JUCE 8 安装目录（包含 include/JUCE-8.0.12/modules）
#   JUCE_MODULES_DIR  直接指定 JUCE modules 目录（优先于 JUCE_INSTALL_DIR）
# 说明：改用静态调试 CRT（/MTd），与 CMake Debug 配置一致；/EHa 必须保留（JUCE 异常模型）。
set -u
cd "$(dirname "$0")" || exit 1

VCDIR="${VCDIR:-C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Tools/MSVC/14.41.34120}"
SDK="${SDK:-C:/Program Files (x86)/Windows Kits/10}"
SDKVER="${SDKVER:-10.0.22621.0}"

if [ -n "${JUCE_MODULES_DIR:-}" ]; then
  J="$JUCE_MODULES_DIR"
elif [ -n "${JUCE_INSTALL_DIR:-}" ]; then
  J="$JUCE_INSTALL_DIR/include/JUCE-8.0.12/modules"
else
  echo "请设置 JUCE_INSTALL_DIR 或 JUCE_MODULES_DIR（JUCE 8 不随仓库分发）" >&2
  exit 1
fi
if [ ! -d "$J" ]; then
  echo "JUCE modules 目录不存在: $J" >&2
  exit 1
fi

export INCLUDE="$VCDIR/include;$SDK/Include/$SDKVER/ucrt;$SDK/Include/$SDKVER/um;$SDK/Include/$SDKVER/shared;$SDK/Include/$SDKVER/winrt;$SDK/Include/$SDKVER/cppwinrt"
export LIB="$VCDIR/lib/x64;$SDK/Lib/$SDKVER/ucrt/x64;$SDK/Lib/$SDKVER/um/x64"

# Debug 使用静态调试 CRT（/MTd），与 CMake 的 Debug 配置一致；
# 不再依赖机器上版本不匹配的调试 CRT DLL。--all 时连同 JUCE 模块一起编，
# 这样清理 build/ 后仍可从零重建 Debug（链接库与 release.sh 保持同一套）。
JUCE_SRCS=(
  "$J/juce_core/juce_core.cpp"
  "$J/juce_core/juce_core_CompilationTime.cpp"
  "$J/juce_events/juce_events.cpp"
  "$J/juce_data_structures/juce_data_structures.cpp"
  "$J/juce_graphics/juce_graphics.cpp"
  "$J/juce_graphics/juce_graphics_Harfbuzz.cpp"
  "$J/juce_graphics/juce_graphics_Sheenbidi.c"
  "$J/juce_gui_basics/juce_gui_basics.cpp"
  "$J/juce_gui_extra/juce_gui_extra.cpp"
  "$J/juce_audio_basics/juce_audio_basics.cpp"
  "$J/juce_audio_devices/juce_audio_devices.cpp"
  "$J/juce_audio_formats/juce_audio_formats.cpp"
  "$J/juce_audio_processors/juce_audio_processors.cpp"
  "$J/juce_audio_processors_headless/juce_audio_processors_headless.cpp"
  "$J/juce_audio_processors_headless/juce_audio_processors_headless_ara.cpp"
  "$J/juce_audio_processors_headless/juce_audio_processors_headless_lv2_libs.cpp"
  "$J/juce_audio_utils/juce_audio_utils.cpp"
  "$J/juce_dsp/juce_dsp.cpp"
)

FLAGS=(/c /nologo /std:c++20 /EHa /utf-8 /bigobj /MP4 /W3 /MTd /Zi /FdAugust.pdb
  /D_DEBUG /DDEBUG=1 /DWIN32 /D_WINDOWS /DJUCE_STANDALONE_APPLICATION=1
  /DJUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 /DJUCE_PLUGINHOST_VST3=1
  /DJUCE_USE_MP3AUDIOFORMAT=1
  # MP3 导出走 JUCE 的 LAME 封装调用外部 lame.exe，不内置编码器。
  /DJUCE_USE_LAME_AUDIO_FORMAT=1
  # VST2 默认关闭；开关见 Source/BuildFeatures.h 与 CMakeLists.txt。
  # 若自行启用 VST2，需取得 Steinberg 许可与 SDK 头，并全量重编。
  # /DJUCE_PLUGINHOST_VST=1
  /DJUCE_WEB_BROWSER=0 /DJUCE_MODULE_AVAILABLE_juce_audio_basics=1 /DJUCE_MODULE_AVAILABLE_juce_core=1
  /DJUCE_MODULE_AVAILABLE_juce_events=1 /DJUCE_MODULE_AVAILABLE_juce_data_structures=1
  /DJUCE_MODULE_AVAILABLE_juce_graphics=1 /DJUCE_MODULE_AVAILABLE_juce_gui_basics=1
  /DJUCE_MODULE_AVAILABLE_juce_gui_extra=1 /DJUCE_MODULE_AVAILABLE_juce_audio_devices=1
  /DJUCE_MODULE_AVAILABLE_juce_audio_formats=1 /DJUCE_MODULE_AVAILABLE_juce_audio_processors=1
  /DJUCE_MODULE_AVAILABLE_juce_audio_processors_headless=1 /DJUCE_MODULE_AVAILABLE_juce_dsp=1)

# --all：全量重编（改过任何 .h 后必须走这条，避免旧类布局的 obj 写坏堆）。
if [ "${1:-}" = "--all" ]; then
  shift
  ROOT_WIN="$(cd .. && pwd -W)"
  while IFS= read -r f; do set -- "$@" "$f"; done < <(find "$ROOT_WIN/Source" -name '*.cpp' | sort)
  for src in "${JUCE_SRCS[@]}"; do set -- "$@" "$src"; done
fi

OUTDIR="August.dir/Debug/"
if [ "${1:-}" = "--objs" ]; then
  OUTDIR="$2/"; shift 2
fi
mkdir -p "$OUTDIR"

FILES=()
for f in "$@"; do
  case "$f" in
    /*|[A-Za-z]:*|\\\\*) FILES+=("$f") ;;
    *) FILES+=("../$f") ;;
  esac
done

# 重新启用 VST2 时，自备 SDK 头目录后可在此加 /I"$VST2SDK"。
"$VCDIR/bin/Hostx64/x64/cl.exe" "${FLAGS[@]}" \
  /IAugust_artefacts/JuceLibraryCode /I../Source /I../Source/Audio /I../Source/Mix /I../third_party/clap/include \
  "/I$J" "/I$J/juce_audio_processors_headless/format_types/VST3_SDK" \
  "/Fo$OUTDIR" "${FILES[@]}"
