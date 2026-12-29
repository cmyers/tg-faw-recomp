/* sb.c: the runtime's side of the Sound Blaster 16 emulation (common/sb16.c) */
#include "rtint.h"
#include "sb.h"

uint8_t *sb_host_mem(uint32_t lin) { return M + lin; }
void sb_host_irq(void) { R.poll = 1; }      /* the generated code polls interrupts at its next back-edge or call */
const char *sb_host_env(const char *name) { return env_get(name); }
