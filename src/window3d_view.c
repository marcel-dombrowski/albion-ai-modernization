#include "window3d_view.h"
#include "albion_addrs.h"
#include "game_state.h"
#include "map2d_view.h"
#include "vga.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Layout of a window: the frame is 7 pixels wide on every side, with a 16x16 picture on each corner.
   The shadow starts 10 pixels from the left and the top, and reaches the right and bottom edge. */
#define FRAME_OUT   4
#define FRAME_IN    7
#define CORNER      16
#define SHADOW_FROM 10

#define MAX_WINDOWS 8
#define SCREEN_W    MAP2D_W
#define SCREEN_H    MAP2D_H

typedef struct {
    int      x, y, w, h;
    bool     menu;   /* A pop-up menu */
    bool     text;   /* A text window: its inside is not stone, but the darkened picture behind it */
    uint32_t behind; /* Address of the saved picture behind the window, w * h; not for text windows */
} GameWindow;

static GameWindow g_win[MAX_WINDOWS];
static int        g_win_count = 0;

static uint16_t   g_text_level = 0;                     /* Module level of the text window */
static uint16_t   g_text_area = 0;                      /* Its entry on the area stack; the text itself comes above it */
static uint8_t    g_text_behind[SCREEN_W * SCREEN_H];   /* The screen before it was drawn */

/* A conversation: the screen before it was drawn, and what darkens or lightens parts of that */
#define CONVERSATION_H 192 /* the stone panel below is not part of it */
#define MAX_SHADES     64
typedef struct { int x, y, w, h; uint32_t table; } ShadeRect;
static uint8_t    g_conv_behind[SCREEN_W * CONVERSATION_H];
static ShadeRect  g_conv_shades[MAX_SHADES];
static int        g_conv_shade_count = 0;
static enum { CONV_NONE, CONV_DRAWING, CONV_DRAWN } g_conv_state = CONV_NONE;
static bool       g_conv_shown = false;

static const uint8_t *screen_pixels(CPU *c) {
    uint32_t px = mem_r32(c, G_SCREEN_SURFACE + 10u);
    if (mem_r16(c, G_SCREEN_SURFACE + 4u) != SCREEN_W || mem_r16(c, G_SCREEN_SURFACE + 6u) != SCREEN_H) return NULL;
    if (px == 0u || px >= c->mem_size - SCREEN_W * SCREEN_H) return NULL;
    return c->mem + px;
}

void window3d_text_window_opens(CPU *c) {
    const uint8_t *screen = screen_pixels(c);
    g_text_level = 0;
    if (!screen) return;
    memcpy(g_text_behind, screen, sizeof(g_text_behind));
    g_text_level = (uint16_t)(mem_r16(c, G_MODULE_STACK_INDEX) + 1u);
    g_text_area = (uint16_t)(mem_r16(c, G_AREA_STACK_INDEX) + 1u);
}

void window3d_module_opens(CPU *c) {
    if (mem_r16(c, c->r[REG_EAX] + 4u) == 7u) g_conv_state = CONV_NONE; /* the old one is not on the screen */
}

void window3d_conversation_map_drawn(CPU *c) {
    const uint8_t *screen = screen_pixels(c);
    g_conv_state = CONV_NONE;
    if (!screen) return;
    memcpy(g_conv_behind, screen, sizeof(g_conv_behind));
    g_conv_shade_count = 0;
    g_conv_state = CONV_DRAWING;
}

void window3d_shade_rect(CPU *c) {
    if (g_conv_state != CONV_DRAWING || c->r[REG_EAX] != G_SCREEN_SURFACE || g_conv_shade_count == MAX_SHADES) return;
    uint32_t sp = c->r[REG_ESP], table = mem_r32(c, sp + 8u);
    if (table >= c->mem_size - 256u) return;
    g_conv_shades[g_conv_shade_count++] = (ShadeRect){
        (int16_t)c->r[REG_EDX], (int16_t)c->r[REG_EBX], (int16_t)c->r[REG_ECX], (int16_t)mem_r32(c, sp + 4u), table
    };
}

void window3d_conversation_drawn(void) {
    if (g_conv_state == CONV_DRAWING) g_conv_state = CONV_DRAWN;
}

void window3d_set_conversation(bool shown) { g_conv_shown = shown; }

static bool is_on_screen(const GameWindow *win) {
    return win->w >= 2 * CORNER && win->h >= 2 * CORNER && win->x >= 0 && win->y >= 0 &&
           win->x + win->w <= SCREEN_W && win->y + win->h <= SCREEN_H;
}

