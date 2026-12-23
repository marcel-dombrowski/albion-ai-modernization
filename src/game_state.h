#ifndef ALBION_GAME_STATE_H
#define ALBION_GAME_STATE_H

#include "cpu.h"
#include <stdbool.h>
#include <stdint.h>

/* Resolve one of the game's memory handles, 0 if it is not valid */
uint32_t mem_handle_to_ptr(CPU *c, uint32_t handle);

/* Any of the out pointers may be NULL */
void query_albion_screen_state(CPU *c, uint16_t *out_screen_type,
                               bool *out_has_window_mod, uint16_t *out_top_screen_level);

/* True for screens drawn into the left 360 pixels only (inventory, dialogs, combat, camp) */
bool is_left_anchored_360_screen(CPU *c);
bool is_in_2d_map_screen(CPU *c, bool *out_has_window_mod);
bool is_in_3d_map_screen(CPU *c, bool *out_has_window_mod);

/* Walking around with no window or menu open */
bool is_in_2d_explore(CPU *c);
bool is_in_3d_explore(CPU *c);

/* On a map with nothing going on that a save or load could disturb */
bool is_safe_to_save(CPU *c);

/* 3D camera. Pitch goes beyond what the game itself can show; the Vulkan view uses all of it. */
void    camera3d_turn(CPU *c, int32_t delta_units);
void    camera3d_pitch(CPU *c, int32_t delta_px);
int32_t camera3d_get_pitch(void);
void    camera3d_reset_pitch(void);

#endif /* ALBION_GAME_STATE_H */
