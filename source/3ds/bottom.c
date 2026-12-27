/* bottom.c: the bottom screen.
 *
 *   menus     the stage, scaled to the screen: touch it to use the menus
 *   world map a level list (locked levels greyed, as on the map), Save / Load
 *   in a level the game's status: lives, coins, babies, shell, the level's name
 *             and how far through it the koopa is
 *   paused    (START, or L + R) resume, save / load state, music, the game's own quit
 *             menu, exit
 *
 * Save / load state is the port's suspend: one slot, anywhere in the game
 * (state.c). It leaves the game's own three save slots alone.
 */
#include <3ds.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "bottom.h"
#include "gpu.h"
#include "../runtime/flash.h"
#include "../runtime/render.h"

#define BW 320
#define BH 240

#define C_BG 0x1d3b24ffu
#define C_PANEL 0x2e5a35ffu
#define C_PANEL_HI 0x4c8a4fffu
#define C_TEXT 0xf4f1dcffu
#define C_DIM 0xa9b8a0ffu
#define C_LOCK 0x8a978dffu
#define C_LOCKED_PANEL 0x22302affu
#define C_ACCENT 0xf7c531ffu
#define C_RED 0xd9453affu

static bool paused;
static int pause_sel;
static uint32_t pending_down;
static bool touch_down_prev;
static int map_scroll;
static int esc_ticks;

bool bottom_take_esc(void)
{
    if (esc_ticks > 0) {
        esc_ticks--;
        return true;
    }
    return false;
}

typedef struct { float x0, y0, x1, y1; } Rect;

static bool in_rect(const Rect *r, int x, int y)
{
    return x >= r->x0 && x < r->x1 && y >= r->y0 && y < r->y1;
}

/* the suspend slot: what it holds, and a message on the top screen */
#define STATE_FILE "suspend.state"
#define STATE_INFO "suspend.txt"
static char state_info[64];     /* "" when there is no state */
static char toast[64];
static int toast_left;          /* top-screen frames left to show it */

static void show_toast(const char *msg)
{
    snprintf(toast, sizeof toast, "%s", msg);
    toast_left = 40;    /* game frames: two seconds */
}

void bottom_init(void)
{
    size_t len = 0;
    if (plat_save_read(STATE_INFO, state_info, sizeof state_info - 1, &len))
        state_info[len] = 0;
    else
        state_info[0] = 0;
}

bool bottom_paused(void) { return paused; }

/* L + R opens and closes the pause menu, as START does. It acts when they are
 * let go, and only if no other button was down while both were held, so
 * L + R + START (quit) and L + R + SELECT (the cheat) still work. Watched on
 * every vblank, so a quick press between movie frames counts. */
static bool lr_held, lr_spoiled, lr_toggle;

static void lr_watch(uint32_t down, uint32_t held)
{
    const uint32_t lr = KEY_L | KEY_R;
    if ((held & lr) == lr) {
        if (!lr_held) {
            lr_held = true;
            lr_spoiled = false;
        }
        /* any other button, even one held from before (the circle pad and
         * touch aside: they drift and rest under a thumb) */
        const uint32_t ignore = lr | KEY_TOUCH | KEY_CPAD_LEFT | KEY_CPAD_RIGHT | KEY_CPAD_UP |
                                KEY_CPAD_DOWN | KEY_CSTICK_LEFT | KEY_CSTICK_RIGHT | KEY_CSTICK_UP |
                                KEY_CSTICK_DOWN;
        if ((down | held) & ~ignore)
            lr_spoiled = true;
    } else if (lr_held) {
        lr_held = false;
        if (!lr_spoiled)
            lr_toggle = true;
    }
}

void bottom_input_only(uint32_t down, uint32_t held)
{
    pending_down |= down;
    lr_watch(down, held);
}

/* ------------------------------------------------------------------ helpers */

static const FlMatrix ID = {1, 0, 0, 1, 0, 0};

static float text(float x, float y, float px, uint32_t col, const char *s)
{
    return text_line(FONT_SANS, false, px, x, y, col, s, &ID);
}

static float textb(float x, float y, float px, uint32_t col, const char *s)
{
    return text_line(FONT_SANS, true, px, x, y, col, s, &ID);
}

