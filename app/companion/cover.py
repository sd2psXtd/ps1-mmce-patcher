"""Covers (blob XCOV) and background pictures for the launcher (docs/FILES.md): 8 bits a pixel with a palette of 15-bit colours."""
import struct
import zlib

WIDTH, HEIGHT = 176, 112                # drawn at 174 x 110; the launcher's pixels are 0.625 as wide as high: a square
SCREEN = 512, 240                       # a background: the whole picture, 4:3
HEAD = '<4sHH8x'
BLACK = 0x8000                          # 0 would be a hole


def encode(width, height, rgb):
    """rgb: 3 bytes a pixel."""
    if width % 4 or not 0 < width <= 256 or not 0 < height <= 200 or len(rgb) != width * height * 3:
        raise ValueError('a cover has up to 256 x 200 pixels, its width is a multiple of four')
    pixels = reduce_bits(width, height, rgb)
    palette, index = median_cut(pixels, 256)
    return struct.pack(HEAD, b'MCV1', width, height) + struct.pack('<256H', *palette) + bytes(index[p] for p in pixels)


def background(rgb):
    """rgb: 3 bytes a pixel, SCREEN of them. The checksum (FNV-1a) shows the launcher what got lost on the way."""
    if len(rgb) != SCREEN[0] * SCREEN[1] * 3:
        raise ValueError('a background has %d x %d pixels' % SCREEN)
    pixels = reduce_bits(*SCREEN, rgb)
    palette, index = median_cut(pixels, 256)
    data, total = struct.pack('<256H', *palette) + bytes(index[p] for p in pixels), 0x811c9dc5
    for b in data:
        total = (total ^ b) * 0x01000193 & 0xffffffff
    return struct.pack('<4sHHI4x', b'MCV1', *SCREEN, total) + data


def reduce_bits(width, height, rgb):
    """To 5 bits a colour, the error goes to the neighbours (Floyd and Steinberg)."""
    out, below = [], [0] * ((width + 2) * 3)
    for y in range(height):
        line, below, right = below, [0] * ((width + 2) * 3), [0, 0, 0]
        for x in range(width):
            value = 0
            for c in range(3):
                want = rgb[(y * width + x) * 3 + c] * 16 + line[(x + 1) * 3 + c] + right[c]
                v = max(0, min(31, (want * 31 + 2040) // 4080))
                error = want - v * 4080 // 31
                right[c] = error * 7 // 16
                below[x * 3 + c] += error * 3 // 16
                below[(x + 1) * 3 + c] += error * 5 // 16
                below[(x + 2) * 3 + c] += error // 16
                value |= v << 5 * c
            out.append(value)
    return out


def median_cut(pixels, colours):
    """(palette, {colour: its index}); the box with the widest spread of many pixels is halved until there are enough."""
    count = {}
    for p in pixels:
        count[p] = count.get(p, 0) + 1
    parts = lambda p: (p & 31, p >> 5 & 31, p >> 10)

    def box(members):
        low = [min(parts(p)[c] for p in members) for c in range(3)]
        high = [max(parts(p)[c] for p in members) for c in range(3)]
        spread = [(high[c] - low[c]) * (3, 4, 2)[c] for c in range(3)]
        axis = spread.index(max(spread))
        return spread[axis] * sum(count[p] for p in members) ** 0.5, axis, members
    boxes = [box(list(count))]
    while len(boxes) < colours:
        boxes.sort(key=lambda b: b[0])
        worth, axis, members = boxes.pop()
        if not worth:
            boxes.append((worth, axis, members))
            break
        members.sort(key=lambda p: parts(p)[axis])
        half, seen, cut = sum(count[p] for p in members) / 2, 0, 1
        for cut, p in enumerate(members[:-1], 1):
            seen += count[p]
            if seen >= half:
                break
        boxes += [box(members[:cut]), box(members[cut:])]
    palette, index = [], {}
    for k, (_, _, members) in enumerate(boxes):
        n = sum(count[p] for p in members)
        mean = [(sum(parts(p)[c] * count[p] for p in members) * 2 + n) // (2 * n) for c in range(3)]
        palette.append((mean[0] | mean[1] << 5 | mean[2] << 10) or BLACK)
        for p in members:
            index[p] = k
    return palette + [BLACK] * (256 - len(palette)), index


def size(blob):
    """(width, height) of a cover or a background, or None if it is none."""
    if not blob or len(blob) < 528:
        return None
    magic, width, height = struct.unpack_from(HEAD, blob)
    return (width, height) if magic == b'MCV1' and len(blob) == 528 + width * height else None


def png(blob):
    width, height = size(blob)
    colours = b''.join(bytes(((c & 31) * 255 // 31, (c >> 5 & 31) * 255 // 31, (c >> 10 & 31) * 255 // 31))
                       for c in struct.unpack_from('<256H', blob, 16))
    rows = b''.join(b'\0' + blob[528 + y * width:528 + (y + 1) * width] for y in range(height))
    chunk = lambda kind, data: struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 3, 0, 0, 0)) +
            chunk(b'PLTE', colours) + chunk(b'IDAT', zlib.compress(rows, 6)) + chunk(b'IEND', b''))
