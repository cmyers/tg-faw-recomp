/* input.h: keyboard, mouse and scripted input (input.c) */
#ifndef TG_INPUT_H
#define TG_INPUT_H
#include "rtint.h"

/* the mouse in the game's 640x480 space; buttons (bit 0 left, bit 1 right). Callers hold ilock. */
extern int mx, my, mbtn;
extern volatile uint8_t arrow_held[128];   /* the host's own record of the arrow keys (keyboard stick fix) */

/* from the window, pad and scripts (callers hold ilock) */
void kbd_push_locked(uint8_t sc);     /* a scan code (0xE0 first for extended keys; bit 7 = released) */
void queue_mouse_locked(void);        /* mx, my, mbtn changed: an event for the game's handler */
void script_parse(void);              /* TG_KEYS, TG_INPUT */
void script_apply(void);              /* the scripted input that is due */

/* DOS and BIOS services (dos.c) */
int kbd_avail(void);
int kbd_read(void);
void kbd_flush(void);
void mouse_regs(uint32_t *ax, uint32_t *bx, uint32_t *cx, uint32_t *dx, uint32_t es_sel);   /* INT 33h */
void int16(void);

/* the machine (rt.c) */
uint32_t kbd_port_data(void);         /* port 0x60 */
uint32_t kbd_port_status(void);       /* port 0x64 */
int kbd_irq_take(int handler_ready);  /* a key for INT 9 (only while handler_ready): 1 = put on port 0x60 */
int mouse_event_ready(void);
uint32_t mouse_event_take(void);      /* the event's registers into R; returns the handler's address */
void mouse_latency(double *avg_ms, double *max_ms);   /* queue-to-delivery time since the last call */
void mouse_log_functions(void);       /* the INT 33h functions used, for the log */

/* save states */
void input_save(FILE *f, int *ok);
void input_load(FILE *f, int *ok);

#endif
