// (chars) Look = Reimagined: smoother characters (notes/reimagined.md "Smoother characters"). The skinned meshes' patches
// (runtime/r2/r2_render.c: draws of meshes with skinned sub-batches, modern frames, Reimagined pipelines) go through Phong
// tessellation (Boubekeur & Alexa 2008): every vertex carries a smooth normal - the area-weighted face normals averaged over
// every copy of its position in the mesh (runtime/r2/r2_mesh.c r2_mesh_smooth; UV seams and strip copies share it, so the
// surface is watertight) - and a weight 0..1 (0 at open borders and hard creases: those edges stay straight). A point of a
// patch moves toward the tangent planes of its corners: p + sum b_i a_i (pi_i(p) - p), pi_i = the projection on corner i's
// plane. An edge's curve depends on its two corners only, so the shared edge of two patches is the same curve; the EE draws
// the cel outlines along the same curves (r2_outline.c), so they stay on the silhouette.
//
// The corners keep r2_vertex's VU-exact screen positions (Z ties, the untessellated look at factor 1); new points come from
// the entry's world x clip and the frame's screen model in plain floats, plus the corners' (exact - model) offsets blended
// (continuous with the corners). Points on an edge are evaluated with the edge's corners in a fixed order (by position), so
// both patches produce the same bits there (no cracks). Factors per edge from the curve's bulge in target pixels: enough
// segments that the chord error stays under the tolerance; 1 (the patch as it was) where the mesh is flat or the weights 0.
#ifndef R2_MFT
#define R2_MFT 1
#endif
#ifndef R2_ENH
#define R2_ENH 2
#endif
#include "r2.hlsl"

cbuffer r2_tess_cb : register(b4) {
    float4 tq;                           // x: the weight's scale (alpha), y: the largest factor, z: tolerance (target pixels), w: -
    float4 tq2;                          // x: debug (1: every patch at factor 1, 2: the factors as colours), y..w: -
};

struct R2VT {                            // R2V + the smooth normal word (r2_vtx.pad: s8 x, y, z, weight u8)
    float3 pos : POSITION;
    uint wbits : WBITS;
    int2 uv : UV;
    uint cola : COLA;
    uint colb : COLB;
    uint batch : BATCH;
    uint did : DRAWID;
    uint nrm : NRM;
    uint lcol : LCOL;
    uint wts : WTS;
    uint snrm : SNRM;
};

struct R2T {                             // a control point: R2O's fields and the tessellation's own
    float4 pos : CPOS;                   // r2_vertex's position (d3d / 8192, GS Z / 2^20)
    float4 col : COLOR0;
    float fog : FOG;
    float3 stq : TEXCOORD0;
    uint3 mr : MATRULE;
    int3 gv : GV;
    uint4 lx : LITX;
    float4 ln : LNRM;
    float4 lc : LCOLV;
    float3 lv : LVIEW;
    float3 op : OPOS;                    // the object-space position (skinned, plain floats)
    float4 sn : SNRMV;                   // the smooth normal (object space, unit; skinned) and the weight (0: no displacement)
    float3 mp : MPOS;                    // the screen model's position of op: surface pixels x, y, GS Z
    uint4 ex : EXTRA;                    // the entry's fdata offset, the segment record, 1: a skipped / padding vertex,
                                         // 1: outside the VU's guard band
};

// the entry's world x clip and the frame's screen model (gpu_r2_frame: ax, bx, ay, by, az, bz) in plain floats: surface
// pixels x, y (r2_vertex's mapping, R2_MFT) and the GS Z
float3 r2t_model(uint eb, R2Seg sg, float3 p) {
    float4 m0 = asfloat(fdata.Load4(eb)), m1 = asfloat(fdata.Load4(eb + 16u)), m2 = asfloat(fdata.Load4(eb + 32u)),
           m3 = asfloat(fdata.Load4(eb + 48u));
    float4 c = m0 * p.x + m1 * p.y + m2 * p.z + m3;
    float4 fr = asfloat(fdata.Load4(sg.off.x + 32u));
    float2 fz = asfloat(fdata.Load2(sg.off.x + 48u));
    float iw = 1.0 / max(c.w, 1e-6);
    float gx = fr.y + fr.x * (c.x * iw), gy = fr.w + fr.z * (c.y * iw), gz = fz.y + fz.x * (c.z * iw);
    return float3(((gx - sg.map.z) * (1.0 / 16.0) + 0.5) * r2_mft.x, ((gy - sg.map.w) * (1.0 / 16.0) + 0.5) * r2_mft.y, gz);
}

