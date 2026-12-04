//! Compiling a guest's program outside the Switch pipeline: the lifted
//! files, the program files and the runtime layers the guest names
//! ([`Layers`]), with the runtime and, for a guest that shares them, every
//! lifted library kept as objects in the cache by content.

use std::path::{Path, PathBuf};

use relift_build::{Compile, Plan};
use relift_progress::{Line, Paint, noun};

use crate::cross;
use crate::import::{BoxError, cache_root};
use crate::settings::Settings;
use crate::ui::Ui;

fn c_files(dir: &Path) -> Result<Vec<PathBuf>, BoxError> {
    let mut v: Vec<PathBuf> = std::fs::read_dir(dir)
        .map_err(|e| format!("{}: {e}", dir.display()))?
        .filter_map(|e| e.ok().map(|e| e.path()))
        .filter(|p| p.extension().is_some_and(|x| x == "c" || x == "S"))
        .collect();
    v.sort();
    Ok(v)
}

/// What a guest's program compiles: the runtime directories, the include
/// directories of lifted code and of the runtime and program files (below
/// the runtime root), the optimization of lifted code in a dev build (a
/// release build uses [`crate::build::RELEASE_LIFTED_OPT`]) and the name of
/// the shared runtime object's cache. A guest names what it needs and
/// takes the rest from [`Layers::BASE`].
pub(crate) struct Layers {
    pub(crate) dirs: &'static [&'static str],
    /// Single runtime files compiled besides the directories `dirs`.
    pub(crate) files: &'static [&'static str],
    /// The runtime directories copied into the cache before the build
    /// ([`crate::build::mirror_runtime`]), so the compile commands name
    /// files inside the cache and the runtime object is kept whatever path
    /// the runtime has (its key leaves the include paths out); empty
    /// compiles the runtime where it is.
    pub(crate) mirror: &'static [&'static str],
    pub(crate) lifted_inc: &'static [&'static str],
    pub(crate) rt_inc: &'static [&'static str],
    pub(crate) lifted_opt: &'static str,
    /// The optimization of lifted code in a release build, when it is not
    /// [`crate::build::RELEASE_LIFTED_OPT`].
    pub(crate) release_lifted_opt: Option<&'static str>,
    pub(crate) cache: &'static str,
    /// Whether the layers include the A64 header, which needs 16-byte
    /// compare-and-swap on an x86-64 host.
    pub(crate) cx16: bool,
    /// Whether the lifted files of one directory (but `unit.c`, which holds
    /// the program's identity) compile once into an object kept by content
    /// in the shared cache, so a program that lifts the same libraries
    /// again compiles none of them.
    pub(crate) share_lifted: bool,
    /// Whether a release build uses [`crate::build::release_compiler`]
    /// (or the host's C compiler, as a dev build does).
    pub(crate) release_compiler: bool,
    /// Whether a cross build's backends include the Vulkan loader's
    /// libraries.
    pub(crate) cross_vk: bool,
    /// Whether the program links C++ code, and so the C++ library.
    pub(crate) cxx: bool,
    /// Defines of lifted files, by whether the build is a release one.
    pub(crate) lifted_defines: fn(bool) -> Vec<String>,
    /// Defines of runtime and program files, by whether the build is a
    /// release one.
    pub(crate) rt_defines: fn(bool) -> Vec<String>,
    /// The optimization of one lifted file (its path and the C directory),
    /// when it is not the guest's `lifted_opt`.
    pub(crate) file_opt: fn(&Path, &Path) -> Option<&'static str>,
    /// Libraries the guest builds itself and the program links, for the
    /// host or the cross target's triple and by whether the build is a
    /// release one; a program older than one of them is linked again.
    pub(crate) libraries: Option<Libraries>,
    /// Compiles the guest adds to the runtime object.
    pub(crate) runtime_extra: Option<RuntimeExtra>,
    /// Runtime files, as paths below the runtime root, that the layers do
    /// not compile: another architecture's implementation of a file the
    /// layer picks one of.
    pub(crate) skip: &'static [&'static str],
}

