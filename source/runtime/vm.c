/* vm.c: the operations the recompiled AVM1 scripts (source/gen/scripts.c) call.
 * Each script is a C function that drives this small value stack; branches are
 * C gotos. Variable lookup follows SWF 6: case-insensitive names, the current
 * target's variables, then its child instances, then its properties. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flash.h"

static Vm *cur;

static inline void push(Vm *vm, Value v)
{
    if (vm->sp < 64)
        vm->stack[vm->sp++] = v;
}

static inline Value pop(Vm *vm)
{
    if (vm->sp == 0)
        return v_undef();
    return vm->stack[--vm->sp];
}

void vm_run(int script, Clip *self)
{
    Vm vm;
    memset(&vm, 0, sizeof vm);
    vm.self = vm.target = vm.orig = self;
    Vm *prev = cur;
    cur = &vm;
    g_scripts[script](&vm);
    cur = prev;
}

void vm_push_num(Vm *vm, double n) { push(vm, v_num(n)); }
void vm_push_str(Vm *vm, int s) { push(vm, v_str(g_str[s])); }
void vm_push_bool(Vm *vm, bool b) { push(vm, v_bool(b)); }
void vm_push_undef(Vm *vm) { push(vm, v_undef()); }
void vm_push_null(Vm *vm) { Value v; v.t = V_NULL; v.u.n = 0; push(vm, v); }
void vm_push_reg(Vm *vm, int r) { push(vm, r < 4 ? vm->regs[r] : v_undef()); }
void vm_store_reg(Vm *vm, int r)
{
    if (r < 4 && vm->sp > 0)
        vm->regs[r] = vm->stack[vm->sp - 1];
}
bool vm_pop_bool(Vm *vm) { return to_bool(pop(vm)); }

void vm_unimpl(Vm *vm, const char *what)
{
    (void)vm;
    plat_log("unimplemented AVM1: %s", what);
}

/* ------------------------------------------------------------------ lookup */

static Str *k_root, *k_level0, *k_this, *k_parent, *k_key, *k_mouse, *k_so, *k_math, *k_data, *k_global;

static void init_keys(void)
{
    if (k_root)
        return;
    k_root = str_c("_root")->key;
    k_level0 = str_c("_level0")->key;
    k_this = str_c("this")->key;
    k_parent = str_c("_parent")->key;
    k_key = str_c("Key")->key;
    k_mouse = str_c("Mouse")->key;
    k_so = str_c("SharedObject")->key;
    k_math = str_c("Math")->key;
    k_data = str_c("data")->key;
    k_global = str_c("_global")->key;
}

static Value clip_get_member(Clip *c, Str *name)
{
    Value *v = props_get(&c->vars, name);
    if (v)
        return *v;
    Clip *k = clip_child_by_name(c, name);
    if (k)
        return v_clip(k);
    init_keys();
    if (name->key == k_parent)
        return v_clip(c->parent);
    if (name->key == k_root || name->key == k_level0)
        return v_clip(P.root);
    int pi = clip_prop_index(name);
    if (pi >= 0) {
        Value out;
        clip_get_prop(c, pi, &out);
        return out;
    }
    return v_undef();
}

static void clip_set_member(Clip *c, Str *name, Value v)
{
    int pi = clip_prop_index(name);
    if (pi >= 0) {
        clip_set_prop(c, pi, v);
        return;
    }
    props_set(&c->vars, name, v);
}

/* Resolves a target path: "/a/b", "_root.a.b", "a.b", "_parent", "..", "" (current). */
static Clip *resolve_path(Vm *vm, Str *path)
{
    init_keys();
    Clip *c = vm->target;
    const char *s = path->s;
    if (!*s)
        return c;
    if (*s == '/') {
        c = P.root;
        s++;
    }
    char part[128];
    while (*s && c) {
        int n = 0;
        while (*s && *s != '/' && *s != '.' && *s != ':' && n < 127) {
            if (s[0] == '.' && s[1] == '.')
                break;
            part[n++] = *s++;
        }
        part[n] = 0;
        if (n == 0 && s[0] == '.' && s[1] == '.') {
            c = c->parent;
            s += 2;
        } else if (n > 0) {
            Str *k = str_intern(part, n);
            if (k->key == k_root || k->key == k_level0)
                c = P.root;
            else if (k->key == k_parent)
                c = c->parent;
            else if (k->key == k_this)
                c = vm->self;
            else {
                Value v = clip_get_member(c, k);
                c = to_clip(v);
            }
        }
        if (*s == '/' || *s == '.' || *s == ':')
            s++;
    }
    return c;
}

