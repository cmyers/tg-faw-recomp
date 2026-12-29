/*
 * Controller setup screen, drawn by the runtime over the game picture.
 *
 * It opens where the game's own joystick setup was: Setup -> JOYSTICK on the main menu (UIROOMS.DAT
 * action 52) and in flight (action 203). The game has no use for its joystick screen here (it
 * runs with JOYSTICK=NONE; the pad is read by pad.c), so this panel takes its place: each pad
 * button can be given one of the game's controls, and the stick feel set. Closing it saves
 * tgvm.ini and presses Esc, which takes the game back to its Setup menu.
 *
 * Keyboard: arrows choose and change, Enter changes, Esc closes. Mouse: click a row to change it
 * (right click goes back). Pad: d-pad or left stick, A changes, B or Start closes.
 * The text is drawn with GDI on Windows; other builds draw the panel without text.
 */
#include "rtint.h"
#include "overlay.h"
#include "pad.h"
#include "input.h"
#include "settings.h"
#include "savestate.h"
#include "wide.h"

volatile int ov_open;
static int ov_sel, ov_changed;
static double ov_mouse_t;                          /* last time the mouse moved over the panel */

static const struct { const char *label, *bind; } ov_actions[] = {
    { "Fire weapon", "space" }, { "Switch weapon / Enter", "enter" }, { "Flare", ";" }, { "Chaff", "'" },
    { "Flare + chaff", ";+'" }, { "Next target", "tab" }, { "Padlock view", "f8" }, { "Change view", "f1|f6|f5|f8" },
    { "Cockpit view", "f1" }, { "Chase view", "f6" }, { "Outside view", "f5" }, { "Map", "m" }, { "Level off", "kp5" },
    { "Afterburner up", ">" }, { "Afterburner down", "<" }, { "Throttle up (+ AB)", "thr+" }, { "Throttle down (+ AB)", "thr-" },
    { "Throttle up", "kp+" }, { "Throttle down", "kp-" },
    { "Rudder left", "[" }, { "Rudder right", "]" }, { "Speed brake", "b" }, { "Flaps", "f" }, { "Landing gear", "g" },
    { "Tailhook", "h" }, { "Autopilot", "a" }, { "Catapult launch", "l" }, { "Radar zoom in", "z" },
    { "Radar zoom out", "x" }, { "Time faster", "c" }, { "Time normal", "v" }, { "Pause", "p" }, { "Menu (Esc)", "esc" }, { "Quick save", "save" }, { "Quick load", "load" },
    { "Nothing", "" } };
#define OV_NACT (int)(sizeof ov_actions / sizeof *ov_actions)
static const int ov_buttons[] = { PB_A, PB_B, PB_X, PB_Y, PB_LB, PB_RB, PB_LT, PB_RT, PB_UP, PB_DOWN, PB_LEFT, PB_RIGHT,
                                  PB_START, PB_BACK, PB_L3, PB_R3 };
#define OV_NB 16
enum { OV_INVERT = OV_NB, OV_CURVE, OV_DEAD, OV_DEFAULTS, OV_DONE, OV_ROWS };
static const double ov_curves[] = { 1.0, 1.5, 2.0, 2.5 };
static const double ov_deads[] = { 0.05, 0.10, 0.15, 0.20, 0.25 };

static int ov_action_of(int b) {                   /* which entry of ov_actions a button has, -1 = something else */
    char have[64], want[64]; struct pad_bind t;
    pad_name(&pad_map[b], have, sizeof have);
    for (int i = 0; i < OV_NACT; i++) {
        pad_parse(ov_actions[i].bind, &t);
        pad_name(&t, want, sizeof want);
        if (!strcmp(have, want)) return i;
    }
    return -1;
}
static int ov_nearest(const double *v, int n, double x) {
    int best = 0;
    for (int i = 1; i < n; i++) if (fabs(v[i] - x) < fabs(v[best] - x)) best = i;
    return best;
}
#ifdef _WIN32                                      /* (the rows' text: drawn with GDI) */
static const char *ov_bnames[] = { "A", "B", "X", "Y", "LB", "RB", "LT", "RT", "D-pad up", "D-pad down", "D-pad left",
                                   "D-pad right", "Start", "Back", "Left stick click", "Right stick click" };
