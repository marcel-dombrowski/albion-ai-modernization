#pragma once
#include "cpu.h"
#include "vk_renderer.h"
#include <stdbool.h>
#include <stdint.h>

/* How to look at the scene */
typedef struct {
    int   pitch;         /* Look up (+) or down (-), +-220. Up to +-94 the horizon moves as in the original,
                            beyond that the view really tilts, up to 85 degrees. */
    float aspect;        /* Width : height of the picture on screen */
    bool  wide;          /* Wide field of view instead of the original's */
    bool  filter_linear; /* Smooth instead of crisp textures */
    bool  pure;          /* No improvements at all, for comparisons with the original's picture */
} View3D;

/* The numbers behind a view. The game's own picture is 360x192 pixels, 8/9 as wide as high; "rows" are
   192nds of the height, also in a picture of another size. */
typedef struct {
    double zoom;             /* 1 = the original's field of view, less = wider */
    double focal_x, focal_y; /* The original's: its columns and rows per unit of slope */
    double shown_x, shown_y; /* Rows per unit of slope in this view */
    double horizon;          /* Rows from the middle up to the horizon, before the tilt */
    double turn;             /* Extra tilt beyond the original's, radians */
    double flat_t;           /* 0 = flat objects as in the original, 1 = really flat */
} Projection3D;

void albion_3d_projection(CPU *c, const View3D *view, Projection3D *out);

/* Fill out_scene with what the original's 3D view would show now, read from the game's memory.
   palette: the 256 colours on screen (ARGB). The scene stays valid until the next call. */
bool albion_3d_build_scene(CPU *c, const uint32_t *palette, const View3D *view, VkScene3D *out_scene);

/* False on a map that the game has loaded but not drawn yet: its pointers still lead to the map before,
   or nowhere */
bool albion_3d_is_prepared(CPU *c);

void albion_3d_scene_shutdown(void);
