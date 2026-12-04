// (water) Look = Reimagined: reflections on the game's water (runtime/gpu/gpu_water.h, notes/reimagined.md "Water
// reflections"). The water mask (r2.hlsl R2_WATER: the frame's translucent flat layers again from the camera) holds the
// nearest water surface's 1 / view depth at half res; the game draws its water blended without a Z write, so the picture's
// own depth there is what lies under (or in front of) the water.
//   ps_reim_wssr   half res: a ray from the water surface along the view ray mirrored about the surface's normal (flat
//                  water + gentle travelling ripples in world space), marched in the picture against its half-res depth;
//                  the picture's colour where it hits (rgb premultiplied by a confidence that fades towards the picture's
//                  edges and the ray's end), the picture over the sky where the ray leaves into it, nothing otherwise
//   ps_reim_wtaa   half res: a 3 x 3 tent over the water texels, then last frame's result at the same water point
//                  (reprojected), clamped to this frame's neighbourhood range, blended in: no crawl as the camera moves
//   ps_reim_wcomp  full res, onto the picture (RGB; the GS alpha byte kept): where the water is in front of the picture's
//                  own depth, the reflection (the scene's sky colour where no ray hit) mixed in by the Fresnel term - the
//                  game's own water stays underneath
// Only the REIM permutations of this file exist; nothing here runs under Faithful / Retro.
#include "light.hlsl"

cbuffer water_cb : register(b10) {
    float4 w_cam;                        // camera world position, time (seconds, the post passes' own clock)
    float4 w_pv0, w_pv1, w_pv2, w_pv3;   // world x clip (rows): a world point's clip position (ndc = xy / w, w = view depth)
    float4 w_ppv0, w_ppv1, w_ppv2, w_ppv3;   // last frame's world x clip (the history)
    float4 w_pndc;                       // last frame's ndc of a picture pixel (as r_ndc)
    float4 w_par;                        // strength, F0, ripple slope scale, ray length (world units)
    float4 w_par2;                       // history weight (0: none), the fallback's share, debug view, largest weight
    float4 w_half;                       // half-res size w, h, 1 / w, 1 / h
};
Texture2D<float> w_mask : register(t32);     // half res: the nearest water surface's 1 / view depth (0: none)
Texture2D<float4> w_ref : register(t33);     // half res: this frame's reflection (rgb x confidence, confidence)
Texture2D<float4> w_hist : register(t34);    // half res: the filtered reflection (last frame's in wtaa, this frame's in wcomp)

float4 w_proj(float3 X) { return X.x * w_pv0 + X.y * w_pv1 + X.z * w_pv2 + w_pv3; }
float2 w_pixel(float4 c) { return float2((c.x / c.w - r_ndc.y) / r_ndc.x, (c.y / c.w - r_ndc.w) / r_ndc.z); }
float w_maskload(int2 q) { return w_mask.Load(int3(clamp(q, int2(0, 0), int2(w_half.xy) - 1), 0)); }

// the slope (dh/dx, dh/dy) of gentle travelling ripples in world space (units: Sly is ~190 tall): three long waves
float2 w_ripple(float2 xy, float t) {
    const float2 d0 = float2(0.8, 0.6), d1 = float2(-0.5, 0.866), d2 = float2(0.242, -0.970);
    const float k0 = 6.2832 / 230.0, k1 = 6.2832 / 131.0, k2 = 6.2832 / 83.0;
    float2 g = d0 * (k0 * 1.2 * cos(dot(d0, xy) * k0 + t * 1.10));
    g += d1 * (k1 * 0.7 * cos(dot(d1, xy) * k1 + t * 1.55));
    g += d2 * (k2 * 0.4 * cos(dot(d2, xy) * k2 - t * 2.05));
    return g;
}

