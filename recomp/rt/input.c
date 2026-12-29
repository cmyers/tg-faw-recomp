/*
 * Keyboard, mouse and scripted input, shared between the window thread and the game: scan
 * codes go to the game's INT 9 handler through port 0x60, or to the BIOS buffer while the game has handed INT 9 back (text boxes).
 */
#include "rtint.h"
#include "input.h"
#include "machine.h"
#include "game.h"
#include "savestate.h"

static uint8_t kq[256]; static volatile int kq_r, kq_w; static uint8_t kbd_data;
static uint16_t biosq[32]; static volatile int bq_r, bq_w;
int mx = 320, my = 240, mbtn;
static int mxmax = 639, mymax = 479;
#define DRV_X(x) ((x) * (mxmax + 1) / 640)
#define DRV_Y(y) ((y) * (mymax + 1) / 480)
static uint32_t mcb_off, mcb_sel, mcb_mask; static volatile int mouse_pending;
static uint32_t mcb_regs[4];
static double mouse_queued_t, mouse_lat_max, mouse_lat_sum; static long mouse_lat_n;   /* queue-to-delivery time */
static int last_btn, last_x = 320, last_y = 240;
static const char sc_ascii[0x40] = { 0, 27, '1','2','3','4','5','6','7','8','9','0','-','=', 8, 9,
    'q','w','e','r','t','y','u','i','o','p','[',']', 13, 0, 'a','s','d','f','g','h','j','k','l',';','\'','`', 0,'\\',
    'z','x','c','v','b','n','m',',','.','/', 0,'*', 0,' ', 0 };
volatile uint8_t arrow_held[128];   /* the host's own record of the arrow keys (keyboard stick fix) */
void kbd_push_locked(uint8_t sc) {
    static int shift, prev_e0;
    int e0 = prev_e0; prev_e0 = sc == 0xE0;
    { int k = sc & 0x7F; if (sc != 0xE0 && (k == 0x48 || k == 0x4B || k == 0x4D || k == 0x50)) arrow_held[k] = !(sc & 0x80); }
    if (!e0 && (sc & 0x7F) == 0x2A) shift = (shift & ~1) | !(sc & 0x80);
    if (!e0 && (sc & 0x7F) == 0x36) shift = (shift & ~2) | (!(sc & 0x80) << 1);
    if (!ivt[9].hooked) {   /* INT 9 is the BIOS's (the game hands it back for text boxes): feed the BIOS buffer */
        /* a key let go while the game's own handler is out must still read as released in its key table */
        if ((sc & 0x80) && sc != 0xE0 && !e0 && game_build) G8(A(0x15b630) + (sc & 0x7F)) = 0;
        if (!(sc & 0x80) && sc != 0xE0 && bq_w - bq_r < 31) {
            uint8_t ch = (!e0 && sc < 0x40) ? (uint8_t)sc_ascii[sc] : 0;
            if (shift) {
                static const char from[] = "1234567890-=[];'`\\,./", to[] = "!@#$%^&*()_+{}:\"~|<>?";
                if (ch >= 'a' && ch <= 'z') ch -= 32;
                else if (ch) { const char *p = strchr(from, ch); if (p) ch = to[p - from]; }
            }
            biosq[bq_w++ & 31] = (uint16_t)((sc << 8) | ch);
        }
        return;
    }
    kq[kq_w++ & 255] = sc;
}
/* DOS console input on top of the BIOS buffer; an extended key comes back as 0, then its scan code */
static int dos_pending_scan = -1;
int kbd_avail(void) { return dos_pending_scan >= 0 || bq_r != bq_w; }
int kbd_read(void) {
    if (dos_pending_scan >= 0) { int s = dos_pending_scan; dos_pending_scan = -1; return s; }
    LOCK(ilock);
    int k = bq_r != bq_w ? biosq[bq_r++ & 31] : 0x0D;
    UNLOCK(ilock);
    if ((k & 0xFF) == 0) { dos_pending_scan = (k >> 8) & 0xFF; return 0; }
    return k & 0xFF;
}
void kbd_flush(void) { LOCK(ilock); bq_r = bq_w; dos_pending_scan = -1; UNLOCK(ilock); }
void queue_mouse_locked(void) {
    if (!mcb_off) return;
    uint32_t ev = 0;
    if (mx != last_x || my != last_y) ev |= 1;
    if ((mbtn & 1) && !(last_btn & 1)) ev |= 2;
    if (!(mbtn & 1) && (last_btn & 1)) ev |= 4;
    if ((mbtn & 2) && !(last_btn & 2)) ev |= 8;
    if (!(mbtn & 2) && (last_btn & 2)) ev |= 16;
    ev &= mcb_mask ? mcb_mask : 0xFF;
    last_btn = mbtn; last_x = mx; last_y = my;
    if (!ev) return;
    mcb_regs[0] |= ev;
    mcb_regs[1] = mbtn;
    mcb_regs[2] = DRV_X(mx);
    mcb_regs[3] = DRV_Y(my);
    if (!mouse_pending) mouse_queued_t = now_s();
    mouse_pending = 1;
}

