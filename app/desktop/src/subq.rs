//! The subchannel Q files beside an image (.lsd, .sbi) and the warning for a European disc with
//! Sony's protection (LibCrypt) that has none: as in `mmce_disc.py` of ps1-mmce.

use anyhow::{bail, ensure, Context, Result};
use std::fs;
use std::path::Path;

const MAX_SUBQ: usize = 256;
const ENDS: [&str; 2] = ["lsd", "sbi"];

pub struct Entry {
    pub lba: u32,
    pub q: [u8; 10],
    pub flags: u8,
}

/// The file itself goes into the image as a blob.
pub struct Subq {
    pub entries: Vec<Entry>,
    pub tag: [u8; 4],
    pub bytes: Vec<u8>,
}

/// `<stem>.lsd`, else `<stem>.sbi`; type-1 SBI entries only.
pub fn read(cue: &Path) -> Result<Option<Subq>> {
    for extension in ENDS {
        let path = cue.with_extension(extension);
        if !path.exists() {
            continue;
        }
        let name = path.file_name().unwrap_or_default().to_string_lossy();
        ensure!(path.metadata()?.len() <= 1 << 20, "{name}: too large");
        let bytes = fs::read(&path).with_context(|| format!("Could not read {name}"))?;
        let lsd = extension == "lsd";
        ensure!(lsd || bytes.starts_with(b"SBI\0"), "{name}: no SBI header");
        let entries = parse(&bytes, lsd).with_context(|| name.into_owned())?;
        return Ok(Some(Subq {
            entries,
            tag: if lsd { *b"LSD " } else { *b"SBI " },
            bytes,
        }));
    }
    Ok(None)
}

fn parse(b: &[u8], lsd: bool) -> Result<Vec<Entry>> {
    let mut at = if lsd { 0 } else { 4 };
    let mut out: Vec<Entry> = Vec::new();
    while at < b.len() {
        let time = b.get(at..at + 3);
        let frames = time.map_or(0, |e| {
            let value = |v: u8| u32::from(v >> 4) * 10 + u32::from(v & 15);
            (value(e[0]) * 60 + value(e[1])) * 75 + value(e[2])
        });
        ensure!(
            frames >= 150 && out.len() < MAX_SUBQ,
            "malformed entry at {at}"
        );
        at += 3;
        if !lsd {
            if b.get(at) != Some(&1) {
                bail!("unsupported entry type at {at}");
            }
            at += 1;
        }
        let q = b
            .get(at..at + 10)
            .and_then(|q| <[u8; 10]>::try_from(q).ok());
        at += if lsd { 12 } else { 10 };
        let Some(q) = q.filter(|_| at <= b.len()) else {
            bail!("truncated");
        };
        out.push(Entry {
            lba: frames - 150,
            q,
            flags: u8::from(lsd),
        });
    }
    out.sort_by_key(|e| e.lba);
    ensure!(
        out.windows(2).all(|p| p[0].lba != p[1].lba),
        "two entries for one sector"
    );
    Ok(out)
}

/// The .sbi or .lsd file beside a packed image goes beside the unpacked one, if that has none.
pub fn bring_along(packed: &Path, image: &Path) -> Result<()> {
    if ENDS.iter().any(|e| image.with_extension(e).exists()) {
        return Ok(());
    }
    let parent = packed.parent().context("Image needs a containing folder")?;
    let parent = if parent.as_os_str().is_empty() {
        Path::new(".")
    } else {
        parent
    };
    for entry in fs::read_dir(parent)? {
        let path = entry?.path();
        if path.file_stem() != packed.file_stem() {
            continue;
        }
        let Some(extension) = path.extension().and_then(|e| e.to_str()) else {
            continue;
        };
        let extension = extension.to_ascii_lowercase();
        if ENDS.contains(&extension.as_str()) {
            fs::copy(&path, image.with_extension(extension))?;
        }
    }
    Ok(())
}

/// Is Sony's protection of European discs in this code? It keeps its key in the CPU's debug
/// registers, which games do not use otherwise: `mtc0` to three of them close together.
fn checks_subchannel(code: &[u8]) -> bool {
    let found: Vec<(usize, u8)> = code
        .chunks_exact(4)
        .enumerate()
        .filter(|(_, w)| {
            w[0] == 0
                && matches!(w[1], 0x18 | 0x28 | 0x38 | 0x48 | 0x58)
                && (0x80..=0x9f).contains(&w[2])
                && w[3] == 0x40
        })
        .map(|(i, w)| (4 * i, w[1]))
        .collect();
    (0..found.len()).any(|k| {
        let end = found[k].0 + 2048;
        let mut registers: Vec<u8> = found[k..]
            .iter()
            .take_while(|f| f.0 < end)
            .map(|f| f.1)
            .collect();
        registers.sort_unstable();
        registers.dedup();
        registers.len() >= 3
    })
}

/// Looks at the data in the pieces of 1 MiB that the Python tool reads.
#[derive(Default)]
pub struct Protection {
    piece: Vec<u8>,
    pub found: bool,
}

impl Protection {
    pub fn data(&mut self, mut bytes: &[u8]) {
        while !self.found && !bytes.is_empty() {
            let n = bytes.len().min((1 << 20) - self.piece.len());
            self.piece.extend_from_slice(&bytes[..n]);
            bytes = &bytes[n..];
            if self.piece.len() == 1 << 20 {
                self.end_run();
            }
        }
    }

    /// The end of what is read in one go.
    pub fn end_run(&mut self) {
        self.found |= checks_subchannel(&self.piece);
        self.piece.clear();
    }
}
