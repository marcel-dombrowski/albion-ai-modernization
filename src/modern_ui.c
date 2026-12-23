#include "modern_ui.h"
#include "audio_sdl.h"
#include "tts_engine.h"
#include "gamepad_sdl.h"
#include "video_sdl.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <sys/stat.h>

/* ---- Persistent Config (~/.config/albion-linux/config.ini) ---- */
static void get_config_path(char *out, size_t sz) {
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
        snprintf(out, sz, ".");
        return;
    }
    mkdir(out, 0755);
    size_t l = strlen(out);
    snprintf(out + l, sz - l, "/config.ini");
}

void config_load(VideoConfig *cfg) {
    char path[600];
    get_config_path(path, sizeof(path));
    FILE *fp = fopen(path, "r");
    if (!fp) return;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = line;
        char *val = eq + 1;
        while (*val && isspace((unsigned char)*val)) val++;
        char *end = val + strlen(val);
        while (end > val && isspace((unsigned char)end[-1])) *--end = '\0';

        if (strcmp(key, "fullscreen") == 0)       cfg->fullscreen = (atoi(val) != 0);
        else if (strcmp(key, "scale_mode") == 0)  cfg->scale_mode = atoi(val) % 3;
        else if (strcmp(key, "filter_mode") == 0) cfg->filter_mode = atoi(val) % FILTER_COUNT;
        else if (strcmp(key, "vulkan_3d") == 0)   cfg->vulkan_3d = (atoi(val) != 0);
        else if (strcmp(key, "wide_3d") == 0)     cfg->wide_3d = (atoi(val) != 0);
        else if (strcmp(key, "bloom_2d") == 0)    cfg->bloom_2d = (atoi(val) != 0);
        else if (strcmp(key, "minimap_2d") == 0)  cfg->minimap_2d = (atoi(val) != 0);
        else if (strcmp(key, "pointers_2d") == 0) cfg->pointers_2d = (atoi(val) != 0);
        else if (strcmp(key, "widescreen") == 0)  cfg->widescreen = (atoi(val) != 0);
        else if (strcmp(key, "comfort_3d") == 0)  cfg->comfort_3d = (atoi(val) != 0);
        else if (strcmp(key, "snap_turn_3d") == 0) cfg->snap_turn_3d = (atoi(val) != 0);
        else if (strcmp(key, "compass_3d") == 0)  cfg->compass_3d = (atoi(val) != 0);
        else if (strcmp(key, "game_speed") == 0)  cfg->game_speed = atoi(val) % 3;
        else if (strcmp(key, "tts_enabled") == 0) cfg->tts_enabled = (atoi(val) != 0);
        else if (strcmp(key, "tts_narrator") == 0) cfg->tts_narrator = (atoi(val) != 0);
        else if (strcmp(key, "tts_speed") == 0)   cfg->tts_speed = atoi(val) % 4;
        else if (strcmp(key, "autosave_mins") == 0) cfg->autosave_mins = atoi(val);
        else if (strcmp(key, "mouse_sens") == 0)  cfg->mouse_sens = atoi(val) % 5;
    }
    fclose(fp);
    fprintf(stderr, "[CONFIG] Loaded %s\n", path);
}

void config_save(const VideoConfig *cfg) {
    char path[600];
    get_config_path(path, sizeof(path));
    FILE *fp = fopen(path, "w");
    if (!fp) return;
    fprintf(fp, "# Albion Native Linux Port Configuration\n");
    fprintf(fp, "fullscreen=%d\n", cfg->fullscreen ? 1 : 0);
    fprintf(fp, "scale_mode=%d\n", cfg->scale_mode);
    fprintf(fp, "filter_mode=%d\n", cfg->filter_mode);
    fprintf(fp, "vulkan_3d=%d\n", cfg->vulkan_3d ? 1 : 0);
    fprintf(fp, "wide_3d=%d\n", cfg->wide_3d ? 1 : 0);
    fprintf(fp, "bloom_2d=%d\n", cfg->bloom_2d ? 1 : 0);
    fprintf(fp, "minimap_2d=%d\n", cfg->minimap_2d ? 1 : 0);
    fprintf(fp, "pointers_2d=%d\n", cfg->pointers_2d ? 1 : 0);
    fprintf(fp, "widescreen=%d\n", cfg->widescreen ? 1 : 0);
    fprintf(fp, "comfort_3d=%d\n", cfg->comfort_3d ? 1 : 0);
    fprintf(fp, "snap_turn_3d=%d\n", cfg->snap_turn_3d ? 1 : 0);
    fprintf(fp, "compass_3d=%d\n", cfg->compass_3d ? 1 : 0);
    fprintf(fp, "game_speed=%d\n", cfg->game_speed);
    fprintf(fp, "tts_enabled=%d\n", cfg->tts_enabled ? 1 : 0);
    fprintf(fp, "tts_narrator=%d\n", cfg->tts_narrator ? 1 : 0);
    fprintf(fp, "tts_speed=%d\n", cfg->tts_speed);
    fprintf(fp, "autosave_mins=%d\n", cfg->autosave_mins);
    fprintf(fp, "mouse_sens=%d\n", cfg->mouse_sens);
    fclose(fp);
}

