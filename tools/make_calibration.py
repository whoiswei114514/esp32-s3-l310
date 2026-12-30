"""Generate an sRGB diagnostic target in the 300 dpi WebUI image aspect ratio."""
import struct
import zlib
from pathlib import Path


def chunk(name, data):
    return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))


def target():
    w, h = 2404, 3265
    pixels = [bytearray(b"\xff" * (w * 3)) for _ in range(h)]

    def box(x, y, width, height, rgb):
        row = bytes(rgb) * width
        for line in pixels[y:y + height]:
            line[3 * x:3 * (x + width)] = row

    colors = [(0, 255, 255), (255, 0, 255), (255, 255, 0), (0, 0, 0)]
    for y in (60, 1500, 3080):
        for i in range(40):
            box(202 + i * 50, y, 50, 6, colors[i % 4])
            box(225 + i * 50, y - 23, 4, 52, colors[i % 4])
        for i, rgb in enumerate(colors):
            box(202 + i * 500, y + 50, 455, 44, rgb)
    for i in range(16):
        box(202 + i * 125, 300, 125, 95, (17 * i,) * 3)
        for c, color in enumerate(colors[:3]):
            box(202 + i * 125, 460 + 95 * c, 125, 65, [max(17 * i, v) for v in color])
    # Also fit the optional host PNG decoder's 6 MiB RGB limit.
    pixels = [b"".join(row[x:x+3] for x in range(0, 3 * w, 6)) for row in pixels[1::2]]
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w // 2, h // 2, 8, 2, 0, 0, 0))
    png += chunk(b"sRGB", b"\x00")
    png += chunk(b"IDAT", zlib.compress(b"".join(b"\0" + row for row in pixels), 9))
    return png + chunk(b"IEND", b"")


if __name__ == "__main__":
    (Path(__file__).resolve().parents[1] / "docs" / "L310-alignment.png").write_bytes(target())
