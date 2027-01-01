//! Programs that unpack themselves or that a loader unpacks: `psx_unpack.py` of ps1-mmce.

use crate::cpu::{self, word, Bus, Cpu, Halt, Regs, Why, RAM, STOP};
use std::rc::Rc;

pub const MAX_STEPS: u64 = 400_000_000;
const MASK: u32 = RAM as u32 - 1;

/// Memory when a stage was entered: where, its registers, memory now and that of the stage before.
pub struct Stage {
    pub pc: u32,
    pub r: Regs,
    pub now: Rc<Vec<u8>>,
    pub before: Rc<Vec<u8>>,
}

/// Keeps track of the code that is entered: a new stage is a jump into what was not there when
/// the running stage was entered.
pub struct Stages {
    pub base: Rc<Vec<u8>>,
}

impl Stages {
    pub fn new(cpu: &Cpu) -> Self {
        Self {
            base: Rc::new(cpu.mem.clone()),
        }
    }

    /// A block runs for the first time: is it a new stage?
    pub fn enter(&mut self, cpu: &Cpu, pc: u32, size: u32) -> Option<Stage> {
        let from = (pc & MASK) as usize;
        let to = from + size as usize;
        if cpu::part(&cpu.mem, from, to) == cpu::part(&self.base, from, to) {
            return None;
        }
        let now = Rc::new(cpu.mem.clone());
        let before = std::mem::replace(&mut self.base, Rc::clone(&now));
        Some(Stage {
            pc,
            r: cpu.r,
            now,
            before,
        })
    }
}

struct Machine<'a> {
    cpu: Cpu,
    seen: Stages,
    stages: Vec<Stage>,
    callers: Vec<Regs>, // registers at each Exec
    cancel: &'a dyn Fn() -> bool,
}

impl Bus for Machine<'_> {
    fn cpu(&mut self) -> &mut Cpu {
        &mut self.cpu
    }

    fn syscall(&mut self) -> Result<(), Halt> {
        if self.cpu.r[4] > 2 {
            return Err(STOP);
        }
        if self.cpu.r[4] == 1 {
            self.cpu.r[2] = 1;
        }
        Ok(())
    }
}

impl Machine<'_> {
    /// The few BIOS calls that a program may make while it unpacks.
    fn bios(&mut self, table: u32) -> Result<u32, Halt> {
        let call = (table, self.cpu.r[9] & 0xff);
        let mut a = [self.cpu.r[4], self.cpu.r[5], self.cpu.r[6], self.cpu.r[7]];
        match call {
            // memcpy, memset, bzero, bcopy
            (0xa0, 0x2a | 0x2b | 0x28 | 0x27) => {
                if call.1 == 0x27 {
                    a.swap(0, 1);
                }
                let n = if call.1 == 0x28 { a[1] } else { a[2] };
                if n < RAM as u32 {
                    for i in 0..n {
                        let v = match call.1 {
                            0x2a | 0x27 => cpu::load(self, a[1].wrapping_add(i), 1)?,
                            0x2b => a[1],
                            _ => 0,
                        };
                        cpu::store(self, a[0].wrapping_add(i), 1, v)?;
                    }
                }
                self.cpu.r[2] = a[0];
            }
            // Exec: a header without its first 16 bytes, argc, argv
            (0xa0, 0x43) => {
                let mut head = [0; 10];
                for (i, field) in head.iter_mut().enumerate() {
                    *field = cpu::load(self, a[0].wrapping_add(4 * i as u32), 4)?;
                }
                let [pc, gp, _, _, _, _, bss, size, sp, more] = head;
                self.callers.push(self.cpu.r);
                if size & 0xffe0_0000 == 0 {
                    for i in 0..size {
                        cpu::store(self, bss.wrapping_add(i), 1, 0)?;
                    }
                }
                if sp != 0 {
                    self.cpu.r[29] = sp.wrapping_add(more);
                    self.cpu.r[30] = self.cpu.r[29];
                }
                self.cpu.r[4] = a[1];
                self.cpu.r[5] = a[2];
                self.cpu.r[28] = gp;
                self.cpu.flush();
                return Ok(pc);
            }
            (0xa0, 0x39 | 0x3f) => {} // InitHeap, printf
            (0xa0, 0x44) => self.cpu.flush(),
            _ => return Err(STOP),
        }
        Ok(self.cpu.r[31])
    }

    /// Runs until the program does something that is not modelled, or the limit.
    fn run(&mut self, limit: u64) -> Halt {
        match self.go(limit) {
            Ok(()) => Halt::Stop(Why::Limit),
            Err(halt) => halt,
        }
    }

    fn go(&mut self, limit: u64) -> Result<(), Halt> {
        let mut pc = self.cpu.pc;
        let mut look = self.cpu.steps;
        while self.cpu.steps < limit {
            let block = match self.cpu.blocks.get(&pc) {
                Some(block) => Rc::clone(block),
                None => {
                    if self.cpu.steps >= look {
                        look = self.cpu.steps + 100_000;
                        if (self.cancel)() {
                            return Err(Halt::Stop(Why::Cancelled));
                        }
                    }
                    let p = pc & 0x1fff_ffff;
                    if matches!(p, 0xa0 | 0xb0 | 0xc0) {
                        pc = self.bios(p)?;
                        continue;
                    }
                    if pc & 3 != 0 || !(0x10000..RAM as u32).contains(&p) {
                        return Err(STOP);
                    }
                    let block = Rc::new(self.cpu.translate(pc, false));
                    if let Some(stage) = self.seen.enter(&self.cpu, pc, block.size) {
                        self.stages.push(stage);
                    }
                    if stands(&self.cpu, p) {
                        return Err(STOP); // no interrupt comes here
                    }
                    self.cpu.blocks.insert(pc, Rc::clone(&block));
                    block
                }
            };
            self.cpu.steps += block.count;
            pc = cpu::execute(self, &block)?;
        }
        Ok(())
    }
}

