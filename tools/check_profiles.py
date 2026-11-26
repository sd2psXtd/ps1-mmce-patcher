#!/usr/bin/env python3
"""Regression check: function-level SDK resolution must agree with every
hand-verified address in crash2-mmce/profiles (investigation tooling)."""
import glob, hashlib, json, pathlib, sys
sys.path.insert(0, str(pathlib.Path(__file__).parent))
from libcd_scan import function_signatures, scan_functions, DEFAULT_SIGS
from boot_exe import exe_text
ROOT = pathlib.Path(__file__).resolve().parents[2]
API = {'cd_init':'CdInit','cd_control':'CdControl','cd_control_f':'CdControlF','cd_control_b':'CdControlB',
       'cd_sync':'CdSync','cd_data_sync':'CdDataSync','cd_lba_to_pos':'CdIntToPos','cd_pos_to_lba':'CdPosToInt',
       'cd_read':'CdRead','cd_read_sync':'CdReadSync','cd_debug':'CdSetDebug','cd_ready':'CdReady',
       'cd_read_callback':'CdReadCallback','cd_search_file':'CdSearchFile','cd_get_sector':'CdGetSector'}
def find_exe(sha):
    for p in glob.glob(str(ROOT / 'crash2-mmce/**/*'), recursive=True):
        q = pathlib.Path(p)
        if q.is_file() and q.stat().st_size < 3_000_000 and hashlib.sha256(q.read_bytes()).hexdigest() == sha:
            return q
def main():
    rules = json.loads((ROOT / 'patcher_v2/families/libcd_call_rules.json').read_text()) \
        if (ROOT / 'patcher_v2/families/libcd_call_rules.json').exists() else {}
    rules = {tuple(k.split('|')): [tuple(x) for x in v] for k, v in rules.items()}
    fs = function_signatures(DEFAULT_SIGS, {'LIBCD.LIB'})
    failed = 0
    for prof_path in sorted((ROOT / 'crash2-mmce/profiles').glob('*.json')):
        prof = json.loads(prof_path.read_text())
        exe = find_exe(prof['executable_sha256'])
        if not exe:
            print(prof['id'], 'EXE not available'); continue
        base, text = exe_text(exe.read_bytes())
        acc, weak, _ = scan_functions(text, base, fs, rules)
        for a, f in prof['functions'].items():
            got = acc.get(API.get(f, '?'), [])
            status = 'ok' if got == [int(a, 16)] else ('UNRESOLVED' if not got else 'WRONG')
            failed += status == 'WRONG'
            if status != 'ok':
                print('%s %-14s profile=%s scan=%s %s' % (prof['id'], f, a, [hex(x) for x in got], status))
    print('wrong resolutions:', failed)
    return 1 if failed else 0
if __name__ == '__main__':
    sys.exit(main())
