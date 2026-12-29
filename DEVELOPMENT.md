# Development notes — Top Gun: Fire at Will recompiled

How the project is built and tested, followed by technical notes on the game and the runtime.
See [README.md](README.md) for an overview.

## Background

The port started as `tgvm`, a host that ran the original REL586.EXE unchanged inside a Windows
Hypervisor Platform virtual machine (ring 0, own GDT/LDT/IDT) and provided DOS, DPMI, VESA,
mouse, keyboard and a Sound Blaster 16 around it. Its fixes were then carried over to a static
recompilation, which needs no hypervisor and is what the installer ships. tgvm has been removed
from the repository; what the recompiled game kept from it is the CD copy, the 1.1 update and
the menu fix in `recomp/setup/`, the settings file name `tgvm.ini`, `common/` (settings table,
Sound Blaster 16) and the window code in `recomp/rt/display_win.c`. Older notes from the
reverse-engineering stage are kept outside the repository.

## Build

All scripts run in WSL (Ubuntu) with gcc and MinGW-w64 (`x86_64-w64-mingw32-gcc`). Call `wsl`
from PowerShell (Git Bash mangles `/mnt` paths).

- Development build: `bash recomp/build.sh REL586.EXE [linux|win]` recompiles the given game
  executable into `~/rc/gen-*` and links it with the runtime: `~/rc/tgrc_game` (Linux, headless
  tests) or `~/rc/tgrc_game.exe`. `NOGEN=1` relinks the runtime only. The generated C is a
  translation of the game and never goes into the repository.
- Installer contents: `bash recomp/build_tcc.sh OUT` (TinyCC from source),
  `bash recomp/build_gcc.sh MINGW64 OUT` (a WinLibs MinGW-w64 gcc trimmed to the files in
  `recomp/gcc_files.txt`; with `GEN INC` added it works that list out again, for a new WinLibs
  version), then `TCC=.. GCC=.. bash recomp/build_dist.sh` writes `tgrc_dist/` next to
  the repository (topgun.exe, tgsetup.exe, tgrc.exe, fixes.txt, include/rt.h, libtopgun.a,
  topgun.def, gcc/, tcc/).
