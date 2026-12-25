/* clip.c: display objects and timelines.
 *
 * A sprite's display list is rebuilt the way Flash Player does it: advancing one
 * frame applies that frame's PlaceObject/RemoveObject tags; a goto replays the
 * tags between the current and the target frame (from frame 1 when going back)
 * into a per-depth plan, then reconciles: an instance that the plan keeps (same
 * character, made by the same PlaceObject) survives with its variables and
 * timeline, the rest are removed or created. Only the target frame's actions
 * and sounds run. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flash.h"

const FlCxform CX_IDENT = {{256, 256, 256, 256}, {0, 0, 0, 0}};
const FlMatrix M_IDENT = {1, 0, 0, 1, 0, 0};

void mat_mul(const FlMatrix *a, const FlMatrix *b, FlMatrix *o)
{
    FlMatrix r;
    r.a = b->a * a->a + b->c * a->b;
    r.b = b->b * a->a + b->d * a->b;
    r.c = b->a * a->c + b->c * a->d;
    r.d = b->b * a->c + b->d * a->d;
    r.tx = b->a * a->tx + b->c * a->ty + b->tx;
    r.ty = b->b * a->tx + b->d * a->ty + b->ty;
    *o = r;
}

void mat_apply(const FlMatrix *m, float x, float y, float *ox, float *oy)
{
    *ox = m->a * x + m->c * y + m->tx;
    *oy = m->b * x + m->d * y + m->ty;
}

void cx_mul(const FlCxform *a, const FlCxform *b, FlCxform *o)
{
    /* a applied first, then b (the parent's) */
    FlCxform r;
    for (int i = 0; i < 4; i++) {
        r.mul[i] = (int16_t)((a->mul[i] * b->mul[i]) >> 8);
        r.add[i] = (int16_t)(((a->add[i] * b->mul[i]) >> 8) + b->add[i]);
    }
    *o = r;
}

/* ------------------------------------------------------------------ pool */

static Clip *alloc_clip(void)
{
    for (int n = 0; n < 4096; n++) {
        int i = (P.pool_hint + n) % 4096;
        if (i == 0)
            continue;   /* index 0 is never used: makes stale-handle bugs visible */
        if (!P.pool[i]) {
            Clip *c = calloc(1, sizeof(Clip));
            c->idx = (uint16_t)i;
            c->gen = ++P.gens[i];
            P.pool[i] = c;
            P.pool_hint = i + 1;
            return c;
        }
    }
    plat_log("clip pool exhausted");
    abort();
}

static void kid_insert(Clip *p, Clip *c)
{
    if (p->nkids == p->capkids) {
        p->capkids = p->capkids ? p->capkids * 2 : 8;
        p->kids = realloc(p->kids, sizeof(Clip *) * p->capkids);
    }
    int i = p->nkids;
    while (i > 0 && p->kids[i - 1]->depth > c->depth) {
        p->kids[i] = p->kids[i - 1];
        i--;
    }
    p->kids[i] = c;
    p->nkids++;
    c->parent = p;
}

static void kid_remove(Clip *p, Clip *c)
{
    for (int i = 0; i < p->nkids; i++)
        if (p->kids[i] == c) {
            memmove(&p->kids[i], &p->kids[i + 1], sizeof(Clip *) * (p->nkids - i - 1));
            p->nkids--;
            return;
        }
}

Clip *clip_child_at(Clip *c, int depth)
{
    for (int i = 0; i < c->nkids; i++)
        if (c->kids[i]->depth == depth)
            return c->kids[i];
    return NULL;
}

Clip *clip_child_by_name(Clip *c, Str *name)
{
    for (int i = 0; i < c->nkids; i++)
        if (c->kids[i]->name && c->kids[i]->name->key == name->key)
            return c->kids[i];
    return NULL;
}

void clip_free(Clip *c)
{
    for (int i = 0; i < c->nkids; i++) {
        c->kids[i]->parent = NULL;
        clip_free(c->kids[i]);
    }
    free(c->kids);
    props_clear(&c->vars);
    P.pool[c->idx] = NULL;
    c->alive = false;
    free(c);
}

static void remove_child(Clip *p, Clip *c)
{
    kid_remove(p, c);
    c->parent = NULL;
    clip_free(c);
}

