#!/usr/bin/env python3
"""Locate Psy-Q library objects in PS-X EXEs using the psx_psyq_signatures set.

Investigation tooling: shows which SDK object variants a corpus uses and where
public API labels resolve. The guest detector uses a generated, compact subset;
this script is not a runtime prerequisite and emits no per-game patch data
for the PS1.
"""
from __future__ import annotations

import argparse
import collections
import itertools
import copy
import json
import os
import pathlib
import struct
import sys

# The signature set stays outside the repository (PSYQ_SIGNATURES overrides the path).
DEFAULT_SIGS = pathlib.Path(os.environ.get('PSYQ_SIGNATURES', pathlib.Path.home() / '.cache/ps1-sdk-indexer/psx_psyq_signatures'))


def parse_sig(text):
    toks = text.split()
    value = bytes(0 if t == '??' else int(t, 16) for t in toks)
    mask = bytes(0 if t == '??' else 0xff for t in toks)
    return value, mask


class Signature:
    def __init__(self, lib, obj, sig, labels, versions):
        self.lib, self.obj = lib, obj
        self.value, self.mask = parse_sig(sig)
        self.labels = labels
        self.versions = versions
        # Longest fully-fixed run, used as a search anchor.
        best, start = (0, 0), None
        for i, m in enumerate(self.mask + b'\0'):
            if m == 0xff and start is None:
                start = i
            elif m != 0xff and start is not None:
                if i - start > best[1] - best[0]:
                    best = (start, i)
                start = None
        self.anchor = best

    @property
    def size(self):
        return len(self.value)

    def matches_at(self, data, pos):
        if pos < 0 or pos + self.size > len(data):
            return False
        chunk = data[pos:pos + self.size]
        v, m = self.value, self.mask
        # Compare whole words via int arithmetic for speed.
        a = int.from_bytes(chunk, 'little')
        return a & int.from_bytes(m, 'little') == int.from_bytes(v, 'little')

    def find_all(self, data):
        a0, a1 = self.anchor
        if a1 - a0 < 4:
            return []
        needle = self.value[a0:a1]
        hits, start = [], 0
        while True:
            i = data.find(needle, start)
            if i < 0:
                return hits
            pos = i - a0
            if pos % 4 == 0 and self.matches_at(data, pos):
                hits.append(pos)
            start = i + 1


def load_signatures(root, libs):
    by_key = {}
    for f in sorted(pathlib.Path(root).glob('*/*.json')):
        lib = f.name[:-5]
        if libs and lib not in libs:
            continue
        version = f.parent.name
        for obj in json.loads(f.read_text()):
            if 'sig' not in obj:
                continue
            labels = tuple((l['name'], l['offset']) for l in obj.get('labels', [])
                           if not l['name'].startswith(('loc_', 'text_')))
            key = (lib, obj['name'], obj['sig'])
            if key in by_key:
                by_key[key].versions.append(version)
            else:
                by_key[key] = Signature(lib, obj['name'], obj['sig'], labels, [version])
    return list(by_key.values())


def scan(text, base, sigs):
    found = []
    for s in sigs:
        for pos in s.find_all(text):
            found.append(dict(lib=s.lib, obj=s.obj, versions=s.versions, address=base + pos,
                              size=s.size,
                              labels={n: base + pos + o for n, o in s.labels}))
    return resolve(found)


def resolve(found):
    """Keep the most specific match per address range: a longer signature
    containing a shorter one wins, as do identical ranges (version union)."""
    found.sort(key=lambda r: (-r['size'], r['address']))
    kept = []
    for r in found:
        lo, hi = r['address'], r['address'] + r['size']
        if any(k['address'] <= lo and hi <= k['address'] + k['size'] and k is not r
               and (k['size'] > r['size'] or k['obj'] == r['obj']) for k in kept):
            same = [k for k in kept if (k['address'], k['size'], k['obj']) == (lo, r['size'], r['obj'])]
            for k in same:
                k['versions'] = sorted(set(k['versions']) | set(r['versions']))
            continue
        kept.append(r)
    kept.sort(key=lambda r: r['address'])
    return kept


def labels_of(matches):
    labels = collections.defaultdict(set)
    for m in matches:
        for n, a in m['labels'].items():
            labels[n].add(a)
    return {n: sorted(a) for n, a in labels.items()}


