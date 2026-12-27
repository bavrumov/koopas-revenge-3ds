/* gpu.c: the movie's images on the PICA200 with citro3d.
 *
 * Every draw is a textured quad; vertices are transformed on the CPU and batched
 * until the texture or the colour transform's add term changes. Two TEV stages
 * apply a Flash colour transform to premultiplied texels exactly:
 *   stage 0: texel * vertex colour          (multiply terms, alpha included)
 *   stage 1: + constant * texel alpha        (add terms, premultiplied)
 * Images are decoded from shapes.pak the first time they are drawn and kept
 * while there is room (least recently used go first). Masks use the stencil
 * buffer: the mask's shapes increment it, the masked content draws where it
 * equals the nesting level, and popping replays the mask to decrement it. */
#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gpu.h"
#include "vshader_shbin.h"
#include "../runtime/pak.h"
#include "../runtime/render.h"

#define DISPLAY_TRANSFER_FLAGS                                                                    \
    (GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |                \
     GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) | \
     GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

typedef struct {
    float x, y, u, v, r, g, b, a;
} Vtx;

#define MAX_QUADS 16384
#define TEX_BUDGET (20u << 20)

typedef struct {
    C3D_Tex tex;
    bool loaded;
    bool failed;        /* cannot be a texture (too big): do not try every frame */
    uint32_t last;
    unsigned bytes;
    uint16_t w2, h2;
} TexEnt;

static C3D_RenderTarget *targets[2];
static DVLB_s *dvlb;
static shaderProgram_s prog;
static int u_proj;
static Vtx *vbuf;
static int vcount, vstart;
static TexEnt *texes;
static C3D_Tex white;
static unsigned tex_bytes;
static uint32_t frame_no;
static FlMatrix view;
static C3D_Tex *cur_tex;
static uint32_t cur_add;
static int screen_w;

/* masks */
static int mask_level;
static bool in_mask;
typedef struct { int first, count; } MaskRun;
static Vtx *mask_vtx;           /* recorded mask quads, for the pop */
static int mask_nv;
static int mask_start[16];

static void apply_stencil(void);

static unsigned pow2(unsigned v)
{
    unsigned p = 8;
    while (p < v)
        p <<= 1;
    return p;
}

static void evict(unsigned need)
{
    while (tex_bytes + need > TEX_BUDGET) {
        int best = -1;
        uint32_t oldest = frame_no;
        for (int i = 0; i < g_nimages; i++)
            if (texes[i].loaded && texes[i].last < oldest) {
                oldest = texes[i].last;
                best = i;
            }
        if (best < 0)
            return;   /* everything is in use this frame */
        C3D_TexDelete(&texes[best].tex);
        texes[best].loaded = false;
        tex_bytes -= texes[best].bytes;
    }
}