static bool find_text_window(CPU *c, GameWindow *win) {
    uint32_t area = G_AREA_STACK + (uint32_t)g_text_area * 8u;
    *win = (GameWindow){
        .x = (int16_t)mem_r16(c, area), .y = (int16_t)mem_r16(c, area + 2u),
        .w = mem_r16(c, area + 4u), .h = mem_r16(c, area + 6u), .text = true,
    };
    return is_on_screen(win);
}

/* A window without a saved picture (win->behind == 0) is not drawn yet */
static bool find_object_window(CPU *c, uint32_t id, GameWindow *win) {
    uint32_t node = mem_r32(c, G_MOUSE_AREA_NODES + id * 4u);
    if (node == 0u || node >= c->mem_size - 64u) return false;
    uint32_t cls = mem_r32(c, node + 0x16u);
    if (cls >= c->mem_size - 2u || !(mem_r16(c, cls) & 0x10u)) return false; /* 0x10: keeps what is behind it */
    *win = (GameWindow){
        .x = (int16_t)mem_r16(c, node), .y = (int16_t)mem_r16(c, node + 2u),
        .w = mem_r16(c, node + 4u), .h = mem_r16(c, node + 6u),
        .menu = cls == G_CLASS_POPUP_MENU,
        .behind = mem_handle_to_ptr(c, mem_r32(c, node + 0x1Au)),
    };
    if (win->behind == 0u) return true;
    /* The saved picture has the size of the window */
    return is_on_screen(win) && win->behind < c->mem_size - (uint32_t)(win->w * win->h) &&
           mem_r16(c, node + 0x22u) == win->w && mem_r16(c, node + 0x24u) == win->h;
}

bool window3d_find(CPU *c) {
    g_win_count = 0;
    uint16_t depth = mem_r16(c, G_MODULE_STACK_INDEX);
    if (depth >= MAX_WINDOWS || !screen_pixels(c)) return false;

    /* Every window has its own module, and with it its own tree of mouse areas */
    uint16_t trees = mem_r16(c, G_AREA_TREE_INDEX), tree = 0, first = 1;
    if (g_conv_shown) { /* the conversation has its own tree too */
        query_albion_screen_state(c, NULL, NULL, &first);
        first++;
        tree = 1;
    }
    for (uint16_t level = first; level <= depth; level++) {
        uint32_t module = G_MODULE_STACK + level * 30u;
        if (mem_r8(c, module + 2u) != 1u) continue;
        if (mem_r32(c, module + 10u) != G_WINDOW_MODULE_FN || ++tree > trees) return false;
        uint16_t root = mem_r16(c, G_AREA_TREES + tree * 6u);
        GameWindow *win = &g_win[g_win_count];
        if (root == 0u) { /* no areas for the mouse: a text window, or a window that is about to open */
            if (level != g_text_level || mem_r16(c, G_AREA_STACK_INDEX) < g_text_area) continue;
            if (!find_text_window(c, win)) return false;
        } else {
            if (!find_object_window(c, root, win)) return false;
            if (win->behind == 0u) continue;
        }
        g_win_count++;
    }
    return tree == trees;
}

bool window3d_is_menu(void) { return !g_conv_shown && g_win_count > 0 && g_win[0].menu; }

void window3d_keep_inside(WindowPlace *p, int out_w, int out_h) {
    if (g_conv_shown) return;
    /* The window on top comes last, so it has the last word */
    for (int i = 0; i < g_win_count; i++) {
        const GameWindow *win = &g_win[i];
        float over_x = p->ox + (float)(win->x + win->w) * p->sx - (float)out_w;
        float over_y = p->oy + (float)(win->y + win->h) * p->sy - (float)out_h;
        if (over_x > 0.0f) p->ox -= over_x;
        if (over_y > 0.0f) p->oy -= over_y;
        float left = p->ox + (float)win->x * p->sx, top = p->oy + (float)win->y * p->sy;
        if (left < 0.0f) p->ox -= left;
        if (top < 0.0f) p->oy -= top;
    }
}

bool window3d_hit(int gx, int gy) {
    for (int i = 0; i < g_win_count; i++) {
        const GameWindow *win = &g_win[i];
        if (gx >= win->x && gx < win->x + win->w && gy >= win->y && gy < win->y + win->h) return true;
    }
    return false;
}

/* The game darkens with a table from colour to colour. The nearest thing for a picture of ours is a
   transparent colour: channel = strength * old + rest. */
