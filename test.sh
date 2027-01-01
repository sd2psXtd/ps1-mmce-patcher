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
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I$P -I$P/launcher -Ips1-mmce/src $P/tests/test_burst_probe.c -o "$work/test_burst_probe"
"$work/test_burst_probe"
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g $P/launcher/core.c $P/tests/test_core.c -o "$work/test_core"
"$work/test_core"
# VSync idle-loop detector (hashed structure; tools/vsync_idle.py mirrors it).
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I$P $P/idle_detect.c $P/tests/test_idle_detect.c -o "$work/test_idle_detect"
"$work/test_idle_detect" synthetic
[ -n "$EXE" ] && "$work/test_idle_detect" "$EXE" | grep -q '"result": 1, "hook": "0x8004a88c"' && echo "idle detect game check passed"
# What the launcher derives from an image alone (tests/image_facts_tool.c: the same on real EXEs).
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I$P $P/libcd_detect.c $P/libcd_layout.c $P/crt0.c $P/idle_detect.c $P/tests/test_image_facts.c -o "$work/test_image_facts"
"$work/test_image_facts"
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I$P $P/tests/test_layout_rules.c -o "$work/test_layout_rules"
"$work/test_layout_rules"
cc -std=c11 -Wall -Wextra -Werror -I$P $P/image_facts.c $P/libcd_detect.c $P/libcd_layout.c $P/crt0.c $P/idle_detect.c $P/tests/image_facts_tool.c -o "$work/image_facts_tool"
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g $P/plan.c $P/diagnostic/guarded_commit.c $P/diagnostic/test_guarded_commit.c -o "$work/test_guarded_commit"
"$work/test_guarded_commit"
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g $P/libcd_detect.c $P/libcd_plan.c $P/plan.c $P/tests/libcd_plan_tool.c -o "$work/libcd_plan_tool"
[ -n "$EXE" ] && "$work/libcd_plan_tool" "$EXE"
python3 $P/payload/build.py --out "$work/payload" > /dev/null
# The test builds must go on compiling: nothing else notices if they do not (payload/tick_debug.h).
for d in "-DPV2_DEBUG -DPV2_DEBUG_MORE -DPV2_PEEK1=0x80010000" "-DPV2_DEBUG -DPV2_DBG_FIRE" "-DPV2_DBG_PAD -DPV2_DBG_MOVIE" "-DPV2_DBG_SOUND=2"; do
  PV2_PAYLOAD_DEFINES=$d python3 $P/payload/build.py --out "$work/payload-debug" > "$work/debug.log" 2>&1 || { tail -5 "$work/debug.log"; echo "payload with $d: FAILED"; exit 1; }
done
for v in full stream; do python3 $P/tests/test_peephole.py "$work/payload/$v/payload-llc.s" "$work/payload/$v/payload-lto.s"; done
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I"$work/payload" $P/payload_reloc.c $P/resident_place.c $P/tests/test_payload_reloc.c -o "$work/test_payload_reloc"
"$work/test_payload_reloc" "$work/payload/PV2PAYLD.BIN" $(for v in full stream; do printf '%s ' "$work/payload/$v/scatter-b.json" "$work/payload/$v/scatter-b.bin"; done)
# Placement of a corpus of modules (tests/module_room_tool.c): it must build, the figures are looked at by hand.
cc -std=c11 -Wall -Wextra -Werror -I$P -I"$work/payload" -DPV2_PAYLOAD_EXTERNAL $P/image_facts.c $P/libcd_detect.c $P/libcd_layout.c $P/crt0.c $P/idle_detect.c $P/payload_reloc.c $P/resident_place.c $P/tests/module_room_tool.c -o "$work/module_room_tool"
# The corpus tool must model exactly the libcd names the payload serves.
python3 - "$work/payload/payload.json" $P/tests/supported_names.h <<'PY'
import json, re, sys
hooks = set(json.load(open(sys.argv[1]))['variants']['stream']['hooks'])
model = set(re.findall(r'PV2_LIBCD_(\w+)', re.search(r'supported\[\] = \{(.*?)\};', open(sys.argv[2]).read(), re.S)[1]))
if hooks != model:
    raise SystemExit('tests/supported_names.h differs from the payload: %s' % sorted(hooks ^ model))
