#include "cpu.h"
#include <stdio.h>
#include <math.h>

const uint8_t g_parity_table[256] = {
    1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
    0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,
    0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,
    1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
    0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,
    1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
    1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
    0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1
};

uint8_t alu_shift8(CPU *c, int op, uint8_t v, uint8_t cnt) {
    cnt &= 31;
    if (cnt == 0) return v;
    uint32_t cf = (c->eflags & FLAG_CF) ? 1u : 0u;
    uint8_t r = v;
    uint32_t new_cf = cf;
    uint32_t new_of = (c->eflags & FLAG_OF) ? 1u : 0u;
    switch (op & 7) {
        case 0: { /* ROL */
            uint8_t s = cnt & 7;
            r = (uint8_t)((v << s) | (v >> ((8 - s) & 7)));
            new_cf = r & 1u;
            if (cnt == 1) new_of = ((r >> 7) ^ new_cf) & 1u;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            return r;
        }
        case 1: { /* ROR */
            uint8_t s = cnt & 7;
            r = (uint8_t)((v >> s) | (v << ((8 - s) & 7)));
            new_cf = (r >> 7) & 1u;
            if (cnt == 1) new_of = (((r >> 7) ^ (r >> 6)) & 1u);
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            return r;
        }
        case 2: { /* RCL */
            uint8_t s = cnt % 9;
            for (uint8_t i = 0; i < s; i++) {
                uint32_t bit = (r >> 7) & 1u;
                r = (uint8_t)((r << 1) | new_cf);
                new_cf = bit;
            }
            if (cnt == 1) new_of = ((r >> 7) ^ new_cf) & 1u;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            return r;
        }
        case 3: { /* RCR */
            uint8_t s = cnt % 9;
            if (cnt == 1) new_of = (((r >> 7) ^ new_cf) & 1u);
            for (uint8_t i = 0; i < s; i++) {
                uint32_t bit = r & 1u;
                r = (uint8_t)((r >> 1) | (new_cf << 7));
                new_cf = bit;
            }
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            return r;
        }
        case 4: case 6: { /* SHL / SAL */
            if (cnt < 8) {
                new_cf = (v >> (8 - cnt)) & 1u;
                r = (uint8_t)(v << cnt);
            } else if (cnt == 8) {
                new_cf = v & 1u;
                r = 0;
            } else {
                new_cf = 0;
                r = 0;
            }
            if (cnt == 1) new_of = ((r >> 7) ^ new_cf) & 1u;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            set_szp8(c, r);
            return r;
        }
        case 5: { /* SHR */
            if (cnt < 8) {
                new_cf = (v >> (cnt - 1)) & 1u;
                r = (uint8_t)(v >> cnt);
            } else if (cnt == 8) {
                new_cf = (v >> 7) & 1u;
                r = 0;
            } else {
                new_cf = 0;
                r = 0;
            }
            if (cnt == 1) new_of = (v >> 7) & 1u;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            set_szp8(c, r);
            return r;
        }
        case 7: { /* SAR */
            int8_t sv = (int8_t)v;
            if (cnt < 8) {
                new_cf = ((uint8_t)v >> (cnt - 1)) & 1u;
                r = (uint8_t)(sv >> cnt);
            } else {
                new_cf = (v >> 7) & 1u;
                r = new_cf ? 0xFFu : 0x00u;
            }
            if (cnt == 1) new_of = 0;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            set_szp8(c, r);
            return r;
        }
    }
    return r;
}

uint16_t alu_shift16(CPU *c, int op, uint16_t v, uint8_t cnt) {
    cnt &= 31;
    if (cnt == 0) return v;
    uint32_t cf = (c->eflags & FLAG_CF) ? 1u : 0u;
    uint16_t r = v;
    uint32_t new_cf = cf;
    uint32_t new_of = (c->eflags & FLAG_OF) ? 1u : 0u;
    switch (op & 7) {
        case 0: { /* ROL */
            uint8_t s = cnt & 15;
            r = (uint16_t)((v << s) | (v >> ((16 - s) & 15)));
            new_cf = r & 1u;
            if (cnt == 1) new_of = ((r >> 15) ^ new_cf) & 1u;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            return r;
        }
        case 1: { /* ROR */
            uint8_t s = cnt & 15;
            r = (uint16_t)((v >> s) | (v << ((16 - s) & 15)));
            new_cf = (r >> 15) & 1u;
            if (cnt == 1) new_of = (((r >> 15) ^ (r >> 14)) & 1u);
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            return r;
        }
        case 2: { /* RCL */
            uint8_t s = cnt % 17;
            for (uint8_t i = 0; i < s; i++) {
                uint32_t bit = (r >> 15) & 1u;
                r = (uint16_t)((r << 1) | new_cf);
                new_cf = bit;
            }
            if (cnt == 1) new_of = ((r >> 15) ^ new_cf) & 1u;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            return r;
        }
        case 3: { /* RCR */
            uint8_t s = cnt % 17;
            if (cnt == 1) new_of = (((r >> 15) ^ new_cf) & 1u);
            for (uint8_t i = 0; i < s; i++) {
                uint32_t bit = r & 1u;
                r = (uint16_t)((r >> 1) | (new_cf << 15));
                new_cf = bit;
            }
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            return r;
        }
        case 4: case 6: { /* SHL */
            if (cnt < 16) {
                new_cf = (v >> (16 - cnt)) & 1u;
                r = (uint16_t)(v << cnt);
            } else if (cnt == 16) {
                new_cf = v & 1u;
                r = 0;
            } else {
                new_cf = 0;
                r = 0;
            }
            if (cnt == 1) new_of = ((r >> 15) ^ new_cf) & 1u;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            set_szp16(c, r);
            return r;
        }
        case 5: { /* SHR */
            if (cnt < 16) {
                new_cf = (v >> (cnt - 1)) & 1u;
                r = (uint16_t)(v >> cnt);
            } else if (cnt == 16) {
                new_cf = (v >> 15) & 1u;
                r = 0;
            } else {
                new_cf = 0;
                r = 0;
            }
            if (cnt == 1) new_of = (v >> 15) & 1u;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            set_szp16(c, r);
            return r;
        }
        case 7: { /* SAR */
            int16_t sv = (int16_t)v;
            if (cnt < 16) {
                new_cf = (v >> (cnt - 1)) & 1u;
                r = (uint16_t)(sv >> cnt);
            } else {
                new_cf = (v >> 15) & 1u;
                r = new_cf ? 0xFFFFu : 0x0000u;
            }
            if (cnt == 1) new_of = 0;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            set_szp16(c, r);
            return r;
        }
    }
    return r;
}

uint32_t alu_shift32(CPU *c, int op, uint32_t v, uint8_t cnt) {
    cnt &= 31;
    if (cnt == 0) return v;
    uint32_t cf = (c->eflags & FLAG_CF) ? 1u : 0u;
    uint32_t r = v;
    uint32_t new_cf = cf;
    uint32_t new_of = (c->eflags & FLAG_OF) ? 1u : 0u;
    switch (op & 7) {
        case 0: { /* ROL */
            r = (v << cnt) | (v >> (32 - cnt));
            new_cf = r & 1u;
            if (cnt == 1) new_of = ((r >> 31) ^ new_cf) & 1u;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            return r;
        }
        case 1: { /* ROR */
            r = (v >> cnt) | (v << (32 - cnt));
            new_cf = (r >> 31) & 1u;
            if (cnt == 1) new_of = (((r >> 31) ^ (r >> 30)) & 1u);
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            return r;
        }
        case 2: { /* RCL */
            for (uint8_t i = 0; i < cnt; i++) {
                uint32_t bit = (r >> 31) & 1u;
                r = (r << 1) | new_cf;
                new_cf = bit;
            }
            if (cnt == 1) new_of = ((r >> 31) ^ new_cf) & 1u;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            return r;
        }
        case 3: { /* RCR */
            if (cnt == 1) new_of = (((r >> 31) ^ new_cf) & 1u);
            for (uint8_t i = 0; i < cnt; i++) {
                uint32_t bit = r & 1u;
                r = (r >> 1) | (new_cf << 31);
                new_cf = bit;
            }
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            return r;
        }
        case 4: case 6: { /* SHL */
            new_cf = (v >> (32 - cnt)) & 1u;
            r = v << cnt;
            if (cnt == 1) new_of = ((r >> 31) ^ new_cf) & 1u;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            set_szp32(c, r);
            return r;
        }
        case 5: { /* SHR */
            new_cf = (v >> (cnt - 1)) & 1u;
            r = v >> cnt;
            if (cnt == 1) new_of = (v >> 31) & 1u;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            set_szp32(c, r);
            return r;
        }
        case 7: { /* SAR */
            int32_t sv = (int32_t)v;
            new_cf = (v >> (cnt - 1)) & 1u;
            r = (uint32_t)(sv >> cnt);
            if (cnt == 1) new_of = 0;
            c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (new_cf ? FLAG_CF : 0) | (new_of ? FLAG_OF : 0);
            set_szp32(c, r);
            return r;
        }
    }
    return r;
}

