#ifndef ALBION_CUSTOM_CURSORS_H
#define ALBION_CUSTOM_CURSORS_H

#include "cpu.h"
#include <stdint.h>
#include <string.h>

/* Guest RAM addresses in unused high scratch area (above relocated 2D map buffers) */
#define GTO_CURSOR_TALK 0x003D8200u
#define GTO_CURSOR_GRAB 0x003D8400u
#define GTO_CURSOR_LOOK 0x003D8600u
#define GTO_CURSOR_ITEM 0x003D8800u

static inline bool is_custom_cursor_addr(uint32_t addr) {
    return addr == GTO_CURSOR_TALK || addr == GTO_CURSOR_GRAB ||
           addr == GTO_CURSOR_LOOK || addr == GTO_CURSOR_ITEM;
}

/* Map ASCII art character to Albion's global PALETTE.000 UI color index (192..255) */
static inline uint8_t cursor_char_to_pal(char ch) {
    switch (ch) {
        case '.': return 0;   /* Transparent */
        case 'K': return 193; /* #000000 Crisp 1px black outline */
        case 'W': return 194; /* #FFFFFF Pure white specular highlight */
        case 'I': return 195; /* #E7DFD7 Warm ivory highlight */
        case 'L': return 196; /* #C3BFBB Light cool silver */
        case 'M': return 197; /* #9B9FA3 Mid steel silver */
        case 'S': return 198; /* #777F8F Shaded slate */
        case 'D': return 199; /* #575F73 Deep slate shadow */
        case 'G': return 219; /* #FFE373 Bright Albion gold highlight */
        case 'Y': return 220; /* #E7C333 Rich gold */
        case 'O': return 221; /* #CF9F2B Mid antique gold */
        case 'B': return 222; /* #B37B13 Shaded gold */
        case 'R': return 223; /* #835313 Deep bronze shadow */
        case 'C': return 224; /* #77AFBB Bright Iskai teal glass */
        case 'T': return 225; /* #438F8F Mid teal glass */
        case 'E': return 226; /* #23676B Deep teal glass */
        default:  return 0;
    }
}

static inline void write_gto_cursor_16x16(CPU *c, uint32_t addr, int16_t xoff, int16_t yoff,
                                          const char *rows[16]) {
    if (addr + 26u + 256u >= c->mem_size) return;
    uint8_t *dst = c->mem + addr;
    memset(dst, 0, 26u + 256u);
    /* Native Albion 26-byte GTO header */
    dst[0] = 'I'; dst[1] = 'N'; dst[2] = 'F'; dst[3] = 'O';
    /* xoffset, yoffset, width=16, height=16 */
    dst[14] = (uint8_t)(xoff & 0xFF); dst[15] = (uint8_t)((xoff >> 8) & 0xFF);
    dst[16] = (uint8_t)(yoff & 0xFF); dst[17] = (uint8_t)((yoff >> 8) & 0xFF);
    dst[18] = 16; dst[19] = 0;
    dst[20] = 16; dst[21] = 0;
    dst[22] = 'B'; dst[23] = 'O'; dst[24] = 'D'; dst[25] = 'Y';

    uint8_t *pix = dst + 26;
    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 16; x++) {
            pix[y * 16 + x] = cursor_char_to_pal(rows[y][x]);
        }
    }
}

static inline void init_custom_gto_cursors(CPU *c) {
    /* 1. Speech Bubble Cursor (TALK) — warm ivory/silver bubble, 3 dots, down-left pointer */
    static const char *kTalk[16] = {
        "....KKKKKKKK....",
        "..KKWWIIIILLKK..",
        ".KWWIIIIIIIILLK.",
        ".KWIILIIIIIILLK.",
        "KWIILIIIIIIIILLK",
        "KWIIDDIIIDDIILLK",
        "KWIIDDIIIDDIILLK",
        "KWIIIIIIIIIIIMMK",
        "KLLLLIIIIIIIMMSK",
        ".KLLLLLLLLMMSSK.",
        ".KMMLLLLMMSSDDK.",
        "..KKMKKKSSDDKK..",
        "..KMLK.KKKKKK...",
        ".KMLK...........",
        ".KMK............",
        ".KK............."
    };

    /* 2. Grabbing Hand Cursor (USE / GRAB) — classic 1995 RPG gauntleted silver & gold hand */
    static const char *kGrab[16] = {
        ".....KK..KK.....",
        "....KWLKKWLK....",
        "..KKKWIKKWIKKK..",
        ".KWLKWIKKWIKWLK.",
        ".KWIKWIKKWIKWIK.",
        ".KWIKWIKKWIKWSK.",
        ".KWLKLLKKLLKMSK.",
        "..KLLLLLLLLMMK..",
        "KKKWWLLLLLLMMK..",
        "KWWIILLLLLLMMK..",
        ".KIIILLLLLMMDK..",
        "..KLLLLLLMMDDK..",
        "...KKGGGGYYKK...",
        "...KGGYYOOBRK...",
        "...KGYOOBBRRK...",
        "....KKKKKKKK...."
    };

    /* 3. Magnifying Glass Cursor (LOOK / EXAMINE) — silver rim, Iskai teal glass, gold handle */
    static const char *kLook[16] = {
        "...KKKKKK.......",
        "..KWWIILLKK.....",
        ".KWIKCCCTKKK....",
        "KWIKWWCCCCTMK...",
        "KWIKWCCCTTETK...",
        "KLIKCCCTTTEEK...",
        "KLLKCCTTEEEEK...",
        ".KLMKTEEEEEKK...",
        "..KMMKKKKKKGK...",
        "...KKKKKKKGYOK..",
        ".........KGYOBK.",
        "..........KOBRK.",
        "...........KBRRK",
        "............KRRK",
        ".............KK.",
        "................"
    };

    /* 4. Ornate Gold Key Cursor (ITEM / USE ITEM) — antique Albion gold key */
    static const char *kItem[16] = {
        ".........KKKK...",
        "........KGGYYK..",
        ".......KGYKKYOK.",
        ".......KGYKKOBK.",
        ".......KGOOOOBK.",
        "........KGYOBK..",
        ".......KGYOBK...",
        "......KGYOBK....",
        ".....KGYOBK.....",
        "....KGYOBK......",
        "...KGYOBK.......",
        "..KGYOBRK.......",
        ".KGYOBKBRK......",
        ".KGYK..KK.......",
        "..KK............",
        "................"
    };

    write_gto_cursor_16x16(c, GTO_CURSOR_TALK, -1, -15, kTalk);
    write_gto_cursor_16x16(c, GTO_CURSOR_GRAB, -6, -4,  kGrab);
    write_gto_cursor_16x16(c, GTO_CURSOR_LOOK, -5, -5,  kLook);
    write_gto_cursor_16x16(c, GTO_CURSOR_ITEM, -2, -13, kItem);
}

#endif /* ALBION_CUSTOM_CURSORS_H */