/// Is there a jump to itself?
pub fn stands(cpu: &Cpu, p: u32) -> bool {
    let w = cpu.peek(p, 4);
    (w == Some(0x1000_ffff)
        || w == Some(0x0401_ffff)
        || w == Some(0x0800_0000 | p >> 2 & 0x3ff_ffff))
        && cpu.peek(p.wrapping_add(4), 4) == Some(0)
}

/// Does the PS-X EXE have what every CD library has: the CD chip's addresses, as words or in
/// instructions?
pub fn cd_words(exe: &[u8]) -> bool {
    let words: Vec<u32> = cpu::part(exe, 0x800, exe.len())
        .chunks_exact(4)
        .map(|c| word(c, 0))
        .collect();
    let mut chip = Vec::new();
    for &x in &words {
        let address = x & 0x1fff_ffff;
        if x & 0x1fff_fffc == 0x1f80_1800
            && matches!(x >> 29, 0 | 4 | 5)
            && !chip.contains(&address)
        {
            chip.push(address);
        }
    }
    if chip.len() >= 3 {
        return true;
    }
    words.iter().enumerate().any(|(i, &x)| {
        x >> 21 == 0x1e0 // lui
            && matches!(x & 0xffff, 0x1f80 | 0xbf80)
            && words[i + 1..(i + 9).min(words.len())].iter().any(|&y| {
                matches!(y >> 26, 9 | 13 | 32 | 36 | 40)
                    && y >> 21 & 31 == x >> 16 & 31
                    && y & 0xfffc == 0x1800
            })
    })
}

/// The stage as a PS-X EXE: what the stage before it wrote, around its entry.
pub fn program(pc: u32, r: &Regs, now: &[u8], before: &[u8]) -> Option<Vec<u8>> {
    const STEP: usize = 2048;
    let mut runs: Vec<(usize, usize)> = Vec::new();
    for at in (0x10000..RAM).step_by(STEP) {
        if now[at..at + STEP] != before[at..at + STEP] {
            match runs.last_mut() {
                Some(run) if at - run.1 <= 0x10000 => run.1 = at + STEP,
                _ => runs.push((at, at + STEP)),
            }
        }
    }
    let entry = (pc & MASK) as usize;
    let &(lo, hi) = runs.iter().find(|(a, b)| (*a..*b).contains(&entry))?;
    let mut exe = vec![0; 2048];
    exe[..8].copy_from_slice(b"PS-X EXE");
    for (at, value) in [
        (0x10, pc),
        (0x14, r[28]),
        (0x18, lo as u32 | 0x8000_0000),
        (0x1c, (hi - lo) as u32),
        (0x30, r[29]),
    ] {
        exe[at..at + 4].copy_from_slice(&value.to_le_bytes());
    }
    exe.extend_from_slice(&now[lo..hi]);
    Some(exe)
}

