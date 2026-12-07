/* User settings file (sly2.ini), its environment overrides and the typed option table. See settings.h and
 * notes/settings.md. */
#include "settings.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

ps2_settings_t ps2_settings = {
    .aspect_w = 16, .aspect_h = 9, .renderer_gpu = 1, .internal_scale = SETTINGS_SCALE_AUTO,
    .motion_blur = -1, .flicker_filter = -1, .interlacing = -1,
    .preset = SETTINGS_PRESET_BALANCED, .auto_max = SETTINGS_SCALE_AUTO_MAX,
    .vol_master = 100, .vol_music = 100, .vol_effects = 100, .audio_background = 1,
    .frame_rate = 60, .render_scale = 100, .renderer_modern = 1, .msaa = SETTINGS_MSAA_4X,   /* (r2-m8: Balanced) */
    .lighting_enhanced = 1,              /* (light: Balanced) */
    .textures_enhanced = 1,              /* (tex: Balanced) */
    .hdr = 1,                            /* (hdr: only while Windows' HDR is on for the game's display) */
    .intro_skip = 1,                     /* (fastload) straight to the title screen */
};
const char* const settings_scaler_names[SETTINGS_SCALER_N] = { "auto", "point", "box", "lanczos", "catmull-rom", "bilinear" };
const char* const settings_preset_names[SETTINGS_PRESET_N] = { "original", "low", "medium", "high", "ultra", "custom" };
volatile long settings_serial;

/* ---- the option table ---------------------------------------------------------------------------- */

static const char* const n_hud[] = { "edges", "centered" };
static const char* const n_renderer[] = { "software", "gpu" };
const char* const settings_pacing_names[SETTINGS_PACING_N] = { "auto", "vrr", "display", "paced", "immediate" };   /* (pc-pacing) */
const char* const settings_vsync_names[SETTINGS_VSYNC_N] = { "on", "off", "adaptive" };
#define n_pacing settings_pacing_names
static const char* const n_outlines[] = { "ps2", "thin" };
static const char* const n_filters[] = { "modern", "faithful" };
static const char* const n_fullscreen[] = { "off", "on", "exclusive" };
static const char* const n_mode[] = { "windowed", "borderless", "fullscreen" };   /* (pc-polish) [display] mode */
static const char* const n_speakers[] = { "stereo", "mono", "surround" };
static const char* const n_rmode[] = { "reference", "modern" };   /* (r2-m1) */
static const char* const n_msaa[] = { "off", "2x", "4x", "8x" };  /* (r2-m8) */
static const char* const n_lighting[] = { "original", "enhanced" };   /* (light) */
static const char* const n_textures[] = { "original", "enhanced" };   /* (tex) */
static const char* const n_look[] = { "faithful", "retro", "reimagined" };   /* (menu) */
static const char* const n_intro[] = { "show", "skip" };   /* (fastload) */
static const char* const n_taa[] = { "off", "on" };   /* (upscale) */

#define OFF(f) ((int)offsetof(ps2_settings_t, f))
#define BOOL_(sec, key, f, flags, apply, def) { sec, key, SET_BOOL, flags, apply, OFF(f), 0, 1, def, NULL, NULL, NULL }
#define ENUM_(sec, key, f, flags, apply, names, n, def, aliases, env) \
    { sec, key, SET_ENUM, flags, apply, OFF(f), 0, (n) - 1, def, names, aliases, env }
#define INT_(sec, key, f, flags, apply, lo, hi, def, words, env) { sec, key, SET_INT, flags, apply, OFF(f), lo, hi, def, NULL, words, env }
#define TRI_(sec, key, f) { sec, key, SET_TRI, SET_LIVE | SET_PRESET, SET_APPLY_GFX, OFF(f), -1, 1, -1, NULL, NULL, NULL }

static const settings_opt opts[] = {
    /* (pc-polish) the display mode (was [window] fullscreen) and Fullscreen's resolution: staged by the menu (Apply) */
    /* (pc-menu2) borderless by default: the monitor's own resolution and refresh (no mode change) */
    ENUM_("display", "mode", win_fullscreen, SET_LIVE | SET_STAGED, SET_APPLY_WINDOW, n_mode, 3, 1,
          "off=0|window=0|on=1|exclusive=2|0=0|1=1|2=2|true=1|false=0|yes=1|no=0", NULL),
    { "display", "resolution", SET_RES, SET_LIVE | SET_STAGED, SET_APPLY_WINDOW, OFF(fullscreen_res), 0, 0, 0, NULL, NULL, NULL },
    { "display", "aspect", SET_ASPECT, SET_LIVE, SET_APPLY_DISPLAY, OFF(aspect_w), 0, 0, 16 << 16 | 9, NULL, NULL, "PS2_ASPECT" },
    ENUM_("display", "hud", hud_centered, SET_LIVE, SET_APPLY_DISPLAY, n_hud, 2, 0, "centred=1", "PS2_HUD"),
    INT_("display", "monitor", monitor, SET_LIVE | SET_STAGED, SET_APPLY_WINDOW, 0, 16, 0, NULL, NULL),
    /* (pc-pacing) display_mode.c: applied when the window next goes fullscreen (or is activated fullscreen) */
    INT_("display", "fullscreen_refresh", fullscreen_refresh, SET_LIVE, SET_APPLY_NONE, 0, 1000, 0, "desktop=0|auto=-1", NULL),
    /* (pc-fps) frame_rate.c: the game loop's rate; live */
    INT_("display", "frame_rate", frame_rate, SET_LIVE, SET_APPLY_FRAME_RATE, 30, 1000, 60, "unlimited=-1|display=-2|uncapped=-1",
         "PS2_FRAME_RATE"),
    /* (hdr) HDR output (runtime/gpu/gpu_hdr.h): on while Windows' HDR is on for the game's display; the brightness of white
     * and of the brightest highlights in nits (auto: Windows' SDR content brightness / the display's peak) */
    { "display", "hdr", SET_BOOL, SET_LIVE | SET_GPU, SET_APPLY_GFX, OFF(hdr), 0, 1, 1, NULL, NULL, "PS2_HDR" },
    INT_("display", "hdr_paper_white", hdr_paper, SET_LIVE | SET_GPU, SET_APPLY_GFX, 80, 500, 0, "auto=0", "PS2_HDR_PAPER"),
    INT_("display", "hdr_peak", hdr_peak, SET_LIVE | SET_GPU, SET_APPLY_GFX, 300, 10000, 0, "auto=0", "PS2_HDR_PEAK"),
    /* (menu) old names: performance / balanced / quality (read, rewritten by settings_migrate_text); original / ps2 is the
     * Retro look now (settings_parse) */
    ENUM_("graphics", "preset", preset, SET_LIVE, SET_APPLY_GFX, settings_preset_names, SETTINGS_PRESET_N,
          SETTINGS_PRESET_MEDIUM, "ps2=0|performance=1|balanced=2|quality=3", NULL),
    /* (menu) the look: retro (the original look over the player's own options: settings_set_look) | faithful | reimagined */
    ENUM_("graphics", "look", look, SET_LIVE, SET_APPLY_GFX, n_look, SETTINGS_LOOK_N, SETTINGS_LOOK_FAITHFUL,
          "original=1|ps2=1|modern=0", NULL),
    ENUM_("graphics", "renderer", renderer_gpu, SET_LIVE | SET_STAGED, SET_APPLY_RENDERER, n_renderer, 2, 1, "sw=0|hw=1|d3d11=1",
          "PS2_GS_BACKEND"),
    ENUM_("graphics", "pacing", pacing, SET_LIVE | SET_GPU, SET_APPLY_PACING, n_pacing, SETTINGS_PACING_N, SETTINGS_PACING_AUTO,
          "vsync=0|tearing=1", "PS2_GS_PACING"),
    ENUM_("graphics", "vsync", vsync, SET_LIVE | SET_GPU, SET_APPLY_PACING, settings_vsync_names, SETTINGS_VSYNC_N, SETTINGS_VSYNC_ON,
          NULL, "PS2_GS_VSYNC"),   /* (pc-pacing) */
    /* (pc-polish) the render scale, relative to the output (replaces internal_scale + auto_max) */
    { "graphics", "render_scale", SET_SCALE, SET_LIVE | SET_PRESET | SET_GPU, SET_APPLY_GFX, OFF(render_scale), 0, 0, 100,
      NULL, NULL, "PS2_GS_SCALE" },
    /* (r2-m8) multisampling of modern frames */
    ENUM_("graphics", "msaa", msaa, SET_LIVE | SET_PRESET | SET_GPU, SET_APPLY_GFX, n_msaa, SETTINGS_MSAA_N, SETTINGS_MSAA_4X,
          "1x=0|none=0|0=0|1=0|2=1|4=2|8=3", NULL),
    /* (upscale) temporal anti-aliasing of modern frames (gpu_taa.h; PS2_TAA=0|1 overrides it in the renderer) */
    ENUM_("graphics", "taa", taa, SET_LIVE | SET_GPU, SET_APPLY_GFX, n_taa, 2, 0, "0=0|1=1|false=0|true=1|no=0|yes=1|temporal=1", NULL),
    /* (light) Enhanced lighting of modern frames (gpu_light.h; PS2_LIGHT=0|1 overrides it in the renderer) */
    ENUM_("graphics", "lighting", lighting_enhanced, SET_LIVE | SET_PRESET | SET_GPU, SET_APPLY_GFX, n_lighting, 2, 1,
          "off=0|on=1|0=0|1=1|ps2=0|modern=1", NULL),
    /* (tex) Enhanced textures of modern frames (gpu_tex.h; PS2_TEX=0|1 overrides it in the renderer) */
    ENUM_("graphics", "textures", textures_enhanced, SET_LIVE | SET_PRESET | SET_GPU, SET_APPLY_GFX, n_textures, 2, 1,
          "off=0|on=1|0=0|1=1|ps2=0|modern=1|hd=1", NULL),
    /* old keys: read and migrated (settings_migrate_text), never written */
    INT_("graphics", "internal_scale", internal_scale, SET_LEGACY | SET_LIVE | SET_GPU, SET_APPLY_GFX, 1, 8, SETTINGS_SCALE_AUTO,
         "auto=0|native=-1", NULL),
    INT_("graphics", "auto_max", auto_max, SET_LEGACY | SET_LIVE | SET_GPU, SET_APPLY_GFX, 1, 8, SETTINGS_SCALE_AUTO_MAX, NULL, NULL),
    ENUM_("graphics", "outlines", outlines_thin, SET_LIVE | SET_PRESET | SET_GPU, SET_APPLY_GFX, n_outlines, 2, 0, NULL, NULL),
    ENUM_("graphics", "filters", filters_faithful, SET_LIVE | SET_PRESET, SET_APPLY_GFX, n_filters, 2, 0, NULL, NULL),
    TRI_("graphics", "motion_blur", motion_blur),
    TRI_("graphics", "flicker_filter", flicker_filter),
    TRI_("graphics", "interlacing", interlacing),
    ENUM_("graphics", "scaler", scaler, SET_LIVE | SET_PRESET | SET_GPU, SET_APPLY_GFX, settings_scaler_names, SETTINGS_SCALER_N,
          SETTINGS_SCALER_AUTO, "catmull=4", "PS2_GS_SCALER"),
    /* (r2-m1) the modern renderer (runtime/r2, notes/modern-renderer.md): read every frame by r2_capture.c (live).
     * Environment: PS2_R2=off|hybrid|bracket (r2_capture.c). (r2-m8) part of the presets, modern by default */
    ENUM_("graphics", "renderer_mode", renderer_modern, SET_LIVE | SET_PRESET | SET_GPU, SET_APPLY_GFX, n_rmode, 2, 1,
          "exact=0|original=0|off=0|r2=1|on=1", NULL),
    INT_("audio", "master", vol_master, SET_LIVE, SET_APPLY_AUDIO, 0, 100, 100, NULL, NULL),
    INT_("audio", "music", vol_music, SET_LIVE, SET_APPLY_AUDIO, 0, 100, 100, NULL, NULL),
    INT_("audio", "effects", vol_effects, SET_LIVE, SET_APPLY_AUDIO, 0, 100, 100, NULL, NULL),
    BOOL_("audio", "background", audio_background, SET_LIVE, SET_APPLY_AUDIO, 1),
    /* (pc-polish) the game's own options (its Options page's items, now in the PC Options menu: menu_game.c) */
    ENUM_("audio", "speakers", game_speakers, SET_LIVE, SET_APPLY_GAME, n_speakers, 3, SETTINGS_SPEAKERS_STEREO, NULL, NULL),
    { "game", "disc", SET_STRING, SET_STATE, SET_APPLY_NONE, OFF(disc), 0, 0, 0, NULL, NULL, NULL },
    BOOL_("game", "invert_binocucom", game_invert_binocucom, SET_LIVE, SET_APPLY_GAME, 0),
    BOOL_("game", "invert_turret", game_invert_turret, SET_LIVE, SET_APPLY_GAME, 0),
    /* (fastload) the start-up: skip the legal screen and the opening (runtime/intro.c) */
    ENUM_("game", "intro", intro_skip, SET_LIVE, SET_APPLY_NONE, n_intro, 2, 1, "on=0|off=1|full=0|title=1", "PS2_INTRO"),
    ENUM_("window", "fullscreen", win_fullscreen, SET_LEGACY | SET_LIVE, SET_APPLY_WINDOW, n_fullscreen, 3, 1,
          "borderless=1|1=1|true=1|yes=1|0=0|false=0|no=0", NULL),
    BOOL_("window", "show_fps", show_fps, SET_LIVE, SET_APPLY_WINDOW, 0),
    INT_("window", "x", win_x, SET_STATE, SET_APPLY_NONE, -100000, 100000, 0, NULL, NULL),
    INT_("window", "y", win_y, SET_STATE, SET_APPLY_NONE, -100000, 100000, 0, NULL, NULL),
    INT_("window", "width", win_w, SET_STATE, SET_APPLY_NONE, 100, 100000, 0, NULL, NULL),
    INT_("window", "height", win_h, SET_STATE, SET_APPLY_NONE, 100, 100000, 0, NULL, NULL),
    BOOL_("window", "maximized", win_maximized, SET_STATE, SET_APPLY_NONE, 0),
    /* (pc-menu2) the defaults the file was written with (settings_migrate_defaults); templates write SETTINGS_VERSION */
    INT_("settings", "version", ini_version, SET_STATE, SET_APPLY_NONE, 0, 1000, 0, NULL, NULL),
};
#define NOPTS ((int)(sizeof opts / sizeof opts[0]))
/* the env name of show_fps is special (any nonzero number), so it is handled in settings_load */

