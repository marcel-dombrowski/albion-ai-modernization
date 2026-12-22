#include "albion_addrs.h"
#include "tts_engine.h"
#include "audio_sdl.h"
#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- Kokoro-82M English Voice Catalog (28 distinct voices) ---- */
static const char *kVoices[] = {
    /* Male US */
    "am_michael", "am_adam", "am_onyx", "am_fenrir", "am_liam",
    "am_eric", "am_echo", "am_puck", "am_santa",
    /* Male UK */
    "bm_george", "bm_lewis", "bm_daniel", "bm_fable",
    /* Female US */
    "af_heart", "af_bella", "af_sarah", "af_nova", "af_sky",
    "af_jessica", "af_nicole", "af_alloy", "af_aoede", "af_kore", "af_river",
    /* Female UK */
    "bf_emma", "bf_isabella", "bf_alice", "bf_lily",
};
#define NUM_VOICES ((int)(sizeof(kVoices) / sizeof(kVoices[0])))

static const char *kMalePool[] = {
    "am_liam", "am_eric", "am_echo", "am_adam", "am_puck",
    "bm_daniel", "bm_fable", "bm_lewis", "am_michael", "am_onyx"
};
#define NUM_MALE_POOL ((int)(sizeof(kMalePool) / sizeof(kMalePool[0])))

static const char *kFemalePool[] = {
    "af_sarah", "af_nova", "af_jessica", "af_sky", "af_aoede",
    "bf_alice", "bf_lily", "af_kore", "af_nicole", "bf_emma"
};
#define NUM_FEMALE_POOL ((int)(sizeof(kFemalePool) / sizeof(kFemalePool[0])))

static const float kSpeedTable[4] = { 0.90f, 1.00f, 1.15f, 1.30f };

/* ---- Albion Character Metadata loaded from PRTCHAR0 / NPCCHAR0..2 ---- */
typedef struct CharMeta {
    char name[32];
    int  sex;  /* 0 = male, 1 = female */
    int  race; /* 0 = Terran, 1 = Iskai, 2 = Celt, 3 = Kenget, 4 = Dji-Cantos, 5 = Mahino */
} CharMeta;

#define MAX_PRT_CHARS 64
#define MAX_NPC_CHARS 320
static CharMeta g_prt_chars[MAX_PRT_CHARS];
static CharMeta g_npc_chars[MAX_NPC_CHARS];

/* ---- User Voice Map (~/.config/albion-linux/voices.ini) ---- */
typedef struct VoiceMapEntry {
    char  name[48];
    char  voice[32];
    float speed;
} VoiceMapEntry;

#define MAX_VOICE_ENTRIES 256
static VoiceMapEntry g_voice_map[MAX_VOICE_ENTRIES];
static int           g_voice_map_count = 0;

/* ---- Runtime State & Worker Process ---- */
static bool     g_tts_enabled = true;
static bool     g_tts_narrator = true;
static int      g_tts_speed_mode = 1; /* 1.0x */
static bool     g_tts_headless = false;
static bool     g_tts_available = false;

static pid_t    g_worker_pid = -1;
static int      g_to_worker_fd = -1;
static int      g_from_worker_fd = -1;
static pthread_t g_reader_thread;
static bool      g_reader_started = false;
static bool     g_reader_running = false;
static pthread_mutex_t g_tts_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile uint32_t g_current_req_id = 0;

/* Speaker tracking across Albion hooks */
static char     g_pending_speaker[48] = {0};
static int      g_pending_sex = -1;
static int      g_pending_race = 0;
static char     g_last_speaker[48] = "Narrator";
static uint32_t g_stop_ret_ip = 0;
static char     g_last_spoken_text[256] = {0};

/* ---- Config Path Helper ---- */
static void get_voices_path(char *out, size_t sz) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) {
        snprintf(out, sz, "%s/albion-linux", xdg);
    } else if (home && home[0]) {
        char base[512];
        snprintf(base, sizeof(base), "%s/.config", home);
        mkdir(base, 0755);
        snprintf(out, sz, "%s/.config/albion-linux", home);
    } else {
        snprintf(out, sz, "voices.ini");
        return;
    }
    mkdir(out, 0755);
    size_t l = strlen(out);
    snprintf(out + l, sz - l, "/voices.ini");
}

