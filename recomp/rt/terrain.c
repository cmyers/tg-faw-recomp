/*
 * The terrain (tgvm.ini terrain_fix and terrain). Addresses are v1.0, mapped with A().
 *
 * How the game draws it (0xc94f0 from the 3D view setup 0xb24cc): Comanche-style, screen row by screen
 * row from near to far. Each row is a line across the map; the row routines step along it once per
 * screen column, read the map cell under each step, project its height to a screen row and draw the
 * column up from where it last ended (the column's top so far: table 0x2632c0, moved to 0x7ff0000 by
 * fixes.txt "remap"; the next pixel to draw: table 0x265c00, moved to 0x7ff4000) in the cell's colour.
 * The map is tiles of 64x64 cells: 0x23c9b8 points at the tiles' heights (a byte per cell, made a
 * height by the table 0x2626b0), 0x23c990 at their colours (a palette index per cell). A row's position
 * along the map is 13 bits of fraction below the cell (u, v: cell (u >> 13) & 63, tile (u >> 19) & 255).
 * Screen row = 0x268c3c + (height * 0x268c34 >> 32). The row routines: 0xca4e4 (1-pixel columns),
 * 0xca628 / 0xca778 (2 and 4 pixels: TERRAIN_DETAIL medium and low, 0x23ca24 = 1 and 2), 0xca910 (with
 * haze: colour through the table 0x222f10 + level 0x268c70), and 0xcaa38 / 0xcaccc (rows that leave the
 * map). Every cell is one flat colour, so near terrain is big blocks.
 */
#include "rtint.h"
#include "terrain.h"
#include "game.h"
#include "savestate.h"
#include "video.h"
#include "wide.h"
#ifndef _WIN32
#include <pthread.h>
#endif

const char *const terrain_names[2] = { "original", "3d" };
int terrain_mode = TERRAIN_SMOOTH;
int terrain_fix = 1;

/* ---------- terrain_fix: the terrain's width when banked ---------- */
/* For a bank the 3D scene is drawn into a square wider than the view (its width for each 5.6 degrees of
 * roll in the view's record, 0xb20ac) and then turned. 0xb24cc keeps the ratio of that width to the
 * view's in 0x23ca48 (16.16), and the terrain routines (0xc94f0, 0xc7e1d, 0xc849c, 0xda04d, 0xda3fc,
 * 0xda7db) take the angle the square spans as half the view's angle (0x2365c8) times that ratio, then its
 * tangent (cosine table 0x13ad88). The square's true half-width is the ratio times tan(half angle):
 * scaling the angle instead gives a wider angle, so the terrain is drawn narrower than the aircraft and
 * the frame, by 5% at most in 4:3, 15% in widescreen, and it changes in
 * steps as the roll goes from one 5.6-degree step to the next: the terrain seems to stretch and shrink
 * sideways as the aircraft banks. With terrain_fix=on the ratio is replaced by the one whose angle has
 * the right tangent; off keeps the original. */
static void terrain_angle(void) {
    uint32_t k = G32(A(0x23ca48));
    int half = (int)G32(A(0x2365c8));
    if (!terrain_fix || k == 0x10000 || half <= 0 || half >= 0x1000) return;
    double h = half * M_PI / 8192.0;                                         /* half the view's angle, radians */
    double a = atan(k / 65536.0 * tan(h));                                   /* half the square's angle */
    G32(A(0x23ca48)) = (uint32_t)(int)(a / h * 65536.0 + 0.5);
}
/* terrain=smooth draws every screen column: the game's highest terrain detail (0xb1708 with 0: 1-pixel
 * columns and their drawing routines), whatever TERRAIN_DETAIL says. Set here, before the view setup
 * works out the number of columns from it, so it also holds after a quick load. */
static uint32_t game_ca24 = 0xffffffffu, game_c4c, game_c6c;   /* the game's own setting, while it is overridden */
static void terrain_detail(void) {
    if (terrain_mode != TERRAIN_SMOOTH) {      /* back to the game's own (after the in-game switch) */
        if (game_ca24 != 0xffffffffu) { G32(A(0x23ca24)) = game_ca24; G32(A(0x268c4c)) = game_c4c; G32(A(0x268c6c)) = game_c6c; game_ca24 = 0xffffffffu; }
        return;
    }
    if (G32(A(0x23ca24)) == 0) return;
    game_ca24 = G32(A(0x23ca24)); game_c4c = G32(A(0x268c4c)); game_c6c = G32(A(0x268c6c));
    G32(A(0x23ca24)) = 0;
    G32(A(0x268c4c)) = A(0xc3334);                                           /* hazed column */
    G32(A(0x268c6c)) = A(0xc32b0);                                           /* plain column */
}
/* Scroll Lock while playing (display_win.c) steps through original, smooth, smooth with terrain_noise,
 * then with terrain_color, then terrain_mesh too, then terrain_gpu (when the window can draw it), for comparing on
 * the same view; tgvm.ini is not changed. */
volatile int terrain_cycle_req;
/* terrain=3d (the default): every part of the 3D terrain on (the smooth rows, detail, full colour, the mesh, the GPU and the
 * engine's camera); original: the game's own. Only these two (the steps between them were for development; switching
 * through them left pictures from the CPU modes on the window's edges). */
void terrain_set_3d(int on) {
    terrain_mode = on ? TERRAIN_SMOOTH : TERRAIN_ORIGINAL;
    terrain_noise = terrain_color = terrain_mesh = terrain_gpu = terrain_3d = on ? 1 : 0;
}
static void terrain_cycle(void) {   /* Scroll Lock: original <-> 3d */
    if (!terrain_cycle_req) return;
    terrain_cycle_req = 0;
    terrain_set_3d(terrain_mode != TERRAIN_SMOOTH);
    snprintf(ss_msg, sizeof ss_msg, "Terrain: %s", terrain_mode == TERRAIN_SMOOTH ? "3D" : "original");
    ss_msg_t = now_s(); lg("terrain: %s\n", ss_msg);
}/* fixes.txt: before v1.0 0xb2765, in the 3D view setup, after the turned square's width ratio is set */
static void t_view_begin(void);
void terrain_view_setup(void) { terrain_cycle(); terrain_angle(); terrain_detail(); t_view_begin(); }

/* ---------- terrain=smooth ---------- */
/* The row routines for 1-pixel columns (0xca4e4, and 0xca910 with haze) are done here instead, with
 * the same stepping, clipping and bookkeeping, but:
 *  - the height at each step is blended from the four cells around it (bilinear), so slopes are slopes
 *    and not steps;
 *  - the colour is blended too, by ordered dithering (a 4x4 pattern) between the four cells' own colours
 *    in proportion to how near each is (near a cell's edges only: t_sharp): the picture stays in the terrain's own palette colours (a blend
 *    in red, green and blue put back to the nearest palette colour gave bands and foreign colours);
 *  - a column's new piece is dithered from the cells of the row below (when that was the previous row)
 *    to its own, so the near terrain shades smoothly down the screen as well as across.
 *  - with terrain_noise, fine detail fixed to the ground on top (t_detail).
 * The haze table then applies to the chosen colour as in the game. */
#define T_COLS 4096                                /* the column tables hold 4096 (fixes.txt remap) */
#define T_YBUF 0x7ff0000u                          /* column tops (remapped 0x2632c0) */
#define T_CPTR 0x7ff4000u                          /* next pixel of each column (remapped 0x265c00) */
typedef struct { uint8_t c[4]; uint16_t w[3]; } t_mixc;   /* four colours, the first three's running weights (of 65536) */
static t_mixc col_mix[T_COLS];                     /* the colours last drawn in each column */
static uint32_t col_row[T_COLS];                   /* and the row they were drawn on */
static uint32_t t_row = 2;                         /* rows so far (2 apart between frames: never "the previous") */
static const uint16_t t_bayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };

static int t_edge;                                 /* (t_sharp) */
typedef struct { int ok; double cx, cy, fx, fy, rx, ry, f, ccol, a, b, k, resid; } t_cam;
typedef struct { double d, y0, sc; int hz; } t_vrow;       /* a row by distance: screen y at height 0, and per height */
static t_vrow t_vt[4096]; static int t_nvt;
static int t_vt_cmp(const void *a, const void *b) { double x = ((const t_vrow *)a)->d, y = ((const t_vrow *)b)->d; return x < y ? -1 : x > y; }
static t_cam t_camera;                             /* (t_cam_fit: the last view's camera) */
static void t_mesh(void);
static void t_cw_start(void);
static void t_cw_set_active(int on);
static double t_mesh_far;
static int t_nrws;                                 /* (t_rws: rows recorded in this view) */
static uint32_t t_sc_gen, t_hts, t_htab;
static uint8_t *t_ntab;                            /* (t_vnoise's lattice: 8 seeds x 1024 x 1024) */
static void t_noise_init(void);
static double t_fade0 = 2048, t_fade1 = 8192;     /* (hillshade fade: map units a pixel covers) */
static double t_shade_k = 1.0, t_shade_cell = 524288.0, t_sun[3] = { -0.542, -0.542, 0.643 };
                                                   /* (hillshade: t_map_rgb) */
/* terrain_color: the terrain's own pixels in full colour (see the end of this file) */
int terrain_color = 1;
#define SQ_MAX (2048u * 2048u)                     /* the turned square is at most 2048 wide (0x23ca38) */
typedef struct { uint32_t gen; int32_t u, v; uint16_t light; uint8_t val, haze; } t_sq;
static int t_flat;                                 /* (this view's ground is flat rows: t_flat_row) */
static void t_row_rec(int haze);
static t_sq *sq_px;                                /* per pixel of the square (or the view) the terrain drew: the view,
                                                   * the map point it shows, its light, the index written, the haze
                                                   * level + 1 (0: none); the colour is worked out at the view's end */
static uint32_t t_gen = 1, t_base;                 /* the view being drawn; its buffer's start (0x23ca1c) */
static int t_view_on;                              /* a terrain was drawn in the view being set up */
static int32_t col_u[T_COLS], col_v[T_COLS], col_b[T_COLS];   /* the map point last drawn in each column, its light */
/* ---------- the map, read once (the start of the prebuilt terrain mesh) ---------- */
/* The map is 256 x 256 tiles of 64 x 64 cells; each tile is a pointer to its heights and one to its colours
 * (tables 0x23c9b8, 0x23c990), and tiles that look the same share one block. t_map_scan reads every tile,
 * keeps each different block once (by its contents, not its address), and numbers the tiles by them.
 * DBG_MAPSCAN=file writes it all out once (header, height table, palette, the tile numbers, the blocks)
 * for the debug picture (its tool is kept outside the repository). */
#define TM_T 256                                   /* tiles across and down */
#define TM_B 4096                                  /* bytes in a tile's block (64 x 64) */
static uint32_t t_blk_dedup_addr(const uint32_t *addr, uint32_t count, uint16_t *idx, uint8_t **blocks);
static uint32_t t_blk_dedup(uint32_t tab, uint32_t count, uint16_t *idx, uint8_t **blocks) {
    static uint32_t ad[TM_T * TM_T];
    for (uint32_t i = 0; i < count && i < TM_T * TM_T; i++) ad[i] = G32(tab + 4 * i);
    return t_blk_dedup_addr(ad, count, idx, blocks);
}
/* (the blocks at these guest addresses, each different one once) */
static uint32_t t_blk_dedup_addr(const uint32_t *addr, uint32_t count, uint16_t *idx, uint8_t **blocks) {
    /* each block once: first by address, then by contents (a hash, then a compare) */
    uint32_t n = 0, cap = 256; uint8_t *b = malloc((size_t)cap * TM_B);
    uint32_t *hash = malloc(cap * sizeof *hash);
    #define TM_AH (1u << 17)                       /* (addresses seen: open hashing, 0 = empty) */
    static uint32_t addr_of[TM_AH]; static uint16_t id_of[TM_AH];
    memset(addr_of, 0, sizeof addr_of);
    for (uint32_t t = 0; t < count && b && hash; t++) {
        uint32_t a = addr[t], k = (a * 2654435761u) >> 15;
        while (addr_of[k] && addr_of[k] != a) k = (k + 1) & (TM_AH - 1);
        if (a && addr_of[k] == a) { idx[t] = id_of[k]; continue; }
        if (a >= GUEST_MEM - TM_B) { free(b); free(hash); *blocks = NULL; return 0; }
        uint32_t h = 2166136261u; for (int i = 0; i < TM_B; i++) h = (h ^ M[a + i]) * 16777619u;
        uint32_t j;
        for (j = 0; j < n; j++) if (hash[j] == h && !memcmp(b + (size_t)j * TM_B, M + a, TM_B)) break;
        if (j == n) {
            if (n == 0xffff) { free(b); free(hash); *blocks = NULL; return 0; }
            if (n == cap) { cap *= 2; uint8_t *nb = realloc(b, (size_t)cap * TM_B); uint32_t *nhh = realloc(hash, cap * sizeof *hash);
                            if (!nb || !nhh) { free(nb ? nb : b); free(nhh ? nhh : hash); *blocks = NULL; return 0; } b = nb; hash = nhh; }
            memcpy(b + (size_t)n * TM_B, M + a, TM_B); hash[n] = h; n++;
        }
        idx[t] = (uint16_t)j;
        if (a) { addr_of[k] = a; id_of[k] = (uint16_t)j; }
    }
    free(hash); *blocks = b;
    return b ? n : 0;
}
static void t_map_free(terrain_map *m) { if (m) { free(m->hb); free(m->cb); free(m->clb); free(m->hbo); free(m->cbo); free(m); } }
static terrain_map *t_map_scan(void) {
    uint32_t hts = G32(A(0x23c9b8)), cols = G32(A(0x23c990));
    if (!hts || !cols || hts >= GUEST_MEM - 4 * TM_T * TM_T || cols >= GUEST_MEM - 4 * TM_T * TM_T) return NULL;
    terrain_map *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->nh = t_blk_dedup(hts, TM_T * TM_T, m->hi, &m->hb);
    m->nc = t_blk_dedup(cols, TM_T * TM_T, m->ci, &m->cb);
    {   /* outside the map (0xcaa38, 0xb1528: where a cell's x and y differ in bit 14): a byte a tile (0x23c9b4, 0x23c9bc)
         * numbering 4 KB blocks from 0x23c99c (heights) and 0x23c9a0 (colours): the sea around a carrier mission */
        uint32_t ih = G32(A(0x23c9b4)), ic = G32(A(0x23c9bc)), bh = G32(A(0x23c99c)), bc = G32(A(0x23c9a0));
        static uint32_t ad[TM_T * TM_T];
        if (ih && ic && bh && bc && ih < GUEST_MEM - 65536 && ic < GUEST_MEM - 65536 && bh < GUEST_MEM && bc < GUEST_MEM) {
            for (uint32_t i = 0; i < TM_T * TM_T; i++) ad[i] = bh + (uint32_t)G8(ih + i) * TM_B;
            m->nho = t_blk_dedup_addr(ad, TM_T * TM_T, m->hio, &m->hbo);
            for (uint32_t i = 0; i < TM_T * TM_T; i++) ad[i] = bc + (uint32_t)G8(ic + i) * TM_B;
            m->nco = t_blk_dedup_addr(ad, TM_T * TM_T, m->cio, &m->cbo);
            if (!m->hbo || !m->cbo) m->nho = m->nco = 0;
        }
    }
    uint32_t cl = G32(A(0x23c998));                /* the cloud layer's tiles (none: no clouds) */
    if (cl && cl < GUEST_MEM - 4 * 64 * 64) { m->ncl = t_blk_dedup(cl, 64 * 64, m->cli, &m->clb); if (!m->clb) m->ncl = 0; }
    for (int i = 0; i < 256; i++) m->htab[i] = (float)(int32_t)G32(A(0x2626b0) + 4u * i);
    if (!m->hb || !m->cb) { t_map_free(m); return NULL; }
    return m;
}
static int t_map_same(const terrain_map *a, const terrain_map *b) {
    return a->nh == b->nh && a->nc == b->nc && !memcmp(a->hi, b->hi, sizeof a->hi) && !memcmp(a->ci, b->ci, sizeof a->ci) &&
           !memcmp(a->hb, b->hb, (size_t)a->nh * TM_B) && !memcmp(a->cb, b->cb, (size_t)a->nc * TM_B) &&
           a->ncl == b->ncl && !memcmp(a->cli, b->cli, sizeof a->cli) && (!a->ncl || !memcmp(a->clb, b->clb, (size_t)a->ncl * TM_B)) &&
           a->nho == b->nho && a->nco == b->nco && !memcmp(a->hio, b->hio, sizeof a->hio) && !memcmp(a->cio, b->cio, sizeof a->cio) &&
           (!a->nho || !memcmp(a->hbo, b->hbo, (size_t)a->nho * TM_B)) && (!a->nco || !memcmp(a->cbo, b->cbo, (size_t)a->nco * TM_B));
}
/* The map the GPU draws: read again when the tables' addresses change (a new mission), and once a second in
 * case the same blocks were filled with another map; a new version only when something differs. The old ones
 * are kept (the window may be reading one; a map is under a megabyte). */
static terrain_map *volatile t_map_cur;
static uint32_t t_map_key;
static void t_map_check(void) {
    static int n;
    uint32_t hts = G32(A(0x23c9b8)), cols = G32(A(0x23c990)), key = 2166136261u;
    if (hts && cols && hts < GUEST_MEM - 4 * TM_T * TM_T && cols < GUEST_MEM - 4 * TM_T * TM_T)
        for (uint32_t t = 0; t < TM_T * TM_T; t += 7) key = (key ^ G32(hts + 4 * t) ^ G32(cols + 4 * t) * 31) * 16777619u;
    key ^= G32(A(0x23c998)) * 0x9e3779b9u;
    if (t_map_cur && key == t_map_key && ++n % 60) return;
    t_map_key = key; n = 0;
    double t0 = now_s();
    terrain_map *m = t_map_scan();
    if (!m) return;
    if (t_map_cur && t_map_same(m, t_map_cur)) { t_map_free(m); return; }
    if (t_map_cur) { const terrain_map *a = t_map_cur; int dh = 0, dc = 0;
        if (a->nh == m->nh) for (uint32_t k = 0; k < m->nh; k++) dh += memcmp(a->hb + (size_t)k * TM_B, m->hb + (size_t)k * TM_B, TM_B) != 0;
        if (a->nc == m->nc) for (uint32_t k = 0; k < m->nc; k++) dc += memcmp(a->cb + (size_t)k * TM_B, m->cb + (size_t)k * TM_B, TM_B) != 0;
        double off = m->htab[0] - a->htab[0], dev = 0; for (int k = 0; k < 256; k++) dev = fmax(dev, fabs(m->htab[k] - a->htab[k] - off));
        lg("terrain map: changed: tiles %d %d, height table %d (by %.0f, +-%.0f; [0] %.0f [255] %.0f), height blocks %d, colour blocks %d\n", memcmp(a->hi, m->hi, sizeof a->hi) != 0,
           memcmp(a->ci, m->ci, sizeof a->ci) != 0, memcmp(a->htab, m->htab, sizeof a->htab) != 0, off, dev, m->htab[0], m->htab[255], dh, dc); }
    m->version = t_map_cur ? t_map_cur->version + 1 : 1;
    lg("terrain map %u: %u height blocks, %u colour blocks (%.1f ms)\n", m->version, m->nh, m->nc, (now_s() - t0) * 1000);
    t_map_cur = m;
}
/* DBG_MAPSCAN=file writes the map out once (header, height table, palette, the tile numbers, the blocks) for
 * the debug picture; DBG_MAPSCAN_T: not before this many seconds */
