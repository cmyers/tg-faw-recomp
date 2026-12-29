/*
 * Sound Blaster 16 / Pro emulation for the recompiled game's runtime (see sb16.h), played
 * through Windows waveOut.
 *
 * The game's HMI sound driver (DRIVERS\SOUND\HMIDRV.386, recompiled as a module in the
 * runtime) talks to "hardware" through port I/O: the DSP at base 0x220, the mixer,
 * and the 8237 DMA controllers. All of the game's sound is digital (effects, speech, and the
 * streamed .SNG music), so the DSP's DMA playback plus its block interrupts is all that's needed;
 * there is no FM synthesis.
 */
#include "sb16.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
static CRITICAL_SECTION sb_lock;                 /* the card: the game thread and the sound threads */
#define LOCK(l) EnterCriticalSection(&l)
#define UNLOCK(l) LeaveCriticalSection(&l)
#else
#define LOCK(l) ((void)0)
#define UNLOCK(l) ((void)0)
#endif
/* a TG_* switch that is only set or not, asked for the first time it matters */
#define SB_FLAG(var, name) (var < 0 ? (var = sb_host_env(name) != NULL) : var)
static int dbg_dma = -1, dbg_dsp = -1;

#define SB_BASE 0x220
int sb_irq = 7;
static int sb_dma8 = 1, sb_dma16 = 5;


/* ---------- 8237 DMA controllers ---------- */
static struct { uint16_t base_addr, base_count, cur_addr, cur_count; uint8_t page, mode, masked; } dma[8];
static int dma_ff[2];
static const uint16_t dma_page_port[8] = { 0x87, 0x83, 0x81, 0x82, 0x8F, 0x8B, 0x89, 0x8A };
static uint32_t dma_lin(int ch) {             /* linear address of the channel's current byte */
    if (ch < 4) return (dma[ch].page << 16) | dma[ch].cur_addr;
    return ((dma[ch].page & 0xFE) << 16) | ((uint32_t)dma[ch].cur_addr << 1);
}
static int dma_port_out(uint32_t port, uint32_t v) {
    if (SB_FLAG(dbg_dma, "TG_DEBUG_DMA")) { static int n; if (n++ < 60) lg("  DMA out %#x <- %#x\n", port, v); }
    int hi = port >= 0xC0 && port <= 0xDF, ctl = hi ? 1 : 0;
    if (port <= 0x0F || hi) {
        int reg = hi ? (port - 0xC0) >> 1 : port;
        if (hi && (port & 1)) return 1;
        if (reg < 8) {                         /* address / count of channel reg/2 */
            int ch = (reg >> 1) + (hi ? 4 : 0);
            uint16_t *a = (reg & 1) ? &dma[ch].base_count : &dma[ch].base_addr;
            if (!dma_ff[ctl]) *a = (*a & 0xFF00) | (v & 0xFF); else *a = (*a & 0x00FF) | ((v & 0xFF) << 8);
            dma_ff[ctl] ^= 1;
            if (reg & 1) dma[ch].cur_count = dma[ch].base_count; else dma[ch].cur_addr = dma[ch].base_addr;
            return 1;
        }
        switch (reg) {
        case 0x0A: dma[(v & 3) + (hi ? 4 : 0)].masked = (v >> 2) & 1; return 1;
        case 0x0B: dma[(v & 3) + (hi ? 4 : 0)].mode = v; return 1;
        case 0x0C: dma_ff[ctl] = 0; return 1;
        case 0x0D: dma_ff[ctl] = 0; for (int i = 0; i < 4; i++) dma[i + (hi ? 4 : 0)].masked = 1; return 1;
        case 0x0E: for (int i = 0; i < 4; i++) dma[i + (hi ? 4 : 0)].masked = 0; return 1;
        case 0x0F: for (int i = 0; i < 4; i++) dma[i + (hi ? 4 : 0)].masked = (v >> i) & 1; return 1;
        default: return 1;
        }
    }
    for (int ch = 0; ch < 8; ch++) if (port == dma_page_port[ch]) { dma[ch].page = v; return 1; }
    return 0;
}
static void sb_tick_locked(void);
static int dma_port_in(uint32_t port, uint32_t *v) {
    sb_tick_locked();
    int hi = port >= 0xC0 && port <= 0xDF, ctl = hi ? 1 : 0;
    if (port <= 0x0F || hi) {
        int reg = hi ? (port - 0xC0) >> 1 : port;
        if (reg < 8) {
            int ch = (reg >> 1) + (hi ? 4 : 0);
            uint16_t a = (reg & 1) ? dma[ch].cur_count : dma[ch].cur_addr;
            *v = dma_ff[ctl] ? a >> 8 : a & 0xFF; dma_ff[ctl] ^= 1;
            if (SB_FLAG(dbg_dma, "TG_DEBUG_DMA")) { static int n; if (n++ < 200) lg("  DMA in %#x -> %#x\n", port, *v); }
            return 1;
        }
        if (reg == 0x08) {                     /* status: terminal-count bits */
            uint32_t s = 0; for (int i = 0; i < 4; i++) if (dma[i + (hi ? 4 : 0)].masked) s |= 1 << i;
            *v = s; return 1;
        }
        *v = 0; return 1;
    }
    for (int ch = 0; ch < 8; ch++) if (port == dma_page_port[ch]) { *v = dma[ch].page; return 1; }
    return 0;
}

