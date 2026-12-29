/*
 * Widescreen (tgvm.ini widescreen=on; off = the original 640x480).
 *
 * The game takes its screen size from the VESA mode, so mode 0x101 is reported 854x480 (16:9)
 * with video lines of 1024 bytes (video.c). With that:
 *  - the menus use their own drawing code for 1024-byte lines unchanged; they stay 640 wide
 *    (wide_ui_width) and move to the middle of the screen (wide_window shifts the video window);
 *  - the 3D views span the whole width around its centre, a wider field of view (wide_view);
 *  - the cockpit picture, run-length coded over 640-wide rows, is placed row by row in the middle
 *    (wide_cockpit), and everything drawn after the 3D view (HUD, clock, instruments) lands on it
 *    because the screen buffer pointer moves to the centred area until the frame is presented
 *    (wide_view_done / wide_present);
 *  - the hand-written blitters address the next screen row as +640: the recompiler turns those
 *    into rt_pitch (fixes.txt "pitch");
 *  - screen buffers the game reserves at start for 640x480 are made big enough (wide_alloc_*).
 * Every hook does nothing at 640x480. Addresses are v1.0, mapped with A().
 */
#include "rtint.h"
#include "wide.h"
#include "game.h"
#include "video.h"
#include "terrain.h"

static int wide_xoff, wide_shifted;                /* centring offset in flight; the buffer pointer is moved */
int wide_on(void) { return vmode == 0x101 && vw > 640; }

/* menus keep a 640-pixel width (v1.0 0x7f03e, the end of the menu screen setup) */
void wide_ui_width(void) {
    if (!wide_on()) return;
    G16(A(0x17d587)) = 640; G16(A(0x17d58d)) = 639;
}

/* the screen buffers reserved at start (v1.0 0xb138b: 640x490 bytes, 0xb13e6: 640x480x4 or 640x480) */
void wide_alloc_screen(void) {
    if (!wide_mode_w) return;
    uint32_t n = (R.r[EAX] + 639) / 640 * (uint32_t)wide_mode_w;
    if (n < (uint32_t)wide_mode_w * 480 + 6400) n = (uint32_t)wide_mode_w * 480 + 6400;
    R.r[EAX] = n;
}
void wide_alloc_big(void) {
    /* 640x480x4 in v1.0, 640x510x4 in v1.1, 640x480 with the game's low-memory setting: rows of 640 */
    if (wide_mode_w && R.r[EAX] % 640 == 0) R.r[EAX] = R.r[EAX] / 640 * (uint32_t)wide_mode_w;
}
/* the square buffer the 3D scene is drawn into before it is turned for the roll (v1.0 0xb1446): its
 * side is the screen diagonal x 1.25 (the game sizes it for 640x480 at start) */
void wide_alloc_turn(void) {
    if (!wide_mode_w) return;
    uint32_t side = ((uint32_t)(sqrt((double)wide_mode_w * wide_mode_w + 480.0 * 480.0) * 1.25) + 15) & ~15u;
    if (side * side > R.r[EAX]) R.r[EAX] = side * side;
}

/* The HUD routine (v1.0 0x69f04) and the HUD view's box clear work out screen rows as y*5 << 7, i.e.
 * y*640: just after that shift the register is turned into y rows of the real length (fixes.txt) */
static void wide_rows(int r) { if (rt_pitch != 640) R.r[r] = (uint32_t)((int32_t)R.r[r] / 640 * (int32_t)rt_pitch); }
void wide_rows_eax(void) { wide_rows(EAX); }
void wide_rows_edx(void) { wide_rows(EDX); }

static int wide_y1_orig[16];                       /* each view's own bottom row, before it was taken down to 479 */
static int wide_cur_view;
/* the views whose 2D parts are drawn in 640 coordinates on the centred buffer: the cockpit (0),
 * looking left and right (1, 2), HUD only (5), looking down (6); the others place them around the
 * view's centre */
