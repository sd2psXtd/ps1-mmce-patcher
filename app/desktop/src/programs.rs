//! The list of the programs on a disc and what is inside the packed ones: blobs PEXE, UEXE,
//! EEXE and REXE, as `put_programs()` of `mmce_disc.py` in ps1-mmce writes them.

use crate::console::{self, Console, Files, Programs, Sectors};
use crate::cpu::{self, word, RAM};
use crate::disc::{self, Header};
use crate::rawprog::{self, find};
use crate::unpack::{self, cd_words};
use anyhow::{bail, ensure, Result};
use regex::bytes::Regex as BytesRegex;
use regex::Regex;
use std::collections::BTreeMap;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::sync::LazyLock;

const MAX_PROGRAMS: usize = 255;
const MAX_RAW: usize = 127;
const PART_SECTORS: i64 = 128; // looked at on both sides of a register table
const SHOWN_AT: u32 = 16; // EEXE: the first sector that shows it
const MAX_ARCHIVED: usize = 60; // programs in one file; a client has no room for more
const MAX_PACKED: i64 = 0x200000; // bytes of a packed program
const EXEC_STUB: [u8; 12] = [0xa0, 0, 0x0a, 0x24, 8, 0, 0x40, 1, 0x43, 0, 9, 0x24];
const LOAD_EXEC_STUB: [u8; 12] = [0xa0, 0, 0x0a, 0x24, 8, 0, 0x40, 1, 0x51, 0, 9, 0x24];
const MAX_LOADER: u32 = 0x32000; // bytes of a boot program that may be only a loader

/// What is seen while the sectors go by: PS-X EXE headers at the start of a sector, and tables
/// of the CD controller's registers in the first track.
#[derive(Default)]
pub struct Scan {
    found: Vec<(u32, u32)>,  // LBA, bytes
    tables: Vec<(u32, u32)>, // LBA, offset in its user data
}

fn first_end(h: &Header) -> u32 {
    h.tracks.get(1).map_or(h.count, |t| t.first)
}

impl Scan {
    /// Whole sectors from `lba` on.
    pub fn sectors(&mut self, h: &Header, lba: u32, raw: &[u8]) {
        for (i, sector) in raw.chunks_exact(h.size as usize).enumerate() {
            let lba = lba + i as u32;
            if h.tracks[0].kind != 0 && lba < first_end(h) {
                let user = &sector[disc::user_offset(h.size, h.tracks[0].kind)..][..2048];
                self.tables(lba, user);
            }
            let Some(at) = h.tracks.iter().rposition(|t| t.first <= lba) else {
                continue;
            };
            let track = &h.tracks[at];
            let user = disc::user_offset(h.size, track.kind);
            if track.kind == 0
                || self.found.len() >= MAX_PROGRAMS
                || !sector[user..].starts_with(b"PS-X EXE")
            {
                continue;
            }
            let header = &sector[user..];
            let pc = word(header, 0x10) & 0x1fff_ffff;
            let to = word(header, 0x18) & 0x1fff_ffff;
            let size = word(header, 0x1c);
            let end = h.tracks.get(at + 1).map_or(h.count, |t| t.first);
            let good = to >= 0xe800
                && to <= pc
                && u64::from(pc) < u64::from(to) + u64::from(size)
                && u64::from(to) + u64::from(size) <= 0x20_0000
                && pc & 3 == 0
                && u64::from(lba) + 1 + u64::from(size.div_ceil(2048)) <= u64::from(end);
            self.found.push((lba, if good { 2048 + size } else { 0 }));
        }
    }

    fn tables(&mut self, lba: u32, user: &[u8]) {
        for table in rawprog::registers() {
            let mut at = find(user, &table, 0);
            while let Some(here) = at {
                if here & 3 == 0 {
                    self.tables.push((lba, here as u32));
                }
                at = find(user, &table, here + 4);
            }
        }
    }

    /// From the sectors of an image. `progress(bytes)` of the sectors read.
    pub fn read(
        file: &mut File,
        h: &Header,
        mut progress: impl FnMut(u64) -> Result<()>,
    ) -> Result<Self> {
        let mut scan = Self::default();
        let mut buffer = vec![0; h.size as usize * 1024];
        let mut done = 0;
        let mut lba = 0;
        while lba < h.count {
            progress(done)?;
            let n = (h.count - lba).min(1024);
            let block = &mut buffer[..(n * h.size) as usize];
            file.seek(SeekFrom::Start(
                u64::from(h.offset) + u64::from(h.size) * u64::from(lba),
            ))?;
            file.read_exact(block)?;
            scan.sectors(h, lba, block);
            done += block.len() as u64;
            lba += n;
        }
        Ok(scan)
    }
}