static int find_voice_entry(const char *name) {
    for (int i = 0; i < g_voice_map_count; i++) {
        if (strcasecmp(g_voice_map[i].name, name) == 0) return i;
    }
    return -1;
}

static void set_voice_entry(const char *name, const char *voice, float speed) {
    int idx = find_voice_entry(name);
    if (idx < 0) {
        if (g_voice_map_count >= MAX_VOICE_ENTRIES) return;
        idx = g_voice_map_count++;
        snprintf(g_voice_map[idx].name, sizeof(g_voice_map[idx].name), "%s", name);
    }
    snprintf(g_voice_map[idx].voice, sizeof(g_voice_map[idx].voice), "%s", voice);
    g_voice_map[idx].speed = (speed > 0.5f && speed < 2.0f) ? speed : 1.0f;
}

static void save_voices_ini(void) {
    char path[600];
    get_voices_path(path, sizeof(path));
    FILE *fp = fopen(path, "w");
    if (!fp) return;
    fprintf(fp, "# Albion Linux Port - Per-Character Kokoro-82M Voice Configuration\n");
    fprintf(fp, "# Format: CharacterName = voice_id[, speed]\n");
    fprintf(fp, "# Male US:   am_michael, am_adam, am_onyx, am_fenrir, am_liam, am_eric, am_echo, am_puck, am_santa\n");
    fprintf(fp, "# Male UK:   bm_george, bm_lewis, bm_daniel, bm_fable\n");
    fprintf(fp, "# Female US: af_heart, af_bella, af_sarah, af_nova, af_sky, af_jessica, af_nicole, af_alloy, af_aoede, af_kore, af_river\n");
    fprintf(fp, "# Female UK: bf_emma, bf_isabella, bf_alice, bf_lily\n\n");
    for (int i = 0; i < g_voice_map_count; i++) {
        fprintf(fp, "%s = %s, %.2f\n", g_voice_map[i].name, g_voice_map[i].voice, g_voice_map[i].speed);
    }
    fclose(fp);
}

static void init_default_voices(void) {
    set_voice_entry("Narrator",       "bm_george",   1.00f);
    set_voice_entry("Tom",            "am_michael",  1.00f);
    set_voice_entry("Rainer",         "bm_lewis",    0.98f);
    set_voice_entry("Christine",      "af_heart",    1.00f);
    set_voice_entry("Drirr",          "am_onyx",     0.95f);
    set_voice_entry("Sira",           "af_bella",    1.02f);
    set_voice_entry("Mellthas",       "bm_daniel",   0.96f);
    set_voice_entry("Harriet",        "bf_emma",     1.00f);
    set_voice_entry("Joe",            "am_adam",     1.00f);
    set_voice_entry("Joe Bernard",    "am_adam",     1.00f);
    set_voice_entry("Khunag",         "am_fenrir",   0.94f);
    set_voice_entry("Siobhan",        "bf_isabella", 1.00f);
    set_voice_entry("Colonel Priver", "am_eric",     0.96f);
    set_voice_entry("DefaultMale",    "am_liam",     1.00f);
    set_voice_entry("DefaultFemale",  "af_sarah",    1.00f);
}

static void load_voices_ini(void) {
    g_voice_map_count = 0;
    init_default_voices();

    char path[600];
    get_voices_path(path, sizeof(path));
    FILE *fp = fopen(path, "r");
    if (!fp) {
        save_voices_ini();
        return;
    }
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '\0' || *p == '#' || *p == ';') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = p;
        char *kend = eq;
        while (kend > key && isspace((unsigned char)kend[-1])) *--kend = '\0';
        char *val = eq + 1;
        while (*val && isspace((unsigned char)*val)) val++;
        char *vend = val + strlen(val);
        while (vend > val && isspace((unsigned char)vend[-1])) *--vend = '\0';

        float spd = 1.0f;
        char *comma = strchr(val, ',');
        if (comma) {
            *comma = '\0';
            spd = (float)atof(comma + 1);
            char *ce = comma;
            while (ce > val && isspace((unsigned char)ce[-1])) *--ce = '\0';
        }
        if (key[0] && val[0]) {
            set_voice_entry(key, val, spd);
        }
    }
    fclose(fp);
    fprintf(stderr, "[TTS] Loaded %d character voice mappings from %s\n", g_voice_map_count, path);
}

