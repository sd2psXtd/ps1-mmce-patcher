#!/usr/bin/env python3
"""Corpus coverage of function-level libcd identification (investigation only).

Reads an index produced by boot_exe.py, deduplicates EXEs by SHA-256 and
reports, per EXE, which libcd API functions resolve to exactly one address.
"""
from __future__ import annotations

import argparse
import collections
import concurrent.futures
import json
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from boot_exe import exe_text  # noqa: E402
from libcd_scan import DEFAULT_SIGS, function_signatures, scan_functions  # noqa: E402

PV2 = pathlib.Path(__file__).resolve().parents[1]
ROOT = PV2.parent
# Mirrors the Crash 2 proof of concept's BASE_HOOKS (cd_debug/pos_to_lba optional).
CORE = ['CdInit', 'CdControl', 'CdControlF', 'CdSync', 'CdDataSync', 'CdIntToPos',
        'CdRead', 'CdReadSync']
INTERNAL = ['CD_sync', 'CD_ready', 'CD_cw', 'CD_init', 'CD_getsector', 'CD_datasync']
FEATURES = {
    'read_callback': ['CdReadCallback'],
    'ready_stream': ['CdReady', 'CdReadyCallback', 'CdGetSector', 'CdGetSector2', 'CdDataCallback'],
    'st_stream': ['StSetRing', 'StSetStream', 'StGetNext', 'CdRead2'],
    'search_file': ['CdSearchFile'],
    'read_file': ['CdReadFile', 'CdReadExec'],
    'cdda': ['CdPlay', 'CdMix', 'CdGetToc'],
}

_FS = None
_RULES = None


def _init():
    global _FS, _RULES
    _FS = function_signatures(DEFAULT_SIGS, {'LIBCD.LIB'})
    path = PV2 / 'families/libcd_call_rules.json'
    raw = json.loads(path.read_text()) if path.exists() else {}
    _RULES = {tuple(k.split('|')): [tuple(x) for x in v] for k, v in raw.items()}


def _scan(path):
    base, text = exe_text(pathlib.Path(path).read_bytes())
    acc, weak, hits = scan_functions(text, base, _FS, _RULES)
    versions = collections.Counter()
    for fs, addr in hits:
        if addr in acc.get(fs.name, ()):
            versions.update(fs.versions)
    return dict(accepted={k: v for k, v in acc.items()},
                weak={k: v for k, v in weak.items()},
                versions=dict(versions))


def classify(row):
    acc = row['accepted']
    unique = {n for n, a in acc.items() if len(a) == 1}
    dup = {n for n, a in acc.items() if len(a) > 1}
    core_ok = [n for n in CORE if n in unique]
    if not acc:
        status = 'no_libcd_match'
    elif len(core_ok) == len(CORE):
        status = 'core_resolved'
    else:
        status = 'core_partial'
    feats = sorted(f for f, names in FEATURES.items() if any(n in acc for n in names))
    return status, core_ok, sorted(dup), feats


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('corpus')
    ap.add_argument('--out', required=True)
    ap.add_argument('--jobs', type=int, default=8)
    args = ap.parse_args()
    corpus = pathlib.Path(args.corpus)
    index = json.loads((corpus / 'index.json').read_text())
    by_sha = collections.defaultdict(list)
    for archive, row in index.items():
        if 'sha256' in row:
            by_sha[row['sha256']].append(pathlib.Path(archive).stem)
    shas = sorted(by_sha)
    with concurrent.futures.ProcessPoolExecutor(args.jobs, initializer=_init) as pool:
        rows = dict(zip(shas, pool.map(_scan, [corpus / (s + '.exe') for s in shas], chunksize=4)))
    summary = collections.Counter()
    missing = collections.Counter()
    feature_count = collections.Counter()
    version_count = collections.Counter()
    report = {}
    for sha, row in rows.items():
        status, core_ok, dup, feats = classify(row)
        summary[status] += 1
        missing.update(n for n in CORE if n not in core_ok)
        feature_count.update(feats)
        if row['versions']:
            version_count[max(row['versions'], key=row['versions'].get)] += 1
        report[sha] = dict(titles=by_sha[sha], status=status, core_resolved=core_ok,
                           duplicates=dup, features=feats, **row)
    failures = sum(1 for r in index.values() if 'error' in r)
    out = dict(archives=len(index), extraction_failures=failures, unique_exes=len(shas),
               status=dict(summary), core_missing=dict(missing.most_common()),
               features=dict(feature_count.most_common()),
               dominant_version=dict(version_count.most_common()), exes=report)
    pathlib.Path(args.out).write_text(json.dumps(out, indent=1, sort_keys=True))
    print(json.dumps({k: v for k, v in out.items() if k != 'exes'}, indent=1))


if __name__ == '__main__':
    main()