static double env_dbl_dbg(const char *n) { const char *e = getenv(n); return e ? atof(e) : 0; }
static int t_map_dump(const char *path) {
    terrain_map *m = t_map_scan();
    if (!m) { static int said; if (!said++) lg("terrain map: not readable\n"); return 0; }
    FILE *f = fopen(path, "wb");
    if (f) {
        const uint8_t *pal = video_palette();
        fwrite("TGMAP1\0\0", 1, 8, f); fwrite(&m->nh, 4, 1, f); fwrite(&m->nc, 4, 1, f);
        fwrite(M + A(0x2626b0), 4, 256, f); fwrite(pal, 1, 768, f);
        fwrite(m->hi, 2, TM_T * TM_T, f); fwrite(m->ci, 2, TM_T * TM_T, f);
        fwrite(m->hb, TM_B, m->nh, f); fwrite(m->cb, TM_B, m->nc, f);
        fclose(f); lg("terrain map: %u height blocks, %u colour blocks, written to %s\n", m->nh, m->nc, path);
    }
    t_map_free(m);
    return 1;
}
/* fixes.txt: before v1.0 0xc94f0, the terrain of a view starts */
static unsigned t_dbg_frames;                      /* (DBG_VIEW: terrain starts since the last view) */
void terrain_frame(void) {
    t_row += 2; t_nrws = 0; t_dbg_frames++;
    if (terrain_mode == TERRAIN_SMOOTH) { t_cw_start(); t_cw_set_active(1); }
    t_sc_gen++; t_hts = G32(A(0x23c9b8)); t_htab = A(0x2626b0);
    { static int done; const char *e = getenv("DBG_MAPSCAN"); if (!done && e && now_s() >= env_dbl_dbg("DBG_MAPSCAN_T")) done = t_map_dump(e); }
    if (!t_ntab && terrain_mode == TERRAIN_SMOOTH && terrain_noise) t_noise_init();
    if (t_view_on) t_base = G32(A(0x23ca1c));    /* (the view's records were begun in terrain_view_setup: t_view_begin) */
    static int got; if (!got) { got = 1; t_edge = env_int(ENV_TERRAIN_EDGE, 3); if (t_edge < 1) t_edge = 1;
        { const char *f = getenv("DBG_MESH_FAR"); if (f) t_mesh_far = atof(f); }
        const char *e = env_str(ENV_TERRAIN_SHADE); if (e) t_shade_k = atof(e);
        e = getenv("DBG_SHADE_CELL"); if (e) t_shade_cell = atof(e);
        e = getenv("DBG_FADE"); if (e) sscanf(e, "%lf:%lf", &t_fade0, &t_fade1); }
}
/* The view's records (the full-colour layer, the cloud rows) begin at the view's setup: the cloud layer is drawn
 * before the terrain (0xd9c58 / 0xd9b30 before 0xc94f0 in 0xb24cc). */
static uint32_t t_crgen;                           /* (the view the cloud rows belong to) */
static struct { uint32_t gen; float a[4]; float hz; } t_crw[TG_CR];
static int t_ncr;
static int t_cltr_k;                               /* (this view's translucent clouds: their weight, 64ths; 0 none: t_cloud_row tr) */
static int t_cfog = -1;                            /* (the game's fog near the layer this frame: its level, 0x226110 + level * 256; -1 none: terrain_view_remap) */
static void t_view_begin(void) {
    t_view_on = 0; t_crgen++; t_ncr = 0; t_flat = 0; t_cltr_k = 0;
    { static int on = -1; if (on < 0) on = getenv("DBG_CLTR_ON") != NULL; if (on) G32(A(0x23c9a4)) = 1; }   /* (tests: the translucent layer as at TERRAIN_DETAIL HIGH, in a save made at a lower detail) */
    t_nrws = 0;                                    /* (the flat ground's rows have no terrain start, terrain_frame, to clear them) */
    if (terrain_mode == TERRAIN_SMOOTH && terrain_color) {
        if (!sq_px) sq_px = calloc(SQ_MAX, sizeof *sq_px);
        t_gen++; t_base = G32(A(0x23ca1c)); t_view_on = sq_px != NULL;
    }
}

/* ---------- clouds (tgvm.ini clouds) ----------
 * The cloud layer is a flat texture at one height (0x23ca30), 64 x 64 tiles of 64 x 64 texels (the tile table
 * 0x23c998: the map's "sky" file), drawn screen row by screen row (0xda388) like the terrain's rows: each row
 * routine (0xc3bf4 / 0xc3c68 / 0xc3cf4: 1, 2 or 4 pixels a step, 0x23ca50; 0xc3d84 / 0xc3e18 / 0xc3eb4 the same
 * through the haze table 0x222f10 + level 0x268c70) steps u, v (EAX, EDX; texel (u >> 13) & 63 of tile
 * (u >> 19) & 63, the same for v) by EBX, ECX across 0x23ca10 steps from the pixel [ESP + 4]; each takes the
 * texel nearest, so the clouds are blocks. clouds=smooth records every cloud pixel (its texture point) in the
 * full-colour layer, where it gets the four texels around it blended; with terrain_gpu the window's GPU draws
 * the layer itself from each row's texture points (t_crw). original leaves the game's pixels. */
const char *const clouds_names[2] = { "original", "smooth" };
int clouds_mode = CLOUDS_SMOOTH;
#define T_CLOUD 0x40                               /* (t_sq.haze: a cloud pixel, not the terrain) */
#define T_CLTR 0x60                                /* (t_sq.haze: T_CLOUD | T_NOPOINT, never both else: the translucent cloud layer over the ground, t_cloud_row tr) */
/* Just above the cloud layer (within 0x219a5c of it) the view setup 0xb24cc calls 0xc27c8 with a weight: it sets bit 0x400 of
 * 0x23ca18 and the blend tables 0x23c9ac (the cloud's texel: 0x21ab10 + k * 512) and 0x23c994 (the screen's pixel: the
 * same for 64 - k), draws the ground flat (0xc7d28, t_flat_row) and then the clouds over it with six other row routines
 * (0xc3f64 / 0xc4030 / 0xc4100: 1, 2, 4 pixels a step; 0xc41cc / 0xc42b0 / 0xc4388 through the haze table), same registers
 * as the cloud rows: each pixel becomes 0x22c410[W9ac[texel] + W994[the screen's pixel]] (k in 64ths of the cloud).
 * Unrecorded, those pixels no longer matched the ground's recorded value and the game's own picture showed through.
 * (tr): the row is recorded for the GPU's cloud layer and each pixel over this view's ground is marked T_CLTR with its
 * blended value: the GPU draws its ground there and the cloud layer over it k / 64 of the way. */
static void t_cloud_row(int det, int haze, int tr) {
    if (clouds_mode != CLOUDS_SMOOTH || !t_view_on || !sq_px) return;
    int32_t u = (int32_t)R.r[EAX], v = (int32_t)R.r[EDX], du = (int32_t)R.r[EBX], dv = (int32_t)R.r[ECX];
    uint32_t dst = G32(R.r[ESP] + 4), tiles = G32(A(0x23c998)), base = G32(A(0x23ca1c)), stride = G32(A(0x23c9ec));
    int n = (int)G32(A(0x23ca10)), step = 1 << det;
    if (!tiles || !stride || n <= 0 || n > T_COLS) return;
    if (getenv("DBG_CROWS")) { static double lt; static uint32_t lastt; if (tiles != lastt || now_s() - lt > 1) { lt = now_s(); lastt = tiles;
        lg("CROW tiles %#x 998 %#x det %d haze %d u %d v %d du %d dv %d dst %#x alt %d cloud %d\n", tiles, G32(A(0x23c998)), det, haze, (int)R.r[EAX], (int)R.r[EDX], du, dv, dst, (int)G32(A(0x23ca2c)), (int)G32(A(0x23ca30))); } }
    uint32_t q0 = dst - base;
    if (q0 >= SQ_MAX) return;
    uint32_t lev = haze ? G32(A(0x268c70)) & ~0xffu : 0;
    uint8_t hz = haze ? (uint8_t)((G32(A(0x268c70)) >> 8) + 1) : 0;
    int sy = (int)(q0 / stride), sx0 = (int)(q0 % stride);
    if (sy < TG_CR) {                              /* the row for the GPU: the texture point at square x (a pixel's middle) */
        double bu = (double)du / step, bv = (double)dv / step;
        t_crw[sy].gen = t_crgen; t_crw[sy].hz = hz;
        t_crw[sy].a[0] = (float)(u - (sx0 + step * 0.5) * bu); t_crw[sy].a[1] = (float)bu;
        t_crw[sy].a[2] = (float)(v - (sx0 + step * 0.5) * bv); t_crw[sy].a[3] = (float)bv;
        t_ncr++;
    }
    uint32_t wc = tr ? G32(A(0x23c9ac)) : 0, ws = tr ? G32(A(0x23c994)) : 0;
    if (tr) { int k = (int)((wc - A(0x21ab10)) >> 9); if (k > 0 && k < 64) t_cltr_k = k; }
    for (int i = 0; i < n; i++, u += du, v += dv) {
        uint32_t tile = ((uint32_t)(v >> 19) & 63) << 6 | ((uint32_t)(u >> 19) & 63), cell = ((uint32_t)(v >> 13) & 63) << 6 | ((uint32_t)(u >> 13) & 63);
        uint8_t val = G8(G32(tiles + 4 * tile) + cell);
        if (haze) val = G8(A(0x222f10) + lev + val);
        uint8_t under = 0;
        if (tr) {                                  /* (as the game: the step's first pixel on the screen, blended) */
            uint32_t sp = dst + (uint32_t)(i * step);
            under = G8(sp);
            uint8_t bl = G8(A(0x22c410) + (uint32_t)G16(wc + 2u * val) + (uint32_t)G16(ws + 2u * under));
            static int dbg = -1; if (dbg < 0) dbg = getenv("DBG_CLTR") != NULL;
            if (dbg) { static double lt; if (now_s() - lt > 0.5) { lt = now_s(); const uint8_t *pl = video_palette();
                lg("CLTR k %d texel %u (%u %u %u) under %u (%u %u %u) -> %u (%u %u %u)%c", t_cltr_k, val, pl[val * 3], pl[val * 3 + 1], pl[val * 3 + 2],
                   under, pl[under * 3], pl[under * 3 + 1], pl[under * 3 + 2], bl, pl[bl * 3], pl[bl * 3 + 1], pl[bl * 3 + 2], 10); } }
            val = bl;
        }
        for (int k = 0; k < step; k++) {
            uint32_t q = q0 + (uint32_t)(i * step + k);
            if (q >= SQ_MAX) break;
            t_sq *e = &sq_px[q];
            /* over this view's ground: the ground stays (its point for the GPU's terrain), the pixel marked translucent */
            if (tr && e->gen == t_gen && !(e->haze & T_CLOUD)) { e->val = val; e->haze = (e->haze & 0x1f) | T_CLTR; continue; }
            /* (the texture point at this pixel's middle, from the step's) */
            e->gen = t_gen; e->u = u + (int32_t)((k + 0.5 - step * 0.5) * du / step); e->v = v + (int32_t)((k + 0.5 - step * 0.5) * dv / step);
            e->light = 256; e->val = val; e->haze = hz | T_CLOUD;
        }
    }
}
/* The game's own column drawers (0xc32b0 plain, 0xc3334 through the haze table) still draw the rows that leave the
 * 256 x 256 map (0xcaa38 / 0xcaccc: the sea of a carrier mission) and, at the end of 0xc94f0, the sky above the terrain
 * (in the sky colour 0x236514). Their terrain pixels are recorded with no map point (T_NOPOINT), so the GPU may draw
 * its terrain over them (they were left to the game's blocky picture). EAX pixels from *[0x268c50] stepping EDX, in
 * the colour 0x268c74. */
#define T_NOPOINT 0x20
static void t_column(int haze) {
    if (!t_view_on || !sq_px || !terrain_gpu_ready) return;
    uint8_t col = G8(A(0x268c74));
    if (col == G8(A(0x236514))) return;            /* (the sky's fill) */
    int n = (int)R.r[EAX], pitch = (int)R.r[EDX];
    uint32_t p = G32(G32(A(0x268c50))), lev = haze ? G32(A(0x268c70)) & ~0xffu : 0;
    uint8_t val = haze ? G8(A(0x222f10) + lev + col) : col, hz = haze ? (uint8_t)((G32(A(0x268c70)) >> 8) + 1) : 0;
    for (int k = 0; k < n && k < 4096; k++, p += (uint32_t)pitch) {
        uint32_t q = p - t_base;
        if (q >= SQ_MAX) continue;
        t_sq *e = &sq_px[q];
        e->gen = t_gen; e->u = e->v = 0; e->light = 256; e->val = val; e->haze = hz | T_NOPOINT;
    }
}
/* The sea missions have no terrain: the view setup (0xb24cc) draws the ground as a flat plane at height 0 (0xc7d08 below
 * the cloud layer, 0xc7d28 above it, both through 0xc83c4 / 0xc7d48) with the map's colour texture. Each screen row is
 * one of six row routines: 0xc33d4 / 0xc3440 / 0xc34b4 (1, 2 or 4 pixels a step, the row inside the map: tiles
 * 0x23c990) and 0xc36d8 / 0xc37b0 / 0xc3874 (the same for rows that leave it: cells whose x and y differ in bit 14 take
 * the outer tiles 0x23c9bc / 0x23c9a0), each with the texture point u, v (EAX, EDX) stepping EBX, ECX across 0x23ca10
 * steps from the pixel [ESP + 4], like the cloud rows. None went through the terrain's rows, so the GPU knew no camera
 * and drew none of the sea (the game's blocky one stayed). Each row is now recorded (for the camera fit) and each of
 * its pixels with its map point, as the terrain's are; the view is marked flat so the GPU puts it at height 0. */
static uint8_t t_flat_texel(uint32_t u, uint32_t v, int out) {
    uint32_t cu = (u >> 13) & 0x7fff, cv = (v >> 13) & 0x7fff, tile = ((v >> 19) & 0xff) << 8 | ((u >> 19) & 0xff), cell = (cv & 63) << 6 | (cu & 63);
    if (out && ((cu ^ cv) & 0x4000)) return G8(G32(A(0x23c9a0)) + (uint32_t)G8(G32(A(0x23c9bc)) + tile) * 4096u + cell);
    return G8(G32(G32(A(0x23c990)) + 4 * tile) + cell);
}
static void t_flat_row(int det, int out, int haze) {
    if (terrain_mode != TERRAIN_SMOOTH) return;
    t_row_rec(haze); t_flat = 1;
    if (!t_view_on || !sq_px) return;
    int32_t u = (int32_t)R.r[EAX], v = (int32_t)R.r[EDX], du = (int32_t)R.r[EBX], dv = (int32_t)R.r[ECX];
    uint32_t dst = G32(R.r[ESP] + 4), base = G32(A(0x23ca1c));
    int n = (int)G32(A(0x23ca10)), step = 1 << det;
    if (n <= 0 || n > T_COLS || !G32(A(0x23c990))) return;
    uint32_t q0 = dst - base;
    if (q0 >= SQ_MAX) return;
    uint32_t lev = haze ? G32(A(0x268c70)) & ~0xffu : 0; uint8_t hz = haze ? (uint8_t)((G32(A(0x268c70)) >> 8) + 1) : 0;
    for (int i = 0; i < n; i++, u += du, v += dv) {
        uint8_t val = t_flat_texel((uint32_t)u, (uint32_t)v, out);
        if (haze) val = G8(A(0x222f10) + lev + val);
        for (int k = 0; k < step; k++) {
            uint32_t q = q0 + (uint32_t)(i * step + k);
            if (q >= SQ_MAX) break;
            t_sq *e = &sq_px[q];
            e->gen = t_gen; e->u = u + (int32_t)((k + 0.5 - step * 0.5) * du / step); e->v = v + (int32_t)((k + 0.5 - step * 0.5) * dv / step);
            e->light = 256; e->val = val; e->haze = hz;
        }
    }
}
void terrain_flat0(void) { t_flat_row(0, 0, 0); }
void terrain_flat1(void) { t_flat_row(1, 0, 0); }
void terrain_flat2(void) { t_flat_row(2, 0, 0); }
void terrain_flat0o(void) { t_flat_row(0, 1, 0); }
void terrain_flat1o(void) { t_flat_row(1, 1, 0); }
void terrain_flat2o(void) { t_flat_row(2, 1, 0); }
/* (the same through the haze table 0x222f10 + level 0x268c70: 0xc3534 / 0xc35c0 / 0xc3650, 0xc3948 / 0xc3a24 / 0xc3b04) */
void terrain_flat0h(void) { t_flat_row(0, 0, 1); }
void terrain_flat1h(void) { t_flat_row(1, 0, 1); }
void terrain_flat2h(void) { t_flat_row(2, 0, 1); }
void terrain_flat0oh(void) { t_flat_row(0, 1, 1); }
void terrain_flat1oh(void) { t_flat_row(1, 1, 1); }
void terrain_flat2oh(void) { t_flat_row(2, 1, 1); }
void terrain_column(void) { t_column(0); }
void terrain_column_haze(void) { t_column(1); }
/* fixes.txt: before each cloud row routine */
void cloud_row0(void) { t_cloud_row(0, 0, 0); }
void cloud_row1(void) { t_cloud_row(1, 0, 0); }
void cloud_row2(void) { t_cloud_row(2, 0, 0); }
void cloud_row0h(void) { t_cloud_row(0, 1, 0); }
void cloud_row1h(void) { t_cloud_row(1, 1, 0); }
void cloud_row2h(void) { t_cloud_row(2, 1, 0); }
/* the translucent ones, just above the layer (0xc3f64 ..., t_cloud_row) */
void cloud_trow0(void) { t_cloud_row(0, 0, 1); }
void cloud_trow1(void) { t_cloud_row(1, 0, 1); }
void cloud_trow2(void) { t_cloud_row(2, 0, 1); }
void cloud_trow0h(void) { t_cloud_row(0, 1, 1); }
void cloud_trow1h(void) { t_cloud_row(1, 1, 1); }
void cloud_trow2h(void) { t_cloud_row(2, 1, 1); }
/* the cloud texture's colour at (u, v), its four texels blended (as t_map_rgb, without light) */
static inline uint32_t t_cloud_rgb(int32_t u, int32_t v, uint32_t fog, const uint8_t *pal) {
    uint32_t tiles = G32(A(0x23c998));
    int32_t uu = u - 0x1000, vv = v - 0x1000;      /* (texel k covers [k, k + 1): its middle is k + 1/2) */
    const uint8_t *q[4];
    for (int k = 0; k < 4; k++) {
        int32_t a = uu + (k & 1) * 0x2000, b = vv + (k >> 1) * 0x2000;
        uint32_t tile = ((uint32_t)(b >> 19) & 63) << 6 | ((uint32_t)(a >> 19) & 63), cell = ((uint32_t)(b >> 13) & 63) << 6 | ((uint32_t)(a >> 13) & 63);
        int ci = G8(G32(tiles + 4 * tile) + cell); if (fog) ci = G8(fog + (uint32_t)ci); q[k] = pal + ci * 3;
    }
    uint32_t fu = ((uint32_t)uu >> 5) & 0xff, fv = ((uint32_t)vv >> 5) & 0xff;
    int32_t w[4] = { (int32_t)((256 - fu) * (256 - fv) >> 8), (int32_t)(fu * (256 - fv) >> 8), (int32_t)((256 - fu) * fv >> 8), (int32_t)(fu * fv >> 8) };
    uint32_t out = 0;
    for (int ch = 0; ch < 3; ch++) {
        int32_t s = 0; for (int k = 0; k < 4; k++) s += q[k][ch] * w[k];
        int32_t c8 = s >> 6; c8 += c8 >> 6; if (c8 > 255) c8 = 255;
        out = out << 8 | (uint32_t)c8;
    }
    return out;
}

