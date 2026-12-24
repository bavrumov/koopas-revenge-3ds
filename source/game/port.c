/* port.c: the port's view of the running movie. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "port.h"
#include "../runtime/render.h"

static Str *s_level, *s_player;

void port_init(void)
{
    s_level = str_c("level");
    s_player = str_c("player");
}

static const char *root_label(int *frame_out)
{
    Clip *r = P.root;
    const char *lab = NULL;
    for (int i = r->frame; i >= 1; i--) {
        int l = g_frames[r->spr->frame_first + i - 1].label;
        if (l) {
            lab = g_str[l]->s;
            break;
        }
    }
    if (frame_out)
        *frame_out = r->frame;
    return lab ? lab : "";
}

void port_top_view(PortView *pv)
{
    float sw = g_stage_w * VIEW_SCALE;   /* 330 */
    float sh = g_stage_h * VIEW_SCALE;   /* 240 */
    float ox = (TOP_W - sw) / 2;
    float oy = (TOP_H - sh) / 2;
    pv->view = (FlMatrix){VIEW_SCALE, 0, 0, VIEW_SCALE, ox, oy};
    pv->widescreen = clip_child_by_name(P.root, s_level) != NULL;
    pv->clip_x0 = ox;
    pv->clip_y0 = oy;
    pv->clip_x1 = ox + sw;
    pv->clip_y1 = oy + sh;
}

static bool top_filter(void *ctx, Clip *c)
{
    (void)ctx;
    (void)c;
    return true;
}

void port_set_top_filter(bool on)
{
    render_set_filter(on ? top_filter : NULL, NULL);
}

static int var_int(Clip *c, const char *name, int dflt)
{
    Value *v = props_get(&c->vars, str_c(name));
    if (!v)
        return dflt;
    double d = to_num(*v);
    return isnan(d) ? dflt : (int)d;
}

static const char *var_str(Clip *c, const char *name)
{
    Value *v = props_get(&c->vars, str_c(name));
    return v ? to_str(*v)->s : "";
}

void port_state(GameState *gs)
{
    memset(gs, 0, sizeof *gs);
    gs->label = root_label(&gs->root_frame);
    Clip *r = P.root;
    gs->lives = var_int(r, "lives", 0);
    gs->coins = var_int(r, "coins", 0);
    gs->babies = var_int(r, "babies", 0);
    gs->levels = var_int(r, "levels", 0);
    gs->shell = var_str(r, "shell");
    gs->music = to_bool(props_get(&r->vars, str_c("musicon")) ? *props_get(&r->vars, str_c("musicon")) : v_bool(false));
    gs->progress = -1;
    gs->scene = clip_child_by_name(r, s_level) ? SCENE_LEVEL : SCENE_OTHER;
}

static void dump_tree(FILE *f, Clip *c, int ind)
{
    if (ind > 3)
        return;
    for (int i = 0; i < c->nkids; i++) {
        Clip *k = c->kids[i];
        if (k->type != DO_SPRITE && !k->name)
            continue;
        fprintf(f, "%*s%d: ch %d %s frame %d/%d%s x=%.1f y=%.1f\n", ind * 2, "", k->depth, k->ch,
                k->name ? k->name->s : "-", k->frame, k->nframes, k->playing ? " playing" : "", k->m.tx, k->m.ty);
        dump_tree(f, k, ind + 1);
    }
}

void port_debug_dump(FILE *f)
{
    int fr;
    const char *lab = root_label(&fr);
    fprintf(f, "root frame %d (%s) %s\n", fr, lab, P.root->playing ? "playing" : "stopped");
    for (int i = 0; i < P.root->vars.n; i++)
        fprintf(f, "  %s = %s\n", P.root->vars.p[i].name->s, to_str(P.root->vars.p[i].v)->s);
    if (getenv("KOOPA_TREE"))
        dump_tree(f, P.root, 1);
}
