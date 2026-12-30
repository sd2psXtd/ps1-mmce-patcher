"""The SD card: which one, the games on it, playlists, the launcher."""
import json
import os
import pathlib
import shutil
import string
import sys
import time

from . import cover, known, mmce_disc, names, resource

HOME = 'MMCE-LAUNCHER'
LEFT_OUT = {HOME.lower(), 'memorycards', 'system volume information', '$recycle.bin', 'lost.dir'}
PATH_MAX = 239                          # what the patcher takes
BACKGROUNDS = 'MMCE-LAUNCHER/BACKGROUNDS'
# What was found in images, by path, size and time: a card inside the memory card device takes seconds for each of them.
memory, memory_file, reading = {}, None, [0, 0]


def remember_in(path):
    """Keep that in this file, for the next start."""
    global memory_file
    memory_file = path
    try:
        known = json.loads(path.read_text('utf-8'))
        if known.pop('format') == 3:
            memory.update(known)
    except (OSError, ValueError, KeyError, AttributeError):
        pass


REMOVABLE, FIXED, NETWORK, RAM_DISK = 2, 3, 4, 6         # what GetDriveTypeW says


def windows_drives(*kinds):
    import ctypes
    kernel = ctypes.windll.kernel32
    kernel.SetErrorMode(1)              # an empty card reader is no reason for a message box
    there = kernel.GetLogicalDrives()
    roots = [letter + ':\\' for k, letter in enumerate(string.ascii_uppercase) if there >> k & 1]
    return [root for root in roots if kernel.GetDriveTypeW(root) in kinds]


def drive_name(root):
    """E:\\ with the card's name, as the Explorer shows it."""
    if sys.platform != 'win32':
        return root
    import ctypes
    label = ctypes.create_unicode_buffer(261)
    ctypes.windll.kernel32.GetVolumeInformationW(root, label, len(label), None, None, None, None, 0)
    return '%s (%s)' % (label.value, root[:2]) if label.value else root


def other_places():
    """For the folder dialog: on Windows, the drives that are no SD card. They are not looked into: a network drive may be away."""
    return [dict(path=root, name=root, likely=False) for root in windows_drives(FIXED, NETWORK, RAM_DISK)] if sys.platform == 'win32' else []


def places():
    """Folders that may be an SD card."""
    found = []
    if sys.platform == 'win32':
        found = [pathlib.Path(root) for root in windows_drives(REMOVABLE)]
    elif sys.platform == 'darwin':
        found = [p for p in pathlib.Path('/Volumes').iterdir() if p.is_dir() and not p.is_symlink()]
    else:
        for base in ('/media', '/run/media', '/mnt'):
            for p in sorted(pathlib.Path(base).glob('*')) if os.path.isdir(base) else ():
                found += [q for q in p.iterdir() if q.is_dir()] if base != '/mnt' and not os.path.ismount(p) and os.access(p, os.R_OK) else [p] if os.path.ismount(p) else []
    out = []
    for p in found:
        if p.name.startswith('.'):
            continue
        try:
            inside = {q.name.lower() for q in p.iterdir()}
        except OSError:
            continue
        out.append(dict(path=str(p), name=p.name or drive_name(str(p)), likely=bool(inside & {HOME.lower(), 'memorycards', 'pv2payld.bin'})))
    return sorted(out, key=lambda p: (not p['likely'], p['name'].lower()))


def walk(root, suffixes):
    """Files below root with these suffixes, folders in the launcher's order of things to leave out."""
    stack = [pathlib.Path(root)]
    while stack:
        here = stack.pop()
        try:
            entries = sorted(os.scandir(here), key=lambda e: e.name.lower())
        except OSError:
            continue
        for e in entries:
            if e.name.startswith('.') or e.name.lower() in LEFT_OUT:
                continue
            if e.is_dir(follow_symlinks=False):
                stack.append(pathlib.Path(e.path))
            elif e.name.lower().endswith(suffixes):
                yield pathlib.Path(e.path)


