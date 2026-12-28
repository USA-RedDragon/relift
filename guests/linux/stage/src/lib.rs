//! The Linux stage: `relift import` of a statically linked aarch64 Linux
//! executable, `relift build` of a native program from it, and `relift run`.
//!
//! The import copies the executable into the project's import directory and
//! writes `relift.toml` with `guest = "linux"`. A dynamically linked program
//! also brings its program interpreter and every library of its `DT_NEEDED`
//! closure, found in the sysroot the user names (`--sysroot`) the way the
//! interpreter searches, copied into the import directory and listed in
//! `modules.toml`, so a build needs the sysroot no more. The build lifts
//! every file's code into a unit of its own (`relift-linux`) and links them
//! with the runtime's core, A64 and Linux layers, which are the kernel the
//! program runs on.
//!
//! `game.cpu` in `relift.toml` names the CPU the program is lifted for:
//! `cortex-a57` (Armv8.0-A, the default) or `cortex-a78c` (Armv8.2-A with LSE,
//! LRCPC2, DotProd and PAuth2). The program sees that CPU in `AT_HWCAP`,
//! `AT_HWCAP2` and the ID registers an `MRS` reads, and an instruction the
//! CPU lacks lifts as undefined ([`relift_linux::cpu`]).

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};

use relift_linux::program::{self, Input, Role};
use relift_linux::sysroot::{self, Sysroot};
use relift_linux::{lift, reservation};
use relift_objfile::{Machine, elf};

use relift_info::Save;
use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, HookCpu, Layers, Package, ProgramCheck, Stage, Toolkit, Ui};

mod wasi;

/// Shows program discovery on `ui`: each module's passes in one row, then
/// the final count, then the lift begun in each of the module `rows`;
/// `work` runs the discovery with the observer it is given. A new
/// continuation may restart discovery for any module, so only the final
/// layouts have a program-wide count; earlier counts are per pass.
pub fn discover_elf<W: std::io::Write + Send, R>(
    ui: &mut relift_progress::Reporter<W>,
    rows: &[usize],
    work: impl FnOnce(&mut dyn FnMut(lift::Progress)) -> R,
) -> R {
    use lift::Progress::{Analyze, Cached, Discovered};
    use relift_analyze::Progress::{Found, Lifted};
    use relift_progress::{Discovery, Line, noun};

    let row = ui.row("ELF");
    let pass = |i: usize, round: usize| format!("module {}, pass {}", i + 1, round + 1);
    relift_progress::discover_events(
        ui,
        row,
        "discover",
        "",
        |mut send| work(&mut send),
        |ui, event| match event {
            Analyze(i, round, Found { entries, explored }) => {
                Discovery::new(entries as u64, "entries")
                    .note(format!("{explored} explored, {}", pass(i, round)))
                    .render(ui, row)
            }
            Analyze(i, round, Lifted { done, .. }) => {
                Discovery::new(done as u64, "functions outlined")
                    .note(pass(i, round))
                    .render(ui, row)
            }
            Cached(i, round, functions) => Discovery::new(functions as u64, "cached functions")
                .note(pass(i, round))
                .render(ui, row),
            Discovered { functions, cached } => {
                let mut summary = noun(functions as u64, "function");
                if cached != 0 {
                    summary.push_str(&format!(
                        ", {cached} of {} cached",
                        noun(rows.len() as u64, "module")
                    ));
                }
                ui.done(row, Line::new().text(summary));
                for &module in rows {
                    ui.begin(module, "lift");
                }
            }
        },
    )
}

/// The stage of the guest table. `--sysroot` names the guest's root file
/// system for a dynamically linked program.
pub const STAGE: Stage = Stage {
    key: "linux",
    label: "Linux",
    input: "a Linux program",
    dev_build: true,
    package: Package::Never,
    sysroot: true,
    commands: false,
    companion: false,
    is_input: is_executable,
    import: |tk, p, (root, extra), ui| import(tk, p, root, extra, ui),
    build: |tk, mods, release, ui| {
        if tk.wasi() {
            return wasi::build(tk, mods, release, ui);
        }
        build(tk, release, ui)
    },
    run,
    check_original: None,
    wasi: Some(&wasi::WASI_RUNTIME),
    wasi_command: true,
    root_module: None,
    rom_patches: None,
    runtime_settings: None,
    learned_file: None,
    rom_len: None,
    system_data: None,
    program_check: Some(ProgramCheck {
        any_original: true,
        check: |tk| project(&*tk).map(drop),
    }),
    mod_includes: None,
};

/// The executable's file name in the import directory.
const PROGRAM_FILE: &str = "program";

/// The description of the program's other files in the import directory:
/// the guest path of the executable and, per file, its role, name, paths
/// and place in the directory.
const MODULES_FILE: &str = "modules.toml";

/// The directory of the import's copies of the interpreter and libraries.
const MODULES_DIR: &str = "modules";

/// The runtime directories the program compiles, below the runtime root.
const LAYERS: [&str; 3] = ["core", "cpus/arm64", "guests/linux"];

/// The runtime directories an i386 program compiles.
const LAYERS_I386: [&str; 3] = ["core", "cpus/x86", "guests/linux"];

/// The runtime directories an x86-64 program compiles.
const LAYERS_X64: [&str; 3] = ["core", "cpus/x64", "guests/linux"];

/// The runtime directories a 32-bit PowerPC program compiles.
const LAYERS_PPC: [&str; 3] = ["core", "cpus/ppc", "guests/linux"];

/// The optimization of lifted code in a dev build (`relift run`); a release
/// build uses the release optimization.
const LIFTED_OPT: &str = "-O0";

const LINUX_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    lifted_inc: &["core/include", "cpus/arm64/include", "guests/linux"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/arm64/include",
        "cpus/arm64",
        "guests/linux",
    ],
    lifted_opt: LIFTED_OPT,
    cache: "linux-runtime",
    cx16: true,
    share_lifted: true,
    lifted_defines: data_tbi,
    rt_defines: data_tbi,
    skip: &[
        "guests/linux/arch_i386.c",
        "guests/linux/vdso_i386.c",
        "guests/linux/arch_x64.c",
        "guests/linux/vdso_x64.c",
        "guests/linux/arch_ppc.c",
        "guests/linux/arch_arm.c",
    ],
    ..Layers::BASE
};

/// `-DRL_ARM64_DATA_TBI` when the aarch64 guest's address layout ignores the
/// top byte of data addresses (`relift/arm64/abi.h`): lifted code and the
/// runtime strip it, so a tagged pointer reaches the memory and the exclusive
/// monitor of its untagged address, as on arm64 Linux.
fn data_tbi(_: bool) -> Vec<String> {
    relift_linux::cpu::VA
        .tbi
        .then(|| "-DRL_ARM64_DATA_TBI".to_string())
        .into_iter()
        .collect()
}

const LINUX_LAYERS_I386: Layers = Layers {
    dirs: &LAYERS_I386,
    lifted_inc: &["core/include", "cpus/x86/include", "guests/linux"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/x86/include",
        "cpus/x86",
        "guests/linux",
    ],
    lifted_opt: LIFTED_OPT,
    cache: "linux-runtime-i386",
    rt_defines: |_| vec!["-DRL_LINUX_I386_GPU_THUNKS".into()],
    cx16: false,
    share_lifted: true,
    skip: &[
        "guests/linux/arch_arm64.c",
        "guests/linux/arch_x64.c",
        "guests/linux/vdso_x64.c",
        "guests/linux/arch_ppc.c",
        "guests/linux/arch_arm.c",
    ],
    ..Layers::BASE
};

const LINUX_LAYERS_X64: Layers = Layers {
    dirs: &LAYERS_X64,
    lifted_inc: &["core/include", "cpus/x64/include", "guests/linux"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/x64/include",
        "cpus/x64",
        "guests/linux",
    ],
    lifted_opt: LIFTED_OPT,
    cache: "linux-runtime-x64",
    cx16: false,
    share_lifted: true,
    skip: &[
        "guests/linux/arch_arm64.c",
        "guests/linux/arch_i386.c",
        "guests/linux/vdso_i386.c",
        "guests/linux/arch_ppc.c",
        "guests/linux/arch_arm.c",
    ],
    ..Layers::BASE
};

const LINUX_LAYERS_PPC: Layers = Layers {
    dirs: &LAYERS_PPC,
    lifted_inc: &["core/include", "cpus/ppc/include", "guests/linux"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/ppc/include",
        "cpus/ppc",
        "guests/linux",
    ],
    lifted_opt: LIFTED_OPT,
    cache: "linux-runtime-ppc",
    cx16: false,
    share_lifted: true,
    skip: &[
        "guests/linux/arch_arm64.c",
        "guests/linux/arch_i386.c",
        "guests/linux/vdso_i386.c",
        "guests/linux/arch_x64.c",
        "guests/linux/vdso_x64.c",
        "guests/linux/arch_arm.c",
    ],
    ..Layers::BASE
};

