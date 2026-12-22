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
    bool  filter_linear; /* Smooth instead of crisp textures */
    bool  pure;          /* No improvements at all, for comparisons with the original's picture */
} View3D;

/* Fill out_scene with what the original's 3D view would show now, read from the game's memory.
   palette: the 256 colours on screen (ARGB). The scene stays valid until the next call. */
bool albion_3d_build_scene(CPU *c, const uint32_t *palette, const View3D *view, VkScene3D *out_scene);

void albion_3d_scene_shutdown(void);
