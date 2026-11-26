#!/usr/bin/env python3
"""Verify a guest p3_report against independently computed host facts.

The host supplies nothing to the guest. It checks that the guest hashed the
same original text, that its addresses equal the reference scanner's (and the
hand-verified profile where one exists), that the before-words equal the
original EXE, that the committed words are exactly J stub / NOP, and that
every redirected entry returned its stub marker when called.
"""
import hashlib
import json
import pathlib
import struct
import sys

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'patcher_v2/tools'))
from boot_exe import exe_text  # noqa: E402
from libcd_scan import DEFAULT_SIGS, function_signatures, scan_functions  # noqa: E402
import check_profiles  # noqa: E402

NAMES = [l.split('"')[1] for l in (ROOT / 'patcher_v2/families/libcd_names.inc').read_text().splitlines()
         if '"' in l]
HEADER = 14
HOOKS = 8


def parse(raw):
    words = struct.unpack_from('<%dI' % (HEADER + HOOKS * 8), raw)
    head = dict(zip(['magic', 'version', 'done', 'detect_status', 'hit_count', 'accepted_count',
                     'game_base', 'game_bytes', 'plan_status', 'plan_detail', 'commit_status',
                     'cache_flush_count', 'irq_restore_count', 'hook_count'], words[:HEADER]))
    hooks = []
    for i in range(HOOKS):
        w = words[HEADER + 8 * i: HEADER + 8 * i + 8]
        hooks.append(dict(zip(['name', 'count', 'address', 'before0', 'before1', 'after0', 'after1',
                               'call_result'], w)))
    head['sha256'] = raw[(HEADER + HOOKS * 8) * 4:(HEADER + HOOKS * 8) * 4 + 32].hex()
    return head, hooks


def verify(build_dir):
    build = pathlib.Path(build_dir)
    meta = json.loads((build / 'build.json').read_text())
    head, hooks = parse((build / 'report.bin').read_bytes())
    exe = pathlib.Path(meta['source_exe']).read_bytes()
    base, text = exe_text(exe)
    text = text[:len(text) & ~3]
    errors = []

    def expect(what, got, want):
        if got != want:
            errors.append('%s: got %r want %r' % (what, got, want))
    expect('magic', head['magic'], 0x434c3350)
    expect('done', head['done'], 0x454e4f44)
    expect('game_base', head['game_base'], base)
    expect('game sha256 (guest-computed)', head['sha256'], hashlib.sha256(text).hexdigest())
    expect('detect_status', head['detect_status'], 0)
    rules_raw = json.loads((ROOT / 'patcher_v2/families/libcd_call_rules.json').read_text())
    rules = {tuple(k.split('|')): [tuple(x) for x in v] for k, v in rules_raw.items()}
    acc, _, _ = scan_functions(text, base, function_signatures(DEFAULT_SIGS, {'LIBCD.LIB'}), rules)
    profile = None
    sha = hashlib.sha256(exe).hexdigest()
    for p in (ROOT / 'patcher_v2/tests/profiles').glob('*.json'):
        prof = json.loads(p.read_text())
        if prof['executable_sha256'] == sha:
            profile = {check_profiles.API[f]: int(a, 16) for a, f in prof['functions'].items()}
    stubs = meta['symbols']['p3_stubs']
    rows, gaps = [], []
    for i, h in enumerate(hooks):
        name = NAMES[h['name']]
        host = acc.get(name, [])
        host_count = 0xffffffff if ('!' + name) in acc else len(host)
        expect(name + ' count', h['count'], host_count)
        if len(host) == 1:
            expect(name + ' address vs reference scanner', h['address'], host[0])
        if profile and name in profile:
            if h['count'] == 1:
                expect(name + ' address vs hand-verified profile', h['address'], profile[name])
            else:
                gaps.append(name + ' unresolved on guest; profile has %#x (coverage gap, fail closed)'
                            % profile[name])
        off = h['address'] - base
        if 0 <= off <= len(text) - 8:
            expect(name + ' before words', (h['before0'], h['before1']), struct.unpack_from('<II', text, off))
        if head['commit_status'] == 0:
            expect(name + ' after0', h['after0'], 0x08000000 | (((stubs + 16 * i) >> 2) & 0x3ffffff))
            expect(name + ' after1', h['after1'], 0)
            expect(name + ' call result', h['call_result'], 0xc0de0000 | i)
        rows.append('%-12s %08x  %08x %08x -> %08x %08x  call=%08x' % (
            name, h['address'], h['before0'], h['before1'], h['after0'], h['after1'], h['call_result']))
    if head['plan_status'] == 0:
        expect('commit_status', head['commit_status'], 0)
        expect('cache_flush_count', head['cache_flush_count'], 1)
        expect('irq_restore_count', head['irq_restore_count'], 1)
    summary = dict(source=meta['source_exe'], exe_sha256=sha, profile=bool(profile),
                   plan_status=head['plan_status'], plan_detail=head['plan_detail'],
                   commit_status=head['commit_status'], hits=head['hit_count'],
                   accepted=head['accepted_count'], coverage_gaps=gaps, errors=errors)
    return summary, rows


def main():
    summary, rows = verify(sys.argv[1])
    print('\n'.join(rows))
    print(json.dumps(summary, indent=1))
    return 1 if summary['errors'] else 0


if __name__ == '__main__':
    sys.exit(main())
