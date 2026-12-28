"""The app's window is a page in the browser; this serves it, on this computer only. Every request but the page itself needs the token."""
import base64
import hmac
import http.server
import json
import os
import pathlib
import re
import secrets
import sys
import threading
import time
import urllib.parse
import urllib.request

from . import VERSION, card, cover, jobs, mmce_disc, names, resource, source

COVERS = 'https://raw.githubusercontent.com/xlenore/psx-covers/main/covers/default/{serial}.jpg'
SETTINGS = pathlib.Path(os.environ.get('MMCE_COMPANION_SETTINGS') or pathlib.Path.home() / '.mmce-companion.json')


class App:
    def __init__(self):
        self.token, self.queue, self.seen = secrets.token_urlsafe(24), jobs.Queue(), time.monotonic()
        self.settings = dict(card='', source='', covers=COVERS)
        card.remember_in(SETTINGS.with_name(SETTINGS.stem + '-images.json'))
        try:
            self.settings.update({k: v for k, v in json.loads(SETTINGS.read_text('utf-8')).items() if k in self.settings and isinstance(v, str)})
        except (OSError, ValueError, AttributeError):
            pass

    def remember(self, **changes):
        if any(self.settings.get(k) != v for k, v in changes.items()):
            self.settings.update(changes)
            try:
                card.replace(SETTINGS, json.dumps(self.settings, indent=1).encode())
            except OSError:
                pass

    # ---- one method for a request; the arguments are the JSON object's ----
    def start(self):
        return dict(version=VERSION, settings=self.settings, places=card.places(), cover=[cover.WIDTH, cover.HEIGHT], screen=cover.SCREEN, home=str(pathlib.Path.home()))

    def folders(self, path=''):
        """For the page's own folder dialog: a browser does not tell a page where a file is."""
        here = pathlib.Path(path or pathlib.Path.home()).expanduser().resolve()
        if not here.is_dir():
            raise ValueError('There is no folder %s' % here)
        inside = []
        for e in os.scandir(here):
            try:
                if e.is_dir() and not e.name.startswith(('.', '$')):
                    inside.append(e.name)
            except OSError:
                pass
        return dict(path=str(here), up=str(here.parent) if here.parent != here else '', folders=sorted(inside, key=str.lower), separator=os.sep, places=card.places() + card.other_places())

    def card(self, path):
        root = self.root(path)
        self.remember(card=str(root))
        games = card.games(root)
        return dict(path=str(root), games=games, folder=card.games_folder(games), backgrounds=card.backgrounds(root), launcher=card.launcher_state(root), **card.space(root))

    def sources(self, path, card_path=''):
        root = pathlib.Path(path).expanduser().resolve()
        if not root.is_dir():
            raise ValueError('There is no folder %s' % root)
        self.remember(source=str(root))
        found = source.find(root)
        there = {p.name.lower() for p in card.walk(self.root(card_path), ('.mmcd',))} if card_path else set()
        for f in found:
            f['there'] = (names.clean(pathlib.Path(f['file']).stem) + '.mmcd').lower() in there
        return dict(path=str(root), found=found)

    def pack(self, card_path, items, folder='PS1-Games', own_folder=True):
        root, new = self.root(card_path), []
        base = root.joinpath(*[names.clean(p) for p in re.split(r'[\\/]+', folder) if p and p != '..'])
        for i in items:
            path = pathlib.Path(i['path'])
            out, work = jobs.make_image(path, base / names.clean(names.game_name(path.stem)) if own_folder else base)
            if len(str(out.relative_to(root))) > card.PATH_MAX:
                raise ValueError('The path is too long for the console: %s' % out.relative_to(root))
            new.append(jobs.Job('image', path.stem, work, int(i.get('bytes') or 0)))
        need, free = sum(j.bytes for j in new), card.space(root)['free']
        if need > free:
            raise ValueError('This needs %.1f GB, the card has %.1f GB left' % (need / 1e9, free / 1e9))
        self.queue.add(*new)
        return dict(jobs=[j.id for j in new])

    def programs(self, paths):
        self.queue.add(jobs.Job('programs', 'Bringing %d image%s up to date' % (len(paths), 's' * (len(paths) != 1)), jobs.refresh_programs(paths)))
        return {}

    def jobs(self):
        return dict(jobs=self.queue.view(), reading=card.reading)

    def cancel(self, id):
        self.queue.cancel(id)
        return {}

    def clear(self):
        self.queue.clear()
        return {}

    def cover(self, paths, width, height, pixels):
        card.put_cover(paths, cover.encode(width, height, self.rgb(pixels)))
        return {}

    def background(self, path, name, pixels):
        root = self.root(path)
        name = card.put_background(root, name, cover.background(self.rgb(pixels)))
        return dict(name=name, backgrounds=card.backgrounds(root))

    def background_remove(self, path, name):
        root = self.root(path)
        card.background_path(root, name).unlink()
        return dict(backgrounds=card.backgrounds(root))

    def title(self, path, title):
        card.put_title(path, title)
        return {}

    def playlist(self, folder, game):
        made = card.write_playlist(folder, game)
        if not made:
            raise ValueError('There is only one disc of this game in the folder')
        return dict(path=str(made))

    def install(self, path):
        return dict(kept=card.install(self.root(path)))

    def covers(self, address):
        if not address.startswith('https://') or '{serial}' not in address:
            raise ValueError('The address begins with https:// and has {serial} in it')
        self.remember(covers=address)
        return {}

    @staticmethod
    def rgb(pixels):
        """pixels: base64 of 4 bytes a pixel, as a canvas has them."""
        rgba = base64.b64decode(pixels)
        rgb = bytearray(len(rgba) // 4 * 3)
        for c in range(3):
            rgb[c::3] = rgba[c::4]
        return bytes(rgb)

    @staticmethod
    def root(path):
        root = pathlib.Path(path).expanduser().resolve()
        if not path or not root.is_dir():
            raise ValueError('The card is not there: %s' % path)
        return root

    # ---- these answer with a picture ----
    def picture(self, path):
        blob = card.get_cover(path)
        return 'image/png', cover.png(blob) if cover.size(blob) else b''

    def background_picture(self, path, name):
        blob = card.background_path(self.root(path), name).read_bytes()
        return 'image/png', cover.png(blob) if cover.size(blob) else b''

    def find_cover(self, serial):
        """Asks the address in the settings for the cover of a serial number: only that number goes out."""
        if not re.fullmatch(r'[A-Z]{4}-\d{5}', serial):
            raise ValueError('no serial number')
        try:
            with urllib.request.urlopen(urllib.request.Request(self.settings['covers'].replace('{serial}', serial), headers={'User-Agent': 'mmce-companion'}), timeout=20) as r:
                data = r.read(8 << 20)
        except urllib.error.HTTPError as e:
            raise ValueError('There is no cover for %s' % serial if e.code == 404 else 'The cover server answers %d' % e.code)
        except OSError as e:
            raise ValueError('The cover server does not answer: %s' % getattr(e, 'reason', e))
        kind = 'image/png' if data[:4] == b'\x89PNG' else 'image/jpeg' if data[:2] == b'\xff\xd8' else ''
        if not kind:
            raise ValueError('The answer is no picture')
        return kind, data


CALLS = ('start', 'folders', 'card', 'sources', 'pack', 'programs', 'jobs', 'cancel', 'clear', 'cover', 'title', 'playlist', 'install', 'covers', 'background', 'background_remove')
PICTURES = ('picture', 'find_cover', 'background_picture')


class Handler(http.server.BaseHTTPRequestHandler):
    app = None
    protocol_version = 'HTTP/1.1'

    def log_message(self, *args):
        pass

    def answer(self, status, kind, data, keep=False):
        self.send_response(status)
        for name, value in (('Content-Type', kind), ('Content-Length', str(len(data))), ('Cache-Control', 'max-age=86400' if keep else 'no-store'), ('X-Content-Type-Options', 'nosniff'),
                            ('Referrer-Policy', 'no-referrer'), ('X-Frame-Options', 'DENY'),
                            ('Content-Security-Policy', "default-src 'none'; img-src 'self' blob: data:; style-src 'unsafe-inline'; script-src 'self'; font-src 'self'; connect-src 'self'")):
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(data)

    def allowed(self, token):
        """Another site in the same browser has no token, and one that gives itself our address has another Host."""
        host = (self.headers.get('Host') or '').rsplit(':', 1)[0]
        return host in ('127.0.0.1', 'localhost') and hmac.compare_digest(token.encode(), self.app.token.encode())

    def do_GET(self):
        self.app.seen = time.monotonic()
        url = urllib.parse.urlsplit(self.path)
        files = {'/': ('page.html', 'text/html; charset=utf-8'), '/page.js': ('page.js', 'text/javascript; charset=utf-8'), '/Barlow-Medium.ttf': ('Barlow-Medium.ttf', 'font/ttf'),
                 '/Barlow-SemiBold.ttf': ('Barlow-SemiBold.ttf', 'font/ttf')}
        if url.path in files:
            name, kind = files[url.path]
            data = resource(name, 'menu/assets')
            return self.answer(200, kind, data, kind == 'font/ttf') if data else self.answer(404, 'text/plain', b'')
        query = dict(urllib.parse.parse_qsl(url.query))
        name = url.path[1:]
        if name not in PICTURES or not self.allowed(query.pop('token', '')):
            return self.answer(404 if name not in PICTURES else 403, 'text/plain', b'')
        query.pop('v', None)
        try:
            kind, data = getattr(self.app, name)(**query)
            self.answer(200 if data else 404, kind, data)
        except (ValueError, OSError, TypeError, mmce_disc.DiscError) as e:
            self.answer(400, 'text/plain; charset=utf-8', str(e).encode())

    def do_POST(self):
        self.app.seen = time.monotonic()
        name, data = self.path.rsplit('/', 1)[-1], self.rfile.read(min(int(self.headers.get('Content-Length') or 0), 8 << 20))
        if name not in CALLS or not self.allowed(self.headers.get('X-Token') or ''):
            return self.answer(403, 'text/plain', b'')
        try:
            status, reply = 200, getattr(self.app, name)(**json.loads(data or b'{}'))
        except (ValueError, OSError, TypeError, KeyError, mmce_disc.DiscError) as e:
            status, reply = 400, dict(error=str(e) if not isinstance(e, OSError) else '%s: %s' % (e.strerror or e, e.filename or ''))
        self.answer(status, 'application/json', json.dumps(reply).encode())


class Server(http.server.ThreadingHTTPServer):
    allow_reuse_address = sys.platform != 'win32'       # there it would let two programs have the same port


def serve(port=0):
    """(server, address); serve_forever() is the caller's."""
    app = App()
    server = Server(('127.0.0.1', port), type('H', (Handler,), dict(app=app)))
    server.daemon_threads = True
    return server, 'http://127.0.0.1:%d/#%s' % (server.server_address[1], app.token)


def main():
    import argparse
    import webbrowser
    ap = argparse.ArgumentParser(prog='mmce-companion', description='Prepares an SD card for the MMCE Launcher: disc images, covers, playlists, the launcher itself. Opens a page in the browser.')
    ap.add_argument('--port', type=int, default=0, help='port on this computer (default: a free one)')
    ap.add_argument('--no-browser', action='store_true', help='print the address only')
    a = ap.parse_args()
    server, address = serve(a.port)
    print('MMCE Companion %s\n%s\nCtrl+C ends it.' % (VERSION, address), flush=True)
    if not a.no_browser:
        threading.Timer(0.3, webbrowser.open, (address,)).start()

    def idle():                         # the page asks for the jobs all the time: without it, and with nothing to do, this ends
        app = server.RequestHandlerClass.app
        while True:
            time.sleep(20)
            if time.monotonic() - app.seen > 180 and not a.no_browser and not any(j['state'] in ('waiting', 'running') for j in app.queue.view()):
                return server.shutdown()
    threading.Thread(target=idle, daemon=True).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == '__main__':
    sys.exit(main())
