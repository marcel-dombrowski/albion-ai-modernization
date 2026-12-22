#include "albion_addrs.h"
#include "gamepad_sdl.h"
#include "modern_ui.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static SDL_GameController *g_pad = NULL;
static SDL_JoystickID      g_pad_id = -1;
static bool                g_pad_active = false;

/* Held movement key states for clean press/release edges */
static bool g_held_w = false, g_held_s = false, g_held_a = false, g_held_d = false;
static bool g_held_strafe = false, g_held_sprint = false;
static bool g_rt_was_down = false;

/* 2D facing vector for proximity auto-interact */
static int  g_face_dx = 0, g_face_dy = 1;
static int  g_active_party_idx = 0;

/* Virtual cursor / grid state for menus & fallback UI */
static float g_cur_x = 240.0f, g_cur_y = 96.0f;
static int   g_menu_row = 0;
static uint32_t g_last_nav_ms = 0;
static uint32_t g_last_tick_ms = 0;

/* Right-stick fractional accumulators for silky-smooth 3D camera */
static float g_rs_yaw_acc = 0.0f;
static float g_rs_pitch_acc = 0.0f;

static float norm_axis(Sint16 raw, float deadzone) {
    float v = (float)raw / 32767.0f;
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    float av = fabsf(v);
    if (av < deadzone) return 0.0f;
    float s = (av - deadzone) / (1.0f - deadzone);
    return (v < 0.0f) ? -s : s;
}

static void open_first_controller(void) {
    if (g_pad) return;
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n; i++) {
        if (SDL_IsGameController(i)) {
            g_pad = SDL_GameControllerOpen(i);
            if (g_pad) {
                g_pad_id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pad));
                const char *name = SDL_GameControllerName(g_pad);
                fprintf(stderr, "[GAMEPAD] Connected: %s\n", name ? name : "Controller");
                char msg[96];
                snprintf(msg, sizeof(msg), "CONTROLLER CONNECTED: %.28s", name ? name : "XBOX PAD");
                hud_show_toast(msg);
                return;
            }
        }
    }
}

void gamepad_init(void) {
    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) == 0) {
        open_first_controller();
    }
    g_last_tick_ms = SDL_GetTicks();
}

void gamepad_shutdown(void) {
    if (g_pad) {
        SDL_GameControllerClose(g_pad);
        g_pad = NULL;
        g_pad_id = -1;
    }
}

bool gamepad_is_active(void)    { return g_pad_active && (g_pad != NULL); }
bool gamepad_is_connected(void) { return g_pad != NULL; }
void gamepad_notify_kbm_activity(void) { g_pad_active = false; }

static int count_party_slots(CPU *c, int slots[6]) {
    int cnt = 0;
    for (int s = 0; s < 6; s++) {
        if (mem_r16(c, G_PARTY_MEMBERS + (uint32_t)s * 2u) != 0u) {
            slots[cnt++] = s;
        }
    }
    return cnt;
}

static void set_move_key(CPU *c, const GamepadHooks *h, bool *state, bool want, uint8_t sc, bool strafe_alt) {
    if (*state == want) return;
    *state = want;
    if (strafe_alt) {
        bool any_strafe = (g_held_a || g_held_d);
        if (any_strafe != g_held_strafe) {
            g_held_strafe = any_strafe;
            mem_w8(c, G_KEY_STATE + 0x38u, any_strafe ? 1u : 0u);
        }
    }
    if (h && h->send_key) h->send_key(c, sc, 0, want);
}

static void release_all_movement(CPU *c, const GamepadHooks *h) {
    set_move_key(c, h, &g_held_w, false, 0x48u, false);
    set_move_key(c, h, &g_held_s, false, 0x50u, false);
    set_move_key(c, h, &g_held_a, false, 0x4Bu, true);
    set_move_key(c, h, &g_held_d, false, 0x4Du, true);
    if (g_held_strafe) {
        g_held_strafe = false;
        mem_w8(c, G_KEY_STATE + 0x38u, 0u);
    }
    if (g_held_sprint) {
        g_held_sprint = false;
        mem_w8(c, G_KEY_STATE + 0x1Du, 0u);
    }
}