/* ---- Load Albion Character Names & Sex from XLDLIBS/INITIAL/{PRT,NPC}CHAR*.XLD ---- */
static void load_xld_chars(const char *path, CharMeta *table, int base_idx, int max_entries) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (fsz < 12) { fclose(fp); return; }
    uint8_t *buf = (uint8_t *)malloc((size_t)fsz);
    if (!buf) { fclose(fp); return; }
    if (fread(buf, 1, (size_t)fsz, fp) != (size_t)fsz) { free(buf); fclose(fp); return; }
    fclose(fp);

    uint16_t n = (uint16_t)(buf[6] | (buf[7] << 8));
    size_t off = 8 + 4u * n;
    for (uint16_t i = 0; i < n; i++) {
        uint32_t clen = (uint32_t)buf[8 + i * 4]
                      | ((uint32_t)buf[8 + i * 4 + 1] << 8)
                      | ((uint32_t)buf[8 + i * 4 + 2] << 16)
                      | ((uint32_t)buf[8 + i * 4 + 3] << 24);
        int id = base_idx + i + 1;
        if (clen >= 0x124 && off + clen <= (size_t)fsz && id < max_entries) {
            const uint8_t *c = buf + off;
            table[id].sex  = c[1];
            table[id].race = c[2];
            /* Albion CHAR_DATA stores character name at offset 0x112 (16 bytes) */
            char raw[17];
            memcpy(raw, c + 0x112, 16);
            raw[16] = '\0';
            /* Trim trailing spaces */
            int len = (int)strlen(raw);
            while (len > 0 && isspace((unsigned char)raw[len - 1])) raw[--len] = '\0';
            if (len > 0) snprintf(table[id].name, sizeof(table[id].name), "%s", raw);
        }
        off += clen;
    }
    free(buf);
}

/* ---- Worker Reader Thread ---- */
static bool read_exact(int fd, void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, p + got, n - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (r == 0) return false;
        got += (size_t)r;
    }
    return true;
}

static void *tts_reader_main(void *arg) {
    (void)arg;
    int16_t *pcm_buf = NULL;
    uint32_t pcm_cap = 0;

    while (g_reader_running) {
        uint32_t hdr[2];
        if (!read_exact(g_from_worker_fd, hdr, sizeof(hdr))) break;
        uint32_t req_id = hdr[0];
        uint32_t nsamp  = hdr[1];
        if (nsamp == 0) continue;
        if (nsamp > 24000u * 30u) break; /* sanity guard */

        if (nsamp > pcm_cap) {
            int16_t *nb = (int16_t *)realloc(pcm_buf, nsamp * sizeof(int16_t));
            if (!nb) break;
            pcm_buf = nb;
            pcm_cap = nsamp;
        }
        if (!read_exact(g_from_worker_fd, pcm_buf, nsamp * sizeof(int16_t))) break;

        /* Only play if this utterance is still current (discard stale packets on fast click-through) */
        if (req_id == g_current_req_id && g_tts_enabled) {
            audio_tts_push_pcm(pcm_buf, nsamp, 24000);
        }
    }
    free(pcm_buf);
    return NULL;
}

/* ---- Resolve TTS venv & worker relative to executable path ---- */
static bool find_tts_paths(char *py_path, size_t py_sz, char *worker_path, size_t w_sz) {
    char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0) return false;
    exe[n] = '\0';
    /* exe is .../linux-port/build/albion-linux -> strip /build/albion-linux */
    char *slash = strrchr(exe, '/');
    if (slash) *slash = '\0';
    slash = strrchr(exe, '/');
    if (slash && strcmp(slash, "/build") == 0) *slash = '\0';

    snprintf(py_path, py_sz, "%s/tts/.venv/bin/python", exe);
    snprintf(worker_path, w_sz, "%s/tts/tts_worker.py", exe);
    return (access(py_path, X_OK) == 0 && access(worker_path, R_OK) == 0);
}

