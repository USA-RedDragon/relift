//! The scan: classify files, plan KTGL entries, run one job per input
//! file (or per `.fdata` file with the shader entries the indexes name),
//! and merge the results.
//!
//! Every job's result is cached under a key made of the file's path, size
//! and identity (the SHA-256 a NUP records, or the content hash of a
//! directory file), the dictionaries in use and the ranges asked of it,
//! salted with what shapes every result: the cache version, a digest of
//! this crate's own sources (so a change to the carve or any reader misses
//! the cache), whether labels carry a package and the package selection. A
//! cached job decompresses and reads nothing; a cached result is used only
//! while every program it names is still in the output directory.

use std::collections::{BTreeMap, HashSet};
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::Instant;

use relift_switch_formats::nso::Nso;
use serde_json::{Value, json};

use crate::carve::{self, Kind, find_all};
use crate::error::{Error, Result};
use crate::sha256_hex;
use crate::source::{Source, SourceFile};
use crate::{cubin, sarc, sweep, unity, yaz0, zst};

const CACHE_VERSION: u32 = 6;
const MAX_DEPTH: u32 = 6;
const MAX_SRCS: usize = 4;
const CODE: [&str; 15] = [
    include_str!("sweep.rs"),
    include_str!("scan.rs"),
    include_str!("carve.rs"),
    include_str!("cubin.rs"),
    include_str!("inflate.rs"),
    include_str!("lib.rs"),
    include_str!("mesh.rs"),
    include_str!("sarc.rs"),
    include_str!("zst.rs"),
    include_str!("source.rs"),
    include_str!("error.rs"),
    include_str!("maxwell.rs"),
    include_str!("xfb.rs"),
    include_str!("yaz0.rs"),
    include_str!("unity.rs"),
];

fn salt(packages: bool, package: Option<usize>, arch: Arch) -> String {
    let mut s = format!("v{CACHE_VERSION}\u{1}{packages}\u{1}{package:?}\u{1}{arch:?}");
    // What the Maxwell carve appends to a program with a BRX comes from the lowering crate, not these sources.
    s.push_str(&format!("\u{1}bank{}", relift_gpu_sm53::lower::BANK_WINDOW));
    for c in CODE {
        s.push('\u{1}');
        s.push_str(&sha256_hex(c.as_bytes()));
    }
    sha256_hex(s.as_bytes())
}

/// Which GPU's programs a scan looks for.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Arch {
    /// SM86 (Ampere, Switch 2): carved by their `BRA self` terminator.
    #[default]
    Sm86,
    /// SM53 (Maxwell, Switch 1): found by their NVN code header, in every
    /// file of the input (see [`crate::maxwell`]).
    Sm53,
}

/// How to run a scan.
#[derive(Clone, Debug, Default)]
pub struct Options {
    /// The GPU whose programs to find.
    pub arch: Arch,
    /// Worker threads; 0 for the `relift-proc` setting.
    pub jobs: usize,
    /// Where results are cached; no caching when `None`.
    pub cache: Option<PathBuf>,
    /// Only scan this package of a NUP.
    pub package: Option<usize>,
}

/// One unique program.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Program {
    /// Graphics or compute.
    pub kind: Kind,
    /// The SPH stage (1 VS, 2 TCS, 3 TES, 4 GS, 5 PS), 0 for compute.
    pub stage: u8,
    /// The SPH size inside the program (0x80 or more for SM86 graphics,
    /// 0x50 for SM53 graphics).
    pub sph: usize,
    /// The size in bytes.
    pub size: usize,
    /// How many times it was found.
    pub n: u64,
    /// Up to four places it was found.
    pub srcs: Vec<String>,
}

/// What went wrong, in summary.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ErrorSummary {
    /// How many times.
    pub count: u64,
    /// A few places it happened.
    pub examples: Vec<String>,
}

/// Counters of one scan.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Stats {
    /// Files the source listed.
    pub files: u64,
    /// Jobs run or restored.
    pub jobs: u64,
    /// Jobs restored from the cache.
    pub hits: u64,
    /// Seconds the scan took.
    pub millis: u64,
}