/// The runtime directories a 32-bit Arm EABI program compiles.
const LAYERS_ARM: [&str; 3] = ["core", "cpus/arm32", "guests/linux"];

const LINUX_LAYERS_ARM: Layers = Layers {
    dirs: &LAYERS_ARM,
    lifted_inc: &["core/include", "cpus/arm32/include", "guests/linux"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/arm32/include",
        "cpus/arm32",
        "guests/linux",
    ],
    lifted_opt: LIFTED_OPT,
    cache: "linux-runtime-arm",
    cx16: false,
    share_lifted: true,
    skip: &[
        "guests/linux/arch_arm64.c",
        "guests/linux/arch_i386.c",
        "guests/linux/vdso_i386.c",
        "guests/linux/arch_x64.c",
        "guests/linux/vdso_x64.c",
        "guests/linux/arch_ppc.c",
    ],
    ..Layers::BASE
};

const LINUX_LAYERS_RISCV: Layers = Layers {
    dirs: &["core", "guests/linux", "guests/linux/riscv"],
    lifted_inc: &["core/include", "guests/linux", "guests/linux/riscv"],
    rt_inc: &["core/include", "core", "guests/linux", "guests/linux/riscv"],
    lifted_opt: LIFTED_OPT,
    cache: "linux-runtime-riscv64",
    cx16: false,
    share_lifted: true,
    skip: &[
        "guests/linux/arch_arm64.c",
        "guests/linux/arch_i386.c",
        "guests/linux/vdso_i386.c",
        "guests/linux/arch_x64.c",
        "guests/linux/vdso_x64.c",
        "guests/linux/arch_ppc.c",
        "guests/linux/arch_arm.c",
    ],
    ..Layers::BASE
};

const LINUX_LAYERS_RISCV32: Layers = Layers {
    cache: "linux-runtime-riscv32",
    rt_defines: |_| vec!["-DRL_LINUX_RV32".into()],
    ..LINUX_LAYERS_RISCV
};

const LINUX_LAYERS_MIPSEL: Layers = Layers {
    dirs: &["core", "guests/linux", "guests/linux/mips"],
    lifted_inc: &["core/include", "guests/linux", "guests/linux/mips"],
    rt_inc: &["core/include", "core", "guests/linux", "guests/linux/mips"],
    files: &["cpus/mips/softfloat.c"],
    cache: "linux-runtime-mipsel",
    ..LINUX_LAYERS_RISCV
};

const LINUX_LAYERS_MIPS: Layers = Layers {
    cache: "linux-runtime-mips",
    rt_defines: |_| vec!["-DRL_LINUX_MIPS_BIG=1".into()],
    ..LINUX_LAYERS_MIPSEL
};

const LINUX_LAYERS_MIPS64EL: Layers = Layers {
    dirs: &["core", "guests/linux", "guests/linux/mips64"],
    lifted_inc: &["core/include", "guests/linux", "guests/linux/mips64"],
    rt_inc: &[
        "core/include",
        "core",
        "guests/linux",
        "guests/linux/mips64",
    ],
    cache: "linux-runtime-mips64el",
    ..LINUX_LAYERS_MIPSEL
};

const LINUX_LAYERS_MIPS64: Layers = Layers {
    cache: "linux-runtime-mips64",
    rt_defines: |_| vec!["-DRL_LINUX_MIPS_BIG=1".into()],
    ..LINUX_LAYERS_MIPS64EL
};

const LINUX_LAYERS_MIPSN32EL: Layers = Layers {
    cache: "linux-runtime-mipsn32el",
    rt_defines: |_| vec!["-DRL_LINUX_MIPS_N32=1".into()],
    ..LINUX_LAYERS_MIPS64EL
};

const LINUX_LAYERS_MIPSN32: Layers = Layers {
    cache: "linux-runtime-mipsn32",
    rt_defines: |_| {
        vec![
            "-DRL_LINUX_MIPS_N32=1".into(),
            "-DRL_LINUX_MIPS_BIG=1".into(),
        ]
    },
    ..LINUX_LAYERS_MIPS64EL
};

/// The runtime layers of a program's architecture.
fn layers_of(arch: relift_linux::cpu::Arch) -> &'static Layers {
    match arch {
        relift_linux::cpu::Arch::Aarch64 => &LINUX_LAYERS,
        relift_linux::cpu::Arch::I386 => &LINUX_LAYERS_I386,
        relift_linux::cpu::Arch::X64 => &LINUX_LAYERS_X64,
        relift_linux::cpu::Arch::Ppc => &LINUX_LAYERS_PPC,
        relift_linux::cpu::Arch::Arm => &LINUX_LAYERS_ARM,
        relift_linux::cpu::Arch::Riscv64 => &LINUX_LAYERS_RISCV,
        relift_linux::cpu::Arch::Riscv32 => &LINUX_LAYERS_RISCV32,
        relift_linux::cpu::Arch::MipsO32 => &LINUX_LAYERS_MIPS,
        relift_linux::cpu::Arch::MipsO32El => &LINUX_LAYERS_MIPSEL,
        relift_linux::cpu::Arch::MipsN32 => &LINUX_LAYERS_MIPSN32,
        relift_linux::cpu::Arch::MipsN32El => &LINUX_LAYERS_MIPSN32EL,
        relift_linux::cpu::Arch::MipsN64 => &LINUX_LAYERS_MIPS64,
        relift_linux::cpu::Arch::MipsN64El => &LINUX_LAYERS_MIPS64EL,
    }
}

/// Whether `path` is an ELF executable or shared object of a known Linux guest architecture.
#[must_use]
pub fn is_executable(path: &Path) -> bool {
    if !relift_stage::header::<8>(path).is_some_and(|(b, _)| elf::is_elf(&b)) {
        return false;
    }
    std::fs::read(path).is_ok_and(|b| {
        elf::is_elf(&b)
            && elf::parse(&b).is_ok_and(|o| relift_linux::cpu::Arch::of(o.machine).is_some())
    })
}

