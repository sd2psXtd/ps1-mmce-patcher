use crate::{asset, card, compatibility, devlink, disc, pictures, programs, source};
use anyhow::{bail, ensure, Context, Result};
use base64::{engine::general_purpose::STANDARD, Engine};
use serde_json::{json, Value};
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::sync::{mpsc, Arc, Mutex};
use std::time::Instant;

const COVERS: &str =
    "https://raw.githubusercontent.com/xlenore/psx-covers/main/covers/default/{serial}.jpg";

type Task = Box<dyn FnOnce(&App, &Job) -> Result<Value> + Send>;

struct Job {
    id: u64,
    view: Mutex<Value>,
    clock: Mutex<Option<Instant>>,
    stop: std::sync::atomic::AtomicBool,
}

impl Job {
    fn new(id: u64, kind: &str, title: &str, bytes: u64) -> Self {
        Self {
            id,
            view: Mutex::new(
                json!({"id":id, "kind":kind, "title":title, "state":"waiting",
                "text":"", "note":"", "error":"", "done":0, "bytes":bytes, "speed":0, "left":null, "result":null}),
            ),
            clock: Mutex::new(None),
            stop: false.into(),
        }
    }

    fn stopped(&self) -> bool {
        self.stop.load(std::sync::atomic::Ordering::Relaxed)
    }

    fn report(&self, label: &str, done: u64, whole: u64) -> Result<()> {
        ensure!(!self.stopped(), "Stopped");
        let mut view = self.view.lock().unwrap();
        view["text"] = json!(label);
        view["done"] = json!(done);
        if whole != 0 {
            view["bytes"] = json!(whole);
        }
        let elapsed = self
            .clock
            .lock()
            .unwrap()
            .map_or(0.0, |time| time.elapsed().as_secs_f64());
        if elapsed > 1.0 {
            let speed = (done as f64 / elapsed) as u64;
            view["speed"] = json!(speed);
            view["left"] = json!(whole.saturating_sub(done).checked_div(speed));
        }
        Ok(())
    }
}

pub struct App {
    settings_path: PathBuf,
    settings: Mutex<Value>,
    library: Mutex<card::Library>,
    reading: Mutex<(usize, usize)>,
    jobs: Mutex<Vec<Arc<Job>>>,
    queue: mpsc::Sender<(Arc<Job>, Task)>,
    id: std::sync::atomic::AtomicU64,
    writing: Mutex<()>,
    devlink_transfer: Mutex<()>,
}

impl App {
    pub fn new() -> Arc<Self> {
        let settings_path = std::env::var_os("MMCE_COMPANION_SETTINGS")
            .map(PathBuf::from)
            .unwrap_or_else(|| card::home().join(".mmce-companion.json"));
        let mut settings = json!({"card":"", "source":"", "covers":COVERS});
        if let Some(kept) = fs::read(&settings_path)
            .ok()
            .and_then(|b| serde_json::from_slice::<Value>(&b).ok())
        {
            for key in ["card", "source", "covers"] {
                if kept[key].is_string() {
                    settings[key] = kept[key].clone();
                }
            }
        }
        let (queue, waiting) = mpsc::channel::<(Arc<Job>, Task)>();
        let app = Arc::new(Self {
            settings_path,
            settings: Mutex::new(settings),
            library: Mutex::default(),
            reading: Mutex::default(),
            jobs: Mutex::default(),
            queue,
            id: 1.into(),
            writing: Mutex::new(()),
            devlink_transfer: Mutex::new(()),
        });
        let weak = Arc::downgrade(&app);
        std::thread::spawn(move || {
            for (job, task) in waiting {
                let Some(app) = weak.upgrade() else {
                    break;
                };
                {
                    let mut view = job.view.lock().unwrap();
                    if job.stopped() {
                        continue;
                    }
                    *job.clock.lock().unwrap() = Some(Instant::now());
                    view["state"] = json!("running");
                }
                let result = task(&app, &job);
                let mut view = job.view.lock().unwrap();
                view["state"] = match result {
                    Ok(value) => {
                        view["result"] = value;
                        view["done"] = view["bytes"].clone();
                        json!("done")
                    }
                    Err(_) if job.stopped() => json!("stopped"),
                    Err(error) => {
                        view["error"] = json!(format!("{error:#}"));
                        json!("failed")
                    }
                };
            }
        });
        app
    }

