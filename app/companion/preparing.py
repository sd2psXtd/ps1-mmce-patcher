"""Preparing a game on this computer: the page runs the patcher itself (page/prepare/), this gives it the image and writes
the result into it.

Without that the console does the same at the game's first start, which then takes some seconds, or a minute with many
programs. The result fits one kind of console and one build of the launcher; the console notices if it does not, and does
it again. So a wrong guess in here costs nothing but time.
"""
import json
import pathlib
import struct
import threading

from . import launcher, mmce_disc, resource

# What the launcher writes about its console (menu/src/console.c): magic, version, flags, two facts about the kernel.
CONSOLE_FILE = 'MMCE-LAUNCHER/CONSOLE.DAT'
CONSOLE = struct.Struct('<4s4I')
MAGIC, VERSION = b'MCON', 1
EUROPEAN, KERNEL_KNOWN, SOUND_MAP = 1, 2, 4

# The head of the patcher's index in an image (blob PV2I; launcher/pack.c, struct pv2_pack_index and index_key).
INDEX = struct.Struct('<4sII')
INDEX_MAGIC = b'PVAI'
WITH_SOUND_MAP, WITH_MUSIC, LINES_50, LINES_60 = 64, 128, 1 << 16, 2 << 16

# Lines a second of a picture of the console's own region, and of the other one, that some consoles draw at
# another speed (launcher/main.c, sector_lines): 50 Hz << 16 | 60 Hz, in 1/16 for a sector of sound.
LINES = 13334 << 16 | 13427
LINES_OTHER = {0: LINES, LINES_50: 13453 << 16 | 13427, LINES_60: 13334 << 16 | 13303}

BLOBS = ('PV2F', 'PV2P', 'PV2I')        # what the patcher writes; the index last, it says that the others are whole
writing = threading.Lock()              # one image at a time is changed


def patcher():
    """dict(build, traps ...) of the patcher that comes with this app (launcher/build.py), None without it."""
    about = resource('loader-pc.json', 'launcher/build')
    return json.loads(about) if about else None


def index_of(f, blobs):
    """[build, console] from the patcher's index in an open image, None if it has none. blobs: its directory."""
    for tag, at, size, _ in blobs:
        if tag == b'PV2I' and size >= INDEX.size:
            f.seek(at)
            magic, build, console = INDEX.unpack(f.read(INDEX.size))
            if magic == INDEX_MAGIC:
                return [build, console]
    return None


def console(root, images=()):
    """What differs from console to console, for page/prepare/console.js; None if the launcher has not run on one with
    this card. images: those on the card; what a console has written into them tells the rest."""
    try:
        data = (pathlib.Path(root) / CONSOLE_FILE).read_bytes()
        magic, version, flags, card_state, counter_flag = CONSOLE.unpack_from(data)
    except (OSError, struct.error):
        return None
    if magic != MAGIC or version != VERSION:
        return None
    seen = [i['index'][1] for i in images if i.get('index')]
    other = next((c & (LINES_50 | LINES_60) for c in seen if c & (LINES_50 | LINES_60)), 0)
    silent = any(c & WITH_SOUND_MAP and not c & WITH_MUSIC for c in seen)       # the card's firmware is an older one
    return dict(european=bool(flags & EUROPEAN), kernelKnown=int(bool(flags & KERNEL_KNOWN)),
                soundMap=int(bool(flags & SOUND_MAP)), music=int(not silent), cardState=card_state,
                counterFlag=counter_flag, linesUsual=LINES, linesOther=LINES_OTHER.get(other, LINES))


def possible(root, images=()):
    """Can games be prepared for the console of this card? '' or why not."""
    if not patcher():
        return 'This copy of the app comes without the patcher'
    if launcher.state(root)['now'] != 'same':
        return 'The launcher on the card is not the one of this app'
    if not console(root, images):
        return 'Start the launcher once on your console with this card: it notes there what the app has to know'
    return ''


def describe(path):
    """An image for page/prepare/image.js."""
    with open(path, 'rb') as f:
        header = mmce_disc.read_header(f)
        blobs = mmce_disc.read_directory(f)[2]
    return dict(path=str(path), leadout=header['sector_count'], sectorSize=header['sector_size'],
                tracks=[dict(type=t['type'], lba=t['lba1']) for t in header['tracks']],
                subq=[dict(lba=lba, q=list(q)) for lba, q, *_ in header['subq']],
                blobs=[tag.decode('latin-1') for tag, *_ in blobs])


def sectors(path, lba, count):
    """The 2048 bytes of data of each of these sectors; zeros for sound."""
    with open(path, 'rb') as f:
        header = mmce_disc.read_header(f)
        size = header['sector_size']
        f.seek(header['data_offset'] + lba * size)
        raw = f.read(count * size)
    if size == 2048:
        return raw
    out = bytearray()
    for i in range(count):
        kind = next(t['type'] for t in reversed(header['tracks']) if t['lba1'] <= lba + i)
        sector = raw[i * size:(i + 1) * size]
        out += mmce_disc.user_data(sector, size, kind) if kind else bytes(2048)
    return bytes(out)


def blob(path, tag):
    with open(path, 'rb') as f:
        return mmce_disc.get_blob(f, tag) or b''


def save(path, blobs):
    """Writes what the patcher made: {tag: bytes}."""
    unknown = set(blobs) - set(BLOBS)
    if unknown:
        raise ValueError('The patcher does not write %s' % ', '.join(sorted(unknown)))
    with writing, open(path, 'r+b') as f:
        mmce_disc.read_header(f)
        for tag in BLOBS:
            if tag in blobs:
                mmce_disc.put_blob(f, tag, blobs[tag])
