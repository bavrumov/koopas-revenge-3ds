/* main.c: A Koopa's Revenge on the 3DS.
 *
 * The movie runs at its own 20 frames a second on the top screen. Buttons map
 * to the keys the game reads (arrows, Space, Ctrl, Esc, X, Y); its mouse menus
 * get a cursor (Circle Pad, the D-Pad jumps between buttons, A clicks) and the
 * touch screen. The bottom screen is the port's own: a touch copy of the menus,
 * the game's status in levels, the pause menu, saves. */
#include <3ds.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../include/stb_image_write.h"

#include "audio.h"
#include "bottom.h"
#include "gpu.h"
#include "../game/port.h"
#include "../runtime/flash.h"
#include "../runtime/pak.h"
#include "../runtime/render.h"

#define SAVE_DIR "sdmc:/3ds/koopas_revenge_3ds"

static FILE *log_file;

void plat_log(const char *fmt, ...)
{
    if (!log_file)
        return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(log_file, "[%lu] ", (unsigned long)P.frame_counter);
    vfprintf(log_file, fmt, ap);
    fputc('\n', log_file);
    fflush(log_file);
    va_end(ap);
}

bool plat_save_read(const char *name, char *buf, size_t cap, size_t *len)
{
    char p[256];
    snprintf(p, sizeof p, SAVE_DIR "/%s", name);
    FILE *f = fopen(p, "rb");
    if (!f)
        return false;
    *len = fread(buf, 1, cap, f);
    fclose(f);
    return true;
}

/* Writes go through the FS service: the file gets its final size first and the
 * data in one write. Through stdio, the 139 KB of a savestate took 2 s on an
 * Old 3DS, the file growing piece by piece. A .tmp is renamed over the old file. */
static bool fs_write(const char *path, const char *buf, size_t len)
{
    FS_Archive sd;
    if (R_FAILED(FSUSER_OpenArchive(&sd, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""))))
        return false;
    Handle h;
    bool ok = false;
    FSUSER_DeleteFile(sd, fsMakePath(PATH_ASCII, path));
    if (R_SUCCEEDED(FSUSER_OpenFile(&h, sd, fsMakePath(PATH_ASCII, path), FS_OPEN_WRITE | FS_OPEN_CREATE, 0))) {
        u32 written = 0;
        ok = R_SUCCEEDED(FSFILE_SetSize(h, len)) &&
             R_SUCCEEDED(FSFILE_Write(h, &written, 0, buf, (u32)len, FS_WRITE_FLUSH)) && written == len;
        FSFILE_Close(h);
    }
    FSUSER_CloseArchive(sd);
    return ok;
}

void plat_save_write(const char *name, const char *buf, size_t len)
{
    /* SAVE_DIR without its "sdmc:" device prefix, for the FS service */
    const char *dir = strchr(SAVE_DIR, ':') ? strchr(SAVE_DIR, ':') + 1 : SAVE_DIR;
    char p[256], tmp[260], sp[256];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    snprintf(sp, sizeof sp, SAVE_DIR "/%s", name);
    u64 t0 = svcGetSystemTick();
    if (!fs_write(tmp, buf, len)) {
        plat_log("could not write %s", name);
        return;
    }
    char stmp[264];
    snprintf(stmp, sizeof stmp, "%s.tmp", sp);
    remove(sp);
    rename(stmp, sp);
    if (len > 16384)
        plat_log("wrote %s: %u KB in %u ms", name, (unsigned)(len >> 10),
                 (unsigned)((svcGetSystemTick() - t0) / CPU_TICKS_PER_MSEC));
}

/* ------------------------------------------------------------------ screenshots */

/* Both screens as PNGs in the save folder (Y while paused), to check the port
 * without a camera. The framebuffers are BGR, stored column by column from the
 * bottom of each column. */
static void screenshot(void)
{
    static int n;
    const gfxScreen_t scr[2] = {GFX_TOP, GFX_BOTTOM};
    const char *name[2] = {"top", "bottom"};
    for (int s = 0; s < 2; s++) {
        u16 fw, fh;
        u8 *fb = gfxGetFramebuffer(scr[s], GFX_LEFT, &fw, &fh);   /* fw = 240, fh = width */
        int w = fh, h = fw;
        u8 *rgb = malloc((size_t)w * h * 3);
        if (!rgb)
            return;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const u8 *p = fb + ((size_t)x * h + (h - 1 - y)) * 3;
                u8 *o = rgb + ((size_t)y * w + x) * 3;
                o[0] = p[2];
                o[1] = p[1];
                o[2] = p[0];
            }
        char path[128];
        snprintf(path, sizeof path, SAVE_DIR "/shot_%02d_%s.png", n, name[s]);
        stbi_write_png(path, w, h, 3, rgb, w * 3);
        free(rgb);
    }
    plat_log("screenshot %d", n);
    n++;
}