    fn remember(&self, key: &str, value: impl Into<Value>) {
        let mut settings = self.settings.lock().unwrap();
        let value = value.into();
        if settings[key] != value {
            settings[key] = value;
            let _ = card::replace(&self.settings_path, settings.to_string().as_bytes());
        }
    }

    fn enqueue(&self, kind: &str, title: &str, bytes: u64, task: Task) -> Result<u64> {
        let id = self.id.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        let job = Arc::new(Job::new(id, kind, title, bytes));
        self.jobs.lock().unwrap().push(Arc::clone(&job));
        self.queue
            .send((job, task))
            .map_err(|_| anyhow::anyhow!("Job queue ended"))?;
        Ok(id)
    }

    fn card(&self, path: &str) -> Result<Value> {
        let root = card::folder(path)?;
        self.remember("card", json!(root));
        let games = self.library.lock().unwrap().games(&root, |now, total| {
            *self.reading.lock().unwrap() = (now, total)
        });
        let mut folders = BTreeMap::<_, usize>::new();
        for game in &games {
            let first = string(game, "where")?.split('/').next().unwrap_or(".");
            if first != "." {
                *folders.entry(first).or_default() += game["discs"].as_array().map_or(0, Vec::len);
            }
        }
        let folder = folders
            .into_iter()
            .max_by_key(|(_, count)| *count)
            .map_or("PS1-Games", |(name, _)| name);
        let launcher = card::launcher(&root)?;
        let patcher = patcher();
        let console = console(&root, &games);
        let why = if patcher.is_null()
            || asset("loader-pc.bin").is_none()
            || asset("PV2PAYLD.BIN").is_none()
        {
            "This build does not include the patcher"
        } else if launcher["now"] != "same" {
            "Install the launcher from this companion first"
        } else if console.is_null() {
            "Start the launcher once on your console with this card"
        } else {
            ""
        };
        Ok(
            json!({"path":root, "games":games, "folder":folder, "launcher":launcher,
            "backgrounds":card::backgrounds(&root), "boot_cards":card::boot_cards(&root),
            "free":fs2::available_space(&root)?, "total":fs2::total_space(&root)?,
            "preparing":{"build":patcher["build"].as_u64().unwrap_or(0), "why":why, "console":console}}),
        )
    }

    fn pack(&self, args: &Value) -> Result<Value> {
        let root = card::folder(string(args, "card_path")?)?;
        let real_root = root.canonicalize()?; // on Windows in another form than `root`
        let mut base = root.clone();
        for part in args["folder"]
            .as_str()
            .unwrap_or("PS1-Games")
            .split(['/', '\\'])
        {
            if !part.is_empty() && part != "." {
                ensure!(part != "..", "Game folder must stay on the SD card");
                base.push(card::clean(part));
            }
        }
        let mut entries = Vec::new();
        let mut names = BTreeSet::new();
        let mut need = 0u64;
        for item in args["items"].as_array().context("Select disc images")? {
            let path = PathBuf::from(string(item, "path")?);
            let name = card::clean(card::stem(&path));
            let folder = if args["own_folder"].as_bool().unwrap_or(true) {
                base.join(card::clean(&card::game_name(&name)))
            } else {
                base.clone()
            };
            let output = folder.join(format!("{name}.mmcd"));
            ensure!(
                output.strip_prefix(&root)?.to_string_lossy().len() <= 239,
                "Game path is too long for the console"
            );
            for parent in output.ancestors().skip(1).take_while(|p| *p != root) {
                if parent.exists() {
                    ensure!(
                        parent.canonicalize()?.starts_with(&real_root),
                        "Game folder is outside the card"
                    );
                }
            }
            ensure!(
                !output.exists() && names.insert(output.to_string_lossy().to_lowercase()),
                "An image named {name} already exists at that destination"
            );
            let bytes = item["bytes"].as_u64().unwrap_or_default();
            entries.push((path, name, folder, output, bytes));
            need = need.saturating_add(bytes);
        }
        ensure!(
            need <= fs2::available_space(&root)?,
            "The SD card does not have enough free space"
        );
        let mut ids = Vec::new();
        for (path, name, folder, output, bytes) in entries {
            let title = name.clone();
            ids.push(self.enqueue(
                "image",
                &title,
                bytes,
                Box::new(move |app, job| {
                    let packed = source::pack(
                        &path,
                        &output,
                        |text, done, all| job.report(text, done, all),
                        &|| job.stopped(),
                    )?;
                    let serial = card::serial(&packed.id);
                    let (known, _) = compatibility::notes(&serial);
                    let mut notes: Vec<String> = packed.warning.into_iter().collect();
                    let has = |tag: &str| packed.tags.iter().any(|t| t == tag.as_bytes());
                    if compatibility::missing(&serial, has) {
                        notes.push(
                            "This image is missing executable metadata needed to start".into(),
                        );
                    } else if !known.is_empty() {
                        notes.push(known.into());
                    }
                    if card::disc_number(&name) != 0 {
                        let _writing = app.writing.lock().unwrap();
                        if let Err(error) = card::playlist(&folder, &card::game_name(&name)) {
                            notes.push(format!("Playlist could not be saved: {error:#}"));
                        }
                    }
                    job.view.lock().unwrap()["note"] = json!(notes.join(". "));
                    Ok(json!(output))
                }),
            )?);
        }
        Ok(json!({"jobs":ids}))
    }