def main():
    sys.path.insert(0, str(pathlib.Path(__file__).parent))
    from boot_exe import exe_text
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('exes', nargs='+')
    ap.add_argument('--sigs', default=str(DEFAULT_SIGS))
    ap.add_argument('--lib', action='append', default=['LIBCD.LIB'])
    args = ap.parse_args()
    sigs = load_signatures(args.sigs, set(args.lib))
    for path in args.exes:
        base, text = exe_text(pathlib.Path(path).read_bytes())
        matches = scan(text, base, sigs)
        print(path)
        for m in matches:
            names = ','.join(sorted(m['labels']))[:90]
            print('  %08x %5d %-12s %-24s %s' % (m['address'], m['size'], m['obj'],
                                               '/'.join(m['versions'])[:24], names))


if __name__ == '__main__':
    main()


# ---------------------------------------------------------------------------
# Function-level matching. Object signatures are split at symbol labels so a
# variant object whose other functions changed still yields the identical
# functions. Each function signature records its object context so neighbours
# can corroborate short or ambiguous matches.

class FunctionSig:
    def __init__(self, lib, obj, name, value, mask, obj_offset, obj_key, versions):
        self.lib, self.obj, self.name = lib, obj, name
        self.value, self.mask = value, mask
        self.obj_offset, self.obj_key = obj_offset, obj_key
        self.versions = versions
        import hashlib
        self.key = hashlib.sha1(value + mask).hexdigest()[:12]
        self.fixed_words = sum(1 for i in range(0, len(mask), 4) if mask[i:i + 4] == b'\xff' * 4)
        sig = Signature.__new__(Signature)
        sig.value, sig.mask = value, mask
        best, start = (0, 0), None
        for i, m in enumerate(mask + b'\0'):
            if m == 0xff and start is None:
                start = i
            elif m != 0xff and start is not None:
                if i - start > best[1] - best[0]:
                    best = (start, i)
                start = None
        sig.anchor = best
        self.sig = sig

    @property
    def size(self):
        return len(self.value)


OBJECT_LAYOUT = {}  # obj_key -> sorted [(offset, name)] of its functions

# Static functions without a symbol in some signature versions, reviewed by
# hand: (lib, labelled function, its signature bytes) -> [(offset from that
# label, name)]. Each split point must follow a fixed "jr ra" and its delay slot.
# Psy-Q 4.1-4.7 C_011.OBJ: StCdInterrupt is followed by the static
# mem2mem / dma_execute (named in 2.6-4.0), which the stream payload hooks.
# Psy-Q 4.1-4.7 EVENT.OBJ: CdInit's statics carry only text_ labels, so the
# whole object was one CdInit body and games that link its functions in
# another order never matched it (then the static calling CD_init/CD_initvol
# looked like game code). 4.3-4.7 add a static that runs CD_init, then
# CD_initvol (cd_init_reset, our name); the default callbacks follow as in 4.0.
STATIC_LABELS = {
    ('LIBCD.LIB', 'StCdInterrupt', 2800): [(583 * 4, 'mem2mem'), (594 * 4, 'dma_execute')],
    ('LIBCD.LIB', 'CdInit', 256): [(132, 'def_cbsync'), (172, 'def_cbready'), (212, 'def_cbread')],
    ('LIBCD.LIB', 'CdInit', 336): [(144, 'cd_init_reset'), (204, 'def_cbsync'), (244, 'def_cbready'),
                                   (284, 'def_cbread')],
    # Psy-Q 4.1-4.7 BIOS.OBJ / BIOS_1.OBJ end with a static (text_1688 /
    # text_1690 / text_14A4) that calls getintr, glued to the 3-word
    # CD_set_test_parmnum. 36 EXEs (1999-2000 US demo menus, Digimon World DE,
    # Donald Duck) link it right after the getintr block instead.
    ('LIBCD.LIB', 'CD_set_test_parmnum', 228): [(12, 'cd_bios_tail')],
    ('LIBCD.LIB', 'CD_set_test_parmnum', 232): [(12, 'cd_bios_tail')],
    ('LIBCD.LIB', 'CD_set_test_parmnum', 236): [(12, 'cd_bios_tail')],
}
# Split functions whose unsplit body stays as well, as an alternative body of
# the same name: it remains a placement anchor (Road Rash: Jailbreak finds
# CdInit only through it, its CD_init is not detected for the call rules).
# Where both match, the detector keeps the shorter length.
# Of these, the split-off head (3-word CD_set_test_parmnum, one fixed word)
# is not emitted alone: it would match nearly everywhere.
STATIC_WHOLE_ONLY_HEAD = {('LIBCD.LIB', 'CD_set_test_parmnum', 228), ('LIBCD.LIB', 'CD_set_test_parmnum', 232),
                          ('LIBCD.LIB', 'CD_set_test_parmnum', 236)}
