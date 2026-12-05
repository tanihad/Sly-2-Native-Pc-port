// Picture compose and present passes (runtime/gpu/gpu_present.c).

Texture2D<float4> src : register(t0);
SamplerState smp : register(s0);

cbuffer present_cb : register(b0) {
    float2 uv_scale;                     // picture size / texture size
    float2 uv_max;                       // last texel centre, so bilinear never reads past the picture
};

struct V {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

// one triangle covering the viewport, no vertex buffer
V vs_fullscreen(uint id : SV_VertexID) {
    V o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.pos = float4(t.x * 2.0 - 1.0, 1.0 - t.y * 2.0, 0.0, 1.0);
    o.uv = t;
    return o;
}

// M0 compose: the software picture holds BGRX bytes (uploaded as R8G8B8A8): swap to RGBA, 1:1
float4 ps_compose(V i) : SV_Target {
    float4 c = src.Load(int3(i.pos.xy, 0));
    return float4(c.b, c.g, c.r, 1.0);
}

// present: bilinear scale of the picture into the letterboxed viewport
float4 ps_present(V i) : SV_Target {
    float2 uv = min(i.uv * uv_scale, uv_max);
    return float4(src.SampleLevel(smp, uv, 0).rgb, 1.0);
}

// (M7, notes/d3d11-renderer.md 8.1) separable resample of the picture into the viewport, one axis per pass:
// horizontal (picture -> intermediate lw x picture rows), then vertical (intermediate -> viewport). Output
// pixel d (centre d + 0.5) samples source position c = (d + 0.5) * ratio - shift in texel units (texel k is
// centred on k + 0.5); shift removes the sample-grid offset of scaled pictures. Filters: 0 point, 1 box
// (area of the footprint), 2 Lanczos-2, 3 Catmull-Rom, 4 linear; shrinking widens the kernel by the ratio
// (supersampling: the sharp downscale). Edge texels repeat. Values are gamma-space RGB, as the PS2's.
cbuffer resample_cb : register(b1) {
    float src_n;                         // source texels along the axis
    float dst_n;                         // destination pixels along the axis
    float shift;                         // sample-grid shift (texels)
    float ratio;                         // src_n / dst_n
    uint mode, axis, other_n, rpad0;     // filter; 0 columns / 1 rows; source size along the other axis
    float2 origin;                       // viewport origin of the destination (pixels)
    float2 rpad1;
};

static const float PI = 3.14159265358979;

#ifdef HDR
// (hdr) HDR output (runtime/gpu/gpu_hdr.h, notes/hdr.md). The HDR passes carry "extended gamma" values g = L^(1/2.2),
// L = linear light relative to the paper white (the SDR white, 1.0): every value the expansion leaves alone is exactly the
// SDR picture's, so the resample filters behave as in SDR; highlights of the game's 3D go above 1. Permutations:
// HDR=1 the horizontal pass (each tap of the picture expanded unless the HUD mask says the HUD / menus drew it),
// HDR=2 the vertical pass encoding for the swap chain, HDR=3 the vertical pass into the overlay's composite (encoded after
// the Options menu / frame counter is drawn over it: ps_hdr_encode).
Texture2D<float> hmask : register(t1);   // (HDR=1) 1: the HUD / menus drew the pixel (paper white), 0: the game's 3D
cbuffer hdr_cb : register(b2) {
    float h_scale;                       // output units per paper white: scRGB paper / 80, HDR10 paper / 10000
    float h_gmax;                        // peak / paper - 1: the extra light of a full highlight
    float h_knee;                        // where the expansion starts (the measure, linear)
    float h_pow;                         // its curve
    float h_satw;                        // the brightest channel's share of the measure (the rest: luminance)
    uint h_flags;                        // 1 extended values (a mask bound / expanded input), 2 HDR10 (else scRGB),
                                         // 4 sRGB transfer (else gamma 2.2), 8 show the classification (debugging)
    float2 h_pad;                        // x: the knee as a picture (transfer-encoded) value

};
float3 h_lin(float3 g) {
    g = max(g, 0.0);
    if (h_flags & 4u) return g <= 0.04045 ? g / 12.92 : pow((g + 0.055) / 1.055, 2.4);
    return pow(g, 2.2);
}
float3 h_gam(float3 l) {
    l = max(l, 0.0);
    if (h_flags & 4u) return l <= 0.0031308 ? l * 12.92 : 1.055 * pow(l, 1.0 / 2.4) - 0.055;
    return pow(l, 1.0 / 2.2);
}
// a picture value of the game's 3D: highlights expanded towards the peak (hue kept), the rest exactly as in SDR
float3 h_expand(float3 f, float hud) {
    float3 r = f;
    float gain = 1.0;
    [branch] if (hud <= 0.5 && max(f.r, max(f.g, f.b)) > h_pad.x) {   // (h_pad.x: the knee as a picture value - the measure
        float3 l = h_lin(f);                                          //  never exceeds the brightest channel: most pixels stop here)
        float y = dot(l, float3(0.2126, 0.7152, 0.0722));
        float m = lerp(y, max(l.r, max(l.g, l.b)), h_satw);
        float t = saturate((m - h_knee) / max(1.0 - h_knee, 1e-3));
        gain = 1.0 + h_gmax * pow(t, h_pow);
        if (gain > 1.0001) r = h_gam(l * gain);
    }
    if (h_flags & 8u) r *= hud > 0.5 ? float3(1.0, 0.55, 1.0) : gain > 1.0001 ? float3(0.6, 1.0, 0.6) : float3(1.0, 1.0, 1.0);   // (debugging: HUD magenta, expanded green)
    return r;
}
float3 h_encode(float3 g) {
    float3 l = h_lin(g);                 // (paper white = 1)
    if (h_flags & 2u) {                  // HDR10: BT.709 -> BT.2020 primaries, nits / 10000, SMPTE ST 2084 (PQ)
        l = mul(float3x3(0.627404, 0.329283, 0.043313, 0.069097, 0.919540, 0.011362, 0.016391, 0.088013, 0.895595), l);
        float3 y = saturate(l * h_scale);
        float3 p = pow(y, 0.1593017578125);
        return pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), 78.84375);
    }
    return l * h_scale;                  // scRGB: linear BT.709, 1.0 = 80 nits
}
float4 r_out(float3 v) {
    v = (h_flags & 1u) ? max(v, 0.0) : saturate(v);
#if HDR == 2
    return float4(h_encode(v), 1.0);
#else
    return float4(v, 1.0);
#endif
}
// the Options menu's composite (extended gamma, the overlay drawn over it) -> the swap chain
float4 ps_hdr_encode(V i) : SV_Target {
    return float4(h_encode(max(src.Load(int3(i.pos.xy, 0)).rgb, 0.0)), 1.0);
}
#endif

