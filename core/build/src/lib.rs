//! Toolchain discovery and the Ninja file writer that drive the C compiler.
//!
//! A [`Plan`] is a set of C files to compile, each with its own flags, and
//! one link. [`build`] writes it as `build.ninja` (through relift-cache, so
//! an unchanged plan leaves the file alone) and runs Ninja, which rebuilds
//! only what changed. Without Ninja it checks input times and the command
//! recorded beside each output.

use std::fmt::Write as _;
use std::io;
use std::path::{Path, PathBuf};

mod elf;

/// Clang flags for lifted code outside the x86-64 ELF small code model.
/// Even unwind records may have 32-bit displacements to the code.
pub const FAR_CFLAGS: &str =
    "-mcmodel=large -DRL_COLD_TEXT -fno-asynchronous-unwind-tables -fno-unwind-tables\n";

/// Keep small-model runtime code near its data by placing large-model
/// lifted code in a separate segment after `.bss` (GNU ld and lld).
pub const COLD_SCRIPT: &str = "SECTIONS { . = ALIGN(CONSTANT(MAXPAGESIZE)); relift_cold : { *(relift_cold) } } INSERT AFTER .bss;\n";

/// The optimization of lifted C in a release build: `relift build` for this
/// host or for any `--target`, and the packages made from it (AppImage,
/// macOS app, APK, iOS app, Windows program). A release build is made
/// rarely and kept, so it pays for the smaller, faster code: a Nintendo DS
/// game's 650 lifted files hold 469 MB of x86-64 code at -O2 against 898 MB
/// at -O0, and run 3000 frames in 21.2 s against 27.4 s, for 4660 CPU
/// seconds of compiling against 1040 at -O0 and 4150 at -O1. A dev build
/// (`relift run`, `relift build --dev`) compiles lifted C at its guest's
/// own choice, the `LIFTED_OPT` of each guest crate, which favors compile
/// time.
pub const RELEASE_LIFTED_OPT: &str = "-O2";

/// The default choice: the building computer's own CPU.
pub const THIS_COMPUTER: &str = "this-computer";

/// The file an instrumented program writes when `LLVM_PROFILE_FILE` is
/// unset, below the folder of the program; the profile runtime puts the
/// process id for `%p`, so runs never overwrite each other. Giving
/// `--profile-use` this folder merges every run in it.
pub const RAW_NAME: &str = "profile/raw/%p.profraw";

/// One C translation unit.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Compile {
    /// The source file.
    pub src: PathBuf,
    /// The object file.
    pub obj: PathBuf,
    /// The compiler flags, besides `-c`, `-o` and the dependency flags.
    pub flags: Vec<String>,
    /// The Ninja pool that limits how many of these run at once (`None`:
    /// only the job count limits it).
    pub pool: Option<String>,
    /// The stage it belongs to: it starts only when every compile of a
    /// lower stage is done (0: the first stage).
    pub stage: u32,
}

/// What to build.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Plan {
    /// The C compiler driver (clang, or zig with `cc` as its first flag).
    pub cc: Vec<String>,
    /// The NASM-syntax assembler (its command and leading arguments), which assembles the compiles whose
    /// source is a `.asm` file with their flags; `None` when the plan has none.
    pub asm: Option<Vec<String>>,
    /// The objects.
    pub compiles: Vec<Compile>,
    /// The linked executable.
    pub output: PathBuf,
    /// Link flags after the objects (libraries).
    pub link_flags: Vec<String>,
    /// External files read by the link flags. Track them as dependencies
    /// without passing them twice or changing their order on the command line.
    pub link_inputs: Vec<PathBuf>,
    /// Ninja pools by name, with their depth.
    pub pools: Vec<(String, u32)>,
    /// The directory the build may move with: paths under it are written
    /// to `build.ninja` relative to the build directory, so the file, the
    /// command lines Ninja hashes and the depfiles read the same wherever
    /// the directory lives. `None` writes every path as given.
    pub root: Option<PathBuf>,
}

/// The memory a compiler needs for a source file, estimated from its size:
/// a fixed start-up cost plus a cost per byte of C, measured with clang 23
/// at `-O2 -gline-tables-only` on lifted code (about 100 bytes of memory per
/// byte of C, rounded up).
pub fn compile_memory(source_bytes: u64) -> u64 {
    const BASE: u64 = 96 << 20;
    const PER_BYTE: u64 = 120;
    BASE.saturating_add(source_bytes.saturating_mul(PER_BYTE))
}

/// The memory the system can give new processes now (`MemAvailable` on
/// Linux), or `None` where it is not known. On Linux a cgroup limit on this
/// process or one of its parents (a service or `systemd-run` scope with
/// `MemoryMax`) lowers it to what is left under that limit, so the compiles
/// are sized to the memory the build may use, not the whole machine's.
pub fn available_memory() -> Option<u64> {
    let t = std::fs::read_to_string("/proc/meminfo").ok()?;
    let line = t.lines().find(|l| l.starts_with("MemAvailable:"))?;
    let kb: u64 = line.split_whitespace().nth(1)?.parse().ok()?;
    let machine = kb.saturating_mul(1024);
    Some(cgroup_room().map_or(machine, |r| r.min(machine)))
}

/// What is left under the tightest memory limit of this process's cgroup
/// and its parents (cgroup v2), or `None` with no limit.
fn cgroup_room() -> Option<u64> {
    let own = std::fs::read_to_string("/proc/self/cgroup").ok()?;
    let rel = own.lines().find_map(|l| l.strip_prefix("0::"))?;
    let root = Path::new("/sys/fs/cgroup");
    let mut dir = root.join(rel.trim_start_matches('/'));
    let mut room: Option<u64> = None;
    loop {
        let max = std::fs::read_to_string(dir.join("memory.max")).ok();
        let current = std::fs::read_to_string(dir.join("memory.current")).ok();
        if let (Some(max), Some(current)) = (max, current)
            && let Some(r) = limit_room(&max, &current)
        {
            room = Some(room.map_or(r, |o| o.min(r)));
        }
        if dir == root || !dir.pop() {
            break;
        }
    }
    room
}

/// The bytes left under a cgroup's `memory.max` given its `memory.current`;
/// `None` for no limit (`max`) or unreadable values.
fn limit_room(max: &str, current: &str) -> Option<u64> {
    let max: u64 = max.trim().parse().ok()?;
    let current: u64 = current.trim().parse().ok()?;
    Some(max.saturating_sub(current))
}

/// One stage of a [`Schedule`]: compiles that run in a pool together.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Stage {
    /// Indices into the `needs` given to [`schedule`].
    pub members: Vec<usize>,
    /// How many of them run at once.
    pub depth: u32,
}

/// How to run compiles of estimated memory `needs` in a memory budget.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Schedule {
    /// The jobs to run at once.
    pub jobs: u32,
    /// The stages after the light compiles, smallest first. Stage `k`
    /// starts when the light compiles and stages before it are done.
    pub stages: Vec<Stage>,
}

/// Splits compiles so their memory stays within `budget`. Light compiles
/// (each at most `budget / jobs`) run first, all at once. The rest go in
/// stages by size, each stage holding compiles within a factor of two of
/// each other, run one stage after another with a pool deep enough for the
/// budget to hold its largest members together (at least one, so a compile
/// larger than the budget still runs, alone).
pub fn schedule(needs: &[u64], jobs: u32, budget: u64) -> Schedule {
    let jobs = jobs.max(1);
    let light_max = (budget / u64::from(jobs)).max(1);
    let mut rest: Vec<usize> = (0..needs.len()).filter(|&i| needs[i] > light_max).collect();
    rest.sort_by_key(|&i| needs[i]);
    let mut stages = Vec::new();
    let mut top = light_max;
    while !rest.is_empty() {
        top = top.saturating_mul(2);
        let n = rest.iter().take_while(|&&i| needs[i] <= top).count();
        if n == 0 {
            continue;
        }
        let members: Vec<usize> = rest.drain(..n).collect();
        let largest = members.iter().map(|&i| needs[i]).max().unwrap_or(1).max(1);
        let depth = u32::try_from(budget / largest)
            .unwrap_or(u32::MAX)
            .clamp(1, jobs);
        stages.push(Stage { members, depth });
    }
    Schedule { jobs, stages }
}

/// Why a build failed.
#[derive(Debug)]
pub enum Error {
    /// A file could not be written or a tool could not be started.
    Io(io::Error),
    /// A tool ran and failed.
    Failed(String),
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Error::Io(e) => write!(f, "{e}"),
            Error::Failed(m) => write!(f, "{m}"),
        }
    }
}

impl std::error::Error for Error {}

impl From<io::Error> for Error {
    fn from(e: io::Error) -> Error {
        Error::Io(e)
    }
}

