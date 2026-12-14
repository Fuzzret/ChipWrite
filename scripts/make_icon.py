"""Writes assets/chipwrite.ico and a 256 px PNG preview. Standard library only."""
import pathlib
import struct
import zlib

BACK, NOTE, WAVE = (27, 30, 43), (230, 200, 90), (90, 220, 170)

# Rectangles (x0, y0, x1, y1) on a 16 x 16 grid, so 16, 32, 48... px stay sharp.
SHAPES = [
    (NOTE, [(6, 2, 13, 4),                # beam
            (6, 4, 7, 9), (12, 4, 13, 8),  # stems
            (4, 7, 7, 10), (10, 6, 13, 9)]),  # heads
    (WAVE, [(2, 13, 5, 14), (4, 11, 5, 14), (4, 11, 9, 12), (8, 11, 9, 14),
            (8, 13, 12, 14), (11, 11, 12, 14), (11, 11, 14, 12)]),
]


def colour_at(x, y):
    """Colour and coverage at a point of the 16 x 16 grid."""
    radius = 3.0
    dx = max(radius - x, x - (16 - radius), 0)
    dy = max(radius - y, y - (16 - radius), 0)
    if dx * dx + dy * dy > radius * radius:
        return None
    for colour, rects in SHAPES:
        if any(x0 <= x < x1 and y0 <= y < y1 for x0, y0, x1, y1 in rects):
            return colour
    return BACK


def render(size, samples=4):
    """Rows of (r, g, b, a), top first."""
    rows = []
    for py in range(size):
        row = []
        for px in range(size):
            total, hits = [0, 0, 0], 0
            for sy in range(samples):
                for sx in range(samples):
                    colour = colour_at((px + (sx + .5) / samples) * 16 / size, (py + (sy + .5) / samples) * 16 / size)
                    if colour:
                        hits += 1
                        total = [t + c for t, c in zip(total, colour)]
            rgb = [round(t / hits) for t in total] if hits else [0, 0, 0]
            row.append((*rgb, round(255 * hits / samples ** 2)))
        rows.append(row)
    return rows


def png(rows):
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    size = len(rows)
    raw = b''.join(b'\0' + bytes(v for pixel in row for v in pixel) for row in rows)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', size, size, 8, 6, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def bitmap(rows):
    """The uncompressed icon image Windows XP understands: BGRA bottom-up, then a 1-bit mask."""
    size = len(rows)
    header = struct.pack('<IiiHHIIiiII', 40, size, size * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    pixels = b''.join(bytes((b, g, r, a)) for row in reversed(rows) for r, g, b, a in row)
    stride = (size + 31) // 32 * 4
    mask = bytearray(stride * size)
    for y, row in enumerate(reversed(rows)):
        for x, pixel in enumerate(row):
            if pixel[3] == 0:
                mask[y * stride + x // 8] |= 0x80 >> (x % 8)
    return header + pixels + bytes(mask)


def main():
    folder = pathlib.Path(__file__).resolve().parent.parent / 'assets'
    folder.mkdir(exist_ok=True)
    sizes = [16, 24, 32, 48, 64, 128, 256]
    # Only the 256 px image is a PNG; XP skips it and uses the bitmaps.
    images = [png(render(s)) if s == 256 else bitmap(render(s)) for s in sizes]
    offset = 6 + 16 * len(sizes)
    directory = struct.pack('<HHH', 0, 1, len(sizes))
    for size, image in zip(sizes, images):
        directory += struct.pack('<BBBBHHII', size % 256, size % 256, 0, 0, 1, 32, len(image), offset)
        offset += len(image)
    (folder / 'chipwrite.ico').write_bytes(directory + b''.join(images))
    (folder / 'chipwrite.png').write_bytes(images[-1])


if __name__ == '__main__':
    main()