/* ------------------------------------------------------------------ sprites */

static void apply_frame(Clip *c, int frame);
static void build_button(Clip *c);

static int do_type(int ch)
{
    switch (g_chars[ch].kind) {
    case CH_SPRITE: return DO_SPRITE;
    case CH_SHAPE: return DO_SHAPE;
    case CH_MORPH: return DO_MORPH;
    case CH_BUTTON: return DO_BUTTON;
    case CH_TEXT: return DO_TEXT;
    default: return -1;
    }
}

Clip *clip_new(int type, int ch, Clip *parent)
{
    Clip *c = alloc_clip();
    c->alive = true;
    c->type = (uint8_t)type;
    c->ch = (uint16_t)ch;
    c->m = M_IDENT;
    c->cx = CX_IDENT;
    c->visible = true;
    c->xscale = c->yscale = 100;
    /* AVM1's execution list: a clip joins it when it is made (a sprite's
     * first-frame children right after the sprite); it runs newest first.
     * Checked tick by tick against Ruffle, see player.c */
    c->exec_order = ++P.exec_counter;
    c->born = P.frame_counter;
    if (type == DO_SPRITE) {
        c->spr = &g_sprites[ch ? g_chars[ch].idx : 0];
        c->nframes = c->spr->nframes;
        c->frame = 0;
        c->playing = true;
    } else if (type == DO_TEXT) {
        const FlText *t = &g_texts[g_chars[ch].idx];
        c->text = g_str[t->text];
    }
    if (parent)
        c->parent = parent;
    return c;
}

/* Enter frame 1 of a new sprite: its children appear at once, its frame-1 actions
 * are queued. */
static void sprite_start(Clip *c)
{
    c->frame = 1;
    if (c->nframes > 0)
        apply_frame(c, 1);
}

void clip_goto_first(Clip *c)
{
    sprite_start(c);
}

static Clip *create_from_op(Clip *p, const FlOp *op, int frame)
{
    int t = do_type(op->ch);
    if (t < 0)
        return NULL;   /* sounds, fonts: not display objects */
    Clip *k = clip_new(t, op->ch, p);
    k->depth = op->depth;
    k->place_frame = (uint16_t)frame;
    if (op->flags & PF_MATRIX)
        k->m = g_matrices[op->matrix];
    if (op->flags & PF_CXFORM)
        k->cx = g_cxforms[op->cxform];
    if (op->flags & PF_RATIO)
        k->ratio = op->ratio;
    if (op->flags & PF_NAME)
        k->name = g_str[op->name];
    if (op->flags & PF_CLIP)
        k->clipdepth = op->clipdepth;
    k->ev_first = op->ev_first;
    k->ev_count = op->ev_count;
    kid_insert(p, k);
    if (t == DO_SPRITE) {
        /* as in Flash: a new sprite's load event is queued as it is made, even
         * mid-action (a goto), before its first frame's scripts. Waiting for the
         * next pass cost the toads a step each time they turned around. */
        player_clip_made(k);
        sprite_start(k);
    }
    else if (t == DO_BUTTON)
        build_button(k);
    return k;
}

#ifdef KOOPA_HOST
/* the Mac build's probes: put a character on a clip, as a timeline would */
Clip *clip_host_place(Clip *p, int ch, int depth)
{
    FlOp op;
    memset(&op, 0, sizeof op);
    op.ch = (uint16_t)ch;
    op.depth = (uint16_t)depth;
    op.flags = PF_CHAR;
    return create_from_op(p, &op, p->frame);
}
#endif

static void apply_move(Clip *k, const FlOp *op)
{
    if ((op->flags & PF_CHAR) && op->ch != k->ch) {
        int t = do_type(op->ch);
        /* a "replace": the instance keeps its place and takes the new character.
         * Shapes and morphs swap freely; anything else is rare. */
        if (t == DO_SHAPE || t == DO_MORPH) {
            k->ch = op->ch;
            k->type = (uint8_t)t;
        }
    }
    if ((op->flags & PF_MATRIX) && !k->script_moved) {
        k->m = g_matrices[op->matrix];
        k->have_cached = false;
    }
    if (op->flags & PF_CXFORM)
        k->cx = g_cxforms[op->cxform];
    if (op->flags & PF_RATIO)
        k->ratio = op->ratio;
    if (op->flags & PF_CLIP)
        k->clipdepth = op->clipdepth;
}

