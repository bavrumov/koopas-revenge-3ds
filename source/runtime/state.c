/* state.c: savestates. Not in the original game: the port's suspend feature.
 *
 * A state is the whole runtime between two ticks (the action queue is empty
 * then): every clip in the pool with its slot and generation, so the clip
 * handles held in variables stay valid, the objects reachable from variables,
 * and the player's counters. Strings are written out and interned again.
 *
 * The game's SharedObject (its three save slots) is stored by name only and
 * re-attached to the live one on load: loading a state must never roll back
 * what the player saved. Lives, coins and level progress are the game's own
 * variables, so those do come back.
 *
 * A load parses and checks the whole file before it replaces anything. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flash.h"

Obj *so_get(Str *name);
void player_state_reset(void);

#define MAGIC 0x5353524bu   /* "KRSS" */
#define VERSION 1

/* tables this build was made with: a state from another build won't load */
static uint32_t build_sig(void)
{
    uint32_t h = 2166136261u;
    int parts[] = {g_nchars, g_nscripts, g_nstrings, g_nimages, (int)sizeof(Clip)};
    for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; i++)
        h = (h ^ (uint32_t)parts[i]) * 16777619u;
    return h;
}

/* ------------------------------------------------------------------ writing */

typedef struct {
    uint8_t *b;
    size_t n, cap;
} Buf;

static void put(Buf *w, const void *p, size_t n)
{
    if (w->n + n > w->cap) {
        while (w->n + n > w->cap)
            w->cap = w->cap ? w->cap * 2 : 65536;
        w->b = realloc(w->b, w->cap);
    }
    memcpy(w->b + w->n, p, n);
    w->n += n;
}

static void put8(Buf *w, uint8_t v) { put(w, &v, 1); }
static void put16(Buf *w, uint16_t v) { put(w, &v, 2); }
static void put32(Buf *w, uint32_t v) { put(w, &v, 4); }
static void putf(Buf *w, float v) { put(w, &v, 4); }
static void putd(Buf *w, double v) { put(w, &v, 8); }

static void put_str(Buf *w, const Str *s)
{
    if (!s) {
        put32(w, 0xffffffffu);
        return;
    }
    put32(w, s->len);
    put(w, s->s, s->len);
}

/* objects get ids in the order they are first met; 0 is none */
enum { OK_PLAIN, OK_KEY, OK_MOUSE, OK_SO_CLASS, OK_MATH, OK_SO, OK_SO_DATA };

typedef struct {
    Obj **o;
    int n, cap;
} ObjList;

static uint32_t obj_id(ObjList *l, Obj *o)
{
    if (!o)
        return 0;
    for (int i = 0; i < l->n; i++)
        if (l->o[i] == o)
            return (uint32_t)i + 1;
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->o = realloc(l->o, sizeof *l->o * l->cap);
    }
    l->o[l->n++] = o;
    return (uint32_t)l->n;
}

static Obj *so_of_data(Obj *o)
{
    for (int i = 0; i < P.nshared; i++) {
        Value *dv = props_get(&P.shared[i]->props, str_c("data"));
        if (dv && dv->t == V_OBJ && dv->u.o == o)
            return P.shared[i];
    }
    return NULL;
}

static int obj_kind(Obj *o)
{
    if (o == P.global_key) return OK_KEY;
    if (o == P.global_mouse) return OK_MOUSE;
    if (o == P.global_so) return OK_SO_CLASS;
    if (o == P.global_math) return OK_MATH;
    if (o->kind == OBJ_SHAREDOBJECT) return OK_SO;
    if (so_of_data(o)) return OK_SO_DATA;
    return OK_PLAIN;
}

static void put_value(Buf *w, ObjList *ol, Value v)
{
    put8(w, v.t);
    switch (v.t) {
    case V_NUM: putd(w, v.u.n); break;
    case V_BOOL: put8(w, v.u.b); break;
    case V_STR: put_str(w, v.u.s); break;
    case V_OBJ: put32(w, obj_id(ol, v.u.o)); break;
    case V_CLIP: put16(w, v.u.c.idx); put16(w, v.u.c.gen); break;
    default: break;
    }
}

static void put_props(Buf *w, ObjList *ol, const Props *ps)
{
    put32(w, (uint32_t)ps->n);
    for (int i = 0; i < ps->n; i++) {
        put_str(w, ps->p[i].name);
        put_value(w, ol, ps->p[i].v);
    }
}