/* a fraction (0..256) pulled towards 0 or 256 away from the middle: the dithered blend between two
 * cells covers 1/t_edge of the way (TG_TERRAIN_EDGE, default 3; 1 = dithered all the way) */
static int t_edge = 3;
static inline uint32_t t_sharp(uint32_t f) {
    int g = ((int)f - 128) * t_edge + 128;
    return (uint32_t)(g < 0 ? 0 : g > 256 ? 256 : g);
}
/* Procedural detail (tgvm.ini terrain_noise, default on): value noise fixed to the map (so it moves with the
 * ground, never with the screen), two octaves at 1/4 and 1/16 of a cell. It makes the edges between
 * cells' colours irregular, like rock and scrub, and roughens slopes in proportion to how steep the
 * cell already is (flat ground stays flat). */
int terrain_noise = 1;
static inline uint32_t t_hash(uint32_t x, uint32_t y, uint32_t s) {
    uint32_t h = x * 0x8da6b343u ^ y * 0xd8163841u ^ s * 0xcb1ab31fu;
    h ^= h >> 13; h *= 0x85ebca6bu; h ^= h >> 16;
    return h & 0xff;
}
/* the lattice's values, worked out once (hashing each corner on every call was most of the terrain's time):
 * 1024 x 1024 per seed slot, so the pattern repeats only every 256 cells at the coarse octave */
#define TN 1024
static void t_noise_init(void) {
    t_ntab = malloc((size_t)8 * TN * TN);
    if (!t_ntab) return;
    for (uint32_t sd = 0; sd < 8; sd++) for (uint32_t y = 0; y < TN; y++) for (uint32_t x = 0; x < TN; x++)
        t_ntab[((size_t)sd * TN + y) * TN + x] = (uint8_t)t_hash(x, y, sd);
}
static inline int t_vnoise(int32_t u, int32_t v, int shift, uint32_t seed) {   /* -128..127, grid 2^shift */
    if (!t_ntab) return 0;
    uint32_t x = ((uint32_t)u >> shift) & (TN - 1), y = ((uint32_t)v >> shift) & (TN - 1);
    uint32_t x1 = (x + 1) & (TN - 1), y1 = (y + 1) & (TN - 1);
    uint32_t fx = ((uint32_t)u >> (shift - 8)) & 0xff, fy = ((uint32_t)v >> (shift - 8)) & 0xff;
    fx = fx * fx * (768 - 2 * fx) >> 16; fy = fy * fy * (768 - 2 * fy) >> 16;   /* smoothstep */
    const uint8_t *n = t_ntab + (size_t)(seed & 7) * TN * TN;
    uint32_t a = n[y * TN + x], b = n[y * TN + x1], c = n[y1 * TN + x], d = n[y1 * TN + x1];
    uint32_t top = a * (256 - fx) + b * fx, bot = c * (256 - fx) + d * fx;
    return (int)((top * (256 - fy) + bot * fy) >> 16) - 128;
}
static inline int t_detail(int32_t u, int32_t v, uint32_t seed) {          /* -192..190 */
    return t_vnoise(u, v, 11, seed) + t_vnoise(u, v, 9, seed + 7) / 2;
}
static inline int t_pick(const t_mixc *m, uint32_t th) {   /* th in 0..65535 */
    return th < m->w[0] ? m->c[0] : th < m->w[1] ? m->c[1] : th < m->w[2] ? m->c[2] : m->c[3];
}
/* the map cell at (u, v): its tile (low byte across, high byte down) and place in the tile */
static inline void t_cell(int32_t u, int32_t v, uint32_t *tile, uint32_t *cell) {
    *tile = ((uint32_t)(v >> 19) & 0xff) << 8 | ((uint32_t)(u >> 19) & 0xff);
    *cell = ((uint32_t)(v >> 7) & 0xfc0) + ((uint32_t)(u >> 13) & 0x3f);
}
/* hillshade (TG_TERRAIN_SHADE: strength, default 1; 0 = none): a sun from the north-west, 40 degrees up;
 * a height step of t_shade_cell table units across a cell counts as a 45-degree slope (picked by eye on the
 * Grand Canyon: 4 times what the map's own units suggest looked right) */
/* the height of the cell at cell coordinates (x, y) (tiles of 64) */
static inline double t_hcell(uint32_t hts, uint32_t htab, int32_t x, int32_t y) {
    uint32_t tile = ((uint32_t)(y >> 6) & 0xff) << 8 | ((uint32_t)(x >> 6) & 0xff), cell = ((uint32_t)y & 63) << 6 | ((uint32_t)x & 63);
    return (int32_t)G32(htab + 4u * G8(G32(hts + 4 * tile) + cell));
}
/* the slope at a cell (central differences over its neighbours), from a cache of the cells seen lately: the
 * same cells come up step after step (8 height lookups each otherwise) */
#define T_SC 65536
static struct { uint32_t key, gen; float gx, gy; } t_sc[9][T_SC];   /* one per thread drawing columns (0 = the game's) */
                                                   /* (t_sc_gen, t_hts, t_htab: set per view, the map can change) */
static inline void t_slope(int32_t x, int32_t y, float *gx, float *gy, int w) {
    uint32_t key = ((uint32_t)y & 0x3fff) << 14 | ((uint32_t)x & 0x3fff), h = (key * 2654435761u) >> 16;
    if (t_sc[w][h].key != key || t_sc[w][h].gen != t_sc_gen) {
        t_sc[w][h].key = key; t_sc[w][h].gen = t_sc_gen;
        t_sc[w][h].gx = (float)((t_hcell(t_hts, t_htab, x + 1, y) - t_hcell(t_hts, t_htab, x - 1, y)) * 0.5);
        t_sc[w][h].gy = (float)((t_hcell(t_hts, t_htab, x, y + 1) - t_hcell(t_hts, t_htab, x, y - 1)) * 0.5);
    }
    *gx = t_sc[w][h].gx; *gy = t_sc[w][h].gy;
}
/* the light at a step of a row (worked out once a step, then blended down the column like the map point):
 * the detail as light and shade (terrain_noise) and the hillshade; 256 = as the map */
static int t_light(int32_t u, int32_t v, double shade, int w) {
    uint32_t fu = ((uint32_t)u >> 5) & 0xff, fv = ((uint32_t)v >> 5) & 0xff;
    int b = terrain_noise ? 256 + t_detail(u, v, 4) / 7 : 256;
    if (t_shade_k && shade > 0) {                  /* hillshade: light from the slope */
        /* the slope at each of the four cells by central differences over its neighbours, blended like the
         * colours: smooth across cell edges (one slope per cell gave bands) */
        int32_t cx = u >> 13, cy = v >> 13;
        float gx[4], gy[4];
        for (int k = 0; k < 4; k++) t_slope(cx + (k & 1), cy + (k >> 1), &gx[k], &gy[k], w);
        double a = fu / 256.0, bb = fv / 256.0;
        double sx = ((gx[0] * (1 - a) + gx[1] * a) * (1 - bb) + (gx[2] * (1 - a) + gx[3] * a) * bb) / t_shade_cell;
        double sy = ((gy[0] * (1 - a) + gy[1] * a) * (1 - bb) + (gy[2] * (1 - a) + gy[3] * a) * bb) / t_shade_cell;
        double nl = (-sx * t_sun[0] - sy * t_sun[1] + t_sun[2]) / sqrt(sx * sx + sy * sy + 1);
        double f = 1 + t_shade_k * shade * (nl - t_sun[2]);
        if (f < 0.35) f = 0.35;
        if (f > 1.6) f = 1.6;
        b = (int)(b * f);
    }
    return b;
}
/* the map's colour at (u, v), blended from the four cells around it, through the haze table if given,
 * times the light b (256 = 1); 8-bit r, g, b */
typedef struct { uint32_t key, fog; const uint8_t *q[4]; } t_cellc;   /* the last cell's four colours */
static inline uint32_t t_map_rgb(int32_t u, int32_t v, uint32_t cols, uint32_t fog, int b, const uint8_t *pal, t_cellc *cc) {
    uint32_t key = ((uint32_t)v >> 13) << 16 ^ ((uint32_t)u >> 13);
    const uint8_t **tm_q = cc->q;
    if (key != cc->key || fog != cc->fog) {        /* a new cell: its corners' colours */
        uint32_t t[4], c[4];
        t_cell(u, v, &t[0], &c[0]); t_cell(u + 0x2000, v, &t[1], &c[1]);
        t_cell(u, v + 0x2000, &t[2], &c[2]); t_cell(u + 0x2000, v + 0x2000, &t[3], &c[3]);
        for (int k = 0; k < 4; k++) { int ci = G8(G32(cols + 4 * t[k]) + c[k]); if (fog) ci = G8(fog + (uint32_t)ci); tm_q[k] = pal + ci * 3; }
        cc->key = key; cc->fog = fog;
    }
    uint32_t fu = ((uint32_t)u >> 5) & 0xff, fv = ((uint32_t)v >> 5) & 0xff;
    int32_t w[4] = { (int32_t)((256 - fu) * (256 - fv) >> 8), (int32_t)(fu * (256 - fv) >> 8), (int32_t)((256 - fu) * fv >> 8), (int32_t)(fu * fv >> 8) };
    int32_t rgb[3] = { 0, 0, 0 };
    for (int k = 0; k < 4; k++) { const uint8_t *q = tm_q[k]; rgb[0] += q[0] * w[k]; rgb[1] += q[1] * w[k]; rgb[2] += q[2] * w[k]; }   /* 6-bit << 8 */
    uint32_t out = 0;
    for (int ch = 0; ch < 3; ch++) {
        int32_t c8 = (rgb[ch] * b) >> 14;          /* 6-bit << 8, times b / 256, to 8 bits: >> (8 + 8 - 2) */
        c8 += c8 >> 6; if (c8 > 255) c8 = 255; if (c8 < 0) c8 = 0;
        out = out << 8 | (uint32_t)c8;
    }
    return out;
}
/* The rows of the view being drawn (for the camera, t_cam_fit): where each starts on the map, its step per
 * column, and its screen row for height 0 and per height unit (0x268c3c, 0x268c34). */
#define T_ROWS 4096
static struct { int32_t u, v, du, dv, y0, sc; uint8_t hz; } t_rws[T_ROWS];
/* A row's setting, shared by the threads that draw its columns (t_row_cols). */
typedef struct {
    int32_t u, v, du, dv, pitch, y0, scale;
    uint32_t hts, cols, htab, fog, row;
    int haze, mrow, ncols, color;
    uint8_t hz;
} t_rowctx;
/* the columns i0..i1-1 of a row (each column's tables and records are its own, so threads can share a row);
 * the row's highest y and the count of columns that reached the top are returned for summing */
static void t_row_cols(const t_rowctx *x, int i0, int i1, int wk, int32_t *ptop, int *pc40) {
    int32_t u = x->u + i0 * x->du, v = x->v + i0 * x->dv, du = x->du, dv = x->dv, pitch = x->pitch;
    int32_t y0 = x->y0, scale = x->scale, top = -0x100000; int c40 = 0;
    uint32_t hts = x->hts, cols = x->cols, htab = x->htab, fog = x->fog, row = x->row;
    int haze = x->haze, mrow = x->mrow, color = x->color; uint8_t hz = x->hz;
    for (int i = i0; i < i1; i++, u += du, v += dv) {
        /* the four cells around the step; fractions in 1/256 of a cell */
        uint32_t t[4], c[4];
        t_cell(u, v, &t[0], &c[0]); t_cell(u + 0x2000, v, &t[1], &c[1]);
        t_cell(u, v + 0x2000, &t[2], &c[2]); t_cell(u + 0x2000, v + 0x2000, &t[3], &c[3]);
        uint32_t fu = ((uint32_t)u >> 5) & 0xff, fv = ((uint32_t)v >> 5) & 0xff;
        uint32_t w[4] = { (256 - fu) * (256 - fv), fu * (256 - fv), (256 - fu) * fv, fu * fv };
        int64_t hsum = 0; int32_t hv[4], hmin = 0x7fffffff, hmax = -0x7fffffff;
        for (int k = 0; k < 4; k++) {
            hv[k] = (int32_t)G32(htab + 4u * G8(G32(hts + 4 * t[k]) + c[k]));
            hsum += (int64_t)hv[k] * w[k];
            if (hv[k] < hmin) hmin = hv[k];
            if (hv[k] > hmax) hmax = hv[k];
        }
        int32_t h = (int32_t)(hsum >> 16);
        if (terrain_noise && !mrow) h += (int32_t)((int64_t)(hmax - hmin) * t_vnoise(u, v, 11, 1) / 1024);   /* up to 1/8 of the slope's rise */
        int32_t y = y0 + (int32_t)(((int64_t)h * scale) >> 32);
        if (y > top) top = y;
        uint32_t yb_at = T_YBUF + 4u * (uint32_t)i;
        int32_t yb = (int32_t)G32(yb_at);
        if (y >= yb) continue;
        int32_t len = yb - y, n;
        if (y < 0) { c40++; G32(yb_at) = 0; if (yb == 0) continue; n = yb; }
        else { n = len; G32(yb_at) = (uint32_t)y; }
        t_mixc cur;
        if (color) {                               /* full colour: only the stand-in index (the cell's own colour) */
            cur.c[0] = cur.c[1] = cur.c[2] = cur.c[3] = G8(G32(cols + 4 * t[0]) + c[0]);
            cur.w[0] = cur.w[1] = cur.w[2] = 65535;
        } else {
            for (int k = 0; k < 4; k++) cur.c[k] = G8(G32(cols + 4 * t[k]) + c[k]);
            /* the colours' share: the fractions narrowed around the cell's middle (t_edge), so a near cell is
             * mostly its own colour with a dithered edge, not dithered all over */
            uint32_t gu, gv;
            if (terrain_noise) {                   /* the edges between colours made irregular */
                int nu = (int)fu + t_detail(u, v, 2) * 3 / 4, nv = (int)fv + t_detail(u, v, 3) * 3 / 4;
                gu = t_sharp((uint32_t)(nu < 0 ? 0 : nu > 256 ? 256 : nu)); gv = t_sharp((uint32_t)(nv < 0 ? 0 : nv > 256 ? 256 : nv));
            } else { gu = t_sharp(fu); gv = t_sharp(fv); }
            uint32_t cw[4] = { (256 - gu) * (256 - gv), gu * (256 - gv), (256 - gu) * gv, gu * gv };
            uint32_t run = 0;
            for (int k = 0; k < 3; k++) { run += cw[k]; cur.w[k] = (uint16_t)(run > 65535 ? 65535 : run); }   /* (th stays below 63489) */
        }
        const t_mixc *from = (col_row[i] == row - 1) ? &col_mix[i] : &cur;
        uint32_t p = G32(T_CPTR + 4u * (uint32_t)i);
        int32_t fu0 = u, fv0 = v;                  /* full colour: where on the map the piece starts (the row below's step) */
        if (color && col_row[i] == row - 1) { fu0 = col_u[i]; fv0 = col_v[i]; }
        /* the hillshade fades where a pixel covers much of a cell (far away): there it only flickered */
        double jump = color ? ((double)abs(u - fu0) + abs(v - fv0)) / len + abs(du) + abs(dv) : 0;
        double shade = jump < t_fade0 ? 1 : jump > t_fade1 ? 0 : (t_fade1 - jump) / (t_fade1 - t_fade0);
        int lb = color && !mrow ? t_light(u, v, shade, wk) : 256, lb0 = color && col_row[i] == row - 1 ? col_b[i] : lb;
        if (color) {
            /* full colour: the 256-colour pixel is replaced, so it is the cell's colour (no dither), and the
             * record's map point and light step along the piece by fixed amounts (no division a pixel) */
            uint8_t val = haze ? G8(fog + (uint32_t)cur.c[0]) : cur.c[0];
            int64_t su = ((int64_t)(u - fu0) << 16) / len, sv = ((int64_t)(v - fv0) << 16) / len, sl = ((int64_t)(lb - lb0) << 16) / len;
            int64_t au = ((int64_t)fu0 << 16) + su, av = ((int64_t)fv0 << 16) + sv, al = ((int64_t)lb0 << 16) + sl;
            for (int k = 0; k < n; k++, p += (uint32_t)pitch, au += su, av += sv, al += sl) {
                M[p] = val;
                uint32_t q = p - t_base;
                if (q >= SQ_MAX) continue;
                t_sq *e = &sq_px[q];
                e->gen = t_gen; e->u = (int32_t)(au >> 16); e->v = (int32_t)(av >> 16); e->light = (uint16_t)(al >> 16); e->val = val; e->haze = hz;
            }
        } else {
            int ystart = yb;                       /* screen row of the first pixel (drawn upward from yb - 1) */
            for (int k = 0; k < n; k++, p += (uint32_t)pitch) {
                int sy = ystart - 1 - k;
                uint32_t b = t_bayer[(sy & 3) * 4 + (i & 3)];             /* 0..15 */
                uint32_t th = b * 4096 + 2048;                              /* across: which cell */
                /* down: the row below's colours near the bottom of the piece, this row's at the top */
                uint32_t up = t_sharp((uint32_t)(k + 1) * 256 / (uint32_t)len) >> 4;   /* 0..16 */
                uint32_t b2 = t_bayer[((sy + 2) & 3) * 4 + ((i + 1) & 3)];
                int ci = t_pick(b2 < up ? &cur : from, th);
                M[p] = haze ? G8(fog + (uint32_t)ci) : (uint8_t)ci;
            }
        }
        if (color) { col_u[i] = u; col_v[i] = v; col_b[i] = lb; }
        G32(T_CPTR + 4u * (uint32_t)i) = p;
        col_mix[i] = cur; col_row[i] = row;
    }
    *ptop = top; *pc40 = c40;
}
/* The threads that share each row's columns: started once; between a view's first row and its end they
 * wait for rows by spinning (a row is a few hundred microseconds of work: waking threads for each would cost
 * more), otherwise they sleep. */