static inline unsigned morton(unsigned x, unsigned y)
{
    return (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
}

/* what uploads cost this frame: bytes, and ticks spent inflating and swizzling */
static unsigned up_bytes;
static u64 up_inflate, up_swizzle;

void gpu_upload_stats(unsigned *bytes, unsigned *inflate_ms, unsigned *swizzle_ms)
{
    *bytes = up_bytes;
    *inflate_ms = (unsigned)(up_inflate / CPU_TICKS_PER_MSEC);
    *swizzle_ms = (unsigned)(up_swizzle / CPU_TICKS_PER_MSEC);
    up_bytes = 0;
    up_inflate = up_swizzle = 0;
}

static C3D_Tex *get_tex(int img)
{
    TexEnt *t = &texes[img];
    t->last = frame_no;
    if (t->loaded)
        return &t->tex;
    if (t->failed)
        return NULL;
    const FlImage *im = &g_images[img];
    unsigned w2 = pow2(im->w), h2 = pow2(im->h);
    unsigned bytes = w2 * h2 * 4;
    if (w2 > 1024 || h2 > 1024) {
        plat_log("image %d is %ux%u: larger than a texture can be", img, im->w, im->h);
        t->failed = true;
        return NULL;
    }
    evict(bytes);
    u64 t0 = svcGetSystemTick();
    uint8_t *rgba = malloc((size_t)im->w * im->h * 4);
    if (!rgba || !pak_image(img, rgba)) {
        free(rgba);
        return NULL;
    }
    u64 t1 = svcGetSystemTick();
    up_inflate += t1 - t0;
    if (!C3D_TexInit(&t->tex, (u16)w2, (u16)h2, GPU_RGBA8)) {
        /* linear memory is short: drop everything not drawn this frame and retry */
        unsigned keep = tex_bytes;
        evict(TEX_BUDGET);
        if (tex_bytes == keep || !C3D_TexInit(&t->tex, (u16)w2, (u16)h2, GPU_RGBA8)) {
            plat_log("no room for image %d (%ux%u), %u KB in textures, %lu KB linear free", img, im->w, im->h,
                     tex_bytes >> 10, (unsigned long)(linearSpaceFree() >> 10));
            free(rgba);
            return NULL;
        }
    }
    uint8_t *dst = t->tex.data;
    memset(dst, 0, bytes);
    unsigned tiles_w = w2 >> 3;
    for (unsigned y = 0; y < im->h; y++) {
        const uint8_t *src = rgba + (size_t)y * im->w * 4;
        /* the PICA's texture rows run bottom-up: texture coordinate v (from the
         * image's top) samples memory row h2-1-v, so image row y goes there */
        unsigned ty = h2 - 1 - y;
        for (unsigned x = 0; x < im->w; x++, src += 4) {
            unsigned o = (((ty >> 3) * tiles_w + (x >> 3)) * 64 + morton(x & 7, ty & 7)) * 4;
            dst[o + 0] = src[3];
            dst[o + 1] = src[2];
            dst[o + 2] = src[1];
            dst[o + 3] = src[0];
        }
    }
    free(rgba);
    C3D_TexFlush(&t->tex);
    up_swizzle += svcGetSystemTick() - t1;
    up_bytes += bytes;
    C3D_TexSetFilter(&t->tex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&t->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    t->loaded = true;
    t->bytes = bytes;
    t->w2 = (uint16_t)w2;
    t->h2 = (uint16_t)h2;
    tex_bytes += bytes;
    return &t->tex;
}

/* Hold L at launch: time the upload of the largest images (the boss art) and
 * log each, so upload cost can be measured without reaching those levels. */
void gpu_bench(void)
{
    plat_log("upload benchmark: the 10 largest images");
    bool used[4096] = {0};
    for (int k = 0; k < 10; k++) {
        int best = -1;
        unsigned bb = 0;
        for (int i = 0; i < g_nimages && i < 4096; i++) {
            unsigned b = pow2(g_images[i].w) * pow2(g_images[i].h) * 4;
            if (!used[i] && b > bb && g_images[i].w <= 1024 && g_images[i].h <= 1024) {
                bb = b;
                best = i;
            }
        }
        if (best < 0)
            break;
        used[best] = true;
        TexEnt *t = &texes[best];
        if (t->loaded) {
            C3D_TexDelete(&t->tex);
            t->loaded = false;
            tex_bytes -= t->bytes;
        }
        unsigned b, inf, sw;
        gpu_upload_stats(&b, &inf, &sw);
        u64 t0 = svcGetSystemTick();
        get_tex(best);
        unsigned all = (unsigned)((svcGetSystemTick() - t0) / CPU_TICKS_PER_MSEC);
        gpu_upload_stats(&b, &inf, &sw);
        plat_log("  image %d (%ux%u, %u KB texture): %u ms (inflate %u, swizzle %u)", best, g_images[best].w,
                 g_images[best].h, b >> 10, all, inf, sw);
        if (t->loaded) {
            C3D_TexDelete(&t->tex);
            t->loaded = false;
            tex_bytes -= t->bytes;
        }
    }
}

void gpu_stats(int *ntex, unsigned *bytes)
{
    int n = 0;
    for (int i = 0; i < g_nimages; i++)
        n += texes[i].loaded;
    *ntex = n;
    *bytes = tex_bytes;
}

void gpu_trim(void)
{
    evict(TEX_BUDGET);
}

void gpu_init(void)
{
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 4);
    targets[0] = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    C3D_RenderTargetSetOutput(targets[0], GFX_TOP, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);
    targets[1] = C3D_RenderTargetCreate(240, 320, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    C3D_RenderTargetSetOutput(targets[1], GFX_BOTTOM, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);

    dvlb = DVLB_ParseFile((u32 *)vshader_shbin, vshader_shbin_size);
    shaderProgramInit(&prog);
    shaderProgramSetVsh(&prog, &dvlb->DVLE[0]);
    C3D_BindProgram(&prog);
    u_proj = shaderInstanceGetUniformLocation(prog.vertexShader, "projection");

    C3D_AttrInfo *ai = C3D_GetAttrInfo();
    AttrInfo_Init(ai);
    AttrInfo_AddLoader(ai, 0, GPU_FLOAT, 2);
    AttrInfo_AddLoader(ai, 1, GPU_FLOAT, 2);
    AttrInfo_AddLoader(ai, 2, GPU_FLOAT, 4);

    vbuf = linearAlloc(sizeof(Vtx) * 6 * MAX_QUADS);
    C3D_BufInfo *bi = C3D_GetBufInfo();
    BufInfo_Init(bi);
    BufInfo_Add(bi, vbuf, sizeof(Vtx), 3, 0x210);

    mask_vtx = malloc(sizeof(Vtx) * 6 * 2048);

    C3D_TexEnv *env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
    C3D_TexEnvFunc(env, C3D_Both, GPU_MODULATE);
    env = C3D_GetTexEnv(1);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_RGB, GPU_CONSTANT, GPU_TEXTURE0, GPU_PREVIOUS);
    C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA, GPU_TEVOP_RGB_SRC_COLOR);
    C3D_TexEnvFunc(env, C3D_RGB, GPU_MULTIPLY_ADD);
    C3D_TexEnvSrc(env, C3D_Alpha, GPU_PREVIOUS, 0, 0);
    C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
    C3D_TexEnvColor(env, 0);

    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);

    texes = calloc(g_nimages, sizeof(TexEnt));
    C3D_TexInit(&white, 8, 8, GPU_RGBA8);
    memset(white.data, 0xff, 8 * 8 * 4);
    C3D_TexFlush(&white);
}

