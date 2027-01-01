//! A model of the console that a boot program runs on until it starts the real one:
//! `psx_boot.py` of ps1-mmce, step by step the same, so that it ends where that ends.
//!
//! It has what a loader needs: the CPU with interrupts, the BIOS calls, the CD controller and
//! DMA. Drawing, sound and films are done at once and leave nothing behind. Time is counted in
//! instructions, and a sector takes much less of it than on a console.

mod bios;
mod devices;
mod found;

use crate::cpu::{self, word, Block, Bus, Cpu, Halt, Regs, Why, RAM, STOP};
use crate::unpack::{cd_words, stands, Stages};
use std::collections::{BTreeMap, HashMap};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::rc::Rc;

pub use found::Found;

const MASK: u32 = RAM as u32 - 1;
const FRAME: u64 = 60_000; // instructions between two VBlanks
const ANSWER: u64 = 1500; // until a CD command is answered,
const SECOND: u64 = 6000; // answered again,
pub const SECTOR: u64 = 6000; // until the next sector comes
const AFTER: u64 = 40_000_000; // instructions a program found may run on to show that it is a loader too
const START: u64 = 3_000_000; // and a big one, which is no loader, to come to InitHeap
const LIMIT: u64 = 400_000_000;
const STUCK: u32 = 120; // frames in one interrupt: it does not end any more
const QUIET: i64 = 1500; // frames without a word from the CD drive: the loader waits
pub const FIRST: u64 = 200_000_000; // instructions until the loader hands a program to Exec
pub const RUNS: [u64; 2] = [200_000_000, 600_000_000]; // those that program gets to come to its end
const PLAYED: u64 = 400_000_000; // and with a controller, until something new is started
const AGAIN: u32 = 3; // so often a loader may start what is known
pub const BIG: usize = 0x38000; // a program of this size is the game
const NESTED: u32 = 200; // calls from the model into the program, one inside the other
const BACK: u32 = 0x200; // where a call from the model returns to
const EXEC_BACK: u32 = 0x204;

/// The files of the disc, in the order in which its directories name them.
#[derive(Clone, Default)]
pub struct Files(pub Vec<(String, u32, u32)>);

impl Files {
    /// (LBA, bytes)
    pub fn get(&self, name: &str) -> Option<(u32, u32)> {
        self.0.iter().find(|f| f.0 == name).map(|f| (f.1, f.2))
    }
}

/// pv2_image_sum (payload/starter.h): by it the client knows a program when it is started.
pub fn image_sum(data: &[u8]) -> u32 {
    data.chunks_exact(4)
        .fold(0, |s: u32, c| s.rotate_left(5).wrapping_add(word(c, 0)))
}

pub fn bcd(n: i64) -> u8 {
    (n.div_euclid(10) << 4 | n.rem_euclid(10)) as u8
}

/// The sectors of the first track as the drive reads them, 2352 bytes each.
pub struct Sectors<'a> {
    pub file: &'a File,
    pub offset: u64,
    pub size: u32,
    pub end: u32,
    /// Every occurrence of the first is the second: another file under a name.
    pub replace: Option<(Vec<u8>, Vec<u8>)>,
    /// (first, last, other): from `other` on in place of first..=last.
    exchange: Option<(i64, i64, i64)>,
}

impl<'a> Sectors<'a> {
    pub fn new(file: &'a File, offset: u64, size: u32, end: u32) -> Self {
        Self {
            file,
            offset,
            size,
            end,
            replace: None,
            exchange: None,
        }
    }

    fn stored(&self, lba: i64) -> Option<Vec<u8>> {
        if lba < 0 || lba >= i64::from(self.end) {
            return None;
        }
        let mut raw = vec![0; self.size as usize];
        let mut file = self.file;
        file.seek(SeekFrom::Start(
            self.offset + lba as u64 * u64::from(self.size),
        ))
        .ok()?;
        file.read_exact(&mut raw).ok()?;
        if let Some((was, now)) = &self.replace {
            let mut at = 0;
            while let Some(found) = crate::rawprog::find(&raw, was, at) {
                raw[found..found + now.len()].copy_from_slice(now);
                at = found + was.len();
            }
        }
        if self.size == 2352 {
            return Some(raw);
        }
        let mut sector = vec![0; 2352];
        sector[15] = 1;
        sector[16..16 + raw.len()].copy_from_slice(&raw);
        Some(sector)
    }

