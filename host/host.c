/* host.c: the runtime on the Mac, headless. Renders the top screen (400x240, as
 * the 3DS shows it) or the whole stage with a small software rasterizer, writes
 * PNG frames, and plays scripted input.
 *
 *   build/host/koopa [--frames N] [--dump DIR] [--every K] [--stage] [--scale S]
 *                    [--keys "F:key+key,F:,..."] [--click "F:x,y,..."] [--romfs DIR]
 *
 * --keys: from frame F hold these keys (left right up down space ctrl esc x y),
 *         until the next entry; "F:" releases all.
 * --click: at frame F press the mouse at stage (x, y), release on the next frame.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../include/stb_image_write.h"

#include "../source/runtime/flash.h"
#include "../source/runtime/pak.h"
#include "../source/runtime/render.h"
#include "../source/game/port.h"

static int FW = 400, FH = 240;
static uint8_t *fb;           /* premultiplied RGBA */
static uint8_t **imgs;        /* decoded images */
static FlMatrix view;
static bool clip_stage;
static float clip_x0, clip_y0, clip_x1, clip_y1;

/* masks: a stack of coverage buffers */
static uint8_t *masks[8];
static int nmask;
static bool drawing_mask;

void plat_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[%u] ", P.frame_counter);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

void plat_sound_start(int ch, const FlSoundStart *st)
{
    (void)st;
    if (getenv("KOOPA_SND"))
        plat_log("sound %d", ch);
}

void plat_sound_stop_all(void)
{
}

bool plat_save_read(const char *name, char *buf, size_t cap, size_t *len)
{
    char p[256];
    snprintf(p, sizeof p, "build/host_save/%s", name);
    FILE *f = fopen(p, "rb");
    if (!f)
        return false;
    *len = fread(buf, 1, cap, f);
    fclose(f);
    return true;
}

void plat_save_write(const char *name, const char *buf, size_t len)
{
    mkdir("build/host_save", 0755);
    char p[256];
    snprintf(p, sizeof p, "build/host_save/%s", name);
    FILE *f = fopen(p, "wb");
    if (!f)
        return;
    fwrite(buf, 1, len, f);
    fclose(f);
}

static uint8_t *image(int i)
{
    if (!imgs[i]) {
        const FlImage *im = &g_images[i];
        imgs[i] = malloc((size_t)im->w * im->h * 4);
        if (!pak_image(i, imgs[i]))
            memset(imgs[i], 0, (size_t)im->w * im->h * 4);
    }
    return imgs[i];
}

bool plat_in_mask(void) { return drawing_mask; }

void plat_mask_begin(void)
{
    if (nmask >= 8)
        return;
    masks[nmask] = calloc((size_t)FW * FH, 1);
    nmask++;
    drawing_mask = true;
}

void plat_mask_end(void)
{
    drawing_mask = false;
    /* intersect with the enclosing mask */
    if (nmask >= 2)
        for (int i = 0; i < FW * FH; i++)
            masks[nmask - 1][i] = (uint8_t)(masks[nmask - 1][i] * masks[nmask - 2][i] / 255);
}

void plat_mask_pop(void)
{
    if (nmask > 0)
        free(masks[--nmask]);
}

/* KOOPA_TEXSTAT: count the textures a frame draws, at the size the 3DS
 * uploads them (power-of-two sides, RGBA8), without rasterizing */
static bool tex_count_only;
/* the 3DS texture cache, simulated: same budget, least recently used goes first */
#define SIM_BUDGET (20ul << 20)
static uint8_t *sim_loaded;
static uint32_t *sim_last;
static unsigned long sim_bytes, sim_frame_up, sim_up_max, sim_up_total;
static int sim_up_frames, sim_up_max_f;
static uint32_t *tex_seen;      /* frame number each image was last counted in */
static uint32_t tex_frame;
static unsigned long tex_frame_bytes;
static int tex_frame_n;

static unsigned pow2u(unsigned v)
{
    unsigned p = 8;
    while (p < v)
        p <<= 1;
    return p;
}

