// (tex) Enhanced textures: the compute passes that build enhanced images of decoded textures (runtime/gpu/gpu_tex.h,
// notes/enhanced-textures.md). Source: the decoded texture cache (gs.hlsl texdec: level 0 as 0xAABBGGRR words, CLUT
// applied, alpha the GS byte, 0x80 = 1.0) or an HD-pack image uploaded in the same form. Output: one slice of a square
// RGBA8 Texture2DArray class (the GS bytes, unorm) with its whole mip chain. Work comes in batches: the images of one
// class built in one frame are one job table, every pass is one dispatch over all of them (SV_GroupID.z = the job), so
// a frame's builds cost a few dispatches per mip level instead of a few per image.
//   cs_et_dd     dither resolve of the source (ordered / scattered dither of 4-bit palettes -> its smooth shading)
//   cs_et_up     edge-directed upscale to the slice size S, plus an unsharp mask at the source scale (level 0)
//   cs_et_mip    one mip level from the previous one (cubic RGB, box alpha), alpha histogram
//   cs_et_cov    per level, the alpha scale that keeps the alpha test's coverage of level 0 (alpha-tested images)
//   cs_et_store  the scaled level into the texture
//   cs_et_hash   the content hash of a decoded image (64 bits, order-dependent, deterministic)

cbuffer et_cb : register(b3) {
    uint4 e_b;                           // level, first job of the batch, -, -
    float4 e_p;                          // sharpen, sigma across, sigma along, minimum edge strength
    float4 e_q;                          // flat below this local range (0..255: smoothed), detail above this (sharpened),
                                         // dither resolve strength (0..1), its contrast limit (0..255)
    float4 e_r;                          // share of the unsharp mask kept on resolved dither, -, density resolved from, -
};
ByteAddressBuffer e_src : register(t0);                   // decoded words (texdec) / the uploaded HD image
ByteAddressBuffer e_jobs : register(t1);                  // jobs: 16 words each (et_job below)
RWByteAddressBuffer e_lv : register(u0);                  // scratch: each job's level 0 .. n as words
RWTexture2DArray<unorm float4> e_tex : register(u1);      // the class array, one mip level (the slice is the job's)
RWByteAddressBuffer e_hist : register(u2);                // per job (13 x 256 words): histograms of levels, then scales
RWByteAddressBuffer e_out : register(u3);                 // hashes: 4 words per request
RWByteAddressBuffer e_ddw : register(u4);                 // cs_et_dd: the dither-resolved sources + weights ...
ByteAddressBuffer e_dd : register(t2);                    // ... read by cs_et_up (an SRV: the cached load path)

// a job: source base (words), log2 w, log2 h, flags (1 clamp u, 2 clamp v, 4 as it is: no steering / sharpening),
// S (slice size), slice, scratch base (words), histogram base (words), alpha ref (0: no coverage scaling), levels,
// the dither-resolved source in e_dd (words: w x h texels, then w x h dither weights; ~0u: none, read the source)
static uint j_src, j_lw, j_lh, j_flags, j_S, j_slice, j_lv, j_hist, j_ref, j_nm, j_dd;
void job_load(uint z) {
    uint o = (e_b.y + z) * 64u;
    uint4 a = e_jobs.Load4(o), b = e_jobs.Load4(o + 16u), c = e_jobs.Load4(o + 32u);
    j_src = a.x; j_lw = a.y; j_lh = a.z; j_flags = a.w; j_S = b.x; j_slice = b.y; j_lv = b.z; j_hist = b.w; j_ref = c.x; j_nm = c.y;
    j_dd = c.z;
}
uint lv_off(uint k) { uint s = j_S >> k; return j_lv + (4u * j_S * j_S - 4u * s * s) / 3u; }   // (levels 0 .. k-1 before it)

