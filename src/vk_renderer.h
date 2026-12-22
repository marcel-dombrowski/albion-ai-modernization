#pragma once
#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>

/* The 3D view reads palette indices from one atlas and colours from one palette picture */
#define VK3D_ATLAS_W   4096
#define VK3D_ATLAS_H   2048
#define VK3D_PALETTE_W 256
#define VK3D_PALETTE_H 128

typedef struct {
    float    x, y, z;    /* relative to the camera: right, up, forward */
    float    u, v;       /* texels: column, row */
    uint16_t rect[4];    /* place of the picture in the atlas: x, y, picture width, picture height */
    uint32_t flags;      /* see shaders/world3d.frag */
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
    float push[5][4];          /* proj, rot, sky, sky_rect, sky_fill: see shaders/world3d.vert */
    const VkVert3D *verts;     /* triangles, in the order they are painted */
    uint32_t        vert_count;
    const uint8_t  *atlas;     /* VK3D_ATLAS_W x VK3D_ATLAS_H palette indices */
    int             dirty_y0, dirty_y1; /* atlas rows changed since the last scene; y0 >= y1 = none */
    const uint32_t *palette;   /* VK3D_PALETTE_W x VK3D_PALETTE_H, BGRA, premultiplied alpha */
} VkScene3D;

/* The game's windows over the 3D view: ARGB with straight alpha, w x h, at x0..x1, y0..y1 of the output */
typedef struct {
    const uint32_t *argb;
    int   w, h;
    float x0, y0, x1, y1;
    int   filter;              /* 0 = nearest, 1 = linear, 2 = sharp */
} VkWindowLayer;

bool vk_renderer_init(SDL_Window *win);
void vk_renderer_shutdown(void);
void vk_renderer_get_drawable_size(int *w, int *h);

/* Present 2D framebuffer (with CRT / xBR HD / Sharp / Bloom / Zoom) */
void vk_renderer_present_2d(const uint32_t *argb, int tex_w, int tex_h,
                            int dst_x, int dst_y, int dst_w, int dst_h,
                            int filter_mode, const VkPresentParams *p);

/* Render native-resolution 3D world + transparent HUD/portrait overlay in one Vulkan pass.
   windows may be NULL. */
void vk_renderer_present_3d(const VkScene3D *scene,
                            const uint32_t *hud_argb, int hud_w, int hud_h,
                            const VkWindowLayer *windows, const VkPresentParams *p);

/* Render only the 3D world into memory (BGRA bytes, w x h pixels), for comparisons */
bool vk_renderer_render_3d_offscreen(const VkScene3D *scene, int w, int h, uint32_t *out);