/// The result of a scan.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Unique programs by SHA-256 (hex).
    pub programs: BTreeMap<String, Program>,
    /// What containers were seen, and how often.
    pub containers: BTreeMap<String, u64>,
    /// Errors by message.
    pub errors: BTreeMap<String, ErrorSummary>,
    /// Task and mesh pipelines of BNSH archives, unique (see [`crate::mesh`]).
    pub meshes: Vec<Value>,
    /// Transform feedback layouts, unique: [`crate::xfb::layout`] with the
    /// program's SHA-256 (hex) as `"program"`.
    pub xfb: Vec<Value>,
    /// CUDA kernels, unique: `{"name", "program", "shared", "externs"}`
    /// each, the kernel's symbol, its program's SHA-256 (hex), its static
    /// shared bytes (see [`crate::cubin::Kernel::shared_bytes`]) and the
    /// constant bank words that hold driver functions' addresses, as
    /// `[bank, byte offset, symbol]` (see [`crate::cubin::Extern`]).
    pub kernels: Vec<Value>,
    /// Counters.
    pub stats: Stats,
}

impl Report {
    /// The task and mesh pipelines, as `meshes.json` holds them.
    pub fn meshes_json(&self) -> Value {
        Value::Array(self.meshes.clone())
    }

    /// The transform feedback layouts, as `xfb.json` holds them.
    pub fn xfb_json(&self) -> Value {
        Value::Array(self.xfb.clone())
    }

    /// The CUDA kernels, as `kernels.json` holds them.
    pub fn kernels_json(&self) -> Value {
        Value::Array(self.kernels.clone())
    }

    /// The manifest: per program SHA-256 its kind, stage, sizes, count and
    /// up to four sources.
    pub fn manifest_json(&self) -> Value {
        let mut m = serde_json::Map::new();
        for (sha, p) in &self.programs {
            m.insert(
                sha.clone(),
                json!({"kind": p.kind.name(), "stage": p.stage, "sph": p.sph, "size": p.size, "n": p.n, "srcs": p.srcs}),
            );
        }
        Value::Object(m)
    }

    /// The summary: counts, containers seen, errors and timing.
    pub fn summary_json(&self) -> Value {
        let count = |f: &dyn Fn(&Program) -> bool| self.programs.values().filter(|p| f(p)).count();
        let stages: Vec<usize> = (1..=5)
            .map(|s| count(&|p| p.kind == Kind::Graphics && p.stage == s))
            .collect();
        let errors: serde_json::Map<String, Value> = self
            .errors
            .iter()
            .map(|(k, v)| (k.clone(), json!({"count": v.count, "examples": v.examples})))
            .collect();
        json!({
            "unique": self.programs.len(),
            "graphics": count(&|p| p.kind == Kind::Graphics),
            "compute": count(&|p| p.kind == Kind::Compute),
            "stages": {"vs": stages[0], "tcs": stages[1], "tes": stages[2], "gs": stages[3], "ps": stages[4]},
            "containers": self.containers,
            "errors": errors,
            "files": self.stats.files,
            "jobs": self.stats.jobs,
            "cache_hits": self.stats.hits,
            "millis": self.stats.millis,
        })
    }
}

#[derive(Default)]
struct Out {
    programs: BTreeMap<String, Program>,
    containers: BTreeMap<String, u64>,
    errors: Vec<(String, String)>,
    meshes: Vec<Value>,
    xfb: Vec<Value>,
    kernels: Vec<Value>,
}

impl Out {
    fn container(&mut self, name: &str, n: u64) {
        if n > 0 {
            *self.containers.entry(name.to_string()).or_default() += n;
        }
    }

