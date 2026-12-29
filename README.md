# Top Gun: Fire at Will — recompiled for Windows

An unofficial, native 64-bit Windows 10/11 version of the 1996 DOS game *Top Gun: Fire at Will!*.
It is a static recompilation: no emulator, no virtual machine. At install time the recompiler
(`tgrc`) translates the game's own x86 program (REL586.EXE) into C, which a bundled compiler
turns into `game.dll` on the player's PC. That DLL runs on a native runtime (`recomp/rt/`) that
provides what the game expected from DOS, DOS/4GW, VESA video, the mouse, keyboard and Sound
Blaster 16, through Direct3D 11, XInput and Windows audio. Fixes for bugs in the original game,
and optional enhancements (widescreen, controller support, a GPU-drawn 3D environment, smoother
movies), are built in; each can be switched back to the original behaviour in `tgvm.ini`.

**No game files are in this repository or in the installer.** The player supplies their own
CDs (or images of them); the game is copied and recompiled from that copy. Both v1.0 (as on the
CD) and the official v1.1 update are supported.

## Layout

- `recomp/` — the recompiled game
  - `tgrc.c`, `x86dec.h` — the static recompiler (x86-32 -> C, one function per entry point)
  - `rt/` — the native runtime: loader, DOS/DPMI services, video, input, controller, sound,
    Direct3D 11 display, GPU terrain, widescreen, save states, and an interpreter for code the
    game builds at run time
  - `fixes.txt` — game fixes and patches that the recompiler builds in
  - `setup/` — `tgsetup.exe`: copies the game from the player's CDs, applies the 1.1 update (in
    a small real-mode DOS interpreter), makes the "EXIT" menu label, and runs the recompile
  - `installer/` — Inno Setup script and the README shipped with the game
  - `build.sh`, `build_dist.sh`, `build_gcc.sh`, `build_tcc.sh` — build scripts (WSL)
  - `regress/`, `fly.ps1` — regression and smoke tests
- `common/` — the `tgvm.ini` settings table and the Sound Blaster 16 emulation
- [DEVELOPMENT.md](DEVELOPMENT.md) — how to build and test, and technical notes

The settings file is called `tgvm.ini` for historical reasons: the project began as `tgvm`, a
host that ran the original executable inside a Windows Hypervisor Platform virtual machine.
That version has been retired in favour of the recompilation.

## Build

All build scripts run in WSL (Ubuntu) with gcc and MinGW-w64 installed. See
[DEVELOPMENT.md](DEVELOPMENT.md) for details and the test scripts.

- Development build: `bash recomp/build.sh REL586.EXE win` recompiles a copy of the game's
  executable and links it with the runtime. The generated C stays outside the repository: it is
  a translation of the game and is never committed or shipped.
- Installer contents: `bash recomp/build_dist.sh [DIST]` builds `topgun.exe`, `tgsetup.exe`,
  `tgrc.exe` and the files that go with them; `build_gcc.sh` and `build_tcc.sh` prepare the
  bundled compilers.
- Installer: `ISCC.exe recomp\installer\topgun_rc.iss` (needs Inno Setup).
- Zip version, without an installer: `bash recomp/build_zip.sh DIST OUTDIR`.

GitHub Actions builds both from this source on every push
([installer.yml](.github/workflows/installer.yml)).

## Settings

`tgvm.ini` in the install folder holds display (window, borderless, full screen, scaling,
v-sync, frame cap), sound, widescreen, terrain and movie options and the controller buttons.
Every enhancement can be switched back to the original game's behaviour there.

## Bundled compilers

The installer includes MinGW-w64 GCC (from WinLibs; GPL 3 with the GCC Runtime Library
Exception, plus the licences of binutils, MinGW-w64 and the libraries gcc uses) and TinyCC
(LGPL 2.1), so that the game can be recompiled on the player's PC. Their licences are installed
with them, and the source code of the exact versions shipped is attached to each GitHub Release.

## AI assistance

For full disclosure I used Claude to help me implement this, the end product is a result of hours of testing and tweaking.

## Licence

The code in this repository is released under the MIT License (see [LICENSE](LICENSE)).

## Disclaimer

This is an unofficial fan project. It is not affiliated with, endorsed by or supported by
Spectrum HoloByte, MicroProse, Paramount Pictures or any other owner of the game or the film.
*Top Gun* and *Top Gun: Fire at Will!* are trademarks of their respective owners and are used
here only to identify the game this project works with. You need your own legally obtained copy
of the game to use it.
