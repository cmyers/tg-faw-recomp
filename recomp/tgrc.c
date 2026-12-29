/*
 * tgrc: static recompiler for Top Gun: Fire at Will's REL586.EXE (DOS/4GW LE, Watcom, 32-bit x86).
 *
 *   tgrc REL586.EXE OUTDIR [extra-entries.txt]
 *
 * Loads the executable the way the runtime does (objects at their LE bases + SHIFT, fixups
 * applied), finds the code from the entry point, CALL targets, jump tables and every fixup that
 * points into code, and writes one C function per entry point into OUTDIR (gen_NN.c, funcs.h,
 * table.c) plus a coverage report. The generated code is a translation of the player's own game
 * and is never distributed: it is written outside the repository and rebuilt from their files.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#define SHIFT 0x01000000u
#define IMGSZ 0x300000u

static void die(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); exit(1); }

/* ================= LE loader ================= */
static uint8_t *img;                     /* unshifted image, fixups applied with SHIFT */
static uint32_t *fix_tgt;                /* site -> unshifted target of a 32-bit offset fixup, 0 = none */
static uint8_t *fix_kind;                /* site -> fixup type (first byte of the site) */
static struct { uint32_t base, vsize, flags; } obj[16];
static int nobj;
static uint32_t entry_eip, file_size, file_crc;
static uint32_t rd16(const uint8_t *b, size_t o) { return b[o] | b[o + 1] << 8; }
static uint32_t rd32(const uint8_t *b, size_t o) { return b[o] | b[o + 1] << 8 | b[o + 2] << 16 | (uint32_t)b[o + 3] << 24; }
static uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1)); }
    return ~c;
}
static struct { uint32_t base, vsize, flags; } obj_saved[16]; static int obj_saved_n;
static int obj_of(uint32_t a) {
    for (int i = 0; i < nobj; i++) if (a >= obj[i].base && a < obj[i].base + obj[i].vsize) return i;
    return -1;
}
static int is_code32(uint32_t a) { int o = obj_of(a); return o >= 0 && (obj[o].flags & 4) && (obj[o].flags & 0x2000); }

static void load_le(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) die("cannot open %s\n", path);
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(n); if (fread(d, 1, n, f) != (size_t)n) die("read failed\n"); fclose(f);
    file_size = n; file_crc = crc32(d, n);
    size_t le = rd32(d, 0x3C);
    if (le + 0xC4 > (size_t)n || d[le] != 'L' || d[le + 1] != 'E') {
        le = 0;
        for (size_t i = 0; i + 0xC4 < (size_t)n; i++)
            if (d[i] == 'L' && d[i + 1] == 'E' && !d[i + 2] && !d[i + 3] && d[i + 9] == 0 && d[i + 8] >= 2 && d[i + 8] <= 5) {
                le = i;
                break;
            }
        if (!le) die("no LE header\n");
    }
    size_t stub = 0;
    for (size_t i = 0; i + 0x40 < le; i++) if (d[i] == 'M' && d[i + 1] == 'Z' && rd32(d, i + 0x3C) == le - i) stub = i;
    uint32_t npages = rd32(d, le + 0x14), eip_obj = rd32(d, le + 0x18), eip = rd32(d, le + 0x1C);
    uint32_t pagesize = rd32(d, le + 0x28), lastpage = rd32(d, le + 0x2C);
    uint32_t objtab = rd32(d, le + 0x40), objpagetab = rd32(d, le + 0x48);
    uint32_t fixpagetab = rd32(d, le + 0x68), fixrectab = rd32(d, le + 0x6C), datapages = rd32(d, le + 0x80);
    nobj = rd32(d, le + 0x44); if (nobj > 16) die("too many objects\n");
    img = calloc(IMGSZ, 1); fix_tgt = calloc(IMGSZ, 4); fix_kind = calloc(IMGSZ, 1);
    static int page_obj[4096]; static uint32_t page_off[4096];
    uint32_t pidx_base[16];
    for (uint32_t i = 0; i < npages; i++) page_obj[i] = -1;
    for (int i = 0; i < nobj; i++) {
        size_t o = le + objtab + 24 * i;
        obj[i].vsize = rd32(d, o); obj[i].base = rd32(d, o + 4); obj[i].flags = rd32(d, o + 8);
        uint32_t pi = rd32(d, o + 12), np = rd32(d, o + 16); pidx_base[i] = pi;
        if (obj[i].base + np * pagesize > IMGSZ || obj[i].base + obj[i].vsize > IMGSZ) die("object %d too high\n", i + 1);
        for (uint32_t k = 0; k < np; k++) {
            uint32_t pidx = pi - 1 + k; size_t po = le + objpagetab + 4 * pidx;
            uint32_t num = d[po] << 16 | d[po + 1] << 8 | d[po + 2], pf = d[po + 3];
            if (pf == 0) { uint32_t size = pidx + 1 < npages ? pagesize : lastpage;
                memcpy(img + obj[i].base + k * pagesize, d + stub + datapages + (size_t)(num - 1) * pagesize, size); }
            page_obj[pidx] = i; page_off[pidx] = k * pagesize;
        }
    }
    (void)pidx_base;
    for (uint32_t pidx = 0; pidx < npages; pidx++) {
        size_t p = le + fixrectab + rd32(d, le + fixpagetab + 4 * pidx), pend = le + fixrectab + rd32(d, le + fixpagetab + 4 * (pidx + 1));
        int oi = page_obj[pidx];
        while (p < pend) {
            uint8_t src = d[p], flg = d[p + 1]; p += 2;
            int stype = src & 0x0F, has_list = (src & 0x20) != 0, cnt = 1; int16_t single = 0;
            if (has_list) cnt = d[p++]; else { single = (int16_t)rd16(d, p); p += 2; }
            uint32_t tobj; if (flg & 0x40) { tobj = rd16(d, p); p += 2; } else tobj = d[p++];
            uint32_t toff = 0;
            if (stype != 0x02) { if (flg & 0x10) { toff = rd32(d, p); p += 4; } else { toff = rd16(d, p); p += 2; } }
            uint32_t add = 0;
            if (flg & 0x04) { if (flg & 0x20) { add = rd32(d, p); p += 4; } else { add = rd16(d, p); p += 2; } }
            uint32_t target = obj[tobj - 1].base + toff + add;
            uint16_t sel = (obj[tobj - 1].flags & 4) ? 0x08 : 0x10;
            for (int j = 0; j < cnt; j++) {
                int16_t so = has_list ? (int16_t)rd16(d, p + 2 * j) : single;
                if (oi < 0 || (int32_t)page_off[pidx] + so < 0) continue;
                uint32_t at = obj[oi].base + page_off[pidx] + so; uint8_t *q = img + at;
                switch (stype) {
                case 0x07: { uint32_t v = target + SHIFT; memcpy(q, &v, 4); fix_tgt[at] = target; fix_kind[at] = 7; break; }
                case 0x08: { uint32_t v = target - (at + 4); memcpy(q, &v, 4); break; }
                case 0x06: {
                        uint32_t v = target + SHIFT;
                        memcpy(q, &v, 4);
                        q[4] = sel;
                        q[5] = 0;
                        fix_tgt[at] = target;
                        fix_kind[at] = 6;
                        break;
                    }
                case 0x05: q[0] = (target + SHIFT) & 0xFF; q[1] = ((target + SHIFT) >> 8) & 0xFF; break;
                case 0x03: q[0] = target & 0xFF; q[1] = (target >> 8) & 0xFF; q[2] = sel; q[3] = 0; break;
                case 0x02: q[0] = sel; q[1] = 0; break;
                case 0x00: q[0] = (target + SHIFT) & 0xFF; break;
                default: die("fixup type %#x\n", stype);
                }
            }
            if (has_list) p += 2 * cnt;
        }
    }
    entry_eip = obj[eip_obj - 1].base + eip;
    free(d);
}

/* ================= x86 decoder ================= */
static int byte_ok(uint32_t a) { return is_code32(a); }
#define DEC_BYTE_OK(a) byte_ok(a)
#define DEC_BYTE(a) img[a]
#include "x86dec.h"

/* control-flow classes */
enum { CF_NEXT, CF_JCC, CF_JMP, CF_JMPI, CF_CALL, CF_CALLI, CF_RET, CF_STOP };
static int cflow(const insn_t *d) {
    int op = d->op;
    if ((op >= 0x70 && op <= 0x7F) || (op >= 0x180 && op <= 0x18F) || (op >= 0xE0 && op <= 0xE3)) return CF_JCC;
    if (op == 0xE9 || op == 0xEB) return CF_JMP;
    if (op == 0xE8) return CF_CALL;
    if (op == 0xFF && (d->reg == 2 || d->reg == 3)) return CF_CALLI;
    if (op == 0x9A) return CF_CALLI;
    if (op == 0xFF && (d->reg == 4 || d->reg == 5)) return CF_JMPI;
    if (op == 0xEA) return CF_JMPI;
    if (op == 0xC2 || op == 0xC3 || op == 0xCA || op == 0xCB || op == 0xCF) return CF_RET;
    if (d->bad) return CF_STOP;
    return CF_NEXT;
}

/* ================= discovery ================= */
typedef struct { uint32_t *v; int n, cap; } vec_t;
static void vpush(vec_t *v, uint32_t x) {
    if (v->n == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 64;
        v->v = realloc(v->v, v->cap * 4);
    }
    v->v[v->n++] = x;
}
static int mod_mode;                     /* recompiling a sound driver module (see below) */
static uint8_t *is_entry, *covered;      /* covered: byte belongs to some decoded instruction */
static uint8_t *site_used;               /* fixup site explained by an instruction or a jump table */
static vec_t entries, worklist;
static uint32_t *mark; static uint32_t gen;
static uint8_t *ifs_flags;               /* functions whose callers read flags after the call (unused for now) */
static long n_bad;

static void add_entry(uint32_t a, const char *why) {
    (void)why;
    if (a >= IMGSZ || !is_code32(a) || is_entry[a]) return;
    is_entry[a] = 1; vpush(&entries, a); vpush(&worklist, a);
}
/* a jump table at `t`: consecutive 32-bit fixups pointing into 32-bit code */
static int table_targets(uint32_t t, vec_t *out) {
    int n = 0;
    while (n < 2048 && t + 4 * n < IMGSZ && fix_kind[t + 4 * n] == 7 && is_code32(fix_tgt[t + 4 * n])) {
        if (n > 0 && is_entry[t + 4 * n] ) break;
        vpush(out, fix_tgt[t + 4 * n]); site_used[t + 4 * n] = 1; n++;
    }
    return n;
}
/* [table + reg*s] or [reg + table]: one register plus a displacement that is an address (a fixup) */
static int one_reg_table(const insn_t *d) {
    return d->mem && d->adsz == 32 && d->disp_off >= 0 && ((d->index >= 0) != (d->base >= 0)) && fix_kind[d->addr + d->disp_off] == 7;
}
static int is_table_jmp(const insn_t *d) {   /* jmp [table + reg*4] */
    return d->op == 0xFF && d->reg == 4 && one_reg_table(d);
}

typedef struct { insn_t *ins; int n, cap; vec_t labels, tlabels; } body_t;   /* tlabels: code addresses taken from tables */
/* Instructions of the function at `e`: everything reachable through branches that stay inside it.
 * A branch (or a fall-through) to another entry point leaves the function: a tail call. */
