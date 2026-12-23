#ifndef ALBION_DOS_H
#define ALBION_DOS_H

#include "cpu.h"
#include <stdio.h>

/* ISO9660 virtual CD-ROM reader (reads MODE2/2352 game.gog directly) */
typedef struct IsoFileEntry {
    char     path[256]; /* Uppercase path with forward slashes, e.g. "ALBION/XLDLIBS/3DFLOOR0.XLD" */
    uint32_t lba;
    uint32_t size;
    bool     is_dir;
} IsoFileEntry;

bool iso_mount(const char *gog_path);
void iso_unmount(void);
const IsoFileEntry *iso_find(const char *dos_path);
size_t iso_read(const IsoFileEntry *e, uint32_t offset, void *buf, size_t len);
int iso_find_matching(const char *dir_prefix, const char *pattern, int start_idx, IsoFileEntry *out);

/* DOS / DPMI subsystem */
void dos_init(CPU *c, const char *data_dir, const char *cmdline);
void dos_shutdown(void);
void dos_set_headless(bool headless);
void dos_set_speed_mode(int mode); /* 0 = 1.0x, 1 = 1.5x, 2 = 2.0x */
void pit_io_out8(uint16_t port, uint8_t val);

/* Replace a file safely: between begin and end, everything the game does to dos_path happens to a
   temporary file next to it. dos_replace_end puts that in place of the old file, but only if keep
   is set and the file was written completely; otherwise the old file stays as it was. */
void dos_replace_begin(const char *dos_path);
bool dos_replace_end(bool keep); /* true if the file was replaced */

#define FILTER_NEAREST    0
#define FILTER_LINEAR     1
#define FILTER_SHARP      2
#define FILTER_CRT        3
#define FILTER_CRT_FLAT   4
#define FILTER_CRT_SHADOW 5
#define FILTER_HD_XBR     6
#define FILTER_COUNT      7

/* Video & Input interfaces called by INT 10h / INT 16h / INT 33h / I/O ports */
typedef struct VideoConfig {
    int  win_w;
    int  win_h;
    bool fullscreen;
    int  scale_mode;    /* 0 = aspect-correct, 1 = integer, 2 = stretch */
    int  filter_mode;   /* 0=nearest, 1=linear, 2=sharp, 3=crt-trinitron, 4=crt-pvm, 5=crt-shadow, 6=hd-xbr */
    bool vulkan_3d;     /* Native-resolution Vulkan 3D renderer (true) vs Classic 360x192 software 3D (false) */
    bool wide_3d;       /* Wide field of view in the native-resolution 3D view (default) vs the original's */
    bool bloom_2d;      /* Subtle atmospheric bloom/glow on 2D maps (default: on) */
    bool minimap_2d;    /* Translucent corner minimap overlay on 2D maps (default: off) */
    bool pointers_2d;   /* Special mouse pointers over people and things on 2D maps (default: on) */
    bool widescreen;    /* true 16:9 (480x240, 30 tiles wide) vs classic 4:3 (360x240, 23 tiles) */
    bool comfort_3d;    /* 3D motion-sickness comfort mode (dynamic vignette, fixation dot, horizon lock) */
    bool snap_turn_3d;  /* 3D discrete 30-degree snap-turning (F7 toggle) */
    bool mouselook_3d;  /* 3D free mouselook mode (F6 toggle) */
    int  mouse_sens;    /* 3D mouselook sensitivity: 0=0.5x, 1=0.75x, 2=1.0x, 3=1.5x, 4=2.0x */
    bool compass_3d;    /* 3D subtle top heading compass & edge anti-shimmer (default: on) */
    int  game_speed;    /* 0 = 1.0x (authentic), 1 = 1.5x, 2 = 2.0x (F5 toggle) */
    bool tts_enabled;   /* Kokoro-82M neural TTS spoken dialogue (default: on, F3 toggle) */
    bool tts_narrator;  /* Speak narrator / system text boxes as well as characters (default: on) */
    int  tts_speed;     /* 0 = 0.9x, 1 = 1.0x, 2 = 1.15x, 3 = 1.3x */
    int  autosave_mins; /* 0 = off, 3 = 3 min (default), 5 = 5 min, 10 = 10 min */
    bool headless;      /* for automated smoke tests without X11/Wayland */
    uint32_t max_frames; /* 0 = unlimited */
    const char *dump_frame_path; /* optional PPM dump on exit/present */
} VideoConfig;

bool video_init(const VideoConfig *cfg);
VideoConfig *video_config(void); /* the live settings, including changes made in the options menu */
void video_shutdown(void);
void video_show_credits_screen(const VideoConfig *cfg);
void video_present(CPU *c);
void video_dump_ppm(CPU *c, const char *path);
void video_poll_events(CPU *c);
void video_int10(CPU *c, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx,
                 uint32_t *esi, uint32_t *edi, uint16_t *es, uint32_t *eflags);
bool video_is_modern_2d_active(void);

/* Keyboard & Mouse */
void kbd_int16(CPU *c, uint32_t *eax, uint32_t *eflags);
void mouse_int33(CPU *c, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx);

#endif /* ALBION_DOS_H */