/* ---------- DSP ---------- */
static uint8_t dsp_out[64]; static int dsp_out_r, dsp_out_w;
static uint8_t dsp_cmd, dsp_args[4]; static int dsp_nargs, dsp_need;
static int dsp_reset_state, dsp_test_reg, dsp_speaker = 1;
static uint8_t mixer_index, mixer[256];
volatile int sb_irq_pending;
static struct {
    int active, autoinit, bits16, stereo, is_signed, paused;
    uint32_t rate;                             /* sample frames per second */
    uint32_t block_bytes, left;                /* bytes per IRQ block, bytes until the next IRQ */
} play;
static uint32_t sb_rate_tc = 22050;
/* The transfer clock: how many bytes the card has taken from DMA, as a smooth function of time
 * (as real hardware does), rather than in the bursts the output thread happens to need. The
 * output reads a little behind it, so it only ever plays data the driver has already mixed. */
static double xfer_t0, xfer_base, irq_next, rd_frames, cap_frames;
#define XFER_AHEAD 0.002                         /* seconds the output reads ahead of the transfer position */
static double xfer_bps(void) { return (double)play.rate * (play.stereo ? 2 : 1) * (play.bits16 ? 2 : 1); }
static int host_frozen;                          /* the game is paused: the card stands still (sb_freeze) */
static double xfer_now(double t) {
    return (!play.active || play.paused || host_frozen || !xfer_t0) ? xfer_base : xfer_base + (t - xfer_t0) * xfer_bps();
}
static void xfer_rebase(void) { double t = now_s(); xfer_base = xfer_now(t); xfer_t0 = t; }
void sb_freeze(int on) {
    LOCK(sb_lock);
    if (on && !host_frozen) { xfer_rebase(); host_frozen = 1; }
    else if (!on && host_frozen) { host_frozen = 0; xfer_t0 = now_s(); }
    UNLOCK(sb_lock);
}
static void dsp_put(uint8_t b) { dsp_out[dsp_out_w++ & 63] = b; }
volatile int sb_edge;
long sb_irqs;
static void sb_raise(int which) { sb_irq_pending |= which; mixer[0x82] |= which; sb_edge = 1; sb_host_irq(); }
static void dsp_start(int bits16, int autoinit, int stereo, int is_signed, uint32_t len_units) {
    play.bits16 = bits16; play.autoinit = autoinit; play.stereo = stereo; play.is_signed = is_signed;
    play.block_bytes = len_units * (bits16 ? 2 : 1); play.left = play.block_bytes;
    play.active = 1; play.paused = 0;
    xfer_base = 0; xfer_t0 = now_s(); irq_next = play.block_bytes; rd_frames = 0; cap_frames = 0;
    static int n; if (n++ < 12) { int ch = bits16 ? sb_dma16 : sb_dma8;
        lg("  SB play: %d-bit %s %s, %u Hz, block %u bytes; DMA%d at %#x count %u mode %02x masked %d\n", bits16 ? 16 : 8,
           stereo ? "stereo" : "mono",
           autoinit ? "auto-init" : "single", play.rate, play.block_bytes, ch, dma_lin(ch), dma[ch].base_count + 1, dma[ch].mode, dma[ch].masked); }
}
static uint32_t block_len = 0x800;            /* from DSP 48h, in transfer units */
static void dsp_command_done(void) {
    uint8_t *a = dsp_args;
    if (SB_FLAG(dbg_dsp, "TG_DEBUG_DSP")) {
        static int n;
        if (n++ < 80) lg("  DSP cmd %02x args %02x %02x %02x\n", dsp_cmd, a[0], a[1], a[2]);
    }
    switch (dsp_cmd) {
    case 0x10: break;                                          /* direct DAC: ignore */
    case 0x14: case 0x91:                                      /* single-cycle 8-bit DMA */
        if (dsp_cmd == 0x14) block_len = (a[0] | a[1] << 8) + 1;
        play.rate = sb_rate_tc / ((mixer[0x0E] & 2) ? 2 : 1);
        dsp_start(0, 0, (mixer[0x0E] & 2) != 0, 0, block_len); break;
    case 0x1C: case 0x90:                                      /* auto-init 8-bit DMA */
        play.rate = sb_rate_tc / ((mixer[0x0E] & 2) ? 2 : 1);
        dsp_start(0, 1, (mixer[0x0E] & 2) != 0, 0, block_len); break;
    case 0x40: sb_rate_tc = 1000000 / (256 - a[0]); break;     /* time constant */
    case 0x41: case 0x42: if (play.active) xfer_rebase(); sb_rate_tc = (a[0] << 8) | a[1]; play.rate = sb_rate_tc; break;
    case 0x48: block_len = (a[0] | a[1] << 8) + 1; break;
    case 0x80: { uint32_t n = (a[0] | a[1] << 8) + 1; (void)n; sb_raise(1); break; }   /* silence: IRQ at once */
    case 0xD0: case 0xD5: if (play.active && !play.paused) { xfer_rebase(); play.paused = 1; } break;
    case 0xD4: case 0xD6: if (play.paused) { play.paused = 0; xfer_t0 = now_s(); } break;
    case 0xD1: dsp_speaker = 1; break;
    case 0xD3: dsp_speaker = 0; break;
    case 0xD8: dsp_put(dsp_speaker ? 0xFF : 0x00); break;
    case 0xD9: case 0xDA: play.autoinit = 0; break;            /* stop after this block */
    case 0xE0: dsp_put(~a[0]); break;
    case 0xE1: dsp_put(4); dsp_put(5); break;                  /* DSP 4.05: Sound Blaster 16 */
    case 0xE3: { const char *c = "COPYRIGHT (C) CREATIVE TECHNOLOGY LTD, 1992."; while (*c) dsp_put(*c++); dsp_put(0); break; }
    case 0xE4: dsp_test_reg = a[0]; break;
    case 0xE8: dsp_put(dsp_test_reg); break;
    case 0xF2: sb_raise(1); break;                             /* force 8-bit IRQ (IRQ detection) */
    case 0xF3: sb_raise(2); break;
    default:
        if ((dsp_cmd & 0xF0) == 0xB0 || (dsp_cmd & 0xF0) == 0xC0) {   /* SB16 generic DMA */
            uint32_t len = (a[1] | a[2] << 8) + 1;
            play.rate = sb_rate_tc;
            dsp_start((dsp_cmd & 0xF0) == 0xB0, (dsp_cmd & 0x04) != 0, (a[0] & 0x20) != 0, (a[0] & 0x10) != 0, len);
        } else { static int n; if (n++ < 20) lg("  SB DSP command %02x not handled\n", dsp_cmd); }
    }
}
static int dsp_args_for(uint8_t c) {
    switch (c) {
    case 0x10: case 0x40: case 0xE0: case 0xE4: return 1;
    case 0x14: case 0x41: case 0x42: case 0x48: case 0x80: return 2;
    }
    if ((c & 0xF0) == 0xB0 || (c & 0xF0) == 0xC0) return 3;
    return 0;
}
static void mixer_write(uint8_t v) {
    if (mixer_index == 0x00) { memset(mixer, 0, sizeof mixer); mixer[0x22] = mixer[0x04] = 0xFF; }
    if (mixer_index == 0x80 || mixer_index == 0x81) return;      /* IRQ/DMA config is read-only here */
    mixer[mixer_index] = v;
}
static uint8_t mixer_read(void) {
    switch (mixer_index) {
    case 0x80: return sb_irq == 2 ? 1 : sb_irq == 5 ? 2 : sb_irq == 7 ? 4 : 8;
    case 0x81: return (1 << sb_dma8) | (sb_dma16 >= 5 ? 1 << sb_dma16 : 0);
    case 0x82: return mixer[0x82] | 0x20;
    }
    return mixer[mixer_index];
}
int sb_port_out(uint32_t port, uint32_t v) {
    if (port >= SB_BASE && port < SB_BASE + 0x10) {
        LOCK(sb_lock);
        switch (port - SB_BASE) {
        case 0x4: mixer_index = v; break;
        case 0x5: mixer_write(v); break;
        case 0x6:
            if (v & 1) dsp_reset_state = 1;
            else if (dsp_reset_state) { dsp_reset_state = 0; dsp_out_r = dsp_out_w = 0; dsp_need = 0; play.active = 0; dsp_put(0xAA); }
            break;
        case 0xC:
            if (dsp_need) { dsp_args[dsp_nargs++] = v; if (--dsp_need == 0) dsp_command_done(); }
            else { dsp_cmd = v; dsp_nargs = 0; dsp_need = dsp_args_for(v); if (!dsp_need) dsp_command_done(); }
            break;
        }
        UNLOCK(sb_lock);
        return 1;
    }
    if (port >= 0x388 && port <= 0x38B) return 1;              /* FM: not used by this game */
    if (port <= 0x0F || (port >= 0xC0 && port <= 0xDF) || (port >= 0x81 && port <= 0x8F)) {
        LOCK(sb_lock); int r = dma_port_out(port, v); UNLOCK(sb_lock); return r;
    }
    return 0;
}
int sb_port_in(uint32_t port, uint32_t *v) {
    if (port >= SB_BASE && port < SB_BASE + 0x10) {
        LOCK(sb_lock);
        switch (port - SB_BASE) {
        case 0x5: *v = mixer_read(); break;
        case 0xA: *v = dsp_out_r != dsp_out_w ? dsp_out[dsp_out_r++ & 63] : 0xFF; break;
        case 0xC: *v = 0x7F; break;                                /* write buffer ready */
        case 0xE: *v = dsp_out_r != dsp_out_w ? 0xFF : 0x7F; sb_irq_pending &= ~1; mixer[0x82] &= ~1; break;   /* ack 8-bit IRQ */
        case 0xF: *v = 0xFF; sb_irq_pending &= ~2; mixer[0x82] &= ~2; break;                                  /* ack 16-bit IRQ */
        default: *v = 0xFF;
        }
        UNLOCK(sb_lock);
        return 1;
    }
    if (port >= 0x388 && port <= 0x38B) { *v = 0xFF; return 1; } /* no OPL */
    if (port <= 0x0F || (port >= 0xC0 && port <= 0xDF) || (port >= 0x81 && port <= 0x8F)) {
        LOCK(sb_lock); int r = dma_port_in(port, v); UNLOCK(sb_lock); return r;
    }
    return 0;
}

