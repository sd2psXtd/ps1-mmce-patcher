"""What the page can ask for: one method of App for each request, and the settings."""
import base64
import json
import os
import pathlib
import re
import secrets
import time
import urllib.error
import urllib.request

from . import VERSION, backgrounds, bootcards, cover, drives, files, images, jobs, launcher, library, names, preparing, source, resource

COVERS = 'https://raw.githubusercontent.com/xlenore/psx-covers/main/covers/default/{serial}.jpg'
SETTINGS = pathlib.Path(os.environ.get('MMCE_COMPANION_SETTINGS')
                        or pathlib.Path.home() / '.mmce-companion.json')

# The names the server lets through: POST requests with JSON, and GET requests that answer with a
# picture or other bytes.
CALLS = ('start', 'folders', 'card', 'sources', 'pack', 'programs', 'jobs', 'cancel', 'clear', 'cover',
         'title', 'playlist', 'install', 'boot_cards', 'covers', 'background', 'background_remove',
         'describe', 'prepared')
DOWNLOADS = ('picture', 'find_cover', 'background_picture', 'sectors', 'blob', 'patcher')
BYTES = 'application/octet-stream'


class App:
    """The state of one run of the app. The arguments of a request method are the JSON object's."""

    def __init__(self):
        self.token = secrets.token_urlsafe(24)      # only our page knows it: see web.Handler.allowed
        self.queue = jobs.Queue()
        self.seen = time.monotonic()                # of the last request: the app ends when none come
        self.settings = dict(card='', source='', covers=COVERS)
        images.remember_in(SETTINGS.with_name(SETTINGS.stem + '-images.json'))
        self.load_settings()

    def load_settings(self):
        """Takes over the known settings from the file; a file that cannot be read changes nothing."""
        try:
            kept = json.loads(SETTINGS.read_text('utf-8'))
            self.settings.update({k: v for k, v in kept.items() if k in self.settings and isinstance(v, str)})
        except (OSError, ValueError, AttributeError):
            pass

    def remember(self, **changes):
        """Writes the settings if one of them changes."""
        if all(self.settings.get(k) == v for k, v in changes.items()):
            return
        self.settings.update(changes)
        try:
            files.replace(SETTINGS, json.dumps(self.settings, indent=1).encode())
        except OSError:
            pass

    # ---- the card and the computer ----
    def start(self):
        """What the page needs first."""
        return dict(version=VERSION, settings=self.settings, places=drives.places(),
                    cover=[cover.WIDTH, cover.HEIGHT], screen=cover.SCREEN, home=str(pathlib.Path.home()),
                    consoles=list(bootcards.package()))

    def folders(self, path=''):
        """For the page's own folder dialog: a browser does not tell a page where a file is."""
        here = pathlib.Path(path or pathlib.Path.home()).expanduser().resolve()
        if not here.is_dir():
            raise ValueError('There is no folder %s' % here)
        up = ''
        if here.parent != here:
            up = str(here.parent)
        return dict(path=str(here), up=up, folders=sorted(folders_in(here), key=str.lower), separator=os.sep,
                    places=drives.places() + drives.other_places())

    def card(self, path):
        """Everything that is on the card."""
        root = card_root(path)
        self.remember(card=str(root))
        games = library.games(root)
        return dict(path=str(root), games=games, folder=library.games_folder(games),
                    backgrounds=backgrounds.list_names(root), launcher=launcher.state(root),
                    boot_cards=bootcards.installed(root), preparing=self.preparing(root, games),
                    **files.space(root))

    def preparing(self, root, games):
        """dict(build: of our patcher, why: games cannot be prepared here, or '', console: page/prepare/console.js)."""
        discs = [d for g in games for d in g['discs']]
        about = preparing.patcher() or {}
        return dict(build=about.get('build', 0), why=preparing.possible(root, discs), console=preparing.console(root, discs))

    def sources(self, path, card_path=''):
        """The disc images in a folder of the computer; there: the card has an image of that name."""
        root = pathlib.Path(path).expanduser().resolve()
        if not root.is_dir():
            raise ValueError('There is no folder %s' % root)
        self.remember(source=str(root))
        found = source.find(root)
        there = set()
        if card_path:
            there = {p.name.lower() for p in library.walk(card_root(card_path), ('.mmcd',))}
        for f in found:
            f['there'] = (names.clean(pathlib.Path(f['file']).stem) + '.mmcd').lower() in there
        return dict(path=str(root), found=found)

    # ---- jobs ----
    def pack(self, card_path, items, folder='PS1-Games', own_folder=True):
        """Queues one job for each disc, if their paths and sizes fit on the card."""
        root = card_root(card_path)
        parts = [names.clean(p) for p in re.split(r'[\\/]+', folder) if p and p != '..']
        base = root.joinpath(*parts)
        new = [image_job(root, base, item, own_folder) for item in items]
        need = sum(j.bytes for j in new)
        free = files.space(root)['free']
        if need > free:
            raise ValueError('This needs %.1f GB, the card has %.1f GB left' % (need / 1e9, free / 1e9))
        self.queue.add(*new)
        return dict(jobs=[j.id for j in new])

    def programs(self, paths):
        """Queues the job that brings older images up to date."""
        title = 'Bringing %d image%s up to date' % (len(paths), 's' * (len(paths) != 1))
        self.queue.add(jobs.Job('programs', title, jobs.refresh_programs(paths)))
        return {}

    def jobs(self):
        """The jobs, and how far reading the card is."""
        return dict(jobs=self.queue.view(), reading=library.reading)

    def cancel(self, id):
        self.queue.cancel(id)
        return {}

    def clear(self):
        """Forgets the jobs that have ended."""
        self.queue.clear()
        return {}

    # ---- changes to the card ----
    def cover(self, paths, width, height, pixels):
        """Puts a picture from the page into these images, as their cover."""
        images.put_cover(paths, cover.encode(width, height, rgb_of_canvas(pixels)))
        return {}

    def background(self, path, name, pixels):
        """Puts a picture from the page on the card, as a background."""
        root = card_root(path)
        name = backgrounds.add(root, name, cover.background(rgb_of_canvas(pixels)))
        return dict(name=name, backgrounds=backgrounds.list_names(root))

    def background_remove(self, path, name):
        root = card_root(path)
        backgrounds.path_of(root, name).unlink()
        return dict(backgrounds=backgrounds.list_names(root))

    def title(self, path, title):
        images.put_title(path, title)
        return {}

    def playlist(self, folder, game):
        made = library.write_playlist(folder, game)
        if not made:
            raise ValueError('There is only one disc of this game in the folder')
        return dict(path=str(made))

    def install(self, path):
        """Installs the launcher; kept: the new name of the program that was BOOT.EXE, or ''."""
        return dict(kept=launcher.install(card_root(path)))

    def boot_cards(self, path, consoles):
        """Installs the boot cards for these consoles, and the launcher if the card has no BOOT.EXE yet.

        channels: {console: channel}.
        """
        root = card_root(path)
        channels = bootcards.install(root, consoles)
        with_launcher = launcher.state(root)['now'] == 'none' and bool(launcher.program())
        if with_launcher:
            launcher.install(root)
        return dict(channels=channels, launcher=with_launcher)

    def covers(self, address):
        """Sets the address that covers come from."""
        if not address.startswith('https://') or '{serial}' not in address:
            raise ValueError('The address begins with https:// and has {serial} in it')
        self.remember(covers=address)
        return {}

    # ---- preparing a game, which the page does ----
    def describe(self, paths):
        """The discs of a game, and what there is to know about the patcher."""
        return dict(discs=[preparing.describe(p) for p in paths], patcher=preparing.patcher())

    def prepared(self, path, blobs):
        """Takes what the patcher wrote for one image: {tag: base64}."""
        preparing.save(path, {tag: base64.b64decode(data) for tag, data in blobs.items()})
        return {}

    def sectors(self, path, lba, count):
        return BYTES, preparing.sectors(path, int(lba), int(count))

    def blob(self, path, tag):
        return BYTES, preparing.blob(path, tag)

    def patcher(self, name):
        """The program (launcher/build.py), or its file of parts."""
        if name not in ('loader-pc.bin', 'PV2PAYLD.BIN'):
            raise ValueError('no part of the patcher: %s' % name)
        return BYTES, resource(name, 'launcher/build')

    # ---- these answer with a picture: (content type, data); no data: there is none ----
    def picture(self, path):
        """The cover in an image."""
        return as_png(images.get_cover(path))

    def background_picture(self, path, name):
        return as_png(backgrounds.path_of(card_root(path), name).read_bytes())

    def find_cover(self, serial):
        """Asks the address in the settings for the cover of a serial number: only that number goes out."""
        if not re.fullmatch(r'[A-Z]{4}-\d{5}', serial):
            raise ValueError('no serial number')
        data = download_cover(self.settings['covers'].replace('{serial}', serial), serial)
        if data[:4] == b'\x89PNG':
            return 'image/png', data
        if data[:2] == b'\xff\xd8':
            return 'image/jpeg', data
        raise ValueError('The answer is no picture')