struct Disc<'a> {
    file: &'a File,
    h: &'a Header,
    cancel: &'a dyn Fn() -> bool,
}

impl<'a> Disc<'a> {
    /// `size` bytes of the program at sector `lba`, user data only.
    fn read(&self, lba: u32, size: usize) -> Vec<u8> {
        let ssize = self.h.size as usize;
        let kind = self
            .h
            .tracks
            .iter()
            .rev()
            .find(|t| t.first <= lba)
            .map_or(self.h.tracks[0].kind, |t| t.kind);
        let mut raw = Vec::new();
        let mut file = self.file;
        let at = u64::from(self.h.offset) + u64::from(lba) * ssize as u64;
        if file.seek(SeekFrom::Start(at)).is_ok() {
            // A short read is what the Python tool gets too.
            let _ = file
                .take(size.div_ceil(2048) as u64 * ssize as u64)
                .read_to_end(&mut raw);
        }
        let from = disc::user_offset(self.h.size, kind);
        let mut data = if ssize == 2048 {
            raw
        } else {
            let mut data = Vec::with_capacity(raw.len() / ssize * 2048);
            for sector in raw.chunks(ssize) {
                data.extend_from_slice(cpu::part(sector, from, from + 2048));
            }
            data
        };
        data.truncate(size);
        data
    }

    fn file_data(&self, file: (u32, u32)) -> Vec<u8> {
        self.read(file.0, file.1 as usize)
    }

    /// The files in the ISO 9660 directories of the first track, as in A\B.C, no version.
    fn files(&self) -> Files {
        let mut files = Files::default();
        let end = first_end(self.h);
        if self.h.tracks[0].kind == 0 || end < 17 {
            return files;
        }
        let root = self.read(16, 2048);
        if root.len() < 2048 || &root[1..6] != b"CD001" {
            return files;
        }
        let mut seen = std::collections::HashSet::new();
        let mut left = vec![(word(&root, 158), word(&root, 166), String::new())];
        while let Some((lba, size, path)) = left.pop() {
            if seen.contains(&lba)
                || !(16 < lba && lba < end)
                || size > 1 << 20
                || u64::from(lba) + u64::from(size.div_ceil(2048)) > u64::from(end)
            {
                continue;
            }
            seen.insert(lba);
            let d = self.read(lba, size.div_ceil(2048) as usize * 2048);
            for sector in (0..d.len()).step_by(2048) {
                let stop = (sector + 2048).min(d.len());
                let mut pos = sector;
                while pos + 33 < stop && d[pos] > 33 {
                    let (at, n) = (word(&d, pos + 2), word(&d, pos + 10));
                    let length = usize::from(d[pos + 32]);
                    let part: String = cpu::part(&d, pos + 33, pos + 33 + length)
                        .iter()
                        .map(|&c| char::from(c))
                        .collect();
                    let name = path.clone() + &part.split(';').next().unwrap_or("").to_uppercase();
                    if d[pos + 25] & 2 != 0 {
                        if length > 1 || d[pos + 33] > 1 {
                            left.push((at, n, name + "\\"));
                        }
                    } else if u64::from(at) + u64::from(n.div_ceil(2048)) <= u64::from(end)
                        && files.get(&name).is_none()
                    {
                        files.0.push((name, at, n));
                    }
                    pos += usize::from(d[pos]);
                }
            }
        }
        files
    }

    /// The path of the program that SYSTEM.CNF names.
    fn boot_path(&self, files: &Files) -> String {
        static BOOT: LazyLock<Regex> = LazyLock::new(|| {
            Regex::new(r"(?i)BOOT[\s\x1c-\x1f]*=[\s\x1c-\x1f]*cdrom:\\*([^;\s\x1c-\x1f]+)").unwrap()
        });
        let text: String = files.get("SYSTEM.CNF").map_or_else(String::new, |f| {
            let data = self.file_data(f);
            cpu::part(&data, 0, 2048)
                .iter()
                .map(|&c| char::from(c))
                .collect()
        });
        BOOT.captures(&text)
            .map_or_else(|| "PSX.EXE".into(), |m| m[1].to_uppercase())
    }