/* ------------------------------------------------------------------ input */

static float cur_x = 275, cur_y = 200;     /* cursor, stage coordinates */
static bool touch_was;
static bool was_paused, input_gate;   /* see the main loop */

static void map_keys(u32 held)
{
    memset(P.keys, 0, sizeof P.keys);
    P.keys[37] = (held & (KEY_DLEFT | KEY_CPAD_LEFT)) != 0;
    P.keys[39] = (held & (KEY_DRIGHT | KEY_CPAD_RIGHT)) != 0;
    P.keys[38] = (held & (KEY_DUP | KEY_CPAD_UP)) != 0;
    P.keys[40] = (held & (KEY_DDOWN | KEY_CPAD_DOWN)) != 0;
    P.keys[32] = (held & (KEY_A | KEY_B)) != 0;      /* jump, flutter */
    P.keys[17] = (held & (KEY_X | KEY_Y)) != 0;      /* run, fire */
    P.keys[27] = (held & KEY_SELECT) != 0;           /* the game's quit menu */
    /* the original's X + Y cheat (+100 lives on the map): L + R + SELECT together,
     * so it can't fire by accident */
    const u32 cheat = KEY_L | KEY_R | KEY_SELECT;
    P.keys[88] = P.keys[89] = (held & cheat) == cheat;
    P.keys[13] = P.keys[32];
}

static void menu_cursor(u32 down, u32 held, bool level)
{
    if (level)
        return;
    circlePosition cp;
    hidCircleRead(&cp);
    if (abs(cp.dx) > 15 || abs(cp.dy) > 15) {
        cur_x += cp.dx / 20.0f;
        cur_y -= cp.dy / 20.0f;
    }
    int dir = (down & KEY_DLEFT) ? 0 : (down & KEY_DRIGHT) ? 1 : (down & KEY_DUP) ? 2 : (down & KEY_DDOWN) ? 3 : -1;
    if (dir >= 0)
        port_snap(dir, &cur_x, &cur_y);
    if (cur_x < 0) cur_x = 0;
    if (cur_y < 0) cur_y = 0;
    if (cur_x > g_stage_w) cur_x = g_stage_w;
    if (cur_y > g_stage_h) cur_y = g_stage_h;
    (void)held;
}

/* ------------------------------------------------------------------ main */

