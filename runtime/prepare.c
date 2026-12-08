/* (prepall) "Prepare all levels": the census process and the player's game's manager. See prepare.h. */
#include "prepare.h"
#include "ps2_runtime.h"
#include "ps2_internal.h"
#include "settings.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

/* gpu_tex_ai.h (the GPU renderer; absent in tools) */
extern int  gpu_ai_cache_dir(wchar_t* out, size_t cap) __attribute__((weak));
extern void gpu_prep_build(int on) __attribute__((weak));
extern void gpu_prep_build_stats(int* waiting, int* built) __attribute__((weak));
extern void gpu_prep_census_stats(uint32_t* world, uint32_t* listed, int* pending, uint32_t* lists, uint32_t* exported) __attribute__((weak));
extern void gpu_prep_flush_list(void) __attribute__((weak));
extern int  ps2_gpu_started(void) __attribute__((weak));
extern void overlay_toast(const char* text, int ms) __attribute__((weak));
extern const wchar_t* launch_run_elf(void) __attribute__((weak));
extern const wchar_t* launch_run_disc(void) __attribute__((weak));
extern void launch_exit(int code) __attribute__((weak));
void warp_request_world(int wid);        /* warp.c */

#define WID_CURRENT 0x003D4A68u          /* widCurrent (notes/warp.md) */
#define WORLD_DESCS 0x003E1C40u          /* the per-world disc descriptors (warp.c): set once the title's level is in */
#define MAXW 64

/* every level a game can be in: the start worlds of scripts/warp_tasks.txt (9 hubs + 32 job worlds) */
static const uint8_t all_worlds[] = { 0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17, 19, 20, 21, 22, 23, 24, 25, 26,
                                      27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43 };
static int worlds[MAXW], nworlds;
static void worlds_init(void) {
    if (nworlds) return;
    const char* e = getenv("PS2_PREPARE_WORLDS");   /* (tests: a few levels) */
    while (e && *e && nworlds < MAXW) {
        char* end;
        long w = strtol(e, &end, 10);
        if (end == e) { e++; continue; }
        if (w >= 0 && w < MAXW) worlds[nworlds++] = (int)w;
        e = end;
    }
    if (!nworlds) for (size_t k = 0; k < sizeof all_worlds; k++) worlds[nworlds++] = all_worlds[k];
}

/* ---- files under <cache>\prepare ------------------------------------------------------------------------------------ */
static wchar_t cdir[600];
static int paths_init(void) {
    if (cdir[0]) return 1;
    if (!gpu_ai_cache_dir || !gpu_ai_cache_dir(cdir, 600)) { cdir[0] = 0; return 0; }
    return 1;
}
static void ppath(const wchar_t* name, wchar_t* out, size_t cap) {
    _snwprintf(out, cap, L"%ls\\prepare%ls%ls", cdir, name && *name ? L"\\" : L"", name ? name : L"");
    out[cap - 1] = 0;
}
static void pdirs(void) {
    wchar_t p[700];
    ppath(NULL, p, 700); CreateDirectoryW(p, NULL);
    ppath(L"src", p, 700); CreateDirectoryW(p, NULL);
    ppath(L"run", p, 700); CreateDirectoryW(p, NULL);
}

/* progress.txt (a line per event): the census writes "start <w>", "done <w> <listed> <exported> <seconds>", "skip <w>
 * <why>", "finished"; the player's game "crash <w>" when the census ended by itself, unfinished, on level w (stopped or
 * quit: nothing - the level is looked at again) */
