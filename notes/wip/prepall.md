# wip: prepall - "Prepare all levels" in the Options menu

**Goal**: one Options entry that builds every level's Reimagined AI textures ahead of time (no builds while playing),
in the background, resumable, cancellable, with progress + estimates; cache key/format unchanged (x4plus-v3).

**Status**: in progress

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

## Next
1. When the GPU is quiet (other agents had 6-9 game runs, GPU 100 %, 7.4 GB VRAM): prepare_gate -Mode on with a short
   world list for correctness (p3 stalled under contention: re-verify the census completes, lists w3/w12 written).
2. Lock + prepare_gate -Mode both -Seed build\exp\owner_seed (copy of the owner's cache) for frame times.
3. Resume test: kill the parent mid-census, start again -> continues (progress kept).
4. Notes (ai-textures.md "Prepare all levels", settings.md, pc-menu.md), gates, final report.

## Findings / traps
- The worktree has no tools/: use `. C:\Users\tanih\Projects\sly2-decomp\scripts\env.ps1` (git, clang).
- Release build: build_game.py --release --out build\rel, ~3.5 min.
