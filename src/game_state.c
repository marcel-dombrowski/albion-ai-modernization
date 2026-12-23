/* What the game is doing right now, read from its memory */
#include "albion_addrs.h"
#include "game_state.h"
#include "modern_ui.h"

uint32_t mem_handle_to_ptr(CPU *c, uint32_t handle) {
    if (handle == 0u || handle + 17u >= c->mem_size) return 0u;
    uint32_t entry = mem_r32(c, handle + 13u);
    if (entry == 0u || entry + 4u >= c->mem_size) return 0u;
    uint32_t ptr = mem_r32(c, entry);
    if (ptr == 0u || ptr + 34u * 37u >= c->mem_size) return 0u;
    return ptr;
}

static bool has_any_party_member(CPU *c) {
    for (int s = 0; s < 6; s++) {
        if (mem_r16(c, G_PARTY_MEMBERS + (uint32_t)s * 2u) != 0u) return true;
    }
    return false;
}

void query_albion_screen_state(CPU *c, uint16_t *out_screen_type,
                                      bool *out_has_window_mod, uint16_t *out_top_screen_level) {
    uint16_t mod_depth = mem_r16(c, G_MODULE_STACK_INDEX);
    if (mod_depth > 7u) mod_depth = 7u;
    uint16_t screen_type = 0u;
    uint16_t top_scr_lvl = 0u;
    bool has_win = false;
    for (uint16_t level = 0; level <= mod_depth; level++) {
        uint32_t entry = G_MODULE_STACK + (uint32_t)level * 30u;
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

bool is_left_anchored_360_screen(CPU *c) {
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

bool is_in_2d_map_screen(CPU *c, bool *out_has_window_mod) {
    if (mem_r16(c, G_IS_3D_MAP) != 0u) return false; /* _3D_map */
    if (mem_r16(c, G_MAP_NR) == 0u) return false; /* Map_nr */
    if (!has_any_party_member(c)) return false;
    if (hud_is_classic_options_open()) return false;
    uint16_t scr_type = 0u;
    bool has_win = false;
    query_albion_screen_state(c, &scr_type, &has_win, NULL);
    if (out_has_window_mod) *out_has_window_mod = has_win;
    return (scr_type == 1u);
}

bool is_in_2d_explore(CPU *c) {
    bool has_win = false;
    return is_in_2d_map_screen(c, &has_win) && !has_win && !hud_is_menu_open();
}

bool is_in_3d_map_screen(CPU *c, bool *out_has_window_mod) {
    if (mem_r16(c, G_IS_3D_MAP) == 0u || mem_r16(c, G_VIEW3D_WIDTH) == 0u) return false;
    if (hud_is_menu_open() || hud_is_classic_options_open()) return false;
    uint16_t scr_type = 0u;
    query_albion_screen_state(c, &scr_type, out_has_window_mod, NULL);
    return scr_type == 2u || (scr_type == 0u && mem_r16(c, G_MODULE_STACK_INDEX) <= 1u);
}

bool is_in_3d_explore(CPU *c) {
    bool has_win = false;
    return is_in_3d_map_screen(c, &has_win) && !has_win;
}

bool is_safe_to_save(CPU *c) {
    if (mem_r16(c, G_MODULE_STACK_INDEX) != 1u) return false;
    if (mem_r16(c, G_RESTART_GAME_FLAG) != 0u || mem_r16(c, G_QUIT_GAME_FLAG) != 0u) return false;
    if (mem_r16(c, G_MAP_ACTIVE) == 0u || mem_r16(c, G_IN_DIALOGUE) != 0u || mem_r16(c, G_MAP2D_SCRIPT_CAMERA) != 0u) return false;
    uint16_t screen_type = 0u;
    query_albion_screen_state(c, &screen_type, NULL, NULL);
    return (screen_type == 1u && is_in_2d_explore(c)) || (screen_type == 2u && is_in_3d_explore(c));
}

static int32_t g_pitch_3d = 0; /* Extended 3D vertical pitch: [-94..+93] native 3DM, [-220..-95] & [+94..+220] extended look */

void camera3d_turn(CPU *c, int32_t delta_units) {
    /* 0x34a48c is 16.16 fixed-point angle, high 16 bits in 0..0x3FFF (0x4000 = 360 deg) */
    uint32_t ang = mem_r32(c, G_CAM3D_ANGLE);
    ang = (ang + (uint32_t)(delta_units << 16)) & 0x3FFFFFFFu;
    mem_w32(c, G_CAM3D_ANGLE, ang);
}

void camera3d_pitch(CPU *c, int32_t delta_px) {
    /* 0x34a492 is I3DM.Horizon_Y: native 3DM clamps to [-94..+93].
       Track full extended pitch in [-220..+220] so player can look steeply up/down past the horizon! */
    g_pitch_3d += delta_px;
    if (g_pitch_3d < -220) g_pitch_3d = -220;
    if (g_pitch_3d >  220) g_pitch_3d =  220;
    int32_t hw = g_pitch_3d;
    if (hw < -94) hw = -94;
    if (hw >  93) hw =  93;
    mem_w16(c, G_CAM3D_HORIZON_Y, (uint16_t)(int16_t)hw);
}

int32_t camera3d_get_pitch(void) { return g_pitch_3d; }
void camera3d_reset_pitch(void)  { g_pitch_3d = 0; }
