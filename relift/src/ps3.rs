//! PlayStation 3 projects: a decrypted PPU ELF, alone or in an extracted
//! game tree (`PS3_GAME/PARAM.SFO`, `PS3_GAME/USRDIR/EBOOT.ELF` or a
//! decrypted `EBOOT.BIN`), lifted with its embedded SPU images and built
//! with the runtime's LV2 layer. A SELF, SPRX or NPDRM file is refused
//! with a request to decrypt it first.
//!
//! The built program holds the ELF and runs it with the project's folder
//! as the one that holds `dev_hdd0`, and the game tree (when the import
//! had one) as `/dev_bdvd`; `--root` and `--dev-bdvd` change either.

use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use relift_progress::{Line, Paint, duration};
use relift_ps3::program::{Program, lift};

use crate::cross;
use crate::guests::Built;
use crate::import::BoxError;
use crate::layers::{Layers, compile_layers};
use crate::settings::Settings;
use crate::ui::Ui;

const ELF: &str = "EBOOT.ELF";
const SELF_MAGIC: &[u8; 4] = b"SCE\0";

const INCLUDE: &[&str] = &[
    "core/include",
    "core",
    "cpus/ppc/include",
    "cpus/ppc",
    "cpus/spu/include",
    "cpus/spu",
    "guests/ps3",
    "gpuapi/vk/gen",
];

const LAYERS: Layers = Layers {
    dirs: &["core", "cpus/ppc", "cpus/spu", "guests/ps3"],
    lifted_inc: INCLUDE,
    rt_inc: INCLUDE,
    cache: "ps3-runtime",
    release_compiler: false,
    lifted_defines: |_| vec!["-D_GNU_SOURCE".into()],
    ..Layers::BASE
};

/// The NV40 shader translator's static library (`gpus/nv40c`), built from
/// the runtime's source tree into the cache, and its include folder. The
/// RSX draws translate the guest's vertex and fragment programs through
/// it; a runtime built without it stops at the first draw.
fn nv40c(settings: &Settings) -> Result<(PathBuf, PathBuf), BoxError> {
    const NAME: &str = if cfg!(all(windows, target_env = "msvc")) {
        "relift_gpu_nv40c.lib"
    } else {
        "librelift_gpu_nv40c.a"
    };
    let dir = crate::build::runtime_dir(settings)?.join("../gpus/nv40c");
    let cache = crate::import::cache_root(settings)?;
    std::fs::create_dir_all(&cache)?;
    let target = crate::paths::canonical(&cache)?.join("nv40c");
    let out = relift_proc::command("cargo")
        .args(["build", "--locked", "--release", "--quiet", "--target-dir"])
        .arg(&target)
        .current_dir(&dir)
        .output()
        .map_err(|e| {
            format!(
                "building the NV40 shader translator in {}: {e}",
                dir.display()
            )
        })?;
    if !out.status.success() {
        return Err(format!(
            "building the NV40 shader translator: {}",
            String::from_utf8_lossy(&out.stderr)
        )
        .into());
    }
    Ok((target.join("release").join(NAME), dir.join("include")))
}

/// Whether the first bytes are a PPU ELF64 big-endian header (`e_machine`
/// 21) with the LV2 OS ABI, or the generic one when the whole file parses
/// as a PPU program with a process or PRX parameter block.
fn is_ppu(path: &Path) -> bool {
    let Some((h, _)) = crate::guests::header::<20>(path) else {
        return false;
    };
    if &h[..4] != b"\x7fELF" || h[4] != 2 || h[5] != 2 {
        return false;
    }
    if u16::from_be_bytes([h[18], h[19]]) != relift_ps3_formats::elf::EM_PPC64 {
        return false;
    }
    h[7] == relift_ps3_formats::elf::OSABI_LV2
        || std::fs::read(path).is_ok_and(|b| {
            relift_ps3_formats::Ppu::parse(&b)
                .is_ok_and(|p| p.proc_param.is_some() || p.prx_param.is_some())
        })
}

fn is_self(path: &Path) -> bool {
    crate::guests::header::<4>(path).is_some_and(|(h, _)| &h == SELF_MAGIC)
}