static void text_center(float cx, float y, float px, uint32_t col, const char *s, bool bold)
{
    float w = text_width(FONT_SANS, bold, px, s);
    text_line(FONT_SANS, bold, px, cx - w / 2, y, col, s, &ID);
}

static void icon(int ch, float cx, float cy, float scale)
{
    FlMatrix m = {scale, 0, 0, scale, cx, cy};
    render_shape(ch, &m, NULL);
}

static void panel(const Rect *r, uint32_t col)
{
    gpu_rect(r->x0, r->y0, r->x1, r->y1, col);
}

/* ------------------------------------------------------------------ levels */

typedef struct {
    const char *label;
    const char *name;
    int need;       /* unlocked when _root.levels > need (as on the map) */
} LevelInfo;

static const LevelInfo LEVELS[] = {
    {"PRACTICE", "Training Level", -100},
    {"W1L1", "Bowser's Castle 1", 0}, {"W1L2", "Bowser's Castle 2", 1}, {"W1L3", "Bowser's Castle 3", 2},
    {"W2L1", "Mushroom Forest 1", 3}, {"W2L2", "Mushroom Forest 2", 4}, {"W2L3", "Mushroom Forest 3", 5},
    {"W3L1", "Sky Mountain 1", 6}, {"W3L2", "Sky Mountain 2", 7}, {"W3L3", "Sky Mountain 3", 8},
    {"W4L1", "Dry Desert 1", 9}, {"W4L2", "Dry Desert 2", 10}, {"W4L3", "Dry Desert 3", 11},
    {"W5L1", "Mario's Castle 1", 12}, {"W5L2", "Mario's Castle 2", 13}, {"W5L3", "Mario's Castle 3", 14},
};
#define NLEVELS ((int)(sizeof LEVELS / sizeof LEVELS[0]))

static const char *level_name(const char *label)
{
    for (int i = 0; i < NLEVELS; i++)
        if (!strcmp(LEVELS[i].label, label))
            return LEVELS[i].name;
    if (!strcmp(label, "WSL1"))
        return "Pipe Passage";
    if (!strcmp(label, "WSL2"))
        return "Power-Up Pipe";
    if (!strcmp(label, "WSSL1"))
        return "Super Secret";
    return label;
}

static void goto_root_label(const char *label)
{
    int f = clip_find_label(P.root, str_c(label));
    if (f)
        clip_goto(P.root, f, false);
}

/* ------------------------------------------------------------------ touch */

static float mirror_s, mirror_ox, mirror_oy;
#define MIRROR_TOP 22

/* the menus' copy: under a header, as large as fits, centred */
static void mirror_layout(void)
{
    float sx = BW / g_stage_w, sy = (BH - MIRROR_TOP) / g_stage_h;
    mirror_s = sx < sy ? sx : sy;
    mirror_ox = (BW - g_stage_w * mirror_s) / 2;
    mirror_oy = MIRROR_TOP + (BH - MIRROR_TOP - g_stage_h * mirror_s) / 2;
}

static bool mirror_scene(const GameState *gs)
{
    if (gs->scene == SCENE_LEVEL)
        return gs->nbuttons > 0;     /* a dialog: tap its buttons */
    return strcmp(gs->label, "map") != 0;
}

bool bottom_touch_stage(const GameState *gs, float *x, float *y)
{
    if (paused || !mirror_scene(gs) || !(hidKeysHeld() & KEY_TOUCH))
        return false;
    touchPosition t;
    hidTouchRead(&t);
    if (t.py < MIRROR_TOP)
        return false;
    mirror_layout();
    *x = (t.px - mirror_ox) / mirror_s;
    *y = (t.py - mirror_oy) / mirror_s;
    return true;
}

/* ------------------------------------------------------------------ update */

enum { PM_RESUME, PM_SAVESTATE, PM_LOADSTATE, PM_MUSIC, PM_QUITLEVEL, PM_EXIT, PM_COUNT };
static const Rect PAUSE_ITEMS[PM_COUNT] = {
    {40, 28, 280, 56}, {40, 60, 280, 88}, {40, 92, 280, 120},
    {40, 124, 280, 152}, {40, 156, 280, 184}, {40, 188, 280, 216},
};