int settings_count(void) { return NOPTS; }
const settings_opt* settings_opt_at(int i) { return i >= 0 && i < NOPTS ? &opts[i] : NULL; }

int settings_find(const char* section, const char* key) {
    for (int i = 0; i < NOPTS; i++)
        if (!_stricmp(opts[i].section, section) && !_stricmp(opts[i].key, key)) return i;
    return -1;
}

static int* field(ps2_settings_t* s, int i) { return (int*)((char*)s + opts[i].offset); }

int settings_get(const ps2_settings_t* s, int i) {
    if (i < 0 || i >= NOPTS || opts[i].type == SET_STRING) return 0;
    const int* f = (const int*)((const char*)s + opts[i].offset);
    if (opts[i].type == SET_ASPECT) return f[0] << 16 | (f[1] & 0xFFFF);
    return *f;
}

void settings_put(ps2_settings_t* s, int i, int v) {
    if (i < 0 || i >= NOPTS || opts[i].type == SET_STRING) return;
    int* f = field(s, i);
    if (opts[i].type == SET_ASPECT) { f[0] = v >> 16; f[1] = v & 0xFFFF; return; }
    *f = v;
}

/* "name=value|name=value": the value of word w (1), or 0 */
static int alias_lookup(const char* aliases, const char* w, int* v) {
    if (!aliases) return 0;
    for (const char* p = aliases; *p;) {
        const char* eq = strchr(p, '=');
        const char* bar = strchr(p, '|');
        if (!eq) break;
        if ((size_t)(eq - p) == strlen(w) && !_strnicmp(p, w, (size_t)(eq - p))) { *v = atoi(eq + 1); return 1; }
        if (!bar) break;
        p = bar + 1;
    }
    return 0;
}

/* the word of value v in aliases (the first one), or NULL */
static const char* alias_word(const char* aliases, int v, char* buf, size_t cap) {
    if (!aliases) return NULL;
    for (const char* p = aliases; *p;) {
        const char* eq = strchr(p, '=');
        const char* bar = strchr(p, '|');
        if (!eq) break;
        if (atoi(eq + 1) == v && (size_t)(eq - p) < cap) {
            memcpy(buf, p, (size_t)(eq - p));
            buf[eq - p] = 0;
            if (!isdigit((unsigned char)buf[0])) return buf;
        }
        if (!bar) break;
        p = bar + 1;
    }
    return NULL;
}

int settings_valid(int i, int v) {
    if (i < 0 || i >= NOPTS) return 0;
    const settings_opt* o = &opts[i];
    char w[32];
    switch (o->type) {
    case SET_BOOL: return v == 0 || v == 1;
    case SET_TRI: return v >= -1 && v <= 1;
    case SET_ENUM: return v >= o->lo && v <= o->hi;
    case SET_INT: return (v >= o->lo && v <= o->hi) || alias_word(o->aliases, v, w, sizeof w) != NULL;
    case SET_ASPECT: {
        int aw = v >> 16, ah = v & 0xFFFF;
        return aw > 0 && ah > 0 && aw >= ah && aw <= 4 * ah;
    }
    case SET_SCALE: return (v >= 0 && v <= 8) || settings_rs_is_pct(v);
    case SET_RES: {
        int rw = (v >> 16) & 0x7FFF, rh = v & 0xFFFF;
        return v == 0 || (v > 0 && rw >= 320 && rh >= 200 && rw <= 16384 && rh <= 16384);
    }
    default: return 0;
    }
}

/* ---- the render scale (pc-polish) ----------------------------------------------------------------------- */

int settings_scale_for(int rs, int out_h) {
    if (out_h <= 0) out_h = 1080;
    if (rs == SETTINGS_RS_ORIGINAL) return 1;
    if (rs >= 2 && rs <= 8) return rs;
    int pct = rs == SETTINGS_RS_AUTO ? 100 : settings_rs_is_pct(rs) ? rs : 100;
    double rows = (double)pct * out_h / 100.0;
    int n = (int)ceil(rows / 448.0 - 0.1);       /* the smallest N with 448 N rows >= 90 % of a row's worth below the target */
    return n < 1 ? 1 : n > 8 ? 8 : n;
}

int settings_rs_from_internal(int internal_scale) {
    if (internal_scale == SETTINGS_SCALE_AUTO) return SETTINGS_RS_AUTO;
    if (internal_scale == SETTINGS_SCALE_NATIVE) return 100;
    if (internal_scale >= 1 && internal_scale <= 8) return internal_scale;   /* (1 = original) */
    return SETTINGS_RS_AUTO;
}

const char* settings_value_text(int i, int v, char* buf, size_t cap) {
    const settings_opt* o = settings_opt_at(i);
    if (!o || !cap) return "";
    buf[0] = 0;
    switch (o->type) {
    case SET_BOOL: snprintf(buf, cap, "%s", v ? "on" : "off"); break;
    case SET_TRI: snprintf(buf, cap, "%s", v < 0 ? "preset" : v ? "on" : "off"); break;
    case SET_ENUM: snprintf(buf, cap, "%s", v >= o->lo && v <= o->hi ? o->names[v] : o->names[0]); break;
    case SET_INT: {
        char w[32];
        const char* word = alias_word(o->aliases, v, w, sizeof w);
        if (word) snprintf(buf, cap, "%s", word);
        else snprintf(buf, cap, "%d", v);
        break;
    }
    case SET_ASPECT: {                   /* (stored reduced; written as people name them: 16:10, 21:9) */
        int w = v >> 16, h = v & 0xFFFF;
        if (w == 8 && h == 5) { w = 16; h = 10; }
        else if (w == 7 && h == 3) { w = 21; h = 9; }
        snprintf(buf, cap, "%d:%d", w, h);
        break;
    }
    case SET_SCALE:
        if (v == SETTINGS_RS_AUTO) snprintf(buf, cap, "auto");
        else if (v == SETTINGS_RS_ORIGINAL) snprintf(buf, cap, "original");
        else if (v >= 2 && v <= 8) snprintf(buf, cap, "%dx", v);
        else snprintf(buf, cap, "%d%%", v);
        break;
    case SET_RES:
        if (v == 0) snprintf(buf, cap, "desktop");
        else snprintf(buf, cap, "%dx%d", (v >> 16) & 0x7FFF, v & 0xFFFF);
        break;
    default: break;
    }
    return buf;
}