static void queue_frame_scripts(Clip *c, int frame)
{
    const FlFrame *f = &g_frames[c->spr->frame_first + frame - 1];
    for (int i = 0; i < f->act_count; i++)
        player_queue_script(c, g_frame_actions[f->act_first + i]);
    for (int i = 0; i < f->snd_count; i++) {
        const FlSoundStart *s = &g_sound_starts[f->snd_first + i];
        plat_sound_start(s->sound, s);
    }
}

/* Applies one frame's tags in order (normal playback). */
static void apply_frame(Clip *c, int frame)
{
    const FlFrame *f = &g_frames[c->spr->frame_first + frame - 1];
    for (uint32_t i = 0; i < f->op_count; i++) {
        const FlOp *op = &g_ops[f->op_first + i];
        Clip *k = clip_child_at(c, op->depth);
        if (op->type == OP_REMOVE) {
            if (k)
                remove_child(c, k);
        } else if (op->type == OP_PLACE) {
            if (k)
                remove_child(c, k);
            if (op->flags & PF_CHAR)
                create_from_op(c, op, frame);
        } else { /* OP_MOVE */
            if (k)
                apply_move(k, op);
            else if (op->flags & PF_CHAR)
                create_from_op(c, op, frame);
        }
    }
    queue_frame_scripts(c, frame);
}

/* ---- goto: replay into a plan, then reconcile */

typedef struct {
    bool used;
    uint16_t ch, place_frame, ratio, clipdepth, name;
    uint16_t ev_first, ev_count;
    bool has_m, has_cx, has_ratio, has_clip;
    FlMatrix m;
    FlCxform cx;
    Clip *keep;     /* existing instance this entry continues */
    const FlOp *placed;
    uint32_t stamp; /* the entry belongs to the current plan only if this matches */
} Plan;

#define MAX_DEPTH 2048
static Plan plan_buf[MAX_DEPTH];
static uint32_t plan_stamp;
static uint16_t touched[MAX_DEPTH];
static int ntouched;

/* The plan's entry for a depth, cleared the first time this plan touches it,
 * so a goto does not clear the whole table. */
static Plan *plan_entry(int depth)
{
    Plan *e = &plan_buf[depth];
    if (e->stamp != plan_stamp) {
        memset(e, 0, sizeof *e);
        e->stamp = plan_stamp;
        touched[ntouched++] = (uint16_t)depth;
    }
    return e;
}

static void plan_op(const FlOp *op, int frame)
{
    if (op->depth >= MAX_DEPTH)
        return;
    Plan *e = plan_entry(op->depth);
    if (op->type == OP_REMOVE) {
        e->used = false;
        return;
    }
    if (op->type == OP_PLACE || (!e->used && (op->flags & PF_CHAR))) {
        uint32_t st = e->stamp;
        memset(e, 0, sizeof *e);
        e->stamp = st;
        e->used = true;
        e->ch = op->ch;
        e->place_frame = (uint16_t)frame;
        e->placed = op;
        e->ev_first = op->ev_first;
        e->ev_count = op->ev_count;
        e->name = (op->flags & PF_NAME) ? op->name : 0;
    } else if (!e->used) {
        return;
    } else if ((op->flags & PF_CHAR) && op->ch != e->ch) {
        e->ch = op->ch;
    }
    if (op->flags & PF_MATRIX) {
        e->has_m = true;
        e->m = g_matrices[op->matrix];
    }
    if (op->flags & PF_CXFORM) {
        e->has_cx = true;
        e->cx = g_cxforms[op->cxform];
    }
    if (op->flags & PF_RATIO) {
        e->has_ratio = true;
        e->ratio = op->ratio;
    }
    if (op->flags & PF_CLIP) {
        e->has_clip = true;
        e->clipdepth = op->clipdepth;
    }
}

