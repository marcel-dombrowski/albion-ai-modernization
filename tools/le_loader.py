#!/usr/bin/env python3
"""
DOS/4GW Linear Executable (LE) loader and relocation resolver for Albion MAIN.EXE.
"""
import struct
from dataclasses import dataclass
from typing import List, Dict, Tuple


@dataclass
class LEObject:
    index: int        # 1-based object index
    vsize: int        # Virtual size
    base: int         # Relocated base linear address
    flags: int        # LE object flags (0x4 = executable, 0x2 = writable, 0x1 = readable)
    page_idx: int     # 1-based starting page map index
    page_cnt: int     # Number of pages
    data: bytearray   # Loaded + zero-padded bytes (size = vsize)

    @property
    def is_executable(self) -> bool:
        return bool(self.flags & 0x0004)


@dataclass
class LEImage:
    objects: List[LEObject]
    eip_obj: int
    eip_off: int
    esp_obj: int
    esp_off: int
    fixups: List[Tuple[int, int, int, int]]  # (src_addr, src_type, tgt_obj, tgt_addr)

    @property
    def entry_addr(self) -> int:
        return self.objects[self.eip_obj - 1].base + self.eip_off

    @property
    def stack_addr(self) -> int:
        return self.objects[self.esp_obj - 1].base + self.esp_off

    def get_obj_by_addr(self, addr: int):
        for obj in self.objects:
            if obj.base <= addr < obj.base + obj.vsize:
                return obj
        return None


