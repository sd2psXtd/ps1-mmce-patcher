use std::{
    env, fs,
    path::{Path, PathBuf},
};

fn embed(entries: &mut Vec<String>, name: &str, path: &Path) {
    println!("cargo:rerun-if-changed={}", path.display());
    if let Ok(path) = path.canonicalize() {
        entries.push(format!("{name:?} => Some(include_bytes!({path:?})),"));
    }
}

fn page(entries: &mut Vec<String>, root: &Path, directory: &Path) {
    println!("cargo:rerun-if-changed={}", directory.display());
    for entry in fs::read_dir(directory).unwrap() {
        let path = entry.unwrap().path();
        if path.is_dir() {
            page(entries, root, &path);
        } else {
            let name = path
                .strip_prefix(root)
                .unwrap()
                .to_string_lossy()
                .replace('\\', "/");
            embed(entries, &name, &path);
        }
    }
}

fn main() {
    if env::var_os("CARGO_FEATURE_DESKTOP").is_some() {
        tauri_build::build();
    }
    let mut entries = Vec::new();
    let frontend = Path::new("../companion/page");
    page(&mut entries, frontend, frontend);
    for (name, path) in [
        ("loader-pc.bin", "../../launcher/build/loader-pc.bin"),
        ("loader-pc.json", "../../launcher/build/loader-pc.json"),
        ("PV2PAYLD.BIN", "../../launcher/build/PV2PAYLD.BIN"),
        ("VERSION", "../../VERSION"),
        ("freepsxboot-LICENSE.txt", "../freepsxboot-LICENSE.txt"),
    ] {
        embed(&mut entries, name, Path::new(path));
    }
    println!("cargo:rerun-if-env-changed=MMCE_LAUNCHER");
    let launcher = env::var_os("MMCE_LAUNCHER")
        .map(PathBuf::from)
        .unwrap_or_else(|| "../../build/menu/mmce-launcher.exe".into());
    embed(&mut entries, "mmce-launcher.exe", &launcher);
    println!("cargo:rerun-if-env-changed=MMCE_BOOT_CARDS");
    let boot = env::var_os("MMCE_BOOT_CARDS")
        .map(PathBuf::from)
        .unwrap_or_else(|| {
            "../../../ps1-mmce-boot/build/images/sd2psx-sd/MemoryCards/PS1/BOOT".into()
        });
    println!("cargo:rerun-if-changed={}", boot.display());
    if let Ok(files) = fs::read_dir(boot) {
        for entry in files.flatten() {
            let name = entry.file_name().to_string_lossy().into_owned();
            if name == "BootCard.ini" || name.ends_with(".mcd") {
                embed(&mut entries, &name, &entry.path());
            }
        }
    }
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    fs::write(
        out.join("resources.rs"),
        format!(
            "pub fn asset(name: &str) -> Option<&'static [u8]> {{ match name {{ {} _ => None }} }}",
            entries.join("\n")
        ),
    )
    .unwrap();
}