void clip_goto(Clip *c, int target, bool play)
{
    if (c->type != DO_SPRITE || c->nframes == 0)
        return;
    if (target < 1)
        target = 1;
    if (target > c->nframes)
        target = c->nframes;
    c->playing = play;
    if (target == c->frame)
        return;

    Plan *pl = plan_buf;
    /* the plan buffer is static; a nested goto (from a created child's frame 1)
     * never happens during planning, only after it */
    plan_stamp++;
    ntouched = 0;
    int from;
    if (target < c->frame) {
        from = 1;
    } else {
        from = c->frame + 1;
        for (int i = 0; i < c->nkids; i++) {
            Clip *k = c->kids[i];
            if (k->depth >= MAX_DEPTH)
                continue;
            Plan *e = plan_entry(k->depth);
            e->used = true;
            e->ch = k->ch;
            e->place_frame = k->place_frame;
            e->keep = k;
        }
    }
    for (int fr = from; fr <= target; fr++) {
        const FlFrame *f = &g_frames[c->spr->frame_first + fr - 1];
        for (uint32_t i = 0; i < f->op_count; i++)
            plan_op(&g_ops[f->op_first + i], fr);
    }
    if (target < c->frame) {
        /* match existing instances to the rebuilt plan */
        for (int i = 0; i < c->nkids; i++) {
            Clip *k = c->kids[i];
            if (k->depth >= MAX_DEPTH)
                continue;
            Plan *e = &pl[k->depth];
            if (e->stamp == plan_stamp && e->used && e->ch == k->ch && e->place_frame == k->place_frame)
                e->keep = k;
        }
    }
    /* remove instances the plan drops */
    for (int i = c->nkids - 1; i >= 0; i--) {
        Clip *k = c->kids[i];
        if (k->depth >= MAX_DEPTH)
            continue;
        Plan *e = &pl[k->depth];
        if (e->stamp != plan_stamp || !e->used || e->keep != k)
            remove_child(c, k);
    }
    /* copy the plan into a compact list first: creating children can re-enter
     * clip_goto (a child's frame-1 action is only queued, but be safe) */
    /* depths in increasing order (insertion sort: plans are small) */
    for (int i = 1; i < ntouched; i++) {
        uint16_t d = touched[i];
        int j = i;
        while (j > 0 && touched[j - 1] > d) {
            touched[j] = touched[j - 1];
            j--;
        }
        touched[j] = d;
    }
    int n = 0;
    Plan stackcopy[32];
    Plan *copy = ntouched <= 32 ? stackcopy : malloc(sizeof(Plan) * ntouched);
    for (int i = 0; i < ntouched; i++)
        if (pl[touched[i]].used)
            copy[n++] = pl[touched[i]];
    for (int i = 0; i < n; i++) {
        Plan *e = &copy[i];
        Clip *k = e->keep;
        if (k) {
            if (e->ch != k->ch) {
                int t = do_type(e->ch);
                if (t == DO_SHAPE || t == DO_MORPH) {
                    k->ch = e->ch;
                    k->type = (uint8_t)t;
                }
            }
            if (e->has_m && !k->script_moved) {
                k->m = e->m;
                k->have_cached = false;
            }
            if (e->has_cx)
                k->cx = e->cx;
            if (e->has_ratio)
                k->ratio = e->ratio;
            if (e->has_clip)
                k->clipdepth = e->clipdepth;
        } else {
            FlOp op = *e->placed;
            op.type = OP_PLACE;
            op.ch = e->ch;
            op.flags = PF_CHAR;
            if (e->has_m) {
                op.flags |= PF_MATRIX;
            }
            if (e->name)
                op.flags |= PF_NAME;
            Clip *nk = create_from_op(c, &op, e->place_frame);
            if (nk) {
                if (e->has_m)
                    nk->m = e->m;
                if (e->has_cx)
                    nk->cx = e->cx;
                nk->ratio = e->ratio;
                nk->clipdepth = e->clipdepth;
            }
        }
    }
    if (copy != stackcopy)
        free(copy);
    c->frame = target;
    queue_frame_scripts(c, target);
}

int clip_find_label(Clip *c, Str *label)
{
    if (c->type != DO_SPRITE)
        return 0;
    for (int i = 0; i < c->nframes; i++) {
        int l = g_frames[c->spr->frame_first + i].label;
        if (l && g_str[l]->key == label->key)
            return i + 1;
    }
    return 0;
}

/* Normal playback: called once per tick by the player for playing sprites. */
void clip_advance(Clip *c)
{
    if (c->type != DO_SPRITE || !c->playing || c->nframes <= 1)
        return;
    if (c->frame >= c->nframes)
        clip_goto(c, 1, true);
    else {
        c->frame++;
        apply_frame(c, c->frame);
    }
}

