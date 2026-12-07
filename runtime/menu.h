/* The in-game Options menu (notes/pc-menu.md, notes/settings.md).
 *
 * Reached from the game's own pause menu (an entry "Options" added by instruction patches, menu_game.c), with
 * Esc on the keyboard or Select+Start on a controller. It is an overlay: the game stays in its pause menu
 * (paused, still presenting pictures), the menu is drawn over each presented picture by the renderer in use
 * (menu_overlay.c: the GPU renderer's present pass, the software renderer's window presenter, GDI), and the game
 * gets no pad input while it is open. Closing it returns to the game's pause menu.
 *
 * This file is the model: pages, rows, values (through the settings table, settings.h, and a host interface for
 * what only the window / renderer / audio / input know), navigation, the layout every renderer and the mouse share.
 * It has no Windows dependencies, so tests/unit/menu drives it without a window. Thread-safe: every public
 * function takes the menu's lock (the window thread sends keys and the mouse, the EE thread pad navigation, the
 * render thread draws). */
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { MENU_PAGE_GRAPHICS, MENU_PAGE_DISPLAY, MENU_PAGE_AUDIO, MENU_PAGE_CONTROLS, MENU_PAGE_N,
       MENU_PAGE_KEYS = MENU_PAGE_N,     /* sub-pages of Controls: keyboard / controller bindings */
       MENU_PAGE_PAD,
       MENU_PAGE_GFX_ADV,                /* (menu) Graphics > Advanced graphics */
       MENU_PAGE_CTL_ADV,                /* (menu) Controls > Advanced controls */
       MENU_PAGE_ALL };
/* the main page a sub-page belongs to (a main page: itself) */
int menu_page_parent(int page);

/* navigation events (keyboard, controller, scripted tokens) */
typedef enum {
    MENU_NAV_NONE, MENU_NAV_UP, MENU_NAV_DOWN, MENU_NAV_LEFT, MENU_NAV_RIGHT, MENU_NAV_CONFIRM, MENU_NAV_BACK,
    MENU_NAV_TAB_NEXT, MENU_NAV_TAB_PREV, MENU_NAV_DEFAULTS, MENU_NAV_PAGE_UP, MENU_NAV_PAGE_DOWN, MENU_NAV_CLOSE,
    MENU_NAV_APPLY,                      /* (menu) apply the staged changes (Square / X, F, the footer button) */
    MENU_NAV_DISCARD,                    /* (menu) discard them (Triangle / Y, R) */
    MENU_NAV_N
} menu_nav;

/* the device the player used last (button hints) */
enum { MENU_DEV_KEYBOARD, MENU_DEV_PLAYSTATION, MENU_DEV_XBOX };

enum { MENU_ITEM_CHOICE, MENU_ITEM_SLIDER, MENU_ITEM_ACTION, MENU_ITEM_BIND, MENU_ITEM_INFO };

#define MENU_MAX_ROWS 40
#define MENU_MAX_CHOICES 24
#define MENU_TEXT 96

/* one row as the menu shows it (built by menu_rows) */
typedef struct {
    int id;                              /* MENU_ROW_* */
    int kind;                            /* MENU_ITEM_* */
    char label[MENU_TEXT];
    char value[MENU_TEXT];               /* the current value's text ("3x - 2048 x 1344", "75") */
    char value2[MENU_TEXT];              /* BIND: the second key / button ("-" none) */
    char desc[4 * MENU_TEXT];            /* the description for the selected row (up to three lines) */
    char note[MENU_TEXT];                /* "Applies at the next start", "GPU renderer only", ... ("" none) */
    int enabled;                         /* 0: shown dimmed, cannot change (note says why) */
    int nchoices, cur;                   /* CHOICE: count and current index (-1 none of them) */
    int lo, hi, step, val;               /* SLIDER */
    int can_left, can_right;             /* arrows shown */
    int changed;                         /* (menu) a staged change, not applied yet (marked) */
} menu_row;

/* (prepall) "Prepare all levels" as the menu shows it (runtime/prepare.c fills it) */
enum { MENU_PREP_NONE,                   /* not available (no host, software renderer) */
       MENU_PREP_IDLE,                   /* not started, or stopped: levels_done of levels_total ready */
       MENU_PREP_RUNNING,                /* preparing */
       MENU_PREP_DONE };                 /* every level ready */
