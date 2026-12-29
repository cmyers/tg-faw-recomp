/* savestate.h: quick save and load (savestate.c); each module saves its own state with these */
#ifndef TG_SAVESTATE_H
#define TG_SAVESTATE_H
#include "rtint.h"

extern volatile int ss_request;       /* 1 = save, 2 = load (keys, pad: the window and pad threads) */
extern double ss_msg_t;               /* a short message on screen (overlay.c) and when it was set */
extern char ss_msg[96];
int savestate_poll(void);             /* kbd_stick (fixes.c), once a flight frame: 1 = a state was loaded */
int ss_put(FILE *f, const void *p, size_t n);
int ss_get(FILE *f, void *p, size_t n);

#endif
