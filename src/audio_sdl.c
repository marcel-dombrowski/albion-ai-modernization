#include "albion_addrs.h"
#include "audio_sdl.h"
#include <SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AUDIO_RATE        44100
#define MAX_DIG_SAMPLES   32
#define MAX_MIDI_SEQS     4
#define MAX_SYNTH_VOICES  48

/* AIL status constants */
#define AIL_SMP_FREE    1
#define AIL_SMP_DONE    2
#define AIL_SMP_PLAYING 4
#define AIL_SEQ_DONE    2
#define AIL_SEQ_PLAYING 4

typedef struct DigSample {
    bool     allocated;
    bool     playing;
    uint8_t *pcm;      /* Owned copy of sample bytes (signed 8-bit PCM in Albion) */
    uint32_t len;
    double   pos;
    double   step;     /* rate / AUDIO_RATE */
    int      rate;
    int      volume;   /* 0..127 */
    int      pan;      /* 0..127 (64=center) */
    int      loop_cnt; /* 0 = infinite, 1 = play once */
} DigSample;

typedef struct SynthVoice {
    bool   active;
    int    seq_id;
    int    ch;
    int    note;
    int    program;
    float  vel;
    float  pan;
    double phase;
    double phase2;
    double freq;
    double env;
    double release_rate;
    double age;
    double duration_sec; /* XMIDI note-on carries explicit duration! */
    bool   releasing;
    bool   is_drum;
    uint32_t rng;
} SynthVoice;

typedef struct XmidiSeq {
    bool     allocated;
    bool     playing;
    bool     paused;
    uint8_t *evnt;       /* Owned copy of XMID EVNT chunk */
    uint32_t evnt_len;
    uint32_t pos;
    double   wait_ticks; /* XMIDI runs at 120 ticks/sec */
    int      volume;     /* 0..127 */
    int      loop_cnt;   /* 0 = infinite */
    int      ch_prog[16];
    int      ch_vol[16];
    int      ch_pan[16];
} XmidiSeq;

static SDL_AudioDeviceID g_audio_dev = 0;
static bool              g_audio_headless = false;
static bool              g_audio_muted = false;
static DigSample         g_samples[MAX_DIG_SAMPLES];
static XmidiSeq          g_seqs[MAX_MIDI_SEQS];
static SynthVoice        g_voices[MAX_SYNTH_VOICES];

/* ---- TTS Voice Ring Buffer (24kHz mono int16 -> 44.1kHz stereo mix with smooth music ducking) ---- */
#define TTS_RING_CAP (24000 * 60) /* up to 60 seconds queued */
static int16_t  g_tts_ring[TTS_RING_CAP];
static uint32_t g_tts_rpos = 0;
static uint32_t g_tts_wpos = 0;
static double   g_tts_frac = 0.0;
static double   g_tts_step = 24000.0 / (double)AUDIO_RATE;
static float    g_music_duck = 1.0f;

static inline uint32_t tts_ring_avail(void) {
    return (g_tts_wpos + TTS_RING_CAP - g_tts_rpos) % TTS_RING_CAP;
}

void audio_tts_push_pcm(const int16_t *samples, uint32_t count, int sample_rate) {
    if (!samples || count == 0 || g_audio_headless || g_audio_dev == 0) return;
    SDL_LockAudioDevice(g_audio_dev);
    if (sample_rate > 0) g_tts_step = (double)sample_rate / (double)AUDIO_RATE;
    uint32_t space = (TTS_RING_CAP - 1) - tts_ring_avail();
    if (count > space) count = space;
    for (uint32_t i = 0; i < count; i++) {
        g_tts_ring[g_tts_wpos] = samples[i];
        g_tts_wpos = (g_tts_wpos + 1) % TTS_RING_CAP;
    }
    SDL_UnlockAudioDevice(g_audio_dev);
}

void audio_tts_stop(void) {
    if (g_audio_dev == 0) {
        g_tts_rpos = g_tts_wpos = 0;
        g_tts_frac = 0.0;
        return;
    }
    SDL_LockAudioDevice(g_audio_dev);
    g_tts_rpos = g_tts_wpos = 0;
    g_tts_frac = 0.0;
    SDL_UnlockAudioDevice(g_audio_dev);
}