typedef struct {
    uint8_t done[MAXW], crashes[MAXW];
    int ndone;                           /* of worlds[] */
    int last;                            /* the level started last (-1) */
    double secs; int nsecs;              /* the census' seconds per level (done ones) */
    long exported;
} progress;
static void progress_read(progress* p) {
    memset(p, 0, sizeof *p);
    p->last = -1;
    wchar_t path[700];
    ppath(L"progress.txt", path, 700);
    FILE* f = _wfopen(path, L"rb");
    if (f) {
        char l[160];
        while (fgets(l, sizeof l, f)) {
            int w = -1, a = 0, b = 0, s = 0;
            if (sscanf(l, "start %d", &w) == 1 && w >= 0 && w < MAXW) p->last = w;
            else if (sscanf(l, "crash %d", &w) == 1 && w >= 0 && w < MAXW) p->crashes[w]++;
            else if (sscanf(l, "done %d %d %d %d", &w, &a, &b, &s) >= 1 && w >= 0 && w < MAXW) {
                p->done[w] = 1;
                if (s > 0) { p->secs += s; p->nsecs++; }
                p->exported += b;
            } else if (sscanf(l, "skip %d", &w) == 1 && w >= 0 && w < MAXW) p->done[w] = 1;
        }
        fclose(f);
    }
    worlds_init();
    for (int k = 0; k < nworlds; k++) p->ndone += p->done[worlds[k]];
}
static void progress_add(const char* fmt, ...) {
    wchar_t path[700];
    ppath(L"progress.txt", path, 700);
    FILE* f = _wfopen(path, L"ab");
    if (!f) { pdirs(); f = _wfopen(path, L"ab"); }
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);
}

/* ==== the census process ============================================================================================= */
static int child = -1;
int prepare_child_on(void) {
    if (child < 0) { const char* e = getenv("PS2_PREPARE"); child = e && *e ? 1 : 0; }
    return child;
}

static struct {
    int phase;                           /* 0 boot (the title), 1 loading a level, 2 looking around, 3 its files, 4 finished */
    int world;
    uint32_t t0, sweep_vb, lists0, exp0, pads;
    ULONGLONG ms0;
    progress pg;
} C;

static uint32_t rd_world(void) { uint32_t v = 0xFFFFFFFFu; if (ps2_ram) memcpy(&v, ps2_ram + WID_CURRENT, 4); return v; }

static void child_census(uint32_t* world, uint32_t* listed, int* pending, uint32_t* lists, uint32_t* exported) {
    *world = *listed = *lists = *exported = 0;
    *pending = 0;
    if (gpu_prep_census_stats) gpu_prep_census_stats(world, listed, pending, lists, exported);
}

/* the next level not done (in worlds[] order); a level the census was started on twice without finishing is skipped */
static void child_next(void) {
    for (int k = 0; k < nworlds; k++) {
        int w = worlds[k];
        if (C.pg.done[w]) continue;
        if (C.pg.crashes[w] >= 2) {
            progress_add("skip %d stopped twice\n", w);
            fprintf(stderr, "[prepare] level %d: skipped (the census stopped there twice)\n", w);
            C.pg.done[w] = 1;
            continue;
        }
        C.world = w;
        progress_add("start %d\n", w);
        uint32_t wd, li, ls, ex;
        int pe;
        child_census(&wd, &li, &pe, &ls, &ex);
        C.exp0 = ex;
        C.ms0 = GetTickCount64();
        C.t0 = ps2_vblank_count();
        C.phase = 1;
        warp_request_world(w);
        fprintf(stderr, "[prepare] v%u: level %d (%d of %d)\n", C.t0, w, k + 1, nworlds);
        return;
    }
    C.phase = 4;
    progress_add("finished\n");
    fprintf(stderr, "[prepare] every level looked at: done\n");
    fflush(stderr);
    if (launch_exit) launch_exit(0);
    ExitProcess(0);
}

