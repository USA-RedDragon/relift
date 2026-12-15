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

use relift_linux::lift;
use relift_linux::program::{self, Input, Role};
use relift_linux::sysroot::{self, Sysroot};
use relift_objfile::{Machine, elf};

use relift_progress::{Line, Paint, duration, noun};

use crate::cross;
use crate::import::BoxError;
use crate::layers::{Layers, compile_layers};
use crate::settings::Settings;
use crate::ui::Ui;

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
/// build uses [`crate::build::RELEASE_LIFTED_OPT`].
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
    cx16: false,
    share_lifted: true,
    skip: &[
        "guests/linux/arch_arm64.c",
        "guests/linux/arch_x64.c",
        "guests/linux/vdso_x64.c",
        "guests/linux/arch_ppc.c",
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
    ],
    ..Layers::BASE
};

/// The runtime layers of a program's architecture.
fn layers_of(arch: relift_linux::cpu::Arch) -> &'static Layers {
    match arch {
        relift_linux::cpu::Arch::Aarch64 => &LINUX_LAYERS,
        relift_linux::cpu::Arch::I386 => &LINUX_LAYERS_I386,
        relift_linux::cpu::Arch::X64 => &LINUX_LAYERS_X64,
        relift_linux::cpu::Arch::Ppc => &LINUX_LAYERS_PPC,
    }
}

/// The largest file read to check whether it is an executable.
const MAX_IMAGE: u64 = 1 << 30;

/// The guest address space a Linux program for `machine` reserves at start,
/// at the least: for A64, 36 bits when the host refuses 39
/// (`runtime/guests/linux/start.c`). An i386 guest's is its 4 GiB and an
/// x86-64 guest's the same 36-bit fallback; a 32-bit PowerPC guest's its
/// 4 GiB and a 64-bit one's the 36-bit fallback.
#[must_use]
pub fn reservation(machine: Machine) -> u64 {
    match machine {
        Machine::X86 | Machine::Ppc => 1 << 32,
        Machine::Aarch64 | Machine::X86_64 | Machine::Ppc64 | Machine::Other(_) => 1 << 36,
    }
}

/// Whether `path` is an aarch64, i386, x86-64 or 32-bit PowerPC ELF
/// executable or shared object.
#[must_use]
pub fn is_executable(path: &Path) -> bool {
    if !path.is_file() || std::fs::metadata(path).is_ok_and(|m| m.len() > MAX_IMAGE) {
        return false;
    }
    std::fs::read(path).is_ok_and(|b| {
        elf::is_elf(&b)
            && elf::parse(&b).is_ok_and(|o| {
                matches!(
                    o.machine,
                    Machine::Aarch64 | Machine::X86 | Machine::X86_64 | Machine::Ppc
                )
            })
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
fn guest_path(path: &Path) -> Result<String, BoxError> {
    let source = crate::paths::canonical(path)?;
    Ok(source.to_string_lossy().replace('\\', "/"))
}

pub(crate) fn sha_hex(bytes: &[u8]) -> String {
    relift_switch_formats::sha256(bytes)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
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
    settings: &Settings,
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
    if let Some(r) = &root
        && let Some(rest) = exec.strip_prefix(r.trim_end_matches('/'))
        && rest.starts_with('/')
    {
        exec = rest.to_string();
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
        let origin = sysroot::normalize(&exec);
        let origin = origin
            .rsplit_once('/')
            .map_or("/", |(d, _)| if d.is_empty() { "/" } else { d });
        let root =
            Sysroot::new(dir)?.with_overlay(origin, path.parent().unwrap_or(Path::new(".")))?;
        let extra = sysroot::expand_extra(&root, extra, object.machine)?;
        let wrapped = wrapped_sonames(settings, &object)?;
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
        settings,
        object.machine,
        &with_split(settings, object.machine, &closure)?,
    )?;
    program::place_with(inputs, Vec::new(), &wrapped)
        .map_err(|e| format!("{}: {e}", path.display()))?;
    let out = crate::import::import_dir(settings, Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(PROGRAM_FILE), &bytes)?;
    let mods = out.join(MODULES_DIR);
    if mods.exists() {
        std::fs::remove_dir_all(&mods)?;
    }
    let mut manifest = format!("exec_path = {}\n", quote(&exec));
    if dynamic && let Some(r) = &root {
        manifest.push_str(&format!("sysroot = {}\n", quote(r)));
    }
    let all_wrapped = with_split(settings, object.machine, &closure)?;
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
            sha_hex(bytes),
            paths.join(", ")
        ));
        count += 1;
        size += bytes.len();
    }
    relift_cache::write_if_changed(&out.join(MODULES_FILE), manifest.as_bytes())?;
    let sha = sha_hex(&bytes);
    let title = path
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("program")
        .to_string();
    let entry = crate::kind::desktop_entry(path, sysroot_dir);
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
        quote(&exec),
    );
    let wrote = crate::projectfile::write_stub(Path::new(crate::projectfile::FILE), &text)?;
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

