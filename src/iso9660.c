#include "dos.h"
#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#define SECTOR_RAW_SIZE  2352u
#define SECTOR_DATA_OFF  24u
#define SECTOR_DATA_SIZE 2048u
#define MAX_ISO_ENTRIES  4096

static FILE *g_iso_fp = NULL;
static IsoFileEntry g_iso_entries[MAX_ISO_ENTRIES];
static int g_iso_count = 0;

static bool read_sector(uint32_t lba, uint8_t out[SECTOR_DATA_SIZE]) {
    if (!g_iso_fp) return false;
    if (fseeko(g_iso_fp, (off_t)lba * SECTOR_RAW_SIZE + SECTOR_DATA_OFF, SEEK_SET) != 0) return false;
    return fread(out, 1, SECTOR_DATA_SIZE, g_iso_fp) == SECTOR_DATA_SIZE;
}

static uint32_t rd_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void scan_dir(uint32_t lba, uint32_t length, const char *prefix) {
    uint32_t nsec = (length + SECTOR_DATA_SIZE - 1u) / SECTOR_DATA_SIZE;
    uint8_t *buf = (uint8_t *)malloc(nsec * SECTOR_DATA_SIZE);
    if (!buf) return;
    for (uint32_t i = 0; i < nsec; i++) {
        if (!read_sector(lba + i, buf + i * SECTOR_DATA_SIZE)) {
            free(buf);
            return;
        }
    }

    uint32_t pos = 0;
    while (pos < length) {
        uint8_t rlen = buf[pos];
        if (rlen == 0) {
            pos = ((pos / SECTOR_DATA_SIZE) + 1u) * SECTOR_DATA_SIZE;
            continue;
        }
        if (pos + rlen > length) break;
        uint32_t elba  = rd_u32_le(buf + pos + 2);
        uint32_t elen  = rd_u32_le(buf + pos + 10);
        uint8_t  flags = buf[pos + 25];
        uint8_t  nlen  = buf[pos + 32];
        const char *raw_name = (const char *)(buf + pos + 33);

        if (!(nlen == 1 && (raw_name[0] == 0 || raw_name[0] == 1))) {
            char name[128];
            int k = 0;
            for (int i = 0; i < nlen && k < 126; i++) {
                if (raw_name[i] == ';') break; /* strip ISO ;1 version */
                name[k++] = (char)toupper((unsigned char)raw_name[i]);
            }
            if (k > 0 && name[k - 1] == '.') k--; /* strip trailing dot */
            name[k] = '\0';

            if (g_iso_count < MAX_ISO_ENTRIES) {
                IsoFileEntry *e = &g_iso_entries[g_iso_count++];
                if (prefix[0]) snprintf(e->path, sizeof(e->path), "%s/%s", prefix, name);
                else snprintf(e->path, sizeof(e->path), "%s", name);
                e->lba = elba;
                e->size = elen;
                e->is_dir = (flags & 2) != 0;
                if (e->is_dir) {
                    scan_dir(elba, elen, e->path);
                }
            }
        }
        pos += rlen;
    }
    free(buf);
}

bool iso_mount(const char *gog_path) {
    g_iso_fp = fopen(gog_path, "rb");
    if (!g_iso_fp) return false;
    uint8_t pvd[SECTOR_DATA_SIZE];
    if (!read_sector(16, pvd) || memcmp(pvd + 1, "CD001", 5) != 0) {
        fclose(g_iso_fp);
        g_iso_fp = NULL;
        return false;
    }
    uint32_t root_lba = rd_u32_le(pvd + 156 + 2);
    uint32_t root_len = rd_u32_le(pvd + 156 + 10);
    g_iso_count = 0;
    scan_dir(root_lba, root_len, "");
    fprintf(stderr, "[ISO] Mounted %s (%d entries)\n", gog_path, g_iso_count);
    return true;
}

void iso_unmount(void) {
    if (g_iso_fp) {
        fclose(g_iso_fp);
        g_iso_fp = NULL;
    }
    g_iso_count = 0;
}

static void normalize_iso_path(const char *dos_path, char *out, size_t out_sz) {
    const char *p = dos_path;
    if (p[0] && p[1] == ':') p += 2;
    while (*p == '\\' || *p == '/') p++;
    size_t k = 0;
    while (*p && k + 1 < out_sz) {
        char ch = *p++;
        if (ch == '\\') ch = '/';
        out[k++] = (char)toupper((unsigned char)ch);
    }
    while (k > 0 && out[k - 1] == '/') k--;
    out[k] = '\0';
}

const IsoFileEntry *iso_find(const char *dos_path) {
    char norm[256];
    normalize_iso_path(dos_path, norm, sizeof(norm));
    for (int i = 0; i < g_iso_count; i++) {
        if (strcmp(g_iso_entries[i].path, norm) == 0) {
            return &g_iso_entries[i];
        }
    }
    /* Also try prefixing ALBION/ if caller passed relative XLDLIBS/... */
    if (strncmp(norm, "ALBION/", 7) != 0) {
        char alt[280];
        snprintf(alt, sizeof(alt), "ALBION/%s", norm);
        for (int i = 0; i < g_iso_count; i++) {
            if (strcmp(g_iso_entries[i].path, alt) == 0) {
                return &g_iso_entries[i];
            }
        }
    }
    return NULL;
}

size_t iso_read(const IsoFileEntry *e, uint32_t offset, void *buf, size_t len) {
    if (!g_iso_fp || !e || offset >= e->size) return 0;
    if (len > e->size - offset) len = e->size - offset;
    uint8_t *dst = (uint8_t *)buf;
    size_t total = 0;
    uint8_t sec[SECTOR_DATA_SIZE];
    while (total < len) {
        uint32_t cur = offset + (uint32_t)total;
        uint32_t sec_idx = cur / SECTOR_DATA_SIZE;
        uint32_t sec_off = cur % SECTOR_DATA_SIZE;
        uint32_t chunk = SECTOR_DATA_SIZE - sec_off;
        if (chunk > len - total) chunk = (uint32_t)(len - total);
        if (!read_sector(e->lba + sec_idx, sec)) break;
        memcpy(dst + total, sec + sec_off, chunk);
        total += chunk;
    }
    return total;
}

static bool wild_match(const char *pat, const char *str) {
    while (*pat) {
        if (*pat == '*') {
            pat++;
            if (!*pat) return true;
            while (*str) {
                if (wild_match(pat, str)) return true;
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

int iso_find_matching(const char *dir_prefix, const char *pattern, int start_idx, IsoFileEntry *out) {
    char dnorm[256];
    normalize_iso_path(dir_prefix, dnorm, sizeof(dnorm));
    size_t dlen = strlen(dnorm);
    for (int i = start_idx; i < g_iso_count; i++) {
        const char *p = g_iso_entries[i].path;
        if (dlen > 0) {
            if (strncmp(p, dnorm, dlen) != 0 || p[dlen] != '/') continue;
            const char *base = p + dlen + 1;
            if (strchr(base, '/') != NULL) continue;
            if (wild_match(pattern, base)) {
                *out = g_iso_entries[i];
                return i + 1;
            }
        } else {
            if (strchr(p, '/') != NULL) continue;
            if (wild_match(pattern, p)) {
                *out = g_iso_entries[i];
                return i + 1;
            }
        }
    }
    return -1;
}
