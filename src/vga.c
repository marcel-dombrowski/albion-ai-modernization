/* VGA / VESA hardware as seen by the game: video memory, I/O ports, palette and INT 10h */
#include "vga.h"
#include "dos.h"
#include "input_sdl.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int      g_fb_w = 320;
int      g_fb_h = 200;
uint32_t g_palette[256];

static uint8_t  g_vga_planes[4][65536];
static uint8_t  g_vesa_fb[1024 * 768];

static uint8_t  g_dac_w_idx = 0, g_dac_w_comp = 0;
static uint8_t  g_dac_r_idx = 0, g_dac_r_comp = 0;
static uint8_t  g_dac_rgb[256][3];

static uint8_t  g_seq_idx = 0, g_seq[8] = {0x03, 0x01, 0x0F, 0x00, 0x0E};
static uint8_t  g_gc_idx = 0,  g_gc[16] = {0};
static uint8_t  g_crtc_idx = 0, g_crtc[32] = {0};
static uint16_t g_latched_start = 0;
static uint8_t  g_attr_idx = 0;
static bool     g_attr_flip = false;
static uint32_t g_retrace_cnt = 0;
static uint64_t g_last_vblank_frame = 0;

static uint16_t g_video_mode = 0x03;
static bool     g_is_vesa = false;
static bool     g_use_lfb = false;
static uint32_t g_vesa_bank = 0;

