#ifndef ALBION_VIDEO_SDL_H
#define ALBION_VIDEO_SDL_H

#include "cpu.h"
#include <SDL.h>

/* The parts of the window that input_sdl.c needs. The rest of the interface is in dos.h. */

SDL_Window *video_window(void);

/* Present a frame if the last one is more than 33 ms old */
void video_present_if_due(CPU *c);

/* Map a window position to the game's screen, taking the active view into account.
   *gx and *gy keep their values if nothing is on screen yet. */
void video_window_to_game(int mx, int my, int *gx, int *gy);

void video_toggle_classic_gfx(void);
void video_toggle_fullscreen(void);
void video_zoom_2d(int direction);
void video_save_screenshot(void);

#endif /* ALBION_VIDEO_SDL_H */