static void body_of(uint32_t e, body_t *b, int discover) {
    b->n = 0; b->labels.n = 0; b->tlabels.n = 0; gen++;
    vec_t stack = { 0 }; vpush(&stack, e);
    while (stack.n) {
        uint32_t a = stack.v[--stack.n];
        for (;;) {
            if (a >= IMGSZ || !is_code32(a)) break;
            if (a != e && is_entry[a]) break;
            if (mark[a] == gen) break;
            mark[a] = gen;
            insn_t d; int ok = decode(a, &d);
            if (b->n == b->cap) { b->cap = b->cap ? b->cap * 2 : 256; b->ins = realloc(b->ins, b->cap * sizeof(insn_t)); }
            b->ins[b->n++] = d;
            if (!ok) { if (discover) n_bad++; break; }
            if (discover) {
                for (uint32_t k = a; k < d.next; k++) covered[k] = 1;
                /* a module has no fixups: an immediate that is one of its code offsets is taken as an address */
                if (mod_mode && d.imm_off >= 0 && d.op != 0x9A && d.op != 0xEA && d.imm >= 0x10 && d.imm < obj[0].vsize) {
                    insn_t t;
                    if (decode(d.imm, &t)) add_entry(d.imm, "module imm");
                }
                if (d.imm_off >= 0 && fix_kind[a + d.imm_off] == 7) {
                    site_used[a + d.imm_off] = 1;
                    if (is_code32(fix_tgt[a + d.imm_off])) add_entry(fix_tgt[a + d.imm_off], "imm");
                }
                if (d.disp_off >= 0 && fix_kind[a + d.disp_off] == 7) site_used[a + d.disp_off] = 1;
                if (d.op == 0x9A || d.op == 0xEA) site_used[a + d.imm_off] = 1;
            }
            int c = cflow(&d);
            if (c == CF_CALL && discover) add_entry(d.target, "call");
            if (one_reg_table(&d)) {
                uint32_t t = (uint32_t)d.disp - SHIFT;
                if (t < IMGSZ && fix_kind[a + d.disp_off] == 7) {
                    vec_t tt = { 0 }; table_targets(t, &tt);
                    for (int i = 0; i < tt.n; i++) {
                        int is_call = d.op == 0xFF && (d.reg == 2 || d.reg == 3);
                        if (!is_call) { vpush(&stack, tt.v[i]); vpush(&b->labels, tt.v[i]); vpush(&b->tlabels, tt.v[i]); }
                        else if (discover) add_entry(tt.v[i], "table");
                    }
                    free(tt.v);
                }
            }
            if (c == CF_JCC) { vpush(&stack, d.target); if (d.target < IMGSZ) vpush(&b->labels, d.target); a = d.next; continue; }
            if (c == CF_JMP) { if (d.target < IMGSZ) vpush(&b->labels, d.target); a = d.target; continue; }
            if (c == CF_JMPI || c == CF_RET || c == CF_STOP) break;
            a = d.next;
        }
    }
    free(stack.v);
}

/* ================= fixes (fixes.txt) ================= */
enum { FX_BEFORE, FX_REPLACE, FX_CALL, FX_GUARD, FX_CCALL };
static struct { uint32_t addr; int kind, n; char name[48]; } fx[256]; static int nfx;
/* "pitch V10 V11 LEN": in that code range, ES: displacements that are whole multiples of 640 are
 * rows of the screen buffer; they become multiples of the runtime's rt_pitch (widescreen) */
static struct { uint32_t a, e; } prange[16]; static int nprange;
/* "pitchimm V10 V11": that one instruction's immediate or displacement (a multiple of 640) is screen rows */
static uint32_t pins[64]; static int npins;
static int pitch_ins(uint32_t a) { for (int i = 0; i < npins; i++) if (pins[i] == a) return 1; return 0; }
/* "remap V10 V11 LEN TO": a game table moved to TO (a guest memory offset, not shifted): every
 * address immediate or displacement inside [V, V+LEN) is turned into the same place in the new one */
static struct { uint32_t a, len, to; } rmap[8]; static int nrmap;
static int remap_val(uint32_t v, uint32_t *out) {
    for (int i = 0; i < nrmap; i++) if (v - (rmap[i].a + SHIFT) < rmap[i].len) { *out = rmap[i].to + (v - rmap[i].a - SHIFT); return 1; }
    return 0;
}
static int build_of(uint32_t size) { return size == 1753157 ? 10 : size == 1757749 ? 11 : 0; }
static void load_fixes(const char *path) {
    FILE *f = fopen(path, "r"); if (!f) die("cannot open %s\n", path);
    int b = build_of(file_size); char line[256]; int applied = 0;
    if (!b) { fprintf(stderr, "fixes: unknown game build (size %u), none applied\n", file_size); fclose(f); return; }
    while (fgets(line, sizeof line, f)) {
        char kind[16], name[48] = ""; unsigned a10, a11; char arg[48] = "";
        char *h = strchr(line, '#'); if (h) *h = 0;
        int k = sscanf(line, "%15s %x %x %47s %47s", kind, &a10, &a11, name, arg);
        if (k < 3) continue;
        uint32_t a = b == 11 ? a11 : a10;
        if (!a) continue;                        /* 0: not for this build (a 1.1 fix ported to 1.0) */
        if (!strcmp(kind, "jmp8")) {
            if (img[a] < 0x70 || img[a] > 0x7F) die("fixes: %#x is not a short conditional jump\n", a);
            img[a] = 0xEB; applied++;
        } else if (!strcmp(kind, "pitchimm")) {
            if (npins == 64) die("fixes: too many pitchimm\n");
            pins[npins++] = a; applied++;
        } else if (!strcmp(kind, "remap")) {
            if (nrmap == 8) die("fixes: too many remaps\n");
            rmap[nrmap].a = a; rmap[nrmap].len = strtoul(name, NULL, 0); rmap[nrmap].to = strtoul(arg, NULL, 0); nrmap++; applied++;
        } else if (!strcmp(kind, "pitch")) {
            if (nprange == 16) die("fixes: too many pitch ranges\n");
            prange[nprange].a = a; prange[nprange].e = a + strtoul(name, NULL, 0); nprange++; applied++;
        } else if (!strcmp(kind, "movimm")) {
            if (img[a] != 0xA1) die("fixes: %#x is not mov eax,[mem]\n", a);
            uint32_t v = strtoul(name, NULL, 0);
            img[a] = 0xB8;
            memcpy(img + a + 1, &v, 4);
            fix_kind[a + 1] = 0;
            fix_tgt[a + 1] = 0;
            applied++;
        } else {
            if (nfx == 256) die("fixes: too many\n");
            fx[nfx].addr = a; snprintf(fx[nfx].name, sizeof fx[nfx].name, "%s", name);
            fx[nfx].kind = !strcmp(kind, "before") ? FX_BEFORE : !strcmp(kind, "replace") ? FX_REPLACE : !strcmp(kind, "call") ? FX_CALL : !strcmp(kind, "guard") ? FX_GUARD : !strcmp(kind, "ccall") ? FX_CCALL : -1;
            if (fx[nfx].kind < 0) die("fixes: unknown kind %s\n", kind);
            fx[nfx].n = atoi(arg); nfx++; applied++;
        }
    }
    fclose(f);
    fprintf(stderr, "fixes: %d applied (v1.%d)\n", applied, b - 10);
}
static int fix_at(uint32_t a) { for (int i = 0; i < nfx; i++) if (fx[i].addr == a) return i; return -1; }

/* ================= emitter ================= */
static FILE *o;
static const char *R32[8] = { "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi" };
static char *sf(const char *fmt, ...) {   /* rotating string buffers */
    static char buf[16][512]; static int k; char *s = buf[k++ & 15];
    va_list ap; va_start(ap, fmt); vsnprintf(s, 512, fmt, ap); va_end(ap); return s;
}
static const char *mask(int sz) { return sz == 8 ? "0xFFu" : sz == 16 ? "0xFFFFu" : "0xFFFFFFFFu"; }
static int szi(int sz) { return sz == 8 ? 0 : sz == 16 ? 1 : 2; }
static const char *reg_rd(int r, int sz) {
    if (sz == 32) return R32[r];
    if (sz == 16) return sf("(%s & 0xFFFFu)", R32[r]);
    return r < 4 ? sf("(%s & 0xFFu)", R32[r]) : sf("((%s >> 8) & 0xFFu)", R32[r - 4]);
}
static void reg_wr(int r, int sz, const char *v) {
    if (sz == 32) fprintf(o, "%s = %s; ", R32[r], v);
    else if (sz == 16) fprintf(o, "LO16(%s, %s); ", R32[r], v);
    else if (r < 4) fprintf(o, "LO8(%s, %s); ", R32[r], v);
    else fprintf(o, "HI8(%s, %s); ", R32[r - 4], v);
}
static int fn_uses_ds;      /* the function loads DS: its DS accesses add the base */
/* Module mode: code loaded at run time (the sound drivers in HMIDRV.386). Its addresses are
 * offsets in its own segment: every DS and CS access adds the segment base, near indirect
 * jumps are CS-relative, and nothing is shifted. */
static int mod_mode; static uint32_t addr_bias = SHIFT; static char fn_pfx[16] = "f_";
static const char *ind(const char *x) { return mod_mode ? sf("cs_b + %s", x) : x; }
static const char *seg_base(int s) {
    switch (s) { case S_ES: return "es_b"; case S_FS: return "fs_b"; case S_GS: return "gs_b";
        case S_DS: return fn_uses_ds || mod_mode ? "ds_b" : NULL; case S_CS: return mod_mode ? "cs_b" : NULL; default: return NULL; }
}
static int pitch_disp(const insn_t *d) {
    int32_t v = (int32_t)d->disp;
    if (mod_mode || v <= 0 || v % 0x280 || v / 0x280 > 16) return 0;
    if (pitch_ins(d->addr)) return v / 0x280;
    if (d->seg != S_ES) return 0;
    for (int i = 0; i < nprange; i++) if (d->addr >= prange[i].a && d->addr < prange[i].e) return v / 0x280;
    return 0;
}
/* effective address (offset only) */
static const char *ea_off(const insn_t *d) {
    char b[256]; int n = 0;
    if (d->adsz == 16) {
        static const char *t16[8] = { "ebx + esi", "ebx + edi", "ebp + esi", "ebp + edi", "esi", "edi", "ebp", "ebx" };
        if (d->base == -2) n += snprintf(b + n, sizeof b - n, "0x%xu", (uint32_t)d->disp & 0xFFFF);
        else n += snprintf(b + n, sizeof b - n, "(%s) + 0x%xu", t16[d->base - 100], (uint32_t)d->disp);
        return sf("((%s) & 0xFFFFu)", b);
    }
    if (d->base >= 0) n += snprintf(b + n, sizeof b - n, "%s", R32[d->base]);
    if (d->index >= 0) n += snprintf(b + n, sizeof b - n, "%s%s%s", n ? " + " : "", R32[d->index], d->scale == 1 ? "" : d->scale == 2 ? " * 2" : d->scale == 4 ? " * 4" : " * 8");
    int pk = pitch_disp(d); uint32_t rv;
    if (!mod_mode && remap_val((uint32_t)d->disp, &rv)) n += snprintf(b + n, sizeof b - n, "%s0x%xu", n ? " + " : "", rv);
    else if (pk) n += snprintf(b + n, sizeof b - n, "%srt_pitch * %du", n ? " + " : "", pk);
    else if (d->disp || !n) n += snprintf(b + n, sizeof b - n, "%s0x%xu", n ? " + " : "", (uint32_t)d->disp);
    return sf("%s", b);
}
static int default_seg(const insn_t *d) {
    if (d->seg >= 0) return d->seg;
    if (d->adsz == 32 && (d->base == 4 || d->base == 5)) return S_SS;
    if (d->adsz == 16 && (d->base == 102 || d->base == 103 || d->base == 106)) return S_SS;
    return S_DS;
}
static const char *ea(const insn_t *d) {   /* linear address */
    const char *sb = seg_base(default_seg(d));
    return sb ? sf("(uint32_t)(%s + %s)", sb, ea_off(d)) : sf("(uint32_t)(%s)", ea_off(d));
}
static void rm_prep(const insn_t *d) { if (d->mem) fprintf(o, "uint32_t ad = %s; ", ea(d)); }
static const char *rd_sz(int sz) { return sz == 8 ? "RD8" : sz == 16 ? "RD16" : "RD32"; }
static const char *wr_sz(int sz) { return sz == 8 ? "WR8" : sz == 16 ? "WR16" : "WR32"; }
static const char *rm_rd(const insn_t *d, int sz) { return d->mem ? sf("%s(ad)", rd_sz(sz)) : reg_rd(d->rm, sz); }
static void rm_wr(const insn_t *d, int sz, const char *v) {
    if (d->mem) fprintf(o, "%s(ad, %s); ", wr_sz(sz), v);
    else reg_wr(d->rm, sz, v);
}
/* An immediate operand of width `w` bits (8, 16, 32), zero-extended. Sound drivers patch their own
 * immediates at start-up (their data selector, port numbers), so in a module it is read from the
 * live code bytes; sx8: an imm8 sign-extended to `w`. */
