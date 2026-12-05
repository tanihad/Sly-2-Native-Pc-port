/* Unit tests of the even-frame pacer (runtime/frame_pace.c, animsmooth): nothing at 60; above it the slowest stage's level sets
 * the limiter's period, one slow frame does not move it, a heavier view does, the backlog corrects it (-0.5 .. +2.5 ms), and
 * the switches (PS2_FRAME_PACE=0, PS2_FRAME_DT_FIXED) turn it off. */
#include "frame_pace.h"
#include "frame_rate.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const int64_t qpf = 10000000;
static double gap_ms(void) { return (double)frame_pace_gap(qpf) * 1000.0 / (double)qpf; }
static void frames(int n, double gpu, double gs, double front, double worker, double backlog) {
    for (int i = 0; i < n; i++) {
        frame_pace_cost(FP_GPU, gpu);
        frame_pace_cost(FP_GS, gs);
        frame_pace_cost(FP_FRONT, front);
        frame_pace_cost(FP_WORKER, worker);
        frame_pace_backlog(backlog);
        frame_pace_frame();
    }
}
int main(void) {
    const char* e = getenv("PS2_FRAME_PACE");
    if (e && atoi(e) == 0) {                     /* (run.ps1 runs it a second time with the switch off) */
        frame_rate_set(FRAME_RATE_UNLIMITED);
        frames(100, 8.0, 1.0, 1.0, 1.0, 1.0);
        CHECK(frame_pace_gap(qpf) == 0, "PS2_FRAME_PACE=0: no pacing");
        printf("frame pace tests (off): %d checks, %d failed\n", checks, fails);
        return fails ? 1 : 0;
    }
    frame_rate_set(60);
    frames(100, 8.0, 1.0, 1.0, 1.0, 1.0);
    CHECK(frame_pace_gap(qpf) == 0, "60: no pacing");

    frame_rate_set(FRAME_RATE_UNLIMITED);
    frames(200, 8.0, 1.0, 1.5, 2.0, 1.0);
    double g = gap_ms();
    CHECK(fabs(g - (8.0 * 1.02 + 0.1)) < 0.05, "unlimited, GPU 8 ms, 1 ms backlog: pace 8.26 ms (%.3f)", g);
    frames(1, 30.0, 1.0, 1.5, 2.0, 1.0);         /* one slow frame (a shader): absorbed by the queues */
    frames(3, 8.0, 1.0, 1.5, 2.0, 1.0);
    CHECK(fabs(gap_ms() - g) < 0.05, "one 30 ms GPU frame does not move the pace (%.3f)", gap_ms());

    frames(60, 11.0, 1.0, 1.5, 2.0, 1.0);        /* a heavier view */
    CHECK(fabs(gap_ms() - (11.0 * 1.02 + 0.1)) < 0.1, "GPU 11 ms: pace 11.32 ms (%.3f)", gap_ms());
    frames(200, 1.0, 9.0, 1.5, 2.0, 1.0);        /* the GS thread is the slowest now */
    CHECK(fabs(gap_ms() - (9.0 * 1.02 + 0.1)) < 0.1, "GS thread 9 ms: pace 9.28 ms (%.3f)", gap_ms());

    frames(200, 8.0, 1.0, 1.5, 2.0, 1.0);
    frames(100, 8.0, 1.0, 1.5, 2.0, 20.0);       /* the queues fill: the stages' times were too optimistic */
    CHECK(fabs(gap_ms() - (8.26 + 2.0)) < 0.1, "a backlog adds up to 0.02 ms per frame (%.3f)", gap_ms());
    frames(200, 8.0, 1.0, 1.5, 2.0, 20.0);
    CHECK(fabs(gap_ms() - (8.26 + 2.5)) < 0.1, "at most +2.5 ms (%.3f)", gap_ms());
    frames(3000, 8.0, 1.0, 1.5, 2.0, 0.3);       /* nothing waits: back down, at most 0.5 ms below the stages' level */
    CHECK(fabs(gap_ms() - (8.26 - 0.5)) < 0.05, "no backlog: 7.76 ms (%.3f)", gap_ms());

    frames(50, 50.0, 1.0, 1.0, 1.0, 1.0);
    CHECK(gap_ms() <= 1000.0 / 30.0 + 0.01, "never slower than 30 fps (%.3f)", gap_ms());
    frame_rate_movie(1);
    frames(10, 8.0, 1.0, 1.0, 1.0, 1.0);
    CHECK(frame_pace_gap(qpf) == 0, "a movie (59.94): no pacing");
    frame_rate_movie(0);

    ps2_frame_dt_fixed = 1.0f / 165.0f;          /* (tests' fixed dt: the cadence does not matter) */
    frames(10, 8.0, 1.0, 1.0, 1.0, 1.0);
    CHECK(frame_pace_gap(qpf) == 0, "PS2_FRAME_DT_FIXED: no pacing");
    ps2_frame_dt_fixed = 0;

    printf("frame pace tests: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
