"""The games on the card: finding their images, putting discs together, playlists."""
import contextlib
import os
import pathlib

from . import images, known, names
from .files import replace

HOME = 'MMCE-LAUNCHER'
LEFT_OUT = {HOME.lower(), 'memorycards', 'system volume information', '$recycle.bin', 'lost.dir'}
PATH_MAX = 239                          # what the patcher takes

reading = [0, 0]                        # images read, of how many: the page shows it while the card is read


def walk(root, suffixes):
    """Files below root with these suffixes.

    Hidden files and the folders in LEFT_OUT, which the launcher leaves out too, are skipped.
    """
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


def games(root):
    """One entry for a game: its discs, its playlist."""
    # Walked once: a card in the memory card device answers slowly.
    files = list(walk(root, ('.mmcd', '.m3u')))
    discs = [p for p in files if p.suffix.lower() == '.mmcd']
    playlists = {str(p).lower() for p in files if p.suffix.lower() == '.m3u'}
    out = [game_entry(root, game, playlists) for game in group_discs(read_all(root, discs))]
    return sorted(out, key=lambda g: (g['title'].lower(), g['where'].lower()))


def read_all(root, paths):
    """What there is to know about each of these images; keeps `reading` and the memory up to date."""
    found = []
    try:
        for p in paths:
            reading[:] = len(found), len(paths)
            with contextlib.suppress(FileNotFoundError):    # deleted since walk() saw it
                found.append(images.image(p))
    finally:
        reading[:] = 0, 0
    images.keep_memory(root, {str(p) for p in paths})
    return found


def group_discs(found):
    """Lists of the discs of one game, in disc order: numbered discs of one name in one folder."""
    groups = {}
    for i in found:
        key = i['game'].lower() if i['disc'] else i['file']
        groups.setdefault((i['folder'], key), []).append(i)
    for discs in groups.values():
        discs.sort(key=lambda d: d['disc'])
    return list(groups.values())


def game_entry(root, discs, playlists):
    """What the page shows of a game. old: a disc lacks its list of programs; builds: of the patcher that has prepared
    each disc, 0 for none."""
    first = discs[0]
    listed = pathlib.Path(first['folder']) / (first['game'] + '.m3u')
    return dict(title=first['title'], region=first['region'], id=first['id'],
                serial=names.serial(first['id']), discs=discs, cover=first['cover'],
                bytes=sum(d['bytes'] for d in discs),
                playlist=str(listed).lower() in playlists,
                several=len(discs) > 1,
                builds=[(d['index'] or [0])[0] for d in discs],
                old=any(not d['programs'] and not d['error'] for d in discs),
                error=next((d['error'] for d in discs if d['error']), ''),
                where=os.path.relpath(first['folder'], root).replace('\\', '/'),
                **known.about(first['id']))


def games_folder(there):
    """Where new games go: beside the others (`there` is what games() found), else PS1-Games."""
    count = {}
    for g in there:
        top = g['where'].split('/')[0]
        if top != '.':
            count[top] = count.get(top, 0) + len(g['discs'])
    if not count:
        return 'PS1-Games'
    return max(count, key=count.get)


def write_playlist(folder, game):
    """GAME.m3u with all discs of the game in this folder; None if there is only one."""
    discs = {}
    for p in pathlib.Path(folder).iterdir():
        if p.suffix.lower() != '.mmcd' or p.name.startswith('.'):
            continue
        number = names.disc_number(p.stem)
        if number and names.game_name(p.stem).lower() == game.lower():
            discs[number] = p.name
    if len(discs) < 2:
        return None
    path = pathlib.Path(folder) / (game + '.m3u')
    replace(path, ''.join(discs[n] + '\n' for n in sorted(discs)).encode('utf-8'))
    return path