/* render_scale: auto | original | native (= 100%) | 1x..8x | 25..400 with or without % */
static int parse_scale(const char* t, int* v) {
    if (!_stricmp(t, "auto")) { *v = SETTINGS_RS_AUTO; return 1; }
    if (!_stricmp(t, "original") || !_stricmp(t, "ps2")) { *v = SETTINGS_RS_ORIGINAL; return 1; }
    if (!_stricmp(t, "native")) { *v = 100; return 1; }
    char* end;
    long n = strtol(t, &end, 10);
    if (end == t) return 0;
    while (*end == ' ') end++;
    if ((*end == 'x' || *end == 'X') && !end[1]) {
        if (n < 1 || n > 8) return 0;
        *v = (int)n;                             /* (1x = original) */
        return 1;
    }
    if (*end == '%') end++;
    if (*end || n < SETTINGS_RS_PCT_MIN || n > SETTINGS_RS_PCT_MAX) return 0;
    *v = (int)n;
    return 1;
}

/* a resolution: desktop | WxH (also "W x H", "W*H") */
static int parse_res(const char* t, int* v) {
    if (!_stricmp(t, "desktop") || !_stricmp(t, "auto") || !_stricmp(t, "native")) { *v = 0; return 1; }
    char* end;
    long w = strtol(t, &end, 10);
    if (end == t) return 0;
    while (*end == ' ') end++;
    if (*end != 'x' && *end != 'X' && *end != '*') return 0;
    const char* q = end + 1;
    long h = strtol(q, &end, 10);
    if (end == q) return 0;
    while (*end == ' ') end++;
    if (*end || w < 320 || h < 200 || w > 16384 || h > 16384) return 0;
    *v = (int)(w << 16 | h);
    return 1;
}

static int parse_bool(const char* v, int* out) {
    static const char* yes[] = { "on", "1", "true", "yes" };
    static const char* no[] = { "off", "0", "false", "no" };
    for (int i = 0; i < 4; i++) {
        if (!_stricmp(v, yes[i])) { *out = 1; return 1; }
        if (!_stricmp(v, no[i])) { *out = 0; return 1; }
    }
    return 0;
}

static int parse_int(const char* v, long lo, long hi, int* out) {
    char* end;
    long n = strtol(v, &end, 10);
    if (end == v || *end || n < lo || n > hi) return 0;
    *out = (int)n;
    return 1;
}

int settings_parse_value(int i, const char* text, int* v) {
    const settings_opt* o = settings_opt_at(i);
    if (!o) return 0;
    switch (o->type) {
    case SET_BOOL: return parse_bool(text, v);
    case SET_TRI:
        if (!_stricmp(text, "preset") || !*text) { *v = -1; return 1; }
        return parse_bool(text, v);
    case SET_ENUM:
        for (int k = o->lo; k <= o->hi; k++)
            if (!_stricmp(text, o->names[k])) { *v = k; return 1; }
        return alias_lookup(o->aliases, text, v);
    case SET_INT:
        if (alias_lookup(o->aliases, text, v)) return 1;
        return parse_int(text, o->lo, o->hi, v);
    case SET_ASPECT: {
        int w, h;
        if (!settings_parse_aspect(text, &w, &h)) return 0;
        *v = w << 16 | h;
        return 1;
    }
    case SET_SCALE: return parse_scale(text, v);
    case SET_RES: return parse_res(text, v);
    default: return 0;
    }
}

int settings_env_locked(int i) {
    const settings_opt* o = settings_opt_at(i);
    if (!o) return 0;
    const char* name = o->env;
    if (!name && !strcmp(o->key, "show_fps")) name = "PS2_SHOW_FPS";
    if (!name && !strcmp(o->key, "pacing")) name = "PS2_VBLANK";
    const char* e = name ? getenv(name) : NULL;
    return e && *e;
}

/* ---- presets --------------------------------------------------------------------------------------- */

static int is_43(const ps2_settings_t* s) { return s->aspect_w * 3 == s->aspect_h * 4; }

int settings_detect_preset(const ps2_settings_t* s) {
    if (s->look == SETTINGS_LOOK_RETRO) return SETTINGS_PRESET_ORIGINAL;   /* (menu) the original look is Look = Retro */
    if (s->motion_blur != -1 || s->flicker_filter != -1 || s->interlacing != -1 || s->scaler != SETTINGS_SCALER_AUTO ||
        !s->renderer_modern || s->filters_faithful)
        return SETTINGS_PRESET_CUSTOM;
    int enh = s->lighting_enhanced && s->textures_enhanced, orig = !s->lighting_enhanced && !s->textures_enhanced;   /* (tex) */
    if (s->render_scale == SETTINGS_PRESET_PERFORMANCE_PCT && s->msaa == SETTINGS_MSAA_OFF && !s->outlines_thin && orig)
        return SETTINGS_PRESET_LOW;
    if (s->render_scale == 100 && s->msaa == SETTINGS_MSAA_4X && !s->outlines_thin && enh) return SETTINGS_PRESET_MEDIUM;
    if (s->render_scale == 100 && s->msaa == SETTINGS_MSAA_8X && s->outlines_thin && enh) return SETTINGS_PRESET_HIGH;
    if (s->render_scale == SETTINGS_PRESET_ULTRA_PCT && s->msaa == SETTINGS_MSAA_8X && s->outlines_thin && enh)
        return SETTINGS_PRESET_ULTRA;
    return SETTINGS_PRESET_CUSTOM;
}

void settings_apply_preset(ps2_settings_t* s, int p) {
    if (p < 0 || p >= SETTINGS_PRESET_N) return;
    s->preset = p;
    if (p == SETTINGS_PRESET_CUSTOM) return;
    s->motion_blur = s->flicker_filter = s->interlacing = -1;
    s->scaler = SETTINGS_SCALER_AUTO;
    s->filters_faithful = p == SETTINGS_PRESET_ORIGINAL;
    s->outlines_thin = p == SETTINGS_PRESET_HIGH || p == SETTINGS_PRESET_ULTRA;
    s->renderer_modern = p != SETTINGS_PRESET_ORIGINAL;   /* (r2-m8, D6) */
    s->lighting_enhanced = p == SETTINGS_PRESET_MEDIUM || p == SETTINGS_PRESET_HIGH || p == SETTINGS_PRESET_ULTRA;   /* (light) */
    s->textures_enhanced = s->lighting_enhanced;                                           /* (tex: the same presets) */
    switch (p) {
    case SETTINGS_PRESET_ORIGINAL: s->render_scale = SETTINGS_RS_AUTO; s->aspect_w = 4; s->aspect_h = 3; break;
    case SETTINGS_PRESET_LOW: s->render_scale = SETTINGS_PRESET_PERFORMANCE_PCT; s->msaa = SETTINGS_MSAA_OFF; break;
    case SETTINGS_PRESET_MEDIUM: s->render_scale = 100; s->msaa = SETTINGS_MSAA_4X; break;
    case SETTINGS_PRESET_HIGH: s->render_scale = 100; s->msaa = SETTINGS_MSAA_8X; break;
    default: s->render_scale = SETTINGS_PRESET_ULTRA_PCT; s->msaa = SETTINGS_MSAA_8X; break;
    }
}

/* ---- (menu) the Retro look ------------------------------------------------------------------------- */

int settings_retro_controls(int i) {
    if (i < 0 || i >= NOPTS || (opts[i].flags & SET_LEGACY)) return 0;
    if (opts[i].flags & SET_PRESET) return 1;
    return (!strcmp(opts[i].section, "graphics") && !strcmp(opts[i].key, "preset")) ||
           (!strcmp(opts[i].section, "display") && !strcmp(opts[i].key, "aspect"));
}

void settings_set_look(ps2_settings_t* s, int look) {
    if (look < 0 || look >= SETTINGS_LOOK_N) return;
    int was = s->look == SETTINGS_LOOK_RETRO, now = look == SETTINGS_LOOK_RETRO;
    if (now && !was) {                           /* the player's options aside, the original look's values */
        for (int i = 0; i < NOPTS && i < SETTINGS_MAX_OPTS; i++) if (settings_retro_controls(i)) s->retro_own[i] = settings_get(s, i);
        settings_apply_preset(s, SETTINGS_PRESET_ORIGINAL);
    } else if (was && !now) {                    /* back to the player's options */
        for (int i = 0; i < NOPTS && i < SETTINGS_MAX_OPTS; i++) if (settings_retro_controls(i)) settings_put(s, i, s->retro_own[i]);
    }
    s->look = look;
    if (was && !now) s->preset = settings_detect_preset(s);
}

int settings_own(const ps2_settings_t* s, int i) {
    if (s->look == SETTINGS_LOOK_RETRO && settings_retro_controls(i) && i < SETTINGS_MAX_OPTS) return s->retro_own[i];
    return settings_get(s, i);
}

void settings_own_copy(const ps2_settings_t* s, ps2_settings_t* out) {
    if (out != s) *out = *s;
    if (out->look == SETTINGS_LOOK_RETRO) settings_set_look(out, SETTINGS_LOOK_FAITHFUL);
}

/* ---- values ---------------------------------------------------------------------------------------- */

/* renderer / pacing values (sly2.ini and the PS2_GS_BACKEND / PS2_GS_PACING overrides) */
int settings_parse_renderer(const char* v, int* gpu) {
    if (!_stricmp(v, "software") || !_stricmp(v, "sw")) { *gpu = 0; return 1; }
    if (!_stricmp(v, "gpu") || !_stricmp(v, "hw") || !_stricmp(v, "d3d11")) { *gpu = 1; return 1; }
    return 0;
}
int settings_parse_pacing(const char* v, int* pacing) {
    if (!_stricmp(v, "vsync")) { *pacing = SETTINGS_PACING_AUTO; return 1; }   /* (the old default) */
    if (!_stricmp(v, "tearing")) { *pacing = SETTINGS_PACING_VRR; return 1; }
    for (int i = 0; i < SETTINGS_PACING_N; i++) if (!_stricmp(v, settings_pacing_names[i])) { *pacing = i; return 1; }
    return 0;
}

void settings_defaults(ps2_settings_t* s) {
    memset(s, 0, sizeof *s);
    for (int i = 0; i < NOPTS; i++)
        if (opts[i].type != SET_STRING) settings_put(s, i, opts[i].def);
}

static int gcd(int a, int b) {
    while (b) { int t = a % b; a = b; b = t; }
    return a;
}

int settings_parse_aspect(const char* v, int* w, int* h) {
    while (*v == ' ' || *v == '\t') v++;
    char* end;
    double a = strtod(v, &end);
    if (end == v || !(a > 0)) return 0;
    double b = 1.0;
    if (*end == ':' || *end == '/' || *end == 'x' || *end == 'X') {
        const char* q = end + 1;
        b = strtod(q, &end);
        if (end == q || !(b > 0)) return 0;
    }
    while (*end == ' ' || *end == '\t') end++;
    if (*end) return 0;
    double r = a / b;
    if (r < 1.0 || r > 4.0) return 0;              /* 1:1 .. 4:1: anything else is a typo */
    int iw, ih;
    if (a == (int)a && b == (int)b && a < 10000 && b < 10000) {
        iw = (int)a; ih = (int)b;
    } else {                                       /* a ratio like 1.7778: to 1/1000 */
        iw = (int)(r * 1000.0 + 0.5); ih = 1000;
    }
    int g = gcd(iw, ih);
    *w = iw / g;
    *h = ih / g;
    return 1;
}

