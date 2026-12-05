/* (animsmooth) Even game frames above 60 fps (notes/frame-rate.md "Smooth motion above 60 fps").
 *
 * Above 60 the frame limiter (ps2_runtime.c host timer) lets the game start a frame as soon as its render thread asks,
 * at most `frame_rate` times a second. When a later stage of the pipeline is the slowest (the GPU at 1440p, usually) the
 * queues between the stages fill and the game is held back by whichever wait hits the full queue: its frames then start
 * at uneven times (measured: 2.5 .. 17 ms around an 8 ms mean, a hitch every ~0.2 s) while the GPU presents at an even
 * rate - each picture shows the world advanced by an uneven dt at an even interval: judder - and every picture waits
 * behind the full queues (~30 ms from the game's VBlank to Present).
 *
 * The pacer measures every stage's time per game frame (GPU + present, the GS thread, the GPU frontend, the graphics
 * worker), keeps a level per stage (mean + 2 deviations, following within ~16 frames) and gives the limiter a period a
 * little above the slowest stage's level: the queues stay empty, the game is never held back by them, and its frames
 * (and dt) come at an even pace. Nothing changes at 60 (the default) or while movies / the RC chopper keep 59.94, and the
 * game's speed is real time at any pace (its dt is the real time between frames).
 *
 *   PS2_FRAME_PACE=0       off (the limiter as before)
 *   PS2_FRAME_PACE_LOG=1   once a second: the pace and each stage's level */
#pragma once
#include <stdint.h>

enum { FP_GPU, FP_GS, FP_FRONT, FP_WORKER, FP_NSTAGES };

int     frame_pace_enabled(void);
/* a stage's time for one game frame (ms), from that stage's thread */
void    frame_pace_cost(int stage, double ms);
/* the render thread: how long after its VBlank a picture's GPU work could start (ms) */
void    frame_pace_backlog(double ms);
/* the limiter (host timer thread): once per raised VBlank, then the pace period now in QPC ticks (0 = no pacing) */
void    frame_pace_frame(void);
int64_t frame_pace_gap(int64_t qpf);
double  frame_pace_ms(void);
