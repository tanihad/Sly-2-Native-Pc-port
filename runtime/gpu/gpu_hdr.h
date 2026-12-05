/* (hdr) HDR output (notes/hdr.md). Included once by gpu_present.c (one translation unit); the modern frames' HUD mask is
 * built in gpu_exec_mft.h ("HDR") and handed over with each picture (gpu_present_hdr_mask).
 *
 *   when     [display] hdr = on (default) AND Windows' "Use HDR" is on for the display the window is on (IDXGIOutput6
 *            GetDesc1: colour space G2084_NONE_P2020). Otherwise nothing here runs: the swap chain stays exactly as it was
 *            created (R8G8B8A8_UNORM, no colour space call) and every picture is byte-identical to the SDR build.
 *   display  a thread of its own (hd_thread, every 500 ms; nothing on the render thread) watches the window's monitor:
 *            the DXGI factory going stale (IsCurrent: displays changed, HDR switched in Windows), the window moving to
 *            another monitor, Windows' SDR content brightness (DisplayConfig SDR_WHITE_LEVEL) - and publishes what it found
 *            (hd_version). Every adapter's outputs are searched: on a laptop with two GPUs the built-in screen belongs to
 *            the integrated GPU's adapter while the game renders on the other one (1.1.1's adapter choice is untouched).
 *   switch   the render thread compares the published state at each present: to HDR = ResizeBuffers to HDR10
 *            (R10G10B10A2_UNORM) or scRGB (R16G16B16A16_FLOAT, PS2_HDR_FORMAT=scrgb) + SetColorSpace1 (checked with
 *            CheckColorSpaceSupport); back = R8G8B8A8_UNORM + G22_NONE_P709 (a new swap chain's state). A failure goes
 *            back to SDR and is not retried until the display state changes. Device loss as before (gpu_rt.lost).
 *   picture  the resample passes run in "extended gamma" (shaders/present.hlsl HDR=1..3): every value the expansion leaves
 *            alone is exactly the SDR value; the last pass encodes for the swap chain at the paper white (HUD, menus,
 *            movies, non-modern frames: the SDR picture at that brightness). The game's 3D in modern frames (the HUD mask
 *            says which pixels the HUD drew) gets its highlights expanded towards the peak: measure m = luminance mixed
 *            with the brightest channel (PS2_HDR_SATW, 0.5), above the knee (PS2_HDR_KNEE, 0.6 linear) the light x
 *            1 + (peak / paper - 1) t^p (PS2_HDR_POW, 2.5), hue kept. Options menu / frame counter (menu_overlay.c): drawn
 *            into an extended-gamma composite, then encoded (ps_hdr_encode) - only while the overlay draws something.
 *   paper    [display] hdr_paper_white (nits; auto: Windows' SDR content brightness, else 200); peak: hdr_peak (auto: the
 *            display's MaxLuminance, at least the paper white).
 *   tests    PS2_HDR=0|1 (wins over the setting), PS2_HDR_PAPER / PS2_HDR_PEAK (nits), PS2_HDR_FORMAT=hdr10|scrgb,
 *            PS2_HDR_EOTF=srgb (the SDR picture's transfer; default gamma 2.2), PS2_HDR_SCENE=0 (no expansion: the whole
 *            picture at the paper white), PS2_HDR_DBG=1 (HUD pixels magenta, expanded pixels green), PS2_HDR_KNEE /
 *            _POW / _SATW, PS2_HDR_HEADLESS=<paper>:<peak>[:scrgb] (a headless run presents as to an HDR display: the
 *            offscreen target in the HDR format - measurements), PS2_HDR_DUMP=<dir> + PS2_HDR_DUMP_AT=<vblank>:<n>[:<stride>]
 *            (HDR presents as nits: hdr_<n>.pfm; the SDR picture sdr_<n>.ppm, the HUD mask mask_<n>.pgm; scripts/hdr_check.c), PS2_HDR_LOG=1,
 *            in-run A/B (headless): PS2_GPU_AB=<frames> PS2_GPU_AB_R8=16384 (SDR in A phases, HDR in B); the switch under
 *            stress (windowed): PS2_HDR_FORCE=1 (the display taken as in HDR mode; scRGB presents on any display, DWM maps
 *            it) + PS2_HDR_TOGGLE=<n> (HDR on / off every n presents). */
#include <dxgi1_6.h>

static const IID hdr_IID_IDXGIFactory1 = { 0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 } };
static const IID hdr_IID_IDXGIOutput6 = { 0x068346e8, 0xaaec, 0x4b84, { 0xad, 0xd7, 0x13, 0x7f, 0x51, 0x3f, 0x77, 0xa1 } };
static const IID hdr_IID_IDXGISwapChain3 = { 0x94d99bdb, 0xf1f8, 0x4ab0, { 0xb2, 0x36, 0x7d, 0xa0, 0x17, 0x0e, 0xda, 0xb1 } };

extern int gpu_hdr_ab_on(void) __attribute__((weak));   /* (gpu_exec.c: R8P_HDR, in-run A/B) */
extern int overlay_d3d11_active(void) __attribute__((weak));   /* (menu_overlay.c: the overlay draws something now) */
extern void overlay_d3d11_draw(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv, int w, int h)
    __attribute__((weak));