/// Builds the libraries of [`Layers::libraries`]: the settings, the
/// runtime root, the cross target's triple and whether the build is a
/// release one.
pub(crate) type Libraries =
    fn(&Settings, &Path, Option<&str>, bool) -> Result<Vec<PathBuf>, BoxError>;

/// Lists the compiles of [`Layers::runtime_extra`].
pub(crate) type RuntimeExtra = fn(&RuntimeCtx<'_>) -> Result<Vec<Compile>, BoxError>;

/// What [`Layers::runtime_extra`] compiles with: the settings, the
/// runtime root, the runtime object's cache directory, whether the
/// compiler is zig's, and the position-independent and static-runtime
/// flags of the build.
pub(crate) struct RuntimeCtx<'a> {
    pub(crate) settings: &'a Settings,
    pub(crate) rt: &'a Path,
    pub(crate) rt_dir: &'a Path,
    pub(crate) zig: bool,
    pub(crate) pic: Option<String>,
    pub(crate) static_rt: Option<String>,
}

fn no_defines(_: bool) -> Vec<String> {
    Vec::new()
}

fn guest_opt(_: &Path, _: &Path) -> Option<&'static str> {
    None
}

impl Layers {
    /// The layers of a guest that names nothing but its directories.
    pub(crate) const BASE: Layers = Layers {
        dirs: &[],
        files: &[],
        mirror: &[],
        lifted_inc: &[],
        rt_inc: &[],
        lifted_opt: "-O1",
        release_lifted_opt: None,
        cache: "",
        cx16: false,
        share_lifted: false,
        release_compiler: true,
        cross_vk: false,
        cxx: false,
        lifted_defines: no_defines,
        rt_defines: no_defines,
        file_opt: guest_opt,
        libraries: None,
        runtime_extra: None,
        skip: &[],
    };
}

/// The runtime sources of `layers` below the runtime root `rt`: the C and
/// assembly files of each directory, sorted, then the single files.
pub(crate) fn runtime_sources(rt: &Path, layers: &Layers) -> Result<Vec<PathBuf>, BoxError> {
    let mut out = Vec::new();
    for layer in layers.dirs {
        out.extend(c_files(&rt.join(layer))?);
    }
    out.retain(|f| !layers.skip.iter().any(|s| f.ends_with(s)));
    out.extend(layers.files.iter().map(|f| rt.join(f)));
    Ok(out)
}

