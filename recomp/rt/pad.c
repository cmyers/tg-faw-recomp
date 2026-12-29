/*
 * Game controllers (XInput: Xbox and compatible pads).
 *
 * The game keeps JOYSTICK=NONE: no game-port emulation and no calibration. Instead:
 *  - in flight the left stick writes the game's stick values directly (roll at 0x2196f2, pitch at
 *    0x2196f4), on the scale the game's own joystick code produces (+-330 at full deflection);
 *    kbd_stick (fixes.c) calls pad_stick() for that. The right stick is Shift + arrows (the view
 *    turns in the outside views);
 *  - buttons and triggers press the game's own keys (the key list on CD 1, JOYSTICK\TMASTER);
 *    "thr+" / "thr-" (the triggers by default) are one throttle: the game's Throttle up (KP+)
 *    stops at 100% (v1.0 0x37f4f, v1.1 0x3813f: from 97 it is set to 100) and the afterburner has its
 *    own keys (> and <, v1.1 0x37f30; stage at plane +0x9f, 0..5), so thr+ presses KP+ below 100% and > from 100%,
 *    thr- presses < while the afterburner is lit and KP- below it. A held trigger keeps the key
 *    it started with, so a hold stops at 100% and a new press lights the afterburner;
 *  - outside flight (menus, briefings, the in-flight menu) the left stick or d-pad moves the mouse
 *    pointer, A clicks, B is Esc, Start is Enter.
 * The bindings are in tgvm.ini (pad_* keys). TG_PAD scripts a pad for headless tests:
 *   TG_PAD="secs:buttons,lx,ly,rx,ry,lt,rt;..."  (buttons in hex, XInput bit order; sticks -1..1,
 *   up positive; triggers 0..1). Each entry holds until the next one.
 */
#include "rtint.h"
#include "pad.h"
#include "input.h"
#include "overlay.h"
#include "settings.h"
#include "savestate.h"
#include "game.h"
#ifdef _WIN32
#include "display_win.h"
#endif

static const char *pb_names[PB_N] = { "up", "down", "left", "right", "start", "back", "l3", "r3", "lb", "rb",
    "", "", "a", "b", "x", "y", "lt", "rt" };
struct pad_bind pad_map[PB_N];
/* Laid out like Ace Combat's default: face buttons fire / switch weapon / countermeasures / next
 * target, bumpers yaw, triggers throttle, right stick looks, R3 changes the view. */
static const char *pad_default[PB_N] = {
    ">", "<", "m", "f8",                 /* d-pad: afterburner up/down, map, padlock (look at target) */
    "enter", "esc", "kp5", "f1|f6|f5|f8",/* start: Enter; back: in-flight menu; L3: level off; R3: change view */
    "[", "]", "", "",                    /* bumpers: rudder (yaw) */
    "space", "enter", ";+'", "tab",      /* A fire, B switch weapon, X flare + chaff, Y next target */
    "thr-", "thr+" };                    /* triggers: throttle down / up, through the afterburner */
#define PAD_LAYOUT 3                       /* bumped when the default layout changes (pad_poll moves saved bindings on) */
pad_cfg_t padcfg;                          /* (defaults: pad_items) */

