/* terrain.h: the terrain fixes and the smooth terrain (terrain.c; the hooks are in the generated funcs.h) */
#ifndef TG_TERRAIN_H
#define TG_TERRAIN_H
#include "rtint.h"

enum { TERRAIN_ORIGINAL, TERRAIN_SMOOTH };
extern const char *const terrain_names[2];
extern int terrain_mode;              /* tgvm.ini terrain: original or 3d (TERRAIN_SMOOTH) */
void terrain_set_3d(int on);          /* terrain=3d (all its parts on) or original */
extern int terrain_noise;             /* tgvm.ini terrain_noise: procedural detail with terrain=smooth */
extern int terrain_fix;               /* tgvm.ini terrain_fix: banked terrain at its true width (4:3 and widescreen) */
extern int terrain_mesh;              /* tgvm.ini terrain_mesh: the near terrain as triangles (with terrain_color) */
extern int terrain_color;             /* tgvm.ini terrain_color: the terrain in full colour with terrain=smooth */
void terrain_present(void);           /* a frame is presented (wide.c) */
void terrain_snapshot(void);          /* a finished frame is copied for the window (video.c, under its lock) */
void terrain_apply(uint32_t *out, const uint8_t *raw, int w, int h, int pitch, int snap);   /* full-colour terrain onto a picture */
extern volatile int terrain_cycle_req;  /* Scroll Lock: original <-> 3d (display_win.c) */
enum { CLOUDS_ORIGINAL, CLOUDS_SMOOTH };
extern const char *const clouds_names[2];
extern int clouds_mode;               /* tgvm.ini clouds: smooth = the cloud layer's texture blended (and drawn by the GPU with terrain_gpu) */
extern const char *const terrain_distance_names[3];
extern int terrain_distance;           /* tgvm.ini terrain_distance (with terrain_gpu): 0 original, 1 far (2x), 2 farthest (3x) */

/* ---------- terrain_gpu: the terrain drawn by the window's GPU (terrain.c gathers, terrain_gpu_win.c draws) ---------- */
extern const char *const fog_names[2];
extern int fog_mode;                  /* tgvm.ini fog (with terrain_gpu): ahead (the game's), distance */
extern int terrain_3d;                /* tgvm.ini terrain_3d: the GPU terrain placed with the engine's 3D camera */
extern int terrain_gpu;               /* tgvm.ini terrain_gpu: the terrain mesh drawn by the window's GPU */
extern volatile int terrain_gpu_ready; /* set by the window once its GPU can draw it */
/* the map as the GPU takes it: 256 x 256 tiles, each the number of its height block and colour block; the
 * different blocks once each (64 x 64 bytes); heights through htab. A new version for every new map. */
typedef struct {
    uint32_t version, nh, nc;
    uint16_t hi[256 * 256], ci[256 * 256];
    uint8_t *hb, *cb;
    float htab[256];
    uint32_t ncl;                     /* the cloud layer's texture: 64 x 64 tiles (0x23c998), each the number of its block */
    uint16_t cli[64 * 64];
    uint8_t *clb;
    uint32_t nho, nco;                /* outside the map (cells whose x and y differ in bit 14): its own tiles and blocks */
    uint16_t hio[256 * 256], cio[256 * 256];
    uint8_t *hbo, *cbo;
} terrain_map;
#define TG_VT 1024                    /* entries of a view's vertical table */
#define TG_CR 2048                    /* rows of the square (cloud rows) */
/* One frame's main 3D view: the camera worked out from the game's rows, in the coordinates of the square the
 * terrain is drawn into (before the turn for a bank), and the turn from that square to the frame. A map point
 * (u, v) at height h is at square x = ccol + f * l / d (d, l: along and across the view from (cx, cy)) and
 * y = y0(d) + sc(d) * h, with y0 and sc * d from vt: entry i at d = dmin (dmax / dmin)^(i / (TG_VT - 1)), where
 * id0 = 1 / dmax and id1 = 1 / dmin. */
