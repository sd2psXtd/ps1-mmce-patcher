//! The programs with a CD library of their own that the model has entered.

use super::{Console, AFTER, BIG, START};
use crate::cpu::{self, word, Halt, Why, RAM};
use crate::unpack::{self, cd_words, Stage};

const MASK: usize = RAM - 1;
const LEANS: usize = 16; // so many functions of the loader called: no accident
const DATA: usize = 0x10000; // this much above the stack is data

pub struct Found {
    /// (LBA, bytes, address, entry) if it is on the disc as it is in memory.
    pub raw: Option<[u32; 4]>,
    /// The program as a PS-X EXE.
    pub inside: Vec<u8>,
}

fn put(bytes: &mut [u8], at: usize, value: u32) {
    bytes[at..at + 4].copy_from_slice(&value.to_le_bytes());
}

impl Console<'_> {
    /// Is a program with a CD library of its own started? Then see for a while whether it is a
    /// loader too.
    pub(super) fn enter(&mut self, pc: u32, size: u32) -> Result<(), Halt> {
        if self.depth != 0 || self.handed.is_some() {
            return Ok(());
        }
        let Some(stage) = self.seen.enter(&self.cpu, pc, size) else {
            return Ok(());
        };
        let Some(inside) = self.image(&stage) else {
            return Ok(());
        };
        if self.leans(&inside, &stage.before) || !cd_words(&self.new_part(&inside, &stage.before)) {
            return Ok(());
        }
        let raw = self.read_from(pc);
        if self.found.iter().any(|old| {
            raw == old.raw
                && (raw.is_some()
                    || cpu::part(&inside, 2048, old.inside.len())
                        == cpu::part(&old.inside, 2048, old.inside.len()))
        }) {
            return Err(Halt::Stop(Why::Again));
        }
        let run_on = if inside.len() <= BIG { AFTER } else { START };
        self.found.push(Found { raw, inside });
        self.entered = Some(self.cpu.r);
        self.limit = self.limit.min(self.cpu.steps + run_on);
        Ok(())
    }

    /// The program as a PS-X EXE. The stack is not part of it; its arguments are set by a few
    /// instructions before it.
    fn image(&self, stage: &Stage) -> Option<Vec<u8>> {
        let (pc, r, before) = (stage.pc, &stage.r, &stage.before[..]);
        let mut now = std::borrow::Cow::Borrowed(&stage.now[..]);
        let stack = r[29] as usize & MASK & !2047;
        let mut end = stack;
        if stack > pc as usize & MASK {
            // Data the loader put right above the stack belongs to the program.
            let top = if self.own > stack { self.own } else { RAM };
            while end < top
                && cpu::part(&stage.now, end, end + 2048) != cpu::part(before, end, end + 2048)
            {
                end += 2048;
            }
            let mut without = stage.now[..stack].to_vec();
            without.extend_from_slice(cpu::part(before, stack, before.len()));
            now = without.into();
        }
        let mut inside = unpack::program(pc, r, &now, before)?;
        if end - stack >= DATA {
            let lo = word(&inside, 0x18) as usize & MASK;
            put(&mut inside, 0x1c, (end - lo) as u32);
            inside.truncate(2048);
            inside.extend_from_slice(cpu::part(&stage.now, lo, end));
        }
        if r[4] == 0 && r[5] == 0 {
            return Some(inside);
        }
        let (lo, size) = (word(&inside, 0x18), word(&inside, 0x1c));
        if (lo as usize & MASK) < 0x10800 {
            return Some(inside);
        }
        let mut start = Vec::new();
        for i in [4, 5] {
            start.push(0x3c00_0000 | i << 16 | r[i as usize] >> 16);
            start.push(0x3400_0000 | i << 21 | i << 16 | r[i as usize] & 0xffff);
        }
        start.extend([0x0800_0000 | pc >> 2 & 0x3ff_ffff, 0]);
        let mut exe = inside[..2048].to_vec();
        put(&mut exe, 0x10, lo - 2048);
        put(&mut exe, 0x18, lo - 2048);
        put(&mut exe, 0x1c, size + 2048);
        for w in start {
            exe.extend_from_slice(&w.to_le_bytes());
        }
        exe.resize(4096, 0);
        exe.extend_from_slice(&inside[2048..]);
        Some(exe)
    }

    /// The program without what is still the loader's.
    fn new_part(&self, inside: &[u8], before: &[u8]) -> Vec<u8> {
        let lo = word(inside, 0x18) as usize & MASK;
        let mut new = inside.to_vec();
        let end = (lo + inside.len() - 2048).min(self.own.saturating_add(self.size));
        for p in (lo.max(self.own)..end).step_by(4) {
            let at = 2048 + p - lo;
            if at + 4 <= new.len() && new.get(at..at + 4) == before.get(p..p + 4) {
                new[at..at + 4].fill(0);
            }
        }
        new
    }

    /// Does the program call functions of the loader? Then the loader is the boot program for
    /// good, with the CD library, and this is a part of the game that it has decoded.
    fn leans(&self, inside: &[u8], before: &[u8]) -> bool {
        let lo = word(inside, 0x18) as usize & MASK;
        let mut called: Vec<usize> = inside[2048..]
            .chunks_exact(4)
            .map(|c| word(c, 0))
            .filter(|w| w >> 26 == 3)
            .map(|w| ((w & 0x3ff_ffff) << 2) as usize)
            .collect();
        called.sort_unstable();
        called.dedup();
        let mem = &self.cpu.mem;
        // after the end of another one: data may look like calls too
        let begins = |at: usize| {
            let mut at = at - 8;
            for _ in 0..4 {
                if cpu::part(mem, at, at + 4) == [8, 0, 0xe0, 3] {
                    return true;
                }
                if cpu::part(mem, at + 4, at + 8).iter().any(|&b| b != 0) {
                    return false;
                }
                at -= 4;
            }
            false
        };
        let end = lo.min(self.own.saturating_add(self.size));
        called
            .into_iter()
            .filter(|&at| {
                self.own + 16 < at
                    && at < end
                    && cpu::part(mem, at, at + 8) == cpu::part(before, at, at + 8)
                    && begins(at)
            })
            .count()
            >= LEANS
    }

    /// The program just entered has cleared its variables and gives this memory to its heap:
    /// whatever its loader left there is not part of it, nor what is above, in its stack.
    pub(super) fn trim(&mut self, heap: u32, size: u32) {
        let Some(found) = self.found.last_mut() else {
            return;
        };
        let inside = &found.inside;
        let (lo, mut n) = (word(inside, 0x18), word(inside, 0x1c) as usize);
        let end = heap.wrapping_sub(lo) as usize & MASK;
        let keep = (end + 2047) & !2047;
        if keep < n {
            let sp = self.cpu.r[29] as usize & MASK;
            let above = heap.wrapping_add(size) as usize & MASK;
            let behind = (lo as usize).wrapping_add(n) & MASK;
            if n > keep + size as usize && !(above <= sp && sp >= behind) {
                return;
            }
            n = keep;
        }
        let lo = lo as usize & MASK;
        let mut at = n as i64 - 2048;
        while at > 0 {
            let here = at as usize;
            let was = cpu::part(inside, 2048 + here, 4096 + here);
            let to = lo as i64 + (here as i64 + 2048).min(end as i64 - 8);
            let memory = cpu::part(&self.cpu.mem, lo + here, to.max(0) as usize);
            if memory.iter().zip(was).any(|(&x, &y)| x != 0 && x == y) {
                break; // something it was loaded with
            }
            if was.iter().any(|&b| b != 0) {
                n = here;
            }
            at -= 2048;
        }
        found.inside.truncate(2048 + n);
        put(&mut found.inside, 0x1c, n as u32);
    }

    /// Which of the programs found is the game: the first big one. None: there is none, or it
    /// is followed by another one that is not on the disc as it is in memory, so that nobody
    /// can change it.
    pub fn main(&self) -> Option<&Found> {
        let mut big = self.found.iter().filter(|f| f.inside.len() > BIG);
        let first = big.next()?;
        big.all(|f| f.raw.is_some()).then_some(first)
    }
}