void prepare_child_frame(void) {
    if (!prepare_child_on() || !cdir[0]) return;
    uint32_t vb = ps2_vblank_count(), now = rd_world();
    uint32_t wd, li, ls, ex;
    int pe;
    switch (C.phase) {
    case 0: {                            /* the title is up (~5 s of logos before it): its level loaded, the world table there */
        uint32_t descs = 0;
        if (ps2_ram) memcpy(&descs, ps2_ram + WORLD_DESCS, 4);
        if (vb >= 900 && now == 0 && descs) {
            if (!C.ms0) C.ms0 = GetTickCount64();
            else if (GetTickCount64() - C.ms0 > 3000) { progress_read(&C.pg); child_next(); }   /* (3 s of the title drawn) */
        }
        break;
    }
    case 1:                              /* the level is being loaded (widCurrent changes as its load starts) */
        if (vb - C.t0 >= 180 && now == (uint32_t)C.world) { C.phase = 2; C.t0 = vb; C.pads = 0; }
        else if (vb - C.t0 > 3600) {
            progress_add("skip %d no load\n", C.world);
            fprintf(stderr, "[prepare] level %d: did not load, skipped\n", C.world);
            C.pg.done[C.world] = 1;
            child_next();
        }
        break;
    case 2:                              /* X presses, then walking and turning the camera */
        if (vb - C.t0 >= C.sweep_vb) {
            child_census(&wd, &li, &pe, &ls, &ex);
            C.lists0 = ls;
            if (gpu_prep_flush_list) gpu_prep_flush_list();
            C.phase = 3; C.t0 = vb;
        }
        break;
    case 3:                              /* its sources written, its list written */
        child_census(&wd, &li, &pe, &ls, &ex);
        if ((pe <= 0 && ls != C.lists0) || vb - C.t0 > 600) {
            int secs = (int)((GetTickCount64() - C.ms0 + 500) / 1000);
            progress_add("done %d %u %u %d\n", C.world, li, ex - C.exp0, secs);
            fprintf(stderr, "[prepare] level %d: %u textures listed, %u sources written (%d s)\n", C.world, li, ex - C.exp0, secs);
            C.pg.done[C.world] = 1;
            child_next();
        }
        break;
    default: break;
    }
}

/* its controller: X every second for 15 s (the safehouse's "Press X to play", intros), then a walk with camera turns (the
 * prototype's cycle, scripts/ai_prepare_all.ps1) */
static const struct { uint16_t at, len; uint8_t what; } sweep[] = {   /* what: 0 up 1 down 2 left 3 right (left stick), 4 / 5 camera left / right */
    { 300, 400, 0 }, { 300, 300, 5 }, { 700, 200, 2 }, { 900, 500, 4 }, { 1100, 600, 0 }, { 1700, 600, 1 }, { 1700, 400, 5 },
    { 2300, 300, 3 }, { 2600, 900, 0 }, { 2900, 600, 4 }, { 3500, 900, 1 }, { 4400, 600, 2 }, { 4400, 600, 5 }, { 5000, 900, 0 } };
#define SWEEP_CYCLE 5900u
void prepare_child_pad(pad_input* out) {
    if (C.phase != 2) return;
    uint32_t t = ps2_vblank_count() - C.t0;
    if (t < 900) {
        if (t % 60 < 6) { out->buttons |= PAD_CROSS; out->pressure[6] = 0xFF; }
        return;
    }
    uint32_t c = (t - 900) % SWEEP_CYCLE;
    for (size_t k = 0; k < sizeof sweep / sizeof sweep[0]; k++) {
        if (c < sweep[k].at || c >= (uint32_t)sweep[k].at + sweep[k].len) continue;
        switch (sweep[k].what) {
        case 0: out->ly = 0; break;
        case 1: out->ly = 255; break;
        case 2: out->lx = 0; break;
        case 3: out->lx = 255; break;
        case 4: out->rx = 0; break;
        default: out->rx = 255; break;
        }
    }
}

static DWORD WINAPI child_watch(LPVOID h) {   /* the player's game is gone: so is the census */
    WaitForSingleObject((HANDLE)h, INFINITE);
    fprintf(stderr, "[prepare] the game closed: census stopped\n");
    fflush(stderr);
    ExitProcess(0);
    return 0;
}

