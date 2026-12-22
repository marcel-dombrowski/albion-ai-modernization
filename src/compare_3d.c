/* Compare the game's own 3D pictures with ours. When the game draws its 3D view, the camera is moved
   through a list of positions and angles and the game's renderer is run again for each of them.
   Nothing else in the game moves on meanwhile, so both renderers see exactly the same state. */
#include "albion_3d_scene.h"
#include "albion_addrs.h"
#include "compare_3d.h"
#include "vga.h"
#include "vk_renderer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 360
#define H 192
#define PLACES 12  /* Positions per map */
#define ANGLES 8   /* Directions per position */
#define ROUNDS 2   /* The whole list again a little later, for other steps of the animations */
#define SETTLE 60  /* Views the game draws by itself before each round, so it can finish fading in */
#define CLOSE  12  /* Largest difference per colour channel that still counts as the same */

static char  g_dir[512];
static FILE *g_csv, *g_frames;
static int   g_pose = -1, g_round, g_settle;
static struct { int32_t x, z; } g_places[PLACES];
static int   g_nr_places;
static bool  g_view_drawn; /* Since the last look at the clock */

/* What the poses change */
static struct {
    uint8_t  camera[0x14]; /* G_CAM3D_X up to and including G_CAM3D_HORIZON_Y */
    uint16_t shade;
} g_saved;

void compare_3d_init(const char *dir) {
    snprintf(g_dir, sizeof(g_dir), "%s", dir);
}

static bool open_files(void) {
    char path[600];
    snprintf(path, sizeof(path), "%s/poses.csv", g_dir);
    g_csv = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/frames.rgb", g_dir);
    g_frames = fopen(path, "wb");
    if (!g_csv || !g_frames) return false;
    fprintf(g_csv, "map,round,x,y,angle,horizon,height,shade,exact,close,error,colours\n");
    return true;
}

static uint32_t map_header(CPU *c) {
    uint32_t handle = mem_r32(c, G_MAP_HANDLE);
    uint32_t entry = handle ? mem_r32(c, handle + 13u) : 0u;
    return entry ? mem_r32(c, entry) : 0u;
}

/* Spread the places evenly over the tiles without a wall, never in the middle of a tile */
static void choose_places(CPU *c) {
    uint32_t map = map_header(c), tiles = mem_r32(c, G_MAP3D_TILES_PTR);
    int w = mem_r8(c, map + 4u), h = mem_r8(c, map + 5u), square = mem_r16(c, G_SQUARE3D_SIZE);
    int nr_open = 0;
    for (int i = 0; i < w * h; i++) {
        uint32_t t = tiles + (uint32_t)i * 3u;
        if (mem_r8(c, t) < 0x65u && mem_r8(c, t + 1u) != 0u) nr_open++;
    }
    g_nr_places = nr_open < PLACES ? nr_open : PLACES;
    int seen = 0, n = 0;
    for (int i = 0; i < w * h && n < g_nr_places; i++) {
        uint32_t t = tiles + (uint32_t)i * 3u;
        if (mem_r8(c, t) >= 0x65u || mem_r8(c, t + 1u) == 0u) continue;
        if (seen++ != (int)((int64_t)(2 * n + 1) * nr_open / (2 * g_nr_places))) continue;
        g_places[n].x = (i % w) * square + square * (3 + n % 5) / 10;
        g_places[n].z = (h - 1 - i / w) * square + square * (7 - n % 4) / 10;
        n++;
    }
}

static void set_pose(CPU *c, int pose) {
    static const int16_t horizons[4] = { 0, 0, -60, 45 };
    int place = pose / ANGLES, turn = pose % ANGLES;
    mem_w16(c, G_CAM3D_X, (uint16_t)(pose * 9973));
    mem_w32(c, G_CAM3D_X_INT, (uint32_t)g_places[place].x);
    mem_w16(c, G_CAM3D_Y_FRAC, (uint16_t)(pose * 7919));
    mem_w32(c, G_CAM3D_Y, (uint32_t)g_places[place].z);
    /* All around, half of them along the map's axes on even places */
    uint32_t angle = (uint32_t)(turn * 0x800 + (turn & 1) * 0x155 + (place & 1) * 0x2A7) & 0x3FFFu;
    mem_w32(c, G_CAM3D_ANGLE, angle << 16);
    int height = (int16_t)(g_saved.camera[0x10] | (g_saved.camera[0x11] << 8));
    mem_w16(c, G_CAM3D_HEIGHT, (uint16_t)(height + (place % 4 == 3 ? 40 : 0)));
    mem_w16(c, G_CAM3D_HORIZON_Y, (uint16_t)horizons[(turn + place) & 3]);
    /* Dungeons can be nearly black: light up every other place */
    mem_w16(c, G_SHADE_SCALE, (place & 1) ? (uint16_t)((int16_t)g_saved.shade / 3) : g_saved.shade);
}

static int channel_gap(uint32_t a, uint32_t b) {
    int gap = 0;
    for (int s = 0; s < 24; s += 8) {
        int d = abs((int)((a >> s) & 0xFFu) - (int)((b >> s) & 0xFFu));
        if (d > gap) gap = d;
    }
    return gap;
}

