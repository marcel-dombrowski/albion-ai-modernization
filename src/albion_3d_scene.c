/* The 3D maps drawn by the GPU, following the rules of the game's own renderer:
   the same things in the same places, sizes, pictures, brightness and painting order.
   Positions are in the original engine's units (twice the game's), x east, y up, z north. */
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

#define VIEW_W 360 /* The original's 3D view in pixels, each 8/9 as wide as high */
#define VIEW_H 192
#define PIXEL_ASPECT (8.0 / 9.0)

#define NEAR_LIMIT     80    /* Nothing closer than this is drawn */
#define PITCH_SHEAR    94    /* The original's range of looking up and down */
#define PITCH_MAX      220
#define WIDE_ZOOM      0.5   /* 48 degrees from top to bottom instead of 25: tan(12.6) / tan(24) */
#define ANGLE_FULL     16384.0

/* Vertex flags, see shaders/world3d.frag */
#define VF_KEYED   0x100u  /* Colour 0 is see-through */
#define VF_SOLID   0x200u  /* One colour, in bits 16-23 */
#define VF_SKY     0x400u
#define ROW_RAW    64u     /* Palette row of the unshaded colours */
#define ROW_GLASS  65u     /* First palette row for glass */

/* Flags of walls, floors and objects in the map's lab data */
#define LF_UNSHADED     0x02u /* Same brightness at any distance */
#define LF_FLAT         0x04u /* Object lies flat */
#define LF_SEE_THROUGH  0x20u
#define LF_GLASS        0x40u  /* Walls: tinted holes */
#define LF_NO_FOG       0x80u /* Not swallowed by the fog */

/* ---- Atlas ---- */

enum { TEX_WALL, TEX_FLOOR, TEX_OBJECT, TEX_SKY, TEX_KINDS };

typedef struct {
    uint16_t x, y, w, h;
    uint32_t checked;  /* Scene number in which it was last compared with the game's memory */
    bool     placed;
} AtlasPic;

static uint8_t  *g_atlas = NULL;
static AtlasPic  g_pics[TEX_KINDS][256][9];
static int       g_pack_x, g_pack_y, g_pack_row;
static int       g_dirty_y0, g_dirty_y1;
static bool      g_atlas_full;
static uint32_t  g_scene_nr;

/* ---- Scene under construction ---- */

typedef struct {
    double   key;    /* Painted from the largest to the smallest */
    uint32_t order;  /* Among equals: in this order */
    VkVert3D v[6];
} Item;

static VkVert3D *g_verts = NULL;
static uint32_t  g_vert_cnt, g_vert_cap;
static Item     *g_items = NULL;
static uint32_t  g_item_cnt, g_item_cap;
static uint32_t  g_glass_cnt; /* Palette rows for glass in use */
static uint32_t  g_palette_rows[VK3D_PALETTE_W * VK3D_PALETTE_H];

typedef struct {
    CPU     *c;
    bool     pure;
    double   cam_x, cam_y, cam_z;
    double   cos_a, sin_a;
    double   focal_y;     /* The original's, also in the wide view */
    double   near;        /* No object closer than this is drawn */
    double   turn;        /* Extra tilt beyond the original's, radians */
    double   flat_t;      /* 0 = flat objects as in the original, 1 = really flat */
    int      square, wall_h;
    int      map_w, map_h;
    uint32_t tiles, labdata, groups, floors, objects;
    int      nr_walls, nr_floors, nr_objects, nr_groups;
    int      shade_scale;
    uint32_t shade_table;
    uint32_t fog_flags;
    const uint32_t *palette;
} Build;

typedef struct { double x, y, z; } P3;

static uint32_t handle_to_ptr(CPU *c, uint32_t handle) {
    if (handle == 0u || handle + 17u >= c->mem_size) return 0u;
    uint32_t entry = mem_r32(c, handle + 13u);
    if (entry == 0u || entry + 4u >= c->mem_size) return 0u;
    uint32_t ptr = mem_r32(c, entry);
    if (ptr == 0u || ptr >= c->mem_size) return 0u;
    return ptr;
}

/* The game keeps some tables at the next multiple of 256 inside their memory block */
static uint32_t handle_to_aligned(CPU *c, uint32_t handle) {
    uint32_t p = handle_to_ptr(c, handle);
    return p ? (p + 0x100u) & ~0xFFu : 0u;
}

static void atlas_reset(void) {
    memset(g_pics, 0, sizeof(g_pics));
    g_pack_x = g_pack_y = g_pack_row = 0;
    g_atlas_full = false;
}

/* Keep a picture of the game in the atlas and up to date. stride: distance between columns
   (rows for the sky). Everything but the sky is stored on its side, just like in the game. */