uint16_t alu_shld16(CPU *c, uint16_t dst, uint16_t src, uint8_t cnt) {
    cnt &= 31;
    if (cnt == 0) return dst;
    uint32_t comb = ((uint32_t)dst << 16) | (uint32_t)src;
    uint32_t cf = (cnt <= 16) ? ((dst >> (16 - cnt)) & 1u) : ((src >> (32 - cnt)) & 1u);
    uint16_t r = (uint16_t)((comb << cnt) >> 16);
    c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (cf ? FLAG_CF : 0);
    if (cnt == 1 && (((r ^ dst) & 0x8000u) != 0)) c->eflags |= FLAG_OF;
    set_szp16(c, r);
    return r;
}

uint32_t alu_shld32(CPU *c, uint32_t dst, uint32_t src, uint8_t cnt) {
    cnt &= 31;
    if (cnt == 0) return dst;
    uint32_t cf = (dst >> (32 - cnt)) & 1u;
    uint32_t r = (dst << cnt) | (src >> (32 - cnt));
    c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (cf ? FLAG_CF : 0);
    if (cnt == 1 && (((r ^ dst) & 0x80000000u) != 0)) c->eflags |= FLAG_OF;
    set_szp32(c, r);
    return r;
}

uint16_t alu_shrd16(CPU *c, uint16_t dst, uint16_t src, uint8_t cnt) {
    cnt &= 31;
    if (cnt == 0) return dst;
    uint32_t comb = ((uint32_t)src << 16) | (uint32_t)dst;
    uint32_t cf = (comb >> (cnt - 1)) & 1u;
    uint16_t r = (uint16_t)(comb >> cnt);
    c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (cf ? FLAG_CF : 0);
    if (cnt == 1 && (((r ^ dst) & 0x8000u) != 0)) c->eflags |= FLAG_OF;
    set_szp16(c, r);
    return r;
}

uint32_t alu_shrd32(CPU *c, uint32_t dst, uint32_t src, uint8_t cnt) {
    cnt &= 31;
    if (cnt == 0) return dst;
    uint32_t cf = (dst >> (cnt - 1)) & 1u;
    uint32_t r = (dst >> cnt) | (src << (32 - cnt));
    c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (cf ? FLAG_CF : 0);
    if (cnt == 1 && (((r ^ dst) & 0x80000000u) != 0)) c->eflags |= FLAG_OF;
    set_szp32(c, r);
    return r;
}

/* ---- Shared x87 FPU execution (used by both lifted C & fallback) ---- */
static void fpu_set_cc(CPU *c, double a, double b) {
    c->fpu_sw &= ~(0x4500u);
    if (isnan(a) || isnan(b)) {
        c->fpu_sw |= 0x4500u; /* C3=1, C2=1, C0=1 */
    } else if (a < b) {
        c->fpu_sw |= 0x0100u; /* C0=1 */
    } else if (a == b) {
        c->fpu_sw |= 0x4000u; /* C3=1 */
    }
}

static double read_f32(CPU *c, uint32_t ea) {
    uint32_t u = mem_r32(c, ea);
    float f;
    memcpy(&f, &u, 4);
    return (double)f;
}

static double read_f64(CPU *c, uint32_t ea) {
    uint64_t u = (uint64_t)mem_r32(c, ea) | ((uint64_t)mem_r32(c, ea + 4u) << 32);
    double d;
    memcpy(&d, &u, 8);
    return d;
}

static void write_f32(CPU *c, uint32_t ea, double v) {
    float f = (float)v;
    uint32_t u;
    memcpy(&u, &f, 4);
    mem_w32(c, ea, u);
}

static void write_f64(CPU *c, uint32_t ea, double v) {
    uint64_t u;
    memcpy(&u, &v, 8);
    mem_w32(c, ea, (uint32_t)u);
    mem_w32(c, ea + 4u, (uint32_t)(u >> 32));
}

