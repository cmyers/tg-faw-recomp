#!/bin/bash
# Build the programs the recompiled game's installer ships (run in WSL). Nothing from the game is
# in them: the player's REL586.EXE is recompiled on their own PC by tgsetup.exe at install time.
#   recomp/build_dist.sh [DIST]     (default: the folder above the repository, tgrc_dist/)
# DIST gets:
#   topgun.exe    the runtime (rt/ with TG_DLL): loads game.dll from its own folder
#   topgun.def    its exports, for TinyCC to link game.dll against
#   tgsetup.exe   setup helper: copies the CDs, applies the 1.1 update, recompiles into game.dll
#   tgrc.exe      the recompiler; fixes.txt; include/rt.h (the header the generated code needs)
#   libtopgun.a   topgun.exe's import library, for gcc
#   tcc/          TinyCC (TCC= names a folder built by build_tcc.sh)
#   gcc/          MinGW-w64 gcc (GCC= names a folder made by build_gcc.sh)
# GAMEDLL=REL586.EXE also builds game.dll here with MinGW from that EXE (development check of the
# DLL interface only; the generated code stays in $RC and is never shipped).
set -e
SRC="$(cd "$(dirname "$0")" && pwd -P)"
DIST=${1:-$(cd "$SRC/../.." && pwd -P)/tgrc_dist}
RC=${RC:-$HOME/rcinst}
CC=x86_64-w64-mingw32-gcc
mkdir -p "$DIST/include" "$RC"
# Warnings: -Wall -Wextra. -Wno-format-truncation: paths are put together with snprintf into
# fixed buffers on purpose (a path too long is cut, never overrun).
W="-O2 -g -Wall -Wextra -Wno-format-truncation -fno-strict-aliasing"
# No -flto here: topgun.exe exports its data (M, R, ...) to game.dll with --export-all-symbols, and
# an LTO link broke that: a game.dll built against it would not load, and a game.dll that runs
# with the plain exe crashed in the LTO one. build.sh (one static program) keeps -flto.
LTO=""
# the runtime, its export list (.def for TinyCC) and an import library (for the MinGW check).
# 256 MB of stack (reserved, used as needed): TinyCC's code keeps every local of the large
# generated functions in its own stack slot, so the game's deep call chains need far more than 1 MB.
COMMON="$SRC/../common"
$CC $W $LTO -DTG_DLL -I"$SRC/rt" -I"$COMMON" -o "$DIST/topgun.exe" "$SRC"/rt/*.c "$COMMON/ini.c" "$COMMON/hostcfg.c" "$COMMON/sb16.c" \
    -Wl,--stack,0x10000000,--export-all-symbols,--out-implib,"$RC/libtopgun.a",--output-def,"$RC/topgun.def" \
    -mwindows -ld3d11 -ldxgi -ldxguid -luuid -lgdi32 -lwinmm -static
# keep only the runtime's own symbols in the .def (the generated code needs nothing else)
{ echo 'LIBRARY "topgun.exe"'; echo EXPORTS; sed -n '/^EXPORTS/,$p' "$RC/topgun.def" | tail -n +2 | sed 's/ @.*//; s/^ *//' | grep -v '^$'; } > "$DIST/topgun.def"
$CC $W -o "$DIST/tgrc.exe" "$SRC/tgrc.c" -static
# tgsetup: CD copy, 1.1 update (real-mode interpreter) and menu fix, all in setup/
T="$SRC/setup"
$CC $W -mwindows -DSETUP_LOG='"tgsetup.log"' -I"$T" -I"$SRC/../common" -o "$DIST/tgsetup.exe" "$T/tgsetup.c" \
    "$T/setup.c" "$T/dosrun.c" "$T/rmcpu.c" "$T/menufix.c" -lcomdlg32 -lshell32 -lgdi32 -static
cp "$SRC/fixes.txt" "$DIST/"
cp "$SRC/rt/rt.h" "$DIST/include/"
cp "$RC/libtopgun.a" "$DIST/"
if [ -n "$TCC" ]; then rm -rf "$DIST/tcc"; cp -r "$TCC" "$DIST/tcc"; fi
if [ -n "$GCC" ]; then rm -rf "$DIST/gcc"; cp -r "$GCC" "$DIST/gcc"; fi
if [ -n "$GAMEDLL" ]; then
    gcc -O2 -w -o "$RC/tgrc" "$SRC/tgrc.c"
    GEN="$RC/gen-$(basename "$GAMEDLL" .EXE)"; rm -rf "$GEN"; mkdir -p "$GEN/obj"
    D="$(dirname "$GAMEDLL")/DRIVERS/SOUND/HMIDRV.386"
    "$RC/tgrc" "$GAMEDLL" "$GEN" -f "$SRC/fixes.txt" $( [ -f "$D" ] && echo -d "$D" ) > "$GEN/tgrc.out"
    ls "$GEN"/*.c | xargs -P 24 -I{} sh -c "$CC -O1 -fno-strict-aliasing -fwrapv -w -DTG_GAME_DLL -I$DIST/include -I$GEN -c {} -o $GEN/obj/\$(basename {} .c).o"
    $CC -shared -o "$DIST/game.dll" "$GEN"/obj/*.o "$RC/libtopgun.a"
fi
ls -la "$DIST"