static const char *imm_s(const insn_t *d, int w, int sx8) {
    if (!mod_mode || d->imm_off < 0) {
        uint32_t v = sx8 ? (uint32_t)(int32_t)(int8_t)d->imm : d->imm;
        if (!mod_mode && w == 32 && v && v % 0x280 == 0 && v / 0x280 <= 16 && pitch_ins(d->addr)) return sf("(rt_pitch * %uu)", v / 0x280);
        { uint32_t rv; if (!mod_mode && w == 32 && !sx8 && remap_val(v, &rv)) return sf("0x%xu", rv); }
        if (w == 8) v &= 0xFF; else if (w == 16) v &= 0xFFFF;
        return sf("0x%xu", v);
    }
    uint32_t at = d->addr + d->imm_off;
    if (sx8) return w == 16 ? sf("(SX8(RD8(cs_b + 0x%xu)) & 0xFFFFu)", at) : sf("SX8(RD8(cs_b + 0x%xu))", at);
    return sf("%s(cs_b + 0x%xu)", w == 8 || sx8 ? "RD8" : w == 16 ? "RD16" : "RD32", at);
}

static uint32_t cur_entry;
static body_t *cur_body;          /* the function being emitted */
static void fn_name(char *b, uint32_t a) { sprintf(b, "%s%06x", fn_pfx, a); }
static void emit_goto(uint32_t t) {
    if (t >= IMGSZ || !is_code32(t)) fprintf(o, "SAVE; rt_unimpl(0x%xu, \"jump outside code\"); return 0;", t + addr_bias);
    else if (t == cur_entry || !is_entry[t]) fprintf(o, "goto L_%06x;", t);
    else { char n[40]; fn_name(n, t); fprintf(o, "TAIL(%s);", n); }
}
static long n_unimpl; static long unimpl_count[0x200];
static void unimpl(const insn_t *d, const char *what) {
    fprintf(o, "SAVE; rt_unimpl(0x%xu, \"%s\"); LOAD; ", d->addr + addr_bias, what); n_unimpl++; unimpl_count[d->op & 0x1FF]++;
}

/* ALU: kind 0 ADD 1 OR 2 ADC 3 SBB 4 AND 5 SUB 6 XOR 7 CMP; dst read/write by the callbacks */
static void alu(int kind, int sz, const char *a, const char *b, int write, const insn_t *d, int dst_reg) {
    static const char *opc[8] = { "+", "|", "+", "-", "&", "-", "^", "-" };
    int s = szi(sz);
    fprintf(o, "uint32_t a = %s, b = %s", a, b);
    if (kind == 2 || kind == 3) fprintf(o, ", c = CF_");
    fprintf(o, "; uint32_t r = (a %s b%s) & %s; ", opc[kind], kind == 2 ? " + c" : kind == 3 ? " - c" : "", mask(sz));
    if (kind == 1 || kind == 4 || kind == 6) fprintf(o, "fop = FOP(K_LOGIC, %d); fr = r; ", s);
    else fprintf(o, "fop = FOP(%s, %d); fa = a; fb = b; fr = r; %s",
                 kind == 0 ? "K_ADD" : kind == 2 ? "K_ADC" : kind == 3 ? "K_SBB" : "K_SUB", s, (kind == 2 || kind == 3) ? "fc = c; " : "");
    if (write) { if (dst_reg >= 0) reg_wr(dst_reg, sz, "r"); else rm_wr(d, sz, "r"); }
}
static void shift_op(const insn_t *d, int sz, const char *cnt, int cnt_const) {
    int s = szi(sz), bits = sz; int k = d->reg;
    rm_prep(d);
    fprintf(o, "uint32_t a = %s, n = (%s) & 31; ", rm_rd(d, sz), cnt);
    if (!cnt_const) fprintf(o, "if (n) { ");
    switch (k) {
    case 4: case 6: fprintf(o, "uint32_t r = (uint32_t)((uint64_t)a << n) & %s; fop = FOP(K_SHL, %d); fa = a; fb = n; fr = r; ", mask(sz),
                            s);
        rm_wr(d, sz, "r");
        break;
    case 5: fprintf(o, "uint32_t r = (uint32_t)((uint64_t)a >> n); fop = FOP(K_SHR, %d); fa = a; fb = n; fr = r; ", s);
        rm_wr(d, sz, "r");
        break;
    case 7: fprintf(o, "uint32_t r = (uint32_t)(f_sext(a, %d) >> (n > %d ? %d : n)) & %s; fop = FOP(K_SAR, %d); fa = a; fb = n; fr = r; ",
                    s, bits - 1, bits - 1, mask(sz), s);
        rm_wr(d, sz, "r");
        break;
    case 0: case 1: { /* rotates: only CF and OF change */
        fprintf(o, "uint32_t m = n %% %d, r = m ? ", bits);
        if (k == 0) fprintf(o, "((a << m) | (a >> (%d - m))) & %s : a; uint32_t cf = r & 1, of = ((r >> %d) & 1) ^ cf; ", bits, mask(sz), bits - 1);
        else fprintf(o, "((a >> m) | (a << (%d - m))) & %s : a; uint32_t cf = (r >> %d) & 1, of = ((r >> %d) ^ (r >> %d)) & 1; ", bits,
                     mask(sz), bits - 1, bits - 1, bits - 2);
        fprintf(o, "uint32_t fl = (FLAGS_ & ~0x801u) | cf | of << 11; SETFLAGS(fl); "); rm_wr(d, sz, "r"); break; }
    case 2: case 3: { /* RCL/RCR through carry, one bit at a time */
        fprintf(o, "uint32_t c = CF_, r = a; for (uint32_t i = 0; i < n %% %d; i++) { ", bits + 1);
        if (k == 2) fprintf(o, "uint32_t o_ = (r >> %d) & 1; r = ((r << 1) | c) & %s; c = o_; } ", bits - 1, mask(sz));
        else fprintf(o, "uint32_t o_ = r & 1; r = (r >> 1) | (c << %d); c = o_; } ", bits - 1);
        fprintf(o, "uint32_t of = %s; uint32_t fl = (FLAGS_ & ~0x801u) | c | of << 11; SETFLAGS(fl); ",
                k == 2 ? sf("((r >> %d) & 1) ^ c", bits - 1) : sf("((r >> %d) ^ (r >> %d)) & 1", bits - 1, bits - 2));
        rm_wr(d, sz, "r"); break; }
    }
    if (!cnt_const) fprintf(o, "} ");
}

static void emit_string(const insn_t *d) {
    int op = d->op, sz = (op & 1) ? d->opsz : 8, nb = sz / 8;
    const char *sb = seg_base(d->seg >= 0 ? d->seg : S_DS);
    const char *src = sb ? sf("%s + esi", sb) : "esi";
    const char *dst = "es_b + edi";
    int rep = d->rep != 0;
    if (d->adsz != 32) { fprintf(o, "SAVE; rt_unimpl(0x%xu, \"16-bit string op\"); LOAD; ", d->addr + addr_bias); return; }
    fprintf(o, "int32_t st = R.df ? -%d : %d; ", nb, nb);
    switch (op) {
    case 0xA4: case 0xA5:
        if (rep) {
            fprintf(o, "if (!R.df) { uint32_t n_ = ecx * %d; rt_movs(%s, %s, n_); esi += n_; edi += n_; ecx = 0; } else ", nb, dst, src);
            fprintf(o, "while (ecx) { %s(%s, %s(%s)); esi += st; edi += st; ecx--; } ", wr_sz(sz), dst, rd_sz(sz), src);
        } else fprintf(o, "%s(%s, %s(%s)); esi += st; edi += st; ", wr_sz(sz), dst, rd_sz(sz), src);
        break;
    case 0xAA: case 0xAB:
        if (rep) fprintf(o, "while (ecx) { %s(%s, eax); edi += st; ecx--; } ", wr_sz(sz), dst);
        else fprintf(o, "%s(%s, eax); edi += st; ", wr_sz(sz), dst);
        break;
    case 0xAC: case 0xAD:
        if (rep) fprintf(o, "while (ecx) { ");
        reg_wr(0, sz, sf("%s(%s)", rd_sz(sz), src)); fprintf(o, "esi += st; ");
        if (rep) fprintf(o, "ecx--; } ");
        break;
    case 0xA6: case 0xA7: case 0xAE: case 0xAF: {
        int cmps = op <= 0xA7;
        const char *A = cmps ? sf("%s(%s)", rd_sz(sz), src) : reg_rd(0, sz);
        const char *B = sf("%s(%s)", rd_sz(sz), dst);
        if (rep) fprintf(o, "while (ecx) { ");
        fprintf(o, "{ uint32_t a = %s, b = %s; fop = FOP(K_SUB, %d); fa = a; fb = b; fr = (a - b) & %s; } %sedi += st; ", A, B, szi(sz),
                mask(sz), cmps ? "esi += st; " : "");
        if (rep) fprintf(o, "ecx--; if (%s) break; } ", d->rep == 0xF3 ? "fr != 0" : "fr == 0");
        break; }
    case 0x6C: case 0x6D:
        if (rep) fprintf(o, "while (ecx) { ");
        fprintf(o, "%s(%s, rt_in(edx & 0xFFFF, %d)); edi += st; ", wr_sz(sz), dst, nb);
        if (rep) fprintf(o, "ecx--; } ");
        break;
    case 0x6E: case 0x6F:
        if (rep) fprintf(o, "while (ecx) { ");
        fprintf(o, "rt_out(edx & 0xFFFF, %s(%s), %d); esi += st; ", rd_sz(sz), src, nb);
        if (rep) fprintf(o, "ecx--; } ");
        break;
    }
}

