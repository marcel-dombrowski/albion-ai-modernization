#include "cpu.h"
#include "dos.h"
#include "modern_ui.h"
#include "audio_sdl.h"
#include "tts_engine.h"
#include "custom_cursors.h"
#include "albion_image.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void play_smk_from_iso(const char *iso_path, bool fullscreen, int win_w, int win_h) {
    const IsoFileEntry *e = iso_find(iso_path);
    if (!e || e->is_dir || e->size == 0) {
        fprintf(stderr, "[FMV] Could not find %s in game.gog\n", iso_path);
        return;
    }
    const char *tmp_smk = "/tmp/albion_fmv.smk";
    FILE *fp = fopen(tmp_smk, "wb");
    if (!fp) return;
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
    (void)system(cmd);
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
    printf("  --comfort-3d         3D motion-sickness comfort mode (default: enabled)\n");
    printf("  --no-comfort-3d      Disable 3D motion-sickness comfort mode\n");
    printf("  --snap-turn          Enable 30-deg discrete 3D snap-turning (or toggle with F7)\n");
    printf("  --no-compass         Disable 3D heading compass HUD\n");
    printf("  --3d-test            Boot straight into Jirinaar 3D city (Map 111) to test 3D features\n");
    printf("  --map N              Boot straight into map N (optional --x X --y Y)\n");
    printf("  --nosound            Pass 'nosound' to Albion\n");
    printf("  --headless           Run without opening an SDL2 window (diagnostic mode)\n");
    printf("  --max-steps N        Stop after N dispatch iterations (diagnostic mode)\n");
    printf("Hotkeys: F11 fullscreen, F10 scaling, F9 filter/CRT, F8 3D comfort, F7 snap-turn, F6 mouselook\n");
}