def load_le(path: str) -> LEImage:
    with open(path, "rb") as f:
        raw = f.read()

    if raw[:2] != b"MZ":
        raise ValueError("Not an MZ/LE executable")
    le_off = struct.unpack_from("<I", raw, 0x3C)[0]
    if raw[le_off:le_off + 4] != b"LE\x00\x00":
        raise ValueError(f"Expected LE header at {hex(le_off)}")

    num_pages = struct.unpack_from("<I", raw, le_off + 0x14)[0]
    eip_obj, eip_off = struct.unpack_from("<II", raw, le_off + 0x18)
    esp_obj, esp_off = struct.unpack_from("<II", raw, le_off + 0x20)
    page_size = struct.unpack_from("<I", raw, le_off + 0x28)[0]
    last_page_size = struct.unpack_from("<I", raw, le_off + 0x2C)[0]
    obj_tbl_off, obj_cnt = struct.unpack_from("<II", raw, le_off + 0x40)
    obj_pagemap_off = struct.unpack_from("<I", raw, le_off + 0x48)[0]
    fixup_page_tbl_off = struct.unpack_from("<I", raw, le_off + 0x68)[0]
    fixup_rec_tbl_off = struct.unpack_from("<I", raw, le_off + 0x6C)[0]
    data_pages_off = struct.unpack_from("<I", raw, le_off + 0x80)[0]

    # Read object page map (4 bytes per entry in LE: 3-byte big-endian? Wait: in LE it's 2-byte high + 1-byte low + 1-byte flags)
    page_map = []
    for i in range(num_pages):
        o = le_off + obj_pagemap_off + i * 4
        b0, b1, b2, b3 = raw[o:o + 4]
        # In LE format: page number is 1-based, stored as big-endian 24-bit? Actually:
        # bytes 0..1 = high word (big-endian? usually 0), byte 2 = low byte (1-based), byte 3 = type (0=legal)
        # Standard LE page map entry: uint16_t high (BE), uint8_t low, uint8_t flags
        pnum = (b0 << 16) | (b1 << 8) | b2
        page_map.append((pnum, b3))

    objects: List[LEObject] = []
    # Map each 0-based page index -> (obj, page_offset_in_obj)
    page_to_obj: Dict[int, Tuple[LEObject, int]] = {}

    for i in range(obj_cnt):
        o = le_off + obj_tbl_off + i * 24
        vsize, reloc_base, flags, page_idx, page_cnt, _ = struct.unpack_from("<IIIIII", raw, o)
        reloc_base += 0x00200000  # Load above 2 MiB so 0x00000000..0x0009FFFF is free DOS conventional RAM
        buf = bytearray(vsize)
        obj = LEObject(
            index=i + 1,
            vsize=vsize,
            base=reloc_base,
            flags=flags,
            page_idx=page_idx,
            page_cnt=page_cnt,
            data=buf,
        )
        for p in range(page_cnt):
            pm_idx = (page_idx - 1) + p
            pnum, ptype = page_map[pm_idx]
            if ptype == 0 and pnum > 0:
                file_off = data_pages_off + (pnum - 1) * page_size
                psize = last_page_size if pnum == num_pages else page_size
                dst_off = p * page_size
                copy_len = min(psize, max(0, vsize - dst_off))
                if copy_len > 0:
                    buf[dst_off:dst_off + copy_len] = raw[file_off:file_off + copy_len]
            page_to_obj[pm_idx] = (obj, p * page_size)
        objects.append(obj)

    # Apply fixups
    fixup_page_offs = [
        struct.unpack_from("<I", raw, le_off + fixup_page_tbl_off + i * 4)[0]
        for i in range(num_pages + 1)
    ]
    rec_base = le_off + fixup_rec_tbl_off
    fixups: List[Tuple[int, int, int, int]] = []

    for p in range(num_pages):
        pos = rec_base + fixup_page_offs[p]
        end = rec_base + fixup_page_offs[p + 1]
        if pos >= end:
            continue
        obj, page_off = page_to_obj[p]
        while pos < end:
            src = raw[pos]
            fl = raw[pos + 1]
            pos += 2
            src_type = src & 0x0F
            is_list = bool(src & 0x20)
            if is_list:
                cnt = raw[pos]
                pos += 1
                src_offs = []
            else:
                src_off = struct.unpack_from("<h", raw, pos)[0]
                pos += 2
                src_offs = [src_off]

            if (fl & 3) != 0:
                raise ValueError(f"Unsupported non-internal fixup flags={hex(fl)}")

            if fl & 0x40:
                tgt_obj = struct.unpack_from("<H", raw, pos)[0]
                pos += 2
            else:
                tgt_obj = raw[pos]
                pos += 1

            tgt_off = 0
            if src_type != 2:
                if fl & 0x10:
                    tgt_off = struct.unpack_from("<I", raw, pos)[0]
                    pos += 4
                else:
                    tgt_off = struct.unpack_from("<H", raw, pos)[0]
                    pos += 2

            if is_list:
                for _ in range(cnt):
                    src_offs.append(struct.unpack_from("<h", raw, pos)[0])
                    pos += 2

            tgt_addr = objects[tgt_obj - 1].base + tgt_off

            for so in src_offs:
                off_in_obj = page_off + so
                if off_in_obj < 0 or off_in_obj + 4 > obj.vsize:
                    # Cross-page fixup (negative src_off) or out of bounds
                    if off_in_obj < 0:
                        continue
                    continue
                src_addr = obj.base + off_in_obj
                if src_type == 7:  # 32-bit offset
                    struct.pack_into("<I", obj.data, off_in_obj, tgt_addr)
                elif src_type == 8:  # 32-bit self-relative offset
                    rel = (tgt_addr - (src_addr + 4)) & 0xFFFFFFFF
                    struct.pack_into("<I", obj.data, off_in_obj, rel)
                else:
                    raise ValueError(f"Unsupported fixup src_type={hex(src_type)}")
                fixups.append((src_addr, src_type, tgt_obj, tgt_addr))

    # --- True 16:9 Widescreen 2D Map Patch (432x240 = 27 tiles wide, stride 24 -> 32) ---
    # Relocate Mapbuf_2D_over (0x34a19c, [16][24]) -> 0x3D0000 ([20][32], 640B)
    # Relocate Mapbuf_2D      (0x3482bc, [16][24][8]) -> 0x3D1000 ([20][32][8], 10240B)
    # 20 rows are enough for a view 240 pixels high (src/map2d_view.c): the game uses 16 + 3
    # This is safe for both 4:3 (360x240) and 16:9 (432x240)!
    code_obj = objects[0]
    for src_addr, src_type, tgt_obj, tgt_addr in fixups:
        if src_type == 7 and code_obj.base <= src_addr < code_obj.base + code_obj.vsize:
            off = src_addr - code_obj.base
            if tgt_addr == 0x0034A19C:
                struct.pack_into("<I", code_obj.data, off, 0x003D0000)
            elif tgt_addr == 0x003482BC:
                struct.pack_into("<I", code_obj.data, off, 0x003D1000)
            elif tgt_addr == 0x003482BE:
                struct.pack_into("<I", code_obj.data, off, 0x003D1002)

    # Update memset sizes: 0x180 -> 0x280 (0x217c47) and 0x1800 -> 0x2800 (0x217c36, 0x218f78)
    struct.pack_into("<I", code_obj.data, 0x217C48 - code_obj.base, 0x280)
    struct.pack_into("<I", code_obj.data, 0x217C37 - code_obj.base, 0x2800)
    struct.pack_into("<I", code_obj.data, 0x218F79 - code_obj.base, 0x2800)

    # Convert 14 exact `(y << 2) - y` (stride 24) instructions in 2d_map.c to `y << 2` (stride 32)
    stride_sub_addrs = [
        0x217F4B, 0x217FCE, 0x218149, 0x218252, 0x2182BA,
        0x218962, 0x2189C4, 0x2189F9, 0x218A5C, 0x218D1F,
        0x218D96, 0x218EE6, 0x219067, 0x2190F9,
    ]
    for sa in stride_sub_addrs:
        off = sa - code_obj.base
        assert code_obj.data[off] == 0x29, f"Expected sub opcode 0x29 at {hex(sa)}, got {hex(code_obj.data[off])}"
        code_obj.data[off] = 0x90
        code_obj.data[off + 1] = 0x90

    # Patch Init_2D_map Mapbuf_width (0x213387: mov word ptr [0x34a446], 0x168 -> 0x1E0 = 480)
    # 480x240 at original 8:9 CRT pixel aspect ratio = exact 16:9 (30 tiles wide, (480+31)/16 = 31 <= 32)
    off_mw = 0x21338E - code_obj.base
    assert struct.unpack_from("<H", code_obj.data, off_mw)[0] == 0x0168
    struct.pack_into("<H", code_obj.data, off_mw, 480)

    return LEImage(
        objects=objects,
        eip_obj=eip_obj,
        eip_off=eip_off,
        esp_obj=esp_obj,
        esp_off=esp_off,
        fixups=fixups,
    )


if __name__ == "__main__":
    import sys
    if len(sys.argv) < 2:
        print("Usage: python3 le_loader.py <path/to/MAIN.EXE>")
        raise SystemExit(1)
    img = load_le(sys.argv[1])
    print(f"Loaded LE: entry={hex(img.entry_addr)}, stack={hex(img.stack_addr)}, fixups={len(img.fixups)}")
    for obj in img.objects:
        kind = "CODE" if obj.is_executable else "DATA"
        print(f"  Obj {obj.index} [{kind}]: {hex(obj.base)}..{hex(obj.base + obj.vsize)} ({obj.vsize} bytes)")