static Value get_variable(Vm *vm, Str *name)
{
    init_keys();
    Str *k = name->key;
    if (k == k_root || k == k_level0)
        return v_clip(P.root);
    if (k == k_this)
        return v_clip(vm->self);
    /* paths: "a/b:c", "a.b" */
    const char *colon = strchr(name->s, ':');
    const char *dot = strchr(name->s, '.');
    if (colon || dot || name->s[0] == '/') {
        const char *sep = colon ? colon : strrchr(name->s, '.');
        Str *path = str_intern(name->s, sep - name->s);
        Str *var = str_c(sep + 1);
        Clip *c = resolve_path(vm, path);
        return c ? clip_get_member(c, var) : v_undef();
    }
    Clip *t = vm->target;
    if (t) {
        Value *v = props_get(&t->vars, name);
        if (v)
            return *v;
        Clip *ch = clip_child_by_name(t, name);
        if (ch)
            return v_clip(ch);
        if (k == k_parent)
            return v_clip(t->parent);
        int pi = clip_prop_index(name);
        if (pi >= 0) {
            Value out;
            clip_get_prop(t, pi, &out);
            return out;
        }
    }
    if (k == k_key)
        return v_obj(P.global_key);
    if (k == k_mouse)
        return v_obj(P.global_mouse);
    if (k == k_so)
        return v_obj(P.global_so);
    if (k == k_math)
        return v_obj(P.global_math);
    return v_undef();
}

void vm_GetVariable(Vm *vm)
{
    Str *name = to_str(pop(vm));
    push(vm, get_variable(vm, name));
}

void vm_SetVariable(Vm *vm)
{
    Value v = pop(vm);
    Str *name = to_str(pop(vm));
    const char *colon = strchr(name->s, ':');
    const char *dot = strrchr(name->s, '.');
    if (colon || dot) {
        const char *sep = colon ? colon : dot;
        Clip *c = resolve_path(vm, str_intern(name->s, sep - name->s));
        if (c)
            clip_set_member(c, str_c(sep + 1), v);
        return;
    }
    if (vm->target)
        clip_set_member(vm->target, name, v);
}

void vm_GetMember(Vm *vm)
{
    Str *name = to_str(pop(vm));
    Value o = pop(vm);
    Clip *c = to_clip(o);
    if (c) {
        push(vm, clip_get_member(c, name));
        return;
    }
    if (o.t == V_OBJ) {
        Value *v = props_get(&o.u.o->props, name);
        push(vm, v ? *v : v_undef());
        return;
    }
    push(vm, v_undef());
}

void vm_SetMember(Vm *vm)
{
    Value v = pop(vm);
    Str *name = to_str(pop(vm));
    Value o = pop(vm);
    Clip *c = to_clip(o);
    if (c)
        clip_set_member(c, name, v);
    else if (o.t == V_OBJ)
        props_set(&o.u.o->props, name, v);
}

/* ------------------------------------------------------------------ SharedObject */

static void so_load(Obj *so)
{
    Obj *data = calloc(1, sizeof(Obj));
    props_set(&so->props, str_c("data"), v_obj(data));
    char buf[8192];
    size_t len;
    char fname[96];
    snprintf(fname, sizeof fname, "%s.sol", so->so_name->s);
    if (!plat_save_read(fname, buf, sizeof buf - 1, &len))
        return;
    buf[len] = 0;
    /* one property per line: name \t type \t value  (type: n number, s string, b bool, u undefined) */
    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl)
            *nl = 0;
        char *t1 = strchr(line, '\t');
        char *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
        if (t1 && t2) {
            *t1 = 0;
            *t2 = 0;
            Str *name = str_c(line);
            char type = t1[1];
            const char *val = t2 + 1;
            Value v = v_undef();
            if (type == 'n')
                v = v_num(strtod(val, NULL));
            else if (type == 's')
                v = v_str(str_c(val));
            else if (type == 'b')
                v = v_bool(val[0] == '1');
            props_set(&data->props, name, v);
        }
        line = nl ? nl + 1 : NULL;
    }
}

void so_flush(Obj *so)
{
    Value *dv = props_get(&so->props, str_c("data"));
    if (!dv || dv->t != V_OBJ)
        return;
    Obj *data = dv->u.o;
    size_t cap = 8192, len = 0;
    char *buf = malloc(cap);
    for (int i = 0; i < data->props.n; i++) {
        Prop *p = &data->props.p[i];
        char line[600];
        int n;
        switch (p->v.t) {
        case V_NUM: n = snprintf(line, sizeof line, "%s\tn\t%.17g\n", p->name->s, p->v.u.n); break;
        case V_STR: n = snprintf(line, sizeof line, "%s\ts\t%s\n", p->name->s, p->v.u.s->s); break;
        case V_BOOL: n = snprintf(line, sizeof line, "%s\tb\t%d\n", p->name->s, p->v.u.b); break;
        default: n = snprintf(line, sizeof line, "%s\tu\t\n", p->name->s); break;
        }
        if (n > 0 && len + (size_t)n < cap) {
            memcpy(buf + len, line, n);
            len += n;
        }
    }
    char fname[96];
    snprintf(fname, sizeof fname, "%s.sol", so->so_name->s);
    plat_save_write(fname, buf, len);
    free(buf);
}

