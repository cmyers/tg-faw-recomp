/*
 * tgsetup: setup helper for the recompiled game (topgun.exe). Run by the installer and by
 * topgun.exe; it needs no hypervisor and no tools beyond what it is shipped with.
 *
 *   tgsetup.exe /install CD1 [CD2] [/patch TGV11.EXE]   copy the game from the player's CDs, then /compile
 *   tgsetup.exe /patch TGV11.EXE                        apply the player's 1.1 update, then /compile
 *   tgsetup.exe /cd2                                    add CD 2 to an installed game
 *   tgsetup.exe /prepare                                the zip version: the discs' files were copied into game\ and
 *                                                       game\CD2 by hand; unpack them, then /compile
 *   tgsetup.exe /compile [GAMEDIR]                      recompile GAMEDIR\REL586.EXE into game.dll
 *
 * Copying (setup.c), the 1.1 update (dosrun.c with the rmcpu.c real-mode interpreter) and the
 * "EXIT" menu label (menufix.c) are in this folder too. /compile runs tgrc.exe on the player's
 * REL586.EXE (and the sound drivers in their HMIDRV.386) into a temporary folder and builds
 * game.dll from it with the bundled gcc (gcc\, linked against libtopgun.a), or TinyCC (tcc\,
 * linked against topgun.def) if gcc fails; both link to topgun.exe's exports. The generated C
 * is deleted afterwards: it is a translation of the player's game and stays on their PC only as
 * the compiled game.dll. Everything is logged to tgsetup.log next to the program.
 * Build: recomp/build_dist.sh (MinGW).
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include "log.h"
#include "dosrun.h"
#include "setup.h"
#include "menufix.h"

static FILE *logfp;
static char app_dir[MAX_PATH];
void lg(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vfprintf(logfp ? logfp : stderr, fmt, ap); va_end(ap);
    if (logfp) fflush(logfp);
}
void die(const char *fmt, ...) {
    char buf[2048]; va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    lg("%s", buf);
    if (!getenv("TG_HEADLESS")) MessageBoxA(NULL, buf, "Top Gun: Fire at Will", MB_OK | MB_ICONERROR);
    ExitProcess(1);
}


/* ---------- /compile ---------- */
static DWORD run_logged(const char *cmdline, const char *outfile) {
    char buf[8192]; snprintf(buf, sizeof buf, "%s", cmdline);
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE out = CreateFileA(outfile, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, NULL);
    STARTUPINFOA si; memset(&si, 0, sizeof si); si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = out; si.hStdError = out; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi;
    lg("compile: %s\n", cmdline);
    if (!CreateProcessA(NULL, buf, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) { CloseHandle(out); return 9999; }
    CloseHandle(out);
    while (MsgWaitForMultipleObjects(1, &pi.hProcess, FALSE, INFINITE, QS_ALLINPUT) != WAIT_OBJECT_0) {
        MSG m; while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
    }
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return code;
}
static void log_file(const char *path) {
    FILE *f = fopen(path, "r"); if (!f) return;
    char line[1024]; int n = 0; while (fgets(line, sizeof line, f) && n++ < 200) lg("  %s", line);
    fclose(f);
}
static void rmtree(const char *dir) {
    char cmd[MAX_PATH + 64];
    snprintf(cmd, sizeof cmd, "cmd.exe /c rmdir /s /q \"%s\"", dir);
    run_hidden(cmd);
}

/* Compile the C files tgrc wrote into tmp (several compilers at once, one per processor) and link
 * them into game.dll next to the program. gcc: -O1, linked against libtopgun.a (topgun.exe's
 * import library); TinyCC: linked against topgun.def. Returns 1 when game.dll is in place. */
static int build_dll(int use_gcc, const char *tmp, char files[][MAX_PATH], int nf) {
    static char cmd[32768]; char out[MAX_PATH], dll[MAX_PATH], newdll[MAX_PATH];
    const char *name = use_gcc ? "gcc" : "TinyCC";
    wait_show(use_gcc ? "Preparing the game for this PC: compiling (about a minute)..." : "Preparing the game for this PC: compiling...");
    double t0 = GetTickCount64() / 1000.0;
    if (use_gcc) {   /* cc1.exe (in libexec) finds its DLLs in gcc\bin through PATH */
        static char path[32768]; char old[30000] = ""; GetEnvironmentVariableA("PATH", old, sizeof old);
        snprintf(path, sizeof path, "%s\\gcc\\bin;%s", app_dir, old); SetEnvironmentVariableA("PATH", path);
    }
    SYSTEM_INFO si; GetSystemInfo(&si); int par = (int)si.dwNumberOfProcessors; if (par < 1) par = 1; if (par > 32) par = 32;
    if (getenv("TG_JOBS") && atoi(getenv("TG_JOBS")) > 0) par = atoi(getenv("TG_JOBS"));
    HANDLE procs[64]; int pidx[64], running = 0, next = 0, failed = 0;
    while ((next < nf || running) && !failed) {
        while (running < par && next < nf) {
            if (use_gcc) snprintf(cmd, sizeof cmd, "\"%s\\gcc\\bin\\gcc.exe\" -c -O1 -fno-strict-aliasing -fwrapv -w -DTG_GAME_DLL -I\"%s\\include\" -I\"%s\" \"%s\\%s.c\" -o \"%s\\%s.o\"",
                              app_dir, app_dir, tmp, tmp, files[next], tmp, files[next]);
            else snprintf(cmd, sizeof cmd, "\"%s\\tcc\\tcc.exe\" -c -DTG_GAME_DLL -I\"%s\\include\" -I\"%s\" \"%s\\%s.c\" -o \"%s\\%s.o\"",
                          app_dir, app_dir, tmp, tmp, files[next], tmp, files[next]);
            char olog[MAX_PATH]; snprintf(olog, sizeof olog, "%s\\%s.log", tmp, files[next]);
            SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
            HANDLE ho = CreateFileA(olog, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, NULL);
            STARTUPINFOA st;
            memset(&st, 0, sizeof st);
            st.cb = sizeof st;
            st.dwFlags = STARTF_USESTDHANDLES;
            st.hStdOutput = ho;
            st.hStdError = ho;
            PROCESS_INFORMATION pi;
            if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, NULL, NULL, &st, &pi)) {
                CloseHandle(ho);
                lg("compile: cannot start %s\n", name);
                failed = 1;
                break;
            }
            CloseHandle(ho); CloseHandle(pi.hThread);
            procs[running] = pi.hProcess; pidx[running] = next; running++; next++;
        }
        if (!running) break;
        DWORD w = MsgWaitForMultipleObjects(running, procs, FALSE, INFINITE, QS_ALLINPUT);
        if (w >= WAIT_OBJECT_0 + (DWORD)running) { MSG m; while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&m); continue; }
        int k = (int)(w - WAIT_OBJECT_0); DWORD c = 1; GetExitCodeProcess(procs[k], &c); CloseHandle(procs[k]);
        if (c) {
            char olog[MAX_PATH]; snprintf(olog, sizeof olog, "%s\\%s.log", tmp, files[pidx[k]]);
            lg("compile: %s failed on %s.c (code %lu):\n", name, files[pidx[k]], c); log_file(olog); failed = 1;
        }
        procs[k] = procs[running - 1]; pidx[k] = pidx[running - 1]; running--;
    }
    for (int k = 0; k < running; k++) { WaitForSingleObject(procs[k], INFINITE); CloseHandle(procs[k]); }
    if (failed) return 0;
    lg("compile: %d files compiled with %s in %.0f s (%d at once)\n", nf, name, GetTickCount64() / 1000.0 - t0, par);

    wait_show("Preparing the game for this PC: linking...");
    snprintf(dll, sizeof dll, "%s\\game.dll", app_dir); snprintf(newdll, sizeof newdll, "%s\\game.dll.new", app_dir);
    size_t l = use_gcc ? snprintf(cmd, sizeof cmd, "\"%s\\gcc\\bin\\gcc.exe\" -shared -static-libgcc -s -o \"%s\"", app_dir, newdll)
                       : snprintf(cmd, sizeof cmd, "\"%s\\tcc\\tcc.exe\" -shared -o \"%s\"", app_dir, newdll);
    for (int i = 0; i < nf; i++) l += snprintf(cmd + l, sizeof cmd - l, " \"%s\\%s.o\"", tmp, files[i]);
    snprintf(cmd + l, sizeof cmd - l, use_gcc ? " \"%s\\libtopgun.a\"" : " \"%s\\topgun.def\"", app_dir);
    snprintf(out, sizeof out, "%s\\link.out", tmp);
    DWORD code = run_logged(cmd, out); log_file(out);
    if (code || !file_exists(newdll)) {
        lg("compile: linking game.dll with %s failed (code %lu)\n", name, code);
        DeleteFileA(newdll);
        return 0;
    }
    if (!MoveFileExA(newdll, dll, MOVEFILE_REPLACE_EXISTING)) {
        lg("compile: cannot replace %s (error %lu)\n", dll, GetLastError());
        DeleteFileA(newdll);
        return 0;
    }
    return 1;
}

