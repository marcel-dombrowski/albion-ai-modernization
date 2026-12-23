#!/usr/bin/env python3
"""
Static x86-32 LE -> C99 Recompiler for Albion (MAIN.EXE).
Performs recursive-descent disassembly seeded by entry point and LE fixups,
then emits modular C99 translation units + dispatch table + relocated LE image.
"""
import os
import re
import struct
import sys
from collections import deque
from typing import Dict, List, Optional, Set, Tuple

from le_loader import load_le, LEImage


# Albion's scanline rasterizers. When a 3D map starts, the game writes the current screen stride
# into the displacement of every `mov [reg+disp32], r8` and `mov r8, [reg+disp32]` in here, so
# those displacements have to be read from guest memory when the instruction runs instead of
# being baked into the C code.
RASTER_START = 0x2B4F21
RASTER_END = 0x2BCC54


def reads_disp_live(addr: int, insn: bytes) -> bool:
    """True for the patched kinds of mov in the rasterizers (insn starts with opcode and ModRM)"""
    return (RASTER_START <= addr < RASTER_END and insn[0] in (0x88, 0x8A)
            and insn[1] >> 6 == 2 and insn[1] & 7 != 4)


class CodeReader:
    def __init__(self, img: LEImage):
        self.img = img
        self.ranges: List[Tuple[int, int, bytes]] = []
        for obj in img.objects:
            if obj.is_executable:
                self.ranges.append((obj.base, obj.base + obj.vsize, bytes(obj.data)))

    def is_code_addr(self, addr: int) -> bool:
        for lo, hi, _ in self.ranges:
            if lo <= addr < hi:
                return True
        return False

    def read(self, addr: int, n: int) -> Optional[bytes]:
        for lo, hi, buf in self.ranges:
            if lo <= addr and addr + n <= hi:
                off = addr - lo
                return buf[off:off + n]
        return None

    def u8(self, addr: int) -> Optional[int]:
        b = self.read(addr, 1)
        return b[0] if b is not None else None

    def u16(self, addr: int) -> Optional[int]:
        b = self.read(addr, 2)
        return struct.unpack("<H", b)[0] if b is not None else None

    def i8(self, addr: int) -> Optional[int]:
        b = self.read(addr, 1)
        return struct.unpack("<b", b)[0] if b is not None else None

    def i16(self, addr: int) -> Optional[int]:
        b = self.read(addr, 2)
        return struct.unpack("<h", b)[0] if b is not None else None

    def u32(self, addr: int) -> Optional[int]:
        b = self.read(addr, 4)
        return struct.unpack("<I", b)[0] if b is not None else None

    def i32(self, addr: int) -> Optional[int]:
        b = self.read(addr, 4)
        return struct.unpack("<i", b)[0] if b is not None else None


def decode_modrm(rd: CodeReader, pos: int, addr16: bool) -> Optional[Tuple[int, Optional[str], int]]:
    """
    Returns (modrm, ea_c_expr_or_None, next_pos)
    """
    m = rd.u8(pos)
    if m is None:
        return None
    pos += 1
    mod = (m >> 6) & 3
    rm = m & 7
    if mod == 3:
        return (m, None, pos)

    if addr16:
        if mod == 0 and rm == 6:
            d = rd.u16(pos)
            if d is None: return None
            return (m, f"0x{d:x}u", pos + 2)
        base_map = [
            "(c->r[3]+c->r[6])", "(c->r[3]+c->r[7])",
            "(c->r[5]+c->r[6])", "(c->r[5]+c->r[7])",
            "c->r[6]", "c->r[7]", "c->r[5]", "c->r[3]",
        ]
        expr = base_map[rm]
        if mod == 1:
            d = rd.i8(pos)
            if d is None: return None
            pos += 1
            expr = f"(uint16_t)({expr}+({d}))"
        elif mod == 2:
            d = rd.u16(pos)
            if d is None: return None
            pos += 2
            expr = f"(uint16_t)({expr}+0x{d:x}u)"
        else:
            expr = f"(uint16_t)({expr})"
        return (m, expr, pos)

    # 32-bit addressing
    parts: List[str] = []
    if rm == 4:
        sib = rd.u8(pos)
        if sib is None: return None
        pos += 1
        scale = (sib >> 6) & 3
        idx = (sib >> 3) & 7
        base = sib & 7
        if base == 5 and mod == 0:
            d = rd.u32(pos)
            if d is None: return None
            pos += 4
            parts.append(f"0x{d:x}u")
        else:
            parts.append(f"c->r[{base}]")
        if idx != 4:
            if scale == 0:
                parts.append(f"c->r[{idx}]")
            else:
                parts.append(f"(c->r[{idx}]<<{scale})")
    elif mod == 0 and rm == 5:
        d = rd.u32(pos)
        if d is None: return None
        return (m, f"0x{d:x}u", pos + 4)
    else:
        parts.append(f"c->r[{rm}]")

    if mod == 1:
        d = rd.i8(pos)
        if d is None: return None
        pos += 1
        if d != 0:
            parts.append(f"(uint32_t)({d})")
    elif mod == 2:
        d = rd.u32(pos)
        if d is None: return None
        pos += 4
        if d != 0:
            parts.append(f"0x{d:x}u")

    expr = "+".join(parts) if parts else "0u"
    return (m, expr, pos)


def rm_read_expr(m: int, ea: Optional[str], sz: int) -> str:
    if (m >> 6) == 3:
        rm = m & 7
        if sz == 1: return f"get_r8(c,{rm})"
        if sz == 2: return f"get_r16(c,{rm})"
        return f"c->r[{rm}]"
    if sz == 1: return f"mem_r8(c,{ea})"
    if sz == 2: return f"mem_r16(c,{ea})"
    return f"mem_r32(c,{ea})"


def rm_write_stmt(m: int, ea: Optional[str], sz: int, val: str) -> str:
    if (m >> 6) == 3:
        rm = m & 7
        if sz == 1: return f"set_r8(c,{rm},{val});"
        if sz == 2: return f"set_r16(c,{rm},{val});"
        return f"c->r[{rm}]={val};"
    if sz == 1: return f"mem_w8(c,{ea},{val});"
    if sz == 2: return f"mem_w16(c,{ea},{val});"
    return f"mem_w32(c,{ea},{val});"


def reg_read(reg: int, sz: int) -> str:
    if sz == 1: return f"get_r8(c,{reg})"
    if sz == 2: return f"get_r16(c,{reg})"
    return f"c->r[{reg}]"


