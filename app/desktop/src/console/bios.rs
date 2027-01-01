//! The BIOS of the model.

use super::{Console, Thread, BIG, EXEC_BACK};
use crate::cpu::{self, word, Bus, Halt, Regs, RAM, STOP};

#[derive(Clone, Copy, PartialEq)]
enum Call {
    Abs,
    Atoi,
    Setjmp,
    Longjmp,
    Strcat,
    Strncat,
    Strcmp,
    Strncmp,
    Strcpy,
    Strncpy,
    Strlen,
    Strchr,
    Strrchr,
    Strstr,
    Toupper,
    Tolower,
    Bcopy,
    Bzero,
    Bcmp,
    Memcpy,
    Memset,
    Memmove,
    Memcmp,
    Rand,
    Srand,
    Qsort,
    Malloc,
    Free,
    Calloc,
    InitHeap,
    LoadTest,
    Load,
    Exec,
    GetGpuStatus,
    LoadExec,
    One,
    GetConf,
    Stop,
    Card,
    DeliverEvent,
    OpenEvent,
    CloseEvent,
    WaitEvent,
    TestEvent,
    EnableEvent,
    DisableEvent,
    OpenTh,
    CloseTh,
    ChangeTh,
    InitPad,
    StartPad,
    OutdatedPadInitAndStart,
    ReturnFromException,
    ResetEntryInt,
    HookEntryInt,
    UnDeliverEvent,
    GetC0Table,
    GetB0Table,
    ChangeClearPad,
    SysEnqIntRP,
    SysDeqIntRP,
    ChangeClearRCnt,
}

fn call_name(table: u32, f: u32) -> Option<Call> {
    use Call::*;
    Some(match (table, f) {
        (0xa0, 0x0e | 0x0f) => Abs,
        (0xa0, 0x10 | 0x11) => Atoi,
        (0xa0, 0x13) => Setjmp,
        (0xa0, 0x14) => Longjmp,
        (0xa0, 0x15) => Strcat,
        (0xa0, 0x16) => Strncat,
        (0xa0, 0x17) => Strcmp,
        (0xa0, 0x18) => Strncmp,
        (0xa0, 0x19) => Strcpy,
        (0xa0, 0x1a) => Strncpy,
        (0xa0, 0x1b) => Strlen,
        (0xa0, 0x1c | 0x1e) => Strchr,
        (0xa0, 0x1d | 0x1f) => Strrchr,
        (0xa0, 0x24) => Strstr,
        (0xa0, 0x25) => Toupper,
        (0xa0, 0x26) => Tolower,
        (0xa0, 0x27) => Bcopy,
        (0xa0, 0x28) => Bzero,
        (0xa0, 0x29) => Bcmp,
        (0xa0, 0x2a) => Memcpy,
        (0xa0, 0x2b) => Memset,
        (0xa0, 0x2c) => Memmove,
        (0xa0, 0x2d) => Memcmp,
        (0xa0, 0x2f) => Rand,
        (0xa0, 0x30) => Srand,
        (0xa0, 0x31) => Qsort,
        (0xa0, 0x33) => Malloc,
        (0xa0, 0x34) => Free,
        (0xa0, 0x37) => Calloc,
        (0xa0, 0x39) => InitHeap,
        (0xa0, 0x41) => LoadTest,
        (0xa0, 0x42) => Load,
        (0xa0, 0x43) => Exec,
        (0xa0, 0x4d) => GetGpuStatus,
        (0xa0, 0x51) => LoadExec,
        (0xa0, 0x54 | 0x71) => One,
        (0xa0, 0x9d) => GetConf,
        (0xa0, 0x3a | 0x40 | 0xa0 | 0xa1) => Stop,
        (0xa0, 0xab | 0xac) => Card,
        (0xb0, 0x07) => DeliverEvent,
        (0xb0, 0x08) => OpenEvent,
        (0xb0, 0x09) => CloseEvent,
        (0xb0, 0x0a) => WaitEvent,
        (0xb0, 0x0b) => TestEvent,
        (0xb0, 0x0c) => EnableEvent,
        (0xb0, 0x0d) => DisableEvent,
        (0xb0, 0x0e) => OpenTh,
        (0xb0, 0x0f) => CloseTh,
        (0xb0, 0x10) => ChangeTh,
        (0xb0, 0x12) => InitPad,
        (0xb0, 0x13) => StartPad,
        (0xb0, 0x15) => OutdatedPadInitAndStart,
        (0xb0, 0x17) => ReturnFromException,
        (0xb0, 0x18) => ResetEntryInt,
        (0xb0, 0x19) => HookEntryInt,
        (0xb0, 0x20) => UnDeliverEvent,
        (0xb0, 0x4a..=0x4c) => One,
        (0xb0, 0x4e | 0x4f) => Card,
        (0xb0, 0x56) => GetC0Table,
        (0xb0, 0x57) => GetB0Table,
        (0xb0, 0x5b) => ChangeClearPad,
        (0xc0, 2) => SysEnqIntRP,
        (0xc0, 3) => SysDeqIntRP,
        (0xc0, 0x0a) => ChangeClearRCnt,
        _ => return None,
    })
}

