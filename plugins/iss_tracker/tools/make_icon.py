"""Draw icon.png, the ISS Tracker's picture in the catalog: 32 x 32 pixel art at 4x (128 x 128).

    python tools/make_icon.py

Colours are the Crab look's. Standard library only.
"""
import pathlib
import struct
import zlib

ART = [
    "................................",
    "...*..........................*.",
    "................................",
    "..........*.....................",
    "...................*............",
    "......*.........................",
    "...........................*....",
    "................................",
    "..PPPP..................PPPP....",
    "..PppP........MM........PppP....",
    "..PPPP........MM........PPPP....",
    "..PppP........MM........PppP....",
    "..PPPP........MM........PPPP....",
    "...TT.........MM.........TT.....",
    "...TTTTTTTTTTTMLTTTTTTTTTTT.....",
    "...TT.........MM.........TT.....",
    "..PPPP........MM........PPPP....",
    "..PppP........MM........PppP....",
    "..PPPP........MM........PPPP....",
    "..PppP........MM........PppP....",
    "..PPPP..................PPPP....",
    "................................",
    "....*.......................*...",
    "................................",
    "................................",
    "...........gggggggggg...........",
    "......ggggggGGGGGGGGGgggggg.....",
    "...gggggGGGGGGGGGGGGGGGGGGGggg..",
    ".ggggGGGGGGGGLLLLGGGGGGGGGGGGgg.",
    "gggGGGGGGGLLLLLLLLLLGGGGGGGGGGgg",
    "ggGGGGGGLLLLLLLLLLLLLLLGGGGGGGGG",
    "gGGGGGLLLLLLLLLLLLLLLLLLLLGGGGGG",
]
COLOURS = {
    ".": (0x10, 0x10, 0x10),  # background
    "*": (0x8A, 0x84, 0x7D),  # stars
    "P": (0xFF, 0x8B, 0x4F),  # solar arrays: the accent
    "p": (0xC9, 0x63, 0x33),  # array cells
    "T": (0xF5, 0xF1, 0xEB),  # truss
    "M": (0xB1, 0xA9, 0xA0),  # modules
    "L": (0xFF, 0xBD, 0x73),  # the light / sunlit land
    "g": (0x39, 0x34, 0x2F),  # the Earth's limb
    "G": (0x5E, 0x58, 0x52),  # sea seen from orbit
}
SCALE = 4


def main():
    size = len(ART) * SCALE
    rows = []
    for line in ART:
        assert len(line) == 32, line
        pixels = b"".join(bytes(COLOURS[c]) * SCALE for c in line)
        rows += [pixels] * SCALE
    raw = b"".join(b"\0" + r for r in rows)
    chunk = lambda kind, body: struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)) +
           chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))
    out = pathlib.Path(__file__).resolve().parents[1] / "icon.png"
    out.write_bytes(png)
    print(f"{out}: {size} x {size}")


if __name__ == "__main__":
    main()
