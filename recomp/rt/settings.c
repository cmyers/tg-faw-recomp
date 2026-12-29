/*
 * Settings: tgvm.ini next to the program (the name of the earlier hypervisor version's file, with
 * the same keys and defaults). The general items are in common/hostcfg.c; widescreen and the rest
 * are the runtime's own, and the pad_* keys are pad.c's.
 */
#include "rtint.h"
#include "settings.h"
#include "pad.h"
#include "video.h"
#include "wide.h"
#include "terrain.h"

static char cfg_path[1024];
static int cfg_widescreen;                         /* widescreen=on (wide.c: wide_mode_w) */
static const char *const movie_names[2] = { "original", "smooth" };
static ini_item rt_items[] = {
    { .key = "widescreen", .kind = INI_ONOFF, .value = &cfg_widescreen, .def = 1, .added = 1,
      .comment = "; widescreen: on = 16:9, the 3D view widened around the centred cockpit and menus; off = the original 640x480 4:3\n" },
    { .key = "terrain_fix", .kind = INI_ONOFF, .value = &terrain_fix, .def = 1, .added = 1,
      .comment = "; terrain_fix: on = banked terrain drawn at its true width; off = the original, where the terrain is drawn\n"
                 ";   narrower than the aircraft and changes width in steps as the aircraft banks\n" },
    { .key = "terrain", .kind = INI_CHOICE, .value = &terrain_mode, .def = TERRAIN_SMOOTH, .names = terrain_names, .nnames = 2, .added = 1,
      .comment = "; terrain: 3d = the terrain, sea and clouds drawn in true 3D by the graphics card at the window's own resolution,\n"
                 ";   out to the horizon; original = the game's own blocky terrain at its TERRAIN_DETAIL setting (Scroll Lock switches)\n" },
    { .key = "fog", .kind = INI_CHOICE, .value = &fog_mode, .def = 0, .names = fog_names, .nnames = 2, .added = 1,
      .comment = "; fog (terrain=3d): ahead = by distance straight ahead, as the game (a straight haze band at the horizon, which\n"
                 ";   slides over the ground as you turn); distance = by real distance (stays on the ground, but over open sea the\n"
                 ";   band bends down at the sides of a wide view)\n" },
    { .key = "terrain_distance", .kind = INI_CHOICE, .value = &terrain_distance, .def = 1, .names = terrain_distance_names, .nnames = 3, .added = 1,
      .comment = "; terrain_distance (terrain=3d): far / farthest = the terrain drawn out to 2 / 3 times the game's distance, the fog\n"
                 ";   moved out with it; original = the game's own distance and fog\n" },
    { .key = "clouds", .kind = INI_CHOICE, .value = &clouds_mode, .def = CLOUDS_SMOOTH, .names = clouds_names, .nnames = 2, .added = 1,
      .comment = "; clouds (with terrain_color): smooth = the cloud layer's texture blended between its texels (drawn by the graphics card at the\n"
                 ";   window's resolution with terrain_gpu); original = the game's own blocky cloud layer\n" },
    { .key = "movie_filter", .kind = INI_CHOICE, .value = &movie_filter, .def = MOVIE_SMOOTH, .names = movie_names, .nnames = 2, .added = 1,
      .comment = "; movie_filter: smooth = the videos scaled to the window from their own 320x200 frames, with block edges and colour\n"
                 ";   steps smoothed (with the game's MOVIE=HI16 and DPIX=ON); original = the game's doubled pixels (movie_scanlines applies)\n" },
};
void cfg_save(void) {
    FILE *f = fopen(cfg_path, "w"); if (!f) return;
    ini_write(f, host_items, host_nitems);
    ini_write(f, rt_items, INI_COUNT(rt_items));
    pad_cfg_save(f);
    fclose(f);
}
static void movie_cfg(void) {
    const char *e = env_str(ENV_MOVIE_FILTER);     /* tests: TG_MOVIE_FILTER=smooth or original */
    if (e) movie_filter = !strcmp(e, "original") ? MOVIE_ORIGINAL : MOVIE_SMOOTH;
    lg("settings: movie_filter=%s\n", movie_names[movie_filter]);
}
static void wide_cfg(void) {
    wide_mode_w = cfg_widescreen ? 854 : 0;
    wide_mode_w = env_int(ENV_WIDE, wide_mode_w);   /* tests: TG_WIDE=854 or 0 */
    if (wide_mode_w <= 640 || wide_mode_w > 1024) wide_mode_w = 0;
    terrain_fix = env_int(ENV_TERRAIN_FIX, terrain_fix) != 0;   /* tests: TG_TERRAIN_FIX=0 or 1 */
    terrain_mode = env_int(ENV_TERRAIN, terrain_mode) ? TERRAIN_SMOOTH : TERRAIN_ORIGINAL;   /* tests: TG_TERRAIN=0 or 1 */
    terrain_set_3d(terrain_mode == TERRAIN_SMOOTH);   /* (terrain=3d: every part of it on; the TG_ switches below are for tests) */
    terrain_noise = env_int(ENV_TERRAIN_NOISE, terrain_noise) != 0;   /* tests: TG_TERRAIN_NOISE=0 or 1 */
    terrain_color = env_int(ENV_TERRAIN_COLOR, terrain_color) != 0;   /* tests: TG_TERRAIN_COLOR=0 or 1 */
    terrain_mesh = env_int(ENV_TERRAIN_MESH, terrain_mesh) != 0;      /* tests: TG_TERRAIN_MESH=0 or 1 */
    terrain_gpu = env_int(ENV_TERRAIN_GPU, terrain_gpu) != 0;         /* tests: TG_TERRAIN_GPU=0 or 1 */
    clouds_mode = env_int(ENV_CLOUDS, clouds_mode) ? CLOUDS_SMOOTH : CLOUDS_ORIGINAL;   /* tests: TG_CLOUDS=0 or 1 */
    terrain_3d = env_int(ENV_TERRAIN_3D, terrain_3d) != 0;          /* tests: TG_TERRAIN_3D=0 or 1 */
    fog_mode = env_int(ENV_FOG, fog_mode) ? 1 : 0;   /* tests: TG_FOG=0 (ahead) or 1 (distance) */
    terrain_distance = env_int(ENV_TERRAIN_DIST, terrain_distance);   /* tests: TG_TERRAIN_DIST=0, 1 or 2 */
    if (terrain_distance < 0 || terrain_distance > 2) terrain_distance = 1;
    lg("settings: terrain_fix=%s terrain=%s (noise %s colour %s mesh %s gpu %s) clouds=%s\n", terrain_fix ? "on" : "off",
       terrain_names[terrain_mode], terrain_noise ? "on" : "off", terrain_color ? "on" : "off", terrain_mesh ? "on" : "off", terrain_gpu ? "on" : "off", clouds_names[clouds_mode]);
    if (wide_mode_w) lg("settings: widescreen %dx480\n", wide_mode_w); else lg("settings: widescreen off\n");
}
void cfg_load(void) {
    ini_defaults(host_items, host_nitems);
    ini_defaults(rt_items, INI_COUNT(rt_items));
    pad_cfg_defaults();
    snprintf(cfg_path, sizeof cfg_path, "%s" PSEP "tgvm.ini", data_dir);
    FILE *f = fopen(cfg_path, "r");
    if (!f) { cfg_save(); lg("settings: created %s\n", cfg_path); wide_cfg(); movie_cfg(); return; }
    char line[256], *k, *v; int has_pad = 0;
    while (ini_next(f, line, sizeof line, &k, &v)) {
        if (pad_cfg_key(k, v)) has_pad = 1;
        else if (!ini_set(host_items, host_nitems, k, v)) ini_set(rt_items, INI_COUNT(rt_items), k, v);
    }
    fclose(f);
    /* settings that are new since the file was written: it is written again with them */
    if (ini_missing(host_items, host_nitems) || ini_missing(rt_items, INI_COUNT(rt_items)) || !has_pad) cfg_save();
    wide_cfg();
    movie_cfg();
    lg("settings: display=%s %dx%d scaling=%s vsync=%s fps_cap=%d\n", disp_names[cfg.display], cfg.width, cfg.height,
       scale_names[cfg.scaling], cfg.vsync ? "on" : "off", cfg.fps_cap);
}
