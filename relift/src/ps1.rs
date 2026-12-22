//! PlayStation import and the native build of its PS-EXE entry point.

mod disc;

use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use relift_progress::{Line, Paint, duration};
use relift_ps1::program::{self, Exe};
use sha2::{Digest, Sha256};

use crate::cross;
use crate::gb::Built;
use crate::import::BoxError;
use crate::layers::{Layers, compile_layers};
use crate::settings::Settings;
use crate::ui::Ui;

const BOOT: &str = "boot.exe";
const HEADER: usize = 0x800;
const RAM: usize = 2 * 1024 * 1024;
const PS1_LAYERS: Layers = Layers {
    dirs: &["core", "cpus/r3000a", "guests/ps1", "guests/ps1/run"],
    lifted_inc: &[
        "core/include",
        "cpus/r3000a/include",
        "guests/ps1/run/include",
    ],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/r3000a/include",
        "cpus/r3000a",
        "guests/ps1",
        "guests/ps1/run",
        "guests/ps1/run/include",
    ],
    lifted_opt: "-O0",
    cache: "ps1-runtime",
    ..Layers::BASE
};

fn is_exe(path: &Path) -> bool {
    crate::guests::header::<8>(path).is_some_and(|(magic, _)| &magic == b"PS-X EXE")
}

/// Whether the input is a PS-EXE or a disc with a PlayStation boot entry.
#[must_use]
pub fn is_input(path: &Path) -> bool {
    is_exe(path) || crate::paths::canonical(path).is_ok_and(|p| disc::Boot::is_input(&p))
}

fn read_boot(path: &Path) -> Result<Vec<u8>, BoxError> {
    if path.metadata()?.len() > (HEADER + RAM) as u64 {
        return Err(format!("{}: PS-EXE exceeds PlayStation RAM", path.display()).into());
    }
    Ok(std::fs::read(path)?)
}

fn parse_boot(bytes: &[u8]) -> Result<Exe, BoxError> {
    let size = bytes
        .get(0x1c..0x20)
        .and_then(|b| b.try_into().ok())
        .map(u32::from_le_bytes);
    if size.is_none_or(|size| size as usize > RAM) {
        return Err("invalid PS-EXE text size".into());
    }
    let exe = Exe::parse(bytes).map_err(|e| format!("invalid PS-EXE: {e:?}"))?;
    let phys = (exe.addr & 0x1fff_ffff) as usize;
    if exe.addr % 4 != 0
        || exe.text.len() < 4
        || exe.text.len() % 4 != 0
        || phys + exe.text.len() > RAM
        || exe.addr.checked_add(exe.text.len() as u32 + 8).is_none()
        || exe.pc % 4 != 0
        || exe.pc.wrapping_sub(exe.addr) as usize >= exe.text.len()
    {
        return Err("PS-EXE entry or text is outside the loaded code or unaligned".into());
    }
    Ok(exe)
}

