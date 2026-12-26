//! The Nintendo 64 stage: `relift import` of a cartridge ROM, `relift
//! build` of a native program from it, and `relift run`.
//!
//! The import normalizes the ROM to big-endian, copies it into the
//! project's import directory and writes `relift.toml` with `guest = "n64"`.
//! The build finds the code (`relift-n64-analyze`), lifts each segment into
//! one unit (`relift-n64`), and links them with the runtime's core, VR4300
//! and N64 layers. The program binds each unit when it finds its bytes in
//! RDRAM. `relift run` opens the program's window.
//!
//! relift ships no 64DD IPL. A disk title boots at a high level; with
//! `ipl = "FILE"` in `[game]` (pinned by `ipl_sha256`, copied into the import
//! directory as `ipl.n64`) the build lifts the IPL's code ahead of time and
//! the title boots through it, as the console does.

pub mod parallel_rdp;
mod picture;

use std::path::{Path, PathBuf};

use relift_build::Compile;
use relift_info::{Info, Save, Setting};
use relift_input::PortSet;
use relift_n64_formats::{self as formats, ByteOrder, Disk, DiskFormat, Rom};
use relift_progress::{Line, Paint, discover, duration, noun};
use relift_stage::{
    BoxError, Built, HookCpu, Layers, Package, RuntimeCtx, Stage, Toolkit, Ui, WasiHost,
    WasiRuntime, sha256,
};

use relift_n64::{LIFTED_OPT, RSP_OPT, program as prog, rsp as rsp_lift};
use relift_n64_analyze as analyze;

/// Whether the lifted C file at `src` holds RSP code (`c/rsp<k>/...`).
fn rsp_unit(src: &Path, cdir: &Path) -> bool {
    src.strip_prefix(cdir)
        .ok()
        .and_then(|p| p.components().next())
        .and_then(|c| c.as_os_str().to_str())
        .is_some_and(|c| c.starts_with("rsp"))
}

/// The stage of the guest table. A 64DD disk comes with a cartridge
/// title through the import's companion slot.
pub const STAGE: Stage = Stage {
    key: "n64",
    label: "Nintendo 64",
    input: "a cartridge ROM",
    dev_build: true,
    package: Package::Cross,
    sysroot: false,
    commands: false,
    companion: true,
    is_input,
    import: |tk, p, (disk, _), ui| import(tk, p, disk, ui),
    build,
    run: |tk, _, ui| run(tk, ui),
    check_original: Some(|tk| project(tk).map(drop)),
    wasi: Some(&WASI_RUNTIME),
    wasi_command: false,
    root_module: None,
    rom_patches: None,
    runtime_settings: Some(picture::settings),
    learned_file: None,
    rom_len: None,
    system_data: None,
    program_check: None,
    mod_includes: None,
};

/// The parallel-rdp pipeline variants of a project, as a run records them
/// in its cache folder: copied into the project, a build warms them on the
/// first launch.
const RDP_VARIANTS: &str = "rdp-variants.txt";

/// The ROM's file name in the import directory (big-endian).
const ROM_FILE: &str = "rom.z64";

/// The user's 64DD IPL ROM's file name in the import directory.
const IPL_FILE: &str = "ipl.n64";

/// The runtime directories the program compiles, below the runtime root.
const LAYERS: [&str; 5] = [
    "core",
    "cpus/mips",
    "cpus/rsp",
    "guests/n64",
    "guests/n64/run",
];

/// Whether `path` is a Nintendo 64 cartridge image in one of the three byte
/// orders.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    relift_stage::header::<{ formats::header::SIZE }>(path).is_some_and(|(b, len)| {
        match ByteOrder::detect(&b) {
            Ok(ByteOrder::Z64) => true,
            Ok(ByteOrder::V64) => len.is_multiple_of(2),
            Ok(ByteOrder::N64) => len.is_multiple_of(4),
            Err(_) => false,
        }
    })
}

