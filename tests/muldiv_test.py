#!/usr/bin/env python3
"""Checks the recompiled MUL, IMUL, DIV and IDIV against the interpreter and a reference. Needs no game files."""
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))
import x86_lifter as lifter  # noqa: E402

CODE_AT = 0x1000


class Code(lifter.CodeReader):
    def __init__(self, code: bytes):
        self.ranges = [(CODE_AT, CODE_AT + len(code), code)]


def main() -> int:
    forms = []
    code = b""
    for size, start in ((1, b"\xF6"), (2, b"\x66\xF7"), (4, b"\xF7")):
        for sub, name in enumerate(("mul", "imul", "div", "idiv"), start=4):
            for reg in (*range(8), -1):
                modrm = bytes((0xC0 | sub << 3 | reg,)) if reg >= 0 else bytes((0x43 | sub << 3, 8))  # [ebx+8]
                forms.append((f"{name}{size * 8} {'memory' if reg < 0 else f'register {reg}'}",
                              CODE_AT + len(code), size, sub, reg))
                code += start + modrm
    reader = Code(code + bytes(16))
    header = [f"#define CODE_AT 0x{CODE_AT:x}u", f"static const uint8_t g_code[] = {{{','.join(map(str, code))}}};"]
    table = []
    for i, (name, addr, size, sub, reg) in enumerate(forms):
        insn = lifter.decode_insn(reader, addr)
        if "x86_interp_step" in insn.code:
            print(f"{name} is not recompiled")
            return 1
        header.append(f"static void lifted_{i}(CPU *c) {{ {insn.code} }}")
        table.append(f'{{"{name}", 0x{addr:x}u, 0x{insn.next_addr:x}u, {size}, {sub}, {reg}, lifted_{i}}}')
    header.append("static const Form g_forms[] = {\n" + ",\n".join(table) + "};\n")
    with tempfile.TemporaryDirectory(prefix="albion_test_") as tmp:
        (Path(tmp) / "lifted.h").write_text("\n".join(header))
        test = str(Path(tmp) / "muldiv_test")
        subprocess.run(["cc", "-std=gnu99", "-O2", "-fsanitize=undefined", "-fno-sanitize=alignment,shift",
                        "-fno-sanitize-recover=undefined", "-I", tmp, "-I", str(REPO / "src"), "-o", test,
                        str(REPO / "tests/muldiv_test.c"), str(REPO / "src/cpu.c"), "-lm"], check=True)
        return subprocess.run([test]).returncode


if __name__ == "__main__":
    sys.exit(main())