    fn read(&self, lba: i64) -> Option<Vec<u8>> {
        let mut sector = self.stored(lba)?;
        if let Some((first, last, other)) = self.exchange {
            if (first..=last).contains(&lba) {
                sector[16..].copy_from_slice(&self.stored(lba - first + other)?[16..]);
            }
        }
        Some(sector)
    }
}

#[derive(Clone, Copy)]
struct Thread {
    r: Regs,
    pc: u32,
    sr: u32,
}

/// An Exec: the sectors read one after the other before it, the instructions so far, the key.
#[derive(Clone, Copy)]
pub struct Exec {
    pub first: Option<i64>,
    pub last: Option<i64>,
    pub steps: u64,
    pub key: u32,
}

/// Programs by their key, in the order in which they were found.
#[derive(Default)]
pub struct Programs(pub Vec<(u32, Vec<u8>)>);

impl Programs {
    pub fn has(&self, key: u32) -> bool {
        self.0.iter().any(|p| p.0 == key)
    }

    pub fn put(&mut self, key: u32, exe: Vec<u8>) {
        match self.0.iter_mut().find(|p| p.0 == key) {
            Some(program) => program.1 = exe,
            None => self.0.push((key, exe)),
        }
    }

    pub fn update(&mut self, more: Programs) {
        for (key, exe) in more.0 {
            self.put(key, exe);
        }
    }
}

pub struct Console<'a> {
    cpu: Cpu,
    seen: Stages,
    cancel: &'a dyn Fn() -> bool,
    sectors: Sectors<'a>,
    tracks: Vec<i64>,
    leadout: i64,
    files: Files, // as the BIOS finds them
    drive: devices::Drive,
    pad: devices::Controller,
    io: HashMap<u32, u64>,
    istat: u32,
    imask: u32,
    dicr: u64,
    frame: i64,
    zero: i64, // the line at which counter 1 was 0
    due: u64,
    vblank: u64,
    limit: u64,
    /// RAM address of a block of sector data: (LBA, its first byte in the sector, bytes).
    reads: BTreeMap<usize, (i64, usize, usize)>,
    // the BIOS
    hook: u32,
    chains: [Vec<u32>; 4],
    events: Vec<Option<[u32; 6]>>,
    threads: [Option<Thread>; 8],
    now: usize,
    ack: [u32; 4], // timers 0-2, VBlank
    pads: u32,
    pad_ack: u32,
    heap: Vec<(i64, i64, bool)>, // [address, bytes, free], one behind the other
    seed: u32,
    handles: Vec<(u32, u32, i64)>, // LBA, bytes, position
    depth: u32,
    nested: u32,
    chain: bool,
    saved: Vec<Regs>,
    go: Option<u32>,
    pub pace: u64,
    /// Frames in the interrupt that is being handled, if someone wants to know when one does
    /// not end.
    pub inside: Option<u32>,
    pub stuck: bool,
    heard: i64,  // the last frame with a word from the CD drive
    own: usize,  // where the loader itself is
    size: usize, // and its bytes
    handed: Option<Programs>,
    first: Option<i64>, // the sectors read one after the other until now
    last: Option<i64>,
    taken: Option<i64>, // the last sector read out of the drive's buffer
    pub execs: Vec<Exec>,
    /// (address, bytes, others): these are put there as soon as there are the first ones.
    pub swap: Option<(i64, Vec<u8>, Vec<u8>)>,
    rest: Option<(i64, Vec<u8>)>, // these come behind this sector in memory
    pub found: Vec<Found>,
    entered: Option<Regs>,
    again: u32,
    stop: usize,
    length: u64,
    pub cut_off: bool,
}

