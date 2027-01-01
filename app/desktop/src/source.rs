use crate::{card, compatibility, disc, programs, subq};
use anyhow::{bail, ensure, Context, Result};
use regex::Regex;
use serde_json::{json, Value};
use sha1::{Digest, Sha1};
use std::borrow::Cow;
use std::collections::BTreeSet;
use std::fs::{self, File};
use std::io::{BufReader, Read, Seek, SeekFrom, Write};
use std::path::{Component, Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::LazyLock;
use tempfile::{NamedTempFile, TempDir};

struct CueTrack {
    kind: u8,
    size: u32,
    control: u8,
    index: Option<u32>,
    first: Option<u32>,
    gap: u32,
}

struct CueFile {
    name: String,
    tracks: Vec<CueTrack>,
}

pub struct Image {
    cue: Vec<u8>,
    files: Vec<(PathBuf, u64)>,
    tracks: Vec<disc::Track>,
    runs: Vec<(Option<usize>, u32, u32)>,
    size: u32,
    count: u32,
}

fn frames(time: &str) -> Result<u32> {
    let parts: Vec<u32> = time.split(':').map(str::parse).collect::<Result<_, _>>()?;
    let [m, s, f] = parts[..] else {
        bail!("Invalid CUE time {time}")
    };
    ensure!(m < 1000 && s < 60 && f < 75, "Invalid CUE time {time}");
    Ok((m * 60 + s) * 75 + f)
}

/// The text of a CUE sheet: UTF-8 (with or without a mark at its start) or what Windows had
/// before, as `cue_string()` of `mmce_disc.py` reads it.
fn cue_string(data: &[u8]) -> Cow<'_, str> {
    let unmarked = data.strip_prefix(&[0xef, 0xbb, 0xbf]).unwrap_or(data);
    if let Ok(text) = std::str::from_utf8(unmarked) {
        return text.into();
    }
    // Code page 1252 has no character for these; Latin-1 then.
    if data
        .iter()
        .any(|b| matches!(b, 0x81 | 0x8d | 0x8f | 0x90 | 0x9d))
    {
        return data
            .iter()
            .map(|&b| char::from(b))
            .collect::<String>()
            .into();
    }
    encoding_rs::WINDOWS_1252
        .decode_without_bom_handling(data)
        .0
}

fn parse(cue: &[u8]) -> Result<Vec<CueFile>> {
    static FILE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r#"(?i)^(?:"([^"]+)"|(\S+))\s+BINARY$"#).unwrap());
    let text = cue_string(cue);
    let mut files: Vec<CueFile> = Vec::new();
    let mut number = 0;
    // the line ends that Python's splitlines() knows
    let ends = |c| {
        matches!(
            c,
            '\n' | '\r' | '\u{b}' | '\u{c}' | '\u{1c}'
                ..='\u{1e}' | '\u{85}' | '\u{2028}' | '\u{2029}'
        )
    };
    for line in text
        .split(ends)
        .map(str::trim)
        .filter(|line| !line.is_empty())
    {
        let (key, rest) = line.split_once(char::is_whitespace).unwrap_or((line, ""));
        let rest = rest.trim();
        let track = || anyhow::anyhow!("CUE directive before TRACK: {line}");
        match key.to_ascii_uppercase().as_str() {
            "REM" | "CATALOG" | "TITLE" | "PERFORMER" | "SONGWRITER" | "ISRC" | "CDTEXTFILE" => {}
            "FILE" => {
                let found = FILE
                    .captures(rest)
                    .with_context(|| format!("Unsupported CUE FILE: {rest}"))?;
                let name = found
                    .get(1)
                    .or_else(|| found.get(2))
                    .unwrap()
                    .as_str()
                    .replace('\\', "/");
                ensure!(
                    !name.contains(':')
                        && Path::new(&name)
                            .components()
                            .all(|c| matches!(c, Component::Normal(_) | Component::CurDir)),
                    "CUE file outside its folder"
                );
                files.push(CueFile {
                    name,
                    tracks: Vec::new(),
                });
            }
            "TRACK" => {
                let parts: Vec<_> = rest.split_whitespace().collect();
                number += 1;
                ensure!(
                    parts.len() == 2 && parts[0].parse::<usize>()? == number && number <= 99,
                    "Tracks out of order"
                );
                let (kind, size) = match parts[1].to_ascii_uppercase().as_str() {
                    "AUDIO" => (0, 2352),
                    "MODE1/2048" => (1, 2048),
                    "MODE1/2352" => (1, 2352),
                    "MODE2/2352" => (2, 2352),
                    _ => bail!("Unsupported track mode {}", parts[1]),
                };
                files
                    .last_mut()
                    .context("TRACK without FILE")?
                    .tracks
                    .push(CueTrack {
                        kind,
                        size,
                        control: if kind == 0 { 0 } else { 4 },
                        index: None,
                        first: None,
                        gap: 0,
                    });
            }
            "INDEX" | "PREGAP" | "FLAGS" => {
                let t = files
                    .last_mut()
                    .and_then(|f| f.tracks.last_mut())
                    .ok_or_else(track)?;
                match key.to_ascii_uppercase().as_str() {
                    "INDEX" => {
                        let parts: Vec<_> = rest.split_whitespace().collect();
                        ensure!(parts.len() == 2, "Invalid CUE INDEX");
                        match parts[0].parse::<u32>()? {
                            0 => t.first = Some(frames(parts[1])?),
                            1 => t.index = Some(frames(parts[1])?),
                            _ => {}
                        }
                    }
                    "PREGAP" => {
                        ensure!(t.index.is_none(), "PREGAP follows INDEX 01");
                        t.gap = frames(rest)?;
                    }
                    _ => {
                        for flag in rest.split_whitespace() {
                            t.control |= match flag.to_ascii_uppercase().as_str() {
                                "PRE" => 1,
                                "DCP" => 2,
                                "4CH" => 8,
                                _ => 0,
                            };
                        }
                    }
                }
            }
            _ => bail!("Unsupported CUE directive {key}"),
        }
    }
    ensure!(number > 0, "CUE has no tracks");
    Ok(files)
}