void tts_init(const char *data_dir, bool headless) {
    g_tts_headless = headless;
    memset(g_prt_chars, 0, sizeof(g_prt_chars));
    memset(g_npc_chars, 0, sizeof(g_npc_chars));

    if (data_dir && data_dir[0]) {
        char p[640];
        snprintf(p, sizeof(p), "%s/XLDLIBS/INITIAL/PRTCHAR0.XLD", data_dir);
        load_xld_chars(p, g_prt_chars, 0, MAX_PRT_CHARS);
        snprintf(p, sizeof(p), "%s/XLDLIBS/INITIAL/NPCCHAR0.XLD", data_dir);
        load_xld_chars(p, g_npc_chars, 0, MAX_NPC_CHARS);
        snprintf(p, sizeof(p), "%s/XLDLIBS/INITIAL/NPCCHAR1.XLD", data_dir);
        load_xld_chars(p, g_npc_chars, 100, MAX_NPC_CHARS);
        snprintf(p, sizeof(p), "%s/XLDLIBS/INITIAL/NPCCHAR2.XLD", data_dir);
        load_xld_chars(p, g_npc_chars, 200, MAX_NPC_CHARS);
    }

    load_voices_ini();
    if (headless) return;

    char py_path[640], worker_path[640];
    if (!find_tts_paths(py_path, sizeof(py_path), worker_path, sizeof(worker_path))) {
        fprintf(stderr, "[TTS] Kokoro TTS worker not found (voice narration disabled)\n");
        return;
    }

    /* A worker that died must cost us the voices, not the whole game */
    signal(SIGPIPE, SIG_IGN);

    int p_in[2], p_out[2];
    if (pipe(p_in) != 0 || pipe(p_out) != 0) return;

    pid_t pid = fork();
    if (pid == 0) {
        dup2(p_in[0], STDIN_FILENO);
        dup2(p_out[1], STDOUT_FILENO);
        close(p_in[0]); close(p_in[1]);
        close(p_out[0]); close(p_out[1]);
        signal(SIGPIPE, SIG_DFL);
        execl(py_path, py_path, "-u", worker_path, (char *)NULL);
        _exit(127);
    }
    close(p_in[0]);
    close(p_out[1]);
    if (pid < 0) {
        close(p_in[1]);
        close(p_out[0]);
        return;
    }

    g_worker_pid = pid;
    g_to_worker_fd = p_in[1];
    g_from_worker_fd = p_out[0];
    g_reader_running = true;
    g_tts_available = true;
    g_reader_started = (pthread_create(&g_reader_thread, NULL, tts_reader_main, NULL) == 0);
    fprintf(stderr, "[TTS] Started Kokoro-82M neural TTS worker (pid=%d)\n", (int)pid);
}

void tts_shutdown(void) {
    g_tts_available = false;
    g_reader_running = false;
    audio_tts_stop();
    if (g_to_worker_fd >= 0) {
        close(g_to_worker_fd);
        g_to_worker_fd = -1;
    }
    if (g_worker_pid > 0) {
        kill(g_worker_pid, SIGTERM);
        int st = 0;
        waitpid(g_worker_pid, &st, 0);
        g_worker_pid = -1;
    }
    if (g_reader_started) {
        /* The dead worker closed its end of the pipe, so the reader sees end of file */
        pthread_join(g_reader_thread, NULL);
        g_reader_started = false;
    }
    if (g_from_worker_fd >= 0) {
        close(g_from_worker_fd);
        g_from_worker_fd = -1;
    }
}

