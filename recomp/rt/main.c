/* main.c: the recompiled game's start: settings, log, guest memory, the game EXE, the DOS
 * environment it expects, then its start code; and the crash report */
#include "rtint.h"
#include "loader.h"
#include "machine.h"
#include "game.h"
#include "video.h"
#include "input.h"
#include "settings.h"
#include "dos.h"
#include "sb.h"
#include "fixes.h"
#include "wide.h"
#ifdef _WIN32
#include "display_win.h"
#else
#include <sys/mman.h>
#include <signal.h>
#endif

#ifdef _WIN32
static LONG WINAPI crash_handler(EXCEPTION_POINTERS *ep) {
    /* only real faults (0xC...): a vectored handler also sees what is raised and handled on purpose, such as a graphics
     * driver's debug text (0x40010006, OutputDebugString), which was reported as a crash while the window started */
    if ((ep->ExceptionRecord->ExceptionCode & 0xF0000000u) != 0xC0000000u) return EXCEPTION_CONTINUE_SEARCH;
    uint64_t a = ep->ExceptionRecord->NumberParameters >= 2 ? ep->ExceptionRecord->ExceptionInformation[1] : 0;
    /* for crash reports: where in the program (host offset), the game's registers, and its calls (return addresses) */
    lg("crash at host offset %#llx; eax %x ecx %x edx %x ebx %x esp %x ebp %x esi %x edi %x; returns to",
       (unsigned long long)(ep->ContextRecord->Rip - (uintptr_t)GetModuleHandleA(NULL)), R.r[0], R.r[1], R.r[2], R.r[3], R.r[4], R.r[5], R.r[6], R.r[7]);
    for (int i = rt_shsp - 1; i >= 0 && i >= rt_shsp - 10; i--) lg(" %x", rt_shadow[i & 4095] - SHIFT);
    lg("\n");
    wide_crash_info();
    die("crash: exception %#lx, guest address %#llx, in recompiled function %#x\n", ep->ExceptionRecord->ExceptionCode,
        (unsigned long long)(a - (uint64_t)(uintptr_t)M), R.cur);
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
static void crash_handler(int sig, siginfo_t *si, void *uc) {
    (void)uc;
    die("crash: signal %d, guest address %#llx, in recompiled function %#x\n", sig, (unsigned long long)((uint8_t *)si->si_addr - M), R.cur);
}
#endif

/* Windows: settings, log and the game folder live next to the program; the locks,
 * events and the 1 ms timer the threads use */
static void host_start(void) {
#ifdef _WIN32
    { GetModuleFileNameA(NULL, data_dir, sizeof data_dir); char *sl = strrchr(data_dir, '\\'); if (sl) *sl = 0; }
    InitializeCriticalSection(&vlock); InitializeCriticalSection(&ilock); InitializeCriticalSection(&slock);
    frame_event = CreateEventA(NULL, FALSE, FALSE, NULL); vblank_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    timeBeginPeriod(1);
    wtimer = CreateWaitableTimerExW(NULL, NULL, 0x2 /* high resolution */, TIMER_ALL_ACCESS);
    if (!wtimer) wtimer = CreateWaitableTimerW(NULL, FALSE, NULL);
    SetProcessDPIAware();
#else
    headless = 1;
#endif
}
/* the log: TG_LOG, else tgrc.log next to the program (none when headless) */
static void log_open(void) {
    logfp = stderr;
    char lp[1100]; snprintf(lp, sizeof lp, "%s" PSEP "tgrc.log", data_dir);
    const char *l = env_on(ENV_LOG) ? env_str(ENV_LOG) : headless ? NULL : lp;
    if (l == lp) {   /* the last run's log is kept as tgrc.prev.log (a crash is often noticed after starting again) */
        char pp[1100]; snprintf(pp, sizeof pp, "%s" PSEP "tgrc.prev.log", data_dir); remove(pp); rename(lp, pp); }
    if (l) { logfp = fopen(l, "w"); if (!logfp) logfp = stderr; }
}
/* 4 GB of address space for the game, the first 128 MB of it usable; crashes reported */
static void guest_memory(void) {
#ifdef _WIN32
    M = VirtualAlloc(NULL, (1ull << 32) + 0x10000, MEM_RESERVE, PAGE_NOACCESS);
    if (!M || !VirtualAlloc(M, GUEST_MEM, MEM_COMMIT, PAGE_READWRITE)) die("cannot allocate guest memory\n");
    AddVectoredExceptionHandler(1, crash_handler);
#else
    M = mmap(NULL, (1ull << 32) + 0x10000, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (M == MAP_FAILED || mprotect(M, GUEST_MEM, PROT_READ | PROT_WRITE)) die("cannot allocate guest memory\n");
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
#endif
    vram = calloc(4, 1 << 20);
}
/* tgvm.ini and the TG_* switches that go with it; the sound card */
static void settings_start(void) {
    if (env_on(ENV_SHOTS)) { shots_on = 1;
#ifdef _WIN32
        CreateDirectoryA("shots", NULL);
#else
        mkdir("shots", 0755);
#endif
    }
    rt_stop_after(env_num(ENV_SECONDS, 0));
    script_parse();
    cfg_load();
    sb_volume = cfg.volume; sb_filter_hz = cfg.filter_hz;
    if (!env_on(ENV_NO_SOUND)) sb_init();
    fps_cap = cfg.fps_cap; if (fps_cap > 0) target_fps = fps_cap;
    target_fps = env_num(ENV_FPS, target_fps);
}
static char default_gamedir[1024];                 /* game\ next to the program */
/* the game's EXE (REL586.EXE or TG_EXE) into guest memory, with game.dll for TG_DLL builds;
 * returns the entry point and the initial stack */
static uint32_t game_load(uint32_t *init_esp) {
    char exe[1024]; snprintf(exe, sizeof exe, "%s" PSEP "REL586.EXE", gamedir);
    if (env_on(ENV_EXE)) snprintf(exe, sizeof exe, "%s", env_str(ENV_EXE));
#ifndef _WIN32
    ci_fix(exe);
#endif
#ifdef TG_DLL
    if (gamedir == default_gamedir && !env_on(ENV_EXE)) game_prepare(exe);
    game_dll_load(exe);
#endif
    uint32_t entry = load_le(exe, init_esp);
    game_build = tg_file_size == 1753157 ? 10 : tg_file_size == 1757749 ? 11 : 0;
    if (game_build) sim_clock_patch();
    stick_hz = env_num(ENV_STICK_HZ, cfg.stick_hz); if (stick_hz <= 0) stick_hz = 20;
    if (entry != tg_entry) die("entry point mismatch\n");
    return entry;
}
/* what DOS/4GW leaves for the game: default interrupt handlers, the PSP at 0x1000 with the
 * command tail, the environment at 0x1200, the BIOS data area, flat selectors */
static void dos_start(uint32_t init_esp) {
    for (int v = 0; v < 256; v++) {
        G8(STUB_BASE + 2 * v) = 0xF4;
        G8(STUB_BASE + 2 * v + 1) = 0xCF;
        vec_set(v, SEL_CODE, STUB_BASE + 2 * v);
    }
    uint8_t *psp = M + 0x1000;
    psp[0] = 0xCD; psp[1] = 0x20; psp[2] = 0xFF; psp[3] = 0x9F;
    static const char envs[] = "COMSPEC=C:\\COMMAND.COM\0PATH=C:\\\0DOS4G=QUIET\0BLASTER=A220 I7 D1 H5 T6\0\0\x01\0C:\\TOPGUN\\REL586.EXE\0";
    memcpy(M + 0x1200, envs, sizeof envs);
    G8(0x449) = 3; G16(0x44A) = 80; G8(0x484) = 24;
    desc[0].used = 1; desc[1].used = 1; desc[2].used = 1;     /* keep LDT selectors clear of the GDT ones */
    uint32_t env_sel = desc_alloc(0x1200, 0xFFF, 0), psp_sel = desc_alloc(0x1000, 0xFF, 0);
    G16(0x1000 + 0x2C) = env_sel;
    {   const char *args = env_on(ENV_ARGS) ? env_str(ENV_ARGS) : cfg.superhi ? "SUPERHI" : "";
        char tail[128]; snprintf(tail, sizeof tail, "%s%s", *args ? " " : "", args); size_t n = strlen(tail); if (n > 126) n = 126;
        psp[0x80] = (uint8_t)n; memcpy(psp + 0x81, tail, n); psp[0x81 + n] = 0x0D; }
    R.fcw = 0x37F;
    rt_load_seg(1, SEL_CODE); rt_load_seg(2, SEL_DATA); rt_load_seg(3, SEL_DATA); rt_load_seg(4, SEL_DATA); rt_load_seg(5, SEL_DATA);
    rt_load_seg(0, psp_sel);
    R.r[ESP] = init_esp; R.iflag = 1; R.poll = 4000; set_flags(2);
}

int main(int argc, char **argv) {
    env_init();
    headless = env_on(ENV_HEADLESS);
    host_start();
    log_open();
    if (argc >= 2) gamedir = argv[1];
    else { snprintf(default_gamedir, sizeof default_gamedir, "%s" PSEP "game", data_dir); gamedir = default_gamedir; }
    guest_memory();
    t0 = now_s(); rt_perf_start();
    settings_start();
    uint32_t init_esp, entry = game_load(&init_esp);
    dos_start(init_esp);
    lg("recompiled game: %u functions; entry %#x esp %#x; game %s\n", tg_nfuncs, entry, init_esp, gamedir);
#ifdef _WIN32
    if (!headless) CreateThread(NULL, 0, ui_thread, NULL, 0, NULL);
#endif
    push32(0xF3020);                                  /* the start code never returns; exit is INT 21h 4Ch */
    uint32_t r = rt_lookup(entry)();
    die("the game's start code returned to %#x\n", r);
    return 0;
}

