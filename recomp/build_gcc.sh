#!/bin/bash
# Trim a WinLibs MinGW-w64 gcc (https://winlibs.com, x86_64 posix seh UCRT, without LLVM) to what
# tgsetup.exe needs to build game.dll, for the recompiled game's installer (run in WSL).
#   recomp/build_gcc.sh MINGW64_DIR OUTDIR GEN_DIR INCLUDE_DIR
# MINGW64_DIR: the unpacked archive's mingw64 folder; OUTDIR must be on a Windows drive (/mnt/...).
# GEN_DIR: any tgrc output folder (gen_*.c, funcs.h) and INCLUDE_DIR the folder with rt.h: the
# headers they include are found by running the Windows gcc on them with -H (WSL interop), and the
# libraries a game.dll link uses by -Wl,--trace. Everything else (C++, Fortran, the Windows SDK
# headers, gdb, docs) is left out. The licences go along in OUTDIR/licenses.
set -e
W="$1"; OUT="$2"; GEN="$3"; INC="$4"
[ -x "$W/bin/gcc.exe" ] && [ -n "$OUT" ] && [ -d "$GEN" ] && [ -f "$INC/rt.h" ] || { echo "usage: build_gcc.sh MINGW64_DIR OUTDIR GEN_DIR INCLUDE_DIR"; exit 1; }
VER=$(ls "$W/lib/gcc/x86_64-w64-mingw32")
rm -rf "$OUT"; mkdir -p "$OUT"
copy() { for f in "$@"; do mkdir -p "$OUT/$(dirname "$f")"; cp -p "$W/$f" "$OUT/$f"; done; }
# DLLs a program needs from bin/, recursively
deps() { x86_64-w64-mingw32-objdump -p "$1" 2>/dev/null | sed -n 's/^\s*DLL Name: //p' | while read d; do [ -f "$W/bin/$d" ] && echo "$d"; done; }
need_dlls() {
    local todo=("$@") seen=""
    while [ ${#todo[@]} -gt 0 ]; do
        local f="${todo[0]}"; todo=("${todo[@]:1}")
        for d in $(deps "$W/$f"); do case " $seen " in *" $d "*) ;; *) seen="$seen $d"; todo+=("bin/$d");; esac; done
    done
    echo $seen
}
LX="libexec/gcc/x86_64-w64-mingw32/$VER"
PROGS="bin/gcc.exe bin/as.exe bin/ld.exe bin/ld.bfd.exe $LX/cc1.exe $LX/collect2.exe $LX/liblto_plugin.dll $LX/lto-wrapper.exe"
copy $PROGS
for d in $(need_dlls $PROGS); do copy "bin/$d"; done
# gcc also looks for as/ld next to its target folder
for t in as.exe ld.exe ld.bfd.exe; do [ -f "$W/x86_64-w64-mingw32/bin/$t" ] && copy "x86_64-w64-mingw32/bin/$t"; done
# headers: what the generated code includes
WIN() { wslpath -w "$1"; }
# through cmd.exe: started directly by WSL interop, gcc.exe cannot find its own cc1
GCC() { cmd.exe /c "$(WIN "$W/bin/gcc.exe")" "$@"; }
TMPD="$(dirname "$OUT")/gcc_trim_tmp"; rm -rf "$TMPD"; mkdir -p "$TMPD/gen" "$TMPD/inc"   # on the Windows drive: gcc.exe cannot run in a WSL folder
cp "$GEN"/*.c "$GEN"/*.h "$TMPD/gen/"; cp "$INC"/rt.h "$TMPD/inc/"; GEN="$TMPD/gen"; INC="$TMPD/inc"; cd "$TMPD"
for f in "$GEN"/*.c; do
    GCC -H -fsyntax-only -w -DTG_GAME_DLL -I"$(WIN "$INC")" -I"$(WIN "$GEN")" "$(WIN "$f")" 2>&1 | sed -n 's/^\.\+ //p'
done | tr -d '\r' | sort -u > "$TMPD/headers.txt"
WW=$(WIN "$W")
while read -r h; do
    p=$(wslpath -u "$h" 2>/dev/null || true); [ -n "$p" ] && [ -f "$p" ] || continue
    rel=$(realpath --relative-to="$(realpath "$W")" "$(realpath "$p")"); case "$rel" in ../*) continue;; esac
    copy "$rel"
done < "$TMPD/headers.txt"
# libraries and start files: what a game.dll link opens
cat > "$TMPD/t.c" <<'EOF'
#include <math.h>
#include <string.h>
__declspec(dllexport) double f(double x, void *d, const void *s, unsigned n) { memcpy(d, s, n); return sin(x) + cos(x) + tan(x) + sqrt(x) + atan2(x, 1) + log2(x) + floor(x) + fmod(x, 2); }
EOF
( cd "$TMPD" && GCC -O1 -shared -static-libgcc -s -o t.dll t.c -Wl,--trace ) | tr -d '\r' | grep -io '[a-z]:[^ ()]*\.\(a\|o\)' | sort -u > "$TMPD/libs.txt"
while read -r l; do
    rel=$(realpath --relative-to="$(realpath "$W")" "$(realpath "$(wslpath -u "$l")")"); case "$rel" in ../*) continue;; esac
    copy "$rel"
done < "$TMPD/libs.txt"
# licences (WinLibs ships none): the GNU texts from this system, the GCC runtime exception from
# its gcc copyright file, and where the sources of these exact versions are (version_info.txt)
mkdir -p "$OUT/licenses"
for l in GPL-3 LGPL-3 LGPL-2.1; do cp /usr/share/common-licenses/$l "$OUT/licenses/$l.txt"; done
CR=$(ls /usr/share/doc/gcc-*-base/copyright | head -1)
sed -n '/^GCC RUNTIME LIBRARY EXCEPTION/,/^requirements of the license of GCC\./p' "$CR" > "$OUT/licenses/GCC-RUNTIME-LIBRARY-EXCEPTION.txt"
cp "$W/version_info.txt" "$OUT/" 2>/dev/null || true
cat > "$OUT/SOURCE.txt" <<EOF
MinGW-w64 GCC $VER from WinLibs (https://winlibs.com, https://github.com/brechtsanders/winlibs_mingw;
the exact versions are in version_info.txt), trimmed to what building game.dll needs: the gcc
driver, cc1, binutils (as, ld), the C headers and start-up/runtime libraries, and the DLLs they use.

Licences (in licenses/):
- GCC: GPL 3 (GPL-3.txt) with the GCC Runtime Library Exception (GCC-RUNTIME-LIBRARY-EXCEPTION.txt)
- GNU Binutils: GPL 3
- GMP, MPFR, MPC: LGPL 3 (LGPL-3.txt); ISL: MIT; zlib: zlib licence; zstd: BSD; libiconv: LGPL 2.1
- MinGW-w64 runtime and headers: ZPL / public domain / MIT-style (see the MinGW-w64 sources)

Sources: GCC https://gcc.gnu.org/  Binutils https://www.gnu.org/software/binutils/
MinGW-w64 https://www.mingw-w64.org/  GMP https://gmplib.org/  MPFR https://www.mpfr.org/
MPC https://www.multiprecision.org/  ISL https://libisl.sourceforge.io/  zlib https://zlib.net/
zstd https://github.com/facebook/zstd  libiconv https://www.gnu.org/software/libiconv/
WinLibs build scripts: https://github.com/brechtsanders/winlibs_mingw
EOF
cd /; [ -n "$KEEP" ] || rm -rf "$TMPD"
du -sh "$OUT"; find "$OUT" -type f | wc -l