void tts_set_enabled(bool en) {
    g_tts_enabled = en;
    if (!en) tts_stop();
}
bool tts_is_enabled(void) { return g_tts_enabled; }
void tts_set_narrator(bool en) { g_tts_narrator = en; }
bool tts_is_narrator_enabled(void) { return g_tts_narrator; }
void tts_set_speed_mode(int mode) { g_tts_speed_mode = (mode >= 0 && mode < 4) ? mode : 1; }
int  tts_get_speed_mode(void) { return g_tts_speed_mode; }
bool tts_is_available(void) { return g_tts_available; }

void tts_stop(void) {
    g_current_req_id++;
    audio_tts_stop();
}

/* ---- Lookup or Auto-Assign Voice for Any Character (gender + race aware) ---- */
static void resolve_voice(const char *speaker, int sex, int race, const char **out_voice, float *out_speed) {
    const char *name = (speaker && speaker[0]) ? speaker : "Narrator";
    int idx = find_voice_entry(name);
    if (idx >= 0) {
        *out_voice = g_voice_map[idx].voice;
        *out_speed = g_voice_map[idx].speed;
        return;
    }
    /* Deterministic hash by character name, grouped by gender and race/accent */
    uint32_t h = 2166136261u;
    for (const char *s = name; *s; s++) {
        h ^= (uint8_t)tolower((unsigned char)*s);
        h *= 16777619u;
    }
    static const char *kUkMale[]   = { "bm_daniel", "bm_lewis", "bm_fable", "bm_george" };
    static const char *kUkFemale[] = { "bf_emma", "bf_isabella", "bf_alice", "bf_lily" };
    static const char *kUsMale[]   = { "am_liam", "am_eric", "am_echo", "am_adam", "am_puck", "am_michael" };
    static const char *kUsFemale[] = { "af_sarah", "af_nova", "af_jessica", "af_sky", "af_alloy", "af_nicole" };
    static const char *kAlienMale[]   = { "am_onyx", "am_fenrir", "am_puck", "bm_fable", "am_echo" };
    static const char *kAlienFemale[] = { "af_bella", "af_aoede", "af_kore", "af_river", "af_sky" };

    const char *picked;
    if (race == 2 || race == 4 || race == 5) {
        /* Celts / Druids / Mahino -> British voices */
        picked = (sex == 1) ? kUkFemale[h % 4u] : kUkMale[h % 4u];
    } else if (race == 1 || race == 3) {
        /* Iskai / Kenget -> distinctive textured/melodic voices */
        picked = (sex == 1) ? kAlienFemale[h % 5u] : kAlienMale[h % 5u];
    } else {
        /* Terrans & other NPCs -> American voices */
        picked = (sex == 1) ? kUsFemale[h % 6u] : kUsMale[h % 6u];
    }
    set_voice_entry(name, picked, 1.00f);
    save_voices_ini();
    *out_voice = picked;
    *out_speed = 1.00f;
}

const char *tts_get_last_speaker(void) {
    return g_last_speaker[0] ? g_last_speaker : "Narrator";
}

const char *tts_get_voice_for(const char *speaker) {
    const char *v = "bm_george";
    float spd = 1.0f;
    resolve_voice(speaker, 0, 0, &v, &spd);
    return v;
}

const char *tts_cycle_voice_for(const char *speaker, int delta, bool preview) {
    const char *name = (speaker && speaker[0]) ? speaker : "Narrator";
    const char *cur = tts_get_voice_for(name);
    int cur_i = 0;
    for (int i = 0; i < NUM_VOICES; i++) {
        if (strcmp(kVoices[i], cur) == 0) { cur_i = i; break; }
    }
    int next_i = (cur_i + delta) % NUM_VOICES;
    if (next_i < 0) next_i += NUM_VOICES;
    set_voice_entry(name, kVoices[next_i], 1.00f);
    save_voices_ini();

    if (preview && g_tts_available) {
        char sample[128];
        snprintf(sample, sizeof(sample), "Hello, this is %s speaking.", name);
        bool prev_en = g_tts_enabled;
        g_tts_enabled = true;
        tts_speak(name, -1, sample);
        g_tts_enabled = prev_en;
    }
    return kVoices[next_i];
}

