/*
 * Hooks into the running game: everything the port does when Albion reaches a known address.
 * The addresses live in albion_addrs.h.
 */
#include "albion_addrs.h"
#include "audio_sdl.h"
#include "compare_3d.h"
#include "custom_cursors.h"
#include "dos.h"
#include "game_hooks.h"
#include "game_state.h"
#include "map2d_view.h"
#include "screen_layout.h"
#include "modern_ui.h"
#include "tts_engine.h"
#include "vga.h"
#include "video_sdl.h"
#include "view3d_pick.h"
#include "window3d_view.h"
#include <SDL.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define QUICKSAVE_SLOT 99u
#define AUTOSAVE_SLOT  98u
#define AUTOSAVE_RETRY_MS 60000u
#define SCREEN_TEST_COLOUR 0xE7 /* a palette index, for --screen-test */

/* Unused guest memory for strings passed to the game */
#define GUEST_SCRATCH_STR 0x003D8000u

/* Event trigger bits, as returned by Get_event_triggers */
#define TRIGGER_LOOK 0x02u
#define TRIGGER_GRAB 0x04u
#define TRIGGER_TALK 0x08u
#define TRIGGER_ITEM 0x10u
#define TRIGGER_ANY  0x1Eu

/* The hover query calls two game functions, so it runs over several main loop passes */
typedef enum HoverStage {
    HOVER_IDLE,
    HOVER_WAIT_NPC,     /* Search_2D_NPC was called, its result is in EAX */
    HOVER_WAIT_TRIGGERS /* Get_event_triggers was called, its result is in EAX */
} HoverStage;

static GameHooksConfig g_cfg;
static bool            g_start_map_done;

static struct {
    bool     armed;
    uint32_t last_ms;         /* last save or load, the autosave interval counts from here */
    bool     autosave_failed;
    uint32_t failed_ms;
    uint16_t running_slot;    /* the game is saving to this slot, 0 = not saving */
    uint32_t regs[8];         /* registers from before the call */
    uint32_t test_passes;
} g_save;

static struct {
    HoverStage stage;
    uint16_t   x, y;
    uint16_t   last_x, last_y;
    uint32_t   last_ms;
    uint32_t   original; /* the game's own cursor graphic */
    uint32_t   active;   /* custom cursor now shown, 0 = the game's own */
    uint32_t   desired;
} g_hover;

/* Make the game call one of its own functions and come back to the top of its main loop */
static void call_from_main_loop(CPU *c, uint32_t fn) {
    push32(c, HOOK_MAIN_LOOP);
    c->eip = fn;
}

static void return_from_guest_fn(CPU *c) {
    c->eip = pop32(c);
}

void hooks_init(CPU *c, const GameHooksConfig *cfg) {
    g_cfg = *cfg;
    g_start_map_done = false;
    memset(&g_save, 0, sizeof(g_save));
    memset(&g_hover, 0, sizeof(g_hover));
    g_hover.last_x = g_hover.last_y = 0xFFFFu;
    hud_set_classic_options_open(false);

    /* True 16:9 widescreen (480x240 at 8:9 CRT PAR = exact 16:9, zero stretch): patch VESA mode 0x100 */
    if (g_cfg.widescreen) {
        mem_w16(c, G_VESA_MODE100_WIDTH, 480u);
        mem_w16(c, G_VESA_MODE100_HEIGHT, 240u);
    }

    /* Populate native 16x16 Albion-style GTO mouse cursors (Talk, Grab, Look, Item) in guest RAM */
    init_custom_gto_cursors(c);
}

/* ---- --3d-test / --map N: skip the title screen and opening cutscene ---- */

static bool on_start_map(CPU *c, uint32_t ip) {
    if (g_cfg.start_map == 0 || g_start_map_done) return false;
    if (ip == HOOK_MAIN_MENU) {
        return_from_guest_fn(c);
        return true;
    }
    if (ip == HOOK_GAME_START) {
        g_start_map_done = true;
        mem_w16(c, G_LOAD_GAME_NR, 99u); /* skips the Toronto intro cutscene at 0x210D8C */
        mem_w16(c, G_MAP_NR, g_cfg.start_map);
        mem_w16(c, G_PARTY_X, g_cfg.start_x);
        mem_w16(c, G_PARTY_Y, g_cfg.start_y);
        fprintf(stderr, "[BOOT] Direct launch into Map %u (%u, %u)\n",
                g_cfg.start_map, g_cfg.start_x, g_cfg.start_y);
    }
    return false;
}

