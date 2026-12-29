#!/bin/bash
# Development build of the recompiled game (run in WSL).
#   recomp/build.sh GAME_EXE [linux|win]   (default linux)
# Recompiles GAME_EXE (the player's REL586.EXE) into ~/rc/gen-<crc>/ and links it with the runtime:
#   linux -> ~/rc/tgrc_game (headless test build)
#   win   -> ~/rc/tgrc_game.exe (MinGW x86-64)
# RC= (default ~/rc), GENDIR= and OUT= move the work folder, the generated code and the output.
# Generated code stays in ~/rc: it is a translation of the game and is never put in the repository.
set -e
SRC="$(cd "$(dirname "$0")" && pwd -P)"
EXE="$1"; TARGET="${2:-linux}"
[ -f "$EXE" ] || { echo "usage: build.sh REL586.EXE [linux|win]"; exit 1; }
RC=${RC:-$HOME/rc}                       # work folder: generated code, objects, the exe (RC=~/rcpad etc. for a parallel build)
mkdir -p "$RC" && cd "$RC" && ln -sfn "$SRC" "$RC/src" && SRC="$RC/src"
# Warnings: -Wall -Wextra. -Wno-format-truncation: paths are put together with snprintf into
# fixed buffers on purpose (a path too long is cut, never overrun).
WARN="-Wall -Wextra -Wno-format-truncation"
gcc -O2 -g $WARN -o tgrc "$SRC/tgrc.c"
GEN=${GENDIR:-$RC/gen-$(basename "$EXE" .EXE)}
[ -n "$NOGEN" ] || mkdir -p "$GEN"; [ -n "$NOGEN" ] || rm -f "$GEN"/*.c "$GEN"/*.h
[ -n "$NOGEN" ] || ./tgrc "$EXE" "$GEN" -f "$SRC/fixes.txt" ${EXTRA:+-e "$EXTRA"} $( [ -f "$(dirname "$EXE")/DRIVERS/SOUND/HMIDRV.386" ] && echo -d "$(dirname "$EXE")/DRIVERS/SOUND/HMIDRV.386" )
if [ "$TARGET" = win ]; then CC=x86_64-w64-mingw32-gcc; OBJ="$GEN/obj-win"; OUT=${OUT:-$RC/tgrc_game.exe}; LIBS="-mwindows -ld3d11 -ldxgi -ldxguid -luuid -lgdi32 -lwinmm -static"
else CC=gcc; OBJ="$GEN/obj-linux"; OUT=${OUT:-$RC/tgrc_game}; LIBS="-lm"; fi
mkdir -p "$OBJ"; [ -n "$NOGEN" ] || rm -f "$OBJ"/*.o
CFLAGS="${CFLAGS:--O1 -g} -fno-strict-aliasing -fwrapv -I$SRC/rt -I$GEN -w"
[ -n "$NOGEN" ] || ls "$GEN"/*.c | xargs -P 24 -I{} sh -c "$CC $CFLAGS -c {} -o $OBJ/\$(basename {} .c).o"
# the runtime: rt/*.c (the *_win.c files only for Windows) and common/ (settings file, Sound Blaster);
# its objects are rt_*.o next to the generated ones. Link-time optimisation across the runtime's
# files (measured: about 2% more frames in flight than without); RTFLAGS= (empty) turns it off.
RTFLAGS=${RTFLAGS--flto}
COMMON="$SRC/../common"
RTSRC="$(ls "$SRC"/rt/*.c | grep -v "_win.c$") $COMMON/ini.c $COMMON/hostcfg.c $COMMON/sb16.c"
[ "$TARGET" = win ] && RTSRC="$RTSRC $(ls "$SRC"/rt/*_win.c)"
rm -f "$OBJ"/rt.o "$OBJ"/env.o "$OBJ"/ini.o "$OBJ"/hostcfg.o "$OBJ"/rt_*.o
for c in $RTSRC; do echo "$c"; done | xargs -P 16 -I{} sh -c "$CC -O2 -g $WARN $RTFLAGS -fno-strict-aliasing -I'$SRC/rt' -I'$COMMON' -c '{}' -o '$OBJ'/rt_\$(basename '{}' .c).o"
$CC $RTFLAGS -o "$OUT" "$OBJ"/*.o $LIBS
ls -la "$OUT"