/* key names: the ones the game's key list uses (SPC, ENT, KP+...) and plain ones; 0x100 = with Shift */
static const struct { const char *n; uint16_t sc; } pad_keys[] = {
    { "esc", 0x01 }, { "1", 0x02 }, { "2", 0x03 }, { "3", 0x04 }, { "4", 0x05 }, { "5", 0x06 }, { "6", 0x07 },
    { "7", 0x08 }, { "8", 0x09 }, { "9", 0x0A }, { "0", 0x0B }, { "-", 0x0C }, { "=", 0x0D }, { "backspace", 0x0E },
    { "bsp", 0x0E }, { "tab", 0x0F }, { "q", 0x10 }, { "w", 0x11 }, { "e", 0x12 }, { "r", 0x13 }, { "t", 0x14 },
    { "y", 0x15 }, { "u", 0x16 }, { "i", 0x17 }, { "o", 0x18 }, { "p", 0x19 }, { "[", 0x1A }, { "]", 0x1B },
    { "enter", 0x1C }, { "ent", 0x1C }, { "a", 0x1E }, { "s", 0x1F }, { "d", 0x20 }, { "f", 0x21 }, { "g", 0x22 },
    { "h", 0x23 }, { "j", 0x24 }, { "k", 0x25 }, { "l", 0x26 }, { ";", 0x27 }, { "'", 0x28 }, { "`", 0x29 },
    { "~", 0x129 }, { "\\", 0x2B }, { "z", 0x2C }, { "x", 0x2D }, { "c", 0x2E }, { "v", 0x2F }, { "b", 0x30 },
    { "n", 0x31 }, { "m", 0x32 }, { ",", 0x33 }, { ".", 0x34 }, { "/", 0x35 }, { "<", 0x133 }, { ">", 0x134 },
    { "space", 0x39 }, { "spc", 0x39 }, { "f1", 0x3B }, { "f2", 0x3C }, { "f3", 0x3D }, { "f4", 0x3E },
    { "f5", 0x3F }, { "f6", 0x40 }, { "f7", 0x41 }, { "f8", 0x42 }, { "f9", 0x43 }, { "f10", 0x44 },
    { "f11", 0x57 }, { "f12", 0x58 }, { "kp7", 0x47 }, { "kp8", 0x48 }, { "kp9", 0x49 }, { "kp-", 0x4A },
    { "kp4", 0x4B }, { "kp5", 0x4C }, { "kp6", 0x4D }, { "kp+", 0x4E }, { "kp1", 0x4F }, { "kp2", 0x50 },
    { "kp3", 0x51 }, { "kp0", 0x52 }, { "kp.", 0x53 }, { "kp*", 0x37 }, { "shift", 0x2A }, { "ctrl", 0x1D },
    { "alt", 0x38 }, { "save", 0x1F0 }, { "load", 0x1F1 },     /* save/load: quick save and load (savestate.c) */
    { "thr+", 0x1F2 }, { "thr-", 0x1F3 } };                     /* throttle with the afterburner (pad_thr_key) */
int pad_parse(const char *s, struct pad_bind *b) {
    memset(b, 0, sizeof *b);
    char buf[64]; snprintf(buf, sizeof buf, "%s", s);
    b->cycle = strchr(buf, '|') != NULL;
    /* separators: "|" between keys of a cycle, "+" between keys pressed together; a "+" that ends a
     * name ("kp+", "kp++a") belongs to the name */
    char sep = b->cycle ? '|' : '+'; size_t len = strlen(buf);
    for (char *p = buf; *p; p++) if (*p == sep && p > buf && p[-1] != 0 && p[1] && p[1] != sep) *p = 0;
    for (char *t = buf; t < buf + len && b->n < 4; t += strlen(t) + 1) {
        while (*t == ' ') t++;
        size_t l = strlen(t); while (l && t[l - 1] == ' ') t[--l] = 0;
        if (!l) continue;
        int found = 0;
        for (size_t i = 0; i < sizeof pad_keys / sizeof *pad_keys; i++) if (!strcasecmp(t, pad_keys[i].n)) {
            b->sc[b->n++] = pad_keys[i].sc;
            found = 1;
            break;
        }
        if (!found) { int v; if (sscanf(t, "%i", &v) == 1 && v > 0 && v < 0x200) b->sc[b->n++] = (uint16_t)v; else return 0; }
    }
    return 1;
}
void pad_name(const struct pad_bind *b, char *out, size_t sz) {
    out[0] = 0;
    for (int k = 0; k < b->n; k++) {
        const char *n = NULL; char num[8];
        for (size_t i = 0; i < sizeof pad_keys / sizeof *pad_keys && !n; i++) if (pad_keys[i].sc == b->sc[k]) n = pad_keys[i].n;
        if (!n) { snprintf(num, sizeof num, "%#x", b->sc[k]); n = num; }
        size_t l = strlen(out); snprintf(out + l, sz - l, "%s%s", k ? (b->cycle ? "|" : "+") : "", n);
    }
}
void pad_defaults(void) { for (int i = 0; i < PB_N; i++) pad_parse(pad_default[i], &pad_map[i]); }

