#!/usr/bin/env python3
"""Generate compact, game-independent libcd function tables for the guest.

Input: the psx_psyq_signatures LIBCD object signatures (Psy-Q 2.6-4.7) and the
reviewed call rules in libcd_call_rules.json. Output: libcd_tables.inc (C data
included by libcd_detect.c) and libcd_names.h. No game addresses are emitted.

Each function body is represented by its length, a 2-bit mask class per word
(full / low 16 masked / low 24 masked), the position and a 20-bit key of one
anchor word (a fully fixed word, chosen as the rarest among all signature
words) and a 64-bit hash of the masked body (two independent 32-bit hashes,
computed identically on guest). The tables hold no instruction words: the
anchor key keeps 20 of 32 bits of a multiplicative hash (2^12 words share each
key), and a candidate is only accepted when the whole masked body hashes equal.
"""
import collections
import json
import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / 'tools'))
from libcd_scan import DEFAULT_SIGS, MIN_STANDALONE_FIXED_WORDS, OBJECT_LAYOUT, function_signatures  # noqa: E402

MASK_CLASS = {b'\xff\xff\xff\xff': 0, b'\x00\x00\xff\xff': 1, b'\x00\x00\x00\xff': 2, b'\x00\x00\x00\x00': 3}
CLASS_MASK = [0xffffffff, 0xffff0000, 0xff000000, 0]


def anchor_key(w):
    """20-bit anchor key; libcd_detect.c anchor_key() computes the same."""
    return ((w * 0x9E3779B1) & 0xffffffff) >> 12


def words(b):
    return [int.from_bytes(b[i:i + 4], 'little') for i in range(0, len(b), 4)]


def body_hash(ws, classes):
    """Must match pv2_libcd_hash in libcd_detect.c."""
    h1, h2 = 0x811c9dc5, 0x9747b28c
    for w, c in zip(ws, classes):
        m = w & CLASS_MASK[c]
        for k in range(4):
            byte = (m >> (8 * k)) & 0xff
            h1 = ((h1 ^ byte) * 0x01000193) & 0xffffffff
        h2 = (h2 ^ m) & 0xffffffff
        h2 = (h2 * 0x5bd1e995) & 0xffffffff
        h2 ^= h2 >> 15
    return h1, h2


def joined(parts, least=8):
    """One string that holds every part, greedy by the longest overlap."""
    found = []
    for i, a in enumerate(parts):
        for j, b in enumerate(parts):
            at = a.find(b[:least], max(0, len(a) - len(b) + 1)) if i != j and len(b) >= least else -1
            while at >= 0 and not b.startswith(a[at:]):
                at = a.find(b[:least], at + 1)
            if at >= 0:
                found.append((at - len(a), i, j))
    after, before = {}, {}
    for _, i, j in sorted(found):
        last = j
        while last in after:
            last = after[last]
        if i not in after and j not in before and last != i:
            after[i], before[j] = j, i
    overlap = {(i, j): -n for n, i, j in found}
    text = ''
    for i in range(len(parts)):
        if i in before:
            continue
        text += parts[i]
        while i in after:
            text += parts[after[i]][overlap[i, after[i]]:]
            i = after[i]
    return text


