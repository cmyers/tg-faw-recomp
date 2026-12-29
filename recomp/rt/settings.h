/* settings.h: tgvm.ini (settings.c; the items: common/hostcfg.c, pad.c) */
#ifndef TG_SETTINGS_H
#define TG_SETTINGS_H
#include "rtint.h"

void cfg_load(void);                  /* read (or create) tgvm.ini next to the program; sets wide_mode_w */
void cfg_save(void);

#endif