float4 et_unpack(uint w) { return float4(w & 255u, (w >> 8) & 255u, (w >> 16) & 255u, w >> 24); }
uint et_pack(float4 c) {
    uint4 b = (uint4)clamp(c + 0.5, 0.0, 255.0);
    return b.x | (b.y << 8) | (b.z << 16) | (b.w << 24);
}
// the texel (x, y) of the source with the image's addressing (REPEAT wraps, CLAMP clamps)
uint et_addr(int x, int y, uint W, uint H) {
    x = (j_flags & 1u) ? clamp(x, 0, (int)W - 1) : (x & (int)(W - 1u));
    y = (j_flags & 2u) ? clamp(y, 0, (int)H - 1) : (y & (int)(H - 1u));
    return (uint)y * W + (uint)x;
}
float4 et_fetch_src(int x, int y, uint W, uint H) { return et_unpack(e_src.Load((j_src + et_addr(x, y, W, H)) * 4u)); }
// (the upscale: the dither-resolved source when there is one)
float4 et_fetch(int x, int y, uint W, uint H) {
    uint a = et_addr(x, y, W, H);
    return j_dd != 0xFFFFFFFFu ? et_unpack(e_dd.Load((j_dd + a) * 4u)) : et_unpack(e_src.Load((j_src + a) * 4u));
}
float2 et_dither(int x, int y, uint W, uint H) {     // (resolved share, dither-likeness)
    uint w = e_dd.Load((j_dd + W * H + et_addr(x, y, W, H)) * 4u);
    return float2(w & 0xFFFFu, w >> 16) * (1.0 / 65535.0);
}
float et_cr(float t, uint k) {           // Catmull-Rom weight of tap k (offsets -1, 0, 1, 2) at fraction t
    float t2 = t * t, t3 = t2 * t;
    if (k == 0u) return -0.5 * t3 + t2 - 0.5 * t;
    if (k == 1u) return 1.5 * t3 - 2.5 * t2 + 1.0;
    if (k == 2u) return -1.5 * t3 + 2.0 * t2 + 0.5 * t;
    return 0.5 * t3 - 0.5 * t2;
}

// (8 copies of the histogram, thread i adding into copy i & 7: most texels share one alpha value - 0x80 or 0 - and 64
//  threads adding into one shared counter serialize)
groupshared uint gs_hist[8 * 256];
void hist_begin(uint li) {               // (64 threads: 32 counters each)
    [unroll] for (uint k = 0u; k < 32u; k++) gs_hist[li + 64u * k] = 0u;
    GroupMemoryBarrierWithGroupSync();
}
void hist_add(uint li, uint a) { InterlockedAdd(gs_hist[(li & 7u) * 256u + a], 1u); }
void hist_end(uint li, uint level) {
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint k = 0u; k < 4u; k++) {
        uint b = li + 64u * k, n = 0u;
        [unroll] for (uint c = 0u; c < 8u; c++) n += gs_hist[c * 256u + b];
        if (n != 0u) e_hist.InterlockedAdd((j_hist + level * 256u + b) * 4u, n);
    }
}

