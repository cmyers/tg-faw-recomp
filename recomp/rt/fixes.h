/* fixes.h: the fixes to the game (fixes.c). The hooks the recompiled code calls are declared
 * in the generated funcs.h; these are the runtime's own calls. */
#ifndef TG_FIXES_H
#define TG_FIXES_H
#include "rtint.h"

extern double stick_hz;               /* keyboard stick rate (tgvm.ini stick_rate, TG_STICK_HZ) */
void sim_clock_patch(void);           /* at start: the frame timer's 1/10000 s scale */
void fixes_tick(void);                /* often (rt.c): the held radio voice, test and debug hooks */
void debug_voices(void);              /* TG_DEBUG_VOICES */

#endif