pub fn ext(path: &Path) -> String {
    path.extension()
        .unwrap_or_default()
        .to_string_lossy()
        .to_ascii_lowercase()
}

fn sheet(path: &Path) -> Result<Vec<u8>> {
    let mut file = File::open(path)?;
    let len = file.metadata()?.len();
    let mut head = [0; 16];
    file.read_exact(&mut head)?;
    let mode = if len % 2352 == 0
        && head[..12] == [0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0]
    {
        match head[15] {
            1 => "MODE1/2352",
            2 => "MODE2/2352",
            _ => bail!("Unsupported raw sector mode"),
        }
    } else {
        ensure!(
            len % 2048 == 0 && len > 17 * 2048,
            "Unrecognized disc image"
        );
        file.seek(SeekFrom::Start(16 * 2048))?;
        file.read_exact(&mut head)?;
        ensure!(&head[1..6] == b"CD001", "Unrecognized disc image");
        "MODE1/2048"
    };
    Ok(format!(
        "FILE \"{}\" BINARY\r\n  TRACK 01 {mode}\r\n    INDEX 01 00:00:00\r\n",
        path.file_name().unwrap_or_default().to_string_lossy()
    )
    .into_bytes())
}

fn cue_bytes(path: &Path) -> Result<Vec<u8>> {
    ensure!(
        path.metadata()?.len() <= 1024 * 1024,
        "CUE sheet is too large"
    );
    Ok(fs::read(path)?)
}

fn referenced(path: &Path, name: &str) -> PathBuf {
    name.split('/').fold(path.to_path_buf(), |directory, name| {
        let exact = directory.join(name);
        if exact.exists() {
            return exact;
        }
        fs::read_dir(directory)
            .into_iter()
            .flatten()
            .flatten()
            .find(|entry| {
                entry
                    .file_name()
                    .to_string_lossy()
                    .eq_ignore_ascii_case(name)
            })
            .map_or(exact, |entry| entry.path())
    })
}

