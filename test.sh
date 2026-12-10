#!/bin/sh
set -eu
# Runs from the parent directory: ps1-mmce (and, for the disc client test,
# pcsx-redux) are checked out beside this repository, whatever its folder name.
P=$(basename "$(cd "$(dirname "$0")" && pwd)")
cd "$(dirname "$0")/.."
work=$(mktemp -d "${TMPDIR:-/tmp}/mmce-game-patcher-test.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM
# Optional game-based checks (no game data is part of the repository):
#   PV2_TEST_EXE    Crash Bandicoot 2 (PAL) boot EXE, SCES_009.67
#   PV2_PROFILE_DIR boot EXEs of tests/profiles (any file names; matched by SHA-256)
#   PV2_CORPUS      a directory of boot EXEs for the corpus-wide detector comparison
EXE=${PV2_TEST_EXE:-}
# libcd guest tables must be reproducible from the signatures and call rules.
# They and the profile check need the Psy-Q signature set, which is not part of
# the repository (PSYQ_SIGNATURES, default ~/.cache/ps1-sdk-indexer/...).
if [ -d "${PSYQ_SIGNATURES:-$HOME/.cache/ps1-sdk-indexer/psx_psyq_signatures}" ]; then
  cp $P/families/libcd_tables.inc "$work/libcd_tables.before"
  python3 $P/families/gen_libcd.py
  cmp "$work/libcd_tables.before" $P/families/libcd_tables.inc
  python3 $P/tools/check_profiles.py
else
  echo "signature table and profile checks skipped (no psx_psyq_signatures set)"
fi
python3 -m unittest discover -s $P/tests -p 'test_*.py' -v
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g $P/plan.c $P/tests/test_plan.c -o "$work/test_plan"
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I$P $P/crt0.c $P/tests/test_crt0.c -o "$work/test_crt0"
"$work/test_crt0"
"$work/test_plan"
# VSync idle-loop detector (hashed structure; tools/vsync_idle.py mirrors it).
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I$P $P/idle_detect.c $P/tests/test_idle_detect.c -o "$work/test_idle_detect"
"$work/test_idle_detect" synthetic
[ -n "$EXE" ] && "$work/test_idle_detect" "$EXE" | grep -q '"result": 1, "hook": "0x8004a88c"' && echo "idle detect game check passed"
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g $P/plan.c $P/diagnostic/guarded_commit.c $P/diagnostic/test_guarded_commit.c -o "$work/test_guarded_commit"
"$work/test_guarded_commit"
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g $P/libcd_detect.c $P/libcd_plan.c $P/plan.c $P/tests/libcd_plan_tool.c -o "$work/libcd_plan_tool"
[ -n "$EXE" ] && "$work/libcd_plan_tool" "$EXE"
python3 $P/payload/build.py --out "$work/payload" > /dev/null
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I"$work/payload" $P/payload_reloc.c $P/resident_place.c $P/tests/test_payload_reloc.c -o "$work/test_payload_reloc"
"$work/test_payload_reloc" $(for v in full stream; do printf '%s ' "$work/payload/$v/scatter-b.json" "$work/payload/$v/scatter-b.bin"; done)
# Disc extension: launcher client against the Redux MMCE device (needs pcsx-redux beside it).
if [ ! -f pcsx-redux/src/core/mmce.cc ]; then
  echo "disc client conformance skipped (no pcsx-redux checkout)"
  exit 0
fi
# Launcher disc adapters + the ps1-mmce reference library against the Redux MMCE device model.
for src in $P/launcher/mmce_disc.c ps1-mmce/src/mmce/mmce_fs.c ps1-mmce/src/mmce/mmce.c; do
  cc -std=c11 -c -g -fsanitize=address,undefined -Ips1-mmce/src "$src" -o "$work/$(basename "$src" .c).o"
done
cc -std=c11 -c -g -fsanitize=address,undefined -Ips1-mmce/src ps1-mmce/src/mmce/mmce_disc.c -o "$work/mmce_disc_sdk.o"
c++ -std=c++2b -g -fsanitize=address,undefined -Ipcsx-redux -Ipcsx-redux/src -I$P/launcher -Ips1-mmce/src $P/tests/test_disc_client.cc pcsx-redux/src/core/mmce.cc "$work/mmce_disc.o" "$work/mmce_fs.o" "$work/mmce_disc_sdk.o" "$work/mmce.o" -o "$work/test_disc_client"
"$work/test_disc_client"
