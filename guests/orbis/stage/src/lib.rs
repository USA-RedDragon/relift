//! Native builds of decrypted PS4 and PS5 programs.

use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use relift_cache::write_if_changed;
use relift_guest::{blob::blob_c, c_string};
use relift_orbis::{Program, Progress};
use relift_orbis_formats::{Container, container, elf};
use relift_progress::{Discovery, Line, Paint, count, discover_events, noun, track};
use relift_stage::{BoxError, Built, Layers, Package, Stage, Toolkit, Ui};

mod companions;
mod download;
mod emission;
mod memory;
mod metadata;
mod modules;
mod shaders;
#[cfg(feature = "fast-aot-catalog")]
pub use shaders::fast_aot;
#[cfg(feature = "pix1-catalog")]
pub use shaders::pix1;
#[cfg(any(test, feature = "checked-pixel-rows"))]
pub use shaders::{CheckedSampler, emit_checked_sampler};
#[cfg(test)]
mod tests;
mod tls;

pub const STAGE: Stage = Stage {
    key: "orbis",
    label: "PlayStation 4 / 5",
    input: "a decrypted Sony x86-64 ELF, fake SELF or extracted app folder",
    dev_build: true,
    package: Package::Never,
    sysroot: false,
    commands: true,
    companion: false,
    is_input,
    import: |tk, p, _, ui| import(tk, p, ui),
    build,
    run,
    check_original: Some(|tk| project(tk).map(drop)),
    wasi: None,
    wasi_command: false,
    root_module: None,
    rom_patches: None,
    runtime_settings: None,
    learned_file: None,
    rom_len: None,
    system_data: None,
    program_check: None,
    mod_includes: None,
};

/// For a decrypted PS5 project on Linux x86-64, set `RELIFT_ORBIS_WHOLE=1`
/// and run `relift build --dev --emit.exec native`. To include packed AGC v24
/// graphics records stored outside the image, also set `RELIFT_ORBIS_PACKED_SHADERS`
/// to a flat directory of regular files. Use a dedicated, nonempty directory
/// without symlinks. Each file must contain at least one complete record.
/// Only complete records are read. A truncated record alongside a complete
/// one is ignored. Files are scanned by name after the loaded modules. Unsupported shaders
/// produce warnings. The first copy of a shader keeps its source location.
/// This option removes the image-only shader checkpoint and rebuilds the
/// catalog each time. Unset it to resume normal image-only caching.
const PACKED_SHADERS: &str = "RELIFT_ORBIS_PACKED_SHADERS";

fn packed_directory(
    whole: bool,
    path: Option<std::ffi::OsString>,
) -> Result<Option<PathBuf>, BoxError> {
    if path.is_some() && !whole {
        return Err(
            format!("{PACKED_SHADERS} requires RELIFT_ORBIS_WHOLE=1 and native execution").into(),
        );
    }
    Ok(path.map(PathBuf::from))
}

const MODULE: &str = "eboot.bin";
const SIN_ZSTD: &[u8] = include_bytes!("../data/sin-table.zst");
const COS_ZSTD: &[u8] = include_bytes!("../data/cos-table.zst");
const COS_DECODER: &str = "third_party/zstd/zstddeclib.c";
const ATRAC9_SOURCE: &str = "host/atrac9_lib.c";
const CLOSED_WINDOWS_SOURCE: &str = "cpus/x64/windows/closed_windows.c";
const LAYERS: Layers = Layers {
    dirs: &[
        "core",
        "cpus/x64",
        "guests/orbis",
        "third_party/libatrac9/src",
    ],
    files: &[ATRAC9_SOURCE],
    rt_defines: |_| vec!["-DRL_HOST_ATRAC9".into()],
    lifted_inc: &["core/include", "cpus/x64/include"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/x64/include",
        "cpus/x64",
        "guests/orbis",
        "gpuapi/vk/gen",
    ],
    cache: "orbis-runtime",
    far_large: true,
    ..Layers::BASE
};

fn cos_runtime_files(files: &[&str]) -> Result<&'static [&'static str], BoxError> {
    match files {
        [ATRAC9_SOURCE] => Ok(&[ATRAC9_SOURCE, COS_DECODER]),
        [ATRAC9_SOURCE, CLOSED_WINDOWS_SOURCE] => {
            Ok(&[ATRAC9_SOURCE, CLOSED_WINDOWS_SOURCE, COS_DECODER])
        }
        _ => Err("unexpected Orbis runtime source list for V_COS_F32".into()),
    }
}

