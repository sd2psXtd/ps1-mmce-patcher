#!/usr/bin/env python3
"""The companion app: finding discs, making images, covers, playlists, the launcher, who may ask.

app_test.py [pyz or executable]     with an argument, the packed app is tried too
"""
import base64
import http.client
import json
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / 'app'), str(ROOT / 'menu/tests')]
temp = tempfile.TemporaryDirectory()
work = pathlib.Path(temp.name).resolve()
os.environ['MMCE_COMPANION_SETTINGS'] = str(work / 'settings.json')     # before the app reads it
import samples
from companion import (VERSION, bootcards, cover, files, images, jobs, known, launcher, mmce_disc, names, preparing, source,
                       versions, web)

W, H = cover.WIDTH, cover.HEIGHT
PAGE = ('/', '/page.css', '/main.js', '/state.js', '/dom.js', '/card.js', '/covers.js', '/backgrounds.js',
        '/boot.js', '/devlink.js', '/game.js', '/folders.js', '/add.js', '/work.js', '/preparing.js', '/prepare/worker.js',
        '/prepare/prepare.js', '/prepare/image.js', '/prepare/card.js', '/prepare/console.js', '/prepare/r3000.js')


class Client:
    """Asks a running app, as the page does."""

    def __init__(self, port, token):
        self.port, self.token = port, token

    def ask(self, method, path, body=None, token=None, host=None):
        """(status, data); token None: ours, '': none."""
        if token is None:
            token = self.token
        headers = {}
        if token:
            headers['X-Token'] = token
        if host:
            headers['Host'] = host
        c = http.client.HTTPConnection('127.0.0.1', self.port)
        c.request(method, path, body, headers)
        r = c.getresponse()
        data = r.read()
        c.close()
        return r.status, data

    def call(self, what, want=200, **args):
        """A call of the app; asserts the status and returns the reply."""
        status, data = self.ask('POST', '/' + what, json.dumps(args))
        assert status == want, (what, status, data)
        return json.loads(data)

    def get(self, what, **args):
        """A picture: (status, data)."""
        return self.ask('GET', '/%s?%s' % (what, urllib.parse.urlencode(dict(args, token=self.token))))

    def finish(self):
        """Waits for the jobs and returns them."""
        for _ in range(600):
            found = self.call('jobs')['jobs']
            if all(j['state'] not in ('waiting', 'running') for j in found):
                return found
            time.sleep(0.05)
        raise AssertionError('jobs do not end')


def pack_items(found):
    """The items of a pack request for the discs without an error."""
    return [dict(path=f['path'], bytes=f['bytes']) for f in found if not f['error']]


def fnv1a(data):
    total = 0x811c9dc5
    for v in data:
        total = (total ^ v) * 0x01000193 & 0xffffffff
    return total


# ---- without the server ----
def check_names():
    """Names, as the launcher reads them."""
    stems = ('Game (Disc 2)', 'Game (USA) (Disc 1 of 3) (Rev 1)', 'Game (CD 3)', 'Game (Disc)', 'Game',
             'Game (Disc 17)')
    assert [names.disc_number(n) for n in stems] == [2, 1, 3, 0, 0, 0]
    assert names.game_name('Game (USA) (Disc 1) (Rev 1)') == 'Game (USA) (Rev 1)'
    assert names.title('Game - Two (USA) (Disc 1)') == 'Game - Two'
    assert names.region('Game (Germany)') == 'Europe'
    assert names.region('Game (USA) (Disc 1)') == 'USA'
    assert names.clean('A: B/C?') == 'A- B-C-'
    assert names.serial('SLUS_005.94') == 'SLUS-00594'
    assert names.serial('PSX.EXE') == ''