/// The text of a compiler driver response file listing `paths`, one per
/// line, each in double quotes. Windows paths are written with forward
/// slashes, so no backslash reaches the driver, whose tokenizer differs by
/// host (GNU rules take a backslash as an escape, Windows rules do not);
/// elsewhere a backslash or quote in a name is escaped for the GNU rules.
pub fn response_file<'a>(paths: impl Iterator<Item = &'a Path>) -> String {
    let mut out = String::new();
    for p in paths {
        let s = p.display().to_string();
        let s = if cfg!(windows) {
            s.replace('\\', "/")
        } else {
            s.replace('\\', "\\\\").replace('"', "\\\"")
        };
        out.push('"');
        out.push_str(&s);
        out.push_str("\"\n");
    }
    out
}

/// Quotes `s` for a Ninja command line (POSIX shell rules).
fn sh(s: &str) -> String {
    if !s.is_empty()
        && s.bytes()
            .all(|b| b.is_ascii_alphanumeric() || b"-_./=+,:@%".contains(&b))
    {
        return s.to_string();
    }
    format!("'{}'", s.replace('\'', "'\\''"))
}

/// Escapes a path for a Ninja build line.
fn nj(p: &Path) -> String {
    p.display()
        .to_string()
        .replace('$', "$$")
        .replace(' ', "$ ")
        .replace(':', "$:")
}

/// `p` relative to `dir` when both are under `root`, else `p` as given.
fn relative(root: &Path, dir: &Path, p: &Path) -> PathBuf {
    if !p.is_absolute() || !p.starts_with(root) || !dir.starts_with(root) {
        return p.to_path_buf();
    }
    let mut a = dir.components().peekable();
    let mut b = p.components().peekable();
    while let (Some(x), Some(y)) = (a.peek(), b.peek()) {
        if x != y {
            break;
        }
        a.next();
        b.next();
    }
    let mut out = PathBuf::new();
    for _ in a {
        out.push("..");
    }
    out.extend(b);
    if out.as_os_str().is_empty() {
        out.push(".");
    }
    out
}

/// Whether a folder from `root` down to `dir` is a symbolic link, so `dir`
/// really sits somewhere else. A folder that does not exist yet is no link.
fn linked(root: &Path, dir: &Path) -> bool {
    let Ok(rest) = dir.strip_prefix(root) else {
        return false;
    };
    let mut at = root.to_path_buf();
    for c in rest.components() {
        at.push(c);
        if std::fs::symlink_metadata(&at).is_ok_and(|m| m.file_type().is_symlink()) {
            return true;
        }
    }
    false
}

/// A flag whose value is a path: the path moved by `relative`.
fn relative_flag(root: &Path, dir: &Path, flag: &str) -> String {
    for prefix in ["", "-I", "-L", "-fprofile-instr-use="] {
        if let Some(rest) = flag.strip_prefix(prefix) {
            let p = Path::new(rest);
            if p.is_absolute() && p.starts_with(root) {
                return format!("{prefix}{}", relative(root, dir, p).display());
            }
        }
    }
    flag.to_string()
}

/// How the paths of a plan are written: moved to be relative to the build
/// directory when it has a root.
struct Paths<'a> {
    base: Option<(&'a Path, &'a Path)>,
}

impl<'a> Paths<'a> {
    /// The paths of a plan with `root` run in `dir`. A `..` climbs the
    /// folders `dir` really sits in, so when one between `root` and `dir` is
    /// a symbolic link, the paths stay absolute.
    fn new(root: Option<&'a Path>, dir: &'a Path) -> Self {
        Paths {
            base: root.filter(|r| !linked(r, dir)).map(|r| (r, dir)),
        }
    }

    fn path(&self, p: &Path) -> PathBuf {
        match self.base {
            Some((root, dir)) => relative(root, dir, p),
            None => p.to_path_buf(),
        }
    }

    fn flag(&self, f: &str) -> String {
        match self.base {
            Some((root, dir)) => relative_flag(root, dir, f),
            None => f.to_string(),
        }
    }
}

/// Escapes `$` in a Ninja variable value.
fn nv(s: &str) -> String {
    s.replace('$', "$$")
}

fn ninja_driver(args: &[String]) -> String {
    let mut setup = String::new();
    let mut command = String::new();
    for (i, arg) in args.iter().enumerate() {
        if i != 0 {
            command.push(' ');
        }
        if arg.contains(['\n', '\r']) {
            let _ = write!(setup, "relift_arg{i}=$$(printf '");
            for byte in arg.bytes() {
                let _ = write!(setup, "\\{byte:03o}");
            }
            setup.push_str("x'); ");
            let _ = write!(command, "\"$${{relift_arg{i}%x}}\"");
        } else {
            command.push_str(&nv(&sh(arg)));
        }
    }
    setup.push_str(&command);
    setup
}

/// Whether the link of `cc` writes a Mach-O file (macOS or iOS): by the
/// triple the compiler is given with `-target` or `--target=`, else by one
/// in the compiler's own name (an NDK `<triple>-clang`), else by the host.
fn links_mach_o(cc: &[String]) -> bool {
    let apple = |t: &str| {
        ["apple", "macos", "ios", "darwin"]
            .iter()
            .any(|k| t.contains(k))
    };
    let mut target = None;
    for (i, a) in cc.iter().enumerate() {
        if let Some(t) = a.strip_prefix("--target=") {
            target = Some(t);
        } else if a == "-target" {
            target = cc.get(i + 1).map(String::as_str);
        }
    }
    if let Some(t) = target {
        return apple(t);
    }
    let name = cc
        .first()
        .and_then(|c| Path::new(c).file_name())
        .map(|n| n.to_string_lossy().into_owned())
        .unwrap_or_default();
    if ["linux", "android", "windows", "mingw"]
        .iter()
        .any(|k| name.contains(k))
    {
        return false;
    }
    cfg!(target_vendor = "apple")
}

fn uses_zig_cc(cc: &[String]) -> bool {
    cc.get(1).is_some_and(|arg| arg == "cc")
}

/// The link flag that keeps the build directory out of a Mach-O program:
/// the linker records every object's absolute path in the program's debug
/// map (`N_OSO`), and `-oso_prefix` takes `prefix` off them, leaving paths
/// relative to the build directory. None for other formats and for a plan
/// without a root, whose paths are absolute as given.
fn debug_map_flag(plan: &Plan, prefix: &str) -> Option<String> {
    (plan.root.is_some() && links_mach_o(&plan.cc) && !uses_zig_cc(&plan.cc))
        .then(|| format!("-Wl,-oso_prefix,{prefix}"))
}

/// Whether `src` is NASM-syntax assembly, assembled by the plan's assembler instead of the C compiler.
fn is_asm(src: &Path) -> bool {
    src.extension().is_some_and(|x| x == "asm")
}

/// An include flag of NASM, which joins the directory and a file name without a separator, with the
/// trailing `/` it needs; any other flag as it is.
fn nasm_dir(flag: &str) -> String {
    match flag.strip_prefix("-I") {
        Some(d) if !d.is_empty() && !d.ends_with('/') => format!("-I{d}/"),
        _ => flag.to_string(),
    }
}

/// The text of `build.ninja` for `plan` as run in `dir`. The link reads its objects from a
/// response file: ninja runs each command as one `sh -c` string, which
/// Linux caps at 128 KiB, and a game's thousands of shard objects pass it.
pub fn ninja_file(plan: &Plan, dir: &Path) -> String {
    ninja_file_with_env_stamp(plan, dir, None, None)
}

struct RuntimeArchive<'a> {
    zig: &'a str,
    objects: &'a std::collections::BTreeSet<PathBuf>,
    output: PathBuf,
    mach_o: bool,
}

impl RuntimeArchive<'_> {
    fn step<'p>(
        &self,
        plan: &'p Plan,
        dir: &Path,
        env: &[(String, String)],
        ninja: bool,
    ) -> ArchiveStep<'p> {
        let paths = Paths::new(ninja.then_some(plan.root.as_deref()).flatten(), dir);
        let members: Vec<_> = plan
            .compiles
            .iter()
            .filter(|c| self.objects.contains(&c.obj))
            .map(|c| &c.obj)
            .collect();
        let inputs: Vec<_> = members.iter().map(|p| paths.path(p)).collect();
        let response = response_file(inputs.iter().map(PathBuf::as_path));
        let rsp = dir.join("runtime.rsp");
        let mut at = std::ffi::OsString::from("@");
        at.push(paths.path(&rsp));
        let mut command = relift_proc::command(self.zig);
        command
            .args(["ar", "qcs"])
            .arg(paths.path(&self.output))
            .arg(at)
            .envs(env.iter().map(|(k, v)| (k, v)));
        if ninja {
            command.current_dir(dir);
        }
        ArchiveStep {
            members,
            response,
            rsp,
            command,
        }
    }

    /// Whole loading retains constructors and other unreferenced entry points.
    fn flags(&self, path: &Path) -> Vec<String> {
        let path = path.display().to_string();
        if self.mach_o {
            [
                "-Xlinker".into(),
                "-force_load".into(),
                "-Xlinker".into(),
                path,
            ]
            .into()
        } else {
            [
                "-Wl,--whole-archive".into(),
                path,
                "-Wl,--no-whole-archive".into(),
            ]
            .into()
        }
    }
}