bool audio_tts_is_speaking(void) {
    return tts_ring_avail() > 0;
}

static float midi_note_to_freq(int note) {
    return 440.0f * powf(2.0f, (float)(note - 69) / 12.0f);
}

static void kill_seq_voices(int seq_id) {
    for (int i = 0; i < MAX_SYNTH_VOICES; i++) {
        if (g_voices[i].active && g_voices[i].seq_id == seq_id) {
            g_voices[i].active = false;
        }
    }
}

static void trigger_voice(int seq_id, int ch, int note, int vel, int prog, int ch_vol, int ch_pan, double dur_sec) {
    if (vel <= 0) return;
    /* Find free or oldest/quietest voice */
    int slot = -1;
    double oldest = -1.0;
    for (int i = 0; i < MAX_SYNTH_VOICES; i++) {
        if (!g_voices[i].active) { slot = i; break; }
        if (g_voices[i].age > oldest) { oldest = g_voices[i].age; slot = i; }
    }
    if (slot < 0) return;

    SynthVoice *v = &g_voices[slot];
    memset(v, 0, sizeof(*v));
    v->active = true;
    v->seq_id = seq_id;
    v->ch = ch;
    v->note = note;
    v->program = prog;
    v->vel = ((float)vel / 127.0f) * ((float)ch_vol / 127.0f);
    v->pan = (float)ch_pan / 127.0f;
    v->freq = (double)midi_note_to_freq(note);
    v->env = 1.0;
    v->age = 0.0;
    v->duration_sec = (dur_sec > 0.01) ? dur_sec : 0.25;
    v->is_drum = (ch == 9);
    v->rng = 0x12345678u ^ (uint32_t)(note * 2654435761u + slot * 97u);

    /* Gentle release rate based on GM instrument family */
    if (v->is_drum) v->release_rate = 14.0;
    else if (prog >= 40 && prog <= 55) v->release_rate = 2.5; /* Strings / Choir */
    else if (prog >= 80 && prog <= 103) v->release_rate = 3.0; /* Synth pads */
    else v->release_rate = 6.0;
}

static uint32_t read_vlq(const uint8_t *buf, uint32_t len, uint32_t *pos) {
    uint32_t val = 0;
    for (int i = 0; i < 4 && *pos < len; i++) {
        uint8_t b = buf[(*pos)++];
        val = (val << 7) | (b & 0x7Fu);
        if (!(b & 0x80u)) break;
    }
    return val;
}

