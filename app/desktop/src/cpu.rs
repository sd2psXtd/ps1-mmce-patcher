//! The console's CPU, as `psx_unpack.py` of ps1-mmce models it.
//!
//! Instructions are decoded block by block (up to the next jump and its delay slot) and the
//! decoded block is kept until something writes to its page, as a program must flush the cache
//! before it runs what it wrote. Instruction limits count whole blocks. Both matter: results
//! must be the same as the Python tool's.

use std::collections::HashMap;
use std::hash::{BuildHasherDefault, Hasher};
use std::rc::Rc;

pub const RAM: usize = 0x200000;
const MASK: u32 = RAM as u32 - 1;

pub type Regs = [u32; 34]; // 32: hi, 33: lo

/// Why a run ends.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Why {
    /// Something that is known already is started again.
    Again,
    /// The instruction limit.
    Limit,
    /// The job was stopped.
    Cancelled,
    /// The program did something that is not modelled.
    Other,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Halt {
    Stop(Why),
    /// ReturnFromException.
    Leave,
}

pub const STOP: Halt = Halt::Stop(Why::Other);

/// What is around the CPU.
pub trait Bus {
    fn cpu(&mut self) -> &mut Cpu;
    /// A load of `n` bytes that is neither RAM nor the scratchpad.
    fn load_outside(&mut self, _a: u32, _n: u32) -> Result<u32, Halt> {
        Err(STOP)
    }
    fn store_outside(&mut self, _a: u32, _n: u32, _v: u32) -> Result<(), Halt> {
        Err(STOP)
    }
    fn syscall(&mut self) -> Result<(), Halt>;
}

#[derive(Clone, Copy)]
enum Alu {
    Add,
    Sub,
    And,
    Or,
    Xor,
    Nor,
    Slt,
    Sltu,
    Sll,
    Srl,
    Sra,
}

#[derive(Clone, Copy)]
enum Op {
    Nop,
    /// d = s op t
    Reg(Alu, u8, u8, u8),
    /// d = s op value
    Imm(Alu, u8, u8, u32),
    Load {
        t: u8,
        s: u8,
        off: u32,
        n: u8,
        signed: bool,
    },
    Store {
        t: u8,
        s: u8,
        off: u32,
        n: u8,
    },
    LoadPart {
        t: u8,
        s: u8,
        off: u32,
        left: bool,
    },
    StorePart {
        t: u8,
        s: u8,
        off: u32,
        left: bool,
    },
    Move(u8, u8),
    Multiply(u8, u8, bool),
    Divide(u8, u8, bool),
    Syscall,
    Status(u8),
    SetStatus(u8),
    FromCop2(u8, u8),
    ToCop2(u8, u8),
    LoadCop2(u8, u8, u32),
    StoreCop2(u8, u8, u32),
    Illegal,
}

#[derive(Clone, Copy)]
enum Test {
    Eq(u8, u8),
    Ne(u8, u8),
    Lez(u8),
    Gtz(u8),
    Ltz(u8),
    Gez(u8),
}

enum End {
    Next(u32),
    /// `t` is taken before the link register and the delay slot.
    Jump {
        target: Target,
        link: Option<(u8, u32)>,
        delay: Op,
    },
    /// A branch behind a branch.
    Two {
        first: Test,
        second: Test,
        skip: u32,
        near: u32,
        shown: Op,
        far: u32,
    },
    /// A jump to itself, in the console model.
    Stand(u32),
}

enum Target {
    To(u32),
    Reg(u8),
    Branch(Test, u32, u32),
}

pub struct Block {
    ops: Vec<Op>,
    end: End,
    pub count: u64,
    pub size: u32,
}

impl Block {
    pub fn stand(at: u32, size: u32) -> Self {
        Self {
            ops: Vec::new(),
            end: End::Stand(at),
            count: 0,
            size,
        }
    }

    /// The address if this is a jump to itself.
    pub fn stands(&self) -> Option<u32> {
        match self.end {
            End::Stand(at) => Some(at),
            _ => None,
        }
    }
}

