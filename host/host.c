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

void plat_draw_image(int img, float u0, float v0, float u1, float v1, const FlMatrix *m, const FlCxform *cx)
{
    const FlImage *im = &g_images[img];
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

int main(int argc, char **argv)
{
    int frames = 100, every = 0;
    const char *dump = NULL, *keys = "", *clicks = "", *romfs = "romfs", *go = NULL;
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
        player_tick();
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
