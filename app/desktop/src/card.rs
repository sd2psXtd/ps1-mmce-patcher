use crate::{asset, compatibility, disc, source};
use anyhow::{bail, ensure, Context, Result};
use regex::Regex;
use serde_json::{json, Value};
use std::collections::{BTreeMap, HashMap, HashSet};
use std::fs::{self, File, Metadata};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::LazyLock;
use tempfile::NamedTempFile;
use unicode_normalization::UnicodeNormalization;

const BOOT: &str = "MemoryCards/PS1/BOOT";
const BACKGROUNDS: &str = "MMCE-LAUNCHER/BACKGROUNDS";

pub fn replace(path: &Path, data: &[u8]) -> Result<()> {
    let dir = path.parent().context("File needs a containing folder")?;
    fs::create_dir_all(dir)?;
    let mut temp = NamedTempFile::new_in(dir)?;
    temp.write_all(data)?;
    temp.as_file().sync_all()?;
    temp.persist(path)?;
    Ok(())
}

/// Publishes a finished file under a new name. FAT on macOS cannot do exclusive
/// renames or hard links, so serialize the check and rename for all companion instances.
pub fn publish(temp: NamedTempFile, path: &Path) -> Result<()> {
    match temp.persist_noclobber(path) {
        Ok(_) => Ok(()),
        #[cfg(unix)]
        Err(error)
            if error.error.kind() == std::io::ErrorKind::Unsupported
                || matches!(error.error.raw_os_error(), Some(code) if code == libc::ENOTSUP || code == libc::EOPNOTSUPP) =>
        {
            let folder = File::open(path.parent().context("File needs a containing folder")?)?;
            folder.lock()?;
            match path.symlink_metadata() {
                Ok(_) => bail!("{} already exists", path.display()),
                Err(error) if error.kind() == std::io::ErrorKind::NotFound => {}
                Err(error) => return Err(error.into()),
            }
            error.file.persist(path)?;
            Ok(())
        }
        Err(error) => Err(error.into()),
    }
}

pub fn stem(path: &Path) -> &str {
    path.file_stem().and_then(|s| s.to_str()).unwrap_or("Game")
}

pub fn title(stem: &str) -> &str {
    stem.find(" (")
        .into_iter()
        .chain(stem.find(" ["))
        .filter(|n| *n > 0)
        .min()
        .map_or(stem, |n| &stem[..n])
}

pub fn region(stem: &str) -> &'static str {
    let suffix = stem[title(stem).len()..].to_ascii_lowercase();
    for (starts, region) in [
        ("usa", "USA"),
        ("japan", "Japan"),
        ("europe", "Europe"),
        ("france", "Europe"),
        ("germany", "Europe"),
        ("spain", "Europe"),
        ("italy", "Europe"),
        ("austral", "Europe"),
        ("uk", "Europe"),
    ] {
        if suffix.contains(&format!(" ({starts}")) || suffix.contains(&format!(" [{starts}")) {
            return region;
        }
    }
    ""
}

static DISC: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?i) ?\((?:disc|disk|cd) (\d+)[^)]*\)").unwrap());

pub fn disc_number(stem: &str) -> u32 {
    DISC.captures(stem)
        .and_then(|caps| caps[1].parse().ok())
        .filter(|n| (1..=16).contains(n))
        .unwrap_or(0)
}

pub fn game_name(stem: &str) -> String {
    if disc_number(stem) == 0 {
        stem.to_owned()
    } else {
        DISC.replace(stem, "").trim().to_owned()
    }
}

pub fn clean(name: &str) -> String {
    let clean: String = name
        .nfc()
        .map(|c| {
            if c.is_control() || "\\/:*?\"<>|".contains(c) {
                '-'
            } else {
                c
            }
        })
        .collect();
    let clean = clean.trim_matches([' ', '.']);
    if clean.is_empty() {
        return "Game".into();
    }
    let base = clean
        .split('.')
        .next()
        .unwrap_or_default()
        .to_ascii_uppercase();
    let reserved = matches!(base.as_str(), "CON" | "PRN" | "AUX" | "NUL")
        || (base.len() == 4
            && (base.starts_with("COM") || base.starts_with("LPT"))
            && base.as_bytes()[3].is_ascii_digit());
    if reserved {
        format!("_{clean}")
    } else {
        clean.to_owned()
    }
}

