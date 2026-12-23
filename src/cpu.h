#ifndef ALBION_CPU_H
#define ALBION_CPU_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define GUEST_MEM_SIZE (32u * 1024u * 1024u) /* 32 MiB flat address space */
#define LFB_GUEST_ADDR 0x01800000u           /* VESA Linear Framebuffer (8 MiB window) */

/* EFLAGS bits */
#define FLAG_CF 0x00000001u
#define FLAG_PF 0x00000004u
#define FLAG_AF 0x00000010u
#define FLAG_ZF 0x00000040u
#define FLAG_SF 0x00000080u
#define FLAG_IF 0x00000200u
#define FLAG_DF 0x00000400u
#define FLAG_OF 0x00000800u

/* Register indices (standard x86 encoding) */
enum {
    REG_EAX = 0, REG_ECX = 1, REG_EDX = 2, REG_EBX = 3,
    REG_ESP = 4, REG_EBP = 5, REG_ESI = 6, REG_EDI = 7
};

typedef struct CPU {
    uint32_t r[8];
    uint32_t eip;
    uint32_t eflags;

    uint16_t es, cs, ss, ds, fs, gs;

    /* x87 FPU */
    double fpu_st[8];
    int fpu_top;
    uint16_t fpu_sw;
    uint16_t fpu_cw;

    /* Guest linear memory */
    uint8_t *mem;
    uint32_t mem_size;

    /* Execution state */
    bool running;
    int exit_code;
    uint64_t fallback_count;

    /* Timer / IRQ polling counter */
    uint32_t poll_countdown;
    uint64_t poll_count;
    uint64_t max_polls;
    bool     in_irq;
} CPU;

typedef void (*ChunkFn)(CPU *c);

/* Parity lookup table (1 if even number of 1-bits in low byte) */
extern const uint8_t g_parity_table[256];

/* Hardware / OS callbacks implemented in dos.c & video_sdl.c */
uint8_t  vga_mem_read8(CPU *c, uint32_t addr);
void     vga_mem_write8(CPU *c, uint32_t addr, uint8_t val);
uint8_t  io_in8(CPU *c, uint16_t port);
uint16_t io_in16(CPU *c, uint16_t port);
uint32_t io_in32(CPU *c, uint16_t port);
void     io_out8(CPU *c, uint16_t port, uint8_t val);
void     io_out16(CPU *c, uint16_t port, uint16_t val);
void     io_out32(CPU *c, uint16_t port, uint32_t val);
void     cpu_int(CPU *c, uint8_t intno);
void     cpu_periodic_poll(CPU *c);
void     cpu_invoke_irq(CPU *c, uint8_t vec);
void     cpu_invoke_far_cb(CPU *c, uint32_t addr, uint32_t eax, uint32_t ebx,
                           uint32_t ecx, uint32_t edx, uint32_t esi, uint32_t edi);
void     x86_interp_step(CPU *c);
void     cpu_report_interpreted(void); /* Lists on stderr what x86_interp_step ran */
void     x86_fpu_exec(CPU *c, uint8_t op, uint8_t modrm, uint32_t ea);
void     x86_string_op(CPU *c, uint8_t op, int opsize, int rep);

/* ---- Register accessors ---- */
static inline uint8_t get_r8(const CPU *c, int idx) {
    if (idx < 4) return (uint8_t)(c->r[idx] & 0xFFu);
    return (uint8_t)((c->r[idx - 4] >> 8) & 0xFFu);
}

static inline void set_r8(CPU *c, int idx, uint8_t v) {
    if (idx < 4) {
        c->r[idx] = (c->r[idx] & 0xFFFFFF00u) | (uint32_t)v;
    } else {
        c->r[idx - 4] = (c->r[idx - 4] & 0xFFFF00FFu) | ((uint32_t)v << 8);
    }
}

static inline uint16_t get_r16(const CPU *c, int idx) {
    return (uint16_t)(c->r[idx] & 0xFFFFu);
}

static inline void set_r16(CPU *c, int idx, uint16_t v) {
    c->r[idx] = (c->r[idx] & 0xFFFF0000u) | (uint32_t)v;
}

static inline uint32_t get_r32(const CPU *c, int idx) {
    return c->r[idx];
}

