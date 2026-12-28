"""Finds disc images on the computer that can become .mmcd images."""
import pathlib
import shutil
import sys
import zipfile

from . import card, known, mmce_disc, names

SYNC = b'\0' + b'\xff' * 10 + b'\0'
IMAGES = ('.cue', '.iso', '.bin', '.img')
UNPACKED_MAX = 2 << 30      # of one archive: a disc has 0.9 GB


def chdman():
    """The program that unpacks CHD images: installed, or beside this app (on Windows nothing installs it where programs are found)."""
    here = pathlib.Path(sys.executable if getattr(sys, 'frozen', False) else sys.argv[0]).resolve().parent
    return shutil.which('chdman') or shutil.which('chdman', path=str(here))


def archived(z):
    """The files to unpack from an open zip archive with one disc, [] if there is none in it. What belongs to the image comes too (SBI, LSD)."""
    files = [i for i in z.infolist() if not i.is_dir() and not i.filename.startswith('__MACOSX/')]
    names_ = [pathlib.PurePosixPath(i.filename.replace('\\', '/')).name.lower() for i in files]
    if not any(n.endswith(IMAGES) for n in names_):
        return []
    if sum(n.endswith('.cue') for n in names_) > 1:
        raise mmce_disc.DiscError('more than one disc in this archive: unpack it')
    if len(set(names_)) != len(names_) or sum(i.file_size for i in files) > UNPACKED_MAX:
        raise mmce_disc.DiscError('this archive is not that of a disc')
    if any(i.flag_bits & 1 for i in files):
        raise mmce_disc.DiscError('the archive has a password')
    return files


def unpack(path, folder, going_on=lambda: None):
    """The disc image of an archive, unpacked into the empty folder. going_on is called every now and then; an exception from it ends the work."""
    try:
        with zipfile.ZipFile(path) as z:
            files = archived(z)
            if shutil.disk_usage(folder).free < sum(i.file_size for i in files) + (64 << 20):
                raise ValueError('There is not enough room on this computer to unpack the archive')
            for i in files:
                name = pathlib.PurePosixPath(i.filename.replace('\\', '/')).name        # never a folder from the archive
                with z.open(i) as f, open(folder / name, 'xb') as out:
                    while chunk := f.read(1 << 20):
                        going_on()
                        out.write(chunk)
    except (zipfile.BadZipFile, NotImplementedError, EOFError) as e:
        raise mmce_disc.DiscError('the archive cannot be read: %s' % e)
    found = find(folder)
    good = [f for f in found if not f['error']]
    if len(good) != 1:
        raise mmce_disc.DiscError(next((f['error'] for f in found if f['error']), 'there is no disc in this archive') if not good else 'more than one disc in this archive: unpack it')
    return pathlib.Path(good[0]['path'])


def sheet(path):
    """A CUE sheet for an image that comes without one, or None if it is no disc image."""
    size = path.stat().st_size
    with open(path, 'rb') as f:
        head = f.read(16)
    if size % 2352 == 0 and head[:12] == SYNC and head[15] in (1, 2):
        mode = 'MODE%d/2352' % head[15]
    elif size % 2048 == 0 and size > 17 * 2048:
        with open(path, 'rb') as f:
            f.seek(16 * 2048)
            if f.read(6)[1:] != b'CD001':
                return None
        mode = 'MODE1/2048'
    else:
        return None
    return ('FILE "%s" BINARY\r\n  TRACK 01 %s\r\n    INDEX 01 00:00:00\r\n' % (path.name, mode)).encode('utf-8')


def look(text, folder):
    """(bytes, game ID or '', audio tracks) of what a CUE sheet describes."""
    files = mmce_disc.parse_cue(mmce_disc.cue_string(text))
    paths = [folder / name for name, _ in files]
    for p in paths:
        if not p.is_file():
            raise mmce_disc.DiscError('%s is missing' % p.name)
    track = files[0][1][0]
    with open(paths[0], 'rb') as f:
        def sector(lba):
            f.seek(lba * track['size'])
            return f.read(track['size'])
        found = mmce_disc.game_id(sector, track['type'], track['size']) if track['type'] else None
    return sum(p.stat().st_size for p in paths), found or '', sum(t['type'] == 0 for _, tracks in files for t in tracks)


def find(root):
    """One entry for a disc; error: why it cannot be taken."""
    root = pathlib.Path(root)
    images, used, out = list(card.walk(root, IMAGES + ('.chd', '.zip'))), set(), []
    for p in [p for p in images if p.suffix.lower() == '.cue']:
        entry = dict(path=str(p), kind='cue', bytes=0, id='', audio=0, error='')
        try:
            text = p.read_bytes()
            used |= {str(p.parent / name).lower() for name, _ in mmce_disc.parse_cue(mmce_disc.cue_string(text))}
            entry['bytes'], entry['id'], entry['audio'] = look(text, p.parent)
        except (mmce_disc.DiscError, OSError, IndexError) as e:
            entry['error'] = str(e) or 'unreadable'
        out.append((p, entry))
    for p in images:
        kind = p.suffix.lower()
        if kind == '.cue' or str(p).lower() in used:
            continue
        entry = dict(path=str(p), kind=kind[1:], bytes=p.stat().st_size, id='', audio=0, error='')
        if kind == '.chd':
            if not chdman():
                entry['error'] = 'CHD images need the program chdman (part of MAME): install it, or put it into the folder of this app'
        elif kind == '.zip':                    # its game ID is inside the compressed data: not read here, a folder may hold thousands
            try:
                with zipfile.ZipFile(p) as z:
                    files = archived(z)
            except (zipfile.BadZipFile, NotImplementedError, EOFError, OSError):
                continue
            except mmce_disc.DiscError as e:
                files, entry['error'] = [True], str(e)
            if not files:
                continue
            if not entry['error']:
                entry['bytes'] = sum(i.file_size for i in files)
        else:
            try:
                text = sheet(p)
                if not text:
                    continue
                entry['bytes'], entry['id'], entry['audio'] = look(text, p.parent)
            except (mmce_disc.DiscError, OSError) as e:
                entry['error'] = str(e)
        out.append((p, entry))
    for p, entry in out:
        entry.update(file=p.name, title=names.title(p.stem), region=names.region(p.stem), disc=names.disc_number(p.stem), game=names.game_name(p.stem),
                     where=str(p.parent.relative_to(root)).replace('\\', '/'), **known.about(entry['id']))
        if not entry['id'] and not entry['error'] and entry['kind'] not in ('chd', 'zip'):
            entry['error'] = 'not a PlayStation disc'
    return [e for _, e in sorted(out, key=lambda x: (x[1]['title'].lower(), x[1]['disc'], x[1]['file'].lower()))]