// ---- the rays (half res) ---------------------------------------------------------------------------------------------
float4 ps_reim_wssr(float4 pos : SV_Position) : SV_Target {
    int2 q = int2(pos.xy);
    float id = w_mask.Load(int3(q, 0));
    if (id <= 0.0) return 0.0;
    float ww = 1.0 / id;
    if (ww > l_wload(q) * 1.03 + 4.0) return 0.0;       // (something in front of the water at this texel)
    float2 p = pos.xy * l_map.zw;                        // picture position of the texel centre
    float3 P = r_world(p, ww);
    if (w_cam.z <= P.z + 1.0) return 0.0;               // (the camera at or under the surface)
    float3 V = normalize(P - w_cam.xyz);
    float2 sl = w_ripple(P.xy, w_cam.w) * (w_par.z * saturate(1.5 - ww / 4000.0));   // (flat far away: no aliasing)
    float3 Rd = reflect(V, normalize(float3(-sl, 1.0)));
    Rd.z = max(Rd.z, 0.02);
    Rd = normalize(Rd);
    float4 c0 = w_proj(P), c1 = w_proj(P + Rd * w_par.w);
    float len = w_par.w;                                 // (the ray's length in world units)
    if (c1.w < 20.0) {                                   // (stays in front of the camera)
        float s = (c0.w - 20.0) / max(c0.w - c1.w, 1e-3);
        c1 = lerp(c0, c1, s);
        len *= s;
    }
    const uint NS = 24u;
    float t0 = 0.0, th = -1.0, w0 = c0.w;
    float2 lastp = p;
    bool sky = false;
    [loop] for (uint i = 1u; i <= NS; i++) {
        float t = (float)i / (float)NS;
        t *= t;                                          // (denser near the surface: the picture moves fastest there)
        float4 c = lerp(c0, c1, t);
        float2 pp = w_pixel(c);
        if (any(pp < 0.0) || any(pp > l_dst.xy * l_map.zw)) break;
        float sd = l_wload(int2(pp / l_map.zw));
        lastp = pp;
        sky = sd >= l_z.z * 0.5;
        float dz = c.w - sd;                             // > 0: the ray is behind what the picture shows there
        // (a hit within 80 units of the surface is the water's own surface effects - splashes, foam, ripples drawn on it -
        // not a reflection: their fast animation would blink twice as bright)
        if (dz > 0.0 && dz < max(max(60.0, sd * 0.05), abs(c.w - w0) * 1.5) && t * len > 80.0) { th = t; break; }
        t0 = t;
        w0 = c.w;
    }
    float conf = 0.0;
    float2 hp = lastp;
    if (th > 0.0) {
        float lo = t0, hi = th;                          // (the crossing, refined)
        [unroll] for (uint k = 0u; k < 4u; k++) {
            float mid = 0.5 * (lo + hi);
            float4 c = lerp(c0, c1, mid);
            float2 pp = w_pixel(c);
            if (c.w > l_wload(int2(pp / l_map.zw))) hi = mid; else lo = mid;
        }
        hp = w_pixel(lerp(c0, c1, hi));
        conf = saturate((1.0 - hi) / 0.35);              // (fades towards the ray's end)
    } else if (sky) conf = 0.85;                          // (the ray left into the sky: the sky over there)
    float2 uv = hp * l_dir.zw;
    float2 e = min(uv, 1.0 - uv);
    conf *= saturate(min(e.x, e.y) / 0.08);              // (fades towards the picture's edges)
    if (conf <= 0.0) return 0.0;
    float3 col = r_pic.SampleLevel(l_lin, uv, 0.0).rgb;
    return float4(col * conf, conf);
}

