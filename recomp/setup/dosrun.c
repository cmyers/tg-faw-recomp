/*
 * A small real-mode DOS for running the player's own DOS tools at install time (the official
 * v1.1 updater: its self-extracting TGV11.EXE and the RTPatch program $$DOIT$$.EXE).
 * The program runs in rmcpu.c's real-mode interpreter; every interrupt vector points at a
 * HLT; IRET stub, so INT 21h and friends come here. Files live in one host folder, which the
 * program sees as C:\ (and as its current directory).
 * Only what command-line tools need: files, directories, memory, the clock, console output.
 */
#include "dosrun_int.h"
#include "dosrun.h"
#include "log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define DR_STUBSEG  0xF000                   /* vector v -> F000:2v = HLT; IRET */
#define DR_ENVSEG   0x0060
#define DR_FIRST    0x0100                   /* first paragraph handed out */
#define DR_TOP      0xA000                   /* end of conventional memory */

uint8_t *dr_m;
static char dr_root[MAX_PATH], dr_cwd[MAX_PATH];   /* host folder = C:\ ; cwd is relative ("" or "SUB\DIR") */
static char *dr_out; static size_t dr_outsz, dr_outlen;
static int dr_exit_code;
int dr_done;
static uint16_t dr_psp, dr_dta_seg, dr_dta_off;
static HANDLE dr_h[64];
static struct { uint16_t seg, paras; } dr_blk[64]; static int dr_nblk;
static HANDLE dr_find; static char dr_find_pat[MAX_PATH]; static uint8_t dr_find_attr;

#define DM8(a)  (*(uint8_t *)(dr_m + (a)))
#define DM16(a) (*(uint16_t *)(dr_m + (a)))

WHV_REGISTER_VALUE dr_r[R_N];
static void dr_set16(int i, uint32_t v) { dr_r[i].Reg64 = (dr_r[i].Reg64 & ~0xFFFFull) | (v & 0xFFFF); }
static void dr_setAL(uint8_t v) { dr_r[R_AX].Reg64 = (dr_r[R_AX].Reg64 & ~0xFFull) | v; }
void dr_setseg(int i, uint16_t s) {
    dr_r[i].Segment.Selector = s;
    dr_r[i].Segment.Base = (uint32_t)s << 4;
    dr_r[i].Segment.Limit = 0xFFFF;
    dr_r[i].Segment.Attributes = i == R_CS ? 0x9B : 0x93;
}
#define AH_ (RX(R_AX) >> 8)
#define AL_ (RX(R_AX) & 0xFF)
static uint32_t dr_lin(int seg, uint16_t off) { return ((uint32_t)SEG(seg) << 4) + off; }
/* the flags the stub's IRET will restore sit on the caller's stack */
static uint32_t dr_flags_at(void) { return ((uint32_t)SEG(R_SS) << 4) + (uint16_t)(RX(R_SP) + 4); }
static void dr_cf(int on) { uint32_t a = dr_flags_at(); DM16(a) = (DM16(a) & ~1) | (on ? 1 : 0); }
static void dr_zf(int on) { uint32_t a = dr_flags_at(); DM16(a) = (DM16(a) & ~0x40) | (on ? 0x40 : 0); }
static void dr_err(int code) { dr_set16(R_AX, code); dr_cf(1); }

static void dr_print(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) if (dr_out && dr_outlen + 1 < dr_outsz) { dr_out[dr_outlen++] = s[i]; dr_out[dr_outlen] = 0; }
}
static void dr_str(uint32_t a, char *out, size_t n) {
    size_t i = 0;
    while (i + 1 < n && a < DR_MEM && DM8(a)) out[i++] = DM8(a++);
    out[i] = 0;
}

/* DOS path -> host path under dr_root */
static void dr_path(const char *dos, char *host, size_t n) {
    char p[MAX_PATH]; snprintf(p, sizeof p, "%s", dos);
    for (char *c = p; *c; c++) if (*c == '/') *c = '\\';
    const char *q = p;
    if (q[0] && q[1] == ':') q += 2;
    if (*q == '\\') snprintf(host, n, "%s%s", dr_root, q);
    else if (dr_cwd[0]) snprintf(host, n, "%s\\%s\\%s", dr_root, dr_cwd, q);
    else snprintf(host, n, "%s\\%s", dr_root, q);
}

