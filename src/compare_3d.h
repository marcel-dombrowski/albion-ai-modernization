#pragma once
#include "cpu.h"
#include <stdbool.h>

/* Developer check (--compare-3d DIR): draw the same views of a 3D map with the game's own renderer and
   with ours, without any improvements, and write both pictures and their differences to DIR. */
void compare_3d_init(const char *dir);

/* True about once a second while no 3D view appears: a text may be waiting for a click */
bool compare_3d_wants_click(uint32_t now_ms);

/* Call when the game reaches HOOK_VIEW3D_DRAWN. Returns true if c->eip was changed. */
bool compare_3d_on_ip(CPU *c);
