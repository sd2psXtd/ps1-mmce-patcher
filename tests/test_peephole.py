"""payload/peephole.py must not change what a function does: every function of the payload runs before and after it on
the same random registers and memory (a small R3000A with load delays and delay slots). Stores, calls with their
arguments, inline assembly and what comes back must be the same.
test_peephole.py payload-llc.s payload-lto.s [rounds]"""
import pathlib, random, re, sys
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'payload'))
import peephole

M = 0xffffffff
LIKELY = [0, 0, 1, 1, 2, 3, 4, 16, 24, 255, 256, 412, 2048, 2340, 2352, M, 0xfffffff0, 0x80, 0x8001f000, 0x80010000, 0x45434d4d, 0x5354524d]
signed = lambda v: v - (1 << 32) if v & 0x80000000 else v
SIZE = {'lw': 4, 'lh': 2, 'lhu': 2, 'lb': 1, 'lbu': 1, 'sw': 4, 'sh': 2, 'sb': 1}


def pick(*key):
    r = random.Random(repr(key))
    return r.choice(LIKELY) if r.random() < .75 else r.getrandbits(32)


def functions(text):
    lines, k, found = text.split('\n'), 0, {}
    for k, line in enumerate(lines):
        m = re.match(r'\t\.ent\t([\w.]+)', line)
        if not m: continue
        end = next(j for j in range(k, len(lines)) if re.match(r'\t\.end\t' + re.escape(m[1]) + r'\b', lines[j]))
        found[m[1]] = peephole.parse([l for l in lines[k + 1:end] if not re.match(r'\t\.(set|mask|fmask|frame)\b', l)])
    return found


def tables(text):
    """Jump tables: label -> targets."""
    out, name = {}, None
    for line in text.split('\n'):
        m = re.match(r'(\$[\w.]+):', line)
        if m: name = m[1]; out[name] = []; continue
        m = re.match(r'\t\.4byte\t(\$[\w.]+)', line)
        if m and name: out[name].append(m[1])
        elif line.strip(): name = None if not m else name
    return {n: t for n, t in out.items() if t}


class Wrong(Exception): pass