int main(int argc, char **argv) {
    const char *env_dir = getenv("ALBION_DATA_DIR");
    const char *data_dir = (env_dir && env_dir[0]) ? env_dir : ALBION_DEFAULT_DATA_DIR;
    char cmdline[128] = "";
    VideoConfig vcfg = {
        .win_w = 0,
        .win_h = 0,
        .fullscreen = false,
        .scale_mode = 0,
        .filter_mode = 3, /* GPU CRT Trinitron shader enabled by default */
        .internal_3d_scale = 1,
        .vulkan_3d = true,
        .bloom_2d = true,
        .minimap_2d = false,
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
    bool     used_start_map = false;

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
        } else if (strcmp(argv[i], "--headless") == 0) {
            vcfg.headless = true;
        } else if (strcmp(argv[i], "--max-steps") == 0 && i + 1 < argc) {
            max_steps = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--max-polls") == 0 && i + 1 < argc) {
            vcfg.max_frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--dump-frame") == 0 && i + 1 < argc) {
            vcfg.dump_frame_path = argv[++i];
        }
    }

    init_chunk_map();
    dos_set_headless(vcfg.headless);

    int final_exit = 0;
    for (;;) {
        CPU cpu;
        memset(&cpu, 0, sizeof(cpu));
        cpu.mem = (uint8_t *)calloc(1, GUEST_MEM_SIZE);
        if (!cpu.mem) {
            fprintf(stderr, "Failed to allocate %u bytes guest memory\n", GUEST_MEM_SIZE);
            return 1;
        }
        cpu.mem_size = GUEST_MEM_SIZE;
        cpu.fpu_cw = 0x037F;
        cpu.eflags = 0x00000202u;
        cpu.running = true;
        cpu.poll_countdown = 16384u;
        cpu.max_polls = vcfg.max_frames;

        /* Load relocated LE segments into guest linear memory */
        for (uint32_t i = 0; i < ALBION_OBJ_COUNT; i++) {
            const AlbionSeg *s = &g_albion_segs[i];
            if (s->base + s->vsize <= cpu.mem_size) {
                memset(cpu.mem + s->base, 0, s->vsize);
                if (s->data_len > 0) {
                    memcpy(cpu.mem + s->base, s->data, s->data_len);
                }
            }
        }

        cpu.eip = ALBION_ENTRY_EIP;
        cpu.r[REG_ESP] = ALBION_INIT_ESP;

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

        /* True 16:9 widescreen (480x240 at 8:9 CRT PAR = exact 16:9, zero stretch): patch VESA mode 0x100 */
        if (vcfg.widescreen) {
            mem_w16(&cpu, 0x0033FD6Au, 480u);
            mem_w16(&cpu, 0x0033FD6Cu, 240u);
        }

        /* Populate native 16x16 Albion-style GTO mouse cursors (Talk, Grab, Look, Item) in guest RAM */
        init_custom_gto_cursors(&cpu);

        fprintf(stderr, "[BOOT] Starting recompiled Albion at EIP=0x%08X ESP=0x%08X (widescreen=%d)\n",
                cpu.eip, cpu.r[REG_ESP], vcfg.widescreen);

        uint64_t steps = 0;
        uint32_t last_autosave_ms = SDL_GetTicks();
        bool     autosave_armed = false;
        /* Live 2D map hover-interactable query & native GTO cursor swapper */
        int      hover_stage = 0; /* 0=idle, 1=wait Search_2D_NPC, 2=wait Get_event_triggers */
        uint16_t hover_mx = 0, hover_my = 0;
        uint16_t hover_last_mx = 0xFFFFu, hover_last_my = 0xFFFFu;
        uint32_t hover_last_ms = 0;
        uint32_t saved_orig_cursor = 0;
        uint32_t active_custom_cursor = 0;
        uint32_t desired_custom_cursor = 0;
        while (cpu.running) {
            uint32_t ip = cpu.eip;

            /* Miles AIL/32 digital SFX & XMIDI music hooks */
            if (ip >= 0x0028C2D4u && ip <= 0x002911BFu && audio_try_ail_hook(&cpu, ip)) {
                continue;
            }

            /* Kokoro-82M neural TTS dialogue & character-speaker hooks */
            tts_on_ip(&cpu, ip);

            /* Optional --3d-test / --map N: skip Title Screen & opening cutscene, jump straight into target map */
            if (start_map != 0 && !used_start_map && ip == 0x0023374Du) {
                /* Skip initial Main Menu on boot so we jump straight into the 3D scene */
                cpu.eip = pop32(&cpu);
                continue;
            }
            if (start_map != 0 && !used_start_map && ip == 0x00210D74u) {
                mem_w16(&cpu, 0x00334584u, 99u); /* skip Toronto intro cutscene at 0x210D8C */
                used_start_map = true;
                mem_w16(&cpu, 0x00353B32u, start_map); /* PARTY_DATA.Map_nr */
                mem_w16(&cpu, 0x00353B34u, start_x);   /* PARTY_DATA.X */
                mem_w16(&cpu, 0x00353B36u, start_y);   /* PARTY_DATA.Y */
                fprintf(stderr, "[BOOT] Direct launch into Map %u (%u, %u)\n",
                        start_map, start_x, start_y);
            }

            /* Albion original Options menu hooks */
            if (ip == 0x00233DFDu) {
                hud_set_classic_options_open(true);
            } else if (ip == 0x00233E6Cu) {
                hud_set_classic_options_open(false);
            }

            /* Safe-point in Albion's outer game loop (0x210DE5, Module_stack_index == 0):
               Execute Quicksave (F5 -> Slot 99), Quickload (F9/Shift+F5), and periodic Autosave (Slot 98) */
            if (ip == 0x00210DE5u && mem_r16(&cpu, 0x0033EEEEu) == 0u) {
                uint32_t now_ms = SDL_GetTicks();
                if (!autosave_armed) {
                    autosave_armed = true;
                    last_autosave_ms = now_ms;
                }
                if (hud_consume_quicksave()) {
                    const char *sname = "Quicksave";
                    memcpy(cpu.mem + 0x003D8000u, sname, strlen(sname) + 1);
                    push32(&cpu, 0x00210DE5u);
                    cpu.r[REG_EAX] = 99u;
                    cpu.r[REG_EDX] = 0x003D8000u;
                    cpu.eip = 0x00224842u; /* Save_game_state(99, "Quicksave") */
                    last_autosave_ms = now_ms;
                    hud_show_toast("QUICKSAVE SAVED (SLOT 99)");
                    fprintf(stderr, "[SAVE] Quicksave -> SAVES/SAVE.099\n");
                    continue;
                }
                if (hud_consume_quickload()) {
                    char p99[600], p98[600];
                    snprintf(p99, sizeof(p99), "%s/SAVES/SAVE.099", data_dir);
                    snprintf(p98, sizeof(p98), "%s/SAVES/SAVE.098", data_dir);
                    uint16_t slot = 0;
                    if (access(p99, R_OK) == 0) slot = 99u;
                    else if (access(p98, R_OK) == 0) slot = 98u;
                    if (slot != 0) {
                        mem_w16(&cpu, 0x00347132u, 1u);   /* Restart_game_flag = 1 */
                        mem_w16(&cpu, 0x00334584u, slot); /* Load_game_nr = slot */
                        hud_show_toast(slot == 99u ? "QUICKLOADING (SLOT 99)..." : "LOADING AUTOSAVE (SLOT 98)...");
                        fprintf(stderr, "[LOAD] Quickload -> SAVES/SAVE.%03u\n", slot);
                    } else {
                        hud_show_toast("NO QUICKSAVE YET (PRESS F5 TO SAVE)");
                    }
                }
                if (vcfg.autosave_mins > 0 &&
                    (now_ms - last_autosave_ms) >= (uint32_t)vcfg.autosave_mins * 60000u) {
                    const char *aname = "Autosave";
                    memcpy(cpu.mem + 0x003D8000u, aname, strlen(aname) + 1);
                    push32(&cpu, 0x00210DE5u);
                    cpu.r[REG_EAX] = 98u;
                    cpu.r[REG_EDX] = 0x003D8000u;
                    cpu.eip = 0x00224842u; /* Save_game_state(98, "Autosave") */
                    last_autosave_ms = now_ms;
                    hud_show_toast("AUTOSAVE SAVED (SLOT 98)");
                    fprintf(stderr, "[SAVE] Autosave -> SAVES/SAVE.098\n");
                    continue;
                }

                /* Live hover-interactable native GTO cursor swap on 2D maps (Search_2D_NPC + Get_event_triggers) */
                if (hover_stage == 1) {
                    /* Returned from Search_2D_NPC(hover_mx, hover_my) in EAX */
                    uint16_t npc = (uint16_t)(cpu.r[REG_EAX] & 0xFFFFu);
                    if (npc != 0xFFFFu && npc < 96u) {
                        uint32_t vnpc_off = (uint32_t)npc << 7;
                        uint16_t evt_idx = mem_r16(&cpu, 0x00359C6Bu + vnpc_off);
                        uint16_t trig = 0;
                        if (evt_idx != 0xFFFFu) {
                            trig = mem_r16(&cpu, 0x00359C69u + vnpc_off);
                        } else {
                            uint8_t ntype = mem_r8(&cpu, 0x00359C5Cu + vnpc_off);
                            if (ntype <= 1u) trig = 0x08u; /* Talkable NPC */
                        }
                        if (trig != 0) {
                            desired_custom_cursor = (trig & 0x08u) ? GTO_CURSOR_TALK
                                                  : (trig & 0x04u) ? GTO_CURSOR_GRAB
                                                  : (trig & 0x10u) ? GTO_CURSOR_ITEM
                                                  : (trig & 0x02u) ? GTO_CURSOR_LOOK : 0u;
                            hover_stage = 0;
                        } else {
                            hover_stage = 2;
                            push32(&cpu, 0x00210DE5u);
                            cpu.r[REG_EAX] = hover_mx;
                            cpu.r[REG_EDX] = hover_my;
                            cpu.r[REG_EBX] = 0xFFFFu;
                            cpu.eip = 0x00231EBDu; /* Get_event_triggers */
                            continue;
                        }
                    } else {
                        hover_stage = 2;
                        push32(&cpu, 0x00210DE5u);
                        cpu.r[REG_EAX] = hover_mx;
                        cpu.r[REG_EDX] = hover_my;
                        cpu.r[REG_EBX] = 0xFFFFu;
                        cpu.eip = 0x00231EBDu; /* Get_event_triggers */
                        continue;
                    }
                } else if (hover_stage == 2) {
                    /* Returned from Get_event_triggers(hover_mx, hover_my, 0xFFFF) in EAX */
                    uint16_t trig = (uint16_t)(cpu.r[REG_EAX] & 0x001Eu);
                    desired_custom_cursor = (trig & 0x08u) ? GTO_CURSOR_TALK
                                          : (trig & 0x04u) ? GTO_CURSOR_GRAB
                                          : (trig & 0x10u) ? GTO_CURSOR_ITEM
                                          : (trig & 0x02u) ? GTO_CURSOR_LOOK : 0u;
                    hover_stage = 0;
                } else if (!vcfg.headless) {
                    uint16_t is_3d = mem_r16(&cpu, 0x0034799Cu); /* _3D_map */
                    int gx = -1, gy = -1;
                    hud_get_mouse_pos(&gx, &gy);
                    if (is_3d != 0 || gx < 0 || gy < 0 || gy >= 192 || hud_is_menu_open()) {
                        desired_custom_cursor = 0u;
                        hover_last_mx = hover_last_my = 0xFFFFu;
                    } else {
                        uint32_t scroll_x = mem_r32(&cpu, 0x0034A356u);
                        uint32_t scroll_y = mem_r32(&cpu, 0x0034A35Au);
                        uint16_t mx = (uint16_t)(((gx + (int)(scroll_x & 15u)) >> 4) + mem_r16(&cpu, 0x0034A44Au) + 1);
                        uint16_t my = (uint16_t)(((gy + (int)(scroll_y & 15u)) >> 4) + mem_r16(&cpu, 0x0034A44Cu) + 1);
                        if (mx != hover_last_mx || my != hover_last_my || (now_ms - hover_last_ms) > 250u) {
                            hover_last_mx = hover_mx = mx;
                            hover_last_my = hover_my = my;
                            hover_last_ms = now_ms;
                            hover_stage = 1;
                            push32(&cpu, 0x00210DE5u);
                            cpu.r[REG_EAX] = mx;
                            cpu.r[REG_EDX] = my;
                            cpu.eip = 0x00242593u; /* Search_2D_NPC(mx, my) */
                            continue;
                        }
                    }
                }

                /* Apply native cursor change via Albion's SYSTEM_ShowMousePtr (0x28A798) */
                if (hover_stage == 0 && desired_custom_cursor != active_custom_cursor) {
                    uint32_t cur_ptr = mem_r32(&cpu, 0x00383610u);
                    if (cur_ptr != 0 && !is_custom_cursor_addr(cur_ptr)) {
                        saved_orig_cursor = cur_ptr;
                    }
                    uint32_t target_ptr = desired_custom_cursor ? desired_custom_cursor : saved_orig_cursor;
                    active_custom_cursor = desired_custom_cursor;
                    uint16_t trig = 0;
                    if (desired_custom_cursor == GTO_CURSOR_TALK)      trig = 1;
                    else if (desired_custom_cursor == GTO_CURSOR_GRAB) trig = 2;
                    else if (desired_custom_cursor == GTO_CURSOR_LOOK) trig = 3;
                    else if (desired_custom_cursor == GTO_CURSOR_ITEM) trig = 4;
                    hud_set_hover_triggers(trig);
                    if (target_ptr != 0) {
                        push32(&cpu, 0x00210DE5u);
                        cpu.r[REG_EAX] = target_ptr;
                        cpu.eip = 0x0028A798u; /* SYSTEM_ShowMousePtr(GTO *) */
                        continue;
                    }
                }
            } else if (ip == 0x00210DE5u && active_custom_cursor != 0 && saved_orig_cursor != 0) {
                active_custom_cursor = 0;
                desired_custom_cursor = 0;
                hud_set_hover_triggers(0);
                push32(&cpu, 0x00210DE5u);
                cpu.r[REG_EAX] = saved_orig_cursor;
                cpu.eip = 0x0028A798u;
                continue;
            }

            /* Runtime hooks for true 16:9 widescreen (480x240 = 30 tiles wide at exact 8:9 CRT pixel aspect) */
            if (vcfg.widescreen) {
                if (ip == 0x002112DCu) {
                    mem_w16(&cpu, 0x00347124u, 480u); /* Screen_width  */
                    mem_w16(&cpu, 0x0034712Au, 240u); /* Screen_height */
                    mem_w16(&cpu, 0x00347138u, 192u); /* Panel_Y       */
                    mem_w16(&cpu, 0x00347126u, 241u); /* Forbidden_X   */
                    mem_w16(&cpu, 0x00347128u, 195u); /* Forbidden_Y   */
                    cpu.eip = pop32(&cpu);
                    continue;
                }
                if (ip == 0x00286A74u) {
                    cpu.r[REG_EDX] &= ~0x00010008u;
                }
            }

            /* Keep 2D pop-up menus (Do_PUM) completely inside the 480x192 borderless viewport */
            if (ip == 0x002782C1u && video_is_modern_2d_active() && mem_r16(&cpu, 0x0034799Cu) == 0u) {
                int16_t py = (int16_t)(cpu.r[REG_EDX] & 0xFFFFu);
                if (py > 100) cpu.r[REG_EDX] = 100u;
            }

            uint16_t cid = 0;
            if (ip >= CODE_MAP_BASE && ip < CODE_MAP_BASE + CODE_MAP_SIZE) {
                cid = g_chunk_map[ip - CODE_MAP_BASE];
            }
            g_chunks[cid](&cpu);
            steps++;
            if (max_steps > 0 && steps >= max_steps) {
                fprintf(stderr, "[DIAG] Reached max_steps=%llu at EIP=0x%08X (fallbacks=%llu)\n",
                        (unsigned long long)steps, cpu.eip, (unsigned long long)cpu.fallback_count);
                break;
            }
        }

        fprintf(stderr, "[SHUTDOWN] steps=%llu fallbacks=%llu exit=%d final_eip=0x%08X\n",
                (unsigned long long)steps, (unsigned long long)cpu.fallback_count,
                cpu.exit_code, cpu.eip);

        if (vcfg.dump_frame_path) {
            video_dump_ppm(&cpu, vcfg.dump_frame_path);
        }

        int code = cpu.exit_code;
        tts_shutdown();
        audio_shutdown();
        video_shutdown();

        if (!vcfg.headless && (code == 2 || code == 3)) {
            /* ALBION.EXE protocol: exit 2 = INTRO.SMK, exit 3 = CREDITS.SMK + Expanded Linux Port Credits */
            play_smk_from_iso(code == 2 ? "ALBION/VIDEO/INTRO.SMK" : "ALBION/VIDEO/CREDITS.SMK",
                              vcfg.fullscreen, vcfg.win_w, vcfg.win_h);
            if (code == 3) {
                video_show_credits_screen(&vcfg);
            }
            dos_shutdown();
            free(cpu.mem);
            continue;
        }

        dos_shutdown();
        free(cpu.mem);
        final_exit = code;
        break;
    }
    return final_exit;
}
