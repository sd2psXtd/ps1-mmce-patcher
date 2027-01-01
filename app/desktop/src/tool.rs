//! Not for users: the program index of images from the command line, to compare it with the
//! Python tool's.
//!
//!   --blobs IMAGE...     prints the four blobs that a new image would have, writes nothing
//!   --programs IMAGE...  brings the index of the images up to date
//!   --pack SOURCE OUT    imports one disc, as the window does

use crate::{disc, programs, source};
use anyhow::{ensure, Result};
use sha1::{Digest, Sha1};

/// True: the command line was one of these.
pub fn run() -> Result<bool> {
    let mut args = std::env::args_os().skip(1);
    let write = match args.next().as_deref().and_then(|a| a.to_str()) {
        Some("--blobs") => false,
        Some("--programs") => true,
        Some("--pack") => {
            let paths: Vec<std::path::PathBuf> = args.map(Into::into).collect();
            ensure!(paths.len() == 2, "--pack SOURCE OUT");
            let packed = source::pack(&paths[0], &paths[1], |_, _, _| Ok(()), &|| false)?;
            if let Some(warning) = packed.warning {
                println!("warning: {warning}");
            }
            return Ok(true);
        }
        _ => return Ok(false),
    };
    for path in args {
        let path = std::path::PathBuf::from(path);
        let start = std::time::Instant::now();
        let mut file = disc::open_image(&path, write)?;
        let h = disc::header(&mut file)?;
        let scan = programs::Scan::read(&mut file, &h, |_| Ok(()))?;
        let index = programs::index(&file, &h, &scan, &|| false)?;
        if write {
            let done = index.renew(&mut file)?;
            println!("{}", if done { "up to date" } else { "kept" });
        } else {
            for (tag, data) in index.new_blobs() {
                let hash: String = Sha1::digest(data)
                    .iter()
                    .map(|b| format!("{b:02x}"))
                    .collect();
                println!("{} {} {hash}", String::from_utf8_lossy(&tag), data.len());
            }
        }
        println!("seconds {:.2}", start.elapsed().as_secs_f64());
    }
    Ok(true)
}