    pub fn call(&self, name: &str, args: Value) -> Result<Value> {
        let path = || string(&args, "path");
        match name {
            "start" => Ok(
                json!({"version":String::from_utf8_lossy(asset("VERSION").unwrap_or_default()).trim(),
                "settings":self.settings.lock().unwrap().clone(), "places":card::places(), "home":card::home(),
                "cover":[176,112], "screen":[512,240], "consoles":card::consoles(), "devlinkMax":devlink::EXE_MAX}),
            ),
            "devlink_ports" => Ok(json!({"ports":devlink::ports()?})),
            "devlink_send" => {
                let _transfer = self
                    .devlink_transfer
                    .try_lock()
                    .map_err(|_| anyhow::anyhow!("A DevLink transfer is already in progress"))?;
                let encoded = string(&args, "image")?;
                ensure!(
                    encoded.len() <= devlink::EXE_MAX.div_ceil(3) * 4,
                    "PS-X EXE exceeds 2 MiB"
                );
                let data = STANDARD
                    .decode(encoded)
                    .context("Could not read the selected PS-X EXE")?;
                devlink::send(string(&args, "port")?, &data)?;
                Ok(json!({}))
            }
            "folders" => {
                let given = args["path"].as_str().unwrap_or_default();
                let home = card::home();
                let root = card::folder(if given.is_empty() {
                    home.to_str().context("Invalid home path")?
                } else {
                    given
                })?;
                let mut dirs: Vec<_> = fs::read_dir(&root)?
                    .flatten()
                    .filter_map(|e| {
                        let name = e.file_name().to_string_lossy().into_owned();
                        (e.path().is_dir() && !name.starts_with(['.', '$'])).then_some(name)
                    })
                    .collect();
                dirs.sort_by_key(|s| s.to_lowercase());
                Ok(
                    json!({"path":root, "up":root.parent().map_or("", |p| p.to_str().unwrap_or("")),
                    "folders":dirs, "places":card::places(), "separator":std::path::MAIN_SEPARATOR.to_string()}),
                )
            }
            "card" => self.card(path()?),
            "sources" => {
                let root = card::folder(path()?)?;
                self.remember("source", json!(root));
                let present =
                    if let Some(path) = args["card_path"].as_str().filter(|p| !p.is_empty()) {
                        card::walk(&card::folder(path)?, &["mmcd"])
                            .into_iter()
                            .map(|p| card::stem(&p).to_lowercase())
                            .collect::<BTreeSet<_>>()
                    } else {
                        BTreeSet::new()
                    };
                let mut found = source::find(&root);
                for entry in &mut found {
                    let path = Path::new(string(entry, "path")?);
                    let there = present.contains(&card::clean(card::stem(path)).to_lowercase());
                    entry["where"] = json!(path
                        .parent()
                        .and_then(|p| p.strip_prefix(&root).ok())
                        .filter(|p| !p.as_os_str().is_empty())
                        .map_or(Path::new("."), |p| p));
                    entry["there"] = json!(there);
                }
                Ok(json!({"path":root, "found":found}))
            }
            "pack" => self.pack(&args),
            "programs" => {
                let paths = strings(&args, "paths")?;
                let total = paths
                    .iter()
                    .filter_map(|p| fs::metadata(p).ok())
                    .map(|m| m.len())
                    .sum::<u64>();
                self.enqueue(
                    "programs",
                    &format!("Indexing {} disc images", paths.len()),
                    total,
                    Box::new(move |app, job| {
                        let mut done = 0;
                        let mut kept = Vec::new();
                        for name in paths {
                            let path = Path::new(&name);
                            let title = card::stem(path);
                            let _writing = app.writing.lock().unwrap();
                            let mut file = disc::open_image(path, true)?;
                            let h = disc::header(&mut file)?;
                            let scan = programs::Scan::read(&mut file, &h, |n| {
                                job.report(title, done + n, total)
                            })?;
                            let index = programs::index(&file, &h, &scan, &|| job.stopped())?;
                            job.report(title, done, total)?;
                            if !index.renew(&mut file)? {
                                kept.push(format!("{title}: kept: index made by the Python tool"));
                                job.view.lock().unwrap()["note"] = json!(kept.join(". "));
                            }
                            done += file.metadata()?.len();
                        }
                        Ok(Value::Null)
                    }),
                )?;
                Ok(json!({}))
            }
            "jobs" => {
                let jobs: Vec<_> = self
                    .jobs
                    .lock()
                    .unwrap()
                    .iter()
                    .map(|job| job.view.lock().unwrap().clone())
                    .collect();
                Ok(json!({"jobs":jobs, "reading":*self.reading.lock().unwrap()}))
            }
            "cancel" => {
                let id = args["id"].as_u64().context("Missing job number")?;
                if let Some(job) = self.jobs.lock().unwrap().iter().find(|job| job.id == id) {
                    let mut view = job.view.lock().unwrap();
                    job.stop.store(true, std::sync::atomic::Ordering::Relaxed);
                    if view["state"] == "waiting" {
                        view["state"] = json!("stopped");
                    }
                }
                Ok(json!({}))
            }
            "clear" => {
                self.jobs.lock().unwrap().retain(|job| {
                    matches!(
                        job.view.lock().unwrap()["state"].as_str(),
                        Some("running" | "waiting")
                    )
                });
                Ok(json!({}))
            }
            "title" => {
                let title = string(&args, "title")?
                    .split_whitespace()
                    .collect::<Vec<_>>()
                    .join(" ");
                ensure!(
                    (1..=120).contains(&title.len()),
                    "Use 1 to 120 bytes for the title"
                );
                self.write_blobs(path()?, &[(*b"NAME", title.as_bytes())])?;
                Ok(json!({}))
            }
            "cover" => {
                let cover = pictures::encode(
                    number(&args, "width")? as usize,
                    number(&args, "height")? as usize,
                    string(&args, "pixels")?,
                    false,
                )?;
                for path in strings(&args, "paths")? {
                    self.write_blobs(&path, &[(*b"XCOV", &cover)])?;
                }
                Ok(json!({}))
            }
            "background" | "background_remove" => {
                let root = card::folder(path()?)?;
                let label = string(&args, "name")?;
                let _writing = self.writing.lock().unwrap();
                if name == "background_remove" {
                    ensure!(!label.is_empty(), "Choose a background");
                    fs::remove_file(card::background_path(&root, label)?)?;
                    return Ok(json!({"backgrounds":card::backgrounds(&root)}));
                }
                let mut name = card::clean(label);
                if name.len() > 43 {
                    name.truncate(name.floor_char_boundary(43));
                    name = card::clean(&name);
                }
                let picture = pictures::encode(512, 240, string(&args, "pixels")?, true)?;
                card::replace(&card::background_path(&root, &name)?, &picture)?;
                Ok(json!({"name":name, "backgrounds":card::backgrounds(&root)}))
            }
            "playlist" => {
                let _writing = self.writing.lock().unwrap();
                let folder = card::folder(string(&args, "folder")?)?;
                let path = card::playlist(&folder, string(&args, "game")?)?
                    .context("This folder has only one disc of this game")?;
                Ok(json!({"path":path}))
            }
            "install" => {
                let _writing = self.writing.lock().unwrap();
                Ok(json!({"kept":card::install(&card::folder(path()?)?)?}))
            }
            "boot_cards" => {
                let _writing = self.writing.lock().unwrap();
                card::install_cards(&card::folder(path()?)?, &strings(&args, "consoles")?)
            }
            "covers" => {
                let address = string(&args, "address")?;
                let url = url::Url::parse(address)?;
                ensure!(
                    url.scheme() == "https" && address.contains("{serial}"),
                    "Use an HTTPS address containing {serial}",
                    serial = "{serial}"
                );
                self.remember("covers", json!(address));
                Ok(json!({}))
            }
            "describe" => {
                let mut descriptions = Vec::new();
                for path in strings(&args, "paths")? {
                    let mut file = disc::open_image(Path::new(&path), false)?;
                    let header = disc::header(&mut file)?;
                    let tracks: Vec<_> = header
                        .tracks
                        .iter()
                        .map(|t| json!({"type":t.kind, "lba":t.index}))
                        .collect();
                    let tags: Vec<_> = disc::directory(&mut file)?
                        .entries
                        .iter()
                        .map(disc::Entry::name)
                        .collect();
                    descriptions.push(
                        json!({"path":path,"leadout":header.count,"sectorSize":header.size,
                        "tracks":tracks,"subq":header.subq,"blobs":tags}),
                    );
                }
                Ok(json!({"discs":descriptions, "patcher":patcher()}))
            }
            "prepared" => {
                let blobs = args["blobs"]
                    .as_object()
                    .context("Missing patcher output")?;
                let tags = [*b"PV2F", *b"PV2P", *b"PV2I"];
                ensure!(
                    blobs
                        .keys()
                        .all(|tag| tags.iter().any(|allowed| tag.as_bytes() == allowed)),
                    "Unexpected patcher output"
                );
                let mut data = Vec::new();
                for tag in tags {
                    if let Some(value) = blobs.get(std::str::from_utf8(&tag)?) {
                        data.push((
                            tag,
                            STANDARD.decode(value.as_str().context("Invalid patcher output")?)?,
                        ));
                    }
                }
                let refs: Vec<_> = data
                    .iter()
                    .map(|(tag, bytes)| (*tag, bytes.as_slice()))
                    .collect();
                self.write_blobs(path()?, &refs)?;
                Ok(json!({}))
            }
            _ => bail!("Unknown operation"),
        }
    }

