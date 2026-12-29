/*
 * Setup for the recompiled game (built into tgsetup.exe): copies the game from the player's own
 * Top Gun: Fire at Will CD 1 (a disc, an .iso image, or a .zip holding the image) into the game
 * folder, then writes the game's settings file. Nothing from the game ships with the program.
 * Windows' own tar.exe (libarchive, part of Windows 10 and 11) reads ISO 9660 images and zip files.
 */
#include "setup.h"
#include "dosrun.h"
#include "log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <commdlg.h>
#include <shellapi.h>

const char *setup_title = "Top Gun: Fire at Will";
#ifndef SETUP_LOG
#define SETUP_LOG "tgsetup.log"               /* where the player is pointed when something fails */
#endif

/* ---------- a small "please wait" window while files are copied ---------- */
static HWND wait_wnd;
void wait_show(const char *text) {
    if (getenv("TG_HEADLESS")) { lg("setup: %s\n", text); return; }   /* automated runs: no window */
    if (!wait_wnd) {
        RECT wa; SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
        int w = 520, h = 120;
        wait_wnd = CreateWindowExA(WS_EX_TOPMOST, "STATIC", text, WS_POPUP | WS_BORDER | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE,
                                   (wa.left + wa.right - w) / 2, (wa.top + wa.bottom - h) / 2, w, h, NULL, NULL, GetModuleHandleA(NULL), NULL);
    } else SetWindowTextA(wait_wnd, text);
    MSG m; while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
}
void wait_hide(void) { if (wait_wnd) { DestroyWindow(wait_wnd); wait_wnd = NULL; } }

/* run a command hidden, keeping the wait window alive; returns the exit code */
DWORD run_hidden(const char *cmdline) {
    char buf[4096]; snprintf(buf, sizeof buf, "%s", cmdline);
    STARTUPINFOA si; memset(&si, 0, sizeof si); si.cb = sizeof si;
    PROCESS_INFORMATION pi;
    lg("setup: %s\n", cmdline);
    if (!CreateProcessA(NULL, buf, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return 9999;
    while (MsgWaitForMultipleObjects(1, &pi.hProcess, FALSE, INFINITE, QS_ALLINPUT) != WAIT_OBJECT_0) {
        MSG m; while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
    }
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return code;
}
int file_exists(const char *p) {
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
int ends_with(const char *s, const char *suf) { size_t a = strlen(s), b = strlen(suf); return a >= b && !_stricmp(s + a - b, suf); }

/* the game's settings file: the CD's INSTALL.INI with the host's sound card, paths and volumes */
static void write_topgun_ini(const char *dir) {
    char src[MAX_PATH], dst[MAX_PATH];
    snprintf(src, sizeof src, "%s\\INSTALL.INI", dir); snprintf(dst, sizeof dst, "%s\\TOPGUN.INI", dir);
    FILE *in = fopen(src, "rb"), *out = fopen(dst, "wb");
    if (!out) die("setup: cannot write %s\n", dst);
    char line[256];
    while (in && fgets(line, sizeof line, in)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '='); size_t kl = eq ? (size_t)(eq - line) : 0;
        #define KEY(k) (eq && kl == strlen(k) && !_strnicmp(line, k, kl))
        if (KEY("Audio")) strcpy(line, "Audio=SB16");
        else if (KEY("PORT")) strcpy(line, "PORT=0x0220");
        else if (KEY("IRQ")) strcpy(line, "IRQ=0x07");
        else if (KEY("DMA")) strcpy(line, "DMA=0x01");
        else if (KEY("JOYSTICK")) strcpy(line, "JOYSTICK=NONE");
        else if (KEY("MASTER_VOLUME")) strcpy(line, "MASTER_VOLUME=5");    /* the game's 8-bit mixer clips above this */
        else if (KEY("THEME")) strcpy(line, "THEME=DEFAULT");            /* each mission's own music (the CD's CUBA forces one theater) */
        else if (KEY("PATH") || KEY("CDPATH")) continue;
        #undef KEY
        fprintf(out, "%s\r\n", line);
    }
    fprintf(out, "PATH=C:\\TOPGUN\r\nCDPATH=D:\\\r\n");
    if (in) fclose(in);
    fclose(out);
}


/* ---------- copy the game from the CDs ---------- */
static char tar[MAX_PATH], setup_tmp[MAX_PATH];

static int names_disc(const char *name, int disc) {
    char up[512], k[4][8]; snprintf(up, sizeof up, "%s", name); _strupr(up);
    snprintf(k[0], 8, "CD%d", disc); snprintf(k[1], 8, "CD %d", disc); snprintf(k[2], 8, "DISK%d", disc); snprintf(k[3], 8, "DISC%d", disc);
    for (int i = 0; i < 4; i++) if (strstr(up, k[i])) return 1;
    return 0;
}

/* A zip may hold both disc images: pick the one for this disc (by its name), else the only one. */
static int zip_member(const char *zip, int disc, char *member, size_t msz) {
    char list[MAX_PATH], cmd[4096]; snprintf(list, sizeof list, "%s\\list.txt", setup_tmp);
    snprintf(cmd, sizeof cmd, "cmd.exe /c \"\"%s\" -tf \"%s\" > \"%s\"\"", tar, zip, list);
    run_hidden(cmd);
    FILE *lf = fopen(list, "r"); char line[512], any[512] = ""; int nisos = 0; member[0] = 0;
    while (lf && fgets(line, sizeof line, lf)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!ends_with(line, ".iso")) continue;
        nisos++; if (!any[0]) snprintf(any, sizeof any, "%s", line);
        if (names_disc(line, disc)) { snprintf(member, msz, "%s", line); break; }
    }
    if (lf) fclose(lf);
    if (!member[0] && disc == 1 && nisos == 1) snprintf(member, msz, "%s", any);
    return member[0] != 0;
}

/* For an image file, an image of the other disc next to it (Top Gun CD1.iso -> Top Gun CD2.iso). */
static int sibling_image(const char *img, int disc, char *out, size_t osz) {
    char d[MAX_PATH]; snprintf(d, sizeof d, "%s", img); char *sl = strrchr(d, '\\'); if (!sl) return 0; *sl = 0;
    char pat[MAX_PATH]; snprintf(pat, sizeof pat, "%s\\*.iso", d);
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat, &fd); if (h == INVALID_HANDLE_VALUE) return 0;
    int found = 0;
    do if (names_disc(fd.cFileName, disc)) { snprintf(out, osz, "%s\\%s", d, fd.cFileName); found = 1; break; }
    while (FindNextFileA(h, &fd));
    FindClose(h);
    return found;
}