/* ---- Compact 5x7 ASCII Bitmap Font (0x20..0x5F, uppercase + digits + symbols) ---- */
static const uint8_t kFont5x7[64][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x00,0x00,0x5F,0x00,0x00}, /* '!' */
    {0x00,0x07,0x00,0x07,0x00}, /* '"' */
    {0x14,0x7F,0x14,0x7F,0x14}, /* '#' */
    {0x24,0x2A,0x7F,0x2A,0x12}, /* '$' */
    {0x23,0x13,0x08,0x64,0x62}, /* '%' */
    {0x36,0x49,0x55,0x22,0x50}, /* '&' */
    {0x00,0x05,0x03,0x00,0x00}, /* ''' */
    {0x00,0x1C,0x22,0x41,0x00}, /* '(' */
    {0x00,0x41,0x22,0x1C,0x00}, /* ')' */
    {0x14,0x08,0x3E,0x08,0x14}, /* '*' */
    {0x08,0x08,0x3E,0x08,0x08}, /* '+' */
    {0x00,0x50,0x30,0x00,0x00}, /* ',' */
    {0x08,0x08,0x08,0x08,0x08}, /* '-' */
    {0x00,0x60,0x60,0x00,0x00}, /* '.' */
    {0x20,0x10,0x08,0x04,0x02}, /* '/' */
    {0x3E,0x51,0x49,0x45,0x3E}, /* '0' */
    {0x00,0x42,0x7F,0x40,0x00}, /* '1' */
    {0x42,0x61,0x51,0x49,0x46}, /* '2' */
    {0x21,0x41,0x45,0x4B,0x31}, /* '3' */
    {0x18,0x14,0x12,0x7F,0x10}, /* '4' */
    {0x27,0x45,0x45,0x45,0x39}, /* '5' */
    {0x3C,0x4A,0x49,0x49,0x30}, /* '6' */
    {0x01,0x71,0x09,0x05,0x03}, /* '7' */
    {0x36,0x49,0x49,0x49,0x36}, /* '8' */
    {0x06,0x49,0x49,0x29,0x1E}, /* '9' */
    {0x00,0x36,0x36,0x00,0x00}, /* ':' */
    {0x00,0x56,0x36,0x00,0x00}, /* ';' */
    {0x08,0x14,0x22,0x41,0x00}, /* '<' */
    {0x14,0x14,0x14,0x14,0x14}, /* '=' */
    {0x00,0x41,0x22,0x14,0x08}, /* '>' */
    {0x02,0x01,0x51,0x09,0x06}, /* '?' */
    {0x32,0x49,0x79,0x41,0x3E}, /* '@' */
    {0x7E,0x11,0x11,0x11,0x7E}, /* 'A' */
    {0x7F,0x49,0x49,0x49,0x36}, /* 'B' */
    {0x3E,0x41,0x41,0x41,0x22}, /* 'C' */
    {0x7F,0x41,0x41,0x22,0x1C}, /* 'D' */
    {0x7F,0x49,0x49,0x49,0x41}, /* 'E' */
    {0x7F,0x09,0x09,0x09,0x01}, /* 'F' */
    {0x3E,0x41,0x49,0x49,0x7A}, /* 'G' */
    {0x7F,0x08,0x08,0x08,0x7F}, /* 'H' */
    {0x00,0x41,0x7F,0x41,0x00}, /* 'I' */
    {0x20,0x40,0x41,0x3F,0x01}, /* 'J' */
    {0x7F,0x08,0x14,0x22,0x41}, /* 'K' */
    {0x7F,0x40,0x40,0x40,0x40}, /* 'L' */
    {0x7F,0x02,0x0C,0x02,0x7F}, /* 'M' */
    {0x7F,0x04,0x08,0x10,0x7F}, /* 'N' */
    {0x3E,0x41,0x41,0x41,0x3E}, /* 'O' */
    {0x7F,0x09,0x09,0x09,0x06}, /* 'P' */
    {0x3E,0x41,0x51,0x21,0x5E}, /* 'Q' */
    {0x7F,0x09,0x19,0x29,0x46}, /* 'R' */
    {0x46,0x49,0x49,0x49,0x31}, /* 'S' */
    {0x01,0x01,0x7F,0x01,0x01}, /* 'T' */
    {0x3F,0x40,0x40,0x40,0x3F}, /* 'U' */
    {0x1F,0x20,0x40,0x20,0x1F}, /* 'V' */
    {0x3F,0x40,0x38,0x40,0x3F}, /* 'W' */
    {0x63,0x14,0x08,0x14,0x63}, /* 'X' */
    {0x07,0x08,0x70,0x08,0x07}, /* 'Y' */
    {0x61,0x51,0x49,0x45,0x43}, /* 'Z' */
    {0x00,0x7F,0x41,0x41,0x00}, /* '[' */
    {0x02,0x04,0x08,0x10,0x20}, /* '\' */
    {0x00,0x41,0x41,0x7F,0x00}, /* ']' */
    {0x04,0x02,0x01,0x02,0x04}, /* '^' */
    {0x40,0x40,0x40,0x40,0x40}, /* '_' */
};

static char     g_toast_msg[96] = {0};
static uint32_t g_toast_until_ms = 0;
static bool     g_classic_options_open = false; /* True while Albion's real Options window (0x233DFD..0x233E6C) is open */
static bool     g_standalone_open = false;      /* True if opened via F12 outside Albion's Options menu */
static bool     g_req_quicksave = false;
static bool     g_req_quickload = false;
static uint32_t g_req_ms = 0;                   /* When the last of the two was asked for */
static int      g_menu_tab = 0;                 /* 0 = Classic, 1 = Modern, 2 = TTS & Voices, 3 = More Cast */
static int      g_hud_mx = -1, g_hud_my = -1;
static HoverKind g_hover_kind = HOVER_NONE;
static int      g_last_w = 480, g_last_h = 240;

