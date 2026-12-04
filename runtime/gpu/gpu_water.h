/* (water) Look = Reimagined: reflections on the game's water (notes/reimagined.md "Water reflections"; shaders/water.hlsl).
 * Included once by gpu_reim.h (before reim_post, which calls reim_water_mask and reim_water): nothing here runs unless the
 * look is Reimagined, so Faithful / Retro never see it.
 *
 *   what is water   the game draws its water surfaces (canals, pools, fountains, the lakes) as translucent layers: pass A
 *                   blended (Cs - Cd) As + Cd with a vertex alpha below its alpha test's reference - every fragment fails
 *                   the test, FB_ONLY: colour blended in, no Z written (runtime/r2/r2_mesh.c R2_MF_WATER, per sub-batch at
 *                   decode). The picture's depth there is what lies under the water. Waterfalls are view-dependent-alpha
 *                   meshes the R2 decoder leaves on the exact path (not reflective here); upright translucent faces (glass,
 *                   falls) are dropped per pixel by the mask's normal test.
 *   mask            the frame's R2 segments' water layers drawn again from the camera (r2_render.c water_mask, r2.hlsl
 *                   R2_WATER), half res, depth = 1 / view depth (GEQUAL: the nearest water surface), every triangle (also
 *                   those the VU clips near the camera)
 *   reflections     water.hlsl: rays mirrored about the (gently rippled) surface marched in the picture's half-res depth
 *                   (24 steps + 4 refinements), a 3 x 3 filter + last frame's result at the same water point, and the full-
 *                   res blend onto the picture before the bloom (reflected lamps glow, the grade treats them as the rest):
 *                   Fresnel x strength, the scene's sky colour where no ray hit (at a lower share)
 *   cost            nothing when the frame draws no water layer (no pass at all)
 *
 * Switches: PS2_REIM_WATER=0 (none), PS2_REIM_X=32768 with PS2_GPU_AB_R8=4096 (A off / B on in one run), tuning
 * PS2_REIM_WATER_K (strength 1.0), _F0 (0.10), _RIPPLE (1.0), _LEN (ray length, 3000 units), _HIST (0.85), _SKY (0.6: the
 * fallback's share), _MAX (0.8: the largest weight); PS2_REIM_WATER_DBG=1 (the mask in magenta) / 2 (the reflection alone) /
 * 3 (confidence, weight). Log (PS2_REIM_LOG=1): a "reim-water" line every 600 post passes. GPU profile: "reim-water". */

static struct {
    int env, on, dbg, ab;
    float k, f0, ripple, len, hist, sky, wmax;
    ID3D11Texture2D* m;                  /* the mask (R32: DSV D32_FLOAT, SRV R32_FLOAT) */
    ID3D11DepthStencilView* m_dsv;
    ID3D11ShaderResourceView* m_srv;
    int mw, mh;
    ID3D11Texture2D* t[3];               /* half res RGBA16F: 0 this frame's rays, 1 / 2 the filtered result (ping-pong) */
    ID3D11RenderTargetView* rtv[3];
    ID3D11ShaderResourceView* srv[3];
    int tw, th, cur;
    ID3D11Buffer* cb;
    int drawn;                           /* the mask holds this frame's water (reim_water_mask) */
    float ppv[16], pndc[4]; int have_prev;   /* last frame's world x clip / ndc mapping (its filtered result in t[cur]) */
    float clock;                         /* seconds: 1 / frame rate per post pass (deterministic) */
    uint64_t frames, water_frames, draws;
    uint64_t mir_frames, mir_ents, all_ents;   /* (diagnostics, PS2_REIM_LOG) water frames with mirrored entries */
} WA;
/* the determinant of a 4 x 4 (row-major): its sign against the frame's world x clip tells a mirrored object */
static double wa_det4(const float* m) {
    double a[16];
    for (int i = 0; i < 16; i++) a[i] = m[i];
    double s0 = a[0] * a[5] - a[4] * a[1], s1 = a[0] * a[6] - a[4] * a[2], s2 = a[0] * a[7] - a[4] * a[3];
    double s3 = a[1] * a[6] - a[5] * a[2], s4 = a[1] * a[7] - a[5] * a[3], s5 = a[2] * a[7] - a[6] * a[3];
    double c5 = a[10] * a[15] - a[14] * a[11], c4 = a[9] * a[15] - a[13] * a[11], c3 = a[9] * a[14] - a[13] * a[10];
    double c2 = a[8] * a[15] - a[12] * a[11], c1 = a[8] * a[14] - a[12] * a[10], c0 = a[8] * a[13] - a[12] * a[9];
    return s0 * c5 - s1 * c4 + s2 * c3 + s3 * c2 - s4 * c1 + s5 * c0;
}

