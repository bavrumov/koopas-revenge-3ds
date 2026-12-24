#ifndef PAK_H
#define PAK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool pak_open(const char *dir);
void pak_close(void);
/* Decodes image `img` (g_images) into out: w*h*4 bytes, premultiplied RGBA. */
bool pak_image(int img, uint8_t *out);
/* Reads `len` bytes of sound `sound_index` (g_sounds) from offset `off`. */
size_t pak_sound(int sound_index, uint32_t off, void *buf, size_t len);

#endif