/// Imports a PlayStation executable into the working project.
///
/// # Errors
/// The executable is invalid, or the import directory or project file cannot be written.
pub fn import(settings: &Settings, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let (bytes, disc, disc_sha) = if is_exe(path) {
        (read_boot(path)?, None, None)
    } else {
        let source = crate::paths::canonical(path)?;
        let bytes = disc::Boot::open(&source)
            .and_then(disc::Boot::read)
            .map_err(|e| format!("{}: {e}", path.display()))?;
        let sha = disc::content_sha(&source).map_err(|e| format!("{}: {e}", path.display()))?;
        let source = source
            .into_os_string()
            .into_string()
            .map_err(|_| "disc path is not UTF-8")?;
        (bytes, Some(source), Some(sha))
    };
    let exe = parse_boot(&bytes).map_err(|e| format!("{}: {e}", path.display()))?;
    let boot = &bytes[..HEADER + exe.text.len()];
    let boot_sha = relift_switch_formats::hex(&relift_switch_formats::sha256(boot));
    let manifest = Path::new("relift.toml");
    let existing = if manifest.is_file() {
        crate::projectfile::merged(manifest)?
    } else {
        toml::Table::new()
    };
    let game = existing.get("game").and_then(toml::Value::as_table);
    if let Some(game) = game
        && (game.get("guest").and_then(toml::Value::as_str) != Some("ps1")
            || game.get("disc").and_then(toml::Value::as_str) != disc.as_deref())
    {
        return Err(
            "relift.toml describes a different input; import into a new project or update [game]"
                .into(),
        );
    }
    if let Some(game) = game {
        if let Some(expected) = game.get("disc_sha256").and_then(toml::Value::as_str)
            && Some(expected) != disc_sha.as_deref()
        {
            return Err("disc content differs from the relift.toml pin".into());
        }
        if let Some(expected) = game.get("program_sha256").and_then(toml::Value::as_str)
            && expected != boot_sha
        {
            return Err("PS-EXE content differs from the relift.toml pin".into());
        }
    }
    let out = crate::import::import_dir_of(settings, game)?;
    let title = path
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("PlayStation");
    let mut text = format!(
        "# Written by relift import.\n\n[game]\nguest = \"ps1\"\ntitle = {}\nimport_dir = {}\nprogram_sha256 = \"{boot_sha}\"\n",
        toml::Value::String(title.into()),
        toml::Value::String(crate::import::import_dir_value(settings, &out)?),
    );
    if let Some(path) = &disc {
        let _ = writeln!(text, "disc = {}", toml::Value::String(path.clone()));
    }
    if let Some(sha) = disc_sha {
        let _ = writeln!(text, "disc_sha256 = \"{sha}\"");
    }
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(BOOT), boot)?;
    crate::projectfile::write_stub(manifest, &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} (PS-EXE), into {}, {}",
        out.display(),
        duration(ui.elapsed())
    )));
    Ok(())
}

fn c_string(value: &str) -> String {
    let mut out = String::from("\"");
    for byte in value.bytes() {
        if matches!(byte, b' '..=b'~') && !matches!(byte, b'"' | b'\\' | b'?') {
            out.push(char::from(byte));
        } else {
            let _ = write!(out, "\\{byte:03o}");
        }
    }
    out.push('"');
    out
}

fn program_c(bytes: &[u8], title: &str, id: &str, disc: Option<&str>) -> String {
    let mut c = String::from(
        "#include \"ps1main.h\"\n\nextern const rl_unit rl_unit_ps1;\nstatic const rl_unit *const units[] = {&rl_unit_ps1};\nstatic const uint8_t boot[] = {\n",
    );
    for line in bytes.chunks(16) {
        for b in line {
            let _ = write!(c, "0x{b:02x},");
        }
        c.push('\n');
    }
    let _ = write!(
        c,
        "}};\nstatic const rl_ps1_program program = {{\n    .exe = boot, .exe_len = sizeof boot,\n    .units = units, .unit_count = sizeof units / sizeof units[0],\n    .title = {}, .id = {}, .disc_path = {},\n}};\nint main(int argc, char **argv) {{ return rl_ps1_main(&program, argc, argv); }}\n",
        c_string(title),
        c_string(id),
        disc.map_or_else(|| "NULL".into(), c_string),
    );
    c
}