/* the disc a folder's files come from: 1, 2, or 0 when there is no DISK.ID ("DISK 1" / "DISK 2") */
static int disc_of(const char *dir) {
    char id[MAX_PATH]; snprintf(id, sizeof id, "%s\\DISK.ID", dir);
    FILE *f = fopen(id, "rb"); int n = 0;
    if (f) { if (fscanf(f, "DISK %d", &n) != 1) n = 0; fclose(f); }
    return n;
}

/* Copy one disc (an .iso, a .zip holding it, or any file on the disc itself) into dest.
 * Returns 0 on success, 3 if it turned out to be the other disc. */
static DWORD copy_disc(const char *pick, int disc, const char *dest) {
    char cmd[4096], iso[MAX_PATH] = "", msg[128];
    CreateDirectoryA(dest, NULL);
    DWORD code = 0;
    if (ends_with(pick, ".zip")) {
        char member[512];
        snprintf(msg, sizeof msg, "Looking for CD %d inside the zip...", disc); wait_show(msg);
        if (!zip_member(pick, disc, member, sizeof member)) return 2;
        snprintf(msg, sizeof msg, "Unpacking the CD %d image from the zip...", disc); wait_show(msg);
        snprintf(cmd, sizeof cmd, "\"%s\" -xf \"%s\" -C \"%s\" \"%s\"", tar, pick, setup_tmp, member);
        code = run_hidden(cmd);
        for (char *c = member; *c; c++) if (*c == '/') *c = '\\';
        snprintf(iso, sizeof iso, "%s\\%s", setup_tmp, member);
    } else if (ends_with(pick, ".iso")) snprintf(iso, sizeof iso, "%s", pick);
    if (code) return code;
    if (iso[0]) {
        snprintf(msg, sizeof msg, "Copying the game from the CD %d image...", disc); wait_show(msg);
        snprintf(cmd, sizeof cmd, "\"%s\" -xf \"%s\" -C \"%s\"", tar, iso, dest);
        code = run_hidden(cmd);
        if (strncmp(iso, setup_tmp, strlen(setup_tmp)) == 0) DeleteFileA(iso);
    } else {                                 /* a file on the disc: copy the whole disc */
        char root[MAX_PATH]; snprintf(root, sizeof root, "%s", pick);
        char *sl = strrchr(root, '\\'); if (sl) *sl = 0;
        snprintf(msg, sizeof msg, "Copying the game from the CD %d disc...", disc); wait_show(msg);
        snprintf(cmd, sizeof cmd, "robocopy.exe \"%s\" \"%s\" /E /NFL /NDL /NJH /NJS /R:1 /W:1", root, dest);
        code = run_hidden(cmd); if (code < 8) code = 0;      /* robocopy: below 8 means success */
    }
    /* the files come off a CD read-only; the game writes its settings and saves */
    snprintf(cmd, sizeof cmd, "attrib.exe -R \"%s\\*\" /S /D", dest); run_hidden(cmd);
    if (code == 0 && disc_of(dest) != disc) code = 3;
    return code;
}

