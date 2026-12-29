/*
 * rtint.h: what the runtime's own modules share (the generated code sees only rt.h). Include it
 * first in every runtime .c file.
 *
 *   host.c       log, errors, clock, sleeping; the locks the window and sound threads share
 *   main.c       start-up and crash reports        loader.c   the game EXE and game.dll
 *   rt.c         the machine: descriptors, function lookup, interrupts, PIT/PIC, ports, IRQs
 *   interp.c     x86 interpreter for code built at run time
 *   game.c       the game build and its addresses (A())   fixes.c   the game fixes (fixes.txt hooks)
 *   dos.c        DOS, DPMI, paths, mods                    video.c   VGA/VESA, frames, screenshots
 *   input.c      keyboard, mouse, scripted input           pad.c     XInput pads
 *   overlay.c    the controller screen and messages        sb.c      Sound Blaster 16 (common/sb16.c)
 *   settings.c   tgvm.ini                                  wide.c    widescreen
 *   terrain.c    terrain fixes and the smooth terrain
 *   savestate.c  quick save and load                       display_win.c  the window (Windows)
 *   env.c        the TG_* switches
 */
#ifndef TG_RTINT_H
#define TG_RTINT_H
#define _GNU_SOURCE
#include "rt.h"
#include "hostcfg.h"
#include "env.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>
#include <math.h>
#include <time.h>
#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <mmsystem.h>
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#define PSEP "\\"
#else
#include <unistd.h>
#include <dirent.h>
#include <fnmatch.h>
#include <strings.h>
#define _O_BINARY 0
#define PSEP "/"
#endif

/* ---------- threads (Windows: the window, pad and sound threads; Linux builds have none) ---------- */
#ifdef _WIN32
extern CRITICAL_SECTION vlock, ilock, slock;   /* video memory, input queues, finished frame (the sound card's: sb16.c) */
#define LOCK(l) EnterCriticalSection(&l)
#define UNLOCK(l) LeaveCriticalSection(&l)
#else
#define LOCK(l) ((void)0)
#define UNLOCK(l) ((void)0)
#endif

/* ---------- guest memory layout ---------- */
#define GUEST_MEM   (128u << 20)
#define HEAP_BASE   0x02000000u
#define STUB_BASE   0xF2000u          /* 256 two-byte "vectors": the BIOS/DOS default handlers */
#define IRQ_RET     0xF3000u          /* return address of a delivered interrupt */
#define MCB_RET     0xF3010u          /* return address of a mouse callback */
#define SEL_CODE    0x08
#define SEL_DATA    0x10
#define NDESC       512
#define G8(a)  M[a]
#define G16(a) (*(uint16_t *)(M + (a)))
#define G32(a) (*(uint32_t *)(M + (a)))

/* ---------- host (host.c) ---------- */
extern FILE *logfp;
extern double t0;                     /* when the program started (now_s) */
extern int headless;                  /* TG_HEADLESS: no window, no sound output */
extern const char *gamedir;           /* the game folder */
extern char data_dir[1024];           /* settings, log, saves, mods: next to the program */
void lg(const char *fmt, ...);
void die(const char *fmt, ...);       /* log, tell, exit(3) */
double now_s(void);
void sleep_ms(int ms);

/* ---------- registers (the CPU state R of rt.h) ---------- */
enum { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };
#define AX (R.r[EAX] & 0xFFFF)
#define AL (R.r[EAX] & 0xFF)
#define AH ((R.r[EAX] >> 8) & 0xFF)
#define BX (R.r[EBX] & 0xFFFF)
#define CX (R.r[ECX] & 0xFFFF)
#define DX (R.r[EDX] & 0xFFFF)
static inline void set16(int r, uint32_t v) { R.r[r] = (R.r[r] & 0xFFFF0000u) | (v & 0xFFFF); }
static inline void setAL(uint32_t v) { R.r[EAX] = (R.r[EAX] & 0xFFFFFF00u) | (v & 0xFF); }
static inline void setAH(uint32_t v) { R.r[EAX] = (R.r[EAX] & 0xFFFF00FFu) | ((v & 0xFF) << 8); }
static inline uint32_t get_flags(void) { return flags_get(R.fop, R.fa, R.fb, R.fr, R.fc); }
static inline void set_flags(uint32_t f) { R.fop = FOP(K_FLAGS, 2); R.fr = f; }
static inline void cf(int on) { set_flags((get_flags() & ~1u) | (on ? 1 : 0)); }
static inline void zf(int on) { set_flags((get_flags() & ~0x40u) | (on ? 0x40 : 0)); }
static inline void set16v(uint32_t *r, uint32_t v) { *r = (*r & 0xFFFF0000u) | (v & 0xFFFF); }   /* a register's low 16 bits */
static inline void push32(uint32_t v) { R.r[ESP] -= 4; WR32(R.r[ESP], v); }
static inline uint32_t pop32(void) { uint32_t v = RD32(R.r[ESP]); R.r[ESP] += 4; return v; }

#endif