pub fn image(path: &Path) -> Result<Image> {
    let cue = if ext(path) == "cue" {
        cue_bytes(path)?
    } else {
        sheet(path)?
    };
    let list = parse(&cue)?;
    let size = list[0].tracks.first().context("FILE without tracks")?.size;
    let parent = path.parent().context("Image needs a containing folder")?;
    let mut files = Vec::new();
    let mut tracks: Vec<disc::Track> = Vec::new();
    let mut runs = Vec::new();
    let mut count = 0u32;
    for (i, input) in list.into_iter().enumerate() {
        ensure!(
            !input.tracks.is_empty(),
            "FILE without tracks: {}",
            input.name
        );
        let source = referenced(parent, &input.name);
        let meta = source
            .metadata()
            .with_context(|| format!("Missing {}", input.name))?;
        let bytes = meta.len();
        ensure!(
            meta.is_file() && bytes > 0 && bytes % u64::from(size) == 0,
            "{} does not contain whole sectors",
            input.name
        );
        let sectors = u32::try_from(bytes / u64::from(size))?;
        files.push((source, bytes));
        let mut at = 0;
        for t in input.tracks {
            ensure!(
                t.size == size,
                "Mixed sector sizes are unsupported in MMCD v1"
            );
            let index = t.index.context("Track is missing INDEX 01")?;
            let first = t.first.unwrap_or(index);
            ensure!(
                index >= at && index < sectors && first <= index,
                "Invalid track indices"
            );
            if index > at {
                runs.push((Some(i), at, index - at));
            }
            if t.gap > 0 {
                runs.push((None, 0, t.gap));
            }
            count = count.checked_add(index - at).context("Disc too large")?;
            let start = count.checked_sub(index - first).context("Invalid pregap")?;
            count = count.checked_add(t.gap).context("Disc too large")?;
            ensure!(
                tracks.last().is_none_or(|p| p.index <= start),
                "Tracks overlap"
            );
            tracks.push(disc::Track {
                kind: t.kind,
                control: t.control,
                first: start,
                index: count,
            });
            at = index;
        }
        runs.push((Some(i), at, sectors - at));
        count = count.checked_add(sectors - at).context("Disc too large")?;
    }
    ensure!(
        size != 2048 || tracks.len() == 1,
        "2048-byte images require one track"
    );
    ensure!(
        u64::from(count) * u64::from(size) + u64::from(disc::DATA) < u64::from(u32::MAX),
        "Disc too large for MMCD v1"
    );
    Ok(Image {
        cue,
        files,
        tracks,
        runs,
        size,
        count,
    })
}

fn game_id(mut sector: impl FnMut(u32) -> Result<Vec<u8>>) -> Option<String> {
    static BOOT: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?i)BOOT\s*=\s*cdrom:\\?([^;\s]+)").unwrap());
    let pvd = sector(16).ok()?;
    if pvd.get(1..6)? != b"CD001" {
        return None;
    }
    let root = pvd.get(156..190)?;
    let first = disc::u32_at(root, 2);
    for j in 0..disc::u32_at(root, 10).div_ceil(2048).min(128) {
        let data = sector(first.checked_add(j)?).ok()?;
        let mut at = 0;
        while at < data.len() && data[at] >= 34 {
            let end = at + data[at] as usize;
            let row = data.get(at..end)?;
            let name = row.get(33..33 + row[32] as usize)?;
            if name
                .split(|b| *b == b';')
                .next()?
                .eq_ignore_ascii_case(b"SYSTEM.CNF")
            {
                let content = sector(disc::u32_at(row, 2)).ok()?;
                let text = String::from_utf8_lossy(&content);
                let name = BOOT.captures(&text)?.get(1)?.as_str();
                return Some(name.rsplit(['\\', '/']).next()?.to_ascii_uppercase());
            }
            at = end;
        }
    }
    None
}

fn raw_id(input: &Image) -> Option<String> {
    let t = input.tracks.first()?;
    if t.kind == 0 {
        return None;
    }
    let mut file = File::open(&input.files[0].0).ok()?;
    game_id(|lba| {
        let mut bytes = vec![0; 2048];
        let offset = disc::user_offset(input.size, t.kind) as u64;
        file.seek(SeekFrom::Start(
            u64::from(input.size) * u64::from(lba) + offset,
        ))?;
        file.read_exact(&mut bytes)?;
        Ok(bytes)
    })
}