    fn merge(&mut self, o: Out) {
        for (sha, p) in o.programs {
            match self.programs.get_mut(&sha) {
                Some(have) => {
                    have.n += p.n;
                    for s in p.srcs {
                        if have.srcs.len() < MAX_SRCS {
                            have.srcs.push(s);
                        }
                    }
                }
                None => {
                    self.programs.insert(sha, p);
                }
            }
        }
        for (k, n) in o.containers {
            *self.containers.entry(k).or_default() += n;
        }
        self.errors.extend(o.errors);
        self.meshes.extend(o.meshes);
        self.xfb.extend(o.xfb);
        self.kernels.extend(o.kernels);
    }

    fn error(&mut self, msg: String, at: &str) {
        self.errors.push((msg, at.to_string()));
    }

    fn to_json(&self) -> Value {
        let programs: Vec<Value> = self
            .programs
            .iter()
            .map(|(sha, p)| json!([sha, p.kind.name(), p.stage, p.sph, p.size, p.n, p.srcs]))
            .collect();
        json!({"v": CACHE_VERSION, "programs": programs, "containers": self.containers, "errors": self.errors, "meshes": self.meshes, "xfb": self.xfb, "kernels": self.kernels})
    }

    fn from_json(v: &Value) -> Option<Out> {
        if v.get("v")?.as_u64()? != u64::from(CACHE_VERSION) {
            return None;
        }
        let mut out = Out::default();
        for p in v.get("programs")?.as_array()? {
            let p = p.as_array()?;
            let srcs = p
                .get(6)?
                .as_array()?
                .iter()
                .map(|s| s.as_str().map(str::to_string))
                .collect::<Option<Vec<_>>>()?;
            out.programs.insert(
                p.first()?.as_str()?.to_string(),
                Program {
                    kind: Kind::from_name(p.get(1)?.as_str()?)?,
                    stage: u8::try_from(p.get(2)?.as_u64()?).ok()?,
                    sph: usize::try_from(p.get(3)?.as_u64()?).ok()?,
                    size: usize::try_from(p.get(4)?.as_u64()?).ok()?,
                    n: p.get(5)?.as_u64()?,
                    srcs,
                },
            );
        }
        for (k, n) in v.get("containers")?.as_object()? {
            out.containers.insert(k.clone(), n.as_u64()?);
        }
        for e in v.get("errors")?.as_array()? {
            let e = e.as_array()?;
            out.errors.push((
                e.first()?.as_str()?.to_string(),
                e.get(1)?.as_str()?.to_string(),
            ));
        }
        out.meshes = v.get("meshes")?.as_array()?.clone();
        out.xfb = v.get("xfb")?.as_array()?.clone();
        out.kernels = v.get("kernels")?.as_array()?.clone();
        Some(out)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Class {
    Nso,
    Container,
    Skip,
}

/// A file is an NSO by its place and name (`exefs`, `*.nso`, the module
/// names of a program); everything else is searched by its content.
fn classify(path: &str) -> Class {
    let (dir, name) = path.rsplit_once('/').unwrap_or(("", path));
    let parent = dir.rsplit('/').next().unwrap_or("");
    let lower = name.to_ascii_lowercase();
    let ext = lower.rsplit_once('.').map(|x| x.1);
    if ext == Some("npdm") {
        return Class::Skip;
    }
    let nso_name = ext.is_none()
        && (matches!(lower.as_str(), "main" | "rtld" | "sdk") || lower.starts_with("subsdk"));
    if ext == Some("nso") || parent == "exefs" || nso_name {
        Class::Nso
    } else {
        Class::Container
    }
}

struct Ctx<'a> {
    arch: Arch,
    source: &'a dyn Source,
    dicts: zst::Dicts,
    out_dir: &'a Path,
    cache: Option<&'a Path>,
    claimed: Mutex<HashSet<String>>,
    hits: AtomicU64,
    packages: bool,
    salt: String,
}

impl Ctx<'_> {
    fn bin_path(&self, sha: &str) -> PathBuf {
        self.out_dir.join(format!("{sha}.bin"))
    }

    fn store(&self, sha: &str, bytes: &[u8]) -> Result<()> {
        let first = self
            .claimed
            .lock()
            .map_err(|_| Error::Format("scan lock poisoned".into()))?
            .insert(sha.to_string());
        let path = self.bin_path(sha);
        if first && !path.exists() {
            relift_cache::write_if_changed(&path, bytes)?;
        }
        Ok(())
    }

