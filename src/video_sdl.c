#include "dos.h"
#include "vk_renderer.h"
#include "albion_3d_scene.h"
#include "gamepad_sdl.h"
#include "modern_ui.h"
#include "audio_sdl.h"
#include "tts_engine.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* VGA / VESA state */
static uint8_t  g_vga_planes[4][65536];
static uint8_t  g_vesa_fb[1024 * 768];
static uint32_t g_palette[256];

static uint8_t  g_dac_w_idx = 0, g_dac_w_comp = 0;
static uint8_t  g_dac_r_idx = 0, g_dac_r_comp = 0;
static uint8_t  g_dac_rgb[256][3];

static uint8_t  g_seq_idx = 0, g_seq[8] = {0x03, 0x01, 0x0F, 0x00, 0x0E};
static uint8_t  g_gc_idx = 0,  g_gc[16] = {0};
static uint8_t  g_crtc_idx = 0, g_crtc[32] = {0};
static uint16_t g_latched_start = 0;
static uint8_t  g_attr_idx = 0;
static bool     g_attr_flip = false;
static uint32_t g_retrace_cnt = 0;

static uint16_t g_video_mode = 0x03;
static int      g_fb_w = 320;
static int      g_fb_h = 200;
static bool     g_is_vesa = false;
static bool     g_use_lfb = false;
static uint32_t g_vesa_bank = 0;

/* SDL2 state */
static VideoConfig   g_vcfg;
static SDL_Window   *g_window = NULL;
static bool          g_gl_ready = false;
static int           g_tex_w = 0, g_tex_h = 0;
static uint32_t     *g_argb_buf = NULL;
static SDL_Rect      g_dst_rect = {0, 0, 1280, 960};
static uint32_t      g_last_present_ms = 0;
static uint64_t      g_last_vblank_frame = 0;
static uint32_t      g_frame_count = 0;

/* 3D Motion-Sickness Comfort & Modern Controls tracker (reads Albion's live I3DM camera state) */
static uint32_t      g_prev_3d_x = 0, g_prev_3d_y = 0, g_prev_3d_ang = 0;
static float         g_comfort_vig = 0.0f;
static bool          g_in_3d_now = false;
static bool          g_in_3d_explore = false;
static bool          g_3d_fullscreen_view = false;
static bool          g_ui_crop_360 = false;
static uint32_t      g_ui_360_buf[360 * 240];
static uint32_t      g_3d_full_buf[360 * 192];
static int           g_3d_port_slots[6];
static int           g_3d_port_count = 0;
static int           g_3d_port_x0 = 0;
static uint32_t      g_last_snap_ms = 0;
static bool          g_mmb_mouselook = false;
static bool          g_strafe_a_held = false;
static bool          g_strafe_d_held = false;
static int16_t       g_3d_base_horizon = 96;
static bool          g_3d_horizon_init = false;
static float         g_yaw_accum = 0.0f;
static float         g_pitch_accum = 0.0f;

static void apply_3d_yaw_delta(CPU *c, int32_t delta_units) {
    /* 0x34a48c is 16.16 fixed-point angle, high 16 bits in 0..0x3FFF (0x4000 = 360 deg) */
    uint32_t ang = mem_r32(c, 0x0034A48Cu);
    ang = (ang + (uint32_t)(delta_units << 16)) & 0x3FFFFFFFu;
    mem_w32(c, 0x0034A48Cu, ang);
}

static int32_t g_pitch_3d = 0; /* Extended 3D vertical pitch: [-94..+93] native 3DM, [-220..-95] & [+94..+220] extended look */

static void apply_3d_pitch_delta(CPU *c, int32_t delta_px) {
    /* 0x34a492 is I3DM.Horizon_Y: native 3DM clamps to [-94..+93].
       Track full extended pitch in [-220..+220] so player can look steeply up/down past the horizon! */
    g_pitch_3d += delta_px;
    if (g_pitch_3d < -220) g_pitch_3d = -220;
    if (g_pitch_3d >  220) g_pitch_3d =  220;
    int32_t hw = g_pitch_3d;
    if (hw < -94) hw = -94;
    if (hw >  93) hw =  93;
    mem_w16(c, 0x0034A492u, (uint16_t)(int16_t)hw);
}

static uint32_t mem_handle_to_ptr(CPU *c, uint32_t handle) {
    if (handle == 0u || handle + 17u >= c->mem_size) return 0u;
    uint32_t entry = mem_r32(c, handle + 13u);
    if (entry == 0u || entry + 4u >= c->mem_size) return 0u;
    uint32_t ptr = mem_r32(c, entry);
    if (ptr == 0u || ptr + 34u * 37u >= c->mem_size) return 0u;
    return ptr;
}

static uint32_t bilerp_argb(uint32_t c00, uint32_t c10, uint32_t c01, uint32_t c11, float fx, float fy) {
    float w00 = (1.0f - fx) * (1.0f - fy);
    float w10 = fx * (1.0f - fy);
    float w01 = (1.0f - fx) * fy;
    float w11 = fx * fy;
    uint32_t r = (uint32_t)(((c00 >> 16) & 0xFFu) * w00 + ((c10 >> 16) & 0xFFu) * w10 +
                            ((c01 >> 16) & 0xFFu) * w01 + ((c11 >> 16) & 0xFFu) * w11 + 0.5f);
    uint32_t g = (uint32_t)(((c00 >>  8) & 0xFFu) * w00 + ((c10 >>  8) & 0xFFu) * w10 +
                            ((c01 >>  8) & 0xFFu) * w01 + ((c11 >>  8) & 0xFFu) * w11 + 0.5f);
    uint32_t b = (uint32_t)(( c00        & 0xFFu) * w00 + ( c10        & 0xFFu) * w10 +
                            ( c01        & 0xFFu) * w01 + ( c11        & 0xFFu) * w11 + 0.5f);
    if (r > 255u) r = 255u;
    if (g > 255u) g = 255u;
    if (b > 255u) b = 255u;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static uint64_t video_monotonic_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

/* Keyboard ring buffer */
#define KBD_BUF_SIZE 64
static uint16_t g_kbd_buf[KBD_BUF_SIZE];
static int g_kbd_head = 0, g_kbd_tail = 0;
static uint8_t g_last_scancode = 0;

/* Mouse state */
static int      g_mouse_x = 180;
static int      g_mouse_y = 120;
static int      g_mouse_min_x = 0, g_mouse_max_x = 359;
static int      g_mouse_min_y = 0, g_mouse_max_y = 239;
static uint16_t g_mouse_buttons = 0;
static int      g_mouse_mickey_x = 0, g_mouse_mickey_y = 0;
static int32_t  g_mouse_total_mx = 0, g_mouse_total_my = 0;
static uint32_t g_mouse_cb_addr = 0;
static uint16_t g_mouse_cb_mask = 0;

static void update_palette_entry(int idx) {
    uint8_t r = (uint8_t)((g_dac_rgb[idx][0] << 2) | (g_dac_rgb[idx][0] >> 4));
    uint8_t g = (uint8_t)((g_dac_rgb[idx][1] << 2) | (g_dac_rgb[idx][1] >> 4));
    uint8_t b = (uint8_t)((g_dac_rgb[idx][2] << 2) | (g_dac_rgb[idx][2] >> 4));
    g_palette[idx] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static void init_default_vga_palette(void) {
    /* Standard 16-color EGA/VGA + grayscale ramp */
    static const uint8_t c16[16][3] = {
        {0,0,0}, {0,0,42}, {0,42,0}, {0,42,42},
        {42,0,0}, {42,0,42}, {42,21,0}, {42,42,42},
        {21,21,21}, {21,21,63}, {21,63,21}, {21,63,63},
        {63,21,21}, {63,21,63}, {63,63,21}, {63,63,63}
    };
    for (int i = 0; i < 16; i++) {
        g_dac_rgb[i][0] = c16[i][0];
        g_dac_rgb[i][1] = c16[i][1];
        g_dac_rgb[i][2] = c16[i][2];
        update_palette_entry(i);
    }
    for (int i = 16; i < 256; i++) {
        uint8_t v = (uint8_t)((i * 63) / 255);
        g_dac_rgb[i][0] = v; g_dac_rgb[i][1] = v; g_dac_rgb[i][2] = v;
        update_palette_entry(i);
    }
}

static void compute_dst_rect_for(int win_w, int win_h, int src_w, int src_h) {
    if (g_vcfg.scale_mode == 2) { /* stretch */
        g_dst_rect.x = 0; g_dst_rect.y = 0;
        g_dst_rect.w = win_w; g_dst_rect.h = win_h;
        return;
    }
    if (g_vcfg.scale_mode == 1) { /* integer */
        int sx = win_w / (src_w > 0 ? src_w : 320);
        int sy = win_h / (src_h > 0 ? src_h : 200);
        int s = sx < sy ? sx : sy;
        if (s < 1) s = 1;
        g_dst_rect.w = src_w * s;
        g_dst_rect.h = src_h * s;
        g_dst_rect.x = (win_w - g_dst_rect.w) / 2;
        g_dst_rect.y = (win_h - g_dst_rect.h) / 2;
        return;
    }
    /* Aspect-correct CRT presentation: 360x240 -> 4:3 (8:9 PAR), 480x240 -> 16:9 (exact same 8:9 PAR!) */
    double target_aspect = (src_w == 360 && src_h == 240) ? (4.0 / 3.0)
                         : ((src_w == 480 && src_h == 240) ? (16.0 / 9.0)
                         : ((double)src_w / (double)(src_h > 0 ? src_h : 1)));
    double win_aspect = (double)win_w / (double)(win_h > 0 ? win_h : 1);
    if (win_aspect > target_aspect) {
        g_dst_rect.h = win_h;
        g_dst_rect.w = (int)(win_h * target_aspect + 0.5);
    } else {
        g_dst_rect.w = win_w;
        g_dst_rect.h = (int)(win_w / target_aspect + 0.5);
    }
    g_dst_rect.x = (win_w - g_dst_rect.w) / 2;
    g_dst_rect.y = (win_h - g_dst_rect.h) / 2;
}

static void compute_dst_rect(int win_w, int win_h) {
    compute_dst_rect_for(win_w, win_h, g_fb_w, g_fb_h);
}

static void ensure_texture(int w, int h) {
    if (g_argb_buf && g_tex_w == w && g_tex_h == h) return;
    free(g_argb_buf);
    g_argb_buf = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    g_tex_w = w;
    g_tex_h = h;
}

bool video_init(const VideoConfig *cfg) {
    g_vcfg = *cfg;
    init_default_vga_palette();
    memset(g_vga_planes, 0, sizeof(g_vga_planes));
    memset(g_vesa_fb, 0, sizeof(g_vesa_fb));

    if (g_vcfg.headless) {
        fprintf(stderr, "[VIDEO] Headless mode enabled (target %dx%d)\n", g_vcfg.win_w, g_vcfg.win_h);
        return true;
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "[VIDEO] SDL_Init failed: %s\n", SDL_GetError());
        return false;
    }

    /* Auto-detect modern desktop resolution if win_w/win_h == 0 */
    if (g_vcfg.win_w <= 0 || g_vcfg.win_h <= 0) {
        SDL_DisplayMode dm;
        if (SDL_GetCurrentDisplayMode(0, &dm) == 0 && dm.w > 0 && dm.h > 0) {
            if (g_vcfg.fullscreen) {
                g_vcfg.win_w = dm.w;
                g_vcfg.win_h = dm.h;
            } else {
                /* Pick a clean window at ~80% of desktop height matching active aspect ratio */
                int h = (dm.h * 4) / 5;
                int w = g_vcfg.widescreen ? ((h * 16) / 9) : ((h * 4) / 3);
                if (w > dm.w - 64) { w = dm.w - 64; h = g_vcfg.widescreen ? ((w * 9) / 16) : ((w * 3) / 4); }
                g_vcfg.win_w = w;
                g_vcfg.win_h = h;
            }
        } else {
            g_vcfg.win_w = 1280;
            g_vcfg.win_h = 960;
        }
    }

    Uint32 flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_SHOWN;
    if (g_vcfg.fullscreen) flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;

    g_window = SDL_CreateWindow("Albion (Native Linux Vulkan Edition)",
                                SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                g_vcfg.win_w, g_vcfg.win_h, flags);
    if (!g_window) {
        fprintf(stderr, "[VIDEO] SDL_CreateWindow failed: %s\n", SDL_GetError());
        return false;
    }

    g_gl_ready = vk_renderer_init(g_window);
    if (!g_gl_ready) {
        fprintf(stderr, "[VIDEO] Vulkan renderer init failed\n");
        return false;
    }

    SDL_ShowCursor(SDL_DISABLE);
    gamepad_init();
    ensure_texture(g_fb_w, g_fb_h);
    g_last_present_ms = SDL_GetTicks();
    dos_set_speed_mode(g_vcfg.game_speed);
    hud_show_toast("VULKAN HD READY - PRESS F12 FOR OPTIONS");
    fprintf(stderr, "[VIDEO] SDL2+Vulkan initialized (%dx%d, fullscreen=%d, scale=%d, filter=%d)\n",
            g_vcfg.win_w, g_vcfg.win_h, g_vcfg.fullscreen, g_vcfg.scale_mode, g_vcfg.filter_mode);
    return true;
}

void video_shutdown(void) {
    gamepad_shutdown();
    free(g_argb_buf); g_argb_buf = NULL;
    albion_3d_scene_shutdown();
    if (g_gl_ready) { vk_renderer_shutdown(); g_gl_ready = false; }
    if (g_window) { SDL_DestroyWindow(g_window); g_window = NULL; }
    if (!g_vcfg.headless) SDL_Quit();
}

void video_show_credits_screen(const VideoConfig *cfg) {
    if (!cfg || cfg->headless) return;
    if (!video_init(cfg)) return;

    int cw = 480, ch = 240;
    g_fb_w = cw;
    g_fb_h = ch;
    uint32_t *buf = (uint32_t *)malloc((size_t)(cw * ch) * sizeof(uint32_t));
    if (!buf) { video_shutdown(); return; }
    hud_render_credits_frame(buf, cw, ch);

    VkPresentParams vp;
    memset(&vp, 0, sizeof(vp));

    bool waiting = true;
    uint32_t start_ms = SDL_GetTicks();
    while (waiting) {
        int win_w = 0, win_h = 0;
        vk_renderer_get_drawable_size(&win_w, &win_h);
        compute_dst_rect(win_w, win_h);
        vk_renderer_present_2d(buf, cw, ch,
                               g_dst_rect.x, g_dst_rect.y, g_dst_rect.w, g_dst_rect.h,
                               g_vcfg.filter_mode, &vp);

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT ||
                (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE)) {
                free(buf);
                video_shutdown();
                exit(0);
            }
            if (SDL_GetTicks() - start_ms > 350u) {
                if (ev.type == SDL_KEYDOWN || ev.type == SDL_MOUSEBUTTONDOWN) {
                    waiting = false;
                }
            }
        }
        SDL_Delay(16);
    }

    free(buf);
    video_shutdown();
}

