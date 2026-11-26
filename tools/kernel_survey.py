#!/usr/bin/env python3
"""Kernel RAM survey (investigation only).

run:    kernel_survey.py run <zip> --bios <rom> --out <dir> [--seconds N]
        Boots the original game from its CUE in PCSX-Redux (no MMCE, no
        launcher) and records, from the boot EXE's first instruction on, which
        64-byte blocks of 0x80000000-0x8000FFFF are read/written/executed by
        the CPU or changed by DMA (tools/kernel_survey.lua -> survey.json).
merge:  kernel_survey.py merge <dir>...
        Groups results by BIOS and prints the blocks no run touched, as
        ranges, plus the BIOS calls seen (A0:72 = _96_remove).
"""
import argparse
import hashlib
import json
import pathlib
import shutil
import struct
import subprocess
import sys
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / 'ps1-cd-harness'))
import boot_exe  # noqa: E402
import catalog  # noqa: E402


def run(a):
    out = pathlib.Path(a.out).resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    files = []
    is_exe = a.archive.lower().endswith('.exe')
    if is_exe:  # bare PS-X EXE (e.g. tools/kernel_exerciser), loaded with -exe, no disc
        exe = pathlib.Path(a.archive).read_bytes()
    else:
      with zipfile.ZipFile(a.archive) as z:
        idx = catalog.zip_index(z)
        cue = next(i for k, i in idx.items() if k.endswith('.cue'))
        text = z.read(cue)
        files, _ = catalog.cue_files(catalog.decode_cue(text))
        for name in files:
            info = catalog.zip_member(idx, catalog.archive_path(cue.filename, name))
            with z.open(info) as src, (out / pathlib.PurePosixPath(name).name).open('wb') as dst:
                shutil.copyfileobj(src, dst, 1 << 20)
        (out / 'GAME.CUE').write_bytes(text)
    if a.cnf_replace:  # same-length edit of SYSTEM.CNF text in the first BIN copy (experiments)
        old, new = (x.encode() for x in a.cnf_replace.split('->'))
        assert len(old) == len(new)
        first = out / pathlib.PurePosixPath(files[0]).name
        data = bytearray(first.read_bytes())
        at = data.find(b'BOOT = cdrom')
        at = data.find(old, at, at + 512)
        assert at > 0, 'SYSTEM.CNF text not found'
        data[at:at + len(old)] = new
        first.write_bytes(bytes(data))
    if not is_exe:
        _, exe = boot_exe.boot_exe(a.archive)
    entry = struct.unpack_from('<I', exe, 0x10)[0]
    pal = b'Europe' in pathlib.Path(a.archive).name.encode()
    (out / 'survey_cfg.lua').write_text('return { entry = 0x%08x, frames = %d }\n' % (entry, int(a.seconds * (50 if pal else 60))))
    template = ROOT / 'crash2-mmce/redux-current'
    profile = json.loads((template / 'pcsx.json').read_text())
    for name in ('ordinary-card1.mcd', 'ordinary-card2.mcd', 'offscreen.frag', 'offscreen.vert',
                 'offscreen.lua', 'output.frag', 'output.vert', 'output.lua'):
        shutil.copyfile(template / name, out / name)
    emu = profile['emulator']
    emu.update(Bios=str(a.bios), Dynarec=False, **{'8Megs': False}, IsoPath='' if is_exe else str(out / 'GAME.CUE'), PsxExe='',
               EXP1Filepath='', PIOConnected=False, AutoUpdate=False, MMCE1Enabled=False, MMCE2Enabled=False,
               Mcd1=str(out / 'ordinary-card1.mcd'), Mcd2=str(out / 'ordinary-card2.mcd'))
    emu['Debug'].update(Debug=True, GdbServer=False, WebServer=False, FirstChanceException=0)
    profile['SPU']['Mute'] = True
    (out / 'pcsx.json').write_text(json.dumps(profile, indent=2) + '\n')
    shutil.copyfile(a.lua or HERE / 'kernel_survey.lua', out / 'kernel_survey.lua')
    media = ['-exe', str(pathlib.Path(a.archive).resolve())] if is_exe else ['-iso', str(out / 'GAME.CUE')]
    cmd = [str(ROOT / 'pcsx-redux/pcsx-redux'), '-portable', '-bios', str(a.bios), *media,
           '-run', '-stdout', '-no-kiosk', '-interpreter', '-debugger', '-dofile', str(out / 'kernel_survey.lua')]
    with (out / 'redux.log').open('w') as log:
        rc = subprocess.run(cmd, cwd=out, stdout=log, stderr=subprocess.STDOUT, timeout=a.timeout).returncode
    for name in files:
        (out / pathlib.PurePosixPath(name).name).unlink()  # game data stays out of the results
    meta = dict(archive=pathlib.Path(a.archive).name, bios=pathlib.Path(a.bios).name,
                bios_sha1=hashlib.sha1(pathlib.Path(a.bios).read_bytes()).hexdigest(), entry=hex(entry), rc=rc)
    (out / 'meta.json').write_text(json.dumps(meta) + '\n')
    print(json.dumps(meta), 'survey.json' if (out / 'survey.json').exists() else 'NO RESULT')