R2T r2t_control(R2V i, uint snrm) {
    R2O o;
    float4 clip, alt;
    r2_vertex(i, o, clip, alt);
    R2T t;
    t.pos = o.pos; t.col = o.col; t.fog = o.fog; t.stq = o.stq; t.mr = o.mr; t.gv = o.gv;
    t.lx = o.lx; t.ln = o.ln; t.lc = o.lc; t.lv = o.lv;
    // the position and the smooth normal in object space (r2_vs_shadow's skinning, plain floats)
    uint db = i.did * 32u;
    uint4 dr = fdata.Load4(db);
    uint so = fdata.Load(db + 28u);
    R2Seg sg = r2_seg(so);
    uint mat = r2_mtab.Load((dr.w & 0xFFFFFu) * 16u) + i.batch * 3u + (dr.y & 3u);
    uint4 lm = r2_mats.Load4(mat * 64u + 44u);
    uint eb = sg.off.y + dr.x * 144u;
    float3 p = i.pos;
    float3 n = float3(r2_sb(snrm, 0u), r2_sb(snrm, 1u), r2_sb(snrm, 2u));
    float a = (float)(snrm >> 24) * (1.0 / 255.0) * tq.x;
    uint xq = fdata.Load(eb + 72u);
    if (lm.x != 0u && xq != 0u && ((lm.x >> 1) & 3u) != 0u) {
        uint xb = (xq - 1u) * 16u;
        float3 P = float3(0.0, 0.0, 0.0), N = float3(0.0, 0.0, 0.0);
        [unroll] for (uint k = 0u; k < 4u; k++) {
            uint bo = ((k < 2u ? lm.y : lm.z) >> (16u * (k & 1u))) & 0xFFFFu;
            uint q = 11u + bo - 0x15u;
            float wk = r2_ub(i.wts, k) * (1.0 / 255.0);
            float3 M0 = r2_xq(xb, q).xyz, M1 = r2_xq(xb, q + 1u).xyz, M2 = r2_xq(xb, q + 2u).xyz;
            P += (M0 * p.x + M1 * p.y + M2 * p.z + r2_xq(xb, q + 3u).xyz) * wk;
            N += (M0 * n.x + M1 * n.y + M2 * n.z) * wk;
        }
        p = P;
        n = N;
    }
    float nn = dot(n, n);
    if (nn < 1e-12 || snrm == 0u) a = 0.0;
    t.op = p;
    t.sn = float4(nn > 1e-12 ? n * rsqrt(nn) : float3(0.0, 0.0, 1.0), a);
    t.mp = r2t_model(eb, sg, p);
    // (entries crossing the VU's guard band: a vertex outside |x|, |y|, |z| <= w - the VU clipper's own fans draw that
    // triangle, r2_gs_clip only the ones inside; the hull stage culls it likewise)
    t.ex = uint4(eb, so, (o.pos.x == 2.0 && o.pos.y == 2.0) ? 1u : 0u, r2_outcode(clip) != 0u ? 1u : 0u);
    return t;
}

R2T r2_vs_tess(R2VT v) {
    R2V i;
    i.pos = v.pos; i.wbits = v.wbits; i.uv = v.uv; i.cola = v.cola; i.colb = v.colb; i.batch = v.batch; i.did = v.did;
    i.nrm = v.nrm; i.lcol = v.lcol; i.wts = v.wts;
    return r2t_control(i, v.snrm);
}

#if R2_PULL
// (the plan's merged draws: r2_vs_pull's vertex records; the smooth normal is the record's last word)
R2T r2_vs_pull_tess(R2Pull pl) {
    uint rid = fdata.Load((pl.did - pl.inst) * 32u + pl.inst * 4u);
    uint db = rid * 32u;
    uint mesh = fdata.Load(db + 12u) & 0xFFFFFu;
    uint2 fc = fdata.Load2(db + 16u);
    uint3 mt = r2_mtab.Load3(mesh * 16u);
    bool pad = pl.vid >= fc.y;
    uint vi = r2_ib.Load((mt.z + fc.x + (pad ? 0u : pl.vid)) * 4u);
    uint vb = (mt.y + vi) * 48u;
    uint4 a = r2_vb.Load4(vb), b = r2_vb.Load4(vb + 16u), c = r2_vb.Load4(vb + 32u);
    R2V i;
    i.pos = asfloat(a.xyz);
    i.wbits = a.w;
    i.uv = int2((int)(b.x << 16) >> 16, (int)b.x >> 16);
    i.cola = b.y; i.colb = b.z; i.batch = b.w;
    i.nrm = c.x; i.lcol = c.y; i.wts = c.z;
    i.did = rid;
    R2T t = r2t_control(i, c.w);
    if (pad) t.ex.z = 1u;
    return t;
}
#endif