static int wide_shift_view(int v) { return v == 0 || v == 1 || v == 2 || v == 5 || v == 6; }
/* The screen buffer pointer (v1.0 0x13abc0) moved to the centred area, or back. The picture-in-
 * picture views (10-12: the lock camera and the like) are drawn with the 2D parts and find their
 * place by an offset from that pointer (their record's +16), set up for the uncentred buffer: while
 * it is centred the offset is taken back by the same amount (the picture sat 107 pixels right of
 * its frame). */
int wide_buffer_offset(void) { return wide_shifted ? wide_xoff : 0; }   /* (how far the buffer pointer is moved now: terrain.c) */
static void wide_buffer_shift(int on) {
    int d = on ? wide_xoff : -wide_xoff;
    /* the HUD's drawing area (v1.0 0x17d250, set from the buffer pointer by the HUD 0x6a828) follows
     * it: else the next frame's 3D phase (the target labels, 0x570b4, drawn with the text routine
     * 0x83a38 on that area) still drew on the centred one, 107 pixels right of the aircraft */
    if (G32(A(0x17d250)) == G32(A(0x13abc0))) G32(A(0x17d250)) += d;
    G32(A(0x13abc0)) += d; wide_shifted = on;
}
/* The picture-in-picture views are set up once with the centring offset, but their frame is drawn
 * with the 2D parts in 640 coordinates: on the centred buffer (cockpit views) or the plain one
 * (the 3D cockpit, F8). Either way, while the frame's 2D parts are drawn, the offset is taken back. */
static int wide_pip_back;
static void wide_pip_shift(int on) {
    if (on == wide_pip_back || !wide_xoff) return;
    int d = on ? wide_xoff : -wide_xoff; wide_pip_back = on;
    for (int v = 10; v <= 12; v++) {
        G32(A(0x16d2c0) + v * 0x218 + 16) -= d;                   /* where its picture starts in the buffer */
        uint32_t t = A(0x16edfe) + v * 14;                         /* x0, x1, y0, y1, centre x, centre y: objects in it */
        G16(t) = (uint16_t)(G16(t) - d); G16(t + 2) = (uint16_t)(G16(t + 2) - d); G16(t + 8) = (uint16_t)(G16(t + 8) - d);
    }
}
/* The field of view (v1.0 0xc0e0c, the projection setup; EAX = the view's angle). Every full-screen
 * view has the angle 0xc58 (the views' last value at 0x51cdc), in units of 1/16384 turn: 69.4 degrees
 * across. The setup makes the focal length half the view's width over tan(angle / 2), the same for x
 * and y (the pixel aspect is 1), so a wider view with the same angle draws everything larger: at 854
 * (the view is 848 wide: widths are rounded down to 16 pixels) the focal length was 612 pixels against
 * the 4:3 game's 462, the 4:3 picture zoomed 1.33x. A wide view gets the angle that keeps the 4:3 focal
 * length instead: the middle of the picture is the 4:3 one, the sides show more (85 degrees across).
 * (The angle is changed here, not in the view list, so it also holds after a quick load; 0xc0cb5 calls
 * this again with the angle it was given, which is then no longer 0xc58.) */
void wide_fov_angle(void) {
    if ((R.r[EAX] & 0xFFFF) != 0xc58) return;
    int w = (int)G32(A(0x236624)) - (int)G32(A(0x236628)) + 1;               /* the view's width, as 0xc0af0 left it */
    if (w <= 640) return;
    double t = tan(0xc58 * M_PI / 16384.0) * w / 640.0;                      /* tan of half the angle, for the same focal length */
    R.r[EAX] = (uint32_t)(int)(atan(t) * 16384.0 / M_PI + 0.5);
}
/* views (v1.0 0x51cdc: view, x0, x1, y0, y1, centre x, centre y, scale) */
void wide_view(void) {
    uint32_t W = G32(A(0x219b24));
    if (W <= 640 || G8(A(0x1812db)) != 1) { wide_xoff = 0; return; }
    wide_xoff = (int)(W - 640) / 2;
    uint32_t cx = R.r[ESP] + 8;
    if ((R.r[EDX] & 0xFFFF) == 0 && (R.r[EBX] & 0xFFFF) == 0x27f) {          /* full-screen 3D views: the whole width, and down */
        R.r[EBX] = W - 1;                                                        /* to the bottom, so the world shows beside the cockpit */
        if ((R.r[EAX] & 0xFFFF) < 16) wide_y1_orig[R.r[EAX] & 0xFFFF] = (int)(RD32(R.r[ESP] + 4) & 0xFFFF);
        WR32(R.r[ESP] + 4, 479);                                                 /* (looking down: see wide_cockpit_runs) */
    }
    else { R.r[EDX] += wide_xoff; R.r[EBX] += wide_xoff; }                            /* picture-in-picture views (see wide_pip_shift) */
    WR32(cx, RD32(cx) + wide_xoff);
}
/* the 3D scene is drawn (fixes.txt: before v1.0 0x235ce, the 2D phase): the 2D parts drawn from here on
 * land on the centred cockpit */