Obj *so_get(Str *name)
{
    for (int i = 0; i < P.nshared; i++)
        if (P.shared[i]->so_name == name)
            return P.shared[i];
    if (P.nshared >= 4)
        return P.shared[0];
    Obj *so = calloc(1, sizeof(Obj));
    so->kind = OBJ_SHAREDOBJECT;
    so->so_name = name;
    so_load(so);
    P.shared[P.nshared++] = so;
    return so;
}

/* ------------------------------------------------------------------ calls */

static int frame_of(Clip *c, Value f)
{
    if (f.t == V_STR) {
        int l = clip_find_label(c, f.u.s);
        if (l)
            return l;
        double d = to_num(f);
        return isnan(d) ? 0 : (int)d;
    }
    double d = to_num(f);
    return isnan(d) ? 0 : (int)d;
}

static bool streq_ci(Str *a, const char *b)
{
    return a->key == str_c(b)->key;
}

void vm_CallMethod(Vm *vm)
{
    Str *name = to_str(pop(vm));
    Value o = pop(vm);
    int nargs = (int)to_num(pop(vm));
    Value args[8];
    for (int i = 0; i < nargs; i++) {
        Value a = pop(vm);
        if (i < 8)
            args[i] = a;
    }
    for (int i = nargs; i < 8; i++)
        args[i] = v_undef();
    Value ret = v_undef();
    Clip *c = to_clip(o);
    if (c) {
        if (streq_ci(name, "hitTest")) {
            if (nargs == 1)
                ret = v_bool(clip_hittest(c, to_clip(args[0])));
            else {
                FlMatrix g;
                float x0, y0, x1, y1;
                clip_global_matrix(c, &g);
                double x = to_num(args[0]), y = to_num(args[1]);
                ret = v_bool(clip_bounds(c, &g, &x0, &y0, &x1, &y1) && x >= x0 && x <= x1 && y >= y0 && y <= y1);
            }
        } else if (streq_ci(name, "gotoAndStop")) {
            int f = frame_of(c, args[0]);
            if (f > 0)
                clip_goto(c, f, false);
        } else if (streq_ci(name, "gotoAndPlay")) {
            int f = frame_of(c, args[0]);
            if (f > 0)
                clip_goto(c, f, true);
        } else if (streq_ci(name, "play")) {
            c->playing = true;
        } else if (streq_ci(name, "stop")) {
            c->playing = false;
        } else if (streq_ci(name, "nextFrame")) {
            clip_goto(c, c->frame + 1, false);
        } else if (streq_ci(name, "prevFrame")) {
            clip_goto(c, c->frame - 1, false);
        } else if (streq_ci(name, "getBytesLoaded") || streq_ci(name, "getBytesTotal")) {
            ret = v_num(2260967);
        } else {
            plat_log("unknown clip method %s", name->s);
        }
    } else if (o.t == V_OBJ) {
        Obj *ob = o.u.o;
        if (ob->kind == OBJ_KEY && streq_ci(name, "isDown")) {
            int k = (int)to_num(args[0]);
            ret = v_bool(k >= 0 && k < 256 && P.keys[k]);
        } else if (ob->kind == OBJ_MOUSE) {
            if (streq_ci(name, "show"))
                P.mouse_shown = true;
            else if (streq_ci(name, "hide"))
                P.mouse_shown = false;
        } else if (ob->kind == OBJ_SHAREDOBJECT_CLASS && streq_ci(name, "getLocal")) {
            ret = v_obj(so_get(to_str(args[0])));
        } else if (ob->kind == OBJ_SHAREDOBJECT && streq_ci(name, "flush")) {
            so_flush(ob);
            ret = v_bool(true);
        } else {
            plat_log("unknown method %s", name->s);
        }
    }
    push(vm, ret);
}

void vm_GetProperty(Vm *vm)
{
    int idx = (int)to_num(pop(vm));
    Str *path = to_str(pop(vm));
    Clip *c = resolve_path(vm, path);
    Value out = v_undef();
    if (c)
        clip_get_prop(c, idx, &out);
    push(vm, out);
}

void vm_SetProperty(Vm *vm)
{
    Value v = pop(vm);
    int idx = (int)to_num(pop(vm));
    Str *path = to_str(pop(vm));
    Clip *c = resolve_path(vm, path);
    if (c)
        clip_set_prop(c, idx, v);
}

/* ------------------------------------------------------------------ arithmetic */

