#pragma once
#include "cpu.h"
#include <stdbool.h>

/* Clicks in the 3D view. The game finds out what was clicked by drawing the view with its own renderer and
   watching what covers the clicked pixel last. For that one drawing it gets the field of view that we show. */

/* Call at HOOK_VIEW3D_DRAW and HOOK_VIEW3D_DRAWN. The latter returns true if c->eip was changed. */
void view3d_pick_begin(CPU *c);
bool view3d_pick_end(CPU *c);

/* True between the two: the game's memory does not hold the view on screen */
bool view3d_pick_active(void);
