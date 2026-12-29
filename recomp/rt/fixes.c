/*
 * Fixes to the game, called from the recompiled code at the places fixes.txt names.
 */
#include "rtint.h"
#include "fixes.h"
#include "game.h"
#include "video.h"
#include "input.h"
#include "pad.h"
#include "sb.h"
#include "savestate.h"
#include "machine.h"
#define sound_playing sb_playing()   /* the sound card is playing a stream */

/* Movies: pace FVF frames by the movie's own frame period (the game only waits on its audio). */
void movie_frame_pace(void) {
    uint32_t chunk = G32(A(0x1771a8));
    if (G16(chunk + 0x10) != 0x8001) return;       /* only a complete video frame */
    if (!G16(A(0x176f20))) return;                 /* chunks without a picture pass straight through */
    uint32_t period_us = G32(A(0x1771ba));         /* frame period from the movie header */
    if (period_us < 10000 || period_us > 500000) return;
    double p = period_us / 1e6;
    if (sound_playing) {
        /* with sound the player keeps the picture in step with the audio by itself */
    } else if (refresh_hz > 20) {
        static long target; int n = (int)(p * refresh_hz + 0.5); if (n < 1) n = 1;
        wait_refreshes(&target, n);
    } else {
        static double next; double t = now_s();
        if (next == 0 || t - next > 0.5 || next - t > 1.0) next = t;
        next += p; sleep_until(next);
    }
    snapshot();
    last_movie_frame = now_s();
    movie_frames++;
}

/* Keyboard stick (replaces the game's function): the ramp runs at a fixed rate, so the stick
 * behaves the same at any frame rate, like the original at stick_hz frames per second. Arrows fly
 * the plane; Shift + arrows only move the camera. */
double stick_hz = 20;
static double stick_acc;
#define K(sc) (G8(A(0x15b630) + (sc)) != 0)
static void stick_ramp(int16_t *c, int neg_key, int pos_key) {
    if (!neg_key && !pos_key) { if (*c > 0) { *c -= 3; if (*c < 0) *c = 0; } else if (*c < 0) { *c += 3; if (*c > 0) *c = 0; } }
    else if (neg_key && pos_key) *c = 0;
    else if (pos_key) { if (*c < 0) *c = 1; else if (++*c > 31) *c = 31; }
    else { if (*c >= 1) *c = -1; else if (--*c < -31) *c = -31; }
}
static int16_t stick_out(int16_t c, double step) {
    if (!c) return 0;
    double v = c * 180.0 * step; int o = (int)v;
    return o > 2000 ? 2000 : o < -2000 ? -2000 : o;
}
void kbd_stick(void) {
    if (savestate_poll()) return;                  /* a save state was put back: this frame is done */
    if (G8(A(0x181116))) return;                   /* joystick in use */
    float dt; memcpy(&dt, M + A(0x181086), 4);
    int16_t *pitch = (int16_t *)(M + A(0x2196d4)), *roll = (int16_t *)(M + A(0x2196d6));
    double step = 1.0 / stick_hz;
    if (dt > 0 && dt < 1) stick_acc += dt;
    if (stick_acc > 8 * step) stick_acc = 8 * step;
    int shift = K(0x2A) || K(0x36);
    static const uint8_t arrows[4] = { 0x48, 0x4B, 0x4D, 0x50 };
    int arrows_look = env_on(ENV_ARROWS_LOOK);
    if (!arrows_look) for (int i = 0; i < 4; i++) G8(A(0x15b630) + arrows[i]) = shift ? arrow_held[arrows[i]] : 0;
#define AK(sc) (arrows_look ? K(sc) : arrow_held[sc])
    while (stick_acc >= step) {
        stick_acc -= step;
        stick_ramp(roll, !shift && AK(0x4B), !shift && AK(0x4D));
        stick_ramp(pitch, !shift && AK(0x48), !shift && AK(0x50));
    }
#undef AK
    int16_t r = stick_out(*roll, step), q = stick_out(*pitch, step);
    pad_stick(&r, &q);                             /* a controller's stick, when it is off centre */
    memcpy(M + A(0x2196f2), &r, 2); memcpy(M + A(0x2196f4), &q, 2);
}