def check_covers():
    blob = cover.encode(W, H, bytes(v for y in range(H) for x in range(W)
                                    for v in (x * 255 // W, y * 255 // H, 128)))
    assert cover.size(blob) == (W, H)
    assert len(blob) == 528 + W * H
    assert cover.png(blob)[:4] == b'\x89PNG'
    assert cover.size(blob[:-1]) is None
    palette = struct.unpack_from('<256H', blob, 16)
    assert 0 not in palette
    for x, y in ((0, 0), (W - 1, 0), (0, H - 1), (W // 2, H // 2), (W - 1, H - 1)):
        c = palette[blob[528 + y * W + x]]
        assert (abs((c & 31) * 255 // 31 - x * 255 // W) < 26
                and abs((c >> 5 & 31) * 255 // 31 - y * 255 // H) < 26), (x, y, c)
    two = cover.encode(4, 2, bytes((0, 0, 0)) * 4 + bytes((255, 255, 255)) * 4)
    assert [struct.unpack_from('<256H', two, 16)[i] for i in two[528:]] == [0x8000] * 4 + [0x7fff] * 4


def check_known_games():
    """Games known not to work."""
    assert not known.about('SLUS_013.21')['runs']
    assert known.about('SLUS_013.21')['known']
    assert known.about('SLUS_006.06')['runs']
    assert known.about('SLUS_006.06')['known']
    nothing = dict(known='', runs=True)
    assert known.about('SLUS_900.03') == known.about('') == known.about('PSX.EXE') == nothing
    assert all(len(s) == 9 and s[:4].isalpha() and s[4:].isdigit() for s in known.GAMES)
    assert len(known.GAMES) == sum(len(s.split()) for _, _, s in known.KNOWN)


# ---- the server ----
def start_server():
    server, address = web.serve()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server, Client(server.server_address[1], address.split('#')[1])


def check_access(client):
    """The page is for everybody on this computer, everything else needs the token and our Host."""
    for path in PAGE:
        assert client.ask('GET', path, token='')[0] == 200, path
        assert client.ask('GET', path)[0] == 200, path
    assert client.ask('GET', '/Barlow-Medium.ttf')[0] == 200
    assert client.ask('GET', '/web.py')[0] == 404
    assert client.ask('POST', '/start', '{}', token='')[0] == 403
    assert client.ask('POST', '/start', '{}', token='x')[0] == 403
    assert client.ask('POST', '/start', '{}', host='evil.example:%d' % client.port)[0] == 403
    assert client.ask('POST', '/root', '{"path": "/"}')[0] == 403
    assert client.ask('GET', '/picture?path=x')[0] == 403
    assert client.call('start')['cover'] == [W, H]


def check_discs_on_computer(client, discs, sd):
    """CUE, a BIN without CUE, an ISO, not a PlayStation disc, files missing. Returns what was found."""
    discs.mkdir()
    sd.mkdir()
    for name, code in samples.GAMES[2:6]:
        samples.disc(discs, name, code)
    (discs / 'more').mkdir()
    samples.disc(discs / 'more', 'Bare (Europe)', 'SLES_900.20')
    (discs / 'more/Bare (Europe).cue').unlink()
    raw = (discs / 'more/Bare (Europe).bin').read_bytes()
    (discs / 'more/Flat.iso').write_bytes(b''.join(raw[i + 24:i + 2072] for i in range(0, len(raw), 2352)))
    (discs / 'more/Data.iso').write_bytes(bytes(32768) + b'\1CD001' + bytes(8192 - 6))
    (discs / 'more/firmware.bin').write_bytes(bytes(2352 * 20))
    (discs / 'Gone.cue').write_text('FILE "Gone.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')
    found = client.call('sources', path=str(discs), card_path=str(sd))['found']
    assert [(f['file'], f['id'], bool(f['error'])) for f in found] == [
        ('Bare (Europe).bin', 'SLES_900.20', False),
        ('Cloud Harvest (USA) (Rev 1).cue', 'SLUS_900.03', False),
        ('Data.iso', '', True),
        ('Deep Lantern (USA) (Disc 1).cue', 'SLUS_900.04', False),
        ('Deep Lantern (USA) (Disc 2).cue', 'SLUS_900.05', False),
        ('Deep Lantern (USA) (Disc 3).cue', 'SLUS_900.06', False),
        ('Flat.iso', 'SLES_900.20', False),
        ('Gone.cue', '', True)], found
    return found


def check_images(client, discs, sd, found):
    """Images of the discs, and how the card shows them. Returns the games."""
    assert client.call('card', path=str(sd))['games'] == []
    assert client.call('card', path=str(sd))['folder'] == 'PS1-Games'
    client.call('pack', card_path=str(sd), items=pack_items(found), folder='Games/../PS1')
    done = client.finish()
    assert ([j['state'] for j in done] == ['done'] * 6
            and all(j['done'] == j['bytes'] for j in done)), done
    for j in done:
        mmce_disc.verify(j['result'])
    lantern = sd / 'Games/PS1/Deep Lantern (USA)'
    assert (lantern / 'Deep Lantern (USA).m3u').read_text() == ''.join(
        'Deep Lantern (USA) (Disc %d).mmcd\n' % n for n in (1, 2, 3))
    assert not list(sd.rglob('*.part'))
    assert (sd / 'Games/PS1/Bare (Europe)/Bare (Europe).mmcd').is_file()
    games = client.call('card', path=str(sd))['games']
    assert [(g['title'], len(g['discs']), g['playlist'], g['serial'], g['old']) for g in games] == [
        ('Bare', 1, False, 'SLES-90020', False),
        ('Cloud Harvest', 1, False, 'SLUS-90003', False),
        ('Deep Lantern', 3, True, 'SLUS-90004', False),
        ('Flat', 1, False, 'SLES-90020', False)], games
    assert client.call('card', path=str(sd))['folder'] == 'Games'
    again = client.call('sources', path=str(discs), card_path=str(sd))['found']
    assert all(f['there'] for f in again if not f['error'])
    client.call('clear')
    assert client.call('jobs')['jobs'] == []
    return games


def check_unknown_game(client, sd):
    """A game that does not run can still be packed, with a warning."""
    odd = work / 'odd'
    odd.mkdir()
    samples.disc(odd, 'Not Yet (USA)', 'SLUS_013.21')
    one, = client.call('sources', path=str(odd))['found']
    assert one['known'] and not one['runs'] and not one['error']
    client.call('pack', card_path=str(sd), items=[dict(path=one['path'], bytes=one['bytes'])], folder='odd')
    one, = client.finish()
    assert one['state'] == 'done' and one['note'] == known.about('SLUS_013.21')['known']
    games = client.call('card', path=str(sd))['games']
    assert [g['runs'] for g in games if g['title'] == 'Not Yet'] == [False]
    shutil.rmtree(sd / 'odd')
    client.call('clear')


def make_archive(path, *members):
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
        for inside, data in members:
            z.writestr(inside, data)


def make_archives(zips, discs):
    """One disc with its folder and what the Mac adds, a bare ISO, two discs in one, one without a disc,
    a broken one, no PlayStation disc, a way out of the folder. Returns the two files of the first disc and
    the ISO."""
    stem = 'Cloud Harvest (USA) (Rev 1)'
    both = [(discs / (stem + e)).read_bytes() for e in ('.cue', '.bin')]
    flat = (discs / 'more/Flat.iso').read_bytes()
    make_archive(zips / (stem + '.zip'), ('Cloud/', b''), ('Cloud/%s.cue' % stem, both[0]),
                 ('Cloud/%s.bin' % stem, both[1]), ('__MACOSX/Cloud/._%s.bin' % stem, b'x'))
    make_archive(zips / 'Flat.zip', ('../../Flat.iso', flat))
    make_archive(zips / 'Notes.zip', ('notes.txt', b'x'))
    make_archive(zips / 'Two.zip', ('a.cue', both[0]), ('b.cue', both[0]))
    make_archive(zips / 'Other.zip', ('other.iso', bytes(32768) + b'\1CD001' + bytes(8192 - 6)))
    (zips / 'Broken.zip').write_bytes(b'PK')
    # subchannel data beside the archive
    (zips / (stem + '.SBI')).write_bytes(b'SBI\0' + bytes((0, 2, 0x10, 1)) + bytes(10))
    return both, flat


def sectors(path):
    """Something to compare two images by."""
    data = pathlib.Path(path).read_bytes()
    return data.count(b'SYSTEM.CNF'), b'SLUS_900.03' in data


def check_archives(client, discs, sd):
    """Returns the two files of the first disc and the ISO."""
    zips, zd = work / 'zips', work / 'zd'
    zips.mkdir()
    zd.mkdir()
    both, flat = make_archives(zips, discs)
    found = client.call('sources', path=str(zips), card_path=str(zd))['found']
    assert [(f['file'], f['kind'], bool(f['error'])) for f in found] == [
        ('Cloud Harvest (USA) (Rev 1).zip', 'zip', False),
        ('Flat.zip', 'zip', False),
        ('Other.zip', 'zip', False),
        ('Two.zip', 'zip', True)], found
    assert found[0]['bytes'] == len(both[0]) + len(both[1])
    client.call('pack', card_path=str(zd), items=pack_items(found))
    done = client.finish()
    assert [j['state'] for j in done] == ['done', 'done', 'failed'], done
    assert 'not a PlayStation disc' in done[2]['error'], done
    for j in done[:2]:
        mmce_disc.verify(j['result'])
    with open(done[0]['result'], 'rb') as f:
        assert mmce_disc.get_blob(f, 'SBI ') and len(mmce_disc.read_header(f)['subq']) == 1
    packed = sd / 'Games/PS1/Cloud Harvest (USA) (Rev 1)/Cloud Harvest (USA) (Rev 1).mmcd'
    assert sectors(done[0]['result']) == sectors(packed)
    assert not (work / 'Flat.iso').exists()
    assert not list(zd.rglob('*.part'))
    again = client.call('sources', path=str(zips), card_path=str(zd))['found']
    assert [f['there'] for f in again] == [True, True, False, False]
    client.call('clear')
    return both, flat


def check_other_letters(client, both, flat):
    """Names with other letters: a CUE sheet in UTF-8, with a mark at its start, in the old Windows
    encoding; an ISO without a sheet."""
    letters, ld = work / 'Bücher é', work / 'ld ü'
    letters.mkdir()
    ld.mkdir()
    for name, encoding in (('Größe (Germany)', 'utf-8'), ('Pokémon (France)', 'utf-8-sig'),
                           ('Año’s (Spain)', 'cp1252')):
        (letters / (name + '.bin')).write_bytes(both[1])
        sheet = both[0].decode().replace('Cloud Harvest (USA) (Rev 1)', name)
        (letters / (name + '.cue')).write_bytes(sheet.encode(encoding))
    (letters / 'Çelik.iso').write_bytes(flat)
    found = client.call('sources', path=str(letters))['found']
    assert len(found) == 4 and not any(f['error'] for f in found), found
    client.call('pack', card_path=str(ld), items=[dict(path=f['path'], bytes=f['bytes']) for f in found])
    done = client.finish()
    assert [j['state'] for j in done] == ['done'] * 4, done
    for j in done:
        mmce_disc.verify(j['result'])
    mmce_disc.unpack(next(ld.rglob('Größe*.mmcd')), work / 'back')
    assert (work / 'back/Größe (Germany).bin').read_bytes() == both[1]
    client.call('clear')


def check_chdman_beside_app():
    tool = work / ('chdman.exe' if os.name == 'nt' else 'chdman')
    really = sys.argv[0], os.environ['PATH']
    sys.argv[0], os.environ['PATH'] = str(work / 'app.pyz'), ''
    assert source.chdman() is None
    tool.write_bytes(b'#!/bin/sh\n')
    tool.chmod(0o755)
    assert source.chdman() and pathlib.Path(source.chdman()).resolve() == tool
    tool.unlink()
    sys.argv[0], os.environ['PATH'] = really


def check_open_files(client):
    """On Windows, a file that somebody has open for a moment; and its drives."""
    new, there = work / 'new', work / 'there'
    new.write_bytes(b'new')
    there.write_bytes(b'old')
    held = open(there, 'rb')
    threading.Timer(0.5, held.close).start()
    files.put_in_place(new, there)
    assert there.read_bytes() == b'new' and not new.exists()
    if os.name == 'nt':
        drives = client.call('folders')['places']
        assert any(p['path'].upper() == 'C:\\' for p in drives), drives
        assert len({p['path'] for p in drives}) == len(drives), drives


def check_cover_and_title(client, sd, games):
    """For all discs of a game; the picture comes back. Returns the paths of the discs."""
    paths = [d['path'] for d in games[2]['discs']]
    pixels = base64.b64encode(bytes((200, 40, 90, 255)) * (W * H)).decode()
    client.call('cover', paths=paths, width=W, height=H, pixels=pixels)
    client.call('title', path=paths[0], title=' Deep  Lantern: Ä ')
    game = client.call('card', path=str(sd))['games'][2]
    assert game['cover'] and all(d['cover'] for d in game['discs'])
    assert game['discs'][0]['name'] == 'Deep Lantern: Ä'
    status, data = client.get('picture', path=paths[2], v=1)
    assert status == 200 and data[:4] == b'\x89PNG'
    assert 'error' in client.call('cover', 400, paths=paths, width=3, height=H, pixels='')
    assert 'error' in client.call('title', 400, path=paths[0], title='  ')
    for p in paths:
        mmce_disc.verify(p)
    return paths


def check_background(client, sd):
    """Its name, its checksum, the picture of it, removed again."""
    wide, high = cover.SCREEN
    assert client.call('start')['screen'] == [wide, high]
    assert client.call('card', path=str(sd))['backgrounds'] == []
    photo = base64.b64encode(b''.join(bytes((x // 2, y, 90, 255))
                                      for y in range(high) for x in range(wide))).decode()
    assert client.call('background', path=str(sd), name='Sea: ' + 'ä' * 30, pixels=photo)['backgrounds']
    assert client.call('background', path=str(sd), name='Hill', pixels=photo)['name'] == 'Hill'
    there = client.call('card', path=str(sd))['backgrounds']
    assert there[0] == 'Hill' and len(there) == 2 and all(len(n.encode()) <= 43 for n in there), there
    raw = (sd / 'MMCE-LAUNCHER/BACKGROUNDS/Hill.mcv').read_bytes()
    assert cover.size(raw) == (wide, high)
    assert struct.unpack_from('<I', raw, 8)[0] == fnv1a(raw[16:])
    status, data = client.get('background_picture', path=str(sd), name='Hill')
    assert status == 200 and data[:4] == b'\x89PNG'
    assert 'error' in client.call('background', 400, path=str(sd), name='x', pixels='')
    assert 'error' in client.call('background_remove', 400, path=str(sd), name='../STATE')
    assert client.call('background_remove', path=str(sd), name='Hill')['backgrounds'] == there[1:]


def put_blob(path, tag, data):
    with path.open('r+b') as f:
        mmce_disc.put_blob(f, tag, data)


def check_later_program_lists(paths):
    """Some games need more than the first list of programs."""
    lod = work / 'packed.mmcd'
    # Earlier tools listed the embedded BPE header as a second program but never wrote UEXE.
    shutil.copyfile(paths[1], lod)
    put_blob(lod, 'GMID', b'SCUS_944.91')
    assert not images.read_image(lod)['programs'] and known.about('SCUS_944.91')['runs']
    put_blob(lod, 'UEXE', bytes(2048))
    assert images.read_image(lod)['programs']
    # The same for a game that starts its programs with Exec.
    shutil.copyfile(paths[1], lod)
    put_blob(lod, 'GMID', b'SLUS_012.34')
    assert not images.read_image(lod)['programs']
    put_blob(lod, 'EEXE', bytes(2048))
    assert images.read_image(lod)['programs']


def check_old_image(client, sd, paths):
    """An image without the list of programs is brought up to date."""
    with open(paths[1], 'r+b') as f:
        gen, at, blobs = mmce_disc.read_directory(f)
        f.seek(mmce_disc.DIR_B if at == mmce_disc.DIR_A else mmce_disc.DIR_A)
        without = mmce_disc.directory_bytes(gen + 1, [b for b in blobs if b[0] != b'PEXE'])
        f.write(without.ljust(0x1000, b'\0'))
    assert client.call('card', path=str(sd))['games'][2]['old']
    client.call('programs', paths=[paths[1]])
    client.finish()
    assert not client.call('card', path=str(sd))['games'][2]['old']


def check_stop_full_card_and_playlist(client, sd, items):
    """A job that is stopped; a full card is told before; a playlist made on request."""
    out, job = jobs.make_image(items[0]['path'], sd / 'stopped')
    j = jobs.Job('image', 'x', job)
    j.stop = True
    try:
        job(j)
        raise AssertionError('not stopped')
    except jobs.Stopped:
        assert not list((sd / 'stopped').iterdir())
    huge = [dict(path=items[0]['path'], bytes=1 << 60)]
    assert 'error' in client.call('pack', 400, card_path=str(sd), items=huge)
    assert 'error' in client.call('card', 400, path=str(work / 'nothing'))
    lantern = sd / 'Games/PS1/Deep Lantern (USA)'
    (lantern / 'Deep Lantern (USA).m3u').unlink()
    made = client.call('playlist', folder=str(lantern), game='Deep Lantern (USA)')
    assert made['path'].endswith('.m3u')
    assert 'error' in client.call('playlist', 400, folder=str(sd / 'Games/PS1/Flat'), game='Flat')


def check_cut_image_and_memory(client, sd):
    """An image that was not copied to its end; what is known about the others is kept."""
    whole = next((sd / 'Games').rglob('*.mmcd'))
    cut = sd / 'Games/Cut.mmcd'
    cut.write_bytes(whole.read_bytes()[:-5000])
    found = {g['title']: g for g in client.call('card', path=str(sd))['games']}
    assert 'copy it again' in found['Cut']['error'], found['Cut']
    cut.unlink()
    assert 'Cut' not in {g['title'] for g in client.call('card', path=str(sd))['games']}
    kept = json.loads((work / 'settings-images.json').read_text())
    assert kept.pop('format') == 4 and str(whole) in kept and str(cut) not in kept
    really, images.read_image = images.read_image, None      # nothing is read again
    assert client.call('card', path=str(sd))['games']
    images.read_image = really


def check_versions():
    order = ['', '0.8.9', '0.9.0-beta.4', '0.9.0-beta.10', '0.9.0-beta.10.x', '0.9.0-rc.1', '0.9.0', '0.9.1-alpha', '0.10.0', '1.0.0']
    assert sorted(reversed(order), key=versions.key) == order
    assert versions.key('nonsense') == versions.key(None) == ()
    assert VERSION == (ROOT / 'VERSION').read_text().strip() and versions.key(VERSION)


def a_launcher(version, more=b''):
    """The bytes of a launcher of this version, as menu/tools/mkexe.py makes its header."""
    header = b'PS-X EXE'.ljust(launcher.MARK_AT, b'\0') + launcher.MARK
    return (header.ljust(launcher.VERSION_AT, b'\0') + version.encode()).ljust(launcher.HEADER, b'\0') + bytes(5000) + more


def check_launcher(client, sd):
    def on_card():
        return client.call('card', path=str(sd))['launcher']

    ours = a_launcher('0.9.1')
    launcher.program = lambda: ours
    assert on_card() == dict(here=True, now='none', version='', ours='0.9.1')
    (sd / 'BOOT.EXE').write_bytes(b'another program')
    assert on_card()['now'] == 'other'
    assert client.call('install', path=str(sd))['kept'] == 'BOOT-OLD.EXE'
    assert (sd / 'BOOT-OLD.EXE').read_bytes() == b'another program'
    assert on_card() == dict(here=True, now='same', version='0.9.1', ours='0.9.1')
    for version, more, now in (('0.9.1', b'!', 'build'), ('0.9.1-beta.2', b'', 'older'), ('', b'', 'older'), ('0.10.0', b'', 'newer')):
        (sd / 'BOOT.EXE').write_bytes(a_launcher(version, more))
        assert (on_card()['now'], on_card()['version']) == (now, version)
        assert client.call('install', path=str(sd))['kept'] == ''
        assert on_card()['now'] == 'same'


def check_boot_cards(client, sd):
    """A new boot card never takes the place of one that is there."""
    images = {'SCPH-1002 PAL': b'MC one', 'SCPH-101 NTSC-U': b'MC two', 'SCPH-9002 PAL': b'MC three'}
    really, bootcards.package = bootcards.package, lambda: images
    folder = sd / 'MemoryCards/PS1/BOOT'
    (sd / 'BOOT.EXE').unlink()
    assert client.call('start')['consoles'] == list(images)
    assert 'error' in client.call('boot_cards', 400, path=str(sd), consoles=['PS2'])
    assert 'error' in client.call('boot_cards', 400, path=str(sd), consoles=[])
    assert not folder.exists()
    made = client.call('boot_cards', path=str(sd), consoles=['SCPH-101 NTSC-U'])
    assert made == dict(channels={'SCPH-101 NTSC-U': 1}, launcher=True) and (sd / 'BOOT.EXE').is_file()
    assert (folder / 'BootCard-1.mcd').read_bytes() == b'MC two'

    # Somebody's own cards and settings stay; the name without a number is channel 1 too.
    (folder / 'BootCard-1.mcd').rename(folder / 'BootCard.mcd')
    (folder / 'BootCard-2.mcd').write_bytes(b'mine')
    ini = '; my list\n[Settings]\nCardSize=1\nMaxChannels=20\n\n[ChannelName]\n2=Mine\n1=SCPH-101 NTSC-U\n'
    (folder / 'BootCard.ini').write_text(ini)
    images['SCPH-101 NTSC-U'] = b'MC two, newer'
    made = client.call('boot_cards', path=str(sd), consoles=list(images))
    assert made == dict(channels={'SCPH-1002 PAL': 3, 'SCPH-101 NTSC-U': 1, 'SCPH-9002 PAL': 4}, launcher=False)
    assert (folder / 'BootCard-2.mcd').read_bytes() == b'mine'
    assert (folder / 'BootCard.mcd').read_bytes() == b'MC two, newer'
    assert (folder / 'BootCard-OLD.mcd').read_bytes() == b'MC two'
    assert (folder / 'BootCard.ini').read_text() == ini + '3=SCPH-1002 PAL\n4=SCPH-9002 PAL\n'
    assert client.call('card', path=str(sd))['boot_cards'][1:3] == [
        dict(channel=2, name='Mine'), dict(channel=3, name='SCPH-1002 PAL')]
    assert client.call('boot_cards', path=str(sd), consoles=list(images))['channels'] == made['channels']
    assert len(list(folder.iterdir())) == 6
    shutil.rmtree(sd / 'MemoryCards')
    bootcards.package = really


def an_index(build, console):
    return preparing.INDEX.pack(preparing.INDEX_MAGIC, build, console) + bytes(60)


def check_preparing(client, sd):
    """When games can be prepared, for which console, and what the page gets and may write."""
    def now():
        return client.call('card', path=str(sd))['preparing']

    really, preparing.patcher = preparing.patcher, lambda: dict(build=0x1234, traps=[])
    game = next((sd / 'Games').rglob('Cloud*.mmcd'))
    note = sd / preparing.CONSOLE_FILE
    (sd / 'BOOT.EXE').write_bytes(b'another program')
    assert 'not the one of this app' in now()['why']
    client.call('install', path=str(sd))
    assert 'Start the launcher once' in now()['why'] and now()['console'] is None
    note.write_bytes(b'MCON')
    assert 'Start the launcher once' in now()['why']
    flags = preparing.EUROPEAN | preparing.KERNEL_KNOWN
    note.write_bytes(preparing.CONSOLE.pack(preparing.MAGIC, 1, flags, 0x94047568, 0x80008600))
    assert now() == dict(build=0x1234, why='', console=dict(
        european=True, kernelKnown=1, soundMap=0, music=1, cardState=0x94047568, counterFlag=0x80008600,
        linesUsual=preparing.LINES, linesOther=preparing.LINES))

    # what the page gets of an image
    one, = client.call('describe', paths=[str(game)])['discs']
    assert (one['leadout'], one['tracks'], one['blobs'].count('PV2I')) == (200, [dict(type=2, lba=0)], 0), one
    status, data = client.get('sectors', path=str(game), lba=16, count=2)
    assert status == 200 and len(data) == 4096 and data[:6] == b'\1CD001' and data[2048:2054] == b'\xffCD001'
    assert client.get('blob', path=str(game), tag='GMID')[1].startswith(b'SLUS_900.03')

    # what it may write; what a console has written tells more about it
    def write(**blobs):
        return dict(path=str(game), blobs={tag: base64.b64encode(data).decode() for tag, data in blobs.items()})

    assert 'error' in client.call('prepared', 400, **write(PEXE=b'x'))
    seen = preparing.WITH_SOUND_MAP | preparing.LINES_60
    client.call('prepared', **write(PV2F=b'facts', PV2P=b'programs', PV2I=an_index(0x1234, seen)))
    mmce_disc.verify(game)
    card = client.call('card', path=str(sd))
    assert [g['builds'] for g in card['games'] if g['title'] == 'Cloud Harvest'] == [[0x1234]]
    console = card['preparing']['console']
    assert console['music'] == 0 and console['linesOther'] == preparing.LINES_OTHER[preparing.LINES_60]
    preparing.patcher = really
    check_patcher_on_computer(game, console)


def check_patcher_on_computer(game, console):
    """The patcher itself, as the page runs it. The sample's program has nothing that could be patched: it has to say so."""
    node, built = shutil.which('node'), ROOT / 'launcher/build'
    if not node or not (built / 'loader-pc.bin').is_file():
        print('running the patcher here: skipped (needs Node.js and launcher/build)')
        return
    about = preparing.describe(game)
    (work / 'disc.json').write_text(json.dumps(dict(about, console=console)))
    (work / 'disc.iso').write_bytes(preparing.sectors(game, 0, about['leadout']))
    test = pathlib.Path(__file__).with_name('prepare_test.mjs')
    done = json.loads(subprocess.check_output([node, test, built, work / 'disc.json', work / 'disc.iso']))
    assert done['why'] and not done['tags'] and done['log'], done
    print('the patcher here says:', done['why'])


def check_cover_address(client, sd):
    """Covers from an address: only the serial number goes out, only pictures come in. And the settings."""
    assert 'error' in client.call('covers', 400, address='http://x/{serial}')
    assert 'error' in client.call('covers', 400, address='https://x/')
    client.call('covers', address='https://example.invalid/{serial}.jpg')
    assert client.get('find_cover', serial='../x')[0] == 400
    assert json.loads((work / 'settings.json').read_text())['card'] == str(sd)
    assert client.call('folders', path=str(sd))['folders'] == ['Games', 'MMCE-LAUNCHER', 'stopped']


# ---- the packed app (make app): its page, its fonts and the launcher come out of the one file ----
def check_packed(program, sd):
    command = [str(pathlib.Path(program).resolve()), '--no-browser']
    if program.endswith('.pyz'):
        command.insert(0, sys.executable)
    run = subprocess.Popen(command, stdout=subprocess.PIPE, text=True, cwd=work)
    try:
        address = [run.stdout.readline() for _ in range(2)][1].strip()
        port = int(address.split('#')[0].rstrip('/').rsplit(':')[-1])
        client = Client(port, address.split('#')[1])
        check_packed_page(client)
        there = client.call('card', path=str(sd))['launcher']
        assert there['here'] is True and there['ours'] == VERSION
        for part in 'loader-pc.bin', 'PV2PAYLD.BIN':
            status, data = client.get('patcher', name=part)
            assert status == 200 and len(data) > 50000, part
        if 'boot-cards' in sys.argv:        # packed with those of ps1-mmce-boot
            consoles = client.call('start')['consoles']
            assert len(consoles) >= 22, consoles
            assert len(client.call('boot_cards', path=str(sd), consoles=consoles)['channels']) == len(consoles)
    finally:
        stop(run)


def check_packed_page(client):
    wanted = [('/', b'sd2psXtd Companion'), ('/Barlow-Medium.ttf', b'\0\1\0\0'), ('/sd2psxtd-logo.png', b'\x89PNG'), ('/page.css', b'.workspace-bar')]
    wanted += [(path, b'export const' if path == '/dom.js' else b'') for path in PAGE[2:]]
    for path, want in wanted:
        status, data = client.ask('GET', path, token='')
        assert status == 200 and data and want in data, path


def stop(run):
    if os.name == 'nt':                 # the program without Python is two processes
        subprocess.run(['taskkill', '/F', '/T', '/PID', str(run.pid)], stdout=subprocess.DEVNULL)
    else:
        run.terminate()
    run.wait()


def main():
    """The checks in this order: each one uses what the earlier ones left on the card."""
    check_names()
    check_covers()
    check_known_games()
    check_versions()

    server, client = start_server()
    check_access(client)
    discs, sd = work / 'discs', work / 'sd'
    found = check_discs_on_computer(client, discs, sd)
    games = check_images(client, discs, sd, found)
    check_unknown_game(client, sd)
    both, flat = check_archives(client, discs, sd)
    check_other_letters(client, both, flat)
    check_chdman_beside_app()
    check_open_files(client)
    paths = check_cover_and_title(client, sd, games)
    check_background(client, sd)
    check_later_program_lists(paths)
    check_old_image(client, sd, paths)
    check_stop_full_card_and_playlist(client, sd, pack_items(found))
    check_cut_image_and_memory(client, sd)
    check_launcher(client, sd)
    check_boot_cards(client, sd)
    check_preparing(client, sd)
    check_cover_address(client, sd)
    server.shutdown()

    if len(sys.argv) > 1:
        check_packed(sys.argv[1], sd)
    print('app: ok')


if __name__ == '__main__':
    main()