static Rect level_rect(int i)
{
    /* two columns under the header; row 0 is the training level */
    int row = i == 0 ? 0 : (i - 1) / 3 + 1;
    int col = i == 0 ? 0 : (i - 1) % 3;
    float y = 30 + row * 30 - map_scroll;
    if (i == 0)
        return (Rect){8, y, 156, y + 26};
    return (Rect){8 + col * 104, y, 8 + col * 104 + 100, y + 26};
}

static const Rect SAVE_BTN = {164, 30, 238, 56};
static const Rect LOAD_BTN = {242, 30, 312, 56};

BottomAction bottom_update(uint32_t down, uint32_t held, const GameState *gs)
{
    lr_watch(down, held);
    down |= pending_down;
    pending_down = 0;
    bool touch = (held & KEY_TOUCH) != 0;
    touchPosition t = {0, 0};
    if (touch)
        hidTouchRead(&t);
    bool tap = touch && !touch_down_prev;
    touch_down_prev = touch;

    bool lr = lr_toggle;
    lr_toggle = false;
    if ((down & KEY_START) || lr) {
        paused = !paused;
        pause_sel = 0;
        return BA_NONE;
    }
    if (paused) {
        if (down & KEY_DUP)
            pause_sel = (pause_sel + PM_COUNT - 1) % PM_COUNT;
        if (down & KEY_DDOWN)
            pause_sel = (pause_sel + 1) % PM_COUNT;
        int choose = -1;
        if (down & KEY_A)
            choose = pause_sel;
        if (down & KEY_B)
            choose = PM_RESUME;
        if (tap)
            for (int i = 0; i < PM_COUNT; i++)
                if (in_rect(&PAUSE_ITEMS[i], t.px, t.py))
                    choose = i;
        switch (choose) {
        case PM_RESUME:
            paused = false;
            break;
        case PM_SAVESTATE: {
            int loops, si = audio_music(&loops);
            plat_log("saving with music %d, %d loops", si, loops);
            if (state_save(STATE_FILE, si, loops)) {
                const char *where = gs->scene == SCENE_LEVEL ? level_name(gs->label) : gs->label[0] ? gs->label : "menu";
                snprintf(state_info, sizeof state_info, "%s, %d lives", where, gs->lives);
                plat_save_write(STATE_INFO, state_info, strlen(state_info));
                show_toast("State saved");
            } else {
                show_toast("Could not save the state");
            }
            paused = false;
            break;
        }
        case PM_LOADSTATE: {
            int32_t si, loops;
            if (!state_info[0])
                show_toast("No saved state yet");
            else if (state_load(STATE_FILE, &si, &loops)) {
                audio_music_restart(si, loops);
                show_toast("State loaded");
            } else {
                show_toast("This state can't be loaded (an older version?)");
            }
            paused = false;
            break;
        }
        case PM_MUSIC: {
            Value *mv = props_get(&P.root->vars, str_c("musicon"));
            bool on = !(mv && to_bool(*mv));
            props_set(&P.root->vars, str_c("musicon"), v_bool(on));
            audio_set_music(on);
            break;
        }
        case PM_QUITLEVEL:
            /* the game's own quit menu: Esc for a moment */
            paused = false;
            esc_ticks = 3;
            break;
        case PM_EXIT:
            return BA_QUIT;
        default:
            break;
        }
        return BA_NONE;
    }
    if (!strcmp(gs->label, "map") && tap) {
        for (int i = 0; i < NLEVELS; i++) {
            Rect r = level_rect(i);
            if (in_rect(&r, t.px, t.py) && gs->levels > LEVELS[i].need) {
                goto_root_label(LEVELS[i].label);
                return BA_NONE;
            }
        }
        if (in_rect(&SAVE_BTN, t.px, t.py))
            goto_root_label("save");
        else if (in_rect(&LOAD_BTN, t.px, t.py))
            goto_root_label("load2");
    }
    return BA_NONE;
}

/* ------------------------------------------------------------------ drawing */

static float cur_fps;

static void header(const char *title)
{
    gpu_rect(0, 0, BW, 24, 0x10261aff);
    textb(8, 5, 13, C_ACCENT, title);
}

