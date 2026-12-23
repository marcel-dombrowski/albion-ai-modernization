/* Special mouse pointers on the 2D maps, see hover2d.h */
#include "hover2d.h"
#include "albion_addrs.h"
#include "custom_cursors.h"
#include "dos.h"
#include "game_state.h"
#include "gamepad_sdl.h"
#include "input_sdl.h"
#include "map2d_view.h"
#include "modern_ui.h"
#include "video_sdl.h"
#include <SDL.h>

/* Trigger bits: 1 << how an event is started. These are the ones that a right click offers. */
#define TRIGGER_LOOK 0x0002u
#define TRIGGER_USE  0x0004u
#define TRIGGER_TALK 0x0008u
#define TRIGGER_ITEM 0x0010u
#define TRIGGER_TAKE 0x1000u

/* Event records: 12 bytes, the type first and the next event at +10 */
#define EVENT_SIZE   12u
#define EVENT_DOOR   2u    /* +1 how hard the lock is, 0 = not locked; +6 door number */
#define EVENT_CHEST  3u    /* +1 the same; +3 bit 0: never locked; +6 chest number */
#define EVENT_QUERY  12u   /* the next event if true, the one at +8 if not */
#define EVENT_OFFSET 25u   /* "look at another tile": +1 and +2 x and y, +3 bit 0: relative */
#define NO_EVENT     0xFFFFu

#define NPC_COUNT 96u
#define NPC_SIZE  128u
#define NO_NPC    0xFFFFu
#define MAX_REDIRECTS 32 /* offset events that point to each other must not hang us; up to 9 in a row occur */
#define MAX_EVENTS    64

#define STILL_MS  150u /* the walking arrows stay until the view has been still for this long */
#define REPEAT_MS 50u  /* people move and doors open under a mouse that rests */

/* ---- What is on a map tile: the same decisions as the game's right-click menu ---- */

typedef struct Found {
    uint16_t triggers;
    uint16_t event;
} Found;

static bool on_map(CPU *c, uint16_t x, uint16_t y) {
    return x >= 1u && y >= 1u && x <= mem_r16(c, G_MAP2D_MAP_TILES_W) && y <= mem_r16(c, G_MAP2D_MAP_TILES_H);
}

static uint32_t event_record(CPU *c, uint32_t map, uint16_t event) {
    return map + mem_r32(c, G_MAP_EVENTS_OFFSET) + event * EVENT_SIZE;
}

static bool bit_is_set(CPU *c, uint32_t bits, uint32_t nr) {
    return (mem_r8(c, bits + (nr >> 3)) & (1u << (nr & 7u))) != 0u;
}

/* The game can switch off event chains, for example when something was taken */
static bool chain_is_off(CPU *c, uint32_t map, uint16_t event) {
    uint32_t chains = map + mem_r32(c, G_MAP_CHAINS_OFFSET);
    for (uint32_t i = 0; i < MAP2D_CHAINS; i++) {
        if (mem_r16(c, chains + i * 2u) == event) {
            return bit_is_set(c, G_CHAIN_OFF_BITS, (mem_r16(c, G_MAP_NR) - 1u) * MAP2D_CHAINS + i);
        }
    }
    return true;
}

/* Follow an "offset" event to the tile that it means. False if this event is something else. */
static bool redirect(CPU *c, uint32_t map, uint16_t event, uint16_t *x, uint16_t *y) {
    uint32_t e = event_record(c, map, event);
    if (mem_r8(c, e) != EVENT_OFFSET) return false;
    if (mem_r8(c, e + 3u) & 1u) {
        *x = (uint16_t)(*x + (int8_t)mem_r8(c, e + 1u));
        *y = (uint16_t)(*y + (int8_t)mem_r8(c, e + 2u));
    } else {
        *x = mem_r8(c, e + 1u);
        *y = mem_r8(c, e + 2u);
    }
    return true;
}

