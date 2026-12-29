/* game.h: which build of the game this is, and where things are in it (game.c) */
#ifndef TG_GAME_H
#define TG_GAME_H
#include "rtint.h"

extern int game_build;                /* 10 = v1.0, 11 = v1.1, 0 = unknown */
uint32_t A(uint32_t v10);             /* a v1.0 address (as in the notes) in this build, + SHIFT */

#endif