    fn cache_path(&self, key: &str) -> Option<PathBuf> {
        self.cache
            .map(|c| c.join("jobs").join(&key[..2]).join(format!("{key}.json")))
    }

    fn lookup(&self, key: &str) -> Option<Out> {
        let bytes = std::fs::read(self.cache_path(key)?).ok()?;
        let out = Out::from_json(&serde_json::from_slice(&bytes).ok()?)?;
        if out.programs.keys().all(|s| self.bin_path(s).exists()) {
            self.hits.fetch_add(1, Ordering::Relaxed);
            return Some(out);
        }
        None
    }

    fn save(&self, key: &str, out: &Out) -> Result<()> {
        let Some(path) = self.cache_path(key) else {
            return Ok(());
        };
        if let Some(dir) = path.parent() {
            std::fs::create_dir_all(dir)?;
        }
        let bytes = serde_json::to_vec(&out.to_json())
            .map_err(|e| Error::Format(format!("cache record: {e}")))?;
        relift_cache::write_if_changed(&path, &bytes)?;
        Ok(())
    }

    fn leaf(&self, out: &mut Out, name: &str, b: &[u8]) -> Result<()> {
        if self.arch == Arch::Sm53 {
            return self.leaf_maxwell(out, name, b, 0);
        }
        if b.starts_with(b"FSHA") {
            out.container("bfsha", 1);
        } else if b.starts_with(b"BAHS") {
            out.container("bahs", 1);
        } else if b.get(0x10..0x14) == Some(&carve::PROGRAM_MAGIC) {
            out.container("sead-bin", 1);
        }
        let bnsh = find_all(b, b"BNSH").count() as u64;
        out.container("bnsh", bnsh);
        if bnsh > 0 {
            out.meshes.extend(crate::mesh::pipelines(b));
        }
        if b.starts_with(b"BAHS") {
            out.meshes.extend(crate::mesh::bahs_pipelines(b));
        }
        let cubins = cubin::find(b);
        out.container("fatbin", cubins.fatbins);
        out.container("cubin", cubins.cubins.len() as u64);
        for (e, at) in &cubins.errors {
            out.error(format!("cubin: {e}"), &format!("{name}@{at}"));
        }
        for c in &cubins.cubins {
            if !cubin::SMS.contains(&c.sm) {
                out.container(&format!("cubin-sm{}", c.sm), 1);
            }
            for k in &c.kernels {
                let src = format!("{name}@{}:{}", c.at, k.name);
                for u in &k.unresolved {
                    out.error(format!("cubin: not linked into the kernel: {u}"), &src);
                }
                self.program(out, &src, &k.code, Kind::Compute, 0, 0)?;
                let externs: Vec<Value> = k
                    .externs
                    .iter()
                    .map(|e| json!([e.bank, e.offset, e.name]))
                    .collect();
                out.kernels.push(json!({"name": k.name, "program": sha256_hex(&k.code), "shared": k.shared_bytes, "externs": externs}));
            }
        }
        for f in carve::carve(b) {
            if cubins.covers(&(f.start..f.end)) {
                continue;
            }
            if f.cut {
                out.error(
                    format!(
                        "carve: a program is longer than {} lines; not written",
                        carve::MAX_LINES
                    ),
                    &format!("{name}@{:#x}", f.end),
                );
                continue;
            }
            let bytes = &b[f.start..f.end];
            if f.kind == Kind::Graphics
                && let Some(mut x) = crate::xfb::layout(b, f.start)
            {
                x["program"] = Value::String(crate::sha256_hex(bytes));
                out.xfb.push(x);
            }
            self.program(out, name, bytes, f.kind, f.stage(b), f.code - f.start)?;
        }
        Ok(())
    }

