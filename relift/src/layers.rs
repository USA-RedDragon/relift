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

mod size_model;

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
    pub(crate) command: Option<CommandTarget>,
    pub(crate) dirs: &'static [&'static str],
    pub(crate) source_manifest: &'static str,
    pub(crate) files: &'static [&'static str],
    /// The runtime directories copied into the cache before the build
    /// ([`crate::build::mirror_runtime`]), so the compile commands name
    /// files inside the cache and the runtime object is kept whatever path
    /// the runtime has (its key leaves the include paths out); empty
    /// compiles the runtime where it is.
    pub(crate) mirror: &'static [&'static str],
    pub(crate) lifted_inc: &'static [&'static str],
    pub(crate) extra_inc: Option<PathBuf>,
    pub(crate) rt_inc: &'static [&'static str],
    pub(crate) lifted_opt: &'static str,
    /// The optimization of lifted code in a release build, when it is not
    /// [`crate::build::RELEASE_LIFTED_OPT`].
    pub(crate) release_lifted_opt: Option<&'static str>,
    /// Compiler flags specific to this guest's lifted code.
    pub(crate) lifted_extra_flags: &'static [&'static str],
    /// Whether release lifted code omits line tables even when the host setting is on.
    pub(crate) omit_release_line_tables: bool,
    pub(crate) cache: &'static str,
    /// Whether the layers include the A64 header, which needs 16-byte
    /// compare-and-swap on an x86-64 host.
    pub(crate) cx16: bool,
    /// Whether the lifted files of one directory (but `unit.c`, which holds
    /// the program's identity) compile once into an object kept by content
    /// in the shared cache, so a program that lifts the same libraries
    /// again compiles none of them.
    pub(crate) share_lifted: bool,
    /// Place cold copies beyond the small-model runtime on x86-64 ELF.
    pub(crate) far_cold: bool,
    /// Whether oversized builds use the large code model for all lifted files.
    pub(crate) far_large: bool,
    /// Whether a release build uses [`crate::build::release_compiler`]
    /// (or the host's C compiler, as a dev build does).
    pub(crate) release_compiler: bool,
    /// Whether a cross build's backends include the Vulkan loader's
    /// libraries.
    pub(crate) cross_vk: bool,
    /// Whether the guest uses the game window and audio backends.
    pub(crate) game_backends: bool,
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
    pub(crate) windows_system_libs: &'static [&'static str],
    /// Compiles the guest adds to the runtime object.
    pub(crate) runtime_extra: Option<RuntimeExtra>,
    /// Runtime files, as paths below the runtime root, that the layers do
    /// not compile: another architecture's implementation of a file the
    /// layer picks one of.
    pub(crate) skip: &'static [&'static str],
}

pub(crate) use relift_stage::{Libraries, RuntimeCtx, RuntimeExtra};

/// The command's fetcher of the pinned archives a guest's runtime builds
/// from.
struct Fetcher;

impl relift_stage::Fetch for Fetcher {
    fn download(&self, url: &str, to: &Path) -> Result<(), String> {
        crate::appimage_runtime::download(url, to)
    }

    fn unpack_tar(&self, file: &Path, into: &Path, strip: u32) -> std::io::Result<()> {
        crate::archive::unpack_tar(file, into, strip)
    }

    fn unique(&self) -> String {
        crate::appimage_runtime::unique()
    }
}

fn no_defines(_: bool) -> Vec<String> {
    Vec::new()
}

fn guest_opt(_: &Path, _: &Path) -> Option<&'static str> {
    None
}

/// Standalone command without a mobile application's packaging or backends.
pub(crate) struct CommandTarget {
    pub(crate) compiler: crate::build::Compiler,
    pub(crate) os: &'static str,
    pub(crate) libs: Vec<String>,
    pub(crate) program: String,
}

impl CommandTarget {
    /// The standalone command target `name`: an Android ABI through the
    /// NDK, or Windows or macOS through zig.
    ///
    /// # Errors
    ///
    /// The target is unknown or its tools are missing.
    pub(crate) fn find(settings: &Settings, name: &str) -> Result<Self, BoxError> {
        let stem = crate::progname::stem();
        let (compiler, os, libs, program) = if let Some(t) = crate::android::target(name) {
            let ndk = crate::android::Ndk::find_command(settings, t)?;
            let mut compiler = ndk.compiler(settings, t)?;
            compiler.args.push(
                if t.abi == "x86_64" {
                    "-march=x86-64"
                } else {
                    "-mcpu=generic"
                }
                .into(),
            );
            (
                compiler,
                "android",
                vec!["-lm", "-ldl", "-Wl,-z,max-page-size=16384"],
                stem,
            )
        } else {
            let (triple, os, libs, program) = match name {
                "windows-x64" | "windows-arm64" => (
                    if name == "windows-x64" {
                        "x86_64-windows-gnu"
                    } else {
                        "aarch64-windows-gnu"
                    },
                    "windows",
                    vec!["-lpthread", "-lws2_32", "-luserenv"],
                    format!("{stem}.exe"),
                ),
                "macos-arm64" => ("aarch64-macos", "macos", vec!["-lm"], stem),
                _ => return Err(format!("unsupported WebAssembly command target {name}").into()),
            };
            let zig = crate::build::tool(&settings.toolchain.zig, "zig")
                .ok_or("cross commands require zig")?;
            (
                crate::build::Compiler::plain(vec![
                    relift_build::compiler_path(&zig)?,
                    "cc".into(),
                    "-target".into(),
                    triple.into(),
                    if name == "windows-x64" {
                        "-mcpu=x86_64"
                    } else {
                        "-mcpu=generic"
                    }
                    .into(),
                ]),
                os,
                libs,
                program,
            )
        };
        Ok(Self {
            compiler,
            os,
            libs: libs.into_iter().map(String::from).collect(),
            program,
        })
    }
}

impl Layers {
    /// The layers of a guest that names nothing but its directories.
    pub(crate) const BASE: Layers = Layers {
        command: None,
        dirs: &[],
        source_manifest: "",
        files: &[],
        mirror: &[],
        lifted_inc: &[],
        rt_inc: &[],
        extra_inc: None,
        lifted_opt: "-O1",
        release_lifted_opt: None,
        lifted_extra_flags: &[],
        omit_release_line_tables: false,
        cache: "",
        cx16: false,
        share_lifted: false,
        far_cold: false,
        far_large: false,
        release_compiler: true,
        cross_vk: false,
        game_backends: true,
        cxx: false,
        lifted_defines: no_defines,
        rt_defines: no_defines,
        file_opt: guest_opt,
        libraries: None,
        windows_system_libs: &[],
        runtime_extra: None,
        skip: &[],
    };

    fn lifted_opt(&self, release: bool) -> &'static str {
        match self.release_lifted_opt {
            Some(o) if release => o,
            _ => crate::build::lifted_opt(release, self.lifted_opt),
        }
    }

    pub(crate) fn lifted_flags(
        &self,
        base: &[String],
        release: bool,
        cross: bool,
        line_tables: bool,
    ) -> Vec<String> {
        relift_stage::lifted_flags(
            base,
            self.lifted_opt(release),
            (self.lifted_extra_flags, self.omit_release_line_tables),
            release,
            cross,
            line_tables,
        )
    }
}