fn recognizes(head: &[u8]) -> bool {
    match container(head) {
        Container::SelfPs4 | Container::SelfPs5 => true,
        Container::Elf if head.len() >= 20 && head[4..6] == [2, 1] => {
            u16::from_le_bytes([head[18], head[19]]) == elf::EM_X86_64
                && matches!(
                    u16::from_le_bytes([head[16], head[17]]),
                    elf::ET_SCE_EXEC | elf::ET_SCE_RELEXEC | elf::ET_SCE_DYNEXEC
                )
        }
        _ => false,
    }
}

fn executable(path: &Path) -> PathBuf {
    if path.is_dir() {
        path.join(MODULE)
    } else {
        path.to_owned()
    }
}

fn is_input(path: &Path) -> bool {
    relift_stage::header::<20>(&executable(path)).is_some_and(|(h, _)| recognizes(&h))
}

fn parse(bytes: &[u8]) -> Result<Program, BoxError> {
    let p = Program::parse(bytes)?;
    if !p.elf.is_sony_type() || p.elf.is_module() {
        return Err("expected a Sony executable, not a library or ordinary ELF".into());
    }
    Ok(p)
}

fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let bytes = std::fs::read(executable(path))?;
    let ps5 = parse(&bytes)?.ps5;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    write_if_changed(&out.join(MODULE), &bytes)?;
    let title = path.file_stem().unwrap_or_default().to_string_lossy();
    let mut game = toml::Table::new();
    game.insert("guest".into(), STAGE.key.into());
    game.insert("title".into(), title.as_ref().into());
    game.insert("import_dir".into(), out.display().to_string().into());
    game.insert(
        "rom".into(),
        relift_stage::canonical(path)?.display().to_string().into(),
    );
    game.insert("rom_sha256".into(), relift_stage::sha256_hex(&bytes).into());
    tk.write_stub(
        Path::new("relift.toml"),
        &format!("[game]\n{}", toml::to_string(&game)?),
    )?;
    ui.summary(
        &Line::new()
            .paint(Paint::Green, "imported")
            .text(format!(" {title} ({})", if ps5 { "PS5" } else { "PS4" })),
    );
    Ok(())
}

struct Project {
    program: Program,
    launch: Launch,
}

struct Launch {
    title: String,
    app: Option<String>,
    download: Option<download::Mount>,
    package: memory::Snapshot,
    unavailable_companions: Vec<std::ffi::OsString>,
}

impl Launch {
    fn snapshot(ps5: bool, title: String, app: Option<&Path>) -> Result<Self, BoxError> {
        Ok(Self {
            title,
            app: app.map(|path| path.display().to_string()),
            download: download::snapshot(ps5, app),
            package: memory::snapshot(ps5, app)?,
            unavailable_companions: Vec::new(),
        })
    }
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let manifest = tk.manifest()?;
    let game = manifest.get("game").ok_or("relift.toml has no [game]")?;
    let file = tk.cartridge(game, MODULE, None)?;
    tk.verify(&file, &file.bytes)?;
    let program = parse(&file.bytes)?;
    let title = game
        .get("title")
        .and_then(toml::Value::as_str)
        .unwrap_or(MODULE)
        .to_owned();
    let app = file.source.is_dir().then_some(file.source.as_path());
    let launch = Launch::snapshot(program.ps5, title, app)?;
    Ok(Project { program, launch })
}

fn acquire_build_lock(out: &Path, waiting: impl FnOnce(String)) -> std::io::Result<std::fs::File> {
    let lock = relift_cache::lock_file(&out.join("orbis-build.lock"))?;
    match lock.try_lock() {
        Ok(()) => {}
        Err(std::fs::TryLockError::WouldBlock) => {
            waiting(format!(
                "another build is using {}; waiting for it to finish",
                out.display()
            ));
            lock.lock()?;
        }
        Err(std::fs::TryLockError::Error(error)) => return Err(error),
    }
    Ok(lock)
}

