#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ALBION_DIR=""
SETUP_TTS="ask"
SETUP_DESKTOP="ask"

usage() {
    cat <<EOF
Albion Native Linux Port - Installer & Builder

Usage: $0 [ALBION_GAME_DIR] [options]

Options:
  --tts          Automatically install Kokoro-82M offline neural TTS (~115 MB)
  --no-tts       Skip Kokoro-82M TTS setup
  --desktop      Create a Linux desktop application launcher
  --no-desktop   Skip desktop application launcher creation
  -h, --help     Show this help message

You must provide your own legal copy of Albion (e.g. GOG or original CD),
pointing to the folder containing MAIN.EXE and XLDLIBS/ (or game.gog).
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --tts)        SETUP_TTS="yes"; shift ;;
        --no-tts)     SETUP_TTS="no"; shift ;;
        --desktop)    SETUP_DESKTOP="yes"; shift ;;
        --no-desktop) SETUP_DESKTOP="no"; shift ;;
        -h|--help)    usage; exit 0 ;;
        -*)           echo "Unknown option: $1" >&2; usage; exit 1 ;;
        *)
            if [[ -z "$ALBION_DIR" ]]; then
                ALBION_DIR="$1"
            else
                echo "Unexpected argument: $1" >&2; usage; exit 1
            fi
            shift
            ;;
    esac
done

echo "============================================================"
echo "  Albion (1995) - Native Linux Port Installer & Builder"
echo "============================================================"
echo

# 1. Check build dependencies
missing=()
for cmd in python3 cmake pkg-config cc; do
    command -v "$cmd" >/dev/null 2>&1 || missing+=("$cmd")
done
if ! pkg-config --exists sdl2 2>/dev/null; then
    missing+=("sdl2-dev / SDL2")
fi
if ! pkg-config --exists vulkan 2>/dev/null; then
    missing+=("Vulkan headers and loader")