// ---- dither resolve: one thread per source texel (before the upscale) -----------------------------------------------------
// Many 4-bit palette textures were quantized with ordered / scattered dithering: smooth shading drawn as a fine mix of two
// close palette entries. The PS2's bilinear filter blurred it; upscaling + sharpening would turn it into dot grain. Per
// texel: the luminance residual against a 3 x 3 binomial (r = L - B3 L) and its sign in the 3 x 3 around it; a texel
// whose residual is coherent with neither pair of opposite neighbours (an isolated dot) or with both diagonals only (a
// checker) is dither-like, one coherent along a direction (a line: grain, grout, strokes) is detail. Where the 5 x 5
// around a texel is mostly dither-like and the local contrast is low, the texel takes a range-limited 3 x 3 binomial
// (the dither's average; real edges above the range keep their side) and the upscale does not sharpen it.
// Output (scratch at j_dd): the resolved texels, then the dither weight d (0..1, float) of each.
// Group 8 x 8 texels, a 16 x 16 tile (apron 4: 2 for the 5 x 5 count, 1 for the signs, 1 for the binomial).
groupshared uint gs_w[256];
groupshared float gs_l[256], gs_r[256];
groupshared uint gs_k[256];
static const float DD_T = 2.0;           // |residual| below this: flat (no sign)
// (-1: a transparent texel - its colour is no part of the image; translucent ones such as glass, alpha ~0x38, count)
float dd_lum(float4 c) { return c.w < 4.0 ? -1.0 : dot(c.rgb, float3(0.299, 0.587, 0.114)); }
int dd_sign(int t) { float v = gs_r[t]; return v > DD_T ? 1 : v < -DD_T ? -1 : 0; }
[numthreads(8, 8, 1)]
void cs_et_dd(uint3 gtid : SV_GroupThreadID, uint li : SV_GroupIndex, uint3 gid : SV_GroupID) {
    job_load(gid.z);
    uint W = 1u << j_lw, H = 1u << j_lh;
    if (j_dd == 0xFFFFFFFFu || gid.x * 8u >= W || gid.y * 8u >= H) return;   // (uniform per group)
    int2 o = int2(gid.xy * 8u) - 4;
    [unroll] for (uint k = 0u; k < 4u; k++) {
        uint t = li + 64u * k;
        uint w = e_src.Load((j_src + et_addr(o.x + (int)(t & 15u), o.y + (int)(t >> 4), W, H)) * 4u);
        gs_w[t] = w;
        gs_l[t] = dd_lum(et_unpack(w));
    }
    GroupMemoryBarrierWithGroupSync();
    // residuals at tile 1..14 (transparent texels and their neighbourhoods: none)
    for (uint t1 = li; t1 < 196u; t1 += 64u) {
        uint t = (t1 / 14u + 1u) * 16u + t1 % 14u + 1u;
        float s = 0.0, wt = 0.0;
        bool cut = gs_l[t] < 0.0;
        [unroll] for (int j = -1; j <= 1; j++)
            [unroll] for (int i = -1; i <= 1; i++) {
                float l = gs_l[(int)t + j * 16 + i], b = (i == 0 ? 2.0 : 1.0) * (j == 0 ? 2.0 : 1.0);
                cut = cut || l < 0.0;
                s += b * l;
            }
        gs_r[t] = cut ? 0.0 : gs_l[t] - s * (1.0 / 16.0);
    }
    GroupMemoryBarrierWithGroupSync();
    // class at tile 2..13: 0 flat, 1 dither-like, 2 line-like
    for (uint t2 = li; t2 < 144u; t2 += 64u) {
        int t = (int)((t2 / 12u + 2u) * 16u + t2 % 12u + 2u);
        int sc = dd_sign(t);
        uint cl = 0u;
        if (sc != 0) {
            bool h = dd_sign(t - 1) == sc && dd_sign(t + 1) == sc, v = dd_sign(t - 16) == sc && dd_sign(t + 16) == sc;
            bool d1 = dd_sign(t - 17) == sc && dd_sign(t + 17) == sc, d2 = dd_sign(t - 15) == sc && dd_sign(t + 15) == sc;
            cl = (!h && !v && !d1 && !d2) || (!h && !v && d1 && d2) ? 1u : 2u;
        }
        gs_k[t] = cl;
    }
    GroupMemoryBarrierWithGroupSync();
    int2 p = int2(gid.xy * 8u + gtid.xy);
    int tc = (int)((gtid.y + 4u) * 16u + gtid.x + 4u);
    float4 c = et_unpack(gs_w[tc]);
    float d = 0.0, dn = 0.0;                 // resolved share; dither-likeness (no sharpening into grain)
    if (gs_l[tc] >= 0.0) {
        float nd = 0.0, nl = 0.0;
        [unroll] for (int j = -2; j <= 2; j++)
            [unroll] for (int i = -2; i <= 2; i++) {
                uint cl = gs_k[tc + j * 16 + i];
                nd += cl == 1u ? 1.0 : 0.0;
                nl += cl == 2u ? 1.0 : 0.0;
            }
        // the distance of a neighbour: its luminance difference, or 2.5 x its hue / saturation difference (a dither mixes
        // two neighbouring shades of one ramp; rust dots on teal planks have another hue and are detail)
        float dmax = 0.0;
        float3 acc = float3(0.0, 0.0, 0.0);
        float ws = 0.0;
        [unroll] for (int j2 = -1; j2 <= 1; j2++)
            [unroll] for (int i2 = -1; i2 <= 1; i2++) {
                int t = tc + j2 * 16 + i2;
                float4 ct = et_unpack(gs_w[t]);
                bool op = gs_l[t] >= 0.0;
                float3 dv = ct.rgb - c.rgb;
                float dl = dot(dv, float3(0.299, 0.587, 0.114));
                float3 dh = abs(dv - dl);
                float dist = max(abs(dl), 2.5 * max(dh.x, max(dh.y, dh.z)));
                if (op) dmax = max(dmax, dist);
                float b = (i2 == 0 ? 2.0 : 1.0) * (j2 == 0 ? 2.0 : 1.0) *
                          (op && dist < e_q.w && abs(ct.w - c.w) < 16.0 ? 1.0 : 0.0) *
                          (t != tc && gs_k[t] == 2u ? 0.25 : 1.0);   // (a line next to the texel: little of it)
                acc += ct.rgb * b;
                ws += b;
            }
        // (an "edge" test - the binomial's gradient against the residuals - was tried and dropped: a steep dithered ramp,
        //  e.g. a glow, passes it too and came back as grain)
        dn = e_q.z * smoothstep(0.45, 0.7, nd / (nd + nl + 1.0)) * smoothstep(1.0, 3.0, nd) *
             (1.0 - smoothstep(e_q.w, e_q.w * 1.5, dmax)) *
             (gs_k[tc] == 2u ? 0.15 : 1.0);  // (a line texel itself - grain, a seam, grout - keeps its value)
        // resolved only where the pattern fills an area (a 2D dither: >= ~5 dither-like texels of 25); a row of dots
        // (stitching, rivets, a dotted streak) is drawn - it stays, just not sharpened into grain (the up pass)
        d = dn * smoothstep(e_r.z, e_r.z + 3.0, nd);
        c.rgb = lerp(c.rgb, acc / ws, d);
    }
    if (p.x < (int)W && p.y < (int)H) {
        uint a = (uint)p.y * W + (uint)p.x;
        e_ddw.Store((j_dd + a) * 4u, et_pack(c));
        e_ddw.Store((j_dd + W * H + a) * 4u, (uint)(saturate(d) * 65535.0 + 0.5) | ((uint)(saturate(dn) * 65535.0 + 0.5) << 16));
    }
}

