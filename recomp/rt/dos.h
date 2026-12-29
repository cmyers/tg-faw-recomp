/* dos.h: DOS (INT 21h), DPMI (INT 31h), the game's paths, and the other software interrupts (dos.c) */
#ifndef TG_DOS_H
#define TG_DOS_H
#include "rtint.h"

void host_int(int n);                 /* a software interrupt the game has not hooked */
#ifndef _WIN32
void ci_fix(char *path);              /* each path component found whatever its case */
#endif
uint32_t dos_heap_end(void);          /* the end of the DPMI heap (save states) */
/* save states: the memory allocators, and the open files (path and position) */
void dos_save_heap(FILE *f, int *ok);
void dos_load_heap(FILE *f, int *ok);
void dos_save_files(FILE *f, int *ok);
void dos_load_files(FILE *f, int *ok);

#endif
