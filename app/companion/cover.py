"""Covers (blob XCOV) and background pictures for the launcher (docs/FILES.md): 8 bits a pixel with a
palette of 15-bit colours."""
import struct
import zlib

# Drawn at 174 x 110: the launcher's pixels are 0.625 as wide as high, so that is a square.
WIDTH, HEIGHT = 176, 112
SCREEN = 512, 240                       # a background: the whole picture, 4:3
HEAD = '<4sHH8x'                        # magic, width, height
DATA_AT = 16 + 256 * 2                  # the pixels come after the head and the palette
BLACK = 0x8000                          # 0 would be a hole


def encode(width, height, rgb):
    """A cover; rgb: 3 bytes a pixel."""
    if width % 4 or not 0 < width <= 256 or not 0 < height <= 200 or len(rgb) != width * height * 3:
        raise ValueError('a cover has up to 256 x 200 pixels, its width is a multiple of four')
    return struct.pack(HEAD, b'MCV1', width, height) + palette_and_pixels(width, height, rgb)


def background(rgb):
    """A background; rgb: 3 bytes a pixel, SCREEN of them.

    The checksum (FNV-1a) shows the launcher what got lost on the way.
    """
    if len(rgb) != SCREEN[0] * SCREEN[1] * 3:
        raise ValueError('a background has %d x %d pixels' % SCREEN)
    data = palette_and_pixels(*SCREEN, rgb)
    total = 0x811c9dc5
    for b in data:
        total = (total ^ b) * 0x01000193 & 0xffffffff
    return struct.pack('<4sHHI4x', b'MCV1', *SCREEN, total) + data


def palette_and_pixels(width, height, rgb):
    """256 colours and one byte a pixel."""
    pixels = reduce_bits(width, height, rgb)
    palette, index = median_cut(pixels, 256)
    return struct.pack('<256H', *palette) + bytes(index[p] for p in pixels)


def reduce_bits(width, height, rgb):
    """To 15-bit colours, 5 bits each; the error goes to the neighbours (Floyd and Steinberg).

    Errors are kept in sixteenths.
    """
    out = []
    below = [0] * ((width + 2) * 3)     # for the next line, with one spare pixel at each side
    for y in range(height):
        line = below
        below = [0] * ((width + 2) * 3)
        right = [0, 0, 0]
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


def channels(colour):
    """(red, green, blue) of a 15-bit colour."""
    return colour & 31, colour >> 5 & 31, colour >> 10


def median_cut(pixels, colours):
    """(palette, {colour: its index}) for these 15-bit pixels.

    The box of colours with the widest spread of many pixels is halved until there are enough boxes;
    each gives one colour of the palette.
    """
    count = {}                          # colour -> pixels of it
    for p in pixels:
        count[p] = count.get(p, 0) + 1
    boxes = [make_box(list(count), count)]
    while len(boxes) < colours:
        boxes.sort(key=lambda b: b[0])
        worth, axis, members = boxes.pop()
        if not worth:                   # every box has one colour only
            boxes.append((worth, axis, members))
            break
        boxes += split_box(members, axis, count)
    palette, index = [], {}
    for k, (_, _, members) in enumerate(boxes):
        palette.append(mean_colour(members, count))
        for p in members:
            index[p] = k
    return palette + [BLACK] * (256 - len(palette)), index


def make_box(members, count):
    """(worth of halving it, the channel to halve it along, its colours)."""
    low = [min(channels(p)[c] for p in members) for c in range(3)]
    high = [max(channels(p)[c] for p in members) for c in range(3)]
    spread = [(high[c] - low[c]) * (3, 4, 2)[c] for c in range(3)]      # green counts most for the eye
    axis = spread.index(max(spread))
    return spread[axis] * sum(count[p] for p in members) ** 0.5, axis, members


def split_box(members, axis, count):
    """Two boxes with about half of the pixels each."""
    members.sort(key=lambda p: channels(p)[axis])
    half = sum(count[p] for p in members) / 2
    seen, cut = 0, 1
    for cut, p in enumerate(members[:-1], 1):
        seen += count[p]
        if seen >= half:
            break
    return [make_box(members[:cut], count), make_box(members[cut:], count)]


def mean_colour(members, count):
    """The mean of the pixels of a box, rounded."""
    n = sum(count[p] for p in members)
    mean = [(sum(channels(p)[c] * count[p] for p in members) * 2 + n) // (2 * n) for c in range(3)]
    return (mean[0] | mean[1] << 5 | mean[2] << 10) or BLACK


def size(blob):
    """(width, height) of a cover or a background, or None if it is none."""
    if not blob or len(blob) < DATA_AT:
        return None
    magic, width, height = struct.unpack_from(HEAD, blob)
    if magic != b'MCV1' or len(blob) != DATA_AT + width * height:
        return None
    return width, height


def png(blob):
    """A cover or background as a PNG with a palette, for the page."""
    width, height = size(blob)
    colours = b''.join(bytes(v * 255 // 31 for v in channels(c & 0x7fff))
                       for c in struct.unpack_from('<256H', blob, 16))
    rows = b''.join(b'\0' + blob[DATA_AT + y * width:DATA_AT + (y + 1) * width]     # 0: no filter
                    for y in range(height))
    header = struct.pack('>IIBBBBB', width, height, 8, 3, 0, 0, 0)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) + chunk(b'PLTE', colours) +
            chunk(b'IDAT', zlib.compress(rows, 6)) + chunk(b'IEND', b''))


def chunk(kind, data):
    """One chunk of a PNG."""
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