static int pick_file(const char *title, char *pick, size_t psz) {
    OPENFILENAMEA of; memset(&of, 0, sizeof of); of.lStructSize = sizeof of;
    of.lpstrFilter = "Top Gun disc (*.iso; *.zip; INSTALL.EXE)\0*.iso;*.zip;INSTALL.EXE\0All files\0*.*\0";
    pick[0] = 0; of.lpstrFile = pick; of.nMaxFile = psz; of.lpstrTitle = title;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameA(&of);
}

/* CD 2 holds the movies and voices of the later theaters; the game folder keeps it in CD2\. */
static int is_image(const char *p) { return ends_with(p, ".iso") || ends_with(p, ".zip"); }

/* quiet: automated runs only (no questions). From real discs, the player is asked to swap CD 1
 * for CD 2 in the same drive. */
static void setup_cd2(const char *dir, const char *cd1_pick, int quiet) {
    char cd2dir[MAX_PATH], probe[MAX_PATH]; snprintf(cd2dir, sizeof cd2dir, "%s\\CD2", dir);
    snprintf(probe, sizeof probe, "%s\\DISK.ID", cd2dir);
    if (file_exists(probe)) return;
    char pick[MAX_PATH] = "";
    int from_disc = 0;
    const char *given = getenv("TG_SETUP_SOURCE2");
    if (given && *given) snprintf(pick, sizeof pick, "%s", given);
    else if (cd1_pick && ends_with(cd1_pick, ".zip")) snprintf(pick, sizeof pick, "%s", cd1_pick);   /* both images in one zip */
    else if (cd1_pick && ends_with(cd1_pick, ".iso")) sibling_image(cd1_pick, 2, pick, sizeof pick);
    else if (cd1_pick && *cd1_pick) from_disc = 1;
    if (from_disc || (pick[0] && !is_image(pick) && cd1_pick && !is_image(cd1_pick) && toupper((unsigned char)pick[0]) == toupper((unsigned char)cd1_pick[0]))) {
        /* the same drive as CD 1: ask for the disc swap first */
        from_disc = 1;
        snprintf(pick, sizeof pick, "%s", cd1_pick);
    }
    for (int tries = 0;; tries++) {
        if (from_disc && !quiet) {
            int r = MessageBoxA(NULL, tries ? "That's still not CD 2. Put Top Gun: Fire at Will CD 2 in the drive, then click OK."
                                            : "CD 1 is copied. Now take it out, put Top Gun: Fire at Will CD 2 in the same drive, then click OK.",
                                setup_title, MB_OKCANCEL | MB_ICONINFORMATION);
            if (r != IDOK) break;
        }
        if (pick[0]) {
            DWORD code = copy_disc(pick, 2, cd2dir);
            wait_hide();
            if (code == 0) { lg("setup: CD 2 copied to %s\n", cd2dir); return; }
            lg("setup: CD 2 copy from %s failed (code %lu)\n", pick, code);
            char cmd[1024]; snprintf(cmd, sizeof cmd, "cmd.exe /c rmdir /s /q \"%s\"", cd2dir); run_hidden(cmd);   /* no half copy */
        }
        if (quiet) return;
        if (from_disc) continue;
        int r = MessageBoxA(NULL, pick[0] ? "That isn't CD 2. Choose CD 2 again: the later theaters need its movies and voices."
                                          : "Now CD 2, which holds the movies and voices for the later theaters.\n\n"
                                            "Choose its disc image (.iso), a .zip that contains it, or any file on the disc.",
                            setup_title, MB_OKCANCEL | MB_ICONINFORMATION);
        if (r != IDOK || !pick_file("Choose your Top Gun: Fire at Will CD 2", pick, sizeof pick)) break;
    }
    MessageBoxA(NULL, "CD 2 was not copied. You can add it any time with \"Add CD 2\" in the Start menu.", setup_title,
                MB_OK | MB_ICONINFORMATION);
}