static const AtlasPic *atlas_picture(CPU *c, int kind, int nr, int frame, uint32_t src, int w, int h, int stride) {
    if (nr < 0 || nr > 255 || frame < 0 || frame > 8 || w <= 0 || h <= 0 || src == 0u) return NULL;
    int lines = (kind == TEX_SKY) ? h : w, len = (kind == TEX_SKY) ? w : h;
    if (len > VK3D_ATLAS_W || lines > VK3D_ATLAS_H) return NULL;
    if ((uint64_t)src + (uint64_t)(lines - 1) * (uint64_t)stride + (uint64_t)len > c->mem_size) return NULL;

    AtlasPic *p = &g_pics[kind][nr][frame];
    if (p->placed && (p->w != w || p->h != h)) p->placed = false;
    bool fresh = !p->placed;
    if (fresh) {
        if (g_pack_x + len > VK3D_ATLAS_W) { g_pack_x = 0; g_pack_y += g_pack_row; g_pack_row = 0; }
        if (g_pack_y + lines > VK3D_ATLAS_H) { g_atlas_full = true; return NULL; }
        p->x = (uint16_t)g_pack_x; p->y = (uint16_t)g_pack_y;
        p->w = (uint16_t)w; p->h = (uint16_t)h;
        p->placed = true;
        g_pack_x += len;
        if (lines > g_pack_row) g_pack_row = lines;
    }
    if (!fresh && p->checked == g_scene_nr) return p;
    p->checked = g_scene_nr;
    for (int i = 0; i < lines; i++) {
        uint8_t *dst = g_atlas + (size_t)(p->y + i) * VK3D_ATLAS_W + p->x;
        const uint8_t *from = c->mem + src + (uint32_t)(i * stride);
        if (!fresh && memcmp(dst, from, (size_t)len) == 0) continue;
        memcpy(dst, from, (size_t)len);
        if (p->y + i < g_dirty_y0) g_dirty_y0 = p->y + i;
        if (p->y + i + 1 > g_dirty_y1) g_dirty_y1 = p->y + i + 1;
    }
    return p;
}

/* Which picture of an animated wall, floor or object shows now. The game advances the tables itself;
   phase lets copies of the same thing run out of step. */
static int anim_frame(CPU *c, uint32_t flags, int count, uint32_t phase) {
    if (count < 2 || count > 8) return 0;
    uint32_t t = ((flags & 1u) && count > 2) ? G_ANIM_PINGPONG + (uint32_t)(count - 3) * 0x30u
                                             : G_ANIM_LOOP + (uint32_t)(count - 2) * 0x30u;
    if (flags & 8u) t += (phase & 7u) * 6u;
    if (flags & 0x10u) { /* Only now and then */
        uint32_t bit = (mem_r8(c, t + 3u) + phase) & 0xFu;
        if (!((mem_r16(c, t + 4u) >> bit) & 1u)) return 0;
    }
    return mem_r16(c, t) & 7;
}

/* ---- Geometry ---- */

static P3 to_view(const Build *b, double wx, double wy, double wz) {
    double dx = wx - b->cam_x, dz = wz - b->cam_z;
    P3 p = { dx * b->cos_a + dz * b->sin_a, wy - b->cam_y, dz * b->cos_a - dx * b->sin_a };
    return p;
}

static double tile_depth(const Build *b, double wx, double wz) {
    P3 p = to_view(b, wx, 0.0, wz);
    /* Tilted views show the ground around the camera, where "ahead" means nothing */
    if (b->turn != 0.0) return p.z + (hypot(p.x, p.z) - p.z) * b->flat_t;
    return p.z;
}

/* Corners: top left, top right, bottom right, bottom left */
static void fill_quad(VkVert3D v[6], const P3 p[4], const float uv[4][2], const AtlasPic *pic, uint32_t flags) {
    static const int order[6] = { 0, 1, 2, 0, 2, 3 };
    for (int i = 0; i < 6; i++) {
        int k = order[i];
        v[i].x = (float)p[k].x; v[i].y = (float)p[k].y; v[i].z = (float)p[k].z;
        v[i].u = uv[k][0]; v[i].v = uv[k][1];
        v[i].rect[0] = pic ? pic->x : 0; v[i].rect[1] = pic ? pic->y : 0;
        v[i].rect[2] = pic ? pic->w : 1; v[i].rect[3] = pic ? pic->h : 1;
        v[i].flags = flags;
    }
}

static VkVert3D *new_background_quad(void) {
    if (g_vert_cnt + 6u > g_vert_cap) {
        uint32_t cap = g_vert_cap ? g_vert_cap * 2u : 65536u;
        VkVert3D *n = realloc(g_verts, cap * sizeof(*n));
        if (!n) return NULL;
        g_verts = n; g_vert_cap = cap;
    }
    g_vert_cnt += 6u;
    return g_verts + g_vert_cnt - 6u;
}

static VkVert3D *new_item(double key) {
    if (g_item_cnt == g_item_cap) {
        uint32_t cap = g_item_cap ? g_item_cap * 2u : 4096u;
        Item *n = realloc(g_items, cap * sizeof(*n));
        if (!n) return NULL;
        g_items = n; g_item_cap = cap;
    }
    Item *it = &g_items[g_item_cnt];
    it->key = key;
    it->order = g_item_cnt++;
    return it->v;
}

