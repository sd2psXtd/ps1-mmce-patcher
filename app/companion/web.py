"""The app's window is a page in the browser; this serves it, on this computer only.

Every request but the page itself needs the token. What the requests do is in api.py.
"""
import argparse
import hmac
import http.server
import json
import sys
import threading
import time
import urllib.parse
import webbrowser

from . import VERSION, mmce_disc, resource
from .api import CALLS, DOWNLOADS, App

HTML = 'text/html; charset=utf-8'
SCRIPT = 'text/javascript; charset=utf-8'
TEXT = 'text/plain; charset=utf-8'
MODULES = ('main', 'state', 'dom', 'card', 'covers', 'backgrounds', 'boot', 'game', 'folders',
           'add', 'work', 'preparing', 'devlink', 'prepare/worker', 'prepare/image', 'prepare/prepare', 'prepare/card',
           'prepare/console', 'prepare/r3000')

# The only files that are served: address -> (file, content type). The page is in the folder page/; the fonts
# are packed beside the modules, or come from menu/assets.
FILES = {
    '/': ('page/page.html', HTML),
    '/page.css': ('page/page.css', 'text/css; charset=utf-8'),
    '/sd2psxtd-logo.png': ('page/sd2psxtd-logo.png', 'image/png'),
    **{'/%s.js' % name: ('page/%s.js' % name, SCRIPT) for name in MODULES},
    '/Barlow-Medium.ttf': ('Barlow-Medium.ttf', 'font/ttf'),
    '/Barlow-SemiBold.ttf': ('Barlow-SemiBold.ttf', 'font/ttf'),
}

# 'unsafe-inline' is for the few style attributes of the page; scripts only come from our own files.
POLICY = ("default-src 'none'; img-src 'self' blob: data:; style-src 'self' 'unsafe-inline'; "
          "script-src 'self'; font-src 'self'; connect-src 'self'")

BODY_MAX = 64 << 20                     # of a request: the largest is a prepared game as base64
IDLE_SECONDS = 180


class Handler(http.server.BaseHTTPRequestHandler):
    """One connection. `app` is set by serve()."""
    app = None
    protocol_version = 'HTTP/1.1'

    def log_message(self, *args):
        pass                            # the console only shows the address

    def answer(self, status, kind, data, keep=False):
        """Sends a whole response; keep: the browser may cache it for a day."""
        cache = 'no-store'
        if keep:
            cache = 'max-age=86400'
        self.send_response(status)
        for name, value in (('Content-Type', kind),
                            ('Content-Length', str(len(data))),
                            ('Cache-Control', cache),
                            ('X-Content-Type-Options', 'nosniff'),
                            ('Referrer-Policy', 'no-referrer'),
                            ('X-Frame-Options', 'DENY'),
                            ('Content-Security-Policy', POLICY)):
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(data)

    def allowed(self, token):
        """Another site in the same browser has no token, and one that gives itself our address has another
        Host."""
        host = (self.headers.get('Host') or '').rsplit(':', 1)[0]
        ours = host in ('127.0.0.1', 'localhost')
        return ours and hmac.compare_digest(token.encode(), self.app.token.encode())

    def do_GET(self):
        """The files of the page, the pictures, and the parts of an image."""
        self.app.seen = time.monotonic()
        url = urllib.parse.urlsplit(self.path)
        if url.path in FILES:
            return self.send_file(*FILES[url.path])
        self.send_bytes(url.path[1:], dict(urllib.parse.parse_qsl(url.query)))

    def send_file(self, name, kind):
        data = resource(name, 'menu/assets')
        if not data:
            return self.answer(404, 'text/plain', b'')
        self.answer(200, kind, data, kind == 'font/ttf')

    def send_bytes(self, name, query):
        """An <img> cannot set a header: the token is in the query here."""
        if name not in DOWNLOADS:
            return self.answer(404, 'text/plain', b'')
        if not self.allowed(query.pop('token', '')):
            return self.answer(403, 'text/plain', b'')
        query.pop('v', None)            # only there to get around the browser's cache
        try:
            kind, data = getattr(self.app, name)(**query)
            status = 200
            if not data:
                status = 404
            self.answer(status, kind, data)
        except (ValueError, OSError, TypeError, mmce_disc.DiscError) as e:
            self.answer(400, TEXT, str(e).encode())

    def do_POST(self):
        """A call: /NAME with the arguments as a JSON object, the token in X-Token."""
        self.app.seen = time.monotonic()
        name = self.path.rsplit('/', 1)[-1]
        length = int(self.headers.get('Content-Length') or 0)
        data = self.rfile.read(min(length, BODY_MAX))
        if name not in CALLS or not self.allowed(self.headers.get('X-Token') or ''):
            return self.answer(403, 'text/plain', b'')
        status, reply = self.call(name, data)
        self.answer(status, 'application/json', json.dumps(reply).encode())

    def call(self, name, data):
        """(status, reply) of a call; what goes wrong is a message for the page."""
        try:
            return 200, getattr(self.app, name)(**json.loads(data or b'{}'))
        except OSError as e:
            return 400, dict(error='%s: %s' % (e.strerror or e, e.filename or ''))
        except (ValueError, TypeError, KeyError, mmce_disc.DiscError) as e:
            return 400, dict(error=str(e))


class Server(http.server.ThreadingHTTPServer):
    allow_reuse_address = sys.platform != 'win32'       # there it would let two programs have the same port


def serve(port=0):
    """(server, address); serve_forever() is the caller's."""
    app = App()
    server = Server(('127.0.0.1', port), type('H', (Handler,), dict(app=app)))
    server.daemon_threads = True
    # The token is after the '#': the browser does not send that part to anybody.
    return server, 'http://127.0.0.1:%d/#%s' % (server.server_address[1], app.token)


def end_when_idle(server):
    """The page asks for the jobs all the time: without it, and with nothing to do, this ends the server."""
    app = server.RequestHandlerClass.app
    while True:
        time.sleep(20)
        if time.monotonic() - app.seen <= IDLE_SECONDS:
            continue
        if not any(j['state'] in ('waiting', 'running') for j in app.queue.view()):
            return server.shutdown()


def arguments():
    """The command line."""
    ap = argparse.ArgumentParser(
        prog='mmce-companion',
        description='Prepares an SD card for the MMCE Launcher: disc images, covers, playlists, '
                    'the launcher itself. Opens a page in the browser.')
    ap.add_argument('--port', type=int, default=0, help='port on this computer (default: a free one)')
    ap.add_argument('--no-browser', action='store_true', help='print the address only')
    return ap.parse_args()


def main():
    a = arguments()
    server, address = serve(a.port)
    print('sd2psXtd Companion %s\n%s\nCtrl+C ends it.' % (VERSION, address), flush=True)
    if not a.no_browser:
        threading.Timer(0.3, webbrowser.open, (address,)).start()
        # Without a browser of ours, somebody else decides how long this runs.
        threading.Thread(target=end_when_idle, args=(server,), daemon=True).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == '__main__':
    sys.exit(main())
