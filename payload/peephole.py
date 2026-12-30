"""What llc leaves on the table for a MIPS I resident that is short of room.

llc's assembly text goes in and comes out, function by function:
  - lui r,HI / ori a,r,LO / lw x,0(a) (every hardware register) becomes lui r,HI / lw x,LO(r); the same for
    lui r,%hi(s) / addiu a,r,%lo(s) / lw x,8(a), as LLVM does not fold offsets into a MIPS global's address;
  - a nop after a load or a branch is replaced by an instruction that may run there.
Only code whose registers are known is touched: the liveness of every register is worked out over the whole
function, and inline assembly, unknown instructions and jumps to unknown places count as "everything is read".
Memory accesses are never reordered. tools/verify_isa.py checks the load delays of the linked result."""
import re

CALLER = {'$1', '$2', '$3', '$4', '$5', '$6', '$7', '$8', '$9', '$10', '$11', '$12', '$13', '$14', '$15', '$24', '$25', '$ra', 'hi', 'lo'}
CALLEE = {'$16', '$17', '$18', '$19', '$20', '$21', '$22', '$23', '$fp', '$sp', '$gp'}
ALL = CALLER | CALLEE
ARGUMENTS = {'$4', '$5', '$6', '$7'}
ANY = CALLER - {'$1', '$2', '$25', '$ra', 'hi', 'lo'}      # LLVM passes the fifth and later ones of its own (fastcc) functions in these
READS = {}                               # function of this file: the arguments it reads (learn)
LOADS = {'lw', 'lh', 'lhu', 'lb', 'lbu', 'lwl', 'lwr'}
STORES = {'sw', 'sh', 'sb', 'swl', 'swr'}
THREE = {'addu', 'subu', 'and', 'or', 'xor', 'nor', 'sltu', 'slt', 'sllv', 'srlv', 'srav',
         'addiu', 'andi', 'ori', 'xori', 'sltiu', 'slti', 'sll', 'srl', 'sra', 'move', 'not', 'negu', 'lui'}
COMPARE = {'beqz': 1, 'bnez': 1, 'bltz': 1, 'bgez': 1, 'blez': 1, 'bgtz': 1, 'beq': 2, 'bne': 2}


class Ins:
    def __init__(self, op, args):
        self.op, self.args = op, args
        self.label = self.opaque = None      # a label, or lines that are kept as they are
        self.defs, self.uses, self.kind, self.target = set(), set(), 'alu', None
        self.memory = None                   # offset, base
        regs = lambda xs: {x for x in xs if x.startswith('$') and re.fullmatch(r'\$(\d+|sp|fp|gp|ra|zero)', x)}
        if op == 'nop': self.kind = 'nop'
        elif op in LOADS | STORES:
            m = re.fullmatch(r'(.*)\((\$\w+)\)', args[1])
            if not m: raise ValueError(op, args)
            self.memory = m[1], m[2]
            if op in LOADS:
                self.kind, self.defs, self.uses = 'load', {args[0]}, {m[2]}
                if op in ('lwl', 'lwr'): self.uses.add(args[0])
            else: self.kind, self.uses = 'store', regs(args[:1]) | {m[2]}
        elif op in THREE: self.defs, self.uses = regs(args[:1]), regs(args[1:])
        elif op in ('mult', 'multu', 'div', 'divu'): self.kind, self.defs, self.uses = 'hilo', {'hi', 'lo'}, regs(args)
        elif op in ('mfhi', 'mflo'): self.kind, self.defs, self.uses = 'hilo', regs(args), {op[2:]}
        elif op in COMPARE:
            n = COMPARE[op]
            self.kind, self.uses, self.target = 'branch', regs(args[:n]), args[n]
        elif op in ('j', 'b'): self.kind, self.target = 'jump', args[0]
        elif op == 'jal': self.kind, self.uses = 'call', set()
        elif op == 'jalr': self.kind, self.uses = 'call', regs(args)
        elif op == 'jr': self.kind, self.uses = 'return' if args[0] == '$ra' else 'away', regs(args)
        else: self.kind, self.uses = 'opaque', set(ALL)
        self.defs.discard('$zero'); self.uses.discard('$zero')

    def text(self):
        if self.opaque is not None: return self.opaque
        if self.label is not None: return self.label + ':'
        return '\t' + self.op + ('\t' + ', '.join(self.args) if self.args else '')

    jumps = property(lambda self: self.kind in ('branch', 'jump', 'call', 'return', 'away'))
    straight = property(lambda self: self.label is None and self.opaque is None and self.kind in ('alu', 'load', 'store', 'hilo', 'nop'))


