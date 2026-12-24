"""Generate res/femu.ico from the pixel-art grids below.

The icon is drawn as text so it can be tweaked without an image editor:
edit the grids / PALETTE, then run `python res/make_icon.py` from the repo
root and commit the regenerated femu.ico. Only the Python standard library is
used.

There are two drawings, because a 16px icon has no room for lettering:
  - SMALL_ART (16x16): a plain controller, used for the 16px size (title bar,
    small Explorer views).
  - LARGE_ART (32x32): the same controller with "FEMU" printed in red where a
    real NES pad says "Nintendo", used for 32px and up.
Each size is a nearest-neighbour upscale of its grid, so it stays crisp pixel
art. Sizes below 128px are stored as classic 32-bit DIBs and larger ones as
PNG, which is the layout every Windows version and resource compiler accepts.
"""

import struct
import zlib
from pathlib import Path

# NES-style controller: grey shell, black faceplate, D-pad on the left,
# Select/Start strip in the middle, red B/A buttons on the right.
# "." is transparent; other letters are PALETTE keys.
SMALL_ART = [
    "................",
    "................",
    "................",
    "................",
    ".KKKKKKKKKKKKKK.",
    "KGGGGGGGGGGGGGGK",
    "KGBBDBBBBBBBBBGK",
    "KGBDDDBGGBRBRBGK",
    "KGBBDBBGGBRBRBGK",
    "KGBBBBBBBBBBBBGK",
    "KGGGGGGGGGGGGGGK",
    ".KKKKKKKKKKKKKK.",
    "................",
    "................",
    "................",
    "................",
]

# "FEMU" uses a 3x5 pixel font (the M is 5 wide) on the faceplate's top right.
LARGE_ART = [
    "................................",
    "................................",
    "................................",
    "................................",
    "................................",
    "................................",
    "................................",
    "................................",
    ".KKKKKKKKKKKKKKKKKKKKKKKKKKKKKK.",
    "KGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGK",
    "KGBBBBBBBBBBBBBBBBBBBBBBBBBBBBGK",
    "KGBBBBBBBBBBRRRBRRRBRBBBRBRBRBGK",
    "KGBBBBBBBBBBRBBBRBBBRRBRRBRBRBGK",
    "KGBBBDDDBBBBRRBBRRBBRBRBRBRBRBGK",
    "KGBBBDDDBBBBRBBBRBBBRBBBRBRBRBGK",
    "KGBDDDDDDDBBRBBBRRRBRBBBRBRRRBGK",
    "KGBDDDDDDDBBBBBBBBBBBBBBBBBBBBGK",
    "KGBDDDDDDDBBBBBBBBGGGGGBGGGGGBGK",
    "KGBBBDDDBBBGGGGGGBGRRRGBGRRRGBGK",
    "KGBBBDDDBBBGBGGBGBGRRRGBGRRRGBGK",
    "KGBBBBBBBBBGGGGGGBGRRRGBGRRRGBGK",
    "KGBBBBBBBBBBBBBBBBGGGGGBGGGGGBGK",
    "KGBBBBBBBBBBBBBBBBBBBBBBBBBBBBGK",
    "KGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGK",
    ".KKKKKKKKKKKKKKKKKKKKKKKKKKKKKK.",
    "................................",
    "................................",
    "................................",
    "................................",
    "................................",
    "................................",
    "................................",
]

PALETTE = {  # RGBA
    ".": (0, 0, 0, 0),
    "K": (20, 20, 20, 255),     # outline
    "G": (190, 190, 190, 255),  # grey shell, Select/Start strip, button frames
    "B": (35, 35, 35, 255),     # black faceplate
    "D": (85, 85, 85, 255),     # D-pad
    "R": (210, 35, 30, 255),    # "FEMU" lettering and B/A buttons
}

SIZES = [16, 32, 48, 64, 256]


def art_for(size):
    return SMALL_ART if size < len(LARGE_ART) else LARGE_ART


def render(size):
    """Return rows (top to bottom) of RGBA tuples at size x size.

    Nearest-neighbour sampling: exact for whole-number scales (16 -> 32,
    32 -> 64/256). At 48px the 32px art is scaled 1.5x, so alternate rows and
    columns are doubled; that keeps edges sharp, unlike a smooth resample,
    which would blur the lettering.
    """
    art = art_for(size)
    n = len(art)
    return [
        [PALETTE[art[y * n // size][x * n // size]] for x in range(size)]
        for y in range(size)
    ]


def encode_dib(pixels):
    """32-bit BGRA DIB as stored inside .ico files (bottom-up, plus AND mask)."""
    size = len(pixels)
    # biHeight is doubled: an ICO DIB is the colour image stacked on its mask.
    header = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    color = b"".join(
        bytes((b, g, r, a)) for row in reversed(pixels) for (r, g, b, a) in row
    )
    # The 1bpp AND mask is ignored when alpha is present, but must exist.
    # Each row is padded to a 4-byte boundary.
    mask_row_bytes = ((size + 31) // 32) * 4
    mask = bytes(mask_row_bytes * size)
    return header + color + mask


def encode_png(pixels):
    size = len(pixels)

    def chunk(tag, data):
        body = tag + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))

    raw = b"".join(
        b"\x00" + b"".join(bytes(p) for p in row) for row in pixels  # filter: none
    )
    ihdr = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)  # 8-bit RGBA
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(raw, 9))
        + chunk(b"IEND", b"")
    )


def check_art(name, art):
    """Fail early with a clear message if a grid is mistyped."""
    n = len(art)
    for i, row in enumerate(art):
        if len(row) != n:
            raise ValueError(f"{name} row {i} is {len(row)} wide; the grid must be {n}x{n}")
        unknown = set(row) - PALETTE.keys()
        if unknown:
            raise ValueError(f"{name} row {i} uses colours not in PALETTE: {sorted(unknown)}")


def build_ico():
    check_art("SMALL_ART", SMALL_ART)
    check_art("LARGE_ART", LARGE_ART)
    images = []
    for size in SIZES:
        pixels = render(size)
        images.append((size, encode_png(pixels) if size >= 128 else encode_dib(pixels)))

    header = struct.pack("<HHH", 0, 1, len(images))  # reserved, type=icon, count
    offset = len(header) + 16 * len(images)
    entries, blobs = b"", b""
    for size, data in images:
        dim = 0 if size >= 256 else size  # 0 means 256 in the directory entry
        entries += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(data), offset)
        blobs += data
        offset += len(data)
    return header + entries + blobs


if __name__ == "__main__":
    out = Path(__file__).with_name("femu.ico")
    out.write_bytes(build_ico())
    print(f"wrote {out}")