float sinc(float x) { return abs(x) < 1e-4 ? 1.0 : sin(PI * x) / (PI * x); }

float kern(float x) {                    // x in kernel units
    float a = abs(x);
    if (mode == 2u) return a < 2.0 ? sinc(x) * sinc(x * 0.5) : 0.0;
    if (mode == 3u) {                    // Catmull-Rom (B = 0, C = 0.5)
        if (a < 1.0) return 1.5 * a * a * a - 2.5 * a * a + 1.0;
        if (a < 2.0) return -0.5 * a * a * a + 2.5 * a * a - 4.0 * a + 2.0;
        return 0.0;
    }
    return max(1.0 - a, 0.0);            // linear
}

float3 tap(int k, int o) {
    k = clamp(k, 0, (int)src_n - 1);
#if defined(HDR) && HDR == 1
    float3 f = src.Load(int3(k, o, 0)).rgb;  // (hdr: the horizontal pass, axis 0)
    return (h_flags & 1u) ? h_expand(f, hmask.Load(int3(k, o, 0))) : f;
#else
    return axis == 0u ? src.Load(int3(k, o, 0)).rgb : src.Load(int3(o, k, 0)).rgb;
#endif
}

float4 ps_resample(V i) : SV_Target {
    float2 p = i.pos.xy - origin;
    float d = axis == 0u ? p.x : p.y;    // (pixel centre: d = index + 0.5)
    int o = (int)(axis == 0u ? p.y : p.x);
    float c = d * ratio - shift;
    float3 acc = 0.0;
    float wsum = 0.0;
#ifdef HDR
    if (mode == 0u) return r_out(tap((int)floor(c), o));
#else
    if (mode == 0u) return float4(tap((int)floor(c), o), 1.0);
#endif
    if (mode == 1u) {                    // box: the footprint [c - ratio / 2, c + ratio / 2) by overlap
        float h = max(ratio, 1e-3) * 0.5, a0 = c - h, a1 = c + h;
        int k0 = (int)floor(a0), k1 = (int)ceil(a1);
        [loop] for (int k = k0; k < k1 && k < k0 + 64; k++) {
            float w = min((float)k + 1.0, a1) - max((float)k, a0);
            if (w <= 0.0) continue;
            acc += w * tap(k, o);
            wsum += w;
        }
    } else {
        float s = max(ratio, 1.0);       // kernel scale: wider when shrinking
        float r = (mode == 4u ? 1.0 : 2.0) * s;
        int k0 = (int)floor(c - r - 0.5), k1 = (int)ceil(c + r - 0.5);
        [loop] for (int k = k0; k <= k1 && k <= k0 + 128; k++) {
            float w = kern(((float)k + 0.5 - c) / s);
            if (w == 0.0) continue;
            acc += w * tap(k, o);
            wsum += w;
        }
    }
    float3 v = wsum != 0.0 ? acc / wsum : tap((int)floor(c), o);
#ifdef HDR
    return r_out(v);
#else
    return float4(saturate(v), 1.0);
#endif
}