static int cmp_item(const void *pa, const void *pb) {
    const Item *a = pa, *b = pb;
    if (a->key != b->key) return a->key > b->key ? -1 : 1;
    return a->order < b->order ? -1 : 1;
}

/* Painting order when the view is tilted and shows things all around the camera: whole tiles from
   the outside in, and within a tile what: 0 = seen from behind, 1 = ceiling, 2 = object, 3 = front */
static double tilted_key(const Build *b, double wx, double wz, int what, double depth) {
    double cx = floor(wx / b->square) - floor(b->cam_x / b->square);
    double cz = floor(wz / b->square) - floor(b->cam_z / b->square);
    double near = 1.0 / (2.0 + fabs(depth)); /* 0..0.5, larger when nearer */
    return (fabs(cx) + fabs(cz)) * 4.0 + (3 - what) + 0.5 - near;
}

/* ---- Brightness ---- */

/* Row of the shade table at this distance; 64 and more = lost in the fog */
static int shade_row(const Build *b, uint32_t flags, double depth, int side_shade) {
    if (flags & LF_UNSHADED) return 0;
    int64_t i = ((int64_t)floor(depth) * b->shade_scale) >> 11;
    if (i < 0) i = 0;
    if (i > 0x3FF) i = 0x3FF;
    int row = (int8_t)(uint8_t)(mem_r8(b->c, G_SHADE_ROWS + (uint32_t)i) + side_shade);
    if (row < 0) row = 0;
    if (row >= 64 && (flags & LF_NO_FOG)) row = 63;
    return row;
}

static uint32_t shaded_flags(const Build *b, int row, uint32_t extra) {
    return row >= 64 ? b->fog_flags : ((uint32_t)row | extra);
}

static void build_palette(const Build *b) {
    CPU *c = b->c;
    for (int row = 0; row < 64; row++) {
        for (int i = 0; i < 256; i++) {
            uint8_t idx = b->shade_table ? mem_r8(c, b->shade_table + (uint32_t)(row * 256 + i)) : (uint8_t)i;
            g_palette_rows[row * 256 + i] = b->palette[idx] | 0xFF000000u;
        }
    }
    for (int i = 0; i < 256; i++) g_palette_rows[ROW_RAW * 256u + (uint32_t)i] = b->palette[i] | 0xFF000000u;
}

/* Glass: the holes in the wall's picture show what is behind it, mixed half and half with one colour */
static uint32_t glass_row(const Build *b, uint8_t tint, int row) {
    static struct { uint8_t tint; int row; } rows[VK3D_PALETTE_H - ROW_GLASS];
    uint32_t n = 0;
    while (n < g_glass_cnt && (rows[n].tint != tint || rows[n].row != row)) n++;
    if (n == VK3D_PALETTE_H - ROW_GLASS) return ROW_GLASS + n - 1u;
    if (n == g_glass_cnt) {
        g_glass_cnt++;
        rows[n].tint = tint;
        rows[n].row = row;
        uint32_t *colours = g_palette_rows + (ROW_GLASS + n) * 256u;
        memcpy(colours, g_palette_rows + row * 256, 256u * sizeof(*colours));
        colours[0] = ((b->palette[tint] >> 1) & 0x7F7F7Fu) | 0x80000000u;
    }
    return ROW_GLASS + n;
}

/* ---- Things on the map ---- */