/* Sim clock: the frame timer read the time of day in 1/100 s, so frames alternated between 0.01
 * and 0.02 s of game time. It now gets a 1/10000 s clock and the scale factor matches. */
void sim_clock(void) { R.r[EAX] = 100000000u + (uint32_t)((now_s() - t0) * 10000.0); }
void sim_clock_patch(void) {
    double k; memcpy(&k, M + A(0x134c9d), 8);
    if (k > 0.00999 && k < 0.01001) { k = 0.0001; memcpy(M + A(0x134c9d), &k, 8); lg("sim clock: 1/10000 s resolution\n"); }
    else lg("sim clock: unexpected scale %g, left alone\n", k);
}

/* Outside-view zoom (I and O): each frame the camera distance was multiplied by 0.89 or 1.1, so
 * the zoom ran at the frame rate (several times too fast at 60 fps). The factors are now set each
 * frame for that frame's time, to zoom as the original did at ZOOM_HZ frames per second. */
#define ZOOM_HZ 15.0
void camera_zoom_rate(void) {
    static double in0, out0;
    if (!in0) { memcpy(&in0, M + A(0x132c18), 8); memcpy(&out0, M + A(0x132c20), 8);
        if (!(in0 > 0.5 && in0 < 1 && out0 > 1 && out0 < 2)) { lg("zoom: unexpected factors %g %g\n", in0, out0); in0 = -1; } }
    if (in0 < 0) return;
    float dt; memcpy(&dt, M + A(0x181086), 4);
    if (!(dt > 0 && dt < 1)) dt = 0.08f;           /* the game's own fallback */
    double fi = pow(in0, dt * ZOOM_HZ), fo = pow(out0, dt * ZOOM_HZ);
    memcpy(M + A(0x132c18), &fi, 8); memcpy(M + A(0x132c20), &fo, 8);
}

/* 1.1's outside-view volume fix, for 1.0 (see fixes.txt). At v1.0 0x2718c ST(0) holds the camera
 * distance and EDI the aircraft type; near/far zoom limits are floats at 0x263b8/0x263c0 + 12*type. */
static void zoom_volume(uint32_t type) {
    if (!G8(A(0x1810c9))) return;
    float near_; memcpy(&near_, M + SHIFT + 0x263b8 + type * 12, 4);
    ST(0) = near_ + (ST(0) - near_) * (2.0 / 3.0);
}
void zoom_volume_v11(void) { zoom_volume(R.r[EDI] & 0xffff); }    /* 0x2718c: a new engine sound */
void zoom_volume_v11b(void) { zoom_volume(R.r[EBX] & 0xffff); }   /* 0x2734d: the same sound, new volume */
void zoom_volume_v11c(void) { zoom_volume(R.r[ECX] & 0xffff); }   /* 0x27896: every frame */

/* 1.1's fuel model, for 1.0 ("Fuel usage is modeled more accurately"): replaces v1.0 0x2fb68, a
 * copy of v1.1 0x2fd78. 1.0 burned fuel by the throttle setting ((0x15c00a) + 8, + 75 with
 * afterburner) and, when a tank ran dry, did not take what it held from the burn (or took another
 * tank's amount), so the next tank paid for it again. 1.1 burns by the engine's own level (plane
 * +0x9b, + 8, + 75 * afterburner +0x9f) and draws each tank down properly. Tanks: 0x15bff4,
 * 0x15bff8, 0x15bffc, 0x15bff0 (in the order used); 0x15bfe0 is the aircraft weight. */
/* 1.1's Novice missiles, for 1.0 ("It is now easier to dodge missiles if you are playing at the
 * Novice Enemies level"): with NOVICEENEMIES set, 0x29d38 sets the missile parameters, and 1.1
 * changed one of them (0x15e894) from 0.191 to 0.22. Runs at the end of the Novice branch. */
void novice_missiles_v11(void) { G32(A(0x15e894)) = 0x3e6147ae; lg("novice enemies: missiles as in 1.1\n"); }

