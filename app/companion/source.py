"""Finds disc images on the computer that can become .mmcd images."""
import pathlib
import shutil
import sys
import zipfile

from . import known, library, mmce_disc, names

SYNC = b'\0' + b'\xff' * 10 + b'\0'     # how a sector of 2352 bytes begins
IMAGES = ('.cue', '.iso', '.bin', '.img')
UNPACKED_MAX = 2 << 30      # of one archive: a disc has 0.9 GB


def chdman():
    """The program that unpacks CHD images, or None: installed, or beside this app (on Windows nothing
    installs it where programs are found)."""
    program = sys.argv[0]
    if getattr(sys, 'frozen', False):
        program = sys.executable
    here = pathlib.Path(program).resolve().parent
    return shutil.which('chdman') or shutil.which('chdman', path=str(here))


# ---- zip archives ----
def plain_name(info):
    """The file name of an archive member, without its folders."""
    return pathlib.PurePosixPath(info.filename.replace('\\', '/')).name


def archived(z):
    """The files to unpack from an open zip archive with one disc, [] if there is none in it.

    What belongs to the image comes too (SBI, LSD).
    """
    members = [i for i in z.infolist() if not i.is_dir() and not i.filename.startswith('__MACOSX/')]
    inside = [plain_name(i).lower() for i in members]
    if not any(n.endswith(IMAGES) for n in inside):
        return []
    if sum(n.endswith('.cue') for n in inside) > 1:
        raise mmce_disc.DiscError('more than one disc in this archive: unpack it')
    if len(set(inside)) != len(inside) or sum(i.file_size for i in members) > UNPACKED_MAX:
        raise mmce_disc.DiscError('this archive is not that of a disc')
    if any(i.flag_bits & 1 for i in members):
        raise mmce_disc.DiscError('the archive has a password')
    return members


def unpack(path, folder, going_on=lambda: None):
    """The disc image of an archive, unpacked into the empty folder.

    going_on is called every now and then; an exception from it ends the work.
    """
    try:
        with zipfile.ZipFile(path) as z:
            members = archived(z)
            if shutil.disk_usage(folder).free < sum(i.file_size for i in members) + (64 << 20):
                raise ValueError('There is not enough room on this computer to unpack the archive')
            for i in members:
                extract(z, i, folder / plain_name(i), going_on)     # never a folder from the archive
    except (zipfile.BadZipFile, NotImplementedError, EOFError) as e:
        raise mmce_disc.DiscError('the archive cannot be read: %s' % e)
    return only_disc(find(folder))


def extract(z, member, path, going_on):
    """One member into a new file, a piece at a time."""
    with z.open(member) as f, open(path, 'xb') as out:
        while chunk := f.read(1 << 20):
            going_on()
            out.write(chunk)


def only_disc(found):
    """The path of the one good disc in what find() found."""
    good = [f for f in found if not f['error']]
    if len(good) == 1:
        return pathlib.Path(good[0]['path'])
    if good:
        raise mmce_disc.DiscError('more than one disc in this archive: unpack it')
    errors = (f['error'] for f in found if f['error'])
    raise mmce_disc.DiscError(next(errors, 'there is no disc in this archive'))


# ---- images ----
def sheet(path):
    """A CUE sheet for an image that comes without one, or None if it is no disc image."""
    size = path.stat().st_size
    with open(path, 'rb') as f:
        head = f.read(16)
    if size % 2352 == 0 and head[:12] == SYNC and head[15] in (1, 2):
        mode = 'MODE%d/2352' % head[15]
    elif size % 2048 == 0 and size > 17 * 2048:
        with open(path, 'rb') as f:
            f.seek(16 * 2048)                   # the volume descriptor of ISO 9660
            if f.read(6)[1:] != b'CD001':
                return None
        mode = 'MODE1/2048'
    else:
        return None
    text = 'FILE "%s" BINARY\r\n  TRACK 01 %s\r\n    INDEX 01 00:00:00\r\n' % (path.name, mode)
    return text.encode('utf-8')