/* ---- Clean Albion Text Formatting Codes ({INK 001}, {LEAD}, {NWLN}, ^, ~, etc.) ---- */
static void sanitize_albion_text(const char *in, const char *lead_name, const char *self_name,
                                 int self_sex, char *out, size_t out_sz) {
    size_t o = 0;
    bool prev_space = true;
    for (size_t i = 0; in[i] && o + 16 < out_sz; i++) {
        unsigned char ch = (unsigned char)in[i];
        if (ch == '{') {
            /* Parse Albion {CMD ...} control tag */
            const char *end = strchr(in + i, '}');
            if (end) {
                char tag[16];
                size_t tlen = (size_t)(end - (in + i + 1));
                if (tlen >= sizeof(tag)) tlen = sizeof(tag) - 1;
                memcpy(tag, in + i + 1, tlen);
                tag[tlen] = '\0';

                const char *repl = NULL;
                if (strncasecmp(tag, "LEAD", 4) == 0)      repl = (lead_name && lead_name[0]) ? lead_name : "Tom";
                else if (strncasecmp(tag, "SELF", 4) == 0) repl = (self_name && self_name[0]) ? self_name : "Tom";
                else if (strncasecmp(tag, "HE", 2) == 0)   repl = (self_sex == 1) ? "she" : "he";
                else if (strncasecmp(tag, "HIS", 3) == 0)  repl = (self_sex == 1) ? "her" : "his";
                else if (strncasecmp(tag, "HIM", 3) == 0)  repl = (self_sex == 1) ? "her" : "him";
                else if (strncasecmp(tag, "NWLN", 4) == 0) repl = " ";
                else if (strncasecmp(tag, "BLOK", 4) == 0) repl = " ";

                if (repl) {
                    size_t rl = strlen(repl);
                    if (o + rl + 2 < out_sz) {
                        memcpy(out + o, repl, rl);
                        o += rl;
                        prev_space = (rl > 0 && repl[rl - 1] == ' ');
                    }
                }
                i = (size_t)(end - in);
                continue;
            }
        }
        if (ch == '^' || ch == '\r' || ch == '\n' || ch == '\t') {
            if (!prev_space && o + 1 < out_sz) { out[o++] = ' '; prev_space = true; }
            continue;
        }
        if (ch == '~' || ch == '\\' || ch < 0x20) continue;
        if (ch == ' ') {
            if (!prev_space && o + 1 < out_sz) { out[o++] = ' '; prev_space = true; }
            continue;
        }
        /* Keep printable ASCII; drop high CP437 box chars */
        if (ch >= 0x20 && ch < 0x7F) {
            out[o++] = (char)ch;
            prev_space = false;
        }
    }
    while (o > 0 && out[o - 1] == ' ') o--;
    out[o] = '\0';
}

static void json_escape(const char *in, char *out, size_t out_sz) {
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 4 < out_sz; i++) {
        char c = in[i];
        if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = c; }
        else if ((unsigned char)c >= 0x20) { out[o++] = c; }
    }
    out[o] = '\0';
}

