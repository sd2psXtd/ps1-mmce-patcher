#!/usr/bin/env python3
"""Learn libcd objects missing from the public Psy-Q signature set.

Input: a reviewed name map for one reference EXE (kept OUTSIDE the repository,
it holds game addresses):

  {"exe": "/path/to/REF.EXE",
   "objects": [{"name": "SYS_31", "note": "...", "end": "8014177c",
                "slots": [["80141510", "CdReset"], ["80141530", "CdSync"], ...]}]}

Optional "names": {"80095104": "CD_init"} names functions outside the
learned objects, for call rules only. Optional "low": ["8005df9c"] lists
instructions whose low half is an address although their LUI stands on another
path (mask_classes() below follows straight code only; two programs with the
same build show them). Each slot runs to the next slot's address (the last to
"end"); a slot named null only ends the previous one (code between that is
left out). Output: the object in families/libcd_learned.json, read by
tools/libcd_scan.py and families/gen_libcd.py. The output holds no instruction
words and nothing the code can be rebuilt from:

  - a slot whose bytes match an SDK body of the same name is stored as a
    reference to that body (name + FunctionSig.key) at its object offset;
  - any other slot is stored as its length, per-word mask classes, anchor word
    index, 20-bit anchor key and 64-bit masked hash, and only if it has at
    least MIN_FIXED fixed words (a hash over fewer guessable instruction words
    could be inverted by search); a shorter slot is stored as name, offset
    and length only ("opaque"): it never matches by itself, and the detector
    accepts it only where placed members of the same object enclose it at
    their exact offsets, or, at an object's first or last slot, where its
    neighbour is placed and its call rules (JALs to named slots) hold.

Mask classes are inferred from the instructions, as an SDK object's
relocations would mask them: J/JAL targets (low 24 bits), LUI immediates and
the low 16 bits of an access or ADDIU/ORI through a LUI-based register or $gp.
Call rules (offset -> callee) are recorded for JALs to other named slots.

Use `learn_libcd.py MAP --check` first: it prints the slots and how each would
be stored without writing anything.
"""
import argparse
import collections
import json
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from boot_exe import exe_text  # noqa: E402
from libcd_scan import (DEFAULT_SIGS, LEARNED, anchor_key, body_hash,  # noqa: E402
                        function_signatures)

MIN_FIXED = 16
# A learned build's function whose behaviour differs from every SDK body of
# its name gets its own label (SDK name + '_' + build tag, e.g. CdRead2_95):
# it is hooked or kept on its own, the SDK name keeps its handling.
LEARNED_LABEL = re.compile(r'^[A-Za-z][A-Za-z0-9]*_[0-9]{2}[A-Z]?$')
NAMES = pathlib.Path(__file__).resolve().parents[1] / 'families/libcd_names.inc'


def mask_classes(ws):
    """Per-word mask class (0 fixed, 1 low 16, 2 low 24) by relocation shape."""
    based = set()   # registers holding a LUI-based address
    out = []
    for w in ws:
        op, rs, rt, rd = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        c = 0
        if op in (2, 3):
            c = 2
        elif op == 15:                       # lui
            c = 1
            based.add(rt)
            out.append(c)
            continue
        elif op in (9, 13):                  # addiu / ori
            src = rs in based
            if src or rs == 28:
                c = 1
            if src:
                based.add(rt)                # the full address, still a base
            else:
                based.discard(rt)
        elif op in (8, 10, 11, 12, 14):
            based.discard(rt)
        elif 32 <= op <= 46 or op in (49, 50, 51, 57, 58, 59):   # loads / stores
            if rs in based or rs == 28:
                c = 1
            if op < 40 or op in (49, 50, 51):  # loads write rt
                based.discard(rt)
        elif op == 0:
            funct = w & 63
            if funct in (32, 33, 37):          # add / addu / or keep a LUI base
                if rs in based or rt in based:
                    based.add(rd)
                else:
                    based.discard(rd)
            elif funct not in (8, 9, 12, 13, 24, 25, 26, 27, 17, 19):
                based.discard(rd)
        out.append(c)
    return out


