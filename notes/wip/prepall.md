# wip: prepall - "Prepare all levels" in the Options menu

**Goal**: one Options entry that builds every level's Reimagined AI textures ahead of time (no builds while playing),
in the background, resumable, cancellable, with progress + estimates; cache key/format unchanged (x4plus-v3).

**Status**: complete (2026-12-05; branch next/prepall, not merged)

## Design (decided 2026-12-04)
- Texture lists can only come from the engine drawing each level (no disc parser: notes/reimagined.md). So a **census
  child**: the game exe starts itself (env PS2_PREPARE=<parent pid>, PS2_HEADLESS, PS2_AUDIO_NULL, own scratch
  PS2_USER_DIR = <cache>\prepare\run, PS2_AI_CACHE_DIR = the parent's x4plus-v3 dir, PS2_ISO = the parent's disc),
  below-normal priority, no input, 30 fps, small present size. It loads every world from the title (warp.c REQ_WORLD;
  VERIFIED: w<world> loads straight from the title with an EMPTY memory card - build\exp\t1), presses X / sweeps the
  camera (the prototype's pad cycle), writes the level lists (levels\w<N>.bin, merged) and, net OFF, exports the source
  texels of every listed texture without a cache file as <cache>\prepare\src\<key>.src. Progress: <cache>\prepare\
  progress.txt ("done w<N> <listed> <exported>" per world; resumes by skipping done worlds).
- **Parent builds** the exported sources with its own net in spare GPU time (the existing per-frame budget = the same
  path as cold-cache play), saves cache files as usual, deletes the .src. GPU-heavy work stays under the parent's frame
  budget -> smooth by construction; the child only renders a small cheap picture.
- 41 worlds: 0, 2-15, 17, 19-43 (warp_tasks.txt start worlds).
- Menu: Graphics page, "Prepare all levels" (Reimagined + Enhanced textures only), value "12 of 41 levels" /
  "Preparing 12 of 41" / "All levels ready"; confirm dialog with time + disk estimate; Stop dialog; toast when done.
- State "wanted" persisted in <cache>\prepare\state.txt (continues at the next start until done).

## Done
- gpu_tex_ai.h: PS2_AI_CACHE_DIR, export mode (RX, PS2_AI_EXPORT=1), source feeding from a queue of its own (RX.pq,
  only when the game's own tile queue is empty), per-pid .tmp names, ra_excluded_src factored out.
- runtime/prepare.c/.h: census driver (title wait, warp_request_world, X + sweep pad, progress.txt, crash-skip),
  manager (spawn with job object + only the log handle inherited, PS2_* stripped, restart <= 5, done detection, toast,
  disk check, cleanup), menu status. warp.c warp_request_world; window.c child input; launch.c run_elf/run_disc.
- menu.c/.h/menu_draw.c/menu_overlay.c: row + Start/Stop dialogs + overlay_toast; tests/unit/menu test_prepare (463 ok).
- Verified (build\exp\p2): census child loads w2 / w3 from the title (555 / 209 listed, as the prototype's 567 / 216),
  writes sources; Faithful-look census keys == Reimagined keys (547 common of 556, metadata identical).
- scripts/prepare_gate.ps1 (on/off runs at the owner's settings, ep2 hub walk, checks).

- Verified end to end (build\exp\p7, owner_seed copy, world 3): census 204 listed / 144 sources -> all built by the
  game's net -> "all levels prepared", state done, census scratch cleaned. Resume (r1): game killed mid-level -> census
  killed with it (job), next start continues (state on), the interrupted level redone (only 38 new sources: the rest
  were files already), then 12 and 4.
- Fixed on the way: census waits for the title (world table set), no software fallback / fixed 1x (contention made it
  switch), done counts the source files itself (a stale builder listing declared done too early), crash-only skip,
  lists merged on write (ra_level_write), PS2_PREPARE_ECO=0 for tests (EcoQoS starves the census when other agents
  saturate the CPU: 90 % load).
- Unit suites all pass except `shot` (known flaky under load: 1 PNG, black at pad frame 300); run_tests 16/16.

## Next
1. Gates done: m9_exact S1+S3 -Game 57/57 identical, gpu_diff_all 28/28, gfx_stress -Cold PASS (1236 changes, 0
   crashes); shot fails on this loaded PC with main's exe too (black picture at pad frame 300): environmental.
2. build\exp\measure.ps1 -Tag pg2 waits for the lock in the background (output build\exp\measure_pg2.txt; if it is
   gone, start it again: powershell -File build\exp\measure.ps1 -Mode both -Tag pg3); then fill the notes' numbers.
   pg2 done (11:12-11:29, other agents' games ran during both runs: not clean): off GPU+present avg 16.00 p99 24.64
   max 219.78, interval avg 17.96 p99 42.86 max 308.90; on (census 2 levels + 3rd started, 0 sources built: the game's
   own new ep2 textures, 77, kept its queue busy) avg 11.78 p99 26.80 max 58.79, interval avg 12.93 p99 47.26 max 115.50.
   pg3 (-Seconds 600, so sources get built after the game's own) queued in the background -> measure_pg3.txt.
   A warm-up run without the lock (prepare_gate -SeedOut) was DENIED by the permission classifier: not retried.
   2026-12-05: main (8cd7f3b: hdr, hudhd, charshadow, water) merged (301fbb8; menu.h row enum + progress.md conflicts
   only); menu unit 473/0. build\exp\measure.ps1 -Tag pg4 (prepare_gate both 450 s + tex_pop_gate, one lock) queued
   (integ holds the lock) -> build\exp\measure_pg4.txt.
   pg4 never got the lock (2.5 h: integ / mips / fastload / chars kept re-taking it): stopped.
3. Merged tree (301fbb8): run_tests 16/16; units all pass but shot (environmental, see above); m9_exact S1+S3 -Game
   57/57 identical; gpu_diff_all 28/28; gfx_stress -Cold: first run FAIL "0 changes, 2 runs stopped early" while the PC
   was busy, a single run after it PASS (238 changes, 0 crashes); full rerun in progress.
4. Done: pg5 under the lock (notes/ai-textures.md "Measured": run 2, tex_pop_gate 0 visible swaps); gfx_stress -Cold
   rerun PASS (917 changes); WORLD_S 90 s (census while playing at 165 fps: 113-136 s per level); build dir cleaned.
4. Final notes / progress entry, checkpoint complete, report.

## Findings / traps
- The worktree has no tools/: use `. C:\Users\tanih\Projects\sly2-decomp\scripts\env.ps1` (git, clang).
- Release build: build_game.py --release --out build\rel, ~3.5 min.
