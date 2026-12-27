#!/usr/bin/env python3
"""Runs the launcher in PCSX-Redux (a build with the MMCE card): redux.py OUT CARD_FOLDER [--pad STEPS] [--at S,S,...]
STEPS: "3 down; 4 cross" (seconds, button). A picture OUT/NNN.png for every time in --at (seconds); needs no window."""
import argparse, json, os, pathlib, shutil, struct, subprocess, zlib
ROOT = pathlib.Path(__file__).resolve().parents[2]
LUA = '''
local pad, at, stop = {%s}, {%s}, %d
local frames, k, n = 0, 1, 1
shot = function(name) local v = PCSX.GPU.getVRAM(); local f = assert(io.open(name, 'wb')); f:write(tostring(v)); f:close() end
listener = PCSX.Events.createEventListener('GPU::Vsync', function()
  frames = frames + 1
  while pad[k] and pad[k][1] <= frames do
    local p = PCSX.SIO0.slots[1].pads[1]; local b = PCSX.CONSTS.PAD.BUTTON[pad[k][3]]
    if pad[k][2] == 1 then p.setOverride(b) else p.clearOverride(b) end
    k = k + 1
  end
  if at[n] and at[n] <= frames then local ok, why = pcall(shot, string.format('%%03d.raw', n)); if not ok then print(why) end; n = n + 1 end
  if frames >= stop then PCSX.quit(0) end
end)
'''


def png(path, w, h, rows):
    chunk = lambda t, b: struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b))
    path.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(b''.join(rows), 6)) + chunk(b'IEND', b''))


def picture(raw, out, lines=240, whole=False):
    data = raw.read_bytes(); rows = []
    for y in range(512 if whole else lines):
        r = bytearray(b'\0')
        for x in range(1024 if whole else 512):
            v = data[y * 2048 + 2 * x] | data[y * 2048 + 2 * x + 1] << 8
            r += bytes(((v & 31) * 255 // 31, (v >> 5 & 31) * 255 // 31, (v >> 10 & 31) * 255 // 31)) * (1 if whole else 2)
        rows += [bytes(r)] * (1 if whole else 3)
    png(out, 1024, len(rows), rows)


def sheet(raws, out, across=3, lines=240):
    """All pictures small on one."""
    rows = []
    for k in range(0, len(raws), across):
        group = [r.read_bytes() for r in raws[k:k + across]]
        for y in range(lines * 3 // 2):
            r = bytearray(b'\0'); s = y * 2 // 3
            for d in group:
                for x in range(512):
                    v = d[s * 2048 + 2 * x] | d[s * 2048 + 2 * x + 1] << 8
                    r += bytes(((v & 31) * 255 // 31, (v >> 5 & 31) * 255 // 31, (v >> 10 & 31) * 255 // 31))
                r += bytes(12)
            rows.append(bytes(r + bytes((across - len(group)) * 516 * 3)))
        rows += [bytes(1 + across * 516 * 3)] * 4
    png(out, across * 516, len(rows), rows)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('out'); ap.add_argument('card'); ap.add_argument('--pad', default=''); ap.add_argument('--at', default='6')
    ap.add_argument('--exe', default=str(ROOT / 'build/menu/mmce-launcher.exe')); ap.add_argument('--vram', action='store_true')
    ap.add_argument('--redux', default=str(ROOT / '../pcsx-redux/pcsx-redux')); ap.add_argument('--bios', default=str(ROOT / '../pcsx-redux/src/mips/openbios/openbios.bin'))
    ap.add_argument('--template', default=str(ROOT / 'tools/redux-template')); ap.add_argument('--mcd', default='')
    ap.add_argument('--cycles', type=int, default=0, help='CPU cycles per byte of the card (0: at once)')
    a = ap.parse_args(); out = pathlib.Path(a.out).resolve(); out.mkdir(parents=True, exist_ok=True)
    for f in pathlib.Path(a.template).iterdir():
        if f.is_file(): shutil.copyfile(f, out / f.name)
    shutil.copyfile(a.exe, out / 'launcher.exe')
    if a.mcd: shutil.copyfile(a.mcd, out / 'card2.mcd')
    for old in (*out.glob('*.raw'), *out.glob('*.png')): old.unlink()
    profile = json.loads((out / 'pcsx.json').read_text())
    profile['emulator'].update(Bios=a.bios, Dynarec=False, **{'8Megs': False}, IsoPath='', PsxExe='', EXP1Filepath='', PIOConnected=False, AutoUpdate=False,
                               MMCE1Enabled=True, MMCE1Root=str(pathlib.Path(a.card).resolve()), MMCE2Enabled=False, Mcd1=str(out / 'card1.mcd'), Mcd2=str(out / 'card2.mcd'), MMCEByteCycles=a.cycles)
    profile['emulator']['Debug'].update(Debug=True, GdbServer=False, WebServer=False, FirstChanceException=0)
    profile['SPU']['Mute'] = True
    (out / 'pcsx.json').write_text(json.dumps(profile))
    steps = []
    for s in filter(None, (x.strip() for x in a.pad.split(';'))):
        when, button = s.split(); f = int(float(when) * 60)
        for b in button.upper().split('+'): steps += [(f, 1, b), (f + 5, 0, b)]
    steps.sort(); at = [int(float(x) * 60) for x in a.at.split(',')]
    (out / 'run.lua').write_text(LUA % (', '.join('{%d,%d,"%s"}' % s for s in steps), ', '.join(map(str, at)), at[-1] + 5))
    with open(out / 'redux.log', 'w') as log:
        subprocess.run([a.redux, '-no-ui', '-portable', '-bios', a.bios, '-exe', str(out / 'launcher.exe'), '-run', '-stdout', '-no-kiosk', '-interpreter', '-debugger', '-dofile', str(out / 'run.lua')],
                       cwd=out, stdout=log, stderr=subprocess.STDOUT, timeout=600)
    sheet(sorted(out.glob('*.raw')), out / 'sheet.png')
    for raw in sorted(out.glob('*.raw')):
        picture(raw, raw.with_suffix('.png'), whole=a.vram); raw.unlink()


if __name__ == '__main__':
    main()
