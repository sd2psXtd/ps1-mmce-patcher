#!/bin/sh
# release_files.sh ARTIFACTS OUT: the files of a release and its notes (OUT/../notes.md) from what the jobs
# of .github/workflows/build.yml made, one folder in ARTIFACTS for each.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
VERSION=$(cat "$ROOT/VERSION")
mkdir -p "$2"
FILES=$(CDPATH= cd -- "$1" && pwd)
OUT=$(CDPATH= cd -- "$2" && pwd)
only() {   # the one file that fits; a job that made none or two must not go unnoticed
    [ "$#" -eq 1 ] && [ -f "$1" ] || { echo "expected one file: $*" >&2; exit 1; }
    printf '%s' "$1"
}
cp "$FILES"/dist/* "$OUT/"
# Without spaces: GitHub changes them in the name of a file, and SHA256SUMS would not fit
cp "$(only "$FILES"/mmce-companion-desktop-windows/nsis/*.exe)" "$OUT/sd2psXtd-Companion-$VERSION-windows-setup.exe"
cp "$(only "$FILES"/mmce-companion-desktop-macos/dmg/*.dmg)" "$OUT/sd2psXtd-Companion-$VERSION-macos.dmg"
cp "$(only "$FILES"/mmce-companion-desktop-linux/deb/*.deb)" "$OUT/sd2psXtd-Companion-$VERSION-linux.deb"
for name in macos linux windows.exe; do
    cp "$(only "$FILES/mmce-companion-$name"/*)" "$OUT/mmce-companion-$name"
done
# What goes into the top folder of the SD card
CARD=$(mktemp -d)
cp -R "$FILES/boot-cards/sd2psx-sd/MemoryCards" "$CARD/"
cp "$FILES/dist/mmce-launcher.exe" "$CARD/BOOT.EXE"
mkdir "$CARD/licences"
cp "$ROOT/LICENSE" "$CARD/licences/LICENSE.txt"
cp "$ROOT/app/freepsxboot-LICENSE.txt" "$ROOT/menu/assets/spleen-LICENSE.txt" "$CARD/licences/"
[ "$(find "$CARD" -name 'BootCard-*.mcd' | wc -l)" -eq 22 ]
(cd "$CARD" && zip -qrX "$OUT/mmce-sd-card-$VERSION.zip" .)
(cd "$OUT" && rm -f SHA256SUMS && sha256sum -- * > SHA256SUMS)
{
    cat <<END
| File | |
|---|---|
| \`sd2psXtd-Companion-$VERSION-windows-setup.exe\` | the companion app for Windows 10 or newer |
| \`sd2psXtd-Companion-$VERSION-macos.dmg\` | the companion app for macOS (Apple silicon) |
| \`sd2psXtd-Companion-$VERSION-linux.deb\` | the companion app for Debian and Ubuntu |
| \`mmce-sd-card-$VERSION.zip\` | for the top folder of the SD card: the launcher as \`BOOT.EXE\` and the boot cards for all consoles |
| \`mmce-launcher.exe\` | only the launcher |
| \`mmce-companion.pyz\`, \`mmce-companion-*\` | the older app that opens in a browser, for other systems |
| \`mmce-game-patcher-core-$VERSION.zip\` | for programs that embed the patcher |

The companion app has the launcher and the boot cards inside. The first start of each game takes longer once after an update.

END
    awk '/^## /{n++} n==1' "$ROOT/CHANGELOG.md"
} > "$OUT/../notes.md"
