#include "albion_3d_scene.h"
#include "albion_addrs.h"
#include "video_sdl.h"
#include "view3d_pick.h"
#include <math.h>

#define VIEW_W 360 /* The game's own 3D view */
#define VIEW_H 192
#define STEEP  90  /* Rows that the horizon is moved for places far up or down */
#define MAX_TILES 2400 /* The game draws nothing at all if it would have to look at more */

static struct {
    bool     active;
    uint32_t focal_x, focal_y, near, tiles, half_width;
    uint16_t horizon, set_horizon;
} g_pick;

bool view3d_pick_active(void) { return g_pick.active; }

/* Tiles in the box around the triangle that the game looks at, as it counts them itself */
static double tiles_in_box(CPU *c, double tiles, double half_width) {
    double square = mem_r16(c, G_SQUARE3D_SIZE), a = mem_r32(c, G_CAM3D_ANGLE) / 65536.0 * 2.0 * M_PI / 16384.0;
    double x = (int32_t)mem_r32(c, G_CAM3D_X_INT) / square, y = (int32_t)mem_r32(c, G_CAM3D_Y) / square;
    double wide = 1.0, high = 1.0;
    for (int axis = 0; axis < 2; axis++) {
        double from = axis ? y : x, size = mem_r32(c, axis ? G_VIEW3D_MAP_H : G_VIEW3D_MAP_W);
        double ahead = tiles * (axis ? cos(a) : -sin(a)), side = fabs(half_width * (axis ? sin(a) : cos(a)));
        double low = fmax(from + fmin(ahead - side, 0.0) - 2.0, 0.0), top = fmin(from + fmax(ahead + side, 0.0) + 2.0, size);
        *(axis ? &high : &wide) = fmax(top - low, 0.0) + 1.0;
    }
    return wide * high;
}

void view3d_pick_begin(CPU *c) {
    uint32_t click = mem_r32(c, G_VIEW3D_CLICK);
    View3D view;
    if (g_pick.active || click == 0u || mem_r16(c, G_VIEW3D_WIDTH) != VIEW_W || !video_3d_view(&view)) return;

    Projection3D p;
    albion_3d_projection(c, &view, &p);
    /* The game's picture is stretched over the window */
    double focal_x = p.shown_x * VIEW_W / (VIEW_H * view.aspect), focal_y = p.shown_y;
    double horizon = p.horizon;

    /* The game's picture is about a pixel further to the right and down than ours */
    mem_w16(c, click + 2u, (uint16_t)(mem_r16(c, click + 2u) + (mem_r16(c, click + 2u) < VIEW_W - 1)));
    mem_w16(c, click + 4u, (uint16_t)(mem_r16(c, click + 4u) + (mem_r16(c, click + 4u) < VIEW_H - 1)));

    if (p.turn != 0.0) {
        /* The game cannot tilt its view, but it can look in the same direction: undo the tilt, and shorten
           the focal length until the place is inside its picture */
        double side = (mem_r16(c, click + 2u) - VIEW_W / 2) / focal_x;
        double slope = (horizon - (mem_r16(c, click + 4u) - VIEW_H / 2)) / focal_y;
        double ahead = fmax(cos(p.turn) - slope * sin(p.turn), 0.15); /* Not behind the camera */
        double up = (slope * cos(p.turn) + sin(p.turn)) / ahead;
        side /= ahead;
        horizon = up < 0.0 ? -STEEP : STEEP;
        focal_x = fmin(focal_x, (VIEW_W / 2 - 4) / fmax(fabs(side), 0.01));
        focal_y = fmin(focal_y, (VIEW_H / 2 + STEEP - 4) / fmax(fabs(up), 0.01));
        mem_w16(c, click + 2u, (uint16_t)lround(VIEW_W / 2 + side * focal_x));
        mem_w16(c, click + 4u, (uint16_t)lround(VIEW_H / 2 + horizon - up * focal_y));
    }

    g_pick.active     = true;
    g_pick.focal_x    = mem_r32(c, G_VIEW3D_FOCAL_X);
    g_pick.focal_y    = mem_r32(c, G_VIEW3D_FOCAL_Y);
    g_pick.near       = mem_r32(c, G_VIEW3D_NEAR);
    g_pick.tiles      = mem_r32(c, G_VIEW3D_TILES);
    g_pick.half_width = mem_r32(c, G_VIEW3D_HALF_WIDTH);
    g_pick.horizon    = mem_r16(c, G_CAM3D_HORIZON_Y);
    g_pick.set_horizon = (uint16_t)(int16_t)lround(horizon);

    /* Only what is in the direction of the click matters */
    double tiles = (int32_t)g_pick.tiles, side = fabs(mem_r16(c, click + 2u) - VIEW_W / 2) / focal_x;
    while (tiles > 5.0 && tiles_in_box(c, tiles, tiles * side + 3.0) > MAX_TILES) tiles -= 1.0;
    mem_w32(c, G_VIEW3D_FOCAL_X, (uint32_t)lround(focal_x));
    mem_w32(c, G_VIEW3D_FOCAL_Y, (uint32_t)lround(focal_y));
    mem_w32(c, G_VIEW3D_NEAR, (uint32_t)lround(g_pick.near * p.zoom));
    mem_w32(c, G_VIEW3D_TILES, (uint32_t)lround(tiles));
    mem_w32(c, G_VIEW3D_HALF_WIDTH, (uint32_t)lround(tiles * side + 3.0));
    mem_w16(c, G_CAM3D_HORIZON_Y, g_pick.set_horizon);
    mem_w8(c, G_VIEW3D_CHANGED, 1);
}

bool view3d_pick_end(CPU *c) {
    if (!g_pick.active) return false;
    g_pick.active = false;
    mem_w32(c, G_VIEW3D_FOCAL_X, g_pick.focal_x);
    mem_w32(c, G_VIEW3D_FOCAL_Y, g_pick.focal_y);
    mem_w32(c, G_VIEW3D_NEAR, g_pick.near);
    mem_w32(c, G_VIEW3D_TILES, g_pick.tiles);
    mem_w32(c, G_VIEW3D_HALF_WIDTH, g_pick.half_width);
    /* Unless the player looked up or down in the meantime */
    if (mem_r16(c, G_CAM3D_HORIZON_Y) == g_pick.set_horizon) mem_w16(c, G_CAM3D_HORIZON_Y, g_pick.horizon);
    mem_w8(c, G_VIEW3D_CHANGED, 1);
    /* Found. Now draw the game's own view, it may stay on screen behind a menu. */
    mem_w32(c, G_VIEW3D_CLICK, 0);
    c->eip = HOOK_VIEW3D_DRAW;
    return true;
}
