/*
 * A real-mode x86 interpreter (8086 to 386 integer instructions, no FPU) for dosrun.c, so the
 * player's DOS tools (the 1.1 updater) also run on PCs without Windows Hypervisor Platform, such
 * as the recompiled game's setup. It works on dosrun's memory (dr_m) and register file (dr_r):
 * rm_run() executes until a HLT, the way the WHP vCPU stops on the interrupt stubs.
 */
#include "dosrun_int.h"
#include "log.h"
#include <string.h>

enum { RM_ES, RM_CS, RM_SS, RM_DS, RM_FS, RM_GS };
enum { RM_EAX, RM_ECX, RM_EDX, RM_EBX, RM_ESP, RM_EBP, RM_ESI, RM_EDI };
#define RM_CF 0x001u
#define RM_PF 0x004u
#define RM_AF 0x010u
#define RM_ZF 0x040u
#define RM_SF 0x080u
#define RM_TF 0x100u
#define RM_IF 0x200u
#define RM_DF 0x400u
#define RM_OF 0x800u
#define RM_ARITH (RM_CF | RM_PF | RM_AF | RM_ZF | RM_SF | RM_OF)

static struct { uint32_t r[8]; uint16_t s[6]; uint16_t ip; uint32_t fl; } rm;
static struct { int seg, os, as, rep; } rp;            /* prefixes of the current instruction */
static int rm_fault;                                    /* an instruction it cannot run */

static uint32_t rm_lin(uint32_t a) { a &= 0x1FFFFF; return a < DR_MEM ? a : (a & 0xFFFFF); }
static uint32_t rm_rd8(uint32_t a) { return dr_m[rm_lin(a)]; }
static uint32_t rm_rd16(uint32_t a) { return rm_rd8(a) | rm_rd8(a + 1) << 8; }
static uint32_t rm_rd32(uint32_t a) { return rm_rd16(a) | rm_rd16(a + 2) << 16; }
static void rm_wr8(uint32_t a, uint32_t v) {
    a = rm_lin(a);
    if (a < 0xF0000 || a >= 0x100000) dr_m[a] = (uint8_t)v;
}   /* the BIOS area (stubs) is ROM */
static void rm_wr16(uint32_t a, uint32_t v) { rm_wr8(a, v); rm_wr8(a + 1, v >> 8); }
static void rm_wr32(uint32_t a, uint32_t v) { rm_wr16(a, v); rm_wr16(a + 2, v >> 16); }
static uint32_t rm_rd(uint32_t a, int sz) { return sz == 1 ? rm_rd8(a) : sz == 2 ? rm_rd16(a) : rm_rd32(a); }
static void rm_wr(uint32_t a, uint32_t v, int sz) { if (sz == 1) rm_wr8(a, v); else if (sz == 2) rm_wr16(a, v); else rm_wr32(a, v); }
static uint32_t rm_sb(uint32_t s) { return (uint32_t)rm.s[s] << 4; }

static uint32_t rm_f8(void) { uint32_t v = rm_rd8(rm_sb(RM_CS) + rm.ip); rm.ip++; return v; }
static uint32_t rm_f16(void) { uint32_t lo = rm_f8(); return lo | rm_f8() << 8; }
static uint32_t rm_f32(void) { uint32_t lo = rm_f16(); return lo | rm_f16() << 16; }
static uint32_t rm_fimm(int sz) { return sz == 1 ? rm_f8() : sz == 2 ? rm_f16() : rm_f32(); }

static uint32_t rm_mask(int sz) { return sz == 1 ? 0xFFu : sz == 2 ? 0xFFFFu : 0xFFFFFFFFu; }
static uint32_t rm_msb(int sz) { return sz == 1 ? 0x80u : sz == 2 ? 0x8000u : 0x80000000u; }
static uint32_t rm_sx(uint32_t v, int sz) { return sz == 1 ? (uint32_t)(int32_t)(int8_t)v : sz == 2 ? (uint32_t)(int32_t)(int16_t)v : v; }

static uint32_t rm_getr(int r, int sz) {
    if (sz == 1) return r < 4 ? rm.r[r] & 0xFF : (rm.r[r - 4] >> 8) & 0xFF;
    return sz == 2 ? rm.r[r] & 0xFFFF : rm.r[r];
}
static void rm_setr(int r, uint32_t v, int sz) {
    if (sz == 1) { if (r < 4) rm.r[r] = (rm.r[r] & ~0xFFu) | (v & 0xFF); else rm.r[r - 4] = (rm.r[r - 4] & ~0xFF00u) | (v & 0xFF) << 8; }
    else if (sz == 2) rm.r[r] = (rm.r[r] & ~0xFFFFu) | (v & 0xFFFF);
    else rm.r[r] = v;
}

/* ---------- stack ---------- */
static void rm_push(uint32_t v, int sz) {
    uint16_t sp = (uint16_t)(rm.r[RM_ESP] - sz); rm.r[RM_ESP] = (rm.r[RM_ESP] & ~0xFFFFu) | sp;
    rm_wr(rm_sb(RM_SS) + sp, v, sz);
}
static uint32_t rm_pop(int sz) {
    uint16_t sp = (uint16_t)rm.r[RM_ESP]; uint32_t v = rm_rd(rm_sb(RM_SS) + sp, sz);
    rm.r[RM_ESP] = (rm.r[RM_ESP] & ~0xFFFFu) | (uint16_t)(sp + sz); return v;
}