struct ArchiveStep<'a> {
    members: Vec<&'a PathBuf>,
    response: String,
    rsp: PathBuf,
    command: std::process::Command,
}

impl ArchiveStep<'_> {
    fn dirty(&self, output: &Path, driver: &Direct<'_>) -> bool {
        self.members.iter().any(|p| newer(p, output))
            || !driver.made_by(output, &self.command, self.response.as_bytes())
    }

    fn run(
        mut self,
        output: &Path,
        driver: &Direct<'_>,
        on: &mut dyn FnMut(Event),
    ) -> Result<(), Error> {
        forget_command(output)?;
        match std::fs::remove_file(output) {
            Err(e) if e.kind() != io::ErrorKind::NotFound => return Err(e.into()),
            _ => {}
        }
        relift_cache::write_if_changed(&self.rsp, self.response.as_bytes())?;
        run(&mut self.command, "archive", on, |_, _| false)?;
        driver.record(output, &self.command, self.response.as_bytes())
    }
}

fn ninja_file_with_env_stamp(
    plan: &Plan,
    dir: &Path,
    env_stamp: Option<&Path>,
    archive: Option<&RuntimeArchive<'_>>,
) -> String {
    let at = Paths::new(plan.root.as_deref(), dir);
    let p = |x: &Path| at.path(x);
    let implicit = |paths: Vec<String>| {
        if paths.is_empty() {
            String::new()
        } else {
            format!(" | {}", paths.join(" "))
        }
    };
    let env_input: Vec<_> = env_stamp.into_iter().map(|x| nj(&p(x))).collect();
    let f = |x: &String| at.flag(x);
    let debug_dir = if plan.root.is_some() {
        " -fdebug-compilation-dir=."
    } else {
        ""
    };
    let oso = debug_map_flag(plan, ".").map_or(String::new(), |f| format!(" {}", sh(&f)));
    let cc = ninja_driver(&plan.cc);
    let asm_rule = plan.asm.as_ref().map_or(String::new(), |a| {
        let a: Vec<String> = a.iter().map(|s| sh(s)).collect();
        format!(
            "asm = {}\n\nrule asm\n  command = $asm $flags -MQ $out -MF $out.d -o $out $in\n  depfile = $out.d\n  deps = gcc\n  description = asm $in\n\n",
            a.join(" ")
        )
    });
    let mut t = format!(
        "ninja_required_version = 1.3\ncc = {}\n\nrule cc\n  command = $cc $flags{debug_dir} -MD -MF $out.d -c $in -o $out\n  depfile = $out.d\n  deps = gcc\n  description = cc $in\n\nrule link\n  command = $cc @$out.rsp{oso} -o $out $libs\n  rspfile = $out.rsp\n  rspfile_content = $in\n  description = link $out\n\n{asm_rule}",
        cc
    );
    // Stage `k` waits (order-only) on the phony `stage<k-1>`, which stands
    // for every object of stages up to `k - 1`.
    let last = plan.compiles.iter().map(|c| c.stage).max().unwrap_or(0);
    for k in 0..last {
        let mut objs: Vec<String> = plan
            .compiles
            .iter()
            .filter(|c| c.stage == k)
            .map(|c| nj(&p(&c.obj)))
            .collect();
        if k > 0 {
            objs.push(format!("stage{}", k - 1));
        }
        let _ = writeln!(t, "build stage{k}: phony {}\n", objs.join(" "));
    }
    for (name, depth) in &plan.pools {
        let _ = writeln!(t, "pool {name}\n  depth = {depth}\n");
    }
    for c in &plan.compiles {
        let asm = is_asm(&c.src);
        let flags: Vec<String> = c
            .flags
            .iter()
            .map(|s| {
                let s = f(s);
                nv(&sh(&if asm { nasm_dir(&s) } else { s }))
            })
            .collect();
        let after = if c.stage > 0 {
            format!(" || stage{}", c.stage - 1)
        } else {
            String::new()
        };
        let rule = if asm { "asm" } else { "cc" };
        let env_dep = if asm {
            String::new()
        } else {
            implicit(env_input.clone())
        };
        let _ = writeln!(
            t,
            "build {}: {rule} {}{env_dep}{after}\n  flags = {}",
            nj(&p(&c.obj)),
            nj(&p(&c.src)),
            flags.join(" ")
        );
        if let Some(p) = &c.pool {
            let _ = writeln!(t, "  pool = {p}");
        }
    }
    let mut archive_flags = Vec::new();
    let mut archive_input = None;
    if let Some(ar) = archive {
        let members = plan
            .compiles
            .iter()
            .filter(|c| ar.objects.contains(&c.obj))
            .map(|c| nj(&p(&c.obj)))
            .collect::<Vec<_>>();
        let _ = writeln!(t, "\nbuild archive_inputs: phony {}", members.join(" "));
        let output = p(&ar.output);
        archive_flags = ar.flags(&output);
        archive_input = Some(nj(&output));
    }
    let objs: Vec<String> = plan
        .compiles
        .iter()
        .filter(|c| !archive.is_some_and(|a| a.objects.contains(&c.obj)))
        .map(|c| nj(&p(&c.obj)))
        .collect();
    let rule = if objs.is_empty() && archive.is_some() {
        let _ = writeln!(
            t,
            "\nrule link_archive\n  command = $cc{oso} -o $out $libs\n  description = link $out"
        );
        "link_archive"
    } else {
        "link"
    };
    let libs: Vec<String> = archive_flags
        .iter()
        .map(|s| nv(&sh(s)))
        .chain(plan.link_flags.iter().map(|s| nv(&sh(&f(s)))))
        .collect();
    let implicit = implicit(
        plan.link_inputs
            .iter()
            .map(|input| nj(&p(input)))
            .chain(archive_input)
            .chain(env_input)
            .collect(),
    );
    let _ = writeln!(
        t,
        "\nbuild {}: {rule} {}{implicit}\n  libs = {}\n\ndefault {}",
        nj(&p(&plan.output)),
        objs.join(" "),
        libs.join(" "),
        nj(&p(&plan.output))
    );
    t
}

/// One link of a [`Graph`]: `inputs` joined into `output`, with `flags`
/// after them.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Link {
    /// The linked file.
    pub output: PathBuf,
    /// The objects it joins.
    pub inputs: Vec<PathBuf>,
    /// Link flags after the objects.
    pub flags: Vec<String>,
}

/// Many compiles and links in one Ninja graph, with every path absolute:
/// one Ninja run keeps all its jobs busy across every link's objects until
/// the last one is done, where a Ninja run per link leaves the jobs one link
/// cannot use idle.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Graph {
    /// The C compiler driver, which also links.
    pub cc: Vec<String>,
    /// The objects.
    pub compiles: Vec<Compile>,
    /// Links in any order. Each takes objects from `compiles`, other
    /// links, or files already built outside the graph.
    pub links: Vec<Link>,
    /// Ninja pools by name, with their depth.
    pub pools: Vec<(String, u32)>,
}

/// The text of `build.ninja` for `graph`.
pub fn graph_file(graph: &Graph) -> String {
    let cc = ninja_driver(&graph.cc);
    let mut t = format!(
        "ninja_required_version = 1.3\ncc = {}\n\nrule cc\n  command = $cc $flags -MD -MF $out.d -c $in -o $out\n  depfile = $out.d\n  deps = gcc\n  description = cc $in\n\nrule link\n  command = $cc @$out.rsp -o $out $libs\n  rspfile = $out.rsp\n  rspfile_content = $in\n  description = link $out\n\n",
        cc
    );
    let last = graph.compiles.iter().map(|c| c.stage).max().unwrap_or(0);
    for k in 0..last {
        let mut objs: Vec<String> = graph
            .compiles
            .iter()
            .filter(|c| c.stage == k)
            .map(|c| nj(&c.obj))
            .collect();
        if k > 0 {
            objs.push(format!("stage{}", k - 1));
        }
        let _ = writeln!(t, "build stage{k}: phony {}\n", objs.join(" "));
    }
    for (name, depth) in &graph.pools {
        let _ = writeln!(t, "pool {name}\n  depth = {depth}\n");
    }
    for c in &graph.compiles {
        let flags: Vec<String> = c.flags.iter().map(|s| nv(&sh(s))).collect();
        let after = if c.stage > 0 {
            format!(" || stage{}", c.stage - 1)
        } else {
            String::new()
        };
        let _ = writeln!(
            t,
            "build {}: cc {}{after}\n  flags = {}",
            nj(&c.obj),
            nj(&c.src),
            flags.join(" ")
        );
        if let Some(p) = &c.pool {
            let _ = writeln!(t, "  pool = {p}");
        }
    }
    let mut outs = Vec::new();
    for l in &graph.links {
        let ins: Vec<String> = l.inputs.iter().map(|p| nj(p)).collect();
        let libs: Vec<String> = l.flags.iter().map(|s| nv(&sh(s))).collect();
        let _ = writeln!(
            t,
            "\nbuild {}: link {}\n  libs = {}",
            nj(&l.output),
            ins.join(" "),
            libs.join(" ")
        );
        outs.push(nj(&l.output));
    }
    if outs.is_empty() {
        outs = graph.compiles.iter().map(|c| nj(&c.obj)).collect();
    }
    if !outs.is_empty() {
        let _ = writeln!(t, "\ndefault {}", outs.join(" "));
    }
    t
}