/// Whether `rom` is a cartridge image: a known byte order magic and a whole
/// header.
#[must_use]
pub fn is_rom_image(rom: &[u8]) -> bool {
    Rom::new(rom).is_ok()
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

fn title_of(rom: &Rom) -> String {
    rom.header().name_text().trim().to_string()
}

/// Whether `path` is this guest's input: a cartridge ROM or a 64DD disk
/// image.
#[must_use]
pub fn is_input(path: &Path) -> bool {
    is_rom(path) || formats::disk::is_disk_file(path)
}

/// The `--original` slot that binds an IPL picked outside the import
/// directory.
const IPL_SLOT: &str = "game.ipl";

/// The largest IPL the drive maps: 4 MiB at `0x06000000`.
const IPL_MAX: usize = 4 << 20;

/// The disk's file name in the import directory (the physical image).
const DISK_FILE: &str = "disk.n64dd";

/// The `--original` slot that binds a disk picked outside the import directory.
const DISK_SLOT: &str = "game.disk";

/// The `--original` slot of disk `n` (1 is `game.disk`): `game.disk2`, ...
fn disk_slot(n: usize) -> String {
    if n <= 1 {
        DISK_SLOT.to_string()
    } else {
        format!("{DISK_SLOT}{n}")
    }
}

/// The stored file of disk `n` (1 is [`DISK_FILE`]): `disk2.n64dd`, ...
fn disk_file_name(n: usize) -> String {
    if n <= 1 {
        DISK_FILE.to_string()
    } else {
        format!("disk{n}.n64dd")
    }
}

/// Where a `wasm32-wasip1` program finds its disk: the program's own `/data`
/// folder, named by the physical image's SHA-256 so one folder never mixes
/// two disks. The browser launcher puts the picked disk there before a run.
fn wasi_disk_path(disk: &Disk) -> String {
    format!("/data/relift/disk/{}.n64dd", hex(&sha256(&disk.physical)))
}

fn hex(sha: &[u8; 32]) -> String {
    sha.iter().map(|b| format!("{b:02x}")).collect()
}

/// `relift import` of the ROM or 64DD disk at `path` into the project in
/// the working directory; `disk` is the disk of a cartridge title. A disk
/// is stored as its physical image, [`DISK_FILE`].
///
/// # Errors
///
/// The ROM or disk cannot be read or is no N64 image, or the import
/// directory or `relift.toml` cannot be written.
pub fn import(
    tk: &mut dyn Toolkit,
    path: &Path,
    disk: Option<&Path>,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let read = |p: &Path| std::fs::read(p).map_err(|e| format!("{}: {e}", p.display()));
    let bytes = read(path)?;
    let (rom, disk_path) = match Rom::new(&bytes) {
        Ok(rom) => (Some(rom), disk),
        Err(e) if disk.is_some() => return Err(format!("{}: {e}", path.display()).into()),
        Err(e) => {
            if DiskFormat::detect(&bytes).is_err() {
                return Err(format!("{}: {e}", path.display()).into());
            }
            (None, Some(path))
        }
    };
    let parsed = disk_path
        .map(|p| {
            let b = if disk.is_some() {
                read(p)?
            } else {
                bytes.clone()
            };
            Disk::parse(&b).map_err(|e| format!("{}: {e}", p.display()))
        })
        .transpose()?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    let mut text =
        String::from("# The project file, written by relift import.\n\n[game]\nguest = \"n64\"\n");
    let (title, game_id, boot, version, what);
    if let Some(rom) = &rom {
        relift_cache::write_if_changed(&out.join(ROM_FILE), &rom.bytes)?;
        let h = rom.header();
        title = title_of(rom);
        game_id = h
            .game_id
            .iter()
            .map(|b| formats::Header::printable(*b))
            .collect::<String>()
            .trim()
            .to_string();
        boot = rom.cic().map_or("unknown", |c| c.name()).to_string();
        version = h.version;
        what = format!("{} bytes", rom.bytes.len());
    } else {
        let stem = path.file_stem().and_then(|s| s.to_str()).unwrap_or("");
        title = stem.trim().to_string();
        game_id = parsed.as_ref().map_or_else(String::new, |d| {
            d.id.iter().map(|b| format!("{b:02x}")).collect()
        });
        boot = "64dd".to_string();
        version = 0;
        what = "disk only".to_string();
    }
    text.push_str(&format!(
        "title = {}\ngame_id = {}\nversion = {version}\nboot = {}\nimport_dir = {}\n",
        quote(&title),
        quote(&game_id),
        quote(&boot),
        quote(&out.display().to_string()),
    ));
    if let Some(rom) = &rom {
        let source = relift_stage::canonical(path)?;
        text.push_str(&format!(
            "rom = {}\nrom_sha256 = \"{}\"\n",
            quote(&source.display().to_string()),
            hex(&sha256(&rom.bytes))
        ));
    }
    let mut disk_note = String::new();
    if let (Some(d), Some(p)) = (&parsed, disk_path) {
        relift_cache::write_if_changed(&out.join(DISK_FILE), &d.physical)?;
        let source = relift_stage::canonical(p)?;
        text.push_str(&format!(
            "disk = {}\ndisk_sha256 = \"{}\"\n",
            quote(&source.display().to_string()),
            hex(&sha256(&d.physical))
        ));
        disk_note = format!(", 64DD disk type {}", d.disk_type);
        if rom.is_none() {
            text.push_str(
                "# relift ships no 64DD IPL: set ipl to your IPL ROM (and ipl_sha256) to boot through it.\n",
            );
        }
    }
    let manifest = Path::new("relift.toml");
    let wrote = tk.write_stub(manifest, &text)?;
    let order = match rom.as_ref().map(|r| r.order) {
        Some(ByteOrder::Z64) => " big-endian",
        Some(ByteOrder::V64) => " byte-swapped",
        Some(ByteOrder::N64) => " little-endian",
        None => "",
    };
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({game_id}, {what}{order}, boot {boot}{disk_note}, Nintendo 64), into {}{}, {}",
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

/// The project's cartridge, disk and names.
struct Project {
    rom: Option<Rom>,
    disks: Vec<(Disk, PathBuf)>,
    ipl: Option<Vec<u8>>,
    title: String,
    source: PathBuf,
    disk_menu: bool,
}

/// The 64DD IPL ROM `game.ipl` names, copied into `dir` as [`IPL_FILE`] and
/// checked against `game.ipl_sha256` when the project has one; `None` when
/// the project names none. The file is the user's: relift ships no IPL.
fn read_ipl(tk: &dyn Toolkit, g: &toml::Value, dir: &Path) -> Result<Option<Vec<u8>>, BoxError> {
    let Some(name) = g
        .get("ipl")
        .and_then(toml::Value::as_str)
        .filter(|p| !p.is_empty())
    else {
        return Ok(None);
    };
    let staged = dir.join(IPL_FILE);
    let path = tk.original(IPL_SLOT).unwrap_or_else(|| PathBuf::from(name));
    let bytes = match std::fs::read(&path) {
        Ok(b) => b,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound && staged.is_file() => {
            std::fs::read(&staged).map_err(|e| format!("{}: {e}", staged.display()))?
        }
        Err(e) => return Err(format!("relift.toml: game.ipl {}: {e}", path.display()).into()),
    };
    if bytes.is_empty() || bytes.len() > IPL_MAX {
        return Err(format!(
            "relift.toml: game.ipl {} must be 1 to {IPL_MAX} bytes (the drive's 4 MiB ROM)",
            path.display()
        )
        .into());
    }
    if let Some(pin) = g.get("ipl_sha256").and_then(toml::Value::as_str)
        && !pin.eq_ignore_ascii_case(&hex(&sha256(&bytes)))
    {
        return Err(format!(
            "relift.toml: game.ipl {} does not match game.ipl_sha256",
            path.display()
        )
        .into());
    }
    std::fs::create_dir_all(dir)?;
    relift_cache::write_if_changed(&staged, &bytes)?;
    Ok(Some(bytes))
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let dir = PathBuf::from(s("import_dir").ok_or("relift.toml has no game.import_dir")?);
    let (rom, mut source) = if g.get("rom_sha256").is_some() || s("disk").is_none() {
        let input = tk.cartridge(g, ROM_FILE, None)?;
        let rom = Rom::new(&input.bytes).map_err(|e| format!("{ROM_FILE}: {e}"))?;
        tk.verify(&input, &rom.bytes)?;
        (Some(rom), input.source)
    } else {
        (None, PathBuf::new())
    };
    let mut disks: Vec<(Disk, PathBuf)> = Vec::new();
    if let Some(pin) = s("disk_sha256") {
        let disk_file = dir.join(DISK_FILE);
        let from = tk.original(DISK_SLOT).unwrap_or_else(|| disk_file.clone());
        let bytes = std::fs::read(&from).map_err(|e| format!("{}: {e}", from.display()))?;
        if !pin.eq_ignore_ascii_case(&hex(&sha256(&bytes))) {
            return Err("disk does not match game.disk_sha256".into());
        }
        if rom.is_none() {
            source = PathBuf::from(s("disk").unwrap_or_default());
        }
        let parsed = Disk::parse(&bytes).map_err(|e| format!("{DISK_FILE}: {e}"))?;
        disks.push((parsed, disk_file));
    }
    if let Some(more) = g.get("disks") {
        if disks.is_empty() {
            return Err("relift.toml: game.disks needs the first disk (game.disk_sha256)".into());
        }
        let list = more
            .as_array()
            .ok_or("relift.toml: game.disks must be an array of { path, sha256 } tables")?;
        for (i, entry) in list.iter().enumerate() {
            let n = i + 2;
            let name = disk_file_name(n);
            let path = entry
                .get("path")
                .and_then(toml::Value::as_str)
                .filter(|p| !p.is_empty())
                .ok_or_else(|| format!("relift.toml: game.disks[{i}] has no path"))?;
            let pin = entry
                .get("sha256")
                .and_then(toml::Value::as_str)
                .ok_or_else(|| format!("relift.toml: game.disks[{i}] has no sha256"))?;
            let staged = dir.join(&name);
            let from = tk
                .original(&disk_slot(n))
                .unwrap_or_else(|| PathBuf::from(path));
            let parsed = match std::fs::read(&from) {
                Ok(b) => Disk::parse(&b).map_err(|e| format!("{}: {e}", from.display()))?,
                Err(e) if e.kind() == std::io::ErrorKind::NotFound && staged.is_file() => {
                    let b =
                        std::fs::read(&staged).map_err(|e| format!("{}: {e}", staged.display()))?;
                    Disk::parse(&b).map_err(|e| format!("{}: {e}", staged.display()))?
                }
                Err(e) => {
                    return Err(
                        format!("relift.toml: game.disks[{i}] {}: {e}", from.display()).into(),
                    );
                }
            };
            let have = hex(&sha256(&parsed.physical));
            if !pin.eq_ignore_ascii_case(&have) {
                return Err(format!(
                    "relift.toml: game.disks[{i}] {} does not match its sha256 (the image's is {have})",
                    from.display()
                )
                .into());
            }
            std::fs::create_dir_all(&dir)?;
            relift_cache::write_if_changed(&staged, &parsed.physical)?;
            disks.push((parsed, staged));
        }
    }
    let ipl = read_ipl(tk, g, &dir)?;
    Ok(Project {
        rom,
        disks,
        ipl,
        title: s("title").unwrap_or_default(),
        source,
        disk_menu: g
            .get("disk_menu")
            .and_then(toml::Value::as_bool)
            .unwrap_or(false),
    })
}

/// `relift build` of the Nintendo 64 project in the working directory, for
/// this host, the toolkit's cross target or `wasm32-wasip1`; a `release`
/// build compiles lifted CPU code at the release optimization, a dev build
/// at [`LIFTED_OPT`].
///
/// # Errors
///
/// No import, a ROM the analysis refuses, a target whose tools are missing,
/// or a failed compile or link.
pub fn build(
    tk: &mut dyn Toolkit,
    mods: &[PathBuf],
    release: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    let wasi = tk.wasi();
    if !mods.is_empty() {
        return Err("mods are not supported for Nintendo 64 ROMs yet".into());
    }
    let Project {
        rom,
        disks,
        ipl,
        title: project_title,
        source,
        disk_menu,
    } = project(tk)?;
    let rom_bytes: &[u8] = rom.as_ref().map_or(&[], |r| &r.bytes);
    let disk = disks.first().map(|(d, _)| d);
    let ident: &[u8] = disk
        .filter(|_| rom.is_none())
        .map_or(rom_bytes, |d| &d.physical);
    let save_marker = wasi.then(|| tk.wasi_save_marker("n64", ident));
    let rom_path = source.to_string_lossy();
    let disk_data: Vec<Vec<u8>> = disks.iter().map(|(d, _)| analyze::disk_data(d)).collect();
    let (name, host_out) = tk.project_out()?;
    let host_out = if wasi {
        host_out.with_file_name("wasm32-wasip1")
    } else {
        host_out
    };
    tk.prepare_cross(&name, 0)?;
    let cross = tk.cross_name();
    let out = match cross {
        Some(c) => host_out.with_file_name(c),
        None => host_out,
    };
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {} KiB, {})",
        rom.as_ref().map_or(project_title.clone(), title_of),
        ident.len() / 1024,
        cross.map_or_else(
            || if wasi {
                "wasm32-wasip1".to_string()
            } else {
                format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH)
            },
            str::to_string
        )
    ));
    let row = ui.row("rom");
    let report = discover(ui, row, "analyze", "in ROM", |_| {
        analyze::analyze_disks(
            rom.as_ref().map(|r| r.bytes.as_slice()),
            &disks.iter().map(|(d, _)| d).collect::<Vec<_>>(),
            ipl.as_deref(),
            analyze::Options::default(),
        )
    })
    .map_err(|e| format!("analyze: {e}"))?;
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} segments, {} code runs, {} unresolved",
            noun(report.functions.len() as u64, "function"),
            report.segments.len(),
            report.units.len(),
            report.unresolved.len()
        )),
    );
    let mut notes = String::new();
    for u in &report.unresolved {
        notes.push_str(&format!(
            "{:08x}  {}  {}\n",
            u.site,
            u.kind.name(),
            u.detail
        ));
    }
    relift_cache::write_if_changed(&out.join("unresolved.txt"), notes.as_bytes())?;
    ui.begin(row, "lift");
    const RDRAM: u64 = 0xffff_ffff_8000_0000;
    const MAX_RDRAM: u64 = 8 << 20;
    let mods = tk.hook_mods(HookCpu::Mips, &["rdram"])?;
    let hook_src = |entry, insts: &[(u64, bool)]| {
        mods.hooks_of(entry, insts, &|module, off| {
            (module == "rdram" && off < MAX_RDRAM).then_some(RDRAM.wrapping_add(off))
        })
    };
    let ipl_bytes: &[u8] = ipl.as_deref().unwrap_or(&[]);
    let rom_sha256 = sha256(rom_bytes);
    let disk_shas: Vec<[u8; 32]> = disks.iter().map(|(d, _)| sha256(&d.physical)).collect();
    let image_id = match (&rom, disks.is_empty()) {
        (Some(_), false) => sha256(&[&rom_sha256[..], &disk_shas.concat()].concat()),
        (None, false) if ipl.is_some() => {
            sha256(&[&disk_shas.concat()[..], &sha256(ipl_bytes)].concat())
        }
        (None, false) => sha256(&disk_shas.concat()),
        _ => rom_sha256,
    };
    let lifted = prog::lift_with_ipl(
        rom_bytes,
        (&disk_data, ipl_bytes),
        &report,
        image_id,
        (!mods.is_empty()).then_some(&hook_src as relift_emit::HookSource<'_>),
    );
    mods.check_placed()?;
    let mut files = Vec::new();
    for u in &lifted.units {
        let udir = cdir.join(&u.dir);
        std::fs::create_dir_all(&udir)?;
        for f in &u.output.files {
            let path = udir.join(&f.name);
            relift_cache::write_if_changed(&path, f.text.as_bytes())?;
            if f.name.ends_with(".c") {
                files.push(path);
            }
        }
        relift_cache::write_if_changed(
            &udir.join(relift_emit::PRELUDE_NAME),
            relift_emit::PRELUDE.as_bytes(),
        )?;
    }
    let rrow = ui.row("rsp");
    ui.begin(rrow, "lift");
    let rsp = rsp_lift::lift_with_ipl(rom_bytes, (&disk_data, ipl_bytes), &report, image_id);
    for im in &rsp.images {
        let udir = cdir.join(&im.dir);
        std::fs::create_dir_all(&udir)?;
        for f in &im.output.files {
            let path = udir.join(&f.name);
            relift_cache::write_if_changed(&path, f.text.as_bytes())?;
            if f.name.ends_with(".c") {
                files.push(path);
            }
        }
        relift_cache::write_if_changed(
            &udir.join(relift_emit::PRELUDE_NAME),
            relift_emit::PRELUDE.as_bytes(),
        )?;
    }
    let mut list = String::new();
    for u in &rsp.unlifted {
        list.push_str(&format!(
            "rsp{}  {:03x}  {:08x}  {}\n",
            u.image, u.pc as u32, u.failure.insn as u32, u.failure.message
        ));
    }
    for u in &lifted.unlifted {
        list.push_str(&format!(
            "seg{}  {:08x}  {:08x}  {}\n",
            u.segment, u.pc as u32, u.failure.insn as u32, u.failure.message
        ));
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!(
            "{} in {}, {} instructions, {} not lifted",
            noun(lifted.functions() as u64, "function"),
            noun(lifted.units.len() as u64, "unit"),
            lifted.instructions,
            lifted.unlifted.len()
        )),
    );
    ui.done(
        rrow,
        Line::new().text(format!(
            "{} in {}, {} instructions, {} not lifted",
            noun(rsp.functions() as u64, "function"),
            noun(rsp.images.len() as u64, "image"),
            rsp.instructions,
            rsp.unlifted.len()
        )),
    );
    relift_cache::write_if_changed(&cdir.join("rom.bin"), rom_bytes)?;
    let title = if project_title.is_empty() {
        rom.as_ref().map_or_else(String::new, title_of)
    } else {
        project_title
    };
    let symbols: Vec<String> = lifted.units.iter().map(|u| u.symbol.clone()).collect();
    let mut game_settings = tk.game_settings()?;
    game_settings.extend(mods.settings());
    mods.check_settings(&game_settings)?;
    let picture = picture::defaults(
        &std::fs::read_to_string("relift.toml").map_err(|e| format!("relift.toml: {e}"))?,
    )?;
    let rdp_variants = match std::fs::read_to_string(RDP_VARIANTS) {
        Ok(s) => s,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => String::new(),
        Err(e) => return Err(format!("{RDP_VARIANTS}: {e}").into()),
    };
    let dd_paths: Vec<String> = disks
        .iter()
        .map(|(d, file)| {
            if wasi {
                wasi_disk_path(d)
            } else {
                file.to_string_lossy().into_owned()
            }
        })
        .collect();
    let mut dd = disk
        .zip(dd_paths.first())
        .map(|(d, path)| prog::dd_boot(d, path))
        .transpose()
        .map_err(|e| format!("disk boot: {e}"))?;
    if let Some(dd) = &mut dd {
        dd.menu = disk_menu;
        dd.more = dd_paths
            .iter()
            .zip(&disk_shas)
            .skip(1)
            .map(|(p, sha)| (p.clone(), hex(sha)))
            .collect();
    }
    let mut prog = Vec::new();
    for (n, text) in [
        ("rom.c", prog::rom_c(rom_bytes, rom_sha256)),
        ("rsp_images.c", rsp_lift::images_c(&rsp.images)),
        (
            "program.c",
            prog::program_c_with_mods(
                &prog::Program {
                    title: &title,
                    rom_path: if wasi { "" } else { &rom_path },
                    units: &symbols,
                    code: &lifted.code,
                    cic: prog::cic_number(report.boot),
                    entry: report.entry,
                    picture: &picture,
                    rdp_variants: &rdp_variants,
                    launch: tk.entry(),
                    dd,
                    ipl_len: ipl.as_ref().map(Vec::len),
                },
                !mods.is_empty(),
            ),
        ),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    if ipl.is_some() {
        relift_cache::write_if_changed(&cdir.join("ipl.bin"), ipl_bytes)?;
        let path = cdir.join("ipl.c");
        relift_cache::write_if_changed(&path, prog::ipl_c(ipl_bytes).as_bytes())?;
        prog.push(path);
    }
    prog.extend(mods.write_program_units(&cdir, &[("rdram".into(), RDRAM)], false)?);
    if let Some(save_marker) = save_marker {
        prog.push(tk.wasi_settings(&cdir, &game_settings)?);
        let path = cdir.join("wasm_save_id.c");
        relift_cache::write_if_changed(&path, save_marker.as_bytes())?;
        prog.push(path);
        let Some(exe) = tk.compile_wasi((&out, &files, &prog), WasiHost::Console, &WASI_RUNTIME)?
        else {
            ui.summary(&Line::new().text(relift_stage::stopped_at_c(&out)));
            return Ok(Built {
                exe: PathBuf::new(),
                source,
                title,
                screenfx_llvm: false,
            });
        };
        ui.summary(&Line::new().text(format!("output: {}", exe.display())));
        return Ok(Built {
            exe,
            source,
            title,
            screenfx_llvm: false,
        });
    }
    let ports = relift_input::native_ports("n64")?;
    let mut doc = document(
        &*tk,
        &title,
        rom.as_ref(),
        game_settings.clone(),
        &picture,
        &ports,
    );
    doc.mods.bundled = mods.bundled_keys();
    let defaults = tk.take_defaults(&mut doc.settings.runtime)?;
    tk.stamp(&mut doc)?;
    prog.push(tk.write_info(&cdir, &doc)?);
    let settings_c = cdir.join("game_settings.c");
    relift_cache::write_if_changed(
        &settings_c,
        tk.settings_c(&game_settings, &defaults).as_bytes(),
    )?;
    prog.push(settings_c);
    let screenfx_llvm = tk.compile((&out, &cdir), (&files, &prog), &N64_LAYERS, release, ui)?;
    let notice = tk.runtime_dir()?.join("guests/n64/rdp/NOTICE");
    std::fs::create_dir_all(out.join("licenses"))?;
    relift_cache::write_if_changed(
        &out.join("licenses").join("parallel-rdp.txt"),
        &std::fs::read(&notice).map_err(|e| format!("{}: {e}", notice.display()))?,
    )?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {}, {} instructions not lifted, {} in all",
        noun((lifted.functions() + rsp.functions()) as u64, "function"),
        lifted.unlifted.len() + rsp.unlifted.len(),
        duration(ui.elapsed())
    )));
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source,
        title: doc.identity.title(&[]).unwrap_or(&title).to_string(),
        screenfx_llvm,
    })
}