static Found npc_on_tile(CPU *c, uint32_t map, uint16_t x, uint16_t y) {
    for (int hops = 0; hops < MAX_REDIRECTS; hops++) {
        Found f = {0u, NO_EVENT};
        if (mem_r16(c, G_VNPCS_ACTIVE) == 0u || !on_map(c, x, y)) return f;
        for (uint32_t n = 0; n < NPC_COUNT; n++) {
            uint32_t off = n * NPC_SIZE;
            uint16_t event = mem_r16(c, G_VNPC_EVENT + off);
            if (mem_r16(c, G_VNPC_NUMBER + off) == 0u || mem_r16(c, G_VNPC_X + off) != x ||
                mem_r16(c, G_VNPC_Y + off) != y || event == NO_EVENT ||
                mem_r8(c, G_VNPC_TYPE + off) == 2u || chain_is_off(c, map, event)) continue;
            f.triggers = mem_r16(c, G_VNPC_TRIGGERS + off);
            f.event = event;
            break;
        }
        if (f.triggers == 0u || !redirect(c, map, f.event, &x, &y)) return f;
    }
    return (Found){0u, NO_EVENT};
}

/* Zones: per map row, after one row for the whole map, a count and {x, triggers, event} each */
static Found zone_on_tile(CPU *c, uint32_t map, uint16_t x, uint16_t y) {
    for (int hops = 0; hops < MAX_REDIRECTS; hops++) {
        Found f = {0u, NO_EVENT};
        if (!on_map(c, x, y)) return f;
        uint32_t row = map + mem_r32(c, G_MAP_ZONES_OFFSET);
        for (uint32_t i = 0; i < y; i++) row += 2u + mem_r16(c, row) * 6u;
        uint32_t count = mem_r16(c, row);
        for (uint32_t i = 0; i < count; i++) {
            uint32_t z = row + 2u + i * 6u;
            uint16_t event = mem_r16(c, z + 4u);
            if (mem_r16(c, z) != x || event == NO_EVENT || chain_is_off(c, map, event)) continue;
            f.triggers = mem_r16(c, z + 2u);
            f.event = event;
            break;
        }
        if (f.triggers == 0u || !redirect(c, map, f.event, &x, &y)) return f;
    }
    return (Found){0u, NO_EVENT};
}

/* The person whose picture covers the tile; the one furthest in front if there are several */
static uint16_t person_at(CPU *c, uint16_t x, uint16_t y) {
    if (mem_r16(c, G_VNPCS_ACTIVE) == 0u) return NO_NPC;
    int32_t px = 0, py = 0;
    if (on_map(c, x, y)) {
        px = x * 16 - 16;
        py = y * 16 - 1;
    }
    uint16_t best = NO_NPC;
    int32_t best_bottom = 0;
    for (uint32_t n = 0; n < NPC_COUNT; n++) {
        uint32_t off = n * NPC_SIZE;
        if (mem_r16(c, G_VNPC_NUMBER + off) == 0u || mem_r8(c, G_VNPC_TYPE + off) == 3u ||
            mem_r32(c, G_VNPC_PICTURE + off) == 0u || mem_r32(c, G_VNPC_FRAME + off) == 0u) continue;
        int32_t left = (int32_t)mem_r32(c, G_VNPC_LEFT + off), bottom = (int32_t)mem_r32(c, G_VNPC_BOTTOM + off);
        int32_t w = mem_r16(c, G_VNPC_WIDTH + off), h = mem_r16(c, G_VNPC_HEIGHT + off);
        if (px < left || px >= left + w || py > bottom || py <= bottom - h) continue;
        if (best != NO_NPC && bottom <= best_bottom) continue;
        best = (uint16_t)n;
        best_bottom = bottom;
    }
    return best;
}

static Found menu_for_tile(CPU *c, uint32_t map, uint16_t x, uint16_t y) {
    uint16_t npc = person_at(c, x, y);
    if (npc != NO_NPC) {
        uint32_t off = npc * NPC_SIZE;
        uint16_t event = mem_r16(c, G_VNPC_EVENT + off);
        if (event != NO_EVENT) return (Found){mem_r16(c, G_VNPC_TRIGGERS + off), event};
        if (mem_r8(c, G_VNPC_TYPE + off) != 2u) return (Found){TRIGGER_TALK, NO_EVENT};
    }
    Found f = npc_on_tile(c, map, x, y);
    return f.triggers ? f : zone_on_tile(c, map, x, y);
}