/* Detect Mode X dimensions from CRTC registers (Albion uses 360x240 Mode X with double-scan!) */
static void detect_vga_geometry(void) {
    if (g_is_vesa) return;
    bool chain4 = (g_seq[4] & 0x08) != 0;
    if (!chain4 && g_crtc[0x13] > 0) {
        int w = (int)g_crtc[0x13] * 8;
        int h = g_crtc[0x12] | ((g_crtc[0x07] & 0x02) << 7) | ((g_crtc[0x07] & 0x40) << 3);
        h = (h + 1) / ((g_crtc[0x09] & 0x1F) + 1);
        if (g_crtc[0x09] & 0x80) h /= 2; /* VGA CRTC Double-Scan bit (480 -> 240) */
        if (w >= 320 && w <= 640 && h >= 200 && h <= 480) {
            g_fb_w = w;
            g_fb_h = h;
        }
    }
}

static bool has_any_party_member(CPU *c) {
    for (int s = 0; s < 6; s++) {
        if (mem_r16(c, 0x00353CBEu + (uint32_t)s * 2u) != 0u) return true;
    }
    return false;
}

static void query_albion_screen_state(CPU *c, uint16_t *out_screen_type,
                                      bool *out_has_window_mod, uint16_t *out_top_screen_level) {
    uint16_t mod_depth = mem_r16(c, 0x0033EEEEu);
    if (mod_depth > 7u) mod_depth = 7u;
    uint16_t screen_type = 0u;
    uint16_t top_scr_lvl = 0u;
    bool has_win = false;
    for (uint16_t level = 0; level <= mod_depth; level++) {
        uint32_t entry = 0x00379164u + (uint32_t)level * 30u;
        uint8_t mod_type = mem_r8(c, entry + 2u);
        uint16_t scr_type = mem_r16(c, entry + 4u);
        if (mod_type == 0u) { /* SCREEN_MOD */
            screen_type = scr_type;
            top_scr_lvl = level;
        } else if (mod_type == 1u) { /* WINDOW_MOD */
            has_win = true;
        }
    }
    if (out_screen_type) *out_screen_type = screen_type;
    if (out_has_window_mod) *out_has_window_mod = has_win;
    if (out_top_screen_level) *out_top_screen_level = top_scr_lvl;
}

static bool is_left_anchored_360_screen(CPU *c) {
    uint16_t scr_type = 0u, top_lvl = 0u;
    query_albion_screen_state(c, &scr_type, NULL, &top_lvl);
    if (scr_type == 3u || scr_type == 5u || scr_type == 6u || scr_type == 7u) {
        return true;
    }
    if (scr_type == 0u && top_lvl >= 2u) {
        return true; /* Camp / Rest modal SCREEN_MOD pushed above map */
    }
    return false;
}

static void render_to_argb(CPU *c) {
    detect_vga_geometry();
    ensure_texture(g_fb_w, g_fb_h);

    if (g_is_vesa) {
        const uint8_t *src = g_use_lfb ? (c->mem + LFB_GUEST_ADDR) : g_vesa_fb;
        int total = g_fb_w * g_fb_h;
        for (int i = 0; i < total; i++) {
            g_argb_buf[i] = g_palette[src[i]];
        }

        /* In 480x240 widescreen, seamlessly fill unused right margins of 360px fixed artwork
           from Albion's pristine, cursor-free 360x240 SLAB bitmap (handle at 0x00347094). */
        if (g_fb_w == 480 && g_fb_h == 240) {
            uint32_t slab_ptr = mem_handle_to_ptr(c, mem_r32(c, 0x00347094u));
            if (slab_ptr != 0u && (slab_ptr > c->mem_size || c->mem_size - slab_ptr < 360u * 240u)) {
                slab_ptr = 0u;
            }

            /* 1. Bottom status bar (Y=192..239): detect if X=360..479 is unpopulated (>85% index 0,
                  ignoring any 16x16 mouse cursor pixels!). Fill only index-0 pixels with SLAB's
                  rightmost 120px status bar (or static dark-stone fallback if SLAB unavailable). */
            int blank_cnt = 0, sample_cnt = 0;
            for (int y = 196; y < 236; y += 4) {
                for (int x = 364; x < 476; x += 8) {
                    sample_cnt++;
                    if (src[y * 480 + x] == 0) blank_cnt++;
                }
            }
            if (blank_cnt * 100 >= sample_cnt * 85) {
                for (int y = 192; y < 240; y++) {
                    uint32_t *row = g_argb_buf + y * 480;
                    const uint8_t *srow = src + y * 480;
                    bool is_top_bevel = (y == 192 || y == 193);
                    bool is_bot_bevel = (y == 238 || y == 239);
                    for (int x = 360; x < 480; x++) {
                        if (srow[x] != 0) continue; /* Preserve Albion's mouse cursor / sprites on top */
                        if (slab_ptr != 0u) {
                            uint8_t sidx = mem_r8(c, slab_ptr + (uint32_t)(y * 360 + 240 + (x - 360)));
                            row[x] = g_palette[sidx];
                        } else {
                            bool is_r_bevel = (x >= 478);
                            if (is_top_bevel) {
                                row[x] = (y == 192) ? 0xFF4A443Cu : 0xFF34302Au;
                            } else if (is_bot_bevel || is_r_bevel) {
                                row[x] = 0xFF141210u;
                            } else {
                                /* Subtle dark carved-stone grain matching Albion's status bar palette */
                                uint32_t h = (uint32_t)(x * 374761393u + y * 668265263u);
                                h = (h ^ (h >> 13)) * 1274126177u;
                                int grain = (int)((h >> 24) & 7u) - 3;
                                int r = 34 + grain;
                                int g = 30 + grain;
                                int b = 27 + grain;
                                row[x] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
                            }
                        }
                    }
                }
            }

            /* 2. Centered 360px screens (e.g. Main Menu / Title at X=60..419): if X=420..479 is >85% blank,
                  fill only index-0 pixels from the pristine SLAB right pillar (X=300..359) so the live
                  software mouse cursor on the left pillar is never mirrored onto the right pillar. */
            if (!is_left_anchored_360_screen(c)) {
                int up_blank = 0, up_cnt = 0;
                for (int y = 8; y < 184; y += 8) {
                    for (int x = 424; x < 478; x += 6) {
                        up_cnt++;
                        if (src[y * 480 + x] == 0) up_blank++;
                    }
                }
                if (up_blank * 100 >= up_cnt * 85) {
                    for (int y = 0; y < 192; y++) {
                        uint32_t *dst_row = g_argb_buf + y * 480;
                        const uint8_t *srow = src + y * 480;
                        for (int x = 420; x < 480; x++) {
                            if (srow[x] != 0) continue; /* Preserve mouse cursor on top */
                            if (slab_ptr != 0u) {
                                uint8_t sidx = mem_r8(c, slab_ptr + (uint32_t)(y * 360 + 300 + (x - 420)));
                                dst_row[x] = g_palette[sidx];
                            } else {
                                dst_row[x] = 0xFF000000u;
                            }
                        }
                    }
                }
            }
        }
    } else {
        bool chain4 = (g_seq[4] & 0x08) != 0;
        uint16_t start = g_latched_start;
        if (chain4) {
            for (int y = 0; y < g_fb_h; y++) {
                for (int x = 0; x < g_fb_w; x++) {
                    uint32_t off = (uint32_t)(y * g_fb_w + x);
                    uint8_t px = g_vga_planes[off & 3][(off >> 2) & 0xFFFFu];
                    g_argb_buf[y * g_fb_w + x] = g_palette[px];
                }
            }
        } else {
            int pitch_bytes = (g_crtc[0x13] > 0) ? (g_crtc[0x13] * 2) : (g_fb_w / 4);
            for (int y = 0; y < g_fb_h; y++) {
                uint32_t row_base = (uint32_t)start + (uint32_t)(y * pitch_bytes);
                for (int x = 0; x < g_fb_w; x++) {
                    uint32_t addr = (row_base + (uint32_t)(x >> 2)) & 0xFFFFu;
                    uint8_t px = g_vga_planes[x & 3][addr];
                    g_argb_buf[y * g_fb_w + x] = g_palette[px];
                }
            }
        }
    }
}