/* 1.1's TOPGUN.INI fix, for 1.0 ("The Master Volume level will be set correctly in your
 * TOPGUN.INI file"): the settings writer (0x201c8) saved MASTER_VOLUME=0 when the master volume
 * was down, and the next game started silent. 1.1 writes 10 in that case. At 0x2023d EDI holds
 * the value about to be pushed for the MASTER_VOLUME line. */
void master_volume_ini_v11(void) { if (R.r[EDI] == 0) { R.r[EDI] = 10; lg("TOPGUN.INI: MASTER_VOLUME=10, not 0 (as 1.1)\n"); } }

static void call_game(uint32_t fn, uint32_t eax, uint32_t edx);
void fuel_v11(void) {
    uint32_t p = G32(A(0x15b6c0));
    if (!p) return;
    float lvl; memcpy(&lvl, M + p + 0x9b, 4);
    float dt; memcpy(&dt, M + A(0x181086), 4);
    float burn = (float)(((double)(G8(p + 0x9f) * 75) + (double)(lvl + 8.0f)) * dt * 0.02);
    static const uint32_t tank[4] = { 0x15bff4, 0x15bff8, 0x15bffc, 0x15bff0 };
    for (int i = 0; i < 4; i++) {
        float t; memcpy(&t, M + A(tank[i]), 4);
        if (t == 0 || burn == 0) continue;
        if (t > burn) { t -= burn; burn = 0; } else { burn -= t; t = 0; }
        memcpy(M + A(tank[i]), &t, 4);
    }
    if (burn > 0) {                                /* out of fuel: engine off */
        G16(A(0x15c00a)) = 0; G32(p + 0x9b) = 0; G8(p + 0x9f) = 0; G8(A(0x15c00d)) = 0;
    }
    float t0_, t1_, t2_, t3_, w;
    memcpy(&t0_, M + A(0x15bff0), 4); memcpy(&t1_, M + A(0x15bffc), 4); memcpy(&t2_, M + A(0x15bff8), 4); memcpy(&t3_, M + A(0x15bff4), 4);
    float fuel = t0_ + t1_ + t2_ + t3_;
    memcpy(&w, M + A(0x15bfe0), 4);
    w = G8(A(0x1812d8)) ? (float)(fuel * 0.5 + w) : fuel + w;
    memcpy(M + A(0x15bfe0), &w, 4);
    call_game(A(0x45178), p, R.r[EDX]);           /* the rest of the weight (stores), in ST(0) */
    w = (float)(ST(0) + w); FPOP();
    memcpy(M + A(0x15bfe0), &w, 4);
}

/* Music or engine silent after the in-flight menu: the music resumed on its old SOS sample number
 * even when another sound had been given it meanwhile. Resume on a free number instead. */
static uint32_t sos_sample(uint32_t h) {
    uint32_t drv = G32(A(0x1765ec)), e = A(0x14391c) + drv * 0xc0 + h * 6;
    if (drv >= 4 || h >= 32 || !G16(e + 4)) return 0;
    return sel_base(G16(e + 4)) + G32(e);
}
static int sos_active(uint32_t h) { uint32_t s = sos_sample(h); return s && (G16(s + 0x30) & 0x8000); }
/* Is the music what plays on SOS sample h? The driver's record starts with the buffer pointer of
 * the game's sample struct, and the music has two (0x176548: its stream's two buffers). */
static int music_on(uint32_t h) {
    if (h >= 32 || !sos_active(h)) return 0;
    uint32_t rec = G32(sos_sample(h)), m0 = G32(A(0x176548)), m1 = G32(A(0x176548) + 4);
    return rec == G32(m0) || rec == G32(m1);
}
/* Call a game function with eax/edx set, from a hook (other registers are left as they were). */
static void call_game(uint32_t fn, uint32_t eax, uint32_t edx) {
    uint32_t saved[8]; memcpy(saved, R.r, sizeof saved);
    R.r[EAX] = eax; R.r[EDX] = edx;
    const uint32_t ret = 0xF3030u;
    push32(ret); rt_shadow[rt_shsp++ & 4095] = ret;
    uint32_t r = rt_lookup(fn)();
    rt_shsp--;
    if (r != ret) die("game call %#x returned to %#x\n", fn, r);
    memcpy(R.r, saved, sizeof saved);
}
/* The music's sample number taken by another sound (the engine or a menu click restarted first):
 * resuming the music there cut that sound off and the music went silent, so an earlier fix moved the music
 * to a free number; but on another number the stereo driver played it in the left channel only. Now
 * the other sound (a short or self-restarting effect) is stopped and the music keeps its number. */