/* ---------- ModRM ---------- */
typedef struct { int mod, reg, rm; uint32_t a; } rm_ea_t;
static rm_ea_t rm_modrm(void) {
    rm_ea_t e; uint32_t b = rm_f8(); e.mod = b >> 6; e.reg = (b >> 3) & 7; e.rm = b & 7; e.a = 0;
    if (e.mod == 3) return e;
    int seg = RM_DS; uint32_t off = 0;
    if (rp.as == 2) {
        switch (e.rm) {
        case 0: off = rm.r[RM_EBX] + rm.r[RM_ESI]; break;
        case 1: off = rm.r[RM_EBX] + rm.r[RM_EDI]; break;
        case 2: off = rm.r[RM_EBP] + rm.r[RM_ESI]; seg = RM_SS; break;
        case 3: off = rm.r[RM_EBP] + rm.r[RM_EDI]; seg = RM_SS; break;
        case 4: off = rm.r[RM_ESI]; break;
        case 5: off = rm.r[RM_EDI]; break;
        case 6: if (e.mod == 0) off = rm_f16(); else { off = rm.r[RM_EBP]; seg = RM_SS; } break;
        case 7: off = rm.r[RM_EBX]; break;
        }
        if (e.mod == 1) off += rm_sx(rm_f8(), 1); else if (e.mod == 2) off += rm_f16();
        off &= 0xFFFF;
    } else {
        int base = e.rm;
        if (e.rm == 4) {
            uint32_t sib = rm_f8(); int sc = sib >> 6, ix = (sib >> 3) & 7; base = sib & 7;
            if (ix != 4) off = rm.r[ix] << sc;
            if (base == 5 && e.mod == 0) { off += rm_f32(); base = -1; }
        } else if (e.rm == 5 && e.mod == 0) { off = rm_f32(); base = -1; }
        if (base >= 0) { off += rm.r[base]; if (base == RM_ESP || base == RM_EBP) seg = RM_SS; }
        if (e.mod == 1) off += rm_sx(rm_f8(), 1); else if (e.mod == 2) off += rm_f32();
    }
    if (rp.seg >= 0) seg = rp.seg;
    e.a = rm_sb(seg) + off;
    return e;
}
static uint32_t rm_eard(rm_ea_t *e, int sz) { return e->mod == 3 ? rm_getr(e->rm, sz) : rm_rd(e->a, sz); }
static void rm_eawr(rm_ea_t *e, uint32_t v, int sz) { if (e->mod == 3) rm_setr(e->rm, v, sz); else rm_wr(e->a, v, sz); }

/* ---------- flags ---------- */
static void rm_szp(uint32_t r, int sz) {
    r &= rm_mask(sz);
    rm.fl &= ~(RM_ZF | RM_SF | RM_PF);
    if (!r) rm.fl |= RM_ZF;
    if (r & rm_msb(sz)) rm.fl |= RM_SF;
    uint8_t p = (uint8_t)r; p ^= p >> 4; p ^= p >> 2; p ^= p >> 1; if (!(p & 1)) rm.fl |= RM_PF;
}
static uint32_t rm_alu(int op, uint32_t a, uint32_t b, int sz) {
    uint32_t m = rm_mask(sz), hb = rm_msb(sz), r = 0, c = rm.fl & RM_CF ? 1 : 0;
    a &= m; b &= m;
    switch (op) {
    case 0: case 2: {                               /* add, adc */
        if (op == 0) c = 0;
        uint64_t w = (uint64_t)a + b + c; r = (uint32_t)w & m;
        rm.fl &= ~RM_ARITH;
        if (w > m) rm.fl |= RM_CF;
        if ((a ^ r) & (b ^ r) & hb) rm.fl |= RM_OF;
        if ((a ^ b ^ r) & 0x10) rm.fl |= RM_AF;
        rm_szp(r, sz); return r; }
    case 3: case 5: case 7: {                       /* sbb, sub, cmp */
        if (op != 3) c = 0;
        r = (a - b - c) & m;
        rm.fl &= ~RM_ARITH;
        if ((uint64_t)a < (uint64_t)b + c) rm.fl |= RM_CF;
        if ((a ^ b) & (a ^ r) & hb) rm.fl |= RM_OF;
        if ((a ^ b ^ r) & 0x10) rm.fl |= RM_AF;
        rm_szp(r, sz); return op == 7 ? a : r; }
    case 1: r = a | b; break;
    case 4: r = a & b; break;
    case 6: r = a ^ b; break;
    }
    rm.fl &= ~RM_ARITH; rm_szp(r, sz); return r;
}
static uint32_t rm_incdec(uint32_t a, int dec, int sz) {
    uint32_t cf = rm.fl & RM_CF; uint32_t r = rm_alu(dec ? 5 : 0, a, 1, sz);
    rm.fl = (rm.fl & ~RM_CF) | cf; return r;
}
static int rm_cc(int cc) {
    uint32_t f = rm.fl; int r;
    switch (cc >> 1) {
    case 0: r = !!(f & RM_OF); break;
    case 1: r = !!(f & RM_CF); break;
    case 2: r = !!(f & RM_ZF); break;
    case 3: r = !!(f & (RM_CF | RM_ZF)); break;
    case 4: r = !!(f & RM_SF); break;
    case 5: r = !!(f & RM_PF); break;
    case 6: r = !!(f & RM_SF) != !!(f & RM_OF); break;
    default: r = (f & RM_ZF) || (!!(f & RM_SF) != !!(f & RM_OF)); break;
    }
    return (cc & 1) ? !r : r;
}
static uint32_t rm_shift(int op, uint32_t a, uint32_t n, int sz) {
    uint32_t m = rm_mask(sz), hb = rm_msb(sz), bits = sz * 8; a &= m;
    n &= 31; if (!n) return a;
    uint32_t r = a, cf = 0;
    switch (op) {
    case 0: { uint32_t k = n % bits; r = k ? ((a << k) | (a >> (bits - k))) & m : a; cf = r & 1;
        rm.fl = (rm.fl & ~(RM_CF | RM_OF)) | (cf ? RM_CF : 0) | ((!!(r & hb) ^ cf) ? RM_OF : 0); return r; }
    case 1: { uint32_t k = n % bits; r = k ? ((a >> k) | (a << (bits - k))) & m : a; cf = !!(r & hb);
        rm.fl = (rm.fl & ~(RM_CF | RM_OF)) | (cf ? RM_CF : 0) | (((r ^ (r << 1)) & hb) ? RM_OF : 0); return r; }
    case 2: {
            uint32_t c = rm.fl & RM_CF ? 1 : 0;
            for (uint32_t i = 0; i < n; i++) {
                uint32_t out = !!(r & hb);
                r = ((r << 1) | c) & m;
                c = out;
            }
        rm.fl = (rm.fl & ~(RM_CF | RM_OF)) | (c ? RM_CF : 0) | ((!!(r & hb) ^ c) ? RM_OF : 0); return r; }
    case 3: { uint32_t c = rm.fl & RM_CF ? 1 : 0;
        rm.fl &= ~RM_OF; if ((!!(r & hb)) ^ c) rm.fl |= RM_OF;
        for (uint32_t i = 0; i < n; i++) { uint32_t out = r & 1; r = (r >> 1) | (c ? hb : 0); c = out; }
        rm.fl = (rm.fl & ~RM_CF) | (c ? RM_CF : 0); return r; }
    case 4: case 6: cf = n <= bits ? (a >> (bits - n)) & 1 : 0; r = n < bits ? (a << n) & m : 0;
        rm.fl &= ~(RM_ARITH); rm_szp(r, sz); if (cf) rm.fl |= RM_CF; if ((!!(r & hb)) ^ cf) rm.fl |= RM_OF; return r;
    case 5: cf = n <= bits ? (a >> (n - 1)) & 1 : 0; r = n < bits ? a >> n : 0;
        rm.fl &= ~(RM_ARITH); rm_szp(r, sz); if (cf) rm.fl |= RM_CF; if (n == 1 && (a & hb)) rm.fl |= RM_OF; return r;
    default: { int32_t s = (int32_t)rm_sx(a, sz);
        if (n >= bits) { r = s < 0 ? m : 0; cf = s < 0; } else { r = (uint32_t)(s >> n) & m; cf = (uint32_t)(s >> (n - 1)) & 1; }
        rm.fl &= ~(RM_ARITH); rm_szp(r, sz); if (cf) rm.fl |= RM_CF; return r; }
    }
}