PY
cc -std=gnu99 -Wall -Wextra -Werror -Wno-pointer-to-int-cast -Wno-int-to-pointer-cast -fsanitize=address,undefined -g -I$P -I$P/payload -I$P/payload/libcd -Ips1-mmce/src $P/tests/test_disc_api.c -o "$work/test_disc_api"
"$work/test_disc_api"
# Sector streams of the payload against programs that take their sectors in different ways.
sed -e '/st_dma_match.h/d' -e 's/(volatile \(uint[0-9]*_t\) \*)0xbf80\([0-9a-f]*\)u/(volatile \1 *)io(0xbf80\2u)/g' $P/payload/v2_stream.c > "$work/stream_host.c"
cc -std=gnu99 -Wall -Wextra -Werror -Wno-int-to-pointer-cast -fsanitize=address,undefined -g -I"$work" -I$P -I$P/payload -I$P/payload/libcd -Ips1-mmce/src $P/tests/test_stream.c -o "$work/test_stream"
"$work/test_stream"
# The movie player's DMA start in code that the launcher never saw.
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g $P/tests/test_st_dma.c -o "$work/test_st_dma"
"$work/test_st_dma"
# Burst read path of the payload against a model of the device.
sed -n -e '/^enum { FS_READ_SECTORS_BURST/,/^}/p' -e '/^#define KEEP/p' -e '/^enum { FS_READ_NEXT_BURST/p' -e '/^static uint32_t burst_asked/p' -e '/^static .*int burst_pieces/,/^}/p' -e '/^int pv2_burst_step/,/^}/p' -e '/^int pv2_burst_last/,/^}/p' $P/payload/mmce_pipe.c | sed '/^int burst_rx(/d' > "$work/burst_step.inc"
sed -n -e '/^static uint32_t name_hash/,/^static int bios_a0/p' $P/payload/mmce_pipe.c | sed '$d' > "$work/read_pack.inc"
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I"$work" -I$P/payload $P/tests/test_burst_step.c -o "$work/test_burst_step"
"$work/test_burst_step"
# Where the VBlank tick may use the bus.
sed -n -e '/^static inline .*int cd_event_wait/,/^}/p' -e '/^static inline .*int game_code/,/^}/p' $P/payload/mmce_pipe.c > "$work/game_code.inc"
cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I"$work" $P/tests/test_game_code.c -o "$work/test_game_code"
"$work/test_game_code"
# What a module's record brings against what a program that returns looks for.
sed -n -e '/^static struct pv2_range free_range/,/^}/p' -e '/^static const char \*plan_segments/,/^}/p' -e '/^static void note_image/,/^}/p' $P/launcher/patch.c | sed 's/: &boot_image;/: 0;/' > "$work/segments.inc"
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I"$work" -I$P/payload $P/tests/test_segments.c -o "$work/test_segments"
"$work/test_segments"
# Sony's movie library, which stays: its pointers and the place of a frame.
sed -n -e '/^int movie_library/,/^}/p' $P/launcher/patch.c > "$work/movie_library.inc"
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I"$work" $P/plan.c $P/tests/test_movie_library.c -o "$work/test_movie_library"
"$work/test_movie_library"
sed -n -e '/^static void add_run/,/^}/p' -e '/^static int run_conflict/,/^}/p' -e '/^static int runs_fit/,/^}/p' -e '/^static int make_runs/,/^}/p' $P/launcher/pack.c > "$work/pack_runs.inc"
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I"$work" $P/tests/test_pack_runs.c -o "$work/test_pack_runs"
"$work/test_pack_runs"
# The CRC-32 that a program keeps of its text.
sed -n -e '/^static uint32_t crc_poly/p' -e '/^static uint32_t crc_step/,/^}/p' -e '/^static .*crc_words/,/^}/p' -e '/^static uint32_t crc_behind/,/^}/p' $P/launcher/pack.c > "$work/program_crc.inc"
cc -std=c11 -Wall -Wextra -Werror -Wno-parentheses -fsanitize=address,undefined -g -I"$work" $P/tests/test_program_crc.c -o "$work/test_program_crc"
"$work/test_program_crc"
# Sums of a program that are kept outside it.
sed -n -e '/^#define WORD_SUM/,/^enum { SPARE_WORD/p' -e '/^static struct extent boot_file/p' -e '/^static uint8_t \*program_sector/,/^}/p' -e '/^static .*uint32_t byte_sum/,/^}/p' $P/launcher/pack.c > "$work/program_sum.inc"
sed -n -e '/^static .*uint32_t file_sum/,/^}/p' -e '/^static .*uint32_t sum_elsewhere/,/^}/p' -e '/^static .*void renew(/,/^}/p' $P/launcher/pack.c >> "$work/program_sum.inc"
cc -std=c11 -Wall -Wextra -Werror -Wno-parentheses -fsanitize=address,undefined -g -I"$work" $P/tests/test_program_sum.c -o "$work/test_program_sum"
"$work/test_program_sum"
# File read path and the ABORT it may owe, against a model of the card.
sed -n -e '/^static mmce_fs_read_state_t pending;/,/^static uint32_t pending_delivered/p' -e '/^int pv2_file_step/,/^}/p' $P/payload/mmce_pipe.c > "$work/file_step.inc"
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I"$work" $P/tests/test_file_step.c -o "$work/test_file_step"
"$work/test_file_step"
# Drive commands that have to do with no stream.
{ echo '#ifdef MMCE_STREAM'; sed -n -e '/^static uint8_t drive_status/,/^}/p' -e '/^void cd_make_status/,/^}/p' $P/payload/libcd/hooks.c; echo '#define status cd_make_status'; sed -n '/^#define CD_FAILED/p' $P/payload/libcd/hooks.h; sed -n -e '/^static int control_impl/,/^}/p' -e '/^int cd_sync/,/^}/p' $P/payload/libcd/hooks.c; sed -n '/^int pv2_read_mode/,/^}/p' $P/payload/v2_sdk.c; } > "$work/commands.inc"
cc -std=gnu99 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I"$work" $P/tests/test_commands.c -o "$work/test_commands"
"$work/test_commands"
# The lid and the next disc of a playlist, against a model of the CD controller and of the card.
sed -n -e '/^enum { FS_CHANGE_DISC/,/^static struct .* lid;/p' -e '/^static .*void change_disc/,/^}/p' -e '/^void pv2_change_tick/,/^}/p' $P/payload/mmce_pipe.c | sed -e 's/(volatile uint8_t \*)(uintptr_t)0xbf801800u/cd_regs(0xbf801800u)/' > "$work/change_disc.inc"
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I"$work" -I$P/payload $P/tests/test_change_disc.c -o "$work/test_change_disc"
"$work/test_change_disc"
# Disc extension: launcher client against the Redux MMCE device (needs pcsx-redux beside it).
if [ ! -f pcsx-redux/src/core/mmce.cc ]; then
  echo "disc client conformance skipped (no pcsx-redux checkout)"
  exit 0
fi
# Launcher disc adapters + the ps1-mmce reference library against the Redux MMCE device model.
for src in $P/launcher/mmce_disc.c ps1-mmce/src/mmce/mmce_fs.c ps1-mmce/src/mmce/mmce.c; do
  cc -std=c11 -c -g -fsanitize=address,undefined -I$P -Ips1-mmce/src "$src" -o "$work/$(basename "$src" .c).o"
done
cc -std=c11 -c -g -fsanitize=address,undefined -Ips1-mmce/src ps1-mmce/src/mmce/mmce_disc.c -o "$work/mmce_disc_sdk.o"
c++ -std=c++2b -g -fsanitize=address,undefined -Ipcsx-redux -Ipcsx-redux/src -iquote $P -I$P/launcher -Ips1-mmce/src $P/tests/test_disc_client.cc pcsx-redux/src/core/mmce.cc "$work/mmce_disc.o" "$work/mmce_fs.o" "$work/mmce_disc_sdk.o" "$work/mmce.o" -o "$work/test_disc_client"
"$work/test_disc_client"