static void warnf(settings_warn_fn warn, void* user, int line, const char* fmt, ...) {
    if (!warn) return;
    char msg[256];
    int n = snprintf(msg, sizeof msg, "line %d: ", line);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg + n, sizeof msg - (size_t)n, fmt, ap);
    va_end(ap);
    warn(user, msg);
}

/* the accepted values of option i, for a warning */
static void expected(int i, char* out, size_t cap) {
    const settings_opt* o = &opts[i];
    out[0] = 0;
    switch (o->type) {
    case SET_BOOL: snprintf(out, cap, "on or off"); break;
    case SET_TRI: snprintf(out, cap, "on, off or preset"); break;
    case SET_ASPECT: snprintf(out, cap, "W:H (16:9, 4:3)"); break;
    case SET_SCALE: snprintf(out, cap, "auto, original, 25%%..400%% or 2x..8x"); break;
    case SET_RES: snprintf(out, cap, "desktop or WxH (1920x1080)"); break;
    case SET_ENUM: {
        size_t n = 0;
        for (int k = o->lo; k <= o->hi && n + 1 < cap; k++)
            n += (size_t)snprintf(out + n, cap - n, "%s%s", k == o->lo ? "" : k == o->hi ? " or " : ", ", o->names[k]);
        break;
    }
    case SET_INT: {
        char w[32];
        const char* word = NULL;
        for (int k = -1; k <= 0 && !word; k++) word = alias_word(o->aliases, k, w, sizeof w);
        snprintf(out, cap, "%s%s%d..%d", word ? word : "", word ? " or " : "", o->lo, o->hi);
        break;
    }
    default: break;
    }
}

/* One key = value pair; returns the number of problems (0 or 1). *preset_seen: a [graphics] preset line. */
static int apply(ps2_settings_t* s, const char* section, const char* key, const char* v, settings_warn_fn warn, void* user,
                 int line, int* preset_seen, unsigned char* seen, ps2_settings_t* leg) {
    int i = settings_find(section, key);
    if (i >= 0) seen[i] = 1;
    if (i >= 0 && (opts[i].flags & SET_LEGACY)) s = leg;     /* (old keys: used after the file, when the new key is not in it) */
    if (i < 0 && !_stricmp(section, "controls")) return 0;   /* [controls]: runtime/input.c reads it (settings_read_section) */
    if (i < 0 && !_stricmp(section, "chosen")) return 0;     /* (pc-menu2) [chosen]: settings_chosen_in */
    if (i < 0) { warnf(warn, user, line, "unknown setting '%s.%s' (ignored)", section, key); return 1; }
    if (opts[i].type == SET_STRING) {
        if (strlen(v) >= sizeof s->disc) { warnf(warn, user, line, "disc path too long (ignored)"); return 1; }
        strcpy(s->disc, v);
        return 0;
    }
    int x;
    if (!settings_parse_value(i, v, &x)) {
        char e[160];
        expected(i, e, sizeof e);
        warnf(warn, user, line, "%s '%s' is not %s (ignored)", key, v, e);
        return 1;
    }
    settings_put(s, i, x);
    if (!strcmp(opts[i].key, "preset")) *preset_seen = 1;
    return 0;
}

/* old keys -> their successors (the new key wins when both are in a file) */
static void use_legacy(ps2_settings_t* s, const unsigned char* seen, const ps2_settings_t* leg) {
    int fs = settings_find("window", "fullscreen"), is = settings_find("graphics", "internal_scale"),
        am = settings_find("graphics", "auto_max");
    if (seen[fs] && !seen[settings_find("display", "mode")]) s->win_fullscreen = leg->win_fullscreen;
    if (seen[is]) s->internal_scale = leg->internal_scale;
    if (seen[am]) s->auto_max = leg->auto_max;
    if (seen[is] && !seen[settings_find("graphics", "render_scale")]) s->render_scale = settings_rs_from_internal(leg->internal_scale);
}

/* Cut a line at its comment (';' or '#' outside double quotes); returns where the comment began. */
static char* cut_comment(char* s) {
    int q = 0;
    for (char* c = s; *c; c++) {
        if (*c == '"') q = !q;
        else if (!q && (*c == ';' || *c == '#')) return c;
    }
    return NULL;
}

static char* trim(char* b) {
    while (isspace((unsigned char)*b)) b++;
    char* e = b + strlen(b);
    while (e > b && isspace((unsigned char)e[-1])) *--e = 0;
    return b;
}

int settings_parse(const char* text, ps2_settings_t* s, settings_warn_fn warn, void* user) {
    char section[32] = "display";                  /* keys before any [section] are display keys */
    int problems = 0, line = 0, preset_seen = 0;
    unsigned char seen[NOPTS];
    memset(seen, 0, sizeof seen);
    if (s->look == SETTINGS_LOOK_RETRO) {          /* (menu) keys not in the text keep the player's own values */
        settings_set_look(s, SETTINGS_LOOK_FAITHFUL);
        s->look = SETTINGS_LOOK_RETRO;             /* (the flag only: decided at the end) */
    }
    static ps2_settings_t leg;                     /* (big: the disc path) */
    leg = *s;
    const char* p = text;
    while (p && *p) {
        line++;
        const char* eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char buf[1200];
        if (len >= sizeof buf) {
            warnf(warn, user, line, "line too long (ignored)");
            problems++;
            p = eol ? eol + 1 : NULL;
            continue;
        }
        memcpy(buf, p, len);
        buf[len] = 0;
        p = eol ? eol + 1 : NULL;
        if (line == 1 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF)
            memmove(buf, buf + 3, strlen(buf + 3) + 1);   /* UTF-8 BOM (Notepad) */
        char* c = cut_comment(buf);                         /* comments: ';' or '#' to the end of the line */
        if (c) *c = 0;
        char* b = trim(buf);
        if (!*b) continue;
        if (*b == '[') {
            char* close = strchr(b, ']');
            if (!close || close[1] || close - b - 1 <= 0 || close - b - 1 >= (int)sizeof section) {
                warnf(warn, user, line, "bad section header '%s'", b);
                problems++;
                continue;
            }
            *close = 0;
            snprintf(section, sizeof section, "%s", b + 1);
            continue;
        }
        char* eq = strchr(b, '=');
        if (!eq) { warnf(warn, user, line, "'%s' is not key = value", b); problems++; continue; }
        *eq = 0;
        char* key = trim(b);
        char* v = trim(eq + 1);
        size_t vl = strlen(v);
        if (vl >= 2 && v[0] == '"' && v[vl - 1] == '"') { v[vl - 1] = 0; v++; }   /* "quoted value" */
        problems += apply(s, section, key, v, warn, user, line, &preset_seen, seen, &leg);
    }
    use_legacy(s, seen, &leg);
    /* (menu) the values below are the player's own; the Retro look goes over them at the end */
    int look = s->look;
    s->look = SETTINGS_LOOK_FAITHFUL;
    if (preset_seen && s->preset == SETTINGS_PRESET_ORIGINAL) {   /* an old "preset = original" (PS2): Look = Retro */
        look = SETTINGS_LOOK_RETRO;
        settings_apply_preset(s, SETTINGS_PRESET_MEDIUM);
        if (is_43(s)) { s->aspect_w = 16; s->aspect_h = 9; }
    } else if (preset_seen && s->preset != SETTINGS_PRESET_CUSTOM) {
        /* a preset other than custom decides its options; otherwise the preset is what the options make */
        settings_apply_preset(s, s->preset);
    } else {
        s->preset = settings_detect_preset(s);
    }
    settings_set_look(s, look);
    return problems;
}

/* Every key = value of [section], in file order (comments, quotes and blanks as settings_parse
 * handles them). Returns the number of keys passed to fn. */
int settings_parse_section(const char* text, const char* section, settings_key_fn fn, void* user) {
    char cur[32] = "display";
    int n = 0, line = 0;
    for (const char* p = text; p && *p;) {
        line++;
        const char* eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char buf[1200];
        int fits = len < sizeof buf;
        if (fits) { memcpy(buf, p, len); buf[len] = 0; }
        p = eol ? eol + 1 : NULL;
        if (!fits) continue;
        if (line == 1 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF)
            memmove(buf, buf + 3, strlen(buf + 3) + 1);
        char* c = cut_comment(buf);
        if (c) *c = 0;
        char* b = trim(buf);
        if (!*b) continue;
        if (*b == '[') {
            char* close = strchr(b, ']');
            if (close && !close[1] && close - b - 1 > 0 && close - b - 1 < (int)sizeof cur) { *close = 0; snprintf(cur, sizeof cur, "%s", b + 1); }
            continue;
        }
        char* eq = strchr(b, '=');
        if (!eq || _stricmp(cur, section)) continue;
        *eq = 0;
        char* key = trim(b);
        char* v = trim(eq + 1);
        size_t vl = strlen(v);
        if (vl >= 2 && v[0] == '"' && v[vl - 1] == '"') { v[vl - 1] = 0; v++; }
        fn(user, key, v, line);
        n++;
    }
    return n;
}

/* A value as written to the file: in double quotes if it would not read back otherwise. */
static const char* ini_value(const char* v, char* buf, size_t cap) {
    size_t n = strlen(v);
    int quote = strpbrk(v, ";#") != NULL || (n && (isspace((unsigned char)v[0]) || isspace((unsigned char)v[n - 1]))) ||
                (n >= 2 && v[0] == '"' && v[n - 1] == '"');
    if (!quote) return v;
    snprintf(buf, cap, "\"%s\"", v);
    return buf;
}

static const char* text_of(const ps2_settings_t* s, const char* section, const char* key, char* buf, size_t cap) {
    int i = settings_find(section, key);
    return settings_value_text(i, settings_get(s, i), buf, cap);
}