/* scripted input for automated runs: TG_KEYS="secs:scancode:hold;..." TG_INPUT="secs:x,y,buttons;..." */
static struct { double t; int x, y, b; } mscript[64]; static int nmscript;
static struct { double t, dur; int sc, state; } kscript[64]; static int nkscript;
void script_apply(void) {
    if (!nkscript && !nmscript) return;
    double t = now_s() - t0;
    LOCK(ilock);
    for (int i = 0; i < nkscript; i++) {
        if (kscript[i].state == 0 && kscript[i].t <= t) {
            kscript[i].state = 1;
            if (kscript[i].sc > 0xFF) kbd_push_locked(0xE0);
            kbd_push_locked(kscript[i].sc & 0x7F);
            lg("  input t=%.1fs key %#x down\n", t, kscript[i].sc);
        }
        if (kscript[i].state == 1 && kscript[i].t + kscript[i].dur <= t) {
            kscript[i].state = 2;
            if (kscript[i].sc > 0xFF) kbd_push_locked(0xE0);
            kbd_push_locked((kscript[i].sc & 0x7F) | 0x80);
            lg("  input t=%.1fs key %#x up\n", t, kscript[i].sc);
        }
    }
    for (int i = 0; i < nmscript; i++) if (mscript[i].t <= t && mscript[i].t > -1) {
        mx = mscript[i].x; my = mscript[i].y; mbtn = mscript[i].b; queue_mouse_locked();
        lg("  input t=%.1fs mouse %d,%d buttons %d\n", t, mx, my, mbtn); mscript[i].t = -2; }
    UNLOCK(ilock);
}
void script_parse(void) {
    const char *kin = env_str(ENV_KEYS);
    while (kin && *kin && nkscript < 64) {
        if (sscanf(kin, "%lf:%i:%lf", &kscript[nkscript].t, &kscript[nkscript].sc, &kscript[nkscript].dur) == 3) nkscript++;
        kin = strchr(kin, ';'); if (kin) kin++; }
    const char *inp = env_str(ENV_INPUT);
    while (inp && *inp && nmscript < 64) {
        if (sscanf(inp, "%lf:%d,%d,%d", &mscript[nmscript].t, &mscript[nmscript].x, &mscript[nmscript].y, &mscript[nmscript].b) == 4) nmscript++;
        inp = strchr(inp, ';'); if (inp) inp++; }
}