/* gx, gz: the place of the object's group; npc: number of the character's record, or -1 for a map object */
static void add_object(const Build *b, int objnr, double gx, double gz, double wx, double wy, double wz,
                       uint32_t phase, int npc) {
    CPU *c = b->c;
    if (objnr < 1 || objnr > b->nr_objects) return;
    uint32_t rec = b->objects + (uint32_t)(objnr - 1) * 16u;
    uint32_t flags = mem_r32(c, rec);
    int count = mem_r8(c, rec + 6u);
    int w = mem_r16(c, rec + 0xCu) * 2, h = mem_r16(c, rec + 0xEu) * 2;

    P3 at = to_view(b, wx, wy, wz);
    /* The original rounds the depth of the group and the distance from there down, each on its own */
    double group_z = to_view(b, gx, 0.0, gz).z;
    if (b->turn != 0.0 ? at.z < 1.0 : floor(group_z) + floor(at.z - group_z) < b->near) return;
    int row = shade_row(b, flags, tile_depth(b, wx, wz), 0);
    if (row >= 64) {
        if (h <= b->wall_h + 200) return;
        row = 63;
    }

    int frame;
    if (npc < 0 || (mem_r8(c, G_NPC_STATE + (uint32_t)npc * 0x80u) & 0x14u)) frame = anim_frame(c, flags, count, phase);
    else frame = count / 2; /* Standing still */
    if (frame > 7) frame = 0;
    uint32_t desc = mem_r32(c, G_OBJECT_TEXTURES + (uint32_t)(objnr - 1) * 32u + (uint32_t)frame * 4u);
    if (desc == 0u) return;
    uint32_t base = handle_to_ptr(c, mem_r32(c, desc + 6u));
    if (base == 0u) return;
    int tw = mem_r16(c, rec + 8u), th = mem_r16(c, rec + 0xAu);
    const AtlasPic *pic = atlas_picture(c, TEX_OBJECT, objnr - 1, frame, base + mem_r16(c, desc), tw, th, 256);
    if (!pic) return;

    double left = at.x - w / 2, right = at.x + w / 2;
    P3 p[4];
    if (flags & LF_FLAT) {
        /* The original shows things lying flat as a rectangle too: as high on screen as the distance
           between their middle and their far edge, both up and down */
        double half = fabs(at.y) * (h / 2) / (at.z + h / 2);
        double least = 2.0 * at.z / b->focal_y;
        if (half < least) half = least;
        double t = b->flat_t, rise = half * (1.0 - t);
        double back = (at.y < 0.0 ? 1.0 : -1.0) * t * (h / 2);
        p[0] = (P3){ left,  at.y + rise, at.z + back };
        p[1] = (P3){ right, at.y + rise, at.z + back };
        p[2] = (P3){ right, at.y - rise, at.z - back };
        p[3] = (P3){ left,  at.y - rise, at.z - back };
    } else {
        p[0] = (P3){ left,  at.y + h, at.z };
        p[1] = (P3){ right, at.y + h, at.z };
        p[2] = (P3){ right, at.y,     at.z };
        p[3] = (P3){ left,  at.y,     at.z };
    }
    VkVert3D *v = new_item(b->turn != 0.0 ? tilted_key(b, wx, wz, 2, at.z) : floor(at.z));
    if (!v) return;
    const float uv[4][2] = { {0, 0}, {(float)tw, 0}, {(float)tw, (float)th}, {0, (float)th} };
    fill_quad(v, p, uv, pic, (uint32_t)row | VF_KEYED);
}

/* Up to eight objects that belong together, e.g. the parts of a lamp */
static void add_group(const Build *b, int group, double wx, double wz, uint32_t phase, int npc) {
    if (group < 0 || group >= b->nr_groups) return;
    uint32_t g = b->groups + (uint32_t)group * 66u + 2u;
    for (uint32_t i = 0; i < 8u; i++, g += 8u) {
        int objnr = mem_r16(b->c, g + 6u);
        if (objnr == 0) continue;
        add_object(b, objnr, wx, wz, wx + (int16_t)mem_r16(b->c, g) * 2, (int16_t)mem_r16(b->c, g + 4u) * 2,
                   wz + (int16_t)mem_r16(b->c, g + 2u) * 2, (phase & 0xFFFFu) * 8u + i, npc);
    }
}

static uint32_t wall_record(const Build *b, int wall) {
    if (wall < 0 || wall >= b->nr_walls) return 0u;
    uint32_t rec = b->labdata + mem_r32(b->c, G_WALL_OFFSETS + (uint32_t)wall * 4u);
    return rec + 16u < b->c->mem_size ? rec : 0u;
}

static uint32_t tile_addr(const Build *b, int x, int z) {
    return b->tiles + (uint32_t)((b->map_h - 1 - z) * b->map_w + x) * 3u;
}

