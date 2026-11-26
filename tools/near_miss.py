#!/usr/bin/env python3
"""For a named object signature, find the best partial match in an EXE and
print differing words (investigation only)."""
import sys, pathlib
sys.path.insert(0, str(pathlib.Path(__file__).parent))
from libcd_scan import load_signatures, DEFAULT_SIGS
from boot_exe import exe_text

def best(sig, text):
    # Try every 8-byte fixed window as anchor; score full masked comparison.
    v, m = sig.value, sig.mask
    seen, results = set(), []
    for a in range(0, sig.size - 8, 4):
        if m[a:a+8] != b'\xff'*8: continue
        start = 0
        while True:
            i = text.find(v[a:a+8], start)
            if i < 0: break
            start = i + 1
            pos = i - a
            if pos % 4 or pos < 0 or pos + sig.size > len(text) or pos in seen: continue
            seen.add(pos)
            bad = [o for o in range(0, sig.size, 4)
                   if any((text[pos+o+k] & m[o+k]) != v[o+k] for k in range(4))]
            results.append((len(bad), pos, bad))
    return min(results) if results else None

if __name__ == '__main__':
    exe, lib, obj = sys.argv[1], sys.argv[2], sys.argv[3]
    base, text = exe_text(pathlib.Path(exe).read_bytes())
    for s in load_signatures(DEFAULT_SIGS, {lib}):
        if s.obj != obj: continue
        r = best(s, text)
        if not r: print('/'.join(s.versions), 'no anchor'); continue
        n, pos, bad = r
        print('%-20s size=%5d at %08x differing words=%d first=%s' % ('/'.join(s.versions), s.size, base+pos, n, [hex(o) for o in bad[:8]]))
