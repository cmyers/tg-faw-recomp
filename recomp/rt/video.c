/*
 * VGA/VESA for the runtime: banked 64 KB window at 0xA0000 over 4 MB of video memory, the DAC,
 * frame detection and pacing, the picture handed to the window, and screenshots.
 */
#include "rtint.h"
#include "video.h"
#include "machine.h"
#include "overlay.h"
#include "wide.h"
#include "terrain.h"
#include "savestate.h"
#include "game.h"
#ifdef _WIN32
#include "terrain_gpu_win.h"
#include "movie_gpu_win.h"
#endif

static uint8_t vga_dac[768]; static int dac_w, dac_r;
uint8_t *vram;
static volatile int cur_bank, vbpp = 8;
volatile int vmode = 3, vw = 80, vh = 25;
static volatile int vpitch;          /* pixels per video line when it differs from the width (widescreen), else 0 */
#define VPITCH (vpitch ? vpitch : vw)
int wide_mode_w;
long frames, bank_switches, movie_frames;
double target_fps = 60;
int fps_cap;
double last_movie_frame;
/* display refresh, counted by the window thread; pacing to it gives real v-sync */
volatile long vblanks; volatile double refresh_hz;
#ifdef _WIN32
HANDLE vblank_event, frame_event, wtimer;
#endif
/* Waiting for the next frame must not hold up the game's interrupts: the sound driver refills the
 * card's buffer from the timer and card interrupts, and a 16 ms wait without them is heard as a
 * crackle. So waits run in slices of at most 1 ms with interrupts delivered in between. */
static void sleep_slice(double d) {
#ifdef _WIN32
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)(d * 1e7);
    SetWaitableTimer(wtimer, &due, 0, NULL, NULL, FALSE);
    WaitForSingleObject(wtimer, INFINITE);
#else
    struct timespec ts = { 0, (long)(d * 1e9) }; nanosleep(&ts, NULL);
#endif
}
void sleep_until(double t) {
    for (;;) {
        double d = t - now_s();
        if (d <= 0) return;
        if (d > 0.0015) sleep_slice(d - 0.0005 > 0.001 ? 0.001 : d - 0.0005);
        in_service_wait++; rt_irq(); in_service_wait--;
        if (t - now_s() <= 0.0015) { while (now_s() < t) ; return; }
    }
}
void wait_refreshes(long *target, int n) {
    if (*target == 0 || vblanks > *target + 2 * n || vblanks < *target - 4 * n) *target = vblanks;
    *target += n;
#ifdef _WIN32
    while (vblanks < *target) { WaitForSingleObject(vblank_event, 1); in_service_wait++; rt_irq(); in_service_wait--; }
#endif
}

/* completed frames: copied when a whole-screen blit finishes (or a movie frame is decoded); the
 * window thread shows exactly these */
static void dump_snap(void);
static uint8_t snap_raw[1024 * 768 * 2], snap_pal[768];
static int snap_w, snap_h, snap_bpp, snap_pitch; volatile double snap_time; volatile long snap_seq;
/* ---------- movies: the decoded frame itself (tgvm.ini movie_filter) ----------
 * With MOVIE=HI16 and DPIX=ON the movie player decodes each frame into a 320x200 buffer of 16-bit
 * (5-6-5) pixels, and a routine (v1.0 0x8b0d1, v1.1 0x8b4b1; set up by 0x8b21d for the players at
 * 0x60590 / 0x609b0 when 0x1812cc == 4) copies it to the screen: every pixel twice across, every
 * other line, in 64 KB banks. Its inputs: the buffer (0x139e4c), the first bank (0x139e80) and the
 * address in the bank window where it starts (0x139e74) (v1.0 addresses, A()). The hook keeps a
 * copy of the buffer and where it went, so the window can scale the frame itself (display_win.c)
 * instead of the doubled picture. */
