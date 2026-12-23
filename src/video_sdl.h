#ifndef ALBION_VIDEO_SDL_H
#define ALBION_VIDEO_SDL_H

#include "albion_3d_scene.h"
#include "cpu.h"
#include <SDL.h>

/* The parts of the window that input_sdl.c needs. The rest of the interface is in dos.h. */

SDL_Window *video_window(void);

/* Present a frame if the last one is more than 33 ms old */
void video_present_if_due(CPU *c);

/* Map a window position to the game's screen, taking the active view into account.
   *gx and *gy keep their values if nothing is on screen yet. */
void video_window_to_game(int mx, int my, int *gx, int *gy);

/* The other way round: where the window shows this position of the game's screen. False if it is unknown. */
bool video_game_to_window(int gx, int gy, int *mx, int *my);

/* Call when the game opens a pop-up menu for a click at (gx, gy) of its screen */
void video_window_opens_at(int gx, int gy);

/* The view that our own 3D renderer shows. False if it shows none. */
bool video_3d_view(View3D *out);

/* Whether the last mapped position was on a floating portrait of the 2D view */
bool video_mouse_on_portrait(void);

/* The width of the game's screen that is shown: less than g_fb_w while artwork is centred */
int video_screen_columns(void);

/* The column of the picture, which our own menus are drawn on, that shows the game's column gx */
int video_picture_column(int gx);

/* The 480x240 picture of the modern 2D view, made from the last rendered screen */
const uint32_t *video_compose_2d_view(CPU *c, bool has_window);

void video_toggle_classic_gfx(void);
void video_toggle_fullscreen(void);
void video_zoom_2d(int direction);

/* The first row of the picture that is on the screen: zooming the 2D map cuts off its edges */
int video_first_visible_row(void);

void video_save_screenshot(void);

#endif /* ALBION_VIDEO_SDL_H */
