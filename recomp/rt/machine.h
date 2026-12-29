/* machine.h: the emulated PC around the recompiled code (rt.c): descriptors, interrupt vectors,
 * the interrupt controller and timer, interrupt delivery */
#ifndef TG_MACHINE_H
#define TG_MACHINE_H
#include "rtint.h"

/* ---------- descriptors (an emulated LDT; DPMI manages it, dos.c) ---------- */
typedef struct { uint32_t base, limit; uint8_t access, flags, used; } desc_t;
extern desc_t desc[NDESC];
static inline uint32_t sel_of(int i) { return (uint32_t)(i << 3) | 4; }
static inline int idx_of(uint32_t sel) { return (sel >> 3) & (NDESC - 1); }
uint32_t desc_alloc(uint32_t base, uint32_t limit, int code);
uint32_t sel_base(uint32_t sel);

/* ---------- interrupt vectors ---------- */
typedef struct { uint32_t sel, off; int hooked; } vector_t;
extern vector_t ivt[256];
void vec_set(int v, uint32_t sel, uint32_t off);

extern int in_service_wait;           /* waiting inside a video service: deliver timer and card interrupts, not mouse callbacks */

/* ---------- timing and the log's statistics ---------- */
void rt_perf_start(void);             /* the periodic statistics count from now */
void rt_stop_after(double seconds);   /* TG_SECONDS: stop then (0 = never) */

/* ---------- save states (savestate.c): CPU, descriptors, vectors, in-service IRQs, timer ---------- */
void machine_save(FILE *f, int *ok);
void machine_load(FILE *f, int *ok);
void machine_clock_restart(void);     /* after a load: the timer counts from now */

#endif
