#!/usr/bin/env python3
"""The files of a release (docs/RELEASING.md): mkdist.py BUILD [--standalone FOLDER], to BUILD/dist"""
import argparse
import hashlib
import pathlib
import shutil
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
README = '''MMCE Game Patcher %s

mmce-launcher.exe     the game menu for the console, with the patcher inside
mmce-companion.pyz    the app for the computer: python3 mmce-companion.pyz
                      (Python 3.9 or newer; a program without Python for macOS,
                      Windows and Linux is a file of its own in the release)

1. Start the app and choose the SD card.
2. Card -> Install the launcher. Without a boot disc or boot cartridge also:
   Card -> Boot card.
3. Add games -> choose the folder with your disc images -> Make images.
4. Put the card into the console and start BOOT.EXE from a boot disc, a boot
   cartridge, the boot card or the MMCE Suite.

The card needs firmware with the MMCE disc commands. The first start of a game
takes longer than the later ones.

User guide, troubleshooting, compatibility:
https://github.com/sd2psXtd/ps1-mmce-patcher

LICENSE: this project. OFL.txt: the app's font (Barlow by Jeremy Tribby).
spleen-LICENSE.txt: the launcher's large font (Spleen by Frederic Cambus).
freepsxboot-LICENSE.txt: the boot cards (FreePSXBoot by brad-lin).
'''


def pack(out, folder, files):
    """files: (name, path or text). Fixed times: the same input gives the same archive."""
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
        for name, data in files:
            info = zipfile.ZipInfo('%s/%s' % (folder, name), (2026, 1, 1, 0, 0, 0))
            info.compress_type, info.external_attr = zipfile.ZIP_DEFLATED, (0o755 if name.endswith('.pyz') else 0o644) << 16
            z.writestr(info, data.encode() if isinstance(data, str) else data.read_bytes())


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('build', type=pathlib.Path)
    ap.add_argument('--standalone', type=pathlib.Path, help='folder with the apps that need no Python (mmce-companion-*)')
    a = ap.parse_args()
    version = (ROOT / 'VERSION').read_text().strip()
    menu, app, core = a.build / 'menu/mmce-launcher.exe', a.build / 'mmce-companion.pyz', ROOT / 'launcher/build'
    for p in (menu, app, core / 'loader.bin', core / 'PV2PAYLD.BIN'):
        if not p.is_file():
            raise SystemExit('%s is missing: make all' % p)
    inside = menu.read_bytes()
    if (core / 'loader.bin').read_bytes() not in inside or (core / 'PV2PAYLD.BIN').read_bytes() not in inside:
        raise SystemExit('%s was made with another build of the patcher: make all' % menu)
    with zipfile.ZipFile(app) as z:
        if z.read('companion/mmce-launcher.exe') != inside:
            raise SystemExit('%s has another launcher inside: make all' % app)
        if 'companion/boot-cards.zip' not in z.namelist():
            raise SystemExit('%s has no boot cards: build ps1-mmce-boot beside this project, then make all' % app)
    out = a.build / 'dist'
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    licences = [('LICENSE', ROOT / 'LICENSE'), ('OFL.txt', ROOT / 'menu/assets/OFL.txt'), ('spleen-LICENSE.txt', ROOT / 'menu/assets/spleen-LICENSE.txt'),
                ('freepsxboot-LICENSE.txt', ROOT / 'app/freepsxboot-LICENSE.txt')]
    name = 'mmce-game-patcher-' + version
    pack(out / (name + '.zip'), name, [(menu.name, menu), (app.name, app), ('README.txt', README % version), ('CHANGELOG.md', ROOT / 'CHANGELOG.md'), *licences])
    name = 'mmce-game-patcher-core-' + version
    pack(out / (name + '.zip'), name, [('loader.bin', core / 'loader.bin'), ('PV2PAYLD.BIN', core / 'PV2PAYLD.BIN'), ('pv2_request.h', ROOT / 'launcher/pv2_request.h'), licences[0]])
    for p in (menu, app, *(sorted(a.standalone.glob('mmce-companion-*')) if a.standalone else ())):
        shutil.copy(p, out)
    files = sorted(p for p in out.iterdir())
    (out / 'SHA256SUMS').write_text(''.join('%s  %s\n' % (hashlib.sha256(p.read_bytes()).hexdigest(), p.name) for p in files))
    for p in files:
        print('%9d  %s' % (p.stat().st_size, p))


if __name__ == '__main__':
    main()
