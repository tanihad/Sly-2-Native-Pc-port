/* (hdr) The HUD mask of modern frames for HDR output (gpu_hdr.h, notes/hdr.md). Included once by gpu_exec_mft.h (it uses the
 * executor's state and the modern frame's surfaces).
 *
 * Only while HDR is presented with the highlight expansion on (gpu_present_hdr_scene); otherwise nothing here runs. The game
 * draws its HUD (phase B: sprites, text, meters) over the 3D's picture and then (its motion blur) blends the previous
 * picture over everything. The HUD stays at the paper white; the 3D's highlights are expanded. Per game frame the phase-B
 * draws on its colour target that are neither post passes nor full-screen (fades, tints, the motion blur: the scene's own
 * look) are its HUD draws; their rectangles (picture pixels, merged to at most HM_RECTS) are copied just before the first
 * of them runs (the snapshot), and after them - before the first post pass that follows, else at the PRESENT - the mask is
 * drawn in those rectangles: 1 where the picture now differs from the snapshot and is not just uniformly darker
 * (shaders/hdr.hlsl). Each display target keeps the mask of its picture; the PRESENT hands the displayed target's mask to
 * the presenter (a frame without HUD draws: an all-zero mask). */
#define HM_RECTS 8
#define HM_SEGS 4
typedef struct { size_t snap_pos, mask_pos; int ct, nr, snapped, done; int r[HM_RECTS][4]; } hm_seg;
static struct {
    int on;                              /* this frame builds masks */
    hm_seg seg[HM_SEGS];
    int nseg, iseg;
    uint32_t list;                       /* modern op lists planned (ok[] says in which one a target's mask was built) */
    int last_ct;
    ID3D11Texture2D* snap[MAX_TARGETS + 1];
    ID3D11ShaderResourceView* snap_srv[MAX_TARGETS + 1];
    ID3D11Texture2D* mask[MAX_TARGETS + 1];
    ID3D11RenderTargetView* mask_rtv[MAX_TARGETS + 1];
    ID3D11ShaderResourceView* mask_srv[MAX_TARGETS + 1];
    int sw[MAX_TARGETS + 1], sh[MAX_TARGETS + 1], mw[MAX_TARGETS + 1], mh[MAX_TARGETS + 1];
    uint32_t ok[MAX_TARGETS + 1];        /* the mask holds the target's current picture (built in op list ok; 0: not) */
    uint64_t frames, huds, rects;        /* (statistics) */
} HM;

static void hm_release(void) {
    for (int i = 0; i <= MAX_TARGETS; i++) {
        GPU_RELEASE(HM.snap_srv[i]); GPU_RELEASE(HM.snap[i]);
        GPU_RELEASE(HM.mask_srv[i]); GPU_RELEASE(HM.mask_rtv[i]); GPU_RELEASE(HM.mask[i]);
        HM.sw[i] = HM.sh[i] = HM.mw[i] = HM.mh[i] = 0;
        HM.ok[i] = 0;
    }
    HM.on = HM.nseg = HM.iseg = 0;
}

