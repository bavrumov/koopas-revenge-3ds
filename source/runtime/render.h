/* render.h: what the runtime's renderer and text layout need from a platform. */
#ifndef RENDER_H
#define RENDER_H

#include "flash.h"

/* Draws the part (u0,v0)-(u1,v1) (pixels) of image `img`; m maps image pixels to
 * stage pixels. Images are premultiplied RGBA. */
void plat_draw_image(int img, float u0, float v0, float u1, float v1, const FlMatrix *m, const FlCxform *cx);

/* Masks: between begin and end, draws only mark the mask; the content drawn until
 * pop is clipped to it. Masks may nest. */
void plat_mask_begin(void);
void plat_mask_end(void);
void plat_mask_pop(void);
bool plat_in_mask(void);

/* Return false to skip a clip (and its children). */
typedef bool (*RenderFilter)(void *ctx, Clip *c);
void render_set_filter(RenderFilter f, void *ctx);
void render_clip(Clip *c, const FlMatrix *view);
/* A shape character on its own (icons for the bottom screen). */
void render_shape(int ch, const FlMatrix *m, const FlCxform *cx);

void text_draw(Clip *c, const FlMatrix *m, const FlCxform *cx);
Str *text_value(Clip *c);
/* Plain text drawing with the movie's fonts, for the 3DS's own screens. */
float text_line(int face, bool bold, float px, float x, float y, uint32_t rgba, const char *s, const FlMatrix *view);
float text_width(int face, bool bold, float px, const char *s);

#endif