typedef struct {
    int state;                           /* MENU_PREP_* */
    int levels_done, levels_total;
    int textures_left;                   /* textures still to build (-1 unknown) */
    int minutes;                         /* the time still needed (estimate) */
    int mb;                              /* the disk space still needed (estimate) */
    int disk_low;                        /* not enough free disk space to start */
} menu_prep;

/* What the menu needs from the rest of the game (menu_host.c in the game; a fake in the unit test). Any member may
 * be NULL (a sensible default is used). */
typedef struct {
    int  (*gpu_active)(void);            /* the GPU renderer draws now */
    int  (*gpu_started)(void);           /* the GPU renderer was started (a live switch is possible) */
    int  (*auto_scale_now)(void);        /* the scale internal_scale = auto runs at now */
    void (*output_size)(int* w, int* h); /* the window's client size (internal_scale native) */
    void (*display_size)(int* w, int* h, int* hz);   /* the monitor the window is on */
    int  (*monitor_count)(void);
    void (*monitor_info)(int k, int* w, int* h, int* hz, int* primary);   /* k = 0..count-1 */
    int  (*window_mode)(void);           /* SETTINGS_FULLSCREEN_* now */
    void (*set_window_mode)(int mode);
    void (*set_client_size)(int w, int h);
    void (*set_monitor)(int k);          /* 0 = keep, 1..n */
    int  (*in_game)(void);               /* the game's audio settings can be reached now (music / effects) */
    void (*request_open)(void);          /* Esc / PS button with the menu closed (menu_game.c: pause the game first) */
    void (*tick)(void);                  /* every menu_tick (menu_game.c: a pending open) */
    void (*closed)(void);                /* the menu closed (menu_game.c: back to the pause menu) */
    /* (pc-polish) */
    int  (*display_modes)(int* wh, int max);   /* the game monitor's resolutions (w << 16 | h, largest first) */
    void (*quit)(void);                  /* Quit to desktop confirmed: shut down cleanly (menu_game.c) */
    unsigned long long (*now_ms)(void);  /* a millisecond clock (NULL: GetTickCount64; the tests' fake clock) */
    /* (prepall) "Prepare all levels" (runtime/prepare.c): the status (returns a serial that changes with it: the picture is
     * redrawn), start, stop */
    unsigned (*prep_status)(menu_prep* p);
    void (*prep_start)(void);
    void (*prep_stop)(void);
} menu_host;
void menu_set_host(const menu_host* h);

/* (pc-polish) dialogs over the menu (menu_view.dialog) */
enum { MENU_DLG_NONE, MENU_DLG_RESET, MENU_DLG_QUIT, MENU_DLG_KEEP, MENU_DLG_PENDING,
       MENU_DLG_PREP_START, MENU_DLG_PREP_STOP };   /* (prepall) "Prepare all levels?" / "Stop preparing?" */
#define MENU_KEEP_SECONDS 15             /* "Keep these display settings?" reverts after this long */
/* Quit to desktop: the confirmation (Confirm quits through host.quit, Back cancels). With the menu closed it opens alone
 * over the game (the pause menu's "Quit to Desktop", the title menu's, the window's close button); 1 if shown. */
int  menu_quit_request(void);
/* the quit confirmation is showing (window.c: a second close button press quits at once) */
int  menu_quit_showing(void);
/* (menu) the number of changes staged and not applied yet (every option is staged until Apply) */
int  menu_pending(void);
/* the Keep / Revert countdown (menu_tick calls it; tests with a fake clock) */
void menu_keep_tick(void);

/* ---- state ---- */
void menu_open(void);
void menu_open_page(int page);           /* (pc-small) open on a main page (MENU_PAGE_*) */
void menu_close(void);
int  menu_is_open(void);
/* a navigation event from a device (dev: MENU_DEV_*, the button hints follow it); 1 if the menu used it */
int  menu_nav_event(menu_nav nav, int dev);
/* The window thread, every turn of its loop (~60 times a second while the menu is open): the navigation events of
 * every device (runtime/input.c input_nav_poll: keyboard, mouse, controllers; Esc / the PS button open the menu
 * through host.request_open) and a binding being captured (input_capture_poll). */
void menu_tick(void);
/* a binding capture finished (INPUT_CAPTURE_KEY / BUTTON / CANCELLED, the key or button) - menu_tick, tests */
void menu_capture_result(int r, int code);
/* mouse, client pixels: move (hover; drags a slider / the scroll bar while the left button is held on it), button down
 * (1 left, 2 right), left button up (the end of a drag), wheel (+1 up / -1 down per notch: scrolls the list) */
