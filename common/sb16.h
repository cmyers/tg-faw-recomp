/*
 * sb16.h: the Sound Blaster 16 / Pro that the recompiled game's runtime emulates
 * (sb16.c): DSP, mixer, the 8237 DMA controllers, the transfer clock and block interrupts, and
 * on Windows the output through waveOut (capture FIFO, de-click, resampling, low-pass, TG_WAV).
 * The program supplies the few things it needs from its host (the adapter: recomp/rt/sb.c).
 */
#ifndef TG_SB16_H
#define TG_SB16_H
#include <stdint.h>
#include <stdio.h>

/* ---------- the card ---------- */
extern int sb_irq;                    /* its IRQ line (7) */
extern volatile int sb_edge;          /* a block interrupt the PIC hasn't delivered yet */
extern volatile int sb_irq_pending;   /* raised and not yet acknowledged: bit 0 8-bit, bit 1 16-bit */
extern long sb_irqs;                  /* delivered (the program counts them, for its log) */
extern double sb_volume, sb_filter_hz;   /* tgvm.ini volume and audio_filter */
void sb_init(void);                   /* reset state; on Windows also the output and capture threads */
int sb_port_in(uint32_t port, uint32_t *v);   /* 1 = a card or DMA controller port */
int sb_port_out(uint32_t port, uint32_t v);
void sb_tick(void);                   /* the transfer up to now: block interrupts that are due */
int sb_playing(void);                 /* a DMA transfer is running */
void sb_freeze(int on);               /* the game is paused: the card stands still */
/* save states: the card's whole state */
void sb_save(FILE *f, int *ok);
void sb_load(FILE *f, int *ok);

/* ---------- supplied by the program ---------- */
uint8_t *sb_host_mem(uint32_t lin);   /* guest memory at a linear address */
void sb_host_irq(void);               /* a block interrupt was raised: look at interrupts soon */
const char *sb_host_env(const char *name);   /* a TG_* switch, NULL when not set */
void lg(const char *fmt, ...);
double now_s(void);
extern double t0;

#endif
