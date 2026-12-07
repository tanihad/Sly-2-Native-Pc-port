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
  (2 %) take its vector (`ps_taa_dilate`, up to 4 picture pixels): an outline moves with its character.
- **Resolve** (`taa_post`, right after `light_post` at the resolve point - after the Enhanced / Reimagined post pass, before
  the HUD): the current picture sampled where the jitter put the scene (Catmull-Rom at p + jitter), the history
  (RGBA16F, output resolution) reprojected with the motion of the closest render pixel in 3 x 3 (Catmull-Rom), clipped to
  the 3 x 3 neighbourhood (YCoCg, mean +- 1.25 sigma inside min / max), rejected where it left the picture, was behind
  last frame's camera, or where last frame's 1 / w there differs by more than 8 % (disocclusion; 2 x 2 best match).
  Current-frame share 0.1 still, up to 0.25 at 16 px / frame of motion; luma-weighted blend. Then contrast-adaptive
  sharpening of the result onto the picture (RGB only: the picture's alpha byte is the GS's, the HUD's blending reads it).
- **Reimagined / Enhanced passes with their own history** (shadows' shtaa, water's wtaa) and every pass rebuilding positions
  from the depth: their picture -> ndc mapping takes the jitter (`taa_jit_pic`: rndc in reim_post, light_proj's view), so
  rebuilt positions, the masks drawn from the camera (game-lit, water) and their reprojection (pndc stored per frame) stay
  consistent - no double-jitter shimmer. Reimagined's own sharpening (RE.cas, on the jittered input) is off while TAA runs;
  TAA sharpens after its resolve instead (0.6 in Reimagined, 0.35 in Faithful).
- **History reset**: a size change, any grid frame, a game frame with 3D that skipped the resolve (A/B phases, toggling).

## Switches (tests; not in the menu)

`PS2_TAA=0|1`, `PS2_TAA_ALPHA` (0.1), `PS2_TAA_ALPHA_MOVE` (0.25), `PS2_TAA_GAMMA` (1.25), `PS2_TAA_SHARP` (0..1),
`PS2_TAA_JLINES=1`, `PS2_TAA_DILATE=0`, `PS2_TAA_MVALL=1` (motion pass draws every entry), `PS2_TAA_DIS` (0.08),
`PS2_TAA_DIL` (0.02), `PS2_TAA_DBG=1` (motion classes: red moving entry, blue dilated, green camera, grey unknown, black
none) / `2` (history rejected: magenta), `PS2_TAA_LOG=1`. In-run A/B: `PS2_GPU_AB=<frames> PS2_GPU_AB_R8=65536` (A off,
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

(below)

## FSR 2/3, DLSS, XeSS (evaluated, nothing downloaded)

What any of them would get from us: the render-resolution colour before the HUD (the resolve point, as now), the depth
(MS surface -> one sample: ps_taa_prep already picks the front-most), motion vectors in render pixels with the camera's
motion filled in from the depth (ps_taa_prep / ps_taa_dilate's output is exactly that), the jitter (taa_frame_begin), a
reactive mask for particles (their draws are known: GPU_DF_PART) and the HUD drawn after - the same hook as taa_post.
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
