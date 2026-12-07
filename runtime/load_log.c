/* PS2_LOAD_LOG=1: a timeline of the game's loads (notes/loading.md). Off by default; nothing changes in the game.
 *
 * Lines "[load] t <s> v<vblank> <event>" (wall seconds since the start), from
 *   - instruction patches (recomp/patches.py "load_*"): the main loop's level load (0x20E890: begin when the pending
 *     transition is taken, end when the new level is set up), with the EE thread's CPU time and the disc reads in it;
 *   - the transition hook (0x22B490 entry): a level load queued (descriptor, start point, flags, wipe kind, caller);
 *   - the movie player's entry / return (0x1B3BD0);
 *   - the title screen's first update after the title world loaded (runtime/intro.c);
 *   - a poll thread (every 2 ms): widCurrent (0x3D4A68), the wipe's state (0x443740 +0) and the pending transition
 *     flag (0x3DD490 +0x3BF0), on every change; with Reimagined textures also "3D on / off": frames that draw the 3D's art
 *     (gpu_tex_ai.h: a level's picture) or none (loading screens, black, menus without the world). */
#include "ps2_internal.h"
#include "perf.h"
#include <intrin.h>

#include <stdlib.h>
#include <windows.h>

#define WID_CURRENT   0x003D4A68u
#define WIPE          0x00443740u
#define GAME_PENDING  (0x003DD490u + 0x3BF0u)

static int on = -1;
static LARGE_INTEGER t0, freq;
static volatile LONG64 cd_sectors, cd_ticks, cd_calls;

int load_log_on(void) {
    if (on < 0) {
        const char* e = getenv("PS2_LOAD_LOG");
        on = e && atoi(e) > 0;
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&t0);
    }
    return on;
}

static double now_s(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - t0.QuadPart) / (double)freq.QuadPart;
}

static uint32_t rd32(uint32_t a) { uint32_t v; memcpy(&v, ps2_ram + (a & (PS2_RAM_SIZE - 1)), 4); return v; }

/* cdvd.c: every disc read (sectors, QPC ticks it took) */
void load_log_cd(uint32_t sectors, int64_t ticks) {
    if (on <= 0) return;
    InterlockedAdd64(&cd_sectors, sectors);
    InterlockedAdd64(&cd_ticks, ticks);
    InterlockedIncrement64(&cd_calls);
}

static double thread_cpu_s(void) {
    FILETIME c, e, k, u;
    if (!GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u)) return 0;
    ULARGE_INTEGER a, b;
    a.LowPart = k.dwLowDateTime; a.HighPart = k.dwHighDateTime;
    b.LowPart = u.dwLowDateTime; b.HighPart = u.dwHighDateTime;
    return (double)(a.QuadPart + b.QuadPart) * 1e-7;
}

static struct { double t, cpu; LONG64 sec, tk, calls; uint64_t tsc, acc[PERF_N], gw[3]; } lb;
void gs_wait_totals(uint64_t out[3]) __attribute__((weak));   /* (gs_thread.c) */

/* PS2_PERF=1: the EE thread's time categories so far (perf.h), the running one included */
static void perf_snap(uint64_t* acc, uint64_t* tsc) {
    uint64_t t = __rdtsc();
    for (int k = 0; k < PERF_N; k++) acc[k] = perf_state.acc[k];
    if (perf_state.cat >= 0 && perf_state.cat < PERF_N) acc[perf_state.cat] += t - perf_state.t0;
    *tsc = t;
}

/* patches: 1 load begin, 2 load end (main loop 0x20E890); 3 movie begin, 4 movie end; 5 the title screen is up */
void fastload_mark(int what);          /* (fastload.c: the loads' state, every run) */
long long fastload_dropped(void);