static void child_init(void) {
    worlds_init();
    if (!paths_init()) { fprintf(stderr, "[prepare] census: no cache folder\n"); ExitProcess(2); }
    pdirs();
    const char* e = getenv("PS2_PREPARE_SWEEP");
    double s = e && *e ? atof(e) : 50.0;
    C.sweep_vb = (uint32_t)((s < 5.0 ? 5.0 : s) * 60.0);
    DWORD ppid = (DWORD)strtoul(getenv("PS2_PREPARE"), NULL, 10);
    HANDLE ph = ppid ? OpenProcess(SYNCHRONIZE, FALSE, ppid) : NULL;
    if (ph) CloseHandle(CreateThread(NULL, 0, child_watch, ph, 0, NULL));
    /* below the player's game: a background process (Windows' EcoQoS: efficient cores, lower clocks where it can). It
     * makes progress when the processor has room; the game always comes first. (PS2_PREPARE_ECO=0, tests on a busy PC:
     * normal priority, no EcoQoS) */
    const char* eco = getenv("PS2_PREPARE_ECO");
    if (eco && *eco == '0') SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);
    else {
        SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
        typedef BOOL(WINAPI * spi_fn)(HANDLE, int, LPVOID, DWORD);
        spi_fn spi = (spi_fn)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetProcessInformation");
        struct { ULONG version, mask, state; } t = { 1, 1, 1 };   /* PROCESS_POWER_THROTTLING_EXECUTION_SPEED on */
        if (spi) spi(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &t, sizeof t);
    }
    fprintf(stderr, "[prepare] census for the game (pid %lu): %d levels, %.0f s each; cache %ls\n", (unsigned long)ppid, nworlds, s, cdir);
}

/* ==== the player's game: the manager ================================================================================= */
static struct {
    SRWLOCK lock;
    int on;                              /* the manager runs */
    int wanted;                          /* 0 off, 1 on, 2 done */
    int active;                          /* wanted and the Reimagined textures are on: building, census running */
    HANDLE child, job;
    int restarts;
    ULONGLONG t_start, next_try, zero_since;
    progress pg;
    menu_prep st;
    unsigned serial;
} M = { SRWLOCK_INIT };

static void state_write(const char* s) {
    wchar_t p[700];
    pdirs();
    ppath(L"state.txt", p, 700);
    FILE* f = _wfopen(p, L"wb");
    if (f) { fprintf(f, "%s\n", s); fclose(f); }
}
static int state_missing;               /* (no state.txt yet: the default applies - prepare_init) */
static int state_read(void) {
    wchar_t p[700];
    ppath(L"state.txt", p, 700);
    FILE* f = _wfopen(p, L"rb");
    char l[32] = "";
    state_missing = !f;
    if (!f) return 1;                   /* (owner 2026-12-07: on by default - no state yet = preparing; Stop in the menu
                                          * writes "off", which is remembered) */
    if (!fgets(l, sizeof l, f)) l[0] = 0;
    fclose(f);
    return !strncmp(l, "off", 3) ? 0 : !strncmp(l, "done", 4) ? 2 : 1;
}

static int reimagined_on(void) {
    return ps2_settings.look == SETTINGS_LOOK_REIMAGINED && ps2_settings.textures_enhanced && ps2_settings.renderer_gpu &&
           ps2_gpu_started && ps2_gpu_started();
}

/* the census process: this exe again, hidden, below normal priority, PS2_* of this run left out (tests), its log in
 * <cache>\prepare\run\sly2.log, ended with this process (a job object) */