fn project_table() -> Option<toml::Table> {
    let t: toml::Table = std::fs::read_to_string("relift.toml").ok()?.parse().ok()?;
    t.get("game")?.as_table().cloned()
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// The guest path of the executable: where the program was imported from.
fn guest_path(path: &Path) -> Result<Vec<u8>, BoxError> {
    let bytes = relift_stage::canonical(path)?
        .into_os_string()
        .into_encoded_bytes();
    #[cfg(windows)]
    let bytes = bytes
        .into_iter()
        .map(|b| if b == b'\\' { b'/' } else { b })
        .collect();
    Ok(bytes)
}

fn write_guest_path(bytes: &[u8]) -> String {
    match std::str::from_utf8(bytes) {
        Ok(text) => quote(text),
        Err(_) => toml::Value::Array(
            bytes
                .iter()
                .map(|&b| toml::Value::Integer(b.into()))
                .collect(),
        )
        .to_string(),
    }
}

fn read_guest_path(value: &toml::Value) -> Result<Vec<u8>, BoxError> {
    match value {
        toml::Value::String(text) => Ok(text.as_bytes().into()),
        toml::Value::Array(bytes) => bytes
            .iter()
            .map(|b| {
                b.as_integer()
                    .and_then(|n| u8::try_from(n).ok())
                    .filter(|&b| b != 0)
                    .ok_or_else(|| "guest path arrays must contain bytes in 1..=255".into())
            })
            .collect(),
        _ => Err("guest path must be a string or byte array".into()),
    }
}

/// `relift import` of the executable at `path` into the project in the
/// working directory. A dynamically linked executable needs `sysroot`, a
/// directory that is the guest's root file system (or a toolchain's
/// sysroot), to find its interpreter and libraries.
///
/// # Errors
///
/// The file cannot be read or is not an executable this guest takes, a
/// dynamically linked one has no sysroot or a file it needs is not in it, or
/// the import directory or `relift.toml` cannot be written.
pub fn import(
    tk: &mut dyn Toolkit,
    path: &Path,
    sysroot_dir: Option<&Path>,
    extra: &[String],
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let bytes = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let object = elf::parse(&bytes).map_err(|e| format!("{}: {e}", path.display()))?;
    let mut exec = guest_path(path)?;
    let root = match sysroot_dir {
        Some(d) => Some(guest_path(d)?),
        None => None,
    };
    if let Some(r) = &root {
        let end = r.iter().rposition(|&b| b != b'/').map_or(0, |i| i + 1);
        if let Some(rest) = exec.strip_prefix(&r[..end])
            && rest.starts_with(b"/")
        {
            exec = rest.to_vec();
        }
    }
    let dynamic = object.interpreter.is_some()
        || object
            .dynamic
            .as_ref()
            .is_some_and(|d| !d.needed.is_empty());
    let closure = if dynamic {
        let dir = sysroot_dir.ok_or_else(|| {
            format!(
                "{}: a dynamically linked program needs its interpreter and libraries: pass --sysroot DIR, an arm64 Linux root file system or a toolchain's sysroot",
                path.display()
            )
        })?;
        let origin = exec
            .iter()
            .rposition(|&b| b == b'/')
            .map_or(&b"/"[..], |i| &exec[..i.max(1)]);
        let origin = std::str::from_utf8(origin)
            .map_err(|_| "the Linux sysroot loader requires a UTF-8 executable directory")?;
        let origin = sysroot::normalize(origin);
        let origin = origin.as_str();
        let root =
            Sysroot::new(dir)?.with_overlay(origin, path.parent().unwrap_or(Path::new(".")))?;
        let extra = sysroot::expand_extra(&root, extra, object.machine)?;
        let wrapped = wrapped_sonames(&*tk, &object)?;
        sysroot::closure_with(&object, &bytes, origin, &root, &extra, &wrapped)
            .map_err(|e| format!("{}: {e}", path.display()))?
    } else {
        sysroot::Closure::default()
    };
    let mut inputs = vec![Input {
        name: "program".into(),
        role: Role::Main,
        paths: Vec::new(),
        bytes: bytes.clone(),
    }];
    inputs.extend(closure.interpreter.iter().map(|l| Input {
        name: l.name.clone(),
        role: Role::Interpreter,
        paths: l.paths.clone(),
        bytes: l.bytes.clone(),
    }));
    inputs.extend(closure.libraries.iter().map(|l| Input {
        name: l.name.clone(),
        role: Role::Library,
        paths: l.paths.clone(),
        bytes: l.bytes.clone(),
    }));
    let wrapped = wrapped_libs(
        &*tk,
        object.machine,
        &with_split(&*tk, object.machine, &closure)?,
    )?;
    program::place_with(inputs, Vec::new(), &wrapped)
        .map_err(|e| format!("{}: {e}", path.display()))?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(PROGRAM_FILE), &bytes)?;
    let mods = out.join(MODULES_DIR);
    if mods.exists() {
        std::fs::remove_dir_all(&mods)?;
    }
    let mut manifest = format!("exec_path = {}\n", write_guest_path(&exec));
    if dynamic && let Some(r) = &root {
        manifest.push_str(&format!("sysroot = {}\n", write_guest_path(r)));
    }
    let all_wrapped = with_split(&*tk, object.machine, &closure)?;
    if !all_wrapped.is_empty() {
        let sonames: Vec<String> = all_wrapped.iter().map(|w| quote(w)).collect();
        manifest.push_str(&format!("wrapped = [{}]\n", sonames.join(", ")));
    }
    let files = closure
        .interpreter
        .iter()
        .map(|l| ("interpreter", l))
        .chain(closure.libraries.iter().map(|l| ("library", l)))
        .map(|(role, l)| (role, l.name.clone(), &l.paths, &l.bytes))
        .chain(closure.data.iter().map(|d| {
            let name = d.paths.first().map_or("data", |p| p.as_str());
            ("data", name.to_string(), &d.paths, &d.bytes)
        }));
    let mut count = 0;
    let mut size = 0;
    for (i, (role, name, paths, bytes)) in files.enumerate() {
        std::fs::create_dir_all(&mods)?;
        let file = format!("{i:03}-{}", name.replace('/', "_"));
        relift_cache::write_if_changed(&mods.join(&file), bytes)?;
        let paths: Vec<String> = paths.iter().map(|p| quote(p)).collect();
        manifest.push_str(&format!(
            "\n[[module]]\nrole = \"{role}\"\nname = {}\nfile = {}\nsha256 = \"{}\"\npaths = [{}]\n",
            quote(&name),
            quote(&file),
            relift_stage::sha256_hex(bytes),
            paths.join(", ")
        ));
        count += 1;
        size += bytes.len();
    }
    relift_cache::write_if_changed(&out.join(MODULES_FILE), manifest.as_bytes())?;
    let sha = relift_stage::sha256_hex(&bytes);
    let title = path
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("program")
        .to_string();
    let entry = tk.desktop_entry(path, sysroot_dir);
    let kind = match &entry {
        Some((file, game)) => {
            format!(
                "# From the desktop entry {}.\ngame = {game}\n",
                file.display()
            )
        }
        None => String::new(),
    };
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"linux\"\ntitle = {}\nimport_dir = {}\nprogram = {}\nprogram_sha256 = \"{sha}\"\n{kind}",
        quote(&title),
        quote(&out.display().to_string()),
        write_guest_path(&exec),
    );
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
            " {title} ({} bytes, {} Linux{}), into {}{}, {}",
            bytes.len(),
            relift_linux::cpu::Arch::of(object.machine)
                .map_or("unknown", relift_linux::cpu::Arch::name),
            if count > 0 {
                format!(
                    ", with {} and {} KiB of libraries",
                    noun(count, "file"),
                    size / 1024
                )
            } else {
                String::new()
            },
            out.display(),
            if wrote { "; wrote relift.toml" } else { "" },
            duration(ui.elapsed())
        )));
    ui.summary(&Line::new().text(match &entry {
        Some((file, true)) => format!("  kind: game (the desktop entry {} lists Game)", file.display()),
        Some((file, false)) => format!("  kind: application (the desktop entry {} does not list Game)", file.display()),
        None => "  kind: application (no desktop entry found; set game = true in [game] of relift.toml for a game)".to_string(),
    }));
    Ok(())
}

pub(crate) struct Project {
    wrapped: Vec<String>,
    pub(crate) inputs: Vec<Input>,
    data: Vec<program::Data>,
    exec_path: Vec<u8>,
    title: String,
    /// The import's sysroot, the guest's root file system.
    root: Option<Vec<u8>>,
    /// `game.cpu`: the CPU the program is lifted for.
    pub(crate) cpu: relift_linux::cpu::GuestCpu,
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let g = project_table().ok_or("relift.toml has no [game]")?;
    load_project(&g, &tk.originals())
}

