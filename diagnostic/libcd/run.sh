#!/bin/sh
# Usage: run.sh BUILD_DIR  -> BUILD_DIR/report.bin, BUILD_DIR/redux.log
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
build=$(cd "$1" && pwd)
report=$(python3 -c "import json,sys;print('%08x'%json.load(open(sys.argv[1]))['symbols']['p3_report'])" "$build/build.json")
rm -f "$build/report.bin"
P3_REPORT=$report P3_OUT="$build/report.bin" "$root/pcsx-redux/pcsx-redux" -portable \
  -bios "$root/pcsx-redux/src/mips/openbios/openbios.bin" \
  -exe "$build/p3-libcd.exe" -run -stdout -no-kiosk -interpreter -no-debugger \
  -dofile "$here/monitor.lua" > "$build/redux.log" 2>&1 || true
test -s "$build/report.bin"