static void add_wall(const Build *b, int x, int z, int wall, uint32_t phase) {
    /* North, south, west, east: neighbour, ends as seen from outside from left to right, slot in G_WALL_SIDE_SHADE */
    static const struct { int nx, nz, lx, lz, rx, rz, shade; } sides[4] = {
        {  0,  1, 1, 1, 0, 1, 0 }, {  0, -1, 0, 0, 1, 0, 2 },
        { -1,  0, 0, 1, 0, 0, 1 }, {  1,  0, 1, 0, 1, 1, 3 },
    };
    CPU *c = b->c;
    uint32_t rec = wall_record(b, wall);
    if (!rec) return;
    uint32_t flags = mem_r32(c, rec);
    bool see_through = (flags & (LF_SEE_THROUGH | LF_GLASS)) != 0u;
    const AtlasPic *pic = NULL;

    for (int s = 0; s < 4; s++) {
        int nx = x + sides[s].nx, nz = z + sides[s].nz;
        if (nx < 0 || nz < 0 || nx >= b->map_w || nz >= b->map_h) continue;
        int next = mem_r8(c, tile_addr(b, nx, nz)) - 0x65;
        if (next >= 0) {
            uint32_t nrec = wall_record(b, next);
            if (see_through || !nrec || !(mem_r32(c, nrec) & (LF_SEE_THROUGH | LF_GLASS))) continue;
        }
        double lx = (double)(x + sides[s].lx) * b->square, lz = (double)(z + sides[s].lz) * b->square;
        double rx = (double)(x + sides[s].rx) * b->square, rz = (double)(z + sides[s].rz) * b->square;
        bool front = (rx - lx) * (b->cam_z - lz) - (rz - lz) * (b->cam_x - lx) < 0.0;
        if (!front) {
            if (!see_through) continue;
            double t = lx; lx = rx; rx = t; /* Not mirrored when seen from behind */
            t = lz; lz = rz; rz = t;
        }
        P3 l = to_view(b, lx, 0.0, lz), r = to_view(b, rx, 0.0, rz);
        double depth, zl = floor(l.z), zr = floor(r.z);
        if (b->turn == 0.0) {
            if (zl < 1.0 && zr < 1.0) continue;
            if (b->pure && zl < NEAR_LIMIT && zr < NEAR_LIMIT) continue;
            depth = see_through ? floor((zl + zr) / 2.0) : fmax(zl, zr);
        } else {
            depth = tile_depth(b, (lx + rx) / 2.0, (lz + rz) / 2.0);
        }

        if (!pic) {
            int state = mem_r8(c, G_WALL_STATE + (uint32_t)(wall + 1));
            int frame = (state == 2 || state >= 4) ? 8 : anim_frame(c, flags, mem_r8(c, rec + 6u), phase);
            uint32_t desc = mem_r32(c, G_WALL_TEXTURES + (uint32_t)wall * 36u + (uint32_t)frame * 4u);
            uint32_t base = desc ? handle_to_ptr(c, mem_r32(c, desc + 6u)) : 0u;
            if (base == 0u) return;
            pic = atlas_picture(c, TEX_WALL, wall, frame, base + mem_r16(c, desc),
                                mem_r16(c, rec + 0xAu), mem_r16(c, rec + 0xCu), 256);
            if (!pic) return;
        }
        int row = shade_row(b, flags, depth, (int16_t)mem_r16(c, G_WALL_SIDE_SHADE + (uint32_t)sides[s].shade * 2u));
        uint32_t vf;
        if (row >= 64) vf = b->fog_flags;
        else if (flags & LF_GLASS) vf = glass_row(b, (uint8_t)mem_r16(c, rec + 8u), row);
        else vf = (uint32_t)row | (see_through ? VF_KEYED : 0u);

        double key = b->turn == 0.0 ? depth
                   : tilted_key(b, ((double)x + 0.5) * b->square, ((double)z + 0.5) * b->square, front ? 3 : 0, 0.0);
        VkVert3D *v = new_item(key);
        if (!v) return;
        double bottom = -b->cam_y, top = b->wall_h - b->cam_y;
        const P3 p[4] = { { l.x, top, l.z }, { r.x, top, r.z }, { r.x, bottom, r.z }, { l.x, bottom, l.z } };
        const float uv[4][2] = { {0, 0}, {pic->w, 0}, {pic->w, pic->h}, {0, pic->h} };
        fill_quad(v, p, uv, pic, vf);
    }
}

static void add_floor(const Build *b, int x, int z, int floor_nr, double height, uint32_t phase, bool sorted) {
    CPU *c = b->c;
    if (floor_nr < 1 || floor_nr > b->nr_floors) return;
    double cx = ((double)x + 0.5) * b->square, cz = ((double)z + 0.5) * b->square;
    double depth = floor(tile_depth(b, cx, cz));
    if (b->turn == 0.0 && depth < -b->square) return;

    uint32_t rec = b->floors + (uint32_t)(floor_nr - 1) * 10u;
    uint32_t flags = mem_r32(c, rec);
    int frame = anim_frame(c, flags, mem_r8(c, rec + 4u), phase);
    uint32_t desc = G_FLOOR_TEXTURES + (uint32_t)(floor_nr - 1) * 0x50u + (uint32_t)frame * 10u;
    uint32_t base = handle_to_aligned(c, mem_r32(c, desc + 6u));
    if (base == 0u) return;
    const AtlasPic *pic = atlas_picture(c, TEX_FLOOR, floor_nr - 1, frame, base + mem_r16(c, desc), 64, 64, 256);
    if (!pic) return;

    VkVert3D *v = !sorted ? new_background_quad() : new_item(b->turn == 0.0 ? depth : tilted_key(b, cx, cz, 1, depth));
    if (!v) return;
    double x0 = (double)x * b->square, z0 = (double)z * b->square, x1 = x0 + b->square, z1 = z0 + b->square;
    const P3 p[4] = { to_view(b, x0, height, z1), to_view(b, x1, height, z1), to_view(b, x1, height, z0), to_view(b, x0, height, z0) };
    static const float uv[4][2] = { {0, 64}, {64, 64}, {64, 0}, {0, 0} }; /* The picture's rows run north */
    fill_quad(v, p, uv, pic, shaded_flags(b, shade_row(b, flags, depth, 0), sorted ? VF_KEYED : 0u));
}