    /// The SM53 programs of `b`, and those of every zstd frame inside it
    /// (archives such as BEA hold their files as frames after a table; a
    /// frame magic that does not start a frame that decodes is counted as
    /// `zstd-embedded-undecodable`) and of every Unity Shader object's
    /// compressed blob ([`unity::shader_blobs`]).
    fn leaf_maxwell(&self, out: &mut Out, name: &str, b: &[u8], depth: u32) -> Result<()> {
        for k in find_all(b, &zst::FRAME_MAGIC).filter(|&k| k > 0) {
            match zst::decode(&b[k..], &self.dicts) {
                Ok(d) => {
                    out.container("zstd-embedded", 1);
                    if depth < MAX_DEPTH {
                        self.unwrap_plain(out, &format!("{name}@{k:#x}"), &d, depth + 1)?;
                    }
                }
                Err(_) => out.container("zstd-embedded-undecodable", 1),
            }
        }
        for (at, seg) in unity::shader_blobs(b) {
            out.container("unity-shader-blob", 1);
            if depth < MAX_DEPTH {
                self.unwrap_plain(out, &format!("{name}@{at:#x}"), &seg, depth + 1)?;
            }
        }
        let (found, errors) = crate::maxwell::carve(b);
        out.xfb.extend(crate::mesh::maxwell_feedback(b, &found));
        for (at, e) in errors {
            out.error(format!("maxwell: {e}"), &format!("{name}@{at:#x}"));
        }
        for f in found {
            let src = format!("{name}@{:#x}", f.at);
            self.program(out, &src, &f.bytes, f.kind, f.stage, f.sph)?;
        }
        Ok(())
    }

    fn program(
        &self,
        out: &mut Out,
        src: &str,
        bytes: &[u8],
        kind: Kind,
        stage: u8,
        sph: usize,
    ) -> Result<()> {
        let sha = sha256_hex(bytes);
        let p = out.programs.entry(sha.clone()).or_insert_with(|| Program {
            kind,
            stage,
            sph,
            size: bytes.len(),
            n: 0,
            srcs: Vec::new(),
        });
        p.n += 1;
        if p.srcs.len() < MAX_SRCS {
            p.srcs.push(src.to_string());
        }
        self.store(&sha, bytes)
    }

    fn unwrap(&self, out: &mut Out, name: &str, b: &[u8], depth: u32) -> Result<()> {
        if depth > MAX_DEPTH {
            return Ok(());
        }
        if b.starts_with(&zst::FRAME_MAGIC) {
            out.container("zstd", 1);
            return match zst::decode(b, &self.dicts) {
                Ok(d) => self.unwrap_plain(out, name, &d, depth),
                Err(e) => {
                    out.error(e.to_string(), name);
                    Ok(())
                }
            };
        }
        self.unwrap_plain(out, name, b, depth)
    }

    fn unwrap_plain(&self, out: &mut Out, name: &str, b: &[u8], depth: u32) -> Result<()> {
        if yaz0::is_yaz0(b) {
            out.container("yaz0", 1);
            return match yaz0::decode(b) {
                Ok(d) => self.unwrap(out, name, &d, depth + 1),
                Err(e) => {
                    out.error(e.to_string(), name);
                    Ok(())
                }
            };
        }
        if unity::is_bundle(b) {
            out.container("unityfs", 1);
            return match unity::data(b) {
                Ok(d) => self.leaf(out, name, &d),
                Err(e) => {
                    out.error(e.to_string(), name);
                    Ok(())
                }
            };
        }
        if sarc::is_sarc(b) {
            out.container("sarc", 1);
            match sarc::members(b) {
                Ok(ms) => {
                    for (n, m) in ms {
                        self.unwrap(out, &format!("{name}/{n}"), m, depth + 1)?;
                    }
                }
                Err(e) => out.error(e.to_string(), name),
            }
            return Ok(());
        }
        if self.arch == Arch::Sm53 {
            return self.leaf_maxwell(out, name, b, depth);
        }
        self.leaf(out, name, b)?;
        self.streams(out, name, b, depth)
    }