void tts_speak(const char *speaker, int sex, const char *raw_text) {
    if (!g_tts_enabled || !g_tts_available || g_to_worker_fd < 0 || !raw_text) return;

    const char *spk = (speaker && speaker[0]) ? speaker : "Narrator";
    if (strcasecmp(spk, "Narrator") == 0 && !g_tts_narrator) return;

    char clean[1536];
    sanitize_albion_text(raw_text, "Tom", spk, sex, clean, sizeof(clean));

    /* Skip empty or single-character/number UI strings */
    int alpha_cnt = 0;
    for (const char *p = clean; *p; p++) {
        if (isalpha((unsigned char)*p)) alpha_cnt++;
    }
    if (alpha_cnt < 2) return;

    /* Avoid duplicate back-to-back triggers of the exact same line */
    if (strncmp(clean, g_last_spoken_text, sizeof(g_last_spoken_text) - 1) == 0 && audio_tts_is_speaking()) {
        return;
    }
    snprintf(g_last_spoken_text, sizeof(g_last_spoken_text), "%s", clean);
    snprintf(g_last_speaker, sizeof(g_last_speaker), "%s", spk);

    const char *voice = "bm_george";
    float char_spd = 1.0f;
    resolve_voice(spk, sex, g_pending_race, &voice, &char_spd);
    float speed = char_spd * kSpeedTable[g_tts_speed_mode];

    char esc[2048];
    json_escape(clean, esc, sizeof(esc));

    pthread_mutex_lock(&g_tts_lock);
    uint32_t req_id = ++g_current_req_id;
    audio_tts_stop();

    char msg[2304];
    int n = snprintf(msg, sizeof(msg),
                     "{\"id\":%u,\"voice\":\"%s\",\"speed\":%.2f,\"text\":\"%s\"}\n",
                     req_id, voice, speed, esc);
    if (n > 0) {
        if (write(g_to_worker_fd, msg, (size_t)n) < 0 && errno == EPIPE) {
            fprintf(stderr, "[TTS] Worker has stopped, speech is off until the next start\n");
            g_tts_available = false;
        }
    }
    pthread_mutex_unlock(&g_tts_lock);

    fprintf(stderr, "[TTS] [%s -> %s] %s\n", spk, voice, clean);
}

/* ---- Read null-terminated guest string safely ---- */
static void read_guest_str(CPU *c, uint32_t addr, char *out, size_t max_len) {
    out[0] = '\0';
    if (addr < 0x1000u || addr + 2u >= c->mem_size) return;
    size_t i = 0;
    while (i + 1 < max_len && addr + i < c->mem_size) {
        uint8_t ch = c->mem[addr + i];
        if (ch == 0) break;
        out[i++] = (char)ch;
    }
    out[i] = '\0';
}

static void set_pending_from_prt(uint16_t char_id) {
    if (char_id > 0 && char_id < MAX_PRT_CHARS && g_prt_chars[char_id].name[0]) {
        snprintf(g_pending_speaker, sizeof(g_pending_speaker), "%s", g_prt_chars[char_id].name);
        g_pending_sex  = g_prt_chars[char_id].sex;
        g_pending_race = g_prt_chars[char_id].race;
    } else {
        snprintf(g_pending_speaker, sizeof(g_pending_speaker), "Party_%u", char_id);
        g_pending_sex = 0;
        g_pending_race = 0;
    }
}

static void set_pending_from_npc(uint16_t npc_id) {
    if (npc_id > 0 && npc_id < MAX_NPC_CHARS && g_npc_chars[npc_id].name[0]) {
        snprintf(g_pending_speaker, sizeof(g_pending_speaker), "%s", g_npc_chars[npc_id].name);
        g_pending_sex  = g_npc_chars[npc_id].sex;
        g_pending_race = g_npc_chars[npc_id].race;
    } else {
        snprintf(g_pending_speaker, sizeof(g_pending_speaker), "NPC_%u", npc_id);
        g_pending_sex = 0;
        g_pending_race = 0;
    }
}

static void capture_npc_from_char_ptr(CPU *c, uint32_t ptr, uint16_t fallback_npc_id) {
    if (ptr >= 0x1000u && ptr + 0x124u < c->mem_size) {
        char name[17];
        memcpy(name, c->mem + ptr + 0x112u, 16);
        name[16] = '\0';
        int len = (int)strlen(name);
        while (len > 0 && isspace((unsigned char)name[len - 1])) name[--len] = '\0';
        if (len > 0) {
            snprintf(g_pending_speaker, sizeof(g_pending_speaker), "%s", name);
            g_pending_sex  = c->mem[ptr + 1u];
            g_pending_race = c->mem[ptr + 2u];
            return;
        }
    }
    set_pending_from_npc(fallback_npc_id);
}

