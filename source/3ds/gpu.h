#ifndef GPU_H
#define GPU_H

#include <stdbool.h>
#include <stdint.h>

#include "../runtime/flash.h"

void gpu_init(void);
void gpu_exit(void);
/* screen: 0 top, 1 bottom. view maps stage (or UI) pixels to screen pixels. */
void gpu_begin_frame(void);
void gpu_begin_screen(int screen, uint32_t clear_rgba, const FlMatrix *view);
void gpu_end_frame(void);
void gpu_set_view(const FlMatrix *view);
/* Untextured rectangle in view space. */
void gpu_rect(float x0, float y0, float x1, float y1, uint32_t rgba);
/* Textures loaded this run, their memory, frames drawn. */
void gpu_stats(int *ntex, unsigned *bytes);
void gpu_trim(void);
/* bytes uploaded since the last call, and the time spent (resets) */
void gpu_upload_stats(unsigned *bytes, unsigned *inflate_ms, unsigned *swizzle_ms);
void gpu_bench(void);

#endif
