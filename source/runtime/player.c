/* player.c: the frame loop.
 *
 * Each tick runs the sprites in AVM1's execution order: newest first, by when
 * each was made (Clip.exec_order), not by depth. The game depends on it: the
 * ground's script starts a jump, and whether it runs before or after the jump
 * clip decides the jump's height; two wall pieces that both touch the koopa
 * push the level whichever way runs first. Matched tick for tick against
 * Ruffle with tools/instrument_swf.py (docs/reference-traces.md).
 * A sprite's load event is queued when it is made; each pass then queues its
 * enterFrame and advances it a frame (one made this tick waits for the next).
 * The queued actions (frame scripts, clip events, button actions) run after the
 * pass, in order, including those queued while running. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flash.h"

Player P;

typedef struct {
    uint16_t idx, gen;  /* the clip, as a handle: it may be gone when the item runs */
    uint16_t script;
} QItem;

#define QMAX 4096
static QItem queue[QMAX];
static int qhead, qtail;

void player_queue_script(Clip *c, int script)
{
    int next = (qtail + 1) % QMAX;
    if (next == qhead) {
        plat_log("action queue full");
        return;
    }
    queue[qtail].idx = c->idx;
    queue[qtail].gen = c->gen;
    queue[qtail].script = (uint16_t)script;
    qtail = next;
}

void player_run_queue(void)
{
    int guard = 0;
    while (qhead != qtail && guard++ < 100000) {
        QItem it = queue[qhead];
        qhead = (qhead + 1) % QMAX;
        Clip *c = P.pool[it.idx];
        /* the clip may have been removed by an earlier action */
        if (!c || c->gen != it.gen || !c->alive)
            continue;
        vm_run(it.script, c);
    }
}

static void queue_events(Clip *c, int mask)
{
    for (int i = 0; i < c->ev_count; i++) {
        const FlEvent *e = &g_events[c->ev_first + i];
        if (e->mask & mask)
            player_queue_script(c, e->script);
    }
}

void player_clip_made(Clip *c)
{
    c->loaded = true;
    queue_events(c, EV_LOAD);
}

static void run_sprite(Clip *c)
{
    if (!c->loaded) {
        c->loaded = true;
        queue_events(c, EV_LOAD);
    } else {
        queue_events(c, EV_ENTERFRAME);
    }
    if (c->born != P.frame_counter)
        clip_advance(c);
}

typedef struct {
    uint32_t order;
    Value h;
} ExecEnt;

static ExecEnt *exec_list;
static int exec_n, exec_cap;

/* the sprites on the execution list (only_new: those that have not run yet) */
static void collect(Clip *c, bool only_new)
{
    if (c->type == DO_SPRITE && c->exec_order && (!only_new || !c->loaded)) {
        if (exec_n == exec_cap) {
            exec_cap = exec_cap ? exec_cap * 2 : 1024;
            exec_list = realloc(exec_list, sizeof *exec_list * exec_cap);
        }
        exec_list[exec_n].order = c->exec_order;
        exec_list[exec_n].h = v_clip(c);
        exec_n++;
    }
    if (c->type == DO_SPRITE || c->type == DO_BUTTON)
        for (int i = 0; i < c->nkids; i++)
            collect(c->kids[i], only_new);
}

static int newest_first(const void *a, const void *b)
{
    uint32_t x = ((const ExecEnt *)a)->order, y = ((const ExecEnt *)b)->order;
    return x < y ? 1 : x > y ? -1 : 0;
}

static void run_pass(bool only_new)
{
    exec_n = 0;
    collect(P.root, only_new);
    qsort(exec_list, exec_n, sizeof *exec_list, newest_first);
    /* run by handle: a sprite's actions can remove others */
    int n = exec_n;
    ExecEnt *snap = malloc(sizeof *snap * (n ? n : 1));
    memcpy(snap, exec_list, sizeof *snap * n);
    for (int i = 0; i < n; i++) {
        Clip *c = to_clip(snap[i].h);
        if (c && (!only_new || !c->loaded))
            run_sprite(c);
    }
    free(snap);
}

static bool any_new(Clip *c)
{
    if (c->type == DO_SPRITE && c->exec_order && !c->loaded)
        return true;
    if (c->type == DO_SPRITE || c->type == DO_BUTTON)
        for (int i = 0; i < c->nkids; i++)
            if (any_new(c->kids[i]))
                return true;
    return false;
}

static void visit_all(void)
{
    run_pass(false);
    /* sprites made during the pass (placed by a frame advance) get their load
     * event in this tick too */
    for (int guard = 0; guard < 32 && any_new(P.root); guard++)
        run_pass(true);
}

/* ------------------------------------------------------------------ mouse */

static Value hover;        /* button or clip with mouse events under the mouse (a handle) */
static bool was_down;