#[derive(Default)]
pub struct PcHasher(u64);

impl Hasher for PcHasher {
    fn finish(&self) -> u64 {
        self.0
    }
    fn write(&mut self, bytes: &[u8]) {
        for &b in bytes {
            self.write_u32(b.into());
        }
    }
    fn write_u32(&mut self, v: u32) {
        self.0 = (u64::from(v >> 2) ^ self.0).wrapping_mul(0x9e37_79b9_7f4a_7c15);
    }
}

pub struct Cpu {
    pub r: Regs,
    pub mem: Vec<u8>, // RAM and 4 bytes behind it
    pad: [u8; 0x404],
    pub sr: u32,
    pub pc: u32,
    pub steps: u64,
    /// The console model looks at its devices when `steps` gets here.
    pub until: u64,
    pub cop2: [u32; 64],
    pub blocks: HashMap<u32, Rc<Block>, BuildHasherDefault<PcHasher>>,
    pages: Vec<Vec<u32>>,
}

pub fn word(bytes: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([bytes[at], bytes[at + 1], bytes[at + 2], bytes[at + 3]])
}

/// `bytes[from..to]` as far as there is something.
pub fn part(bytes: &[u8], from: usize, to: usize) -> &[u8] {
    let to = to.min(bytes.len());
    &bytes[from.min(to)..to]
}

impl Cpu {
    /// None: `exe` is not a PS-X EXE that fits.
    pub fn new(exe: &[u8]) -> Option<Self> {
        if exe.len() < 0x800 || &exe[..8] != b"PS-X EXE" {
            return None;
        }
        let (pc, gp) = (word(exe, 0x10), word(exe, 0x14));
        let to = (word(exe, 0x18) & 0x1fff_ffff) as usize;
        let size = word(exe, 0x1c) as usize;
        let stack = word(exe, 0x30).wrapping_add(word(exe, 0x34));
        if to + size > RAM || to < 0x10000 || size > exe.len() - 0x800 {
            return None;
        }
        let mut mem = vec![0; RAM + 4];
        mem[to..to + size].copy_from_slice(&exe[0x800..0x800 + size]);
        let mut r = [0; 34];
        r[28] = gp;
        r[29] = if stack == 0 { 0x801f_fff0 } else { stack };
        r[31] = 0x8000_0100; // returning ends the run
        Some(Self {
            r,
            mem,
            pad: [0; 0x404],
            sr: 0x401,
            pc,
            steps: 0,
            until: 0,
            cop2: [0; 64],
            blocks: HashMap::default(),
            pages: vec![Vec::new(); RAM >> 10],
        })
    }

    /// None: neither RAM nor the scratchpad.
    pub fn peek(&self, a: u32, n: u32) -> Option<u32> {
        let p = a & 0x1fff_ffff;
        let (memory, at): (&[u8], usize) = if p < 0x80_0000 {
            (&self.mem, (p & MASK) as usize)
        } else if (0x1f80_0000..0x1f80_0400).contains(&p) {
            (&self.pad, (p & 0x3ff) as usize)
        } else {
            return (a & 0xffff_fff0 == 0xfffe_0130).then_some(0);
        };
        Some(match n {
            1 => memory[at].into(),
            2 => u16::from_le_bytes([memory[at], memory[at + 1]]).into(),
            3 => {
                u32::from(memory[at])
                    | u32::from(memory[at + 1]) << 8
                    | u32::from(memory[at + 2]) << 16
            }
            _ => word(memory, at),
        })
    }

    /// False: neither RAM nor the scratchpad.
    fn poke(&mut self, a: u32, n: u32, v: u32) -> bool {
        let p = a & 0x1fff_ffff;
        if self.sr & 0x10000 != 0 {
            return true; // cache isolated: not to memory
        }
        let n = n as usize;
        let bytes = v.to_le_bytes();
        if p < 0x80_0000 {
            let at = (p & MASK) as usize;
            self.mem[at..at + n].copy_from_slice(&bytes[..n]);
            self.drop_page(at >> 10);
        } else if (0x1f80_0000..0x1f80_0400).contains(&p) {
            let at = (p & 0x3ff) as usize;
            self.pad[at..at + n].copy_from_slice(&bytes[..n]);
        } else {
            return a & 0xffff_fff0 == 0xfffe_0130;
        }
        true
    }