STATIC_KEEP_WHOLE = {('LIBCD.LIB', 'CdInit', 256), ('LIBCD.LIB', 'CdInit', 336),
                     ('LIBCD.LIB', 'CD_set_test_parmnum', 228), ('LIBCD.LIB', 'CD_set_test_parmnum', 232),
                     ('LIBCD.LIB', 'CD_set_test_parmnum', 236)}
# Patched library builds shipped in many games, reviewed by hand against the
# SDK signature: (lib, object, function, its signature bytes, object sig
# bytes) -> word offsets (from the function) to wildcard in an additional
# variant body; the unpatched body stays. Psy-Q 3.3/3.4 ISO9660.OBJ
# CdSearchFile: 94 titles (1995: Gex, Air Combat, NBA Jam TE, ...) carry a
# build whose CD_newmedia failure branch loops back ("beqz v0, retry; nop")
# instead of returning 0 ("beqz v0, out; move v0, zero"); all other 640
# words of the object are identical.
MASK_VARIANTS = {
    ('LIBCD.LIB', 'ISO9660.OBJ', 'CdSearchFile', 744, 2568): [68, 72],
}
# Psy-Q 4.1-4.5 BIOS.OBJ starts with the static getintr (labelled at 0 in
# 3.3-4.0), only "loc_0" there: (lib, object, its first named label) -> name.
STATIC_OBJECT_START = {
    ('LIBCD.LIB', 'BIOS.OBJ', 'CD_sync'): 'getintr',
}


def _static_labels(lib, value, mask, labels):
    extra = []
    for i, (off, name) in enumerate(labels):
        end = labels[i + 1][0] if i + 1 < len(labels) else len(value)
        for rel, sub in STATIC_LABELS.get((lib, name, end - off), []):
            p = off + rel
            if (value[p - 8:p - 4] != b'\x08\x00\xe0\x03' or mask[p - 8:p - 4] != b'\xff' * 4):
                raise ValueError('static label %s: no fixed jr ra before +%#x' % (sub, rel))
            extra.append((p, sub))
    return sorted(set(labels) | set(extra))


def function_signatures(root, libs):
    """Split each distinct object signature at its labelled symbols."""
    out = {}
    for f in sorted(pathlib.Path(root).glob('*/*.json')):
        lib = f.name[:-5]
        if libs and lib not in libs:
            continue
        version = f.parent.name
        for obj in json.loads(f.read_text()):
            value, mask = parse_sig(obj['sig'])
            labels = sorted({(l['offset'], l['name']) for l in obj['labels']
                             if not l['name'].startswith(('loc_', 'text_'))})
            start = STATIC_OBJECT_START.get((lib, obj['name'], labels[0][1] if labels else ''))
            if start and labels[0][0] > 0 and any(l['offset'] == 0 and l['name'] == 'loc_0' for l in obj['labels']):
                labels = [(0, start)] + labels
            whole = []
            for i, (off, name) in enumerate(labels):
                end = labels[i + 1][0] if i + 1 < len(labels) else len(value)
                if (lib, name, end - off) in STATIC_KEEP_WHOLE:
                    whole.append((off, name, end))
            labels = _static_labels(lib, value, mask, labels)
            obj_key = (lib, obj['name'], obj['sig'])
            OBJECT_LAYOUT[obj_key] = sorted([(off, name) for off, name in labels] +
                                            [(off, name) for off, name, _ in whole])
            spans = [(off, name, labels[i + 1][0] if i + 1 < len(labels) else len(value))
                     for i, (off, name) in enumerate(labels)]
            # A head too small to be its own body stays only inside the whole one.
            heads = {(off, name) for off, name, end in whole
                     if (lib, name, end - off) in STATIC_WHOLE_ONLY_HEAD}
            spans = [x for x in spans if (x[0], x[1]) not in heads] + whole
            OBJECT_LAYOUT[obj_key] = sorted([(off, name) for off, name, _ in spans])
            bodies = []
            for off, name, end in spans:
                if end <= off or off % 4:
                    continue
                bodies.append((off, name, value[off:end], mask[off:end]))
                wild = MASK_VARIANTS.get((lib, obj['name'], name, end - off, len(value)))
                if wild:
                    vm = bytearray(mask[off:end])
                    for rel in wild:
                        vm[rel:rel + 4] = b'\0' * 4
                    vv = bytes(a & b for a, b in zip(value[off:end], vm))
                    bodies.append((off, name, vv, bytes(vm)))
            for off, name, bv, bm in bodies:
                key = (lib, obj['name'], name, bv, bm, off)
                if key in out:
                    if version not in out[key].versions:
                        out[key].versions.append(version)
                    out[key].obj_keys.add(obj_key)
                else:
                    fs = FunctionSig(lib, obj['name'], name, bv, bm, off, obj_key, [version])
                    fs.obj_keys = {obj_key}
                    out[key] = fs
    result = list(out.values())
    if not libs or 'LIBCD.LIB' in libs:
        result += learned_signatures(result)
    return result