int settings_format(const ps2_settings_t* s_in, char* out, size_t cap) {
    static ps2_settings_t own;                   /* (menu) the file holds the player's own options (the Retro look: a switch) */
    settings_own_copy(s_in, &own);
    const ps2_settings_t* s = &own;
    char disc[sizeof s->disc + 2];
    char win[256] = "";
    char t[33][24];
#define T(n, sec, key) text_of(s, sec, key, t[n], sizeof t[0])
    if (s->win_w > 0)
        snprintf(win, sizeof win, "x = %d\ny = %d\nwidth = %d\nheight = %d\nmaximized = %s\n", s->win_x, s->win_y,
                 s->win_w, s->win_h, s->win_maximized ? "on" : "off");
    return snprintf(out, cap,
        "; Sly 2 PC settings. Lines starting with ; are comments. Delete this file to get the defaults back.\n"
        "; Most of these can also be changed in the game: pause (START / Esc) -> Options.\n"
        "\n"
        "[display]\n"
        "; Display mode: borderless (default: fills the monitor at its own resolution and refresh rate), windowed or\n"
        "; fullscreen (the game sets the monitor to `resolution`). Alt+Enter / F11 switch between windowed and borderless.\n"
        "mode = %s\n"
        "; Fullscreen resolution: desktop (default) or WxH, e.g. 1920x1080 (one of the monitor's modes).\n"
        "resolution = %s\n"
        "; Display aspect ratio: 16:9 (default) or 4:3. Other ratios (e.g. 21:9) work the same way.\n"
        "; 4:3 shows the game exactly as on a PS2. Environment override: PS2_ASPECT=4:3\n"
        "; F7 in the game switches between 16:9 and 4:3 (and remembers it here).\n"
        "aspect = %d:%d\n"
        "; Widescreen HUD: edges (default: the HUD's corner widgets move to the screen's edges) or\n"
        "; centered (the whole HUD stays in the centre 4:3 area). F8 in the game switches it.\n"
        "hud = %s\n"
        "; Monitor for fullscreen: 0 (default: the one the window is on) or 1, 2, ...\n"
        "monitor = %s\n"
        "; Fullscreen refresh rate: desktop (default: never changed), auto (a multiple of the game's 59.94 Hz, e.g. 120 Hz on a\n"
        "; 144/165 Hz display without G-Sync/FreeSync: no judder) or a rate in Hz; only while fullscreen and in front.\n"
        "fullscreen_refresh = %s\n"
        "; Frame rate: 60 (default: the PS2's 59.94 frames per second), 120, 144, 165, 200 (or any rate from 30 to 1000),\n"
        "; display (the display's refresh rate) or unlimited. The game runs at that rate; movies stay at the PS2's.\n"
        "frame_rate = %s\n"
        "; HDR output: on (default: used while Windows' \"Use HDR\" is on for the game's display; nothing changes otherwise) or\n"
        "; off. hdr_paper_white: the brightness of white - the game's normal picture, the HUD, menus and movies - in nits\n"
        "; (80..500) or auto (Windows' SDR content brightness). hdr_peak: the brightest highlights (lamps, the moon, glows) in\n"
        "; nits (300..10000) or auto (what the display reports).\n"
        "hdr = %s\n"
        "hdr_paper_white = %s\n"
        "hdr_peak = %s\n"
        "\n"
        "[graphics]\n"
        "; Quality preset: low (render scale 75%%, no MSAA, original lighting and textures), medium (default: 100%%, MSAA 4x,\n"
        "; enhanced lighting and textures), high (100%%, MSAA 8x, thin outlines), ultra (%d%%, MSAA 8x, thin outlines) or\n"
        "; custom. A preset other than custom sets the options below when the game starts: set preset = custom to choose\n"
        "; them one by one.\n"
        "preset = %s\n"
        "; Look: faithful (default: the game's look drawn by the modern renderer with the options in this file), retro (the\n"
        "; game exactly as it originally looked: Reference rendering on the original pixel grid, 4:3, TV flicker filter and\n"
        "; interlacing, original outlines, lighting and textures - the options in this file come back with another look) or\n"
        "; reimagined (a bold modern reimagining of the lighting: real shadows, glow, atmosphere, a graded look; not offered\n"
        "; in the menu yet).\n"
        "look = %s\n"
        "; Renderer: gpu (default: Direct3D 11, needs a Direct3D 11 graphics card - feature level 11_0) or\n"
        "; software (the PS2's renderer on the CPU, at the PS2's resolution). When the GPU renderer cannot\n"
        "; start, the software renderer is used and sly2.log says why. Environment override: PS2_GS_BACKEND=sw|hw\n"
        "renderer = %s\n"
        "; gpu renderer: frame pacing. auto (default: an even 59.94 Hz cadence - smooth on G-Sync/FreeSync displays;\n"
        "; on a fixed refresh each picture as soon as it is drawn, and 60/120/240 Hz displays drive the game), paced (the\n"
        "; even cadence always), immediate (lowest latency), display (the display's 60/120/240 Hz drives the game).\n"
        "pacing = %s\n"
        "; gpu renderer: vertical sync. on (default), off (tearing allowed), adaptive (synced unless a picture is late).\n"
        "vsync = %s\n"
        "; The settings below are used by the Direct3D 11 renderer (the software renderer ignores them, except\n"
        "; motion_blur, the game's own effect). They change while the game runs too: F2 / Shift+F2 scale,\n"
        "; Ctrl+F2 scale auto, F3 outlines, F4 filters preset, F5 motion blur, F6 flicker filter, Shift+F6 interlacing.\n"
        "; Rendering: modern (default: the modern renderer - any resolution, MSAA) or reference (every pixel exactly as\n"
        "; the PS2's graphics chip, on its integer grid). F10 switches it. Environment: PS2_R2=off|hybrid\n"
        "renderer_mode = %s\n"
        "; Render scale: how sharp the game is drawn, relative to the picture on your screen. Modern: 25%%..400%% of\n"
        "; the screen's resolution (default 100%%: exactly the screen's pixels; auto = 100%%). Reference (and 2x..8x in\n"
        "; Modern): the next multiple of the PS2's 512 x 448 at least that high, auto (as sharp as the graphics card\n"
        "; keeps up with, up to 100%%), original (the PS2's 512 x 448) or 2x..8x (exactly that multiple). (Old files:\n"
        "; internal_scale / auto_max are read and replaced.) Environment: PS2_GS_SCALE=N\n"
        "render_scale = %s\n"
        "; Modern rendering: multisampling (anti-aliasing): off, 2x, 4x (default) or 8x.\n"
        "msaa = %s\n"
        "; Modern rendering: temporal anti-aliasing, off (default) or on: smoother, steadier edges from several frames (works\n"
        "; with MSAA too); below 100%% render scale it also rebuilds the screen's full resolution (more frames per second).\n"
        "taa = %s\n"
        "; Modern rendering: lighting. enhanced (default: soft shadowing in corners and creases, a glow around lamps and\n"
        "; other bright lights) or original (the game's own lighting, unchanged). Environment: PS2_LIGHT=0|1\n"
        "lighting = %s\n"
        "; Modern rendering: textures. enhanced (default: the 3D's textures upscaled 4x with an edge-aware filter,\n"
        "; sharpened and mip-mapped with anisotropic filtering; your own replacements from the textures folder) or\n"
        "; original (the PS2's textures as they are). Environment: PS2_TEX=0|1\n"
        "textures = %s\n"
        "; Cel-shading outlines: ps2 (one PS2 pixel wide, exact) or thin (high-resolution lines).\n"
        "outlines = %s\n"
        "; Image filters preset: modern (motion blur on, no flicker filter, progressive) or\n"
        "; faithful (as on a PS2 on a TV). The three toggles below override the preset: on, off or preset.\n"
        "filters = %s\n"
        "motion_blur = %s\n"
        "flicker_filter = %s\n"
        "interlacing = %s\n"
        "; Picture to window: auto (default: Lanczos when shrinking, Catmull-Rom when enlarging), lanczos,\n"
        "; catmull-rom, box, bilinear or point.\n"
        "scaler = %s\n"
        "\n"
        "[audio]\n"
        "; Volumes 0..100. master: everything (the PC's mixer); music and effects: the game's own volumes.\n"
        "master = %s\n"
        "music = %s\n"
        "effects = %s\n"
        "; Keep playing sound while the game's window is not the active one: on (default) or off.\n"
        "background = %s\n"
        "; The game's speaker setting: stereo (default), mono or surround (matrix surround for a Pro Logic II receiver).\n"
        "speakers = %s\n"
        "\n"
        "[game]\n"
        "; Your Sly 2: Band of Thieves (USA) disc image (.iso). Asked for on the first start when empty.\n"
        "disc = %s\n"
        "; The game's own control options: invert the Binocucom's and the turrets' aiming (on / off).\n"
        "invert_binocucom = %s\n"
        "invert_turret = %s\n"
        "; Start-up: skip (default: straight to the title screen - no legal screen, no opening scene) or show (both,\n"
        "; as on the disc; START skips the opening). Environment: PS2_INTRO=show|skip\n"
        "intro = %s\n"
        "\n"
        "[window]\n"
        "; Show the frame rate in the title bar and in the top left corner of the picture.\n"
        "show_fps = %s\n"
        "; Remembered when the game closes: the window's place.\n"
        "%s"
        "\n"
        "[settings]\n"
        "; The defaults this file was written with: the game moves older files to new defaults, except the settings you\n"
        "; chose yourself (Options, Alt+Enter / F11), which it lists in [chosen].\n"
        "version = %d\n",
        T(19, "display", "mode"), T(20, "display", "resolution"),
        s->aspect_w, s->aspect_h, T(0, "display", "hud"), T(1, "display", "monitor"), T(16, "display", "fullscreen_refresh"), T(18, "display", "frame_rate"),
        T(28, "display", "hdr"), T(29, "display", "hdr_paper_white"), T(30, "display", "hdr_peak"),
        SETTINGS_PRESET_ULTRA_PCT, settings_preset_names[settings_detect_preset(s)], n_look[s_in->look >= 0 && s_in->look < SETTINGS_LOOK_N ? s_in->look : 0], T(2, "graphics", "renderer"), T(3, "graphics", "pacing"), T(17, "graphics", "vsync"),
        T(24, "graphics", "renderer_mode"), T(4, "graphics", "render_scale"), T(25, "graphics", "msaa"), T(31, "graphics", "taa"), T(26, "graphics", "lighting"), T(27, "graphics", "textures"), T(6, "graphics", "outlines"), T(7, "graphics", "filters"),
        T(8, "graphics", "motion_blur"), T(9, "graphics", "flicker_filter"), T(10, "graphics", "interlacing"),
        T(11, "graphics", "scaler"),
        T(12, "audio", "master"), T(13, "audio", "music"), T(14, "audio", "effects"), T(15, "audio", "background"), T(5, "audio", "speakers"),
        ini_value(s->disc, disc, sizeof disc), T(21, "game", "invert_binocucom"), T(23, "game", "invert_turret"), T(32, "game", "intro"), T(22, "window", "show_fps"), win, SETTINGS_VERSION);
#undef T
}

/* ---- key-by-key updates -------------------------------------------------------------------------- */

