/* overlay.h: the controller setup screen and short messages drawn over the game (overlay.c) */
#ifndef TG_OVERLAY_H
#define TG_OVERLAY_H
#include "rtint.h"

extern volatile int ov_open;          /* the panel is showing: pad.c and display_win.c route input here */
/* input while the panel is open (callers hold ilock) */
void overlay_key_locked(int sc);
void overlay_pad_locked(int b);
#ifdef _WIN32
void overlay_mouse_locked(int x, int y, int btn_set);
#endif
void overlay_draw(uint32_t *out, int w, int h);   /* over a finished picture (video.c) */

#endif