# ---------------------------------------------------------------------------
# Learned objects (families/libcd_learned.json, written by learn_libcd.py):
# libcd builds missing from the public signature set, learned from games and
# stored without instruction words. A slot is either an SDK function body
# (by name and FunctionSig.key) placed at a new object offset, or a learned
# body given only as its length, per-word mask classes, anchor word index,
# 20-bit anchor key and 64-bit masked hash (families/gen_libcd.py).

LEARNED = pathlib.Path(__file__).resolve().parents[1] / 'families/libcd_learned.json'
CLASS_MASK = (0xffffffff, 0xffff0000, 0xff000000, 0)


def anchor_key(w):
    """20-bit anchor key (families/gen_libcd.py, libcd_detect.c)."""
    return ((w * 0x9E3779B1) & 0xffffffff) >> 12


def body_hash(words, classes):
    """64-bit masked body hash (families/gen_libcd.py, libcd_detect.c)."""
    h1, h2 = 0x811c9dc5, 0x9747b28c
    for w, c in zip(words, classes):
        m = w & CLASS_MASK[c]
        for k in range(4):
            h1 = ((h1 ^ ((m >> (8 * k)) & 0xff)) * 0x01000193) & 0xffffffff
        h2 = (h2 ^ m) & 0xffffffff
        h2 = (h2 * 0x5bd1e995) & 0xffffffff
        h2 ^= h2 >> 15
    return h1, h2


_KEY_INDEX = [None, None]   # (data, {anchor key: [word offsets]}) of the last image


def _key_index(data):
    """Word offsets by 20-bit anchor key, built once per image for all hash-only bodies."""
    if _KEY_INDEX[0] is not data:
        import array
        words = array.array('I', bytes(data[:len(data) & ~3]))
        if sys.byteorder != 'little':
            words.byteswap()
        index = collections.defaultdict(list)
        for i, w in enumerate(words):
            index[((w * 0x9E3779B1) & 0xffffffff) >> 12].append(i)
        _KEY_INDEX[0], _KEY_INDEX[1] = data, (index, words)
    return _KEY_INDEX[1]


class _HashSig:
    """Signature.find_all for a hash-only body."""
    def __init__(self, classes, anchor, key, hashes):
        self.classes, self.anchor_index, self.anchor_key, self.hashes = classes, anchor, key, tuple(hashes)

    def find_all(self, data):
        index, words = _key_index(data)
        n, a = len(self.classes), self.anchor_index
        hits = []
        for i in index.get(self.anchor_key, ()):
            start = i - a
            if start < 0 or start + n > len(words):
                continue
            if body_hash(words[start:start + n], self.classes) == self.hashes:
                hits.append(4 * start)
        return sorted(hits)


class LearnedSig:
    """FunctionSig interface for a learned body (no value / mask bytes)."""
    def __init__(self, obj_name, slot, obj_key):
        self.lib, self.obj, self.name = 'LIBCD.LIB', obj_name, slot['name']
        self.classes = [int(c) for c in slot['classes']]
        self.anchor = slot['anchor']
        self.anchor_key = slot['anchor_key']
        self.hash = tuple(int(h, 16) for h in slot['hash'])
        self.key = 'L%08x%04x' % (self.hash[0], self.hash[1] >> 16)
        self.fixed_words = sum(1 for c in self.classes if c == 0)
        # The words with an address count, too, in a body as long as CdInit: it is mostly LUI / ADDIU / SW.
        if len(self.classes) >= 28 and self.fixed_words >= 16:
            self.fixed_words = max(self.fixed_words, MIN_STANDALONE_FIXED_WORDS)
        self.obj_offset, self.obj_key, self.obj_keys = slot['offset'], obj_key, {obj_key}
        self.versions = ['learned']
        self.rules = [tuple(r) for r in slot.get('rules', [])]
        self.sig = _HashSig(self.classes, self.anchor, self.anchor_key, self.hash)
        self.value = self.mask = None

    @property
    def size(self):
        return 4 * len(self.classes)


class _NoHits:
    @staticmethod
    def find_all(data):
        return []


class OpaqueSig(LearnedSig):
    """A learned short function: name, object offset and length only. It never
    hits; placement accepts it where real members of its run enclose it."""
    def __init__(self, obj_name, slot, obj_key):  # noqa: D107 (no LearnedSig fields)
        self.lib, self.obj, self.name = 'LIBCD.LIB', obj_name, slot['name']
        self.words = slot['words']
        self.classes, self.hash = [], (0, 0)
        self.rules = [tuple(r) for r in slot.get('rules', [])]
        self.key = 'O%d' % self.words
        self.fixed_words = 0
        self.obj_offset, self.obj_key, self.obj_keys = slot['offset'], obj_key, {obj_key}
        self.versions = ['learned', 'opaque']
        self.opaque = True
        self.sig = _NoHits()
        self.value = self.mask = None

    @property
    def size(self):
        return 4 * self.words