/// A PS-X EXE with a compact inner header followed by byte-pair encoded text.
pub fn bpe_program(exe: &[u8]) -> Option<Vec<u8>> {
    const HEADER: usize = 2048;
    const INNER_HEADER: usize = 512;
    if !exe.starts_with(b"PS-X EXE") {
        return None;
    }
    let body = exe.get(HEADER..)?.get(..word(exe, 0x1c) as usize)?;
    if !body.starts_with(b"PS-X EXE") || body.get(INNER_HEADER + 4..INNER_HEADER + 8)? != b"BPE\x1a"
    {
        return None;
    }
    let (entry, base, length) = (word(exe, 0x10), word(exe, 0x18), word(exe, 0x1c));
    let (pc, to, size) = (word(body, 0x10), word(body, 0x18), word(body, 0x1c));
    let load_end = to.checked_add(size)?;
    if !(base..base.checked_add(length)?).contains(&entry)
        || !(0x8001_0000..0x8020_0000).contains(&base)
        || to < 0x8001_0000
        || !(to..load_end).contains(&pc)
        || load_end > base
        || (pc | to | size) & 3 != 0
        || size != word(body, INNER_HEADER)
    {
        return None;
    }

    let mut inner = Vec::with_capacity(HEADER + size as usize);
    inner.extend_from_slice(&body[..INNER_HEADER]);
    inner.resize(HEADER, 0);
    let mut pos = INNER_HEADER + 8;
    let end = HEADER + size as usize;
    loop {
        let count = u32::from_le_bytes(body.get(pos..pos + 4)?.try_into().ok()?) as usize;
        pos += 4;
        if count == 0 {
            return (inner.len() == end && cd_words(&inner)).then_some(inner);
        }
        if count > 2048 || count > end - inner.len() {
            return None;
        }
        let mut bytes = body.get(pos..)?.iter().copied();
        bpe_block(&mut bytes, count, &mut inner)?;
        pos = (body.len() - bytes.len()).next_multiple_of(4);
    }
}

fn bpe_block(bytes: &mut impl Iterator<Item = u8>, count: usize, out: &mut Vec<u8>) -> Option<()> {
    let mut pairs = [None; 256];
    let mut index = 0;
    while index < pairs.len() {
        let mut length = usize::from(bytes.next()?) + 1;
        if length > 128 {
            // A high control byte skips literals, then defines one symbol if the table continues.
            index += length - 128;
            length = usize::from(index < pairs.len());
        }
        for (symbol, entry) in pairs.get_mut(index..index + length)?.iter_mut().enumerate() {
            let left = bytes.next()?;
            if usize::from(left) != index + symbol {
                *entry = Some((left, bytes.next()?));
            }
        }
        index += length;
    }
    let mut stack = Vec::new();
    for _ in 0..count {
        let mut symbol = stack.pop().or_else(|| bytes.next())?;
        while let Some((left, right)) = pairs[usize::from(symbol)] {
            if stack.len() == pairs.len() {
                return None; // A cyclic dictionary cannot finish producing a symbol.
            }
            stack.push(right);
            symbol = left;
        }
        out.push(symbol);
    }
    stack.is_empty().then_some(())
}

/// The programs inside the PS-X EXE `exe`, in the order they run.
fn programs(exe: &[u8], limit: u64, cancel: &dyn Fn() -> bool) -> Vec<Vec<u8>> {
    if let Some(inner) = bpe_program(exe) {
        return vec![inner];
    }
    let mut found: Vec<Vec<u8>> = Vec::new();
    if cd_words(exe) {
        return found;
    }
    let Some(cpu) = Cpu::new(exe) else {
        return found;
    };
    let mut machine = Machine {
        seen: Stages::new(&cpu),
        cpu,
        stages: Vec::new(),
        callers: Vec::new(),
        cancel,
    };
    loop {
        if machine.run(limit) == Halt::Stop(Why::Cancelled) {
            return found;
        }
        let inside = machine
            .stages
            .iter()
            .rev()
            .filter_map(|s| program(s.pc, &s.r, &s.now, &s.before))
            .find(|p| cd_words(p));
        let Some(inside) = inside else {
            return found;
        };
        if found.contains(&inside) {
            return found;
        }
        found.push(inside);
        let Some(caller) = machine.callers.pop() else {
            return found;
        };
        machine.cpu.r = caller; // Exec returns 1
        machine.cpu.r[2] = 1;
        machine.cpu.pc = machine.cpu.r[31];
        machine.stages.clear();
    }
}