static void emit_fpu(const insn_t *d) {
    int op = d->op, r = d->reg;
    if (d->mem) {
        rm_prep(d);
        switch (op) {
        case 0xD8: case 0xDC: case 0xDA: case 0xDE: {
            const char *m = op == 0xD8 ? "RDF32(ad)" : op == 0xDC ? "RDF64(ad)" : op == 0xDA ? "(double)(int32_t)RD32(ad)" : "(double)(int16_t)RD16(ad)";
            static const char *f[8] = { "ST(0) = ST(0) + m;", "ST(0) = ST(0) * m;", "rt_fcom(ST(0), m);", "rt_fcom(ST(0), m); FPOP();",
                                        "ST(0) = ST(0) - m;", "ST(0) = m - ST(0);", "ST(0) = ST(0) / m;", "ST(0) = m / ST(0);" };
            fprintf(o, "double m = %s; %s ", m, f[r]); return; }
        case 0xD9:
            switch (r) {
            case 0: fprintf(o, "FPUSH(RDF32(ad)); "); return;
            case 2: fprintf(o, "WRF32(ad, ST(0)); "); return;
            case 3: fprintf(o, "WRF32(ad, ST(0)); FPOP(); "); return;
            case 4: fprintf(o, "rt_frstor(ad, 1); "); return;
            case 5: fprintf(o, "R.fcw = (uint16_t)RD16(ad); "); return;
            case 6: fprintf(o, "rt_fsave(ad, 1); "); return;
            case 7: fprintf(o, "WR16(ad, R.fcw); "); return;
            } break;
        case 0xDB:
            switch (r) {
            case 0: fprintf(o, "FPUSH((double)(int32_t)RD32(ad)); "); return;
            case 2: fprintf(o, "WR32(ad, (uint32_t)FIST32(ST(0))); "); return;
            case 3: fprintf(o, "WR32(ad, (uint32_t)FIST32(ST(0))); FPOP(); "); return;
            case 5: fprintf(o, "FPUSH(rt_rdf80(ad)); "); return;
            case 7: fprintf(o, "rt_wrf80(ad, ST(0)); FPOP(); "); return;
            } break;
        case 0xDD:
            switch (r) {
            case 0: fprintf(o, "FPUSH(RDF64(ad)); "); return;
            case 2: fprintf(o, "WRF64(ad, ST(0)); "); return;
            case 3: fprintf(o, "WRF64(ad, ST(0)); FPOP(); "); return;
            case 4: fprintf(o, "rt_frstor(ad, 0); "); return;
            case 6: fprintf(o, "rt_fsave(ad, 0); "); return;
            case 7: fprintf(o, "WR16(ad, FSTSW()); "); return;
            } break;
        case 0xDF:
            switch (r) {
            case 0: fprintf(o, "FPUSH((double)(int16_t)RD16(ad)); "); return;
            case 2: fprintf(o, "WR16(ad, (uint16_t)FIST16(ST(0))); "); return;
            case 3: fprintf(o, "WR16(ad, (uint16_t)FIST16(ST(0))); FPOP(); "); return;
            case 5: fprintf(o, "FPUSH((double)RDI64(ad)); "); return;
            case 7: fprintf(o, "WRI64(ad, rt_fround(ST(0))); FPOP(); "); return;
            } break;
        }
        unimpl(d, "fpu mem"); return;
    }
    int i = d->rm;
    switch (op) {
    case 0xD8: {
        static const char *f[8] = { "ST(0) = ST(0) + ST(%d);", "ST(0) = ST(0) * ST(%d);", "rt_fcom(ST(0), ST(%d));", "rt_fcom(ST(0), ST(%d)); FPOP();",
                                    "ST(0) = ST(0) - ST(%d);", "ST(0) = ST(%d) - ST(0);", "ST(0) = ST(0) / ST(%d);", "ST(0) = ST(%d) / ST(0);" };
        fprintf(o, f[r], i); return; }
    case 0xDC: case 0xDE: {
        static const char *f[8] = { "ST(%d) = ST(%d) + ST(0);", "ST(%d) = ST(%d) * ST(0);", "rt_fcom(ST(0), ST(%d));", "rt_fcom(ST(0), ST(%d)); FPOP();",
                                    "ST(%d) = ST(0) - ST(%d);", "ST(%d) = ST(%d) - ST(0);", "ST(%d) = ST(0) / ST(%d);", "ST(%d) = ST(%d) / ST(0);" };
        if (op == 0xDE && r == 3) { if (i == 1) { fprintf(o, "rt_fcom(ST(0), ST(1)); FPOP(); FPOP(); "); return; } break; }
        if (op == 0xDE && r == 2) break;
        fprintf(o, f[r], i, i); fprintf(o, " ");
        if (op == 0xDE) fprintf(o, "FPOP(); ");
        return; }
    case 0xD9:
        if (r == 0) { fprintf(o, "{ double v = ST(%d); FPUSH(v); } ", i); return; }
        if (r == 1) { fprintf(o, "{ double v = ST(0); ST(0) = ST(%d); ST(%d) = v; } ", i, i); return; }
        if (r == 3) { fprintf(o, "ST(%d) = ST(0); FPOP(); ", i); return; }   /* D9 D8+i: undocumented FSTP alias */
        switch (d->modrm) {
        case 0xD0: return;
        case 0xE0: fprintf(o, "ST(0) = -ST(0); "); return;
        case 0xE1: fprintf(o, "ST(0) = fabs(ST(0)); "); return;
        case 0xE4: fprintf(o, "rt_fcom(ST(0), 0.0); "); return;
        case 0xE5: fprintf(o, "rt_fxam(); "); return;
        case 0xE8: fprintf(o, "FPUSH(1.0); "); return;
        case 0xE9: fprintf(o, "FPUSH(3.321928094887362347870); "); return;
        case 0xEA: fprintf(o, "FPUSH(1.442695040888963407360); "); return;
        case 0xEB: fprintf(o, "FPUSH(3.141592653589793238462); "); return;
        case 0xEC: fprintf(o, "FPUSH(0.301029995663981195214); "); return;
        case 0xED: fprintf(o, "FPUSH(0.693147180559945309417); "); return;
        case 0xEE: fprintf(o, "FPUSH(0.0); "); return;
        case 0xF0: fprintf(o, "ST(0) = exp2(ST(0)) - 1.0; "); return;
        case 0xF1: fprintf(o, "ST(1) = ST(1) * log2(ST(0)); FPOP(); "); return;
        case 0xF2: fprintf(o, "ST(0) = tan(ST(0)); FPUSH(1.0); R.fsw &= ~0x400; "); return;
        case 0xF3: fprintf(o, "ST(1) = atan2(ST(1), ST(0)); FPOP(); "); return;
        case 0xF4: fprintf(o, "rt_fxtract(); "); return;
        case 0xF5: case 0xF8: fprintf(o, "rt_fprem(); "); return;
        case 0xF6: fprintf(o, "R.ftop = (R.ftop - 1) & 7; "); return;
        case 0xF7: fprintf(o, "R.ftop = (R.ftop + 1) & 7; "); return;
        case 0xF9: fprintf(o, "ST(1) = ST(1) * log2(ST(0) + 1.0); FPOP(); "); return;
        case 0xFA: fprintf(o, "ST(0) = sqrt(ST(0)); "); return;
        case 0xFB: fprintf(o, "{ double v = ST(0); ST(0) = sin(v); FPUSH(cos(v)); R.fsw &= ~0x400; } "); return;
        case 0xFC: fprintf(o, "ST(0) = rt_frndint(ST(0)); "); return;
        case 0xFD: fprintf(o, "rt_fscale(); "); return;
        case 0xFE: fprintf(o, "ST(0) = sin(ST(0)); R.fsw &= ~0x400; "); return;
        case 0xFF: fprintf(o, "ST(0) = cos(ST(0)); R.fsw &= ~0x400; "); return;
        }
        break;
    case 0xDA:
        if (d->modrm == 0xE9) { fprintf(o, "rt_fcom(ST(0), ST(1)); FPOP(); FPOP(); "); return; }
        break;
    case 0xDB:
        if (d->modrm == 0xE2) { fprintf(o, "R.fsw &= 0x7F00u; "); return; }
        if (d->modrm == 0xE3) { fprintf(o, "R.fcw = 0x37F; R.fsw = 0; R.ftop = 0; "); return; }
        if (d->modrm == 0xE0 || d->modrm == 0xE1 || d->modrm == 0xE4) return;
        break;
    case 0xDD:
        if (r == 0) return;                                          /* ffree */
        if (r == 2) { fprintf(o, "ST(%d) = ST(0); ", i); return; }
        if (r == 3) { fprintf(o, "ST(%d) = ST(0); FPOP(); ", i); return; }
        if (r == 4) { fprintf(o, "rt_fcom(ST(0), ST(%d)); ", i); return; }
        if (r == 5) { fprintf(o, "rt_fcom(ST(0), ST(%d)); FPOP(); ", i); return; }
        break;
    case 0xDF:
        if (d->modrm == 0xE0) { fprintf(o, "LO16(eax, FSTSW()); "); return; }
        break;
    }
    unimpl(d, "fpu");
}

