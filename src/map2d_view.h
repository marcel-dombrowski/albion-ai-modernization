#ifndef ALBION_MAP2D_VIEW_H
#define ALBION_MAP2D_VIEW_H
#include "cpu.h"
#include <stdbool.h>
#include <stdint.h>

/*
 * The taller 2D map view: 30x15 tiles (480x240) instead of 30x12 (480x192).
 *
 * The game keeps its own screen, with the map in rows 0..191 and the stone panel below it. It
 * only draws more map into its scroll buffer. The rows that the panel covers are copied from there.
 */
#define MAP2D_W          480
#define MAP2D_H          240
#define MAP2D_PANEL_Y    192 /* first screen row of the panel */
#define MAP2D_CLASSIC_H  192

/* Handles the HOOK_MAP2D_* addresses. Returns whether the game continues somewhere else. */
bool map2d_on_ip(CPU *c, uint32_t ip);

/* Rows shown now: 240, or 192 with the original graphics */
int map2d_view_height(CPU *c);

/* Screen x where the map starts: 0, or more for maps narrower than the screen */
int map2d_view_x(CPU *c);

/* Put the map rows hidden behind the panel into rows 192.. of a 480x240 picture. Returns false, and
   changes nothing, while the screen shows another picture than the map. */
bool map2d_draw_hidden_rows(uint32_t *argb);

/* Draw the rows of the mouse cursor from first_row on into a w x h picture, with the cursor at (mx, my) */
void map2d_draw_cursor(CPU *c, uint32_t *argb, int w, int h, int mx, int my, int first_row);

/* Decide who gets mouse events below row 192: the panel (a portrait was clicked) or the map */
void map2d_route_mouse(CPU *c, bool to_panel);

#endif