void music_resume_fix(void) {
    uint32_t h = G32(A(0x139903));
    if (h >= 32 || !sos_active(h) || music_on(h)) return;
    if (h == G32(A(0x139a04))) {   /* the radio voice: never cut it (its pilot picture goes with it); move the music */
        for (int f = 0; f < 32; f++) if ((uint32_t)f != h && sos_sample(f) && !sos_active(f)) {
            lg("  music resume: sample %u is the radio voice's; music resumes on %d\n", h, f);
            G32(A(0x139903)) = f; return;
        }
        return;
    }
    lg("  music resume: sample %u was taken by another sound; stopping that sound\n", h);
    call_game(A(0xcbc7c), G32(A(0x1765ec)), h);
}

/* TG_DEBUG_VOICES: the game's 8 sound slots and the SOS samples that are playing, logged when
 * they change. v1.0 addresses: slot mask 0x171a34, slots 0x171a5c (0x30 each: id,
 * +0x28 handle), SOS sample table 0x14391c (6-byte far pointers, 32 per driver). */
void debug_voices(void) {
    static char last[700]; char now[700]; int o = 0; uint8_t mask = G8(A(0x171a34));
    o += snprintf(now + o, sizeof now - o, "mask %02x:", mask);
    for (int i = 0; i < 8; i++) if (mask & (1 << i)) o += snprintf(now + o, sizeof now - o, " [%d]id%d/h%d", i, (int16_t)G16(A(0x171a5c) + i * 0x30), (int)G32(A(0x171a5c) + i * 0x30 + 0x28));
    uint32_t hm = G32(A(0x139903)), he = G32(A(0x139a04));
    o += snprintf(now + o, sizeof now - o, " | music h%u act%d talk h%u act%d all:", hm, hm < 32 ? sos_active(hm) : -1, he,
                  he < 32 ? sos_active(he) : -1);
    { uint32_t m0 = G32(A(0x176548)), m1 = G32(A(0x176548) + 4);
      o += snprintf(now + o, sizeof now - o, " [music structs %x(%x %x %x) %x(%x %x %x)]", m0, G32(m0), G32(m0 + 4), G32(m0 + 8), m1,
                    G32(m1), G32(m1 + 4), G32(m1 + 8));
      }
    for (uint32_t h = 0; h < 32; h++) if (sos_active(h)) {
        uint32_t s = sos_sample(h);
        o += snprintf(now + o, sizeof now - o, " %u(%x %x %x %x)", h, G32(s), G32(s + 4), G32(s + 8), G32(s + 12));
        if (o > 600) break; }
    if (strcmp(now, last)) { lg("  voices t=%.2f %s\n", now_s() - t0, now); strcpy(last, now); }
}

/* Pause: for P (0x1810ff set) freeze the sound card instead of stopping and restarting sounds
 * (see fixes.txt); the driver mixes only as far ahead of the card as it may, so nothing plays or
 * advances meanwhile. The in-flight menu shares the routine and keeps the original behaviour. */
static int pause_frozen;            /* this pause froze the card: skip the stop/restart calls */
void sound_pause_begin(void) {
    pause_frozen = G8(A(0x1810ff)) != 0;
    if (pause_frozen) { sb_freeze(1); lg("  pause: sound frozen\n"); }
}
void sound_unfreeze(void) { if (pause_frozen) { sb_freeze(0); lg("  pause: sound resumed\n"); } }
/* The pause routine stopped the music, and the resume restarted it on the same SOS sample number,
 * or (the earlier fix, music_resume_fix) on another one if a sound started meanwhile had taken it. On
 * another number the stereo driver played it in the left channel only. So the music is no longer
 * stopped: frozen with P, playing on under the in-flight menu; and the restart is skipped. */