def card_root(path):
    """The card's folder, as the page named it."""
    root = pathlib.Path(path).expanduser().resolve()
    if not path or not root.is_dir():
        raise ValueError('The card is not there: %s' % path)
    return root


def folders_in(path):
    """The names of the folders in a folder, without the hidden ones."""
    inside = []
    for e in os.scandir(path):
        try:
            if e.is_dir() and not e.name.startswith(('.', '$')):
                inside.append(e.name)
        except OSError:
            pass
    return inside


def image_job(root, base, item, own_folder):
    """The job for one disc of a pack request: item is dict(path, bytes)."""
    path = pathlib.Path(item['path'])
    folder = base
    if own_folder:
        folder = base / names.clean(names.game_name(path.stem))
    out, work = jobs.make_image(path, folder)
    if len(str(out.relative_to(root))) > library.PATH_MAX:
        raise ValueError('The path is too long for the console: %s' % out.relative_to(root))
    return jobs.Job('image', path.stem, work, int(item.get('bytes') or 0))


def rgb_of_canvas(pixels):
    """3 bytes a pixel from base64 of 4 bytes a pixel, as a canvas has them."""
    rgba = base64.b64decode(pixels)
    rgb = bytearray(len(rgba) // 4 * 3)
    for c in range(3):
        rgb[c::3] = rgba[c::4]
    return bytes(rgb)


def as_png(blob):
    """The answer for a cover or background: empty if the blob is none."""
    data = b''
    if cover.size(blob):
        data = cover.png(blob)
    return 'image/png', data


def download_cover(url, serial):
    """What the cover server answers, at most 8 MiB; its failures in words for the page."""
    request = urllib.request.Request(url, headers={'User-Agent': 'mmce-companion'})
    try:
        with urllib.request.urlopen(request, timeout=20) as r:
            return r.read(8 << 20)
    except urllib.error.HTTPError as e:
        if e.code == 404:
            raise ValueError('There is no cover for %s' % serial)
        raise ValueError('The cover server answers %d' % e.code)
    except OSError as e:
        raise ValueError('The cover server does not answer: %s' % getattr(e, 'reason', e))