void plat_draw_image(int img, float u0, float v0, float u1, float v1, const FlMatrix *m, const FlCxform *cx)
{
    const FlImage *im = &g_images[img];
    if (tex_count_only) {
        unsigned long b = (unsigned long)pow2u(im->w) * pow2u(im->h) * 4;
        if (tex_seen[img] != tex_frame) {
            tex_seen[img] = tex_frame;
            tex_frame_bytes += b;
            tex_frame_n++;
        }
        sim_last[img] = tex_frame;
        if (!sim_loaded[img]) {
            while (sim_bytes + b > SIM_BUDGET) {
                int best = -1;
                uint32_t oldest = tex_frame;
                for (int i = 0; i < g_nimages; i++)
                    if (sim_loaded[i] && sim_last[i] < oldest) {
                        oldest = sim_last[i];
                        best = i;
                    }
                if (best < 0)
                    break;
                sim_loaded[best] = 0;
                sim_bytes -= (unsigned long)pow2u(g_images[best].w) * pow2u(g_images[best].h) * 4;
            }
            sim_loaded[img] = 1;
            sim_bytes += b;
            sim_frame_up += b;
        }
        return;
    }
    uint8_t *px = image(img);
    FlMatrix M;
    mat_mul(m, &view, &M);
    float det = M.a * M.d - M.b * M.c;
    if (fabsf(det) < 1e-9f)
        return;
    float xs[4], ys[4];
    mat_apply(&M, u0, v0, &xs[0], &ys[0]);
    mat_apply(&M, u1, v0, &xs[1], &ys[1]);
    mat_apply(&M, u0, v1, &xs[2], &ys[2]);
    mat_apply(&M, u1, v1, &xs[3], &ys[3]);
    float bx0 = xs[0], bx1 = xs[0], by0 = ys[0], by1 = ys[0];
    for (int i = 1; i < 4; i++) {
        bx0 = fminf(bx0, xs[i]); bx1 = fmaxf(bx1, xs[i]);
        by0 = fminf(by0, ys[i]); by1 = fmaxf(by1, ys[i]);
    }
    int x0 = (int)floorf(bx0), x1 = (int)ceilf(bx1), y0 = (int)floorf(by0), y1 = (int)ceilf(by1);
    if (getenv("KOOPA_DRAWLOG")) {
        int si = -1;
        for (int i = 0; i < 2000 && si < 0; i++)
            if (g_shapes[i].img_first <= img && img < g_shapes[i].img_first + g_shapes[i].img_count)
                si = i;
        int ch = -1;
        for (int i = 0; i < g_nchars && si >= 0; i++)
            if ((g_chars[i].kind == CH_SHAPE && g_chars[i].idx == si))
                ch = i;
        fprintf(stderr, "draw img %d shape %d ch %d box %d,%d-%d,%d mul %d,%d,%d,%d add %d,%d,%d,%d%s\n", img, si, ch,
                x0, y0, x1, y1, cx->mul[0], cx->mul[1], cx->mul[2], cx->mul[3], cx->add[0], cx->add[1], cx->add[2], cx->add[3],
                drawing_mask ? " MASK" : "");
    }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > FW) x1 = FW;
    if (y1 > FH) y1 = FH;
    if (clip_stage && !drawing_mask) {
        if (x0 < clip_x0) x0 = (int)clip_x0;
        if (y0 < clip_y0) y0 = (int)clip_y0;
        if (x1 > clip_x1) x1 = (int)clip_x1;
        if (y1 > clip_y1) y1 = (int)clip_y1;
    }
    /* inverse */
    float ia = M.d / det, ib = -M.b / det, ic = -M.c / det, id = M.a / det;
    float itx = -(ia * M.tx + ic * M.ty), ity = -(ib * M.tx + id * M.ty);
    float mul[4], add[4];
    for (int i = 0; i < 4; i++) {
        mul[i] = cx->mul[i] / 256.0f;
        add[i] = cx->add[i] / 255.0f;
    }
    int w = im->w;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            float sx = x + 0.5f, sy = y + 0.5f;
            float u = ia * sx + ic * sy + itx;
            float v = ib * sx + id * sy + ity;
            if (u < u0 || v < v0 || u >= u1 || v >= v1)
                continue;
            /* bilinear, clamped to the sub-rectangle */
            float fu = u - 0.5f, fv = v - 0.5f;
            int iu = (int)floorf(fu), iv = (int)floorf(fv);
            float tu = fu - iu, tv = fv - iv;
            float c[4] = {0, 0, 0, 0};
            for (int k = 0; k < 4; k++) {
                int su = iu + (k & 1), sv = iv + (k >> 1);
                if (su < (int)u0) su = (int)u0;
                if (sv < (int)v0) sv = (int)v0;
                if (su > (int)u1 - 1) su = (int)u1 - 1;
                if (sv > (int)v1 - 1) sv = (int)v1 - 1;
                float wt = ((k & 1) ? tu : 1 - tu) * ((k >> 1) ? tv : 1 - tv);
                const uint8_t *p = px + ((size_t)sv * w + su) * 4;
                for (int j = 0; j < 4; j++)
                    c[j] += p[j] * wt;
            }
            float a = c[3] / 255.0f;
            if (a <= 0)
                continue;
            uint8_t *mp = nmask ? &masks[nmask - 1][y * FW + x] : NULL;
            if (drawing_mask) {
                int cov = (int)(a * 255);
                if (cov > *mp)
                    *mp = (uint8_t)cov;
                continue;
            }
            float oa = a * mul[3];
            if (oa > 1) oa = 1;
            float o[3];
            for (int j = 0; j < 3; j++) {
                o[j] = c[j] / 255.0f * mul[j] * mul[3] + add[j] * oa;
                if (o[j] > oa) o[j] = oa;
                if (o[j] < 0) o[j] = 0;
            }
            if (mp) {
                float mk = *mp / 255.0f;
                oa *= mk;
                for (int j = 0; j < 3; j++)
                    o[j] *= mk;
            }
            uint8_t *d = fb + ((size_t)y * FW + x) * 4;
            for (int j = 0; j < 3; j++)
                d[j] = (uint8_t)fminf(255, o[j] * 255 + d[j] * (1 - oa));
            d[3] = (uint8_t)fminf(255, oa * 255 + d[3] * (1 - oa));
        }
    }
}