def image(path):
    """What there is to know about an image."""
    s = path.stat()
    stamp, known = [s.st_size, s.st_mtime_ns], memory.get(str(path))
    if known and known['stamp'] == stamp and not known['image']['error']:
        return dict(known['image'])
    out = read_image(path)
    memory[str(path)] = dict(stamp=stamp, image=dict(out))
    return out


def read_image(path):
    out = dict(path=str(path), file=path.name, title=names.title(path.stem), region=names.region(path.stem), disc=names.disc_number(path.stem),
               game=names.game_name(path.stem), folder=str(path.parent), bytes=path.stat().st_size, id='', name='', cover=False, programs=False, audio=0, error='')
    try:
        with open(path, 'rb') as f:
            header, directory = mmce_disc.read_header(f), mmce_disc.read_directory(f)[2]
            if any(at + size > out['bytes'] for _, at, size, _ in directory):
                raise mmce_disc.DiscError('The end of the file is missing: copy it again')
            blobs = {t for t, *_ in directory}
            out['audio'] = sum(t['type'] == 0 for t in header['tracks'])
            out['programs'] = b'PEXE' in blobs
            for key, tag in (('id', b'GMID'), ('name', b'NAME')):
                out[key] = (mmce_disc.get_blob(f, tag) or b'').decode('utf-8', 'replace')
            serial = names.serial(out['id']).replace('-', '')
            if serial in known.BPE_DISCS.split():
                out['programs'] = out['programs'] and b'UEXE' in blobs
            if serial in known.EXEC_DISCS.split():
                out['programs'] = out['programs'] and bool(blobs & {b'EEXE', b'UEXE', b'REXE'})
            out['cover'] = b'XCOV' in blobs
    except (mmce_disc.DiscError, OSError) as e:
        out['error'] = str(e)
    return out


def keep_memory(root, there):
    for p in [p for p in memory if p.startswith(str(root)) and p not in there]:
        del memory[p]
    if memory_file:
        try:
            replace(memory_file, json.dumps(dict(memory, format=3)).encode())
        except OSError:
            pass


def games(root):
    """One entry for a game: its discs, its playlist."""
    files = list(walk(root, ('.mmcd', '.m3u')))         # once: a card in the memory card device answers slowly
    discs, lists, images = [p for p in files if p.suffix.lower() == '.mmcd'], {str(p).lower() for p in files if p.suffix.lower() == '.m3u'}, []
    for p in discs:
        reading[:] = len(images), len(discs)
        images.append(image(p))
    reading[:] = 0, 0
    keep_memory(root, {str(p) for p in discs})
    found = {}
    for i in images:
        found.setdefault((i['folder'], i['game'].lower() if i['disc'] else i['file']), []).append(i)
    out = []
    for discs in found.values():
        discs.sort(key=lambda d: d['disc'])
        first = discs[0]
        listed = pathlib.Path(first['folder']) / (first['game'] + '.m3u')
        out.append(dict(title=first['title'], region=first['region'], id=first['id'], serial=names.serial(first['id']), discs=discs, cover=first['cover'],
                        bytes=sum(d['bytes'] for d in discs), playlist=str(listed).lower() in lists, several=len(discs) > 1,
                        old=any(not d['programs'] and not d['error'] for d in discs), error=next((d['error'] for d in discs if d['error']), ''),
                        where=os.path.relpath(first['folder'], root).replace('\\', '/'), **known.about(first['id'])))
    return sorted(out, key=lambda g: (g['title'].lower(), g['where'].lower()))


def games_folder(there):
    """Where new games go: beside the others (what games() found), else PS1-Games."""
    count = {}
    for g in there:
        top = g['where'].split('/')[0]
        if top != '.':
            count[top] = count.get(top, 0) + len(g['discs'])
    return max(count, key=count.get) if count else 'PS1-Games'