static const char *ov_curve_names[] = { "Direct", "Smooth", "Smoother", "Smoothest" };
static void ov_value(int row, char *out, size_t sz) {
    if (row < OV_NB) { int a = ov_action_of(ov_buttons[row]);
        if (a >= 0) snprintf(out, sz, "%s", ov_actions[a].label);
        else { char n[64]; pad_name(&pad_map[ov_buttons[row]], n, sizeof n); snprintf(out, sz, "Keys: %s", n); } }
    else if (row == OV_INVERT) snprintf(out, sz, "%s", padcfg.invert_y ? "Inverted (pull back to dive)" : "Normal (pull back to climb)");
    else if (row == OV_CURVE) snprintf(out, sz, "%s", ov_curve_names[ov_nearest(ov_curves, 4, padcfg.curve)]);
    else if (row == OV_DEAD) snprintf(out, sz, "%d%%", (int)lrint(padcfg.deadzone * 100));
    else out[0] = 0;
}
static const char *ov_label(int row) {
    static const char *rest[] = { "Stick pitch", "Stick response", "Stick dead zone", "Restore the defaults", "Done" };
    return row < OV_NB ? ov_bnames[row] : rest[row - OV_NB];
}
#endif
/* change the selected row; caller holds ilock */
static void ov_change_locked(int dir) {
    int r = ov_sel;
    if (r < OV_NB) { int a = ov_action_of(ov_buttons[r]); a = a < 0 ? 0 : (a + dir + OV_NACT) % OV_NACT;
        pad_parse(ov_actions[a].bind, &pad_map[ov_buttons[r]]); }
    else if (r == OV_INVERT) padcfg.invert_y = !padcfg.invert_y;
    else if (r == OV_CURVE) padcfg.curve = ov_curves[(ov_nearest(ov_curves, 4, padcfg.curve) + dir + 4) % 4];
    else if (r == OV_DEAD) padcfg.deadzone = ov_deads[(ov_nearest(ov_deads, 5, padcfg.deadzone) + dir + 5) % 5];
    else if (r == OV_DEFAULTS) { pad_defaults(); padcfg.invert_y = 0; padcfg.curve = 1.5; padcfg.deadzone = 0.15; }
    else return;
    ov_changed = 1;
}
static void ov_close_locked(void) {
    ov_open = 0;
    lg("  controller setup closed%s\n", ov_changed ? " (settings saved)" : "");
    if (ov_changed) cfg_save();
    ov_changed = 0;
    kbd_push_locked(0x01); kbd_push_locked(0x81);   /* Esc: the game goes back to its Setup menu */
}
static void ov_move_locked(int d) { ov_sel = (ov_sel + d + OV_ROWS) % OV_ROWS; }
static void ov_activate_locked(int dir) {
    if (ov_sel == OV_DONE) ov_close_locked();
    else ov_change_locked(dir);
}
/* input while the panel is open (callers hold ilock) */
void overlay_key_locked(int sc) {
    switch (sc) {
    case 0x48: ov_move_locked(-1); break;
    case 0x50: ov_move_locked(1); break;
    case 0x4B: if (ov_sel != OV_DONE && ov_sel != OV_DEFAULTS) ov_change_locked(-1); break;
    case 0x4D: if (ov_sel != OV_DONE && ov_sel != OV_DEFAULTS) ov_change_locked(1); break;
    case 0x1C: case 0x39: ov_activate_locked(1); break;
    case 0x01: ov_close_locked(); break;
    }
}
#define OV_X0 100
#define OV_X1 540
#define OV_Y0 24
#define OV_ROW0 92
#define OV_ROWH 16
#ifdef _WIN32                                      /* (the window's mouse, display_win.c) */
void overlay_mouse_locked(int x, int y, int btn_set) {
    int r = (y - OV_ROW0) / OV_ROWH;
    if (x < OV_X0 || x >= OV_X1 || y < OV_ROW0 || r >= OV_ROWS) { if (btn_set) {} return; }
    ov_sel = r; ov_mouse_t = now_s();
    if (btn_set & 1) ov_activate_locked(1);
    else if (btn_set & 2) { if (ov_sel != OV_DONE && ov_sel != OV_DEFAULTS) ov_change_locked(-1); }
}
#endif
void overlay_pad_locked(int b) {
    switch (b) {
    case PB_UP: ov_move_locked(-1); break;
    case PB_DOWN: ov_move_locked(1); break;
    case PB_LEFT: overlay_key_locked(0x4B); break;
    case PB_RIGHT: overlay_key_locked(0x4D); break;
    case PB_A: ov_activate_locked(1); break;
    case PB_B: case PB_START: ov_close_locked(); break;
    }
}
/* fixes.txt: the game's UIROOMS.DAT action lookup (v1.0 0x89370), EAX = the action number */
void ui_action(void) {
    uint32_t act = R.r[EAX];
    wide_ui_active();
    if ((act == 52 || act == 203) && !ov_open) {
        LOCK(ilock); ov_open = 1; ov_sel = 0; ov_changed = 0; UNLOCK(ilock);
        lg("  controller setup opened (game action %u)\n", act);
    }
}