bool state_save(const char *name, int32_t extra0, int32_t extra1)
{
    Buf w = {0};
    Buf objs = {0};   /* written after the clips, once every object has an id */
    ObjList ol = {0};

    put32(&w, MAGIC);
    put32(&w, VERSION);
    put32(&w, build_sig());
    put32(&w, (uint32_t)extra0);
    put32(&w, (uint32_t)extra1);
    put16(&w, P.root->idx);
    put32(&w, (uint32_t)P.pool_hint);
    put32(&w, P.exec_counter);
    put32(&w, P.frame_counter);
    put32(&w, P.rng);
    put8(&w, P.mouse_shown);
    put(&w, P.gens, sizeof P.gens);

    uint32_t nclips = 0;
    for (int i = 0; i < 4096; i++)
        nclips += P.pool[i] != NULL;
    put32(&w, nclips);
    for (int i = 0; i < 4096; i++) {
        Clip *c = P.pool[i];
        if (!c)
            continue;
        put16(&w, c->idx);
        put16(&w, c->gen);
        put8(&w, c->type);
        put16(&w, c->ch);
        put16(&w, c->depth);
        put16(&w, c->clipdepth);
        put16(&w, c->ratio);
        put16(&w, c->place_frame);
        put_str(&w, c->name);
        put16(&w, c->parent ? c->parent->idx : 0);
        putf(&w, c->m.a); putf(&w, c->m.b); putf(&w, c->m.c);
        putf(&w, c->m.d); putf(&w, c->m.tx); putf(&w, c->m.ty);
        put(&w, &c->cx, sizeof c->cx);
        put8(&w, c->visible);
        put8(&w, c->script_moved);
        putd(&w, c->xscale); putd(&w, c->yscale); putd(&w, c->rotation);
        put8(&w, c->have_cached);
        put32(&w, (uint32_t)c->frame);
        put32(&w, (uint32_t)c->nframes);
        put8(&w, c->playing);
        put8(&w, c->loaded);
        put32(&w, c->born);
        put16(&w, c->ev_first);
        put16(&w, c->ev_count);
        put8(&w, c->bstate);
        put_str(&w, c->text);
        put32(&w, c->exec_order);
        put_props(&w, &ol, &c->vars);
        put32(&w, (uint32_t)c->nkids);
        for (int k = 0; k < c->nkids; k++)
            put16(&w, c->kids[k]->idx);
    }

    /* objects: their kind, then (plain ones) their properties. Writing those
     * can meet new objects, which join the end of the list. */
    for (int i = 0; i < ol.n; i++) {
        Obj *o = ol.o[i];
        int k = obj_kind(o);
        put8(&objs, (uint8_t)k);
        if (k == OK_SO)
            put_str(&objs, o->so_name);
        else if (k == OK_SO_DATA)
            put_str(&objs, so_of_data(o)->so_name);
        else if (k == OK_PLAIN)
            put_props(&objs, &ol, &o->props);
    }
    put32(&w, (uint32_t)ol.n);
    put(&w, objs.b, objs.n);
    put32(&w, MAGIC);   /* end mark */

    plat_save_write(name, (const char *)w.b, w.n);
    plat_log("state saved: %s, %u clips, %d objects, %u KB", name, nclips, ol.n, (unsigned)(w.n >> 10));
    free(w.b);
    free(objs.b);
    free(ol.o);
    return true;
}

/* ------------------------------------------------------------------ reading */

typedef struct {
    const uint8_t *b;
    size_t n, p;
    bool bad;
} Rd;

static void get(Rd *r, void *out, size_t n)
{
    if (r->bad || r->p + n > r->n) {
        r->bad = true;
        memset(out, 0, n);
        return;
    }
    memcpy(out, r->b + r->p, n);
    r->p += n;
}

static uint8_t get8(Rd *r) { uint8_t v; get(r, &v, 1); return v; }
static uint16_t get16(Rd *r) { uint16_t v; get(r, &v, 2); return v; }
static uint32_t get32(Rd *r) { uint32_t v; get(r, &v, 4); return v; }
static float getf(Rd *r) { float v; get(r, &v, 4); return v; }
static double getd(Rd *r) { double v; get(r, &v, 8); return v; }

static Str *get_str(Rd *r)
{
    uint32_t n = get32(r);
    if (n == 0xffffffffu || r->bad)
        return NULL;
    if (r->p + n > r->n) {
        r->bad = true;
        return NULL;
    }
    Str *s = str_intern((const char *)r->b + r->p, n);
    r->p += n;
    return s;
}

/* values are read before the objects exist: an object reference keeps its id
 * in the pointer field until fix_value swaps in the object */