struct Project {
    wrapped: Vec<String>,
    inputs: Vec<Input>,
    data: Vec<program::Data>,
    exec_path: String,
    title: String,
    /// The import's sysroot, the guest's root file system.
    root: Option<String>,
    /// `game.cpu`: the CPU the program is lifted for.
    cpu: relift_linux::cpu::GuestCpu,
}

fn project() -> Result<Project, BoxError> {
    let g = project_table().ok_or("relift.toml has no [game]")?;
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let dir = PathBuf::from(s("import_dir").ok_or("relift.toml has no game.import_dir")?);
    let path = dir.join(PROGRAM_FILE);
    let bytes = std::fs::read(&path)
        .map_err(|e| format!("{}: {e}; run relift import again", path.display()))?;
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
    let mut exec_path = s("program").unwrap_or_else(|| "/program".into());
    let mut root = None;
    let list = dir.join(MODULES_FILE);
    if list.exists() {
        let text = std::fs::read_to_string(&list)?;
        let t: toml::Table = text
            .parse()
            .map_err(|e| format!("{}: {e}", list.display()))?;
        if let Some(p) = t.get("exec_path").and_then(|v| v.as_str()) {
            exec_path = p.into();
        }
        root = t.get("sysroot").and_then(|v| v.as_str()).map(String::from);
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
            if sha_hex(&bytes) != want {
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

/// The sonames of the libraries the runtime wraps, for an i386 program
/// (none for any other).
fn wrapped_sonames(
    settings: &Settings,
    object: &relift_objfile::Object,
) -> Result<Vec<String>, BoxError> {
    Ok(manifests_of(settings, object.machine)?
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
    settings: &Settings,
    machine: Machine,
) -> Result<Vec<relift_linux::thunks::Wrapped>, BoxError> {
    use relift_linux::thunks::{Lp64, manifests, manifests64};
    let rt = crate::build::runtime_dir(settings);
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
    settings: &Settings,
    machine: Machine,
    closure: &sysroot::Closure,
) -> Result<Vec<String>, BoxError> {
    let mut v = closure.wrapped.clone();
    if closure.libraries.is_empty() {
        return Ok(v);
    }
    for w in manifests_of(settings, machine)? {
        if w.split() && closure.libraries.iter().any(|l| l.name == w.soname) {
            v.push(w.soname);
        }
    }
    Ok(v)
}

/// The wrapped libraries named `sonames`, in slot order (sorted by soname).
fn wrapped_libs(
    settings: &Settings,
    machine: Machine,
    sonames: &[String],
) -> Result<Vec<relift_linux::thunks::Wrapped>, BoxError> {
    if sonames.is_empty() {
        return Ok(Vec::new());
    }
    let all = manifests_of(settings, machine)?;
    let wanted: Vec<_> = relift_linux::thunks::wanted(&all, sonames)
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
        relift_linux::cpu::Arch::Ppc => return Vec::new(),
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
    let dir = rt.join("guests/linux/thunks");
    let mut out = vec![dir.join("tg.c")];
    for hand in ["gl", "sdl2"] {
        if wrapped.iter().any(|w| w.name == hand) {
            out.push(dir.join(format!("{hand}_hand.c")));
        }
    }
    out.extend(
        wrapped
            .iter()
            .map(|w| dir.join(format!("gen/{0}/tg_{0}.c", w.name))),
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
    let map = crate::total::code_map(fe, module, &hot, &all)?;
    let sym = format!("rl_code_{}", lift::unit_symbol(index));
    let map_c = dir.join("codemap.c");
    relift_cache::write_if_changed(
        &map_c,
        crate::total::code_map_c(
            relift_guest::Frontend::abi_headers(fe),
            &map,
            &sym,
            &lift::unit_symbol(index),
            &unit,
            &placed.name,
        )
        .as_bytes(),
    )?;
    files.push(map_c);
    ui.done(
        row,
        Line::new().text(format!(
            "{} cold functions, {} superset from {}; {}{}",
            noun(all.len() as u64, "function"),
            sup.layout.functions.len(),
            noun(sup.roots as u64, "root"),
            map.census.line(),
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

/// What a build made.
pub struct Built {
    /// The program.
    pub exe: PathBuf,
}

/// `relift build` of the project in the working directory, for this host or
/// for `target`; a `release` build for this host takes the release
/// compiler.
///
/// # Errors
///
/// No import, a file that does not parse, a target whose tools are missing,
/// or a failed compile or link.
pub fn build(
    settings: &Settings,
    release: bool,
    target: Option<cross::Target>,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    let p = project()?;
    let (name, host_out) = crate::build::project_out(settings)?;
    let cross = target
        .map(|t| {
            let machine = p
                .inputs
                .first()
                .and_then(|i| elf::parse(&i.bytes).ok())
                .map_or(Machine::Aarch64, |o| o.machine);
            cross::Build::prepare(settings, t, &name, reservation(machine))
        })
        .transpose()?;
    let out = match &cross {
        Some(c) => host_out.with_file_name(c.name()),
        None => host_out,
    };
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {} KiB, {})",
        p.title,
        p.inputs.iter().map(|i| i.bytes.len()).sum::<usize>() / 1024,
        cross.as_ref().map_or_else(
            || format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH),
            |c| c.name().to_string()
        )
    ));
    let machine = p
        .inputs
        .first()
        .and_then(|i| elf::parse(&i.bytes).ok())
        .map_or(Machine::Aarch64, |o| o.machine);
    let wrapped = wrapped_libs(settings, machine, &p.wrapped)?;
    let mut program =
        program::place_with(p.inputs, p.data, &wrapped).map_err(|e| format!("{}: {e}", p.title))?;
    program.root = p.root.clone();
    let placed = &program.modules;
    // The image id names the lifted code, so it covers the CPU it was lifted for.
    let mut all = format!("{:?}", p.cpu).into_bytes();
    all.push(0);
    for m in placed {
        all.extend_from_slice(m.name.as_bytes());
        all.push(0);
        all.extend_from_slice(&relift_switch_formats::sha256(&m.file));
    }
    for d in &program.data {
        all.extend_from_slice(&relift_switch_formats::sha256(&d.bytes));
    }
    let id = relift_switch_formats::sha256(&all);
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
    for &row in &rows {
        ui.begin(row, "lift");
    }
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
    let emit = lift::Emit {
        force_trampoline: settings.emit.trampoline,
        cold: settings.emit.cold,
        shard_bytes: (settings.emit.shard_kib as usize).max(1) << 10,
        cache: Some(relift_liftcache::Dir {
            path: out.clone(),
            tool: crate::mods::cache::lift_hash_linux(),
        }),
    };
    relift_proc::memlog::phase("load");
    let results = lift::lift_program_taking(
        &mut program.modules,
        (program.arch, p.cpu),
        id,
        &emit,
        &write,
    )
    .map_err(|e| format!("{}: {e}", p.title))?;
    let placed = &program.modules;
    if let Some(e) = failed
        .into_inner()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
    {
        return Err(e.into());
    }
    let mut files = Vec::new();
    let mut units = Vec::new();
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
        if settings.emit.cold {
            let made = match program.arch {
                relift_linux::cpu::Arch::Aarch64 => emit_cold(
                    &lift::frontend(p.cpu),
                    &placed[i],
                    (i, lifted),
                    (&cdir, &emit),
                    ui,
                )?,
                relift_linux::cpu::Arch::I386 => emit_cold(
                    &lift::frontend_i386(),
                    &placed[i],
                    (i, lifted),
                    (&cdir, &emit),
                    ui,
                )?,
                relift_linux::cpu::Arch::X64 => emit_cold(
                    &lift::frontend_x64(),
                    &placed[i],
                    (i, lifted),
                    (&cdir, &emit),
                    ui,
                )?,
                relift_linux::cpu::Arch::Ppc => emit_cold(
                    &lift::frontend_ppc(),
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
        &crate::build::runtime_dir(settings),
        &program.wrapped,
        program.arch,
    ));
    let mut doc = crate::info::linux_document(&p.title);
    crate::kind::stamp(&mut doc)?;
    crate::cpu::stamp(&mut doc, settings, cross.is_none())?;
    let info_c = cdir.join(crate::info::C_FILE);
    relift_cache::write_if_changed(&info_c, crate::info::c_file(&doc).as_bytes())?;
    prog.push(info_c);
    let interpret = crate::interpret::update(
        Path::new("relift.toml"),
        Path::new(crate::interpret::LOG),
        &spans,
    )?;
    if !interpret.is_empty() {
        ui.note(&Line::new().text(format!(
            "interpreted: {} lifted functions that write their own code ([interpret] in relift.toml)",
            interpret.len()
        )));
    }
    // The run-time code engine: A64 and IA-32 programs link it; x86-64
    // and PowerPC Linux programs have none yet (no glue, no library).
    let rt = crate::build::runtime_dir(settings);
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
        relift_linux::cpu::Arch::X64 | relift_linux::cpu::Arch::Ppc => None,
    };
    let mut libs = Vec::new();
    if let Some((text, feature)) = engine {
        let glue = cdir.join("rtcode.c");
        relift_cache::write_if_changed(&glue, text.as_bytes())?;
        prog.push(glue);
        libs.push(crate::rtcode::library(
            settings,
            &rt,
            cross.as_ref().map(cross::Build::triple),
            feature,
        )?);
    }
    compile_layers(
        settings,
        &out,
        &cdir,
        (&files, &prog),
        (layers_of(program.arch), &libs),
        (release, cross.as_ref()),
        ui,
    )?;
    let exe = match &cross {
        Some(c) => out.join(c.program(&crate::progname::stem())),
        None => out.join(crate::progname::program()),
    };
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {functions} functions, {instructions} instructions lifted, {not_lifted} not lifted, {} in all",
        duration(ui.elapsed())
    )));
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built { exe })
}

/// `relift run`: builds, then runs the program with `args`, with the log of
/// lifted functions that write their own code ([`crate::interpret`]) in the
/// project directory. Returns the program's exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(settings: &Settings, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(settings, false, None, ui)?;
    let log = std::env::current_dir()?.join(crate::interpret::LOG);
    let status = relift_proc::command(&built.exe)
        .args(args)
        .env("RELIFT_SELF_WRITE_LOG", &log)
        .status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod layer_tests {
    use super::*;

    #[test]
    fn the_i386_build_compiles_the_x86_layer_and_skips_the_arm64_files() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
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
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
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
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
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
        let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
        assert!(thunk_sources(&rt, &[], relift_linux::cpu::Arch::I386).is_empty());
        assert!(thunk_sources(&rt, &[lib("gl")], relift_linux::cpu::Arch::Ppc).is_empty());
        let z = thunk_sources(&rt, &[lib("z")], relift_linux::cpu::Arch::I386);
        let names: Vec<_> = z
            .iter()
            .map(|p| p.strip_prefix(&rt).unwrap().display().to_string())
            .collect();
        assert_eq!(
            names,
            [
                "guests/linux/thunks/tg.c",
                "guests/linux/thunks/gen/z/tg_z.c"
            ]
        );
        let both = thunk_sources(&rt, &[lib("gl"), lib("z")], relift_linux::cpu::Arch::I386);
        assert!(both.iter().any(|p| p.ends_with("gl_hand.c")));
        let sdl = thunk_sources(&rt, &[lib("sdl2")], relift_linux::cpu::Arch::I386);
        assert!(sdl.iter().any(|p| p.ends_with("sdl2_hand.c")));
        assert!(sdl.iter().all(|p| p.is_file()));
        for f in z.iter().chain(&both) {
            assert!(f.is_file(), "{}", f.display());
        }
    }

    #[test]
    fn a_64_bit_guest_links_every_support_file_of_the_lp64_thunks() {
        let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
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
