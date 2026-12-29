/*
 * Save mid-mission: a save state of the whole machine (guest memory, CPU, descriptors, interrupt
 * vectors, timer, video, sound card, open files). Each module writes and reads its own part.
 *
 * The game's code runs as nested C functions, so a state can only be put back where the C call
 * chain is the same as when it was taken. Both are done at one place, the start of the flight
 * frame's keyboard-stick step (kbd_stick, fixes.c), and a load checks that the chain of return
 * addresses matches; otherwise it says so and does nothing. So: save in flight; load in flight
 * (the same mission, or another one started the same way, e.g. any Instant Action).
 *
 * Keys: F11 saves, F12 loads (tgvm.ini; the game doesn't use them). File: quicksave.tgs next to
 * the program. Tests: TG_SAVE_AT=secs, TG_LOAD_AT=secs.
 */
#include "rtint.h"
#include "savestate.h"
#include "machine.h"
#include "loader.h"
#include "game.h"
#include "video.h"
#include "input.h"
#include "dos.h"
#include "sb.h"
#include "wide.h"

#define SS_MAGIC 0x31534754u                       /* "TGS1" */
volatile int ss_request;
double ss_msg_t; char ss_msg[96];
static void ss_say(const char *s) { snprintf(ss_msg, sizeof ss_msg, "%s", s); ss_msg_t = now_s(); lg("savestate: %s\n", s); }
static void ss_path(char *out, size_t n) { snprintf(out, n, "%s" PSEP "quicksave.tgs", data_dir); }

/* the regions of guest memory in use: DOS/BIOS memory, the game image and stack, the DPMI heap */
static void ss_regions(uint32_t r[3][2]) {
    r[0][0] = 0; r[0][1] = 0x110000;
    r[1][0] = SHIFT; r[1][1] = HEAP_BASE;
    r[2][0] = HEAP_BASE; r[2][1] = dos_heap_end();
}
int ss_put(FILE *f, const void *p, size_t n) { return fwrite(p, 1, n, f) == n; }
int ss_get(FILE *f, void *p, size_t n) { return fread(p, 1, n, f) == n; }
#define PUT(x) ok &= ss_put(f, &(x), sizeof(x))
#define GET(x) ok &= ss_get(f, &(x), sizeof(x))

static void ss_save(void) {
    wide_pic_restore();                              /* the cockpit picture pointer is the game's own in the file */
    char path[1100]; ss_path(path, sizeof path);
    char tmp[1110]; snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "wb"); if (!f) { ss_say("Could not save (cannot write the file)"); return; }
    int ok = 1; uint32_t magic = SS_MAGIC, build = game_build, crc = tg_file_crc, shsp = (uint32_t)rt_shsp, wide = wide_mode_w;
    double gt = now_s() - t0;
    PUT(magic); PUT(build); PUT(crc); PUT(wide); PUT(gt);
    PUT(shsp); ok &= ss_put(f, rt_shadow, sizeof(uint32_t) * (shsp & 4095));
    machine_save(f, &ok); dos_save_heap(f, &ok);
    /* memory: 4 KB pages, the ones that are not all zero */
    uint32_t reg[3][2]; ss_regions(reg);
    for (int k = 0; k < 3; k++) {
        PUT(reg[k][0]); PUT(reg[k][1]);
        for (uint32_t a = reg[k][0]; a < reg[k][1]; a += 4096) {
            int nz = 0; const uint32_t *p = (const uint32_t *)(M + a);
            for (int i = 0; i < 1024 && !nz; i++) nz = p[i] != 0;
            uint8_t flag = (uint8_t)nz; PUT(flag);
            if (nz) ok &= ss_put(f, M + a, 4096);
        }
    }
    video_save(f, &ok);
    input_save(f, &ok);                              /* the mouse driver */
    sb_save(f, &ok);
    dos_save_files(f, &ok);                          /* open files: path and position */
    magic = ~SS_MAGIC; PUT(magic);
    if (fclose(f) || !ok) { remove(tmp); ss_say("Could not save (write failed)"); return; }
    remove(path);
    if (rename(tmp, path)) { ss_say("Could not save (cannot replace the old save)"); return; }
    ss_say("Saved");
}

static void ss_load(void) {
    char path[1100]; ss_path(path, sizeof path);
    FILE *f = fopen(path, "rb"); if (!f) { ss_say("No save to load"); return; }
    int ok = 1; uint32_t magic, build, crc, shsp, wide; double gt;
    GET(magic); GET(build); GET(crc); GET(wide); GET(gt);
    if (!ok || magic != SS_MAGIC || build != (uint32_t)game_build || crc != tg_file_crc) {
        fclose(f);
        ss_say("The save is from another game version");
        return;
    }
    if (wide != (uint32_t)wide_mode_w) { fclose(f); ss_say("The save was made with the other widescreen setting"); return; }
    GET(shsp);
    static uint32_t chain[4096];
    if (!ok || shsp > 4095 || !ss_get(f, chain, sizeof(uint32_t) * shsp) || shsp != (uint32_t)rt_shsp || memcmp(chain, rt_shadow, sizeof(uint32_t) * shsp)) {
        fclose(f); ss_say("Load in flight: start a mission the same way first"); return; }
    /* from here on the machine is replaced */
    machine_load(f, &ok); dos_load_heap(f, &ok);
    for (int k = 0; k < 3 && ok; k++) {
        uint32_t a0, a1; GET(a0); GET(a1);
        if (a1 > GUEST_MEM || a0 > a1) { ok = 0; break; }
        for (uint32_t a = a0; a < a1 && ok; a += 4096) {
            uint8_t flag; GET(flag);
            if (flag) ok &= ss_get(f, M + a, 4096); else memset(M + a, 0, 4096);
        }
    }
    video_load(f, &ok);
    input_load(f, &ok);
    sb_load(f, &ok);
    dos_load_files(f, &ok);
    GET(magic);
    fclose(f);
    if (!ok || magic != ~SS_MAGIC) die("The save file %s is damaged; the game cannot go on.\n", path);
    t0 = now_s() - gt;                               /* the game's clocks carry on from the save */
    machine_clock_restart();
    wide_runs_reset();                               /* the cockpit's run table is coded again from the loaded picture */
    ss_say("Loaded");
}

/* kbd_stick (fixes.c) calls this first: in flight, once a frame. 1 = a state was loaded. */
int savestate_poll(void) {
    static double save_at = -2, load_at = -2;
    if (save_at == -2) { save_at = env_num(ENV_SAVE_AT, -1); load_at = env_num(ENV_LOAD_AT, -1); }
    double t = now_s() - t0;
    if (save_at >= 0 && t >= save_at) { save_at = -1; ss_request = 1; }
    if (load_at >= 0 && t >= load_at) { load_at = -1; ss_request = 2; }
    int r = ss_request; ss_request = 0;
    if (r == 1) ss_save();
    else if (r == 2) { ss_load(); return 1; }
    return 0;
}
