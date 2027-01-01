#!/usr/bin/env python3
"""Exercise the native backend and verify its MMCDs with the SDK reader."""
import argparse
import base64
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import urllib.parse
import zipfile
from unittest.mock import patch

from app_test import (Client, PAGE, check_background, check_cover_and_title, check_discs_on_computer,
                      check_patcher_on_computer, mmce_disc, pack_items, preparing, samples, work)

sys.path.append(str(pathlib.Path(mmce_disc.__file__).resolve().parents[1] / 'tests'))
import psx_boot_test as boot_samples  # noqa: E402: the SDK's small programs and discs
import psx_unpack_test as unpack_samples  # noqa: E402


def imports(client, sd, found):
    assert not client.call('card', path=str(sd))['games']
    client.call('pack', card_path=str(sd), items=pack_items(found), folder='Games/PS1')
    jobs = client.finish()
    assert len(jobs) == 6 and all(j['state'] == 'done' for j in jobs), jobs
    for job in jobs:
        path = pathlib.Path(job['result'])
        header, _, _ = mmce_disc.verify(path)
        with path.open('rb') as image:
            assert mmce_disc.get_blob(image, 'PEXE') == struct.pack('<III', 1, 24, 4096)
        assert header['sector_count'] == 200
    games = client.call('card', path=str(sd))['games']
    assert [g['title'] for g in games] == ['Bare', 'Cloud Harvest', 'Deep Lantern', 'Flat']
    assert games[2]['playlist'] and len(games[2]['discs']) == 3
    client.call('clear')
    return games


def archives(client, sd):
    source = work / 'archives'
    source.mkdir()
    cue = samples.disc(source, 'Archive', 'SLUS_900.40')
    with zipfile.ZipFile(source / 'Archive.zip', 'w', compression=zipfile.ZIP_DEFLATED) as archive:
        archive.write(cue, 'folder/' + cue.name)
        archive.write(cue.with_suffix('.bin'), 'folder/' + cue.with_suffix('.bin').name)
    cue.unlink()
    cue.with_suffix('.bin').unlink()
    found = client.call('sources', path=str(source), card_path=str(sd))['found']
    assert len(found) == 1 and not found[0]['error'], found
    client.call('pack', card_path=str(sd), items=pack_items(found))
    job, = client.finish()
    assert job['state'] == 'done', job
    mmce_disc.verify(job['result'])
    client.call('clear')