def write_playlist(folder, game):
    """GAME.m3u with all discs of the game in this folder; None if there is only one."""
    discs = {}
    for p in pathlib.Path(folder).iterdir():
        if p.suffix.lower() == '.mmcd' and not p.name.startswith('.') and names.disc_number(p.stem) and names.game_name(p.stem).lower() == game.lower():
            discs[names.disc_number(p.stem)] = p.name
    if len(discs) < 2:
        return None
    path = pathlib.Path(folder) / (game + '.m3u')
    replace(path, ''.join(discs[n] + '\n' for n in sorted(discs)).encode('utf-8'))
    return path


def replace(path, data):
    """A file that is there whole or not at all."""
    part = path.with_name(path.name + '.part')
    with open(part, 'wb') as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    put_in_place(part, path)


def put_in_place(part, path, patience=5):
    """os.replace. Windows refuses while somebody has one of the files open: a virus scanner a new file, our own page a cover."""
    end = time.monotonic() + patience
    while True:
        try:
            return os.replace(part, path)
        except PermissionError:
            if sys.platform != 'win32' or time.monotonic() > end:
                raise
            time.sleep(0.1)


def put_cover(paths, blob):
    if not cover.size(blob):
        raise ValueError('not a cover')
    for path in paths:
        with open(path, 'r+b') as f:
            mmce_disc.read_header(f)
            mmce_disc.put_blob(f, 'XCOV', blob)


def get_cover(path):
    with open(path, 'rb') as f:
        mmce_disc.read_header(f)
        return mmce_disc.get_blob(f, 'XCOV')


# ---- background pictures ----
def backgrounds(root):
    try:
        return sorted((p.stem for p in (pathlib.Path(root) / BACKGROUNDS).iterdir() if p.suffix.lower() == '.mcv' and not p.name.startswith('.')), key=str.lower)
    except OSError:
        return []


def background_path(root, name):
    if name not in backgrounds(root):
        raise ValueError('There is no background %s on the card' % name)
    return pathlib.Path(root) / BACKGROUNDS / (name + '.mcv')


def put_background(root, name, blob):
    """The name as the launcher can show it: up to 43 bytes."""
    name = names.clean(names.clean(name).encode('utf-8')[:43].decode('utf-8', 'ignore')) or 'Picture'
    folder = pathlib.Path(root) / BACKGROUNDS
    folder.mkdir(parents=True, exist_ok=True)
    replace(folder / (name + '.mcv'), blob)
    return name


def put_title(path, text):
    text = ' '.join(text.split())
    if not text or len(text.encode('utf-8')) > 120:
        raise ValueError('a title has 1 to 120 bytes')
    with open(path, 'r+b') as f:
        mmce_disc.read_header(f)
        mmce_disc.put_blob(f, 'NAME', text.encode('utf-8'))


# ---- the launcher ----
def launcher_program():
    return resource('mmce-launcher.exe', 'build/menu')


def launcher_state(root):
    """here: is the program there to be installed; now: 'none', 'same', 'older' (another build of it), 'other'"""
    ours, there = launcher_program(), pathlib.Path(root) / 'BOOT.EXE'
    if not there.is_file():
        now = 'none'
    else:
        data = there.read_bytes()
        now = 'other' if data[0x4c:0x59] != b'MMCE LAUNCHER' else 'same' if ours and ours == data else 'older'
    return dict(here=bool(ours), now=now)


def install(root):
    """BOOT.EXE; another program of that name is kept as BOOT-OLD.EXE (BOOT-OLD2.EXE ...)."""
    ours, there, kept = launcher_program(), pathlib.Path(root) / 'BOOT.EXE', ''
    if not ours:
        raise ValueError('this copy of the app comes without the launcher')
    if launcher_state(root)['now'] == 'other':
        old = next(p for n in range(1, 100) for p in [there.with_name('BOOT-OLD%s.EXE' % (n if n > 1 else ''))] if not p.exists())
        put_in_place(there, old)
        kept = old.name
    replace(there, ours)
    return kept


def space(root):
    u = shutil.disk_usage(root)
    return dict(free=u.free, total=u.total)
