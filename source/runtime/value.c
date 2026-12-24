/* value.c: AVM1 values for a SWF 6 movie — interned strings, conversions
 * (SWF 6 rules: undefined is 0 and "" as a number, strings are truthy only if
 * they convert to a non-zero number), and property tables. */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flash.h"

#define INTERN_BUCKETS 1024
static Str *buckets[INTERN_BUCKETS];
Str **g_str;

static uint32_t hash_bytes(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

static Str *intern_raw(const char *s, size_t n)
{
    uint32_t h = hash_bytes(s, n);
    Str **b = &buckets[h & (INTERN_BUCKETS - 1)];
    for (Str *e = *b; e; e = e->next)
        if (e->hash == h && e->len == n && memcmp(e->s, s, n) == 0)
            return e;
    Str *e = malloc(sizeof(Str) + n + 1);
    memcpy(e->s, s, n);
    e->s[n] = 0;
    e->len = (uint32_t)n;
    e->hash = h;
    e->key = NULL;
    e->next = *b;
    *b = e;
    return e;
}

Str *str_intern(const char *s, size_t n)
{
    Str *e = intern_raw(s, n);
    if (!e->key) {
        char tmp[256];
        char *low = n < sizeof tmp ? tmp : malloc(n + 1);
        for (size_t i = 0; i < n; i++)
            low[i] = (char)tolower((unsigned char)s[i]);
        Str *k = intern_raw(low, n);
        k->key = k;
        e->key = k;
        if (low != tmp)
            free(low);
    }
    return e;
}

Str *str_c(const char *s) { return str_intern(s, strlen(s)); }

Value v_obj(Obj *o)
{
    Value v;
    v.t = V_OBJ;
    v.u.o = o;
    return v;
}

Value v_clip(Clip *c)
{
    Value v;
    if (!c)
        return v_undef();
    v.t = V_CLIP;
    v.u.c.idx = c->idx;
    v.u.c.gen = c->gen;
    return v;
}

Clip *to_clip(Value v)
{
    if (v.t != V_CLIP)
        return NULL;
    Clip *c = P.pool[v.u.c.idx];
    if (!c || !c->alive || c->gen != v.u.c.gen)
        return NULL;
    return c;
}

static double str_to_num(Str *s)
{
    const char *p = s->s;
    while (isspace((unsigned char)*p))
        p++;
    if (!*p)
        return NAN;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        char *e;
        long v = strtol(p + 2, &e, 16);
        return *e ? NAN : (double)v;
    }
    char *e;
    double d = strtod(p, &e);
    while (isspace((unsigned char)*e))
        e++;
    if (*e)
        return NAN;
    return d;
}

double to_num(Value v)
{
    switch (v.t) {
    case V_UNDEF:
    case V_NULL:
        return 0;   /* SWF 6 */
    case V_BOOL:
        return v.u.b ? 1 : 0;
    case V_NUM:
        return v.u.n;
    case V_STR:
        return str_to_num(v.u.s);
    default:
        return NAN;
    }
}

Str *num_to_str(double n)
{
    char buf[40];
    if (isnan(n))
        return str_c("NaN");
    if (isinf(n))
        return str_c(n > 0 ? "Infinity" : "-Infinity");
    if (n == floor(n) && fabs(n) < 1e15)
        snprintf(buf, sizeof buf, "%.0f", n);
    else
        snprintf(buf, sizeof buf, "%.15g", n);
    if (strcmp(buf, "-0") == 0)
        strcpy(buf, "0");
    return str_c(buf);
}

Str *to_str(Value v)
{
    switch (v.t) {
    case V_UNDEF:
        return g_str[0];  /* "" in SWF 6 */
    case V_NULL:
        return str_c("null");
    case V_BOOL:
        return str_c(v.u.b ? "true" : "false");
    case V_NUM:
        return num_to_str(v.u.n);
    case V_STR:
        return v.u.s;
    case V_CLIP: {
        Clip *c = to_clip(v);
        return c ? clip_target_path(c) : g_str[0];
    }
    default:
        return str_c("[object Object]");
    }
}

bool to_bool(Value v)
{
    switch (v.t) {
    case V_UNDEF:
    case V_NULL:
        return false;
    case V_BOOL:
        return v.u.b;
    case V_NUM:
        return v.u.n != 0 && !isnan(v.u.n);
    case V_STR: {
        double d = str_to_num(v.u.s);
        return d != 0 && !isnan(d);
    }
    case V_CLIP:
        return to_clip(v) != NULL;
    default:
        return true;
    }
}

bool abstract_eq(Value a, Value b)
{
    if (a.t == V_CLIP && b.t == V_CLIP)
        return to_clip(a) == to_clip(b);
    if (a.t == b.t) {
        switch (a.t) {
        case V_UNDEF:
        case V_NULL:
            return true;
        case V_BOOL:
            return a.u.b == b.u.b;
        case V_NUM:
            return a.u.n == b.u.n;
        case V_STR:
            return a.u.s == b.u.s;   /* interned */
        case V_OBJ:
            return a.u.o == b.u.o;
        default:
            return false;
        }
    }
    if ((a.t == V_UNDEF || a.t == V_NULL) && (b.t == V_UNDEF || b.t == V_NULL))
        return true;
    if (a.t == V_UNDEF || a.t == V_NULL || b.t == V_UNDEF || b.t == V_NULL)
        return false;
    if (a.t == V_CLIP || b.t == V_CLIP || a.t == V_OBJ || b.t == V_OBJ) {
        /* objects convert to their string (clips: their path) */
        return to_str(a) == to_str(b);
    }
    return to_num(a) == to_num(b);
}

Value abstract_less(Value a, Value b)
{
    if (a.t == V_STR && b.t == V_STR)
        return v_bool(strcmp(a.u.s->s, b.u.s->s) < 0);
    double x = to_num(a), y = to_num(b);
    if (isnan(x) || isnan(y))
        return v_undef();
    return v_bool(x < y);
}

Value *props_get(Props *ps, Str *name)
{
    Str *k = name->key;
    for (int i = 0; i < ps->n; i++)
        if (ps->p[i].name->key == k)
            return &ps->p[i].v;
    return NULL;
}

void props_set(Props *ps, Str *name, Value v)
{
    Value *e = props_get(ps, name);
    if (e) {
        *e = v;
        return;
    }
    if (ps->n == ps->cap) {
        ps->cap = ps->cap ? ps->cap * 2 : 8;
        ps->p = realloc(ps->p, sizeof(Prop) * ps->cap);
    }
    ps->p[ps->n].name = name;
    ps->p[ps->n].v = v;
    ps->n++;
}

void props_clear(Props *ps)
{
    free(ps->p);
    ps->p = NULL;
    ps->n = ps->cap = 0;
}