/* ---- Quicksave (F5), quickload (F9 / Shift+F5) and periodic autosave ---- */

static void call_save_game(CPU *c, uint16_t slot, const char *name) {
    char path[32];
    snprintf(path, sizeof(path), "SAVES\\SAVE.%03u", slot);
    dos_replace_begin(path);

    g_save.running_slot = slot;
    memcpy(g_save.regs, c->r, sizeof(g_save.regs));
    memcpy(c->mem + GUEST_SCRATCH_STR, name, strlen(name) + 1);
    c->r[REG_EAX] = slot;
    c->r[REG_EDX] = GUEST_SCRATCH_STR;
    call_from_main_loop(c, FN_SAVE_GAME_STATE);
}

/* The game is back from saving. Only now it is known whether that worked. */
static void finish_save_game(CPU *c, uint32_t now_ms) {
    uint16_t slot = g_save.running_slot;
    bool is_quicksave = (slot == QUICKSAVE_SLOT);
    bool ok = dos_replace_end((c->r[REG_EAX] & 0xFFFFu) == 1u);
    memcpy(c->r, g_save.regs, sizeof(g_save.regs));
    g_save.running_slot = 0;

    if (ok) {
        g_save.last_ms = now_ms;
        g_save.autosave_failed = false;
        hud_show_toast(is_quicksave ? "QUICKSAVE SAVED (SLOT 99)" : "AUTOSAVE SAVED (SLOT 98)");
    } else {
        if (!is_quicksave) {
            g_save.autosave_failed = true;
            g_save.failed_ms = now_ms;
        }
        hud_show_toast(is_quicksave ? "QUICKSAVE FAILED - OLD SAVE KEPT" : "AUTOSAVE FAILED - OLD SAVE KEPT");
    }
    fprintf(stderr, "[SAVE] SAVES/SAVE.%03u %s\n", slot, ok ? "written" : "FAILED, the old file was kept");
}

static bool save_exists(uint16_t slot) {
    char path[600];
    snprintf(path, sizeof(path), "%s/SAVES/SAVE.%03u", g_cfg.data_dir, slot);
    return access(path, R_OK) == 0;
}

static void request_quickload(CPU *c, uint32_t now_ms) {
    uint16_t slot = 0;
    if (save_exists(QUICKSAVE_SLOT)) slot = QUICKSAVE_SLOT;
    else if (save_exists(AUTOSAVE_SLOT)) slot = AUTOSAVE_SLOT;
    if (slot == 0) {
        hud_show_toast("NO QUICKSAVE YET (PRESS F5 TO SAVE)");
        return;
    }
    mem_w16(c, G_RESTART_GAME_FLAG, 1u);
    mem_w16(c, G_LOAD_GAME_NR, slot);
    g_save.last_ms = now_ms;
    hud_show_toast(slot == QUICKSAVE_SLOT ? "QUICKLOADING (SLOT 99)..." : "LOADING AUTOSAVE (SLOT 98)...");
    fprintf(stderr, "[LOAD] Quickload -> SAVES/SAVE.%03u\n", slot);
}

static bool autosave_due(uint32_t now_ms) {
    int mins = video_config()->autosave_mins;
    if (mins <= 0 || now_ms - g_save.last_ms < (uint32_t)mins * 60000u) return false;
    return !g_save.autosave_failed || now_ms - g_save.failed_ms >= AUTOSAVE_RETRY_MS;
}

/* --save-test: save, load that and save again, as a player would with F5 and F9 */
static void run_save_test(void) {
    g_save.test_passes++;
    if (g_save.test_passes == 100u || g_save.test_passes == 300u) hud_request_quicksave();
    if (g_save.test_passes == 200u) hud_request_quickload();
}

/* --screen-test: put a colour beside column 360, as an earlier picture may have left there, and open the
   inventory. Nothing of it may be visible then. */
static bool g_open_inventory = false;

