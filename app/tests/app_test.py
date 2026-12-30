#!/usr/bin/env python3
"""The companion app: finding discs, making images, covers, playlists, the launcher, who may ask."""
import base64, http.client, json, os, pathlib, shutil, struct, sys, tempfile, threading, time, urllib.parse, zipfile
ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / 'app'), str(ROOT / 'menu/tests')]
temp = tempfile.TemporaryDirectory(); work = pathlib.Path(temp.name).resolve()
os.environ['MMCE_COMPANION_SETTINGS'] = str(work / 'settings.json')
import samples
from companion import card, cover, jobs, known, mmce_disc, names, web

# names, as the launcher reads them
assert [names.disc_number(n) for n in ('Game (Disc 2)', 'Game (USA) (Disc 1 of 3) (Rev 1)', 'Game (CD 3)', 'Game (Disc)', 'Game', 'Game (Disc 17)')] == [2, 1, 3, 0, 0, 0]
assert names.game_name('Game (USA) (Disc 1) (Rev 1)') == 'Game (USA) (Rev 1)' and names.title('Game - Two (USA) (Disc 1)') == 'Game - Two'
assert names.region('Game (Germany)') == 'Europe' and names.region('Game (USA) (Disc 1)') == 'USA' and names.clean('A: B/C?') == 'A- B-C-'
assert names.serial('SLUS_005.94') == 'SLUS-00594' and names.serial('PSX.EXE') == ''