static int music_kept;              /* this pause left the music running (for the log) */
void sound_pause_music(uint32_t target, uint32_t ret) { (void)target; (void)ret; music_kept = 1; }
void sound_resume_end(void) { music_kept = 0; }
/* make the call a ccall hook was handed */
static void call_through(uint32_t target, uint32_t ret) {
    push32(ret); rt_shadow[rt_shsp++ & 4095] = ret;
    uint32_t r = rt_lookup(target)();
    rt_shsp--;
    if (r != ret) r = rt_continue(r, ret);
    if (r != ret) die("hooked call to %#x returned to %#x\n", target, r);
}
/* one of the pause routine's sound calls: made only when this pause didn't freeze the card */
void sound_pause_call(uint32_t target, uint32_t ret) { if (!pause_frozen) call_through(target, ret); }
static void debug_sos_call(const char *what) {
    if (!env_on(ENV_DEBUG_VOICES)) return;
    char b[200]; int o = 0;
    for (int i = rt_shsp - 1; i >= 0 && i >= rt_shsp - 8; i--) o += snprintf(b + o, sizeof b - o, " %x", rt_shadow[i & 4095] - SHIFT);
    lg("  sos %s sample h%u t=%.2f, called from%s\n", what, R.r[EDX], now_s() - t0, b);
}
void debug_sos_stop(void) { debug_sos_call("stop"); }
void debug_sos_start(void) { debug_sos_call("start"); }
/* The music resume (after pauses, the in-flight menu, the music volume going back up): if the music
 * still plays it is left alone (restarting it a second time on another number made it play at
 * twice the speed, both copies reading one stream); else it resumes on its own number. */
int music_resume_guard(void) {
    if (music_on(G32(A(0x139903)))) return 1;   /* still playing (frozen by P, or only muted): nothing to resume */
    if (!G32(A(0x17663c))) return 0;              /* music slider at OFF: the game resumes nothing; leave the other sounds alone */
    music_resume_fix();
    return 0;
}
/* The pause routine also stopped the radio voice and reset its stream state. After the in-flight
 * menu the mission then waited for the end of a voice that would never finish (it hung). The voice
 * is no longer stopped: with P it stays frozen with the card; with the menu it is held (below).
 * Except when the mission is ending by itself: the mission script's end ops (v1.0 0x90864, 0x91664,
 * also 0x397d7) set the end flag 0x1812fa and a 5 s countdown 0x18109c; at zero the sim pauses
 * (0x23992 -> 0x27cfc) and then ends the mission without the menu (0x23809). There the voice is
 * stopped and forgotten as the original did, else it went on repeating its last piece in the menus. */
void sound_pause_voice(uint32_t target, uint32_t ret) {
    if (!G8(A(0x1812fa))) return;
    lg("  pause: mission ends by itself; radio voice (sample %u) stopped\n", G32(A(0x139a04)));
    call_through(target, ret);
}
/* TG_END_AT=secs (tests): at that time the mission ends by itself, as the script's end op does */
static void test_mission_end(void) {
    static double at = -2; if (at == -2) at = env_num(ENV_END_AT, -1);
    if (at < 0 || now_s() - t0 < at) return;
    at = -1; float five = 5.0f;
    G8(A(0x1812d4)) = 1; memcpy(M + A(0x18109c), &five, 4); G8(A(0x1812fa)) = 1;
    lg("  test: mission ends (script end op)\n");
}
void sound_menu_music(uint32_t target, uint32_t ret) { (void)target; (void)ret; }
/* Music slider to OFF (an original bug, hidden while the in-flight menu stopped the music itself):
 * the slider clears the music-on flag (0x17663c) and then calls the stop-music function (0x59100),
 * which does nothing unless that flag is set. The music sample kept playing while its stream was
 * no longer fed, so the same piece repeated over and over. The stop now runs with the flag still
 * set, then it is cleared as the slider meant. */