/* ---------- output: waveOut at 44.1 kHz, resampling the DSP's stream ---------- */
#define OUT_RATE 44100
#define OUT_FRAMES 220                          /* 5 ms per buffer */
#define OUT_BUFS 10
double sb_volume = 1.0;
double sb_filter_hz = 8000;                      /* the card's output low-pass (lowpass) */
static int sb_declick = 1;                       /* (declick) */

static int play_channel(void) { return play.bits16 ? sb_dma16 : sb_dma8; }
static uint32_t dma_buf_len(int ch) { return ((uint32_t)dma[ch].base_count + 1) * (ch < 4 ? 1 : 2); }
/* Bring the transfer up to now: raise block interrupts that are due and update the DMA
 * controller's address/count registers to where the card is. Caller holds sb_lock. */
static void sb_tick_locked(void) {
    if (!play.active) return;
    double T = xfer_now(now_s());
    while (T >= irq_next) {
        sb_raise(play.bits16 ? 2 : 1);
        if (play.autoinit) irq_next += play.block_bytes;
        else { play.active = 0; xfer_base = irq_next; T = irq_next; break; }
    }
    int ch = play_channel(), unit = ch < 4 ? 1 : 2;
    uint32_t L = dma_buf_len(ch);
    double pos = (dma[ch].mode & 0x10) ? fmod(T, L) : (T < L ? T : L);
    uint32_t done = (uint32_t)pos / unit;
    dma[ch].cur_addr = dma[ch].base_addr + done;
    dma[ch].cur_count = (uint16_t)(dma[ch].base_count - done);
}
#ifdef _WIN32                                    /* capture and output run in the sound threads (Windows) */
static int16_t outbuf[OUT_BUFS][OUT_FRAMES * 2];
static uint32_t dma_buf_base(int ch) { return ch < 4 ? ((uint32_t)dma[ch].page << 16) | dma[ch].base_addr
                                                     : ((uint32_t)(dma[ch].page & 0xFE) << 16) | ((uint32_t)dma[ch].base_addr << 1); }
