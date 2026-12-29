#!/usr/bin/env python3
"""List every PS-X EXE file on a disc (from its Redump ZIP) and run the guest
layout analysis on each (investigation only; the launcher does this on the PS1).

Usage: disc_exes.py <layout_tool> <zip>...   -> one JSON line per disc
"""
import json
import pathlib
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).parent))
import boot_exe  # noqa: E402


def walk(track, lba, size, prefix, out, depth=0):
    if depth > 8:
        return
    data = track.extent(lba, size)
    pos = 0
    while pos < len(data):
        length = data[pos]
        if length == 0:
            pos = (pos // 2048 + 1) * 2048
            continue
        rec = data[pos:pos + length]
        pos += length
        if len(rec) < 34 or len(rec) < 33 + rec[32]:   # some directories end before their stated size, in anything
            break
        name = rec[33:33 + rec[32]]
        if name in (b'\0', b'\1'):
            continue
        name = name.decode('ascii', 'replace').split(';')[0]
        elba, esize, isdir = int.from_bytes(rec[2:6], 'little'), int.from_bytes(rec[10:14], 'little'), rec[25] & 2
        if isdir:
            try:
                walk(track, elba, esize, prefix + name + '/', out, depth + 1)
            except ValueError:
                pass   # outside the disc: the same
        else:
            out.append((prefix + name, elba, esize))


def disc_exes(archive):
    z, track = boot_exe.open_track(archive)
    with z:
        pvd = track.sector(16)
        root = pvd[156:]
        files = []
        walk(track, int.from_bytes(root[2:6], 'little'), int.from_bytes(root[10:14], 'little'), '', files)
        exes = []
        for name, lba, size in files:
            if size < 4096:
                continue
            try:
                head = track.sector(lba)
            except ValueError:
                continue  # outside the data track's BIN
            if head[:8] != b'PS-X EXE':
                continue
            base, tsize = struct.unpack_from('<II', head, 0x18)
            if tsize + 2048 > size + 2047 or not 0x80000000 <= base < 0x80200000:
                continue
            try:
                data = track.extent(lba, min(size, tsize + 2048))
            except ValueError:
                continue
            exes.append(dict(name=name, lba=lba, size=size, base=base, tsize=tsize, data=data))
    return exes


def main():
    tool = sys.argv[1]
    for archive in sys.argv[2:]:
        try:
            boot, _ = boot_exe.boot_exe(archive)
            exes = disc_exes(archive)
        except Exception as e:  # noqa: BLE001
            print(json.dumps(dict(archive=archive, error=str(e))))
            continue
        rows = []
        with tempfile.TemporaryDirectory() as tmp:
            for e in exes:
                path = pathlib.Path(tmp) / 'x.exe'
                path.write_bytes(e.pop('data'))
                lay = json.loads(subprocess.run([tool, str(path)], capture_output=True, text=True).stdout or '{}')
                e['status'] = lay.get('status')
                e['detail'] = lay.get('detail')
                e['calls'] = len(lay.get('calls', []))
                e['boot'] = e['name'].upper() == boot.split('/')[-1].split('\\')[-1].split(';')[0].upper()
                rows.append(e)
        print(json.dumps(dict(archive=archive, boot=boot, exes=rows)), flush=True)


if __name__ == '__main__':
    main()
