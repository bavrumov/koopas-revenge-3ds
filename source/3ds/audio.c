/* audio.c: the movie's sounds on the DSP (ndsp; needs /3ds/dspfirm.cdc).
 * Channel 0 streams the music (Ogg Vorbis, decoded with stb_vorbis as it plays,
 * looping as the movie asks); channels 1-15 play the effects, which are loaded
 * into linear memory once. Flash's event sounds keep playing when their clip
 * goes away; stopAllSounds() stops everything. */
#include <3ds.h>
#include <stdlib.h>
#include <string.h>

#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include "../../include/stb_vorbis.c"

#include "audio.h"
#include "../runtime/flash.h"
#include "../runtime/pak.h"

#define MUSIC_CH 0
#define SFX_FIRST 1
#define SFX_LAST 15
#define MBUF_SAMPLES 4096
#define NMBUF 3

static bool ok;
static int16_t **sfx;           /* per sound index, PCM in linear memory, or NULL */
static int next_ch = SFX_FIRST;
static int ch_sound[24];        /* which sound a channel plays */
static ndspWaveBuf sfx_wb[24];

static stb_vorbis *music_vorb;
static uint8_t *ogg;
static int music_sound = -1;
static int music_loops;
static ndspWaveBuf mwb[NMBUF];
static int16_t *mbuf;
static bool music_on = true;
static float volume_music = 1.0f, volume_sfx = 1.0f;

/* health, for the log: the music's buffers all ran dry before a refill
 * (underruns); no buffer finished for 2 s while music played (stalled: the
 * DSP or ndsp's thread stopped, e.g. after sleep) */
static unsigned underruns;
static u64 last_done;
static bool stalled;
static aptHookCookie apt_cookie;

static void apt_hook(APT_HookType hook, void *param)
{
    (void)param;
    static const char *const names[] = {"suspend", "restore", "sleep", "wakeup", "exit"};
    if (hook <= APTHOOK_ONEXIT)
        plat_log("apt: %s (ndsp dropped %lu frames so far)", names[hook], (unsigned long)ndspGetDroppedFrames());
    if (hook == APTHOOK_ONRESTORE || hook == APTHOOK_ONWAKEUP)
        last_done = svcGetSystemTick();   /* the time away is not a stall */
}

bool audio_init(void)
{
    if (R_FAILED(ndspInit()))
        return false;
    ok = true;
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    int n = 0;
    for (int i = 0; i < g_nchars; i++)
        if (g_chars[i].kind == CH_SOUND && g_chars[i].idx + 1 > n)
            n = g_chars[i].idx + 1;
    sfx = calloc(n ? n : 1, sizeof *sfx);
    for (int i = 0; i < n; i++) {
        const FlSound *s = &g_sounds[i];
        if (s->music || !s->len)
            continue;
        sfx[i] = linearAlloc(s->len);
        if (sfx[i]) {
            pak_sound(i, 0, sfx[i], s->len);
            DSP_FlushDataCache(sfx[i], s->len);
        }
    }
    mbuf = linearAlloc(MBUF_SAMPLES * 2 * NMBUF);
    aptHook(&apt_cookie, apt_hook, NULL);
    for (int c = 0; c <= SFX_LAST; c++) {
        ndspChnReset(c);
        ndspChnSetInterp(c, NDSP_INTERP_LINEAR);
        ndspChnSetFormat(c, NDSP_FORMAT_MONO_PCM16);
        ch_sound[c] = -1;
    }
    return true;
}

void audio_exit(void)
{
    if (!ok)
        return;
    aptUnhook(&apt_cookie);
    /* a stalled ndsp waits on the DSP forever, and ndspExit with it (the game
     * froze on quit): leave it to the process's end */
    if (stalled) {
        plat_log("audio stalled: not closing the DSP");
        return;
    }
    ndspExit();
    if (music_vorb)
        stb_vorbis_close(music_vorb);
    free(ogg);
}

static void set_mix(int ch, float vol)
{
    float mix[12] = {0};
    mix[0] = mix[1] = vol;
    ndspChnSetMix(ch, mix);
}

static void music_stop(void)
{
    ndspChnWaveBufClear(MUSIC_CH);
    if (music_vorb) {
        stb_vorbis_close(music_vorb);
        music_vorb = NULL;
    }
    free(ogg);
    ogg = NULL;
    music_sound = -1;
}

static void music_fill(ndspWaveBuf *wb, int16_t *pcm)
{
    int got = 0;
    while (got < MBUF_SAMPLES && music_vorb) {
        int n = stb_vorbis_get_samples_short_interleaved(music_vorb, 1, pcm + got, MBUF_SAMPLES - got);
        if (n <= 0) {
            if (music_loops > 1) {
                music_loops--;
                if (!stb_vorbis_seek_start(music_vorb)) {
                    plat_log("music %d: could not loop", music_sound);
                    music_loops = 0;
                    break;
                }
                continue;
            }
            if (music_loops) {   /* once: the buffers then stay done */
                plat_log("music %d ended", music_sound);
                music_loops = 0;
            }
            break;
        }
        got += n;
    }
    if (got == 0)
        return;
    memset(wb, 0, sizeof *wb);
    wb->data_vaddr = pcm;
    wb->nsamples = got;
    DSP_FlushDataCache(pcm, got * 2);
    ndspChnWaveBufAdd(MUSIC_CH, wb);
}

