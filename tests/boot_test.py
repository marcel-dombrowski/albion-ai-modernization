#!/usr/bin/env python3
"""Start the port headless on a temporary copy of the game and check that it runs.

Usage: python3 tests/boot_test.py /path/to/Albion [--binary build/albion-linux]

The game folder itself is never written to: every check runs on its own temporary copy.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))

import x86_lifter as lifter  # noqa: E402
from le_loader import load_le  # noqa: E402

LINK_ABOVE_BYTES = 50_000_000  # link the CD image, copy everything the game may write to
TIMEOUT_S = 300
DATA_IN_CODE = {0x29159D}  # a variable the recompiler also lifts as an instruction, never executed


def copy_game(src: Path, dst: Path) -> None:
    for entry in src.iterdir():
        if entry.resolve() == REPO or entry.name.startswith("."):
            continue
        target = dst / entry.name
        if entry.is_dir():
            if entry.name.upper() in ("XLDLIBS", "SAVES"):
                shutil.copytree(entry, target)
        elif entry.stat().st_size > LINK_ABOVE_BYTES:
            target.symlink_to(entry.resolve())
        else:
            shutil.copy(entry, target)
    for path in dst.rglob("*"):
        if not path.is_symlink():
            path.chmod(path.stat().st_mode | 0o200)
    for log in dst.rglob("ERROR.LOG"):
        log.unlink()


def count_colours(ppm: Path) -> int:
    pixels = ppm.read_bytes().split(b"\n", 3)[3]
    return len({pixels[i:i + 3] for i in range(0, len(pixels), 3)})


def boot(binary: Path, source: Path, work: Path, *args: str, starts: int = 1) -> list[str]:
    """Run the game and check that it kept running and drew a picture. Returns the problems."""
    game = work / "game"
    game.mkdir(parents=True)
    copy_game(source, game)
    frame = work / "frame.ppm"
    cmd = [str(binary), "--data-dir", str(game), "--headless", "--dump-frame", str(frame), *args]
    env = {**os.environ, "XDG_CONFIG_HOME": str(work / "config")}
    try:
        run = subprocess.run(cmd, env=env, cwd=work, timeout=TIMEOUT_S, stdin=subprocess.DEVNULL,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    except subprocess.TimeoutExpired:
        return [f"still running after {TIMEOUT_S} s"]
    output = run.stdout.decode("latin-1")

    problems = []
    if run.returncode < 0:
        problems.append(f"crashed with signal {-run.returncode}")
    for line in output.splitlines():
        if re.search(r"error has occurred|could not be|does not exist|please start", line, re.I):
            problems.append(line.strip())
    for log in game.rglob("ERROR.LOG"):
        text = log.read_text("latin-1").strip()
        if text:
            problems.append(f"ERROR.LOG: {text}")
    stops = output.count("[DIAG] Reached max_polls")
    if stops != starts:
        problems.append(f"{stops} of {starts} starts kept running until the poll limit")
    if not frame.exists():
        problems.append("no frame was written")
    elif count_colours(frame) < 16:
        problems.append(f"the last frame has only {count_colours(frame)} colours")
    return problems


def find_unnoticed_patches(game: Path, dump: Path) -> list[str]:
    """The game patches some of its own code. The recompiler has to know every such place,
    because recompiled code would otherwise keep using the old instruction."""
    if not dump.exists():
        return ["no code dump was written"]
    code = dump.read_bytes()
    base = int(re.search(r"#define CODE_MAP_BASE (0x[0-9a-fA-F]+)",
                         (REPO / "src/cpu.h").read_text()).group(1), 16)
    reader = lifter.CodeReader(load_le(str(game / "MAIN.EXE")))
    problems = []
    for match in re.finditer(r"\{0x([0-9a-f]+)u, ", (REPO / "gen/dispatch.c").read_text()):
        addr = int(match.group(1), 16)
        if addr in DATA_IN_CODE:
            continue
        size = lifter.decode_insn(reader, addr).next_addr - addr
        before, now = reader.read(addr, size), code[addr - base:addr - base + size]
        if before != now and not (lifter.reads_disp_live(addr, before) and before[:2] == now[:2]):
            problems.append(f"0x{addr:06X}: {before.hex()} became {now.hex()}")
    return problems


def report(name: str, problems: list[str]) -> bool:
    print(f"{'FAIL' if problems else 'ok  '}  {name}", flush=True)
    for problem in problems[:10]:
        print(f"        {problem}")
    return not problems


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("game", type=Path, help="folder with your copy of Albion")
    parser.add_argument("--binary", type=Path, default=REPO / "build/albion-linux")
    args = parser.parse_args()
    if not (args.game / "MAIN.EXE").is_file():
        parser.error(f"no MAIN.EXE in {args.game}")
    if not args.binary.is_file():
        parser.error(f"{args.binary} not found, run ./install.sh first")

    boots = {
        "main menu": (["--max-polls", "1500"], 1),
        "restart, as after the intro and credits": (["--max-polls", "600", "--restarts", "2"], 3),
        "2D map 300": (["--map", "300", "--max-polls", "1500"], 1),
        "3D map 110": (["--3d-test", "--max-polls", "2000", "--dump-code", "code.bin"], 1),
    }
    binary = args.binary.resolve()
    ok = True
    with tempfile.TemporaryDirectory(prefix="albion_test_") as tmp:
        with ThreadPoolExecutor(max_workers=2) as pool:
            runs = {name: pool.submit(boot, binary, args.game, Path(tmp) / str(i), *flags, starts=starts)
                    for i, (name, (flags, starts)) in enumerate(boots.items())}
            for name, run in runs.items():
                ok &= report(name, run.result())
        dump = Path(tmp) / str(list(boots).index("3D map 110")) / "code.bin"
        ok &= report("no recompiled instruction was patched unnoticed",
                     find_unnoticed_patches(args.game, dump))
    print("All checks passed." if ok else "Some checks failed.")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