static const char *kCastPage1[5] = { "Narrator", "Tom", "Rainer", "Christine", "Drirr" };
static const char *kCastPage2[6] = { "Sira", "Mellthas", "Harriet", "Khunag", "Siobhan", "Joe" };

void hud_show_toast(const char *msg) {
    snprintf(g_toast_msg, sizeof(g_toast_msg), "%s", msg);
    g_toast_until_ms = SDL_GetTicks() + 2600u;
}

void hud_request_quicksave(void)   { g_req_quicksave = true; g_req_ms = SDL_GetTicks(); }
void hud_request_quickload(void)   { g_req_quickload = true; g_req_ms = SDL_GetTicks(); }
bool hud_consume_quicksave(void)   { bool r = g_req_quicksave; g_req_quicksave = false; return r; }
bool hud_consume_quickload(void)   { bool r = g_req_quickload; g_req_quickload = false; return r; }

/* The game only takes requests in its outer loop. That stands still during menus, dialogues, text
   windows and fights, so drop a request it did not take instead of saving at some later time. */
static void drop_stale_requests(uint32_t now_ms) {
    if (!(g_req_quicksave || g_req_quickload) || now_ms - g_req_ms < 400u) return;
    hud_show_toast(g_req_quicksave ? HUD_MSG_CANNOT_SAVE : HUD_MSG_CANNOT_LOAD);
    g_req_quicksave = g_req_quickload = false;
}

void hud_set_classic_options_open(bool open) {
    g_classic_options_open = open;
    if (open) {
        g_standalone_open = false;
        g_menu_tab = 0; /* Start on Albion's original Classic Options tab */
    } else if (!g_standalone_open) {
        g_menu_tab = 0;
    }
}

bool hud_is_classic_options_open(void) {
    return g_classic_options_open;
}

void hud_toggle_help(void) {
    if (g_classic_options_open) {
        g_menu_tab = (g_menu_tab == 0) ? 1 : 0;
    } else {
        g_standalone_open = !g_standalone_open;
        if (g_standalone_open && g_menu_tab == 0) g_menu_tab = 1;
    }
}

bool hud_is_menu_open(void) {
    /* Only capture mouse/keyboard when viewing our Modern/TTS/Cast tabs (not Classic tab!) */
    if (g_classic_options_open) return (g_menu_tab != 0);
    return g_standalone_open;
}

void hud_set_mouse_pos(int gx, int gy) {
    g_hud_mx = gx;
    g_hud_my = gy;
}

void hud_get_mouse_pos(int *gx, int *gy) {
    if (gx) *gx = g_hud_mx;
    if (gy) *gy = g_hud_my;
}

void hud_set_hover(HoverKind kind) {
    g_hover_kind = kind;
}

/* Menu layout geometry: aligned directly with Albion's original Options window (y=9..183) */
static void get_menu_rect(int w, int h, int *x0, int *y0, int *bw, int *bh) {
    (void)h;
    *bw = 280;
    *bh = 180; /* Room for MODERN_ROWS rows and the button */
    *x0 = (w - *bw) / 2;
    *y0 = 14;
}

static void get_tabbar_rect(int w, int *x0, int *y0, int *bw, int *bh) {
    *bw = 280;
    *bh = 13;
    *x0 = (w - *bw) / 2;
    *y0 = 1;
}

