//! The Windows stage: `relift import` of an x86-64 PE program (its `.exe`
//! and the DLLs it ships beside it), `relift build` of host PE images of the
//! same names and layout ([`relift_windows::image`]), and `relift run`,
//! which runs them as any Windows program runs: natively on Windows, under
//! Wine elsewhere. Design: `.work/design/windows-guest.md`.
//!
//! The build always targets Windows (x86-64, MinGW ABI) with `zig cc`:
//! the lifted code, the reverse stubs, the program description and the
//! runtime's Windows layer are linked into a host part at the guest's base
//! plus its image size, then merged with the guest image.

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use relift_objfile::pe::{self, Pe};
use relift_windows::program::Image;
use relift_windows::{image, lift, table};

use crate::guests::Built;
use crate::import::BoxError;
use crate::settings::Settings;
use crate::ui::Ui;
use relift_progress::{Line, Paint, duration, noun};

/// The file listing the imported modules, in the import directory.
const MODULES_FILE: &str = "modules.txt";

/// The callback table: which system functions take guest functions, where.
const CALLBACKS: &str = include_str!("../../runtime/guests/windows/callbacks.txt");

/// The Win32 part of the callback table, generated from the metadata.
const WIN32_CALLBACKS: &str = include_str!("../../runtime/guests/windows/gen/win32-callbacks.txt");

/// The runtime files of `relift_win.dll`, below the runtime root.
const RUNTIME: [&str; 30] = [
    "cpus/x64/rtcode.c",
    "core/rtcode.c",
    "cpus/x64/x64.c",
    "cpus/x64/strings.c",
    "cpus/x86/fp.c",
    "cpus/x64/cpuid.c",
    "core/ws_floor.c",
    "core/dispatch.c",
    "core/sync.c",
    "core/crash.c",
    "core/devload.c",
    "core/report.c",
    "core/desc.c",
    "core/log.c",
    "core/finish.c",
    "core/thread.c",
    "core/place.c",
    "core/sched.c",
    "core/fiber.c",
    "core/fiber_x86_64_win.S",
    "core/crash_win.c",
    "core/fault.c",
    "host/fault_access.c",
    "core/vm.c",
    "core/codewatch.c",
    "core/dirty.c",
    "guests/windows/start.c",
    "guests/windows/calls.c",
    "guests/windows/code.c",
    "guests/windows/thunk_x64.S",
];

/// The runtime DLL every lifted image imports.
pub const RUNTIME_DLL: &str = "relift_win.dll";

/// The compiler target of every Windows build.
const TARGET: &str = "x86_64-windows-gnu";

/// Whether `path` is an x86-64 PE image.
#[must_use]
pub fn is_input(path: &Path) -> bool {
    path.is_file()
        && std::fs::read(path).is_ok_and(|b| {
            pe::is_pe(&b) && Pe::parse(&b).is_ok_and(|p| p.machine == pe::MACHINE_AMD64)
        })
}