def ranges(free, block, min_bytes):
    out, start = [], None
    for b, f in enumerate(free + [False]):
        if f and start is None:
            start = b
        elif not f and start is not None:
            if (b - start) * block >= min_bytes:
                out.append((0x80000000 + start * block, 0x80000000 + b * block))
            start = None
    return out


def merge(a):
    by_bios = {}
    for d in map(pathlib.Path, a.dirs):
        if not (d / 'survey.json').exists():
            print('skip (no result):', d)
            continue
        s = json.loads((d / 'survey.json').read_text())
        m = json.loads((d / 'meta.json').read_text())
        by_bios.setdefault(m['bios'], []).append((m, s))
    for bios, runs in sorted(by_bios.items()):
        block = runs[0][1]['block']
        n = len(runs[0][1]['read'])
        used = [False] * n
        for _, s in runs:
            for k in ('read', 'write', 'exec', 'changed'):
                for i, c in enumerate(s[k]):
                    if c == '1':
                        used[i] = True
        # Candidates: untouched in every run AND all-zero at game start in
        # every run (dormant code/data that merely was not needed is excluded).
        zero = [all(s['zero'][i] == '1' for _, s in runs) for i in range(n)]
        free = [not used[i] and zero[i] for i in range(n)]
        dormant = [not used[i] and not zero[i] for i in range(n)]
        print('== %s (%d runs: %s)' % (bios, len(runs), ', '.join(m['archive'][:28] for m, _ in runs)))
        for m, s in runs:
            print('   %-30s frames=%d _96_remove=%s _96_init=%s' % (m['archive'][:30], s['frames'],
                  s['calls'].get('A0:72', 0), s['calls'].get('A0:71', 0)))
        ds = ranges(dormant, block, a.min_bytes)
        print('   dormant (untouched, non-zero; NOT used): %d bytes in %d ranges' % (sum(e - b for b, e in ds), len(ds)))
        rs = ranges(free, block, a.min_bytes)
        print('   free candidates (untouched, zero) >= %d bytes: %d bytes in %d ranges' % (
            a.min_bytes, sum(e - b for b, e in rs), len(rs)))
        for b, e in rs:
            print('     %08x-%08x %6d' % (b, e, e - b))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest='cmd', required=True)
    r = sub.add_parser('run')
    r.add_argument('archive')
    r.add_argument('--bios', required=True)
    r.add_argument('--out', required=True)
    r.add_argument('--seconds', type=float, default=90.0)
    r.add_argument('--timeout', type=int, default=3600)
    r.add_argument('--lua', help='alternative probe script (same config file)')
    r.add_argument('--cnf-replace', help='OLD->NEW same-length SYSTEM.CNF edit, e.g. "EVENT = 16->EVENT = 40"')
    m = sub.add_parser('merge')
    m.add_argument('dirs', nargs='+')
    m.add_argument('--min-bytes', type=int, default=256)
    a = ap.parse_args()
    run(a) if a.cmd == 'run' else merge(a)


if __name__ == '__main__':
    main()
