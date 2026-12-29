/* loader.c: the game's LE executable into guest memory; with TG_DLL, the generated code from game.dll */
#include "rtint.h"
#include "loader.h"

#ifdef TG_DLL
uint32_t tg_nfuncs, tg_file_size, tg_file_crc, tg_entry;
const uint32_t *tg_func_addr;
const gfn *tg_func_ptr;
const tg_module_t *tg_modules;
int tg_nmodules;
#endif

static uint16_t rd16(const uint8_t *b, size_t o) { return b[o] | b[o + 1] << 8; }
static uint32_t rd32(const uint8_t *b, size_t o) { return b[o] | b[o + 1] << 8 | b[o + 2] << 16 | (uint32_t)b[o + 3] << 24; }
static uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1)); }
    return ~c;
}
#ifdef TG_DLL
static int game_dll_try(const char *dll, uint32_t size, uint32_t crc) {
    HMODULE h = LoadLibraryA(dll);
    if (!h) { lg("game.dll: cannot load %s (error %lu)\n", dll, GetLastError()); return 0; }
    #define GDLL(n) GetProcAddress(h, n)
    const uint32_t *fs = (const uint32_t *)GDLL("tg_file_size"), *fc = (const uint32_t *)GDLL("tg_file_crc");
    const uint32_t *nf = (const uint32_t *)GDLL("tg_nfuncs"), *en = (const uint32_t *)GDLL("tg_entry"), *fa = (const uint32_t *)GDLL("tg_func_addr");
    const gfn *fp = (const gfn *)GDLL("tg_func_ptr");
    const tg_module_t *mo = (const tg_module_t *)GDLL("tg_modules");
    const int *nm = (const int *)GDLL("tg_nmodules");
    #undef GDLL
    if (!fs || !fc || !nf || !en || !fa || !fp || !mo || !nm) {
        lg("game.dll: %s lacks the game's tables\n", dll);
        FreeLibrary(h);
        return 0;
    }
    if (*fs != size || *fc != crc) {
        lg("game.dll: made from another REL586.EXE (size %u, this one %u)\n", *fs, size);
        FreeLibrary(h);
        return 0;
    }
    tg_file_size = *fs;
    tg_file_crc = *fc;
    tg_nfuncs = *nf;
    tg_entry = *en;
    tg_func_addr = fa;
    tg_func_ptr = fp;
    tg_modules = mo;
    tg_nmodules = *nm;
    return 1;
}
/* tgsetup.exe next to the program; its exit code */
static DWORD run_tgsetup(const char *args) {
    char cmd[2400]; snprintf(cmd, sizeof cmd, "\"%s\\tgsetup.exe\" %s", data_dir, args);
    lg("tgsetup: %s\n", cmd);
    STARTUPINFOA si; memset(&si, 0, sizeof si); si.cb = sizeof si; PROCESS_INFORMATION pi;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) die("cannot start tgsetup.exe\n");
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return code;
}
/* the first start of the zip version: the discs' files are in the game folder as they were copied
 * (or nothing is yet). tgsetup.exe unpacks and compiles the game, or tells the player what to copy. */
void game_prepare(const char *exe) {
    if (GetFileAttributesA(exe) != INVALID_FILE_ATTRIBUTES) return;
    if (run_tgsetup("/prepare")) { lg("the game is not ready (see tgsetup.log)\n"); exit(3); }
}
/* game.dll next to the program (TG_GAME_DLL names another); missing, or made from another
 * REL586.EXE (the 1.1 update applied since): tgsetup.exe recompiles the player's REL586.EXE first */
