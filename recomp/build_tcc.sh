#!/bin/bash
# Build the TinyCC (Windows x64) that the recompiled game's installer ships, from its source
# (run on Linux or WSL; needs gcc and MinGW-w64). Clones https://github.com/TinyCC/tinycc (the
# official mirror) into $RC/tinycc if it is not there yet; TCCREV= picks a commit. tcc.exe is built with MinGW; its runtime library
# libtcc1.a is built by the same compiler built for this machine, so no Windows is needed.
#   recomp/build_tcc.sh OUTDIR      -> OUTDIR/tcc.exe, include/, lib/ (libtcc1.a, *.def), COPYING, SOURCE.txt
set -e
OUT="$1"; [ -n "$OUT" ] || { echo "usage: build_tcc.sh OUTDIR"; exit 1; }
RC=${RC:-$HOME/rcinst}
T="$RC/tinycc"
[ -d "$T" ] || git clone -q https://github.com/TinyCC/tinycc.git "$T"
cd "$T"
[ -z "$TCCREV" ] || git checkout -q "$TCCREV"
REV=$(git rev-parse HEAD)
rm -rf "$OUT"; mkdir -p "$OUT/include" "$OUT/lib" "$OUT/src"
printf '#define TCC_VERSION "%s"\n#define TCC_GITHASH "%s"\n' "$(cat VERSION)" "${REV:0:9}" > config.h
x86_64-w64-mingw32-gcc -O2 -s -static -DTCC_TARGET_PE -DTCC_TARGET_X86_64 -DONE_SOURCE=1 -o "$OUT/tcc.exe" tcc.c
# the same Windows x64 compiler, as a program that runs here
gcc -O2 -w -DTCC_TARGET_PE -DTCC_TARGET_X86_64 -DONE_SOURCE=1 -o "$RC/tcc-host" tcc.c -lm -ldl
cp -r win32/include/* "$OUT/include/"; cp include/*.h tcclib.h "$OUT/include/"
cp win32/lib/*.def "$OUT/lib/"
cp win32/lib/*.c win32/lib/*.S lib/libtcc1.c lib/alloca.S lib/alloca-bt.S lib/stdatomic.c lib/atomic.S lib/builtin.c "$OUT/src/"
cd "$OUT/src"
OBJS=""
for f in libtcc1.c crt1.c crt1w.c wincrt1.c wincrt1w.c dllcrt1.c dllmain.c winex.c chkstk.S alloca.S alloca-bt.S stdatomic.c atomic.S builtin.c; do
    "$RC/tcc-host" -B.. -c $f -o ${f%.*}.o; OBJS="$OBJS ${f%.*}.o"
done
"$RC/tcc-host" -ar ../lib/libtcc1.a $OBJS
cd "$OUT"; rm -rf src
cp "$T/COPYING" "$OUT/"
printf 'TinyCC %s, commit %s\nSource: https://github.com/TinyCC/tinycc (mirror of https://repo.or.cz/tinycc.git)\nLicence: GNU LGPL 2.1, see COPYING.\nBuilt with recomp/build_tcc.sh (MinGW-w64, -DTCC_TARGET_PE -DTCC_TARGET_X86_64).\n' "$(cat "$T/VERSION")" "$REV" > "$OUT/SOURCE.txt"
ls -la "$OUT" "$OUT/lib"