- Installer: `ISCC.exe recomp\installer\topgun_rc.iss` (Inno Setup 7), then delete `tgrc_dist\`.
  Run `recomp\regress\instsmoke.ps1` before every installer.
- Zip version (no installer): `bash recomp/build_zip.sh tgrc_dist OUTDIR`. The player copies CD 1 into
  `game\` and CD 2 into `game\CD2\` by hand; when `game\REL586.EXE` is missing, topgun.exe starts
  `tgsetup.exe /prepare`, which unpacks CD 1's INSTALL.RES, writes TOPGUN.INI and builds game.dll.
  Test: `recomp\regress\zipcheck.ps1`.
- On GitHub: `.github/workflows/installer.yml` does all of the above on every push, with fixed
  versions of WinLibs, TinyCC and Inno Setup, and keeps the installer and the zip as
  the run's `installer` and `zip` artifacts. No game files are on GitHub, so the regression tests still run locally.
- Release: raise `AppVersion` in `recomp/installer/topgun_rc.iss` on main, then on GitHub choose
  Actions > Installer > Run workflow and enter that version. This makes a draft Release with the
  installer, a build attestation and the bundled compilers' source code (`recomp/compiler_sources.sh`,
  pinned in `compiler_sources.txt`). Check the draft and publish it by hand; that makes the tag.

Build flags: -Wall -Wextra -Wno-format-truncation (snprintf into fixed buffers is intended).
build.sh uses -flto; build_dist.sh must not: with LTO, topgun.exe's exports to game.dll broke.

## Game versions

v1.0 (CD, 1,753,157 bytes) and v1.1 (official TGV11 patch, 1,757,749 bytes) both work; the build
is detected by size. Fix and hook addresses are written as v1.0 addresses and mapped with `A()`
in `recomp/rt/game.c`. The tool that finds a v1.0 address in another build is kept outside the
repository. Fixes are based on v1.0 first, since not every player installs 1.1, and the 1.1 patch
is never shipped.

Decompiling (to read the game's code) is done with Ghidra; the scripts for it are also kept
outside the repository, and building the game does not need them. Never commit decompiled code.

## Tests

Testing rules: never play sound and never open a window (`TG_HEADLESS=1`, `TG_MUTE=1`); work on
a scratch copy of the game, never an installed game or AppData.

- `recomp/regress/regress.sh BASE HEAD` (WSL; refs, or WORK for the working tree; work folder
  ~/reg): tgrc output for v1.0/v1.1, headless muted runs of the Linux build under a virtual clock
  (`recomp/regress/vclock.c` makes them bit-exact: boot, menus, Instant Action flight,
  widescreen on/off, v1.0/v1.1, pad script, quick save + load), tgvm.ini cases, object code,
  warnings, all builds incl. game.dll, fps in flight. About half an hour; `ONLY=gen,runs,...`
  picks checks.
- `recomp\regress\setupcheck.ps1` (Windows): tgsetup.exe /patch on a game copy (1.1 update in
  the interpreter, menu fix), base against head. It also stages the game copy the next two use.
- `recomp\regress\winsmoke.ps1 -Builds base,head`: the runtime's Windows build over the flight
  route, with TG_WAV.
- `recomp\regress\instsmoke.ps1 [-NoGcc] [-Patch]`: the installer's layout from tgrc_dist\ in a
  scratch folder, tgsetup /compile (or /patch), then topgun.exe over the flight route.
- `recomp\fly.ps1 -Exe .. -Game ..`: the flight route on its own.
- Environment switches: every TG_* switch is listed with what it does in `recomp/rt/env.c`.
  Analysis helpers (recorded audio, terrain map dumps) are kept outside the repository.

## Fixes to the original game

Carried over from tgvm and built in by the recompiler (`recomp/fixes.txt` and `recomp/rt/fixes.c`;
addresses in `recomp/rt/game.c`):
- Frame timing: sim clock at 1/10000 s (hook 0x8ec10 + scale 0x134c9d), keyboard stick replaced
  (0xa7a1c, fixed 20 Hz ramp), movie pacing (FVF hook 0x61914), v-sync/fps cap.
- Sound: FX volume patches (0x5ed89, 0x5ed3e); music/engine silent after the in-flight menu fixed.
- Input: DOS console input from the BIOS queue, so Esc works in menus and skips movies;
  Shift+arrows = camera only; I/O zoom.
- Main menu: "EXIT TO DOS" reads "EXIT" (`recomp/setup/menufix.c` builds game\TOPGUN_TGVM.RES
  from the player's TOPGUN.RES; opens of TOPGUN.RES are redirected to it).
- In-flight menu: Esc closes it (UIROOMS.DAT ACT_248 `ESCKEY 0` read as `206`).
- CD 2: served from `game\CD2` when the theater needs disc 2, so no swap prompts.
- Volume sliders no longer scaled by master twice; SUPERHI terrain on by default.
- Banked terrain drawn too narrow (`terrain_fix`, see below).

## Technical notes (development log)

### The recompiler and runtime (from 27 Nov 2026)

`recomp/` holds the static recompiler (`tgrc.c`: x86-32 -> C, one function per entry point) and
the native runtime (`rt/`: no hypervisor, Linux and Windows x64). Build in WSL:
`bash recomp/build.sh <REL586.EXE> [linux|win]` -> `~/rc/tgrc_game[.exe]` (generated C in
`~/rc/gen-*`, never in the repo; `NOGEN=1` relinks the runtime only; a `DRIVERS/SOUND/HMIDRV.386`
next to the EXE is recompiled too). WSL copies: `~/tg/game` (v1.0, partial data, Audio=NONE),
`~/tg/v11/REL586_v11.EXE` (the 1.1 exe). Windows tests need a real copy of the game folder
(robocopy an install's game\ /XD CD2 to a scratch folder; restore its TOPGUN.INI after runs);
`recomp/fly.ps1 -Exe .. -Game ..` runs the flight route headless and silent.

- Runtime modules (separate units since the Nov 29 refactor; rtint.h lists them, each has a
  header of what others use): host.c (log, clock, locks), main.c (start-up in named steps, crash
  report), loader.c (EXE, game.dll), rt.c (descriptors, lookup, x87, vectors, PIT/PIC, ports, IRQ
  delivery), video.c, input.c, pad.c, overlay.c, settings.c (tgvm.ini), dos.c (DOS, DPMI, paths,
  CD 2, EXIT-label RES), display_win.c (D3D11 window), sb.c (adapter for common/sb16.c),
  fixes.c + fixes.txt (game fixes as hooks/patches the recompiler builds in), wide.c,
  savestate.c (each module saves/loads its own part), interp.c (x86 interpreter for code built
  at run time), game.c (A() address map), env.c (every TG_* switch, listed with what it does).
  Built with -flto (RTFLAGS= to turn off). `common/` holds
  ini.c + hostcfg.c (tgvm.ini as one table of items), sb16.c (the Sound Blaster), bytes.h.
- Sound: the game loads sw168s + tr8st from HMIDRV.386. tgrc recompiles the sb/sw/tr drivers as
  modules (offset addressing, cs_b/ds_b, immediates read live because the drivers patch them);
  rt_lookup recognises a loaded driver by its bytes. tr8st assembles its mixing loop at run time:
  that runs in interp.c. Recorded audio matched the earlier hypervisor version (tgvm) per second on the 1.1 game.
- Tricks handled: `push x; ret` (rt_continue), call/pop-reg-ret (shadow stack rt_shadow unwinds),
  Watcom `INT n; RET` table, jump tables `[reg + table]`, far calls (rt_far, RETF pops CS).
- Verified headless: boot, intro movies paced, main menu (matched tgvm), Instant Action flight
  with stick, sound levels; v1.0 and v1.1.

### Enhancements in the recompiled runtime (27-28 Nov 2026)

All switchable in tgvm.ini; each leaves the original behaviour when off.
- Controller (rt/pad.c, rt/overlay.c): XInput pad; left stick writes the game's stick values
  (0x2196f2/f4, +-330) from kbd_stick; buttons press the game's keys (Ace Combat-style layout,
  `pad_*` keys, `pad_layout`); held buttons repeat; triggers default to `thr+`/`thr-` (KP+ stops at
  100%, so thr+ sends > from 100% and thr- sends < while the afterburner is lit; plane ptr v1.0
  0x15b6c0 = v1.1 0x15b6b4, level +0x9b, AB +0x9f; `kp+`/`kp-` = the old keys; layout 3 moves them over); menus get a pad-driven pointer. Setup ->
  JOYSTICK opens a controller screen drawn by the runtime (UIROOMS action 52/203, hooked at the
  action lookup 0x89370). Quick save/load can be put on a button.
- Widescreen (rt/wide.c, `widescreen=on|off`, TG_WIDE=854|0): mode 0x101 reported 854x480 with
  1024-byte lines (video.c VPITCH); menus use the game's 1024-line UI code, kept 640 wide and
  centred by moving the video window pointer 0x139e78; 3D views widened (0x51cdc); cockpit RLE
  picture (0x66920) placed row by row; 2D after the 3D view drawn into the centred area for the
  cockpit and HUD-only views (screen pointer 0x13abc0 moved from 0xb24cc's return to the present
  0xb4ea8); map 0x4a314, outside-view info bar 0x53c90 handled; buffers reserved at start for
  640x480 (0xb138b, 0xb13e6, 0xb1446) enlarged. Recompiler fix kinds `pitch` (ES: displacements,
  code range) and `pitchimm` (one instruction) turn multiples of 640 into rt_pitch.
  Playtest fixes (28 Nov, all proven by replaying playtest quick saves): the 2D shift happens
  before 0x235ce/0x23692 (after the 3D scene) and before 0x23712 (x3 steps); full-width views go
  to row 479, the cockpit picture is solid below each view's own bottom; the cockpit run table
  (0x63aa0) is coded host-side (it overflowed onto 0x17d248); the terrain column tables
  0x2632c0/0x265c00 are moved by the new fix kind `remap` (1024 columns were too few when banked);
  the HUD projection 0x6be00 output loses the offset while centred (not for PIP views 10-12),
  the HUD drawing area 0x17d250 moves with 0x13abc0, PIP offsets are taken back per frame
  (wide_pip_shift); the in-flight menu is centred from 0x855e4; a quick load re-codes the run
  table. Open: the F8 gun X right of the target (not proven a bug). Debug method that worked: a
  temporary `before` hook on the text routine 0x83a38 / projection 0x6be00 logging position and
  the rt_shadow chain, on a replay of the player's quicksave.tgs (TG_LOAD_AT).
  Field of view (30 Nov): every full-screen view's angle is 0xc58/16384 turn = 69.4 degrees across;
  0xc0e0c makes focal = half the (16-rounded) view width / tan(angle/2), x and y alike. So the
  widened view drew the 4:3 picture zoomed 1.33x (focal 612 vs 462, measured).
  wide_fov_angle raises the angle at 0xc0e0c entry (only for 0xc58 and views wider than 640) so
  the focal stays 462: middle = 4:3 picture, 85 degrees across (no setting, 30 Nov). The side stretch itself is plain rectilinear perspective (1/cos^2 of the angle off
  centre: 1.48x at the 4:3 edge, 1.84x at the wider edge). Original shortcut found: the terrain
  routines (0xc94f0 and 5 more read 0x23ca48 * 0x2365c8) take tan(ratio * half angle) for the
  turned (banked) square instead of ratio * tan(half angle), so banked terrain is drawn narrower than
  objects (4:3 5%, wide 9-15%) and jumps in width every 5.6 degrees of roll (seen as the
  canyon stretching while banking); wide_terrain_angle (before 0xb2765) corrects 0x23ca48 when
  tgvm.ini `terrain_fix=on` (default, 4:3 too; TG_TERRAIN_FIX). `terrain=smooth` (default; TG_TERRAIN; rt/terrain.c, which
  also holds terrain_fix): forces 1-pixel columns (0x23ca24=0 and drawers 0xc3334/0xc32b0, set
  before 0xb2765 each view) and replaces the 1-pixel row routines 0xca4e4 / 0xca910 (haze) by guards:
  bilinear heights from the 4 cells around each step, colour by 4x4 ordered dither among the 4 cells'
  own palette indices (an RGB blend + nearest palette colour gave bands and foreign colours), and
  dithered from the previous row's cells down each new column piece. Rows leaving the map
  (0xcaa38/0xcaccc) stay original. `terrain=original` + `terrain_fix=off` = the original game
  (regress run v10orig/v11orig). `terrain_noise` (default on): map-fixed value noise for irregular colour edges and rough slopes.
  Scroll Lock in the window cycles original / smooth / smooth + detail live (not saved). Finer LOD bands
  (0x262ab0.., set by 0xc8a50) were tried: no visible change at canyon altitude, dropped.
  `terrain_color` (default on, smooth only): each terrain pixel also gets a full-colour value, the
  map's colours sampled per pixel at the map point between the row below's step and this row's
  (bilinear over 4 cells, haze table applied per cell, coarse+fine noise as brightness), kept per
  square-buffer offset (sq_* arrays, base 0x23ca1c); at the end of the view setup (before 0xb2a7c,
  after the turn 0xc2b74: screen pixel (r,c) <- square offset rowtab 0x238340[r] + coltab
  0x239ab0[c]; unturned = straight) mapped to a screen overlay; published at the present (wide_present
  -> terrain_present), copied at video.c snapshot, applied by terrain_apply in compose/compose_snap
  where the 8-bit pixel still equals the index the terrain wrote (objects/HUD over it stay). Overlays
  older than 0.3 s are ignored (menus). Low-res modes (0x13f0a8 != 0) are skipped.
  1 Dec: per pixel only a record (gen, map point, light, index, haze level) is kept (sq_px); the
  colour is worked out at the view's end on a worker pool (t_rows, 8 threads) - rows cost 7.6 ms,
  colour 3.3 ms per frame on the canyon (WSL timing, DBG_PROF in a debug build). Light =
  coarse+fine noise and hillshade (slope cache t_sc, central differences, sun NW 40 deg,
  TG_TERRAIN_SHADE strength, fades when a pixel spans > 2048 map units). Overlay buffers: build /
  presented / on screen / snapshot; "on screen" is set after the present call returns (before
  0x23789 and 0xb465b: terrain_shown) - pairing with the frame being copied gave crack lines.
  Camera: t_cam_fit fits each view's camera from its recorded rows (a row's middle point = camera +
  |step| * f * dir; y0 = a + b/d; sc = k/d): f = 462 at 4:3 focal, residual ~1 px. `terrain_mesh`
  (default on, with terrain_color): t_mesh projects the map's cells within t_mesh_far (7e5 map units)
  with that camera and rasterises two triangles per cell (perspective-correct map point, light per
  vertex, z-buffer) in bands on the worker pool into the same per-pixel records (haze bit 0x80 = mesh
  pixel: the index to keep is read from the screen after the turn, the mesh can cover sky). Beyond,
  the columns stay. Speed (WSL, canyon): rows 7.6 ms, colour 2 ms, mesh +2 ms. Never write a shared
  flag per pixel from the workers (ov_dirty did: 5 ms). `far` is a Windows macro: don't name a
  variable that.
  60 fps (the minimum): each row's columns are shared by 8 threads (t_row_cols / t_cw_*: spin-wait
  only between a view's first row and its end, per-thread slope caches, c40/top summed after); rows the
  mesh covers skip noise and light. Worst cases on the canyon save (outside view, banked, climb):
  6-9 ms a frame in WSL (DBG_PROF). `terrain_gpu` (default on, with terrain_mesh; TG_TERRAIN_GPU; rt/terrain_gpu_win.c, 1 Dec): the window's D3D11 draws the surface at its own resolution to the farthest row instead of t_mesh. terrain.c keeps a versioned copy of the map (t_map_check: 256x256 tile numbers + each different 64x64 block once; canyon = 82 height / 95 colour blocks; rescanned when the tile tables move and once a second) and per frame a terrain_gview in the same 4 overlay slots (camera from t_cam_fit, vertical table resampled to 256 entries uniform in 1/d, the turn square->frame fitted from rowtab/coltab (residual < 1 px), haze tables, palette, and the height table 0x2626b0, which changes with the flight: it is not part of the map). terrain_apply puts alpha 0xff on the terrain's own pixels; the window draws the frame with that alpha, then the surface blended by dest alpha (so cockpit, objects, sky stay). Meshes from SV_VertexID (since 1 Dec evening): rings fixed to the map (vs_ring): ring k = 256x256 points 2^k cells apart around the camera, heights the average of the 2^k x 2^k cells (k<=2 in the shader, k>=3 from a 2048x2048 pyramid of 8x8-cell averages with mips, wrap sampler), blending to the next ring's heights over 0.7-0.9 of the half width; the outer ring skips the inner ring's square. Enough rings to reach terrain_distance x the last row. (The earlier far grid across the view sampled different ground as the view moved: far hills wobbled.) Fog: a steady ramp in ground distance (start and slope followed at 3% a view, up to the highest level seen); light and detail fade out with the fog. Vertices nearer than the nearest row mark their triangles invalid (else behind-camera vertices threw triangles across the view). Colour/light/haze as t_map_rgb + t_light. Headless check: TG_GPU_SHOTS=WxH writes *_gpu.ppm beside each shot with the same picture (and logs draw ms: 0.5-0.7 ms at 2560x1440 on the RX 7900 GRE). terrain_gpu_ready is only set by a window or TG_GPU_SHOTS, so Linux/headless runs keep the CPU path (37 canyon shots identical to before). Clouds (tgvm.ini `clouds`, default smooth; TG_CLOUDS): the cloud layer is one flat texture at height 0x23ca30, 64x64 tiles of 64x64 texels (tile table 0x23c998, the map's 'sky' file loaded by 0xb1b78), drawn by 0xd9c58 (below) / 0xd9b30 (above) through 0xda388, one call per square row to 0xc3bf4/0xc3c68/0xc3cf4 (1/2/4 px a step, 0x23ca50) or the hazed 0xc3d84/0xc3e18/0xc3eb4 (fog 0x222f10 + 0x268c70); EAX,EDX texture point, EBX,ECX step, [ESP+4] first pixel. Hooks cloud_row* record each pixel (sq_px, haze flag 0x40) and each row's texture line (t_crw); the colour pass blends the 4 texels (CPU) and marks class 2. Frame alpha now carries the class (1 terrain, 2 clouds) and the GPU passes blend by a 2x2 share of it (no more dest-alpha). View records begin at terrain_view_setup (t_view_begin) since clouds are drawn before 0xc94f0. Camera fit (f3c9ead): rows with a step under 2048 units are left out (the game rounds near steps), row distance from the row's exact first point, true centre column found (0x23c9cc is ~3 columns off in the outside view); error 0.04 column. Haze table even in log d (7671b37). Outside the 256x256 map the game uses a second tile set (0xcaa38: 0x23c99c/0x23c9b4/0x23c9bc); the GPU draws them too (492d4be: cells whose x and y differ in bit 14 take the outer tiles). Terrain vs objects (1 Dec, open): the game's voxel terrain is only true perspective when level (columns stand on the ground point's column; rows' sc linear in height), while objects use the engine's true 3D camera: world point (X,Y,Z) -> (X, -Z, Y) (0x6bde8) minus camera 0x236614/18/1c (floats), times the 3x3 at 0x236558 (0xbf334: out_i = sum_j in_j M[3j+i]), then 0xd0320: x = cx 0x2365fc + x*0x236540 (double, 462.08; 616.59 in some views) / z, y = cy 0x2365f8 + y*0x236548 / z (centre 427,200 in mission 1 outside view). Pitch shows in M row 2 and 0x265ba0/a4 (cos, sin). htab[i] = i * 65536 * cos(pitch) (57654 at 28.4 deg). A pitched camera's rows obey z = F|D| = d cos + H sin (|D| the row's step, d its ground distance), so C and H can be fitted linearly from rows; map units per world unit about 320 (rough fit; not exact yet). DBG_CAM3D logs all of this. Done (terrain_3d, default on): world <-> map from 0xb15a0 (camera into the map: u = (x + 262144) * 256, v = (262144 - y) * 256 in map units, altitude = z), terrain heights = byte << 0x268c44 (the engine's ground: 0xb1528), engine camera into the view record (e3*), the GPU ring vertices projected with it straight into the frame (the rotation includes the bank; centre 0x2365fc/f8 + the view's corner). DBG_TRUE3D: the game's own rows sit at an implied ground of -13..-17 world units (mission 1 outside view) and their near rows go wild: the game's terrain is what floated. Old: Plan: draw the GPU terrain in true 3D with that camera so it matches the runway/aircraft (the runway looked as though it was floating in mission 1's outside view, shift + keypad orbits the camera). Terrain renderer = Comanche-style voxel: per screen row front to back, 64x64 height/colour
  tiles (0x23c9b8 heights via table 0x2626b0, 0x23c990 colours), one flat colour per cell column,
  y-buffer 0x2632c0 (inner loops 0xca4e4/ca628/ca778/caa38). Replaying a Windows quicksave on the
  Linux build needs the save's absolute paths remapped and `long pos` read as 4 bytes (debug-only
  patch, not in the repository).
- Save mid-mission (rt/savestate.c): F11/F12 or pad; quicksave.tgs next to the program. Taken and
  put back at kbd_stick's start; a load needs the same C call chain (rt_shadow), i.e. a mission
  started the same way. Tests: TG_SAVE_AT / TG_LOAD_AT.
- Mods folder (rt/dos.c mod_path): a file in mods\ next to the program, at the same path as in the
  game folder (disc 2's files without CD2), is read instead of the game's. Read-only opens only.
- Movies (1 Dec 2026; rt/video.c movie_blit, rt/movie_gpu_win.c; tgvm.ini `movie_filter=smooth|original`,
  TG_MOVIE_FILTER): all FVF/SVF movies are 320x200 (header +0x66/+0x68), 5-6-5 colour, from a block
  codec (library at 0x110000: most of a frame is flat 2x2/4x4/8x8 blocks, measured). Both players
  (0x60590, 0x609b0; one source file, fvfapipu.c) read 0x1812cc (v1.1; = MOVIE/DPIX: 0 OFF, 1 LO8,
  2 HI8, 3 HI16, 4 HI16+DPIX). At 4 the codec decodes into a 0x20a00 buffer and 0x8b0d1 (v1.1
  0x8b4b1, set up by 0x8b21d) doubles it to the screen at row 40 (every pixel twice, every other
  line); at 3 the codec draws 1:1 in the middle. A `before` hook there keeps the buffer (0x139e4c),
  bank (0x139e80) and window address (0x139e74) (v1.0 addresses; all moved -0x10 in v1.1); a snapshot whose screen equals the doubled copy carries the frame; the window
  draws it over the doubled picture: bilateral 5x5 at 320x200 (sigma 1.2 px, 0.1 colour), then a
  cubic B-spline to the window plus a +-1 step dither (0.07 ms at 1440p, 0.13 ms at 4K, RX 7900 GRE).
  Catmull-Rom/Mitchell kept the 2-pixel staircase on edges; 0.05 left block steps. Tests:
  TG_DUMP_FRAMES also writes the kept frame (*_movie_X_Y.ppm), TG_MOVIE_SHOTS=WxH the GPU picture
  (*_gpu.ppm) with its time in the log. Seen: MOVIE=HI8 with widescreen on draws garbage (1024-byte
  lines vs the movie's 640), not fixed.
- Not done: updated sound mixing (the driver's own 16-bit mixer tr16st only takes 16-bit samples;
  a host mixer reading the SOS records is the proposed route, not started).

### Installer for the recompiled game (28 Nov 2026)

`TopGunFireAtWill-Recompiled-Setup.exe` (root, ~22 MB; own AppId, default folder
`%LOCALAPPDATA%\Programs\Top Gun Fire at Will Recompiled`, next to an install of the earlier tgvm version). It ships
topgun.exe (runtime built with `-DTG_DLL`, loads `game.dll` from its folder), tgsetup.exe
(`recomp/setup/`: CD copy + menu fix, the 1.1 update through `rmcpu.c`, a real-mode
interpreter), tgrc.exe + fixes.txt + include\rt.h, a trimmed MinGW gcc
(gcc\) and TinyCC (tcc\, fallback). At install tgsetup recompiles the player's REL586.EXE in
%TEMP% and builds game.dll (gcc -O1, ~45 s); the C is deleted. topgun.exe rebuilds game.dll
itself if REL586.EXE changes. An installed REL586.EXE can stand in for CD 1.
Build: `recomp/build_tcc.sh OUT`, `recomp/build_gcc.sh MINGW64 OUT` (WinLibs zip),
`TCC=.. GCC=.. recomp/build_dist.sh` (-> root tgrc_dist\), `ISCC recomp\installer\topgun_rc.iss`,
then delete tgrc_dist\. Test tgsetup.exe directly with TG_HEADLESS=1 (no window), never the
Inno setup silently.