/// Lifts and builds the imported PS-EXE for the native host.
///
/// # Errors
/// The project or runtime is unavailable, the program cannot be built, or cross compilation or mods were requested.
pub fn build(
    settings: &Settings,
    mods: &[PathBuf],
    release: bool,
    target: Option<cross::Target>,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    if !mods.is_empty() {
        return Err("mods are not supported for PlayStation projects yet".into());
    }
    if target.is_some() {
        return Err("cross compilation is not supported for PlayStation projects yet".into());
    }
    let manifest = crate::projectfile::merged(Path::new("relift.toml"))?;
    let game = manifest
        .get("game")
        .and_then(toml::Value::as_table)
        .ok_or("relift.toml has no [game]")?;
    let title = game
        .get("title")
        .and_then(toml::Value::as_str)
        .unwrap_or("PlayStation");
    let disc = match crate::cli::originals().get("game.disc") {
        Some(path) => Some(path.to_str().ok_or("disc path is not UTF-8")?),
        None => game.get("disc").and_then(toml::Value::as_str),
    };
    let boot = crate::import::import_dir_of(settings, Some(game))?.join(BOOT);
    let bytes = read_boot(&boot)
        .map_err(|e| format!("{}: {e}; run relift import again", boot.display()))?;
    if let Some(expected) = game.get("program_sha256").and_then(toml::Value::as_str)
        && relift_switch_formats::hex(&relift_switch_formats::sha256(&bytes)) != expected
    {
        return Err("cached PS-EXE does not match relift.toml; run relift import again".into());
    }
    let exe = parse_boot(&bytes)?;
    let bytes = &bytes[..HEADER + exe.text.len()];
    let digest = Sha256::digest(bytes);
    let id = format!("ps1-{:016x}", u64::from_be_bytes(digest[..8].try_into()?));
    let (name, out) = crate::build::project_out(settings)?;
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!("relift build: {name} ({title})"));
    let row = ui.row("ps-exe");
    let lifted = crate::ui::discover(ui, row, "lift", "in PS-EXE", |report| {
        program::lift_with_progress(&exe, true, &mut |round, event| {
            if let relift_analyze::Progress::Found { entries, explored } = event {
                let unit = if entries == 1 {
                    "function found"
                } else {
                    "functions found"
                };
                let event = crate::ui::Discovery::new(entries as u64, unit)
                    .note(format!("round {round}, {explored} explored"));
                report(if explored == 1 {
                    event.milestone()
                } else {
                    event
                });
            }
        })
    });
    let mut units = Vec::new();
    for file in &lifted.output.files {
        let path = cdir.join(&file.name);
        relift_cache::write_if_changed(&path, file.text.as_bytes())?;
        if file.name.ends_with(".c") {
            units.push(path);
        }
    }
    let mut unlifted = String::new();
    for (pc, failure) in &lifted.failures {
        let _ = writeln!(unlifted, "{pc:08x}  {failure}");
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), unlifted.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!("{} functions", lifted.functions)),
    );
    let entry = cdir.join("program.c");
    relift_cache::write_if_changed(&entry, program_c(bytes, title, &id, disc).as_bytes())?;
    let mut info = relift_info::Info::new(crate::cli::VERSION);
    info.identity.platform = "ps1".into();
    info.identity.names.insert("default".into(), title.into());
    info.identity.default_language = info.identity.first_language();
    crate::kind::stamp(&mut info)?;
    crate::cpu::stamp(&mut info, settings, true)?;
    let info_c = cdir.join(crate::info::C_FILE);
    relift_cache::write_if_changed(&info_c, crate::info::c_file(&info).as_bytes())?;
    let screenfx_llvm = compile_layers(
        settings,
        &out,
        &cdir,
        (&units, &[entry, info_c]),
        (&PS1_LAYERS, &[]),
        (release, None),
        ui,
    )?;
    let exe = out.join(crate::progname::program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {}, {} instructions not lifted, {} in all",
        exe.display(),
        lifted.failed,
        duration(ui.elapsed())
    )));
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title: title.into(),
        cross: None,
        screenfx_llvm,
    })
}

/// Builds and runs the native PlayStation program, forwarding arguments after `--`.
///
/// # Errors
/// The build fails or the binary cannot start.
pub fn run(settings: &Settings, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(settings, &[], false, None, ui)?;
    let status = relift_proc::command(&built.exe).args(args).status()?;
    Ok(status.code().unwrap_or(128))
}