/* a HUD draw's bounding box (GS pixels) as a rectangle of the picture (+ 2 pixels), merged into the segment's list */
static void hm_add(hm_seg* s, const gpu_fop_draw* d) {
    int r[4] = { (int)floorf((float)d->bbox[0] * M.osx) - 2, (int)floorf((float)d->bbox[1] * M.osy) - 2,
                 (int)ceilf((float)(d->bbox[2] + 1) * M.osx) + 2, (int)ceilf((float)(d->bbox[3] + 1) * M.osy) + 2 };
    if (r[0] < 0) r[0] = 0;
    if (r[1] < 0) r[1] = 0;
    if (r[2] > M.ow) r[2] = M.ow;
    if (r[3] > M.oh) r[3] = M.oh;
    if (r[2] <= r[0] || r[3] <= r[1]) return;
    HM.rects++;
    for (;;) {                           /* merged with every rectangle it touches (8 pixels apart counts) */
        int k;
        for (k = 0; k < s->nr; k++) {
            int* q = s->r[k];
            if (r[0] <= q[2] + 8 && q[0] <= r[2] + 8 && r[1] <= q[3] + 8 && q[1] <= r[3] + 8) break;
        }
        if (k == s->nr) break;
        int* q = s->r[k];
        if (q[0] < r[0]) r[0] = q[0];
        if (q[1] < r[1]) r[1] = q[1];
        if (q[2] > r[2]) r[2] = q[2];
        if (q[3] > r[3]) r[3] = q[3];
        memmove(q, s->r[k + 1], sizeof s->r[0] * (size_t)(s->nr - k - 1));
        s->nr--;
    }
    if (s->nr == HM_RECTS) {             /* full: into the one whose area grows least */
        int best = 0;
        long long ba = -1;
        for (int k = 0; k < s->nr; k++) {
            const int* q = s->r[k];
            long long a = (long long)((q[2] > r[2] ? q[2] : r[2]) - (q[0] < r[0] ? q[0] : r[0])) *
                          ((q[3] > r[3] ? q[3] : r[3]) - (q[1] < r[1] ? q[1] : r[1])) - (long long)(q[2] - q[0]) * (q[3] - q[1]);
            if (ba < 0 || a < ba) { ba = a; best = k; }
        }
        int* q = s->r[best];
        if (r[0] < q[0]) q[0] = r[0];
        if (r[1] < q[1]) q[1] = r[1];
        if (r[2] > q[2]) q[2] = r[2];
        if (r[3] > q[3]) q[3] = r[3];
        return;
    }
    memcpy(s->r[s->nr++], r, sizeof r);
}

/* the frame's HUD segments (mft_plan_ops, after the phases are known) */
static void hm_plan(const gpu_front_frame_data* fd, int phase0) {
    HM.nseg = HM.iseg = 0;
    HM.on = gpu_present_hdr_scene();
    if (!HM.on) return;
    HM.list++;
    HM.frames++;
    int ph = phase0, ip = 0, ct = HM.last_ct;
    hm_seg* s = NULL;
    for (size_t pos = 0; pos + sizeof(gpu_fop) <= fd->cmd_bytes;) {
        const gpu_fop* q = (const gpu_fop*)(fd->cmd + pos);
        if (!q->size) break;
        while (ip < M.nph && pos >= M.ph_pos[ip]) { ph = M.ph_val[ip++]; s = NULL; }
        if (q->op == GPU_FOP_R2) ct = (int)((const gpu_fop_r2*)q)->ct;
        else if (ph && q->op == GPU_FOP_DRAW) {
            const gpu_fop_draw* d = (const gpu_fop_draw*)q;
            if ((int)d->ct == ct && ct > 0 && ct <= MAX_TARGETS && mft_disp(ct)) {
                int post = mft_post_cand(d);
                int full = (d->bbox[2] - d->bbox[0] + 1) * 10 >= M.gw * 9 && (d->bbox[3] - d->bbox[1] + 1) * 10 >= M.gh * 9;
                if (!post && !full) {
                    if (!s || s->mask_pos != ~(size_t)0) {   /* (a HUD draw after the segment's mask point: a new segment) */
                        if (HM.nseg == HM_SEGS) break;
                        s = &HM.seg[HM.nseg++];
                        memset(s, 0, sizeof *s);
                        s->ct = ct;
                        s->snap_pos = pos;
                        s->mask_pos = ~(size_t)0;
                    }
                    hm_add(s, d);
                } else if (post && s && s->mask_pos == ~(size_t)0) s->mask_pos = pos;
            }
        }
        pos += q->size;
    }
    HM.last_ct = ct;
    HM.huds += HM.nseg > 0;
}

/* (mft_r2) new 3D on ct: a mask built in an earlier op list is stale */
static void hm_note(int ct) {
    if (ct > 0 && ct <= MAX_TARGETS && HM.ok[ct] && HM.ok[ct] != HM.list) HM.ok[ct] = 0;
}