pub fn find(root: &Path) -> Vec<Value> {
    let paths = card::walk(root, &["cue", "iso", "bin", "img", "zip", "chd"]);
    let mut used = BTreeSet::new();
    let mut found = Vec::new();
    for path in paths.iter().filter(|p| ext(p) == "cue") {
        if let Ok(files) = cue_bytes(path).and_then(|bytes| parse(&bytes)) {
            for file in files {
                used.insert(referenced(path.parent().unwrap(), &file.name));
            }
        }
        found.push(describe_source(path));
    }
    for path in paths
        .iter()
        .filter(|p| ext(p) != "cue" && !used.contains(*p))
    {
        let entry = describe_source(path);
        if !matches!(ext(path).as_str(), "bin" | "img") || entry["error"] == "" {
            found.push(entry);
        }
    }
    found.sort_by_key(|v| {
        (
            v["title"].as_str().unwrap_or_default().to_lowercase(),
            v["disc"].as_u64().unwrap_or_default(),
            v["file"].as_str().unwrap_or_default().to_lowercase(),
        )
    });
    found
}

fn describe_source(path: &Path) -> Value {
    let kind = ext(path);
    let packed = match kind.as_str() {
        "chd" => Some(
            chdman()
                .context("Install chdman to import CHD images")
                .and_then(|_| Ok(path.metadata()?.len())),
        ),
        "zip" => Some(zip_bytes(path)),
        _ => None,
    };
    let details = if let Some(size) = packed {
        size.map(|bytes| (bytes, String::new(), 0))
    } else {
        image(path).map(|i| {
            (
                u64::from(i.size) * u64::from(i.count),
                raw_id(&i).unwrap_or_default(),
                i.tracks.iter().filter(|t| t.kind == 0).count(),
            )
        })
    };
    let (bytes, id, audio, mut error) = match details {
        Ok((bytes, id, audio)) => (bytes, id, audio, String::new()),
        Err(error) => (0, String::new(), 0, format!("{error:#}")),
    };
    if error.is_empty() && id.is_empty() && !matches!(kind.as_str(), "chd" | "zip") {
        error = "Not a PlayStation disc".into();
    }
    let stem = card::stem(path);
    let serial = card::serial(&id);
    let (known, runs) = compatibility::notes(&serial);
    json!({"file":path.file_name().unwrap_or_default().to_string_lossy(), "path":path, "kind":kind,
        "title":card::title(stem), "id":id, "region":card::region(stem), "bytes":bytes, "audio":audio,
        "serial":serial, "error":error, "known":known, "runs":runs, "there":false,
        "disc":card::disc_number(stem), "game":card::game_name(stem)})
}

fn chdman() -> Option<PathBuf> {
    let name = if cfg!(windows) {
        "chdman.exe"
    } else {
        "chdman"
    };
    let mut paths: Vec<_> = std::env::var_os("PATH")
        .iter()
        .flat_map(std::env::split_paths)
        .collect();
    if let Some(parent) = std::env::current_exe()
        .ok()
        .and_then(|exe| exe.parent().map(Path::to_path_buf))
    {
        paths.push(parent);
    }
    #[cfg(target_os = "macos")]
    paths.extend([
        PathBuf::from("/opt/homebrew/bin"),
        PathBuf::from("/usr/local/bin"),
    ]);
    paths
        .into_iter()
        .map(|dir| dir.join(name))
        .find(|path| path.is_file())
}

fn zip_bytes(path: &Path) -> Result<u64> {
    let zip = zip::ZipArchive::new(BufReader::new(File::open(path)?))?;
    let total = zip.decompressed_size().context("Unknown archive size")? as u64;
    ensure!(
        total <= 2 << 30 && zip.len() <= 4096,
        "Archive is too large"
    );
    let mut cues = 0;
    let mut images = 0;
    let mut names = BTreeSet::new();
    for stored in zip
        .file_names()
        .filter(|name| !name.ends_with('/') && !name.starts_with("__MACOSX/"))
    {
        let name = stored
            .rsplit(['/', '\\'])
            .next()
            .unwrap_or_default()
            .to_lowercase();
        let kind = ext(Path::new(&name));
        if kind == "cue" {
            cues += 1;
        }
        if matches!(kind.as_str(), "cue" | "iso" | "bin" | "img") {
            images += 1;
        }
        ensure!(names.insert(name), "Archive contains duplicate file names");
    }
    ensure!(cues <= 1, "Archive contains more than one CUE sheet");
    ensure!(images > 0, "Archive does not contain a disc image");
    Ok(total)
}