int movie_filter = MOVIE_SMOOTH;
static uint16_t mv_src[MOVIE_W * MOVIE_H];
static int mv_x, mv_y; static double mv_time;
void movie_blit(void) {
    if (!movie_filter) return;
    uint32_t src = G32(A(0x139e4c)), win = G32(A(0x139e74)), bank = G16(A(0x139e80));
    uint32_t off = bank * 65536 + (win - 0xA0000);
    if (win < 0xA0000 || win >= 0xB0000) return;   /* (the game reads the buffer right after this) */
    LOCK(slock);
    memcpy(mv_src, M + src, sizeof mv_src);
    mv_x = (int)(off % 1280) / 2; mv_y = (int)(off / 1280); mv_time = now_s();
    UNLOCK(slock);
}
/* The frame on screen must be exactly the doubled copy of the kept one (else something else drew
 * there, e.g. a fade: then the picture is shown as it is). Called with slock held. */
static int movie_matches(const uint8_t *raw, int pitch_px) {
    if (now_s() - mv_time > 0.3 || mv_x < 0 || mv_y < 0 || mv_x + 2 * MOVIE_W > snap_w || mv_y + 2 * MOVIE_H > snap_h) return 0;
    for (int y = 0; y < MOVIE_H; y += 3)
        for (int x = y % 7; x < MOVIE_W; x += 7) {
            uint16_t a, b, s = mv_src[y * MOVIE_W + x];
            const uint8_t *p = raw + ((size_t)(mv_y + 2 * y) * pitch_px + mv_x + 2 * x) * 2;
            memcpy(&a, p, 2); memcpy(&b, p + 2, 2);
            if (a != s || b != s) return 0;
        }
    return 1;
}
static movie_pic snap_mv;              /* the movie frame of the snapshot (ok = 0: none) */
#ifdef _WIN32
movie_pic shown_movie;
#endif