/* ---- settings (gfx.c, any thread) ---------------------------------------------------------------------------------- */
static volatile LONG hcf_on = 1, hcf_paper, hcf_peak;
void gpu_hdr_config(int on, int paper_nits, int peak_nits) {
    InterlockedExchange(&hcf_on, on ? 1 : 0);
    InterlockedExchange(&hcf_paper, paper_nits > 0 ? paper_nits : 0);
    InterlockedExchange(&hcf_peak, peak_nits > 0 ? peak_nits : 0);
}

static struct {
    int init, env_on, fmt, sim, scene, srgb, dbg, log, dump_n, dump_stride, force, toggle;
    float sim_paper, sim_peak, env_paper, env_peak, knee, pw, satw, dump_at;
    const char* dump;
} HE;
static float hdr_envf(const char* n, float d) { const char* e = getenv(n); return e && *e ? (float)atof(e) : d; }
static void hdr_env(void) {
    if (HE.init) return;
    HE.init = 1;
    const char* e = getenv("PS2_HDR");
    HE.env_on = e && *e ? (*e != '0' && _stricmp(e, "off") != 0) : -1;
    HE.env_paper = hdr_envf("PS2_HDR_PAPER", 0.0f);
    HE.env_peak = hdr_envf("PS2_HDR_PEAK", 0.0f);
    e = getenv("PS2_HDR_FORMAT");
    HE.fmt = e && !_stricmp(e, "scrgb") ? 1 : 0;
    e = getenv("PS2_HDR_HEADLESS");                     /* <paper>:<peak>[:scrgb] */
    if (e && *e) {
        char f[16] = "";
        if (sscanf(e, "%f:%f:%15s", &HE.sim_paper, &HE.sim_peak, f) >= 2 && HE.sim_paper > 0 && HE.sim_peak > 0) {
            HE.sim = 1;
            if (!_stricmp(f, "scrgb")) HE.fmt = 1;
        }
    }
    e = getenv("PS2_HDR_SCENE"); HE.scene = !(e && *e == '0');
    e = getenv("PS2_HDR_EOTF"); HE.srgb = e && !_stricmp(e, "srgb");
    e = getenv("PS2_HDR_DBG"); HE.dbg = e && *e == '1';
    e = getenv("PS2_HDR_LOG"); HE.log = e && *e ? atoi(e) : 0;
    e = getenv("PS2_HDR_FORCE"); HE.force = e && *e == '1';          /* (tests: the display taken as in HDR mode) */
    e = getenv("PS2_HDR_TOGGLE"); HE.toggle = e && *e ? atoi(e) : 0;   /* (tests: HDR on / off every n presents) */
    HE.knee = hdr_envf("PS2_HDR_KNEE", 0.6f);
    HE.pw = hdr_envf("PS2_HDR_POW", 2.5f);
    HE.satw = hdr_envf("PS2_HDR_SATW", 0.5f);
    HE.dump = getenv("PS2_HDR_DUMP");
    e = getenv("PS2_HDR_DUMP_AT");
    HE.dump_stride = 1;
    if (!HE.dump || !e || sscanf(e, "%f:%d:%d", &HE.dump_at, &HE.dump_n, &HE.dump_stride) < 2) HE.dump = NULL;
    if (HE.dump_stride < 1) HE.dump_stride = 1;
}

/* ---- the display (a thread of its own) ----------------------------------------------------------------------------- */
typedef struct {
    int found;                   /* the window's monitor was found among the outputs */
    int supported;               /* the display can show HDR (DisplayConfig advanced colour, or HDR on) */
    int enabled;                 /* Windows' "Use HDR" is on for it (the output's colour space is ST.2084 / BT.2020) */
    float min_nits, max_nits, maxff_nits, sdr_white;   /* GetDesc1; Windows' SDR content brightness (0: unknown) */
    HMONITOR mon;
    WCHAR name[32];
} hdr_disp;
static SRWLOCK hd_lock = SRWLOCK_INIT;
static hdr_disp HD;                      /* published (hd_lock) */
static volatile LONG hd_version, hd_known;
static HANDLE hd_thread, hd_stop;
static HWND hd_hwnd;