fn extract_zip(path: &Path, temp: &Path, mut check: impl FnMut() -> Result<()>) -> Result<PathBuf> {
    let mut zip = zip::ZipArchive::new(BufReader::new(File::open(path)?))?;
    ensure!(
        zip.decompressed_size().is_some_and(|size| size <= 2 << 30) && zip.len() <= 4096,
        "Archive is too large"
    );
    let mut buffer = vec![0; 1024 * 1024];
    let mut names = BTreeSet::new();
    let mut expanded = 0u64;
    for i in 0..zip.len() {
        let mut member = zip.by_index(i)?;
        if member.is_dir() || member.name().starts_with("__MACOSX/") {
            continue;
        }
        let name = member
            .name()
            .rsplit(['/', '\\'])
            .next()
            .unwrap_or_default()
            .to_owned();
        ensure!(
            names.insert(name.to_lowercase())
                && !name.is_empty()
                && name != "."
                && name != ".."
                && !name.contains(':'),
            "Invalid or duplicate archive member"
        );
        let mut out = File::options()
            .create_new(true)
            .write(true)
            .open(temp.join(name))?;
        loop {
            check()?;
            let n = member.read(&mut buffer)?;
            if n == 0 {
                break;
            }
            expanded += n as u64;
            ensure!(expanded <= 2 << 30, "Archive is too large");
            out.write_all(&buffer[..n])?;
        }
    }
    let found = find(temp);
    let mut good = found.iter().filter(|v| {
        v["error"] == ""
            && v["path"].as_str().is_some_and(|p| {
                matches!(ext(Path::new(p)).as_str(), "cue" | "iso" | "bin" | "img")
            })
    });
    let entry = good
        .next()
        .context("No supported disc image in the ZIP archive")?;
    ensure!(
        good.next().is_none(),
        "Archive contains more than one disc image"
    );
    Ok(PathBuf::from(entry["path"].as_str().unwrap()))
}

fn extract_chd(path: &Path, temp: &Path, mut check: impl FnMut() -> Result<()>) -> Result<PathBuf> {
    let cue = temp.join("disc.cue");
    let log = tempfile::tempfile()?;
    let mut command = Command::new(chdman().context("Install chdman to import CHD images")?);
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        command.creation_flags(0x08000000);
    }
    let mut child = command
        .args(["extractcd", "-i"])
        .arg(path)
        .arg("-o")
        .arg(&cue)
        .arg("-ob")
        .arg(cue.with_extension("bin"))
        .stdout(Stdio::null())
        .stderr(log.try_clone()?)
        .spawn()?;
    loop {
        if let Err(error) = check() {
            let _ = child.kill();
            let _ = child.wait();
            return Err(error);
        }
        if let Some(status) = child.try_wait()? {
            if !status.success() {
                let mut log = log;
                log.rewind()?;
                let mut message = String::new();
                log.take(16384).read_to_string(&mut message)?;
                bail!(
                    "chdman: {}",
                    message.lines().last().unwrap_or("extraction failed")
                );
            }
            return Ok(cue);
        }
        std::thread::sleep(std::time::Duration::from_millis(100));
    }
}

/// What an import tells.
pub struct Packed {
    pub id: String,
    /// The blobs of the image.
    pub tags: Vec<[u8; 4]>,
    pub warning: Option<String>,
}