fn load_project(
    g: &toml::Table,
    originals: &std::collections::BTreeMap<String, PathBuf>,
) -> Result<Project, BoxError> {
    if let Some(slot) = originals
        .keys()
        .find(|key| !matches!(key.as_str(), "game.program" | "game.import_dir"))
    {
        return Err(format!("{slot} is not applicable to a Linux project").into());
    }
    let original = originals.get("game.program").map(PathBuf::as_path);
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let dir = originals
        .get("game.import_dir")
        .cloned()
        .or_else(|| s("import_dir").map(PathBuf::from));
    let bytes = relift_stage::read_program(g, original, dir.as_deref(), PROGRAM_FILE)?;
    // A selected directory supplies its own program when none was picked separately.
    let dynamic = if !originals.is_empty() {
        let object = elf::parse(&bytes).map_err(|e| format!("game.program: {e}"))?;
        object.interpreter.is_some()
            || object
                .dynamic
                .as_ref()
                .is_some_and(|d| !d.needed.is_empty())
    } else {
        false
    };
    let title = s("title").unwrap_or_else(|| "program".into());
    let cpu = match s("cpu") {
        None => relift_linux::cpu::GuestCpu::CortexA57,
        Some(n) => relift_linux::cpu::GuestCpu::from_name(&n).ok_or_else(|| {
            format!("relift.toml: game.cpu is {n:?}, not \"cortex-a57\" or \"cortex-a78c\"")
        })?,
    };
    let mut inputs = vec![Input {
        name: title.clone(),
        role: Role::Main,
        paths: Vec::new(),
        bytes,
    }];
    let mut data = Vec::new();
    let mut wrapped = Vec::new();
    let mut exec_path = g
        .get("program")
        .map(read_guest_path)
        .transpose()?
        .unwrap_or_else(|| b"/program".to_vec());
    let mut root = None;
    if dynamic && original.is_some() {
        let dir = dir.as_deref().ok_or(
            "dynamic game.program needs the imported Linux sysroot modules (game.import_dir)",
        )?;
        let cached = dir.join(PROGRAM_FILE);
        let previous = std::fs::read(&cached).map_err(|e| {
            format!(
                "cannot associate Linux modules with game.program: {}: {e}",
                cached.display()
            )
        })?;
        if previous != inputs[0].bytes {
            return Err("Linux modules belong to a different game.program".into());
        }
    }
    if (original.is_none() || dynamic)
        && let Some(dir) = dir.as_deref()
        && (dynamic || dir.join(MODULES_FILE).try_exists()?)
    {
        let list = dir.join(MODULES_FILE);
        let text =
            std::fs::read_to_string(&list).map_err(|e| format!("{}: {e}", list.display()))?;
        let t: toml::Table = text
            .parse()
            .map_err(|e| format!("{}: {e}", list.display()))?;
        if let Some(p) = t.get("exec_path") {
            let p = read_guest_path(p)?;
            if dynamic && g.contains_key("program") && exec_path != p {
                return Err("modules.toml exec_path does not match the guest game.program".into());
            }
            exec_path = p;
        }
        root = t.get("sysroot").map(read_guest_path).transpose()?;
        if let Some(w) = t.get("wrapped").and_then(|v| v.as_array()) {
            wrapped = w
                .iter()
                .filter_map(|p| p.as_str().map(String::from))
                .collect();
        }
        for m in t
            .get("module")
            .and_then(|v| v.as_array())
            .map(Vec::as_slice)
            .unwrap_or_default()
        {
            let field = |k: &str| {
                m.get(k)
                    .and_then(|v| v.as_str())
                    .ok_or_else(|| format!("{}: a module has no {k}", list.display()))
            };
            let file = dir.join(MODULES_DIR).join(field("file")?);
            let bytes = std::fs::read(&file)
                .map_err(|e| format!("{}: {e}; run relift import again", file.display()))?;
            let want = field("sha256")?;
            if relift_stage::sha256_hex(&bytes) != want {
                return Err(format!(
                    "{} changed since the import; run relift import again",
                    file.display()
                )
                .into());
            }
            let paths: Vec<String> = m
                .get("paths")
                .and_then(|v| v.as_array())
                .map(|a| {
                    a.iter()
                        .filter_map(|p| p.as_str().map(String::from))
                        .collect()
                })
                .unwrap_or_default();
            match field("role")? {
                "data" => data.push(program::Data {
                    size: bytes.len(),
                    paths,
                    bytes,
                }),
                role => inputs.push(Input {
                    name: field("name")?.into(),
                    role: if role == "interpreter" {
                        Role::Interpreter
                    } else {
                        Role::Library
                    },
                    paths,
                    bytes,
                }),
            }
        }
    }
    if dynamic {
        check_modules(&inputs, &wrapped)?;
    }
    if dynamic && inputs.len() == 1 {
        return Err(
            "missing Linux interpreter or libraries in modules.toml for dynamic game.program"
                .into(),
        );
    }
    Ok(Project {
        wrapped,
        inputs,
        data,
        exec_path,
        title,
        root,
        cpu,
    })
}

/// Check the guest paths from the imported closure, not paths on the build host.
fn check_modules(inputs: &[Input], wrapped: &[String]) -> Result<(), BoxError> {
    let main = elf::parse(&inputs[0].bytes).map_err(|e| format!("game.program: {e}"))?;
    let modules = &inputs[1..];
    if let Some(path) = main.interpreter.as_deref() {
        let path = sysroot::normalize(path);
        if !modules
            .iter()
            .any(|m| m.role == Role::Interpreter && m.paths.contains(&path))
        {
            return Err(format!("missing Linux interpreter {path} in modules.toml").into());
        }
    }
    for module in modules {
        let object = elf::parse(&module.bytes).map_err(|e| format!("{}: {e}", module.name))?;
        if object.machine != main.machine {
            return Err(format!(
                "{} does not match the game.program architecture",
                module.name
            )
            .into());
        }
    }
    if let Some(dynamic) = main.dynamic {
        for need in dynamic.needed {
            if !wrapped.contains(&need)
                && !modules.iter().any(|m| {
                    m.name == need
                        || m.paths
                            .iter()
                            .any(|p| p == &need || p.rsplit('/').next() == Some(need.as_str()))
                })
            {
                return Err(format!("missing Linux dependency {need} in modules.toml").into());
            }
        }
    }
    Ok(())
}

/// The sonames of the libraries the runtime wraps, for an i386 program
/// (none for any other).
fn wrapped_sonames(
    tk: &dyn Toolkit,
    object: &relift_objfile::Object,
) -> Result<Vec<String>, BoxError> {
    Ok(manifests_of(tk, object.machine)?
        .into_iter()
        .filter(|w| !w.split())
        .flat_map(|w| {
            let aliases = relift_linux::thunks::ALIASES
                .iter()
                .filter(|(_, real)| *real == w.soname)
                .map(|(alias, _)| (*alias).to_string())
                .collect::<Vec<_>>();
            std::iter::once(w.soname).chain(aliases)
        })
        .collect())
}

/// The libraries the runtime wraps for a program of `machine`: the thunkgen
/// tables for i386, the generated GL and EGL thunks for x86-64 and AArch64.
fn manifests_of(
    tk: &dyn Toolkit,
    machine: Machine,
) -> Result<Vec<relift_linux::thunks::Wrapped>, BoxError> {
    use relift_linux::thunks::{Lp64, manifests, manifests64};
    let rt = tk.runtime_dir()?;
    Ok(match machine {
        Machine::X86 => manifests(&rt)?,
        Machine::X86_64 => manifests64(&rt, Lp64::X86_64)?,
        Machine::Aarch64 => manifests64(&rt, Lp64::Aarch64)?,
        _ => Vec::new(),
    })
}

/// The sonames of the wrapped libraries a closure uses: the ones it left out
/// and the split ones whose own copy it holds.
fn with_split(
    tk: &dyn Toolkit,
    machine: Machine,
    closure: &sysroot::Closure,
) -> Result<Vec<String>, BoxError> {
    let mut v = closure.wrapped.clone();
    if closure.libraries.is_empty() {
        return Ok(v);
    }
    for w in manifests_of(tk, machine)? {
        if w.split() && closure.libraries.iter().any(|l| l.name == w.soname) {
            v.push(w.soname);
        }
    }
    Ok(v)
}

/// The wrapped libraries named `sonames`, in slot order (sorted by soname).
fn wrapped_libs(
    tk: &dyn Toolkit,
    machine: Machine,
    sonames: &[String],
) -> Result<Vec<relift_linux::thunks::Wrapped>, BoxError> {
    if sonames.is_empty() {
        return Ok(Vec::new());
    }
    let all = manifests_of(tk, machine)?;
    let mut wanted: Vec<_> = relift_linux::thunks::wanted(&all, sonames)
        .into_iter()
        .cloned()
        .collect();
    let distinct: std::collections::BTreeSet<&str> = sonames
        .iter()
        .map(|s| relift_linux::thunks::canonical(s))
        .collect();
    if wanted.len() != distinct.len() {
        return Err(format!(
            "the runtime wraps no library for {}; run relift import again",
            sonames.join(", ")
        )
        .into());
    }
    if machine == Machine::X86
        && wanted.iter().any(|l| l.name == "egl")
        && !wanted.iter().any(|l| l.name == "gl")
        && let Some(gl) = all.into_iter().find(|l| l.name == "gl")
    {
        wanted.push(gl);
        wanted.sort_by(|a, b| a.soname.cmp(&b.soname));
    }
    Ok(wanted)
}

