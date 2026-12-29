/* interp.h: the x86 interpreter for code built at run time (interp.c) */
#ifndef TG_INTERP_H
#define TG_INTERP_H
#include "rtint.h"

gfn interp_entry(uint32_t a);         /* a function that interprets the code at a until it returns */

#endif
