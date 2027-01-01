#!/usr/bin/env python3
"""The companion app as one file.

mkapp.py OUT.pyz                 for Python 3.9 or newer on macOS, Windows and Linux
mkapp.py FOLDER --standalone     a program without Python, for this system only (needs PyInstaller)
"""
import argparse
import io
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import zipapp
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[1]


def boot_cards(images):
    """boot-cards.zip for app/companion/bootcards.py: the images that ps1-mmce-boot built, None without them."""
    folder = images / 'sd2psx-sd/MemoryCards/PS1/BOOT'
    if not (folder / 'BootCard.ini').is_file():
        return None
    out = io.BytesIO()
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
        for p in sorted(folder.iterdir()):
            if p.name.startswith('BootCard'):
                info = zipfile.ZipInfo(p.name, (2026, 1, 1, 0, 0, 0))   # the same input gives the same file
                info.compress_type = zipfile.ZIP_DEFLATED
                z.writestr(info, p.read_bytes())
    return out.getvalue()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('out', type=pathlib.Path)
    ap.add_argument('--sdk', type=pathlib.Path, default=ROOT.parent / 'ps1-mmce', help='ps1-mmce checkout')
    ap.add_argument('--launcher', type=pathlib.Path, default=ROOT / 'build/menu/mmce-launcher.exe')
    ap.add_argument('--boot-cards', type=pathlib.Path, default=ROOT.parent / 'ps1-mmce-boot/build/images',
                    help='the images folder of a ps1-mmce-boot build; the app works without')
    ap.add_argument('--standalone', action='store_true')
    a = ap.parse_args()
    if not a.launcher.is_file():
        sys.exit('%s is missing: build it first (make menu, or ./build.sh)' % a.launcher)
    with tempfile.TemporaryDirectory() as work:
        work = pathlib.Path(work)
        app = work / 'app'
        shutil.copytree(ROOT / 'app', app, ignore=shutil.ignore_patterns('__pycache__', '.DS_Store', 'tests', 'desktop'))
        for name in 'mmce_disc', 'psx_unpack', 'psx_raw', 'psx_boot':      # the image tool and what it finds programs with
            shutil.copy(a.sdk / 'tools' / (name + '.py'), app)
        for p in (a.launcher, ROOT / 'menu/assets/Barlow-Medium.ttf', ROOT / 'menu/assets/Barlow-SemiBold.ttf', ROOT / 'menu/assets/OFL.txt', ROOT / 'menu/assets/spleen-LICENSE.txt', ROOT / 'LICENSE', ROOT / 'VERSION'):
            shutil.copy(p, app / 'companion' / p.name)
        for name in 'loader-pc.bin', 'loader-pc.json', 'PV2PAYLD.BIN':      # the patcher for preparing games (preparing.py)
            shutil.copy(ROOT / 'launcher/build' / name, app / 'companion')
        cards = boot_cards(a.boot_cards)
        if cards:
            (app / 'companion/boot-cards.zip').write_bytes(cards)
            shutil.copy(ROOT / 'app/freepsxboot-LICENSE.txt', app / 'companion')
        else:
            print('%s has no boot cards: the app comes without them' % a.boot_cards)
        if not a.standalone:
            a.out.parent.mkdir(parents=True, exist_ok=True)
            zipapp.create_archive(app, a.out, '/usr/bin/env python3', compressed=True)
            print('%s: %d bytes' % (a.out, a.out.stat().st_size))
            return
        data = []
        for p in sorted((app / 'companion').iterdir()):
            if p.suffix != '.py':
                # PyInstaller puts what is in a folder into the destination: the folder page/ needs its own.
                to = 'companion/' + p.name if p.is_dir() else 'companion'
                data += ['--add-data', '%s%s%s' % (p, os.pathsep, to)]
        subprocess.run([sys.executable, '-m', 'PyInstaller', '--onefile', '--name', 'mmce-companion', '--distpath', str(a.out.resolve()), '--workpath', str(work / 'build'), '--specpath', str(work),
                        '--log-level', 'WARN', '--paths', str(app), *data, str(app / '__main__.py')], check=True)
        print(*sorted(a.out.iterdir()))


if __name__ == '__main__':
    main()
