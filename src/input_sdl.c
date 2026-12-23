/* Keyboard, mouse and controller: SDL events in, DOS keyboard and mouse services out */
#include "compare_3d.h"
#include "albion_addrs.h"
#include "audio_sdl.h"
#include "dos.h"
#include "game_hooks.h"
#include "game_state.h"
#include "gamepad_sdl.h"
#include "input_sdl.h"
#include "map2d_view.h"
#include "modern_ui.h"
#include "tts_engine.h"
#include "vga.h"
#include "video_sdl.h"
#include <SDL.h>
#include <stdlib.h>
#include <string.h>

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
static uint32_t g_mouse_cb_addr = 0;
static uint16_t g_mouse_cb_mask = 0;

/* 3D mouselook and strafing */
static bool     g_captured = false;
static uint32_t g_last_snap_ms = 0;
static bool     g_mmb_mouselook = false;
static bool     g_strafe_a_held = false;
static bool     g_strafe_d_held = false;
static float    g_yaw_accum = 0.0f;
static float    g_pitch_accum = 0.0f;
static bool     g_settling = false;                 /* The mouse was released, its pointer is not in place yet */
static uint32_t g_release_ms, g_pointer_ms;         /* When that was, and when the pointer was last put */
static int      g_pointer_x = -1, g_pointer_y = -1; /* somewhere in the window */

/* Until the game has drawn its menu or screen, the place for the pointer can change */
#define POINTER_SETTLE_MS     100u /* It is final when it was the same for this long */
#define POINTER_SETTLE_MAX_MS 500u

typedef struct InputState {
    bool in_3d_explore;
    bool captured; /* the mouse turns the 3D camera instead of moving the cursor */
} InputState;

void input_reset(void) {
    g_kbd_head = g_kbd_tail = 0;
    g_last_scancode = 0;
    g_mouse_x = 180;
    g_mouse_y = 120;
    g_mouse_buttons = 0;
    g_mouse_mickey_x = g_mouse_mickey_y = 0;
    g_mouse_cb_addr = 0;
    g_mouse_cb_mask = 0;
    g_captured = false;
    g_settling = false;
    g_mmb_mouselook = false;
    g_strafe_a_held = g_strafe_d_held = false;
}

bool input_left_button_held(void) {
    return (g_mouse_buttons & 1u) != 0u;
}

bool input_is_mmb_mouselook(void) { return g_mmb_mouselook; }

/* ---- DOS services ---- */

uint8_t kbd_last_scancode(void) { return g_last_scancode; }
bool    kbd_has_key(void)       { return g_kbd_head != g_kbd_tail; }

