#![cfg_attr(
    all(windows, feature = "desktop", not(debug_assertions)),
    windows_subsystem = "windows"
)]

mod app;
mod card;
mod compatibility;
mod console;
mod cpu;
mod devlink;
mod disc;
mod pictures;
mod programs;
mod rawprog;
mod server;
mod source;
mod subq;
mod tool;
mod unpack;

include!(concat!(env!("OUT_DIR"), "/resources.rs"));

#[cfg(feature = "desktop")]
fn main() -> anyhow::Result<()> {
    use tauri::{WebviewUrl, WebviewWindowBuilder};
    if tool::run()? {
        return Ok(());
    }
    let address = url::Url::parse(&server::start()?)?;
    let origin = address.origin();
    tauri::Builder::default()
        .setup(move |app| {
            let window = WebviewWindowBuilder::new(app, "main", WebviewUrl::External(address))
                .title("sd2psXtd Companion")
                .inner_size(1150.0, 770.0)
                .min_inner_size(700.0, 560.0)
                .disable_drag_drop_handler()
                .on_navigation(move |url| url.origin() == origin)
                .build()?;
            window.set_focus()?;
            Ok(())
        })
        .build(tauri::generate_context!())?
        .run(|_, _| {});
    Ok(())
}

#[cfg(not(feature = "desktop"))]
fn main() -> anyhow::Result<()> {
    if tool::run()? {
        return Ok(());
    }
    println!("{}", server::start()?);
    loop {
        std::thread::park();
    }
}