/// The C files the wrapped libraries `wrapped` need, in the runtime tree:
/// the support code, the OpenGL hand-written part when GL is wrapped, and
/// each library's generated thunks. They link with `-ldl -lpthread`, which
/// every Linux build already does. The runtime wraps no library for
/// PowerPC ([`manifests_of`]), so it has none.
fn thunk_sources(
    rt: &Path,
    wrapped: &[relift_linux::thunks::Wrapped],
    arch: relift_linux::cpu::Arch,
) -> Vec<PathBuf> {
    if wrapped.is_empty() {
        return Vec::new();
    }
    let lp64 = match arch {
        relift_linux::cpu::Arch::I386 => None,
        relift_linux::cpu::Arch::X64 => Some(("x86_64", "arch_x64.c")),
        relift_linux::cpu::Arch::Aarch64 => Some(("aarch64", "arch_a64.c")),
        relift_linux::cpu::Arch::Ppc
        | relift_linux::cpu::Arch::Arm
        | relift_linux::cpu::Arch::Riscv64
        | relift_linux::cpu::Arch::Riscv32
        | relift_linux::cpu::Arch::MipsO32
        | relift_linux::cpu::Arch::MipsO32El
        | relift_linux::cpu::Arch::MipsN32
        | relift_linux::cpu::Arch::MipsN32El
        | relift_linux::cpu::Arch::MipsN64
        | relift_linux::cpu::Arch::MipsN64El => return Vec::new(),
    };
    if let Some((dir, arch_c)) = lp64 {
        let core = rt.join("gpuapi/lp64");
        let mut out = vec![
            core.join("tg64.c"),
            core.join(arch_c),
            core.join("gl_hand.c"),
            core.join("egl_hand.c"),
            core.join("present.c"),
        ];
        out.extend(
            wrapped
                .iter()
                .map(|w| rt.join(format!("gpuapi/{0}/gen/{dir}/{0}.c", w.name))),
        );
        return out;
    }
    let dir = rt.join("gpuapi/i386");
    let mut out = vec![dir.join("tg.c")];
    let has = |name: &str| wrapped.iter().any(|w| w.name == name);
    if has("gl") || has("egl") {
        out.push(dir.join("gl_hand.c"));
    }
    if has("gl") {
        out.push(dir.join("glx_hand.c"));
    }
    if has("egl") {
        out.push(dir.join("egl_hand.c"));
    }
    if has("vulkan") {
        out.push(dir.join("vulkan_hand.c"));
    }
    out.extend(
        wrapped
            .iter()
            .map(|w| rt.join(relift_linux::thunks::i386_table_source(&w.name))),
    );
    out
}

/// What [`emit_cold`] made.
struct ColdMade {
    files: Vec<PathBuf>,
    unit: String,
    map: String,
}

/// Emits the cold copy of the program (`docs/abi.md` section 5.2): the
/// functions of the hot unit again, as pieces dispatch can enter at any
/// instruction, with every function the superset roots add for the words
/// discovery left out. The hot unit is untouched. Dispatch finds cold code
/// where an address is not a hot entry, so a target that only data names
/// (a return address Go computes from a table) runs lifted code too.
fn emit_cold<T: lift::Target>(
    tk: &dyn Toolkit,
    fe: &T,
    placed: &program::Placed,
    (index, lifted): (usize, &lift::Lifted),
    (cdir, emit): (&Path, &lift::Emit),
    ui: &mut Ui,
) -> Result<ColdMade, BoxError> {
    let row = ui.row(&format!("{} cold", placed.name));
    ui.begin(row, "cold");
    let granule = relift_guest::Frontend::granule(fe);
    let module = &lifted.module;
    let hot_layout = &lifted.layout;
    let sup = &lifted.superset;
    let mut hot: BTreeSet<u64> = lifted.inner.clone();
    for o in hot_layout.functions.values() {
        hot.insert(o.entry);
        hot.extend(o.pads.iter().copied());
    }
    let mut all: Vec<&relift_analyze::Outline> = hot_layout
        .functions
        .values()
        .filter(|o| {
            o.runs
                .iter()
                .any(|(first, n)| (0..u64::from(n)).any(|k| !hot.contains(&(first + granule * k))))
        })
        .chain(sup.layout.functions.values())
        .collect();
    all.sort_by_key(|o| o.entry);
    let raw = |pc: u64| fe.raw(module, pc);
    let name = |entry: u64| format!("{}_cold", program::host_name(entry));
    let heads: Vec<relift_emit::Head> = all
        .iter()
        .map(|o| relift_emit::Head {
            entry: o.entry,
            name: name(o.entry),
            guest_name: o.name.clone(),
            span: o.span(),
            pads: o.pads.clone(),
        })
        .collect();
    let lend = |ks: &[usize], each: &mut dyn FnMut(usize, &relift_emit::Function<'_>)| {
        let group: Vec<&relift_analyze::Outline> = ks.iter().map(|&k| all[k]).collect();
        let mut n = 0;
        relift_analyze::lift_each(fe, module, &group, &mut |_, f| {
            each(ks[n], &lift::emit_function(f, name(f.entry), granule, &raw));
            n += 1;
        });
    };
    let calls: Vec<relift_emit::Override> = hot_layout
        .functions
        .values()
        .map(|f| relift_emit::Override {
            entry: f.entry,
            host_fn: program::host_name(f.entry),
            may_unwind: true,
            resume_point: false,
            declare: true,
            lifted_code: true,
        })
        .collect();
    let unit = format!("{}_cold", lift::unit_symbol(index));
    let dir = cdir.join("cold").join(index.to_string());
    std::fs::create_dir_all(&dir)?;
    let mut files = Vec::new();
    let mut wrote: std::io::Result<bool> = Ok(true);
    let store = emit
        .cache
        .as_ref()
        .map(|c| {
            relift_liftcache::EmitStore::open(
                &c.emit(index, "c"),
                c.tool,
                placed.image.base,
                emit.window(),
            )
        })
        .transpose()?;
    let from = relift_emit::Stream {
        heads: &heads,
        lend: &lend,
        store: store.as_ref().map(|s| s as &dyn relift_emit::Store),
    };
    relift_emit::emit_reusing(
        fe,
        &from,
        &[],
        &relift_emit::Options {
            shard_bytes: emit.shard_bytes(),
            window: emit.window(),
            unit_name: format!("{} (cold)", placed.name),
            unit_symbol: unit.clone(),
            module_base: placed.image.base,
            enter_anywhere: Some(u64::MAX),
            entry_ranges: true,
            piece_syms: false,
            calls,
            trampoline: lifted.trampoline,
            preempt_resume: true,
            count_insns: true,
            hooks: emit.hooks_in(&from),
            ..relift_emit::Options::default()
        },
        &mut |_, _| {},
        &mut |f| {
            let path = dir.join(&f.name);
            if wrote.is_ok() {
                wrote = relift_cache::write_if_changed(&path, f.text.as_bytes());
            }
            if f.name.ends_with(".c") {
                files.push(path);
            }
        },
    );
    wrote?;
    let reuse = store.map(relift_liftcache::EmitStore::finish).transpose()?;
    relift_cache::write_if_changed(
        &dir.join(relift_emit::PRELUDE_NAME),
        relift_emit::PRELUDE.as_bytes(),
    )?;
    let sym = format!("rl_code_{}", lift::unit_symbol(index));
    let (map_text, census) = tk.code_map_c(
        fe,
        module,
        (&hot, &all),
        (&sym, &lift::unit_symbol(index), &unit, &placed.name),
    )?;
    let map_c = dir.join("codemap.c");
    relift_cache::write_if_changed(&map_c, map_text.as_bytes())?;
    files.push(map_c);
    ui.done(
        row,
        Line::new().text(format!(
            "{} cold functions, {} superset from {}; {}{}",
            noun(all.len() as u64, "function"),
            sup.layout.functions.len(),
            noun(sup.roots as u64, "root"),
            census,
            reuse.map_or_else(String::new, |r| format!(
                "; {} of {} functions' C reused",
                r.reused, r.total
            ))
        )),
    );
    Ok(ColdMade {
        files,
        unit,
        map: sym,
    })
}

/// The name a hook gives a Linux module: `main` for the executable,
/// otherwise the file name with punctuation replaced by underscores.
fn module_name(p: &program::Placed) -> String {
    if p.role == Role::Main {
        return "main".into();
    }
    let mut name: String = p
        .name
        .chars()
        .map(|c| if c.is_ascii_alphanumeric() { c } else { '_' })
        .collect();
    if name.starts_with(|c: char| c.is_ascii_digit()) {
        name.insert(0, '_');
    }
    name
}

