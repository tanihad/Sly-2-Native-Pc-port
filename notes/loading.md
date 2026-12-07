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
  opening keeps playing meanwhile, at most 8 s) for
  - the memory card worker to be idle (0x2F633C +4 = -1);
  - the card manager's boot check (state 0x2E65E8 = 6: the save data read; START before it finds no save);
  - the game's controller setup (pad.c `pad_game_ready`: analog with pressure, locked; a press before it is lost);
  - with Reimagined textures: the title's list and the last played level's list of AI images built (gpu_tex_ai.h
    `gpu_ai_level_ready` = 2, see below; the preloads may use 8 ms a frame meanwhile, `gpu_ai_preload_boost`), so the
    title never shows textures changing and Resume Game starts with the level's images ready, as the 30 s of the
    original start-up allowed.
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

Locked sessions (gpu-measure.lock), 2560 x 1440, 165 fps, Reimagined, warm cache. Session 2 (2026-12-05 09:3x, quiet GPU,
final code): before = brt2 (intro show, PS2_FASTLOAD=0), after = a3 / a4 / art2. Session 1 (06:4x, other agents' unlocked
game runs on the GPU): before b1 / b2, after a1 / a2 (before the title-waits-for-all-lists change).

| load (input -> first frame of the level's 3D) | before | after | of which the wipe |
|---|---|---|---|
| boot -> title screen | 33.9 (session 1: 35.8 / 47.8) | **4.1 / 4.1 / 4.4** (session 1: 5.9 / 3.9) | - |
| title -> ep2 hub (Resume Game) | 0.31 (0.67 / 0.56) | 0.30 / 0.30 (0.66 / 0.51) | none |
| hub -> job (game's job start, wiped) | 2.04 (2.19 / 2.25) | 1.92 / 2.02 (2.11 / 2.19) | 1.72-1.94 |
| job -> hub (w8) | (0.65 / 0.49) | 0.28 / 0.28 (0.57 / 0.38) | none |
| door into a job level (0x228610, wiped) | (2.18 / 2.17) | 1.92 (2.09 / 2.04) | 1.74 |
| level change ep2 -> ep1 hub | (0.77 / 0.48) | 0.32 / 0.32 (0.67 / 0.37) | none |

- The disc and the EE are already fast: a level is 0.15-0.45 s of EE work, 7-13 MB read in 0.004-0.04 s.
- Start-up: 34-48 s -> 4 s (legal screen 4.4 s + opening ~28 s gone; the start-up's GPU stall - Reimagined image classes
  being created while the EE waited for each picture, 2-2.5 s - no longer holds the EE). With Reimagined the title now
  waits for the title's and the last level's AI lists (1.5-1.9 s after the title world loaded, preloads boosted to 8 ms
  a frame meanwhile): tex_pop_gate after it: 0 visible swaps, first images <= 3 frames 939, 4-15 frames 15, > 15 none
  (before this wait, with the title up after 0.2 s: 805 / 45 / 71 between 16 and 63 frames).
- Level loads on a quiet GPU: unchanged within noise (the presenter keeps up); the gain of not waiting for pictures
  shows when the GPU is busy (session 1: 0.1 s per load; unlocked runs with other agents' games: up to several s).
- Death mask / Job Failed -> retry use the wiped transition + level load (the same as a job start: ~1.7-1.9 s wipe +
  0.2-0.3 s load); the scripted retry (-Retry) did not reach Neyla's Job Failed page in the locked runs, so it is not
  in the table. Poking sly.hpCur (0x3D4AB0) to 0 does not kill Sly.
- The remaining time of wiped loads is the wipe (80-90 %): game time, the same on the PS2. Owner decision below.

## Gates (final code, main 0003e21 merged)

run_tests 16/16; 28 unit suites pass (shot once flaky, passes alone); gpu_diff_all mixed S=1 28/28; m9_exact S1+S3 -Game 56/56
identical; tex_pop_gate PASS (0 visible swaps; first images <= 3 frames 936, 4-15 frames 17, none later);
gfx_stress_gate -Cold PASS (1858 changes, 0 crashes, quiet GPU); playthrough (load_times -Play: Resume, pause -> Save and
Quit to Title -> title (opening skipped again) -> Resume that save -> job start) OK; after: boot -> title 4.75 s, loads as
in the table.

## Owner decision

- **Faster wipe** (the Sly-mask iris before / after job starts, doors, deaths, retries: ~1.8 s closing + ~1.8 s opening
  while playing): could be played at 2x (its 2D scene's clock) as an option. Not done: it is the game's presentation,
  not a loading cost.

## Traps

- [IO.File] relative paths resolve against the .NET current directory (the main checkout), not PowerShell's location.
- Unlocked timing runs are meaningless on this PC while other agents run games (wipes of 20 s, 2.9 s GPU frames).
  **Open**: with 5-7 other agents' games starving the GPU (0.4-2.9 s GPU frames, 2-4 VBlanks/s), START on the title was
  ignored in several skip runs (no transition; card state 6/6 and the controller set up), so gfx_stress_gate -Cold made
  0 changes there. Never seen on a quiet GPU (every locked run resumed on the first START; gfx_stress -Cold 1995 changes).
  Not reproduced with the intro shown (the slow runs never reached its title). load_times.ps1 presses START again.
- The card manager (0x2E65E0, per frame 0x1AB1A0) reads the card after the title world loaded: state +8 15 -> 0 -> 3 ->
  5 -> 6 (= save data found); dialog mode 0x2E6594 stays 1. intro.c waits for 6 (other settled states after 1.5 s).
- Frame dumps: fastload never drops a dumped VBlank (ps2_dump_wanted), so dump runs see every picture.