static void fill_rect(int x0, int y0, int x1, int y1, uint32_t rgba)
{
    for (int y = y0 < 0 ? 0 : y0; y < y1 && y < FH; y++)
        for (int x = x0 < 0 ? 0 : x0; x < x1 && x < FW; x++) {
            uint8_t *d = fb + ((size_t)y * FW + x) * 4;
            d[0] = rgba >> 24;
            d[1] = rgba >> 16;
            d[2] = rgba >> 8;
            d[3] = 255;
        }
}

static int key_code(const char *k)
{
    static const struct { const char *n; int c; } t[] = {
        {"left", 37}, {"up", 38}, {"right", 39}, {"down", 40}, {"space", 32},
        {"ctrl", 17}, {"esc", 27}, {"x", 88}, {"y", 89}, {"enter", 13},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(t[i].n, k))
            return t[i].c;
    return -1;
}

static void apply_keys(const char *spec, int frame)
{
    /* find the last entry with F <= frame */
    const char *p = spec;
    const char *best = NULL;
    while (p && *p) {
        int f = atoi(p);
        if (f <= frame)
            best = p;
        p = strchr(p, ',');
        if (p)
            p++;
    }
    memset(P.keys, 0, sizeof P.keys);
    if (!best)
        return;
    const char *c = strchr(best, ':');
    if (!c)
        return;
    c++;
    char buf[64];
    int n = 0;
    for (;; c++) {
        if (*c == '+' || *c == ',' || *c == 0) {
            buf[n] = 0;
            int k = key_code(buf);
            if (k >= 0)
                P.keys[k] = true;
            n = 0;
            if (*c != '+')
                break;
        } else if (n < 63) {
            buf[n++] = *c;
        }
    }
}

static bool click_at(const char *spec, int frame, float *x, float *y)
{
    const char *p = spec;
    while (p && *p) {
        int f = atoi(p);
        const char *c = strchr(p, ':');
        if (f == frame && c) {
            *x = (float)atof(c + 1);
            const char *cm = strchr(c, ';');
            *y = cm ? (float)atof(cm + 1) : 0;
            return true;
        }
        p = strchr(p, ',');
        if (p)
            p++;
    }
    return false;
}

/* KOOPA_REACH: every texture the scene on screen could ever draw. Starts from
 * the characters of the live clips and expands each through all frames of its
 * sprite, every button state and every morph state (texts use the font atlases,
 * counted once). Clips made with attachMovie are not followed. */
static uint8_t *reach_ch, *reach_img;

