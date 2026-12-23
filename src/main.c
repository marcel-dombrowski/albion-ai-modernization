#include "compare_3d.h"
#include "cpu.h"
#include "dos.h"
#include "modern_ui.h"
#include "audio_sdl.h"
#include "tts_engine.h"
#include "game_hooks.h"
#include "albion_image.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Play a Smacker video from game.gog. Needs the CD image, so call it before dos_shutdown. */
static void play_smk_from_iso(const char *iso_path, bool fullscreen, int win_w, int win_h) {
    const IsoFileEntry *e = iso_find(iso_path);
    if (!e || e->is_dir || e->size == 0) {
        fprintf(stderr, "[FMV] Could not find %s in game.gog\n", iso_path);
        return;
    }
    char tmp_smk[] = "/tmp/albion_fmv_XXXXXX";
    int fd = mkstemp(tmp_smk);
    FILE *fp = (fd >= 0) ? fdopen(fd, "wb") : NULL;
    if (!fp) {
        fprintf(stderr, "[FMV] Could not create a temporary file\n");
        if (fd >= 0) { close(fd); unlink(tmp_smk); }
        return;
    }
    uint8_t buf[65536];
    uint32_t off = 0;
    while (off < e->size) {
        size_t n = iso_read(e, off, buf, sizeof(buf));
        if (n == 0) break;
        fwrite(buf, 1, n, fp);
        off += (uint32_t)n;
    }
    fclose(fp);

    char cmd[512];
    if (fullscreen) {
        snprintf(cmd, sizeof(cmd),
                 "mpv --fs --no-osc --no-osd-bar --really-quiet '%s' 2>/dev/null || "
                 "ffplay -autoexit -fs -loglevel quiet '%s' 2>/dev/null",
                 tmp_smk, tmp_smk);
    } else {
        int w = win_w > 0 ? win_w : 960;
        int h = win_h > 0 ? win_h : 600;
        snprintf(cmd, sizeof(cmd),
                 "mpv --geometry=%dx%d --no-osc --no-osd-bar --really-quiet '%s' 2>/dev/null || "
                 "ffplay -autoexit -x %d -y %d -loglevel quiet '%s' 2>/dev/null",
                 w, h, tmp_smk, w, h, tmp_smk);
    }
    fprintf(stderr, "[FMV] Playing %s (%u bytes)...\n", iso_path, e->size);
    if (system(cmd) != 0) {
        fprintf(stderr, "[FMV] The video did not play to the end. Is mpv or ffplay installed?\n");
    }
    unlink(tmp_smk);
}

#ifndef ALBION_DEFAULT_DATA_DIR
#define ALBION_DEFAULT_DATA_DIR "."
#endif

static void print_usage(const char *prog) {
    printf("Albion Native Linux Port (Static LE-to-C Recompilation + SDL2)\n");
    printf("Usage: %s [options]\n", prog);
    printf("  --data-dir DIR       Path to Albion game directory (default: $ALBION_DATA_DIR or %s)\n", ALBION_DEFAULT_DATA_DIR);
    printf("  --width W            Window width in pixels (default: auto-detect desktop)\n");
    printf("  --height H           Window height in pixels (default: auto-detect desktop)\n");
    printf("  --fullscreen         Launch in borderless desktop fullscreen\n");
    printf("  --scale MODE         Scaling mode: aspect (default), integer, stretch\n");
    printf("  --filter MODE        Filter: sharp (default), crt, crt-flat, crt-shadow, nearest, linear\n");
    printf("  --widescreen         True 16:9 widescreen 480x240 (default: enabled)\n");
    printf("  --4x3                Classic 4:3 360x240 resolution\n");
    printf("  --3d-view MODE       3D field of view: wide (default), original\n");
    printf("  --comfort-3d         3D motion-sickness comfort mode (default: enabled)\n");
    printf("  --no-comfort-3d      Disable 3D motion-sickness comfort mode\n");
    printf("  --snap-turn          Enable 30-deg discrete 3D snap-turning (or toggle with F7)\n");
    printf("  --no-compass         Disable 3D heading compass HUD\n");
    printf("  --3d-test            Boot straight into Jirinaar 3D city (Map 110) to test 3D features\n");
    printf("  --map N              Boot straight into map N (optional --x X --y Y)\n");
    printf("  --nosound            Pass 'nosound' to Albion\n");
    printf("  --compare-3d <dir>   Compare the original's 3D pictures of the --map with ours (see tests/compare_3d.py)\n");
    printf("  --headless           Run without opening an SDL2 window (diagnostic mode)\n");
    printf("  --max-steps N        Stop after N dispatch iterations (diagnostic mode)\n");
    printf("  --max-polls N        Stop after N timer polls (diagnostic mode)\n");
    printf("  --save-test          Quicksave, quickload and quicksave again after the start (diagnostic mode)\n");
    printf("  --restarts N         Restart the game N times after it stops, as after a video (diagnostic mode)\n");
    printf("  --dump-frame FILE    Write the last frame to FILE as a PPM image (diagnostic mode)\n");
    printf("  --dump-code FILE     Write the game's code segments to FILE on exit (diagnostic mode)\n");
    printf("Hotkeys: F1 game speed, F2 filter/CRT, F3 speech, F4 mute, F5 quicksave, F9 quickload,\n");
    printf("         F6/Tab mouselook, F7 snap-turn, F8 3D comfort, F10 or ` original graphics,\n");
    printf("         F11 fullscreen, F12 options\n");
}

