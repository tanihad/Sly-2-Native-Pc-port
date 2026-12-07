// (upscale) Temporal anti-aliasing of modern frames and temporal upscaling (gpu_taa.h, notes/taa.md): at the resolve point,
// after the Enhanced / Reimagined post pass and before the HUD. Four full-screen passes:
//   ps_taa_prep     (render resolution) the motion of every pixel: the moving entries' vectors (the motion-vector pass,
//                   TAA_NOMV where none drew), else the camera's from the depth (picture position + depth -> ndc -> last
//                   frame's clip through t_r); its 1 / w (disocclusion) and a class
//   ps_taa_tiles    (8 x 8 tiles) where a moving entry is near; the resolve's taa_motion: a pixel of an exact draw (no
//                   vector: outlines, particles) beside a moving entry at the same depth takes that entry's motion
//   ps_taa_resolve  (output resolution) the picture sampled where this frame's jitter put the scene, with the history
//                   reprojected by the motion (Catmull-Rom), clipped to the 3 x 3 neighbourhood's spread in YCoCg (mean
//                   +- gamma sigma, inside its min / max), rejected where it left the picture or the surface behind it was
//                   another one last frame (1 / w); blended with luma weights -> the new history
//   ps_taa_sharpen  contrast-adaptive sharpening of the new history onto the picture (RGB; the alpha byte is the GS's)
#ifndef MS
#define MS 1
#endif

cbuffer taa_cb : register(b11) {
    float4 t_out;                        // picture w, h, 1 / w, 1 / h
    float4 t_ren;                        // render surface w, h, 1 / w, 1 / h
    float4 t_jit;                        // the frame's jitter: render pixels x, y; picture pixels x, y
    float4 t_map;                        // render pixels per picture pixel x, y; picture pixels per render pixel x, y
    float4 t_a;                          // ndc x = s.x * a.x + a.y, ndc y = s.y * a.z + a.w (s: unjittered surface position)
    float4 t_z;                          // ndc z = d * z.x + z.y (d: the surface depth); z.z: the camera is known; z.w samples
    float4 t_r0, t_r1, t_r2, t_r3;       // clip -> last frame's clip (rows; row vectors)
    float4 t_i;                          // (ndc, 1) . t_i = 1 / w
    float4 t_p;                          // the current frame's share (still), its share at 16 px / frame, clip gamma, sharpening
    float4 t_p2;                         // disocclusion tolerance, history valid, debug view, dilation tolerance
    float4 t_p3;                         // the motion vectors were drawn, dilation on, statistics on, current sample: 1 the
                                         // scene where the jitter put it (Catmull-Rom), 0 the pixel as drawn
};
#define NOMV 20000.0                     // (gpu_taa.h TAA_NOMV = 30000: no moving entry drew this sample)

