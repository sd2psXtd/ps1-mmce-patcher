"""The background pictures on the card: MMCE-LAUNCHER/BACKGROUNDS/NAME.mcv."""
import pathlib

from . import names
from .files import replace

FOLDER = 'MMCE-LAUNCHER/BACKGROUNDS'
NAME_MAX = 43                           # bytes of UTF-8: what the launcher can show


def list_names(root):
    """The names of the pictures on the card, in alphabetical order."""
    try:
        files = (pathlib.Path(root) / FOLDER).iterdir()
        found = (p.stem for p in files if p.suffix.lower() == '.mcv' and not p.name.startswith('.'))
        return sorted(found, key=str.lower)
    except OSError:
        return []


def path_of(root, name):
    """The file of a picture that is on the card. Only listed names: `name` comes from the page."""
    if name not in list_names(root):
        raise ValueError('There is no background %s on the card' % name)
    return pathlib.Path(root) / FOLDER / (name + '.mcv')


def add(root, name, blob):
    """Writes a picture (see cover.background) and returns the name it got."""
    cut = names.clean(name).encode('utf-8')[:NAME_MAX].decode('utf-8', 'ignore')
    name = names.clean(cut) or 'Picture'                # again: the cut may end in a space or a full stop
    folder = pathlib.Path(root) / FOLDER
    folder.mkdir(parents=True, exist_ok=True)
    replace(folder / (name + '.mcv'), blob)
    return name
