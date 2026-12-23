#ifndef ALBION_GAME_HOOKS_H
#define ALBION_GAME_HOOKS_H

#include "cpu.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct GameHooksConfig {
    const char *data_dir;
    bool        widescreen;
    bool        headless;
    bool        save_test; /* quicksave, quickload and quicksave again on the start map */
    bool        screen_test; /* open the inventory on the start map, with leftovers beside its artwork */
    uint16_t    start_map; /* 0 = normal boot; otherwise skip the menu and start on this map */
    uint16_t    start_x;
    uint16_t    start_y;
} GameHooksConfig;

/* Call after the guest image is loaded and before it runs, on every (re)start of the game */
void hooks_init(CPU *c, const GameHooksConfig *cfg);

/* Call before each dispatch. Returns true if a hook redirected c->eip, so dispatch must restart. */
bool hooks_on_ip(CPU *c);

/* --screen-test: true once, when it is time to press the inventory key */
bool hooks_test_wants_inventory(void);

#endif /* ALBION_GAME_HOOKS_H */
