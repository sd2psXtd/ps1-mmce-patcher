//! Programs without a PS-X EXE header: `psx_raw.py` of ps1-mmce. Nothing in such a file says
//! where it goes, but the targets of its calls are the starts of its functions, and only one
//! load address makes them so.

use crate::cpu::{part, word};
use std::collections::HashMap;

pub const LEAST: usize = 4096; // bytes of such a file
pub const MOST: usize = 0x1f0000;
const CLEAR_BSS: [u8; 8] = [0, 0, 0x40, 0xac, 4, 0, 0x42, 0x24]; // sw zero,(v0); addiu v0,v0,4
const GAP: i64 = 0x4000; // bytes between two functions of a part that its own calls lead to
const CALLS: usize = 1500; // targets looked at

/// The tables of the CD controller's registers that programs have.
pub fn registers() -> [[u8; 16]; 2] {
    [
        [0x1f80_1800_u32, 0x1f80_1801, 0x1f80_1802, 0x1f80_1803],
        [0x1f80_1800, 0x1f80_1803, 0x1f80_1020, 0x1f80_1801],
    ]
    .map(|words| {
        let mut bytes = [0; 16];
        for (to, w) in bytes.chunks_exact_mut(4).zip(words) {
            to.copy_from_slice(&w.to_le_bytes());
        }
        bytes
    })
}

pub fn find(data: &[u8], what: &[u8], from: usize) -> Option<usize> {
    let rest = data.get(from..)?;
    let first = *what.first()?;
    let mut at = 0;
    loop {
        at += rest.get(at..)?.iter().position(|&b| b == first)?;
        if rest[at..].starts_with(what) {
            return Some(from + at);
        }
        at += 1;
    }
}

fn words(data: &[u8]) -> Vec<u32> {
    data.chunks_exact(4).map(|c| word(c, 0)).collect()
}

/// Call targets, and offsets where a function may start.
fn functions(words: &[u32]) -> (Vec<u32>, Vec<usize>) {
    let mut targets: Vec<u32> = words
        .iter()
        .filter(|&&w| w >> 26 == 3)
        .map(|&w| (w & 0x3ff_ffff) << 2 | 0x8000_0000)
        .collect();
    targets.sort_unstable();
    targets.dedup();
    let starts = (2..words.len())
        .filter(|&i| {
            words[i] >> 15 == 0x27bd << 1 | 1 && (words[i - 2] == 0x03e0_0008 || words[i - 1] == 0)
        })
        .map(|i| 4 * i)
        .collect();
    (targets, starts)
}

/// Offsets of the tables of the CD controller's registers.
fn tables(data: &[u8]) -> Vec<usize> {
    let mut found = Vec::new();
    for table in registers() {
        let mut at = find(data, &table, 0);
        while let Some(here) = at {
            if here & 3 == 0 {
                found.push(here);
            }
            at = find(data, &table, here + 4);
        }
    }
    found
}

/// Does an instruction pair in here make this address, or load what is there?
fn refers(words: &[u32], address: i64) -> bool {
    let high = ((address + 0x8000) >> 16 & 0xffff) as u32;
    let low = (address & 0xffff) as u32;
    words.iter().enumerate().any(|(i, &w)| {
        w & 0xffff == low && matches!(w >> 26, 9 | 0x23 | 0x24 | 0x28) && {
            let lui = (0x3c00 | (w >> 21 & 31)) << 16 | high;
            words[i.saturating_sub(8)..i].contains(&lui)
        }
    })
}

/// Every call target minus every place where a function may start, the most frequent first;
/// those that are as frequent in the order in which they came up.
fn vote(targets: &[u32], starts: &[usize]) -> Vec<(i64, u32)> {
    let mut votes: HashMap<i64, (u32, usize)> = HashMap::new();
    for &t in targets.iter().step_by(targets.len() / CALLS + 1) {
        for &s in starts {
            let order = votes.len();
            votes.entry(i64::from(t) - s as i64).or_insert((0, order)).0 += 1;
        }
    }
    let mut votes: Vec<_> = votes.into_iter().collect();
    votes.sort_unstable_by_key(|&(_, (count, order))| (std::cmp::Reverse(count), order));
    votes.truncate(16);
    votes
        .into_iter()
        .map(|(to, (count, _))| (to, count))
        .collect()
}

/// Where these bytes go.
fn load_address(data: &[u8]) -> Option<u32> {
    let code = words(data);
    let (targets, starts) = functions(&code);
    if targets.is_empty() {
        return None;
    }
    let best = vote(&targets, &starts);
    let &(to, most) = best.first()?;
    let other = best.get(1).map_or(0, |b| b.1);
    // With few calls the code has to use the table of registers there too.
    if most < 3 * other
        || most < 12
            && (most < 6
                || !tables(data)
                    .iter()
                    .take(16)
                    .any(|&at| refers(&code, to + at as i64)))
    {
        return None;
    }
    (to & 3 == 0 && 0x8001_0000 <= to && to + data.len() as i64 <= 0x8020_0000).then_some(to as u32)
}