void menu_mouse_move(int x, int y);
void menu_mouse_button(int x, int y, int button);
void menu_mouse_up(int x, int y);
void menu_mouse_wheel(int x, int y, int delta);
/* (pc-menu2) the animations (list scroll, the selection band) up to now_s seconds; the renderer calls it before each
 * picture; 1 while something still moves */
int  menu_animate(double now_s);
/* (pc-menu2) when the last input event reached the menu (QPC seconds; latency statistics) */
double menu_last_input_time(void);
/* the device of the last input (hints) */
int  menu_device(void);
/* Changes since the last call (anything that changes the picture: state, settings_serial, the size): the
 * overlay redraws when this differs from what it drew. */
uint32_t menu_version(void);
/* binding capture: 1 while the menu waits for a key / button for a binding */
int  menu_capturing(void);

/* ---- what to draw (menu_draw.c) ---- */
typedef struct {
    int open;
    int page;                            /* MENU_PAGE_* (KEYS / PAD: sub-pages of Controls) */
    int sel;                             /* selected row */
    int scroll;                          /* first visible row */
    int nrows;
    menu_row rows[MENU_MAX_ROWS];
    int capture;                         /* waiting for a key/button (sel row) */
    int bind_slot;                       /* binding pages: the selected column (0 / 1) */
    int confirm_reset;                   /* "Reset <page> to defaults?" shown */
    int device;
    int hover_tab, hover_row, hover_btn; /* mouse (-1 none) */
    char title[MENU_TEXT];               /* "Options" */
    char page_title[MENU_TEXT];          /* the sub-page's title */
    /* (pc-polish) */
    int dialog;                          /* MENU_DLG_* */
    int dialog_only;                     /* only the dialog (Quit opened from the game's menus / the close button): no panel */
    char dlg_title[MENU_TEXT], dlg_text[3 * MENU_TEXT], dlg_yes[32], dlg_no[32];
    int pending;                         /* changes waiting for Apply: their number (the footer's status, Apply / Discard) */
    int dlg_buttons;                     /* (menu) 2 (yes / no) or 3 (yes / alt / no: Apply / Discard / Cancel) */
    int dlg_focus;                       /* (menu) the focused button: 0 yes, 1 alt, 2 no */
    char dlg_alt[32];
    /* (pc-menu2) */
    float scroll_f;                      /* the list's scroll as shown (rows, animated towards scroll) */
    float sel_f;                         /* the selection band's position as shown (rows, animated towards sel) */
    int drag;                            /* a slider (1) or the scroll bar (2) is being dragged with the mouse */
} menu_view;
void menu_get_view(menu_view* v, int client_w, int client_h);
const char* menu_page_name(int page);

/* ---- layout (shared by drawing and the mouse) ---- */
typedef struct { int x, y, w, h; } menu_rect;
typedef struct {
    float u;                             /* the unit: 1 at a 1080-pixel-high output */
    menu_rect panel, header, tabs[MENU_PAGE_N], list, desc, footer;
    int row_h, visible;                  /* row height, rows that fit */
    int first;                           /* (pc-menu2) the row shown in rows[0] (the list scrolls by pixels) */
    float scroll_f;                      /* the scroll the rects are for (rows) */
    menu_rect rows[MENU_MAX_ROWS];       /* visible rows (index = row - first; visible + 1 of them, the last ones may be
                                            partly outside the list: hit tests check list too) */
    menu_rect left[MENU_MAX_ROWS], right[MENU_MAX_ROWS];   /* the value's arrows */
    menu_rect btn[3];                    /* footer buttons, right to left: 0 back (close on a main page), 1 the select
                                            hint / (changes staged) Discard, 2 (changes staged) Apply */
    menu_rect tab_hint[2];               /* the page-switch hints left and right of the tabs (L1 / R1, Q / E) */
    menu_rect dlg, dlg_yes, dlg_no;      /* a dialog and its two buttons */
    menu_rect dlg3[3];                   /* (menu) a three-button dialog's buttons: yes, alt, no */
    menu_rect scrollbar;                 /* right of the rows (when they do not all fit) */
    int value_x;                         /* where the values column starts */
} menu_layout;
void menu_compute_layout(int client_w, int client_h, int nrows, int scroll, menu_layout* L);
/* (pc-menu2) the same with a fractional scroll (the list as it is shown while it scrolls) */
void menu_compute_layout_f(int client_w, int client_h, int nrows, float scroll, menu_layout* L);

