#ifndef ALBION_INPUT_SDL_H
#define ALBION_INPUT_SDL_H

#include <stdbool.h>
#include <stdint.h>

/* The INT 16h, INT 33h and event polling entry points are declared in dos.h */

/* Back to the state a freshly started game expects */
void input_reset(void);

/* Middle mouse button held to look around in 3D */
bool input_is_mmb_mouselook(void);

/* As the game sees it, so also when a controller presses it */
bool input_left_button_held(void);

/* Keyboard controller ports 0x60 and 0x64 */
uint8_t kbd_last_scancode(void);
bool    kbd_has_key(void);

#endif /* ALBION_INPUT_SDL_H */