/// The steps a build of `graph` in `dir` would run now, by description
/// (`cc <source>`, `link <output>`), in no set order: Ninja's dry run of
/// the graph, or without Ninja the steps with changed inputs or commands.
///
/// # Errors
///
/// A write error, invalid link dependencies, or a dry run that fails.
pub fn graph_steps(graph: &Graph, dir: &Path, ninja: Option<&Path>) -> Result<Vec<String>, Error> {
    std::fs::create_dir_all(dir)?;
    if let Some(n) = ninja {
        relift_cache::write_if_changed(&dir.join("build.ninja"), graph_file(graph).as_bytes())?;
        let mut cmd = relift_proc::command(n);
        cmd.current_dir(dir)
            .env("NINJA_STATUS", "@%f/%t/%r ")
            .args(["-n", "-j", "1"]);
        let mut steps = Vec::new();
        run(&mut cmd, "ninja -n", &mut |_| {}, |l, _| match status(l) {
            Some((_, _, what)) => {
                steps.push(what.to_string());
                true
            }
            None => false,
        })?;
        return Ok(steps);
    }
    let driver = Direct::new(&graph.cc, None)?;
    let (stale, links) = graph_dirty(graph, &driver)?;
    Ok(stale
        .iter()
        .map(|c| format!("cc {}", c.src.display()))
        .chain(links.iter().map(|l| format!("link {}", l.output.display())))
        .collect())
}

fn graph_dirty<'a>(
    graph: &'a Graph,
    driver: &Direct<'_>,
) -> Result<(Vec<&'a Compile>, Vec<&'a Link>), Error> {
    let stale: Vec<_> = graph
        .compiles
        .iter()
        .filter(|c| driver.compile_dirty(c))
        .collect();
    let mut built: std::collections::HashSet<_> = stale.iter().map(|c| c.obj.as_path()).collect();
    let mut producers = std::collections::HashMap::with_capacity(graph.links.len());
    for (i, link) in graph.links.iter().enumerate() {
        if producers.insert(link.output.as_path(), i).is_some() {
            return Err(Error::Failed(format!(
                "multiple links produce {}",
                link.output.display()
            )));
        }
    }
    let mut consumers = vec![Vec::new(); graph.links.len()];
    let mut waiting = vec![0; graph.links.len()];
    let mut ready = Vec::new();
    for (i, link) in graph.links.iter().enumerate() {
        for input in &link.inputs {
            if let Some(&producer) = producers.get(input.as_path()) {
                consumers[producer].push(i);
                waiting[i] += 1;
            }
        }
        if waiting[i] == 0 {
            ready.push(i);
        }
    }
    // Decide whether a link is stale only after visiting all its producers.
    let mut links = Vec::new();
    let mut next = 0;
    while let Some(&i) = ready.get(next) {
        next += 1;
        let link = &graph.links[i];
        if link
            .inputs
            .iter()
            .any(|input| built.contains(input.as_path()) || newer(input, &link.output))
            || !driver.made_by(&link.output, &driver.graph_link(link), &[])
        {
            built.insert(link.output.as_path());
            links.push(link);
        }
        for &consumer in &consumers[i] {
            waiting[consumer] -= 1;
            if waiting[consumer] == 0 {
                ready.push(consumer);
            }
        }
    }
    if let Some(i) = waiting.iter().position(|&n| n != 0) {
        return Err(Error::Failed(format!(
            "link dependency cycle blocks {}",
            graph.links[i].output.display()
        )));
    }
    Ok((stale, links))
}

/// Builds `graph` in `dir` with `jobs` parallel jobs (0: one per CPU),
/// through Ninja at `ninja` when given, else directly, telling `on` about
/// every finished step as [`build_with`] does.
///
/// # Errors
///
/// As [`build`], or invalid link dependencies.
pub fn build_graph(
    graph: &Graph,
    dir: &Path,
    ninja: Option<&Path>,
    jobs: u32,
    on: &mut dyn FnMut(Event),
) -> Result<(), Error> {
    std::fs::create_dir_all(dir)?;
    for p in graph
        .compiles
        .iter()
        .map(|c| &c.obj)
        .chain(graph.links.iter().map(|l| &l.output))
    {
        if let Some(d) = p.parent() {
            std::fs::create_dir_all(d)?;
        }
    }
    if let Some(n) = ninja {
        relift_cache::write_if_changed(&dir.join("build.ninja"), graph_file(graph).as_bytes())?;
        let mut cmd = relift_proc::command(n);
        cmd.current_dir(dir)
            .env("NINJA_STATUS", "@%f/%t/%r ")
            .arg("-j")
            .arg(job_count(jobs).to_string());
        return run(&mut cmd, "ninja", on, |l, on| match status(l) {
            Some((done, total, what)) => {
                on(Event::Step { done, total, what });
                true
            }
            None => false,
        });
    }
    let driver = Direct::new(&graph.cc, None)?;
    let (stale, links) = graph_dirty(graph, &driver)?;
    for l in &links {
        forget_command(&l.output)?;
    }
    let total = stale.len() + links.len();
    compile_parallel(&driver, &stale, job_count(jobs) as usize, total, on)?;
    for (k, l) in links.iter().enumerate() {
        let mut cmd = driver.graph_link(l);
        run(&mut cmd, "link", on, |_, _| false)?;
        driver.record(&l.output, &cmd, &[])?;
        on(Event::Step {
            done: stale.len() + k + 1,
            total,
            what: &format!("link {}", l.output.display()),
        });
    }
    Ok(())
}

/// What a running build reports.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Event<'a> {
    /// Time passed (about every 200 ms) with nothing finished.
    Tick,
    /// A step finished: `done` of `total` steps of this build so far,
    /// where `what` is the step's description, such as `cc path/shard0001.c`.
    Step {
        /// Steps finished.
        done: usize,
        /// Steps in this build.
        total: usize,
        /// The step's description.
        what: &'a str,
    },
}

/// How many steps run at once for the `jobs` setting (0: one per CPU).
pub fn job_count(jobs: u32) -> u32 {
    if jobs > 0 {
        return jobs;
    }
    std::thread::available_parallelism().map_or(1, |n| u32::try_from(n.get()).unwrap_or(u32::MAX))
}

const POLL: std::time::Duration = std::time::Duration::from_millis(200);
const TAIL_LINES: usize = 40;

/// The Ninja status line `@done/total/running text`, split.
fn status(line: &str) -> Option<(usize, usize, &str)> {
    let rest = line.strip_prefix('@')?;
    let (head, what) = rest.split_once(' ')?;
    let mut nums = head.split('/');
    let done = nums.next()?.parse().ok()?;
    let total = nums.next()?.parse().ok()?;
    nums.next()?.parse::<usize>().ok()?;
    Some((done, total, what))
}

/// Runs `cmd`, feeding each output line to `line` (which returns whether it
/// used the line) and telling `on` about time passing. The unused lines are
/// the failure report.
fn run(
    cmd: &mut std::process::Command,
    what: &str,
    on: &mut dyn FnMut(Event),
    mut line: impl FnMut(&str, &mut dyn FnMut(Event)) -> bool,
) -> Result<(), Error> {
    use std::io::BufRead as _;
    use std::process::Stdio;
    use std::sync::mpsc::{RecvTimeoutError, channel};

    let mut child = cmd
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()?;
    let (tx, rx) = channel::<String>();
    let mut readers = Vec::new();
    if let Some(out) = child.stdout.take() {
        let tx = tx.clone();
        readers.push(std::thread::Builder::new().spawn(move || {
            for l in io::BufReader::new(out).lines().map_while(Result::ok) {
                if tx.send(l).is_err() {
                    break;
                }
            }
        })?);
    }
    if let Some(err) = child.stderr.take() {
        let tx = tx.clone();
        readers.push(std::thread::Builder::new().spawn(move || {
            for l in io::BufReader::new(err).lines().map_while(Result::ok) {
                if tx.send(l).is_err() {
                    break;
                }
            }
        })?);
    }
    drop(tx);
    let mut tail: std::collections::VecDeque<String> = std::collections::VecDeque::new();
    loop {
        match rx.recv_timeout(POLL) {
            Ok(l) => {
                if !line(&l, on) {
                    if tail.len() == TAIL_LINES {
                        tail.pop_front();
                    }
                    tail.push_back(l);
                }
            }
            Err(RecvTimeoutError::Timeout) => on(Event::Tick),
            Err(RecvTimeoutError::Disconnected) => break,
        }
    }
    for r in readers {
        let _ = r.join();
    }
    let status = child.wait()?;
    if status.success() {
        return Ok(());
    }
    let mut msg = format!("{what} failed ({status})");
    for l in tail {
        msg.push('\n');
        msg.push_str(&l);
    }
    Err(Error::Failed(msg))
}

