#ifndef ALBION_AUDIO_SDL_H
#define ALBION_AUDIO_SDL_H

#include "cpu.h"
#include <stdbool.h>
#include <stdint.h>

bool audio_init(bool headless);
void audio_shutdown(void);
void audio_toggle_mute(void);
bool audio_is_muted(void);

/* TTS voice channel (24kHz mono int16 PCM resampled into main 44.1kHz stereo mix with music ducking) */
void audio_tts_push_pcm(const int16_t *samples, uint32_t count, int sample_rate);
void audio_tts_stop(void);
bool audio_tts_is_speaking(void);

/* Returns true if ip matched a hooked Miles AIL/32 function and was handled */
bool audio_try_ail_hook(CPU *c, uint32_t ip);

#endif /* ALBION_AUDIO_SDL_H */
