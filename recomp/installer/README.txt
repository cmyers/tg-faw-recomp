Top Gun: Fire at Will (1996) for Windows 10 and 11, recompiled
===============================================================

This is an unofficial way to play the original DOS game on modern Windows as a native 64-bit
program. It does not include the game. During setup it asks for your own Top Gun: Fire at Will
CDs: the discs, .iso images of them, a .zip holding the images, or the REL586.EXE of a copy you
have installed already (for example the earlier hypervisor version). It copies the game from
them (about 1 GB) into the game folder inside the install folder, where your saved games and
settings are kept too.

Setup then translates the game's own program (REL586.EXE) into a native one for this PC. It
does that on your PC, from your copy, with the C compiler that comes with it (gcc; the small
TinyCC is used instead if gcc fails): the result is game.dll in the install folder. This
takes about a minute. If REL586.EXE changes
later (for example you apply the 1.1 update), the game does it again by itself the next time
it starts.

CD 2 holds the movies and voices of the later theaters; if it wasn't copied, use
"Add CD 2" in the Start menu. With both CDs copied the game never asks you to swap discs.
A reference card PDF (named like *RefCard*.pdf) kept next to setup is copied in too.
The official version 1.1 update (TGV11.EXE, from 1996) is applied if you choose it in setup or
keep it next to setup or next to your CD images.

Requirements
- Windows 10 (1809) or Windows 11, 64-bit. Nothing else: no hypervisor, no other downloads.

Playing
- Alt+Enter switches between a window and full screen.
- Keypad or arrow keys fly the plane, keypad +/- for throttle, Space to fire.
- Shift + arrows looks around (F8 is the 3D cockpit; T locks your view onto a target).
- I / O zoom the outside views. Esc skips movies, goes back in menus, and opens or closes
  the in-flight menu.
- An Xbox-style controller works too; its buttons are shown and changed under
  Setup -> JOYSTICK in the game's main menu.

Settings: tgvm.ini in the install folder (edit with the game closed)
- display  = windowed, borderless or fullscreen
- width, height = window size or fullscreen resolution (0 = automatic)
- scaling  = sharp, smooth or pixel
- vsync    = on or off;  fps_cap = 0 (match display) or a number
- volume   = extra volume on top of the game's own (0.0 to 2.0)
- stick_rate = keyboard stick response
- audio_filter = softening of the 8-bit sound in Hz (0 = off)
- movie_scanlines = on for the original black lines in movies, off to fill them in
- superhi  = on (default) for the game's sharper SUPERHI terrain, off for the normal terrain
- widescreen = on (default) for 16:9 around the centred cockpit and menus, off for 4:3
- terrain  = 3d (default) for terrain, sea and clouds drawn in 3D by the graphics card at the
             window's resolution, original for the game's own terrain (Scroll Lock switches)
- terrain_fix = on (default) draws banked terrain at its true width, off as the original
- fog = ahead or distance; terrain_distance = original, far (default) or farthest
- clouds   = smooth (default) or original
- movie_filter = smooth (default) or original for the videos
- pad, pad_* = controller on/off, buttons, dead zone and response

If something goes wrong: tgsetup.log (setup and the translation) and tgrc.log (the game) in the
install folder record what happened.

The compilers are free software. gcc (the gcc folder) is MinGW-w64 GCC from WinLibs
(https://winlibs.com), GPL 3 with the GCC Runtime Library Exception; licences in gcc\licenses.
TinyCC (the tcc folder) is under the GNU Lesser General Public License 2.1; licence in
tcc\COPYING, source at https://github.com/TinyCC/tinycc (mirror of repo.or.cz/tinycc.git).
