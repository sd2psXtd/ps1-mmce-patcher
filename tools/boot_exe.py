#!/usr/bin/env python3
"""Read-only extraction of a PS1 disc's boot EXE straight from a Redump ZIP.

Investigation tooling only: the PS1 patcher never depends on this. The data
BIN is streamed out of the archive; no decompressed BIN is written to disk.
Optional --out writes only boot EXEs plus a JSON index (for corpus scans).
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import pathlib
import re
import sys
import zipfile


MAX_EXE = 2 * 1024 * 1024


class Track:
    """Sector reader over the first data track of the first CUE FILE."""

    def __init__(self, stream, mode, index01):
        self.stream = stream
        if mode == 'MODE1/2048':
            self.stride, self.offset = 2048, 0
        else:
            self.stride, self.offset = 2352, 16 if mode == 'MODE1/2352' else 24
        self.index01 = index01

    def sector(self, lba):
        self.stream.seek((self.index01 + lba) * self.stride + self.offset)
        data = self.stream.read(2048)
        if len(data) != 2048:
            raise ValueError('short sector %d' % lba)
        return data

    def extent(self, lba, size):
        if size < 0 or size > MAX_EXE * 2:
            raise ValueError('implausible extent size')
        count = (size + 2047) // 2048
        return b''.join(self.sector(lba + i) for i in range(count))[:size]


def directory(track, lba, size):
    data = track.extent(lba, size)
    entries, pos = {}, 0
    while pos < len(data):
        length = data[pos]
        if length == 0:
            pos = (pos // 2048 + 1) * 2048
            continue
        record = data[pos:pos + length]
        name_len = record[32]
        name = record[33:33 + name_len].decode('ascii', 'replace')
        if name not in ('\0', '\1'):
            entries[name.split(';')[0].upper()] = (
                int.from_bytes(record[2:6], 'little'),
                int.from_bytes(record[10:14], 'little'),
                bool(record[25] & 2))
        pos += length
    return entries


def lookup(track, path):
    pvd = track.sector(16)
    if pvd[:6] != b'\x01CD001':
        raise ValueError('missing ISO9660 PVD')
    root = pvd[156:]
    lba, size = int.from_bytes(root[2:6], 'little'), int.from_bytes(root[10:14], 'little')
    parts = [p for p in re.split(r'[\\/]+', path) if p]
    for i, part in enumerate(parts):
        entries = directory(track, lba, size)
        key = part.split(';')[0].upper()
        if key not in entries:
            raise ValueError('missing path component ' + part)
        lba, size, is_dir = entries[key]
        if (i < len(parts) - 1) != is_dir:
            raise ValueError('path component type mismatch: ' + part)
    return lba, size


def open_track(archive):
    # Disc archives need the ps1-cd-harness checkout beside this repository;
    # exe_text() does not.
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / 'ps1-cd-harness'))
    import catalog  # noqa: E402
    z = zipfile.ZipFile(archive)
    idx = catalog.zip_index(z)
    cues = [info for key, info in idx.items() if key.endswith('.cue')]
    if len(cues) != 1:
        raise ValueError('expected one CUE, found %d' % len(cues))
    cue = catalog.decode_cue(z.read(cues[0]))
    current = chosen = mode = None
    index01 = None
    for line in cue.splitlines():
        m = re.match(r'^\s*FILE\s+(?:"([^"]+)"|(\S+))\s+BINARY', line, re.I)
        if m:
            current = (m[1] or m[2]).replace('\\', '/')
        m = re.match(r'^\s*TRACK\s+\d+\s+(\S+)', line, re.I)
        if m and chosen is None:
            if m[1].upper() not in ('MODE1/2352', 'MODE2/2352', 'MODE1/2048'):
                raise ValueError('first track is not data')
            chosen, mode = current, m[1].upper()
        m = re.match(r'^\s*INDEX\s+01\s+(\d+):(\d+):(\d+)', line, re.I)
        if m and chosen == current and index01 is None:
            index01 = int(m[1]) * 4500 + int(m[2]) * 75 + int(m[3])
    if chosen is None or index01 is None:
        raise ValueError('no data track INDEX 01')
    info = catalog.zip_member(idx, catalog.archive_path(cues[0].filename, chosen))
    return z, Track(z.open(info), mode, index01)


def boot_exe(archive):
    z, track = open_track(archive)
    with z:
        lba, size = lookup(track, 'SYSTEM.CNF')
        cnf = track.extent(lba, min(size, 4096)).decode('ascii', 'replace')
        m = re.search(r'^\s*BOOT\s*=\s*cdrom:?\\*([^\s;]+)', cnf, re.I | re.M)
        if not m:
            raise ValueError('no BOOT line in SYSTEM.CNF')
        boot = m[1]
        lba, size = lookup(track, boot)
        if size > MAX_EXE + 2048:
            raise ValueError('boot EXE too large')
        data = track.extent(lba, size)
    if data[:8] != b'PS-X EXE':
        raise ValueError('boot file is not a PS-X EXE')
    return boot, data


def exe_text(data):
    """Return (load address, text bytes) of a PS-X EXE."""
    load = int.from_bytes(data[0x18:0x1c], 'little')
    size = int.from_bytes(data[0x1c:0x20], 'little')
    text = data[2048:2048 + size]
    return load, text


def _one(archive):
    try:
        boot, data = boot_exe(archive)
        return dict(archive=str(archive), boot=boot, sha256=hashlib.sha256(data).hexdigest(),
                    data=data)
    except Exception as e:  # noqa: BLE001 - report per-archive failures
        return dict(archive=str(archive), error='%s: %s' % (type(e).__name__, e))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('source', help='ZIP file or directory of ZIPs')
    ap.add_argument('--out', required=True, help='directory for EXEs and index.json')
    ap.add_argument('--jobs', type=int, default=6)
    ap.add_argument('--limit', type=int)
    args = ap.parse_args()
    src = pathlib.Path(args.source)
    archives = sorted(src.glob('*.zip')) if src.is_dir() else [src]
    archives = archives[:args.limit] if args.limit else archives
    out = pathlib.Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    index_path = out / 'index.json'
    index = json.loads(index_path.read_text()) if index_path.exists() else {}
    todo = [a for a in archives if str(a) not in index]
    with concurrent.futures.ProcessPoolExecutor(args.jobs) as pool:
        for n, row in enumerate(pool.map(_one, todo, chunksize=2), 1):
            data = row.pop('data', None)
            if data is not None:
                (out / (row['sha256'] + '.exe')).write_bytes(data)
            index[row['archive']] = row
            if n % 50 == 0 or n == len(todo):
                index_path.write_text(json.dumps(index, indent=1, sort_keys=True))
                print('%d/%d' % (n, len(todo)), flush=True)
    index_path.write_text(json.dumps(index, indent=1, sort_keys=True))


if __name__ == '__main__':
    main()
