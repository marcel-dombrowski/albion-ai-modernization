#ifndef ALBION_HOVER2D_H
#define ALBION_HOVER2D_H
#include "cpu.h"
#include <stdbool.h>
#include <stdint.h>

/*
 * Special mouse pointers on the 2D maps: they show what a right click on that place offers.
 * Everything is only read from the game's memory; none of its event code runs for this.
 */
typedef enum HoverKind {
    HOVER_NONE,
    HOVER_TALK,
    HOVER_TAKE,    /* take or use the thing itself */
    HOVER_LOOK,
    HOVER_ITEM,    /* use an item on it */
    HOVER_LOCKED   /* a door or chest that is still locked */
} HoverKind;

/* What a right click on this map tile offers (tiles count from 1) */
HoverKind hover2d_lookup(CPU *c, uint16_t x, uint16_t y);

/* The trigger bits that the game's own menu would be made from */
uint16_t hover2d_menu_triggers(CPU *c, uint16_t x, uint16_t y);

/* Handles HOOK_UPDATE_POINTER and HOOK_SHOW_MOUSE_PTR. Returns whether the game continues somewhere else. */
bool hover2d_on_ip(CPU *c, uint32_t ip);

#endif