static void env_add(wchar_t** b, size_t* n, size_t* cap, const wchar_t* s) {
    size_t l = wcslen(s) + 1;
    if (*n + l + 1 > *cap) { size_t nc = (*cap + l + 1) * 2; wchar_t* q = realloc(*b, nc * sizeof **b); if (!q) return; *b = q; *cap = nc; }
    memcpy(*b + *n, s, l * sizeof **b);
    *n += l;
}
static int spawn_census(void) {
    wchar_t exe[MAX_PATH + 8], run[700], p[760];
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) return 0;
    pdirs();
    ppath(L"run", run, 700);
    _snwprintf(p, 760, L"%ls\\sly2.ini", run); p[759] = 0;
    FILE* f = _wfopen(p, L"wb");         /* (cheap: the textures are what it is for) */
    if (f) {
        fputs("; written by the game for \"Prepare all levels\"\n[settings]\nversion = 2\n\n[graphics]\nlook = faithful\n"
              "render_scale = 100%\nmsaa = off\nlighting = original\ntextures = enhanced\nmotion_blur = off\n\n"
              "[display]\nframe_rate = 30\n", f);
        fclose(f);
    }
    wchar_t lp[760], lq[760];
    _snwprintf(lp, 760, L"%ls\\sly2.log", run); lp[759] = 0;
    _snwprintf(lq, 760, L"%ls\\sly2.previous.log", run); lq[759] = 0;
    MoveFileExW(lp, lq, MOVEFILE_REPLACE_EXISTING);
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE log = CreateFileW(lp, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    /* its environment: this one's without PS2_* (tests' switches), then its own */
    wchar_t* eb = NULL;
    size_t en = 0, ecap = 0;
    wchar_t* cur = GetEnvironmentStringsW();
    for (wchar_t* s = cur; s && *s; s += wcslen(s) + 1)
        if (_wcsnicmp(s, L"PS2_", 4) || !_wcsnicmp(s, L"PS2_PREPARE_", 12)) env_add(&eb, &en, &ecap, s);
    if (cur) FreeEnvironmentStringsW(cur);
    wchar_t v[1200];
    _snwprintf(v, 1200, L"PS2_PREPARE=%lu", (unsigned long)GetCurrentProcessId()); env_add(&eb, &en, &ecap, v);
    env_add(&eb, &en, &ecap, L"PS2_HEADLESS=1");
    env_add(&eb, &en, &ecap, L"PS2_AUDIO_NULL=1");
    env_add(&eb, &en, &ecap, L"PS2_AI_EXPORT=1");
    env_add(&eb, &en, &ecap, L"PS2_TEX_AI=1");
    env_add(&eb, &en, &ecap, L"PS2_TEX=1");
    env_add(&eb, &en, &ecap, L"PS2_GS_PRESENT_SIZE=640x360");
    env_add(&eb, &en, &ecap, L"PS2_GS_SCALE=1");             /* (the smallest picture, kept: never a software fallback) */
    env_add(&eb, &en, &ecap, L"PS2_GS_SW_FALLBACK=0");
    env_add(&eb, &en, &ecap, L"PS2_TEX_UP=0");               /* (Enhanced images at the source's size: only the keys count) */
    env_add(&eb, &en, &ecap, L"PS2_TEX_NRM=0");              /* (no surface maps) */
    _snwprintf(v, 1200, L"PS2_USER_DIR=%ls", run); v[1199] = 0; env_add(&eb, &en, &ecap, v);
    _snwprintf(v, 1200, L"PS2_AI_CACHE_DIR=%ls", cdir); v[1199] = 0; env_add(&eb, &en, &ecap, v);
    const wchar_t* disc = launch_run_disc ? launch_run_disc() : L"";
    if (disc && *disc) { _snwprintf(v, 1200, L"PS2_ISO=%ls", disc); v[1199] = 0; env_add(&eb, &en, &ecap, v); }
    if (eb) { if (en + 1 > ecap) { wchar_t* q = realloc(eb, (en + 1) * sizeof *eb); if (q) eb = q; } eb[en] = 0; }
    const wchar_t* elf = launch_run_elf ? launch_run_elf() : L"";
    wchar_t cmd[2200];
    if (elf && *elf) _snwprintf(cmd, 2200, L"\"%ls\" \"%ls\"", exe, elf);
    else _snwprintf(cmd, 2200, L"\"%ls\"", exe);
    cmd[2199] = 0;
    if (!M.job) {
        M.job = CreateJobObjectW(NULL, NULL);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
        memset(&li, 0, sizeof li);
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (M.job) SetInformationJobObject(M.job, JobObjectExtendedLimitInformation, &li, sizeof li);
    }
    STARTUPINFOEXW si;
    memset(&si, 0, sizeof si);
    si.StartupInfo.cb = sizeof si;
    SIZE_T asz = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &asz);
    si.lpAttributeList = asz ? malloc(asz) : NULL;
    int attr = si.lpAttributeList && InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &asz);
    if (attr && log != INVALID_HANDLE_VALUE)   /* (only the log is inherited) */
        attr = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &log, sizeof log, NULL, NULL);
    if (log != INVALID_HANDLE_VALUE && attr) {
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdError = si.StartupInfo.hStdOutput = log;
    }
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    DWORD fl = CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_SUSPENDED |
               (attr ? EXTENDED_STARTUPINFO_PRESENT : 0);
    BOOL ok = eb && CreateProcessW(exe, cmd, NULL, NULL, attr && log != INVALID_HANDLE_VALUE, fl, eb, NULL, &si.StartupInfo, &pi);
    if (attr) DeleteProcThreadAttributeList(si.lpAttributeList);
    free(si.lpAttributeList);
    free(eb);
    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
    if (!ok) { fprintf(stderr, "[prepare] cannot start the census (error %lu)\n", (unsigned long)GetLastError()); return 0; }
    if (M.job && !AssignProcessToJobObject(M.job, pi.hProcess))
        fprintf(stderr, "[prepare] census not in a job (error %lu): ended explicitly\n", (unsigned long)GetLastError());
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    M.child = pi.hProcess;
    fprintf(stderr, "[prepare] census started (pid %lu; disc %ls%ls%ls; log %ls)\n", (unsigned long)pi.dwProcessId,
            disc && *disc ? disc : L"(none)", elf && *elf ? L", executable " : L"", elf && *elf ? elf : L"", lp);
    return 1;
}
static void end_census(const char* why) {
    if (!M.child) return;
    TerminateProcess(M.child, 0);
    WaitForSingleObject(M.child, 3000);
    CloseHandle(M.child);
    M.child = NULL;
    fprintf(stderr, "[prepare] census ended (%s)\n", why);
}

