#!/usr/bin/env bash
# 手工链接辅助（在 build/ 目录下执行）。
#   bash link.sh app                                   # 重链主程序 August.exe
#   bash link.sh test <out.exe> <obj...>               # 链自定义控制台程序（排除 Main.obj）
#
# 可配置环境变量：VCDIR、SDK、SDKVER（含义同 cc.sh）。
set -u
cd "$(dirname "$0")" || exit 1

VCDIR="${VCDIR:-C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Tools/MSVC/14.41.34120}"
SDK="${SDK:-C:/Program Files (x86)/Windows Kits/10}"
SDKVER="${SDKVER:-10.0.22621.0}"
export LIB="$VCDIR/lib/x64;$SDK/Lib/$SDKVER/ucrt/x64;$SDK/Lib/$SDKVER/um/x64"
LINK="$VCDIR/bin/Hostx64/x64/link.exe"
SYS="kernel32.lib user32.lib gdi32.lib winspool.lib shell32.lib ole32.lib oleaut32.lib uuid.lib comdlg32.lib advapi32.lib dbghelp.lib"

MODE="$1"; shift
if [ "$MODE" = "app" ]; then
  OBJS=$(ls August.dir/Debug/*.obj | tr '\n' ' ')
  "$LINK" /nologo /subsystem:windows /machine:x64 /out:August_artefacts/Debug/August.exe \
    August_rc_lib.dir/Debug/August_rc_lib.lib $OBJS $SYS
else
  OUT="$1"; shift
  OBJS=$(ls August.dir/Debug/*.obj | grep -v "/Main.obj$" | tr '\n' ' ')
  "$LINK" /nologo /subsystem:console /machine:x64 /out:"$OUT" "$@" $OBJS $SYS
fi
