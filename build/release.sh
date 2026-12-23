#!/usr/bin/env bash
# ============================================================================
# 单文件发布构建：静态 CRT（/MT）+ Release 优化（/O2 + /DNDEBUG）。
# 用法（在 build/ 目录下执行）：
#   bash release.sh              # 编译全部源码并链接
#   bash release.sh --link-only  # 只重新链接（源码没变时）
# 产物：dist/August.exe（只依赖 Windows 自带系统 DLL）
# 可配置环境变量：
#   VCDIR             MSVC x64 工具链目录
#   SDK               Windows SDK 根目录
#   SDKVER            Windows SDK 版本号
#   SDKBIN            SDK 工具目录（Git Bash 用的 POSIX 路径）
#   JUCE_INSTALL_DIR  JUCE 8 安装目录（包含 include/JUCE-8.0.12/modules）
#   JUCE_MODULES_DIR  直接指定 JUCE modules 目录（优先于 JUCE_INSTALL_DIR）
# ============================================================================
set -u
cd "$(dirname "$0")" || exit 1

VCDIR="${VCDIR:-C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Tools/MSVC/14.41.34120}"
SDK="${SDK:-C:/Program Files (x86)/Windows Kits/10}"
SDKVER="${SDKVER:-10.0.22621.0}"
SDKBIN="${SDKBIN:-/c/Program Files (x86)/Windows Kits/10/bin/$SDKVER/x64}"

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
CL="$VCDIR/bin/Hostx64/x64/cl.exe"
LINK="$VCDIR/bin/Hostx64/x64/link.exe"
# link 调用 rc.exe 写 RT_MANIFEST 时，PATH 必须是 POSIX 形式。
export PATH="$VCDIR/bin/Hostx64/x64:$SDKBIN:$PATH"

OUTDIR="Release.dir/Release"
BINDIR="dist"
mkdir -p "$OUTDIR" "$BINDIR"

FLAGS=(/c /nologo /std:c++20 /EHa /utf-8 /bigobj /MP4 /W3
  /MT /O2 /DNDEBUG
  /DWIN32 /D_WINDOWS /DJUCE_STANDALONE_APPLICATION=1
  /DJUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 /DJUCE_PLUGINHOST_VST3=1
  /DJUCE_USE_MP3AUDIOFORMAT=1 /DJUCE_USE_LAME_AUDIO_FORMAT=1 /DJUCE_WEB_BROWSER=0
  /DJUCE_MODULE_AVAILABLE_juce_audio_basics=1 /DJUCE_MODULE_AVAILABLE_juce_core=1
  /DJUCE_MODULE_AVAILABLE_juce_events=1 /DJUCE_MODULE_AVAILABLE_juce_data_structures=1
  /DJUCE_MODULE_AVAILABLE_juce_graphics=1 /DJUCE_MODULE_AVAILABLE_juce_gui_basics=1
  /DJUCE_MODULE_AVAILABLE_juce_gui_extra=1 /DJUCE_MODULE_AVAILABLE_juce_audio_devices=1
  /DJUCE_MODULE_AVAILABLE_juce_audio_formats=1 /DJUCE_MODULE_AVAILABLE_juce_audio_processors=1
  /DJUCE_MODULE_AVAILABLE_juce_audio_processors_headless=1 /DJUCE_MODULE_AVAILABLE_juce_dsp=1)

INCLUDES=(/IAugust_artefacts/JuceLibraryCode /I../Source /I../Source/Audio /I../third_party/clap/include
          /I../Source/Mix /I../Source/Model /I../Source/UI /I../Source/Plugins
          "/I$J" "/I$J/juce_audio_processors_headless/format_types/VST3_SDK")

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

if [ "${1:-}" != "--link-only" ]; then
  echo "=== 编译（Release + /MT 静态 CRT，/MP4 并行）==="
  ALL_SRCS=("${JUCE_SRCS[@]}")
  while IFS= read -r f; do ALL_SRCS+=("../$f"); done < <(cd .. && find Source -name "*.cpp" | sort)
  echo "  共 ${#ALL_SRCS[@]} 个文件"
  if ! "$CL" "${FLAGS[@]}" "${INCLUDES[@]}" /Fo"$OUTDIR\\" "${ALL_SRCS[@]}" >>release_cc.log 2>&1; then
    echo "=== 有编译错误，见 release_cc.log 的 error ==="
    grep -a -m 5 "error C" release_cc.log
    exit 1
  fi
fi

echo "=== 链接 ==="
"$LINK" /nologo /subsystem:windows /machine:x64 /MANIFEST:EMBED \
  /out:"$BINDIR/August.exe" \
  August_rc_lib.dir/Debug/August_rc_lib.lib \
  "$OUTDIR"/*.obj \
  kernel32.lib user32.lib gdi32.lib winspool.lib shell32.lib ole32.lib oleaut32.lib \
  uuid.lib comdlg32.lib advapi32.lib dbghelp.lib wininet.lib ws2_32.lib version.lib \
  shlwapi.lib winmm.lib imm32.lib comctl32.lib 2>&1 | grep -a -E "error|LNK" | head -10

echo "=== manifest check (expect RT_MANIFEST embedded, no external file) ==="
"$SDKBIN/mt.exe" -inputresource:"$BINDIR/August.exe;#1" \
    -out:"$BINDIR/.embedded_manifest_check.xml" >/dev/null 2>&1
if grep -a -q "requestedExecutionLevel" "$BINDIR/.embedded_manifest_check.xml" 2>/dev/null; then
  echo "  RT_MANIFEST #1 embedded (asInvoker + Common-Controls) - OK"
else
  echo "  !! RT_MANIFEST #1 NOT embedded"
fi
rm -f "$BINDIR/.embedded_manifest_check.xml"
ls "$BINDIR"/*.manifest 2>/dev/null || echo "  (no external .manifest - OK)"

echo "=== 依赖检查（应该只有系统 DLL，没有 MSVCP140*/VCRUNTIME140*）==="
"$VCDIR/bin/Hostx64/x64/dumpbin.exe" /dependents "$BINDIR/August.exe" 2>/dev/null \
  | sed -n '/Image has the following dependencies/,/Summary/p' | head -30

echo "=== 产物 ==="
ls -la "$BINDIR/August.exe"
