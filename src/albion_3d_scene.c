#include "albion_addrs.h"
#include "albion_3d_scene.h"
#include <SDL2/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define ATLAS_W 2048
#define ATLAS_H 2048

typedef struct {
    float u0, v0, u1, v1;
    int   w, h;
    bool  valid;
} AtlasRect;

static uint32_t  *g_atlas_buf = NULL;
static int        g_pack_x = 1, g_pack_y = 1, g_pack_row_h = 0;

static AtlasRect  g_floor_uv[256];
static AtlasRect  g_wall_uv[256];
static AtlasRect  g_obj_uv[256];
static AtlasRect  g_sky_uv;

static VkVert3D  *g_sky_verts = NULL;
static uint32_t   g_sky_cap = 0, g_sky_cnt = 0;

static VkVert3D  *g_world_verts = NULL;
static uint32_t   g_world_cap = 0, g_world_cnt = 0;

static uint16_t   g_cached_map_nr = 0xFFFFu;
static uint32_t   g_cached_pal_hash = 0;
static uint32_t   g_cached_anim_tick = 0xFFFFFFFFu;
static float      g_sky_horizon_r = 0.55f, g_sky_horizon_g = 0.58f, g_sky_horizon_b = 0.52f;

static uint32_t handle_to_ptr(CPU *c, uint32_t handle) {
    if (handle == 0u || handle + 17u >= c->mem_size) return 0u;
    uint32_t entry = mem_r32(c, handle + 13u);
    if (entry == 0u || entry + 4u >= c->mem_size) return 0u;
    uint32_t ptr = mem_r32(c, entry);
    if (ptr == 0u || ptr >= c->mem_size) return 0u;
    return ptr;
}

static void atlas_reset(void) {
    if (!g_atlas_buf) {
        g_atlas_buf = (uint32_t *)calloc((size_t)ATLAS_W * ATLAS_H, sizeof(uint32_t));
    } else {
        memset(g_atlas_buf, 0, (size_t)ATLAS_W * ATLAS_H * sizeof(uint32_t));
    }
    g_pack_x = 1; g_pack_y = 1; g_pack_row_h = 0;
    memset(g_floor_uv, 0, sizeof(g_floor_uv));
    memset(g_wall_uv,  0, sizeof(g_wall_uv));
    memset(g_obj_uv,   0, sizeof(g_obj_uv));
    memset(&g_sky_uv,  0, sizeof(g_sky_uv));
}

/* Allocate a (w x h) slot with 1px clamped border on all sides to prevent atlas bleeding */
static bool atlas_alloc(int w, int h, int *out_x, int *out_y) {
    if (w <= 0 || h <= 0 || w > 1024 || h > 512) return false;
    int pw = w + 2, ph = h + 2;
    if (g_pack_x + pw >= ATLAS_W) {
        g_pack_x = 1;
        g_pack_y += g_pack_row_h + 1;
        g_pack_row_h = 0;
    }
    if (g_pack_y + ph >= ATLAS_H) return false;
    *out_x = g_pack_x + 1;
    *out_y = g_pack_y + 1;
    g_pack_x += pw + 1;
    if (ph > g_pack_row_h) g_pack_row_h = ph;
    return true;
}

static void atlas_clamp_border(int ax, int ay, int w, int h) {
    for (int x = 0; x < w; x++) {
        g_atlas_buf[(ay - 1) * ATLAS_W + (ax + x)] = g_atlas_buf[ay * ATLAS_W + (ax + x)];
        g_atlas_buf[(ay + h) * ATLAS_W + (ax + x)] = g_atlas_buf[(ay + h - 1) * ATLAS_W + (ax + x)];
    }
    for (int y = -1; y <= h; y++) {
        g_atlas_buf[(ay + y) * ATLAS_W + (ax - 1)] = g_atlas_buf[(ay + y) * ATLAS_W + ax];
        g_atlas_buf[(ay + y) * ATLAS_W + (ax + w)] = g_atlas_buf[(ay + y) * ATLAS_W + (ax + w - 1)];
    }
}

static AtlasRect atlas_blit_indexed(CPU *c, const uint32_t *pal, uint32_t ptr,
                                    int w, int h, int stride, bool col_major, bool transparent_zero) {
    AtlasRect r;
    memset(&r, 0, sizeof(r));
    if (ptr == 0u || w <= 0 || h <= 0) return r;
    int ax = 0, ay = 0;
    if (!atlas_alloc(w, h, &ax, &ay)) return r;

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t addr = col_major ? (ptr + (uint32_t)(x * stride + y))
                                      : (ptr + (uint32_t)(y * stride + x));
            uint8_t idx = (addr < c->mem_size) ? mem_r8(c, addr) : 0u;
            uint32_t col = pal[idx];
            if (transparent_zero && idx == 0u) col = 0x00000000u;
            g_atlas_buf[(ay + y) * ATLAS_W + (ax + x)] = col;
        }
    }
    atlas_clamp_border(ax, ay, w, h);
    r.u0 = ((float)ax + 0.5f) / (float)ATLAS_W;
    r.v0 = ((float)ay + 0.5f) / (float)ATLAS_H;
    r.u1 = ((float)(ax + w) - 0.5f) / (float)ATLAS_W;
    r.v1 = ((float)(ay + h) - 0.5f) / (float)ATLAS_H;
    r.w = w; r.h = h; r.valid = true;
    return r;
}

