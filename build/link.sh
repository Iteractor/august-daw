#!/usr/bin/env bash
# 手工链接辅助（在 build/ 目录下执行）。
#   bash link.sh app                                   # 重链主程序 August.exe
#   bash link.sh test <out.exe> <obj...>               # 链自定义控制台程序（排除 Main.obj）
# 可配置环境变量：VCDIR、SDK、SDKVER（含义同 cc.sh）。
set -u
cd "$(dirname "$0")" || exit 1

VCDIR="${VCDIR:-C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Tools/MSVC/14.41.34120}"
SDK="${SDK:-C:/Program Files (x86)/Windows Kits/10}"
SDKVER="${SDKVER:-10.0.22621.0}"
# /MANIFEST:EMBED 需要 rc.exe；把 SDK 工具目录放进 PATH（与 release.sh 一致）。
SDKBIN="${SDKBIN:-/c/Program Files (x86)/Windows Kits/10/bin/$SDKVER/x64}"
export PATH="$VCDIR/bin/Hostx64/x64:$SDKBIN:$PATH"
export LIB="$VCDIR/lib/x64;$SDK/Lib/$SDKVER/ucrt/x64;$SDK/Lib/$SDKVER/um/x64"
LINK="$VCDIR/bin/Hostx64/x64/link.exe"
SYS="kernel32.lib user32.lib gdi32.lib winspool.lib shell32.lib ole32.lib oleaut32.lib uuid.lib comdlg32.lib advapi32.lib dbghelp.lib wininet.lib ws2_32.lib version.lib shlwapi.lib winmm.lib imm32.lib comctl32.lib"

MODE="$1"; shift
if [ "$MODE" = "app" ]; then
  OBJS=$(ls August.dir/Debug/*.obj | tr '\n' ' ')
  "$LINK" /nologo /subsystem:windows /machine:x64 /MANIFEST:EMBED /out:August_artefacts/Debug/August.exe \
    August_rc_lib.dir/Debug/August_rc_lib.lib $OBJS $SYS
else
  OUT="$1"; shift
  OBJS=$(ls August.dir/Debug/*.obj | grep -v "/Main.obj$" | tr '\n' ' ')
  "$LINK" /nologo /subsystem:console /machine:x64 /out:"$OUT" "$@" $OBJS $SYS
fi