/* ---------- tgvm.ini: the pad_* keys (settings.c) ---------- */
static int pad_button_read(const char *k, const char *v) {   /* pad_<button>=keys */
    if (ini_ncasecmp(k, "pad_", 4)) return 0;
    for (int i = 0; i < PB_N; i++) if (*pb_names[i] && !ini_casecmp(k + 4, pb_names[i])) {
        if (!pad_parse(v, &pad_map[i])) {
            lg("settings: %s: unknown key name '%s', default kept\n", k, v);
            pad_parse(pad_default[i], &pad_map[i]);
        }
        return 1;
    }
    return 0;
}
static void pad_button_write(FILE *f) {
    for (int i = 0; i < PB_N; i++) if (*pb_names[i]) {
        char n[64];
        pad_name(&pad_map[i], n, sizeof n);
        fprintf(f, "pad_%s=%s\n", pb_names[i], n);
    }
}
static void pad_layout_write(FILE *f) { fprintf(f, "pad_layout=%d\n", PAD_LAYOUT); }   /* the bindings written are this layout's */
static ini_item pad_items[] = {
    { .key = "pad", .kind = INI_ONOFF, .value = &padcfg.on, .def = 1,
      .comment = "; Game controller (Xbox-style pads). pad: on or off\n" },
    { .key = "pad_deadzone", .kind = INI_REAL, .value = &padcfg.deadzone, .def = 0.15, .format = "%.2f",
      .comment = "; stick: dead zone (0..0.5), response curve (1 = straight, higher = finer near the centre),\n"
                 "; range (the game's joystick gives 330 at full deflection), invert_y on = pull back to dive\n" },
    { .key = "pad_curve", .kind = INI_REAL, .value = &padcfg.curve, .def = 1.5, .format = "%.2f" },
    { .key = "pad_range", .kind = INI_REAL, .value = &padcfg.range, .def = 330, .format = "%g" },
    { .key = "pad_invert_y", .kind = INI_ONOFF, .value = &padcfg.invert_y, .def = 0 },
    { .key = "pad_cursor_speed", .kind = INI_REAL, .value = &padcfg.cursor, .def = 700, .format = "%g",
      .comment = "; menus: the left stick moves the pointer at this many pixels per second; A clicks, B is Esc, Start is Enter\n" },
    { .kind = INI_CUSTOM, .read = pad_button_read, .write = pad_button_write,
      .comment = "; buttons in flight: game keys (names as on the game's key list: space, enter, kp+, f1, >, ...);\n"
                 "; a+b presses both, f1|f6 sends the next one at each press; empty = nothing;\n"
                 "; thr+ / thr- = throttle that goes on into the afterburner (kp+ / kp- = the game's throttle keys only)\n" },
    { .key = "pad_layout", .kind = INI_INT, .value = &padcfg.layout, .def = 0, .write = pad_layout_write,
      .comment = "; layout version of the bindings above (an older one is replaced by the new defaults)\n" },
};
void pad_cfg_defaults(void) { ini_defaults(pad_items, INI_COUNT(pad_items)); }
/* one key=value line; returns 1 if it was a pad setting ("pad..." keys, except unknown pad_ ones) */
int pad_cfg_key(const char *k, const char *v) {
    if (ini_ncasecmp(k, "pad", 3)) return 0;
    if (!pad_map[PB_A].n && !pad_map[PB_B].n) pad_defaults();
    if (ini_set(pad_items, INI_COUNT(pad_items), k, v)) return 1;
    return ini_ncasecmp(k, "pad_", 4) != 0;
}
void pad_cfg_save(FILE *f) {
    if (!pad_map[PB_A].n && !pad_map[PB_B].n) pad_defaults();
    ini_write(f, pad_items, INI_COUNT(pad_items));
}