static int dr_newh(HANDLE h) { for (int i = 5; i < 64; i++) if (!dr_h[i]) { dr_h[i] = h; return i; } CloseHandle(h); return -1; }
static HANDLE dr_handle(int i) {
    if (i < 0 || i >= 64) return NULL;
    return dr_h[i];
}
static int dr_winerr(void) {
    DWORD e = GetLastError();
    return e == ERROR_FILE_NOT_FOUND ? 2 : e == ERROR_PATH_NOT_FOUND ? 3 : e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION ? 5 :
           e == ERROR_FILE_EXISTS || e == ERROR_ALREADY_EXISTS ? 80 : e == ERROR_NO_MORE_FILES ? 18 : 5;
}

/* memory: a list of allocated blocks between DR_FIRST and DR_TOP */
static int dr_free_after(uint16_t seg) {   /* paragraphs free from seg to the next block */
    uint32_t next = DR_TOP;
    for (int i = 0; i < dr_nblk; i++) if (dr_blk[i].seg > seg && dr_blk[i].seg < next) next = dr_blk[i].seg;
    return next - seg;
}
static int dr_alloc(uint16_t paras, uint16_t *seg, uint16_t *largest) {
    uint32_t best = 0; *largest = 0;
    /* candidate starts: DR_FIRST and the end of every block */
    for (int c = -1; c < dr_nblk; c++) {
        uint32_t s = c < 0 ? DR_FIRST : dr_blk[c].seg + dr_blk[c].paras;
        int inside = 0;
        for (int i = 0; i < dr_nblk; i++) if (s >= dr_blk[i].seg && s < (uint32_t)dr_blk[i].seg + dr_blk[i].paras) inside = 1;
        if (inside || s >= DR_TOP) continue;
        uint32_t f = dr_free_after(s);
        if (f > *largest) *largest = f > 0xFFFF ? 0xFFFF : f;
        if (f >= paras && !best) best = s;
    }
    if (!best || dr_nblk >= 64) return 0;
    dr_blk[dr_nblk].seg = best; dr_blk[dr_nblk].paras = paras; dr_nblk++; *seg = best; return 1;
}
static int dr_blk_of(uint16_t seg) { for (int i = 0; i < dr_nblk; i++) if (dr_blk[i].seg == seg) return i; return -1; }

static void dr_find_fill(WIN32_FIND_DATAA *fd) {
    uint32_t d = ((uint32_t)dr_dta_seg << 4) + dr_dta_off;
    char name[16] = ""; const char *src = fd->cAlternateFileName[0] ? fd->cAlternateFileName : fd->cFileName;
    snprintf(name, sizeof name, "%s", src); _strupr(name);
    DM8(d + 0x15) = (uint8_t)(fd->dwFileAttributes & 0x3F);
    FILETIME lt; WORD dd = 0, tt = 0; FileTimeToLocalFileTime(&fd->ftLastWriteTime, &lt); FileTimeToDosDateTime(&lt, &dd, &tt);
    DM16(d + 0x16) = tt; DM16(d + 0x18) = dd;
    *(uint32_t *)(dr_m + d + 0x1A) = fd->nFileSizeLow;
    memset(dr_m + d + 0x1E, 0, 13); memcpy(dr_m + d + 0x1E, name, strlen(name) > 12 ? 12 : strlen(name));
}
static int dr_find_next(void) {
    WIN32_FIND_DATAA fd;
    for (;;) {
        if (!FindNextFileA(dr_find, &fd)) return 0;
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(dr_find_attr & 0x10)) continue;
        dr_find_fill(&fd); return 1;
    }
}

