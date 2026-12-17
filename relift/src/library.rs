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
mod process;
mod redirect;
mod trust;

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

fn projects(value: &toml::Value) -> Result<BTreeMap<String, Project>, BoxError> {
    let entries = value
        .as_array()
        .map_or(std::slice::from_ref(value), Vec::as_slice);
    let mut out = BTreeMap::new();
    for entry in entries {
        let project: Project = entry.clone().try_into()?;
        if !identifier(&project.namespace) {
            return Err(format!("invalid library namespace {}", project.namespace).into());
        }
        if let Some(previous) = out.insert(project.namespace.clone(), project) {
            return Err(format!("duplicate library namespace {}", previous.namespace).into());
        }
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
pub fn dispatch(cmd: &Command, settings: &Settings) -> Result<bool, BoxError> {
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
            trust_roots: None,
            crl_hosts: Vec::new(),
        };
        project.load()?;
        projectfile::write_stub(path, &format!("[library]\n{}", toml::to_string(&project)?))?;
        return Ok(true);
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
    let projects = projects(lib)?;
    match cmd {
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
            ..
        } if target.is_empty() && !dev && cfg!(target_os = "linux") => {
            let project = match library {
                Some(name) => projects
                    .get(name)
                    .ok_or_else(|| format!("unknown library {name}"))?,
                None if projects.len() == 1 => projects.first_key_value().expect("one project").1,
                None => return Err("select a namespace with --library".into()),
            };
            let mut paths = Vec::from_iter(project.mods.iter().cloned());
            paths.extend_from_slice(mods);
            build(settings, project, crate_type, &paths)?
        }
        Command::Run { .. } => {
            return Err(
                "a library has no main; include its generated header in a native test host".into(),
            );
        }
        _ => {
            return Err(
                "library projects support info and native Linux build without --dev".into(),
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
) -> Result<(), BoxError> {
    let (api, bytes, placed, plan) = project.load()?;
    let ns = &api.namespace;
    let win = project.guest == "windows";
    let x64 = win
        || matches!(&placed, Input::Elf(p) if relift_linux::cpu::Arch::of(p.object.machine) == Some(relift_linux::cpu::Arch::X64));
    if !mods.is_empty() && !x64 {
        return Err("entry redirects require an x86-64 library".into());
    }
    let redirects = redirect::resolve(mods, &bytes, &api, &placed)?;
    let cpu = if x64 { "x64" } else { "arm64" };
    let dir = std::env::current_dir()?.join("build/library").join(ns);
    fs::create_dir_all(&dir)?;
    let lock = relift_cache::lock_file(&dir.join("build.lock"))?;
    lock.lock()?;
    let work = dir.join("obj");
    fs::create_dir_all(&work)?;
    let manifest = toml::to_string(&api)?;
    let hash = crate::linux::sha_hex(manifest.as_bytes());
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
            let results = lift::lift_program(
                std::slice::from_ref(&**placed),
                (arch, relift_linux::cpu::GuestCpu::CortexA57),
                image,
                &lift::Emit {
                    redirects: redirects.keys().copied().collect(),
                    force_trampoline: true,
                    cold: false,
                    shard_bytes: 1 << 20,
                    cache: None,
                },
                &sink,
            )?;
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
                let result = relift_windows::lift::lift_redirected(
                    img,
                    index,
                    image,
                    &sink,
                    &redirects.keys().copied().collect(),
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
    let file = project.root.file_name().map_or_else(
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
    sources.sort();
    let rt = crate::build::runtime_dir(settings).canonicalize()?;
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
        "-fPIC".into(),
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
                    let digest = crate::linux::sha_hex(&img.file);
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
    if cfg!(target_arch = "x86_64") {
        flags.push("-mcx16".into());
    }
    let cc = crate::build::tool(&settings.toolchain.clang, "clang").ok_or("clang not found")?;
    let ninja = crate::build::tool(&settings.toolchain.ninja, "ninja");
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
    let host = relift_build::Plan {
        cc: vec![cc.display().to_string()],
        asm: None,
        compiles,
        output: work.join("joined.o"),
        link_flags: vec!["-nostdlib".into(), "-r".into()],
        link_inputs: vec![],
        pools: vec![],
        root: None,
    };
    let want = |s: &str| kinds.is_empty() || kinds.iter().any(|k| k == s);
    relift_build::elf_library(
        &host,
        &work,
        ninja.as_deref(),
        settings.jobs,
        ns,
        want("shared"),
        want("static"),
    )?;
    let mut artifacts = BTreeMap::new();
    let static_link = ["-lm", "-pthread"];
    for (ext, kind) in [("so", "shared"), ("a", "static")] {
        let name = format!("lib{ns}.{ext}");
        if want(kind) {
            fs::rename(work.join(&name), dir.join(&name))?;
            let link: &[&str] = if kind == "static" { &static_link } else { &[] };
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
        "inventory": plan.exports, "host": std::env::consts::ARCH,
        "pe_images": pe_images, "code_slots": code_slots,
        "artifacts": artifacts, "capabilities": capabilities,
        "products": {"static": want("static"), "shared": want("shared")},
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
