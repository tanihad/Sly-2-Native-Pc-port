/* (fastload) Start-up straight to the title screen: [game] intro = skip (default) | show; PS2_INTRO=show|skip overrides
 * the file (notes/loading.md "Start-up").
 *
 * The disc's start-up (the boot sequence 0x2E1E88, built by 0x1A4E08, run by 0x1A4E80 from the main loop):
 *   op 0  the legal screen (a 4.4 s movie, descriptor 0x2A3868) queued into the movie playlist 0x2F66B0 (0x1B3A48), then a
 *         transition without a wipe; the playlist plays inside the main loop's level load (0x20EB2C -> 0x1B3B08);
 *   op 5  the memory card check;
 *   op 2  the title world (wid 0): its script plays the opening (~28 s: the narrated intro and the "Sly Cooper the thief"
 *         card), which START skips (a level-script button condition: 0x1E4048 jal 0x187D80, the mask at condition +0x10),
 *         then the title screen (0x1DD920).
 * Skip changes two things and nothing else:
 *   - intro_movie_queued (patch after 0x1B3A48's call in op 0): the legal screen's playlist entry is taken back, so the
 *     load plays no movie; every other step of the sequence runs as before;
 *   - intro_button (patch at 0x1E4050, the condition's result): the first START condition of the title world's script
 *     after the title world has loaded is answered "pressed" - the game's own skip, exactly as if the player had pressed
 *     START (state identical to a skipped opening). With Reimagined textures it waits until the title's (and the last
 *     played level's) preloads are built (gpu_tex_ai.h "Ready before first sight"), at most 5 s: the opening keeps playing
 *     meanwhile, so the title screen never shows textures still changing (gpu_ai_level_ready: the title's own list; the last
 *     played level's preloads go on while the title is up). It also waits for the memory card worker (0x2F633C +4 = -1):
 *     and the card manager's boot check (0x2E65E8: 15 -> 0 -> 3 -> 5 -> 6 = card read, save data found; other settled states
 *     after 1.5 s): START before it finds no save; and for the game's controller setup (pad.c pad_game_ready: analog with
 *     pressure, locked): a press before it is lost (seen on a slow machine: the title then ignored START). Once the title screen runs (0x1DD964) or after
 *     the answer, nothing is answered until the title world loads again. */
#include "ps2_internal.h"
#include "settings.h"

#include <stdlib.h>
#include <windows.h>

#define LEGAL_MOVIE   0x002A3868u      /* the legal screen's file descriptor (op 0's argument in 0x1A4E08) */
#define PLAYLIST      0x002F66B0u      /* movie playlist: +0 count (<= 4), entries of 0x40 bytes from +4 */
#define WID_CURRENT   0x003D4A68u
#define BTN_START     0x0800u          /* the game's pad mask for START (0x1DD964) */
#define AI_WAIT_MS    8000u
#define CARD_WORKER   0x002F633Cu      /* the memory card worker: +4 = -1 when idle (menu_game.c) */
#define CARD_STATE    0x002E65E8u      /* the card manager (0x2E65E0, per frame 0x1AB1A0): +8 state, +0xC the state it goes to */
#define CARD_OK       6u               /* (0x1AB418) the card read, its save data found: the title's Resume knows its slot */
#define CARD_WAIT_MS  8000u

int gpu_ai_level_ready(uint32_t* frame) __attribute__((weak));   /* (gpu_tex_ai.h; tools without the GPU renderer: none) */
int gpu_art_uses(uint32_t* frame) __attribute__((weak));
void gpu_ai_preload_boost(int on) __attribute__((weak));
int pad_game_ready(void) __attribute__((weak));   /* (pad.c) */

static int armed;                      /* the title world was loaded: its opening may be skipped */
static int title_new;                  /* (PS2_LOAD_LOG) the title screen's first update after that load */
static ULONGLONG armed_at;
static uint32_t armed_frame;           /* the GPU renderer's Reimagined frame then */

