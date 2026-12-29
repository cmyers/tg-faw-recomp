#!/bin/bash
# Regression check for refactoring (run in WSL): builds two versions of the source and shows that
# they behave the same.
#   recomp/regress/regress.sh BASE HEAD      e.g. regress.sh main WORK
# BASE and HEAD are git refs of this repository, or WORK for the working tree as it is.
#
# Checks (each prints PASS or FAIL; the script exits 1 if any failed):
#   gen    tgrc's output for the v1.0 and v1.1 EXEs is byte-identical (diff -r)
#   runs   headless, muted runs of the Linux build under a virtual clock (vclock.so), so a run is
#          exactly reproducible: boot, intro, menus, Instant Action flight (the fly.ps1 route),
#          widescreen on and off, terrain settings off (the original), v1.0 and v1.1, a pad script (triggers thr+/thr-, stick, fire),
#          a quick save and a load of it. Screenshots every second, the log and the save file
#          must be identical.
#   ini    tgvm.ini written from the defaults, and rewritten from files with every option changed
#          and with an old pad layout, is byte-identical (and so is the log)
#   warn   Linux and MinGW compiles of our C (runtime with and without TG_DLL, tgrc, tgsetup)
#          at -Wall -Wextra: no warning in HEAD that BASE does not have
#   dist   build_dist.sh (topgun.exe with TG_DLL, tgsetup.exe, tgrc.exe, game.dll against topgun's
#          import library) and build.sh win link
#   fps    real-time runs, frame cap off (TG_FPS=0): frames drawn in flight, FPSRUNS runs each
# ONLY=gen,runs,... picks checks (default: all). REG= work folder (default ~/reg). GAME= the game
# folder (v1.0 EXE + data, default ~/tg/game), V11= the v1.1 EXE, INI16= a TOPGUN.INI with sound.
set -e
REPO=${REPO:-"$(cd "$(dirname "$0")/../.." && pwd -P)"}
BASE=${1:?usage: regress.sh BASE HEAD}; HEAD=${2:?usage: regress.sh BASE HEAD}
REG=${REG:-$HOME/reg}; GAME=${GAME:-$HOME/tg/game}; V11=${V11:-$HOME/tg/v11/REL586_v11.EXE}
INI16=${INI16:-$HOME/tg/v11/topgun_sb16.ini}; SECS=${SECS:-45}; FPSRUNS=${FPSRUNS:-3}
ONLY=${ONLY:-gen,runs,ini,obj,warn,dist,fps}
on() { case ",$ONLY," in *",$1,"*) return 0;; esac; return 1; }
FAILS=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; FAILS=$((FAILS + 1)); }
mkdir -p "$REG"
LOG="$REG/regress.log"; : > "$LOG"
say() { echo "== $*" | tee -a "$LOG"; }

# ---------- the two trees ----------
DIRS="recomp common tgvm"   # the source folders (tgvm: older trees, where the setup code was in tgvm/)
export_tree() {   # name ref (the builds in $REG/<name>/rc* are kept: build_linux reuses one made from the same source)
    local d="$REG/$1"; rm -rf "$d/src" "$d/runs" "$d/ini" "$d/tgrc"; mkdir -p "$d/src"
    local ref=$2
    if [ "$ref" = WORK ]; then   # the working tree with new files, as git would store it (LF line ends)
        local idx="$REG/work.index"; rm -f "$idx"
        cp "$REPO/.git/index" "$idx"
        ref=$(cd "$REPO" && GIT_INDEX_FILE="$idx" git add -A $(ls -d $DIRS 2> /dev/null) && GIT_INDEX_FILE="$idx" git write-tree)
        rm -f "$idx"
        echo "$(git -C "$REPO" rev-parse --short HEAD)+work" > "$d/rev"
    else
        git -C "$REPO" rev-parse --short "$ref" > "$d/rev"
    fi
    git -C "$REPO" archive "$ref" $(git -C "$REPO" ls-tree --name-only "$ref" $DIRS) | tar -x -C "$d/src"
}
say "trees: base=$BASE head=$HEAD"
export_tree base "$BASE"; export_tree head "$HEAD"
echo "base $(cat "$REG/base/rev"), head $(cat "$REG/head/rev")"
gcc -O2 -shared -fPIC -o "$REG/vclock.so" "$REPO/recomp/regress/vclock.c"