static void music_start(int si, int loops)
{
    music_stop();
    const FlSound *s = &g_sounds[si];
    ogg = malloc(s->len);
    if (!ogg || pak_sound(si, 0, ogg, s->len) != s->len) {
        plat_log("music %d: %s", si, ogg ? "could not read it" : "no memory for it");
        return;
    }
    int err;
    music_vorb = stb_vorbis_open_memory(ogg, (int)s->len, &err, NULL);
    if (!music_vorb) {
        plat_log("music %d: could not open it (error %d)", si, err);
        return;
    }
    plat_log("music %d, %d loops", si, loops);
    music_sound = si;
    music_loops = loops > 0 ? loops : 1;
    last_done = svcGetSystemTick();
    ndspChnSetRate(MUSIC_CH, (float)s->rate);
    set_mix(MUSIC_CH, music_on ? volume_music : 0);
    for (int i = 0; i < NMBUF; i++)
        music_fill(&mwb[i], mbuf + i * MBUF_SAMPLES);
}

void audio_update(void)
{
    if (!ok || !music_vorb)
        return;
    int done = 0;
    for (int i = 0; i < NMBUF; i++)
        if (mwb[i].status == NDSP_WBUF_DONE)
            done++;
    u64 now = svcGetSystemTick();
    if (done) {
        if (stalled)
            plat_log("music %d: playing again", music_sound);
        stalled = false;
        last_done = now;
        if (done == NMBUF && music_loops)
            underruns++;
    } else if (!stalled && music_loops && last_done && now - last_done > 2 * (u64)SYSCLOCK_ARM11) {
        stalled = true;
        plat_log("music %d: stalled (no buffer done for 2 s; ndsp dropped %lu frames)", music_sound,
                 (unsigned long)ndspGetDroppedFrames());
    }
    for (int i = 0; i < NMBUF; i++)
        if (mwb[i].status == NDSP_WBUF_DONE)
            music_fill(&mwb[i], mbuf + i * MBUF_SAMPLES);
}

void audio_stats(unsigned *dropped, unsigned *under)
{
    *dropped = ok ? (unsigned)ndspGetDroppedFrames() : 0;
    *under = underruns;
}

void plat_sound_start(int ch, const FlSoundStart *st)
{
    if (!ok || g_chars[ch].kind != CH_SOUND)
        return;
    int si = g_chars[ch].idx;
    const FlSound *s = &g_sounds[si];
    if (st->stop) {
        if (si == music_sound) {
            plat_log("music %d stopped by the movie", si);
            music_stop();
        }
        for (int c = SFX_FIRST; c <= SFX_LAST; c++)
            if (ch_sound[c] == si) {
                ndspChnWaveBufClear(c);
                ch_sound[c] = -1;
            }
        return;
    }
    if (s->music) {
        music_start(si, st->loops);
        return;
    }
    if (!sfx[si])
        return;
    if (st->nomultiple)
        for (int c = SFX_FIRST; c <= SFX_LAST; c++)
            if (ch_sound[c] == si && ndspChnIsPlaying(c))
                return;
    int c = next_ch;
    next_ch = next_ch == SFX_LAST ? SFX_FIRST : next_ch + 1;
    ndspChnWaveBufClear(c);
    ndspChnSetRate(c, (float)s->rate);
    set_mix(c, volume_sfx);
    ndspWaveBuf *wb = &sfx_wb[c];
    memset(wb, 0, sizeof *wb);
    wb->data_vaddr = sfx[si];
    wb->nsamples = s->len / 2;
    wb->looping = false;
    ch_sound[c] = si;
    ndspChnWaveBufAdd(c, wb);
}

void plat_sound_stop_all(void)
{
    if (!ok)
        return;
    music_stop();
    for (int c = SFX_FIRST; c <= SFX_LAST; c++) {
        ndspChnWaveBufClear(c);
        ch_sound[c] = -1;
    }
}

int audio_music(int *loops)
{
    *loops = music_loops;
    return music_vorb ? music_sound : -1;
}

void audio_music_restart(int si, int loops)
{
    plat_log("state's music: %d, %d loops", si, loops);
    music_stop();
    if (si >= 0 && g_sounds[si].music)   /* si comes from this build: the state checks it */
        music_start(si, loops);
}

void audio_set_music(bool on)
{
    music_on = on;
    if (ok)
        set_mix(MUSIC_CH, on ? volume_music : 0);
}

bool audio_ok(void) { return ok; }
