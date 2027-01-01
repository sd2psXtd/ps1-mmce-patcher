use crate::subq;
use anyhow::{bail, ensure, Context, Result};
use serde_json::{json, Value};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::Path;

pub const DATA: u32 = 0x4000;
const DIR_A: u64 = 0x2000;
const DIR_B: u64 = 0x3000;
const BLOCK: usize = 0x1000;

pub fn u32_at(bytes: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(bytes[at..at + 4].try_into().unwrap())
}

pub fn put_u32(bytes: &mut [u8], at: usize, value: u32) {
    bytes[at..at + 4].copy_from_slice(&value.to_le_bytes());
}

#[derive(Clone, Debug)]
pub struct Track {
    pub kind: u8,
    pub control: u8,
    pub first: u32,
    pub index: u32,
}

pub struct Header {
    pub offset: u32,
    pub size: u32,
    pub count: u32,
    pub tracks: Vec<Track>,
    pub subq: Vec<Value>,
}

pub fn write_header(
    file: &mut File,
    size: u32,
    count: u32,
    tracks: &[Track],
    hash: &[u8],
    subq: &[subq::Entry],
) -> Result<()> {
    let mut bytes = [0; 0x2000];
    bytes[..8].copy_from_slice(b"MMCEDISC");
    bytes[8] = 1;
    put_u32(&mut bytes, 12, DATA);
    put_u32(&mut bytes, 16, size);
    put_u32(&mut bytes, 20, count);
    bytes[24] = 1;
    bytes[25] = tracks.len() as u8;
    bytes[26..28].copy_from_slice(&(subq.len() as u16).to_le_bytes());
    bytes[32..52].copy_from_slice(hash);
    for (i, track) in tracks.iter().enumerate() {
        let at = 0x200 + i * 16;
        bytes[at] = (i + 1) as u8;
        bytes[at + 1] = track.kind;
        bytes[at + 2] = track.control;
        put_u32(&mut bytes, at + 4, track.first);
        put_u32(&mut bytes, at + 8, track.index);
    }
    for (entry, row) in subq.iter().zip(bytes[0xa00..].chunks_exact_mut(16)) {
        put_u32(row, 0, entry.lba);
        row[4..14].copy_from_slice(&entry.q);
        row[14] = entry.flags;
    }
    let crc = crc32fast::hash(&bytes);
    put_u32(&mut bytes, 508, crc);
    file.seek(SeekFrom::Start(0))?;
    file.write_all(&bytes)?;
    write_directory(file, DIR_A, 1, &[])?;
    Ok(())
}

pub fn header(file: &mut File) -> Result<Header> {
    let mut bytes = [0; 0x2000];
    file.seek(SeekFrom::Start(0))?;
    file.read_exact(&mut bytes)
        .context("Incomplete MMCD header")?;
    ensure!(&bytes[..8] == b"MMCEDISC", "This is not an MMCD image");
    let crc = u32_at(&bytes, 508);
    put_u32(&mut bytes, 508, 0);
    ensure!(crc32fast::hash(&bytes) == crc, "MMCD header CRC mismatch");
    ensure!(
        bytes[8..12] == [1, 0, 0, 0],
        "Unsupported MMCD version or flags"
    );
    let offset = u32_at(&bytes, 12);
    let size = u32_at(&bytes, 16);
    let count = u32_at(&bytes, 20);
    let (first, last) = (bytes[24], bytes[25]);
    let q_count = u16::from_le_bytes([bytes[26], bytes[27]]) as usize;
    ensure!(
        matches!(size, 2048 | 2352)
            && offset >= DATA
            && offset.is_multiple_of(4096)
            && first > 0
            && first <= last
            && last <= 99
            && q_count <= 256,
        "Invalid MMCD header"
    );
    ensure!(
        u64::from(offset) + u64::from(size) * u64::from(count) <= file.metadata()?.len(),
        "The disc data is incomplete"
    );
    let mut tracks: Vec<Track> = Vec::new();
    for number in first..=last {
        let at = 0x200 + (number as usize - 1) * 16;
        let kind = bytes[at + 1];
        let first = u32_at(&bytes, at + 4);
        let index = u32_at(&bytes, at + 8);
        ensure!(
            bytes[at] == number
                && kind <= 2
                && first <= index
                && index < count
                && tracks.last().is_none_or(|t| t.index <= first),
            "Invalid track {number}"
        );
        tracks.push(Track {
            kind,
            control: bytes[at + 2],
            first,
            index,
        });
    }
    let mut subq = Vec::new();
    for entry in bytes[0xa00..].chunks_exact(16).take(q_count) {
        subq.push(json!({"lba": u32_at(entry, 0), "q": &entry[4..14]}));
    }
    Ok(Header {
        offset,
        size,
        count,
        tracks,
        subq,
    })
}

pub struct Entry {
    tag: [u8; 4],
    offset: u32,
    size: u32,
    crc: u32,
}

impl Entry {
    pub fn name(&self) -> String {
        String::from_utf8_lossy(&self.tag).into_owned()
    }
}

pub struct Directory {
    generation: u32,
    offset: u64,
    pub entries: Vec<Entry>,
}

