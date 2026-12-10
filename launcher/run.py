#!/usr/bin/env python3
"""Run the generic launcher in the custom PCSX-Redux with an MMCE SD card.

The game's original CUE/BIN (from its ZIP) is packed into a single-file image
(ps1-mmce/doc/ps1-mmce-image.md) on the MMCE root as GAME.MMCD. No optical
image is mounted and nothing is preloaded. The
host computes the expected resident address only for the read-only
verification monitor.
"""
import argparse
import json
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import zipfile

PV2 = pathlib.Path(__file__).resolve().parents[1]   # this repository (any folder name)
ROOT = PV2.parent                                     # its parent: ps1-mmce, pcsx-redux beside it
HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(PV2 / 'tools'))
sys.path.insert(0, str(ROOT / 'ps1-cd-harness'))
import boot_exe  # noqa: E402
import catalog  # noqa: E402
import disc_exes  # noqa: E402


def module_specs(archive, boot_exe_bytes, layout_tool, out):
    """Every other PS-X EXE on the disc: entry PC, a fingerprint of the entry
    code (JAL words zeroed: the launcher patches those) and the call sites the
    host layout finds, for the data check (datacheck.lua) to arm when the
    module is entered."""
    specs = []
    try:
        exes = disc_exes.disc_exes(archive)
    except Exception:   # noqa: BLE001  (unreadable directory: boot EXE only)
        return specs
    for e in exes:
        data = e['data']
        if data[:2048 + 64] == boot_exe_bytes[:2048 + 64]:
            continue
        path = out / 'module.exe'
        path.write_bytes(data)
        lay = json.loads(subprocess.run([layout_tool, str(path)], capture_output=True, text=True).stdout or '{}')
        path.unlink()
        if lay.get('status') != 0 or not lay.get('calls'):
            continue
        pc = struct.unpack_from('<I', data, 0x10)[0]
        off = 2048 + pc - e['base']
        words = [struct.unpack_from('<I', data, off + 4 * i)[0] for i in range(8)] if 0 <= off <= len(data) - 32 else []
        words = [0 if w >> 26 == 3 else w for w in words]
        specs.append(dict(name=e['name'], pc=pc, words=words, calls=lay['calls']))
    return specs


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('archive')
    ap.add_argument('--out', required=True)
    ap.add_argument('--bios', help='BIOS image (default: OpenBIOS)')
    ap.add_argument('--launcher', help='launcher EXE (default: launcher/build)')
    ap.add_argument('--seconds', type=float, default=120.0, help='guest seconds to run')
    ap.add_argument('--timeout', type=int, default=3600, help='host seconds')
    ap.add_argument('--layout-tool', required=True, help='host build of tests/libcd_layout_tool.c')
    ap.add_argument('--subdir', help='put the game in this MMCE directory under its own name (.mmcd) and '
                                     'pass it as a launch request (pv2_request.h), as the MMCE Suite does')
    ap.add_argument('--suite', help='MMCE Suite EXE with the embedded launcher: boot it and open the '
                                    'CUE in its MMCE File Browser by pad input (needs --subdir, one level)')
    ap.add_argument('--no-idle', action='store_true', help='launcher built with -DPV2_NO_IDLE (placement mirror)')
    ap.add_argument('--extra-lua', help='Lua file run by monitor.lua with _G.pv2 = {E, bp, log} (probes)')
    ap.add_argument('--headless', action='store_true', help='no emulator window (Redux -no-ui)')
    ap.add_argument('--vram-every', type=int, default=0, help='dump VRAM every N frames (vram2png.py)')
    ap.add_argument('--profile', action='store_true', help='log CD call counts/durations and per-frame read load')
    ap.add_argument('--optical', action='store_true',
                    help='reference run: mount the original CUE, no launcher, no MMCE; same monitor and data check')
    a = ap.parse_args()
    if a.suite and (not a.subdir or '/' in a.subdir):
        raise SystemExit('--suite needs a one-level --subdir')
    out = pathlib.Path(a.out).resolve()
    if out.exists() and any(out.iterdir()):
        raise SystemExit('--out must be new or empty')
    card = out / 'sd-card2'
    card.mkdir(parents=True)
    root = card
    if a.subdir:
        card = card / a.subdir
        card.mkdir(parents=True)
    (out / 'sd-card1').mkdir()
    with zipfile.ZipFile(a.archive) as z:
        idx = catalog.zip_index(z)
        cues = [i for k, i in idx.items() if k.endswith('.cue')]
        if len(cues) != 1:
            raise SystemExit('need exactly one CUE')
        cue = z.read(cues[0])
        files, _ = catalog.cue_files(catalog.decode_cue(cue))
        # Track files are extracted once into a cache next to the run
        # directories and hard-linked into the run's source directory (the
        # optical reference run and the monitor read them there).
        cache = pathlib.Path(os.environ.get('PV2_BIN_CACHE', out.parent / '.bincache'))
        cache.mkdir(parents=True, exist_ok=True)
        src = out / 'source'
        src.mkdir()
        stem = pathlib.PurePosixPath(cues[0].filename).stem
        extra = [i for k, i in idx.items() if k.endswith(('.sbi', '.lsd')) and
                 pathlib.PurePosixPath(i.filename).stem == stem]
        crcs = []
        members = [(pathlib.PurePosixPath(n).name, catalog.zip_member(idx, catalog.archive_path(cues[0].filename, n)))
                   for n in files] + [(pathlib.PurePosixPath(i.filename).name, i) for i in extra]
        for name, info in members:
            crcs.append(info.CRC)
            key = cache / ('%s-%d-%s' % (pathlib.Path(a.archive).stem, info.CRC, name))
            if not key.exists() or key.stat().st_size != info.file_size:
                tmp = key.with_suffix('.part')
                with z.open(info) as src_f, tmp.open('wb') as dst:
                    shutil.copyfileobj(src_f, dst, 1 << 20)
                tmp.rename(key)
            try:
                os.link(key, src / name)
            except OSError:
                shutil.copyfile(key, src / name)
        cue_file = pathlib.PurePosixPath(cues[0].filename).name
        (src / cue_file).write_bytes(cue)
        # The packed image is cached too (keyed by the CUE and its files) and
        # cloned onto the card: the launcher writes its module pack into it.
        sys.path.insert(0, str(ROOT / 'ps1-mmce/tools'))
        import mmce_disc
        image = cache / ('%s-%08x.mmcd' % (pathlib.Path(a.archive).stem,
                                           mmce_disc.crc32(cue + b''.join(c.to_bytes(4, 'little') for c in crcs))))
        if not image.exists():
            tmp = image.with_suffix('.part')
            mmce_disc.pack(src / cue_file, tmp)
            tmp.rename(image)
        image_file = stem + '.mmcd' if a.subdir else 'GAME.MMCD'
        on_card = card / image_file
        if subprocess.run(['cp', '-c', str(image), str(on_card)], capture_output=True).returncode:
            shutil.copyfile(image, on_card)
        # Pre-seeded module pack (from an earlier run):
        # PV2_CARD_SEED=dir with GAME.PV2 / GAME.PVI, put into the image as the
        # PV2P / PV2I blobs; other files are copied beside it.
        seed = os.environ.get('PV2_CARD_SEED')
        if seed:
            with open(on_card, 'r+b') as f:
                for g in pathlib.Path(seed).iterdir():
                    tag = {'GAME.PV2': 'PV2P', 'GAME.PVI': 'PV2I'}.get(g.name.upper())
                    if tag:
                        mmce_disc.put_blob(f, tag, g.read_bytes())
                    elif g.is_file():
                        shutil.copyfile(g, card / g.name)
    boot, exe = boot_exe.boot_exe(a.archive)
    (out / 'original.exe').write_bytes(exe)
    lay = json.loads(subprocess.run([a.layout_tool, str(out / 'original.exe')], capture_output=True,
                                    text=True).stdout)
    if lay['status'] != 0:
        raise SystemExit('host analysis refuses this EXE: %r' % lay)
    sys.path.insert(0, str(PV2 / 'payload'))
    import place
    variants = json.loads((PV2 / 'payload/build/payload.json').read_text())['variants']
    called = {n for _, n in lay['calls']}
    # Same rule as the launcher: first variant (smallest first) covering every call.
    variant = next(v for v in ('full', 'stream') if called <= set(variants[v]['hooks']))
    meta = variants[variant]
    import vsync_idle  # mirror of idle_detect.c
    base, size = struct.unpack_from('<II', exe, 0x18)
    try:
        vs = vsync_idle.find(exe[2048:2048 + min(size, len(exe) - 2048)], base)
    except ValueError:
        vs = None
    idle = vs is not None and not a.no_idle
    vsync_fn, vsync_counter = (vs[1], vs[2]) if vs else (0, 0)
    stream = variant == 'stream'   # raw sectors from the data-track file, + sector buffer
    need = place.needed(meta, sorted(called), not stream, idle=idle, stream=stream)
    extra = 2352 + 1536 if stream else 0  # CdSearchFile buffer is on the stack (payload/v2_disc.c)
    addr, scratch = place.place(meta, need, [(int(a, 16), int(b, 16)) for a, b in lay['ranges']], extra)
    where = 'libcd area'
    if addr is None:
        addr, scratch = place.place(meta, need, [(0x801f0000, 0x801f8000)], extra)
        where = 'high RAM fallback'
    if addr is None:   # the mirror only feeds the monitor's checks
        addr, scratch, where = {}, 0, 'not mirrored'
    hooks = meta['hooks']
    at = lambda sym: place.address(meta, addr, sym) if addr else 0
    resident = min(addr.values()) if addr else 0
    text = catalog.decode_cue(cue)
    mode = 'MODE1/2048' if 'MODE1/2048' in text.upper() else ('MODE1/2352' if 'MODE1/2352' in text.upper() else 'MODE2/2352')
    stride, offset = (2048, 0) if mode == 'MODE1/2048' else (2352, 16 if mode == 'MODE1/2352' else 24)
    entry = struct.unpack_from('<I', exe, 0x10)[0]
    modules = module_specs(a.archive, exe, a.layout_tool, out)
    pal = b'Europe' in pathlib.Path(a.archive).name.encode() or b'PAL' in exe[0x4c:0x800]
    hz = 50 if pal else 60
    (out / 'expect.lua').write_text('''return {
 bin = %s, stride = %d, offset = %d, game_entry = 0x%08x, resident = 0x%08x,
 config = 0x%08x, cd_read = 0x%08x, cd_control = 0x%08x, cd_control_f = 0x%08x,
 cd_control_b = 0x%08x, cd_read_sync = 0x%08x, cd_sync = 0x%08x, current_lba = 0x%08x,
 hz = %d, frames = %d, watch = %s, idle_thunk = 0x%08x, idle_stats = 0x%08x, vsync_fn = 0x%08x, vsync_counter = 0x%08x,
 call_sites = { %s }, vram_every = %d, modules = { %s } }
''' % (json.dumps(str(src / pathlib.PurePosixPath(files[0]).name)), stride, offset, entry, resident,
       at('mmce_config'), at(hooks['CdRead']), at(hooks['CdControl']),
       at(hooks['CdControlF']), at(hooks['CdControlB']), at(hooks['CdReadSync']),
       at(hooks['CdSync']), at('current_lba'), hz,
       int(a.seconds * hz), os.environ.get('PV2_WATCH', 'nil'), at('cd_idle_poll_thunk') if idle else 0, at('pv2_idle_stats') if idle else 0, vsync_fn, vsync_counter,
       ', '.join('{0x%s, "%s"}' % (pc, nm) for pc, nm in lay['calls']), a.vram_every,
       ', '.join('{ name = %s, pc = 0x%08x, words = { %s }, sites = { %s } }' % (
           json.dumps(m['name']), m['pc'], ', '.join('0x%08x' % w for w in m['words']),
           ', '.join('{0x%s, "%s"}' % (pc, nm) for pc, nm in m['calls'])) for m in modules)))
    if a.suite:  # SELECT (slot 2), file browser, enter the directory, the image is its only file: CROSS
        seq, t = [], 5 * hz
        for button in ('SELECT', 'DOWN', 'DOWN', 'CROSS', 'CROSS', 'CROSS'):
            seq += ['{%d, "down", "%s"}' % (t, button), '{%d, "up", "%s"}' % (t + 6, button)]
            t += 2 * hz
        (out / 'pad.lua').write_text('return {\n %s\n}\n' % ',\n '.join(seq))
    elif a.subdir:  # the host menu's request: slot 1 (sd-card2), CUE path on that card
        path = '%s/%s' % (a.subdir, image_file)
        (out / 'request.lua').write_text('return { slot = 1, cue = %s }\n' % json.dumps(path))
    template = PV2 / 'tools/redux-template'   # Redux settings + UI shaders
    profile = json.loads((template / 'pcsx.json').read_text())
    for name in ('offscreen.frag', 'offscreen.vert',
                 'offscreen.lua', 'output.frag', 'output.vert', 'output.lua'):
        shutil.copyfile(template / name, out / name)
    redux = ROOT / 'pcsx-redux/pcsx-redux'
    bios = pathlib.Path(a.bios) if a.bios else ROOT / 'pcsx-redux/src/mips/openbios/openbios.bin'
    launcher = pathlib.Path(a.suite or a.launcher or HERE / 'build/PV2-MMCE-LAUNCHER.EXE')
    if not a.optical:
        shutil.copyfile(launcher, out / launcher.name)
    if not a.suite and not a.optical:   # the Suite writes PV2PAYLD.BIN itself; a bare launcher finds it at the card root
        payload_file = launcher.parent / 'PV2PAYLD.BIN'
        if not payload_file.exists():
            raise SystemExit('%s missing (beside the launcher EXE)' % payload_file)
        for r in (root, out / 'sd-card1'):
            shutil.copyfile(payload_file, r / 'PV2PAYLD.BIN')
    emu = profile['emulator']
    emu.update(Bios=str(bios), Dynarec=False, **{'8Megs': False}, IsoPath='', PsxExe='', EXP1Filepath='',
               PIOConnected=False, AutoUpdate=False, MMCE1Enabled=True, MMCE2Enabled=True,
               MMCE1Root=str(out / 'sd-card1'), MMCE2Root=str(root),
               Mcd1=str(out / 'ordinary-card1.mcd'), Mcd2=str(out / 'ordinary-card2.mcd'))
    # Slow-link test mode (local Redux build): extra CPU cycles per MMCE byte; ~380 models
    # PSX_fpsxboot's SNAC port. 0 / unset = Redux's normal, fast link.
    emu['MMCEByteCycles'] = int(os.environ.get('PV2_MMCE_BYTE_CYCLES', '0'), 0)
    if a.optical:
        emu.update(MMCE1Enabled=False, MMCE2Enabled=False, IsoPath=str(src / cue_file))
    emu['Debug'].update(Debug=True, GdbServer=False, WebServer=False, FirstChanceException=0)
    profile['SPU']['Mute'] = True
    (out / 'pcsx.json').write_text(json.dumps(profile, indent=2) + '\n')
    shutil.copyfile(HERE / 'monitor.lua', out / 'monitor.lua')
    shutil.copyfile(HERE / 'datacheck.lua', out / 'datacheck.lua')
    if a.profile:
        shutil.copyfile(HERE / 'profile.lua', out / 'profile.lua')
    if a.extra_lua:
        shutil.copyfile(a.extra_lua, out / 'extra.lua')
    cmd = [str(redux), '-portable', '-bios', str(bios), '-exe', str(out / launcher.name), '-run', '-stdout',
           '-no-kiosk', '-interpreter', '-debugger', '-dofile', str(out / 'monitor.lua')]
    if a.optical:
        cmd[cmd.index('-exe'):cmd.index('-exe') + 2] = ['-iso', str(src / cue_file)]
    if a.headless:
        cmd.insert(1, '-no-ui')
    (out / 'setup.json').write_text(json.dumps(dict(archive=a.archive, boot=boot, layout=lay,
                                                    resident=hex(resident), placement={str(k): hex(v) for k, v in addr.items()}, launch=cmd), indent=1) + '\n')
    print('payload %s, %d of %d chunks, %d bytes, lowest %#x (%s), %d call sites, running %.0f guest s' % (
        variant, len(need), len(meta['chunks']), sum(meta['chunks'][c]['size'] for c in need), resident, where,
        len(lay['calls']), a.seconds),
        flush=True)
    with (out / 'redux.log').open('w') as log:
        try:
            rc = subprocess.run(cmd, cwd=out, stdout=log, stderr=subprocess.STDOUT, timeout=a.timeout).returncode
        except subprocess.TimeoutExpired:
            rc = 'timeout'
    print('redux exit:', rc)
    print((out / 'runtime-trace.log').read_text()[-1500:] if (out / 'runtime-trace.log').exists() else 'no trace')


if __name__ == '__main__':
    main()