/// Compiles `stale` with up to `workers` compiler processes at once and
/// tells `on` about each finished file; the first failure stops the
/// rest and is the error. This is the build without Ninja.
fn compile_parallel(
    driver: &Direct<'_>,
    stale: &[&Compile],
    workers: usize,
    total: usize,
    on: &mut dyn FnMut(Event),
) -> Result<(), Error> {
    use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
    use std::sync::mpsc::{RecvTimeoutError, channel};

    let next = AtomicUsize::new(0);
    let stop = AtomicBool::new(false);
    let (tx, rx) = channel::<Result<usize, Error>>();
    let work = |tx: std::sync::mpsc::Sender<Result<usize, Error>>| {
        loop {
            let i = next.fetch_add(1, Ordering::Relaxed);
            let Some(c) = stale.get(i) else { break };
            if stop.load(Ordering::Relaxed) {
                break;
            }
            let (mut cmd, dep) = driver.compile(c);
            let r = forget_command(&c.obj)
                .and_then(|()| dep.as_deref().map_or(Ok(()), remove_if_present))
                .and_then(|()| cmd.stdin(std::process::Stdio::null()).output());
            let r = match r {
                Ok(o) if o.status.success() => {
                    // A tool that emitted no depfile may still have produced a
                    // usable object. Leave it unstamped so we retry next time.
                    match dep.map(std::fs::read).transpose() {
                        Ok(Some(bytes)) => {
                            driver.record(&c.obj, &cmd, &dep_key(&bytes)).map(|()| i)
                        }
                        Ok(None) => driver.record(&c.obj, &cmd, &[]).map(|()| i),
                        Err(_) => Ok(i),
                    }
                }
                Ok(o) => {
                    let mut msg = format!("cc {} failed ({})", c.src.display(), o.status);
                    for l in String::from_utf8_lossy(&o.stderr)
                        .lines()
                        .chain(String::from_utf8_lossy(&o.stdout).lines())
                        .rev()
                        .take(TAIL_LINES)
                        .collect::<Vec<_>>()
                        .into_iter()
                        .rev()
                    {
                        msg.push('\n');
                        msg.push_str(l);
                    }
                    Err(Error::Failed(msg))
                }
                Err(e) => Err(e.into()),
            };
            let failed = r.is_err();
            if tx.send(r).is_err() || failed {
                break;
            }
        }
    };
    std::thread::scope(|sc| {
        let work = &work;
        let mut started = 0;
        for _ in 0..workers.clamp(1, stale.len().max(1)) {
            let tx = tx.clone();
            if std::thread::Builder::new()
                .spawn_scoped(sc, move || work(tx))
                .is_err()
            {
                break;
            }
            started += 1;
        }
        if started == 0 {
            work(tx.clone());
        }
        drop(tx);
        let mut done = 0;
        let mut result = Ok(());
        loop {
            match rx.recv_timeout(POLL) {
                Ok(Ok(i)) => {
                    done += 1;
                    on(Event::Step {
                        done,
                        total,
                        what: &format!("cc {}", stale[i].src.display()),
                    });
                }
                Ok(Err(e)) => {
                    stop.store(true, Ordering::Relaxed);
                    if result.is_ok() {
                        result = Err(e);
                    }
                }
                Err(RecvTimeoutError::Timeout) => on(Event::Tick),
                Err(RecvTimeoutError::Disconnected) => break,
            }
        }
        result
    })
}

/// The commands run by the direct builder, also used to decide what is stale.
struct Direct<'a> {
    prog: &'a str,
    pre: &'a [String],
    asm: Option<&'a [String]>,
    env: &'a [(String, String)],
    cwd: PathBuf,
}

impl<'a> Direct<'a> {
    fn new(cc: &'a [String], asm: Option<&'a [String]>) -> Result<Self, Error> {
        let (prog, pre) = cc
            .split_first()
            .ok_or_else(|| Error::Failed("no C compiler".into()))?;
        Ok(Self {
            prog,
            pre,
            asm,
            env: &[],
            cwd: std::env::current_dir()?,
        })
    }

    fn cc(&self) -> std::process::Command {
        let mut cmd = relift_proc::command(self.prog);
        cmd.args(self.pre)
            .envs(self.env.iter().map(|(k, v)| (k, v)));
        cmd
    }

    fn compile(&self, c: &Compile) -> (std::process::Command, Option<PathBuf>) {
        let (mut cmd, dep) = match (self.asm, is_asm(&c.src)) {
            (Some([prog, pre @ ..]), true) => {
                let mut cmd = relift_proc::command(prog);
                cmd.args(pre).args(&c.flags);
                (cmd, None)
            }
            _ => {
                let dep = depfile(&c.obj);
                let mut cmd = self.cc();
                cmd.args(&c.flags)
                    .args(["-MD", "-MF"])
                    .arg(&dep)
                    // Keep escaped paths and drive letters out of the target.
                    .args(["-MT", "relift", "-c"]);
                (cmd, Some(dep))
            }
        };
        cmd.arg(&c.src).arg("-o").arg(&c.obj);
        (cmd, dep)
    }

    fn graph_link(&self, link: &Link) -> std::process::Command {
        let mut cmd = self.cc();
        cmd.args(&link.inputs)
            .arg("-o")
            .arg(&link.output)
            .args(&link.flags);
        cmd
    }

    fn compile_dirty(&self, c: &Compile) -> bool {
        if newer(&c.src, &c.obj) {
            return true;
        }
        let (cmd, dep) = self.compile(c);
        let Some(dep) = dep else {
            return !self.made_by(&c.obj, &cmd, &[]);
        };
        let Ok(deps) = std::fs::read_to_string(dep) else {
            return true;
        };
        !self.made_by(&c.obj, &cmd, &dep_key(deps.as_bytes()))
            || !dependencies_current(&deps, &c.obj)
    }

    fn made_by(&self, out: &Path, cmd: &std::process::Command, aux: &[u8]) -> bool {
        std::fs::read(command_path(out)).is_ok_and(|stamp| {
            self.command_record(out, cmd, aux)
                .is_ok_and(|current| stamp == current)
        })
    }

    fn record(&self, out: &Path, cmd: &std::process::Command, aux: &[u8]) -> Result<(), Error> {
        relift_cache::write_if_changed(&command_path(out), &self.command_record(out, cmd, aux)?)?;
        Ok(())
    }

    /// Include output metadata so an output rewritten by another builder
    /// cannot reuse its old record. Length prefixes preserve argv boundaries
    /// and OS strings that do not round-trip through UTF-8.
    fn command_record(
        &self,
        out: &Path,
        cmd: &std::process::Command,
        aux: &[u8],
    ) -> io::Result<Vec<u8>> {
        let artifact = std::fs::metadata(out)?;
        let mut bytes = format!(
            "relift-direct-v1 {:?} {}\n",
            artifact.modified()?,
            artifact.len()
        )
        .into_bytes();
        let mut field = |s: &[u8]| {
            bytes.extend_from_slice(&s.len().to_le_bytes());
            bytes.extend_from_slice(s);
        };
        // Compile depfile fingerprint or ordered link response bytes.
        field(aux);
        field(self.cwd.as_os_str().as_encoded_bytes());
        field(cmd.get_program().as_encoded_bytes());
        for arg in cmd.get_args() {
            field(arg.as_encoded_bytes());
        }
        if cmd.get_envs().len() > 0 {
            field(b"environment");
            for (key, value) in cmd.get_envs() {
                field(key.as_encoded_bytes());
                field(value.unwrap_or_default().as_encoded_bytes());
            }
        }
        Ok(bytes)
    }
}

// A truncated rule can still parse successfully while omitting a header.
fn dep_key(bytes: &[u8]) -> [u8; 8] {
    use std::hash::{DefaultHasher, Hasher};
    let mut hash = DefaultHasher::new();
    hash.write(bytes);
    hash.finish().to_le_bytes()
}

fn depfile(obj: &Path) -> PathBuf {
    let mut path = obj.as_os_str().to_owned();
    path.push(".d");
    path.into()
}