/// Compiles the lifted files `lifted` and the program files `prog` of
/// `cdir` with the runtime layers `layers` and links `game` in `out`.
pub(crate) fn compile_layers(
    settings: &Settings,
    out: &Path,
    cdir: &Path,
    (lifted, prog): (&[PathBuf], &[PathBuf]),
    layers: &Layers,
    (release, cross): (bool, Option<&cross::Build>),
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let rt_real = crate::build::runtime_dir(settings);
    let croot = crate::paths::canonical(cache_root(settings)?)?;
    let mirrored = !layers.mirror.is_empty();
    let rt = if mirrored {
        let base = croot.join(layers.cache);
        std::fs::create_dir_all(&base)?;
        let lock_path = base.join("lock");
        relift_cache::write_if_changed(&lock_path, b"")?;
        let lock = std::fs::File::open(&lock_path)?;
        lock.lock()?;
        crate::build::mirror_runtime(&rt_real, &base.join("src"), layers.mirror)?
    } else {
        rt_real.clone()
    };
    let root = mirrored.then(|| croot.clone());
    let inc = |p: &str| format!("-I{}", rt.join(p).display());
    let cc = match cross {
        Some(c) => c.cc(),
        None if release && layers.release_compiler => crate::build::release_compiler(settings)?,
        None => crate::build::c_compiler(&settings.toolchain)?,
    };
    let zig = cc.len() > 1;
    let cx16 = layers.cx16 && cross.is_none() && cfg!(target_arch = "x86_64");
    let pic = cross.filter(|c| c.pic()).map(|_| "-fPIC".to_string());
    let cpu_flags: Vec<String> = match cross {
        None => {
            let (flags, note) = crate::cpu::host(settings)?.build_flags(&cc, &croot)?;
            if let Some(n) = note {
                ui.note(&Line::new().paint(Paint::Yellow, "warning").text(n));
            }
            flags
        }
        Some(_) => Vec::new(),
    };
    let base: Vec<String> = ["-std=c11", "-O2", "-ffp-contract=off"]
        .iter()
        .map(|s| s.to_string())
        .chain(cpu_flags.iter().cloned())
        .chain(cx16.then(|| "-mcx16".to_string()))
        .chain(zig.then_some("-fno-sanitize=undefined".to_string()))
        .chain(pic.clone())
        .collect();
    let static_rt = (cross.is_none() && cfg!(windows)).then_some("-DRL_STATIC_RUNTIME".to_string());
    let opt = match layers.release_lifted_opt {
        Some(o) if release => o,
        _ => crate::build::lifted_opt(release, layers.lifted_opt),
    };
    let lifted_flags: Vec<String> = base
        .iter()
        .map(|f| if f == "-O2" { opt.into() } else { f.clone() })
        .chain(
            ["-fno-omit-frame-pointer"]
                .into_iter()
                .chain(cross.is_none().then_some(if settings.emit.line_tables {
                    "-gline-tables-only"
                } else {
                    "-g0"
                }))
                .map(String::from),
        )
        .chain(layers.lifted_inc.iter().map(|p| inc(p)))
        .chain(static_rt.clone())
        .chain((layers.lifted_defines)(release))
        .collect();
    let mut extras = match cross {
        Some(c) => c.extras(&rt, layers.cross_vk)?,
        None => crate::runtime_link::extras(&rt, &croot)?,
    };
    extras.vk.clear();
    ui.note(&Line::new().text(extras.note()));
    let rt_flags: Vec<String> = base
        .iter()
        .cloned()
        .chain(
            cross
                .is_none()
                .then_some("-g")
                .into_iter()
                .chain([
                    "-fno-omit-frame-pointer",
                    "-D_GNU_SOURCE",
                    "-D_DARWIN_C_SOURCE",
                    "-DRL_BUILDING_RUNTIME",
                    "-DRL_CHECKS",
                ])
                .map(String::from),
        )
        .chain(layers.rt_inc.iter().map(|p| inc(p)))
        .chain(extras.defines())
        .chain(static_rt.clone())
        .chain((!release && cross.is_none()).then(|| "-DRL_DEV_RUN".to_string()))
        .chain((layers.rt_defines)(release))
        .collect();
    let obj = |src: &Path, tag: &str| {
        let stem = src
            .strip_prefix(cdir)
            .or_else(|_| src.strip_prefix(&rt))
            .unwrap_or(src);
        out.join("obj").join(tag).join(stem).with_extension("o")
    };
    let shared = cross.is_some() || !cfg!(windows);
    let (kept, lifted): (Vec<&PathBuf>, Vec<&PathBuf>) = lifted.iter().partition(|f| {
        layers.share_lifted && shared && f.file_name().is_some_and(|n| n != "unit.c")
    });
    // The cold copy of a unit (the files under its `cold` directory) runs
    // only code that discovery missed, and a Switch build already compiles
    // it without debug info; line tables cost about 40% of the compile time
    // of a lifted file at -O0.
    let cold_flags: Vec<String> = lifted_flags
        .iter()
        .filter(|f| f.as_str() != "-gline-tables-only")
        .cloned()
        .chain(["-g0".to_string()])
        .collect();
    let mut compiles: Vec<Compile> = lifted
        .iter()
        .map(|s| Compile {
            src: (*s).clone(),
            obj: obj(s, "lifted"),
            flags: {
                let flags = if s
                    .strip_prefix(cdir)
                    .is_ok_and(|r| r.components().any(|c| c.as_os_str() == "cold"))
                {
                    &cold_flags
                } else {
                    &lifted_flags
                };
                match (layers.file_opt)(s, cdir) {
                    Some(o) => flags
                        .iter()
                        .map(|f| if f == opt { o.into() } else { f.clone() })
                        .collect(),
                    None => flags.clone(),
                }
            },
            pool: None,
            stage: 0,
        })
        .collect();
    let rt_compiles = runtime_sources(&rt, layers)?;
    let (prog, resources) = crate::winres::split(prog);
    for s in &prog {
        compiles.push(Compile {
            src: s.clone(),
            obj: obj(s, "prog"),
            flags: rt_flags
                .iter()
                .cloned()
                .chain([crate::build::build_dir_flag(out)])
                .collect(),
            pool: None,
            stage: 0,
        });
    }
    let jobs = relift_build::job_count(settings.jobs);
    let ninja = crate::build::tool(&settings.toolchain.ninja, "ninja");
    let keyed = if mirrored {
        format!(
            "{cc:?}\n{:?}",
            rt_flags
                .iter()
                .filter(|f| !f.starts_with("-I"))
                .collect::<Vec<_>>()
        )
    } else {
        format!("{cc:?}\n{rt_flags:?}\n{}", rt.display())
    };
    let key: String = relift_switch_formats::sha256(keyed.as_bytes())[..8]
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    let rt_dir = croot.join(layers.cache).join(&key);
    let rt_obj = |s: &Path| {
        let stem = s.strip_prefix(&rt).unwrap_or(s);
        rt_dir.join("obj").join(stem).with_extension("o")
    };
    let mut rt_plan_compiles: Vec<Compile> = rt_compiles
        .iter()
        .map(|s| Compile {
            src: s.clone(),
            obj: if shared { rt_obj(s) } else { obj(s, "rt") },
            flags: if cross.is_none() && crate::cpu::is_check_source(s) {
                crate::cpu::check_flags(&rt_flags, &cpu_flags, true)
            } else {
                rt_flags.clone()
            },
            pool: None,
            stage: 0,
        })
        .collect();
    rt_plan_compiles.extend(extras.compiles(&rt, &rt_flags, &|s| {
        if shared { rt_obj(s) } else { obj(s, "rt") }
    }));
    if let Some(extra) = layers.runtime_extra {
        std::fs::create_dir_all(&rt_dir)?;
        rt_plan_compiles.extend(extra(&RuntimeCtx {
            settings,
            rt: &rt,
            rt_dir: &rt_dir,
            zig,
            pic,
            static_rt,
        })?);
    }
    let libraries = match layers.libraries {
        Some(build) => build(settings, &rt_real, cross.map(cross::Build::triple), release)?,
        None => Vec::new(),
    };
    let row = ui.row("");
    ui.begin(row, "compile");
    let mut link: Vec<String> = Vec::new();
    let mut n = 0;
    let exe = out.join(match cross {
        Some(c) => c.program(&crate::progname::stem()),
        None => crate::progname::program(),
    });
    if shared {
        std::fs::create_dir_all(&rt_dir)?;
        let lock_path = rt_dir.join("lock");
        relift_cache::write_if_changed(&lock_path, b"")?;
        let lock = std::fs::File::open(&lock_path)?;
        lock.lock()?;
        let rt_o = rt_dir.join("runtime.o");
        let pools = crate::build::memory_pools(&mut rt_plan_compiles, jobs);
        let plan = Plan {
            cc: cc.clone(),
            asm: extras.assembler(),
            compiles: rt_plan_compiles,
            output: rt_o.clone(),
            link_flags: ["-r", "-nostdlib"].map(String::from).into(),
            pools,
            root: root.clone(),
        };
        n += crate::build::build_plans(
            ui,
            row,
            &[(plan, rt_dir.clone())],
            ninja.as_deref(),
            jobs,
            "",
        )?;
        drop(lock);
        let time = |p: &Path| std::fs::metadata(p).and_then(|m| m.modified()).ok();
        let newer = std::iter::once(&rt_o)
            .chain(&libraries)
            .any(|p| time(p) > time(&exe));
        if newer && exe.exists() {
            std::fs::remove_file(&exe)?;
        }
        link.push(rt_o.display().to_string());
        let mut groups: std::collections::BTreeMap<&Path, Vec<&PathBuf>> =
            std::collections::BTreeMap::new();
        for f in &kept {
            if let Some(dir) = f.parent() {
                groups.entry(dir).or_default().push(f);
            }
        }
        let store = croot.join(format!("{}-lifted", layers.cache));
        let mut entries = Vec::new();
        for (dir, files) in groups {
            let cold = dir
                .strip_prefix(cdir)
                .is_ok_and(|r| r.components().any(|c| c.as_os_str() == "cold"));
            let flags = if cold { &cold_flags } else { &lifted_flags };
            entries.push(shared_lifted(&cc, flags, &store, dir, files, jobs)?);
        }
        n += build_shared(&entries, (ninja.as_deref(), jobs), (ui, row))?;
        prune_store(&store, STORE_KEEP);
        for e in &entries {
            if time(&e.output) > time(&exe) && exe.exists() {
                std::fs::remove_file(&exe)?;
            }
            link.push(e.output.display().to_string());
        }
    } else {
        compiles.extend(rt_plan_compiles);
    }
    let pools = crate::build::memory_pools(&mut compiles, jobs);
    let libs: Vec<String> = if let Some(c) = cross {
        c.libs(&crate::progname::stem())
    } else if cfg!(windows) {
        [
            "-lpthread",
            "-lm",
            "-lws2_32",
            "-luserenv",
            "-lntdll",
            "-lbcrypt",
            crate::xlate::WINDOWS_SYNCH_LIB,
        ]
        .map(String::from)
        .into()
    } else {
        let mut l: Vec<String> = ["-lpthread", "-lm", "-ldl"].map(String::from).into();
        if zig && cfg!(target_os = "linux") && !layers.cxx {
            l.push("-lunwind".into());
        }
        l
    };
    let cxx_libs: &[&str] = match cross {
        _ if !layers.cxx => &[],
        Some(cross::Build::Android(_)) => &["-static-libstdc++", "-lc++_static", "-lc++abi"],
        Some(cross::Build::Ios(_)) => &[],
        None if zig || cfg!(target_vendor = "apple") => &["-lc++"],
        None => &["-lstdc++"],
    };
    let plan = Plan {
        cc: cc.clone(),
        asm: None,
        compiles,
        output: exe,
        link_flags: link
            .into_iter()
            .chain(resources)
            .chain(libraries.iter().map(|l| l.display().to_string()))
            .chain(libs)
            .chain(cxx_libs.iter().map(|l| (*l).to_string()))
            .chain(extras.libs())
            .collect(),
        pools,
        root,
    };
    n += crate::build::build_plans(
        ui,
        row,
        &[(plan, out.to_path_buf())],
        ninja.as_deref(),
        jobs,
        "",
    )?;
    ui.done(row, Line::new().text(noun(n as u64, "file")));
    Ok(())
}

