/*
 * x86-32 instruction decoder shared by the recompiler (tgrc.c) and the runtime's interpreter
 * (rt/interp.c). The includer defines DEC_BYTE_OK(a) and DEC_BYTE(a) to read code bytes.
 */
#ifndef TG_X86DEC_H
#define TG_X86DEC_H
enum { S_ES, S_CS, S_SS, S_DS, S_FS, S_GS };
typedef struct {
    uint32_t addr, next, target;
    uint16_t op;                 /* 0x00-0xFF, 0x1xx = 0F xx */
    uint8_t len, opsz, adsz, rep, lock, modrm, mod, reg, rm, mem;
    int8_t seg, base, index; uint8_t scale;
    int32_t disp; uint32_t imm, imm2;
    int8_t disp_off, imm_off;    /* offsets inside the instruction, -1 if none */
    uint8_t bad;
} insn_t;

static int has_modrm(int op) {
    if (op < 0x100) {
        if (op < 0x40) return (op & 7) < 4;
        switch (op) { case 0x62: case 0x63: case 0x69: case 0x6B: case 0xC0: case 0xC1: case 0xC4: case 0xC5: case 0xC6: case 0xC7:
            case 0xD0: case 0xD1: case 0xD2: case 0xD3: case 0xF6: case 0xF7: case 0xFE: case 0xFF: return 1; }
        if (op >= 0x80 && op <= 0x8F) return 1;
        if (op >= 0xD8 && op <= 0xDF) return 1;
        return 0;
    }
    int o = op & 0xFF;
    if (o <= 0x03) return 1;
    if (o >= 0x20 && o <= 0x23) return 1;
    if (o >= 0x40 && o <= 0x4F) return 1;
    if (o >= 0x90 && o <= 0x9F) return 1;
    switch (o) { case 0xA3: case 0xA4: case 0xA5: case 0xAB: case 0xAC: case 0xAD: case 0xAF: case 0xB0: case 0xB1: case 0xB2: case 0xB3:
        case 0xB4: case 0xB5: case 0xB6: case 0xB7: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF: case 0xC0: case 0xC1: return 1;
        }
    return 0;
}
static uint32_t nb(insn_t *d, uint32_t *p) { if (!DEC_BYTE_OK(*p)) { d->bad = 1; (*p)++; return 0; } return DEC_BYTE((*p)++); }
static uint32_t n16(insn_t *d, uint32_t *p) { uint32_t lo = nb(d, p); uint32_t hi = nb(d, p); return lo | hi << 8; }
static uint32_t n32(insn_t *d, uint32_t *p) { uint32_t lo = n16(d, p); uint32_t hi = n16(d, p); return lo | hi << 16; }
static int decode(uint32_t a, insn_t *d) {
    memset(d, 0, sizeof *d);
    d->addr = a; d->seg = -1; d->opsz = 32; d->adsz = 32; d->base = d->index = -1; d->disp_off = d->imm_off = -1;
    uint32_t p = a;
#define NB() nb(d, &p)
#define N16() n16(d, &p)
#define N32() n32(d, &p)
    for (;;) {
        if (!DEC_BYTE_OK(p)) { d->bad = 1; return 0; }
        uint8_t b = DEC_BYTE(p);
        if (b == 0x66) d->opsz = 16; else if (b == 0x67) d->adsz = 16;
        else if (b == 0xF2 || b == 0xF3) d->rep = b; else if (b == 0xF0) d->lock = 1;
        else if (b == 0x26) d->seg = S_ES; else if (b == 0x2E) d->seg = S_CS; else if (b == 0x36) d->seg = S_SS;
        else if (b == 0x3E) d->seg = S_DS; else if (b == 0x64) d->seg = S_FS; else if (b == 0x65) d->seg = S_GS;
        else break;
        p++; if (p - a > 10) { d->bad = 1; return 0; }
    }
    int op = NB(); if (op == 0x0F) op = 0x100 | NB();
    d->op = op;
    if (has_modrm(op)) {
        uint8_t m = NB(); d->modrm = m; d->mod = m >> 6; d->reg = (m >> 3) & 7; d->rm = m & 7;
        if (d->mod != 3) {
            d->mem = 1;
            if (d->adsz == 32) {
                if (d->rm == 4) {
                    uint8_t s = NB(); d->scale = 1 << (s >> 6); int idx = (s >> 3) & 7, bs = s & 7;
                    if (idx != 4) d->index = idx;
                    if (bs == 5 && d->mod == 0) { d->disp_off = p - a; d->disp = (int32_t)N32(); }
                    else d->base = bs;
                } else if (d->rm == 5 && d->mod == 0) { d->disp_off = p - a; d->disp = (int32_t)N32(); }
                else d->base = d->rm;
                if (d->mod == 1) { d->disp_off = p - a; d->disp = (int8_t)NB(); }
                else if (d->mod == 2) { d->disp_off = p - a; d->disp = (int32_t)N32(); }
            } else {
                /* 16-bit addressing: base/index from the classic table, encoded as base = 100+rm */
                if (d->mod == 0 && d->rm == 6) { d->disp_off = p - a; d->disp = (int16_t)N16(); d->base = -2; }
                else d->base = 100 + d->rm;
                if (d->mod == 1) { d->disp_off = p - a; d->disp = (int8_t)NB(); }
                else if (d->mod == 2) { d->disp_off = p - a; d->disp = (int16_t)N16(); }
            }
        }
    }
    int immz = d->opsz == 16 ? 2 : 4;
    int i8 = 0, iz = 0, i16 = 0;
    if (op < 0x100) {
        if (op < 0x40 && (op & 7) == 4) i8 = 1;
        else if (op < 0x40 && (op & 7) == 5) iz = 1;
        else switch (op) {
        case 0x6A: case 0x6B: case 0x80: case 0x82: case 0x83: case 0xA8: case 0xC0: case 0xC1: case 0xC6: case 0xCD: case 0xD4: case 0xD5:
        case 0xE4: case 0xE5: case 0xE6: case 0xE7: i8 = 1; break;
        case 0x68: case 0x69: case 0x81: case 0xA9: case 0xC7: iz = 1; break;
        case 0xC2: case 0xCA: i16 = 1; break;
        case 0xF6: case 0xF7: if (d->reg < 2) { if (op == 0xF6) i8 = 1; else iz = 1; } break;
        }
        if (op >= 0xB0 && op <= 0xB7) i8 = 1;
        if (op >= 0xB8 && op <= 0xBF) iz = 1;
    } else {
        int o = op & 0xFF;
        if (o == 0xA4 || o == 0xAC || o == 0xBA) i8 = 1;
    }
    if (i8) { d->imm_off = p - a; d->imm = NB(); }
    else if (iz) { d->imm_off = p - a; d->imm = immz == 4 ? N32() : N16(); }
    else if (i16) { d->imm_off = p - a; d->imm = N16(); }
    if (op == 0xC8) { d->imm = N16(); d->imm2 = NB(); }
    if (op >= 0xA0 && op <= 0xA3) { d->disp_off = p - a; d->mem = 1;
        if (d->adsz == 32) d->disp = (int32_t)N32(); else { d->disp = N16(); d->base = -2; } }
    if (op == 0x9A || op == 0xEA) { d->imm_off = p - a; d->imm = immz == 4 ? N32() : N16(); d->imm2 = N16(); }
    /* relative branches */
    if ((op >= 0x70 && op <= 0x7F) || op == 0xEB || (op >= 0xE0 && op <= 0xE3)) { int8_t r = (int8_t)NB(); d->next = p; d->target = p + r; }
    else if (op == 0xE8 || op == 0xE9 || (op >= 0x180 && op <= 0x18F)) {
        int32_t r; if (d->opsz == 16) r = (int16_t)N16(); else r = (int32_t)N32();
        d->next = p; d->target = p + r; }
    d->next = p; d->len = p - a;
    if (d->target) d->target = d->next + (d->target - d->next);
    if (d->bad) return 0;
    /* opcodes this program cannot contain (or that we refuse) */
    if (op >= 0x100) {
        int o = op & 0xFF;
        int ok = o <= 0x03 || o == 0x06 || o == 0x09 || o == 0x08 || o == 0x0B || o == 0x31 || o == 0xA2 || (o >= 0x80 && o <= 0x9F) || (o >= 0xA0 && o <= 0xA5) ||
                 (o >= 0xA8 && o <= 0xAD) || o == 0xAF || (o >= 0xB0 && o <= 0xB7) || (o >= 0xBA && o <= 0xC1) || (o >= 0xC8 && o <= 0xCF) || (o >= 0x20 && o <= 0x23);
        if (!ok) { d->bad = 1; return 0; }
    }
    return 1;
#undef NB
}
#endif