/* ---------- interrupts ---------- */
static void rm_intr(int n) {
    rm_push(rm.fl & 0xFFFF, 2); rm_push(rm.s[RM_CS], 2); rm_push(rm.ip, 2);
    rm.fl &= ~(RM_IF | RM_TF);
    rm.ip = (uint16_t)rm_rd16(n * 4); rm.s[RM_CS] = (uint16_t)rm_rd16(n * 4 + 2);
}
static void rm_setfl(uint32_t v, int sz) {
    uint32_t keep = sz == 2 ? 0xFFFF0000u : 0;
    rm.fl = (rm.fl & keep) | (v & ~keep & 0x7FD5u) | 2;        /* a 386: no AC/ID bits (no CPUID) */
}

/* ---------- string instructions ---------- */
static uint32_t rm_idx(int r) { return rp.as == 2 ? rm.r[r] & 0xFFFF : rm.r[r]; }
static void rm_step_idx(int r, int sz) {
    int d = rm.fl & RM_DF ? -sz : sz;
    if (rp.as == 2) rm.r[r] = (rm.r[r] & ~0xFFFFu) | (uint16_t)(rm.r[r] + d); else rm.r[r] += d;
}
static uint32_t rm_count(void) { return rp.as == 2 ? rm.r[RM_ECX] & 0xFFFF : rm.r[RM_ECX]; }
static void rm_count_dec(void) {
    if (rp.as == 2) rm.r[RM_ECX] = (rm.r[RM_ECX] & ~0xFFFFu) | (uint16_t)(rm.r[RM_ECX] - 1);
    else rm.r[RM_ECX]--;
}
static void rm_string(int op, int sz) {
    int src = rp.seg >= 0 ? rp.seg : RM_DS;
    for (;;) {
        if (rp.rep && !rm_count()) return;
        switch (op) {
        case 0xA4: rm_wr(rm_sb(RM_ES) + rm_idx(RM_EDI), rm_rd(rm_sb(src) + rm_idx(RM_ESI), sz), sz);
            rm_step_idx(RM_ESI, sz);
            rm_step_idx(RM_EDI, sz);
            break;
        case 0xA6: rm_alu(7, rm_rd(rm_sb(src) + rm_idx(RM_ESI), sz), rm_rd(rm_sb(RM_ES) + rm_idx(RM_EDI), sz), sz);
            rm_step_idx(RM_ESI, sz);
            rm_step_idx(RM_EDI, sz);
            break;
        case 0xAA: rm_wr(rm_sb(RM_ES) + rm_idx(RM_EDI), rm_getr(RM_EAX, sz), sz); rm_step_idx(RM_EDI, sz); break;
        case 0xAC: rm_setr(RM_EAX, rm_rd(rm_sb(src) + rm_idx(RM_ESI), sz), sz); rm_step_idx(RM_ESI, sz); break;
        case 0xAE: rm_alu(7, rm_getr(RM_EAX, sz), rm_rd(rm_sb(RM_ES) + rm_idx(RM_EDI), sz), sz); rm_step_idx(RM_EDI, sz); break;
        case 0x6C: rm_wr(rm_sb(RM_ES) + rm_idx(RM_EDI), 0xFFFFFFFFu, sz); rm_step_idx(RM_EDI, sz); break;
        case 0x6E: rm_step_idx(RM_ESI, sz); break;
        }
        if (!rp.rep) return;
        rm_count_dec();
        if (op == 0xA6 || op == 0xAE) { int z = !!(rm.fl & RM_ZF); if ((rp.rep == 0xF3 && !z) || (rp.rep == 0xF2 && z)) return; }
    }
}