def main():
    fsigs = function_signatures(DEFAULT_SIGS, {'LIBCD.LIB'})
    rules = json.loads((HERE / 'libcd_call_rules.json').read_text())
    # Distinct function bodies (value+mask) -> one table entry.
    bodies, body_index = [], {}
    names = sorted({fs.name for fs in fsigs})
    name_id = {n: i for i, n in enumerate(names)}
    members = []  # (object id, offset, body id, name id)
    objects = sorted(OBJECT_LAYOUT, key=lambda k: (k[1], k[2]))
    object_id = {k: i for i, k in enumerate(objects)}
    freq = collections.Counter()
    for fs in fsigs:
        if fs.value is None or fs.versions == ['learned']:
            continue   # learned bodies have no words; SDK copies would double-count
        ws = words(fs.value)
        cs = [MASK_CLASS[fs.mask[i:i + 4]] for i in range(0, fs.size, 4)]
        for w, c in zip(ws, cs):
            if c == 0:
                freq[w] += 1
    for fs in fsigs:
        if fs.value is None:   # learned body (families/libcd_learned.json): hash only
            if getattr(fs, 'opaque', False):   # name, offset, length only: placed by enclosure
                key = (fs.name, 'opaque', fs.size, tuple(fs.rules))
                if key not in body_index:
                    body_index[key] = len(bodies)
                    bodies.append(dict(name=fs.name, n=fs.size // 4, classes=[], anchor=0, akey=None,
                                       fixed=0, hash=(0, 0), rules=[list(r) for r in fs.rules],
                                       versions=['learned', 'opaque']))
            else:
                key = (fs.name, 'learned', fs.hash, tuple(fs.classes))
            if key not in body_index:
                body_index[key] = len(bodies)
                bodies.append(dict(name=fs.name, n=len(fs.classes), classes=fs.classes, anchor=fs.anchor,
                                   akey=fs.anchor_key, fixed=fs.fixed_words, hash=fs.hash,
                                   rules=[list(r) for r in fs.rules], versions=['learned']))
            b = body_index[key]
            for ok in fs.obj_keys:
                members.append((object_id[ok], fs.obj_offset, b, name_id[fs.name]))
            continue
        key = (fs.name, fs.value, fs.mask)
        if key not in body_index:
            ws = words(fs.value)
            cs = [MASK_CLASS[fs.mask[i:i + 4]] for i in range(0, fs.size, 4)]
            fixed = [i for i, c in enumerate(cs) if c == 0]
            if not fixed:
                continue
            anchor = min(fixed, key=lambda i: (freq[ws[i]], i))
            rule = rules.get('%s|%s' % (fs.name, fs.key), [])
            body_index[key] = len(bodies)
            bodies.append(dict(name=fs.name, n=len(ws), classes=cs, anchor=anchor, akey=anchor_key(ws[anchor]),
                               fixed=len(fixed), hash=body_hash(ws, cs), rules=rule,
                               versions=sorted(fs.versions)))
        if key not in body_index:
            continue
        b = body_index[key]
        for ok in fs.obj_keys:
            members.append((object_id[ok], fs.obj_offset, b, name_id[fs.name]))
    members = sorted(set(members))
    # Object member ranges (members sorted by object then offset).
    obj_first = [sum(1 for m in members if m[0] < o) for o in range(len(objects) + 1)]
    # Member lists per body, for placement lookup from a hit.
    body_members = collections.defaultdict(list)
    for i, (o, off, b, _) in enumerate(members):
        body_members[b].append(i)
    bm_flat, bm_first = [], []
    for b in range(len(bodies)):
        bm_first.append(len(bm_flat))
        bm_flat.extend(body_members[b])
    bm_first.append(len(bm_flat))
    # Mask classes of all bodies in one string: many are part of another, of
    # the rest the end of one is often the start of the next (longest first).
    parts = []
    for c in sorted({''.join(map(str, b['classes'])) for b in bodies}, key=lambda c: (-len(c), c)):
        if not any(c in p for p in parts):
            parts.append(c)
    text = joined(parts)
    classes_flat = [int(c) for c in text]
    class_start = [text.index(''.join(map(str, b['classes']))) for b in bodies]
    # Anchor keys sorted for binary search; bodies of the same shape side by
    # side: libcd_detect.c hashes a candidate once for all of them.
    anchors = sorted(((bodies[b]['akey'], b) for b in range(len(bodies)) if bodies[b]['fixed']),
                     key=lambda a: (a[0], bodies[a[1]]['n'], bodies[a[1]]['anchor'], class_start[a[1]], a[1]))
    packed = bytearray((len(classes_flat) + 3) // 4)
    for i, c in enumerate(classes_flat):
        packed[i // 4] |= c << (2 * (i % 4))
    rule_flat, rule_range = [], []
    for b in bodies:
        rule_range.append((len(rule_flat), len(b['rules'])))
        for off, callee in b['rules']:
            rule_flat.append((off, name_id[callee]))

    out = []
    out.append('/* Generated by families/gen_libcd.py from psx_psyq_signatures LIBCD\n'
               ' * (Psy-Q 2.6-4.7) and libcd_call_rules.json. Do not edit. */')
    out.append('#define PV2_LIBCD_BODIES %d' % len(bodies))
    out.append('#define PV2_LIBCD_ANCHORS %d' % len(anchors))
    out.append('#define PV2_LIBCD_MEMBERS %d' % len(members))
    out.append('#define PV2_LIBCD_OBJECTS %d' % len(objects))
    out.append('#define PV2_LIBCD_RULES %d' % len(rule_flat))
    out.append('#define PV2_LIBCD_ANCHOR_FIXED %d' % MIN_STANDALONE_FIXED_WORDS)
    out.append('static const struct pv2_body pv2_bodies[PV2_LIBCD_BODIES] = {')
    for b, rs, (r0, rn) in zip(bodies, class_start, rule_range):
        # struct pv2_body field order (libcd_detect.c): words, anchor, fixed,
        # class_start, rule_start (16 bit), name, rule_count (8 bit)
        if not (b['n'] < 0x10000 and rs < 0x10000 and r0 < 0x10000 and name_id[b['name']] < 0x100 and rn < 0x100):
            raise SystemExit('libcd body does not fit struct pv2_body: %s' % b['name'])
        out.append('    {0x%08xu, 0x%08xu, %d, %d, %d, %d, %d, %d, %d}, /* %s %s */' % (
            b['hash'][0], b['hash'][1], b['n'], b['anchor'],
            b['fixed'], rs, r0, name_id[b['name']], rn, b['name'], '/'.join(b['versions'])))
    out.append('};')
    out.append('static const uint8_t pv2_body_classes[%d] = {' % len(packed))
    for i in range(0, len(packed), 24):
        out.append('    ' + ', '.join('0x%02x' % x for x in packed[i:i + 24]) + ',')
    out.append('};')
    out.append('static const struct pv2_anchor pv2_anchors[PV2_LIBCD_ANCHORS] = {')
    for k, b in anchors:
        if not (k < (1 << 20) and b < 4096):
            raise SystemExit('anchor does not fit struct pv2_anchor: %#x %d' % (k, b))
        out.append('    {0x%05xu, %d},' % (k, b))
    out.append('};')
    out.append('static const struct pv2_member pv2_members[PV2_LIBCD_MEMBERS] = {')
    for o, off, b, n in members:
        if not (o < 256 and off < 16384 and b < 1024):
            raise SystemExit('libcd member does not fit struct pv2_member: %d %d %d' % (o, off, b))
        out.append('    {%d, %d, %d},' % (o, off, b))
    out.append('};')
    out.append('/* Each range ends where the next one starts. */')
    out.append('static const uint16_t pv2_object_first[PV2_LIBCD_OBJECTS + 1] = {')
    for s, k in zip(obj_first, objects + [('', 'end')]):
        out.append('    %d, /* %s */' % (s, k[1]))
    out.append('};')
    out.append('static const uint16_t pv2_body_first[PV2_LIBCD_BODIES + 1] = {')
    for i in range(0, len(bm_first), 16):
        out.append('    ' + ', '.join(str(x) for x in bm_first[i:i + 16]) + ',')
    out.append('};')
    out.append('static const uint16_t pv2_body_member_list[%d] = {' % max(1, len(bm_flat)))
    for i in range(0, len(bm_flat), 16):
        out.append('    ' + ', '.join(str(x) for x in bm_flat[i:i + 16]) + ',')
    out.append('};')
    out.append('static const struct pv2_rule pv2_rules[%d] = {' % max(1, len(rule_flat)))
    out.extend('    {%d, %d},' % r for r in rule_flat)
    out.append('};')
    (HERE / 'libcd_tables.inc').write_text('\n'.join(out) + '\n')

    enum_names = ['PV2_LIBCD_%s' % n.lstrip('_') for n in names]
    if len(set(enum_names)) != len(enum_names):
        raise SystemExit('libcd name enumerators collide')
    h = ['/* Generated by families/gen_libcd.py. Do not edit. */',
         '#ifndef MMCE_GAME_PATCHER_LIBCD_NAMES_H', '#define MMCE_GAME_PATCHER_LIBCD_NAMES_H',
         'enum pv2_libcd_name {']
    h += ['    %s = %d,' % (e, i) for e, i in zip(enum_names, range(len(names)))]
    h += ['    PV2_LIBCD_NAMES = %d' % len(names), '};',
          'extern const char *const pv2_libcd_name_text[PV2_LIBCD_NAMES];', '#endif']
    (HERE / 'libcd_names.h').write_text('\n'.join(h) + '\n')
    (HERE / 'libcd_names.inc').write_text(
        'const char *const pv2_libcd_name_text[PV2_LIBCD_NAMES] = {\n' +
        ''.join('    "%s",\n' % n for n in names) + '};\n')
    size = (len(bodies) * 20 + len(packed) + len(anchors) * 4 + len(members) * 4 +
            len(obj_first) * 2 + len(bm_first) * 2 + len(bm_flat) * 2 + len(rule_flat) * 4)
    print('bodies %d members %d objects %d rules %d names %d table bytes %d' % (
        len(bodies), len(members), len(objects), len(rule_flat), len(names), size))


if __name__ == '__main__':
    main()