float4 vs_taa(uint vid : SV_VertexID) : SV_Position {   // one triangle over the target
    float2 t = float2((vid << 1) & 2u, vid & 2u);
    return float4(t * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

// ---- motion ---------------------------------------------------------------------------------------------------------
#if MS
Texture2DMS<float2> t_mv : register(t40);
Texture2DMS<float> t_zd : register(t41);
float2 taa_mv(int2 P, uint s) { return t_mv.Load(P, s); }
float taa_z(int2 P, uint s) { return t_zd.Load(P, s); }
#else
Texture2D<float2> t_mv : register(t40);
Texture2D<float> t_zd : register(t41);
float2 taa_mv(int2 P, uint s) { return t_mv.Load(int3(P, 0)); }
float taa_z(int2 P, uint s) { return t_zd.Load(int3(P, 0)); }
#endif

// xy: motion in render pixels (current - previous position), z: 1 / w, w: 1 a moving entry's vector, 0.5 the camera's,
// 0.25 none known (still assumed), 0 no history (behind last frame's camera)
float4 ps_taa_prep(float4 pos : SV_Position) : SV_Target {
    int2 P = int2(pos.xy);
    uint n = (uint)t_z.w;
    float d = taa_z(P, 0u);
    uint bs = 0u;
#if MS
    [loop] for (uint s = 1u; s < n; s++) { float e = taa_z(P, s); if (e > d) { d = e; bs = s; } }   // (the front-most sample)
#endif
    float2 mv = float2(NOMV * 2.0, 0.0);
    if (t_p3.x > 0.5) {
        mv = taa_mv(P, bs);
#if MS
        [loop] for (uint s2 = 0u; s2 < n && mv.x >= NOMV; s2++) mv = taa_mv(P, s2);   // (any sample of a moving entry)
#endif
    }
    float2 su = pos.xy - t_jit.xy;
    float4 c = float4(su.x * t_a.x + t_a.y, su.y * t_a.z + t_a.w, d * t_z.x + t_z.y, 1.0);
    float iw = dot(c, t_i);
    if (mv.x < NOMV) return float4(mv, iw, 1.0);
    if (t_z.z < 0.5) return float4(0.0, 0.0, iw, 0.25);
    float4 q = c.x * t_r0 + c.y * t_r1 + c.z * t_r2 + c.w * t_r3;   // (last frame's clip / this w)
    if (!(q.w > 1e-6)) return float4(0.0, 0.0, iw, 0.0);
    float2 pn = q.xy / q.w;
    float2 ps = float2((pn.x - t_a.y) / t_a.x, (pn.y - t_a.w) / t_a.z);
    return float4(su - ps, iw, 0.5);
}

SamplerState t_lin : register(s0);
Texture2D<float4> t_prep : register(t46);
// (8 x 8 tiles) a moving entry's pixel within 6 pixels of the tile: only there may an exact draw take its motion
float4 ps_taa_tiles(float4 pos : SV_Position) : SV_Target {
    // (2 x 2 texels a gather: 100 gathers for the 20 x 20 texels; outside the surface the clamp repeats the edge)
    float2 T = (floor(pos.xy) * 8.0 - 6.0 + 1.0) * t_ren.zw;
    [loop] for (int y = 0; y < 10; y++) {
        float4 acc = 0.0;
        [unroll] for (int x = 0; x < 10; x++) acc = max(acc, t_prep.GatherAlpha(t_lin, T + float2(x, y) * 2.0 * t_ren.zw));
        if (max(max(acc.x, acc.y), max(acc.z, acc.w)) > 0.75) return float4(1, 1, 1, 1);
    }
    return float4(0, 0, 0, 0);
}
Texture2D<float4> t_tiles : register(t47);
// the motion of render pixel P (t: this frame's prep): an exact draw's pixel (no vector of its own: outlines, particles)
// beside a moving entry at its depth (within t_p2.w) takes that entry's motion - an outline moves with its character;
// only in tiles with a moving entry near (ps_taa_tiles)
float4 taa_motion(Texture2D<float4> t, int2 P) {
    float4 c = t.Load(int3(P, 0));
    if (c.w > 0.75 || t_p3.y < 0.5 || t_p3.x < 0.5) return c;
    if (t_tiles.Load(int3(P >> 3, 0)).x < 0.5) return c;   // (no moving entry near)
    int2 mx = int2(t_ren.xy) - 1;
    static const int2 dirs[8] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1), int2(1, 1), int2(-1, -1), int2(1, -1), int2(-1, 1) };
    float best = t_p2.w;
    float4 bm = c;
    bool found = false;
    int rmax = (int)clamp(ceil(4.0 * t_map.x), 1.0, 6.0);   // (4 picture pixels: the outlines' width at 1440p)
    [loop] for (int r = 1; r <= rmax && !found; r++)
        [unroll] for (int k = 0; k < 8; k++) {
            float4 nb = t.Load(int3(clamp(P + dirs[k] * r, int2(0, 0), mx), 0));
            if (nb.w < 0.75) continue;
            float rel = abs(nb.z - c.z) / max(abs(c.z), 1e-20);
            if (rel < best) { best = rel; bm = nb; found = true; }
        }
    if (found) return float4(bm.xy, c.z, 0.9);
    return c;
}
// ---- resolve --------------------------------------------------------------------------------------------------------
Texture2D<float4> t_pic : register(t42);
Texture2D<float4> t_hist : register(t43);
Texture2D<float4> t_mot : register(t44);
Texture2D<float4> t_motp : register(t45);
// (PS2_TAA_STATS=1) how far the result moved from the current frame (luma): pixels, > 16 / 255, > 32 / 255 - all, and those
// moving with an entry (characters) - read back by gpu_taa.h: the history's trails / smear in numbers
RWByteAddressBuffer t_stat : register(u1);