/// `relift build` of the project in the working directory, for this host or
/// the toolkit's cross target; a `release` build for this host takes the
/// release compiler.
///
/// # Errors
///
/// No import, a file that does not parse, a target whose tools are missing,
/// or a failed compile or link.
pub fn build(tk: &mut dyn Toolkit, release: bool, ui: &mut Ui) -> Result<Built, BoxError> {
    let p = project(&*tk)?;
    let (name, host_out) = tk.project_out()?;
    if tk.cross_requested() {
        let machine = p
            .inputs
            .first()
            .and_then(|i| elf::parse(&i.bytes).ok())
            .map_or(Machine::Aarch64, |o| o.machine);
        tk.prepare_cross(&name, reservation(machine))?;
    }
    let cross = tk.cross_name();
    let out = match cross {
        Some(c) => host_out.with_file_name(c),
        None => host_out,
    };
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {} KiB, {})",
        p.title,
        p.inputs.iter().map(|i| i.bytes.len()).sum::<usize>() / 1024,
        cross.map_or_else(
            || format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH),
            str::to_string
        )
    ));
    let machine = p
        .inputs
        .first()
        .and_then(|i| elf::parse(&i.bytes).ok())
        .map_or(Machine::Aarch64, |o| o.machine);
    let wrapped = wrapped_libs(&*tk, machine, &p.wrapped)?;
    let mut program =
        program::place_with(p.inputs, p.data, &wrapped).map_err(|e| format!("{}: {e}", p.title))?;
    program.root = p.root.clone();
    let named_modules: Vec<_> = program
        .modules
        .iter()
        .map(|p| (module_name(p), p.image.base, p.image.bytes.len() as u64))
        .collect();
    let names: Vec<_> = named_modules.iter().map(|(n, _, _)| n.as_str()).collect();
    let mods = tk.hook_mods(HookCpu::A64, &names)?;
    if !mods.is_empty() {
        if machine != Machine::Aarch64 {
            return Err("Linux bundled code hooks support only AArch64".into());
        }
        let distinct: BTreeSet<_> = names.iter().copied().collect();
        if distinct.len() != names.len() {
            return Err("Linux bundled hooks need unambiguous module names".into());
        }
    }
    let bases: Vec<_> = named_modules
        .iter()
        .map(|(n, b, _)| (n.clone(), *b))
        .collect();
    let hook_src = |entry, insts: &[(u64, bool)]| {
        mods.hooks_of(entry, insts, &|m, off| {
            let (_, base, size) = named_modules.iter().find(|(n, _, _)| n == m)?;
            (off < *size).then(|| base.checked_add(off)).flatten()
        })
    };
    program.bundled_mods = !mods.is_empty();
    let placed = &program.modules;
    // The image id names the lifted code, so it covers the CPU it was lifted for.
    let mut all = format!("{:?}", p.cpu).into_bytes();
    all.push(0);
    for m in placed {
        all.extend_from_slice(m.name.as_bytes());
        all.push(0);
        all.extend_from_slice(&relift_stage::sha256(&m.file));
    }
    for d in &program.data {
        all.extend_from_slice(&relift_stage::sha256(&d.bytes));
    }
    let id = relift_stage::sha256(&all);
    let spans: Vec<(String, u64, u64)> = placed
        .iter()
        .map(|m| (m.name.clone(), m.image.base, m.image.bytes.len() as u64))
        .collect();
    // The program's files go to disk now: the lift holds none of them.
    let mut file_sources = Vec::new();
    program::spill_files(&mut program, |f| {
        let path = cdir.join(&f.name);
        if f.name.ends_with(".c") {
            file_sources.push(path.clone());
        }
        relift_cache::write_if_changed(&path, &f.bytes).map(drop)
    })?;
    let placed = &program.modules;
    let rows: Vec<usize> = placed.iter().map(|m| ui.row(&m.name)).collect();
    let failed: std::sync::Mutex<Option<String>> = std::sync::Mutex::new(None);
    let write = |i: usize, f: relift_emit::File| {
        let udir = cdir.join("unit").join(i.to_string());
        let wrote = std::fs::create_dir_all(&udir)
            .and_then(|()| relift_cache::write_if_changed(&udir.join(&f.name), f.text.as_bytes()));
        if let Err(e) = wrote {
            let mut first = failed
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            first.get_or_insert_with(|| format!("{}: {e}", udir.join(&f.name).display()));
        }
    };
    let settings = tk.emit_settings();
    let (lifted_build, native) = tk.execution()?;
    if native {
        use relift_cpu_x86::native::{Boundary, Transfer, plan};
        if !cfg!(all(target_os = "linux", target_arch = "x86_64"))
            || cross.is_some()
            || program.arch != relift_linux::cpu::Arch::X64
            || placed.iter().skip(1).any(|m| m.role != program::Role::Vdso)
        {
            return Err(
                "native-x64-unavailable: need one static x86-64 ELF on Linux x86-64".into(),
            );
        }
        let o = &placed[0].object;
        for rx in o.segments.iter().filter(|s| s.perm.exec && s.mem_size != 0) {
            if o.segments.iter().any(|s| {
                s.perm.write
                    && s.mem_size != 0
                    && s.addr / 4096 < (rx.addr + rx.mem_size).div_ceil(4096)
                    && rx.addr / 4096 < (s.addr + s.mem_size).div_ceil(4096)
            }) {
                return Err("native-x64-writable-code".into());
            }
        }
        let s = o
            .segments
            .iter()
            .find(|s| s.perm.exec && s.contains(o.entry))
            .ok_or("native-x64-unproved-edge: entry")?;
        let text = s
            .data
            .get((o.entry - s.addr) as usize..)
            .ok_or("native-x64-unproved-edge: text")?;
        let region = plan(o.entry, text, |t| match t {
            Transfer::Syscall(1) => Some(Boundary::Resume),
            Transfer::Syscall(60 | 231) => Some(Boundary::Exit),
            _ => None,
        })?;
        let source = region.unit(
            id,
            r#"static int native_service(rl_ctx *c, uint8_t *mem, uint64_t slot)
{
    if (slot) return -1;
    return rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL);
}
"#,
        );
        relift_cache::write_if_changed(&cdir.join("native.bin"), &region.code)?;
        let path = cdir.join("native.c");
        relift_cache::write_if_changed(&path, source.as_bytes())?;
        file_sources.push(path);
    }
    let emit = lift::Emit {
        hooks: program
            .bundled_mods
            .then_some(&hook_src as relift_emit::HookSource<'_>),
        redirects: Default::default(),
        x86_ordered: tk.weakly_ordered(),
        force_trampoline: settings.trampoline,
        cold: settings.cold,
        shard_bytes: settings.shard_bytes,
        cache: Some(relift_liftcache::Dir {
            path: out.clone(),
            tool: relift_liftcache::sha256(tk.lift_hash("linux").unwrap_or_default().as_bytes()),
        }),
    };
    relift_proc::memlog::phase("load");
    let results = if lifted_build {
        discover_elf(ui, &rows, |on| {
            lift::lift_program_taking_progress(
                &mut program.modules,
                (program.arch, p.cpu),
                id,
                &emit,
                &write,
                on,
            )
        })
        .map_err(|e| format!("{}: {e}", p.title))?
    } else {
        Vec::new()
    };
    let placed = &program.modules;
    if let Some(e) = failed
        .into_inner()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
    {
        return Err(e.into());
    }
    let mut files = Vec::new();
    let mut units = Vec::new();
    if native {
        units.push("rl_unit_native".to_owned());
    }
    let mut maps = Vec::new();
    let mut list = String::new();
    let (mut functions, mut instructions, mut not_lifted) = (0, 0, 0);
    let reason = results.first().and_then(|l| l.reason.clone());
    let trampoline = results.first().is_some_and(|l| l.trampoline);
    // Each module's lifted state goes once its cold copy is emitted.
    for (i, lifted) in results.into_iter().enumerate() {
        let lifted = &lifted;
        let udir = cdir.join("unit").join(i.to_string());
        std::fs::create_dir_all(&udir)?;
        for name in &lifted.files {
            if name.ends_with(".c") {
                files.push(udir.join(name));
            }
        }
        relift_cache::write_if_changed(
            &udir.join(relift_emit::PRELUDE_NAME),
            relift_emit::PRELUDE.as_bytes(),
        )?;
        for u in &lifted.unlifted {
            list.push_str(&format!(
                "{}\t{:08x}  {}\n",
                placed[i].name, u.at, u.failure.message
            ));
        }
        units.push(lift::unit_symbol(i));
        if settings.cold {
            let made = match program.arch {
                relift_linux::cpu::Arch::Aarch64 => emit_cold(
                    &*tk,
                    &lift::frontend(p.cpu),
                    &placed[i],
                    (i, lifted),
                    (&cdir, &emit),
                    ui,
                )?,
                relift_linux::cpu::Arch::I386 => emit_cold(
                    &*tk,
                    &lift::frontend_i386().ordered(emit.x86_ordered),
                    &placed[i],
                    (i, lifted),
                    (&cdir, &emit),
                    ui,
                )?,
                relift_linux::cpu::Arch::X64 => emit_cold(
                    &*tk,
                    &lift::frontend_x64().ordered(emit.x86_ordered),
                    &placed[i],
                    (i, lifted),
                    (&cdir, &emit),
                    ui,
                )?,
                relift_linux::cpu::Arch::Ppc => emit_cold(
                    &*tk,
                    &lift::frontend_ppc(),
                    &placed[i],
                    (i, lifted),
                    (&cdir, &emit),
                    ui,
                )?,
                relift_linux::cpu::Arch::Riscv64 => emit_cold(
                    &*tk,
                    &relift_linux::riscv::RV64,
                    &placed[i],
                    (i, lifted),
                    (&cdir, &emit),
                    ui,
                )?,
                relift_linux::cpu::Arch::MipsO32
                | relift_linux::cpu::Arch::MipsO32El
                | relift_linux::cpu::Arch::MipsN32
                | relift_linux::cpu::Arch::MipsN32El
                | relift_linux::cpu::Arch::MipsN64
                | relift_linux::cpu::Arch::MipsN64El => emit_cold(
                    &*tk,
                    &relift_linux::mips::Mips::for_object(&placed[0].object),
                    &placed[i],
                    (i, lifted),
                    (&cdir, &emit),
                    ui,
                )?,
                relift_linux::cpu::Arch::Riscv32 => emit_cold(
                    &*tk,
                    &relift_linux::riscv::RV32,
                    &placed[i],
                    (i, lifted),
                    (&cdir, &emit),
                    ui,
                )?,
                relift_linux::cpu::Arch::Arm => emit_cold(
                    &*tk,
                    &relift_linux::arm::ArmLinux::for_object(&placed[0].object)?,
                    &placed[i],
                    (i, lifted),
                    (&cdir, &emit),
                    ui,
                )?,
            };
            files.extend(made.files);
            units.push(made.unit);
            maps.push(made.map);
        }
        functions += lifted.functions;
        instructions += lifted.instructions;
        not_lifted += lifted.unlifted.len();
        ui.done(
            rows[i],
            Line::new().text(format!(
                "{}, {}, {} not lifted; outlines {}, {} of {} functions' C reused",
                noun(lifted.functions as u64, "function"),
                noun(lifted.instructions as u64, "instruction"),
                lifted.unlifted.len(),
                if lifted.cached { "cached" } else { "found" },
                lifted.reuse.reused,
                lifted.reuse.total
            )),
        );
    }
    mods.check_placed()?;
    relift_proc::memlog::phase("cold emit");
    if relift_proc::memlog::stop() {
        return Err("stopped after the lift (RELIFT_MEM_LOG=stop)".into());
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    ui.note(&Line::new().text(match &reason {
        Some(why) => format!("returns: trampoline mode ({why})"),
        None => {
            "returns: direct (every stack pointer write is relative to the entry value)".to_string()
        }
    }));
    let mut prog = file_sources;
    for f in program::program_files(
        &program,
        p.cpu,
        &p.exec_path,
        (&units, &maps),
        id,
        trampoline,
    ) {
        let path = cdir.join(&f.name);
        relift_cache::write_if_changed(&path, &f.bytes)?;
        if f.name.ends_with(".c") {
            prog.push(path);
        }
    }
    prog.extend(thunk_sources(
        &tk.runtime_dir()?,
        &program.wrapped,
        program.arch,
    ));
    if let Some(table) = mods.table_c(&bases) {
        prog.extend(mods.write_units(&cdir.join("mods"), &bases, false)?);
        let path = cdir.join("mod_settings.c");
        relift_cache::write_if_changed(
            &path,
            format!("{table}\n{}", mods.settings_c()).as_bytes(),
        )?;
        prog.push(path);
    }
    let mut doc = tk.info();
    doc.identity.platform = "linux".into();
    doc.identity.names = std::iter::once(("default".to_string(), p.title.clone())).collect();
    doc.identity.default_language = doc.identity.first_language();
    doc.save = Save {
        kind: "none".into(),
        ..Save::default()
    };
    doc.mods.bundled = mods.bundled_keys();
    tk.stamp(&mut doc)?;
    prog.push(tk.write_info(&cdir, &doc)?);
    let interpret = tk.interpret_update(&spans)?;
    if !interpret.is_empty() {
        ui.note(&Line::new().text(format!(
            "interpreted: {} lifted functions that write their own code ([interpret] in relift.toml)",
            interpret.len()
        )));
    }
    // The run-time code engine: A64 and IA-32 programs link it; x86-64
    // and PowerPC Linux programs have none yet (no glue, no library).
    let rt = tk.runtime_dir()?;
    let engine = match program.arch {
        relift_linux::cpu::Arch::Aarch64 => Some((
            relift_rtcode::glue::c_glue(
                &relift_cpu_arm64::frontend::Arm64 { cpu: p.cpu.cpu() },
                &interpret,
            ),
            "arm64",
        )),
        relift_linux::cpu::Arch::I386 => Some((
            relift_rtcode::glue::c_glue(&relift_cpu_x86::X86, &interpret),
            "x86",
        )),
        relift_linux::cpu::Arch::X64
        | relift_linux::cpu::Arch::Ppc
        | relift_linux::cpu::Arch::Arm
        | relift_linux::cpu::Arch::Riscv64
        | relift_linux::cpu::Arch::Riscv32
        | relift_linux::cpu::Arch::MipsO32
        | relift_linux::cpu::Arch::MipsO32El
        | relift_linux::cpu::Arch::MipsN32
        | relift_linux::cpu::Arch::MipsN32El
        | relift_linux::cpu::Arch::MipsN64
        | relift_linux::cpu::Arch::MipsN64El => None,
    };
    let mut libs = Vec::new();
    if let Some((text, feature)) = engine {
        let glue = cdir.join("rtcode.c");
        relift_cache::write_if_changed(&glue, text.as_bytes())?;
        prog.push(glue);
        libs.push(tk.rtcode_library(&rt, feature)?);
    }
    tk.compile_with(
        (&out, &cdir),
        (&files, &prog),
        layers_of(program.arch),
        (None, &libs),
        release,
        ui,
    )?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {functions} functions, {instructions} instructions lifted, {not_lifted} not lifted, {} in all",
        duration(ui.elapsed())
    )));
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title: String::new(),
        screenfx_llvm: false,
    })
}