static inline void set_r32(CPU *c, int idx, uint32_t v) {
    c->r[idx] = v;
}

static inline uint16_t get_sreg(const CPU *c, int idx) {
    switch (idx & 7) {
        case 0: return c->es;
        case 1: return c->cs;
        case 2: return c->ss;
        case 3: return c->ds;
        case 4: return c->fs;
        case 5: return c->gs;
        default: return 0;
    }
}

static inline void set_sreg(CPU *c, int idx, uint16_t v) {
    switch (idx & 7) {
        case 0: c->es = v; break;
        case 1: c->cs = v; break;
        case 2: c->ss = v; break;
        case 3: c->ds = v; break;
        case 4: c->fs = v; break;
        case 5: c->gs = v; break;
        default: break;
    }
}

/* ---- Memory accessors ---- */
static inline uint8_t mem_r8(CPU *c, uint32_t addr) {
    if (__builtin_expect(addr >= 0xA0000u && addr < 0xC0000u, 0)) {
        return vga_mem_read8(c, addr);
    }
    if (__builtin_expect(addr >= c->mem_size, 0)) return 0;
    return c->mem[addr];
}

static inline uint16_t mem_r16(CPU *c, uint32_t addr) {
    if (__builtin_expect(addr >= 0xA0000u && addr < 0xC0000u, 0)) {
        return (uint16_t)vga_mem_read8(c, addr) | ((uint16_t)vga_mem_read8(c, addr + 1u) << 8);
    }
    if (__builtin_expect(addr + 2u > c->mem_size, 0)) return 0;
    uint16_t v;
    memcpy(&v, c->mem + addr, 2);
    return v;
}

static inline uint32_t mem_r32(CPU *c, uint32_t addr) {
    if (__builtin_expect(addr >= 0xA0000u && addr < 0xC0000u, 0)) {
        return (uint32_t)vga_mem_read8(c, addr) |
               ((uint32_t)vga_mem_read8(c, addr + 1u) << 8) |
               ((uint32_t)vga_mem_read8(c, addr + 2u) << 16) |
               ((uint32_t)vga_mem_read8(c, addr + 3u) << 24);
    }
    if (__builtin_expect(addr + 4u > c->mem_size, 0)) return 0;
    uint32_t v;
    memcpy(&v, c->mem + addr, 4);
    return v;
}

static inline void mem_w8(CPU *c, uint32_t addr, uint8_t v) {
    if (__builtin_expect(addr >= 0xA0000u && addr < 0xC0000u, 0)) {
        vga_mem_write8(c, addr, v);
        return;
    }
    if (__builtin_expect(addr >= c->mem_size, 0)) return;
    c->mem[addr] = v;
}

static inline void mem_w16(CPU *c, uint32_t addr, uint16_t v) {
    if (__builtin_expect(addr >= 0xA0000u && addr < 0xC0000u, 0)) {
        vga_mem_write8(c, addr, (uint8_t)v);
        vga_mem_write8(c, addr + 1u, (uint8_t)(v >> 8));
        return;
    }
    if (__builtin_expect(addr + 2u > c->mem_size, 0)) return;
    memcpy(c->mem + addr, &v, 2);
}

static inline void mem_w32(CPU *c, uint32_t addr, uint32_t v) {
    if (__builtin_expect(addr >= 0xA0000u && addr < 0xC0000u, 0)) {
        vga_mem_write8(c, addr, (uint8_t)v);
        vga_mem_write8(c, addr + 1u, (uint8_t)(v >> 8));
        vga_mem_write8(c, addr + 2u, (uint8_t)(v >> 16));
        vga_mem_write8(c, addr + 3u, (uint8_t)(v >> 24));
        return;
    }
    if (__builtin_expect(addr + 4u > c->mem_size, 0)) return;
    memcpy(c->mem + addr, &v, 4);
}

/* ---- Stack helpers ---- */
static inline void push32(CPU *c, uint32_t v) {
    c->r[REG_ESP] -= 4u;
    mem_w32(c, c->r[REG_ESP], v);
}

static inline uint32_t pop32(CPU *c) {
    uint32_t v = mem_r32(c, c->r[REG_ESP]);
    c->r[REG_ESP] += 4u;
    return v;
}