static bool cpu_init(CPU *c, uint64_t max_polls) {
    memset(c, 0, sizeof(*c));
    c->mem = (uint8_t *)calloc(1, GUEST_MEM_SIZE);
    if (!c->mem) {
        fprintf(stderr, "Failed to allocate %u bytes guest memory\n", GUEST_MEM_SIZE);
        return false;
    }
    c->mem_size = GUEST_MEM_SIZE;
    c->fpu_cw = 0x037F;
    c->eflags = 0x00000202u;
    c->running = true;
    c->poll_countdown = 16384u;
    c->max_polls = max_polls;

    /* Load relocated LE segments into guest linear memory */
    for (uint32_t i = 0; i < ALBION_OBJ_COUNT; i++) {
        const AlbionSeg *s = &g_albion_segs[i];
        if (s->base + s->vsize <= c->mem_size && s->data_len > 0) {
            memcpy(c->mem + s->base, s->data, s->data_len);
        }
    }
    c->eip = ALBION_ENTRY_EIP;
    c->r[REG_ESP] = ALBION_INIT_ESP;
    return true;
}

/* Run until the game exits (or max_steps dispatches, 0 = no limit) */
static void run_game(CPU *c, uint64_t max_steps) {
    uint64_t steps = 0;
    while (c->running) {
        if (hooks_on_ip(c)) continue;
        cpu_dispatch(c);
        steps++;
        if (max_steps > 0 && steps >= max_steps) {
            fprintf(stderr, "[DIAG] Reached max_steps=%llu at EIP=0x%08X\n",
                    (unsigned long long)steps, c->eip);
            break;
        }
    }
    fprintf(stderr, "[SHUTDOWN] steps=%llu fallbacks=%llu exit=%d final_eip=0x%08X\n",
            (unsigned long long)steps, (unsigned long long)c->fallback_count,
            c->exit_code, c->eip);
}

/* Used by tests/boot_test.py to find code the game patched while it ran */
static void dump_code(const CPU *c, const char *path) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return;
    fwrite(c->mem + CODE_MAP_BASE, 1, CODE_MAP_SIZE, fp);
    fclose(fp);
}