def look(text, folder):
    """(bytes, game ID or '', audio tracks) of what a CUE sheet describes."""
    listed = mmce_disc.parse_cue(mmce_disc.cue_string(text))
    paths = [folder / name for name, _ in listed]
    for p in paths:
        if not p.is_file():
            raise mmce_disc.DiscError('%s is missing' % p.name)
    track = listed[0][1][0]
    with open(paths[0], 'rb') as f:
        def sector(lba):
            f.seek(lba * track['size'])
            return f.read(track['size'])
        found = None
        if track['type']:                       # an audio track has no file system
            found = mmce_disc.game_id(sector, track['type'], track['size'])
    total = sum(p.stat().st_size for p in paths)
    audio = sum(t['type'] == 0 for _, tracks in listed for t in tracks)
    return total, found or '', audio


# ---- a folder ----
def find(root):
    """One entry for a disc; error: why it cannot be taken."""
    root = pathlib.Path(root)
    paths = list(library.walk(root, IMAGES + ('.chd', '.zip')))
    used = set()                                # files that a CUE sheet names: no discs of their own
    out = [(p, cue_entry(p, used)) for p in paths if p.suffix.lower() == '.cue']
    for p in paths:
        if p.suffix.lower() == '.cue' or str(p).lower() in used:
            continue
        entry = other_entry(p)
        if entry:
            out.append((p, entry))
    for p, entry in out:
        describe(entry, p, root)
    out.sort(key=lambda x: (x[1]['title'].lower(), x[1]['disc'], x[1]['file'].lower()))
    return [entry for _, entry in out]


def new_entry(path, kind, size=0):
    return dict(path=str(path), kind=kind, bytes=size, id='', audio=0, error='')


def cue_entry(path, used):
    """The entry for a CUE sheet; adds the files it names to `used`."""
    entry = new_entry(path, 'cue')
    try:
        text = path.read_bytes()
        listed = mmce_disc.parse_cue(mmce_disc.cue_string(text))
        used |= {str(path.parent / name).lower() for name, _ in listed}
        entry['bytes'], entry['id'], entry['audio'] = look(text, path.parent)
    except (mmce_disc.DiscError, OSError, IndexError) as e:
        entry['error'] = str(e) or 'unreadable'
    return entry


def other_entry(path):
    """The entry for a file that no CUE sheet names; None if it is nothing to show."""
    kind = path.suffix.lower()
    entry = new_entry(path, kind[1:], path.stat().st_size)
    if kind == '.chd':
        if not chdman():
            entry['error'] = ('CHD images need the program chdman (part of MAME): install it, '
                              'or put it into the folder of this app')
        return entry
    if kind == '.zip':
        return zip_entry(path, entry)
    return image_entry(path, entry)


def zip_entry(path, entry):
    """Its game ID is inside the compressed data: not read here, a folder may hold thousands."""
    try:
        with zipfile.ZipFile(path) as z:
            members = archived(z)
    except (zipfile.BadZipFile, NotImplementedError, EOFError, OSError):
        return None
    except mmce_disc.DiscError as e:            # a disc, but one that cannot be taken: shown with the reason
        entry['error'] = str(e)
        return entry
    if not members:
        return None
    entry['bytes'] = sum(i.file_size for i in members)
    return entry


def image_entry(path, entry):
    """An ISO, BIN or IMG file; None if it is no disc image."""
    try:
        text = sheet(path)
        if not text:
            return None
        entry['bytes'], entry['id'], entry['audio'] = look(text, path.parent)
    except (mmce_disc.DiscError, OSError) as e:
        entry['error'] = str(e)
    return entry


def describe(entry, path, root):
    """Adds what the name and the game ID tell."""
    stem = path.stem
    entry.update(file=path.name, title=names.title(stem), region=names.region(stem),
                 disc=names.disc_number(stem), game=names.game_name(stem),
                 where=str(path.parent.relative_to(root)).replace('\\', '/'),
                 **known.about(entry['id']))
    if not entry['id'] and not entry['error'] and entry['kind'] not in ('chd', 'zip'):
        entry['error'] = 'not a PlayStation disc'