static inline void push16(CPU *c, uint16_t v) {
    c->r[REG_ESP] -= 2u;
    mem_w16(c, c->r[REG_ESP], v);
}

static inline uint16_t pop16(CPU *c) {
    uint16_t v = mem_r16(c, c->r[REG_ESP]);
    c->r[REG_ESP] += 2u;
    return v;
}

/* ---- Flag helpers ---- */
static inline void set_szp8(CPU *c, uint8_t r) {
    uint32_t f = c->eflags & ~(FLAG_ZF | FLAG_SF | FLAG_PF);
    if (r == 0) f |= FLAG_ZF;
    if (r & 0x80u) f |= FLAG_SF;
    if (g_parity_table[r]) f |= FLAG_PF;
    c->eflags = f;
}

static inline void set_szp16(CPU *c, uint16_t r) {
    uint32_t f = c->eflags & ~(FLAG_ZF | FLAG_SF | FLAG_PF);
    if (r == 0) f |= FLAG_ZF;
    if (r & 0x8000u) f |= FLAG_SF;
    if (g_parity_table[r & 0xFFu]) f |= FLAG_PF;
    c->eflags = f;
}

static inline void set_szp32(CPU *c, uint32_t r) {
    uint32_t f = c->eflags & ~(FLAG_ZF | FLAG_SF | FLAG_PF);
    if (r == 0) f |= FLAG_ZF;
    if (r & 0x80000000u) f |= FLAG_SF;
    if (g_parity_table[r & 0xFFu]) f |= FLAG_PF;
    c->eflags = f;
}

/* ---- Condition code tests (cc = 0..15) ---- */
static inline bool cond_eval(const CPU *c, int cc) {
    uint32_t f = c->eflags;
    bool cf = (f & FLAG_CF) != 0;
    bool zf = (f & FLAG_ZF) != 0;
    bool sf = (f & FLAG_SF) != 0;
    bool of = (f & FLAG_OF) != 0;
    bool pf = (f & FLAG_PF) != 0;
    switch (cc & 15) {
        case 0:  return of;
        case 1:  return !of;
        case 2:  return cf;
        case 3:  return !cf;
        case 4:  return zf;
        case 5:  return !zf;
        case 6:  return cf || zf;
        case 7:  return !cf && !zf;
        case 8:  return sf;
        case 9:  return !sf;
        case 10: return pf;
        case 11: return !pf;
        case 12: return sf != of;
        case 13: return sf == of;
        case 14: return zf || (sf != of);
        case 15: return !zf && (sf == of);
    }
    return false;
}

/* ---- ALU helpers (8/16/32-bit) ---- */
static inline uint8_t alu_add8(CPU *c, uint8_t a, uint8_t b, uint8_t cin) {
    uint32_t res = (uint32_t)a + (uint32_t)b + (uint32_t)cin;
    uint8_t r = (uint8_t)res;
    uint32_t f = c->eflags & ~(FLAG_CF | FLAG_OF | FLAG_AF | FLAG_ZF | FLAG_SF | FLAG_PF);
    if (res > 0xFFu) f |= FLAG_CF;
    if (((~(a ^ b) & (a ^ r)) & 0x80u) != 0) f |= FLAG_OF;
    if (((a ^ b ^ r) & 0x10u) != 0) f |= FLAG_AF;
    if (r == 0) f |= FLAG_ZF;
    if (r & 0x80u) f |= FLAG_SF;
    if (g_parity_table[r]) f |= FLAG_PF;
    c->eflags = f;
    return r;
}

static inline uint16_t alu_add16(CPU *c, uint16_t a, uint16_t b, uint16_t cin) {
    uint32_t res = (uint32_t)a + (uint32_t)b + (uint32_t)cin;
    uint16_t r = (uint16_t)res;
    uint32_t f = c->eflags & ~(FLAG_CF | FLAG_OF | FLAG_AF | FLAG_ZF | FLAG_SF | FLAG_PF);
    if (res > 0xFFFFu) f |= FLAG_CF;
    if (((~(a ^ b) & (a ^ r)) & 0x8000u) != 0) f |= FLAG_OF;
    if (((a ^ b ^ r) & 0x10u) != 0) f |= FLAG_AF;
    if (r == 0) f |= FLAG_ZF;
    if (r & 0x8000u) f |= FLAG_SF;
    if (g_parity_table[r & 0xFFu]) f |= FLAG_PF;
    c->eflags = f;
    return r;
}

