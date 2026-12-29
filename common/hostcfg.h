/*
 * hostcfg.h: the general settings in tgvm.ini (display, sound, stick, terrain). The runtime adds
 * its own items after these (rt/settings.c; see ini.h).
 */
#ifndef TG_HOSTCFG_H
#define TG_HOSTCFG_H
#include "ini.h"

enum { DISP_WINDOWED, DISP_BORDERLESS, DISP_FULLSCREEN };
enum { SCALE_SHARP, SCALE_SMOOTH, SCALE_PIXEL };

typedef struct {
    int display, width, height, scaling, vsync, fps_cap, superhi;
    int movie_fill;               /* movie_scanlines=off: the black lines between movie lines are filled */
    double volume, stick_hz, filter_hz;
} host_cfg;

extern host_cfg cfg;
extern const char *const disp_names[3], *const scale_names[3];
extern ini_item host_items[];     /* the tgvm.ini items for cfg, in file order */
extern const int host_nitems;

#endif