// ---- spatial + temporal filter (half res) --------------------------------------------------------------------------
float4 ps_reim_wtaa(float4 pos : SV_Position) : SV_Target {
    int2 q = int2(pos.xy);
    float id = w_mask.Load(int3(q, 0));
    if (id <= 0.0) return 0.0;
    float4 s = 0.0, mn = 1e9, mx = -1e9;
    float ws = 0.0;
    [unroll] for (int j = -1; j <= 1; j++)
        [unroll] for (int i = -1; i <= 1; i++) {
            int2 qq = clamp(q + int2(i, j), int2(0, 0), int2(w_half.xy) - 1);
            if (w_mask.Load(int3(qq, 0)) <= 0.0) continue;
            float4 v = w_ref.Load(int3(qq, 0));
            float g = (i == 0 ? 2.0 : 1.0) * (j == 0 ? 2.0 : 1.0);
            s += v * g;
            ws += g;
            mn = min(mn, v);
            mx = max(mx, v);
        }
    float4 f = s / max(ws, 1e-3);
    if (w_par2.x > 0.0) {                                // last frame's result at the same point of the water surface
        float3 P = r_world(pos.xy * l_map.zw, 1.0 / id);
        float4 pc = P.x * w_ppv0 + P.y * w_ppv1 + P.z * w_ppv2 + w_ppv3;
        if (pc.w > 20.0) {
            float2 pp = float2((pc.x / pc.w - w_pndc.y) / w_pndc.x, (pc.y / pc.w - w_pndc.w) / w_pndc.z);
            float2 huv = pp / l_map.zw * w_half.zw;
            if (all(huv > 0.0) && all(huv < 1.0)) {
                float4 h = w_hist.SampleLevel(l_lin, huv, 0.0);
                float4 ex = 0.03 + 0.25 * (mx - mn);    // (a little beyond the range: a one-frame spike - a splash, a spark
                h = clamp(h, mn - ex, mx + ex);         //  reflected - comes through damped, not whole)
                f = lerp(f, h, w_par2.x);
            }
        }
    }
    return f;
}

// ---- onto the picture (full res) ------------------------------------------------------------------------------------
float4 ps_reim_wcomp(float4 pos : SV_Position) : SV_Target {
    float2 p = pos.xy;
    // the water surface's 1 / view depth here: the half-res mask bilinear where its four texels hold water (1 / view depth of
    // a plane is affine on the screen), else the nearest water texel's
    float2 t = p / l_map.zw - 0.5, f0 = floor(t), f = t - f0;
    int2 b = int2(f0);
    float m00 = w_maskload(b), m10 = w_maskload(b + int2(1, 0)), m01 = w_maskload(b + int2(0, 1)), m11 = w_maskload(b + int2(1, 1));
    float id = min(min(m00, m10), min(m01, m11)) > 0.0 ? lerp(lerp(m00, m10, f.x), lerp(m01, m11, f.x), f.y)
                                                       : max(max(m00, m10), max(m01, m11));
    if (id <= 0.0) discard;
    float ww = 1.0 / id;
    float w = l_wof(l_depth_at(p));                      // the picture's own depth (under the water, or something in front)
    if (ww > w * 1.02 + 4.0) discard;
    float3 P = r_world(p, ww);
    if (w_cam.z <= P.z + 1.0) discard;
    float3 V = normalize(P - w_cam.xyz);
    float cs = saturate(-V.z);                           // (the flat surface's normal: up)
    float F = w_par.y + (1.0 - w_par.y) * pow(1.0 - cs, 5.0);
    float4 r = w_hist.SampleLevel(l_lin, (p / l_map.zw) * w_half.zw, 0.0);
    float conf = saturate(r.a);
    float3 ssr = r.rgb / max(r.a, 1e-3);
    float3 sky = r_stats.Load(int3(1, 0, 0)).rgb;       // (the scene's sky colour, smoothed: where no ray hit)
    float3 refl = lerp(sky, ssr, conf);
    float rl = max(max(refl.r, refl.g), refl.b);         // (bright reflected spots compressed: the game's splashes and sparks
    refl *= rl > 0.6 ? (0.6 + (rl - 0.6) * 0.35) / rl : 1.0;   //  animate fast - their reflection must not double the blink)
    float k = min(saturate(F * w_par.x) * lerp(w_par2.y, 1.0, conf), w_par2.w);
    float4 pic = r_pic.Load(int3(int2(p), 0));
    float3 c = lerp(pic.rgb, refl, k);
    if (w_par2.z == 1.0) c = lerp(pic.rgb, float3(1.0, 0.0, 1.0), 0.5);   // (PS2_REIM_WATER_DBG=1: the mask)
    else if (w_par2.z == 2.0) c = refl;                                    // (2: the reflection alone)
    else if (w_par2.z == 3.0) c = float3(1.0 - conf, conf, k);             // (3: confidence green, weight blue)
    return float4(c, pic.a);
}