static void push_vert(VkVert3D **buf, uint32_t *cnt, uint32_t *cap,
                      float x, float y, float z, float u, float v, float shade) {
    if (*cnt >= *cap) {
        uint32_t ncap = (*cap == 0) ? 16384u : (*cap * 2u);
        *buf = (VkVert3D *)realloc(*buf, (size_t)ncap * sizeof(VkVert3D));
        *cap = ncap;
    }
    VkVert3D *vt = &(*buf)[(*cnt)++];
    vt->x = x; vt->y = y; vt->z = z;
    vt->u = u; vt->v = v; vt->shade = shade;
}

static void push_quad(VkVert3D **buf, uint32_t *cnt, uint32_t *cap,
                      float x0, float y0, float z0, float u0, float v0,
                      float x1, float y1, float z1, float u1, float v1,
                      float x2, float y2, float z2, float u2, float v2,
                      float x3, float y3, float z3, float u3, float v3,
                      float shade) {
    push_vert(buf, cnt, cap, x0, y0, z0, u0, v0, shade);
    push_vert(buf, cnt, cap, x1, y1, z1, u1, v1, shade);
    push_vert(buf, cnt, cap, x2, y2, z2, u2, v2, shade);
    push_vert(buf, cnt, cap, x0, y0, z0, u0, v0, shade);
    push_vert(buf, cnt, cap, x2, y2, z2, u2, v2, shade);
    push_vert(buf, cnt, cap, x3, y3, z3, u3, v3, shade);
}

static void mat4_mul(float out[16], const float a[16], const float b[16]) {
    float r[16];
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            r[col * 4 + row] = a[0 * 4 + row] * b[col * 4 + 0] +
                               a[1 * 4 + row] * b[col * 4 + 1] +
                               a[2 * 4 + row] * b[col * 4 + 2] +
                               a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    memcpy(out, r, sizeof(r));
}

/* Vulkan perspective projection (Y flipped for Vulkan NDC, depth [0..1]) */
static void mat4_perspective_vk(float m[16], float fovy_rad, float aspect, float znear, float zfar) {
    memset(m, 0, 16 * sizeof(float));
    float f = 1.0f / tanf(fovy_rad * 0.5f);
    m[0]  = f / aspect;
    m[5]  = -f; /* Vulkan clip space Y points down */
    m[10] = zfar / (znear - zfar);
    m[11] = -1.0f;
    m[14] = (znear * zfar) / (znear - zfar);
}

static void mat4_lookat(float m[16], float ex, float ey, float ez,
                        float fx, float fy, float fz) {
    /* Right = normalize(cross(forward, up=(0,1,0))) */
    float rx = -fz, ry = 0.0f, rz = fx;
    float rl = sqrtf(rx * rx + rz * rz);
    if (rl < 1e-6f) { rx = 1.0f; rz = 0.0f; } else { rx /= rl; rz /= rl; }
    /* Up = cross(right, forward) */
    float ux = ry * fz - rz * fy;
    float uy = rz * fx - rx * fz;
    float uz = rx * fy - ry * fx;

    memset(m, 0, 16 * sizeof(float));
    m[0] = rx;  m[4] = ry;  m[8]  = rz;  m[12] = -(rx * ex + ry * ey + rz * ez);
    m[1] = ux;  m[5] = uy;  m[9]  = uz;  m[13] = -(ux * ex + uy * ey + uz * ez);
    m[2] = -fx; m[6] = -fy; m[10] = -fz; m[14] =  (fx * ex + fy * ey + fz * ez);
    m[15] = 1.0f;
}