def parse(lines):
    code, block = [], None
    for line in lines:
        s = line.split('#')[0].strip() if not line.strip().startswith('#') else ''
        if line.strip() == '#APP': block = [line]; continue
        if block is not None:
            block.append(line)
            if line.strip() == '#NO_APP':
                if any(l.strip() for l in block[1:-1]):       # empty: only hides a value from the compiler
                    i = Ins('asm', []); i.opaque = '\n'.join(block); code.append(i)
                block = None
            continue
        m = re.fullmatch(r'([$\w.]+):', s)
        if m:
            i = Ins('nop', []); i.kind = 'label'; i.label = m[1]; code.append(i); continue
        if not s: continue
        if s.startswith('.'):
            if s.startswith(('.set', '.mask', '.fmask', '.frame', '.insn')): continue
            raise ValueError('directive in a function: ' + s)
        op, _, rest = s.partition('\t')
        code.append(Ins(op, [a.strip() for a in rest.split(',')] if rest else []))
    return code


def passed(call):
    """Registers the called function reads: known for a function of this file; one from elsewhere, or behind a pointer,
    has the four of the ABI."""
    return READS.get(call.args[0], ARGUMENTS) if call.op == 'jal' else ARGUMENTS


def bodies(lines):
    """Name, first line and end of every function."""
    k = 0
    while k < len(lines):
        m = re.match(r'\t\.ent\t([\w.]+)', lines[k])
        k += 1
        if not m: continue
        end = next(j for j in range(k, len(lines)) if re.match(r'\t\.end\t' + re.escape(m[1]) + r'\b', lines[j]))
        yield m[1], k, end
        k = end


def learn(text):
    """What each function reads that it did not write. From "everything" down: the second round knows the callees."""
    lines = text.split('\n')
    code = {name: parse(lines[k:end]) for name, k, end in bodies(lines)}
    READS.clear()
    READS.update({name: set(ANY) for name in code})
    far = jump_tables(text)
    for c in (c for body in code.values() for c in body if c.opaque is not None):   # reads what it names
        c.uses = {r for r in re.findall(r'\$\w+', c.opaque)} | (ARGUMENTS if re.search(r'\b(jalr?|syscall)\b', c.opaque) else set())
    for _ in range(4): READS.update({name: liveness(c, far, set())[0][0] & ANY | ARGUMENTS for name, c in code.items()})


def liveness(code, far, result=frozenset(('$2', '$3'))):
    """live[i]: registers whose value before instruction i is still read. out[i]: the same after it, wherever
    that is. far: labels that jump tables name."""
    at = {c.label: k for k, c in enumerate(code) if c.label}
    n = len(code)
    live, out = [set() for _ in range(n + 1)], [set() for _ in range(n + 1)]
    live[n] = set(ALL)
    changed = True
    while changed:
        changed = False
        for k in range(n - 1, -1, -1):
            c, before = code[k], code[k - 1] if k else None
            if before is not None and before.jumps:          # a delay slot: from here where the jump goes
                if before.kind == 'branch': o = live[at[before.target]] | live[k + 1]
                elif before.kind == 'jump': o = live[at[before.target]] if before.target in at else CALLEE | {'$ra'} | READS.get(before.target, ALL)
                elif before.kind == 'call': o = (live[k + 1] - CALLER) | passed(before)
                elif before.kind == 'return': o = CALLEE | result
                else: o = set().union(*(live[at[l]] for l in far if l in at)) or set(ALL)
            else: o = live[k + 1]
            new = (o - c.defs) | c.uses
            if new != live[k] or o != out[k]: live[k], out[k], changed = new, set(o), True
    return live, out