/// `relift run`: builds, then runs the program with `args`, with the log of
/// lifted functions that write their own code in the
/// project directory. Returns the program's exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(tk: &mut dyn Toolkit, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, false, ui)?;
    let log = std::env::current_dir()?.join(tk.interpret_log());
    let status = relift_proc::command(&built.exe)
        .args(args)
        .env("RELIFT_SELF_WRITE_LOG", &log)
        .status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod original_tests {
    use super::*;

    #[cfg(unix)]
    #[test]
    fn an_imported_guest_path_keeps_a_literal_backslash() {
        let dir = std::env::temp_dir().join(format!("relift-path-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join(r"guest\name");
        relift_cache::write_if_changed(&path, &[]).unwrap();
        let guest = guest_path(&path).unwrap();
        std::fs::remove_dir_all(dir).unwrap();
        assert!(
            AsRef::<[u8]>::as_ref(&guest).ends_with(br"/guest\name"),
            "{guest:?}"
        );
    }

    #[cfg(unix)]
    #[test]
    fn an_imported_guest_path_keeps_non_utf8_bytes() {
        use std::os::unix::ffi::OsStrExt;

        let dir = std::env::temp_dir().join(format!("relift-byte-path-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join(std::ffi::OsStr::from_bytes(b"guest\xff"));
        relift_cache::write_if_changed(&path, &[]).unwrap();
        let guest = guest_path(&path).unwrap();
        std::fs::remove_dir_all(dir).unwrap();
        assert!(
            AsRef::<[u8]>::as_ref(&guest).ends_with(b"/guest\xff"),
            "{guest:?}"
        );
    }

    fn dynamic_elf() -> Vec<u8> {
        let mut elf = vec![0u8; 128];
        elf[..7].copy_from_slice(b"\x7fELF\x02\x01\x01");
        elf[16] = 2;
        elf[18] = 62;
        elf[20] = 1;
        elf[32] = 64;
        elf[52] = 64;
        elf[54] = 56;
        elf[56] = 1;
        elf[64] = 3;
        elf[72] = 120;
        elf[96] = 8;
        elf[120..].copy_from_slice(b"/lib/ld\0");
        elf
    }

    #[test]
    fn dynamic_original_needs_the_interpreter_at_its_guest_path() {
        let elf = dynamic_elf();
        let main = Input {
            name: "example".into(),
            role: Role::Main,
            paths: Vec::new(),
            bytes: elf,
        };
        let err = check_modules(&[main], &[]).unwrap_err();
        assert!(err.to_string().contains("/lib/ld"));
    }

    #[test]
    fn dynamic_original_reads_modules_from_the_bound_import_dir() {
        let dir = std::env::temp_dir().join(format!("relift-modules-{}", std::process::id()));
        std::fs::create_dir_all(dir.join(MODULES_DIR)).unwrap();
        let elf = dynamic_elf();
        let picked = dir.join("picked");
        relift_cache::write_if_changed(&picked, &elf).unwrap();
        relift_cache::write_if_changed(&dir.join(PROGRAM_FILE), &elf).unwrap();
        relift_cache::write_if_changed(&dir.join(MODULES_DIR).join("ld"), &elf).unwrap();
        let modules = format!(
            "exec_path='/bin/demo'\n[[module]]\nname='ld'\nfile='ld'\nrole='interpreter'\npaths=['/lib/ld']\nsha256='{}'",
            relift_stage::sha256_hex(&elf)
        );
        relift_cache::write_if_changed(&dir.join(MODULES_FILE), modules.as_bytes()).unwrap();
        let game = "import_dir='obsolete'\nprogram='/bin/demo'"
            .parse()
            .unwrap();
        let originals = [
            ("game.program".into(), picked),
            ("game.import_dir".into(), dir.clone()),
        ]
        .into();
        let dir_only = [("game.import_dir".into(), dir.clone())].into();
        for bindings in [&originals, &dir_only] {
            let p = load_project(&game, bindings).unwrap();
            assert_eq!(p.inputs.len(), 2);
            assert_eq!(p.inputs[1].paths, ["/lib/ld"]);
            for (bad, message) in [
                (
                    modules.replace("/bin/demo", "/bin/other"),
                    "exec_path does not match",
                ),
                (
                    modules.replace("/lib/ld", "/bad/ld"),
                    "missing Linux interpreter",
                ),
            ] {
                relift_cache::write_if_changed(&dir.join(MODULES_FILE), bad.as_bytes()).unwrap();
                let error = load_project(&game, bindings).err().expect(message);
                assert!(error.to_string().contains(message), "{error}");
                relift_cache::write_if_changed(&dir.join(MODULES_FILE), modules.as_bytes())
                    .unwrap();
            }
        }
        relift_cache::write_if_changed(&dir.join(MODULES_DIR).join("ld"), b"changed").unwrap();
        let error = load_project(&game, &originals).err().unwrap();
        assert!(error.to_string().contains("changed since the import"));
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn static_original_ignores_old_modules_and_keeps_guest_path() {
        let dir = std::env::temp_dir().join(format!("relift-original-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("picked");
        let mut elf = vec![0u8; 120];
        elf[..7].copy_from_slice(b"\x7fELF\x02\x01\x01");
        elf[16] = 2;
        elf[18] = 62;
        elf[20] = 1;
        elf[32] = 64;
        elf[52] = 64;
        elf[54] = 56;
        elf[56] = 1;
        elf[64] = 1;
        elf[68] = 5;
        elf[96] = 120;
        elf[104] = 120;
        relift_cache::write_if_changed(&path, &elf).unwrap();
        relift_cache::write_if_changed(&dir.join(PROGRAM_FILE), b"stale").unwrap();
        relift_cache::write_if_changed(&dir.join(MODULES_FILE), b"[[module]]\nrole='data'")
            .unwrap();
        let mut game: toml::Table = "program='/usr/bin/example'".parse().unwrap();
        game.insert(
            "program_sha256".into(),
            relift_stage::sha256_hex(&elf).to_uppercase().into(),
        );
        let originals = [("game.program".into(), path)].into();
        let p = load_project(&game, &originals).unwrap();
        assert_eq!(p.inputs[0].bytes, elf);
        game.insert("import_dir".into(), dir.to_str().unwrap().into());
        let p = load_project(&game, &originals).unwrap();
        assert_eq!(p.exec_path, b"/usr/bin/example");
        assert_eq!(p.inputs.len(), 1);
        assert!(p.data.is_empty());
        game.insert(
            "program_sha256".into(),
            relift_stage::sha256_hex(b"stale").into(),
        );
        let error = load_project(&game, &originals).err().unwrap();
        assert!(error.to_string().contains("game.program_sha256"));
        assert_eq!(std::fs::read(dir.join(PROGRAM_FILE)).unwrap(), b"stale");
        std::fs::remove_dir_all(dir).unwrap();
    }
}

#[cfg(test)]
mod layer_tests {
    use super::*;

    #[test]
    fn the_i386_build_compiles_the_x86_layer_and_skips_the_arm64_files() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime");
        assert!(root.join("cpus/x86/x86.c").is_file());
        assert!(LINUX_LAYERS_I386.dirs.contains(&"cpus/x86"));
        assert!(!LINUX_LAYERS_I386.dirs.contains(&"cpus/arm64"));
        for s in LINUX_LAYERS_I386.skip {
            assert!(root.join(s).is_file(), "{s}");
        }
        assert_eq!(
            layers_of(relift_linux::cpu::Arch::I386).cache,
            LINUX_LAYERS_I386.cache
        );
        assert_ne!(
            layers_of(relift_linux::cpu::Arch::Aarch64).cache,
            LINUX_LAYERS_I386.cache
        );
    }

    #[test]
    fn the_x86_64_build_compiles_the_x64_layer_and_skips_the_other_architectures_files() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime");
        assert!(root.join("cpus/x64/x64.c").is_file());
        assert!(LINUX_LAYERS_X64.dirs.contains(&"cpus/x64"));
        for s in LINUX_LAYERS_X64.skip {
            assert!(root.join(s).is_file(), "{s}");
        }
        assert!(
            !LINUX_LAYERS_X64
                .skip
                .iter()
                .any(|s| s.ends_with("arch_x64.c"))
        );
        for other in [&LINUX_LAYERS, &LINUX_LAYERS_I386] {
            assert!(other.skip.iter().any(|s| s.ends_with("arch_x64.c")));
        }
        assert_eq!(
            layers_of(relift_linux::cpu::Arch::X64).cache,
            LINUX_LAYERS_X64.cache
        );
    }

    #[test]
    fn the_aarch64_build_skips_the_i386_files_and_they_exist() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime");
        for s in LINUX_LAYERS.skip {
            assert!(root.join(s).is_file(), "{s}");
        }
        assert!(LINUX_LAYERS.skip.iter().any(|s| s.ends_with("arch_i386.c")));
        assert!(
            !LINUX_LAYERS
                .skip
                .iter()
                .any(|s| s.ends_with("arch_arm64.c"))
        );
    }
}

#[cfg(test)]
mod thunk_tests {
    use super::*;
    use relift_linux::thunks::Wrapped;

    fn lib(name: &str) -> Wrapped {
        Wrapped {
            name: name.into(),
            soname: format!("lib{name}.so.1"),
            functions: Vec::new(),
            lifted: Vec::new(),
            guest_calls: Vec::new(),
        }
    }

    #[test]
    fn the_thunk_sources_are_the_support_code_and_each_wrapped_librarys_table() {
        let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime");
        assert!(thunk_sources(&rt, &[], relift_linux::cpu::Arch::I386).is_empty());
        assert!(thunk_sources(&rt, &[lib("gl")], relift_linux::cpu::Arch::Ppc).is_empty());
        let sources = thunk_sources(
            &rt,
            &[lib("egl"), lib("gl"), lib("vulkan")],
            relift_linux::cpu::Arch::I386,
        );
        let names: Vec<_> = sources
            .iter()
            .map(|p| p.strip_prefix(&rt).unwrap().display().to_string())
            .collect();
        assert_eq!(
            names,
            [
                "gpuapi/i386/tg.c",
                "gpuapi/i386/gl_hand.c",
                "gpuapi/i386/glx_hand.c",
                "gpuapi/i386/egl_hand.c",
                "gpuapi/i386/vulkan_hand.c",
                "gpuapi/egl/gen/i386/egl.c",
                "gpuapi/gl/gen/i386/gl.c",
                "gpuapi/vk/gen/i386/vki.c",
            ]
        );
        for f in sources {
            assert!(f.is_file(), "{}", f.display());
        }
    }

    #[test]
    fn a_64_bit_guest_links_every_support_file_of_the_lp64_thunks() {
        let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../runtime");
        let core = rt.join("gpuapi/lp64");
        for (arch, own, other) in [
            (relift_linux::cpu::Arch::X64, "arch_x64.c", "arch_a64.c"),
            (relift_linux::cpu::Arch::Aarch64, "arch_a64.c", "arch_x64.c"),
        ] {
            let got = thunk_sources(&rt, &[lib("gl"), lib("egl")], arch);
            let mut want: Vec<_> = std::fs::read_dir(&core)
                .unwrap()
                .map(|e| e.unwrap().path())
                .filter(|p| p.extension().is_some_and(|x| x == "c"))
                .filter(|p| !p.ends_with(other))
                .collect();
            want.sort();
            for f in &want {
                assert!(got.contains(f), "{arch:?}: {} is not linked", f.display());
            }
            assert!(got.iter().any(|p| p.ends_with(own)));
            assert!(!got.iter().any(|p| p.ends_with(other)));
            for f in &got {
                assert!(f.is_file(), "{}", f.display());
            }
        }
    }
}