pub fn directory(file: &mut File) -> Result<Directory> {
    let mut best = None::<Directory>;
    for offset in [DIR_A, DIR_B] {
        let mut bytes = [0; BLOCK];
        file.seek(SeekFrom::Start(offset))?;
        file.read_exact(&mut bytes)?;
        let generation = u32_at(&bytes, 0);
        let count = u32_at(&bytes, 4) as usize;
        let crc = u32_at(&bytes, 8);
        put_u32(&mut bytes, 8, 0);
        if count > 255
            || crc32fast::hash(&bytes[..16 + count * 16]) != crc
            || best
                .as_ref()
                .is_some_and(|old| old.generation >= generation)
        {
            continue;
        }
        let entries = bytes[16..16 + count * 16]
            .chunks_exact(16)
            .map(|row| Entry {
                tag: row[..4].try_into().unwrap(),
                offset: u32_at(row, 4),
                size: u32_at(row, 8),
                crc: u32_at(row, 12),
            })
            .collect();
        best = Some(Directory {
            generation,
            offset,
            entries,
        });
    }
    let directory = best.context("No valid MMCD blob directory")?;
    let length = file.metadata()?.len();
    ensure!(
        directory
            .entries
            .iter()
            .all(|e| u64::from(e.offset) + u64::from(e.size) <= length),
        "The end of the image is missing"
    );
    Ok(directory)
}

fn write_directory(file: &mut File, offset: u64, generation: u32, entries: &[Entry]) -> Result<()> {
    let mut bytes = [0; BLOCK];
    put_u32(&mut bytes, 0, generation);
    put_u32(&mut bytes, 4, entries.len() as u32);
    for (entry, row) in entries.iter().zip(bytes[16..].chunks_exact_mut(16)) {
        row[..4].copy_from_slice(&entry.tag);
        put_u32(row, 4, entry.offset);
        put_u32(row, 8, entry.size);
        put_u32(row, 12, entry.crc);
    }
    let crc = crc32fast::hash(&bytes[..16 + entries.len() * 16]);
    put_u32(&mut bytes, 8, crc);
    file.seek(SeekFrom::Start(offset))?;
    file.write_all(&bytes)?;
    Ok(())
}

/// The blob, empty if there is none.
pub fn get(file: &mut File, dir: &Directory, tag: &[u8; 4]) -> Result<Vec<u8>> {
    Ok(find(file, dir, tag)?.unwrap_or_default())
}

pub fn find(file: &mut File, dir: &Directory, tag: &[u8; 4]) -> Result<Option<Vec<u8>>> {
    let Some(entry) = dir.entries.iter().find(|e| &e.tag == tag) else {
        return Ok(None);
    };
    ensure!(entry.size <= 64 * 1024 * 1024, "MMCD blob is too large");
    let mut bytes = vec![0; entry.size as usize];
    file.seek(SeekFrom::Start(entry.offset.into()))?;
    file.read_exact(&mut bytes)?;
    ensure!(
        crc32fast::hash(&bytes) == entry.crc,
        "Damaged MMCD blob {}",
        entry.name()
    );
    Ok(Some(bytes))
}

pub fn set(file: &mut File, blobs: &[([u8; 4], &[u8])]) -> Result<()> {
    let mut dir = directory(file)?;
    for (tag, data) in blobs {
        dir.entries.retain(|entry| entry.tag != *tag);
        ensure!(dir.entries.len() < 255, "MMCD blob directory is full");
        let end = file.seek(SeekFrom::End(0))?;
        let offset = end.div_ceil(BLOCK as u64) * BLOCK as u64;
        let size = u32::try_from(data.len())?;
        let stored_offset = u32::try_from(offset)?;
        ensure!(
            stored_offset.checked_add(size).is_some(),
            "MMCD exceeds the file format limit"
        );
        if data.is_empty() {
            file.set_len(offset)?;
        }
        file.seek(SeekFrom::Start(offset))?;
        file.write_all(data)?;
        dir.entries.push(Entry {
            tag: *tag,
            offset: stored_offset,
            size,
            crc: crc32fast::hash(data),
        });
    }
    file.sync_data()?;
    let target = if dir.offset == DIR_A { DIR_B } else { DIR_A };
    write_directory(
        file,
        target,
        dir.generation
            .checked_add(1)
            .context("MMCD generation exhausted")?,
        &dir.entries,
    )?;
    file.sync_data()?;
    Ok(())
}

pub fn user_offset(size: u32, kind: u8) -> usize {
    match (size, kind) {
        (2048, _) => 0,
        (_, 2) => 24,
        _ => 16,
    }
}

pub fn sectors(file: &mut File, h: &Header, first: u32, count: u32) -> Result<Vec<u8>> {
    ensure!(
        count <= 128 && first <= h.count && count <= h.count - first,
        "Invalid sector range"
    );
    let mut raw = vec![0; (h.size * count) as usize];
    file.seek(SeekFrom::Start(
        u64::from(h.offset) + u64::from(h.size) * u64::from(first),
    ))?;
    file.read_exact(&mut raw)?;
    if h.size == 2048 {
        return Ok(raw);
    }
    let mut result = vec![0; (2048 * count) as usize];
    for (i, (out, sector)) in result
        .chunks_exact_mut(2048)
        .zip(raw.chunks_exact(h.size as usize))
        .enumerate()
    {
        let kind = h
            .tracks
            .iter()
            .rev()
            .find(|t| t.index <= first + i as u32)
            .unwrap_or(&h.tracks[0])
            .kind;
        if kind != 0 {
            let start = user_offset(h.size, kind);
            out.copy_from_slice(&sector[start..start + 2048]);
        }
    }
    Ok(result)
}

pub fn open_image(path: &Path, write: bool) -> Result<File> {
    if !path
        .extension()
        .is_some_and(|ext| ext.eq_ignore_ascii_case("mmcd"))
    {
        bail!("Choose an MMCD image");
    }
    let mut file = File::options().read(true).write(write).open(path)?;
    header(&mut file)?;
    Ok(file)
}