static void run_button_cond(Clip *b, uint16_t cond)
{
    if (b->type == DO_BUTTON) {
        const FlButton *bt = &g_buttons[g_chars[b->ch].idx];
        for (int i = 0; i < bt->act_count; i++) {
            const FlButtonAct *a = &g_button_acts[bt->act_first + i];
            if (a->cond & cond)
                player_queue_script(b->parent ? b->parent : b, a->script);
        }
    } else if (cond & 0x0001) {
        queue_events(b, EV_ROLLOVER);
    }
}

bool button_hit_bounds(Clip *c, const FlMatrix *m, float *x0, float *y0, float *x1, float *y1);
void clip_button_state(Clip *c, int state);

static bool has_mouse_events(Clip *c)
{
    for (int i = 0; i < c->ev_count; i++)
        if (g_events[c->ev_first + i].mask & EV_ROLLOVER)
            return true;
    return false;
}

/* topmost button (or rollOver clip) under the mouse; children drawn later are on top */
static Clip *pick(Clip *c, const FlMatrix *pm)
{
    if (!c->visible)
        return NULL;
    FlMatrix m;
    mat_mul(&c->m, pm, &m);
    if (c->type == DO_BUTTON) {
        float x0, y0, x1, y1;
        if (button_hit_bounds(c, &m, &x0, &y0, &x1, &y1) &&
            P.mouse_x >= x0 && P.mouse_x <= x1 && P.mouse_y >= y0 && P.mouse_y <= y1)
            return c;
        return NULL;
    }
    if (c->type != DO_SPRITE)
        return NULL;
    for (int i = c->nkids - 1; i >= 0; i--) {
        Clip *hit = pick(c->kids[i], &m);
        if (hit)
            return hit;
    }
    if (has_mouse_events(c)) {
        float x0, y0, x1, y1;
        if (clip_bounds(c, &m, &x0, &y0, &x1, &y1) &&
            P.mouse_x >= x0 && P.mouse_x <= x1 && P.mouse_y >= y0 && P.mouse_y <= y1)
            return c;
    }
    return NULL;
}

Clip *player_pick(void)
{
    return pick(P.root, &M_IDENT);
}

void player_mouse(float x, float y, bool down)
{
    P.mouse_x = x;
    P.mouse_y = y;
    P.mouse_down = down;
}

static void update_mouse(void)
{
    Clip *h = to_clip(hover);
    Clip *now = player_pick();
    bool down = P.mouse_down;
    if (now != h) {
        if (h) {
            if (h->type == DO_BUTTON)
                clip_button_state(h, 0);
            run_button_cond(h, was_down ? 0x0010 : 0x0002);
        }
        if (now) {
            if (now->type == DO_BUTTON)
                clip_button_state(now, down ? 2 : 1);
            run_button_cond(now, down ? 0x0080 : 0x0001);
        }
        hover = v_clip(now);
    } else if (now) {
        if (down && !was_down) {
            if (now->type == DO_BUTTON)
                clip_button_state(now, 2);
            run_button_cond(now, 0x0004);
        } else if (!down && was_down) {
            if (now->type == DO_BUTTON)
                clip_button_state(now, 1);
            run_button_cond(now, 0x0008);
        }
    }
    was_down = down;
}

/* ------------------------------------------------------------------ main loop */

void player_init(void)
{
    memset(&P, 0, sizeof P);
    g_str = malloc(sizeof(Str *) * g_nstrings);
    for (int i = 0; i < g_nstrings; i++)
        g_str[i] = str_c(g_strings[i]);
    P.rng = 0x1234567u;
    P.mouse_shown = true;
    P.global_key = calloc(1, sizeof(Obj));
    P.global_key->kind = OBJ_KEY;
    P.global_mouse = calloc(1, sizeof(Obj));
    P.global_mouse->kind = OBJ_MOUSE;
    P.global_so = calloc(1, sizeof(Obj));
    P.global_so->kind = OBJ_SHAREDOBJECT_CLASS;
    P.global_math = calloc(1, sizeof(Obj));
    P.global_math->kind = OBJ_MATH;
    P.frame_counter = 1;
    P.root = clip_new(DO_SPRITE, 0, NULL);
    P.root->frame = 1;
    /* frame 1 of the root */
    clip_goto_first(P.root);
    player_run_queue();
}

void player_tick(void)
{
    /* input is handled between frames, as in Flash: what a click makes runs
     * and advances in the frame that follows */
    update_mouse();
    player_run_queue();
    P.frame_counter++;
    visit_all();
    player_run_queue();
}

void player_stop_sounds(void)
{
    plat_sound_stop_all();
}

void player_state_reset(void)
{
    qhead = qtail = 0;
    hover = v_undef();
    was_down = false;
}
