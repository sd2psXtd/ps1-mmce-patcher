#!/usr/bin/env python3
"""Learn J/JAL relations of short libcd functions from unambiguous matches.

For every function signature with fewer fixed words than an anchor, collect,
in EXEs where that function was accepted by contiguous-object evidence and is
unique, the names of uniquely resolved functions its direct J/JAL targets
reach. A rule (offset -> callee name) is emitted only when observed in at
least --min EXEs with no contradicting observation. Output is a reviewed,
game-independent family fact ("CdSync calls CD_sync"), not addresses.
"""
import argparse, collections, concurrent.futures, json, pathlib, sys
sys.path.insert(0, str(pathlib.Path(__file__).parent))
from boot_exe import exe_text
from libcd_scan import DEFAULT_SIGS, MIN_STANDALONE_FIXED_WORDS, function_signatures, scan_functions, _calls

_FS = None
def _init():
    global _FS
    _FS = function_signatures(DEFAULT_SIGS, {'LIBCD.LIB'})

def _observe(path):
    base, text = exe_text(pathlib.Path(path).read_bytes())
    acc, _, hits = scan_functions(text, base, _FS, None)
    by_addr = {a[0]: n for n, a in acc.items() if len(a) == 1}
    obs = []
    for fs, addr in hits:
        if fs.fixed_words >= MIN_STANDALONE_FIXED_WORDS or acc.get(fs.name) != [addr]:
            continue
        calls = [(o, by_addr.get(t)) for o, t in _calls(text, base, addr, fs.size)]
        obs.append((fs.name, fs.key, calls))
    return obs

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('corpus'); ap.add_argument('--out', required=True)
    ap.add_argument('--min', type=int, default=3); ap.add_argument('--jobs', type=int, default=8)
    a = ap.parse_args()
    corpus = pathlib.Path(a.corpus)
    index = json.loads((corpus / 'index.json').read_text())
    shas = sorted({r['sha256'] for r in index.values() if 'sha256' in r})
    seen = collections.defaultdict(collections.Counter)
    with concurrent.futures.ProcessPoolExecutor(a.jobs, initializer=_init) as pool:
        for obs in pool.map(_observe, [corpus / (s + '.exe') for s in shas], chunksize=4):
            for name, key, calls in obs:
                seen[(name, key)][tuple(calls)] += 1
    rules, rejected = {}, {}
    for (name, key), variants in sorted(seen.items()):
        # Per call offset, the set of resolved callee names. None means the
        # callee was not uniquely resolved in that EXE: unknown, not conflict.
        offsets = {tuple(o for o, _ in calls) for calls in variants}
        if len(offsets) != 1:
            rejected['%s|%s' % (name, key)] = 'call layout differs'
            continue
        names = collections.defaultdict(collections.Counter)
        for calls, count in variants.items():
            for o, t in calls:
                if t is not None:
                    names[o][t] += count
        if not names:
            continue
        # A callee must account for >= 90% of observations at its offset.
        # Minority observations are what the guest's conflict check rejects.
        if any(c.most_common(1)[0][1] < 0.9 * sum(c.values()) for c in names.values()):
            rejected['%s|%s' % (name, key)] = {o: dict(c) for o, c in names.items()}
            continue
        if any(sum(c.values()) < a.min for c in names.values()):
            continue
        rules['%s|%s' % (name, key)] = [[o, c.most_common(1)[0][0]] for o, c in sorted(names.items())]
    pathlib.Path(a.out).write_text(json.dumps(rules, indent=1, sort_keys=True) + '\n')
    print('rules', len(rules), 'contradicted', len(rejected))
    for k, v in list(rejected.items())[:10]:
        print(' contradicted', k, v)

if __name__ == '__main__':
    main()