static void run_screen_test(CPU *c) {
    static uint32_t passes;
    uint8_t *shown = vga_vesa_pixels(c);
    uint32_t pixels = mem_r32(c, G_SCREEN_SURFACE + 10u);
    if (++passes != 200u || !shown || pixels == 0u || pixels >= c->mem_size - SCREEN_LAYOUT_W * SCREEN_LAYOUT_H) return;
    for (int y = 0; y < SCREEN_LAYOUT_H; y++) {
        const int beside = y * SCREEN_LAYOUT_W + SCREEN_ARTWORK_W;
        memset(shown + beside, SCREEN_TEST_COLOUR, SCREEN_LAYOUT_W - SCREEN_ARTWORK_W);
        memset(c->mem + pixels + beside, SCREEN_TEST_COLOUR, SCREEN_LAYOUT_W - SCREEN_ARTWORK_W);
    }
    g_open_inventory = true;
}

bool hooks_test_wants_inventory(void) {
    bool open = g_open_inventory;
    g_open_inventory = false;
    return open;
}

/* Reached once per pass of the outer loop. An autosave that is due waits here for a safe moment. */
static bool on_save_and_load(CPU *c, uint32_t now_ms) {
    if (g_save.running_slot != 0) finish_save_game(c, now_ms);
    if (!g_save.armed) {
        g_save.armed = true;
        g_save.last_ms = now_ms;
    }
    if (g_cfg.save_test) run_save_test();
    if (g_cfg.screen_test) run_screen_test(c);

    bool save = hud_consume_quicksave();
    bool load = hud_consume_quickload();
    if (!is_safe_to_save(c)) {
        if (save) hud_show_toast(HUD_MSG_CANNOT_SAVE);
        else if (load) hud_show_toast(HUD_MSG_CANNOT_LOAD);
        return false;
    }
    if (save) {
        call_save_game(c, QUICKSAVE_SLOT, "Quicksave");
        return true;
    }
    if (load) {
        request_quickload(c, now_ms);
        return false;
    }
    if (autosave_due(now_ms)) {
        call_save_game(c, AUTOSAVE_SLOT, "Autosave");
        return true;
    }
    return false;
}

/* ---- Context-sensitive cursors: ask the game what is under the mouse on 2D maps ---- */

static uint32_t cursor_for_triggers(uint16_t triggers) {
    if (triggers & TRIGGER_TALK) return GTO_CURSOR_TALK;
    if (triggers & TRIGGER_GRAB) return GTO_CURSOR_GRAB;
    if (triggers & TRIGGER_ITEM) return GTO_CURSOR_ITEM;
    if (triggers & TRIGGER_LOOK) return GTO_CURSOR_LOOK;
    return 0u;
}

static uint16_t hud_trigger_for_cursor(uint32_t cursor) {
    switch (cursor) {
        case GTO_CURSOR_TALK: return 1;
        case GTO_CURSOR_GRAB: return 2;
        case GTO_CURSOR_LOOK: return 3;
        case GTO_CURSOR_ITEM: return 4;
        default:              return 0;
    }
}

static uint16_t npc_triggers(CPU *c, uint16_t npc) {
    uint32_t off = (uint32_t)npc << 7;
    if (mem_r16(c, G_VNPC_EVENT + off) != 0xFFFFu) return mem_r16(c, G_VNPC_TRIGGERS + off);
    return (mem_r8(c, G_VNPC_TYPE + off) <= 1u) ? TRIGGER_TALK : 0u;
}

static void show_cursor(CPU *c, uint32_t gto) {
    c->r[REG_EAX] = gto;
    call_from_main_loop(c, FN_SHOW_MOUSE_PTR);
}

