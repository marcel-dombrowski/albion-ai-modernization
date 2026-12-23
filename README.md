# Albion (1995) — Native Linux Vulkan Modernization

A native 64-bit Linux port and modernization of Blue Byte's 1995 RPG **Albion (v1.38)**, built via static DOS/4GW LE-to-C99 recompilation with an **SDL2 + Vulkan** renderer.

> **Copyright Notice:** This repository contains **zero** copyrighted game assets, binaries, or lifted game code. You must own a legal copy of **Albion** (e.g. from GOG or original CD) to build and run this project. The included `install.sh` script reads your local `MAIN.EXE` and builds the native Linux executable on your machine.

---

## Features

- **Native 64-bit Linux Binary**: Static x86-32 LE-to-C99 recompiler (`tools/le_loader.py`, `tools/x86_lifter.py`) + flat-memory runtime, DOS/DPMI/MSCDEX layer, and direct MODE2/2352 `game.gog` ISO9660 reader (no DOSBox required).
- **Native-Resolution Vulkan 3D Renderer (1080p / 1440p / 4K)**:
  - Reconstructs Albion's 3D world (floors, ceilings, walls, horizontal/upright objects, NPCs, sky panorama, and animated shade-table water/fountains) directly from live guest memory at native display resolution. Places, sizes, pictures, animations, brightness, fog and painting order follow the original renderer's own rules; looking up and down reaches ±85°.
  - **3D view**: `WIDE` (default, 48° high and 82° wide at 16:9) or `ORIGINAL`, the narrower field of view of 1995 (25° high). Change it at any time under `MODERN` → `3D VIEW`, with `--3d-view wide|original`, or with `wide_3d=1|0` in `config.ini`. Clicks hit what is shown in both. Pop-up menus, message windows, questions and conversations open over the native view without changing it.
  - Instant live toggle (**`` ` `` (Backtick)** / **`F10`** / Xbox **`RT`**) between **Modern Vulkan HD** and **Original 1995 Albion** at any time.
- **Modernized 2D Exploration & 4K UI**:
  - True 16:9 widescreen (`480×240` borderless viewport, 30×15 tiles at 8:9 CRT PAR) with transparent floating party portraits, slim health bars, optional live minimap, mouse-wheel zoom (`1.0x–1.8x`), 2D `WASD` movement, and subtle atmospheric bloom.
  - Clean centered presentation, with stone at both sides, for all screens the game has as 360×240 pictures (Inventory, Character Sheet, Shops, Chests, Combat, Automap, Rest). Conversations keep the full-width map behind them. Mouse mapping is 4K/HiDPI-accurate everywhere.
- **Display & CRT Shaders (`F2`)**:
  - HD Pixel-Art (`xBR`), Sharp Bilinear, Curved Sony Trinitron (`crt`), Flat PVM (`crt-flat`), SVGA Shadow Mask (`crt-shadow`), Nearest, and Linear—all compiled as embedded Vulkan SPIR-V shaders.
- **Modern FPS 3D Controls & Comfort Suite**:
  - Auto-captured **3D Mouselook** (X/Y camera rotation) + **`WASD`** movement (`A`/`D` strafe left/right), `Tab`/`F6` to toggle cursor capture.
  - Dynamic peripheral tunneling vignette, steady center fixation anchor, horizon auto-leveling, optional 30° discrete snap-turning (`F7`), and live heading compass.
- **Native Context-Aware Xbox Controller Support**:
  - Full SDL2 GameController support tailored to 3D exploration, 2D exploration, dialogs, menus, and inventory (analog movement/look, context interact/cancel, cycling, live graphics toggle on `RT`).
- **Native Linux Audio & FMV**:
  - Hooks all 30 Miles AIL/32 functions directly to SDL2 44.1 kHz stereo audio (unsigned 8-bit PCM SFX mixer + 48-voice XMIDI synthesizer) and plays `INTRO.SMK` / `CREDITS.SMK` via `mpv` or `ffplay`.
- **Offline Multi-Voice Neural TTS (Kokoro-82M)**:
  - Speaks in-game dialogue (cutscenes, map events, NPC conversations, and narrator text) with automatic music/SFX ducking and instant click-to-skip cancellation.
  - Distinct voices assigned by character, gender, and race—customizable in-game (**Options → `TTS` / `VOICES`**) or via `~/.config/albion-linux/voices.ini`.
- **Special mouse pointers on the 2D maps**:
  - The walking arrow turns into a speech bubble, a hand, a magnifying glass or a gold key when the mouse rests on something that a right click can talk to, take or use, examine or unlock, with a label that names it. Can be switched off in **Options → `MODERN` → `2D POINTERS`**.
- **Integrated Options Menu & Modern QOL**:
  - Modern settings and TTS voice picker integrated directly as tabs (`CLASSIC` | `MODERN` | `TTS` | `VOICES`) inside Albion's real Options window.
  - **Quicksave (`F5`)**, **Quickload (`F9` / `Shift+F5`)**, **Periodic Autosave**, persistent config (`~/.config/albion-linux/config.ini`), instant screenshots (`PrintScreen` / `Ctrl+P`), unrestricted mouse movement, and clean `Alt+F4` / `Ctrl+Q` exit.

---

## Requirements

- A legal copy of **Albion** (GOG version recommended, containing `MAIN.EXE` and `game.gog` / `XLDLIBS/`).
- Linux build tools: `gcc` (or `clang`), `cmake`, `ninja` (or `make`), `pkg-config`, `python3`, `SDL2` dev headers, `Vulkan` dev headers/loader, and `glslc` (shaderc).
- Optional: `mpv` or `ffplay` for Smacker `.SMK` intro/credits FMVs; `uv` or `python3 -m venv` + `curl` for offline Kokoro-82M TTS.

---

## Quick Start

```bash
git clone --recurse-submodules https://github.com/marcel-dombrowski/albion-ai-modernization.git
cd albion-ai-modernization
chmod +x install.sh
./install.sh
```

`install.sh` prompts for the path to your Albion installation (or pass it directly: `./install.sh /path/to/Albion`), lifts `MAIN.EXE` into `gen/`, compiles SPIR-V shaders and `build/albion-linux`, and optionally sets up Kokoro-82M TTS and a desktop launcher.

### Running the Game

```bash
./build/albion-linux --fullscreen
```

Jump straight into a 3D city (Jirinaar, Map 110) to test the Vulkan 3D renderer and controls:

```bash
./build/albion-linux --3d-test --fullscreen
```

---

## Hotkeys

| Key | Action |
|---|---|
| `` ` `` (Backtick) / `F10` | Toggle **Modern Vulkan HD** ↔ **Original 1995 Albion** |
| `F1` | Cycle Game Speed (`1.0x` / `1.5x` / `2.0x`) |
| `F2` | Cycle Display / CRT / xBR Shader |
| `F3` | Toggle Kokoro-82M TTS Speech |
| `F4` | Toggle Audio Mute |
| `F5` | Quicksave (Slot 99) |
| `F9` / `Shift+F5` | Quickload (Slot 99, or Autosave Slot 98 if there is no quicksave) |
| `F6` / `Tab` | Toggle 3D Mouselook Capture |
| `F7` | Toggle 3D 30° Snap-Turn |
| `F8` | Toggle 3D Motion-Sickness Comfort Mode |
| `F11` | Toggle Fullscreen |
| `F12` | Open Modern Options / TTS Voices Overlay |
| `PrintScreen` / `Ctrl+P` | Save Screenshot to `~/Pictures/Albion/` |
| `Alt+F4` / `Ctrl+Q` | Clean Exit |

---

## Development

After changing anything in `tools/` or adding a `HOOK_*` address, run `./install.sh` again so that `gen/` is regenerated.

| Files | Contents |
|---|---|
| `tools/le_loader.py`, `tools/x86_lifter.py` | Recompiler: reads `MAIN.EXE` and writes C code to `gen/` |
| `src/main.c` | Command line, start-up, and restart after videos |
| `src/cpu.*`, `src/dos.*`, `src/iso9660.*` | CPU helpers and interpreter, DOS services, CD image |
| `src/vga.*` | Video memory, palette, and VGA/VESA registers as the game sees them |
| `src/albion_addrs.h` | Names for the game's variables, functions, and hook addresses |
| `src/hover2d.*` | Special mouse pointers over people and things on the 2D maps |
| `src/game_hooks.*` | Changes to the game's behaviour at fixed code addresses (saves, options, widescreen, original bugs) |
| `src/game_state.*` | What the game is doing right now, and the 3D camera |
| `src/input_sdl.*`, `src/gamepad_sdl.*` | Keyboard, mouse, hotkeys, and controller |
| `src/video_sdl.*`, `src/vk_renderer.*`, `src/albion_3d_scene.*` | Window, presentation, and Vulkan rendering |
| `src/view3d_pick.*` | Finds what a click in the 3D view hits, in the field of view shown |
| `src/window3d_view.*` | Takes the game's pop-up menus and message windows out of its screen, to show them over the 3D view |
| `src/modern_ui.*` | HUD, options, and overlays |
| `src/audio_sdl.*`, `src/tts_engine.*` | Sound, music, and speech |

### Boot test

```bash
python3 tests/boot_test.py /path/to/Albion
```

This starts the built game without a window on temporary copies of your game folder. It checks the main menu, a 2D map, a 3D map, the restart after videos, that all code that ran was recompiled, and that the game did not patch any code the recompiler doesn't know about. It does not test Vulkan output, sound, or controllers. Both tests here run one copy of the game at a time and close it when they end or are interrupted.

### Multiply and divide test

```bash
python3 tests/muldiv_test.py
```

This compares the recompiled multiply and divide instructions with the interpreter and with a separate reference, for all 8-bit operands and for edge cases and random values in 16 and 32 bits. It needs a C compiler but no game files, and takes about a minute.

### 3D comparison

```bash
python3 tests/compare_3d.py /path/to/Albion --out results
```

This draws up to 192 views on every 3D map with both the original renderer and the Vulkan one, from the same frozen game state with all improvements off and the original field of view, and measures how far they differ. It keeps the least similar views as pictures: original, ours, difference. It needs a Vulkan driver, and `xvfb-run` if no windows should appear. `--maps 110` tests a single map.
