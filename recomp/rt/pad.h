/* pad.h: game controllers (XInput) and their tgvm.ini bindings (pad.c) */
#ifndef TG_PAD_H
#define TG_PAD_H
#include "rtint.h"

enum { PB_UP, PB_DOWN, PB_LEFT, PB_RIGHT, PB_START, PB_BACK, PB_L3, PB_R3, PB_LB, PB_RB, PB_X10, PB_X11,
       PB_A, PB_B, PB_X, PB_Y, PB_LT, PB_RT, PB_N };
/* a binding is up to 4 keys; with "|" between them each press sends the next one (a view cycle) */
struct pad_bind { uint16_t sc[4]; int n, cycle, next; };
extern struct pad_bind pad_map[PB_N];
typedef struct { int on, invert_y, layout; double deadzone, curve, range, cursor; } pad_cfg_t;
extern pad_cfg_t padcfg;

int pad_parse(const char *s, struct pad_bind *b);       /* key names to a binding; 0 = unknown name */
void pad_name(const struct pad_bind *b, char *out, size_t sz);
void pad_defaults(void);                                /* the default bindings */

/* tgvm.ini (settings.c) */
void pad_cfg_defaults(void);
int pad_cfg_key(const char *k, const char *v);          /* 1 = a pad setting */
void pad_cfg_save(FILE *f);

void pad_poll(void);                                    /* often, from the game thread (rt.c) */
void pad_stick(int16_t *roll, int16_t *pitch);          /* kbd_stick (fixes.c): the left stick, when off centre */

#endif
