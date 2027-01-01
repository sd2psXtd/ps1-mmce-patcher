//! The hardware registers of the model: interrupts, timers, DMA, the CD drive, a controller.

use super::{bcd, Console, ANSWER, FRAME, QUIET, SECOND, STUCK};
use crate::cpu::{self, Halt, Why, RAM, STOP};
use std::collections::VecDeque;

const GPU_READY: u64 = 0x1c00_2000;
// what is pressed, one after the other: cross, start, ..., down
const BUTTONS: [u32; 6] = [0x4000, 0x0008, 0x4000, 0x4000, 0x0040, 0x4000];

pub struct Drive {
    index: u8,
    flag: u8,
    enable: u8, // as the BIOS leaves it: the oldest libraries do not set it
    mode: u8,
    at: i64,
    params: Vec<u8>,
    answer: VecDeque<u8>,
    queue: Vec<(u64, u8, Vec<u8>)>, // when, kind, answer
    fifo: VecDeque<u8>,
    filter: Vec<u8>,
    target: Option<i64>,      // sector that Setloc named
    pub reading: Option<u64>, // when the next sector comes
    buffer: Option<(i64, Vec<u8>)>,
    fifo_from: Option<(i64, usize)>,
    stat: u8,
}

impl Default for Drive {
    fn default() -> Self {
        Self {
            index: 0,
            flag: 0,
            enable: 31,
            mode: 0,
            at: 0,
            params: Vec::new(),
            answer: VecDeque::new(),
            queue: Vec::new(),
            fifo: VecDeque::new(),
            filter: vec![0, 0],
            target: None,
            reading: None,
            buffer: None,
            fifo_from: None,
            stat: 2,
        }
    }
}

/// A controller in port 1, if it is plugged in.
#[derive(Default)]
pub struct Controller {
    pub plugged: bool,
    sent: Option<u32>, // how far a transfer has got
    received: Option<u8>,
    acknowledge: Option<u64>, // when the next interrupt comes
    /// (address, bytes) for the BIOS to put it, or (address, 0) for the oldest library.
    pub buffer: Option<(u32, u32)>,
}

fn place(n: i64) -> [u8; 3] {
    [bcd(n / 4500), bcd(n / 75 % 60), bcd(n % 75)]
}

fn from_bcd(v: u8) -> i64 {
    i64::from(v >> 4) * 10 + i64::from(v & 15)
}