// ---- the upscale: one thread per output pixel of the S x S slice ---------------------------------------------------------
// Output pixel (X, Y) sits at source position p = (X + 0.5) * size / S - 0.5 (texel centres at integers). Its 4 x 4
// source neighbourhood gives:
//   - transparent texels (alpha < 1/2) the colour of their opaque neighbours (no dark fringes along cut-outs; alpha kept)
//   - the colour structure tensor (Sobel gradients of RGB and alpha at the central 2 x 2, bilinearly weighted): the
//     edge's direction and coherence
//   - two interpolations: Catmull-Rom, clamped to the central 2 x 2's range (no ringing), and a Gaussian kernel steered
//     along the edge (sigma along > sigma across: smooth, anti-aliased edges and lines instead of the source's staircase).
//     Coherent, strong edges take the steered one; texture noise and corners stay Catmull-Rom.
//   - an unsharp mask at the source scale: + sharpen x (result - the neighbourhood's Gaussian), limited to the range of
//     the 3 x 3 texels around the nearest one, RGB only (the painted detail the PS2's bilinear filter smeared, no halos);
//     low-contrast neighbourhoods (a smooth gradient in 4-bit palette steps) are smoothed instead (no ridges)
[numthreads(8, 8, 1)]
void cs_et_up(uint3 id : SV_DispatchThreadID, uint li : SV_GroupIndex, uint3 gid : SV_GroupID) {
    job_load(gid.z);
    uint S = j_S, ref = j_ref;
    if (ref != 0u) hist_begin(li);
    bool ok = id.x < S && id.y < S;
    uint W = 1u << j_lw, H = 1u << j_lh;
    bool as_is = (j_flags & 4u) != 0u;
    float2 p = (float2(id.xy) + 0.5) * float2((float)W, (float)H) / (float)S - 0.5;
    float2 fb = floor(p);
    int2 b = (int2)fb;
    float2 f = p - fb;
    float4 c[16];
    [unroll] for (uint j = 0u; j < 4u; j++)
        [unroll] for (uint i = 0u; i < 4u; i++)
            c[j * 4u + i] = et_fetch(b.x - 1 + (int)i, b.y - 1 + (int)j, W, H);
    // transparent texels: the colour of the opaque ones, weighted by alpha and closeness
    {
        float3 acc = float3(0.0, 0.0, 0.0);
        float wsum = 0.0;
        [unroll] for (uint k = 0u; k < 16u; k++) {
            float2 d = float2((float)(k & 3u) - 1.0, (float)(k >> 2) - 1.0) - f;
            float w = c[k].w * (1.0 / (1.0 + dot(d, d)));
            acc += c[k].rgb * w;
            wsum += w;
        }
        if (wsum > 0.0) {
            float3 avg = acc / wsum;
            [unroll] for (uint k2 = 0u; k2 < 16u; k2++)
                if (c[k2].w < 64.0) c[k2].rgb = lerp(avg, c[k2].rgb, c[k2].w * (1.0 / 64.0));
        }
    }
    // the structure tensor (channels scaled to 0..1, alpha 0x80 = 1)
    float txx = 0.0, tyy = 0.0, txy = 0.0;
    [unroll] for (uint jj = 1u; jj <= 2u; jj++)
        [unroll] for (uint ii = 1u; ii <= 2u; ii++) {
            float4 sc = float4(1.0 / 255.0, 1.0 / 255.0, 1.0 / 255.0, 1.0 / 128.0);
            float4 gx = (c[(jj - 1u) * 4u + ii + 1u] + 2.0 * c[jj * 4u + ii + 1u] + c[(jj + 1u) * 4u + ii + 1u] -
                         c[(jj - 1u) * 4u + ii - 1u] - 2.0 * c[jj * 4u + ii - 1u] - c[(jj + 1u) * 4u + ii - 1u]) * sc * 0.125;
            float4 gy = (c[(jj + 1u) * 4u + ii - 1u] + 2.0 * c[(jj + 1u) * 4u + ii] + c[(jj + 1u) * 4u + ii + 1u] -
                         c[(jj - 1u) * 4u + ii - 1u] - 2.0 * c[(jj - 1u) * 4u + ii] - c[(jj - 1u) * 4u + ii + 1u]) * sc * 0.125;
            float wb = (ii == 1u ? 1.0 - f.x : f.x) * (jj == 1u ? 1.0 - f.y : f.y);
            txx += wb * dot(gx, gx);
            tyy += wb * dot(gy, gy);
            txy += wb * dot(gx, gy);
        }
    float hd = 0.5 * (txx - tyy);
    float rt = sqrt(hd * hd + txy * txy);
    float l1 = 0.5 * (txx + tyy) + rt, l2 = 0.5 * (txx + tyy) - rt;
    float2 gd = abs(txy) > 1e-9 ? normalize(float2(txy, l1 - txx)) : (txx >= tyy ? float2(1.0, 0.0) : float2(0.0, 1.0));
    float2 ed = float2(-gd.y, gd.x);
    float coh = (l1 - l2) / (l1 + l2 + 1e-9);
    float steer = smoothstep(0.25, 0.75, coh) * saturate((sqrt(max(l1, 0.0)) - e_p.w) / max(e_p.w, 1e-4));
    if (as_is) steer = 0.0;
    // Catmull-Rom, steered Gaussian, isotropic Gaussian (the blur of the unsharp mask)
    float4 rc = float4(0.0, 0.0, 0.0, 0.0), rs = rc, rg = rc;
    float ws = 0.0, wg = 0.0;
    float isa = 0.72135 / (e_p.z * e_p.z), isc = 0.72135 / (e_p.y * e_p.y);   // (0.5 log2 e: exp2 below)
    [unroll] for (uint k3 = 0u; k3 < 16u; k3++) {
        uint i3 = k3 & 3u, j3 = k3 >> 2;
        float2 d = float2((float)i3 - 1.0, (float)j3 - 1.0) - f;
        rc += c[k3] * (et_cr(f.x, i3) * et_cr(f.y, j3));
        float da = dot(d, ed), dc = dot(d, gd);
        float w = exp2(-(da * da * isa + dc * dc * isc));
        rs += c[k3] * w;
        ws += w;
        float w2 = exp2(-dot(d, d) * (0.72135 / 0.81));
        rg += c[k3] * w2;
        wg += w2;
    }
    rs /= ws;
    rg /= wg;
    float4 mn = min(min(c[5], c[6]), min(c[9], c[10])), mx = max(max(c[5], c[6]), max(c[9], c[10]));
    rc = clamp(rc, mn, mx);
    float4 r = lerp(rc, rs, steer);
    // (static indices only: the 4 x 4 array stays in registers)
    int2 nb = int2(f.x >= 0.5 ? 2 : 1, f.y >= 0.5 ? 2 : 1);
    float3 lo = r.rgb, hi = r.rgb;
    [unroll] for (int k4 = 0; k4 < 16; k4++) {
        int2 o = int2(k4 & 3, k4 >> 2) - nb;
        if (abs(o.x) <= 1 && abs(o.y) <= 1) { lo = min(lo, c[k4].rgb); hi = max(hi, c[k4].rgb); }
    }
    float rng = dot(hi - lo, float3(0.299, 0.587, 0.114));
    // ... but a thin line or dot (the nearest texel darker or brighter than both neighbours along x or y: grout, seams,
    // painted strokes) is detail, however faint; a palette step is a ramp (the texel between its neighbours)
    float lc = 0.0, ll = 0.0, lr = 0.0, lu = 0.0, ld = 0.0;
    [unroll] for (int k5 = 0; k5 < 16; k5++) {
        int2 o = int2(k5 & 3, k5 >> 2) - nb;
        float lum = dot(c[k5].rgb, float3(0.299, 0.587, 0.114));
        if (o.x == 0 && o.y == 0) lc = lum;
        if (o.x == -1 && o.y == 0) ll = lum;
        if (o.x == 1 && o.y == 0) lr = lum;
        if (o.x == 0 && o.y == -1) lu = lum;
        if (o.x == 0 && o.y == 1) ld = lum;
    }
    // dither (cs_et_dd; x: resolved share, y: dither-likeness): no dot / line exemption (a dither's dots are no strokes),
    // no deband blur (the resolve did it). Resolved: the unsharp mask (x e_r.x, default 1) works on the resolved
    // shading's real structure - cracks, rust, streaks - since the texel-scale pattern is gone. Dither-like but not
    // resolved (a sparse row of dots): no sharpening - the dots stay as soft as the PS2's filter drew them
    float2 dd = float2(0.0, 0.0), dnear = dd;
    if (j_dd != 0xFFFFFFFFu) {
        float2 d00 = et_dither(b.x, b.y, W, H), d10 = et_dither(b.x + 1, b.y, W, H);
        float2 d01 = et_dither(b.x, b.y + 1, W, H), d11 = et_dither(b.x + 1, b.y + 1, W, H);
        dd = lerp(lerp(d00, d10, f.x), lerp(d01, d11, f.x), f.y);
        dnear = nb.y == 1 ? (nb.x == 1 ? d00 : d10) : (nb.x == 1 ? d01 : d11);
    }
    const float ex = 1.5;
    bool thin = (lc < min(ll, lr) - ex) || (lc > max(ll, lr) + ex) || (lc < min(lu, ld) - ex) || (lc > max(lu, ld) + ex);
    // (the nearest texel's own dither-likeness: interpolated, a dithered tile's would spill onto its grout line)
    thin = thin && dnear.y < 0.35;
    float k = as_is || thin ? 1.0 : smoothstep(e_q.x, e_q.y, rng);
    float3 base = lerp(rg.rgb, r.rgb, max(k, dd.y));
    k *= (1.0 - (1.0 - e_r.x) * dd.x) * (1.0 - max(dd.y - dd.x, 0.0));
    r.rgb = clamp(base + ((as_is ? 0.0 : e_p.x) * k) * (r.rgb - rg.rgb), lo, hi);
    uint w = et_pack(r);
    if (ok) {
        e_lv.Store((j_lv + id.y * S + id.x) * 4u, w);
        e_tex[uint3(id.xy, j_slice)] = et_unpack(w) * (1.0 / 255.0);
        if (ref != 0u) hist_add(li, w >> 24);
    }
    if (ref != 0u) hist_end(li, 0u);
}