static int wide_cur_view = -1, wide_view_seen;     /* the frame's main view: the first set up after a frame is presented */
static int wide_setup_view = -1;                   /* the view being set up now (0xb24cc), the PIP views too */
void wide_view_start(void) {                       /* v1.0 0xb24cc entry: EAX = the view's record */
    /* (the picture-in-picture views 10-12 are never the frame's main view: at game speed x3 they are
     * drawn on steps that draw no main view) */
    int v = (int)((R.r[EAX] - A(0x16d2c0)) / 0x218);
    if (!wide_view_seen && v < 10) { wide_cur_view = v; wide_view_seen = 1; }
    wide_setup_view = v;
    /* the pixel aspect the game works out from the mode (width*3 / height*4) stays 1: the pixels are
     * square, the screen is only wider (else the sky's texture is scaled and shows space) */
    if (G32(A(0x219b24)) > 640) { double one = 1.0; memcpy(M + A(0x219ab0), &one, 8); }
}
/* The cockpit's 2D parts and the picture-in-picture view (v1.0 0x557bc at 0x23722 or 0x4c364 at 0x23729; hooked before both, 0x23712) are drawn
 * on every simulation step, also on the steps where game speed x3 draws no 3D scene (0x2366d skips
 * 0x23688-0x23692 every other step): there the buffer was not centred and they landed 107 pixels to
 * the left. They get the same centring as after the 3D scene. */
/* The HUD's target markers (v1.0 0x6be00: a world point through the camera, then the engine's
 * projection 0xd0320) get their screen x in the 3D view's coordinates, whose centre is moved by the
 * centring offset; the HUD then draws them on the centred buffer, which adds it again (the target
 * box and label sat 107 pixels right of the aircraft). The x is taken back while the buffer is
 * centred. Output: x at +0 (int, -1 = not on screen), y at +4. */