void gpu_exit(void)
{
    for (int i = 0; i < g_nimages; i++)
        if (texes[i].loaded)
            C3D_TexDelete(&texes[i].tex);
    C3D_TexDelete(&white);
    linearFree(vbuf);
    shaderProgramFree(&prog);
    DVLB_Free(dvlb);
    C3D_RenderTargetDelete(targets[0]);
    C3D_RenderTargetDelete(targets[1]);
    C3D_Fini();
}

static void flush(void)
{
    int n = vcount - vstart;
    if (n <= 0)
        return;
    C3D_TexBind(0, cur_tex);
    C3D_TexEnvColor(C3D_GetTexEnv(1), cur_add);
    C3D_DrawArrays(GPU_TRIANGLES, vstart, n);
    vstart = vcount;
}

void gpu_begin_frame(void)
{
    frame_no++;
    vcount = vstart = 0;
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
}

void gpu_end_frame(void)
{
    flush();
    C3D_FrameEnd(0);
}

void gpu_set_view(const FlMatrix *v)
{
    view = *v;
}

void gpu_begin_screen(int screen, uint32_t clear, const FlMatrix *v)
{
    flush();
    mask_level = 0;
    in_mask = false;
    mask_nv = 0;
    apply_stencil();
    C3D_RenderTargetClear(targets[screen], C3D_CLEAR_ALL, clear, 0);
    C3D_FrameDrawOn(targets[screen]);
    screen_w = screen ? 320 : 400;
    C3D_Mtx proj;
    Mtx_OrthoTilt(&proj, 0.0f, (float)screen_w, 240.0f, 0.0f, 0.0f, 1.0f, true);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, u_proj, &proj);
    view = *v;
}