// The compiler writes one Make rule, with wrapped lines and escaped path names.
// Resolve relative paths from our cwd, just like the direct compiler invocation.
fn dependencies_current(deps: &str, obj: &Path) -> bool {
    let Some(rule) = deps.strip_prefix("relift:") else {
        return false;
    };
    let Ok(built) = obj.metadata().and_then(|m| m.modified()) else {
        return false;
    };
    let mut path = String::new();
    let mut seen = false;
    let mut chars = rule.chars().peekable();
    while let Some(ch) = chars.next() {
        match ch {
            '\\' if chars.next_if_eq(&'\n').is_some() => {}
            '\\' if chars.next_if_eq(&'\r').is_some() => {
                if chars.next_if_eq(&'\n').is_none() {
                    return false;
                }
            }
            '\\' => path.push(
                chars
                    .next_if(|c| matches!(c, ' ' | '\t' | '#'))
                    .unwrap_or('\\'),
            ),
            '$' if chars.next_if_eq(&'$').is_some() => path.push('$'),
            ' ' | '\t' | '\r' | '\n' => {
                if !path.is_empty() {
                    if !std::fs::metadata(&path)
                        .and_then(|m| m.modified())
                        .is_ok_and(|t| t <= built)
                    {
                        return false;
                    }
                    path.clear();
                    seen = true;
                }
            }
            _ => path.push(ch),
        }
    }
    seen && path.is_empty() && deps.ends_with('\n')
}

fn command_path(out: &Path) -> PathBuf {
    let mut name = out.as_os_str().to_owned();
    name.push(".cmd");
    name.into()
}

/// A failed or interrupted command may leave an output. Never mark it reusable.
fn forget_command(out: &Path) -> io::Result<()> {
    remove_if_present(&command_path(out))
}

fn remove_if_present(path: &Path) -> io::Result<()> {
    match std::fs::remove_file(path) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
        result => result,
    }
}

fn newer(a: &Path, b: &Path) -> bool {
    let m = |p: &Path| std::fs::metadata(p).and_then(|m| m.modified()).ok();
    match (m(a), m(b)) {
        (Some(x), Some(y)) => x > y,
        _ => true,
    }
}

/// Builds `plan` in `dir` with `jobs` parallel jobs (0: one per CPU),
/// through Ninja at `ninja` when given, else directly.
///
/// # Errors
///
/// A write error, a tool that cannot start, or a failed compile or link
/// (with the end of its output).
pub fn build(plan: &Plan, dir: &Path, ninja: Option<&Path>, jobs: u32) -> Result<(), Error> {
    build_with(plan, dir, ninja, jobs, &mut |_| {})
}

/// Finish a PIC partial link from either backend as a shared library, a
/// deterministic archive, or both. `symbols` and `exports.map` in `dir`
/// list the public ABI. Localizing *after* the partial link leaves no
/// private externals even when the client links with --whole-archive.
///
/// # Errors
/// Any build failure, including an unavailable helper in a static-only
/// product: the no-undefined shared link doubles as its closure check.
pub fn elf_library(
    plan: &Plan,
    dir: &Path,
    ninja: Option<&Path>,
    jobs: u32,
    name: &str,
    shared: bool,
    archive: bool,
) -> Result<(), Error> {
    let archived = uses_zig_cc(&plan.cc).then(|| {
        plan.compiles
            .iter()
            .map(|compile| compile.obj.clone())
            .collect()
    });
    let options = BuildOptions {
        env: &[],
        archived: archived.as_ref(),
    };
    build_with_env(plan, dir, ninja, jobs, options, &mut |_| {})?;
    let invoke = |cmd: &mut std::process::Command| -> Result<(), Error> {
        let output = cmd.current_dir(dir).output()?;
        if !output.status.success() {
            return Err(Error::Failed(format!(
                "{cmd:?}: {}",
                String::from_utf8_lossy(&output.stderr)
            )));
        }
        Ok(())
    };
    let so = format!("lib{name}.so");
    let (cc, args) = plan
        .cc
        .split_first()
        .ok_or_else(|| Error::Failed("no compiler".into()))?;
    invoke(
        relift_proc::command(cc)
            .args(args)
            .args([
                "-shared",
                "-Wl,-z,defs,-z,now,-z,relro,--version-script=exports.map",
            ])
            .arg(format!("-Wl,-soname,{so}"))
            .arg(&plan.output)
            .args(["-pthread", "-lm", "-o", &so]),
    )?;
    if !shared {
        std::fs::remove_file(dir.join(so))?;
    }
    if archive {
        let joined = std::fs::read(&plan.output)?;
        let exports = std::fs::read(dir.join("symbols"))?;
        elf::archive(&dir.join(format!("lib{name}.a")), &joined, &exports)?;
    }
    Ok(())
}

/// As [`build`], telling `on` about every finished step. With Ninja the
/// counts are Ninja's own (`NINJA_STATUS`); without it they count the
/// objects compiled and the link.
///
/// # Errors
///
/// As [`build`].
pub fn build_with(
    plan: &Plan,
    dir: &Path,
    ninja: Option<&Path>,
    jobs: u32,
    on: &mut dyn FnMut(Event),
) -> Result<(), Error> {
    build_with_env(plan, dir, ninja, jobs, BuildOptions::default(), on)
}

/// Optional settings shared by the Ninja and direct build drivers.
#[derive(Clone, Copy, Default)]
pub struct BuildOptions<'a> {
    /// Overrides inherited by compiler and archiver processes.
    pub env: &'a [(String, String)],
    /// Objects to pass to the Zig archiver instead of the final link.
    pub archived: Option<&'a std::collections::BTreeSet<PathBuf>>,
}

/// Build with a compiler environment, optionally whole-linking a set of
/// runtime objects through the Zig driver's static archiver.
pub fn build_with_env(
    plan: &Plan,
    dir: &Path,
    ninja: Option<&Path>,
    jobs: u32,
    BuildOptions { env, archived }: BuildOptions<'_>,
    on: &mut dyn FnMut(Event),
) -> Result<(), Error> {
    if plan.asm.is_none()
        && let Some(c) = plan.compiles.iter().find(|c| is_asm(&c.src))
    {
        return Err(Error::Failed(format!(
            "{} is assembly, but the plan names no assembler",
            c.src.display()
        )));
    }
    std::fs::create_dir_all(dir)?;
    for c in &plan.compiles {
        if let Some(p) = c.obj.parent() {
            std::fs::create_dir_all(p)?;
        }
    }
    let archive = archived
        .filter(|objects| plan.compiles.iter().any(|c| objects.contains(&c.obj)))
        .map(|objects| RuntimeArchive {
            zig: &plan.cc[0],
            objects,
            output: dir.join("librelift_rt.a"),
            mach_o: links_mach_o(&plan.cc),
        });
    if let Some(n) = ninja {
        let stamp = dir.join(".compiler-env");
        let env_stamp = if env.is_empty() && !stamp.exists() {
            None
        } else {
            relift_cache::write_if_changed(&stamp, format!("{env:?}").as_bytes())?;
            Some(stamp.as_path())
        };
        relift_cache::write_if_changed(
            &dir.join("build.ninja"),
            ninja_file_with_env_stamp(plan, dir, env_stamp, archive.as_ref()).as_bytes(),
        )?;
        let ninja_cmd = || {
            let mut cmd = relift_proc::command(n);
            cmd.current_dir(dir)
                .envs(env.iter().map(|(k, v)| (k, v)))
                .env("NINJA_STATUS", "@%f/%t/%r ")
                .arg("-j")
                .arg(job_count(jobs).to_string());
            cmd
        };
        let mut base = 0;
        if let Some(a) = &archive {
            run(
                ninja_cmd().arg("archive_inputs"),
                "ninja",
                on,
                |l, on| match status(l) {
                    Some((done, total, what)) => {
                        base = done;
                        on(Event::Step {
                            done,
                            total: total + 1,
                            what,
                        });
                        true
                    }
                    None => false,
                },
            )?;
            let step = a.step(plan, dir, env, true);
            let driver = Direct {
                cwd: PathBuf::new(),
                ..Direct::new(&plan.cc, plan.asm.as_deref())?
            };
            if step.dirty(&a.output, &driver) {
                step.run(&a.output, &driver, on)?;
                base += 1;
                on(Event::Step {
                    done: base,
                    total: base + 1,
                    what: &format!("archive {}", a.output.display()),
                });
            }
        }
        return run(&mut ninja_cmd(), "ninja", on, |l, on| match status(l) {
            Some((done, total, what)) => {
                on(Event::Step {
                    done: base + done,
                    total: base + total,
                    what,
                });
                true
            }
            None => false,
        });
    }
    let driver = Direct {
        env,
        ..Direct::new(&plan.cc, plan.asm.as_deref())?
    };
    let stale: Vec<&Compile> = plan
        .compiles
        .iter()
        .filter(|c| driver.compile_dirty(c))
        .collect();
    // The object list is in a response file to stay within host argv limits.
    let rsp = dir.join("link.rsp");
    let response = response_file(
        plan.compiles
            .iter()
            .filter(|c| !archived.is_some_and(|objects| objects.contains(&c.obj)))
            .map(|c| c.obj.as_path()),
    );
    let archive_flags = archive
        .as_ref()
        .map_or_else(Vec::new, |a| a.flags(&a.output));
    let archive_step = archive.as_ref().and_then(|a| {
        let step = a.step(plan, dir, env, false);
        (stale.iter().any(|c| a.objects.contains(&c.obj)) || step.dirty(&a.output, &driver))
            .then_some((a, step))
    });
    let archive_dirty = archive_step.is_some();
    let mut at = std::ffi::OsString::from("@");
    at.push(&rsp);
    let mut cmd = driver.cc();
    if archive.is_none() || !response.is_empty() {
        cmd.arg(at);
    }
    cmd.arg("-o")
        .arg(&plan.output)
        .args(archive_flags)
        .args(&plan.link_flags)
        .args(debug_map_flag(plan, &dir.display().to_string()));
    let relink = archive_dirty
        || archive
            .as_ref()
            .is_some_and(|a| newer(&a.output, &plan.output))
        || !stale.is_empty()
        || plan.compiles.iter().any(|c| newer(&c.obj, &plan.output))
        || plan
            .link_inputs
            .iter()
            .any(|input| newer(input, &plan.output))
        || !driver.made_by(&plan.output, &cmd, response.as_bytes());
    if relink {
        forget_command(&plan.output)?;
    }
    let total = stale.len() + usize::from(archive_dirty) + usize::from(relink);
    compile_parallel(&driver, &stale, job_count(jobs) as usize, total, on)?;
    if let Some((a, step)) = archive_step {
        step.run(&a.output, &driver, on)?;
        on(Event::Step {
            done: stale.len() + 1,
            total,
            what: &format!("archive {}", a.output.display()),
        });
    }
    if relink {
        relift_cache::write_if_changed(&rsp, response.as_bytes())?;
        run(&mut cmd, "link", on, |_, _| false)?;
        driver.record(&plan.output, &cmd, response.as_bytes())?;
        on(Event::Step {
            done: total,
            total,
            what: &format!("link {}", plan.output.display()),
        });
    }
    Ok(())
}