fn linked_image_status(ps5: bool) -> &'static str {
    if ps5 {
        "using linked PS5 image"
    } else {
        "using linked PS4 image"
    }
}

fn build(
    tk: &mut dyn Toolkit,
    mods: &[PathBuf],
    release: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    if !mods.is_empty() || tk.cross_requested() {
        return Err("Orbis builds support native targets without mods".into());
    }
    let target = tk.command_name()?;
    let windows = target.as_deref() == Some("windows-x64")
        || cfg!(all(windows, target_arch = "x86_64")) && target.is_none();
    if target.is_some() && (!windows || release) {
        return Err("Orbis command builds require --dev --target windows-x64".into());
    }
    let load_row = ui.row("");
    let (project, companions, encrypted, data_bindings, tls) = track(
        ui,
        load_row,
        "load",
        "reading program and bundled modules",
        |report| {
            let mut project = project(tk)?;
            report(Discovery::new(1, "executable loaded"));
            let (mut companions, encrypted) = match project.launch.app.as_deref() {
                Some(path) => modules::load(&project.program, Path::new(path))?,
                None => (Vec::new(), Vec::new()),
            };
            let encrypted_count = encrypted.len();
            project.launch.unavailable_companions = encrypted;
            let tls = tls::Tls::layout(&mut project.program, &mut companions)?;
            let data_bindings = modules::bind(&mut project.program, &mut companions)?;
            Ok::<_, BoxError>((project, companions, encrypted_count, data_bindings, tls))
        },
    )?;
    ui.done(
        load_row,
        Line::new().text(format!(
            "1 executable, {}",
            noun(companions.len() as u64, "bundled module"),
        )),
    );
    let Project { program, launch } = project;
    let (name, mut out) = tk.project_out()?;
    if let Some(target) = &target {
        tk.prepare_command()?;
        out.set_file_name(target);
    }
    std::fs::create_dir_all(&out)?;
    let _build_lock = acquire_build_lock(&out, |text| ui.summary(&Line::new().text(text)))?;
    let cdir = out.join("c");
    ui.title(&format!("relift build: {name} ({})", launch.title));
    if encrypted != 0 {
        ui.summary(&Line::new().text(format!(
            "warning: decrypted input required for {}",
            noun(encrypted as u64, "bundled module")
        )));
    }
    let (lifted, requested) = tk.execution()?;
    let data_imports = data_bindings.guard.is_some()
        || data_bindings.progname.is_some()
        || !data_bindings.missing.is_empty();
    let whole = requested && std::env::var_os("RELIFT_ORBIS_WHOLE").is_some_and(|v| v == "1");
    let packed = packed_directory(whole, std::env::var_os(PACKED_SHADERS))?;
    if windows && requested && (whole || lifted || release || data_imports) {
        return Err("native-x64-windows: requires --dev --emit.exec native without whole images or data imports".into());
    }
    if whole
        && (lifted
            || release
            || encrypted != 0
            || !cfg!(all(target_os = "linux", target_arch = "x86_64")))
    {
        return Err("native-x64-whole: requires native-only development build of decrypted PS4 or PS5 modules on Linux x86-64".into());
    }
    let mut native = requested && !data_imports && !whole;
    if requested && data_imports && !whole {
        ui.summary(&Line::new().text(
            "native-x64-unavailable: PS5 guest data imports need the lifted runner; using lifted",
        ));
    }
    if native
        && (!(windows || cfg!(all(target_os = "linux", target_arch = "x86_64")))
            || !companions.is_empty()
            || encrypted != 0)
    {
        return Err("native-x64-unavailable: need one decrypted module on Linux x86-64".into());
    }
    for (_, _, name) in &data_bindings.missing {
        ui.summary(&Line::new().text(format!(
            "warning: unresolved PS5 data import {name}; stops if accessed"
        )));
    }
    let ordered = tk.weakly_ordered();
    let tool = tk.lift_hash(STAGE.key);
    let mut notes = String::new();
    let mut files = Vec::new();
    let mut imports = Vec::new();
    let mut units = Vec::new();
    let programs = std::iter::once(&program).chain(&companions);
    let mut shaders = if whole {
        shaders::Shaders::whole(programs.clone(), &out, packed.as_deref(), || {
            ui.summary(&Line::new().text("PS5 shader catalog cached"));
        })?
    } else {
        shaders::Shaders::default()
    };
    let rows: Vec<_> = (1..=companions.len() + 1)
        .map(|number| ui.row(&format!("module {number}")))
        .collect();
    for (i, (p, row)) in programs.clone().zip(rows).enumerate() {
        let name = if i == 0 {
            "orbis".into()
        } else {
            format!("orbis_{i}")
        };
        if whole {
            std::fs::create_dir_all(&cdir)?;
            imports.extend(p.imports.iter().cloned());
            ui.done(row, Line::new().text(linked_image_status(p.ps5)));
            continue;
        }
        let unit = cdir.join(&name);
        std::fs::create_dir_all(&unit)?;
        let checkpoint = out.join("analysis").join(format!("{i}.zst"));
        let (found, cached, cache_error) = discover_events(
            ui,
            row,
            "discover",
            "",
            |mut report| match tool {
                Some(tool) => {
                    relift_orbis::discover_cached(p, ordered, &checkpoint, tool, &mut report)
                }
                None => (
                    relift_orbis::discover_ordered_with(p, ordered, &mut report),
                    false,
                    None,
                ),
            },
            |ui, event| render_discovery(ui, row, event),
        );
        if let Some(error) = cache_error {
            ui.summary(
                &Line::new().text(format!("could not checkpoint module {}: {error}", i + 1)),
            );
        }
        ui.done(
            row,
            Line::new().text(format!(
                "{}, {} instructions, {} not lifted, {} unresolved transfers{}",
                noun(found.layout.functions.len() as u64, "function"),
                found.instructions,
                found.unlifted.len(),
                found.unresolved.len(),
                if cached { " (discovery cached)" } else { "" },
            )),
        );
        if native {
            if segments(p)?.iter().any(|s| s.prot & 6 == 6) {
                return Err("native-x64-writable-code".into());
            }
            if windows {
                use sha2::{Digest as _, Sha256};
                let region = relift_orbis::native::windows_region(p)?;
                let id = Sha256::digest(&p.image).into();
                let source = relift_orbis::native::windows_unit(p, &region, id);
                write_if_changed(&cdir.join("native.bin"), &p.image)?;
                write_if_changed(&cdir.join("native.c"), source.as_bytes())?;
                imports.extend(p.imports.iter().cloned());
                units.push("native".to_owned());
                shaders.discover(p, &found)?;
                continue;
            }
            match relift_orbis::native::region(p, &found) {
                Err(reason)
                    if reason.starts_with("native-x64-unproved-edge")
                        && (lifted
                            || found
                                .layout
                                .functions
                                .get(&p.entry())
                                .is_some_and(|f| !f.calls.is_empty())) =>
                {
                    ui.summary(&Line::new().text(format!("{reason}; using lifted")));
                    native = false;
                }
                Err(reason) => return Err(reason.into()),
                Ok(region) => {
                    let path = cdir.join("native.c");
                    write_if_changed(&cdir.join("native.bin"), &region.code)?;
                    use sha2::{Digest as _, Sha256};
                    let id = Sha256::digest(&region.code).into();
                    write_if_changed(&path, relift_orbis::native::unit(p, &region, id).as_bytes())?;
                    units.push("native".to_owned());
                }
            }
        }
        for failure in &found.unlifted {
            writeln!(
                notes,
                "{:#x}  {:016x}  {}",
                failure.at, failure.raw, failure.message
            )?;
        }
        let emitted = track(ui, row, "emit", "checking or writing C files", |report| {
            emission::complete(
                &unit,
                tool.map(|tool| found.emit_key(p, ordered, tool, &name)),
                |sink| {
                    found.emit_unit(p, ordered, None, &name, sink);
                },
                |n| report(Discovery::new(n as u64, "C files")),
            )
        })?;
        let count = noun(emitted.files.len() as u64, "C file");
        let suffix = if emitted.reused {
            " (emission cached)"
        } else {
            ""
        };
        ui.done(row, Line::new().text(format!("{count}{suffix}")));
        if let Some(error) = emitted.warning {
            ui.summary(&Line::new().text(format!(
                "could not checkpoint C for module {}: {error}",
                i + 1
            )));
        }
        files.extend(emitted.files);
        track(ui, row, "shaders", "discovering shaders", |_| {
            shaders.discover(p, &found)
        })?;
        ui.done(row, Line::new().text("shader discovery complete"));
        imports.extend(p.imports.iter().cloned());
        units.push(name);
    }
    let row = ui.row("");
    let (sources, blobs) = track(ui, row, "data", "writing data blobs", |report| {
        write_if_changed(&out.join("unlifted.txt"), notes.as_bytes())?;
        if program.ps5 {
            write_if_changed(
                &out.join("ps5-compute-widths.v1"),
                &shaders.width_witness()?,
            )?;
        }
        let programs: Vec<_> = programs.collect();
        let mut segs = Vec::new();
        for &p in &programs {
            segs.extend(segments(p)?);
        }
        if whole {
            for s in &mut segs {
                if s.prot & 4 != 0 {
                    if s.prot & 2 != 0 {
                        return Err("native-x64-writable-code".into());
                    }
                    s.bytes.resize(usize::try_from(s.size)?, 0);
                }
            }
        }
        let mut blobs = 0u64;
        let mut data = String::new();
        for (i, s) in segs.iter().enumerate().filter(|(_, s)| !s.bytes.is_empty()) {
            let file = format!("c/seg{i}.bin");
            write_if_changed(&out.join(&file), &s.bytes)?;
            if whole && s.prot & 4 != 0 {
                use sha2::{Digest as _, Sha256};
                let digest: [u8; 32] = Sha256::digest(&s.bytes).into();
                writeln!(
                    data,
                    r#"__asm__(".pushsection .rodata\n.balign {PAGE}\n.globl orbis_seg{i}\norbis_seg{i}:\n.incbin \"{file}\"\n.popsection");
const char orbis_hash{i}[] = "{digest:?}";"#
                )?;
            } else {
                data.push_str(&blob_c(&format!("orbis_seg{i}"), &file, &s.bytes));
            }
            blobs += 1;
            report(Discovery::new(blobs, "data blobs"));
        }
        if shaders.has_trig() {
            let file = "c/orbis-sin-table.zst";
            write_if_changed(&out.join(file), SIN_ZSTD)?;
            data.push_str(&blob_c("rl_orbis_sin_table", file, SIN_ZSTD));
            blobs += 1;
            report(Discovery::new(blobs, "data blobs"));
        }
        if shaders.has_cos_table() {
            let file = "c/orbis-cos-table.zst";
            write_if_changed(&out.join(file), COS_ZSTD)?;
            data.push_str(&blob_c("rl_orbis_cos_table", file, COS_ZSTD));
            blobs += 1;
            report(Discovery::new(blobs, "data blobs"));
        }
        let prog = program_c(
            &programs,
            (&shaders, &tls),
            &launch,
            (&segs, &data_bindings),
            &imports,
            (&units, native && !lifted),
        )?;
        let mut doc = tk.info();
        doc.identity.platform = STAGE.key.into();
        doc.identity.names = [("default".to_owned(), launch.title.clone())]
            .into_iter()
            .collect();
        doc.identity.default_language = doc.identity.first_language();
        doc.input = relift_input::input_section(&controller_ports(program.ps5)?);
        doc.save.kind = "none".into();
        tk.stamp(&mut doc)?;
        let mut sources = vec![
            cdir.join("data.c"),
            cdir.join(if whole { "native.c" } else { "program.c" }),
            tk.write_info(&cdir, &doc)?,
        ];
        write_if_changed(&sources[0], data.as_bytes())?;
        write_if_changed(&sources[1], prog.as_bytes())?;
        if native {
            sources.push(cdir.join("native.c"));
        }
        Ok::<_, BoxError>((sources, blobs))
    })?;
    ui.done(row, Line::new().text(noun(blobs, "data blob")));
    let mut layers = if target.is_some() || (windows && native) {
        Layers {
            game_backends: false,
            files: if native && !release {
                &[ATRAC9_SOURCE, CLOSED_WINDOWS_SOURCE]
            } else {
                LAYERS.files
            },
            windows_system_libs: &["-lbcrypt", "-luser32", "-lshell32", "-ladvapi32", "-lole32"],
            rt_defines: if native && !release {
                |_| {
                    vec![
                        "-DRL_STATIC_RUNTIME".into(),
                        "-mcx16".into(),
                        "-DRL_X64_CLOSED_DEV".into(),
                        "-DRL_X64_SCALAR_DEV".into(),
                        "-DRL_HOST_ATRAC9".into(),
                    ]
                }
            } else {
                |_| {
                    vec![
                        "-DRL_STATIC_RUNTIME".into(),
                        "-mcx16".into(),
                        "-DRL_HOST_ATRAC9".into(),
                    ]
                }
            },
            lifted_defines: |_| vec!["-DRL_STATIC_RUNTIME".into(), "-mcx16".into()],
            ..LAYERS
        }
    } else {
        LAYERS
    };
    if shaders.has_cos_table() {
        layers.cache = "orbis-runtime-cos";
        layers.files = cos_runtime_files(layers.files)?;
    }
    let screenfx_llvm = tk.compile((&out, &cdir), (&files, &sources), &layers, release, ui)?;
    let exe = out.join(tk.program());
    if program.ps5 {
        ui.summary(&Line::new().text(shaders.live_summary()));
    }
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title: launch.title,
        screenfx_llvm,
    })
}