static void step_xmidi_seq(XmidiSeq *s, int seq_id, double dt_ticks) {
    if (!s->playing || s->paused || !s->evnt || s->evnt_len == 0) return;
    s->wait_ticks -= dt_ticks;
    int safety = 0;
    while (s->wait_ticks <= 0.0 && safety++ < 256) {
        if (s->pos >= s->evnt_len) {
            if (s->loop_cnt == 0 || --s->loop_cnt > 0) {
                s->pos = 0;
                continue;
            }
            s->playing = false;
            return;
        }
        uint8_t b = s->evnt[s->pos++];
        if (b < 0x80u) {
            /* XMIDI interval delay (in 1/120 sec ticks) */
            uint32_t delay = b;
            while (s->pos < s->evnt_len && b == 0x7Fu && s->evnt[s->pos] < 0x80u) {
                b = s->evnt[s->pos++];
                delay += b;
            }
            s->wait_ticks += (double)delay;
            continue;
        }
        uint8_t type = b & 0xF0u;
        int ch = b & 0x0Fu;
        if (type == 0x90u) { /* Note On + XMIDI VLQ duration */
            if (s->pos + 2 > s->evnt_len) { s->pos = s->evnt_len; break; }
            uint8_t note = s->evnt[s->pos++];
            uint8_t vel  = s->evnt[s->pos++];
            uint32_t dur_ticks = read_vlq(s->evnt, s->evnt_len, &s->pos);
            if (vel > 0) {
                trigger_voice(seq_id, ch, note, vel, s->ch_prog[ch], s->ch_vol[ch], s->ch_pan[ch],
                              (double)dur_ticks / 120.0);
            }
        } else if (type == 0x80u) {
            if (s->pos + 2 <= s->evnt_len) s->pos += 2;
        } else if (type == 0xA0u || type == 0xE0u) {
            if (s->pos + 2 <= s->evnt_len) s->pos += 2;
        } else if (type == 0xB0u) { /* Control Change */
            if (s->pos + 2 <= s->evnt_len) {
                uint8_t cc = s->evnt[s->pos++];
                uint8_t val = s->evnt[s->pos++];
                if (cc == 7) s->ch_vol[ch] = val;
                else if (cc == 10) s->ch_pan[ch] = val;
                else if (cc == 123 || cc == 120) kill_seq_voices(seq_id);
            }
        } else if (type == 0xC0u) { /* Program Change */
            if (s->pos < s->evnt_len) s->ch_prog[ch] = s->evnt[s->pos++];
        } else if (type == 0xD0u) {
            if (s->pos < s->evnt_len) s->pos++;
        } else if (b == 0xFFu) { /* Meta event */
            if (s->pos >= s->evnt_len) break;
            uint8_t meta = s->evnt[s->pos++];
            uint32_t mlen = read_vlq(s->evnt, s->evnt_len, &s->pos);
            if (meta == 0x2Fu) { /* End of track */
                if (s->loop_cnt == 0 || --s->loop_cnt > 0) {
                    s->pos = 0;
                    s->wait_ticks = 0.0;
                    continue;
                }
                s->playing = false;
                return;
            }
            if (s->pos + mlen <= s->evnt_len) s->pos += mlen;
            else s->pos = s->evnt_len;
        } else if (b == 0xF0u || b == 0xF7u) { /* SysEx */
            uint32_t slen = read_vlq(s->evnt, s->evnt_len, &s->pos);
            if (s->pos + slen <= s->evnt_len) s->pos += slen;
            else s->pos = s->evnt_len;
        }
    }
}

static float synth_voice_sample(SynthVoice *v, double dt) {
    v->age += dt;
    if (!v->releasing && v->age >= v->duration_sec) {
        v->releasing = true;
    }
    if (v->releasing) {
        v->env -= v->release_rate * dt;
        if (v->env <= 0.001) { v->active = false; return 0.0f; }
    }
    /* Fast attack smoothing (5 ms) */
    double att = (v->age < 0.005) ? (v->age / 0.005) : 1.0;

    if (v->is_drum) {
        /* Synthesize GM percussion (kick, snare, hi-hat/cymbal) */
        v->rng = v->rng * 1664525u + 1013904223u;
        float noise = ((float)(int32_t)v->rng) * (1.0f / 2147483648.0f);
        double decay = exp(-v->age * 22.0);
        if (v->note == 35 || v->note == 36) { /* Kick */
            double f = 55.0 + 95.0 * exp(-v->age * 35.0);
            v->phase += 6.28318530718 * f * dt;
            return (float)(sin(v->phase) * exp(-v->age * 11.0)) * 0.65f;
        }
        if (v->note == 38 || v->note == 40) { /* Snare */
            v->phase += 6.28318530718 * 185.0 * dt;
            return (float)(sin(v->phase) * exp(-v->age * 16.0) * 0.4 + noise * decay * 0.45);
        }
        /* Hi-hat / cymbal / percussion */
        return (float)(noise * exp(-v->age * ((v->note == 42 || v->note == 44) ? 38.0 : 12.0)) * 0.30);
    }

    /* Warm 2-operator FM / additive timbre shaped by GM program family */
    int p = v->program;
    double mod_ratio = 2.0, mod_idx = 0.8;
    double sustain_decay = 1.6;
    if (p >= 40 && p <= 55) {        /* Strings / Choir */
        mod_ratio = 1.003; mod_idx = 0.45; sustain_decay = 0.25;
    } else if (p >= 56 && p <= 79) { /* Brass / Reeds / Flutes */
        mod_ratio = 2.0; mod_idx = (p < 72) ? 1.3 : 0.35; sustain_decay = 0.4;
    } else if (p >= 32 && p <= 39) { /* Bass */
        mod_ratio = 1.0; mod_idx = 1.1; sustain_decay = 2.2;
    } else if (p >= 24 && p <= 31) { /* Guitar / Plucked */
        mod_ratio = 3.0; mod_idx = 1.4 * exp(-v->age * 5.0); sustain_decay = 2.8;
    } else if (p >= 80 && p <= 103) { /* Synth Lead / Pad */
        mod_ratio = 1.5; mod_idx = 0.7; sustain_decay = 0.3;
    } else {                          /* Piano / Organ / Keys */
        mod_ratio = 2.0; mod_idx = 1.0 * exp(-v->age * 4.0); sustain_decay = 1.8;
    }

    double w = 6.28318530718 * v->freq * dt;
    v->phase  += w;
    v->phase2 += w * mod_ratio;
    if (v->phase > 6.28318530718)  v->phase  -= 6.28318530718;
    if (v->phase2 > 6.28318530718) v->phase2 -= 6.28318530718;

    double s = sin(v->phase + mod_idx * sin(v->phase2));
    double env = att * v->env * exp(-v->age * sustain_decay);
    if (env < 0.0005) { v->active = false; return 0.0f; }
    return (float)(s * env);
}