# covers
w, h = cover.WIDTH, cover.HEIGHT
blob = cover.encode(w, h, bytes(v for y in range(h) for x in range(w) for v in (x * 255 // w, y * 255 // h, 128)))
assert cover.size(blob) == (w, h) and len(blob) == 528 + w * h and cover.png(blob)[:4] == b'\x89PNG' and cover.size(blob[:-1]) is None
palette = struct.unpack_from('<256H', blob, 16); assert 0 not in palette
for x, y in ((0, 0), (w - 1, 0), (0, h - 1), (w // 2, h // 2), (w - 1, h - 1)):
    c = palette[blob[528 + y * w + x]]; assert abs((c & 31) * 255 // 31 - x * 255 // w) < 26 and abs((c >> 5 & 31) * 255 // 31 - y * 255 // h) < 26, (x, y, c)
two = cover.encode(4, 2, bytes((0, 0, 0)) * 4 + bytes((255, 255, 255)) * 4)
assert [struct.unpack_from('<256H', two, 16)[i] for i in two[528:]] == [0x8000] * 4 + [0x7fff] * 4

# games known not to work
assert not known.about('SLUS_013.21')['runs'] and known.about('SLUS_013.21')['known'] and known.about('SLUS_006.06')['runs'] and known.about('SLUS_006.06')['known']
assert known.about('SLUS_900.03') == known.about('') == known.about('PSX.EXE') == dict(known='', runs=True)
assert all(len(s) == 9 and s[:4].isalpha() and s[4:].isdigit() for s in known.GAMES) and len(known.GAMES) == sum(len(s.split()) for _, _, s in known.KNOWN)

# the server
server, address = web.serve(); threading.Thread(target=server.serve_forever, daemon=True).start()
port, token = server.server_address[1], address.split('#')[1]


def ask(method, path, body=None, token=token, host=None):
    c = http.client.HTTPConnection('127.0.0.1', port); c.request(method, path, body, {**({'X-Token': token} if token else {}), **({'Host': host} if host else {})})
    r = c.getresponse(); data = r.read(); c.close(); return r.status, data


def call(what, want=200, token=None, **args):
    status, data = ask('POST', '/' + what, json.dumps(args), token or globals()['token']); assert status == want, (what, status, data); return json.loads(data)


def finish():
    for _ in range(600):
        found = call('jobs')['jobs']
        if all(j['state'] not in ('waiting', 'running') for j in found): return found
        time.sleep(0.05)
    raise AssertionError('jobs do not end')


assert ask('GET', '/', token='')[0] == 200 and ask('GET', '/page.js')[0] == 200 and ask('GET', '/Barlow-Medium.ttf')[0] == 200 and ask('GET', '/web.py')[0] == 404
assert ask('POST', '/start', '{}', token='')[0] == 403 and ask('POST', '/start', '{}', token='x')[0] == 403 and ask('POST', '/start', '{}', host='evil.example:%d' % port)[0] == 403
assert ask('POST', '/root', '{"path": "/"}')[0] == 403 and ask('GET', '/picture?path=x')[0] == 403
assert call('start')['cover'] == [w, h]

# discs on the computer: CUE, a BIN without CUE, an ISO, not a PlayStation disc, files missing
discs, sd = work / 'discs', work / 'sd'; discs.mkdir(); sd.mkdir()
for name, code in samples.GAMES[2:6]: samples.disc(discs, name, code)
(discs / 'more').mkdir(); samples.disc(discs / 'more', 'Bare (Europe)', 'SLES_900.20'); (discs / 'more/Bare (Europe).cue').unlink()
raw = (discs / 'more/Bare (Europe).bin').read_bytes(); (discs / 'more/Flat.iso').write_bytes(b''.join(raw[i + 24:i + 2072] for i in range(0, len(raw), 2352)))
(discs / 'more/Data.iso').write_bytes(bytes(32768) + b'\1CD001' + bytes(8192 - 6)); (discs / 'more/firmware.bin').write_bytes(bytes(2352 * 20))
(discs / 'Gone.cue').write_text('FILE "Gone.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')
found = call('sources', path=str(discs), card_path=str(sd))['found']
assert [(f['file'], f['id'], bool(f['error'])) for f in found] == [
    ('Bare (Europe).bin', 'SLES_900.20', False), ('Cloud Harvest (USA) (Rev 1).cue', 'SLUS_900.03', False), ('Data.iso', '', True), ('Deep Lantern (USA) (Disc 1).cue', 'SLUS_900.04', False),
    ('Deep Lantern (USA) (Disc 2).cue', 'SLUS_900.05', False), ('Deep Lantern (USA) (Disc 3).cue', 'SLUS_900.06', False), ('Flat.iso', 'SLES_900.20', False), ('Gone.cue', '', True)], found

# images of them
assert call('card', path=str(sd))['games'] == [] and call('card', path=str(sd))['folder'] == 'PS1-Games'
items = [dict(path=f['path'], bytes=f['bytes']) for f in found if not f['error']]
call('pack', card_path=str(sd), items=items, folder='Games/../PS1'); done = finish()
assert [j['state'] for j in done] == ['done'] * 6 and all(j['done'] == j['bytes'] for j in done), done
for j in done: mmce_disc.verify(j['result'])
lantern = sd / 'Games/PS1/Deep Lantern (USA)'
assert (lantern / 'Deep Lantern (USA).m3u').read_text() == ''.join('Deep Lantern (USA) (Disc %d).mmcd\n' % n for n in (1, 2, 3))
assert not list(sd.rglob('*.part')) and (sd / 'Games/PS1/Bare (Europe)/Bare (Europe).mmcd').is_file()
games = call('card', path=str(sd))['games']
assert [(g['title'], len(g['discs']), g['playlist'], g['serial'], g['old']) for g in games] == [
    ('Bare', 1, False, 'SLES-90020', False), ('Cloud Harvest', 1, False, 'SLUS-90003', False), ('Deep Lantern', 3, True, 'SLUS-90004', False), ('Flat', 1, False, 'SLES-90020', False)], games
assert call('card', path=str(sd))['folder'] == 'Games' and all(f['there'] for f in call('sources', path=str(discs), card_path=str(sd))['found'] if not f['error'])
call('clear'); assert call('jobs')['jobs'] == []
odd = work / 'odd'; odd.mkdir(); samples.disc(odd, 'Not Yet (USA)', 'SLUS_013.21')
one, = call('sources', path=str(odd))['found']; assert one['known'] and not one['runs'] and not one['error']
call('pack', card_path=str(sd), items=[dict(path=one['path'], bytes=one['bytes'])], folder='odd'); one, = finish(); assert one['state'] == 'done' and one['note'] == known.about('SLUS_013.21')['known']
assert [g['runs'] for g in call('card', path=str(sd))['games'] if g['title'] == 'Not Yet'] == [False]
shutil.rmtree(sd / 'odd'); call('clear')

# archives: one disc with its folder and what the Mac adds, a bare ISO, two discs in one, one without a disc, a broken one, no PlayStation disc, a way out of the folder
zips, zd = work / 'zips', work / 'zd'; zips.mkdir(); zd.mkdir()


def archive(name, *files):
    with zipfile.ZipFile(zips / name, 'w', zipfile.ZIP_DEFLATED) as z:
        for inside, data in files: z.writestr(inside, data)


both = [(discs / ('Cloud Harvest (USA) (Rev 1)' + e)).read_bytes() for e in ('.cue', '.bin')]; flat = (discs / 'more/Flat.iso').read_bytes()
archive('Cloud Harvest (USA) (Rev 1).zip', ('Cloud/', b''), ('Cloud/Cloud Harvest (USA) (Rev 1).cue', both[0]), ('Cloud/Cloud Harvest (USA) (Rev 1).bin', both[1]), ('__MACOSX/Cloud/._Cloud Harvest (USA) (Rev 1).bin', b'x'))
archive('Flat.zip', ('../../Flat.iso', flat)); archive('Notes.zip', ('notes.txt', b'x')); archive('Two.zip', ('a.cue', both[0]), ('b.cue', both[0]))
archive('Other.zip', ('other.iso', bytes(32768) + b'\1CD001' + bytes(8192 - 6))); (zips / 'Broken.zip').write_bytes(b'PK')
(zips / 'Cloud Harvest (USA) (Rev 1).SBI').write_bytes(b'SBI\0' + bytes((0, 2, 0x10, 1)) + bytes(10))       # subchannel data beside the archive
found = call('sources', path=str(zips), card_path=str(zd))['found']
assert [(f['file'], f['kind'], bool(f['error'])) for f in found] == [('Cloud Harvest (USA) (Rev 1).zip', 'zip', False), ('Flat.zip', 'zip', False), ('Other.zip', 'zip', False), ('Two.zip', 'zip', True)], found
assert found[0]['bytes'] == len(both[0]) + len(both[1])
call('pack', card_path=str(zd), items=[dict(path=f['path'], bytes=f['bytes']) for f in found if not f['error']]); done = finish()
assert [j['state'] for j in done] == ['done', 'done', 'failed'] and 'not a PlayStation disc' in done[2]['error'], done
for j in done[:2]: mmce_disc.verify(j['result'])
with open(done[0]['result'], 'rb') as f: assert mmce_disc.get_blob(f, 'SBI ') and len(mmce_disc.read_header(f)['subq']) == 1
def sectors(p): d = pathlib.Path(p).read_bytes(); return d.count(b'SYSTEM.CNF'), b'SLUS_900.03' in d
assert sectors(done[0]['result']) == sectors(sd / 'Games/PS1/Cloud Harvest (USA) (Rev 1)/Cloud Harvest (USA) (Rev 1).mmcd') and not (work / 'Flat.iso').exists() and not list(zd.rglob('*.part'))
assert [f['there'] for f in call('sources', path=str(zips), card_path=str(zd))['found']] == [True, True, False, False]; call('clear')

# names with other letters: a CUE sheet in UTF-8, with a mark at its start, in the old Windows encoding; an ISO without a sheet
letters, ld = work / 'Bücher é', work / 'ld ü'; letters.mkdir(); ld.mkdir()
for name, encoding in (('Größe (Germany)', 'utf-8'), ('Pokémon (France)', 'utf-8-sig'), ('Año’s (Spain)', 'cp1252')):
    (letters / (name + '.bin')).write_bytes(both[1]); (letters / (name + '.cue')).write_bytes(both[0].decode().replace('Cloud Harvest (USA) (Rev 1)', name).encode(encoding))
(letters / 'Çelik.iso').write_bytes(flat); found = call('sources', path=str(letters))['found']
assert len(found) == 4 and not any(f['error'] for f in found), found
call('pack', card_path=str(ld), items=[dict(path=f['path'], bytes=f['bytes']) for f in found]); done = finish(); assert [j['state'] for j in done] == ['done'] * 4, done
for j in done: mmce_disc.verify(j['result'])
mmce_disc.unpack(next(ld.rglob('Größe*.mmcd')), work / 'back'); assert (work / 'back/Größe (Germany).bin').read_bytes() == both[1]; call('clear')

# chdman beside the app; on Windows, a file that somebody has open for a moment
from companion import source
tool = work / ('chdman.exe' if os.name == 'nt' else 'chdman'); really = sys.argv[0], os.environ['PATH']; sys.argv[0], os.environ['PATH'] = str(work / 'app.pyz'), ''
assert source.chdman() is None; tool.write_bytes(b'#!/bin/sh\n'); tool.chmod(0o755); assert source.chdman() and pathlib.Path(source.chdman()).resolve() == tool; tool.unlink(); sys.argv[0], os.environ['PATH'] = really
new, there = work / 'new', work / 'there'; new.write_bytes(b'new'); there.write_bytes(b'old'); held = open(there, 'rb'); threading.Timer(0.5, held.close).start()
card.put_in_place(new, there); assert there.read_bytes() == b'new' and not new.exists()
if os.name == 'nt':
    drives = call('folders')['places']; assert any(p['path'].upper() == 'C:\\' for p in drives) and len({p['path'] for p in drives}) == len(drives), drives

# a cover and a title for all discs; the picture comes back
paths = [d['path'] for d in games[2]['discs']]
call('cover', paths=paths, width=w, height=h, pixels=base64.b64encode(bytes((200, 40, 90, 255)) * (w * h)).decode())
call('title', path=paths[0], title=' Deep  Lantern: Ä ')
game = call('card', path=str(sd))['games'][2]; assert game['cover'] and all(d['cover'] for d in game['discs']) and game['discs'][0]['name'] == 'Deep Lantern: Ä'
status, data = ask('GET', '/picture?' + urllib.parse.urlencode(dict(path=paths[2], token=token, v=1))); assert status == 200 and data[:4] == b'\x89PNG'
assert 'error' in call('cover', 400, paths=paths, width=3, height=h, pixels='') and 'error' in call('title', 400, path=paths[0], title='  ')
for p in paths: mmce_disc.verify(p)

# a background: its name, its checksum, the picture of it, removed again
wide, high = cover.SCREEN; assert call('start')['screen'] == [wide, high] and call('card', path=str(sd))['backgrounds'] == []
photo = base64.b64encode(b''.join(bytes((x // 2, y, 90, 255)) for y in range(high) for x in range(wide))).decode()
assert call('background', path=str(sd), name='Sea: ' + 'ä' * 30, pixels=photo)['backgrounds'] and call('background', path=str(sd), name='Hill', pixels=photo)['name'] == 'Hill'
there = call('card', path=str(sd))['backgrounds']; assert there[0] == 'Hill' and len(there) == 2 and all(len(n.encode()) <= 43 for n in there), there
raw = (sd / 'MMCE-LAUNCHER/BACKGROUNDS/Hill.mcv').read_bytes(); total = 0x811c9dc5
for v in raw[16:]: total = (total ^ v) * 0x01000193 & 0xffffffff
assert cover.size(raw) == (wide, high) and struct.unpack_from('<I', raw, 8)[0] == total
status, data = ask('GET', '/background_picture?' + urllib.parse.urlencode(dict(path=str(sd), name='Hill', token=token))); assert status == 200 and data[:4] == b'\x89PNG'
assert 'error' in call('background', 400, path=str(sd), name='x', pixels='') and 'error' in call('background_remove', 400, path=str(sd), name='../STATE')
assert call('background_remove', path=str(sd), name='Hill')['backgrounds'] == there[1:]

# Earlier tools listed the embedded BPE header as a second program but never wrote UEXE.
lod = work / 'packed.mmcd'
shutil.copyfile(paths[1], lod)
with lod.open('r+b') as f:
    mmce_disc.put_blob(f, 'GMID', b'SCUS_944.91')
assert not card.read_image(lod)['programs'] and known.about('SCUS_944.91')['runs']
with lod.open('r+b') as f:
    mmce_disc.put_blob(f, 'UEXE', bytes(2048))
assert card.read_image(lod)['programs']
# The same for a game that starts its programs with Exec.
shutil.copyfile(paths[1], lod)
with lod.open('r+b') as f:
    mmce_disc.put_blob(f, 'GMID', b'SLUS_012.34')
assert not card.read_image(lod)['programs']
with lod.open('r+b') as f:
    mmce_disc.put_blob(f, 'EEXE', bytes(2048))
assert card.read_image(lod)['programs']

# an old image without the list of programs; a job that is stopped; a full card is told before
with open(paths[1], 'r+b') as f:
    gen, at, blobs = mmce_disc.read_directory(f); f.seek(mmce_disc.DIR_B if at == mmce_disc.DIR_A else mmce_disc.DIR_A)
    f.write(mmce_disc.directory_bytes(gen + 1, [b for b in blobs if b[0] != b'PEXE']).ljust(0x1000, b'\0'))
assert call('card', path=str(sd))['games'][2]['old']; call('programs', paths=[paths[1]]); finish(); assert not call('card', path=str(sd))['games'][2]['old']
out, job = jobs.make_image(items[0]['path'], sd / 'stopped'); j = jobs.Job('image', 'x', job); j.stop = True
try: job(j); raise AssertionError('not stopped')
except jobs.Stopped: assert not list((sd / 'stopped').iterdir())
assert 'error' in call('pack', 400, card_path=str(sd), items=[dict(path=items[0]['path'], bytes=1 << 60)]) and 'error' in call('card', 400, path=str(work / 'nothing'))
(lantern / 'Deep Lantern (USA).m3u').unlink(); assert call('playlist', folder=str(lantern), game='Deep Lantern (USA)')['path'].endswith('.m3u')
assert 'error' in call('playlist', 400, folder=str(sd / 'Games/PS1/Flat'), game='Flat')

# an image that was not copied to its end; what is known about the others is kept
whole = next((sd / 'Games').rglob('*.mmcd')); cut = sd / 'Games/Cut.mmcd'; cut.write_bytes(whole.read_bytes()[:-5000])
found = {g['title']: g for g in call('card', path=str(sd))['games']}; assert 'copy it again' in found['Cut']['error'], found['Cut']; cut.unlink()
assert 'Cut' not in {g['title'] for g in call('card', path=str(sd))['games']}
kept = json.loads((work / 'settings-images.json').read_text()); assert kept.pop('format') == 3 and str(whole) in kept and str(cut) not in kept
really, card.read_image = card.read_image, None; assert call('card', path=str(sd))['games']; card.read_image = really

# the launcher
ours = work / 'mmce-launcher.exe'; ours.write_bytes(b'PS-X EXE'.ljust(0x4c, b'\0') + b'MMCE LAUNCHER' + bytes(5000)); card.launcher_program = ours.read_bytes
assert call('card', path=str(sd))['launcher'] == dict(here=True, now='none')
(sd / 'BOOT.EXE').write_bytes(b'another program'); assert call('card', path=str(sd))['launcher']['now'] == 'other'
assert call('install', path=str(sd))['kept'] == 'BOOT-OLD.EXE' and (sd / 'BOOT-OLD.EXE').read_bytes() == b'another program' and call('card', path=str(sd))['launcher']['now'] == 'same'
ours.write_bytes(ours.read_bytes() + b'!'); assert call('card', path=str(sd))['launcher']['now'] == 'older' and call('install', path=str(sd))['kept'] == ''

# covers from an address: only the serial number goes out, only pictures come in
assert 'error' in call('covers', 400, address='http://x/{serial}') and 'error' in call('covers', 400, address='https://x/'); call('covers', address='https://example.invalid/{serial}.jpg')
assert ask('GET', '/find_cover?' + urllib.parse.urlencode(dict(serial='../x', token=token)))[0] == 400
assert json.loads((work / 'settings.json').read_text())['card'] == str(sd) and [f for f in call('folders', path=str(sd))['folders']] == ['Games', 'MMCE-LAUNCHER', 'stopped']
server.shutdown()

# the packed app (make app): its page, its fonts and the launcher come out of the one file
if len(sys.argv) > 1:
    import subprocess
    run = subprocess.Popen([*([sys.executable] if sys.argv[1].endswith('.pyz') else []), str(pathlib.Path(sys.argv[1]).resolve()), '--no-browser'], stdout=subprocess.PIPE, text=True, cwd=work)
    try:
        address = [run.stdout.readline() for _ in range(2)][1].strip(); port, token = int(address.split('#')[0].rstrip('/').rsplit(':')[-1]), address.split('#')[1]
        for path, want in (('/', b'MMCE Companion'), ('/page.js', b'const'), ('/Barlow-Medium.ttf', b'\0\1\0\0')):
            status, data = ask('GET', path, token=None); assert status == 200 and want in data, path
        assert call('card', path=str(sd), token=token)['launcher']['here'] is True
    finally:
        if os.name == 'nt': subprocess.run(['taskkill', '/F', '/T', '/PID', str(run.pid)], stdout=subprocess.DEVNULL)      # the program without Python is two processes
        else: run.terminate()
        run.wait()
print('app: ok')