// ---- the hull stage: the patch's corners as they are; factors per edge from the curve's bulge -----------------------
struct R2TF {
    float e[3] : SV_TessFactor;          // [0] the edge u = 0 (corners 1, 2), [1] v = 0 (2, 0), [2] w = 0 (0, 1)
    float ins : SV_InsideTessFactor;
};

// the displacement at the middle of edge a-b (symmetric in a, b: the shared edge gets the same factor in both patches)
float r2t_edge(R2T a, R2T b) {
    if (a.sn.w <= 0.0 && b.sn.w <= 0.0) return 1.0;
    precise float3 pm = (a.op + b.op) * 0.5;
    precise float3 d = (a.sn.w * 0.5 * dot(pm - a.op, a.sn.xyz)) * a.sn.xyz + (b.sn.w * 0.5 * dot(pm - b.op, b.sn.xyz)) * b.sn.xyz;
    precise float lo = length(b.op - a.op);
    precise float ls = length(b.mp.xy - a.mp.xy);           // (target pixels)
    precise float bulge = lo > 1e-12 ? length(d) / lo * ls : 0.0;
    return clamp(ceil(sqrt(bulge / tq.z)), 1.0, tq.y);
}

R2TF r2_hs_tess_const(InputPatch<R2T, 3> p) {
    R2TF f;
    if ((p[0].ex.z | p[1].ex.z | p[2].ex.z | p[0].ex.w | p[1].ex.w | p[2].ex.w) != 0u) {   // (a skipped batch, padding or
                                         // a triangle not inside the guard band: none, as before)
        f.e[0] = 0.0; f.e[1] = 0.0; f.e[2] = 0.0; f.ins = 0.0;
        return f;
    }
    if (tq2.x == 1.0) { f.e[0] = 1.0; f.e[1] = 1.0; f.e[2] = 1.0; f.ins = 1.0; return f; }
    f.e[0] = r2t_edge(p[1], p[2]);
    f.e[1] = r2t_edge(p[2], p[0]);
    f.e[2] = r2t_edge(p[0], p[1]);
    f.ins = max(f.e[0], max(f.e[1], f.e[2]));
    return f;
}

[domain("tri")]
[partitioning("integer")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(3)]
[patchconstantfunc("r2_hs_tess_const")]
[maxtessfactor(16.0)]
R2T r2_hs_tess(InputPatch<R2T, 3> p, uint i : SV_OutputControlPointID) { return p[i]; }

// ---- the domain stage ------------------------------------------------------------------------------------------------
float3 r2t_exact(R2T c) { return float3(c.pos.x * 8192.0, -c.pos.y * 8192.0, c.pos.z * 1048576.0); }
bool r2t_before(R2T a, R2T b) {          // a fixed order of two corners (their object positions)
    return a.op.x != b.op.x ? a.op.x < b.op.x : a.op.y != b.op.y ? a.op.y < b.op.y : a.op.z < b.op.z;
}


// the moved point of domain location b (object space: P on the flat patch, Pd moved) and the blended (exact - model) offset
void r2t_point(float3 b, const OutputPatch<R2T, 3> p, out float3 P, out float3 Pd, out float3 E) {
    if (b.x == 0.0 || b.y == 0.0 || b.z == 0.0) {
        // on an edge: its two corners in the fixed order, so the neighbour patch computes the same bits
        R2T A, B;
        float wa, wb;
        if (b.z == 0.0) { A = p[0]; B = p[1]; wa = b.x; wb = b.y; }
        else if (b.x == 0.0) { A = p[1]; B = p[2]; wa = b.y; wb = b.z; }
        else { A = p[2]; B = p[0]; wa = b.z; wb = b.x; }
        if (r2t_before(B, A)) { R2T T = A; A = B; B = T; float tw = wa; wa = wb; wb = tw; }
        precise float3 q = A.op * wa + B.op * wb;
        precise float3 qd = q - ((wa * A.sn.w * dot(q - A.op, A.sn.xyz)) * A.sn.xyz + (wb * B.sn.w * dot(q - B.op, B.sn.xyz)) * B.sn.xyz);
        precise float3 e = (r2t_exact(A) - A.mp) * wa + (r2t_exact(B) - B.mp) * wb;
        P = q; Pd = qd; E = e;
    } else {
        precise float3 q = p[0].op * b.x + p[1].op * b.y + p[2].op * b.z;
        precise float3 qd = q - ((b.x * p[0].sn.w * dot(q - p[0].op, p[0].sn.xyz)) * p[0].sn.xyz +
                                 (b.y * p[1].sn.w * dot(q - p[1].op, p[1].sn.xyz)) * p[1].sn.xyz +
                                 (b.z * p[2].sn.w * dot(q - p[2].op, p[2].sn.xyz)) * p[2].sn.xyz);
        precise float3 e = (r2t_exact(p[0]) - p[0].mp) * b.x + (r2t_exact(p[1]) - p[1].mp) * b.y + (r2t_exact(p[2]) - p[2].mp) * b.z;
        P = q; Pd = qd; E = e;
    }
}

