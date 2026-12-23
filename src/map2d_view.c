/* The taller 2D map view, see map2d_view.h */
#include "map2d_view.h"
#include "albion_addrs.h"
#include "game_state.h"
#include "modern_ui.h"
#include "vga.h"
#include "video_sdl.h"
#include <string.h>

#define HIDDEN_ROWS (MAP2D_H - MAP2D_PANEL_Y)

/* Offsets into the game's scroll buffer descriptor (G_MAP2D_SURFACE) */
#define SURF_VIEW_W   0x0Au
#define SURF_VIEW_H   0x0Cu
#define SURF_START_X  0x1Eu /* where the view starts in the buffer, which wraps around */
#define SURF_START_Y  0x20u
#define SURF_HANDLE   0x2Eu
#define SURF_PIXELS   0x32u /* a descriptor of the buffer itself, with its size and clip area */
#define SURF_BUF_W    0x36u
#define SURF_BUF_H    0x38u
#define SURF_CLIP_W   0x50u /* the copy to the screen also limits the screen position with this */

/* Rows 192..239 of the map. The game has two ways to show the map, and both reach the visible
   screen later than the map is drawn, often a frame later:
   - usually it copies the scroll buffer straight to the screen. These rows are copied then, too.
   - before a window or a screen appears, it copies the map to its off-screen picture first. These
     rows wait in g_offscreen until the game shows that whole picture.
   So both parts of the view always come from the same game step. */
typedef struct MapRows {
    bool    is_map; /* false: that picture is not the map, so its own rows 192..239 count */
    uint8_t px[HIDDEN_ROWS][MAP2D_W];
} MapRows;

static MapRows  g_shown, g_offscreen;
static bool     g_tall_copy;          /* the direct copy being prepared shows all 240 rows */
static uint32_t g_copy_x, g_copy_y;   /* where it starts in the scroll buffer */
static uint16_t g_clip_w; /* the real SURF_CLIP_W during a copy to the screen */

static bool want_tall_view(void) {
    return video_is_modern_2d_active();
}

/* Six maps are narrower than the screen. The game would scroll to a negative position there, which
   it cannot draw. The view gets the width of the map instead, in the middle of the screen. */
static uint32_t view_width(CPU *c) {
    uint32_t w = mem_r16(c, G_MAP2D_VIEW_W);
    return (w == 0u || w > MAP2D_W) ? MAP2D_W : w;
}

int map2d_view_x(CPU *c) {
    return (int)(MAP2D_W - view_width(c)) / 2;
}

int map2d_view_height(CPU *c) {
    return mem_r16(c, G_MAP2D_VIEW_H) > MAP2D_CLASSIC_H ? MAP2D_H : MAP2D_CLASSIC_H;
}

/* The mouse areas of the game are nodes: +0 x, +2 y, +4 width, +6 height (u16) */
static uint32_t area_node(CPU *c, uint32_t id_addr) {
    uint32_t id = mem_r16(c, id_addr);
    if (id == 0u || id >= 250u) return 0u;
    uint32_t node = mem_r32(c, G_MOUSE_AREA_NODES + id * 4u);
    return (node != 0u && node < c->mem_size - 32u) ? node : 0u;
}

static void set_view_height(CPU *c, uint16_t h) {
    mem_w16(c, G_MAP2D_VIEW_H, h);
    mem_w16(c, G_MAP2D_VIEW_ROWS, (uint16_t)((h + 31u) / 16u));
}

/* Every map update starts here. If the graphics mode changed, allocate the scroll buffer again. */
static bool on_map_update(CPU *c) {
    uint16_t want = want_tall_view() ? MAP2D_H : MAP2D_CLASSIC_H;
    if (mem_r16(c, G_MAP2D_VIEW_H) == want) return false;
    if (mem_r16(c, G_MAP2D_SCRIPT_CAMERA) != 0u) return false; /* a script moves the view: wait */

    set_view_height(c, want);
    mem_w16(c, G_MAP2D_SURFACE + SURF_VIEW_H, want);
    uint32_t area = area_node(c, G_MAP2D_AREA_ID);
    if (area) mem_w16(c, area + 6u, want);

    push32(c, HOOK_MAP2D_UPDATE);
    push32(c, FN_MAP2D_ALLOC_VIEW);
    c->r[REG_EAX] = G_MAP2D_SURFACE;
    c->eip = FN_FREE_SCROLL_BUFFER;
    return true;
}