def constants(code, far):
    """For every instruction the registers that hold something known before it: the operand of a lui, or the
    address of a variable (&name)."""
    at = {c.label: k for k, c in enumerate(code) if c.label}
    n = len(code)
    state = [None] * (n + 1)                                  # None: not reached yet
    work = [(0, {})] + [(at[l], {}) for l in far if l in at]
    while work:
        k, s = work.pop()
        if k >= n: continue
        old = state[k]
        new = s if old is None else {r: v for r, v in old.items() if s.get(r) == v}
        if old is not None and new == old: continue
        state[k] = new
        c, after = code[k], dict(new)
        for r in c.defs: after.pop(r, None)
        if c.opaque is not None: after = {}
        if c.op == 'lui': after[c.args[0]] = c.args[1]
        if c.op == 'move' and c.args[1] in new: after[c.args[0]] = new[c.args[1]]
        if c.op == 'addiu' and c.args[2].startswith('%lo(') and new.get(c.args[1]) == '%hi' + c.args[2][3:]:
            after[c.args[0]] = '&' + c.args[2][4:-1]
        before = code[k - 1] if k else None
        if before is not None and before.jumps:
            if before.kind in ('branch', 'jump') and before.target in at: work.append((at[before.target], after))
            if before.kind == 'call': after = {r: v for r, v in after.items() if r not in CALLER}
            if before.kind in ('branch', 'call'): work.append((k + 1, after))
        else: work.append((k + 1, after))
    return state


def in_slot(code, k): return k > 0 and code[k - 1].jumps


def bases(code, k, reg, out):
    """The accesses at n(reg) after instruction k that are the only readers of its value; None if others are."""
    found = []
    while True:
        k += 1
        if k >= len(code): return None
        c = code[k]
        if c.label or c.opaque is not None or c.kind == 'opaque': return None
        if reg in c.uses:
            if not c.memory or c.memory[1] != reg or (c.kind == 'store' and c.args[0] == reg) or c.op in ('lwl', 'lwr'): return None
            if not re.fullmatch(r'-?\d+', c.memory[0]): return None
            found.append(k)
        if reg in c.defs or reg not in out[k]: return found
        if in_slot(code, k): return None                      # still read, but where?


def readdress(c, offset, base):
    c.args[1] = '%s(%s)' % (offset, base)
    c.__init__(c.op, c.args)


def remove(code, k):
    """Out with an instruction; a nop if it kept a load from its reader."""
    rest = code[:k] + code[k + 1:]
    code[k:k + 1] = [Ins('nop', [])] if code[k - 1].kind == 'load' and delayed(rest, k - 1, {}) else []


def fold(code, far):
    live, out = liveness(code, far)
    known = constants(code, far)
    at = {c.label: k for k, c in enumerate(code) if c.label}
    for k, c in enumerate(code):
        if c.label or c.opaque is not None or in_slot(code, k) or len(c.args) != 3: continue
        a, b, value = c.args
        if c.op == 'ori' and value.isdigit() and known[k] and known[k].get(b, '').isdigit():
            uses = bases(code, k, a, out)
            if not uses: continue
            offsets = [int(value) + int(code[u].memory[0]) for u in uses]
            if not all(0 <= o < 0x8000 for o in offsets): continue
            if any(b in code[j].defs for j in range(k + 1, uses[-1])): continue
            for u, o in zip(uses, offsets): readdress(code[u], str(o), b)
            remove(code, k)
            return True
        m = re.fullmatch(r'%lo\(([$\w.]+)\)', value) if c.op == 'addiu' else None
        if not m: continue
        uses = bases(code, k, a, out)
        if not uses: continue
        offsets = [int(code[u].memory[0]) for u in uses]
        if any(b in code[j].defs for j in range(k + 1, uses[-1])) and a != b: continue
        if a == b and len(uses) > 1 and any(offsets): continue
        if any(offsets):
            # the upper half must be of the same address: its lui, and nobody else reading it
            if len(uses) != 1 or (a != b and b in out[k]): continue
            j = k - 1
            while j >= 0 and code[j].straight and not in_slot(code, j) and b not in code[j].defs | code[j].uses: j -= 1
            if j < 0 or code[j].op != 'lui' or code[j].args != [b, '%%hi(%s)' % m[1]] or code[j].label: continue
            if in_slot(code, j) and (code[j - 1].kind != 'branch' or b in live[at[code[j - 1].target]]): continue
            name = '%s%+d' % (m[1], offsets[0])
            code[j].args[1] = '%%hi(%s)' % name
        else: name = m[1]
        for u in uses: readdress(code[u], '%%lo(%s)' % name, b)
        remove(code, k)
        return True
    return False


def apart(x, y):
    """May x and y change places? (Neither jumps.)"""
    if x.defs & (y.uses | y.defs) or y.defs & x.uses: return False
    return not (x.memory and y.memory) and 'hilo' not in (x.kind, y.kind)