[domain("tri")]
R2O r2_ds_tess(R2TF f, float3 b : SV_DomainLocation, const OutputPatch<R2T, 3> p) {
    R2O o;
    o.col = p[0].col * b.x + p[1].col * b.y + p[2].col * b.z;
    o.fog = p[0].fog * b.x + p[1].fog * b.y + p[2].fog * b.z;
    o.stq = p[0].stq * b.x + p[1].stq * b.y + p[2].stq * b.z;
    o.mr = p[0].mr;
    o.gv = p[0].gv;
    o.lx = p[0].lx;
    o.ln = p[0].ln * b.x + p[1].ln * b.y + p[2].ln * b.z;
    o.lc = p[0].lc * b.x + p[1].lc * b.y + p[2].lc * b.z;
    float3 lv = p[0].lv * b.x + p[1].lv * b.y + p[2].lv * b.z;
    o.lv = lv;
    if (b.x == 1.0 || b.y == 1.0 || b.z == 1.0) {          // a corner: r2_vertex's own position
        o.pos = b.x == 1.0 ? p[0].pos : b.y == 1.0 ? p[1].pos : p[2].pos;
    } else {
        float3 P, Pd, E;
        r2t_point(b, p, P, Pd, E);
        precise float3 s = r2t_model(p[0].ex.x, r2_seg(p[0].ex.y), Pd) + E;
        o.pos = float4(s.x * (1.0 / 8192.0), -s.y * (1.0 / 8192.0), max(s.z, 0.0) * (1.0 / 1048576.0), 1.0);
        o.lv = lv - (Pd - P);            // (the camera vector from the moved point: the rim, highlight and normal map's frame)
    }
    if (tq2.x == 2.0) {                  // (debug: the patch's largest factor as a colour, lighting off)
        float m = max(f.e[0], max(f.e[1], f.e[2]));
        o.col = float4(m >= 4.0 ? 255.0 : 0.0, m >= 2.0 && m < 4.0 ? 255.0 : 0.0, m < 2.0 ? 255.0 : 0.0, o.col.w);
        o.lx.x = 0u;
    }
    if (tq2.x == 3.0) {                  // (debug: the corners' weights: green 1 .. red 0)
        float a = (p[0].sn.w * b.x + p[1].sn.w * b.y + p[2].sn.w * b.z) / max(tq.x, 1e-6);
        o.col = float4(255.0 * (1.0 - a), 255.0 * a, 0.0, o.col.w);
        o.lx.x = 0u;
    }
    return o;
}

#if R2_SHADOW
// (the game-lit mask, gpu_reim.h reim_litmask: the lit entries drawn again from the camera, r2_vs_shadow's mapping) the
// same moved surface, so the characters' smoothed silhouettes are in the mask too
[domain("tri")]
float4 r2_ds_tess_sh(R2TF f, float3 b : SV_DomainLocation, const OutputPatch<R2T, 3> p) : SV_Position {
    float3 P, Pd, E;
    r2t_point(b, p, P, Pd, E);
    uint eb = p[0].ex.x;
    float4 m0 = asfloat(fdata.Load4(eb)), m1 = asfloat(fdata.Load4(eb + 16u)), m2 = asfloat(fdata.Load4(eb + 32u)),
           m3 = asfloat(fdata.Load4(eb + 48u));
    float4 clip = m0 * Pd.x + m1 * Pd.y + m2 * Pd.z + m3;
    float4 h = clip.x * sh_ipv[0] + clip.y * sh_ipv[1] + clip.z * sh_ipv[2] + clip.w * sh_ipv[3];
    float3 wp = h.xyz / h.w;
    return wp.x * sh_lm[0] + wp.y * sh_lm[1] + wp.z * sh_lm[2] + sh_lm[3];
}
#endif