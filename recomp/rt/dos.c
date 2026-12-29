/* DOS (INT 21h), DPMI (INT 31h) and the other software interrupts the game calls */
#include "rtint.h"
#include "dos.h"
#include "machine.h"
#include "game.h"
#include "video.h"
#include "input.h"
#include "savestate.h"
/* ---------- DOS paths ---------- */
#ifndef _WIN32
/* case-insensitive lookup of each path component (the game's names are DOS upper case) */
void ci_fix(char *path) {
    char out[1024] = ""; char *save, *tok; char tmp[1024]; snprintf(tmp, sizeof tmp, "%s", path);
    int abs_ = tmp[0] == '/'; if (abs_) strcpy(out, "/");
    for (tok = strtok_r(tmp, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
        char cand[1024]; snprintf(cand, sizeof cand, "%s%s%s", out, (out[0] && out[strlen(out) - 1] != '/') ? "/" : "", tok);
        struct stat st;
        if (stat(cand, &st) != 0) {
            DIR *d = opendir(out[0] ? out : "."); struct dirent *e;
            if (d) {
                while ((e = readdir(d))) if (!strcasecmp(e->d_name, tok)) {
                    snprintf(cand, sizeof cand, "%s%s%s", out, (out[0] && out[strlen(out) - 1] != '/') ? "/" : "", e->d_name);
                    break;
                }
                closedir(d);
            }
        }
        snprintf(out, sizeof out, "%s", cand);
    }
    strcpy(path, out);
}
#else
#endif
static void host_path(uint32_t dosptr, char *out, size_t outsz) {
    const char *p = (const char *)M + dosptr;
    if (p[0] && p[1] == ':') p += 2;
    char tmp[512]; size_t j = 0;
    while (*p && j < sizeof tmp - 1) { tmp[j++] = (*p == '/' || *p == '\\') ? '\x01' : *p; p++; }
    tmp[j] = 0;
    snprintf(out, outsz, "%s", gamedir);
    char *save, *tok = strtok_r(tmp, "\x01", &save); int first = 1;
    while (tok) {
        if (strcmp(tok, ".") && !(first && !strcasecmp(tok, "TOPGUN"))) {
            size_t l = strlen(out);
            snprintf(out + l, outsz - l, PSEP "%s", tok);
        }
        first = 0; tok = strtok_r(NULL, "\x01", &save);
    }
#ifndef _WIN32
    ci_fix(out);
#endif
    struct stat st;
    /* The CD drive (any drive but C:) holds whichever disc the game wants, so it never asks for a
     * swap: disc 1's files are the game folder, disc 2's its CD2 folder. The game picks the disc by
     * theater (0x181073): 0-1 disc 1, 2-3 disc 2, 4-5 the disc already in (0x1812ec). */
    const char *dp = (const char *)M + dosptr;
    if (dp[0] && dp[1] == ':' && toupper((unsigned char)dp[0]) != 'C' && game_build) {
        int theater = G8(A(0x181073)), disc = theater == 2 || theater == 3 ? 2 : theater >= 4 ? G8(A(0x1812ec)) : 1;
        disc = env_int(ENV_DEBUG_DISC, disc);
        if (disc == 2) {
            char alt[1100]; size_t gl = strlen(gamedir);
            snprintf(alt, sizeof alt, "%s" PSEP "CD2%s", gamedir, out + gl);
#ifndef _WIN32
            ci_fix(alt);
#endif
            if (stat(alt, &st) == 0) snprintf(out, outsz, "%s", alt);
        }
    }
    const char *base = strrchr(out, PSEP[0]);
    if (env_on(ENV_INI) && base && !strcasecmp(base + 1, "TOPGUN.INI")) snprintf(out, outsz, "%s", env_str(ENV_INI));
    /* the resource zip with the "EXIT" main-menu label (setup/menufix.c makes it at install) */
    if (base && !strcasecmp(base + 1, "TOPGUN.RES") && !env_on(ENV_NO_DATA_FIXES)) {
        char alt[1100]; snprintf(alt, sizeof alt, "%.*s" PSEP "TOPGUN_TGVM.RES", (int)(base - out), out);
        if (stat(alt, &st) == 0) snprintf(out, outsz, "%s", alt);
    }
}

/* Mods: a file in the mods folder next to the program, at the same path as in the game folder
 * (mods\MUSIC\CUBA.SNG for game\MUSIC\CUBA.SNG; disc 2's files without CD2), is read instead
 * of the game's own. Only for reading; the game's own files are never changed. */
static void mod_path(char *hp, size_t sz) {
    size_t gl = strlen(gamedir);
    if (strncmp(hp, gamedir, gl) || !hp[gl]) return;
    const char *rel = hp + gl;
    if (!strncasecmp(rel, PSEP "CD2" PSEP, 5)) rel += 4;
    char alt[1100]; snprintf(alt, sizeof alt, "%s" PSEP "mods%s", data_dir, rel);
#ifndef _WIN32
    ci_fix(alt);
#endif
    struct stat st;
    if (stat(alt, &st) == 0 && S_ISREG(st.st_mode)) {
        static int n; if (n++ < 50) lg("  mod: %s\n", alt);
        snprintf(hp, sz, "%s", alt);
    }
}

/* ---------- INT 21h ---------- */
static uint32_t dos_next_para = 0x2000, dta = 0x80;
static int dos_handles[64];
static char dos_paths[64][1024];               /* the host path of each open handle (savestate.c) */
#ifdef _WIN32
static struct { HANDLE h; int attr; int used; } finds[16];
static int find_fill(int slot, WIN32_FIND_DATAA *fd) {
    do {
        if (fd->cFileName[0] == '.') continue;
        int dir = (fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (dir && !(finds[slot].attr & 0x10)) continue;
        uint8_t *d = M + dta; d[0] = slot; d[0x15] = dir ? 0x10 : 0x20;
        FILETIME lt; WORD fdate, ftime; FileTimeToLocalFileTime(&fd->ftLastWriteTime, &lt); FileTimeToDosDateTime(&lt, &fdate, &ftime);
        memcpy(d + 0x16, &ftime, 2); memcpy(d + 0x18, &fdate, 2); memcpy(d + 0x1A, &fd->nFileSizeLow, 4);
        memset(d + 0x1E, 0, 13);
        const char *nm = fd->cAlternateFileName[0] ? fd->cAlternateFileName : fd->cFileName;
        if (!_stricmp(fd->cFileName, "TOPGUN_TGVM.RES")) nm = "TOPGUN.RES";   /* the menu-label copy stands in for it */
        for (int k = 0; k < 12 && nm[k]; k++) d[0x1E + k] = toupper((unsigned char)nm[k]);
        return 1;
    } while (FindNextFileA(finds[slot].h, fd));
    FindClose(finds[slot].h); finds[slot].used = 0; return 0;
}
static int dos_findfirst(const char *hp, int attr) {
    int slot = 0; while (slot < 15 && finds[slot].used) slot++;
    if (finds[slot].used) { FindClose(finds[slot].h); finds[slot].used = 0; }
    WIN32_FIND_DATAA fd; finds[slot].attr = attr; finds[slot].h = FindFirstFileA(hp, &fd);
    if (finds[slot].h == INVALID_HANDLE_VALUE) return 0;
    finds[slot].used = 1; return find_fill(slot, &fd);
}
static int dos_findnext(void) {
    int slot = G8(dta) & 15; WIN32_FIND_DATAA fd;
    if (finds[slot].used && FindNextFileA(finds[slot].h, &fd)) return find_fill(slot, &fd);
    if (finds[slot].used) { FindClose(finds[slot].h); finds[slot].used = 0; }
    return 0;
}
#else
static struct { char dir[1024], pat[64]; DIR *d; int attr, used; } finds[16];
static int find_fill(int slot) {
    struct dirent *e;
    while ((e = readdir(finds[slot].d))) {
        if (e->d_name[0] == '.') continue;
        if (fnmatch(finds[slot].pat, e->d_name, FNM_CASEFOLD)) continue;
        char full[1100]; snprintf(full, sizeof full, "%s/%s", finds[slot].dir, e->d_name); struct stat st; if (stat(full, &st)) continue;
        int dir = S_ISDIR(st.st_mode); if (dir && !(finds[slot].attr & 0x10)) continue;
        uint8_t *d = M + dta; d[0] = slot; d[0x15] = dir ? 0x10 : 0x20;
        uint32_t sz = (uint32_t)st.st_size; memset(d + 0x16, 0, 4); memcpy(d + 0x1A, &sz, 4); memset(d + 0x1E, 0, 13);
        for (int k = 0; k < 12 && e->d_name[k]; k++) d[0x1E + k] = toupper((unsigned char)e->d_name[k]);
        return 1;
    }
    closedir(finds[slot].d); finds[slot].used = 0; return 0;
}
static int dos_findfirst(const char *hp, int attr) {
    int slot = 0; while (slot < 15 && finds[slot].used) slot++;
    if (finds[slot].used) { closedir(finds[slot].d); finds[slot].used = 0; }
    const char *sl = strrchr(hp, '/'); if (!sl) return 0;
    snprintf(finds[slot].dir, sizeof finds[slot].dir, "%.*s", (int)(sl - hp), hp);
    snprintf(finds[slot].pat, sizeof finds[slot].pat, "%s", sl + 1);
    if (!strcmp(finds[slot].pat, "*.*")) strcpy(finds[slot].pat, "*");
    ci_fix(finds[slot].dir);
    finds[slot].d = opendir(finds[slot].dir); if (!finds[slot].d) return 0;
    finds[slot].attr = attr; finds[slot].used = 1; return find_fill(slot);
}
static int dos_findnext(void) { int slot = G8(dta) & 15; return finds[slot].used ? find_fill(slot) : 0; }
#endif

/* UIROOMS.DAT: the in-flight pause menu has "ESCKEY 0"; map Esc to its CONTINUE action */
static void patch_read(uint8_t *buf, int n) {
    static const char from[] = "#S_MAIN\r\nMOUSE_OFF\r\nNEW\r\nDEF_CURS simcurs.bm 25 25\r\nESCKEY  0\r\n";
    static const char to[]   = "#S_MAI\r\nMOUSE_OFF\r\nNEW\r\nDEF_CURS simcurs.bm 25 25\r\nESCKEY 206\r\n";
    int len = sizeof from - 1;
    if (env_on(ENV_NO_DATA_FIXES)) return;
    for (int i = 0; i + len <= n; i++) {
        uint8_t *p = memchr(buf + i, '#', n - len - i + 1); if (!p) return;
        i = (int)(p - buf);
        if (!memcmp(p, from, len)) { memcpy(p, to, len); return; }
    }
}
static void int21(void) {
    uint32_t ah = AH; char hp[1024];
    uint32_t edx_lin = R.sbase[3] + R.r[EDX];
    switch (ah) {
    case 0x02: case 0x09: return;
    case 0x30: set16(EAX, 0x0006); set16(EBX, 0); set16(ECX, 0); cf(0); return;
    case 0x19: setAL(2); return;
    case 0x0E: setAL(26); return;
    case 0x1A: dta = edx_lin; return;
    case 0x2F: R.r[EBX] = dta; return;
    case 0x25: vec_set(AL, R.sel[3], R.r[EDX]); lg("  DOS set vector %02x -> %04x:%#x\n", AL, R.sel[3], R.r[EDX]); return;   /* DS:EDX */
    case 0x35: R.r[EBX] = ivt[AL].off; rt_load_seg(0, ivt[AL].sel); return;
    case 0x2C: {   /* time of day: seconds and hundredths from one clock (the menus time themselves by it) */
#ifdef _WIN32
        SYSTEMTIME st; GetLocalTime(&st);
        set16(ECX, (st.wHour << 8) | st.wMinute); set16(EDX, (st.wSecond << 8) | (st.wMilliseconds / 10));
#else
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); struct tm *lt = localtime(&ts.tv_sec);
        set16(ECX, (lt->tm_hour << 8) | lt->tm_min); set16(EDX, (lt->tm_sec << 8) | (int)(ts.tv_nsec / 10000000));
#endif
        return; }
    case 0x2A: { time_t tt = time(NULL); struct tm *lt = localtime(&tt);
        set16(ECX, lt->tm_year + 1900); set16(EDX, ((lt->tm_mon + 1) << 8) | lt->tm_mday); setAL(lt->tm_wday); return; }
    case 0x47: strcpy((char *)M + R.sbase[3] + R.r[ESI], "TOPGUN"); cf(0); return;
    case 0x3B: cf(0); return;
    case 0x3D: case 0x3C: {
        host_path(edx_lin, hp, sizeof hp);
        if (ah == 0x3D && (AL & 3) == 0) mod_path(hp, sizeof hp);   /* reading: a file in mods\ takes the place of the game's */
        int fl = ah == 0x3C ? (O_RDWR | O_CREAT | O_TRUNC) : ((AL & 3) == 0 ? O_RDONLY : (AL & 3) == 1 ? O_WRONLY : O_RDWR);
        int fd = open(hp, fl | _O_BINARY, 0644);
        lg("  DOS %s '%s' -> %s\n", ah == 0x3C ? "create" : "open", (char *)M + edx_lin, fd < 0 ? "missing" : "ok");
        if (fd < 0) { set16(EAX, 2); cf(1); return; }
        int h = 5; while (h < 63 && dos_handles[h]) h++;
        dos_handles[h] = fd + 1; snprintf(dos_paths[h], sizeof dos_paths[h], "%s", hp); set16(EAX, h); cf(0); return; }
    case 0x3E: { int h = BX; if (h < 64 && dos_handles[h]) { close(dos_handles[h] - 1); dos_handles[h] = 0; } cf(0); return; }
    case 0x3F: { int h = BX; uint32_t n = R.r[ECX];
        if (h < 64 && dos_handles[h]) {
            int r = (int)read(dos_handles[h] - 1, M + edx_lin, n);
            R.r[EAX] = r < 0 ? 0 : r;
            cf(r < 0);
            if (r > 0) patch_read(M + edx_lin, r);
        }
        else if (h == 0) { R.r[EAX] = 0; cf(0); }
        else { set16(EAX, 6); cf(1); }
        return; }
    case 0x40: { int h = BX; uint32_t n = R.r[ECX];
        if (h == 1 || h == 2) { lg("  DOS write(%d): %.*s\n", h, (int)n, (char *)M + edx_lin); R.r[EAX] = n; cf(0); return; }
        if (h < 64 && dos_handles[h] && n == 0) {
            /* DOS: writing 0 bytes cuts the file at the current position. The C library's fopen "wb"
             * on an existing file opens it and does this; without it debrief.dat kept the previous
             * mission's events, and the debrief counted the old "aircraft crashed" as this mission's. */
            int fd = dos_handles[h] - 1; long pos = (long)lseek(fd, 0, SEEK_CUR);
#ifdef _WIN32
            int r = pos < 0 ? -1 : _chsize(fd, pos);
#else
            int r = pos < 0 ? -1 : ftruncate(fd, pos);
#endif
            R.r[EAX] &= ~0xFFFFu; cf(r < 0); return; }
        if (h < 64 && dos_handles[h]) {
            int r = (int)write(dos_handles[h] - 1, M + edx_lin, n);
            R.r[EAX] = r < 0 ? 0 : r;
            cf(r < 0);
            return;
        }
        set16(EAX, 6); cf(1); return; }
    case 0x42: { int h = BX; long off = (long)(int32_t)((CX << 16) | DX);
        if (h < 64 && dos_handles[h]) {
            long r = (long)lseek(dos_handles[h] - 1, off, AL);
            set16(EAX, r & 0xFFFF);
            set16(EDX, (r >> 16) & 0xFFFF);
            cf(r < 0);
        }
        else { set16(EAX, 6); cf(1); }
        return; }
    case 0x44: if (AL == 0) { int h = BX; set16(EDX, h <= 2 ? 0x80D3 : 0x0002); } cf(0); return;
    case 0x43: { host_path(edx_lin, hp, sizeof hp); struct stat st; int ok = stat(hp, &st) == 0;
        lg("  DOS attrib '%s' -> %s\n", (char *)M + edx_lin, ok ? "exists" : "missing");
        if (!ok) { set16(EAX, 2); cf(1); } else { set16(ECX, S_ISDIR(st.st_mode) ? 0x10 : 0x20); cf(0); } return; }
    case 0x4E: { host_path(edx_lin, hp, sizeof hp); int ok = dos_findfirst(hp, CX);
        lg("  DOS findfirst '%s' -> %s\n", (char *)M + edx_lin, ok ? (char *)M + dta + 0x1E : "none");
        if (!ok) { set16(EAX, 18); cf(1); } else cf(0); return; }
    case 0x4F: { int ok = dos_findnext(); if (!ok) { set16(EAX, 18); cf(1); } else cf(0); return; }
    case 0x48: { uint32_t paras = BX; set16(EAX, dos_next_para); dos_next_para += paras; cf(0); return; }
    case 0x4A: case 0x49: cf(0); return;
    case 0x41: set16(EAX, 2); cf(1); return;
    case 0x0B: script_apply(); setAL(kbd_avail() ? 0xFF : 0); return;
    case 0x06:
        if ((DX & 0xFF) != 0xFF) return;
        script_apply();
        if (kbd_avail()) { setAL(kbd_read()); zf(0); } else { setAL(0); zf(1); }
        return;
    case 0x01: case 0x07: case 0x08: script_apply(); setAL(kbd_avail() ? kbd_read() : 0x0D); return;
    case 0x0C: { kbd_flush(); uint32_t f = AL;
        if (f == 0x06 || f == 0x07 || f == 0x08 || f == 0x01) { setAH(f); int21(); setAH(0x0C); } else setAL(0);
        return; }
    case 0x4C: shot("exit"); lg("DOS exit code %d after %.1f s\n", AL, now_s() - t0); exit(AL);
    default: lg("  DOS function %02xh (AL=%02x) NOT IMPLEMENTED\n", ah, AL); cf(1); return;
    }
}

/* ---------- DPMI ---------- */
static uint32_t heap_next = HEAP_BASE;
static void int31(void) {
    uint32_t ax = AX;
    switch (ax) {
    case 0x0000: { uint32_t first = 0; for (int k = 0; k < (int)CX; k++) { uint32_t sl = desc_alloc(0, 0, 0); if (!k) first = sl; }
        set16(EAX, first); cf(first == 0); return; }
    case 0x0001: desc[idx_of(BX)].used = 0; cf(0); return;
    case 0x0003: set16(EAX, 8); cf(0); return;
    case 0x0006: { uint32_t b = sel_base(BX); set16(ECX, b >> 16); set16(EDX, b); cf(0); return; }
    case 0x0007: {
            int i = idx_of(BX);
            desc[i].base = (CX << 16) | DX;
            for (int s = 0; s < 6; s++) if (R.sel[s] == BX) R.sbase[s] = desc[i].base;
            cf(0);
            return;
        }
    case 0x0008: { int i = idx_of(BX); desc[i].limit = (CX << 16) | DX; cf(0); return; }
    case 0x0009: { int i = idx_of(BX); desc[i].access = CX & 0xFF; desc[i].flags = (CX >> 12) & 0xF; cf(0); return; }
    case 0x000A: { int i = idx_of(BX); uint32_t sl = desc_alloc(desc[i].base, desc[i].limit, 0); set16(EAX, sl); cf(0); return; }
    case 0x000B: {
            int i = idx_of(BX);
            uint8_t *p = M + R.sbase[0] + R.r[EDI];
            uint32_t b = desc[i].base, l = desc[i].limit;
            int g = l > 0xFFFFF;
            if (g) l >>= 12;
        uint32_t lo = (l & 0xFFFF) | (b << 16), hi = ((b >> 16) & 0xFF) | ((uint32_t)desc[i].access << 8) | (l & 0xF0000) | ((uint32_t)(desc[i].flags | (g ? 8 : 0)) << 20) | (b & 0xFF000000u);
        memcpy(p, &lo, 4); memcpy(p + 4, &hi, 4); cf(0); return; }
    case 0x000C: { int i = idx_of(BX); uint8_t *p = M + R.sbase[0] + R.r[EDI]; uint32_t lo, hi; memcpy(&lo, p, 4); memcpy(&hi, p + 4, 4);
        desc[i].used = 1; desc[i].base = (lo >> 16) | ((hi & 0xFF) << 16) | (hi & 0xFF000000u);
        desc[i].limit = (lo & 0xFFFF) | (hi & 0xF0000); desc[i].access = (hi >> 8) & 0xFF; desc[i].flags = (hi >> 20) & 0xF;
        if (desc[i].flags & 0x8) desc[i].limit = (desc[i].limit << 12) | 0xFFF;
        cf(0); return; }
    case 0x0100: { uint32_t paras = BX; uint32_t sl = desc_alloc(dos_next_para << 4, paras * 16 - 1, 0);
        set16(EAX, dos_next_para); set16(EDX, sl); dos_next_para += paras; cf(0); return; }
    case 0x0101: case 0x0102: cf(0); return;
    case 0x0200: set16(ECX, 0); set16(EDX, 0); cf(0); return;
    case 0x0201: cf(0); return;
    case 0x0204: set16(ECX, ivt[BX & 0xFF].sel); R.r[EDX] = ivt[BX & 0xFF].off; cf(0); return;
    case 0x0205: vec_set(BX & 0xFF, CX, R.r[EDX]); lg("  DPMI set PM vector %02x -> %04x:%#x\n", BX & 0xFF, CX, R.r[EDX]); cf(0); return;
    case 0x0300: case 0x0301: case 0x0302: {
        uint8_t *rm = M + R.sbase[0] + R.r[EDI]; uint32_t r32[8]; memcpy(r32, rm, 32); int vec = BX & 0xFF;
        if (ax == 0x0300 && vec == 0x10) {
            uint16_t es16; memcpy(&es16, rm + 0x22, 2);
            struct vregs v = { r32[7], r32[4], r32[6], r32[5], r32[1], r32[0], (uint32_t)es16 << 4 };
            video_core(&v); r32[7] = v.eax; r32[4] = v.ebx; r32[6] = v.ecx; r32[5] = v.edx;
        } else if (ax == 0x0300 && vec == 0x33) mouse_regs(&r32[7], &r32[4], &r32[6], &r32[5], SEL_CODE);
        else {
            uint16_t rax;
            memcpy(&rax, rm + 0x1C, 2);
            lg("  DPMI simulate real-mode %s %02x (AX=%04x) NOT IMPLEMENTED\n", ax == 0x0300 ? "int" : "call", vec, rax);
        }
        memcpy(rm, r32, 32); rm[0x20] &= ~1;
        cf(0); return; }
    case 0x0400: set16(EAX, 0x005A); set16(EBX, 0x0005); set16(ECX, 0x0004); set16(EDX, 0x0870); cf(0); return;
    case 0x0500: {
            uint32_t b[12];
            memset(b, 0xFF, sizeof b);
            b[0] = 64u << 20;
            b[1] = (64u << 20) >> 12;
            b[2] = b[1];
            memcpy(M + R.sbase[0] + R.r[EDI], b, sizeof b);
            cf(0);
            return;
        }
    case 0x0501: { uint32_t sz = (BX << 16) | CX; uint32_t a = heap_next; heap_next = (heap_next + sz + 0xFFF) & ~0xFFFu;
        if (heap_next > GUEST_MEM - 0x100000) { lg("  DPMI alloc %u bytes: out of guest memory\n", sz); cf(1); set16(EAX, 0x8013); return; }
        memset(M + a, 0, sz);
        set16(EBX, a >> 16); set16(ECX, a); set16(ESI, a >> 16); set16(EDI, a); cf(0); return; }
    case 0x0502: case 0x0600: case 0x0601: case 0x0801: case 0x0702: case 0x0703: cf(0); return;
    case 0x0800: { uint32_t phys = (BX << 16) | CX; set16(EBX, phys >> 16); set16(ECX, phys); cf(0); return; }
    case 0x0900: setAL(R.iflag); R.iflag = 0; cf(0); return;
    case 0x0901: setAL(R.iflag); R.iflag = 1; cf(0); return;
    case 0x0902: setAL(R.iflag); cf(0); return;
    case 0x0A00: cf(1); return;
    default: lg("  DPMI function %04xh NOT IMPLEMENTED\n", ax); cf(1); return;
    }
}
void host_int(int n) {
    switch (n) {
    case 0x21: int21(); break;
    case 0x31: int31(); break;
    case 0x10: int10(); break;
    case 0x16: int16(); break;
    case 0x33: script_apply(); mouse_regs(&R.r[EAX], &R.r[EBX], &R.r[ECX], &R.r[EDX], R.sel[0]); break;
    case 0x2F: if (AX == 0x1500) set16(EBX, 0); break;
    case 0x15: cf(1); break;
    case 0x08: G32(0x46C)++; break;
    case 0x1C: case 0x23: case 0x24: break;
    default: lg("  INT %02xh NOT IMPLEMENTED (at %#x)\n", n, R.cur);
    }
}


/* ---------- save states (savestate.c) ---------- */
#define PUT(x) *ok &= ss_put(f, &(x), sizeof(x))
#define GET(x) *ok &= ss_get(f, &(x), sizeof(x))
uint32_t dos_heap_end(void) { return heap_next; }
void dos_save_heap(FILE *f, int *ok) { PUT(heap_next); PUT(dos_next_para); PUT(dta); }
void dos_load_heap(FILE *f, int *ok) { GET(heap_next); GET(dos_next_para); GET(dta); }
void dos_save_files(FILE *f, int *ok) {
    for (int h = 0; h < 64; h++) {
        uint8_t open_ = dos_handles[h] != 0; PUT(open_);
        if (!open_) continue;
        long pos = (long)lseek(dos_handles[h] - 1, 0, SEEK_CUR);
        *ok &= ss_put(f, dos_paths[h], sizeof dos_paths[h]); PUT(pos);
    }
}
void dos_load_files(FILE *f, int *ok) {
    for (int h = 0; h < 64; h++) {
        if (dos_handles[h]) { close(dos_handles[h] - 1); dos_handles[h] = 0; dos_paths[h][0] = 0; }
        uint8_t open_; GET(open_);
        if (!*ok || !open_) continue;
        long pos; *ok &= ss_get(f, dos_paths[h], sizeof dos_paths[h]); GET(pos);
        int fd = open(dos_paths[h], O_RDWR | _O_BINARY); if (fd < 0) fd = open(dos_paths[h], O_RDONLY | _O_BINARY);
        if (fd >= 0) { lseek(fd, pos, SEEK_SET); dos_handles[h] = fd + 1; }
        else lg("savestate: cannot reopen %s\n", dos_paths[h]);
    }
}