/* the output showing hwnd: every adapter's outputs (a laptop's built-in screen may belong to the other GPU) */
static void hd_query(HWND hwnd, IDXGIFactory1** pf, hdr_disp* d) {
    memset(d, 0, sizeof *d);
    d->mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (*pf && !IDXGIFactory1_IsCurrent(*pf)) GPU_RELEASE(*pf);
    if (!*pf) {
        static HMODULE m;
        if (!m) m = LoadLibraryW(L"dxgi.dll");
        typedef HRESULT (WINAPI * create_fn)(REFIID, void**);
        create_fn create = m ? (create_fn)(void*)GetProcAddress(m, "CreateDXGIFactory1") : NULL;
        if (!create || FAILED(create(&hdr_IID_IDXGIFactory1, (void**)pf))) { *pf = NULL; return; }
    }
    IDXGIAdapter1* ad = NULL;
    for (UINT a = 0; !d->found && SUCCEEDED(IDXGIFactory1_EnumAdapters1(*pf, a, &ad)); a++) {
        IDXGIOutput* o = NULL;
        for (UINT k = 0; !d->found && SUCCEEDED(IDXGIAdapter1_EnumOutputs(ad, k, &o)); k++) {
            DXGI_OUTPUT_DESC od;
            IDXGIOutput6* o6 = NULL;
            if (SUCCEEDED(IDXGIOutput_GetDesc(o, &od)) && od.Monitor == d->mon &&
                SUCCEEDED(IDXGIOutput_QueryInterface(o, &hdr_IID_IDXGIOutput6, (void**)&o6))) {
                DXGI_OUTPUT_DESC1 d1;
                if (SUCCEEDED(IDXGIOutput6_GetDesc1(o6, &d1))) {
                    d->found = 1;
                    d->enabled = d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                    d->min_nits = d1.MinLuminance;
                    d->max_nits = d1.MaxLuminance;
                    d->maxff_nits = d1.MaxFullFrameLuminance;
                    memcpy(d->name, od.DeviceName, sizeof d->name);
                    d->name[31] = 0;
                }
                GPU_RELEASE(o6);
            }
            GPU_RELEASE(o);
        }
        GPU_RELEASE(ad);
    }
    if (!d->found) return;
    /* DisplayConfig: advanced colour supported / enabled and the SDR white level of the path whose source is this output */
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || !np) return;
    DISPLAYCONFIG_PATH_INFO* paths = calloc(np, sizeof *paths);
    DISPLAYCONFIG_MODE_INFO* modes = calloc(nm ? nm : 1, sizeof *modes);
    if (paths && modes && QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths, &nm, modes, NULL) == ERROR_SUCCESS) {
        for (UINT32 i = 0; i < np; i++) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME sn;
            memset(&sn, 0, sizeof sn);
            sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            sn.header.size = sizeof sn;
            sn.header.adapterId = paths[i].sourceInfo.adapterId;
            sn.header.id = paths[i].sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&sn.header) != ERROR_SUCCESS || wcscmp(sn.viewGdiDeviceName, d->name)) continue;
            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO ac;
            memset(&ac, 0, sizeof ac);
            ac.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
            ac.header.size = sizeof ac;
            ac.header.adapterId = paths[i].targetInfo.adapterId;
            ac.header.id = paths[i].targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&ac.header) == ERROR_SUCCESS) d->supported = ac.advancedColorSupported != 0;
            DISPLAYCONFIG_SDR_WHITE_LEVEL wl;
            memset(&wl, 0, sizeof wl);
            wl.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
            wl.header.size = sizeof wl;
            wl.header.adapterId = paths[i].targetInfo.adapterId;
            wl.header.id = paths[i].targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&wl.header) == ERROR_SUCCESS && wl.SDRWhiteLevel) d->sdr_white = wl.SDRWhiteLevel / 1000.0f * 80.0f;
            break;
        }
    }
    free(paths);
    free(modes);
    if (d->enabled) d->supported = 1;
}

static int hd_same(const hdr_disp* a, const hdr_disp* b) {
    return a->found == b->found && a->supported == b->supported && a->enabled == b->enabled && a->mon == b->mon &&
           fabsf(a->max_nits - b->max_nits) < 0.5f && fabsf(a->maxff_nits - b->maxff_nits) < 0.5f &&
           fabsf(a->sdr_white - b->sdr_white) < 0.5f && !wcscmp(a->name, b->name);
}
static void hd_publish(const hdr_disp* d) {
    AcquireSRWLockExclusive(&hd_lock);
    int changed = !hd_same(&HD, d) || !hd_known;
    HD = *d;
    ReleaseSRWLockExclusive(&hd_lock);
    if (!changed) return;
    InterlockedIncrement(&hd_version);
    InterlockedExchange(&hd_known, 1);
    char nm[32];
    WideCharToMultiByte(CP_UTF8, 0, d->name, -1, nm, sizeof nm, NULL, NULL);
    if (!d->found) gpu_log("hdr: the window's display was not found among the outputs: SDR");
    else
        gpu_log("hdr: display %s: %s (peak %.0f nits, full frame %.0f, black %.4f; Windows' SDR content brightness %.0f nits)", nm,
                d->enabled ? "Windows HDR is ON" : d->supported ? "HDR capable, Windows HDR is off" : "no HDR", d->max_nits,
                d->maxff_nits, d->min_nits, d->sdr_white);
}

static DWORD WINAPI hd_main(LPVOID arg) {
    (void)arg;
    IDXGIFactory1* f = NULL;
    HMONITOR mon = NULL;
    DWORD t = GetTickCount();
    for (;;) {
        if (WaitForSingleObject(hd_stop, 500) == WAIT_OBJECT_0) break;
        HMONITOR m = MonitorFromWindow(hd_hwnd, MONITOR_DEFAULTTONEAREST);
        /* a stale factory (displays changed, HDR switched in Windows), another monitor, or every 2 s (Windows' SDR content
         * brightness can change without the factory going stale) */
        if (f && IDXGIFactory1_IsCurrent(f) && m == mon && GetTickCount() - t < 2000) continue;
        t = GetTickCount();
        mon = m;
        hdr_disp d;
        hd_query(hd_hwnd, &f, &d);
        hd_publish(&d);
    }
    GPU_RELEASE(f);
    return 0;
}