static inline uint32_t alu_add32(CPU *c, uint32_t a, uint32_t b, uint32_t cin) {
    uint64_t res = (uint64_t)a + (uint64_t)b + (uint64_t)cin;
    uint32_t r = (uint32_t)res;
    uint32_t f = c->eflags & ~(FLAG_CF | FLAG_OF | FLAG_AF | FLAG_ZF | FLAG_SF | FLAG_PF);
    if (res > 0xFFFFFFFFull) f |= FLAG_CF;
    if (((~(a ^ b) & (a ^ r)) & 0x80000000u) != 0) f |= FLAG_OF;
    if (((a ^ b ^ r) & 0x10u) != 0) f |= FLAG_AF;
    if (r == 0) f |= FLAG_ZF;
    if (r & 0x80000000u) f |= FLAG_SF;
    if (g_parity_table[r & 0xFFu]) f |= FLAG_PF;
    c->eflags = f;
    return r;
}

static inline uint8_t alu_sub8(CPU *c, uint8_t a, uint8_t b, uint8_t bin) {
    uint32_t res = (uint32_t)a - (uint32_t)b - (uint32_t)bin;
    uint8_t r = (uint8_t)res;
    uint32_t f = c->eflags & ~(FLAG_CF | FLAG_OF | FLAG_AF | FLAG_ZF | FLAG_SF | FLAG_PF);
    if ((uint32_t)a < (uint32_t)b + (uint32_t)bin) f |= FLAG_CF;
    if ((((a ^ b) & (a ^ r)) & 0x80u) != 0) f |= FLAG_OF;
    if (((a ^ b ^ r) & 0x10u) != 0) f |= FLAG_AF;
    if (r == 0) f |= FLAG_ZF;
    if (r & 0x80u) f |= FLAG_SF;
    if (g_parity_table[r]) f |= FLAG_PF;
    c->eflags = f;
    return r;
}

static inline uint16_t alu_sub16(CPU *c, uint16_t a, uint16_t b, uint16_t bin) {
    uint32_t res = (uint32_t)a - (uint32_t)b - (uint32_t)bin;
    uint16_t r = (uint16_t)res;
    uint32_t f = c->eflags & ~(FLAG_CF | FLAG_OF | FLAG_AF | FLAG_ZF | FLAG_SF | FLAG_PF);
    if ((uint32_t)a < (uint32_t)b + (uint32_t)bin) f |= FLAG_CF;
    if ((((a ^ b) & (a ^ r)) & 0x8000u) != 0) f |= FLAG_OF;
    if (((a ^ b ^ r) & 0x10u) != 0) f |= FLAG_AF;
    if (r == 0) f |= FLAG_ZF;
    if (r & 0x8000u) f |= FLAG_SF;
    if (g_parity_table[r & 0xFFu]) f |= FLAG_PF;
    c->eflags = f;
    return r;
}

static inline uint32_t alu_sub32(CPU *c, uint32_t a, uint32_t b, uint32_t bin) {
    uint64_t res = (uint64_t)a - (uint64_t)b - (uint64_t)bin;
    uint32_t r = (uint32_t)res;
    uint32_t f = c->eflags & ~(FLAG_CF | FLAG_OF | FLAG_AF | FLAG_ZF | FLAG_SF | FLAG_PF);
    if ((uint64_t)a < (uint64_t)b + (uint64_t)bin) f |= FLAG_CF;
    if ((((a ^ b) & (a ^ r)) & 0x80000000u) != 0) f |= FLAG_OF;
    if (((a ^ b ^ r) & 0x10u) != 0) f |= FLAG_AF;
    if (r == 0) f |= FLAG_ZF;
    if (r & 0x80000000u) f |= FLAG_SF;
    if (g_parity_table[r & 0xFFu]) f |= FLAG_PF;
    c->eflags = f;
    return r;
}