EXE10="$GAME/REL586.EXE"
drv_of() { local d; d="$(dirname "$1")/DRIVERS/SOUND/HMIDRV.386"; [ -f "$d" ] && echo "$d"; }

# ---------- gen: the recompiler's output ----------
gen() {   # tree ver exe
    local t="$REG/$1" out="$REG/$1/gen$2" drv
    [ -x "$t/tgrc" ] || gcc -O2 -o "$t/tgrc" "$t/src/recomp/tgrc.c" 2>> "$LOG"
    rm -rf "$out"; mkdir -p "$out"; drv=$(drv_of "$3")
    "$t/tgrc" "$3" "$out" -f "$t/src/recomp/fixes.txt" ${drv:+-d "$drv"} > "$out.out" 2>&1
}
if on gen || on runs || on fps; then
    say gen
    for t in base head; do gen $t 10 "$EXE10"; gen $t 11 "$V11"; done
    for v in 10 11; do
        if diff -r "$REG/base/gen$v" "$REG/head/gen$v" > "$REG/gen$v.diff" && diff "$REG/base/gen$v.out" "$REG/head/gen$v.out" >> "$REG/gen$v.diff"; then
            pass "gen v1.${v#1}: tgrc output identical ($(ls "$REG/head/gen$v" | wc -l) files, md5 of all: $(cat "$REG/head/gen$v"/* | md5sum | cut -c1-12))"
        else fail "gen v1.${v#1}: tgrc output differs (see $REG/gen$v.diff)"; fi
    done
fi

