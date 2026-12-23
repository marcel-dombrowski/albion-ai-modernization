#pragma once
#include "cpu.h"
#include "dos.h"
#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool  in_3d_explore;
    bool  in_2d_explore;
    bool  in_modern_menu;
    bool  in_classic_options;
    int   fb_w;
    int   fb_h;
    int   screen_columns; /* where the cursor can go */
    int   mouse_sens; /* 0..4 */
    void (*apply_3d_yaw)(CPU *c, int32_t delta);
    void (*apply_3d_pitch)(CPU *c, int32_t delta);
    void (*send_key)(CPU *c, uint8_t scancode, uint8_t ascii, bool down);
    void (*send_click)(CPU *c, int gx, int gy, uint16_t button_mask);
    void (*click_portrait)(CPU *c, int slot);
    void (*move_cursor)(CPU *c, int gx, int gy);
    void (*toggle_classic_gfx)(void);
    void (*hud_click)(int gx, int gy);
} GamepadHooks;

void gamepad_init(void);
void gamepad_shutdown(void);
void gamepad_handle_event(CPU *c, const SDL_Event *ev, const GamepadHooks *h);
void gamepad_update(CPU *c, const GamepadHooks *h);

/* True when user's last input came from an Xbox/game controller (switches HUD prompts to Xbox glyphs) */
bool gamepad_is_active(void);
void gamepad_notify_kbm_activity(void);
bool gamepad_is_connected(void);