int main(void)
{
    osSetSpeedupEnable(true);
    gfxInitDefault();
    romfsInit();
    mkdir("sdmc:/3ds", 0777);
    mkdir(SAVE_DIR, 0777);
    /* keep the previous run's log: reopening the game must not lose it */
    remove(SAVE_DIR "/log.prev.txt");
    rename(SAVE_DIR "/log.txt", SAVE_DIR "/log.prev.txt");
    log_file = fopen(SAVE_DIR "/log.txt", "w");
    plat_log("A Koopa's Revenge 3DS " APP_VERSION " (" BUILD_COMMIT ")");
    gpu_init();
    if (!pak_open("romfs:")) {
        consoleInit(GFX_BOTTOM, NULL);
        printf("romfs:/shapes.pak is missing\n");
        while (aptMainLoop()) {
            hidScanInput();
            if (hidKeysDown() & KEY_START)
                break;
            gspWaitForVBlank();
        }
        return 0;
    }
    bool snd = audio_init();
    plat_log("sound %s", snd ? "on" : "off (no /3ds/dspfirm.cdc?)");
    hidScanInput();
    if (hidKeysHeld() & KEY_L)
        gpu_bench();
    player_init();
    port_init();
    bottom_init();

    int vb = 0;
    u64 fps_t0 = svcGetSystemTick();
    unsigned cpu_ms = 0, fps_ticks = 0;
    float fps = 0;
    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown(), held = hidKeysHeld(), up = hidKeysUp();
        (void)up;
        if ((held & (KEY_L | KEY_R | KEY_START)) == (KEY_L | KEY_R | KEY_START))
            break;
        if (bottom_paused() && (down & KEY_Y))
            screenshot();
        audio_update();
        if (++vb < 3) {
            /* the movie runs at 20 fps: work on every third frame */
            bottom_input_only(down, held);
            gspWaitForVBlank();
            continue;
        }
        vb = 0;
        u64 t0 = svcGetSystemTick();
        unsigned script_ms = 0;

        GameState gs;
        port_state(&gs);
        /* playing: buttons are the game's keys. A dialog in a level (quit?) has
         * mouse buttons: the cursor comes back for it */
        bool level = gs.scene == SCENE_LEVEL && gs.nbuttons == 0;
        BottomAction act = bottom_update(down, held, &gs);
        if (act == BA_QUIT)
            break;
        /* The press or touch that closed the pause menu is still down on
         * the next frame: the game would take it (A on the map starts the
         * level under the cursor, a touch scrolls it). After the menu
         * closes, the game gets no buttons and no touch until all are let
         * go (the circle pad's position aside). */
        bool paused_now = bottom_paused();
        if (was_paused && !paused_now)
            input_gate = true;
        was_paused = paused_now;
        if (input_gate && !(held & ~(u32)(KEY_CPAD_RIGHT | KEY_CPAD_LEFT | KEY_CPAD_UP | KEY_CPAD_DOWN |
                                          KEY_CSTICK_RIGHT | KEY_CSTICK_LEFT | KEY_CSTICK_UP | KEY_CSTICK_DOWN)))
            input_gate = false;
        if (!paused_now) {
            const u32 held_g = input_gate ? 0 : held, down_g = input_gate ? 0 : down;
            map_keys(held_g);
            if (bottom_take_esc())
                P.keys[27] = true;
            menu_cursor(down_g, held_g, level);
            /* the bottom screen's copy of the menus, or A on the top screen */
            float tx, ty;
            bool touching = !input_gate && bottom_touch_stage(&gs, &tx, &ty);
            if (touching) {
                cur_x = tx;
                cur_y = ty;
            }
            bool click = !level && ((held_g & KEY_A) || touching);
            player_mouse(cur_x, cur_y, click);
            touch_was = touching;
            u64 ts = svcGetSystemTick();
            player_tick();
            script_ms = (unsigned)((svcGetSystemTick() - ts) / CPU_TICKS_PER_MSEC);
        }

        gpu_begin_frame();
        PortView pv;
        port_top_view(&pv);
        gpu_begin_screen(0, pv.widescreen ? g_bgcolor : 0x101010ffu, &pv.view);
        if (!pv.widescreen) {
            FlMatrix id = {1, 0, 0, 1, 0, 0};
            gpu_set_view(&id);
            gpu_rect(pv.clip_x0, pv.clip_y0, pv.clip_x1, pv.clip_y1, g_bgcolor);
            gpu_set_view(&pv.view);
        }
        port_set_top_filter(true);
        render_clip(P.root, &M_IDENT);
        render_set_filter(NULL, NULL);
        {
            FlMatrix id = {1, 0, 0, 1, 0, 0};
            gpu_set_view(&id);
            if (!pv.widescreen) {
                /* pillarbox: cover what the movie drew outside the stage */
                gpu_rect(0, 0, pv.clip_x0, TOP_H, 0x101010ffu);
                gpu_rect(pv.clip_x1, 0, TOP_W, TOP_H, 0x101010ffu);
            }
            if (!level && (P.mouse_shown || gs.scene == SCENE_LEVEL) && !bottom_paused())
                bottom_draw_cursor(pv.view.a * cur_x + pv.view.tx, pv.view.d * cur_y + pv.view.ty);
            bottom_draw_top_overlay(&gs);
        }
        bottom_draw(&gs, cpu_ms, fps);
        gpu_end_frame();

        u64 now = svcGetSystemTick();
        cpu_ms = (unsigned)((now - t0) / CPU_TICKS_PER_MSEC);
        {
            /* a frame over 70 ms (the budget is 50): say where the time went */
            unsigned ub, inf, sw;
            gpu_upload_stats(&ub, &inf, &sw);
            if (cpu_ms > 70)
                plat_log("slow frame %lu: %u ms; scripts %u ms, uploads %u KB (inflate %u ms, swizzle %u ms), root frame %d",
                         (unsigned long)P.frame_counter, cpu_ms, script_ms, ub >> 10, inf, sw, P.root->frame);
        }
        fps_ticks++;
        if (now - fps_t0 >= (u64)SYSCLOCK_ARM11) {
            fps = fps_ticks * (float)SYSCLOCK_ARM11 / (float)(now - fps_t0);
            fps_ticks = 0;
            fps_t0 = now;
        }
        if ((P.frame_counter % 200) == 0) {
            int nt;
            unsigned tb;
            gpu_stats(&nt, &tb);
            unsigned dropped, under;
            audio_stats(&dropped, &under);
            plat_log("frame %lu: %.1f fps, %u ms, %d textures, %u KB, linear free %lu KB, audio dropped %u, underruns %u",
                     (unsigned long)P.frame_counter, fps, cpu_ms, nt, tb >> 10, (unsigned long)(linearSpaceFree() >> 10),
                     dropped, under);
        }
    }
    plat_log("exit");
    audio_exit();
    pak_close();
    gpu_exit();
    if (log_file) {
        fclose(log_file);
        log_file = NULL;
    }
    romfsExit();
    gfxExit();
    return 0;
}
