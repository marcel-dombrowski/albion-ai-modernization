#include "dos.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>

#define MAX_DOS_FILES 128
#define PSP_LIN_ADDR  0x00001000u
#define ENV_LIN_ADDR  0x00001200u
#define PSP_SELECTOR  0x0190u
#define ENV_SELECTOR  0x0198u
#define CODE_SELECTOR 0x0180u
#define DATA_SELECTOR 0x0188u

/* Conventional low memory allocator (for INT 31h AX=0100h, 604 KiB below 640 KiB) */
#define LOW_MEM_START 0x00008000u
#define LOW_MEM_END   0x0009F000u

/* Extended DPMI memory allocator (for INT 31h AX=0501h / INT 21h AH=48h) */
#define EXT_MEM_START 0x00400000u
#define EXT_MEM_END   0x01780000u

typedef struct DosFile {
    bool in_use;
    bool is_iso;
    FILE *fp;
    const IsoFileEntry *iso;
    uint32_t iso_pos;
    char host_path[512];
} DosFile;

typedef struct MemBlock {
    bool in_use;
    uint32_t addr;
    uint32_t size;
    uint32_t handle;
} MemBlock;

typedef struct SelectorEntry {
    uint16_t sel;
    uint32_t base;
    uint32_t limit;
} SelectorEntry;

static char g_data_dir[512];
static char g_cwd[256] = "ALBION";
static uint8_t g_cur_drive = 2; /* C: */
static uint32_t g_dta_addr = PSP_LIN_ADDR + 0x80u;
static DosFile g_files[MAX_DOS_FILES];

static uint32_t g_low_bump = LOW_MEM_START;
static uint32_t g_ext_bump = EXT_MEM_START;
static MemBlock g_mem_blocks[256];
static uint32_t g_next_handle = 0x1000u;

static SelectorEntry g_selectors[256];
static int g_sel_count = 0;
static uint16_t g_next_sel = 0x0200u;

/* FindFirst / FindNext state */
static DIR *g_find_dir = NULL;
static char g_find_pattern[128];
static char g_find_dir_path[512];
static bool g_find_is_iso = false;
static int g_find_iso_idx = 0;

/* Start time for BIOS timer tick (18.2065 Hz at BDA 0x046C) */
static struct timeval g_start_tv;

/* Protected-mode interrupt vectors installed by guest (INT 21h AH=25h / DPMI 0205h) */
#define IRQ_RET_SENTINEL   0xFFFFFFFEu
#define IRQ_CHAIN_SENTINEL 0xFFFFFFFDu
static uint32_t g_pm_irq_vec[256];
static uint64_t g_last_irq0_us = 0;
static bool     g_dos_headless = false;

/* 8253/8254 PIT Channel 0 real-time pacing (base clock = 1,193,182 Hz) */
static uint16_t g_pit_reload = 0; /* 0 means 65536 (~18.2065 Hz) */
static bool     g_pit_hi_byte = false;
static uint8_t  g_pit_lo_latch = 0;
static int      g_speed_mode = 0; /* 0 = 1.0x, 1 = 1.5x, 2 = 2.0x */

void dos_set_headless(bool headless) { g_dos_headless = headless; }
void dos_set_speed_mode(int mode) { g_speed_mode = mode % 3; }

void pit_io_out8(uint16_t port, uint8_t val) {
    if (port == 0x43) {
        if ((val & 0xC0u) == 0) { /* Channel 0 */
            g_pit_hi_byte = false;
        }
    } else if (port == 0x40) {
        if (!g_pit_hi_byte) {
            g_pit_lo_latch = val;
            g_pit_hi_byte = true;
        } else {
            g_pit_reload = (uint16_t)g_pit_lo_latch | ((uint16_t)val << 8);
            g_pit_hi_byte = false;
            uint32_t div = g_pit_reload ? g_pit_reload : 65536u;
            fprintf(stderr, "[PIT] Channel 0 divisor=%u (%.2f Hz)\n", div, 1193182.0 / (double)div);
        }
    }
}

static uint64_t get_monotonic_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static uint32_t get_bios_ticks(void) {
    struct timeval now;
    gettimeofday(&now, NULL);
    double sec = (double)(now.tv_sec - g_start_tv.tv_sec) +
                 (double)(now.tv_usec - g_start_tv.tv_usec) * 1e-6;
    return (uint32_t)(sec * 18.2064819336);
}

static void add_selector(uint16_t sel, uint32_t base, uint32_t limit) {
    for (int i = 0; i < g_sel_count; i++) {
        if (g_selectors[i].sel == sel) {
            g_selectors[i].base = base;
            g_selectors[i].limit = limit;
            return;
        }
    }
    if (g_sel_count < 256) {
        g_selectors[g_sel_count].sel = sel;
        g_selectors[g_sel_count].base = base;
        g_selectors[g_sel_count].limit = limit;
        g_sel_count++;
    }
}

static uint32_t get_selector_base(uint16_t sel) {
    for (int i = 0; i < g_sel_count; i++) {
        if (g_selectors[i].sel == sel) return g_selectors[i].base;
    }
    if (sel < 0x1000u) return 0; /* flat or low */
    return 0;
}

static void write_guest_str(CPU *c, uint32_t addr, const char *s) {
    while (*s) mem_w8(c, addr++, (uint8_t)*s++);
    mem_w8(c, addr, 0);
}

static void read_guest_str(CPU *c, uint32_t addr, char *out, size_t max_len) {
    size_t i = 0;
    while (i + 1 < max_len) {
        uint8_t ch = mem_r8(c, addr + (uint32_t)i);
        out[i] = (char)ch;
        if (ch == 0) return;
        i++;
    }
    out[i] = '\0';
}