/* one source frame by index, from the DMA buffer */
static void read_frame(double f, int16_t lr[2]) {
    int ch = play_channel(), bps = play.bits16 ? 2 : 1, fb = bps * (play.stereo ? 2 : 1);
    uint32_t L = dma_buf_len(ch), base = dma_buf_base(ch);
    double off = f * fb; uint32_t o = (uint32_t)((dma[ch].mode & 0x10) ? fmod(off, L) : (off < L ? off : L - fb));
    uint8_t raw[4]; memcpy(raw, sb_host_mem(base + o), fb);
    for (int c = 0; c < 2; c++) {
        int k = play.stereo ? c : 0;
        if (bps == 2) { int16_t v = (int16_t)(raw[2 * k] | raw[2 * k + 1] << 8); lr[c] = play.is_signed ? v : (int16_t)(v ^ 0x8000); }
        else { uint8_t v = raw[k]; lr[c] = play.is_signed ? (int16_t)((int8_t)v << 8) : (int16_t)((v - 128) << 8); }
    }
}
/* Capture. Measured with TG_DEBUG_DMAW: every timer tick the HMI driver refills the buffer from
 * about 17 ms ahead of the card's position to about 44 ms ahead, and starts overwriting a spot for
 * the next lap ~1.5 ms after the card has passed it. So a sample is only final while it lies
 * 0-17 ms ahead of the card. Every millisecond (the timer thread, and every DMA register read)
 * the samples that have just come within XFER_AHEAD of the card are copied into a FIFO; the
 * output then plays from the FIFO at its own pace. */