fi
command -v glslc >/dev/null 2>&1 || missing+=("glslc (shaderc)")
if [[ ${#missing[@]} -gt 0 ]]; then
    echo "Error: Missing required build dependencies: ${missing[*]}" >&2
    echo "Install them via your distro's package manager (e.g. cmake, ninja/make, gcc, pkg-config, python3, sdl2, vulkan headers and loader, shaderc) and re-run." >&2
    exit 1
fi

# 2. Ask for the user's legal Albion installation directory if not supplied
if [[ -z "$ALBION_DIR" ]]; then
    default_guess=""
    for candidate in \
        "$HOME/Games/Heroic/Albion" \
        "$HOME/Games/Albion" \
        "$HOME/GOG Games/Albion" \
        "$(dirname "$SCRIPT_DIR")"; do
        if [[ -f "$candidate/MAIN.EXE" || -f "$candidate/main.exe" ]]; then
            default_guess="$candidate"
            break
        fi
    done

    if [[ -n "$default_guess" ]]; then
        read -rp "Path to your Albion installation [$default_guess]: " ALBION_DIR
        ALBION_DIR="${ALBION_DIR:-$default_guess}"
    else
        read -rp "Path to your Albion installation (folder containing MAIN.EXE): " ALBION_DIR
    fi
fi

# Expand leading ~
ALBION_DIR="${ALBION_DIR/#\~/$HOME}"
if [[ ! -d "$ALBION_DIR" ]]; then
    echo "Error: Directory not found: $ALBION_DIR" >&2
    exit 1
fi
ALBION_DIR="$(cd "$ALBION_DIR" && pwd)"

MAIN_EXE=""
if [[ -f "$ALBION_DIR/MAIN.EXE" ]]; then
    MAIN_EXE="$ALBION_DIR/MAIN.EXE"
elif [[ -f "$ALBION_DIR/main.exe" ]]; then
    MAIN_EXE="$ALBION_DIR/main.exe"
elif [[ -f "$ALBION_DIR/ALBION/MAIN.EXE" ]]; then
    ALBION_DIR="$ALBION_DIR/ALBION"
    MAIN_EXE="$ALBION_DIR/MAIN.EXE"
else
    echo "Error: Could not find MAIN.EXE in '$ALBION_DIR'." >&2
    echo "Please point to the folder containing your legal copy of Albion's MAIN.EXE." >&2
    exit 1
fi

echo "Found Albion executable: $MAIN_EXE"
# The hooks and names in src/ use fixed addresses, so only this exact version works
SUPPORTED_SHA256="476227b0391cf3452166b7a1d52b012ccf6c86bc9e46886dafbed343e9140710"
if [[ "$(sha256sum "$MAIN_EXE" | cut -d' ' -f1)" != "$SUPPORTED_SHA256" ]]; then
    echo "Warning: this is not the MAIN.EXE this port was made for (v1.38, GOG release)." >&2
    echo "         The game will probably crash or misbehave." >&2
fi
echo

# 3. Lift MAIN.EXE -> gen/
echo "[1/3] Lifting MAIN.EXE to native C99 sources in gen/..."
mkdir -p "$SCRIPT_DIR/gen"
python3 "$SCRIPT_DIR/tools/x86_lifter.py" "$MAIN_EXE" "$SCRIPT_DIR/gen"

# 4. Configure and compile native binary via CMake
echo
echo "[2/3] Building native Linux binary (build/albion-linux)..."
CMAKE_GEN_ARGS=()
if command -v ninja >/dev/null 2>&1; then
    CMAKE_GEN_ARGS=(-G Ninja)
fi
cmake -S "$SCRIPT_DIR" -B "$SCRIPT_DIR/build" "${CMAKE_GEN_ARGS[@]}" \
    -DALBION_DATA_DIR="$ALBION_DIR"
cmake --build "$SCRIPT_DIR/build" -j"$(nproc)"

echo
echo "Built: $SCRIPT_DIR/build/albion-linux"

# 5. Optional Kokoro-82M offline neural TTS setup
if [[ "$SETUP_TTS" == "ask" ]]; then
    echo
    read -rp "Install offline Kokoro-82M neural TTS for spoken dialogue (~115 MB)? [Y/n]: " ans
    if [[ -z "$ans" || "$ans" =~ ^[Yy]$ ]]; then
        SETUP_TTS="yes"
    else
        SETUP_TTS="no"
    fi
fi

if [[ "$SETUP_TTS" == "yes" ]]; then
    echo
    echo "[3/3] Setting up Kokoro-82M neural TTS in tts/.venv and tts/models..."
    mkdir -p "$SCRIPT_DIR/tts/models"
    if [[ ! -x "$SCRIPT_DIR/tts/.venv/bin/python" ]]; then
        if command -v uv >/dev/null 2>&1; then
            (cd "$SCRIPT_DIR/tts" && uv venv --python 3.12 .venv || uv venv .venv)
        else
            python3 -m venv "$SCRIPT_DIR/tts/.venv"
        fi
    fi
    if command -v uv >/dev/null 2>&1; then
        (cd "$SCRIPT_DIR/tts" && uv pip install --python .venv/bin/python kokoro-onnx)
    else
        "$SCRIPT_DIR/tts/.venv/bin/pip" install --upgrade pip kokoro-onnx
    fi
    if [[ ! -f "$SCRIPT_DIR/tts/models/kokoro-v1.0.int8.onnx" ]]; then
        curl -fL -C - -o "$SCRIPT_DIR/tts/models/kokoro-v1.0.int8.onnx" \
            "https://github.com/thewh1teagle/kokoro-onnx/releases/download/model-files-v1.0/kokoro-v1.0.int8.onnx"
    fi
    if [[ ! -f "$SCRIPT_DIR/tts/models/voices-v1.0.bin" ]]; then
        curl -fL -C - -o "$SCRIPT_DIR/tts/models/voices-v1.0.bin" \
            "https://github.com/thewh1teagle/kokoro-onnx/releases/download/model-files-v1.0/voices-v1.0.bin"
    fi
    echo "Kokoro-82M neural TTS ready!"
fi

# 6. Optional Desktop Launcher
if [[ "$SETUP_DESKTOP" == "ask" ]]; then
    echo
    read -rp "Create a Linux desktop launcher (~/.local/share/applications/albion-linux.desktop)? [y/N]: " dans
    if [[ "$dans" =~ ^[Yy]$ ]]; then
        SETUP_DESKTOP="yes"
    else
        SETUP_DESKTOP="no"
    fi
fi

if [[ "$SETUP_DESKTOP" == "yes" ]]; then
    mkdir -p "$HOME/.local/share/applications"

    # Use the full-colour 256x256 icon from the user's own game copy (GOG ships one)
    ICON_NAME="applications-games"
    ICON_DIR="$HOME/.local/share/icons/hicolor/256x256/apps"
    for ico in "$ALBION_DIR"/goggame-*.ico "$ALBION_DIR"/../goggame-*.ico; do
        [[ -f "$ico" ]] || continue
        mkdir -p "$ICON_DIR"
        if python3 "$SCRIPT_DIR/tools/extract_icon.py" "$ico" "$ICON_DIR/albion-linux.png"; then
            ICON_NAME="albion-linux"
            break
        fi
    done

    cat > "$HOME/.local/share/applications/albion-linux.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Albion (Native Linux)
Comment=Blue Byte's Albion (1995) - Native Linux Port with Widescreen, CRT, 3D FPS & Neural TTS
Exec=$SCRIPT_DIR/build/albion-linux --fullscreen
Path=$ALBION_DIR
Icon=$ICON_NAME
Terminal=false
Categories=Game;RolePlaying;
StartupWMClass=albion-linux
EOF
    echo "Created desktop launcher: $HOME/.local/share/applications/albion-linux.desktop"
fi

echo
echo "============================================================"
echo "  Done! Launch Albion with:"
echo "    $SCRIPT_DIR/build/albion-linux --fullscreen"
echo "============================================================"