static void dr_int21(void) {
    char p1[MAX_PATH], p2[MAX_PATH], h1[MAX_PATH], h2[MAX_PATH];
    uint8_t ah = AH_;
    switch (ah) {
    case 0x00: dr_exit_code = 0; dr_done = 1; return;
    case 0x02: { char c = (char)(RX(R_DX) & 0xFF); dr_print(&c, 1); return; }
    case 0x06: if ((RX(R_DX) & 0xFF) != 0xFF) { char c = (char)(RX(R_DX) & 0xFF); dr_print(&c, 1); return; }
        dr_setAL(0x0D); dr_zf(0); return;
    case 0x01: case 0x07: case 0x08: dr_setAL(0x0D); return;          /* "press any key": Enter */
    case 0x09: { uint32_t a = dr_lin(R_DS, RX(R_DX)); while (a < DR_MEM && DM8(a) != '$') { char c = DM8(a++); dr_print(&c, 1); } return; }
    case 0x0B: dr_setAL(0); return;
    case 0x0C: dr_setAL(0x0D); return;
    case 0x0D: return;
    case 0x0E: dr_setAL(26); return;
    case 0x19: dr_setAL(2); return;                                       /* C: */
    case 0x1A: dr_dta_seg = SEG(R_DS); dr_dta_off = RX(R_DX); return;
    case 0x25: DM16(AL_ * 4) = RX(R_DX); DM16(AL_ * 4 + 2) = SEG(R_DS); return;
    case 0x2A: {
            SYSTEMTIME t;
            GetLocalTime(&t);
            dr_set16(R_CX, t.wYear);
            dr_set16(R_DX, (t.wMonth << 8) | t.wDay);
            dr_setAL((uint8_t)t.wDayOfWeek);
            return;
        }
    case 0x2C: {
            SYSTEMTIME t;
            GetLocalTime(&t);
            dr_set16(R_CX, (t.wHour << 8) | t.wMinute);
            dr_set16(R_DX, (t.wSecond << 8) | (t.wMilliseconds / 10));
            return;
        }
    case 0x2B: case 0x2D: dr_setAL(0); return;
    case 0x2F: dr_setseg(R_ES, dr_dta_seg); dr_set16(R_BX, dr_dta_off); return;
    case 0x30: dr_set16(R_AX, 0x0005); dr_set16(R_BX, 0); dr_set16(R_CX, 0); return;   /* DOS 5.0 */
    case 0x33: if (AL_ == 0 || AL_ == 2) dr_r[R_DX].Reg64 &= ~0xFFull;
        if (AL_ == 5) dr_r[R_DX].Reg64 = (dr_r[R_DX].Reg64 & ~0xFFull) | 3;
        return;
    case 0x35: dr_set16(R_BX, DM16(AL_ * 4)); dr_setseg(R_ES, DM16(AL_ * 4 + 2)); return;
    case 0x36: dr_set16(R_AX, 64); dr_set16(R_BX, 0xFFFF); dr_set16(R_CX, 512); dr_set16(R_DX, 0xFFFF); return;   /* ~2 GB free */
    case 0x37: if (AL_ == 0) { dr_setAL(0); dr_r[R_DX].Reg64 = (dr_r[R_DX].Reg64 & ~0xFFull) | '/'; } return;
    case 0x38: {
            uint32_t a = dr_lin(R_DS, RX(R_DX));
            memset(dr_m + a, 0, 34);
            DM8(a + 2) = '$';
            DM8(a + 4) = ',';
            DM8(a + 6) = '.';
            DM8(a + 8) = '/';
            DM8(a + 10) = ':';
        dr_set16(R_BX, 1); dr_cf(0); return; }
    case 0x39: case 0x3A: case 0x3B:
        dr_str(dr_lin(R_DS, RX(R_DX)), p1, sizeof p1); dr_path(p1, h1, sizeof h1);
        if (ah == 0x39) { if (!CreateDirectoryA(h1, NULL)) { dr_err(dr_winerr()); return; } }
        else if (ah == 0x3A) { if (!RemoveDirectoryA(h1)) { dr_err(dr_winerr()); return; } }
        else {
            DWORD at = GetFileAttributesA(h1);
            if (at == INVALID_FILE_ATTRIBUTES || !(at & FILE_ATTRIBUTE_DIRECTORY)) { dr_err(3); return; }
            char full[MAX_PATH]; if (!GetFullPathNameA(h1, sizeof full, full, NULL)) { dr_err(3); return; }
            size_t rl = strlen(dr_root);
            if (_strnicmp(full, dr_root, rl)) { dr_err(3); return; }
            const char *rest = full + rl; while (*rest == '\\') rest++;
            snprintf(dr_cwd, sizeof dr_cwd, "%s", rest); size_t l = strlen(dr_cwd); while (l && dr_cwd[l - 1] == '\\') dr_cwd[--l] = 0;
        }
        dr_cf(0); return;
    case 0x3C: case 0x5B: {
        dr_str(dr_lin(R_DS, RX(R_DX)), p1, sizeof p1); dr_path(p1, h1, sizeof h1);
        HANDLE h = CreateFileA(h1, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                               ah == 0x5B ? CREATE_NEW : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) { dr_err(dr_winerr()); return; }
        int i = dr_newh(h); if (i < 0) { dr_err(4); return; }
        dr_set16(R_AX, i); dr_cf(0); return; }
    case 0x3D: {
        dr_str(dr_lin(R_DS, RX(R_DX)), p1, sizeof p1); dr_path(p1, h1, sizeof h1);
        int mode = AL_ & 7; DWORD acc = mode == 0 ? GENERIC_READ : mode == 1 ? GENERIC_WRITE : GENERIC_READ | GENERIC_WRITE;
        HANDLE h = CreateFileA(h1, acc, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            DWORD at = GetFileAttributesA(h1);
            dr_err(at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY) ? 5 : dr_winerr());
            return;
        }
        int i = dr_newh(h); if (i < 0) { dr_err(4); return; }
        dr_set16(R_AX, i); dr_cf(0); return; }
    case 0x3E: { int i = RX(R_BX); if (i < 5) { dr_cf(0); return; } HANDLE h = dr_handle(i); if (!h) { dr_err(6); return; }
        CloseHandle(h); dr_h[i] = NULL; dr_cf(0); return; }
    case 0x3F: { int i = RX(R_BX); uint32_t a = dr_lin(R_DS, RX(R_DX)); DWORD n = RX(R_CX), got = 0;
        if (i == 0) { dr_set16(R_AX, 0); dr_cf(0); return; }
        HANDLE h = dr_handle(i); if (!h || a + n > DR_MEM) { dr_err(6); return; }
        if (!ReadFile(h, dr_m + a, n, &got, NULL)) { dr_err(5); return; }
        dr_set16(R_AX, got); dr_cf(0); return; }
    case 0x40: { int i = RX(R_BX); uint32_t a = dr_lin(R_DS, RX(R_DX)); DWORD n = RX(R_CX), put = 0;
        if (i >= 1 && i <= 4) { dr_print((const char *)dr_m + a, n); dr_set16(R_AX, n); dr_cf(0); return; }
        HANDLE h = dr_handle(i); if (!h || a + n > DR_MEM) { dr_err(6); return; }
        if (n == 0) { SetEndOfFile(h); dr_set16(R_AX, 0); dr_cf(0); return; }   /* write 0 bytes = truncate here */
        if (!WriteFile(h, dr_m + a, n, &put, NULL)) { dr_err(5); return; }
        dr_set16(R_AX, put); dr_cf(0); return; }
    case 0x41: dr_str(dr_lin(R_DS, RX(R_DX)), p1, sizeof p1); dr_path(p1, h1, sizeof h1);
        if (!DeleteFileA(h1)) { dr_err(dr_winerr()); return; } dr_cf(0); return;
    case 0x42: { int i = RX(R_BX); HANDLE h = dr_handle(i);
        if (!h) { if (i < 5) { dr_set16(R_AX, 0); dr_set16(R_DX, 0); dr_cf(0); } else dr_err(6); return; }
        LONG lo = (LONG)(((uint32_t)RX(R_CX) << 16) | RX(R_DX));
        DWORD r = SetFilePointer(h, lo, NULL, AL_ == 0 ? FILE_BEGIN : AL_ == 1 ? FILE_CURRENT : FILE_END);
        if (r == INVALID_SET_FILE_POINTER && GetLastError() != NO_ERROR) { dr_err(25); return; }
        dr_set16(R_AX, r & 0xFFFF); dr_set16(R_DX, r >> 16); dr_cf(0); return; }
    case 0x43: dr_str(dr_lin(R_DS, RX(R_DX)), p1, sizeof p1); dr_path(p1, h1, sizeof h1);
        if (AL_ == 0) { DWORD at = GetFileAttributesA(h1); if (at == INVALID_FILE_ATTRIBUTES) { dr_err(dr_winerr()); return; }
            dr_set16(R_CX, at & 0x3F); dr_cf(0); return; }
        if (!SetFileAttributesA(h1, (RX(R_CX) & 0x27) ? (RX(R_CX) & 0x27) : FILE_ATTRIBUTE_NORMAL)) { dr_err(dr_winerr()); return; }
        dr_cf(0); return;
    case 0x44: { int i = RX(R_BX);
        if (AL_ == 0) { if (i < 5) dr_set16(R_DX, i == 0 ? 0x80D1 : i == 1 || i == 2 ? 0x80D2 : 0x80C0);
            else if (dr_handle(i)) dr_set16(R_DX, 0x0002); else { dr_err(6); return; }
            dr_cf(0); return; }
        if (AL_ == 8) { dr_set16(R_AX, 1); dr_cf(0); return; }           /* fixed disk */
        if (AL_ == 9) { dr_set16(R_DX, 0); dr_cf(0); return; }           /* local */
        if (AL_ == 1 || AL_ == 6 || AL_ == 7) { dr_setAL(0xFF); dr_cf(0); return; }
        dr_err(1); return; }
    case 0x45: case 0x46: { int i = RX(R_BX); HANDLE h = dr_handle(i), d;
        if (i < 5 && !h) { if (ah == 0x45) { dr_set16(R_AX, i); } dr_cf(0); return; }
        if (!h || !DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d, 0, FALSE, DUPLICATE_SAME_ACCESS)) { dr_err(6); return; }
        if (ah == 0x45) { int j = dr_newh(d); if (j < 0) { dr_err(4); return; } dr_set16(R_AX, j); }
        else {
            int j = RX(R_CX);
            if (j < 0 || j >= 64) {
                CloseHandle(d);
                dr_err(6);
                return;
            }
            if (dr_h[j]) CloseHandle(dr_h[j]);
            dr_h[j] = d;
        }
        dr_cf(0); return; }
    case 0x47: { uint32_t a = dr_lin(R_DS, RX(R_SI)); snprintf(p1, sizeof p1, "%s", dr_cwd); _strupr(p1);
        memcpy(dr_m + a, p1, strlen(p1) + 1); dr_cf(0); return; }
    case 0x48: {
            uint16_t s, big;
            if (dr_alloc(RX(R_BX), &s, &big)) {
                dr_set16(R_AX, s);
                dr_cf(0);
            } else {
                dr_set16(R_BX, big);
                dr_err(8);
            }
            return;
        }
    case 0x49: { int b = dr_blk_of(SEG(R_ES)); if (b < 0) { dr_err(9); return; } dr_blk[b] = dr_blk[--dr_nblk]; dr_cf(0); return; }
    case 0x4A: { int b = dr_blk_of(SEG(R_ES)); if (b < 0) { dr_err(9); return; }
        uint32_t room = dr_free_after(dr_blk[b].seg); uint16_t want = RX(R_BX);
        if (want > room) { dr_set16(R_BX, room > 0xFFFF ? 0xFFFF : room); dr_err(8); return; }
        dr_blk[b].paras = want; dr_cf(0); return; }
    case 0x4C: dr_exit_code = AL_; dr_done = 1; return;
    case 0x4D: dr_set16(R_AX, 0); return;
    case 0x4E: {
        dr_str(dr_lin(R_DS, RX(R_DX)), p1, sizeof p1); dr_path(p1, dr_find_pat, sizeof dr_find_pat); dr_find_attr = (uint8_t)RX(R_CX);
        if (dr_find && dr_find != INVALID_HANDLE_VALUE) FindClose(dr_find);
        WIN32_FIND_DATAA fd; dr_find = FindFirstFileA(dr_find_pat, &fd);
        if (dr_find == INVALID_HANDLE_VALUE) { dr_err(18); return; }
        for (;;) {
            int skip = !strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..") || ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(dr_find_attr & 0x10));
            if (!skip) { dr_find_fill(&fd); dr_cf(0); return; }
            if (!FindNextFileA(dr_find, &fd)) { dr_err(18); return; }
        } }
    case 0x4F: if (!dr_find || dr_find == INVALID_HANDLE_VALUE || !dr_find_next()) { dr_err(18); return; } dr_cf(0); return;
    case 0x50: dr_psp = RX(R_BX); return;
    case 0x51: case 0x62: dr_set16(R_BX, dr_psp); return;
    case 0x56: dr_str(dr_lin(R_DS, RX(R_DX)), p1, sizeof p1); dr_str(dr_lin(R_ES, RX(R_DI)), p2, sizeof p2);
        dr_path(p1, h1, sizeof h1); dr_path(p2, h2, sizeof h2);
        if (!MoveFileA(h1, h2)) { dr_err(dr_winerr()); return; } dr_cf(0); return;
    case 0x57: { HANDLE h = dr_handle(RX(R_BX)); if (!h) { dr_err(6); return; }
        FILETIME ft, lt;
        if (AL_ == 0) {
            WORD dd = 0, tt = 0;
            GetFileTime(h, NULL, NULL, &ft);
            FileTimeToLocalFileTime(&ft, &lt);
            FileTimeToDosDateTime(&lt, &dd, &tt);
            dr_set16(R_CX, tt); dr_set16(R_DX, dd); }
        else { DosDateTimeToFileTime(RX(R_DX), RX(R_CX), &lt); LocalFileTimeToFileTime(&lt, &ft); SetFileTime(h, NULL, NULL, &ft); }
        dr_cf(0); return; }
    case 0x58: dr_set16(R_AX, 0); dr_cf(0); return;
    case 0x59: dr_set16(R_AX, 0); dr_set16(R_BX, 0); dr_set16(R_CX, 0); return;
    case 0x5A: { uint32_t a = dr_lin(R_DS, RX(R_DX)); char dir[MAX_PATH]; dr_str(a, dir, sizeof dir);
        for (int k = 0; k < 1000; k++) {
            snprintf(p1, sizeof p1, "%sTG%06X.TMP", dir, (unsigned)(GetTickCount() + k) & 0xFFFFFF); dr_path(p1, h1, sizeof h1);
            HANDLE h = CreateFileA(h1, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h == INVALID_HANDLE_VALUE) continue;
            int i = dr_newh(h); if (i < 0) { dr_err(4); return; }
            memcpy(dr_m + a, p1, strlen(p1) + 1); dr_set16(R_AX, i); dr_cf(0); return;
        }
        dr_err(5); return; }
    case 0x60: { dr_str(dr_lin(R_DS, RX(R_SI)), p1, sizeof p1); char full[MAX_PATH];
        if (p1[0] && p1[1] == ':') snprintf(full, sizeof full, "%s", p1);
        else if (p1[0] == '\\') snprintf(full, sizeof full, "C:%s", p1);
        else snprintf(full, sizeof full, "C:\\%s%s%s", dr_cwd, dr_cwd[0] ? "\\" : "", p1);
        _strupr(full); memcpy(dr_m + dr_lin(R_ES, RX(R_DI)), full, strlen(full) + 1); dr_cf(0); return; }
    case 0x63: case 0x65: case 0x66: dr_err(1); return;
    case 0x67: dr_cf(0); return;
    case 0x68: case 0x6A: dr_cf(0); return;
    default:
        lg("dosrun: INT 21h AH=%02x not supported\n", ah);
        dr_err(1); return;
    }
}