static void audio_callback(void *userdata, Uint8 *stream, int len) {
    (void)userdata;
    int16_t *out = (int16_t *)stream;
    int frames = len / (2 * (int)sizeof(int16_t));
    memset(out, 0, (size_t)len);
    if (g_audio_muted) return;

    const double dt = 1.0 / (double)AUDIO_RATE;
    const double ticks_per_frame = 120.0 / (double)AUDIO_RATE;

    for (int f = 0; f < frames; f++) {
        float mix_l = 0.0f, mix_r = 0.0f;

        /* 1. Advance XMIDI sequences */
        for (int i = 0; i < MAX_MIDI_SEQS; i++) {
            if (g_seqs[i].playing && !g_seqs[i].paused) {
                step_xmidi_seq(&g_seqs[i], i, ticks_per_frame);
            }
        }

        /* Smooth music ducking when TTS voice is speaking */
        bool speaking = (tts_ring_avail() > 0);
        float duck_target = speaking ? 0.32f : 1.0f;
        g_music_duck += (duck_target - g_music_duck) * 0.0004f;

        /* 2. Mix polyphonic MIDI synth voices */
        for (int i = 0; i < MAX_SYNTH_VOICES; i++) {
            SynthVoice *v = &g_voices[i];
            if (!v->active) continue;
            float seq_vol = (v->seq_id >= 0 && v->seq_id < MAX_MIDI_SEQS)
                          ? ((float)g_seqs[v->seq_id].volume / 127.0f) : 1.0f;
            float s = synth_voice_sample(v, dt) * v->vel * seq_vol * 0.30f * g_music_duck;
            mix_l += s * (1.0f - v->pan * 0.5f);
            mix_r += s * (0.5f + v->pan * 0.5f);
        }

        /* 3. Mix digital SFX PCM channels */
        for (int i = 0; i < MAX_DIG_SAMPLES; i++) {
            DigSample *d = &g_samples[i];
            if (!d->playing || !d->pcm || d->len == 0) continue;
            uint32_t idx = (uint32_t)d->pos;
            if (idx >= d->len) {
                if (d->loop_cnt == 0 || --d->loop_cnt > 0) {
                    d->pos = 0.0;
                    idx = 0;
                } else {
                    d->playing = false;
                    continue;
                }
            }
            /* Albion digital samples are unsigned 8-bit PCM (0..255, silence = 128) */
            float s0 = ((float)d->pcm[idx] - 128.0f) * (1.0f / 128.0f);
            float s1 = (idx + 1 < d->len) ? (((float)d->pcm[idx + 1] - 128.0f) * (1.0f / 128.0f)) : s0;
            float frac = (float)(d->pos - (double)idx);
            float s = (s0 + (s1 - s0) * frac) * ((float)d->volume / 127.0f) * 0.22f * (0.45f + 0.55f * g_music_duck);
            float pan = (float)d->pan / 127.0f;
            mix_l += s * (1.0f - pan * 0.5f);
            mix_r += s * (0.5f + pan * 0.5f);
            d->pos += d->step;
        }

        /* 4. Mix TTS speech channel (24kHz mono -> 44.1kHz stereo) */
        uint32_t avail = tts_ring_avail();
        if (avail > 0) {
            float s0 = (float)g_tts_ring[g_tts_rpos] * (1.0f / 32768.0f);
            uint32_t next_r = (g_tts_rpos + 1) % TTS_RING_CAP;
            float s1 = (avail > 1) ? ((float)g_tts_ring[next_r] * (1.0f / 32768.0f)) : s0;
            float voice_s = (s0 + (s1 - s0) * (float)g_tts_frac) * 0.92f;
            mix_l += voice_s;
            mix_r += voice_s;
            g_tts_frac += g_tts_step;
            while (g_tts_frac >= 1.0 && g_tts_rpos != g_tts_wpos) {
                g_tts_frac -= 1.0;
                g_tts_rpos = (g_tts_rpos + 1) % TTS_RING_CAP;
            }
        }

        /* Soft clip to int16 */
        if (mix_l > 1.0f) mix_l = 1.0f; else if (mix_l < -1.0f) mix_l = -1.0f;
        if (mix_r > 1.0f) mix_r = 1.0f; else if (mix_r < -1.0f) mix_r = -1.0f;
        out[f * 2 + 0] = (int16_t)(mix_l * 30000.0f);
        out[f * 2 + 1] = (int16_t)(mix_r * 30000.0f);
    }
}