static void reach_char(int ch)
{
    if (ch <= 0 || ch >= g_nchars || reach_ch[ch])
        return;
    reach_ch[ch] = 1;
    const FlChar *c = &g_chars[ch];
    if (c->kind == CH_SHAPE) {
        const FlShape *s = &g_shapes[c->idx];
        for (int i = 0; i < s->img_count; i++)
            reach_img[s->img_first + i] = 1;
    } else if (c->kind == CH_MORPH) {
        const FlMorph *mo = &g_morphs[c->idx];
        for (int i = 0; i < mo->st_count; i++) {
            const FlShape *s = &g_shapes[g_morph_states[mo->st_first + i].shape];
            for (int j = 0; j < s->img_count; j++)
                reach_img[s->img_first + j] = 1;
        }
    } else if (c->kind == CH_SPRITE) {
        const FlSprite *sp = &g_sprites[c->idx];
        for (int f = 0; f < sp->nframes; f++) {
            const FlFrame *fr = &g_frames[sp->frame_first + f];
            for (uint32_t i = 0; i < fr->op_count; i++) {
                const FlOp *op = &g_ops[fr->op_first + i];
                if (op->flags & PF_CHAR)
                    reach_char(op->ch);
            }
        }
    } else if (c->kind == CH_BUTTON) {
        const FlButton *b = &g_buttons[c->idx];
        for (int i = 0; i < b->rec_count; i++)
            reach_char(g_button_recs[b->rec_first + i].ch);
    }
}

/* bytes of every texture a character reaches (for the biggest-sprite report) */
static unsigned long char_bytes(int ch, int *nimg, int *nfr)
{
    uint8_t *sv_ch = reach_ch, *sv_img = reach_img;
    reach_ch = calloc(g_nchars, 1);
    reach_img = calloc(g_nimages, 1);
    reach_char(ch);
    unsigned long b = 0;
    int n = 0;
    for (int i = 0; i < g_nimages; i++)
        if (reach_img[i]) {
            b += (unsigned long)pow2u(g_images[i].w) * pow2u(g_images[i].h) * 4;
            n++;
        }
    free(reach_ch);
    free(reach_img);
    reach_ch = sv_ch;
    reach_img = sv_img;
    *nimg = n;
    *nfr = g_chars[ch].kind == CH_SPRITE ? g_sprites[g_chars[ch].idx].nframes : 1;
    return b;
}

static void reach_clip(Clip *c)
{
    reach_char(c->ch);
    for (int i = 0; i < c->nkids; i++)
        reach_clip(c->kids[i]);
}

static void reach_report(const char *what)
{
    reach_ch = calloc(g_nchars, 1);
    reach_img = calloc(g_nimages, 1);
    for (int i = 0; i < P.root->nkids; i++)
        reach_clip(P.root->kids[i]);
    unsigned long bytes = 0, big = 0;
    int n = 0, bigi = -1;
    for (int i = 0; i < g_nimages; i++)
        if (reach_img[i]) {
            unsigned long b = (unsigned long)pow2u(g_images[i].w) * pow2u(g_images[i].h) * 4;
            bytes += b;
            n++;
            if (b > big) {
                big = b;
                bigi = i;
            }
        }
    fprintf(stderr, "reach %s: %d textures, %lu KB; largest image %d (%ux%u)\n", what, n, bytes >> 10, bigi,
            bigi >= 0 ? g_images[bigi].w : 0, bigi >= 0 ? g_images[bigi].h : 0);
    if (getenv("KOOPA_REACH_TOP")) {
        /* sprites over 2 MB that no bigger sprite already holds */
        for (int ch = 1; ch < g_nchars; ch++) {
            if (!reach_ch[ch] || g_chars[ch].kind != CH_SPRITE)
                continue;
            int ni, nf;
            unsigned long b = char_bytes(ch, &ni, &nf);
            if (b > (2u << 20))
                fprintf(stderr, "   sprite %d: %d frames, %d textures, %lu KB\n", ch, nf, ni, b >> 10);
        }
    }
    free(reach_ch);
    free(reach_img);
}