typedef struct {
    uint32_t stamp;
    double cx, cy, fx, fy, rx, ry, f, ccol;
    double id0, id1;
    double nearb, farb;               /* (farb: past the farthest row, y0(dmax) + farb (1/d - 1/dmax)) */
    int dist;                         /* terrain_distance: the GPU's reach, times the game's */
    double ya[3], yb[2]; int ycurve; /* y0(d) = ya0 + ya1 / d + ya2 / d^2, sc d = yb0 + yb1 / d (d in millions), fitted to the far rows (ycurve: used) */
    /* the engine's own 3D camera (what the aircraft are drawn with): world point (x, y, h) -> (x, -h, y) - pos, times
     * rot (out_i = sum_j in_j rot[3j + i]), screen = (cx + out0 fx / out2, cy + out1 fy / out2) in the frame; map u =
     * (x + 262144) * 256, v = (262144 - y) * 256; a height byte is hshift units high */
    double e3pos[3], e3rot[9], e3fx, e3fy, e3cx, e3cy; int hshift, e3ok;
    double clh[8], clo[2]; int cl3ok; /* the cloud layer: texels (u, v) = clo + ((h0 + h1 x + h2 y), (h3 + h4 x + h5 y)) / (1 + h6 x + h7 y),
                                       * x, y = square pixels / 1000 (cl3ok: fitted)*/
    int cl3d; double clH, clou, clov;  /* the cloud layer as a plane through the engine's camera: world height, texture offset (terrain.c t_cloud_plane) */
    int alt, cloud_alt;               /* the camera's height and the cloud layer's (0x23ca2c, 0x23ca30) */
    int fogmode;                      /* tgvm.ini fog: 0 ahead, 1 distance */
    double fog0, fog1, foglev;        /* the fog by ground distance: level 1 at fog0, rising fog1 levels a unit, up to foglev (smoothed) */                     /* below the nearest row: screen y for height 0 goes on as y0(dmin) + nearb (1/d - 1/dmin) */
    float vt[TG_VT][3];               /* y0, sc * d, haze level + 1 (0: none) */
    double m[6];                      /* square (sx, sy) -> frame: x = m0 sx + m1 sy + m2, y = m3 sx + m4 sy + m5 */
    int vx0, vy0, vw, vh;             /* the view's rectangle in the frame */
    int sqw;                          /* the square's width (columns the rows cover) */
    int nfog;                         /* haze levels in fog (level k: fog[k], palette index -> index) */
    uint8_t fog[64][256];
    uint8_t pal[768];                 /* the palette (6-bit) */
    double shade_k, shade_cell, fade0, fade1;   /* the hillshade as terrain.c t_light */
    int noise;                        /* terrain_noise */
    int edge;                         /* the blend between cells covers 1/edge of the way (TG_TERRAIN_EDGE) */
    float htab[256];                  /* this view's height table (0x2626b0 changes with the flight) */
    const terrain_map *map;
    int terrain_ok;                   /* the camera is known (else only the cloud rows) */
    double cfog;                      /* the game's own fog near the cloud layer (0xc2824): how strong, 0..1 (level / 32) */
    int seamap;                       /* a sea mission (0x23ca18 bit 0x80: the ground is the flat sea at height 0, 0xc7d08/0xc7d28; the map's heights are not its) */
    int skyidx;                       /* the sky's fill colour (palette index, 0x236514) */
    double cltr;                      /* the translucent cloud layer just above it (class 4 pixels): the cloud's share, 0..1 (terrain.c t_cloud_row tr) */
    int flat;                         /* the ground is flat (no heights): the sea missions' flat rows (terrain.c t_flat_row) */
    int ncr;                          /* cloud rows in this view (cr: by square row; its texture point u = cr[0] + cr[1] x,
                                       * v = cr[2] + cr[3] x at square x; crh: haze level + 1, -1 = no cloud there) */
    float cr[TG_CR][4], crh[TG_CR];
} terrain_gview;
int terrain_gpu_view(terrain_gview *out, int snap);   /* the view of the frame shown (snap: the window's copy); 0: none */

#endif
