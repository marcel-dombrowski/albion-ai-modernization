#!/usr/bin/env python3
"""Start the port headless on a temporary copy of the game and check that it runs.

Usage: python3 tests/boot_test.py /path/to/Albion [--binary build/albion-linux]

The game folder itself is never written to: every check runs on its own temporary copy.
Only one copy of the game runs at a time, and none is left running when the test ends.
"""
import argparse
import collections
import contextlib
import fcntl
import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))

import x86_lifter as lifter  # noqa: E402
from le_loader import load_le  # noqa: E402

LINK_ABOVE_BYTES = 50_000_000  # link the CD image, copy everything the game may write to
TIMEOUT_S = 300
SAVED_PLACE = 0x16  # where map, x and y stand in a save file, after the name
DATA_IN_CODE = {0x29159D}  # a variable the recompiler also lifts as an instruction, never executed


@contextlib.contextmanager
def running_game(cmd: list[str], work: Path, env: dict, log: Path):
    """Start the game. Afterwards, also after an error or Ctrl+C, close it with everything it started:
    the X server and the speech worker are in the same process group."""
    with (Path(tempfile.gettempdir()) / f"albion_test_{os.getuid()}.lock").open("w") as lock, \
            log.open("wb") as output:
        fcntl.flock(lock, fcntl.LOCK_EX)  # Wait for the game of another test
        run = subprocess.Popen(cmd, env=env, cwd=work, stdin=subprocess.DEVNULL, stdout=output,
                               stderr=subprocess.STDOUT, start_new_session=True)
        try:
            yield run
        finally:
            with contextlib.suppress(ProcessLookupError):  # Raised once nothing of the group is left
                os.killpg(run.pid, signal.SIGTERM)
                give_up = time.monotonic() + 10
                while time.monotonic() < give_up:
                    run.poll()
                    os.killpg(run.pid, 0)
                    time.sleep(0.05)
                os.killpg(run.pid, signal.SIGKILL)
            run.wait()


def exit_on_sigterm() -> None:
    """Without this, stopping the test with kill or timeout would leave the game running."""
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))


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


def check_quicksave(game: Path, output: str, start: tuple[int, int, int]) -> list[str]:
    """--save-test saves, loads and saves again. The last save must hold the place of the start."""
    problems = []
    if output.count("[SAVE] SAVES/SAVE.099 written") != 2 or output.count("[LOAD]") != 1:
        problems.append("did not save, load and save again")
    if list((game / "SAVES").glob("*.tmp")):
        problems.append("a temporary save file was left behind")
    save = game / "SAVES/SAVE.099"
    if "written" in output and save.is_file():
        data = save.read_bytes()
        place = struct.unpack_from("<3H", data, SAVED_PLACE + len("Quicksave"))
        if place != start:
            problems.append(f"saved map, x, y {place} instead of {start}")
    return problems


def check_inventory(output: str, frame: Path) -> list[str]:
    """--screen-test fills the columns beside the 360-column artwork with one colour and opens the inventory.
    The last frame must show it centred, with the stone background at both sides and nothing left over."""
    if not re.search(r"Dumped 480x240 frame .*scr=4, artwork=1", output):
        return ["the inventory is not open or not centred"]
    pixels = frame.read_bytes().split(b"\n", 3)[3]
    problems = []
    for side, first in (("left", 0), ("right", 420)):
        colours = collections.Counter(pixels[(y * 480 + x) * 3:(y * 480 + x) * 3 + 3]
                                      for y in range(240) for x in range(first, first + 60))
        if colours.most_common(1)[0][1] > 60 * 240 // 2:
            problems.append(f"the {side} side of the inventory is not the stone background")
    return problems


def boot(binary: Path, source: Path, work: Path, *args: str, starts: int = 1,
         saved_place: tuple[int, int, int] | None = None) -> list[str]:
    """Run the game and check that it kept running and drew a picture. Returns the problems."""
    game = work / "game"
    game.mkdir(parents=True)
    copy_game(source, game)
    frame = work / "frame.ppm"
    cmd = [str(binary), "--data-dir", str(game), "--headless", "--dump-frame", str(frame), *args]
    env = {**os.environ, "XDG_CONFIG_HOME": str(work / "config")}
    log = work / "log.txt"
    with running_game(cmd, work, env, log) as run:
        try:
            run.wait(TIMEOUT_S)
        except subprocess.TimeoutExpired:
            return [f"still running after {TIMEOUT_S} s"]
    output = log.read_text("latin-1")

    problems = []
    if run.returncode < 0:
        problems.append(f"crashed with signal {-run.returncode}")
    for line in output.splitlines():
        if re.search(r"error has occurred|could not be|does not exist|please start", line, re.I):
            problems.append(line.strip())
        elif line.startswith("[INTERPRETED]"):
            problems.append(f"not recompiled: {line.removeprefix('[INTERPRETED] ')}")
    for error_log in game.rglob("ERROR.LOG"):
        text = error_log.read_text("latin-1").strip()
        if text:
            problems.append(f"ERROR.LOG: {text}")
    stops = output.count("[DIAG] Reached max_polls")
    if stops != starts:
        problems.append(f"{stops} of {starts} starts kept running until the poll limit")
    if saved_place:
        problems += check_quicksave(game, output, saved_place)
    if "--screen-test" in args and frame.exists():
        problems += check_inventory(output, frame)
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

    saves = {"save and load on 2D map 300": (300, 42, 66), "save and load on 3D map 110": (110, 45, 40)}
    boots = {
        "main menu": (["--max-polls", "1500"], 1),
        "restart, as after the intro and credits": (["--max-polls", "600", "--restarts", "2"], 3),
        "2D map 300": (["--map", "300", "--max-polls", "1500"], 1),
        "3D map 110": (["--3d-test", "--max-polls", "2000", "--dump-code", "code.bin"], 1),
    }
    for number in (300, 110):
        boots[f"inventory centred, on map {number}"] = (["--map", str(number), "--screen-test",
                                                         "--max-polls", "4000"], 1)
    for name, (start_map, x, y) in saves.items():
        boots[name] = (["--map", str(start_map), "--x", str(x), "--y", str(y), "--save-test",
                        "--max-polls", "6000"], 1)
    exit_on_sigterm()
    binary = args.binary.resolve()
    ok = True
    with tempfile.TemporaryDirectory(prefix="albion_test_") as tmp:
        for i, (name, (flags, starts)) in enumerate(boots.items()):
            ok &= report(name, boot(binary, args.game, Path(tmp) / str(i), *flags, starts=starts,
                                    saved_place=saves.get(name)))
        dump = Path(tmp) / str(list(boots).index("3D map 110")) / "code.bin"
        ok &= report("no recompiled instruction was patched unnoticed",
                     find_unnoticed_patches(args.game, dump))
    print("All checks passed." if ok else "Some checks failed.")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