static Value get_value(Rd *r)
{
    Value v = v_undef();
    v.t = get8(r);
    switch (v.t) {
    case V_UNDEF: case V_NULL: break;
    case V_NUM: v.u.n = getd(r); break;
    case V_BOOL: v.u.b = get8(r) != 0; break;
    case V_STR: v.u.s = get_str(r); if (!v.u.s) v.u.s = str_c(""); break;
    case V_OBJ: v.u.o = (Obj *)(uintptr_t)get32(r); break;
    case V_CLIP: v.u.c.idx = get16(r); v.u.c.gen = get16(r); break;
    default: r->bad = true; break;
    }
    return v;
}

static void get_props(Rd *r, Props *ps)
{
    uint32_t n = get32(r);
    if (n > 100000) {
        r->bad = true;
        return;
    }
    for (uint32_t i = 0; i < n && !r->bad; i++) {
        Str *name = get_str(r);
        Value v = get_value(r);
        if (name)
            props_set(ps, name, v);
    }
}

static void fix_props(Props *ps, Obj **objs, uint32_t nobj, bool *bad)
{
    for (int i = 0; i < ps->n; i++) {
        Value *v = &ps->p[i].v;
        if (v->t != V_OBJ)
            continue;
        uint32_t id = (uint32_t)(uintptr_t)v->u.o;
        if (id == 0 || id > nobj) {
            *bad = true;
            *v = v_undef();
        } else {
            v->u.o = objs[id - 1];
        }
    }
}

static void free_unlinked(Clip **pool)
{
    for (int i = 0; i < 4096; i++)
        if (pool[i]) {
            free(pool[i]->kids);
            props_clear(&pool[i]->vars);
            free(pool[i]);
        }
}