// ---- mip level e_b.x: the previous level (scratch) -> this one, histogram; without coverage scaling straight into the
// texture. RGB: the cubic (Catmull-Rom) value half-way between the 2 x 2 source texels, from their 4 x 4 neighbourhood,
// clamped to the 2 x 2's range (crisper than a box: distant surfaces keep their detail; no ringing). Alpha: the box
// average (the coverage scaling's basis). Transparent texels' colours were filled from their neighbours at level 0.
[numthreads(8, 8, 1)]
void cs_et_mip(uint3 id : SV_DispatchThreadID, uint li : SV_GroupIndex, uint3 gid : SV_GroupID) {
    job_load(gid.z);
    uint lvl = e_b.x, ss = j_S >> (lvl - 1u), ds = j_S >> lvl, ref = j_ref;
    if (ref != 0u) hist_begin(li);
    bool ok = id.x < ds && id.y < ds && lvl < j_nm;
    [branch] if (ok && (j_flags & 8u) != 0u) {
        // (mips) the 6-tap windowed sinc (Lanczos 3 at the half-way points, 1.5 output texels wide): passes 95 % at half the
        // new Nyquist, ~50 % at it, and stops what lies above it (<= 9 %; the cubic passes 55 % at 3/4 of the source's
        // Nyquist, which comes back as a false pattern that crawls in motion); still clamped to the 2 x 2's range
        static const float sw[6] = { -0.0646646, 0.1314938, 0.4331708, 0.4331708, 0.1314938, -0.0646646 };
        float3 acc = float3(0.0, 0.0, 0.0), lo = float3(255.0, 255.0, 255.0), hi = float3(0.0, 0.0, 0.0);
        float a = 0.0;
        int m = (int)ss - 1;
        uint so = lv_off(lvl - 1u);
        [unroll] for (int j = 0; j < 6; j++) {
            int y = (int)id.y * 2 - 2 + j;
            y = (j_flags & 2u) ? clamp(y, 0, m) : (y & m);
            [unroll] for (int i = 0; i < 6; i++) {
                int x = (int)id.x * 2 - 2 + i;
                x = (j_flags & 1u) ? clamp(x, 0, m) : (x & m);
                float4 t = et_unpack(e_lv.Load((so + (uint)y * ss + (uint)x) * 4u));
                acc += t.rgb * (sw[i] * sw[j]);
                if (i == 2 || i == 3) if (j == 2 || j == 3) { lo = min(lo, t.rgb); hi = max(hi, t.rgb); a += t.w; }
            }
        }
        uint wd = et_pack(float4(clamp(acc, lo, hi), a * 0.25));
        e_lv.Store((lv_off(lvl) + id.y * ds + id.x) * 4u, wd);
        if (ref != 0u) hist_add(li, wd >> 24);
        else e_tex[uint3(id.xy, j_slice)] = et_unpack(wd) * (1.0 / 255.0);
    } else if (ok) {
        static const float cw[4] = { -0.0625, 0.5625, 0.5625, -0.0625 };
        float3 acc = float3(0.0, 0.0, 0.0), lo = float3(255.0, 255.0, 255.0), hi = float3(0.0, 0.0, 0.0);
        float a = 0.0;
        int m = (int)ss - 1;
        uint so = lv_off(lvl - 1u);
        [unroll] for (int j = 0; j < 4; j++) {
            int y = (int)id.y * 2 - 1 + j;
            y = (j_flags & 2u) ? clamp(y, 0, m) : (y & m);
            [unroll] for (int i = 0; i < 4; i++) {
                int x = (int)id.x * 2 - 1 + i;
                x = (j_flags & 1u) ? clamp(x, 0, m) : (x & m);
                float4 t = et_unpack(e_lv.Load((so + (uint)y * ss + (uint)x) * 4u));
                acc += t.rgb * (cw[i] * cw[j]);
                if (i == 1 || i == 2) if (j == 1 || j == 2) { lo = min(lo, t.rgb); hi = max(hi, t.rgb); a += t.w; }
            }
        }
        uint wd = et_pack(float4(clamp(acc, lo, hi), a * 0.25));
        e_lv.Store((lv_off(lvl) + id.y * ds + id.x) * 4u, wd);
        if (ref != 0u) hist_add(li, wd >> 24);
        else e_tex[uint3(id.xy, j_slice)] = et_unpack(wd) * (1.0 / 255.0);
    }
    if (ref != 0u) hist_end(li, lvl);
}

