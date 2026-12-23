/* Compares three versions of MUL, IMUL, DIV and IDIV: the code the recompiler emits (LIFTED, written by
 * muldiv_test.py), the interpreter, and `reference`, the interpreter's code from before both used the
 * helpers in cpu.h. Registers, flags, the next address and memory have to be the same. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"

typedef struct {
    const char *name;
    uint32_t addr, next;
    int size, sub, reg; /* reg is -1 for a memory operand */
    void (*run)(CPU *c);
} Form;

#include "lifted.h"

#define OPERAND 0x4000u
#define MEM_SIZE 0x10000u

/* Not used by these instructions, but cpu.c needs them */
const ChunkFn g_chunks[1];
const uint32_t g_chunk_count = 0;
uint16_t g_chunk_map[CODE_MAP_SIZE];
uint8_t io_in8(CPU *c, uint16_t port) { (void)c; (void)port; abort(); }
uint16_t io_in16(CPU *c, uint16_t port) { (void)c; (void)port; abort(); }
uint32_t io_in32(CPU *c, uint16_t port) { (void)c; (void)port; abort(); }
void io_out8(CPU *c, uint16_t port, uint8_t v) { (void)c; (void)port; (void)v; abort(); }
void io_out16(CPU *c, uint16_t port, uint16_t v) { (void)c; (void)port; (void)v; abort(); }
void io_out32(CPU *c, uint16_t port, uint32_t v) { (void)c; (void)port; (void)v; abort(); }
void cpu_int(CPU *c, uint8_t n) { (void)c; (void)n; abort(); }
void cpu_periodic_poll(CPU *c) { (void)c; abort(); }
uint8_t vga_mem_read8(CPU *c, uint32_t addr) { (void)c; (void)addr; abort(); }
void vga_mem_write8(CPU *c, uint32_t addr, uint8_t v) { (void)c; (void)addr; (void)v; abort(); }

static void overflow_flags(CPU *c, bool ov) {
    c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (ov ? (FLAG_CF | FLAG_OF) : 0);
}

static void reference(CPU *c, int size, int sub, uint32_t v) {
    if (sub >= 6 && v == 0) return;
    if (size == 1) {
        if (sub == 4) {
            uint16_t p = (uint16_t)get_r8(c, 0) * (uint16_t)v;
            set_r16(c, 0, p);
            overflow_flags(c, (p >> 8) != 0);
        } else if (sub == 5) {
            int16_t p = (int16_t)(int8_t)get_r8(c, 0) * (int16_t)(int8_t)v;
            set_r16(c, 0, (uint16_t)p);
            overflow_flags(c, p != (int8_t)p);
        } else if (sub == 6) {
            uint16_t ax = get_r16(c, 0);
            set_r8(c, 0, (uint8_t)(ax / v));
            set_r8(c, 4, (uint8_t)(ax % v));
        } else {
            int16_t ax = (int16_t)get_r16(c, 0);
            int8_t sv = (int8_t)v;
            set_r8(c, 0, (uint8_t)(int8_t)(ax / sv));
            set_r8(c, 4, (uint8_t)(int8_t)(ax % sv));
        }
    } else if (size == 2) {
        if (sub == 4) {
            uint32_t p = (uint32_t)get_r16(c, 0) * (uint32_t)(uint16_t)v;
            set_r16(c, 0, (uint16_t)p); set_r16(c, REG_EDX, (uint16_t)(p >> 16));
            overflow_flags(c, (p >> 16) != 0);
        } else if (sub == 5) {
            int32_t p = (int32_t)(int16_t)get_r16(c, 0) * (int32_t)(int16_t)v;
            set_r16(c, 0, (uint16_t)p); set_r16(c, REG_EDX, (uint16_t)((uint32_t)p >> 16));
            overflow_flags(c, p != (int16_t)p);
        } else if (sub == 6) {
            uint32_t num = ((uint32_t)get_r16(c, REG_EDX) << 16) | get_r16(c, 0);
            set_r16(c, 0, (uint16_t)(num / (uint16_t)v));
            set_r16(c, REG_EDX, (uint16_t)(num % (uint16_t)v));
        } else {
            int32_t num = (int32_t)(((uint32_t)get_r16(c, REG_EDX) << 16) | get_r16(c, 0));
            int16_t sv = (int16_t)v;
            if (num == INT32_MIN && sv == -1) { /* used to crash; the quotient's low half is 0 */
                set_r16(c, 0, 0); set_r16(c, REG_EDX, 0);
                return;
            }
            set_r16(c, 0, (uint16_t)(int16_t)(num / sv));
            set_r16(c, REG_EDX, (uint16_t)(int16_t)(num % sv));
        }
    } else {
        if (sub == 4) {
            uint64_t p = (uint64_t)c->r[0] * (uint64_t)v;
            c->r[0] = (uint32_t)p; c->r[REG_EDX] = (uint32_t)(p >> 32);
            overflow_flags(c, (p >> 32) != 0);
        } else if (sub == 5) {
            int64_t p = (int64_t)(int32_t)c->r[0] * (int64_t)(int32_t)v;
            c->r[0] = (uint32_t)p; c->r[REG_EDX] = (uint32_t)((uint64_t)p >> 32);
            overflow_flags(c, p != (int32_t)p);
        } else if (sub == 6) {
            uint64_t num = ((uint64_t)c->r[REG_EDX] << 32) | c->r[0];
            c->r[0] = (uint32_t)(num / v);
            c->r[REG_EDX] = (uint32_t)(num % v);
        } else {
            int64_t num = (int64_t)(((uint64_t)c->r[REG_EDX] << 32) | c->r[0]);
            int32_t sv = (int32_t)v;
            if (num == INT64_MIN && sv == -1) { /* used to crash; the quotient's low half is 0 */
                c->r[0] = 0; c->r[REG_EDX] = 0;
                return;
            }
            c->r[0] = (uint32_t)(int32_t)(num / sv);
            c->r[REG_EDX] = (uint32_t)(int32_t)(num % sv);
        }
    }
}