void snapshot(void) {
    LOCK(vlock);
    if (vmode != 3 && vmode != 0x13 && vw > 80) {
        int bytes = VPITCH * vh * vbpp / 8;
        LOCK(slock);
        for (int off = 0; off < bytes; off += 65536) {
            int n = bytes - off < 65536 ? bytes - off : 65536;
            memcpy(snap_raw + off, (off >> 16) == cur_bank ? M + 0xA0000 : vram + off, n);
        }
        memcpy(snap_pal, vga_dac, 768); snap_w = vw; snap_h = vh; snap_bpp = vbpp; snap_pitch = VPITCH;
        terrain_snapshot();
        snap_mv.ok = movie_filter && vbpp == 16 && movie_matches(snap_raw, VPITCH);
        if (snap_mv.ok) { memcpy(snap_mv.px, mv_src, sizeof mv_src); snap_mv.x = mv_x; snap_mv.y = mv_y; snap_mv.seq++; }
        snap_time = now_s(); snap_seq++;
        dump_snap();
        UNLOCK(slock);
#ifdef _WIN32
        SetEvent(frame_event);
#endif
    }
    UNLOCK(vlock);
}
static int asc_run;
static void set_bank(int b) {
    bank_switches++;
    int nbanks = (VPITCH * vh * vbpp / 8 + 65535) >> 16, full = 0;
    if (b == 0) { full = nbanks > 1 && asc_run >= nbanks - 1 && cur_bank == nbanks - 1; asc_run = 0; }
    else if (b == cur_bank + 1) asc_run++;
    else if (b != cur_bank) asc_run = 0;
    if (full) {      /* a whole-screen blit finished and the next one starts: one frame */
        frames++;
        if (target_fps > 0) {
            if (refresh_hz > 20) {
                static long target; int n = fps_cap > 0 ? (int)(refresh_hz / fps_cap + 0.5) : 1; if (n < 1) n = 1;
                wait_refreshes(&target, n);
            } else {
                static double next; double t = now_s(), period = 1.0 / target_fps;
                if (next == 0 || t - next > 0.25) next = t;
                next += period; sleep_until(next);
            }
        }
        if (now_s() - last_movie_frame > 0.3) snapshot();
    }
    if (b == cur_bank) return;
    LOCK(vlock);
    memcpy(vram + cur_bank * 65536, M + 0xA0000, 65536);
    memcpy(M + 0xA0000, vram + b * 65536, 65536);
    cur_bank = b;
    UNLOCK(vlock);
}
static void mode_dims(int m, int *w, int *h) {
    switch (m) { case 0x100: *w = 640; *h = 400; break; case 0x101: *w = wide_mode_w ? wide_mode_w : 640; *h = 480; break;
                 case 0x103: *w = 800; *h = 600; break; case 0x105: *w = 1024; *h = 768; break;
                 case 0x110: case 0x111: *w = 640; *h = 480; break;
                 case 0x13: *w = 320; *h = 200; break; default: *w = 640; *h = 480; }
}
/* widescreen: video lines of 1024 bytes, so the menus use their drawing code for 1024-byte lines (wide.c) */
static int wide_pitch(int m) { return m == 0x101 && wide_mode_w ? 1024 : 0; }
#define V16(x) ((x) & 0xFFFF)
void video_core(struct vregs *v) {
    uint32_t ax = V16(v->eax), ah = (ax >> 8) & 0xFF, al = ax & 0xFF;
    if (ah == 0x00) { shot("modechange"); vbpp = 8; vmode = al & 0x7F; if (vmode == 0x13) { vw = 320; vh = 200; } else { vw = 80; vh = 25; }
        G8(0x449) = vmode; lg("  BIOS set mode %#x\n", vmode); return; }
    if (ah == 0x0F) { v->eax = (v->eax & 0xFFFF0000u) | ((vmode == 0x13 ? 40 : 80) << 8) | (vmode & 0xFF); return; }
    if (ah == 0x10) { if (al == 0x12) memcpy(vga_dac + V16(v->ebx) * 3, M + v->es_lin + V16(v->edx), V16(v->ecx) * 3); return; }
    if (ax == 0x4F00) {
        uint32_t lb = v->es_lin + V16(v->edi); uint8_t *b = M + lb;
        memset(b, 0, 256); memcpy(b, "VESA", 4); b[4] = 0x02; b[5] = 0x01;
        uint16_t modes[5] = { 0x100, 0x101, 0x103, 0x111, 0xFFFF }; memcpy(b + 0xE0, modes, sizeof modes);
        uint32_t ml = lb + 0xE0; uint16_t w16 = ml & 0xF; memcpy(b + 0x0E, &w16, 2); w16 = ml >> 4; memcpy(b + 0x10, &w16, 2);
        uint32_t oem = lb + 0xF0;
        memcpy(b + 0xF0, "tgrt", 5);
        w16 = oem & 0xF;
        memcpy(b + 6, &w16, 2);
        w16 = oem >> 4;
        memcpy(b + 8, &w16, 2);
        b[0x12] = 64; set16v(&v->eax, 0x004F); return; }
    if (ax == 0x4F01) {
        uint8_t *b = M + v->es_lin + V16(v->edi); int m = V16(v->ecx) & 0x1FF, w, h; mode_dims(m, &w, &h);
        int bpp = (m == 0x110 || m == 0x111) ? 16 : 8;
        memset(b, 0, 256); b[0] = 0x1B; b[2] = 7; b[4] = 64; b[6] = 64; b[8] = 0x00; b[9] = 0xA0;
        uint16_t t = w;
        memcpy(b + 0x12, &t, 2);
        t = h;
        memcpy(b + 0x14, &t, 2);
        t = (wide_pitch(m) ? wide_pitch(m) : w) * bpp / 8;
        memcpy(b + 0x10, &t, 2);
        b[0x16] = 8;
        b[0x17] = 16;
        b[0x18] = 1;
        b[0x19] = bpp;
        b[0x1A] = 1;
        b[0x1B] = bpp == 16 ? 6 : 4;
        b[0x1D] = (4 << 20) / (w * h * bpp / 8) - 1;
        b[0x1E] = 1;
        if (bpp == 16) { b[0x1F] = 5; b[0x20] = 11; b[0x21] = 6; b[0x22] = 5; b[0x23] = 5; b[0x24] = 0; }
        set16v(&v->eax, 0x004F); return; }
    if (ax == 0x4F02) { shot("modechange"); int m = V16(v->ebx) & 0x1FF, w, h; mode_dims(m, &w, &h);
        LOCK(vlock);
        vmode = m;
        vw = w;
        vh = h;
        vbpp = (m == 0x110 || m == 0x111) ? 16 : 8;
        vpitch = wide_pitch(m);
        rt_pitch = vbpp == 8 ? (uint32_t)w : 640;
        wide_window();
        cur_bank = 0; memset(vram, 0, 4 << 20); memset(M + 0xA0000, 0, 65536);
        UNLOCK(vlock);
        set16v(&v->eax, 0x004F); lg("  VBE set mode %#x (%dx%d) at %.2f s\n", m, vw, vh, now_s() - t0); return; }
    if (ax == 0x4F03) { set16v(&v->ebx, vmode); set16v(&v->eax, 0x004F); return; }
    if (ax == 0x4F05) {
        if ((V16(v->ebx) >> 8) == 0) set_bank(V16(v->edx) & 63);
        else set16v(&v->edx, cur_bank);
        set16v(&v->eax, 0x004F);
        return;
    }
    if (ax == 0x4F06) {
        set16v(&v->ebx, VPITCH * vbpp / 8);
        set16v(&v->ecx, VPITCH);
        set16v(&v->edx, (4 << 20) / VPITCH);
        set16v(&v->eax, 0x004F);
        return;
    }
    if (ax == 0x4F07) { set16v(&v->eax, 0x004F); return; }
    if (ax == 0x4F08) { set16v(&v->ebx, 0x0600); set16v(&v->eax, 0x004F); return; }
    if (ax == 0x4F09) { uint8_t *p = M + v->es_lin + V16(v->edi); int start = V16(v->edx), n = V16(v->ecx);
        for (int i = 0; i < n && start + i < 256; i++) {
            vga_dac[(start + i) * 3] = p[i * 4 + 2];
            vga_dac[(start + i) * 3 + 1] = p[i * 4 + 1];
            vga_dac[(start + i) * 3 + 2] = p[i * 4];
        }
        set16v(&v->eax, 0x004F); return; }
    if (ah == 0x4F) { lg("  VBE function %04x NOT IMPLEMENTED\n", ax); set16v(&v->eax, 0x014F); return; }
}
void int10(void) {
    struct vregs v = { R.r[EAX], R.r[EBX], R.r[ECX], R.r[EDX], R.r[ESI], R.r[EDI], R.sbase[0] };
    video_core(&v);
    R.r[EAX] = v.eax; R.r[EBX] = v.ebx; R.r[ECX] = v.ecx; R.r[EDX] = v.edx;
}

