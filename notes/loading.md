# Start-up and loading (next/fastload, 2026-12-05)

The owner: skip the intro logos, make loading faster. What the time is made of, what changed, and how to measure it.

## Start-up: [game] intro = skip (default) | show

Options > Display > **Start-up intro**: Skip / Show (sly2.ini `[game] intro`, environment `PS2_INTRO=show|skip`). Used
the next time the intro would play (the next start).

**The disc's start-up** (boot sequence object 0x2E1E88, built by 0x1A4E08, ops of 0x1C bytes run by 0x1A4E80; op table
0x2A6A20):
1. op 0: the **legal screen** - a 4.4 s movie (264 VBlanks; descriptor 0x2A3868: "Sly 2: Band of Thieves is a
   trademark of Sony Computer Entertainment America ... Developed by Sucker Punch"), queued into the movie playlist
   0x2F66B0 (0x1B3A48: +0 count <= 4, 0x40-byte entries) and followed by a transition without a wipe to the empty
   descriptor 0x2BFCA0; the playlist plays inside the main loop's level load (0x20EB2C -> 0x1B3B08 -> 0x1B3BD0). There is
   no separate company-logo movie: this card is the only "logo" screen.
2. op 5: the memory card check.
3. op 2: the **title world** (wid 0, descriptor 0x2A38A8, flags 1, wipe 0x30A). Its level script plays the **opening**
   (~28 s: the narrated intro and the "Sly Cooper the thief" card), then the title screen (0x1DD920, "Press START").
   START skips the opening: a level-script button condition (0x1E3890 case "pad button": 0x1E4048 jal 0x187D80(pad
   0x2DFC00, mask at condition +0x10) -> $v0, copied into $s2 in the delay slot of 0x1E4050).

**Skip** (runtime/intro.c; patches intro_* in recomp/patches.py; every function tests the setting first, Show = the
disc's start-up unchanged):
- `intro_movie_queued` (after 0x1A4EEC in 0x1A4E80): op 0 just queued the legal screen -> the playlist entry is taken
  back (count - 1). The op's transition still runs; only the movie is not played.
- `intro_button` (before 0x1E4050): once the title world has loaded (`intro_load_end`, 0x20EF74), its first START
  condition is answered "pressed" - the game's own skip, the same state as a player pressing START. It waits (the
  opening keeps playing meanwhile, at most 5 s / 8 s) for
  - the memory card worker to be idle (0x2F633C +4 = -1): the title reads the save slots and the legal screen used to
    cover that;
  - with Reimagined textures: the title's own list of AI images to be built (gpu_tex_ai.h `gpu_ai_level_ready`, see
    below), so the title screen never shows textures changing. The last played level's preloads (for Resume Game) go on
    while the title is up.
- `intro_title_up` (0x1DD964, the title asks for START): nothing more is answered until the title world loads again.

**Other skips that exist** (not changed): movies (chalk talks, episode intros and endings, Watch a Movie) are skippable
with START / X / O / Triangle / Square (the player 0x1B3DB4: mask 0x91F), except one movie (descriptor 0x2A39A8) the
first time it plays in a session (flag 0x2F68F8, set after it was watched; 0x2C0268 would make every movie skippable).
Binocucom briefings advance with X. In-engine job intro cutscenes (e.g. m1_boss, ~3 min) have no skip in the game; none
was added (no game path to reuse).

## Where a load's time goes

`PS2_LOAD_LOG=1` (runtime/load_log.c): lines `[load] t <s> v<vblank> ...` - transition queued (0x22B490 entry hook:
descriptor, start point, flags, wipe kind, caller), load begin / end (patches in the main loop 0x20E890: 0x20E8D0 when
the pending transition is taken, 0x20EF74 after the new level is set up) with the EE thread's CPU time, the disc reads
in it and the EE's waits for the GS thread by reason (gs_thread.c: queue full / sync / previous picture not presented),
movie begin / end, the title screen's first update, and from a 2 ms poll thread: widCurrent, the wipe's state
(0x443740 +0: 0 idle, 1 closing, 3 closed -> the load, 2 opening), the pending flag (0x3DD490 +0x3BF0), the card
worker, and with Reimagined "3D on / off" (frames that draw the 3D's art). `PS2_PERF=1` adds the EE thread's time by
category (EE, VU, IOP, GS wait, idle, ...).

A level change is: [wipe closes: the Sly-mask iris, ~1.9 s, only for wiped transitions] -> the load (the main loop,
synchronous: the world file read and decompressed, the level set up) -> [the wipe opens, ~1.8 s, while the level plays].
Title -> hub (Resume), the `w` / quit-to-hub travel and Exit to Episode Menu use no wipe (one black frame); job starts,
doors between levels (0x228610), the death mask and Job Failed -> retry use the wipe.

- **Disc**: reads are host reads of the ISO (cdvd.c: no seek or rotation model). A hub's 12.5 MB in ~470 reads take
  0.004-0.04 s; the IOP's sceCdRead (sound banks, streams) completes at its next 1 ms pass.
- **EE work**: 0.15-0.45 s of CPU per level (decompression, setup).
- **Waiting for the GS thread** ("picture not presented"): every VBlank the EE queues that VBlank's picture and first
  waits until the previous one is presented. During a load the presenter is slowed by Enhanced / Reimagined texture
  builds and class growths (single frames of 30-140 ms) and by a busy GPU, so the load waited 0.1-1.5 s for
  loading-screen pictures, up to 4 s on a busy GPU; at start-up (before the first level load) 2.3 s.
- **The wipe**: game time (its 2D scene's labels 0x311 -> 0x314 closing, 0x30F opening), the same on the PS2. Not
  changed (owner decision below).

## Loads without waiting for pictures (runtime/fastload.c, PS2_FASTLOAD=0: off)

A VBlank whose previous picture is still in flight is not queued (gs_thread.c `gs_queue_vsync`, the GS thread presents
the newer one next) while the start-up runs (before the first level load) or a level load runs and - with Reimagined -
the level's own AI list is ready; never during a movie, frame dumps or a GS recording. The game's VBlank interrupts,
semaphores and clock are unchanged; only fewer loading-screen pictures. With Reimagined and the level's list not ready
the load keeps the old pace, which is also the preloads' time: loads never end earlier than before while images are
still coming (no new pop-in).

**Ready signal** (gpu_tex_ai.h, `gpu_ai_level_ready`): after a level change, every frame until true: the level's list
read and queued (`RQ.mstate` 0, `ipre` past the level's own records - the title's list is followed by the last played
level's, which is not waited for) and none of its records' images still queued, decoding or decoded-but-not-built
(images that cannot come - no file, excluded, failed, deferred while shown - do not count). Logged with PS2_AI_LOG /
PS2_AI_POPLOG ("its N listed images are ready").

## Measurements

scripts/load_times.ps1 (one headless run on the owner's settings, warm texture cache; `-Retry`: Neyla's chase in
episode 1 failed by standing still -> X = the retry; `-Intro show -Extra PS2_FASTLOAD=0` = before). Seconds from the
transition (input) to the first frame with the level's 3D.

(table: see the end of this file, filled in by the measurement session)