/* F6/F7: TEST, NOT, NEG, MUL, IMUL, DIV, IDIV on r/m (every /r is one of them) */
static void emit_unary_group(const insn_t *d, int op, int os) {
    int s = op == 0xF6 ? 8 : os; rm_prep(d);
    switch (d->reg) {
    case 0: case 1: fprintf(o, "fop = FOP(K_LOGIC, %d); fr = %s & %s; ", szi(s), rm_rd(d, s), imm_s(d, s, 0)); return;
    case 2: rm_wr(d, s, sf("~%s & %s", rm_rd(d, s), mask(s))); return;
    case 3: fprintf(o, "uint32_t b = %s; uint32_t r = (0u - b) & %s; fop = FOP(K_SUB, %d); fa = 0; fb = b; fr = r; ", rm_rd(d, s),
                    mask(s), szi(s));
        rm_wr(d, s, "r");
        return;
    case 4: case 5: {
        int sg = d->reg == 5;
        if (s == 8) fprintf(o, "uint32_t r = %s; LO16(eax, r); fc = %s; fop = FOP(K_MUL, 0); fr = r & 0xFF; ",
                            sg ? sf("(uint32_t)((int32_t)(int8_t)eax * (int8_t)%s) & 0xFFFF", rm_rd(d, 8)) : sf("((eax & 0xFF) * %s) & 0xFFFF", rm_rd(d, 8)),
                            sg ? "(int16_t)r != (int8_t)r" : "(r >> 8) != 0");
        else if (s == 16) fprintf(o, "uint32_t r = %s; LO16(eax, r); LO16(edx, r >> 16); fc = %s; fop = FOP(K_MUL, 1); fr = r & 0xFFFF; ",
                            sg ? sf("(uint32_t)((int32_t)(int16_t)eax * (int16_t)%s)", rm_rd(d, 16)) : sf("(eax & 0xFFFF) * %s", rm_rd(d, 16)),
                            sg ? "(int32_t)r != (int16_t)r" : "(r >> 16) != 0");
        else fprintf(o, "uint64_t r = %s; eax = (uint32_t)r; edx = (uint32_t)(r >> 32); fc = %s; fop = FOP(K_MUL, 2); fr = eax; ",
                            sg ? sf("(uint64_t)((int64_t)(int32_t)eax * (int32_t)%s)", rm_rd(d, 32)) : sf("(uint64_t)eax * %s", rm_rd(d, 32)),
                            sg ? "(int64_t)r != (int32_t)r" : "(r >> 32) != 0");
        return; }
    case 6: case 7: {
        int sg = d->reg == 7;
        fprintf(o, "uint32_t dv = %s; if (!dv) { SAVE; rt_div0(0x%xu); LOAD; } else { ", rm_rd(d, s), d->addr + addr_bias);
        if (s == 8) {
            if (sg) fprintf(o, "int32_t n = (int16_t)eax, q = n / (int8_t)dv, m = n %% (int8_t)dv; LO8(eax, q); HI8(eax, m); ");
            else fprintf(o, "uint32_t n = eax & 0xFFFF, q = n / dv, m = n %% dv; LO8(eax, q); HI8(eax, m); ");
        } else if (s == 16) {
            if (sg) fprintf(o, "int32_t n = (int32_t)(((edx & 0xFFFF) << 16) | (eax & 0xFFFF)), q = n / (int16_t)dv, m = n %% (int16_t)dv; LO16(eax, q); LO16(edx, m); ");
            else fprintf(o, "uint32_t n = ((edx & 0xFFFF) << 16) | (eax & 0xFFFF), q = n / dv, m = n %% dv; LO16(eax, q); LO16(edx, m); ");
        } else {
            if (sg) fprintf(o, "int64_t n = (int64_t)(((uint64_t)edx << 32) | eax); int64_t q = n / (int32_t)dv, m = n %% (int32_t)dv; if (q > 2147483647LL || q < -2147483648LL) { SAVE; rt_div0(0x%xu); LOAD; } eax = (uint32_t)q; edx = (uint32_t)m; ", d->addr + addr_bias);
            else fprintf(o, "uint64_t n = ((uint64_t)edx << 32) | eax; uint64_t q = n / dv, m = n %% dv; if (q >> 32) { SAVE; rt_div0(0x%xu); LOAD; } eax = (uint32_t)q; edx = (uint32_t)m; ", d->addr + addr_bias);
        }
        fprintf(o, "} "); return; }
    }
}
/* FE/FF: INC, DEC; CALL, far CALL, JMP (jump tables), far JMP, PUSH on r/m. 0 = not one of them */
static int emit_group5(const insn_t *d, int op, int os, uint32_t next) {
    int s = op == 0xFE ? 8 : os;
    if (d->reg < 2) { rm_prep(d);
        fprintf(o, "uint32_t a = %s; uint32_t r = (a %s 1) & %s; fc = CF_; fop = FOP(%s, %d); fa = a; fr = r; ", rm_rd(d, s),
                d->reg ? "-" : "+", mask(s), d->reg ? "K_DEC" : "K_INC", szi(s));
        rm_wr(d, s, "r"); return 1; }
    if (op == 0xFE) return 0;
    rm_prep(d);
    switch (d->reg) {
    case 2: fprintf(o, "IRQCHK; CALLI(%s, 0x%xu); ", ind(rm_rd(d, 32)), next); return 1;
    case 3: fprintf(o, "{ uint32_t s_ = RD16(ad + 4), o_ = RD32(ad); esp -= 4; WR32(esp, R.sel[1]); IRQCHK; CALLI(rt_far(s_, o_), 0x%xu); } ", next);
        return 1;   /* push the caller's CS first */
    case 4:
        if (is_table_jmp(d) && fix_kind[d->addr + d->disp_off] == 7) {
            uint32_t t = (uint32_t)d->disp - SHIFT; vec_t tt = { 0 }; table_targets(t, &tt);
            fprintf(o, "\n    switch (RD32(ad)) {");
            uint32_t seen[2048]; int ns = 0;
            for (int i = 0; i < tt.n; i++) {
                int dup = 0; for (int k = 0; k < ns; k++) if (seen[k] == tt.v[i]) dup = 1;
                if (dup) continue;
                seen[ns++] = tt.v[i];
                fprintf(o, " case 0x%xu: ", tt.v[i] + addr_bias); emit_goto(tt.v[i]);
            }
            fprintf(o, " default: TAILI(%s); }", ind("RD32(ad)"));
            free(tt.v); return 1;
        }
        /* jmp reg: most likely to a label this function loaded from one of its tables */
        if (cur_body && cur_body->tlabels.n) {
            fprintf(o, "\n    switch (%s) {", rm_rd(d, 32));
            for (int i = 0; i < cur_body->tlabels.n; i++) {
                int dup = 0; for (int k = 0; k < i; k++) if (cur_body->tlabels.v[k] == cur_body->tlabels.v[i]) dup = 1;
                if (dup) continue;
                fprintf(o, " case 0x%xu: ", cur_body->tlabels.v[i] + addr_bias); emit_goto(cur_body->tlabels.v[i]);
            }
            fprintf(o, " default: TAILI(%s); }", ind(rm_rd(d, 32))); return 1;
        }
        fprintf(o, "TAILI(%s); ", ind(rm_rd(d, 32))); return 1;
    case 5: fprintf(o, "TAILI(rt_far(RD16(ad + 4), RD32(ad))); "); return 1;
    case 6: fprintf(o, "uint32_t v = %s; esp -= %d; %s(esp, v); ", rm_rd(d, s), s / 8, wr_sz(s)); return 1;
    }
    return 0;
}
/* 0F A3/AB/B3/BB, 0F BA /4-7: BT, BTS, BTR, BTC. 0 = not one of them */
static int emit_bit_test(const insn_t *d, int op, int os) {
    int k = op == 0x1BA ? d->reg : op == 0x1A3 ? 4 : op == 0x1AB ? 5 : op == 0x1B3 ? 6 : 7;
    if (k < 4) return 0;
    rm_prep(d);
    int bits = os;
    if (op == 0x1BA) fprintf(o, "uint32_t bi = 0x%xu & %d; ", d->imm, bits - 1);
    else if (d->mem) fprintf(o, "int32_t bo = (int32_t)%s; ad += (uint32_t)((bo >> %d) * %d); uint32_t bi = (uint32_t)bo & %d; ", reg_rd(d->reg, os) , bits == 32 ? 5 : 4, bits / 8, bits - 1);
    else fprintf(o, "uint32_t bi = %s & %d; ", reg_rd(d->reg, os), bits - 1);
    fprintf(o, "uint32_t v = %s; uint32_t cf = (v >> bi) & 1; SETFLAGS((FLAGS_ & ~1u) | cf); ", rm_rd(d, os));
    if (k == 5) rm_wr(d, os, "v | (1u << bi)");
    if (k == 6) rm_wr(d, os, "v & ~(1u << bi)");
    if (k == 7) rm_wr(d, os, "v ^ (1u << bi)");
    return 1;
}
/* 0F A4/A5/AC/AD: SHLD, SHRD */
static void emit_double_shift(const insn_t *d, int op, int os) {
    int left = op <= 0x1A5; rm_prep(d);
    int w = os;
    fprintf(o, "uint32_t a = %s, b = %s, n = %s & 31; if (n) { uint32_t r = (%s) & %s; uint32_t cf = %s; fop = FOP(K_LOGICC, %d); fr = r; fc = cf; ",
            rm_rd(d, w), reg_rd(d->reg, w), op == 0x1A4 || op == 0x1AC ? sf("%u", d->imm) : "ecx",
            left ? sf("(uint32_t)(((uint64_t)a << n) | ((uint64_t)b >> (%d - n)))", w) : sf("(uint32_t)(((uint64_t)a >> n) | ((uint64_t)b << (%d - n)))", w), mask(w),
            left ? sf("(uint32_t)(((uint64_t)a >> (%d - n)) & 1)", w) : "(a >> (n - 1)) & 1", szi(w));
    rm_wr(d, w, "r"); fprintf(o, "} ");
}