def harmless(c, known):
    """May run although the program goes another way: no store, and a load only from an address that is there."""
    if c.kind != 'load': return c.kind == 'alu'
    offset, base = c.memory
    value = known.get(base, '')
    return c.op not in ('lwl', 'lwr') and (base == '$sp' or value == '%hi' + offset[3:] or
                                           (value.startswith('&') and offset.isdigit()))


def first(code, k):
    while k < len(code) and code[k].label: k += 1
    return code[k] if k < len(code) else None


def delayed(code, k, at):
    """Would a load at place k (loading what code[k] loads) be read too early by what runs next?"""
    c = code[k]
    if c.kind != 'load': return False
    reg = c.args[0]
    after = [k + 1]
    if in_slot(code, k):
        jump = code[k - 1]
        if jump.kind not in ('branch', 'jump') or jump.target not in at: return True
        after = [at[jump.target]] + ([k + 1] if jump.kind == 'branch' else [])
    for a in after:
        n = first(code, a)
        if n is None or n.opaque is not None: return True
        if {n.op, c.op} == {'lwl', 'lwr'} and n.args[0] == reg != n.memory[1]: continue   # they merge without a delay
        if reg in n.uses: return True
    return False


def renamed(code, j, k, live, out):
    """Copies of the code with the result of code[j] in another register, one that is free from k on."""
    if len(code[j].defs) != 1 or code[j].op in ('lwl', 'lwr'): return []
    reg, readers, n = next(iter(code[j].defs)), [], j
    while True:
        n += 1
        if n >= len(code): return []
        c = code[n]
        if c.label or c.opaque is not None or c.kind in ('opaque', 'hilo') or c.op in ('lwl', 'lwr'): return []
        if reg in c.uses: readers.append(n)
        if c.kind in ('call', 'return', 'away') and (reg in passed(c) | c.uses | {'$2', '$3'} or reg in CALLEE): return []
        if reg in c.defs or reg not in out[n]: break
        if in_slot(code, n): return []
    last = readers[-1] if readers else j
    copies = []
    for r in ('$1', '$2', '$3', '$4', '$5', '$6', '$7', '$8', '$9', '$10', '$11', '$12', '$13', '$14', '$15', '$24'):
        if r == reg or any(r in live[i] or (i < last and r in code[i].defs) for i in range(k, last + 1)): continue
        new = list(code)
        for i in [j] + readers:
            c = code[i]
            args = list(c.args)
            for q, arg in enumerate(args):
                if i != j and q == 0 and c.defs: continue     # its result keeps its place
                if i == j and q != 0: continue
                args[q] = r if arg == reg else arg.replace('(%s)' % reg, '(%s)' % r)
            new[i] = Ins(c.op, args)
        copies.append(new)
        if len(copies) == 3: break
    return copies


def fill(code, far):
    live, out = liveness(code, far)
    known = constants(code, far)
    at = {c.label: k for k, c in enumerate(code) if c.label}
    for k, c in enumerate(code):
        if c.kind != 'nop' or c.label or c.opaque is not None or not k: continue
        before = code[k - 1]
        if before.opaque is not None or before.label: continue
        slot = before.jumps
        if before.kind in ('hilo', 'nop'): continue           # it is there for something else
        if not slot and not delayed(code[:k] + code[k + 1:], k - 1, {l: a - (a > k) for l, a in at.items()}):
            del code[k]; return True                          # no longer needed
        # an earlier instruction, past everything between
        j = k - 1
        while j > 0 and k - j < 12:
            j -= 1
            x = code[j]
            if not x.straight or x.label or x.opaque is not None or in_slot(code, j): break
            if x.kind in ('nop', 'hilo') or any(not apart(x, y) for y in code[j + 1:k] if not y.jumps): continue
            if slot and (x.defs & before.uses or (before.kind in ('call', 'return') and '$ra' in x.defs | x.uses) or
                         (before.kind in ('call', 'return', 'away') and x.kind == 'load')): continue
            new = code[:j] + code[j + 1:k] + [x] + code[k + 1:]
            places = {l: a - (a > j) for l, a in at.items()}
            if delayed(new, k - 1, places) or (j and new[j - 1].kind == 'load' and delayed(new, j - 1, places)): continue
            if any(new[i].kind == 'load' and delayed(new, i, places) for i in range(j, k - 1)): continue
            code[:] = new
            return True
        # a later one, also from behind a branch if the other way does not mind
        if slot and before.kind != 'branch': continue
        crossed = [before] if slot else []
        for j in range(k + 1, min(k + 16, len(code))):
            x = code[j]
            if x.kind == 'branch': crossed.append(x); continue
            if not x.straight or x.label or x.opaque is not None: break
            if in_slot(code, j) or x.kind in ('nop', 'hilo', 'store') and crossed or x.kind in ('nop', 'hilo'): continue
            if crossed and not harmless(x, known[j] or {}): continue
            between = [y for y in code[k + 1:j] if not y.jumps]
            for new in [code] + renamed(code, j, k, live, out):
                y = new[j]
                if before.kind == 'load' and before.defs & (y.uses | y.defs): continue
                if any(not apart(y, z) for z in between): continue
                if any(y.defs & live[at[z.target]] or (z is not before and y.defs & z.uses) for z in crossed): continue
                new = new[:k] + [y] + new[k + 1:j] + new[j + 1:]
                places = {l: a - (a > j) for l, a in at.items()}
                if any(new[i].kind == 'load' and delayed(new, i, places) for i in range(max(k - 1, 0), min(j + 1, len(new)))): continue
                code[:] = new
                return True
    return False


