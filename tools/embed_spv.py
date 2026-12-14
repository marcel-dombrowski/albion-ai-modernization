#!/usr/bin/env python3
"""Compile GLSL shaders to SPIR-V via glslc and embed as C uint32_t arrays in spv_shaders.h."""
import os, subprocess, sys, struct

def main():
    shader_dir = sys.argv[1]
    out_header = sys.argv[2]
    shaders = [
        ("spv_quad2d_vert",  "quad2d.vert"),
        ("spv_quad2d_frag",  "quad2d.frag"),
        ("spv_overlay_frag", "overlay.frag"),
        ("spv_world3d_vert", "world3d.vert"),
        ("spv_world3d_frag", "world3d.frag"),
    ]
    os.makedirs(os.path.dirname(out_header), exist_ok=True)
    lines = [
        "/* Auto-generated SPIR-V shaders — do not edit */",
        "#pragma once",
        "#include <stdint.h>",
        "#include <stddef.h>",
        "",
    ]
    for sym, fname in shaders:
        src = os.path.join(shader_dir, fname)
        spv = out_header + "." + fname + ".spv"
        subprocess.check_call(["glslc", "-O", src, "-o", spv])
        with open(spv, "rb") as f:
            data = f.read()
        os.remove(spv)
        words = struct.unpack("<" + "I" * (len(data) // 4), data)
        lines.append(f"static const uint32_t {sym}[] = {{")
        for i in range(0, len(words), 8):
            chunk = ", ".join(f"0x{w:08X}u" for w in words[i:i+8])
            lines.append(f"    {chunk},")
        lines.append("};")
        lines.append(f"static const size_t {sym}_size = sizeof({sym});")
        lines.append("")
    with open(out_header, "w") as f:
        f.write("\n".join(lines))

if __name__ == "__main__":
    main()