/* the executor's bindings after a pass of our own (as light_post) */
static void hm_rebind(void) {
    X.mode = 0;
    X.b_ct = X.b_zt = -1;
    X.b_vp_w = X.b_vp_h = -1;
    M.bound = 0;
    M.cb_phase = -1;
    ID3D11Buffer* mb = M.cb;
    ID3D11DeviceContext_VSSetConstantBuffers(gpu_rt.ctx, 6, 1, &mb);
    ID3D11DeviceContext_PSSetConstantBuffers(gpu_rt.ctx, 6, 1, &mb);
}

static void hm_snap(hm_seg* s) {
    int ct = s->ct;
    mtarget* c = &MT[ct];
    if (!s->nr || !c->ms || !mft_need(ct, MT_PIC) || !c->pic) return;
    int pc = PR.cur;
    prof_mark(PR_HDR);
    if (!HM.snap[ct] || HM.sw[ct] != c->pw || HM.sh[ct] != c->ph) {
        GPU_RELEASE(HM.snap_srv[ct]); GPU_RELEASE(HM.snap[ct]);
        HM.sw[ct] = HM.sh[ct] = 0;
        HM.snap[ct] = mtex(c->pw, c->ph, 1, DXGI_FORMAT_R8G8B8A8_TYPELESS, D3D11_BIND_SHADER_RESOURCE);
        HM.snap_srv[ct] = HM.snap[ct] ? msrv(HM.snap[ct], 0, DXGI_FORMAT_R8G8B8A8_UNORM) : NULL;
        if (!HM.snap_srv[ct]) { GPU_RELEASE(HM.snap[ct]); prof_mark(pc); return; }
        HM.sw[ct] = c->pw;
        HM.sh[ct] = c->ph;
    }
    for (int k = 0; k < s->nr; k++) {
        int* r = s->r[k];
        if (r[2] > c->pw) r[2] = c->pw;
        if (r[3] > c->ph) r[3] = c->ph;
        if (r[2] <= r[0] || r[3] <= r[1]) continue;
        D3D11_BOX box = { (UINT)r[0], (UINT)r[1], 0, (UINT)r[2], (UINT)r[3], 1 };
        ID3D11DeviceContext_CopySubresourceRegion(gpu_rt.ctx, (ID3D11Resource*)HM.snap[ct], 0, (UINT)r[0], (UINT)r[1], 0,
                                                  (ID3D11Resource*)c->pic, 0, &box);
        gpu_rt.n_copies++;
    }
    s->snapped = 1;
    prof_mark(pc);
}