def reg_write(reg: int, sz: int, val: str) -> str:
    if sz == 1: return f"set_r8(c,{reg},{val});"
    if sz == 2: return f"set_r16(c,{reg},{val});"
    return f"c->r[{reg}]={val};"


class DecodedInsn:
    __slots__ = ("addr", "next_addr", "code", "targets", "falls_through", "is_branch_target")
    def __init__(self, addr: int, next_addr: int, code: str, targets: List[int], falls_through: bool):
        self.addr = addr
        self.next_addr = next_addr
        self.code = code
        self.targets = targets
        self.falls_through = falls_through
        self.is_branch_target = False


def decode_insn(rd: CodeReader, addr: int) -> Optional[DecodedInsn]:
    """Decode one x86-32 instruction at addr into C code + CFG edges."""
    pos = addr
    op16 = False
    addr16 = False
    rep = 0
    prefix_cnt = 0
    while True:
        b = rd.u8(pos)
        if b is None: return None
        if b == 0x66: op16 = True; pos += 1; prefix_cnt += 1
        elif b == 0x67: addr16 = True; pos += 1; prefix_cnt += 1
        elif b == 0xF2: rep = 1; pos += 1; prefix_cnt += 1
        elif b == 0xF3: rep = 2; pos += 1; prefix_cnt += 1
        elif b in (0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65, 0xF0):
            pos += 1; prefix_cnt += 1
        else:
            op = b; pos += 1; break
        if prefix_cnt > 4:
            return None

    sz = 2 if op16 else 4
    targets: List[int] = []
    falls = True

    def mk(code: str, nxt: int, tgts=None, ft=True):
        return DecodedInsn(addr, nxt, code, tgts or [], ft)

    # ALU 0x00..0x3D
    if op < 0x40 and (op & 7) < 6:
        alu = (op >> 3) & 7
        form = op & 7
        if form in (0, 2):
            res = decode_modrm(rd, pos, addr16)
            if not res: return None
            m, ea, pos = res
            reg = (m >> 3) & 7
            if form == 0:
                if (m >> 6) != 3:
                    st = f"{{uint32_t _ea={ea};uint8_t _r=alu_op8(c,{alu},mem_r8(c,_ea),get_r8(c,{reg}));"
                    if alu != 7: st += "mem_w8(c,_ea,_r);"
                    st += "}"
                else:
                    rm = m & 7
                    st = f"{{uint8_t _r=alu_op8(c,{alu},get_r8(c,{rm}),get_r8(c,{reg}));"
                    if alu != 7: st += f"set_r8(c,{rm},_r);"
                    st += "}"
            else:
                st = f"{{uint8_t _r=alu_op8(c,{alu},get_r8(c,{reg}),{rm_read_expr(m,ea,1)});"
                if alu != 7: st += f"set_r8(c,{reg},_r);"
                st += "}"
            return mk(st, pos)
        if form in (1, 3):
            res = decode_modrm(rd, pos, addr16)
            if not res: return None
            m, ea, pos = res
            reg = (m >> 3) & 7
            fn = "alu_op16" if sz == 2 else "alu_op32"
            ty = "uint16_t" if sz == 2 else "uint32_t"
            if form == 1:
                if (m >> 6) != 3:
                    mr = "mem_r16" if sz == 2 else "mem_r32"
                    mw = "mem_w16" if sz == 2 else "mem_w32"
                    st = f"{{uint32_t _ea={ea};{ty} _r={fn}(c,{alu},{mr}(c,_ea),{reg_read(reg,sz)});"
                    if alu != 7: st += f"{mw}(c,_ea,_r);"
                    st += "}"
                else:
                    rm = m & 7
                    st = f"{{{ty} _r={fn}(c,{alu},{reg_read(rm,sz)},{reg_read(reg,sz)});"
                    if alu != 7: st += reg_write(rm, sz, "_r")
                    st += "}"
            else:
                st = f"{{{ty} _r={fn}(c,{alu},{reg_read(reg,sz)},{rm_read_expr(m,ea,sz)});"
                if alu != 7: st += reg_write(reg, sz, "_r")
                st += "}"
            return mk(st, pos)
        if form == 4:
            imm = rd.u8(pos)
            if imm is None: return None
            pos += 1
            st = f"{{uint8_t _r=alu_op8(c,{alu},get_r8(c,0),0x{imm:x}u);"
            if alu != 7: st += "set_r8(c,0,_r);"
            st += "}"
            return mk(st, pos)
        if form == 5:
            imm = rd.u16(pos) if sz == 2 else rd.u32(pos)
            if imm is None: return None
            pos += sz
            fn = "alu_op16" if sz == 2 else "alu_op32"
            ty = "uint16_t" if sz == 2 else "uint32_t"
            st = f"{{{ty} _r={fn}(c,{alu},{reg_read(0,sz)},0x{imm:x}u);"
            if alu != 7: st += reg_write(0, sz, "_r")
            st += "}"
            return mk(st, pos)

    # Segment push/pop
    if op == 0x06: return mk("push32(c,c->es);", pos)
    if op == 0x07: return mk("c->es=(uint16_t)pop32(c);", pos)
    if op == 0x0E: return mk("push32(c,c->cs);", pos)
    if op == 0x16: return mk("push32(c,c->ss);", pos)
    if op == 0x17: return mk("c->ss=(uint16_t)pop32(c);", pos)
    if op == 0x1E: return mk("push32(c,c->ds);", pos)
    if op == 0x1F: return mk("c->ds=(uint16_t)pop32(c);", pos)

    # INC / DEC reg
    if 0x40 <= op <= 0x47:
        reg = op & 7
        if sz == 2: return mk(f"set_r16(c,{reg},alu_inc16(c,get_r16(c,{reg})));", pos)
        return mk(f"c->r[{reg}]=alu_inc32(c,c->r[{reg}]);", pos)
    if 0x48 <= op <= 0x4F:
        reg = op & 7
        if sz == 2: return mk(f"set_r16(c,{reg},alu_dec16(c,get_r16(c,{reg})));", pos)
        return mk(f"c->r[{reg}]=alu_dec32(c,c->r[{reg}]);", pos)

    # PUSH / POP reg
    if 0x50 <= op <= 0x57:
        reg = op & 7
        if sz == 2: return mk(f"push16(c,get_r16(c,{reg}));", pos)
        return mk(f"push32(c,c->r[{reg}]);", pos)
    if 0x58 <= op <= 0x5F:
        reg = op & 7
        if sz == 2: return mk(f"set_r16(c,{reg},pop16(c));", pos)
        return mk(f"c->r[{reg}]=pop32(c);", pos)

    if op == 0x60:
        return mk("{uint32_t _sp=c->r[4];push32(c,c->r[0]);push32(c,c->r[1]);push32(c,c->r[2]);push32(c,c->r[3]);push32(c,_sp);push32(c,c->r[5]);push32(c,c->r[6]);push32(c,c->r[7]);}", pos)
    if op == 0x61:
        return mk("{c->r[7]=pop32(c);c->r[6]=pop32(c);c->r[5]=pop32(c);(void)pop32(c);c->r[3]=pop32(c);c->r[2]=pop32(c);c->r[1]=pop32(c);c->r[0]=pop32(c);}", pos)
    if op == 0x68:
        imm = rd.u16(pos) if sz == 2 else rd.u32(pos)
        if imm is None: return None
        pos += sz
        return mk(f"push16(c,0x{imm:x}u);" if sz == 2 else f"push32(c,0x{imm:x}u);", pos)
    if op == 0x6A:
        imm = rd.i8(pos)
        if imm is None: return None
        pos += 1
        return mk(f"push16(c,(uint16_t)({imm}));" if sz == 2 else f"push32(c,(uint32_t)({imm}));", pos)
    if op in (0x69, 0x6B):
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        reg = (m >> 3) & 7
        if op == 0x6B:
            imm = rd.i8(pos)
            if imm is None: return None
            pos += 1
        else:
            imm = rd.i16(pos) if sz == 2 else rd.i32(pos)
            if imm is None: return None
            pos += sz
        if sz == 2:
            st = f"{{int32_t _p=(int32_t)(int16_t){rm_read_expr(m,ea,2)}*(int32_t)({imm});set_r16(c,{reg},(uint16_t)_p);c->eflags=(c->eflags&~(FLAG_CF|FLAG_OF))|((_p!=(int16_t)_p)?(FLAG_CF|FLAG_OF):0);}}"
        else:
            st = f"{{int64_t _p=(int64_t)(int32_t){rm_read_expr(m,ea,4)}*(int64_t)({imm});c->r[{reg}]=(uint32_t)_p;c->eflags=(c->eflags&~(FLAG_CF|FLAG_OF))|((_p!=(int32_t)_p)?(FLAG_CF|FLAG_OF):0);}}"
        return mk(st, pos)

    # Jcc rel8
    if 0x70 <= op <= 0x7F:
        rel = rd.i8(pos)
        if rel is None: return None
        pos += 1
        tgt = (pos + rel) & 0xFFFFFFFF
        return mk(f"if(cond_eval(c,{op&15})){{@JMP(0x{tgt:x})}}", pos, [tgt], True)

    # ALU r/m, imm
    if op in (0x80, 0x82):
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        imm = rd.u8(pos)
        if imm is None: return None
        pos += 1
        alu = (m >> 3) & 7
        if (m >> 6) != 3:
            st = f"{{uint32_t _ea={ea};uint8_t _r=alu_op8(c,{alu},mem_r8(c,_ea),0x{imm:x}u);"
            if alu != 7: st += "mem_w8(c,_ea,_r);"
            st += "}"
        else:
            rm = m & 7
            st = f"{{uint8_t _r=alu_op8(c,{alu},get_r8(c,{rm}),0x{imm:x}u);"
            if alu != 7: st += f"set_r8(c,{rm},_r);"
            st += "}"
        return mk(st, pos)

    if op in (0x81, 0x83):
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        alu = (m >> 3) & 7
        if op == 0x83:
            imm = rd.i8(pos)
            if imm is None: return None
            pos += 1
            imm_s = f"(uint16_t)({imm})" if sz == 2 else f"(uint32_t)({imm})"
        else:
            imm = rd.u16(pos) if sz == 2 else rd.u32(pos)
            if imm is None: return None
            pos += sz
            imm_s = f"0x{imm:x}u"
        fn = "alu_op16" if sz == 2 else "alu_op32"
        ty = "uint16_t" if sz == 2 else "uint32_t"
        if (m >> 6) != 3:
            mr = "mem_r16" if sz == 2 else "mem_r32"
            mw = "mem_w16" if sz == 2 else "mem_w32"
            st = f"{{uint32_t _ea={ea};{ty} _r={fn}(c,{alu},{mr}(c,_ea),{imm_s});"
            if alu != 7: st += f"{mw}(c,_ea,_r);"
            st += "}"
        else:
            rm = m & 7
            st = f"{{{ty} _r={fn}(c,{alu},{reg_read(rm,sz)},{imm_s});"
            if alu != 7: st += reg_write(rm, sz, "_r")
            st += "}"
        return mk(st, pos)

    # TEST
    if op == 0x84:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        return mk(f"(void)alu_logic8(c,{rm_read_expr(m,ea,1)}&get_r8(c,{(m>>3)&7}));", pos)
    if op == 0x85:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        fn = "alu_logic16" if sz == 2 else "alu_logic32"
        return mk(f"(void){fn}(c,{rm_read_expr(m,ea,sz)}&{reg_read((m>>3)&7,sz)});", pos)

    # XCHG
    if op in (0x86, 0x87):
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        reg = (m >> 3) & 7
        s = 1 if op == 0x86 else sz
        ty = "uint8_t" if s == 1 else ("uint16_t" if s == 2 else "uint32_t")
        if (m >> 6) != 3:
            mr = "mem_r8" if s == 1 else ("mem_r16" if s == 2 else "mem_r32")
            mw = "mem_w8" if s == 1 else ("mem_w16" if s == 2 else "mem_w32")
            st = f"{{uint32_t _ea={ea};{ty} _a={mr}(c,_ea);{mw}(c,_ea,{reg_read(reg,s)});{reg_write(reg,s,'_a')}}}"
        else:
            rm = m & 7
            st = f"{{{ty} _a={reg_read(rm,s)};{reg_write(rm,s,reg_read(reg,s))}{reg_write(reg,s,'_a')}}}"
        return mk(st, pos)

    # MOV r/m, r and r, r/m
    if op == 0x88:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        if reads_disp_live(addr, bytes((op, m))):
            ea = f"c->r[{m & 7}]+mem_r32(c,0x{pos - 4:x}u)"  # patched at runtime, see RASTER_START
        return mk(rm_write_stmt(m, ea, 1, f"get_r8(c,{(m>>3)&7})"), pos)
    if op == 0x89:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        return mk(rm_write_stmt(m, ea, sz, reg_read((m >> 3) & 7, sz)), pos)
    if op == 0x8A:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        if reads_disp_live(addr, bytes((op, m))):
            ea = f"c->r[{m & 7}]+mem_r32(c,0x{pos - 4:x}u)"  # patched at runtime, see RASTER_START
        return mk(f"set_r8(c,{(m>>3)&7},{rm_read_expr(m,ea,1)});", pos)
    if op == 0x8B:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        return mk(reg_write((m >> 3) & 7, sz, rm_read_expr(m, ea, sz)), pos)
    if op == 0x8C:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        return mk(rm_write_stmt(m, ea, 2, f"get_sreg(c,{(m>>3)&7})"), pos)
    if op == 0x8D: # LEA
        res = decode_modrm(rd, pos, addr16)
        if not res or res[1] is None: return None
        m, ea, pos = res
        return mk(reg_write((m >> 3) & 7, sz, f"(uint16_t)({ea})" if sz == 2 else f"({ea})"), pos)
    if op == 0x8E:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        return mk(f"set_sreg(c,{(m>>3)&7},{rm_read_expr(m,ea,2)});", pos)
    if op == 0x8F:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        return mk(rm_write_stmt(m, ea, sz, "pop16(c)" if sz == 2 else "pop32(c)"), pos)

    if op == 0x90: return mk("/*nop*/", pos)
    if 0x91 <= op <= 0x97:
        reg = op & 7
        ty = "uint16_t" if sz == 2 else "uint32_t"
        return mk(f"{{{ty} _t={reg_read(0,sz)};{reg_write(0,sz,reg_read(reg,sz))}{reg_write(reg,sz,'_t')}}}", pos)
    if op == 0x98:
        if sz == 2: return mk("set_r16(c,0,(uint16_t)(int16_t)(int8_t)get_r8(c,0));", pos)
        return mk("c->r[0]=(uint32_t)(int32_t)(int16_t)get_r16(c,0);", pos)
    if op == 0x99:
        if sz == 2: return mk("set_r16(c,2,(get_r16(c,0)&0x8000u)?0xFFFFu:0u);", pos)
        return mk("c->r[2]=(c->r[0]&0x80000000u)?0xFFFFFFFFu:0u;", pos)
    if op == 0x9B: return mk("/*wait*/", pos)
    if op == 0x9C: return mk("push16(c,(uint16_t)c->eflags);" if sz == 2 else "push32(c,c->eflags);", pos)
    if op == 0x9D: return mk("c->eflags=(c->eflags&0xFFFF0000u)|pop16(c);" if sz == 2 else "c->eflags=pop32(c);", pos)
    if op == 0x9E: return mk("c->eflags=(c->eflags&~0xD5u)|(get_r8(c,4)&0xD5u);", pos)
    if op == 0x9F: return mk("set_r8(c,4,(uint8_t)((c->eflags&0xD5u)|2u));", pos)

    # MOV AL/EAX, moffs
    if op in (0xA0, 0xA1, 0xA2, 0xA3):
        a = rd.u16(pos) if addr16 else rd.u32(pos)
        if a is None: return None
        pos += 2 if addr16 else 4
        if op == 0xA0: return mk(f"set_r8(c,0,mem_r8(c,0x{a:x}u));", pos)
        if op == 0xA1: return mk(reg_write(0, sz, f"mem_r16(c,0x{a:x}u)" if sz == 2 else f"mem_r32(c,0x{a:x}u)"), pos)
        if op == 0xA2: return mk(f"mem_w8(c,0x{a:x}u,get_r8(c,0));", pos)
        return mk(f"mem_w16(c,0x{a:x}u,get_r16(c,0));" if sz == 2 else f"mem_w32(c,0x{a:x}u,c->r[0]);", pos)

    # String ops
    if op in (0xA4, 0xA6, 0xAA, 0xAC, 0xAE):
        return mk(f"x86_string_op(c,0x{op:x},1,{rep});", pos)
    if op in (0xA5, 0xA7, 0xAB, 0xAD, 0xAF):
        return mk(f"x86_string_op(c,0x{op:x},{sz},{rep});", pos)

    if op == 0xA8:
        imm = rd.u8(pos)
        if imm is None: return None
        return mk(f"(void)alu_logic8(c,get_r8(c,0)&0x{imm:x}u);", pos + 1)
    if op == 0xA9:
        imm = rd.u16(pos) if sz == 2 else rd.u32(pos)
        if imm is None: return None
        fn = "alu_logic16" if sz == 2 else "alu_logic32"
        return mk(f"(void){fn}(c,{reg_read(0,sz)}&0x{imm:x}u);", pos + sz)

    if 0xB0 <= op <= 0xB7:
        imm = rd.u8(pos)
        if imm is None: return None
        return mk(f"set_r8(c,{op&7},0x{imm:x}u);", pos + 1)
    if 0xB8 <= op <= 0xBF:
        imm = rd.u16(pos) if sz == 2 else rd.u32(pos)
        if imm is None: return None
        return mk(reg_write(op & 7, sz, f"0x{imm:x}u"), pos + sz)

    # Shifts C0/C1/D0/D1/D2/D3
    if op in (0xC0, 0xC1, 0xD0, 0xD1, 0xD2, 0xD3):
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        s = 1 if op in (0xC0, 0xD0, 0xD2) else sz
        if op in (0xC0, 0xC1):
            cnt = rd.u8(pos)
            if cnt is None: return None
            pos += 1
            cnt_s = f"0x{cnt:x}u"
        elif op in (0xD0, 0xD1):
            cnt_s = "1u"
        else:
            cnt_s = "get_r8(c,1)"
        sub = (m >> 3) & 7
        fn = "alu_shift8" if s == 1 else ("alu_shift16" if s == 2 else "alu_shift32")
        if (m >> 6) != 3:
            mr = "mem_r8" if s == 1 else ("mem_r16" if s == 2 else "mem_r32")
            mw = "mem_w8" if s == 1 else ("mem_w16" if s == 2 else "mem_w32")
            st = f"{{uint32_t _ea={ea};{mw}(c,_ea,{fn}(c,{sub},{mr}(c,_ea),{cnt_s}));}}"
        else:
            rm = m & 7
            st = reg_write(rm, s, f"{fn}(c,{sub},{reg_read(rm,s)},{cnt_s})")
        return mk(st, pos)

    if op == 0xC2:
        imm = rd.u16(pos)
        if imm is None: return None
        return mk(f"c->eip=pop32(c);c->r[4]+=0x{imm:x}u;return;", pos + 2, [], False)
    if op == 0xC3:
        return mk("c->eip=pop32(c);return;", pos, [], False)
    if op == 0xC6:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        imm = rd.u8(pos)
        if imm is None: return None
        return mk(rm_write_stmt(m, ea, 1, f"0x{imm:x}u"), pos + 1)
    if op == 0xC7:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        imm = rd.u16(pos) if sz == 2 else rd.u32(pos)
        if imm is None: return None
        return mk(rm_write_stmt(m, ea, sz, f"0x{imm:x}u"), pos + sz)
    if op == 0xC8:  # ENTER imm16, imm8
        alloc = rd.u16(pos)
        level = rd.u8(pos + 2)
        if alloc is None or level is None: return None
        if level & 31:
            return mk(f"c->eip=0x{addr:x}u;x86_interp_step(c);", pos + 3)
        return mk(f"push32(c,c->r[5]);c->r[5]=c->r[4];c->r[4]-=0x{alloc:x}u;", pos + 3)
    if op == 0xC9:
        return mk("c->r[4]=c->r[5];c->r[5]=pop32(c);", pos)
    if op == 0xCB:
        return mk("cpu_retf(c);return;", pos, [], False)
    if op == 0xCF:
        return mk("cpu_iretd(c);return;", pos, [], False)
    if op == 0xCD:
        imm = rd.u8(pos)
        if imm is None: return None
        pos += 1
        return mk(f"c->eip=0x{pos:x}u;cpu_int(c,0x{imm:x}u);if(!c->running||c->eip!=0x{pos:x}u)return;", pos)
    if op == 0xD7:
        return mk("set_r8(c,0,mem_r8(c,c->r[3]+get_r8(c,0)));", pos)

    # x87 FPU 0xD8..0xDF
    if 0xD8 <= op <= 0xDF:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        ea_s = ea if ea is not None else "0u"
        return mk(f"x86_fpu_exec(c,0x{op:x}u,0x{m:x}u,{ea_s});", pos)

    # LOOP / JECXZ
    if op in (0xE0, 0xE1, 0xE2, 0xE3):
        rel = rd.i8(pos)
        if rel is None: return None
        pos += 1
        tgt = (pos + rel) & 0xFFFFFFFF
        if op == 0xE3:
            st = f"if(c->r[1]==0){{@JMP(0x{tgt:x})}}"
        elif op == 0xE2:
            st = f"if(--c->r[1]!=0){{@JMP(0x{tgt:x})}}"
        elif op == 0xE1:
            st = f"if(--c->r[1]!=0&&(c->eflags&FLAG_ZF)){{@JMP(0x{tgt:x})}}"
        else:
            st = f"if(--c->r[1]!=0&&!(c->eflags&FLAG_ZF)){{@JMP(0x{tgt:x})}}"
        return mk(st, pos, [tgt], True)

    # I/O
    if op == 0xE4:
        p = rd.u8(pos)
        if p is None: return None
        return mk(f"set_r8(c,0,io_in8(c,0x{p:x}u));", pos + 1)
    if op == 0xE5:
        p = rd.u8(pos)
        if p is None: return None
        return mk(reg_write(0, sz, f"io_in16(c,0x{p:x}u)" if sz == 2 else f"io_in32(c,0x{p:x}u)"), pos + 1)
    if op == 0xE6:
        p = rd.u8(pos)
        if p is None: return None
        return mk(f"io_out8(c,0x{p:x}u,get_r8(c,0));", pos + 1)
    if op == 0xE7:
        p = rd.u8(pos)
        if p is None: return None
        return mk(f"io_out16(c,0x{p:x}u,get_r16(c,0));" if sz == 2 else f"io_out32(c,0x{p:x}u,c->r[0]);", pos + 1)
    if op == 0xEC: return mk("set_r8(c,0,io_in8(c,get_r16(c,2)));", pos)
    if op == 0xED: return mk(reg_write(0, sz, "io_in16(c,get_r16(c,2))" if sz == 2 else "io_in32(c,get_r16(c,2))"), pos)
    if op == 0xEE: return mk("io_out8(c,get_r16(c,2),get_r8(c,0));", pos)
    if op == 0xEF: return mk("io_out16(c,get_r16(c,2),get_r16(c,0));" if sz == 2 else "io_out32(c,get_r16(c,2),c->r[0]);", pos)

    # CALL / JMP direct
    if op == 0xE8:
        rel = rd.i32(pos)
        if rel is None: return None
        pos += 4
        tgt = (pos + rel) & 0xFFFFFFFF
        return mk(f"push32(c,0x{pos:x}u);@JMP(0x{tgt:x})", pos, [tgt], True)
    if op == 0xE9:
        rel = rd.i32(pos)
        if rel is None: return None
        pos += 4
        tgt = (pos + rel) & 0xFFFFFFFF
        return mk(f"@JMP(0x{tgt:x})", pos, [tgt], False)
    if op == 0xEB:
        rel = rd.i8(pos)
        if rel is None: return None
        pos += 1
        tgt = (pos + rel) & 0xFFFFFFFF
        return mk(f"@JMP(0x{tgt:x})", pos, [tgt], False)

    if op == 0xF5: return mk("c->eflags^=FLAG_CF;", pos)
    if op == 0xF8: return mk("c->eflags&=~FLAG_CF;", pos)
    if op == 0xF9: return mk("c->eflags|=FLAG_CF;", pos)
    if op == 0xFA: return mk("c->eflags&=~FLAG_IF;", pos)
    if op == 0xFB: return mk("c->eflags|=FLAG_IF;", pos)
    if op == 0xFC: return mk("c->eflags&=~FLAG_DF;", pos)
    if op == 0xFD: return mk("c->eflags|=FLAG_DF;", pos)

    # F6 / F7 unary & mul/div
    if op in (0xF6, 0xF7):
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        sub = (m >> 3) & 7
        s = 1 if op == 0xF6 else sz
        if sub in (0, 1):
            imm = rd.u8(pos) if s == 1 else (rd.u16(pos) if s == 2 else rd.u32(pos))
            if imm is None: return None
            pos += s
            fn = "alu_logic8" if s == 1 else ("alu_logic16" if s == 2 else "alu_logic32")
            return mk(f"(void){fn}(c,{rm_read_expr(m,ea,s)}&0x{imm:x}u);", pos)
        if sub == 2:
            if (m >> 6) != 3:
                mr = "mem_r8" if s == 1 else ("mem_r16" if s == 2 else "mem_r32")
                mw = "mem_w8" if s == 1 else ("mem_w16" if s == 2 else "mem_w32")
                return mk(f"{{uint32_t _ea={ea};{mw}(c,_ea,~{mr}(c,_ea));}}", pos)
            rm = m & 7
            return mk(reg_write(rm, s, f"~{reg_read(rm,s)}"), pos)
        if sub == 3:
            fn = "alu_sub8" if s == 1 else ("alu_sub16" if s == 2 else "alu_sub32")
            if (m >> 6) != 3:
                mr = "mem_r8" if s == 1 else ("mem_r16" if s == 2 else "mem_r32")
                mw = "mem_w8" if s == 1 else ("mem_w16" if s == 2 else "mem_w32")
                return mk(f"{{uint32_t _ea={ea};{mw}(c,_ea,{fn}(c,0,{mr}(c,_ea),0));}}", pos)
            rm = m & 7
            return mk(reg_write(rm, s, f"{fn}(c,0,{reg_read(rm,s)},0)"), pos)
        fn = ("alu_mul", "alu_imul", "alu_div", "alu_idiv")[sub - 4]
        return mk(f"{fn}{s * 8}(c,{rm_read_expr(m,ea,s)});", pos)

    if op == 0xFE:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        sub = (m >> 3) & 7
        if sub not in (0, 1): return None
        fn = "alu_inc8" if sub == 0 else "alu_dec8"
        if (m >> 6) != 3:
            return mk(f"{{uint32_t _ea={ea};mem_w8(c,_ea,{fn}(c,mem_r8(c,_ea)));}}", pos)
        rm = m & 7
        return mk(f"set_r8(c,{rm},{fn}(c,get_r8(c,{rm})));", pos)

    if op == 0xFF:
        res = decode_modrm(rd, pos, addr16)
        if not res: return None
        m, ea, pos = res
        sub = (m >> 3) & 7
        if sub in (0, 1):
            fn = ("alu_inc16" if sz == 2 else "alu_inc32") if sub == 0 else ("alu_dec16" if sz == 2 else "alu_dec32")
            if (m >> 6) != 3:
                mr = "mem_r16" if sz == 2 else "mem_r32"
                mw = "mem_w16" if sz == 2 else "mem_w32"
                return mk(f"{{uint32_t _ea={ea};{mw}(c,_ea,{fn}(c,{mr}(c,_ea)));}}", pos)
            rm = m & 7
            return mk(reg_write(rm, sz, f"{fn}(c,{reg_read(rm,sz)})"), pos)
        if sub == 2: # CALL r/m32
            return mk(f"{{uint32_t _t={rm_read_expr(m,ea,4)};push32(c,0x{pos:x}u);c->eip=_t;return;}}", pos, [], True)
        if sub == 4: # JMP r/m32
            return mk(f"c->eip={rm_read_expr(m,ea,4)};return;", pos, [], False)
        if sub == 6: # PUSH r/m
            return mk(f"push16(c,{rm_read_expr(m,ea,2)});" if sz == 2 else f"push32(c,{rm_read_expr(m,ea,4)});", pos)
        return None

    # Two-byte 0x0F opcodes
    if op == 0x0F:
        op2 = rd.u8(pos)
        if op2 is None: return None
        pos += 1
        if 0x80 <= op2 <= 0x8F:
            rel = rd.i32(pos)
            if rel is None: return None
            pos += 4
            tgt = (pos + rel) & 0xFFFFFFFF
            return mk(f"if(cond_eval(c,{op2&15})){{@JMP(0x{tgt:x})}}", pos, [tgt], True)
        if 0x90 <= op2 <= 0x9F:
            res = decode_modrm(rd, pos, addr16)
            if not res: return None
            m, ea, pos = res
            return mk(rm_write_stmt(m, ea, 1, f"cond_eval(c,{op2&15})?1u:0u"), pos)
        if op2 == 0xA0: return mk("push32(c,c->fs);", pos)
        if op2 == 0xA1: return mk("c->fs=(uint16_t)pop32(c);", pos)
        if op2 == 0xA8: return mk("push32(c,c->gs);", pos)
        if op2 == 0xA9: return mk("c->gs=(uint16_t)pop32(c);", pos)
        if op2 == 0xAF:
            res = decode_modrm(rd, pos, addr16)
            if not res: return None
            m, ea, pos = res
            reg = (m >> 3) & 7
            if sz == 2:
                st = f"{{int32_t _p=(int32_t)(int16_t)get_r16(c,{reg})*(int32_t)(int16_t){rm_read_expr(m,ea,2)};set_r16(c,{reg},(uint16_t)_p);c->eflags=(c->eflags&~(FLAG_CF|FLAG_OF))|((_p!=(int16_t)_p)?(FLAG_CF|FLAG_OF):0);}}"
            else:
                st = f"{{int64_t _p=(int64_t)(int32_t)c->r[{reg}]*(int64_t)(int32_t){rm_read_expr(m,ea,4)};c->r[{reg}]=(uint32_t)_p;c->eflags=(c->eflags&~(FLAG_CF|FLAG_OF))|((_p!=(int32_t)_p)?(FLAG_CF|FLAG_OF):0);}}"
            return mk(st, pos)
        if op2 in (0xA4, 0xA5, 0xAC, 0xAD):
            res = decode_modrm(rd, pos, addr16)
            if not res: return None
            m, ea, pos = res
            if op2 in (0xA4, 0xAC):
                cnt = rd.u8(pos)
                if cnt is None: return None
                pos += 1
                cnt_s = f"0x{cnt:x}u"
            else:
                cnt_s = "get_r8(c,1)"
            reg = (m >> 3) & 7
            fn = ("alu_shld16" if sz == 2 else "alu_shld32") if op2 in (0xA4, 0xA5) else ("alu_shrd16" if sz == 2 else "alu_shrd32")
            if (m >> 6) != 3:
                mr = "mem_r16" if sz == 2 else "mem_r32"
                mw = "mem_w16" if sz == 2 else "mem_w32"
                return mk(f"{{uint32_t _ea={ea};{mw}(c,_ea,{fn}(c,{mr}(c,_ea),{reg_read(reg,sz)},{cnt_s}));}}", pos)
            rm = m & 7
            return mk(reg_write(rm, sz, f"{fn}(c,{reg_read(rm,sz)},{reg_read(reg,sz)},{cnt_s})"), pos)
        if op2 == 0xB6:
            res = decode_modrm(rd, pos, addr16)
            if not res: return None
            m, ea, pos = res
            return mk(reg_write((m >> 3) & 7, sz, rm_read_expr(m, ea, 1)), pos)
        if op2 == 0xB7:
            res = decode_modrm(rd, pos, addr16)
            if not res: return None
            m, ea, pos = res
            return mk(f"c->r[{(m>>3)&7}]={rm_read_expr(m,ea,2)};", pos)
        if op2 == 0xBE:
            res = decode_modrm(rd, pos, addr16)
            if not res: return None
            m, ea, pos = res
            v = f"(int8_t){rm_read_expr(m,ea,1)}"
            return mk(reg_write((m >> 3) & 7, sz, f"(uint16_t)(int16_t){v}" if sz == 2 else f"(uint32_t)(int32_t){v}"), pos)
        if op2 == 0xBF:
            res = decode_modrm(rd, pos, addr16)
            if not res: return None
            m, ea, pos = res
            return mk(f"c->r[{(m>>3)&7}]=(uint32_t)(int32_t)(int16_t){rm_read_expr(m,ea,2)};", pos)
        if op2 in (0xA3, 0xBC, 0xBD):
            res = decode_modrm(rd, pos, addr16)
            if not res: return None
            m, ea, pos = res
            reg = (m >> 3) & 7
            if op2 == 0xA3:
                return mk(f"alu_bt(c,{rm_read_expr(m,ea,sz)},c->r[{reg}]&{sz * 8 - 1}u);", pos)
            fn = "alu_bsf" if op2 == 0xBC else "alu_bsr"
            return mk(reg_write(reg, sz, f"{fn}(c,{rm_read_expr(m,ea,sz)},{reg_read(reg,sz)})"), pos)
        if op2 in (0xAB, 0xB3, 0xBB):
            res = decode_modrm(rd, pos, addr16)
            if not res: return None
            return mk(f"c->eip=0x{addr:x}u;x86_interp_step(c);", res[2])
        if op2 == 0xBA:
            res = decode_modrm(rd, pos, addr16)
            if not res: return None
            if rd.u8(res[2]) is None: return None
            return mk(f"c->eip=0x{addr:x}u;x86_interp_step(c);", res[2] + 1)
        return None

    return None