/// One entry of the shared lifted store, ready to build: its plan, its
/// directory and the lock that keeps another build out of it until it is
/// built.
struct SharedEntry {
    plan: Plan,
    dir: PathBuf,
    output: PathBuf,
    _lock: std::fs::File,
}

/// The entry of the C files `files` of one lifted unit directory `dir` in
/// the store `store`, keyed by the content of the files, the compiler and
/// the flags: the sources are copied into the entry so the compile
/// commands do not name the project, and a later build of the same
/// libraries finds the object and compiles nothing. [`build_shared`]
/// builds it.
fn shared_lifted(
    cc: &[String],
    flags: &[String],
    store: &Path,
    dir: &Path,
    files: Vec<&PathBuf>,
    jobs: u32,
) -> Result<SharedEntry, BoxError> {
    let mut texts: Vec<(String, Vec<u8>)> = Vec::new();
    for f in files {
        let name = f
            .file_name()
            .map(|n| n.to_string_lossy().into_owned())
            .unwrap_or_default();
        texts.push((name, std::fs::read(f)?));
    }
    let prelude = std::fs::read(dir.join(relift_emit::PRELUDE_NAME))?;
    let mut hashed = format!("{cc:?}\n{flags:?}\n").into_bytes();
    hashed.extend_from_slice(&prelude);
    for (n, t) in &texts {
        hashed.extend_from_slice(n.as_bytes());
        hashed.extend_from_slice(&relift_switch_formats::sha256(t));
    }
    let key: String = relift_switch_formats::sha256(&hashed)[..12]
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    let entry = store.join(key);
    std::fs::create_dir_all(&entry)?;
    let lock_path = entry.join("lock");
    relift_cache::write_if_changed(&lock_path, b"")?;
    let lock = std::fs::File::open(&lock_path)?;
    lock.lock()?;
    std::fs::create_dir_all(entry.join("src"))?;
    relift_cache::write_if_changed(&entry.join("src").join(relift_emit::PRELUDE_NAME), &prelude)?;
    let mut compiles = Vec::new();
    for (n, t) in &texts {
        let src = entry.join("src").join(n);
        relift_cache::write_if_changed(&src, t)?;
        compiles.push(Compile {
            src: src.clone(),
            obj: entry.join("obj").join(n).with_extension("o"),
            flags: flags.to_vec(),
            pool: None,
            stage: 0,
        });
    }
    relift_cache::write_if_changed(&entry.join(USED_FILE), now_secs().to_string().as_bytes())?;
    let output = entry.join("module.o");
    let pools = crate::build::memory_pools(&mut compiles, jobs);
    Ok(SharedEntry {
        plan: Plan {
            cc: cc.to_vec(),
            asm: None,
            compiles,
            output: output.clone(),
            link_flags: ["-r", "-nostdlib"].map(String::from).into(),
            pools,
            root: None,
        },
        dir: entry,
        output,
        _lock: lock,
    })
}