#define FIFO_N 32768
static int16_t fifo[FIFO_N][2]; static uint32_t fifo_w, fifo_r;
static long sb_holds, sb_resyncs;
/* De-click. The game's samples often start and stop mid-waveform: the mix jumps straight from
 * digital silence to a large value (or back), which is heard as a click or crackle every time an
 * effect starts or ends. Measured in a recording: steps of 3,000-6,000 in one sample. When the
 * output leaves or reaches exact silence with such a step, ramp it over ~2 ms instead. Sounds
 * that start or stop inside other sound are left alone. */
#define DECLICK_N 48                             /* ramp length, source frames (~2 ms) */
#define SILENCE_N 32                             /* exact zeros in a row that count as silence */
static void declick(int16_t *f) {
    /* 8-bit sound crosses exact zero all the time, so "silence" means SILENCE_N zeros in a row.
     * The fade-out is applied when such a run is confirmed, to the frames just before it, which
     * are still queued (the FIFO holds ~30 ms). */
    static int ramp_in[2], zeros[2] = { SILENCE_N, SILENCE_N };
    for (int c = 0; c < 2; c++) {
        int v = f[c];
        if (v == 0) {
            if (++zeros[c] == SILENCE_N) {             /* just became silence: fade what led into it */
                uint32_t avail = fifo_w - fifo_r;
                int16_t *last = fifo[(fifo_w - SILENCE_N) % FIFO_N];   /* the last non-zero frame */
                if (avail > SILENCE_N && (last[c] > 1500 || last[c] < -1500)) {
                    int n = (int)(avail - SILENCE_N) < DECLICK_N ? (int)(avail - SILENCE_N) : DECLICK_N;
                    for (int k = 1; k <= n; k++) {
                        int16_t *p = fifo[(fifo_w - SILENCE_N + 1 - k) % FIFO_N];
                        p[c] = (int16_t)(p[c] * (k - 1) / n);
                    }
                }
            }
            ramp_in[c] = 0;
        } else {
            if (zeros[c] >= SILENCE_N && (v > 1500 || v < -1500)) ramp_in[c] = DECLICK_N;   /* leaving silence with a jump */
            zeros[c] = 0;
            if (ramp_in[c]) { f[c] = (int16_t)(v * (DECLICK_N - ramp_in[c] + 1) / (DECLICK_N + 1)); ramp_in[c]--; }
        }
    }
}
static void capture_locked(void) {
    if (!play.active || play.paused || host_frozen || !play.rate) return;
    int fb = (play.bits16 ? 2 : 1) * (play.stereo ? 2 : 1);
    double want = xfer_now(now_s()) / fb + XFER_AHEAD * play.rate;
    if (cap_frames < want - 0.015 * play.rate) { cap_frames = want; sb_resyncs++; }   /* we were away too long */
    static int dbg_capture = -1;
    if (SB_FLAG(dbg_capture, "TG_DEBUG_CAPTURE")) {   /* re-read frames the card has just reached: did they change after we took them? */
        static int16_t raw[8192][2]; static double vf; static long checked, changed; static double t_rep;
        double now_f = xfer_now(now_s()) / fb - 0.0005 * play.rate;   /* just after the card read them: final */
        if (vf < now_f - 4000) vf = now_f;
        while (vf + 1 <= now_f && vf < cap_frames) {
            int16_t cur[2]; read_frame(vf, cur); int16_t *was = raw[(uint32_t)vf % 8192];
            checked++; if (cur[0] != was[0] || cur[1] != was[1]) changed++;
            vf += 1;
        }
        if (now_s() - t_rep > 5) {
            if (t_rep) lg("  capture check: %ld of %ld frames changed after capture\n", changed, checked);
            checked = changed = 0;
            t_rep = now_s();
        }
        for (double g = cap_frames; g + 1 <= want; g += 1) read_frame(g, raw[(uint32_t)g % 8192]);
    }
    while (cap_frames + 1 <= want && fifo_w - fifo_r < FIFO_N - 1) {
        int16_t *f = fifo[fifo_w % FIFO_N];
        read_frame(cap_frames, f); cap_frames += 1;
        if (sb_declick) declick(f);
        fifo_w++;
    }
}
/* Output: resample the FIFO to 44.1 kHz. The sound device's clock drifts against the PC clock
 * and wakes in bursts, so the rate is nudged by up to 0.5% to keep the FIFO about FIFO_TARGET
 * full, instead of running dry or overflowing (both clicks). */