/* ---- choices of a row (tests, the drawing of a value list) ---- */
int  menu_row_choice_text(int row_id, int k, char* buf, size_t cap);

/* row ids */
enum {
    MENU_ROW_PRESET, MENU_ROW_RENDERER, MENU_ROW_SCALE, MENU_ROW_AUTO_MAX, MENU_ROW_SCALER, MENU_ROW_OUTLINES,
    MENU_ROW_LOOK, MENU_ROW_BLUR, MENU_ROW_FLICKER, MENU_ROW_INTERLACE,
    MENU_ROW_MODE, MENU_ROW_WINSIZE, MENU_ROW_MONITOR, MENU_ROW_ASPECT, MENU_ROW_HUD, MENU_ROW_PACING, MENU_ROW_VSYNC, MENU_ROW_FPS,
    MENU_ROW_MASTER, MENU_ROW_MUSIC, MENU_ROW_EFFECTS, MENU_ROW_BACKGROUND,
    MENU_ROW_VIBRATION, MENU_ROW_VIB_STRENGTH, MENU_ROW_INVERT_X, MENU_ROW_INVERT_Y, MENU_ROW_DEADZONE,
    MENU_ROW_DEADZONE_R, MENU_ROW_LIGHTBAR,
    MENU_ROW_KEYS, MENU_ROW_PAD,
    MENU_ROW_RESET,                      /* "Reset to defaults" (every page) */
    MENU_ROW_FRAME_RATE,                 /* (pc-fps) Display > Frame rate: [display] frame_rate */
    MENU_ROW_VRR,                        /* (pc-fps) Display > Variable refresh: read-only status (MENU_ITEM_INFO) */
    /* (pc-polish) */
    MENU_ROW_RESOLUTION,                 /* Display > Resolution: window size (windowed) / display mode (fullscreen); staged */
    MENU_ROW_APPLY,                      /* "Apply changes" (staged options) */
    MENU_ROW_QUIT,                       /* "Quit to desktop" (every main page) */
    MENU_ROW_SPEAKERS,                   /* Audio > Speakers: the game's own */
    MENU_ROW_INV_BINO, MENU_ROW_INV_TURRET,   /* Controls: the game's own Invert Binocucom / Turret */
    MENU_ROW_RMODE,                      /* (r2-m2) Graphics > Rendering: [graphics] renderer_mode (Modern / Reference) */
    MENU_ROW_MSAA,                       /* (r2-m8) Graphics > Anti-aliasing (MSAA): [graphics] msaa */
    MENU_ROW_LIGHTING,                   /* (light) Graphics > Lighting: [graphics] lighting (Enhanced / Original) */
    MENU_ROW_TEXTURES,                   /* (tex) Graphics > Textures: [graphics] textures (Enhanced / Original) */
    /* (menu) */
    MENU_ROW_GLOOK,                      /* Graphics > Look: [graphics] look (Retro / Faithful [/ Reimagined]) */
    MENU_ROW_GFX_ADV, MENU_ROW_CTL_ADV,  /* "Advanced graphics" / "Advanced controls" (sub-pages) */
    MENU_ROW_INVERT,                     /* Controls > Invert camera: Off / Vertical / Horizontal / Both */
    MENU_ROW_TVFX,                       /* Advanced graphics > TV effects: [graphics] filters */
    /* (hdr) Display > HDR, HDR brightness, HDR peak brightness: [display] hdr, hdr_paper_white, hdr_peak */
    MENU_ROW_HDR, MENU_ROW_HDR_PAPER, MENU_ROW_HDR_PEAK,
    MENU_ROW_INTRO,                      /* (fastload) Display > Start-up intro: [game] intro (Skip / Show) */
    MENU_ROW_TAA,                        /* (upscale) Graphics > Temporal anti-aliasing: [graphics] taa (Off / On) */
    MENU_ROW_PREPARE,                    /* (prepall) Graphics > Prepare all levels (Reimagined): an action with a status */
    MENU_ROW_BIND0 = 100,                /* binding rows: MENU_ROW_BIND0 + action */
    MENU_ROW_BIND_RESET = 99,
};
