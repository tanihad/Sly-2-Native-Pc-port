/* (animsmooth) Even game frames above 60 fps (frame_pace.h; notes/frame-rate.md "Smooth motion above 60 fps"). */
#include "frame_pace.h"
#include "frame_rate.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

/* per stage: its last 32 times per game frame (written by the stage's own thread) and their level: the 8th largest (p75):
 * a single slow frame (a shader, an upload) is absorbed by the queues and must not slow the game down, a heavier view
 * (most frames slower) raises the level within a few frames */
#define WIN 32
#define TOPN 8                                   /* the level: the 8th largest of 32 (p75) */
typedef struct { volatile LONG64 lvl_ns, t_qpc; float v[WIN]; uint32_t n; } stage;
static stage st[FP_NSTAGES];
static const char* const st_name[FP_NSTAGES] = { "GPU", "GS thread", "frontend", "worker" };
static volatile LONG64 gap_ns;           /* the pace period now (ns); 0 = none */
static double backlog_avg;
static int on = -1, log_on;
static LARGE_INTEGER qf;

static int enabled(void) {
    if (on < 0) {
        const char* e = getenv("PS2_FRAME_PACE");
        on = !(e && *e && atoi(e) == 0);
        e = getenv("PS2_FRAME_PACE_LOG");
        log_on = e && atoi(e) > 0;
        QueryPerformanceFrequency(&qf);
    }
    return on;
}

/* active: above 60, and not with PS2_FRAME_DT_FIXED (tests: game time per frame fixed, the cadence does not matter there and
 * must stay what those runs were made with) */
static int active(void) { return enabled() && frame_rate_high() && !(ps2_frame_dt_fixed > 0.0f); }

int frame_pace_enabled(void) { return enabled(); }

void frame_pace_cost(int s, double ms) {
    if (s < 0 || s >= FP_NSTAGES || !(ms >= 0) || ms > 200.0 || !enabled()) return;
    stage* p = &st[s];
    if (!active()) { p->n = 0; InterlockedExchange64(&p->lvl_ns, 0); return; }
    p->v[p->n++ % WIN] = (float)ms;
    if (p->n < 8) return;
    uint32_t k = p->n < WIN ? p->n : WIN;
    float top[TOPN];                             /* the TOPN largest */
    for (int j = 0; j < TOPN; j++) top[j] = 0;
    for (uint32_t i = 0; i < k; i++) {
        float x = p->v[i];
        for (int j = 0; j < TOPN; j++) if (x > top[j]) { float t = top[j]; top[j] = x; x = t; }
    }
    InterlockedExchange64(&p->lvl_ns, (LONG64)((double)top[k >= WIN ? TOPN - 1 : (TOPN - 1) * k / WIN] * 1e6));
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    InterlockedExchange64(&p->t_qpc, t.QuadPart);
}

/* The stages' times miss what lies between them (the GPU idles between command buffers: at 1440p the timestamps of a GPU-bound
 * game summed ~0.5 ms below its interval between pictures), so the pace is corrected by the backlog: how long after its VBlank
 * the render thread could start a picture (~0.3 ms when nothing waits; ~25 ms when the queues are full). The correction (an
 * integrator, 0.005 ms per frame per ms of difference, -0.5 .. +2.5 ms) settles where ~1 ms of backlog remains: the GPU always
 * has the next frame and nothing upstream waits for it. */
static volatile LONG64 corr_ns;
static double corr;
void frame_pace_backlog(double ms) {
    if (!enabled() || !(ms > -50.0 && ms < 200.0)) return;
    if (!active()) { corr = 0; backlog_avg = 0; InterlockedExchange64(&corr_ns, 0); return; }
    backlog_avg += (ms - backlog_avg) * 0.1;
    double e = ms - 1.0;
    if (e > 4.0) e = 4.0;
    if (e < -1.0) e = -1.0;
    corr += 0.005 * e;
    if (corr < -0.5) corr = -0.5;
    if (corr > 2.5) corr = 2.5;
    InterlockedExchange64(&corr_ns, (LONG64)(corr * 1e6));
}

/* once per game frame (the limiter raised its VBlank): the pace period follows the slowest stage's level + 2% + 0.1 ms + the
 * backlog correction, eased over a few frames (up) / ~20 frames (down): each step is a change of the game's dt, small steps
 * are not seen */
void frame_pace_frame(void) {
    if (!active()) { InterlockedExchange64(&gap_ns, 0); return; }
    double worst = 0;
    int ws = -1;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    for (int s = 0; s < FP_NSTAGES; s++) {
        if (now.QuadPart - st[s].t_qpc > qf.QuadPart / 2) continue;   /* (a stage that stopped reporting: not its old level) */
        double v = (double)st[s].lvl_ns * 1e-6;
        if (v > worst) { worst = v; ws = s; }
    }
    double target = worst > 0 ? worst * 1.02 + 0.10 + (double)corr_ns * 1e-6 : 0;
    if (target > 1000.0 / 30.0) target = 1000.0 / 30.0;   /* (below 30 fps the game's own clamp slows it down anyway) */
    double cur = (double)gap_ns * 1e-6;
    double next = cur <= 0 ? target : cur + (target - cur) * (target > cur ? 0.2 : 0.05);
    if (target <= 0) next = 0;
    InterlockedExchange64(&gap_ns, (LONG64)(next * 1e6));
    if (log_on) {
        static LONGLONG last;
        if (now.QuadPart - last >= (LONGLONG)log_on * qf.QuadPart) {   /* (PS2_FRAME_PACE_LOG=<seconds>) */
            last = now.QuadPart;
            fprintf(stderr, "[fps] pace: %.2f ms (%.1f frames/s), limited by the %s (%.2f ms); GPU %.2f, GS thread %.2f, frontend %.2f, "
                            "worker %.2f ms; backlog %.2f ms, correction %+.2f ms\n", next, next > 0 ? 1000.0 / next : 0.0,
                    ws >= 0 ? st_name[ws] : "-", worst, (double)st[FP_GPU].lvl_ns * 1e-6, (double)st[FP_GS].lvl_ns * 1e-6,
                    (double)st[FP_FRONT].lvl_ns * 1e-6, (double)st[FP_WORKER].lvl_ns * 1e-6, backlog_avg, (double)corr_ns * 1e-6);
        }
    }
}
int64_t frame_pace_gap(int64_t qpf) {
    if (!active()) return 0;
    double g = (double)gap_ns * 1e-6;
    return g > 0 ? (int64_t)(g * 1e-3 * (double)qpf) : 0;
}

double frame_pace_ms(void) { return (double)gap_ns * 1e-6; }