/* Copy the rows below the panel's edge from the scroll buffer, for a view that starts at (x0, y0) */
static void copy_hidden_rows(CPU *c, MapRows *to, uint32_t x0, uint32_t y0) {
    const uint32_t s = G_MAP2D_SURFACE;
    uint32_t bw = mem_r16(c, s + SURF_BUF_W), bh = mem_r16(c, s + SURF_BUF_H);
    uint32_t pixels = mem_handle_to_ptr(c, mem_r32(c, s + SURF_HANDLE));
    uint32_t w = view_width(c), left = (uint32_t)map2d_view_x(c);
    if (pixels == 0u || bw < w || bh < MAP2D_H) return;
    if (pixels >= c->mem_size || c->mem_size - pixels < bw * bh) return;

    x0 %= bw;
    to->is_map = true;
    uint32_t first = (bw - x0 < w) ? bw - x0 : w;
    memset(to->px, 0, sizeof(to->px));
    for (uint32_t i = 0; i < HIDDEN_ROWS; i++) {
        const uint8_t *row = c->mem + pixels + ((y0 + MAP2D_PANEL_Y + i) % bh) * bw;
        memcpy(to->px[i] + left, row + x0, first);
        memcpy(to->px[i] + left + first, row, w - first);
    }
}

/* The game copies the map. Leave the panel's rows alone. Returns whether there are hidden rows. */
static bool limit_map_copy(CPU *c, int height_reg) {
    if ((c->r[height_reg] & 0xFFFFu) <= MAP2D_CLASSIC_H) return false;
    c->r[height_reg] = MAP2D_CLASSIC_H;
    return true;
}

typedef struct Rect { int x0, y0, x1, y1; } Rect;

static Rect cursor_rect(CPU *c) {
    Rect r = { 0, 0, 0, 0 };
    uint32_t gto = mem_r32(c, G_MOUSE_PTR_GTO);
    if (gto == 0u || gto >= c->mem_size - 26u) return r;
    r.x0 = (int16_t)mem_r16(c, G_MOUSE_X) + (int16_t)mem_r16(c, gto + 14u);
    r.y0 = (int16_t)mem_r16(c, G_MOUSE_Y) + (int16_t)mem_r16(c, gto + 16u);
    r.x1 = r.x0 + mem_r16(c, gto + 18u);
    r.y1 = r.y0 + mem_r16(c, gto + 20u);
    return r;
}

/* Black beside a narrow map, except for the pixels in `keep` */
static void clear_sides(CPU *c, uint8_t *pixels, Rect keep) {
    int left = map2d_view_x(c), right = left + (int)view_width(c);
    if (left == 0 || pixels == NULL) return;
    for (int y = 0; y < MAP2D_CLASSIC_H; y++) {
        uint8_t *row = pixels + y * MAP2D_W;
        bool all = (y < keep.y0 || y >= keep.y1);
        for (int x = 0; x < MAP2D_W; x++) {
            if (x == left) x = right;
            if (all || x < keep.x0 || x >= keep.x1) row[x] = 0;
        }
    }
}

static void clear_buffer_sides(CPU *c) {
    uint32_t pixels = mem_r32(c, G_SCREEN_SURFACE + 10u);
    if (mem_r16(c, G_SCREEN_SURFACE + 4u) != MAP2D_W) return;
    if (pixels == 0u || pixels >= c->mem_size || c->mem_size - pixels < MAP2D_W * MAP2D_H) return;
    clear_sides(c, c->mem + pixels, (Rect){ 0, 0, 0, 0 });
}

static void add16(CPU *c, uint32_t addr, int d) {
    mem_w16(c, addr, (uint16_t)(mem_r16(c, addr) + d));
}

static void on_map_init(CPU *c) {
    uint32_t map_w = mem_r16(c, G_MAP2D_MAP_TILES_W) * 16u;
    mem_w16(c, G_MAP2D_VIEW_W, (uint16_t)((map_w == 0u || map_w > MAP2D_W) ? MAP2D_W : map_w));
    mem_w16(c, G_MAP2D_VIEW_H, want_tall_view() ? MAP2D_H : MAP2D_CLASSIC_H);
}

