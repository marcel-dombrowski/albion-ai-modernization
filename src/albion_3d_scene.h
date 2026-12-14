#pragma once
#include "cpu.h"
#include "vk_renderer.h"
#include <stdbool.h>
#include <stdint.h>

/* Build/update Albion's live 3D scene & texture atlas from guest RAM and fill VkScene3D.
   pitch_rad: camera vertical pitch in radians ([-1.48 .. +1.48] = [-85 deg .. +85 deg]).
   aspect: viewport width / height.
   filter_linear: false = crisp nearest-neighbor pixel art, true = smooth linear. */
bool albion_3d_build_scene(CPU *c, const uint32_t *palette,
                           float pitch_rad, float aspect, bool filter_linear,
                           VkScene3D *out_scene);

void albion_3d_scene_shutdown(void);