    pub fn drop_page(&mut self, page: usize) {
        if !self.pages[page].is_empty() {
            for start in std::mem::take(&mut self.pages[page]) {
                self.blocks.remove(&start);
            }
        }
    }

    pub fn flush(&mut self) {
        self.blocks.clear();
        self.pages.iter_mut().for_each(Vec::clear);
    }

    fn fetch(&self, a: u32) -> u32 {
        let at = (a & MASK) as usize;
        word(&self.mem, at.min(RAM))
    }

    /// The instructions from `start` to the next jump and its delay slot.
    /// `console`: with the coprocessor registers that the console model has.
    pub fn translate(&mut self, start: u32, console: bool) -> Block {
        let mut pc = start;
        let mut ops = Vec::new();
        let mut count = 0;
        let end = loop {
            let w = self.fetch(pc);
            let (op, rs, rt, function) = (w >> 26, field(w, 21), field(w, 16), w & 63);
            count += 1;
            if !(matches!(op, 1..=7) || op == 0 && matches!(function, 8 | 9)) {
                ops.push(decode(w, console));
                pc = pc.wrapping_add(4);
                if op == 0 && function == 12 || count >= 256 {
                    break End::Next(pc);
                }
                continue;
            }
            let near = branch_target(w, pc);
            let after = pc.wrapping_add(8);
            let mut link = None;
            let target = match op {
                2 | 3 => {
                    if op == 3 {
                        link = Some((31, after));
                    }
                    Target::To(pc.wrapping_add(4) & 0xf000_0000 | (w & 0x3ff_ffff) << 2)
                }
                0 => {
                    let rd = field(w, 11);
                    if function == 9 && rd != 0 {
                        link = Some((rd, after));
                    }
                    Target::Reg(rs)
                }
                _ => {
                    let first = test(w, rs, rt);
                    if op == 1 && rt & 0x10 != 0 {
                        link = Some((31, after));
                    }
                    let w2 = self.fetch(pc.wrapping_add(4));
                    if matches!(w2 >> 26, 1 | 4..=7)
                        && !(w2 >> 26 == 1 && field(w2, 16) & 0x10 != 0)
                    {
                        // A branch behind a branch. If the first is taken, what stands at
                        // its target is the second one's delay slot.
                        let end = End::Two {
                            first,
                            second: test(w2, field(w2, 21), field(w2, 16)),
                            skip: pc.wrapping_add(4),
                            near,
                            shown: decode(self.fetch(near), console),
                            far: branch_target(w2, pc.wrapping_add(4)),
                        };
                        count += 2;
                        pc = pc.wrapping_add(8);
                        break end;
                    }
                    Target::Branch(first, near, after)
                }
            };
            let delay = decode(self.fetch(pc.wrapping_add(4)), console);
            count += 1;
            pc = pc.wrapping_add(8);
            break End::Jump {
                target,
                link,
                delay,
            };
        };
        let first = ((start & MASK) >> 10) as usize;
        let last = (pc.wrapping_sub(1) & MASK) as usize;
        for page in first..(last + 1) >> 10 {
            self.pages[page].push(start);
        }
        self.pages[last >> 10].push(start);
        Block {
            ops,
            end,
            count,
            size: pc.wrapping_sub(start),
        }
    }
}

fn field(w: u32, at: u32) -> u8 {
    (w >> at & 31) as u8
}

fn signed(w: u32) -> u32 {
    w as u16 as i16 as u32
}

fn branch_target(w: u32, pc: u32) -> u32 {
    pc.wrapping_add(4).wrapping_add(signed(w) << 2)
}

