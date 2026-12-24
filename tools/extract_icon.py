#!/usr/bin/env python3
"""Save the 256x256 full-colour picture of a Windows .ico file as a PNG."""
import struct
import sys


def extract(ico):
    """Return the PNG data of the 256x256, 32-bit entry, or None."""
    reserved, kind, count = struct.unpack_from("<HHH", ico)
    if reserved != 0 or kind != 1:
        return None
    for i in range(count):
        width, height, _, _, _, bpp, size, offset = struct.unpack_from(
            "<BBBBHHII", ico, 6 + 16 * i)
        data = ico[offset:offset + size]
        # A size of 0 means 256
        if (width, height, bpp) == (0, 0, 32) and data.startswith(b"\x89PNG\r\n\x1a\n"):
            return data
    return None


def main():
    if len(sys.argv) != 3:
        sys.exit(f"Usage: {sys.argv[0]} INPUT.ico OUTPUT.png")
    with open(sys.argv[1], "rb") as f:
        ico = f.read()
    try:
        png = extract(ico)
    except struct.error:
        png = None
    if png is None:
        sys.exit(f"No 256x256 full-colour picture in {sys.argv[1]}")
    with open(sys.argv[2], "wb") as f:
        f.write(png)


if __name__ == "__main__":
    main()
