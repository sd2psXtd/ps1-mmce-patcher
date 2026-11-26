#!/usr/bin/env python3
"""Regression check: function-level SDK resolution must agree with every
hand-verified address in tests/profiles (investigation tooling). The game
EXEs are not part of the repository: PV2_TEST_EXE (one file), PV2_PROFILE_DIR
and PV2_CORPUS (directories) are searched for them; profiles without their EXE
are skipped."""
import hashlib, json, os, pathlib, sys
sys.path.insert(0, str(pathlib.Path(__file__).parent))
from libcd_scan import function_signatures, scan_functions, DEFAULT_SIGS
from boot_exe import exe_text
ROOT = pathlib.Path(__file__).resolve().parents[2]
API = {'cd_init':'CdInit','cd_control':'CdControl','cd_control_f':'CdControlF','cd_control_b':'CdControlB',
       'cd_sync':'CdSync','cd_data_sync':'CdDataSync','cd_lba_to_pos':'CdIntToPos','cd_pos_to_lba':'CdPosToInt',
       'cd_read':'CdRead','cd_read_sync':'CdReadSync','cd_debug':'CdSetDebug','cd_ready':'CdReady',
       'cd_read_callback':'CdReadCallback','cd_search_file':'CdSearchFile','cd_get_sector':'CdGetSector'}
PROFILES = ROOT / 'patcher_v2/tests/profiles'
def find_exe(sha):
    candidates = []
    if os.environ.get('PV2_TEST_EXE'):
        candidates.append(pathlib.Path(os.environ['PV2_TEST_EXE']))
    for var in ('PV2_PROFILE_DIR', 'PV2_CORPUS'):
        if os.environ.get(var):
            candidates += sorted(pathlib.Path(os.environ[var]).glob('*'))
    for q in candidates:
        if q.is_file() and q.stat().st_size < 3_000_000 and hashlib.sha256(q.read_bytes()).hexdigest() == sha:
            return q
def main():
    rules = json.loads((ROOT / 'patcher_v2/families/libcd_call_rules.json').read_text()) \
        if (ROOT / 'patcher_v2/families/libcd_call_rules.json').exists() else {}
    rules = {tuple(k.split('|')): [tuple(x) for x in v] for k, v in rules.items()}
    fs = function_signatures(DEFAULT_SIGS, {'LIBCD.LIB'})
    failed = 0
    for prof_path in sorted(PROFILES.glob('*.json')):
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