static int hm_mask_tex(int ct) {
    mtarget* c = &MT[ct];
    if (HM.mask[ct] && HM.mw[ct] == c->pw && HM.mh[ct] == c->ph) return 1;
    GPU_RELEASE(HM.mask_srv[ct]); GPU_RELEASE(HM.mask_rtv[ct]); GPU_RELEASE(HM.mask[ct]);
    HM.mw[ct] = HM.mh[ct] = 0;
    HM.ok[ct] = 0;
    if (c->pw <= 0 || c->ph <= 0) return 0;
    HM.mask[ct] = mtex(c->pw, c->ph, 1, DXGI_FORMAT_R8_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    if (!HM.mask[ct] || FAILED(ID3D11Device_CreateRenderTargetView(gpu_rt.dev, (ID3D11Resource*)HM.mask[ct], NULL, &HM.mask_rtv[ct])) ||
        FAILED(ID3D11Device_CreateShaderResourceView(gpu_rt.dev, (ID3D11Resource*)HM.mask[ct], NULL, &HM.mask_srv[ct]))) {
        GPU_RELEASE(HM.mask_srv[ct]); GPU_RELEASE(HM.mask_rtv[ct]); GPU_RELEASE(HM.mask[ct]);
        return 0;
    }
    HM.mw[ct] = c->pw;
    HM.mh[ct] = c->ph;
    return 1;
}

/* the segment's mask: cleared first unless the target's mask is this picture's already, then its rectangles compared */
static void hm_mask(hm_seg* s) {
    s->done = 1;
    int ct = s->ct;
    mtarget* c = &MT[ct];
    if (!s->snapped || !c->ms || !mft_need(ct, MT_PIC) || !c->psrv || !hm_mask_tex(ct)) return;
    int pc = PR.cur;
    prof_mark(PR_HDR);
    static const float zero[4] = { 0, 0, 0, 0 };
    if (HM.ok[ct] != HM.list) ID3D11DeviceContext_ClearRenderTargetView(gpu_rt.ctx, HM.mask_rtv[ct], zero);
    unbind_all();
    ID3D11DeviceContext_OMSetRenderTargets(gpu_rt.ctx, 1, &HM.mask_rtv[ct], NULL);
    set_vs(gpu_vs(GPU_SH_vs_light));
    set_topo(0);
    set_depth(X.ds_off);
    set_blend(blend_state(BL_OFF, 15));
    set_ps(gpu_ps(GPU_SH_ps_hdr_mask));
    ID3D11ShaderResourceView* sv[2] = { c->psrv, HM.snap_srv[ct] };
    ID3D11DeviceContext_PSSetShaderResources(gpu_rt.ctx, 14, 2, sv);   /* (not t0: the frame's vram view stays bound) */
    for (int k = 0; k < s->nr; k++) {
        const int* r = s->r[k];
        if (r[2] <= r[0] || r[3] <= r[1]) continue;
        D3D11_VIEWPORT vp = { (FLOAT)r[0], (FLOAT)r[1], (FLOAT)(r[2] - r[0]), (FLOAT)(r[3] - r[1]), 0.0f, 1.0f };
        ID3D11DeviceContext_RSSetViewports(gpu_rt.ctx, 1, &vp);
        set_scissor(r[0], r[1], r[2], r[3]);
        ID3D11DeviceContext_Draw(gpu_rt.ctx, 3, 0);
        gpu_rt.n_draws++;
    }
    ID3D11ShaderResourceView* none[2] = { NULL, NULL };
    ID3D11DeviceContext_PSSetShaderResources(gpu_rt.ctx, 14, 2, none);
    ID3D11RenderTargetView* nr = NULL;
    ID3D11DeviceContext_OMSetRenderTargets(gpu_rt.ctx, 1, &nr, NULL);
    hm_rebind();
    HM.ok[ct] = HM.list;
    prof_mark(pc);
}

/* (mft_op) before op pos runs: a segment's snapshot / mask point */
static void hm_op(size_t pos) {
    while (HM.iseg < HM.nseg) {
        hm_seg* s = &HM.seg[HM.iseg];
        if (pos >= s->snap_pos && !s->snapped && !s->done) hm_snap(s);   /* (>=: a batched run may step over the position) */
        if (pos >= s->mask_pos) { hm_mask(s); HM.iseg++; continue; }
        break;
    }
}

/* (mft_present) every segment's mask drawn; the displayed target's mask to the presenter */
static void hm_present(int id) {
    if (!HM.on) { gpu_present_hdr_mask(NULL); return; }
    for (; HM.iseg < HM.nseg; HM.iseg++) if (!HM.seg[HM.iseg].done) hm_mask(&HM.seg[HM.iseg]);
    if (id <= 0 || id > MAX_TARGETS || !MT[id].ms) { gpu_present_hdr_mask(NULL); return; }
    if (!HM.ok[id] && hm_mask_tex(id)) {     /* (no HUD drawn over this picture: all of it is the scene) */
        static const float zero[4] = { 0, 0, 0, 0 };
        ID3D11DeviceContext_ClearRenderTargetView(gpu_rt.ctx, HM.mask_rtv[id], zero);
        HM.ok[id] = HM.list;
    }
    gpu_present_hdr_mask(HM.ok[id] ? HM.mask_srv[id] : NULL);
}