    /// The console with this disc in the drive and `exe` in memory. None: it is no program.
    /// `instead`: the directory has file B under the name A.
    fn model(
        &self,
        files: &Files,
        exe: &[u8],
        instead: Option<(&str, &str)>,
    ) -> Option<Console<'a>> {
        let mut sectors = Sectors::new(
            self.file,
            self.h.offset.into(),
            self.h.size,
            first_end(self.h),
        );
        let mut shown = files.clone();
        if let Some((a, b)) = instead {
            let entry = |name| {
                let (lba, size) = files.get(name)?;
                let mut bytes = Vec::new();
                for v in [lba, size] {
                    bytes.extend_from_slice(&v.to_le_bytes());
                    bytes.extend_from_slice(&v.to_be_bytes());
                }
                Some(bytes)
            };
            sectors.replace = Some((entry(a)?, entry(b)?));
            let (lba, size) = files.get(b)?;
            if let Some(file) = shown.0.iter_mut().find(|f| f.0 == a) {
                (file.1, file.2) = (lba, size);
            }
        }
        let tracks = self.h.tracks.iter().map(|t| t.index.into()).collect();
        Console::new(
            exe,
            sectors,
            tracks,
            self.h.count.into(),
            shown,
            self.cancel,
        )
    }

    /// [boot program] if it starts itself again with the BIOS's LoadExec, by its name: it is
    /// twice in the list then.
    fn restarted(&self, found: &[(u32, u32)], files: &Files) -> Option<(u32, u32)> {
        let path = self.boot_path(files);
        let (lba, size) = files.get(&path).unwrap_or((0, 0));
        if !found.iter().any(|&(p, n)| p == lba && n != 0) || found.len() >= MAX_PROGRAMS {
            return None;
        }
        let exe = self.read(lba, size as usize);
        let mut pattern = String::from(r"(?i-u)cdrom0?:\\*");
        for c in path.chars() {
            match u8::try_from(c) {
                Ok(b'\\') => pattern.push_str(r"\\+"),
                Ok(byte) => pattern.push_str(&format!(r"\x{byte:02x}")),
                Err(_) => return None,
            }
        }
        let name = BytesRegex::new(&pattern).ok()?;
        (name.is_match(&exe) && find(&exe, &LOAD_EXEC_STUB, 0).is_some())
            .then(|| found.iter().find(|p| p.0 == lba).copied())
            .flatten()
    }

    /// What the boot program starts if it is only a loader: programs that are on the disc as
    /// they are in memory, or the last one, unpacked.
    fn started(&self, found: &[(u32, u32)], files: &Files) -> (Vec<[u32; 4]>, Option<Vec<u8>>) {
        let nothing = (Vec::new(), None);
        let Some(boot) = files.get(&self.boot_path(files)) else {
            return nothing;
        };
        if !found
            .iter()
            .any(|p| p.0 == boot.0 && 0 < p.1 && p.1 <= MAX_LOADER)
        {
            return nothing;
        }
        let exe = self.file_data(boot);
        if found.iter().any(|&(lba, size)| {
            size != 0 && self.read(lba, size.min(4096) as usize) != cpu::part(&exe, 0, 4096)
        }) {
            return nothing; // other programs on the disc: it starts those
        }
        let exe = unpack::unpack(&exe, self.cancel).unwrap_or(exe);
        // A sector's interrupt between two instructions of CD_cw can stop a loader for good,
        // on the console too: again with a drive that is a little faster, then as it was,
        // however long an interrupt lasts.
        let paces = [
            (console::SECTOR, Some(0)),
            (console::SECTOR * 7 / 8, Some(0)),
            (console::SECTOR, None),
        ];
        let mut last = None;
        for (pace, inside) in paces {
            let Some(mut model) = self.model(files, &exe, None) else {
                return nothing;
            };
            (model.pace, model.inside) = (pace, inside);
            model.run();
            let done = !model.found.is_empty() || !model.stuck;
            last = Some(model);
            if done {
                break;
            }
        }
        let Some(model) = last else {
            return nothing;
        };
        let Some(main) = model.main() else {
            return nothing;
        };
        if main.raw.is_none() {
            return (Vec::new(), Some(main.inside.clone()));
        }
        // a file: its own size, the last sector often goes through a buffer
        let size_at = |lba| files.0.iter().rev().find(|f| f.1 == lba).map(|f| f.2);
        let started = model
            .found
            .iter()
            .filter_map(|f| f.raw)
            .map(|[lba, size, to, entry]| {
                let own = i64::from(size_at(lba).unwrap_or(0));
                let n = i64::from(size);
                let size = match size_at(lba) {
                    Some(file) if n - 2048 < own && own < n + 2048 => file,
                    _ => size,
                };
                [lba, size, to, entry]
            })
            .collect();
        (started, None)
    }

    /// The programs that the boot program unpacks and starts with Exec, if no other program on
    /// the disc has a CD library as it lies there: it starts those.
    fn handed(&self, found: &[(u32, u32)], files: &Files) -> Programs {
        let Some(boot) = files.get(&self.boot_path(files)) else {
            return Programs::default();
        };
        if !found.iter().any(|p| p.0 == boot.0 && p.1 != 0) {
            return Programs::default();
        }
        let exe = self.file_data(boot);
        let main = unpack::unpack(&exe, self.cancel).unwrap_or_else(|| exe.clone());
        if find(&main, &EXEC_STUB, 0).is_none()
            || found.iter().any(|&(lba, size)| {
                size != 0
                    && self.read(lba, size.min(4096) as usize) != cpu::part(&exe, 0, 4096)
                    && cd_words(&self.read(lba, size as usize))
            })
        {
            return Programs::default();
        }
        let exe = main;
        let Some(mut model) = self.model(files, &exe, None) else {
            return Programs::default();
        };
        let mut handed = self
            .model(files, &exe, None)
            .map_or_else(Programs::default, |mut m| m.played());
        handed.update(model.programs(console::RUNS[0], 0, console::FIRST));
        if model.cut_off {
            // The menu may choose the next one only after a while, and one that gets too
            // long may not come back at all.
            if let Some(mut other) = self.model(files, &exe, None) {
                handed.update(other.programs(console::RUNS[1], 0, console::FIRST));
            }
        }
        // What it starts only later in the game: it finds another file of this kind that it
        // names, where it looks for the first one.
        let file_at = |lba: i64| {
            files
                .0
                .iter()
                .find(|f| {
                    i64::from(f.1) <= lba && lba < i64::from(f.1) + i64::from(f.2.div_ceil(2048))
                })
                .map(|f| f.0.as_str())
        };
        let read: Vec<(Option<&str>, u64, u32)> = model
            .execs
            .iter()
            .map(|e| (file_at(e.last.unwrap_or(0)), e.steps, e.key))
            .collect();
        let Some((number, (Some(first), steps, _))) = read
            .iter()
            .enumerate()
            .find(|(_, r)| r.0.is_some_and(|name| !name.is_empty()))
            .map(|(i, r)| (i + 1, *r))
        else {
            return handed;
        };
        let mut keys: Vec<u32> = read
            .iter()
            .filter(|r| r.0 == Some(first))
            .map(|r| r.2)
            .collect();
        keys.sort_unstable();
        keys.dedup();
        let archive = keys.len() > 1; // all of them are in that file
        if !handed.0.is_empty() && !archive {
            let text = exe.to_ascii_uppercase();
            let mut names: Vec<&str> = files.0.iter().map(|f| f.0.as_str()).collect();
            names.sort_unstable();
            let kind = |name: &'_ str| name.rsplit('.').next().unwrap_or("").to_owned();
            for name in names {
                let base = name.rsplit('\\').next().unwrap_or(name);
                let latin: Option<Vec<u8>> = base.chars().map(|c| u8::try_from(c).ok()).collect();
                if files.get(name) != Some(boot)
                    && !read.iter().any(|r| r.0 == Some(name))
                    && kind(base) == kind(first)
                    && latin.is_some_and(|b| b.is_empty() || find(&text, &b, 0).is_some())
                {
                    if let Some(mut other) = self.model(files, &exe, Some((first, name))) {
                        handed.update(other.programs(
                            console::RUNS[0],
                            number,
                            2 * steps + console::FIRST / 10,
                        ));
                    }
                }
            }
        }
        if archive {
            let more = self.archived(files, &exe, &model, first, &handed);
            handed.update(more);
        }
        handed
    }

    /// The other programs in the file `name`, out of which the loader has taken two at least.
    /// Whatever begins like those is put into its table in memory in place of the first of
    /// them, for the loader to unpack it. If the table is not found, the drive reads the other
    /// sectors, if that is proven to work for a longer program than the first one too.
    fn archived(
        &self,
        files: &Files,
        exe: &[u8],
        model: &Console,
        name: &str,
        handed: &Programs,
    ) -> Programs {
        let nothing = Programs::default;
        let Some((base, size)) = files.get(name) else {
            return nothing();
        };
        let (base, end) = (i64::from(base), i64::from(base + size / 2048));
        // by first sector: key, last sector
        let mut known: Vec<(i64, u32, i64)> = Vec::new();
        for e in &model.execs {
            let first = e.first.unwrap_or(0);
            if handed.has(e.key) && base <= first && first < end {
                let entry = (first, e.key, e.last.unwrap_or(first));
                match known.iter_mut().find(|k| k.0 == first) {
                    Some(k) => *k = entry,
                    None => known.push(entry),
                }
            }
        }
        if known.len() < 2 {
            return nothing();
        }
        let head: Vec<Vec<u8>> = (base..end)
            .map(|lba| {
                let mut head = self.read(lba as u32, 36);
                head.resize(36, 0);
                head
            })
            .collect();
        let at = |lba: i64| &head[(lba - base) as usize];
        let Some(lowest) = known.iter().map(|k| k.0).min() else {
            return nothing();
        };
        let one = at(lowest);
        let same: Vec<usize> = (0..36)
            .step_by(4)
            .filter(|&i| {
                known
                    .iter()
                    .all(|k| at(k.0)[i..i + 4] == at(known[0].0)[i..i + 4])
            })
            .collect();
        if same.iter().filter(|&&i| one[i..i + 4] != [0; 4]).count() < 2 {
            return nothing();
        }
        let others: Vec<i64> = (base..end)
            .filter(|&lba| same.iter().all(|&i| at(lba)[i..i + 4] == one[i..i + 4]))
            .collect();
        let Some((number, exec)) = model
            .execs
            .iter()
            .enumerate()
            .find(|(_, e)| e.first.is_some_and(|f| known.iter().any(|k| k.0 == f)))
            .map(|(i, e)| (i + 1, *e))
        else {
            return nothing();
        };
        let (Some(first), steps) = (exec.first, exec.steps) else {
            return nothing();
        };
        let last = exec.last.unwrap_or(first);
        if others.len() > MAX_ARCHIVED {
            return nothing();
        }
        let mut ways: Vec<Option<(i64, i64)>> = table_rows(model.memory(), &others, base)
            .into_iter()
            .map(Some)
            .collect();
        if known.iter().any(|k| k.2 - k.0 > last - first) {
            ways.push(None);
        }
        let mut order = others.clone();
        order.sort_by_key(|&lba| !known.iter().any(|k| k.0 == lba));
        'ways: for way in ways {
            let mut more = Programs::default();
            for &lba in &order {
                if lba == first {
                    continue;
                }
                if (self.cancel)() {
                    return nothing();
                }
                let Some(mut other) = self.model(files, exe, None) else {
                    return nothing();
                };
                if let Some((start, step)) = way {
                    let place = |x| {
                        others
                            .iter()
                            .position(|&o| o == x)
                            .map(|i| start + i as i64 * step)
                    };
                    let (Some(row), Some(new)) = (place(first), place(lba)) else {
                        return nothing();
                    };
                    let mem = model.memory();
                    let bytes = |at: i64| {
                        let at = if at < 0 { at + mem.len() as i64 } else { at };
                        let at = at.max(0) as usize;
                        cpu::part(mem, at, at + step.unsigned_abs() as usize).to_vec()
                    };
                    other.swap = Some((row, bytes(row), bytes(new)));
                } else {
                    let next = others.iter().copied().filter(|&x| x > lba).min();
                    other.exchange(first, last, lba, next.unwrap_or(end));
                }
                let found =
                    other.programs(console::RUNS[0], number, 2 * steps + console::FIRST / 10);
                if known.iter().any(|k| k.0 == lba && !found.has(k.1)) {
                    continue 'ways; // that does not work here
                }
                more.update(found);
            }
            return more;
        }
        nothing()
    }

    /// The programs in the first track that lie there packed in the way that is known, if one of
    /// the `found` ones may start them: it calls Exec.
    fn packed(&self, found: &[(u32, u32)]) -> Programs {
        let mut packed = Programs::default();
        if !found.iter().any(|&(lba, size)| {
            size != 0 && find(&self.read(lba, size as usize), &EXEC_STUB, 0).is_some()
        }) {
            return packed;
        }
        let end = i64::from(first_end(self.h));
        let stop = if self.h.tracks[0].kind != 0 { end } else { 0 };
        let mut before: Vec<u8> = Vec::new();
        for lba in (0..stop).step_by(1024) {
            if (self.cancel)() {
                break;
            }
            let mut b = before.clone();
            b.extend(self.read(lba as u32, (end - lba).min(1024) as usize * 2048));
            let base = lba * 2048 - before.len() as i64;
            let mut at = find(&b, unpack::PACKED, 0);
            while let Some(here) = at {
                let start = (base + here as i64 - 8).max(0);
                let size = MAX_PACKED.min((end - start / 2048) * 2048);
                let data = self.read((start / 2048) as u32, size.max(0) as usize);
                let data = cpu::part(&data, (start % 2048) as usize, data.len());
                if let Some(exe) = unpack::packed_program(data) {
                    if cd_words(&exe) {
                        let mut summed = exe[0x10..0x20].to_vec();
                        summed.extend_from_slice(&exe[0x800..]);
                        packed.put(console::image_sum(&summed), exe);
                    }
                }
                at = find(&b, unpack::PACKED, here + 1);
            }
            before = cpu::part(
                &b,
                b.len().saturating_sub(unpack::PACKED.len() - 1),
                b.len(),
            )
            .to_vec();
        }
        packed
    }

    /// The blob UEXE: what is inside those programs that unpack themselves, with its LBAs.
    /// `nested`: programs already unpacked, indexed by the loader's LBA.
    fn unpacked(
        &self,
        found: &[(u32, u32)],
        mut nested: BTreeMap<u32, Vec<u8>>,
    ) -> (Vec<u8>, usize) {
        let mut inside = Vec::new();
        for &(lba, size) in found {
            let exe = match nested.remove(&lba) {
                Some(exe) => Some(exe),
                _ if size != 0 => unpack::unpack(&self.read(lba, size as usize), self.cancel),
                _ => None,
            };
            if let Some(exe) = exe {
                inside.push((lba, exe));
            }
        }
        let mut head = (inside.len() as u32).to_le_bytes().to_vec();
        let mut at = (4 + 16 * inside.len()).next_multiple_of(2048);
        let count = inside.len();
        let mut data = Vec::new();
        for (lba, mut exe) in inside {
            exe.resize(exe.len().next_multiple_of(2048), 0);
            for v in [lba, at as u32, exe.len() as u32, crc32fast::hash(&exe)] {
                head.extend_from_slice(&v.to_le_bytes());
            }
            at += exe.len();
            data.append(&mut exe);
        }
        head.resize(head.len().next_multiple_of(2048), 0);
        head.append(&mut data);
        (head, count)
    }

    /// The blob EEXE: those programs that a loader unpacks for Exec, as an overlay of the disc.
    fn shown(&self, handed: &Programs) -> Vec<u8> {
        let end = first_end(self.h).min(0xffff);
        let mut table = Vec::new();
        let mut data = Vec::new();
        let mut lba = SHOWN_AT;
        for (count, (key, exe)) in handed.0.iter().enumerate() {
            let n = exe.len().div_ceil(2048) as u32;
            if lba + n > end || count > MAX_ARCHIVED {
                break;
            }
            for v in [0, lba, 2048 * n, *key] {
                table.extend_from_slice(&v.to_le_bytes());
            }
            data.extend_from_slice(exe);
            data.resize(data.len().next_multiple_of(2048), 0);
            lba += n;
        }
        if data.is_empty() {
            return vec![0; 2048];
        }
        let head = |crc: u32| {
            let mut head = b"OVL1".to_vec();
            for v in [1, 2048, crc, SHOWN_AT] {
                head.extend_from_slice(&v.to_le_bytes());
            }
            head.extend_from_slice(&((lba - SHOWN_AT) as u16).to_le_bytes());
            head.extend_from_slice(&[0, 0]);
            head
        };
        let mut blob = head(crc32fast::hash(&head(0)));
        blob.resize(1024, 0);
        blob.extend(table);
        blob.resize(2048, 0);
        blob.extend(data);
        blob
    }

    /// The blob REXE: programs without a PS-X EXE header, `started` and those files that are
    /// some.
    fn raw(&self, scan: &Scan, files: &Files, started: &[[u32; 4]]) -> Vec<u8> {
        let found = &scan.found;
        let sectors = |n: u32| n.div_ceil(2048);
        // Not again what is found already, an archive with programs with a header included.
        let mut known: Vec<(u32, u32)> = found.clone();
        known.extend(started.iter().map(|p| (p[0], p[1])));
        let mut raw = started.to_vec();
        // its loader enters every program at the start
        let bases: Vec<u32> = started
            .iter()
            .filter(|p| p[3] == p[2])
            .map(|p| p[2])
            .collect();
        let exe = files
            .get(&self.boot_path(files))
            .filter(|boot| found.iter().any(|p| p.0 == boot.0))
            .map_or_else(Vec::new, |boot| self.file_data(boot));
        let mut sorted: Vec<(u32, u32)> = files.0.iter().map(|f| (f.1, f.2)).collect();
        sorted.sort_unstable();
        sorted.dedup();
        for (lba, size) in sorted {
            if !(rawprog::LEAST..=rawprog::MOST).contains(&(size as usize))
                || known
                    .iter()
                    .any(|&(at, n)| at < lba + sectors(size) && lba < at + sectors(n))
                || (self.cancel)()
            {
                continue;
            }
            let data = self.read(lba, size as usize);
            if let Some((to, mut entry)) = rawprog::program(&data) {
                known.push((lba, size));
                if entry != 0 && exe.len() >= 2048 {
                    entry = rawprog::called(&exe, &data, to, entry)
                        .filter(|&a| a != 0)
                        .unwrap_or(entry);
                }
                if entry == 0 && bases.contains(&to) {
                    entry = to;
                }
                raw.push([lba, size, to, entry]);
            }
        }
        // Parts of larger files: an archive with pieces of the game that come over one another,
        // some with a CD library.
        let mut tables = scan.tables.clone();
        tables.sort_unstable();
        for (lba, offset) in tables {
            if known
                .iter()
                .any(|&(at, n)| at <= lba && lba < at + sectors(n.max(1)))
                || (self.cancel)()
            {
                continue;
            }
            let disc = first_end(self.h);
            let (at, n) = files
                .0
                .iter()
                .find(|f| f.1 <= lba && lba < f.1 + sectors(f.2))
                .map_or((0, u64::from(disc) * 2048), |f| (f.1, u64::from(f.2)));
            let lba = i64::from(lba);
            let first = i64::from(at).max(lba - PART_SECTORS);
            let end = (i64::from(at) + n.div_ceil(2048) as i64).min(lba + PART_SECTORS);
            let data = self.read(first as u32, ((end - first) * 2048).max(0) as usize);
            let table = (lba - first) as usize * 2048 + offset as usize;
            let Some((from, to_end, load)) = rawprog::part_of(&data, table) else {
                continue;
            };
            let base = first * 2048;
            let (mut at, mut end, mut to) = (base + from as i64, base + to_end as i64, load);
            // The library's last table may lie just behind what the calls lead to: one
            // program, not two.
            let byte = |q: &[u32; 4]| i64::from(q[0]) * 2048;
            let joined: Vec<[u32; 4]> = raw
                .iter()
                .filter(|q| {
                    i64::from(q[2]) - byte(q) == i64::from(to) - at
                        && byte(q) <= end
                        && at <= byte(q) + i64::from(q[1])
                })
                .copied()
                .collect();
            for q in joined {
                if let Some(i) = raw.iter().position(|x| *x == q) {
                    raw.remove(i);
                }
                at = at.min(byte(&q));
                end = end.max(byte(&q) + i64::from(q[1]));
                to = to.min(q[2]);
            }
            let (lba, size) = ((at / 2048) as u32, (end - at) as u32);
            known.push((lba, size));
            raw.push([lba, size, to, 0]);
        }
        raw.sort_unstable();
        raw.truncate(MAX_RAW);
        let mut blob = (raw.len() as u32).to_le_bytes().to_vec();
        for v in raw.iter().flatten() {
            blob.extend_from_slice(&v.to_le_bytes());
        }
        blob.resize(blob.len().max(2048), 0);
        blob
    }
}