// ---- coverage: for each level l, the alpha t whose share of texels >= t equals level 0's share >= ref; the level's alpha
// is then scaled by ref / t (alpha-tested images keep their thickness in the distance). One group per job ----------------
[numthreads(1, 1, 1)]
void cs_et_cov(uint3 gid : SV_GroupID) {
    job_load(gid.z);
    uint ref = j_ref, nl = j_nm;
    if (ref == 0u) return;
    uint n0 = 0u, c0 = 0u;
    for (uint b = 0u; b < 256u; b++) {
        uint h = e_hist.Load((j_hist + b) * 4u);
        n0 += h;
        if (b >= ref) c0 += h;
    }
    float cov = n0 ? (float)c0 / (float)n0 : 0.0;
    for (uint l = 1u; l < nl; l++) {
        uint nl_ = 0u;
        for (uint b2 = 0u; b2 < 256u; b2++) nl_ += e_hist.Load((j_hist + l * 256u + b2) * 4u);
        float s = 1.0;
        if (nl_ != 0u && cov > 0.0 && cov < 1.0) {
            uint cum = 0u, t = 255u;
            for (int b3 = 255; b3 >= 1; b3--) {
                cum += e_hist.Load((j_hist + l * 256u + (uint)b3) * 4u);
                t = (uint)b3;
                if ((float)cum >= cov * (float)nl_) break;
            }
            s = clamp((float)ref / (float)t, 0.5, 8.0);
        }
        e_hist.Store((j_hist + 12u * 256u + l) * 4u, asuint(s));
    }
}

