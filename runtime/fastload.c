/* (fastload) Loads without waiting for pictures nobody needs (notes/loading.md "Waits during loads"). PS2_FASTLOAD=0: off.
 *
 * Every VBlank the EE queues that VBlank's picture for the GS thread (gs_thread.c gs_queue_vsync) and first waits until
 * the previous one is presented: at most one picture in flight. During a level load the game's main loop runs the load
 * synchronously (0x20E890, 0.2-0.5 s of EE work) and its render thread shows the loading screen; whenever the presenter
 * is slower than the VBlanks - Enhanced / Reimagined texture builds, class growths, a busy GPU - the load itself waits
 * for those loading-screen pictures (measured: 0.1-4 s per load, "picture not presented" in PS2_LOAD_LOG). With this on,
 * a VBlank whose previous picture is still in flight is not queued (the GS thread presents the newer one next) while
 *   - the start-up runs (before the first level load: the IOP's modules, the memory card, the Reimagined preloads'
 *     image classes), or
 *   - a level load runs (between the load patches) and, with Reimagined textures, the level's own list of AI images is
 *     ready (gpu_ai_level_ready) - otherwise the load keeps its old pace and the preloads their time (no pop-in);
 * never while a movie plays (its pictures are paced by the VBlanks), for a VBlank whose picture is dumped (PS2_DUMP_FRAMES)
 * or while GS-recording. The game
 * sees nothing of it: its VBlank interrupts, semaphores and clock are unchanged; only fewer loading-screen pictures. */
#include "ps2_internal.h"
#include "settings.h"

#include <stdlib.h>
#include <string.h>
#include <windows.h>

int gpu_ai_level_ready(uint32_t* frame) __attribute__((weak));   /* (gpu_tex_ai.h) */

static int on = -1;
static volatile int loads_seen, in_load, in_movie;
static volatile LONG64 dropped;

static int fastload_on(void) {
    if (on < 0) {
        const char* e = getenv("PS2_FASTLOAD");
        on = !(e && *e == '0');
        if (!on) fprintf(stderr, "[fastload] off (PS2_FASTLOAD=0): the EE waits for every loading-screen picture\n");
    }
    return on;
}

/* (gs_thread.c, EE thread, at a VBlank whose previous picture is still in flight) 1 = do not queue this one */
int ps2_dump_wanted(uint32_t vb);

int fastload_vsync_drop(uint32_t vblank) {
    if (fastload_on() <= 0 || in_movie || ps2_dump_wanted(vblank)) return 0;
    int ok = !loads_seen;              /* (the start-up) */
    if (!ok && in_load) {
        ok = 1;
        if (settings_look(&ps2_settings) == SETTINGS_LOOK_REIMAGINED && gpu_ai_level_ready && !gpu_ai_level_ready(NULL)) ok = 0;
    }
    if (ok) dropped++;
    return ok;
}

/* (load_log.c's patches) 1 load begin, 2 load end, 3 movie begin, 4 movie end */
void fastload_mark(int what) {
    switch (what) {
    case 1: in_load = 1; loads_seen = 1; break;
    case 2: in_load = 0; break;
    case 3: in_movie = 1; break;
    case 4: in_movie = 0; break;
    default: break;
    }
}

long long fastload_dropped(void) { return dropped; }
