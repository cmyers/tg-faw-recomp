/* video.h: VGA/VESA, frame pacing, the finished pictures and screenshots (video.c) */
#ifndef TG_VIDEO_H
#define TG_VIDEO_H
#include "rtint.h"

/* the video mode (written under vlock) */
extern volatile int vmode, vw, vh;
extern int wide_mode_w;               /* widescreen: mode 0x101 is this wide (854), 0 = 640 (settings.c, TG_WIDE) */
extern uint8_t *vram;                 /* 4 MB of video memory behind the 64 KB window at 0xA0000 (main.c allocates it) */

/* frame pacing */
extern long frames, bank_switches, movie_frames;   /* (the log's perf line) */
extern double target_fps;             /* pacing without a display to follow (TG_FPS) */
extern int fps_cap;                   /* settings: 0 = match the display */
extern double last_movie_frame;       /* movies present from the decode hook (fixes.c), not from bank wraps */
extern volatile long vblanks;         /* display refreshes, counted by the window thread */
extern volatile double refresh_hz;    /* their measured rate; 0 = none (pace by the clock) */
#ifdef _WIN32
extern HANDLE vblank_event, frame_event, wtimer;
#endif
void sleep_until(double t);           /* waits in slices, delivering interrupts in between */
void wait_refreshes(long *target, int n);
void snapshot(void);                  /* a finished frame: the window shows exactly these */

/* BIOS and VESA (INT 10h, also through DPMI real-mode calls: dos.c) */
struct vregs { uint32_t eax, ebx, ecx, edx, esi, edi; uint32_t es_lin; };
void video_core(struct vregs *v);
void int10(void);
uint32_t vga_dac_read(void);          /* port 0x3C9 */
void vga_dac_write(uint32_t port, uint32_t v);   /* ports 0x3C7, 0x3C8, 0x3C9 */
const uint8_t *video_palette(void);  /* the 256 colours, 6-bit r, g, b */

/* movies (MOVIE=HI16, DPIX=ON): the decoded frame, kept so the window can scale it itself
 * (tgvm.ini movie_filter=smooth, display_win.c + movie_gpu_win.c); original = the game's doubled picture */
enum { MOVIE_ORIGINAL, MOVIE_SMOOTH };
extern int movie_filter;              /* settings.c, TG_MOVIE_FILTER */
#define MOVIE_W 320
#define MOVIE_H 200
typedef struct {
    int ok;                           /* the frame shown is this movie frame, drawn doubled at x, y */
    int x, y;                         /* top left of the doubled picture, in the 640x480 frame */
    long seq;                         /* changes with each new movie frame */
    uint16_t px[MOVIE_W * MOVIE_H];   /* 5-6-5 pixels */
} movie_pic;
#ifdef _WIN32
extern movie_pic shown_movie;         /* the movie frame of the last compose_snap (window thread only) */
#endif

/* pictures as 32-bit pixels (the window: display_win.c) */
extern volatile double snap_time;     /* when the last frame was finished */
extern volatile long snap_seq;        /* finished frames so far */
int compose(uint32_t *out, int *w, int *h);        /* the live picture */
#ifdef _WIN32
int compose_snap(uint32_t *out, int *w, int *h);   /* the last finished frame */
#endif

/* screenshots (TG_SHOTS) */
extern int shots_on;
void shot(const char *why);
void shot_tick(double t);             /* every TG_SHOT_EVERY seconds */

/* save states */
void video_save(FILE *f, int *ok);
void video_load(FILE *f, int *ok);

#endif