/// The document of a Nintendo 64 build: the identity from the cartridge
/// header (title, game id, version), the runtime settings with the picture
/// settings at the developer's `picture` defaults and the input section of
/// its ports; the save kind is not known before the game runs.
fn document(
    tk: &dyn Toolkit,
    name: &str,
    rom: Option<&Rom>,
    settings: Vec<Setting>,
    picture: &[String],
    ports: &PortSet,
) -> Info {
    let mut info = tk.info();
    info.identity.platform = "n64".into();
    if let Some(rom) = rom {
        let h = rom.header();
        info.identity.title_id = Some(
            h.game_id
                .iter()
                .map(|b| formats::Header::printable(*b))
                .collect(),
        );
        info.identity.version = Some(h.version.to_string());
    }
    info.identity.names = std::iter::once(("default".to_string(), name.to_string())).collect();
    info.identity.default_language = info.identity.first_language();
    info.save = Save {
        kind: "none".into(),
        ..Save::default()
    };
    info.settings = tk.settings_section(settings);
    info.settings
        .runtime
        .extend(picture::with_defaults(&|k| tk.runtime_ui(k), picture));
    info.input = relift_input::input_section(ports);
    info
}

/// The Nintendo 64 runtime, with parallel-rdp's C++ in its object.
/// The program for `wasm32-wasip1`: the lifted CPU and RSP code, the machine
/// and the single-CPU WASI frame host. The RDP draws nothing there (no
/// Vulkan); the picture is what the console's VI scans out of RDRAM.
pub const WASI_RUNTIME: WasiRuntime<'static> = WasiRuntime {
    list: "",
    include: &[
        "core",
        "core/include",
        "cpus/mips",
        "cpus/mips/include",
        "cpus/rsp",
        "cpus/rsp/include",
        "guests/n64",
        "guests/n64/run",
        "guests/n64/run/include",
    ],
    sources: &[
        "core/desc.c",
        "core/dispatch.c",
        "core/crash.c",
        "core/sched.c",
        "core/sync.c",
        "core/finish.c",
        "core/thread.c",
        "cpus/mips/mips.c",
        "cpus/mips/cache.c",
        "cpus/mips/fpu.c",
        "cpus/mips/guard.c",
        "cpus/mips/softfloat.c",
        "cpus/mips/tlb.c",
        "cpus/rsp/pipe.c",
        "cpus/rsp/rsp.c",
        "guests/n64/run/cpu.c",
        "host/wasm/n64.c",
    ],
    globs: &["guests/n64/*.c"],
    external_includes: &[],
};

