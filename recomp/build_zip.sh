#!/bin/bash
# The zip version: what the installer ships plus START.txt and an empty game folder. The player
# copies their discs into it by hand; topgun.exe does the rest on its first start (tgsetup /prepare).
#   recomp/build_zip.sh DIST OUTDIR     DIST: the folder build_dist.sh made, with gcc/ and tcc/
set -e
SRC="$(cd "$(dirname "$0")" && pwd -P)"; DIST="$1"; OUT="$(realpath -m "$2")"
[ -f "$DIST/topgun.exe" ] && [ -d "$DIST/gcc" ] && [ -d "$DIST/tcc" ] && [ -n "$2" ] || { echo "usage: build_zip.sh DIST OUTDIR"; exit 1; }
V=$(sed -n 's/^#define AppVersion "\(.*\)"\r*$/\1/p' "$SRC/installer/topgun_rc.iss")
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; D="$T/Top Gun Fire at Will Recompiled"
mkdir -p "$D" "$OUT"; cp -r "$DIST"/. "$SRC/installer/zip"/. "$D/"; cp "$SRC/installer/README.txt" "$D/"
find "$D" -name '*.txt' -path "$D/*.txt" ! -path "$D/gcc/*" ! -path "$D/tcc/*" ! -name fixes.txt -exec sed -i 's/\r*$/\r/' {} +
cd "$T"; Z="$OUT/TopGunFireAtWill-Recompiled-$V.zip"; rm -f "$Z"; zip -q -9 -r "$Z" .
unzip -tq "$Z"; ls -l "$Z"