void game_dll_load(const char *exe) {
    FILE *f = fopen(exe, "rb"); if (!f) die("cannot open %s\n", exe);
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(n); if (fread(d, 1, n, f) != (size_t)n) die("read %s failed\n", exe); fclose(f);
    uint32_t crc = crc32(d, n); free(d);
    char dll[1100]; snprintf(dll, sizeof dll, "%s\\game.dll", data_dir);
    if (env_on(ENV_GAME_DLL)) snprintf(dll, sizeof dll, "%s", env_str(ENV_GAME_DLL));
    if (game_dll_try(dll, (uint32_t)n, crc)) return;
    if (env_on(ENV_GAME_DLL)) die("%s does not fit %s\n", dll, exe);
    char args[1200]; snprintf(args, sizeof args, "/compile \"%s\"", gamedir);
    if (run_tgsetup(args) || !game_dll_try(dll, (uint32_t)n, crc)) die("The game's code could not be built for this REL586.EXE (see tgsetup.log).\n");
}
#endif
uint32_t load_le(const char *path, uint32_t *esp_out) {
    FILE *f = fopen(path, "rb"); if (!f) die("cannot open %s\n", path);
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(n); if (fread(d, 1, n, f) != (size_t)n) die("read %s failed\n", path); fclose(f);
    if ((uint32_t)n != tg_file_size || crc32(d, n) != tg_file_crc)
        die("%s is not the REL586.EXE this program was recompiled from (size %ld, expected %u)\n", path, n, tg_file_size);
    size_t le = rd32(d, 0x3C);
    if (le + 0xC4 > (size_t)n || d[le] != 'L' || d[le + 1] != 'E') {
        le = 0;
        for (size_t i = 0; i + 0xC4 < (size_t)n; i++)
            if (d[i] == 'L' && d[i + 1] == 'E' && !d[i + 2] && !d[i + 3] && d[i + 9] == 0 && d[i + 8] >= 2 && d[i + 8] <= 5) {
                le = i;
                break;
            }
    }
    size_t stub = 0;
    for (size_t i = 0; i + 0x40 < le; i++) if (d[i] == 'M' && d[i + 1] == 'Z' && rd32(d, i + 0x3C) == le - i) stub = i;
    uint32_t npages = rd32(d, le + 0x14), eip_obj = rd32(d, le + 0x18), eip = rd32(d, le + 0x1C);
    uint32_t esp_obj = rd32(d, le + 0x20), esp = rd32(d, le + 0x24), pagesize = rd32(d, le + 0x28), lastpage = rd32(d, le + 0x2C);
    uint32_t objtab = rd32(d, le + 0x40), nobj = rd32(d, le + 0x44), objpagetab = rd32(d, le + 0x48);
    uint32_t fixpagetab = rd32(d, le + 0x68), fixrectab = rd32(d, le + 0x6C), datapages = rd32(d, le + 0x80);
    struct { uint32_t vsize, base, flags; } ob[16];
    static int page_obj[4096]; static uint32_t page_off[4096];
    for (uint32_t i = 0; i < npages; i++) page_obj[i] = -1;
    for (uint32_t i = 0; i < nobj && i < 16; i++) {
        size_t o = le + objtab + 24 * i;
        ob[i].vsize = rd32(d, o); ob[i].base = rd32(d, o + 4) + SHIFT; ob[i].flags = rd32(d, o + 8);
        uint32_t pi = rd32(d, o + 12), np = rd32(d, o + 16);
        for (uint32_t k = 0; k < np; k++) {
            uint32_t pidx = pi - 1 + k; size_t po = le + objpagetab + 4 * pidx;
            uint32_t num = d[po] << 16 | d[po + 1] << 8 | d[po + 2], pf = d[po + 3];
            if (pf == 0) {
                uint32_t size = pidx + 1 < npages ? pagesize : lastpage;
                memcpy(M + ob[i].base + k * pagesize, d + stub + datapages + (size_t)(num - 1) * pagesize, size);
            }
            page_obj[pidx] = i; page_off[pidx] = k * pagesize;
        }
    }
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
            uint32_t target = ob[tobj - 1].base + toff + add;
            uint16_t sel = (ob[tobj - 1].flags & 4) ? SEL_CODE : SEL_DATA;
            for (int j = 0; j < cnt; j++) {
                int16_t so = has_list ? (int16_t)rd16(d, p + 2 * j) : single;
                if (oi < 0 || (int32_t)page_off[pidx] + so < 0) continue;
                uint32_t at = ob[oi].base + page_off[pidx] + so;
                switch (stype) {
                case 0x07: G32(at) = target; break;
                case 0x08: G32(at) = target - (at + 4); break;
                case 0x06: G32(at) = target; G16(at + 4) = sel; break;
                case 0x05: G16(at) = target & 0xFFFF; break;
                case 0x03: G16(at) = target & 0xFFFF; G16(at + 2) = sel; break;
                case 0x02: G16(at) = sel; break;
                case 0x00: G8(at) = target & 0xFF; break;
                }
            }
            if (has_list) p += 2 * cnt;
        }
    }
    *esp_out = ob[esp_obj - 1].base + esp;
    free(d);
    return ob[eip_obj - 1].base + eip;
}
