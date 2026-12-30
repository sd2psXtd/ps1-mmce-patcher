"""The launcher on the card: BOOT.EXE in the top folder."""
import pathlib

from . import resource, versions
from .files import put_in_place, replace

# In the header of the program (menu/tools/mkexe.py): what tells our launcher from another program, and
# its version as text up to a zero byte. Launchers before 0.9.0-beta.4 have no version there.
MARK_AT, MARK = 0x4c, b'MMCE LAUNCHER'
VERSION_AT, HEADER = 0x60, 0x800


def program():
    """The launcher that comes with this app, None if it comes without."""
    return resource('mmce-launcher.exe', 'build/menu')


def version(data):
    """The version in a launcher, '' if it does not tell."""
    text = data[VERSION_AT:HEADER].split(b'\0')[0].decode('ascii', 'replace')
    return text if versions.key(text) else ''


def state(root):
    """dict(here: is the program there to be installed, now: what BOOT.EXE on the card is,
    version: of the one on the card, ours: of the one that comes with this app).

    now: 'none', 'same', 'older', 'newer', 'build' (another build of the same version), 'other' (another
    program).
    """
    ours = program()
    there = pathlib.Path(root) / 'BOOT.EXE'
    data = there.read_bytes() if there.is_file() else None
    return dict(here=bool(ours), now=compare(data, ours), version=version(data or b''), ours=version(ours or b''))


def compare(there, ours):
    """The `now` of state(), for the bytes of the file on the card and of the launcher `ours`."""
    if there is None:
        return 'none'
    if there[MARK_AT:MARK_AT + len(MARK)] != MARK:
        return 'other'
    if ours is None or there == ours:
        return 'same'
    on_card, here = versions.key(version(there)), versions.key(version(ours))
    if on_card == here:
        return 'build'
    return 'older' if on_card < here else 'newer'


def install(root):
    """Writes BOOT.EXE. Another program of that name is kept as BOOT-OLD.EXE (BOOT-OLD2.EXE ...).

    Returns that name, or '' if nothing had to be kept.
    """
    ours = program()
    there = pathlib.Path(root) / 'BOOT.EXE'
    kept = ''
    if not ours:
        raise ValueError('This copy of the app comes without the launcher')
    if state(root)['now'] == 'other':
        old = free_backup_name(there)
        put_in_place(there, old)
        kept = old.name
    replace(there, ours)
    return kept


def free_backup_name(there):
    """The first of BOOT-OLD.EXE, BOOT-OLD2.EXE ... that is not there."""
    for n in ('', *range(2, 100)):
        path = there.with_name('BOOT-OLD%s.EXE' % n)
        if not path.exists():
            return path
    raise ValueError('There are too many BOOT-OLD files on the card: delete some')
