/*
 * vclock.so: a virtual clock for regression runs of the Linux (headless) runtime build.
 *   LD_PRELOAD=vclock.so VCLOCK_NS=<ns per clock read> ./tgrc_game GAME
 * Every clock_gettime() call moves the clock on by VCLOCK_NS nanoseconds (default 2000), and a
 * nanosleep() moves it on by the time asked for and returns at once. time() and CLOCK_REALTIME
 * start at a fixed date. The runtime is single-threaded on Linux, so a run is then exactly
 * reproducible: the same build with the same inputs gives the same screenshots and log, which is
 * what regress.sh compares between two versions of the source.
 * Test tool only; never linked into the game.
 */
#define _GNU_SOURCE
#include <time.h>
#include <stdlib.h>
#include <stdint.h>
#include <errno.h>

static int64_t vt = 1000000000LL;     /* nanoseconds since the virtual boot */
static int64_t step = -1;
static const int64_t epoch = 852076800LL;   /* 1 Jan 1997 00:00:00 UTC */

static void init(void) {
    if (step >= 0) return;
    const char *s = getenv("VCLOCK_NS");
    step = s ? atoll(s) : 2000;
}
int clock_gettime(clockid_t c, struct timespec *ts) {
    init();
    vt += step;
    int64_t t = vt + (c == CLOCK_REALTIME ? epoch * 1000000000LL : 0);
    ts->tv_sec = t / 1000000000LL; ts->tv_nsec = t % 1000000000LL;
    return 0;
}
int nanosleep(const struct timespec *req, struct timespec *rem) {
    init();
    if (!req || req->tv_nsec < 0 || req->tv_nsec > 999999999) { errno = EINVAL; return -1; }
    vt += (int64_t)req->tv_sec * 1000000000LL + req->tv_nsec;
    if (rem) { rem->tv_sec = 0; rem->tv_nsec = 0; }
    return 0;
}
int usleep(useconds_t us) { init(); vt += (int64_t)us * 1000; return 0; }
time_t time(time_t *out) {
    init();
    time_t t = (time_t)(epoch + vt / 1000000000LL);
    if (out) *out = t;
    return t;
}
