/* pak.c: shapes.pak and sounds.pak access. Shape images are zlib-compressed
 * premultiplied RGBA8, row-major; the pack is read whole once (it is a few MB). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STBI_ONLY_PNG
#define STBI_SUPPORT_ZLIB
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include "../../include/stb_image.h"

#include "flash.h"
#include "pak.h"

static uint8_t *shapes;
static size_t shapes_len;
static FILE *sounds;

static uint8_t *read_all(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(n ? n : 1);
    if (b && fread(b, 1, n, f) != (size_t)n) {
        free(b);
        b = NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return b;
}

bool pak_open(const char *dir)
{
    char p[256];
    snprintf(p, sizeof p, "%s/shapes.pak", dir);
    shapes = read_all(p, &shapes_len);
    if (!shapes) {
        plat_log("cannot read %s", p);
        return false;
    }
    snprintf(p, sizeof p, "%s/sounds.pak", dir);
    sounds = fopen(p, "rb");
    if (!sounds)
        plat_log("no %s: no sound", p);
    return true;
}

void pak_close(void)
{
    /* before the file system goes away: libc's exit would close it later, on a
     * device that no longer exists */
    if (sounds)
        fclose(sounds);
    sounds = NULL;
    free(shapes);
    shapes = NULL;
    shapes_len = 0;
}

bool pak_image(int img, uint8_t *out)
{
    const FlImage *im = &g_images[img];
    if (im->off + im->len > shapes_len)
        return false;
    int n = stbi_zlib_decode_buffer((char *)out, im->w * im->h * 4, (const char *)shapes + im->off, (int)im->len);
    return n == im->w * im->h * 4;
}

size_t pak_sound(int sound_index, uint32_t off, void *buf, size_t len)
{
    const FlSound *s = &g_sounds[sound_index];
    if (!sounds || off >= s->len)
        return 0;
    if (len > s->len - off)
        len = s->len - off;
    fseek(sounds, (long)(s->off + off), SEEK_SET);
    return fread(buf, 1, len, sounds);
}
