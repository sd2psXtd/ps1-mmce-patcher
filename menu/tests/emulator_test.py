#!/usr/bin/env python3
"""Drives the launcher in PCSX-Redux with a sample card and looks at what it left there: emulator_test.py WORK_FOLDER"""
import pathlib, struct, subprocess, sys
import samples
HERE = pathlib.Path(__file__).resolve().parent
work = pathlib.Path(sys.argv[1]).resolve(); card = work / 'card'


def run(name, pad, at, slot2=None):
    subprocess.run([sys.executable, str(HERE / 'redux.py'), str(work / name), str(card), '--pad', pad, '--at', at] + (['--mcd', str(slot2)] if slot2 else []), check=True)
    return work / name


def saves(image):
    """{(code, deleted): data} of a card; checks every directory entry and every chain."""
    d, found, used = image.read_bytes(), {}, set()
    assert len(d) == 131072 and d[:2] == b'MC', image
    entry = lambda b: d[b * 128:b * 128 + 128]
    for b in range(1, 16):
        e = entry(b); x = 0
        for v in e: x ^= v
        assert x == 0, 'checksum of entry %d' % b
        if e[0] not in (0x51, 0xa1): continue
        gone = e[0] == 0xa1; chain = [b]
        while entry(chain[-1])[8:10] != b'\xff\xff': chain.append(struct.unpack_from('<H', entry(chain[-1]), 8)[0] + 1)
        kinds = [entry(c)[0] - (0xa0 if gone else 0x50) for c in chain]
        if kinds != [1] + [2] * (len(chain) - 2) + [3] * (len(chain) > 1): assert gone, 'chain %s' % chain; continue
        if not gone: assert not used & set(chain); used |= set(chain)
        found[e[10:30].split(b'\0')[0].decode(), gone] = b''.join(d[c * 8192:c * 8192 + 8192] for c in chain)
    return found


def main():
    if card.exists(): sys.exit('%s has a card of an earlier run: give a new folder' % work)
    subprocess.run([sys.executable, str(HERE / 'samples.py'), str(card)], check=True)
    one, two = card / 'MemoryCards/1/1.mcd', work / 'samples-work/slot2.mcd'
    before1, before2 = saves(one), saves(two)
    # the list is found and kept, a favourite, a theme
    run('lists', '3 down; 3.4 square; 4 l1; 5 cross; 6 r1', '4.5,5.5,9')
    head = (card / 'MMCE-LAUNCHER/LIBRARY.DAT').read_bytes(); assert head[:4] == b'MLB1' and struct.unpack_from('<I', head, 4)[0] == 14 + 1, 'games'   # and the program
    state = (card / 'MMCE-LAUNCHER/STATE.DAT').read_bytes(); assert state[8] == 1 and struct.unpack_from('<I', state, 16)[0] == 1, 'settings'
    # copy (three blocks), save as a file, copy over a save of the same name (asked first), delete
    out = run('cards', '2 l1; 2.4 l1; 6 down; 6.4 cross; 7 cross; 16 cross; 16.4 down; 16.7 down; 17 cross; 22 up; 22.4 cross; 23 cross; 23.6 down; 24 cross; 32 down; 32.3 down; 32.6 cross; 33 up; 33.4 cross; 34.4 down; 34.8 cross', '5.5,6.7,8,15,21,23.4,31,34,39', two)
    after1, after2 = saves(one), saves(out / 'card2.mcd')
    lantern, cloud, coast = 'BASLUS-90004LANTERN', 'BASLUS-90003CLOUD01', 'BESLES-90007COAST'
    assert after2[lantern, False] == before1[lantern, False], 'copy'
    assert after2[cloud, False] == before1[cloud, False] != before2[cloud, False], 'copy over another'
    assert sum(not gone for _, gone in after2) == len(before2) + 1
    files = list((card / 'MMCE-LAUNCHER/SAVES').iterdir()); assert [f.name for f in files] == [lantern + ' DEEP LANTERN SAVE DATA 01.mcs'], files
    data = files[0].read_bytes(); assert data[0] == 0x51 and data[128:] == before1[lantern, False], 'file'
    assert (coast, True) in after1 and (coast, False) not in after1 and after1[coast, True] == before1[coast, False], 'delete'
    # bring it back, put the file on the other card (formatted before), the whole card as a file
    out = run('files', '2 l1; 2.4 l1; 6 triangle; 6.4 up; 6.6 up; 7 cross; 8 down; 8.3 down; 8.6 cross; 9 cross; '
                       '14 right; 14.4 triangle; 14.8 up; 15.2 cross; 15.8 down; 16.2 cross; 24 triangle; 24.4 cross; 25.4 cross; '
                       '40 triangle; 40.4 down; 40.8 down; 41.2 cross', '5.5,6.8,8.8,12,15.6,22,25,38,41,64', two)
    assert (coast, False) in saves(one), 'undelete'
    assert saves(out / 'card2.mcd') == {(lantern, False): before1[lantern, False]}, 'format, file to card'
    images = list((card / 'MMCE-LAUNCHER/CARDS').iterdir()); assert len(images) == 1 and saves(images[0]) == saves(out / 'card2.mcd'), images
    print('emulator: ok')


if __name__ == '__main__':
    main()
