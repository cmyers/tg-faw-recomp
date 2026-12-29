/* wide.h: widescreen (wide.c; the hooks the recompiled code calls are in the generated funcs.h) */
#ifndef TG_WIDE_H
#define TG_WIDE_H
#include "rtint.h"

extern int wide_ui;                 /* the menus are up: the video window is centred */
int wide_on(void);                    /* a widescreen mode is set */
int wide_buffer_offset(void);        /* how far the screen buffer pointer is moved now (centred 2D parts) */
void wide_window(void);               /* the video window pointer follows wide_ui (video.c, at mode sets) */
void wide_ui_active(void);            /* a menu action ran (overlay.c) */
void wide_pic_restore(void);          /* the cockpit picture pointer back to the game's own (save states) */
void wide_runs_reset(void);           /* after a load: the cockpit's run table is coded again */
#ifdef _WIN32
void wide_crash_info(void);           /* the 3D view being drawn, for a crash report */
#endif

#endif
