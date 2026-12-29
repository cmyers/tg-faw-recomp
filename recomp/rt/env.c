/* env.c: the TG_* environment switches (see env.h), each with what it does */
#include "env.h"
#include <stdlib.h>
#include <string.h>

static const struct { const char *name, *what; } env_list[ENV_COUNT] = {
    [ENV_HEADLESS]      = { "TG_HEADLESS",      "no window, no sound output (automated runs); errors are not shown in a box" },
    [ENV_MUTE]          = { "TG_MUTE",          "play silence (the sound card and TG_WAV still run)" },
    [ENV_SECONDS]       = { "TG_SECONDS",       "stop after this many seconds (and take an \"end\" screenshot)" },
    [ENV_FPS]           = { "TG_FPS",           "frames per second to pace to without v-sync (0 = no cap)" },
    [ENV_LOG]           = { "TG_LOG",           "log file (default tgrc.log next to the program; none when headless)" },
    [ENV_SHOTS]         = { "TG_SHOTS",         "screenshots (PPM) in shots/: every TG_SHOT_EVERY seconds and at mode changes" },
    [ENV_SHOT_EVERY]    = { "TG_SHOT_EVERY",    "seconds between screenshots (default 1)" },
    [ENV_SHOT_FROM]     = { "TG_SHOT_FROM",     "first screenshot after this many seconds (default 0)" },
    [ENV_DUMP_FRAMES]   = { "TG_DUMP_FRAMES",   "from:to seconds: every finished frame to shots/" },
    [ENV_MOVIE_SHOTS]   = { "TG_MOVIE_SHOTS",   "WxH: with TG_DUMP_FRAMES, movie frames also as a WxH window shows them (movie_filter=smooth, Windows)" },
    [ENV_WAV]           = { "TG_WAV",           "record everything the sound card plays to this WAV file (Windows)" },
    [ENV_KEYS]          = { "TG_KEYS",          "scripted keys: secs:scancode:hold;..." },
    [ENV_INPUT]         = { "TG_INPUT",         "scripted mouse: secs:x,y,buttons;..." },
    [ENV_PAD]           = { "TG_PAD",           "scripted pad: secs:buttons,lx,ly,rx,ry,lt,rt;... (pad.c)" },
    [ENV_SAVE_AT]       = { "TG_SAVE_AT",       "quick save at this many seconds (in flight)" },
    [ENV_LOAD_AT]       = { "TG_LOAD_AT",       "quick load at this many seconds (in flight)" },
    [ENV_END_AT]        = { "TG_END_AT",        "the mission ends by itself at this many seconds (as the script's end op)" },
    [ENV_EXE]           = { "TG_EXE",           "another game EXE than the game folder's REL586.EXE" },
    [ENV_INI]           = { "TG_INI",           "another TOPGUN.INI than the game folder's" },
    [ENV_ARGS]          = { "TG_ARGS",          "the game's command line (default SUPERHI when tgvm.ini superhi=on)" },
    [ENV_GAME_DLL]      = { "TG_GAME_DLL",      "another game.dll (TG_DLL builds); it must fit the EXE" },
    [ENV_WIDE]          = { "TG_WIDE",          "widescreen width (854) or 0, over tgvm.ini" },
    [ENV_TERRAIN_FIX]   = { "TG_TERRAIN_FIX",   "terrain_fix over tgvm.ini: 0 = original banked terrain width, 1 = true width" },
    [ENV_TERRAIN]       = { "TG_TERRAIN",       "terrain over tgvm.ini: 0 = original, 1 = smooth" },
    [ENV_TERRAIN_EDGE]  = { "TG_TERRAIN_EDGE",  "terrain=smooth: colour blend between cells over 1/N of a cell (default 3, 1 = all the way)" },
    [ENV_TERRAIN_NOISE] = { "TG_TERRAIN_NOISE", "terrain=smooth: terrain_noise over tgvm.ini: 0 or 1" },
    [ENV_TERRAIN_COLOR] = { "TG_TERRAIN_COLOR", "terrain=smooth: terrain_color over tgvm.ini: 0 or 1" },
    [ENV_TERRAIN_SHADE] = { "TG_TERRAIN_SHADE", "terrain_color: hillshade strength (default 1, 0 = none)" },
    [ENV_TERRAIN_MESH]  = { "TG_TERRAIN_MESH",  "terrain_mesh over tgvm.ini: 0 or 1" },
    [ENV_TERRAIN_GPU]   = { "TG_TERRAIN_GPU",   "terrain_gpu over tgvm.ini: 0 or 1" },
    [ENV_CLOUDS]        = { "TG_CLOUDS",        "clouds over tgvm.ini: 0 (original) or 1 (smooth)" },
    [ENV_TERRAIN_DIST]  = { "TG_TERRAIN_DIST",  "terrain_distance over tgvm.ini: 0 original, 1 far, 2 farthest" },
    [ENV_TERRAIN_3D]    = { "TG_TERRAIN_3D",    "terrain_3d over tgvm.ini: 0 or 1" },
    [ENV_FOG]           = { "TG_FOG",           "fog over tgvm.ini: 0 ahead, 1 distance" },
    [ENV_MOVIE_FILTER]  = { "TG_MOVIE_FILTER",  "smooth or original: movie_filter, over tgvm.ini" },
    [ENV_STICK_HZ]      = { "TG_STICK_HZ",      "keyboard stick rate, over tgvm.ini stick_rate" },
    [ENV_VOLUME]        = { "TG_VOLUME",        "output volume, over tgvm.ini volume" },
    [ENV_ARROWS_LOOK]   = { "TG_ARROWS_LOOK",   "arrows go to the game's key table as the original (they also turn the camera)" },
    [ENV_NO_SOUND]      = { "TG_NO_SOUND",      "no sound card" },
    [ENV_NO_DECLICK]    = { "TG_NO_DECLICK",    "no de-click ramps on the sound output" },
    [ENV_NO_DATA_FIXES] = { "TG_NO_DATA_FIXES", "the game's data as it is: no UIROOMS.DAT Esc fix, no TOPGUN_TGVM.RES" },
    [ENV_PROFILE]       = { "TG_PROFILE",       "from this many seconds: which recompiled functions the polls land in (logged at TG_SECONDS)" },
    [ENV_DEBUG_SEGS]    = { "TG_DEBUG_SEGS",    "log segment register loads" },
    [ENV_DEBUG_DISC]    = { "TG_DEBUG_DISC",    "the CD drive holds this disc (1 or 2)" },
    [ENV_DEBUG_VOICES]  = { "TG_DEBUG_VOICES",  "log the game's sound slots and SOS samples when they change" },
    [ENV_DEBUG_FUEL]    = { "TG_DEBUG_FUEL",    "log fuel tanks and weight once a second" },
    [ENV_DEBUG_PAD]     = { "TG_DEBUG_PAD",     "log pad throttle and stick" },
    [ENV_DEBUG_DMA]     = { "TG_DEBUG_DMA",     "log DMA controller port accesses" },
    [ENV_DEBUG_DSP]     = { "TG_DEBUG_DSP",     "log sound card DSP commands" },
    [ENV_DEBUG_CAPTURE] = { "TG_DEBUG_CAPTURE", "check that captured sound frames did not change after capture" },
};
static const char *env_val[ENV_COUNT];

void env_init(void) { for (int i = 0; i < ENV_COUNT; i++) env_val[i] = getenv(env_list[i].name); }
const char *env_str(env_id e) { return env_val[e]; }
int env_on(env_id e) { return env_val[e] != NULL; }
double env_num(env_id e, double unset) { return env_val[e] ? atof(env_val[e]) : unset; }
int env_int(env_id e, int unset) { return env_val[e] ? atoi(env_val[e]) : unset; }
const char *env_get(const char *name) {
    for (int i = 0; i < ENV_COUNT; i++) if (!strcmp(env_list[i].name, name)) return env_val[i];
    return NULL;
}