impl<'a> Console<'a> {
    /// None: `exe` is no program.
    pub fn new(
        exe: &[u8],
        sectors: Sectors<'a>,
        tracks: Vec<i64>,
        leadout: i64,
        files: Files,
        cancel: &'a dyn Fn() -> bool,
    ) -> Option<Self> {
        let mut cpu = Cpu::new(exe)?;
        let seen = Stages::new(&cpu);
        for (table, at, count) in [
            (0xa0_u32, 0x800, 0xc0),
            (0xb0, 0xb00, 0x60),
            (0xc0, 0xe00, 0x20),
        ] {
            for i in 0..count {
                let stub = 0x1000 + (table - 0xa0) * 0x100 + 16 * i;
                let code = [0x240a_0000 | table, 0x0140_0008, 0x2409_0000 | i, 0];
                for (k, w) in code.into_iter().enumerate() {
                    put_word(&mut cpu.mem, stub as usize + 4 * k, w);
                }
                put_word(&mut cpu.mem, at + 4 * i as usize, stub);
            }
        }
        // C(06h), the exception handler: Sony's libraries take an address out of two of its
        // instructions, and put code of their own there.
        put_word(&mut cpu.mem, 0xe18, 0x4000);
        put_word(&mut cpu.mem, 0x4070, 0x3c1a_0000);
        put_word(&mut cpu.mem, 0x4074, 0x275a_4800);
        Some(Self {
            seen,
            cancel,
            sectors,
            tracks,
            leadout,
            files,
            drive: devices::Drive::default(),
            pad: devices::Controller::default(),
            io: HashMap::new(),
            istat: 0,
            imask: 0,
            dicr: 0,
            frame: 0,
            zero: 0,
            due: FRAME,
            vblank: FRAME,
            limit: 0,
            reads: BTreeMap::new(),
            hook: 0,
            chains: Default::default(),
            events: Vec::new(),
            threads: [None; 8],
            now: 0,
            ack: [1; 4],
            pads: 0,
            pad_ack: 1,
            heap: Vec::new(),
            seed: 0,
            handles: Vec::new(),
            depth: 0,
            nested: 0,
            chain: false,
            saved: Vec::new(),
            go: None,
            pace: SECTOR,
            inside: None,
            stuck: false,
            heard: 0,
            own: (word(exe, 0x18) & MASK) as usize,
            size: word(exe, 0x1c) as usize,
            handed: None,
            first: None,
            last: None,
            taken: None,
            execs: Vec::new(),
            swap: None,
            rest: None,
            found: Vec::new(),
            entered: None,
            again: 0,
            stop: 0,
            length: 0,
            cut_off: false,
            cpu,
        })
    }

    pub fn memory(&self) -> &[u8] {
        &self.cpu.mem
    }

    /// The drive reads the sectors from `other` on in place of these. What is more of them, up
    /// to `end`, comes with the last one.
    pub fn exchange(&mut self, first: i64, last: i64, other: i64, end: i64) {
        let there = other + last + 1 - first;
        let mut rest = Vec::new();
        for lba in there..end {
            if let Some(sector) = self.sectors.stored(lba) {
                rest.extend_from_slice(&sector[24..2072]);
            }
        }
        self.sectors.exchange = Some((first, last, other));
        self.rest = Some((last, rest));
    }

    // ---- interrupts and threads ----
    fn interrupt(&mut self, pc: u32) -> Result<u32, Halt> {
        self.threads[self.now] = Some(Thread {
            r: self.cpu.r,
            pc,
            sr: self.cpu.sr,
        });
        self.cpu.sr = self.cpu.sr & !0x3f | self.cpu.sr << 2 & 0x3c;
        self.depth = 1;
        self.chain = true;
        let result = match self.handle_interrupt() {
            Err(Halt::Leave) => self.leave(),
            other => other,
        };
        self.chain = false;
        result
    }