#define T_CW 8                                     /* threads drawing columns, this one included */
static int t_cw_n;                                 /* workers besides this thread (0: none) */
static volatile int t_cw_active;
static volatile unsigned t_cw_seq;
static volatile unsigned t_cw_claim[T_CW], t_cw_fin[T_CW];   /* the row (seq) each slice was taken for, finished for */
static t_rowctx t_cw_ctx;
static int32_t t_cw_top[T_CW]; static int t_cw_c40[T_CW];
/* a slice is done by whoever takes it first for the row: its worker, or this thread when the worker is late
 * (a worker that never came would otherwise have stopped the game) */
static int t_cw_take(int k, unsigned sq) {
    unsigned c = __atomic_load_n(&t_cw_claim[k], __ATOMIC_ACQUIRE);
    return c != sq && __atomic_compare_exchange_n(&t_cw_claim[k], &c, sq, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
static void t_cw_slice(int k) {
    int n = t_cw_n + 1, nc = t_cw_ctx.ncols;
    t_row_cols(&t_cw_ctx, nc * k / n, nc * (k + 1) / n, k, &t_cw_top[k], &t_cw_c40[k]);
}
#ifdef _WIN32
static HANDLE t_cw_wake;
#define T_PAUSE() YieldProcessor()
#else
static pthread_mutex_t t_cw_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t t_cw_cv = PTHREAD_COND_INITIALIZER;
#define T_PAUSE() __builtin_ia32_pause()
#endif
static void t_cw_loop(int k) {
    unsigned seen = 0;                             /* (not the current row: a thread that starts late still does its part) */
    for (;;) {
#ifdef _WIN32
        while (!__atomic_load_n(&t_cw_active, __ATOMIC_ACQUIRE)) WaitForSingleObject(t_cw_wake, 2);
#else
        pthread_mutex_lock(&t_cw_mx);
        while (!t_cw_active) pthread_cond_wait(&t_cw_cv, &t_cw_mx);
        pthread_mutex_unlock(&t_cw_mx);
#endif
        while (__atomic_load_n(&t_cw_active, __ATOMIC_ACQUIRE)) {
            unsigned sq = __atomic_load_n(&t_cw_seq, __ATOMIC_ACQUIRE);
            if (sq == seen) { T_PAUSE(); continue; }
            seen = sq;
            if (t_cw_take(k, sq)) { t_cw_slice(k); __atomic_store_n(&t_cw_fin[k], sq, __ATOMIC_RELEASE); }
        }
    }
}
#ifdef _WIN32
static DWORD WINAPI t_cw_thread(LPVOID a) { t_cw_loop((int)(intptr_t)a); return 0; }
#else
static void *t_cw_thread(void *a) { t_cw_loop((int)(intptr_t)a); return NULL; }
#endif
static void t_cw_start(void) {
    static int tried; if (tried) return; tried = 1;
#ifdef _WIN32
    t_cw_wake = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!t_cw_wake) return;
#endif
    int n = 0;
    for (int k = 1; k < T_CW; k++) {
#ifdef _WIN32
        if (!CreateThread(NULL, 0, t_cw_thread, (LPVOID)(intptr_t)k, 0, NULL)) break;
#else
        pthread_t th; if (pthread_create(&th, NULL, t_cw_thread, (void *)(intptr_t)k)) break; pthread_detach(th);
#endif
        n = k;
    }
    t_cw_n = n;
}
static void t_cw_set_active(int on) {
    if (!t_cw_n || t_cw_active == on) return;
#ifdef _WIN32
    __atomic_store_n(&t_cw_active, on, __ATOMIC_RELEASE);
    if (on) SetEvent(t_cw_wake); else ResetEvent(t_cw_wake);
#else
    pthread_mutex_lock(&t_cw_mx); __atomic_store_n(&t_cw_active, on, __ATOMIC_RELEASE);
    if (on) pthread_cond_broadcast(&t_cw_cv);
    pthread_mutex_unlock(&t_cw_mx);
#endif
}
/* a terrain row's place (the camera is fitted to them: t_cam_fit) */
static void t_row_rec(int haze) {
    if (t_nrws < T_ROWS) { t_rws[t_nrws].u = (int32_t)R.r[EAX]; t_rws[t_nrws].v = (int32_t)R.r[EDX]; t_rws[t_nrws].du = (int32_t)R.r[EBX]; t_rws[t_nrws].dv = (int32_t)R.r[ECX];
        t_rws[t_nrws].y0 = (int32_t)G32(A(0x268c3c)); t_rws[t_nrws].sc = (int32_t)G32(A(0x268c34));
        t_rws[t_nrws].hz = haze ? (uint8_t)((G32(A(0x268c70)) >> 8) + 1) : 0; t_nrws++; }
}
/* fixes.txt: before the rows that leave the map (v1.0 0xcaa38, 0xcaccc with haze: the game draws them with its column drawers,
 * t_column): recorded too, so the camera is known over the sea (with none of the map's own rows, the GPU drew no terrain there) */
void terrain_row_out(void) { if (terrain_mode == TERRAIN_SMOOTH) t_row_rec(0); }
void terrain_row_out_haze(void) { if (terrain_mode == TERRAIN_SMOOTH) t_row_rec(1); }
static int t_row_smooth(int haze) {
    int32_t u = (int32_t)R.r[EAX], v = (int32_t)R.r[EDX], du = (int32_t)R.r[EBX], dv = (int32_t)R.r[ECX];
    t_row_rec(haze);
    t_rowctx x;
    x.u = u; x.v = v; x.du = du; x.dv = dv;
    x.pitch = (G32(A(0x23c9d4)) & 2) ? (int32_t)G32(A(0x23c9ec)) : -(int32_t)G32(A(0x23c9ec));
    x.ncols = (int)G32(A(0x23ca10));
    if (x.ncols > T_COLS) x.ncols = T_COLS;
    x.hts = G32(A(0x23c9b8)); x.cols = G32(A(0x23c990)); x.htab = A(0x2626b0); x.fog = 0;
    x.y0 = (int32_t)G32(A(0x268c3c)); x.scale = (int32_t)G32(A(0x268c34));
    x.haze = haze;
    if (haze) x.fog = A(0x222f10) + (G32(A(0x268c70)) & ~0xffu);
    x.hz = haze ? (uint8_t)((G32(A(0x268c70)) >> 8) + 1) : 0;
    x.row = ++t_row;
    x.color = t_view_on;
    /* a row the mesh will cover (terrain_mesh: from 6000 map units to most of its reach): its pixels are only
     * the 256-colour stand-ins, so no detail and no light are worked out for it */
    double drow = t_camera.ok ? hypot(du, dv) * t_camera.f : 0;
    x.mrow = t_view_on && terrain_mesh && t_camera.ok && drow > 6000 && drow < t_mesh_far * 0.9;
    int32_t top = -0x100000; int c40 = 0;
    if (t_cw_n && t_cw_active && x.ncols >= 64) {  /* the columns shared out between the threads */
        t_cw_ctx = x;
        unsigned sq = __atomic_add_fetch(&t_cw_seq, 1, __ATOMIC_RELEASE);
        t_cw_slice(0);
        for (int k = 1, spins = 0; k <= t_cw_n; ) {
            if (__atomic_load_n(&t_cw_fin[k], __ATOMIC_ACQUIRE) == sq) { k++; continue; }
            if (++spins > 20000 && t_cw_take(k, sq)) { t_cw_slice(k); t_cw_fin[k] = sq; k++; continue; }   /* late: do it here */
            T_PAUSE();
        }
        for (int k = 0; k <= t_cw_n; k++) { if (t_cw_top[k] > top) top = t_cw_top[k]; c40 += t_cw_c40[k]; }
    } else t_row_cols(&x, 0, x.ncols, 0, &top, &c40);
    G32(A(0x268c40)) += (uint32_t)c40;
    G32(A(0x266c04)) = (uint32_t)top;
    if (haze) G32(A(0x268c50)) = T_CPTR + 4u * (uint32_t)x.ncols;  /* (0xca910 leaves its column pointer there) */
    return 1;
}
/* fixes.txt guards on the row routines: 1 = done here (the game's routine returns at once) */
int terrain_row(void) {
    if (terrain_mode != TERRAIN_SMOOTH || G32(A(0x23ca24)) != 0) return 0;
    return t_row_smooth(0);
}
int terrain_row_haze(void) {
    if (terrain_mode != TERRAIN_SMOOTH || G32(A(0x23ca24)) != 0 || G32(A(0x268c4c)) != A(0xc3334)) return 0;
    return t_row_smooth(1);
}

/* ---------- terrain_color: the terrain in full colour ----------
 * The game's picture has 256 colours. With terrain=smooth and terrain_color=on the row routine above
 * also works out each terrain pixel's colour in full (the cells' colours blended, not dithered) and
 * keeps it by the pixel's place in the buffer the terrain is drawn into, with the palette index it
 * wrote. When the view is finished (after 0xc2b74, which turns a banked scene onto the screen by a
 * table of row starts 0x238340 and column offsets 0x239ab0 into the square at 0x23ca1c), those pixels
 * are followed to their place on the screen. When the frame is shown, a screen pixel takes the full
 * colour if it still holds the index the terrain wrote there: aircraft, cockpit, HUD and smoke drawn
 * over it later are left alone. */
#define OV_W 1024
#define OV_H 768
/* four screens' worth, used in turn: one being built; one presented (0xb4ea8 is copying it to the video
 * memory); one on screen (the copy is done: the video memory holds it); one copied for the window
 * (snapshot, taken when the next copy starts, while the video memory still holds the frame on screen).
 * Pairing a picture with the overlay of another frame showed the next frame's changes as cracks. A
 * pixel's tag is the frame's stamp << 8 | the index it must hold. */
static uint64_t ov_px[4][OV_W * OV_H];              /* tag << 32 | colour */
static struct { int y0, x0, rows, cols, set; uint32_t stamp; } t_last;   /* (the last view's place in the picture: terrain_view_remap) */
static int ov_build = 0, ov_pend = -1, ov_pub = 1, ov_snap = 2, ov_dirty;
static volatile int ov_seen[4], ov_hold_set = -1;
static volatile uint32_t ov_hold_stamp;           /* (the frame found still on the screen, when no new one came: terrain_apply) */                    /* (terrain_apply: the set's frame was still on the screen when last looked at) */
static uint32_t ov_stamp = 1, ov_pend_stamp, ov_pub_stamp, ov_snap_stamp;    /* 0: nothing */
static double ov_pub_time, ov_snap_time;           /* an old one (menus, no flight) is not used */
static inline void ov_put(uint32_t y, uint32_t x, uint32_t rgb, uint8_t val) {
    if (y >= OV_H || x >= OV_W) return;
    ov_px[ov_build][y * OV_W + x] = (uint64_t)(ov_stamp << 8 | val) << 32 | rgb;   /* (ov_dirty is set once a view: a flag
                                                   * every worker wrote for every pixel cost more than the colours) */
}
/* The view is finished: each screen pixel of the view that shows a terrain pixel of this view gets its
 * colour, worked out here, in parallel over the rows (it is most of the work), and goes into the screen
 * picture being built. */
typedef struct {
    int kind;                                      /* 0: the colour pass (t_rows), 1: mesh rows (t_mesh_band) */
    int r0, r1, turned, cols, sky, gpu, gm;        /* (gm: terrain_gpu draws this frame) */
              /* (gpu: the GPU draws this view: its pixels carry their class; else class 0) */
    uint32_t pitch, f8, cmap, fogbase, screen, pos;  /* (pos: f8 in the frame: the buffer pointer is moved while widescreen centres a view's 2D parts, wide.c) */
    const uint32_t *rowtab, *coltab;
} t_job;
static void t_mesh_band(const t_job *j);
static void t_rows(const t_job *j) {
    if (j->kind == 1) { t_mesh_band(j); return; }
    const uint8_t *pal = video_palette();
    t_cellc cc = { 0xffffffffu, 0, { 0 } };
    uint32_t y0 = j->pos / j->pitch, x0 = j->pos % j->pitch;
    const uint32_t k1 = j->gpu ? 1u << 24 : 0, k2 = j->gpu ? 2u << 24 : 0;   /* (the classes, see t_job.gpu) */
    for (int r = j->r0; r < j->r1; r++) {
        for (int c = 0; c < j->cols; c++) {
            uint32_t q = j->turned ? j->rowtab[r] + j->coltab[c] : (uint32_t)r * j->pitch + (uint32_t)c;
            if (q >= SQ_MAX) continue;
            const t_sq *e = &sq_px[q];
            if (e->gen != t_gen) {
                /* not the terrain's nor the clouds': the sky the game left (class 3), where the GPU's terrain may stand
                 * higher or go on further than the game's rows; its own colour, so nothing changes without the GPU */
                /* (a view the GPU doesn't draw, as a picture-in-picture: class 0 over the main view's entries, whose sky
                 * matched its sky and had the main view's terrain and clouds drawn into it) */
                if (j->sky || (j->gm && !j->gpu)) { uint8_t now = M[j->screen + (uint32_t)r * j->pitch + (uint32_t)c]; const uint8_t *pp = pal + now * 3;
                    ov_put(y0 + (uint32_t)r, x0 + (uint32_t)c, (j->sky ? 3u << 24 : 0) | (uint32_t)(pp[0] << 2 | pp[0] >> 4) << 16 | (uint32_t)(pp[1] << 2 | pp[1] >> 4) << 8 | (uint32_t)(pp[2] << 2 | pp[2] >> 4), now); }
                continue;
            }
            uint32_t hz = e->haze & 0x1f, fog = hz ? j->fogbase + (hz - 1) * 256u : 0;
            if ((e->haze & T_CLTR) == T_CLTR) {     /* the translucent clouds over the ground: the game's blend; class 4 for the GPU */
                const uint8_t *pp = pal + e->val * 3;
                ov_put(y0 + (uint32_t)r, x0 + (uint32_t)c, (j->gpu ? 4u << 24 : 0) | (uint32_t)(pp[0] << 2 | pp[0] >> 4) << 16 | (uint32_t)(pp[1] << 2 | pp[1] >> 4) << 8 | (uint32_t)(pp[2] << 2 | pp[2] >> 4), e->val);
                continue;
            }
            if (e->haze & T_NOPOINT) {              /* terrain the game's own column drawer put there: its own colour, class 1 */
                const uint8_t *pp = pal + e->val * 3;
                ov_put(y0 + (uint32_t)r, x0 + (uint32_t)c, k1 | (uint32_t)(pp[0] << 2 | pp[0] >> 4) << 16 | (uint32_t)(pp[1] << 2 | pp[1] >> 4) << 8 | (uint32_t)(pp[2] << 2 | pp[2] >> 4), e->val);
                continue;
            }
            if (e->haze & T_CLOUD) {                /* a cloud pixel: its texels blended; class 2 (alpha) for the GPU */
                ov_put(y0 + (uint32_t)r, x0 + (uint32_t)c, t_cloud_rgb(e->u, e->v, fog, pal) | k2, e->val);
                continue;
            }
            /* the index to keep: the one the columns wrote, or for a mesh pixel (which can cover sky) what the
             * screen holds after the turn */
            uint8_t now = e->haze & 0x80 ? M[j->screen + (uint32_t)r * j->pitch + (uint32_t)c] : e->val;
            ov_put(y0 + (uint32_t)r, x0 + (uint32_t)c, t_map_rgb(e->u, e->v, j->cmap, fog, e->light, pal, &cc) | k1, now);
        }
    }
}
/* a few worker threads, started once, that each take a share of the rows (starting threads for every
 * view cost a millisecond or more a frame) */
#define T_THREADS 8
static t_job t_jobs[T_THREADS];
static volatile int t_pool_n;                      /* workers running (0: no pool, everything here) */
#ifdef _WIN32
static HANDLE t_go[T_THREADS], t_done[T_THREADS];
static DWORD WINAPI t_worker(LPVOID a) {
    int k = (int)(intptr_t)a;
    for (;;) { WaitForSingleObject(t_go[k], INFINITE); t_rows(&t_jobs[k]); SetEvent(t_done[k]); }
    return 0;
}
static void t_pool_start(void) {
    int n = 0;
    for (int k = 1; k < T_THREADS; k++) {
        t_go[k] = CreateEvent(NULL, FALSE, FALSE, NULL); t_done[k] = CreateEvent(NULL, FALSE, FALSE, NULL);
        if (!t_go[k] || !t_done[k] || !CreateThread(NULL, 0, t_worker, (LPVOID)(intptr_t)k, 0, NULL)) break;
        n = k;
    }
    t_pool_n = n;
}
static void t_pool_run(int n) {
    for (int k = 1; k <= n; k++) SetEvent(t_go[k]);
    t_rows(&t_jobs[0]);
    for (int k = 1; k <= n; k++) while (WaitForSingleObject(t_done[k], 1000) == WAIT_TIMEOUT) lg("terrain: colour worker %d is late%c", k, 10);
}
#else
static pthread_mutex_t t_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t t_cv_go = PTHREAD_COND_INITIALIZER, t_cv_done = PTHREAD_COND_INITIALIZER;
static unsigned t_round; static int t_left;
static void *t_worker(void *a) {
    int k = (int)(intptr_t)a; unsigned seen = 0;
    for (;;) {
        pthread_mutex_lock(&t_mx);
        while (t_round == seen) pthread_cond_wait(&t_cv_go, &t_mx);
        seen = t_round; pthread_mutex_unlock(&t_mx);
        t_rows(&t_jobs[k]);
        pthread_mutex_lock(&t_mx); if (--t_left == 0) pthread_cond_signal(&t_cv_done); pthread_mutex_unlock(&t_mx);
    }
    return NULL;
}
static void t_pool_start(void) {
    int n = 0;
    for (int k = 1; k < T_THREADS; k++) { pthread_t th; if (pthread_create(&th, NULL, t_worker, (void *)(intptr_t)k)) break; pthread_detach(th); n = k; }
    t_pool_n = n;
}
static void t_pool_run(int n) {
    pthread_mutex_lock(&t_mx); t_left = n; t_round++; pthread_cond_broadcast(&t_cv_go); pthread_mutex_unlock(&t_mx);
    t_rows(&t_jobs[0]);
    pthread_mutex_lock(&t_mx); while (t_left > 0) pthread_cond_wait(&t_cv_done, &t_mx); pthread_mutex_unlock(&t_mx);
}
#endif
static void t_rows_parallel(t_job *base, int rows) {
    if (rows <= 0) return;
    static int started;
    if (!started) { started = 1; t_pool_start(); }
    int n = rows < 64 ? 0 : t_pool_n;              /* workers besides this thread */
    for (int k = 0; k <= n; k++) { t_jobs[k] = *base; t_jobs[k].r0 = rows * k / (n + 1); t_jobs[k].r1 = rows * (k + 1) / (n + 1); }
    if (n) t_pool_run(n); else t_rows(&t_jobs[0]);
}
/* The view's camera, worked out from its rows. The rows are lines across the map at growing distance:
 * a row's step per column is proportional to its distance d, and its middle column's map point is the
 * camera's position plus d along the view direction. So, with s = the step's length, a straight-line fit of
 * the middle points against s gives the camera position (s = 0) and the direction times the focal length
 * (in columns). A row's screen y is y0 + h * sc / 2^32 with y0 = a + b / d and sc = k / d. */
static void t_cam_fit(void) {
    t_cam c = { 0 };
    int n = t_nrws;
    double mid = (double)G32(A(0x23c9cc));         /* the middle column */
    if (n < 8) { t_camera = c; return; }
    /* Near the camera a row's step is a few map units a column, and the game keeps it as a whole number: up to 8%
     * off, and its columns drift from the row's true line. Those rows are left out of the fit (a step of 256 units or
     * more is within 0.2%), and each row's distance is taken from its first point, which the game works out exactly. */
    double smin = 0;                               /* (the largest of 2048, 256, 0 that leaves 8 rows) */
    for (int k = 0; k < 2 && !smin; k++) { double lim = k ? 256 : 2048; int nf = 0; for (int i = 0; i < n; i++) nf += hypot(t_rws[i].du, t_rws[i].dv) >= lim; if (nf >= 8) smin = lim; }
    /* (a straight-line fit on values taken from their means: the map's coordinates run to 10^8 and the sums of
     * squares lost the camera by 2-3 columns on mission 1's airfield) */
    double S0 = 0, ms = 0, mx = 0, my = 0;
    for (int i = 0; i < n; i++) {
        double s = hypot(t_rws[i].du, t_rws[i].dv);
        if (s < smin) continue;
        S0 += 1; ms += s; mx += t_rws[i].u + mid * t_rws[i].du; my += t_rws[i].v + mid * t_rws[i].dv;
    }
    if (S0 < 2) { t_camera = c; return; }
    ms /= S0; mx /= S0; my /= S0;
    double SS = 0, SX = 0, SY = 0;
    for (int i = 0; i < n; i++) {
        double s = hypot(t_rws[i].du, t_rws[i].dv);
        if (s < smin) continue;
        double ds = s - ms, qx = t_rws[i].u + mid * t_rws[i].du - mx, qy = t_rws[i].v + mid * t_rws[i].dv - my;
        SS += ds * ds; SX += ds * qx; SY += ds * qy;
    }
    if (SS < 1e-9) { t_camera = c; return; }
    double gx = SX / SS, gy = SY / SS;
    c.cx = mx - gx * ms; c.cy = my - gy * ms;
    /* The rows run square to the view direction, so the true direction has no part along them; what the fit finds
     * along them is the middle column 0x23c9cc being off the true centre (by about 3 columns in mission 1's outside
     * view, which bent the rows by up to 2.6 columns at their ends). Take it out and move the centre instead. */
    double ax = 0, ay = 0;
    for (int i = 0; i < n; i++) { double s = hypot(t_rws[i].du, t_rws[i].dv); if (s >= smin && s > 0) { ax += t_rws[i].du / s; ay += t_rws[i].dv / s; } }
    double al = hypot(ax, ay), along = 0;
    if (al > 0) { ax /= al; ay /= al; along = gx * ax + gy * ay; gx -= along * ax; gy -= along * ay; }
    mid -= along;
    c.f = hypot(gx, gy); if (c.f < 1e-6) { t_camera = c; return; }
    c.fx = gx / c.f; c.fy = gy / c.f; c.rx = -c.fy; c.ry = c.fx;
    if (t_rws[0].du * c.rx + t_rws[0].dv * c.ry < 0) { c.rx = -c.rx; c.ry = -c.ry; }
    c.ccol = mid;
    /* vertical: y0 against 1/d, and sc * d */
    double T0 = 0, T1 = 0, T2 = 0, Z0 = 0, Z1 = 0, K = 0;
    for (int i = 0; i < n; i++) {
        double d = hypot(t_rws[i].du, t_rws[i].dv) * c.f, id = 1 / d;
        T0 += 1; T1 += id; T2 += id * id; Z0 += t_rws[i].y0; Z1 += t_rws[i].y0 * id; K += (double)t_rws[i].sc * d;
    }
    double dt = T0 * T2 - T1 * T1;
    if (fabs(dt) < 1e-30) { t_camera = c; return; }
    c.b = (T0 * Z1 - T1 * Z0) / dt; c.a = (Z0 - c.b * T1) / T0; c.k = K / n;
    /* how well the horizontal fits: the rows' own points through it (columns, mean absolute error) */
    double e = 0; int ne = 0;
    for (int i = 0; i < n; i += 4) for (int col = 0; col < 900; col += 150) {
        if (hypot(t_rws[i].du, t_rws[i].dv) < smin) continue;
        double px = t_rws[i].u + col * (double)t_rws[i].du - c.cx, py = t_rws[i].v + col * (double)t_rws[i].dv - c.cy;
        double d = px * c.fx + py * c.fy, l = px * c.rx + py * c.ry;
        if (d <= 0) continue;
        e += fabs(c.ccol + c.f * l / d - col); ne++;
    }
    c.resid = ne ? e / ne : 0;
    if (getenv("DBG_FITROWS")) { static int k; if (k++ % 120 == 0) {   /* (each row's worst column error, near to far) */
        char b[2000]; int o = 0;
        for (int i = 0; i < n && o < 1900; i += (n > 60 ? n / 60 : 1)) {
            double w = 0; for (int col = 0; col < 850; col += 85) {
                double px = t_rws[i].u + col * (double)t_rws[i].du - c.cx, py = t_rws[i].v + col * (double)t_rws[i].dv - c.cy;
                double d = px * c.fx + py * c.fy, l = px * c.rx + py * c.ry;
                if (d > 0) w = fmax(w, fabs(c.ccol + c.f * l / d - col)); }
            double e0, e1; { double px = t_rws[i].u - c.cx, py = t_rws[i].v - c.cy, d = px * c.fx + py * c.fy; e0 = c.ccol + c.f * (px * c.rx + py * c.ry) / d; }
            { double px = t_rws[i].u + 850.0 * t_rws[i].du - c.cx, py = t_rws[i].v + 850.0 * t_rws[i].dv - c.cy, d = px * c.fx + py * c.fy; e1 = c.ccol + c.f * (px * c.rx + py * c.ry) / d - 850; }
            o += snprintf(b + o, sizeof b - o, " %d:%.1f[%+.1f,%+.1f]/%.0f", i, w, e0, e1, hypot(t_rws[i].du, t_rws[i].dv));
        }
        lg("FITROWS%s\n", b); } }
    /* The vertical is the rows' own: their screen y for height 0 and per height, by distance, in a table that
     * t_proj interpolates (in 1/d). (A formula a + b/d only held in level flight: nose up on the runway it was
     * 7-30 pixels out and the mesh drew a wall across the view.) */
    t_nvt = 0;
    for (int i = 0; i < n && t_nvt < T_ROWS; i++) {
        double d = (t_rws[i].u - c.cx) * c.fx + (t_rws[i].v - c.cy) * c.fy;   /* (the row's first point: exact) */
        if (d <= 0) continue;
        t_vt[t_nvt].d = d; t_vt[t_nvt].y0 = t_rws[i].y0; t_vt[t_nvt].sc = t_rws[i].sc / 4294967296.0; t_vt[t_nvt].hz = t_rws[i].hz; t_nvt++;
    }
    qsort(t_vt, (size_t)t_nvt, sizeof *t_vt, t_vt_cmp);
    c.ok = n >= 16 && ne > 8 && c.resid < 3 && t_nvt >= 16;   /* (a poor fit, e.g. the camera on the ground after a crash: no mesh) */
    t_camera = c;
    if (getenv("DBG_FIT")) { static int k; if (k++ % 60 == 0) lg("FIT rows=%d cam=(%.0f,%.0f) dir=(%.3f,%.3f) f=%.1f a=%.1f b=%.4g k=%.4g resid=%.3f%c",
        n, c.cx, c.cy, c.fx, c.fy, c.f, c.a, c.b, c.k, c.resid, 10); }
}

/* ---------- terrain_mesh: the near terrain as triangles ----------
 * Near the aircraft the game's terrain is columns standing on rows of samples; there the map's cells are
 * drawn instead as two triangles each, with the camera worked out from the rows (t_cam_fit, which also
 * gives the game's own screen position for every map point and height, so the triangles sit where the
 * columns were). They go into the full-colour layer: each pixel the record of the map point it shows
 * (found by interpolating the map position across the triangle, perspective-correct) and the light at
 * its corners. Beyond t_mesh_far (where a cell is a few pixels) the columns stay. */
int terrain_mesh = 1;
static double t_mesh_far = 7e5;                    /* map units */
static float *t_zb;                                /* 1 / distance per pixel of the square: nearest wins */
static uint32_t t_zgen_sq;
static uint32_t *t_zgen;
typedef struct { double x, y, iz, uz, vz, lz; } t_vtx;    /* screen x, y; 1/d; u/d; v/d; light/d */
static int t_proj(const t_cam *c, double u, double v, double h, t_vtx *o) {
    double px = u - c->cx, py = v - c->cy;
    double d = px * c->fx + py * c->fy, l = px * c->rx + py * c->ry;
    if (d < 4096 || d < t_vt[0].d * 0.98 || d > t_vt[t_nvt - 1].d * 1.02) return 0;   /* (outside the rows: the columns keep it) */
    o->x = c->ccol + c->f * l / d;
    int lo = 0, hi = t_nvt - 1;                    /* the rows on either side */
    while (hi - lo > 1) { int m = (lo + hi) / 2; if (t_vt[m].d <= d) lo = m; else hi = m; }
    double t = t_vt[hi].d > t_vt[lo].d ? (1 / d - 1 / t_vt[lo].d) / (1 / t_vt[hi].d - 1 / t_vt[lo].d) : 0;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    double y0 = t_vt[lo].y0 + (t_vt[hi].y0 - t_vt[lo].y0) * t, sc = t_vt[lo].sc * t_vt[lo].d * (1 - t) / d + t_vt[hi].sc * t_vt[hi].d * t / d;
    o->y = y0 + sc * h;
    o->iz = 1 / d; o->uz = u / d; o->vz = v / d;
    return 1;
}
static void t_tri(const t_vtx *a, const t_vtx *b, const t_vtx *c, int W, int ya, int yb, uint32_t stride, uint8_t hz) {
    const t_vtx *v[3] = { a, b, c };
    for (int i = 0; i < 2; i++) for (int k = 0; k < 2 - i; k++)     /* by y */
        if (v[k]->y > v[k + 1]->y) { const t_vtx *t = v[k]; v[k] = v[k + 1]; v[k + 1] = t; }
    double area = (v[1]->x - v[0]->x) * (v[2]->y - v[0]->y) - (v[2]->x - v[0]->x) * (v[1]->y - v[0]->y);
    if (fabs(area) < 1e-9) return;
    int y0 = (int)ceil(v[0]->y - 0.5), y1 = (int)ceil(v[2]->y - 0.5) - 1;
    if (y0 < ya) y0 = ya;
    if (y1 >= yb) y1 = yb - 1;
    for (int y = y0; y <= y1; y++) {
        double sy = y + 0.5;
        /* the edges at this row: the long one (0-2) and the short one on this side (0-1 or 1-2) */
        double t02 = (sy - v[0]->y) / (v[2]->y - v[0]->y);
        double xa = v[0]->x + (v[2]->x - v[0]->x) * t02;
        const t_vtx *p, *q; double tt;
        if (sy < v[1]->y) { p = v[0]; q = v[1]; } else { p = v[1]; q = v[2]; }
        tt = q->y != p->y ? (sy - p->y) / (q->y - p->y) : 0;
        double xb = p->x + (q->x - p->x) * tt;
        double iza = v[0]->iz + (v[2]->iz - v[0]->iz) * t02, izb = p->iz + (q->iz - p->iz) * tt;
        double uza = v[0]->uz + (v[2]->uz - v[0]->uz) * t02, uzb = p->uz + (q->uz - p->uz) * tt;
        double vza = v[0]->vz + (v[2]->vz - v[0]->vz) * t02, vzb = p->vz + (q->vz - p->vz) * tt;
        double lza = v[0]->lz + (v[2]->lz - v[0]->lz) * t02, lzb = p->lz + (q->lz - p->lz) * tt;
        if (xa > xb) { double t; t = xa; xa = xb; xb = t; t = iza; iza = izb; izb = t; t = uza; uza = uzb; uzb = t;
                       t = vza; vza = vzb; vzb = t; t = lza; lza = lzb; lzb = t; }
        int x0 = (int)ceil(xa - 0.5), x1 = (int)ceil(xb - 0.5) - 1;
        if (x0 < 0) x0 = 0;
        if (x1 >= W) x1 = W - 1;
        double dx = xb - xa;
        for (int x = x0; x <= x1; x++) {
            double t = dx > 1e-9 ? (x + 0.5 - xa) / dx : 0;
            double iz = iza + (izb - iza) * t;
            uint32_t qd = (uint32_t)y * stride + (uint32_t)x;
            if (qd >= SQ_MAX) continue;
            if (t_zgen[qd] == t_zgen_sq && t_zb[qd] >= iz) continue;
            t_zgen[qd] = t_zgen_sq; t_zb[qd] = (float)iz;
            t_sq *e = &sq_px[qd];
            double d = 1 / iz;
            e->gen = t_gen; e->u = (int32_t)((uza + (uzb - uza) * t) * d); e->v = (int32_t)((vza + (vzb - vza) * t) * d);
            double li = (lza + (lzb - lza) * t) * d;
            e->light = (uint16_t)(li < 0 ? 0 : li > 60000 ? 60000 : li); e->haze = hz | 0x80;
        }
    }
}
/* the vertex grid of the cells in reach (worked out once, then rasterised in bands of rows by the workers) */
static t_vtx *t_mv; static char *t_mok; static int t_mnx, t_mny, t_mW, t_mH; static uint32_t t_mstride;
static uint8_t t_mhz; static double t_mhzd;
static void t_mesh_band(const t_job *j) {
    for (int gy = 0; gy + 1 < t_mny; gy++) {
        const t_vtx *ra = t_mv + (size_t)gy * t_mnx, *rb = ra + t_mnx;
        const char *oa = t_mok + (size_t)gy * t_mnx, *ob = oa + t_mnx;
        for (int i = 0; i + 1 < t_mnx; i++) {
            if (!oa[i] || !oa[i + 1] || !ob[i] || !ob[i + 1]) continue;
            /* (a cell wholly outside the band is skipped cheaply) */
            double ymin = ra[i].y, ymax = ra[i].y;
            const t_vtx *q[3] = { &ra[i + 1], &rb[i], &rb[i + 1] };
            for (int k = 0; k < 3; k++) { if (q[k]->y < ymin) ymin = q[k]->y; if (q[k]->y > ymax) ymax = q[k]->y; }
            if (ymax < j->r0 - 1 || ymin > j->r1 + 1) continue;
            uint8_t hz = 1 / ra[i].iz >= t_mhzd ? t_mhz : 0;
            t_tri(&ra[i], &ra[i + 1], &rb[i], t_mW, j->r0, j->r1, t_mstride, hz);
            t_tri(&ra[i + 1], &rb[i + 1], &rb[i], t_mW, j->r0, j->r1, t_mstride, hz);
        }
    }
}
static void t_mesh(void) {
    const t_cam *c = &t_camera;
    int turned = G32(A(0x23ca5c)) == 0;
    int W = (int)G32(A(0x23ca20)), H = (int)G32(A(0x23c9c4));
    uint32_t stride = turned ? G32(A(0x23ca38)) : G32(A(0x219b1c));
    if (W <= 0 || H <= 0 || !stride) return;
    if (!t_zb) { t_zb = malloc(SQ_MAX * sizeof *t_zb); t_zgen = calloc(SQ_MAX, sizeof *t_zgen); }
    if (!t_zb || !t_zgen) return;
    t_zgen_sq++;
    /* the cells in reach: a wedge from the camera along the view direction, its bounding box in cells */
    double half = (c->ccol + 8) / c->f, dfar = t_mesh_far, cell = 8192.0;
    double ex[4], ey[4];
    ex[0] = c->cx; ey[0] = c->cy;
    for (int k = 0; k < 2; k++) {
        double sgn = k ? 1 : -1;
        ex[1 + k] = c->cx + (c->fx + sgn * half * c->rx) * dfar; ey[1 + k] = c->cy + (c->fy + sgn * half * c->ry) * dfar;
    }
    ex[3] = c->cx + c->fx * dfar; ey[3] = c->cy + c->fy * dfar;
    double minx = ex[0], maxx = ex[0], miny = ey[0], maxy = ey[0];
    for (int k = 1; k < 4; k++) { if (ex[k] < minx) minx = ex[k]; if (ex[k] > maxx) maxx = ex[k]; if (ey[k] < miny) miny = ey[k]; if (ey[k] > maxy) maxy = ey[k]; }
    int cx0 = (int)floor(minx / cell) - 1, cx1 = (int)floor(maxx / cell) + 1, cy0 = (int)floor(miny / cell) - 1, cy1 = (int)floor(maxy / cell) + 1;
    int nx = cx1 - cx0 + 2, ny = cy1 - cy0 + 2;
    if ((long)nx * ny > 400000) return;            /* (a guard: never more than this many cells) */
    /* the haze: the nearest hazed row's level, from its distance on */
    t_mhz = 0; t_mhzd = 1e30;
    for (int i = 0; i < t_nrws; i++) if (t_rws[i].hz) { double d = hypot(t_rws[i].du, t_rws[i].dv) * c->f; if (d < t_mhzd) { t_mhzd = d; t_mhz = t_rws[i].hz; } }
    static size_t cap;
    if ((size_t)nx * ny > cap) { free(t_mv); free(t_mok); cap = (size_t)nx * ny; t_mv = malloc(cap * sizeof *t_mv); t_mok = malloc(cap); }
    if (!t_mv || !t_mok) { cap = 0; return; }
    for (int gy = 0; gy < ny; gy++) for (int i = 0; i < nx; i++) {
        int cx = cx0 + i, cy = cy0 + gy;
        size_t k = (size_t)gy * nx + i;
        double u = cx * cell, v = cy * cell;
        double px = u - c->cx, py = v - c->cy, d = px * c->fx + py * c->fy;
        t_mok[k] = 0;
        if (d > dfar * 1.05 || d < 4096 || fabs(px * c->rx + py * c->ry) > (half + 0.2) * d + 2 * cell) continue;
        if (!t_proj(c, u, v, t_hcell(t_hts, t_htab, cx, cy), &t_mv[k])) continue;
        double sh = d < dfar * 0.6 ? 1 : (dfar - d) / (dfar * 0.4); if (sh < 0) sh = 0;
        t_mv[k].lz = t_light((int32_t)u, (int32_t)v, sh, 0) * t_mv[k].iz;
        t_mok[k] = 1;
    }
    t_mnx = nx; t_mny = ny; t_mW = W; t_mH = H; t_mstride = stride;
    t_job j = { 0 }; j.kind = 1;
    t_rows_parallel(&j, H);
}
/* ---------- terrain_gpu: what the window needs to draw the terrain itself ----------
 * Per frame (in the same four turns as the full-colour pixels, so the window pairs it with its picture) the
 * main 3D view's camera, its vertical table, the turn from the square to the frame, the haze tables and the
 * palette; the map is t_map_cur. The pixels the GPU may cover are the terrain's own (terrain_apply marks
 * them in the picture's alpha). */
int terrain_gpu = 1;
/* terrain_3d (with terrain_gpu): the GPU places the terrain with the engine's own 3D camera, as the aircraft and runways
 * are drawn (the game's terrain rows are only true perspective looking level, and rounded); off: placed as the rows have it */
int terrain_3d = 1;
const char *const fog_names[2] = { "ahead", "distance" };
int fog_mode = 0;
/* terrain_distance: the GPU draws the terrain past the game's last row (into the sky the game left) out to 2 or 3 times
 * its distance, the fog stretched by as much; original keeps the game's distance and outline */
const char *const terrain_distance_names[3] = { "original", "far", "farthest" };
int terrain_distance = 1;
volatile int terrain_gpu_ready;                    /* the window's GPU draws it (terrain_gpu_win.c) */
#define T_GPU (terrain_gpu && terrain_gpu_ready && terrain_mesh)
static terrain_gview t_gv[4];
/* The cloud layer in true 3D (with terrain_3d): a flat plane at one height, seen through the engine's own camera, so it
 * holds still as the view banks (drawn from the game's rows it moved with them: each row's texture points are whole
 * steps, and the rows themselves follow the game's own cloud horizon). Its texture is the map's units plus an offset
 * (the clouds drift): the height and the offset are fitted to the game's cloud rows of this view, each row's points
 * put back through the camera onto the plane. Height: the one that leaves the least spread in the offsets (golden
 * section), smoothed over frames; the offset: their mean, wrapped to the texture's repeat (2^25 units). */
static void t_cloud_plane(terrain_gview *g, int cols) {
    g->cl3d = 0;
    if (getenv("DBG_CLPLANE") && atoi(getenv("DBG_CLPLANE")) > 1 && (!t_ncr || !g->e3ok)) lg("CLPLANE none rows %d e3 %d alt %d cloud %d\n", t_ncr, g->e3ok, g->alt, g->cloud_alt);
    if (!g->e3ok || g->cloud_alt <= 0 || g->alt <= 0) return;
    /* (no rows to fit, or a poor fit: the layer where it was, with the texture's last offset; the whole view is the GPU's
     * with terrain=3d, so it can't be left out: looking up from below the layer, or with few of its rows on the screen) */
    static double last_ou, last_ov; static int have_last;
    {   double hc = -g->e3pos[1], hh = g->cloud_alt * hc / g->alt;
        g->cl3d = 1; g->clH = (hc + hh) / 2; g->clou = have_last ? last_ou : 0; g->clov = have_last ? last_ov : 0; }
    if (!t_ncr) return;
    enum { NS = 512 }; double su[NS], sv[NS], sd[3][NS]; int ns = 0;
    for (int sy = 0; sy < TG_CR && ns < NS; sy += 3) {
        if (t_crw[sy].gen != t_crgen) continue;
        for (int k = 0; k <= 8 && ns < NS; k += 2) {
            double xs = (g->sqw > 0 ? g->sqw : cols) * (k + 0.5) / 9.0, ys = sy + 0.5;
            double fx = g->m[0] * xs + g->m[1] * ys + g->m[2], fy = g->m[3] * xs + g->m[4] * ys + g->m[5];
            double c[3] = { (fx - g->e3cx) / g->e3fx, (fy - g->e3cy) / g->e3fy, 1 };
            for (int j = 0; j < 3; j++) sd[j][ns] = c[0] * g->e3rot[3 * j] + c[1] * g->e3rot[3 * j + 1] + c[2] * g->e3rot[3 * j + 2];
            su[ns] = t_crw[sy].a[0] + t_crw[sy].a[1] * xs; sv[ns] = t_crw[sy].a[2] + t_crw[sy].a[3] * xs; ns++;
        }
    }
    if (ns < 20) return;
    double hcam = -g->e3pos[1];                    /* the camera's height, world units */
    double h0 = g->cloud_alt * hcam / g->alt;      /* (first guess: the heights in the same proportion) */
    #define SPREAD(H, OU, OV, N) do { double s1u = 0, s1v = 0, s2 = 0; int m_ = 0; \
        for (int i = 0; i < ns; i++) { double s = (-(H) - g->e3pos[1]) / sd[1][i]; if (s <= 0) continue; \
            double X = g->e3pos[0] + s * sd[0][i], Y = g->e3pos[2] + s * sd[2][i]; \
            double ru = su[i] - (X + 262144.0) * 256.0, rv = sv[i] - (262144.0 - Y) * 256.0; \
            su_r[m_] = ru; sv_r[m_] = rv; s1u += ru; s1v += rv; m_++; } \
        (N) = m_; (OU) = m_ ? s1u / m_ : 0; (OV) = m_ ? s1v / m_ : 0; s2 = 0; \
        for (int i = 0; i < m_; i++) s2 += (su_r[i] - (OU)) * (su_r[i] - (OU)) + (sv_r[i] - (OV)) * (sv_r[i] - (OV)); \
        spread = m_ ? sqrt(s2 / m_) : 1e30; } while (0)
    static double su_r[NS], sv_r[NS];
    double lo = h0 * 0.5, hi = h0 * 2.0, spread, ou, ov; int nn;
    const double gr = 0.6180339887;
    double a = hi - gr * (hi - lo), b = lo + gr * (hi - lo), fa, fb;
    SPREAD(a, ou, ov, nn); fa = spread; SPREAD(b, ou, ov, nn); fb = spread;
    for (int it = 0; it < 40; it++) {
        if (fa < fb) { hi = b; b = a; fb = fa; a = hi - gr * (hi - lo); SPREAD(a, ou, ov, nn); fa = spread; }
        else { lo = a; a = b; fa = fb; b = lo + gr * (hi - lo); SPREAD(b, ou, ov, nn); fb = spread; }
    }
    double H = (lo + hi) / 2; SPREAD(H, ou, ov, nn);
    if (getenv("DBG_CLPLANE")) { static int n; if (atoi(getenv("DBG_CLPLANE")) > 1 || n++ % 30 == 0) lg("CLPLANE n %d H %.1f (guess %.1f, cam %.1f) spread %.0f units (%.2f texels) off %.0f %.0f alt %d cloud %d rows %d\n", nn, H, h0, hcam, spread, spread / 8192, ou, ov, g->alt, g->cloud_alt, t_ncr); }
    if (nn < 20 || spread > 3 * 8192.0) return;    /* (the rows don't make one plane here: as before) */
    /* The fit puts the layer half way between the camera and the game's cloud height (0x23ca30, scaled like the camera's:
     * within a unit or two, climbing through it): the game draws its clouds at half their distance. That is the height used,
     * exact every frame (a fitted height smoothed over frames lagged a climb and the clouds swam passing through them) */
    double sH = (hcam + h0) / 2;
    SPREAD(sH, ou, ov, nn);
    #undef SPREAD
    if (getenv("DBG_CLPLANE") && atoi(getenv("DBG_CLPLANE")) > 1) lg("CLPLANE used H %.1f spread %.2f texels\n", sH, spread / 8192);
    g->cl3d = nn >= 20; g->clH = sH;
    g->clou = fmod(fmod(ou, 33554432.0) + 33554432.0, 33554432.0); g->clov = fmod(fmod(ov, 33554432.0) + 33554432.0, 33554432.0);
    if (g->cl3d) { last_ou = g->clou; last_ov = g->clov; have_last = 1; } else g->cl3d = 1;
}
static double t_fog_last[3];                       /* (the fog followed over the views: fog0, fog1, foglev) */
static void t_gview_fill(int turned, int rows, int cols, const uint32_t *rowtab, const uint32_t *coltab, uint32_t pitch, uint32_t f8) {
    const t_cam *c = &t_camera;
    int cam_ok = c->ok && t_nvt >= 16 && !getenv("DBG_NOCAM");              /* (without the camera: the cloud rows only) */
    if (!t_map_cur || !pitch || (!cam_ok && !t_ncr && !(terrain_3d && T_GPU))) {   /* (terrain=3d: the engine's camera is enough) */
        if (getenv("DBG_GVFIT")) lg("GVSKIP ok %d resid %.2f nvt %d rows %d map %d\n", c->ok, c->resid, t_nvt, t_nrws, t_map_cur != NULL);
        return;
    }
    terrain_gview *g = &t_gv[ov_build];
    if (g->stamp == ov_stamp && g->vw * g->vh >= rows * cols) return;   /* (the frame's biggest view) */
    double m[6];
    if (turned) {
        /* square offset q = sy * stride + sx for screen (r, c) is rowtab[r] + coltab[c]: fit sx, sy as straight
         * functions of c and r over a 5 x 5 grid, then invert */
        uint32_t stride = G32(A(0x23ca38));
        if (!stride || rows < 2 || cols < 2) return;
        double S[3][3] = { { 0 } }, rhx[3] = { 0 }, rhy[3] = { 0 };
        for (int i = 0; i < 5; i++) for (int k = 0; k < 5; k++) {
            int r = (rows - 1) * i / 4, cc = (cols - 1) * k / 4;
            uint32_t q = rowtab[r] + coltab[cc];
            double sx = q % stride, sy = q / stride, p[3] = { cc, r, 1 };
            for (int a = 0; a < 3; a++) { for (int b = 0; b < 3; b++) S[a][b] += p[a] * p[b]; rhx[a] += p[a] * sx; rhy[a] += p[a] * sy; }
        }
        double ax[3], ay[3];                       /* sx = ax0 c + ax1 r + ax2 (Cramer) */
        double det = S[0][0] * (S[1][1] * S[2][2] - S[1][2] * S[2][1]) - S[0][1] * (S[1][0] * S[2][2] - S[1][2] * S[2][0]) + S[0][2] * (S[1][0] * S[2][1] - S[1][1] * S[2][0]);
        if (fabs(det) < 1e-9) return;
        for (int w = 0; w < 2; w++) {
            const double *B = w ? rhy : rhx; double *o = w ? ay : ax;
            for (int col = 0; col < 3; col++) {
                double T[3][3]; memcpy(T, S, sizeof T);
                for (int a = 0; a < 3; a++) T[a][col] = B[a];
                o[col] = (T[0][0] * (T[1][1] * T[2][2] - T[1][2] * T[2][1]) - T[0][1] * (T[1][0] * T[2][2] - T[1][2] * T[2][0]) + T[0][2] * (T[1][0] * T[2][1] - T[1][1] * T[2][0])) / det;
            }
        }
        double d2 = ax[0] * ay[1] - ax[1] * ay[0];  /* (c, r) from (sx, sy) */
        if (fabs(d2) < 1e-9) return;
        double i00 = ay[1] / d2, i01 = -ax[1] / d2, i10 = -ay[0] / d2, i11 = ax[0] / d2;
        m[0] = i00; m[1] = i01; m[2] = -(i00 * ax[2] + i01 * ay[2]);
        m[3] = i10; m[4] = i11; m[5] = -(i10 * ax[2] + i11 * ay[2]);
        if (getenv("DBG_GVFIT")) {                 /* (how well the fit holds over the 5 x 5 points) */
            static int n; double e = 0;
            for (int i = 0; i < 5; i++) for (int k = 0; k < 5; k++) {
                int r = (rows - 1) * i / 4, cc = (cols - 1) * k / 4; uint32_t q = rowtab[r] + coltab[cc];
                double sx = q % stride, sy = q / stride;
                e = fmax(e, fabs(m[0] * sx + m[1] * sy + m[2] - cc) + fabs(m[3] * sx + m[4] * sy + m[5] - r));
            }
            if (n++ % 30 == 0) lg("GVFIT rows %d cols %d stride %u sqw %u m %.4f %.4f %.1f / %.4f %.4f %.1f err %.2f\n", rows, cols, stride,
                                  G32(A(0x23ca20)), m[0], m[1], m[2], m[3], m[4], m[5], e);
        }
    } else { m[0] = 1; m[1] = 0; m[2] = 0; m[3] = 0; m[4] = 1; m[5] = 0; }
    int x0 = (int)(f8 % pitch), y0 = (int)(f8 / pitch);
    m[2] += x0; m[5] += y0;
    g->stamp = ov_stamp; memcpy(g->m, m, sizeof m);
    g->vx0 = x0; g->vy0 = y0; g->vw = cols; g->vh = rows; g->sqw = (int)G32(A(0x23ca20));
    /* the cloud rows of this view (their haze levels count for the haze tables) */
    int maxhz = 0;
    g->ncr = 0;
    for (int i = 0; i < TG_CR; i++) {
        if (t_crw[i].gen != t_crgen) { g->crh[i] = -1; continue; }
        memcpy(g->cr[i], t_crw[i].a, sizeof g->cr[i]); g->crh[i] = t_crw[i].hz; g->ncr++;
        if ((int)t_crw[i].hz > maxhz) maxhz = (int)t_crw[i].hz;
    }
    g->terrain_ok = cam_ok; g->flat = t_flat; g->cltr = t_cltr_k / 64.0; g->skyidx = G8(A(0x236514)); g->cfog = 0; g->seamap = (G32(A(0x23ca18)) & 0x80) != 0; g->map = t_map_cur; memcpy(g->pal, video_palette(), 768);
    {   /* The cloud layer: one plane, so its texture point is one projective function of the square's x, y (a homography):
         * u = (h0 + h1 x + h2 y) / (1 + h6 x + h7 y), v = (h3 + h4 x + h5 y) / (same), fitted to all the cloud rows at once.
         * Each row on its own steps by whole units and the layer wobbled as they changed. (Through the engine's camera
         * the rows did not fit one plane: the game's cloud layer has its own horizon.) Fitted in thousands of pixels and
         * texels from the first row's middle, for the conditioning. */
        double A8[8][8] = { { 0 } }, r8[8] = { 0 }; int nobs = 0; double ou = 0, ov = 0; int first = 1;
        g->cl3ok = 0;
        for (int sy = 0; sy < TG_CR; sy++) {
            if (t_crw[sy].gen != t_crgen) continue;
            for (int k = 0; k <= 8; k++) {
                double xs = (g->sqw > 0 ? g->sqw : cols) * k / 8.0, ys = sy + 0.5;
                double u = (t_crw[sy].a[0] + t_crw[sy].a[1] * xs) / 8192.0, v = (t_crw[sy].a[2] + t_crw[sy].a[3] * xs) / 8192.0;
                if (first) { ou = u; ov = v; first = 0; }
                u -= ou; v -= ov;
                double X = xs / 1000, Y = ys / 1000;
                double ra[8] = { 1, X, Y, 0, 0, 0, -X * u, -Y * u }, rb[8] = { 0, 0, 0, 1, X, Y, -X * v, -Y * v };
                for (int i = 0; i < 8; i++) { for (int j = 0; j < 8; j++) A8[i][j] += ra[i] * ra[j] + rb[i] * rb[j]; r8[i] += ra[i] * u + rb[i] * v; }
                nobs++;
            }
        }
        if (nobs >= 40) {                          /* (Gaussian elimination with pivoting) */
            int ok8 = 1;
            for (int c = 0; c < 8 && ok8; c++) {
                int pv = c; for (int i = c + 1; i < 8; i++) if (fabs(A8[i][c]) > fabs(A8[pv][c])) pv = i;
                if (fabs(A8[pv][c]) < 1e-12) { ok8 = 0; break; }
                if (pv != c) { for (int j = 0; j < 8; j++) { double tt = A8[c][j]; A8[c][j] = A8[pv][j]; A8[pv][j] = tt; } double tt = r8[c]; r8[c] = r8[pv]; r8[pv] = tt; }
                for (int i = c + 1; i < 8; i++) { double f = A8[i][c] / A8[c][c]; for (int j = c; j < 8; j++) A8[i][j] -= f * A8[c][j]; r8[i] -= f * r8[c]; }
            }
            if (ok8) {
                double h[8];
                for (int i = 7; i >= 0; i--) { double s = r8[i]; for (int j = i + 1; j < 8; j++) s -= A8[i][j] * h[j]; h[i] = s / A8[i][i]; }
                double e = 0;                      /* (how well: the worst texel error over the rows) */
                for (int sy = 0; sy < TG_CR; sy++) { if (t_crw[sy].gen != t_crgen) continue;
                    for (int k = 0; k <= 8; k += 4) { double xs = (g->sqw > 0 ? g->sqw : cols) * k / 8.0, X = xs / 1000, Y = (sy + 0.5) / 1000, dn = 1 + h[6] * X + h[7] * Y;
                        double u = (t_crw[sy].a[0] + t_crw[sy].a[1] * xs) / 8192.0 - ou, v = (t_crw[sy].a[2] + t_crw[sy].a[3] * xs) / 8192.0 - ov;
                        e = fmax(e, fabs((h[0] + h[1] * X + h[2] * Y) / dn - u) + fabs((h[3] + h[4] * X + h[5] * Y) / dn - v)); } }
                for (int i = 0; i < 8; i++) g->clh[i] = h[i];
                g->clo[0] = ou; g->clo[1] = ov;
                g->cl3ok = e < 4;                  /* (within 4 texels everywhere, else the rows as before) */
                if (getenv("DBG_CL3")) { static int n; if (n++ % 30 == 0) lg("CLH rows %d obs %d worst %.2f texels used %d\n", t_ncr, nobs, e, g->cl3ok); }
                if (getenv("DBG_CL3")) { static int n2; if (n2++ % 30 == 0) { char b[1500]; int o = 0;
                    for (int sy = 0; sy < TG_CR && o < 1400; sy += 6) { if (t_crw[sy].gen != t_crgen) continue; double xs = (g->sqw > 0 ? g->sqw : cols) / 2.0, X = xs / 1000, Y = (sy + 0.5) / 1000, dn = 1 + h[6] * X + h[7] * Y;
                        o += snprintf(b + o, sizeof b - o, " y%d:%+.0f,%+.0f/a%.0f,%.1f", sy, (h[0] + h[1] * X + h[2] * Y) / dn - ((t_crw[sy].a[0] + t_crw[sy].a[1] * xs) / 8192.0 - ou), (h[3] + h[4] * X + h[5] * Y) / dn - ((t_crw[sy].a[2] + t_crw[sy].a[3] * xs) / 8192.0 - ov), (t_crw[sy].a[0] + t_crw[sy].a[1] * xs) / 8192.0 - ou, t_crw[sy].a[1]); }
                    lg("CLR%s\n", b); } }
            }
        }
    }    g->fogmode = fog_mode;
    g->alt = (int)G32(A(0x23ca2c)); g->cloud_alt = (int)G32(A(0x23ca30));
    {   /* the engine's 3D camera (0x6be00: 0x6bde8, minus 0x236614, times 0x236558 by 0xbf334, then 0xd0320) */
        float *cp = (float *)(M + A(0x236614)), *mm = (float *)(M + A(0x236558)); double *ps = (double *)(M + A(0x236540));
        for (int k = 0; k < 3; k++) g->e3pos[k] = cp[k];
        for (int k = 0; k < 9; k++) g->e3rot[k] = mm[k];
        g->e3fx = ps[0]; g->e3fy = ps[1]; g->e3cx = (int)G32(A(0x2365fc)) + x0; g->e3cy = (int)G32(A(0x2365f8)) + y0;
        g->hshift = (int)(G32(A(0x268c44)) & 31);
        g->e3ok = terrain_3d && ps[0] > 1 && ps[0] < 10000;
    }
    t_cloud_plane(g, cols);
    if (!cam_ok) {                                 /* (no rows: the fog as last followed, and this view's heights: terrain=3d draws with the engine's camera) */
        g->fog0 = t_fog_last[0]; g->fog1 = t_fog_last[1]; g->foglev = t_fog_last[2];
        if ((int)ceil(g->foglev) > maxhz) maxhz = (int)ceil(g->foglev);
        for (int i = 0; i < 256; i++) g->htab[i] = (float)(int32_t)G32(A(0x2626b0) + 4u * i);
        g->dist = 1 + terrain_distance;
        g->shade_k = t_shade_k; g->shade_cell = t_shade_cell; g->fade0 = t_fade0; g->fade1 = t_fade1; g->noise = terrain_noise; g->edge = t_edge;
        g->nfog = maxhz > 64 ? 64 : maxhz;
        if (g->nfog) memcpy(g->fog, M + A(0x222f10), (size_t)g->nfog * 256);
        return;
    }
    g->cx = c->cx; g->cy = c->cy; g->fx = c->fx; g->fy = c->fy; g->rx = c->rx; g->ry = c->ry; g->f = c->f; g->ccol = c->ccol;
    /* the vertical table, entry i at d = dmin (dmax / dmin)^(i / (TG_VT - 1)): even steps in log d keep the far rows
     * apart (even steps in 1/d put the whole hazed distance into one or two entries, and the haze's start jumped
     * from frame to frame) */
    g->id0 = 1 / t_vt[t_nvt - 1].d; g->id1 = 1 / t_vt[0].d;
    { int k = t_nvt > 8 ? 8 : t_nvt - 1;            /* (y0 against 1/d over the nearest rows, to go on nearer) */
      double di = 1 / t_vt[0].d - 1 / t_vt[k].d; g->nearb = di > 0 ? (t_vt[0].y0 - t_vt[k].y0) / di : 0; }
    { int k = t_nvt > 8 ? t_nvt - 9 : 0, n1 = t_nvt - 1;   /* (and past the farthest) */
      double di = 1 / t_vt[k].d - 1 / t_vt[n1].d; g->farb = di > 0 ? (t_vt[k].y0 - t_vt[n1].y0) / di : 0; }
    double lnr = log(g->id1 / g->id0);
    int lo = 0;
    for (int i = 0; i < TG_VT; i++) {              /* (near to far: d grows, so lo only moves on) */
        double d = exp(lnr * i / (TG_VT - 1)) / g->id1, id = 1 / d;
        while (lo + 2 < t_nvt && t_vt[lo + 1].d <= d) lo++;
        int hi = lo + 1;
        double t = t_vt[hi].d > t_vt[lo].d ? (id - 1 / t_vt[lo].d) / (1 / t_vt[hi].d - 1 / t_vt[lo].d) : 0;
        if (t < 0) t = 0;
        if (t > 1) t = 1;
        g->vt[i][0] = (float)(t_vt[lo].y0 + (t_vt[hi].y0 - t_vt[lo].y0) * t);
        g->vt[i][1] = (float)(t_vt[lo].sc * t_vt[lo].d * (1 - t) + t_vt[hi].sc * t_vt[hi].d * t);
        g->vt[i][2] = (float)(t_vt[lo].hz + (t_vt[hi].hz - t_vt[lo].hz) * t);   /* (the haze level blended between rows) */
        if (t_vt[hi].hz > maxhz) maxhz = t_vt[hi].hz;
        if (t_vt[lo].hz > maxhz) maxhz = t_vt[lo].hz;
    }
    {   /* the fog: where the rows' haze reaches level 1 and its last level, followed smoothly (the game hazes bands of
         * screen rows, so its distances jump as the view banks and climbs) */
        double d0 = 0, d1 = 0; int lv = 0;
        for (int i = 0; i < t_nvt; i++) if (t_vt[i].hz > lv) { lv = t_vt[i].hz; d1 = t_vt[i].d; if (lv == 1 || !d0) d0 = t_vt[i].d; }
        /* the levels rise evenly with distance (about 20 a million units on the canyon) and the rows stop wherever their
         * distance ends, so this frame's last level is only how far the ramp got: the ramp goes on to the highest level seen */
        static double s0, sk, smax; static uint32_t smap;
        if (lv >= 1) {
            double k = lv >= 2 && d1 > d0 ? (lv - 1) / (d1 - d0) : 0;
            if (!smax || smap != t_map_cur->version) { s0 = d0; sk = k; smax = lv; smap = t_map_cur->version; }
            else { s0 += (d0 - s0) * 0.03; if (k > 0 && lv >= 4) sk += (k - sk) * 0.03; if (lv > smax) smax = lv; }
        }
        g->fog0 = s0; g->fog1 = sk; g->foglev = smax;
        t_fog_last[0] = s0; t_fog_last[1] = sk; t_fog_last[2] = smax;
    }
    {   /* The rows' screen y for height 0 against distance, as one smooth curve y0 = a0 + a1 / d + a2 / d^2 (a pinhole
         * camera's ground plane, pitched or not, far from the camera), and sc d = b0 + b1 / d: from all rows at once, so it holds still from
         * frame to frame and goes on past the last row (the table's own ends jumped as the rows came and went, and the
         * far terrain moved up and down) */
        double S[3][3] = { { 0 } }, r[3] = { 0 }, T0 = 0, T1 = 0, T2 = 0, Z0 = 0, Z1 = 0;
        for (int i = 0; i < t_nvt; i++) {
            if (t_vt[i].d < 300000) continue;      /* (nearer rows are off true by their whole-unit steps: up to 13 px) */
            double d = t_vt[i].d * 1e-6, y = t_vt[i].y0, p[3] = { 1, 1 / d, 1 / (d * d) };   /* (d in millions: the GPU evaluates it in float) */
            for (int a = 0; a < 3; a++) { for (int b = 0; b < 3; b++) S[a][b] += p[a] * p[b]; r[a] += p[a] * y; }
            double id = 1 / d, k = t_vt[i].sc * t_vt[i].d; T0 += 1; T1 += id; T2 += id * id; Z0 += k; Z1 += k * id;
        }
        double det = S[0][0] * (S[1][1] * S[2][2] - S[1][2] * S[2][1]) - S[0][1] * (S[1][0] * S[2][2] - S[1][2] * S[2][0]) + S[0][2] * (S[1][0] * S[2][1] - S[1][1] * S[2][0]);
        g->ycurve = 0;
        if (fabs(det) > 1e-300 && T0 >= 16) {
            for (int col = 0; col < 3; col++) {
                double M3[3][3]; memcpy(M3, S, sizeof M3);
                for (int a = 0; a < 3; a++) M3[a][col] = r[a];
                g->ya[col] = (M3[0][0] * (M3[1][1] * M3[2][2] - M3[1][2] * M3[2][1]) - M3[0][1] * (M3[1][0] * M3[2][2] - M3[1][2] * M3[2][0]) + M3[0][2] * (M3[1][0] * M3[2][1] - M3[1][1] * M3[2][0])) / det;
            }
            double dt = T0 * T2 - T1 * T1;
            if (fabs(dt) > 1e-300) { g->yb[1] = (T0 * Z1 - T1 * Z0) / dt; g->yb[0] = (Z0 - g->yb[1] * T1) / T0; }
            double e = 0, es = 0;
            for (int i = 0; i < t_nvt; i++) { if (t_vt[i].d < 300000) continue; double d = t_vt[i].d * 1e-6;
                e = fmax(e, fabs(g->ya[0] + g->ya[1] / d + g->ya[2] / (d * d) - t_vt[i].y0));
                es = fmax(es, fabs((g->yb[0] + g->yb[1] / d) - t_vt[i].sc * t_vt[i].d) / fmax(1e-9, fabs(t_vt[i].sc * t_vt[i].d))); }
            g->ycurve = e < 2.0 && es < 0.05;      /* (only if it fits the rows: within 2 pixels, 5% of the height scale) */
            if (getenv("DBG_YFIT")) { static int n; if (n++ % 30 == 0) { char b[1500]; int o = 0;
                for (int i = 0; i < t_nvt && o < 1400; i += (t_nvt > 24 ? t_nvt / 24 : 1)) { double d = t_vt[i].d * 1e-6; o += snprintf(b + o, sizeof b - o, " %.0fk:%+.1f", d * 1000, g->ya[0] + g->ya[1] / d + g->ya[2] / (d * d) - t_vt[i].y0); }
                lg("YFIT y0 err %.2f px, sc err %.1f%%, used %d |%s\n", e, es * 100, g->ycurve, b); } }
        }
    }
    if (getenv("DBG_TRUE3D")) {                    /* (the rows' own points through the engine's camera: column and row error) */
        static int n; if (n++ % 30 == 0) {
            float *cp = (float *)(M + A(0x236614)), *mm = (float *)(M + A(0x236558)); double *ps = (double *)(M + A(0x236540));
            double cxp = (int)G32(A(0x2365fc)), cyp = (int)G32(A(0x2365f8));
            char b[1500]; int o = 0;
            for (int i = 0; i < t_nrws && o < 1400; i += (t_nrws > 12 ? t_nrws / 12 : 1)) for (int col = 0; col <= 800; col += 400) {
                double u = t_rws[i].u + (double)col * t_rws[i].du, v = t_rws[i].v + (double)col * t_rws[i].dv;
                double w[3] = { u / 256.0 - 262144.0 - cp[0], -0.0 - cp[1], 262144.0 - v / 256.0 - cp[2] }, c3[3];
                for (int k = 0; k < 3; k++) c3[k] = w[0] * mm[k] + w[1] * mm[3 + k] + w[2] * mm[6 + k];
                if (c3[2] <= 0) continue;
                double sx = cxp + c3[0] * ps[0] / c3[2], sy = cyp + c3[1] * ps[1] / c3[2];
                {   /* (the height that would put this point on its row's y: bisection) */
                    double lo = -5000, hi = 5000;
                    for (int it = 0; it < 40; it++) { double hm = (lo + hi) / 2, w2[3] = { w[0], -hm - cp[1], w[2] }, c4[3];
                        for (int k = 0; k < 3; k++) c4[k] = w2[0] * mm[k] + w2[1] * mm[3 + k] + w2[2] * mm[6 + k];
                        double yy = c4[2] > 0 ? cyp + c4[1] * ps[1] / c4[2] : 1e9; if (yy > t_rws[i].y0) lo = hm; else hi = hm; }
                    if (col == 400) o += snprintf(b + o, sizeof b - o, " H%.0f", (lo + hi) / 2); }
                double fx2 = g->m[0] * col + g->m[1] * t_rws[i].y0 + g->m[2] - g->vx0, fy2 = g->m[3] * col + g->m[4] * t_rws[i].y0 + g->m[5] - g->vy0;   /* (the row's point on the screen, after the turn) */
                o += snprintf(b + o, sizeof b - o, " r%d c%d:%+.1f,%+.1f/%+.1f,%+.1f", i, col, sx - col, sy - t_rws[i].y0, sx - fx2, sy - fy2);
            }
            lg("TRUE3D shift %u alt %d |%s\n", G32(A(0x268c44)), (int)G32(A(0x23ca78)), b);
        } }
    if (getenv("DBG_DMAX")) { static int n; if (n++ % 6 == 0) lg("DMAX near %.0f far %.0f rows %d sqw %d ratio %u fog %.0f-%.0f lev %.1f alt %d cloud %d\n", 1 / g->id1, 1 / g->id0, t_nvt, g->sqw, G32(A(0x23ca48)), g->fog0, g->fog1, g->foglev, (int)G32(A(0x23ca2c)), (int)G32(A(0x23ca30))); }
    if (getenv("DBG_GVHZ")) {                      /* (the haze level along the table, near to far, and where it starts) */
        static int n; char b[300]; int o = 0, last = -1;
        for (int i = 0; i < TG_VT && o < 280; i++) if ((int)g->vt[i][2] != last) { last = (int)g->vt[i][2]; o += snprintf(b + o, sizeof b - o, " %d@%.0f", last, exp(lnr * i / (TG_VT - 1)) / g->id1); }
        if (n++ % 15 == 0) lg("GVHZ%s\n", b);
    }
    if ((int)ceil(g->foglev) > maxhz) maxhz = (int)ceil(g->foglev);   /* (the smoothed fog may reach a level this frame's rows don't) */
    g->nfog = maxhz > 64 ? 64 : maxhz;
    if (g->nfog) memcpy(g->fog, M + A(0x222f10), (size_t)g->nfog * 256);
    memcpy(g->pal, video_palette(), 768);
    for (int i = 0; i < 256; i++) g->htab[i] = (float)(int32_t)G32(A(0x2626b0) + 4u * i);
    g->dist = 1 + terrain_distance;
    if (getenv("DBG_GPUERR")) {                    /* (where the GPU puts the ground the game drew: column error, in pixels) */
        static int n; double es[4096], ds[4096]; int ne = 0; uint32_t stride = turned ? G32(A(0x23ca38)) : pitch;
        for (uint32_t sy = 0; sy < 2048 && stride; sy += 7) for (uint32_t sx = 3; sx < (uint32_t)g->sqw && ne < 4096; sx += 11) {
            uint32_t q = sy * stride + sx; if (q >= SQ_MAX) continue;
            const t_sq *e = &sq_px[q]; if (e->gen != t_gen || (e->haze & T_CLOUD)) continue;
            double px = e->u - g->cx, py = e->v - g->cy, d = px * g->fx + py * g->fy, l = px * g->rx + py * g->ry;
            if (d <= 0) continue;
            es[ne] = g->ccol + g->f * l / d - sx; ds[ne++] = d;
        }
        if (ne && n++ % 30 == 0) {
            double s = 0, a[4096]; for (int i = 0; i < ne; i++) { s += es[i]; a[i] = fabs(es[i]); }
            for (int i = 1; i < ne; i++) for (int k = i; k > 0 && a[k - 1] > a[k]; k--) { double t = a[k]; a[k] = a[k - 1]; a[k - 1] = t; }
            lg("GPUERR n %d mean %+.2f median %.2f p95 %.2f max %.2f\n", ne, s / ne, a[ne / 2], a[ne * 95 / 100], a[ne - 1]);
            for (int b = 0; b < 5; b++) { double lo = b ? 25000.0 * (1 << (2 * b - 2)) : 0, hi = 25000.0 * (1 << (2 * b)); double sb = 0, mb = 0; int nb = 0;
                for (int i = 0; i < ne; i++) if (ds[i] >= lo && ds[i] < hi) { sb += es[i]; mb = fmax(mb, fabs(es[i])); nb++; }
                if (nb) lg("GPUERR   d %.0fk-%.0fk: n %d mean %+.2f max %.2f\n", lo / 1000, hi / 1000, nb, sb / nb, mb); }
        }
    }
    g->shade_k = t_shade_k; g->shade_cell = t_shade_cell; g->fade0 = t_fade0; g->fade1 = t_fade1; g->noise = terrain_noise; g->edge = t_edge;
    g->map = t_map_cur;
}
int terrain_gpu_view(terrain_gview *out, int snap) {
    int set = snap ? ov_snap : ov_pub; uint32_t stamp = snap ? ov_snap_stamp : ov_pub_stamp;
    if (now_s() - (snap ? ov_snap_time : ov_pub_time) > 0.3 && ov_seen[set] && ov_hold_set >= 0) {   /* (paused: the frame terrain_apply found) */
        set = ov_hold_set; stamp = ov_hold_stamp;
        if (!T_GPU || t_gv[set].stamp != stamp) return 0;
        *out = t_gv[set];
        return out->stamp == stamp && out->map != NULL;
    }
    if (!T_GPU || !stamp || t_gv[set].stamp != stamp || (now_s() - (snap ? ov_snap_time : ov_pub_time) > 0.3 && !ov_seen[set])) {
        if (getenv("DBG_GVFIT")) lg("GVWHY gpu %d set %d stamp %u gv %u age %.3f build %d bstamp %u\n", T_GPU, set, stamp, t_gv[set].stamp, now_s() - (snap ? ov_snap_time : ov_pub_time), ov_build, ov_stamp);
        return 0;
    }
    *out = t_gv[set];
    return out->stamp == stamp && out->map != NULL;
}
/* fixes.txt: before v1.0 0xb2a7c, the end of the 3D view setup 0xb24cc (after the turn 0xc2b74) */
void terrain_view_done(void) {
    t_cw_set_active(0);
    if (getenv("DBG_CAM3D")) {                     /* (the engine's 3D camera next to the one fitted from the rows) */
        static double lt; if (now_s() - lt > 0.5) { lt = now_s(); float *cp = (float *)(M + A(0x236614)), *mm = (float *)(M + A(0x236558));
            double *ps = (double *)(M + A(0x236540));
            lg("CAM3D pos %.1f %.1f %.1f M %.3f %.3f %.3f / %.3f %.3f %.3f / %.3f %.3f %.3f proj %.2f %.2f c %d %d | fit cam %.0f %.0f dir %.3f %.3f f %.1f ccol %.1f alt %d sq %d\n",
               cp[0], cp[1], cp[2], mm[0], mm[1], mm[2], mm[3], mm[4], mm[5], mm[6], mm[7], mm[8], ps[0], ps[1], (int)G32(A(0x2365fc)), (int)G32(A(0x2365f8)),
               t_camera.cx, t_camera.cy, t_camera.fx, t_camera.fy, t_camera.f, t_camera.ccol, (int)G32(A(0x236610)), (int)G32(A(0x23ca5c)));
            float *hs = (float *)(M + A(0x265ba0)); float *b0 = (float *)(M + A(0x265b90));
            lg("CAM3D htab %d %d %d %d hs %g %g %g %g %g %g %g %g | rows0 u %d v %d du %d dv %d y0 %d sc %d\n", (int)G32(A(0x2626b0)), (int)G32(A(0x2626b4)),
               (int)G32(A(0x2626b0) + 4 * 128), (int)G32(A(0x2626b0) + 4 * 255), hs[0], hs[1], hs[2], hs[3], b0[0], b0[1], b0[2], b0[3],
               t_nrws ? t_rws[t_nrws - 1].u : 0, t_nrws ? t_rws[t_nrws - 1].v : 0, t_nrws ? t_rws[t_nrws - 1].du : 0, t_nrws ? t_rws[t_nrws - 1].dv : 0,
               t_nrws ? t_rws[t_nrws - 1].y0 : 0, t_nrws ? t_rws[t_nrws - 1].sc : 0); } }
    if (getenv("DBG_VIEW")) { static double lt; if (now_s() - lt > 0.25) { lt = now_s(); lg("VIEW lowres %u on %d rows %d cam %d ca24 %u ca50 %u mode %d frames %u cloudrows %d alt %d cloud %d a90 %u a5c %d 9a4 %#x ca18 %#x cltr %d\n", G32(A(0x13f0a8)), t_view_on, t_nrws, t_camera.ok, G32(A(0x23ca24)), G32(A(0x23ca50)), terrain_mode, t_dbg_frames, t_ncr, (int)G32(A(0x23ca2c)), (int)G32(A(0x23ca30)), G32(A(0x219a90)), (int)G32(A(0x219a5c)), G32(A(0x23c9a4)), G32(A(0x23ca18)), t_cltr_k); } t_dbg_frames = 0; }
    if (t_nrws) t_cam_fit(); else t_camera.ok = 0;   /* (no rows, e.g. above the sea missions' cloud layer: no camera, not the last one) */
    if (!t_view_on) return;
    if (G32(A(0x13f0a8)) != 0) { t_view_on = 0; return; }   /* (the low-resolution modes double pixels: not done) */
    if (T_GPU) t_map_check();
    if (terrain_mesh && !T_GPU && t_camera.ok) t_mesh();
    t_view_on = 0;
    if (G32(A(0x13f0a8)) != 0) return;            /* (the low-resolution modes double pixels: not done) */
    t_job j = { 0 };
    j.pitch = G32(A(0x219b1c)); j.f8 = G32(A(0x23c9f8)); j.cmap = G32(A(0x23c990)); j.fogbase = A(0x222f10);
    j.screen = G32(A(0x13abc0)) + j.f8; j.pos = j.f8 + (uint32_t)wide_buffer_offset();
    if (!j.pitch) return;
    int rows;
    if (G32(A(0x23ca5c)) == 0) {                   /* turned: through the turn's tables */
        j.turned = 1; rows = (int)G32(A(0x23ca44)); j.cols = (int)G32(A(0x23ca40));
        j.rowtab = (const uint32_t *)(M + A(0x238340)); j.coltab = (const uint32_t *)(M + A(0x239ab0));
    } else {                                       /* drawn straight into the screen buffer, from 0x13abc0 + 0x23c9f8 */
        rows = (int)G32(A(0x23c9c4)); j.cols = (int)G32(A(0x23ca20));
    }
    if (rows > OV_H || j.cols > OV_W || rows <= 0) return;
    j.gm = T_GPU;
    if (T_GPU) { t_gview_fill(j.turned, rows, j.cols, j.rowtab, j.coltab, j.pitch, j.f8);
        /* (only the frame's GPU view: a picture-in-picture view's pixels had the main view's terrain and clouds drawn in) */
        const terrain_gview *g = &t_gv[ov_build]; j.gpu = g->stamp == ov_stamp && g->vw == j.cols && g->vh == rows; }
    /* (above the cloud layer the terrain is under the clouds: none goes on into the sky, it showed through the deck) */
    if (getenv("DBG_VIEWS")) lg("VIEWS stamp %u rows %d cols %d f8 %u turned %d gpu %d\n", ov_stamp, rows, j.cols, j.f8, j.turned, j.gpu);
    /* (terrain=3d: every pixel of the view the game left is the GPU's, sky included: it draws the whole background) */
    j.sky = j.gpu && (terrain_3d || terrain_distance > 0) && !(!terrain_3d &&G32(A(0x23c998)) && (int32_t)G32(A(0x23ca2c)) >= (int32_t)G32(A(0x23ca30)));
    if (j.gpu && terrain_3d) {   /* the sky's colour: the commonest of the view's pixels the game drew that are no terrain or cloud of
                                  * its (above the layer it is not the fill 0x236514: the sky should be blue); kept while none shows */
        static uint8_t last = 0; static int have = 0; uint32_t cnt[256] = { 0 }, tot = 0;
        for (int r = 0; r < rows; r += 6) for (int c = 0; c < j.cols; c += 6) {
            uint32_t q = j.turned ? j.rowtab[r] + j.coltab[c] : (uint32_t)r * j.pitch + (uint32_t)c;
            if (q >= SQ_MAX || sq_px[q].gen == t_gen) continue;
            cnt[M[j.screen + (uint32_t)r * j.pitch + (uint32_t)c]]++; tot++;
        }
        if (tot >= 50) { int b = 0; for (int i = 1; i < 256; i++) if (cnt[i] > cnt[b]) b = i; last = (uint8_t)b; have = 1; }
        if (have) t_gv[ov_build].skyidx = last;
    }
    ov_dirty = 1;
    t_rows_parallel(&j, rows);
    t_last.y0 = (int)(j.pos / j.pitch); t_last.x0 = (int)(j.pos % j.pitch); t_last.rows = rows; t_last.cols = j.cols; t_last.stamp = ov_stamp; t_last.set = ov_build;
}
/* Near the cloud layer (within 0x23ca58 of it) the game fogs its 3D view after drawing it: 0xc2824 (after the view, from
 * 0x4bde4) passes 0xc297c a 256-entry table (0x226110 + level * 256) and every pixel of the view (from 0x13abc0 + 0x23c9f8,
 * 0x23ca44 rows of 0x23ca40) goes through it. The view's recorded pixels then no longer matched the screen and the game's
 * own picture showed through (half way through the layer). fixes.txt: before 0xc297c (EAX the table): the recorded
 * values follow it. */
