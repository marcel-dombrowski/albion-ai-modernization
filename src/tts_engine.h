#ifndef ALBION_TTS_ENGINE_H
#define ALBION_TTS_ENGINE_H

#include "cpu.h"
#include <stdbool.h>
#include <stdint.h>

/* Initialize Kokoro-82M TTS worker, load Albion character tables and voices.ini */
void tts_init(const char *data_dir, bool headless);
void tts_shutdown(void);

/* Runtime settings (persisted via config.ini and voices.ini) */
void  tts_set_enabled(bool en);
bool  tts_is_enabled(void);
void  tts_set_narrator(bool en);
bool  tts_is_narrator_enabled(void);
void  tts_set_speed_mode(int mode); /* 0=0.9x, 1=1.0x, 2=1.15x, 3=1.3x */
int   tts_get_speed_mode(void);
bool  tts_is_available(void);

/* Speak arbitrary text as a named character (sex: 0=male, 1=female, -1=unknown) */
void  tts_speak(const char *speaker, int sex, const char *raw_text);
void  tts_stop(void);

/* Per-character voice configuration for in-game Modern Options UI */
const char *tts_get_last_speaker(void);
const char *tts_get_voice_for(const char *speaker);
const char *tts_cycle_voice_for(const char *speaker, int delta, bool preview);

/* Fast inline check in main.c CPU dispatch loop */
void tts_on_ip(CPU *c, uint32_t ip);

#endif /* ALBION_TTS_ENGINE_H */
