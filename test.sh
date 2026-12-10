#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d "${TMPDIR:-/tmp}/patcher-v2-test.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM
# Optional game-based checks (no game data is part of the repository):
#   PV2_TEST_EXE    Crash Bandicoot 2 (PAL) boot EXE, SCES_009.67
#   PV2_PROFILE_DIR boot EXEs of tests/profiles (any file names; matched by SHA-256)
#   PV2_CORPUS      a directory of boot EXEs for the corpus-wide detector comparison
EXE=${PV2_TEST_EXE:-}
# libcd guest tables must be reproducible from the signatures and call rules.
cp patcher_v2/families/libcd_tables.inc "$work/libcd_tables.before"
python3 patcher_v2/families/gen_libcd.py
cmp "$work/libcd_tables.before" patcher_v2/families/libcd_tables.inc
python3 patcher_v2/tools/check_profiles.py
python3 -m unittest discover -s patcher_v2/tests -p 'test_*.py' -v
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g patcher_v2/plan.c patcher_v2/tests/test_plan.c -o "$work/test_plan"
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Ipatcher_v2 patcher_v2/crt0.c patcher_v2/tests/test_crt0.c -o "$work/test_crt0"
"$work/test_crt0"
"$work/test_plan"
# VSync idle-loop detector (hashed structure; tools/vsync_idle.py mirrors it).
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g -Ipatcher_v2 patcher_v2/idle_detect.c patcher_v2/tests/test_idle_detect.c -o "$work/test_idle_detect"
"$work/test_idle_detect" synthetic
[ -n "$EXE" ] && "$work/test_idle_detect" "$EXE" | grep -q '"result": 1, "hook": "0x8004a88c"' && echo "idle detect game check passed"
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g patcher_v2/plan.c patcher_v2/diagnostic/guarded_commit.c patcher_v2/diagnostic/test_guarded_commit.c -o "$work/test_guarded_commit"
"$work/test_guarded_commit"
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g patcher_v2/libcd_detect.c patcher_v2/libcd_plan.c patcher_v2/plan.c patcher_v2/tests/libcd_plan_tool.c -o "$work/libcd_plan_tool"
[ -n "$EXE" ] && "$work/libcd_plan_tool" "$EXE"
python3 patcher_v2/payload/build.py --out "$work/payload" > /dev/null
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I"$work/payload" patcher_v2/payload_reloc.c patcher_v2/resident_place.c patcher_v2/tests/test_payload_reloc.c -o "$work/test_payload_reloc"
"$work/test_payload_reloc" $(for v in full stream; do printf '%s ' "$work/payload/$v/scatter-b.json" "$work/payload/$v/scatter-b.bin"; done)
# Disc extension: launcher client against the Redux MMCE device.
# Launcher disc adapters + the ps1-mmce reference library against the Redux MMCE device model.
for src in patcher_v2/launcher/mmce_disc.c ps1-mmce/src/mmce/mmce_fs.c ps1-mmce/src/mmce/mmce.c; do
  cc -std=c11 -c -g -fsanitize=address,undefined -Ips1-mmce/src "$src" -o "$work/$(basename "$src" .c).o"
done
cc -std=c11 -c -g -fsanitize=address,undefined -Ips1-mmce/src ps1-mmce/src/mmce/mmce_disc.c -o "$work/mmce_disc_sdk.o"
c++ -std=c++2b -g -fsanitize=address,undefined -Ipcsx-redux -Ipcsx-redux/src -Ipatcher_v2/launcher -Ips1-mmce/src patcher_v2/tests/test_disc_client.cc pcsx-redux/src/core/mmce.cc "$work/mmce_disc.o" "$work/mmce_fs.o" "$work/mmce_disc_sdk.o" "$work/mmce.o" -o "$work/test_disc_client"
"$work/test_disc_client"