fn test(w: u32, s: u8, t: u8) -> Test {
    match w >> 26 {
        4 => Test::Eq(s, t),
        5 => Test::Ne(s, t),
        6 => Test::Lez(s),
        7 => Test::Gtz(s),
        _ if w >> 16 & 1 != 0 => Test::Gez(s),
        _ => Test::Ltz(s),
    }
}

/// An instruction that is no jump.
fn decode(w: u32, console: bool) -> Op {
    use Alu::*;
    let (op, rs, rt, rd) = (w >> 26, field(w, 21), field(w, 16), field(w, 11));
    let (sa, function, imm, se) = (w >> 6 & 31, w & 63, w & 0xffff, signed(w));
    let to = |register: u8, op: Op| if register == 0 { Op::Nop } else { op };
    if console {
        match op {
            16 if rs == 4 && rd == 12 => return Op::SetStatus(rt),
            18 => {
                // No geometry: the registers only keep what is written.
                let at = rd + if rs & 2 != 0 { 32 } else { 0 };
                return match rs {
                    0 | 2 => to(rt, Op::FromCop2(rt, at)),
                    4 | 6 => Op::ToCop2(at, rt),
                    _ => Op::Nop,
                };
            }
            50 => return Op::LoadCop2(rt, rs, se),
            58 => return Op::StoreCop2(rt, rs, se),
            _ => {}
        }
    }
    match op {
        0 => match function {
            0 if w == 0 => Op::Nop,
            0 => to(rd, Op::Imm(Sll, rd, rt, sa)),
            2 => to(rd, Op::Imm(Srl, rd, rt, sa)),
            3 => to(rd, Op::Imm(Sra, rd, rt, sa)),
            4 => to(rd, Op::Reg(Sll, rd, rt, rs)),
            6 => to(rd, Op::Reg(Srl, rd, rt, rs)),
            7 => to(rd, Op::Reg(Sra, rd, rt, rs)),
            12 => Op::Syscall,
            16 => to(rd, Op::Move(rd, 32)),
            17 => Op::Move(32, rs),
            18 => to(rd, Op::Move(rd, 33)),
            19 => Op::Move(33, rs),
            24 | 25 => Op::Multiply(rs, rt, function == 24),
            26 | 27 => Op::Divide(rs, rt, function == 26),
            32 | 33 => to(rd, Op::Reg(Add, rd, rs, rt)),
            34 | 35 => to(rd, Op::Reg(Sub, rd, rs, rt)),
            36 => to(rd, Op::Reg(And, rd, rs, rt)),
            37 => to(rd, Op::Reg(Or, rd, rs, rt)),
            38 => to(rd, Op::Reg(Xor, rd, rs, rt)),
            39 => to(rd, Op::Reg(Nor, rd, rs, rt)),
            42 => to(rd, Op::Reg(Slt, rd, rs, rt)),
            43 => to(rd, Op::Reg(Sltu, rd, rs, rt)),
            _ => Op::Illegal,
        },
        8 | 9 => to(rt, Op::Imm(Add, rt, rs, se)),
        10 => to(rt, Op::Imm(Slt, rt, rs, se)),
        11 => to(rt, Op::Imm(Sltu, rt, rs, se)),
        12 => to(rt, Op::Imm(And, rt, rs, imm)),
        13 => to(rt, Op::Imm(Or, rt, rs, imm)),
        14 => to(rt, Op::Imm(Xor, rt, rs, imm)),
        15 => to(rt, Op::Imm(Or, rt, 0, imm << 16)),
        16 if rs == 0 && rd == 12 => to(rt, Op::Status(rt)),
        16 if rs == 0 => to(rt, Op::Imm(Or, rt, 0, 0)),
        16 if rs == 4 && rd == 12 => Op::SetStatus(rt),
        16 if rs == 4 || w == 0x4200_0010 => Op::Nop,
        32 | 33 | 35 | 36 | 37 => Op::Load {
            t: rt,
            s: rs,
            off: se,
            n: match op {
                32 | 36 => 1,
                33 | 37 => 2,
                _ => 4,
            },
            signed: matches!(op, 32 | 33),
        },
        40 | 41 | 43 => Op::Store {
            t: rt,
            s: rs,
            off: se,
            n: match op {
                40 => 1,
                41 => 2,
                _ => 4,
            },
        },
        34 | 38 => to(
            rt,
            Op::LoadPart {
                t: rt,
                s: rs,
                off: se,
                left: op == 34,
            },
        ),
        42 | 46 => Op::StorePart {
            t: rt,
            s: rs,
            off: se,
            left: op == 42,
        },
        _ => Op::Illegal,
    }
}