/* ---------- pictures as 32-bit pixels ---------- */
static void convert(uint32_t *out, const uint8_t *src, const uint8_t *pal, int n, int bpp);
static void convert_rows(uint32_t *out, const uint8_t *src, const uint8_t *pal, int w, int h, int pitch, int bpp) {
    if (pitch == w) { convert(out, src, pal, w * h, bpp); return; }
    for (int y = 0; y < h; y++) convert(out + y * w, src + (size_t)y * pitch * (bpp / 8), pal, w, bpp);
}
static void convert(uint32_t *out, const uint8_t *src, const uint8_t *pal, int n, int bpp) {
    if (bpp == 16) for (int i = 0; i < n; i++) { uint16_t px; memcpy(&px, src + 2 * i, 2);
            out[i] = ((uint32_t)(px >> 11) << 19) | (((px >> 5) & 63u) << 10) | ((px & 31u) << 3); }
    else for (int i = 0; i < n; i++) { const uint8_t *p = pal + src[i] * 3;
            out[i] = ((uint32_t)p[0] << 18 | p[1] << 10 | p[2] << 2) | ((p[0] >> 4) << 16 | (p[1] >> 4) << 8 | (p[2] >> 4)); }
}
/* Movies at DPIX=ON are drawn to every other line with black between; fill those lines with the
 * average of their neighbours (tgvm.ini movie_scanlines=on keeps the original look: cfg.movie_fill
 * 0). */
