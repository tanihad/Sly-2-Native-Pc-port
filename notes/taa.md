# Temporal anti-aliasing and upscaling (branch next/upscale, 2026-12-05)

Options > Graphics > **Temporal anti-aliasing** (`[graphics] taa = off | on`, default off): modern frames (Faithful and
Reimagined looks; Retro draws on the exact grid and has none) blend each frame's jittered 3D with the reprojected earlier
frames - smoother, steadier edges than multisampling alone, on top of the MSAA row (works with MSAA off too). With a
**Resolution scale** below 100 % the same resolve rebuilds the screen's resolution from several frames (temporal
upscaling). Code: runtime/gpu/gpu_taa.h, shaders/taa.hlsl; hooks in gpu_exec_mft.h, mft.hlsl, r2_render.c, gpu_light.h,
gpu_reim.h. Environment `PS2_TAA=0|1` wins over the file (0 = the kill switch: no jitter, no pass, pictures as on main).

## How it works

- **Jitter** (phase A of a modern frame only): a Halton (2, 3) offset per game frame (8 phases at 100 %, 16 / 32 below),
  in render-surface pixels. mft.hlsl's geometry vertex shaders add `m_jit` (mft_cb [24..27]) and the pixel shaders that
  find a fragment's GS position from SV_Position subtract it again (`mft_unjit`): coverage and the GS record's attributes
  move together. R2 moves its REF viewport by it (`r2_exec_in.jx / jy`). Phase B (HUD, 2D, motion blur) and the grid /
  exact path are never jittered. **Outlines are not jittered** (lines and thin lines read `m_jit.zw` = 0; `PS2_TAA_JLINES=1`
  jitters them): they are anti-aliased analytically already and stay crisp and stable.