def run(code, seed, addresses, jumps, seen, ways, follow, limit=1500):
    """The trace of one run: a list of events, the last is how it ended. Branches go by chance, whatever was compared,
    but rather to where none went yet (ways); a second run follows the first."""
    chosen = []

    def successors(k):
        c = code[k]
        if not c.jumps or c.label: return [k + 1]
        if c.kind == 'branch': return [k + 2, at[c.target]]
        if c.kind == 'jump' and c.target in at: return [at[c.target]]
        if c.kind == 'away': return [at[l] for l in jumps[table_at(k)]]
        return [k + 2] if c.kind == 'call' else []

    def table_at(k): return next(m[1] for m in (re.search(r'%lo\((\$[\w.]+)', code[i].text()) for i in range(k, 0, -1)) if m)

    def distance(k, way):
        """Branches from here on this way to one with a way nobody went."""
        if (k, way) not in ways: return 0
        front, been, n = [successors(k)[way]], set(), 1
        while front:
            onward = []
            while front:
                j = front.pop()
                if j in been or j >= len(code): continue
                been.add(j)
                to = successors(j)
                if len(to) < 2: front += to; continue
                if any((j, w) not in ways for w in range(len(to))): return n
                onward += to
            front, n = onward, n + 1
        return 999

    def choose(k, n):
        if follow is not None: way = follow[len(chosen)] if len(chosen) < len(follow) else 0
        else:
            chance = random.Random(repr((seed, k, len(chosen))))
            far = [distance(k, w) for w in range(n)]
            way = far.index(min(far)) if chance.random() < .8 else chance.randrange(n)
            ways.add((k, way))
        chosen.append(way)
        return way
    regs = {r: pick(seed, r) for r in peephole.ALL}
    regs['$sp'] = 0x801ff000
    regs['$zero'] = 0
    at = {c.label: k for k, c in enumerate(code) if c.label}
    memory, version, trace, pending = {}, 0, [], None        # pending: register and value of a load just made
    read = lambda a: memory.get(a, pick(seed, version if a < 0x801fe000 or a >= 0x80200000 else 0, a >> 2) >> 8 * (a & 3) & 255)

    def number(text):
        m = re.fullmatch(r'(%hi|%lo)\(([$\w.]+?)([+-]\d+)?\)', text)
        if not m: return int(text, 0)
        a = addresses[m[2]] + int(m[3] or 0)
        return (a + 0x8000 >> 16) & 0xffff if m[1] == '%hi' else ((a & 0xffff) ^ 0x8000) - 0x8000

    def step(c):
        nonlocal pending, version
        if c.kind == 'nop' or c.label: pending = settle(pending); return
        if c.opaque is None and pending and pending[0] in c.uses: raise Wrong('load delay: ' + c.text())
        v = lambda x: regs[x] if x.startswith('$') else number(x) & M
        new, op, a = {}, c.op, c.args
        if c.opaque is not None:
            pending = settle(pending)
            trace.append(('asm', c.opaque, tuple(sorted((r, x) for r, x in regs.items()))))
            version += 1
            for r in set(re.findall(r'\$(?:\d+|ra)\b', c.opaque)) - {'$zero'}:
                if re.fullmatch(r'\$1[0-9]|\$[2-9]|\$1|\$2[0-5]|\$ra', r): regs[r] = pick(seed, 'asm', len(trace), r)
            return
        if c.memory:
            address = (v(c.memory[1]) + number(c.memory[0] or '0')) & M
            if op in ('lwl', 'lwr', 'swl', 'swr'):
                if op[0] == 's': trace.append((op, address, v(a[0])))
                else: new[a[0]] = pick(seed, op, address, v(a[0]))
            elif op in peephole.STORES:
                value = v(a[0]) & (1 << 8 * SIZE[op]) - 1
                trace.append((op, address, value))
                for i in range(SIZE[op]): memory[(address + i) & M] = value >> 8 * i & 255
            else:
                value = sum(read((address + i) & M) << 8 * i for i in range(SIZE[op]))
                if op == 'lh' and value & 0x8000: value |= 0xffff0000
                if op == 'lb' and value & 0x80: value |= 0xffffff00
                old, pending = pending, None
                if old and old[0] != a[0]: regs[old[0]] = old[1]
                pending = (a[0], value)
                return
        elif op == 'lui': new[a[0]] = number(a[1]) << 16 & M
        elif op == 'move': new[a[0]] = v(a[1])
        elif op == 'not': new[a[0]] = ~v(a[1]) & M
        elif op == 'negu': new[a[0]] = -v(a[1]) & M
        elif op in ('mfhi', 'mflo'): new[a[0]] = regs[op[2:]]
        elif op in ('mult', 'multu', 'div', 'divu'):
            x, y = [v(r) for r in a if r != '$zero'][-2:] if len([r for r in a if r != '$zero']) > 1 else (0, 1)
            if op == 'mult': p = signed(x) * signed(y); new['lo'], new['hi'] = p & M, p >> 32 & M
            elif op == 'multu': p = x * y; new['lo'], new['hi'] = p & M, p >> 32 & M
            else: new['lo'], new['hi'] = (x // y & M, x % y) if y else (M, x)
        else:
            x, y = v(a[1]), v(a[2])
            if op in ('andi', 'ori', 'xori') and not a[2].startswith('$'): y &= 0xffff
            new[a[0]] = {'addu': lambda: x + y, 'addiu': lambda: x + y, 'subu': lambda: x - y, 'and': lambda: x & y,
                         'andi': lambda: x & y, 'or': lambda: x | y, 'ori': lambda: x | y, 'xor': lambda: x ^ y,
                         'xori': lambda: x ^ y, 'nor': lambda: ~(x | y), 'sltu': lambda: x < y, 'sltiu': lambda: x < y,
                         'slt': lambda: signed(x) < signed(y), 'slti': lambda: signed(x) < signed(y),
                         'sll': lambda: x << (y & 31), 'sllv': lambda: x << (y & 31), 'srl': lambda: x >> (y & 31),
                         'srlv': lambda: x >> (y & 31), 'sra': lambda: signed(x) >> (y & 31),
                         'srav': lambda: signed(x) >> (y & 31)}[op]() & M
        pending = settle(pending)
        for r, value in new.items():
            if r != '$zero': regs[r] = value & M

    def settle(p):
        if p and p[0] != '$zero': regs[p[0]] = p[1]

    k = 0
    for _ in range(limit):
        if k >= len(code): trace.append(('off',)); return trace, chosen      # behind a call that does not return
        c = code[k]
        seen.add(k)
        if c.label or not c.jumps: step(c); k += 1; continue
        if pending and pending[0] in c.uses: raise Wrong('load delay: ' + c.text())
        pending = settle(pending)
        go = c.target
        where = [regs[u] for u in c.args if u in regs]
        if c.kind == 'branch': taken = choose(k, 2)
        step(code[k + 1])
        if c.kind == 'branch': trace.append((c.op, where))      # after the delay slot: a store may have moved there
        if c.kind == 'branch': k = at[go] if taken else k + 2; continue
        if c.kind == 'jump' and go in at: k = at[go]; continue
        if c.kind == 'away':                                  # the jump table named last
            table = table_at(k)
            trace.append(('table', where))
            k = at[jumps[table][choose(k, len(jumps[table]))]]; continue
        pending = settle(pending)
        arguments = tuple(regs[r] for r in sorted(peephole.passed(c) if c.kind == 'call' else peephole.READS.get(go, peephole.ANY)))
        if c.kind == 'call':
            trace.append(('call', c.args, where, arguments, regs['$sp']))
            version += 1
            for r in peephole.CALLER: regs[r] = pick(seed, 'call', len(trace), r)
            k += 2; continue
        kept = tuple(regs[r] for r in sorted(peephole.CALLEE))
        trace.append(('end', c.args, kept, (regs['$2'], regs['$3']) if c.kind == 'return' else arguments)); return trace, chosen
    trace.append(('long',)); return trace, chosen


def main():
    before, after = (pathlib.Path(p).read_text() for p in sys.argv[1:3])
    rounds = int(sys.argv[3]) if len(sys.argv) > 3 else 40
    names = sorted(set(re.findall(r'%(?:hi|lo)\(([$\w.]+?)(?:[+-]\d+)?\)', before + after)))
    addresses = {n: 0x80012340 + 0x2f4c * i & ~3 for i, n in enumerate(names)}
    peephole.learn(before)
    old, new, jumps = functions(before), functions(after), tables(before)
    jumps = {n: t for n, t in jumps.items() if n in addresses}
    assert old.keys() == new.keys() and old
    covered = reached = instructions = visited = 0
    for name in old:
        text = lambda code: [c.text() for c in code]
        if text(old[name]) == text(new[name]): continue
        seen, ways = set(), set()
        for seed in range(rounds):
            a, chosen = run(old[name], (name, seed), addresses, jumps, set(), ways, None)
            b, _ = run(new[name], (name, seed), addresses, jumps, seen, None, chosen)
            if a[-1] == ('long',) or b[-1] == ('long',): n = min(len(a), len(b)) - 1; a, b = a[:n], b[:n]
            if a != b:
                at = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
                raise SystemExit('%s, run %d: event %d\n  %r\n  %r' % (name, seed, at, a[at:at + 1], b[at:at + 1]))
            reached += len(a)
        covered += 1
        every = {k for k, c in enumerate(new[name]) if not c.label and not (k and new[name][k - 1].jumps)}
        instructions += len(every); visited += len(every & seen)
        if '-v' in sys.argv: print('%-28s %4d of %4d' % (name, len(every & seen), len(every)))
    print('peephole: %d of %d functions changed, the same in %d runs each (%d events, %d%% of the instructions)' %
          (covered, len(old), rounds, reached, 100 * visited // instructions))


if __name__ == '__main__': main()