static bool is_locked(CPU *c, uint32_t map, uint16_t first) {
    uint16_t todo[MAX_EVENTS + 1];
    int count = 0, steps = 0;
    todo[count++] = first;
    while (count > 0 && steps++ < MAX_EVENTS) {
        uint16_t event = todo[--count];
        if (event == NO_EVENT) continue;
        uint32_t e = event_record(c, map, event);
        uint8_t type = mem_r8(c, e), lock = mem_r8(c, e + 1u);
        uint16_t nr = mem_r16(c, e + 6u);
        if (type == EVENT_DOOR && lock != 0u && (nr == 0xFFFFu || !bit_is_set(c, G_DOOR_OPEN_BITS, nr))) return true;
        if (type == EVENT_CHEST && lock != 0u && !(mem_r8(c, e + 3u) & 1u) && !bit_is_set(c, G_CHEST_OPEN_BITS, nr)) return true;
        /* "Examine" and "use" are usually told apart by a query, so look at both ways */
        todo[count++] = mem_r16(c, e + 10u);
        if (type == EVENT_QUERY && count <= MAX_EVENTS) todo[count++] = mem_r16(c, e + 8u);
    }
    return false;
}

/* Outdoors, nearly all of the ground has one and the same description ("grass"). It is not something
   to point out, and the walking arrows would be gone from most of the map. */
static bool is_plain_ground(CPU *c, uint32_t map, uint16_t event) {
    static uint32_t last_map;
    static uint16_t last_nr, last_event = NO_EVENT;
    static bool     last_answer;
    uint16_t nr = mem_r16(c, G_MAP_NR);
    if (map == last_map && nr == last_nr && event == last_event) return last_answer;

    uint32_t w = mem_r16(c, G_MAP2D_MAP_TILES_W), h = mem_r16(c, G_MAP2D_MAP_TILES_H), same = 0;
    uint32_t row = map + mem_r32(c, G_MAP_ZONES_OFFSET);
    row += 2u + mem_r16(c, row) * 6u; /* the zones for the whole map */
    for (uint32_t y = 0; y < h; y++) {
        uint32_t count = mem_r16(c, row);
        for (uint32_t i = 0; i < count; i++) same += mem_r16(c, row + 6u + i * 6u) == event;
        row += 2u + count * 6u;
    }
    last_map = map;
    last_nr = nr;
    last_event = event;
    last_answer = same * 4u > w * h;
    return last_answer;
}

uint16_t hover2d_menu_triggers(CPU *c, uint16_t x, uint16_t y) {
    uint32_t map = mem_handle_to_ptr(c, mem_r32(c, G_MAP_HANDLE));
    return map ? menu_for_tile(c, map, x, y).triggers : 0u;
}

HoverKind hover2d_lookup(CPU *c, uint16_t x, uint16_t y) {
    uint32_t map = mem_handle_to_ptr(c, mem_r32(c, G_MAP_HANDLE));
    if (map == 0u) return HOVER_NONE;
    Found f = menu_for_tile(c, map, x, y);
    if (f.triggers & TRIGGER_TALK) return HOVER_TALK;
    if (!(f.triggers & (TRIGGER_USE | TRIGGER_TAKE | TRIGGER_ITEM | TRIGGER_LOOK))) return HOVER_NONE;
    if (is_locked(c, map, f.event)) return HOVER_LOCKED;
    if (f.triggers & (TRIGGER_USE | TRIGGER_TAKE)) return HOVER_TAKE;
    if (f.triggers & TRIGGER_ITEM) return HOVER_ITEM;
    return is_plain_ground(c, map, f.event) ? HOVER_NONE : HOVER_LOOK;
}

/* ---- Showing it ---- */

static uint32_t g_shown; /* our pointer on the screen now, 0 = the game's own */

static uint32_t pointer_for(HoverKind kind) {
    switch (kind) {
        case HOVER_TALK:   return GTO_CURSOR_TALK;
        case HOVER_TAKE:   return GTO_CURSOR_GRAB;
        case HOVER_LOOK:   return GTO_CURSOR_LOOK;
        case HOVER_ITEM:
        case HOVER_LOCKED: return GTO_CURSOR_ITEM;
        default:           return 0u;
    }
}