# ---------- Linux builds (generated objects shared when the generated code and rt.h are the same) ----------
build_linux() {   # tree ver
    local t="$REG/$1" v=$2 rc="$REG/$1/rc$2" stamp
    stamp=$( (cd "$t/src" && find recomp common -type f 2>/dev/null | sort | xargs md5sum; cat "$t/gen$v"/* | md5sum) | md5sum)
    if [ -x "$rc/tgrc_game" ] && [ "$(cat "$rc/stamp" 2>/dev/null)" = "$stamp" ]; then echo "  ($1 v$v: build of the same source kept)"; return 0; fi
    rm -rf "$rc"; mkdir -p "$rc/gen"; cp "$t/gen$v"/* "$rc/gen/"
    if [ "$1" = head ] && cmp -s "$REG/base/src/recomp/rt/rt.h" "$t/src/recomp/rt/rt.h" && diff -rq "$REG/base/gen$v" "$t/gen$v" > /dev/null; then
        mkdir -p "$rc/gen/obj-linux"
        for c in "$rc"/gen/*.c; do cp "$REG/base/rc$v/gen/obj-linux/$(basename "$c" .c).o" "$rc/gen/obj-linux/"; done
        RC="$rc" GENDIR="$rc/gen" NOGEN=1 bash "$t/src/recomp/build.sh" "$EXE10" linux > "$rc/build.log" 2>&1 || return 1
    else
        local exe="$EXE10"; [ "$v" = 11 ] && exe="$V11"
        RC="$rc" GENDIR="$rc/gen" bash "$t/src/recomp/build.sh" "$exe" linux > "$rc/build.log" 2>&1 || return 1
    fi
    echo "$stamp" > "$rc/stamp"
}
if on runs || on fps || on ini; then
    say "linux builds"
    for t in base head; do for v in 10 11; do
        build_linux $t $v || { fail "linux build $t v$v (see $REG/$t/rc$v/build.log)"; exit 1; }
    done; done
    pass "linux builds"
fi

# ---------- runs under the virtual clock ----------
ROUTE_KEYS="8:0x01:0.1;12:0x01:0.1;32:0x48:2"
ROUTE_INPUT="15:300,270,0;15.3:320,275,0;15.6:320,275,1;15.9:320,275,0;19:470,240,0;19.4:478,240,0;19.7:478,240,1;20.0:478,240,0;25:540,455,0;25.4:545,460,0;25.7:545,460,1;26.0:545,460,0"
# in flight from ~28 s: right trigger (thr+) held, released, pressed again (afterburner), left
# stick, A (fire), left trigger (thr-) with the right stick (look)
PAD_SCRIPT="30:0,0,0,0,0,0,1;33:0,0,0,0,0,0,0;34:0,0,0,0,0,0,1;35:0,0,0,0,0,0,0;36:0,0.6,0.4,0,0,0,0;38:1000,0,0,0,0,0,0;39:0,0,0,0,0.8,1,0;41:0,0,0,0,0,0,0"
[ -d "$REG/game" ] || cp -r "$GAME" "$REG/game"
# Every run happens in the same folder ($REG/run, a fresh copy of the game), so paths in the log and
# in a save file are the same for both trees; the results are then moved to $REG/<tree>/runs/<name>.
# keep=1 leaves the game copy there for the next run (a save, then a load of it: the save names
# the files the game has open).
RUN="$REG/run"
vrun() {   # tree ver name [VAR=value...]
    local t=$1 v=$2 n=$3; shift 3
    local exe_env=""; [ "$v" = 11 ] && exe_env="TG_EXE=$V11"
    if [ -z "$reuse" ]; then rm -rf "$RUN"; mkdir -p "$RUN"; cp -r "$REG/game" "$RUN/g"; fi
    cp "$INI16" "$RUN/topgun.ini"
    (cd "$RUN" && env -i PATH=/usr/bin:/bin HOME="$HOME" TZ=UTC LD_PRELOAD="$REG/vclock.so" VCLOCK_NS=2000 \
        TG_HEADLESS=1 TG_MUTE=1 TG_SECONDS="$SECS" TG_FPS=60 TG_SHOTS=1 TG_LOG="$RUN/run.log" TG_INI="$RUN/topgun.ini" \
        TG_KEYS="$ROUTE_KEYS" TG_INPUT="$ROUTE_INPUT" $exe_env "$@" "$REG/$t/rc$v/tgrc_game" "$RUN/g" > "$RUN/out.txt" 2>&1) || echo "exit $?" >> "$RUN/out.txt"
    local d="$REG/$t/runs/$n"; rm -rf "$d"; mkdir -p "$d"
    (cd "$RUN" && for f in *; do [ "$f" = g ] || cp -r "$f" "$d/"; done)
    rm -rf "$RUN/shots" "$RUN/run.log" "$RUN/out.txt"
}
same_run() {   # name: compare base and head
    local a="$REG/base/runs/$1" b="$REG/head/runs/$1" bad=0
    (cd "$a" && find . -type f ! -name out.txt | sort | xargs md5sum) > "$a.md5"
    (cd "$b" && find . -type f ! -name out.txt | sort | xargs md5sum) > "$b.md5"
    diff "$a.md5" "$b.md5" > "$REG/$1.diff" || bad=1
    diff "$a/out.txt" "$b/out.txt" >> "$REG/$1.diff" || bad=1
    local nshots; nshots=$(ls "$b/shots" 2>/dev/null | wc -l)
    if [ $bad = 0 ]; then pass "run $1: identical ($nshots screenshots, log, files; $(cat "$b.md5" | md5sum | cut -c1-12))"
    else fail "run $1: differs (see $REG/$1.diff)"; fi
}
if on runs; then
    say runs
    for t in base head; do
        vrun $t 10 v10wide
        vrun $t 10 v10narrow TG_WIDE=0
        vrun $t 10 v10orig TG_WIDE=0 TG_TERRAIN_FIX=0 TG_TERRAIN=0
        vrun $t 11 v11orig TG_PAD="$PAD_SCRIPT" TG_WIDE=0 TG_TERRAIN_FIX=0 TG_TERRAIN=0
        vrun $t 11 v11wide
        vrun $t 11 v11narrow TG_WIDE=0
        vrun $t 10 v10pad TG_PAD="$PAD_SCRIPT"
        vrun $t 11 v11pad TG_PAD="$PAD_SCRIPT" TG_WIDE=0
        # a quick save at 34 s, then a new run that loads it at 44 s (the save files must be identical too)
        vrun $t 10 v10save TG_SAVE_AT=34
        reuse=1 SECS=55 vrun $t 10 v10load TG_LOAD_AT=44
    done
    grep -q "savestate: Loaded" "$REG/head/runs/v10load/run.log" && ! grep -q "cannot reopen" "$REG/head/runs/v10load/run.log" \
        && pass "the quick save loads (all files reopened)" || fail "the quick save did not load cleanly (see $REG/head/runs/v10load/run.log)"
    for n in v10wide v10narrow v10orig v11orig v11wide v11narrow v10pad v11pad v10save v10load; do same_run $n; done
fi

# ---------- tgvm.ini ----------
irun() {   # tree name: a 3 s run with the tgvm.ini in $REG/ini/<name>.in (or none)
    rm -rf "$RUN"; mkdir -p "$RUN"
    [ -f "$REG/ini/$2.in" ] && cp "$REG/ini/$2.in" "$RUN/tgvm.ini"
    cp "$INI16" "$RUN/topgun.ini"
    (cd "$RUN" && env -i PATH=/usr/bin:/bin HOME="$HOME" TZ=UTC LD_PRELOAD="$REG/vclock.so" VCLOCK_NS=2000 \
        TG_HEADLESS=1 TG_MUTE=1 TG_SECONDS=3 TG_LOG="$RUN/run.log" TG_INI="$RUN/topgun.ini" "$REG/$1/rc10/tgrc_game" "$REG/game" > "$RUN/out.txt" 2>&1) || true
    rm -rf "$REG/$1/ini/$2"; mkdir -p "$REG/$1/ini"; cp -r "$RUN" "$REG/$1/ini/$2"
}
if on ini; then
    say ini
    mkdir -p "$REG/ini"
    # every option changed (superhi left out, so the file is written again)
    cat > "$REG/ini/changed.in" <<'EOF'
; a comment
 display = fullscreen
width=1280
height=720
scaling=pixel
vsync=off
fps_cap=75
volume=1.5
stick_rate=30
audio_filter=6000
movie_scanlines=on
widescreen=off
terrain_fix=off
terrain=original
pad=off
pad_deadzone=0.2
pad_curve=2
pad_range=300
pad_invert_y=on
pad_cursor_speed=500
pad_up=f1
pad_down=f2
pad_left=a+b
pad_right=f1|f2|f3
pad_start=esc
pad_back=enter
pad_l3=kp++a
pad_r3=0x3b
pad_lb=kp-
pad_rb=kp+
pad_a=tab
pad_b=space
pad_x=save
pad_y=load
pad_lt=bogus
pad_rt=thr-
pad_layout=3
EOF
    printf 'display=borderless\r\nvsync=1\r\nsuperhi=0\r\nwidescreen=1\r\nmovie_scanlines=off\r\npad_layout=2\r\npad_lt=kp-\r\npad_rt=kp+\r\n' > "$REG/ini/oldpad.in"
    printf 'pad_layout=1\nscaling=smooth\nsuperhi=on\nwidescreen=on\nmovie_scanlines=on\n' > "$REG/ini/layout1.in"
    rm -f "$REG/ini/defaults.in"
    for n in defaults changed oldpad layout1; do
        irun base $n; irun head $n
        a="$REG/base/ini/$n" b="$REG/head/ini/$n"
        if cmp -s "$a/tgvm.ini" "$b/tgvm.ini" && cmp -s "$a/run.log" "$b/run.log"; then
            pass "ini $n: tgvm.ini identical ($(md5sum < "$b/tgvm.ini" | cut -c1-12), $(wc -l < "$b/tgvm.ini") lines) and log identical"
        else fail "ini $n: differs ($a vs $b)"; fi
    done
fi

# ---------- warnings at -Wall -Wextra ----------
units() {   # dir [other dirs whose .c files may include files of dir]: the .c files no other file includes
    local dir=$1; shift
    local inc; inc=$(grep -ho '#include "[^"]*\.c"' "$dir"/*.c "$@" 2>/dev/null | sed 's/.*"\(.*\)"/\1/' | xargs -n1 basename 2>/dev/null | sort -u)
    for f in "$dir"/*.c; do echo "$inc" | grep -qx "$(basename "$f")" || echo "$f"; done
}
warnings() {   # tree -> $REG/<tree>/warn.txt (one normalised line per warning)
    local s="$REG/$1/src" o="$REG/$1/warn" W="-O2 -Wall -Wextra -Wno-format-truncation -fno-strict-aliasing"   # (the build's flags)
    rm -rf "$o"; mkdir -p "$o"
    {
        for f in $(units "$s/recomp/rt") $(ls "$s"/common/*.c 2>/dev/null); do
            I="-I$s/recomp/rt -I$s/common"
            gcc $W $I -c "$f" -o "$o/x.o"
            x86_64-w64-mingw32-gcc $W $I -c "$f" -o "$o/x.o"
            x86_64-w64-mingw32-gcc $W -DTG_DLL $I -c "$f" -o "$o/x.o"
        done
        gcc $W -c "$s/recomp/tgrc.c" -o "$o/x.o"
        x86_64-w64-mingw32-gcc $W -c "$s/recomp/tgrc.c" -o "$o/x.o"
        SI="$s/recomp/setup"; [ -f "$SI/setup.c" ] || SI="$s/tgvm"   # (older trees: the setup code in tgvm/)
        for f in $(units "$s/recomp/setup") $([ "$SI" = "$s/tgvm" ] && ls "$SI"/setup.c "$SI"/dosrun.c "$SI"/rmcpu.c "$SI"/menufix.c); do
            x86_64-w64-mingw32-gcc $W -DTG_NO_WHP -I"$SI" -I"$s/common" -c "$f" -o "$o/x.o"; done
    } 2>&1 | grep -E '^[^ ]+:[0-9]+:[0-9]+: warning:' | sed -E "s#$s/##; s#^([^:]*):[0-9]+:[0-9]+: #\1: #" > "$REG/$1/warn.txt" || true
}
#   obj (information): units with the same path in both trees whose machine code is identical
#   (-O2 -g0: no line numbers), Linux, MinGW and MinGW with TG_DLL. A change that only reformats or
#   removes dead code keeps it identical.
objcode() {   # compiler flags file -> code and read-only data, as text
    local t; t=$(mktemp -d)
    "$1" $2 -O2 -g0 -fno-strict-aliasing -c "$3" -o "$t/x.o" 2> /dev/null || { echo "compile failed"; rm -rf "$t"; return; }
    case "$1" in x86_64-w64-mingw32-*) od=x86_64-w64-mingw32-objdump;; *) od=objdump;; esac
    $od -d --no-show-raw-insn "$t/x.o" | tail -n +4; $od -s -j .rodata -j .rdata "$t/x.o" 2>/dev/null | tail -n +4
    rm -rf "$t"
}
if on obj; then
    say "object code"
    same=0; diffs=""
    for f in $(cd "$REG/head/src" && ls recomp/rt/*.c recomp/tgrc.c recomp/setup/*.c common/*.c 2>/dev/null); do
        [ -f "$REG/base/src/$f" ] || continue
        for cc in "gcc" "x86_64-w64-mingw32-gcc" "x86_64-w64-mingw32-gcc -DTG_DLL"; do
            case "$f" in recomp/setup/*) [ "$cc" = gcc ] && continue;; esac
            case "$f" in recomp/rt/*_win.c) [ "$cc" = gcc ] && continue;; esac
            set -- $cc
            fl="${2:-} -I$REG/BASE/src/recomp/rt -I$REG/BASE/src/recomp/setup -I$REG/BASE/src/tgvm -I$REG/BASE/src/common -DTG_NO_WHP"
            a=$(objcode "$1" "${fl//BASE/base}" "$REG/base/src/$f"); b=$(objcode "$1" "${fl//BASE/head}" "$REG/head/src/$f")
            [ "$a" = "compile failed" ] && continue      # (a file only #included by another)
            if [ "$a" = "$b" ]; then same=$((same + 1)); else diffs="$diffs $f($cc)"; fi
        done
    done
    echo "INFO object code identical for $same unit builds; differs:${diffs:- none}"
fi

if on warn; then
    say warnings
    warnings base; warnings head
    nb=$(wc -l < "$REG/base/warn.txt"); nh=$(wc -l < "$REG/head/warn.txt")
    # by message, not by file (the refactoring renames and splits files): which kinds grew?
    python3 - "$REG/base/warn.txt" "$REG/head/warn.txt" > "$REG/warn.diff" <<'EOF'
import sys, re, collections
def kinds(p):
    c = collections.Counter()
    for l in open(p):
        c[re.sub(r'^[^:]*: warning: ', '', l.strip())] += 1
    return c
b, h = kinds(sys.argv[1]), kinds(sys.argv[2])
for k in sorted(h):
    if h[k] > b.get(k, 0): print("NEW %d -> %d: %s" % (b.get(k, 0), h[k], k))
EOF
    if [ -s "$REG/warn.diff" ]; then fail "warnings: $nb -> $nh, new kinds (see $REG/warn.diff):"; head -20 "$REG/warn.diff"
    else pass "warnings: $nb -> $nh, none new"; fi
fi

# ---------- the Windows and distribution builds link ----------
if on dist; then
    say "dist builds"
    for t in base head; do
        s="$REG/$t/src"; ok=1
        RC="$REG/$t/rcinst" bash "$s/recomp/build_dist.sh" "$REG/$t/dist" > "$REG/$t/dist.log" 2>&1 || ok=0
        [ $ok = 1 ] && pass "dist $t: topgun.exe (TG_DLL), tgrc.exe, tgsetup.exe build" || fail "dist $t (see $REG/$t/dist.log)"
    done
    # head only: game.dll against head's topgun.exe import library, and build.sh win
    s="$REG/head/src"
    if RC="$REG/head/rcinst" GAMEDLL="$EXE10" bash "$s/recomp/build_dist.sh" "$REG/head/dist" > "$REG/head/dist_dll.log" 2>&1 && [ -f "$REG/head/dist/game.dll" ]; then
        pass "game.dll links against head's topgun.exe"; else fail "game.dll (see $REG/head/dist_dll.log)"; fi
    # build.sh win for both (recomp/regress/winsmoke.ps1 runs them on Windows)
    for t in base head; do
        rc="$REG/$t/rcwin"; rm -rf "$rc"; mkdir -p "$rc/gen"; cp "$REG/$t/gen10"/* "$rc/gen/" 2>/dev/null || gen $t 10 "$EXE10"
        if RC="$rc" GENDIR="$rc/gen" bash "$REG/$t/src/recomp/build.sh" "$EXE10" win > "$rc/build.log" 2>&1; then pass "build.sh win ($t)"; else fail "build.sh win $t (see $rc/build.log)"; fi
    done
    for t in base head; do grep -c 'warning:' "$REG/$t/dist.log" | sed "s#$REG/##" | tr '\n' ' '; echo; done
fi

# ---------- fps: real time, no cap ----------
frun() {   # tree n
    local d="$REG/$1/fps$2"; rm -rf "$d"; mkdir -p "$d"; cp "$INI16" "$d/topgun.ini"
    (cd "$d" && env -i PATH=/usr/bin:/bin HOME="$HOME" TG_HEADLESS=1 TG_MUTE=1 TG_SECONDS=45 TG_FPS=0 TG_LOG="$d/run.log" TG_INI="$d/topgun.ini" \
        TG_KEYS="$ROUTE_KEYS" TG_INPUT="$ROUTE_INPUT" "$REG/$1/rc10/tgrc_game" "$REG/game" > /dev/null 2>&1) || true
    # frames drawn from t=30 to t=40 (in flight)
    awk '/perf t=30\./ { split($0, a, "frames="); split(a[2], b, " "); f30 = b[1] } /perf t=40\./ { split($0, a, "frames="); split(a[2], b, " "); f40 = b[1] } END { printf "%.1f\n", (f40 - f30) / 10 }' "$d/run.log"
}
if on fps; then
    say fps
    fb=""; fh=""
    for i in $(seq "$FPSRUNS"); do fb="$fb $(frun base $i)"; fh="$fh $(frun head $i)"; done
    avg() { echo "$@" | awk '{ s = 0; for (i = 1; i <= NF; i++) s += $i; printf "%.1f", s / NF }'; }
    echo "fps in flight (cap off): base$fb (avg $(avg $fb)), head$fh (avg $(avg $fh))"
    awk -v b="$(avg $fb)" -v h="$(avg $fh)" 'BEGIN { exit !(h >= b * 0.97) }' && pass "fps: head $(avg $fh) vs base $(avg $fb)" || fail "fps: head $(avg $fh) < base $(avg $fb) - 3%"
fi

echo "regress: $FAILS failed"
exit $((FAILS > 0))