static uint64_t monotonic_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static void update_palette_entry(int idx) {
    uint8_t r = (uint8_t)((g_dac_rgb[idx][0] << 2) | (g_dac_rgb[idx][0] >> 4));
    uint8_t g = (uint8_t)((g_dac_rgb[idx][1] << 2) | (g_dac_rgb[idx][1] >> 4));
    uint8_t b = (uint8_t)((g_dac_rgb[idx][2] << 2) | (g_dac_rgb[idx][2] >> 4));
    g_palette[idx] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static void init_default_vga_palette(void) {
    /* Standard 16-color EGA/VGA + grayscale ramp */
    static const uint8_t c16[16][3] = {
        {0,0,0}, {0,0,42}, {0,42,0}, {0,42,42},
        {42,0,0}, {42,0,42}, {42,21,0}, {42,42,42},
        {21,21,21}, {21,21,63}, {21,63,21}, {21,63,63},
        {63,21,21}, {63,21,63}, {63,63,21}, {63,63,63}
    };
    for (int i = 0; i < 16; i++) {
        g_dac_rgb[i][0] = c16[i][0];
        g_dac_rgb[i][1] = c16[i][1];
        g_dac_rgb[i][2] = c16[i][2];
        update_palette_entry(i);
    }
    for (int i = 16; i < 256; i++) {
        uint8_t v = (uint8_t)((i * 63) / 255);
        g_dac_rgb[i][0] = v; g_dac_rgb[i][1] = v; g_dac_rgb[i][2] = v;
        update_palette_entry(i);
    }
}

void vga_reset(void) {
    static const uint8_t seq_default[8] = {0x03, 0x01, 0x0F, 0x00, 0x0E};
    memset(g_vga_planes, 0, sizeof(g_vga_planes));
    memset(g_vesa_fb, 0, sizeof(g_vesa_fb));
    memcpy(g_seq, seq_default, sizeof(g_seq));
    memset(g_gc, 0, sizeof(g_gc));
    memset(g_crtc, 0, sizeof(g_crtc));
    g_seq_idx = g_gc_idx = g_crtc_idx = g_attr_idx = 0;
    g_dac_w_idx = g_dac_w_comp = g_dac_r_idx = g_dac_r_comp = 0;
    g_attr_flip = false;
    g_latched_start = 0;
    g_video_mode = 0x03;
    g_is_vesa = false;
    g_use_lfb = false;
    g_vesa_bank = 0;
    g_fb_w = 320;
    g_fb_h = 200;
    init_default_vga_palette();
}

uint16_t vga_video_mode(void) { return g_video_mode; }

/* One frame of the 70 Hz VGA screen, scaled by the F5 game speed */
static uint64_t frame_period_us(void) {
    int speed = video_config()->game_speed;
    return speed == 1 ? 9523u : (speed == 2 ? 7142u : 14285u);
}

void vga_wait_next_frame(CPU *c) {
    static uint64_t last_frame;
    if (video_config()->headless) return;
    uint64_t period_us = frame_period_us();
    for (;;) {
        uint64_t now_us = monotonic_us();
        if (!c->running || now_us / period_us != last_frame) break;
        uint64_t left_us = period_us - now_us % period_us;
        usleep((useconds_t)(left_us < 1000u ? left_us : 1000u));
        cpu_periodic_poll(c);
    }
    last_frame = monotonic_us() / period_us;
}

void vga_latch_start(void) {
    g_latched_start = ((uint16_t)g_crtc[0x0C] << 8) | g_crtc[0x0D];
}

uint8_t *vga_vesa_pixels(CPU *c) {
    if (!g_is_vesa) return NULL;
    return g_use_lfb ? (c->mem + LFB_GUEST_ADDR) : g_vesa_fb;
}

/* Detect Mode X dimensions from CRTC registers (Albion uses 360x240 Mode X with double-scan!) */
void vga_detect_geometry(void) {
    if (g_is_vesa) return;
    bool chain4 = (g_seq[4] & 0x08) != 0;
    if (!chain4 && g_crtc[0x13] > 0) {
        int w = (int)g_crtc[0x13] * 8;
        int h = g_crtc[0x12] | ((g_crtc[0x07] & 0x02) << 7) | ((g_crtc[0x07] & 0x40) << 3);
        h = (h + 1) / ((g_crtc[0x09] & 0x1F) + 1);
        if (g_crtc[0x09] & 0x80) h /= 2; /* VGA CRTC Double-Scan bit (480 -> 240) */
        if (w >= 320 && w <= 640 && h >= 200 && h <= 480) {
            g_fb_w = w;
            g_fb_h = h;
        }
    }
}

void vga_render_argb(CPU *c, uint32_t *argb) {
    const uint8_t *vesa = vga_vesa_pixels(c);
    if (vesa) {
        for (int i = 0; i < g_fb_w * g_fb_h; i++) argb[i] = g_palette[vesa[i]];
        return;
    }
    bool chain4 = (g_seq[4] & 0x08) != 0;
    uint16_t start = g_latched_start;
    if (chain4) {
        for (int y = 0; y < g_fb_h; y++) {
            for (int x = 0; x < g_fb_w; x++) {
                uint32_t off = (uint32_t)(y * g_fb_w + x);
                uint8_t px = g_vga_planes[off & 3][(off >> 2) & 0xFFFFu];
                argb[y * g_fb_w + x] = g_palette[px];
            }
        }
    } else {
        int pitch_bytes = (g_crtc[0x13] > 0) ? (g_crtc[0x13] * 2) : (g_fb_w / 4);
        for (int y = 0; y < g_fb_h; y++) {
            uint32_t row_base = (uint32_t)start + (uint32_t)(y * pitch_bytes);
            for (int x = 0; x < g_fb_w; x++) {
                uint32_t addr = (row_base + (uint32_t)(x >> 2)) & 0xFFFFu;
                uint8_t px = g_vga_planes[x & 3][addr];
                argb[y * g_fb_w + x] = g_palette[px];
            }
        }
    }
}

/* VGA memory read/write (0xA0000..0xBFFFF) */
uint8_t vga_mem_read8(CPU *c, uint32_t addr) {
    if (addr >= 0xB8000u) return c->mem[addr];
    uint32_t off = addr - 0xA0000u;
    if (g_is_vesa) {
        uint32_t pos = g_vesa_bank * 65536u + off;
        return (pos < sizeof(g_vesa_fb)) ? g_vesa_fb[pos] : 0;
    }
    bool chain4 = (g_seq[4] & 0x08) != 0;
    if (chain4) {
        return g_vga_planes[off & 3][(off >> 2) & 0xFFFFu];
    }
    int plane = g_gc[4] & 3;
    return g_vga_planes[plane][off & 0xFFFFu];
}

void vga_mem_write8(CPU *c, uint32_t addr, uint8_t val) {
    if (addr >= 0xB8000u) { c->mem[addr] = val; return; }
    uint32_t off = addr - 0xA0000u;
    if (g_is_vesa) {
        uint32_t pos = g_vesa_bank * 65536u + off;
        if (pos < sizeof(g_vesa_fb)) g_vesa_fb[pos] = val;
        return;
    }
    bool chain4 = (g_seq[4] & 0x08) != 0;
    if (chain4) {
        g_vga_planes[off & 3][(off >> 2) & 0xFFFFu] = val;
        return;
    }
    uint8_t mask = g_seq[2] & 0x0Fu;
    for (int p = 0; p < 4; p++) {
        if (mask & (1u << p)) {
            g_vga_planes[p][off & 0xFFFFu] = val;
        }
    }
}

/* Hardware I/O Ports */
uint8_t io_in8(CPU *c, uint16_t port) {
    (void)c;
    switch (port) {
        case 0x0060: return kbd_last_scancode();
        case 0x0064: return kbd_has_key() ? 0x01u : 0x00u;
        case 0x03C5: return g_seq[g_seq_idx & 7];
        case 0x03C9: {
            uint8_t v = g_dac_rgb[g_dac_r_idx][g_dac_r_comp];
            if (++g_dac_r_comp == 3) { g_dac_r_comp = 0; g_dac_r_idx++; }
            return v;
        }
        case 0x03CF: return g_gc[g_gc_idx & 15];
        case 0x03D5: return g_crtc[g_crtc_idx & 31];
        case 0x03DA: {
            g_attr_flip = false;
            if (video_config()->headless) {
                g_retrace_cnt++;
                if ((g_retrace_cnt & 3u) == 0) {
                    vga_latch_start();
                    return 0x09u;
                }
                return 0x00u;
            }
            /* Authentic 70 Hz VGA Mode X vertical retrace (scaled cleanly by F5 game_speed) */
            uint64_t period_us = frame_period_us();
            uint64_t now_us = monotonic_us();
            uint64_t frame = now_us / period_us;
            uint64_t phase = now_us % period_us;
            if (frame != g_last_vblank_frame && phase < 1500ull) {
                g_last_vblank_frame = frame;
                vga_latch_start();
                video_present(c);
                return 0x09u;
            }
            if (phase < 1500ull) {
                return 0x09u;
            }
            if (++g_retrace_cnt > 512u) {
                g_retrace_cnt = 0;
                usleep(150);
                cpu_periodic_poll(c);
            }
            return 0x00u;
        }
        default: return 0xFFu;
    }
}

uint16_t io_in16(CPU *c, uint16_t port) {
    return (uint16_t)io_in8(c, port) | ((uint16_t)io_in8(c, (uint16_t)(port + 1)) << 8);
}

uint32_t io_in32(CPU *c, uint16_t port) {
    return (uint32_t)io_in16(c, port) | ((uint32_t)io_in16(c, (uint16_t)(port + 2)) << 16);
}

void io_out8(CPU *c, uint16_t port, uint8_t val) {
    switch (port) {
        case 0x0040:
        case 0x0043:
            pit_io_out8(port, val);
            break;
        case 0x03C0:
            if (!g_attr_flip) g_attr_idx = val;
            g_attr_flip = !g_attr_flip;
            break;
        case 0x03C4: g_seq_idx = val & 7; break;
        case 0x03C5: g_seq[g_seq_idx & 7] = val; break;
        case 0x03C7: g_dac_r_idx = val; g_dac_r_comp = 0; break;
        case 0x03C8: g_dac_w_idx = val; g_dac_w_comp = 0; break;
        case 0x03C9:
            g_dac_rgb[g_dac_w_idx][g_dac_w_comp] = val & 0x3Fu;
            if (++g_dac_w_comp == 3) {
                update_palette_entry(g_dac_w_idx);
                g_dac_w_comp = 0;
                g_dac_w_idx++;
            }
            break;
        case 0x03CE: g_gc_idx = val & 15; break;
        case 0x03CF: g_gc[g_gc_idx & 15] = val; break;
        case 0x03D4: g_crtc_idx = val & 31; break;
        case 0x03D5:
            g_crtc[g_crtc_idx & 31] = val;
            break;
        default: break;
    }
}

void io_out16(CPU *c, uint16_t port, uint16_t val) {
    io_out8(c, port, (uint8_t)(val & 0xFFu));
    io_out8(c, (uint16_t)(port + 1), (uint8_t)(val >> 8));
}

void io_out32(CPU *c, uint16_t port, uint32_t val) {
    io_out16(c, port, (uint16_t)(val & 0xFFFFu));
    io_out16(c, (uint16_t)(port + 2), (uint16_t)(val >> 16));
}

/* BIOS Video & VESA VBE 2.0 INT 10h */
void video_int10(CPU *c, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx,
                 uint32_t *esi, uint32_t *edi, uint16_t *es, uint32_t *eflags) {
    (void)esi; (void)eflags;
    uint16_t ax = (uint16_t)(*eax & 0xFFFFu);
    uint8_t  ah = (uint8_t)(ax >> 8);
    uint8_t  al = (uint8_t)(ax & 0xFFu);

    if (ah == 0x00) { /* Set video mode */
        g_video_mode = al;
        g_is_vesa = false;
        g_use_lfb = false;
        g_seq[4] = 0x0E; /* Chain-4 on by default for Mode 13h */
        g_crtc[0x0C] = 0; g_crtc[0x0D] = 0; g_latched_start = 0;
        if (al == 0x13) { g_fb_w = 320; g_fb_h = 200; }
        else { g_fb_w = 320; g_fb_h = 200; }
        mem_w8(c, 0x0449u, al);
        fprintf(stderr, "[VIDEO] INT 10h Set Mode 0x%02X (%dx%d)\n", al, g_fb_w, g_fb_h);
        return;
    }
    if (ah == 0x0F) { /* Get video mode */
        *eax = (*eax & 0xFFFF0000u) | (80u << 8) | (g_video_mode & 0xFFu);
        *ebx &= 0xFFFF00FFu;
        return;
    }
    if (ah == 0x10) { /* Palette / DAC BIOS calls */
        if (al == 0x10) { /* Set individual DAC register */
            uint8_t idx = (uint8_t)(*ebx & 0xFFu);
            g_dac_rgb[idx][0] = (uint8_t)((*edx >> 8) & 0x3Fu);
            g_dac_rgb[idx][1] = (uint8_t)((*ecx >> 8) & 0x3Fu);
            g_dac_rgb[idx][2] = (uint8_t)(*ecx & 0x3Fu);
            update_palette_entry(idx);
        } else if (al == 0x12) { /* Set block of DAC registers */
            uint32_t start = *ebx & 0xFFu;
            uint32_t cnt = *ecx & 0xFFFFu;
            uint32_t ptr = ((uint32_t)(*es) << 4) + (*edx & 0xFFFFu);
            for (uint32_t i = 0; i < cnt && start + i < 256; i++) {
                g_dac_rgb[start + i][0] = mem_r8(c, ptr + i * 3u) & 0x3Fu;
                g_dac_rgb[start + i][1] = mem_r8(c, ptr + i * 3u + 1u) & 0x3Fu;
                g_dac_rgb[start + i][2] = mem_r8(c, ptr + i * 3u + 2u) & 0x3Fu;
                update_palette_entry((int)(start + i));
            }
        }
        return;
    }
    if (ah == 0x4F) { /* VESA VBE 2.0 */
        uint32_t es_base = (*es == 0x0180u || *es == 0x0188u) ? 0u : ((uint32_t)(*es) << 4);
        uint32_t ptr = es_base + (*edi & 0xFFFFu);
        if (al == 0x00) { /* Get VBE Controller Info */
            memcpy(c->mem + ptr, "VESA", 4);
            mem_w16(c, ptr + 4, 0x0200u); /* VBE 2.0 */
            /* Mode list right at ptr + 256 */
            uint16_t modes[] = {0x0100, 0x0101, 0x0103, 0x0105, 0xFFFF};
            for (int i = 0; i < 5; i++) mem_w16(c, ptr + 256u + (uint32_t)i * 2u, modes[i]);
            mem_w16(c, ptr + 14, (uint16_t)((*edi & 0xFFFFu) + 256u));
            mem_w16(c, ptr + 16, *es);
            mem_w16(c, ptr + 18, 64u); /* 4 MiB VRAM (in 64 KiB blocks) */
            *eax = (*eax & 0xFFFF0000u) | 0x004Fu;
            return;
        }
        if (al == 0x01) { /* Get VBE Mode Info */
            uint16_t mode = (uint16_t)(*ecx & 0x3FFFu);
            int w = 640, h = 480;
            if (mode == 0x100) {
                if (video_config()->widescreen) { w = 480; h = 240; }
                else { w = 640; h = 400; }
            }
            else if (mode == 0x101) { w = 640; h = 480; }
            else if (mode == 0x103) { w = 800; h = 600; }
            else if (mode == 0x105) { w = 1024; h = 768; }
            else { *eax = (*eax & 0xFFFF0000u) | 0x014Fu; return; }
            memset(c->mem + ptr, 0, 256);
            mem_w16(c, ptr + 0x00, 0x009Bu); /* supported, color, graphics, LFB */
            mem_w8(c,  ptr + 0x02, 0x07u);
            mem_w16(c, ptr + 0x04, 64u);     /* 64 KB granularity */
            mem_w16(c, ptr + 0x06, 64u);     /* 64 KB window size */
            mem_w16(c, ptr + 0x08, 0xA000u);
            mem_w16(c, ptr + 0x10, (uint16_t)w);
            mem_w16(c, ptr + 0x12, (uint16_t)w);
            mem_w16(c, ptr + 0x14, (uint16_t)h);
            mem_w8(c,  ptr + 0x19, 8u);      /* 8 bpp */
            mem_w8(c,  ptr + 0x1B, 4u);      /* packed pixel */
            mem_w32(c, ptr + 0x28, LFB_GUEST_ADDR);
            *eax = (*eax & 0xFFFF0000u) | 0x004Fu;
            return;
        }
        if (al == 0x02) { /* Set VBE Mode */
            uint16_t mode = (uint16_t)(*ebx & 0x3FFFu);
            g_use_lfb = (*ebx & 0x4000u) != 0;
            g_is_vesa = true;
            g_video_mode = mode;
            g_vesa_bank = 0;
            if (mode == 0x100) {
                if (video_config()->widescreen) { g_fb_w = 480; g_fb_h = 240; }
                else { g_fb_w = 640; g_fb_h = 400; }
            }
            else if (mode == 0x101) { g_fb_w = 640; g_fb_h = 480; }
            else if (mode == 0x103) { g_fb_w = 800; g_fb_h = 600; }
            else if (mode == 0x105) { g_fb_w = 1024; g_fb_h = 768; }
            else { g_fb_w = 640; g_fb_h = 480; }
            fprintf(stderr, "[VIDEO] VESA Set Mode 0x%03X (%dx%d, lfb=%d)\n", mode, g_fb_w, g_fb_h, g_use_lfb);
            *eax = (*eax & 0xFFFF0000u) | 0x004Fu;
            return;
        }
        if (al == 0x05) { /* VBE Display Window Control (bank switch) */
            if ((*ebx & 0xFF00u) == 0) g_vesa_bank = *edx & 0xFFFFu;
            else *edx = g_vesa_bank;
            *eax = (*eax & 0xFFFF0000u) | 0x004Fu;
            return;
        }
        *eax = (*eax & 0xFFFF0000u) | 0x004Fu;
    }
}