def find_int_stubs(rd: CodeReader) -> List[int]:
    """The C library's int386 calls into a table of 256 `int n; ret`, 3 bytes each, at an address it computes"""
    for base, _, data in rd.ranges:
        start = data.find(bytes((0xCD, 0, 0xC3, 0xCD, 1, 0xC3)))
        if start >= 0:
            return [base + start + 3 * n for n in range(256)]
    return []


def load_hook_addrs() -> Set[int]:
    """Code addresses the runtime intercepts, taken from the HOOK_* lines of src/albion_addrs.h."""
    header = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "albion_addrs.h")
    with open(header) as f:
        hooks = re.findall(r"^#define HOOK_\w+\s+(0x[0-9A-Fa-f]+)u", f.read(), re.M)
    if not hooks:
        raise SystemExit(f"No HOOK_* addresses found in {header}")
    return {int(h, 16) for h in hooks}


def lift_main_exe(exe_path: str, out_dir: str):
    os.makedirs(out_dir, exist_ok=True)
    img = load_le(exe_path)
    rd = CodeReader(img)

    # Seed recursive descent from entry point + all LE fixup targets pointing into code objects
    seeds: Set[int] = {img.entry_addr}
    for src_addr, src_type, tgt_obj, tgt_addr in img.fixups:
        if rd.is_code_addr(tgt_addr):
            seeds.add(tgt_addr)

    seeds.update(find_int_stubs(rd))
    insns: Dict[int, DecodedInsn] = {}

    q = deque(sorted(seeds))
    visited_seeds: Set[int] = set(seeds)

    while q:
        pc = q.popleft()
        while pc not in insns and rd.is_code_addr(pc):
            ins = decode_insn(rd, pc)
            if ins is None:
                break
            insns[pc] = ins
            for t in ins.targets:
                if rd.is_code_addr(t) and t not in visited_seeds:
                    visited_seeds.add(t)
                    q.append(t)
            if not ins.falls_through:
                break
            pc = ins.next_addr

    # The 3D code is full of unrolled loops entered through `jmp [variable]` or `jmp reg`, which
    # recursive descent cannot follow. Sweep the code after each such jump until it meets decoded code.
    # Decoding too much is harmless: every instruction is its own entry point, and only
    # addresses the game really reaches are ever run.
    def is_computed_jump(addr: int) -> bool:
        op = rd.read(addr, 2)
        return op is not None and op[0] == 0xFF and (op[1] == 0x25 or 0xE0 <= op[1] <= 0xE7)

    computed_jumps = deque(sorted(a for a in insns if is_computed_jump(a)))
    while computed_jumps:
        pc = insns[computed_jumps.popleft()].next_addr
        while pc not in insns and rd.is_code_addr(pc):
            ins = decode_insn(rd, pc)
            if ins is None:
                break
            insns[pc] = ins
            if is_computed_jump(pc):
                computed_jumps.append(pc)
            pc = ins.next_addr

    # Mark all branch/seed targets
    for s in visited_seeds:
        if s in insns:
            insns[s].is_branch_target = True

    sorted_addrs = sorted(insns.keys())
    print(f"Recursive descent decoded {len(sorted_addrs)} instructions from {len(seeds)} initial seeds.")

    # Partition into chunks of ~1200 instructions each
    CHUNK_SIZE = 1200
    chunks: List[List[int]] = [
        sorted_addrs[i:i + CHUNK_SIZE]
        for i in range(0, len(sorted_addrs), CHUNK_SIZE)
    ]
    print(f"Partitioned into {len(chunks)} chunks.")

    # Map addr -> chunk_id (1-based; 0 = fallback)
    addr_to_chunk: Dict[int, int] = {}
    for cid, addrs in enumerate(chunks, start=1):
        for a in addrs:
            addr_to_chunk[a] = cid

    # Distribute chunks across 24 C translation units for fast parallel builds
    NUM_FILES = 24
    file_chunks: List[List[int]] = [[] for _ in range(NUM_FILES)]
    for cid in range(1, len(chunks) + 1):
        file_chunks[(cid - 1) % NUM_FILES].append(cid)

    jmp_re = re.compile(r"@JMP\(0x([0-9a-f]+)\)")

    hook_addrs = load_hook_addrs()

    for fidx, cids in enumerate(file_chunks):
        cpath = os.path.join(out_dir, f"chunk_{fidx:02d}.c")
        with open(cpath, "w") as f:
            f.write('#include "cpu.h"\n\n')
            for cid in cids:
                addrs = chunks[cid - 1]
                addr_set = set(addrs)
                f.write(f"void chunk_{cid:04d}(CPU *c) {{\n")
                f.write("    if (--c->poll_countdown == 0) cpu_periodic_poll(c);\n")
                f.write("    switch (c->eip) {\n")
                for a in addrs:
                    f.write(f"        case 0x{a:x}u: goto L_{a:x};\n")
                f.write("        default: return;\n    }\n")

                for idx_in_chunk, a in enumerate(addrs):
                    ins = insns[a]
                    f.write(f"L_{a:x}:\n")

                    def repl_jmp(m):
                        tgt = int(m.group(1), 16)
                        if tgt in hook_addrs:
                            return f"c->eip=0x{tgt:x}u;return;"
                        if tgt in addr_set:
                            if tgt <= a:
                                return f"if(--c->poll_countdown==0){{cpu_periodic_poll(c);if(!c->running)return;}}goto L_{tgt:x};"
                            return f"goto L_{tgt:x};"
                        return f"c->eip=0x{tgt:x}u;return;"

                    code = jmp_re.sub(repl_jmp, ins.code)
                    f.write(f"    {code}\n")

                    # If this instruction falls through, check if next_addr is NOT immediately next in chunk
                    if ins.falls_through:
                        nxt_in_chunk = addrs[idx_in_chunk + 1] if idx_in_chunk + 1 < len(addrs) else None
                        if nxt_in_chunk != ins.next_addr or ins.next_addr in hook_addrs:
                            if ins.next_addr in addr_set and ins.next_addr not in hook_addrs:
                                f.write(f"    goto L_{ins.next_addr:x};\n")
                            else:
                                f.write(f"    c->eip=0x{ins.next_addr:x}u;return;\n")
                f.write("}\n\n")

    # Emit dispatch.c
    dpath = os.path.join(out_dir, "dispatch.c")
    with open(dpath, "w") as f:
        f.write('#include "cpu.h"\n\n')
        for cid in range(1, len(chunks) + 1):
            f.write(f"void chunk_{cid:04d}(CPU *c);\n")
        f.write("\nstatic void chunk_fallback(CPU *c) { x86_interp_step(c); }\n\n")
        f.write("const ChunkFn g_chunks[] = {\n    chunk_fallback,\n")
        for cid in range(1, len(chunks) + 1):
            f.write(f"    chunk_{cid:04d},\n")
        f.write("};\n")
        f.write(f"const uint32_t g_chunk_count = {len(chunks) + 1}u;\n\n")
        f.write("uint16_t g_chunk_map[CODE_MAP_SIZE];\n\n")
        f.write("void init_chunk_map(void) {\n")
        f.write("    static const struct { uint32_t addr; uint16_t cid; } entries[] = {\n")
        for a in sorted_addrs:
            if 0x210000 <= a < 0x210000 + 0x120000:
                f.write(f"        {{0x{a:x}u, {addr_to_chunk[a]}u}},\n")
        f.write("    };\n")
        f.write("    for (size_t i = 0; i < sizeof(entries)/sizeof(entries[0]); i++) {\n")
        f.write("        g_chunk_map[entries[i].addr - CODE_MAP_BASE] = entries[i].cid;\n")
        f.write("    }\n")
        f.write("}\n")

    # Emit relocated LE image snapshot as a binary blob + metadata header for zero-dependency startup
    blob_path = os.path.join(out_dir, "albion_image.h")
    with open(blob_path, "w") as f:
        f.write("#ifndef ALBION_IMAGE_H\n#define ALBION_IMAGE_H\n#include <stdint.h>\n\n")
        f.write(f"#define ALBION_ENTRY_EIP 0x{img.entry_addr:08x}u\n")
        f.write(f"#define ALBION_INIT_ESP  0x{img.stack_addr:08x}u\n")
        f.write(f"#define ALBION_OBJ_COUNT {len(img.objects)}u\n")
        f.write("typedef struct { uint32_t base; uint32_t vsize; uint32_t data_len; const uint8_t *data; } AlbionSeg;\n")
        for obj in img.objects:
            # Trim trailing zeroes for compact C file
            d = bytes(obj.data)
            nz = len(d)
            while nz > 0 and d[nz - 1] == 0:
                nz -= 1
            f.write(f"extern const uint8_t g_seg_{obj.index}[];\n")
        f.write("extern const AlbionSeg g_albion_segs[ALBION_OBJ_COUNT];\n")
        f.write("#endif\n")

    img_c_path = os.path.join(out_dir, "image_data.c")
    with open(img_c_path, "w") as f:
        f.write('#include "albion_image.h"\n\n')
        lens = []
        for obj in img.objects:
            d = bytes(obj.data)
            nz = len(d)
            while nz > 0 and d[nz - 1] == 0:
                nz -= 1
            lens.append(nz)
            f.write(f"const uint8_t g_seg_{obj.index}[{max(1, nz)}] = {{\n")
            if nz == 0:
                f.write("    0\n")
            else:
                trimmed = d[:nz]
                for off in range(0, nz, 16):
                    row = ",".join(f"0x{b:02x}" for b in trimmed[off:off + 16])
                    f.write(f"    {row},\n")
            f.write("};\n\n")
        f.write("const AlbionSeg g_albion_segs[ALBION_OBJ_COUNT] = {\n")
        for obj, nz in zip(img.objects, lens):
            f.write(f"    {{0x{obj.base:08x}u, 0x{obj.vsize:08x}u, 0x{nz:08x}u, g_seg_{obj.index}}},\n")
        f.write("};\n")

    print(f"Generated {NUM_FILES} chunk files, dispatch.c, and image_data.c in {out_dir}")


if __name__ == "__main__":
    if len(sys.argv) < 3:
        print("Usage: python3 x86_lifter.py <path/to/MAIN.EXE> <out_dir>")
        raise SystemExit(1)
    exe = sys.argv[1]
    out = sys.argv[2]
    lift_main_exe(exe, out)
