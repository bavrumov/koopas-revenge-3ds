/* text.c: edit text fields. A field bound to a variable shows that variable's
 * value (looked up from the field's timeline, like Flash); otherwise its own
 * text. Layout follows Flash's: a 2-pixel gutter, lines of ascent + descent +
 * leading, word wrap inside the field, left/right/center alignment. */
#include <math.h>
#include <string.h>

#include "flash.h"
#include "render.h"

static int glyph_index(unsigned c)
{
    if (c >= 32 && c < 127)
        return (int)c - 32;
    if (c >= 160 && c < 256)
        return (int)c - 160 + 95;
    return 0;
}

/* The baked font closest to px for this face. */
static const FlFont *pick_font(int face, bool bold, float px)
{
    const FlFont *best = NULL;
    float bestd = 1e9f;
    for (int i = 0; i < g_nfonts; i++) {
        const FlFont *f = &g_fonts[i];
        if (f->face != face)
            continue;
        float d = fabsf(f->px - px) + (f->bold != bold ? 1000 : 0);
        /* prefer scaling down over scaling up */
        if (f->px < px)
            d *= 1.5f;
        if (d < bestd) {
            bestd = d;
            best = f;
        }
    }
    if (!best && g_nfonts)
        best = &g_fonts[0];
    return best;
}

static float glyph_adv(const FlFont *f, unsigned c)
{
    return g_glyphs[f->glyph_first + glyph_index(c)].adv;
}

/* Draws one line; returns its width in em-scaled units of `scale` (font px -> stage px). */
static void draw_run(const FlFont *f, float scale, float x, float base, const char *s, int n,
                     const FlMatrix *m, const FlCxform *cx)
{
    for (int i = 0; i < n; i++) {
        unsigned c = (unsigned char)s[i];
        const FlGlyph *g = &g_glyphs[f->glyph_first + glyph_index(c)];
        if (c != ' ' && g->w > 2 && g->h > 2) {
            /* glyph pixel -> stage: scaled, at pen + offset */
            FlMatrix gm = {scale, 0, 0, scale, x + (g->left - g->x) * scale, base + (g->top - g->y) * scale};
            FlMatrix o;
            mat_mul(&gm, m, &o);
            plat_draw_image(f->img, g->x, g->y, g->x + g->w, g->y + g->h, &o, cx);
        }
        x += g->adv * scale;
    }
}

static float run_width(const FlFont *f, float scale, const char *s, int n)
{
    float w = 0;
    for (int i = 0; i < n; i++)
        w += glyph_adv(f, (unsigned char)s[i]) * scale;
    return w;
}

Str *text_value(Clip *c)
{
    const FlText *t = &g_texts[g_chars[c->ch].idx];
    if (!t->var)
        return c->text;
    Str *var = g_str[t->var];
    Clip *scope = c->parent;
    if (!scope)
        return c->text;
    /* "a.b.c" / "_root.x": walk members; a plain name is a variable of the timeline */
    const char *s = var->s;
    const char *dot = strrchr(s, '.');
    const char *colon = strrchr(s, ':');
    const char *sep = colon ? colon : dot;
    if (sep) {
        char path[128];
        int n = (int)(sep - s) < 127 ? (int)(sep - s) : 127;
        memcpy(path, s, n);
        path[n] = 0;
        Clip *cur = scope;
        char *p = path;
        while (cur && *p) {
            char *e = p;
            while (*e && *e != '.' && *e != '/')
                e++;
            char save = *e;
            *e = 0;
            Str *k = str_c(p);
            if (k->key == str_c("_root")->key || k->key == str_c("_level0")->key)
                cur = P.root;
            else if (k->key == str_c("_parent")->key)
                cur = cur->parent;
            else {
                Value *v = props_get(&cur->vars, k);
                Clip *ch = v ? to_clip(*v) : clip_child_by_name(cur, k);
                cur = ch;
            }
            *e = save;
            p = *e ? e + 1 : e;
        }
        if (!cur)
            return g_str[0];
        scope = cur;
        var = str_c(sep + 1);
    }
    Value *v = props_get(&scope->vars, var);
    if (!v)
        return c->text;   /* Flash keeps the field's text until the variable exists */
    return to_str(*v);
}

