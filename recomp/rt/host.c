/* host.c: the runtime's log, errors, clock and sleeping, and the locks its threads share */
#include "rtint.h"

FILE *logfp;
double t0;
int headless;
const char *gamedir = ".";
char data_dir[1024] = ".";
#ifdef _WIN32
CRITICAL_SECTION vlock, ilock, slock;
#endif

void lg(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vfprintf(logfp, fmt, ap); va_end(ap); fflush(logfp); }
void die(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vfprintf(logfp, fmt, ap); va_end(ap); fflush(logfp);
    if (logfp != stderr) { va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); }
#ifdef _WIN32
    if (!headless) {
        char msg[1024];
        va_start(ap, fmt);
        vsnprintf(msg, sizeof msg, fmt, ap);
        va_end(ap);
        MessageBoxA(NULL, msg, "Top Gun: Fire at Will", MB_OK | MB_ICONERROR);
    }
#endif
    exit(3);
}
double now_s(void) {
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / f.QuadPart;
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec * 1e-9;
#endif
}
void sleep_ms(int ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L }; nanosleep(&ts, NULL);
#endif
}