static void quad(C3D_Tex *tex, uint32_t add, const float xs[4], const float ys[4],
                 float u0, float v0, float u1, float v1, const float col[4])
{
    if (tex != cur_tex || add != cur_add) {
        flush();
        cur_tex = tex;
        cur_add = add;
    }
    if (vcount + 6 > 6 * MAX_QUADS)
        return;
    Vtx *o = &vbuf[vcount];
    const float us[4] = {u0, u1, u0, u1}, vs[4] = {v0, v0, v1, v1};
    static const int idx[6] = {0, 1, 2, 2, 1, 3};
    for (int i = 0; i < 6; i++) {
        int k = idx[i];
        o[i] = (Vtx){xs[k], ys[k], us[k], vs[k], col[0], col[1], col[2], col[3]};
    }
    if (in_mask && mask_nv + 6 <= 6 * 2048) {
        memcpy(&mask_vtx[mask_nv], o, sizeof(Vtx) * 6);
        mask_nv += 6;
    }
    vcount += 6;
}

void plat_draw_image(int img, float u0, float v0, float u1, float v1, const FlMatrix *m, const FlCxform *cx)
{
    C3D_Tex *tex = get_tex(img);
    if (!tex)
        return;
    FlMatrix M;
    mat_mul(m, &view, &M);
    /* Tiles that meet edge to edge (an inset edge: gen.py copied its pixels
     * into the border, or a cut inside one big image): the PICA fills a pixel
     * whose centre lies on a shared edge for neither quad, so while scrolling
     * the sky flickered through as lines. Each such edge reaches half a pixel
     * further, into the copied pixels: neighbours overlap instead. */
    const FlImage *im = &g_images[img];
    if (im->in_l > 0 || im->in_t > 0 || im->in_r > 0 || im->in_b > 0) {
        float su = sqrtf(M.a * M.a + M.b * M.b), sv = sqrtf(M.c * M.c + M.d * M.d);
        float eu = su > 1e-6f ? 0.5f / su : 0, ev = sv > 1e-6f ? 0.5f / sv : 0;
        if (im->in_l && u0 == im->in_l) u0 -= fminf(eu, im->in_l - 0.25f);
        if (im->in_t && v0 == im->in_t) v0 -= fminf(ev, im->in_t - 0.25f);
        if (im->in_r && u1 == im->w - im->in_r) u1 += fminf(eu, im->in_r - 0.25f);
        if (im->in_b && v1 == im->h - im->in_b) v1 += fminf(ev, im->in_b - 0.25f);
    }
    float xs[4], ys[4];
    mat_apply(&M, u0, v0, &xs[0], &ys[0]);
    mat_apply(&M, u1, v0, &xs[1], &ys[1]);
    mat_apply(&M, u0, v1, &xs[2], &ys[2]);
    mat_apply(&M, u1, v1, &xs[3], &ys[3]);
    /* cull what is off screen */
    float minx = xs[0], maxx = xs[0], miny = ys[0], maxy = ys[0];
    for (int i = 1; i < 4; i++) {
        if (xs[i] < minx) minx = xs[i];
        if (xs[i] > maxx) maxx = xs[i];
        if (ys[i] < miny) miny = ys[i];
        if (ys[i] > maxy) maxy = ys[i];
    }
    if (maxx < 0 || minx > screen_w || maxy < 0 || miny > 240)
        return;
    const TexEnt *t = &texes[img];
    float am = cx->mul[3] / 256.0f;
    if (am > 1) am = 1;
    float col[4] = {cx->mul[0] / 256.0f * am, cx->mul[1] / 256.0f * am, cx->mul[2] / 256.0f * am, am};
    uint32_t add = 0;
    if (cx->add[0] | cx->add[1] | cx->add[2]) {
        int r = (int)(cx->add[0] * am), g = (int)(cx->add[1] * am), b = (int)(cx->add[2] * am);
        r = r < 0 ? 0 : r > 255 ? 255 : r;
        g = g < 0 ? 0 : g > 255 ? 255 : g;
        b = b < 0 ? 0 : b > 255 ? 255 : b;
        add = (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | 0xff000000u;
    }
    if (in_mask) {
        col[0] = col[1] = col[2] = col[3] = 1;
        add = 0;
    }
    quad(tex, add, xs, ys, u0 / t->w2, v0 / t->h2, u1 / t->w2, v1 / t->h2, col);
}

void gpu_rect(float x0, float y0, float x1, float y1, uint32_t rgba)
{
    float a = (rgba & 255) / 255.0f;
    float col[4] = {((rgba >> 24) & 255) / 255.0f * a, ((rgba >> 16) & 255) / 255.0f * a,
                    ((rgba >> 8) & 255) / 255.0f * a, a};
    float xs[4], ys[4];
    mat_apply(&view, x0, y0, &xs[0], &ys[0]);
    mat_apply(&view, x1, y0, &xs[1], &ys[1]);
    mat_apply(&view, x0, y1, &xs[2], &ys[2]);
    mat_apply(&view, x1, y1, &xs[3], &ys[3]);
    quad(&white, 0, xs, ys, 0, 0, 1, 1, col);
}

/* ------------------------------------------------------------------ masks */

static void apply_stencil(void)
{
    if (in_mask) {
        /* mark: where the stencil is at the enclosing level, step it up */
        C3D_StencilTest(true, GPU_EQUAL, mask_level - 1, 0xff, 0xff);
        C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_INCR);
        C3D_DepthTest(false, GPU_ALWAYS, 0);
        C3D_AlphaTest(true, GPU_GREATER, 0x60);
    } else if (mask_level > 0) {
        C3D_StencilTest(true, GPU_EQUAL, mask_level, 0xff, 0x00);
        C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_KEEP);
        C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
        C3D_AlphaTest(false, GPU_ALWAYS, 0);
    } else {
        C3D_StencilTest(false, GPU_ALWAYS, 0, 0xff, 0x00);
        C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_KEEP);
        C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
        C3D_AlphaTest(false, GPU_ALWAYS, 0);
    }
}