void vm_Pop(Vm *vm) { pop(vm); }

/* trace(): to the log (the game has none; instrumented builds use it) */
void vm_Trace(Vm *vm)
{
    Str *s = to_str(pop(vm));
    plat_log("trace %s", s->s);
}
void vm_Not(Vm *vm) { push(vm, v_bool(!to_bool(pop(vm)))); }

void vm_Equals2(Vm *vm)
{
    Value b = pop(vm), a = pop(vm);
    push(vm, v_bool(abstract_eq(a, b)));
}

void vm_Less2(Vm *vm)
{
    Value b = pop(vm), a = pop(vm);
    push(vm, abstract_less(a, b));
}

void vm_Greater(Vm *vm)
{
    Value b = pop(vm), a = pop(vm);
    push(vm, abstract_less(b, a));
}

void vm_Add2(Vm *vm)
{
    Value b = pop(vm), a = pop(vm);
    if (a.t == V_STR || b.t == V_STR) {
        Str *x = to_str(a), *y = to_str(b);
        size_t n = x->len + y->len;
        char tmp[512];
        char *buf = n < sizeof tmp ? tmp : malloc(n + 1);
        memcpy(buf, x->s, x->len);
        memcpy(buf + x->len, y->s, y->len);
        push(vm, v_str(str_intern(buf, n)));
        if (buf != tmp)
            free(buf);
    } else {
        push(vm, v_num(to_num(a) + to_num(b)));
    }
}

void vm_Subtract(Vm *vm) { double b = to_num(pop(vm)), a = to_num(pop(vm)); push(vm, v_num(a - b)); }
void vm_Multiply(Vm *vm) { double b = to_num(pop(vm)), a = to_num(pop(vm)); push(vm, v_num(a * b)); }
void vm_Divide(Vm *vm) { double b = to_num(pop(vm)), a = to_num(pop(vm)); push(vm, v_num(a / b)); }
void vm_Modulo(Vm *vm) { double b = to_num(pop(vm)), a = to_num(pop(vm)); push(vm, v_num(fmod(a, b))); }
void vm_Increment(Vm *vm) { push(vm, v_num(to_num(pop(vm)) + 1)); }
void vm_Decrement(Vm *vm) { push(vm, v_num(to_num(pop(vm)) - 1)); }
void vm_ToInteger(Vm *vm) { double d = to_num(pop(vm)); push(vm, v_num(isnan(d) ? 0 : trunc(d))); }

void vm_RandomNumber(Vm *vm)
{
    double max = to_num(pop(vm));
    P.rng = P.rng * 1103515245u + 12345u;
    unsigned r = (P.rng >> 8) & 0xffffff;
    int m = (int)max;
    push(vm, v_num(m > 0 ? (double)(r % (unsigned)m) : 0));
}

/* ------------------------------------------------------------------ timeline */

void vm_StopSounds(Vm *vm) { (void)vm; player_stop_sounds(); }
void vm_Play(Vm *vm) { if (vm->target) vm->target->playing = true; }
void vm_Stop(Vm *vm) { if (vm->target) vm->target->playing = false; }
void vm_NextFrame(Vm *vm) { if (vm->target) clip_goto(vm->target, vm->target->frame + 1, false); }
void vm_PrevFrame(Vm *vm) { if (vm->target) clip_goto(vm->target, vm->target->frame - 1, false); }
void vm_GotoFrame(Vm *vm, int frame) { if (vm->target) clip_goto(vm->target, frame + 1, false); }

void vm_GoToLabel(Vm *vm, int label)
{
    if (!vm->target)
        return;
    int f = clip_find_label(vm->target, g_str[label]);
    if (f)
        clip_goto(vm->target, f, false);
}

void vm_GotoFrame2(Vm *vm, bool play, int bias)
{
    Value f = pop(vm);
    Clip *c = vm->target;
    if (f.t == V_STR) {
        const char *colon = strrchr(f.u.s->s, ':');
        Str *fr = f.u.s;
        if (colon) {
            c = resolve_path(vm, str_intern(f.u.s->s, colon - f.u.s->s));
            fr = str_c(colon + 1);
        }
        if (!c)
            return;
        int n = clip_find_label(c, fr);
        if (!n) {
            double d = to_num(v_str(fr));
            n = isnan(d) ? 0 : (int)d + bias;
        }
        if (n > 0)
            clip_goto(c, n, play);
        return;
    }
    if (!c)
        return;
    double d = to_num(f);
    if (!isnan(d))
        clip_goto(c, (int)d + bias, play);
}

void vm_SetTarget(Vm *vm, int path)
{
    Str *p = g_str[path];
    if (p->len == 0)
        vm->target = vm->orig;
    else
        vm->target = resolve_path(vm, p);
}