#define DARK(p) (((p) & 0xF0F0F0) == 0)
static void fill_movie_lines(uint32_t *out, int w, int h) {
    if (!cfg.movie_fill) return;
    /* Whole-frame pattern first: when rows of one parity are exact black where the rows between
     * have picture, this is a full-screen scanline movie: fill every such row, dark scenes too.
     * (The run test below needs clearly lit neighbours, so dark scenes stayed striped.) */
    if (h <= 1024) {
        static uint8_t zr[1024];
        for (int y = 0; y < h; y++) {
            const uint32_t *r = out + y * w;
            int z = 0;
            for (int x = 0; x < w; x++) z += (r[x] & 0xFFFFFF) == 0;
            zr[y] = (uint8_t)(z * 100 / w);
        }
        int cnt[2] = { 0, 0 };
        for (int y = 1; y + 1 < h; y++) if (zr[y] >= 95 && zr[y - 1] < 60 && zr[y + 1] < 60) cnt[y & 1]++;
        int par = cnt[0] >= 20 && cnt[0] > 4 * cnt[1] ? 0 : cnt[1] >= 20 && cnt[1] > 4 * cnt[0] ? 1 : -1;
        if (par >= 0)
            for (int y = 1; y + 1 < h; y++) if ((y & 1) == par && zr[y] >= 90 && (zr[y - 1] < 90 || zr[y + 1] < 90)) {
                uint32_t *r = out + y * w, *a = r - w, *b = r + w;
                for (int k = 0; k < w; k++) if (!(r[k] & 0xFFFFFF)) r[k] = ((a[k] >> 1) & 0x7F7F7F) + ((b[k] >> 1) & 0x7F7F7F) + (a[k] & b[k] & 0x010101);
            }
    }
    static struct { int16_t y, x0, x1; } run[4096]; int nrun = 0;
    for (int y = 1; y + 1 < h; y++) {
        const uint32_t *r = out + y * w, *a = r - w, *b = r + w;
        const uint32_t *a2 = y >= 2 ? r - 2 * w : NULL, *b2 = y + 2 < h ? r + 2 * w : NULL;
        for (int x = 0; x < w; ) {
            if (!DARK(r[x])) { x++; continue; }
            int x1 = x, lit = 0, rep = 0;
            while (x1 < w && DARK(r[x1])) {
                lit += !DARK(a[x1]) && !DARK(b[x1]);
                rep += (a2 && DARK(a2[x1])) || (b2 && DARK(b2[x1]));
                x1++;
            }
            if (x1 - x >= 32 && lit * 2 >= x1 - x && rep * 2 >= x1 - x && nrun < 4096) {
                run[nrun].y = y;
                run[nrun].x0 = x;
                run[nrun].x1 = x1;
                nrun++;
            }
            x = x1;
        }
    }
    for (int i = 0; i < nrun; i++) {
        uint32_t *r = out + run[i].y * w, *a = r - w, *b = r + w;
        for (int k = run[i].x0; k < run[i].x1; k++) r[k] = ((a[k] >> 1) & 0x7F7F7F) + ((b[k] >> 1) & 0x7F7F7F) + (a[k] & b[k] & 0x010101);
    }
}
#ifdef _WIN32                                      /* (the window, display_win.c) */
int compose_snap(uint32_t *out, int *w, int *h) {
    LOCK(slock);
    *w = snap_w; *h = snap_h; convert_rows(out, snap_raw, snap_pal, snap_w, snap_h, snap_pitch ? snap_pitch : snap_w, snap_bpp);
    if (snap_bpp == 8) terrain_apply(out, snap_raw, snap_w, snap_h, snap_pitch ? snap_pitch : snap_w, 1);
    if (snap_mv.ok && shown_movie.seq != snap_mv.seq) shown_movie = snap_mv;   /* (the window reads it after this call) */
    shown_movie.ok = snap_mv.ok;
    UNLOCK(slock);
    fill_movie_lines(out, *w, *h);
    if (*w > 0) overlay_draw(out, *w, *h);
    return *w > 0;
}
#endif
int compose(uint32_t *out, int *w, int *h) {   /* the live picture */
    LOCK(vlock);
    int ok = 1;
    if (vmode == 3 || vw <= 80) ok = 0;
    else if (vmode == 0x13) { *w = 320; *h = 200; convert(out, M + 0xA0000, vga_dac, 320 * 200, 8); }
    else {
        *w = vw; *h = vh; int bytes = VPITCH * vh * vbpp / 8;
        static uint8_t lin[1024 * 768 * 2];
        for (int off = 0; off < bytes; off += 65536) {
            int b = off >> 16, n = bytes - off < 65536 ? bytes - off : 65536;
            memcpy(lin + off, b == cur_bank ? M + 0xA0000 : vram + off, n);
        }
        convert_rows(out, lin, vga_dac, vw, vh, VPITCH, vbpp);
        if (vbpp == 8) terrain_apply(out, lin, vw, vh, VPITCH, 0);
    }
    UNLOCK(vlock);
    if (ok) { fill_movie_lines(out, *w, *h); overlay_draw(out, *w, *h); }
    return ok;
}