/* ------------------------------------------------------------------ buttons */

static void build_button(Clip *c)
{
    const FlButton *b = &g_buttons[g_chars[c->ch].idx];
    int bit = c->bstate == 2 ? 4 : c->bstate == 1 ? 2 : 1;
    for (int i = c->nkids - 1; i >= 0; i--)
        remove_child(c, c->kids[i]);
    for (int i = 0; i < b->rec_count; i++) {
        const FlButtonRec *r = &g_button_recs[b->rec_first + i];
        if (!(r->states & bit))
            continue;
        int t = do_type(r->ch);
        if (t < 0)
            continue;
        Clip *k = clip_new(t, r->ch, c);
        k->depth = r->depth;
        k->m = g_matrices[r->matrix];
        k->cx = g_cxforms[r->cxform];
        kid_insert(c, k);
        if (t == DO_SPRITE)
            sprite_start(k);
    }
}

void clip_button_state(Clip *c, int state)
{
    if (c->bstate == state)
        return;
    c->bstate = (uint8_t)state;
    build_button(c);
}

/* Hit area of a button in its own space. */
bool button_hit_bounds(Clip *c, const FlMatrix *m, float *x0, float *y0, float *x1, float *y1)
{
    const FlButton *b = &g_buttons[g_chars[c->ch].idx];
    bool any = false;
    for (int i = 0; i < b->rec_count; i++) {
        const FlButtonRec *r = &g_button_recs[b->rec_first + i];
        if (!(r->states & 8))
            continue;
        int t = do_type(r->ch);
        if (t < 0)
            continue;
        Clip tmp;
        memset(&tmp, 0, sizeof tmp);
        tmp.type = (uint8_t)t;
        tmp.ch = r->ch;
        tmp.alive = true;
        FlMatrix mm;
        mat_mul(&g_matrices[r->matrix], m, &mm);
        float a0, b0, a1, b1;
        if (t == DO_SPRITE) {
            /* hit areas made of sprites: use the sprite's first frame shapes */
            continue;
        }
        tmp.m = M_IDENT;
        if (clip_bounds(&tmp, &mm, &a0, &b0, &a1, &b1)) {
            if (!any) {
                *x0 = a0; *y0 = b0; *x1 = a1; *y1 = b1;
                any = true;
            } else {
                if (a0 < *x0) *x0 = a0;
                if (b0 < *y0) *y0 = b0;
                if (a1 > *x1) *x1 = a1;
                if (b1 > *y1) *y1 = b1;
            }
        }
    }
    return any;
}

/* ------------------------------------------------------------------ geometry */

void clip_global_matrix(Clip *c, FlMatrix *out)
{
    FlMatrix m = c->m;
    for (Clip *p = c->parent; p; p = p->parent)
        mat_mul(&m, &p->m, &m);
    *out = m;
}

static bool rect_bounds(const FlRect *r, const FlMatrix *m, float *x0, float *y0, float *x1, float *y1)
{
    float xs[4], ys[4];
    float ax = r->xmin / 20.0f, bx = r->xmax / 20.0f, ay = r->ymin / 20.0f, by = r->ymax / 20.0f;
    mat_apply(m, ax, ay, &xs[0], &ys[0]);
    mat_apply(m, bx, ay, &xs[1], &ys[1]);
    mat_apply(m, ax, by, &xs[2], &ys[2]);
    mat_apply(m, bx, by, &xs[3], &ys[3]);
    *x0 = *x1 = xs[0];
    *y0 = *y1 = ys[0];
    for (int i = 1; i < 4; i++) {
        if (xs[i] < *x0) *x0 = xs[i];
        if (xs[i] > *x1) *x1 = xs[i];
        if (ys[i] < *y0) *y0 = ys[i];
        if (ys[i] > *y1) *y1 = ys[i];
    }
    return true;
}