void x86_fpu_exec(CPU *c, uint8_t op, uint8_t modrm, uint32_t ea) {
    int mod = (modrm >> 6) & 3;
    int reg = (modrm >> 3) & 7;
    int rm  = modrm & 7;
    double *st0 = fpu_reg(c, 0);

    if (mod != 3) {
        /* Memory operand */
        switch (op) {
            case 0xD8: { /* float32 arithmetic */
                double m = read_f32(c, ea);
                switch (reg) {
                    case 0: *st0 += m; break;
                    case 1: *st0 *= m; break;
                    case 2: fpu_set_cc(c, *st0, m); break;
                    case 3: fpu_set_cc(c, *st0, m); fpu_pop(c); break;
                    case 4: *st0 -= m; break;
                    case 5: *st0 = m - *st0; break;
                    case 6: *st0 /= m; break;
                    case 7: *st0 = m / *st0; break;
                }
                break;
            }
            case 0xD9: {
                switch (reg) {
                    case 0: fpu_push(c, read_f32(c, ea)); break;
                    case 2: write_f32(c, ea, *st0); break;
                    case 3: write_f32(c, ea, fpu_pop(c)); break;
                    case 5: c->fpu_cw = mem_r16(c, ea); break;
                    case 7: mem_w16(c, ea, c->fpu_cw); break;
                    default: break;
                }
                break;
            }
            case 0xDA: { /* int32 arithmetic */
                double m = (double)(int32_t)mem_r32(c, ea);
                switch (reg) {
                    case 0: *st0 += m; break;
                    case 1: *st0 *= m; break;
                    case 2: fpu_set_cc(c, *st0, m); break;
                    case 3: fpu_set_cc(c, *st0, m); fpu_pop(c); break;
                    case 4: *st0 -= m; break;
                    case 5: *st0 = m - *st0; break;
                    case 6: *st0 /= m; break;
                    case 7: *st0 = m / *st0; break;
                }
                break;
            }
            case 0xDB: { /* int32 load/store */
                switch (reg) {
                    case 0: fpu_push(c, (double)(int32_t)mem_r32(c, ea)); break;
                    case 2: mem_w32(c, ea, (uint32_t)(int32_t)llrint(*st0)); break;
                    case 3: mem_w32(c, ea, (uint32_t)(int32_t)llrint(fpu_pop(c))); break;
                    default: break;
                }
                break;
            }
            case 0xDC: { /* float64 arithmetic */
                double m = read_f64(c, ea);
                switch (reg) {
                    case 0: *st0 += m; break;
                    case 1: *st0 *= m; break;
                    case 2: fpu_set_cc(c, *st0, m); break;
                    case 3: fpu_set_cc(c, *st0, m); fpu_pop(c); break;
                    case 4: *st0 -= m; break;
                    case 5: *st0 = m - *st0; break;
                    case 6: *st0 /= m; break;
                    case 7: *st0 = m / *st0; break;
                }
                break;
            }
            case 0xDD: {
                switch (reg) {
                    case 0: fpu_push(c, read_f64(c, ea)); break;
                    case 2: write_f64(c, ea, *st0); break;
                    case 3: write_f64(c, ea, fpu_pop(c)); break;
                    case 7: mem_w16(c, ea, (uint16_t)((c->fpu_sw & ~0x3800u) | ((c->fpu_top & 7) << 11))); break;
                    default: break;
                }
                break;
            }
            case 0xDE: { /* int16 arithmetic */
                double m = (double)(int16_t)mem_r16(c, ea);
                switch (reg) {
                    case 0: *st0 += m; break;
                    case 1: *st0 *= m; break;
                    case 2: fpu_set_cc(c, *st0, m); break;
                    case 3: fpu_set_cc(c, *st0, m); fpu_pop(c); break;
                    case 4: *st0 -= m; break;
                    case 5: *st0 = m - *st0; break;
                    case 6: *st0 /= m; break;
                    case 7: *st0 = m / *st0; break;
                }
                break;
            }
            case 0xDF: { /* int16/int64 load/store */
                switch (reg) {
                    case 0: fpu_push(c, (double)(int16_t)mem_r16(c, ea)); break;
                    case 2: mem_w16(c, ea, (uint16_t)(int16_t)llrint(*st0)); break;
                    case 3: mem_w16(c, ea, (uint16_t)(int16_t)llrint(fpu_pop(c))); break;
                    case 5: {
                        uint64_t u = (uint64_t)mem_r32(c, ea) | ((uint64_t)mem_r32(c, ea + 4u) << 32);
                        fpu_push(c, (double)(int64_t)u);
                        break;
                    }
                    case 7: {
                        int64_t iv = llrint(fpu_pop(c));
                        mem_w32(c, ea, (uint32_t)iv);
                        mem_w32(c, ea + 4u, (uint32_t)((uint64_t)iv >> 32));
                        break;
                    }
                    default: break;
                }
                break;
            }
        }
        return;
    }

    /* Register-register FPU ops (mod == 3) */
    double *sti = fpu_reg(c, rm);
    switch (op) {
        case 0xD8:
            switch (reg) {
                case 0: *st0 += *sti; break;
                case 1: *st0 *= *sti; break;
                case 2: fpu_set_cc(c, *st0, *sti); break;
                case 3: fpu_set_cc(c, *st0, *sti); fpu_pop(c); break;
                case 4: *st0 -= *sti; break;
                case 5: *st0 = *sti - *st0; break;
                case 6: *st0 /= *sti; break;
                case 7: *st0 = *sti / *st0; break;
            }
            break;
        case 0xD9:
            if (reg == 0) { fpu_push(c, *sti); }
            else if (reg == 1) { double t = *st0; *st0 = *sti; *sti = t; }
            else if (modrm == 0xD0) { /* FNOP */ }
            else if (modrm == 0xE0) { *st0 = -*st0; }
            else if (modrm == 0xE1) { *st0 = fabs(*st0); }
            else if (modrm == 0xE4) { fpu_set_cc(c, *st0, 0.0); }
            else if (modrm == 0xE8) { fpu_push(c, 1.0); }
            else if (modrm == 0xEB) { fpu_push(c, 3.14159265358979323846); }
            else if (modrm == 0xEE) { fpu_push(c, 0.0); }
            else if (modrm == 0xFA) { *st0 = sqrt(*st0); }
            else if (modrm == 0xFB) { double v = *st0; *st0 = sin(v); fpu_push(c, cos(v)); }
            else if (modrm == 0xFC) { *st0 = rint(*st0); }
            else if (modrm == 0xFE) { *st0 = sin(*st0); }
            else if (modrm == 0xFF) { *st0 = cos(*st0); }
            break;
        case 0xDB:
            if (modrm == 0xE3) { /* FNINIT */
                c->fpu_top = 0; c->fpu_sw = 0; c->fpu_cw = 0x037F;
            }
            break;
        case 0xDC:
            switch (reg) {
                case 0: *sti += *st0; break;
                case 1: *sti *= *st0; break;
                case 4: *sti = *st0 - *sti; break;
                case 5: *sti -= *st0; break;
                case 6: *sti = *st0 / *sti; break;
                case 7: *sti /= *st0; break;
            }
            break;
        case 0xDD:
            switch (reg) {
                case 2: *sti = *st0; break;
                case 3: *sti = fpu_pop(c); break;
                case 4: fpu_set_cc(c, *st0, *sti); break;
                case 5: fpu_set_cc(c, *st0, *sti); fpu_pop(c); break;
            }
            break;
        case 0xDE:
            switch (reg) {
                case 0: *sti += *st0; fpu_pop(c); break;
                case 1: *sti *= *st0; fpu_pop(c); break;
                case 3: if (rm == 1) { fpu_set_cc(c, *st0, *fpu_reg(c, 1)); fpu_pop(c); fpu_pop(c); } break;
                case 4: *sti = *st0 - *sti; fpu_pop(c); break;
                case 5: *sti -= *st0; fpu_pop(c); break;
                case 6: *sti = *st0 / *sti; fpu_pop(c); break;
                case 7: *sti /= *st0; fpu_pop(c); break;
            }
            break;
        case 0xDF:
            if (modrm == 0xE0) { /* FNSTSW AX */
                set_r16(c, REG_EAX, (uint16_t)((c->fpu_sw & ~0x3800u) | ((c->fpu_top & 7) << 11)));
            }
            break;
    }
}