static Str *strip_html(Str *s)
{
    if (!memchr(s->s, '<', s->len) && !memchr(s->s, '&', s->len))
        return s;
    char buf[2048];
    size_t o = 0;
    for (const char *p = s->s; *p && o < sizeof buf - 1; p++) {
        if (*p == '<') {
            const char *e = strchr(p, '>');
            if (!e)
                break;
            if ((p[1] == 'b' || p[1] == 'B') && (p[2] == 'r' || p[2] == 'R'))
                buf[o++] = '\n';
            else if ((p[1] == '/') && (p[2] == 'p' || p[2] == 'P'))
                buf[o++] = '\n';
            p = e;
        } else if (*p == '&') {
            if (!strncmp(p, "&amp;", 5)) { buf[o++] = '&'; p += 4; }
            else if (!strncmp(p, "&lt;", 4)) { buf[o++] = '<'; p += 3; }
            else if (!strncmp(p, "&gt;", 4)) { buf[o++] = '>'; p += 3; }
            else if (!strncmp(p, "&quot;", 6)) { buf[o++] = '"'; p += 5; }
            else if (!strncmp(p, "&apos;", 6)) { buf[o++] = '\''; p += 5; }
            else buf[o++] = '&';
        } else {
            buf[o++] = *p;
        }
    }
    while (o > 0 && buf[o - 1] == '\n')
        o--;
    return str_intern(buf, o);
}

void text_draw(Clip *c, const FlMatrix *m, const FlCxform *pcx)
{
    const FlText *t = &g_texts[g_chars[c->ch].idx];
    Str *s = text_value(c);
    if (t->flags & TF_HTML)
        s = strip_html(s);
    if (!s->len)
        return;
    /* the size on screen decides which baked font to use */
    float msc = sqrtf(fabsf(m->a * m->d - m->b * m->c));
    float em = t->height / 20.0f;            /* stage px */
    const FlFont *f = pick_font(t->font, (t->flags & TF_BOLD) != 0, em * msc);
    if (!f)
        return;
    float scale = em / f->px;                /* font px -> stage px */
    FlCxform col = {{(int16_t)((t->color >> 24) & 255), (int16_t)((t->color >> 16) & 255),
                     (int16_t)((t->color >> 8) & 255), (int16_t)(t->color & 255)}, {0, 0, 0, 0}};
    for (int i = 0; i < 4; i++)
        col.mul[i] = (int16_t)(col.mul[i] * 256 / 255);
    FlCxform cx;
    cx_mul(&col, pcx, &cx);

    float x0 = t->bounds.xmin / 20.0f + 2, x1 = t->bounds.xmax / 20.0f - 2;
    float y = t->bounds.ymin / 20.0f + 2;
    float width = x1 - x0;
    float line_h = (f->ascent + f->descent) * scale + t->leading / 20.0f;
    bool wrap = (t->flags & TF_WORDWRAP) != 0;
    bool multi = (t->flags & TF_MULTILINE) != 0;
    const char *p = s->s;
    const char *end = s->s + s->len;
    while (p < end) {
        /* one line: up to a break, or as many words as fit */
        const char *ls = p;
        const char *le = p;
        while (le < end && *le != '\n' && *le != '\r')
            le++;
        if (wrap && run_width(f, scale, ls, (int)(le - ls)) > width) {
            const char *best = NULL;
            for (const char *q = ls; q < le; q++)
                if (*q == ' ') {
                    if (run_width(f, scale, ls, (int)(q - ls)) <= width)
                        best = q;
                    else
                        break;
                }
            if (best)
                le = best;
            else {
                /* no space fits: break inside the word */
                const char *q = ls + 1;
                while (q < le && run_width(f, scale, ls, (int)(q - ls + 1)) <= width)
                    q++;
                le = q;
            }
        }
        float w = run_width(f, scale, ls, (int)(le - ls));
        float x = x0;
        if (t->align == 1)
            x = x1 - w;
        else if (t->align == 2)
            x = x0 + (width - w) / 2;
        draw_run(f, scale, x, y + f->ascent * scale, ls, (int)(le - ls), m, &cx);
        y += line_h;
        p = le;
        if (p < end && *p == ' ')
            p++;
        else if (p < end && (*p == '\r' || *p == '\n')) {
            if (*p == '\r' && p + 1 < end && p[1] == '\n')
                p++;
            p++;
            if (!multi && !wrap)
                break;
        }
        if (y > t->bounds.ymax / 20.0f + line_h)
            break;
    }
}

float text_width(int face, bool bold, float px, const char *s)
{
    const FlFont *f = pick_font(face, bold, px);
    return f ? run_width(f, px / f->px, s, (int)strlen(s)) : 0;
}

float text_line(int face, bool bold, float px, float x, float y, uint32_t rgba, const char *s, const FlMatrix *view)
{
    const FlFont *f = pick_font(face, bold, px);
    if (!f)
        return 0;
    float scale = px / f->px;
    FlCxform cx = {{(int16_t)(((rgba >> 24) & 255) * 256 / 255), (int16_t)(((rgba >> 16) & 255) * 256 / 255),
                    (int16_t)(((rgba >> 8) & 255) * 256 / 255), (int16_t)((rgba & 255) * 256 / 255)}, {0, 0, 0, 0}};
    int n = (int)strlen(s);
    draw_run(f, scale, x, y + f->ascent * scale, s, n, view, &cx);
    return run_width(f, scale, s, n);
}