static uint32_t hud_proj_out;
void wide_hud_proj_begin(void) { hud_proj_out = R.r[ECX]; }
void wide_hud_proj_end(void) {
    /* (not for a picture-in-picture view: its centre is already taken back, wide_pip_shift; the lock
     * window's label sat 107 pixels left of the aircraft) */
    if (!wide_shifted || !wide_xoff || !hud_proj_out || wide_setup_view >= 10) return;
    int32_t x = (int32_t)RD32(hud_proj_out);
    if (x != -1) WR32(hud_proj_out, (uint32_t)(x - wide_xoff));
}
void wide_2d_begin(void) {
    uint32_t W = G32(A(0x219b24));
    if (W > 640 && wide_xoff && !wide_shifted && wide_cur_view >= 0 && wide_shift_view(wide_cur_view)) wide_buffer_shift(1);
    if (W > 640 && wide_cur_view >= 0 && wide_cur_view < 10) wide_pip_shift(1);
}
void wide_view_done(void) {
    /* the 3D drawing stops at a multiple of 16 pixels: the last few columns of a full-width view
     * repeat the one before them */
    uint32_t W = G32(A(0x219b24));
    if (W > 640 && wide_cur_view >= 0 && wide_cur_view < 10) wide_pip_shift(1);   /* (the 2D phase draws the PIP) */
    if (W > 640 && (W & 15) && wide_cur_view >= 0 && wide_cur_view < 16 && !wide_shifted) {
        uint32_t v = A(0x16edfe) + wide_cur_view * 14, x1 = G16(v + 2), y0 = G16(v + 4), y1 = G16(v + 6), last = (W & ~15u) - 1;
        if (x1 == W - 1 && y1 < 480)
            for (uint32_t y = y0; y <= y1; y++) {
                uint8_t *row = M + G32(A(0x13abc0)) + y * W;
                memset(row + last + 1, row[last], W - 1 - last);
            }
    }
    /* below a full-width view that stops short of the bottom (looking down), beside the cockpit:
     * its last row repeated, the ground close under the aircraft */
    if (W > 640 && wide_cur_view >= 0 && wide_cur_view < 16 && !wide_shifted) {
        uint32_t v = A(0x16edfe) + wide_cur_view * 14, x1 = G16(v + 2), y1 = G16(v + 6), xo = (W - 640) / 2;
        uint8_t *base = M + G32(A(0x13abc0));
        if (x1 == W - 1 && y1 < 479)
            for (uint32_t y = y1 + 1; y < 480; y++) {
                memcpy(base + y * W, base + y1 * W, xo);
                memcpy(base + y * W + xo + 640, base + y1 * W + xo + 640, W - 640 - xo);
            }
    }
    /* only the cockpit (view 0), looking left and right (1, 2), HUD-only (5) and looking down (6) views draw their 2D parts in 640 coordinates; the
     * others place them around the view's centre */
    if (wide_cur_view >= 0 && wide_shift_view(wide_cur_view) && wide_xoff && !wide_shifted && G32(A(0x219b24)) > 640) {
        wide_buffer_shift(1); }
}
/* Menus write straight into the video window (v1.0 0x139e78) as 640-wide rows: while they are up
 * the window pointer moves right by the centring offset. Menus are up from the first menu action
 * (ui_action, overlay.c) until the game presents a flight frame again. */
int wide_ui;
void wide_window(void) {
    static uint32_t base; static int shifted;
    if (!game_build) return;
    uint32_t p = A(0x139e78);
    int want = wide_on() && wide_ui ? (vw - 640) / 2 : 0;
    if (!base) base = G32(p);
    if (G32(p) != base + shifted) { base = G32(p); shifted = 0; }   /* the game set it afresh */
    if (want != shifted) { G32(p) = base + want; shifted = want; }
}
void wide_ui_active(void) { wide_ui = 1; wide_window(); }
/* A menu run from the game (v1.0 0x855e4: the in-flight menu, the mission's start menu) can show the
 * pointer before its first menu action: the window must be centred from its start, else that first
 * pointer was drawn 107 pixels to the left, never erased, and every erase after it pasted back the
 * picture from there (a box of the wrong picture around the pointer). */
void wide_menu_begin(void) { wide_ui_active(); }
/* the frame is presented (v1.0 0xb4ea8): flight, not menus; the buffer pointer goes back */
/* The 3D view's size for this frame (v1.0 0xb2720, after the view setup picked it): never more than
 * the buffer it is drawn into (the turned square, or the screen): a size out of range is logged and
 * held to the buffer. (The crashes this was added for came from the terrain's column tables being
 * too small for the turned square: fixes.txt "remap".) */
void wide_view_sizes(void) {
    uint32_t W = G32(A(0x219b24));
    if (W <= 640) return;
    int turned = !G32(A(0x23ca5c)), side = (int)G32(A(0x23ca38));
    int maxr = turned ? side : 480, maxc = turned ? side : (int)W;
    int rows = (int)G32(A(0x23c9c4)), cols = (int)G32(A(0x23ca20));
    /* (the terrain's column tables, moved by fixes.txt "remap" to hold 4096 columns: see there) */
    if (cols > 4096) { cols = 4096; G32(A(0x23ca20)) = cols; G32(A(0x23c9cc)) = cols >> 1; }
    if (rows >= 1 && rows <= maxr && cols >= 1 && cols <= maxc) return;
    static int n;
    if (n++ < 20) lg("  3D view %d: size %d x %d out of range (%s %d); held to the buffer\n", wide_cur_view, cols, rows, turned ? "turned, side" : "screen", side);
    if (rows < 1) rows = 1;
    if (rows > maxr) rows = maxr;
    if (cols < 1) cols = 1;
    if (cols > maxc) cols = maxc;
    G32(A(0x23c9c4)) = rows; G32(A(0x23ca20)) = cols; G32(A(0x23c9d0)) = rows >> 1; G32(A(0x23c9cc)) = cols >> 1;
}
#ifdef _WIN32                                      /* (the crash handler on Windows, rt.c) */
/* for crash reports: the 3D view being drawn and its sizes (v1.0 0x23c9c4 rows, 0x23ca20 columns,
 * 0x23ca10 columns drawn, 0x236604 roll, 0x219a7c/80 horizon) */