float3 taa_ycc(float3 c) { return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0.0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25))); }
float3 taa_rgb(float3 y) { return float3(y.x + y.y - y.z, y.x + y.z, y.x - y.y - y.z); }

// Catmull-Rom in five bilinear taps (the corner taps' weights are small and left out)
float3 taa_cr(Texture2D<float4> t, float2 uv) {
    float2 sp = uv * t_out.xy;
    float2 tc = floor(sp - 0.5) + 0.5, f = sp - tc;
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    float2 w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2;
    float2 t12 = (tc + w2 / w12) * t_out.zw, t0 = (tc - 1.0) * t_out.zw, t3 = (tc + 2.0) * t_out.zw;
    float a = w12.x * w0.y, b = w0.x * w12.y, cc = w12.x * w12.y, d = w3.x * w12.y, e = w12.x * w3.y;
    float3 r = t.SampleLevel(t_lin, float2(t12.x, t0.y), 0.0).rgb * a + t.SampleLevel(t_lin, float2(t0.x, t12.y), 0.0).rgb * b +
               t.SampleLevel(t_lin, t12, 0.0).rgb * cc + t.SampleLevel(t_lin, float2(t3.x, t12.y), 0.0).rgb * d +
               t.SampleLevel(t_lin, float2(t12.x, t3.y), 0.0).rgb * e;
    return max(r / (a + b + cc + d + e), 0.0);
}

float3 taa_clip(float3 p, float3 lo, float3 hi) {   // towards the box's centre, onto its surface
    float3 c = 0.5 * (hi + lo), e = 0.5 * (hi - lo) + 1e-5;
    float3 v = p - c, u = abs(v / e);
    float k = max(u.x, max(u.y, u.z));
    return k > 1.0 ? c + v / k : p;
}