static void emit_insn(const insn_t *d) {
    int op = d->op, os = d->opsz;
    uint32_t next = d->next + addr_bias;
    char fn[40];
    if (d->bad) { fprintf(o, "SAVE; rt_unimpl(0x%xu, \"undecodable\"); LOAD; ", d->addr + addr_bias); n_unimpl++; return; }
    if (d->adsz == 16 && d->mem && !(op >= 0xA0 && op <= 0xA3)) { /* allowed through ea_off */ }
    /* ALU 00-3F */
    if (op < 0x40 && (op & 7) < 6) {
        int kind = op >> 3, form = op & 7;
        if (form == 4 || form == 5) { int s = form == 4 ? 8 : os; alu(kind, s, reg_rd(0, s), imm_s(d, s, 0), kind != 7, d, 0); return; }
        int s = (form & 1) ? os : 8;
        rm_prep(d);
        if (form < 2) alu(kind, s, rm_rd(d, s), reg_rd(d->reg, s), kind != 7, d, -1);
        else alu(kind, s, reg_rd(d->reg, s), rm_rd(d, s), kind != 7, d, d->reg);
        return;
    }
    if (op >= 0x40 && op <= 0x4F) {
        int r = op & 7, s = os, dec = op >= 0x48;
        fprintf(o, "uint32_t a = %s; uint32_t r = (a %s 1) & %s; fc = CF_; fop = FOP(%s, %d); fa = a; fr = r; ", reg_rd(r, s),
                dec ? "-" : "+", mask(s), dec ? "K_DEC" : "K_INC", szi(s));
        reg_wr(r, s, "r"); return;
    }
    if (op >= 0x50 && op <= 0x57) {
        if (os == 16) fprintf(o, "uint32_t v = %s; esp -= 2; WR16(esp, v); ", reg_rd(op & 7, 16));
        else fprintf(o, "uint32_t v = %s; esp -= 4; WR32(esp, v); ", R32[op & 7]);
        return;
    }
    if (op >= 0x58 && op <= 0x5F) {
        if (os == 16) { fprintf(o, "uint32_t v = RD16(esp); esp += 2; "); reg_wr(op & 7, 16, "v"); }
        else fprintf(o, "uint32_t v = RD32(esp); esp += 4; %s = v; ", R32[op & 7]);
        return;
    }
    if ((op >= 0x70 && op <= 0x7F) || (op >= 0x180 && op <= 0x18F)) {
        fprintf(o, "if (CC(%d)) { %s", op & 15, d->target <= d->addr ? "IRQCHK; " : ""); emit_goto(d->target); fprintf(o, " } ");
        return;
    }
    switch (op) {
    case 0x06: case 0x0E: case 0x16: case 0x1E: case 0x1A0: case 0x1A8: {
        int s = op == 0x06 ? 0 : op == 0x0E ? 1 : op == 0x16 ? 2 : op == 0x1E ? 3 : op == 0x1A0 ? 4 : 5;
        if (os == 16) fprintf(o, "esp -= 2; WR16(esp, R.sel[%d]); ", s); else fprintf(o, "esp -= 4; WR32(esp, R.sel[%d]); ", s);
        return; }
    case 0x07: case 0x17: case 0x1F: case 0x1A1: case 0x1A9: {
        int s = op == 0x07 ? 0 : op == 0x17 ? 2 : op == 0x1F ? 3 : op == 0x1A1 ? 4 : 5;
        fprintf(o, "uint32_t v = RD16(esp); esp += %d; SETSEG(%d, v); ", os == 16 ? 2 : 4, s); return; }
    case 0x27: fprintf(o,
                       "{ uint32_t al = eax & 0xFF, cf = CF_, af = (FLAGS_ >> 4) & 1, nc = 0; if ((al & 0xF) > 9 || af) { al += 6; af = 1; } else af = 0; "
                          "if ((eax & 0xFF) > 0x99 || cf) { al += 0x60; nc = 1; } al &= 0xFF; LO8(eax, al); SETFLAGS(flags_get(FOP(K_LOGIC, 0), 0, 0, al, 0) | nc | af << 4); } "); return;
    case 0x2F: fprintf(o,
                       "{ uint32_t al = eax & 0xFF, cf = CF_, af = (FLAGS_ >> 4) & 1, nc = 0; if ((al & 0xF) > 9 || af) { al -= 6; af = 1; } else af = 0; "
                          "if ((eax & 0xFF) > 0x99 || cf) { al -= 0x60; nc = 1; } al &= 0xFF; LO8(eax, al); SETFLAGS(flags_get(FOP(K_LOGIC, 0), 0, 0, al, 0) | nc | af << 4); } "); return;
    case 0x37: case 0x3F: fprintf(o,
                                  "{ uint32_t af = (FLAGS_ >> 4) & 1, c = 0; if ((eax & 0xF) > 9 || af) { %s c = 1; } LO8(eax, eax & 0xF); SETFLAGS((FLAGS_ & ~0x11u) | c | c << 4); } ",
                                  op == 0x37 ? "LO16(eax, eax + 0x106);" : "LO16(eax, eax - 6); HI8(eax, (eax >> 8) - 1);"); return;
    case 0x60: if (os == 16) {
            fprintf(o, "{ uint32_t s0 = esp; esp -= 16; WR16(esp + 14, eax); WR16(esp + 12, ecx); WR16(esp + 10, edx); WR16(esp + 8, ebx); WR16(esp + 6, s0); WR16(esp + 4, ebp); WR16(esp + 2, esi); WR16(esp, edi); } ");
            return;
        }
               fprintf(o, "{ uint32_t s0 = esp; esp -= 32; WR32(esp + 28, eax); WR32(esp + 24, ecx); WR32(esp + 20, edx); WR32(esp + 16, ebx); WR32(esp + 12, s0); WR32(esp + 8, ebp); WR32(esp + 4, esi); WR32(esp, edi); } ");
               if (os == 16) unimpl(d, "pusha16");
               return;
    case 0x61: if (os == 16) {
            fprintf(o, "LO16(edi, RD16(esp)); LO16(esi, RD16(esp + 2)); LO16(ebp, RD16(esp + 4)); LO16(ebx, RD16(esp + 8)); LO16(edx, RD16(esp + 10)); LO16(ecx, RD16(esp + 12)); LO16(eax, RD16(esp + 14)); esp += 16; ");
            return;
        }
               fprintf(o, "edi = RD32(esp); esi = RD32(esp + 4); ebp = RD32(esp + 8); ebx = RD32(esp + 16); edx = RD32(esp + 20); ecx = RD32(esp + 24); eax = RD32(esp + 28); esp += 32; ");
               if (os == 16) unimpl(d, "popa16");
               return;
    case 0x62: return;                                                    /* bound: assume in range */
    case 0x63: unimpl(d, "arpl"); return;
    case 0x68: if (os == 16) fprintf(o, "esp -= 2; WR16(esp, %s); ", imm_s(d, 16, 0));
        else fprintf(o, "esp -= 4; WR32(esp, %s); ", imm_s(d, 32, 0));
        return;
    case 0x6A: if (os == 16) fprintf(o, "esp -= 2; WR16(esp, %s); ", imm_s(d, 16, 1));
        else fprintf(o, "esp -= 4; WR32(esp, %s); ", imm_s(d, 32, 1));
        return;
    case 0x69: case 0x6B: case 0x1AF: {
        rm_prep(d);
        const char *b = op == 0x69 ? imm_s(d, os, 0) : op == 0x6B ? imm_s(d, os, 1) : NULL;
        const char *a = op == 0x1AF ? reg_rd(d->reg, os) : rm_rd(d, os);
        if (op == 0x1AF) b = rm_rd(d, os);
        if (os == 32) fprintf(o, "int64_t p = (int64_t)(int32_t)%s * (int32_t)%s; uint32_t r = (uint32_t)p; fc = p != (int32_t)r; ", a, b);
        else fprintf(o, "int32_t p = (int32_t)(int16_t)%s * (int16_t)%s; uint32_t r = (uint32_t)p & 0xFFFF; fc = p != (int16_t)r; ", a, b);
        fprintf(o, "fop = FOP(K_MUL, %d); fr = r; ", szi(os)); reg_wr(d->reg, os, "r"); return; }
    case 0x6C: case 0x6D: case 0x6E: case 0x6F: case 0xA4: case 0xA5: case 0xA6: case 0xA7: case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
        emit_string(d); return;
    case 0x80: case 0x81: case 0x82: case 0x83: {
        int s = (op == 0x81 || op == 0x83) ? os : 8;
        rm_prep(d); alu(d->reg, s, rm_rd(d, s), imm_s(d, s, op == 0x83), d->reg != 7, d, -1); return; }
    case 0x84: case 0x85: { int s = op == 0x84 ? 8 : os; rm_prep(d);
        fprintf(o, "fop = FOP(K_LOGIC, %d); fr = %s & %s; ", szi(s), rm_rd(d, s), reg_rd(d->reg, s)); return; }
    case 0x86: case 0x87: { int s = op == 0x86 ? 8 : os; rm_prep(d);
        fprintf(o, "uint32_t a = %s, b = %s; ", rm_rd(d, s), reg_rd(d->reg, s)); rm_wr(d, s, "b"); reg_wr(d->reg, s, "a"); return; }
    case 0x88: case 0x89: { int s = op == 0x88 ? 8 : os; rm_prep(d); rm_wr(d, s, reg_rd(d->reg, s)); return; }
    case 0x8A: case 0x8B: { int s = op == 0x8A ? 8 : os; rm_prep(d); reg_wr(d->reg, s, rm_rd(d, s)); return; }
    case 0x8C: rm_prep(d);
        if (d->mem) fprintf(o, "WR16(ad, R.sel[%d]); ", d->reg);
        else reg_wr(d->rm, os, sf("(uint32_t)R.sel[%d]", d->reg));
        return;
    case 0x8D: reg_wr(d->reg, os, sf("(uint32_t)(%s)", ea_off(d))); return;
    case 0x8E: rm_prep(d); fprintf(o, "SETSEG(%d, %s); ", d->reg, rm_rd(d, 16)); return;
    case 0x8F: fprintf(o, "uint32_t v = RD32(esp); esp += 4; "); rm_prep(d); rm_wr(d, os, "v"); return;
    case 0x90: return;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
        fprintf(o, "uint32_t t = %s; ", reg_rd(0, os)); reg_wr(0, os, reg_rd(op & 7, os)); reg_wr(op & 7, os, "t"); return;
    case 0x98: if (os == 32) fprintf(o, "eax = SX16(eax); "); else fprintf(o, "LO16(eax, SX8(eax)); "); return;
    case 0x99: if (os == 32) fprintf(o, "edx = (int32_t)eax < 0 ? 0xFFFFFFFFu : 0; ");
        else fprintf(o, "LO16(edx, (eax & 0x8000) ? 0xFFFF : 0); ");
        return;
    case 0x9B: return;
    case 0x9C: fprintf(o, "esp -= %d; %s(esp, FLAGS_ | (R.df ? 0x400u : 0) | (R.iflag ? 0x200u : 0)); ", os == 16 ? 2 : 4,
                       os == 16 ? "WR16" : "WR32");
        return;
    case 0x9D: fprintf(o, "uint32_t v = %s(esp); esp += %d; SETFLAGS(v & 0xFD5u); R.df = (v >> 10) & 1; R.iflag = (v >> 9) & 1; IRQCHK; ",
                       os == 16 ? "RD16" : "RD32", os == 16 ? 2 : 4);
        return;
    case 0x9E: fprintf(o, "SETFLAGS((FLAGS_ & ~0xD5u) | ((eax >> 8) & 0xD5u)); "); return;
    case 0x9F: fprintf(o, "HI8(eax, FLAGS_ & 0xD7u); "); return;
    case 0xA0: case 0xA1: { int s = op == 0xA0 ? 8 : os; reg_wr(0, s, sf("%s(%s)", rd_sz(s), ea(d))); return; }
    case 0xA2: case 0xA3: { int s = op == 0xA2 ? 8 : os; fprintf(o, "%s(%s, eax); ", wr_sz(s), ea(d)); return; }
    case 0xA8: fprintf(o, "fop = FOP(K_LOGIC, 0); fr = eax & %s; ", imm_s(d, 8, 0)); return;
    case 0xA9: fprintf(o, "fop = FOP(K_LOGIC, %d); fr = eax & %s; ", szi(os), imm_s(d, os, 0)); return;
    case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7: reg_wr(op & 7, 8, imm_s(d, 8, 0)); return;
    case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF: reg_wr(op & 7, os, imm_s(d, os, 0)); return;
    case 0xC0: case 0xC1: shift_op(d, op == 0xC0 ? 8 : os, sf("%u", d->imm & 31), (d->imm & 31) != 0);
        if (!(d->imm & 31)) fprintf(o, " ");
        return;
    case 0xD0: case 0xD1: shift_op(d, op == 0xD0 ? 8 : os, "1", 1); return;
    case 0xD2: case 0xD3: shift_op(d, op == 0xD2 ? 8 : os, "ecx", 0); return;
    case 0xC2: fprintf(o, "RET(%u); ", d->imm); return;
    case 0xC3: fprintf(o, "RET(0); "); return;
    case 0xCA: case 0xCB: fprintf(o,
                                  "{ uint32_t r_ = RD32(esp), cs_ = RD16(esp + 4); esp += 8 + %u; SAVE; rt_load_seg(1, cs_); return r_; } ", op == 0xCA ? d->imm : 0);
        return;
    case 0xCF: fprintf(o,
                       "{ uint32_t r_ = RD32(esp); uint32_t fl = RD32(esp + 8); esp += 12; SETFLAGS(fl & 0xFD5u); R.df = (fl >> 10) & 1; R.iflag = (fl >> 9) & 1; SAVE; return r_; } ");
        return;
    case 0xC4: case 0xC5: case 0x1B2: case 0x1B4: case 0x1B5: {
        int s = op == 0xC4 ? 0 : op == 0xC5 ? 3 : op == 0x1B2 ? 2 : op == 0x1B4 ? 4 : 5;
        rm_prep(d); fprintf(o, "uint32_t off = RD32(ad), sl = RD16(ad + 4); %s = off; SETSEG(%d, sl); ", R32[d->reg], s); return; }
    case 0xC6: case 0xC7: { int s = op == 0xC6 ? 8 : os; rm_prep(d); rm_wr(d, s, imm_s(d, s, 0)); return; }
    case 0xC8: fprintf(o, "esp -= 4; WR32(esp, ebp); ebp = esp; esp -= %u; ", d->imm); if (d->imm2) unimpl(d, "enter level"); return;
    case 0xC9: fprintf(o, "esp = ebp; ebp = RD32(esp); esp += 4; "); return;
    case 0xCC: fprintf(o, "SAVE; rt_int(3, 0x%xu); LOAD; ", next); return;
    case 0xCD: fprintf(o, "SAVE; rt_int(0x%x, 0x%xu); LOAD; ", d->imm & 0xFF, next); return;
    case 0xCE: fprintf(o, "if (CC(0)) { SAVE; rt_int(4, 0x%xu); LOAD; } ", next); return;
    case 0xD4: fprintf(o,
                       "{ uint32_t al = eax & 0xFF; if (!%u) { SAVE; rt_div0(0x%xu); LOAD; } else { HI8(eax, al / %u); LO8(eax, al %% %u); fop = FOP(K_LOGIC, 0); fr = eax & 0xFF; } } ", d->imm, d->addr + addr_bias, d->imm ? d->imm : 1, d->imm ? d->imm : 1);
        return;
    case 0xD5: fprintf(o,
                       "{ uint32_t v = ((eax & 0xFF) + ((eax >> 8) & 0xFF) * %u) & 0xFF; LO16(eax, v); fop = FOP(K_LOGIC, 0); fr = v; } ", d->imm);
        return;
    case 0xD6: fprintf(o, "LO8(eax, CF_ ? 0xFF : 0); "); return;
    case 0xD7: {
            const char *sb = seg_base(d->seg >= 0 ? d->seg : S_DS);
            fprintf(o, "LO8(eax, RD8(%s%sebx + (eax & 0xFF))); ", sb ? sb : "", sb ? " + " : "");
            return;
        }
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF: emit_fpu(d); return;
    case 0xE0: case 0xE1: case 0xE2: {
        const char *cnt = d->adsz == 16 ? "(ecx & 0xFFFF)" : "ecx";
        if (d->adsz == 16) fprintf(o, "LO16(ecx, ecx - 1); "); else fprintf(o, "ecx--; ");
        fprintf(o, "if (%s%s) { %s", cnt, op == 0xE0 ? " && !CC(4)" : op == 0xE1 ? " && CC(4)" : "", d->target <= d->addr ? "IRQCHK; " : "");
        emit_goto(d->target); fprintf(o, " } "); return; }
    case 0xE3: fprintf(o, "if (!%s) { ", d->adsz == 16 ? "(ecx & 0xFFFF)" : "ecx"); emit_goto(d->target); fprintf(o, " } "); return;
    case 0xE4: case 0xE5: reg_wr(0, op == 0xE4 ? 8 : os, sf("rt_in(0x%x, %d)", d->imm & 0xFF, op == 0xE4 ? 1 : os / 8)); return;
    case 0xE6: case 0xE7: fprintf(o, "rt_out(0x%x, %s, %d); ", d->imm & 0xFF, reg_rd(0, op == 0xE6 ? 8 : os), op == 0xE6 ? 1 : os / 8);
        return;
    case 0xEC: case 0xED: reg_wr(0, op == 0xEC ? 8 : os, sf("rt_in(edx & 0xFFFF, %d)", op == 0xEC ? 1 : os / 8)); return;
    case 0xEE: case 0xEF: fprintf(o, "rt_out(edx & 0xFFFF, %s, %d); ", reg_rd(0, op == 0xEE ? 8 : os), op == 0xEE ? 1 : os / 8); return;
    case 0xE8: fn_name(fn, d->target);
        if (!is_code32(d->target)) { unimpl(d, "call outside code"); return; }
        fprintf(o, "IRQCHK; CALL(%s, 0x%xu); ", fn, next); return;
    case 0xE9: case 0xEB: if (d->target <= d->addr) fprintf(o, "IRQCHK; "); emit_goto(d->target); fprintf(o, " "); return;
    /* far calls and jumps: the target is selector base + offset (RETF pops CS again) */
    case 0x9A: fprintf(o, "esp -= 4; WR32(esp, R.sel[1]); IRQCHK; CALLI(rt_far(0x%xu, 0x%xu), 0x%xu); ", d->imm2, d->imm, next); return;
    case 0xEA: fprintf(o, "TAILI(rt_far(0x%xu, 0x%xu)); ", d->imm2, d->imm); return;
    case 0xF4: fprintf(o, "SAVE; rt_hlt(); LOAD; "); return;
    case 0xF5: fprintf(o, "SETFLAGS(FLAGS_ ^ 1u); "); return;
    case 0xF8: fprintf(o, "SETFLAGS(FLAGS_ & ~1u); "); return;
    case 0xF9: fprintf(o, "SETFLAGS(FLAGS_ | 1u); "); return;
    case 0xFA: fprintf(o, "R.iflag = 0; "); return;
    case 0xFB: fprintf(o, "R.iflag = 1; IRQCHK; "); return;
    case 0xFC: fprintf(o, "R.df = 0; "); return;
    case 0xFD: fprintf(o, "R.df = 1; "); return;
    case 0xF6: case 0xF7: emit_unary_group(d, op, os); return;
    case 0xFE: case 0xFF: if (emit_group5(d, op, os, next)) return;
        break;
    /* ---- 0F xx ---- */
    case 0x100: case 0x101: unimpl(d, "system 0F00/01"); return;
    case 0x102: case 0x103: rm_prep(d);
        fprintf(o, "int ok; uint32_t v = %s(%s, &ok); if (ok) { ", op == 0x102 ? "rt_lar" : "rt_lsl", rm_rd(d, 16));
        reg_wr(d->reg, os, "v");
        fprintf(o, "} SETFLAGS((FLAGS_ & ~0x40u) | (ok ? 0x40u : 0)); "); return;
    case 0x106: case 0x108: case 0x109: case 0x10B: return;
    case 0x120: case 0x121: case 0x122: case 0x123: unimpl(d, "mov cr/dr"); return;
    case 0x131: fprintf(o, "{ uint64_t t = rt_rdtsc(); eax = (uint32_t)t; edx = (uint32_t)(t >> 32); } "); return;
    case 0x1A2: fprintf(o, "SAVE; rt_cpuid(); LOAD; "); return;
    case 0x1A3: case 0x1AB: case 0x1B3: case 0x1BB: case 0x1BA: if (emit_bit_test(d, op, os)) return;
        break;
    case 0x1A4: case 0x1A5: case 0x1AC: case 0x1AD: emit_double_shift(d, op, os); return;
    case 0x1B0: case 0x1B1: unimpl(d, "cmpxchg"); return;
    case 0x1B6: case 0x1B7: case 0x1BE: case 0x1BF: {
        int from = (op & 1) ? 16 : 8, sx = op >= 0x1BE; rm_prep(d);
        const char *v = rm_rd(d, from);
        reg_wr(d->reg, os, sx ? sf("%s(%s)", from == 8 ? "SX8" : "SX16", v) : v); return; }
    case 0x1BC: case 0x1BD: { rm_prep(d);
        fprintf(o, "uint32_t v = %s; if (!v) SETFLAGS(FLAGS_ | 0x40u); else { uint32_t i = %s; ", rm_rd(d, os),
                op == 0x1BC ? "0; while (!((v >> i) & 1)) i++" : sf("%d; while (!((v >> i) & 1)) i--", os - 1));
        reg_wr(d->reg, os, "i"); fprintf(o, "SETFLAGS(FLAGS_ & ~0x40u); } "); return; }
    case 0x1C0: case 0x1C1: { int s = op == 0x1C0 ? 8 : os; rm_prep(d);
        fprintf(o, "uint32_t a = %s, b = %s; uint32_t r = (a + b) & %s; fop = FOP(K_ADD, %d); fa = a; fb = b; fr = r; ", rm_rd(d, s),
                reg_rd(d->reg, s), mask(s), szi(s));
        reg_wr(d->reg, s, "a"); rm_wr(d, s, "r"); return; }
    case 0x1C8: case 0x1C9: case 0x1CA: case 0x1CB: case 0x1CC: case 0x1CD: case 0x1CE: case 0x1CF:
        fprintf(o, "{ uint32_t v = %s; %s = (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24); } ", R32[op & 7],
                R32[op & 7]);
        return;
    }
    if (op >= 0x190 && op <= 0x19F) { rm_prep(d); rm_wr(d, 8, sf("(uint32_t)CC(%d)", op & 15)); return; }
    unimpl(d, "opcode");
}