def learn(spec, sdk):
    base, text = exe_text(pathlib.Path(spec['exe']).read_bytes())
    freq = collections.Counter(int.from_bytes(text[i:i + 4], 'little') for i in range(0, len(text) - 3, 4))
    names = {l.split('"')[1] for l in NAMES.read_text().splitlines() if '"' in l}
    by_name = collections.defaultdict(list)
    for fs in sdk:
        if fs.value is not None and fs.versions != ['learned']:
            by_name[fs.name].append(fs)
    low = {int(a, 16) for a in spec.get('low', [])}
    named = {int(a, 16): n for a, n in spec.get('names', {}).items()}   # address -> name, for call rules
    for obj in spec['objects']:
        for a, n in obj['slots']:
            if n:
                named[int(a, 16)] = n
    objects, report = [], []
    for obj in spec['objects']:
        slots = [(int(a, 16), n) for a, n in obj['slots']]
        start, end = slots[0][0], int(obj['end'], 16)
        out = []
        for k, (a, n) in enumerate(slots):
            if n is None:
                continue
            if n not in names and not LEARNED_LABEL.match(n):
                raise SystemExit('%s: unknown libcd name %s' % (obj['name'], n))
            b = slots[k + 1][0] if k + 1 < len(slots) else end
            pos = a - base
            body = text[pos:b - base]
            ws = [int.from_bytes(body[i:i + 4], 'little') for i in range(0, len(body), 4)]
            slot = dict(offset=a - start, name=n)
            sdk_hit = next((fs for fs in by_name[n] if fs.size == len(body) and fs.sig.matches_at(text, pos)), None)
            if sdk_hit:
                slot['sdk'] = sdk_hit.key
                report.append('  %08x %-22s %4dw  SDK body %s (%s)' % (a, n, len(ws), sdk_hit.key, '/'.join(sorted(sdk_hit.versions))))
                out.append(slot)
                continue
            cs = [1 if a + 4 * i in low else c for i, c in enumerate(mask_classes(ws))]
            fixed = [i for i, c in enumerate(cs) if c == 0]
            rules = []
            for i, w in enumerate(ws):
                if w >> 26 == 3:
                    t = ((a + 4 * i + 4) & 0xf0000000) | ((w & 0x03ffffff) << 2)
                    if t in named and t != a:
                        rules.append([4 * i, named[t]])
            if len(fixed) < MIN_FIXED:
                slot.update(words=len(ws), opaque=True)
                if rules:
                    slot['rules'] = rules
                report.append('  %08x %-22s %4dw  opaque (%d fixed words < %d: length only)' % (a, n, len(ws), len(fixed), MIN_FIXED))
                out.append(slot)
                continue
            anchor = min(fixed, key=lambda i: (freq[ws[i]], i))
            h = body_hash(ws, cs)
            slot.update(classes=''.join(map(str, cs)), anchor=anchor, anchor_key=anchor_key(ws[anchor]),
                        hash=['%08x' % h[0], '%08x' % h[1]])
            if rules:
                slot['rules'] = rules
            report.append('  %08x %-22s %4dw  learned, %d fixed, rules %s' % (a, n, len(ws), len(fixed), rules or '-'))
            out.append(slot)
        objects.append(dict(name=obj['name'], note=obj.get('note', ''), slots=out))
    return objects, report


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('map')
    ap.add_argument('--check', action='store_true', help='print, do not write')
    ap.add_argument('--out', default=str(LEARNED))
    a = ap.parse_args()
    spec = json.loads(pathlib.Path(a.map).read_text())
    sdk = function_signatures(DEFAULT_SIGS, {'LIBCD.LIB'})
    objects, report = learn(spec, sdk)
    print('\n'.join(report))
    if a.check:
        return
    out = pathlib.Path(a.out)
    data = json.loads(out.read_text()) if out.exists() else dict(
        comment='Generated by tools/learn_libcd.py: libcd objects learned from games, '
                'hash-only (no instruction words). See tools/learn_libcd.py.', objects=[])
    keep = [o for o in data['objects'] if o['name'] not in {x['name'] for x in objects}]
    data['objects'] = sorted(keep + objects, key=lambda o: o['name'])
    out.write_text(json.dumps(data, indent=1) + '\n')
    print('wrote', out)


if __name__ == '__main__':
    main()
