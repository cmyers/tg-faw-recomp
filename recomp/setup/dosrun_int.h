/* dosrun_int.h: what dosrun.c shares with its real-mode interpreter rmcpu.c (memory, registers) */
#ifndef TG_DOSRUN_INT_H
#define TG_DOSRUN_INT_H
#include <windows.h>
#include <stdint.h>
#include <winhvplatformdefs.h>                /* WHV_REGISTER_VALUE: the register layout rmcpu.c shares */

#define DR_MEM      0x110000                 /* 1 MB and the HMA */
extern uint8_t *dr_m;                        /* the program's memory */
extern int dr_done;                          /* 1 = it exited, 2 = stopped */
/* the interpreter's registers, written back at each stop */
enum { R_AX, R_BX, R_CX, R_DX, R_SI, R_DI, R_BP, R_SP, R_IP, R_FL, R_CS, R_DS, R_ES, R_SS, R_N };
extern WHV_REGISTER_VALUE dr_r[R_N];
#define RX(i) ((uint16_t)dr_r[i].Reg64)
#define SEG(i) (dr_r[i].Segment.Selector)
void dr_setseg(int i, uint16_t s);
/* rmcpu.c, the interpreter */
void rm_from_dr(void);                       /* its registers from dr_r */
void rm_to_dr(void);                         /* and back */
long rm_run(void);                           /* run until a HLT (its address), -1 (an instruction it cannot run), -2 (dr_done) */
uint16_t rm_cs(void);                        /* where it is */
uint16_t rm_ip(void);
#endif
