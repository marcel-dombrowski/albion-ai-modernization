#pragma once
#include "cpu.h"
#include <stdbool.h>
#include <stdint.h>

/*
 * The game's windows (pop-up menus, messages, questions, texts) over the native 3D view.
 *
 * The game draws a window into its own 480x240 screen, over its own small picture of the world. Here
 * the window is taken out of that screen without the picture, so that it can go over our view. What
 * belongs to a window follows from how the game draws one, not from its colours.
 */

/* Which part of the output shows which part of the game's screen: output = o + game * s */
typedef struct {
    float ox, oy, sx, sy;
} WindowPlace;

/* A picture with transparent parts (ARGB, straight alpha) in game pixels, and its place on the output */
typedef struct {
    const uint32_t *argb;
    int   w, h;
    float x, y, sx, sy;
} WindowLayer;

/* Call at HOOK_TEXT_WINDOW and HOOK_TEXT_WINDOW_PORTRAIT, before the game draws the text window */
void window3d_text_window_opens(CPU *c);

/*
 * A conversation is a screen of its own over the map, with portraits, names and texts. It is taken out
 * of the game's screen by comparing with what the game had there before it drew them: call these at
 * the HOOK_* addresses of the same names, and window3d_module_opens at HOOK_MODULE_INIT.
 */
void window3d_module_opens(CPU *c);
void window3d_conversation_map_drawn(CPU *c);
void window3d_shade_rect(CPU *c);
void window3d_conversation_drawn(void);

/* Include the conversation in what window3d_compose shows. The windows then stay where the game has them. */
void window3d_set_conversation(bool shown);

/* Find the open windows. False if one of them cannot be taken out of the screen. A window that the game
   has not drawn yet is left out. */
bool window3d_find(CPU *c);

/* Is the first window a pop-up menu? */
bool window3d_is_menu(void);

/* Move the place as little as needed to have the windows completely inside the output */
void window3d_keep_inside(WindowPlace *p, int out_w, int out_h);

/* Is this point of the game's screen inside a window? */
bool window3d_hit(int gx, int gy);

/* The windows and the mouse cursor, as a layer that covers the whole output */
bool window3d_compose(CPU *c, const WindowPlace *p, int out_w, int out_h, int cursor_x, int cursor_y,
                      WindowLayer *out);
