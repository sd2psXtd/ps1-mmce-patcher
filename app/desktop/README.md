# sd2psXtd Companion, desktop app

The companion app as a native program (Rust, [Tauri](https://tauri.app)): it shows the same page
as the Python app (`../companion/page`) and does the work behind it itself, so it needs no
Python. It finds disc images, makes `.mmcd` images of them on the SD card, and manages covers,
playlists, backgrounds, the launcher and boot cards.

## Build and test

Rust 1.95 or newer. Run from the root of the repository.

The backend without a window (it prints the address of its page; open it in a browser):

```sh
cargo run --manifest-path app/desktop/Cargo.toml --no-default-features
```

The test needs Python 3 and the `ps1-mmce` SDK where the Python app finds it; with `chdman` on
the PATH it tries CHD images too.

```sh
make test-desktop PYTHON=python3
```

The app with its window and installer: `make patcher menu` first (they need the PlayStation
toolchains, see [DEVELOPMENT.md](../../docs/DEVELOPMENT.md)), then `make desktop` (needs
Node.js). Without these files the app builds too, but cannot prepare games or install the
launcher. The bundles are in `app/desktop/target/release/bundle/`.

| System | Needs besides Rust | Bundle |
|---|---|---|
| macOS | Xcode command line tools | `.dmg` |
| Linux | `libwebkit2gtk-4.1-dev` and the other [Tauri packages](https://tauri.app/start/prerequisites/), `libudev-dev` | `.deb` |
| Windows | MSVC build tools, WebView2 (part of Windows 10 and 11) | installer (NSIS) |

## Layout of `src/`

| File | What it does |
|---|---|
| `main.rs`, `server.rs`, `app.rs` | window, the local server of the page, its calls and jobs |
| `source.rs` | finding disc images, CUE sheets, ZIP and CHD, writing an `.mmcd` |
| `disc.rs` | the `.mmcd` format |
| `card.rs`, `pictures.rs`, `compatibility.rs` | what is on the SD card |
| `devlink.rs` | sending a program over the PSXDevLink cartridge |
| `subq.rs` | `.sbi` and `.lsd` files, the LibCrypt warning |
| `programs.rs` | the program index of an image (blobs `PEXE`, `UEXE`, `EEXE`, `REXE`) |
| `cpu.rs`, `unpack.rs` | a model of the CPU; programs that unpack themselves |
| `console/` | a model of the console, for discs whose boot program is only a loader |
| `rawprog.rs` | programs without a PS-X EXE header |
| `tool.rs` | command line for comparing with the Python tool, not for users |

`programs.rs`, `unpack.rs`, `console/` and `rawprog.rs` are ports of `mmce_disc.py`,
`psx_unpack.py`, `psx_boot.py` and `psx_raw.py` in `ps1-mmce/tools`. They must give the same
bytes: a change there belongs here too. To compare:

```sh
mmce-companion --blobs GAME.mmcd          # the four blobs an import would write, as SHA-1
mmce-companion --programs GAME.mmcd       # bring the index of the image up to date
mmce-companion --pack GAME.cue OUT.mmcd   # import one disc
```

## What it does not do

- The Legend of Dragoon: use the Python tool, see
  [what the Rust app leaves out](../../docs/MODCHIP_CHECK.md#what-the-rust-app-leaves-out).
  An index that the Python tool made is not replaced by a smaller one.
- Unpacking an image back to CUE/BIN, verifying and compacting: `mmce_disc.py`.
- An image it makes differs from the Python tool's in the blob directory only: it is written
  once, not once per blob. In an image from a ZIP, CHD or a file without CUE sheet, `NAME` is
  the name of that file.
- A disc without a game ID (no `SYSTEM.CNF`) is not imported.