void sound_music_off(uint32_t target, uint32_t ret) {
    lg("  music slider off: music sample %u playing %d\n", G32(A(0x139903)), music_on(G32(A(0x139903))));
    G32(A(0x17663c)) = 1;
    call_through(target, ret);
    G32(A(0x17663c)) = 0;
}
/* The radio voice under the in-flight menu went on talking at the menu's muted volume, so part of
 * the message was lost (and it could end unheard). The mission waits for each message to end, so
 * the voice now pauses with the menu and carries on afterwards. While the menu runs, the voice
 * stream service (v1.0 0x5cb56, run every frame and by the menu; it reads the message from disc)
 * does nothing, and the piece that was playing is held where it was: its SOS sample's playing
 * position is put back on every interrupt check (the mixer goes on reading the same few
 * milliseconds, unheard at the menu's muted volume). So the piece never ends under the menu, and
 * the sample-done callback (0x5d07e, which starts the next piece) waits until the menu closes. */
#define VOICE_REC 0x60
static int voice_hold;
static uint32_t hold_h = 32, hold_rec;
static uint8_t hold_snap[VOICE_REC];
static void voice_put_back(void) {
    if (hold_h >= 32 || sos_sample(hold_h) != hold_rec || !sos_active(hold_h)) return;
    uint32_t start; memcpy(&start, hold_snap, 4);
    if (G32(hold_rec) != start) return;          /* another piece is playing (not ours to hold) */
    /* the fields the mixer advances: +08 read pointer, +1c bytes left, +38 fraction, +4c position */
    static const int adv[] = { 0x08, 0x1c, 0x38, 0x4c };
    for (int k = 0; k < 4; k++) memcpy(&G32(hold_rec + adv[k]), hold_snap + adv[k], 4);
}
/* TG_DEBUG_FUEL: fuel in the four tanks and the aircraft weight, once a second */
static void debug_fuel(void) {
    static double last;
    if (!env_on(ENV_DEBUG_FUEL) || now_s() - last < 1) return;
    last = now_s();
    float t[4], w; static const uint32_t a[4] = { 0x15bff4, 0x15bff8, 0x15bffc, 0x15bff0 };
    for (int i = 0; i < 4; i++) memcpy(&t[i], M + A(a[i]), 4);
    memcpy(&w, M + A(0x15bfe0), 4);
    lg("  fuel t=%.0f tanks %.1f %.1f %.1f %.1f = %.1f, weight %.1f\n", now_s() - t0, t[0], t[1], t[2], t[3], t[0] + t[1] + t[2] + t[3], w);
}
void fixes_tick(void) { if (voice_hold) voice_put_back(); debug_fuel(); test_mission_end(); }
void sound_menu_voice(uint32_t target, uint32_t ret) {
    hold_h = G32(A(0x139a04)); hold_rec = hold_h < 32 && sos_active(hold_h) ? sos_sample(hold_h) : 0;
    if (!hold_rec) hold_h = 32;
    else for (int i = 0; i < VOICE_REC; i += 4) { uint32_t v = G32(hold_rec + i); memcpy(hold_snap + i, &v, 4); }
    voice_hold = 1; lg("  menu: radio voice held (sample %u)\n", hold_h);
    call_through(target, ret);
    voice_put_back();
    voice_hold = 0;
    if ((R.r[EAX] & 0xFFFF) == 2) {
        /* the menu ends the mission (ABORT / COMPLETE MISSION): the voice is stopped and forgotten as
         * the original pause routine did (0x5b964, skipped above). Left running, its sample-done
         * callback went on starting the message's next piece, and the last one looped in the menus. */
        uint32_t h = G32(A(0x139a04));
        lg("  menu: mission ends; radio voice (sample %u, held %u) stopped\n", h, hold_h);
        if (h >= 32 && hold_h < 32 && sos_sample(hold_h) == hold_rec) G32(A(0x139a04)) = hold_h;
        call_game(A(0x5b964), R.r[EAX], R.r[EDX]);
    } else lg("  menu: radio voice carries on\n");
    hold_h = 32;
}
int voice_hold_guard(void) { if (voice_hold) voice_put_back(); return voice_hold; }
