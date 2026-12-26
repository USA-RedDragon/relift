//! The original Xbox stage: `relift import` of an XBE, `relift build` of a
//! native program from it, and `relift run`.
//!
//! The import parses the XBE (`relift-xbox`), copies it into the project's
//! import directory and writes `relift.toml` with `guest = "xbox"` and the
//! title of its certificate. The build discovers and lifts the title with
//! the CPL0 x86 frontend (x86-TSO ordered on a weakly ordered host), writes
//! what did not lift to `unlifted.txt`, and links it with the runtime's
//! core, IA-32 and Xbox layers; the program's `main` hands the image to
//! `rl_xbox_main`, which binds the kernel thunks, sets up the first thread
//! (stack, TLS, KPCR at FS) and calls the entry. The program has no window
//! yet: DbgPrint goes to stdout, and a title that draws stops where it
//! first touches the GPU.

use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, Entry, Layers, Package, Stage, Toolkit, Ui};
use relift_xbox::Program;

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "xbox",
    label: "Xbox",
    input: "an XBE",
    dev_build: true,
    package: Package::Never,
    sysroot: false,
    commands: false,
    companion: false,
    is_input,
    import: |tk, p, _, ui| import(tk, p, ui),
    build: |tk, mods, release, ui| {
        if !mods.is_empty() {
            return Err("mods are not supported for Xbox titles yet".into());
        }
        build(tk, release, ui)
    },
    run,
    check_original: None,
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

const XBE: &str = "default.xbe";

const LAYERS: [&str; 3] = ["core", "cpus/x86", "guests/xbox"];

const INCLUDE: &[&str] = &[
    "core/include",
    "core",
    "cpus/x86/include",
    "cpus/x86",
    "guests/xbox",
    "guests/xbox/mbedtls_cfg",
    "third_party/mbedtls/include",
];

const XBOX_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    files: &[
        "third_party/mbedtls/library/sha1.c",
        "third_party/mbedtls/library/platform_util.c",
    ],
    lifted_inc: INCLUDE,
    rt_inc: INCLUDE,
    lifted_opt: "-O1",
    cache: "xbox-runtime",
    cx16: false,
    ..Layers::BASE
};

/// Whether `path` is an XBE: the `XBEH` magic, and the whole file parses.
#[must_use]
pub fn is_input(path: &Path) -> bool {
    relift_stage::header::<4>(path).is_some_and(|(h, _)| &h == b"XBEH")
        && std::fs::read(path).is_ok_and(|b| Program::parse(&b).is_ok())
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

fn title_of(p: &Program, path: &Path) -> String {
    let name = String::from_utf16_lossy(&p.xbe.certificate.title_name_raw);
    let name = name.trim_end_matches('\0').trim();
    if name.is_empty() {
        path.file_stem()
            .and_then(|s| s.to_str())
            .unwrap_or("Xbox")
            .to_string()
    } else {
        name.to_string()
    }
}

/// Imports an XBE into the working project: the file is copied into the
/// import folder and `relift.toml` records it with its title and hash.
///
/// # Errors
/// The input is not an XBE, or the project cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let bytes = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let p = Program::parse(&bytes).map_err(|e| format!("{}: {e}", path.display()))?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(XBE), &bytes)?;
    let sha = relift_stage::sha256_hex(&bytes);
    let title = title_of(&p, path);
    let text = format!(
        "# Written by relift import.\n\n[game]\nguest = \"xbox\"\ntitle = {}\nimport_dir = {}\nxbe_sha256 = \"{sha}\"\n",
        quote(&title),
        quote(&tk.import_dir_value(&out)?),
    );
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} (XBE, {} KiB, {} kernel imports), into {}{}, {}",
        bytes.len() / 1024,
        p.imports.len(),
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

