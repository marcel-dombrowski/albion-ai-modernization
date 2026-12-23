#ifndef ALBION_VGA_H
#define ALBION_VGA_H

#include "cpu.h"
#include <stdbool.h>
#include <stdint.h>

/* Current framebuffer size and palette (ARGB). Only vga.c changes them while the game runs. */
extern int      g_fb_w;
extern int      g_fb_h;
extern uint32_t g_palette[256];

/* Back to the state a freshly started game expects */
void vga_reset(void);
uint16_t vga_video_mode(void);

/* Take over the display start address, as real hardware does at vertical retrace */
void vga_latch_start(void);

/* Waits as the 70 Hz screen would, so that there is one call per frame at most */
void vga_wait_next_frame(CPU *c);

/* Update g_fb_w/g_fb_h from the CRTC registers. Call before vga_render_argb. */
void vga_detect_geometry(void);
/* Convert the visible screen to g_fb_w * g_fb_h ARGB pixels */
void vga_render_argb(CPU *c, uint32_t *argb);
/* Raw palette indices in VESA modes, NULL in VGA modes */
uint8_t *vga_vesa_pixels(CPU *c);

#endif /* ALBION_VGA_H */