/* (done) the census' scratch folder: its memory card and settings (its logs stay for a look afterwards) */
static void rm_tree(const wchar_t* dir) {
    wchar_t pat[760], p[760];
    _snwprintf(pat, 760, L"%ls\\*", dir); pat[759] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            _snwprintf(p, 760, L"%ls\\%ls", dir, fd.cFileName); p[759] = 0;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {   /* (a link: remove the link itself, never follow it) */
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(p); else DeleteFileW(p);
            } else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) rm_tree(p);
            else DeleteFileW(p);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}
static void census_cleanup(void) {
    wchar_t p[760];
    ppath(L"run\\memcard", p, 760); rm_tree(p);
    ppath(L"run\\sly2.ini", p, 760); DeleteFileW(p);
}

/* the sources waiting to be built (files on disk: whatever the builder's own listing says) */
static int count_src(void) {
    wchar_t pat[760];
    ppath(L"src\\*.src", pat, 760);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    int n = 0;
    if (h == INVALID_HANDLE_VALUE) return 0;
    do n++; while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}

static double free_mb(void) {
    ULARGE_INTEGER fr;
    return cdir[0] && GetDiskFreeSpaceExW(cdir, &fr, NULL, NULL) ? (double)fr.QuadPart / 1048576.0 : 1e9;
}

/* the status the menu shows (lock held) */
#define WORLD_S 90.0                     /* census seconds per level until measured (50 s looking + load + files: ~60 s while the
                                          * game sits in a menu, 110-140 s while it is played at 165 fps - the census is a background
                                          * process) */