/* the player's REL586.EXE -> C (tgrc.exe, in %TEMP%) -> game.dll */
static int compile_game(const char *gamedir) {
    char exe[MAX_PATH], drv[MAX_PATH], tmp[MAX_PATH], cmd[16384], out[MAX_PATH];
    snprintf(exe, sizeof exe, "%s\\REL586.EXE", gamedir);
    if (!file_exists(exe)) { lg("compile: %s is missing\n", exe); return 1; }
    snprintf(drv, sizeof drv, "%s\\DRIVERS\\SOUND\\HMIDRV.386", gamedir);
    GetTempPathA(sizeof tmp, tmp);
    { char sfx[64]; snprintf(sfx, sizeof sfx, "tgrc_build_%lu", GetCurrentProcessId()); strncat(tmp, sfx, sizeof tmp - strlen(tmp) - 1); }
    rmtree(tmp);
    if (!CreateDirectoryA(tmp, NULL)) { lg("compile: cannot make %s\n", tmp); return 1; }
    double t0 = GetTickCount64() / 1000.0;
    wait_show("Preparing the game for this PC: translating its code...");
    snprintf(out, sizeof out, "%s\\tgrc.out", tmp);
    snprintf(cmd, sizeof cmd, "\"%s\\tgrc.exe\" \"%s\" \"%s\" -f \"%s\\fixes.txt\"", app_dir, exe, tmp, app_dir);
    if (file_exists(drv)) { size_t l = strlen(cmd); snprintf(cmd + l, sizeof cmd - l, " -d \"%s\"", drv); }
    DWORD code = run_logged(cmd, out);
    log_file(out);
    int rc = 1;
    if (code) { lg("compile: tgrc failed (code %lu)\n", code); goto done; }
    {
        WIN32_FIND_DATAA fd; char pat[MAX_PATH]; snprintf(pat, sizeof pat, "%s\\*.c", tmp);
        static char files[256][MAX_PATH]; int nf = 0;
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h == INVALID_HANDLE_VALUE) { lg("compile: tgrc wrote no C files\n"); goto done; }
        static DWORD sizes[256];
        do if (nf < 256) {
            snprintf(files[nf], MAX_PATH, "%s", fd.cFileName);
            files[nf][strlen(files[nf]) - 2] = 0;
            sizes[nf] = fd.nFileSizeLow;
            nf++;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
        for (int i = 1; i < nf; i++)   /* largest first (the sound drivers' file is the long one), so the rest compile beside it */
            for (int j = i; j > 0 && sizes[j] > sizes[j - 1]; j--) {
                DWORD s = sizes[j]; sizes[j] = sizes[j - 1]; sizes[j - 1] = s;
                char t[MAX_PATH];
                memcpy(t, files[j], MAX_PATH);
                memcpy(files[j], files[j - 1], MAX_PATH);
                memcpy(files[j - 1], t, MAX_PATH);
            }
        /* gcc makes code about ten times faster; TinyCC (seconds instead of a minute) if gcc is
         * missing or fails. TG_COMPILER=tcc|gcc forces one. */
        char gcc[MAX_PATH], tcc[MAX_PATH];
        snprintf(gcc, sizeof gcc, "%s\\gcc\\bin\\gcc.exe", app_dir);
        snprintf(tcc, sizeof tcc, "%s\\tcc\\tcc.exe", app_dir);
        const char *force = getenv("TG_COMPILER");
        int ok = 0;
        if (file_exists(gcc) && !(force && !_stricmp(force, "tcc"))) ok = build_dll(1, tmp, files, nf);
        if (!ok && file_exists(tcc) && !(force && !_stricmp(force, "gcc"))) {
            if (file_exists(gcc)) lg("compile: trying TinyCC instead\n");
            ok = build_dll(0, tmp, files, nf);
        }
        if (!ok) goto done;
    }
    lg("compile: game.dll built in %.0f s\n", GetTickCount64() / 1000.0 - t0);
    rc = 0;
done:
    wait_hide();
    if (!getenv("TG_KEEP_BUILD")) rmtree(tmp); else lg("compile: kept %s\n", tmp);
    return rc;
}