    fn write_blobs(&self, path: &str, blobs: &[([u8; 4], &[u8])]) -> Result<()> {
        let _writing = self.writing.lock().unwrap();
        let mut f = disc::open_image(Path::new(path), true)?;
        disc::set(&mut f, blobs)
    }

    pub fn download(&self, name: &str, args: Value) -> Result<(&'static str, Vec<u8>)> {
        let path = || string(&args, "path").map(Path::new);
        let bytes = "application/octet-stream";
        match name {
            "picture" | "blob" | "sectors" => {
                let mut f = disc::open_image(path()?, false)?;
                if name == "sectors" {
                    let h = disc::header(&mut f)?;
                    return Ok((
                        bytes,
                        disc::sectors(&mut f, &h, number(&args, "lba")?, number(&args, "count")?)?,
                    ));
                }
                let dir = disc::directory(&mut f)?;
                let tag = if name == "picture" {
                    b"XCOV"
                } else {
                    string(&args, "tag")?
                        .as_bytes()
                        .try_into()
                        .context("Invalid blob tag")?
                };
                let data = disc::get(&mut f, &dir, tag)?;
                if name == "picture" {
                    Ok(("image/png", pictures::png(&data)?))
                } else {
                    Ok((bytes, data))
                }
            }
            "background_picture" => {
                let root = card::folder(string(&args, "path")?)?;
                let path = card::background_path(&root, string(&args, "name")?)?;
                Ok(("image/png", pictures::png(&fs::read(path)?)?))
            }
            "patcher" => {
                let name = string(&args, "name")?;
                ensure!(
                    matches!(name, "loader-pc.bin" | "PV2PAYLD.BIN"),
                    "Unknown patcher component"
                );
                Ok((
                    bytes,
                    asset(name)
                        .context("This build does not include the patcher")?
                        .to_vec(),
                ))
            }
            "find_cover" => {
                let serial = string(&args, "serial")?;
                ensure!(
                    card::serial(serial) == serial && !serial.is_empty(),
                    "Invalid disc serial"
                );
                let address = self.settings.lock().unwrap()["covers"]
                    .as_str()
                    .unwrap_or(COVERS)
                    .replace("{serial}", serial);
                let url = url::Url::parse(&address)?;
                ensure!(url.scheme() == "https", "Use an HTTPS cover address");
                let agent: ureq::Agent = ureq::Agent::config_builder()
                    .timeout_global(Some(std::time::Duration::from_secs(20)))
                    .https_only(true)
                    .build()
                    .into();
                let mut response = agent
                    .get(address)
                    .header("User-Agent", "sd2psXtd Companion")
                    .call()
                    .with_context(|| format!("Could not find a cover for {serial}"))?;
                let mut data = Vec::new();
                response
                    .body_mut()
                    .as_reader()
                    .take((8 << 20) + 1)
                    .read_to_end(&mut data)?;
                ensure!(data.len() <= 8 << 20, "Cover is too large");
                if data.starts_with(b"\x89PNG") {
                    Ok(("image/png", data))
                } else if data.starts_with(b"\xff\xd8") {
                    Ok(("image/jpeg", data))
                } else {
                    bail!("The cover server returned an unsupported image")
                }
            }
            _ => bail!("Unknown download"),
        }
    }
}