/* the frame rate, always in the top right corner (the movie's own rate is 20) */
static void fps_badge(void)
{
    char v[24];
    snprintf(v, sizeof v, "%.0f fps", cur_fps);
    float w = text_width(FONT_SANS, true, 10, v);
    gpu_rect(BW - w - 12, 4, BW - 4, 20, 0x000000a0u);
    textb(BW - w - 8, 6, 10, cur_fps >= 19.5f || cur_fps == 0 ? C_DIM : C_RED, v);
}

static void stat_card(float x, int ch, float iscale, const char *label, int value)
{
    Rect r = {x, 30, x + 96, 92};
    panel(&r, C_PANEL);
    icon(ch, x + 22, 61, iscale);
    char num[16];
    snprintf(num, sizeof num, "%d", value);
    textb(x + 44, 44, 22, C_TEXT, num);
    text(x + 44, 72, 10, C_DIM, label);
}

static uint32_t shell_color(const char *s)
{
    if (!strcmp(s, "green")) return 0x3fae49ffu;
    if (!strcmp(s, "red")) return 0xd9453affu;
    if (!strcmp(s, "blue")) return 0x3b6fd9ffu;
    return 0x9a9a9affu;
}

static void draw_level(const GameState *gs)
{
    header(level_name(gs->label));
    stat_card(8, 401, 0.9f, "LIVES", gs->lives);
    stat_card(112, 154, 0.9f, "COINS", gs->coins);
    stat_card(216, 400, 0.9f, "BABIES", gs->babies);

    Rect sh = {8, 100, 312, 132};
    panel(&sh, C_PANEL);
    gpu_rect(18, 108, 34, 124, shell_color(gs->shell));
    char line[64];
    const char *name = gs->shell[0] ? gs->shell : "none";
    snprintf(line, sizeof line, "Shell: %c%s", name[0] - 32 * (name[0] >= 'a' && name[0] <= 'z'), name + 1);
    textb(44, 108, 13, C_TEXT, line);

    Rect pr = {8, 140, 312, 172};
    panel(&pr, C_PANEL);
    text(18, 144, 10, C_DIM, "PROGRESS");
    gpu_rect(18, 158, 302, 166, 0x14301cff);
    if (gs->progress >= 0)
        gpu_rect(18, 158, 18 + 284 * gs->progress, 166, C_ACCENT);

    text(8, 186, 10, C_DIM, "A/B  jump, flutter      X/Y  run, fire");
    text(8, 202, 10, C_DIM, "Up  doors, pipes        SELECT  quit menu");
    text(8, 218, 10, C_DIM, "START or L+R  pause");
}

static void draw_map(const GameState *gs)
{
    header("World Map");
    for (int i = 0; i < NLEVELS; i++) {
        Rect r = level_rect(i);
        bool open = gs->levels > LEVELS[i].need;
        panel(&r, open ? C_PANEL : C_LOCKED_PANEL);
        if (open)
            gpu_rect(r.x0, r.y0, r.x0 + 3, r.y1, C_ACCENT);
        text(r.x0 + 7, r.y0 + 7, 10, open ? C_TEXT : C_LOCK, LEVELS[i].name);
    }
    panel(&SAVE_BTN, C_PANEL_HI);
    text_center((SAVE_BTN.x0 + SAVE_BTN.x1) / 2, SAVE_BTN.y0 + 6, 11, C_TEXT, "Save", true);
    panel(&LOAD_BTN, C_PANEL_HI);
    text_center((LOAD_BTN.x0 + LOAD_BTN.x1) / 2, LOAD_BTN.y0 + 6, 11, C_TEXT, "Load", true);
    char line[96];
    snprintf(line, sizeof line, "Lives %d   Coins %d   Levels %d/15", gs->lives, gs->coins, gs->levels > 15 ? 15 : gs->levels);
    text(8, 222, 11, C_DIM, line);
}