void terrain_view_remap(void) {
    t_cfog = (int)((R.r[EAX] - A(0x226110)) >> 8);
    if (t_last.set == ov_build && t_gv[ov_build].stamp == ov_stamp && t_cfog >= 0 && t_cfog <= 32) {
        /* (how strong: how far this level's table moves the palette's colours, against the strongest level's (33 tables, to
         * 0x228210); level / 32 overstated it: at level 14 the game's sky kept its colour and the GPU's went white) */
        const uint8_t *pl = video_palette(), *t = M + R.r[EAX], *t32 = M + A(0x226110) + 32 * 256; double sl = 0, s32 = 0;
        for (int i = 0; i < 256; i++) for (int ch = 0; ch < 3; ch++) { sl += abs(pl[t[i] * 3 + ch] - pl[i * 3 + ch]); s32 += abs(pl[t32[i] * 3 + ch] - pl[i * 3 + ch]); }
        t_gv[ov_build].cfog = s32 > 0 ? fmin(1.0, sl / s32) : 0;
    }
    if (getenv("DBG_CFOG")) { const uint8_t *pl = video_palette(); int si = G8(A(0x236514)), fi = M[R.r[EAX] + (uint32_t)si];
        { uint32_t scr = G32(A(0x13abc0)) + G32(A(0x23c9f8)), pt = G32(A(0x219b1c)); char b[600]; int o = 0;
          for (int y = 0; y < 300 && o < 560; y += 20) { int ix = M[scr + (uint32_t)y * pt + 20]; o += snprintf(b + o, sizeof b - o, " %d:%d(%d,%d,%d)", y, ix, pl[ix * 3] * 4, pl[ix * 3 + 1] * 4, pl[ix * 3 + 2] * 4); }
          lg("CFOGSCR%s\n", b); }
        lg("CFOG level %d alt %d cloud %d lim %d sky %d (%d %d %d) -> %d (%d %d %d)\n", t_cfog, (int)G32(A(0x23ca2c)), (int)G32(A(0x23ca30)), (int)G32(A(0x23ca58)),
           si, pl[si * 3] * 4, pl[si * 3 + 1] * 4, pl[si * 3 + 2] * 4, fi, pl[fi * 3] * 4, pl[fi * 3 + 1] * 4, pl[fi * 3 + 2] * 4); }
    if (!t_last.rows || t_last.stamp != ov_stamp || t_last.set != ov_build || !ov_dirty) return;   /* (this frame's view only) */
    const uint8_t *tab = M + R.r[EAX];
    for (int r = 0; r < t_last.rows; r++) {
        uint32_t y = (uint32_t)(t_last.y0 + r); if (y >= OV_H) break;
        uint64_t *px = ov_px[ov_build] + y * OV_W;
        for (int c = 0; c < t_last.cols; c++) {
            uint32_t x = (uint32_t)(t_last.x0 + c); if (x >= OV_W) break;
            uint32_t tg = (uint32_t)(px[x] >> 32); if ((tg >> 8) != ov_stamp) continue;
            px[x] = (uint64_t)(ov_stamp << 8 | tab[tg & 0xff]) << 32 | (uint32_t)px[x];
        }
    }
}
/* the frame is presented (wide.c wide_present, v1.0 0xb4ea8: it is being copied to the video memory) */
static int ov_presented;
void terrain_present(void) {
    t_cw_set_active(0);                            /* (also here: a view that never reached its end) */
    ov_presented = 1;
    if (!ov_dirty) { ov_pend = -1; ov_pend_stamp = 0; return; }
    ov_pend = ov_build; ov_pend_stamp = ov_stamp;
    for (int k = 0; k < 4; k++) if (k != ov_pend && k != ov_pub && k != ov_snap) { ov_build = k; break; }
    ov_stamp = (ov_stamp + 1) & 0xffffff; if (!ov_stamp) ov_stamp = 1;
    ov_dirty = 0;
}
/* fixes.txt: after the present's call (v1.0 0x23789, 0xb465b): the video memory holds the frame */
void terrain_shown(void) {
    if (!ov_presented) return;                    /* (0x23789 is also reached when no frame was presented) */
    ov_presented = 0;
    if (ov_pend < 0) { ov_pub_stamp = 0; return; }
    ov_pub = ov_pend; ov_pub_stamp = ov_pend_stamp; ov_pub_time = now_s(); ov_pend = -1;
}
/* a finished frame is copied for the window (video.c snapshot, under its lock) */
void terrain_snapshot(void) { ov_snap = ov_pub; ov_snap_stamp = ov_pub_stamp; ov_snap_time = ov_pub_time; }
/* a picture made from the 256-colour screen (raw, pitch bytes a row): the terrain's pixels in full colour */
void terrain_apply(uint32_t *out, const uint8_t *raw, int w, int h, int pitch, int snap) {
    int set = snap ? ov_snap : ov_pub; uint32_t stamp = snap ? ov_snap_stamp : ov_pub_stamp;
    if (!stamp || w > OV_W || h > OV_H) return;
    /* No new frame for a while (a pause, the Esc menu, or another screen): kept only while most of the frame's own
     * terrain and cloud pixels are still on the screen (the menu is drawn over the paused scene); a different screen
     * matches few of them. (A fixed 0.3 s dropped the full colour in the Esc menu.) */
    if (now_s() - (snap ? ov_snap_time : ov_pub_time) > 0.3) {
        /* (the frame on the screen may also be one presented, or drawn, after the last one known to be shown: the
         * Esc menu: 55% of the shown frame's pixels were still on the screen; another screen keeps a few percent at most, by chance) */
        int cand[3] = { set, ov_pend, ov_build }; uint32_t cst[3] = { stamp, ov_pend >= 0 ? ov_pend_stamp : 0, ov_dirty ? ov_stamp : 0 };
        int best = -1, bt = 0, bk = 0;
        for (int k = 0; k < 3; k++) {
            if (cand[k] < 0 || !cst[k]) continue;
            int tagged = 0, kept = 0;
            for (int y = 1; y < h; y += 3) { const uint64_t *px = ov_px[cand[k]] + y * OV_W; const uint8_t *r = raw + y * pitch;
                for (int x = 1; x < w; x += 3) { uint32_t tg = (uint32_t)(px[x] >> 32); if ((tg >> 8) == cst[k]) { tagged++; kept += (tg & 0xff) == r[x]; } } }
            if (getenv("DBG_GVFIT")) { static double lt2[3]; if (now_s() - lt2[k] > 0.5) { lt2[k] = now_s(); lg("OVCAND %d set %d stamp %u tagged %d kept %d (pub %d pend %d build %d snapset %d)\n", k, cand[k], cst[k], tagged, kept, ov_pub, ov_pend, ov_build, ov_snap); } }
            if (tagged >= 200 && kept * 5 >= tagged * 2 && (best < 0 || kept * bt > bk * tagged)) { best = k; bt = tagged; bk = kept; }
        }
        if (getenv("DBG_GVFIT")) { static double lt; if (now_s() - lt > 0.5) { lt = now_s(); lg("OVSEEN snap %d best %d tagged %d kept %d\n", snap, best, bt, bk); } }
        ov_seen[set] = best >= 0;
        if (best < 0) return;
        set = cand[best]; stamp = cst[best]; ov_hold_set = set; ov_hold_stamp = stamp;
    } else ov_seen[set] = 1;
    /* alpha: what the pixel is, for the GPU (1 terrain, 2 cloud layer; 0 the rest), only when it draws this frame */
    uint32_t keep = T_GPU && t_gv[set].stamp == stamp ? 0xffffffffu : 0x00ffffffu;
    for (int y = 0; y < h; y++) {
        const uint64_t *px = ov_px[set] + y * OV_W; const uint8_t *r = raw + y * pitch;
        for (int x = 0; x < w; x++) if ((uint32_t)(px[x] >> 32) == (stamp << 8 | r[x])) out[y * w + x] = (uint32_t)px[x] & keep;
    }
    if (getenv("DBG_CLASS")) { static double lt; if (now_s() - lt > 0.25) { lt = now_s();   /* (the frame's pixels by class, and the view's own that no longer match the screen) */
        int n[6] = { 0 }, stale = 0;
        for (int y = 0; y < h; y++) { const uint64_t *px = ov_px[set] + y * OV_W; const uint8_t *r = raw + y * pitch;
            for (int x = 0; x < w; x++) { uint32_t tg = (uint32_t)(px[x] >> 32); if ((tg >> 8) != stamp) { n[5]++; continue; }
                if ((tg & 0xff) != r[x]) { stale++; continue; } uint32_t k = (uint32_t)px[x] >> 24; n[k < 5 ? k : 0]++; } }
        lg("CLASS snap %d keep %d c0 %d c1 %d c2 %d c3 %d c4 %d other %d stale %d\n", snap, keep == 0xffffffffu, n[0], n[1], n[2], n[3], n[4], n[5], stale); } }
    /* the game's turned view is 848 columns of the 854-wide screen: the strip right of it kept old pixels (a bar down the
     * right side); with the GPU it takes the view's last column, what it is included */
    const terrain_gview *gv = &t_gv[set];
    if (keep == 0xffffffffu && gv->vw > 0 && gv->vx0 + gv->vw < w && gv->vx0 + gv->vw > w - 32)
        for (int y = gv->vy0; y < gv->vy0 + gv->vh && y < h; y++) { uint32_t last = out[y * w + gv->vx0 + gv->vw - 1]; for (int x = gv->vx0 + gv->vw; x < w; x++) out[y * w + x] = last; }
}