void wide_crash_info(void) {
    if (!game_build) return;
    lg("3D: view %d rows %d cols %d drawn %d roll %#x horizon %d %d turned %d\n", wide_cur_view, (int)G32(A(0x23c9c4)),
       (int)G32(A(0x23ca20)),
       (int)G32(A(0x23ca10)), G32(A(0x236604)), (int)G32(A(0x219a7c)), (int)G32(A(0x219a80)), !G32(A(0x23ca5c)));
}
#endif
void wide_present(void) {
    terrain_present();
    wide_view_seen = 0;
    wide_pic_restore();
    if (wide_ui) { wide_ui = 0; wide_window(); }
    if (wide_shifted) wide_buffer_shift(0);
    wide_pip_shift(0);
}

/* The cockpit picture (v1.0 0x17d260) is 640 pixels a row, but the instruments drawn over it
 * (0x67f20 and its neighbours) read it at the screen's row length. After the cockpit is placed,
 * the pointer moves to a copy laid out at the screen's row length (in the top megabyte of guest
 * memory, which the DPMI heap leaves free) until the frame is presented. */
#define WIDE_PIC (GUEST_MEM - 0x100000u)
static uint32_t wide_pic_real;                     /* the game's own pointer while it is moved */
static uint32_t wide_pic(void) { uint32_t p = G32(A(0x17d260)); return p == WIDE_PIC && wide_pic_real ? wide_pic_real : p; }
void wide_pic_restore(void) { if (G32(A(0x17d260)) == WIDE_PIC && wide_pic_real) G32(A(0x17d260)) = wide_pic_real; }
static void wide_pic_move(uint32_t pitch) {
    uint32_t src = wide_pic();
    if (!src || pitch > 1024) return;
    for (uint32_t y = 0; y < 480; y++) memcpy(M + WIDE_PIC + y * pitch, M + src + y * 640, 640);
    wide_pic_real = src; G32(A(0x17d260)) = WIDE_PIC;
}

/* Cockpit picture (guard at v1.0 0x66920): runs of a 640-wide (320 at low res) image, the same
 * runs placed row by row. Returns 0 at 640x480, where the game's own code runs. */
static void wide_put(uint32_t buf, uint32_t pitch, int W, uint32_t row0, uint32_t src, uint32_t lin, uint32_t n, int up) {
    while (n) {
        uint32_t r = lin / W, c = lin % W, k = (uint32_t)W - c; if (k > n) k = n;
        int y = (int)(row0 + r) - up;
        if (y >= 0) memcpy(M + buf + y * pitch + c + wide_xoff, M + src + lin, k);
        lin += k; n -= k;
    }
}
/* The cockpit picture's run table (v1.0 0x63aa0, read by 0x66920 = wide_cockpit): the game codes the
 * picture's rows above the 3D view's bottom as runs (of the picture's first colour, see-through, or
 * not) into a table of 0xfd8 bytes at 0x17c270. It took the row length from the screen width and the
 * rows from the view, so with the wider screen and the 3D view taken further down (looking down)
 * the table ran over the HUD routine's pointer behind it (0x17d248) and the game crashed. Here the
 * same coding, over rows of 640, into a table of its own. */
