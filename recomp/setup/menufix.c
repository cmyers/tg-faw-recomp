/*
 * "EXIT TO DOS" on the main menu becomes "EXIT": there is no DOS to go back to.
 * The label is two pictures inside the game's TOPGUN.RES (a zip): MMAINOFF.BM (all main-menu
 * labels) and MDOSP.BM (the highlighted label). BM = u16 width, u16 height, 12 bytes, then one
 * byte per pixel, 0xFF transparent. Setup takes both out of the player's own TOPGUN.RES (with
 * Windows' tar.exe), cuts the words after "EXIT", centres it, and writes TOPGUN_TGVM.RES next to
 * the original: the same zip with those two entries replaced (stored, uncompressed). host_path()
 * serves that file whenever the game opens TOPGUN.RES. TG_NO_DATA_FIXES turns it off.
 */
#include "menufix.h"
#include "log.h"
#include "bytes.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
static uint32_t crc_table[256];
static uint32_t crc32_buf(const uint8_t *p, size_t n) {
    if (!crc_table[1]) for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[i] = c;
    }
    uint32_t c = 0xFFFFFFFFu;
    while (n--) c = crc_table[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}
static uint8_t *read_all(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long l = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(l > 0 ? l : 1); if (b && fread(b, 1, l, f) != (size_t)l) { free(b); b = NULL; }
    fclose(f); if (b) *n = l; return b;
}
/* the label's bottom text band and its columns: the first word ends at the first gap >= 4 columns */
static int exit_word(const uint8_t *bm, int *x0, int *x1, int *wend, int *y0, int *y1) {
    int w = rd16(bm, 0), h = rd16(bm, 2); const uint8_t *px = bm + 16;
    int yb = -1; for (int y = h - 1; y >= 0 && yb < 0; y--) for (int x = 0; x < w; x++) if (px[y * w + x] != 0xFF) { yb = y; break; }
    if (yb < 0) return 0;
    int yt = yb;
    for (;;) {
        int any = 0;
        if (yt == 0) break;
        for (int x = 0; x < w; x++) if (px[(yt - 1) * w + x] != 0xFF) {
            any = 1;
            break;
        }
        if (!any) break;
        yt--;
    }
    int first = -1, last = -1, end = -1, gap = 0;
    for (int x = 0; x < w; x++) {
        int any = 0; for (int y = yt; y <= yb; y++) if (px[y * w + x] != 0xFF) { any = 1; break; }
        if (any) { if (first < 0) first = x; last = x; if (end < 0 && gap >= 4 && first >= 0 && x > first) end = x - gap - 1; gap = 0; }
        else if (first >= 0) gap++;
    }
    if (first < 0 || end < 0) return 0;
    *x0 = first; *x1 = last; *wend = end; *y0 = yt; *y1 = yb; return 1;
}
/* keep only the first word of the bottom label, moved right by shift */
static void exit_only(uint8_t *bm, int shift) {
    int w = rd16(bm, 0), x0, x1, we, y0, y1; uint8_t *px = bm + 16;
    if (!exit_word(bm, &x0, &x1, &we, &y0, &y1)) return;
    for (int y = y0; y <= y1; y++) {
        uint8_t row[1024]; if (w > 1024) return;
        memset(row, 0xFF, w);
        for (int x = x0; x <= we; x++) if (x + shift >= 0 && x + shift < w) row[x + shift] = px[y * w + x];
        for (int x = x0; x <= x1; x++) px[y * w + x] = 0xFF;
        for (int x = 0; x < w; x++) if (row[x] != 0xFF) px[y * w + x] = row[x];
    }
}
static uint8_t *tar_member(const char *zip, const char *name, size_t *n) {
    char tmp[MAX_PATH], cmd[2048], out[MAX_PATH], sys[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp); strncat(tmp, "tgvm_menu", sizeof tmp - strlen(tmp) - 1); CreateDirectoryA(tmp, NULL);
    GetSystemDirectoryA(sys, sizeof sys);
    snprintf(cmd, sizeof cmd, "\"%s\\tar.exe\" -xf \"%s\" -C \"%s\" %s", sys, zip, tmp, name);
    STARTUPINFOA si; memset(&si, 0, sizeof si); si.cb = sizeof si; PROCESS_INFORMATION pi;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return NULL;
    WaitForSingleObject(pi.hProcess, 30000); CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    snprintf(out, sizeof out, "%s\\%s", tmp, name);
    uint8_t *b = read_all(out, n); DeleteFileA(out); return b;
}
void menu_exit_fix(const char *dir) {
    if (getenv("TG_NO_DATA_FIXES")) return;
    char res[MAX_PATH], dst[MAX_PATH];
    snprintf(res, sizeof res, "%s\\TOPGUN.RES", dir);
    snprintf(dst, sizeof dst, "%s\\TOPGUN_TGVM.RES", dir);
    WIN32_FILE_ATTRIBUTE_DATA a, b;
    if (!GetFileAttributesExA(res, GetFileExInfoStandard, &a)) return;
    if (GetFileAttributesExA(dst, GetFileExInfoStandard, &b) && CompareFileTime(&b.ftLastWriteTime, &a.ftLastWriteTime) >= 0) return;
    size_t nm, nh, nz; uint8_t *mo = tar_member(res, "MMAINOFF.BM", &nm), *mp = tar_member(res, "MDOSP.BM", &nh), *z = read_all(res, &nz);
    int ok = 0;
    if (mo && mp && z && nm > 16 && nh > 16 && rd16(mo, 0) * rd16(mo, 2) + 16 <= (int)nm && rd16(mp, 0) * rd16(mp, 2) + 16 <= (int)nh) {
        int x0, x1, we, y0, y1;
        if (exit_word(mp, &x0, &x1, &we, &y0, &y1)) {
            int shift = (x0 + x1) / 2 - (x0 + we) / 2;   /* centre "EXIT" where "EXIT TO DOS" was centred */
            exit_only(mp, shift); exit_only(mo, shift);
            /* rebuild the zip: every entry as it was, except these two, stored */
            size_t e = nz >= 22 ? nz - 22 : 0; while (e > 0 && rd32(z, e) != 0x06054b50) e--;
            if (rd32(z, e) == 0x06054b50) {
                uint32_t nent = rd16(z, e + 10), cdoff = rd32(z, e + 16);
                uint8_t *out = malloc(nz + nm + nh + 65536), *cd = malloc(nent * 128 + 65536); size_t o = 0, c = 0;
                size_t p = cdoff; ok = 1;
                for (uint32_t i = 0; i < nent && ok; i++) {
                    if (rd32(z, p) != 0x02014b50) { ok = 0; break; }
                    uint32_t csz = rd32(z, p + 20), nl = rd16(z, p + 28), xl = rd16(z, p + 30), cl = rd16(z, p + 32), lo = rd32(z, p + 42);
                    const char *nmz = (const char *)z + p + 46;
                    const uint8_t *rep = NULL; size_t rn = 0;
                    if (nl == 11 && !_strnicmp(nmz, "MMAINOFF.BM", 11)) { rep = mo; rn = nm; }
                    if (nl == 8 && !_strnicmp(nmz, "MDOSP.BM", 8)) { rep = mp; rn = nh; }
                    uint32_t lnl = rd16(z, lo + 26), lxl = rd16(z, lo + 28), hdr = 30 + lnl + lxl;
                    memcpy(cd + c, z + p, 46 + nl + xl + cl);
                    uint32_t newoff = o;
                    memcpy(out + o, z + lo, hdr);
                    if (rep) {
                        uint32_t crc = crc32_buf(rep, rn);
                        uint8_t *lh = out + o; lh[8] = 0; lh[9] = 0;                       /* method: stored */
                        memcpy(lh + 14, &crc, 4); memcpy(lh + 18, &rn, 4); memcpy(lh + 22, &rn, 4);
                        uint8_t *ch = cd + c; ch[10] = 0; ch[11] = 0;
                        memcpy(ch + 16, &crc, 4); memcpy(ch + 20, &rn, 4); memcpy(ch + 24, &rn, 4);
                        memcpy(out + o + hdr, rep, rn); o += hdr + rn;
                    } else { memcpy(out + o + hdr, z + lo + hdr, csz); o += hdr + csz; }
                    memcpy(cd + c + 42, &newoff, 4);
                    c += 46 + nl + xl + cl; p += 46 + nl + xl + cl;
                }
                if (ok) {
                    uint32_t cdstart = o, cdsize = c;
                    memcpy(out + o, cd, c); o += c;
                    memcpy(out + o, z + e, 22); memcpy(out + o + 12, &cdsize, 4); memcpy(out + o + 16, &cdstart, 4); o += 22;
                    FILE *f = fopen(dst, "wb"); ok = f && fwrite(out, 1, o, f) == o; if (f) fclose(f);
                    if (!ok) DeleteFileA(dst);
                }
                free(out); free(cd);
            }
        }
    }
    lg("menu: \"EXIT TO DOS\" -> \"EXIT\" %s\n", ok ? "(TOPGUN_TGVM.RES written)" : "not applied");
    free(mo); free(mp); free(z);
}
