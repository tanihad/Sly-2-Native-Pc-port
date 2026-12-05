// (hdr) The HUD mask of a modern frame (runtime/gpu/gpu_exec_mft.h "HDR", notes/hdr.md): drawn into the rectangles of the
// frame's HUD draws (scissor), after them. x = the picture now (the HUD drawn), s = a copy of those rectangles taken just
// before the first HUD draw. 1 where the HUD changed a pixel (shown at the paper white: never expanded), 0 where it is
// still the game's 3D - unchanged, or uniformly darker (a fade, a dark translucent panel over the scene).
Texture2D<float4> hx : register(t14);   // (t14 / t15: slots the executor binds only for passes like this one, as light.hlsl)
Texture2D<float4> hs : register(t15);

float ps_hdr_mask(float4 pos : SV_Position) : SV_Target {
    int3 p = int3(pos.xy, 0);
    float3 x = hx.Load(p).rgb, s = hs.Load(p).rgb;
    float3 d = abs(x - s);
    if (max(d.r, max(d.g, d.b)) <= 1.5 / 255.0) return 0.0;
    float ss = dot(s, s);
    float k = ss > 1e-4 ? dot(x, s) / ss : 2.0;
    float3 e = abs(x - k * s);
    return k <= 1.02 && max(e.r, max(e.g, e.b)) <= 3.0 / 255.0 ? 0.0 : 1.0;
}