static void rebuild_atlas(CPU *c, const uint32_t *world_pal, const uint32_t *sky_pal, uint32_t anim_tick) {
    atlas_reset();

    /* 1. Floors & Ceilings (64x64 packed into 256-wide buffers, descriptors at 0x3501D4 + i*80 + frame*10) */
    uint32_t floors_ptr = mem_r32(c, G_FLOORS_PTR);
    uint16_t nr_floors  = mem_r16(c, G_FLOOR_COUNT);
    if (nr_floors > 250u) nr_floors = 250u;
    for (uint16_t i = 0; i < nr_floors; i++) {
        uint8_t nframes = 1u;
        if (floors_ptr != 0u && floors_ptr + (uint32_t)i * 10u + 5u < c->mem_size) {
            nframes = mem_r8(c, floors_ptr + (uint32_t)i * 10u + 4u);
            if (nframes == 0u || nframes > 8u) nframes = 1u;
        }
        uint32_t frame = (nframes > 1u) ? (anim_tick % nframes) : 0u;
        uint32_t desc  = G_FLOOR_TEXTURES + (uint32_t)i * 80u + frame * 10u;
        uint16_t off_x = mem_r16(c, desc + 0u);
        uint32_t fhnd  = mem_r32(c, desc + 6u);
        uint32_t base  = handle_to_ptr(c, fhnd);
        if (base == 0u && frame != 0u) {
            desc  = G_FLOOR_TEXTURES + (uint32_t)i * 80u;
            off_x = mem_r16(c, desc + 0u);
            fhnd  = mem_r32(c, desc + 6u);
            base  = handle_to_ptr(c, fhnd);
        }
        if (base != 0u) {
            uint32_t aligned = (base + 0x100u) & ~0xFFu;
            /* Pixel (x,y) is stored at aligned + off_x + (63 - y) + x * 256 */
            int ax = 0, ay = 0;
            if (atlas_alloc(64, 64, &ax, &ay)) {
                for (int y = 0; y < 64; y++) {
                    for (int x = 0; x < 64; x++) {
                        uint32_t addr = aligned + (uint32_t)off_x + (uint32_t)(63 - y) + (uint32_t)(x * 256);
                        uint8_t idx = (addr < c->mem_size) ? mem_r8(c, addr) : 0u;
                        g_atlas_buf[(ay + y) * ATLAS_W + (ax + x)] = world_pal[idx];
                    }
                }
                atlas_clamp_border(ax, ay, 64, 64);
                g_floor_uv[i + 1].u0 = ((float)ax + 0.5f) / (float)ATLAS_W;
                g_floor_uv[i + 1].v0 = ((float)ay + 0.5f) / (float)ATLAS_H;
                g_floor_uv[i + 1].u1 = ((float)(ax + 64) - 0.5f) / (float)ATLAS_W;
                g_floor_uv[i + 1].v1 = ((float)(ay + 64) - 0.5f) / (float)ATLAS_H;
                g_floor_uv[i + 1].w = 64; g_floor_uv[i + 1].h = 64; g_floor_uv[i + 1].valid = true;
            }
        }
    }

    /* 2. Walls (permanent offset table: LAB_data + mem_r32(0x3500E4 + i*4), descriptors at 0x34A8EC + i*36 + frame*4) */
    uint32_t lab_ptr  = handle_to_ptr(c, mem_r32(c, G_LABDATA_HANDLE));
    uint16_t nr_walls = mem_r16(c, G_WALL_COUNT);
    if (nr_walls > 250u) nr_walls = 250u;
    if (lab_ptr != 0u && lab_ptr < c->mem_size) {
        for (uint16_t i = 0; i < nr_walls; i++) {
            uint32_t wptr = lab_ptr + mem_r32(c, G_WALL_OFFSETS + (uint32_t)i * 4u);
            if (wptr == 0u || wptr + 16u >= c->mem_size) continue;
            uint16_t ww = mem_r16(c, wptr + 10u);
            uint16_t wh = mem_r16(c, wptr + 12u);
            if (ww == 0u || wh == 0u || ww > 256u || wh > 256u) continue;
            uint8_t state = mem_r8(c, G_WALL_STATE + (uint32_t)(i + 1));
            uint8_t nframes = mem_r8(c, wptr + 6u);
            if (nframes == 0u || nframes > 8u) nframes = 1u;
            uint32_t frame = (state == 2u || state >= 4u) ? 8u : ((nframes > 1u) ? (anim_tick % nframes) : 0u);
            uint32_t tdesc = mem_r32(c, G_WALL_TEXTURES + (uint32_t)i * 36u + frame * 4u);
            if (tdesc == 0u) tdesc = mem_r32(c, G_WALL_TEXTURES + (uint32_t)i * 36u);
            if (tdesc == 0u || tdesc + 10u >= c->mem_size) continue;
            uint16_t toff = mem_r16(c, tdesc);
            uint32_t thnd = mem_r32(c, tdesc + 6u);
            uint32_t base = handle_to_ptr(c, thnd);
            if (base == 0u) continue;
            uint32_t tptr = base + toff;
            g_wall_uv[i + 1] = atlas_blit_indexed(c, world_pal, tptr, (int)ww, (int)wh, 256, true, true);
        }
    }

    /* 3. 3D Objects (Objects_ptr at 0x34A4AA, 16 bytes each; 0-based descriptor ptr table at 0x34EBF4 + i*32 + frame*4!) */
    uint32_t objs_ptr = mem_r32(c, G_OBJECTS_PTR);
    uint16_t nr_objs  = mem_r16(c, G_OBJECT_COUNT);
    if (nr_objs > 250u) nr_objs = 250u;
    if (objs_ptr != 0u && objs_ptr < c->mem_size) {
        for (uint16_t i = 0; i < nr_objs; i++) {
            uint32_t optr = objs_ptr + (uint32_t)i * 16u;
            uint8_t  nframes = mem_r8(c, optr + 6u);
            if (nframes == 0u || nframes > 8u) nframes = 1u;
            uint32_t frame = (nframes > 1u) ? (anim_tick % nframes) : 0u;
            uint32_t tdesc = mem_r32(c, G_OBJECT_TEXTURES + (uint32_t)i * 32u + frame * 4u);
            if (tdesc == 0u) tdesc = mem_r32(c, G_OBJECT_TEXTURES + (uint32_t)i * 32u);
            if (tdesc == 0u || tdesc + 10u >= c->mem_size) continue;
            uint16_t toff = mem_r16(c, tdesc + 0u);
            uint16_t th   = mem_r16(c, tdesc + 2u);
            uint16_t tw   = mem_r16(c, tdesc + 4u);
            uint32_t thnd = mem_r32(c, tdesc + 6u);
            if (tw == 0u || th == 0u || tw > 256u || th > 256u) continue;
            uint32_t base = handle_to_ptr(c, thnd);
            if (base != 0u) {
                g_obj_uv[i + 1] = atlas_blit_indexed(c, world_pal, base + toff, (int)tw, (int)th, 256, true, true);
            }
        }
    }

    /* 4. Sky Background Panorama (0x34A4D2, width 0x34A4D6, height 0x34A4D8) */
    uint32_t bg_ptr = mem_r32(c, G_SKY_PTR);
    uint16_t bg_w   = mem_r16(c, G_SKY_WIDTH);
    uint16_t bg_h   = mem_r16(c, G_SKY_HEIGHT);
    if (bg_ptr != 0u && bg_w > 0u && bg_h > 0u && bg_w <= 1024u && bg_h <= 512u) {
        g_sky_uv = atlas_blit_indexed(c, sky_pal, bg_ptr, (int)bg_w, (int)bg_h, (int)bg_w, false, false);
        /* Sample average lower-horizon color of sky panorama so atmospheric fog blends seamlessly */
        double sr = 0.0, sg = 0.0, sb = 0.0;
        int scnt = 0;
        int hy = (bg_h > 8) ? (bg_h - 6) : (bg_h / 2);
        for (int x = 0; x < (int)bg_w; x += 4) {
            uint32_t addr = bg_ptr + (uint32_t)(hy * bg_w + x);
            uint8_t idx = (addr < c->mem_size) ? mem_r8(c, addr) : 0u;
            uint32_t col = sky_pal[idx];
            sr += (double)((col >> 16) & 0xFFu);
            sg += (double)((col >>  8) & 0xFFu);
            sb += (double)( col        & 0xFFu);
            scnt++;
        }
        if (scnt > 0) {
            g_sky_horizon_r = (float)(sr / (scnt * 255.0));
            g_sky_horizon_g = (float)(sg / (scnt * 255.0));
            g_sky_horizon_b = (float)(sb / (scnt * 255.0));
        }
    }

    vk_renderer_upload_atlas(g_atlas_buf, ATLAS_W, ATLAS_H);
}