/// (address, bytes from one row to the next) of tables that have these places on the disc one
/// after the other, or the other way round: as the time, or as sectors or bytes from the start
/// of the disc, of the file (sector `base`) or of the first place. The first three.
fn table_rows(mem: &[u8], places: &[i64], base: i64) -> Vec<(i64, i64)> {
    let mut found = Vec::new();
    if places.len() < 3 {
        return found;
    }
    let n = places.len() as i64;
    let times: Vec<[u8; 3]> = places
        .iter()
        .map(|&p| {
            [
                console::bcd((p + 150) / 4500),
                console::bcd((p + 150) / 75 % 60),
                console::bcd((p + 150) % 75),
            ]
        })
        .collect();
    let mut at = find(mem, &times[0], 0);
    while let Some(here) = at {
        for step in (-32_i64..36).step_by(4) {
            let here = here as i64;
            if here + step * n >= 0
                && times.iter().enumerate().all(|(i, t)| {
                    usize::try_from(here + i as i64 * step)
                        .ok()
                        .and_then(|at| mem.get(at..))
                        .is_some_and(|m| m.starts_with(t))
                })
            {
                found.push((here, step));
                if found.len() == 3 {
                    return found;
                }
            }
        }
        at = find(mem, &times[0], here + 1);
    }
    let words: Vec<i64> = mem[..RAM]
        .chunks_exact(4)
        .map(|c| word(c, 0).into())
        .collect();
    for step in 1..9_usize {
        let apart: Vec<i64> = (0..words.len() - step)
            .map(|i| words[i + step] - words[i])
            .collect();
        for (way, unit) in [(1, 1), (1, 2048), (-1, 1), (-1, 2048)] {
            let mut pairs: Vec<i64> = places.windows(2).map(|p| p[1] - p[0]).collect();
            if way < 0 {
                pairs.reverse();
            }
            let steps: Vec<i64> = pairs.iter().map(|d| d * unit * way).collect();
            for at in (0..apart.len()).filter(|&at| apart[at] == steps[0]) {
                let zero = if way == 1 {
                    at
                } else {
                    at + step * steps.len()
                };
                if steps
                    .iter()
                    .enumerate()
                    .all(|(i, &d)| apart.get(at + i * step) == Some(&d))
                    && words.get(zero).is_some_and(|&w| {
                        w == places[0] * unit || w == (places[0] - base) * unit || w == 0
                    })
                {
                    found.push((4 * zero as i64, 4 * step as i64 * way));
                    if found.len() == 3 {
                        return found;
                    }
                }
            }
        }
    }
    found
}