const NONE: u32 = u32::MAX;

/// Sorts as Python's list.sort does for up to 63 items, so that the program's comparison
/// function runs the same number of times: the run at the start, then binary insertion.
/// Longer lists are sorted in runs of 32 to 64 that are merged.
fn sort<E>(
    items: &mut [Vec<u8>],
    less: &mut impl FnMut(&[u8], &[u8]) -> Result<bool, E>,
) -> Result<(), E> {
    let n = items.len();
    if n < 2 {
        return Ok(());
    }
    let (mut size, mut odd) = (n, 0);
    while size >= 64 {
        odd |= size & 1;
        size >>= 1;
    }
    let min_run = size + odd;
    for run in items.chunks_mut(min_run) {
        insert(run, less)?;
    }
    let mut width = min_run;
    while width < n {
        for run in items.chunks_mut(2 * width) {
            if run.len() > width {
                let left = run[..width].to_vec();
                let (mut i, mut j, mut k) = (0, width, 0);
                while i < left.len() && j < run.len() {
                    if less(&run[j], &left[i])? {
                        run.swap(k, j);
                        j += 1;
                    } else {
                        run[k].clone_from(&left[i]);
                        i += 1;
                    }
                    k += 1;
                }
                for item in &left[i..] {
                    run[k].clone_from(item);
                    k += 1;
                }
            }
        }
        width *= 2;
    }
    Ok(())
}

fn insert<E>(
    items: &mut [Vec<u8>],
    less: &mut impl FnMut(&[u8], &[u8]) -> Result<bool, E>,
) -> Result<(), E> {
    if items.len() < 2 {
        return Ok(());
    }
    let mut done = 2;
    if less(&items[1], &items[0])? {
        while done < items.len() && less(&items[done], &items[done - 1])? {
            done += 1;
        }
        items[..done].reverse();
    } else {
        while done < items.len() && !less(&items[done], &items[done - 1])? {
            done += 1;
        }
    }
    for at in done..items.len() {
        let (mut left, mut right) = (0, at);
        while left < right {
            let middle = left + (right - left) / 2;
            if less(&items[at], &items[middle])? {
                right = middle;
            } else {
                left = middle + 1;
            }
        }
        items[left..=at].rotate_right(1);
    }
    Ok(())
}

fn space(c: u8) -> bool {
    matches!(c, 9..=13 | 28..=32 | 0x85 | 0xa0)
}