static int cmp_ins(const void *a, const void *b) {
    uint32_t x = ((const insn_t *)a)->addr, y = ((const insn_t *)b)->addr;
    return x < y ? -1 : x > y;
}
static int cmp_u32(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }
static uint8_t *is_label;

static long emit_function(uint32_t e, body_t *b) {
    cur_body = b;
    body_of(e, b, 0);
    qsort(b->ins, b->n, sizeof(insn_t), cmp_ins);
    cur_entry = e;
    fn_uses_ds = 0;
    for (int i = 0; i < b->n; i++) { const insn_t *d = &b->ins[i];
        if ((d->op == 0x8E && d->reg == 3) || d->op == 0x1F || d->op == 0xC5) fn_uses_ds = 1; }
    for (int i = 0; i < b->labels.n; i++) is_label[b->labels.v[i]] = 1;
    /* fall-throughs that don't land on the next emitted instruction need labels too */
    for (int i = 0; i < b->n; i++) {
        const insn_t *d = &b->ins[i]; int c = cflow(d);
        if (c == CF_JMP || c == CF_JMPI || c == CF_RET || c == CF_STOP || d->bad) continue;
        if (i + 1 < b->n && b->ins[i + 1].addr == d->next) continue;
        if (!is_entry[d->next] || d->next == e) is_label[d->next] = 1;
    }
    char fn[40]; fn_name(fn, e);
    fprintf(o, "uint32_t %s(void) {\n    DECL; LOAD; R.cur = 0x%xu;\n", fn, e + addr_bias);
    if (b->n && b->ins[0].addr != e) { is_label[e] = 1; fprintf(o, "    goto L_%06x;\n", e); }
    for (int i = 0; i < b->n; i++) {
        const insn_t *d = &b->ins[i];
        if (i > 0 && b->ins[i - 1].addr == d->addr) continue;   /* (duplicates cannot happen; safety) */
        if (is_label[d->addr]) fprintf(o, "L_%06x:\n", d->addr);
        fprintf(o, "    /*%06x*/ { ", d->addr);
        int fi = fix_at(d->addr);
        if (fi < 0) emit_insn(d);
        else if (fx[fi].kind == FX_BEFORE) { fprintf(o, "SAVE; %s(); LOAD; ", fx[fi].name); emit_insn(d); }
        else if (fx[fi].kind == FX_CALL) fprintf(o, "SAVE; %s(); LOAD; ", fx[fi].name);
        else if (fx[fi].kind == FX_GUARD) { fprintf(o, "SAVE; if (%s()) RET(%d); ", fx[fi].name, fx[fi].n); emit_insn(d); }
        else if (fx[fi].kind == FX_CCALL) {
            if (d->op != 0xE8) die("fixes: ccall at %#x is not a CALL\n", d->addr);
            fprintf(o, "SAVE; %s(0x%xu, 0x%xu); LOAD; ", fx[fi].name, d->target + SHIFT, d->next + SHIFT);
        }
        else fprintf(o, "SAVE; %s(); LOAD; RET(%d); ", fx[fi].name, fx[fi].n);
        fprintf(o, "}\n");
        int c = cflow(d);
        if (c == CF_JMP || c == CF_JMPI || c == CF_RET || c == CF_STOP || d->bad) continue;
        if (i + 1 < b->n && b->ins[i + 1].addr == d->next) continue;
        fprintf(o, "    "); emit_goto(d->next); fprintf(o, "\n");
    }
    /* clear label marks */
    for (int i = 0; i < b->labels.n; i++) is_label[b->labels.v[i]] = 0;
    for (int i = 0; i < b->n; i++) if (b->ins[i].next < IMGSZ) is_label[b->ins[i].next] = 0;
    is_label[e] = 0;
    fprintf(o, "}\n\n");
    return b->n;
}

/* HMIDRV.386: a list of drivers, each a name ("xxx.com"), its size 0x24 bytes after the name and
 * its code 0x30 bytes after it, starting with a JMP. Each becomes a module m<k>_<offset>. */