/// The blobs of an image, and whether each says something: an empty one is written only over an
/// older one.
pub struct Index {
    pub blobs: [([u8; 4], Vec<u8>, bool); 4],
}

/// The LBAs that a UEXE blob lists.
fn listed(uexe: &[u8]) -> Vec<u32> {
    if uexe.len() < 4 {
        return Vec::new();
    }
    uexe[4..]
        .chunks_exact(16)
        .take(word(uexe, 0) as usize)
        .map(|row| word(row, 0))
        .collect()
}

impl Index {
    /// The blobs that go into a new image.
    pub fn new_blobs(&self) -> impl Iterator<Item = ([u8; 4], &[u8])> {
        self.blobs
            .iter()
            .filter(|b| b.2)
            .map(|(tag, data, _)| (*tag, data.as_slice()))
    }

    /// Brings the image up to date. False: its index has something that this program cannot
    /// make (the Python tool did), and stays as it is.
    pub fn renew(&self, file: &mut File) -> Result<bool> {
        let directory = disc::directory(file)?;
        let old = disc::find(file, &directory, b"UEXE")?;
        let ours = listed(&self.blobs[1].1);
        if old.is_some_and(|old| listed(&old).iter().any(|lba| !ours.contains(lba))) {
            return Ok(false);
        }
        let mut changed = Vec::new();
        for (tag, data, some) in &self.blobs {
            let old = disc::find(file, &directory, tag)?;
            if old.as_ref() != Some(data) && (*some || old.is_some()) {
                changed.push((*tag, data.as_slice()));
            }
        }
        if !changed.is_empty() {
            disc::set(file, &changed)?;
        }
        Ok(true)
    }
}