const FlRect *clip_shape_rect(Clip *c)
{
    if (c->type == DO_SHAPE)
        return &g_shapes[g_chars[c->ch].idx].bounds;
    if (c->type == DO_MORPH) {
        const FlMorph *mo = &g_morphs[g_chars[c->ch].idx];
        /* the state rendered for this ratio */
        int best = mo->st_first;
        for (int i = 0; i < mo->st_count; i++)
            if (g_morph_states[mo->st_first + i].ratio <= c->ratio)
                best = mo->st_first + i;
        return &g_shapes[g_morph_states[best].shape].bounds;
    }
    if (c->type == DO_TEXT)
        return &g_texts[g_chars[c->ch].idx].bounds;
    return NULL;
}

/* Bounds of c's content under matrix m (m maps c's own space). */
bool clip_bounds(Clip *c, const FlMatrix *m, float *x0, float *y0, float *x1, float *y1)
{
    const FlRect *r = clip_shape_rect(c);
    if (r)
        return rect_bounds(r, m, x0, y0, x1, y1);
    bool any = false;
    for (int i = 0; i < c->nkids; i++) {
        Clip *k = c->kids[i];
        FlMatrix km;
        mat_mul(&k->m, m, &km);
        float a0, b0, a1, b1;
        if (!clip_bounds(k, &km, &a0, &b0, &a1, &b1))
            continue;
        if (!any) {
            *x0 = a0; *y0 = b0; *x1 = a1; *y1 = b1;
            any = true;
        } else {
            if (a0 < *x0) *x0 = a0;
            if (b0 < *y0) *y0 = b0;
            if (a1 > *x1) *x1 = a1;
            if (b1 > *y1) *y1 = b1;
        }
    }
    return any;
}

bool clip_hittest(Clip *a, Clip *b)
{
    if (!a || !b)
        return false;
    FlMatrix ma, mb;
    clip_global_matrix(a, &ma);
    clip_global_matrix(b, &mb);
    float ax0, ay0, ax1, ay1, bx0, by0, bx1, by1;
    if (!clip_bounds(a, &ma, &ax0, &ay0, &ax1, &ay1))
        return false;
    if (!clip_bounds(b, &mb, &bx0, &by0, &bx1, &by1))
        return false;
    bool hit = ax0 <= bx1 && bx0 <= ax1 && ay0 <= by1 && by0 <= ay1;
#ifdef KOOPA_HOST
    static int dbg = -1;
    if (dbg < 0)
        dbg = getenv("KOOPA_HIT") != NULL;
    if (dbg && hit && a->name)
        fprintf(stderr, "  hit %s[%.0f,%.0f %.0f,%.0f] ch%d vs ch%d d%d (in ch%d d%d) [%.0f,%.0f %.0f,%.0f]\n", a->name->s,
                ax0, ay0, ax1, ay1, a->ch, b->ch, b->depth, b->parent ? b->parent->ch : -1,
                b->parent ? b->parent->depth : -1, bx0, by0, bx1, by1);
#endif
    return hit;
}

/* ------------------------------------------------------------------ properties */

static const char *const PROP_NAMES[] = {
    "_x", "_y", "_xscale", "_yscale", "_currentframe", "_totalframes", "_alpha",
    "_visible", "_width", "_height", "_rotation", "_target", "_framesloaded", "_name",
    "_droptarget", "_url", "_highquality", "_focusrect", "_soundbuftime", "_quality",
    "_xmouse", "_ymouse",
};
#define NPROPS ((int)(sizeof PROP_NAMES / sizeof PROP_NAMES[0]))
static Str *prop_keys[NPROPS];

int clip_prop_index(Str *name)
{
    if (!prop_keys[0])
        for (int i = 0; i < NPROPS; i++)
            prop_keys[i] = str_c(PROP_NAMES[i])->key;
    if (name->len == 0 || name->s[0] != '_')
        return -1;
    for (int i = 0; i < NPROPS; i++)
        if (prop_keys[i] == name->key)
            return i;
    return -1;
}

static void cache_transform(Clip *c)
{
    if (c->have_cached)
        return;
    FlMatrix *m = &c->m;
    c->xscale = sqrt(m->a * m->a + m->b * m->b) * 100.0;
    c->yscale = sqrt(m->c * m->c + m->d * m->d) * 100.0;
    if (m->a * m->d - m->b * m->c < 0)
        c->yscale = -c->yscale;
    c->rotation = atan2(m->b, m->a) * 180.0 / M_PI;
    c->have_cached = true;
}