/* Case-insensitive host path resolver relative to g_data_dir */
static bool resolve_host_path(const char *dos_path, char *out, size_t out_sz, bool for_create) {
    const char *p = dos_path;
    /* Strip drive letter (C: or D:) */
    if (p[0] && p[1] == ':') {
        char drv = (char)toupper((unsigned char)p[0]);
        if (drv == 'D') return false; /* D: is CD-ROM (ISO9660) */
        p += 2;
    }
    while (*p == '\\' || *p == '/') p++;
    /* Strip leading ALBION\ if present */
    if (strncasecmp(p, "ALBION\\", 7) == 0 || strncasecmp(p, "ALBION/", 7) == 0) {
        p += 7;
    }

    char cur[512];
    snprintf(cur, sizeof(cur), "%s", g_data_dir);

    char rel[256];
    snprintf(rel, sizeof(rel), "%s", p);
    for (char *q = rel; *q; q++) if (*q == '\\') *q = '/';

    char *saveptr = NULL;
    char *tok = strtok_r(rel, "/", &saveptr);
    while (tok) {
        if (strcmp(tok, ".") == 0) {
            tok = strtok_r(NULL, "/", &saveptr);
            continue;
        }
        DIR *d = opendir(cur);
        char matched[256] = {0};
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (strcasecmp(de->d_name, tok) == 0) {
                    snprintf(matched, sizeof(matched), "%s", de->d_name);
                    break;
                }
            }
            closedir(d);
        }
        size_t clen = strlen(cur);
        if (matched[0]) {
            snprintf(cur + clen, sizeof(cur) - clen, "/%s", matched);
        } else if (for_create) {
            snprintf(cur + clen, sizeof(cur) - clen, "/%s", tok);
        } else {
            return false;
        }
        tok = strtok_r(NULL, "/", &saveptr);
    }

    snprintf(out, out_sz, "%s", cur);
    return true;
}

/* ---- Replacing a file safely, see dos.h ---- */

static struct {
    bool active;
    bool write_failed;
    char target[512];
    char temp[520];
} g_replace;

static bool is_file_open(const char *host_path) {
    for (int i = 5; i < MAX_DOS_FILES; i++) {
        if (g_files[i].in_use && g_files[i].fp && strcmp(g_files[i].host_path, host_path) == 0) return true;
    }
    return false;
}

void dos_replace_begin(const char *dos_path) {
    memset(&g_replace, 0, sizeof(g_replace));
    if (!resolve_host_path(dos_path, g_replace.target, sizeof(g_replace.target), true)) return;
    snprintf(g_replace.temp, sizeof(g_replace.temp), "%s.tmp", g_replace.target);
    unlink(g_replace.temp); /* left over if the port was killed while saving */
    g_replace.active = true;
}

static bool sync_path(const char *path, int flags) {
    int fd = open(path, flags);
    if (fd < 0) return false;
    bool ok = fsync(fd) == 0;
    close(fd);
    return ok;
}

bool dos_replace_end(bool keep) {
    if (!g_replace.active) return false;
    g_replace.active = false;
    struct stat st;
    bool ok = keep && !g_replace.write_failed && !is_file_open(g_replace.temp) &&
              stat(g_replace.temp, &st) == 0 && st.st_size > 0 && sync_path(g_replace.temp, O_RDONLY) &&
              rename(g_replace.temp, g_replace.target) == 0;
    if (!ok) {
        unlink(g_replace.temp);
        return false;
    }
    char *slash = strrchr(g_replace.target, '/');
    if (slash) {
        *slash = '\0';
        sync_path(g_replace.target, O_RDONLY | O_DIRECTORY);
    }
    return true;
}

/* resolve_host_path for the game's file functions: leads to the temporary file while one is replaced */
static bool resolve_game_path(const char *dos_path, char *out, size_t out_sz, bool for_create) {
    if (g_replace.active && resolve_host_path(dos_path, out, out_sz, true) &&
        strcmp(out, g_replace.target) == 0) {
        snprintf(out, out_sz, "%s", g_replace.temp);
        return for_create || access(out, F_OK) == 0;
    }
    return resolve_host_path(dos_path, out, out_sz, for_create);
}

static bool wild_match_ci(const char *pat, const char *str) {
    while (*pat) {
        if (*pat == '*') {
            pat++;
            if (!*pat) return true;
            while (*str) {
                if (wild_match_ci(pat, str)) return true;
                str++;
            }
            return false;
        }
        if (*pat == '?' || toupper((unsigned char)*pat) == toupper((unsigned char)*str)) {
            if (!*str) return false;
            pat++; str++;
        } else {
            return false;
        }
    }
    return *str == '\0';
}

/* Albion exits and is started again around the intro and credits videos, in the same process.
   Every start must see a freshly booted DOS, above all with all of its memory free again. */
static void reset_dos_state(void) {
    snprintf(g_cwd, sizeof(g_cwd), "ALBION");
    g_cur_drive = 2;
    g_dta_addr = PSP_LIN_ADDR + 0x80u;
    g_low_bump = LOW_MEM_START;
    g_ext_bump = EXT_MEM_START;
    memset(g_mem_blocks, 0, sizeof(g_mem_blocks));
    g_next_handle = 0x1000u;
    g_sel_count = 0;
    g_next_sel = 0x0200u;
    memset(g_pm_irq_vec, 0, sizeof(g_pm_irq_vec));
    g_last_irq0_us = 0;
    g_pit_reload = 0;
    g_pit_hi_byte = false;
}

void dos_init(CPU *c, const char *data_dir, const char *cmdline) {
    reset_dos_state();
    gettimeofday(&g_start_tv, NULL);
    snprintf(g_data_dir, sizeof(g_data_dir), "%s", data_dir);

    /* Mount game.gog ISO9660 if present */
    char gog_path[600];
    snprintf(gog_path, sizeof(gog_path), "%s/game.gog", data_dir);
    iso_mount(gog_path);

    /* Initialize selectors */
    add_selector(CODE_SELECTOR, 0, 0xFFFFFFFFu);
    add_selector(DATA_SELECTOR, 0, 0xFFFFFFFFu);
    add_selector(PSP_SELECTOR, PSP_LIN_ADDR, 0x0100u);
    add_selector(ENV_SELECTOR, ENV_LIN_ADDR, 0x0400u);

    c->cs = CODE_SELECTOR;
    c->ds = DATA_SELECTOR;
    c->es = PSP_SELECTOR; /* DOS/4GW passes PSP selector in ES at startup */
    c->ss = DATA_SELECTOR;
    c->fs = 0;
    c->gs = 0;

    /* Populate DOS Environment block at ENV_LIN_ADDR */
    uint32_t ep = ENV_LIN_ADDR;
    const char *envs[] = {
        "PATH=C:\\ALBION",
        "COMSPEC=C:\\COMMAND.COM",
        "TEMP=C:\\ALBION",
        "DOS4G=QUIET",
        NULL
    };
    for (int i = 0; envs[i]; i++) {
        size_t l = strlen(envs[i]);
        memcpy(c->mem + ep, envs[i], l + 1);
        ep += (uint32_t)(l + 1);
    }
    mem_w8(c, ep++, 0);
    mem_w16(c, ep, 1); ep += 2;
    write_guest_str(c, ep, "C:\\ALBION\\MAIN.EXE");

    /* Populate DOS PSP at PSP_LIN_ADDR */
    mem_w8(c, PSP_LIN_ADDR + 0x00u, 0xCD);
    mem_w8(c, PSP_LIN_ADDR + 0x01u, 0x20);
    mem_w16(c, PSP_LIN_ADDR + 0x02u, 0x9FFFu);
    mem_w16(c, PSP_LIN_ADDR + 0x2Cu, ENV_SELECTOR);
    size_t clen = cmdline ? strlen(cmdline) : 0;
    if (clen > 125) clen = 125;
    mem_w8(c, PSP_LIN_ADDR + 0x80u, (uint8_t)clen);
    if (clen > 0) memcpy(c->mem + PSP_LIN_ADDR + 0x81u, cmdline, clen);
    mem_w8(c, PSP_LIN_ADDR + 0x81u + (uint32_t)clen, '\r');

    /* Initialize BIOS Data Area (BDA 0x0400..0x04FF) */
    mem_w16(c, 0x0410u, 0x0021u); /* Equipment list (VGA + FPU) */
    mem_w16(c, 0x0413u, 640u);    /* Conventional memory KB */
    mem_w8(c,  0x0449u, 0x03u);   /* Video mode 3 (80x25 text) */
    mem_w16(c, 0x044Au, 80u);     /* Columns */
    mem_w16(c, 0x0463u, 0x03D4u); /* CRTC base port */
    mem_w32(c, 0x046Cu, 0u);      /* Timer ticks */

    /* Standard handles 0..4 reserved */
    memset(g_files, 0, sizeof(g_files));
    for (int i = 0; i < 5; i++) g_files[i].in_use = true;
}