static void draw_mirror(void)
{
    mirror_layout();
    FlMatrix v = {mirror_s, 0, 0, mirror_s, mirror_ox, mirror_oy};
    gpu_set_view(&v);
    gpu_rect(0, 0, g_stage_w, g_stage_h, g_bgcolor);
    render_clip(P.root, &M_IDENT);
    gpu_set_view(&ID);
    /* cover what the movie drew outside the stage */
    gpu_rect(0, MIRROR_TOP, mirror_ox, BH, C_BG);
    gpu_rect(BW - mirror_ox, MIRROR_TOP, BW, BH, C_BG);
    gpu_rect(0, 0, BW, MIRROR_TOP, 0x10261aff);
    textb(8, 5, 11, C_ACCENT, "Touch screen");
    text(84, 6, 10, C_DIM, "tap the menu, or D-Pad + A on top");
}

static void draw_pause(void)
{
    gpu_rect(0, 0, BW, BH, 0x000000c0u);
    header("Paused");
    Value *mv = props_get(&P.root->vars, str_c("musicon"));
    bool music = mv && to_bool(*mv);
    char load_label[96];
    snprintf(load_label, sizeof load_label, state_info[0] ? "Load state: %s" : "Load state (none)", state_info);
    const char *labels[PM_COUNT] = {"Resume", "Save state", load_label, music ? "Music: On" : "Music: Off",
                                    "Quit level (game menu)", "Exit to HOME Menu"};
    for (int i = 0; i < PM_COUNT; i++) {
        const Rect *r = &PAUSE_ITEMS[i];
        panel(r, i == pause_sel ? C_PANEL_HI : C_PANEL);
        text_center((r->x0 + r->x1) / 2, r->y0 + 8, 12, i == PM_LOADSTATE && !state_info[0] ? C_DIM : C_TEXT,
                    labels[i], true);
    }
    text_center(BW / 2, 224, 10, C_DIM, "A choose   B resume   Y screenshot", false);
}

void bottom_draw(const GameState *gs, unsigned cpu_ms, float fps)
{
    cur_fps = fps;
    gpu_begin_screen(1, C_BG, &ID);
    if (gs->scene == SCENE_LEVEL && gs->nbuttons > 0)
        draw_mirror();
    else if (gs->scene == SCENE_LEVEL)
        draw_level(gs);
    else if (!strcmp(gs->label, "map"))
        draw_map(gs);
    else
        draw_mirror();
    if (paused)
        draw_pause();
    fps_badge();
    if (hidKeysHeld() & KEY_SELECT && hidKeysHeld() & KEY_R) {
        char dbg[64];
        int nt;
        unsigned tb;
        gpu_stats(&nt, &tb);
        snprintf(dbg, sizeof dbg, "%u ms  %d tex  %u KB  f%d", cpu_ms, nt, tb >> 10, gs->root_frame);
        gpu_rect(0, BH - 16, BW, BH, 0x000000c0u);
        text(4, BH - 14, 10, C_ACCENT, dbg);
    }
}

void bottom_draw_cursor(float x, float y)
{
    /* a small arrow */
    gpu_rect(x - 1, y - 1, x + 2, y + 12, 0x000000ffu);
    gpu_rect(x - 1, y - 1, x + 9, y + 2, 0x000000ffu);
    gpu_rect(x, y, x + 1, y + 11, 0xffffffffu);
    gpu_rect(x, y, x + 8, y + 1, 0xffffffffu);
    for (int i = 0; i < 7; i++)
        gpu_rect(x + i, y + i, x + i + 2, y + i + 2, i < 6 ? 0xffffffffu : 0x000000ffu);
}

void bottom_draw_top_overlay(const GameState *gs)
{
    (void)gs;
    if (toast_left > 0) {
        toast_left--;
        float w = text_width(FONT_SANS, true, 14, toast);
        float x = (TOP_W - w) / 2;
        gpu_rect(x - 10, 8, x + w + 10, 30, 0x000000c0u);
        text_line(FONT_SANS, true, 14, x, 12, 0xffffffffu, toast, &ID);
    }
    if (paused) {
        gpu_rect(0, 0, TOP_W, TOP_H, 0x00000080u);
        float w = text_width(FONT_SANS, true, 22, "PAUSED");
        text_line(FONT_SANS, true, 22, (TOP_W - w) / 2, 104, 0xffffffffu, "PAUSED", &ID);
    }
}