fn render_discovery(ui: &mut Ui, row: usize, event: Progress) {
    let (observation, first) = match event {
        Progress::Found { entries, explored } => (
            Discovery::new(
                explored as u64,
                if explored == 1 {
                    "entry explored"
                } else {
                    "entries explored"
                },
            )
            .note(format!("{} known", count(entries as u64))),
            explored == 1,
        ),
        Progress::Lifted { done, total, .. } => (
            Discovery::new(
                done as u64,
                if done == 1 {
                    "function outlined"
                } else {
                    "functions outlined"
                },
            )
            .note(format!("{} total", count(total as u64))),
            done == 1,
        ),
    };
    if first {
        observation.milestone().render(ui, row);
    } else {
        observation.render(ui, row);
    }
}

fn run(tk: &mut dyn Toolkit, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, &[], false, ui)?;
    Ok(relift_proc::command(&built.exe)
        .args(args)
        .status()?
        .code()
        .unwrap_or(128))
}
struct Segment {
    addr: u64,
    size: u64,
    prot: u32,
    bytes: Vec<u8>,
}

const PAGE: u64 = 0x4000;

fn segments(p: &Program) -> Result<Vec<Segment>, BoxError> {
    let mut pages = std::collections::BTreeMap::new();
    for s in &p.elf.segments {
        if !matches!(s.kind, elf::PT_LOAD | elf::PT_SCE_RELRO) || s.memsz == 0 {
            continue;
        }
        let addr = s
            .vaddr
            .checked_add(p.bias)
            .ok_or("invalid segment address")?;
        let end = addr.checked_add(s.memsz).ok_or("invalid segment size")?;
        let prot = ((s.flags & 4) >> 2) | (s.flags & 2) | ((s.flags & 1) << 2);
        for page in addr / PAGE..end.div_ceil(PAGE) {
            *pages.entry(page * PAGE).or_insert(0) |= prot;
        }
    }
    let mut segs: Vec<Segment> = Vec::new();
    for (addr, prot) in pages {
        if let Some(last) = segs.last_mut()
            && last.prot == prot
            && last.addr + last.size == addr
        {
            last.size += PAGE;
        } else {
            segs.push(Segment {
                addr,
                size: PAGE,
                prot,
                bytes: Vec::new(),
            });
        }
    }
    for s in &mut segs {
        let start = usize::try_from(s.addr.saturating_sub(p.base))?;
        let pad = usize::try_from(p.base.saturating_sub(s.addr))?;
        let count = usize::try_from(s.size)? - pad;
        let image = &p.image[start..p.image.len().min(start + count)];
        if let Some(last) = image.iter().rposition(|&b| b != 0) {
            s.bytes.resize(pad, 0);
            s.bytes.extend_from_slice(&image[..=last]);
        }
    }
    Ok(segs)
}