#define TEX_PER_WORLD 110.0              /* new textures per level (whole game ~4500, scripts/ai_prepare_all.ps1) */
#define S_PER_TEX 0.40                   /* build seconds per texture at the default budget (~70 ms of GPU each) */
#define MB_PER_WORLD 4.2                 /* cache MB per level (whole game ~170 MB) */
static void status_update(int waiting) {
    menu_prep s;
    memset(&s, 0, sizeof s);
    s.levels_total = nworlds;
    s.levels_done = M.pg.ndone;
    s.textures_left = waiting;
    int left = nworlds - M.pg.ndone;
    double ws = M.pg.nsecs >= 2 ? M.pg.secs / M.pg.nsecs : WORLD_S;
    double census = left * ws, build = ((waiting > 0 ? waiting : 0) + left * TEX_PER_WORLD) * S_PER_TEX;
    s.minutes = (int)((census > build ? census : build) / 60.0 + 0.999);
    s.mb = (int)(left * MB_PER_WORLD + (waiting > 0 ? waiting : 0) * 0.04 + 0.5);
    s.disk_low = free_mb() < s.mb * 3.0 + 512.0;
    if (!ps2_gpu_started || !ps2_gpu_started() || !gpu_ai_cache_dir) s.state = MENU_PREP_NONE;
    else if (M.wanted == 2) s.state = MENU_PREP_DONE;
    else if (M.wanted == 1) s.state = MENU_PREP_RUNNING;
    else s.state = MENU_PREP_IDLE;
    if (memcmp(&s, &M.st, sizeof s)) { M.st = s; M.serial++; }
}

static void manager_tick(void) {
    ULONGLONG now = GetTickCount64();
    progress_read(&M.pg);
    int census_done = M.pg.ndone >= nworlds;
    AcquireSRWLockExclusive(&M.lock);
    /* the builds need the Reimagined textures on in this game; the census does not (its own settings): a Look switch
     * pauses the builds only, the census goes on (no process restarted on every switch) */
    int act = M.wanted == 1 && reimagined_on();
    if (act != M.active) fprintf(stderr, "[prepare] %s\n", act ? "building" : M.wanted == 1 ? "builds paused (the Reimagined textures are off)" : "not preparing");
    M.active = act;
    if (gpu_prep_build) gpu_prep_build(act);
    int cen = M.wanted == 1 && ps2_gpu_started && ps2_gpu_started();
    if (M.child && WaitForSingleObject(M.child, 0) == WAIT_OBJECT_0) {   /* (the census ended by itself) */
        DWORD code = 1;
        GetExitCodeProcess(M.child, &code);
        CloseHandle(M.child);
        M.child = NULL;
        if (code != 0 && !census_done) {
            if (M.pg.last >= 0) progress_add("crash %d 0x%lX\n", M.pg.last, (unsigned long)code);
            M.restarts++;
            M.next_try = now + 10000;
            fprintf(stderr, "[prepare] the census stopped (exit code 0x%lX)%s\n", (unsigned long)code,
                    M.restarts > 5 ? ": not started again (Start in the menu tries again)" : ": starting it again");
            if (M.restarts > 5) { M.wanted = 0; act = M.active = cen = 0; state_write("off"); if (gpu_prep_build) gpu_prep_build(0); }
        }
    }
    if (cen && free_mb() < 512.0) {      /* (the disk filled up meanwhile: stopped, what is done is kept) */
        fprintf(stderr, "[prepare] less than 512 MB of free disk space: stopped\n");
        M.wanted = 0; act = M.active = cen = 0;
        state_write("off");
        if (gpu_prep_build) gpu_prep_build(0);
    }
    if (cen && !census_done && !M.child && M.restarts <= 5 && now >= M.next_try) {
        const char* e = getenv("PS2_PREPARE_DELAY");
        double delay = e && *e ? atof(e) : 20.0;
        if (now - M.t_start >= (ULONGLONG)(delay * 1000.0) && !M.st.disk_low) {
            if (!spawn_census()) { M.restarts++; M.next_try = now + 30000; }
        }
    }
    if (!cen && M.child) end_census("stopped");
    int lw = -1, built = 0;
    if (gpu_prep_build_stats) gpu_prep_build_stats(&lw, &built);
    (void)lw;
    static ULONGLONG counted;                  /* (the files themselves: every 5 s, every second once the census is done) */
    static int waiting = -1;
    if (waiting < 0 || census_done || now - counted >= 5000) { waiting = count_src(); counted = now; }
    /* done: every level looked at (the census ended) and no source file left for 12 s */
    if (act && census_done && !M.child && waiting == 0) {
        if (!M.zero_since) M.zero_since = now;
        else if (now - M.zero_since > 12000) {
            M.wanted = 2;
            M.active = 0;
            state_write("done");
            census_cleanup();
            if (gpu_prep_build) gpu_prep_build(0);
            fprintf(stderr, "[prepare] all levels prepared (%d textures built in this session)\n", built);
            if (overlay_toast) overlay_toast("All levels prepared", 5000);
        }
    } else M.zero_since = 0;
    status_update(waiting);
    ReleaseSRWLockExclusive(&M.lock);
}