    /// The programs of the compressed streams inside `b`: zstd frames
    /// (with the game's dictionaries) and the zlib and gzip streams
    /// [`sweep`] finds, whose payloads are unwrapped in turn.
    fn streams(&self, out: &mut Out, name: &str, b: &[u8], depth: u32) -> Result<()> {
        if depth >= MAX_DEPTH {
            return Ok(());
        }
        for k in find_all(b, &zst::FRAME_MAGIC).filter(|&k| k > 0) {
            match zst::decode(&b[k..], &self.dicts) {
                Ok(d) => {
                    out.container("zstd-embedded", 1);
                    self.unwrap_plain(out, &format!("{name}@{k:#x}"), &d, depth + 1)?;
                }
                Err(_) => out.container("zstd-embedded-undecodable", 1),
            }
        }
        let spans = sweep::spans(b);
        out.container(
            "zlib-stream",
            spans.iter().filter(|s| !s.gzip).count() as u64,
        );
        out.container(
            "gzip-stream",
            spans.iter().filter(|s| s.gzip).count() as u64,
        );
        let chains = sweep::chains(&spans);
        let parts = relift_proc::workers::parallel(&chains, |c| {
            let mut o = Out::default();
            let p = sweep::payload(b, c);
            self.unwrap_plain(&mut o, &format!("{name}@{:#x}", c[0].at), &p, depth + 1)
                .map(|()| o)
        });
        for o in parts {
            out.merge(o?);
        }
        Ok(())
    }

    fn key(&self, parts: &[&str]) -> String {
        let mut s = self.salt.clone();
        for p in parts {
            s.push('\u{1}');
            s.push_str(p);
        }
        sha256_hex(s.as_bytes())
    }

    fn run_file(&self, f: &SourceFile, class: Class) -> Result<Out> {
        let id = self.source.identity(f)?;
        let key = self.key(&[
            "file",
            &f.pkg.to_string(),
            &f.path,
            &f.size.to_string(),
            &id,
            self.dicts.digest(),
            &format!("{class:?}"),
        ]);
        if let Some(o) = self.lookup(&key) {
            return Ok(o);
        }
        let out = self.scan_file(f, class)?;
        self.save(&key, &out)?;
        Ok(out)
    }

    fn scan_file(&self, f: &SourceFile, class: Class) -> Result<Out> {
        let mut out = Out::default();
        let label = f.label(self.packages);
        let bytes = self.source.read(f)?;
        if class == Class::Nso {
            out.container("nso", 1);
            match Nso::parse(&bytes) {
                Ok(n) => {
                    let image = n.flat_image();
                    self.leaf(&mut out, &label, &image)?;
                    self.streams(&mut out, &label, &image, 0)?;
                }
                Err(e) => out.error(format!("nso: {e}"), &label),
            }
        } else {
            self.unwrap(&mut out, &label, &bytes, 0)?;
        }
        Ok(out)
    }
}

fn load_dicts(source: &dyn Source, files: &[SourceFile]) -> Result<zst::Dicts> {
    let mut dicts = zst::Dicts::new();
    for f in files {
        let lower = f.path.to_ascii_lowercase();
        if lower.ends_with("zsdic.pack.zs") {
            let b = source.read(f)?;
            let b = if b.starts_with(&zst::FRAME_MAGIC) {
                zst::decode(&b, &zst::Dicts::new())?
            } else {
                b
            };
            if sarc::is_sarc(&b) {
                for (_, m) in sarc::members(&b)? {
                    dicts.add(m);
                }
            }
        } else if lower.ends_with(".zsdic") {
            dicts.add(&source.read(f)?);
        }
    }
    Ok(dicts)
}

