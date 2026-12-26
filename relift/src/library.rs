//! Signature-directed library products, separate from program runners and packages.

use std::collections::BTreeMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use relift_linux::{library, lift, program};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};

use crate::{cli::Command, import::BoxError, projectfile, settings::Settings};

mod generate;
mod mod_sources;
mod process;
mod query;
mod redirect;
const SHARD_BYTES: usize = 1 << 20;
mod target;
mod trust;
use target::Target;

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Project {
    guest: String,
    root: PathBuf,
    abi: PathBuf,
    namespace: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    mods: Option<PathBuf>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    peers: Vec<PathBuf>,
    // Original module names are part of the guest ABI, even if staged under other names.
    #[serde(skip)]
    declared_images: Vec<PathBuf>,
    #[serde(
        default,
        rename = "trust-roots",
        skip_serializing_if = "Option::is_none"
    )]
    trust_roots: Option<PathBuf>,
    #[serde(default, rename = "crl-hosts", skip_serializing_if = "Vec::is_empty")]
    crl_hosts: Vec<String>,
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Api {
    namespace: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    name: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    version: Option<String>,
    exports: BTreeMap<String, String>,
    #[serde(default)]
    imports: BTreeMap<String, String>,
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    dependencies: BTreeMap<String, Vec<String>>,
    /// Forward Vulkan to the host's device even without a vulkan-1.dll
    /// import (a DLL that loads the loader at run time).
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    vulkan: bool,
}

fn identifier(s: &str) -> bool {
    s.len() <= 80
        && s.as_bytes().first().is_some_and(u8::is_ascii_alphabetic)
        && s.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_')
}

enum Input {
    Elf(Box<program::Placed>),
    Pe(Vec<relift_windows::program::Image>),
}

impl Project {
    fn image_path<'a>(&'a self, index: usize, local: &'a Path) -> &'a Path {
        self.declared_images
            .get(index)
            .map_or(local, PathBuf::as_path)
    }

    fn load(&self) -> Result<(Api, Vec<u8>, Input, relift_guest::ModulePlan), BoxError> {
        let api: Api = toml::from_str(&fs::read_to_string(&self.abi)?)?;
        if !matches!(self.guest.as_str(), "linux" | "windows")
            || self.namespace != api.namespace
            || !identifier(&api.namespace)
            || api.exports.is_empty()
            || api.imports.len() > 4096
        {
            return Err(
                "expected a Linux or Windows library, matching namespace and at least one typed export".into(),
            );
        }
        if (self.guest == "windows" && !api.dependencies.is_empty())
            || (self.guest == "linux" && api.vulkan)
        {
            return Err("incompatible guest library configuration".into());
        }
        let mut gates = BTreeMap::new();
        for (i, (name, sig)) in api.imports.iter().enumerate() {
            if self.guest == "windows" {
                if name.len() > 512
                    || !name.contains('!')
                    || !name
                        .bytes()
                        .all(|b| b.is_ascii_alphanumeric() || b"_.-!#?@$".contains(&b))
                {
                    return Err(format!("invalid PE import {name}").into());
                }
                generate::arguments(sig, true, 8)?;
            } else if name.is_empty()
                || name.len() > 256
                || !name
                    .bytes()
                    .all(|b| b.is_ascii_alphanumeric() || b"_.@".contains(&b))
                || name == library::TLS_RESOLVER
                || sig == "u64(inout_bytes)"
                || (sig != "reject"
                    && !(sig == "runtime" && generate::sysv_service(name).is_some())
                    && generate::arguments(sig, false, 12).is_err())
            {
                return Err(format!("unsupported host binding {name}: {sig}").into());
            }
            gates.insert(name.clone(), 0x1000 + 4 * i as u64);
        }
        if self.guest == "windows" {
            for (j, key) in relift_windows::library::SERVICES.iter().enumerate() {
                gates.insert((*key).into(), 0x1000 + 4 * (api.imports.len() + j) as u64);
            }
        }
        let bytes = fs::read(&self.root)?;
        let (placed, plan) = if self.guest == "windows" {
            let (images, p) = process::place(self, bytes.clone(), gates)?;
            (Input::Pe(images), p)
        } else {
            if !self.peers.is_empty() {
                return Err("peers requires Win64".into());
            }
            let (img, p) = library::plan(&bytes, &gates, &api.dependencies)?;
            if relift_linux::cpu::Arch::of(img.object.machine) != Some(relift_linux::cpu::Arch::X64)
                && api
                    .imports
                    .iter()
                    .any(|(name, sig)| !identifier(name) || sig != "u64(u64)")
            {
                return Err("unsupported AArch64 host binding".into());
            }
            (Input::Elf(Box::new(img)), p)
        };
        for (name, sig) in &api.exports {
            if !identifier(name) || !plan.exports.contains_key(name) {
                return Err(format!("unknown or invalid function export {name}").into());
            }
            let sysv = matches!(&placed, Input::Elf(p) if relift_linux::cpu::Arch::of(p.object.machine) == Some(relift_linux::cpu::Arch::X64));
            let win = self.guest == "windows";
            generate::arguments(sig, win, if sysv || win { 12 } else { 8 })?;
        }
        Ok((api, bytes, placed, plan))
    }
}