    fn handle_interrupt(&mut self) -> Result<u32, Halt> {
        self.cpu.r[29] = 0x8000_eff0;
        for priority in 0..4 {
            for item in self.chains[priority].clone() {
                let second = cpu::load(self, item.wrapping_add(4), 4)?;
                let first = cpu::load(self, item.wrapping_add(8), 4)?;
                let v = if first != 0 {
                    self.call(first, &[])?
                } else {
                    0
                };
                if v != 0 && second != 0 {
                    self.call(second, &[v])?;
                }
            }
        }
        let active = self.istat & self.imask;
        for (bit, i) in [(1, 3), (0x10, 0), (0x20, 1), (0x40, 2)] {
            if active & bit != 0 {
                self.deliver(0xf200_0000 + i, 2)?;
                if self.ack[i as usize] != 0 {
                    self.istat &= !bit;
                }
            }
        }
        if active & 1 != 0 && self.pads != 0 && self.pad_ack != 0 {
            self.istat &= !1;
        }
        for (bit, i) in [
            (1, 1),
            (2, 2),
            (4, 3),
            (8, 4),
            (0x10, 5),
            (0x20, 6),
            (0x40, 6),
            (0x80, 8),
            (0x200, 9),
        ] {
            if active & bit != 0 {
                self.deliver(0xf000_0000 + i, 0x1000)?;
            }
        }
        if self.hook == 0 {
            self.istat &= !active;
            return self.leave();
        }
        self.jump(self.hook, 1)
    }

    fn leave(&mut self) -> Result<u32, Halt> {
        let saved = self.threads[self.now].ok_or(STOP)?;
        self.cpu.r = saved.r;
        self.cpu.sr = saved.sr;
        self.depth = 0;
        self.cpu.until = 0;
        Ok(saved.pc)
    }

    /// longjmp
    fn jump(&mut self, buffer: u32, value: u32) -> Result<u32, Halt> {
        let mut w = [0; 12];
        for (i, field) in w.iter_mut().enumerate() {
            *field = cpu::load(self, buffer.wrapping_add(4 * i as u32), 4)?;
        }
        let r = &mut self.cpu.r;
        r[29] = w[1];
        r[30] = w[2];
        r[16..24].copy_from_slice(&w[3..11]);
        r[28] = w[11];
        r[2] = value;
        Ok(w[0])
    }

    /// Runs a function of the program.
    fn call(&mut self, function: u32, args: &[u32]) -> Result<u32, Halt> {
        if self.nested >= NESTED {
            return Err(STOP); // Python ends with an error there
        }
        self.cpu.r[4..4 + args.len()].copy_from_slice(args);
        self.cpu.r[31] = 0x8000_0000 | BACK;
        self.nested += 1;
        let result = self.go_on(function);
        self.nested -= 1;
        result.map(|()| self.cpu.r[2])
    }

    fn deliver(&mut self, kind: u32, spec: u32) -> Result<(), Halt> {
        let mut i = 0;
        while i < self.events.len() {
            if let Some(e) = self.events[i] {
                if e[0] == kind && e[1] == spec && e[4] != 0 {
                    if e[2] == 0x1000 {
                        if e[3] != 0 {
                            let keep = self.cpu.r;
                            self.call(e[3], &[])?;
                            self.cpu.r = keep;
                        }
                    } else if let Some(e) = &mut self.events[i] {
                        e[5] = 1;
                    }
                }
            }
            i += 1;
        }
        Ok(())
    }

