/* dosrun.h: a small real-mode DOS for the player's own DOS tools (the 1.1 updater; dosrun.c) */
#ifndef TG_DOSRUN_H
#define TG_DOSRUN_H
#include <stddef.h>
/* Run prog (in dir, which it sees as C:\) with args; its console output goes to out.
 * Returns its exit code, or -1 if it could not run. */
int dos_run(const char *dir, const char *prog, const char *args, char *out, size_t outsz);
#endif