/// Reports that a test cannot run here, saying `why` (a missing tool or
/// device). Where tests must all run (`RELIFT_CI` set, as every CI job
/// sets it) it panics, so a missing tool fails the job instead of passing it
/// with nothing checked; elsewhere it prints the reason, and appends it to
/// the file `RELIFT_SKIP_LOG` names, if any, since cargo hides a passing
/// test's output. The test returns after it.
pub fn skip_test(why: &str) {
    let log = std::env::var_os("RELIFT_SKIP_LOG").map(PathBuf::from);
    skip_with(why, std::env::var_os("RELIFT_CI").is_some(), log.as_deref());
}

/// [`skip_test`] with the environment it reads given: `ci` (RELIFT_CI set)
/// and the log file.
fn skip_with(why: &str, ci: bool, log: Option<&Path>) {
    assert!(!ci, "RELIFT_CI is set, and this test cannot run: {why}");
    eprintln!("skipped: {why}");
    if let Some(log) = log {
        let test = std::thread::current().name().unwrap_or("?").to_string();
        let exe = std::env::args().next().unwrap_or_default();
        let line = format!("{exe} {test}: {why}\n");
        let mut old = std::fs::read(log).unwrap_or_default();
        old.extend_from_slice(line.as_bytes());
        let _ = relift_cache::write_if_changed(log, &old);
    }
}

/// Converts a compiler executable path for the string-based [`Plan`] and [`Graph`].
///
/// # Errors
///
/// Rejects a non-UTF-8 path rather than selecting a different executable.
pub fn compiler_path(path: &Path) -> Result<String, Error> {
    path.to_str()
        .map(str::to_owned)
        .ok_or_else(|| Error::Failed(format!("compiler path is not valid UTF-8: {path:?}")))
}

/// Finds `name` on `PATH`, with the host's executable suffix when it has
/// one (`.exe` on Windows).
pub fn find_tool(name: &str) -> Option<PathBuf> {
    let path = std::env::var_os("PATH")?;
    let file = format!("{name}{}", std::env::consts::EXE_SUFFIX);
    std::env::split_paths(&path)
        .map(|d| d.join(&file))
        .find(|p| p.is_file())
}

#[cfg(test)]
mod tests {
    #[test]
    fn a_skip_fails_where_every_test_must_run_and_is_logged_elsewhere() {
        let log = std::env::temp_dir().join(format!("relift-skip-log-{}", std::process::id()));
        let _ = std::fs::remove_file(&log);
        super::skip_with("no frobnicator on PATH", false, Some(&log));
        let text = std::fs::read_to_string(&log).unwrap_or_default();
        let _ = std::fs::remove_file(&log);
        assert!(text.contains("no frobnicator on PATH"), "{text}");
        let failed =
            std::panic::catch_unwind(|| super::skip_with("no frobnicator on PATH", true, None))
                .is_err();
        assert!(failed, "with RELIFT_CI set a skip fails the test");
    }

    use super::*;

    #[test]
    fn a_cgroup_limit_leaves_its_limit_less_what_it_holds() {
        assert_eq!(limit_room("8589934592\n", "1073741824\n"), Some(7 << 30));
        assert_eq!(limit_room("1000", "2000"), Some(0));
        assert_eq!(limit_room("max\n", "2000"), None);
    }

    fn plan() -> Plan {
        Plan {
            cc: vec!["clang".into()],
            asm: None,
            compiles: vec![Compile {
                src: "c/a b.c".into(),
                obj: "obj/a.o".into(),
                flags: vec!["-O2".into(), "-DX=\"y\"".into()],
                pool: None,
                stage: 0,
            }],
            output: "program".into(),
            link_flags: vec!["-lm".into()],
            link_inputs: vec![],
            pools: Vec::new(),
            root: None,
        }
    }

    #[test]
    fn pools_are_declared_and_used() {
        let mut p = plan();
        p.pools = vec![("heavy".into(), 2)];
        p.compiles[0].pool = Some("heavy".into());
        let t = ninja_file(&p, Path::new("."));
        assert!(t.contains("pool heavy\n  depth = 2\n"), "{t}");
        assert!(t.contains("  pool = heavy\n"), "{t}");
        let mut b = p.compiles[0].clone();
        b.obj = "obj/b.o".into();
        b.stage = 1;
        p.compiles.push(b);
        let t = ninja_file(&p, Path::new("."));
        assert!(t.contains("build stage0: phony obj/a.o\n"), "{t}");
        assert!(t.contains("build obj/b.o: cc c/a$ b.c || stage0\n"), "{t}");
    }

    #[test]
    fn asm_sources_go_to_the_assembler() {
        let mut p = plan();
        p.asm = Some(vec!["nasm".into(), "-w-all".into()]);
        p.compiles.push(Compile {
            src: "s/x86/mc.asm".into(),
            obj: "obj/mc.o".into(),
            flags: vec!["-f".into(), "elf64".into(), "-Is/".into()],
            pool: None,
            stage: 0,
        });
        let t = ninja_file(&p, Path::new("."));
        assert!(t.contains("asm = nasm -w-all\n"), "{t}");
        assert!(
            t.contains("rule asm\n  command = $asm $flags -MQ $out -MF $out.d -o $out $in\n"),
            "{t}"
        );
        assert!(
            t.contains("build obj/mc.o: asm s/x86/mc.asm\n  flags = -f elf64 -Is/\n"),
            "{t}"
        );
        assert!(t.contains("build obj/a.o: cc c/a$ b.c"), "{t}");
        p.asm = None;
        assert!(!ninja_file(&p, Path::new(".")).contains("rule asm"));
    }

    #[test]
    fn a_response_file_quotes_each_path_on_its_own_line() {
        let ps = [Path::new("obj/a b.o"), Path::new("obj/q\"x.o")];
        let t = response_file(ps.into_iter());
        if cfg!(windows) {
            assert_eq!(t, "\"obj/a b.o\"\n\"obj/q\"x.o\"\n");
        } else {
            assert_eq!(t, "\"obj/a b.o\"\n\"obj/q\\\"x.o\"\n");
        }
    }

    #[test]
    fn assembly_without_an_assembler_is_refused_before_ninja_runs() {
        let mut p = plan();
        p.compiles.push(Compile {
            src: "s/x86/mc.asm".into(),
            obj: "obj/mc.o".into(),
            flags: Vec::new(),
            pool: None,
            stage: 0,
        });
        let e = build_with(&p, Path::new("unused-dir"), None, 1, &mut |_| {}).expect_err("refused");
        assert!(e.to_string().contains("mc.asm"), "{e}");
    }