- **Motion**: the motion-vector pass (R8's, gpu_exec_mft.h mft_mv_pass) is cleared to "none" (30000) and draws only the
  entries that do *not* move with the camera (`taa_skip`: entry prev != entry current x the camera's clip -> last clip):
  characters, moving props (~140 draws a frame instead of ~1100). Everything else gets the camera's motion from its depth
  (`ps_taa_prep`: surface position - jitter + depth -> ndc -> last frame's clip through the camera matrix pair most unlit
  entries share, `taa_camera`). Exact draws with no vector (outlines, particles) beside a moving entry at its depth
  (2 %) take its vector (taa.hlsl `taa_motion` inside the resolve, up to 4 picture pixels, only in 8 x 8 tiles with a moving entry near: `ps_taa_tiles`): an outline moves with its character.
- **Resolve** (`taa_post`, right after `light_post` at the resolve point - after the Enhanced / Reimagined post pass, before
  the HUD): the current picture sampled where the jitter put the scene (Catmull-Rom at p + jitter), the history
  (RGBA16F, output resolution) reprojected with the motion of the closest render pixel in 3 x 3 (Catmull-Rom), clipped to
  the 3 x 3 neighbourhood (YCoCg, mean +- 1.25 sigma inside min / max), rejected where it left the picture, was behind
  last frame's camera, or where last frame's 1 / w there differs by more than 8 % (disocclusion; 2 x 2 best match).
  The current frame is the pixel as drawn (PS2_TAA_DEJIT=1: re-sampled where the jitter put the scene - softer);
  its share 0.12 still, up to 0.35 at 16 px / frame of motion; luma-weighted blend. Then contrast-adaptive sharpening of the result onto the picture (RGB only: the picture's alpha byte is the GS's, the HUD's blending reads it).
- **Reimagined / Enhanced passes with their own history** (shadows' shtaa, water's wtaa) and every pass rebuilding positions
  from the depth: their picture -> ndc mapping takes the jitter (`taa_jit_pic`: rndc in reim_post, light_proj's view), so
  rebuilt positions, the masks drawn from the camera (game-lit, water) and their reprojection (pndc stored per frame) stay
  consistent - no double-jitter shimmer. Reimagined's own sharpening (RE.cas, on the jittered input) is off while TAA runs;
  TAA sharpens after its resolve instead (0.8 in Reimagined, 0.6 in Faithful; at most 0.9).
- **History reset**: a size change, any grid frame, a game frame with 3D that skipped the resolve (A/B phases, toggling).

## Switches (tests; not in the menu)

`PS2_TAA=0|1`, `PS2_TAA_ALPHA` (0.12), `PS2_TAA_ALPHA_MOVE` (0.35), `PS2_TAA_DEJIT=1`, `PS2_TAA_STATS=1`, `PS2_TAA_NOMSAA=1` / `PS2_TAA_SCALE=<%>` (measurements: TAA frames without MSAA / at that render scale), `PS2_TAA_GAMMA` (1.25), `PS2_TAA_SHARP` (0..1),
`PS2_TAA_JLINES=1`, `PS2_TAA_DILATE=0`, `PS2_TAA_MVALL=1` (motion pass draws every entry), `PS2_TAA_DIS` (0.08),
`PS2_TAA_DIL` (0.02), `PS2_TAA_DBG=1` (motion classes: red moving entry, blue dilated, green camera, grey unknown, black
none) / `2` (history rejected: magenta), `PS2_TAA_LOG=1`. In-run A/B: `PS2_GPU_AB=<frames> PS2_GPU_AB_R8=131072` (A off,
B on). Profiling category "taa" (PS2_GPU_PROF).

## Measuring

- scripts\taa_measure.ps1 -Mode ab: the stability gate's orbit / trees paths on the owner's settings, TAA alternating in
  one run (A off, B on; -Phase / -Skip: the history needs ~20 frames to settle after a switch); flicker per motion
  (build\stability_check.exe) at 8 x 8 blocks and at 2 x 2 blocks (edge shimmer), detail = mean |Laplacian|
  (build\taa_detail.exe, scripts\taa_detail.c: softness), and with PS2_TAA_STATS=1 the "taa-stats" counters: how many
  pixels the result differs from the frame itself by > 16 / > 32 luma - all, and on moving characters (trails / smear).
- -Mode cost: no dumps, 165 fps, the in-run A/B's GPU time per picture ("ab-gpu"). PS2_TAA_SCALE=<%> makes the TAA
  phases draw at that render scale (100 % MSAA 2x vs 67 % + TAA in one run), PS2_TAA_NOMSAA=1 without MSAA.
- scripts\taa_compare.c (dumps of separate runs against a 200 % reference) turned out useless: separate runs of the
  "deterministic" path are not pixel-aligned (camera positions differ slightly), so per-pixel errors against another run
  measure the misalignment. Only in-run comparisons count.

## Results

Owner's settings (2560 x 1440, 100 %, MSAA 2x, thin outlines, modern filters, motion blur off, Reimagined, enhanced),
120 fps, RTX 4060 Ti shared with other jobs' games. In-run A/B (A = MSAA 2x alone, B = TAA + MSAA 2x unless noted), phase
60 pictures, the first 30 after a switch left out. Flicker = reversals per 1000 blocks / motion (lower is steadier);
ratio B / A. Detail = mean |Laplacian| (lower is softer).

| path | 8x8 thr 3 | 8x8 thr 12 | 2x2 thr 6 (edge shimmer) | 2x2 thr 16 | detail A -> B |
|---|---|---|---|---|---|
| orbit (Sly runs, camera orbits fast) | 1.03x | 1.11x | 1.03x | 1.04x | 7.58 -> 6.34 (0.84x) |
| trees (walk into the trees' shadows) | 0.88x | 0.91x | 0.80x | 0.81x | 7.13 -> 5.52 (0.77x) |
| orbit, B = 67 % + TAA + MSAA 2x | 1.02x | 1.10x | 0.99x | 1.01x | 7.60 -> 4.60 (0.61x) |

Ghosting (PS2_TAA_STATS, B phases): the result differs from the frame itself by > 32 luma on 0.03-0.07 % of pixels
(orbit 0.07 / 0.20 % in its fastest part), on moving characters' pixels 0.1-1.1 % (> 16: 0.4-4.3 %) - short edges of
the clamp, no visible trails in the pictures checked.

Before the tuning (current frame re-sampled at the jitter, share 0.1, sharpening 0.6): detail halved (7.2 -> 3.3), the
same flicker ratios: too soft. Tuning runs (orbit): no re-sampling + share 0.12 / 0.35 + sharpening 0.8 = detail 0.85x at
the same flicker; gamma 1.0 + sharpening 1.0 diverged (the sharpening's divisor reaches 0 above 0.9: capped).

Cost (in-run A/B, GPU time per picture, 165 fps, orbit; the GPU shared, A ~5.8-8.7 ms):

| B against A (100 % MSAA 2x) | GPU ms A | GPU ms B | B - A |
|---|---|---|---|
| TAA + MSAA 2x | 6.09 | 6.86 | +0.78 (+0.74 earlier in the run) |
| TAA, no MSAA (PS2_TAA_NOMSAA=1) | 8.42 | 9.05 | +0.63 |
| 67 % + TAA + MSAA 2x (PS2_TAA_SCALE=67) | 6.63 | 5.65 | -0.99 (-15 %, ~ +17 % fps GPU-bound) |
| 75 % + TAA + MSAA 2x | 5.88 | 5.29 | -0.60 (-10 %) |

GPU profile (PS2_GPU_PROF=1, the same path, one run each, ~33 000 frames): TAA's own passes ("taa": prep, tiles, resolve,
sharpening) 0.306 ms, the moving entries' motion pass ("mft-mv") 0.009 ms; frame total 4.957 ms (TAA off) -> 5.234 ms
(on): +0.28 ms (+5.6 %). The in-run A/B above (+0.74 ms) ran while other jobs loaded the GPU harder; the profile's
timestamps are the direct cost.

## Verdict and recommendation

- At 100 % on top of MSAA 2x, TAA is **not clearly better** than MSAA 2x alone: steadier edges while walking (-20 % edge
  shimmer on the trees path), none while the camera orbits fast (+3..11 %), and 16-23 % less fine detail (softer), for
  +0.28 ms. For an owner sensitive to softness / smear: **keep MSAA 2x as his preset's default; TAA stays an option**
  (graphics.taa, off by default, not in any preset).
- As an upscaler, 67 % + TAA matches 100 % MSAA 2x on shimmer at -15 % GPU time (75 %: -10 %), but is visibly softer
  (detail 0.61x): good for slower cards (the laptop), a possible Low preset later (owner decision).
- A dedicated upscaler (DLSS below) would beat ours clearly on the upscaling case.

## Gates (code of e437997, main 0003e21 merged)

run_tests 16/16; 28 unit suites (menu 477 checks incl. the TAA row); gpu_diff_all 28/28; m9_exact S1+S3 -Game all
identical; reim_stability_gate warm PASS (orbit 0.961x, trees 1.044x), warm with TAA PASS (0.936x / 1.028x), -Cold PASS
(0.971x / 1.05x), -Cold with TAA PASS (0.995x / 1.0x); gfx_stress_gate -Cold PASS (1871 changes, 0 crashes);
reim_shadow_gate -Runs 3 PASS (world 0.616x, characters 0.664x); with TAA on its ratio check FAILS (characters 0.886x >
0.85) because TAA smooths both of its A/B shadow versions alike (and carries history across its phase switches): the
absolute flicker with TAA is lower than without (world shadow 0.007-0.048 vs 0.055-0.059 per 1000, character light
0.67-1.29 vs 1.16) - not a TAA regression, the gate's ratio is not meaningful with TAA on; r2_sweep ep1 / ep3 /
m2_boardroom x tfo, tfb, mf: Faithful 9/9, Reimagined 9/9 (m2 tfo re-run PASS: its first run got no pictures, NO DATA).
With graphics.taa off nothing is jittered and no TAA pass runs (m_jit = 0, the R2 viewport unchanged): the off path
draws as main.

## FSR 2/3, DLSS, XeSS (evaluated, nothing downloaded)

What any of them would get from us: the render-resolution colour before the HUD (the resolve point, as now), the depth
(MS surface -> one sample: ps_taa_prep already picks the front-most), motion vectors in render pixels with the camera's
motion filled in from the depth (ps_taa_prep / taa_motion's output is exactly that), the jitter (taa_frame_begin), a
reactive mask for particles (their draws are known: GPU_DF_PART) and the HUD drawn after - the same hook as taa_post.
- **Request for the owner (only if he wants the better upscaler; nothing downloaded)**: "NVIDIA DLSS SDK", release
  "DLSS 310.9.16 SDK" (latest on the release page at the time of writing), official source
  https://github.com/NVIDIA/DLSS (Releases; the repository's `include`, `lib` and `doc` folders), licence: the repository's
  LICENSE.txt (NVIDIA's RTX SDK licence) - its redistribution terms for the runtime `nvngx_dlss.dll` must be read before a
  public release. Size: listed with the release's assets (not readable from here); the runtime DLL alone is tens of MB.
  Only the SDK's headers + static NGX loader library + the DLL are needed; the DLL would ship next to sly2.exe.
- **DLSS (NVIDIA DLSS SDK, github.com/NVIDIA/DLSS: Super Resolution / DLAA)**: Direct3D 11 is a supported API of the NGX
  runtime; RTX cards only (the owner's RTX 4060 Ti and his RTX 5070 laptop qualify; other cards keep our TAA). Clearly
  better than our TAA for upscaling (67 % close to native) and as DLAA at 100 %. Licence: the NVIDIA RTX SDKs licence
  shipped with the SDK (redistributing `nvngx_dlss.dll` with an application is its purpose; the owner must read the
  clauses - notices, a free public release - before shipping). Integration: the SDK's NGX headers and static loader lib,
  feature created on the render thread (D3D11 init + DLSS feature), evaluated in taa_post instead of our resolve when
  present, our TAA as the fallback; ~2 agent-days + gates.
- **FSR 2.2 (AMD FidelityFX Super Resolution 2, github.com/GPUOpen-Effects/FidelityFX-FSR2, MIT)**: vendor-neutral, but the
  official back ends are DirectX 12 / Vulkan; Direct3D 11 needs the DX11 back-end patch from AMD's GPUOpen guide "FSR 2 for
  Unity URP (DX11)" (`0001-fsr-2.2-dx11-backend.patch` on v2.2.1). FSR 3.x (FidelityFX SDK) is DX12 / Vulkan only. Better
  than ours for upscaling, about equal at 100 %; particle ghosting without a good reactive mask.
- **XeSS (Intel)**: its DX11 path runs on Intel Arc only - nothing for the owner.