def audio_and_chd(client, sd):
    source = work / 'mixed-mode'
    source.mkdir()
    cue = samples.disc(source, 'Mixed mode', 'SLUS_900.43')
    audio = source / 'audio.bin'
    audio.write_bytes(bytes(2352 * 80))
    with cue.open('a') as sheet:
        sheet.write('FILE "audio.bin" BINARY\n  TRACK 02 AUDIO\n    PREGAP 00:01:00\n    INDEX 01 00:00:00\n')
    found = client.call('sources', path=str(source), card_path=str(sd))['found']
    assert len(found) == 1 and found[0]['audio'] == 1, found
    client.call('pack', card_path=str(sd), items=pack_items(found))
    job, = client.finish()
    assert job['state'] == 'done', job
    header, _, _ = mmce_disc.verify(job['result'])
    assert header['sector_count'] == 355
    assert [(t['type'], t['lba0'], t['lba1']) for t in header['tracks']] == [(2, 0, 0), (0, 200, 275)]
    assert client.get('sectors', path=job['result'], lba=275, count=1) == (200, bytes(2048))
    client.call('clear')
    chdman = shutil.which('chdman')
    if not chdman:
        return
    scratch = work / 'chd'
    scratch.mkdir()
    chd = scratch / 'Compressed.chd'
    subprocess.run([chdman, 'createcd', '-i', str(cue), '-o', str(chd)],
                   check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    found = client.call('sources', path=str(scratch), card_path=str(sd))['found']
    assert len(found) == 1 and not found[0]['error'], found
    client.call('pack', card_path=str(sd), items=pack_items(found))
    job, = client.finish()
    assert job['state'] == 'done', job
    mmce_disc.verify(job['result'])
    client.call('clear')
    print('CHD import passed')


def parts(image):
    """(header, sector data, [(tag, blob)] in the order of the directory)"""
    mmce_disc.verify(image)
    with open(image, 'rb') as f:
        header = mmce_disc.read_header(f)
        f.seek(0)
        head = f.read(0x2000)
        f.seek(header['data_offset'])
        data = f.read(header['sector_count'] * header['sector_size'])
        return head, data, [(tag, mmce_disc.get_blob(f, tag))
                            for tag, *_ in mmce_disc.read_directory(f)[2]]


def same_as_python(client, sd, path, cue):
    """The app imports `path`, the Python tool packs `cue`: the same image. Returns the app's job,
    its image and Python's warnings."""
    items = [dict(path=str(path), bytes=path.stat().st_size)]
    client.call('pack', card_path=str(sd), items=items, folder='Compared', own_folder=False)
    job, = client.finish()
    assert job['state'] == 'done', job
    client.call('clear')
    told = []
    mmce_disc.pack(cue, work / 'python.mmcd', warn=told.append)
    ours, theirs = parts(job['result']), parts(work / 'python.mmcd')
    assert ours[0] == theirs[0], 'header'
    assert ours[1] == theirs[1], 'sectors'
    assert ours[2] == theirs[2], ([t for t, _ in ours[2]], [t for t, _ in theirs[2]])
    return job, pathlib.Path(job['result']), told


def write_disc(folder, name, files):
    """A disc with these files, made as the SDK's tests make them."""
    folder.mkdir()
    raw, kind = boot_samples.disc(files)
    (folder / (name + '.bin')).write_bytes(raw)
    cue = folder / (name + '.cue')
    cue.write_text('FILE "%s.bin" BINARY\n  TRACK 01 %s\n    INDEX 01 00:00:00\n' % (name, kind))
    return cue


def blob(image, tag):
    with open(image, 'rb') as f:
        return mmce_disc.get_blob(f, tag)


def incomplete_lists(client, sd):
    """Games that need more than PEXE: the page offers to renew those lists that this app can complete."""
    for boot, old in ('SLUS_012.34', True), ('SCUS_944.91', True), ('SLES_900.60', False):
        folder = work / boot
        folder.mkdir()
        cue = samples.disc(folder, boot, boot)
        same_as_python(client, sd, cue, cue)
        game, = [g for g in client.call('card', path=str(sd))['games'] if g['id'] == boot]
        assert game['old'] == old and game['runs'] == (boot == 'SLES_900.60'), game


def bpe_programs(client, sd):
    """A synthetic BPE loader with literal and pair-coded blocks, also on an older MMCD."""
    to = 0x80010000
    plain = unpack_samples.exe(to, to, unpack_samples.real(to))[:4096] + bytes([1]) * 2048
    literal = struct.pack('<I', 2048) + b'\xff\x80\xfe' + plain[2048:4096] + b'\0'
    pairs = struct.pack('<I', 2048) + b'\x00\x01\x01\xff\x81\xfd' + bytes(1024)
    pairs += bytes(-len(pairs) % 4)

    def wrap(packed):
        body = plain[:512] + struct.pack('<I', 4096) + b'BPE\x1a' + packed
        body = body.ljust(6144, b'\0') + struct.pack('<4I', *range(0x1f801800, 0x1f801804))
        return unpack_samples.exe(0x80101800, 0x80100000, struct.unpack('<%dI' % (len(body) // 4), body))

    outer = wrap(literal + pairs + bytes(4))
    boot = 'SCUS_945.84'
    cnf = ('BOOT = cdrom:\\' + boot + ';1\r\n').encode()
    cue = write_disc(work / 'bpe', 'Packed boot', {'SYSTEM.CNF': (20, cnf), boot: (22, outer)})
    _, image, _ = same_as_python(client, sd, cue, cue)
    assert blob(image, 'PEXE') == struct.pack('<3I', 1, 22, len(outer))
    assert blob(image, 'UEXE')[2048:] == plain

    old = sd / 'Earlier import.mmcd'
    with patch.object(mmce_disc, 'put_programs', lambda f: mmce_disc.put_blob(
            f, 'PEXE', struct.pack('<5I', 2, 22, len(outer), 23, len(plain)))):
        mmce_disc.pack(cue, old)

    def entry():
        return next(g for g in client.call('card', path=str(sd))['games']
                    if g['discs'][0]['path'] == str(old))

    assert entry()['old'] and not entry()['runs']
    client.call('programs', paths=[str(old)])
    job, = client.finish()
    assert job['state'] == 'done', job
    assert not entry()['old'] and entry()['runs']
    assert blob(old, 'PEXE') == blob(image, 'PEXE')
    assert blob(old, 'UEXE') == blob(image, 'UEXE')
    client.call('clear')

    # A cycle in the dictionary prevents validation. Keep the candidate header on disc.
    cycle = struct.pack('<I', 2048) + b'\x01\x01\x01\x00\x00\xff\x82\xfc'
    broken = wrap(literal + cycle)
    cue = write_disc(work / 'bpe-broken', 'Broken packed boot', {boot: (22, broken)})
    _, image, _ = same_as_python(client, sd, cue, cue)
    assert blob(image, 'UEXE') is None
    assert struct.unpack_from('<I', blob(image, 'PEXE'))[0] == 2


def packed_and_raw_programs(client, sd):
    to = 0x80020000
    packed = unpack_samples.exe(
        0x80010000, 0x80010000,
        unpack_samples.packed(0x80010000, unpack_samples.real(to), to), 0x801ff000)
    cue = write_disc(work / 'packed', 'Packed', {'BOOT.EXE': (22, packed)})
    _, image, _ = same_as_python(client, sd, cue, cue)
    assert struct.unpack_from('<I', blob(image, 'UEXE'))[0] == 1

    # a program without a header, in the middle of an archive, that a loader starts
    to, data = 0x80040000, boot_samples.DATA
    text = boot_samples.words(unpack_samples.real(to) + [0x55550000 + k for k in range(0x38000 // 4)])
    text += bytes(-len(text) % 2048)
    loader = boot_samples.loader(boot_samples.read(data + 2, to, len(text) // 2048),
                                 start=boot_samples.call(to))
    cue = write_disc(work / 'raw', 'Raw', {
        'BOOT.EXE': (22, loader), 'GAME.DAT': (data, bytes(4096) + text + b'\x77' * 2048)})
    _, image, _ = same_as_python(client, sd, cue, cue)
    assert struct.unpack_from('<5I', blob(image, 'REXE')) == (1, data + 2, len(text), to, to)

    # an older image: a wrong list and no REXE are renewed
    wanted = {tag: blob(image, tag) for tag in ('PEXE', 'REXE')}
    with image.open('r+b') as f:
        mmce_disc.put_blob(f, 'PEXE', struct.pack('<I', 0))
        mmce_disc.put_blob(f, 'REXE', struct.pack('<I', 0).ljust(2048, b'\0'))
    client.call('programs', paths=[str(image)])
    job, = client.finish()
    assert job['state'] == 'done' and not job['note'], job
    assert {tag: blob(image, tag) for tag in wanted} == wanted
    client.call('clear')
    before = image.read_bytes()
    client.call('programs', paths=[str(image)])     # up to date: nothing is written
    assert client.finish()[0]['state'] == 'done' and image.read_bytes() == before
    client.call('clear')

    # what only the Python tool can make stays: a UEXE with a program that this one does not find
    made_up = struct.pack('<5I', 1, 150, 2048, 2048, 0).ljust(2048, b'\0') + bytes(2048)
    with image.open('r+b') as f:
        mmce_disc.put_blob(f, 'UEXE', made_up)
        mmce_disc.put_blob(f, 'PEXE', struct.pack('<I', 0))
    before = image.read_bytes()
    client.call('programs', paths=[str(image)])
    job, = client.finish()
    assert job['state'] == 'done' and 'kept: index made by the Python tool' in job['note'], job
    assert image.read_bytes() == before
    client.call('clear')


def subchannel_files(client, sd):
    """.sbi and .lsd beside a disc, in an archive and beside it; the warning for a European disc."""
    folder = work / 'subchannel'
    folder.mkdir()
    cue = samples.disc(folder, 'Guarded', 'SLES_900.50')
    binary = cue.with_suffix('.bin')
    code = struct.pack('<4I', 0x40821800, 0x40825800, 0, 0x40822800)   # mtc0 to debug registers
    data = bytearray(binary.read_bytes())
    data[150 * 2352 + 24:150 * 2352 + 24 + len(code)] = code
    binary.write_bytes(data)
    job, _, told = same_as_python(client, sd, cue, cue)
    assert len(told) == 1 and told[0] in job['note'], (job['note'], told)
    shutil.rmtree(sd / 'Compared')

    q = bytes([0x41, 1, 1, 0, 0, 0x17, 0, 0, 2, 5])
    times = (bytes([0, 2, 0x21]), bytes([0, 2, 0x17]))                  # unsorted on purpose
    sbi = b'SBI\0' + b''.join(at + b'\x01' + q for at in times)
    cue.with_suffix('.sbi').write_bytes(sbi)
    job, image, told = same_as_python(client, sd, cue, cue)
    assert not told and 'LibCrypt' not in job['note'] and blob(image, 'SBI ') == sbi
    with image.open('rb') as f:
        assert [e[0] for e in mmce_disc.read_header(f)['subq']] == [17, 21]
    shutil.rmtree(sd / 'Compared')

    lsd = b''.join(at + q + bytes(2) for at in times)                   # comes before the .sbi
    cue.with_suffix('.lsd').write_bytes(lsd)
    _, image, _ = same_as_python(client, sd, cue, cue)
    assert blob(image, 'LSD ') == lsd and blob(image, 'SBI ') is None
    shutil.rmtree(sd / 'Compared')
    cue.with_suffix('.lsd').unlink()

    # in the archive, then beside it
    for place in ('inside', 'beside'):
        packed = work / ('zip-' + place)
        packed.mkdir()
        with zipfile.ZipFile(packed / 'Guarded.zip', 'w') as archive:
            archive.write(cue, cue.name)
            archive.write(binary, binary.name)
            if place == 'inside':
                archive.write(cue.with_suffix('.sbi'), 'Guarded.sbi')
        if place == 'beside':
            (packed / 'Guarded.SBI').write_bytes(sbi)
        job, image, _ = same_as_python(client, sd, packed / 'Guarded.zip', cue)
        assert blob(image, 'SBI ') == sbi and 'LibCrypt' not in job['note']
        shutil.rmtree(sd / 'Compared')

    # a damaged file ends the import with its name
    cue.with_suffix('.sbi').write_bytes(b'SBI\0\0\2')
    client.call('pack', card_path=str(sd), items=[dict(path=str(cue), bytes=0)], folder='Compared')
    job, = client.finish()
    assert job['state'] == 'failed' and 'Guarded.sbi' in job['error'], job
    client.call('clear')


def old_encodings(client, sd):
    """CUE sheets as Windows wrote them: code page 1252, Latin-1 for what that has not."""
    for number, comment in enumerate((b'REM \x93quoted\x94', b'REM \x81\x93')):
        folder = work / ('encoding%d' % number)
        folder.mkdir()
        cue = samples.disc(folder, 'Plain', 'SLUS_900.6%d' % number)
        binary = folder / ('Caf\u00e9.bin' if not number else 'Caf\u00e9 2.bin')
        cue.with_suffix('.bin').rename(binary)
        text = cue.read_bytes().replace(b'Plain.bin', binary.name.encode('latin-1'))
        cue.write_bytes(comment + b'\r\n' + text)
        same_as_python(client, sd, cue, cue)
        shutil.rmtree(sd / 'Compared')


def installed_assets(client, sd, game):
    (sd / 'BOOT.EXE').write_bytes(b'previous boot program')
    if not client.call('card', path=str(sd))['launcher']['here']:
        print('Launcher and preparation smoke tests skipped without packaged assets')
        return
    assert client.call('install', path=str(sd))['kept'] == 'BOOT-OLD.EXE'
    assert (sd / 'BOOT-OLD.EXE').read_bytes() == b'previous boot program'
    assert client.call('card', path=str(sd))['launcher']['now'] == 'same'
    consoles = client.call('start')['consoles']
    if consoles:
        assert client.call('boot_cards', path=str(sd), consoles=consoles[:1])['channels'] == {consoles[0]: 1}
        assert client.call('card', path=str(sd))['boot_cards'] == [{'channel': 1, 'name': consoles[0]}]
    root = sd / 'MMCE-LAUNCHER'
    root.mkdir(exist_ok=True)
    (sd / preparing.CONSOLE_FILE).write_bytes(preparing.CONSOLE.pack(b'MCON', 1, 3, 0x94047568, 0x80008600))
    card = client.call('card', path=str(sd))
    prep = card['preparing']
    assert not prep['why'] and prep['console']['european'], prep
    path = game['discs'][0]['path']
    one, = client.call('describe', paths=[path])['discs']
    assert one['tracks'] == [{'type': 2, 'lba': 0}] and one['leadout'] == 200
    assert client.get('sectors', path=path, lba=16, count=2)[1][:6] == b'\1CD001'
    assert client.get('patcher', name='loader-pc.bin')[0] == 200
    client.call('prepared', path=path, blobs={
        tag: base64.b64encode(value).decode() for tag, value in {
            'PV2F': b'facts', 'PV2P': b'programs', 'PV2I': struct.pack('<4sII', b'PVAI', prep['build'], 0)
        }.items()
    })
    mmce_disc.verify(path)
    assert 'PV2I' in client.call('describe', paths=[path])['discs'][0]['blobs']
    check_patcher_on_computer(path, prep['console'])


def check(binary, sd):
    with subprocess.Popen([binary], stdout=subprocess.PIPE, text=True) as backend:
        try:
            url = urllib.parse.urlsplit(backend.stdout.readline().strip())
            client = Client(url.port, url.fragment)
            for path in PAGE:
                assert client.ask('GET', path, token='')[0] == 200, path
            assert client.ask('POST', '/start', '{}', token='wrong')[0] == 403
            assert client.ask('POST', '/start', '{}', host='other.example')[0] == 403
            assert client.ask('GET', '/sectors', token='')[0] == 403
            status, logo = client.ask('GET', '/sd2psxtd-logo.png', token='')
            assert status == 200 and logo.startswith(b'\x89PNG')
            assert client.call('start')['devlinkMax'] == 2 * 1024 * 1024
            assert client.ask('POST', '/devlink_send', '{}', token='wrong')[0] == 403
            assert isinstance(client.call('devlink_ports')['ports'], list)
            assert 'PS-X EXE' in client.call('devlink_send', 400, image='AA==', port='invalid')['error']
            found = check_discs_on_computer(client, work / 'discs', sd)
            games = imports(client, sd, found)
            check_cover_and_title(client, sd, games)
            check_background(client, sd)
            installed_assets(client, sd, games[1])
            archives(client, sd)
            audio_and_chd(client, sd)
            packed_and_raw_programs(client, sd)
            bpe_programs(client, sd)
            incomplete_lists(client, sd)
            subchannel_files(client, sd)
            old_encodings(client, sd)
            legacy = samples.disc(work / 'discs', 'Existing', 'SLUS_900.42')
            mmce_disc.pack(legacy, sd / 'Existing.mmcd')
            assert any(g['serial'] == 'SLUS-90042' for g in client.call('card', path=str(sd))['games'])
            print('Desktop backend accepts existing MMCDs and produces SDK-verified MMCDs.')
        finally:
            backend.terminate()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary')
    parser.add_argument('--card-parent', type=pathlib.Path,
                        help='create a disposable test card folder on this filesystem')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=args.card_parent) as temp:
        check(args.binary, pathlib.Path(temp).resolve() / 'card')