bool audio_init(bool headless) {
    g_audio_headless = headless;
    memset(g_samples, 0, sizeof(g_samples));
    memset(g_seqs, 0, sizeof(g_seqs));
    memset(g_voices, 0, sizeof(g_voices));
    if (headless) return true;

    if (!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO)) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            fprintf(stderr, "[AUDIO] SDL_InitSubSystem(AUDIO) failed: %s\n", SDL_GetError());
            return false;
        }
    }

    SDL_AudioSpec want, have;
    memset(&want, 0, sizeof(want));
    want.freq = AUDIO_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = audio_callback;

    g_audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (g_audio_dev == 0) {
        fprintf(stderr, "[AUDIO] SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
        return false;
    }
    SDL_PauseAudioDevice(g_audio_dev, 0);
    fprintf(stderr, "[AUDIO] SDL2 audio initialized (%d Hz stereo, 32 DIG + 48-voice XMIDI synth)\n", have.freq);
    return true;
}

void audio_shutdown(void) {
    if (g_audio_dev) {
        SDL_CloseAudioDevice(g_audio_dev);
        g_audio_dev = 0;
    }
    for (int i = 0; i < MAX_DIG_SAMPLES; i++) { free(g_samples[i].pcm); g_samples[i].pcm = NULL; }
    for (int i = 0; i < MAX_MIDI_SEQS; i++)   { free(g_seqs[i].evnt);   g_seqs[i].evnt = NULL; }
}

void audio_toggle_mute(void) { g_audio_muted = !g_audio_muted; }
bool audio_is_muted(void) { return g_audio_muted; }

static void lock_audio(void)   { if (g_audio_dev) SDL_LockAudioDevice(g_audio_dev); }
static void unlock_audio(void) { if (g_audio_dev) SDL_UnlockAudioDevice(g_audio_dev); }

/* Extract the Nth EVNT chunk from a Miles XMIDI buffer in guest RAM */
static bool parse_xmidi_evnt(CPU *c, uint32_t ptr, int seq_num, uint8_t **out_buf, uint32_t *out_len) {
    if (ptr == 0 || ptr + 16 > c->mem_size) return false;
    const uint8_t *base = c->mem + ptr;
    uint32_t max_scan = c->mem_size - ptr;
    if (max_scan > 512u * 1024u) max_scan = 512u * 1024u;

    int found = 0;
    for (uint32_t i = 0; i + 8 < max_scan; i++) {
        if (base[i] == 'E' && base[i+1] == 'V' && base[i+2] == 'N' && base[i+3] == 'T') {
            uint32_t clen = ((uint32_t)base[i+4] << 24) | ((uint32_t)base[i+5] << 16) |
                            ((uint32_t)base[i+6] << 8)  | (uint32_t)base[i+7];
            if (clen > 0 && i + 8 + clen <= max_scan) {
                if (found == seq_num) {
                    uint8_t *copy = (uint8_t *)malloc(clen);
                    if (!copy) return false;
                    memcpy(copy, base + i + 8, clen);
                    *out_buf = copy;
                    *out_len = clen;
                    return true;
                }
                found++;
                i += 7 + clen;
            }
        }
    }
    return false;
}

