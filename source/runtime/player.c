/* player.c: the frame loop.
 *
 * Each tick walks the display tree (a clip, then its children from the highest
 * depth down, as AVM1's execution list runs newest first): a clip's first visit
 * queues its load event, later visits queue enterFrame, then a playing sprite
 * advances a frame (a clip made during this tick waits for the next). The queued
 * actions — frame scripts, clip events, button actions — run after the walk, in
 * order, including those queued while running. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flash.h"

Player P;

typedef struct {
    Clip *clip;     /* checked alive by handle */
    uint16_t gen;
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
    queue[qtail].clip = c;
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
        Clip *c = P.pool[it.clip ? it.clip->idx : 0];
        /* the clip may have been removed by an earlier action */
        if (!c || c != it.clip || c->gen != it.gen || !c->alive)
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

static void visit(Clip *c)
{
    if (c->type == DO_SPRITE) {
        if (!c->loaded) {
            c->loaded = true;
            queue_events(c, EV_LOAD);
        } else {
            queue_events(c, EV_ENTERFRAME);
        }
        if (c->born != P.frame_counter)
            clip_advance(c);
    }
    if (c->type != DO_SPRITE && c->type != DO_BUTTON)
        return;
    /* children can change while advancing: walk a snapshot by handle */
    int n = c->nkids;
    if (n == 0)
        return;
    Value tmp[256];
    Value *h = n <= 256 ? tmp : malloc(sizeof(Value) * n);
    for (int i = 0; i < n; i++)
        h[i] = v_clip(c->kids[i]);
    for (int i = n - 1; i >= 0; i--) {
        Clip *k = to_clip(h[i]);
        if (k && k->parent == c)
            visit(k);
    }
    if (h != tmp)
        free(h);
}

/* ------------------------------------------------------------------ mouse */

static Clip *hover;        /* button or clip with mouse events under the mouse */
static uint16_t hover_gen;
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
    Clip *h = hover && P.pool[hover->idx] == hover && hover->gen == hover_gen && hover->alive ? hover : NULL;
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
        hover = now;
        hover_gen = now ? now->gen : 0;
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
    P.frame_counter++;
    update_mouse();
    player_run_queue();
    visit(P.root);
    player_run_queue();
}

void player_stop_sounds(void)
{
    plat_sound_stop_all();
}