static inline uint8_t alu_logic8(CPU *c, uint8_t r) {
    c->eflags &= ~(FLAG_CF | FLAG_OF | FLAG_AF);
    set_szp8(c, r);
    return r;
}

static inline uint16_t alu_logic16(CPU *c, uint16_t r) {
    c->eflags &= ~(FLAG_CF | FLAG_OF | FLAG_AF);
    set_szp16(c, r);
    return r;
}

static inline uint32_t alu_logic32(CPU *c, uint32_t r) {
    c->eflags &= ~(FLAG_CF | FLAG_OF | FLAG_AF);
    set_szp32(c, r);
    return r;
}

static inline uint8_t alu_inc8(CPU *c, uint8_t a) {
    uint32_t cf = c->eflags & FLAG_CF;
    uint8_t r = alu_add8(c, a, 1, 0);
    c->eflags = (c->eflags & ~FLAG_CF) | cf;
    return r;
}

static inline uint16_t alu_inc16(CPU *c, uint16_t a) {
    uint32_t cf = c->eflags & FLAG_CF;
    uint16_t r = alu_add16(c, a, 1, 0);
    c->eflags = (c->eflags & ~FLAG_CF) | cf;
    return r;
}

static inline uint32_t alu_inc32(CPU *c, uint32_t a) {
    uint32_t cf = c->eflags & FLAG_CF;
    uint32_t r = alu_add32(c, a, 1, 0);
    c->eflags = (c->eflags & ~FLAG_CF) | cf;
    return r;
}

static inline uint8_t alu_dec8(CPU *c, uint8_t a) {
    uint32_t cf = c->eflags & FLAG_CF;
    uint8_t r = alu_sub8(c, a, 1, 0);
    c->eflags = (c->eflags & ~FLAG_CF) | cf;
    return r;
}

static inline uint16_t alu_dec16(CPU *c, uint16_t a) {
    uint32_t cf = c->eflags & FLAG_CF;
    uint16_t r = alu_sub16(c, a, 1, 0);
    c->eflags = (c->eflags & ~FLAG_CF) | cf;
    return r;
}

static inline uint32_t alu_dec32(CPU *c, uint32_t a) {
    uint32_t cf = c->eflags & FLAG_CF;
    uint32_t r = alu_sub32(c, a, 1, 0);
    c->eflags = (c->eflags & ~FLAG_CF) | cf;
    return r;
}

static inline uint8_t alu_op8(CPU *c, int op, uint8_t a, uint8_t b) {
    switch (op & 7) {
        case 0: return alu_add8(c, a, b, 0);
        case 1: return alu_logic8(c, a | b);
        case 2: return alu_add8(c, a, b, (c->eflags & FLAG_CF) ? 1 : 0);
        case 3: return alu_sub8(c, a, b, (c->eflags & FLAG_CF) ? 1 : 0);
        case 4: return alu_logic8(c, a & b);
        case 5: return alu_sub8(c, a, b, 0);
        case 6: return alu_logic8(c, a ^ b);
        case 7: (void)alu_sub8(c, a, b, 0); return a;
    }
    return a;
}

static inline uint16_t alu_op16(CPU *c, int op, uint16_t a, uint16_t b) {
    switch (op & 7) {
        case 0: return alu_add16(c, a, b, 0);
        case 1: return alu_logic16(c, a | b);
        case 2: return alu_add16(c, a, b, (c->eflags & FLAG_CF) ? 1 : 0);
        case 3: return alu_sub16(c, a, b, (c->eflags & FLAG_CF) ? 1 : 0);
        case 4: return alu_logic16(c, a & b);
        case 5: return alu_sub16(c, a, b, 0);
        case 6: return alu_logic16(c, a ^ b);
        case 7: (void)alu_sub16(c, a, b, 0); return a;
    }
    return a;
}

static inline uint32_t alu_op32(CPU *c, int op, uint32_t a, uint32_t b) {
    switch (op & 7) {
        case 0: return alu_add32(c, a, b, 0);
        case 1: return alu_logic32(c, a | b);
        case 2: return alu_add32(c, a, b, (c->eflags & FLAG_CF) ? 1 : 0);
        case 3: return alu_sub32(c, a, b, (c->eflags & FLAG_CF) ? 1 : 0);
        case 4: return alu_logic32(c, a & b);
        case 5: return alu_sub32(c, a, b, 0);
        case 6: return alu_logic32(c, a ^ b);
        case 7: (void)alu_sub32(c, a, b, 0); return a;
    }
    return a;
}