[numthreads(8, 8, 1)]
void cs_et_store(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID) {
    job_load(gid.z);
    uint lvl = e_b.x, ds = j_S >> lvl;
    if (j_ref == 0u || lvl >= j_nm || id.x >= ds || id.y >= ds) return;
    float4 t = et_unpack(e_lv.Load((lv_off(lvl) + id.y * ds + id.x) * 4u));
    float s = asfloat(e_hist.Load((j_hist + 12u * 256u + lvl) * 4u));
    if (t.w <= 128.0) t.w = min(floor(t.w * s + 0.5), 128.0);
    e_tex[uint3(id.xy, j_slice)] = t * (1.0 / 255.0);
}

// ---- the content hash of a decoded image: 64 threads hash consecutive runs of words (two 32-bit lanes, murmur3 and
// xxhash style), thread 0 folds them in order. The image's size goes into the seed. One group per request (job z: its
// base, log2 w, log2 h); result: 4 words at request z ---------------------------------------------------------------------
groupshared uint2 gs_part[64];
uint rotl(uint x, uint r) { return (x << r) | (x >> (32u - r)); }
uint fmix(uint h) { h ^= h >> 16; h *= 0x85EBCA6Bu; h ^= h >> 13; h *= 0xC2B2AE35u; h ^= h >> 16; return h; }
[numthreads(64, 1, 1)]
void cs_et_hash(uint li : SV_GroupIndex, uint3 gid : SV_GroupID) {
    job_load(gid.z);
    uint n = 1u << (j_lw + j_lh);
    uint a = n * li / 64u, z = n * (li + 1u) / 64u;
    uint h1 = 0x9747B28Cu ^ li, h2 = 0x165667B1u + li;
    for (uint i = a; i < z; i++) {
        uint w = e_src.Load((j_src + i) * 4u);
        uint k = w * 0xCC9E2D51u;
        k = rotl(k, 15u) * 0x1B873593u;
        h1 = rotl(h1 ^ k, 13u) * 5u + 0xE6546B64u;
        h2 = rotl(h2 + w * 0x85EBCA77u, 13u) * 0x9E3779B1u;
    }
    gs_part[li] = uint2(h1, h2);
    GroupMemoryBarrierWithGroupSync();
    if (li == 0u) {
        uint H1 = 0x2545F491u ^ (j_lw << 8) ^ j_lh, H2 = 0x27D4EB2Fu + (j_lw << 4) + j_lh;
        for (uint t = 0u; t < 64u; t++) {
            H1 = rotl(H1 ^ fmix(gs_part[t].x + t), 13u) * 5u + 0xE6546B64u;
            H2 = rotl(H2 + gs_part[t].y * 0xC2B2AE3Du, 17u) * 0x27D4EB2Fu;
        }
        e_out.Store4((e_b.y + gid.z) * 16u, uint4(fmix(H1 ^ n), fmix(H2 + n), j_lw | (j_lh << 8), j_src));
    }
}
