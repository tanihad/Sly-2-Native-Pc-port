/* (prepall) "Prepare all levels" (Options > Graphics, Look = Reimagined; notes/ai-textures.md "Prepare all levels").
 *
 * Builds the Reimagined AI textures of every level ahead of time, so none are built while playing. A level's textures
 * are only known once the game draws it (notes/reimagined.md "Ready before first sight": no parser of the level data), so:
 *
 *   census   the game starts a second copy of itself (this exe, hidden, below normal priority, its own folder for settings,
 *            memory card and log under <cache>\prepare\run, never the player's controllers, no sound, a small cheap
 *            picture at 30 fps): from the title it loads every level in turn (warp.c warp_request_world), presses X
 *            and walks / turns the camera for a while, and writes each level's texture list (<cache>\levels\w<N>.bin,
 *            merged with the player's) and the source texels of every texture without a cache file (gpu_tex_ai.h export:
 *            <cache>\prepare\src\<key>.src). Progress: <cache>\prepare\progress.txt (a line per level; a new census
 *            skips the levels done, a level that stopped the census twice is skipped).
 *   build    the player's game feeds those sources to its own net within the same per-frame GPU budget as any texture
 *            built while playing (gpu_prep_build), after the game's own; the cache files are the usual ones (x4plus-v3,
 *            same keys and formats), the sources are deleted.
 *   state    <cache>\prepare\state.txt: "on" (continues at the next start until done), "off", "done". Stop = the census
 *            is ended (its files are written atomically), the sources stay for a later start.
 *
 * Tests: PS2_PREPARE_START=1 (start at once, as the menu's Start), PS2_PREPARE_WORLDS=2,3,12 (only these levels),
 * PS2_PREPARE_SWEEP=<seconds per level>, PS2_PREPARE_DELAY=<seconds before the census starts> (20). */
#pragma once
#include "menu.h"
#include "hw.h"

/* main, after the menu: the census process' set-up, or the player's game's manager thread */
void prepare_init(int headless);

/* the census process (PS2_PREPARE set by the player's game) */
int  prepare_child_on(void);
void prepare_child_frame(void);              /* warp.c: the top of the game's main loop (EE thread) */
void prepare_child_pad(pad_input* out);      /* window.c: its controller (port 0) */

/* the menu (menu_game.c host) */
unsigned prepare_status(menu_prep* p);
void prepare_start(void);
void prepare_stop(void);