static void dr_interrupt(int v) {
    switch (v) {
    case 0x21: dr_int21(); return;
    case 0x20: dr_exit_code = 0; dr_done = 1; return;
    case 0x10:
        if (AH_ == 0x0E) { char c = (char)AL_; dr_print(&c, 1); }
        else if (AH_ == 0x0F) dr_set16(R_AX, 0x5003), dr_set16(R_BX, RX(R_BX) & 0xFF);
        else if (AH_ == 0x03) dr_set16(R_CX, 0x0607), dr_set16(R_DX, 0);
        else if (AH_ == 0x09 || AH_ == 0x0A) { char c = (char)AL_; for (int i = 0; i < RX(R_CX) && i < 200; i++) dr_print(&c, 1); }
        return;
    case 0x11: dr_set16(R_AX, 0x0021); return;
    case 0x12: dr_set16(R_AX, 640); return;
    case 0x16:
        if ((AH_ & 0xEF) == 0x00) dr_set16(R_AX, 0x1C0D);
        else if ((AH_ & 0xEF) == 0x01) { dr_set16(R_AX, 0x1C0D); dr_zf(0); }
        else if ((AH_ & 0xEF) == 0x02) dr_setAL(0);
        return;
    case 0x1A: if (AH_ == 0) {
            DWORD t = (DWORD)((GetTickCount64() % 86400000ull) * 182 / 10000);
            dr_set16(R_CX, t >> 16);
            dr_set16(R_DX, t);
            dr_setAL(0);
        }
        return;
    case 0x15: dr_cf(1); dr_set16(R_AX, (RX(R_AX) & 0xFF) | 0x8600); return;
    case 0x2F: if (RX(R_AX) == 0x1600 || RX(R_AX) == 0x4300 || RX(R_AX) == 0x1687) dr_setAL(0); return;
    case 0x33: if (RX(R_AX) == 0) dr_set16(R_AX, 0); return;
    case 0x1C: case 0x08: case 0x09: case 0x23: case 0x28: return;
    case 0x24: dr_setAL(3); return;                                  /* critical error: fail */
    default:
        if (v < 8) {
            lg("dosrun: CPU exception %d at %04x:%04x\n", v, DM16(dr_flags_at() - 2), DM16(dr_flags_at() - 4));
            dr_exit_code = 255;
            dr_done = 1;
            return;
        }
        lg("dosrun: INT %02xh AX=%04x ignored\n", v, RX(R_AX));
        return;
    }
}