/* Multiply and divide the accumulator, as F6/F7 /4../7 do. MUL and IMUL set CF and OF when the upper
 * half matters and leave the other flags alone; DIV and IDIV leave all flags alone. The real CPU raises
 * an exception for a division by zero or a quotient that doesn't fit. Here a division by zero changes
 * nothing and a quotient that doesn't fit is cut off. */
static inline void set_mul_overflow(CPU *c, bool overflow) {
    c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (overflow ? (FLAG_CF | FLAG_OF) : 0u);
}

static inline void alu_mul8(CPU *c, uint8_t v) {
    uint32_t p = (uint32_t)get_r8(c, 0) * v;
    set_r16(c, REG_EAX, (uint16_t)p);
    set_mul_overflow(c, (p >> 8) != 0);
}

static inline void alu_mul16(CPU *c, uint16_t v) {
    uint32_t p = (uint32_t)get_r16(c, REG_EAX) * v;
    set_r16(c, REG_EAX, (uint16_t)p);
    set_r16(c, REG_EDX, (uint16_t)(p >> 16));
    set_mul_overflow(c, (p >> 16) != 0);
}

static inline void alu_mul32(CPU *c, uint32_t v) {
    uint64_t p = (uint64_t)c->r[REG_EAX] * v;
    c->r[REG_EAX] = (uint32_t)p;
    c->r[REG_EDX] = (uint32_t)(p >> 32);
    set_mul_overflow(c, (p >> 32) != 0);
}

static inline void alu_imul8(CPU *c, uint8_t v) {
    int32_t p = (int32_t)(int8_t)get_r8(c, 0) * (int8_t)v;
    set_r16(c, REG_EAX, (uint16_t)p);
    set_mul_overflow(c, p != (int8_t)p);
}

static inline void alu_imul16(CPU *c, uint16_t v) {
    int32_t p = (int32_t)(int16_t)get_r16(c, REG_EAX) * (int16_t)v;
    set_r16(c, REG_EAX, (uint16_t)p);
    set_r16(c, REG_EDX, (uint16_t)((uint32_t)p >> 16));
    set_mul_overflow(c, p != (int16_t)p);
}

static inline void alu_imul32(CPU *c, uint32_t v) {
    int64_t p = (int64_t)(int32_t)c->r[REG_EAX] * (int32_t)v;
    c->r[REG_EAX] = (uint32_t)p;
    c->r[REG_EDX] = (uint32_t)((uint64_t)p >> 32);
    set_mul_overflow(c, p != (int32_t)p);
}

static inline void alu_div8(CPU *c, uint8_t v) {
    if (v == 0) return;
    uint16_t num = get_r16(c, REG_EAX);
    set_r8(c, 0, (uint8_t)(num / v));
    set_r8(c, 4, (uint8_t)(num % v));
}

static inline void alu_div16(CPU *c, uint16_t v) {
    if (v == 0) return;
    uint32_t num = ((uint32_t)get_r16(c, REG_EDX) << 16) | get_r16(c, REG_EAX);
    set_r16(c, REG_EAX, (uint16_t)(num / v));
    set_r16(c, REG_EDX, (uint16_t)(num % v));
}

static inline void alu_div32(CPU *c, uint32_t v) {
    if (v == 0) return;
    uint64_t num = ((uint64_t)c->r[REG_EDX] << 32) | c->r[REG_EAX];
    c->r[REG_EAX] = (uint32_t)(num / v);
    c->r[REG_EDX] = (uint32_t)(num % v);
}

static inline void alu_idiv8(CPU *c, uint8_t v) {
    if (v == 0) return;
    int32_t num = (int16_t)get_r16(c, REG_EAX);
    set_r8(c, 0, (uint8_t)(num / (int8_t)v));
    set_r8(c, 4, (uint8_t)(num % (int8_t)v));
}