impl Console<'_> {
    // ---- registers ----
    pub(super) fn device_load(&mut self, a: u32, n: u32) -> Result<u32, Halt> {
        let p = a & 0x1fff_ffff;
        let mask = (1_u64 << (8 * n)) - 1;
        if p >> 2 == 0x1f80_1800 >> 2 {
            let mut v = 0;
            for i in 0..n {
                v |= u32::from(self.cd_load(if n == 1 { p + i } else { p })) << (8 * i);
            }
            return Ok(v);
        }
        if (0x1f80_1000..0x1f80_3000).contains(&p) {
            return Ok((self.register(p & !3) >> (8 * (p & 3)) & mask) as u32);
        }
        if (0x1f00_0000..0x1f80_0000).contains(&p) {
            return Ok(mask as u32); // nothing in the port
        }
        if (0x1fc0_0000..0x1fc8_0000).contains(&p) {
            return Ok(0);
        }
        Err(STOP)
    }

    pub(super) fn device_store(&mut self, a: u32, n: u32, v: u32) -> Result<(), Halt> {
        let p = a & 0x1fff_ffff;
        if p >> 2 == 0x1f80_1800 >> 2 {
            for i in 0..n {
                self.cd_store(p + i, (v >> (8 * i)) as u8);
            }
        } else if (0x1f80_1000..0x1f80_3000).contains(&p) {
            let (shift, mask) = (8 * (p & 3), (1_u64 << (8 * n)) - 1);
            self.set_register(p & !3, (u64::from(v) & mask) << shift, mask << shift);
        } else if !(0x1f00_0000..0x1f80_0000).contains(&p) {
            return Err(STOP);
        }
        Ok(())
    }

    fn io(&self, p: u32) -> u64 {
        self.io.get(&p).copied().unwrap_or(0)
    }

    pub(super) fn register(&mut self, p: u32) -> u64 {
        match p {
            0x1f80_1070 => self.istat.into(),
            0x1f80_1074 => self.imask.into(),
            0x1f80_10f4 => {
                let any = self.dicr & 0x8000 != 0
                    || self.dicr & 0x80_0000 != 0 && self.dicr >> 24 & 0x7f != 0;
                self.dicr | if any { 0x8000_0000 } else { 0 }
            }
            0x1f80_1814 => GPU_READY | ((self.frame & 1) as u64) << 31,
            0x1f80_1810 | 0x1f80_1820 | 0x1f80_1824 => 0,
            0x1f80_1100 | 0x1f80_1120 => self.cpu.steps.wrapping_mul(2) & 0xffff,
            0x1f80_1110 => {
                if matches!(self.io(0x1f80_1114) & 7, 3 | 5) {
                    (self.line() % 263) as u64 // begins again at each VBlank
                } else {
                    (self.line() - self.zero) as u64 & 0xffff
                }
            }
            0x1f80_1040 if self.pad.plugged => {
                0xffff_ff00 | u64::from(self.pad.received.take().unwrap_or(0xff))
            }
            0x1f80_1044 if self.pad.plugged => 5 | u64::from(self.pad.received.is_some()) << 1,
            0x1f80_1040 => 0xffff_ffff,
            0x1f80_1044 => 7,
            0x1f80_1dac => self.io(p) & 0xffff | (self.io(0x1f80_1da8) >> 16 & 0x3f) << 16,
            _ => self.io(p),
        }
    }

    /// Lines since the start. Counter 1 counts them over many pictures.
    fn line(&self) -> i64 {
        let left = self.vblank.saturating_sub(self.cpu.steps);
        self.frame * 263 + (FRAME as i64 - left as i64) * 263 / FRAME as i64
    }

    fn set_register(&mut self, p: u32, v: u64, mask: u64) {
        match p {
            0x1f80_1070 => self.istat &= (v | !mask) as u32,
            0x1f80_1074 => {
                self.imask = (u64::from(self.imask) & !mask | v) as u32;
                self.cpu.until = 0;
            }
            0x1f80_10f4 => {
                self.dicr = (self.dicr & !mask | v) & 0xff_ffff | self.dicr & 0x7f00_0000 & !v;
            }
            0x1f80_1040 if self.pad.plugged => self.serial((v & 0xff) as u8),
            _ => {
                if p == 0x1f80_1110 {
                    self.zero = self.line() - (v & 0xffff) as i64;
                }
                if p == 0x1f80_1114 {
                    self.zero = self.line();
                }
                let value = self.io(p) & !mask | v;
                self.io.insert(p, value);
                if p == 0x1f80_1048 && value & 0x20000 == 0 {
                    self.pad.sent = None; // not selected
                }
                if (0x1f80_1080..0x1f80_10f0).contains(&p) && p & 15 == 8 && v & 0x0100_0000 != 0 {
                    self.dma(p >> 4 & 7, v);
                    let value = self.io(p) & !0x1100_0000;
                    self.io.insert(p, value);
                }
            }
        }
    }

    fn dma(&mut self, channel: u32, control: u64) {
        let p = 0x1f80_1080 + 16 * channel;
        let to = (self.io(p) & 0x1f_fffc) as usize;
        let size = self.io(p + 4);
        let low = match size & 0xffff {
            0 => 0x10000,
            n => n,
        };
        let blocks = if (matches!(channel, 3 | 6) && size >> 16 == 0) || channel == 6 {
            1
        } else {
            (size >> 16).max(1)
        };
        let words = (low * blocks) as usize;
        if channel == 3 && control & 1 == 0 {
            let n = self.drive.fifo.len().min(words.saturating_mul(4));
            let mut data: Vec<u8> = self.drive.fifo.drain(..n).collect();
            if let (Some((lba, first)), false) = (self.drive.fifo_from, data.is_empty()) {
                self.reads.insert(to, (lba, first, data.len()));
                let at = first + data.len();
                self.taken = Some(lba);
                self.drive.fifo_from = Some((lba, at));
                if let Some((last, rest)) = &self.rest {
                    if lba == *last && at >= 2072 {
                        data.extend_from_slice(rest);
                    }
                }
            }
            self.put(to, &data);
        } else if channel == 1 || channel == 2 && control & 1 == 0 {
            // films and what is on the screen are black
            let n = words.saturating_mul(4).min(RAM - to);
            self.put(to, &vec![0; n]);
        } else if channel == 6 {
            for i in 0..words.min(to / 4 + 1) {
                let value = if i == words - 1 {
                    0xff_ffff
                } else {
                    (to as u32).wrapping_sub(4 * i as u32 + 4) & 0xff_ffff
                };
                self.put(to - 4 * i, &value.to_le_bytes());
            }
        }
        if self.dicr >> (16 + channel) & 1 != 0 {
            self.dicr |= 1 << (24 + channel);
            if self.dicr & 0x80_0000 != 0 {
                self.interrupts(8);
            }
        }
    }

    /// Into memory from outside the CPU.
    pub(super) fn put(&mut self, to: usize, data: &[u8]) {
        let data = cpu::part(data, 0, RAM.saturating_sub(to));
        if data.is_empty() {
            return;
        }
        self.cpu.mem[to..to + data.len()].copy_from_slice(data);
        for page in to >> 10..=(to + data.len() - 1) >> 10 {
            self.cpu.drop_page(page);
        }
    }

    pub(super) fn interrupts(&mut self, bits: u32) {
        self.istat |= bits;
        self.cpu.until = 0;
    }

    // ---- the controller ----
    /// The buttons now, 0: pressed. For 20 frames of 90.
    fn buttons(&self) -> u32 {
        0xffff
            ^ if self.frame % 90 < 20 {
                BUTTONS[(self.frame / 90) as usize % BUTTONS.len()]
            } else {
                0
            }
    }

    /// A byte to the port that is selected: a digital controller in the first one answers.
    fn serial(&mut self, v: u8) {
        self.pad.received = Some(0xff);
        if self.io(0x1f80_1048) >> 16 & 0x2002 != 2 {
            return;
        }
        let n = self.pad.sent.unwrap_or(0);
        self.pad.sent = Some(99); // nobody answers any more
        let wrong = match n {
            0 => v != 1,
            1 => v != 0x42,
            _ => n > 4,
        };
        if wrong {
            return;
        }
        let b = self.buttons();
        self.pad.received = Some([0xff, 0x41, 0x5a, b as u8, (b >> 8) as u8][n as usize]);
        if n < 4 {
            self.pad.sent = Some(n + 1);
            self.pad.acknowledge = Some(self.cpu.steps + 300);
        }
        self.plan();
    }

    // ---- the CD drive ----
    fn cd_load(&mut self, p: u32) -> u8 {
        let d = &mut self.drive;
        match p & 3 {
            0 => {
                d.index
                    | 0x18
                    | if d.answer.is_empty() { 0 } else { 0x20 }
                    | if d.fifo.is_empty() { 0 } else { 0x40 }
            }
            1 => d.answer.pop_front().unwrap_or(0),
            2 => d.fifo.pop_front().unwrap_or(0),
            _ => 0xe0 | if d.index & 1 != 0 { d.flag } else { d.enable },
        }
    }

    fn cd_store(&mut self, p: u32, v: u8) {
        match (p & 3, self.drive.index) {
            (0, _) => self.drive.index = v & 3,
            (1, 0) => self.command(v),
            (2, 0) => self.drive.params.push(v),
            (2, 1) => self.drive.enable = v & 31,
            (3, 0) => {
                let d = &mut self.drive;
                if v & 0x80 == 0 {
                    d.fifo.clear();
                } else if d.fifo.is_empty() {
                    if let Some((lba, raw)) = &d.buffer {
                        let (first, size) = if d.mode & 0x20 != 0 {
                            (12, 2340)
                        } else {
                            (if raw[15] == 2 { 24 } else { 16 }, 2048)
                        };
                        d.fifo = cpu::part(raw, first, first + size)
                            .iter()
                            .copied()
                            .collect();
                        d.fifo_from = Some((*lba, first));
                    }
                }
            }
            (3, 1) => {
                self.drive.flag &= !v & 7;
                if v & 0x40 != 0 {
                    self.drive.params.clear();
                }
                // A sector that is late does not take the place of the last one before the
                // program has fetched that.
                let late = self.cpu.steps + self.pace / 2;
                self.drive.reading = self.drive.reading.map(|r| r.max(late));
                self.plan();
            }
            _ => {}
        }
    }

    fn reply(&mut self, after: u64, kind: u8, data: Vec<u8>) {
        self.drive.queue.push((self.cpu.steps + after, kind, data));
        self.plan();
    }

    fn command(&mut self, c: u8) {
        let p = std::mem::take(&mut self.drive.params);
        let (steps, pace) = (self.cpu.steps, self.pace);
        let tracks = &self.tracks;
        let leadout = self.leadout;
        let region = b"SCEA";
        let d = &mut self.drive;
        let mut one = Vec::new();
        let mut two: Option<Option<Vec<u8>>> = None; // Some(None): the status
        match c {
            2 if p.len() >= 3 => {
                d.target = Some(from_bcd(p[0]) * 4500 + from_bcd(p[1]) * 75 + from_bcd(p[2]) - 150);
            }
            3 | 6 | 0x1b => {
                if let Some(target) = d.target.take() {
                    d.at = target;
                }
                d.stat = if c == 3 { 0x82 } else { 0x22 };
                d.reading = (c != 3).then_some(steps + ANSWER + pace);
            }
            8 | 9 | 10 | 0x1c => {
                one = vec![d.stat];
                d.reading = None;
                d.stat = if c == 8 { 0 } else { 2 };
                two = Some(None);
                if c == 10 || c == 0x1c {
                    d.mode = 0x20;
                }
            }
            0xd => d.filter = p.iter().copied().take(2).collect(),
            0xe if !p.is_empty() => d.mode = p[0],
            0xf => {
                one = vec![d.stat, d.mode, 0];
                one.extend_from_slice(&d.filter);
            }
            0x10 => {
                if let Some((_, raw)) = &d.buffer {
                    one = raw[12..20].to_vec();
                }
            }
            0x11 => {
                let t = tracks.iter().rposition(|&x| x <= d.at.max(0)).unwrap_or(0);
                one = vec![bcd(t as i64 + 1), 1];
                one.extend_from_slice(&place((d.at - tracks[t]).max(0)));
                one.extend_from_slice(&place(d.at + 150));
            }
            0x13 => one = vec![d.stat, 1, bcd(tracks.len() as i64)],
            0x14 => {
                let t = p.first().map_or(0, |&v| from_bcd(v));
                let at = if t == 0 {
                    leadout
                } else {
                    tracks[(t as usize).min(tracks.len()) - 1]
                };
                one = vec![d.stat];
                one.extend_from_slice(&place(at + 150)[..2]);
            }
            0x15 | 0x16 => {
                if let Some(target) = d.target.take() {
                    d.at = target;
                }
                d.reading = None;
                d.stat = 2;
                two = Some(None);
            }
            0x19 => one = vec![0x94, 0x09, 0x19, 0xc0],
            0x1a => {
                let mut answer = vec![2, 0, 0x20, 0];
                answer.extend_from_slice(region);
                two = Some(Some(answer));
            }
            7 | 0x12 | 0x1e => two = Some(None),
            _ => {}
        }
        d.queue.retain(|q| q.1 != 1);
        let stat = d.stat;
        if one.is_empty() {
            one = vec![stat];
        }
        self.reply(ANSWER, 3, one);
        if let Some(answer) = two {
            self.reply(SECOND, 2, answer.unwrap_or_else(|| vec![stat]));
        }
    }

    /// When the drive has something to say next: never before the last word was heard.
    pub(super) fn plan(&mut self) {
        let mut due = self.vblank;
        if self.drive.flag == 0 {
            let soon = self.cpu.steps + 200;
            if let Some(q) = self.drive.queue.first() {
                due = due.min(q.0.max(soon));
            } else if let Some(reading) = self.drive.reading {
                due = due.min(reading.max(soon));
            }
        }
        if let Some(acknowledge) = self.pad.acknowledge {
            due = due.min(acknowledge);
        }
        self.due = due;
        self.cpu.until = 0;
    }

    fn say(&mut self, kind: u8, data: Vec<u8>) {
        self.heard = self.frame;
        self.drive.flag = kind;
        self.drive.answer = data.into();
        if self.drive.enable & kind != 0 {
            self.interrupts(4);
        }
    }

    pub(super) fn came(&mut self, lba: i64) {
        if self.first.is_none_or(|f| f > lba) || self.last.is_none_or(|l| lba > l + 1) {
            self.first = Some(lba);
        }
        self.last = Some(lba);
    }

    pub(super) fn put_swap(&mut self) {
        let Some((at, was, now)) = &self.swap else {
            return;
        };
        let mem = &mut self.cpu.mem;
        let at = if *at < 0 {
            (mem.len() as i64 + at).max(0) as usize
        } else {
            *at as usize
        };
        if mem.get(at..).is_some_and(|m| m.starts_with(was)) {
            let end = (at + now.len()).min(mem.len());
            mem[at..end].copy_from_slice(&now[..end - at]);
            self.swap = None;
        }
    }

    pub(super) fn tick(&mut self) -> Result<(), Halt> {
        let steps = self.cpu.steps;
        if self.pad.acknowledge.is_some_and(|a| steps >= a) {
            self.pad.acknowledge = None;
            self.interrupts(0x80);
        }
        if steps >= self.vblank {
            self.vblank = steps + FRAME;
            self.frame += 1;
            if self.frame - self.heard > QUIET {
                return Err(Halt::Stop(Why::Other)); // waits
            }
            if let Some(inside) = self.inside {
                let inside = if self.depth != 0 { inside + 1 } else { 0 };
                self.inside = Some(inside);
                if inside > STUCK {
                    self.stuck = true;
                    return Err(STOP);
                }
            }
            self.put_swap();
            if let (true, true, Some((at, size))) =
                (self.pad.plugged, self.pads != 0, self.pad.buffer)
            {
                let b = self.buttons();
                if size == 0 {
                    cpu::store(self, at, 4, 0xffff_0000 | b >> 8 | (b & 0xff) << 8)?;
                } else {
                    let report = [0, 0x41, b & 0xff, b >> 8];
                    for (i, v) in report.into_iter().take(size as usize).enumerate() {
                        cpu::store(self, at.wrapping_add(i as u32), 1, v)?;
                    }
                }
            }
            self.interrupts(1);
        }
        if self.drive.flag == 0 {
            let steps = self.cpu.steps;
            if let Some(q) = self.drive.queue.first() {
                if steps >= q.0 {
                    let (_, kind, data) = self.drive.queue.remove(0);
                    self.say(kind, data);
                }
            } else if self.drive.reading.is_some_and(|r| steps >= r) {
                self.sector_comes();
            }
        }
        self.plan();
        Ok(())
    }

    fn sector_comes(&mut self) {
        let raw = if self.drive.at < self.leadout {
            self.sectors.read(self.drive.at)
        } else {
            None
        };
        self.drive.reading = Some(self.cpu.steps + self.pace);
        let Some(raw) = raw else {
            self.drive.reading = None;
            self.drive.stat = 2;
            self.say(5, vec![3, 4]);
            return;
        };
        self.drive.at += 1;
        let d = &self.drive;
        let sound = raw[15] == 2 && raw[18] & 0x44 == 0x44;
        // sound goes to the speakers, or is not of the channel asked for
        let passes = sound && d.mode & 0x40 != 0;
        let filtered = sound && d.mode & 8 != 0 && raw[16..18] != d.filter[..];
        if !passes && !filtered {
            let lba = d.at - 1;
            let stat = d.stat;
            self.drive.buffer = Some((lba, raw));
            self.came(lba);
            self.say(1, vec![stat]);
        }
    }

    /// (LBA, bytes, address, entry) of the sectors around `pc` that are in memory as they are
    /// on the disc.
    pub(super) fn read_from(&self, pc: u32) -> Option<[u32; 4]> {
        let entry = (pc & (RAM as u32 - 1)) as usize;
        let mut runs: Vec<(usize, i64, usize)> = Vec::new(); // to, disc byte, end in memory
        for (&to, &(lba, first, size)) in &self.reads {
            let Some(raw) = self.sectors.read(lba) else {
                continue;
            };
            if cpu::part(&self.cpu.mem, to, to + size) != cpu::part(&raw, first, first + size) {
                continue;
            }
            let at = lba * 2048 + first as i64 - if raw[15] == 2 { 24 } else { 16 };
            match runs.last_mut() {
                Some(run) if run.1 - run.0 as i64 == at - to as i64 && to <= run.2 => {
                    run.2 = run.2.max(to + size);
                }
                _ => runs.push((to, at, to + size)),
            }
        }
        runs.into_iter()
            .find(|&(to, at, end)| (to..end).contains(&entry) && at % 2048 == 0)
            .map(|(to, at, end)| {
                [
                    (at / 2048) as u32,
                    (end - to) as u32,
                    to as u32 | pc & 0xe000_0000,
                    pc,
                ]
            })
    }
}