static void kbd_push_key(uint8_t scancode, uint8_t ascii) {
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
            if (!video_config()->headless) SDL_Delay(5);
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

static void mouse_set_state(int x, int y, uint16_t buttons) {
    g_mouse_mickey_x += x - g_mouse_x;
    g_mouse_mickey_y += y - g_mouse_y;
    g_mouse_x = x;
    g_mouse_y = y;
    g_mouse_buttons = buttons;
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

/* ---- Sending input to the game ---- */

static void clamp_to_screen(int *gx, int *gy) {
    if (*gx < 0) *gx = 0;
    if (*gx >= video_screen_columns()) *gx = video_screen_columns() - 1;
    if (*gy < 0) *gy = 0;
    if (*gy >= g_fb_h) *gy = g_fb_h - 1;
}

/* Keep cursor free across the entire screen at all times (override DOS Push_MA box confinement)
   and keep Albion's internal cursor synced 1:1 with the host mouse position. */
static void sync_guest_mouse(CPU *c, int x, int y) {
    mem_w32(c, G_MOUSE_MIN_X, 0u);
    mem_w32(c, G_MOUSE_MAX_X, (uint32_t)(g_fb_w - 1));
    mem_w32(c, G_MOUSE_MIN_Y, 0u);
    mem_w32(c, G_MOUSE_MAX_Y, (uint32_t)(g_fb_h - 1));
    mem_w32(c, G_MOUSE_X, (uint32_t)x);
    mem_w32(c, G_MOUSE_Y, (uint32_t)y);
}

/* The game's callback adds the mouse movement that it gets to its position, but not while its cursor is
   hidden, as it is during mouselook. So it gets the new position, and no movement. */
static void call_mouse_handler(CPU *c, uint16_t cond, uint16_t buttons, int gx, int gy) {
    sync_guest_mouse(c, gx, gy);
    cpu_invoke_far_cb(c, g_mouse_cb_addr, (uint32_t)cond, (uint32_t)buttons, (uint32_t)gx, (uint32_t)gy, 0u, 0u);
}

static void pad_send_key(CPU *c, uint8_t sc, uint8_t ascii, bool down) {
    if (sc < 128u) mem_w8(c, G_KEY_STATE + sc, down ? 1u : 0u);
    if (down) {
        kbd_push_key(sc, ascii);
        cpu_invoke_irq(c, 0x09u);
    } else {
        g_last_scancode = (uint8_t)(sc | 0x80u);
        cpu_invoke_irq(c, 0x09u);
    }
}

static void pad_move_cursor(CPU *c, int gx, int gy) {
    clamp_to_screen(&gx, &gy);
    mouse_set_state(gx, gy, g_mouse_buttons);
    hud_set_mouse_pos(video_picture_column(gx), gy);
    if (g_mouse_cb_addr && (0x01u & g_mouse_cb_mask)) {
        call_mouse_handler(c, 0x01u, g_mouse_buttons, gx, gy);
    }
}

static bool g_mouse_to_panel = false; /* Mouse events are for a party portrait, not for the map */

static void send_click(CPU *c, int gx, int gy, uint16_t btn_mask) {
    map2d_route_mouse(c, g_mouse_to_panel);
    pad_move_cursor(c, gx, gy);
    if (!g_mouse_cb_addr) return;
    uint16_t down_cond = (btn_mask & 1u) ? 0x02u : 0x08u;
    uint16_t up_cond   = (btn_mask & 1u) ? 0x04u : 0x10u;
    mouse_set_state(gx, gy, btn_mask);
    if (down_cond & g_mouse_cb_mask) call_mouse_handler(c, down_cond, btn_mask, gx, gy);
    mouse_set_state(gx, gy, 0u);
    if (up_cond & g_mouse_cb_mask) call_mouse_handler(c, up_cond, 0u, gx, gy);
}

static void pad_send_click(CPU *c, int gx, int gy, uint16_t btn_mask) {
    g_mouse_to_panel = false;
    send_click(c, gx, gy, btn_mask);
}

static void pad_click_portrait(CPU *c, int slot) {
    g_mouse_to_panel = true;
    send_click(c, 4 + slot * 28 + 17, 215, 1u);
}

static void pad_hud_click(int gx, int gy) {
    hud_handle_click(gx, gy, video_config(), video_window());
}

/* ---- SDL events ---- */

static void clean_exit_now(CPU *c) {
    c->running = false;
    tts_shutdown();
    audio_shutdown();
    video_shutdown();
    dos_shutdown();
    exit(0);
}

/* SDL puts the pointer back to where it was before mouselook. Put it on the game's cursor instead. */
static void place_released_pointer(CPU *c) {
    uint32_t now = SDL_GetTicks();
    int x = 0, y = 0;
    if (!g_settling || !video_game_to_window((int16_t)mem_r16(c, G_MOUSE_X), (int16_t)mem_r16(c, G_MOUSE_Y), &x, &y)) return;
    if (abs(x - g_pointer_x) > 1 || abs(y - g_pointer_y) > 1) {
        g_pointer_x = x;
        g_pointer_y = y;
        g_pointer_ms = now;
    }
    SDL_WarpMouseInWindow(video_window(), x, y);
    if (now - g_pointer_ms > POINTER_SETTLE_MS || now - g_release_ms > POINTER_SETTLE_MAX_MS) g_settling = false;
}

/* Returns whether the mouse is captured */
static bool update_mouse_capture(CPU *c, bool in_3d_explore) {
    const VideoConfig *cfg = video_config();
    SDL_Window *window = video_window();
    /* Auto-capture mouse in 3D exploration when mouselook is on; auto-release in 2D, menus, dialogs, combat */
    bool want_capture = (in_3d_explore && (cfg->mouselook_3d || g_mmb_mouselook));
    if (want_capture != g_captured) {
        g_captured = want_capture;
        SDL_SetWindowGrab(window, want_capture ? SDL_TRUE : SDL_FALSE);
        SDL_SetRelativeMouseMode(want_capture ? SDL_TRUE : SDL_FALSE);
        SDL_ShowCursor(SDL_DISABLE);
        /* Hide Albion's internal 2D software mouse cursor (0x38369A = Mouse_hidden counter) while captured in 3D */
        mem_w16(c, G_MOUSE_HIDDEN, want_capture ? 100u : 0u);
        g_yaw_accum = 0.0f;
        g_pitch_accum = 0.0f;
        if (want_capture) {
            /* What the mouse did before must not turn the camera */
            SDL_PumpEvents();
            SDL_FlushEvent(SDL_MOUSEMOTION);
        } else {
            g_release_ms = SDL_GetTicks();
            g_pointer_x = g_pointer_y = -1;
        }
        g_settling = !want_capture;
    }
    if (want_capture) {
        /* Keep Albion's internal mouse coords inside the 3D viewport (center) so Customkeys_3D
           receives WASD/arrow keyboard events, while keeping the software cursor hidden. */
        mem_w16(c, G_MOUSE_HIDDEN, 100u);
        g_mouse_x = g_fb_w / 2;
        g_mouse_y = 96;
        mem_w32(c, G_MOUSE_X, (uint32_t)g_mouse_x);
        mem_w32(c, G_MOUSE_Y, (uint32_t)g_mouse_y);
    }
    place_released_pointer(c);
    return want_capture;
}

/* Port hotkeys. Returns false if the key belongs to the game. */
static bool handle_hotkey(CPU *c, const SDL_KeyboardEvent *key, const InputState *s) {
    VideoConfig *cfg = video_config();
    SDL_Keycode sym = key->keysym.sym;
    SDL_Keymod mod = key->keysym.mod;
    if ((sym == SDLK_F4 && (mod & KMOD_ALT)) ||
        (sym == SDLK_q && (mod & KMOD_CTRL))) {
        clean_exit_now(c);
    } else if (sym == SDLK_PRINTSCREEN || (sym == SDLK_p && (mod & KMOD_CTRL))) {
        video_save_screenshot();
    } else if (sym == SDLK_F12) {
        hud_toggle_help();
    } else if (sym == SDLK_F11) {
        video_toggle_fullscreen();
    } else if (sym == SDLK_F10 || sym == SDLK_BACKQUOTE) {
        video_toggle_classic_gfx();
    } else if (sym == SDLK_F1) {
        static const char *spnames[] = {"GAME SPEED: 1.0X", "GAME SPEED: 1.5X", "GAME SPEED: 2.0X"};
        cfg->game_speed = (cfg->game_speed + 1) % 3;
        dos_set_speed_mode(cfg->game_speed);
        config_save(cfg);
        hud_show_toast(spnames[cfg->game_speed]);
    } else if (sym == SDLK_F2) {
        static const char *fnames[] = {
            "FILTER: NEAREST", "FILTER: LINEAR", "FILTER: SHARP",
            "FILTER: CRT TRINITRON", "FILTER: CRT FLAT PVM", "FILTER: CRT SHADOW",
            "FILTER: HD PIXEL (XBR)"
        };
        cfg->filter_mode = (cfg->filter_mode + 1) % FILTER_COUNT;
        config_save(cfg);
        hud_show_toast(fnames[cfg->filter_mode]);
    } else if (sym == SDLK_F3) {
        cfg->tts_enabled = !cfg->tts_enabled;
        tts_set_enabled(cfg->tts_enabled);
        config_save(cfg);
        hud_show_toast(cfg->tts_enabled ? "TTS SPEECH: ON" : "TTS SPEECH: OFF");
    } else if (sym == SDLK_F4 && !(mod & KMOD_ALT)) {
        audio_toggle_mute();
        hud_show_toast(audio_is_muted() ? "AUDIO: MUTED" : "AUDIO: UNMUTED");
    } else if (sym == SDLK_F5) {
        if (mod & KMOD_SHIFT) {
            hud_request_quickload();
        } else {
            hud_request_quicksave();
        }
    } else if (sym == SDLK_F6 || (sym == SDLK_TAB && s->in_3d_explore)) {
        cfg->mouselook_3d = !cfg->mouselook_3d;
        hud_show_toast(cfg->mouselook_3d ? "3D MOUSELOOK: ON (TAB/F6 TO RELEASE)" : "3D MOUSELOOK: OFF (TAB/F6 TO CAPTURE)");
    } else if (sym == SDLK_F7) {
        cfg->snap_turn_3d = !cfg->snap_turn_3d;
        config_save(cfg);
        hud_show_toast(cfg->snap_turn_3d ? "3D SNAP-TURN (30 DEG): ON" : "3D SNAP-TURN: OFF");
    } else if (sym == SDLK_F8) {
        cfg->comfort_3d = !cfg->comfort_3d;
        config_save(cfg);
        hud_show_toast(cfg->comfort_3d ? "3D COMFORT MODE: ON" : "3D COMFORT MODE: OFF");
    } else if (sym == SDLK_F9) {
        hud_request_quickload();
    } else {
        return false;
    }
    return true;
}

static void handle_key_down(CPU *c, const SDL_Event *ev, const InputState *s) {
    if (handle_hotkey(c, &ev->key, s)) return;
    const VideoConfig *cfg = video_config();
    SDL_Keycode sym = ev->key.keysym.sym;

    /* Modern 3D Controls: WASD (A/D = strafe left/right), Q/E = turn, Arrows = move/turn */
    if (s->in_3d_explore && cfg->snap_turn_3d &&
        (sym == SDLK_LEFT || sym == SDLK_RIGHT || sym == SDLK_q || sym == SDLK_e)) {
        uint32_t tnow = SDL_GetTicks();
        if (tnow - g_last_snap_ms >= 180u) {
            g_last_snap_ms = tnow;
            /* 30 degrees = 16384 / 12 = 1365 units */
            int32_t dir = (sym == SDLK_LEFT || sym == SDLK_q) ? 1365 : -1365;
            camera3d_turn(c, dir);
        }
        return;
    }
    bool want_strafe = false;
    SDL_Keycode mapped = sym;
    if (s->in_3d_explore) {
        if (sym == SDLK_w)      mapped = SDLK_UP;
        else if (sym == SDLK_s) mapped = SDLK_DOWN;
        else if (sym == SDLK_a) { mapped = SDLK_LEFT;  want_strafe = true; g_strafe_a_held = true; }
        else if (sym == SDLK_d) { mapped = SDLK_RIGHT; want_strafe = true; g_strafe_d_held = true; }
        else if (sym == SDLK_q) mapped = SDLK_LEFT;
        else if (sym == SDLK_e) mapped = SDLK_RIGHT;
        if (ev->key.repeat &&
            (mapped == SDLK_UP || mapped == SDLK_DOWN || mapped == SDLK_LEFT || mapped == SDLK_RIGHT)) {
            return;
        }
    } else if (is_in_2d_explore(c)) {
        /* Modern 2D WASD movement alongside mouse click-to-move */
        if (sym == SDLK_w)      mapped = SDLK_UP;
        else if (sym == SDLK_s) mapped = SDLK_DOWN;
        else if (sym == SDLK_a) mapped = SDLK_LEFT;
        else if (sym == SDLK_d) mapped = SDLK_RIGHT;
    }
    if (want_strafe) {
        /* Hold Alt (0x38) directly in Albion's key-state table (read by SYSTEM_GetKeyFlags 0x289EB0) */
        mem_w8(c, G_KEY_STATE + 0x38u, 1u);
    }
    uint8_t sc = sdl_to_dos_scancode(mapped);
    if (sc < 128u) mem_w8(c, G_KEY_STATE + sc, 1u);
    uint8_t ascii = (mapped >= 0 && mapped < 128) ? (uint8_t)mapped : 0;
    kbd_push_key(sc, ascii);
    cpu_invoke_irq(c, 0x09u);
}

static void handle_key_up(CPU *c, const SDL_Event *ev, const InputState *s) {
    bool was_strafe = false;
    bool in_2d_explore = is_in_2d_explore(c);
    SDL_Keycode mapped = ev->key.keysym.sym;
    if (s->in_3d_explore || g_strafe_a_held || g_strafe_d_held) {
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
    if (sc < 128u) mem_w8(c, G_KEY_STATE + sc, 0u);
    g_last_scancode = (uint8_t)(sc | 0x80u);
    cpu_invoke_irq(c, 0x09u);
    if (was_strafe && !g_strafe_a_held && !g_strafe_d_held) {
        mem_w8(c, G_KEY_STATE + 0x38u, 0u);
    }
}

static void handle_mouse_wheel(CPU *c, const SDL_Event *ev) {
    if (is_in_2d_explore(c)) {
        video_zoom_2d(ev->wheel.y > 0 ? 1 : -1);
    } else {
        /* Mouse wheel scrolls dialogue/inventory/spell lists via Up/Down arrow pulse */
        uint8_t sc = (ev->wheel.y > 0) ? 0x48u : 0x50u;
        kbd_push_key(sc, 0);
        cpu_invoke_irq(c, 0x09u);
        g_last_scancode = (uint8_t)(sc | 0x80u);
        cpu_invoke_irq(c, 0x09u);
    }
}

static void handle_mouse(CPU *c, const SDL_Event *ev, const InputState *s) {
    VideoConfig *cfg = video_config();
    if (ev->type == SDL_MOUSEBUTTONDOWN && ev->button.button == SDL_BUTTON_MIDDLE) {
        g_mmb_mouselook = true;
    } else if (ev->type == SDL_MOUSEBUTTONUP && ev->button.button == SDL_BUTTON_MIDDLE) {
        g_mmb_mouselook = false;
    }
    if (s->captured && ev->type == SDL_MOUSEMOTION) {
        /* 1:1 visual X/Y sensitivity (4.5 yaw-units : 0.55 horizon-px = ~8.2:1 matching 3D FOV)
           scaled by user-configurable mouse_sens (0.5x .. 2.0x) */
        static const float kSens[5] = { 0.50f, 0.75f, 1.00f, 1.50f, 2.00f };
        float sens = kSens[cfg->mouse_sens % 5];
        g_yaw_accum   += -(float)ev->motion.xrel * 4.5f * sens;
        g_pitch_accum += -(float)ev->motion.yrel * 0.55f * sens;
        int32_t dyaw = (int32_t)g_yaw_accum;
        int32_t dpitch = (int32_t)g_pitch_accum;
        if (dyaw != 0) {
            g_yaw_accum -= (float)dyaw;
            camera3d_turn(c, dyaw);
        }
        if (dpitch != 0) {
            g_pitch_accum -= (float)dpitch;
            camera3d_pitch(c, dpitch);
        }
        return;
    }
    if (g_settling && ev->type == SDL_MOUSEMOTION) return; /* The pointer is not in place yet */
    int mx, my;
    Uint32 b = SDL_GetMouseState(&mx, &my);
    uint16_t dos_b = 0;
    if (b & SDL_BUTTON(SDL_BUTTON_LEFT))  dos_b |= 1u;
    if (b & SDL_BUTTON(SDL_BUTTON_RIGHT)) dos_b |= 2u;
    if (b & SDL_BUTTON(SDL_BUTTON_MIDDLE)) dos_b |= 4u;

    int gx, gy;
    if (s->captured) {
        /* In captured 3D mouselook, clicks interact with whatever is under the center crosshair */
        gx = g_fb_w / 2;
        gy = 96;
    } else {
        gx = g_settling ? (int16_t)mem_r16(c, G_MOUSE_X) : g_mouse_x;
        gy = g_settling ? (int16_t)mem_r16(c, G_MOUSE_Y) : g_mouse_y;
        if (!g_settling) video_window_to_game(mx, my, &gx, &gy);
    }
    clamp_to_screen(&gx, &gy);
    g_mouse_to_panel = video_mouse_on_portrait();
    map2d_route_mouse(c, g_mouse_to_panel);

    hud_set_mouse_pos(video_picture_column(gx), gy);
    if (ev->type == SDL_MOUSEBUTTONDOWN && ev->button.button == SDL_BUTTON_LEFT) {
        if (hud_handle_click(video_picture_column(gx), gy, cfg, video_window())) {
            return;
        }
    }
    if (hud_is_menu_open()) {
        return;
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

    mouse_set_state(gx, gy, dos_b);

    if (g_mouse_cb_addr && (cond & g_mouse_cb_mask)) {
        call_mouse_handler(c, cond, dos_b, gx, gy);
    }
}

void video_poll_events(CPU *c) {
    if (!c->running) return;
    const VideoConfig *cfg = video_config();
    if (cfg->headless) {
        if (hooks_test_wants_inventory()) {
            pad_send_key(c, 0x3Bu, 0, true); /* F1 */
            pad_send_key(c, 0x3Bu, 0, false);
        }
        video_present(c);
        return;
    }
    video_present_if_due(c);

    map2d_route_mouse(c, g_mouse_to_panel); /* the game may have made new mouse areas */

    InputState state;
    state.in_3d_explore = is_in_3d_explore(c);
    state.captured = update_mouse_capture(c, state.in_3d_explore);

    GamepadHooks pad_hooks = {
        .in_3d_explore = state.in_3d_explore,
        .in_2d_explore = is_in_2d_explore(c),
        .in_modern_menu = hud_is_menu_open(),
        .in_classic_options = hud_is_classic_options_open(),
        .fb_w = g_fb_w,
        .fb_h = g_fb_h,
        .screen_columns = video_screen_columns(),
        .mouse_sens = cfg->mouse_sens,
        .apply_3d_yaw = camera3d_turn,
        .apply_3d_pitch = camera3d_pitch,
        .send_key = pad_send_key,
        .send_click = pad_send_click,
        .click_portrait = pad_click_portrait,
        .move_cursor = pad_move_cursor,
        .toggle_classic_gfx = video_toggle_classic_gfx,
        .hud_click = pad_hud_click
    };

    if (compare_3d_wants_click(SDL_GetTicks())) pad_send_click(c, 180, 100, 1u);

    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_KEYDOWN || ev.type == SDL_MOUSEMOTION || ev.type == SDL_MOUSEBUTTONDOWN) {
            gamepad_notify_kbm_activity();
        }
        switch (ev.type) {
            case SDL_CONTROLLERDEVICEADDED:
            case SDL_CONTROLLERDEVICEREMOVED:
            case SDL_CONTROLLERBUTTONDOWN:
            case SDL_CONTROLLERBUTTONUP:
                gamepad_handle_event(c, &ev, &pad_hooks);
                break;
            case SDL_QUIT:
                clean_exit_now(c);
                break;
            case SDL_WINDOWEVENT:
                if (ev.window.event == SDL_WINDOWEVENT_CLOSE) {
                    clean_exit_now(c);
                } else if (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED && state.captured) {
                    SDL_SetWindowGrab(video_window(), SDL_TRUE);
                    SDL_SetRelativeMouseMode(SDL_TRUE);
                    SDL_ShowCursor(SDL_DISABLE);
                }
                break;
            case SDL_KEYDOWN:    handle_key_down(c, &ev, &state); break;
            case SDL_KEYUP:      handle_key_up(c, &ev, &state); break;
            case SDL_MOUSEWHEEL: handle_mouse_wheel(c, &ev); break;
            case SDL_MOUSEMOTION:
            case SDL_MOUSEBUTTONDOWN:
            case SDL_MOUSEBUTTONUP:
                handle_mouse(c, &ev, &state);
                break;
            default: break;
        }
    }
    gamepad_update(c, &pad_hooks);
}