void dos_shutdown(void) {
    dos_replace_end(false);
    for (int i = 5; i < MAX_DOS_FILES; i++) {
        if (g_files[i].in_use && g_files[i].fp) {
            fclose(g_files[i].fp);
            g_files[i].fp = NULL;
        }
        g_files[i].in_use = false;
    }
    if (g_find_dir) { closedir(g_find_dir); g_find_dir = NULL; }
    iso_unmount();
}

static int alloc_dos_handle(void) {
    for (int i = 5; i < MAX_DOS_FILES; i++) {
        if (!g_files[i].in_use) {
            memset(&g_files[i], 0, sizeof(DosFile));
            g_files[i].in_use = true;
            return i;
        }
    }
    return -1;
}

static void write_dta_entry(CPU *c, const char *name, uint32_t size, uint8_t attr) {
    uint32_t dta = g_dta_addr;
    mem_w8(c, dta + 0x15u, attr);
    mem_w16(c, dta + 0x16u, 0);
    mem_w16(c, dta + 0x18u, 0x2021u);
    mem_w32(c, dta + 0x1Au, size);
    char upper[13];
    size_t i = 0;
    for (; name[i] && i < 12; i++) upper[i] = (char)toupper((unsigned char)name[i]);
    upper[i] = '\0';
    write_guest_str(c, dta + 0x1Eu, upper);
}