static inline void alu_idiv16(CPU *c, uint16_t v) {
    if (v == 0) return;
    /* In 64 bits, because the smallest number divided by -1 would crash the port */
    int64_t num = (int32_t)(((uint32_t)get_r16(c, REG_EDX) << 16) | get_r16(c, REG_EAX));
    set_r16(c, REG_EAX, (uint16_t)(num / (int16_t)v));
    set_r16(c, REG_EDX, (uint16_t)(num % (int16_t)v));
}

static inline void alu_idiv32(CPU *c, uint32_t v) {
    if (v == 0) return;
    uint64_t num = ((uint64_t)c->r[REG_EDX] << 32) | c->r[REG_EAX];
    if (v == 0xFFFFFFFFu) { /* The smallest number divided by -1 would crash the port */
        c->r[REG_EAX] = (uint32_t)(0u - num);
        c->r[REG_EDX] = 0;
        return;
    }
    c->r[REG_EAX] = (uint32_t)((int64_t)num / (int32_t)v);
    c->r[REG_EDX] = (uint32_t)((int64_t)num % (int32_t)v);
}

/* BT: CF is the chosen bit. BSF and BSR: the index of the lowest or highest set bit, or ZF and the old value */
static inline void alu_bt(CPU *c, uint32_t v, uint32_t bit) {
    c->eflags = (c->eflags & ~FLAG_CF) | (((v >> bit) & 1u) ? FLAG_CF : 0u);
}

static inline uint32_t alu_bsf(CPU *c, uint32_t v, uint32_t old) {
    c->eflags = (c->eflags & ~FLAG_ZF) | (v ? 0u : FLAG_ZF);
    return v ? (uint32_t)__builtin_ctz(v) : old;
}

static inline uint32_t alu_bsr(CPU *c, uint32_t v, uint32_t old) {
    c->eflags = (c->eflags & ~FLAG_ZF) | (v ? 0u : FLAG_ZF);
    return v ? 31u - (uint32_t)__builtin_clz(v) : old;
}

static inline void cpu_retf(CPU *c) {
    c->eip = pop32(c);
    c->cs = (uint16_t)pop32(c);
}

static inline void cpu_iretd(CPU *c) {
    cpu_retf(c);
    c->eflags = pop32(c);
}

/* Shift / rotate helpers declared in cpu.c for compactness & exactness */
uint8_t  alu_shift8(CPU *c, int op, uint8_t v, uint8_t cnt);
uint16_t alu_shift16(CPU *c, int op, uint16_t v, uint8_t cnt);
uint32_t alu_shift32(CPU *c, int op, uint32_t v, uint8_t cnt);
uint16_t alu_shld16(CPU *c, uint16_t dst, uint16_t src, uint8_t cnt);
uint32_t alu_shld32(CPU *c, uint32_t dst, uint32_t src, uint8_t cnt);
uint16_t alu_shrd16(CPU *c, uint16_t dst, uint16_t src, uint8_t cnt);
uint32_t alu_shrd32(CPU *c, uint32_t dst, uint32_t src, uint8_t cnt);

/* FPU stack helpers */
static inline void fpu_push(CPU *c, double v) {
    c->fpu_top = (c->fpu_top - 1) & 7;
    c->fpu_st[c->fpu_top] = v;
}

static inline double fpu_pop(CPU *c) {
    double v = c->fpu_st[c->fpu_top];
    c->fpu_top = (c->fpu_top + 1) & 7;
    return v;
}

static inline double *fpu_reg(CPU *c, int i) {
    return &c->fpu_st[(c->fpu_top + i) & 7];
}

/* Static dispatch table generated by x86_lifter.py */
#define CODE_MAP_BASE 0x00210000u
#define CODE_MAP_SIZE 0x00120000u
extern uint16_t g_chunk_map[CODE_MAP_SIZE];
extern const ChunkFn g_chunks[];
extern const uint32_t g_chunk_count;
void init_chunk_map(void);

/* Run the generated code at c->eip, or interpret one instruction if there is none */
static inline void cpu_dispatch(CPU *c) {
    uint32_t off = c->eip - CODE_MAP_BASE;
    g_chunks[off < CODE_MAP_SIZE ? g_chunk_map[off] : 0](c);
}

#endif /* ALBION_CPU_H */
