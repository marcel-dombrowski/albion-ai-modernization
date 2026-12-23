#ifndef ALBION_SCREEN_LAYOUT_H
#define ALBION_SCREEN_LAYOUT_H
#include "cpu.h"
#include <stdbool.h>
#include <stdint.h>

/*
 * How the game uses its 480x240 widescreen screen.
 *
 * The maps, conversations and the main menu use all 480 columns. Every other screen (inventory,
 * shops, combat, spell books, pictures ...) is artwork for the original 360 columns. While one of
 * them is open the game gets its original layout back, so nothing it places can pass column 359,
 * and the picture is shown in the middle of the screen with sides that the port paints.
 */
#define SCREEN_LAYOUT_W    480
#define SCREEN_LAYOUT_H    240
#define SCREEN_ARTWORK_W   360
#define SCREEN_ARTWORK_X   60  /* where column 0 of the artwork is shown */

/* At HOOK_COPY_SURFACE: does the game put its stone background over the screen, all of it or only the
   part above the panel, to start a new one? */
bool screen_layout_new_background(CPU *c);

/* Handles the addresses that decide the layout and draw the background. Call only in widescreen. */
void screen_layout_on_ip(CPU *c, uint32_t ip);

/* The game's screen holds 360-column artwork now */
bool screen_layout_is_artwork(void);

/* Move the artwork of a 480x240 picture to the middle and paint both sides */
void screen_layout_center(CPU *c, uint32_t *argb);

#endif