int settings_update_text(const char* text, const char* section, const char* key, const char* value,
                         char* out, size_t cap) {
    const char* nl = strstr(text, "\r\n") ? "\r\n" : "\n";
    char qbuf[1100];
    const char* v = ini_value(value, qbuf, sizeof qbuf);
    char cur[32] = "display";
    long found_at = -1, found_end = -1, insert_at = -1;
    const char* found_comment = NULL;
    size_t found_comment_len = 0;
    const char* p = text;
    while (*p) {
        const char* eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        size_t next = (size_t)(p - text) + len + (eol ? 1 : 0);
        char buf[1200];
        if (len < sizeof buf) {
            memcpy(buf, p, len);
            buf[len] = 0;
            if (p == text && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF)
                buf[0] = buf[1] = buf[2] = ' ';
            char* c = cut_comment(buf);
            size_t comment_off = c ? (size_t)(c - buf) : len;
            if (c) *c = 0;
            char* b = trim(buf);
            if (*b == '[') {
                char* close = strchr(b, ']');
                if (close && !close[1] && close - b - 1 > 0 && close - b - 1 < (int)sizeof cur) {
                    *close = 0;
                    snprintf(cur, sizeof cur, "%s", b + 1);
                    if (!_stricmp(cur, section)) insert_at = (long)next;
                }
            } else if (*b && strchr(b, '=')) {
                *strchr(b, '=') = 0;
                if (!_stricmp(cur, section)) {
                    insert_at = (long)next;
                    if (found_at < 0 && !_stricmp(trim(b), key)) {
                        found_at = (long)(p - text);
                        found_end = (long)(p - text) + (long)len;
                        if (len && p[len - 1] == '\r') found_end--;
                        if (comment_off < len) {
                            found_comment = p + comment_off;
                            found_comment_len = (size_t)(found_end - found_at) - comment_off;
                        }
                    }
                }
            }
        }
        p = text + next;
    }

    size_t tl = strlen(text), n = 0;
    char line[1300];
    if (found_comment) snprintf(line, sizeof line, "%s = %s   %.*s", key, v, (int)found_comment_len, found_comment);
    else snprintf(line, sizeof line, "%s = %s", key, v);
#define PUT(src, len) do { size_t l_ = (len); if (n + l_ >= cap) return -1; memcpy(out + n, (src), l_); n += l_; } while (0)
    if (found_at >= 0) {
        PUT(text, (size_t)found_at);
        PUT(line, strlen(line));
        PUT(text + found_end, tl - (size_t)found_end);
    } else if (insert_at >= 0) {
        PUT(text, (size_t)insert_at);
        if (insert_at > 0 && text[insert_at - 1] != '\n') PUT(nl, strlen(nl));
        PUT(line, strlen(line));
        PUT(nl, strlen(nl));
        PUT(text + insert_at, tl - (size_t)insert_at);
    } else {
        PUT(text, tl);
        if (tl && text[tl - 1] != '\n') PUT(nl, strlen(nl));
        size_t e = tl;                             /* a blank line before the new section, unless one is there */
        while (e > 0 && (text[e - 1] == '\n' || text[e - 1] == '\r')) e--;
        int newlines = 0;
        for (size_t k = e; k < tl; k++) newlines += text[k] == '\n';
        if (e > 0 && newlines < 2) PUT(nl, strlen(nl));
        char hdr[64];
        snprintf(hdr, sizeof hdr, "[%s]", section);
        PUT(hdr, strlen(hdr));
        PUT(nl, strlen(nl));
        PUT(line, strlen(line));
        PUT(nl, strlen(nl));
    }
#undef PUT
    out[n] = 0;
    return (int)n;
}

int settings_remove_text(const char* text, const char* section, const char* key, char* out, size_t cap) {
    char cur[32] = "display";
    const char* p = text;
    while (*p) {
        const char* eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        size_t next = (size_t)(p - text) + len + (eol ? 1 : 0);
        char buf[1200];
        if (len < sizeof buf) {
            memcpy(buf, p, len);
            buf[len] = 0;
            if (p == text && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF)
                buf[0] = buf[1] = buf[2] = ' ';
            char* c = cut_comment(buf);
            if (c) *c = 0;
            char* b = trim(buf);
            if (*b == '[') {
                char* close = strchr(b, ']');
                if (close && !close[1] && close - b - 1 > 0 && close - b - 1 < (int)sizeof cur) { *close = 0; snprintf(cur, sizeof cur, "%s", b + 1); }
            } else if (*b && strchr(b, '=')) {
                *strchr(b, '=') = 0;
                if (!_stricmp(cur, section) && !_stricmp(trim(b), key)) {
                    size_t at = (size_t)(p - text), tl = strlen(text);
                    if (tl - (next - at) + 1 > cap) return -1;
                    memcpy(out, text, at);
                    memcpy(out + at, text + next, tl - next + 1);
                    return (int)(tl - (next - at));
                }
            }
        }
        p = text + next;
    }
    size_t tl = strlen(text);
    if (tl + 1 > cap) return -1;
    memcpy(out, text, tl + 1);
    return (int)tl;
}

static void key_seen(void* user, const char* key, const char* value, int line) {
    (void)value; (void)line;
    const char** want = (const char**)user;
    if (!_stricmp(key, want[0])) want[1] = "";
}

static int has_key(const char* text, const char* section, const char* key) {
    const char* want[2] = { key, NULL };
    settings_parse_section(text, section, key_seen, want);
    return want[1] != NULL;
}

typedef struct { const char* key; char* out; size_t cap; int found; } key_value_q;
static void key_value_seen(void* user, const char* key, const char* value, int line) {
    (void)line;
    key_value_q* q = user;
    if (!q->found && !_stricmp(key, q->key)) { snprintf(q->out, q->cap, "%s", value); q->found = 1; }
}
/* (menu) the value of section.key in INI text (the first one): 1 if there */
static int key_value(const char* text, const char* section, const char* key, char* out, size_t cap) {
    key_value_q q = { key, out, cap, 0 };
    settings_parse_section(text, section, key_value_seen, &q);
    return q.found;
}

int settings_migrate_text(const char* text, char* out, size_t cap) {
    static const struct { const char *sec, *key, *nsec, *nkey; } old[] = {
        { "window", "fullscreen", "display", "mode" },
        { "graphics", "internal_scale", "graphics", "render_scale" },
        { "graphics", "auto_max", "graphics", "render_scale" },
    };
    static ps2_settings_t s;
    static char a[65536], b[65536];
    size_t tl = strlen(text);
    if (tl >= sizeof a) return -1;
    memcpy(a, text, tl + 1);
    int changed = 0;
    for (size_t k = 0; k < sizeof old / sizeof old[0]; k++) {
        if (!has_key(a, old[k].sec, old[k].key)) continue;
        if (!changed) { settings_defaults(&s); settings_parse(text, &s, NULL, NULL); }   /* (what the file means) */
        changed = 1;
        if (!has_key(a, old[k].nsec, old[k].nkey)) {
            char v[64];
            int i = settings_find(old[k].nsec, old[k].nkey);
            settings_value_text(i, settings_get(&s, i), v, sizeof v);
            if (settings_update_text(a, old[k].nsec, old[k].nkey, v, b, sizeof b) < 0) return -1;
            memcpy(a, b, strlen(b) + 1);
        }
        if (settings_remove_text(a, old[k].sec, old[k].key, b, sizeof b) < 0) return -1;
        memcpy(a, b, strlen(b) + 1);
    }
    /* (menu) the preset's old names: performance / balanced / quality -> low / medium / high; original (ps2) -> the Retro
     * look over Medium (the player's options when it is turned off; a 4:3 aspect, which only Original set, back to 16:9) */
    char pv[64];
    if (key_value(a, "graphics", "preset", pv, sizeof pv)) {
        static const struct { const char *from, *to; } ren[] = {
            { "performance", "low" }, { "balanced", "medium" }, { "quality", "high" }, { "original", "medium" }, { "ps2", "medium" },
        };
        for (size_t k = 0; k < sizeof ren / sizeof ren[0]; k++) {
            if (_stricmp(pv, ren[k].from)) continue;
            int retro = k >= 3;
            if (settings_update_text(a, "graphics", "preset", ren[k].to, b, sizeof b) < 0) return -1;
            memcpy(a, b, strlen(b) + 1);
            if (retro && !has_key(a, "graphics", "look")) {
                if (settings_update_text(a, "graphics", "look", "retro", b, sizeof b) < 0) return -1;
                memcpy(a, b, strlen(b) + 1);
            }
            if (retro) {                         /* the Original preset's option lines -> Medium's (the player's own now) */
                static ps2_settings_t mv;
                settings_defaults(&mv);
                settings_apply_preset(&mv, SETTINGS_PRESET_MEDIUM);
                for (int i = 0; i < NOPTS; i++) {
                    if (!(opts[i].flags & SET_PRESET) || (opts[i].flags & SET_LEGACY) || !has_key(a, opts[i].section, opts[i].key)) continue;
                    char v[64];
                    settings_value_text(i, settings_get(&mv, i), v, sizeof v);
                    if (settings_update_text(a, opts[i].section, opts[i].key, v, b, sizeof b) < 0) return -1;
                    memcpy(a, b, strlen(b) + 1);
                }
            }
            char av[32];
            int aw, ah;
            if (retro && key_value(a, "display", "aspect", av, sizeof av) && settings_parse_aspect(av, &aw, &ah) && aw * 3 == ah * 4) {
                if (settings_update_text(a, "display", "aspect", "16:9", b, sizeof b) < 0) return -1;
                memcpy(a, b, strlen(b) + 1);
            }
            changed = 1;
            break;
        }
    }
    if (!changed) return 0;
    size_t n = strlen(a);
    if (n + 1 > cap) return -1;
    memcpy(out, a, n + 1);
    return (int)n;
}

/* ---- (pc-menu2) new launch defaults for older files ----------------------------------------------------------- */

typedef struct { const char* want; int found; } chosen_q;

static void chosen_seen(void* user, const char* key, const char* value, int line) {
    (void)line;
    chosen_q* q = user;
    if (_stricmp(key, q->want)) return;
    q->found = !_stricmp(value, "on") || !_stricmp(value, "yes") || !_stricmp(value, "1") || !_stricmp(value, "true");
}

int settings_chosen_in(const char* text, const char* section, const char* key) {
    char k[96];
    snprintf(k, sizeof k, "%s.%s", section, key);
    chosen_q q = { k, 0 };
    settings_parse_section(text, "chosen", chosen_seen, &q);
    return q.found;
}