pub fn serial(id: &str) -> String {
    static SERIAL: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"^([A-Z]{4})[_-]?(\d{3})\.?(\d{2})$").unwrap());
    SERIAL
        .captures(&id.to_ascii_uppercase())
        .map_or_else(String::new, |c| format!("{}-{}{}", &c[1], &c[2], &c[3]))
}

pub fn walk(root: &Path, extensions: &[&str]) -> Vec<PathBuf> {
    walkdir::WalkDir::new(root)
        .into_iter()
        .filter_entry(|e| {
            let name = e.file_name().to_string_lossy().to_ascii_lowercase();
            e.depth() == 0
                || (!name.starts_with('.')
                    && !matches!(
                        name.as_str(),
                        "mmce-launcher"
                            | "memorycards"
                            | "system volume information"
                            | "$recycle.bin"
                            | "lost.dir"
                    ))
        })
        .filter_map(Result::ok)
        .filter(|e| e.file_type().is_file() && extensions.contains(&source::ext(e.path()).as_str()))
        .map(|e| e.into_path())
        .collect()
}

pub fn folder(path: &str) -> Result<PathBuf> {
    ensure!(!path.is_empty(), "Choose a folder first");
    let path = dunce::canonicalize(path).with_context(|| format!("Cannot open {path}"))?;
    ensure!(path.is_dir(), "Choose a folder");
    Ok(path)
}

pub fn home() -> PathBuf {
    std::env::var_os(if cfg!(windows) { "USERPROFILE" } else { "HOME" })
        .map_or_else(|| PathBuf::from("."), PathBuf::from)
}

pub fn places() -> Vec<Value> {
    let mut roots = vec![home()];
    #[cfg(windows)]
    roots.extend(('C'..='Z').map(|letter| PathBuf::from(format!("{letter}:\\"))));
    #[cfg(not(windows))]
    for mount in [
        PathBuf::from("/Volumes"),
        PathBuf::from("/media"),
        PathBuf::from("/run/media").join(std::env::var("USER").unwrap_or_default()),
        PathBuf::from("/media").join(std::env::var("USER").unwrap_or_default()),
    ] {
        roots.extend(
            fs::read_dir(mount)
                .into_iter()
                .flatten()
                .flatten()
                .map(|entry| entry.path()),
        );
    }
    roots.sort();
    roots.dedup();
    roots.into_iter().filter(|path| path.is_dir()).map(|p| {
        let name = if p == home() { "Home".into() } else {
            p.file_name().unwrap_or_else(|| p.as_os_str()).to_string_lossy()
        };
        json!({"path":p, "name":name, "likely":p.join("MemoryCards/PS1").is_dir() || p.join("MMCE-LAUNCHER").is_dir()})
    }).collect()
}

fn info(path: &Path, bytes: u64) -> Value {
    let name = stem(path);
    let mut result = json!({"path":path, "file":path.file_name().unwrap_or_default().to_string_lossy(),
        "title":title(name), "region":region(name), "disc":disc_number(name), "game":game_name(name),
        "folder":path.parent(), "bytes":bytes, "id":"", "name":"", "cover":false,
        "programs":false, "audio":0, "index":null, "error":""});
    let read = || -> Result<_> {
        let mut file = File::open(path)?;
        let h = disc::header(&mut file)?;
        let dir = disc::directory(&mut file)?;
        let id = String::from_utf8_lossy(&disc::get(&mut file, &dir, b"GMID")?).into_owned();
        let name = String::from_utf8_lossy(&disc::get(&mut file, &dir, b"NAME")?).into_owned();
        let index = disc::get(&mut file, &dir, b"PV2I")?;
        let index = if index.len() >= 12 && &index[..4] == b"PVAI" {
            json!([disc::u32_at(&index, 4), disc::u32_at(&index, 8)])
        } else {
            Value::Null
        };
        Ok((h, dir, id, name, index))
    };
    match read() {
        Ok((h, dir, id, name, index)) => {
            result["audio"] = json!(h.tracks.iter().filter(|t| t.kind == 0).count());
            let serial = serial(&id);
            result["id"] = json!(id);
            result["name"] = json!(name);
            result["index"] = index;
            let has = |tag: &str| dir.entries.iter().any(|entry| entry.name() == tag);
            result["programs"] = json!(has("PEXE") && !compatibility::outdated(&serial, has));
            result["missing_programs"] = json!(compatibility::missing(&serial, has));
            result["cover"] = json!(dir.entries.iter().any(|e| e.name() == "XCOV"));
        }
        Err(error) => result["error"] = json!(format!("{error:#}")),
    }
    result
}