static DWORD WINAPI dr_watchdog(LPVOID arg) {
    if (WaitForSingleObject((HANDLE)arg, 300000) == WAIT_TIMEOUT) { lg("dosrun: program takes too long, stopping it\n"); dr_done = 2; }
    return 0;
}

/* Run a DOS program (.EXE or .COM) found in dir, with dir as C:\ and the current directory.
 * Console output is collected in out. Returns the program's exit code, or -1 if it could not run. */
int dos_run(const char *dir, const char *prog, const char *args, char *out, size_t outsz) {
    char host[MAX_PATH]; int ret = -1;
    if (!GetFullPathNameA(dir, sizeof dr_root, dr_root, NULL)) return -1;
    { size_t l = strlen(dr_root); while (l && dr_root[l - 1] == '\\') dr_root[--l] = 0; }
    dr_cwd[0] = 0; dr_out = out; dr_outsz = outsz; dr_outlen = 0; if (out && outsz) out[0] = 0;
    dr_done = 0; dr_exit_code = 0; dr_nblk = 0; memset(dr_h, 0, sizeof dr_h); dr_find = NULL;
    snprintf(host, sizeof host, "%s\\%s", dr_root, prog);
    FILE *f = fopen(host, "rb"); if (!f) { lg("dosrun: cannot open %s\n", host); return -1; }
    fseek(f, 0, SEEK_END); long fsz = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *img = malloc(fsz > 0 ? fsz : 1);
    if (!img || fread(img, 1, fsz, f) != (size_t)fsz) {
        fclose(f);
        free(img);
        return -1;
    }
    fclose(f);

    dr_m = VirtualAlloc(NULL, DR_MEM, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!dr_m) { free(img); return -1; }
    /* vectors -> F000:2v stubs; BIOS data area: 80x25 colour text */
    for (int v = 0; v < 256; v++) {
        DM16(v * 4) = v * 2;
        DM16(v * 4 + 2) = DR_STUBSEG;
        DM8(DR_STUBSEG * 16 + v * 2) = 0xF4;
        DM8(DR_STUBSEG * 16 + v * 2 + 1) = 0xCF;
    }
    DM16(0x410) = 0x0021; DM16(0x413) = 640; DM8(0x449) = 3; DM16(0x44A) = 80; DM8(0x484) = 24; DM16(0x463) = 0x3D4;
    /* environment: a couple of variables, then the program's own path */
    {
        uint32_t e = DR_ENVSEG << 4; char prg[MAX_PATH]; snprintf(prg, sizeof prg, "C:\\%s", prog); _strupr(prg);
        const char *vars[] = { "COMSPEC=C:\\COMMAND.COM", "PATH=C:\\", NULL };
        for (int i = 0; vars[i]; i++) { memcpy(dr_m + e, vars[i], strlen(vars[i]) + 1); e += strlen(vars[i]) + 1; }
        DM8(e++) = 0; DM16(e) = 1; e += 2; memcpy(dr_m + e, prg, strlen(prg) + 1);
    }
    /* the program gets all memory, as DOS does */
    uint16_t psp, big; dr_alloc(DR_TOP - DR_FIRST, &psp, &big); dr_psp = psp;
    uint32_t pl = (uint32_t)psp << 4;
    DM16(pl) = 0x20CD; DM16(pl + 2) = DR_TOP; DM16(pl + 0x2C) = DR_ENVSEG;
    DM8(pl + 5) = 0xCB;   /* (old CP/M call entry: far return) */
    for (int i = 0; i < 20; i++) DM8(pl + 0x18 + i) = i < 5 ? i : 0xFF;
    DM16(pl + 0x32) = 20; DM16(pl + 0x34) = 0x18; DM16(pl + 0x36) = psp;
    DM16(pl + 0x50) = 0x21CD; DM8(pl + 0x52) = 0xCB;
    {
        char tail[128];
        snprintf(tail, sizeof tail, "%s%s", args && *args ? " " : "", args ? args : "");
        size_t n = strlen(tail);
        if (n > 126) n = 126;
      DM8(pl + 0x80) = (uint8_t)n; memcpy(dr_m + pl + 0x81, tail, n); DM8(pl + 0x81 + n) = 0x0D; }
    dr_dta_seg = psp; dr_dta_off = 0x80;

    uint16_t cs, ip, ss, sp;
    if (fsz >= 0x1C && img[0] == 'M' && img[1] == 'Z') {
        uint16_t *h = (uint16_t *)img;
        uint32_t hdr = (uint32_t)h[4] * 16, size = (uint32_t)h[2] * 512 - (h[1] ? 512 - h[1] : 0);
        if (size > (uint32_t)fsz) size = fsz;
        if (size < hdr) { free(img); goto out; }
        uint16_t load = psp + 0x10;
        if (((uint32_t)load << 4) + (size - hdr) > (DR_TOP << 4)) { lg("dosrun: %s is too big\n", prog); free(img); goto out; }
        memcpy(dr_m + ((uint32_t)load << 4), img + hdr, size - hdr);
        for (int i = 0; i < h[3]; i++) {
            uint32_t ro = h[12] + i * 4; if (ro + 4 > (uint32_t)fsz) break;
            uint16_t off = *(uint16_t *)(img + ro), seg = *(uint16_t *)(img + ro + 2);
            DM16(((uint32_t)(seg + load) << 4) + off) += load;
        }
        cs = h[11] + load; ip = h[10]; ss = h[7] + load; sp = h[8];
    } else {                                     /* .COM */
        if (fsz > 0xFF00) { free(img); goto out; }
        memcpy(dr_m + pl + 0x100, img, fsz);
        cs = ss = psp; ip = 0x100; sp = 0xFFFE; DM16(pl + 0xFFFE) = 0;
    }
    free(img);

    {
        memset(dr_r, 0, sizeof dr_r);
        dr_r[R_IP].Reg64 = ip; dr_r[R_SP].Reg64 = sp; dr_r[R_FL].Reg64 = 0x202;
        dr_setseg(R_CS, cs); dr_setseg(R_DS, psp); dr_setseg(R_ES, psp); dr_setseg(R_SS, ss);
        rm_from_dr();
        lg("dosrun: %s %s in %s (interpreted)\n", prog, args ? args : "", dr_root);
        HANDLE finished = CreateEventA(NULL, TRUE, FALSE, NULL);
        HANDLE wd = CreateThread(NULL, 0, dr_watchdog, finished, 0, NULL);
        long exits = 0;
        while (!dr_done) {
            long at = rm_run();
            if (at < 0) { if (at == -1) lg("dosrun: stopped at %04x:%04x\n", rm_cs(), rm_ip()); break; }
            exits++;
            if ((uint32_t)at < DR_STUBSEG * 16u || (uint32_t)at >= DR_STUBSEG * 16u + 512 || (at & 1)) {
                lg("dosrun: HLT at %05lx\n", at);
                break;
            }
            rm_to_dr();
            dr_interrupt((int)((at - DR_STUBSEG * 16) / 2));
            rm_from_dr();
        }
        SetEvent(finished); WaitForSingleObject(wd, INFINITE); CloseHandle(wd); CloseHandle(finished);
        if (dr_done == 1) ret = dr_exit_code;
        lg("dosrun: %s ended (%s, code %d, %ld interrupts)\n", prog, dr_done == 1 ? "exit" : "stopped", dr_exit_code, exits);
    }
out:
    for (int i = 5; i < 64; i++) if (dr_h[i]) { CloseHandle(dr_h[i]); dr_h[i] = NULL; }
    if (dr_find && dr_find != INVALID_HANDLE_VALUE) FindClose(dr_find);
    dr_find = NULL;
    VirtualFree(dr_m, 0, MEM_RELEASE); dr_m = NULL;
    return ret;
}