static void dos_int21(CPU *c, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx,
                      uint32_t *esi, uint32_t *edi, uint16_t *ds, uint16_t *es, uint32_t *eflags) {
    (void)esi; (void)edi; (void)es;
    uint8_t ah = (uint8_t)((*eax >> 8) & 0xFFu);
    uint8_t al = (uint8_t)(*eax & 0xFFu);
    uint32_t ds_base = get_selector_base(*ds);

    *eflags &= ~FLAG_CF;

    switch (ah) {
        case 0x02: /* Write char to stdout */
            fputc((int)(*edx & 0xFFu), stdout);
            fflush(stdout);
            break;
        case 0x06: /* Direct console I/O */
            if ((*edx & 0xFFu) == 0xFFu) {
                *eflags |= FLAG_ZF;
                *eax &= ~0xFFu;
            } else {
                fputc((int)(*edx & 0xFFu), stdout);
            }
            break;
        case 0x09: { /* Print $-terminated string */
            uint32_t p = ds_base + *edx;
            for (int i = 0; i < 4096; i++) {
                uint8_t ch = mem_r8(c, p + (uint32_t)i);
                if (ch == '$') break;
                fputc(ch, stdout);
            }
            fflush(stdout);
            break;
        }
        case 0x0E: /* Select default drive */
            g_cur_drive = (uint8_t)(*edx & 0xFFu);
            *eax = (*eax & ~0xFFu) | 4u; /* 4 logical drives (A..D) */
            break;
        case 0x19: /* Get current default drive */
            *eax = (*eax & ~0xFFu) | g_cur_drive;
            break;
        case 0x1A: /* Set DTA */
            g_dta_addr = ds_base + *edx;
            break;
        case 0x25: /* Set interrupt vector */
            g_pm_irq_vec[al] = *edx;
            fprintf(stderr, "[DOS] Set IRQ/INT vector 0x%02X -> %04X:%08X\n", al, *ds, *edx);
            break;
        case 0x2A: { /* Get system date */
            time_t t = time(NULL);
            struct tm *tm = localtime(&t);
            *ecx = (uint32_t)(tm->tm_year + 1900);
            *edx = (uint32_t)(((tm->tm_mon + 1) << 8) | tm->tm_mday);
            *eax = (*eax & ~0xFFu) | (uint32_t)tm->tm_wday;
            break;
        }
        case 0x2C: { /* Get system time */
            struct timeval tv;
            gettimeofday(&tv, NULL);
            struct tm *tm = localtime(&tv.tv_sec);
            *ecx = (uint32_t)((tm->tm_hour << 8) | tm->tm_min);
            *edx = (uint32_t)((tm->tm_sec << 8) | (tv.tv_usec / 10000));
            break;
        }
        case 0x2F: /* Get DTA */
            *ebx = g_dta_addr;
            *es = DATA_SELECTOR;
            break;
        case 0x30: /* Get DOS version */
            *eax = 0x0005u; /* DOS 5.0 */
            *ebx = 0;
            *ecx = 0;
            break;
        case 0x35: /* Get interrupt vector */
            *ebx = g_pm_irq_vec[al] ? g_pm_irq_vec[al] : IRQ_CHAIN_SENTINEL;
            *es = CODE_SELECTOR;
            break;
        case 0x36: /* Get free disk space */
            *eax = 64u;     /* sectors per cluster */
            *ebx = 32768u;  /* available clusters */
            *ecx = 512u;    /* bytes per sector */
            *edx = 65535u;  /* total clusters */
            break;
        case 0x3B: { /* Change directory */
            char path[256];
            read_guest_str(c, ds_base + *edx, path, sizeof(path));
            if (path[0] == '\\' || path[0] == '/') {
                snprintf(g_cwd, sizeof(g_cwd), "%s", path + 1);
            } else if (path[0]) {
                snprintf(g_cwd, sizeof(g_cwd), "%s", path);
            }
            break;
        }
        case 0x3C: { /* Create / truncate file */
            char dpath[256], hpath[512];
            read_guest_str(c, ds_base + *edx, dpath, sizeof(dpath));
            if (!resolve_game_path(dpath, hpath, sizeof(hpath), true)) {
                *eflags |= FLAG_CF;
                *eax = 3u;
                break;
            }
            FILE *fp = fopen(hpath, "w+b");
            if (!fp) {
                *eflags |= FLAG_CF;
                *eax = 5u;
                break;
            }
            int h = alloc_dos_handle();
            if (h < 0) { fclose(fp); *eflags |= FLAG_CF; *eax = 4u; break; }
            g_files[h].fp = fp;
            g_files[h].is_iso = false;
            snprintf(g_files[h].host_path, sizeof(g_files[h].host_path), "%s", hpath);
            *eax = (uint32_t)h;
            break;
        }
        case 0x3D: { /* Open existing file */
            char dpath[256], hpath[512];
            read_guest_str(c, ds_base + *edx, dpath, sizeof(dpath));
            int mode = al & 3;
            const char *fmode = (mode == 0) ? "rb" : ((mode == 1) ? "r+b" : "r+b");

            /* Try host directory first (unless explicitly D:) */
            if (resolve_game_path(dpath, hpath, sizeof(hpath), false)) {
                FILE *fp = fopen(hpath, fmode);
                if (!fp && mode != 0) fp = fopen(hpath, "rb");
                if (fp) {
                    int h = alloc_dos_handle();
                    if (h < 0) { fclose(fp); *eflags |= FLAG_CF; *eax = 4u; break; }
                    g_files[h].fp = fp;
                    g_files[h].is_iso = false;
                    snprintf(g_files[h].host_path, sizeof(g_files[h].host_path), "%s", hpath);
                    *eax = (uint32_t)h;
                    break;
                }
            }
            /* Fallback: ISO9660 virtual CD (game.gog) */
            const IsoFileEntry *ie = iso_find(dpath);
            if (ie && !ie->is_dir) {
                int h = alloc_dos_handle();
                if (h < 0) { *eflags |= FLAG_CF; *eax = 4u; break; }
                g_files[h].is_iso = true;
                g_files[h].iso = ie;
                g_files[h].iso_pos = 0;
                *eax = (uint32_t)h;
                break;
            }
            *eflags |= FLAG_CF;
            *eax = 2u; /* File not found */
            break;
        }
        case 0x3E: { /* Close file */
            int h = (int)(*ebx & 0xFFFFu);
            if (h >= 5 && h < MAX_DOS_FILES && g_files[h].in_use) {
                if (g_files[h].fp) fclose(g_files[h].fp);
                g_files[h].fp = NULL;
                g_files[h].iso = NULL;
                g_files[h].in_use = false;
            }
            break;
        }
        case 0x3F: { /* Read file */
            int h = (int)(*ebx & 0xFFFFu);
            uint32_t cnt = *ecx;
            uint32_t dst = ds_base + *edx;
            if (h < 5) { *eax = 0; break; }
            if (h >= MAX_DOS_FILES || !g_files[h].in_use) {
                *eflags |= FLAG_CF; *eax = 6u; break;
            }
            if (dst + cnt > c->mem_size) cnt = c->mem_size - dst;
            if (g_files[h].is_iso) {
                size_t n = iso_read(g_files[h].iso, g_files[h].iso_pos, c->mem + dst, cnt);
                g_files[h].iso_pos += (uint32_t)n;
                *eax = (uint32_t)n;
            } else {
                size_t n = fread(c->mem + dst, 1, cnt, g_files[h].fp);
                *eax = (uint32_t)n;
            }
            break;
        }
        case 0x40: { /* Write file */
            int h = (int)(*ebx & 0xFFFFu);
            uint32_t cnt = *ecx;
            uint32_t src = ds_base + *edx;
            if (src + cnt > c->mem_size) cnt = c->mem_size - src;
            if (h == 1 || h == 2) {
                fwrite(c->mem + src, 1, cnt, h == 1 ? stdout : stderr);
                fflush(h == 1 ? stdout : stderr);
                *eax = cnt;
                break;
            }
            if (h < 5 || h >= MAX_DOS_FILES || !g_files[h].in_use || g_files[h].is_iso || !g_files[h].fp) {
                *eflags |= FLAG_CF; *eax = 6u; break;
            }
            if (cnt == 0) { /* DOS cuts the file off here; the game empties old saves this way */
                fflush(g_files[h].fp);
                if (ftruncate(fileno(g_files[h].fp), ftell(g_files[h].fp)) != 0) { *eflags |= FLAG_CF; *eax = 5u; break; }
                *eax = 0;
                break;
            }
            size_t n = fwrite(c->mem + src, 1, cnt, g_files[h].fp);
            if (fflush(g_files[h].fp) != 0) n = 0;
            if (n != cnt && g_replace.active && strcmp(g_files[h].host_path, g_replace.temp) == 0) {
                g_replace.write_failed = true;
            }
            *eax = (uint32_t)n;
            break;
        }
        case 0x41: { /* Delete file */
            char dpath[256], hpath[512];
            read_guest_str(c, ds_base + *edx, dpath, sizeof(dpath));
            if (resolve_game_path(dpath, hpath, sizeof(hpath), false) && unlink(hpath) == 0) {
                *eax = 0;
            } else {
                *eflags |= FLAG_CF; *eax = 2u;
            }
            break;
        }
        case 0x42: { /* Seek */
            int h = (int)(*ebx & 0xFFFFu);
            int32_t off = (int32_t)(((*ecx & 0xFFFFu) << 16) | (*edx & 0xFFFFu));
            if (h < 5 || h >= MAX_DOS_FILES || !g_files[h].in_use) {
                *eflags |= FLAG_CF; *eax = 6u; break;
            }
            uint32_t newpos = 0;
            if (g_files[h].is_iso) {
                int64_t p = 0;
                if (al == 0) p = off;
                else if (al == 1) p = (int64_t)g_files[h].iso_pos + off;
                else if (al == 2) p = (int64_t)g_files[h].iso->size + off;
                if (p < 0) p = 0;
                g_files[h].iso_pos = (uint32_t)p;
                newpos = g_files[h].iso_pos;
            } else {
                int whence = (al == 0) ? SEEK_SET : ((al == 1) ? SEEK_CUR : SEEK_END);
                fseek(g_files[h].fp, off, whence);
                long p = ftell(g_files[h].fp);
                newpos = (p < 0) ? 0u : (uint32_t)p;
            }
            *edx = (newpos >> 16) & 0xFFFFu;
            *eax = newpos & 0xFFFFu;
            break;
        }
        case 0x43: { /* Get/Set file attributes */
            char dpath[256], hpath[512];
            read_guest_str(c, ds_base + *edx, dpath, sizeof(dpath));
            if (al == 0) {
                struct stat st;
                if (resolve_host_path(dpath, hpath, sizeof(hpath), false) && stat(hpath, &st) == 0) {
                    *ecx = S_ISDIR(st.st_mode) ? 0x10u : 0x20u;
                } else {
                    const IsoFileEntry *ie = iso_find(dpath);
                    if (ie) *ecx = ie->is_dir ? 0x10u : 0x01u;
                    else { *eflags |= FLAG_CF; *eax = 2u; }
                }
            }
            break;
        }
        case 0x44: { /* IOCTL */
            if (al == 0x00) {
                int h = (int)(*ebx & 0xFFFFu);
                *edx = (h < 5) ? 0x0080u : 0x0000u; /* char device vs file */
            } else if (al == 0x08) {
                *eax = 1u; /* fixed disk */
            }
            break;
        }
        case 0x47: { /* Get current directory */
            write_guest_str(c, ds_base + *esi, g_cwd);
            *eax = 0x0100u;
            break;
        }
        case 0x48: { /* Allocate memory (paragraphs) */
            uint32_t bytes = (*ebx & 0xFFFFu) * 16u;
            uint32_t addr = (g_ext_bump + 15u) & ~15u;
            if (bytes > 0 && addr + bytes <= EXT_MEM_END) {
                g_ext_bump = addr + bytes;
                *eax = addr >> 4;
            } else {
                uint32_t avail = (EXT_MEM_END > addr) ? ((EXT_MEM_END - addr) >> 4) : 0u;
                if (avail > 0xFFFFu) avail = 0xFFFFu;
                *eflags |= FLAG_CF; *eax = 8u; *ebx = avail;
                fprintf(stderr, "[DOS] AH=48h alloc %u bytes failed (avail para=%u)\n", bytes, avail);
            }
            break;
        }
        case 0x49: /* Free memory */
        case 0x4A: /* Resize memory */
            break;
        case 0x4C: /* Exit */
            c->exit_code = (int)al;
            c->running = false;
            fprintf(stderr, "[DOS] Program exited with code %d\n", c->exit_code);
            break;
        case 0x4E: { /* FindFirst */
            char dpath[256];
            read_guest_str(c, ds_base + *edx, dpath, sizeof(dpath));
            if (g_find_dir) { closedir(g_find_dir); g_find_dir = NULL; }

            /* Split dir and pattern */
            char dir_part[256] = {0};
            const char *last_sep = strrchr(dpath, '\\');
            if (!last_sep) last_sep = strrchr(dpath, '/');
            if (last_sep) {
                size_t l = (size_t)(last_sep - dpath);
                if (l >= sizeof(dir_part)) l = sizeof(dir_part) - 1;
                memcpy(dir_part, dpath, l);
                dir_part[l] = '\0';
                snprintf(g_find_pattern, sizeof(g_find_pattern), "%s", last_sep + 1);
            } else {
                snprintf(g_find_pattern, sizeof(g_find_pattern), "%s", dpath);
            }

            if (toupper((unsigned char)dpath[0]) == 'D' && dpath[1] == ':') {
                g_find_is_iso = true;
                snprintf(g_find_dir_path, sizeof(g_find_dir_path), "%s", dir_part);
                IsoFileEntry e;
                int next = iso_find_matching(g_find_dir_path, g_find_pattern, 0, &e);
                if (next < 0) { *eflags |= FLAG_CF; *eax = 18u; break; }
                g_find_iso_idx = next;
                const char *base = strrchr(e.path, '/');
                write_dta_entry(c, base ? base + 1 : e.path, e.size, e.is_dir ? 0x10u : 0x01u);
                *eax = 0;
                break;
            }

            g_find_is_iso = false;
            if (!resolve_host_path(dir_part, g_find_dir_path, sizeof(g_find_dir_path), false)) {
                snprintf(g_find_dir_path, sizeof(g_find_dir_path), "%s", g_data_dir);
            }
            g_find_dir = opendir(g_find_dir_path);
            if (!g_find_dir) { *eflags |= FLAG_CF; *eax = 18u; break; }
            /* Fall through to find first match */
            struct dirent *de;
            bool found = false;
            while ((de = readdir(g_find_dir)) != NULL) {
                if (de->d_name[0] == '.') continue;
                if (wild_match_ci(g_find_pattern, de->d_name)) {
                    char full[600];
                    snprintf(full, sizeof(full), "%s/%s", g_find_dir_path, de->d_name);
                    struct stat st;
                    uint32_t sz = (stat(full, &st) == 0) ? (uint32_t)st.st_size : 0u;
                    write_dta_entry(c, de->d_name, sz, S_ISDIR(st.st_mode) ? 0x10u : 0x20u);
                    found = true;
                    break;
                }
            }
            if (!found) { *eflags |= FLAG_CF; *eax = 18u; }
            else *eax = 0;
            break;
        }
        case 0x4F: { /* FindNext */
            if (g_find_is_iso) {
                IsoFileEntry e;
                int next = iso_find_matching(g_find_dir_path, g_find_pattern, g_find_iso_idx, &e);
                if (next < 0) { *eflags |= FLAG_CF; *eax = 18u; break; }
                g_find_iso_idx = next;
                const char *base = strrchr(e.path, '/');
                write_dta_entry(c, base ? base + 1 : e.path, e.size, e.is_dir ? 0x10u : 0x01u);
                *eax = 0;
                break;
            }
            if (!g_find_dir) { *eflags |= FLAG_CF; *eax = 18u; break; }
            struct dirent *de;
            bool found = false;
            while ((de = readdir(g_find_dir)) != NULL) {
                if (de->d_name[0] == '.') continue;
                if (wild_match_ci(g_find_pattern, de->d_name)) {
                    char full[600];
                    snprintf(full, sizeof(full), "%s/%s", g_find_dir_path, de->d_name);
                    struct stat st;
                    uint32_t sz = (stat(full, &st) == 0) ? (uint32_t)st.st_size : 0u;
                    write_dta_entry(c, de->d_name, sz, S_ISDIR(st.st_mode) ? 0x10u : 0x20u);
                    found = true;
                    break;
                }
            }
            if (!found) { *eflags |= FLAG_CF; *eax = 18u; }
            else *eax = 0;
            break;
        }
        case 0x51:
        case 0x62: /* Get PSP selector */
            *ebx = PSP_SELECTOR;
            break;
        case 0x56: { /* Rename file */
            char oldp[256], newp[256], hold[512], hnew[512];
            read_guest_str(c, ds_base + *edx, oldp, sizeof(oldp));
            read_guest_str(c, get_selector_base(*es) + *edi, newp, sizeof(newp));
            if (resolve_host_path(oldp, hold, sizeof(hold), false) &&
                resolve_host_path(newp, hnew, sizeof(hnew), true) &&
                rename(hold, hnew) == 0) {
                *eax = 0;
            } else {
                *eflags |= FLAG_CF; *eax = 2u;
            }
            break;
        }
        default:
            /* Many benign DOS queries (country info, verify flag, etc.) */
            break;
    }
}