/// Scan `source`: write every unique program to `out_dir` as `<sha>.bin`
/// and return the manifest and summary.
///
/// # Errors
///
/// The source cannot be listed or read, or a file cannot be written.
/// Malformed containers are not errors: they land in
/// [`Report::errors`].
pub fn scan(source: &dyn Source, out_dir: &Path, opts: &Options) -> Result<Report> {
    let started = Instant::now();
    std::fs::create_dir_all(out_dir)?;
    if opts.jobs > 0 {
        relift_proc::workers::set_jobs(u32::try_from(opts.jobs).unwrap_or(u32::MAX));
    }
    let mut files = source.files()?;
    if let Some(p) = opts.package {
        files.retain(|f| f.pkg == p);
        if files.is_empty() {
            return Err(Error::Format(format!(
                "no files of package {p} in the input"
            )));
        }
    }
    let dicts = load_dicts(source, &files)?;
    let cx = Ctx {
        arch: opts.arch,
        source,
        dicts,
        out_dir,
        cache: opts.cache.as_deref(),
        claimed: Mutex::new(HashSet::new()),
        hits: AtomicU64::new(0),
        packages: source.has_packages(),
        salt: salt(source.has_packages(), opts.package, opts.arch),
    };
    let mut jobs: Vec<(SourceFile, Class)> = Vec::new();
    for f in &files {
        match classify(&f.path) {
            Class::Skip => {}
            c => jobs.push((f.clone(), c)),
        }
    }
    jobs.sort_by(|a, b| (a.0.pkg, &a.0.path).cmp(&(b.0.pkg, &b.0.path)));
    let results = relift_proc::workers::parallel(&jobs, |(f, c)| cx.run_file(f, *c));
    let mut report = Report::default();
    let add_error = |report: &mut Report, msg: String, at: String| {
        let e = report.errors.entry(msg).or_default();
        e.count += 1;
        if e.examples.len() < MAX_SRCS {
            e.examples.push(at);
        }
    };
    for ((file, _), r) in jobs.iter().zip(results) {
        let out = match r {
            Ok(o) => o,
            Err(Error::Io(e)) => return Err(Error::Io(e)),
            Err(e) => {
                add_error(&mut report, e.to_string(), file.path.clone());
                continue;
            }
        };
        for (sha, p) in out.programs {
            match report.programs.get_mut(&sha) {
                Some(have) => {
                    have.n += p.n;
                    for s in p.srcs {
                        if have.srcs.len() < MAX_SRCS {
                            have.srcs.push(s);
                        }
                    }
                }
                None => {
                    report.programs.insert(sha, p);
                }
            }
        }
        for (k, n) in out.containers {
            *report.containers.entry(k).or_default() += n;
        }
        report.meshes.extend(out.meshes);
        report.xfb.extend(out.xfb);
        report.kernels.extend(out.kernels);
        for (msg, at) in out.errors {
            add_error(&mut report, msg, at);
        }
    }
    report.meshes.sort_by_key(Value::to_string);
    report.meshes.dedup();
    report.xfb.sort_by_key(Value::to_string);
    report.xfb.dedup();
    report.kernels.sort_by_key(Value::to_string);
    report.kernels.dedup();
    report.stats = Stats {
        files: files.len() as u64,
        jobs: jobs.len() as u64,
        hits: cx.hits.load(Ordering::Relaxed),
        millis: u64::try_from(started.elapsed().as_millis()).unwrap_or(u64::MAX),
    };
    Ok(report)
}

#[cfg(test)]
mod salt_tests {
    use super::*;

    #[test]
    fn the_cache_salt_depends_on_scan_inputs_and_the_bank_window() {
        let a = salt(false, None, Arch::Sm53);
        assert_eq!(a, salt(false, None, Arch::Sm53));
        let mut s = format!("v{CACHE_VERSION}\u{1}false\u{1}None\u{1}Sm53");
        let bank_offset = s.len();
        for c in CODE {
            s.push('\u{1}');
            s.push_str(&sha256_hex(c.as_bytes()));
        }
        assert_ne!(
            a,
            sha256_hex(s.as_bytes()),
            "the salt without the window equals the real one"
        );
        s.insert_str(
            bank_offset,
            &format!("\u{1}bank{}", relift_gpu_sm53::lower::BANK_WINDOW),
        );
        assert_eq!(a, sha256_hex(s.as_bytes()));
    }
}