/* ---- Shared String Operations (MOVS/CMPS/STOS/LODS/SCAS) ---- */
void x86_string_op(CPU *c, uint8_t op, int opsize, int rep) {
    int32_t step = (c->eflags & FLAG_DF) ? -opsize : opsize;
    uint32_t count = rep ? c->r[REG_ECX] : 1u;
    if (rep && count == 0) return;

    /* Fast path for REP MOVS / REP STOS when DF=0 and outside VGA aperture */
    if (rep && step > 0) {
        if ((op == 0xA4 || op == 0xA5)) {
            uint32_t bytes = count * (uint32_t)opsize;
            uint32_t src = c->r[REG_ESI], dst = c->r[REG_EDI];
            bool src_vga = (src < 0xC0000u && src + bytes > 0xA0000u);
            bool dst_vga = (dst < 0xC0000u && dst + bytes > 0xA0000u);
            if (!src_vga && !dst_vga && src + bytes <= c->mem_size && dst + bytes <= c->mem_size) {
                memmove(c->mem + dst, c->mem + src, bytes);
                c->r[REG_ESI] += bytes;
                c->r[REG_EDI] += bytes;
                c->r[REG_ECX] = 0;
                return;
            }
        } else if (op == 0xAA) {
            uint32_t dst = c->r[REG_EDI];
            bool dst_vga = (dst < 0xC0000u && dst + count > 0xA0000u);
            if (!dst_vga && dst + count <= c->mem_size) {
                memset(c->mem + dst, (uint8_t)c->r[REG_EAX], count);
                c->r[REG_EDI] += count;
                c->r[REG_ECX] = 0;
                return;
            }
        }
    }

    while (count--) {
        switch (op) {
            case 0xA4: /* MOVSB */
                mem_w8(c, c->r[REG_EDI], mem_r8(c, c->r[REG_ESI]));
                c->r[REG_ESI] += (uint32_t)step;
                c->r[REG_EDI] += (uint32_t)step;
                break;
            case 0xA5: /* MOVSW/MOVSD */
                if (opsize == 2) mem_w16(c, c->r[REG_EDI], mem_r16(c, c->r[REG_ESI]));
                else mem_w32(c, c->r[REG_EDI], mem_r32(c, c->r[REG_ESI]));
                c->r[REG_ESI] += (uint32_t)step;
                c->r[REG_EDI] += (uint32_t)step;
                break;
            case 0xA6: /* CMPSB */
                (void)alu_sub8(c, mem_r8(c, c->r[REG_ESI]), mem_r8(c, c->r[REG_EDI]), 0);
                c->r[REG_ESI] += (uint32_t)step;
                c->r[REG_EDI] += (uint32_t)step;
                if (rep == 1 && (c->eflags & FLAG_ZF)) goto done_rep; /* REPNE */
                if (rep == 2 && !(c->eflags & FLAG_ZF)) goto done_rep; /* REPE */
                break;
            case 0xA7: /* CMPSW/CMPSD */
                if (opsize == 2) (void)alu_sub16(c, mem_r16(c, c->r[REG_ESI]), mem_r16(c, c->r[REG_EDI]), 0);
                else (void)alu_sub32(c, mem_r32(c, c->r[REG_ESI]), mem_r32(c, c->r[REG_EDI]), 0);
                c->r[REG_ESI] += (uint32_t)step;
                c->r[REG_EDI] += (uint32_t)step;
                if (rep == 1 && (c->eflags & FLAG_ZF)) goto done_rep;
                if (rep == 2 && !(c->eflags & FLAG_ZF)) goto done_rep;
                break;
            case 0xAA: /* STOSB */
                mem_w8(c, c->r[REG_EDI], (uint8_t)c->r[REG_EAX]);
                c->r[REG_EDI] += (uint32_t)step;
                break;
            case 0xAB: /* STOSW/STOSD */
                if (opsize == 2) mem_w16(c, c->r[REG_EDI], (uint16_t)c->r[REG_EAX]);
                else mem_w32(c, c->r[REG_EDI], c->r[REG_EAX]);
                c->r[REG_EDI] += (uint32_t)step;
                break;
            case 0xAC: /* LODSB */
                set_r8(c, REG_EAX, mem_r8(c, c->r[REG_ESI]));
                c->r[REG_ESI] += (uint32_t)step;
                break;
            case 0xAD: /* LODSW/LODSD */
                if (opsize == 2) set_r16(c, REG_EAX, mem_r16(c, c->r[REG_ESI]));
                else set_r32(c, REG_EAX, mem_r32(c, c->r[REG_ESI]));
                c->r[REG_ESI] += (uint32_t)step;
                break;
            case 0xAE: /* SCASB */
                (void)alu_sub8(c, (uint8_t)c->r[REG_EAX], mem_r8(c, c->r[REG_EDI]), 0);
                c->r[REG_EDI] += (uint32_t)step;
                if (rep == 1 && (c->eflags & FLAG_ZF)) goto done_rep;
                if (rep == 2 && !(c->eflags & FLAG_ZF)) goto done_rep;
                break;
            case 0xAF: /* SCASW/SCASD */
                if (opsize == 2) (void)alu_sub16(c, (uint16_t)c->r[REG_EAX], mem_r16(c, c->r[REG_EDI]), 0);
                else (void)alu_sub32(c, c->r[REG_EAX], mem_r32(c, c->r[REG_EDI]), 0);
                c->r[REG_EDI] += (uint32_t)step;
                if (rep == 1 && (c->eflags & FLAG_ZF)) goto done_rep;
                if (rep == 2 && !(c->eflags & FLAG_ZF)) goto done_rep;
                break;
        }
    }
    if (rep) c->r[REG_ECX] = 0;
    return;
done_rep:
    if (rep) c->r[REG_ECX] = count;
}

/* ---- Fallback x86-32 decoder for dynamically loaded code or missed indirect targets ---- */
static uint8_t fetch8(CPU *c) { uint8_t v = mem_r8(c, c->eip); c->eip += 1; return v; }
static uint16_t fetch16(CPU *c) { uint16_t v = mem_r16(c, c->eip); c->eip += 2; return v; }
static uint32_t fetch32(CPU *c) { uint32_t v = mem_r32(c, c->eip); c->eip += 4; return v; }

static uint32_t decode_ea32(CPU *c, uint8_t modrm) {
    int mod = (modrm >> 6) & 3;
    int rm  = modrm & 7;
    uint32_t ea = 0;
    if (rm == 4) {
        uint8_t sib = fetch8(c);
        int scale = (sib >> 6) & 3;
        int idx   = (sib >> 3) & 7;
        int base  = sib & 7;
        if (base == 5 && mod == 0) {
            ea = fetch32(c);
        } else {
            ea = c->r[base];
        }
        if (idx != 4) ea += c->r[idx] << scale;
    } else if (mod == 0 && rm == 5) {
        return fetch32(c);
    } else {
        ea = c->r[rm];
    }
    if (mod == 1) ea += (uint32_t)(int32_t)(int8_t)fetch8(c);
    else if (mod == 2) ea += fetch32(c);
    return ea;
}

static uint32_t decode_ea16(CPU *c, uint8_t modrm) {
    int mod = (modrm >> 6) & 3;
    int rm  = modrm & 7;
    uint16_t ea = 0;
    if (mod == 0 && rm == 6) return (uint32_t)fetch16(c);
    switch (rm) {
        case 0: ea = (uint16_t)(c->r[REG_EBX] + c->r[REG_ESI]); break;
        case 1: ea = (uint16_t)(c->r[REG_EBX] + c->r[REG_EDI]); break;
        case 2: ea = (uint16_t)(c->r[REG_EBP] + c->r[REG_ESI]); break;
        case 3: ea = (uint16_t)(c->r[REG_EBP] + c->r[REG_EDI]); break;
        case 4: ea = (uint16_t)c->r[REG_ESI]; break;
        case 5: ea = (uint16_t)c->r[REG_EDI]; break;
        case 6: ea = (uint16_t)c->r[REG_EBP]; break;
        case 7: ea = (uint16_t)c->r[REG_EBX]; break;
    }
    if (mod == 1) ea = (uint16_t)(ea + (int16_t)(int8_t)fetch8(c));
    else if (mod == 2) ea = (uint16_t)(ea + fetch16(c));
    return (uint32_t)ea;
}

static inline uint32_t decode_ea(CPU *c, uint8_t modrm, bool addr16) {
    return addr16 ? decode_ea16(c, modrm) : decode_ea32(c, modrm);
}

static uint32_t read_rm(CPU *c, uint8_t modrm, uint32_t ea, int sz) {
    if ((modrm >> 6) == 3) {
        int rm = modrm & 7;
        if (sz == 1) return get_r8(c, rm);
        if (sz == 2) return get_r16(c, rm);
        return get_r32(c, rm);
    }
    if (sz == 1) return mem_r8(c, ea);
    if (sz == 2) return mem_r16(c, ea);
    return mem_r32(c, ea);
}

static void write_rm(CPU *c, uint8_t modrm, uint32_t ea, int sz, uint32_t v) {
    if ((modrm >> 6) == 3) {
        int rm = modrm & 7;
        if (sz == 1) set_r8(c, rm, (uint8_t)v);
        else if (sz == 2) set_r16(c, rm, (uint16_t)v);
        else set_r32(c, rm, v);
        return;
    }
    if (sz == 1) mem_w8(c, ea, (uint8_t)v);
    else if (sz == 2) mem_w16(c, ea, (uint16_t)v);
    else mem_w32(c, ea, v);
}