/* ---------- state ---------- */
struct pad_state { int connected; uint16_t buttons; double lx, ly, rx, ry, lt, rt; };
static struct pad_state pad_now;                  /* written by the pad thread (or TG_PAD), under ilock */
static volatile double pad_flight_t = -1;         /* last time kbd_stick ran: the sim is flying */
static uint32_t pad_held_keys[PB_N][4]; static int pad_held_n[PB_N];   /* what each button pressed */
static int pad_held_mouse[PB_N];
#define PAD_REPEAT_DELAY 0.3                       /* a held button repeats its key after this, */
#define PAD_REPEAT_HZ 30                           /* at this rate (a keyboard's typematic repeat) */
static double pad_repeat_t[PB_N];
static uint8_t pad_look_dir[4];                    /* right stick held as arrow keys: up, left, right, down */
static double pad_mx, pad_my, pad_last_t;
static int pad_in_flight(void) { return pad_flight_t > 0 && now_s() - pad_flight_t < 0.25; }
static volatile float pad_thr_level = 100;        /* the player's engine level 0..100 (plane +0x9b) and */
static volatile int pad_thr_ab;                    /* afterburner stage 0..5 (+0x9f), read each frame by pad_stick */
static int pad_dbg(void) { return env_on(ENV_DEBUG_PAD); }
/* thr+ / thr-: the game key for this press */
static uint16_t pad_thr_key(uint16_t sc) {
    int ab = pad_thr_ab, mil = pad_thr_level >= 99.5f, fly = pad_in_flight();
    if (sc == 0x1F2) return fly && (mil || ab) ? 0x134 : 0x4E;   /* > : afterburner up; KP+ : throttle up */
    return fly && ab ? 0x133 : 0x4A;                             /* < : afterburner down; KP- : throttle down */
}
static double pad_shape(double v) {               /* dead zone and response curve, -1..1 */
    double a = fabs(v), dz = padcfg.deadzone < 0 ? 0 : padcfg.deadzone > 0.9 ? 0.9 : padcfg.deadzone;
    if (a <= dz) return 0;
    a = (a - dz) / (1 - dz); if (a > 1) a = 1;
    a = pow(a, padcfg.curve > 0.2 ? padcfg.curve : 1);
    return v < 0 ? -a : a;
}
static void pad_key_locked(uint16_t sc, int up) {
    if (sc == 0x1F0 || sc == 0x1F1) { if (!up) ss_request = sc == 0x1F0 ? 1 : 2; return; }
    if (sc >= 0x1F2) return;
    if (sc & 0x100) { if (!up) kbd_push_locked(0x2A); kbd_push_locked((sc & 0x7F) | (up ? 0x80 : 0)); if (up) kbd_push_locked(0xAA); }
    else kbd_push_locked((sc & 0x7F) | (up ? 0x80 : 0));
}
static void pad_press_locked(int b, int menu) {
    struct pad_bind *m = &pad_map[b];
    pad_held_n[b] = 0; pad_held_mouse[b] = 0;
    if (menu && (b == PB_A || b == PB_B || b == PB_START)) {
        if (b == PB_A) { pad_held_mouse[b] = 1; mbtn |= 1; queue_mouse_locked(); }
        else { uint16_t k = b == PB_START ? 0x1C : 0x01; pad_held_keys[b][0] = k; pad_held_n[b] = 1; pad_key_locked(k, 0); }
        return;
    }
    if (menu && b <= PB_RIGHT) return;            /* the d-pad moves the pointer in menus */
    if (!m->n) return;
    if (m->cycle) { int k = m->next++ % m->n; pad_held_keys[b][0] = m->sc[k]; pad_held_n[b] = 1; }
    else for (int k = 0; k < m->n; k++) pad_held_keys[b][pad_held_n[b]++] = m->sc[k];
    for (int k = 0; k < pad_held_n[b]; k++) if (pad_held_keys[b][k] == 0x1F2 || pad_held_keys[b][k] == 0x1F3) {
        pad_held_keys[b][k] = pad_thr_key(pad_held_keys[b][k]);
        if (pad_dbg()) lg("  pad: %s -> key %#x (throttle %.0f, afterburner %d)\n", pb_names[b], pad_held_keys[b][k], pad_thr_level, pad_thr_ab);
    }
    for (int k = 0; k < pad_held_n[b]; k++) pad_key_locked(pad_held_keys[b][k], 0);
}
static void pad_release_locked(int b) {
    for (int k = pad_held_n[b] - 1; k >= 0; k--) pad_key_locked(pad_held_keys[b][k], 1);
    pad_held_n[b] = 0;
    if (pad_held_mouse[b]) { pad_held_mouse[b] = 0; mbtn &= ~1; queue_mouse_locked(); }
}
/* one new reading: press and release what changed, move the menu pointer */
static void pad_update(const struct pad_state *s) {
    static int was[PB_N];
    double t = now_s(), dt = pad_last_t ? t - pad_last_t : 0; pad_last_t = t; if (dt > 0.1) dt = 0.1;
    int menu = !pad_in_flight();
    LOCK(ilock);
    pad_now = *s;
    if (ov_open) {   /* the controller setup screen has the pad: presses go there, held game keys are let go */
        static double next_nav; double y = s->connected ? s->ly : 0;
        for (int b = 0; b < PB_N; b++) {
            int on = s->connected && (b == PB_LT ? s->lt > 0.3 : b == PB_RT ? s->rt > 0.3 : (s->buttons >> b) & 1);
            if (on && !was[b]) overlay_pad_locked(b);
            else if (!on && was[b]) pad_release_locked(b);
            was[b] = on;
        }
        if (fabs(y) < 0.5) next_nav = 0;
        else if (t >= next_nav) { overlay_pad_locked(y > 0 ? PB_UP : PB_DOWN); next_nav = t + (next_nav ? 0.12 : 0.35); }
        UNLOCK(ilock);
        return;
    }
    for (int b = 0; b < PB_N; b++) {
        int on = s->connected && (b == PB_LT ? s->lt > 0.3 : b == PB_RT ? s->rt > 0.3 : (s->buttons >> b) & 1);
        if (on && !was[b]) { pad_press_locked(b, menu); pad_repeat_t[b] = t + PAD_REPEAT_DELAY; }
        else if (!on && was[b]) pad_release_locked(b);
        else if (on && !menu && pad_held_n[b] && !pad_map[b].cycle && pad_held_keys[b][0] < 0x1F0 && t >= pad_repeat_t[b]) {
            /* held: the key repeats like a keyboard's (the game steps the throttle once per key press) */
            pad_key_locked(pad_held_keys[b][pad_held_n[b] - 1], 0);
            pad_repeat_t[b] = t - pad_repeat_t[b] > 0.1 ? t + 1.0 / PAD_REPEAT_HZ : pad_repeat_t[b] + 1.0 / PAD_REPEAT_HZ;
        }
        was[b] = on;
    }
    if (menu && s->connected) {
        double vx = pad_shape(s->lx), vy = -pad_shape(s->ly);
        if (s->buttons & (1 << PB_LEFT)) vx = -0.5;
        if (s->buttons & (1 << PB_RIGHT)) vx = 0.5;
        if (s->buttons & (1 << PB_UP)) vy = -0.5;
        if (s->buttons & (1 << PB_DOWN)) vy = 0.5;
        if (vx || vy) {
            if ((int)pad_mx != mx) pad_mx = mx + 0.5;    /* the mouse moved it meanwhile */
            if ((int)pad_my != my) pad_my = my + 0.5;
            pad_mx += vx * padcfg.cursor * dt; pad_my += vy * padcfg.cursor * dt;
            if (pad_mx < 0) pad_mx = 0;
            if (pad_mx > 639) pad_mx = 639;
            if (pad_my < 0) pad_my = 0;
            if (pad_my > 479) pad_my = 479;
            if ((int)pad_mx != mx || (int)pad_my != my) { mx = (int)pad_mx; my = (int)pad_my; queue_mouse_locked(); }
        }
    }
    {   /* right stick: Shift + arrow keys, exactly as typed (the view turns in the outside views) */
        static const uint8_t arrow_sc[4] = { 0x48, 0x4B, 0x4D, 0x50 };
        uint8_t want[4] = { s->connected && !menu && s->ry > 0.5, s->connected && !menu && s->rx < -0.5,
                            s->connected && !menu && s->rx > 0.5, s->connected && !menu && s->ry < -0.5 };
        int any_was = 0, any = 0;
        for (int d = 0; d < 4; d++) { any_was |= pad_look_dir[d]; any |= want[d]; }
        if (any && !any_was) kbd_push_locked(0x2A);
        for (int d = 0; d < 4; d++) if (want[d] != pad_look_dir[d]) {
            kbd_push_locked(0xE0); kbd_push_locked(arrow_sc[d] | (want[d] ? 0 : 0x80)); pad_look_dir[d] = want[d]; }
        if (!any && any_was) kbd_push_locked(0xAA);
    }
    UNLOCK(ilock);
}

