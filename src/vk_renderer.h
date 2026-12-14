#pragma once
#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    float x, y, z;
    float u, v;
    float shade;
} VkVert3D;

typedef struct {
    bool  in_3d_mode;
    bool  show_fixation_dot;
    bool  show_compass;
    bool  bloom_2d;
    float zoom_2d;
    float comfort_vig;
    float yaw_norm;
} VkPresentParams;

typedef struct {
    float mvp[16];          /* column-major 4x4 projection * view */
    float sky_mvp[16];      /* column-major 4x4 projection * view (rotation only, no translation) */
    float fog_r, fog_g, fog_b, fog_dist;
    float cam_x, cam_y, cam_z;
    const VkVert3D *sky_verts;
    uint32_t        sky_vert_count;
    const VkVert3D *world_verts;
    uint32_t        world_vert_count;
    bool            filter_linear; /* false = crisp nearest mag, true = linear mag */
} VkScene3D;

bool vk_renderer_init(SDL_Window *win);
void vk_renderer_shutdown(void);
void vk_renderer_get_drawable_size(int *w, int *h);

/* Upload 2048x2048 (or WxH) BGRA8 texture atlas for the 3D world */
void vk_renderer_upload_atlas(const uint32_t *bgra, int w, int h);

/* Present 2D framebuffer (with CRT / xBR HD / Sharp / Bloom / Zoom) */
void vk_renderer_present_2d(const uint32_t *argb, int tex_w, int tex_h,
                            int dst_x, int dst_y, int dst_w, int dst_h,
                            int filter_mode, const VkPresentParams *p);

/* Render native-resolution 3D world + transparent HUD/portrait overlay in one Vulkan pass */
void vk_renderer_present_3d(const VkScene3D *scene,
                            const uint32_t *hud_argb, int hud_w, int hud_h,
                            const VkPresentParams *p);