static uint8_t wide_runs[1 << 16]; static int wide_runs_ok;
int wide_cockpit_runs(void) {
    if (G32(A(0x219b24)) <= 640) { wide_runs_ok = 0; return 0; }
    uint32_t p = wide_pic(), n = 640 * (G32(A(0x236608)) + 1), end = p + n, cnt = 0;
    uint8_t first = G8(p);
    while (p < end && cnt < sizeof wide_runs) {
        uint32_t k = 0;
        if (G8(p) == first) { while (G8(p) == first && k < 0x7f) { p++; k++; } wide_runs[cnt++] = (uint8_t)k; }
        else { while (G8(p) != first && k < 0x7f) { p++; k++; } wide_runs[cnt++] = (uint8_t)(k + 0x80); }
    }
    if (!cnt) wide_runs[cnt++] = 0;
    if (p > end) wide_runs[cnt - 1] = (uint8_t)(wide_runs[cnt - 1] - (p - end));   /* the last run stops at the end */
    G16(A(0x139c9c)) = (uint16_t)(cnt - 1);
    wide_runs_ok = 1;
    return 1;
}
int wide_cockpit(void) {
    uint32_t pitch = G32(A(0x219b24));
    if (pitch <= 640) return 0;
    if (!wide_runs_ok) wide_cockpit_runs();          /* (after a quick load: the table is the program's own) */
    uint32_t buf = G32(A(0x13abc0)) - (wide_shifted ? wide_xoff : 0), row0 = G8(A(0x139ca0)), src = wide_pic();
    int hires = G8(A(0x1812db)) == 1, W = hires ? 640 : 320; uint32_t total = hires ? 0x4b000 : 64000;
    uint32_t nctl = G32(A(0x139c9c)), ctl = A(0x17c270), lin = 0;
    if (wide_runs_ok) nctl &= 0xFFFF;
    int plain = G8(A(0x16c536)), dbl = G8(A(0x139d6d));
    /* below the view's own bottom row the original drew no 3D, so the picture was solid there (the
     * see-through colour inside instruments, the attitude ball's face, showed the panel's own paint):
     * from that row on, see-through runs are drawn too; the world only shows beside the picture */
    uint32_t solid = total;
    if (hires && wide_cur_view >= 0 && wide_cur_view < 16 && wide_y1_orig[wide_cur_view] > 0 && wide_y1_orig[wide_cur_view] < 479) {
        int r = wide_y1_orig[wide_cur_view] + 1 - (int)row0;
        solid = r <= 0 ? 0 : (uint32_t)r * (uint32_t)W;
    }
    for (uint32_t i = 0; i <= nctl; i++) {
        uint32_t b = wide_runs_ok ? wide_runs[i] : G8(ctl + i), n;
        if (b < 0x80) {                              /* transparent run */
            n = b;
            uint32_t s = lin > solid ? lin : solid, e = lin + n > total ? total : lin + n;
            if (s < e) wide_put(buf, pitch, W, row0, src, s, e - s, 0);
        }
        else {
            n = (b + 0x80) & 0xFF;
            if (lin + n > total) n = total - lin;
            wide_put(buf, pitch, W, row0, src, lin, n, 0);
            if (!plain) {                             /* the first rows are also copied above the start row */
                int up = (dbl >= 2 && lin < 2u * W) ? 2 : (dbl == 1 && lin < (uint32_t)W) ? 1 : 0;
                if (up) wide_put(buf, pitch, W, row0, src, lin, n, up);
            }
        }
        lin += n;
        if (lin >= total) break;
    }
    G8(buf) = G8(buf + 1);
    if (!plain && dbl) G8(buf + row0 * pitch) = G8(buf + row0 * pitch + 1);
    G8(A(0x139d6c)) = 0;
    if (hires) wide_pic_move(pitch);
    return 1;
}

/* The cockpit's lower part, a plain picture below the 3D view when looking down (guard at v1.0
 * 0x668b0): the game copies it as one block of rows of the screen width; here each 640-wide row
 * into the centred area, black beside it. Returns 0 at 640x480. */
int wide_panel(void) {
    uint32_t pitch = G32(A(0x219b24));
    if (pitch <= 640 || G8(A(0x1812db)) != 1) return 0;
    uint8_t mode = G8(A(0x15b700));
    if (mode != 1 && mode != 3) {
        uint32_t xoff = (pitch - 640) / 2, buf = G32(A(0x13abc0)) - (wide_shifted ? wide_xoff : 0);
        uint32_t s = G32(A(0x236608)), row0 = G8(A(0x139ca0)), h = G32(A(0x219b18)), src = wide_pic();
        for (uint32_t r = s; r + row0 < h && r + row0 < 480; r++) {
            uint32_t d = buf + (r + row0) * pitch;
            memcpy(M + d + xoff, M + src + r * 640, 640);
        }
    }
    G8(A(0x139d6c)) = 1;
    return 1;
}