    // ---- the run ----
    /// Until a call from the model returns.
    fn go_on(&mut self, mut pc: u32) -> Result<(), Halt> {
        loop {
            if (self.cancel)() {
                return Err(Halt::Stop(Why::Cancelled));
            }
            if self.cpu.steps >= self.due {
                self.tick()?;
            }
            if self.cpu.steps >= self.limit {
                return Err(Halt::Stop(Why::Limit));
            }
            if self.istat & self.imask != 0 && self.cpu.sr & 0x401 == 0x401 {
                pc = self.interrupt(pc)?;
            }
            self.cpu.until = self.due.min(self.limit);
            self.cpu.pc = pc;
            while self.cpu.steps < self.cpu.until {
                let block = match self.cpu.blocks.get(&pc) {
                    Some(block) => Rc::clone(block),
                    None => {
                        let p = pc & 0x1fff_ffff;
                        if matches!(p, 0xa0 | 0xb0 | 0xc0) {
                            self.cpu.steps += 20;
                            pc = match self.bios(p) {
                                Err(Halt::Leave) if !self.chain => self.leave()?,
                                other => other?,
                            };
                            continue;
                        }
                        if p == BACK {
                            return Ok(());
                        }
                        if p == EXEC_BACK && !self.saved.is_empty() {
                            self.back();
                            pc = self.cpu.pc;
                            continue;
                        }
                        if pc & 3 != 0 || !(0x1000..0x80_0000).contains(&p) {
                            return Err(STOP);
                        }
                        let mut block = self.cpu.translate(pc, true);
                        self.enter(pc, block.size)?;
                        if stands(&self.cpu, p) {
                            block = Block::stand(pc, block.size);
                        }
                        let block = Rc::new(block);
                        self.cpu.blocks.insert(pc, Rc::clone(&block));
                        block
                    }
                };
                self.cpu.steps += block.count;
                pc = match block.stands() {
                    // A jump to itself: on to the next interrupt, or the end if none can come.
                    Some(at) => {
                        if self.imask == 0 || self.cpu.sr & 0x401 != 0x401 {
                            return Err(STOP);
                        }
                        self.wait();
                        at
                    }
                    None => cpu::execute(self, &block)?,
                };
            }
        }
    }

    /// The program waits for an interrupt.
    fn wait(&mut self) {
        self.cpu.steps = self.cpu.steps.max(self.due);
    }

    /// Until a program with a CD library was entered and has shown that it does not start
    /// another. Then as if it had returned: a loader may go on with the next one. Why it ended,
    /// None: it returned.
    fn run_for(&mut self, limit: u64) -> Option<Why> {
        self.limit = limit;
        loop {
            let why = match self.go_on(self.cpu.pc) {
                Ok(()) | Err(Halt::Leave) => None,
                Err(Halt::Stop(why)) => Some(why),
            };
            let Some(back) = self.entered.take() else {
                return why;
            };
            if matches!(why, Some(Why::Again | Why::Cancelled)) || self.cpu.steps >= limit {
                return why;
            }
            let to = back[31] & MASK;
            if back[31] & 0x1fff_ffff != EXEC_BACK {
                if to < 0x10008 {
                    return why;
                }
                let call = self.cpu.peek(to - 8, 4).unwrap_or(0);
                if !(0x0c00_0000..0x1000_0000).contains(&call) && call & 0xfc00_003f != 9 {
                    return why; // it was not called
                }
            }
            self.returned(back);
            self.limit = limit.min(self.cpu.steps + AFTER);
            self.heard = self.frame - QUIET / 2;
        }
    }

    pub fn run(&mut self) {
        self.run_for(LIMIT);
    }

    /// As if the program that is running had come back to its caller, whose registers these are.
    fn returned(&mut self, r: Regs) {
        self.cpu.r = r;
        self.cpu.r[2] = 0;
        self.cpu.pc = r[31];
        self.hook = 0;
        self.depth = 0;
        self.chain = false;
        self.drive.reading = None;
        self.imask = 0;
        self.cpu.sr = 0x4000_0401;
        self.chains = Default::default();
    }

    /// The return from Exec.
    fn back(&mut self) {
        if let Some(r) = self.saved.pop() {
            self.cpu.r = r;
            self.cpu.r[2] = 1;
            self.cpu.pc = r[31];
        }
    }