/* kbd_stick (fixes.c): the left stick replaces the keyboard stick while it is off centre */
void pad_stick(int16_t *roll, int16_t *pitch) {
    pad_flight_t = now_s();
    uint32_t pl = G32(A(0x15b6c0));               /* the player's plane (as fuel_v11) */
    if (pl && pl < GUEST_MEM - 0x100) { float lvl; memcpy(&lvl, M + pl + 0x9b, 4); pad_thr_level = lvl; pad_thr_ab = G8(pl + 0x9f);
        static double tl;
        if (pad_dbg() && now_s() - tl > 0.5) {
            tl = now_s();
            lg("  pad: throttle %.0f afterburner %d\n", lvl, pad_thr_ab);
        }
        }
    if (!padcfg.on || !pad_now.connected) return;
    double x = pad_shape(pad_now.lx), y = pad_shape(pad_now.ly);
    if (!x && !y) return;
    if (!padcfg.invert_y) y = -y;                  /* stick forward = nose down = negative pitch */
    double r = padcfg.range > 0 && padcfg.range <= 2000 ? padcfg.range : 330;
    *roll = (int16_t)lrint(x * r); *pitch = (int16_t)lrint(y * r);
    static double last; if (pad_dbg() && now_s() - last > 0.5) { last = now_s(); lg("  pad stick: roll %d pitch %d\n", *roll, *pitch); }
}
/* ---------- TG_PAD script (headless tests) ---------- */
static struct { double t; struct pad_state s; } pscript[64]; static int npscript, pscript_i;
static void pad_script_parse(void) {
    const char *p = env_str(ENV_PAD);
    while (p && *p && npscript < 64) {
        unsigned b; struct pad_state *s = &pscript[npscript].s; memset(s, 0, sizeof *s);
        if (sscanf(p, "%lf:%x,%lf,%lf,%lf,%lf,%lf,%lf", &pscript[npscript].t, &b, &s->lx, &s->ly, &s->rx, &s->ry, &s->lt, &s->rt) >= 2) {
            s->connected = 1; s->buttons = (uint16_t)b; npscript++; }
        p = strchr(p, ';'); if (p) p++;
    }
}

