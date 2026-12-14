#!/usr/bin/env python3
"""
Persistent Kokoro-82M neural TTS worker for Albion Linux Port.
Reads JSON lines on stdin:
    {"id": 1, "voice": "af_heart", "speed": 1.0, "text": "Hello!"}
Writes binary framed 24kHz mono int16 PCM packets on stdout:
    <uint32 id><uint32 sample_count><int16 samples...>
(sample_count == 0 marks end-of-utterance).
"""

import json
import os
import re
import struct
import sys
import numpy as np
from kokoro_onnx import Kokoro

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
MODEL_PATH = os.path.join(SCRIPT_DIR, "models", "kokoro-v1.0.int8.onnx")
VOICES_PATH = os.path.join(SCRIPT_DIR, "models", "voices-v1.0.bin")

SENTENCE_SPLIT_RE = re.compile(r'(?<=[.!?])\s+(?=[A-Z"\'\(])')


def split_sentences(text: str):
    """Split long dialogue into natural chunks so the first sentence starts playing fast."""
    text = text.strip()
    if len(text) <= 140:
        return [text] if text else []
    parts = SENTENCE_SPLIT_RE.split(text)
    chunks = []
    cur = ""
    for p in parts:
        p = p.strip()
        if not p:
            continue
        if cur and len(cur) + 1 + len(p) > 160:
            chunks.append(cur)
            cur = p
        else:
            cur = f"{cur} {p}".strip() if cur else p
    if cur:
        chunks.append(cur)
    return chunks


def main():
    out = sys.stdout.buffer
    try:
        kokoro = Kokoro(MODEL_PATH, VOICES_PATH)
        valid_voices = set(kokoro.get_voices())
    except Exception as e:
        sys.stderr.write(f"[TTS-WORKER] Failed to load Kokoro model: {e}\n")
        sys.stderr.flush()
        return 1

    sys.stderr.write(f"[TTS-WORKER] Kokoro-82M ready ({len(valid_voices)} voices)\n")
    sys.stderr.flush()

    for raw_line in sys.stdin:
        raw_line = raw_line.strip()
        if not raw_line:
            continue
        try:
            req = json.loads(raw_line)
        except Exception:
            continue

        req_id = int(req.get("id", 0))
        voice = str(req.get("voice", "bm_george"))
        speed = float(req.get("speed", 1.0))
        text = str(req.get("text", "")).strip()

        if voice not in valid_voices:
            voice = "bm_george"
        speed = max(0.6, min(1.8, speed))
        lang = "en-gb" if voice.startswith(("bf_", "bm_")) else "en-us"

        chunks = split_sentences(text)
        for chunk in chunks:
            try:
                samples, _sr = kokoro.create(chunk, voice=voice, speed=speed, lang=lang)
                if samples is not None and len(samples) > 0:
                    pcm16 = np.clip(samples * 32767.0, -32768.0, 32767.0).astype("<i2")
                    header = struct.pack("<II", req_id, len(pcm16))
                    out.write(header)
                    out.write(pcm16.tobytes())
                    out.flush()
            except Exception as e:
                sys.stderr.write(f"[TTS-WORKER] synth error: {e}\n")
                sys.stderr.flush()

        # End-of-utterance marker
        try:
            out.write(struct.pack("<II", req_id, 0))
            out.flush()
        except BrokenPipeError:
            break

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