/* Start a query if the mouse moved to another tile, or the last answer is getting old */
static bool start_hover_query(CPU *c, uint32_t now_ms) {
    if (g_cfg.headless) return false;
    int gx = -1, gy = -1;
    hud_get_mouse_pos(&gx, &gy);
    if (mem_r16(c, G_IS_3D_MAP) != 0 || gx < 0 || gy < 0 || gy >= map2d_view_height(c) ||
        gx < map2d_view_x(c) || gx >= 480 - map2d_view_x(c) || video_mouse_on_portrait() || hud_is_menu_open()) {
        g_hover.desired = 0u;
        g_hover.last_x = g_hover.last_y = 0xFFFFu;
        return false;
    }
    int fine_x = (int)(mem_r32(c, G_SCROLL_X) & 15u);
    int fine_y = (int)(mem_r32(c, G_SCROLL_Y) & 15u);
    uint16_t x = (uint16_t)(((gx - map2d_view_x(c) + fine_x) >> 4) + mem_r16(c, G_MAP_WINDOW_X) + 1);
    uint16_t y = (uint16_t)(((gy + fine_y) >> 4) + mem_r16(c, G_MAP_WINDOW_Y) + 1);
    if (x == g_hover.last_x && y == g_hover.last_y && (now_ms - g_hover.last_ms) <= 250u) return false;

    g_hover.last_x = g_hover.x = x;
    g_hover.last_y = g_hover.y = y;
    g_hover.last_ms = now_ms;
    g_hover.stage = HOVER_WAIT_NPC;
    c->r[REG_EAX] = x;
    c->r[REG_EDX] = y;
    call_from_main_loop(c, FN_SEARCH_2D_NPC);
    return true;
}

static bool on_hover(CPU *c, uint32_t now_ms) {
    if (g_hover.stage == HOVER_WAIT_NPC) {
        uint16_t npc = (uint16_t)(c->r[REG_EAX] & 0xFFFFu);
        uint16_t triggers = (npc < 96u) ? npc_triggers(c, npc) : 0u;
        if (triggers == 0) {
            /* No NPC with something to do here, so ask about the map tile itself */
            g_hover.stage = HOVER_WAIT_TRIGGERS;
            c->r[REG_EAX] = g_hover.x;
            c->r[REG_EDX] = g_hover.y;
            c->r[REG_EBX] = 0xFFFFu;
            call_from_main_loop(c, FN_GET_EVENT_TRIGGERS);
            return true;
        }
        g_hover.desired = cursor_for_triggers(triggers);
        g_hover.stage = HOVER_IDLE;
    } else if (g_hover.stage == HOVER_WAIT_TRIGGERS) {
        g_hover.desired = cursor_for_triggers((uint16_t)(c->r[REG_EAX] & TRIGGER_ANY));
        g_hover.stage = HOVER_IDLE;
    } else if (start_hover_query(c, now_ms)) {
        return true;
    }

    if (g_hover.desired == g_hover.active) return false;
    uint32_t current = mem_r32(c, G_MOUSE_PTR_GTO);
    if (current != 0 && !is_custom_cursor_addr(current)) g_hover.original = current;
    g_hover.active = g_hover.desired;
    hud_set_hover_triggers(hud_trigger_for_cursor(g_hover.desired));
    uint32_t target = g_hover.desired ? g_hover.desired : g_hover.original;
    if (target == 0) return false;
    show_cursor(c, target);
    return true;
}

/* A dialog or other module opened: give the game its own cursor back */
static bool restore_original_cursor(CPU *c) {
    if (g_hover.active == 0 || g_hover.original == 0) return false;
    g_hover.active = 0;
    g_hover.desired = 0;
    hud_set_hover_triggers(0);
    show_cursor(c, g_hover.original);
    return true;
}

static bool on_main_loop(CPU *c) {
    uint32_t now_ms = SDL_GetTicks();
    if (on_save_and_load(c, now_ms)) return true;
    if (mem_r16(c, G_MODULE_STACK_INDEX) != 0u) return restore_original_cursor(c);
    return on_hover(c, now_ms);
}

/* ---- Widescreen layout ---- */

/* A popup menu copies the 480-wide map into the off-screen surface as its backdrop. The main menu
   only redraws the original 360 columns, so without this the map stays visible to the right of it.
   Empty columns are filled with stone by fill_widescreen_margins(). */
static void clear_beside_360_artwork(CPU *c) {
    uint32_t width = mem_r16(c, G_SCREEN_SURFACE + 4u);
    uint32_t height = mem_r16(c, G_SCREEN_SURFACE + 6u);
    uint32_t pixels = mem_r32(c, G_SCREEN_SURFACE + 10u);
    if (width != 480u || height != 240u) return;
    if (pixels == 0u || pixels > c->mem_size || c->mem_size - pixels < width * height) return;
    for (uint32_t y = 0; y < height; y++) memset(c->mem + pixels + y * width + 360u, 0, width - 360u);
}