bool map2d_on_ip(CPU *c, uint32_t ip) {
    const int left = map2d_view_x(c);
    const uint32_t ebp = c->r[REG_EBP];
    switch (ip) {
        case HOOK_MAP2D_INIT:
            on_map_init(c);
            break;
        case HOOK_MAP2D_UPDATE:
            return on_map_update(c);
        case HOOK_MAP2D_TO_SCREEN:
            if (c->r[REG_ESI] != G_MAP2D_SURFACE) break;
            g_tall_copy = limit_map_copy(c, REG_EAX);
            g_copy_x = mem_r16(c, G_MAP2D_SURFACE + SURF_START_X);
            g_copy_y = mem_r16(c, G_MAP2D_SURFACE + SURF_START_Y);
            c->r[REG_EDI] += (uint32_t)left;
            if (left > 0) {
                clear_sides(c, vga_vesa_pixels(c), cursor_rect(c));
                g_clip_w = mem_r16(c, G_MAP2D_SURFACE + SURF_CLIP_W);
                mem_w16(c, G_MAP2D_SURFACE + SURF_CLIP_W, MAP2D_W);
            }
            break;
        case HOOK_MAP2D_TO_SCREEN_END:
            if (g_clip_w != 0u) mem_w16(c, G_MAP2D_SURFACE + SURF_CLIP_W, g_clip_w);
            g_clip_w = 0u;
            break;
        case HOOK_SURFACE_TO_SCREEN_CLIP: {
            uint32_t surface = mem_r32(c, mem_r32(c, ebp - 0x4Cu) + 0x28u);
            if (surface != G_MAP2D_SURFACE + SURF_PIXELS) break;
            c->r[REG_EDX] += (uint32_t)left;
            if (g_tall_copy) copy_hidden_rows(c, &g_shown, g_copy_x, g_copy_y);
            break;
        }
        case HOOK_WHOLE_SURFACE_TO_SCREEN:
            if (mem_r32(c, ebp - 0x1Cu) == G_SCREEN_SURFACE) g_shown = g_offscreen;
            break;
        case HOOK_MAP2D_TO_BUFFER:
            if (c->r[REG_EAX] != G_MAP2D_SURFACE) break;
            if (limit_map_copy(c, REG_EDX)) {
                copy_hidden_rows(c, &g_offscreen, mem_r16(c, G_MAP2D_SURFACE + SURF_START_X),
                                 mem_r16(c, G_MAP2D_SURFACE + SURF_START_Y));
            }
            c->r[REG_EBX] += (uint32_t)left;
            if (left > 0) clear_buffer_sides(c);
            break;
        case HOOK_COPY_SURFACE: /* a new screen starts with the stone background */
            if (c->r[REG_EAX] == G_SLAB_SURFACE && c->r[REG_EDX] == G_SCREEN_SURFACE &&
                mem_r16(c, c->r[REG_ESP] + 4u) == 360u && mem_r16(c, c->r[REG_ESP] + 8u) == 240u) {
                g_offscreen.is_map = false;
            }
            break;
        case HOOK_MAP2D_MOUSE_AREA:      c->r[REG_EBX] = (uint32_t)left; break;
        case HOOK_MAP2D_MOUSE_DIRECTION:
        case HOOK_MAP2D_MARK_TILE:       c->r[REG_EAX] -= (uint32_t)left; break;
        case HOOK_MAP2D_MARK_DRAW:
        case HOOK_MAP2D_FULL_RECT:       add16(c, ebp - 0x8u, left); break;
        case HOOK_MAP2D_PARTY_RECT:      add16(c, ebp - 0x18u, left); break;
        case HOOK_MAP2D_TILE_POS:        add16(c, ebp - 0x14u, left); break;
        case HOOK_MAP2D_ANIM_CLIP_A:
        case HOOK_MAP2D_ANIM_CLIP_B:     c->r[REG_EDX] += (uint32_t)left; break;
        case HOOK_MAP2D_ANIM_SPRITES:    c->r[REG_ECX] -= (uint32_t)left; break;
        default: break;
    }
    return false;
}

bool map2d_draw_hidden_rows(uint32_t *argb) {
    if (!g_shown.is_map) return false;
    for (int y = 0; y < HIDDEN_ROWS; y++) {
        uint32_t *dst = argb + (MAP2D_PANEL_Y + y) * MAP2D_W;
        for (int x = 0; x < MAP2D_W; x++) dst[x] = g_palette[g_shown.px[y][x]];
    }
    return true;
}

void map2d_draw_cursor(CPU *c, uint32_t *argb, int out_w, int out_h, int mx, int my, int first_row) {
    if (mem_r16(c, G_MOUSE_HIDDEN) != 0u) return;
    /* Cursor graphic: +14 x and +16 y offset, +18 width, +20 height, +26 pixels */
    uint32_t gto = mem_r32(c, G_MOUSE_PTR_GTO);
    if (gto == 0u || gto >= c->mem_size - 26u) return;
    int w = mem_r16(c, gto + 18u), h = mem_r16(c, gto + 20u);
    if (w <= 0 || h <= 0 || w > 64 || h > 64 || (uint32_t)(w * h) > c->mem_size - gto - 26u) return;
    int x0 = mx + (int16_t)mem_r16(c, gto + 14u), y0 = my + (int16_t)mem_r16(c, gto + 16u);
    const uint8_t *px = c->mem + gto + 26u;
    for (int y = 0; y < h; y++) {
        int dy = y0 + y;
        if (dy < first_row || dy < 0 || dy >= out_h) continue;
        for (int x = 0; x < w; x++) {
            int dx = x0 + x;
            uint8_t p = px[y * w + x];
            if (p != 0u && dx >= 0 && dx < out_w) argb[dy * out_w + dx] = g_palette[p];
        }
    }
}

/* While exploring with the tall view, the panel is not visible, so its mouse areas move off the
   screen and the map gets the clicks there. */
void map2d_route_mouse(CPU *c, bool to_panel) {
    bool hide = !to_panel && want_tall_view() && map2d_view_height(c) == MAP2D_H &&
                is_in_2d_map_screen(c, NULL) && !hud_is_menu_open();
    uint32_t node = area_node(c, G_PANEL_AREA_ID);
    if (node == 0u) return;
    uint16_t y = mem_r16(c, node + 2u);
    if (hide && y == MAP2D_PANEL_Y) mem_w16(c, node + 2u, MAP2D_H);
    else if (!hide && y == MAP2D_H) mem_w16(c, node + 2u, MAP2D_PANEL_Y);
}