/* ---------- one instruction ---------- */
static uint32_t rm_hlt_at;          /* linear address of the HLT that stopped rm_run */
static void rm_exec(void) {
    rp.seg = -1; rp.os = 2; rp.as = 2; rp.rep = 0;
    uint16_t start_ip = rm.ip;
    uint32_t op;
    for (;;) {
        op = rm_f8();
        switch (op) {
        case 0x26: rp.seg = RM_ES; continue; case 0x2E: rp.seg = RM_CS; continue;
        case 0x36: rp.seg = RM_SS; continue; case 0x3E: rp.seg = RM_DS; continue;
        case 0x64: rp.seg = RM_FS; continue; case 0x65: rp.seg = RM_GS; continue;
        case 0x66: rp.os = 4; continue; case 0x67: rp.as = 4; continue;
        case 0xF0: continue;
        case 0xF2: case 0xF3: rp.rep = op; continue;
        }
        break;
    }
    int os = rp.os; rm_ea_t e; uint32_t a, b, r;
    if (op < 0x40 && (op & 7) < 6) {                      /* ALU forms */
        int alu = op >> 3, sz = (op & 1) ? os : 1;
        switch (op & 7) {
        case 0: case 1: e = rm_modrm();
            a = rm_eard(&e, sz);
            r = rm_alu(alu, a, rm_getr(e.reg, sz), sz);
            if (alu != 7) rm_eawr(&e, r, sz);
            return;
        case 2: case 3: e = rm_modrm();
            r = rm_alu(alu, rm_getr(e.reg, sz), rm_eard(&e, sz), sz);
            if (alu != 7) rm_setr(e.reg, r, sz);
            return;
        case 4: case 5: b = rm_fimm(sz); r = rm_alu(alu, rm_getr(RM_EAX, sz), b, sz); if (alu != 7) rm_setr(RM_EAX, r, sz); return;
        }
    }
    switch (op) {
    case 0x06: rm_push(rm.s[RM_ES], os); return; case 0x07: rm.s[RM_ES] = (uint16_t)rm_pop(os); return;
    case 0x0E: rm_push(rm.s[RM_CS], os); return;
    case 0x16: rm_push(rm.s[RM_SS], os); return; case 0x17: rm.s[RM_SS] = (uint16_t)rm_pop(os); return;
    case 0x1E: rm_push(rm.s[RM_DS], os); return; case 0x1F: rm.s[RM_DS] = (uint16_t)rm_pop(os); return;
    case 0x27: case 0x2F: {                                  /* DAA, DAS */
        uint32_t al = rm.r[0] & 0xFF, cf = rm.fl & RM_CF, af = rm.fl & RM_AF, old = al; rm.fl &= ~(RM_CF | RM_AF);
        if ((al & 0xF) > 9 || af) { al = op == 0x27 ? al + 6 : al - 6; rm.fl |= RM_AF; }
        if (old > 0x99 || cf) { al = op == 0x27 ? al + 0x60 : al - 0x60; rm.fl |= RM_CF; }
        rm_setr(0, al, 1); rm_szp(al, 1); return; }
    case 0x37: case 0x3F: {                                  /* AAA, AAS */
        if ((rm.r[0] & 0xF) > 9 || (rm.fl & RM_AF)) {
            uint32_t ax = rm.r[0] & 0xFFFF; ax = op == 0x37 ? ax + 0x106 : ax - 0x106; rm_setr(0, ax, 2); rm.fl |= RM_AF | RM_CF;
        } else rm.fl &= ~(RM_AF | RM_CF);
        rm_setr(0, rm.r[0] & 0xFF0F, 2); return; }
    }
    if (op >= 0x40 && op <= 0x47) { rm_setr(op & 7, rm_incdec(rm_getr(op & 7, os), 0, os), os); return; }
    if (op >= 0x48 && op <= 0x4F) { rm_setr(op & 7, rm_incdec(rm_getr(op & 7, os), 1, os), os); return; }
    if (op >= 0x50 && op <= 0x57) { uint32_t v = rm_getr(op & 7, os); rm_push(v, os); return; }
    if (op >= 0x58 && op <= 0x5F) { uint32_t v = rm_pop(os); rm_setr(op & 7, v, os); return; }
    if (op >= 0x70 && op <= 0x7F) { int8_t d = (int8_t)rm_f8(); if (rm_cc(op & 15)) rm.ip += d; return; }
    if (op >= 0x91 && op <= 0x97) { uint32_t t = rm_getr(op & 7, os); rm_setr(op & 7, rm_getr(0, os), os); rm_setr(0, t, os); return; }
    if (op >= 0xB0 && op <= 0xB7) { rm_setr(op & 7, rm_f8(), 1); return; }
    if (op >= 0xB8 && op <= 0xBF) { rm_setr(op & 7, rm_fimm(os), os); return; }
    if (op >= 0xD8 && op <= 0xDF) { rm_modrm(); return; }         /* no FPU: FNINIT/FNSTSW leave memory alone */
    switch (op) {
    case 0x60: { uint32_t sp = rm_getr(RM_ESP, os); for (int i = 0; i < 8; i++) rm_push(i == RM_ESP ? sp : rm_getr(i, os), os); return; }
    case 0x61: for (int i = 7; i >= 0; i--) { uint32_t v = rm_pop(os); if (i != RM_ESP) rm_setr(i, v, os); } return;
    case 0x62: rm_modrm(); return;                                /* BOUND: assume in range */
    case 0x68: rm_push(rm_fimm(os), os); return;
    case 0x6A: rm_push(rm_sx(rm_f8(), 1), os); return;
    case 0x69: case 0x6B: {
        e = rm_modrm(); int64_t x = (int32_t)rm_sx(rm_eard(&e, os), os);
        int64_t y = op == 0x6B ? (int32_t)rm_sx(rm_f8(), 1) : (int32_t)rm_sx(rm_fimm(os), os);
        int64_t p = x * y; rm_setr(e.reg, (uint32_t)p, os);
        rm.fl &= ~(RM_CF | RM_OF); if (p != (int64_t)(int32_t)rm_sx((uint32_t)p, os)) rm.fl |= RM_CF | RM_OF; return; }
    case 0x6C: case 0x6D: case 0x6E: case 0x6F: rm_string(op & 0xFE, op & 1 ? os : 1); return;
    case 0x80: case 0x81: case 0x82: case 0x83: {
        int sz = op & 1 ? os : 1; e = rm_modrm(); a = rm_eard(&e, sz);
        b = op == 0x83 ? rm_sx(rm_f8(), 1) : rm_fimm(sz);
        r = rm_alu(e.reg, a, b, sz); if (e.reg != 7) rm_eawr(&e, r, sz); return; }
    case 0x84: case 0x85: { int sz = op & 1 ? os : 1; e = rm_modrm(); rm_alu(4, rm_eard(&e, sz), rm_getr(e.reg, sz), sz); return; }
    case 0x86: case 0x87: {
            int sz = op & 1 ? os : 1;
            e = rm_modrm();
            a = rm_eard(&e, sz);
            rm_eawr(&e, rm_getr(e.reg, sz), sz);
            rm_setr(e.reg, a, sz);
            return;
        }
    case 0x88: case 0x89: { int sz = op & 1 ? os : 1; e = rm_modrm(); rm_eawr(&e, rm_getr(e.reg, sz), sz); return; }
    case 0x8A: case 0x8B: { int sz = op & 1 ? os : 1; e = rm_modrm(); rm_setr(e.reg, rm_eard(&e, sz), sz); return; }
    case 0x8C: e = rm_modrm(); rm_eawr(&e, rm.s[e.reg % 6], e.mod == 3 ? os : 2); return;
    case 0x8E: e = rm_modrm(); rm.s[e.reg % 6] = (uint16_t)rm_eard(&e, 2); return;
    case 0x8D: {                                                   /* LEA: the offset, without the segment */
        int save = rp.seg; rp.seg = RM_ES; uint16_t es = rm.s[RM_ES]; rm.s[RM_ES] = 0;
        e = rm_modrm(); rm.s[RM_ES] = es; rp.seg = save;
        rm_setr(e.reg, e.a, os); return; }
    case 0x8F: { uint32_t v = rm_pop(os); e = rm_modrm(); rm_eawr(&e, v, os); return; }
    case 0x90: return;
    case 0x98: if (os == 2) rm_setr(0, rm_sx(rm.r[0], 1), 2); else rm.r[0] = rm_sx(rm.r[0], 2); return;
    case 0x99: if (os == 2) rm_setr(RM_EDX, (rm.r[0] & 0x8000) ? 0xFFFF : 0, 2);
        else rm.r[RM_EDX] = (rm.r[0] & 0x80000000u) ? 0xFFFFFFFFu : 0;
        return;
    case 0x9A: {
            uint32_t off = rm_fimm(os), seg = rm_f16();
            rm_push(rm.s[RM_CS], os);
            rm_push(rm.ip, os);
            rm.s[RM_CS] = (uint16_t)seg;
            rm.ip = (uint16_t)off;
            return;
        }
    case 0x9B: return;
    case 0x9C: rm_push(os == 2 ? (rm.fl & 0xFFFF) : (rm.fl & 0x00FCFFFF), os); return;
    case 0x9D: rm_setfl(rm_pop(os), os); return;
    case 0x9E: rm.fl = (rm.fl & ~0xD5u) | ((rm.r[0] >> 8) & 0xD5) | 2; return;
    case 0x9F: rm_setr(4, (rm.fl & 0xD7) | 2, 1); return;
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
        int sz = op & 1 ? os : 1; uint32_t off = rp.as == 2 ? rm_f16() : rm_f32(); uint32_t ad = rm_sb(rp.seg >= 0 ? rp.seg : RM_DS) + off;
        if (op < 0xA2) rm_setr(0, rm_rd(ad, sz), sz); else rm_wr(ad, rm_getr(0, sz), sz); return; }
    case 0xA4: case 0xA5: case 0xA6: case 0xA7: case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
        rm_string(op & 0xFE, op & 1 ? os : 1); return;
    case 0xA8: rm_alu(4, rm.r[0], rm_f8(), 1); return;
    case 0xA9: rm_alu(4, rm.r[0], rm_fimm(os), os); return;
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        int sz = op & 1 ? os : 1; e = rm_modrm(); a = rm_eard(&e, sz);
        uint32_t n = op <= 0xC1 ? rm_f8() : op <= 0xD1 ? 1 : rm.r[RM_ECX] & 0xFF;
        rm_eawr(&e, rm_shift(e.reg, a, n, sz), sz); return; }
    case 0xC2: {
            uint32_t n = rm_f16();
            rm.ip = (uint16_t)rm_pop(os);
            rm.r[RM_ESP] = (rm.r[RM_ESP] & ~0xFFFFu) | (uint16_t)(rm.r[RM_ESP] + n);
            return;
        }
    case 0xC3: rm.ip = (uint16_t)rm_pop(os); return;
    case 0xC4: case 0xC5: {
            e = rm_modrm();
            uint32_t off = rm_rd(e.a, os), seg = rm_rd16(e.a + os);
            rm_setr(e.reg, off, os);
            rm.s[op == 0xC4 ? RM_ES : RM_DS] = (uint16_t)seg;
            return;
        }
    case 0xC6: case 0xC7: { int sz = op & 1 ? os : 1; e = rm_modrm(); rm_eawr(&e, rm_fimm(sz), sz); return; }
    case 0xC8: {                                                   /* ENTER */
        uint32_t n = rm_f16(), lvl = rm_f8() & 31; rm_push(rm_getr(RM_EBP, os), os); uint32_t fp = rm_getr(RM_ESP, os);
        for (uint32_t i = 1; i < lvl; i++) {
            rm_setr(RM_EBP, rm_getr(RM_EBP, os) - os, os);
            rm_push(rm_rd(rm_sb(RM_SS) + (uint16_t)rm.r[RM_EBP], os), os);
        }
        if (lvl) rm_push(fp, os);
        rm_setr(RM_EBP, fp, os); rm.r[RM_ESP] = (rm.r[RM_ESP] & ~0xFFFFu) | (uint16_t)(rm.r[RM_ESP] - n); return; }
    case 0xC9: rm.r[RM_ESP] = (rm.r[RM_ESP] & ~0xFFFFu) | (rm.r[RM_EBP] & 0xFFFF); rm_setr(RM_EBP, rm_pop(os), os); return;
    case 0xCA: {
            uint32_t n = rm_f16();
            rm.ip = (uint16_t)rm_pop(os);
            rm.s[RM_CS] = (uint16_t)rm_pop(os);
            rm.r[RM_ESP] = (rm.r[RM_ESP] & ~0xFFFFu) | (uint16_t)(rm.r[RM_ESP] + n);
            return;
        }
    case 0xCB: rm.ip = (uint16_t)rm_pop(os); rm.s[RM_CS] = (uint16_t)rm_pop(os); return;
    case 0xCC: rm_intr(3); return;
    case 0xCD: rm_intr(rm_f8()); return;
    case 0xCE: if (rm.fl & RM_OF) rm_intr(4); return;
    case 0xCF: rm.ip = (uint16_t)rm_pop(os); rm.s[RM_CS] = (uint16_t)rm_pop(os); rm_setfl(rm_pop(os), os); return;
    case 0xD4: {
            uint32_t base = rm_f8();
            if (!base) {
                rm.ip = start_ip;
                rm_intr(0);
                return;
            }
            uint32_t al = rm.r[0] & 0xFF;
            rm_setr(0, ((al / base) << 8) | (al % base), 2);
            rm_szp(al % base, 1);
            return;
        }
    case 0xD5: {
            uint32_t base = rm_f8();
            uint32_t al = ((rm.r[0] & 0xFF) + ((rm.r[0] >> 8) & 0xFF) * base) & 0xFF;
            rm_setr(0, al, 2);
            rm_szp(al, 1);
            return;
        }
    case 0xD6: rm_setr(0, rm.fl & RM_CF ? 0xFF : 0, 1); return;
    case 0xD7: {
            uint32_t off = rp.as == 2 ? (uint16_t)(rm.r[RM_EBX] + (rm.r[0] & 0xFF)) : rm.r[RM_EBX] + (rm.r[0] & 0xFF);
            rm_setr(0, rm_rd8(rm_sb(rp.seg >= 0 ? rp.seg : RM_DS) + off), 1);
            return;
        }
    case 0xE0: case 0xE1: case 0xE2: {
        int8_t d = (int8_t)rm_f8(); rm_count_dec(); int z = !!(rm.fl & RM_ZF);
        if (rm_count() && (op == 0xE2 || (op == 0xE1 && z) || (op == 0xE0 && !z))) rm.ip += d;
        return; }
    case 0xE3: { int8_t d = (int8_t)rm_f8(); if (!rm_count()) rm.ip += d; return; }
    case 0xE4: rm_f8(); rm_setr(0, 0xFF, 1); return;
    case 0xE5: rm_f8(); rm_setr(0, 0xFFFFFFFFu, os); return;
    case 0xE6: case 0xE7: rm_f8(); return;
    case 0xEC: rm_setr(0, 0xFF, 1); return;
    case 0xED: rm_setr(0, 0xFFFFFFFFu, os); return;
    case 0xEE: case 0xEF: return;
    case 0xE8: { uint32_t d = rm_fimm(os); rm_push(rm.ip, os); rm.ip = (uint16_t)(rm.ip + d); return; }
    case 0xE9: { uint32_t d = rm_fimm(os); rm.ip = (uint16_t)(rm.ip + d); return; }
    case 0xEA: { uint32_t off = rm_fimm(os), seg = rm_f16(); rm.s[RM_CS] = (uint16_t)seg; rm.ip = (uint16_t)off; return; }
    case 0xEB: { int8_t d = (int8_t)rm_f8(); rm.ip += d; return; }
    case 0xF4: rm_hlt_at = rm_sb(RM_CS) + start_ip; return;
    case 0xF5: rm.fl ^= RM_CF; return;
    case 0xF6: case 0xF7: {
        int sz = op & 1 ? os : 1; e = rm_modrm(); a = rm_eard(&e, sz); uint32_t m = rm_mask(sz);
        switch (e.reg) {
        case 0: case 1: rm_alu(4, a, rm_fimm(sz), sz); return;
        case 2: rm_eawr(&e, ~a, sz); return;
        case 3: r = rm_alu(5, 0, a, sz); rm_eawr(&e, r, sz); if (a & m) rm.fl |= RM_CF; else rm.fl &= ~RM_CF; return;
        case 4: case 5: {
            uint64_t p; int over;
            if (e.reg == 4) { p = (uint64_t)rm_getr(0, sz) * a; over = (p >> (sz * 8)) != 0; }
            else {
                int64_t s = (int64_t)(int32_t)rm_sx(rm_getr(0, sz), sz) * (int32_t)rm_sx(a, sz);
                p = (uint64_t)s;
                over = s != (int64_t)(int32_t)rm_sx((uint32_t)s, sz);
            }
            if (sz == 1) rm_setr(0, (uint32_t)p, 2);
            else { rm_setr(0, (uint32_t)p, sz); rm_setr(RM_EDX, (uint32_t)(p >> (sz * 8)), sz); }
            rm.fl &= ~(RM_CF | RM_OF); if (over) rm.fl |= RM_CF | RM_OF; return; }
        default: {
            uint64_t num = sz == 1 ? rm.r[0] & 0xFFFF : sz == 2 ? ((rm.r[RM_EDX] & 0xFFFF) << 16) | (rm.r[0] & 0xFFFF) : ((uint64_t)rm.r[RM_EDX] << 32) | rm.r[0];
            if (!(a & m)) { rm.ip = start_ip; rm_intr(0); return; }
            uint64_t q, rem;
            if (e.reg == 6) { q = num / (a & m); rem = num % (a & m); if (q > m) { rm.ip = start_ip; rm_intr(0); return; } }
            else {
                int bits = sz * 8; int64_t sn = bits == 32 ? (int64_t)num : (int64_t)((num << (64 - 2 * bits))) >> (64 - 2 * bits);
                int64_t sd = (int32_t)rm_sx(a, sz); int64_t sq = sn / sd, sr = sn % sd;
                int64_t lim = (int64_t)1 << (bits - 1); if (sq >= lim || sq < -lim) { rm.ip = start_ip; rm_intr(0); return; }
                q = (uint64_t)sq; rem = (uint64_t)sr;
            }
            if (sz == 1) rm_setr(0, (uint32_t)((q & 0xFF) | (rem & 0xFF) << 8), 2);
            else { rm_setr(0, (uint32_t)q, sz); rm_setr(RM_EDX, (uint32_t)rem, sz); }
            return; }
        } }
    case 0xF8: rm.fl &= ~RM_CF; return; case 0xF9: rm.fl |= RM_CF; return;
    case 0xFA: rm.fl &= ~RM_IF; return; case 0xFB: rm.fl |= RM_IF; return;
    case 0xFC: rm.fl &= ~RM_DF; return; case 0xFD: rm.fl |= RM_DF; return;
    case 0xFE: case 0xFF: {
        int sz = op & 1 ? os : 1; e = rm_modrm();
        switch (e.reg) {
        case 0: rm_eawr(&e, rm_incdec(rm_eard(&e, sz), 0, sz), sz); return;
        case 1: rm_eawr(&e, rm_incdec(rm_eard(&e, sz), 1, sz), sz); return;
        case 2: { uint32_t t = rm_eard(&e, os); rm_push(rm.ip, os); rm.ip = (uint16_t)t; return; }
        case 3: {
                uint32_t off = rm_rd(e.a, os), seg = rm_rd16(e.a + os);
                rm_push(rm.s[RM_CS], os);
                rm_push(rm.ip, os);
                rm.s[RM_CS] = (uint16_t)seg;
                rm.ip = (uint16_t)off;
                return;
            }
        case 4: rm.ip = (uint16_t)rm_eard(&e, os); return;
        case 5: rm.ip = (uint16_t)rm_rd(e.a, os); rm.s[RM_CS] = (uint16_t)rm_rd16(e.a + os); return;
        case 6: rm_push(rm_eard(&e, os), os); return;
        }
        break; }
    case 0x0F: {
        uint32_t o2 = rm_f8();
        if (o2 >= 0x80 && o2 <= 0x8F) { uint32_t d = rm_fimm(os); if (rm_cc(o2 & 15)) rm.ip = (uint16_t)(rm.ip + d); return; }
        if (o2 >= 0x90 && o2 <= 0x9F) { e = rm_modrm(); rm_eawr(&e, rm_cc(o2 & 15), 1); return; }
        switch (o2) {
        case 0x00: e = rm_modrm(); if (e.reg < 2) rm_eawr(&e, 0, 2); return;       /* SLDT/STR */
        case 0x01: e = rm_modrm();
            if (e.reg == 4) rm_eawr(&e, 0xFFF0 | 0x10, 2);
            else if (e.reg < 2 && e.mod != 3) {
                rm_wr16(e.a, 0x3FF);
                rm_wr32(e.a + 2, 0);
            }
            return;   /* SMSW: real mode */
        case 0x06: case 0x08: case 0x09: return;
        case 0x20: { e = rm_modrm(); rm.r[e.rm] = 0x10; return; }                   /* MOV r32, CR0 */
        case 0x22: { e = rm_modrm(); if (rm.r[e.rm] & 1) rm_fault = 1; return; }   /* no protected mode */
        case 0x31: { uint64_t t = GetTickCount64() * 100000ull; rm.r[0] = (uint32_t)t; rm.r[RM_EDX] = (uint32_t)(t >> 32); return; }
        case 0xA0: rm_push(rm.s[RM_FS], os); return; case 0xA1: rm.s[RM_FS] = (uint16_t)rm_pop(os); return;
        case 0xA8: rm_push(rm.s[RM_GS], os); return; case 0xA9: rm.s[RM_GS] = (uint16_t)rm_pop(os); return;
        case 0xA3: case 0xAB: case 0xB3: case 0xBB: case 0xBA: {
            e = rm_modrm(); int kind; int32_t bit;
            if (o2 == 0xBA) { kind = e.reg - 4; bit = rm_f8() & (os * 8 - 1); }
            else { kind = o2 == 0xA3 ? 0 : o2 == 0xAB ? 1 : o2 == 0xB3 ? 2 : 3; bit = (int32_t)rm_sx(rm_getr(e.reg, os), os);
                   if (e.mod != 3) { e.a += (uint32_t)((bit >> (os == 2 ? 4 : 5)) * os); } bit &= os * 8 - 1; }
            if (kind < 0) return;
            uint32_t v = rm_eard(&e, os), msk = 1u << bit;
            if (v & msk) rm.fl |= RM_CF; else rm.fl &= ~RM_CF;
            if (kind == 1) rm_eawr(&e, v | msk, os);
            else if (kind == 2) rm_eawr(&e, v & ~msk, os);
            else if (kind == 3) rm_eawr(&e, v ^ msk, os);
            return; }
        case 0xA4: case 0xA5: case 0xAC: case 0xAD: {                             /* SHLD / SHRD */
            e = rm_modrm(); uint32_t n = (o2 & 1 ? rm.r[RM_ECX] : rm_f8()) & 31; if (!n) return;
            uint32_t d = rm_eard(&e, os), s = rm_getr(e.reg, os), bits = os * 8; uint64_t w;
            if (o2 < 0xAC) {
                w = ((uint64_t)d << bits | s) << n;
                r = (uint32_t)(w >> bits) & rm_mask(os);
                if ((d >> (bits - n)) & 1) rm.fl |= RM_CF;
                else rm.fl &= ~RM_CF;
            }
            else {
                w = ((uint64_t)s << bits | d) >> n;
                r = (uint32_t)w & rm_mask(os);
                if ((d >> (n - 1)) & 1) rm.fl |= RM_CF;
                else rm.fl &= ~RM_CF;
            }
            rm_szp(r, os); rm_eawr(&e, r, os); return; }
        case 0xAF: { e = rm_modrm(); int64_t p = (int64_t)(int32_t)rm_sx(rm_getr(e.reg, os), os) * (int32_t)rm_sx(rm_eard(&e, os), os);
            rm_setr(e.reg, (uint32_t)p, os);
            rm.fl &= ~(RM_CF | RM_OF);
            if (p != (int64_t)(int32_t)rm_sx((uint32_t)p, os)) rm.fl |= RM_CF | RM_OF;
            return;
            }
        case 0xB2: case 0xB4: case 0xB5: { e = rm_modrm(); uint32_t off = rm_rd(e.a, os), seg = rm_rd16(e.a + os); rm_setr(e.reg, off, os);
            rm.s[o2 == 0xB2 ? RM_SS : o2 == 0xB4 ? RM_FS : RM_GS] = (uint16_t)seg; return; }
        case 0xB6: e = rm_modrm(); rm_setr(e.reg, rm_eard(&e, 1), os); return;
        case 0xB7: e = rm_modrm(); rm_setr(e.reg, rm_eard(&e, 2), os); return;
        case 0xBE: e = rm_modrm(); rm_setr(e.reg, rm_sx(rm_eard(&e, 1), 1), os); return;
        case 0xBF: e = rm_modrm(); rm_setr(e.reg, rm_sx(rm_eard(&e, 2), 2), os); return;
        case 0xBC: case 0xBD: { e = rm_modrm(); uint32_t v = rm_eard(&e, os);
            if (!v) { rm.fl |= RM_ZF; return; } rm.fl &= ~RM_ZF;
            int i; if (o2 == 0xBC) { for (i = 0; !(v >> i & 1); i++); } else { for (i = os * 8 - 1; !(v >> i & 1); i--); }
            rm_setr(e.reg, (uint32_t)i, os); return; }
        }
        lg("dosrun: instruction 0F %02x not handled at %04x:%04x\n", o2, rm.s[RM_CS], start_ip); rm_fault = 1; return; }
    }
    lg("dosrun: instruction %02x not handled at %04x:%04x\n", op, rm.s[RM_CS], start_ip); rm_fault = 1;
}

