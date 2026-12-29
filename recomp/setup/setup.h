/* setup.h: copying the game from the player's CDs, the 1.1 update, small Windows helpers (setup.c).
 * Built into tgsetup.exe. */
#ifndef TG_SETUP_H
#define TG_SETUP_H
#include <windows.h>
extern const char *setup_title;              /* the title of setup's message boxes */
void wait_show(const char *text);            /* a small "please wait" window */
void wait_hide(void);
DWORD run_hidden(const char *cmdline);       /* a program without a console window; its exit code */
int file_exists(const char *p);
int ends_with(const char *s, const char *suf);   /* (no case) */
/* the game folder: copied from the player's CDs on the first run, CD 2 added when asked, the 1.1
 * update applied when given */
void setup_game_folder(const char *dir, int ask_cd2);
/* the zip version: the player copied the discs' files into dir and dir\CD2 by hand; do the rest of
 * what setup_game_folder does (unpack INSTALL.RES, TOPGUN.INI, the 1.1 update if TGV11.EXE is in
 * app_dir or dir). Returns 1 when the game can be compiled, 0 after telling the player what is missing. */
int setup_copied_discs(const char *dir, const char *app_dir);
#endif