/* Only the walking arrows are replaced. Any other pointer (busy, an item in the hand, a target to
   choose, a menu) lies above them on the game's stack of pointers. */
static bool game_shows_walking_arrow(CPU *c) {
    uint32_t top = mem_r32(c, G_POINTER_STACK + mem_r16(c, G_POINTER_STACK_INDEX) * 4u);
    return top >= POINTER_WALK_FIRST && top <= POINTER_WALK_LAST;
}

/* With a controller the A button uses what is in front of the party, not what is under the pointer */
static bool map_is_in_use(CPU *c) {
    return video_config()->pointers_2d && !gamepad_is_active() && video_is_modern_2d_active() &&
           mem_r16(c, G_IS_3D_MAP) == 0u && is_safe_to_save(c) && game_shows_walking_arrow(c);
}

/* Whether the party or the view moved a moment ago, or the player is making them walk with the mouse */
static bool is_walking(CPU *c, uint32_t now_ms) {
    static uint32_t last[3], moved_ms;
    uint32_t pos[3] = { mem_r32(c, G_SCROLL_X), mem_r32(c, G_SCROLL_Y),
                        mem_r16(c, G_PARTY_X) | (uint32_t)mem_r16(c, G_PARTY_Y) << 16 };
    bool moved = pos[0] != last[0] || pos[1] != last[1] || pos[2] != last[2];
    if (moved || input_left_button_held()) {
        last[0] = pos[0];
        last[1] = pos[1];
        last[2] = pos[2];
        moved_ms = now_ms;
    }
    return now_ms - moved_ms < STILL_MS;
}

static HoverKind kind_under_mouse(CPU *c, uint32_t now_ms) {
    static uint16_t  last_x, last_y;
    static uint32_t  last_ms;
    static HoverKind last_kind;

    if (!map_is_in_use(c) || is_walking(c, now_ms) || video_mouse_on_portrait()) return HOVER_NONE;
    int mx = (int16_t)mem_r16(c, G_MOUSE_X) - map2d_view_x(c), my = (int16_t)mem_r16(c, G_MOUSE_Y);
    if (mx < 0 || mx >= MAP2D_W - 2 * map2d_view_x(c) || my < 0 || my >= map2d_view_height(c)) return HOVER_NONE;

    uint16_t x = (uint16_t)(((mx + (int)(mem_r32(c, G_SCROLL_X) & 15u)) >> 4) + mem_r16(c, G_MAP_WINDOW_X) + 1);
    uint16_t y = (uint16_t)(((my + (int)(mem_r32(c, G_SCROLL_Y) & 15u)) >> 4) + mem_r16(c, G_MAP_WINDOW_Y) + 1);
    if (x != last_x || y != last_y || now_ms - last_ms >= REPEAT_MS) {
        last_x = x;
        last_y = y;
        last_ms = now_ms;
        last_kind = hover2d_lookup(c, x, y);
    }
    return last_kind;
}

/* Every round of every loop of the game starts here, those of menus and windows too */
static bool on_update_pointer(CPU *c) {
    HoverKind kind = kind_under_mouse(c, SDL_GetTicks());
    uint32_t want = pointer_for(kind);
    hud_set_hover(kind);
    if (want == g_shown) return false;
    g_shown = want;
    c->r[REG_EAX] = want ? want : G_POINTER_GTOS + mem_r16(c, G_POINTER_GTO_TOGGLE) * POINTER_GTO_SIZE;
    push32(c, HOOK_UPDATE_POINTER);
    c->eip = HOOK_SHOW_MOUSE_PTR;
    return true;
}

bool hover2d_on_ip(CPU *c, uint32_t ip) {
    if (ip == HOOK_UPDATE_POINTER) return on_update_pointer(c);
    if (ip == HOOK_SHOW_MOUSE_PTR && g_shown != 0u) {
        /* The game changes its walking arrow as the mouse moves; ours stays in front of it */
        uint32_t gto = c->r[REG_EAX];
        bool own = gto == G_POINTER_GTOS || gto == G_POINTER_GTOS + POINTER_GTO_SIZE;
        if (own && map_is_in_use(c)) c->r[REG_EAX] = g_shown;
        else if (gto != g_shown) g_shown = 0u;
    }
    return false;
}