static const char *drivers;
static int emit_modules(const char *path, const char *out, body_t *b, long *nfun) {
    FILE *f = fopen(path, "rb"); if (!f) { fprintf(stderr, "no driver file %s\n", path); return 0; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(n); if (fread(d, 1, n, f) != (size_t)n) die("read %s failed\n", path); fclose(f);
    char p2[1024]; snprintf(p2, sizeof p2, "%s/gen_mod.c", out); o = fopen(p2, "w");
    fprintf(o, "#include \"funcs.h\"\n/* sound drivers from the player's HMIDRV.386 */\n\n");
    FILE *tb = fopen(sf("%s/modules.c", out), "w");
    fprintf(tb, "#include \"funcs.h\"\n");
    int nm = 0; char list[8192] = ""; int ll = 0;
    mod_mode = 1; addr_bias = 0;
    for (long p = 0; p + 0x40 < n; p++) {
        int k = 0;
        while (k < 12 && p + k < n && ((d[p + k] >= 'a' && d[p + k] <= 'z') || (d[p + k] >= '0' && d[p + k] <= '9') || d[p + k] == '_')) k++;
        if (k < 2 || memcmp(d + p + k, ".com", 5) || (p > 0 && d[p - 1] >= 'a' && d[p - 1] <= 'z')) continue;
        uint32_t size; memcpy(&size, d + p + 0x24, 4);
        long code = p + 0x30;
        /* our hardware is a Sound Blaster 16: its drivers (sb, sw) and the tr ones the game loads with them */
        if (!(d[p] == 's' && (d[p + 1] == 'b' || d[p + 1] == 'w')) && !(d[p] == 't' && d[p + 1] == 'r')) continue;
        if (size < 0x100 || size > 0xF000 || code + (long)size > n || d[code] != 0xE9) continue;
        /* the module occupies offsets 0..size of the image while it is recompiled */
        memset(img, 0, 0x10000); memcpy(img, d + code, size);
        memset(is_entry, 0, IMGSZ); memset(covered, 0, IMGSZ); entries.n = 0; worklist.n = 0;
        obj_saved_n = nobj; memcpy(obj_saved, obj, sizeof obj);
        nobj = 1; obj[0].base = 0; obj[0].vsize = size; obj[0].flags = 0x2045;
        add_entry(0, "module");
        /* function addresses the driver keeps in tables: any 32-bit value that is a code offset */
        /* (only in the data before the code the entry jump leads to, where the function table is) */
        uint32_t data_end = 5 + (img[1] | img[2] << 8); if (data_end > size) data_end = size;
        for (uint32_t i = 0; i + 4 <= data_end; i++) {
            uint32_t v;
            memcpy(&v, img + i, 4);
            if (v >= 0x10 && v < size) {
                insn_t t;
                if (decode(v, &t)) add_entry(v, "module table");
            }
        }
        while (worklist.n) { uint32_t e = worklist.v[--worklist.n]; body_of(e, b, 1); }
        qsort(entries.v, entries.n, 4, cmp_u32);
        snprintf(fn_pfx, sizeof fn_pfx, "m%d_", nm);
        for (int i = 0; i < entries.n; i++) fprintf(o, "uint32_t m%d_%06x(void);\n", nm, entries.v[i]);
        for (int i = 0; i < entries.n; i++) *nfun += emit_function(entries.v[i], b) ? 1 : 0;
        fprintf(tb, "static const uint32_t m%d_addr[] = {", nm);
        for (int i = 0; i < entries.n; i++) fprintf(tb, "0x%x,", entries.v[i]);
        fprintf(tb, "};\n");
        for (int i = 0; i < entries.n; i++) fprintf(tb, "uint32_t m%d_%06x(void);\n", nm, entries.v[i]);
        fprintf(tb, "static const gfn m%d_ptr[] = {", nm);
        for (int i = 0; i < entries.n; i++) fprintf(tb, "m%d_%06x,", nm, entries.v[i]);
        fprintf(tb, "};\nstatic const uint8_t m%d_head[] = {", nm);
        for (uint32_t i = 0; i < size; i++) fprintf(tb, "%u,%s", img[i], i % 32 == 31 ? "\n" : "");
        fprintf(tb, "};\n");
        ll += snprintf(list + ll, sizeof list - ll, "    { \"%.*s\", %u, %d, m%d_addr, m%d_ptr, m%d_head },\n", k, (char *)d + p, size,
                       entries.n, nm, nm, nm);
        nobj = obj_saved_n; memcpy(obj, obj_saved, sizeof obj);
        nm++;
    }
    fprintf(tb, "const tg_module_t tg_modules[] = {\n%s    { 0 } };\nconst int tg_nmodules = %d;\n", list, nm);
    fclose(tb); fclose(o);
    mod_mode = 0; addr_bias = SHIFT; strcpy(fn_pfx, "f_");
    free(d);
    fprintf(stderr, "sound driver modules: %d\n", nm);
    return nm;
}

int main(int argc, char **argv) {
    const char *pos[2] = { 0 }, *extra = NULL, *fixes = NULL; int np = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-e") && i + 1 < argc) extra = argv[++i];
        else if (!strcmp(argv[i], "-f") && i + 1 < argc) fixes = argv[++i];
        else if (!strcmp(argv[i], "-d") && i + 1 < argc) drivers = argv[++i];
        else if (np < 2) pos[np++] = argv[i];
    }
    if (np < 2) die("usage: tgrc REL586.EXE OUTDIR [-f fixes.txt] [-e extra-entries.txt]\n");
    load_le(pos[0]);
    if (fixes) load_fixes(fixes);
    const char *out = pos[1];
    is_entry = calloc(IMGSZ, 1);
    covered = calloc(IMGSZ, 1);
    site_used = calloc(IMGSZ, 1);
    mark = calloc(IMGSZ, 4);
    is_label = calloc(IMGSZ, 1);
    ifs_flags = calloc(IMGSZ, 1);
    for (int i = 0; i < nobj; i++) fprintf(stderr, "object %d: %#x size %#x %s%s\n", i + 1, obj[i].base, obj[i].vsize, (obj[i].flags & 4) ? "code" : "data", (obj[i].flags & 0x2000) ? "" : " (16-bit)");
    add_entry(entry_eip, "entry");
    /* function pointers stored in data */
    long data_ptrs = 0;
    for (uint32_t a = 0; a < IMGSZ; a++) if (fix_kind[a] == 7 || fix_kind[a] == 6) {
        int so = obj_of(a); if (so < 0 || (obj[so].flags & 4)) continue;
        if (is_code32(fix_tgt[a])) { add_entry(fix_tgt[a], "data"); data_ptrs++; site_used[a] = 1; }
    }
    if (extra) {
        FILE *f = fopen(extra, "r");
        if (f) {
            char line[64];
            while (fgets(line, sizeof line, f)) {
                uint32_t a = strtoul(line, NULL, 16);
                if (a >= SHIFT) a -= SHIFT;
                add_entry(a, "extra");
            }
            fclose(f);
        }
    }
    body_t b = { 0 };
    while (worklist.n) { uint32_t e = worklist.v[--worklist.n]; body_of(e, &b, 1); }
    /* code fixups nothing explained: probably tables reached through a register; make them entries */
    long unexplained = 0;
    for (int round = 0; round < 4; round++) {
        long added = 0;
        for (uint32_t a = 0; a < IMGSZ; a++) if (fix_kind[a] == 7 && !site_used[a]) {
            int so = obj_of(a); if (so < 0 || !(obj[so].flags & 4)) continue;
            if (covered[a]) continue;          /* inside an instruction we decoded (e.g. a disp) */
            if (!is_code32(fix_tgt[a])) continue;
            if (round == 0) unexplained++;
            site_used[a] = 1; if (!is_entry[fix_tgt[a]]) { add_entry(fix_tgt[a], "code-fixup"); added++; }
        }
        while (worklist.n) { uint32_t e = worklist.v[--worklist.n]; body_of(e, &b, 1); }
        if (!added) break;
    }
    qsort(entries.v, entries.n, 4, cmp_u32);
    /* coverage */
    long code_bytes = 0, cov = 0;
    for (int i = 0; i < nobj; i++) if ((obj[i].flags & 4) && (obj[i].flags & 0x2000)) {
        code_bytes += obj[i].vsize;
        for (uint32_t a = obj[i].base; a < obj[i].base + obj[i].vsize; a++) cov += covered[a];
    }
    /* emit */
    char path[1024];
    snprintf(path, sizeof path, "%s/funcs.h", out); o = fopen(path, "w"); if (!o) die("cannot write %s\n", path);
    fprintf(o, "/* generated by tgrc from the player's REL586.EXE: do not distribute */\n#include \"rt.h\"\n#include <math.h>\n#define TG_FILE_SIZE %uu\n#define TG_FILE_CRC 0x%08xu\n#define TG_ENTRY 0x%xu\n",
            file_size, file_crc, entry_eip + SHIFT);
    for (int i = 0; i < entries.n; i++) fprintf(o, "uint32_t f_%06x(void);\n", entries.v[i]);
    for (int i = 0; i < nfx; i++) fprintf(o, "%s %s(%s);\n", fx[i].kind == FX_GUARD ? "int" : "void", fx[i].name, fx[i].kind == FX_CCALL ? "uint32_t, uint32_t" : "void");
    fclose(o);
    snprintf(path, sizeof path, "%s/table.c", out); o = fopen(path, "w");
    fprintf(o, "#include \"funcs.h\"\nconst uint32_t tg_nfuncs = %d;\nconst uint32_t tg_func_addr[] = {\n", entries.n);
    for (int i = 0; i < entries.n; i++) fprintf(o, "0x%xu,%s", entries.v[i] + SHIFT, i % 8 == 7 ? "\n" : "");
    fprintf(o, "};\nconst gfn tg_func_ptr[] = {\n");
    for (int i = 0; i < entries.n; i++) fprintf(o, "f_%06x,%s", entries.v[i], i % 8 == 7 ? "\n" : "");
    fprintf(o, "};\nconst uint32_t tg_file_size = TG_FILE_SIZE, tg_file_crc = TG_FILE_CRC, tg_entry = TG_ENTRY;\n");
    fclose(o);
    int nfiles = 0; long lines = 0, total_ins = 0; o = NULL;
    for (int i = 0; i < entries.n; i++) {
        if (!o || lines > 12000) {
            if (o) fclose(o);
            snprintf(path, sizeof path, "%s/gen_%03d.c", out, nfiles++); o = fopen(path, "w"); if (!o) die("cannot write %s\n", path);
            fprintf(o, "#include \"funcs.h\"\n\n"); lines = 0;
        }
        long n = emit_function(entries.v[i], &b); lines += n + 4; total_ins += n;
    }
    if (o) fclose(o);
    snprintf(path, sizeof path, "%s/report.txt", out); FILE *r = fopen(path, "w");
    fprintf(r, "file size %u crc %08x entry %#x\n", file_size, file_crc, entry_eip);
    fprintf(r, "entries %d (from data pointers %ld), unexplained code fixups %ld\n", entries.n, data_ptrs, unexplained);
    fprintf(r, "32-bit code bytes %ld, covered %ld (%.1f%%)\n", code_bytes, cov, 100.0 * cov / code_bytes);
    fprintf(r, "emitted instructions %ld (with duplicates), undecodable stops %ld, unimplemented sites %ld\n", total_ins, n_bad, n_unimpl);
    for (int k = 0; k < 0x200; k++) if (unimpl_count[k]) fprintf(r, "  unimplemented opcode %s%02x: %ld\n", k >= 0x100 ? "0F " : "", k & 0xFF, unimpl_count[k]);
    /* uncovered runs, largest first (top 40) */
    fprintf(r, "uncovered code runs (>= 16 bytes):\n");
    for (int i = 0; i < nobj; i++) if ((obj[i].flags & 4) && (obj[i].flags & 0x2000)) {
        uint32_t a = obj[i].base, end = obj[i].base + obj[i].vsize;
        while (a < end) { if (covered[a]) { a++; continue; } uint32_t s = a; while (a < end && !covered[a]) a++;
            int zeros = 1; for (uint32_t k = s; k < a; k++) if (img[k] && img[k] != 0x90 && img[k] != 0xCC) { zeros = 0; break; }
            if (a - s >= 16 && !zeros) fprintf(r, "  %#x..%#x (%u bytes)\n", s, a, a - s); }
    }
    fclose(r);
    fprintf(stderr, "entries %d, files %d, instructions %ld, coverage %.1f%%, unimplemented %ld, undecodable %ld, unexplained fixups %ld\n",
            entries.n, nfiles, total_ins, 100.0 * cov / code_bytes, n_unimpl, n_bad, unexplained);
    long mod_funcs = 0, u0 = n_unimpl;
    if (drivers) emit_modules(drivers, out, &b, &mod_funcs);
    else {
        FILE *tb = fopen(sf("%s/modules.c", out), "w");
        fprintf(tb, "#include \"funcs.h\"\nconst tg_module_t tg_modules[] = { { 0 } };\nconst int tg_nmodules = 0;\n");
        fclose(tb);
    }
    if (drivers) fprintf(stderr, "sound driver functions %ld, unimplemented %ld\n", mod_funcs, n_unimpl - u0);
    return 0;
}