void load_log_mark(ps2_ctx* ctx, int what) {
    (void)ctx;
    fastload_mark(what);
    if (load_log_on() <= 0) return;
    double t = now_s();
    switch (what) {
    case 1:
        lb.t = t; lb.cpu = thread_cpu_s(); lb.sec = cd_sectors; lb.tk = cd_ticks; lb.calls = cd_calls;
        if (perf_state.on) perf_snap(lb.acc, &lb.tsc);
        else lb.tsc = __rdtsc();
        if (gs_wait_totals) gs_wait_totals(lb.gw);
        fprintf(stderr, "[load] t %.3f v%u load begin (wid %d)\n", t, ps2_vblank_count(), (int)rd32(WID_CURRENT));
        break;
    case 2: {
        double cpu = thread_cpu_s() - lb.cpu;
        fprintf(stderr, "[load] t %.3f v%u load end (wid %d): %.3f s, EE thread CPU %.3f s, disc %lld sectors (%.1f MB) in %lld reads, %.3f s\n",
                t, ps2_vblank_count(), (int)rd32(WID_CURRENT), t - lb.t, cpu, (long long)(cd_sectors - lb.sec),
                (double)(cd_sectors - lb.sec) * 2048.0 / 1048576.0, (long long)(cd_calls - lb.calls),
                (double)(cd_ticks - lb.tk) / (double)freq.QuadPart);
        if (gs_wait_totals) {            /* the EE's waits for the GS thread, by reason */
            uint64_t gw[3];
            gs_wait_totals(gw);
            double hz = (double)(__rdtsc() - lb.tsc) / (now_s() - lb.t);
            if (hz > 0) fprintf(stderr, "[load] t %.3f v%u load's waits for the GS thread (s): queue full %.3f, sync %.3f, picture not presented %.3f; %lld pictures not queued so far (fastload)\n",
                                t, ps2_vblank_count(), (gw[0] - lb.gw[0]) / hz, (gw[1] - lb.gw[1]) / hz, (gw[2] - lb.gw[2]) / hz, fastload_dropped());
        }
        if (perf_state.on) {             /* where the load's wall time went (EE thread) */
            uint64_t acc[PERF_N], tsc;
            perf_snap(acc, &tsc);
            double hz = (double)(tsc - lb.tsc) / (t - lb.t);
            static const char* nm[PERF_N] = { "EE", "GS", "VU", "VIF", "IPU", "IOP", "present", "GS wait", "idle" };
            char b[512];
            int n = 0;
            for (int k = 0; k < PERF_N && hz > 0; k++)
                n += snprintf(b + n, sizeof b - (size_t)n, "%s %s %.3f", k ? "," : "", nm[k], (double)(acc[k] - lb.acc[k]) / hz);
            fprintf(stderr, "[load] t %.3f v%u load time by category (s):%s\n", t, ps2_vblank_count(), b);
        }
        break;
    }
    case 3: fprintf(stderr, "[load] t %.3f v%u movie begin\n", t, ps2_vblank_count()); break;
    case 4: fprintf(stderr, "[load] t %.3f v%u movie end\n", t, ps2_vblank_count()); break;
    case 5: fprintf(stderr, "[load] t %.3f v%u title screen up\n", t, ps2_vblank_count()); break;   /* (runtime/intro.c) */
    default: break;
    }
}

/* the transition hook (0x22B490 entry): a0 game, a1 descriptor, a2 start point, t0 flags, t1 wipe kind */
void load_log_transition(ps2_ctx* ctx) {
    if (load_log_on() <= 0) return;
    fprintf(stderr, "[load] t %.3f v%u transition queued: desc %08X warp %X flags %X wipe %d (from %06X)\n", now_s(),
            ps2_vblank_count(), ctx->r[5].uw[0], ctx->r[6].uw[0], ctx->r[8].uw[0], (int)ctx->r[9].sw[0], ctx->r[31].uw[0]);
}

int gpu_art_uses(uint32_t* frame) __attribute__((weak));   /* (gpu_tex_ai.h, Reimagined only) */

static DWORD WINAPI poll_thread(void* arg) {
    (void)arg;
    uint32_t wid = 0xFFFFFFFFu, wipe = 0xFFFFFFFFu, pend = 0xFFFFFFFFu, card = 0, fr0 = 0;
    int art = -1;
    for (;;) {
        Sleep(2);
        if (!ps2_ram) continue;
        if (gpu_art_uses) {              /* (Reimagined: frames with 3D art on / off - the picture of a level) */
            uint32_t fr = 0;
            int u = gpu_art_uses(&fr) > 0;
            if (fr != fr0 && u != art) {
                fprintf(stderr, "[load] t %.3f v%u 3D %s (frame %u)\n", now_s(), ps2_vblank_count(), u ? "on" : "off", fr);
                art = u;
            }
            fr0 = fr;
        }
        uint32_t w = rd32(WID_CURRENT), p = rd32(WIPE), q = rd32(GAME_PENDING), c = (rd32(0x002F6340u) != 0xFFFFFFFFu) | rd32(0x002E6594u) << 1 | rd32(0x002E65E8u) << 4 | rd32(0x002E65ECu) << 8;   /* (card worker busy, card dialog mode, card manager state / next) */
        if (w != wid || p != wipe || q != pend || c != card) {
            fprintf(stderr, "[load] t %.3f v%u state: wid %d wipe %d pending %u card %s mode %u state %u/%u\n", now_s(), ps2_vblank_count(), (int)w, (int)p, q, c & 1 ? "busy" : "idle", (c >> 1) & 7, (c >> 4) & 15, (c >> 8) & 15);
            wid = w; wipe = p; pend = q; card = c;
        }
    }
    return 0;
}

void load_log_start(void) {
    if (load_log_on() <= 0) return;
    timeBeginPeriod(1);
    HANDLE h = CreateThread(NULL, 0, poll_thread, NULL, 0, NULL);
    if (h) CloseHandle(h);
    fprintf(stderr, "[load] t %.3f load timeline on (PS2_LOAD_LOG); tick0 %llu\n", now_s(), (unsigned long long)GetTickCount64());
}