static void mscdex_int2f(CPU *c, uint32_t *eax, uint32_t *ebx, uint32_t *ecx,
                         uint32_t *es_base, uint32_t *eflags) {
    (void)c; (void)eflags;
    uint16_t ax = (uint16_t)(*eax & 0xFFFFu);
    switch (ax) {
        case 0x1500: /* Get number of CD-ROM drive letters */
            *ebx = 1u; /* 1 CD-ROM drive */
            *ecx = 3u; /* Starting at D: (0=A, 1=B, 2=C, 3=D) */
            break;
        case 0x150B: /* CD-ROM drive check (CX = drive) */
            if ((*ecx & 0xFFFFu) == 3u) {
                *eax = 0xFFFFu;
                *ebx = 0xADADu;
            } else {
                *eax = 0;
                *ebx = 0xADADu;
            }
            break;
        case 0x150C: /* MSCDEX version */
            *ebx = 0x0215u; /* 2.21 */
            break;
        case 0x150D: /* Get CD-ROM drive letters */
            mem_w8(c, *es_base + (*ebx & 0xFFFFu), 3u); /* D: */
            break;
        case 0x1680: /* Release current VM time slice */
            usleep(1000);
            *eax &= ~0xFFu;
            break;
        default:
            break;
    }
}

/* DPMI INT 31h */
static void dpmi_int31(CPU *c) {
    uint16_t ax = get_r16(c, REG_EAX);
    c->eflags &= ~FLAG_CF;

    switch (ax) {
        case 0x0000: { /* Allocate LDT descriptors */
            uint16_t cnt = get_r16(c, REG_ECX);
            uint16_t base_sel = g_next_sel;
            for (uint16_t i = 0; i < cnt; i++) {
                add_selector((uint16_t)(base_sel + i * 8u), 0, 0xFFFFFFFFu);
            }
            g_next_sel = (uint16_t)(g_next_sel + cnt * 8u);
            set_r16(c, REG_EAX, base_sel);
            break;
        }
        case 0x0001: /* Free LDT descriptor */
            break;
        case 0x0002: { /* Segment to descriptor */
            uint16_t seg = get_r16(c, REG_EBX);
            uint16_t sel = g_next_sel;
            g_next_sel += 8u;
            add_selector(sel, (uint32_t)seg << 4, 0xFFFFu);
            set_r16(c, REG_EAX, sel);
            break;
        }
        case 0x0003: /* Get selector increment */
            set_r16(c, REG_EAX, 8u);
            break;
        case 0x0006: { /* Get segment base address */
            uint32_t base = get_selector_base(get_r16(c, REG_EBX));
            set_r16(c, REG_ECX, (uint16_t)(base >> 16));
            set_r16(c, REG_EDX, (uint16_t)(base & 0xFFFFu));
            break;
        }
        case 0x0007: { /* Set segment base address */
            uint32_t base = ((uint32_t)get_r16(c, REG_ECX) << 16) | get_r16(c, REG_EDX);
            add_selector(get_r16(c, REG_EBX), base, 0xFFFFFFFFu);
            break;
        }
        case 0x0008: /* Set segment limit */
        case 0x0009: /* Set descriptor access rights */
            break;
        case 0x0100: { /* Allocate DOS memory block (BX = paragraphs) */
            uint32_t req_para = get_r16(c, REG_EBX);
            uint32_t bytes = req_para * 16u;
            uint32_t addr = (g_low_bump + 15u) & ~15u;
            if (addr + bytes > LOW_MEM_END) {
                if (g_low_bump < 0xD1000u && bytes <= (0xDF000u - 0xD1000u)) {
                    g_low_bump = 0xD1000u;
                    addr = g_low_bump;
                } else {
                    uint32_t avail = (LOW_MEM_END > addr) ? ((LOW_MEM_END - addr) >> 4) : 0u;
                    c->eflags |= FLAG_CF;
                    set_r16(c, REG_EAX, 8u);
                    set_r16(c, REG_EBX, (uint16_t)avail);
                    fprintf(stderr, "[DPMI] 0100h alloc %u bytes failed -> avail para=0x%X\n", bytes, avail);
                    break;
                }
            }
            g_low_bump = addr + bytes;
            memset(c->mem + addr, 0, bytes);
            uint16_t sel = g_next_sel;
            g_next_sel += 8u;
            add_selector(sel, addr, bytes);
            set_r16(c, REG_EAX, (uint16_t)(addr >> 4));
            set_r16(c, REG_EDX, sel);
            break;
        }
        case 0x0101: /* Free DOS memory block */
            break;
        case 0x0200: /* Get RM interrupt vector */
            set_r16(c, REG_ECX, 0);
            set_r16(c, REG_EDX, 0);
            break;
        case 0x0201: /* Set RM interrupt vector */
            break;
        case 0x0204: { /* Get PM interrupt vector */
            uint8_t v = get_r8(c, REG_EBX);
            set_r16(c, REG_ECX, CODE_SELECTOR);
            c->r[REG_EDX] = g_pm_irq_vec[v] ? g_pm_irq_vec[v] : IRQ_CHAIN_SENTINEL;
            break;
        }
        case 0x0205: { /* Set PM interrupt vector */
            uint8_t v = get_r8(c, REG_EBX);
            g_pm_irq_vec[v] = c->r[REG_EDX];
            fprintf(stderr, "[DPMI] Set PM INT vector 0x%02X -> %04X:%08X\n",
                    v, get_r16(c, REG_ECX), c->r[REG_EDX]);
            break;
        }
        case 0x0300: { /* Simulate Real-Mode Interrupt */
            uint8_t intno = get_r8(c, REG_EBX);
            uint32_t rmcs = get_selector_base(c->es) + c->r[REG_EDI];
            uint32_t r_edi = mem_r32(c, rmcs + 0x00u);
            uint32_t r_esi = mem_r32(c, rmcs + 0x04u);
            uint32_t r_ebx = mem_r32(c, rmcs + 0x10u);
            uint32_t r_edx = mem_r32(c, rmcs + 0x14u);
            uint32_t r_ecx = mem_r32(c, rmcs + 0x18u);
            uint32_t r_eax = mem_r32(c, rmcs + 0x1Cu);
            uint32_t r_fl  = mem_r16(c, rmcs + 0x20u);
            uint16_t r_es  = mem_r16(c, rmcs + 0x22u);
            uint16_t r_ds  = mem_r16(c, rmcs + 0x24u);

            if (intno == 0x10) {
                video_int10(c, &r_eax, &r_ebx, &r_ecx, &r_edx, &r_esi, &r_edi, &r_es, &r_fl);
            } else if (intno == 0x33) {
                mouse_int33(c, &r_eax, &r_ebx, &r_ecx, &r_edx);
            } else if (intno == 0x2F) {
                uint32_t esb = (uint32_t)r_es << 4;
                mscdex_int2f(c, &r_eax, &r_ebx, &r_ecx, &esb, &r_fl);
            } else if (intno == 0x16) {
                kbd_int16(c, &r_eax, &r_fl);
            } else if (intno == 0x21) {
                uint16_t tmp_ds = g_next_sel;
                uint16_t tmp_es = (uint16_t)(g_next_sel + 8u);
                add_selector(tmp_ds, (uint32_t)r_ds << 4, 0xFFFFu);
                add_selector(tmp_es, (uint32_t)r_es << 4, 0xFFFFu);
                dos_int21(c, &r_eax, &r_ebx, &r_ecx, &r_edx, &r_esi, &r_edi, &tmp_ds, &tmp_es, &r_fl);
            } else if (intno == 0x1A) {
                if (((r_eax >> 8) & 0xFFu) == 0x00) {
                    uint32_t ticks = get_bios_ticks();
                    r_ecx = (ticks >> 16) & 0xFFFFu;
                    r_edx = ticks & 0xFFFFu;
                    r_eax &= ~0xFFu;
                }
            }

            mem_w32(c, rmcs + 0x00u, r_edi);
            mem_w32(c, rmcs + 0x04u, r_esi);
            mem_w32(c, rmcs + 0x10u, r_ebx);
            mem_w32(c, rmcs + 0x14u, r_edx);
            mem_w32(c, rmcs + 0x18u, r_ecx);
            mem_w32(c, rmcs + 0x1Cu, r_eax);
            mem_w16(c, rmcs + 0x20u, (uint16_t)r_fl);
            mem_w16(c, rmcs + 0x22u, r_es);
            mem_w16(c, rmcs + 0x24u, r_ds);
            break;
        }
        case 0x0400: /* Get DPMI version */
            set_r16(c, REG_EAX, 0x005Au); /* DPMI 0.90 */
            set_r16(c, REG_EBX, 0x0005u);
            set_r8(c, REG_ECX, 0x03u);    /* 386 */
            set_r16(c, REG_EDX, 0x0870u);
            break;
        case 0x0500: { /* Get Free Memory Information */
            uint32_t buf = get_selector_base(c->es) + c->r[REG_EDI];
            uint32_t free_bytes = (EXT_MEM_END > g_ext_bump) ? (EXT_MEM_END - g_ext_bump) : 0u;
            uint32_t pages = free_bytes / 4096u;
            mem_w32(c, buf + 0x00u, free_bytes);
            mem_w32(c, buf + 0x04u, pages);
            mem_w32(c, buf + 0x08u, pages);
            mem_w32(c, buf + 0x0Cu, pages);
            mem_w32(c, buf + 0x10u, pages);
            mem_w32(c, buf + 0x14u, pages);
            mem_w32(c, buf + 0x18u, pages);
            mem_w32(c, buf + 0x1Cu, pages);
            mem_w32(c, buf + 0x20u, 0xFFFFFFFFu);
            break;
        }
        case 0x0501: { /* Allocate Memory Block (BX:CX = size) */
            uint32_t size = ((uint32_t)get_r16(c, REG_EBX) << 16) | get_r16(c, REG_ECX);
            uint32_t addr = (g_ext_bump + 4095u) & ~4095u;
            if (addr + size > EXT_MEM_END) {
                fprintf(stderr, "[DPMI] 0501h alloc %u bytes failed (avail=%u)\n",
                        size, EXT_MEM_END > addr ? EXT_MEM_END - addr : 0u);
                c->eflags |= FLAG_CF;
                set_r16(c, REG_EAX, 0x8013u);
                break;
            }
            g_ext_bump = addr + size;
            uint32_t handle = g_next_handle++;
            for (int i = 0; i < 256; i++) {
                if (!g_mem_blocks[i].in_use) {
                    g_mem_blocks[i].in_use = true;
                    g_mem_blocks[i].addr = addr;
                    g_mem_blocks[i].size = size;
                    g_mem_blocks[i].handle = handle;
                    break;
                }
            }
            set_r16(c, REG_EBX, (uint16_t)(addr >> 16));
            set_r16(c, REG_ECX, (uint16_t)(addr & 0xFFFFu));
            set_r16(c, REG_ESI, (uint16_t)(handle >> 16));
            set_r16(c, REG_EDI, (uint16_t)(handle & 0xFFFFu));
            break;
        }
        case 0x0502: /* Free Memory Block */
            break;
        case 0x0600: /* Lock linear region */
        case 0x0601: /* Unlock linear region */
            break;
        case 0x0800: { /* Physical address mapping */
            uint32_t phys = ((uint32_t)get_r16(c, REG_EBX) << 16) | get_r16(c, REG_ECX);
            set_r16(c, REG_EBX, (uint16_t)(phys >> 16));
            set_r16(c, REG_ECX, (uint16_t)(phys & 0xFFFFu));
            break;
        }
        default:
            break;
    }
}