/* ---------- the official version 1.1 update, from the player's own copy ----------
 * TGV11.EXE (Spectrum HoloByte, 1996) is a self-extracting DOS archive; its INSTALL.EXE runs the
 * RTPatch program $$DOIT$$.EXE on TOPGUN.OVL (the installed REL586.EXE or REL586_8.EXE). Both run
 * here in a small real-mode DOS (dosrun.c), unchanged. Accepted: TGV11.EXE, or any file of its
 * unpacked contents ($$DOIT$$.EXE with TGV11_16.RTP / TGV11_8.RTP beside it). */
#define V10_SIZE 1753157
#define V11_SIZE 1757749
static long file_size(const char *p) {
    WIN32_FILE_ATTRIBUTE_DATA a; return GetFileAttributesExA(p, GetFileExInfoStandard, &a) ? (long)a.nFileSizeLow : -1;
}
static int is_patch_machinery(const char *name) {
    static const char *skip[] = { "$$DOIT$$.EXE", "INSTALL.EXE", "CLEAN.BAT", "TOPGUN.OVL", "TGV11.EXE", NULL };
    for (int i = 0; skip[i]; i++) if (!_stricmp(name, skip[i])) return 1;
    return ends_with(name, ".RTP");
}
/* a TGV11 file in dir (the archive, or $$DOIT$$.EXE next to the patch files) */
static int find_v11(const char *dir, char *out, size_t n) {
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%s\\TGV11_16.RTP", dir);
    if (file_exists(p)) { snprintf(out, n, "%s", p); return 1; }
    snprintf(p, sizeof p, "%s\\TGV11*.EXE", dir);
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(p, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    snprintf(out, n, "%s\\%s", dir, fd.cFileName); FindClose(h); return 1;
}
/* 0: updated (or already 1.1), else a failure the log explains */
static int apply_v11(const char *gamedir, const char *patch) {
    char exe16[MAX_PATH], work[MAX_PATH], p[MAX_PATH], q[MAX_PATH], cmd[4096];
    snprintf(exe16, sizeof exe16, "%s\\REL586.EXE", gamedir);
    long sz = file_size(exe16);
    if (sz == V11_SIZE) { lg("setup: the game is version 1.1 already\n"); return 0; }
    if (sz != V10_SIZE) { lg("setup: REL586.EXE is not version 1.0 (%ld bytes), not updating\n", sz); return 1; }
    snprintf(work, sizeof work, "%s\\V11WORK", gamedir);
    snprintf(cmd, sizeof cmd, "cmd.exe /c rmdir /s /q \"%s\"", work); run_hidden(cmd);
    if (!CreateDirectoryA(work, NULL)) { lg("setup: cannot make %s\n", work); return 2; }
    wait_show("Applying the version 1.1 update...");
    char src[MAX_PATH]; snprintf(src, sizeof src, "%s", patch); char *sl = strrchr(src, '\\'); const char *base = sl ? sl + 1 : src;
    static char out[32768]; int rc = 2;
    if (ends_with(patch, ".RTP") || !_stricmp(base, "$$DOIT$$.EXE")) {      /* the unpacked files: copy them all */
        if (sl) *sl = 0;
        snprintf(cmd, sizeof cmd, "robocopy.exe \"%s\" \"%s\" /NFL /NDL /NJH /NJS /R:1 /W:1 /XF TOPGUN.OVL REL586*.EXE", sl ? src : ".",
                 work);
        run_hidden(cmd);
    } else {                                                               /* the self-extracting archive */
        snprintf(p, sizeof p, "%s\\TGV11.EXE", work);
        if (!CopyFileA(patch, p, FALSE)) { lg("setup: cannot copy %s\n", patch); goto done; }
        int code = dos_run(work, "TGV11.EXE", "", out, sizeof out);
        lg("setup: TGV11.EXE (code %d):\n%s\n", code, out);
        snprintf(p, sizeof p, "%s\\$$DOIT$$.EXE", work);
        if (!file_exists(p)) {                                             /* else let Windows' tar unpack it (zip-based archives) */
            snprintf(cmd, sizeof cmd, "\"%s\" -xf \"%s\" -C \"%s\"", tar, patch, work); run_hidden(cmd);
        }
        snprintf(p, sizeof p, "%s\\TGV11.EXE", work); DeleteFileA(p);
    }
    snprintf(p, sizeof p, "%s\\$$DOIT$$.EXE", work);
    if (!file_exists(p)) { lg("setup: %s does not hold the Top Gun 1.1 update\n", patch); goto done; }
    static const char *exes[2] = { "REL586.EXE", "REL586_8.EXE" }, *rtps[2] = { "TGV11_16.RTP", "TGV11_8.RTP" };
    int patched = 0;
    for (int i = 0; i < 2; i++) {
        snprintf(p, sizeof p, "%s\\%s", work, rtps[i]); snprintf(q, sizeof q, "%s\\%s", gamedir, exes[i]);
        if (!file_exists(p) || !file_exists(q)) continue;
        snprintf(p, sizeof p, "%s\\TOPGUN.OVL", work);
        if (!CopyFileA(q, p, FALSE)) goto done;
        int code = dos_run(work, "$$DOIT$$.EXE", rtps[i], out, sizeof out);
        lg("setup: $$DOIT$$ %s (code %d):\n%s\n", rtps[i], code, out);
        if (code != 0 || !strstr(out, "Passed") || file_size(p) == file_size(q)) { lg("setup: patching %s failed\n", exes[i]); goto done; }
        if (!MoveFileExA(p, q, MOVEFILE_REPLACE_EXISTING)) goto done;
        patched++;
    }
    if (file_size(exe16) != V11_SIZE) { lg("setup: REL586.EXE was not updated\n"); goto done; }
    /* the rest of the update (its readme, FAQ, joystick file) goes into the game folder, as the
     * archive itself would have put it there */
    snprintf(p, sizeof p, "%s\\*", work);
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(p, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || is_patch_machinery(fd.cFileName)) continue;
            snprintf(p, sizeof p, "%s\\%s", work, fd.cFileName); snprintf(q, sizeof q, "%s\\%s", gamedir, fd.cFileName);
            CopyFileA(p, q, FALSE); SetFileAttributesA(q, FILE_ATTRIBUTE_NORMAL);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    lg("setup: updated to version 1.1 (%d programs patched)\n", patched);
    rc = 0;
done:
    snprintf(cmd, sizeof cmd, "cmd.exe /c rmdir /s /q \"%s\"", work); run_hidden(cmd);
    wait_hide();
    return rc;
}

static void v11_report(int rc, int quiet) {
    if (rc && !quiet) MessageBoxA(NULL, "The version 1.1 update could not be applied (see " SETUP_LOG "). The game is still version 1.0, which works too.",
                                  setup_title, MB_OK | MB_ICONWARNING);
}

/* INSTALL.RES on CD 1 is a zip of the installed game, the executables included */
static DWORD unpack_install_res(const char *dir) {
    char cmd[4096];
    wait_show("Installing...");
    snprintf(cmd, sizeof cmd, "\"%s\" -xf \"%s\\INSTALL.RES\" -C \"%s\"", tar, dir, dir);
    DWORD code = run_hidden(cmd);
    snprintf(cmd, sizeof cmd, "attrib.exe -R \"%s\\*\" /S /D", dir); run_hidden(cmd);
    return code;
}

/* ask_cd2: started with /cd2 to add CD 2 to an existing game. */
void setup_game_folder(const char *dir, int ask_cd2) {
    char probe[MAX_PATH]; snprintf(probe, sizeof probe, "%s\\REL586.EXE", dir);
    char sys[MAX_PATH]; GetSystemDirectoryA(sys, sizeof sys);
    snprintf(tar, sizeof tar, "%s\\tar.exe", sys);
    GetTempPathA(sizeof setup_tmp, setup_tmp);
    strncat(setup_tmp, "tgvm_setup", sizeof setup_tmp - strlen(setup_tmp) - 1);
    CreateDirectoryA(setup_tmp, NULL);
    const char *unattended = getenv("TG_SETUP_SOURCE");   /* setup from a given image, zip or disc file */
    if (unattended && !*unattended) unattended = NULL;
    if (file_exists(probe)) {   /* the game is there already: only CD 2 may be added */
        if (ask_cd2 || getenv("TG_SETUP_SOURCE2") || unattended) setup_cd2(dir, unattended, getenv("TG_HEADLESS") != NULL);
        if (getenv("TG_SETUP_PATCH") && *getenv("TG_SETUP_PATCH")) v11_report(apply_v11(dir, getenv("TG_SETUP_PATCH")), getenv("TG_HEADLESS") != NULL);
        if (ask_cd2) { char cd2[MAX_PATH]; snprintf(cd2, sizeof cd2, "%s\\CD2\\DISK.ID", dir);
            MessageBoxA(NULL, file_exists(cd2) ? "CD 2 is in place." : "CD 2 was not added.", setup_title, MB_OK | MB_ICONINFORMATION); }
        return;
    }
    if (ask_cd2) {
        MessageBoxA(NULL, "Install the game from CD 1 first: start it normally.", setup_title, MB_OK | MB_ICONINFORMATION);
        return;
    }
    lg("setup: no game in %s\n", dir);
    if (!file_exists(tar)) {
        MessageBoxA(NULL, "This setup needs tar.exe, which comes with Windows 10 (1803) and later.", setup_title, MB_OK | MB_ICONERROR);
        ExitProcess(1);
    }
    for (;;) {
        char pick[MAX_PATH] = "";
        if (unattended) snprintf(pick, sizeof pick, "%s", unattended);
        else {
            int r = MessageBoxA(NULL,
                "Welcome. The game itself isn't included: it is copied from your own Top Gun: Fire at Will CDs.\n\n"
                "Next, choose CD 1:\n"
                "  - its disc image (.iso), or a .zip that contains it\n"
                "  - any file on the CD 1 disc itself (for example INSTALL.EXE), if it is in a drive\n\n"
                "About 1 GB is copied for both CDs.", setup_title, MB_OKCANCEL | MB_ICONINFORMATION);
            if (r != IDOK || !pick_file("Choose your Top Gun: Fire at Will CD 1", pick, sizeof pick)) ExitProcess(1);
        }
        CreateDirectoryA(dir, NULL);
        DWORD code = copy_disc(pick, 1, dir);
        char res[MAX_PATH]; snprintf(res, sizeof res, "%s\\INSTALL.RES", dir);
        if (code == 0 && file_exists(res)) {
            code = unpack_install_res(dir);
        }
        wait_hide();
        if (code == 0 && file_exists(probe)) {
            write_topgun_ini(dir);
            lg("setup: game copied to %s\n", dir);
            setup_cd2(dir, pick, getenv("TG_HEADLESS") != NULL);
            {   /* the 1.1 update: given by the installer, or kept next to the CD 1 image */
                char v11[MAX_PATH] = "", cdir[MAX_PATH]; const char *gp = getenv("TG_SETUP_PATCH");
                if (gp && *gp) snprintf(v11, sizeof v11, "%s", gp);
                else if (is_image(pick)) {
                    snprintf(cdir, sizeof cdir, "%s", pick);
                    char *s = strrchr(cdir, '\\');
                    if (s) {
                        *s = 0;
                        find_v11(cdir, v11, sizeof v11);
                    }
                }
                if (v11[0]) v11_report(apply_v11(dir, v11), getenv("TG_HEADLESS") != NULL);
            }
            if (!unattended) MessageBoxA(NULL, "Done. The game is ready.\n\nAlt+Enter switches between a window and full screen. "
                              "Display and sound options are in tgvm.ini next to the program.", setup_title, MB_OK | MB_ICONINFORMATION);
            return;
        }
        lg("setup: copy failed (code %lu)\n", code);
        if (unattended) die("setup: could not copy the game from %s\n", unattended);
        MessageBoxA(NULL, "That doesn't look like Top Gun: Fire at Will CD 1. Please try again.", setup_title, MB_OK | MB_ICONWARNING);
    }
}

/* a message to the player (only logged in automated runs); 1 for OK */
static int tell(UINT flags, const char *text) {
    lg("setup: %s\n", text);
    return getenv("TG_HEADLESS") || MessageBoxA(NULL, text, setup_title, flags) == IDOK;
}
int setup_copied_discs(const char *dir, const char *app_dir) {
    char exe[MAX_PATH], ini[MAX_PATH], res[MAX_PATH], cd2[MAX_PATH], cmd[4096], msg[2048], sys[MAX_PATH];
    snprintf(exe, sizeof exe, "%s\\REL586.EXE", dir);
    snprintf(ini, sizeof ini, "%s\\TOPGUN.INI", dir);
    snprintf(res, sizeof res, "%s\\INSTALL.RES", dir);
    snprintf(cd2, sizeof cd2, "%s\\CD2", dir);
    GetSystemDirectoryA(sys, sizeof sys);
    snprintf(tar, sizeof tar, "%s\\tar.exe", sys);
    if (!file_exists(exe)) {                 /* else unpacked already, or a copy of an installed game */
        if (!file_exists(res) || disc_of(dir) != 1) {
            snprintf(msg, sizeof msg, "%s\n\n"
                     "1. Copy everything on Top Gun: Fire at Will CD 1 into\n    %s\n"
                     "2. Copy everything on CD 2 into\n    %s\n"
                     "3. Start topgun.exe again.",
                     disc_of(dir) == 2 ? "The game folder holds CD 2's files, not CD 1's. Empty it first." : "The game isn't here yet. It has to come from your own CDs.",
                     dir, cd2);
            tell(MB_OK | MB_ICONINFORMATION, msg);
            return 0;
        }
        if (disc_of(cd2) != 2) {
            snprintf(msg, sizeof msg, "CD 2's files are not in\n    %s\n\nWithout them the later theaters have no movies and voices. "
                     "You can copy them there now or at any later time.\n\nContinue without CD 2?", cd2);
            if (!tell(MB_OKCANCEL | MB_ICONINFORMATION, msg)) return 0;
        }
        /* the files may have come off the CD read-only; the game writes its settings and saves */
        snprintf(cmd, sizeof cmd, "attrib.exe -R \"%s\\*\" /S /D", dir); run_hidden(cmd);
        DWORD code = unpack_install_res(dir);
        wait_hide();
        if (code || !file_exists(exe)) {
            lg("setup: unpacking %s failed (code %lu)\n", res, code);
            DeleteFileA(exe);                /* so the next start tries again */
            tell(MB_OK | MB_ICONERROR, "The game could not be unpacked. Is there enough free space, and can this folder be written to? "
                 "If CD 1 was not copied completely, copy it again. The details are in " SETUP_LOG ".");
            return 0;
        }
        write_topgun_ini(dir);
    } else if (!file_exists(ini)) write_topgun_ini(dir);
    char v11[MAX_PATH] = "";
    if ((find_v11(app_dir, v11, sizeof v11) || find_v11(dir, v11, sizeof v11)) && file_size(exe) == V10_SIZE)
        v11_report(apply_v11(dir, v11), getenv("TG_HEADLESS") != NULL);
    return 1;
}