/// The file of a store entry that holds when a build last used it, in
/// seconds since the Unix epoch.
const USED_FILE: &str = "used";

/// How many entries of a shared lifted store [`prune_store`] keeps: the
/// libraries of the last few programs built (each entry is one library,
/// 50 to 300 MB of objects).
const STORE_KEEP: usize = 48;

fn now_secs() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.as_secs())
}

/// Removes all but the `keep` most recently used entries of the shared
/// lifted store `store` (each key is a content hash, so a store left alone
/// grows by every library change; one machine's held 277 entries, 43 GB).
/// An entry another build holds is never removed: its lock is taken
/// without waiting first, and an entry whose lock is held, this build's
/// own included, stays. An entry with no use time (older builds) counts as
/// the oldest. Errors are ignored: pruning never fails a build.
fn prune_store(store: &Path, keep: usize) {
    let Ok(dir) = std::fs::read_dir(store) else {
        return;
    };
    let mut entries: Vec<(u64, PathBuf)> = dir
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.is_dir())
        .map(|p| {
            let used = std::fs::read_to_string(p.join(USED_FILE))
                .ok()
                .and_then(|s| s.trim().parse().ok())
                .unwrap_or(0);
            (used, p)
        })
        .collect();
    entries.sort_unstable_by(|a, b| b.0.cmp(&a.0).then_with(|| a.1.cmp(&b.1)));
    for (_, path) in entries.into_iter().skip(keep) {
        let Ok(lock) = std::fs::File::open(path.join("lock")) else {
            continue;
        };
        if lock.try_lock().is_ok() {
            let _ = std::fs::remove_dir_all(&path);
        }
    }
}