impl Console<'_> {
    pub(super) fn bios(&mut self, table: u32) -> Result<u32, Halt> {
        let f = self.cpu.r[9] & 0xff;
        let a = [self.cpu.r[4], self.cpu.r[5], self.cpu.r[6], self.cpu.r[7]];
        self.cpu.r[2] = self.function(table, f, a)?;
        Ok(self.go.take().unwrap_or(self.cpu.r[31]))
    }

    fn byte(&mut self, a: u32) -> Result<u8, Halt> {
        Ok(cpu::load(self, a, 1)? as u8)
    }

    fn bytes(&mut self, a: u32, n: u32) -> Result<Vec<u8>, Halt> {
        let mut out = Vec::new();
        for i in 0..n {
            if i & 0xf_ffff == 0xf_ffff && (self.cancel)() {
                return Err(STOP);
            }
            out.push(self.byte(a.wrapping_add(i))?);
        }
        Ok(out)
    }

    fn store_bytes(&mut self, to: u32, data: &[u8]) -> Result<(), Halt> {
        for (i, &v) in data.iter().enumerate() {
            cpu::store(self, to.wrapping_add(i as u32), 1, v.into())?;
        }
        Ok(())
    }

    fn store_words(&mut self, to: u32, data: &[u32]) -> Result<(), Halt> {
        for (i, &v) in data.iter().enumerate() {
            cpu::store(self, to.wrapping_add(4 * i as u32), 4, v)?;
        }
        Ok(())
    }

    fn text(&mut self, a: u32) -> Result<Vec<u8>, Halt> {
        let mut out = Vec::new();
        while out.len() < 256 {
            let c = self.byte(a.wrapping_add(out.len() as u32))?;
            if c == 0 {
                break;
            }
            out.push(c);
        }
        Ok(out)
    }

    fn function(&mut self, table: u32, f: u32, a: [u32; 4]) -> Result<u32, Halt> {
        use Call::*;
        if table == 0xa0 && f < 0x0a {
            return self.file(f, a);
        }
        if table == 0xb0 && (0x32..0x3c).contains(&f) {
            return self.file(f - 0x32, a);
        }
        let Some(name) = call_name(table, f) else {
            return Ok(0);
        };
        Ok(match name {
            Memcpy | Memmove | Bcopy => {
                let (to, at) = if name == Bcopy {
                    (a[1], a[0])
                } else {
                    (a[0], a[1])
                };
                if a[2] < RAM as u32 {
                    let data = self.bytes(at, a[2])?;
                    self.store_bytes(to, &data)?;
                }
                a[0]
            }
            Memset | Bzero => {
                let (v, n) = if name == Memset {
                    (a[1] as u8, a[2])
                } else {
                    (0, a[1])
                };
                if n < RAM as u32 {
                    self.store_bytes(a[0], &vec![v; n as usize])?;
                }
                a[0]
            }
            Strcmp | Strncmp | Memcmp | Bcmp => {
                let (mut x, mut y) = if matches!(name, Strcmp | Strncmp) {
                    (self.text(a[0])?, self.text(a[1])?)
                } else {
                    (self.bytes(a[0], a[2])?, self.bytes(a[1], a[2])?)
                };
                if name == Strncmp {
                    x.truncate(a[2] as usize);
                    y.truncate(a[2] as usize);
                }
                x.cmp(&y) as i32 as u32
            }
            Strcpy | Strcat | Strncpy | Strncat => {
                let mut x = self.text(a[1])?;
                x.push(0);
                let cat = matches!(name, Strcat | Strncat);
                let to = if cat {
                    a[0].wrapping_add(self.text(a[0])?.len() as u32)
                } else {
                    a[0]
                };
                if matches!(name, Strncpy | Strncat) {
                    x.truncate(a[2] as usize);
                    if cat {
                        x.push(0);
                    }
                }
                self.store_bytes(to, &x)?;
                a[0]
            }
            Strlen => self.text(a[0])?.len() as u32,
            Strchr | Strrchr => {
                let mut x = self.text(a[0])?;
                x.push(0);
                let c = a[1] as u8;
                let at = if name == Strchr {
                    x.iter().position(|&v| v == c)
                } else {
                    x.iter().rposition(|&v| v == c)
                };
                at.map_or(0, |at| a[0].wrapping_add(at as u32))
            }
            Strstr => {
                let part = self.text(a[1])?;
                let text = self.text(a[0])?;
                if part.is_empty() {
                    0
                } else {
                    text.windows(part.len())
                        .position(|w| w == part)
                        .map_or(0, |at| a[0].wrapping_add(at as u32))
                }
            }
            Toupper | Tolower => {
                let c = a[0] as u8;
                if !c.is_ascii() {
                    a[0]
                } else if name == Toupper {
                    c.to_ascii_uppercase().into()
                } else {
                    c.to_ascii_lowercase().into()
                }
            }
            Atoi => {
                let text = self.text(a[0])?;
                let from = text.iter().position(|&c| !space(c)).unwrap_or(text.len());
                let to = text
                    .iter()
                    .rposition(|&c| !space(c))
                    .map_or(from, |at| at + 1);
                let x = &text[from..to];
                let sign = matches!(x.first(), Some(b'+' | b'-'));
                let digits = x[usize::from(sign)..]
                    .iter()
                    .take_while(|c| c.is_ascii_digit());
                let v = digits.fold(0_u32, |v, &c| {
                    v.wrapping_mul(10).wrapping_add((c - b'0').into())
                });
                if x.first() == Some(&b'-') {
                    v.wrapping_neg()
                } else {
                    v
                }
            }
            Abs => (a[0] as i32).unsigned_abs(),
            Rand => {
                self.seed = self.seed.wrapping_mul(0x41c6_4e6d).wrapping_add(0x3039);
                self.seed >> 16 & 0x7fff
            }
            Srand => {
                self.seed = a[0];
                0
            }
            Setjmp => {
                let r = self.cpu.r;
                let mut w = vec![r[31], r[29], r[30]];
                w.extend_from_slice(&r[16..24]);
                w.push(r[28]);
                self.store_words(a[0], &w)?;
                0
            }
            Longjmp => {
                self.go = Some(self.jump(a[0], a[1])?);
                a[1]
            }
            Qsort => {
                let (n, size, function) = (a[1], a[2], a[3]);
                let keep: Regs = self.cpu.r;
                if u64::from(n) * u64::from(size) >= RAM as u64 {
                    return Err(STOP);
                }
                if size == 0 && n > 0x10000 {
                    return Err(STOP);
                }
                let mut items = Vec::new();
                for i in 0..n {
                    items.push(self.bytes(a[0].wrapping_add(size * i), size)?);
                }
                sort(&mut items, &mut |x, y| {
                    for (at, item) in [(0xc000, x), (0xd000, y)] {
                        let end = (at + item.len()).min(self.cpu.mem.len());
                        self.cpu.mem[at..end].copy_from_slice(&item[..end - at]);
                    }
                    Ok::<_, Halt>((self.call(function, &[0x8000_c000, 0x8000_d000])? as i32) < 0)
                })?;
                self.store_bytes(a[0], &items.concat())?;
                self.cpu.r = keep;
                0
            }
            InitHeap => {
                let at = (i64::from(a[0]) + 3) & !3;
                self.heap = vec![(at, i64::from(a[1] & !3), true)];
                if self.entered.is_some() {
                    self.trim(a[0], a[1]);
                    if self.found.last().is_some_and(|f| f.inside.len() > BIG) {
                        return Err(STOP); // program found
                    }
                }
                0
            }
            Malloc | Calloc => {
                let n = if name == Calloc {
                    u64::from(a[0]) * u64::from(a[1])
                } else {
                    u64::from(a[0])
                };
                let need = i64::try_from((u128::from(n) + 3) & !3)
                    .unwrap_or(i64::MAX - 4)
                    .saturating_add(4);
                let Some(i) = self
                    .heap
                    .iter()
                    .position(|&(_, size, free)| free && size >= need)
                else {
                    return Ok(0);
                };
                let (at, size, _) = self.heap[i];
                self.heap[i] = (at, need, false);
                if size > need {
                    self.heap.insert(i + 1, (at + need, size - need, true));
                }
                cpu::store(self, at as u32, 4, (need - 4) as u32)?; // its size stands before it
                if name == Calloc {
                    self.store_bytes(at as u32 + 4, &vec![0; n as usize])?;
                }
                at as u32 + 4
            }
            Free => {
                // used again: a program may count on where the next one comes
                let heap = &mut self.heap;
                if let Some(i) = heap.iter().position(|b| b.0 + 4 == i64::from(a[0])) {
                    heap[i].2 = true;
                    for k in [Some(i), i.checked_sub(1)].into_iter().flatten() {
                        if k + 1 < heap.len() && heap[k].2 && heap[k + 1].2 {
                            heap[k].1 += heap.remove(k + 1).1;
                        }
                    }
                }
                0
            }
            GetConf => {
                for (&to, v) in a.iter().zip([16, 4, 0x801f_ff00]) {
                    cpu::store(self, to, 4, v)?;
                }
                0
            }
            GetGpuStatus => self.register(0x1f80_1814) as u32,
            Exec => self.exec(a)?,
            LoadExec => return Err(STOP),
            Load | LoadTest => self.load_program(name == Load, a)?,
            OpenEvent => {
                self.events.push(Some([a[0], a[1], a[2], a[3], 0, 0]));
                if self.events.len() > 0x10000 {
                    return Err(STOP);
                }
                0xf100_0000 | (self.events.len() - 1) as u32
            }
            CloseEvent | EnableEvent | DisableEvent | TestEvent | WaitEvent => {
                let i = (a[0] & 0xffff) as usize;
                let event = (a[0] >> 16 == 0xf100)
                    .then(|| self.events.get(i).copied().flatten())
                    .flatten();
                let Some(mut e) = event else {
                    return Ok(0);
                };
                if name == CloseEvent {
                    self.events[i] = None;
                    return Ok(1);
                }
                let mut result = 1;
                if name == EnableEvent {
                    (e[4], e[5]) = (1, 0);
                } else if name == DisableEvent {
                    e[4] = 0;
                } else if e[5] != 0 {
                    e[5] = 0;
                } else if name == WaitEvent && e[4] != 0 {
                    self.wait();
                    self.go = Some(0x8000_00b0);
                    self.cpu.r[9] = 0x0a;
                } else {
                    result = 0;
                }
                self.events[i] = Some(e);
                result
            }
            DeliverEvent => {
                self.deliver(a[0], a[1])?;
                0
            }
            UnDeliverEvent => {
                for e in self.events.iter_mut().flatten() {
                    if e[0] == a[0] && e[1] == a[1] {
                        e[5] = 0;
                    }
                }
                0
            }
            OpenTh => {
                let Some(free) = (1..8).find(|&i| self.threads[i].is_none()) else {
                    return Ok(NONE);
                };
                let mut r = [0; 34];
                (r[28], r[29], r[30]) = (a[2], a[1], a[1]);
                self.threads[free] = Some(Thread {
                    r,
                    pc: a[0],
                    sr: 0x4000_0405,
                });
                0xff00_0000 | free as u32
            }
            CloseTh => {
                self.threads[(a[0] & 7) as usize] = None;
                1
            }
            ChangeTh => {
                let i = (a[0] & 7) as usize;
                if self.depth != 0 {
                    self.now = i;
                    return Ok(1);
                }
                let mut r = self.cpu.r;
                r[2] = 1;
                self.threads[self.now] = Some(Thread {
                    r,
                    pc: self.cpu.r[31],
                    sr: self.cpu.sr,
                });
                if self.threads[i].is_none() {
                    return Err(STOP);
                }
                self.now = i;
                self.go = Some(self.leave()?);
                self.cpu.r[2]
            }
            ReturnFromException => return Err(Halt::Leave),
            ResetEntryInt => {
                self.hook = 0;
                0
            }
            HookEntryInt => {
                self.hook = a[0];
                0
            }
            SysEnqIntRP | SysDeqIntRP => {
                let chain = &mut self.chains[(a[0] & 3) as usize];
                if let Some(at) = chain.iter().position(|&x| x == a[1]) {
                    chain.remove(at);
                }
                if name == SysEnqIntRP {
                    chain.insert(0, a[1]);
                }
                0
            }
            ChangeClearRCnt => std::mem::replace(&mut self.ack[(a[0] & 3) as usize], a[1]),
            ChangeClearPad => {
                self.pad_ack = a[0];
                0
            }
            InitPad => {
                for (at, n) in [(a[0], a[1]), (a[2], a[3])] {
                    self.store_bytes(at, &vec![0xff; n.min(34) as usize])?;
                }
                self.pad.buffer = Some((a[0], a[1]));
                1
            }
            StartPad => {
                self.pads = 1;
                self.imask |= 1;
                1
            }
            OutdatedPadInitAndStart => {
                cpu::store(self, a[1], 4, NONE)?;
                self.pad.buffer = Some((a[1], 0));
                self.pads = 1;
                self.imask |= 1;
                2
            }
            GetB0Table => 0x8000_0b00,
            GetC0Table => 0x8000_0e00,
            Card => {
                // no card: the answer is an event
                self.deliver(0xf400_0001, 0x100)?;
                self.deliver(0xf000_0011, 0x100)?;
                1
            }
            Stop => return Err(STOP),
            One => 1,
        })
    }

    fn exec(&mut self, a: [u32; 4]) -> Result<u32, Halt> {
        let mut head = [0; 10];
        for (i, field) in head.iter_mut().enumerate() {
            *field = cpu::load(self, a[0].wrapping_add(4 * i as u32), 4)?;
        }
        let [pc, gp, _, _, _, _, bss, size, sp, more] = head;
        if self.handed.is_some() {
            let known = self.hand(a[0])?;
            if self.execs.len() == self.stop {
                return Err(STOP); // as far as that
            }
            if known {
                return Ok(0);
            }
        }
        if self.saved.len() > 0x10000 {
            return Err(STOP);
        }
        self.saved.push(self.cpu.r);
        if size < RAM as u32 {
            for i in 0..size {
                cpu::store(self, bss.wrapping_add(i), 1, 0)?;
            }
        }
        let r = &mut self.cpu().r;
        if sp != 0 {
            r[29] = sp.wrapping_add(more);
            r[30] = r[29];
        }
        (r[4], r[5], r[28], r[31]) = (a[1], a[2], gp, 0x8000_0000 | EXEC_BACK);
        self.go = Some(pc);
        Ok(1)
    }

    /// The name of a file on the CD as the directory has it.
    fn path(&mut self, a: u32) -> Result<Option<String>, Halt> {
        let name: String = self
            .text(a)?
            .iter()
            .map(|&c| char::from(c))
            .collect::<String>()
            .to_uppercase();
        if !name.starts_with("CDROM") {
            return Ok(None);
        }
        let name = name.split_once(':').map_or(name.as_str(), |(_, rest)| rest);
        let name = name.replace('/', "\\");
        let name = name.trim_start_matches('\\').split(';').next();
        Ok(name.map(str::to_owned))
    }

    fn data(&self, mut lba: i64, size: usize) -> Vec<u8> {
        let mut out = Vec::new();
        while out.len() < size {
            let Some(raw) = self.sectors.read(lba) else {
                break;
            };
            let from = if raw[15] == 2 { 24 } else { 16 };
            out.extend_from_slice(&raw[from..from + 2048]);
            lba += 1;
        }
        out.truncate(size);
        out
    }

    fn load_program(&mut self, load: bool, a: [u32; 4]) -> Result<u32, Halt> {
        let found = self.path(a[0])?.and_then(|path| self.files.get(&path));
        let Some((lba, size)) = found else {
            return Ok(0);
        };
        if size > 16 << 20 {
            return Err(STOP);
        }
        let data = self.data(lba.into(), size as usize);
        if data.len() < 0x4c || &data[..8] != b"PS-X EXE" {
            return Ok(0);
        }
        self.store_bytes(a[1], &data[0x10..0x4c])?;
        if load {
            let (to, n) = (word(&data, 0x18), word(&data, 0x1c));
            let to = (to & (RAM as u32 - 1)) as usize;
            self.put(to, cpu::part(&data, 2048, 2048 + n as usize));
        }
        Ok(1)
    }

    /// open, lseek, read, write, close, ... of the BIOS
    fn file(&mut self, f: u32, a: [u32; 4]) -> Result<u32, Halt> {
        if f == 0 {
            let found = self.path(a[0])?.and_then(|path| self.files.get(&path));
            let Some((lba, size)) = found else {
                return Ok(NONE);
            };
            if self.handles.len() >= 0x10000 {
                return Err(STOP);
            }
            self.handles.push((lba, size, 0));
            return Ok(self.handles.len() as u32 + 1);
        }
        let i = (a[0] as usize).wrapping_sub(2);
        let Some(&(lba, size, mut position)) = self.handles.get(i) else {
            return Ok(match f {
                1 | 2 | 4 => NONE,
                3 => a[2],
                _ => 0,
            });
        };
        let result = match f {
            1 => {
                position = i64::from(a[1]) + if a[2] == 1 { position } else { 0 };
                position as u32
            }
            2 => {
                let at = position;
                let n = i64::from(a[2]).min((i64::from(size) - at).max(0));
                if n > 16 << 20 {
                    return Err(STOP);
                }
                let first = i64::from(lba) + at / 2048;
                let data = self.data(first, (at % 2048 + n) as usize);
                let data = cpu::part(&data, (at % 2048) as usize, data.len());
                self.came(first);
                let last = i64::from(lba) + (at + n - 1).max(at) / 2048;
                self.last = Some(last);
                self.taken = Some(last);
                let to = (a[1] & (RAM as u32 - 1)) as usize;
                if at % 2048 == 0 {
                    for i in (0..n).step_by(2048) {
                        self.reads.insert(
                            to + i as usize,
                            (
                                i64::from(lba) + (at + i) / 2048,
                                24,
                                (n - i).min(2048) as usize,
                            ),
                        );
                    }
                }
                self.put(to, data);
                position += n;
                n as u32
            }
            _ => 0,
        };
        self.handles[i].2 = position;
        Ok(result)
    }
}