static void wa_env(void) {
    if (WA.env) return;
    WA.env = 1;
    const char* e = getenv("PS2_REIM_WATER"); WA.on = !(e && *e == '0');
    e = getenv("PS2_REIM_WATER_DBG"); WA.dbg = e && *e ? atoi(e) : 0;
    e = getenv("PS2_REIM_WATER_AB"); WA.ab = e && *e == '1';
    WA.k = lt_envf("PS2_REIM_WATER_K", 1.0f);
    WA.f0 = lt_envf("PS2_REIM_WATER_F0", 0.10f);
    WA.ripple = lt_envf("PS2_REIM_WATER_RIPPLE", 1.0f);
    WA.len = lt_envf("PS2_REIM_WATER_LEN", 3000.0f);
    WA.hist = lt_envf("PS2_REIM_WATER_HIST", 0.85f);
    WA.sky = lt_envf("PS2_REIM_WATER_SKY", 0.6f);
    WA.wmax = lt_envf("PS2_REIM_WATER_MAX", 0.8f);
}
/* this frame takes reflections (PS2_REIM_X=32768: A off, B on) */
static int wa_active(void) { wa_env(); return WA.on && re_x(32768, 1); }
/* this frame computes them (with PS2_REIM_WATER_AB=1 also in A phases, not shown: the history stays as in play - a fair
 * stability A/B; without it A phases do no water work at all - the cost A/B) */
static int wa_compute(void) { wa_env(); return WA.on && (WA.ab || re_x(32768, 1)); }

static void wa_release(void) {
    GPU_RELEASE(WA.m_dsv); GPU_RELEASE(WA.m_srv); GPU_RELEASE(WA.m);
    WA.mw = WA.mh = 0;
    for (int i = 0; i < 3; i++) { GPU_RELEASE(WA.rtv[i]); GPU_RELEASE(WA.srv[i]); GPU_RELEASE(WA.t[i]); }
    WA.tw = WA.th = 0;
    GPU_RELEASE(WA.cb);
    WA.drawn = 0; WA.have_prev = 0;
}

/* the frame's water layers into the mask (half res hw x hh over the picture; the game-lit mask's mapping, reim_litmask).
 * Called in reim_post with the frame's world (S == &RS). Returns 1 when some water was drawn. */
static int reim_water_mask(const reim_scene* S, const float* rndc, int pw, int ph, int hw, int hh) {
    WA.drawn = 0;
    if (!wa_compute() || !S->nops || !S->pv_ok || S->fd != X.fd || !X.fd || rndc[0] == 0.0f || rndc[2] == 0.0f) return 0;
    if (!WA.m || WA.mw != hw || WA.mh != hh) {
        WA.mw = WA.mh = 0;
        if (!sm_tex2(&WA.m, &WA.m_dsv, &WA.m_srv, hw, hh)) return 0;
        WA.mw = hw; WA.mh = hh;
        WA.have_prev = 0;
    }
    float m32[32];
    memcpy(m32, S->ipv, 64);
    const float* pv = S->pv;
    float* lm = m32 + 16;
    float a = 2.0f / (rndc[0] * (float)pw), b = -2.0f * rndc[1] / (rndc[0] * (float)pw) - 1.0f;
    float c = -2.0f / (rndc[2] * (float)ph), d = 2.0f * rndc[3] / (rndc[2] * (float)ph) + 1.0f;
    for (int i = 0; i < 4; i++) {
        lm[i * 4 + 0] = a * pv[i * 4 + 0] + b * pv[i * 4 + 3];
        lm[i * 4 + 1] = c * pv[i * 4 + 1] + d * pv[i * 4 + 3];
        lm[i * 4 + 2] = i == 3 ? 1.0f : 0.0f;
        lm[i * 4 + 3] = pv[i * 4 + 3];
    }
    int pc = PR.cur;
    prof_mark(PR_REIM_WA);
    unbind_all();
    ID3D11DeviceContext_ClearDepthStencilView(gpu_rt.ctx, WA.m_dsv, D3D11_CLEAR_DEPTH, 0.0f, 0);
    const gpu_front_frame_data* fd = S->fd;
    int n = 0;
    for (int i = 0; i < S->nops; i++) {
        const gpu_fop_r2* o = (const gpu_fop_r2*)(fd->cmd + S->ops[i]);
        r2_exec_in in = { gpu_rt.dev, gpu_rt.ctx, NULL, WA.m_dsv, 1, 1, X.vram_srv, X.swz_srv, X.dat.srv, X.iota,
                          gpu_rt.caps.warp ? 0.49609375f : 0.42f, td_r2, NULL, NULL };
        in.texdec_srv = TD.srv;
        in.mft = 1; in.msaa = M.n; in.sx = M.rsx; in.sy = M.rsy;
        in.shadow = 1; in.shadow_size = hw; in.shadow_h = hh; in.shadow_m = m32;
        in.shadow_sel = 4; in.shadow_pv = S->pv;
        n += r2_render_segment(o, fd->data, fd->data_bytes, &in);
    }
    unbind_all();
    bind_frame_buffers();
    ID3D11Buffer* cbm = M.cb;
    ID3D11DeviceContext_VSSetConstantBuffers(gpu_rt.ctx, 6, 1, &cbm);
    ID3D11DeviceContext_PSSetConstantBuffers(gpu_rt.ctx, 6, 1, &cbm);
    X.mode = 0;
    M.bound = 0;
    prof_mark(pc);
    WA.draws += (uint64_t)n;
    WA.drawn = n > 0;
    if (!WA.drawn) WA.have_prev = 0;
    if (RE.log && WA.drawn) {            /* (diagnostics: mirrored entries - a game reflection by flipped geometry would show here) */
        double dp = wa_det4(S->pv);
        uint32_t mir = 0, all = 0;
        for (int i = 0; i < S->nops; i++) {
            const gpu_fop_r2* o = (const gpu_fop_r2*)(fd->cmd + S->ops[i]);
            if (o->ent_off + (size_t)o->nent * sizeof(gpu_r2_entry) > fd->data_bytes) continue;
            const gpu_r2_entry* ent = (const gpu_r2_entry*)(fd->data + o->ent_off);
            for (uint32_t k = 0; k < o->nent; k++, all++) if (wa_det4(ent[k].m) * dp < 0.0) mir++;
        }
        WA.mir_ents += mir; WA.all_ents += all;
        if (mir) WA.mir_frames++;
    }
    return WA.drawn;
}