static void add_tiles(const Build *b, double half_width) {
    /* Tiles in the box around the triangle the camera sees, and one more on each side */
    CPU *c = b->c;
    double dist = (double)(int32_t)mem_r32(c, G_VIEW3D_TILES);
    if (dist < 5.0) dist = 5.0;
    if (dist > 40.0) dist = 40.0;
    double cx = b->cam_x / b->square, cz = b->cam_z / b->square;
    double x0 = cx, x1 = cx, z0 = cz, z1 = cz;
    if (b->turn == 0.0) {
        for (int s = -1; s <= 1; s += 2) {
            double side = s * dist * half_width;
            double wx = cx + side * b->cos_a - dist * b->sin_a, wz = cz + side * b->sin_a + dist * b->cos_a;
            x0 = fmin(x0, wx); x1 = fmax(x1, wx); z0 = fmin(z0, wz); z1 = fmax(z1, wz);
        }
    } else {
        x0 -= dist; x1 += dist; z0 -= dist; z1 += dist;
    }
    int tx0 = (int)floor(x0) - 1, tx1 = (int)floor(x1) + 1, tz0 = (int)floor(z0) - 1, tz1 = (int)floor(z1) + 1;
    if (tx0 < 0) tx0 = 0;
    if (tz0 < 0) tz0 = 0;
    if (tx1 >= b->map_w) tx1 = b->map_w - 1;
    if (tz1 >= b->map_h) tz1 = b->map_h - 1;

    bool sorted_ceilings = (mem_r8(c, G_VIEW3D_FLAGS) & 1u) != 0u;
    bool at_wall_top = mem_r8(c, G_CEILING_AT_WALL_TOP) != 0u;
    for (int z = tz0; z <= tz1; z++) {
        for (int x = tx0; x <= tx1; x++) {
            uint32_t t = tile_addr(b, x, z);
            int kind = mem_r8(c, t), floor_nr = mem_r8(c, t + 1u), ceiling_nr = mem_r8(c, t + 2u);
            uint32_t phase = t & 0xFFFFu;
            add_floor(b, x, z, floor_nr, 0.0, phase, false);
            if (!sorted_ceilings) {
                add_floor(b, x, z, ceiling_nr, b->wall_h, phase, false);
            } else if (ceiling_nr) {
                double height = b->wall_h;
                if (!at_wall_top && ceiling_nr <= b->nr_floors)
                    height = mem_r16(c, b->floors + (uint32_t)(ceiling_nr - 1) * 10u + 8u) * 2;
                add_floor(b, x, z, b->cam_y < height ? ceiling_nr : floor_nr, height, phase, true);
            }
            if (kind >= 0x65) add_wall(b, x, z, kind - 0x65, phase);
            else if (kind > 0) add_group(b, kind - 1, (double)x * b->square, (double)z * b->square, phase, -1);
        }
    }

    uint32_t npc = mem_r32(c, G_NPCS3D_PTR);
    int nr_npcs = npc ? mem_r16(c, G_NPCS3D_COUNT) : 0;
    for (int i = 0; i < nr_npcs; i++, npc += 12u) {
        double wx = (double)(int32_t)mem_r32(c, npc) * 2.0, wz = (double)(int32_t)mem_r32(c, npc + 4u) * 2.0;
        int x = (int)floor(wx / b->square), z = (int)floor(wz / b->square);
        if (x < tx0 || x > tx1 || z < tz0 || z > tz1) continue;
        if (b->turn == 0.0 && to_view(b, wx, 0.0, wz).z + 2.0 * b->square < b->near) continue;
        int id = mem_r16(c, npc + 10u);
        int64_t sum = (int64_t)floor(wx - b->cam_x) + (int64_t)floor(wz - b->cam_z);
        add_group(b, mem_r16(c, npc + 8u), wx, wz, (uint32_t)((sum << 8) + i) & 0xFFFFu, id == 0xFFFF ? -1 : id - 1);
    }
}

/* Colour above the sky's picture: the map's own if the original shows more than a sliver of that place,
   else the commonest one in the picture's top row, as the map's may not suit the sky at all */
static uint8_t colour_above_sky(CPU *c, const AtlasPic *sky, bool pure) {
    uint8_t map_colour = mem_r8(c, G_SKY_COLOR);
    if (!sky || pure || (int16_t)mem_r16(c, G_SKY_RISE) < VIEW_H / 2 + PITCH_SHEAR - 8) return map_colour;
    uint32_t count[256] = {0}, best = 0;
    const uint8_t *row = g_atlas + (size_t)sky->y * VK3D_ATLAS_W + sky->x;
    for (int i = 0; i < sky->w; i++) count[row[i]]++;
    for (uint32_t i = 1; i < 256; i++) if (count[i] > count[best]) best = i;
    return (uint8_t)best;
}