/// (first byte, end, load address of the first byte) of the program that the register table at
/// `table` belongs to, in a file with much else: as much of it as its own calls lead to.
pub fn part_of(data: &[u8], table: usize) -> Option<(usize, usize, u32)> {
    let table = table as i64;
    let near: Vec<usize> = tables(data)
        .into_iter()
        .filter(|&at| (0..GAP).contains(&(at as i64 - table)))
        .collect();
    let code = words(data);
    let (targets, starts) = functions(&code);
    if targets.is_empty() {
        return None;
    }
    for (to, n) in vote(&targets, &starts) {
        if n < 8 || to & 3 != 0 || !near.iter().any(|&at| refers(&code, to + at as i64)) {
            continue;
        }
        let called: Vec<i64> = starts
            .iter()
            .map(|&s| s as i64)
            .filter(|&s| u32::try_from(to + s).is_ok_and(|a| targets.binary_search(&a).is_ok()))
            .collect();
        // What lies far from the rest is there by chance.
        let mut first = *called.iter().min_by_key(|&&s| (s - table).abs())?;
        let mut last = first;
        for &s in called
            .iter()
            .rev()
            .filter(|&&s| s < first)
            .collect::<Vec<_>>()
        {
            if first - s > GAP {
                break;
            }
            first = s;
        }
        for &s in called.iter().filter(|&&s| s > last).collect::<Vec<_>>() {
            if s - last > GAP {
                break;
            }
            last = s;
        }
        let jr = find(data, &0x03e0_0008_u32.to_le_bytes(), last as usize).map_or(-1, |a| a as i64);
        let first = first.min(table) & !2047;
        let end = ((jr + 8).max(table + 128) + 2047) & !2047;
        let end = end.min(data.len() as i64);
        if 0x8001_0000 <= to + first && to + end <= 0x8020_0000 {
            return Some((first as usize, end as usize, (to + first) as u32));
        }
    }
    None
}

/// The start-up code: the loop that clears the variables, with its two addresses before it.
/// 0: none.
fn entry(data: &[u8], to: u32) -> u32 {
    let mut at = find(data, &CLEAR_BSS, 0);
    while let Some(here) = at {
        if here >= 16 && here & 3 == 0 {
            let w: Vec<u32> = (0..4).map(|i| word(data, here - 16 + 4 * i)).collect();
            if [w[0] >> 16, w[1] >> 16, w[2] >> 16, w[3] >> 16] == [0x3c02, 0x2442, 0x3c03, 0x2463]
            {
                let address = |i: usize| (w[i] << 16).wrapping_add(w[i + 1] as u16 as i16 as u32);
                let (start, end) = (address(0), address(2));
                if to < start && start <= end && end <= 0x8020_0000 {
                    return to + here as u32 - 16;
                }
            }
        }
        at = find(data, &CLEAR_BSS, here + 4);
    }
    0
}

/// Where the program `exe` (with its header) calls this one, if that is one function of it: not
/// all of them have it run its start-up code (`start`) first.
pub fn called(exe: &[u8], data: &[u8], to: u32, start: u32) -> Option<u32> {
    let at = i64::from(word(exe, 0x18));
    let size = word(exe, 0x1c) as usize;
    let text = part(exe, 2048, exe.len());
    let code = words(part(text, 0, size));
    let function = |code: &[u8], base: i64, a: u32| {
        let a = i64::from(a) - base;
        a >= 8 && a < code.len() as i64 - 4 && {
            let a = a as usize;
            word(code, a) >> 15 == 0x27bd << 1 | 1 && matches!(word(code, a - 8), 0x03e0_0008 | 0)
        }
    };
    let inside = i64::from(to)..i64::from(to) + data.len() as i64;
    let mut found = Vec::new();
    for (i, &w) in code.iter().enumerate() {
        if inside.contains(&(at + 4 * i as i64)) {
            continue; // this goes when the other one comes
        }
        let rs = w >> 21 & 31;
        let target = if w >> 26 == 3 {
            (w & 0x3ff_ffff) << 2 | 0x8000_0000
        } else if w & 0xfc1f_ffff == 0x0000_f809
            && i >= 2
            && code[i - 2] >> 16 == 0x3c00 | rs
            && (code[i - 1] >> 16 == (0x3400 | (rs * 33))
                || code[i - 1] >> 16 == (0x2400 | (rs * 33)))
        {
            let low = code[i - 1] & 0xffff;
            let low = if code[i - 1] >> 28 == 3 {
                low
            } else {
                low as u16 as i16 as u32
            };
            (code[i - 2] << 16).wrapping_add(low)
        } else {
            continue;
        };
        if target == start {
            return None;
        }
        if inside.contains(&i64::from(target))
            && function(data, to.into(), target)
            && !function(text, at, target)
            && !found.contains(&target)
        {
            found.push(target);
        }
    }
    (found.len() == 1).then(|| found[0])
}

/// (load address, entry or 0).
pub fn program(data: &[u8]) -> Option<(u32, u32)> {
    if !(LEAST..=MOST).contains(&data.len())
        || data.starts_with(b"PS-X EXE")
        || !registers().iter().any(|r| find(data, r, 0).is_some())
    {
        return None;
    }
    let to = load_address(data)?;
    Some((to, entry(data, to)))
}