fn optional(value: Option<&str>) -> String {
    value.map_or_else(|| "NULL".into(), c_string)
}

fn controller_ports(ps5: bool) -> Result<relift_input::PortSet, relift_input::Error> {
    relift_input::native_ports(if ps5 { "ps5" } else { STAGE.key })
}

fn program_c(
    programs: &[&Program],
    (shaders, tls): (&shaders::Shaders, &tls::Tls),
    launch: &Launch,
    (segs, data_bindings): (&[Segment], &modules::DataBindings),
    imports: &[relift_orbis::Import],
    (units, prefer_native): (&[String], bool),
) -> Result<String, BoxError> {
    let p = programs.first().ok_or("no executable image")?;
    let mut c = String::from(
        r#"#include "orbis.h"
#include <relift/finish.h>
#include <string.h>
RL_TEXT_BOUNDS_DEFINE()
extern int relift_info_main(void);
"#,
    );
    if p.ps5 {
        c.push_str("#include \"orbis_companion.h\"\n");
    }
    if launch.package.memory.is_some() {
        c.push_str(
            "#include <stdio.h>\nextern int rl_orbis_set_memory_parameters(uint64_t flexible_bytes, bool extended);\n",
        );
    }
    let app_params = &launch.package.app_params;
    let app_param_count = app_params.iter().flatten().count();
    if app_param_count != 0 {
        c.push_str(
            "#include \"app_content_runner.h\"\nstatic const rl_orbis_app_param app_params[] = {\n",
        );
        for (index, value) in app_params.iter().enumerate() {
            let Some(value) = value else {
                continue;
            };
            let literal = if *value == i32::MIN {
                "INT32_MIN".into()
            } else {
                value.to_string()
            };
            writeln!(c, "    {{ {}u, {literal} }},", index + 1)?;
        }
        c.push_str("};\n");
    }
    for unit in units {
        writeln!(c, "extern const rl_unit rl_unit_{unit};")?;
    }
    c.push_str("static const rl_unit *const units[] = {\n");
    if units.is_empty() {
        c.push_str("    NULL,\n");
    }
    for unit in units {
        writeln!(c, "    &rl_unit_{unit},")?;
    }
    c.push_str("};\n");
    for (i, s) in segs.iter().enumerate() {
        if !s.bytes.is_empty() {
            writeln!(c, "extern const uint8_t orbis_seg{i}[];")?;
        }
    }
    c.push_str("static const rl_orbis_segment segments[] = {\n");
    let mut lo = u64::MAX;
    let mut hi = 0;
    for (i, s) in segs.iter().enumerate() {
        if s.prot & 4 != 0 {
            lo = lo.min(s.addr);
            hi = hi.max(s.addr.checked_add(s.size).ok_or("invalid code range")?);
        }
        let data = if s.bytes.is_empty() {
            "NULL".into()
        } else {
            format!("orbis_seg{i}")
        };
        writeln!(
            c,
            "    {{ {:#x}ull, {:#x}ull, {data}, {}ull, {}u }},",
            s.addr,
            s.size,
            s.bytes.len(),
            s.prot
        )?;
    }
    for (addr, prot) in [
        (data_bindings.guard, "RL_ORBIS_PROT_READ"),
        (
            data_bindings.progname,
            "RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE",
        ),
    ] {
        if let Some(addr) = addr {
            writeln!(
                c,
                "    {{ {addr:#x}ull, {PAGE:#x}ull, NULL, 0ull, {prot} }},"
            )?;
        }
    }
    c.push_str("};\n");
    if !data_bindings.missing.is_empty() {
        c.push_str("static const rl_orbis_missing_data missing_data[] = {\n");
        for (addr, size, name) in &data_bindings.missing {
            let message = format!("orbis-data: unresolved data import {name}\n");
            writeln!(
                c,
                "    {{ {addr:#x}ull, {size:#x}ull, {}, {}u }},",
                c_string(&message),
                message.len()
            )?;
        }
        c.push_str("};\n");
    }
    metadata::emit(&mut c, programs)?;
    let bound = if imports.is_empty() {
        "NULL"
    } else {
        c.push_str("static const rl_orbis_import imports[] = {\n");
        for imp in imports {
            writeln!(
                c,
                "    {{ {:#x}ull, {:#x}ull, {}, {} }},",
                imp.slot,
                imp.nid.nid,
                optional(imp.library.as_deref()),
                optional(imp.module.as_deref())
            )?;
        }
        c.push_str("};\n");
        "imports"
    };
    let dual = units.len() > 1 && units[0] == "native";
    let select = if dual && prefer_native {
        "    int direct = 1;\n"
    } else if dual {
        c.push_str("#include <stdlib.h>\n");
        "    const char *mode = getenv(\"RELIFT_CPU_EXEC\");\n    int direct = mode && strcmp(mode, \"native\") == 0;\n"
    } else {
        ""
    };
    let table = if units.is_empty() {
        "units, .whole_image = true"
    } else if dual {
        "units + 1, .native_unit = direct ? units[0] : NULL"
    } else {
        "units"
    };
    let bindings = shaders.emit(&mut c)?;
    tls.declarations(&mut c)?;
    let companion_count = if p.ps5 {
        companions::emit(&mut c, programs, &launch.unavailable_companions, tls)?
    } else {
        0
    };
    c.push_str("#include <relift/ports.h>\n");
    c.push_str(&relift_input::declarations_c(
        "rl_orbis_ports",
        controller_ports(p.ps5)?.ports(),
    ));
    c.push_str(
        r#"#include <relift/settings.h>
int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--relift-info") == 0)
        return rl_finish_main(relift_info_main());
    if (!rl_ports_declare(rl_orbis_ports, rl_orbis_ports_count))
        return rl_finish_main(1);
    rl_settings_args(argc, argv);
"#,
    );
    c.push_str(select);
    c.push_str(
        r#"    const rl_orbis_program program = {
"#,
    );
    if let Some(addr) = data_bindings.guard {
        writeln!(c, "        .stack_guard = {addr:#x}ull,")?;
    }
    if let Some(addr) = data_bindings.progname {
        writeln!(c, "        .progname = {addr:#x}ull,")?;
    }
    if !data_bindings.missing.is_empty() {
        writeln!(
            c,
            "        .missing_data = missing_data, .missing_data_count = {},",
            data_bindings.missing.len()
        )?;
    }
    tls.initializer(&mut c)?;
    if let Some(s) = p.elf.segment(elf::PT_SCE_PROCPARAM) {
        writeln!(
            c,
            "        .proc_param = {:#x}ull,",
            s.vaddr
                .checked_add(p.bias)
                .ok_or("invalid process parameter address")?
        )?;
    }
    writeln!(
        c,
        r#"        .name = {}, .app0 = {},
        .segments = segments, .segment_count = {}, .entry = {:#x}ull,
        .images = orbis_images, .image_count = {},
        .imports = {bound}, .import_count = {},
        .units = {table}, .unit_count = {}, .code_lo = {lo:#x}ull, .code_hi = {hi:#x}ull,
        .argc = argc, .argv = (const char *const *)argv,
        .gfx10 = {},
        {bindings}
    }};"#,
        c_string(&launch.title),
        optional(launch.app.as_deref()),
        segs.len()
            + usize::from(data_bindings.guard.is_some())
            + usize::from(data_bindings.progname.is_some()),
        p.entry(),
        programs.len(),
        imports.len(),
        if dual { 1 } else { units.len() },
        p.ps5
    )?;
    if let Some(memory::Parameters {
        flexible_bytes,
        extended,
    }) = launch.package.memory
    {
        writeln!(
            c,
            "    int memory_error = rl_orbis_set_memory_parameters({flexible_bytes}ull, {extended});"
        )?;
        c.push_str(
            r#"    if (memory_error != 0) {
        fprintf(stderr, "orbis: invalid PS5 package memory parameters (%d)\n", memory_error);
        return rl_finish_main(1);
    }
"#,
        );
    }
    if app_param_count != 0 {
        writeln!(
            c,
            "    if (!rl_orbis_app_content_set_params(app_params, {app_param_count}))\n        return rl_finish_main(1);"
        )?;
    }
    if let Some(mount) = &launch.download {
        writeln!(
            c,
            "    rl_orbis_download_mount_configure({}, {}ull);",
            c_string(&mount.title_id),
            mount.declared_size
        )?;
    }
    if p.ps5 {
        let rows = if companion_count == 0 {
            "NULL"
        } else {
            "orbis_companions"
        };
        write!(
            c,
            "    return rl_finish_main(rl_orbis_run_with_companions(&program, {rows}, {companion_count}));\n}}"
        )?;
    } else {
        c.push_str("    return rl_finish_main(rl_orbis_run(&program));\n}");
    }

    Ok(c)
}