/// What one shared entry takes from the build's budget while it builds:
/// a job per file up to all `jobs`, and the memory of its largest
/// compiles that many of them run at once, at most `memory` (an entry
/// larger than the whole budget runs alone, its own pools bounding it).
fn entry_need(plan: &Plan, jobs: u32, memory: u64) -> (u32, u64) {
    let want = u32::try_from(plan.compiles.len())
        .unwrap_or(u32::MAX)
        .clamp(1, jobs.max(1));
    let mut needs: Vec<u64> = plan
        .compiles
        .iter()
        .map(|c| relift_build::compile_memory(std::fs::metadata(&c.src).map_or(0, |m| m.len())))
        .collect();
    needs.sort_unstable_by(|a, b| b.cmp(a));
    let mem: u64 = needs.iter().take(want as usize).sum();
    (want, mem.min(memory))
}

/// Runs `work` on every item of `items` side by side, never with more than
/// `jobs` jobs or `memory` bytes taken in all, as `need` says per item;
/// `on_done` hears each result on the calling thread (with `None` about
/// every 250 ms while nothing finishes).
fn side_by_side<T: Sync, R: Send>(
    items: &[T],
    (jobs, memory): (u32, u64),
    need: &(dyn Fn(&T) -> (u32, u64) + Sync),
    work: &(dyn Fn(&T, u32) -> R + Sync),
    on_done: &mut dyn FnMut(Option<R>),
) {
    use std::sync::{Condvar, Mutex, PoisonError, mpsc};
    let jobs = jobs.max(1);
    let free = Mutex::new((jobs, memory));
    let freed = Condvar::new();
    let next = Mutex::new(0usize);
    let (tx, rx) = mpsc::channel::<R>();
    std::thread::scope(|scope| {
        for _ in 0..(jobs as usize).min(items.len()) {
            let tx = tx.clone();
            let (free, freed, next) = (&free, &freed, &next);
            scope.spawn(move || {
                loop {
                    let i = {
                        let mut n = next.lock().unwrap_or_else(PoisonError::into_inner);
                        let i = *n;
                        *n += 1;
                        i
                    };
                    let Some(item) = items.get(i) else {
                        return;
                    };
                    let (want, mem) = need(item);
                    let (want, mem) = (want.clamp(1, jobs), mem.min(memory));
                    {
                        let mut f = free.lock().unwrap_or_else(PoisonError::into_inner);
                        while f.0 < want || f.1 < mem {
                            f = freed.wait(f).unwrap_or_else(PoisonError::into_inner);
                        }
                        f.0 -= want;
                        f.1 -= mem;
                    }
                    let r = work(item, want);
                    {
                        let mut f = free.lock().unwrap_or_else(PoisonError::into_inner);
                        f.0 += want;
                        f.1 += mem;
                    }
                    freed.notify_all();
                    if tx.send(r).is_err() {
                        return;
                    }
                }
            });
        }
        drop(tx);
        loop {
            match rx.recv_timeout(std::time::Duration::from_millis(250)) {
                Ok(r) => on_done(Some(r)),
                Err(mpsc::RecvTimeoutError::Timeout) => on_done(None),
                Err(mpsc::RecvTimeoutError::Disconnected) => break,
            }
        }
    });
}