fn alu(op: Alu, a: u32, b: u32) -> u32 {
    match op {
        Alu::Add => a.wrapping_add(b),
        Alu::Sub => a.wrapping_sub(b),
        Alu::And => a & b,
        Alu::Or => a | b,
        Alu::Xor => a ^ b,
        Alu::Nor => !(a | b),
        Alu::Slt => u32::from((a as i32) < (b as i32)),
        Alu::Sltu => u32::from(a < b),
        Alu::Sll => a << (b & 31),
        Alu::Srl => a >> (b & 31),
        Alu::Sra => ((a as i32) >> (b & 31)) as u32,
    }
}

pub fn load<B: Bus>(bus: &mut B, a: u32, n: u32) -> Result<u32, Halt> {
    match bus.cpu().peek(a, n) {
        Some(v) => Ok(v),
        None => bus.load_outside(a, n),
    }
}

pub fn store<B: Bus>(bus: &mut B, a: u32, n: u32, v: u32) -> Result<(), Halt> {
    if bus.cpu().poke(a, n, v) {
        Ok(())
    } else {
        bus.store_outside(a, n, v)
    }
}

#[inline]
fn step<B: Bus>(bus: &mut B, op: Op) -> Result<(), Halt> {
    let cpu = bus.cpu();
    let reg = |i: u8| usize::from(i);
    match op {
        Op::Nop => {}
        Op::Reg(f, d, s, t) => cpu.r[reg(d)] = alu(f, cpu.r[reg(s)], cpu.r[reg(t)]),
        Op::Imm(f, d, s, value) => cpu.r[reg(d)] = alu(f, cpu.r[reg(s)], value),
        Op::Load {
            t,
            s,
            off,
            n,
            signed,
        } => {
            let a = cpu.r[reg(s)].wrapping_add(off);
            let mut v = load(bus, a, n.into())?;
            if signed && n == 1 && v & 0x80 != 0 {
                v |= 0xffff_ff00;
            }
            if signed && n == 2 && v & 0x8000 != 0 {
                v |= 0xffff_0000;
            }
            if t != 0 {
                bus.cpu().r[reg(t)] = v;
            }
        }
        Op::Store { t, s, off, n } => {
            let (a, v) = (cpu.r[reg(s)].wrapping_add(off), cpu.r[reg(t)]);
            store(bus, a, n.into(), v)?;
        }
        Op::LoadPart { t, s, off, left } => {
            let (a, old) = (cpu.r[reg(s)].wrapping_add(off), cpu.r[reg(t)]);
            let v = if left {
                let n = (a & 3) + 1;
                let keep = (u64::from(u32::MAX) >> (8 * n)) as u32;
                old & keep | (u64::from(load(bus, a & !3, n)?) << (8 * (4 - n))) as u32
            } else {
                let n = 4 - (a & 3);
                let mask = (u64::from(u32::MAX) >> (8 * (4 - n))) as u32;
                old & !mask | load(bus, a, n)?
            };
            bus.cpu().r[reg(t)] = v;
        }
        Op::StorePart { t, s, off, left } => {
            let (a, v) = (cpu.r[reg(s)].wrapping_add(off), cpu.r[reg(t)]);
            if left {
                let n = (a & 3) + 1;
                for i in 0..n {
                    store(bus, (a & !3).wrapping_add(i), 1, v >> (8 * (4 - n + i)))?;
                }
            } else {
                for i in 0..4 - (a & 3) {
                    store(bus, a.wrapping_add(i), 1, v >> (8 * i))?;
                }
            }
        }
        Op::Move(d, s) => cpu.r[reg(d)] = cpu.r[reg(s)],
        Op::Multiply(s, t, signed) => {
            let (a, b) = (cpu.r[reg(s)], cpu.r[reg(t)]);
            let v = if signed {
                (i64::from(a as i32) * i64::from(b as i32)) as u64
            } else {
                u64::from(a) * u64::from(b)
            };
            cpu.r[33] = v as u32;
            cpu.r[32] = (v >> 32) as u32;
        }
        Op::Divide(s, t, signed) => {
            let (a, b) = (cpu.r[reg(s)], cpu.r[reg(t)]);
            let (quotient, rest) = if b == 0 {
                let negative = signed && (a as i32) < 0;
                (if negative { 1 } else { u32::MAX }, a)
            } else if signed {
                (
                    (a as i32).wrapping_div(b as i32) as u32,
                    (a as i32).wrapping_rem(b as i32) as u32,
                )
            } else {
                (a / b, a % b)
            };
            cpu.r[33] = quotient;
            cpu.r[32] = rest;
        }
        Op::Syscall => bus.syscall()?,
        Op::Status(t) => cpu.r[reg(t)] = cpu.sr,
        Op::SetStatus(t) => {
            cpu.sr = cpu.r[reg(t)];
            cpu.until = 0;
        }
        Op::FromCop2(t, at) => cpu.r[reg(t)] = cpu.cop2[reg(at)],
        Op::ToCop2(at, t) => cpu.cop2[reg(at)] = cpu.r[reg(t)],
        Op::LoadCop2(t, s, off) => {
            let a = cpu.r[reg(s)].wrapping_add(off);
            let v = load(bus, a, 4)?;
            bus.cpu().cop2[reg(t)] = v;
        }
        Op::StoreCop2(t, s, off) => {
            let (a, v) = (cpu.r[reg(s)].wrapping_add(off), cpu.cop2[reg(t)]);
            store(bus, a, 4, v)?;
        }
        Op::Illegal => return Err(STOP),
    }
    Ok(())
}