static uint32_t shade_as_argb(CPU *c, uint32_t table) {
    double mean_old[3] = {0}, mean_new[3] = {0}, cov = 0.0, var = 0.0;
    for (int i = 1; i < 256; i++) { /* colour 0 is not used for pictures */
        uint32_t a = g_palette[i], b = g_palette[mem_r8(c, table + (uint32_t)i)];
        for (int k = 0; k < 3; k++) {
            mean_old[k] += (double)((a >> (k * 8)) & 0xFFu) / 255.0;
            mean_new[k] += (double)((b >> (k * 8)) & 0xFFu) / 255.0;
        }
    }
    for (int i = 1; i < 256; i++) {
        uint32_t a = g_palette[i], b = g_palette[mem_r8(c, table + (uint32_t)i)];
        for (int k = 0; k < 3; k++) {
            double x = (double)((a >> (k * 8)) & 0xFFu) - mean_old[k];
            double y = (double)((b >> (k * 8)) & 0xFFu) - mean_new[k];
            cov += x * y;
            var += x * x;
        }
    }
    double keep = var > 0.0 ? cov / var : 0.5;
    keep = keep < 0.2 ? 0.2 : (keep > 0.9 ? 0.9 : keep);
    uint32_t argb = (uint32_t)lround((1.0 - keep) * 255.0) << 24;
    for (int k = 0; k < 3; k++) {
        double v = (mean_new[k] - keep * mean_old[k]) / (1.0 - keep);
        argb |= (uint32_t)lround(v < 0.0 ? 0.0 : (v > 255.0 ? 255.0 : v)) << (k * 8);
    }
    return argb;
}

/* The pixel of the corner picture at (x, y) of the window, or -1 if there is no corner */
static int corner_pixel(CPU *c, const GameWindow *win, int x, int y) {
    bool right = x >= win->w - CORNER, bottom = y >= win->h - CORNER;
    if ((x >= CORNER && !right) || (y >= CORNER && !bottom)) return -1;
    if (right) x -= win->w - CORNER;
    if (bottom) y -= win->h - CORNER;
    uint32_t pic = G_WINDOW_CORNERS + (uint32_t)((bottom ? 2 : 0) + (right ? 1 : 0)) * CORNER * CORNER;
    return mem_r8(c, pic + (uint32_t)(y * CORNER + x));
}

/* One pixel of a window; 0 where the picture behind it is visible */
static uint32_t window_pixel(CPU *c, const GameWindow *win, int x, int y, uint8_t px, uint32_t shadow) {
    int dx = win->w - 1 - x, dy = win->h - 1 - y; /* distance from the right and bottom edge */
    int in = x < y ? x : y;
    if (dx < in) in = dx;
    if (dy < in) in = dy;
    int corner = corner_pixel(c, win, x, y);
    if (corner > 0 || (corner < 0 && in >= FRAME_OUT && in < FRAME_IN)) return g_palette[px]; /* frame */
    if (in >= FRAME_IN) { /* inside */
        if (!win->text) return g_palette[px];
        uint8_t behind = g_text_behind[(win->y + y) * SCREEN_W + win->x + x];
        return px == mem_r8(c, G_SHADE_TEXT_WINDOW + behind) ? shadow : g_palette[px];
    }
    return (x >= SHADOW_FROM && y >= SHADOW_FROM) ? shadow : 0u;
}

/* Put a pixel behind what is there already */
static uint32_t blend_under(uint32_t top, uint32_t below) {
    uint32_t ta = top >> 24, ba = below >> 24;
    if (ta == 255u || ba == 0u) return top;
    if (ta == 0u) return below;
    uint32_t wb = ba * (255u - ta) / 255u, a = ta + wb, argb = a << 24;
    for (int s = 0; s < 24; s += 8) {
        argb |= ((((top >> s) & 0xFFu) * ta + ((below >> s) & 0xFFu) * wb) / a) << s;
    }
    return argb;
}