/// Finds the programs, and what is inside the packed ones. Runs of loaders on the model may
/// take many seconds; `cancel` is looked at all the time.
pub fn index(file: &File, h: &Header, scan: &Scan, cancel: &dyn Fn() -> bool) -> Result<Index> {
    ensure!(!h.tracks.is_empty(), "The image has no tracks");
    let disc = Disc { file, h, cancel };
    let mut nested = BTreeMap::new();
    for pair in scan.found.windows(2) {
        let (lba, size) = pair[0];
        if size != 0 && pair[1].0 == lba + 1 {
            ensure!(!cancel(), "Stopped");
            if let Some(exe) = unpack::bpe_program(&disc.read(lba, size as usize)) {
                nested.insert(lba, exe);
            }
        }
    }
    // A validated inner header belongs to the loader, not to a second program on disc.
    let found: Vec<_> = scan
        .found
        .iter()
        .copied()
        .filter(|&(lba, _)| lba == 0 || !nested.contains_key(&(lba - 1)))
        .collect();
    let files = disc.files();
    let mut listed = found.clone();
    listed.extend(disc.restarted(&found, &files));
    let mut pexe = (listed.len() as u32).to_le_bytes().to_vec();
    for v in listed.iter().flat_map(|&(lba, size)| [lba, size]) {
        pexe.extend_from_slice(&v.to_le_bytes());
    }
    let (mut started, mut program) = disc.started(&found, &files);
    let mut handed = disc.packed(&found);
    if handed.0.is_empty() {
        handed = disc.handed(&found, &files);
    }
    if handed.0.len() > 1 {
        started.clear(); // the loader has more than one, and gets them all
        program = None;
    } else if !started.is_empty() || program.is_some() {
        handed = Programs::default();
    }
    if let Some((lba, exe)) = program.and_then(|exe| {
        let boot = files.get(&disc.boot_path(&files))?;
        Some((boot.0, exe))
    }) {
        nested.insert(lba, exe);
    }
    let (uexe, inside) = disc.unpacked(&found, nested);
    let eexe = disc.shown(&handed);
    let rexe = disc.raw(scan, &files, &started);
    if cancel() {
        bail!("Stopped");
    }
    let some_exec = eexe.iter().any(|&b| b != 0);
    let some_raw = rexe[..4] != [0; 4];
    Ok(Index {
        blobs: [
            (*b"PEXE", pexe, true),
            (*b"UEXE", uexe, inside != 0),
            (*b"EEXE", eexe, some_exec),
            (*b"REXE", rexe, some_raw),
        ],
    })
}