void x86_interp_step(CPU *c) {
    uint32_t start_eip = c->eip;
    bool op16 = false;
    bool addr16 = false;
    int rep = 0; /* 1=REPNE, 2=REPE */
    uint8_t op;

    for (;;) {
        op = fetch8(c);
        if (op == 0x66) op16 = true;
        else if (op == 0x67) addr16 = true;
        else if (op == 0xF2) rep = 1;
        else if (op == 0xF3) rep = 2;
        else if (op == 0x26 || op == 0x2E || op == 0x36 || op == 0x3E || op == 0x64 || op == 0x65 || op == 0xF0) continue;
        else break;
    }

    int sz = op16 ? 2 : 4;
    c->fallback_count++;

    /* ALU r/m, r and r, r/m and AL/EAX, imm (0x00..0x3D) */
    if (op < 0x40 && (op & 7) < 6) {
        int alu = (op >> 3) & 7;
        int form = op & 7;
        if (form == 0 || form == 2) {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            int reg = (m >> 3) & 7;
            if (form == 0) {
                uint8_t r = alu_op8(c, alu, (uint8_t)read_rm(c, m, ea, 1), get_r8(c, reg));
                if (alu != 7) write_rm(c, m, ea, 1, r);
            } else {
                uint8_t r = alu_op8(c, alu, get_r8(c, reg), (uint8_t)read_rm(c, m, ea, 1));
                if (alu != 7) set_r8(c, reg, r);
            }
            return;
        }
        if (form == 1 || form == 3) {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            int reg = (m >> 3) & 7;
            if (sz == 2) {
                if (form == 1) {
                    uint16_t r = alu_op16(c, alu, (uint16_t)read_rm(c, m, ea, 2), get_r16(c, reg));
                    if (alu != 7) write_rm(c, m, ea, 2, r);
                } else {
                    uint16_t r = alu_op16(c, alu, get_r16(c, reg), (uint16_t)read_rm(c, m, ea, 2));
                    if (alu != 7) set_r16(c, reg, r);
                }
            } else {
                if (form == 1) {
                    uint32_t r = alu_op32(c, alu, read_rm(c, m, ea, 4), get_r32(c, reg));
                    if (alu != 7) write_rm(c, m, ea, 4, r);
                } else {
                    uint32_t r = alu_op32(c, alu, get_r32(c, reg), read_rm(c, m, ea, 4));
                    if (alu != 7) set_r32(c, reg, r);
                }
            }
            return;
        }
        if (form == 4) {
            uint8_t imm = fetch8(c);
            uint8_t r = alu_op8(c, alu, get_r8(c, REG_EAX), imm);
            if (alu != 7) set_r8(c, REG_EAX, r);
            return;
        }
        if (form == 5) {
            if (sz == 2) {
                uint16_t imm = fetch16(c);
                uint16_t r = alu_op16(c, alu, get_r16(c, REG_EAX), imm);
                if (alu != 7) set_r16(c, REG_EAX, r);
            } else {
                uint32_t imm = fetch32(c);
                uint32_t r = alu_op32(c, alu, get_r32(c, REG_EAX), imm);
                if (alu != 7) set_r32(c, REG_EAX, r);
            }
            return;
        }
    }

    switch (op) {
        case 0x06: push32(c, c->es); return;
        case 0x07: c->es = (uint16_t)pop32(c); return;
        case 0x0E: push32(c, c->cs); return;
        case 0x16: push32(c, c->ss); return;
        case 0x17: c->ss = (uint16_t)pop32(c); return;
        case 0x1E: push32(c, c->ds); return;
        case 0x1F: c->ds = (uint16_t)pop32(c); return;

        case 0x40: case 0x41: case 0x42: case 0x43:
        case 0x44: case 0x45: case 0x46: case 0x47: {
            int reg = op & 7;
            if (sz == 2) set_r16(c, reg, alu_inc16(c, get_r16(c, reg)));
            else set_r32(c, reg, alu_inc32(c, get_r32(c, reg)));
            return;
        }
        case 0x48: case 0x49: case 0x4A: case 0x4B:
        case 0x4C: case 0x4D: case 0x4E: case 0x4F: {
            int reg = op & 7;
            if (sz == 2) set_r16(c, reg, alu_dec16(c, get_r16(c, reg)));
            else set_r32(c, reg, alu_dec32(c, get_r32(c, reg)));
            return;
        }
        case 0x50: case 0x51: case 0x52: case 0x53:
        case 0x54: case 0x55: case 0x56: case 0x57: {
            int reg = op & 7;
            if (sz == 2) push16(c, get_r16(c, reg));
            else push32(c, get_r32(c, reg));
            return;
        }
        case 0x58: case 0x59: case 0x5A: case 0x5B:
        case 0x5C: case 0x5D: case 0x5E: case 0x5F: {
            int reg = op & 7;
            if (sz == 2) set_r16(c, reg, pop16(c));
            else set_r32(c, reg, pop32(c));
            return;
        }
        case 0x60: { /* PUSHAD */
            uint32_t old_esp = c->r[REG_ESP];
            push32(c, c->r[REG_EAX]); push32(c, c->r[REG_ECX]);
            push32(c, c->r[REG_EDX]); push32(c, c->r[REG_EBX]);
            push32(c, old_esp);       push32(c, c->r[REG_EBP]);
            push32(c, c->r[REG_ESI]); push32(c, c->r[REG_EDI]);
            return;
        }
        case 0x61: { /* POPAD */
            c->r[REG_EDI] = pop32(c); c->r[REG_ESI] = pop32(c);
            c->r[REG_EBP] = pop32(c); (void)pop32(c);
            c->r[REG_EBX] = pop32(c); c->r[REG_EDX] = pop32(c);
            c->r[REG_ECX] = pop32(c); c->r[REG_EAX] = pop32(c);
            return;
        }
        case 0x68:
            if (sz == 2) push16(c, fetch16(c)); else push32(c, fetch32(c));
            return;
        case 0x6A: {
            int32_t imm = (int8_t)fetch8(c);
            if (sz == 2) push16(c, (uint16_t)imm); else push32(c, (uint32_t)imm);
            return;
        }
        case 0x69: case 0x6B: { /* IMUL r, r/m, imm */
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            int reg = (m >> 3) & 7;
            if (sz == 2) {
                int16_t a = (int16_t)read_rm(c, m, ea, 2);
                int16_t b = (op == 0x6B) ? (int16_t)(int8_t)fetch8(c) : (int16_t)fetch16(c);
                int32_t p = (int32_t)a * (int32_t)b;
                set_r16(c, reg, (uint16_t)p);
                bool ov = (p != (int16_t)p);
                c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (ov ? (FLAG_CF | FLAG_OF) : 0);
            } else {
                int32_t a = (int32_t)read_rm(c, m, ea, 4);
                int32_t b = (op == 0x6B) ? (int32_t)(int8_t)fetch8(c) : (int32_t)fetch32(c);
                int64_t p = (int64_t)a * (int64_t)b;
                set_r32(c, reg, (uint32_t)p);
                bool ov = (p != (int32_t)p);
                c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (ov ? (FLAG_CF | FLAG_OF) : 0);
            }
            return;
        }
        case 0x70: case 0x71: case 0x72: case 0x73:
        case 0x74: case 0x75: case 0x76: case 0x77:
        case 0x78: case 0x79: case 0x7A: case 0x7B:
        case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
            int8_t rel = (int8_t)fetch8(c);
            if (cond_eval(c, op & 15)) c->eip += (uint32_t)(int32_t)rel;
            return;
        }
        case 0x80: case 0x82: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            uint8_t imm = fetch8(c);
            int alu = (m >> 3) & 7;
            uint8_t r = alu_op8(c, alu, (uint8_t)read_rm(c, m, ea, 1), imm);
            if (alu != 7) write_rm(c, m, ea, 1, r);
            return;
        }
        case 0x81: case 0x83: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            int alu = (m >> 3) & 7;
            if (sz == 2) {
                uint16_t imm = (op == 0x83) ? (uint16_t)(int16_t)(int8_t)fetch8(c) : fetch16(c);
                uint16_t r = alu_op16(c, alu, (uint16_t)read_rm(c, m, ea, 2), imm);
                if (alu != 7) write_rm(c, m, ea, 2, r);
            } else {
                uint32_t imm = (op == 0x83) ? (uint32_t)(int32_t)(int8_t)fetch8(c) : fetch32(c);
                uint32_t r = alu_op32(c, alu, read_rm(c, m, ea, 4), imm);
                if (alu != 7) write_rm(c, m, ea, 4, r);
            }
            return;
        }
        case 0x84: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            (void)alu_logic8(c, (uint8_t)read_rm(c, m, ea, 1) & get_r8(c, (m >> 3) & 7));
            return;
        }
        case 0x85: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            if (sz == 2) (void)alu_logic16(c, (uint16_t)read_rm(c, m, ea, 2) & get_r16(c, (m >> 3) & 7));
            else (void)alu_logic32(c, read_rm(c, m, ea, 4) & get_r32(c, (m >> 3) & 7));
            return;
        }
        case 0x86: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            int reg = (m >> 3) & 7;
            uint8_t a = (uint8_t)read_rm(c, m, ea, 1), b = get_r8(c, reg);
            write_rm(c, m, ea, 1, b); set_r8(c, reg, a);
            return;
        }
        case 0x87: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            int reg = (m >> 3) & 7;
            if (sz == 2) {
                uint16_t a = (uint16_t)read_rm(c, m, ea, 2), b = get_r16(c, reg);
                write_rm(c, m, ea, 2, b); set_r16(c, reg, a);
            } else {
                uint32_t a = read_rm(c, m, ea, 4), b = get_r32(c, reg);
                write_rm(c, m, ea, 4, b); set_r32(c, reg, a);
            }
            return;
        }
        case 0x88: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            write_rm(c, m, ea, 1, get_r8(c, (m >> 3) & 7));
            return;
        }
        case 0x89: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            write_rm(c, m, ea, sz, sz == 2 ? get_r16(c, (m >> 3) & 7) : get_r32(c, (m >> 3) & 7));
            return;
        }
        case 0x8A: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            set_r8(c, (m >> 3) & 7, (uint8_t)read_rm(c, m, ea, 1));
            return;
        }
        case 0x8B: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            if (sz == 2) set_r16(c, (m >> 3) & 7, (uint16_t)read_rm(c, m, ea, 2));
            else set_r32(c, (m >> 3) & 7, read_rm(c, m, ea, 4));
            return;
        }
        case 0x8C: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            write_rm(c, m, ea, 2, get_sreg(c, (m >> 3) & 7));
            return;
        }
        case 0x8D: { /* LEA */
            uint8_t m = fetch8(c);
            uint32_t ea = decode_ea(c, m, addr16);
            if (sz == 2) set_r16(c, (m >> 3) & 7, (uint16_t)ea);
            else set_r32(c, (m >> 3) & 7, ea);
            return;
        }
        case 0x8E: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            set_sreg(c, (m >> 3) & 7, (uint16_t)read_rm(c, m, ea, 2));
            return;
        }
        case 0x8F: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            write_rm(c, m, ea, sz, sz == 2 ? pop16(c) : pop32(c));
            return;
        }
        case 0x90: return; /* NOP */
        case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: {
            int reg = op & 7;
            if (sz == 2) { uint16_t t = get_r16(c, 0); set_r16(c, 0, get_r16(c, reg)); set_r16(c, reg, t); }
            else { uint32_t t = c->r[0]; c->r[0] = c->r[reg]; c->r[reg] = t; }
            return;
        }
        case 0x98: /* CBW / CWDE */
            if (sz == 2) set_r16(c, 0, (uint16_t)(int16_t)(int8_t)get_r8(c, 0));
            else set_r32(c, 0, (uint32_t)(int32_t)(int16_t)get_r16(c, 0));
            return;
        case 0x99: /* CWD / CDQ */
            if (sz == 2) set_r16(c, REG_EDX, (get_r16(c, 0) & 0x8000u) ? 0xFFFFu : 0u);
            else set_r32(c, REG_EDX, (c->r[0] & 0x80000000u) ? 0xFFFFFFFFu : 0u);
            return;
        case 0x9B: return; /* WAIT */
        case 0x9C: if (sz == 2) push16(c, (uint16_t)c->eflags); else push32(c, c->eflags); return;
        case 0x9D: if (sz == 2) c->eflags = (c->eflags & 0xFFFF0000u) | pop16(c); else c->eflags = pop32(c); return;
        case 0x9E: c->eflags = (c->eflags & ~0xD5u) | (get_r8(c, 4) & 0xD5u); return; /* SAHF */
        case 0x9F: set_r8(c, 4, (uint8_t)((c->eflags & 0xD5u) | 2u)); return; /* LAHF */
        case 0xA0: { uint32_t a = addr16 ? fetch16(c) : fetch32(c); set_r8(c, 0, mem_r8(c, a)); return; }
        case 0xA1: { uint32_t a = addr16 ? fetch16(c) : fetch32(c); if (sz == 2) set_r16(c, 0, mem_r16(c, a)); else set_r32(c, 0, mem_r32(c, a)); return; }
        case 0xA2: { uint32_t a = addr16 ? fetch16(c) : fetch32(c); mem_w8(c, a, get_r8(c, 0)); return; }
        case 0xA3: { uint32_t a = addr16 ? fetch16(c) : fetch32(c); if (sz == 2) mem_w16(c, a, get_r16(c, 0)); else mem_w32(c, a, c->r[0]); return; }
        case 0xA4: case 0xA6: case 0xAA: case 0xAC: case 0xAE:
            x86_string_op(c, op, 1, rep); return;
        case 0xA5: case 0xA7: case 0xAB: case 0xAD: case 0xAF:
            x86_string_op(c, op, sz, rep); return;
        case 0xA8: (void)alu_logic8(c, get_r8(c, 0) & fetch8(c)); return;
        case 0xA9: if (sz == 2) (void)alu_logic16(c, get_r16(c, 0) & fetch16(c)); else (void)alu_logic32(c, c->r[0] & fetch32(c)); return;
        case 0xB0: case 0xB1: case 0xB2: case 0xB3:
        case 0xB4: case 0xB5: case 0xB6: case 0xB7:
            set_r8(c, op & 7, fetch8(c)); return;
        case 0xB8: case 0xB9: case 0xBA: case 0xBB:
        case 0xBC: case 0xBD: case 0xBE: case 0xBF:
            if (sz == 2) set_r16(c, op & 7, fetch16(c)); else set_r32(c, op & 7, fetch32(c)); return;
        case 0xC0: case 0xD0: case 0xD2: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            uint8_t cnt = (op == 0xC0) ? fetch8(c) : (op == 0xD0 ? 1 : get_r8(c, REG_ECX));
            write_rm(c, m, ea, 1, alu_shift8(c, (m >> 3) & 7, (uint8_t)read_rm(c, m, ea, 1), cnt));
            return;
        }
        case 0xC1: case 0xD1: case 0xD3: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            uint8_t cnt = (op == 0xC1) ? fetch8(c) : (op == 0xD1 ? 1 : get_r8(c, REG_ECX));
            if (sz == 2) write_rm(c, m, ea, 2, alu_shift16(c, (m >> 3) & 7, (uint16_t)read_rm(c, m, ea, 2), cnt));
            else write_rm(c, m, ea, 4, alu_shift32(c, (m >> 3) & 7, read_rm(c, m, ea, 4), cnt));
            return;
        }
        case 0xC2: { uint16_t imm = fetch16(c); c->eip = pop32(c); c->r[REG_ESP] += imm; return; }
        case 0xC3: c->eip = pop32(c); return;
        case 0xC6: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            write_rm(c, m, ea, 1, fetch8(c));
            return;
        }
        case 0xC7: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            write_rm(c, m, ea, sz, sz == 2 ? fetch16(c) : fetch32(c));
            return;
        }
        case 0xC8: { /* ENTER imm16, imm8 */
            uint16_t alloc_sz = fetch16(c);
            uint8_t  level    = fetch8(c) & 31u;
            push32(c, c->r[REG_EBP]);
            uint32_t frame_temp = c->r[REG_ESP];
            if (level > 0) {
                for (uint8_t i = 1; i < level; i++) {
                    c->r[REG_EBP] -= 4u;
                    push32(c, mem_r32(c, c->r[REG_EBP]));
                }
                push32(c, frame_temp);
            }
            c->r[REG_EBP] = frame_temp;
            c->r[REG_ESP] -= alloc_sz;
            return;
        }
        case 0xC9: c->r[REG_ESP] = c->r[REG_EBP]; c->r[REG_EBP] = pop32(c); return;
        case 0xCB: { /* RETF */
            c->eip = pop32(c);
            c->cs = (uint16_t)pop32(c);
            return;
        }
        case 0xCD: cpu_int(c, fetch8(c)); return;
        case 0xCF: { /* IRETD */
            c->eip = pop32(c);
            c->cs = (uint16_t)pop32(c);
            c->eflags = pop32(c);
            return;
        }
        case 0xD7: set_r8(c, 0, mem_r8(c, c->r[REG_EBX] + get_r8(c, 0))); return;
        case 0xD8: case 0xD9: case 0xDA: case 0xDB:
        case 0xDC: case 0xDD: case 0xDE: case 0xDF: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            x86_fpu_exec(c, op, m, ea);
            return;
        }
        case 0xE0: case 0xE1: case 0xE2: {
            int8_t rel = (int8_t)fetch8(c);
            c->r[REG_ECX]--;
            bool take = (c->r[REG_ECX] != 0);
            if (op == 0xE0) take = take && !(c->eflags & FLAG_ZF);
            else if (op == 0xE1) take = take && (c->eflags & FLAG_ZF);
            if (take) c->eip += (uint32_t)(int32_t)rel;
            return;
        }
        case 0xE3: {
            int8_t rel = (int8_t)fetch8(c);
            if (c->r[REG_ECX] == 0) c->eip += (uint32_t)(int32_t)rel;
            return;
        }
        case 0xE4: set_r8(c, 0, io_in8(c, fetch8(c))); return;
        case 0xE5: if (sz == 2) set_r16(c, 0, io_in16(c, fetch8(c))); else set_r32(c, 0, io_in32(c, fetch8(c))); return;
        case 0xE6: io_out8(c, fetch8(c), get_r8(c, 0)); return;
        case 0xE7: if (sz == 2) io_out16(c, fetch8(c), get_r16(c, 0)); else io_out32(c, fetch8(c), c->r[0]); return;
        case 0xE8: { int32_t rel = (int32_t)fetch32(c); push32(c, c->eip); c->eip += (uint32_t)rel; return; }
        case 0xE9: { int32_t rel = (int32_t)fetch32(c); c->eip += (uint32_t)rel; return; }
        case 0xEB: { int8_t rel = (int8_t)fetch8(c); c->eip += (uint32_t)(int32_t)rel; return; }
        case 0xEC: set_r8(c, 0, io_in8(c, get_r16(c, REG_EDX))); return;
        case 0xED: if (sz == 2) set_r16(c, 0, io_in16(c, get_r16(c, REG_EDX))); else set_r32(c, 0, io_in32(c, get_r16(c, REG_EDX))); return;
        case 0xEE: io_out8(c, get_r16(c, REG_EDX), get_r8(c, 0)); return;
        case 0xEF: if (sz == 2) io_out16(c, get_r16(c, REG_EDX), get_r16(c, 0)); else io_out32(c, get_r16(c, REG_EDX), c->r[0]); return;
        case 0xF5: c->eflags ^= FLAG_CF; return;
        case 0xF6: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            uint8_t v = (uint8_t)read_rm(c, m, ea, 1);
            switch ((m >> 3) & 7) {
                case 0: case 1: (void)alu_logic8(c, v & fetch8(c)); break;
                case 2: write_rm(c, m, ea, 1, (uint8_t)~v); break;
                case 3: write_rm(c, m, ea, 1, alu_sub8(c, 0, v, 0)); break;
                case 4: {
                    uint16_t p = (uint16_t)get_r8(c, 0) * (uint16_t)v;
                    set_r16(c, 0, p);
                    bool ov = (p >> 8) != 0;
                    c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (ov ? (FLAG_CF | FLAG_OF) : 0);
                    break;
                }
                case 5: {
                    int16_t p = (int16_t)(int8_t)get_r8(c, 0) * (int16_t)(int8_t)v;
                    set_r16(c, 0, (uint16_t)p);
                    bool ov = (p != (int8_t)p);
                    c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (ov ? (FLAG_CF | FLAG_OF) : 0);
                    break;
                }
                case 6: {
                    if (v != 0) {
                        uint16_t ax = get_r16(c, 0);
                        set_r8(c, 0, (uint8_t)(ax / v));
                        set_r8(c, 4, (uint8_t)(ax % v));
                    }
                    break;
                }
                case 7: {
                    if (v != 0) {
                        int16_t ax = (int16_t)get_r16(c, 0);
                        int8_t sv = (int8_t)v;
                        set_r8(c, 0, (uint8_t)(int8_t)(ax / sv));
                        set_r8(c, 4, (uint8_t)(int8_t)(ax % sv));
                    }
                    break;
                }
            }
            return;
        }
        case 0xF7: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            uint32_t v = read_rm(c, m, ea, sz);
            switch ((m >> 3) & 7) {
                case 0: case 1:
                    if (sz == 2) (void)alu_logic16(c, (uint16_t)v & fetch16(c));
                    else (void)alu_logic32(c, v & fetch32(c));
                    break;
                case 2: write_rm(c, m, ea, sz, ~v); break;
                case 3:
                    if (sz == 2) write_rm(c, m, ea, 2, alu_sub16(c, 0, (uint16_t)v, 0));
                    else write_rm(c, m, ea, 4, alu_sub32(c, 0, v, 0));
                    break;
                case 4:
                    if (sz == 2) {
                        uint32_t p = (uint32_t)get_r16(c, 0) * (uint32_t)(uint16_t)v;
                        set_r16(c, 0, (uint16_t)p); set_r16(c, REG_EDX, (uint16_t)(p >> 16));
                        bool ov = (p >> 16) != 0;
                        c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (ov ? (FLAG_CF | FLAG_OF) : 0);
                    } else {
                        uint64_t p = (uint64_t)c->r[0] * (uint64_t)v;
                        c->r[0] = (uint32_t)p; c->r[REG_EDX] = (uint32_t)(p >> 32);
                        bool ov = (p >> 32) != 0;
                        c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (ov ? (FLAG_CF | FLAG_OF) : 0);
                    }
                    break;
                case 5:
                    if (sz == 2) {
                        int32_t p = (int32_t)(int16_t)get_r16(c, 0) * (int32_t)(int16_t)v;
                        set_r16(c, 0, (uint16_t)p); set_r16(c, REG_EDX, (uint16_t)((uint32_t)p >> 16));
                        bool ov = (p != (int16_t)p);
                        c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (ov ? (FLAG_CF | FLAG_OF) : 0);
                    } else {
                        int64_t p = (int64_t)(int32_t)c->r[0] * (int64_t)(int32_t)v;
                        c->r[0] = (uint32_t)p; c->r[REG_EDX] = (uint32_t)((uint64_t)p >> 32);
                        bool ov = (p != (int32_t)p);
                        c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (ov ? (FLAG_CF | FLAG_OF) : 0);
                    }
                    break;
                case 6:
                    if (v != 0) {
                        if (sz == 2) {
                            uint32_t num = ((uint32_t)get_r16(c, REG_EDX) << 16) | get_r16(c, 0);
                            set_r16(c, 0, (uint16_t)(num / (uint16_t)v));
                            set_r16(c, REG_EDX, (uint16_t)(num % (uint16_t)v));
                        } else {
                            uint64_t num = ((uint64_t)c->r[REG_EDX] << 32) | c->r[0];
                            c->r[0] = (uint32_t)(num / v);
                            c->r[REG_EDX] = (uint32_t)(num % v);
                        }
                    }
                    break;
                case 7:
                    if (v != 0) {
                        if (sz == 2) {
                            int32_t num = (int32_t)(((uint32_t)get_r16(c, REG_EDX) << 16) | get_r16(c, 0));
                            int16_t sv = (int16_t)v;
                            set_r16(c, 0, (uint16_t)(int16_t)(num / sv));
                            set_r16(c, REG_EDX, (uint16_t)(int16_t)(num % sv));
                        } else {
                            int64_t num = (int64_t)(((uint64_t)c->r[REG_EDX] << 32) | c->r[0]);
                            int32_t sv = (int32_t)v;
                            c->r[0] = (uint32_t)(int32_t)(num / sv);
                            c->r[REG_EDX] = (uint32_t)(int32_t)(num % sv);
                        }
                    }
                    break;
            }
            return;
        }
        case 0xF8: c->eflags &= ~FLAG_CF; return;
        case 0xF9: c->eflags |= FLAG_CF; return;
        case 0xFA: c->eflags &= ~FLAG_IF; return;
        case 0xFB: c->eflags |= FLAG_IF; return;
        case 0xFC: c->eflags &= ~FLAG_DF; return;
        case 0xFD: c->eflags |= FLAG_DF; return;
        case 0xFE: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            uint8_t v = (uint8_t)read_rm(c, m, ea, 1);
            if (((m >> 3) & 7) == 0) write_rm(c, m, ea, 1, alu_inc8(c, v));
            else write_rm(c, m, ea, 1, alu_dec8(c, v));
            return;
        }
        case 0xFF: {
            uint8_t m = fetch8(c);
            uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
            switch ((m >> 3) & 7) {
                case 0: write_rm(c, m, ea, sz, sz == 2 ? alu_inc16(c, (uint16_t)read_rm(c, m, ea, 2)) : alu_inc32(c, read_rm(c, m, ea, 4))); break;
                case 1: write_rm(c, m, ea, sz, sz == 2 ? alu_dec16(c, (uint16_t)read_rm(c, m, ea, 2)) : alu_dec32(c, read_rm(c, m, ea, 4))); break;
                case 2: { uint32_t tgt = read_rm(c, m, ea, 4); push32(c, c->eip); c->eip = tgt; break; }
                case 4: c->eip = read_rm(c, m, ea, 4); break;
                case 6: if (sz == 2) push16(c, (uint16_t)read_rm(c, m, ea, 2)); else push32(c, read_rm(c, m, ea, 4)); break;
                default: break;
            }
            return;
        }
        case 0x0F: {
            uint8_t op2 = fetch8(c);
            if ((op2 & 0xF0) == 0x80) {
                int32_t rel = (int32_t)fetch32(c);
                if (cond_eval(c, op2 & 15)) c->eip += (uint32_t)rel;
                return;
            }
            if ((op2 & 0xF0) == 0x90) {
                uint8_t m = fetch8(c);
                uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
                write_rm(c, m, ea, 1, cond_eval(c, op2 & 15) ? 1u : 0u);
                return;
            }
            switch (op2) {
                case 0xA0: push32(c, c->fs); return;
                case 0xA1: c->fs = (uint16_t)pop32(c); return;
                case 0xA8: push32(c, c->gs); return;
                case 0xA9: c->gs = (uint16_t)pop32(c); return;
                case 0xAF: { /* IMUL r, r/m */
                    uint8_t m = fetch8(c);
                    uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
                    int reg = (m >> 3) & 7;
                    if (sz == 2) {
                        int32_t p = (int32_t)(int16_t)get_r16(c, reg) * (int32_t)(int16_t)read_rm(c, m, ea, 2);
                        set_r16(c, reg, (uint16_t)p);
                        bool ov = (p != (int16_t)p);
                        c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (ov ? (FLAG_CF | FLAG_OF) : 0);
                    } else {
                        int64_t p = (int64_t)(int32_t)c->r[reg] * (int64_t)(int32_t)read_rm(c, m, ea, 4);
                        c->r[reg] = (uint32_t)p;
                        bool ov = (p != (int32_t)p);
                        c->eflags = (c->eflags & ~(FLAG_CF | FLAG_OF)) | (ov ? (FLAG_CF | FLAG_OF) : 0);
                    }
                    return;
                }
                case 0xA4: case 0xA5: case 0xAC: case 0xAD: { /* SHLD / SHRD */
                    uint8_t m = fetch8(c);
                    uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
                    uint8_t cnt = (op2 == 0xA4 || op2 == 0xAC) ? fetch8(c) : get_r8(c, REG_ECX);
                    int reg = (m >> 3) & 7;
                    bool is_left = (op2 == 0xA4 || op2 == 0xA5);
                    if (sz == 2) {
                        uint16_t d = (uint16_t)read_rm(c, m, ea, 2), s = get_r16(c, reg);
                        write_rm(c, m, ea, 2, is_left ? alu_shld16(c, d, s, cnt) : alu_shrd16(c, d, s, cnt));
                    } else {
                        uint32_t d = read_rm(c, m, ea, 4), s = c->r[reg];
                        write_rm(c, m, ea, 4, is_left ? alu_shld32(c, d, s, cnt) : alu_shrd32(c, d, s, cnt));
                    }
                    return;
                }
                case 0xB6: { /* MOVZX r, r/m8 */
                    uint8_t m = fetch8(c);
                    uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
                    uint8_t v = (uint8_t)read_rm(c, m, ea, 1);
                    if (sz == 2) set_r16(c, (m >> 3) & 7, v); else set_r32(c, (m >> 3) & 7, v);
                    return;
                }
                case 0xB7: { /* MOVZX r32, r/m16 */
                    uint8_t m = fetch8(c);
                    uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
                    set_r32(c, (m >> 3) & 7, (uint16_t)read_rm(c, m, ea, 2));
                    return;
                }
                case 0xBE: { /* MOVSX r, r/m8 */
                    uint8_t m = fetch8(c);
                    uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
                    int8_t v = (int8_t)read_rm(c, m, ea, 1);
                    if (sz == 2) set_r16(c, (m >> 3) & 7, (uint16_t)(int16_t)v);
                    else set_r32(c, (m >> 3) & 7, (uint32_t)(int32_t)v);
                    return;
                }
                case 0xBF: { /* MOVSX r32, r/m16 */
                    uint8_t m = fetch8(c);
                    uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
                    set_r32(c, (m >> 3) & 7, (uint32_t)(int32_t)(int16_t)read_rm(c, m, ea, 2));
                    return;
                }
                case 0xA3: case 0xAB: case 0xB3: case 0xBB: { /* BT/BTS/BTR/BTC r/m, r */
                    uint8_t m = fetch8(c);
                    uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
                    uint32_t bit = c->r[(m >> 3) & 7] & (sz == 2 ? 15u : 31u);
                    uint32_t v = read_rm(c, m, ea, sz);
                    c->eflags = (c->eflags & ~FLAG_CF) | (((v >> bit) & 1u) ? FLAG_CF : 0);
                    if (op2 == 0xAB) write_rm(c, m, ea, sz, v | (1u << bit));
                    else if (op2 == 0xB3) write_rm(c, m, ea, sz, v & ~(1u << bit));
                    else if (op2 == 0xBB) write_rm(c, m, ea, sz, v ^ (1u << bit));
                    return;
                }
                case 0xBA: { /* BT/BTS/BTR/BTC r/m, imm8 */
                    uint8_t m = fetch8(c);
                    uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
                    uint32_t bit = fetch8(c) & (sz == 2 ? 15u : 31u);
                    uint32_t v = read_rm(c, m, ea, sz);
                    c->eflags = (c->eflags & ~FLAG_CF) | (((v >> bit) & 1u) ? FLAG_CF : 0);
                    int sub = (m >> 3) & 7;
                    if (sub == 5) write_rm(c, m, ea, sz, v | (1u << bit));
                    else if (sub == 6) write_rm(c, m, ea, sz, v & ~(1u << bit));
                    else if (sub == 7) write_rm(c, m, ea, sz, v ^ (1u << bit));
                    return;
                }
                case 0xBC: case 0xBD: { /* BSF / BSR */
                    uint8_t m = fetch8(c);
                    uint32_t ea = ((m >> 6) != 3) ? decode_ea(c, m, addr16) : 0;
                    uint32_t v = read_rm(c, m, ea, sz);
                    if (v == 0) {
                        c->eflags |= FLAG_ZF;
                    } else {
                        c->eflags &= ~FLAG_ZF;
                        uint32_t idx = (op2 == 0xBC) ? (uint32_t)__builtin_ctz(v) : (uint32_t)(31 - __builtin_clz(v));
                        if (sz == 2) set_r16(c, (m >> 3) & 7, (uint16_t)idx);
                        else set_r32(c, (m >> 3) & 7, idx);
                    }
                    return;
                }
                default:
                    fprintf(stderr, "[FALLBACK] Unhandled 0F %02X at %08X\n", op2, start_eip);
                    c->running = false;
                    return;
            }
        }
        default:
            fprintf(stderr, "[FALLBACK] Unhandled opcode %02X at %08X\n", op, start_eip);
            c->running = false;
            return;
    }
}
