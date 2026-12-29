/*
 * env.h: the runtime's TG_* environment switches, for automated tests and debugging. Every one is
 * listed (with what it does) in env.c, and read once when the program starts (env_init); the
 * runtime never changes its own environment, so they hold for the whole run.
 */
#ifndef TG_ENV_H
#define TG_ENV_H

typedef enum {
    /* test runs */
    ENV_HEADLESS, ENV_MUTE, ENV_SECONDS, ENV_FPS, ENV_LOG, ENV_SHOTS, ENV_SHOT_EVERY, ENV_SHOT_FROM,
    ENV_DUMP_FRAMES, ENV_MOVIE_SHOTS, ENV_WAV, ENV_KEYS, ENV_INPUT, ENV_PAD, ENV_SAVE_AT, ENV_LOAD_AT, ENV_END_AT,
    /* the game and its settings */
    ENV_EXE, ENV_INI, ENV_ARGS, ENV_GAME_DLL, ENV_WIDE, ENV_TERRAIN_FIX, ENV_TERRAIN, ENV_TERRAIN_EDGE, ENV_TERRAIN_NOISE, ENV_TERRAIN_COLOR, ENV_TERRAIN_SHADE, ENV_TERRAIN_MESH, ENV_TERRAIN_GPU, ENV_CLOUDS, ENV_TERRAIN_DIST, ENV_TERRAIN_3D, ENV_FOG, ENV_MOVIE_FILTER, ENV_STICK_HZ, ENV_VOLUME, ENV_ARROWS_LOOK,
    ENV_NO_SOUND, ENV_NO_DECLICK, ENV_NO_DATA_FIXES,
    /* debugging logs */
    ENV_PROFILE, ENV_DEBUG_SEGS, ENV_DEBUG_DISC, ENV_DEBUG_VOICES, ENV_DEBUG_FUEL, ENV_DEBUG_PAD,
    ENV_DEBUG_DMA, ENV_DEBUG_DSP, ENV_DEBUG_CAPTURE,
    ENV_COUNT
} env_id;

void env_init(void);                          /* reads them all: first thing in main */
const char *env_str(env_id e);                /* the value, NULL when not set */
int env_on(env_id e);                         /* set (to anything, even empty) */
double env_num(env_id e, double unset);       /* atof of the value, or unset */
int env_int(env_id e, int unset);             /* atoi of the value, or unset */
const char *env_get(const char *name);        /* the same by name (common/ code); NULL if not listed */

#endif