const N64_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    lifted_inc: &[
        "core/include",
        "cpus/mips/include",
        "cpus/rsp/include",
        "guests/n64/run/include",
    ],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/mips/include",
        "cpus/mips",
        "cpus/rsp/include",
        "cpus/rsp",
        "guests/n64",
        "guests/n64/run",
        "guests/n64/run/include",
    ],
    lifted_opt: LIFTED_OPT,
    cache: "n64-runtime",
    release_compiler: false,
    cross_vk: true,
    cxx: true,
    lifted_defines: trace,
    rt_defines: trace,
    file_opt: rsp_opt,
    runtime_extra: Some(parallel_rdp),
    ..Layers::BASE
};

/// `RELIFT_N64_TRACE` set (and not `0`) builds the CPU trace.
fn trace(_: bool) -> Vec<String> {
    std::env::var_os("RELIFT_N64_TRACE")
        .is_some_and(|v| !v.is_empty() && v != "0")
        .then(|| "-DRL_N64_TRACE".to_string())
        .into_iter()
        .collect()
}

fn rsp_opt(src: &Path, cdir: &Path) -> Option<&'static str> {
    rsp_unit(src, cdir).then_some(RSP_OPT)
}

/// parallel-rdp's sources, its glue and volk, compiled into the runtime
/// object with its symbols renamed.
fn parallel_rdp(ctx: &RuntimeCtx<'_>) -> Result<Vec<Compile>, BoxError> {
    let RuntimeCtx {
        rt,
        rt_dir,
        zig,
        ref pic,
        ref static_rt,
        cache_root,
        fetch,
        ..
    } = *ctx;
    let pic = pic.clone();
    let inc = |p: &str| format!("-I{}", rt.join(p).display());
    let mut rt_plan_compiles = Vec::new();
    let prdp = parallel_rdp::ensure(cache_root, fetch)?;
    let pinc = parallel_rdp::INCLUDES.map(|p| format!("-I{}", prdp.join(p).display()));
    let cxx: Vec<String> = ["-x", "c++", "-std=c++17", "-O2", "-g0", "-pthread"]
        .map(String::from)
        .into_iter()
        .chain(
            zig.then(|| ["-fno-sanitize=undefined", "-lc++"].map(String::from))
                .into_iter()
                .flatten(),
        )
        .chain(pic.clone())
        .chain(pinc.clone())
        .chain([inc("core/include"), inc("guests/n64")])
        .chain(static_rt.clone())
        .collect();
    let names = rt_dir.join("prdp_names.h");
    relift_cache::write_if_changed(&names, parallel_rdp::renames_header(&prdp)?.as_bytes())?;
    let renamed = vec!["-include".to_string(), names.display().to_string()];
    let no_load: Vec<String> = [
        "-include".to_string(),
        rt.join("guests/n64/rdp/noload.h").display().to_string(),
    ]
    .into_iter()
    .chain(renamed.clone())
    .collect();
    let pobj = |s: &Path, root: &Path| {
        let stem = s.strip_prefix(root).unwrap_or(s);
        rt_dir
            .join("obj")
            .join("prdp")
            .join(stem)
            .with_extension("o")
    };
    for src in parallel_rdp::SOURCES.iter().map(|p| prdp.join(p)) {
        rt_plan_compiles.push(Compile {
            obj: pobj(&src, &prdp),
            src,
            flags: cxx.iter().cloned().chain(no_load.clone()).collect(),
            pool: None,
            stage: 0,
        });
    }
    let glue = rt.join("guests/n64/rdp/prdp.cpp");
    rt_plan_compiles.push(Compile {
        obj: pobj(&glue, rt),
        src: glue,
        flags: cxx.into_iter().chain(renamed).collect(),
        pool: None,
        stage: 0,
    });
    let volk = prdp.join(parallel_rdp::VOLK);
    rt_plan_compiles.push(Compile {
        obj: pobj(&volk, &prdp),
        src: volk,
        flags: ["-std=c11", "-O2"]
            .map(String::from)
            .into_iter()
            .chain(no_load)
            .chain(zig.then_some("-fno-sanitize=undefined".to_string()))
            .chain(pic)
            .chain(pinc)
            .collect(),
        pool: None,
        stage: 0,
    });
    Ok(rt_plan_compiles)
}