fn string<'a>(args: &'a Value, key: &str) -> Result<&'a str> {
    args[key].as_str().with_context(|| format!("Missing {key}"))
}

fn strings(args: &Value, key: &str) -> Result<Vec<String>> {
    args[key]
        .as_array()
        .with_context(|| format!("Missing {key}"))?
        .iter()
        .map(|v| v.as_str().map(str::to_owned).context("Invalid list item"))
        .collect()
}

fn number(args: &Value, key: &str) -> Result<u32> {
    let v = args[key]
        .as_u64()
        .or_else(|| args[key].as_str().and_then(|s| s.parse().ok()))
        .with_context(|| format!("Missing {key}"))?;
    Ok(u32::try_from(v)?)
}

fn patcher() -> Value {
    asset("loader-pc.json")
        .and_then(|data| serde_json::from_slice(data).ok())
        .unwrap_or_default()
}

fn console(root: &Path, games: &[Value]) -> Value {
    let Ok(data) = fs::read(root.join("MMCE-LAUNCHER/CONSOLE.DAT")) else {
        return Value::Null;
    };
    if data.len() < 20 || &data[..4] != b"MCON" || disc::u32_at(&data, 4) != 1 {
        return Value::Null;
    }
    let flags = disc::u32_at(&data, 8);
    let usual = 13334u32 << 16 | 13427;
    let seen: Vec<_> = games
        .iter()
        .filter_map(|g| g["discs"].as_array())
        .flatten()
        .filter_map(|d| d["index"][1].as_u64())
        .collect();
    let other = match seen
        .iter()
        .map(|flags| flags & (3 << 16))
        .find(|&flags| flags != 0)
    {
        Some(65536) => 13453u32 << 16 | 13427,
        Some(131072) => 13334u32 << 16 | 13303,
        _ => usual,
    };
    json!({"european":flags & 1 != 0, "kernelKnown":u8::from(flags & 2 != 0),
        "soundMap":u8::from(flags & 4 != 0), "music":u8::from(!seen.iter().any(|flags| flags & 192 == 64)),
        "cardState":disc::u32_at(&data, 12), "counterFlag":disc::u32_at(&data, 16),
        "linesUsual":usual, "linesOther":other})
}