int main(int argc, char **argv)
{
    int frames = 100, every = 0;
    const char *dump = NULL, *keys = "", *clicks = "", *romfs = "romfs", *go = NULL;
    const char *save_state = NULL, *load_state = NULL;   /* F:NAME */
    bool stage = false;
    float scale = 0.6f;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) dump = argv[++i];
        else if (!strcmp(argv[i], "--every") && i + 1 < argc) every = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--keys") && i + 1 < argc) keys = argv[++i];
        else if (!strcmp(argv[i], "--click") && i + 1 < argc) clicks = argv[++i];
        else if (!strcmp(argv[i], "--romfs") && i + 1 < argc) romfs = argv[++i];
        else if (!strcmp(argv[i], "--goto") && i + 1 < argc) go = argv[++i];
        else if (!strcmp(argv[i], "--save-state") && i + 1 < argc) save_state = argv[++i];
        else if (!strcmp(argv[i], "--load-state") && i + 1 < argc) load_state = argv[++i];
        else if (!strcmp(argv[i], "--stage")) stage = true;
        else if (!strcmp(argv[i], "--scale") && i + 1 < argc) scale = (float)atof(argv[++i]);
        else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
    }
    if (!pak_open(romfs))
        return 1;
    imgs = calloc(g_nimages, sizeof *imgs);
    if (stage) {
        FW = (int)(g_stage_w * scale);
        FH = (int)(g_stage_h * scale);
    }
    fb = malloc((size_t)FW * FH * 4);
    if (dump)
        mkdir(dump, 0755);
    player_init();
    port_init();
    bool mouse_down = false;
    for (int f = 1; f <= frames; f++) {
        apply_keys(keys, f);
        if (go && atoi(go) == f) {
            /* F:LABEL  jump the root timeline to a label, as the bottom screen's level list does */
            const char *lab = strchr(go, ':');
            int fr = lab ? clip_find_label(P.root, str_c(lab + 1)) : 0;
            if (fr)
                clip_goto(P.root, fr, false);
        }
        float mx, my;
        if (click_at(clicks, f, &mx, &my)) {
            player_mouse(mx, my, true);
            mouse_down = true;
        } else if (mouse_down) {
            player_mouse(P.mouse_x, P.mouse_y, false);
            mouse_down = false;
        }
        if (load_state && atoi(load_state) == f) {
            /* before this frame's tick, as the 3DS loads between ticks */
            int32_t a, b;
            if (!state_load(strchr(load_state, ':') + 1, &a, &b))
                fprintf(stderr, "f%d: state did not load\n", f);
        }
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        if (getenv("KOOPA_ANIM")) {
            /* play one character on its own, over the title, every frame of it */
            static Clip *anim;
            Clip *clip_host_place(Clip *p, int ch, int depth);
            if (f == 5)
                anim = clip_host_place(P.root, atoi(getenv("KOOPA_ANIM")), 30000);
            else if (anim && f > 5 && anim->type == DO_SPRITE && getenv("KOOPA_ANIM_SEQ"))
                clip_goto(anim, (f - 6) % anim->nframes + 1, false);   /* every frame in order */
            else if (anim && f > 5 && anim->type == DO_SPRITE && !anim->playing && anim->frame < anim->nframes)
                clip_goto(anim, anim->frame + 1, true);
            if (anim && f % 50 == 0)
                fprintf(stderr, "anim f%d: alive %d frame %d/%d playing %d kids %d parent-is-root %d\n", f, anim->alive,
                        anim->frame, anim->nframes, anim->playing, anim->nkids, anim->parent == P.root);
        }
        player_tick();
        clock_gettime(CLOCK_MONOTONIC, &t1);
        if (save_state && atoi(save_state) == f)
            state_save(strchr(save_state, ':') + 1, -1, 0);
        if (getenv("KOOPA_REACH") && atoi(getenv("KOOPA_REACH")) == f)
            reach_report(go ? strchr(go, ':') + 1 : "root");
        {
            static double tick_sum, tick_max;
            double us = (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;
            if (f > 5) {
                tick_sum += us;
                if (us > tick_max)
                    tick_max = us;
            }
            if (f == frames && getenv("KOOPA_TEXSTAT"))
                fprintf(stderr, "ticks avg %.0f us max %.0f us\n", tick_sum / (frames - 5), tick_max);
        }
        {
            static int last_root = -1;
            if (P.root->frame != last_root) {
                GameState gs;
                port_state(&gs);
                fprintf(stderr, "f%d: root frame %d (%s) lives %d coins %d babies %d shell %s levels %d\n", f,
                        P.root->frame, gs.label, gs.lives, gs.coins, gs.babies, gs.shell, gs.levels);
                last_root = P.root->frame;
                if (getenv("KOOPA_BUTTONS")) {
                    float xy[128];
                    int n = port_buttons(xy, 64);
                    for (int i = 0; i < n; i++)
                        fprintf(stderr, "   button %.0f,%.0f\n", xy[2 * i], xy[2 * i + 1]);
                }
            }
        }
        if (getenv("KOOPA_NBUTTONS")) {
            float xy[128];
            int n = port_buttons(xy, 64);
            fprintf(stderr, "b%d %d buttons%s", f, n, n ? ":" : "\n");
            for (int i = 0; i < n; i++)
                fprintf(stderr, " %.0f,%.0f%s", xy[2 * i], xy[2 * i + 1], i == n - 1 ? "\n" : "");
        }
        if (getenv("KOOPA_PY")) {
            Clip *pl = clip_child_by_name(P.root, str_c("player"));
            Clip *jp = clip_child_by_name(P.root, str_c("jump"));
            Clip *lv = clip_child_by_name(P.root, str_c("level"));
            if (pl)
                fprintf(stderr, "t%d player y %.1f frame %d  jump %d%s  level x %.1f  keys%s%s\n", f, pl->m.ty, pl->frame,
                        jp ? jp->frame : -1, jp && jp->playing ? "p" : "s", lv ? lv->m.tx : 0,
                        P.keys[39] ? " R" : "", P.keys[32] ? " J" : "");
        }
        if (getenv("KOOPA_TEXSTAT")) {
            /* the working set of this frame, and the script time of the tick */
            static unsigned long peak;
            static int peak_f;
            if (!tex_seen) {
                tex_seen = calloc(g_nimages, sizeof *tex_seen);
                sim_loaded = calloc(g_nimages, 1);
                sim_last = calloc(g_nimages, sizeof *sim_last);
            }
            sim_frame_up = 0;
            tex_frame = (uint32_t)f;
            tex_frame_bytes = 0;
            tex_frame_n = 0;
            tex_count_only = true;
            PortView pv;
            port_top_view(&pv);
            view = pv.view;
            port_set_top_filter(true);
            render_clip(P.root, &M_IDENT);
            render_set_filter(NULL, NULL);
            tex_count_only = false;
            if (f > 50) {
                /* after the start-up loads: what the 3DS uploads in a frame */
                if (sim_frame_up > sim_up_max) {
                    sim_up_max = sim_frame_up;
                    sim_up_max_f = f;
                }
                if (sim_frame_up >= (512u << 10))
                    sim_up_frames++;
                sim_up_total += sim_frame_up;
            }
            if (tex_frame_bytes > peak) {
                peak = tex_frame_bytes;
                peak_f = f;
            }
            if (f == frames)
                fprintf(stderr, "texstat peak %lu KB at f%d; uploads after f50: %lu KB, max %lu KB in f%d, %d frames over 512 KB\n",
                        peak >> 10, peak_f, sim_up_total >> 10, sim_up_max >> 10, sim_up_max_f, sim_up_frames);
        }
        if (dump && (every ? f % every == 0 : f == frames)) {
            PortView pv;
            port_top_view(&pv);
            if (stage) {
                view = (FlMatrix){scale, 0, 0, scale, 0, 0};
                clip_stage = false;
            } else {
                view = pv.view;
                clip_stage = !pv.widescreen;
                clip_x0 = pv.clip_x0; clip_y0 = pv.clip_y0; clip_x1 = pv.clip_x1; clip_y1 = pv.clip_y1;
            }
            fill_rect(0, 0, FW, FH, stage || pv.widescreen ? g_bgcolor : 0x202020ffu);
            if (!stage && !pv.widescreen)
                fill_rect((int)clip_x0, (int)clip_y0, (int)clip_x1, (int)clip_y1, g_bgcolor);
            port_set_top_filter(!stage);
            render_clip(P.root, &M_IDENT);
            render_set_filter(NULL, NULL);
            char path[512];
            snprintf(path, sizeof path, "%s/%05d.png", dump, f);
            stbi_write_png(path, FW, FH, 4, fb, FW * 4);
        }
    }
    port_debug_dump(stderr);
    return 0;
}
