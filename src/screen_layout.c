/* Original 360-column layout for the screens that are made for it, see screen_layout.h */
#include "albion_addrs.h"
#include "game_state.h"
#include "screen_layout.h"
#include "vga.h"
#include <string.h>

enum { SCREEN_PICTURES = 0, SCREEN_MAP_2D = 1, SCREEN_MAP_3D = 2, SCREEN_CONVERSATION = 7, SCREEN_MAIN_MENU = 9 };

/* Where the panel's status line starts: right of the middle, with room for 176 columns */
#define STATUS_X_WIDE     241u
#define STATUS_X_ARTWORK  181u
#define MOUSE_MARGIN      6u

static bool g_shown_artwork = false; /* what the game last copied to its screen */

/* Pictures and animations have the type 0 too, like the empty screen at the bottom. Map scripts open them
   above the map, and the end of the game turns the map itself into one. */
static bool needs_artwork_layout(uint16_t type, uint16_t level) {
    switch (type) {
        case SCREEN_MAP_2D:
        case SCREEN_MAP_3D:
        case SCREEN_CONVERSATION:
        case SCREEN_MAIN_MENU: return false;
        case SCREEN_PICTURES:  return level >= 1u;
        default:               return true;
    }
}

/* The game's 360x240 stone background, or NULL while it is not in memory */
static const uint8_t *stone_background(CPU *c) {
    uint32_t ptr = mem_handle_to_ptr(c, mem_r32(c, G_SLAB_HANDLE));
    if (ptr == 0u || ptr >= c->mem_size || c->mem_size - ptr < SCREEN_ARTWORK_W * SCREEN_LAYOUT_H) return NULL;
    return c->mem + ptr;
}

/* A new screen starts with the stone background, and some, like the one shown while a map loads, are
   nothing else. It is 360 columns wide: put its right part again beside it, over what was there.
   The game copies either all rows or those above the panel. */
static void widen_stone_background(CPU *c, uint32_t rows) {
    const uint32_t beside = SCREEN_LAYOUT_W - SCREEN_ARTWORK_W;
    uint32_t pixels = mem_r32(c, G_SCREEN_SURFACE + 10u);
    const uint8_t *slab = stone_background(c);
    if (!slab || rows > SCREEN_LAYOUT_H || mem_r16(c, G_SCREEN_WIDTH) != SCREEN_LAYOUT_W || mem_r16(c, G_SCREEN_SURFACE + 4u) != SCREEN_LAYOUT_W ||
        mem_r16(c, G_SCREEN_SURFACE + 6u) != SCREEN_LAYOUT_H || pixels == 0u || pixels >= c->mem_size ||
        c->mem_size - pixels < SCREEN_LAYOUT_W * SCREEN_LAYOUT_H) return;
    for (uint32_t y = 0; y < rows; y++) {
        memcpy(c->mem + pixels + y * SCREEN_LAYOUT_W + SCREEN_ARTWORK_W, slab + (y + 1u) * SCREEN_ARTWORK_W - beside, beside);
    }
}

/* Change a value that belongs to one layout into that of the other. Leaves anything else alone. */
static void swap16(CPU *c, uint32_t addr, uint32_t wide, uint32_t artwork, bool to_artwork) {
    if (mem_r16(c, addr) == (to_artwork ? wide : artwork)) {
        mem_w16(c, addr, (uint16_t)(to_artwork ? artwork : wide));
    }
}

static uint32_t mouse_area(CPU *c, uint32_t id_addr) {
    uint32_t id = mem_r16(c, id_addr);
    if (id == 0u || id >= 250u) return 0u;
    uint32_t node = mem_r32(c, G_MOUSE_AREA_NODES + id * 4u);
    return (node != 0u && node < c->mem_size - 32u) ? node : 0u;
}

static void set_layout(CPU *c, bool artwork) {
    const uint32_t wide = SCREEN_LAYOUT_W, narrow = SCREEN_ARTWORK_W;
    if (mem_r16(c, G_SCREEN_WIDTH) == (artwork ? narrow : wide)) return;
    mem_w16(c, G_SCREEN_WIDTH, (uint16_t)(artwork ? narrow : wide));
    mem_w16(c, G_FORBIDDEN_X, (uint16_t)(artwork ? STATUS_X_ARTWORK : STATUS_X_WIDE));

    swap16(c, G_ROOT_AREA + 4u, wide, narrow, artwork);
    swap16(c, G_AREA_STACK + 4u, wide, narrow, artwork);
    swap16(c, G_MOUSE_LIMIT_X, wide - MOUSE_MARGIN, narrow - MOUSE_MARGIN, artwork);

    uint32_t status = mouse_area(c, G_STATUS_AREA_ID), portraits = mouse_area(c, G_PORTRAITS_AREA_ID);
    if (status) {
        swap16(c, status, STATUS_X_WIDE, STATUS_X_ARTWORK, artwork);
        swap16(c, status + 8u, STATUS_X_WIDE, STATUS_X_ARTWORK, artwork); /* in the picture of the panel */
    }
    if (portraits) swap16(c, portraits + 4u, STATUS_X_WIDE, STATUS_X_ARTWORK, artwork);
}