int settings_migrate_defaults(const char* text, char* out, size_t cap) {
    static ps2_settings_t s;
    static char a[65536], b[65536];
    settings_defaults(&s);
    settings_parse(text, &s, NULL, NULL);
    if (s.ini_version >= SETTINGS_VERSION) return 0;
    size_t tl = strlen(text);
    if (tl >= sizeof a) return -1;
    memcpy(a, text, tl + 1);
    /* display.mode: windowed was the default before version 2; a file that says windowed (or nothing) gets borderless,
     * unless the player chose windowed ([chosen]) */
    if (s.win_fullscreen == 0 && !settings_chosen_in(text, "display", "mode")) {
        if (settings_update_text(a, "display", "mode", "borderless", b, sizeof b) < 0) return -1;
        memcpy(a, b, strlen(b) + 1);
    }
    /* graphics.pacing: auto stays auto - which no longer means the 55 fps display lock (only pacing = display does) */
    char v[16];
    snprintf(v, sizeof v, "%d", SETTINGS_VERSION);
    if (settings_update_text(a, "settings", "version", v, b, sizeof b) < 0) return -1;
    size_t n = strlen(b);
    if (n + 1 > cap) return -1;
    memcpy(out, b, n + 1);
    return (int)n;
}

/* ---- changes (the menu, the hotkeys) ---------------------------------------------------------------- */

static settings_apply_fn appliers[SET_APPLY_N];

void settings_on_apply(int apply, settings_apply_fn fn) {
    if (apply > 0 && apply < SET_APPLY_N) appliers[apply] = fn;
}

void settings_touch(void) {
#ifdef _WIN32
    InterlockedIncrement(&settings_serial);
#else
    settings_serial++;
#endif
}

static void run_applier(int apply, int i) {
    settings_apply_fn fn = apply > 0 && apply < SET_APPLY_N ? appliers[apply] : NULL;
    if (fn) fn(i);
}

typedef struct { const char* kv[48][3]; char text[48][32]; int n; } kv_list;

static void kv_add(kv_list* l, int i) {
    if (i < 0 || settings_env_locked(i)) return;
    for (int k = 0; k < l->n; k++)
        if (!strcmp(l->kv[k][0], opts[i].section) && !strcmp(l->kv[k][1], opts[i].key)) {   /* (already listed: new value) */
            settings_value_text(i, settings_own(&ps2_settings, i), l->text[k], sizeof l->text[0]);
            return;
        }
    if (l->n >= 48) return;
    settings_value_text(i, settings_own(&ps2_settings, i), l->text[l->n], sizeof l->text[0]);
    l->kv[l->n][0] = opts[i].section;
    l->kv[l->n][1] = opts[i].key;
    l->kv[l->n][2] = l->text[l->n];
    l->n++;
}

int settings_set(const char* const kv[][3], int n);

int settings_change(int i, int v, int persist) {
    if (!settings_valid(i, v)) return 0;
    const settings_opt* o = &opts[i];
    if (o->flags & SET_LEGACY) {                 /* an old key (old callers, scripts): its successor */
        if (!strcmp(o->key, "fullscreen")) return settings_change(settings_find("display", "mode"), v, persist);
        if (!strcmp(o->key, "internal_scale"))
            return settings_change(settings_find("graphics", "render_scale"), settings_rs_from_internal(v), persist);
        settings_put(&ps2_settings, i, v);       /* (auto_max: no successor of its own) */
        settings_touch();
        return 1;
    }
    int is_preset = !strcmp(o->key, "preset") && !strcmp(o->section, "graphics");
    int ri = settings_find("graphics", "look");
    if (is_preset && v == SETTINGS_PRESET_ORIGINAL) return settings_change(ri, SETTINGS_LOOK_RETRO, persist);   /* (menu) */
    if (i == ri) {                               /* (menu) the look: the player's options stay in the file */
        int old_aspect = settings_get(&ps2_settings, settings_find("display", "aspect"));
        int ai = settings_find("display", "aspect");
        settings_set_look(&ps2_settings, v);
        if (settings_env_locked(ai)) settings_put(&ps2_settings, ai, old_aspect);   /* (PS2_ASPECT decides) */
        static kv_list rl;
        rl.n = 0;
        kv_add(&rl, i);
#ifdef _WIN32
        if (persist && !settings_set((const char* const (*)[3])rl.kv, rl.n)) fprintf(stderr, "[settings] cannot write graphics.look to sly2.ini\n");
#endif
        settings_touch();
        run_applier(o->apply, i);
        if (settings_get(&ps2_settings, ai) != old_aspect) run_applier(SET_APPLY_DISPLAY, ai);
        return 1;
    }
    /* (menu) an option the Retro look controls (a hotkey: F3, F7, F10 ...): the Retro look ends first, then it changes */
    if (ps2_settings.look == SETTINGS_LOOK_RETRO && settings_retro_controls(i)) settings_change(ri, SETTINGS_LOOK_FAITHFUL, persist);
    static kv_list l;
    l.n = 0;
    int old_aspect = settings_get(&ps2_settings, settings_find("display", "aspect"));
    if (is_preset) {
        int prev = ps2_settings.preset;
        settings_apply_preset(&ps2_settings, v);
        /* leaving Original (4:3) for a modern preset: back to widescreen */
        if (v != SETTINGS_PRESET_ORIGINAL && v != SETTINGS_PRESET_CUSTOM && prev == SETTINGS_PRESET_ORIGINAL && is_43(&ps2_settings) &&
            !settings_env_locked(settings_find("display", "aspect"))) {
            ps2_settings.aspect_w = 16;
            ps2_settings.aspect_h = 9;
        }
        for (int k = 0; k < NOPTS; k++)
            if (opts[k].flags & SET_PRESET) kv_add(&l, k);
        kv_add(&l, i);
    } else {
        settings_put(&ps2_settings, i, v);
        kv_add(&l, i);
        if (o->flags & SET_PRESET || !strcmp(o->key, "aspect")) {
            int p = settings_detect_preset(&ps2_settings);
            if (p != ps2_settings.preset) {
                ps2_settings.preset = p;
                kv_add(&l, settings_find("graphics", "preset"));
            }
        }
    }
    int new_aspect = settings_get(&ps2_settings, settings_find("display", "aspect"));
    if (new_aspect != old_aspect && is_preset) kv_add(&l, settings_find("display", "aspect"));
#ifdef _WIN32
    if (persist && l.n && !settings_set((const char* const (*)[3])l.kv, l.n)) fprintf(stderr, "[settings] cannot write %s.%s to sly2.ini\n", o->section, o->key);
#else
    (void)persist;
#endif
    settings_touch();
    run_applier(o->apply, i);
    if (new_aspect != old_aspect && o->apply != SET_APPLY_DISPLAY) run_applier(SET_APPLY_DISPLAY, settings_find("display", "aspect"));
    return 1;
}

int settings_change_key(const char* section, const char* key, int v, int persist) {
    return settings_change(settings_find(section, key), v, persist);
}

void settings_reset_section(const char* section) {
    for (int i = 0; i < NOPTS; i++) {
        if (_stricmp(opts[i].section, section) || opts[i].flags & (SET_STATE | SET_LEGACY | SET_STAGED) || opts[i].type == SET_STRING) continue;
        if (!strcmp(opts[i].key, "pacing")) continue;   /* (staged options: the menu stages their defaults for Apply) */
        if (settings_env_locked(i)) continue;
        if (settings_get(&ps2_settings, i) != opts[i].def) settings_change(i, opts[i].def, 1);
    }
}

/* ---- the user data folder and the file in it ---------------------------------------------------- */

#ifdef _WIN32
static wchar_t user_dir[MAX_PATH + 64];
static int user_portable;

static int exe_dir(wchar_t* out, size_t cap) {
    DWORD n = GetModuleFileNameW(NULL, out, (DWORD)cap);
    if (!n || n >= cap) return 0;
    wchar_t* slash = wcsrchr(out, L'\\');
    if (slash) *slash = 0; else out[0] = 0;
    return 1;
}

static void mkdir_p(const wchar_t* dir) {
    wchar_t tmp[MAX_PATH + 64];
    if (wcslen(dir) >= sizeof tmp / sizeof tmp[0]) return;
    wcscpy(tmp, dir);
    for (wchar_t* c = tmp + 1; *c; c++) {
        if (*c != L'\\' && *c != L'/') continue;
        if (c[-1] == L':') continue;                 /* "C:\" */
        wchar_t keep = *c;
        *c = 0;
        CreateDirectoryW(tmp, NULL);
        *c = keep;
    }
    CreateDirectoryW(tmp, NULL);
}

/* A console program (every development build and test) rather than the player's GUI build
 * (scripts/build_game.py --package): the subsystem in the executable's own PE header. */
static int exe_is_console(void) {
    const uint8_t* base = (const uint8_t*)GetModuleHandleW(NULL);
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
    if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return 1;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    return nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Subsystem != IMAGE_SUBSYSTEM_WINDOWS_GUI;
}

const wchar_t* settings_user_dir(void) {
    if (user_dir[0]) return user_dir;
    const size_t cap = sizeof user_dir / sizeof user_dir[0];
    wchar_t exe[MAX_PATH + 64] = L"";
    exe_dir(exe, MAX_PATH + 64);
    const wchar_t* env = _wgetenv(L"PS2_USER_DIR");
    wchar_t probe[MAX_PATH + 80];
    _snwprintf(probe, sizeof probe / sizeof probe[0], L"%ls\\portable.txt", exe);
    probe[sizeof probe / sizeof probe[0] - 1] = 0;
    const wchar_t* local = _wgetenv(L"LOCALAPPDATA");
    if (env && *env && wcslen(env) < cap - 16) {
        wcscpy(user_dir, env);
        user_portable = 1;
    } else if (exe[0] && (exe_is_console() || GetFileAttributesW(probe) != INVALID_FILE_ATTRIBUTES)) {
        wcscpy(user_dir, exe);
        user_portable = 1;
    } else if (local && *local && wcslen(local) < cap - 16) {
        _snwprintf(user_dir, cap, L"%ls\\Sly2", local);
    } else {
        wcscpy(user_dir, exe[0] ? exe : L".");
        user_portable = 1;
    }
    size_t n = wcslen(user_dir);
    while (n > 3 && (user_dir[n - 1] == L'\\' || user_dir[n - 1] == L'/')) user_dir[--n] = 0;
    mkdir_p(user_dir);
    return user_dir;
}

int settings_portable(void) {
    settings_user_dir();
    return user_portable;
}

int settings_user_path(const wchar_t* name, wchar_t* out, size_t cap) {
    int n = _snwprintf(out, cap, L"%ls\\%ls", settings_user_dir(), name);
    return n > 0 && (size_t)n < cap;
}