void video_dump_ppm(CPU *c, const char *path) {
    render_to_argb(c);
    FILE *fp = fopen(path, "wb");
    if (!fp) return;
    fprintf(fp, "P6\n%d %d\n255\n", g_fb_w, g_fb_h);
    for (int i = 0; i < g_fb_w * g_fb_h; i++) {
        uint32_t px = g_argb_buf[i];
        uint8_t rgb[3] = {(uint8_t)(px >> 16), (uint8_t)(px >> 8), (uint8_t)px};
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
    uint16_t scr_type = 0u;
    query_albion_screen_state(c, &scr_type, NULL, NULL);
    fprintf(stderr, "[VIDEO] Dumped %dx%d frame (mode=0x%X, 3d=%u, mod=%u, scr=%u, crop360=%d, w3d=%u, cam=%u,%u) to %s\n",
            g_fb_w, g_fb_h, g_video_mode,
            mem_r16(c, 0x0034799Cu), mem_r16(c, 0x0033EEEEu), scr_type,
            is_left_anchored_360_screen(c) ? 1 : 0, mem_r16(c, 0x0034A49Au),
            mem_r32(c, 0x0034A480u), mem_r32(c, 0x0034A484u), path);
}

static bool is_in_2d_map_screen(CPU *c, bool *out_has_window_mod) {
    if (mem_r16(c, 0x0034799Cu) != 0u) return false; /* _3D_map */
    if (mem_r16(c, 0x00353B32u) == 0u) return false; /* Map_nr */
    if (!has_any_party_member(c)) return false;
    if (hud_is_classic_options_open()) return false;
    uint16_t scr_type = 0u;
    bool has_win = false;
    query_albion_screen_state(c, &scr_type, &has_win, NULL);
    if (out_has_window_mod) *out_has_window_mod = has_win;
    return (scr_type == 1u);
}

static bool is_in_2d_explore(CPU *c) {
    bool has_win = false;
    return is_in_2d_map_screen(c, &has_win) && !has_win && !hud_is_menu_open();
}

static bool is_in_3d_explore(CPU *c) {
    uint16_t is_3d_map = mem_r16(c, 0x0034799Cu); /* _3D_map (1 = 3D, 0 = 2D) */
    uint16_t win3d_w   = mem_r16(c, 0x0034A49Au);
    uint16_t mod_depth = mem_r16(c, 0x0033EEEEu);
    uint16_t scr_type  = 0u;
    bool has_win       = false;
    query_albion_screen_state(c, &scr_type, &has_win, NULL);
    return (is_3d_map != 0u && win3d_w > 0u && !has_win &&
            (scr_type == 2u || (scr_type == 0u && mod_depth <= 1u)) &&
            !hud_is_menu_open() && !hud_is_classic_options_open());
}

static float    g_zoom_2d = 1.0f;
static bool     g_classic_gfx = false; /* Instant Halo-style toggle: Original 1995 Albion vs Modern Vulkan HD */
static bool     g_2d_fullscreen_view = false;
static bool     g_2d_has_window_mod = false;
static int      g_2d_port_x0 = 0;
static uint32_t g_3d_hud_buf[640 * 360];
static uint32_t g_2d_full_buf[480 * 192];

bool video_is_modern_2d_active(void) {
    return !g_classic_gfx && g_fb_w == 480 && g_fb_h == 240;
}

static void draw_2d_minimap(CPU *c, uint32_t *argb, int w, int h) {
    uint16_t px = mem_r16(c, 0x00353B34u);
    uint16_t py = mem_r16(c, 0x00353B36u);
    if (px == 0u && py == 0u) return;
    int mw = 54, mh = 36;
    int x0 = w - mw - 6, y0 = 6;
    if (x0 < 0 || y0 + mh >= h) return;
    for (int y = 0; y < mh; y++) {
        for (int x = 0; x < mw; x++) {
            int dx = x0 + x, dy = y0 + y;
            bool border = (x == 0 || x == mw - 1 || y == 0 || y == mh - 1);
            if (border) {
                argb[dy * w + dx] = 0xFFC8A040u;
            } else {
                uint32_t bg = argb[dy * w + dx];
                uint32_t r = ((bg >> 16) & 0xFFu) / 3u + 10u;
                uint32_t g = ((bg >>  8) & 0xFFu) / 3u + 14u;
                uint32_t b = ( bg        & 0xFFu) / 3u + 20u;
                argb[dy * w + dx] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
    }
    /* Player dot + subtle grid crosshair */
    int cx = x0 + mw / 2, cy = y0 + mh / 2;
    for (int oy = -1; oy <= 1; oy++) {
        for (int ox = -1; ox <= 1; ox++) {
            argb[(cy + oy) * w + (cx + ox)] = (ox == 0 && oy == 0) ? 0xFFFFE066u : 0xFF56C84Au;
        }
    }
}

static void render_floating_portraits(CPU *c, uint32_t *dst_buf, int buf_w, int buf_h, int *out_x0) {
    g_3d_port_count = 0;
    for (int s = 0; s < 6; s++) {
        if (mem_r16(c, 0x00353CBEu + (uint32_t)s * 2u) != 0u) {
            g_3d_port_slots[g_3d_port_count++] = s;
        }
    }
    if (g_3d_port_count <= 0) return;

    const int src_pw = 34, src_ph = 37;
    const bool compact = (buf_h <= 200);
    const int pw = compact ? 22 : src_pw;
    const int port_h = compact ? 24 : src_ph;
    const int bar_w = compact ? 18 : 26;
    const int bar_h = compact ? 2 : 3;
    const int gap = compact ? 5 : 8;
    int total_w = g_3d_port_count * pw + (g_3d_port_count - 1) * gap;
    int x_start = (buf_w - total_w) / 2;
    int y_start = buf_h - (port_h + bar_h + 3);
    if (out_x0) *out_x0 = x_start;

    for (int idx = 0; idx < g_3d_port_count; idx++) {
        int s = g_3d_port_slots[idx];
        int dx0 = x_start + idx * (pw + gap);
        uint32_t phandle = mem_r32(c, 0x0035973Cu + (uint32_t)(s + 1) * 4u);
        uint32_t pptr = mem_handle_to_ptr(c, phandle);
        if (pptr != 0u) {
            for (int py = 0; py < port_h; py++) {
                int dy = y_start + py;
                if (dy < 0 || dy >= buf_h) continue;
                int sy = (py * src_ph) / port_h;
                for (int px = 0; px < pw; px++) {
                    int sx = (px * src_pw) / pw;
                    uint8_t idx_col = mem_r8(c, pptr + (uint32_t)(sy * src_pw + sx));
                    if (idx_col == 0u) continue; /* Transparent! */
                    int dx = dx0 + px;
                    if (dx >= 0 && dx < buf_w) {
                        dst_buf[dy * buf_w + dx] = g_palette[idx_col];
                    }
                }
            }
        } else {
            int src_x0 = 4 + s * 28;
            for (int py = 0; py < port_h; py++) {
                int dy = y_start + py;
                if (dy < 0 || dy >= buf_h) continue;
                int sy = (py * 33) / port_h;
                for (int px = 0; px < pw; px++) {
                    int sx = (px * src_pw) / pw;
                    int dx = dx0 + px;
                    if (dx >= 0 && dx < buf_w && src_x0 + sx < 480) {
                        dst_buf[dy * buf_w + dx] = g_argb_buf[(197 + sy) * 480 + src_x0 + sx];
                    }
                }
            }
        }

        /* Slim borderless health bar directly beneath portrait */
        int bx0 = dx0 + (pw - bar_w) / 2;
        int by0 = y_start + port_h + 1;
        int src_x0 = 4 + s * 28;
        for (int py = 0; py < bar_h; py++) {
            int dy = by0 + py;
            if (dy < 0 || dy >= buf_h) continue;
            for (int px = 0; px < bar_w; px++) {
                int dx = bx0 + px;
                if (dx < 0 || dx >= buf_w) continue;
                int bx = src_x0 + 6 + (px * 20) / bar_w;
                uint32_t sample = (bx < 480) ? g_argb_buf[231 * 480 + bx] : 0xFF181A1Eu;
                uint8_t sr = (uint8_t)((sample >> 16) & 0xFFu);
                uint8_t sg = (uint8_t)((sample >> 8) & 0xFFu);
                bool filled = (sg > 70u || sr > 90u);
                dst_buf[dy * buf_w + dx] = filled ? ((py == 0) ? 0xFF56C84Au : 0xFF389630u) : 0xFF14161Au;
            }
        }
    }
}

void video_present(CPU *c) {
    g_frame_count++;
    if (g_vcfg.max_frames > 0 && g_frame_count >= g_vcfg.max_frames) {
        c->running = false;
        return;
    }
    if (g_vcfg.headless || !g_gl_ready) return;

    render_to_argb(c);

    int win_w = 0, win_h = 0;
    vk_renderer_get_drawable_size(&win_w, &win_h);
    compute_dst_rect(win_w, win_h);

    /* Update 3D Motion-Sickness Comfort & Modern 3D/2D HUD state */
    VkPresentParams vp;
    memset(&vp, 0, sizeof(vp));
    vp.bloom_2d = g_classic_gfx ? false : g_vcfg.bloom_2d;
    vp.zoom_2d  = g_classic_gfx ? 1.0f  : g_zoom_2d;
    int eff_filter = g_classic_gfx ? FILTER_NEAREST : g_vcfg.filter_mode;

    uint16_t is_3d_map = mem_r16(c, 0x0034799Cu); /* _3D_map (1 = 3D, 0 = 2D) */
    uint16_t win3d_w   = mem_r16(c, 0x0034A49Au);
    uint32_t cam_x     = mem_r32(c, 0x0034A480u);
    uint32_t cam_y     = mem_r32(c, 0x0034A484u);
    uint32_t cam_ang   = mem_r32(c, 0x0034A48Cu);
    bool moved  = (cam_x != g_prev_3d_x || cam_y != g_prev_3d_y);
    bool turned = (cam_ang != g_prev_3d_ang);
    g_prev_3d_x = cam_x; g_prev_3d_y = cam_y; g_prev_3d_ang = cam_ang;

    g_in_3d_now     = (is_3d_map != 0 && win3d_w > 0 && (cam_x != 0 || cam_y != 0));
    g_in_3d_explore = (g_in_3d_now && is_in_3d_explore(c));

    if (g_in_3d_now && !g_classic_gfx) {
        vp.in_3d_mode   = true;
        vp.show_compass = g_vcfg.compass_3d;
        vp.yaw_norm     = (float)((cam_ang >> 16) & 0x3FFFu) / 16384.0f;

        if (g_vcfg.comfort_3d) {
            if (!g_vcfg.mouselook_3d && !g_mmb_mouselook && (moved || turned)) {
                int16_t hy = (int16_t)mem_r16(c, 0x0034A492u);
                if (hy > 0 && (g_frame_count & 3u) == 0) mem_w16(c, 0x0034A492u, (uint16_t)(hy - 1));
                else if (hy < 0 && (g_frame_count & 3u) == 0) mem_w16(c, 0x0034A492u, (uint16_t)(hy + 1));
            }
            vp.show_fixation_dot = true;
            float target_vig = turned ? 0.65f : (moved ? 0.38f : 0.0f);
            float rate = (target_vig > g_comfort_vig) ? 0.25f : 0.08f;
            g_comfort_vig += (target_vig - g_comfort_vig) * rate;
            if (g_comfort_vig < 0.005f) g_comfort_vig = 0.0f;
            vp.comfort_vig = g_comfort_vig;
        } else {
            g_comfort_vig = 0.0f;
        }
    } else {
        g_comfort_vig = 0.0f;
        if (!g_in_3d_now) g_pitch_3d = 0;
    }

    /* Reset per-frame UI crop state */
    g_ui_crop_360 = false;

    /* Fullscreen Borderless 3D View: Native-Resolution Vulkan 3D Renderer (default) or Classic 360x192 */
    g_3d_fullscreen_view = (!g_classic_gfx && g_in_3d_explore && g_fb_w == 480 && g_fb_h == 240);
    if (g_3d_fullscreen_view) {
        if (g_vcfg.vulkan_3d) {
            float aspect = (win_h > 0) ? ((float)win_w / (float)win_h) : (16.0f / 9.0f);
            /* Full +-85 degree vertical look in true 3D! */
            float pitch_rad = (float)g_pitch_3d * (1.4835f / 220.0f);
            bool filter_lin = (g_vcfg.filter_mode == FILTER_LINEAR || g_vcfg.filter_mode == FILTER_HD_XBR);
            VkScene3D scene;
            if (albion_3d_build_scene(c, g_palette, pitch_rad, aspect, filter_lin, &scene)) {
                memset(g_3d_hud_buf, 0, sizeof(g_3d_hud_buf));
                render_floating_portraits(c, g_3d_hud_buf, 640, 360, &g_3d_port_x0);
                if (!g_vcfg.headless) {
                    hud_render(g_3d_hud_buf, 640, 360, &g_vcfg, SDL_GetTicks());
                }
                vk_renderer_present_3d(&scene, g_3d_hud_buf, 640, 360, &vp);
                g_last_present_ms = SDL_GetTicks();
                return;
            }
        }

        /* Classic software 3D fallback (or when user toggles 3D ENGINE -> CLASSIC) */
        if (g_pitch_3d >= -94 && g_pitch_3d <= 93) {
            for (int y = 0; y < 192; y++) {
                memcpy(g_3d_full_buf + y * 360, g_argb_buf + y * 480 + 60, 360 * sizeof(uint32_t));
            }
        } else {
            bool down = (g_pitch_3d < -94);
            float t = down ? ((float)(-94 - g_pitch_3d) / 126.0f) : ((float)(g_pitch_3d - 93) / 127.0f);
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            float y_span = 191.0f * (1.0f - 0.65f * t);
            float y_min  = down ? (191.0f - y_span) : 0.0f;
            float x_zoom = 1.0f - 0.42f * t;
            for (int y = 0; y < 192; y++) {
                float v = (float)y / 191.0f;
                float sy = y_min + v * y_span;
                int iy0 = (int)sy;
                int iy1 = (iy0 < 191) ? (iy0 + 1) : 191;
                float fy = sy - (float)iy0;
                float persp = down ? (1.0f + (0.5f - v) * 0.16f * t) : (1.0f + (v - 0.5f) * 0.16f * t);
                float row_scale = x_zoom * persp;
                for (int x = 0; x < 360; x++) {
                    float sx = 179.5f + ((float)x - 179.5f) * row_scale;
                    if (sx < 0.0f) sx = 0.0f;
                    if (sx > 359.0f) sx = 359.0f;
                    int ix0 = (int)sx;
                    int ix1 = (ix0 < 359) ? (ix0 + 1) : 359;
                    float fx = sx - (float)ix0;
                    uint32_t c00 = g_argb_buf[iy0 * 480 + 60 + ix0];
                    uint32_t c10 = g_argb_buf[iy0 * 480 + 60 + ix1];
                    uint32_t c01 = g_argb_buf[iy1 * 480 + 60 + ix0];
                    uint32_t c11 = g_argb_buf[iy1 * 480 + 60 + ix1];
                    g_3d_full_buf[y * 360 + x] = bilerp_argb(c00, c10, c01, c11, fx, fy);
                }
            }
        }
        render_floating_portraits(c, g_3d_full_buf, 360, 192, &g_3d_port_x0);
        if (!g_vcfg.headless) {
            hud_render(g_3d_full_buf, 360, 192, &g_vcfg, SDL_GetTicks());
        }
        vk_renderer_present_2d(g_3d_full_buf, 360, 192,
                               0, 0, win_w, win_h, eff_filter, &vp);
        g_last_present_ms = SDL_GetTicks();
        return;
    }

    /* Modern Borderless 2D Exploration HUD: pure 480x192 2D world (no heavy bottom stone slab)
       + transparent floating party portraits + slim health bars + contextual hover prompts! */
    bool has_2d_win = false;
    bool on_2d_map = is_in_2d_map_screen(c, &has_2d_win);
    g_2d_has_window_mod = has_2d_win;
    g_2d_fullscreen_view = (!g_classic_gfx && !g_in_3d_now && g_fb_w == 480 && g_fb_h == 240 &&
                            on_2d_map && !hud_is_menu_open());
    if (g_2d_fullscreen_view) {
        memcpy(g_2d_full_buf, g_argb_buf, (size_t)(480 * 192) * sizeof(uint32_t));
        if (!g_2d_has_window_mod) {
            render_floating_portraits(c, g_2d_full_buf, 480, 192, &g_2d_port_x0);
            if (g_vcfg.minimap_2d) {
                draw_2d_minimap(c, g_2d_full_buf, 480, 192);
            }
        }
        if (!g_vcfg.headless) {
            hud_render(g_2d_full_buf, 480, 192, &g_vcfg, SDL_GetTicks());
        }
        vk_renderer_present_2d(g_2d_full_buf, 480, 192,
                               0, 0, win_w, win_h, eff_filter, &vp);
        g_last_present_ms = SDL_GetTicks();
        return;
    }

    /* Left-anchored 360x240 modal UI screens (Inventory, Character, Dialogs, Combat, Camp)
       render strictly into [0..359, 0..239] even when the VGA Mode X buffer is 480x240.
       Preserve full 480x240 for widescreen/centered-pillar screens (Title/Main Menu, Riddlemouth,
       Automap, Classic 3D, Classic 2D) and crop only left-anchored modal screens to 360x240 4:3. */
    g_ui_crop_360 = (g_fb_w == 480 && g_fb_h == 240 && is_left_anchored_360_screen(c));

    if (g_ui_crop_360) {
        for (int y = 0; y < 240; y++) {
            memcpy(g_ui_360_buf + y * 360, g_argb_buf + y * 480, 360 * sizeof(uint32_t));
        }
        compute_dst_rect_for(win_w, win_h, 360, 240);
        if (!g_vcfg.headless) {
            hud_render(g_ui_360_buf, 360, 240, &g_vcfg, SDL_GetTicks());
        }
        vk_renderer_present_2d(g_ui_360_buf, 360, 240,
                               g_dst_rect.x, g_dst_rect.y, g_dst_rect.w, g_dst_rect.h,
                               eff_filter, &vp);
        g_last_present_ms = SDL_GetTicks();
        return;
    }

    if (!g_classic_gfx && !g_in_3d_now && g_vcfg.minimap_2d && on_2d_map && !has_2d_win &&
        !hud_is_menu_open() && !hud_is_classic_options_open()) {
        draw_2d_minimap(c, g_argb_buf, g_fb_w, g_fb_h);
    }

    if (!g_vcfg.headless) {
        hud_render(g_argb_buf, g_fb_w, g_fb_h, &g_vcfg, SDL_GetTicks());
    }

    vk_renderer_present_2d(g_argb_buf, g_fb_w, g_fb_h,
                           g_dst_rect.x, g_dst_rect.y, g_dst_rect.w, g_dst_rect.h,
                           eff_filter, &vp);
    g_last_present_ms = SDL_GetTicks();
}

/* VGA memory read/write (0xA0000..0xBFFFF) */
uint8_t vga_mem_read8(CPU *c, uint32_t addr) {
    if (addr >= 0xB8000u) return c->mem[addr];
    uint32_t off = addr - 0xA0000u;
    if (g_is_vesa) {
        uint32_t pos = g_vesa_bank * 65536u + off;
        return (pos < sizeof(g_vesa_fb)) ? g_vesa_fb[pos] : 0;
    }
    bool chain4 = (g_seq[4] & 0x08) != 0;
    if (chain4) {
        return g_vga_planes[off & 3][(off >> 2) & 0xFFFFu];
    }
    int plane = g_gc[4] & 3;
    return g_vga_planes[plane][off & 0xFFFFu];
}

void vga_mem_write8(CPU *c, uint32_t addr, uint8_t val) {
    if (addr >= 0xB8000u) { c->mem[addr] = val; return; }
    uint32_t off = addr - 0xA0000u;
    if (g_is_vesa) {
        uint32_t pos = g_vesa_bank * 65536u + off;
        if (pos < sizeof(g_vesa_fb)) g_vesa_fb[pos] = val;
        return;
    }
    bool chain4 = (g_seq[4] & 0x08) != 0;
    if (chain4) {
        g_vga_planes[off & 3][(off >> 2) & 0xFFFFu] = val;
        return;
    }
    uint8_t mask = g_seq[2] & 0x0Fu;
    for (int p = 0; p < 4; p++) {
        if (mask & (1u << p)) {
            g_vga_planes[p][off & 0xFFFFu] = val;
        }
    }
}

/* Hardware I/O Ports */
uint8_t io_in8(CPU *c, uint16_t port) {
    (void)c;
    switch (port) {
        case 0x0060: return g_last_scancode;
        case 0x0064: return (g_kbd_head != g_kbd_tail) ? 0x01u : 0x00u;
        case 0x03C5: return g_seq[g_seq_idx & 7];
        case 0x03C9: {
            uint8_t v = g_dac_rgb[g_dac_r_idx][g_dac_r_comp];
            if (++g_dac_r_comp == 3) { g_dac_r_comp = 0; g_dac_r_idx++; }
            return v;
        }
        case 0x03CF: return g_gc[g_gc_idx & 15];
        case 0x03D5: return g_crtc[g_crtc_idx & 31];
        case 0x03DA: {
            g_attr_flip = false;
            if (g_vcfg.headless) {
                g_retrace_cnt++;
                if ((g_retrace_cnt & 3u) == 0) {
                    g_latched_start = ((uint16_t)g_crtc[0x0C] << 8) | g_crtc[0x0D];
                    return 0x09u;
                }
                return 0x00u;
            }
            /* Authentic 70 Hz VGA Mode X vertical retrace (scaled cleanly by F5 game_speed) */
            uint64_t period_us = (g_vcfg.game_speed == 1) ? 9523ull : ((g_vcfg.game_speed == 2) ? 7142ull : 14285ull);
            uint64_t now_us = video_monotonic_us();
            uint64_t frame = now_us / period_us;
            uint64_t phase = now_us % period_us;
            if (frame != g_last_vblank_frame && phase < 1500ull) {
                g_last_vblank_frame = frame;
                g_latched_start = ((uint16_t)g_crtc[0x0C] << 8) | g_crtc[0x0D];
                video_present(c);
                return 0x09u;
            }
            if (phase < 1500ull) {
                return 0x09u;
            }
            if (++g_retrace_cnt > 512u) {
                g_retrace_cnt = 0;
                usleep(150);
                cpu_periodic_poll(c);
            }
            return 0x00u;
        }
        default: return 0xFFu;
    }
}

uint16_t io_in16(CPU *c, uint16_t port) {
    return (uint16_t)io_in8(c, port) | ((uint16_t)io_in8(c, (uint16_t)(port + 1)) << 8);
}

uint32_t io_in32(CPU *c, uint16_t port) {
    return (uint32_t)io_in16(c, port) | ((uint32_t)io_in16(c, (uint16_t)(port + 2)) << 16);
}

void io_out8(CPU *c, uint16_t port, uint8_t val) {
    switch (port) {
        case 0x0040:
        case 0x0043:
            pit_io_out8(port, val);
            break;
        case 0x03C0:
            if (!g_attr_flip) g_attr_idx = val;
            g_attr_flip = !g_attr_flip;
            break;
        case 0x03C4: g_seq_idx = val & 7; break;
        case 0x03C5: g_seq[g_seq_idx & 7] = val; break;
        case 0x03C7: g_dac_r_idx = val; g_dac_r_comp = 0; break;
        case 0x03C8: g_dac_w_idx = val; g_dac_w_comp = 0; break;
        case 0x03C9:
            g_dac_rgb[g_dac_w_idx][g_dac_w_comp] = val & 0x3Fu;
            if (++g_dac_w_comp == 3) {
                update_palette_entry(g_dac_w_idx);
                g_dac_w_comp = 0;
                g_dac_w_idx++;
            }
            break;
        case 0x03CE: g_gc_idx = val & 15; break;
        case 0x03CF: g_gc[g_gc_idx & 15] = val; break;
        case 0x03D4: g_crtc_idx = val & 31; break;
        case 0x03D5:
            g_crtc[g_crtc_idx & 31] = val;
            break;
        default: break;
    }
}

void io_out16(CPU *c, uint16_t port, uint16_t val) {
    io_out8(c, port, (uint8_t)(val & 0xFFu));
    io_out8(c, (uint16_t)(port + 1), (uint8_t)(val >> 8));
}

void io_out32(CPU *c, uint16_t port, uint32_t val) {
    io_out16(c, port, (uint16_t)(val & 0xFFFFu));
    io_out16(c, (uint16_t)(port + 2), (uint16_t)(val >> 16));
}

/* BIOS Video & VESA VBE 2.0 INT 10h */
void video_int10(CPU *c, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx,
                 uint32_t *esi, uint32_t *edi, uint16_t *es, uint32_t *eflags) {
    (void)esi; (void)eflags;
    uint16_t ax = (uint16_t)(*eax & 0xFFFFu);
    uint8_t  ah = (uint8_t)(ax >> 8);
    uint8_t  al = (uint8_t)(ax & 0xFFu);

    if (ah == 0x00) { /* Set video mode */
        g_video_mode = al;
        g_is_vesa = false;
        g_use_lfb = false;
        g_seq[4] = 0x0E; /* Chain-4 on by default for Mode 13h */
        g_crtc[0x0C] = 0; g_crtc[0x0D] = 0; g_latched_start = 0;
        if (al == 0x13) { g_fb_w = 320; g_fb_h = 200; }
        else { g_fb_w = 320; g_fb_h = 200; }
        mem_w8(c, 0x0449u, al);
        fprintf(stderr, "[VIDEO] INT 10h Set Mode 0x%02X (%dx%d)\n", al, g_fb_w, g_fb_h);
        return;
    }
    if (ah == 0x0F) { /* Get video mode */
        *eax = (*eax & 0xFFFF0000u) | (80u << 8) | (g_video_mode & 0xFFu);
        *ebx &= 0xFFFF00FFu;
        return;
    }
    if (ah == 0x10) { /* Palette / DAC BIOS calls */
        if (al == 0x10) { /* Set individual DAC register */
            uint8_t idx = (uint8_t)(*ebx & 0xFFu);
            g_dac_rgb[idx][0] = (uint8_t)((*edx >> 8) & 0x3Fu);
            g_dac_rgb[idx][1] = (uint8_t)((*ecx >> 8) & 0x3Fu);
            g_dac_rgb[idx][2] = (uint8_t)(*ecx & 0x3Fu);
            update_palette_entry(idx);
        } else if (al == 0x12) { /* Set block of DAC registers */
            uint32_t start = *ebx & 0xFFu;
            uint32_t cnt = *ecx & 0xFFFFu;
            uint32_t ptr = ((uint32_t)(*es) << 4) + (*edx & 0xFFFFu);
            for (uint32_t i = 0; i < cnt && start + i < 256; i++) {
                g_dac_rgb[start + i][0] = mem_r8(c, ptr + i * 3u) & 0x3Fu;
                g_dac_rgb[start + i][1] = mem_r8(c, ptr + i * 3u + 1u) & 0x3Fu;
                g_dac_rgb[start + i][2] = mem_r8(c, ptr + i * 3u + 2u) & 0x3Fu;
                update_palette_entry((int)(start + i));
            }
        }
        return;
    }
    if (ah == 0x4F) { /* VESA VBE 2.0 */
        uint32_t es_base = (*es == 0x0180u || *es == 0x0188u) ? 0u : ((uint32_t)(*es) << 4);
        uint32_t ptr = es_base + (*edi & 0xFFFFu);
        if (al == 0x00) { /* Get VBE Controller Info */
            memcpy(c->mem + ptr, "VESA", 4);
            mem_w16(c, ptr + 4, 0x0200u); /* VBE 2.0 */
            /* Mode list right at ptr + 256 */
            uint16_t modes[] = {0x0100, 0x0101, 0x0103, 0x0105, 0xFFFF};
            for (int i = 0; i < 5; i++) mem_w16(c, ptr + 256u + (uint32_t)i * 2u, modes[i]);
            mem_w16(c, ptr + 14, (uint16_t)((*edi & 0xFFFFu) + 256u));
            mem_w16(c, ptr + 16, *es);
            mem_w16(c, ptr + 18, 64u); /* 4 MiB VRAM (in 64 KiB blocks) */
            *eax = (*eax & 0xFFFF0000u) | 0x004Fu;
            return;
        }
        if (al == 0x01) { /* Get VBE Mode Info */
            uint16_t mode = (uint16_t)(*ecx & 0x3FFFu);
            int w = 640, h = 480;
            if (mode == 0x100) {
                if (g_vcfg.widescreen) { w = 480; h = 240; }
                else { w = 640; h = 400; }
            }
            else if (mode == 0x101) { w = 640; h = 480; }
            else if (mode == 0x103) { w = 800; h = 600; }
            else if (mode == 0x105) { w = 1024; h = 768; }
            else { *eax = (*eax & 0xFFFF0000u) | 0x014Fu; return; }
            memset(c->mem + ptr, 0, 256);
            mem_w16(c, ptr + 0x00, 0x009Bu); /* supported, color, graphics, LFB */
            mem_w8(c,  ptr + 0x02, 0x07u);
            mem_w16(c, ptr + 0x04, 64u);     /* 64 KB granularity */
            mem_w16(c, ptr + 0x06, 64u);     /* 64 KB window size */
            mem_w16(c, ptr + 0x08, 0xA000u);
            mem_w16(c, ptr + 0x10, (uint16_t)w);
            mem_w16(c, ptr + 0x12, (uint16_t)w);
            mem_w16(c, ptr + 0x14, (uint16_t)h);
            mem_w8(c,  ptr + 0x19, 8u);      /* 8 bpp */
            mem_w8(c,  ptr + 0x1B, 4u);      /* packed pixel */
            mem_w32(c, ptr + 0x28, LFB_GUEST_ADDR);
            *eax = (*eax & 0xFFFF0000u) | 0x004Fu;
            return;
        }
        if (al == 0x02) { /* Set VBE Mode */
            uint16_t mode = (uint16_t)(*ebx & 0x3FFFu);
            g_use_lfb = (*ebx & 0x4000u) != 0;
            g_is_vesa = true;
            g_video_mode = mode;
            g_vesa_bank = 0;
            if (mode == 0x100) {
                if (g_vcfg.widescreen) { g_fb_w = 480; g_fb_h = 240; }
                else { g_fb_w = 640; g_fb_h = 400; }
            }
            else if (mode == 0x101) { g_fb_w = 640; g_fb_h = 480; }
            else if (mode == 0x103) { g_fb_w = 800; g_fb_h = 600; }
            else if (mode == 0x105) { g_fb_w = 1024; g_fb_h = 768; }
            else { g_fb_w = 640; g_fb_h = 480; }
            fprintf(stderr, "[VIDEO] VESA Set Mode 0x%03X (%dx%d, lfb=%d)\n", mode, g_fb_w, g_fb_h, g_use_lfb);
            *eax = (*eax & 0xFFFF0000u) | 0x004Fu;
            return;
        }
        if (al == 0x05) { /* VBE Display Window Control (bank switch) */
            if ((*ebx & 0xFF00u) == 0) g_vesa_bank = *edx & 0xFFFFu;
            else *edx = g_vesa_bank;
            *eax = (*eax & 0xFFFF0000u) | 0x004Fu;
            return;
        }
        *eax = (*eax & 0xFFFF0000u) | 0x004Fu;
    }
}

/* ---- Keyboard & Mouse ---- */
void kbd_push_key(uint8_t scancode, uint8_t ascii) {
    g_last_scancode = scancode;
    int nxt = (g_kbd_tail + 1) % KBD_BUF_SIZE;
    if (nxt != g_kbd_head) {
        g_kbd_buf[g_kbd_tail] = ((uint16_t)scancode << 8) | ascii;
        g_kbd_tail = nxt;
    }
}

void kbd_int16(CPU *c, uint32_t *eax, uint32_t *eflags) {
    uint8_t ah = (uint8_t)((*eax >> 8) & 0xFFu);
    if (ah == 0x00 || ah == 0x10) { /* Blocking read key */
        while (g_kbd_head == g_kbd_tail && c->running) {
            video_poll_events(c);
            if (!g_vcfg.headless) SDL_Delay(5);
            else break;
        }
        if (g_kbd_head != g_kbd_tail) {
            *eax = (*eax & 0xFFFF0000u) | g_kbd_buf[g_kbd_head];
            g_kbd_head = (g_kbd_head + 1) % KBD_BUF_SIZE;
        }
    } else if (ah == 0x01 || ah == 0x11) { /* Peek key */
        if (g_kbd_head != g_kbd_tail) {
            *eax = (*eax & 0xFFFF0000u) | g_kbd_buf[g_kbd_head];
            *eflags &= ~FLAG_ZF;
        } else {
            *eflags |= FLAG_ZF;
        }
    } else if (ah == 0x02 || ah == 0x12) { /* Shift flags */
        *eax &= 0xFFFFFF00u;
    }
}

void mouse_set_state(int x, int y, uint16_t buttons) {
    g_mouse_mickey_x += x - g_mouse_x;
    g_mouse_mickey_y += y - g_mouse_y;
    g_mouse_x = x;
    g_mouse_y = y;
    g_mouse_buttons = buttons;
}

void mouse_get_screen_dims(int *w, int *h) {
    *w = g_fb_w;
    *h = g_fb_h;
}

void mouse_int33(CPU *c, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx) {
    uint16_t ax = (uint16_t)(*eax & 0xFFFFu);
    switch (ax) {
        case 0x0000: /* Reset mouse */
            g_mouse_cb_addr = 0;
            g_mouse_cb_mask = 0;
            *eax = 0xFFFFu;
            *ebx = 2u; /* 2-button mouse */
            break;
        case 0x0003: /* Get position & button status */
            *ebx = g_mouse_buttons;
            *ecx = (uint32_t)g_mouse_x;
            *edx = (uint32_t)g_mouse_y;
            break;
        case 0x0004: /* Set position */
            g_mouse_x = (int)(*ecx & 0xFFFFu);
            g_mouse_y = (int)(*edx & 0xFFFFu);
            break;
        case 0x0007: /* Set horizontal range */
            g_mouse_min_x = (int)(*ecx & 0xFFFFu);
            g_mouse_max_x = (int)(*edx & 0xFFFFu);
            break;
        case 0x0008: /* Set vertical range */
            g_mouse_min_y = (int)(*ecx & 0xFFFFu);
            g_mouse_max_y = (int)(*edx & 0xFFFFu);
            break;
        case 0x000B: /* Read motion counters */
            *ecx = (uint32_t)(int16_t)g_mouse_mickey_x;
            *edx = (uint32_t)(int16_t)g_mouse_mickey_y;
            g_mouse_mickey_x = 0;
            g_mouse_mickey_y = 0;
            break;
        case 0x000C: /* Set interrupt subroutine (CX=mask, ES:EDX=handler) */
            g_mouse_cb_mask = (uint16_t)(*ecx & 0xFFFFu);
            g_mouse_cb_addr = *edx;
            fprintf(stderr, "[MOUSE] Installed callback at 0x%08X (mask=0x%04X)\n",
                    g_mouse_cb_addr, g_mouse_cb_mask);
            break;
        case 0x0014: { /* Swap interrupt subroutine */
            uint16_t old_mask = g_mouse_cb_mask;
            uint32_t old_addr = g_mouse_cb_addr;
            g_mouse_cb_mask = (uint16_t)(*ecx & 0xFFFFu);
            g_mouse_cb_addr = *edx;
            *ecx = old_mask;
            *edx = old_addr;
            break;
        }
        default:
            (void)c;
            break;
    }
}

static uint8_t sdl_to_dos_scancode(SDL_Keycode sym) {
    switch (sym) {
        case SDLK_ESCAPE: return 0x01;
        case SDLK_1: return 0x02; case SDLK_2: return 0x03; case SDLK_3: return 0x04;
        case SDLK_4: return 0x05; case SDLK_5: return 0x06; case SDLK_6: return 0x07;
        case SDLK_7: return 0x08; case SDLK_8: return 0x09; case SDLK_9: return 0x0A;
        case SDLK_0: return 0x0B; case SDLK_MINUS: return 0x0C; case SDLK_EQUALS: return 0x0D;
        case SDLK_BACKSPACE: return 0x0E; case SDLK_TAB: return 0x0F;
        case SDLK_q: return 0x10; case SDLK_w: return 0x11; case SDLK_e: return 0x12;
        case SDLK_r: return 0x13; case SDLK_t: return 0x14; case SDLK_y: return 0x15;
        case SDLK_u: return 0x16; case SDLK_i: return 0x17; case SDLK_o: return 0x18;
        case SDLK_p: return 0x19; case SDLK_LEFTBRACKET: return 0x1A; case SDLK_RIGHTBRACKET: return 0x1B;
        case SDLK_RETURN: case SDLK_KP_ENTER: return 0x1C;
        case SDLK_LCTRL: case SDLK_RCTRL: return 0x1D;
        case SDLK_a: return 0x1E; case SDLK_s: return 0x1F; case SDLK_d: return 0x20;
        case SDLK_f: return 0x21; case SDLK_g: return 0x22; case SDLK_h: return 0x23;
        case SDLK_j: return 0x24; case SDLK_k: return 0x25; case SDLK_l: return 0x26;
        case SDLK_SEMICOLON: return 0x27; case SDLK_QUOTE: return 0x28; case SDLK_BACKQUOTE: return 0x29;
        case SDLK_LSHIFT: return 0x2A; case SDLK_BACKSLASH: return 0x2B;
        case SDLK_z: return 0x2C; case SDLK_x: return 0x2D; case SDLK_c: return 0x2E;
        case SDLK_v: return 0x2F; case SDLK_b: return 0x30; case SDLK_n: return 0x31;
        case SDLK_m: return 0x32; case SDLK_COMMA: return 0x33; case SDLK_PERIOD: return 0x34;
        case SDLK_SLASH: return 0x35; case SDLK_RSHIFT: return 0x36;
        case SDLK_LALT: case SDLK_RALT: return 0x38;
        case SDLK_SPACE: return 0x39;
        case SDLK_F1: return 0x3B; case SDLK_F2: return 0x3C; case SDLK_F3: return 0x3D;
        case SDLK_F4: return 0x3E; case SDLK_F5: return 0x3F; case SDLK_F6: return 0x40;
        case SDLK_F7: return 0x41; case SDLK_F8: return 0x42;
        case SDLK_HOME: return 0x47; case SDLK_UP: return 0x48; case SDLK_PAGEUP: return 0x49;
        case SDLK_LEFT: return 0x4B; case SDLK_RIGHT: return 0x4D;
        case SDLK_END: return 0x4F; case SDLK_DOWN: return 0x50; case SDLK_PAGEDOWN: return 0x51;
        case SDLK_INSERT: return 0x52; case SDLK_DELETE: return 0x53;
        default: return 0;
    }
}

static void pad_send_key(CPU *c, uint8_t sc, uint8_t ascii, bool down) {
    if (sc < 128u) mem_w8(c, 0x0033FF24u + sc, down ? 1u : 0u);
    if (down) {
        kbd_push_key(sc, ascii);
        cpu_invoke_irq(c, 0x09u);
    } else {
        g_last_scancode = (uint8_t)(sc | 0x80u);
        cpu_invoke_irq(c, 0x09u);
    }
}

static void pad_move_cursor(CPU *c, int gx, int gy) {
    if (gx < 0) gx = 0;
    if (gx >= g_fb_w) gx = g_fb_w - 1;
    if (gy < 0) gy = 0;
    if (gy >= g_fb_h) gy = g_fb_h - 1;
    int dx = gx - g_mouse_x, dy = gy - g_mouse_y;
    g_mouse_total_mx += dx;
    g_mouse_total_my += dy;
    mouse_set_state(gx, gy, g_mouse_buttons);
    hud_set_mouse_pos(gx, gy);
    if (g_mouse_cb_addr && (0x01u & g_mouse_cb_mask)) {
        mem_w32(c, 0x0038361Cu, 0u);
        mem_w32(c, 0x00383620u, (uint32_t)(g_fb_w - 1));
        mem_w32(c, 0x00383614u, 0u);
        mem_w32(c, 0x00383618u, (uint32_t)(g_fb_h - 1));
        mem_w32(c, 0x00383608u, (uint32_t)(gx - dx));
        mem_w32(c, 0x00383604u, (uint32_t)(gy - dy));
        cpu_invoke_far_cb(c, g_mouse_cb_addr, 0x01u, (uint32_t)g_mouse_buttons,
                          (uint32_t)gx, (uint32_t)gy,
                          (uint32_t)(uint16_t)(int16_t)g_mouse_total_mx,
                          (uint32_t)(uint16_t)(int16_t)g_mouse_total_my);
    }
}

static void pad_send_click(CPU *c, int gx, int gy, uint16_t btn_mask) {
    pad_move_cursor(c, gx, gy);
    if (!g_mouse_cb_addr) return;
    uint16_t down_cond = (btn_mask & 1u) ? 0x02u : 0x08u;
    uint16_t up_cond   = (btn_mask & 1u) ? 0x04u : 0x10u;
    mouse_set_state(gx, gy, btn_mask);
    if (down_cond & g_mouse_cb_mask) {
        cpu_invoke_far_cb(c, g_mouse_cb_addr, (uint32_t)down_cond, (uint32_t)btn_mask,
                          (uint32_t)gx, (uint32_t)gy,
                          (uint32_t)(uint16_t)(int16_t)g_mouse_total_mx,
                          (uint32_t)(uint16_t)(int16_t)g_mouse_total_my);
    }
    mouse_set_state(gx, gy, 0u);
    if (up_cond & g_mouse_cb_mask) {
        cpu_invoke_far_cb(c, g_mouse_cb_addr, (uint32_t)up_cond, 0u,
                          (uint32_t)gx, (uint32_t)gy,
                          (uint32_t)(uint16_t)(int16_t)g_mouse_total_mx,
                          (uint32_t)(uint16_t)(int16_t)g_mouse_total_my);
    }
}

static void pad_toggle_classic_gfx(void) {
    g_classic_gfx = !g_classic_gfx;
    hud_show_toast(g_classic_gfx ? "GRAPHICS: ORIGINAL 1995 ALBION" : "GRAPHICS: MODERN VULKAN HD");
}

static void pad_hud_click(int gx, int gy) {
    hud_handle_click(gx, gy, &g_vcfg, g_window);
}

static void clean_exit_now(void) {
    tts_shutdown();
    audio_shutdown();
    video_shutdown();
    dos_shutdown();
    exit(0);
}

void video_poll_events(CPU *c) {
    if (!c->running) return;
    if (g_vcfg.headless) {
        video_present(c);
        return;
    }
    uint32_t now = SDL_GetTicks();
    if (now - g_last_present_ms >= 33u) {
        g_latched_start = ((uint16_t)g_crtc[0x0C] << 8) | g_crtc[0x0D];
        video_present(c);
    }

    /* Auto-capture mouse in 3D exploration when mouselook is on; auto-release in 2D, menus, dialogs, combat */
    static bool s_rel_captured = false;
    bool in_3d_explore = is_in_3d_explore(c);
    bool want_capture = (in_3d_explore && (g_vcfg.mouselook_3d || g_mmb_mouselook));
    if (want_capture != s_rel_captured) {
        s_rel_captured = want_capture;
        SDL_SetWindowGrab(g_window, want_capture ? SDL_TRUE : SDL_FALSE);
        SDL_SetRelativeMouseMode(want_capture ? SDL_TRUE : SDL_FALSE);
        SDL_ShowCursor(SDL_DISABLE);
        /* Hide Albion's internal 2D software mouse cursor (0x38369A = Mouse_hidden counter) while captured in 3D */
        mem_w16(c, 0x0038369Au, want_capture ? 100u : 0u);
        g_yaw_accum = 0.0f;
        g_pitch_accum = 0.0f;
    }
    if (want_capture) {
        /* Keep Albion's internal mouse coords inside the 3D viewport (center) so Customkeys_3D
           receives WASD/arrow keyboard events, while keeping the software cursor hidden. */
        mem_w16(c, 0x0038369Au, 100u);
        mem_w32(c, 0x00383608u, (uint32_t)(g_fb_w / 2));
        mem_w32(c, 0x00383604u, 96u);
    }

    bool in_2d_explore_now = is_in_2d_explore(c);
    GamepadHooks pad_hooks = {
        .in_3d_explore = in_3d_explore,
        .in_2d_explore = in_2d_explore_now,
        .in_modern_menu = hud_is_menu_open(),
        .in_classic_options = hud_is_classic_options_open(),
        .fb_w = g_fb_w,
        .fb_h = g_fb_h,
        .mouse_sens = g_vcfg.mouse_sens,
        .apply_3d_yaw = apply_3d_yaw_delta,
        .apply_3d_pitch = apply_3d_pitch_delta,
        .send_key = pad_send_key,
        .send_click = pad_send_click,
        .move_cursor = pad_move_cursor,
        .toggle_classic_gfx = pad_toggle_classic_gfx,
        .hud_click = pad_hud_click
    };

    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_CONTROLLERDEVICEADDED || ev.type == SDL_CONTROLLERDEVICEREMOVED ||
            ev.type == SDL_CONTROLLERBUTTONDOWN || ev.type == SDL_CONTROLLERBUTTONUP) {
            gamepad_handle_event(c, &ev, &pad_hooks);
            continue;
        }
        if (ev.type == SDL_KEYDOWN || ev.type == SDL_MOUSEMOTION || ev.type == SDL_MOUSEBUTTONDOWN) {
            gamepad_notify_kbm_activity();
        }
        if (ev.type == SDL_QUIT ||
            (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE)) {
            c->running = false;
            clean_exit_now();
        } else if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
            if (want_capture) {
                SDL_SetWindowGrab(g_window, SDL_TRUE);
                SDL_SetRelativeMouseMode(SDL_TRUE);
                SDL_ShowCursor(SDL_DISABLE);
            }
        } else if (ev.type == SDL_KEYDOWN) {
            SDL_Keycode sym = ev.key.keysym.sym;
            SDL_Keymod mod = ev.key.keysym.mod;
            if ((sym == SDLK_F4 && (mod & KMOD_ALT)) ||
                (sym == SDLK_q && (mod & KMOD_CTRL))) {
                c->running = false;
                clean_exit_now();
            } else if (sym == SDLK_PRINTSCREEN || (sym == SDLK_p && (mod & KMOD_CTRL))) {
                char spath[600];
                if (g_argb_buf && hud_save_screenshot(g_argb_buf, g_fb_w, g_fb_h, spath, sizeof(spath))) {
                    hud_show_toast("SCREENSHOT SAVED TO PICTURES/ALBION");
                }
            } else if (sym == SDLK_F12) {
                hud_toggle_help();
            } else if (sym == SDLK_F11) {
                g_vcfg.fullscreen = !g_vcfg.fullscreen;
                SDL_SetWindowFullscreen(g_window, g_vcfg.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                config_save(&g_vcfg);
                hud_show_toast(g_vcfg.fullscreen ? "FULLSCREEN: ON" : "FULLSCREEN: OFF");
            } else if (sym == SDLK_F10 || sym == SDLK_BACKQUOTE) {
                g_classic_gfx = !g_classic_gfx;
                hud_show_toast(g_classic_gfx ? "GRAPHICS: ORIGINAL 1995 ALBION" : "GRAPHICS: MODERN VULKAN HD");
            } else if (sym == SDLK_F1) {
                static const char *spnames[] = {"GAME SPEED: 1.0X", "GAME SPEED: 1.5X", "GAME SPEED: 2.0X"};
                g_vcfg.game_speed = (g_vcfg.game_speed + 1) % 3;
                dos_set_speed_mode(g_vcfg.game_speed);
                config_save(&g_vcfg);
                hud_show_toast(spnames[g_vcfg.game_speed]);
            } else if (sym == SDLK_F2) {
                static const char *fnames[] = {
                    "FILTER: NEAREST", "FILTER: LINEAR", "FILTER: SHARP",
                    "FILTER: CRT TRINITRON", "FILTER: CRT FLAT PVM", "FILTER: CRT SHADOW",
                    "FILTER: HD PIXEL (XBR)"
                };
                g_vcfg.filter_mode = (g_vcfg.filter_mode + 1) % FILTER_COUNT;
                config_save(&g_vcfg);
                hud_show_toast(fnames[g_vcfg.filter_mode]);
            } else if (sym == SDLK_F3) {
                g_vcfg.tts_enabled = !g_vcfg.tts_enabled;
                tts_set_enabled(g_vcfg.tts_enabled);
                config_save(&g_vcfg);
                hud_show_toast(g_vcfg.tts_enabled ? "TTS SPEECH: ON" : "TTS SPEECH: OFF");
            } else if (sym == SDLK_F4 && !(mod & KMOD_ALT)) {
                audio_toggle_mute();
                hud_show_toast(audio_is_muted() ? "AUDIO: MUTED" : "AUDIO: UNMUTED");
            } else if (sym == SDLK_F5) {
                if (mod & KMOD_SHIFT) {
                    hud_request_quickload();
                } else {
                    hud_request_quicksave();
                }
            } else if (sym == SDLK_F6 || (sym == SDLK_TAB && in_3d_explore)) {
                g_vcfg.mouselook_3d = !g_vcfg.mouselook_3d;
                hud_show_toast(g_vcfg.mouselook_3d ? "3D MOUSELOOK: ON (TAB/F6 TO RELEASE)" : "3D MOUSELOOK: OFF (TAB/F6 TO CAPTURE)");
            } else if (sym == SDLK_F7) {
                g_vcfg.snap_turn_3d = !g_vcfg.snap_turn_3d;
                config_save(&g_vcfg);
                hud_show_toast(g_vcfg.snap_turn_3d ? "3D SNAP-TURN (30 DEG): ON" : "3D SNAP-TURN: OFF");
            } else if (sym == SDLK_F8) {
                g_vcfg.comfort_3d = !g_vcfg.comfort_3d;
                config_save(&g_vcfg);
                hud_show_toast(g_vcfg.comfort_3d ? "3D COMFORT MODE: ON" : "3D COMFORT MODE: OFF");
            } else if (sym == SDLK_F9) {
                hud_request_quickload();
            } else {
                /* Modern 3D Controls: WASD (A/D = strafe left/right), Q/E = turn, Arrows = move/turn */
                if (in_3d_explore && g_vcfg.snap_turn_3d &&
                    (sym == SDLK_LEFT || sym == SDLK_RIGHT || sym == SDLK_q || sym == SDLK_e)) {
                    uint32_t tnow = SDL_GetTicks();
                    if (tnow - g_last_snap_ms >= 180u) {
                        g_last_snap_ms = tnow;
                        /* 30 degrees = 16384 / 12 = 1365 units */
                        int32_t dir = (sym == SDLK_LEFT || sym == SDLK_q) ? 1365 : -1365;
                        apply_3d_yaw_delta(c, dir);
                    }
                    continue;
                }
                bool want_strafe = false;
                bool in_2d_explore = is_in_2d_explore(c);
                SDL_Keycode mapped = sym;
                if (in_3d_explore) {
                    if (sym == SDLK_w)      mapped = SDLK_UP;
                    else if (sym == SDLK_s) mapped = SDLK_DOWN;
                    else if (sym == SDLK_a) { mapped = SDLK_LEFT;  want_strafe = true; g_strafe_a_held = true; }
                    else if (sym == SDLK_d) { mapped = SDLK_RIGHT; want_strafe = true; g_strafe_d_held = true; }
                    else if (sym == SDLK_q) mapped = SDLK_LEFT;
                    else if (sym == SDLK_e) mapped = SDLK_RIGHT;
                    if (ev.key.repeat &&
                        (mapped == SDLK_UP || mapped == SDLK_DOWN || mapped == SDLK_LEFT || mapped == SDLK_RIGHT)) {
                        continue;
                    }
                } else if (in_2d_explore) {
                    /* Modern 2D WASD movement alongside mouse click-to-move */
                    if (sym == SDLK_w)      mapped = SDLK_UP;
                    else if (sym == SDLK_s) mapped = SDLK_DOWN;
                    else if (sym == SDLK_a) mapped = SDLK_LEFT;
                    else if (sym == SDLK_d) mapped = SDLK_RIGHT;
                }
                if (want_strafe) {
                    /* Hold Alt (0x38) directly in Albion's key-state table (read by SYSTEM_GetKeyFlags 0x289EB0) */
                    mem_w8(c, 0x0033FF24u + 0x38u, 1u);
                }
                uint8_t sc = sdl_to_dos_scancode(mapped);
                if (sc < 128u) mem_w8(c, 0x0033FF24u + sc, 1u);
                uint8_t ascii = (mapped >= 0 && mapped < 128) ? (uint8_t)mapped : 0;
                kbd_push_key(sc, ascii);
                cpu_invoke_irq(c, 0x09u);
            }
        } else if (ev.type == SDL_KEYUP) {
            bool was_strafe = false;
            bool in_2d_explore = is_in_2d_explore(c);
            SDL_Keycode mapped = ev.key.keysym.sym;
            if (in_3d_explore || g_strafe_a_held || g_strafe_d_held) {
                if (mapped == SDLK_w)      mapped = SDLK_UP;
                else if (mapped == SDLK_s) mapped = SDLK_DOWN;
                else if (mapped == SDLK_a) { mapped = SDLK_LEFT;  was_strafe = true; g_strafe_a_held = false; }
                else if (mapped == SDLK_d) { mapped = SDLK_RIGHT; was_strafe = true; g_strafe_d_held = false; }
                else if (mapped == SDLK_q) mapped = SDLK_LEFT;
                else if (mapped == SDLK_e) mapped = SDLK_RIGHT;
            } else if (in_2d_explore) {
                if (mapped == SDLK_w)      mapped = SDLK_UP;
                else if (mapped == SDLK_s) mapped = SDLK_DOWN;
                else if (mapped == SDLK_a) mapped = SDLK_LEFT;
                else if (mapped == SDLK_d) mapped = SDLK_RIGHT;
            }
            uint8_t sc = sdl_to_dos_scancode(mapped);
            if (sc < 128u) mem_w8(c, 0x0033FF24u + sc, 0u);
            g_last_scancode = (uint8_t)(sc | 0x80u);
            cpu_invoke_irq(c, 0x09u);
            if (was_strafe && !g_strafe_a_held && !g_strafe_d_held) {
                mem_w8(c, 0x0033FF24u + 0x38u, 0u);
            }
        } else if (ev.type == SDL_MOUSEWHEEL) {
            bool in_2d_explore = is_in_2d_explore(c);
            if (in_2d_explore) {
                /* 2D map camera zoom (1.0x .. 1.8x) */
                g_zoom_2d += (ev.wheel.y > 0) ? 0.2f : -0.2f;
                if (g_zoom_2d < 1.0f) g_zoom_2d = 1.0f;
                if (g_zoom_2d > 1.8f) g_zoom_2d = 1.8f;
                char msg[32];
                snprintf(msg, sizeof(msg), "2D ZOOM: %.1fX", g_zoom_2d);
                hud_show_toast(msg);
            } else {
                /* Mouse wheel scrolls dialogue/inventory/spell lists via Up/Down arrow pulse */
                uint8_t sc = (ev.wheel.y > 0) ? 0x48u : 0x50u;
                kbd_push_key(sc, 0);
                cpu_invoke_irq(c, 0x09u);
                g_last_scancode = (uint8_t)(sc | 0x80u);
                cpu_invoke_irq(c, 0x09u);
            }
        } else if (ev.type == SDL_MOUSEMOTION || ev.type == SDL_MOUSEBUTTONDOWN || ev.type == SDL_MOUSEBUTTONUP) {
            if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_MIDDLE) {
                g_mmb_mouselook = true;
            } else if (ev.type == SDL_MOUSEBUTTONUP && ev.button.button == SDL_BUTTON_MIDDLE) {
                g_mmb_mouselook = false;
            }
            if (want_capture && ev.type == SDL_MOUSEMOTION) {
                /* 1:1 visual X/Y sensitivity (4.5 yaw-units : 0.55 horizon-px = ~8.2:1 matching 3D FOV)
                   scaled by user-configurable mouse_sens (0.5x .. 2.0x) */
                static const float kSens[5] = { 0.50f, 0.75f, 1.00f, 1.50f, 2.00f };
                float sens = kSens[g_vcfg.mouse_sens % 5];
                g_yaw_accum   += -(float)ev.motion.xrel * 4.5f * sens;
                g_pitch_accum += -(float)ev.motion.yrel * 0.55f * sens;
                int32_t dyaw = (int32_t)g_yaw_accum;
                int32_t dpitch = (int32_t)g_pitch_accum;
                if (dyaw != 0) {
                    g_yaw_accum -= (float)dyaw;
                    apply_3d_yaw_delta(c, dyaw);
                }
                if (dpitch != 0) {
                    g_pitch_accum -= (float)dpitch;
                    apply_3d_pitch_delta(c, dpitch);
                }
                continue;
            }
            int mx, my;
            Uint32 b = SDL_GetMouseState(&mx, &my);
            uint16_t dos_b = 0;
            if (b & SDL_BUTTON(SDL_BUTTON_LEFT))  dos_b |= 1u;
            if (b & SDL_BUTTON(SDL_BUTTON_RIGHT)) dos_b |= 2u;
            if (b & SDL_BUTTON(SDL_BUTTON_MIDDLE)) dos_b |= 4u;

            int gx = g_mouse_x, gy = g_mouse_y;
            if (want_capture) {
                /* In captured 3D mouselook, clicks interact with whatever is under the center crosshair */
                gx = g_fb_w / 2;
                gy = 96;
            } else if (g_3d_fullscreen_view) {
                /* Map fullscreen 3D click back to Albion's 480x240 coordinates (including floating bottom-center portraits!) */
                int win_w = 0, win_h = 0;
                SDL_GetWindowSize(g_window, &win_w, &win_h);
                int hud_w = g_vcfg.vulkan_3d ? 640 : 360;
                int hud_h = g_vcfg.vulkan_3d ? 360 : 192;
                int fx = (win_w > 0) ? (mx * hud_w / win_w) : (hud_w / 2);
                int fy = (win_h > 0) ? (my * hud_h / win_h) : (hud_h / 2);
                int pw = (hud_h <= 200) ? 22 : 34;
                int step = (hud_h <= 200) ? 27 : 42;
                int py_min = (hud_h <= 200) ? (hud_h - 32) : (hud_h - 46);
                bool hit_port = false;
                if (g_3d_port_count > 0 && fy >= py_min && fy < hud_h) {
                    for (int idx = 0; idx < g_3d_port_count; idx++) {
                        int px0 = g_3d_port_x0 + idx * step;
                        if (fx >= px0 && fx < px0 + pw) {
                            gx = 4 + g_3d_port_slots[idx] * 28 + 17;
                            gy = 215;
                            hit_port = true;
                            break;
                        }
                    }
                }
                if (!hit_port) {
                    gx = (win_w > 0) ? (mx * 360 / win_w + 60) : 240;
                    gy = (win_h > 0) ? (my * 192 / win_h) : 96;
                }
            } else if (g_2d_fullscreen_view) {
                /* Map fullscreen 480x192 modern 2D click back to Albion's 480x240 coords (including floating portraits!) */
                int win_w = 0, win_h = 0;
                SDL_GetWindowSize(g_window, &win_w, &win_h);
                int fx = (win_w > 0) ? (mx * 480 / win_w) : 240;
                int fy = (win_h > 0) ? (my * 192 / win_h) : 96;
                bool hit_port = false;
                if (!g_2d_has_window_mod && g_3d_port_count > 0 && fy >= 160 && fy < 192) {
                    for (int idx = 0; idx < g_3d_port_count; idx++) {
                        int px0 = g_2d_port_x0 + idx * 27;
                        if (fx >= px0 && fx < px0 + 22) {
                            gx = 4 + g_3d_port_slots[idx] * 28 + 17;
                            gy = 215;
                            hit_port = true;
                            break;
                        }
                    }
                }
                if (!hit_port) {
                    gx = fx;
                    gy = fy;
                }
            } else if (g_dst_rect.w > 0 && g_dst_rect.h > 0) {
                /* Scale mouse coords from SDL logical window space to Vulkan drawable pixels (for 4K / HiDPI) */
                int win_w = 0, win_h = 0, draw_w = 0, draw_h = 0;
                SDL_GetWindowSize(g_window, &win_w, &win_h);
                vk_renderer_get_drawable_size(&draw_w, &draw_h);
                int dmx = (win_w > 0 && draw_w > 0) ? (mx * draw_w / win_w) : mx;
                int dmy = (win_h > 0 && draw_h > 0) ? (my * draw_h / win_h) : my;
                int src_w = g_ui_crop_360 ? 360 : g_fb_w;
                int src_h = g_ui_crop_360 ? 240 : g_fb_h;
                gx = (dmx - g_dst_rect.x) * src_w / g_dst_rect.w;
                gy = (dmy - g_dst_rect.y) * src_h / g_dst_rect.h;
                if (g_ui_crop_360) {
                    if (gx >= 360) gx = 359;
                    if (gy >= 240) gy = 239;
                }
            }
            if (gx < 0) gx = 0;
            if (gx >= g_fb_w) gx = g_fb_w - 1;
            if (gy < 0) gy = 0;
            if (gy >= g_fb_h) gy = g_fb_h - 1;

            hud_set_mouse_pos(gx, gy);
            if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
                if (hud_handle_click(gx, gy, &g_vcfg, g_window)) {
                    continue;
                }
            }
            if (hud_is_menu_open()) {
                continue;
            }

            uint16_t cond = 0;
            int dx = gx - g_mouse_x;
            int dy = gy - g_mouse_y;
            if (dx != 0 || dy != 0) cond |= 0x01u;
            if ((dos_b & 1u) && !(g_mouse_buttons & 1u)) cond |= 0x02u;
            if (!(dos_b & 1u) && (g_mouse_buttons & 1u)) cond |= 0x04u;
            if ((dos_b & 2u) && !(g_mouse_buttons & 2u)) cond |= 0x08u;
            if (!(dos_b & 2u) && (g_mouse_buttons & 2u)) cond |= 0x10u;
            if ((dos_b & 4u) && !(g_mouse_buttons & 4u)) cond |= 0x20u;
            if (!(dos_b & 4u) && (g_mouse_buttons & 4u)) cond |= 0x40u;

            g_mouse_total_mx += dx;
            g_mouse_total_my += dy;
            mouse_set_state(gx, gy, dos_b);

            if (g_mouse_cb_addr && (cond & g_mouse_cb_mask)) {
                /* Keep cursor free across the entire screen at all times (override DOS Push_MA box confinement)
                   and keep Albion's internal cursor synced 1:1 with the host mouse position. */
                mem_w32(c, 0x0038361Cu, 0u);
                mem_w32(c, 0x00383620u, (uint32_t)(g_fb_w - 1));
                mem_w32(c, 0x00383614u, 0u);
                mem_w32(c, 0x00383618u, (uint32_t)(g_fb_h - 1));
                mem_w32(c, 0x00383608u, (uint32_t)(gx - dx));
                mem_w32(c, 0x00383604u, (uint32_t)(gy - dy));
                cpu_invoke_far_cb(c, g_mouse_cb_addr,
                                  (uint32_t)cond, (uint32_t)dos_b,
                                  (uint32_t)gx, (uint32_t)gy,
                                  (uint32_t)(uint16_t)(int16_t)g_mouse_total_mx,
                                  (uint32_t)(uint16_t)(int16_t)g_mouse_total_my);
            }
        }
    }
    gamepad_update(c, &pad_hooks);
}