fn projects(
    value: &toml::Value,
    originals: &BTreeMap<String, PathBuf>,
) -> Result<BTreeMap<String, Project>, BoxError> {
    let entries = value
        .as_array()
        .map_or(std::slice::from_ref(value), Vec::as_slice);
    let mut out = BTreeMap::new();
    let mut pending = originals.clone();
    for (index, entry) in entries.iter().enumerate() {
        let mut project: Project = entry.clone().try_into()?;
        if !originals.is_empty() {
            project.declared_images = std::iter::once(&project.root)
                .chain(&project.peers)
                .cloned()
                .collect();
        }
        // Slot numbers follow the declaration, before sorting by namespace.
        let prefix = if value.is_array() {
            format!("library[{index}]")
        } else {
            String::from("library")
        };
        let mut bind = |field: &str, path: &mut PathBuf| {
            if let Some(local) = pending.remove(&format!("{prefix}.{field}")) {
                *path = local;
            }
        };
        bind("root", &mut project.root);
        bind("abi", &mut project.abi);
        for (i, peer) in project.peers.iter_mut().enumerate() {
            bind(&format!("peers[{i}]"), peer);
        }
        if let Some(roots) = &mut project.trust_roots {
            bind("trust-roots", roots);
        }
        if !identifier(&project.namespace) {
            return Err(format!("invalid library namespace {}", project.namespace).into());
        }
        if let Some(previous) = out.insert(project.namespace.clone(), project) {
            return Err(format!("duplicate library namespace {}", previous.namespace).into());
        }
    }
    if let Some(slot) = pending.keys().next() {
        return Err(format!("unknown library --original slot {slot}").into());
    }
    if out.is_empty() {
        return Err("expected at least one library".into());
    }
    Ok(out)
}