static uint32_t rd32(uint32_t a) { uint32_t v; memcpy(&v, ps2_ram + (a & (PS2_RAM_SIZE - 1)), 4); return v; }
static void wr32(uint32_t a, uint32_t v) { memcpy(ps2_ram + (a & (PS2_RAM_SIZE - 1)), &v, 4); }

static int skip_on(void) { return ps2_settings.intro_skip != 0; }

/* (patch after 0x1A4EEC, op 0 of the boot sequence: s0 = the op, +4 its movie descriptor) */
void intro_movie_queued(ps2_ctx* ctx) {
    if (!skip_on() || rd32(ctx->r[16].uw[0] + 4) != LEGAL_MOVIE) return;
    uint32_t n = rd32(PLAYLIST);
    if (n == 0 || n > 4) return;
    wr32(PLAYLIST, n - 1);             /* (the entry just queued: 0x1B3A48 appends) */
    fprintf(stderr, "[intro] legal screen skipped ([game] intro = skip)\n");
}

/* (patch at 0x20EF74: the main loop's level load is done) */
void intro_load_end(ps2_ctx* ctx) {
    (void)ctx;
    if (rd32(WID_CURRENT) == 0) {
        armed = 1; armed_at = GetTickCount64(); title_new = 1;
        if (gpu_art_uses) gpu_art_uses(&armed_frame);
    }
    else armed = 0;
}

/* (patch at 0x1DD964: the title screen is up and asks for START) */
void intro_title_up(ps2_ctx* ctx) {
    void load_log_mark(ps2_ctx*, int);
    if (title_new) { title_new = 0; load_log_mark(ctx, 5); }
    armed = 0;
    if (gpu_ai_preload_boost) gpu_ai_preload_boost(0);
}

/* (patch at 0x1E4050: v0 = a level script's button condition, s3 = the condition, +0x10 its mask) */
void intro_button(ps2_ctx* ctx) {
    if (!armed || !skip_on() || ctx->r[2].uw[0]) return;
    uint32_t mask = rd32(ctx->r[19].uw[0] + 0x10);
    if (!(mask & BTN_START) || rd32(WID_CURRENT) != 0) return;
    ULONGLONG waited = GetTickCount64() - armed_at;
    uint32_t cs = rd32(CARD_STATE), cn = rd32(CARD_STATE + 4);   /* (the boot's card check: 15 -> 0 -> 3 -> 5 -> 6, ~0.1-0.5 s
                                         * after the title world loaded; START before it finds no save: 0x165E38 starts nothing) */
    int card_done = cs == cn && (cs == CARD_OK || (cs != 0 && cs != 3 && cs != 5 && cs != 15 && waited >= 1500));
    if ((!card_done || rd32(CARD_WORKER + 4) != 0xFFFFFFFFu) && waited < CARD_WAIT_MS) return;
    if (pad_game_ready && !pad_game_ready() && waited < CARD_WAIT_MS) return;   /* (the game still sets up the controller: a
                                         * press on the title then is lost - the opening used to cover it) */
    if (settings_look(&ps2_settings) == SETTINGS_LOOK_REIMAGINED && ps2_settings.renderer_gpu && gpu_ai_level_ready && waited < AI_WAIT_MS) {
        uint32_t fr = 0;                 /* (Reimagined: the title's images first - evaluated by a frame after the load) */
        int ready = gpu_ai_level_ready(&fr);
        if (ready < 2 || (int32_t)(fr - armed_frame) < 2) {   /* (meanwhile the preloads may use more of each frame) */
            if (gpu_ai_preload_boost) gpu_ai_preload_boost(1);
            return;
        }
    }
    armed = 0;
    if (gpu_ai_preload_boost) gpu_ai_preload_boost(0);
    ctx->r[2].ud[0] = mask & BTN_START;
    fprintf(stderr, "[intro] opening skipped, %.2f s after the title world loaded ([game] intro = skip)%s\n", waited / 1000.0,
            waited >= AI_WAIT_MS ? " - Reimagined textures not ready after 8 s" : "");
}