float4 ps_taa_resolve(float4 pos : SV_Position) : SV_Target {
    int2 P = int2(pos.xy), mx = int2(t_out.xy) - 1, rmx = int2(t_ren.xy) - 1;
    int2 R = clamp(int2(pos.xy * t_map.xy), int2(0, 0), rmx);
    float4 own = taa_motion(t_mot, R);
    float4 m = own;
    static const int2 cross4[4] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1) };
    [unroll] for (int j = 0; j < 4; j++) {          // (the motion of the closest render pixel around: edges follow the front)
        float4 nb = t_mot.Load(int3(clamp(R + cross4[j], int2(0, 0), rmx), 0));
        if (nb.z > m.z && nb.w > 0.1) m = nb;
    }
    float2 mvp = m.xy * t_map.zw;                   // picture pixels
    float2 q = pos.xy - mvp;                        // where this was last frame
    float3 cur = t_p3.w > 0.5 ? taa_cr(t_pic, (pos.xy + t_jit.zw) * t_out.zw)   // (the scene at this pixel: the jitter undone)
                              : t_pic.Load(int3(P, 0)).rgb;                // (the pixel as drawn: sharper, jittered)
    float3 cy = taa_ycc(cur);
    float3 m1 = 0.0, m2 = 0.0, mn = 1e9, mxc = -1e9;
    [unroll] for (int y = -1; y <= 1; y++)
        [unroll] for (int x = -1; x <= 1; x++) {
            float3 v = taa_ycc(t_pic.Load(int3(clamp(P + int2(x, y), int2(0, 0), mx), 0)).rgb);
            m1 += v; m2 += v * v; mn = min(mn, v); mxc = max(mxc, v);
        }
    m1 *= 1.0 / 9.0; m2 *= 1.0 / 9.0;
    float3 sg = sqrt(max(m2 - m1 * m1, 0.0));
    float3 lo = max(m1 - t_p.z * sg, mn), hi = min(m1 + t_p.z * sg, mxc);
    lo = min(lo, cy); hi = max(hi, cy);
    bool valid = t_p2.y > 0.5 && own.w > 0.1 && m.w > 0.1 && all(q >= 0.0) && all(q <= t_out.xy);
    float dis = 0.0;
    if (valid) {                                    // (disocclusion: last frame's surface there was another one - compared
                                                    //  with the surface whose motion is taken: at an edge the front one's)
        float2 rq = q * t_map.xy - 0.5;
        int2 r0 = int2(floor(rq));
        float bestr = 1e9;
        [unroll] for (int b = 0; b < 4; b++) {
            float4 mp = t_motp.Load(int3(clamp(r0 + int2(b & 1, b >> 1), int2(0, 0), rmx), 0));
            bestr = min(bestr, abs(mp.z - m.z) / max(abs(m.z), 1e-20));   // (the surface the motion is of)
        }
        dis = saturate((bestr - t_p2.x) / t_p2.x);
        if (dis >= 1.0) valid = false;
    }
    float3 o = cy;
    if (valid) {
        float3 h = taa_clip(taa_ycc(taa_cr(t_hist, q * t_out.zw)), lo, hi);
        float a = lerp(t_p.x, t_p.y, saturate(length(mvp) / 16.0));
        a = lerp(a, 1.0, dis);
        float wc = a / (1.0 + cy.x), wh = (1.0 - a) / (1.0 + h.x);
        o = (cy * wc + h * wh) / (wc + wh);
    }
    float3 rgb = saturate(taa_rgb(o));
    if (t_p3.z > 0.5) {
        float dl = abs(o.x - cy.x) * 255.0;
        uint mv = m.w > 0.85 ? 3u : 0u;
        t_stat.InterlockedAdd(0u, 1u);
        if (dl > 16.0) t_stat.InterlockedAdd(4u, 1u);
        if (dl > 32.0) t_stat.InterlockedAdd(8u, 1u);
        if (mv) {
            t_stat.InterlockedAdd(12u, 1u);
            if (dl > 16.0) t_stat.InterlockedAdd(16u, 1u);
            if (dl > 32.0) t_stat.InterlockedAdd(20u, 1u);
        }
    }
    if (t_p2.z > 0.5) {                             // (debug views: PS2_TAA_DBG)
        if (t_p2.z < 1.5) rgb = own.w > 0.95 ? float3(1, 0, 0) : own.w > 0.85 ? float3(0, 0, 1) : own.w > 0.4 ? float3(0, 0.6, 0) : own.w > 0.2 ? float3(0.5, 0.5, 0.5) : float3(0, 0, 0);
        else rgb = lerp(rgb * 0.5, float3(1, 0, 1), valid ? dis : 1.0);
    }
    return float4(rgb, 1.0);
}

// ---- sharpening (contrast-adaptive: strong where the neighbourhood is flat, little at hard edges) ----------------------
float4 ps_taa_sharpen(float4 pos : SV_Position) : SV_Target {
    int2 P = int2(pos.xy), mx = int2(t_out.xy) - 1;
    float3 e = t_hist.Load(int3(P, 0)).rgb;
    if (t_p.w <= 0.0 || t_p2.z > 0.5) return float4(e, 1.0);
    float3 b = t_hist.Load(int3(clamp(P + int2(0, -1), int2(0, 0), mx), 0)).rgb;
    float3 d = t_hist.Load(int3(clamp(P + int2(-1, 0), int2(0, 0), mx), 0)).rgb;
    float3 f = t_hist.Load(int3(clamp(P + int2(1, 0), int2(0, 0), mx), 0)).rgb;
    float3 h = t_hist.Load(int3(clamp(P + int2(0, 1), int2(0, 0), mx), 0)).rgb;
    float3 mn = min(min(min(b, d), min(f, h)), e), mxc = max(max(max(b, d), max(f, h)), e);
    float3 amp = sqrt(saturate(min(mn, 1.0 - mxc) / max(mxc, 1e-5)));
    float3 w = amp * (-1.0 / lerp(8.0, 4.0, saturate(t_p.w)));
    float3 o = (e + (b + d + f + h) * w) / (1.0 + 4.0 * w);
    return float4(saturate(o), 1.0);
}