#define FIFO_TARGET 0.030
static int16_t last_out[2]; static double out_frac; static uint32_t out_rate_seen;
static void render(int16_t *out, int frames) {
    LOCK(sb_lock);
    sb_tick_locked(); capture_locked();
    uint32_t rate = play.rate ? play.rate : 22050;
    if (rate != out_rate_seen) { out_rate_seen = rate; out_frac = 0; }
    double fill = fifo_w - fifo_r, target = FIFO_TARGET * rate;
    double err = (fill - target) / (0.5 * rate);
    if (err > 0.005) err = 0.005;
    if (err < -0.005) err = -0.005;
    double step = (double)rate / OUT_RATE * (1 + err);
    for (int i = 0; i < frames; i++) {
        if (fifo_w - fifo_r >= 2) {
            int16_t *a = fifo[fifo_r % FIFO_N], *b = fifo[(fifo_r + 1) % FIFO_N];
            for (int c = 0; c < 2; c++) last_out[c] = (int16_t)(a[c] + (b[c] - a[c]) * out_frac);
            out_frac += step;
            while (out_frac >= 1.0 && fifo_w - fifo_r >= 2) { out_frac -= 1.0; fifo_r++; }
        } else {                                    /* nothing to play: fade the last sample, no click */
            if (play.active && !play.paused && !host_frozen) sb_holds++;
            last_out[0] = last_out[0] * 255 / 256; last_out[1] = last_out[1] * 255 / 256;
        }
        out[2 * i] = last_out[0]; out[2 * i + 1] = last_out[1];
    }
    UNLOCK(sb_lock);
}
/* The card's analogue output stage: a Sound Blaster rolled off the top end, which softens the
 * hiss and grit of 8-bit samples. A 2-pole low-pass (Butterworth) at sb_filter_hz does the same. */