/* ---------- INT 33h (mouse), INT 16h (BIOS keyboard) ---------- */
static long mouse_fn_count[32];
void mouse_regs(uint32_t *ax, uint32_t *bx, uint32_t *cx, uint32_t *dx, uint32_t es_sel) {
    mouse_fn_count[*ax & 31]++;
    LOCK(ilock);
    switch (*ax & 0xFFFF) {
    case 0x00: set16v(ax, 0xFFFF); set16v(bx, 2); break;
    case 0x03: set16v(bx, mbtn); set16v(cx, DRV_X(mx)); set16v(dx, DRV_Y(my)); break;
    case 0x07: mxmax = *dx & 0xFFFF; break;
    case 0x08: mymax = *dx & 0xFFFF; break;
    case 0x04: mx = (*cx & 0xFFFF) * 640 / (mxmax + 1); my = (*dx & 0xFFFF) * 480 / (mymax + 1); break;
    case 0x05: case 0x06: set16v(ax, mbtn); set16v(bx, 0); set16v(cx, DRV_X(mx)); set16v(dx, DRV_Y(my)); break;
    case 0x0B: set16v(cx, 0); set16v(dx, 0); break;
    case 0x0C: mcb_off = *dx;
        mcb_sel = es_sel;
        mcb_mask = *cx & 0xFFFF;
        lg("  mouse event handler at %04x:%#x mask %#x\n", mcb_sel, mcb_off, mcb_mask);
        break;
    default: break;
    }
    UNLOCK(ilock);
}
void int16(void) {
    script_apply();
    LOCK(ilock);
    if (AH == 0x01 || AH == 0x11) { if (bq_r != bq_w) { set16(EAX, biosq[bq_r & 31]); zf(0); } else { set16(EAX, 0); zf(1); } }
    else if (AH == 0x00 || AH == 0x10) set16(EAX, bq_r != bq_w ? biosq[bq_r++ & 31] : 0);
    else if (AH == 0x02) setAL(0);
    UNLOCK(ilock);
}

/* ---------- the machine's side (rt.c): port 0x60/0x64, the keyboard and mouse interrupts ---------- */
uint32_t kbd_port_data(void) { return kbd_data; }
uint32_t kbd_port_status(void) { return kq_r != kq_w ? 0x1D : 0x1C; }
int kbd_irq_take(int handler_ready) {
    int key = 0;
    LOCK(ilock);
    if (kq_r != kq_w && handler_ready) { kbd_data = kq[kq_r++ & 255]; key = 1; }
    UNLOCK(ilock);
    return key;
}
int mouse_event_ready(void) { return mouse_pending && mcb_off; }
uint32_t mouse_event_take(void) {
    LOCK(ilock);
    R.r[EAX] = mcb_regs[0]; R.r[EBX] = mcb_regs[1]; R.r[ECX] = mcb_regs[2]; R.r[EDX] = mcb_regs[3]; R.r[ESI] = R.r[EDI] = 0;
    mcb_regs[0] = 0; mouse_pending = 0;
    { double l = now_s() - mouse_queued_t; mouse_lat_sum += l; mouse_lat_n++; if (l > mouse_lat_max) mouse_lat_max = l; }
    UNLOCK(ilock);
    return sel_base(mcb_sel) + mcb_off;
}
void mouse_latency(double *avg_ms, double *max_ms) {
    *avg_ms = mouse_lat_n ? 1000 * mouse_lat_sum / mouse_lat_n : 0.0; *max_ms = 1000 * mouse_lat_max;
    mouse_lat_sum = mouse_lat_max = 0; mouse_lat_n = 0;
}
void mouse_log_functions(void) { for (int i = 0; i < 32; i++) if (mouse_fn_count[i]) lg(" %02x:%ld", i, mouse_fn_count[i]); }

/* ---------- save states (savestate.c): the mouse driver; queued input is dropped on a load ---------- */
#define PUT(x) *ok &= ss_put(f, &(x), sizeof(x))
#define GET(x) *ok &= ss_get(f, &(x), sizeof(x))
void input_save(FILE *f, int *ok) {
    LOCK(ilock);
    int mo[7] = { mx, my, mxmax, mymax, (int)mcb_off, (int)mcb_sel, (int)mcb_mask };
    PUT(mo);
    UNLOCK(ilock);
}
void input_load(FILE *f, int *ok) {
    LOCK(ilock);
    int mo[7]; GET(mo);
    mx = mo[0]; my = mo[1]; mxmax = mo[2]; mymax = mo[3]; mcb_off = (uint32_t)mo[4]; mcb_sel = (uint32_t)mo[5]; mcb_mask = (uint32_t)mo[6];
    kq_r = kq_w; bq_r = bq_w; mouse_pending = 0; mcb_regs[0] = 0; memset((void *)arrow_held, 0, sizeof arrow_held);
    UNLOCK(ilock);
}