/// The runtime sources of `layers` below the runtime root `rt`: the C and
pub(crate) fn runtime_sources(rt: &Path, layers: &Layers) -> Result<Vec<PathBuf>, BoxError> {
    let mut out = Vec::new();
    for layer in layers.dirs {
        out.extend(c_files(&rt.join(layer))?);
    }
    out.retain(|f| !layers.skip.iter().any(|s| f.ends_with(s)));
    out.extend(
        layers
            .source_manifest
            .lines()
            .chain(layers.files.iter().copied())
            .map(|f| rt.join(f)),
    );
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
) -> Result<bool, BoxError> {
    let arch = cross.map_or(std::env::consts::ARCH, |c| {
        c.triple().split('-').next().unwrap_or_default()
    });
    let os = match cross {
        Some(cross::Build::Android(_)) => "android",
        Some(cross::Build::Ios(_)) => "ios",
        None => std::env::consts::OS,
    };
    let far_large = if layers.far_large && arch == "x86_64" && layers.command.is_none() {
        let source_bytes = lifted.iter().try_fold(0u64, |total, path| {
            std::fs::metadata(path).map(|m| total.saturating_add(m.len()))
        })?;
        let estimated = size_model::estimate(source_bytes);
        let large = size_model::choose(source_bytes, arch, os, cross.is_none())?.is_some();
        let model = if large { "large" } else { "small" };
        ui.note(&Line::new().text(format!(
            "x86-64 code model: {model} (estimated lifted text and read-only data: {estimated} bytes; small-model budget: {} bytes)",
            size_model::NEAR_TEXT_BUDGET,
        )));
        large
    } else {
        false
    };
    let row = ui.row("");
    ui.begin(row, "tools");
    let rt_real = crate::build::runtime_dir(settings)?;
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
    let extra_inc = || {
        layers
            .extra_inc
            .iter()
            .map(|p| format!("-I{}", p.display()))
    };
    let command = layers.command.as_ref();
    use crate::build::Compiler;
    let selected = match cross {
        Some(c) => Some(Compiler::plain(c.cc()?)),
        None if command.is_some() => None,
        None if release && layers.release_compiler => {
            Some(Compiler::plain(crate::build::release_compiler(settings)?))
        }
        None => Some(Compiler::plain(crate::build::c_compiler(
            &settings.toolchain,
        )?)),
    };
    let Compiler {
        args: cc,
        env: cc_env,
    } = selected
        .as_ref()
        .or_else(|| command.map(|c| &c.compiler))
        .ok_or("missing compiler")?;
    let cc = cc.clone();
    let zig = cc.get(1).is_some_and(|arg| arg == "cc");
    let cx16 = layers.cx16 && cross.is_none() && cfg!(target_arch = "x86_64");
    let pie = cfg!(all(target_os = "linux", target_arch = "x86_64"))
        && cross.is_none()
        && command.is_none()
        && prog.contains(&cdir.join("native.c"));
    let pic = (pie || cross.is_some_and(crate::cross::Build::pic)).then(|| "-fPIC".to_string());
    let cpu_flags: Vec<String> = match cross {
        None if command.is_some() => Vec::new(),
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
    let opt = layers.lifted_opt(release);
    let lifted_flags: Vec<String> = layers
        .lifted_flags(&base, release, cross.is_some(), settings.emit.line_tables)
        .into_iter()
        .chain(layers.lifted_inc.iter().map(|p| inc(p)))
        .chain(extra_inc())
        .chain(static_rt.clone())
        .chain((layers.lifted_defines)(release))
        .collect();
    let mut extras = match cross {
        Some(c) => c.extras(&rt, layers.cross_vk)?,
        None if !layers.game_backends => crate::runtime_link::Extras::default(),
        None => crate::runtime_link::extras(&rt, &croot)?,
    };
    extras.vk.clear();
    if command.is_none() {
        extras.with_screenfx(&croot, cross)?;
    }
    if layers.game_backends {
        ui.note(&Line::new().text(extras.note()));
    }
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
        .chain(extra_inc())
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
    // ld64.lld cannot partial-link Mach-O objects (-r).
    let shared = cc_env.is_empty()
        && command.map_or(
            match cross {
                Some(cross::Build::Ios(i)) => i.xcode.link.is_empty(),
                Some(cross::Build::Android(_)) => true,
                None => !cfg!(windows),
            },
            |c| c.os == "android",
        );
    let far = layers.far_cold && crate::build::COLD_FAR && cross.is_none() && command.is_none();
    let is_cold = |path: &Path| {
        path.strip_prefix(cdir)
            .is_ok_and(|r| r.components().any(|c| c.as_os_str() == "cold"))
    };
    let far = far && lifted.iter().any(|s| is_cold(s));
    let (kept, lifted): (Vec<&PathBuf>, Vec<&PathBuf>) = lifted.iter().partition(|f| {
        !far_large && layers.share_lifted && shared && f.file_name().is_some_and(|n| n != "unit.c")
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
        .chain(
            relift_build::FAR_CFLAGS
                .split_whitespace()
                .filter(|_| far)
                .map(String::from),
        )
        .collect();
    let large_flags: Vec<String> = if far_large {
        size_model::flags(&lifted_flags, relift_build::FAR_CFLAGS)
    } else {
        Vec::new()
    };
    let mut compiles: Vec<Compile> = lifted
        .iter()
        .map(|s| Compile {
            src: (*s).clone(),
            obj: obj(s, "lifted"),
            flags: {
                let flags = if far_large {
                    &large_flags
                } else if is_cold(s) {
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
            flags: rt_flags.clone(),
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
            os: command.map_or(std::env::consts::OS, |c| c.os),
            rt: &rt,
            rt_dir: &rt_dir,
            zig,
            pic,
            static_rt,
            cache_root: &cache_root(settings)?,
            fetch: &Fetcher,
        })?);
    }
    if cross.is_none() {
        crate::cpu::apply_runtime_cpu(&mut rt_plan_compiles, &cpu_flags, true);
    }
    let archived = zig.then(|| rt_plan_compiles.iter().map(|c| c.obj.clone()).collect());
    let options = relift_build::BuildOptions {
        env: cc_env,
        archived: archived.as_ref(),
    };
    let libraries = match layers.libraries {
        Some(build) => build(&relift_stage::LibraryCtx {
            rt: &rt_real,
            triple: cross.map(cross::Build::triple),
            release,
            cache_root: &cache_root(settings)?,
            host_target: env!("RELIFT_TARGET"),
        })?,
        None => Vec::new(),
    };
    ui.begin(row, "compile");
    let link_cpu = crate::cpu::zig_link_flags(&cc, &cpu_flags);
    let mut link = link_cpu.clone();
    if pie {
        link.push("-pie".into());
    }
    let mut link_inputs = extra_libs.to_vec();
    link_inputs.extend(libraries.iter().cloned());
    if far || far_large {
        let script = out.join("cold.ld");
        relift_cache::write_if_changed(&script, relift_build::COLD_SCRIPT.as_bytes())?;
        link.extend(["-T".into(), script.display().to_string()]);
        link_inputs.push(script);
    }
    let mut n = 0;
    // The shared entries this build links, held (their locks) until the
    // program is linked: another build's prune takes an entry no build
    // holds, and the link reads every entry's module object.
    let mut held: Vec<SharedEntry> = Vec::new();
    let exe = out.join(match cross {
        None if let Some(c) = command => c.program.clone(),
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
            link_flags: ["-r", "-nostdlib"]
                .map(String::from)
                .into_iter()
                .chain(link_cpu)
                .collect(),
            link_inputs: vec![],
            pools,
            root: root.clone(),
        };
        n += crate::build::build_plans(
            ui,
            row,
            &[(plan, rt_dir.clone())],
            (ninja.as_deref(), options),
            jobs,
            "",
        )?;
        drop(lock);
        link.push(rt_o.display().to_string());
        link_inputs.push(rt_o);
        let mut groups: std::collections::BTreeMap<&Path, Vec<&PathBuf>> =
            std::collections::BTreeMap::new();
        for f in &kept {
            if let Some(dir) = f.parent() {
                groups.entry(dir).or_default().push(f);
            }
        }
        let store = croot.join(format!("{}-lifted", layers.cache));
        let mut entries = Vec::new();
        let stamp = now_secs();
        for (dir, files) in groups {
            let flags = if is_cold(dir) {
                &cold_flags
            } else {
                &lifted_flags
            };
            entries.push(shared_lifted(&cc, flags, &store, dir, files, stamp)?);
        }
        n += build_shared(
            &entries,
            &out.join("lifted"),
            (ninja.as_deref(), jobs),
            (ui, row),
        )?;
        prune_store(&store, STORE_KEEP);
        for e in &entries {
            link_inputs.push(e.output.clone());
            link.push(e.output.display().to_string());
        }
        held = entries;
    } else {
        compiles.extend(rt_plan_compiles);
    }
    let pools = crate::build::memory_pools(&mut compiles, jobs);
    let libs: Vec<String> = if let Some(c) = command {
        c.libs.clone()
    } else if let Some(c) = cross {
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
    let windows_system_libs =
        if command.map_or(cross.is_none() && cfg!(windows), |c| c.os == "windows") {
            layers.windows_system_libs
        } else {
            &[]
        };
    let plan = Plan {
        cc: cc.clone(),
        asm: extras.assembler(),
        compiles,
        output: exe.clone(),
        link_inputs,
        link_flags: link
            .into_iter()
            .chain(extra_libs.iter().map(|l| l.display().to_string()))
            .chain(resources)
            .chain(libraries.iter().map(|l| l.display().to_string()))
            .chain(libs)
            .chain(windows_system_libs.iter().map(|l| (*l).to_string()))
            .chain(cxx_libs.iter().map(|l| (*l).to_string()))
            .chain(extras.libs())
            .chain(crate::build::program_build_id(
                cross.is_none() && command.is_none(),
            ))
            .collect(),
        pools,
        root,
    };
    n += crate::build::build_plans(
        ui,
        row,
        &[(plan, out.to_path_buf())],
        (ninja.as_deref(), options),
        jobs,
        "",
    )?;
    drop(held);
    let screenfx_llvm = crate::runtime_notices::screenfx_llvm(
        extras.screenfx.is_some(),
        cross.map_or(env!("RELIFT_TARGET"), cross::Build::triple),
        zig,
    );
    let component_lib = rt_real.join("lib");
    let device_archive = libraries.iter().chain(extra_libs).find(|lib| {
        [false, true].into_iter().any(|msvc| {
            lib.file_name()
                .is_some_and(|name| name == relift_stage::device_library_name(msvc))
        })
    });
    if let Some(archive) = device_archive
        .filter(|lib| lib.parent().and_then(Path::parent) == Some(component_lib.as_path()))
    {
        crate::runtime_notices::beside_linked_devices(&exe, screenfx_llvm, &component_lib, || {
            Ok(relift_stage::sha256_hex(&std::fs::read(archive)?))
        })?;
    } else if device_archive.is_some()
        || cross.is_none() && command.is_none() && extras.window.is_some()
    {
        crate::runtime_notices::beside(&exe, screenfx_llvm)?;
    }
    ui.done(row, Line::new().text(noun(n as u64, "file")));
    Ok(screenfx_llvm)
}

/// One entry of the shared lifted store, ready to build: the compiles of
/// its objects not in the object store yet, every object it links, the
/// module object they link into and the lock that keeps another build out
/// of it until it is built.
struct SharedEntry {
    cc: Vec<String>,
    link_cpu: Vec<String>,
    compiles: Vec<Compile>,
    objects: Vec<PathBuf>,
    output: PathBuf,
    _lock: std::fs::File,
}

/// The name of the object store beside a shared lifted store: one object
/// per distinct compile, named by the hash of what reaches the compiler.
const OBJECTS_DIR: &str = "objects";

/// The file of a store entry that lists the objects it links.
const OBJECTS_FILE: &str = "objects";

/// The entry of the C files `files` of one lifted unit directory `dir` in
/// the store `store`, keyed by what reaches the compiler: the content of
/// the files and the prelude, the compiler, the flags but their include
/// directories, and the runtime headers the files include there
/// ([`header_closure`]), by name and content. So the key holds wherever the
/// runtime sits (a worktree or checkout of its own, which before made every
/// entry new) and moves when a header the lifted code reads changes. The
/// sources are copied into the entry so the compile commands do not name
/// the project. Each file's object is kept once in the object store
/// ([`OBJECTS_DIR`] beside `store`) under the same kind of key for that file
/// alone: an entry whose module changed compiles only its files that
/// changed, and links the rest from the store. [`build_shared`] builds it.
fn shared_lifted(
    cc: &[String],
    flags: &[String],
    store: &Path,
    dir: &Path,
    files: Vec<&PathBuf>,
    stamp: u64,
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
    let roots: Vec<PathBuf> = flags
        .iter()
        .filter_map(|f| f.strip_prefix("-I"))
        .map(PathBuf::from)
        .collect();
    let keyed_flags: Vec<&String> = flags.iter().filter(|f| !f.starts_with("-I")).collect();
    let mut common = format!(
        "{}\n{keyed_flags:?}\n",
        compiler_identity(cc, &store.with_extension("compilers"))
    )
    .into_bytes();
    common.extend_from_slice(&relift_switch_formats::sha256(&prelude));
    let sources: Vec<&[u8]> = texts
        .iter()
        .map(|(_, t)| t.as_slice())
        .chain([prelude.as_slice()])
        .collect();
    for (name, sum) in header_closure(&sources, &roots) {
        common.extend_from_slice(name.as_bytes());
        common.extend_from_slice(&sum);
    }
    let hex = |h: &[u8]| -> String { h.iter().map(|b| format!("{b:02x}")).collect() };
    let mut hashed = common.clone();
    for (n, t) in &texts {
        hashed.extend_from_slice(n.as_bytes());
        hashed.extend_from_slice(&relift_switch_formats::sha256(t));
    }
    let key = hex(&relift_switch_formats::sha256(&hashed)[..12]);
    let entry = store.join(key);
    // A prune runs between entries made, never while one is made: from the
    // entry's folder to its list of objects (an object found in the store
    // is not listed until then) the store lock is held shared.
    let making = store_lock(store)?;
    making.lock_shared()?;
    std::fs::create_dir_all(&entry)?;
    let lock = relift_cache::lock_file(&entry.join("lock"))?;
    lock.lock()?;
    std::fs::create_dir_all(entry.join("src"))?;
    relift_cache::write_if_changed(&entry.join("src").join(relift_emit::PRELUDE_NAME), &prelude)?;
    let objects_dir = objects_dir(store);
    let mut compiles = Vec::new();
    let mut objects = Vec::new();
    for (n, t) in &texts {
        let src = entry.join("src").join(n);
        relift_cache::write_if_changed(&src, t)?;
        let mut one = common.clone();
        one.extend_from_slice(&relift_switch_formats::sha256(t));
        let k = hex(&relift_switch_formats::sha256(&one)[..16]);
        let obj = objects_dir.join(&k[..2]).join(format!("{k}.o"));
        if !obj.exists() {
            compiles.push(Compile {
                src,
                obj: obj.clone(),
                flags: flags.to_vec(),
                pool: None,
                stage: 0,
            });
        }
        objects.push(obj);
    }
    let list: String = objects
        .iter()
        .map(|o| format!("{}\n", o.display()))
        .collect();
    relift_cache::write_if_changed(&entry.join(OBJECTS_FILE), list.as_bytes())?;
    relift_cache::write_if_changed(&entry.join(USED_FILE), stamp.to_string().as_bytes())?;
    drop(making);
    let output = entry.join("module.o");
    Ok(SharedEntry {
        cc: cc.to_vec(),
        link_cpu: crate::cpu::zig_link_flags(cc, flags),
        compiles,
        objects,
        output,
        _lock: lock,
    })
}

/// What names the compiler `cc` in a store key: the SHA-256 of the files
/// that compile, not where they are. For clang that is the program `-###`
/// names for the compile (`-cc1`; a wrapper script's target), the clang and
/// LLVM libraries it loads (`libclang-cpp`, `libLLVM`, found beside it in
/// `../lib` or in the system's library folders) and the headers of its
/// resource folder (`-print-resource-dir`); another compiler is its program
/// file. Two builds of one version differ; the same files unpacked in
/// another folder (a remote host's toolchain folder, renamed per version)
/// keep every key. The hash is kept in `memo` by each file's path, size and
/// modification time, so a toolchain is read once. When nothing can be
/// found, the command itself stands in.
fn compiler_identity(cc: &[String], memo: &Path) -> String {
    static SEEN: std::sync::Mutex<Vec<(Vec<String>, String)>> = std::sync::Mutex::new(Vec::new());
    let mut seen = SEEN
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if let Some((_, id)) = seen.iter().find(|(c, _)| c == cc) {
        return id.clone();
    }
    let id = compiler_files(cc).map_or_else(|| format!("{cc:?}"), |f| hash_memoized(&f, memo));
    seen.push((cc.to_vec(), id.clone()));
    id
}

/// The files of [`compiler_identity`], or `None` when the compiler cannot
/// be asked.
fn compiler_files(cc: &[String]) -> Option<Vec<PathBuf>> {
    let (prog, rest) = cc.split_first()?;
    let ask = |args: &[&str]| {
        relift_proc::command(prog)
            .args(rest)
            .args(args)
            .stdin(std::process::Stdio::null())
            .output()
            .ok()
    };
    let o = ask(&["-###", "-x", "c", "-c", "/dev/null", "-o", "/dev/null"])?;
    let text = String::from_utf8_lossy(&o.stderr).into_owned();
    let real = text
        .lines()
        .find(|l| l.contains("\"-cc1\""))
        .and_then(|l| {
            l.trim()
                .strip_prefix('"')?
                .split('"')
                .next()
                .map(PathBuf::from)
        })
        .filter(|p| p.is_file());
    let Some(real) = real else {
        let p = crate::build::tool(Path::new(prog), prog).unwrap_or_else(|| PathBuf::from(prog));
        return std::fs::canonicalize(p).ok().map(|p| vec![p]);
    };
    let real = std::fs::canonicalize(&real).unwrap_or(real);
    let mut files = vec![real.clone()];
    let bytes = std::fs::read(&real).ok()?;
    let lib_dirs: Vec<PathBuf> = real
        .parent()
        .and_then(Path::parent)
        .map(|t| t.join("lib"))
        .into_iter()
        .chain(["/usr/lib", "/usr/lib64", "/usr/local/lib"].map(PathBuf::from))
        .collect();
    for stem in ["libclang-cpp.so.", "libLLVM.so.", "libLLVM-"] {
        for name in needed_names(&bytes, stem) {
            if let Some(f) = lib_dirs.iter().map(|d| d.join(&name)).find(|f| f.is_file()) {
                files.push(std::fs::canonicalize(&f).unwrap_or(f));
            }
        }
    }
    if let Some(o) = ask(&["-print-resource-dir"]) {
        let dir = PathBuf::from(String::from_utf8_lossy(&o.stdout).trim());
        let mut headers = Vec::new();
        collect_files(&dir.join("include"), &mut headers);
        headers.sort();
        files.extend(headers);
    }
    Some(files)
}

/// The library names starting with `stem` inside `bytes` (a program's
/// dynamic string table names the libraries it needs).
fn needed_names(bytes: &[u8], stem: &str) -> Vec<String> {
    let mut out = Vec::new();
    let s = stem.as_bytes();
    let mut i = 0;
    while let Some(k) = bytes[i..].windows(s.len()).position(|w| w == s) {
        let start = i + k;
        let end = bytes[start..]
            .iter()
            .position(|b| !b.is_ascii_graphic())
            .map_or(bytes.len(), |e| start + e);
        let name = &bytes[start..end];
        if name.len() > s.len() && name.len() < 64 {
            let n = String::from_utf8_lossy(name).into_owned();
            if !out.contains(&n) {
                out.push(n);
            }
        }
        i = start + s.len();
    }
    out
}

fn collect_files(dir: &Path, out: &mut Vec<PathBuf>) {
    let Ok(rd) = std::fs::read_dir(dir) else {
        return;
    };
    for e in rd.flatten() {
        let p = e.path();
        if p.is_dir() {
            collect_files(&p, out);
        } else {
            out.push(p);
        }
    }
}

/// The SHA-256 of the contents of `files`, in order, read from the memo
/// file `memo` when every file's path, size and modification time are as
/// they were when it was written.
fn hash_memoized(files: &[PathBuf], memo: &Path) -> String {
    let hex = |h: &[u8]| -> String { h.iter().map(|b| format!("{b:02x}")).collect() };
    let mut stat = String::new();
    for f in files {
        let m = std::fs::metadata(f).ok();
        let time = m
            .as_ref()
            .and_then(|m| m.modified().ok())
            .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
            .map_or(0, |d| d.as_nanos());
        stat.push_str(&format!(
            "{}\t{}\t{time}\n",
            f.display(),
            m.map_or(0, |m| m.len())
        ));
    }
    let key = hex(&relift_switch_formats::sha256(stat.as_bytes()));
    let old = std::fs::read_to_string(memo).unwrap_or_default();
    if let Some(h) = old.lines().find_map(|l| l.strip_prefix(&format!("{key} "))) {
        return h.to_string();
    }
    use sha2::Digest as _;
    let mut h = sha2::Sha256::new();
    for f in files {
        let name = f
            .file_name()
            .map(|n| n.to_string_lossy().into_owned())
            .unwrap_or_default();
        h.update(name.as_bytes());
        if let Ok(mut file) = std::fs::File::open(f) {
            use std::io::Read as _;
            let mut buf = vec![0u8; 1 << 20];
            while let Ok(n) = file.read(&mut buf) {
                if n == 0 {
                    break;
                }
                h.update(&buf[..n]);
            }
        }
    }
    let sum = hex(&h.finalize());
    if let Some(d) = memo.parent() {
        let _ = std::fs::create_dir_all(d);
    }
    let _ = relift_cache::write_if_changed(memo, format!("{old}{key} {sum}\n").as_bytes());
    sum
}

/// The lock of the shared lifted store `store`, beside it: held shared while
/// a build makes an entry ([`shared_lifted`]), exclusive while a build
/// prunes ([`prune_store`]).
fn store_lock(store: &Path) -> std::io::Result<std::fs::File> {
    let name = store
        .file_name()
        .map(|n| n.to_string_lossy().into_owned())
        .unwrap_or_default();
    if let Some(d) = store.parent() {
        std::fs::create_dir_all(d)?;
    }
    relift_cache::lock_file(&store.with_file_name(format!("{name}.lock")))
}

/// The object store beside the shared lifted store `store`.
fn objects_dir(store: &Path) -> PathBuf {
    let name = store
        .file_name()
        .map(|n| n.to_string_lossy().into_owned())
        .unwrap_or_default();
    store.with_file_name(format!("{name}-{OBJECTS_DIR}"))
}

/// The names `#include` lines of the C text `text` name, with whether each
/// is quoted (`"x.h"`) rather than angled (`<x.h>`).
pub(crate) fn includes(text: &[u8]) -> Vec<(String, bool)> {
    let mut out = Vec::new();
    for line in text.split(|&b| b == b'\n') {
        let Ok(line) = std::str::from_utf8(line) else {
            continue;
        };
        let Some(rest) = line.trim_start().strip_prefix('#') else {
            continue;
        };
        let Some(rest) = rest.trim_start().strip_prefix("include") else {
            continue;
        };
        let rest = rest.trim_start();
        let (close, quoted) = match rest.chars().next() {
            Some('"') => ('"', true),
            Some('<') => ('>', false),
            _ => continue,
        };
        if let Some(name) = rest[1..].split(close).next() {
            out.push((name.to_string(), quoted));
        }
    }
    out
}

/// The runtime headers the C texts `sources` include, directly or through
/// other headers, found below the include directories `roots`: each by the
/// index of its directory and its name there, with the SHA-256 of its
/// content, sorted. A quoted name is looked up beside the header that names
/// it first. Names found in no root (the C library's) are left out: the
/// compiler stands for them. Every `#include` counts, whatever conditional
/// it sits in, so the set may be larger than what one compile reads, never
/// smaller.
/// An `#include` still to read: its name, whether it is quoted, and where it came from (the root index
/// and the file).
type Pending = (String, bool, Option<(usize, PathBuf)>);

fn header_closure(sources: &[&[u8]], roots: &[PathBuf]) -> Vec<(String, [u8; 32])> {
    let mut found: std::collections::BTreeMap<String, [u8; 32]> = std::collections::BTreeMap::new();
    let mut seen: std::collections::HashSet<PathBuf> = std::collections::HashSet::new();
    let mut todo: Vec<Pending> = sources
        .iter()
        .flat_map(|t| includes(t))
        .map(|(n, q)| (n, q, None))
        .collect();
    while let Some((name, quoted, from)) = todo.pop() {
        let beside = from
            .filter(|_| quoted)
            .map(|(r, rel)| (r, rel.parent().map(|p| p.join(&name)).unwrap_or_default()));
        let hit = beside
            .into_iter()
            .chain(
                roots
                    .iter()
                    .enumerate()
                    .map(|(r, _)| (r, PathBuf::from(&name))),
            )
            .find(|(r, rel)| roots[*r].join(rel).is_file());
        let Some((r, rel)) = hit else {
            continue;
        };
        let path = roots[r].join(&rel);
        if !seen.insert(path.clone()) {
            continue;
        }
        let Ok(text) = std::fs::read(&path) else {
            continue;
        };
        found.insert(
            format!("{r}:{}", rel.display()),
            relift_switch_formats::sha256(&text),
        );
        for (n, q) in includes(&text) {
            todo.push((n, q, Some((r, rel.clone()))));
        }
    }
    found.into_iter().collect()
}

/// The file of a store entry that holds when a build last used it: the
/// build's start, in seconds since the Unix epoch, the same for every entry
/// one build uses.
const USED_FILE: &str = "used";

/// How many builds' entries of a shared lifted store [`prune_store`] keeps:
/// the libraries of the last few builds, whatever their number (Neverball
/// alone has 658; a count of entries, 48 before, dropped the entries, and
/// with them the objects, of the build before the last).
const STORE_KEEP: usize = 4;

fn now_secs() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.as_secs())
}

/// Removes the entries of the shared lifted store `store` that none of the
/// `keep` most recent builds used (each key is a content hash, so a store left alone
/// grows by every library change; one machine's held 277 entries, 43 GB).
/// It runs only when no build is making an entry (the store lock is free),
/// and never waits for that. An entry another build holds is never
/// removed: its lock is taken without waiting first, and an entry whose lock is held, this build's
/// own included, stays. An entry with no use time (older builds) counts as
/// the oldest. Errors are ignored: pruning never fails a build.
fn prune_store(store: &Path, keep: usize) {
    let Ok(pruning) = store_lock(store) else {
        return;
    };
    // Never waits: a build making an entry holds the store lock shared
    // while it waits for that entry's lock, which a pruning build may hold
    // until its link. A store some build is filling is pruned next time.
    if pruning.try_lock().is_err() {
        return;
    }
    prune_entries(store, keep);
    // Unlocking by hand: a child forked by another thread before its exec
    // keeps a copy of the open file, and closing ours would leave the lock held.
    let _ = pruning.unlock();
}

fn prune_entries(store: &Path, keep: usize) {
    let Ok(dir) = std::fs::read_dir(store) else {
        return;
    };
    let entries: Vec<(u64, PathBuf)> = dir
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
    let mut stamps: Vec<u64> = entries.iter().map(|e| e.0).collect();
    stamps.sort_unstable_by(|a, b| b.cmp(a));
    stamps.dedup();
    let oldest_kept = stamps.get(keep.saturating_sub(1)).copied().unwrap_or(0);
    let mut removed = false;
    for (used, path) in entries {
        if used >= oldest_kept && used > 0 && keep > 0 {
            continue;
        }
        let Ok(lock) = std::fs::File::open(path.join("lock")) else {
            continue;
        };
        if lock.try_lock().is_ok() {
            removed |= std::fs::remove_dir_all(&path).is_ok();
        }
    }
    if removed {
        prune_objects(store);
    }
}

/// Removes the objects of the object store beside `store` that no entry of
/// `store` lists. An entry lists its objects before they are built, so a
/// build that is under way keeps its own; a file that is not an object or
/// its depfile (a compiler's temporary, renamed over the object when the
/// compile ends) is another build's compile under way and stays.
fn prune_objects(store: &Path) {
    let Ok(dir) = std::fs::read_dir(store) else {
        return;
    };
    let mut listed = std::collections::HashSet::new();
    for e in dir.flatten() {
        let Ok(text) = std::fs::read_to_string(e.path().join(OBJECTS_FILE)) else {
            continue;
        };
        listed.extend(text.lines().map(PathBuf::from));
    }
    let Ok(shards) = std::fs::read_dir(objects_dir(store)) else {
        return;
    };
    for shard in shards.flatten() {
        let Ok(objs) = std::fs::read_dir(shard.path()) else {
            continue;
        };
        for o in objs.flatten() {
            let p = o.path();
            let obj = match p.extension().and_then(|x| x.to_str()) {
                Some("d") => p.with_extension(""),
                Some("o") => p.clone(),
                _ => continue,
            };
            if !listed.contains(&obj) {
                let _ = std::fs::remove_file(&p);
            }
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
    // An entry is named by the hash of what its compiles read, so one whose
    // module object exists is built: it stays out of the graph, whose Ninja
    // log (in this project's folder) never saw its objects and would build
    // them again. Likewise an object the store holds is only linked.
    let modules = entries.len() as u64;
    let entries: Vec<&SharedEntry> = entries.iter().filter(|e| !e.output.exists()).collect();
    let linked_before = modules - entries.len() as u64;
    let Some(first) = entries.first() else {
        ui.note(&Line::new().text(format!(
            "lifted modules: 0 objects compiled, all {modules} modules were built"
        )));
        return Ok(0);
    };
    let mut seen = std::collections::HashSet::new();
    let mut compiles: Vec<Compile> = entries
        .iter()
        .flat_map(|e| e.compiles.iter())
        .filter(|c| seen.insert(c.obj.clone()))
        .cloned()
        .collect();
    let reused = entries
        .iter()
        .flat_map(|e| e.objects.iter())
        .collect::<std::collections::HashSet<_>>()
        .len()
        .saturating_sub(compiles.len()) as u64;
    let pools = crate::build::memory_pools(&mut compiles, jobs);
    let graph = relift_build::Graph {
        cc: first.cc.clone(),
        compiles,
        links: entries
            .iter()
            .map(|e| relift_build::Link {
                output: e.output.clone(),
                inputs: e.objects.clone(),
                flags: ["-r", "-nostdlib"]
                    .map(String::from)
                    .into_iter()
                    .chain(e.link_cpu.iter().cloned())
                    .collect(),
            })
            .collect(),
        pools,
    };
    // What this run will do, from a dry run: the objects to compile and the
    // modules to link, so the log can say how far along both are.
    let todo = relift_build::graph_steps(&graph, dir, ninja)?;
    let objects = todo.iter().filter(|w| w.starts_with("cc ")).count() as u64;
    let progress = |objs: u64, linked: u64| relift_progress::Metrics {
        done: objs,
        total: Some(objects),
        unit: "objects",
        note: Some(format!(
            "modules {}/{modules}, {reused} objects reused",
            linked_before + linked
        )),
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
        "lifted modules: {objs} objects compiled, {reused} reused, {} of {modules} modules built",
        linked_before + linked
    )));
    Ok(steps)
}

#[cfg(test)]
mod tests {
    /// A test file, written through the one writer.
    fn put(path: impl AsRef<std::path::Path>, bytes: impl AsRef<[u8]>) -> std::io::Result<bool> {
        relift_cache::write_if_changed(path.as_ref(), bytes.as_ref())
    }

    use super::*;

    #[cfg(unix)]
    #[test]
    fn replacing_a_layer_device_library_relinks_the_command() {
        let (Some(cc), Some(ar)) = (
            relift_build::find_tool("clang"),
            relift_build::find_tool("ar"),
        ) else {
            relift_build::skip_test("need clang and ar");
            return;
        };
        let dir = std::env::temp_dir().join(format!("relift-device-link-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let cdir = dir.join("c");
        std::fs::create_dir_all(&cdir).unwrap();
        let main = cdir.join("main.c");
        put(
            &main,
            b"int device(void); int main(void) {return device();}\n",
        )
        .unwrap();
        let mut settings = configulator::Configulator::<Settings>::new()
            .load()
            .unwrap();
        settings.runtime_dir = dir.clone();
        settings.cache_dir = dir.clone();
        settings.jobs = 1;
        let layers = Layers {
            command: Some(CommandTarget {
                compiler: crate::build::Compiler::plain(vec![cc.display().to_string()]),
                os: std::env::consts::OS,
                libs: vec![],
                program: "program".into(),
            }),
            game_backends: false,
            cache: "test-runtime",
            libraries: Some(|ctx| Ok(vec![ctx.rt.join("libdevice.a")])),
            ..Layers::BASE
        };
        let run = || {
            let mut ui = Ui::new(
                std::io::stderr(),
                Box::new(relift_progress::SystemClock::new()),
                relift_progress::Mode::Plain,
                false,
                80,
                relift_progress::Verbosity::Quiet,
            );
            compile_layers(
                &settings,
                &dir,
                &cdir,
                (&[], std::slice::from_ref(&main)),
                (&layers, &[]),
                (true, None),
                &mut ui,
            )
            .unwrap();
            let exe = dir.join("program");
            let result = relift_proc::command(&exe).status().unwrap().code();
            (result, exe.metadata().unwrap().modified().unwrap())
        };
        for value in [3, 7] {
            put(
                dir.join("device.c"),
                format!("int device(void) {{return {value};}}\n"),
            )
            .unwrap();
            assert!(
                relift_proc::command(&cc)
                    .current_dir(&dir)
                    .args(["-c", "device.c", "-o", "device.o"])
                    .status()
                    .unwrap()
                    .success()
            );
            assert!(
                relift_proc::command(&ar)
                    .current_dir(&dir)
                    .args(["rcs", "libdevice.a", "device.o"])
                    .status()
                    .unwrap()
                    .success()
            );
            relift_cache::lock_file(&dir.join("libdevice.a"))
                .unwrap()
                .set_modified(std::time::UNIX_EPOCH + std::time::Duration::from_secs(1234567890))
                .unwrap();
            let built = run();
            assert_eq!(built.0, Some(value), "stale device library");
            assert_eq!(run(), built, "unchanged command relinked");
        }
        std::fs::remove_dir_all(dir).unwrap();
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
        // Compare both states in one pass: a parallel fork can keep a dropped
        // entry or store lock alive until exec, so release the lock explicitly.
        let released = entry(&store, "f", Some(50));
        let other = std::fs::File::open(released.join("lock")).unwrap();
        other.lock().unwrap();
        #[cfg(unix)]
        let _inherited = other.try_clone().unwrap();
        other.unlock().unwrap();
        drop(other);
        prune_store(&store, 2);
        assert!(newest.exists() && second.exists(), "the two newest stay");
        assert!(held.exists(), "an entry a build holds stays");
        assert!(!old.exists() && !unknown.exists(), "older entries go");
        assert!(!released.exists(), "once released it goes too");
        drop(lock);
        prune_store(&store.join("missing"), 2);
        let _ = std::fs::remove_dir_all(&store);
    }

    /// A fake C compiler logs starts and ends in order, then writes the
    /// object and depfile. If configured, two FIFOs exchange start notices
    /// so the slow compile cannot finish before b2 has started.
    #[cfg(unix)]
    fn fake_cc(dir: &Path, log: &Path) -> String {
        use std::os::unix::fs::PermissionsExt as _;
        let cc = dir.join("fakecc");
        let script = format!(
            r#"#!/usr/bin/env bash
case "$1" in -###|-print-resource-dir) exit 1;; esac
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
name=${{src##*/}}
dir=${{0%/*}}
wait_for_compile() {{
    IFS= read -r -t 20 event < "$dir/$1" && [ "$event" = start ] || {{
        printf 'compile barrier timed out: %s waiting for %s\n' "$name" "$1" >&2
        exit 1
    }}
}}
if [ "$name" = b2.c ]; then wait_for_compile slow-start; fi
printf 'start %s\n' "$name" >> "{log}"
case "$name" in
    slow_a.c)
        printf 'start\n' > "$dir/slow-start"
        wait_for_compile b2-start
        ;;
    b2.c) printf 'start\n' > "$dir/b2-start" ;;
esac
printf 'end %s\n' "$name" >> "{log}"
[ -n "$dep" ] && echo "$out: $src" > "$dep"
echo obj > "$out"
"#,
            log = log.display()
        );
        put(&cc, script).unwrap();
        std::fs::set_permissions(&cc, std::fs::Permissions::from_mode(0o755)).unwrap();
        cc.display().to_string()
    }

    /// The start and end positions of each source in a fake compiler's log.
    #[cfg(unix)]
    fn spans(log: &Path) -> std::collections::BTreeMap<String, (usize, usize)> {
        let mut out = std::collections::BTreeMap::new();
        for (at, line) in std::fs::read_to_string(log).unwrap().lines().enumerate() {
            let (what, name) = line.split_once(' ').unwrap();
            let e = out
                .entry(name.to_string())
                .or_insert((usize::MAX, usize::MAX));
            if what == "start" { e.0 = at } else { e.1 = at }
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
        use std::io::BufRead as _;
        use std::process::Stdio;

        let mut keeper = relift_proc::command("bash")
            .args([
                "-ec",
                "mkfifo slow-start b2-start; exec 3<>slow-start 4<>b2-start; printf 'ready\\n'; read -r || :",
            ])
            .current_dir(&base)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let mut reader = std::io::BufReader::new(keeper.stdout.take().unwrap());
        let mut ready = String::new();
        reader.read_line(&mut ready).unwrap();
        assert_eq!(ready, "ready\n");
        let store = base.join("store");
        let mut entries = Vec::new();
        for (unit, files) in [
            ("a", &["slow_a.c", "a1.c", "a2.c"][..]),
            ("b", &["b1.c", "b2.c"][..]),
        ] {
            let dir = base.join("c").join(unit);
            std::fs::create_dir_all(&dir).unwrap();
            put(dir.join(relift_emit::PRELUDE_NAME), "").unwrap();
            let paths: Vec<PathBuf> = files.iter().map(|f| dir.join(f)).collect();
            for p in &paths {
                put(
                    p,
                    format!("int {};", p.file_stem().unwrap().to_string_lossy()),
                )
                .unwrap();
            }
            entries.push(shared_lifted(&cc, &[], &store, &dir, paths.iter().collect(), 1).unwrap());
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
        let built = build_shared(&entries, &base.join("graph"), (ninja, 2), (&mut ui, row));
        assert!(keeper.wait().unwrap().success());
        built.unwrap();
        let out = String::from_utf8_lossy(ui.sink()).into_owned();
        assert!(
            out.lines()
                .any(|l| l.contains("/5 objects") && l.contains("modules ") && l.contains("/2")),
            "{out}"
        );
        assert!(
            out.contains("5 objects compiled, 0 reused, 2 of 2 modules built"),
            "{out}"
        );
        let s = spans(&log);
        assert_eq!(s.len(), 5, "{s:?}");
        assert!(
            s.values()
                .all(|&(start, end)| start < end && end < usize::MAX),
            "{s:?}"
        );
        let (slow_start, slow_end) = s["slow_a.c"];
        let (b2_start, _) = s["b2.c"];
        assert!(slow_start < b2_start && b2_start < slow_end, "{s:?}");
        for e in &entries {
            assert!(e.output.exists(), "{}", e.output.display());
        }
        drop(entries);
        let _ = std::fs::remove_dir_all(&base);
    }

    /// A build that holds its entry until its link prunes while another
    /// build waits for that entry's lock (as two builds of one program do):
    /// the prune must not wait for the store, or neither build goes on.
    #[test]
    fn a_prune_never_waits_for_a_build_making_an_entry() {
        let base =
            std::env::temp_dir().join(format!("relift-layers-deadlock-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let dir = base.join("c");
        std::fs::create_dir_all(&dir).unwrap();
        put(dir.join(relift_emit::PRELUDE_NAME), "").unwrap();
        let f = dir.join("a.c");
        put(&f, "int a;").unwrap();
        let store = base.join("store");
        let cc = vec!["cc".to_string()];
        let mine = shared_lifted(&cc, &[], &store, &dir, vec![&f], 1).unwrap();
        let (tx, rx) = std::sync::mpsc::channel();
        std::thread::scope(|s| {
            let (cc, store, dir, f) = (&cc, &store, &dir, &f);
            s.spawn(move || {
                let other = shared_lifted(cc, &[], store, dir, vec![f], 2).unwrap();
                drop(other);
            });
            // The other build is waiting for the entry, holding the store.
            std::thread::sleep(std::time::Duration::from_millis(200));
            s.spawn(move || {
                prune_store(store, 1);
                tx.send(()).unwrap();
            });
            let done = rx.recv_timeout(std::time::Duration::from_secs(10));
            drop(mine);
            assert!(done.is_ok(), "the prune waited for the store");
        });
        let _ = std::fs::remove_dir_all(&base);
    }

    /// A fake C compiler that writes each object as clang does: to a
    /// temporary beside it, renamed over it when done.
    #[cfg(unix)]
    fn renaming_cc(dir: &Path) -> String {
        use std::os::unix::fs::PermissionsExt as _;
        let cc = dir.join("renamecc");
        put(
            &cc,
            r#"#!/bin/sh
case "$1" in -###|-print-resource-dir) exit 1;; esac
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
tmp="${out%.o}-$$.o.tmp"
echo obj > "$tmp"
sleep 0.05
[ -n "$dep" ] && echo "$out: $src" > "$dep"
mv "$tmp" "$out"
"#,
        )
        .unwrap();
        std::fs::set_permissions(&cc, std::fs::Permissions::from_mode(0o755)).unwrap();
        cc.display().to_string()
    }

    /// Builds run side by side on one store, as corpus programs on one cache
    /// do: each builds an entry of its own, prunes the store as a build does
    /// (keeping one build; earlier programs' entries are there to remove),
    /// then links. Another build's prune must never take an object being
    /// compiled (the compiler's temporary), an object a build has found in
    /// the store but not listed yet, or an entry a build will still link.
    #[cfg(unix)]
    #[test]
    fn parallel_builds_keep_what_each_compiles_and_links() {
        let base =
            std::env::temp_dir().join(format!("relift-layers-parallel-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir_all(&base).unwrap();
        let cc = vec![renaming_cc(&base)];
        let store = base.join("store");
        let unit = |name: &str, files: &[&str]| -> Vec<PathBuf> {
            let dir = base.join("c").join(name);
            std::fs::create_dir_all(&dir).unwrap();
            put(dir.join(relift_emit::PRELUDE_NAME), "").unwrap();
            files
                .iter()
                .map(|f| {
                    let p = dir.join(f);
                    put(&p, format!("int {f};").replace('.', "_")).unwrap();
                    p
                })
                .collect()
        };
        let builds = 6;
        let own: Vec<Vec<PathBuf>> = (0..builds)
            .map(|i| {
                unit(
                    &format!("own{i}"),
                    &[&format!("o{i}a.c"), &format!("o{i}b.c")],
                )
            })
            .collect();
        for round in 0..6u64 {
            // Entries of earlier programs no build holds: every prune
            // removes some, and then sweeps the object store.
            for k in 0..builds {
                entry(&store, &format!("old{round}_{k}"), Some(round * 100));
            }
            std::thread::scope(|s| {
                for (i, mine) in own.iter().enumerate() {
                    let (cc, store, base) = (&cc, &store, &base);
                    s.spawn(move || {
                        let stamp = round * 100 + i as u64 + 1;
                        // Builds start a little apart, so one prunes while
                        // another compiles.
                        std::thread::sleep(std::time::Duration::from_millis(20 * i as u64));
                        let entries = [mine]
                            .iter()
                            .map(|files| {
                                let dir = files[0].parent().unwrap();
                                shared_lifted(cc, &[], store, dir, files.iter().collect(), stamp)
                                    .unwrap()
                            })
                            .collect::<Vec<_>>();
                        let mut ui = relift_progress::Reporter::new(
                            Vec::new(),
                            Box::new(relift_progress::SystemClock::new()),
                            relift_progress::Mode::Plain,
                            false,
                            80,
                            relift_progress::Verbosity::Normal,
                        );
                        let row = ui.row("");
                        let graph = base.join(format!("graph{i}"));
                        build_shared(&entries, &graph, (None, 2), (&mut ui, row)).unwrap();
                        prune_store(store, 1);
                        std::thread::sleep(std::time::Duration::from_millis(30));
                        for e in &entries {
                            assert!(e.output.exists(), "{} linked", e.output.display());
                            for o in &e.objects {
                                assert!(o.exists(), "{} kept", o.display());
                            }
                        }
                    });
                }
            });
        }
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

    /// The sources a fake compiler's log says it compiled.
    #[cfg(unix)]
    fn compiled(log: &Path) -> Vec<String> {
        spans(log).into_keys().collect()
    }

    #[cfg(unix)]
    #[test]
    fn a_changed_module_compiles_only_its_changed_files_and_a_moved_runtime_none() {
        let Some(ninja) = relift_build::find_tool("ninja") else {
            relift_build::skip_test("no ninja on PATH");
            return;
        };
        let base = std::env::temp_dir().join(format!("relift-layers-reuse-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir_all(&base).unwrap();
        let log = base.join("log");
        let cc = vec![fake_cc(&base, &log)];
        let store = base.join("store");
        let dir = base.join("c");
        std::fs::create_dir_all(&dir).unwrap();
        put(dir.join(relift_emit::PRELUDE_NAME), "").unwrap();
        let names = ["s0.c", "s1.c", "s2.c"];
        let paths: Vec<PathBuf> = names.iter().map(|n| dir.join(n)).collect();
        for (p, n) in paths.iter().zip(names) {
            put(p, format!("#include <rt.h>\nint {};\n", &n[..2])).unwrap();
        }
        let build = |inc: &Path| {
            std::fs::create_dir_all(inc).unwrap();
            put(inc.join("rt.h"), "int rt;\n").unwrap();
            let _ = std::fs::remove_file(&log);
            let flags = [format!("-I{}", inc.display())];
            let e = shared_lifted(&cc, &flags, &store, &dir, paths.iter().collect(), 1).unwrap();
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
            build_shared(&[e], &base.join("graph"), (Some(&ninja), 2), (&mut ui, row)).unwrap();
            if log.exists() {
                compiled(&log)
            } else {
                Vec::new()
            }
        };
        assert_eq!(build(&base.join("rt1")).len(), 3);
        put(&paths[1], "#include <rt.h>\nint changed;\n").unwrap();
        assert_eq!(build(&base.join("rt1")), ["s1.c"], "one file changed");
        assert!(
            build(&base.join("rt2")).is_empty(),
            "the same runtime elsewhere"
        );
        put(&paths[1], "#include <rt.h>\nint s1;\n").unwrap();
        assert!(
            build(&base.join("rt3")).is_empty(),
            "back to a module built before"
        );
        put(base.join("rt3/rt.h"), "int other;\n").unwrap();
        let flags = [format!("-I{}", base.join("rt3").display())];
        let e = shared_lifted(&cc, &flags, &store, &dir, paths.iter().collect(), 1).unwrap();
        assert_eq!(e.compiles.len(), 3, "a changed header the files include");
        drop(e);
        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn pruning_keeps_the_objects_a_kept_entry_lists() {
        let base = std::env::temp_dir().join(format!("relift-layers-pobj-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let store = base.join("lifted");
        let objs = objects_dir(&store).join("ab");
        std::fs::create_dir_all(&objs).unwrap();
        let (kept, gone) = (objs.join("abk.o"), objs.join("abg.o"));
        for o in [&kept, &gone] {
            put(o, "o").unwrap();
        }
        let new = entry(&store, "new", Some(500));
        put(new.join(OBJECTS_FILE), format!("{}\n", kept.display())).unwrap();
        let old = entry(&store, "old", Some(100));
        put(old.join(OBJECTS_FILE), format!("{}\n", gone.display())).unwrap();
        prune_store(&store, 1);
        assert!(kept.exists() && !gone.exists() && !old.exists());
        let _ = std::fs::remove_dir_all(&base);
    }
    #[test]
    fn an_entry_key_follows_the_runtime_headers_its_files_include() {
        let base = std::env::temp_dir().join(format!("relift-layers-hdr-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let inc = base.join("inc");
        std::fs::create_dir_all(inc.join("relift/x64")).unwrap();
        put(inc.join("relift/x64/abi.h"), "#include \"../core.h\"\n").unwrap();
        put(inc.join("relift/core.h"), "int a;\n").unwrap();
        put(inc.join("other.h"), "int b;\n").unwrap();
        let dir = base.join("c");
        std::fs::create_dir_all(&dir).unwrap();
        put(dir.join(relift_emit::PRELUDE_NAME), "#include <stdint.h>\n").unwrap();
        let src = dir.join("shard0000.c");
        put(&src, "#include <relift/x64/abi.h>\nint f;\n").unwrap();
        let flags = [format!("-I{}", inc.display())];
        let store = base.join("store");
        let key = || {
            let e = shared_lifted(&["cc".into()], &flags, &store, &dir, vec![&src], 1).unwrap();
            e.output.parent().unwrap().to_path_buf()
        };
        let first = key();
        put(inc.join("other.h"), "int c;\n").unwrap();
        assert_eq!(key(), first, "a header no file includes keeps the key");
        put(inc.join("relift/core.h"), "int d;\n").unwrap();
        assert_ne!(key(), first, "a header included through another moves it");
        let _ = std::fs::remove_dir_all(&base);
    }

    /// A fake toolchain in `dir`: a wrapper `bin/clang` that execs
    /// `real/clang`, which answers `-###` with its own path, needs
    /// `libLLVM.so.99`, and names `lib/clang/99` as its resource folder.
    #[cfg(unix)]
    fn toolchain(dir: &Path, llvm: &str) -> Vec<String> {
        use std::os::unix::fs::PermissionsExt as _;
        for d in ["bin", "real", "lib/clang/99/include"] {
            std::fs::create_dir_all(dir.join(d)).unwrap();
        }
        let real = dir.join("real/clang");
        put(
            &real,
            "#!/bin/sh\n# needs libLLVM.so.99\ncase \"$1\" in\n  -print-resource-dir) echo \"$(dirname \"$0\")/../lib/clang/99\";;\n  *) echo \" \\\"$0\\\" \\\"-cc1\\\"\" >&2;;\nesac\n",
        )
        .unwrap();
        put(dir.join("lib/libLLVM.so.99"), llvm).unwrap();
        put(
            dir.join("lib/clang/99/include/stddef.h"),
            "typedef long size_t;",
        )
        .unwrap();
        let wrap = dir.join("bin/clang");
        put(
            &wrap,
            format!("#!/bin/sh\nexec {} \"$@\"\n", real.display()),
        )
        .unwrap();
        for f in [&real, &wrap] {
            std::fs::set_permissions(f, std::fs::Permissions::from_mode(0o755)).unwrap();
        }
        vec![wrap.display().to_string()]
    }

    #[cfg(unix)]
    #[test]
    fn the_compiler_is_keyed_by_its_files_wherever_they_are() {
        let base = std::env::temp_dir().join(format!("relift-layers-ccid-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let memo = base.join("memo");
        let id = |cc: &[String]| hash_memoized(&compiler_files(cc).unwrap(), &memo);
        let a = toolchain(&base.join("tc-1"), "llvm build 1");
        let files = compiler_files(&a).unwrap();
        assert!(files.iter().any(|f| f.ends_with("real/clang")), "{files:?}");
        assert!(
            files.iter().any(|f| f.ends_with("libLLVM.so.99")),
            "{files:?}"
        );
        assert!(files.iter().any(|f| f.ends_with("stddef.h")), "{files:?}");
        let b = toolchain(&base.join("tc-2"), "llvm build 1");
        let c = toolchain(&base.join("tc-3"), "llvm build 2");
        assert_eq!(id(&a), id(&b), "the same files in another folder");
        assert_ne!(id(&a), id(&c), "another build of the library");
        assert!(std::fs::read_to_string(&memo).unwrap().lines().count() >= 3);
        put(
            base.join("tc-1/lib/clang/99/include/stddef.h"),
            "typedef int size_t;",
        )
        .unwrap();
        assert_ne!(id(&a), id(&b), "a changed resource header");
        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn pruning_counts_builds_not_entries() {
        let store =
            std::env::temp_dir().join(format!("relift-layers-builds-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&store);
        let first: Vec<PathBuf> = (0..60)
            .map(|i| entry(&store, &format!("a{i}"), Some(100)))
            .collect();
        let second: Vec<PathBuf> = (0..60)
            .map(|i| entry(&store, &format!("b{i}"), Some(200)))
            .collect();
        prune_store(&store, 2);
        assert!(
            first.iter().chain(&second).all(|e| e.exists()),
            "two builds of 60 stay"
        );
        prune_store(&store, 1);
        assert!(second.iter().all(|e| e.exists()) && first.iter().all(|e| !e.exists()));
        let _ = std::fs::remove_dir_all(&store);
    }
}