/* ---------- screenshots (automated tests: TG_SHOTS=1) ---------- */
static int nshots; static double last_shot;
int shots_on;
static uint32_t shotbuf[1024 * 768];
void shot(const char *why) {
    if (!shots_on || nshots >= 4000) return;
    int w, h; if (!compose(shotbuf, &w, &h)) return;
    long nz = 0; for (int i = 0; i < w * h; i += 97) nz += (shotbuf[i] & 0xFFFFFF) != 0;
    if (!nz) return;
    char path[256]; snprintf(path, sizeof path, "shots" PSEP "%04d_%s.ppm", nshots++, why);
    FILE *f = fopen(path, "wb"); if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) {
        uint8_t rgb[3] = { (uint8_t)(shotbuf[i] >> 16), (uint8_t)(shotbuf[i] >> 8), (uint8_t)shotbuf[i] };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
#ifdef _WIN32
    {   /* TG_GPU_SHOTS=WxH: the same picture as the window would show it with terrain_gpu (terrain_gpu_win.c) */
        static int gs = -1;
        if (gs < 0) { gs = tgpu_shots_init(); if (gs) terrain_gpu_ready = 1; }
        if (gs) { snprintf(path, sizeof path, "shots" PSEP "%04d_%s_gpu.ppm", nshots - 1, why); tgpu_shot(shotbuf, w, h, path); }
    }
#endif
}
/* TG_DUMP_FRAMES=from:to (seconds): write every finished frame the window would show, as shown
 * (scanlines filled), to shots/ */