def separate(code):
    """HI and LO: two instructions between reading one and the next multiplication or division."""
    for k in range(len(code) - 1, -1, -1):
        if code[k].op not in ('mfhi', 'mflo'): continue
        n, j = 0, k + 1
        while j < len(code) and n < 2:
            if code[j].op in ('mult', 'multu', 'div', 'divu', 'mthi', 'mtlo'):
                code[j:j] = [Ins('nop', []) for _ in range(2 - n)]
                break
            n, j = n + (code[j].label is None), j + 1


def function(lines, far):
    code = parse(lines)
    while fold(code, far): pass
    while fill(code, far): pass
    separate(code)
    return [c.text() for c in code]


def jump_tables(text):
    far = set(re.findall(r'\((\$[\w.]+)\)', '\n'.join(l for l in text.split('\n') if l.startswith('\t.4byte'))))
    return far | set(re.findall(r'\t\.4byte\t(\$[\w.]+)', text))


def check(text, far):
    """LLVM 23 can lose the copy of a call's result into $1: when tail merging leaves $1 alive across a jump, which is said to
    overwrite it, copy propagation takes the copy for a dead one (iso_read, a failed read went unnoticed). No function returns
    anything in $1, so whoever still reads it after a call has met that."""
    lines = text.split('\n')
    functions = {name: parse(lines[start:end]) for name, start, end in bodies(lines)}
    ends = {name for name, code in functions.items() if not any(c.kind == 'return' or c.kind == 'jump' and c.target in functions for c in code)}
    for name, code in functions.items():
        at = {c.label: k for k, c in enumerate(code) if c.label}
        ways, seen = [k + 2 for k, c in enumerate(code) if c.kind == 'call' and c.args[0] not in ends], set()
        while ways:                      # from behind every call on, as long as nothing has written $1
            k = ways.pop()
            if k in seen or k >= len(code): continue
            seen.add(k)
            c, before = code[k], code[k - 1]
            if '$1' in (re.findall(r'\$\w+', c.opaque) if c.opaque is not None else c.uses) and c.op not in ('lwl', 'lwr'):
                raise SystemExit('%s: LLVM has lost the result of a call before "%s"; build it with -disable-copyprop' % (name, c.text().strip()))
            if '$1' in c.defs or c.kind == 'call': continue
            if before.jumps and before.target in at: ways.append(at[before.target])
            if before.kind not in ('jump', 'return', 'away'): ways.append(k + 1)


def optimise(text):
    lines, out, k = text.split('\n'), [], 0
    far = jump_tables(text)
    learn(text)
    check(text, far)
    for _, start, end in bodies(lines):
        out += lines[k:start]
        body = lines[start:end]
        head = [l for l in body if re.match(r'\t\.(mask|fmask|frame|set)\b', l) and not re.match(r'\t\.set\t(reorder|macro|at)\b', l)]
        out += head + function(body, far) + ['\t.set\tat', '\t.set\tmacro', '\t.set\treorder']
        k = end
    return '\n'.join(out + lines[k:])