bool albion_3d_build_scene(CPU *c, const uint32_t *palette,
                           float pitch_rad, float aspect, bool filter_linear,
                           VkScene3D *out_scene) {
    memset(out_scene, 0, sizeof(*out_scene));
    if (!c || !palette) return false;

    uint16_t map_nr = mem_r16(c, G_MAP_NR);
    uint32_t map_hdr = handle_to_ptr(c, mem_r32(c, G_MAP_HANDLE));
    if (map_hdr == 0u || map_hdr + 8u >= c->mem_size) return false;
    uint16_t map_w  = mem_r8(c, map_hdr + 4u);
    uint16_t map_h  = mem_r8(c, map_hdr + 5u);
    uint16_t sq_sz  = mem_r16(c, G_SQUARE3D_SIZE);
    uint16_t wall_h_raw = mem_r16(c, G_WALL3D_HEIGHT);
    uint16_t cam_h_raw  = mem_r16(c, G_CAM3D_HEIGHT);
    uint32_t tiles_ptr  = mem_r32(c, G_MAP3D_TILES_PTR);

    if (map_w == 0u || map_h == 0u || sq_sz == 0u || tiles_ptr == 0u || tiles_ptr >= c->mem_size) {
        return false;
    }

    /* Build effective 3D world palette through Albion's live 3D Shade Table (handle at 0x3511B4).
       Albion animates 3D water, fountains, and lava by cycling entries inside this shade table! */
    uint32_t world_pal[256];
    uint32_t shade_base = handle_to_ptr(c, mem_r32(c, G_SHADE_TABLE_HANDLE));
    uint32_t shade_tbl  = (shade_base != 0u) ? ((shade_base + 0x100u) & ~0xFFu) : 0u;
    uint32_t shade_row  = shade_tbl;
    if (shade_tbl != 0u && shade_tbl + 63u * 256u < c->mem_size) {
        int id0 = 0, id62 = 0;
        for (int i = 1; i < 64; i++) {
            if (mem_r8(c, shade_tbl + (uint32_t)i) == (uint8_t)i) id0++;
            if (mem_r8(c, shade_tbl + 62u * 256u + (uint32_t)i) == (uint8_t)i) id62++;
        }
        if (id62 > id0) shade_row = shade_tbl + 62u * 256u;
    }
    uint32_t phash = 2166136261u;
    for (int i = 0; i < 256; i++) {
        uint8_t mapped = (shade_row != 0u && shade_row + (uint32_t)i < c->mem_size)
                         ? mem_r8(c, shade_row + (uint32_t)i) : (uint8_t)i;
        world_pal[i] = palette[mapped];
        phash = (phash ^ world_pal[i] ^ palette[i]) * 16777619u;
    }
    uint32_t anim_tick = SDL_GetTicks() / 160u;
    if (map_nr != g_cached_map_nr || phash != g_cached_pal_hash || anim_tick != g_cached_anim_tick) {
        bool new_map = (map_nr != g_cached_map_nr);
        g_cached_map_nr = map_nr;
        g_cached_pal_hash = phash;
        g_cached_anim_tick = anim_tick;
        rebuild_atlas(c, world_pal, palette, anim_tick);
        if (new_map) {
            int nf = 0, nw = 0, no = 0;
            for (int i = 1; i < 256; i++) {
                if (g_floor_uv[i].valid) nf++;
                if (g_wall_uv[i].valid)  nw++;
                if (g_obj_uv[i].valid)   no++;
            }
            fprintf(stderr, "[3D-VK] Map %u (%ux%u, sq=%u, wh=%u): floors=%d walls=%d objs=%d sky=%d shade_row=%u\n",
                    map_nr, map_w, map_h, sq_sz, wall_h_raw, nf, nw, no, g_sky_uv.valid ? 1 : 0,
                    (shade_tbl != 0u) ? ((shade_row - shade_tbl) / 256u) : 0u);
        }
    }

    float inv_sq = 1.0f / (float)sq_sz;
    float wall_h = (wall_h_raw > 0u) ? ((float)wall_h_raw * inv_sq) : 0.72f;
    float cam_x  = (float)(mem_r32(c, G_CAM3D_X) >> 16) * inv_sq;
    float cam_y  = (cam_h_raw > 0u) ? ((float)cam_h_raw * inv_sq) : 0.34f;
    float y3dm   = (float)mem_r32(c, G_CAM3D_Y) * inv_sq;
    float cam_z  = (float)map_h - y3dm;

    uint32_t ang_raw = (mem_r32(c, G_CAM3D_ANGLE) >> 16) & 0x3FFFu;
    float yaw = (float)ang_raw * (2.0f * (float)M_PI / 16384.0f);

    float cp = cosf(pitch_rad), sp = sinf(pitch_rad);
    float fx = -sinf(yaw) * cp;
    float fy =  sp;
    float fz = -cosf(yaw) * cp;

    /* Camera horizontal right vector for upright billboards */
    float rx = cosf(yaw);
    float rz = -sinf(yaw);

    float proj[16], view[16], sky_view[16];
    /* 48 deg vertical FOV (~78 deg horizontal at 16:9) matches original Albion vertical proportions without edge fisheye */
    mat4_perspective_vk(proj, 48.0f * (float)M_PI / 180.0f, aspect > 0.1f ? aspect : 1.777f, 0.04f, 64.0f);
    mat4_lookat(view, cam_x, cam_y, cam_z, fx, fy, fz);
    mat4_lookat(sky_view, 0.0f, 0.0f, 0.0f, fx, fy, fz);
    mat4_mul(out_scene->mvp, proj, view);
    mat4_mul(out_scene->sky_mvp, proj, sky_view);

    /* Atmospheric horizon fog matched to the actual sky panorama (no harsh whiteout!) */
    if (g_sky_uv.valid) {
        out_scene->fog_r = g_sky_horizon_r;
        out_scene->fog_g = g_sky_horizon_g;
        out_scene->fog_b = g_sky_horizon_b;
    } else {
        out_scene->fog_r = 0.05f;
        out_scene->fog_g = 0.05f;
        out_scene->fog_b = 0.07f;
    }
    out_scene->fog_dist = 30.0f;
    out_scene->cam_x = cam_x; out_scene->cam_y = cam_y; out_scene->cam_z = cam_z;
    out_scene->filter_linear = filter_linear;

    /* ---- Build Sky Cylinder (always surrounds camera, supports full +-85 deg look up/down) ---- */
    g_sky_cnt = 0;
    if (g_sky_uv.valid) {
        const int segs = 32;
        const float R = 30.0f;
        const float y_bot = -0.35f;
        const float y_top = 24.0f;
        const float repeats = 4.0f;
        float du = (g_sky_uv.u1 - g_sky_uv.u0);
        /* Repeat sky panorama 4x around 360 deg (~90 deg/tile) so mountains & clouds keep 1:1 aspect ratio */
        for (int s = 0; s < segs; s++) {
            float a0 = (float)s * (2.0f * (float)M_PI / (float)segs);
            float a1 = (float)(s + 1) * (2.0f * (float)M_PI / (float)segs);
            float x0 = -sinf(a0) * R, z0 = -cosf(a0) * R;
            float x1 = -sinf(a1) * R, z1 = -cosf(a1) * R;
            float t0 = fmodf((float)s * repeats / (float)segs, 1.0f);
            float t1 = t0 + repeats / (float)segs;
            if (t1 > 1.0f) t1 = 1.0f;
            float u0 = g_sky_uv.u0 + t0 * du;
            float u1 = g_sky_uv.u0 + t1 * du;
            push_quad(&g_sky_verts, &g_sky_cnt, &g_sky_cap,
                      x0, y_top, z0, u0, g_sky_uv.v0,
                      x1, y_top, z1, u1, g_sky_uv.v0,
                      x1, y_bot, z1, u1, g_sky_uv.v1,
                      x0, y_bot, z0, u0, g_sky_uv.v1, 1.0f);
            /* Lower horizon skirt so looking down past map edge blends cleanly */
            push_quad(&g_sky_verts, &g_sky_cnt, &g_sky_cap,
                      x0, y_bot, z0, u0, g_sky_uv.v1,
                      x1, y_bot, z1, u1, g_sky_uv.v1,
                      x1, -12.0f, z1, u1, g_sky_uv.v1,
                      x0, -12.0f, z0, u0, g_sky_uv.v1, 1.0f);
            /* Zenith cap so looking straight up (+85 deg) shows top sky color seamlessly */
            push_vert(&g_sky_verts, &g_sky_cnt, &g_sky_cap, 0.0f, y_top + 6.0f, 0.0f, g_sky_uv.u0, g_sky_uv.v0, 1.0f);
            push_vert(&g_sky_verts, &g_sky_cnt, &g_sky_cap, x0,   y_top,        z0,   u0,          g_sky_uv.v0, 1.0f);
            push_vert(&g_sky_verts, &g_sky_cnt, &g_sky_cap, x1,   y_top,        z1,   u1,          g_sky_uv.v0, 1.0f);
        }
    }

    /* ---- Build 3D World Geometry around camera (radius = 28 tiles for blazing speed) ---- */
    g_world_cnt = 0;
    int cx = (int)cam_x, cz = (int)cam_z;
    int x_min = cx - 28; if (x_min < 0) x_min = 0;
    int x_max = cx + 28; if (x_max >= (int)map_w) x_max = (int)map_w - 1;
    int z_min = cz - 28; if (z_min < 0) z_min = 0;
    int z_max = cz + 28; if (z_max >= (int)map_h) z_max = (int)map_h - 1;

    uint32_t grp_ptr  = mem_r32(c, G_OBJECT_GROUPS_PTR);
    uint16_t nr_grps  = mem_r16(c, G_OBJECT_GROUP_COUNT);
    uint32_t objs_ptr = mem_r32(c, G_OBJECTS_PTR);
    uint16_t nr_objs  = mem_r16(c, G_OBJECT_COUNT);

    for (int ty = z_min; ty <= z_max; ty++) {
        for (int tx = x_min; tx <= x_max; tx++) {
            uint32_t off = (uint32_t)(ty * map_w + tx) * 3u;
            if (tiles_ptr + off + 3u >= c->mem_size) continue;
            uint8_t b0 = mem_r8(c, tiles_ptr + off + 0u); /* wall (>=101) or obj_group (1..99) */
            uint8_t fl = mem_r8(c, tiles_ptr + off + 1u); /* floor (1-based) */
            uint8_t cl = mem_r8(c, tiles_ptr + off + 2u); /* ceiling (1-based) */

            float x0 = (float)tx, x1 = (float)(tx + 1);
            float z0 = (float)ty, z1 = (float)(ty + 1);

            /* Floor quad */
            if (fl > 0u && fl < 256u && g_floor_uv[fl].valid) {
                AtlasRect uv = g_floor_uv[fl];
                push_quad(&g_world_verts, &g_world_cnt, &g_world_cap,
                          x0, 0.0f, z0, uv.u0, uv.v0,
                          x1, 0.0f, z0, uv.u1, uv.v0,
                          x1, 0.0f, z1, uv.u1, uv.v1,
                          x0, 0.0f, z1, uv.u0, uv.v1, 1.0f);
            }
            /* Ceiling quad */
            if (cl > 0u && cl < 256u && g_floor_uv[cl].valid) {
                AtlasRect uv = g_floor_uv[cl];
                push_quad(&g_world_verts, &g_world_cnt, &g_world_cap,
                          x0, wall_h, z1, uv.u0, uv.v0,
                          x1, wall_h, z1, uv.u1, uv.v0,
                          x1, wall_h, z0, uv.u1, uv.v1,
                          x0, wall_h, z0, uv.u0, uv.v1, 0.88f);
            }
            /* Wall block (b0 >= 101 => 1-based wall index = b0 - 100) */
            if (b0 >= 101u) {
                uint8_t wi = (uint8_t)(b0 - 100u);
                if (g_wall_uv[wi].valid) {
                    AtlasRect uv = g_wall_uv[wi];
                    /* Only emit faces adjacent to non-wall tiles for huge speedup & zero Z-fighting */
                    bool n_wall = (ty > 0)        && (mem_r8(c, tiles_ptr + ((ty - 1) * map_w + tx) * 3u) >= 101u);
                    bool s_wall = (ty + 1 < map_h)&& (mem_r8(c, tiles_ptr + ((ty + 1) * map_w + tx) * 3u) >= 101u);
                    bool w_wall = (tx > 0)        && (mem_r8(c, tiles_ptr + (ty * map_w + (tx - 1)) * 3u) >= 101u);
                    bool e_wall = (tx + 1 < map_w)&& (mem_r8(c, tiles_ptr + (ty * map_w + (tx + 1)) * 3u) >= 101u);
                    if (!n_wall) {
                        push_quad(&g_world_verts, &g_world_cnt, &g_world_cap,
                                  x1, wall_h, z0, uv.u0, uv.v0,
                                  x0, wall_h, z0, uv.u1, uv.v0,
                                  x0, 0.0f,   z0, uv.u1, uv.v1,
                                  x1, 0.0f,   z0, uv.u0, uv.v1, 1.00f);
                    }
                    if (!s_wall) {
                        push_quad(&g_world_verts, &g_world_cnt, &g_world_cap,
                                  x0, wall_h, z1, uv.u0, uv.v0,
                                  x1, wall_h, z1, uv.u1, uv.v0,
                                  x1, 0.0f,   z1, uv.u1, uv.v1,
                                  x0, 0.0f,   z1, uv.u0, uv.v1, 0.94f);
                    }
                    if (!w_wall) {
                        push_quad(&g_world_verts, &g_world_cnt, &g_world_cap,
                                  x0, wall_h, z0, uv.u0, uv.v0,
                                  x0, wall_h, z1, uv.u1, uv.v0,
                                  x0, 0.0f,   z1, uv.u1, uv.v1,
                                  x0, 0.0f,   z0, uv.u0, uv.v1, 0.84f);
                    }
                    if (!e_wall) {
                        push_quad(&g_world_verts, &g_world_cnt, &g_world_cap,
                                  x1, wall_h, z1, uv.u0, uv.v0,
                                  x1, wall_h, z0, uv.u1, uv.v0,
                                  x1, 0.0f,   z0, uv.u1, uv.v1,
                                  x1, 0.0f,   z1, uv.u0, uv.v1, 0.86f);
                    }
                }
            } else if (b0 >= 1u && b0 <= nr_grps && grp_ptr != 0u && objs_ptr != 0u) {
                /* 3D Object Group (66 bytes: 2 bytes automap + 8 sub-objects * 8 bytes each) */
                uint32_t gaddr = grp_ptr + (uint32_t)(b0 - 1u) * 66u + 2u;
                for (int k = 0; k < 8; k++) {
                    if (gaddr + (uint32_t)k * 8u + 8u >= c->mem_size) break;
                    int16_t  ox = (int16_t)mem_r16(c, gaddr + (uint32_t)k * 8u + 0u);
                    int16_t  oz = (int16_t)mem_r16(c, gaddr + (uint32_t)k * 8u + 2u);
                    int16_t  oy = (int16_t)mem_r16(c, gaddr + (uint32_t)k * 8u + 4u);
                    uint16_t on = mem_r16(c, gaddr + (uint32_t)k * 8u + 6u);
                    if (on == 0u || on > nr_objs || on >= 256u || !g_obj_uv[on].valid) continue;
                    uint32_t optr = objs_ptr + (uint32_t)(on - 1u) * 16u;
                    uint8_t obj_flags = mem_r8(c, optr + 0u);
                    float ww = (float)mem_r16(c, optr + 12u) * inv_sq;
                    float wh = (float)mem_r16(c, optr + 14u) * inv_sq;
                    if (ww < 0.02f || wh < 0.02f) continue;

                    float wx = x0 + (float)ox * inv_sq;
                    float wz = z1 - (float)oz * inv_sq;
                    float wy = (float)oy * inv_sq;
                    float hw = ww * 0.5f;
                    AtlasRect uv = g_obj_uv[on];
                    if (obj_flags & 0x04u) {
                        /* OBJECT_DISTORT_HORIZ: flat horizontal quad (lamppost canopies, rugs, grates, puddles, table tops).
                           Align elevated canopies with camera yaw so round discs stay centered without diagonal corner skew;
                           keep floor/ground decals axis-aligned with room tiles. */
                        float hd = wh * 0.5f;
                        float hy = wy;
                        if (fabsf(hy) < 0.005f) hy += 0.004f;
                        else if (fabsf(hy - wall_h) < 0.005f) hy -= 0.004f;
                        if (hy > 0.12f) {
                            float fx_h = -sinf(yaw), fz_h = -cosf(yaw);
                            push_quad(&g_world_verts, &g_world_cnt, &g_world_cap,
                                      wx - rx * hw + fx_h * hd, hy, wz - rz * hw + fz_h * hd, uv.u0, uv.v0,
                                      wx + rx * hw + fx_h * hd, hy, wz + rz * hw + fz_h * hd, uv.u1, uv.v0,
                                      wx + rx * hw - fx_h * hd, hy, wz + rz * hw - fz_h * hd, uv.u1, uv.v1,
                                      wx - rx * hw - fx_h * hd, hy, wz - rz * hw - fz_h * hd, uv.u0, uv.v1, 1.0f);
                        } else {
                            push_quad(&g_world_verts, &g_world_cnt, &g_world_cap,
                                      wx - hw, hy, wz - hd, uv.u0, uv.v0,
                                      wx + hw, hy, wz - hd, uv.u1, uv.v0,
                                      wx + hw, hy, wz + hd, uv.u1, uv.v1,
                                      wx - hw, hy, wz + hd, uv.u0, uv.v1, 1.0f);
                        }
                    } else {
                        /* Upright camera-facing billboard */
                        push_quad(&g_world_verts, &g_world_cnt, &g_world_cap,
                                  wx - rx * hw, wy + wh, wz - rz * hw, uv.u0, uv.v0,
                                  wx + rx * hw, wy + wh, wz + rz * hw, uv.u1, uv.v0,
                                  wx + rx * hw, wy,      wz + rz * hw, uv.u1, uv.v1,
                                  wx - rx * hw, wy,      wz - rz * hw, uv.u0, uv.v1, 1.0f);
                    }
                }
            }
        }
    }

    /* ---- Dynamic 3D NPCs (0x34A4B2, count at 0x34A4B6) ---- */
    uint32_t npc_ptr = mem_r32(c, G_NPCS3D_PTR);
    uint16_t nr_npcs = mem_r16(c, G_NPCS3D_COUNT);
    if (nr_npcs > 96u) nr_npcs = 96u;
    if (npc_ptr != 0u && grp_ptr != 0u && objs_ptr != 0u) {
        for (uint16_t i = 0; i < nr_npcs; i++) {
            uint32_t na = npc_ptr + (uint32_t)i * 12u;
            if (na + 12u >= c->mem_size) break;
            uint32_t nx_raw = mem_r32(c, na + 0u);
            uint32_t ny_raw = mem_r32(c, na + 4u);
            uint16_t grp_nr = mem_r16(c, na + 8u);
            if (grp_nr == 0u || grp_nr > nr_grps) continue;
            uint32_t gaddr = grp_ptr + (uint32_t)(grp_nr - 1u) * 66u + 2u;
            uint16_t on = mem_r16(c, gaddr + 6u);
            if (on == 0u || on > nr_objs || on >= 256u || !g_obj_uv[on].valid) continue;
            uint32_t optr = objs_ptr + (uint32_t)(on - 1u) * 16u;
            float ww = (float)mem_r16(c, optr + 12u) * inv_sq;
            float wh = (float)mem_r16(c, optr + 14u) * inv_sq;
            if (ww < 0.02f || wh < 0.02f) continue;

            float wx = (float)nx_raw * inv_sq;
            float wz = (float)map_h - (float)ny_raw * inv_sq;
            float hw = ww * 0.5f;
            AtlasRect uv = g_obj_uv[on];
            push_quad(&g_world_verts, &g_world_cnt, &g_world_cap,
                      wx - rx * hw, wh,   wz - rz * hw, uv.u0, uv.v0,
                      wx + rx * hw, wh,   wz + rz * hw, uv.u1, uv.v0,
                      wx + rx * hw, 0.0f, wz + rz * hw, uv.u1, uv.v1,
                      wx - rx * hw, 0.0f, wz - rz * hw, uv.u0, uv.v1, 1.0f);
        }
    }

    out_scene->sky_verts        = g_sky_verts;
    out_scene->sky_vert_count   = g_sky_cnt;
    out_scene->world_verts      = g_world_verts;
    out_scene->world_vert_count = g_world_cnt;
    return (g_world_cnt > 0u);
}

void albion_3d_scene_shutdown(void) {
    free(g_atlas_buf);   g_atlas_buf = NULL;
    free(g_sky_verts);   g_sky_verts = NULL; g_sky_cap = 0; g_sky_cnt = 0;
    free(g_world_verts); g_world_verts = NULL; g_world_cap = 0; g_world_cnt = 0;
    g_cached_map_nr = 0xFFFFu;
}