/* ---------- drawing ---------- */
#ifdef _WIN32
static HDC ov_dc; static uint32_t *ov_px; static HFONT ov_ftitle, ov_frow, ov_fsmall;
static int ov_gdi(void) {
    if (ov_dc) return 1;
    BITMAPINFO bi; memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = 640; bi.bmiHeader.biHeight = -480;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = CreateCompatibleDC(NULL); void *bits = NULL;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!dc || !bmp || !bits) return 0;
    SelectObject(dc, bmp);
    ov_ftitle = CreateFontA(30, 0, 0, 0, FW_HEAVY, TRUE, 0, 0, ANSI_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Arial");
    ov_frow = CreateFontA(14, 0, 0, 0, FW_BOLD, FALSE, 0, 0, ANSI_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Arial");
    ov_fsmall = CreateFontA(12, 0, 0, 0, FW_NORMAL, FALSE, 0, 0, ANSI_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Arial");
    SetBkMode(dc, TRANSPARENT);
    ov_dc = dc; ov_px = bits;
    return 1;
}
static void ov_text(HFONT f, uint32_t rgb, int x, int y, const char *s, int align) {
    SelectObject(ov_dc, f); SetTextColor(ov_dc, RGB(rgb >> 16, (rgb >> 8) & 0xFF, rgb & 0xFF));
    SetTextAlign(ov_dc, align); TextOutA(ov_dc, x, y, s, (int)strlen(s));
}
#endif
static void ov_fill(uint32_t *px, int x0, int y0, int x1, int y1, uint32_t c) {
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) px[y * 640 + x] = c;
}
static void ov_toast(uint32_t *out, int w, int h) {
    if (!ss_msg[0] || now_s() - ss_msg_t > 2.5 || w < 640 || h != 480) return;
    int ox = (w - 640) / 2, x0 = ox + 170, x1 = ox + 470, y0 = 8, y1 = 34;
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
        uint32_t a = out[y * w + x];
        out[y * w + x] = ((a >> 2) & 0x3F3F3F) + 0x081426;
    }
#ifdef _WIN32
    static uint32_t px[300 * 26]; static HDC dc; static HBITMAP bmp; static void *bits; static HFONT font;
    if (!dc) {
        BITMAPINFO bi;
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = 300;
        bi.bmiHeader.biHeight = -26;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        dc = CreateCompatibleDC(NULL);
        bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (bmp) SelectObject(dc, bmp);
        font = CreateFontA(16, 0, 0, 0, FW_BOLD, FALSE, 0, 0, ANSI_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Arial");
        SetBkMode(dc, TRANSPARENT); }
    if (!bits) return;
    memset(bits, 0, sizeof px); SelectObject(dc, font); SetTextColor(dc, RGB(255, 255, 255)); SetTextAlign(dc, TA_CENTER | TA_TOP);
    TextOutA(dc, 150, 4, ss_msg, (int)strlen(ss_msg)); GdiFlush();
    const uint32_t *t = bits;
    for (int y = 0; y < 26; y++) for (int x = 0; x < 300; x++) {
        uint32_t c = t[y * 300 + x] & 0xFFFFFF;
        if (c) out[(y0 + y) * w + x0 + x] = c;
    }
#endif
}
void overlay_draw(uint32_t *out, int w, int h) {
    ov_toast(out, w, h);
    if (!ov_open || w < 640 || h != 480) return;
    int ox = (w - 640) / 2;                      /* widescreen: the panel sits over the centred 640 */
    static uint32_t panel[640 * 480];
    LOCK(ilock);
    uint32_t *px = panel;
#ifdef _WIN32
    if (ov_gdi()) px = ov_px;
#endif
    ov_fill(px, OV_X0, OV_Y0, OV_X1, 456, 0x081426);                       /* panel */
    ov_fill(px, OV_X0, OV_Y0, OV_X1, OV_Y0 + 2, 0x3A6EA5); ov_fill(px, OV_X0, 454, OV_X1, 456, 0x3A6EA5);
    ov_fill(px, OV_X0, OV_Y0, OV_X0 + 2, 456, 0x3A6EA5); ov_fill(px, OV_X1 - 2, OV_Y0, OV_X1, 456, 0x3A6EA5);
    ov_fill(px, OV_X0 + 2, OV_ROW0 + ov_sel * OV_ROWH, OV_X1 - 2, OV_ROW0 + (ov_sel + 1) * OV_ROWH, 0x1C3A6A);   /* selected row */
    ov_fill(px, OV_X0 + 16, OV_ROW0 + OV_NB * OV_ROWH - 1, OV_X1 - 16, OV_ROW0 + OV_NB * OV_ROWH, 0x2A4A78);         /* rule above the stick rows */
#ifdef _WIN32
    if (px == ov_px) {
        ov_text(ov_ftitle, 0xD83A2A, 320, OV_Y0 + 8, "CONTROLLER", TA_CENTER | TA_TOP);
        ov_text(ov_fsmall, 0x7FA4CF, 320, OV_Y0 + 44, "Left stick flies the plane, right stick looks around. Holding a button repeats it.",
                TA_CENTER | TA_TOP);
        for (int r = 0; r < OV_ROWS; r++) {
            int y = OV_ROW0 + r * OV_ROWH + 1, sel = r == ov_sel; char v[96]; ov_value(r, v, sizeof v);
            uint32_t lc = sel ? 0xFFFFFF : 0x6E9FD0, vc = sel ? 0xFFFFFF : 0xC8D8EC;
            if (r >= OV_DEFAULTS) ov_text(ov_frow, sel ? 0xFFFFFF : 0x6E9FD0, 320, y, ov_label(r), TA_CENTER | TA_TOP);
            else { ov_text(ov_frow, lc, 236, y, ov_label(r), TA_RIGHT | TA_TOP);
                   if (sel) { char sv[112]; snprintf(sv, sizeof sv, "<  %s  >", v); ov_text(ov_frow, vc, 248, y, sv, TA_LEFT | TA_TOP); }
                   else ov_text(ov_frow, vc, 262, y, v, TA_LEFT | TA_TOP); }
        }
        ov_text(ov_fsmall, 0x7FA4CF, 320, 436, "Up/Down: choose    Left/Right or A: change    B or Esc: done", TA_CENTER | TA_TOP);
        GdiFlush();
    }
#endif
    for (int y = OV_Y0; y < 456; y++) for (int x = OV_X0; x < OV_X1; x++) {   /* over the game, slightly see-through */
        uint32_t a = out[y * w + x + ox], b = px[y * 640 + x];
        out[y * w + x + ox] = ((a >> 3) & 0x1F1F1F) + (b - ((b >> 3) & 0x1F1F1F));   /* 1/8 game, 7/8 panel */
    }
    if (now_s() - ov_mouse_t < 3) {                                     /* the mouse pointer */
        for (int k = -6; k <= 6; k++) {
            int x = mx + k, y = my;
            if (x >= 0 && x < 640) out[y * w + x + ox] = 0x40FF40;
            if (my + k >= 0 && my + k < 480) out[(my + k) * w + mx + ox] = 0x40FF40;
        }
    }
    UNLOCK(ilock);
}