OPAQUE = {}   # obj_key -> {offset: name} of opaque members


def learned_signatures(sdk, path=LEARNED):
    if not path.exists():
        return []
    by_key = {}
    for fs in sdk:
        by_key.setdefault((fs.name, fs.key), fs)
    out = []
    for obj in json.loads(path.read_text())['objects']:
        obj_key = ('LIBCD.LIB', 'LEARNED/' + obj['name'], obj['name'])
        layout = []
        for slot in obj['slots']:
            if slot.get('opaque'):
                fs = OpaqueSig('LEARNED/' + obj['name'], slot, obj_key)
                OPAQUE.setdefault(obj_key, {})[slot['offset']] = slot['name']
            elif 'sdk' in slot:
                ref = by_key[(slot['name'], slot['sdk'])]
                fs = copy.copy(ref)
                fs.obj, fs.obj_offset, fs.obj_key, fs.obj_keys = 'LEARNED/' + obj['name'], slot['offset'], obj_key, {obj_key}
                fs.versions = ['learned']
            else:
                fs = LearnedSig('LEARNED/' + obj['name'], slot, obj_key)
            out.append(fs)
            layout.append((slot['offset'], slot['name']))
        OBJECT_LAYOUT[obj_key] = sorted(layout)
    return out


MIN_STANDALONE_FIXED_WORDS = 18


def _calls(text, base, addr, size):
    """Direct J/JAL targets inside [addr, addr+size)."""
    out = []
    for o in range(0, size, 4):
        pos = addr - base + o
        if pos < 0 or pos + 4 > len(text):
            break
        w = int.from_bytes(text[pos:pos + 4], 'little')
        if w >> 26 in (2, 3):
            out.append((o, ((addr + o + 4) & 0xf0000000) | ((w & 0x03ffffff) << 2)))
    return out


