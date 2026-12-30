"""The drives and folders of this computer that may be the SD card."""
import os
import pathlib
import string
import sys

from .library import HOME

REMOVABLE, FIXED, NETWORK, RAM_DISK = 2, 3, 4, 6         # what GetDriveTypeW says


def windows_drives(*kinds):
    """The roots (E:\\) of the drives of these kinds."""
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
    if not label.value:
        return root
    return '%s (%s)' % (label.value, root[:2])


def other_places():
    """For the folder dialog: on Windows, the drives that are no SD card.

    They are not looked into: a network drive may be away.
    """
    if sys.platform != 'win32':
        return []
    return [dict(path=root, name=root, likely=False) for root in windows_drives(FIXED, NETWORK, RAM_DISK)]


def mounted_folders():
    """Linux: what is mounted in /media, /run/media and /mnt."""
    found = []
    for base in ('/media', '/run/media', '/mnt'):
        if not os.path.isdir(base):
            continue
        for p in sorted(q for q in pathlib.Path(base).glob('*') if q.is_dir()):
            # In /media and /run/media a folder that is no mount is a user's: the cards are inside it.
            if base != '/mnt' and not os.path.ismount(p) and os.access(p, os.R_OK):
                found += [q for q in p.iterdir() if q.is_dir()]
            elif os.path.ismount(p):
                found.append(p)
    return found


def candidates():
    """The folders where this system puts SD cards."""
    if sys.platform == 'win32':
        return [pathlib.Path(root) for root in windows_drives(REMOVABLE)]
    if sys.platform == 'darwin':
        return [p for p in pathlib.Path('/Volumes').iterdir() if p.is_dir() and not p.is_symlink()]
    return mounted_folders()


def places():
    """Folders that may be an SD card, the likely ones first."""
    signs = {HOME.lower(), 'memorycards', 'pv2payld.bin'}
    out = []
    for p in candidates():
        if p.name.startswith('.'):
            continue
        try:
            inside = {q.name.lower() for q in p.iterdir()}
        except OSError:
            continue
        name = p.name or drive_name(str(p))
        out.append(dict(path=str(p), name=name, likely=bool(inside & signs)))
    return sorted(out, key=lambda p: (not p['likely'], p['name'].lower()))