/* dr_r <-> the interpreter (dosrun's register file is the WHP layout) */
void rm_from_dr(void) {
    static const int map[8] = { R_AX, R_CX, R_DX, R_BX, R_SP, R_BP, R_SI, R_DI };
    for (int i = 0; i < 8; i++) rm.r[i] = (uint32_t)dr_r[map[i]].Reg64;
    rm.ip = (uint16_t)dr_r[R_IP].Reg64; rm.fl = (uint32_t)dr_r[R_FL].Reg64 | 2;
    rm.s[RM_CS] = SEG(R_CS); rm.s[RM_DS] = SEG(R_DS); rm.s[RM_ES] = SEG(R_ES); rm.s[RM_SS] = SEG(R_SS);
}
void rm_to_dr(void) {
    static const int map[8] = { R_AX, R_CX, R_DX, R_BX, R_SP, R_BP, R_SI, R_DI };
    for (int i = 0; i < 8; i++) dr_r[map[i]].Reg64 = rm.r[i];
    dr_r[R_IP].Reg64 = rm.ip; dr_r[R_FL].Reg64 = rm.fl;
    dr_setseg(R_CS, rm.s[RM_CS]); dr_setseg(R_DS, rm.s[RM_DS]); dr_setseg(R_ES, rm.s[RM_ES]); dr_setseg(R_SS, rm.s[RM_SS]);
}

/* Run until a HLT (returns its linear address and leaves IP after it), an instruction it cannot
 * run (-1) or dr_done (-2). */
long rm_run(void) {
    rm_fault = 0;
    for (uint32_t n = 0;; n++) {
        if (!(n & 0xFFFFF) && dr_done) return -2;
        rm_hlt_at = 0xFFFFFFFFu;
        rm_exec();
        if (rm_fault) return -1;
        if (rm_hlt_at != 0xFFFFFFFFu) return (long)rm_hlt_at;
    }
}
uint16_t rm_cs(void) { return rm.s[RM_CS]; }
uint16_t rm_ip(void) { return rm.ip; }