/* (any thread) for the Options menu: 0 no information (no window / no GPU renderer), 1 the display has no HDR, 2 HDR capable
 * but Windows' HDR is off, 3 Windows' HDR is on; *paper / *peak: the auto values (nits); *active: HDR is presented now */
static volatile LONG hdr_active_shared;
int gpu_hdr_display(int* paper_auto, int* peak_auto, int* active) {
    if (!hd_known) { if (paper_auto) *paper_auto = 0; if (peak_auto) *peak_auto = 0; if (active) *active = 0; return 0; }
    AcquireSRWLockShared(&hd_lock);
    hdr_disp d = HD;
    ReleaseSRWLockShared(&hd_lock);
    float paper = d.sdr_white >= 80.0f && d.enabled ? d.sdr_white : 200.0f;
    if (paper_auto) *paper_auto = (int)(paper + 0.5f);
    if (peak_auto) *peak_auto = (int)((d.max_nits > paper ? d.max_nits : paper) + 0.5f);
    if (active) *active = (int)hdr_active_shared;
    return !d.found ? 1 : d.enabled ? 3 : d.supported ? 2 : 1;
}

/* ---- render thread -------------------------------------------------------------------------------------------------- */
static struct {
    int active;                  /* presenting HDR now (the swap chain's format and colour space, or the headless HDR target) */
    int fmt;                     /* the active format: 0 HDR10, 1 scRGB */
    float paper, peak;
    LONG seen;                   /* hd_version seen */
    hdr_disp d;
    LONG fail_version;           /* a switch to HDR failed at this display version (not again until it changes) */
    ID3D11Buffer* cb;
    ID3D11Texture2D* comp;       /* the overlay's composite (extended gamma, RGBA16F, back buffer size) */
    ID3D11RenderTargetView* comp_rtv;
    ID3D11ShaderResourceView* comp_srv;
    int comp_w, comp_h;
    ID3D11Texture2D* hoff;       /* headless HDR target (PS2_HDR_HEADLESS) */
    ID3D11RenderTargetView* hoff_rtv;
    int hoff_w, hoff_h, hoff_fmt;
    ID3D11ShaderResourceView* mask[NPICT];   /* per picture: the HUD mask of a modern frame (NULL: all at the paper white) */
    ID3D11ShaderResourceView* next_mask;     /* (gpu_present_hdr_mask: for the next gpu_present_mft_picture) */
    int pass;                    /* 0: the SDR passes; 2: HDR, the vertical pass encodes; 3: HDR into the composite */
    int warned_mid;
    long presents, dumped, dump_seen, tog;
    int tog_on;
    double dump_t0;
} H;

static int hdr_on(void) { return H.active; }

static void hdr_init(void) {
    hdr_env();
    memset(&H, 0, sizeof H);
    if (gpu_rt.cfg.hwnd) {
        hd_hwnd = (HWND)gpu_rt.cfg.hwnd;
        IDXGIFactory1* f = NULL;
        hdr_disp d;
        hd_query(hd_hwnd, &f, &d);   /* (the first present knows the display already) */
        GPU_RELEASE(f);
        hd_publish(&d);
        hd_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
        hd_thread = hd_stop ? CreateThread(NULL, 0, hd_main, NULL, 0, NULL) : NULL;
        if (hd_thread) SetThreadPriority(hd_thread, THREAD_PRIORITY_BELOW_NORMAL);
    }
}

static void hdr_release(void) {
    if (hd_thread) {
        SetEvent(hd_stop);
        WaitForSingleObject(hd_thread, 5000);
        CloseHandle(hd_thread);
        hd_thread = NULL;
    }
    if (hd_stop) CloseHandle(hd_stop);
    hd_stop = NULL;
    GPU_RELEASE(H.cb);
    GPU_RELEASE(H.comp_srv); GPU_RELEASE(H.comp_rtv); GPU_RELEASE(H.comp);
    GPU_RELEASE(H.hoff_rtv); GPU_RELEASE(H.hoff);
    for (int i = 0; i < NPICT; i++) GPU_RELEASE(H.mask[i]);
    GPU_RELEASE(H.next_mask);
    H.active = 0;
    InterlockedExchange(&hdr_active_shared, 0);
}

static DXGI_FORMAT hdr_format(int fmt) { return fmt ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R10G10B10A2_UNORM; }