/* The in-flight map (guard at v1.0 0x4a314): a 640x480 picture, or a zoomed part of it beside its
 * 160-pixel side panel, copied as 640-wide rows. Here into the centred area, with the buffer
 * pointer moved there for the markers drawn after it (their rows follow rt_pitch, "pitchimm"). */
int wide_map(void) {
    uint32_t pitch = G32(A(0x219b24));
    if (pitch <= 640) return 0;
    if (!wide_shifted) { wide_xoff = (int)(pitch - 640) / 2; wide_buffer_shift(1); }
    uint32_t dst = G32(A(0x13abc0)), src = wide_pic(), real = dst - wide_xoff;
    for (uint32_t y = 0; y < 480; y++) {             /* the sides: black */
        memset(M + real + y * pitch, 0, wide_xoff);
        memset(M + real + y * pitch + wide_xoff + 640, 0, pitch - 640 - wide_xoff);
    }
    int zoom = (int8_t)G8(A(0x139738));
    if (zoom == 1) { for (uint32_t y = 0; y < 480; y++) memcpy(M + dst + y * pitch, M + src + y * 640, 640); return 1; }
    if (zoom < 1) return 1;
    for (uint32_t y = 0; y < 480; y++) memcpy(M + dst + y * pitch + 480, M + src + y * 640 + 480, 160);   /* side panel */
    int n = 480 / zoom;
    uint32_t s = src + 640 * G8(A(0x139736)) + G16(A(0x139734)), row = dst;
    for (int r = 0; r < n; r++) {
        uint32_t d = row;
        for (int c = 0; c < n; c++, d += zoom) memset(M + d, G8(s++), zoom);
        for (int k = 1; k < zoom; k++) memcpy(M + row + k * pitch, M + row, 480);
        row += zoom * pitch; s += 640 - n;
    }
    return 1;
}

/* The outside views' information bar (v1.0 0x53c90 .. its return at 0x54378): its picture was
 * copied as one block of width x height bytes, and its texts are placed in 640 coordinates. In a
 * wide screen the buffer pointer moves to the centred area for the whole function and the picture
 * is copied row by row (before 0x53d38, where the block copy then copies nothing). */
static int wide_bar_shift;
void wide_bar_begin(void) {
    uint32_t pitch = G32(A(0x219b24));
    if (pitch <= 640 || wide_shifted || G8(A(0x1812db)) != 1) return;
    wide_xoff = (int)(pitch - 640) / 2; wide_buffer_shift(1); wide_bar_shift = 1;
}
void wide_bar_end(void) {
    if (wide_bar_shift) { wide_buffer_shift(0); wide_bar_shift = 0; }
}
void wide_bar_copy(void) {
    uint32_t pitch = G32(A(0x219b24));
    if (pitch <= 640) return;
    uint32_t i = (R.r[EDX] >> 8) & 0xFF, x = G16(A(0x1397f4) + i * 2), y = G16(A(0x1397f8) + i * 2);
    uint32_t w = G16(A(0x1397fc) + i * 2), h = G16(A(0x139800) + i * 2), buf = G32(A(0x13abc0)), src = wide_pic();
    for (uint32_t r = 0; r < h && y + r < 480; r++) {
        memcpy(M + buf + (y + r) * pitch + x, M + src + r * w, w);
        if (w >= 640 && wide_shifted) {               /* a full-width bar: black beside it */
            memset(M + buf - wide_xoff + (y + r) * pitch, 0, wide_xoff);
            memset(M + buf + (y + r) * pitch + 640, 0, pitch - 640 - wide_xoff);
        }
    }
    R.r[ECX] = 0;                                    /* the game's block copy: nothing left to do */
}
void wide_runs_reset(void) { wide_runs_ok = 0; }