/* While the player picks a target ("Attack whom?"), an overlay is on top of the module stack, and the
   clock of the fight only runs in the top module. The original starts the round all the same and then
   waits forever for the first animation to end. */
static bool on_fight_start_round(CPU *c) {
    uint32_t top = G_MODULE_STACK + mem_r16(c, G_MODULE_STACK_INDEX) * 30u;
    if (mem_r16(c, top + 2u) != 2u) return false;
    return_from_guest_fn(c);
    return true;
}

static bool on_widescreen(CPU *c, uint32_t ip) {
    if (!g_cfg.widescreen) return false;
    screen_layout_on_ip(c, ip);
    if (ip == HOOK_INIT_SCREEN_LAYOUT) {
        return_from_guest_fn(c);
        return true;
    }
    /* The original's 360-wide Mode X flips two pages here and waits for the screen (70 Hz). The
       480-wide mode has one page and doesn't wait, but the game counts rounds of its loop to time
       the status line, scrolling texts, numbers that count up and the like. */
    if (ip == HOOK_FLIP_SCREEN) vga_wait_next_frame(c);
    if (ip == HOOK_OPEN_SCREEN) {
        c->r[REG_EDX] &= ~0x00010008u;
    }
    if (ip == HOOK_DRAW_MAIN_MENU) clear_beside_360_artwork(c);
    return map2d_on_ip(c, ip);
}

/* Keep 2D pop-up menus (Do_PUM) completely inside the part of the screen above the panel */
static void clamp_popup_menu(CPU *c) {
    if (!video_is_modern_2d_active() || mem_r16(c, G_IS_3D_MAP) != 0u) return;
    if ((int16_t)(c->r[REG_EDX] & 0xFFFFu) > 100) c->r[REG_EDX] = 100u;
}

/* The English text file of v1.38 defines text 758 twice: "him", and an empty leftover at the end.
   The game keeps the first one, but also records an error. On exit that error replaces the exit
   code which asks for the intro or credits video. */
static bool on_duplicate_system_text(CPU *c) {
    if (mem_r16(c, c->r[REG_EBP] - 0x0Cu) != 758u) return false;
    c->eip = 0x00243EBCu; /* go on with the next text */
    return true;
}

bool hooks_on_ip(CPU *c) {
    uint32_t ip = c->eip;

    if (ip >= HOOK_AIL_SET_PREFERENCE && ip <= HOOK_AIL_DESTROY_WAVE_SYNTHESIZER &&
        audio_try_ail_hook(c, ip)) {
        return true;
    }
    tts_on_ip(c, ip);

    if (on_start_map(c, ip)) return true;
    if (on_widescreen(c, ip)) return true;

    switch (ip) {
        case HOOK_OPTIONS_OPEN:  hud_set_classic_options_open(true); break;
        case HOOK_OPTIONS_CLOSE: hud_set_classic_options_open(false); break;
        case HOOK_DO_POPUP_MENU:
            clamp_popup_menu(c);
            video_window_opens_at((int16_t)mem_r16(c, G_CLICK_X), (int16_t)mem_r16(c, G_CLICK_Y));
            break;
        case HOOK_TEXT_WINDOW:
        case HOOK_TEXT_WINDOW_PORTRAIT: window3d_text_window_opens(c); break;
        case HOOK_CONVERSATION_MAP_DRAWN: window3d_conversation_map_drawn(c); break;
        case HOOK_CONVERSATION_DRAWN:     window3d_conversation_drawn(); break;
        case HOOK_SHADE_RECT:             window3d_shade_rect(c); break;
        case HOOK_MODULE_INIT:            window3d_module_opens(c); break;
        case HOOK_FIGHT_START_ROUND: return on_fight_start_round(c);
        case HOOK_MAIN_LOOP:     return on_main_loop(c);
        case HOOK_VIEW3D_DRAW:   view3d_pick_begin(c); return false;
        case HOOK_VIEW3D_DRAWN:  return view3d_pick_end(c) || compare_3d_on_ip(c);
        case HOOK_DUPLICATE_SYSTEM_TEXT: return on_duplicate_system_text(c);
        default: break;
    }
    return false;
}
