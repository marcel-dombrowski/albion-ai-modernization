/* The window, and what is shown in it: the game's screen plus the modern views and HUD */
#include "albion_3d_scene.h"
#include "albion_addrs.h"
#include "dos.h"
#include "game_state.h"
#include "gamepad_sdl.h"
#include "input_sdl.h"
#include "map2d_view.h"
#include "modern_ui.h"
#include "vga.h"
#include "video_sdl.h"
#include "view3d_pick.h"
#include "vk_renderer.h"
#include "window3d_view.h"
#include <SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* SDL2 state */
static VideoConfig   g_vcfg;
static SDL_Window   *g_window = NULL;
static bool          g_gl_ready = false;
static int           g_tex_w = 0, g_tex_h = 0;
static uint32_t     *g_argb_buf = NULL;
static SDL_Rect      g_dst_rect = {0, 0, 1280, 960};
static uint32_t      g_last_present_ms = 0;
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
    g_frame_count = 0;
    vga_reset();
    input_reset();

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

/* Fixed 360x240 artwork leaves the right of the 480x240 widescreen screen empty. Fill it from
   Albion's pristine, cursor-free 360x240 SLAB bitmap. */
static void fill_widescreen_margins(CPU *c, const uint8_t *src) {
    uint32_t slab_ptr = mem_handle_to_ptr(c, mem_r32(c, G_SLAB_HANDLE));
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
    bool narrow_map = map2d_view_x(c) > 0 && is_in_2d_map_screen(c, NULL);
    if (!narrow_map && !is_left_anchored_360_screen(c)) {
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

static void render_to_argb(CPU *c) {
    vga_detect_geometry();
    ensure_texture(g_fb_w, g_fb_h);
    vga_render_argb(c, g_argb_buf);

    const uint8_t *vesa = vga_vesa_pixels(c);
    if (vesa && g_fb_w == 480 && g_fb_h == 240) fill_widescreen_margins(c, vesa);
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
            g_fb_w, g_fb_h, vga_video_mode(),
            mem_r16(c, G_IS_3D_MAP), mem_r16(c, G_MODULE_STACK_INDEX), scr_type,
            is_left_anchored_360_screen(c) ? 1 : 0, mem_r16(c, G_VIEW3D_WIDTH),
            mem_r32(c, G_CAM3D_X), mem_r32(c, G_CAM3D_484), path);
}

static float    g_zoom_2d = 1.0f;
static bool     g_classic_gfx = false; /* Instant Halo-style toggle: Original 1995 Albion vs Modern Vulkan HD */
static bool     g_2d_fullscreen_view = false;
static bool     g_2d_has_window_mod = false;
static int      g_2d_port_x0 = 0;
static uint32_t g_3d_hud_buf[640 * 360];
static uint32_t g_2d_full_buf[MAP2D_W * MAP2D_H];
static bool     g_on_portrait = false; /* The mouse is on a floating portrait, at g_portrait_mx/my */
static int      g_portrait_mx = 0, g_portrait_my = 0;

bool video_is_modern_2d_active(void) {
    return !g_classic_gfx && g_fb_w == 480 && g_fb_h == 240;
}

static void draw_2d_minimap(CPU *c, uint32_t *argb, int w, int h) {
    uint16_t px = mem_r16(c, G_PARTY_X);
    uint16_t py = mem_r16(c, G_PARTY_Y);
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
        if (mem_r16(c, G_PARTY_MEMBERS + (uint32_t)s * 2u) != 0u) {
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
        uint32_t phandle = mem_r32(c, G_PORTRAIT_HANDLES + (uint32_t)(s + 1) * 4u);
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

/* The 2D world as the player sees it: 480x240 of map, without the stone panel */
const uint32_t *video_compose_2d_view(CPU *c, bool has_window) {
    memcpy(g_2d_full_buf, g_argb_buf, sizeof(g_2d_full_buf));
    const uint8_t *screen = vga_vesa_pixels(c);
    if (screen && map2d_view_height(c) == MAP2D_H) map2d_draw_hidden_rows(c, screen, g_2d_full_buf);
    if (!has_window) {
        render_floating_portraits(c, g_2d_full_buf, MAP2D_W, MAP2D_H, &g_2d_port_x0);
        if (g_vcfg.minimap_2d) draw_2d_minimap(c, g_2d_full_buf, MAP2D_W, MAP2D_H);
    }
    if (g_on_portrait && mem_r16(c, G_MOUSE_Y) == 215u) {
        map2d_draw_cursor(c, g_2d_full_buf, MAP2D_W, MAP2D_H, g_portrait_mx, g_portrait_my, 0);
    } else {
        map2d_draw_cursor(c, g_2d_full_buf, MAP2D_W, MAP2D_H, (int16_t)mem_r16(c, G_MOUSE_X), (int16_t)mem_r16(c, G_MOUSE_Y),
                          MAP2D_PANEL_Y);
    }
    return g_2d_full_buf;
}

static View3D make_3d_view(int win_w, int win_h) {
    return (View3D){
        .pitch = camera3d_get_pitch(),
        .aspect = (win_h > 0) ? ((float)win_w / (float)win_h) : (16.0f / 9.0f),
        .wide = g_vcfg.wide_3d,
        .filter_linear = (g_vcfg.filter_mode == FILTER_LINEAR || g_vcfg.filter_mode == FILTER_HD_XBR),
    };
}

bool video_3d_view(View3D *out) {
    if (!g_3d_fullscreen_view || !g_vcfg.vulkan_3d) return false;
    int win_w = 0, win_h = 0;
    vk_renderer_get_drawable_size(&win_w, &win_h);
    *out = make_3d_view(win_w, win_h);
    return true;
}

/* The game's windows over our wide 3D view. A menu opens where the mouse is on our picture, which is not
   where the game's own screen has that position. */
typedef struct {
    bool  set;
    int   gx, gy;   /* position on the game's screen */
    float fx, fy;   /* the same position in our 3D view, 0..1 */
} ViewPoint;

static bool        g_3d_window_view = false;
static WindowPlace g_window_place;
static ViewPoint   g_last_3d_mouse;   /* the last mouse position in the 3D view */
static ViewPoint   g_menu_origin;     /* the click that opened the menu */
static int         g_window_mx, g_window_my;           /* mouse on the game's screen, may be outside */
static int         g_window_sent_mx, g_window_sent_my; /* what the game got for it */

void video_window_opens_at(int gx, int gy) {
    if (g_3d_window_view && window3d_is_menu()) return; /* A submenu stays with its menu */
    if (g_last_3d_mouse.set && g_last_3d_mouse.gx == gx && g_last_3d_mouse.gy == gy) {
        g_menu_origin = g_last_3d_mouse;
        return;
    }
    g_menu_origin = (ViewPoint){ true, gx, gy, ((float)gx - 59.5f) / 360.0f, ((float)gy + 0.5f) / 192.0f };
    if (gy < 192) return;
    for (int idx = 0; idx < g_3d_port_count; idx++) {
        if (gx < 4 + g_3d_port_slots[idx] * 28 || gx >= 32 + g_3d_port_slots[idx] * 28) continue;
        g_menu_origin.fx = (float)(g_3d_port_x0 + idx * 42 + 17) / 640.0f;
        g_menu_origin.fy = 337.0f / 360.0f;
    }
}

static WindowPlace place_windows(int win_w, int win_h) {
    WindowPlace p = {
        .ox = (float)g_dst_rect.x, .oy = (float)g_dst_rect.y,
        .sx = (float)g_dst_rect.w / 480.0f, .sy = (float)g_dst_rect.h / 240.0f,
    };
    if (g_menu_origin.set && window3d_is_menu()) {
        p.ox = g_menu_origin.fx * (float)win_w - ((float)g_menu_origin.gx + 0.5f) * p.sx;
        p.oy = g_menu_origin.fy * (float)win_h - ((float)g_menu_origin.gy + 0.5f) * p.sy;
    }
    window3d_keep_inside(&p, win_w, win_h);
    return p;
}

static bool compose_windows(CPU *c, int win_w, int win_h, VkWindowLayer *out) {
    g_window_place = place_windows(win_w, win_h);
    int mx = (int16_t)mem_r16(c, G_MOUSE_X), my = (int16_t)mem_r16(c, G_MOUSE_Y);
    if (mx == g_window_sent_mx && my == g_window_sent_my) {
        mx = g_window_mx;
        my = g_window_my;
    }
    WindowLayer l;
    if (!window3d_compose(c, &g_window_place, win_w, win_h, mx, my, &l)) return false;
    int filter = g_vcfg.filter_mode < 2 ? g_vcfg.filter_mode : 2;
    *out = (VkWindowLayer){ l.argb, l.w, l.h, l.x, l.y, l.x + (float)l.w * l.sx, l.y + (float)l.h * l.sy, filter };
    return true;
}

/* The native 3D view with the HUD, and the game's windows if there are any */
static bool present_native_3d(CPU *c, int win_w, int win_h, bool with_windows, const VkPresentParams *vp) {
    const View3D view = make_3d_view(win_w, win_h);
    VkScene3D scene;
    VkWindowLayer windows;
    if (!albion_3d_build_scene(c, g_palette, &view, &scene)) return false;
    if (with_windows && !compose_windows(c, win_w, win_h, &windows)) return false;
    memset(g_3d_hud_buf, 0, sizeof(g_3d_hud_buf));
    render_floating_portraits(c, g_3d_hud_buf, 640, 360, &g_3d_port_x0);
    hud_render(g_3d_hud_buf, 640, 360, &g_vcfg, SDL_GetTicks());
    vk_renderer_present_3d(&scene, g_3d_hud_buf, 640, 360, with_windows ? &windows : NULL, vp);
    g_last_present_ms = SDL_GetTicks();
    return true;
}

void video_present(CPU *c) {
    if (view3d_pick_active()) return; /* The game's memory holds another view for the moment */
    g_frame_count++;
    if (g_vcfg.max_frames > 0 && g_frame_count >= g_vcfg.max_frames) {
        if (c->running) fprintf(stderr, "[DIAG] Reached max_polls\n");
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

    uint16_t is_3d_map = mem_r16(c, G_IS_3D_MAP); /* _3D_map (1 = 3D, 0 = 2D) */
    uint16_t win3d_w   = mem_r16(c, G_VIEW3D_WIDTH);
    uint32_t cam_x     = mem_r32(c, G_CAM3D_X);
    uint32_t cam_y     = mem_r32(c, G_CAM3D_484);
    uint32_t cam_ang   = mem_r32(c, G_CAM3D_ANGLE);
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
            if (!g_vcfg.mouselook_3d && !input_is_mmb_mouselook() && (moved || turned)) {
                int16_t hy = (int16_t)mem_r16(c, G_CAM3D_HORIZON_Y);
                if (hy > 0 && (g_frame_count & 3u) == 0) mem_w16(c, G_CAM3D_HORIZON_Y, (uint16_t)(hy - 1));
                else if (hy < 0 && (g_frame_count & 3u) == 0) mem_w16(c, G_CAM3D_HORIZON_Y, (uint16_t)(hy + 1));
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
        if (!g_in_3d_now) camera3d_reset_pitch();
    }

    /* Reset per-frame UI crop state */
    g_ui_crop_360 = false;

    /* Fullscreen Borderless 3D View: Native-Resolution Vulkan 3D Renderer (default) or Classic 360x192 */
    const int32_t pitch = camera3d_get_pitch();
    bool has_3d_win = false;
    g_3d_window_view = (!g_classic_gfx && g_vcfg.wide_3d && g_vcfg.vulkan_3d && g_in_3d_now &&
                        g_fb_w == 480 && g_fb_h == 240 && is_in_3d_map_screen(c, &has_3d_win) && has_3d_win &&
                        window3d_find(c));
    if (g_3d_window_view) {
        if (present_native_3d(c, win_w, win_h, true, &vp)) {
            g_3d_fullscreen_view = false;
            return;
        }
        g_3d_window_view = false;
    }
    g_3d_fullscreen_view = (!g_classic_gfx && g_in_3d_explore && g_fb_w == 480 && g_fb_h == 240);
    if (g_3d_fullscreen_view) {
        g_menu_origin.set = false;
        if (g_vcfg.vulkan_3d && present_native_3d(c, win_w, win_h, false, &vp)) return;

        /* Classic software 3D fallback (or when user toggles 3D ENGINE -> CLASSIC) */
        if (pitch >= -94 && pitch <= 93) {
            for (int y = 0; y < 192; y++) {
                memcpy(g_3d_full_buf + y * 360, g_argb_buf + y * 480 + 60, 360 * sizeof(uint32_t));
            }
        } else {
            bool down = (pitch < -94);
            float t = down ? ((float)(-94 - pitch) / 126.0f) : ((float)(pitch - 93) / 127.0f);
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

    /* Modern 2D exploration: 480x240 of map (the rows behind the stone panel come from the game's
       scroll buffer), floating portraits with health bars, and hover prompts */
    bool has_2d_win = false;
    bool on_2d_map = is_in_2d_map_screen(c, &has_2d_win);
    g_2d_has_window_mod = has_2d_win;
    g_2d_fullscreen_view = (!g_classic_gfx && !g_in_3d_now && g_fb_w == 480 && g_fb_h == 240 &&
                            on_2d_map && !hud_is_menu_open());
    if (g_2d_fullscreen_view) {
        video_compose_2d_view(c, g_2d_has_window_mod);
        hud_render(g_2d_full_buf, MAP2D_W, MAP2D_H, &g_vcfg, SDL_GetTicks());
        compute_dst_rect_for(win_w, win_h, MAP2D_W, MAP2D_H);
        vk_renderer_present_2d(g_2d_full_buf, MAP2D_W, MAP2D_H,
                               g_dst_rect.x, g_dst_rect.y, g_dst_rect.w, g_dst_rect.h,
                               eff_filter, &vp);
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

void video_present_if_due(CPU *c) {
    if (SDL_GetTicks() - g_last_present_ms < 33u) return;
    vga_latch_start();
    video_present(c);
}

static int clamp_int(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* Window position to a position in the shown picture, 0..1 inside it. SDL gives logical window
   coordinates, while g_dst_rect is in drawable pixels (4K / HiDPI). */
static void window_to_picture(int mx, int my, float *fx, float *fy) {
    int win_w = 0, win_h = 0, draw_w = 0, draw_h = 0;
    SDL_GetWindowSize(g_window, &win_w, &win_h);
    vk_renderer_get_drawable_size(&draw_w, &draw_h);
    if (win_w <= 0 || win_h <= 0 || draw_w <= 0 || draw_h <= 0 || g_dst_rect.w <= 0 || g_dst_rect.h <= 0) return;
    /* + 0.5: the middle of the pixel that the mouse is on */
    *fx = (((float)mx + 0.5f) * (float)draw_w / (float)win_w - (float)g_dst_rect.x) / (float)g_dst_rect.w;
    *fy = (((float)my + 0.5f) * (float)draw_h / (float)win_h - (float)g_dst_rect.y) / (float)g_dst_rect.h;
}

bool video_game_to_window(int gx, int gy, int *mx, int *my) {
    int win_w = 0, win_h = 0, draw_w = 0, draw_h = 0;
    if (!g_window) return false;
    SDL_GetWindowSize(g_window, &win_w, &win_h);
    vk_renderer_get_drawable_size(&draw_w, &draw_h);
    if (win_w <= 0 || win_h <= 0 || draw_w <= 0 || draw_h <= 0 || g_dst_rect.w <= 0 || g_dst_rect.h <= 0) return false;
    float x = (float)gx + 0.5f, y = (float)gy + 0.5f; /* to a position in drawable pixels */
    if (g_3d_fullscreen_view) {
        x = (x - 60.0f) / 360.0f * (float)draw_w;
        y = y / 192.0f * (float)draw_h;
    } else if (g_3d_window_view) {
        x = g_window_place.ox + x * g_window_place.sx;
        y = g_window_place.oy + y * g_window_place.sy;
    } else {
        float w = g_ui_crop_360 ? 360.0f : (float)g_fb_w, h = g_ui_crop_360 ? 240.0f : (float)g_fb_h;
        float zoom = 1.0f;
        if (g_2d_fullscreen_view) {
            w = (float)MAP2D_W;
            h = (float)MAP2D_H;
            zoom = g_zoom_2d;
        }
        x = (float)g_dst_rect.x + ((x / w - 0.5f) * zoom + 0.5f) * (float)g_dst_rect.w;
        y = (float)g_dst_rect.y + ((y / h - 0.5f) * zoom + 0.5f) * (float)g_dst_rect.h;
    }
    *mx = clamp_int((int)(x * (float)win_w / (float)draw_w), 0, win_w - 1);
    *my = clamp_int((int)(y * (float)win_h / (float)draw_h), 0, win_h - 1);
    return true;
}

bool video_mouse_on_portrait(void) { return g_on_portrait; }

void video_window_to_game(int mx, int my, int *out_gx, int *out_gy) {
    int gx = *out_gx, gy = *out_gy;
    g_on_portrait = false;
    if (g_3d_fullscreen_view) {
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
        if (win_w > 0 && win_h > 0) {
            g_last_3d_mouse = (ViewPoint){ true, gx, gy, ((float)mx + 0.5f) / (float)win_w, ((float)my + 0.5f) / (float)win_h };
        }
    } else if (g_3d_window_view) {
        float fx = 0.5f, fy = 0.5f; /* of the 480x240 picture as the normal place would show it */
        window_to_picture(mx, my, &fx, &fy);
        g_window_mx = (int)floorf(((float)g_dst_rect.x + fx * (float)g_dst_rect.w - g_window_place.ox) / g_window_place.sx);
        g_window_my = (int)floorf(((float)g_dst_rect.y + fy * (float)g_dst_rect.h - g_window_place.oy) / g_window_place.sy);
        gx = clamp_int(g_window_mx, 0, g_fb_w - 1);
        gy = clamp_int(g_window_my, 0, g_fb_h - 1);
        if ((gx != g_window_mx || gy != g_window_my) && window3d_hit(gx, gy)) {
            /* Outside the game's screen, so not on this window: use a corner that is free */
            for (int i = 0; i < 4 && window3d_hit(gx, gy); i++) {
                gx = (i & 1) ? g_fb_w - 1 : 0;
                gy = (i & 2) ? g_fb_h - 1 : 0;
            }
        }
        g_window_sent_mx = gx;
        g_window_sent_my = gy;
    } else if (g_2d_fullscreen_view) {
        float fx = 0.5f, fy = 0.5f;
        window_to_picture(mx, my, &fx, &fy);
        /* The shader zooms around the centre of the picture */
        fx = (fx - 0.5f) / g_zoom_2d + 0.5f;
        fy = (fy - 0.5f) / g_zoom_2d + 0.5f;
        gx = clamp_int((int)floorf(fx * MAP2D_W), 0, MAP2D_W - 1);
        gy = clamp_int((int)floorf(fy * MAP2D_H), 0, MAP2D_H - 1);
        if (!g_2d_has_window_mod && gy >= MAP2D_H - 43) {
            for (int idx = 0; idx < g_3d_port_count; idx++) {
                int px0 = g_2d_port_x0 + idx * 42;
                if (gx < px0 || gx >= px0 + 34) continue;
                g_on_portrait = true;
                g_portrait_mx = gx;
                g_portrait_my = gy;
                gx = 4 + g_3d_port_slots[idx] * 28 + 17;
                gy = 215;
                break;
            }
        }
    } else if (g_dst_rect.w > 0 && g_dst_rect.h > 0) {
        float fx = 0.5f, fy = 0.5f;
        window_to_picture(mx, my, &fx, &fy);
        gx = (int)floorf(fx * (float)(g_ui_crop_360 ? 360 : g_fb_w));
        gy = (int)floorf(fy * (float)(g_ui_crop_360 ? 240 : g_fb_h));
        if (g_ui_crop_360) {
            if (gx >= 360) gx = 359;
            if (gy >= 240) gy = 239;
        }
    }
    *out_gx = gx;
    *out_gy = gy;
}

VideoConfig *video_config(void) { return &g_vcfg; }
SDL_Window  *video_window(void) { return g_window; }

void video_toggle_classic_gfx(void) {
    g_classic_gfx = !g_classic_gfx;
    hud_show_toast(g_classic_gfx ? "GRAPHICS: ORIGINAL 1995 ALBION" : "GRAPHICS: MODERN VULKAN HD");
}

void video_toggle_fullscreen(void) {
    g_vcfg.fullscreen = !g_vcfg.fullscreen;
    SDL_SetWindowFullscreen(g_window, g_vcfg.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    config_save(&g_vcfg);
    hud_show_toast(g_vcfg.fullscreen ? "FULLSCREEN: ON" : "FULLSCREEN: OFF");
}

/* 2D map camera zoom (1.0x .. 1.8x) */
void video_zoom_2d(int direction) {
    g_zoom_2d += (direction > 0) ? 0.2f : -0.2f;
    if (g_zoom_2d < 1.0f) g_zoom_2d = 1.0f;
    if (g_zoom_2d > 1.8f) g_zoom_2d = 1.8f;
    char msg[32];
    snprintf(msg, sizeof(msg), "2D ZOOM: %.1fX", g_zoom_2d);
    hud_show_toast(msg);
}

void video_save_screenshot(void) {
    char path[600];
    if (g_argb_buf && hud_save_screenshot(g_argb_buf, g_fb_w, g_fb_h, path, sizeof(path))) {
        hud_show_toast("SCREENSHOT SAVED TO PICTURES/ALBION");
    }
}