fn project_table() -> Option<toml::Table> {
    let t: toml::Table = std::fs::read_to_string("relift.toml").ok()?.parse().ok()?;
    t.get("game")?.as_table().cloned()
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// The DLLs the image named `name` in `dir` imports that are files in
/// `dir` (case-insensitively), transitively: the program's own DLLs.
fn own_dlls(dir: &Path, first: &Pe) -> Vec<(String, Vec<u8>)> {
    let files: BTreeMap<String, PathBuf> = std::fs::read_dir(dir)
        .map(|rd| {
            rd.flatten()
                .map(|e| (e.file_name().to_string_lossy().to_lowercase(), e.path()))
                .collect()
        })
        .unwrap_or_default();
    let mut out: Vec<(String, Vec<u8>)> = Vec::new();
    let mut todo: Vec<String> = first
        .imports()
        .iter()
        // coverage: windows/runtime ldr.delay
        .chain(first.delay_imports().iter())
        .map(|i| i.dll.to_lowercase())
        .collect();
    while let Some(dll) = todo.pop() {
        if out.iter().any(|(n, _)| n.to_lowercase() == dll) {
            continue;
        }
        let Some(path) = files.get(&dll) else {
            continue;
        };
        let Ok(bytes) = std::fs::read(path) else {
            continue;
        };
        let Ok(p) = Pe::parse(&bytes) else { continue };
        todo.extend(
            p.imports()
                .iter()
                .chain(p.delay_imports().iter())
                .map(|i| i.dll.to_lowercase()),
        );
        let name = path
            .file_name()
            .map_or(dll.clone(), |n| n.to_string_lossy().into_owned());
        out.push((name, bytes));
    }
    out
}

fn image_pins<'a>(
    game: Option<&toml::Table>,
    mut files: impl Iterator<Item = (&'a str, &'a [u8])>,
) -> Result<(String, String), BoxError> {
    use sha2::{Digest, Sha256};
    let primary = files.next().ok_or("the import lists no program")?;
    let program = relift_switch_formats::hex(&Sha256::digest(primary.1));
    let mut hash = Sha256::new();
    for (name, bytes) in std::iter::once(primary).chain(files) {
        hash.update((name.len() as u64).to_le_bytes());
        hash.update(name.as_bytes());
        hash.update((bytes.len() as u64).to_le_bytes());
        hash.update(bytes);
    }
    let import = relift_switch_formats::hex(&hash.finalize());
    for (key, actual) in [("program_sha256", &program), ("import_sha256", &import)] {
        if let Some(pin) = game.and_then(|g| g.get(key))
            && !pin
                .as_str()
                .is_some_and(|expected| expected.eq_ignore_ascii_case(actual))
        {
            return Err(format!("Windows import does not match game.{key}").into());
        }
    }
    Ok((program, import))
}