static void dump_snap(void) {
    static double from = -2, to;
    if (from == -2) {
        from = -1;
        const char *e = env_str(ENV_DUMP_FRAMES);
        if (e) sscanf(e, "%lf:%lf", &from, &to);
    }
    double t = now_s() - t0; if (from < 0 || t < from || t > to) return;
    static uint32_t px[1024 * 768]; static int nd;
    convert_rows(px, snap_raw, snap_pal, snap_w, snap_h, snap_pitch ? snap_pitch : snap_w, snap_bpp);
    if (snap_bpp == 8) terrain_apply(px, snap_raw, snap_w, snap_h, snap_pitch ? snap_pitch : snap_w, 1);
    fill_movie_lines(px, snap_w, snap_h);
    char path[256]; snprintf(path, sizeof path, "shots" PSEP "frame%04d_%.3f.ppm", nd++, t);
    FILE *f = fopen(path, "wb"); if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", snap_w, snap_h);
    for (int i = 0; i < snap_w * snap_h; i++) {
        uint8_t rgb[3] = { (uint8_t)(px[i] >> 16), (uint8_t)(px[i] >> 8), (uint8_t)px[i] };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    if (!snap_mv.ok) return;   /* a movie frame: also the kept 320x200 frame, as 8-bit RGB, and where it was drawn */
    snprintf(path, sizeof path, "shots" PSEP "frame%04d_%.3f_movie_%d_%d.ppm", nd - 1, t, snap_mv.x, snap_mv.y);
    f = fopen(path, "wb"); if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", MOVIE_W, MOVIE_H);
    for (int i = 0; i < MOVIE_W * MOVIE_H; i++) {
        uint16_t p = snap_mv.px[i];
        uint8_t rgb[3] = { (uint8_t)((p >> 11) * 255 / 31), (uint8_t)(((p >> 5) & 63) * 255 / 63), (uint8_t)((p & 31) * 255 / 31) };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
#ifdef _WIN32
    int ww, wh; const char *e = env_str(ENV_MOVIE_SHOTS);   /* and as the window would scale it */
    if (e && sscanf(e, "%dx%d", &ww, &wh) == 2 && ww > 0 && wh > 0) {
        snprintf(path, sizeof path, "shots" PSEP "frame%04d_%.3f_gpu.ppm", nd - 1, t);
        mgpu_shot(&snap_mv, ww, wh, path);
    }
#endif
}

/* TG_SHOTS: a screenshot every TG_SHOT_EVERY seconds from TG_SHOT_FROM on (rt.c calls this often) */
void shot_tick(double t) {
    double every = env_num(ENV_SHOT_EVERY, 1.0), from = env_num(ENV_SHOT_FROM, 0);
    if (shots_on && t - t0 >= from && t - last_shot >= every) {
        last_shot = t;
        char why[32];
        snprintf(why, sizeof why, "t%.3f", t - t0);
        shot(why);
    }
}

/* the VGA palette (6-bit values; terrain.c blends colours with it) */
const uint8_t *video_palette(void) { return vga_dac; }
/* the VGA palette ports */
uint32_t vga_dac_read(void) { return vga_dac[(dac_r++) % 768]; }
void vga_dac_write(uint32_t port, uint32_t v) {
    if (port == 0x3C8) dac_w = (v & 0xFF) * 3;
    else if (port == 0x3C7) dac_r = (v & 0xFF) * 3;
    else vga_dac[(dac_w++) % 768] = v & 0x3F;
}

/* ---------- save states (savestate.c) ---------- */
#define PUT(x) *ok &= ss_put(f, &(x), sizeof(x))
#define GET(x) *ok &= ss_get(f, &(x), sizeof(x))
void video_save(FILE *f, int *ok) {
    LOCK(vlock);
    int v[8] = { cur_bank, vmode, vw, vh, vbpp, vpitch, dac_w, dac_r };
    PUT(v); PUT(vga_dac); *ok &= ss_put(f, vram, 4 << 20);
    UNLOCK(vlock);
}
void video_load(FILE *f, int *ok) {
    LOCK(vlock);
    int v[8]; GET(v); GET(vga_dac); *ok &= ss_get(f, vram, 4 << 20);
    cur_bank = v[0]; vmode = v[1]; vw = v[2]; vh = v[3]; vbpp = v[4]; vpitch = v[5]; dac_w = v[6]; dac_r = v[7];
    rt_pitch = vbpp == 8 ? (uint32_t)vw : 640;
    UNLOCK(vlock);
}