#[derive(Default)]
pub struct Library {
    cache: HashMap<PathBuf, (Metadata, Value)>,
}

impl Library {
    pub fn games(&mut self, root: &Path, mut progress: impl FnMut(usize, usize)) -> Vec<Value> {
        let paths = walk(root, &["mmcd"]);
        let found: HashSet<_> = paths.iter().collect();
        self.cache
            .retain(|p, _| !p.starts_with(root) || found.contains(p));
        let mut groups = BTreeMap::<_, Vec<Value>>::new();
        for (i, path) in paths.iter().enumerate() {
            progress(i, paths.len());
            let Ok(meta) = path.metadata() else {
                continue;
            };
            let disc = if let Some((old, found)) = self.cache.get(path).filter(|(old, found)| {
                meta.len() == old.len()
                    && meta
                        .modified()
                        .ok()
                        .zip(old.modified().ok())
                        .is_some_and(|(a, b)| a == b)
                    && found["error"] == ""
            }) {
                let _ = old;
                found.clone()
            } else {
                let found = info(path, meta.len());
                self.cache.insert(path.clone(), (meta, found.clone()));
                found
            };
            let group = if disc["disc"] == 0 {
                path.to_string_lossy().to_lowercase()
            } else {
                game_name(stem(path)).to_lowercase()
            };
            groups
                .entry((path.parent().unwrap().to_path_buf(), group))
                .or_default()
                .push(disc);
        }
        progress(0, 0);
        let mut games = Vec::new();
        for ((folder, _), mut discs) in groups {
            discs.sort_by_key(|d| d["disc"].as_u64().unwrap_or_default());
            let first = &discs[0];
            let title = first["title"].as_str().unwrap_or("Game");
            let id = first["id"].as_str().unwrap_or_default();
            let serial = serial(id);
            let (mut known, runs) = compatibility::notes(&serial);
            let missing = discs.iter().any(|d| d["missing_programs"] == true);
            if missing {
                known = if discs.iter().any(|d| d["programs"] == false) {
                    "Does not start before it is brought up to date"
                } else {
                    "Does not start: make the image with the Python app, mmce-companion.pyz"
                };
            }
            let playlist = folder.join(format!("{}.m3u", first["game"].as_str().unwrap_or(title)));
            let where_ = folder
                .strip_prefix(root)
                .unwrap_or(&folder)
                .to_string_lossy()
                .replace('\\', "/");
            let error = discs
                .iter()
                .find_map(|d| d["error"].as_str().filter(|e| !e.is_empty()))
                .unwrap_or_default();
            let build: Vec<_> = discs
                .iter()
                .map(|d| d["index"][0].as_u64().unwrap_or_default())
                .collect();
            games.push(json!({"title":title, "region":first["region"], "id":id, "serial":serial,
                "cover":first["cover"], "discs":discs, "several":discs.len() > 1, "playlist":playlist.is_file(),
                "where":if where_.is_empty() { "." } else { &where_ },
                "old":discs.iter().any(|d| d["programs"] == false && d["error"] == ""),
                "bytes":discs.iter().filter_map(|d| d["bytes"].as_u64()).sum::<u64>(),
                "builds":build, "error":error, "runs":runs && !missing, "known":known}));
        }
        games.sort_by_key(|g| g["title"].as_str().unwrap_or_default().to_lowercase());
        games
    }
}

pub fn playlist(folder: &Path, game: &str) -> Result<Option<PathBuf>> {
    ensure!(game == clean(game), "Invalid playlist name");
    let mut names = BTreeMap::new();
    for entry in fs::read_dir(folder)?.flatten() {
        let path = entry.path();
        let name = stem(&path);
        let n = disc_number(name);
        if source::ext(&path) == "mmcd" && n > 0 && game_name(name).eq_ignore_ascii_case(game) {
            names.insert(n, entry.file_name().to_string_lossy().into_owned());
        }
    }
    if names.len() < 2 {
        return Ok(None);
    }
    let path = folder.join(format!("{game}.m3u"));
    let text = names
        .into_values()
        .map(|name| format!("{name}\n"))
        .collect::<String>();
    replace(&path, text.as_bytes())?;
    Ok(Some(path))
}