/* The conversation without the map behind it, in the pixels of the game's screen */
static const uint32_t *take_out_conversation(CPU *c, const uint8_t *screen) {
    static uint8_t  expected[SCREEN_W * CONVERSATION_H]; /* the map behind it, shaded like the game did */
    static uint32_t shade[SCREEN_W * CONVERSATION_H], out[SCREEN_W * CONVERSATION_H];
    static bool     drawn[SCREEN_W * CONVERSATION_H];
    memcpy(expected, g_conv_behind, sizeof(expected));
    memset(shade, 0, sizeof(shade));
    for (int i = 0; i < g_conv_shade_count; i++) {
        const ShadeRect *r = &g_conv_shades[i];
        const uint32_t argb = shade_as_argb(c, r->table);
        for (int y = r->y < 0 ? 0 : r->y; y < r->y + r->h && y < CONVERSATION_H; y++) {
            for (int x = r->x < 0 ? 0 : r->x; x < r->x + r->w && x < SCREEN_W; x++) {
                int at = y * SCREEN_W + x;
                expected[at] = mem_r8(c, r->table + expected[at]);
                shade[at] = blend_under(argb, shade[at]);
            }
        }
    }

    const uint32_t shadow_stone = shade_as_argb(c, G_SHADE_WINDOW), shadow_text = shade_as_argb(c, G_SHADE_TEXT_WINDOW);
    for (int at = 0; at < SCREEN_W * CONVERSATION_H; at++) {
        uint8_t px = screen[at], map = expected[at];
        drawn[at] = false;
        if (px == map) out[at] = shade[at];
        else if (px == mem_r8(c, G_SHADE_WINDOW + map)) out[at] = blend_under(shadow_stone, shade[at]);
        else if (px == mem_r8(c, G_SHADE_TEXT_WINDOW + map)) out[at] = blend_under(shadow_text, shade[at]);
        else drawn[at] = true;
        if (drawn[at]) out[at] = g_palette[px];
    }
    /* A drawn pixel can have the colour of the map by chance: it is one if most pixels around it are */
    for (int y = 1; y < CONVERSATION_H - 1; y++) {
        for (int x = 1; x < SCREEN_W - 1; x++) {
            int at = y * SCREEN_W + x, around = 0;
            if (drawn[at]) continue;
            for (int dy = -SCREEN_W; dy <= SCREEN_W; dy += SCREEN_W) {
                for (int dx = -1; dx <= 1; dx++) around += drawn[at + dy + dx];
            }
            if (around >= 5) out[at] = g_palette[screen[at]];
        }
    }
    return out;
}

bool window3d_compose(CPU *c, const WindowPlace *p, int out_w, int out_h, int cursor_x, int cursor_y,
                      WindowLayer *out) {
    static uint32_t *layer = NULL;
    static size_t layer_size = 0;
    static uint8_t screen[SCREEN_W * SCREEN_H];
    const uint8_t *live = screen_pixels(c);
    if (!live || p->sx <= 0.0f || p->sy <= 0.0f || out_w <= 0 || out_h <= 0) return false;

    int x0 = (int)floorf(-p->ox / p->sx), y0 = (int)floorf(-p->oy / p->sy); /* game pixel in the corner */
    int w = (int)ceilf((float)out_w / p->sx) + 1, h = (int)ceilf((float)out_h / p->sy) + 1;
    if (w > 4096 || h > 4096) return false;
    size_t size = (size_t)w * (size_t)h * sizeof(uint32_t);
    if (size > layer_size) {
        free(layer);
        layer = malloc(size);
        layer_size = layer ? size : 0;
        if (!layer) return false;
    }
    memset(layer, 0, size);

    const uint32_t shadow_stone = shade_as_argb(c, G_SHADE_WINDOW), shadow_text = shade_as_argb(c, G_SHADE_TEXT_WINDOW);
    memcpy(screen, live, sizeof(screen));
    for (int i = g_win_count - 1; i >= 0; i--) { /* from the top to the bottom */
        const GameWindow *win = &g_win[i];
        for (int y = 0; y < win->h; y++) {
            uint8_t *row = screen + (win->y + y) * SCREEN_W + win->x;
            int ly = win->y + y - y0;
            for (int x = 0; x < win->w; x++) {
                int lx = win->x + x - x0;
                if (lx < 0 || ly < 0 || lx >= w || ly >= h) continue;
                uint32_t *dst = &layer[ly * w + lx];
                *dst = blend_under(*dst, window_pixel(c, win, x, y, row[x], win->text ? shadow_text : shadow_stone));
            }
            /* Take the window away, for the one below it */
            if (win->text) memcpy(row, g_text_behind + (win->y + y) * SCREEN_W + win->x, (size_t)win->w);
            else memcpy(row, c->mem + win->behind + (uint32_t)(y * win->w), (size_t)win->w);
        }
    }
    if (g_conv_shown && g_conv_state == CONV_DRAWN) {
        const uint32_t *conversation = take_out_conversation(c, screen);
        for (int y = 0; y < CONVERSATION_H; y++) {
            for (int x = 0; x < SCREEN_W; x++) {
                int lx = x - x0, ly = y - y0;
                if (lx < 0 || ly < 0 || lx >= w || ly >= h) continue;
                uint32_t *dst = &layer[ly * w + lx];
                *dst = blend_under(*dst, conversation[y * SCREEN_W + x]);
            }
        }
    }
    map2d_draw_cursor(c, layer, w, h, cursor_x - x0, cursor_y - y0, 0);

    *out = (WindowLayer){ .argb = layer, .w = w, .h = h, .x = p->ox + (float)x0 * p->sx,
                          .y = p->oy + (float)y0 * p->sy, .sx = p->sx, .sy = p->sy };
    return true;
}