/// Builds the shared entries side by side (a program with hundreds of
/// libraries has hundreds of entries of one or two files each, which one
/// after another leave all but one core idle), within the build's jobs and
/// the memory budget of [`crate::build::memory_pools`] (three fifths of
/// the memory available now). Returns the number of steps run.
fn build_shared(
    entries: &[SharedEntry],
    (ninja, jobs): (Option<&Path>, u32),
    (ui, row): (&mut Ui, usize),
) -> Result<usize, BoxError> {
    let jobs = relift_build::job_count(jobs).max(1);
    let memory = relift_build::available_memory().map_or(u64::MAX, |m| m / 5 * 3);
    let compile = relift_progress::Metrics {
        unit: "libraries",
        elapsed: true,
        ..relift_progress::Metrics::default()
    };
    ui.update(row, compile.clone());
    let total = entries.len() as u64;
    let (mut steps, mut finished, mut failed) = (0, 0u64, None);
    side_by_side(
        entries,
        (jobs, memory),
        &|e: &SharedEntry| entry_need(&e.plan, jobs, memory),
        &|e: &SharedEntry, want| {
            let mut done = 0;
            relift_build::build_with(&e.plan, &e.dir, ninja, want, &mut |ev| {
                if let relift_build::Event::Step { done: d, .. } = ev {
                    done = d;
                }
            })
            .map(|()| done)
            .map_err(|e| e.to_string())
        },
        &mut |r| match r {
            None => ui.tick(),
            Some(r) => {
                finished += 1;
                match r {
                    Ok(d) => steps += d,
                    Err(e) => {
                        failed.get_or_insert(e);
                    }
                }
                ui.update(
                    row,
                    relift_progress::Metrics {
                        done: finished,
                        total: Some(total),
                        ..compile.clone()
                    },
                );
            }
        },
    );
    match failed {
        Some(e) => Err(e.into()),
        None => Ok(steps),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Runs `side_by_side` over `needs` and returns the most items that
    /// ran at once and the results in finishing order.
    fn overlap(needs: &[(u32, u64)], budget: (u32, u64)) -> (usize, Vec<usize>) {
        use std::sync::atomic::{AtomicUsize, Ordering};
        let running = AtomicUsize::new(0);
        let most = AtomicUsize::new(0);
        let items: Vec<usize> = (0..needs.len()).collect();
        let mut done = Vec::new();
        side_by_side(
            &items,
            budget,
            &|i: &usize| needs[*i],
            &|i: &usize, _| {
                let now = running.fetch_add(1, Ordering::SeqCst) + 1;
                most.fetch_max(now, Ordering::SeqCst);
                std::thread::sleep(std::time::Duration::from_millis(100));
                running.fetch_sub(1, Ordering::SeqCst);
                *i
            },
            &mut |r| done.extend(r),
        );
        (most.load(Ordering::SeqCst), done)
    }

    /// A store entry `name` with its object and lock file, last used at
    /// `used` (no use time when `None`, as older builds left them).
    fn entry(store: &Path, name: &str, used: Option<u64>) -> PathBuf {
        let e = store.join(name);
        std::fs::create_dir_all(&e).unwrap();
        relift_cache::write_if_changed(&e.join("module.o"), b"o").unwrap();
        relift_cache::write_if_changed(&e.join("lock"), b"").unwrap();
        if let Some(u) = used {
            relift_cache::write_if_changed(&e.join(USED_FILE), u.to_string().as_bytes()).unwrap();
        }
        e
    }

    #[test]
    fn the_store_keeps_the_newest_entries_and_any_a_build_holds() {
        let store =
            std::env::temp_dir().join(format!("relift-layers-prune-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&store);
        let newest = entry(&store, "a", Some(500));
        let second = entry(&store, "b", Some(400));
        let old = entry(&store, "c", Some(100));
        let held = entry(&store, "d", Some(50));
        let unknown = entry(&store, "e", None);
        let lock = std::fs::File::open(held.join("lock")).unwrap();
        lock.lock().unwrap();
        prune_store(&store, 2);
        assert!(newest.exists() && second.exists(), "the two newest stay");
        assert!(held.exists(), "an entry a build holds stays");
        assert!(!old.exists() && !unknown.exists(), "older entries go");
        drop(lock);
        prune_store(&store, 2);
        assert!(!held.exists(), "once released it goes too");
        assert!(newest.exists() && second.exists());
        prune_store(&store.join("missing"), 2);
        let _ = std::fs::remove_dir_all(&store);
    }

    #[test]
    fn two_small_entries_build_side_by_side() {
        let (most, mut done) = overlap(&[(1, 10), (1, 10)], (16, 100));
        assert_eq!(most, 2);
        done.sort_unstable();
        assert_eq!(done, [0, 1]);
    }

    #[test]
    fn entries_wait_for_jobs_and_memory_and_one_larger_than_the_budget_runs_alone() {
        assert_eq!(overlap(&[(1, 60), (1, 60), (1, 60)], (16, 100)).0, 1);
        assert_eq!(overlap(&[(8, 10), (8, 10), (8, 10)], (16, 100)).0, 2);
        let (most, done) = overlap(&[(1, 500), (1, 500)], (16, 100));
        assert_eq!((most, done.len()), (1, 2));
    }
}