/// `relift import` of the program whose `.exe` is at `path`.
///
/// # Errors
///
/// The file is not an x86-64 PE image or the import cannot be written.
pub fn import(settings: &Settings, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let bytes = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let name = path
        .file_name()
        .and_then(|s| s.to_str())
        .ok_or("the program has no file name")?
        .to_string();
    let img = Image::parse(&name, bytes.clone())?;
    let dir = path.parent().unwrap_or(Path::new("."));
    let dlls = own_dlls(dir, &img.pe);
    let files = || {
        std::iter::once((name.as_str(), bytes.as_slice()))
            .chain(dlls.iter().map(|(n, b)| (n.as_str(), b.as_slice())))
    };
    let (program_sha, import_sha) = image_pins(project_table().as_ref(), files())?;
    let out = crate::import::import_dir(settings, Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    let mut list = String::new();
    for (n, b) in files() {
        relift_cache::write_if_changed(&out.join(n), b)?;
        let _ = writeln!(list, "{n}");
    }
    relift_cache::write_if_changed(&out.join(MODULES_FILE), list.as_bytes())?;
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"windows\"\ntitle = {}\nimport_dir = {}\nprogram_sha256 = \"{program_sha}\"\nimport_sha256 = \"{import_sha}\"\n\n[package]\nappimage = \"never\"\n",
        quote(name.trim_end_matches(".exe")),
        quote(&out.display().to_string()),
    );
    let wrote = crate::projectfile::write_stub(Path::new(crate::projectfile::FILE), &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {name} (x86-64 Windows, {} own DLLs), into {}{}, {}",
        dlls.len(),
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

fn project_images() -> Result<(String, Vec<Image>), BoxError> {
    let g = project_table().ok_or("relift.toml has no [game]")?;
    let dir = crate::cli::originals()
        .get("game.import_dir")
        .cloned()
        .or_else(|| g.get("import_dir")?.as_str().map(PathBuf::from))
        .ok_or("relift.toml has no game.import_dir")?;
    read_images(&dir, &g)
}

fn read_images(dir: &Path, g: &toml::Table) -> Result<(String, Vec<Image>), BoxError> {
    let title = g
        .get("title")
        .and_then(|v| v.as_str())
        .unwrap_or("program")
        .to_string();
    let list = std::fs::read_to_string(dir.join(MODULES_FILE))
        .map_err(|e| format!("{}: {e}; run relift import again", dir.display()))?;
    let mut images = Vec::new();
    for n in list.lines().filter(|l| !l.is_empty()) {
        let b = std::fs::read(dir.join(n)).map_err(|e| format!("{n}: {e}"))?;
        images.push(Image::parse(n, b)?);
    }
    image_pins(
        Some(g),
        images
            .iter()
            .map(|image| (image.name.as_str(), image.file.as_slice())),
    )?;
    Ok((title, images))
}

struct Tools {
    zig: PathBuf,
    ninja: Option<PathBuf>,
}

/// Writes a ninja file compiling `compile` (C and assembly, each with its
/// flags) and linking the objects with `link` into `exe`, then runs it.
/// The build of one image: a compile per source into `dir/obj`, then one
/// link, through the build every guest shares (`relift-build`), so the link
/// reads its objects from a response file and a failure reports the end of
/// the tool's output.
fn plan(
    dir: &Path,
    zig: String,
    compile: &[(PathBuf, Vec<String>)],
    link: &[String],
    exe: &Path,
) -> relift_build::Plan {
    let compiles = compile
        .iter()
        .enumerate()
        .map(|(i, (src, flags))| {
            let stem = src
                .file_name()
                .map_or("x".into(), |s| s.to_string_lossy().into_owned());
            relift_build::Compile {
                src: src.clone(),
                obj: dir.join("obj").join(format!("{i:05}-{stem}.o")),
                flags: flags.clone(),
                pool: None,
                stage: 0,
            }
        })
        .collect();
    relift_build::Plan {
        cc: vec![zig, "cc".into(), "-target".into(), TARGET.into()],
        asm: None,
        compiles,
        output: exe.to_path_buf(),
        link_flags: link.to_vec(),
        link_inputs: vec![],
        pools: Vec::new(),
        root: None,
    }
}

fn ninja(
    dir: &Path,
    tools: &Tools,
    compile: &[(PathBuf, Vec<String>)],
    link: &[String],
    exe: &Path,
    archive: &Path,
) -> Result<(), BoxError> {
    let mut p = plan(
        dir,
        relift_build::compiler_path(&tools.zig)?,
        compile,
        link,
        exe,
    );
    p.link_inputs.push(archive.to_path_buf());
    let jobs = u32::try_from(relift_proc::workers::jobs()).unwrap_or(u32::MAX);
    let archived = p.compiles.iter().map(|c| c.obj.clone()).collect();
    let options = relift_build::BuildOptions {
        env: &[],
        archived: Some(&archived),
    };
    relift_build::build_with_env(&p, dir, tools.ninja.as_deref(), jobs, options, &mut |_| {})
        .map_err(|e| format!("the Windows build of {} failed: {e}", exe.display()).into())
}

/// Compiler flags of the runtime and of lifted code.
struct Flags {
    runtime: Vec<String>,
    lifted: Vec<String>,
    glue: Vec<String>,
}

fn flags(rt: &Path, release: bool) -> Flags {
    let opt = if release { "-O2" } else { "-O1" };
    let inc = |p: &str| format!("-I{}", rt.join(p).display());
    let common = [opt, "-ffp-contract=off", "-fno-sanitize=undefined"];
    let runtime_inc = [
        "core/include",
        "core",
        "cpus/x64/include",
        "cpus/x64",
        "cpus/x86/include",
        "cpus/x86",
        "guests/windows",
    ];
    let runtime: Vec<String> = ["-std=gnu11", "-g", "-DRL_BUILDING_RUNTIME"]
        .iter()
        .chain(common.iter())
        .map(|s| s.to_string())
        .chain(runtime_inc.iter().map(|p| inc(p)))
        .collect();
    let glue: Vec<String> = ["-std=gnu11", "-g"]
        .iter()
        .chain(common.iter())
        .map(|s| s.to_string())
        .chain(runtime_inc.iter().map(|p| inc(p)))
        .collect();
    let lifted_opt = if release { "-O2" } else { "-O0" };
    let lifted_common = [lifted_opt, "-ffp-contract=off", "-fno-sanitize=undefined"];
    let lifted: Vec<String> = ["-std=c11", "-gline-tables-only"]
        .iter()
        .chain(lifted_common.iter())
        .map(|s| s.to_string())
        .chain(["core/include", "cpus/x64/include"].iter().map(|p| inc(p)))
        .chain([
            "-include".into(),
            rt.join("guests/windows/guard.h").display().to_string(),
        ])
        .collect();
    Flags {
        runtime,
        lifted,
        glue,
    }
}

/// The x86-64 lifted-code header, below the runtime root.
const X64_ABI: &str = "cpus/x64/include/relift/x64/abi.h";

/// A linker directive exporting every floating-point function the
/// x86-64 header declares (`rl_x86_*`, defined in `cpus/x86/fp.c` without
/// the runtime's export attribute), so lifted images can call them in the
/// runtime DLL.
fn fp_exports(abi: &str) -> String {
    let mut names: Vec<&str> = abi
        .lines()
        .filter_map(|l| {
            let at = l.find("rl_x86_")?;
            let rest = &l[at..];
            let end = rest.find('(')?;
            let name = &rest[..end];
            name.bytes()
                .all(|c| c.is_ascii_alphanumeric() || c == b'_')
                .then_some(name)
        })
        .collect();
    names.sort_unstable();
    names.dedup();
    let mut s = String::from("    .section .drectve\n");
    for n in names {
        let _ = writeln!(s, "    .ascii \" -export:{n}\"");
    }
    s
}

/// Builds `relift_win.dll` and its import library in `dir`.
fn build_runtime(
    settings: &Settings,
    dir: &Path,
    tools: &Tools,
    rt: &Path,
    f: &Flags,
    funcs: &[table::Func],
) -> Result<(PathBuf, PathBuf), BoxError> {
    std::fs::create_dir_all(dir)?;
    let cb = dir.join("callbacks.c");
    relift_cache::write_if_changed(&cb, table::callbacks_c(funcs).as_bytes())?;
    let mut compile: Vec<(PathBuf, Vec<String>)> = RUNTIME
        .iter()
        .map(|p| (rt.join(p), f.runtime.clone()))
        .collect();
    compile.push((cb, f.runtime.clone()));
    let abi = std::fs::read_to_string(rt.join(X64_ABI))?;
    let exports = dir.join("exports.S");
    relift_cache::write_if_changed(&exports, fp_exports(&abi).as_bytes())?;
    compile.push((exports, f.runtime.clone()));
    let glue = dir.join("rtcode-glue.c");
    let source = relift_rtcode::glue::c_glue(&relift_cpu_x86::X64::WIN64, &[]);
    relift_cache::write_if_changed(&glue, source.as_bytes())?;
    compile.push((glue, f.runtime.clone()));
    let triple = Some("x86_64-pc-windows-gnullvm");
    let engine = crate::rtcode::library(settings, rt, triple, "x64-win")?;
    let dll = dir.join(RUNTIME_DLL);
    let lib = dir.join("librelift_win.a");
    let mut link = vec![
        "-shared".to_string(),
        format!("-Wl,--out-implib,{}", lib.display()),
        engine.display().to_string(),
    ];
    link.extend(crate::xlate::system_libs(triple));
    ninja(dir, tools, &compile, &link, &dll, &engine)?;
    Ok((dll, lib))
}

/// One image built: the merged image and its size in memory.
struct Part {
    merged: Vec<u8>,
    size: u64,
}

/// Builds the host part of image `index` in `dir` and merges it with the
/// guest image; `program` is the program's guest address range.
fn build_part(
    dir: &Path,
    tools: &Tools,
    f: &Flags,
    img: &Image,
    (units, lifted_files, escaping): (&[String], &[PathBuf], &std::collections::BTreeSet<u64>),
    program: (u64, u64),
    (id, implib): ([u8; 32], &Path),
) -> Result<Part, BoxError> {
    let stubs: Vec<u64> = escaping.iter().copied().collect();
    let mut lands: Vec<u64> = relift_windows::program::scope_targets(img)
        .into_iter()
        .map(|(_, va)| va)
        .collect();
    lands.sort_unstable();
    lands.dedup();
    let stubs_s = dir.join("stubs.S");
    relift_cache::write_if_changed(&stubs_s, table::stubs_asm(&stubs, &lands).as_bytes())?;
    let module_c = dir.join("module.c");
    relift_cache::write_if_changed(
        &module_c,
        table::module_c(img, units, &stubs, program, id).as_bytes(),
    )?;
    let mut compile: Vec<(PathBuf, Vec<String>)> = lifted_files
        .iter()
        .map(|p| (p.clone(), f.lifted.clone()))
        .collect();
    compile.push((stubs_s, f.glue.clone()));
    compile.push((module_c, f.glue.clone()));
    let hb = image::host_base(&img.pe);
    let host = dir.join("host.dll");
    let link = vec![
        "-shared".to_string(),
        "-nostdlib".into(),
        "-rtlib=compiler-rt".into(),
        format!("-Wl,--image-base={hb:#x}"),
        "-Wl,--entry=rl_win_stubs".into(),
        implib.display().to_string(),
    ];
    ninja(dir, tools, &compile, &link, &host, implib)?;
    let host_bytes = std::fs::read(&host)?;
    let host_pe = Pe::parse(&host_bytes).map_err(|e| format!("{}: {e}", host.display()))?;
    let stub_sec = host_pe
        .sections
        .iter()
        .find(|s| s.name == table::STUB_SECTION)
        .ok_or("the host part has no stub section")?;
    let first = host_pe.image_base + u64::from(stub_sec.rva);
    let map: BTreeMap<u64, u64> = stubs
        .iter()
        .enumerate()
        .map(|(i, g)| (*g, first + i as u64 * table::STUB_BYTES))
        .collect();
    let land_first = first + stubs.len() as u64 * table::STUB_BYTES;
    let land_map: BTreeMap<u64, u64> = lands
        .iter()
        .enumerate()
        .map(|(i, g)| (*g, land_first + i as u64 * table::STUB_BYTES))
        .collect();
    let desc = export_va(&host_pe, table::DESC_SYMBOL)
        .ok_or("the host part does not export its description")?;
    let merged = image::merge(&image::Merge {
        guest: &img.pe,
        image: img,
        host: &host_pe,
        stubs: &map,
        lands: &land_map,
        desc,
    })?;
    let size = Pe::parse(&merged)
        .map_err(|e| format!("the merged {}: {e}", img.name))?
        .size_of_image;
    Ok(Part {
        merged,
        size: u64::from(size),
    })
}

/// The VA of the host part's export `name`.
fn export_va(pe: &Pe, name: &str) -> Option<u64> {
    pe.exports()
        .1
        .iter()
        .find(|e| e.name.as_deref() == Some(name))
        .map(|e| pe.image_base + u64::from(e.rva))
}

pub(crate) fn discover_pe(
    ui: &mut Ui,
    row: usize,
    work: impl FnOnce(&mut dyn FnMut(usize, relift_analyze::Progress)) -> lift::Lifted,
) -> lift::Lifted {
    crate::ui::discover(ui, row, "analyze", "", |send| {
        let mut visits = 0;
        work(&mut |pass, event| {
            let (note, first) = match event {
                relift_analyze::Progress::Found { explored, entries } => {
                    visits += 1;
                    (format!("pass {pass}, {entries} known"), explored == 1)
                }
                relift_analyze::Progress::Lifted { done, .. } => {
                    (format!("pass {pass}, {done} lifted"), false)
                }
            };
            let unit = if visits == 1 {
                "entry visit"
            } else {
                "entry visits"
            };
            let update = crate::ui::Discovery::new(visits, unit).note(note);
            send(if first { update.milestone() } else { update });
        })
    })
}

/// `relift build` of the project in the working directory.
///
/// # Errors
///
/// No import, an image that does not read, a failed compile or link, or
/// an image the writer cannot merge.
pub fn build(settings: &Settings, release: bool, ui: &mut Ui) -> Result<Built, BoxError> {
    let (title, mut images) = project_images()?;
    let (_, out) = crate::build::project_out(settings)?;
    let out = out.with_file_name("windows-x64");
    std::fs::create_dir_all(&out)?;
    ui.title(&format!(
        "relift build: {title} ({} KiB, windows-x64)",
        images.iter().map(|i| i.file.len()).sum::<usize>() / 1024
    ));
    let mut all = Vec::new();
    for img in &images {
        all.extend_from_slice(img.name.as_bytes());
        all.push(0);
        all.extend_from_slice(&relift_switch_formats::sha256(&img.file));
    }
    let id = relift_switch_formats::sha256(&all);
    let rt = crate::build::runtime_dir(settings)?;
    let tools = Tools {
        zig: crate::build::tool(&settings.toolchain.zig, "zig")
            .ok_or("the Windows guest builds with zig cc; configure Zig or install it")?,
        ninja: crate::build::tool(&settings.toolchain.ninja, "ninja"),
    };
    let f = flags(&rt, release);
    let funcs = table::parse_callbacks(&format!("{CALLBACKS}\n{WIN32_CALLBACKS}"))?;
    let (dll, implib) = build_runtime(settings, &out.join("rt"), &tools, &rt, &f, &funcs)?;
    let (mut functions, mut instructions, mut unlifted, mut stubs) = (0, 0, 0, 0);
    let mut parts: Vec<(Vec<String>, Vec<PathBuf>, std::collections::BTreeSet<u64>)> = Vec::new();
    let mut next = images[0].base();
    let mut built: Vec<Part> = Vec::new();
    let rows: Vec<_> = images.iter().map(|image| ui.row(&image.name)).collect();
    for (i, row) in rows.into_iter().enumerate() {
        if i > 0 {
            images[i].rebase(next)?;
        }
        let dir = out.join("m").join(i.to_string());
        let cdir = dir.join("c");
        std::fs::create_dir_all(&cdir)?;
        let failed = std::sync::Mutex::new(None::<String>);
        let write = |_: usize, file: relift_emit::File| {
            let wrote =
                relift_cache::write_if_changed(&cdir.join(&file.name), file.text.as_bytes());
            if let Err(e) = wrote {
                failed
                    .lock()
                    .unwrap_or_else(std::sync::PoisonError::into_inner)
                    .get_or_insert_with(|| format!("{}: {e}", cdir.join(&file.name).display()));
            }
        };
        let l = discover_pe(ui, row, |on| {
            let ordered = crate::cross::weakly_ordered(Some(TARGET));
            lift::lift_module_with(&images[i], i, id, &write, ordered, on)
        });
        if let Some(e) = failed
            .into_inner()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
        {
            return Err(e.into());
        }
        relift_cache::write_if_changed(
            &cdir.join(relift_emit::PRELUDE_NAME),
            relift_emit::PRELUDE.as_bytes(),
        )?;
        let files: Vec<PathBuf> = l
            .files
            .iter()
            .filter(|n| n.ends_with(".c"))
            .map(|n| cdir.join(n))
            .collect();
        ui.done(row, Line::new().text(noun(l.functions as u64, "function")));
        functions += l.functions;
        instructions += l.instructions;
        unlifted += l.unlifted.len();
        stubs += l.escaping.len();
        if !l.data_fragments.is_empty() {
            let list: Vec<String> = l
                .data_fragments
                .iter()
                .take(8)
                .map(|a| format!("{a:#x}"))
                .collect();
            ui.note(&Line::new().text(format!(
                "{}: {} chained .pdata fragments no function reaches hold data (jump tables inside their function), not lifted: {}{}",
                images[i].name,
                l.data_fragments.len(),
                list.join(" "),
                if l.data_fragments.len() > 8 { " ..." } else { "" }
            )));
        }
        if !l.uncovered_fragments.is_empty() {
            let list: Vec<String> = l
                .uncovered_fragments
                .iter()
                .take(8)
                .map(|a| format!("{a:#x}"))
                .collect();
            ui.note(&Line::new().text(format!(
                "{}: {} chained .pdata fragments no function reaches, lifted as functions of their own: {}{}",
                images[i].name,
                l.uncovered_fragments.len(),
                list.join(" "),
                if l.uncovered_fragments.len() > 8 { " ..." } else { "" }
            )));
        }
        let units = vec![lift::unit_symbol(i)];
        let range = (
            images[i].base(),
            images[i].base() + u64::from(images[i].pe.size_of_image),
        );
        let part = build_part(
            &dir,
            &tools,
            &f,
            &images[i],
            (&units, &files, &l.escaping),
            range,
            (id, &implib),
        )?;
        next = (images[i].base() + part.size).div_ceil(0x1_0000) * 0x1_0000;
        built.push(part);
        parts.push((units, files, l.escaping));
    }
    if images.len() > 1 {
        let last = images
            .last()
            .map_or(0, |l| l.base() + u64::from(l.pe.size_of_image));
        let range = (images[0].base(), last);
        for (i, (units, files, escaping)) in parts.iter().enumerate() {
            let dir = out.join("m").join(i.to_string());
            built[i] = build_part(
                &dir,
                &tools,
                &f,
                &images[i],
                (units, files, escaping),
                range,
                (id, &implib),
            )?;
        }
    }
    let bin = out.join("bin");
    std::fs::create_dir_all(&bin)?;
    for (img, part) in images.iter().zip(&built) {
        relift_cache::write_if_changed(&bin.join(&img.name), &part.merged)?;
    }
    relift_cache::write_if_changed(&bin.join(RUNTIME_DLL), &std::fs::read(&dll)?)?;
    if release {
        crate::runtime_notices::stage_dir(&bin.join("licenses"))?;
    }
    let exe = bin.join(&images[0].name);
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {} functions, {} instructions lifted, {unlifted} not lifted, {}, {} in all",
        functions,
        instructions,
        noun(stubs as u64, "reverse stub"),
        duration(ui.elapsed())
    )));
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title,
        cross: None,
        screenfx_llvm: false,
    })
}