static int settings_path(wchar_t* out, size_t cap) { return settings_user_path(L"sly2.ini", out, cap); }

static void log_warn(void* user, const char* msg) {
    fprintf(stderr, "[settings] %s: %s\n", (const char*)user, msg);
}

static size_t read_text(const wchar_t* path, char* text, size_t cap) {
    FILE* f = _wfopen(path, L"rb");
    if (!f) return (size_t)-1;
    size_t n = fread(text, 1, cap - 1, f);
    text[n] = 0;
    fclose(f);
    return n;
}

static int write_text(const wchar_t* path, const char* text, size_t n);

void settings_load(void) {
    settings_defaults(&ps2_settings);
    wchar_t path[MAX_PATH + 80];
    char upath[3 * (MAX_PATH + 80)] = "sly2.ini";
    if (settings_path(path, sizeof path / sizeof path[0])) {
        WideCharToMultiByte(CP_UTF8, 0, path, -1, upath, sizeof upath, NULL, NULL);
        static char text[65536], migrated[65536];
        if (read_text(path, text, sizeof text) != (size_t)-1) {
            settings_parse(text, &ps2_settings, log_warn, upath);
            /* (pc-polish) old keys -> new ones in the file (window.fullscreen -> display.mode, internal_scale -> render_scale) */
            int n = settings_migrate_text(text, migrated, sizeof migrated);
            if (n > 0) {
                if (write_text(path, migrated, (size_t)n)) fprintf(stderr, "[settings] %s: old keys and values replaced (display.mode, graphics.render_scale, graphics.preset, graphics.look)\n", upath);
                else fprintf(stderr, "[settings] %s: cannot write the migrated keys\n", upath);
                memcpy(text, migrated, (size_t)n + 1);
            }
            /* (pc-menu2) the new launch defaults where an older file still has the old ones (not what the player chose) */
            n = settings_migrate_defaults(text, migrated, sizeof migrated);
            if (n > 0) {
                int was = ps2_settings.win_fullscreen;
                settings_defaults(&ps2_settings);
                settings_parse(migrated, &ps2_settings, NULL, NULL);
                if (write_text(path, migrated, (size_t)n))
                    fprintf(stderr, "[settings] %s: updated to the defaults of version %d%s\n", upath, SETTINGS_VERSION,
                            was != ps2_settings.win_fullscreen ? " (display mode: borderless)" : "");
                else fprintf(stderr, "[settings] %s: cannot write the new defaults\n", upath);
            }
        }
    }
    const char* e = getenv("PS2_ASPECT");
    if (e && *e) {
        int w, h;
        if (settings_parse_aspect(e, &w, &h)) { ps2_settings.aspect_w = w; ps2_settings.aspect_h = h; }
        else fprintf(stderr, "[settings] PS2_ASPECT='%s' is not W:H (16:9, 4:3): ignored\n", e);
    }
    e = getenv("PS2_HUD");
    if (e && *e) {
        if (!_stricmp(e, "edges")) ps2_settings.hud_centered = 0;
        else if (!_stricmp(e, "centered") || !_stricmp(e, "centred")) ps2_settings.hud_centered = 1;
        else fprintf(stderr, "[settings] PS2_HUD='%s' is not edges or centered: ignored\n", e);
    }
    e = getenv("PS2_SHOW_FPS");
    if (e && *e) ps2_settings.show_fps = atoi(e) != 0;
    e = getenv("PS2_GS_BACKEND");
    if (e && *e && !settings_parse_renderer(e, &ps2_settings.renderer_gpu))
        fprintf(stderr, "[settings] PS2_GS_BACKEND='%s' is not sw or hw: ignored\n", e);
    e = getenv("PS2_GS_PACING");
    if (e && *e && !settings_parse_pacing(e, &ps2_settings.pacing))
        fprintf(stderr, "[settings] PS2_GS_PACING='%s' is not auto, paced, immediate, display or vrr: ignored\n", e);
    e = getenv("PS2_GS_VSYNC");                  /* (pc-pacing) */
    if (e && *e) {
        int vi = settings_find("graphics", "vsync"), v;
        if (settings_parse_value(vi, e, &v)) ps2_settings.vsync = v;
        else fprintf(stderr, "[settings] PS2_GS_VSYNC='%s' is not on, off or adaptive: ignored\n", e);
    }
    e = getenv("PS2_FRAME_RATE");                /* (pc-fps) */
    if (e && *e) {
        int fi = settings_find("display", "frame_rate"), v;
        if (settings_parse_value(fi, e, &v)) ps2_settings.frame_rate = v;
        else fprintf(stderr, "[settings] PS2_FRAME_RATE='%s' is not 30..1000, display or unlimited: ignored\n", e);
    }
    e = getenv("PS2_VBLANK");                    /* (the design's name for the display-driven VBlank) */
    if (e && !_stricmp(e, "display")) ps2_settings.pacing = SETTINGS_PACING_DISPLAY;
    fprintf(stderr, "[settings] aspect %d:%d, hud %s, renderer %s%s, preset %s\n", ps2_settings.aspect_w, ps2_settings.aspect_h,
            ps2_settings.hud_centered ? "centered" : "edges", ps2_settings.renderer_gpu ? "gpu" : "software",
            getenv("PS2_GS_BACKEND") && *getenv("PS2_GS_BACKEND") ? " (PS2_GS_BACKEND)" : "",
            settings_preset_names[ps2_settings.preset]);
    settings_touch();
}

/* [display] as sly2.ini says now (the player may edit it while the game runs): 1 and aspect / hud
 * if the file is there. A key set by an environment override (PS2_ASPECT, PS2_HUD) keeps the
 * current value. */
int settings_read_display(int* aspect_w, int* aspect_h, int* hud_centered) {
    wchar_t path[MAX_PATH + 80];
    static char text[65536];
    if (!settings_path(path, sizeof path / sizeof path[0]) || read_text(path, text, sizeof text) == (size_t)-1) return 0;
    ps2_settings_t s;
    settings_defaults(&s);
    settings_parse(text, &s, NULL, NULL);
    const char* e = getenv("PS2_ASPECT");
    *aspect_w = e && *e ? ps2_settings.aspect_w : s.aspect_w;
    *aspect_h = e && *e ? ps2_settings.aspect_h : s.aspect_h;
    e = getenv("PS2_HUD");
    *hud_centered = e && *e ? ps2_settings.hud_centered : s.hud_centered;
    return 1;
}

int settings_read_graphics(ps2_settings_t* g) {
    wchar_t path[MAX_PATH + 80];
    static char text[65536];
    if (!settings_path(path, sizeof path / sizeof path[0]) || read_text(path, text, sizeof text) == (size_t)-1) return 0;
    static ps2_settings_t s;
    settings_defaults(&s);
    settings_set_look(g, SETTINGS_LOOK_FAITHFUL);   /* (menu) the player's own options of g, the file's, then the look */
    s.aspect_w = g->aspect_w;                    /* (a preset in the file decides from the aspect in use) */
    s.aspect_h = g->aspect_h;
    settings_parse(text, &s, NULL, NULL);
    int look = s.look;
    settings_set_look(&s, SETTINGS_LOOK_FAITHFUL);
    for (int i = 0; i < NOPTS; i++) {
        const settings_opt* o = &opts[i];
        int ours = !(o->flags & SET_LEGACY) && (!strcmp(o->section, "audio") || !strcmp(o->section, "controls") ||
                   (!strcmp(o->section, "graphics") && strcmp(o->key, "renderer") && strcmp(o->key, "pacing") &&
                    strcmp(o->key, "look")));
        if (ours && !settings_env_locked(i)) settings_put(g, i, settings_get(&s, i));
    }
    g->preset = settings_detect_preset(g);
    settings_set_look(g, look);
    settings_touch();
    return 1;
}

int settings_read_section(const char* section, settings_key_fn fn, void* user) {
    wchar_t path[MAX_PATH + 80];
    static char text[65536];
    static SRWLOCK lock = SRWLOCK_INIT;                 /* (text is shared) */
    if (!settings_path(path, sizeof path / sizeof path[0])) return 0;
    AcquireSRWLockExclusive(&lock);
    int ok = read_text(path, text, sizeof text) != (size_t)-1;
    if (ok) settings_parse_section(text, section, fn, user);
    ReleaseSRWLockExclusive(&lock);
    return ok;
}

static int write_text(const wchar_t* path, const char* text, size_t n) {
    wchar_t tmp[MAX_PATH + 96];
    _snwprintf(tmp, sizeof tmp / sizeof tmp[0], L"%ls.tmp", path);
    tmp[sizeof tmp / sizeof tmp[0] - 1] = 0;
    FILE* f = _wfopen(tmp, L"wb");
    if (!f) return 0;
    int ok = fwrite(text, 1, n, f) == n;
    ok &= fclose(f) == 0;
    if (ok) ok = MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) DeleteFileW(tmp);
    return ok;
}

void settings_save_if_missing(void) {
    wchar_t path[MAX_PATH + 80];
    if (!settings_path(path, sizeof path / sizeof path[0]) || GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) return;
    ps2_settings_t d;
    settings_defaults(&d);
    static char text[8192];
    int n = settings_format(&d, text, sizeof text);
    if (n > 0 && (size_t)n < sizeof text) write_text(path, text, (size_t)n);
}

int settings_set(const char* const kv[][3], int n) {
    static SRWLOCK lock = SRWLOCK_INIT;          /* (the window thread and the EE thread may both write) */
    wchar_t path[MAX_PATH + 80];
    if (!settings_path(path, sizeof path / sizeof path[0])) return 0;
    AcquireSRWLockExclusive(&lock);
    static char a[65536], b[65536];
    int ok = 1;
    if (read_text(path, a, sizeof a) == (size_t)-1) {
        ps2_settings_t d;
        settings_defaults(&d);
        int len = settings_format(&d, a, sizeof a);
        if (len < 0 || (size_t)len >= sizeof a) ok = 0;
    }
    for (int i = 0; ok && i < n; i++) {
        if (settings_update_text(a, kv[i][0], kv[i][1], kv[i][2], b, sizeof b) < 0) ok = 0;
        else memcpy(a, b, strlen(b) + 1);
    }
    if (ok) ok = write_text(path, a, strlen(a));
    ReleaseSRWLockExclusive(&lock);
    return ok;
}

void settings_mark_chosen(int i) {
    if (i < 0 || i >= NOPTS || (opts[i].flags & (SET_STATE | SET_LEGACY)) || settings_env_locked(i)) return;
    char k[96];
    snprintf(k, sizeof k, "%s.%s", opts[i].section, opts[i].key);
    const char* const kv[1][3] = { { "chosen", k, "on" } };
    settings_set(kv, 1);
}
#endif