static void rebuild_matrix(Clip *c)
{
    double r = c->rotation * M_PI / 180.0;
    double xs = c->xscale / 100.0, ys = c->yscale / 100.0;
    c->m.a = (float)(xs * cos(r));
    c->m.b = (float)(xs * sin(r));
    c->m.c = (float)(-ys * sin(r));
    c->m.d = (float)(ys * cos(r));
}

Str *clip_target_path(Clip *c)
{
    char buf[512];
    char tmp[512];
    buf[0] = 0;
    for (Clip *p = c; p && p->parent; p = p->parent) {
        snprintf(tmp, sizeof tmp, "/%s%s", p->name ? p->name->s : "instance", buf);
        strcpy(buf, tmp);
    }
    if (!buf[0])
        strcpy(buf, "/");
    return str_c(buf);
}

static void local_mouse(Clip *c, float *x, float *y)
{
    FlMatrix g;
    clip_global_matrix(c, &g);
    float det = g.a * g.d - g.b * g.c;
    if (det == 0) {
        *x = *y = 0;
        return;
    }
    float dx = P.mouse_x - g.tx, dy = P.mouse_y - g.ty;
    *x = (g.d * dx - g.c * dy) / det;
    *y = (-g.b * dx + g.a * dy) / det;
}

void clip_get_prop(Clip *c, int prop, Value *out)
{
    float x0, y0, x1, y1;
    switch (prop) {
    case 0: *out = v_num(c->m.tx); break;
    case 1: *out = v_num(c->m.ty); break;
    case 2: cache_transform(c); *out = v_num(c->xscale); break;
    case 3: cache_transform(c); *out = v_num(c->yscale); break;
    case 4: *out = v_num(c->type == DO_SPRITE ? c->frame : 1); break;
    case 5: *out = v_num(c->type == DO_SPRITE ? c->nframes : 1); break;
    case 6: *out = v_num(c->cx.mul[3] * 100.0 / 256.0); break;
    case 7: *out = v_bool(c->visible); break;
    case 8:
    case 9:
        if (clip_bounds(c, &c->m, &x0, &y0, &x1, &y1))
            *out = v_num(prop == 8 ? x1 - x0 : y1 - y0);
        else
            *out = v_num(0);
        break;
    case 10: cache_transform(c); *out = v_num(c->rotation); break;
    case 11: *out = v_str(clip_target_path(c)); break;
    case 12: *out = v_num(c->type == DO_SPRITE ? c->nframes : 1); break;
    case 13: *out = c->name ? v_str(c->name) : v_str(g_str[0]); break;
    case 20:
    case 21: {
        float x, y;
        local_mouse(c, &x, &y);
        *out = v_num(prop == 20 ? x : y);
        break;
    }
    case 16: *out = v_num(1); break;
    case 19: *out = v_str(str_c("HIGH")); break;
    default: *out = v_undef(); break;
    }
}

void clip_set_prop(Clip *c, int prop, Value v)
{
    double n = to_num(v);
    switch (prop) {
    case 0: if (!isnan(n)) { c->m.tx = (float)n; c->script_moved = true; } break;
    case 1: if (!isnan(n)) { c->m.ty = (float)n; c->script_moved = true; } break;
    case 2: if (!isnan(n)) { cache_transform(c); c->xscale = n; rebuild_matrix(c); c->script_moved = true; } break;
    case 3: if (!isnan(n)) { cache_transform(c); c->yscale = n; rebuild_matrix(c); c->script_moved = true; } break;
    case 6: if (!isnan(n)) c->cx.mul[3] = (int16_t)(n * 256.0 / 100.0); break;
    case 7: c->visible = to_bool(v); break;
    case 10: if (!isnan(n)) { cache_transform(c); c->rotation = n; rebuild_matrix(c); c->script_moved = true; } break;
    case 13: c->name = to_str(v); break;
    case 8:
    case 9: {
        float x0, y0, x1, y1;
        if (isnan(n) || !clip_bounds(c, &c->m, &x0, &y0, &x1, &y1))
            break;
        cache_transform(c);
        double cur = prop == 8 ? x1 - x0 : y1 - y0;
        if (cur > 0) {
            if (prop == 8)
                c->xscale *= n / cur;
            else
                c->yscale *= n / cur;
            rebuild_matrix(c);
            c->script_moved = true;
        }
        break;
    }
    default: break;
    }
}
