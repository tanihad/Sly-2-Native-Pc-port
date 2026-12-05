/* PS2_LOAD_LOG=1: a timeline of the game's loads (notes/loading.md). Off by default; nothing changes in the game.
 *
 * Lines "[load] t <s> v<vblank> <event>" (wall seconds since the start), from
 *   - instruction patches (recomp/patches.py "load_*"): the main loop's level load (0x20E890: begin when the pending
 *     transition is taken, end when the new level is set up), with the EE thread's CPU time and the disc reads in it;
 *   - the transition hook (0x22B490 entry): a level load queued (descriptor, start point, flags, wipe kind, caller);
 *   - the movie player's entry / return (0x1B3BD0);
 *   - a poll thread (every 2 ms): widCurrent (0x3D4A68), the wipe's state (0x443740 +0) and the pending transition
 *     flag (0x3DD490 +0x3BF0), on every change. */
#include "ps2_internal.h"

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

static struct { double t, cpu; LONG64 sec, tk, calls; } lb;

/* patches: 1 load begin, 2 load end (main loop 0x20E890); 3 movie begin, 4 movie end */
void load_log_mark(ps2_ctx* ctx, int what) {
    (void)ctx;
    if (load_log_on() <= 0) return;
    double t = now_s();
    switch (what) {
    case 1:
        lb.t = t; lb.cpu = thread_cpu_s(); lb.sec = cd_sectors; lb.tk = cd_ticks; lb.calls = cd_calls;
        fprintf(stderr, "[load] t %.3f v%u load begin (wid %d)\n", t, ps2_vblank_count(), (int)rd32(WID_CURRENT));
        break;
    case 2: {
        double cpu = thread_cpu_s() - lb.cpu;
        fprintf(stderr, "[load] t %.3f v%u load end (wid %d): %.3f s, EE thread CPU %.3f s, disc %lld sectors (%.1f MB) in %lld reads, %.3f s\n",
                t, ps2_vblank_count(), (int)rd32(WID_CURRENT), t - lb.t, cpu, (long long)(cd_sectors - lb.sec),
                (double)(cd_sectors - lb.sec) * 2048.0 / 1048576.0, (long long)(cd_calls - lb.calls),
                (double)(cd_ticks - lb.tk) / (double)freq.QuadPart);
        break;
    }
    case 3: fprintf(stderr, "[load] t %.3f v%u movie begin\n", t, ps2_vblank_count()); break;
    case 4: fprintf(stderr, "[load] t %.3f v%u movie end\n", t, ps2_vblank_count()); break;
    default: break;
    }
}

/* the transition hook (0x22B490 entry): a0 game, a1 descriptor, a2 start point, t0 flags, t1 wipe kind */
void load_log_transition(ps2_ctx* ctx) {
    if (load_log_on() <= 0) return;
    fprintf(stderr, "[load] t %.3f v%u transition queued: desc %08X warp %X flags %X wipe %d (from %06X)\n", now_s(),
            ps2_vblank_count(), ctx->r[5].uw[0], ctx->r[6].uw[0], ctx->r[8].uw[0], (int)ctx->r[9].sw[0], ctx->r[31].uw[0]);
}

static DWORD WINAPI poll_thread(void* arg) {
    (void)arg;
    uint32_t wid = 0xFFFFFFFFu, wipe = 0xFFFFFFFFu, pend = 0xFFFFFFFFu;
    for (;;) {
        Sleep(2);
        if (!ps2_ram) continue;
        uint32_t w = rd32(WID_CURRENT), p = rd32(WIPE), q = rd32(GAME_PENDING);
        if (w != wid || p != wipe || q != pend) {
            fprintf(stderr, "[load] t %.3f v%u state: wid %d wipe %d pending %u\n", now_s(), ps2_vblank_count(), (int)w, (int)p, q);
            wid = w; wipe = p; pend = q;
        }
    }
    return 0;
}

void load_log_start(void) {
    if (load_log_on() <= 0) return;
    timeBeginPeriod(1);
    HANDLE h = CreateThread(NULL, 0, poll_thread, NULL, 0, NULL);
    if (h) CloseHandle(h);
    fprintf(stderr, "[load] t %.3f load timeline on (PS2_LOAD_LOG)\n", now_s());
}