def scan_functions(text, base, fsigs, call_rules=None):
    """Return (accepted, weak, hits).

    A placement is one object signature at one base address with every
    function hit consistent with it. Its functions are accepted when the
    placement contains an anchor function with >= MIN_STANDALONE_FIXED_WORDS
    fixed words. Then, iteratively, a remaining hit is accepted when every
    J/JAL listed for it in call_rules ((obj, name, offset) -> target name)
    lands on the unique accepted address of that target. Rules are keyed by
    (function name, function signature key); see learn_call_rules.py.
    """
    hits = []
    for fs in fsigs:
        for pos in fs.sig.find_all(text):
            hits.append((fs, base + pos))
    # placement (obj_key, object base) -> {offset: fixed words of matched function}
    placements = collections.defaultdict(dict)
    for fs, addr in hits:
        for ok in fs.obj_keys:
            m = placements[(ok, addr - fs.obj_offset)]
            m[fs.obj_offset] = max(m.get(fs.obj_offset, 0), fs.fixed_words)
    # Objects holding each body (libcd_detect.c pv2_body_members): one body
    # may sit in several objects through several signature entries.
    body_objects = collections.Counter()
    for fs in fsigs:
        body_objects[(fs.name, fs.key)] += len(fs.obj_keys)
    strong_at = set()  # (name, address)
    strong_opaque = set()
    for (ok, obj_base), matched in placements.items():
        if max(matched.values()) < MIN_STANDALONE_FIXED_WORDS:
            continue
        # Accept maximal runs of consecutive layout functions that all matched
        # and that contain an anchor. A gap (unmatched function) breaks a run.
        # Opaque members (learned, no body) continue a run; only enclosed ones count.
        opq = OPAQUE.get(ok, {})
        run, has_anchor = [], False
        for off, name in OBJECT_LAYOUT[ok] + [(None, None)]:
            if off is not None and (off in matched or off in opq):
                run.append((off, name))
                has_anchor |= matched.get(off, 0) >= MIN_STANDALONE_FIXED_WORDS
                continue
            while run and run[0][0] in opq and run[0][0] not in matched:
                run.pop(0)
            while run and run[-1][0] in opq and run[-1][0] not in matched:
                run.pop()
            if has_anchor:
                strong_at.update((n, obj_base + o) for o, n in run)
                strong_opaque.update((n, obj_base + o) for o, n in run if o in opq and o not in matched)
            run, has_anchor = [], False
    accepted = collections.defaultdict(set)
    for n, a in strong_opaque:
        accepted[n].add(a)
    pending = []
    for fs, addr in hits:
        if (fs.name, addr) in strong_at:
            accepted[fs.name].add(addr)
        else:
            pending.append((fs, addr))
    def rule_pass():
        """Call rules to a fixpoint (libcd_detect.c call_rules)."""
        changed = True
        while changed and call_rules:
            changed = False
            for fs, addr in list(pending):
                if (fs, addr) not in pending:   # placed by a rule hit earlier in this sweep
                    continue
                rules = call_rules.get((fs.name, fs.key)) or getattr(fs, "rules", None)
                if not rules:
                    continue
                calls = dict(_calls(text, base, addr, fs.size))
                ok = all(o in calls and accepted.get(target) and len(accepted[target]) == 1
                         and calls[o] in accepted[target] for o, target in rules)
                if ok:
                    accepted[fs.name].add(addr)
                    pending.remove((fs, addr))
                    changed = True
                    # Confirmed by its calls and in only one object, it places its
                    # object neighbours like an anchor (libcd_detect.c place_runs).
                    for ok_key in (fs.obj_keys if body_objects[(fs.name, fs.key)] == 1 else ()):
                        obj_base = addr - fs.obj_offset
                        matched = placements[(ok_key, obj_base)]
                        layout = [o for o, _ in OBJECT_LAYOUT[ok_key]]
                        opq = OPAQUE.get(ok_key, {})
                        i = layout.index(fs.obj_offset)
                        lo, hi = i, i
                        while lo > 0 and (layout[lo - 1] in matched or layout[lo - 1] in opq):
                            lo -= 1
                        while hi + 1 < len(layout) and (layout[hi + 1] in matched or layout[hi + 1] in opq):
                            hi += 1
                        while layout[lo] in opq and layout[lo] not in matched:
                            lo += 1
                        while layout[hi] in opq and layout[hi] not in matched:
                            hi -= 1
                        run = {obj_base + o for o in layout[lo:hi + 1]}
                        for o in layout[lo:hi + 1]:
                            if o in opq and o not in matched:
                                accepted[opq[o]].add(obj_base + o)
                        for other in list(pending):
                            if other[1] in run and ok_key in other[0].obj_keys and \
                                    other[1] - other[0].obj_offset == obj_base:
                                accepted[other[0].name].add(other[1])
                                pending.remove(other)
    rule_pass()
    # Twins (libcd_detect.c step 3b): identical bodies under different names
    # (CdGetSector / CdGetSector2) differ only in their call targets. A label
    # that contradicts its rules is dropped when the same address is also
    # accepted under another name whose rules hold. Rules are judged on a
    # snapshot taken before any label is dropped.
    if call_rules:
        snap = {n: set(a) for n, a in accepted.items()}

        def rules_hold(name, addr):
            result = -1
            for fs, a in hits:
                rules = call_rules.get((fs.name, fs.key)) or getattr(fs, "rules", None)
                if a != addr or fs.name != name or not rules:
                    continue
                calls = dict(_calls(text, base, addr, fs.size))
                ok = True
                for o, t in rules:
                    if len(snap.get(t, ())) == 1:
                        ok = ok and calls.get(o) in snap[t]
                    elif not snap.get(t) and any(m != t and snap[m] == {calls.get(o)} for m in snap):
                        ok = False   # callee not linked; the call reaches another resolved function
                    else:
                        break
                else:
                    if ok:
                        return 1
                    result = 0
            return result
        for name, addrs in list(snap.items()):
            for addr in addrs:
                if rules_hold(name, addr) != 0:
                    continue
                if any(other != name and addr in a2 and rules_hold(other, addr) == 1 for other, a2 in snap.items()):
                    accepted[name].discard(addr)
    # Callback setters by variable (mirrors libcd_detect.c callbacks_by_cdinit):
    # the setters are twins that differ only in their variable. CdInit stores
    # the default sync, ready and read callbacks in that order, or calls the
    # setters with them. A resolved setter name must write its CdInit variable
    # (else it is dropped); an unresolved name takes the one setter hit writing
    # its variable. CdSetDebug, the same words, is not where one of them is.
    def word(a):
        pos = a - base
        return int.from_bytes(text[pos:pos + 4], 'little') if 0 <= pos <= len(text) - 4 else None
    def setter_var(a):
        w = [word(a + 4 * i) for i in range(5)]
        store, back = (w[4], w[3]) if w[3] == 0x03e00008 else (w[3], w[4])    # behind the return, or before it
        if None in w or w[0] >> 16 != 0x3c02 or w[1] >> 16 != 0x8c42 or w[2] >> 16 != 0x3c01 or \
                back != 0x03e00008 or store >> 16 != 0xac24:
            return 0
        if (w[0] & 0xffff) != (w[2] & 0xffff) or (w[1] & 0xffff) != (store & 0xffff):
            return 0
        lo = w[1] & 0xffff
        return (((w[0] & 0xffff) << 16) + (lo - 0x10000 if lo & 0x8000 else lo)) & 0xffffffff
    one = lambda n: len(accepted.get(n, ())) == 1
    if one('CdInit'):
        init = min(accepted['CdInit'])
        size = min((fs.size for fs, a in hits if fs.name == 'CdInit' and a == init), default=0)
        stores = []
        for o in range(0, size, 4):
            w = word(init + o)
            if w is not None and w >> 26 == 3 and setter_var(init & 0xf0000000 | (w & 0x3ffffff) << 2):
                stores.append(setter_var(init & 0xf0000000 | (w & 0x3ffffff) << 2))
                if len(stores) == 3:
                    break
            if w is None or w >> 26 != 0x2b or (w >> 21) & 31 != 1 or (w >> 16) & 31 == 0:
                continue
            for back in (4, 8, 12):
                v = word(init + o - back)
                if v is not None and v >> 16 == 0x3c01:
                    lo = w & 0xffff
                    stores.append((((v & 0xffff) << 16) + (lo - 0x10000 if lo & 0x8000 else lo)) & 0xffffffff)
                    break
            if len(stores) == 3:
                break
        names = ('CdSyncCallback', 'CdReadyCallback', 'CdReadCallback')
        if len(stores) == 3 and len(set(stores)) == 3:
            picks, ok = {}, True
            for name, var in zip(names, stores):
                if one(name) and setter_var(min(accepted[name])) == var:
                    picks[name] = min(accepted[name])
                    continue
                cands = {a for fs, a in hits if fs.name == name and setter_var(a) == var}
                if len(cands) > 1:
                    ok = False
                    break
                if cands or one(name):
                    picks[name] = cands.pop() if cands else None
            if ok:
                for name, a in picks.items():
                    accepted[name] = {a} - {None}
                    accepted['CdSetDebug'].discard(a)
    # CdStatus by its variable (mirrors libcd_detect.c status_by_control):
    # Psy-Q 4.6/4.7 CdStatus / CdMode / CdLastCom are identical accessors.
    # CdControl/F/B each read CD_status, their only lbu of a global.
    def sx(v):
        return v - 0x10000 if v & 0x8000 else v
    def accessor_var(a):
        w = [word(a + 4 * i) for i in range(4)]
        if None in w[:3] or w[0] >> 16 != 0x3c02:
            return 0
        low = w[1]
        if w[1] == 0x03e00008 and w[2] >> 16 == 0x2442:   # its address
            low = w[2]
        elif w[1] >> 16 != 0x9042 or w[2] != 0x03e00008 or w[3] != 0:
            return 0
        return (((w[0] & 0xffff) << 16) + sx(low & 0xffff)) & 0xffffffff
    def body_var(name, op):
        """the one global a body reads with lbu (0x24) or writes with sb from s0-s7 (0x28)"""
        start = min(accepted[name])
        size = min((fs.size for fs, a in hits if fs.name == name and a == start), default=0)
        var = 0
        for o in range(0, size, 4):
            w = word(start + o)
            if w is None or w >> 26 != op:
                continue
            b = (w >> 21) & 31
            if b in (0, 29) or (op == 0x28 and (w >> 16) & 0x18 != 0x10):
                continue
            for back in range(4, min(32, o) + 1, 4):
                v = word(start + o - back)
                if (v >> 16) & 31 != b and (v >> 26 or (v >> 11) & 31 != b):
                    continue
                if v >> 16 == (0x3c00 | b):
                    addr = (((v & 0xffff) << 16) + sx(w & 0xffff)) & 0xffffffff
                    if var and var != addr:
                        return 1
                    var = addr
                break
        return var
    def status_var():
        """CD_status: what CdControl and its kind read; 0: not known"""
        var = 0
        for name in ('CdControl', 'CdControlF', 'CdControlB'):
            if not one(name):
                continue
            v = body_var(name, 0x24)
            if v <= 1 or (var and v != var):
                return 0
            var = v
        return var
    if not one('CdStatus'):
        var = status_var()
        if var:
            cands = {a for fs, a in hits if fs.name == 'CdStatus' and accessor_var(a) == var}
            if len(cands) == 1:
                pick = next(iter(cands))
                # A positional twin label at the pick disproves the run: drop
                # every CdMode / CdLastCom label on an accessor.
                if any(pick in accepted.get(n, ()) for n in ('CdMode', 'CdLastCom')):
                    for n in ('CdMode', 'CdLastCom'):
                        accepted[n] = {a for a in accepted.get(n, ()) if not accessor_var(a)}
                accepted['CdStatus'] = cands
    # The callback setters and CdStatus are resolved only now; rules naming
    # them get a second pass (libcd_detect.c step 3c: Psy-Q 4.1-4.7
    # StUnSetRing calls CdReadyCallback).
    rule_pass()
    # Opaque object edges (libcd_detect.c opaque_edges): opaque members at
    # either end of a learned object are accepted at their offset from the
    # nearest member with a body, where that one is accepted and all their call
    # rules hold, or, without any, where a known body's rule names them and
    # calls just there.
    resolved = {n: next(iter(a)) for n, a in accepted.items() if len(a) == 1}
    for ok_key, opq in OPAQUE.items():
        layout = OBJECT_LAYOUT[ok_key]
        for row in (layout, layout[::-1]):
            edge = list(itertools.takewhile(lambda m: m[0] in opq, row))
            if len(edge) == len(row):
                continue
            nb_off, nb_name = row[len(edge)]
            nb_sigs = [f for f in fsigs if ok_key in f.obj_keys and f.obj_offset == nb_off]
            for m_off, m_name in edge:
                ofs = next(f for f in fsigs if f.obj_keys == {ok_key} and f.obj_offset == m_off)
                for fs, addr in hits:
                    if fs not in nb_sigs or addr not in accepted.get(nb_name, ()):
                        continue
                    a = addr - nb_off + m_off
                    if a < base or a + ofs.size > base + len(text):
                        continue
                    calls = dict(_calls(text, base, a, ofs.size))
                    if ofs.rules:
                        ok = all(o in calls and t in resolved and calls[o] == resolved[t] for o, t in ofs.rules)
                    else:
                        ok = any(t == m_name and dict(_calls(text, base, at, by.size)).get(o) == a for by, at in hits
                                 for o, t in (call_rules or {}).get((by.name, by.key)) or getattr(by, 'rules', None) or ())
                    if ok:
                        accepted[m_name].add(a)
    rule_pass()
    # CdLastCom, CdMode, CdLastPos by their variables (libcd_detect.c
    # accessors_by_command): CD_cw stores the command from a saved register.
    if one('CD_cw') and len(accepted.get('CdStatus', ())) < 2:
        status = accessor_var(min(accepted['CdStatus'])) if one('CdStatus') else status_var()
        com = body_var('CD_cw', 0x28)
        if status and com - status in (16, 17):
            for name, var in (('CdLastPos', status + 12), ('CdMode', status + 16 if com == status + 17 else 0),
                              ('CdLastCom', com)):
                cands = {a for fs, a in hits if fs.name == name and accessor_var(a) == var} if var else ()
                if not accepted.get(name) and len(cands) == 1:
                    accepted[name] = cands
    # Conflict check: an accepted function whose rule callee is uniquely
    # resolved elsewhere contradicts the labelling; both names become
    # unresolved (fail closed).
    conflicted = set()
    if call_rules:
        for fs, addr in hits:
            rules = call_rules.get((fs.name, fs.key)) or getattr(fs, "rules", None)
            if not rules or addr not in accepted.get(fs.name, ()):
                continue
            calls = dict(_calls(text, base, addr, fs.size))
            for o, target in rules:
                if len(accepted.get(target, ())) == 1 and calls.get(o) not in accepted[target]:
                    conflicted.update((fs.name, target))
    for name in conflicted:
        accepted[name] = set()
        accepted['!' + name] = {0}
    # CdDataCallback / DsDataCallback: DMACallback(3, f), known by the call to
    # libetc's DMACallback (libcd_detect.c data_callbacks); every copy counts.
    if '!CdDataCallback' not in accepted:
        for fs, addr in hits:
            if fs.name != 'CdDataCallback':
                continue
            for _, target in sorted(_calls(text, base, addr, fs.size))[:1]:
                if not base <= target <= base + len(text) - 20:
                    continue
                w = struct.unpack_from('<5I', text, target - base)
                if (w[0] >> 16, w[1] >> 16) + w[2:] == (0x3c02, 0x8c42, 0x27bdffe8, 0xafbf0010, 0x8c420004):
                    accepted.setdefault('CdDataCallback', set()).add(addr)
    weak = collections.defaultdict(set)
    for fs, addr in pending:
        if addr not in accepted.get(fs.name, ()):
            weak[fs.name].add(addr)
    return ({n: sorted(a) for n, a in accepted.items() if a},
            {n: sorted(a) for n, a in weak.items()}, hits)