/* Helper to read cdecl stack arguments: arg0 = [ESP+4], arg1 = [ESP+8], arg2 = [ESP+12] */
static inline uint32_t arg_u32(CPU *c, int idx) {
    return mem_r32(c, c->r[REG_ESP] + 4u + (uint32_t)idx * 4u);
}

bool audio_try_ail_hook(CPU *c, uint32_t ip) {
    switch (ip) {
        case HOOK_AIL_SET_PREFERENCE:
        case HOOK_AIL_STARTUP: /* AIL_startup / shutdown */
        case HOOK_AIL_SET_GTL_FILENAME_PREFIX:
        case HOOK_AIL_UNINSTALL_MDI_DRIVER:
        case HOOK_AIL_UNINSTALL_DIG_DRIVER:
        case HOOK_AIL_DESTROY_WAVE_SYNTHESIZER:
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;

        case HOOK_AIL_INSTALL_MDI_INI: { /* AIL_install_MDI_INI(HMDIDRIVER *mdi) -> 0=ok */
            uint32_t out_ptr = arg_u32(c, 0);
            if (out_ptr) mem_w32(c, out_ptr, 0x00010001u);
            fprintf(stderr, "[AUDIO] AIL_install_MDI_INI -> OK\n");
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_INSTALL_DIG_INI: { /* AIL_install_DIG_INI(HDIGDRIVER *dig) -> 0=ok */
            uint32_t out_ptr = arg_u32(c, 0);
            if (out_ptr) mem_w32(c, out_ptr, 0x00020001u);
            fprintf(stderr, "[AUDIO] AIL_install_DIG_INI -> OK\n");
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_CREATE_WAVE_SYNTHESIZER: /* AIL_create_wave_synthesizer -> non-zero handle */
            c->r[REG_EAX] = 0x00030001u;
            c->eip = pop32(c);
            return true;

        /* ---- MIDI Sequence API ---- */
        case HOOK_AIL_ALLOCATE_SEQUENCE_HANDLE: {
            uint32_t h = 0;
            lock_audio();
            for (int i = 0; i < MAX_MIDI_SEQS; i++) {
                if (!g_seqs[i].allocated) {
                    memset(&g_seqs[i], 0, sizeof(XmidiSeq));
                    g_seqs[i].allocated = true;
                    g_seqs[i].volume = 127;
                    for (int ch = 0; ch < 16; ch++) { g_seqs[i].ch_vol[ch] = 100; g_seqs[i].ch_pan[ch] = 64; }
                    h = (uint32_t)(i + 1);
                    break;
                }
            }
            unlock_audio();
            c->r[REG_EAX] = h;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_RELEASE_SEQUENCE_HANDLE: { /* AIL_release_sequence_handle(seq) */
            int id = (int)arg_u32(c, 0) - 1;
            if (id >= 0 && id < MAX_MIDI_SEQS) {
                lock_audio();
                kill_seq_voices(id);
                free(g_seqs[id].evnt);
                memset(&g_seqs[id], 0, sizeof(XmidiSeq));
                unlock_audio();
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_INIT_SEQUENCE: { /* AIL_init_sequence(seq, data_ptr, seq_num) -> 1=ok */
            int id = (int)arg_u32(c, 0) - 1;
            uint32_t data_ptr = arg_u32(c, 1);
            int seq_num = (int)arg_u32(c, 2);
            int ok = 0;
            if (id >= 0 && id < MAX_MIDI_SEQS) {
                uint8_t *ev = NULL; uint32_t evlen = 0;
                if (parse_xmidi_evnt(c, data_ptr, seq_num, &ev, &evlen)) {
                    lock_audio();
                    kill_seq_voices(id);
                    free(g_seqs[id].evnt);
                    g_seqs[id].evnt = ev;
                    g_seqs[id].evnt_len = evlen;
                    g_seqs[id].pos = 0;
                    g_seqs[id].wait_ticks = 0.0;
                    g_seqs[id].playing = false;
                    g_seqs[id].paused = false;
                    for (int ch = 0; ch < 16; ch++) {
                        g_seqs[id].ch_prog[ch] = 0;
                        g_seqs[id].ch_vol[ch] = 100;
                        g_seqs[id].ch_pan[ch] = 64;
                    }
                    unlock_audio();
                    fprintf(stderr, "[AUDIO] XMIDI seq %d loaded (%u EVNT bytes)\n", id + 1, evlen);
                    ok = 1;
                }
            }
            c->r[REG_EAX] = (uint32_t)ok;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_START_SEQUENCE: { /* AIL_start_sequence(seq) */
            int id = (int)arg_u32(c, 0) - 1;
            if (id >= 0 && id < MAX_MIDI_SEQS) {
                lock_audio();
                g_seqs[id].pos = 0;
                g_seqs[id].wait_ticks = 0.0;
                g_seqs[id].playing = (g_seqs[id].evnt != NULL);
                g_seqs[id].paused = false;
                unlock_audio();
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_STOP_SEQUENCE: { /* AIL_stop_sequence(seq) */
            int id = (int)arg_u32(c, 0) - 1;
            if (id >= 0 && id < MAX_MIDI_SEQS) {
                lock_audio();
                g_seqs[id].paused = true;
                kill_seq_voices(id);
                unlock_audio();
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_RESUME_SEQUENCE: { /* AIL_resume_sequence(seq) */
            int id = (int)arg_u32(c, 0) - 1;
            if (id >= 0 && id < MAX_MIDI_SEQS) {
                lock_audio();
                g_seqs[id].paused = false;
                unlock_audio();
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_END_SEQUENCE: { /* AIL_end_sequence(seq) */
            int id = (int)arg_u32(c, 0) - 1;
            if (id >= 0 && id < MAX_MIDI_SEQS) {
                lock_audio();
                g_seqs[id].playing = false;
                kill_seq_voices(id);
                unlock_audio();
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_SET_SEQUENCE_VOLUME: { /* AIL_set_sequence_volume(seq, vol, ms) */
            int id = (int)arg_u32(c, 0) - 1;
            int vol = (int)arg_u32(c, 1);
            if (id >= 0 && id < MAX_MIDI_SEQS) {
                if (vol < 0) vol = 0; else if (vol > 127) vol = 127;
                g_seqs[id].volume = vol;
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_SET_SEQUENCE_LOOP_COUNT: { /* AIL_set_sequence_loop_count(seq, loops) */
            int id = (int)arg_u32(c, 0) - 1;
            int loops = (int)arg_u32(c, 1);
            if (id >= 0 && id < MAX_MIDI_SEQS) g_seqs[id].loop_cnt = loops;
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_SEQUENCE_STATUS: { /* AIL_sequence_status(seq) */
            int id = (int)arg_u32(c, 0) - 1;
            uint32_t st = AIL_SEQ_DONE;
            if (id >= 0 && id < MAX_MIDI_SEQS && g_seqs[id].playing) st = AIL_SEQ_PLAYING;
            c->r[REG_EAX] = st;
            c->eip = pop32(c);
            return true;
        }

        /* ---- Digital PCM Sample API ---- */
        case HOOK_AIL_ALLOCATE_SAMPLE_HANDLE: {
            uint32_t h = 0;
            lock_audio();
            for (int i = 0; i < MAX_DIG_SAMPLES; i++) {
                if (!g_samples[i].allocated) {
                    memset(&g_samples[i], 0, sizeof(DigSample));
                    g_samples[i].allocated = true;
                    g_samples[i].rate = 11000;
                    g_samples[i].step = 11000.0 / (double)AUDIO_RATE;
                    g_samples[i].volume = 127;
                    g_samples[i].pan = 64;
                    g_samples[i].loop_cnt = 1;
                    h = (uint32_t)(i + 1);
                    break;
                }
            }
            unlock_audio();
            c->r[REG_EAX] = h;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_RELEASE_SAMPLE_HANDLE: { /* AIL_release_sample_handle(smp) */
            int id = (int)arg_u32(c, 0) - 1;
            if (id >= 0 && id < MAX_DIG_SAMPLES) {
                lock_audio();
                free(g_samples[id].pcm);
                memset(&g_samples[id], 0, sizeof(DigSample));
                unlock_audio();
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_INIT_SAMPLE: { /* AIL_init_sample(smp) */
            int id = (int)arg_u32(c, 0) - 1;
            if (id >= 0 && id < MAX_DIG_SAMPLES) {
                lock_audio();
                g_samples[id].playing = false;
                g_samples[id].pos = 0.0;
                g_samples[id].rate = 11000;
                g_samples[id].step = 11000.0 / (double)AUDIO_RATE;
                g_samples[id].volume = 127;
                g_samples[id].pan = 64;
                g_samples[id].loop_cnt = 1;
                unlock_audio();
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_SET_SAMPLE_ADDRESS: { /* AIL_set_sample_address(smp, ptr, len) */
            int id = (int)arg_u32(c, 0) - 1;
            uint32_t ptr = arg_u32(c, 1);
            uint32_t len = arg_u32(c, 2);
            if (id >= 0 && id < MAX_DIG_SAMPLES && ptr > 0 && len > 0 && ptr + len <= c->mem_size) {
                uint8_t *copy = (uint8_t *)malloc(len);
                if (copy) {
                    memcpy(copy, c->mem + ptr, len);
                    lock_audio();
                    free(g_samples[id].pcm);
                    g_samples[id].pcm = copy;
                    g_samples[id].len = len;
                    g_samples[id].pos = 0.0;
                    unlock_audio();
                }
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_SET_SAMPLE_PLAYBACK_RATE: { /* AIL_set_sample_playback_rate(smp, hz) */
            int id = (int)arg_u32(c, 0) - 1;
            int hz = (int)arg_u32(c, 1);
            if (id >= 0 && id < MAX_DIG_SAMPLES && hz > 100 && hz <= 48000) {
                g_samples[id].rate = hz;
                g_samples[id].step = (double)hz / (double)AUDIO_RATE;
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_SET_SAMPLE_VOLUME: { /* AIL_set_sample_volume(smp, vol) */
            int id = (int)arg_u32(c, 0) - 1;
            int vol = (int)arg_u32(c, 1);
            if (id >= 0 && id < MAX_DIG_SAMPLES) {
                if (vol < 0) vol = 0; else if (vol > 127) vol = 127;
                g_samples[id].volume = vol;
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_SET_SAMPLE_PAN: { /* AIL_set_sample_pan(smp, pan) */
            int id = (int)arg_u32(c, 0) - 1;
            int pan = (int)arg_u32(c, 1);
            if (id >= 0 && id < MAX_DIG_SAMPLES) {
                if (pan < 0) pan = 0; else if (pan > 127) pan = 127;
                g_samples[id].pan = pan;
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_SET_SAMPLE_LOOP_COUNT: { /* AIL_set_sample_loop_count(smp, loops) */
            int id = (int)arg_u32(c, 0) - 1;
            int loops = (int)arg_u32(c, 1);
            if (id >= 0 && id < MAX_DIG_SAMPLES) g_samples[id].loop_cnt = loops;
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_START_SAMPLE: { /* AIL_start_sample(smp) */
            int id = (int)arg_u32(c, 0) - 1;
            if (id >= 0 && id < MAX_DIG_SAMPLES) {
                lock_audio();
                g_samples[id].pos = 0.0;
                g_samples[id].playing = (g_samples[id].pcm != NULL);
                unlock_audio();
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_END_SAMPLE: { /* AIL_end_sample(smp) */
            int id = (int)arg_u32(c, 0) - 1;
            if (id >= 0 && id < MAX_DIG_SAMPLES) {
                lock_audio();
                g_samples[id].playing = false;
                unlock_audio();
            }
            c->r[REG_EAX] = 0;
            c->eip = pop32(c);
            return true;
        }
        case HOOK_AIL_SAMPLE_STATUS: { /* AIL_sample_status(smp) */
            int id = (int)arg_u32(c, 0) - 1;
            uint32_t st = AIL_SMP_DONE;
            if (id >= 0 && id < MAX_DIG_SAMPLES && g_samples[id].playing) st = AIL_SMP_PLAYING;
            c->r[REG_EAX] = st;
            c->eip = pop32(c);
            return true;
        }
        default:
            return false;
    }
}
