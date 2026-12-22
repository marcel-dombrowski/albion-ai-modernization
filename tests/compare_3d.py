#!/usr/bin/env python3
"""Compare the native 3D view with the game's own renderer on every 3D map.

Usage: python3 tests/compare_3d.py /path/to/Albion [--maps 110 122] [--out folder]

On each map the camera visits up to 12 places and looks in 8 directions, up and down too, twice.
The game's own renderer and ours draw every view from the same frozen state, both at 360x192.
Our improvements are off: resolution, smoothing, widescreen, crosshair and so on.

    exact   pixels with exactly the same colour
    close   pixels whose colour ours also has at the same place or one pixel away
    error   average difference per colour channel, 0 to 255

With --out, the table and the least similar views are kept there: original, ours, difference.
The game folder itself is never written to: every map runs on its own temporary copy.
"""
import argparse
import csv
import os
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from boot_test import REPO, copy_game

MAPS = [101, 102, 103, 104, 105, 106, 107, 109, 110, 122, 123, *range(144, 149), *range(150, 165),
        *range(168, 174), 190, 195, 196, 198, 235, 238, 242, 244, 245, 246, *range(250, 257),
        272, 276, 277, 283, 284, 292]
WIDTH, HEIGHT = 360, 192
FRAME = WIDTH * HEIGHT * 3
TIMEOUT_S = 300
START_S = 40  # Without a 3D view by then the game is in a fight or a conversation: start elsewhere
STARTS = [(45, 40), (10, 10), (25, 25), (15, 35), (35, 12), (5, 20), (20, 5), (30, 30)]


def write_png(path: Path, width: int, height: int, rgb: bytes) -> None:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    rows = b"".join(b"\0" + rgb[y * width * 3:(y + 1) * width * 3] for y in range(height))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def save_view(frames: Path, pose: int, path: Path) -> None:
    with frames.open("rb") as file:
        file.seek(pose * 2 * FRAME)
        theirs, ours = file.read(FRAME), file.read(FRAME)
    gap = bytes(abs(a - b) for a, b in zip(theirs, ours))
    line = WIDTH * 3
    write_png(path, WIDTH * 3, HEIGHT, b"".join(
        picture[y * line:(y + 1) * line] for y in range(HEIGHT) for picture in (theirs, ours, gap)))


def run_game(cmd: list[str], work: Path, env: dict) -> tuple[int | None, str]:
    """Returns the exit code, None if the 3D view never appeared, and the last line of the log."""
    log = work / "log.txt"
    with log.open("wb") as output:
        run = subprocess.Popen(cmd, env=env, cwd=work, stdin=subprocess.DEVNULL, stdout=output,
                               stderr=subprocess.STDOUT, start_new_session=True)
        try:
            began = time.monotonic()
            while run.poll() is None:
                waited = time.monotonic() - began
                if waited > TIMEOUT_S or (waited > START_S and not (work / "poses.csv").exists()):
                    break
                time.sleep(0.2)
        finally:
            if run.poll() is None:
                os.killpg(run.pid, signal.SIGTERM)  # The game and the X server started for it
                try:
                    run.wait(10)
                except subprocess.TimeoutExpired:
                    os.killpg(run.pid, signal.SIGKILL)
                    run.wait()
                code = None
            else:
                code = run.returncode
    lines = log.read_text("latin-1").strip().splitlines()
    return code, lines[-1] if lines else ""


def compare_map(binary: Path, source: Path, number: int, out: Path | None, worst: int) -> tuple[list[dict], str]:
    """Returns the measured views and, if something went wrong, what."""
    problem = "no 3D view from any starting place"
    for x, y in STARTS:
        with tempfile.TemporaryDirectory(prefix="albion_3d_") as tmp:
            work = Path(tmp)
            game = work / "game"
            game.mkdir()
            copy_game(source, game)
            cmd = [str(binary), "--data-dir", str(game), "--map", str(number), "--x", str(x), "--y", str(y),
                   "--compare-3d", str(work)]
            env = {**os.environ, "XDG_CONFIG_HOME": str(work / "config"), "SDL_AUDIODRIVER": "dummy"}
            if shutil.which("xvfb-run"):  # Keep the windows off the desktop
                cmd = ["xvfb-run", "-n", str(1000 + number), "-s", "-screen 0 1280x720x24", *cmd]
                env |= {"SDL_VIDEODRIVER": "x11", "MESA_VK_WSI_DEBUG": "sw"}
                env.pop("WAYLAND_DISPLAY", None)
            code, last = run_game(cmd, work, env)
            if not (work / "poses.csv").exists():
                if code is not None:
                    problem = f"exit code {code}: {last}"
                continue
            if code != 0:
                return [], f"still running after {TIMEOUT_S} s" if code is None else f"exit code {code}: {last}"
            with (work / "poses.csv").open() as file:
                views = list(csv.DictReader(file))
            if any(int(view["map"]) != number for view in views):
                problem = f"the game opened map {views[0]['map']} instead"
                continue
            if out:
                for pose in sorted(range(len(views)), key=lambda i: float(views[i]["close"]))[:worst]:
                    save_view(work / "frames.rgb", pose, out / f"map{number}_view{pose:03}.png")
            return views, ""
    return [], problem


def mean(views: list[dict], key: str) -> float:
    return sum(float(view[key]) for view in views) / len(views)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("game", type=Path, help="folder with your copy of Albion")
    parser.add_argument("--binary", type=Path, default=REPO / "build/albion-linux")
    parser.add_argument("--maps", type=int, nargs="+", default=MAPS)
    parser.add_argument("--out", type=Path, help="keep the results in this folder")
    parser.add_argument("--worst", type=int, default=2, help="pictures to keep per map")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--min-close", type=float, default=0.0, help="fail if a map's average is lower")
    args = parser.parse_args()
    if not (args.game / "MAIN.EXE").is_file():
        parser.error(f"no MAIN.EXE in {args.game}")
    if not args.binary.is_file():
        parser.error(f"{args.binary} not found, run ./install.sh first")
    if args.out:
        args.out.mkdir(parents=True, exist_ok=True)

    everything, failed = [], False
    print(" map  views   exact   close  lowest   error")
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        runs = {number: pool.submit(compare_map, args.binary.resolve(), args.game, number, args.out, args.worst)
                for number in args.maps}
        for number, run in runs.items():
            views, problem = run.result()
            if problem:
                print(f"{number:4}  FAIL  {problem}", flush=True)
                failed = True
                continue
            lowest = min(float(view["close"]) for view in views)
            print(f"{number:4}  {len(views):5}  {mean(views, 'exact'):5.1f}%  {mean(views, 'close'):5.1f}%"
                  f"  {lowest:5.1f}%  {mean(views, 'error'):6.2f}", flush=True)
            failed |= mean(views, "close") < args.min_close
            everything += views
    if everything:
        print(f" all  {len(everything):5}  {mean(everything, 'exact'):5.1f}%  {mean(everything, 'close'):5.1f}%"
              f"  {min(float(view['close']) for view in everything):5.1f}%  {mean(everything, 'error'):6.2f}")
        if args.out:
            with (args.out / "views.csv").open("w", newline="") as file:
                table = csv.DictWriter(file, everything[0].keys())
                table.writeheader()
                table.writerows(everything)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