void cpu_int(CPU *c, uint8_t intno) {
    /* Keep BDA timer tick updated */
    mem_w32(c, 0x046Cu, get_bios_ticks());

    switch (intno) {
        case 0x10:
            video_int10(c, &c->r[REG_EAX], &c->r[REG_EBX], &c->r[REG_ECX],
                        &c->r[REG_EDX], &c->r[REG_ESI], &c->r[REG_EDI], &c->es, &c->eflags);
            break;
        case 0x16:
            kbd_int16(c, &c->r[REG_EAX], &c->eflags);
            break;
        case 0x1A:
            if (get_r8(c, 4) == 0x00) { /* AH=00: Get system timer */
                uint32_t ticks = get_bios_ticks();
                set_r16(c, REG_ECX, (uint16_t)(ticks >> 16));
                set_r16(c, REG_EDX, (uint16_t)(ticks & 0xFFFFu));
                set_r8(c, REG_EAX, 0);
            }
            break;
        case 0x21:
            dos_int21(c, &c->r[REG_EAX], &c->r[REG_EBX], &c->r[REG_ECX], &c->r[REG_EDX],
                      &c->r[REG_ESI], &c->r[REG_EDI], &c->ds, &c->es, &c->eflags);
            break;
        case 0x2F: {
            uint32_t esb = get_selector_base(c->es);
            mscdex_int2f(c, &c->r[REG_EAX], &c->r[REG_EBX], &c->r[REG_ECX], &esb, &c->eflags);
            break;
        }
        case 0x31:
            dpmi_int31(c);
            break;
        case 0x33:
            mouse_int33(c, &c->r[REG_EAX], &c->r[REG_EBX], &c->r[REG_ECX], &c->r[REG_EDX]);
            break;
        default:
            break;
    }
}