bool hud_handle_click(int gx, int gy, VideoConfig *cfg, SDL_Window *window) {
    int w = g_last_w, h = g_last_h;

    if (!g_classic_options_open && !g_standalone_open) {
        return false;
    }

    /* 1. Check top tab bar clicks (docked at top of Albion's real Options window) */
    int tx0, ty0, tbw, tbh;
    get_tabbar_rect(w, &tx0, &ty0, &tbw, &tbh);
    if (gx >= tx0 && gx < tx0 + tbw && gy >= ty0 && gy < ty0 + tbh) {
        int num_tabs = g_classic_options_open ? 4 : 3;
        int idx = (gx - tx0) * num_tabs / tbw;
        if (idx < 0) idx = 0;
        if (idx >= num_tabs) idx = num_tabs - 1;
        g_menu_tab = g_classic_options_open ? idx : (idx + 1);
        return true;
    }

    /* If we are on Albion's Classic Options tab, let Albion handle all clicks below the tab bar! */
    if (g_classic_options_open && g_menu_tab == 0) {
        return false;
    }

    int x0, y0, bw, bh;
    get_menu_rect(w, h, &x0, &y0, &bw, &bh);

    /* Clicking outside the dialog returns to Classic Options (or closes standalone F12 menu) */
    if (gx < x0 || gx >= x0 + bw || gy < y0 || gy >= y0 + bh) {
        if (g_classic_options_open) g_menu_tab = 0;
        else g_standalone_open = false;
        return true;
    }

    /* Check bottom Back/Close button */
    if (gy >= y0 + bh - 19) {
        if (g_classic_options_open) g_menu_tab = 0;
        else g_standalone_open = false;
        return true;
    }

    int rel_y = gy - (y0 + 18);
    if (rel_y < 0) return true;
    int row = (g_menu_tab == 1) ? (rel_y / 11) : (rel_y / 12);

    if (g_menu_tab == 1) {
        switch (row) {
            case 0: { /* Display Filter */
                static const char *fnames[] = {
                    "FILTER: NEAREST", "FILTER: LINEAR", "FILTER: SHARP",
                    "FILTER: CRT TRINITRON", "FILTER: CRT FLAT PVM", "FILTER: CRT SHADOW",
                    "FILTER: HD PIXEL (XBR)"
                };
                cfg->filter_mode = (cfg->filter_mode + 1) % FILTER_COUNT;
                config_save(cfg);
                hud_show_toast(fnames[cfg->filter_mode]);
                return true;
            }
            case 1: /* 3D Engine: Vulkan Native-Res vs Classic Software */
                cfg->vulkan_3d = !cfg->vulkan_3d;
                config_save(cfg);
                hud_show_toast(cfg->vulkan_3d ? "3D ENGINE: VULKAN NATIVE HD" : "3D ENGINE: CLASSIC 360X192");
                return true;
            case 2: /* 3D field of view */
                cfg->wide_3d = !cfg->wide_3d;
                config_save(cfg);
                hud_show_toast(cfg->wide_3d ? "3D VIEW: WIDE" : "3D VIEW: ORIGINAL");
                return true;
            case 3: /* 2D Atmospheric Bloom */
                cfg->bloom_2d = !cfg->bloom_2d;
                config_save(cfg);
                hud_show_toast(cfg->bloom_2d ? "2D BLOOM LIGHTING: ON" : "2D BLOOM LIGHTING: OFF");
                return true;
            case 4: /* 2D Minimap */
                cfg->minimap_2d = !cfg->minimap_2d;
                config_save(cfg);
                hud_show_toast(cfg->minimap_2d ? "2D MINIMAP: ON" : "2D MINIMAP: OFF");
                return true;
            case 5: /* Special 2D mouse pointers */
                cfg->pointers_2d = !cfg->pointers_2d;
                config_save(cfg);
                hud_show_toast(cfg->pointers_2d ? "2D SPECIAL POINTERS: ON" : "2D SPECIAL POINTERS: OFF");
                return true;
            case 6: /* Fullscreen */
                cfg->fullscreen = !cfg->fullscreen;
                if (window) SDL_SetWindowFullscreen(window, cfg->fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                config_save(cfg);
                hud_show_toast(cfg->fullscreen ? "FULLSCREEN: ON" : "FULLSCREEN: OFF");
                return true;
            case 7: { /* Game Speed */
                static const char *spnames[] = {"GAME SPEED: 1.0X", "GAME SPEED: 1.5X", "GAME SPEED: 2.0X"};
                cfg->game_speed = (cfg->game_speed + 1) % 3;
                dos_set_speed_mode(cfg->game_speed);
                config_save(cfg);
                hud_show_toast(spnames[cfg->game_speed]);
                return true;
            }
            case 8: /* 3D Comfort Mode */
                cfg->comfort_3d = !cfg->comfort_3d;
                config_save(cfg);
                hud_show_toast(cfg->comfort_3d ? "3D COMFORT MODE: ON" : "3D COMFORT MODE: OFF");
                return true;
            case 9: /* 3D Compass */
                cfg->compass_3d = !cfg->compass_3d;
                config_save(cfg);
                hud_show_toast(cfg->compass_3d ? "3D COMPASS: ON" : "3D COMPASS: OFF");
                return true;
            case 10: /* 3D Free Mouselook */
                cfg->mouselook_3d = !cfg->mouselook_3d;
                SDL_SetRelativeMouseMode(cfg->mouselook_3d ? SDL_TRUE : SDL_FALSE);
                hud_show_toast(cfg->mouselook_3d ? "3D MOUSELOOK: ON" : "3D MOUSELOOK: OFF");
                return true;
            case 11: { /* 3D Mouse Sensitivity */
                static const char *msnames[] = {
                    "3D MOUSE SENS: 0.5X", "3D MOUSE SENS: 0.75X", "3D MOUSE SENS: 1.0X",
                    "3D MOUSE SENS: 1.5X", "3D MOUSE SENS: 2.0X"
                };
                cfg->mouse_sens = (cfg->mouse_sens + 1) % 5;
                config_save(cfg);
                hud_show_toast(msnames[cfg->mouse_sens]);
                return true;
            }
            case 12: { /* Autosave interval */
                if (cfg->autosave_mins == 0)      cfg->autosave_mins = 3;
                else if (cfg->autosave_mins == 3) cfg->autosave_mins = 5;
                else if (cfg->autosave_mins == 5) cfg->autosave_mins = 10;
                else                              cfg->autosave_mins = 0;
                config_save(cfg);
                char msg[48];
                if (cfg->autosave_mins > 0) snprintf(msg, sizeof(msg), "AUTOSAVE: EVERY %d MIN", cfg->autosave_mins);
                else                        snprintf(msg, sizeof(msg), "AUTOSAVE: OFF");
                hud_show_toast(msg);
                return true;
            }
            default:
                return true;
        }
    } else if (g_menu_tab == 2) {
        /* TTS Settings + Last Speaker + Cast Page 1 */
        switch (row) {
            case 0:
                cfg->tts_enabled = !cfg->tts_enabled;
                tts_set_enabled(cfg->tts_enabled);
                config_save(cfg);
                hud_show_toast(cfg->tts_enabled ? "TTS SPEECH: ON" : "TTS SPEECH: OFF");
                return true;
            case 1:
                cfg->tts_narrator = !cfg->tts_narrator;
                tts_set_narrator(cfg->tts_narrator);
                config_save(cfg);
                hud_show_toast(cfg->tts_narrator ? "TTS NARRATOR: ON" : "TTS NARRATOR: OFF");
                return true;
            case 2: {
                static const char *tsnames[] = {"TTS SPEED: 0.9X", "TTS SPEED: 1.0X", "TTS SPEED: 1.15X", "TTS SPEED: 1.3X"};
                cfg->tts_speed = (cfg->tts_speed + 1) % 4;
                tts_set_speed_mode(cfg->tts_speed);
                config_save(cfg);
                hud_show_toast(tsnames[cfg->tts_speed]);
                return true;
            }
            case 3: {
                const char *spk = tts_get_last_speaker();
                const char *v = tts_cycle_voice_for(spk, 1, true);
                char msg[96];
                snprintf(msg, sizeof(msg), "%s -> %s", spk, v);
                hud_show_toast(msg);
                return true;
            }
            default:
                if (row >= 4 && row < 9) {
                    const char *spk = kCastPage1[row - 4];
                    const char *v = tts_cycle_voice_for(spk, 1, true);
                    char msg[96];
                    snprintf(msg, sizeof(msg), "%s -> %s", spk, v);
                    hud_show_toast(msg);
                }
                return true;
        }
    } else {
        /* Tab 3: Cast Page 2 + Voices INI hint */
        if (row >= 0 && row < 6) {
            const char *spk = kCastPage2[row];
            const char *v = tts_cycle_voice_for(spk, 1, true);
            char msg[96];
            snprintf(msg, sizeof(msg), "%s -> %s", spk, v);
            hud_show_toast(msg);
        } else if (row == 6) {
            const char *spk = tts_get_last_speaker();
            const char *v = tts_cycle_voice_for(spk, 1, true);
            char msg[96];
            snprintf(msg, sizeof(msg), "%s -> %s", spk, v);
            hud_show_toast(msg);
        }
        return true;
    }
}

static uint32_t blend_px(uint32_t bg, uint32_t fg, uint8_t alpha) {
    uint32_t inv = 255u - alpha;
    uint32_t r = (((fg >> 16) & 255u) * alpha + ((bg >> 16) & 255u) * inv) >> 8;
    uint32_t g = (((fg >> 8)  & 255u) * alpha + ((bg >> 8)  & 255u) * inv) >> 8;
    uint32_t b = ((fg & 255u)         * alpha + (bg & 255u)         * inv) >> 8;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static void draw_box(uint32_t *argb, int w, int h, int x0, int y0, int bw, int bh,
                     uint32_t fill, uint8_t alpha, uint32_t border) {
    for (int y = y0; y < y0 + bh; y++) {
        if (y < 0 || y >= h) continue;
        for (int x = x0; x < x0 + bw; x++) {
            if (x < 0 || x >= w) continue;
            bool is_edge = (x == x0 || x == x0 + bw - 1 || y == y0 || y == y0 + bh - 1);
            if (is_edge) argb[y * w + x] = border;
            else argb[y * w + x] = blend_px(argb[y * w + x], fill, alpha);
        }
    }
}

static void draw_text(uint32_t *argb, int w, int h, int x, int y, const char *s, uint32_t color) {
    int cx = x;
    while (*s) {
        int ch = toupper((unsigned char)*s++);
        if (ch < 0x20 || ch > 0x5F) ch = 0x20;
        const uint8_t *glyph = kFont5x7[ch - 0x20];
        for (int col = 0; col < 5; col++) {
            uint8_t bits = glyph[col];
            for (int row = 0; row < 7; row++) {
                if (bits & (1u << row)) {
                    int px = cx + col, py = y + row;
                    if (px >= 0 && px < w && py >= 0 && py < h) {
                        /* Drop shadow */
                        if (px + 1 < w && py + 1 < h) argb[(py + 1) * w + (px + 1)] = 0xFF000000u;
                        argb[py * w + px] = color;
                    }
                }
            }
        }
        cx += 6;
    }
}

static void draw_cursor(uint32_t *argb, int w, int h, int mx, int my) {
    /* Crisp small white/black arrow cursor so mouse is always visible over Modern Options */
    static const char *shape[9] = {
        "X........",
        "XX.......",
        "XWX......",
        "XWWX.....",
        "XWWWX....",
        "XWWWWX...",
        "XWWXXX...",
        "XX.X.....",
        "X..X....."
    };
    for (int r = 0; r < 9; r++) {
        for (int c = 0; c < 9; c++) {
            char ch = shape[r][c];
            if (ch == '.') continue;
            int px = mx + c, py = my + r;
            if (px >= 0 && px < w && py >= 0 && py < h) {
                argb[py * w + px] = (ch == 'W') ? 0xFFFFFFFFu : 0xFF000000u;
            }
        }
    }
}

void hud_render(uint32_t *argb, int w, int h, const VideoConfig *cfg, uint32_t now_ms) {
    g_last_w = w;
    g_last_h = h;
    drop_stale_requests(now_ms);

    bool show_tabs = (g_classic_options_open || g_standalone_open);
    bool show_panel = (g_classic_options_open && g_menu_tab != 0) || g_standalone_open;

    /* 1. Docked tab bar right at the top of Albion's original Options window */
    if (show_tabs) {
        int tx0, ty0, tbw, tbh;
        get_tabbar_rect(w, &tx0, &ty0, &tbw, &tbh);
        static const char *tabs_4[4] = { "CLASSIC", "MODERN", "TTS", "VOICES" };
        static const char *tabs_3[3] = { "MODERN", "TTS", "VOICES" };
        int num_tabs = g_classic_options_open ? 4 : 3;
        int tw = tbw / num_tabs;
        for (int t = 0; t < num_tabs; t++) {
            int tab_id = g_classic_options_open ? t : (t + 1);
            int tx = tx0 + t * tw;
            int w_this = (t == num_tabs - 1) ? (tbw - t * tw) : (tw - 1);
            bool active = (g_menu_tab == tab_id);
            bool hov = (g_hud_mx >= tx && g_hud_mx < tx + w_this && g_hud_my >= ty0 && g_hud_my < ty0 + tbh);
            draw_box(argb, w, h, tx, ty0, w_this, tbh,
                     active ? 0xFF344258 : (hov ? 0xFF242E3E : 0xFF141820), 235,
                     active ? 0xFFFFE066 : 0xFF8C7238);
            const char *lbl = g_classic_options_open ? tabs_4[t] : tabs_3[t];
            int pad = (w_this - (int)strlen(lbl) * 6) / 2;
            draw_text(argb, w, h, tx + (pad > 2 ? pad : 2), ty0 + 3, lbl,
                      active ? 0xFFFFF4C0 : 0xFFC0C8D4);
        }
    }

    /* 2. Modern / TTS / Cast Options Panel (shown when a Modern/TTS/Voices tab is selected) */
    if (show_panel) {
        static const char *fnames[]  = {"NEAREST", "LINEAR", "SHARP", "CRT TRINITRON", "CRT FLAT PVM", "CRT SHADOW", "HD PIXEL (XBR)"};
        static const char *spnames[] = {"1.0X", "1.5X", "2.0X"};
        static const char *tsnames[] = {"0.9X", "1.0X", "1.15X", "1.3X"};
        int x0, y0, bw, bh;
        get_menu_rect(w, h, &x0, &y0, &bw, &bh);
        draw_box(argb, w, h, x0, y0, bw, bh, 0xFF12161E, 238, 0xFFD8B048);

        if (g_menu_tab == 1) {
            draw_text(argb, w, h, x0 + 34, y0 + 5, "MODERN OPTIONS (F5 SAVE / F9 LOAD)", 0xFFFFD866);
            static const char *msvals[5] = { "0.5X", "0.75X", "1.0X", "1.5X", "2.0X" };
            char auto_val[24];
            if (cfg->autosave_mins > 0) snprintf(auto_val, sizeof(auto_val), "EVERY %d MIN", cfg->autosave_mins);
            else                        snprintf(auto_val, sizeof(auto_val), "OFF");
            const char *labels[MODERN_ROWS] = {
                "F2  FILTER",
                "    3D ENGINE",
                "    3D VIEW",
                "    2D BLOOM",
                "    2D MINIMAP",
                "    2D POINTERS",
                "F11 FULLSCREEN",
                "F1  GAME SPEED",
                "F8  3D COMFORT",
                "    3D COMPASS",
                "F6  3D MOUSELOOK",
                "    3D MOUSE SENS",
                "    AUTOSAVE"
            };
            const char *vals[MODERN_ROWS] = {
                fnames[cfg->filter_mode % FILTER_COUNT],
                cfg->vulkan_3d ? "VULKAN NATIVE HD" : "CLASSIC 360X192",
                cfg->wide_3d ? "WIDE" : "ORIGINAL",
                cfg->bloom_2d ? "ON" : "OFF",
                cfg->minimap_2d ? "ON" : "OFF",
                cfg->pointers_2d ? "SPECIAL" : "NORMAL",
                cfg->fullscreen ? "ON" : "OFF",
                spnames[cfg->game_speed % 3],
                cfg->comfort_3d ? "ON (VIGNETTE+DOT)" : "OFF",
                cfg->compass_3d ? "ON" : "OFF",
                cfg->mouselook_3d ? "ON (TAB TO FREE)" : "OFF (TAB TO LOCK)",
                msvals[cfg->mouse_sens % 5],
                auto_val
            };
            for (int i = 0; i < MODERN_ROWS; i++) {
                int ry = y0 + 18 + i * 11;
                bool hov = (g_hud_mx >= x0 + 6 && g_hud_mx < x0 + bw - 6 &&
                            g_hud_my >= ry && g_hud_my < ry + 10);
                if (hov) draw_box(argb, w, h, x0 + 6, ry - 1, bw - 12, 10, 0xFF2A3446, 200, 0xFFE8C460);
                draw_text(argb, w, h, x0 + 10, ry + 1, labels[i], hov ? 0xFFFFF4C0 : 0xFFD0D8E4);
                draw_text(argb, w, h, x0 + 122, ry + 1, ":", 0xFF8896A8);
                draw_text(argb, w, h, x0 + 130, ry + 1, vals[i], hov ? 0xFFFFE066 : 0xFF9EE4A8);
            }
        } else if (g_menu_tab == 2) {
            draw_text(argb, w, h, x0 + 34, y0 + 5, "KOKORO-82M TTS & MAIN CAST VOICES", 0xFFFFD866);
            char last_lbl[40];
            snprintf(last_lbl, sizeof(last_lbl), "LAST: %.12s", tts_get_last_speaker());
            const char *labels[9] = {
                "F3  TTS SPEECH",
                "    TTS NARRATOR",
                "    SPEECH SPEED",
                last_lbl,
                "VOICE: NARRATOR",
                "VOICE: TOM",
                "VOICE: RAINER",
                "VOICE: CHRISTINE",
                "VOICE: DRIRR"
            };
            const char *vals[9] = {
                cfg->tts_enabled ? (tts_is_available() ? "ON (KOKORO-82M)" : "NO ENGINE") : "OFF",
                cfg->tts_narrator ? "ON" : "OFF",
                tsnames[cfg->tts_speed % 4],
                tts_get_voice_for(tts_get_last_speaker()),
                tts_get_voice_for("Narrator"),
                tts_get_voice_for("Tom"),
                tts_get_voice_for("Rainer"),
                tts_get_voice_for("Christine"),
                tts_get_voice_for("Drirr")
            };
            for (int i = 0; i < 9; i++) {
                int ry = y0 + 18 + i * 12;
                bool hov = (g_hud_mx >= x0 + 6 && g_hud_mx < x0 + bw - 6 &&
                            g_hud_my >= ry && g_hud_my < ry + 11);
                if (hov) draw_box(argb, w, h, x0 + 6, ry - 1, bw - 12, 11, 0xFF2A3446, 200, 0xFFE8C460);
                draw_text(argb, w, h, x0 + 10, ry + 1, labels[i], hov ? 0xFFFFF4C0 : (i == 3 ? 0xFFFFD866 : 0xFFD0D8E4));
                draw_text(argb, w, h, x0 + 122, ry + 1, ":", 0xFF8896A8);
                draw_text(argb, w, h, x0 + 130, ry + 1, vals[i], hov ? 0xFFFFE066 : 0xFF9EE4A8);
            }
        } else {
            draw_text(argb, w, h, x0 + 38, y0 + 5, "CHARACTER VOICES (CLICK TO PREVIEW)", 0xFFFFD866);
            char last_lbl[40];
            snprintf(last_lbl, sizeof(last_lbl), "LAST: %.12s", tts_get_last_speaker());
            for (int i = 0; i < 7; i++) {
                int ry = y0 + 18 + i * 12;
                bool hov = (g_hud_mx >= x0 + 6 && g_hud_mx < x0 + bw - 6 &&
                            g_hud_my >= ry && g_hud_my < ry + 11);
                if (hov) draw_box(argb, w, h, x0 + 6, ry - 1, bw - 12, 11, 0xFF2A3446, 200, 0xFFE8C460);
                char lbl[40];
                const char *spk = (i < 6) ? kCastPage2[i] : tts_get_last_speaker();
                if (i < 6) snprintf(lbl, sizeof(lbl), "VOICE: %s", spk);
                else       snprintf(lbl, sizeof(lbl), "%s", last_lbl);
                draw_text(argb, w, h, x0 + 10, ry + 1, lbl, hov ? 0xFFFFF4C0 : (i == 6 ? 0xFFFFD866 : 0xFFD0D8E4));
                draw_text(argb, w, h, x0 + 122, ry + 1, ":", 0xFF8896A8);
                draw_text(argb, w, h, x0 + 130, ry + 1, tts_get_voice_for(spk), hov ? 0xFFFFE066 : 0xFF9EE4A8);
            }
            draw_text(argb, w, h, x0 + 10, y0 + 118, "EDIT ALL NPCS: ~/.CONFIG/ALBION-LINUX/VOICES.INI", 0xFF8496AC);
        }

        /* Bottom Back / Close button */
        const char *btn_lbl = g_classic_options_open ? "BACK TO CLASSIC" : "CLOSE (F12)";
        int btn_w = 114;
        int cx = x0 + (bw - btn_w) / 2, cy = y0 + bh - 18;
        bool chov = (g_hud_mx >= cx && g_hud_mx < cx + btn_w && g_hud_my >= cy && g_hud_my < cy + 13);
        draw_box(argb, w, h, cx, cy, btn_w, 13, chov ? 0xFF344054 : 0xFF1C222C, 220, 0xFFD8B048);
        int bpad = (btn_w - (int)strlen(btn_lbl) * 6) / 2;
        draw_text(argb, w, h, cx + bpad, cy + 3, btn_lbl, chov ? 0xFFFFFFFF : 0xFFFFE088);

        if (g_hud_mx >= 0 && g_hud_my >= 0) {
            draw_cursor(argb, w, h, g_hud_mx, g_hud_my);
        }
    } else if (show_tabs && g_hud_mx >= 0 && g_hud_my >= 0 && g_hud_my < 16) {
        /* Keep cursor visible above the docked Options tab bar when hovering over tabs */
        draw_cursor(argb, w, h, g_hud_mx, g_hud_my);
    } else if (!show_tabs && g_hover_kind != HOVER_NONE) {
        /* Names what a right click does there, next to the special mouse pointer */
        const char *prompt = NULL;
        switch (g_hover_kind) {
            case HOVER_NONE:   break;
            case HOVER_TALK:   prompt = "RMB: TALK"; break;
            case HOVER_TAKE:   prompt = "RMB: TAKE / INTERACT"; break;
            case HOVER_LOOK:   prompt = "RMB: EXAMINE"; break;
            case HOVER_ITEM:   prompt = "RMB: USE ITEM"; break;
            case HOVER_LOCKED: prompt = "RMB: LOCKED"; break;
        }
        if (prompt) {
            int pw = (int)strlen(prompt) * 6 + 12;
            int px = (w - pw) / 2;
            int py = video_first_visible_row() + 5;
            draw_box(argb, w, h, px, py, pw, 13, 0xFF10141C, 195, 0xFFD8B048);
            draw_text(argb, w, h, px + 6, py + 3, prompt, 0xFFFFF0B0);
        }
    }

    /* 3. Transient Toast Notification Pill */
    if (g_toast_msg[0] && now_ms < g_toast_until_ms) {
        int len = (int)strlen(g_toast_msg);
        int bw = len * 6 + 14;
        int bh = 15;
        int x0 = (w - bw) / 2;
        int y0 = show_tabs ? 17 : video_first_visible_row() + 6;
        draw_box(argb, w, h, x0, y0, bw, bh, 0xFF0E1218, 210, 0xFFD8B048);
        draw_text(argb, w, h, x0 + 7, y0 + 4, g_toast_msg, 0xFFFFF4D0);
    }
}

bool hud_save_screenshot(const uint32_t *argb, int w, int h, char *out_path, size_t out_sz) {
    const char *home = getenv("HOME");
    char dir[512];
    if (home && home[0]) {
        snprintf(dir, sizeof(dir), "%s/Pictures", home);
        mkdir(dir, 0755);
        snprintf(dir, sizeof(dir), "%s/Pictures/Albion", home);
        mkdir(dir, 0755);
    } else {
        snprintf(dir, sizeof(dir), ".");
    }
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    snprintf(out_path, out_sz, "%s/albion_%04d%02d%02d_%02d%02d%02d.bmp",
             dir, tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
             tm->tm_hour, tm->tm_min, tm->tm_sec);

    SDL_Surface *surf = SDL_CreateRGBSurfaceFrom((void *)argb, w, h, 32, w * 4,
                                                 0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0xFF000000u);
    if (!surf) return false;
    bool ok = (SDL_SaveBMP(surf, out_path) == 0);
    SDL_FreeSurface(surf);
    if (ok) fprintf(stderr, "[SCREENSHOT] Saved %s\n", out_path);
    return ok;
}

void hud_render_credits_frame(uint32_t *argb, int w, int h) {
    /* Rich dark slate background with subtle vignette */
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float dx = ((float)x / (float)w - 0.5f) * 2.0f;
            float dy = ((float)y / (float)h - 0.5f) * 2.0f;
            float d = dx * dx + dy * dy;
            int r = (int)(18.0f * (1.0f - d * 0.45f));
            int g = (int)(22.0f * (1.0f - d * 0.45f));
            int b = (int)(32.0f * (1.0f - d * 0.45f));
            if (r < 4) r = 4;
            if (g < 5) g = 5;
            if (b < 8) b = 8;
            argb[y * w + x] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        }
    }

    int bw = w - 36, bh = h - 20;
    int x0 = 18, y0 = 10;
    draw_box(argb, w, h, x0, y0, bw, bh, 0xFF10141C, 235, 0xFFD8B048);

    static const struct { const char *text; uint32_t col; } lines[] = {
        { "ALBION - NATIVE LINUX EDITION",                           0xFFFFE066 },
        { "--------------------------------------------------------", 0xFF706038 },
        { "ORIGINAL GAME",                                            0xFFFFD866 },
        { "ALBION V1.38 - COPYRIGHT (C) 1995-1996 BLUE BYTE SOFTWARE GMBH", 0xFFE6ECF4 },
        { "ALL ORIGINAL STORY, ART, MUSIC & ASSETS BY BLUE BYTE.",    0xFFB0BCCB },
        { "",                                                         0xFF000000 },
        { "NATIVE LINUX PORT & MODERNIZATION",                        0xFFFFD866 },
        { "STATIC X86-32 TO C99 RECOMPILATION & MODERN LINUX ENGINE", 0xFFE6ECF4 },
        { "- TRUE 16:9 WIDESCREEN (480X240 AT 8:9 CRT PAR)",          0xFF9EE4A8 },
        { "- AUTHENTIC 1995 CRT SHADERS (TRINITRON / PVM / SHADOW)",  0xFF9EE4A8 },
        { "- 3D COMFORT SUITE, SNAP-TURN, MOUSELOOK & COMPASS",       0xFF9EE4A8 },
        { "- NATIVE SDL2 MILES AIL/32 AUDIO & XMIDI SYNTHESIZER",     0xFF9EE4A8 },
        { "- KOKORO-82M OFFLINE MULTI-VOICE NEURAL TTS DIALOGUE",     0xFF9EE4A8 },
        { "- QUICKSAVE (F5), QUICKLOAD (F9) & PERIODIC AUTOSAVE",     0xFF9EE4A8 },
        { "",                                                         0xFF000000 },
        { "OPEN-SOURCE LIBRARIES: SDL2, VULKAN, KOKORO-ONNX",         0xFFB0BCCB },
        { "PRESS ANY KEY OR CLICK TO RETURN TO TITLE SCREEN",         0xFFFFE088 },
    };
    int n = (int)(sizeof(lines) / sizeof(lines[0]));
    int y = y0 + 10;
    for (int i = 0; i < n; i++) {
        if (lines[i].text[0]) {
            int tw = (int)strlen(lines[i].text) * 6;
            int tx = x0 + (bw - tw) / 2;
            if (tx < x0 + 8) tx = x0 + 8;
            draw_text(argb, w, h, tx, y, lines[i].text, lines[i].col);
        }
        y += (i == 5 || i == 14) ? 7 : 12;
    }
}