/// Intercept explicit library projects before any program-specific configuration.
///
/// # Errors
/// Invalid product, input, signature, or failed host tool.
pub fn dispatch(cli: &crate::cli::Cli, settings: &Settings) -> Result<bool, BoxError> {
    let cmd = &cli.command;
    let path = Path::new(projectfile::FILE);
    let table = if path.exists() {
        projectfile::merged(path)?
    } else {
        toml::Table::new()
    };
    if let Command::Import {
        dump,
        abi: Some(abi),
        ..
    } = cmd
    {
        if table.contains_key("game") || table.contains_key("library") {
            return Err("import a library in a fresh project".into());
        }
        let api: Api = toml::from_str(&fs::read_to_string(abi)?)?;
        let project = Project {
            guest: if relift_objfile::pe::is_pe(&fs::read(dump)?) {
                "windows"
            } else {
                "linux"
            }
            .into(),
            root: dump.clone(),
            abi: abi.clone(),
            namespace: api.namespace,
            mods: None,
            peers: Vec::new(),
            declared_images: Vec::new(),
            trust_roots: None,
            crl_hosts: Vec::new(),
        };
        project.load()?;
        projectfile::write_stub(path, &format!("[library]\n{}", toml::to_string(&project)?))?;
        return Ok(true);
    }
    if table.contains_key("library")
        && matches!(cmd, Command::Build { .. })
        && (crate::pgo::requested(settings) || !settings.build.hot.as_os_str().is_empty())
    {
        return Err(
            "profile and hot-list builds are for Switch projects, not library projects".into(),
        );
    }
    let Some(lib) = table.get("library") else {
        if matches!(
            cmd,
            Command::Build {
                library: Some(_),
                ..
            }
        ) {
            return Err("--library requires a library project".into());
        }
        if matches!(cmd, Command::Build {crate_type,..} if !crate_type.is_empty()) {
            return Err("--crate-type requires a [library] project".into());
        }
        return Ok(false);
    };
    if table.contains_key("game") {
        return Err("cannot mix [game] and [library]".into());
    }
    if let Command::Mods {
        action: crate::cli::ModsAction::Preview { guest, mods, .. },
    } = cmd
        && matches!(guest.as_str(), "windows" | "linux")
    {
        let rows = mods
            .iter()
            .map(|path| {
                mod_sources::read(path)?;
                Ok(serde_json::json!({"code": true, "data": false}))
            })
            .collect::<Result<Vec<_>, BoxError>>()?;
        println!("{}", serde_json::to_string(&rows)?);
        return Ok(true);
    }
    let projects = projects(lib, crate::cli::originals())?;
    match cmd {
        Command::Settings { guest: Some(_), .. } => {
            return Err(
                "library exports and imports use an interface TOML, not per-game settings".into(),
            );
        }
        Command::Settings {
            json,
            resources,
            source,
            ..
        } => {
            if resources.is_empty() {
                query::describe(*json)?;
            } else if resources.iter().all(|t| t == "host") {
                query::resources(settings, &projects, source.as_deref())?;
            } else {
                for name in resources.iter().filter(|name| *name != "host") {
                    Target::select(std::slice::from_ref(name), &[])?;
                }
                return crate::resources::describe(settings, resources, source.as_deref())
                    .map(|()| true);
            }
        }
        Command::RefreshTrust { library, offline } => {
            let project = projects.get(library).ok_or("unknown library")?;
            let dir = std::env::current_dir()?.join("build/library").join(library);
            fs::create_dir_all(&dir)?;
            let lock = relift_cache::lock_file(&dir.join("build.lock"))?;
            lock.lock()?;
            trust::refresh(project, &dir, *offline)?;
        }
        Command::Info { binary: None } => {
            for project in projects.values() {
                let (api, _, _, plan) = project.load()?;
                println!(
                    "library {} ({}), {} initializers, {} finalizers",
                    api.namespace,
                    project.guest,
                    plan.init.len(),
                    plan.fini.len()
                );
                for (name, pc) in plan.exports {
                    println!(
                        "{pc:#x} {name}: {}",
                        api.exports.get(&name).map_or("untyped", String::as_str)
                    );
                }
            }
        }
        Command::Build {
            library,
            crate_type,
            target,
            mods,
            dev,
            apple_sdk,
            ..
        } => {
            if *dev {
                return Err(
                    "library --dev: incremental executable runner requires a program entry point"
                        .into(),
                );
            }
            if apple_sdk.is_some() {
                return Err("library --apple-sdk: library builds do not use an Apple SDK".into());
            }
            let target = if matches!(target.as_slice(),[name] if name=="host") {
                &[][..]
            } else {
                target.as_slice()
            };
            let host = Target::select(target, crate_type)?;
            let project = match library {
                Some(name) => projects
                    .get(name)
                    .ok_or_else(|| format!("unknown library {name}"))?,
                None if projects.len() == 1 => projects.first_key_value().expect("one project").1,
                None => return Err("select a namespace with --library".into()),
            };
            let mut paths = Vec::from_iter(project.mods.iter().cloned());
            paths.extend_from_slice(mods);
            let mut ui = crate::ui::open(settings, cli);
            build(
                settings,
                project,
                crate_type,
                &paths,
                (host, !target.is_empty()),
                &mut ui,
            )?;
            ui.complete();
        }
        Command::Run { .. } => {
            return Err(
                "a library has no main; include its generated header in a native test host".into(),
            );
        }
        _ => {
            return Err(
                "library projects support info, native library build and wasm32-wasip1 C emission without --dev".into(),
            );
        }
    }
    Ok(true)
}