static DWORD WINAPI manager(LPVOID unused) {
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        manager_tick();
        Sleep(1000);
    }
    return 0;
}

unsigned prepare_status(menu_prep* p) {
    if (!M.on) { memset(p, 0, sizeof *p); return 0; }
    AcquireSRWLockShared(&M.lock);
    *p = M.st;
    unsigned s = M.serial;
    ReleaseSRWLockShared(&M.lock);
    return s;
}
void prepare_start(void) {
    if (!M.on) return;
    AcquireSRWLockExclusive(&M.lock);
    M.wanted = 1;
    M.restarts = 0;
    M.next_try = 0;
    M.t_start = 0;                       /* (no start-up delay: the player asked) */
    state_write("on");
    M.st.state = MENU_PREP_RUNNING;
    M.serial++;
    ReleaseSRWLockExclusive(&M.lock);
    fprintf(stderr, "[prepare] started from the menu\n");
}
void prepare_stop(void) {
    if (!M.on) return;
    AcquireSRWLockExclusive(&M.lock);
    M.wanted = 0;
    state_write("off");
    end_census("stopped");
    if (gpu_prep_build) gpu_prep_build(0);
    M.st.state = MENU_PREP_IDLE;
    M.serial++;
    ReleaseSRWLockExclusive(&M.lock);
    fprintf(stderr, "[prepare] stopped from the menu\n");
}

void prepare_init(int headless) {
    if (prepare_child_on()) { child_init(); return; }
    worlds_init();
    if (!gpu_ai_cache_dir || !paths_init()) return;
    M.t_start = GetTickCount64();
    M.wanted = state_read();
    /* (on by default only for the player's own game: a headless run or a script's run with its own folder (PS2_USER_DIR)
     * never starts it by itself - tests and gates stay unloaded. PS2_PREPARE_AUTO=0|1 overrides) */
    if (M.wanted == 1 && state_missing) {
        const char* a = getenv("PS2_PREPARE_AUTO");
        int autoon = a && *a ? *a == '1' : !headless && !getenv("PS2_USER_DIR");
        if (!autoon) M.wanted = 0;
    }
    const char* e = getenv("PS2_PREPARE_START");   /* (tests: as the menu's Start) */
    if (e && *e == '1' && M.wanted != 2) { M.wanted = 1; state_write("on"); M.t_start = 0; }
    progress_read(&M.pg);
    status_update(-1);
    M.on = 1;
    if (M.wanted == 1) fprintf(stderr, "[prepare] continuing: %d of %d levels looked at\n", M.pg.ndone, nworlds);
    CloseHandle(CreateThread(NULL, 0, manager, NULL, 0, NULL));
}