/* ---------- XInput ---------- */
#ifdef _WIN32
typedef struct { WORD wButtons; BYTE bLeftTrigger, bRightTrigger; SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY; } pad_xgamepad;
typedef struct { DWORD dwPacketNumber; pad_xgamepad Gamepad; } pad_xstate;
static DWORD (WINAPI *pad_xget)(DWORD, pad_xstate *);
static double pad_axis(SHORT v) { return v < 0 ? v / 32768.0 : v / 32767.0; }
static DWORD WINAPI pad_thread(LPVOID unused) {
    (void)unused;
    int slot = -1; double next_scan = 0; struct pad_state off; memset(&off, 0, sizeof off);
    for (;;) {
        struct pad_state s = off;
        if (slot < 0 && now_s() >= next_scan) {    /* look for a pad once a second (empty slots are slow to ask) */
            next_scan = now_s() + 1;
            for (int i = 0; i < 4 && slot < 0; i++) {
                pad_xstate x;
                if (pad_xget(i, &x) == 0) {
                    slot = i;
                    lg("pad: controller %d connected\n", i);
                }
            }
            static int told; if (slot < 0 && !told++) lg("pad: no XInput controller yet (Xbox-compatible pads; checked every second)\n");
        }
        if (slot >= 0) {
            pad_xstate x;
            if (pad_xget(slot, &x) != 0) { lg("pad: controller %d disconnected\n", slot); slot = -1; }
            else if (padcfg.on && hwnd && GetForegroundWindow() == hwnd) {   /* only while the game has the focus */
                s.connected = 1; s.buttons = x.Gamepad.wButtons;
                s.lx = pad_axis(x.Gamepad.sThumbLX); s.ly = pad_axis(x.Gamepad.sThumbLY);
                s.rx = pad_axis(x.Gamepad.sThumbRX); s.ry = pad_axis(x.Gamepad.sThumbRY);
                s.lt = x.Gamepad.bLeftTrigger / 255.0; s.rt = x.Gamepad.bRightTrigger / 255.0;
            }
        }
        pad_update(&s);
        Sleep(slot >= 0 ? 4 : 50);
    }
    return 0;
}
#endif
/* called often from the game thread (rt_irq): starts the pad thread once, runs a TG_PAD script */
void pad_poll(void) {
    static int started;
    if (!started) {
        started = 1;
        if (!pad_map[PB_A].n && !pad_map[PB_B].n) pad_defaults();
        if (padcfg.layout < 2) {                   /* bindings saved with an older default layout */
            pad_defaults(); lg("pad: button layout %d -> %d (defaults)\n", padcfg.layout, PAD_LAYOUT); }
        else if (padcfg.layout < PAD_LAYOUT) {     /* 2 -> 3: triggers still on the game's throttle keys get thr- / thr+ */
            if (pad_map[PB_LT].n == 1 && pad_map[PB_LT].sc[0] == 0x4A) pad_parse("thr-", &pad_map[PB_LT]);
            if (pad_map[PB_RT].n == 1 && pad_map[PB_RT].sc[0] == 0x4E) pad_parse("thr+", &pad_map[PB_RT]);
            lg("pad: button layout %d -> %d (triggers: throttle through the afterburner)\n", padcfg.layout, PAD_LAYOUT); }
        if (padcfg.layout < PAD_LAYOUT) { padcfg.layout = PAD_LAYOUT; cfg_save(); }
        pad_script_parse();
#ifdef _WIN32
        if (!npscript && !headless && padcfg.on) {
            HMODULE x = LoadLibraryA("xinput1_4.dll"); if (!x) x = LoadLibraryA("xinput9_1_0.dll");
            if (x) pad_xget = (void *)GetProcAddress(x, "XInputGetState");
            if (pad_xget) CreateThread(NULL, 0, pad_thread, NULL, 0, NULL); else lg("pad: XInput is not available\n");
        }
#endif
    }
    if (npscript) {
        double t = now_s() - t0;
        while (pscript_i < npscript && pscript[pscript_i].t <= t) {
            lg("  input t=%.1fs pad buttons %#x sticks %.2f,%.2f %.2f,%.2f triggers %.2f %.2f\n", t, pscript[pscript_i].s.buttons,
               pscript[pscript_i].s.lx, pscript[pscript_i].s.ly, pscript[pscript_i].s.rx, pscript[pscript_i].s.ry, pscript[pscript_i].s.lt, pscript[pscript_i].s.rt);
            pscript_i++;
        }
        static double last; if (t - last >= 0.004 && pscript_i > 0) { last = t; pad_update(&pscript[pscript_i - 1].s); }
    }
}
