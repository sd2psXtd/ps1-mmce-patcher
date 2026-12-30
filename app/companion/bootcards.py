"""Boot cards: memory card images that start BOOT.EXE from the SD card (project ps1-mmce-boot).

There is one image for each BIOS of the console. The memory card device keeps boot cards in one folder, as
channels: BootCard-1.mcd, BootCard-2.mcd ..., with their names in BootCard.ini. Channels that are there
already are somebody's: a new one gets the next free number.
"""
import io
import pathlib
import re
import zipfile

from . import resource
from .files import put_in_place, replace

FOLDER = 'MemoryCards/PS1/BOOT'
NAMES, SETTINGS = 'ChannelName', 'Settings'     # the sections of BootCard.ini
CHANNELS_MAX = 255                              # what the firmware takes


def package():
    """The images that come with this app: {console: image}, in the order of the package; {} without."""
    data = resource('boot-cards.zip', 'build')
    if not data:
        return {}
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        names = read_names(z.read('BootCard.ini').decode('utf-8'))
        return {name: z.read('BootCard-%d.mcd' % channel) for channel, name in names.items()}


def read_names(text):
    """{channel: name} from the text of a BootCard.ini."""
    names, section = {}, ''
    for line in text.splitlines():
        line = line.strip()
        if line.startswith('['):
            section = line.strip('[]')
        elif section == NAMES and '=' in line:
            channel, name = line.split('=', 1)
            if channel.strip().isdigit():
                names[int(channel)] = name.strip()
    return names


def with_value(text, section, name, value):
    """The text of an .ini file with one value set; everything else stays as it is."""
    lines = text.splitlines()
    head = '[%s]' % section
    if head not in [line.strip() for line in lines]:
        lines += ([''] if lines else []) + [head]
    at = [line.strip() for line in lines].index(head) + 1
    end = next((i for i in range(at, len(lines)) if lines[i].strip().startswith('[')), len(lines))
    for i in range(at, end):
        if lines[i].split('=')[0].strip() == name:
            lines[i] = '%s=%s' % (name, value)
            break
    else:
        while end > at and not lines[end - 1].strip():      # before the empty lines at its end
            end -= 1
        lines.insert(end, '%s=%s' % (name, value))
    return '\n'.join(lines) + '\n'


def channels(root):
    """{channel: file} of the boot cards on the card."""
    folder = pathlib.Path(root) / FOLDER
    there = {}
    if folder.is_dir():
        for p in folder.iterdir():
            m = re.fullmatch(r'bootcard(?:-(\d+))?\.mcd', p.name.lower())
            if m:                       # without a number: how older firmware named channel 1
                there[int(m.group(1) or 1)] = p
    return there


def ini_text(root):
    ini = pathlib.Path(root) / FOLDER / 'BootCard.ini'
    return ini.read_text('utf-8', 'replace') if ini.is_file() else ''


def installed(root):
    """[dict(channel, name)] of the boot cards on the card that have a name."""
    there, names = channels(root), read_names(ini_text(root))
    return [dict(channel=c, name=names[c]) for c in sorted(there) if c in names]


def install(root, consoles):
    """Puts the boot cards for these consoles on the card; returns {console: channel}.

    A console's boot card that is there, but another build, is kept as BootCard-N-OLD.mcd.
    """
    images = package()
    if not images:
        raise ValueError('This copy of the app comes without boot cards')
    unknown = [c for c in consoles if c not in images]
    if unknown or not consoles:
        raise ValueError('There is no boot card for %s' % (', '.join(unknown) or 'no console'))
    folder = pathlib.Path(root) / FOLDER
    folder.mkdir(parents=True, exist_ok=True)
    there, text, used = channels(root), ini_text(root), {}
    names = read_names(text)
    for console in consoles:
        channel = next((c for c in sorted(there) if names.get(c) == console), None)
        if channel is None:
            channel = next(c for c in range(1, len(there) + 2) if c not in there)
            if channel > CHANNELS_MAX:
                raise ValueError('There is no channel left for another boot card')
        path = there.setdefault(channel, folder / ('BootCard-%d.mcd' % channel))
        if path.is_file() and path.read_bytes() != images[console]:
            put_in_place(path, path.with_name(path.stem + '-OLD.mcd'))
        if not path.is_file():
            replace(path, images[console])
        text = with_value(text, NAMES, str(channel), console)
        used[console] = channel
    text = with_value(text, SETTINGS, 'MaxChannels', max(max(there), channels_allowed(text)))
    replace(folder / 'BootCard.ini', text.encode('utf-8'))
    return used


def channels_allowed(text):
    """MaxChannels in the text of a BootCard.ini; the firmware's own number without it."""
    m = re.search(r'^\s*MaxChannels\s*=\s*(\d+)', text, re.M)
    return int(m.group(1)) if m else 8