static void pulse_key(CPU *c, const GamepadHooks *h, uint8_t sc, uint8_t ascii) {
    if (!h || !h->send_key) return;
    h->send_key(c, sc, ascii, true);
    h->send_key(c, sc, ascii, false);
}

/* Click a row/tab in our docked Modern Options HUD */
static void click_modern_row(const GamepadHooks *h, int row) {
    int w = (h->in_3d_explore) ? 360 : h->fb_w;
    int bw = 280;
    int x0 = (w - bw) / 2;
    int y0 = 14;
    int gx = x0 + 60;
    int gy = y0 + 18 + row * 11 + 4;
    hud_set_mouse_pos(gx, gy);
    if (h->hud_click) h->hud_click(gx, gy);
}

static void focus_modern_row(const GamepadHooks *h, int row) {
    int w = (h->in_3d_explore) ? 360 : h->fb_w;
    int bw = 280;
    int x0 = (w - bw) / 2;
    int y0 = 14;
    hud_set_mouse_pos(x0 + 60, y0 + 18 + row * 11 + 4);
}

void gamepad_handle_event(CPU *c, const SDL_Event *ev, const GamepadHooks *h) {
    if (ev->type == SDL_CONTROLLERDEVICEADDED) {
        open_first_controller();
        return;
    }
    if (ev->type == SDL_CONTROLLERDEVICEREMOVED) {
        if (g_pad && ev->cdevice.which == g_pad_id) {
            release_all_movement(c, h);
            SDL_GameControllerClose(g_pad);
            g_pad = NULL;
            g_pad_id = -1;
            g_pad_active = false;
            hud_show_toast("CONTROLLER DISCONNECTED");
        }
        return;
    }
    if (!g_pad || !h) return;

    if (ev->type == SDL_CONTROLLERBUTTONDOWN) {
        g_pad_active = true;
        Uint8 btn = ev->cbutton.button;

        /* 1. Docked Modern Options Menu: crisp native D-Pad row snapping & LB/RB tabs */
        if (h->in_modern_menu) {
            if (btn == SDL_CONTROLLER_BUTTON_DPAD_UP) {
                g_menu_row = (g_menu_row > 0) ? (g_menu_row - 1) : 10;
                focus_modern_row(h, g_menu_row);
            } else if (btn == SDL_CONTROLLER_BUTTON_DPAD_DOWN) {
                g_menu_row = (g_menu_row + 1) % 11;
                focus_modern_row(h, g_menu_row);
            } else if (btn == SDL_CONTROLLER_BUTTON_A) {
                click_modern_row(h, g_menu_row);
            } else if (btn == SDL_CONTROLLER_BUTTON_B || btn == SDL_CONTROLLER_BUTTON_START) {
                hud_toggle_help();
            } else if (btn == SDL_CONTROLLER_BUTTON_LEFTSHOULDER || btn == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) {
                /* Cycle tabs by clicking top tab bar */
                static int tab_x = 0;
                int w = (h->in_3d_explore) ? 360 : h->fb_w;
                int tx0 = (w - 280) / 2;
                int ntabs = h->in_classic_options ? 4 : 3;
                tab_x = (tab_x + (btn == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER ? 1 : (ntabs - 1))) % ntabs;
                int gx = tx0 + tab_x * (280 / ntabs) + 20;
                hud_set_mouse_pos(gx, 7);
                if (h->hud_click) h->hud_click(gx, 7);
            }
            return;
        }

        /* 2. 3D Exploration (True First-Person Console RPG Controls) */
        if (h->in_3d_explore) {
            int cx = h->fb_w / 2, cy = 96;
            int slots[6], nslots = count_party_slots(c, slots);
            switch (btn) {
                case SDL_CONTROLLER_BUTTON_A: /* Interact with center crosshair */
                    if (h->send_click) h->send_click(c, cx, cy, 1u);
                    break;
                case SDL_CONTROLLER_BUTTON_X: /* Examine / context menu at center crosshair */
                    if (h->send_click) h->send_click(c, cx, cy, 2u);
                    break;
                case SDL_CONTROLLER_BUTTON_B: /* Cancel / Back */
                    pulse_key(c, h, 0x01u, 27);
                    break;
                case SDL_CONTROLLER_BUTTON_Y: /* Open active party member's Inventory / Character Sheet */
                    if (nslots > 0 && h->send_click) {
                        int s = slots[g_active_party_idx % nslots];
                        int px = 4 + s * 28 + 17, py = 215;
                        h->send_click(c, px, py, 1u);
                        h->send_click(c, px, py, 1u);
                    }
                    break;
                case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
                case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
                    if (nslots > 1) {
                        g_active_party_idx = (g_active_party_idx +
                            (btn == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER ? 1 : (nslots - 1))) % nslots;
                        int s = slots[g_active_party_idx];
                        if (h->send_click) h->send_click(c, 4 + s * 28 + 17, 215, 1u);
                    }
                    break;
                case SDL_CONTROLLER_BUTTON_BACK:  /* Automap (M) */
                    pulse_key(c, h, 0x32u, 'm');
                    break;
                case SDL_CONTROLLER_BUTTON_START: /* Pause / Options (Esc) */
                    pulse_key(c, h, 0x01u, 27);
                    break;
                case SDL_CONTROLLER_BUTTON_DPAD_UP:    /* Quicksave (F5) */
                    hud_request_quicksave();
                    break;
                case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  /* Quickload (F9) */
                    hud_request_quickload();
                    break;
                case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  /* Camp / Rest (C) */
                    pulse_key(c, h, 0x2Eu, 'c');
                    break;
                case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: /* Modern Options (F12) */
                    hud_toggle_help();
                    break;
                default: break;
            }
            return;
        }

        /* 3. 2D Exploration (Direct Movement + Proximity Auto-Interact) */
        if (h->in_2d_explore) {
            int slots[6], nslots = count_party_slots(c, slots);
            int target_x = h->fb_w / 2 + g_face_dx * 18;
            int target_y = 96 + g_face_dy * 18;
            switch (btn) {
                case SDL_CONTROLLER_BUTTON_A: /* Proximity interact (talk/open/use) right in front of player */
                    if (h->send_click) h->send_click(c, target_x, target_y, 2u);
                    break;
                case SDL_CONTROLLER_BUTTON_X: /* Secondary / left-click target in front */
                    if (h->send_click) h->send_click(c, target_x, target_y, 1u);
                    break;
                case SDL_CONTROLLER_BUTTON_B: /* Cancel / Back */
                    pulse_key(c, h, 0x01u, 27);
                    break;
                case SDL_CONTROLLER_BUTTON_Y: /* Open active character's Inventory / Sheet */
                    if (nslots > 0 && h->send_click) {
                        int s = slots[g_active_party_idx % nslots];
                        int px = 4 + s * 28 + 17, py = 215;
                        h->send_click(c, px, py, 1u);
                        h->send_click(c, px, py, 1u);
                    }
                    break;
                case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
                case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
                    if (nslots > 1) {
                        g_active_party_idx = (g_active_party_idx +
                            (btn == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER ? 1 : (nslots - 1))) % nslots;
                        int s = slots[g_active_party_idx];
                        if (h->send_click) h->send_click(c, 4 + s * 28 + 17, 215, 1u);
                    }
                    break;
                case SDL_CONTROLLER_BUTTON_BACK:  /* Automap (M) */
                    pulse_key(c, h, 0x32u, 'm');
                    break;
                case SDL_CONTROLLER_BUTTON_START: /* Main / Options Menu (Esc) */
                    pulse_key(c, h, 0x01u, 27);
                    break;
                case SDL_CONTROLLER_BUTTON_LEFTSTICK: /* Quicksave */
                    hud_request_quicksave();
                    break;
                case SDL_CONTROLLER_BUTTON_RIGHTSTICK: /* Modern Options */
                    hud_toggle_help();
                    break;
                default: break;
            }
            return;
        }

        /* 4. Dialogue, Classic Menus, Inventory & Tactical Combat */
        switch (btn) {
            case SDL_CONTROLLER_BUTTON_A: /* Confirm / Advance dialogue / Select slot */
                if (h->send_click) h->send_click(c, (int)g_cur_x, (int)g_cur_y, 1u);
                break;
            case SDL_CONTROLLER_BUTTON_X: /* Context Menu (Equip / Use / Examine / Attack) */
                if (h->send_click) h->send_click(c, (int)g_cur_x, (int)g_cur_y, 2u);
                break;
            case SDL_CONTROLLER_BUTTON_B: /* Cancel / Exit Dialogue or Screen */
                pulse_key(c, h, 0x01u, 27);
                break;
            case SDL_CONTROLLER_BUTTON_Y: /* Space / Confirm */
                pulse_key(c, h, 0x39u, ' ');
                break;
            case SDL_CONTROLLER_BUTTON_DPAD_UP:
                g_cur_y -= 18.0f; if (g_cur_y < 4.0f) g_cur_y = 4.0f;
                if (h->move_cursor) h->move_cursor(c, (int)g_cur_x, (int)g_cur_y);
                pulse_key(c, h, 0x48u, 0);
                break;
            case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
                g_cur_y += 18.0f; if (g_cur_y > (float)(h->fb_h - 4)) g_cur_y = (float)(h->fb_h - 4);
                if (h->move_cursor) h->move_cursor(c, (int)g_cur_x, (int)g_cur_y);
                pulse_key(c, h, 0x50u, 0);
                break;
            case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
                g_cur_x -= 22.0f; if (g_cur_x < 4.0f) g_cur_x = 4.0f;
                if (h->move_cursor) h->move_cursor(c, (int)g_cur_x, (int)g_cur_y);
                pulse_key(c, h, 0x4Bu, 0);
                break;
            case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
                g_cur_x += 22.0f; if (g_cur_x > (float)(h->fb_w - 4)) g_cur_x = (float)(h->fb_w - 4);
                if (h->move_cursor) h->move_cursor(c, (int)g_cur_x, (int)g_cur_y);
                pulse_key(c, h, 0x4Du, 0);
                break;
            case SDL_CONTROLLER_BUTTON_START:
                pulse_key(c, h, 0x01u, 27);
                break;
            default: break;
        }
    }
}