bool plat_in_mask(void) { return in_mask; }

void plat_mask_begin(void)
{
    flush();
    if (mask_level < 15)
        mask_start[mask_level] = mask_nv;
    mask_level++;
    in_mask = true;
    apply_stencil();
}

void plat_mask_end(void)
{
    flush();
    in_mask = false;
    apply_stencil();
}

void plat_mask_pop(void)
{
    flush();
    if (mask_level <= 0)
        return;
    /* replay this level's mask quads, stepping the stencil back down */
    int first = mask_level - 1 < 15 ? mask_start[mask_level - 1] : mask_nv;
    int n = mask_nv - first;
    if (n > 0 && vcount + n <= 6 * MAX_QUADS) {
        C3D_StencilTest(true, GPU_EQUAL, mask_level, 0xff, 0xff);
        C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_DECR);
        C3D_DepthTest(false, GPU_ALWAYS, 0);
        C3D_AlphaTest(true, GPU_GREATER, 0x60);
        /* the recorded quads used several textures: draw them one quad at a time */
        for (int i = 0; i < n; i += 6) {
            memcpy(&vbuf[vcount], &mask_vtx[first + i], sizeof(Vtx) * 6);
            vcount += 6;
            /* the texture of a recorded quad is unknown here; the white texture
             * makes the whole quad count, a fair cover for masks (rectangles here) */
            cur_tex = &white;
            cur_add = 0;
            flush();
        }
    }
    mask_nv = first;
    mask_level--;
    apply_stencil();
}
