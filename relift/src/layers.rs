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
    (layers, extra_libs): (&Layers, &[PathBuf]),
    (release, cross): (bool, Option<&cross::Build>),
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let rt_real = crate::build::runtime_dir(settings);
    let croot = crate::paths::canonical(cache_root(settings)?)?;
    let mirrored = !layers.mirror.is_empty();
    let rt = if mirrored {
        let base = croot.join(layers.cache);
        std::fs::create_dir_all(&base)?;
        let lock = relift_cache::lock_file(&base.join("lock"))?;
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
        let lock = relift_cache::lock_file(&rt_dir.join("lock"))?;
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
            entries.push(shared_lifted(&cc, flags, &store, dir, files)?);
        }
        n += build_shared(
            &entries,
            &out.join("lifted"),
            (ninja.as_deref(), jobs),
            (ui, row),
        )?;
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
        asm: extras.assembler(),
        compiles,
        output: exe,
        link_flags: link
            .into_iter()
            .chain(extra_libs.iter().map(|l| l.display().to_string()))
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

/// One entry of the shared lifted store, ready to build: its compiles, the
/// object they link into and the lock that keeps another build out of it
/// until it is built.
struct SharedEntry {
    cc: Vec<String>,
    compiles: Vec<Compile>,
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
    let lock = relift_cache::lock_file(&entry.join("lock"))?;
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
    Ok(SharedEntry {
        cc: cc.to_vec(),
        compiles,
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

/// How often a plain log shows the lifted compile's counts at least.
const PROGRESS_EVERY: std::time::Duration = std::time::Duration::from_secs(5);

/// Builds the shared entries in one Ninja graph in `dir`: every entry's
/// objects and its link side by side, so the build's jobs stay busy across
/// entries until the last object is done (a program with hundreds of
/// libraries has hundreds of entries; built one Ninja run per entry, the
/// last large ones ran with only as many jobs as they had files). Large
/// compiles go in the memory pools of [`crate::build::memory_pools`] across
/// the whole graph. The row shows objects compiled of those to compile and
/// modules linked of all, at least every [`PROGRESS_EVERY`] in a plain log.
/// Returns the number of steps run.
fn build_shared<W: std::io::Write>(
    entries: &[SharedEntry],
    dir: &Path,
    (ninja, jobs): (Option<&Path>, u32),
    (ui, row): (&mut relift_progress::Reporter<W>, usize),
) -> Result<usize, BoxError> {
    let jobs = relift_build::job_count(jobs).max(1);
    // An entry is named by the hash of its sources, compiler and flags, so
    // one whose module object exists is built: it stays out of the graph,
    // whose Ninja log (in this project's folder) never saw its objects and
    // would compile them again.
    let entries: Vec<&SharedEntry> = entries.iter().filter(|e| !e.output.exists()).collect();
    let Some(first) = entries.first() else {
        return Ok(0);
    };
    let mut compiles: Vec<Compile> = entries.iter().flat_map(|e| e.compiles.clone()).collect();
    let pools = crate::build::memory_pools(&mut compiles, jobs);
    let graph = relift_build::Graph {
        cc: first.cc.clone(),
        compiles,
        links: entries
            .iter()
            .map(|e| relift_build::Link {
                output: e.output.clone(),
                inputs: e.compiles.iter().map(|c| c.obj.clone()).collect(),
                flags: ["-r", "-nostdlib"].map(String::from).into(),
            })
            .collect(),
        pools,
    };
    // What this run will do, from a dry run: the objects to compile and the
    // modules to link, so the log can say how far along both are.
    let todo = relift_build::graph_steps(&graph, dir, ninja)?;
    let objects = todo.iter().filter(|w| w.starts_with("cc ")).count() as u64;
    let to_link = todo.iter().filter(|w| w.starts_with("link ")).count() as u64;
    let modules = entries.len() as u64;
    let linked_before = modules.saturating_sub(to_link);
    let progress = |objs: u64, linked: u64| relift_progress::Metrics {
        done: objs,
        total: Some(objects),
        unit: "objects",
        note: Some(format!("modules {}/{modules}", linked_before + linked)),
        elapsed: true,
        ..relift_progress::Metrics::default()
    };
    ui.every(row, PROGRESS_EVERY);
    ui.update(row, progress(0, 0));
    let (mut steps, mut objs, mut linked) = (0, 0u64, 0u64);
    relift_build::build_graph(&graph, dir, ninja, jobs, &mut |ev| match ev {
        relift_build::Event::Tick => ui.tick(),
        relift_build::Event::Step { done, what, .. } => {
            steps = done;
            if what.starts_with("link ") {
                linked += 1;
            } else {
                objs += 1;
            }
            ui.update(row, progress(objs, linked));
        }
    })?;
    ui.note(&Line::new().text(format!(
        "lifted modules: {objs} objects compiled, {linked} of {modules} modules linked"
    )));
    Ok(steps)
}

#[cfg(test)]
mod tests {
    use super::*;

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

    /// A fake C compiler: logs `start <source> <time>` and `end <source>
    /// <time>` to `log`, sleeps a second for a source named `slow*` and a
    /// tenth of one for the rest, then writes the object (and its depfile);
    /// a link (`@rsp`) writes its output at once.
    #[cfg(unix)]
    fn fake_cc(dir: &Path, log: &Path) -> String {
        use std::os::unix::fs::PermissionsExt as _;
        let cc = dir.join("fakecc");
        let script = format!(
            r#"#!/bin/sh
out=; src=; dep=
while [ $# -gt 0 ]; do
  case "$1" in
    -o) out=$2; shift;;
    -MF) dep=$2; shift;;
    -c) src=$2; shift;;
  esac
  shift
done
if [ -z "$src" ]; then : > "$out"; exit 0; fi
echo "start $(basename "$src") $(date +%s.%N)" >> {log}
case "$(basename "$src")" in slow*) sleep 1;; *) sleep 0.1;; esac
echo "end $(basename "$src") $(date +%s.%N)" >> {log}
[ -n "$dep" ] && echo "$out: $src" > "$dep"
echo obj > "$out"
"#,
            log = log.display()
        );
        std::fs::write(&cc, script).unwrap();
        std::fs::set_permissions(&cc, std::fs::Permissions::from_mode(0o755)).unwrap();
        cc.display().to_string()
    }

    /// The start and end time of each source in a fake compiler's log.
    #[cfg(unix)]
    fn spans(log: &Path) -> std::collections::BTreeMap<String, (f64, f64)> {
        let mut out = std::collections::BTreeMap::new();
        for l in std::fs::read_to_string(log).unwrap().lines() {
            let mut w = l.split(' ');
            let (Some(what), Some(name), Some(t)) = (w.next(), w.next(), w.next()) else {
                continue;
            };
            let t: f64 = t.parse().unwrap();
            let e = out.entry(name.to_string()).or_insert((0.0, 0.0));
            if what == "start" { e.0 = t } else { e.1 = t }
        }
        out
    }

    /// Two entries: `a` has one slow file and two quick ones, `b` two quick
    /// ones, built with 2 jobs. Built one entry at a time, `a` would take
    /// both jobs and `b` would wait for its slow file; in one graph `b`'s
    /// objects compile while `a`'s slow one does.
    #[cfg(unix)]
    fn two_entries(ninja: Option<&Path>, name: &str) {
        let base =
            std::env::temp_dir().join(format!("relift-layers-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir_all(&base).unwrap();
        let log = base.join("log");
        let cc = vec![fake_cc(&base, &log)];
        let store = base.join("store");
        let mut entries = Vec::new();
        for (unit, files) in [
            ("a", &["slow_a.c", "a1.c", "a2.c"][..]),
            ("b", &["b1.c", "b2.c"][..]),
        ] {
            let dir = base.join("c").join(unit);
            std::fs::create_dir_all(&dir).unwrap();
            std::fs::write(dir.join(relift_emit::PRELUDE_NAME), "").unwrap();
            let paths: Vec<PathBuf> = files.iter().map(|f| dir.join(f)).collect();
            for p in &paths {
                std::fs::write(p, format!("int {unit};")).unwrap();
            }
            entries.push(shared_lifted(&cc, &[], &store, &dir, paths.iter().collect()).unwrap());
        }
        let mut ui = relift_progress::Reporter::new(
            Vec::new(),
            Box::new(relift_progress::SystemClock::new()),
            relift_progress::Mode::Plain,
            false,
            80,
            relift_progress::Verbosity::Normal,
        );
        let row = ui.row("");
        ui.begin(row, "compile");
        build_shared(&entries, &base.join("graph"), (ninja, 2), (&mut ui, row)).unwrap();
        let out = String::from_utf8_lossy(ui.sink()).into_owned();
        assert!(
            out.lines()
                .any(|l| l.contains("/5 objects") && l.contains("modules ") && l.contains("/2")),
            "{out}"
        );
        assert!(
            out.contains("5 objects compiled, 2 of 2 modules linked"),
            "{out}"
        );
        let s = spans(&log);
        assert_eq!(s.len(), 5, "{s:?}");
        let slow = s["slow_a.c"];
        for b in ["b1.c", "b2.c"] {
            let (start, end) = s[b];
            assert!(
                start < slow.1 && end > slow.0,
                "{b} ran while slow_a.c did: {s:?}"
            );
        }
        for e in &entries {
            assert!(e.output.exists(), "{}", e.output.display());
        }
        drop(entries);
        let _ = std::fs::remove_dir_all(&base);
    }

    #[cfg(unix)]
    #[test]
    fn two_entries_compile_side_by_side_in_one_ninja_graph() {
        let Some(ninja) = relift_build::find_tool("ninja") else {
            relift_build::skip_test("no ninja on PATH");
            return;
        };
        two_entries(Some(&ninja), "ninja");
    }

    #[cfg(unix)]
    #[test]
    fn two_entries_compile_side_by_side_without_ninja() {
        two_entries(None, "direct");
    }
}