/// `relift run` of the Nintendo 64 project: builds, then runs the program.
/// Returns the exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(tk: &mut dyn Toolkit, ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, &[], false, ui)?;
    let status = relift_proc::command(&built.exe).status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    use super::*;
    use formats::disk::is_disk_image;

    #[test]
    fn bytes_without_a_magic_are_not_a_rom() {
        assert!(!is_rom_image(&[0u8; 0x1000]));
        assert!(!is_rom_image(&[0x80, 0x37, 0x12, 0x40]));
        let rom = formats::synth::rom(&formats::synth::Spec::default());
        assert!(is_rom_image(&rom));
        let v64 = ByteOrder::V64.encode(&rom).expect("encodes");
        assert!(is_rom_image(&v64));
    }

    fn boot() -> Vec<u8> {
        0x0800_0000u32.to_be_bytes().repeat(8)
    }

    #[test]
    fn a_wasi_disk_lives_under_data_named_by_its_image_hash() {
        let disk = Disk::parse(&formats::synth::disk(0, 0x8000_1000, &boot())).expect("parses");
        let path = wasi_disk_path(&disk);
        assert_eq!(
            path,
            format!("/data/relift/disk/{}.n64dd", hex(&sha256(&disk.physical)))
        );
        let dd = prog::dd_boot(&disk, &path).expect("copies");
        assert_eq!(dd.disk_path, path);
    }

    #[test]
    fn ndd_and_d64_disks_are_detected_and_stored_physical() {
        use formats::disk::PHYSICAL_SIZE;
        let ndd = formats::synth::disk(0, 0x8000_1000, &boot());
        let d64 = formats::synth::d64(0, 0x8000_1000, &boot());
        for bytes in [&ndd, &d64] {
            assert!(is_disk_image(bytes));
            assert!(!is_rom_image(bytes));
            assert_eq!(
                Disk::parse(bytes).expect("parses").physical.len(),
                PHYSICAL_SIZE
            );
        }
        let physical = Disk::parse(&ndd).expect("parses").physical;
        assert!(is_disk_image(&physical));
        assert_eq!(Disk::parse(&physical).expect("parses").physical, physical);
    }

    #[test]
    fn a_rom_is_no_disk() {
        let rom = formats::synth::rom(&formats::synth::Spec::default());
        assert!(!is_disk_image(&rom));
        assert!(!is_disk_image(&[0u8; 0x1000]));
    }
}
