#ifndef AUDIO_H
#define AUDIO_H

#include <stdbool.h>

bool audio_init(void);
void audio_exit(void);
void audio_update(void);
void audio_set_music(bool on);
bool audio_ok(void);
/* the music playing (sound index, -1 none) and its loop count; restart one */
int audio_music(int *loops);
void audio_music_restart(int si, int loops);
/* for the log: DSP frames ndsp dropped, music buffer underruns */
void audio_stats(unsigned *dropped, unsigned *under);

#endif