bool state_load(const char *name, int32_t *extra0, int32_t *extra1)
{
    size_t cap = 8u << 20, len = 0;
    char *buf = malloc(cap);
    if (!buf || !plat_save_read(name, buf, cap, &len) || len == cap) {
        free(buf);
        return false;
    }
    Rd r = {(const uint8_t *)buf, len, 0, false};
    if (get32(&r) != MAGIC || get32(&r) != VERSION) {
        plat_log("state %s: not a state of this version", name);
        free(buf);
        return false;
    }
    if (get32(&r) != build_sig()) {
        plat_log("state %s: made by another build", name);
        free(buf);
        return false;
    }
    int32_t e0 = (int32_t)get32(&r), e1 = (int32_t)get32(&r);
    uint16_t root_idx = get16(&r);
    int pool_hint = (int)get32(&r);
    uint32_t exec_counter = get32(&r), frame_counter = get32(&r), rng = get32(&r);
    bool mouse_shown = get8(&r) != 0;
    static uint16_t gens[4096];
    get(&r, gens, sizeof gens);

    static Clip *pool[4096];
    static uint16_t *kid_idx[4096];
    static int kid_n[4096];
    memset(pool, 0, sizeof pool);
    memset(kid_idx, 0, sizeof kid_idx);
    uint32_t nclips = get32(&r);
    if (nclips > 4096)
        r.bad = true;
    static uint16_t parent_idx[4096];
    for (uint32_t i = 0; i < nclips && !r.bad; i++) {
        uint16_t idx = get16(&r);
        if (idx == 0 || idx >= 4096 || pool[idx]) {
            r.bad = true;
            break;
        }
        Clip *c = calloc(1, sizeof(Clip));
        pool[idx] = c;
        c->idx = idx;
        c->alive = true;
        c->gen = get16(&r);
        c->type = get8(&r);
        c->ch = get16(&r);
        c->depth = get16(&r);
        c->clipdepth = get16(&r);
        c->ratio = get16(&r);
        c->place_frame = get16(&r);
        c->name = get_str(&r);
        parent_idx[idx] = get16(&r);
        c->m.a = getf(&r); c->m.b = getf(&r); c->m.c = getf(&r);
        c->m.d = getf(&r); c->m.tx = getf(&r); c->m.ty = getf(&r);
        get(&r, &c->cx, sizeof c->cx);
        c->visible = get8(&r) != 0;
        c->script_moved = get8(&r) != 0;
        c->xscale = getd(&r); c->yscale = getd(&r); c->rotation = getd(&r);
        c->have_cached = get8(&r) != 0;
        c->frame = (int)get32(&r);
        c->nframes = (int)get32(&r);
        c->playing = get8(&r) != 0;
        c->loaded = get8(&r) != 0;
        c->born = get32(&r);
        c->ev_first = get16(&r);
        c->ev_count = get16(&r);
        c->bstate = get8(&r);
        c->text = get_str(&r);
        c->exec_order = get32(&r);
        get_props(&r, &c->vars);
        uint32_t nk = get32(&r);
        if (nk > 4096) {
            r.bad = true;
            break;
        }
        kid_n[idx] = (int)nk;
        kid_idx[idx] = malloc(sizeof(uint16_t) * (nk ? nk : 1));
        for (uint32_t k = 0; k < nk; k++)
            kid_idx[idx][k] = get16(&r);
        if (c->ch >= g_nchars || (c->type == DO_SPRITE && c->ch && g_chars[c->ch].kind != CH_SPRITE))
            r.bad = true;
        if (c->type == DO_SPRITE)
            c->spr = &g_sprites[c->ch ? g_chars[c->ch].idx : 0];
    }

    /* objects */
    uint32_t nobj = get32(&r);
    if (nobj > 100000)
        r.bad = true;
    Obj **objs = calloc(nobj ? nobj : 1, sizeof *objs);
    for (uint32_t i = 0; i < nobj && !r.bad; i++) {
        int k = get8(&r);
        switch (k) {
        case OK_KEY: objs[i] = P.global_key; break;
        case OK_MOUSE: objs[i] = P.global_mouse; break;
        case OK_SO_CLASS: objs[i] = P.global_so; break;
        case OK_MATH: objs[i] = P.global_math; break;
        case OK_SO: {
            Str *n = get_str(&r);
            objs[i] = n ? so_get(n) : NULL;
            break;
        }
        case OK_SO_DATA: {
            Str *n = get_str(&r);
            Obj *so = n ? so_get(n) : NULL;
            Value *dv = so ? props_get(&so->props, str_c("data")) : NULL;
            objs[i] = dv && dv->t == V_OBJ ? dv->u.o : NULL;
            break;
        }
        case OK_PLAIN:
            objs[i] = calloc(1, sizeof(Obj));
            objs[i]->kind = OBJ_PLAIN;
            get_props(&r, &objs[i]->props);
            break;
        default:
            r.bad = true;
        }
        if (!objs[i])
            r.bad = true;
    }
    if (get32(&r) != MAGIC)
        r.bad = true;

    /* link the tree, and resolve object references */
    for (int i = 0; i < 4096 && !r.bad; i++) {
        Clip *c = pool[i];
        if (!c)
            continue;
        if (parent_idx[i]) {
            if (!pool[parent_idx[i]])
                r.bad = true;
            else
                c->parent = pool[parent_idx[i]];
        }
        c->nkids = c->capkids = kid_n[i];
        c->kids = malloc(sizeof(Clip *) * (kid_n[i] ? kid_n[i] : 1));
        for (int k = 0; k < kid_n[i]; k++) {
            uint16_t ki = kid_idx[i][k];
            if (ki >= 4096 || !pool[ki])
                r.bad = true;
            c->kids[k] = ki < 4096 ? pool[ki] : NULL;
        }
        fix_props(&c->vars, objs, nobj, &r.bad);
    }
    for (uint32_t i = 0; i < nobj && !r.bad; i++)
        if (objs[i]->kind == OBJ_PLAIN && obj_kind(objs[i]) == OK_PLAIN)
            fix_props(&objs[i]->props, objs, nobj, &r.bad);
    if (root_idx >= 4096 || !pool[root_idx])
        r.bad = true;

    for (int i = 0; i < 4096; i++)
        free(kid_idx[i]);
    free(buf);
    if (r.bad) {
        plat_log("state %s is damaged: not loaded", name);
        free_unlinked(pool);
        free(objs);   /* plain objects made for it leak: small, and rare */
        return false;
    }

    /* the file is good: swap it in */
    player_stop_sounds();
    player_state_reset();
    clip_free(P.root);
    for (int i = 0; i < 4096; i++)
        if (P.pool[i]) {   /* nothing should be left, but be safe */
            free(P.pool[i]->kids);
            free(P.pool[i]);
            P.pool[i] = NULL;
        }
    memcpy(P.pool, pool, sizeof pool);
    memcpy(P.gens, gens, sizeof gens);
    P.root = pool[root_idx];
    P.pool_hint = pool_hint;
    P.exec_counter = exec_counter;
    P.frame_counter = frame_counter;
    P.rng = rng;
    P.mouse_shown = mouse_shown;
    free(objs);
    *extra0 = e0;
    *extra1 = e1;
    plat_log("state loaded: %s, %u clips, %u objects", name, nclips, nobj);
    return true;
}