static int wa_tex(int w, int h) {
    if (WA.t[0] && WA.tw == w && WA.th == h) return 1;
    for (int i = 0; i < 3; i++) { GPU_RELEASE(WA.rtv[i]); GPU_RELEASE(WA.srv[i]); GPU_RELEASE(WA.t[i]); }
    WA.tw = WA.th = 0;
    WA.have_prev = 0;
    for (int i = 0; i < 3; i++) {
        WA.t[i] = mtex(w, h, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        if (!WA.t[i] || FAILED(ID3D11Device_CreateRenderTargetView(gpu_rt.dev, (ID3D11Resource*)WA.t[i], NULL, &WA.rtv[i])) ||
            FAILED(ID3D11Device_CreateShaderResourceView(gpu_rt.dev, (ID3D11Resource*)WA.t[i], NULL, &WA.srv[i]))) {
            for (int j = 0; j < 3; j++) { GPU_RELEASE(WA.rtv[j]); GPU_RELEASE(WA.srv[j]); GPU_RELEASE(WA.t[j]); }
            return 0;
        }
    }
    WA.tw = w; WA.th = h;
    return 1;
}
static void wa_unbind(void) {
    ID3D11ShaderResourceView* none[3] = { NULL, NULL, NULL };
    ID3D11DeviceContext_PSSetShaderResources(gpu_rt.ctx, 32, 3, none);
    rr_unbind();
}

/* the reflections onto the picture (reim_post, before the bloom: the picture's 3D is complete). cb: reim_post's light_cb
 * (its l_dst / l_src are set here, the later passes set their own); stats: the latest scene statistics (the sky colour). */
static void reim_water(mtarget* c, mtarget* z, const reim_scene* S, float* cb, const float* rndc, int pw, int ph, int hw, int hh,
                       ID3D11ShaderResourceView* stats) {
    wa_env();
    double hz = frame_rate_target_hz ? frame_rate_target_hz() : 60.0;
    WA.clock += (float)(1.0 / (hz > 1.0 ? hz : 60.0));
    if (WA.clock > 3600.0f) WA.clock -= 3600.0f;
    WA.frames++;
    if (!WA.drawn || !wa_compute()) { WA.have_prev = 0; WA.drawn = 0; return; }
    WA.drawn = 0;
    int show = wa_active();
    if (!wa_tex(hw, hh) || !RR.t[RT_PIC] || !c->pic) return;
    if (!WA.cb) {
        D3D11_BUFFER_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.ByteWidth = 14 * 16; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(ID3D11Device_CreateBuffer(gpu_rt.dev, &bd, NULL, &WA.cb))) { WA.cb = NULL; return; }
    }
    int pc = PR.cur;
    prof_mark(PR_REIM_WA);
    WA.water_frames++;
    const float* ip = S->ipv;
    float wc[56];
    memset(wc, 0, sizeof wc);
    if (fabsf(ip[11]) > 1e-20f) { wc[0] = ip[8] / ip[11]; wc[1] = ip[9] / ip[11]; wc[2] = ip[10] / ip[11]; }
    wc[3] = WA.clock;
    memcpy(wc + 4, S->pv, 64);
    int hist = WA.have_prev && WA.hist > 0.0f;
    if (hist) { memcpy(wc + 20, WA.ppv, 64); memcpy(wc + 36, WA.pndc, 16); }
    wc[40] = WA.k; wc[41] = WA.f0; wc[42] = WA.ripple; wc[43] = WA.len;
    wc[44] = hist ? WA.hist : 0.0f; wc[45] = WA.sky; wc[46] = (float)WA.dbg; wc[47] = WA.wmax;
    wc[48] = (float)hw; wc[49] = (float)hh; wc[50] = 1.0f / (float)hw; wc[51] = 1.0f / (float)hh;
    ID3D11DeviceContext_UpdateSubresource(gpu_rt.ctx, (ID3D11Resource*)WA.cb, 0, NULL, wc, 0, 0);
    ID3D11Buffer* wb = WA.cb;
    ID3D11DeviceContext_PSSetConstantBuffers(gpu_rt.ctx, 10, 1, &wb);
    float keep[8];
    memcpy(keep, cb, sizeof keep);       /* (l_dst, l_src) */
    ID3D11BlendState* off = blend_state(BL_OFF, 15);
    /* the picture as it is (the rays read it; the blend writes onto it) */
    ID3D11DeviceContext_CopyResource(gpu_rt.ctx, (ID3D11Resource*)RR.t[RT_PIC], (ID3D11Resource*)c->pic);
    /* rays (half res) */
    cb[0] = (float)hw; cb[1] = (float)hh; cb[2] = 1.0f / (float)hw; cb[3] = 1.0f / (float)hh;
    cb[4] = (float)pw; cb[5] = (float)ph; cb[6] = 1.0f / (float)pw; cb[7] = 1.0f / (float)ph;
    lt_cb(cb, 36);
    lt_srv(14, LT.srv[LT_W]); lt_srv(18, stats); lt_srv(19, RR.srv[RT_PIC]); lt_srv(32, WA.m_srv);
    lt_pass(WA.rtv[0], hw, hh, GPU_SH_ps_reim_wssr, off);
    wa_unbind();
    /* filter + history -> t[nx] */
    int nx = WA.cur == 1 ? 2 : 1;
    lt_srv(32, WA.m_srv); lt_srv(33, WA.srv[0]);
    if (hist) lt_srv(34, WA.srv[WA.cur]);
    lt_pass(WA.rtv[nx], hw, hh, GPU_SH_ps_reim_wtaa, off);
    wa_unbind();
    WA.cur = nx;
    /* onto the picture (RGB) */
    if (show) {
        cb[0] = (float)pw; cb[1] = (float)ph; cb[2] = 1.0f / (float)pw; cb[3] = 1.0f / (float)ph;
        cb[4] = (float)hw; cb[5] = (float)hh; cb[6] = 1.0f / (float)hw; cb[7] = 1.0f / (float)hh;
        lt_cb(cb, 36);
        int ms = z->n > 1 && !z->alias;
        lt_srv(17, z->srv); lt_srv(18, stats); lt_srv(19, RR.srv[RT_PIC]); lt_srv(32, WA.m_srv); lt_srv(34, WA.srv[nx]);
        lt_pass(c->prtv, pw, ph, ms ? GPU_SH_ps_reim_wcomp1 : GPU_SH_ps_reim_wcomp0, blend_state(BL_OFF, 7));
        wa_unbind();
    }
    memcpy(cb, keep, sizeof keep);
    lt_cb(cb, 36);
    memcpy(WA.ppv, S->pv, 64);
    memcpy(WA.pndc, rndc, 16);
    WA.have_prev = 1;
    if (RE.log && WA.water_frames % 600 == 1)
        gpu_log("reim-water: %llu of %llu post passes with water, %.1f water draws a frame, history %s; mirrored entries in %llu of "
                "them (%llu of %llu entries)", (unsigned long long)WA.water_frames, (unsigned long long)WA.frames,
                (double)WA.draws / (double)WA.water_frames, hist ? "on" : "off", (unsigned long long)WA.mir_frames,
                (unsigned long long)WA.mir_ents, (unsigned long long)WA.all_ents);
    prof_mark(pc);
}