void cpu_invoke_irq(CPU *c, uint8_t vec) {
    uint32_t handler = g_pm_irq_vec[vec];
    if (!handler || handler == IRQ_CHAIN_SENTINEL || c->in_irq) return;
    if (!(c->eflags & FLAG_IF)) return;

    c->in_irq = true;
    uint32_t saved_eip = c->eip;
    uint32_t saved_eflags = c->eflags;

    /* Push 32-bit interrupt frame: EFLAGS, CS, EIP=sentinel */
    push32(c, c->eflags);
    push32(c, c->cs);
    push32(c, IRQ_RET_SENTINEL);
    c->eflags &= ~FLAG_IF;
    c->eip = handler;

    for (int guard = 0; guard < 20000 && c->running; guard++) {
        if (c->eip == IRQ_RET_SENTINEL) break;
        if (c->eip == IRQ_CHAIN_SENTINEL) {
            /* Chained to default BIOS ISR: execute IRETD */
            c->eip = pop32(c);
            c->cs = (uint16_t)pop32(c);
            c->eflags = pop32(c);
            if (c->eip == IRQ_RET_SENTINEL) break;
            continue;
        }
        cpu_dispatch(c);
    }

    c->eip = saved_eip;
    c->eflags = saved_eflags;
    c->in_irq = false;
}