    /// Exec of a program that is in memory now, with this header. Kept if it has a CD library.
    /// True: it has run already, and comes back at once for the loader to go on.
    fn hand(&mut self, header: u32) -> Result<bool, Halt> {
        let mut exec = Exec {
            first: self.first,
            last: self.taken,
            steps: self.cpu.steps,
            key: 0,
        };
        self.execs.push(exec);
        self.first = None; // another read begins
        let mut head = [0; 40];
        for i in 0..10 {
            let w = cpu::load(self, header.wrapping_add(4 * i), 4)?;
            put_word(&mut head, 4 * i as usize, w);
        }
        let (pc, to, size) = (word(&head, 0), word(&head, 8), word(&head, 12) as usize);
        let at = (to & MASK) as usize;
        if size & 2047 != 0
            || to & 3 != 0
            || !(0x10000 <= at && size > 0 && at + size <= RAM)
            || !(at..at + size).contains(&((pc & MASK) as usize))
        {
            return Ok(false);
        }
        let text = self.cpu.mem[at..at + size].to_vec();
        let mut summed = head[..16].to_vec();
        summed.extend_from_slice(&text);
        exec.key = image_sum(&summed);
        exec.steps = self.cpu.steps;
        if let Some(last) = self.execs.last_mut() {
            *last = exec;
        }
        let known = self.handed.as_ref().is_some_and(|h| h.has(exec.key));
        if known {
            self.again += 1;
            if self.again > if self.pad.plugged { 2 * AGAIN } else { AGAIN } {
                return Err(Halt::Stop(Why::Again));
            }
            return Ok(!self.pad.plugged);
        }
        let mut exe = vec![0; 2048];
        exe[..8].copy_from_slice(b"PS-X EXE");
        exe[16..56].copy_from_slice(&head);
        exe.extend_from_slice(&text);
        if cd_words(&exe) {
            if let Some(handed) = &mut self.handed {
                handed.put(exec.key, exe);
            }
            self.limit = self.cpu.steps + self.length;
            self.again = 0;
        }
        Ok(false)
    }

    /// A loader that stays in memory and unpacks one program after the other, each over the
    /// last one, for the BIOS's Exec to start: those that it starts without a button pressed.
    /// `length`: the instructions each of them gets. `stop`: only up to the Exec of this
    /// number, which must come within `limit` instructions.
    pub fn programs(&mut self, length: u64, stop: usize, limit: u64) -> Programs {
        self.handed = Some(Programs::default());
        self.again = 0;
        self.stop = stop;
        self.length = length;
        self.cut_off = false;
        self.put_swap();
        let mut why = self.run_for(limit);
        if stop == 0 {
            let mut known = None;
            while !matches!(why, Some(Why::Again | Why::Cancelled))
                && !self.saved.is_empty()
                && known.is_none_or(|k| self.handed.as_ref().map_or(0, |h| h.0.len()) > k)
            {
                known = Some(self.handed.as_ref().map_or(0, |h| h.0.len()));
                self.cut_off |= why == Some(Why::Limit);
                if let Some(r) = self.saved.pop() {
                    self.returned(r);
                }
                self.heard = self.frame;
                why = self.run_for(self.cpu.steps + FIRST);
            }
        }
        self.handed.take().unwrap_or_default()
    }

    /// The same with a controller, as if someone pressed its buttons: the level that a menu
    /// starts.
    pub fn played(&mut self) -> Programs {
        self.handed = Some(Programs::default());
        self.again = 0;
        self.stop = 0;
        self.length = PLAYED;
        self.pad.plugged = true;
        self.run_for(PLAYED);
        self.handed.take().unwrap_or_default()
    }
}

fn put_word(bytes: &mut [u8], at: usize, value: u32) {
    bytes[at..at + 4].copy_from_slice(&value.to_le_bytes());
}

impl Bus for Console<'_> {
    fn cpu(&mut self) -> &mut Cpu {
        &mut self.cpu
    }

    fn load_outside(&mut self, a: u32, n: u32) -> Result<u32, Halt> {
        self.device_load(a, n)
    }

    fn store_outside(&mut self, a: u32, n: u32, v: u32) -> Result<(), Halt> {
        self.device_store(a, n, v)
    }

    fn syscall(&mut self) -> Result<(), Halt> {
        match self.cpu.r[4] {
            1 => {
                let sr = self.cpu.sr;
                self.cpu.r[2] = u32::from(sr & 0x404 == 0x404 || sr & 0x401 == 0x401);
                self.cpu.sr &= !0x401;
            }
            2 => self.cpu.sr |= 0x401,
            3 => return Err(STOP), // ChangeThreadSubFunction
            _ => {}
        }
        self.cpu.until = 0;
        Ok(())
    }
}