void albion_3d_projection(CPU *c, const View3D *view, Projection3D *out) {
    Projection3D p = { .zoom = view->wide && !view->pure ? WIDE_ZOOM : 1.0 };
    p.focal_x = (int32_t)mem_r32(c, G_VIEW3D_FOCAL_X);
    p.focal_y = (int32_t)mem_r32(c, G_VIEW3D_FOCAL_Y);
    if (mem_r16(c, G_VIEW3D_WIDTH) != VIEW_W || p.focal_x < 100.0 || p.focal_y < 100.0) { p.focal_x = 443.0; p.focal_y = 430.0; }
    p.shown_x = p.focal_x * p.zoom * (view->pure ? 1.0 : PIXEL_ASPECT);
    p.shown_y = p.focal_y * p.zoom;

    /* Up to what the original can do, the horizon moves. Beyond that, the view tilts instead. */
    p.horizon = (int16_t)mem_r16(c, G_CAM3D_HORIZON_Y);
    int pitch = view->pitch < -PITCH_MAX ? -PITCH_MAX : view->pitch > PITCH_MAX ? PITCH_MAX : view->pitch;
    if (!view->pure && abs(pitch) > PITCH_SHEAR) {
        double beyond = (double)(abs(pitch) - PITCH_SHEAR) / (PITCH_MAX - PITCH_SHEAR);
        double from = atan(PITCH_SHEAR / p.focal_y), to = 85.0 * M_PI / 180.0;
        double left = fmax(0.0, 1.0 - 3.0 * beyond) * PITCH_SHEAR;
        double sign = pitch < 0 ? -1.0 : 1.0;
        p.horizon = sign * left;
        p.turn = sign * (from + beyond * (to - from) - atan(left / p.focal_y));
        p.flat_t = fmin(1.0, fabs(p.turn) / 0.35);
    }
    p.horizon *= p.zoom;
    *out = p;
}

bool albion_3d_is_prepared(CPU *c) {
    uint32_t map = handle_to_ptr(c, mem_r32(c, G_MAP_HANDLE)), lab = handle_to_ptr(c, mem_r32(c, G_LABDATA_HANDLE));
    return map && lab && mem_r32(c, G_MAP3D_TILES_PTR) == map + mem_r32(c, G_MAP_TILES_OFFSET) &&
           mem_r32(c, G_OBJECT_GROUPS_PTR) == lab + 0x28u;
}