void gamepad_update(CPU *c, const GamepadHooks *h) {
    if (!g_pad || !h) return;

    uint32_t now = SDL_GetTicks();
    float dt = (float)(now - g_last_tick_ms) / 1000.0f;
    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.05f)  dt = 0.05f;
    g_last_tick_ms = now;

    float lx = norm_axis(SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTX), 0.22f);
    float ly = norm_axis(SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTY), 0.22f);
    float rx = norm_axis(SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_RIGHTX), 0.18f);
    float ry = norm_axis(SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_RIGHTY), 0.18f);
    float lt = norm_axis(SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT), 0.25f);
    float rt = norm_axis(SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT), 0.35f);

    if (fabsf(lx) > 0.01f || fabsf(ly) > 0.01f || fabsf(rx) > 0.01f || fabsf(ry) > 0.01f || lt > 0.1f || rt > 0.1f) {
        g_pad_active = true;
    }

    /* RT edge-trigger: instant Modern Vulkan HD <-> Original 1995 Graphics toggle */
    bool rt_down = (rt > 0.35f);
    if (rt_down && !g_rt_was_down && !h->in_modern_menu) {
        if (h->toggle_classic_gfx) h->toggle_classic_gfx();
    }
    g_rt_was_down = rt_down;

    if (h->in_modern_menu) {
        release_all_movement(c, h);
        if (fabsf(ly) > 0.5f && now - g_last_nav_ms >= 170u) {
            g_last_nav_ms = now;
            if (ly < 0.0f) g_menu_row = (g_menu_row > 0) ? (g_menu_row - 1) : 10;
            else           g_menu_row = (g_menu_row + 1) % 11;
            focus_modern_row(h, g_menu_row);
        }
        return;
    }

    if (h->in_3d_explore) {
        /* Left Stick: 3D walk + strafe */
        set_move_key(c, h, &g_held_w, (ly < -0.25f), 0x48u, false);
        set_move_key(c, h, &g_held_s, (ly >  0.25f), 0x50u, false);
        set_move_key(c, h, &g_held_a, (lx < -0.25f), 0x4Bu, true);
        set_move_key(c, h, &g_held_d, (lx >  0.25f), 0x4Du, true);

        /* LT: Sprint (Ctrl) */
        bool want_sprint = (lt > 0.25f);
        if (want_sprint != g_held_sprint) {
            g_held_sprint = want_sprint;
            mem_w8(c, G_KEY_STATE + 0x1Du, want_sprint ? 1u : 0u);
        }

        /* Right Stick: smooth quadratic-curve analog 3D camera yaw & +-85 deg pitch */
        if (fabsf(rx) > 0.001f || fabsf(ry) > 0.001f) {
            static const float kSens[5] = { 0.50f, 0.75f, 1.00f, 1.50f, 2.00f };
            float sens = kSens[h->mouse_sens % 5];
            float sx = rx * (0.35f + 0.65f * fabsf(rx));
            float sy = ry * (0.35f + 0.65f * fabsf(ry));
            g_rs_yaw_acc   += -sx * 4200.0f * sens * dt;
            g_rs_pitch_acc += -sy * 380.0f  * sens * dt;
            int32_t dyaw = (int32_t)g_rs_yaw_acc;
            int32_t dpitch = (int32_t)g_rs_pitch_acc;
            if (dyaw != 0 && h->apply_3d_yaw) {
                g_rs_yaw_acc -= (float)dyaw;
                h->apply_3d_yaw(c, dyaw);
            }
            if (dpitch != 0 && h->apply_3d_pitch) {
                g_rs_pitch_acc -= (float)dpitch;
                h->apply_3d_pitch(c, dpitch);
            }
        }
        return;
    }

    if (h->in_2d_explore) {
        bool up = (ly < -0.25f) || SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_UP);
        bool dn = (ly >  0.25f) || SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN);
        bool lf = (lx < -0.25f) || SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT);
        bool rg = (lx >  0.25f) || SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT);

        set_move_key(c, h, &g_held_w, up, 0x48u, false);
        set_move_key(c, h, &g_held_s, dn, 0x50u, false);
        set_move_key(c, h, &g_held_a, lf, 0x4Bu, false);
        set_move_key(c, h, &g_held_d, rg, 0x4Du, false);

        if (up || dn || lf || rg) {
            g_face_dx = (rg ? 1 : 0) - (lf ? 1 : 0);
            g_face_dy = (dn ? 1 : 0) - (up ? 1 : 0);
        }

        /* Optional Right Stick distant-object inspection */
        if (fabsf(rx) > 0.05f || fabsf(ry) > 0.05f) {
            g_cur_x += rx * 220.0f * dt;
            g_cur_y += ry * 220.0f * dt;
            if (g_cur_x < 0.0f) g_cur_x = 0.0f;
            if (g_cur_x >= (float)h->fb_w) g_cur_x = (float)(h->fb_w - 1);
            if (g_cur_y < 0.0f) g_cur_y = 0.0f;
            if (g_cur_y >= (float)h->fb_h) g_cur_y = (float)(h->fb_h - 1);
            if (h->move_cursor) h->move_cursor(c, (int)g_cur_x, (int)g_cur_y);
        }
        return;
    }

    /* Dialogue / Classic Menus / Inventory / Combat fallback smooth stick pointer */
    release_all_movement(c, h);
    float mx = (fabsf(rx) > fabsf(lx)) ? rx : lx;
    float my = (fabsf(ry) > fabsf(ly)) ? ry : ly;
    if (fabsf(mx) > 0.05f || fabsf(my) > 0.05f) {
        g_cur_x += mx * 240.0f * dt;
        g_cur_y += my * 240.0f * dt;
        if (g_cur_x < 0.0f) g_cur_x = 0.0f;
        if (g_cur_x >= (float)h->fb_w) g_cur_x = (float)(h->fb_w - 1);
        if (g_cur_y < 0.0f) g_cur_y = 0.0f;
        if (g_cur_y >= (float)h->fb_h) g_cur_y = (float)(h->fb_h - 1);
        if (h->move_cursor) h->move_cursor(c, (int)g_cur_x, (int)g_cur_y);
    }
}