static void write_rgb(const uint32_t *px) {
    static uint8_t rgb[W * H * 3];
    for (int i = 0; i < W * H; i++) {
        rgb[i * 3] = (uint8_t)(px[i] >> 16); rgb[i * 3 + 1] = (uint8_t)(px[i] >> 8); rgb[i * 3 + 2] = (uint8_t)px[i];
    }
    fwrite(rgb, 1, sizeof(rgb), g_frames);
}

static bool compare_pose(CPU *c) {
    static uint32_t theirs[W * H], ours[W * H];
    uint32_t src = mem_r32(c, G_VIEW3D_BUFFER), stride = mem_r32(c, G_VIEW3D_STRIDE);
    bool used[256] = {0};
    int colours = 0;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint8_t i = mem_r8(c, src + (uint32_t)y * stride + (uint32_t)x);
            theirs[y * W + x] = g_palette[i];
            if (!used[i]) { used[i] = true; colours++; }
        }
    }
    const View3D view = { .aspect = (float)W / H, .pure = true };
    VkScene3D scene;
    if (!albion_3d_build_scene(c, g_palette, &view, &scene) ||
        !vk_renderer_render_3d_offscreen(&scene, W, H, ours)) return false;

    /* exact: same colour. close: nearly the same colour here or one pixel away */
    long exact = 0, near = 0, error = 0;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint32_t want = theirs[y * W + x], got = ours[y * W + x];
            if (((want ^ got) & 0xFFFFFFu) == 0u) exact++;
            for (int s = 0; s < 24; s += 8) error += abs((int)((want >> s) & 0xFFu) - (int)((got >> s) & 0xFFu));
            bool found = false;
            for (int dy = -1; dy <= 1 && !found; dy++)
                for (int dx = -1; dx <= 1 && !found; dx++) {
                    int px = x + dx, py = y + dy;
                    if (px >= 0 && py >= 0 && px < W && py < H) found = channel_gap(want, ours[py * W + px]) <= CLOSE;
                }
            if (found) near++;
        }
    }
    fprintf(g_csv, "%u,%d,%d,%d,%u,%d,%d,%d,%.3f,%.3f,%.3f,%d\n", mem_r16(c, G_MAP_NR), g_round,
            (int32_t)mem_r32(c, G_CAM3D_X_INT), (int32_t)mem_r32(c, G_CAM3D_Y), mem_r32(c, G_CAM3D_ANGLE) >> 16,
            (int16_t)mem_r16(c, G_CAM3D_HORIZON_Y), (int16_t)mem_r16(c, G_CAM3D_HEIGHT), (int16_t)mem_r16(c, G_SHADE_SCALE),
            exact * 100.0 / (W * H), near * 100.0 / (W * H), error / 3.0 / (W * H), colours);
    write_rgb(theirs);
    write_rgb(ours);
    return true;
}

static bool visible_palette(void) {
    int bright = 0;
    for (int i = 0; i < 256; i++) if (channel_gap(g_palette[i], 0u) > 100) bright++;
    return bright > 30;
}

static void finish(CPU *c, const char *problem) {
    if (problem) fprintf(stderr, "[COMPARE] %s\n", problem);
    else fprintf(stderr, "[COMPARE] Map %u done\n", mem_r16(c, G_MAP_NR));
    if (g_csv) fclose(g_csv);
    if (g_frames) fclose(g_frames);
    g_csv = g_frames = NULL;
    g_dir[0] = '\0';
    c->exit_code = problem ? 1 : 0;
    c->running = false;
}

bool compare_3d_wants_click(uint32_t now_ms) {
    static uint32_t last_ms;
    if (!g_dir[0]) return false;
    if (g_view_drawn) {
        g_view_drawn = false;
        last_ms = now_ms;
    }
    if (now_ms - last_ms < 1000u) return false;
    last_ms = now_ms;
    return true;
}

bool compare_3d_on_ip(CPU *c) {
    if (!g_dir[0] || c->eip != HOOK_VIEW3D_DRAWN) return false;
    g_view_drawn = true;
    if (g_pose < 0) {
        if (!visible_palette() || ++g_settle < SETTLE) return false;
        if (mem_r16(c, G_VIEW3D_WIDTH) != W) { finish(c, "Unexpected size of the 3D view"); return false; }
        if (!g_csv && !open_files()) { finish(c, "Cannot write to the folder"); return false; }
        if (g_round == 0) choose_places(c);
        if (g_nr_places == 0) { finish(c, "No place to stand on this map"); return false; }
        memcpy(g_saved.camera, c->mem + G_CAM3D_X, sizeof(g_saved.camera));
        g_saved.shade = mem_r16(c, G_SHADE_SCALE);
    } else if (!compare_pose(c)) {
        finish(c, "Our renderer failed");
        return false;
    }
    if (++g_pose < g_nr_places * ANGLES) {
        set_pose(c, g_pose);
        c->eip = HOOK_VIEW3D_DRAW;
        return true;
    }
    memcpy(c->mem + G_CAM3D_X, g_saved.camera, sizeof(g_saved.camera));
    mem_w16(c, G_SHADE_SCALE, g_saved.shade);
    g_pose = -1;
    g_settle = 0;
    if (++g_round == ROUNDS) finish(c, NULL);
    return false;
}