int main(int argc, char **argv) {
    atexit(cpu_report_interpreted); /* Also when the window is closed */
    const char *env_dir = getenv("ALBION_DATA_DIR");
    const char *data_dir = (env_dir && env_dir[0]) ? env_dir : ALBION_DEFAULT_DATA_DIR;
    char cmdline[128] = "";
    VideoConfig vcfg = {
        .win_w = 0,
        .win_h = 0,
        .fullscreen = false,
        .scale_mode = 0,
        .filter_mode = 3, /* GPU CRT Trinitron shader enabled by default */
        .vulkan_3d = true,
        .wide_3d = true,
        .bloom_2d = true,
        .minimap_2d = false,
        .pointers_2d = true,
        .widescreen = true,
        .comfort_3d = true,
        .snap_turn_3d = false,
        .mouselook_3d = true,
        .mouse_sens = 2, /* 1.0x default */
        .compass_3d = true,
        .game_speed = 0,
        .tts_enabled = true,
        .tts_narrator = true,
        .tts_speed = 1,
        .autosave_mins = 3,
        .headless = false,
        .max_frames = 0
    };
    uint64_t max_steps = 0;
    uint16_t start_map = 0, start_x = 45, start_y = 40;
    int      restarts = 0;
    bool     save_test = false, screen_test = false;
    const char *dump_code_path = NULL;

    /* Load persisted user preferences first; CLI flags override them */
    config_load(&vcfg);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) {
            data_dir = argv[++i];
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            vcfg.win_w = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            vcfg.win_h = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--fullscreen") == 0) {
            vcfg.fullscreen = true;
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (strcmp(m, "integer") == 0) vcfg.scale_mode = 1;
            else if (strcmp(m, "stretch") == 0) vcfg.scale_mode = 2;
            else vcfg.scale_mode = 0;
        } else if (strcmp(argv[i], "--filter") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (strcmp(m, "linear") == 0) vcfg.filter_mode = 1;
            else if (strcmp(m, "nearest") == 0) vcfg.filter_mode = 0;
            else if (strcmp(m, "crt") == 0) vcfg.filter_mode = 3;
            else if (strcmp(m, "crt-flat") == 0) vcfg.filter_mode = 4;
            else if (strcmp(m, "crt-shadow") == 0 || strcmp(m, "crt-soft") == 0) vcfg.filter_mode = 5;
            else vcfg.filter_mode = 2;
        } else if (strcmp(argv[i], "--widescreen") == 0) {
            vcfg.widescreen = true;
        } else if (strcmp(argv[i], "--4x3") == 0) {
            vcfg.widescreen = false;
        } else if (strcmp(argv[i], "--3d-view") == 0 && i + 1 < argc) {
            vcfg.wide_3d = strcmp(argv[++i], "original") != 0;
        } else if (strcmp(argv[i], "--comfort-3d") == 0) {
            vcfg.comfort_3d = true;
        } else if (strcmp(argv[i], "--no-comfort-3d") == 0) {
            vcfg.comfort_3d = false;
        } else if (strcmp(argv[i], "--snap-turn") == 0) {
            vcfg.snap_turn_3d = true;
        } else if (strcmp(argv[i], "--no-compass") == 0) {
            vcfg.compass_3d = false;
        } else if (strcmp(argv[i], "--3d-test") == 0) {
            start_map = 110; /* Jirinaar 3D City (90x70 outdoor 3D) */
            start_x = 45;
            start_y = 40;
        } else if (strcmp(argv[i], "--map") == 0 && i + 1 < argc) {
            start_map = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--x") == 0 && i + 1 < argc) {
            start_x = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--y") == 0 && i + 1 < argc) {
            start_y = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--nosound") == 0) {
            snprintf(cmdline, sizeof(cmdline), " nosound");
        } else if (strcmp(argv[i], "--compare-3d") == 0 && i + 1 < argc) {
            compare_3d_init(argv[++i]);
        } else if (strcmp(argv[i], "--headless") == 0) {
            vcfg.headless = true;
        } else if (strcmp(argv[i], "--max-steps") == 0 && i + 1 < argc) {
            max_steps = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--save-test") == 0) {
            save_test = true;
        } else if (strcmp(argv[i], "--screen-test") == 0) {
            screen_test = true;
        } else if (strcmp(argv[i], "--restarts") == 0 && i + 1 < argc) {
            restarts = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--dump-code") == 0 && i + 1 < argc) {
            dump_code_path = argv[++i];
        } else if (strcmp(argv[i], "--max-polls") == 0 && i + 1 < argc) {
            vcfg.max_frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--dump-frame") == 0 && i + 1 < argc) {
            vcfg.dump_frame_path = argv[++i];
        }
    }

    init_chunk_map();
    dos_set_headless(vcfg.headless);

    for (;;) {
        CPU cpu;
        if (!cpu_init(&cpu, vcfg.max_frames)) return 1;
        dos_init(&cpu, data_dir, cmdline);
        if (!video_init(&vcfg)) {
            dos_shutdown();
            free(cpu.mem);
            return 1;
        }
        audio_init(vcfg.headless);
        tts_init(data_dir, vcfg.headless);
        tts_set_enabled(vcfg.tts_enabled);
        tts_set_narrator(vcfg.tts_narrator);
        tts_set_speed_mode(vcfg.tts_speed);

        const GameHooksConfig hooks = {
            .data_dir = data_dir,
            .widescreen = vcfg.widescreen,
            .headless = vcfg.headless,
            .save_test = save_test,
            .screen_test = screen_test,
            .start_map = start_map,
            .start_x = start_x,
            .start_y = start_y,
        };
        hooks_init(&cpu, &hooks);
        start_map = 0; /* only for the first start, not when returning from a video */

        fprintf(stderr, "[BOOT] Starting recompiled Albion at EIP=0x%08X ESP=0x%08X (widescreen=%d)\n",
                cpu.eip, cpu.r[REG_ESP], vcfg.widescreen);
        run_game(&cpu, max_steps);

        if (vcfg.dump_frame_path) video_dump_ppm(&cpu, vcfg.dump_frame_path);
        if (dump_code_path) dump_code(&cpu, dump_code_path);

        /* Keep settings the player changed, but let video_init pick the window size again */
        VideoConfig current = *video_config();
        current.win_w = vcfg.win_w;
        current.win_h = vcfg.win_h;
        vcfg = current;

        int code = cpu.exit_code;
        tts_shutdown();
        audio_shutdown();
        video_shutdown();

        bool restart = false;
        if (vcfg.headless) {
            restart = (restarts-- > 0);
        } else if (code == 2 || code == 3) {
            /* ALBION.EXE protocol: exit 2 = INTRO.SMK, exit 3 = CREDITS.SMK + Expanded Linux Port Credits */
            play_smk_from_iso(code == 2 ? "ALBION/VIDEO/INTRO.SMK" : "ALBION/VIDEO/CREDITS.SMK",
                              vcfg.fullscreen, vcfg.win_w, vcfg.win_h);
            if (code == 3) video_show_credits_screen(&vcfg);
            restart = true;
        }
        dos_shutdown();
        free(cpu.mem);
        if (!restart) return code;
    }
}