/* ---- Albion Runtime Hooks ---- */
void tts_on_ip(CPU *c, uint32_t ip) {
    /* Stop speech immediately when the player dismisses the current dialog/text box */
    if (g_stop_ret_ip != 0 && ip == g_stop_ret_ip) {
        g_stop_ret_ip = 0;
        g_last_spoken_text[0] = '\0';
        tts_stop();
        return;
    }

    switch (ip) {
        case HOOK_EVENT_TEXT_PARTY: {
            /* events.c Text_event: Party member speaking ([ebp-8] = char_id) */
            uint16_t char_id = mem_r16(c, c->r[REG_EBP] - 8u);
            set_pending_from_prt(char_id);
            break;
        }
        case HOOK_SCRIPT_TEXT_PARTY: {
            /* script.c party_member_text: Cutscene party member speaking ([ebp-16] = char_id) */
            uint16_t char_id = mem_r16(c, c->r[REG_EBP] - 16u);
            set_pending_from_prt(char_id);
            break;
        }
        case HOOK_EVENT_TEXT_NPC: {
            /* events.c Text_event: NPC speaking (EAX = CHAR_DATA*) */
            capture_npc_from_char_ptr(c, c->r[REG_EAX], mem_r16(c, c->r[REG_EBP] - 8u));
            break;
        }
        case HOOK_SCRIPT_TEXT_NPC: {
            /* script.c npc_text: Cutscene NPC speaking (EAX = CHAR_DATA*) */
            capture_npc_from_char_ptr(c, c->r[REG_EAX], mem_r16(c, c->r[REG_EBP] - 12u));
            break;
        }
        case HOOK_EVENT_TEXT_ACTIVE:
        case HOOK_SCRIPT_TEXT_ACTIVE: {
            /* events.c / script.c: Active party member speaking */
            uint16_t slot = mem_r16(c, G_ACTIVE_MEMBER);
            if (slot >= 1 && slot <= 6) {
                uint16_t char_id = mem_r16(c, G_PARTY_MEMBERS + (uint32_t)(slot - 1) * 2u);
                set_pending_from_prt(char_id);
            }
            break;
        }
        case HOOK_TEXT_WINDOW: {
            /* Do_text_window(EAX = Text_ptr): Narrator / un-portraited text */
            char raw[1536];
            read_guest_str(c, c->r[REG_EAX], raw, sizeof(raw));
            if (raw[0]) {
                g_stop_ret_ip = mem_r32(c, c->r[REG_ESP]);
                tts_speak("Narrator", 0, raw);
            }
            break;
        }
        case HOOK_TEXT_WINDOW_PORTRAIT: {
            /* Do_text_window_with_portrait(EAX = Text_ptr, ...): Character dialog box */
            char raw[1536];
            read_guest_str(c, c->r[REG_EAX], raw, sizeof(raw));
            if (raw[0]) {
                const char *spk = g_pending_speaker[0] ? g_pending_speaker : "Narrator";
                int sex = (g_pending_sex >= 0) ? g_pending_sex : 0;
                g_stop_ret_ip = mem_r32(c, c->r[REG_ESP]);
                tts_speak(spk, sex, raw);
            }
            g_pending_speaker[0] = '\0';
            g_pending_sex = -1;
            break;
        }
        case HOOK_DISPLAY_TEXT_AND_WAIT: {
            /* Display_text_and_wait(EAX=OPM, EDX=Text_ptr, EBX=Wait_flag) in dialogue.c */
            uint16_t in_dialogue = mem_r16(c, G_IN_DIALOGUE);
            uint16_t wait_flag   = (uint16_t)(c->r[REG_EBX] & 0xFFFFu);
            if (in_dialogue && wait_flag) {
                uint16_t char_type  = mem_r16(c, G_DIALOGUE_CHAR_TYPE); /* 0=party, 1=NPC */
                uint16_t char_index = mem_r16(c, G_DIALOGUE_CHAR_INDEX);
                if (char_type == 0) set_pending_from_prt(char_index);
                else                set_pending_from_npc(char_index);
                char raw[1536];
                read_guest_str(c, c->r[REG_EDX], raw, sizeof(raw));
                if (raw[0]) {
                    g_stop_ret_ip = mem_r32(c, c->r[REG_ESP]);
                    tts_speak(g_pending_speaker, g_pending_sex, raw);
                }
                g_pending_speaker[0] = '\0';
                g_pending_sex = -1;
            }
            break;
        }
        default:
            break;
    }
}