/// `relift run`: builds, then runs the program with `args`, under Wine on a
/// host that is not Windows. Returns the program's exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(settings: &Settings, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(settings, false, ui)?;
    let status = if cfg!(windows) {
        relift_proc::command(&built.exe).args(args).status()?
    } else {
        relift_proc::command("wine")
            .arg(&built.exe)
            .args(args)
            .status()?
    };
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cached_windows_images_require_the_program_pin() {
        check_cached_pin("program_sha256");
    }

    #[test]
    fn cached_windows_images_require_the_module_pin() {
        check_cached_pin("import_sha256");
    }

    fn check_cached_pin(pin: &str) {
        let dir = std::env::temp_dir().join(format!("relift-win-{pin}-{}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        let mut exe = vec![0u8; 512];
        exe[..2].copy_from_slice(b"MZ");
        exe[0x3c] = 0x80;
        exe[0x80..0x84].copy_from_slice(b"PE\0\0");
        exe[0x84..0x86].copy_from_slice(&pe::MACHINE_AMD64.to_le_bytes());
        exe[0x94] = 240;
        exe[0x98..0x9a].copy_from_slice(&0x20bu16.to_le_bytes());
        exe[0xd4..0xd8].copy_from_slice(&512u32.to_le_bytes());
        let sha = relift_stage::sha256_hex(&exe);
        let mut bytes = Vec::new();
        for name in ["app.exe", "lib.dll"] {
            bytes.extend_from_slice(&(name.len() as u64).to_le_bytes());
            bytes.extend_from_slice(name.as_bytes());
            bytes.extend_from_slice(&(exe.len() as u64).to_le_bytes());
            bytes.extend_from_slice(&exe);
        }
        let import = relift_stage::sha256_hex(&bytes);
        let g: toml::Table = format!(
            "program_sha256='{}'\nimport_sha256='{import}'",
            sha.to_uppercase()
        )
        .parse()
        .unwrap();
        relift_cache::write_if_changed(&dir.join(MODULES_FILE), b"app.exe\nlib.dll\n").unwrap();
        relift_cache::write_if_changed(&dir.join("app.exe"), &exe).unwrap();
        relift_cache::write_if_changed(&dir.join("lib.dll"), &exe).unwrap();
        assert_eq!(read_images(&dir, &g).unwrap().1.len(), 2);
        exe.push(1);
        relift_cache::write_if_changed(
            &dir.join(if pin == "program_sha256" {
                "app.exe"
            } else {
                "lib.dll"
            }),
            &exe,
        )
        .unwrap();
        let result = read_images(&dir, &g);
        std::fs::remove_dir_all(dir).unwrap();
        assert!(result.is_err_and(|e| e.to_string().contains(pin)));
    }

    fn runtime_root() -> PathBuf {
        Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime")
    }

    /// Every `rl_x86_*` function the x86-64 header declares, and every
    /// function the core runtime's start-up path calls, is defined in a
    /// file of the Windows runtime DLL.
    /// The link takes its objects from a response file, never the command
    /// line: Unity's Mono is 3524 objects, a 419 KB link line that the
    /// kernel refuses to spawn. The compile lines keep their earlier text, so
    /// objects built before stay built.
    #[test]
    fn the_link_reads_its_objects_from_a_response_file() {
        let dir = Path::new("/b");
        let flags = vec!["-std=c11".to_string(), "-O2".into(), "-I/r/include".into()];
        let srcs: Vec<(PathBuf, Vec<String>)> = (0..4000)
            .map(|i| (PathBuf::from(format!("/c/shard{i:05}.c")), flags.clone()))
            .collect();
        let p = plan(dir, "/zig".into(), &srcs, &[], Path::new("/b/x.dll"));
        let t = relift_build::ninja_file(&p, dir);
        assert!(
            t.contains("rule link\n  command = $cc @$out.rsp -o $out $libs\n  rspfile = $out.rsp\n  rspfile_content = $in\n"),
            "{}",
            &t[..t.len().min(800)]
        );
        assert!(
            t.contains("cc = /zig cc -target x86_64-windows-gnu\n"),
            "{}",
            &t[..t.len().min(400)]
        );
        assert!(t.contains("command = $cc $flags -MD -MF $out.d -c $in -o $out\n"));
        assert!(t.contains(
            "build /b/obj/00000-shard00000.c.o: cc /c/shard00000.c\n  flags = -std=c11 -O2 -I/r/include\n"
        ));
        assert!(t.contains("build /b/x.dll: link /b/obj/00000-shard00000.c.o"));
    }

    #[test]
    fn windows_runtime_defines_what_lifted_code_and_the_core_call() {
        let root = runtime_root();
        let abi = std::fs::read_to_string(root.join(X64_ABI)).unwrap();
        let mut text = String::new();
        for f in RUNTIME {
            if let Ok(t) = std::fs::read_to_string(root.join(f)) {
                text.push_str(&t);
            }
            if let Some(inner) = std::fs::read_to_string(root.join(f)).ok().and_then(|t| {
                t.lines()
                    .find_map(|l| l.strip_prefix("#include \"../x86/").map(str::to_string))
            }) {
                let inner = inner.trim_end_matches('"');
                text.push_str(&std::fs::read_to_string(root.join("cpus/x86").join(inner)).unwrap());
            }
        }
        for name in ["rl_x86_cpuid", "rl_x86_rdtsc", "rl_ws_floor_start"] {
            assert!(
                text.contains(&format!("{name}(")),
                "{name} is in no runtime file"
            );
        }
        for line in abi.lines() {
            if let Some(at) = line.find("RL_RUNTIME_API")
                && let Some(n) = line[at..].find("rl_x86_")
            {
                let rest = &line[at + n..];
                let name = &rest[..rest.find('(').unwrap_or(0)];
                if !name.is_empty() {
                    assert!(
                        text.contains(&format!("{name}(")),
                        "{name} is declared but defined nowhere"
                    );
                }
            }
        }
    }
}