void cpu_invoke_far_cb(CPU *c, uint32_t addr, uint32_t eax, uint32_t ebx,
                       uint32_t ecx, uint32_t edx, uint32_t esi, uint32_t edi) {
    if (!addr || c->in_irq) return;
    c->in_irq = true;

    uint32_t saved_r[8];
    memcpy(saved_r, c->r, sizeof(saved_r));
    uint32_t saved_eip = c->eip;
    uint32_t saved_eflags = c->eflags;
    uint16_t saved_cs = c->cs, saved_ds = c->ds, saved_es = c->es, saved_ss = c->ss;

    /* 32-bit far call frame for RETF: push CS, push EIP=sentinel */
    push32(c, c->cs);
    push32(c, IRQ_RET_SENTINEL);

    c->r[REG_EAX] = eax;
    c->r[REG_EBX] = ebx;
    c->r[REG_ECX] = ecx;
    c->r[REG_EDX] = edx;
    c->r[REG_ESI] = esi;
    c->r[REG_EDI] = edi;
    c->eip = addr;

    for (int guard = 0; guard < 20000 && c->running; guard++) {
        if (c->eip == IRQ_RET_SENTINEL) break;
        cpu_dispatch(c);
    }

    memcpy(c->r, saved_r, sizeof(saved_r));
    c->eip = saved_eip;
    c->eflags = saved_eflags;
    c->cs = saved_cs; c->ds = saved_ds; c->es = saved_es; c->ss = saved_ss;
    c->in_irq = false;
}

void cpu_periodic_poll(CPU *c) {
    c->poll_countdown = 16384u;
    c->poll_count++;
    if (c->max_polls > 0 && c->poll_count >= c->max_polls) {
        if (c->running) fprintf(stderr, "[DIAG] Reached max_polls\n");
        c->running = false;
        return;
    }

    uint64_t now_us = get_monotonic_us();
    mem_w32(c, 0x046Cu, get_bios_ticks());

    if (!c->in_irq) {
        uint32_t div = g_pit_reload ? g_pit_reload : 65536u;
        double speed_mult = (g_speed_mode == 1) ? 1.5 : ((g_speed_mode == 2) ? 2.0 : 1.0);
        uint64_t interval_us = (uint64_t)((double)div * 1000000.0 / (1193182.0 * speed_mult));
        if (interval_us < 1000ull) interval_us = 1000ull;

        if (g_dos_headless) {
            /* Headless diagnostic mode: fast synthetic ticks */
            if ((c->poll_count & 3u) == 0) {
                cpu_invoke_irq(c, 0x08u);
            }
        } else {
            /* Real-time PIT pacing: fire INT 08h at exact authentic DOS frequency */
            if (g_last_irq0_us == 0) g_last_irq0_us = now_us;
            if (now_us - g_last_irq0_us >= interval_us) {
                /* Catch up at most 2 ticks to avoid spiral of death */
                g_last_irq0_us += interval_us;
                if (now_us - g_last_irq0_us > interval_us * 2ull) {
                    g_last_irq0_us = now_us;
                }
                cpu_invoke_irq(c, 0x08u);
            }
        }
        video_poll_events(c);
    }
}