/* (mft side, render thread) the HUD mask of the picture gpu_present_mft_picture copies next (NULL: none) */
void gpu_present_hdr_mask(ID3D11ShaderResourceView* mask) {
    GPU_RELEASE(H.next_mask);
    H.next_mask = mask;
    if (mask) ID3D11ShaderResourceView_AddRef(mask);
}
/* the picture in slot `slot` was made: its mask (the handed-over one for a modern frame's picture, else none) */
static void hdr_picture_made(int slot, int mft) {
    GPU_RELEASE(H.mask[slot]);
    if (mft) { H.mask[slot] = H.next_mask; H.next_mask = NULL; }
    else GPU_RELEASE(H.next_mask);
}
/* (mft side) modern frames build HUD masks: HDR is presented and the expansion is on */
int gpu_present_hdr_scene(void) { return H.active && HE.scene; }

/* the swap chain to HDR (on) or back to SDR; 1 on success */
static int make_rtv(void);
static int hdr_swapchain(int on) {
    ID3D11DeviceContext_OMSetRenderTargets(gpu_rt.ctx, 0, NULL, NULL);
    GPU_RELEASE(P.rtv);
    ID3D11DeviceContext_Flush(gpu_rt.ctx);
    DXGI_FORMAT f = on ? hdr_format(HE.fmt) : DXGI_FORMAT_R8G8B8A8_UNORM;
    UINT w = P.bb_w > 0 ? (UINT)P.bb_w : 0, h = P.bb_h > 0 ? (UINT)P.bb_h : 0;
    HRESULT hr = IDXGISwapChain1_ResizeBuffers(P.sc, 0, w, h, f, P.sc_flags);
    if (FAILED(hr)) {
        gpu_log("hdr: the swap chain could not change to %s (hr=0x%08lX)", on ? "HDR" : "SDR", (unsigned long)hr);
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) gpu_rt.lost = 1;
        else if (on) IDXGISwapChain1_ResizeBuffers(P.sc, 0, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, P.sc_flags);
        make_rtv();
        return 0;
    }
    DXGI_COLOR_SPACE_TYPE cs = !on ? DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
                             : HE.fmt ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    IDXGISwapChain3* sc3 = NULL;
    int ok = 0;
    if (SUCCEEDED(IDXGISwapChain1_QueryInterface(P.sc, &hdr_IID_IDXGISwapChain3, (void**)&sc3))) {
        UINT sup = 0;
        ok = SUCCEEDED(IDXGISwapChain3_CheckColorSpaceSupport(sc3, cs, &sup)) && (sup & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) &&
             SUCCEEDED(IDXGISwapChain3_SetColorSpace1(sc3, cs));
        GPU_RELEASE(sc3);
    }
    if (!ok && on) {
        gpu_log("hdr: the swap chain cannot present the %s colour space here: SDR", HE.fmt ? "scRGB" : "HDR10");
        IDXGISwapChain1_ResizeBuffers(P.sc, 0, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, P.sc_flags);
        if (SUCCEEDED(IDXGISwapChain1_QueryInterface(P.sc, &hdr_IID_IDXGISwapChain3, (void**)&sc3))) {
            IDXGISwapChain3_SetColorSpace1(sc3, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
            GPU_RELEASE(sc3);
        }
        make_rtv();
        return 0;
    }
    if (!make_rtv()) { gpu_log("hdr: no back buffer after the change"); return 0; }
    return 1;
}

/* (render thread, per present) the HDR decision; switches the swap chain / target when it changes. Returns H.active. */
static int hdr_update(void) {
    hdr_env();
    if (gpu_rt.lost) return H.active;
    LONG v = hd_version;
    if (v != H.seen) {
        AcquireSRWLockShared(&hd_lock);
        H.d = HD;
        ReleaseSRWLockShared(&hd_lock);
        H.seen = v;
    }
    int on = HE.env_on >= 0 ? HE.env_on : (int)hcf_on;
    int want;
    if (P.sc) want = on && (H.d.enabled || HE.force) && H.fail_version != v;
    else want = on && HE.sim && P.off && (!gpu_hdr_ab_on || gpu_hdr_ab_on());   /* (headless measurements) */
    if (HE.toggle > 0 && ++H.tog % HE.toggle == 0) H.tog_on ^= 1;   /* (PS2_HDR_TOGGLE: the switch under stress) */
    if (HE.toggle > 0) want = want && H.tog_on;
    /* brightness: the setting / environment, else Windows' SDR content brightness, else 200 nits; the peak: the setting /
     * environment, else the display's peak; never below the paper white */
    float paper = HE.env_paper > 0 ? HE.env_paper : hcf_paper > 0 ? (float)hcf_paper : P.sc ? (H.d.sdr_white >= 80.0f ? H.d.sdr_white : 200.0f) : HE.sim_paper;
    float peak = HE.env_peak > 0 ? HE.env_peak : hcf_peak > 0 ? (float)hcf_peak : P.sc ? H.d.max_nits : HE.sim_peak;
    if (paper < 40.0f) paper = 40.0f;
    if (peak < paper) peak = paper;
    if (want != H.active) {
        int ok = 1;
        if (P.sc) {
            ok = hdr_swapchain(want);
            if (!ok && want) H.fail_version = v;
        }
        if (ok || !want) {
            H.active = want && ok;
            InterlockedExchange(&hdr_active_shared, H.active);
            if (!H.active) for (int i = 0; i < NPICT; i++) GPU_RELEASE(H.mask[i]);
            if (P.sc || HE.log)
                gpu_log("hdr: %s%s", H.active ? "ON" : "off",
                        H.active ? "" : !on ? " (the setting is off)" : P.sc && !H.d.enabled ? " (Windows HDR is off for this display)" : "");
        }
        H.paper = 0;                     /* (log the values below) */
    }
    if (H.active && (fabsf(paper - H.paper) > 0.5f || fabsf(peak - H.peak) > 0.5f || H.fmt != HE.fmt)) {
        H.paper = paper;
        H.peak = peak;
        H.fmt = HE.fmt;
        gpu_log("hdr: %s, white %.0f nits, highlights up to %.0f nits (expansion %s, knee %.2f, curve %.2f)", HE.fmt ? "scRGB" : "HDR10",
                paper, peak, HE.scene ? "on" : "off", HE.knee, HE.pw);
    }
    return H.active;
}