    fn moved(root: &str) -> (Plan, PathBuf) {
        let at = |p: &str| Path::new(root).join(p);
        let dir = at("projects/g/build/host");
        let plan = Plan {
            cc: vec!["clang".into()],
            asm: None,
            compiles: vec![Compile {
                src: dir.join("c/u.c"),
                obj: dir.join("obj/u.o"),
                flags: vec![
                    "-O2".into(),
                    format!(
                        "-I{}",
                        at("projects/g/build/host/runtime/core/include").display()
                    ),
                    "-I/usr/include/SDL3".into(),
                ],
                pool: None,
                stage: 0,
            }],
            output: dir.join("program"),
            link_inputs: vec![],
            link_flags: vec![
                dir.join("rt/librelift_rt.so").display().to_string(),
                "-Wl,-rpath,$ORIGIN/rt".into(),
            ],
            pools: Vec::new(),
            root: Some(root.into()),
        };
        (plan, dir)
    }

    #[test]
    fn mach_o_links_keep_the_build_directory_out_of_the_debug_map() {
        let cc = |a: &[&str]| a.iter().map(|s| s.to_string()).collect::<Vec<_>>();
        assert!(links_mach_o(&cc(&[
            "xcrun",
            "-target",
            "arm64-apple-ios17.0"
        ])));
        assert!(links_mach_o(&cc(&[
            "clang",
            "--target=x86_64-apple-macos13"
        ])));
        assert!(!links_mach_o(&cc(&[
            "zig",
            "cc",
            "-target",
            "x86_64-windows-gnu"
        ])));
        assert!(!links_mach_o(&cc(&[
            "zig",
            "cc",
            "-target",
            "aarch64-linux-gnu.2.31"
        ])));
        assert!(!links_mach_o(&cc(&[
            "/ndk/bin/aarch64-linux-android24-clang"
        ])));
        assert_eq!(links_mach_o(&cc(&["clang"])), cfg!(target_vendor = "apple"));
        let (mut p, d) = moved("/c");
        p.cc = cc(&["clang", "-target", "arm64-apple-ios17.0"]);
        let t = ninja_file(&p, &d);
        assert!(
            t.contains("command = $cc @$out.rsp -Wl,-oso_prefix,. -o $out $libs"),
            "{t}"
        );
        assert_eq!(
            debug_map_flag(&p, "/c/b").as_deref(),
            Some("-Wl,-oso_prefix,/c/b")
        );
        p.root = None;
        assert!(!ninja_file(&p, &d).contains("oso_prefix"));
        let (mut p, d) = moved("/c");
        p.cc = cc(&["zig", "cc", "-target", "x86_64-linux-gnu"]);
        assert!(!ninja_file(&p, &d).contains("oso_prefix"));
    }

    #[test]
    fn zig_mach_o_links_do_not_use_the_apple_debug_map_flag() {
        let (mut plan, dir) = moved("/c");
        plan.cc = ["/toolchain/bin/zig", "cc", "-target", "aarch64-macos"]
            .map(str::to_owned)
            .into();
        assert!(links_mach_o(&plan.cc));
        assert_eq!(debug_map_flag(&plan, "/c/b"), None);
        assert!(!ninja_file(&plan, &dir).contains("-oso_prefix"));

        if cfg!(target_vendor = "apple") {
            plan.cc.truncate(2);
            assert!(links_mach_o(&plan.cc));
            assert_eq!(debug_map_flag(&plan, "/c/b"), None);
            assert!(!ninja_file(&plan, &dir).contains("-oso_prefix"));
        }
    }

    #[test]
    fn paths_under_the_root_do_not_depend_on_where_it_is() {
        let (a, da) = moved("/home/a/cache");
        let (b, db) = moved("/mnt/other place/cache");
        let (ta, tb) = (ninja_file(&a, &da), ninja_file(&b, &db));
        assert_eq!(ta, tb);
        assert!(!ta.contains("/home/a"), "{ta}");
        assert!(ta.contains("build obj/u.o: cc c/u.c\n"), "{ta}");
        assert!(ta.contains("-Iruntime/core/include"), "{ta}");
        assert!(ta.contains("-I/usr/include/SDL3"), "{ta}");
        assert!(ta.contains("-fdebug-compilation-dir=."), "{ta}");
        assert!(
            ta.contains(
                "build program: link obj/u.o\n  libs = rt/librelift_rt.so '-Wl,-rpath,$$ORIGIN/rt'"
            ),
            "{ta}"
        );
    }

    #[test]
    fn relative_paths_climb_out_of_the_build_directory() {
        let root = Path::new("/c");
        let dir = Path::new("/c/projects/g/build/host/rt");
        assert_eq!(
            relative(root, dir, Path::new("/c/projects/g/build/host/obj/u.o")),
            Path::new("../obj/u.o")
        );
        assert_eq!(
            relative(root, dir, Path::new("/c/gb-runtime/src")),
            Path::new("../../../../../gb-runtime/src")
        );
        assert_eq!(relative(root, dir, dir), Path::new("."));
        assert_eq!(
            relative(root, dir, Path::new("/usr/lib")),
            Path::new("/usr/lib")
        );
    }

    #[test]
    fn a_profile_flag_moves_with_the_cache() {
        let root = Path::new("/c");
        let dir = Path::new("/c/projects/g/build/host");
        assert_eq!(
            relative_flag(
                root,
                dir,
                "-fprofile-instr-use=/c/projects/g/build/host/profile/0123.profdata"
            ),
            "-fprofile-instr-use=profile/0123.profdata"
        );
        assert_eq!(
            relative_flag(root, dir, "-fprofile-instr-use=/elsewhere/p.profdata"),
            "-fprofile-instr-use=/elsewhere/p.profdata"
        );
    }

    #[cfg(unix)]
    #[test]
    fn a_build_directory_behind_a_link_keeps_paths_outside_it_whole() {
        let base = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../target/tmp")
            .join(format!("relative-link-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let root = base.join("cache");
        let real = base.join("elsewhere").join("g");
        std::fs::create_dir_all(real.join("build/host")).unwrap();
        std::fs::create_dir_all(root.join("projects")).unwrap();
        std::fs::create_dir_all(root.join("sdk/lib")).unwrap();
        std::os::unix::fs::symlink(&real, root.join("projects/g")).unwrap();
        let dir = root.join("projects/g/build/host");
        let sdk = root.join("sdk/lib/a.c");
        assert_eq!(Paths::new(Some(&root), &dir).path(&sdk), sdk);
        let plain = root.join("projects/h/build/host");
        assert_eq!(
            Paths::new(Some(&root), &plain).path(&sdk),
            Path::new("../../../../sdk/lib/a.c")
        );
        std::fs::remove_dir_all(&base).unwrap();
    }

    #[test]
    fn schedule_stages_large_compiles_by_size() {
        const G: u64 = 1 << 30;
        // 16 jobs in 16 GiB: light compiles are at most 1 GiB.
        let needs = [G / 4, 3 * G, G / 8, 4 * G, G / 2, 40 * G, 3 * G / 2];
        let s = schedule(&needs, 16, 16 * G);
        assert_eq!(s.jobs, 16);
        let got: Vec<(Vec<usize>, u32)> = s
            .stages
            .iter()
            .map(|g| (g.members.clone(), g.depth))
            .collect();
        assert_eq!(
            got,
            vec![(vec![6], 10), (vec![1, 3], 4), (vec![5], 1)],
            "{s:?}"
        );
        assert!(schedule(&[G / 8; 4], 4, 16 * G).stages.is_empty());
    }

    #[test]
    fn compile_memory_grows_with_the_source() {
        assert!(compile_memory(8 << 20) > compile_memory(1 << 20));
        assert!(compile_memory(8 << 20) >= 900 << 20);
    }

    #[test]
    fn ninja_file_escapes_paths_and_quotes_flags() {
        let t = ninja_file(&plan(), Path::new("."));
        assert!(
            t.contains("command = $cc @$out.rsp -o $out $libs\n  rspfile = $out.rsp\n  rspfile_content = $in\n"),
            "{t}"
        );
        assert!(
            t.contains("build obj/a.o: cc c/a$ b.c\n  flags = -O2 '-DX=\"y\"'"),
            "{t}"
        );
        assert!(
            t.contains("build program: link obj/a.o\n  libs = -lm"),
            "{t}"
        );
        assert!(t.contains("deps = gcc"));
    }

    #[test]
    fn ninja_status_lines_split_and_other_lines_do_not() {
        assert_eq!(status("@12/340/8 cc a b.c"), Some((12, 340, "cc a b.c")));
        assert_eq!(status("@1/2/3 link program"), Some((1, 2, "link program")));
        assert_eq!(status("FAILED: x.o"), None);
        assert_eq!(status("@x/2/3 cc"), None);
        assert_eq!(status("@1/2 cc"), None);
        assert_eq!(status("ninja: no work to do."), None);
    }

    #[test]
    fn explicit_jobs_are_kept_and_zero_means_the_cpus() {
        assert_eq!(job_count(7), 7);
        assert!(job_count(0) >= 1);
    }

    #[test]
    fn shell_quoting() {
        assert_eq!(sh("plain-1.c"), "plain-1.c");
        assert_eq!(sh("it's"), "'it'\\''s'");
        assert_eq!(sh(""), "''");
    }
}
