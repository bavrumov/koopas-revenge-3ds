/* render.c: walks the display tree and hands each visible shape image, glyph run
 * and mask to the platform. Matrices given to the platform map image pixels to
 * stage pixels; the platform adds its own view (scale and scroll). */
#include <math.h>
#include <string.h>

#include "flash.h"
#include "render.h"

static RenderFilter filter;
static void *filter_ctx;

void render_set_filter(RenderFilter f, void *ctx)
{
    filter = f;
    filter_ctx = ctx;
}

static void draw_shape_index(int si, const FlMatrix *m, const FlCxform *cx)
{
    const FlShape *s = &g_shapes[si];
    for (int i = 0; i < s->img_count; i++) {
        int ii = s->img_first + i;
        const FlImage *im = &g_images[ii];
        /* image pixel -> shape space (stage px) -> global */
        FlMatrix pm = {im->px, 0, 0, im->px, im->ox, im->oy};
        FlMatrix g;
        mat_mul(&pm, m, &g);
        plat_draw_image(ii, im->in_l, im->in_t, im->w - im->in_r, im->h - im->in_b, &g, cx);
    }
}

static int morph_state(Clip *c)
{
    const FlMorph *mo = &g_morphs[g_chars[c->ch].idx];
    int best = mo->st_first;
    int bestd = 1 << 30;
    for (int i = 0; i < mo->st_count; i++) {
        int d = g_morph_states[mo->st_first + i].ratio - c->ratio;
        if (d < 0)
            d = -d;
        if (d < bestd) {
            bestd = d;
            best = mo->st_first + i;
        }
    }
    return g_morph_states[best].shape;
}

static void draw(Clip *c, const FlMatrix *pm, const FlCxform *pcx, int depth_level);

static void draw_kids(Clip *c, const FlMatrix *m, const FlCxform *cx, int level)
{
    for (int i = 0; i < c->nkids; i++) {
        Clip *k = c->kids[i];
        if (k->clipdepth) {
            /* k masks the siblings above it up to clipdepth */
            int end = k->clipdepth;
            if (k->visible || true) {
                FlMatrix km;
                mat_mul(&k->m, m, &km);
                plat_mask_begin();
                draw(k, m, &CX_IDENT, level + 1);
                plat_mask_end();
            }
            int j = i + 1;
            for (; j < c->nkids && c->kids[j]->depth <= end; j++)
                draw(c->kids[j], m, cx, level + 1);
            plat_mask_pop();
            i = j - 1;
            continue;
        }
        draw(k, m, cx, level + 1);
    }
}

static void draw(Clip *c, const FlMatrix *pm, const FlCxform *pcx, int level)
{
    if (!c->visible)
        return;
    if (filter && !filter(filter_ctx, c))
        return;
    FlCxform cx;
    cx_mul(&c->cx, pcx, &cx);
    if (cx.mul[3] <= 0 && cx.add[3] <= 0 && !plat_in_mask())
        return;     /* invisible hit boxes */
    FlMatrix m;
    mat_mul(&c->m, pm, &m);
    switch (c->type) {
    case DO_SHAPE:
        draw_shape_index(g_chars[c->ch].idx, &m, &cx);
        break;
    case DO_MORPH:
        draw_shape_index(morph_state(c), &m, &cx);
        break;
    case DO_TEXT:
        text_draw(c, &m, &cx);
        break;
    case DO_SPRITE:
    case DO_BUTTON:
        draw_kids(c, &m, &cx, level);
        break;
    }
}

void render_clip(Clip *c, const FlMatrix *view)
{
    FlMatrix m = *view;
    /* c's own matrix is applied in draw(); start from its parent's space */
    if (c->parent) {
        FlMatrix g;
        clip_global_matrix(c->parent, &g);
        mat_mul(&g, view, &m);
    }
    draw(c, &m, &CX_IDENT, 0);
}

void render_shape(int ch, const FlMatrix *m, const FlCxform *cx)
{
    if (ch <= 0 || ch >= g_nchars)
        return;
    if (g_chars[ch].kind == CH_SHAPE)
        draw_shape_index(g_chars[ch].idx, m, cx ? cx : &CX_IDENT);
}