static void follow_modules(CPU *c) {
    uint16_t type = 0u, level = 0u;
    query_albion_screen_state(c, &type, NULL, &level);
    set_layout(c, needs_artwork_layout(type, level));
}

bool screen_layout_new_background(CPU *c) {
    return c->r[REG_EAX] == G_SLAB_SURFACE && c->r[REG_EDX] == G_SCREEN_SURFACE &&
           (uint16_t)c->r[REG_EBX] == 0u && (uint16_t)c->r[REG_ECX] == 0u &&
           mem_r16(c, c->r[REG_ESP] + 4u) == SCREEN_ARTWORK_W && mem_r16(c, c->r[REG_ESP] + 8u) >= 192u;
}

void screen_layout_on_ip(CPU *c, uint32_t ip) {
    switch (ip) {
        case HOOK_INIT_SCREEN_LAYOUT: /* 480x240 = 30 tiles wide at the original 8:9 CRT pixel aspect */
            mem_w16(c, G_SCREEN_WIDTH, SCREEN_LAYOUT_W);
            mem_w16(c, G_SCREEN_HEIGHT, SCREEN_LAYOUT_H);
            mem_w16(c, G_PANEL_Y, 192u);
            mem_w16(c, G_FORBIDDEN_X, STATUS_X_WIDE);
            mem_w16(c, G_FORBIDDEN_Y, 195u);
            break;
        case HOOK_MODULE_INIT:
            /* A map script starts on the map, and says later if it shows pictures instead */
            if (mem_r16(c, c->r[REG_EAX] + 4u) != SCREEN_PICTURES) follow_modules(c);
            break;
        case HOOK_MODULE_DRAW:
            follow_modules(c);
            break;
        case HOOK_MODULE_SCREEN_TYPE: { /* AX = the new type of the top module */
            uint16_t level = mem_r16(c, G_MODULE_STACK_INDEX);
            if (level > 7u || mem_r8(c, G_MODULE_STACK + level * 30u + 2u) != 0u) break;
            set_layout(c, needs_artwork_layout((uint16_t)c->r[REG_EAX], level));
            break;
        }
        case HOOK_COPY_SURFACE:
            if (screen_layout_new_background(c)) widen_stone_background(c, mem_r16(c, c->r[REG_ESP] + 8u));
            break;
        case HOOK_WHOLE_SURFACE_TO_SCREEN:
            if (mem_r32(c, c->r[REG_EBP] - 0x1Cu) != G_SCREEN_SURFACE) break;
            g_shown_artwork = mem_r16(c, G_SCREEN_WIDTH) == SCREEN_ARTWORK_W;
            break;
        default: break;
    }
}

bool screen_layout_is_artwork(void) { return g_shown_artwork; }

/* Script pictures bring palettes of their own that need not have the colours of the stone */
static bool stone_sides(CPU *c, const uint8_t **slab) {
    uint16_t type = 0u;
    query_albion_screen_state(c, &type, NULL, NULL);
    *slab = type == SCREEN_PICTURES ? NULL : stone_background(c);
    return *slab != NULL;
}

void screen_layout_center(CPU *c, uint32_t *argb) {
    const int right = SCREEN_ARTWORK_X + SCREEN_ARTWORK_W;
    const uint8_t *slab = NULL;
    bool stone = stone_sides(c, &slab);
    for (int y = 0; y < SCREEN_LAYOUT_H; y++) {
        uint32_t *row = argb + y * SCREEN_LAYOUT_W;
        memmove(row + SCREEN_ARTWORK_X, row, SCREEN_ARTWORK_W * sizeof(*row));
        for (int x = 0; x < SCREEN_ARTWORK_X; x++) {
            const uint8_t *from = stone ? slab + y * SCREEN_ARTWORK_W : NULL;
            row[x] = stone ? g_palette[from[x]] : 0xFF000000u;
            row[right + x] = stone ? g_palette[from[SCREEN_ARTWORK_W - SCREEN_ARTWORK_X + x]] : 0xFF000000u;
        }
    }
}