fn launcher_version(bytes: &[u8]) -> &str {
    let text = bytes
        .get(0x60..0x800)
        .unwrap_or_default()
        .split(|b| *b == 0)
        .next()
        .unwrap_or_default();
    std::str::from_utf8(text)
        .ok()
        .filter(|s| s.starts_with(|c: char| c.is_ascii_digit()))
        .unwrap_or_default()
}

fn version_key(version: &str) -> (Vec<u32>, bool, u32) {
    let (main, suffix) = version.split_once('-').unwrap_or((version, ""));
    (
        main.split('.').filter_map(|n| n.parse().ok()).collect(),
        suffix.is_empty(),
        suffix
            .rsplit('.')
            .next()
            .and_then(|n| n.parse().ok())
            .unwrap_or(0),
    )
}

pub fn launcher(root: &Path) -> Result<Value> {
    let ours = asset("mmce-launcher.exe").unwrap_or_default();
    let data = match fs::read(root.join("BOOT.EXE")) {
        Ok(data) => Some(data),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => None,
        Err(e) => return Err(e.into()),
    };
    let version = launcher_version(data.as_deref().unwrap_or_default());
    let ours_version = launcher_version(ours);
    let now = match data.as_deref() {
        None => "none",
        Some(bytes) if bytes.get(0x4c..0x59) != Some(b"MMCE LAUNCHER") => "other",
        Some(bytes) if ours.is_empty() || bytes == ours => "same",
        _ => match version_key(version).cmp(&version_key(ours_version)) {
            std::cmp::Ordering::Less => "older",
            std::cmp::Ordering::Equal => "build",
            std::cmp::Ordering::Greater => "newer",
        },
    };
    Ok(json!({"here":!ours.is_empty(), "now":now, "version":version, "ours":ours_version}))
}

pub fn install(root: &Path) -> Result<String> {
    let program = asset("mmce-launcher.exe").context("This build has no launcher")?;
    let path = root.join("BOOT.EXE");
    let mut kept = String::new();
    if launcher(root)?["now"] == "other" {
        kept = backup(&path)?;
    }
    replace(&path, program)?;
    Ok(kept)
}

fn backup(path: &Path) -> Result<String> {
    let data = fs::read(path)?;
    let ext = source::ext(path).to_uppercase();
    for index in 1..100 {
        let number = if index == 1 {
            String::new()
        } else {
            index.to_string()
        };
        let name = format!("{}-OLD{number}.{ext}", stem(path));
        let target = path.with_file_name(&name);
        if !target.exists() {
            let mut temp = NamedTempFile::new_in(path.parent().unwrap())?;
            temp.write_all(&data)?;
            temp.as_file().sync_all()?;
            publish(temp, &target)?;
            return Ok(name);
        }
    }
    bail!("No free backup name for {}", path.display())
}

fn names(ini: &str) -> BTreeMap<u32, String> {
    let mut channels = BTreeMap::new();
    let mut in_names = false;
    for line in ini.lines().map(str::trim) {
        if line.starts_with('[') {
            in_names = line.eq_ignore_ascii_case("[ChannelName]");
        }
        if in_names {
            if let Some((key, name)) = line.split_once('=') {
                if let Ok(number) = key.trim().parse() {
                    channels.insert(number, name.trim().to_owned());
                }
            }
        }
    }
    channels
}

fn set_ini(ini: &str, section: &str, key: &str, value: &str) -> String {
    let mut lines: Vec<String> = ini.lines().map(str::to_owned).collect();
    let head = format!("[{section}]");
    let start = if let Some(start) = lines
        .iter()
        .position(|line| line.trim().eq_ignore_ascii_case(&head))
    {
        start + 1
    } else {
        lines.push(head);
        lines.len()
    };
    let end = (start..lines.len())
        .find(|&i| lines[i].trim().starts_with('['))
        .unwrap_or(lines.len());
    let row = format!("{key}={value}");
    if let Some(i) = (start..end).find(|&i| {
        lines[i]
            .split_once('=')
            .is_some_and(|(name, _)| name.trim().eq_ignore_ascii_case(key))
    }) {
        lines[i] = row;
    } else {
        lines.insert(end, row);
    }
    lines.join("\n") + "\n"
}

fn boot_assets() -> BTreeMap<u32, String> {
    names(&String::from_utf8_lossy(
        asset("BootCard.ini").unwrap_or_default(),
    ))
}

pub fn consoles() -> Vec<String> {
    boot_assets().into_values().collect()
}