pub fn pack(
    path: &Path,
    output: &Path,
    mut report: impl FnMut(&str, u64, u64) -> Result<()>,
    cancel: &dyn Fn() -> bool,
) -> Result<Packed> {
    ensure!(
        matches!(
            ext(path).as_str(),
            "cue" | "iso" | "bin" | "img" | "chd" | "zip"
        ),
        "Unsupported disc image format"
    );
    let scratch;
    let unpacked;
    let input = match ext(path).as_str() {
        "zip" | "chd" => {
            scratch = TempDir::new()?;
            unpacked = if ext(path) == "zip" {
                extract_zip(path, scratch.path(), || report("Extracting ZIP", 0, 0))?
            } else {
                extract_chd(path, scratch.path(), || report("Extracting CHD", 0, 0))?
            };
            subq::bring_along(path, &unpacked)?;
            unpacked.as_path()
        }
        _ => path,
    };
    let i = image(input)?;
    let subchannel = subq::read(input)?;
    let bytes = u64::from(i.size) * u64::from(i.count);
    let folder = output.parent().context("Output needs a folder")?;
    fs::create_dir_all(folder)?;
    ensure!(
        fs2::available_space(folder)? >= bytes + 65536,
        "The SD card does not have enough free space"
    );
    let mut tmp = NamedTempFile::new_in(folder)?;
    let file = tmp.as_file_mut();
    let mut sources = i
        .files
        .iter()
        .map(|(p, _)| File::open(p))
        .collect::<Result<Vec<_>, _>>()?;
    let mut hashes = vec![Sha1::new(); sources.len()];
    let sector_size = i.size as usize;
    let chunk_size = (1024 * 1024 / sector_size) * sector_size;
    let mut data = vec![0; chunk_size];
    let layout = disc::Header {
        offset: disc::DATA,
        size: i.size,
        count: i.count,
        tracks: i.tracks,
        subq: Vec::new(),
    };
    let mut scan = programs::Scan::default();
    let mut protection = subq::Protection::default();
    let mut done = 0;
    file.set_len(u64::from(disc::DATA))?;
    file.seek(SeekFrom::Start(u64::from(disc::DATA)))?;
    for (source, first, count) in i.runs {
        if let Some(n) = source {
            sources[n].seek(SeekFrom::Start(u64::from(first) * u64::from(i.size)))?;
        }
        let mut left = u64::from(count) * u64::from(i.size);
        while left > 0 {
            report("Writing disc image", done, bytes)?;
            let count = left.min(data.len() as u64) as usize;
            let block = &mut data[..count];
            if let Some(n) = source {
                sources[n].read_exact(block)?;
                hashes[n].update(&*block);
                if subchannel.is_none() {
                    protection.data(block);
                }
            } else {
                block.fill(0);
            }
            scan.sectors(&layout, (done / u64::from(i.size)) as u32, block);
            file.write_all(block)?;
            left -= count as u64;
            done += count as u64;
        }
        protection.end_run();
    }
    let mut total = Sha1::new();
    let mut srcf = Vec::new();
    for ((name, len), hash) in i.files.iter().zip(hashes) {
        let name = name.file_name().unwrap_or_default().to_string_lossy();
        let hash = hash.finalize();
        total.update(hash);
        srcf.extend_from_slice(&u16::try_from(name.len())?.to_le_bytes());
        srcf.extend_from_slice(name.as_bytes());
        srcf.extend_from_slice(&len.to_le_bytes());
        srcf.extend_from_slice(&hash);
    }
    let entries = subchannel.as_ref().map_or(&[][..], |s| &s.entries);
    disc::write_header(
        file,
        i.size,
        i.count,
        &layout.tracks,
        &total.finalize(),
        entries,
    )?;
    let header = disc::header(file)?;
    let id =
        game_id(|lba| disc::sectors(file, &header, lba, 1)).context("Not a PlayStation disc")?;
    report("Looking for programs", bytes, bytes)?;
    let index = programs::index(file, &header, &scan, cancel)?;
    let mut blobs = vec![
        (*b"CUE ", i.cue.as_slice()),
        (*b"SRCF", srcf.as_slice()),
        (*b"NAME", card::stem(path).as_bytes()),
        (*b"GMID", id.as_bytes()),
    ];
    if let Some(s) = &subchannel {
        blobs.push((s.tag, &s.bytes));
    }
    blobs.extend(index.new_blobs());
    report("Finishing", bytes, bytes)?;
    disc::set(file, &blobs)?;
    let tags = blobs.iter().map(|b| b.0).collect();
    card::publish(tmp, output).with_context(|| format!("Could not create {}", output.display()))?;
    let european = ["SCES", "SLES", "SCED", "SLED"]
        .iter()
        .any(|code| id.starts_with(code));
    let warning = (protection.found && european).then(|| {
        let sbi = input.with_extension("sbi");
        format!(
            "This game checks the copy protection of European discs (LibCrypt). There is no {} \
             beside its image: without that file it may stop or fail later on.",
            sbi.file_name().unwrap_or_default().to_string_lossy()
        )
    });
    Ok(Packed { id, tags, warning })
}