fn holds(r: &Regs, test: Test) -> bool {
    let v = |i: u8| r[usize::from(i)];
    match test {
        Test::Eq(s, t) => v(s) == v(t),
        Test::Ne(s, t) => v(s) != v(t),
        Test::Lez(s) => v(s) as i32 <= 0,
        Test::Gtz(s) => v(s) as i32 > 0,
        Test::Ltz(s) => (v(s) as i32) < 0,
        Test::Gez(s) => v(s) as i32 >= 0,
    }
}

/// Runs the block and returns where to go on. `Block::stands` blocks are the caller's.
pub fn execute<B: Bus>(bus: &mut B, block: &Block) -> Result<u32, Halt> {
    for &op in &block.ops {
        step(bus, op)?;
    }
    match block.end {
        End::Next(pc) => Ok(pc),
        End::Stand(at) => Ok(at),
        End::Jump {
            ref target,
            link,
            delay,
        } => {
            let r = &bus.cpu().r;
            let to = match *target {
                Target::To(to) => to,
                Target::Reg(s) => r[usize::from(s)],
                Target::Branch(test, near, after) => {
                    if holds(r, test) {
                        near
                    } else {
                        after
                    }
                }
            };
            if let Some((register, value)) = link {
                bus.cpu().r[usize::from(register)] = value;
            }
            step(bus, delay)?;
            Ok(to)
        }
        End::Two {
            first,
            second,
            skip,
            near,
            shown,
            far,
        } => {
            if !holds(&bus.cpu().r, first) {
                return Ok(skip);
            }
            if !holds(&bus.cpu().r, second) {
                return Ok(near);
            }
            step(bus, shown)?;
            Ok(far)
        }
    }
}