fn channels(folder: &Path) -> BTreeMap<u32, PathBuf> {
    fs::read_dir(folder)
        .into_iter()
        .flatten()
        .flatten()
        .filter_map(|entry| {
            let path = entry.path();
            let name = stem(&path).to_ascii_lowercase();
            if source::ext(&path) != "mcd" {
                return None;
            }
            let channel = if name == "bootcard" {
                1
            } else {
                name.strip_prefix("bootcard-")?.parse().ok()?
            };
            Some((channel, path))
        })
        .collect()
}

pub fn boot_cards(root: &Path) -> Vec<Value> {
    let folder = root.join(BOOT);
    let labels = names(&fs::read_to_string(folder.join("BootCard.ini")).unwrap_or_default());
    channels(&folder)
        .into_keys()
        .filter_map(|channel| {
            labels
                .get(&channel)
                .map(|name| json!({"channel":channel, "name":name}))
        })
        .collect()
}

pub fn install_cards(root: &Path, requested: &[String]) -> Result<Value> {
    let packaged = boot_assets();
    ensure!(!requested.is_empty(), "Select a console");
    let mut assets = Vec::new();
    for name in requested {
        let n = packaged
            .iter()
            .find(|(_, value)| *value == name)
            .context("No boot card for this console")?
            .0;
        assets.push((
            name,
            asset(&format!("BootCard-{n}.mcd")).context("Missing packaged boot card")?,
        ));
    }
    let folder = root.join(BOOT);
    let ini_path = folder.join("BootCard.ini");
    let mut ini = match fs::read_to_string(&ini_path) {
        Ok(ini) => ini,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => String::new(),
        Err(e) => return Err(e.into()),
    };
    let mut existing = channels(&folder);
    let mut labels = names(&ini);
    let mut planned = Vec::new();
    let mut used = BTreeMap::new();
    for (name, data) in assets {
        if used.contains_key(name) {
            continue;
        }
        let channel = existing
            .keys()
            .find(|number| labels.get(number) == Some(name))
            .copied()
            .or_else(|| (1..=255).find(|number| !existing.contains_key(number)))
            .context("No free boot card channels")?;
        let path = existing
            .entry(channel)
            .or_insert_with(|| folder.join(format!("BootCard-{channel}.mcd")));
        labels.insert(channel, name.clone());
        planned.push((path.clone(), data));
        ini = set_ini(&ini, "ChannelName", &channel.to_string(), name);
        used.insert(name, channel);
    }
    let limit = ini
        .lines()
        .find_map(|line| {
            let (key, value) = line.split_once('=')?;
            if key.trim().eq_ignore_ascii_case("MaxChannels") {
                value.trim().parse::<u32>().ok()
            } else {
                None
            }
        })
        .unwrap_or(8);
    let limit = limit.max(*existing.keys().last().unwrap_or(&1));
    for (path, data) in planned {
        if path.exists() {
            if fs::read(&path)? == data {
                continue;
            }
            backup(&path)?;
        }
        replace(&path, data)?;
    }
    replace(
        &ini_path,
        set_ini(&ini, "Settings", "MaxChannels", &limit.to_string()).as_bytes(),
    )?;
    let launcher = asset("mmce-launcher.exe").is_some() && launcher(root)?["now"] == "none";
    if launcher {
        install(root)?;
    }
    Ok(json!({"channels":used, "launcher":launcher}))
}

fn background_files(root: &Path) -> impl Iterator<Item = (String, PathBuf)> {
    fs::read_dir(root.join(BACKGROUNDS))
        .into_iter()
        .flatten()
        .flatten()
        .filter_map(|entry| {
            let path = entry.path();
            (source::ext(&path) == "mcv" && !stem(&path).starts_with('.'))
                .then(|| (stem(&path).nfc().collect(), path))
        })
}

pub fn backgrounds(root: &Path) -> Vec<String> {
    let mut names: Vec<_> = background_files(root).map(|(name, _)| name).collect();
    names.sort_by_key(|s| s.to_lowercase());
    names
}

pub fn background_path(root: &Path, name: &str) -> Result<PathBuf> {
    ensure!(name == clean(name), "Invalid background name");
    Ok(background_files(root)
        .find_map(|(label, path)| (label == name).then_some(path))
        .unwrap_or_else(|| root.join(BACKGROUNDS).join(format!("{name}.mcv"))))
}