bool albion_3d_build_scene(CPU *c, const uint32_t *palette, const View3D *view, VkScene3D *out_scene) {
    memset(out_scene, 0, sizeof(*out_scene));
    if (!c || !palette || !view || !albion_3d_is_prepared(c)) return false;

    Build b = { .c = c, .pure = view->pure, .palette = palette };
    uint32_t map = handle_to_ptr(c, mem_r32(c, G_MAP_HANDLE));
    b.labdata = handle_to_ptr(c, mem_r32(c, G_LABDATA_HANDLE));
    b.tiles   = mem_r32(c, G_MAP3D_TILES_PTR);
    b.groups  = mem_r32(c, G_OBJECT_GROUPS_PTR);
    b.floors  = mem_r32(c, G_FLOORS_PTR);
    b.objects = mem_r32(c, G_OBJECTS_PTR);
    if (!map || !b.labdata || !b.tiles || !b.groups || !b.floors || !b.objects) return false;
    b.map_w = mem_r8(c, map + 4u);
    b.map_h = mem_r8(c, map + 5u);
    b.square = mem_r16(c, G_SQUARE3D_SIZE) * 2;
    b.wall_h = mem_r16(c, G_WALL3D_HEIGHT) * 2;
    if (!b.map_w || !b.map_h || !b.square) return false;
    b.nr_walls   = mem_r16(c, G_WALL_COUNT);
    b.nr_floors  = mem_r16(c, G_FLOOR_COUNT);
    b.nr_objects = mem_r16(c, G_OBJECT_COUNT);
    b.nr_groups  = mem_r16(c, G_OBJECT_GROUP_COUNT);
    b.shade_scale = (int16_t)mem_r16(c, G_SHADE_SCALE);
    b.shade_table = handle_to_aligned(c, mem_r32(c, G_SHADE_TABLE_HANDLE));
    if (b.shade_table + 64u * 256u > c->mem_size) b.shade_table = 0u;
    b.fog_flags = VF_SOLID | ((uint32_t)mem_r8(c, G_FOG_COLOR) << 16);

    b.cam_x = ((double)(int32_t)mem_r32(c, G_CAM3D_X_INT) + mem_r16(c, G_CAM3D_X) / 65536.0) * 2.0;
    b.cam_z = ((double)(int32_t)mem_r32(c, G_CAM3D_Y) + mem_r16(c, G_CAM3D_Y_FRAC) / 65536.0) * 2.0;
    b.cam_y = (int16_t)mem_r16(c, G_CAM3D_HEIGHT) * 2;
    double angle = (double)(int32_t)mem_r32(c, G_CAM3D_ANGLE) / 65536.0;
    if (view->pure) { b.cam_x = floor(b.cam_x); b.cam_z = floor(b.cam_z); angle = floor(angle); }
    angle = fmod(angle, ANGLE_FULL);
    b.cos_a = cos(angle * 2.0 * M_PI / ANGLE_FULL);
    b.sin_a = sin(angle * 2.0 * M_PI / ANGLE_FULL);

    Projection3D proj;
    albion_3d_projection(c, view, &proj);
    b.focal_y = proj.focal_y;
    b.turn = proj.turn;
    b.flat_t = proj.flat_t;
    /* The original drops an object when it fills the view. More of it fits into a wide view. */
    b.near = NEAR_LIMIT * proj.zoom;

    if (!g_atlas) {
        g_atlas = calloc(VK3D_ATLAS_W, VK3D_ATLAS_H);
        if (!g_atlas) return false;
    }
    uint32_t map_nr = mem_r16(c, G_MAP_NR);
    static uint32_t last_map = ~0u;
    bool new_map = map_nr != last_map;
    if (new_map) atlas_reset();
    last_map = map_nr;
    g_scene_nr++;
    g_dirty_y0 = VK3D_ATLAS_H; g_dirty_y1 = 0;
    build_palette(&b);

    int sky_repeats = mem_r16(c, G_SKY_REPEATS);
    int sky_w = mem_r16(c, G_SKY_WIDTH), sky_h = mem_r16(c, G_SKY_HEIGHT);
    double aspect = view->pure ? (double)VIEW_W / VIEW_H : view->aspect;
    const AtlasPic *sky = NULL;

    for (int attempt = 0; attempt < 2; attempt++) {
        g_vert_cnt = g_item_cnt = 0;
        g_glass_cnt = 0;
        if (sky_repeats) sky = atlas_picture(c, TEX_SKY, 0, 0, mem_r32(c, G_SKY_PTR), sky_w, sky_h, sky_w);
        VkVert3D *v = new_background_quad();
        if (!v) return false;
        static const P3 screen[4] = { {-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0} };
        static const float no_uv[4][2] = { {0} };
        fill_quad(v, screen, no_uv, NULL, VF_SKY);
        add_tiles(&b, VIEW_H / 2.0 * aspect * 1.25 / proj.shown_x);
        if (!g_atlas_full) break;
        /* Pictures of an earlier state of the map fill the atlas: start over with those in view */
        atlas_reset();
    }

    qsort(g_items, g_item_cnt, sizeof(*g_items), cmp_item);
    for (uint32_t i = 0; i < g_item_cnt; i++) {
        VkVert3D *v = new_background_quad();
        if (!v) return false;
        memcpy(v, g_items[i].v, sizeof(g_items[i].v));
    }

    if (new_map) {
        fprintf(stderr, "[3D-VK] Map %u: %dx%d, square %d, walls %d high, %u things, sky %dx%d x%d\n",
                map_nr, b.map_w, b.map_h, b.square / 2, b.wall_h / 2, g_item_cnt, sky ? sky_w : 0, sky ? sky_h : 0, sky_repeats);
    }

    /* The heading is at the left edge of the original's view of the sky, not in its middle. Its columns
       start a bit late, too (only matters when comparing pixels). */
    double sky_per_rad = sky_repeats * sky_w / (2.0 * M_PI);
    double sky_u = (atan(VIEW_W / 2.0 / proj.focal_x) - (view->pure ? 1.4 / proj.focal_x : 0.0) - angle * 2.0 * M_PI / ANGLE_FULL) * sky_per_rad;

    const float push[5][4] = {
        { (float)(2.0 * proj.shown_x / (VIEW_H * aspect)), (float)(2.0 * proj.shown_y / VIEW_H), (float)(2.0 * proj.horizon / VIEW_H),
          view->pure ? (float)NEAR_LIMIT : 8.0f },
        { (float)cos(b.turn), (float)sin(b.turn), view->filter_linear ? 1.0f : 0.0f, view->pure ? 1.0f : 0.0f },
        { sky ? (float)fmod(sky_u, sky_w) : 0.0f, (float)sky_per_rad, (float)(int16_t)mem_r16(c, G_SKY_RISE), (float)b.focal_y },
        { sky ? sky->x : 0.0f, sky ? sky->y : 0.0f, sky ? sky->w : 0.0f, sky ? sky->h : 0.0f },
        { mem_r8(c, G_SKY_COLOR), mem_r8(c, G_GROUND_COLOR), colour_above_sky(c, sky, view->pure), 0.0f },
    };
    memcpy(out_scene->push, push, sizeof(push));
    out_scene->verts = g_verts;
    out_scene->vert_count = g_vert_cnt;
    out_scene->atlas = g_atlas;
    out_scene->dirty_y0 = g_dirty_y0;
    out_scene->dirty_y1 = g_dirty_y1;
    out_scene->palette = g_palette_rows;
    return true;
}

void albion_3d_scene_shutdown(void) {
    free(g_atlas); g_atlas = NULL;
    free(g_verts); g_verts = NULL; g_vert_cap = g_vert_cnt = 0;
    free(g_items); g_items = NULL; g_item_cap = g_item_cnt = 0;
}
