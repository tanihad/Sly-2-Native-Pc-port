/* (upscale) Temporal anti-aliasing of modern frames, and with a render scale below 100 % temporal upscaling
 * (notes/taa.md; shaders/taa.hlsl). Included once by gpu_exec_mft.h after gpu_light.h: it runs on the modern frame's
 * surfaces only, so Reference, the integer grid and every exact-path test never see it; off (the default) nothing here
 * runs and nothing is jittered (the pictures are the same as without this file).
 *
 *   jitter   every game frame's 3D (phase A) moves by a sub-pixel offset of a Halton (2, 3) sequence (mft.hlsl m_jit in the
 *            vertex shaders - the fragments find their GS position at the jittered place again -, R2 through its REF
 *            viewport). The HUD (phase B) and the outlines (unless PS2_TAA_JLINES=1) are not jittered.
 *   motion   the motion-vector pass draws only the entries that move against the world (characters, props, the camera's
 *            own matrix excluded: taa_camera), the rest gets the camera's motion from its depth (ps_taa_prep: picture
 *            position + depth -> ndc -> the previous world x clip). Pixels of exact draws next to a moving object at its
 *            depth (its outlines) take that object's motion (taa.hlsl taa_motion, in 8 x 8 tiles with a
 *            moving entry near: ps_taa_tiles).
 *   resolve  at the resolve point, after the Enhanced / Reimagined post pass (their histories see the jitter through
 *            their picture -> ndc mappings: taa_jit_pic) and before the HUD: the picture (sampled where the frame's jitter
 *            put the scene) with the reprojected history, clipped to the 3 x 3 neighbourhood's colour spread (YCoCg,
 *            mean +- gamma sigma), rejected where the surface behind was not there last frame (depth) or left the
 *            picture; then contrast-adaptive sharpening onto the picture (RGB; the alpha byte is the GS's).
 *   history  RGBA16F at the output resolution; reset after a size change, a frame without TAA, a camera cut (pixels
 *            whose history left the picture).
 *   config   gpu_taa_config (gfx.c: graphics.taa); PS2_TAA=0|1 wins. Tests: PS2_TAA_ALPHA (the current frame's share,
 *            0.12), PS2_TAA_ALPHA_MOVE (its share at 16 px / frame of motion, 0.35), PS2_TAA_GAMMA (clip width, 1.25),
 *            PS2_TAA_DEJIT=1 (the current frame re-sampled at the jitter: softer),
 *            PS2_TAA_SHARP (0..1), PS2_TAA_JLINES=1, PS2_TAA_DILATE=0, PS2_TAA_MVALL=1 (the motion pass draws every entry),
 *            PS2_TAA_DBG=1 (motion classes) / 2 (history rejected), PS2_TAA_LOG=1. In-run A/B: PS2_GPU_AB=<frames>
 *            PS2_GPU_AB_R8=131072 (off in A phases, on in B). */

#define TAA_NOMV 30000.0f                /* (taa.hlsl: an MV sample no moving entry wrote) */
static volatile LONG acf_taa = 0;         /* graphics.taa (gfx.c); 0 until the settings say otherwise (tools, tests) */
void gpu_taa_config(int on) { InterlockedExchange(&acf_taa, on ? 1 : 0); }

