"""What there is to know about one .mmcd image, and the title and cover in it.

Reading an image is slow on a card inside the memory card device (seconds for each), so what was found is
remembered by path, size and time, and kept in a file for the next start.
"""
import json

from . import cover, known, mmce_disc, names, preparing
from .files import replace

memory = {}             # path -> dict(stamp=[size, time], image=what read_image() found)
memory_file = None
MEMORY_FORMAT = 4       # of the file: another number, and everything is read again


def remember_in(path):
    """Keep the memory in this file, for the next start."""
    global memory_file
    memory_file = path
    try:
        kept = json.loads(path.read_text('utf-8'))
        if kept.pop('format') == MEMORY_FORMAT:
            memory.update(kept)
    except (OSError, ValueError, KeyError, AttributeError):
        pass


def keep_memory(root, there):
    """Forgets the images below root that are not in `there`, and writes the file."""
    below = str(root).rstrip('/\\')           # /Volumes/SD is not the beginning of /Volumes/SD2
    gone = [p for p in memory if p.startswith((below + '/', below + '\\')) and p not in there]
    for p in gone:
        del memory[p]
    if memory_file:
        try:
            replace(memory_file, json.dumps(dict(memory, format=MEMORY_FORMAT)).encode())
        except OSError:
            pass


def image(path):
    """read_image(), from memory if the file has not changed. An image with an error is read again."""
    s = path.stat()
    stamp = [s.st_size, s.st_mtime_ns]
    remembered = memory.get(str(path))
    if remembered and remembered['stamp'] == stamp and not remembered['image']['error']:
        return dict(remembered['image'])
    out = read_image(path)
    memory[str(path)] = dict(stamp=stamp, image=dict(out))
    return out


def read_image(path):
    """What the name and the file of an image tell; error: why the file is no good, or ''."""
    stem = path.stem
    out = dict(path=str(path), file=path.name, title=names.title(stem), region=names.region(stem),
               disc=names.disc_number(stem), game=names.game_name(stem), folder=str(path.parent),
               bytes=path.stat().st_size, id='', name='', cover=False, programs=False, audio=0, index=None, error='')
    try:
        with open(path, 'rb') as f:
            read_contents(f, out)
    except (mmce_disc.DiscError, OSError) as e:
        out['error'] = str(e)
    return out


def read_contents(f, out):
    """Fills `out` from the open image; what was found before an error stays in it."""
    header = mmce_disc.read_header(f)
    directory = mmce_disc.read_directory(f)[2]
    if any(at + size > out['bytes'] for _, at, size, _ in directory):
        raise mmce_disc.DiscError('The end of the file is missing: copy it again')
    blobs = {t for t, *_ in directory}
    out['audio'] = sum(t['type'] == 0 for t in header['tracks'])
    out['programs'] = b'PEXE' in blobs
    out['index'] = preparing.index_of(f, directory)
    for key, tag in (('id', b'GMID'), ('name', b'NAME')):
        out[key] = (mmce_disc.get_blob(f, tag) or b'').decode('utf-8', 'replace')
    require_later_programs(out, blobs)
    out['cover'] = b'XCOV' in blobs


def require_later_programs(out, blobs):
    """Some games need more than PEXE: without it the image counts as one without programs (see known.py)."""
    serial = names.serial(out['id']).replace('-', '')
    if serial in known.BPE_DISCS.split():
        out['programs'] = out['programs'] and b'UEXE' in blobs
    if serial in known.EXEC_DISCS.split():
        out['programs'] = out['programs'] and bool(blobs & {b'EEXE', b'UEXE', b'REXE'})


def put_title(path, text):
    """The title the launcher shows (blob NAME)."""
    text = ' '.join(text.split())
    if not text or len(text.encode('utf-8')) > 120:
        raise ValueError('a title has 1 to 120 bytes')
    with preparing.writing, open(path, 'r+b') as f:
        mmce_disc.read_header(f)
        mmce_disc.put_blob(f, 'NAME', text.encode('utf-8'))


def put_cover(paths, blob):
    """The same cover (see cover.py) into all these images."""
    if not cover.size(blob):
        raise ValueError('not a cover')
    for path in paths:
        with preparing.writing, open(path, 'r+b') as f:
            mmce_disc.read_header(f)
            mmce_disc.put_blob(f, 'XCOV', blob)


def get_cover(path):
    """The cover in an image, None if it has none."""
    with open(path, 'rb') as f:
        mmce_disc.read_header(f)
        return mmce_disc.get_blob(f, 'XCOV')