/// The last program inside the PS-X EXE `exe`, or None: it is none that unpacks itself.
/// A stopped job finds nothing: the caller looks whether it was stopped.
pub fn unpack(exe: &[u8], cancel: &dyn Fn() -> bool) -> Option<Vec<u8>> {
    programs(exe, MAX_STEPS, cancel).pop()
}

/// LZO1X: the at most `size` bytes that are packed in `b` from `at` on, and where that ends.
fn lzo1x(b: &[u8], at: usize, size: usize) -> Option<(Vec<u8>, usize)> {
    let byte = |p: usize| b.get(p).map(|&v| usize::from(v));
    let longer = |p: &mut usize, mut n: usize| -> Option<usize> {
        while byte(*p)? == 0 {
            n += 255;
            *p += 1;
        }
        *p += 1;
        Some(n + byte(*p - 1)?)
    };
    let mut out = Vec::new();
    let mut p = at;
    let mut state = 0; // bytes copied as they are just before: 0 to 3, 4: more
    if byte(p)? > 17 {
        let n = byte(p)? - 17;
        p += 1;
        out.extend_from_slice(cpu::part(b, p, p + n));
        p += n;
        state = n.min(4);
    }
    loop {
        let t = byte(p)?;
        p += 1;
        if t < 16 && state == 0 {
            let n = if t != 0 { t + 3 } else { longer(&mut p, 18)? };
            out.extend_from_slice(cpu::part(b, p, p + n));
            p += n;
            state = 4;
            continue;
        }
        let (back, n);
        if t < 16 {
            back = (t >> 2) + (byte(p)? << 2) + if state < 4 { 1 } else { 2049 };
            n = if state < 4 { 2 } else { 3 };
            state = t & 3;
            p += 1;
        } else if t < 64 {
            let far;
            if t >= 32 {
                n = if t & 31 != 0 {
                    (t & 31) + 2
                } else {
                    longer(&mut p, 33)?
                };
                far = 1;
            } else {
                n = if t & 7 != 0 {
                    (t & 7) + 2
                } else {
                    longer(&mut p, 9)?
                };
                far = 16384 + ((t & 8) << 11);
            }
            let w = byte(p)? | byte(p + 1)? << 8;
            p += 2;
            back = far + (w >> 2);
            state = w & 3;
            if t < 32 && back == 16384 {
                return (out.len() <= size).then_some((out, p));
            }
        } else {
            back = (byte(p)? << 3) + (t >> 2 & 7) + 1;
            n = (t >> 5) + 1;
            state = t & 3;
            p += 1;
        }
        if back > out.len() || out.len() + n + state > size {
            return None;
        }
        for _ in 0..n {
            out.push(out[out.len() - back]);
        }
        out.extend_from_slice(cpu::part(b, p, p + state));
        p += state;
    }
}

/// Data packed in pieces of 32 KiB, {bytes, bytes packed, LZO1X}, ended by 0 bytes: the data and
/// where that ends.
fn pieces(b: &[u8], mut at: usize) -> Option<(Vec<u8>, usize)> {
    let mut out = Vec::new();
    while at + 4 <= b.len() && b[at..at + 4] != [0; 4] {
        let size = word(b, at) as usize;
        let mut n = [0; 4];
        let there = cpu::part(b, at + 4, at + 8);
        n[..there.len()].copy_from_slice(there);
        let n = u32::from_le_bytes(n) as usize;
        if size > 0x8000 {
            return None;
        }
        let (data, end) = lzo1x(b, at + 8, size)?;
        if data.len() != size || end != at + 8 + n {
            return None;
        }
        out.extend_from_slice(&data);
        at = end;
    }
    (at + 4 <= b.len()).then_some((out, at + 4))
}

/// The header is the first thing in a piece: 9 bytes as they are.
pub const PACKED: &[u8] = b"\x1aPS-X EXE";

/// The PS-X EXE that Ubi Soft's loader makes of `b`: its header in one list of pieces, its text
/// in the next one.
pub fn packed_program(b: &[u8]) -> Option<Vec<u8>> {
    let (mut head, end) = pieces(b, 0)?;
    if head.len() != 2048 || &head[..8] != b"PS-X EXE" {
        return None;
    }
    let (pc, to, size) = (word(&head, 0x10), word(&head, 0x18), word(&head, 0x1c));
    let (text, _) = pieces(b, end)?;
    if size == 0
        || size as usize > text.len()
        || size & 3 != 0
        || !(u64::from(to)..u64::from(to) + u64::from(size)).contains(&u64::from(pc))
    {
        return None;
    }
    head.extend_from_slice(&text[..size as usize]);
    Some(head)
}