static struct {
    int env, env_on, jlines, dilate, mvall, dbg, log, dejit;
    float alpha, alpha_mv, gamma, sharp, dis_tol, dil_tol;
    /* this frame */
    int on;                              /* the modern frame is jittered and resolved */
    float jx, jy;                        /* its jitter, render-surface pixels */
    uint32_t idx;                        /* Halton index of the last jittered frame */
    int have, ct, zt;                    /* the frame's last phase-A R2 segment: its targets, frame block, XYOFFSET */
    uint32_t serial, done;
    gpu_r2_frame fb;
    uint32_t xyo;
    /* the camera: the (world x clip, previous) pair most unlit entries share (the static world), per game frame */
    struct { float m[32]; int n; } cand[16];
    int ncand;
    uint32_t cand_serial;
    float cam[32];
    int cam_ok;
    uint32_t cam_serial;
    int mv_ok;                           /* this frame's motion-vector surface was drawn for TAA (cleared to TAA_NOMV) */
    /* resources */
    ID3D11Texture2D *prep[2], *hist[2], *tiles;   /* (prep: this frame's motion / 1 / w and last frame's) */
    ID3D11RenderTargetView *prep_rtv[2], *hist_rtv[2], *tiles_rtv;
    ID3D11ShaderResourceView *prep_srv[2], *hist_srv[2], *tiles_srv;
    uint64_t kept_frame;                 /* TA.kept at the last resolve: moving entries drawn since (the dilation's tiles) */
    int rw, rh, ow, oh, cur, hist_ok;
    uint32_t r2f, last_r2f;              /* modern frames that drew 3D; at the last resolve (a gap: the history is stale) */
    uint64_t last_grid;                  /* M.grid at the last resolve (a grid frame between: stale) */
    float rc[16];                        /* the camera's clip -> last frame's clip (taa_camera) */
    uint8_t skip[4096];                  /* the motion-vector pass: entries moving with the camera (taa_skip) */
    uint64_t skipped, kept;
    ID3D11Buffer* cb;
    /* (PS2_TAA_STATS=1) the resolve's counters (taa.hlsl t_stat), read back every 600 resolves */
    int stats;
    ID3D11Buffer *st_buf, *st_rd;
    ID3D11UnorderedAccessView* st_uav;
    /* statistics */
    uint64_t frames, resets, mv_draws, cam_frames, sharp_frames;
} TA;

static void taa_env(void) {
    if (TA.env) return;
    TA.env = 1;
    const char* e = getenv("PS2_TAA");
    TA.env_on = e && *e ? *e != '0' : -1;
    e = getenv("PS2_TAA_JLINES"); TA.jlines = e && *e == '1';
    e = getenv("PS2_TAA_DILATE"); TA.dilate = !(e && *e == '0');
    e = getenv("PS2_TAA_MVALL"); TA.mvall = e && *e == '1';
    e = getenv("PS2_TAA_DEJIT"); TA.dejit = e && *e == '1';   /* (1: the current frame re-sampled where the jitter put the
                                                                   scene - softer; default: the pixel as drawn) */
    e = getenv("PS2_TAA_DBG"); TA.dbg = e && *e ? atoi(e) : 0;
    e = getenv("PS2_TAA_LOG"); TA.log = e && *e ? atoi(e) : 0;
    e = getenv("PS2_TAA_STATS"); TA.stats = e && *e == '1';
    TA.alpha = lt_envf("PS2_TAA_ALPHA", 0.12f);
    TA.alpha_mv = lt_envf("PS2_TAA_ALPHA_MOVE", 0.35f);
    TA.gamma = lt_envf("PS2_TAA_GAMMA", 1.25f);
    TA.sharp = lt_envf("PS2_TAA_SHARP", -1.0f);   /* (-1: the look's default, taa_sharp) */
    TA.dis_tol = lt_envf("PS2_TAA_DIS", 0.08f);   /* disocclusion: the history's depth differs by more than this share */
    TA.dil_tol = lt_envf("PS2_TAA_DIL", 0.02f);   /* outlines: a moving neighbour within this share of the depth */
}
static int taa_enabled(void) {
    taa_env();
    int on = TA.env_on >= 0 ? TA.env_on : acf_taa > 0;
    return on && r8p_on(R8P_TAA);
}
/* (measurements) PS2_TAA_NOMSAA=1: frames with TAA draw without MSAA - with the in-run A/B, MSAA alone in A phases against
 * TAA alone in B phases (mft_plan) */
static int taa_nomsaa(void) {
    static int v = -1;
    if (v < 0) { const char* e = getenv("PS2_TAA_NOMSAA"); v = e && *e == '1'; }
    return v && taa_enabled();
}
/* (measurements) PS2_TAA_SCALE=<%>: frames with TAA draw at that render scale - with the in-run A/B the settings' frames
 * (A) against temporal upscaling (B) in one run, e.g. 100 % MSAA 2x against 67 % + TAA (mft_plan) */
static int taa_scale(void) {
    static int v = -1;
    if (v < 0) { const char* e = getenv("PS2_TAA_SCALE"); v = e && *e ? atoi(e) : 0; if (v < 25 || v > 200) v = 0; }
    return v && taa_enabled() ? v : 0;
}