/* after a window resize (ResizeBuffers keeps the format): the colour space again */
static void hdr_resized(void) {
    if (!H.active || !P.sc) return;
    IDXGISwapChain3* sc3 = NULL;
    if (SUCCEEDED(IDXGISwapChain1_QueryInterface(P.sc, &hdr_IID_IDXGISwapChain3, (void**)&sc3))) {
        IDXGISwapChain3_SetColorSpace1(sc3, HE.fmt ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
        GPU_RELEASE(sc3);
    }
}

/* shaders/present.hlsl hdr_cb */
static void hdr_bind(int extended) {
    if (!H.cb) {
        D3D11_BUFFER_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.ByteWidth = 32;
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(ID3D11Device_CreateBuffer(gpu_rt.dev, &bd, NULL, &H.cb))) return;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(gpu_rt.ctx, (ID3D11Resource*)H.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float* f = m.pData;
        uint32_t* u = m.pData;
        f[0] = H.fmt ? H.paper / 80.0f : H.paper / 10000.0f;
        f[1] = HE.scene ? H.peak / H.paper - 1.0f : 0.0f;
        f[2] = HE.knee;
        f[3] = HE.pw;
        f[4] = HE.satw;
        u[5] = (extended ? 1u : 0u) | (H.fmt ? 0u : 2u) | (HE.srgb ? 4u : 0u) | (HE.dbg ? 8u : 0u);
        /* the knee as a picture value (a pixel whose brightest channel is below it is never expanded) */
        f[6] = HE.srgb ? (HE.knee <= 0.0031308f ? HE.knee * 12.92f : 1.055f * powf(HE.knee, 1.0f / 2.4f) - 0.055f) : powf(HE.knee, 1.0f / 2.2f);
        f[7] = 0.0f;
        ID3D11DeviceContext_Unmap(gpu_rt.ctx, (ID3D11Resource*)H.cb, 0);
    }
    ID3D11DeviceContext_PSSetConstantBuffers(gpu_rt.ctx, 2, 1, &H.cb);
    ID3D11ShaderResourceView* mk = extended ? H.mask[P.cur] : NULL;
    ID3D11DeviceContext_PSSetShaderResources(gpu_rt.ctx, 1, 1, &mk);
}

static int hdr_comp(int w, int h) {
    if (H.comp && H.comp_w == w && H.comp_h == h) return 1;
    GPU_RELEASE(H.comp_srv); GPU_RELEASE(H.comp_rtv); GPU_RELEASE(H.comp);
    H.comp_w = H.comp_h = 0;
    H.comp = tex_create_fmt(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0);
    if (!H.comp || FAILED(ID3D11Device_CreateRenderTargetView(gpu_rt.dev, (ID3D11Resource*)H.comp, NULL, &H.comp_rtv)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(gpu_rt.dev, (ID3D11Resource*)H.comp, NULL, &H.comp_srv))) {
        GPU_RELEASE(H.comp_srv); GPU_RELEASE(H.comp_rtv); GPU_RELEASE(H.comp);
        return 0;
    }
    H.comp_w = w;
    H.comp_h = h;
    return 1;
}

/* the headless HDR target (PS2_HDR_HEADLESS): the offscreen target's size in the HDR format */
static ID3D11RenderTargetView* hdr_headless_rtv(void) {
    if (H.hoff && H.hoff_w == P.bb_w && H.hoff_h == P.bb_h && H.hoff_fmt == HE.fmt) return H.hoff_rtv;
    GPU_RELEASE(H.hoff_rtv); GPU_RELEASE(H.hoff);
    H.hoff = tex_create_fmt(P.bb_w, P.bb_h, hdr_format(HE.fmt), D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0);
    if (!H.hoff || FAILED(ID3D11Device_CreateRenderTargetView(gpu_rt.dev, (ID3D11Resource*)H.hoff, NULL, &H.hoff_rtv))) {
        GPU_RELEASE(H.hoff);
        return NULL;
    }
    H.hoff_w = P.bb_w;
    H.hoff_h = P.bb_h;
    H.hoff_fmt = HE.fmt;
    return H.hoff_rtv;
}

/* ---- PS2_HDR_DUMP: HDR presents as numbers (blocking read-backs: a measuring tool) ------------------------------------ */
static float hdr_half(uint16_t h) {
    uint32_t s = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 31, m = h & 1023, f;
    if (!e) { if (!m) f = s; else { e = 113; while (!(m & 1024)) { m <<= 1; e--; } f = s | e << 23 | (m & 1023) << 13; } }
    else if (e == 31) f = s | 0x7F800000u | m << 13;
    else f = s | (e + 112) << 23 | m << 13;
    float r;
    memcpy(&r, &f, 4);
    return r;
}
static float hdr_pq_nits(float v) {      /* ST 2084 inverse: code value 0..1 -> nits */
    float p = powf(v, 1.0f / 78.84375f);
    float n = p - 0.8359375f;
    if (n < 0) n = 0;
    return 10000.0f * powf(n / (18.8515625f - 18.6875f * p), 1.0f / 0.1593017578125f);
}
static ID3D11Texture2D* hdr_stage(ID3D11Resource* src, D3D11_TEXTURE2D_DESC* td) {
    ID3D11Texture2D_GetDesc((ID3D11Texture2D*)src, td);
    D3D11_TEXTURE2D_DESC sd = *td;
    sd.MipLevels = 1; sd.ArraySize = 1; sd.SampleDesc.Count = 1; sd.SampleDesc.Quality = 0;
    sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sd.MiscFlags = 0;
    if (sd.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS) sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    ID3D11Texture2D* st = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(gpu_rt.dev, &sd, NULL, &st))) return NULL;
    ID3D11DeviceContext_CopySubresourceRegion(gpu_rt.ctx, (ID3D11Resource*)st, 0, 0, 0, 0, src, 0, NULL);
    return st;
}
static void fit_aspect(int cw, int ch, int aw, int ah, int* x, int* y, int* w, int* h);
static void present_resample(ID3D11RenderTargetView* rtv, int x, int y, int lw, int lh, int scaler);
static void hdr_dump(ID3D11RenderTargetView* out, int aw, int ah, int scaler) {
    if (!HE.dump || H.dumped >= HE.dump_n) return;
    if ((double)P.st.vblank < HE.dump_at || H.dump_seen++ % HE.dump_stride) return;   /* (from VBlank <at> on) */
    char path[600];
    int n = (int)H.dumped++;
    /* the same picture presented as SDR would (the SDR passes into an RGBA8 target of the output's size): out_<n>.ppm */
    ID3D11Texture2D* sdr = tex_create_fmt(P.bb_w, P.bb_h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET, D3D11_USAGE_DEFAULT, 0);
    ID3D11RenderTargetView* srtv = NULL;
    if (sdr && SUCCEEDED(ID3D11Device_CreateRenderTargetView(gpu_rt.dev, (ID3D11Resource*)sdr, NULL, &srtv))) {
        static const float black[4] = { 0, 0, 0, 1 };
        ID3D11DeviceContext_ClearRenderTargetView(gpu_rt.ctx, srtv, black);
        if (P.have) {
            int x, y, lw, lh;
            fit_aspect(P.bb_w, P.bb_h, aw, ah, &x, &y, &lw, &lh);
            present_resample(srtv, x, y, lw, lh, scaler);
        }
        if (overlay_d3d11_draw && (!overlay_d3d11_active || overlay_d3d11_active()))   /* (the Options menu / counter too) */
            overlay_d3d11_draw(gpu_rt.dev, gpu_rt.ctx, srtv, P.bb_w, P.bb_h);
        D3D11_TEXTURE2D_DESC sdd;
        ID3D11Texture2D* st = hdr_stage((ID3D11Resource*)sdr, &sdd);
        D3D11_MAPPED_SUBRESOURCE sm;
        if (st && SUCCEEDED(ID3D11DeviceContext_Map(gpu_rt.ctx, (ID3D11Resource*)st, 0, D3D11_MAP_READ, 0, &sm))) {
            snprintf(path, sizeof path, "%s/out_%04d.ppm", HE.dump, n);
            FILE* f = fopen(path, "wb");
            uint8_t* line = malloc((size_t)P.bb_w * 3);
            if (f && line) {
                fprintf(f, "P6\n%d %d\n255\n", P.bb_w, P.bb_h);
                for (int y = 0; y < P.bb_h; y++) {
                    const uint8_t* row = (const uint8_t*)sm.pData + (size_t)y * sm.RowPitch;
                    for (int x = 0; x < P.bb_w; x++) { line[x * 3] = row[x * 4]; line[x * 3 + 1] = row[x * 4 + 1]; line[x * 3 + 2] = row[x * 4 + 2]; }
                    fwrite(line, 3, (size_t)P.bb_w, f);
                }
            }
            if (f) fclose(f);
            free(line);
            ID3D11DeviceContext_Unmap(gpu_rt.ctx, (ID3D11Resource*)st, 0);
        }
        GPU_RELEASE(st);
    }
    GPU_RELEASE(srtv);
    GPU_RELEASE(sdr);
    /* the presented HDR picture -> nits (BT.709 primaries), PFM (bottom-up rows) */
    ID3D11Resource* r = NULL;
    ID3D11RenderTargetView_GetResource(out, &r);
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D* st = r ? hdr_stage(r, &td) : NULL;
    D3D11_MAPPED_SUBRESOURCE m;
    if (st && SUCCEEDED(ID3D11DeviceContext_Map(gpu_rt.ctx, (ID3D11Resource*)st, 0, D3D11_MAP_READ, 0, &m))) {
        int w = (int)td.Width, h = (int)td.Height;
        float* px = malloc((size_t)w * h * 12);
        if (px) {
            static const float inv[9] = { 1.660491f, -0.587641f, -0.072850f, -0.124550f, 1.132900f, -0.008349f, -0.018151f, -0.100579f, 1.118730f };
            for (int y = 0; y < h; y++) {
                const uint8_t* row = (const uint8_t*)m.pData + (size_t)y * m.RowPitch;
                float* o = px + (size_t)(h - 1 - y) * w * 3;
                for (int x = 0; x < w; x++) {
                    float c[3];
                    if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                        const uint16_t* s = (const uint16_t*)row + x * 4;
                        for (int k = 0; k < 3; k++) c[k] = hdr_half(s[k]) * 80.0f;
                    } else {
                        uint32_t v = ((const uint32_t*)row)[x];
                        float b[3] = { hdr_pq_nits((float)(v & 1023) / 1023.0f), hdr_pq_nits((float)(v >> 10 & 1023) / 1023.0f),
                                       hdr_pq_nits((float)(v >> 20 & 1023) / 1023.0f) };
                        for (int k = 0; k < 3; k++) c[k] = inv[k * 3] * b[0] + inv[k * 3 + 1] * b[1] + inv[k * 3 + 2] * b[2];
                    }
                    o[x * 3] = c[0]; o[x * 3 + 1] = c[1]; o[x * 3 + 2] = c[2];
                }
            }
            snprintf(path, sizeof path, "%s/hdr_%04d.pfm", HE.dump, n);
            FILE* f = fopen(path, "wb");
            if (f) {
                fprintf(f, "PF\n%d %d\n-1.0\n", w, h);
                fwrite(px, 12, (size_t)w * h, f);
                fclose(f);
            }
            free(px);
        }
        ID3D11DeviceContext_Unmap(gpu_rt.ctx, (ID3D11Resource*)st, 0);
    }
    GPU_RELEASE(st);
    GPU_RELEASE(r);
    /* the picture (SDR values, the picture's size: PPM) and its HUD mask (PGM, 255 = HUD) */
    if (P.have) {
        ID3D11Resource* rs[2] = { (ID3D11Resource*)P.pict[P.cur], NULL };
        if (H.mask[P.cur]) ID3D11ShaderResourceView_GetResource(H.mask[P.cur], &rs[1]);
        for (int k = 0; k < 2; k++) {
            if (!rs[k]) continue;
            ID3D11Texture2D* s2 = hdr_stage(rs[k], &td);
            if (s2 && SUCCEEDED(ID3D11DeviceContext_Map(gpu_rt.ctx, (ID3D11Resource*)s2, 0, D3D11_MAP_READ, 0, &m))) {
                int w = P.cur_w, h = P.cur_h, c = k ? 1 : 3;
                snprintf(path, sizeof path, "%s/%s_%04d.%s", HE.dump, k ? "mask" : "sdr", n, k ? "pgm" : "ppm");
                FILE* f = fopen(path, "wb");
                uint8_t* line = malloc((size_t)w * 3);
                if (f && line) {
                    fprintf(f, "P%d\n%d %d\n255\n", k ? 5 : 6, w, h);
                    for (int y = 0; y < h; y++) {
                        const uint8_t* row = (const uint8_t*)m.pData + (size_t)y * m.RowPitch;
                        for (int x = 0; x < w; x++) {
                            if (k) line[x] = row[x];
                            else { line[x * 3] = row[x * 4]; line[x * 3 + 1] = row[x * 4 + 1]; line[x * 3 + 2] = row[x * 4 + 2]; }
                        }
                        fwrite(line, (size_t)c, (size_t)w, f);
                    }
                }
                if (f) fclose(f);
                free(line);
                ID3D11DeviceContext_Unmap(gpu_rt.ctx, (ID3D11Resource*)s2, 0);
            }
            GPU_RELEASE(s2);
            if (k) GPU_RELEASE(rs[k]);
        }
    }
    snprintf(path, sizeof path, "%s/hdr_%04d.txt", HE.dump, n);
    FILE* f = fopen(path, "w");
    if (f) {
        fprintf(f, "vblank %u format %s paper %.1f peak %.1f knee %.3f pow %.3f satw %.3f eotf %s scene %d mask %d picture %dx%d\n",
                P.st.vblank, H.fmt ? "scrgb" : "hdr10", H.paper, H.peak, HE.knee, HE.pw, HE.satw, HE.srgb ? "srgb" : "gamma2.2", HE.scene,
                H.mask[P.cur] != NULL, P.cur_w, P.cur_h);
        fclose(f);
    }
}
