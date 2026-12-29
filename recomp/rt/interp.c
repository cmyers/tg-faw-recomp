/*
 * A small x86-32 interpreter for code that exists only at run time. The HMI mixer driver (tr8st
 * and its relatives) assembles its mixing loop from code fragments chosen for the channel setup,
 * so no static translation of it exists. Everything reached from such an entry is interpreted
 * (including fragments of the driver's own code) until it returns; CALLs into recompiled
 * functions run those natively. Integer instructions only (the mixers use no FPU).
 * Same CPU state, lazy flags and memory as the recompiled code.
 */
#include "rtint.h"
#include "interp.h"
#define DEC_BYTE_OK(a) 1
#define DEC_BYTE(a) M[(uint32_t)(a)]
#include "../x86dec.h"

static long interp_insns;
static uint32_t ir_get(int r, int sz) {
    if (sz == 32) return R.r[r];
    if (sz == 16) return R.r[r] & 0xFFFF;
    return r < 4 ? R.r[r] & 0xFF : (R.r[r - 4] >> 8) & 0xFF;
}
static void ir_set(int r, int sz, uint32_t v) {
    if (sz == 32) R.r[r] = v;
    else if (sz == 16) R.r[r] = (R.r[r] & 0xFFFF0000u) | (v & 0xFFFF);
    else if (r < 4) R.r[r] = (R.r[r] & 0xFFFFFF00u) | (v & 0xFF);
    else R.r[r - 4] = (R.r[r - 4] & 0xFFFF00FFu) | ((v & 0xFF) << 8);
}
static uint32_t ir_mask(int sz) { return sz == 8 ? 0xFFu : sz == 16 ? 0xFFFFu : 0xFFFFFFFFu; }
static int ir_szi(int sz) { return sz == 8 ? 0 : sz == 16 ? 1 : 2; }
static uint32_t ir_ea(const insn_t *d) {
    uint32_t a;
    if (d->adsz == 16) {
        static const int b1[8] = { EBX, EBX, EBP, EBP, ESI, EDI, EBP, EBX }, b2[8] = { ESI, EDI, ESI, EDI, -1, -1, -1, -1 };
        if (d->base == -2) a = (uint32_t)d->disp & 0xFFFF;
        else { int k = d->base - 100; a = (R.r[b1[k]] + (b2[k] >= 0 ? R.r[b2[k]] : 0) + (uint32_t)d->disp) & 0xFFFF; }
    } else {
        a = (uint32_t)d->disp;
        if (d->base >= 0) a += R.r[d->base];
        if (d->index >= 0) a += R.r[d->index] * d->scale;
    }
    int s = d->seg >= 0 ? d->seg : (d->base == ESP || d->base == EBP) ? 2 : 3;
    return a + R.sbase[s];
}
static uint32_t ir_rd(uint32_t a, int sz) { return sz == 8 ? RD8(a) : sz == 16 ? RD16(a) : RD32(a); }
static void ir_wr(uint32_t a, int sz, uint32_t v) { if (sz == 8) WR8(a, v); else if (sz == 16) WR16(a, v); else WR32(a, v); }
static uint32_t ir_rm(const insn_t *d, int sz) { return d->mem ? ir_rd(ir_ea(d), sz) : ir_get(d->rm, sz); }
static void ir_wrm(const insn_t *d, int sz, uint32_t v) { if (d->mem) ir_wr(ir_ea(d), sz, v); else ir_set(d->rm, sz, v); }
static void ir_flags(int k, int sz, uint32_t a, uint32_t b, uint32_t r) { R.fop = FOP(k, ir_szi(sz)); R.fa = a; R.fb = b; R.fr = r; }
static uint32_t ir_alu(int kind, int sz, uint32_t a, uint32_t b) {
    uint32_t m = ir_mask(sz), c, r;
    a &= m; b &= m;
    switch (kind) {
    case 0: r = (a + b) & m; ir_flags(K_ADD, sz, a, b, r); return r;
    case 1: r = a | b; ir_flags(K_LOGIC, sz, 0, 0, r); return r;
    case 2: c = (uint32_t)f_cf(R.fop, R.fa, R.fb, R.fr, R.fc); r = (a + b + c) & m; ir_flags(K_ADC, sz, a, b, r); R.fc = c; return r;
    case 3: c = (uint32_t)f_cf(R.fop, R.fa, R.fb, R.fr, R.fc); r = (a - b - c) & m; ir_flags(K_SBB, sz, a, b, r); R.fc = c; return r;
    case 4: r = a & b; ir_flags(K_LOGIC, sz, 0, 0, r); return r;
    case 6: r = a ^ b; ir_flags(K_LOGIC, sz, 0, 0, r); return r;
    default: r = (a - b) & m; ir_flags(K_SUB, sz, a, b, r); return r;   /* 5 sub, 7 cmp */
    }
}
static uint32_t ir_shift(int k, int sz, uint32_t a, uint32_t n) {
    uint32_t m = ir_mask(sz), bits = sz; n &= 31; a &= m;
    if (!n) return a;
    uint32_t r, cf, of, fl;
    switch (k) {
    case 4: case 6: r = (uint32_t)((uint64_t)a << n) & m; ir_flags(K_SHL, sz, a, n, r); return r;
    case 5: r = (uint32_t)((uint64_t)a >> n); ir_flags(K_SHR, sz, a, n, r); return r;
    case 7: r = (uint32_t)(f_sext(a, ir_szi(sz)) >> (n > bits - 1 ? bits - 1 : n)) & m; ir_flags(K_SAR, sz, a, n, r); return r;
    case 0: { uint32_t s = n % bits; r = s ? ((a << s) | (a >> (bits - s))) & m : a; cf = r & 1; of = ((r >> (bits - 1)) & 1) ^ cf; break; }
    case 1: {
            uint32_t s = n % bits;
            r = s ? ((a >> s) | (a << (bits - s))) & m : a;
            cf = (r >> (bits - 1)) & 1;
            of = ((r >> (bits - 1)) ^ (r >> (bits - 2))) & 1;
            break;
        }
    default: {   /* RCL / RCR */
        uint32_t c = (uint32_t)f_cf(R.fop, R.fa, R.fb, R.fr, R.fc); r = a;
        for (uint32_t i = 0; i < n % (bits + 1); i++) {
            if (k == 2) { uint32_t o = (r >> (bits - 1)) & 1; r = ((r << 1) | c) & m; c = o; }
            else { uint32_t o = r & 1; r = (r >> 1) | (c << (bits - 1)); c = o; }
        }
        cf = c; of = k == 2 ? (((r >> (bits - 1)) & 1) ^ c) : (((r >> (bits - 1)) ^ (r >> (bits - 2))) & 1); break; }
    }
    fl = (get_flags() & ~0x801u) | cf | of << 11; set_flags(fl);
    return r;
}
static uint32_t interp_start;
static uint32_t interp_run(uint32_t pc);
static uint32_t interp_fn(void) { return interp_run(interp_start); }
gfn interp_entry(uint32_t a) { interp_start = a; return interp_fn; }
/* a call from interpreted code: like the CALL macro of the recompiled code */
static int ir_call(uint32_t target_lin, uint32_t ret_off, uint32_t *out) {
    push32(ret_off);
    rt_shadow[rt_shsp++ & 4095] = ret_off;
    uint32_t r = rt_lookup(target_lin)();
    rt_shsp--;
    if (r != ret_off) { r = rt_continue(r, ret_off); if (r != ret_off) { *out = r; return 0; } }
    return 1;
}
static uint32_t interp_run(uint32_t pc) {
    for (;;) {
        insn_t d; uint32_t csb = R.sbase[1];
        if (!decode(pc, &d)) die("interpreter: undecodable instruction at %#x (offset %#x)\n", pc, pc - csb);
        interp_insns++;
        int op = d.op, os = d.opsz, sz;
        uint32_t next = d.next, nextoff = next - csb, a, b, r, ad;
        if (op < 0x40 && (op & 7) < 6) {
            int kind = op >> 3, form = op & 7;
            if (form >= 4) { sz = form == 4 ? 8 : os; r = ir_alu(kind, sz, ir_get(EAX, sz), d.imm); if (kind != 7) ir_set(EAX, sz, r); }
            else { sz = (form & 1) ? os : 8;
                if (form < 2) { r = ir_alu(kind, sz, ir_rm(&d, sz), ir_get(d.reg, sz)); if (kind != 7) ir_wrm(&d, sz, r); }
                else { r = ir_alu(kind, sz, ir_get(d.reg, sz), ir_rm(&d, sz)); if (kind != 7) ir_set(d.reg, sz, r); } }
            pc = next; continue;
        }
        if (op >= 0x40 && op <= 0x4F) { a = ir_get(op & 7, os); R.fc = (uint32_t)f_cf(R.fop, R.fa, R.fb, R.fr, R.fc);
            r = (op < 0x48 ? a + 1 : a - 1) & ir_mask(os);
            ir_flags(op < 0x48 ? K_INC : K_DEC, os, a & ir_mask(os), 0, r);
            ir_set(op & 7, os, r);
            pc = next;
            continue;
            }
        if (op >= 0x50 && op <= 0x57) {
            if (os == 16) {
                R.r[ESP] -= 2;
                WR16(R.r[ESP], ir_get(op & 7, 16));
            } else push32(R.r[op & 7]);
            pc = next;
            continue;
        }
        if (op >= 0x58 && op <= 0x5F) {
            if (os == 16) {
                a = RD16(R.r[ESP]);
                R.r[ESP] += 2;
                ir_set(op & 7, 16, a);
            } else {
                a = pop32();
                R.r[op & 7] = a;
            }
            pc = next;
            continue;
        }
        if ((op >= 0x70 && op <= 0x7F) || (op >= 0x180 && op <= 0x18F)) {
            pc = cc_eval(R.fop, R.fa, R.fb, R.fr, R.fc, op & 15) ? d.target : next;
            if (--R.poll <= 0) rt_poll();
            continue;
        }
        if (op >= 0xB0 && op <= 0xB7) { ir_set(op & 7, 8, d.imm); pc = next; continue; }
        if (op >= 0xB8 && op <= 0xBF) { ir_set(op & 7, os, d.imm); pc = next; continue; }
        if (op >= 0x190 && op <= 0x19F) { ir_wrm(&d, 8, (uint32_t)cc_eval(R.fop, R.fa, R.fb, R.fr, R.fc, op & 15)); pc = next; continue; }
        if (op >= 0x91 && op <= 0x97) {
            a = ir_get(EAX, os);
            ir_set(EAX, os, ir_get(op & 7, os));
            ir_set(op & 7, os, a);
            pc = next;
            continue;
        }
        switch (op) {
        case 0x06: case 0x0E: case 0x16: case 0x1E: case 0x1A0: case 0x1A8: {
            int s = op == 0x06 ? 0 : op == 0x0E ? 1 : op == 0x16 ? 2 : op == 0x1E ? 3 : op == 0x1A0 ? 4 : 5;
            if (os == 16) { R.r[ESP] -= 2; WR16(R.r[ESP], R.sel[s]); } else push32(R.sel[s]); break; }
        case 0x07: case 0x17: case 0x1F: case 0x1A1: case 0x1A9: {
            int s = op == 0x07 ? 0 : op == 0x17 ? 2 : op == 0x1F ? 3 : op == 0x1A1 ? 4 : 5;
            a = RD16(R.r[ESP]); R.r[ESP] += os == 16 ? 2 : 4; rt_load_seg(s, a); break; }
        case 0x60: if (os == 16) { a = R.r[ESP]; for (int i = 0; i < 8; i++) { R.r[ESP] -= 2; WR16(R.r[ESP], i == ESP ? a : R.r[i]); } }
                   else { a = R.r[ESP]; for (int i = 0; i < 8; i++) push32(i == ESP ? a : R.r[i]); } break;
        case 0x61: if (os == 16) { for (int i = 7; i >= 0; i--) { b = RD16(R.r[ESP]); R.r[ESP] += 2; if (i != ESP) ir_set(i, 16, b); } }
                   else { for (int i = 7; i >= 0; i--) { b = pop32(); if (i != ESP) R.r[i] = b; } } break;
        case 0x68: if (os == 16) { R.r[ESP] -= 2; WR16(R.r[ESP], d.imm); } else push32(d.imm); break;
        case 0x6A: if (os == 16) { R.r[ESP] -= 2; WR16(R.r[ESP], SX8(d.imm)); } else push32(SX8(d.imm)); break;
        case 0x69: case 0x6B: case 0x1AF: {
            a = op == 0x1AF ? ir_get(d.reg, os) : ir_rm(&d, os);
            b = op == 0x69 ? d.imm : op == 0x6B ? SX8(d.imm) : ir_rm(&d, os);
            if (os == 32) { int64_t p = (int64_t)(int32_t)a * (int32_t)b; r = (uint32_t)p; R.fc = p != (int32_t)r; }
            else { int32_t p = (int32_t)(int16_t)a * (int16_t)b; r = (uint32_t)p & 0xFFFF; R.fc = p != (int16_t)r; }
            R.fop = FOP(K_MUL, ir_szi(os)); R.fr = r; ir_set(d.reg, os, r); break; }
        case 0x80: case 0x81: case 0x82: case 0x83:
            sz = (op == 0x81 || op == 0x83) ? os : 8; b = op == 0x83 ? SX8(d.imm) : d.imm;
            r = ir_alu(d.reg, sz, ir_rm(&d, sz), b); if (d.reg != 7) ir_wrm(&d, sz, r); break;
        case 0x84: case 0x85: sz = op == 0x84 ? 8 : os; ir_flags(K_LOGIC, sz, 0, 0, ir_rm(&d, sz) & ir_get(d.reg, sz)); break;
        case 0x86: case 0x87: sz = op == 0x86 ? 8 : os;
            a = ir_rm(&d, sz);
            b = ir_get(d.reg, sz);
            ir_wrm(&d, sz, b);
            ir_set(d.reg, sz, a);
            break;
        case 0x88: case 0x89: sz = op == 0x88 ? 8 : os; ir_wrm(&d, sz, ir_get(d.reg, sz)); break;
        case 0x8A: case 0x8B: sz = op == 0x8A ? 8 : os; ir_set(d.reg, sz, ir_rm(&d, sz)); break;
        case 0x8C: if (d.mem) WR16(ir_ea(&d), R.sel[d.reg]); else ir_set(d.rm, os, R.sel[d.reg]); break;
        case 0x8D: { int s = d.seg; insn_t t = d; t.seg = 0; uint32_t e = ir_ea(&t) - R.sbase[0]; (void)s; ir_set(d.reg, os, e); break; }
        case 0x8E: rt_load_seg(d.reg, ir_rm(&d, 16)); break;
        case 0xC4: case 0xC5: case 0x1B2: case 0x1B4: case 0x1B5: {   /* les lds lss lfs lgs */
            int s = op == 0xC4 ? 0 : op == 0xC5 ? 3 : op == 0x1B2 ? 2 : op == 0x1B4 ? 4 : 5;
            ad = ir_ea(&d); a = RD32(ad); b = RD16(ad + 4); R.r[d.reg] = a; rt_load_seg(s, b); break; }
        case 0x8F: a = pop32(); ir_wrm(&d, os, a); break;
        case 0x90: case 0x9B: break;
        case 0x98: if (os == 32) R.r[EAX] = SX16(R.r[EAX]); else ir_set(EAX, 16, SX8(R.r[EAX])); break;
        case 0x99: if (os == 32) R.r[EDX] = (int32_t)R.r[EAX] < 0 ? 0xFFFFFFFFu : 0;
            else ir_set(EDX, 16, (R.r[EAX] & 0x8000) ? 0xFFFF : 0);
            break;
        case 0x9C: push32(get_flags() | (R.df ? 0x400u : 0) | (R.iflag ? 0x200u : 0)); break;
        case 0x9D: a = pop32(); set_flags(a & 0xFD5u); R.df = (a >> 10) & 1; R.iflag = (a >> 9) & 1; break;
        case 0x9E: set_flags((get_flags() & ~0xD5u) | ((R.r[EAX] >> 8) & 0xD5u)); break;
        case 0x9F: ir_set(4, 8, get_flags() & 0xD7u); break;
        case 0xA0: case 0xA1: sz = op == 0xA0 ? 8 : os; ir_set(EAX, sz, ir_rd(ir_ea(&d), sz)); break;
        case 0xA2: case 0xA3: sz = op == 0xA2 ? 8 : os; ir_wr(ir_ea(&d), sz, ir_get(EAX, sz)); break;
        case 0xA8: case 0xA9: sz = op == 0xA8 ? 8 : os; ir_flags(K_LOGIC, sz, 0, 0, ir_get(EAX, sz) & d.imm); break;
        case 0xA4: case 0xA5: case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xA6: case 0xA7: case 0xAE: case 0xAF: {
            sz = (op & 1) ? os : 8; int n = sz / 8, st = R.df ? -n : n;
            uint32_t srcb = R.sbase[d.seg >= 0 ? d.seg : 3], dstb = R.sbase[0];
            for (;;) {
                if (d.rep && !R.r[ECX]) break;
                if (op <= 0xA5) { ir_wr(dstb + R.r[EDI], sz, ir_rd(srcb + R.r[ESI], sz)); R.r[ESI] += st; R.r[EDI] += st; }
                else if (op <= 0xAB) { ir_wr(dstb + R.r[EDI], sz, ir_get(EAX, sz)); R.r[EDI] += st; }
                else if (op <= 0xAD) { ir_set(EAX, sz, ir_rd(srcb + R.r[ESI], sz)); R.r[ESI] += st; }
                else { a = op <= 0xA7 ? ir_rd(srcb + R.r[ESI], sz) : ir_get(EAX, sz); b = ir_rd(dstb + R.r[EDI], sz);
                       ir_alu(7, sz, a, b); if (op <= 0xA7) R.r[ESI] += st; R.r[EDI] += st; }
                if (!d.rep) break;
                R.r[ECX]--;
                if (op >= 0xA6 && op != 0xAA && op != 0xAB && op != 0xAC && op != 0xAD) {
                    int z = f_zf(R.fop, R.fr);
                    if ((d.rep == 0xF3 && !z) || (d.rep == 0xF2 && z)) break;
                }
            }
            break; }
        case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3:
            sz = (op & 1) ? os : 8; b = op <= 0xC1 ? d.imm : op <= 0xD1 ? 1 : R.r[ECX];
            ir_wrm(&d, sz, ir_shift(d.reg, sz, ir_rm(&d, sz), b)); break;
        case 0xC2: case 0xC3: r = pop32(); R.r[ESP] += op == 0xC2 ? d.imm : 0; return r;
        case 0xCA: case 0xCB: r = pop32(); a = pop32(); R.r[ESP] += op == 0xCA ? d.imm : 0; rt_load_seg(1, a); return r;
        case 0xCF: r = pop32(); R.r[ESP] += 4; a = pop32(); set_flags(a & 0xFD5u); R.df = (a >> 10) & 1; R.iflag = (a >> 9) & 1; return r;
        case 0xC6: case 0xC7: sz = op == 0xC6 ? 8 : os; ir_wrm(&d, sz, d.imm); break;
        case 0xC9: R.r[ESP] = R.r[EBP]; R.r[EBP] = pop32(); break;
        case 0xCD: rt_int(d.imm & 0xFF, nextoff); break;
        case 0xE0: case 0xE1: case 0xE2: R.r[ECX]--;
            if (R.r[ECX] && (op == 0xE2 || (op == 0xE1) == f_zf(R.fop, R.fr))) {
                pc = d.target;
                if (--R.poll <= 0) rt_poll();
                continue;
            }
            break;
        case 0xE3: if (!R.r[ECX]) { pc = d.target; continue; } break;
        case 0xE4: case 0xE5: ir_set(EAX, op == 0xE4 ? 8 : os, rt_in(d.imm & 0xFF, op == 0xE4 ? 1 : os / 8)); break;
        case 0xE6: case 0xE7: rt_out(d.imm & 0xFF, ir_get(EAX, op == 0xE6 ? 8 : os), op == 0xE6 ? 1 : os / 8); break;
        case 0xEC: case 0xED: ir_set(EAX, op == 0xEC ? 8 : os, rt_in(R.r[EDX] & 0xFFFF, op == 0xEC ? 1 : os / 8)); break;
        case 0xEE: case 0xEF: rt_out(R.r[EDX] & 0xFFFF, ir_get(EAX, op == 0xEE ? 8 : os), op == 0xEE ? 1 : os / 8); break;
        case 0xE8: if (!ir_call(d.target, nextoff, &r)) return r; break;
        case 0xE9: case 0xEB: pc = d.target; if (pc <= d.addr && --R.poll <= 0) rt_poll(); continue;
        case 0xF5: set_flags(get_flags() ^ 1u); break;
        case 0xF8: set_flags(get_flags() & ~1u); break;
        case 0xF9: set_flags(get_flags() | 1u); break;
        case 0xFA: R.iflag = 0; break;
        case 0xFB: R.iflag = 1; break;
        case 0xFC: R.df = 0; break;
        case 0xFD: R.df = 1; break;
        case 0xF6: case 0xF7: sz = op == 0xF6 ? 8 : os;
            switch (d.reg) {
            case 0: case 1: ir_flags(K_LOGIC, sz, 0, 0, ir_rm(&d, sz) & d.imm); break;
            case 2: ir_wrm(&d, sz, ~ir_rm(&d, sz) & ir_mask(sz)); break;
            case 3: b = ir_rm(&d, sz) & ir_mask(sz); r = (0u - b) & ir_mask(sz); ir_flags(K_SUB, sz, 0, b, r); ir_wrm(&d, sz, r); break;
            case 4: case 5: {
                b = ir_rm(&d, sz); int sg = d.reg == 5;
                if (sz == 8) {
                    r = sg ? (uint32_t)((int32_t)(int8_t)R.r[EAX] * (int8_t)b) & 0xFFFF : ((R.r[EAX] & 0xFF) * b) & 0xFFFF;
                    ir_set(EAX, 16, r);
                    R.fc = sg ? (int16_t)r != (int8_t)r : (r >> 8) != 0;
                }
                else if (sz == 16) {
                    r = sg ? (uint32_t)((int32_t)(int16_t)R.r[EAX] * (int16_t)b) : (R.r[EAX] & 0xFFFF) * b;
                    ir_set(EAX, 16, r);
                    ir_set(EDX, 16, r >> 16);
                    R.fc = sg ? (int32_t)r != (int16_t)r : (r >> 16) != 0;
                }
                else {
                    uint64_t p = sg ? (uint64_t)((int64_t)(int32_t)R.r[EAX] * (int32_t)b) : (uint64_t)R.r[EAX] * b;
                    R.r[EAX] = (uint32_t)p;
                    R.r[EDX] = (uint32_t)(p >> 32);
                    R.fc = sg ? (int64_t)p != (int32_t)p : (p >> 32) != 0;
                }
                R.fop = FOP(K_MUL, ir_szi(sz)); R.fr = R.r[EAX] & ir_mask(sz); break; }
            default: {
                b = ir_rm(&d, sz); if (!b) die("interpreter: divide by zero at %#x\n", pc);
                if (sz == 8) {
                    uint32_t n = R.r[EAX] & 0xFFFF;
                    if (d.reg == 7) {
                        int32_t q = (int16_t)n / (int8_t)b, m = (int16_t)n % (int8_t)b;
                        ir_set(0, 8, q);
                        ir_set(4, 8, m);
                    } else {
                        ir_set(0, 8, n / b);
                        ir_set(4, 8, n % b);
                    }
                }
                else if (sz == 16) {
                    uint32_t n = ((R.r[EDX] & 0xFFFF) << 16) | (R.r[EAX] & 0xFFFF);
                    if (d.reg == 7) {
                        int32_t q = (int32_t)n / (int16_t)b, m = (int32_t)n % (int16_t)b;
                        ir_set(EAX, 16, q);
                        ir_set(EDX, 16, m);
                    } else {
                        ir_set(EAX, 16, n / b);
                        ir_set(EDX, 16, n % b);
                    }
                }
                else {
                    uint64_t n = ((uint64_t)R.r[EDX] << 32) | R.r[EAX];
                    if (d.reg == 7) {
                        int64_t q = (int64_t)n / (int32_t)b, m = (int64_t)n % (int32_t)b;
                        R.r[EAX] = (uint32_t)q;
                        R.r[EDX] = (uint32_t)m;
                    } else {
                        R.r[EAX] = (uint32_t)(n / b);
                        R.r[EDX] = (uint32_t)(n % b);
                    }
                }
                break; }
            }
            break;
        case 0xFE: case 0xFF: sz = op == 0xFE ? 8 : os;
            if (d.reg < 2) { a = ir_rm(&d, sz) & ir_mask(sz); R.fc = (uint32_t)f_cf(R.fop, R.fa, R.fb, R.fr, R.fc);
                r = (d.reg ? a - 1 : a + 1) & ir_mask(sz); ir_flags(d.reg ? K_DEC : K_INC, sz, a, 0, r); ir_wrm(&d, sz, r); break; }
            if (d.reg == 2) { if (!ir_call(csb + ir_rm(&d, 32), nextoff, &r)) return r; break; }
            if (d.reg == 4) { pc = csb + ir_rm(&d, 32); continue; }
            if (d.reg == 6) { push32(ir_rm(&d, os)); break; }
            die("interpreter: far call/jump at %#x not supported\n", pc);
            break;
        case 0x1A4: case 0x1A5: case 0x1AC: case 0x1AD: {
            int left = op <= 0x1A5; uint32_t n = (op == 0x1A4 || op == 0x1AC ? d.imm : R.r[ECX]) & 31, w = os;
            a = ir_rm(&d, w); b = ir_get(d.reg, w);
            if (n) {
                r = left ? (uint32_t)(((uint64_t)a << n) | ((uint64_t)b >> (w - n))) : (uint32_t)(((uint64_t)a >> n) | ((uint64_t)b << (w - n)));
                     r &= ir_mask(w);
                     R.fc = left ? (uint32_t)(((uint64_t)a >> (w - n)) & 1) : (a >> (n - 1)) & 1;
                     R.fop = FOP(K_LOGICC, ir_szi(w));
                     R.fr = r;
                     ir_wrm(&d, w, r);
                     }
            break; }
        case 0x1B6: case 0x1B7: ir_set(d.reg, os, ir_rm(&d, op == 0x1B6 ? 8 : 16)); break;
        case 0x1BE: ir_set(d.reg, os, SX8(ir_rm(&d, 8))); break;
        case 0x1BF: ir_set(d.reg, os, SX16(ir_rm(&d, 16))); break;
        default: die("interpreter: instruction %s%02x at %#x (offset %#x) not supported\n", op >= 0x100 ? "0F " : "", op & 0xFF, pc,
                     pc - csb);
        }
        pc = next;
    }
}