/// The program file: the image as a blob and the main that hands it with
/// the title's layout to `rl_xbox_main`.
#[must_use]
pub fn program_c(p: &Program) -> String {
    let mut c = relift_guest::blob::blob_c("rl_xbox_image", "c/image.bin", &p.image);
    let (code_lo, code_hi) = p
        .code_ranges()
        .iter()
        .fold((u32::MAX, 0u32), |(lo, hi), &(a, n)| {
            (lo.min(a), hi.max(a.saturating_add(n)))
        });
    let tls = p.xbe.tls.as_ref();
    c.push_str(
        "#include <relift/finish.h>\n#include \"xbox.h\"\n\nextern const rl_unit rl_unit_xbox;\n\n",
    );
    let _ = write!(
        c,
        "int main(int argc, char **argv)\n{{\n    const rl_xbox_program p = {{\n        .unit = &rl_unit_xbox,\n        .image = rl_xbox_image,\n        .base = 0x{:08x}u,\n        .size = 0x{:08x}u,\n        .entry = 0x{:08x}u,\n        .thunks = 0x{:08x}u,\n        .stack_size = 0x{:08x}u,\n        .tls_start = 0x{:08x}u,\n        .tls_end = 0x{:08x}u,\n        .tls_zero = 0x{:08x}u,\n        .tls_index = 0x{:08x}u,\n        .code_lo = 0x{:08x}u,\n        .code_hi = 0x{:08x}u,\n    }};\n    return rl_finish_main(rl_xbox_main(&p, argc, argv));\n}}\n",
        p.base,
        p.image.len(),
        p.xbe.entry,
        p.xbe.thunks.addr,
        p.xbe.stack_size,
        tls.map_or(0, |t| t.raw_data_start),
        tls.map_or(0, |t| t.raw_data_end),
        tls.map_or(0, |t| t.zero_fill_size),
        tls.map_or(0, |t| t.index_addr),
        if code_lo == u32::MAX { 0 } else { code_lo },
        code_hi,
    );
    c
}

/// Lifts the imported XBE and builds it with the runtime's Xbox layer.
///
/// # Errors
/// The import is missing or changed, the build is for a host with no
/// console main, or the lift or compile failed.
pub fn build(tk: &mut dyn Toolkit, release: bool, ui: &mut Ui) -> Result<Built, BoxError> {
    let manifest = tk.merged(Path::new("relift.toml"))?;
    let game = manifest
        .get("game")
        .and_then(toml::Value::as_table)
        .ok_or("relift.toml has no [game]")?;
    let title = game
        .get("title")
        .and_then(toml::Value::as_str)
        .unwrap_or("Xbox")
        .to_string();
    if !matches!(tk.entry(), Entry::Main) {
        return Err(
            "the Xbox program has no window yet, so it builds for desktop hosts only".into(),
        );
    }
    let xbe = tk.import_dir_of(Some(game))?.join(XBE);
    let bytes = std::fs::read(&xbe)
        .map_err(|e| format!("{}: {e}; run relift import again", xbe.display()))?;
    if let Some(expected) = game.get("xbe_sha256").and_then(toml::Value::as_str)
        && relift_stage::sha256_hex(&bytes) != expected
    {
        return Err("cached XBE does not match relift.toml; run relift import again".into());
    }
    let p = Program::parse(&bytes).map_err(|e| format!("{}: {e}", xbe.display()))?;
    let (name, host_out) = tk.project_out()?;
    tk.prepare_cross(&name, 0)?;
    let out = match tk.cross_name() {
        Some(c) => host_out.with_file_name(c),
        None => host_out,
    };
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!("relift build: {name} ({title})"));
    let row = ui.row("code");
    ui.begin(row, "lift");
    let lifted = relift_xbox::lift_ordered(&p, tk.weakly_ordered());
    let udir = cdir.join("xbox");
    std::fs::create_dir_all(&udir)?;
    let mut files = Vec::new();
    for f in &lifted.output.files {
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
    let found = &lifted.found;
    let mut list = String::new();
    for u in &found.unlifted {
        let _ = writeln!(list, "{:08x}  {}", u.at, u.message);
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} functions, {} not lifted, {} kernel calls",
            noun(found.instructions as u64, "instruction"),
            found.analysis.functions.len(),
            found.unlifted.len(),
            found.kernel_calls.len()
        )),
    );
    relift_cache::write_if_changed(&cdir.join("image.bin"), &p.image)?;
    let entry = cdir.join("program.c");
    relift_cache::write_if_changed(&entry, program_c(&p).as_bytes())?;
    let mut info = tk.info();
    info.identity.platform = "xbox".into();
    info.identity.names.insert("default".into(), title.clone());
    info.identity.default_language = info.identity.first_language();
    tk.stamp(&mut info)?;
    let info_c = tk.write_info(&cdir, &info)?;
    let screenfx_llvm = tk.compile(
        (&out, &cdir),
        (&files, &[entry, info_c]),
        &XBOX_LAYERS,
        release,
        ui,
    )?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {}, {} instructions not lifted, {} in all",
        exe.display(),
        found.unlifted.len(),
        duration(ui.elapsed())
    )));
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title,
        screenfx_llvm,
    })
}

/// Builds and runs the program, forwarding the arguments after `--`.
///
/// # Errors
/// The build fails or the program cannot start.
pub fn run(tk: &mut dyn Toolkit, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, false, ui)?;
    let status = relift_proc::command(&built.exe).args(args).status()?;
    Ok(status.code().unwrap_or(128))
}
