#ifndef ALBION_MODERN_UI_H
#define ALBION_MODERN_UI_H

#include "dos.h"
#include <SDL.h>
#include <stdint.h>
#include <stdbool.h>

/* Persistent user configuration (~/.config/albion-linux/config.ini) */
void config_load(VideoConfig *cfg);
void config_save(const VideoConfig *cfg);

/* In-game HUD toast notifications & Modern/TTS tabs integrated into Albion's Options menu */
void hud_show_toast(const char *msg);
void hud_toggle_help(void);
void hud_set_classic_options_open(bool open);
bool hud_is_classic_options_open(void);
bool hud_is_menu_open(void);
void hud_set_mouse_pos(int gx, int gy);
void hud_get_mouse_pos(int *gx, int *gy);
/* Hover interactable cursor state (bitmask from Albion Get_event_triggers / NPC check) */
void hud_set_hover_triggers(uint16_t triggers);
/* Quicksave (F5) / Quickload (F9 or Shift+F5) requests consumed safely in main.c */
#define HUD_MSG_CANNOT_SAVE "CAN'T SAVE RIGHT NOW"
#define HUD_MSG_CANNOT_LOAD "CAN'T LOAD RIGHT NOW"
void hud_request_quicksave(void);
void hud_request_quickload(void);
bool hud_consume_quicksave(void);
bool hud_consume_quickload(void);
/* Returns true if the click was consumed by the Options tab bar or Modern/TTS panel */
bool hud_handle_click(int gx, int gy, VideoConfig *cfg, SDL_Window *window);
/* Rows of the MODERN tab, for moving through them with a controller */
#define MODERN_ROWS 12
void hud_render(uint32_t *argb, int w, int h, const VideoConfig *cfg, uint32_t now_ms);
/* Expanded Credits & Copyright screen shown after CREDITS.SMK */
void hud_render_credits_frame(uint32_t *argb, int w, int h);

/* Instant BMP screenshot saver (~/Pictures/Albion/albion_YYYYMMDD_HHMMSS.bmp) */
bool hud_save_screenshot(const uint32_t *argb, int w, int h, char *out_path, size_t out_sz);

#endif /* ALBION_MODERN_UI_H */