/// The `PS3_GAME` folder of a game tree: `path` itself, or its
/// `PS3_GAME`.
fn game_dir(path: &Path) -> Option<PathBuf> {
    [path.join("PS3_GAME"), path.to_path_buf()]
        .into_iter()
        .find(|d| d.join("USRDIR").is_dir())
}

/// The program of a game tree: `USRDIR/EBOOT.ELF`, else `USRDIR/EBOOT.BIN`.
fn tree_program(game: &Path) -> Option<PathBuf> {
    let usr = game.join("USRDIR");
    [usr.join("EBOOT.ELF"), usr.join("EBOOT.BIN")]
        .into_iter()
        .find(|p| is_ppu(p) || is_self(p))
}

/// Whether `path` is a PS3 input: a PPU ELF, a SELF (which the import
/// refuses with a request to decrypt it), or a game tree whose
/// `PS3_GAME/USRDIR` holds one.
#[must_use]
pub fn is_input(path: &Path) -> bool {
    if path.is_dir() {
        return game_dir(path).and_then(|g| tree_program(&g)).is_some();
    }
    is_ppu(path) || is_self(path)
}

/// The title and title ID of a game tree's `PARAM.SFO`, when it has one.
fn param_sfo(game: &Path) -> Result<(Option<String>, Option<String>), BoxError> {
    let path = game.join("PARAM.SFO");
    let Ok(bytes) = std::fs::read(&path) else {
        return Ok((None, None));
    };
    let sfo =
        relift_ps3_formats::Sfo::parse(&bytes).map_err(|e| format!("{}: {e}", path.display()))?;
    let text = |k: &str| {
        sfo.text(k)
            .map(str::trim)
            .filter(|t| !t.is_empty())
            .map(String::from)
    };
    Ok((text("TITLE"), text("TITLE_ID")))
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

fn sha256_hex(bytes: &[u8]) -> String {
    relift_switch_formats::hex(&relift_switch_formats::sha256(bytes))
}

/// Imports a decrypted PPU ELF or an extracted game tree into the working
/// project: the ELF is copied into the import folder, and `relift.toml`
/// records it with the tree and the title and title ID of its
/// `PARAM.SFO`.
///
/// # Errors
/// The input is a SELF or not a PS3 program, or the project cannot be
/// written.
pub fn import(settings: &Settings, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let (program, tree) = if path.is_dir() {
        let game = game_dir(path)
            .ok_or_else(|| format!("{}: no PS3_GAME/USRDIR folder", path.display()))?;
        let program = tree_program(&game)
            .ok_or_else(|| format!("{}: USRDIR holds no EBOOT.ELF or EBOOT.BIN", game.display()))?;
        (program, Some(crate::paths::canonical(&game)?))
    } else {
        (path.to_path_buf(), None)
    };
    let bytes = std::fs::read(&program).map_err(|e| format!("{}: {e}", program.display()))?;
    if bytes.starts_with(SELF_MAGIC) {
        return Err(format!(
            "{}: {}",
            program.display(),
            relift_ps3_formats::Error::Encrypted
        )
        .into());
    }
    Program::load(&bytes).map_err(|e| format!("{}: {e}", program.display()))?;
    let (sfo_title, title_id) = match &tree {
        Some(game) => param_sfo(game)?,
        None => (None, None),
    };
    let bdvd = tree
        .as_ref()
        .and_then(|g| g.parent())
        .map(|d| {
            d.to_str()
                .ok_or("game tree path is not UTF-8")
                .map(String::from)
        })
        .transpose()?;
    let sha = sha256_hex(&bytes);
    let manifest = Path::new("relift.toml");
    let existing = if manifest.is_file() {
        crate::projectfile::merged(manifest)?
    } else {
        toml::Table::new()
    };
    let game = existing.get("game").and_then(toml::Value::as_table);
    if let Some(game) = game {
        if game.get("guest").and_then(toml::Value::as_str) != Some("ps3")
            || game.get("dev_bdvd").and_then(toml::Value::as_str) != bdvd.as_deref()
        {
            return Err(
                "relift.toml describes a different input; import into a new project or update [game]"
                    .into(),
            );
        }
        if let Some(expected) = game.get("program_sha256").and_then(toml::Value::as_str)
            && expected != sha
        {
            return Err("PPU ELF content differs from the relift.toml pin".into());
        }
    }
    let out = crate::import::import_dir_of(settings, game)?;
    let title = sfo_title.unwrap_or_else(|| {
        program
            .file_stem()
            .and_then(|s| s.to_str())
            .unwrap_or("PlayStation 3")
            .to_string()
    });
    let mut text = format!(
        "# Written by relift import.\n\n[game]\nguest = \"ps3\"\ntitle = {}\nimport_dir = {}\nprogram_sha256 = \"{sha}\"\n",
        quote(&title),
        quote(&crate::import::import_dir_value(settings, &out)?),
    );
    if let Some(id) = &title_id {
        let _ = writeln!(text, "title_id = {}", quote(id));
    }
    if let Some(dir) = &bdvd {
        let _ = writeln!(text, "dev_bdvd = {}", quote(dir));
    }
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(ELF), &bytes)?;
    crate::projectfile::write_stub(manifest, &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} (PPU ELF{}), into {}, {}",
        if tree.is_some() {
            " in a game tree"
        } else {
            ""
        },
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

/// The program file: the ELF as a blob, the units and the main that hands
/// them to `rl_ps3_main` with the default folders.
fn program_c(elf: &[u8], spu: &[String], root: &str, bdvd: Option<&str>) -> String {
    let mut c = relift_guest::blob::blob_c("rl_ps3_elf", &format!("c/{ELF}"), elf);
    c.push_str(
        "#include <relift/finish.h>\n#include \"ps3.h\"\n\nextern const rl_unit rl_unit_ps3;\n",
    );
    for s in spu {
        let _ = writeln!(c, "extern const rl_unit {s};");
    }
    c.push_str("static const rl_unit *const spu[] = {");
    for s in spu {
        let _ = write!(c, "&{s}, ");
    }
    let _ = write!(
        c,
        "NULL}};\n\nint main(int argc, char **argv)\n{{\n    const rl_ps3_program p = {{&rl_unit_ps3, spu, rl_ps3_elf, {}u, {}, {}}};\n    return rl_finish_main(rl_ps3_main(&p, argc, argv));\n}}\n",
        elf.len(),
        c_string(root),
        bdvd.map_or_else(|| "NULL".into(), c_string),
    );
    c
}

/// Writes the emitted files of one unit into `dir`; gives its C files.
fn write_unit(dir: &Path, files: &[relift_emit::File]) -> Result<Vec<PathBuf>, BoxError> {
    std::fs::create_dir_all(dir)?;
    let mut units = Vec::new();
    for file in files {
        let path = dir.join(&file.name);
        relift_cache::write_if_changed(&path, file.text.as_bytes())?;
        if file.name.ends_with(".c") {
            units.push(path);
        }
    }
    Ok(units)
}

/// Lifts the imported PPU ELF and its SPU images and builds them with the
/// LV2 runtime for the host.
///
/// # Errors
/// Mods or a cross target were asked for, the import is missing or
/// changed, or the lift or build failed.
pub fn build(
    settings: &Settings,
    mods: &[PathBuf],
    release: bool,
    target: Option<cross::Target>,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    if !mods.is_empty() {
        return Err("mods are not supported for PlayStation 3 projects yet".into());
    }
    if target.is_some() {
        return Err(
            "cross compilation is not supported for PlayStation 3 projects yet; build on the target host (the NV40 shader translator is built for this host only)"
                .into(),
        );
    }
    let manifest = crate::projectfile::merged(Path::new("relift.toml"))?;
    let game = manifest
        .get("game")
        .and_then(toml::Value::as_table)
        .ok_or("relift.toml has no [game]")?;
    let title = game
        .get("title")
        .and_then(toml::Value::as_str)
        .unwrap_or("PlayStation 3");
    let bdvd = match crate::cli::originals().get("game.dev_bdvd") {
        Some(path) => Some(path.to_str().ok_or("dev_bdvd path is not UTF-8")?),
        None => game.get("dev_bdvd").and_then(toml::Value::as_str),
    };
    let elf = crate::import::import_dir_of(settings, Some(game))?.join(ELF);
    let bytes = std::fs::read(&elf)
        .map_err(|e| format!("{}: {e}; run relift import again", elf.display()))?;
    if let Some(expected) = game.get("program_sha256").and_then(toml::Value::as_str)
        && sha256_hex(&bytes) != expected
    {
        return Err("cached PPU ELF does not match relift.toml; run relift import again".into());
    }
    let program = Program::load(&bytes).map_err(|e| format!("{}: {e}", elf.display()))?;
    let project = crate::paths::canonical(Path::new("."))?;
    let root = project
        .to_str()
        .ok_or("project path is not UTF-8")?
        .to_string();
    std::fs::create_dir_all(project.join("dev_hdd0/tmp"))?;
    let (name, out) = crate::build::project_out(settings)?;
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!("relift build: {name} ({title})"));
    let row = ui.row("PPU and SPU");
    ui.begin(row, "lift");
    let lifted = lift(&program);
    let mut units = write_unit(&cdir.join("ppu"), &lifted.output.files)?;
    let mut unlifted = String::new();
    for (pc, failure) in &lifted.failed {
        let _ = writeln!(unlifted, "ppu {pc:08x}  {failure}");
    }
    let mut spu = Vec::new();
    for image in &lifted.spu {
        units.extend(write_unit(
            &cdir.join(format!("spu_{:016x}", image.hash)),
            &image.output.files,
        )?);
        for (pc, failure) in &image.failed {
            let _ = writeln!(unlifted, "spu_{:016x} {pc:05x}  {failure}", image.hash);
        }
        spu.push(image.unit_symbol.clone());
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), unlifted.as_bytes())?;
    let failed = lifted.failed.len() + lifted.spu.iter().map(|s| s.failed.len()).sum::<usize>();
    ui.done(
        row,
        Line::new().text(format!(
            "{} PPU functions, {} SPU images",
            lifted.functions,
            lifted.spu.len()
        )),
    );
    relift_cache::write_if_changed(&cdir.join(ELF), &bytes)?;
    let entry = cdir.join("program.c");
    relift_cache::write_if_changed(&entry, program_c(&bytes, &spu, &root, bdvd).as_bytes())?;
    let mut info = relift_info::Info::new(crate::cli::VERSION);
    info.identity.platform = "ps3".into();
    info.identity.title_id = game
        .get("title_id")
        .and_then(toml::Value::as_str)
        .map(String::from);
    info.identity.names.insert("default".into(), title.into());
    info.identity.default_language = info.identity.first_language();
    crate::kind::stamp(&mut info)?;
    crate::cpu::stamp(&mut info, settings, true)?;
    let info_c = cdir.join(crate::info::C_FILE);
    relift_cache::write_if_changed(&info_c, crate::info::c_file(&info).as_bytes())?;
    let (nv40, include) = nv40c(settings)?;
    let layers = Layers {
        extra_inc: Some(include),
        rt_defines: |_| vec!["-DRL_PS3_NV40".into()],
        windows_system_libs: &["-lunwind"],
        ..LAYERS
    };
    let screenfx_llvm = compile_layers(
        settings,
        &out,
        &cdir,
        (&units, &[entry, info_c]),
        (&layers, &[nv40]),
        (release, None),
        ui,
    )?;
    let exe = out.join(crate::progname::program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {}, {failed} instructions not lifted, {} in all",
        exe.display(),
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

/// Builds and runs the program, with the project's folder holding
/// `dev_hdd0` and the game tree as `/dev_bdvd`, forwarding the arguments
/// after `--`.
///
/// # Errors
/// The build fails or the program cannot start.
pub fn run(settings: &Settings, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(settings, &[], false, None, ui)?;
    let status = relift_proc::command(&built.exe).args(args).status()?;
    Ok(status.code().unwrap_or(128))
}