static uint64_t g_seed = 88172645463325252ull, g_cases, g_failures;

static uint32_t rnd(void) {
    g_seed ^= g_seed << 13; g_seed ^= g_seed >> 7; g_seed ^= g_seed << 17;
    return (uint32_t)(g_seed >> 16);
}

static CPU g_cpu[3];
static uint8_t g_before[MEM_SIZE];

/* One instruction with eax and edx as given and the operand (unless it is eax or edx itself) set to v */
static void check(const Form *f, uint32_t eax, uint32_t edx, uint32_t v) {
    CPU start = {0};
    for (int i = 0; i < 8; i++) start.r[i] = rnd();
    start.eflags = rnd();
    start.running = true;
    start.r[REG_EAX] = eax;
    start.r[REG_EDX] = edx;
    start.eip = f->addr;
    if (f->reg < 0) start.r[REG_EBX] = OPERAND - 8;
    else if (f->size == 1) set_r8(&start, f->reg, (uint8_t)v);
    else if (f->size == 2) set_r16(&start, f->reg, (uint16_t)v);
    else start.r[f->reg] = v;
    if (f->reg >= 0) v = f->size == 1 ? get_r8(&start, f->reg) : f->size == 2 ? get_r16(&start, f->reg) : start.r[f->reg];
    if (f->size < 4) v &= (1u << (8 * f->size)) - 1u;
    if (f->reg < 0) memcpy(g_before + OPERAND, &v, 4);

    for (int i = 0; i < 3; i++) {
        uint8_t *mem = g_cpu[i].mem;
        g_cpu[i] = start;
        g_cpu[i].mem = mem;
        g_cpu[i].mem_size = MEM_SIZE;
        memcpy(mem + OPERAND, g_before + OPERAND, 4);
    }
    reference(&g_cpu[0], f->size, f->sub, v);
    x86_interp_step(&g_cpu[1]);
    f->run(&g_cpu[2]);
    g_cases++;
    for (int i = 1; i < 3; i++) {
        bool same = !memcmp(g_cpu[0].r, g_cpu[i].r, sizeof(start.r)) && g_cpu[0].eflags == g_cpu[i].eflags
                    && !memcmp(g_cpu[i].mem + OPERAND, g_before + OPERAND, 4) && g_cpu[i].running
                    && (i == 2 || g_cpu[i].eip == f->next);
        if (!same && g_failures++ < 10)
            printf("%s, %s: eax=%08X edx=%08X operand=%08X gives eax=%08X edx=%08X flags=%08X instead of "
                   "eax=%08X edx=%08X flags=%08X\n", f->name, i == 1 ? "interpreter" : "recompiled", eax, edx, v,
                   g_cpu[i].r[0], g_cpu[i].r[2], g_cpu[i].eflags, g_cpu[0].r[0], g_cpu[0].r[2], g_cpu[0].eflags);
    }
}

static uint32_t interesting(void) {
    static const uint32_t edge[] = {0, 1, 2, 3, 7, 0x7F, 0x80, 0x81, 0xFF, 0x100, 0x7FFF, 0x8000, 0x8001, 0xFFFF,
                                    0x10000, 0x7FFFFFFF, 0x80000000u, 0x80000001u, 0xFFFF0000u, 0xFFFF7FFFu,
                                    0xFFFF8000u, 0xFFFFFF80u, 0xFFFFFFFEu, 0xFFFFFFFFu};
    uint32_t r = rnd() % 4;
    if (r == 0) return edge[rnd() % (sizeof(edge) / sizeof(edge[0]))];
    if (r == 1) return rnd() >> (rnd() % 32);
    if (r == 2) return 0u - (rnd() >> (rnd() % 32));
    return rnd();
}

int main(void) {
    for (int i = 0; i < 3; i++) {
        g_cpu[i].mem = calloc(1, MEM_SIZE);
        memcpy(g_cpu[i].mem + CODE_AT, g_code, sizeof(g_code));
    }
    for (size_t i = 0; i < sizeof(g_forms) / sizeof(g_forms[0]); i++) {
        const Form *f = &g_forms[i];
        if (f->size == 1) { /* every AX with every operand */
            for (uint32_t ax = 0; ax < 0x10000; ax++)
                for (uint32_t v = 0; v < 0x100; v++) check(f, (rnd() & 0xFFFF0000u) | ax, rnd(), v);
        } else {
            static const uint32_t edge[] = {0, 1, 2, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000u,
                                            0x80000001u, 0xFFFF8000u, 0xFFFFFFFEu, 0xFFFFFFFFu};
            const int n = sizeof(edge) / sizeof(edge[0]);
            for (int a = 0; a < n; a++)
                for (int d = 0; d < n; d++)
                    for (int v = 0; v < n; v++) check(f, edge[a], edge[d], edge[v]);
            for (int n_random = 0; n_random < 3000000; n_random++)
                check(f, interesting(), interesting(), interesting());
        }
    }
    printf("%llu cases, %llu differences\n", (unsigned long long)g_cases, (unsigned long long)g_failures);
    return g_failures != 0;
}