static void taa_release(void) {
    GPU_RELEASE(TA.tiles_rtv); GPU_RELEASE(TA.tiles_srv); GPU_RELEASE(TA.tiles);
    for (int i = 0; i < 2; i++) {
        GPU_RELEASE(TA.prep_rtv[i]); GPU_RELEASE(TA.prep_srv[i]); GPU_RELEASE(TA.prep[i]);
        GPU_RELEASE(TA.hist_rtv[i]); GPU_RELEASE(TA.hist_srv[i]); GPU_RELEASE(TA.hist[i]);
    }
    GPU_RELEASE(TA.cb);
    GPU_RELEASE(TA.st_uav); GPU_RELEASE(TA.st_buf); GPU_RELEASE(TA.st_rd);
    TA.rw = TA.rh = TA.ow = TA.oh = 0;
    TA.hist_ok = 0;
    TA.have = 0;
}

static int taa_tex(ID3D11Texture2D** t, ID3D11RenderTargetView** rtv, ID3D11ShaderResourceView** srv, int w, int h) {
    *t = mtex(w, h, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    if (!*t) return 0;
    if (FAILED(ID3D11Device_CreateRenderTargetView(gpu_rt.dev, (ID3D11Resource*)*t, NULL, rtv)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(gpu_rt.dev, (ID3D11Resource*)*t, NULL, srv)))
        return 0;
    return 1;
}
static int taa_ensure(int rw, int rh, int ow, int oh) {
    if (TA.prep[0] && TA.rw == rw && TA.rh == rh && TA.ow == ow && TA.oh == oh) return 1;
    ID3D11Buffer* cb = TA.cb;
    TA.cb = NULL;
    taa_release();
    TA.cb = cb;
    int ok = taa_tex(&TA.tiles, &TA.tiles_rtv, &TA.tiles_srv, (rw + 7) / 8, (rh + 7) / 8);
    for (int i = 0; i < 2 && ok; i++)
        ok = taa_tex(&TA.prep[i], &TA.prep_rtv[i], &TA.prep_srv[i], rw, rh) && taa_tex(&TA.hist[i], &TA.hist_rtv[i], &TA.hist_srv[i], ow, oh);
    if (!ok) { taa_release(); return 0; }
    TA.rw = rw; TA.rh = rh; TA.ow = ow; TA.oh = oh;
    TA.hist_ok = 0;
    return 1;
}

/* Halton radical inverse */
static float taa_halton(uint32_t i, uint32_t b) {
    float f = 1.0f, r = 0.0f;
    while (i) { f /= (float)b; r += f * (float)(i % b); i /= b; }
    return r;
}

/* the frame's start (mft_plan, a modern frame): on or off, the jitter of a frame that draws 3D */
static void taa_frame_begin(int has_r2) {
    if (has_r2) TA.r2f++;
    TA.on = taa_enabled() && M.n >= 1;
    TA.mv_ok = 0;
    if (!TA.on) { TA.jx = TA.jy = 0.0f; memset(M.jit, 0, sizeof M.jit); return; }
    if (has_r2) {
        /* phases: 8 at 100 %, more below (each output pixel needs as many distinct samples: 8 x (output / render)^2) */
        float r = M.rsx > 0.0f ? M.osx / M.rsx : 1.0f;
        uint32_t n = r * r * 8.0f > 24.0f ? 32u : r * r * 8.0f > 12.0f ? 16u : 8u;
        TA.idx = TA.idx % n + 1u;
        TA.jx = taa_halton(TA.idx, 2) - 0.5f;
        TA.jy = taa_halton(TA.idx, 3) - 0.5f;
    }
    M.jit[0] = TA.jx; M.jit[1] = TA.jy;  /* (mft_cb_scale: phase A's m_jit; the outlines only with PS2_TAA_JLINES=1) */
    M.jit[2] = TA.jlines ? TA.jx : 0.0f; M.jit[3] = TA.jlines ? TA.jy : 0.0f;
}
/* the jitter of the frame being drawn in picture pixels (0: none) - the post passes' picture -> ndc mappings take it: the
 * picture's pixel p shows the scene at p - j */
static void taa_jit_pic(float* jx, float* jy) {
    *jx = TA.on ? TA.jx * M.osx / M.rsx : 0.0f;
    *jy = TA.on ? TA.jy * M.osy / M.rsy : 0.0f;
}

/* an R2 segment of phase A (mft_r2): the frame's targets, screen model and camera candidates */
static void taa_note(const gpu_front_frame_data* fd, const gpu_fop_r2* o) {
    if (!TA.on || M.phase) return;
    if (o->frame_off + sizeof(gpu_r2_frame) > fd->data_bytes) return;
    const gpu_r2_frame* fb = (const gpu_r2_frame*)(fd->data + o->frame_off);
    if (fb->serial != TA.cand_serial) { TA.ncand = 0; TA.cand_serial = fb->serial; }
    TA.fb = *fb;
    TA.serial = fb->serial;
    TA.xyo = o->xyoffset;
    TA.ct = o->ct;
    TA.zt = o->zt;
    TA.have = 1;
    if (o->ent_off + (size_t)o->nent * sizeof(gpu_r2_entry) > fd->data_bytes) return;
    const gpu_r2_entry* ent = (const gpu_r2_entry*)(fd->data + o->ent_off);
    for (uint32_t i = 0; i < o->nent && i < 2048; i++) {
        if (ent[i].pad[0]) continue;     /* (lit entries - characters, lit props - are never the world) */
        float k[32];
        memcpy(k, ent[i].m, 64);
        memcpy(k + 16, ent[i].prev, 64);
        int f = -1;
        for (int j = 0; j < TA.ncand && f < 0; j++) if (!memcmp(k, TA.cand[j].m, sizeof k)) f = j;
        if (f >= 0) TA.cand[f].n++;
        else if (TA.ncand < 16) { memcpy(TA.cand[TA.ncand].m, k, sizeof k); TA.cand[TA.ncand++].n = 1; }
    }
}
/* the camera of the frame (before the motion-vector pass): the pair most unlit entries share, at least 3 */
static void taa_camera(void) {
    if (TA.cam_serial == TA.cand_serial && TA.cam_ok) return;
    TA.cam_serial = TA.cand_serial;
    TA.cam_ok = 0;
    int best = -1;
    for (int j = 0; j < TA.ncand; j++) if (TA.cand[j].n >= 3 && (best < 0 || TA.cand[j].n > TA.cand[best].n)) best = j;
    if (best < 0) return;
    memcpy(TA.cam, TA.cand[best].m, sizeof TA.cam);
    float inv[16];
    if (!re_inv4(TA.cam, inv)) return;
    re_mul4(inv, TA.cam + 16, TA.rc);    /* (row vectors: clip -> object = the world -> last frame's clip) */
    TA.cam_ok = 1;
}
/* the motion-vector pass: one byte per entry of segment o, 1 = it moved exactly as the camera did (its previous world x
 * clip = its current one x the camera's clip -> last clip: the static world, whatever its own object matrix) - its motion
 * comes from the depth; NULL: draw every entry */
static const uint8_t* taa_skip(const gpu_front_frame_data* fd, const gpu_fop_r2* o) {
    if (!TA.cam_ok || o->ent_off + (size_t)o->nent * sizeof(gpu_r2_entry) > fd->data_bytes) return NULL;
    const gpu_r2_entry* ent = (const gpu_r2_entry*)(fd->data + o->ent_off);
    uint32_t n = o->nent < sizeof TA.skip ? o->nent : (uint32_t)sizeof TA.skip;
    if (n < o->nent) memset(TA.skip, 0, sizeof TA.skip);
    for (uint32_t i = 0; i < n; i++) {
        float p[16], mx = 0.0f, d = 0.0f;
        re_mul4(ent[i].m, TA.rc, p);
        for (int k = 0; k < 16; k++) {
            float a = fabsf(ent[i].prev[k]), e = fabsf(p[k] - ent[i].prev[k]);
            if (a > mx) mx = a;
            if (e > d) d = e;
        }
        TA.skip[i] = d <= 1e-4f * mx;
        if (TA.skip[i]) TA.skipped++; else TA.kept++;
    }
    return n == o->nent ? TA.skip : NULL;
}

static float taa_sharp(void) {
    if (TA.sharp >= 0.0f) return TA.sharp > 0.9f ? 0.9f : TA.sharp;   /* (above 0.9 the sharpening's divisor nears 0) */
    return lt_reim() ? 0.8f : 0.6f;     /* (Reimagined: its own sharpening moves here - after the resolve, not before it) */
}
/* (Reimagined's composite) its contrast-adaptive sharpening off while TAA sharpens after the resolve instead */
static int taa_owns_sharpen(void) { return TA.on; }

/* after each pass: its target and every source unbound (a view of a resource still bound as the target would be refused) */
static void taa_unbind(void) {
    ID3D11ShaderResourceView* none[8] = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
    ID3D11DeviceContext_PSSetShaderResources(gpu_rt.ctx, 40, 8, none);
    ID3D11RenderTargetView* nr = NULL;
    ID3D11DeviceContext_OMSetRenderTargets(gpu_rt.ctx, 1, &nr, NULL);   /* (also unbinds the counters' view) */
}

/* the resolve (at the resolve point, after light_post): the frame's picture with the history, then sharpened */
static void taa_post(void) {
    if (!TA.on || !TA.have) return;
    if (TA.serial == TA.done) return;
    int ct = TA.ct, zt = TA.zt;
    if (ct <= 0 || ct > MAX_TARGETS || zt <= 0 || zt > MAX_TARGETS) return;
    mtarget *c = &MT[ct], *z = &MT[zt];
    if (!c->ms || !z->ms || c->depth || !z->depth || z->truth != MT_MS) return;
    if (!mft_need(ct, MT_PIC)) return;
    TA.done = TA.serial;
    int pc = PR.cur;
    prof_mark(PR_TAA);
    if (!taa_ensure(c->w, c->h, c->pw, c->ph)) { prof_mark(pc); return; }
    if (!TA.cb) {
        D3D11_BUFFER_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.ByteWidth = 16 * 16; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(ID3D11Device_CreateBuffer(gpu_rt.dev, &bd, NULL, &TA.cb))) { TA.cb = NULL; prof_mark(pc); return; }
    }
    int reset = !TA.hist_ok || TA.r2f != TA.last_r2f + 1 || M.grid != TA.last_grid;
    if (reset) TA.resets++;
    TA.last_r2f = TA.r2f;
    TA.last_grid = M.grid;
    TA.frames++;
    int nx = TA.cur ^ 1;
    /* constants (taa.hlsl taa_cb) */
    float k[64];
    memset(k, 0, sizeof k);
    float *t_out = k, *t_ren = k + 4, *t_jit = k + 8, *t_map = k + 12, *t_a = k + 16, *t_z = k + 20, *t_r = k + 24, *t_i = k + 40,
          *t_p = k + 44, *t_p2 = k + 48, *t_p3 = k + 52;
    t_out[0] = (float)c->pw; t_out[1] = (float)c->ph; t_out[2] = 1.0f / (float)c->pw; t_out[3] = 1.0f / (float)c->ph;
    t_ren[0] = (float)c->w; t_ren[1] = (float)c->h; t_ren[2] = 1.0f / (float)c->w; t_ren[3] = 1.0f / (float)c->h;
    t_jit[0] = TA.jx; t_jit[1] = TA.jy;
    taa_jit_pic(&t_jit[2], &t_jit[3]);
    t_map[0] = M.rsx / M.osx; t_map[1] = M.rsy / M.osy; t_map[2] = M.osx / M.rsx; t_map[3] = M.osy / M.rsy;
    const gpu_r2_frame* f = &TA.fb;
    int cam = 0;
    if (TA.cam_ok && fabsf(f->ax) > 1e-6f && fabsf(f->ay) > 1e-6f && fabsf(f->az) > 1e-6f) {
        float xo = (float)(TA.xyo & 0xFFFFu), yo = (float)(TA.xyo >> 16);
        /* surface position s (unjittered, render pixels): GS 12.4 = (s / rs - 0.5) 16 + XYOFFSET; ndc = (GS - b) / a */
        t_a[0] = 16.0f / (M.rsx * f->ax); t_a[1] = (xo - 8.0f - f->bx) / f->ax;
        t_a[2] = 16.0f / (M.rsy * f->ay); t_a[3] = (yo - 8.0f - f->by) / f->ay;
        t_z[0] = 1048576.0f / f->az; t_z[1] = -f->bz / f->az;   /* ndc z from the surface depth (GS Z / 2^20) */
        float inv[16], r[16];
        if (re_inv4(TA.cam, inv)) {
            re_mul4(inv, TA.cam + 16, r);   /* clip -> object (the world) -> last frame's clip */
            memcpy(t_r, r, 64);
            t_i[0] = inv[3]; t_i[1] = inv[7]; t_i[2] = inv[11]; t_i[3] = inv[15];   /* (ndc, 1) . -> 1 / w */
            cam = 1;
            TA.cam_frames++;
        }
    }
    t_z[2] = cam ? 1.0f : 0.0f;
    t_z[3] = (float)z->n;
    t_p[0] = TA.alpha; t_p[1] = TA.alpha_mv; t_p[2] = TA.gamma;
    float sh = taa_sharp();
    t_p[3] = sh;
    t_p2[0] = TA.dis_tol; t_p2[1] = reset ? 0.0f : 1.0f; t_p2[2] = (float)TA.dbg; t_p2[3] = TA.dil_tol;
    int have_mv = M.mv_frames && M.mv_srv && M.mv_w == c->w && M.mv_h == c->h && M.mv_n == z->n && TA.mv_ok;
    int moving = TA.kept != TA.kept_frame;   /* (the motion pass drew moving entries this frame: else nothing to dilate) */
    TA.kept_frame = TA.kept;
    t_p3[0] = have_mv ? 1.0f : 0.0f; t_p3[1] = TA.dilate && moving ? 1.0f : 0.0f;
    if (TA.stats && !TA.st_buf) {        /* (diagnostics) 8 counters, raw */
        D3D11_BUFFER_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.ByteWidth = 32; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        static const uint32_t z0[8];
        D3D11_SUBRESOURCE_DATA sd = { z0, 0, 0 };
        if (SUCCEEDED(ID3D11Device_CreateBuffer(gpu_rt.dev, &bd, &sd, &TA.st_buf))) {
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud;
            memset(&ud, 0, sizeof ud);
            ud.Format = DXGI_FORMAT_R32_TYPELESS; ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            ud.Buffer.NumElements = 8; ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
            ID3D11Device_CreateUnorderedAccessView(gpu_rt.dev, (ID3D11Resource*)TA.st_buf, &ud, &TA.st_uav);
            bd.Usage = D3D11_USAGE_STAGING; bd.BindFlags = 0; bd.MiscFlags = 0; bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ID3D11Device_CreateBuffer(gpu_rt.dev, &bd, NULL, &TA.st_rd);
        }
        if (!TA.st_uav || !TA.st_rd) TA.stats = 0;
    }
    t_p3[2] = TA.stats ? 1.0f : 0.0f;
    t_p3[3] = TA.dejit ? 1.0f : 0.0f;
    ID3D11DeviceContext_UpdateSubresource(gpu_rt.ctx, (ID3D11Resource*)TA.cb, 0, NULL, k, 0, 0);
    unbind_all();
    ID3D11Buffer* b = TA.cb;
    ID3D11DeviceContext_PSSetConstantBuffers(gpu_rt.ctx, 11, 1, &b);
    set_vs(gpu_vs(GPU_SH_vs_taa));
    set_topo(0);
    set_depth(X.ds_off);
    ID3D11SamplerState* smp = mft_sampler();
    ID3D11DeviceContext_PSSetSamplers(gpu_rt.ctx, 0, 1, &smp);
    ID3D11BlendState* off = blend_state(BL_OFF, 15);
    int ms = z->n > 1 && !z->alias;
    /* 1. the motion per render pixel: the moving entries' vectors, the camera's from the depth elsewhere */
    lt_srv(40, have_mv ? M.mv_srv : NULL); lt_srv(41, z->srv);
    lt_pass(TA.prep_rtv[nx], c->w, c->h, ms ? GPU_SH_ps_taa_prep1 : GPU_SH_ps_taa_prep0, off);
    taa_unbind();
    /* 2. exact draws beside a moving object at its depth (its outlines) move with it */
    if (t_p3[1] > 0.0f) {                /* (8 x 8 tiles with a moving entry near: the dilation looks only there) */
        lt_srv(46, TA.prep_srv[nx]);
        lt_pass(TA.tiles_rtv, (c->w + 7) / 8, (c->h + 7) / 8, GPU_SH_ps_taa_tiles, off);
        taa_unbind();
    }
    /* 3. the resolve into the new history */
    lt_srv(42, c->psrv); lt_srv(43, TA.hist_srv[TA.cur]); lt_srv(44, TA.prep_srv[nx]); lt_srv(45, TA.prep_srv[TA.cur]); lt_srv(47, TA.tiles_srv);
    if (TA.stats) {                      /* (the counters beside the target) */
        ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(gpu_rt.ctx, 1, &TA.hist_rtv[nx], NULL, 1, 1, &TA.st_uav, NULL);
        set_viewport(c->pw, c->ph);
        set_scissor(0, 0, c->pw, c->ph);
        set_blend(off);
        set_ps(gpu_ps(GPU_SH_ps_taa_resolve));
        ID3D11DeviceContext_Draw(gpu_rt.ctx, 3, 0);
        gpu_rt.n_draws++;
        ID3D11UnorderedAccessView* nu = NULL;
        ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(gpu_rt.ctx, 0, NULL, NULL, 1, 1, &nu, NULL);
    } else
    lt_pass(TA.hist_rtv[nx], c->pw, c->ph, GPU_SH_ps_taa_resolve, off);
    taa_unbind();
    if (TA.stats && TA.frames % 600 == 0) {
        ID3D11DeviceContext_CopyResource(gpu_rt.ctx, (ID3D11Resource*)TA.st_rd, (ID3D11Resource*)TA.st_buf);
        D3D11_MAPPED_SUBRESOURCE mp;
        if (SUCCEEDED(ID3D11DeviceContext_Map(gpu_rt.ctx, (ID3D11Resource*)TA.st_rd, 0, D3D11_MAP_READ, 0, &mp))) {
            uint32_t v[8];
            memcpy(v, mp.pData, sizeof v);
            ID3D11DeviceContext_Unmap(gpu_rt.ctx, (ID3D11Resource*)TA.st_rd, 0);
            static uint32_t pv[8];
            uint32_t d[8];
            for (int i = 0; i < 8; i++) { d[i] = v[i] - pv[i]; pv[i] = v[i]; }
            gpu_log("taa-stats: result vs this frame (luma): > 16 in %.3f%%, > 32 in %.3f%% of pixels; moving characters (%.2f%% of "
                    "pixels): > 16 in %.3f%%, > 32 in %.3f%%", d[0] ? 100.0 * d[1] / d[0] : 0.0, d[0] ? 100.0 * d[2] / d[0] : 0.0,
                    d[0] ? 100.0 * d[3] / d[0] : 0.0, d[3] ? 100.0 * d[4] / d[3] : 0.0, d[3] ? 100.0 * d[5] / d[3] : 0.0);
        }
    }
    /* 4. sharpened onto the picture (RGB) */
    lt_srv(43, TA.hist_srv[nx]);
    lt_pass(c->prtv, c->pw, c->ph, GPU_SH_ps_taa_sharpen, blend_state(BL_OFF, 7));
    taa_unbind();
    if (sh > 0.0f) TA.sharp_frames++;
    TA.cur = nx;
    TA.hist_ok = 1;
    if (TA.log && TA.frames % 600 == 1)
        gpu_log("taa: %llu frames (%llu history resets), jitter %.3f %.3f (index %u), camera from the depth in %llu, motion %s "
                "(%llu draws; entries moving with the camera %llu, others %llu), render %dx%d -> %dx%d, %d samples, sharpen %.2f", (unsigned long long)TA.frames,
                (unsigned long long)TA.resets, TA.jx, TA.jy, TA.idx, (unsigned long long)TA.cam_frames, have_mv ? "on" : "off",
                (unsigned long long)TA.mv_draws, (unsigned long long)TA.skipped, (unsigned long long)TA.kept, c->w, c->h, c->pw, c->ph, z->n, sh);
    /* the executor's bindings are stale now */
    X.mode = 0;
    X.b_ct = X.b_zt = -1;
    M.bound = 0;
    M.cb_phase = -1;
    ID3D11Buffer* mb = M.cb;
    ID3D11DeviceContext_VSSetConstantBuffers(gpu_rt.ctx, 6, 1, &mb);
    ID3D11DeviceContext_PSSetConstantBuffers(gpu_rt.ctx, 6, 1, &mb);
    prof_mark(pc);
}