int main(int argc, char **argv) {
    GetModuleFileNameA(NULL, app_dir, sizeof app_dir);
    { char *sl = strrchr(app_dir, '\\'); if (sl) *sl = 0; }
    {
        char lp[MAX_PATH];
        snprintf(lp, sizeof lp, "%s\\tgsetup.log", app_dir);
        logfp = fopen(getenv("TG_LOG") ? getenv("TG_LOG") : lp, "a");
    }
    SetProcessDPIAware();
    char gamedir[MAX_PATH]; snprintf(gamedir, sizeof gamedir, "%s\\game", app_dir);
    {
        SYSTEMTIME t;
        GetLocalTime(&t);
        lg("--- tgsetup %04d-%02d-%02d %02d:%02d:%02d:", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
      for (int i = 1; i < argc; i++) lg(" %s", argv[i]);
      lg("\n"); }

    int had_patch = 0;
    if (argc >= 3 && !_stricmp(argv[argc - 2], "/patch")) { static char ep[MAX_PATH + 32];
        snprintf(ep, sizeof ep, "TG_SETUP_PATCH=%s", argv[argc - 1]); _putenv(ep); argc -= 2; had_patch = 1; }
    if (argc >= 2 && !_stricmp(argv[1], "/compile")) {
        if (argc >= 3) snprintf(gamedir, sizeof gamedir, "%s", argv[2]);
        int rc = compile_game(gamedir);
        if (rc && !getenv("TG_HEADLESS")) MessageBoxA(NULL, "The game could not be prepared for this PC. The details are in tgsetup.log next to the program.",
                                                        setup_title, MB_OK | MB_ICONERROR);
        return rc;
    }
    if (argc == 2 && !_stricmp(argv[1], "/prepare")) {
        if (!setup_copied_discs(gamedir, app_dir)) return 1;
        menu_exit_fix(gamedir);
        int rc = compile_game(gamedir);
        if (rc && !getenv("TG_HEADLESS")) MessageBoxA(NULL, "The game could not be prepared for this PC. The details are in tgsetup.log next to the program.",
                                                        setup_title, MB_OK | MB_ICONERROR);
        return rc;
    }
    int mode_patch = argc == 1 && had_patch;
    int mode_install = (argc >= 3 && !_stricmp(argv[1], "/install")) || mode_patch, mode_cd2 = argc == 2 && !_stricmp(argv[1], "/cd2");
    if (!mode_install && !mode_cd2) {
        MessageBoxA(NULL, "This is the setup helper of Top Gun: Fire at Will. Start the game with topgun.exe.", setup_title,
                    MB_OK | MB_ICONINFORMATION);
        return 1;
    }
    if (mode_install && !mode_patch && ends_with(argv[2], "\\REL586.EXE")) {
        /* an installed copy of the game (such as the earlier hypervisor version's game folder, CD 2 and saves included) */
        char src[MAX_PATH], cmd[4096], probe[MAX_PATH]; snprintf(src, sizeof src, "%s", argv[2]); *strrchr(src, '\\') = 0;
        snprintf(probe, sizeof probe, "%s\\REL586.EXE", gamedir);
        if (!file_exists(probe)) {
            wait_show("Copying the game from the installed copy...");
            snprintf(cmd, sizeof cmd, "robocopy.exe \"%s\" \"%s\" /E /NFL /NDL /NJH /NJS /R:1 /W:1 /XD V11WORK", src, gamedir);
            DWORD code = run_hidden(cmd); wait_hide();
            if (code >= 8 || !file_exists(probe)) { lg("setup: copying %s failed (code %lu)\n", src, code); return 1; }
            lg("setup: game copied from %s\n", src);
        }
        argc = 1;   /* only the 1.1 update (if given) is left for setup_game_folder */
    }
    else if (mode_install && !mode_patch) { static char e1[MAX_PATH + 32], e2[MAX_PATH + 32];
        snprintf(e1, sizeof e1, "TG_SETUP_SOURCE=%s", argv[2]); _putenv(e1);
        if (argc >= 4) { snprintf(e2, sizeof e2, "TG_SETUP_SOURCE2=%s", argv[3]); _putenv(e2); } }
    setup_game_folder(gamedir, mode_cd2);
    menu_exit_fix(gamedir);
    char probe[MAX_PATH]; snprintf(probe, sizeof probe, "%s\\REL586.EXE", gamedir);
    if (!file_exists(probe)) return 1;
    if (mode_cd2) return 0;
    /* the game's code: recompiled now, so the first start is quick (topgun.exe would do it otherwise) */
    int rc = compile_game(gamedir);
    if (rc && !getenv("TG_HEADLESS")) MessageBoxA(NULL, "The game was copied, but preparing it for this PC failed. The details are in tgsetup.log "
                                                    "next to the program; starting the game tries again.", setup_title, MB_OK | MB_ICONWARNING);
    return rc ? 2 : 0;
}