static void lowpass(int16_t *buf, int frames) {
    static double z[2][2]; static double b0, b1, b2, a1, a2, made_for;
    if (made_for != sb_filter_hz) {
        double w = 2 * 3.14159265358979 * sb_filter_hz / OUT_RATE, cw = cos(w), al = sin(w) / (2 * 0.7071);
        double a0 = 1 + al; b0 = (1 - cw) / 2 / a0; b1 = (1 - cw) / a0; b2 = b0; a1 = -2 * cw / a0; a2 = (1 - al) / a0;
        made_for = sb_filter_hz; memset(z, 0, sizeof z);
    }
    for (int i = 0; i < frames; i++) for (int c = 0; c < 2; c++) {
        double x = buf[2 * i + c], y = b0 * x + z[c][0];
        z[c][0] = b1 * x - a1 * y + z[c][1]; z[c][1] = b2 * x - a2 * y;
        buf[2 * i + c] = (int16_t)(y > 32767 ? 32767 : y < -32768 ? -32768 : y);
    }
}
/* TG_WAV=file: also record everything the card plays (before the volume setting) */
static FILE *wavf; static uint32_t wav_frames;
static void wav_header(void) {
    long pos = ftell(wavf); uint32_t data = wav_frames * 4;
    uint8_t h[44]; memcpy(h, "RIFF", 4); *(uint32_t *)(h + 4) = 36 + data; memcpy(h + 8, "WAVEfmt ", 8);
    *(uint32_t *)(h + 16) = 16; *(uint16_t *)(h + 20) = 1; *(uint16_t *)(h + 22) = 2; *(uint32_t *)(h + 24) = OUT_RATE;
    *(uint32_t *)(h + 28) = OUT_RATE * 4;
    *(uint16_t *)(h + 32) = 4;
    *(uint16_t *)(h + 34) = 16;
    memcpy(h + 36, "data", 4);
    *(uint32_t *)(h + 40) = data;
    fseek(wavf, 0, SEEK_SET); fwrite(h, 1, 44, wavf); fseek(wavf, pos, SEEK_SET); fflush(wavf);
}
/* Captures samples as the card reaches them, every 0.5 ms (see capture_locked). */
static DWORD WINAPI capture_thread(LPVOID p) {
    (void)p;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    HANDLE t = CreateWaitableTimerExW(NULL, NULL, 0x2 /* high resolution */, TIMER_ALL_ACCESS);
    if (!t) t = CreateWaitableTimerW(NULL, FALSE, NULL);
    LARGE_INTEGER due; due.QuadPart = -5000;           /* 0.5 ms */
    for (;;) {
        SetWaitableTimer(t, &due, 0, NULL, NULL, FALSE); WaitForSingleObject(t, 5);
        LOCK(sb_lock); sb_tick_locked(); capture_locked(); UNLOCK(sb_lock);
    }
    return 0;
}
static DWORD WINAPI audio_thread(LPVOID p) {
    if (sb_host_env("TG_WAV") && (wavf = fopen(sb_host_env("TG_WAV"), "wb"))) { uint8_t z[44] = { 0 }; fwrite(z, 1, 44, wavf); }
    (void)p;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    WAVEFORMATEX wf; memset(&wf, 0, sizeof wf);
    wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 2; wf.nSamplesPerSec = OUT_RATE; wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4; wf.nAvgBytesPerSec = OUT_RATE * 4;
    HWAVEOUT wo;
    if (waveOutOpen(&wo, WAVE_MAPPER, &wf, (DWORD_PTR)ev, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        lg("sound: no audio output device\n");
        return 0;
    }
    /* automated (headless) runs and TG_MUTE: keep the audio clock and TG_WAV capture, play silence */
    int muted = sb_host_env("TG_HEADLESS") || sb_host_env("TG_MUTE");
    if (muted) lg("sound: muted (test run)\n");
    WAVEHDR hdr[OUT_BUFS]; memset(hdr, 0, sizeof hdr);
    for (int i = 0; i < OUT_BUFS; i++) {
        hdr[i].lpData = (LPSTR)outbuf[i]; hdr[i].dwBufferLength = sizeof outbuf[i];
        waveOutPrepareHeader(wo, &hdr[i], sizeof hdr[i]);
        render(outbuf[i], OUT_FRAMES); if (muted) memset(outbuf[i], 0, sizeof outbuf[i]); waveOutWrite(wo, &hdr[i], sizeof hdr[i]);
    }
    lg("sound: Sound Blaster 16 at %#x, IRQ %d, DMA %d/%d -> waveOut %d Hz\n", SB_BASE, sb_irq, sb_dma8, sb_dma16, OUT_RATE);
    for (;;) {
        WaitForSingleObject(ev, 50);
        {   /* all buffers finished at once = the device ran dry (an audible gap) */
            int done = 0; for (int i = 0; i < OUT_BUFS; i++) done += (hdr[i].dwFlags & WHDR_DONE) != 0;
            static long underruns, wakes; static double t_rep; wakes++;
            if (done == OUT_BUFS) underruns++;
            if (now_s() - t_rep > 5) {
                if (t_rep) lg("  sound output: %ld underruns in %ld wake-ups, %ld held samples, %ld resyncs\n", underruns, wakes, sb_holds, sb_resyncs);
                underruns = wakes = 0;
                sb_holds = sb_resyncs = 0;
                t_rep = now_s();
            }
        }
        for (int i = 0; i < OUT_BUFS; i++) if (hdr[i].dwFlags & WHDR_DONE) {
            render(outbuf[i], OUT_FRAMES);
            if (sb_filter_hz > 0) lowpass(outbuf[i], OUT_FRAMES);
            if (wavf) { fwrite(outbuf[i], 4, OUT_FRAMES, wavf); wav_frames += OUT_FRAMES; }
            if (wavf && (wav_frames % (OUT_RATE)) < OUT_FRAMES) wav_header();   /* keep the header current */
            if (sb_volume != 1.0) for (int k = 0; k < OUT_FRAMES * 2; k++) outbuf[i][k] = (int16_t)(outbuf[i][k] * sb_volume);
            if (muted) memset(outbuf[i], 0, sizeof outbuf[i]);
            hdr[i].dwFlags &= ~WHDR_DONE;
            waveOutWrite(wo, &hdr[i], sizeof hdr[i]);
        }
    }
    return 0;
}
#endif
void sb_init(void) {
#ifdef _WIN32
    InitializeCriticalSection(&sb_lock);
#endif
    for (int i = 0; i < 8; i++) dma[i].masked = 1;
    mixer[0x22] = mixer[0x04] = 0xFF;
    if (sb_host_env("TG_VOLUME")) sb_volume = atof(sb_host_env("TG_VOLUME"));
    if (sb_host_env("TG_NO_DECLICK")) sb_declick = 0;
#ifdef _WIN32
    CreateThread(NULL, 0, audio_thread, NULL, 0, NULL);
    CreateThread(NULL, 0, capture_thread, NULL, 0, NULL);
#endif
}

/* the transfer up to now (the runtime's interrupt delivery); is a transfer running */
void sb_tick(void) { LOCK(sb_lock); sb_tick_locked(); UNLOCK(sb_lock); }
int sb_playing(void) { return play.active; }

/* ---------- save states (the runtime's savestate.c) ---------- */
#define PUT(x) *ok &= fwrite(&(x), 1, sizeof(x), f) == sizeof(x)
#define GET(x) *ok &= fread(&(x), 1, sizeof(x), f) == sizeof(x)
void sb_save(FILE *f, int *ok) {
    LOCK(sb_lock);
    double xpos = xfer_now(now_s());
    PUT(dma); PUT(dma_ff); PUT(dsp_out); PUT(dsp_out_r); PUT(dsp_out_w); PUT(dsp_cmd); PUT(dsp_args); PUT(dsp_nargs); PUT(dsp_need);
    PUT(dsp_reset_state); PUT(dsp_test_reg); PUT(dsp_speaker); PUT(mixer_index); PUT(mixer); PUT(play); PUT(sb_rate_tc);
    PUT(xpos); PUT(irq_next); PUT(rd_frames); PUT(cap_frames); PUT(block_len);
    UNLOCK(sb_lock);
}
void sb_load(FILE *f, int *ok) {
    LOCK(sb_lock);
    double xpos;
    GET(dma); GET(dma_ff); GET(dsp_out); GET(dsp_out_r); GET(dsp_out_w); GET(dsp_cmd); GET(dsp_args); GET(dsp_nargs); GET(dsp_need);
    GET(dsp_reset_state); GET(dsp_test_reg); GET(dsp_speaker); GET(mixer_index); GET(mixer); GET(play); GET(sb_rate_tc);
    GET(xpos); GET(irq_next); GET(rd_frames); GET(cap_frames); GET(block_len);
    xfer_base = xpos; xfer_t0 = now_s(); sb_irq_pending = 0; sb_edge = 0;
    UNLOCK(sb_lock);
}