fn put(path: impl AsRef<Path>, data: impl AsRef<[u8]>) -> Result<(), BoxError> {
    relift_cache::write_if_changed(path.as_ref(), data.as_ref())?;
    Ok(())
}

fn build(
    settings: &Settings,
    project: &Project,
    kinds: &[String],
    mods: &[PathBuf],
    (target, explicit): (Target, bool),
    ui: &mut crate::ui::Ui,
) -> Result<(), BoxError> {
    let wasi = target == Target::Wasi;
    let (api, bytes, placed, plan) = project.load()?;
    let ns = &api.namespace;
    let win = project.guest == "windows";
    let x64 = win
        || matches!(&placed, Input::Elf(p) if relift_linux::cpu::Arch::of(p.object.machine) == Some(relift_linux::cpu::Arch::X64));
    if wasi && x64 {
        return Err("wasm32-wasip1 C emission requires a Linux AArch64 library".into());
    }
    if target.extern_shared() && x64 {
        return Err(format!(
            "{} library output requires a Linux AArch64 guest",
            target.name()
        )
        .into());
    }
    let mut redirect_paths = Vec::new();
    let mut mod_sources = Vec::new();
    for path in mods {
        match mod_sources::read(path)? {
            mod_sources::ModInput::Redirect(path) => redirect_paths.push(path),
            mod_sources::ModInput::Sources(sources) => mod_sources.extend(sources),
        }
    }
    if !redirect_paths.is_empty() && !x64 {
        return Err("entry redirects require an x86-64 library".into());
    }
    if wasi && !mod_sources.is_empty() {
        return Err("C source mods require native library builds".into());
    }
    let redirects = redirect::resolve(&redirect_paths, &bytes, &api, &placed)?;
    let cpu = if x64 { "x64" } else { "arm64" };
    let dir = if wasi {
        crate::build::project_out(settings)?
            .1
            .with_file_name("wasm32-wasip1")
    } else {
        let mut dir = std::env::current_dir()?.join("build/library").join(ns);
        if explicit {
            dir.push(target.name());
        }
        dir
    };
    fs::create_dir_all(&dir)?;
    let _lock = if crate::wasm_c::can_compile() {
        let lock = relift_cache::lock_file(&dir.join("build.lock"))?;
        lock.lock()?;
        Some(lock)
    } else {
        None
    };
    let work = dir.join(if wasi { "c" } else { "obj" });
    fs::create_dir_all(&work)?;
    let manifest = toml::to_string(&api)?;
    let hash = relift_stage::sha256_hex(manifest.as_bytes());
    let image: [u8; 32] = Sha256::new()
        .chain_update(b"embed-a64-v1")
        .chain_update(&manifest)
        .chain_update(&bytes)
        .chain_update(serde_json::to_vec(&redirects)?)
        .finalize()
        .into();
    let files = Mutex::new(Vec::new());
    let sink = |i, f| {
        files
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .push((i, f))
    };
    let mut unlifted: Vec<String> = Vec::new();
    match &placed {
        Input::Elf(placed) => {
            let arch = relift_linux::cpu::Arch::of(placed.object.machine)
                .ok_or("unsupported ELF machine")?;
            let results = relift_linux_stage::discover_elf(ui, &[], |on| {
                lift::lift_program_progress(
                    std::slice::from_ref(&**placed),
                    (arch, relift_linux::cpu::GuestCpu::CortexA57),
                    image,
                    &lift::Emit {
                        redirects: redirects.keys().copied().collect(),
                        x86_ordered: crate::cross::weakly_ordered(None),
                        force_trampoline: true,
                        cold: false,
                        shard_bytes: SHARD_BYTES,
                        cache: None,
                        hooks: None,
                    },
                    &sink,
                    on,
                )
            })?;
            for result in results {
                for pc in redirects.keys() {
                    if !result.layout.functions.contains_key(pc) {
                        return Err(
                            format!("redirect {pc:#x} is not a lifted function entry").into()
                        );
                    }
                }
                for bad in &result.unlifted {
                    if !x64 {
                        return Err(format!(
                            "unsupported instruction at {:#x}: {:?}",
                            bad.at, bad.failure
                        )
                        .into());
                    }
                    eprintln!(
                        "relift build: not lifted at {:#x} (a call there fails with GUEST): {}",
                        bad.at, bad.failure.message
                    );
                    unlifted.push(format!("{:#x}", bad.at));
                }
            }
        }
        Input::Pe(images) => {
            for (index, img) in images.iter().enumerate() {
                let row = ui.row(&img.name);
                let result = crate::windows::discover_pe(ui, row, |on| {
                    relift_windows::lift::lift_redirected_with(
                        img,
                        index,
                        image,
                        &sink,
                        &redirects.keys().copied().collect(),
                        crate::cross::weakly_ordered(None),
                        on,
                    )
                });
                ui.done(
                    row,
                    relift_progress::Line::new()
                        .text(relift_progress::noun(result.functions as u64, "function")),
                );
                for pc in redirects.keys() {
                    if index == 0 && !result.entries.contains(pc) {
                        return Err(
                            format!("redirect {pc:#x} is not a lifted function entry").into()
                        );
                    }
                }
                for bad in &result.unlifted {
                    eprintln!(
                        "relift build: not lifted at {:#x} (a call there fails with GUEST): {}",
                        bad.at, bad.failure.message
                    );
                    unlifted.push(format!("{:#x}", bad.at));
                }
            }
        }
    }
    let mut sources = Vec::new();
    let mut kept = std::collections::BTreeSet::new();
    for (i, f) in files
        .into_inner()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
    {
        let unit = work.join(i.to_string());
        fs::create_dir_all(&unit)?;
        let path = unit.join(f.name);
        if path.extension().is_some_and(|e| e == "c") {
            sources.push(path.clone());
        }
        put(&path, f.text)?;
        kept.insert(path);
    }
    // Emitted files are rewritten only when they change, so ninja compiles
    // only what changed; files an earlier emission left behind go.
    for entry in fs::read_dir(&work)? {
        let dir = entry?.path();
        if dir.is_dir() {
            for file in fs::read_dir(&dir)? {
                let file = file?.path();
                if !kept.contains(&file) {
                    fs::remove_file(file)?;
                }
            }
        }
    }
    let mut public = vec![
        format!("{ns}_open"),
        format!("{ns}_close"),
        format!("{ns}_thread_detach"),
    ];
    if win && (api.vulkan || plan.provided.iter().any(|k| k.starts_with("vulkan!"))) {
        public.push(format!("{ns}_vk_bind"));
        public.push(format!("{ns}_vk_proc"));
        public.push(format!("{ns}_vk_device_token"));
        public.push(format!("{ns}_vk_retire"));
    }
    if x64 {
        public.extend(["alloc", "ptr", "free", "gate"].map(|s| format!("{ns}_guest_{s}")));
    }
    if x64 && !win {
        public.push(format!("{ns}_guest_call"));
        public.push(format!("{ns}_frame_dladdr"));
    }
    public.extend(api.exports.keys().map(|s| format!("{ns}_call_{s}")));
    put(work.join("symbols"), public.join("\n") + "\n")?;
    put(
        work.join("exports.map"),
        format!("{{ global: {}; local: *; }};\n", public.join("; ")),
    )?;
    let file = project
        .image_path(0, &project.root)
        .file_name()
        .map_or_else(
            || "library.dll".into(),
            |f| f.to_string_lossy().into_owned(),
        );
    let (header, c) = generate::render(
        &api,
        &plan,
        &hash,
        &image,
        (win, cpu, &placed),
        &file,
        &redirects,
    )?;
    put(work.join(format!("{ns}.h")), &header)?;
    put(work.join("bridge.c"), c)?;
    sources.push(work.join("bridge.c"));
    put(work.join("image.c"), generate::data(&plan)?)?;
    sources.push(work.join("image.c"));
    if wasi {
        println!("Library C written to {} (not linked)", work.display());
        return Ok(());
    }
    sources.sort();
    sources.extend(mod_sources);
    let rt = crate::build::runtime_dir(settings)?.canonicalize()?;
    if x64 {
        sources.push(rt.join("cpus/x64/fp.c"));
        sources.push(rt.join("cpus/x64/cpuid.c"));
        sources.push(rt.join("cpus/x64/strings.c"));
    }
    let vulkan = win && (api.vulkan || plan.provided.iter().any(|k| k.starts_with("vulkan!")));
    let mut flags = vec![
        "-std=gnu11".into(),
        "-Wno-constant-conversion".into(),
        "-O2".into(),
        "-g0".into(),
        "-fno-strict-aliasing".into(),
        "-fvisibility=hidden".into(),
        format!("-I{}", rt.join("core/include").display()),
        format!("-I{}", rt.join("cpus").join(cpu).join("include").display()),
        format!("-I{}", rt.display()),
        r#"-DRL_EMBED_HEADER="core/embed/checked.h""#.into(),
    ];
    let (pe_images, code_slots) = if let Input::Pe(images) = &placed {
        let (mut index, mut layout, slots) = process::index(images)?;
        if let Some(path) = &project.trust_roots {
            let roots = trust::roots(&fs::read(path)?)?;
            trust::refresh(project, &dir, false)?;
            sources.push(rt.join("core/datacheck.c"));
            index.push_str("#define EMBED_TRUSTED_IMAGES ");
            for (img, row) in images.iter().zip(&mut layout) {
                let result = trust::verify(&img.file, &roots);
                row["trusted"] = result.is_ok().into();
                if let Ok((start, end, metadata, _)) = &result {
                    let digest = relift_stage::sha256_hex(&img.file);
                    index.push_str(&format!(
                        "{{{start}ull,{end}ull,{},\"{digest}\",{metadata}}},",
                        img.file.len()
                    ));
                }
                if let Err(e) = result {
                    eprintln!("{}: Authenticode: {e}", img.name);
                }
            }
        }
        index.push('\n');
        put(work.join("pe_index.h"), index)?;
        flags.push("-include".into());
        flags.push(work.join("pe_index.h").display().to_string());
        (layout, slots)
    } else {
        (Vec::new(), 0)
    };
    if x64 {
        flags.push(format!("-iquote{}", rt.join("core").display()));
    }
    if vulkan {
        flags.push(format!("-I{}", rt.join("gpuapi/vk/gen/win64").display()));
        flags.push(format!("-I{}", rt.join("guests/windows/embed").display()));
    }
    if target != Target::Windows {
        flags.push("-fPIC".into());
    }
    if target.arch() == "x86_64" {
        flags.push("-mcx16".into());
    }
    let ninja = query::tool(&settings.toolchain.ninja, "ninja");
    let compiles = sources
        .into_iter()
        .enumerate()
        .map(|(i, src)| relift_build::Compile {
            src,
            obj: work.join(format!("part{i}.o")),
            flags: flags.clone(),
            pool: None,
            stage: 0,
        })
        .collect();
    let mut host = relift_build::Plan {
        cc: vec![],
        asm: None,
        compiles,
        output: work.join("joined.o"),
        link_flags: vec!["-nostdlib".into(), "-r".into()],
        link_inputs: vec![],
        pools: vec![],
        root: None,
    };
    let shared = kinds.is_empty() || kinds.iter().any(|kind| kind == "shared");
    let archive =
        target == Target::Linux && (kinds.is_empty() || kinds.iter().any(|kind| kind == "static"));
    let static_link: &[&str] = if target == Target::Linux {
        &["-lm", "-pthread"]
    } else {
        &[]
    };
    let products = if target == Target::Linux {
        let (compiler, zig) = query::compiler(settings).ok_or("no clang or zig on PATH")?;
        #[cfg(unix)]
        let compiler = if compiler.to_str().is_none() {
            use std::os::unix::{ffi::OsStrExt, fs::symlink};
            let id = relift_stage::sha256_hex(compiler.as_os_str().as_bytes());
            let alias = work.join(format!("compiler-{id}"));
            match symlink(&compiler, &alias) {
                Ok(()) => (),
                Err(e)
                    if e.kind() == std::io::ErrorKind::AlreadyExists
                        && fs::read_link(&alias)? == compiler => {}
                Err(e) => return Err(e.into()),
            }
            alias
        } else {
            compiler
        };
        host.cc.push(
            compiler
                .into_os_string()
                .into_string()
                .map_err(|_| "non-UTF8 build directory")?,
        );
        if zig {
            host.cc.push("cc".into());
        }
        let arch = target.arch();
        if host.cc.get(1).is_some_and(|arg| arg == "cc") {
            let cpu = if arch == "x86_64" {
                "x86_64"
            } else {
                "generic"
            };
            host.cc.extend([
                "-target".into(),
                format!("{arch}-linux-gnu"),
                format!("-mcpu={cpu}"),
            ]);
        } else {
            let cpu = if arch == "x86_64" {
                "-march=x86-64"
            } else {
                "-mcpu=generic"
            };
            host.cc.push(cpu.into());
        }
        relift_build::elf_library(
            &host,
            &work,
            ninja.as_deref(),
            settings.jobs,
            ns,
            shared,
            archive,
        )?;
        vec![
            (format!("lib{ns}.so"), "shared", shared),
            (format!("lib{ns}.a"), "static", archive),
        ]
    } else {
        let products = target.shared_plan(settings, &work, ns, &public, &mut host)?;
        let archived = host.cc.get(1).is_some_and(|arg| arg == "cc").then(|| {
            host.compiles
                .iter()
                .map(|compile| compile.obj.clone())
                .collect()
        });
        let options = relift_build::BuildOptions {
            env: &[],
            archived: archived.as_ref(),
        };
        relift_build::build_with_env(
            &host,
            &work,
            ninja.as_deref(),
            settings.jobs,
            options,
            &mut |_| {},
        )?;
        target.validate_shared(&host.output, ns, &public)?;
        products
    };
    let mut artifacts = BTreeMap::new();
    for (name, kind, publish) in products {
        if publish {
            fs::rename(work.join(&name), dir.join(&name))?;
            let link: &[&str] = if kind == "static" { static_link } else { &[] };
            artifacts.insert(name, serde_json::json!({"kind": kind, "link": link}));
        } else if dir.join(&name).exists() {
            fs::remove_file(dir.join(&name))?;
        }
    }
    put(dir.join(format!("{ns}.h")), header)?;
    // Both link products share the same PIC objects and bridge limits. Keep
    // actual bindings separate from the classes accepted by the generator.
    let capabilities = serde_json::json!({
        "guest_abi": if win { "Win64" } else if x64 { "SysV64" } else { "AAPCS64" },
        "parameters": if win { vec!["u64", "f32", "f64"] } else { vec!["u64"] },
        "max_parameters": if x64 { 12 } else { 8 }, "result": "u64", "buffer_signature": "u64(inout_bytes)",
        "import_signature": if win { "manifest scalar signatures" } else { "u64(u64)" },
        "thread_block_bytes": plan.tls.len(), "parallel_entries": false,
        "attached_threads": 16, "synchronous_depth": 16,
        "vulkan": vulkan.then(|| serde_json::json!({
            "instances": 1, "devices": 1, "pending_fences": 64, "debug_reports": 1,
            "foreign_callbacks": "idle only", "submission": "host owned"
        })),
    });
    let report = serde_json::json!({
        "abi": api, "abi_sha256": hash, "guest": project.guest, "redirects": redirects,
        "inventory": plan.exports, "host": target.arch(), "target": target.name(),
        "pe_images": pe_images, "code_slots": code_slots,
        "artifacts": artifacts, "capabilities": capabilities,
        "products": {"static": archive, "shared": shared},
        "relocations": if win {vec!["DIR64"]} else {vec!["RELATIVE","JUMP_SLOT","GLOB_DAT","TLS_TPREL64"]},
        "tls": if win {"image-sized static TLS and callbacks"} else {"initial-exec, 64 KiB"},
        "host_services": plan.provided, "unlifted": unlifted,
        "callbacks": if vulkan {"one debug report subscription; nested or idle foreign thread, 64 KiB strings"} else {"synchronous imports"},
        "unload": if vulkan {"close after callback removal, explicit host fence retirement and thread detach"} else {"close after thread detach"},
        "memory": "checked; inout_bytes borrowed, max 65536",
        "concurrency": "one outer call, 16 synchronous levels, 16 attached threads",
        "static_link": static_link,
    });
    put(dir.join("abi.json"), serde_json::to_vec_pretty(&report)?)?;
    println!("library: {}", dir.display());
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn originals_relocate_declared_inputs_without_changing_the_recipe() {
        let doc: toml::Table = toml::from_str(
            "[library]\nguest='windows'\nnamespace='app'\nroot='app.dll'\nabi='api.toml'\n\
             peers=['a.dll','b.dll']\ntrust-roots='roots.pem'\nmods='local'",
        )
        .unwrap();
        let recipe = &doc["library"];
        let before = recipe.clone();
        let inputs = BTreeMap::from([
            ("library.root".into(), PathBuf::from("stage/0")),
            ("library.abi".into(), PathBuf::from("stage/1")),
            ("library.peers[1]".into(), PathBuf::from("stage/2")),
            ("library.trust-roots".into(), PathBuf::from("stage/3")),
        ]);
        let loaded = projects(recipe, &inputs).unwrap();
        let app = &loaded["app"];
        assert_eq!(app.root, Path::new("stage/0"));
        assert_eq!(app.abi, Path::new("stage/1"));
        assert_eq!(
            app.peers,
            [PathBuf::from("a.dll"), PathBuf::from("stage/2")]
        );
        assert_eq!(app.trust_roots.as_deref(), Some(Path::new("stage/3")));
        assert_eq!(app.mods.as_deref(), Some(Path::new("local")));
        assert_eq!(app.image_path(0, &app.root), Path::new("app.dll"));
        assert_eq!(app.image_path(2, &app.peers[1]), Path::new("b.dll"));
        assert_eq!(recipe, &before);
    }

    #[test]
    fn array_slots_use_manifest_order_not_namespace_order() {
        let doc: toml::Table = toml::from_str(
            "[[library]]\nguest='linux'\nnamespace='z'\nroot='z.so'\nabi='z.toml'\n\
             [[library]]\nguest='windows'\nnamespace='a'\nroot='a.dll'\nabi='a.toml'\npeers=['b.dll']",
        )
        .unwrap();
        let inputs = BTreeMap::from([
            ("library[0].abi".into(), PathBuf::from("other.toml")),
            ("library[1].peers[0]".into(), PathBuf::from("peer")),
        ]);
        let loaded = projects(&doc["library"], &inputs).unwrap();
        assert_eq!(loaded["z"].abi, Path::new("other.toml"));
        assert_eq!(loaded["a"].abi, Path::new("a.toml"));
        assert_eq!(loaded["a"].peers, [PathBuf::from("peer")]);
    }

    #[test]
    fn only_exact_declared_input_slots_are_accepted() {
        let doc: toml::Table = toml::from_str(
            "[[library]]\nguest='windows'\nnamespace='app'\nroot='app.dll'\nabi='a.toml'\npeers=['b.dll']",
        )
        .unwrap();
        for bad in [
            "game.rom",
            "library.abi",
            "library[1].root",
            "library[0].peers[1]",
            "library[0].peers[00]",
            "library[0].trust-roots",
            "library[0].mods",
        ] {
            let inputs = BTreeMap::from([
                ("library[0].root".into(), PathBuf::from("valid")),
                (bad.into(), PathBuf::from("unknown")),
            ]);
            let Err(err) = projects(&doc["library"], &inputs) else {
                panic!("accepted undeclared slot {bad}");
            };
            assert!(err.to_string().contains(bad));
        }
    }
}
