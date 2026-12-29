#!/bin/bash
# Download the source code of the compilers the installer bundles (compiler_sources.txt), check
# every checksum, and put it in one zip for the Release.
#   recomp/compiler_sources.sh OUT.zip
set -e
OUT="$(realpath -m "$1")"; [ -n "$1" ] || { echo "usage: compiler_sources.sh OUT.zip"; exit 1; }
LIST="$(cd "$(dirname "$0")" && pwd -P)/compiler_sources.txt"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; cd "$T"
get() { curl -fsSL --retry 3 --connect-timeout 30 --speed-limit 10000 --speed-time 60 -o "$1" "$2"; }
while read -r sum file url; do
    case "$sum" in ""|"#"*) continue;; esac
    get "$file" "$url" || get "$file" "${url/https:\/\/ftp.gnu.org\/*gnu\//https://ftpmirror.gnu.org/}"
    echo "$sum  $file" | tee -a SHA256SUMS.txt | sha256sum -c
done < "$LIST"
{ echo "Source code of the compilers bundled with the installer (gcc\\ and tcc\\)."
  echo "WinLibs' changes to gcc and the libraries, and how it builds them, are in winlibs_recipes."
  echo; grep -v '^#' "$LIST" | while read -r sum file url; do echo "$file  $url"; done; } > SOURCES.txt
rm -f "$OUT"; zip -q -0 "$OUT" *
unzip -tq "$OUT"; ls -l "$OUT"
