//! `relift mods check` and `relift mods verify`: the checks of a game repo's
//! bundled mods, split by what they need.
//!
//! `check` needs no game data, so it runs on any machine and in hosted CI:
//! `relift.toml` and every mod manifest parse and validate, each mod's C
//! compiles against relift's mod headers for the game's CPU, every
//! `relift_setting_*` read names a declared setting of the type read and
//! every declared setting is read, hooks and `RL_ADDR` name pinned modules,
//! patches name pinned build ids, and the site lock (`mods.lock`) lists
//! exactly the hook and patch sites the mods have. GB and DS projects have
//! no Switch pins or lock. DS instructions need halfword alignment; GB
//! instructions can start at any ROM byte. Placement requires a build.
//!
//! `verify` needs the player's own dump: it imports it (refused when it is
//! not the pinned game), checks each site's fingerprint in the lock against
//! the dump's bytes, and builds the project, which checks every hook lands on
//! an instruction of a function the analysis found. `--update` writes the
//! fingerprints instead of checking them. GB verifies the cartridge and
//! hook offsets instead of Switch site fingerprints.
//!
//! A fingerprint is the SHA-256 of the module's bytes from
//! [`WINDOW`] bytes before a site to [`WINDOW`] bytes after it (clipped to
//! the module): the lock never holds the game's bytes, and a window of at
//! least nine instructions cannot be recovered from its hash.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use std::path::{Path, PathBuf};
use std::process::Stdio;

use relift_progress::{Line, Paint};

use super::bundled::{self, Bundled};
use super::{NSO_HEADER, hooks};
use crate::game_settings;
use crate::import::BoxError;
use crate::settings::Settings;
use crate::ui::Ui;

/// The site lock's file name, beside `relift.toml`.
pub const LOCK: &str = "mods.lock";

/// The bytes a fingerprint covers on each side of a site.
pub const WINDOW: u64 = 16;

/// The lock format's version.
const LOCK_VERSION: i64 = 1;

/// A module `relift.toml` pins.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Pinned {
    /// Its name (`main`, `sdk`, ...).
    pub name: String,
    /// Its build id, 64 hex digits.
    pub build_id: String,
}

impl Pinned {
    fn id(&self) -> Option<[u8; 32]> {
        let s = self.build_id.as_bytes();
        let mut out = [0u8; 32];
        if s.len() > 64 || !s.len().is_multiple_of(2) {
            return None;
        }
        for (k, pair) in s.chunks(2).enumerate() {
            out[k] = u8::from_str_radix(std::str::from_utf8(pair).ok()?, 16).ok()?;
        }
        Some(out)
    }
}

/// A game repo read without its game: the parsed `relift.toml`, its
/// settings, pinned modules and bundled mods.
pub struct Project {
    /// The game's guest (`switch`, ...).
    pub guest: String,
    /// The pinned modules.
    pub modules: Vec<Pinned>,
    /// The game settings and the bundled mods' own `mod.<name>` settings.
    pub settings: Vec<relift_info::Setting>,
    /// The settings `relift.toml` declares (without the mods' switches).
    pub declared: Vec<String>,
    /// The bundled mods.
    pub bundled: Vec<Bundled>,
}

impl Project {
    fn cartridge_hooks(&self) -> bool {
        matches!(self.guest.as_str(), "gb" | "nds")
    }
}

/// One place a mod changes: a hook, or a patch's written range.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Site {
    /// The mod.
    pub mod_name: String,
    /// `hook`, `entry`, `return` or `patch`.
    pub kind: &'static str,
    /// The module.
    pub module: String,
    /// The first byte, as a module offset.
    pub start: u64,
    /// One past the last byte.
    pub end: u64,
    /// Where it is declared, for messages (`mods/x.c:12`, `mods/x.pchtxt`).
    pub at: String,
}

impl Site {
    /// The site as the lock names it: `main+0xafe1bc` for a hook,
    /// `main+0x10..0x14` for a patch.
    pub fn place(&self) -> String {
        if self.kind == "patch" {
            format!("{}+{:#x}..{:#x}", self.module, self.start, self.end)
        } else {
            format!("{}+{:#x}", self.module, self.start)
        }
    }

    fn key(&self) -> (String, String, String) {
        (self.mod_name.clone(), self.kind.to_string(), self.place())
    }

    /// The fingerprint of the site in `image`: SHA-256 of
    /// `image[start - WINDOW .. end + WINDOW]`, clipped to the image.
    ///
    /// # Errors
    ///
    /// The site lies past the image's end.
    pub fn fingerprint(&self, image: &[u8]) -> Result<String, String> {
        let len = image.len() as u64;
        if self.end > len || self.start >= self.end {
            return Err(format!(
                "{}: {} {} lies past the end of {} ({len:#x} bytes)",
                self.at,
                self.kind,
                self.place(),
                self.module
            ));
        }
        let (s, e) = (
            self.start.saturating_sub(WINDOW),
            (self.end + WINDOW).min(len),
        );
        Ok(
            relift_switch_formats::sha256(&image[s as usize..e as usize])
                .iter()
                .map(|b| format!("{b:02x}"))
                .collect(),
        )
    }
}

/// One entry of the lock.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LockSite {
    /// The mod.
    pub mod_name: String,
    /// The site's kind.
    pub kind: String,
    /// The site ([`Site::place`]).
    pub at: String,
    /// The fingerprint.
    pub sha256: String,
}

/// The site lock: each pinned module's build id and each site's
/// fingerprint.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Lock {
    /// Module name to build id, as `relift.toml` pinned them when written.
    pub modules: BTreeMap<String, String>,
    /// The sites.
    pub sites: Vec<LockSite>,
}

impl Lock {
    /// Parses a lock.
    ///
    /// # Errors
    ///
    /// The text is not a lock of this version.
    pub fn parse(text: &str) -> Result<Lock, String> {
        let t: toml::Table = toml::from_str(text).map_err(|e| format!("{LOCK}: {e}"))?;
        match t.get("version").and_then(toml::Value::as_integer) {
            Some(LOCK_VERSION) => {}
            v => {
                return Err(format!(
                    "{LOCK}: version {v:?} is not {LOCK_VERSION}; write it again with relift mods verify --update"
                ));
            }
        }
        let mut lock = Lock::default();
        if let Some(m) = t.get("modules") {
            let m = m
                .as_table()
                .ok_or(format!("{LOCK}: modules is not a table"))?;
            for (k, v) in m {
                let id = v
                    .as_str()
                    .ok_or(format!("{LOCK}: modules.{k} is not a string"))?;
                lock.modules.insert(k.clone(), id.to_string());
            }
        }
        for (n, s) in t
            .get("site")
            .and_then(toml::Value::as_array)
            .map(Vec::as_slice)
            .unwrap_or_default()
            .iter()
            .enumerate()
        {
            let f = |k: &str| {
                s.get(k)
                    .and_then(toml::Value::as_str)
                    .map(String::from)
                    .ok_or(format!("{LOCK}: site {} has no {k}", n + 1))
            };
            let sha = f("sha256")?;
            if sha.len() != 64 || !sha.bytes().all(|b| b.is_ascii_hexdigit()) {
                return Err(format!(
                    "{LOCK}: site {} sha256 is not 64 hex digits",
                    n + 1
                ));
            }
            lock.sites.push(LockSite {
                mod_name: f("mod")?,
                kind: f("kind")?,
                at: f("at")?,
                sha256: sha,
            });
        }
        Ok(lock)
    }

    /// The lock's text.
    pub fn text(&self) -> String {
        let mut t = String::from(
            "# Fingerprints of the game bytes at each hook and patch site of the bundled mods: SHA-256 of the bytes\n# from 16 before to 16 after the site, never the bytes. Written by `relift mods verify --game <dump> --update`;\n# `relift mods verify` checks them against a dump, `relift mods check` that they cover every site.\n",
        );
        let _ = writeln!(t, "version = {LOCK_VERSION}\n\n[modules]");
        for (k, v) in &self.modules {
            let _ = writeln!(t, "{k} = {v:?}");
        }
        for s in &self.sites {
            let _ = write!(
                t,
                "\n[[site]]\nmod = {:?}\nkind = {:?}\nat = {:?}\nsha256 = {:?}\n",
                s.mod_name, s.kind, s.at, s.sha256
            );
        }
        t
    }
}

fn pinned(game: &toml::Table) -> Result<Vec<Pinned>, String> {
    let mut out = Vec::new();
    for m in game
        .get("game")
        .and_then(|g| g.get("module"))
        .and_then(toml::Value::as_array)
        .map(Vec::as_slice)
        .unwrap_or_default()
    {
        let f = |k: &str| m.get(k).and_then(toml::Value::as_str).unwrap_or_default();
        let p = Pinned {
            name: f("name").to_string(),
            build_id: f("build_id").to_ascii_lowercase(),
        };
        if p.name.is_empty() || p.id().is_none() {
            return Err(format!(
                "relift.toml: a [[game.module]] needs a name and a build_id of up to 64 hex digits (got {:?}, {:?})",
                p.name, p.build_id
            ));
        }
        out.push(p);
    }
    Ok(out)
}

/// Reads the game repo in `dir` without its game data.
///
/// # Errors
///
/// `relift.toml`, a setting or a mod does not read or validate.
pub fn load(dir: &Path) -> Result<Project, BoxError> {
    let manifest = dir.join(crate::projectfile::FILE);
    let text =
        std::fs::read_to_string(&manifest).map_err(|e| format!("{}: {e}", manifest.display()))?;
    let game: toml::Table =
        toml::from_str(&text).map_err(|e| format!("{}: {e}", manifest.display()))?;
    let g = game.get("game").and_then(toml::Value::as_table);
    let guest = g
        .and_then(|g| g.get("guest"))
        .and_then(toml::Value::as_str)
        .unwrap_or("switch")
        .to_string();
    let title_id = g
        .and_then(|g| g.get("title_id"))
        .and_then(toml::Value::as_str)
        .unwrap_or_default();
    let modules = pinned(&game)?;
    let declared = game_settings::read(&manifest)?;
    let bundled = match guest.as_str() {
        "gb" => super::guest::GuestMods::read(&game, dir, super::cpus::SM83, &["rom"])?.bundled,
        "nds" => bundled::read_for(&game, dir, title_id, &super::cpus::ARM32)?,
        _ => bundled::read(&game, dir, title_id)?,
    };
    let mut settings = declared.clone();
    settings.extend(super::info_section(&[], &bundled).1);
    Ok(Project {
        guest,
        modules,
        settings,
        declared: declared.into_iter().map(|s| s.key).collect(),
        bundled,
    })
}

/// List bundled mods without running any mod code or changing the project.
///
/// # Errors
///
/// The manifest or a mod cannot be read.
pub fn list(json: bool) -> Result<(), BoxError> {
    let p = load(Path::new("."))?;
    if json {
        let bundled: Vec<_> = p
            .bundled
            .iter()
            .map(|m| {
                serde_json::json!({
                    "name": m.name, "label": m.label, "description": m.description,
                    "key": m.key(), "hash": m.hash, "after": m.after, "exclusive": m.exclusive,
                    "requires": m.requires, "hidden": m.hidden,
                })
            })
            .collect();
        println!(
            "{}",
            serde_json::json!({"guest": p.guest, "bundled": bundled, "settings": p.settings})
        );
    } else {
        for m in p.bundled {
            println!("{}  {}", m.name, m.label);
        }
    }
    Ok(())
}

/// The settings a mod owns (`mod = "<name>"`) and names as a string in its
/// source: read by key at run time, such as from a table of keys
/// (`rl_setting_int(item->key)`), which [`game_settings::reads_in`] cannot
/// follow.
fn owned_by_name(settings: &[relift_info::Setting], name: &str, source: &str) -> Vec<String> {
    settings
        .iter()
        .filter(|s| s.ui.owner == name && source.contains(&format!("\"{}\"", s.key)))
        .map(|s| s.key.clone())
        .collect()
}

/// Whether `key` is an action that opens a page of the settings screen: a
/// row of the screen's own, which no mod has to read.
fn opens_a_page(settings: &[relift_info::Setting], key: &str) -> bool {
    settings.iter().any(|s| {
        s.key == key && matches!(&s.kind, relift_info::SettingKind::Action { opens, .. } if !opens.is_empty())
    })
}

/// The hook and patch sites of the project's mods, in declared order.
///
/// # Errors
///
/// A patch is for no pinned module, or writes into the NSO header.
pub fn sites(p: &Project) -> Result<Vec<Site>, String> {
    let mut out = Vec::new();
    for b in &p.bundled {
        let mut patched: BTreeMap<String, (String, Vec<std::ops::Range<u64>>)> = BTreeMap::new();
        for patch in &b.patches {
            let Some(m) = p
                .modules
                .iter()
                .find(|m| m.id().is_some_and(|id| patch.matches(&id)))
            else {
                continue;
            };
            let e = patched
                .entry(m.name.clone())
                .or_insert_with(|| (patch.file.clone(), Vec::new()));
            for r in &patch.records {
                let start = r.offset.checked_sub(NSO_HEADER).ok_or_else(|| {
                    format!(
                        "mods.bundled {}: {}: a write at {:#x} lies in the NSO header",
                        b.name, patch.file, r.offset
                    )
                })?;
                e.1.push(start..start + r.bytes.len() as u64);
            }
        }
        for (module, (file, ranges)) in patched {
            for r in relift_patch::merge(ranges) {
                out.push(Site {
                    mod_name: b.name.clone(),
                    kind: "patch",
                    module: module.clone(),
                    start: r.start,
                    end: r.end,
                    at: format!("mods.bundled {}: {file}", b.name),
                });
            }
        }
        if let Some(s) = &b.source {
            for h in &s.scanned.hooks {
                out.push(Site {
                    mod_name: b.name.clone(),
                    kind: match h.kind {
                        hooks::Kind::At => "hook",
                        hooks::Kind::Entry => "entry",
                        hooks::Kind::Return => "return",
                    },
                    module: h.module.clone(),
                    start: h.offset,
                    end: h.offset + 4,
                    at: format!("mods.bundled {}: {}:{}", b.name, s.file, h.line),
                });
            }
        }
    }
    Ok(out)
}

fn nds_module(name: &str) -> bool {
    matches!(name, "arm9" | "arm7")
        || name
            .strip_prefix("ov")
            .or_else(|| name.strip_prefix("arm7_ov"))
            .is_some_and(|id| id.parse::<u32>().is_ok_and(|n| n.to_string() == id))
}

/// The checks that need no game data, each problem as one message.
///
/// `lock` is the lock's text (`None` when there is none); with `compile`,
/// each mod's C is compiled with `cc` against the runtime at `runtime`.
pub fn offline(
    dir: &Path,
    p: &Project,
    lock: Option<&str>,
    compile: Option<(&[String], &Path)>,
) -> Vec<String> {
    let mut errors = Vec::new();
    let nds = p.guest == "nds";
    if !p.cartridge_hooks() && p.guest != "switch" && p.bundled.iter().any(|b| b.source.is_some()) {
        errors.push(format!(
            "relift.toml: mod sources hook A64 code, which the {} guest does not have",
            p.guest
        ));
    }
    let names: Vec<&str> = p.modules.iter().map(|m| m.name.as_str()).collect();
    let relift = crate::guest_settings::settings_for(&p.guest).unwrap_or_default();
    let mut read: BTreeSet<String> = BTreeSet::new();
    for b in &p.bundled {
        if p.cartridge_hooks() && !b.patches.is_empty() {
            errors.push(format!(
                "mods.bundled {}: a bundled patch is for Switch games",
                b.name
            ));
        } else if !b.patches.is_empty()
            && !b.patches.iter().any(|patch| {
                p.modules
                    .iter()
                    .any(|m| m.id().is_some_and(|id| patch.matches(&id)))
            })
        {
            errors.push(format!(
                "mods.bundled {}: its patches are for build id {}, which relift.toml does not pin",
                b.name,
                b.patches
                    .iter()
                    .map(|x| x.build_id.as_str())
                    .collect::<BTreeSet<_>>()
                    .into_iter()
                    .collect::<Vec<_>>()
                    .join(", ")
            ));
        }
        for s in b.units() {
            for h in &s.scanned.hooks {
                // GuestMods::read already validated the GB module and its RL_ADDR uses.
                if p.guest == "gb" {
                    continue;
                }
                if nds {
                    if !nds_module(&h.module) {
                        errors.push(format!(
                            "mods.bundled {}: {}:{}: {} names module {}, not a Nintendo DS module",
                            b.name,
                            s.file,
                            h.line,
                            h.kind.macro_name(),
                            h.module
                        ));
                    }
                    if h.offset % 2 != 0 {
                        errors.push(format!("mods.bundled {}: {}:{}: {} at {}+{:#x} is not aligned to an ARM or Thumb instruction", b.name, s.file, h.line, h.kind.macro_name(), h.module, h.offset));
                    }
                    continue;
                }
                if !names.contains(&h.module.as_str()) {
                    errors.push(format!(
                    "mods.bundled {}: {}:{}: {} names module {}, which relift.toml does not pin (it pins {})",
                    b.name,
                    s.file,
                    h.line,
                    h.kind.macro_name(),
                    h.module,
                    names.join(", ")
                ));
                }
                if h.offset % 4 != 0 {
                    errors.push(format!(
                        "mods.bundled {}: {}:{}: {} at {}+{:#x} is not on a 4-byte A64 instruction",
                        b.name,
                        s.file,
                        h.line,
                        h.kind.macro_name(),
                        h.module,
                        h.offset
                    ));
                }
            }
            for a in &s.scanned.addrs {
                if nds {
                    if !nds_module(&a.module) {
                        errors.push(format!("mods.bundled {}: {}:{}: RL_ADDR names module {}, not a Nintendo DS module", b.name, s.file, a.line, a.module));
                    }
                } else if p.guest != "gb" && !names.contains(&a.module.as_str()) {
                    errors.push(format!(
                    "mods.bundled {}: {}:{}: RL_ADDR names module {}, which relift.toml does not pin",
                    b.name, s.file, a.line, a.module
                ));
                }
            }
            errors.extend(
                game_settings::check_source_with(&s.file, &s.text, &p.settings, &relift)
                    .into_iter()
                    .map(|e| format!("mods.bundled {}: {e}", b.name)),
            );
            read.extend(
                game_settings::reads_in(&s.text)
                    .into_iter()
                    .filter_map(|r| r.key),
            );
            read.extend(owned_by_name(&p.settings, &b.name, &s.text));
        }
    }
    let overrides = dir.join("overrides");
    if let Err(e) = game_settings::check_dir(&overrides, &p.settings) {
        errors.push(e.to_string());
    }
    let mut files = Vec::new();
    if game_settings::sources_under(&overrides, &mut files).is_ok() {
        for f in files {
            if let Ok(src) = std::fs::read_to_string(&f) {
                read.extend(
                    game_settings::reads_in(&src)
                        .into_iter()
                        .filter_map(|r| r.key),
                );
            }
        }
    }
    for k in &p.declared {
        if !read.contains(k) && !opens_a_page(&p.settings, k) {
            errors.push(format!(
                "relift.toml: setting {k} is declared but no mod or override reads it; remove it or read it with relift_setting_*(\"{k}\")"
            ));
        }
    }
    if !p.cartridge_hooks() {
        match sites(p) {
            Err(e) => errors.push(e),
            Ok(sites) => errors.extend(check_lock(p, &sites, lock)),
        }
    }
    if let Some((cc, runtime)) = compile {
        for (k, b) in p.bundled.iter().enumerate() {
            for s in b.units() {
                if let Err(e) = compile_source(cc, runtime, k, p, s) {
                    errors.push(format!(
                        "mods.bundled {}: {} does not compile:\n{e}",
                        b.name, s.file
                    ));
                }
            }
        }
    }
    errors
}

/// Whether `lock` (its text) lists exactly `sites` for the pinned modules.
fn check_lock(p: &Project, sites: &[Site], lock: Option<&str>) -> Vec<String> {
    if sites.is_empty() && lock.is_none() {
        return Vec::new();
    }
    let Some(text) = lock else {
        return vec![format!(
            "{LOCK} is missing: write it with relift mods verify --game <dump> --update and commit it"
        )];
    };
    let lock = match Lock::parse(text) {
        Ok(l) => l,
        Err(e) => return vec![e],
    };
    let mut errors = Vec::new();
    let used: BTreeSet<&str> = sites.iter().map(|s| s.module.as_str()).collect();
    for m in p.modules.iter().filter(|m| used.contains(m.name.as_str())) {
        match lock.modules.get(&m.name) {
            Some(id) if id.eq_ignore_ascii_case(&m.build_id) => {}
            Some(id) => errors.push(format!(
                "{LOCK}: its fingerprints are for {} build {id}, relift.toml pins {}; write it again with relift mods verify --update",
                m.name, m.build_id
            )),
            None => errors.push(format!(
                "{LOCK}: no build id for module {}; write it again with relift mods verify --update",
                m.name
            )),
        }
    }
    let want: BTreeMap<_, &Site> = sites.iter().map(|s| (s.key(), s)).collect();
    let have: BTreeSet<_> = lock
        .sites
        .iter()
        .map(|s| (s.mod_name.clone(), s.kind.clone(), s.at.clone()))
        .collect();
    for (k, s) in &want {
        if !have.contains(k) {
            errors.push(format!(
                "{}: {} {} has no fingerprint in {LOCK}; run relift mods verify --game <dump> --update",
                s.at,
                s.kind,
                s.place()
            ));
        }
    }
    for k in &have {
        if !want.contains_key(k) {
            errors.push(format!(
                "{LOCK}: mod {} {} {} is no site of the mods any more; run relift mods verify --game <dump> --update",
                k.0, k.1, k.2
            ));
        }
    }
    errors
}

/// The null device, for the compiler's output.
fn null_device() -> &'static str {
    if cfg!(windows) { "NUL" } else { "/dev/null" }
}

/// Compiles one mod's C as the build would, with every warning an error;
/// gives the compiler's messages on failure.
fn compile_source(
    cc: &[String],
    runtime: &Path,
    index: usize,
    p: &Project,
    s: &bundled::ModSource,
) -> Result<(), String> {
    let nds = p.guest == "nds";
    let (cpu, marks, includes) = match p.guest.as_str() {
        "gb" => (
            super::cpus::SM83,
            false,
            crate::guests::by_key("gb")
                .and_then(crate::guests::Guest::mod_includes)
                .ok_or("the gb stage names no mod includes")?,
        ),
        "nds" => (
            super::cpus::ARM32,
            false,
            &[
                "core/include",
                "cpus/arm32/include",
                "guests/nds/run/include",
            ][..],
        ),
        "switch" => (
            super::cpus::A64,
            relift_switch::WRITE_MARKS,
            crate::switch::build::SWITCH_LAYERS.lifted_inc,
        ),
        other => return Err(format!("unsupported hook guest {other}")),
    };
    let bases: Vec<(String, u64)> = if p.guest == "gb" {
        vec![("rom".into(), 0)]
    } else if nds {
        s.scanned
            .addrs
            .iter()
            .map(|a| (a.module.clone(), 0x0200_0000))
            .collect::<BTreeSet<_>>()
            .into_iter()
            .collect()
    } else {
        p.modules
            .iter()
            .enumerate()
            .map(|(k, m)| (m.name.clone(), 0x80_0000_0000 + ((k as u64) << 32)))
            .collect()
    };
    let unit = hooks::unit_c(index, cpu.header, marks, &bases, &s.file, &s.scanned.c);
    let (prog, pre) = cc.split_first().ok_or("no C compiler")?;
    let mut cmd = relift_proc::command(prog);
    cmd.args(pre)
        .args(["-std=c11", "-O2", "-ffp-contract=off", "-Wall", "-Werror"])
        .args(
            includes
                .iter()
                .map(|i| format!("-I{}", runtime.join(i).display())),
        )
        .args(["-x", "c", "-c", "-o", null_device(), "-"])
        .stdin(Stdio::piped())
        .stdout(Stdio::null())
        .stderr(Stdio::piped());
    if p.cartridge_hooks() {
        // Match the runtime flags in layers.rs. The generated CPU header includes
        // libc before a helper's own feature-test macros can take effect.
        cmd.args(["-D_GNU_SOURCE", "-D_DARWIN_C_SOURCE"]);
    } else if cfg!(target_arch = "x86_64") {
        cmd.arg("-mcx16");
    }
    let mut child = cmd.spawn().map_err(|e| format!("{prog}: {e}"))?;
    if let Some(mut i) = child.stdin.take() {
        std::io::Write::write_all(&mut i, unit.as_bytes()).map_err(|e| format!("{prog}: {e}"))?;
    }
    let out = child
        .wait_with_output()
        .map_err(|e| format!("{prog}: {e}"))?;
    if out.status.success() {
        Ok(())
    } else {
        Err(String::from_utf8_lossy(&out.stderr).trim_end().to_string())
    }
}

fn read_lock(dir: &Path, p: &Project) -> Result<Option<String>, BoxError> {
    if p.cartridge_hooks() {
        return Ok(None);
    }
    match std::fs::read_to_string(dir.join(LOCK)) {
        Ok(t) => Ok(Some(t)),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(format!("{LOCK}: {e}").into()),
    }
}

fn fail(ui: &mut Ui, errors: &[String]) -> BoxError {
    for e in errors {
        ui.error(e);
    }
    format!(
        "{} problem{}",
        errors.len(),
        if errors.len() == 1 { "" } else { "s" }
    )
    .into()
}

/// `relift mods check` in the working directory.
///
/// # Errors
///
/// Any check fails; each problem is shown.
pub fn run_check(settings: &Settings, no_compile: bool, ui: &mut Ui) -> Result<(), BoxError> {
    let dir = Path::new(".");
    let p = load(dir)?;
    let lock = read_lock(dir, &p)?;
    let cc = if no_compile {
        None
    } else {
        Some(crate::build::c_compiler(&settings.toolchain)?)
    };
    let runtime: PathBuf = crate::build::runtime_dir(settings)?;
    let errors = offline(
        dir,
        &p,
        lock.as_deref(),
        cc.as_deref().map(|c| (c, runtime.as_path())),
    );
    if !errors.is_empty() {
        return Err(fail(ui, &errors));
    }
    let sources = p.bundled.iter().filter(|b| b.source.is_some()).count();
    let sites = if p.cartridge_hooks() {
        let count: usize = p
            .bundled
            .iter()
            .flat_map(Bundled::units)
            .map(|s| s.scanned.hooks.len())
            .sum();
        format!("{count} hooks")
    } else {
        format!("{} sites in {LOCK}", sites(&p).map_or(0, |s| s.len()))
    };
    ui.summary(&Line::new().paint(Paint::Green, "checked").text(format!(
        " {} mods ({sources} with C{}), {} settings, {sites}",
        p.bundled.len(),
        if no_compile {
            ", not compiled"
        } else {
            ", each compiled"
        },
        p.declared.len(),
    )));
    Ok(())
}

/// The fingerprint of every site in the modules `images` (name, image),
/// or one message per site that lies outside its module.
pub fn fingerprints(
    sites: &[Site],
    images: &[(String, &[u8])],
) -> Result<Vec<LockSite>, Vec<String>> {
    let (mut out, mut errors) = (Vec::new(), Vec::new());
    for s in sites {
        let Some((_, img)) = images.iter().find(|(n, _)| *n == s.module) else {
            errors.push(format!("{}: the dump has no module {}", s.at, s.module));
            continue;
        };
        match s.fingerprint(img) {
            Ok(sha256) => out.push(LockSite {
                mod_name: s.mod_name.clone(),
                kind: s.kind.to_string(),
                at: s.place(),
                sha256,
            }),
            Err(e) => errors.push(e),
        }
    }
    if errors.is_empty() {
        Ok(out)
    } else {
        Err(errors)
    }
}

/// Compares the fingerprints `now` (from the dump) with `lock`, one message
/// per site that changed.
pub fn compare(sites: &[Site], now: &[LockSite], lock: &Lock) -> Vec<String> {
    let mut errors = Vec::new();
    for (s, n) in sites.iter().zip(now) {
        match lock
            .sites
            .iter()
            .find(|l| l.mod_name == n.mod_name && l.kind == n.kind && l.at == n.at)
        {
            Some(l) if l.sha256 == n.sha256 => {}
            Some(_) => errors.push(format!(
                "{}: the game's code at {} {} is not what the mod was written for (fingerprint differs from {LOCK})",
                s.at, s.kind, n.at
            )),
            None => errors.push(format!(
                "{}: {} {} has no fingerprint in {LOCK}",
                s.at, s.kind, n.at
            )),
        }
    }
    errors
}

/// `relift mods verify` in the working directory: imports `game` when
/// given, checks (or with `update`, writes) the site fingerprints, then
/// builds unless `no_build`.
///
/// # Errors
///
/// Any check fails; each problem is shown.
pub fn run_verify(
    settings: &Settings,
    game: Option<&Path>,
    update: bool,
    no_build: bool,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let dir = Path::new(".");
    let p = load(dir)?;
    if p.guest == "gb" {
        if update {
            return Err("--update writes Switch site fingerprints, not GB cartridge pins".into());
        }
        if game.is_some() {
            return Err(
                "use --original game.rom <file> for a GB cartridge instead of --game".into(),
            );
        }
    }
    let lock_text = read_lock(dir, &p)?;
    let cc = crate::build::c_compiler(&settings.toolchain)?;
    let runtime = crate::build::runtime_dir(settings)?;
    let errors: Vec<String> = offline(
        dir,
        &p,
        if update { None } else { lock_text.as_deref() },
        Some((&cc, &runtime)),
    )
    .into_iter()
    .filter(|e| !(update && e.starts_with(LOCK)))
    .collect();
    if !errors.is_empty() {
        return Err(fail(ui, &errors));
    }
    if let Some(len) = crate::guests::rom_len(&p.guest, settings)? {
        for b in &p.bundled {
            for s in b.units() {
                for h in &s.scanned.hooks {
                    if h.offset >= len {
                        return Err(format!(
                            "mods.bundled {}: {}:{}: hook at rom+{:#x} is outside the cartridge",
                            b.name, s.file, h.line, h.offset
                        )
                        .into());
                    }
                }
            }
        }
        if !no_build {
            crate::build::run_build(settings, &[], &[], false, ui)?;
        }
        ui.summary(&Line::new().paint(Paint::Green, "verified").text(format!(
            " {} mods against the GB cartridge{}",
            p.bundled.len(),
            if no_build {
                "; not built (--no-build)"
            } else {
                ""
            }
        )));
        return Ok(());
    }
    if p.guest != "switch" {
        return Err(format!(
            "fingerprints are for Switch projects; this is a {} project",
            p.guest
        )
        .into());
    }
    if let Some(dump) = game {
        crate::import::run(
            settings,
            crate::import::Source {
                path: dump,
                guest: None,
                disk: None,
            },
            None,
            None,
            None,
            (None, &[]),
            ui,
        )?;
    }
    let import = crate::build::import_dir(settings)?;
    let (loaded, _) = crate::build::load_slots(&import)?;
    for m in &p.modules {
        let Some(l) = loaded.iter().find(|l| l.name == m.name) else {
            return Err(
                format!("the import has no module {}; import the game again", m.name).into(),
            );
        };
        if m.id() != Some(l.nso.build_id) {
            return Err(format!(
                "the import's {} is not the build relift.toml pins; import the pinned game",
                m.name
            )
            .into());
        }
    }
    let images: Vec<(String, &[u8])> = loaded
        .iter()
        .map(|l| (l.name.clone(), l.nso.image.as_slice()))
        .collect();
    let sites = sites(&p)?;
    let now = fingerprints(&sites, &images).map_err(|e| fail(ui, &e))?;
    if update {
        let used: BTreeSet<&str> = sites.iter().map(|s| s.module.as_str()).collect();
        let lock = Lock {
            modules: p
                .modules
                .iter()
                .filter(|m| used.contains(m.name.as_str()))
                .map(|m| (m.name.clone(), m.build_id.clone()))
                .collect(),
            sites: now,
        };
        relift_cache::write_if_changed(&dir.join(LOCK), lock.text().as_bytes())?;
        ui.note(&Line::new().text(format!(
            "wrote {LOCK}: {} site fingerprints",
            lock.sites.len()
        )));
    } else {
        let lock = Lock::parse(lock_text.as_deref().unwrap_or_default())?;
        let errors = compare(&sites, &now, &lock);
        if !errors.is_empty() {
            return Err(fail(ui, &errors));
        }
        ui.note(&Line::new().text(format!("{} site fingerprints match the dump", sites.len())));
    }
    if !no_build {
        crate::build::run_build(settings, &[], &[], false, ui)?;
    }
    ui.summary(&Line::new().paint(Paint::Green, "verified").text(format!(
        " {} mods, {} sites against the dump{}",
        p.bundled.len(),
        sites.len(),
        if no_build {
            "; not built (--no-build)"
        } else {
            "; built"
        }
    )));
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_mods_table_of_its_own_keys_and_a_page_opener_count_as_read() {
        let toml = r#"
[[mods.bundled]]
name = "tools"
source = "mods/tools.c"

[settings.inv_a]
type = "int"
min = -1
max = 1
mod = "tools"

[settings.inv_b]
type = "int"
min = -1
max = 1
mod = "tools"

[settings.editor]
type = "action"
opens = "Inventory"

[settings.plain]
type = "action"
"#;
        let s = game_settings::parse(toml).expect("parse");
        let src =
            "static const char *keys[] = {\"inv_a\"};\nint v = (int)rl_setting_int(keys[0]);\n";
        assert_eq!(owned_by_name(&s, "tools", src), ["inv_a"]);
        assert!(owned_by_name(&s, "other", src).is_empty());
        assert!(opens_a_page(&s, "editor"));
        assert!(!opens_a_page(&s, "plain"));
        assert!(!opens_a_page(&s, "inv_b"));
    }

    fn site(kind: &'static str, start: u64, end: u64) -> Site {
        Site {
            mod_name: "m".into(),
            kind,
            module: "main".into(),
            start,
            end,
            at: "mods/m.c:1".into(),
        }
    }

    #[test]
    fn a_fingerprint_covers_sixteen_bytes_each_side_clipped_to_the_module() {
        let img: Vec<u8> = (0..=255).collect();
        let s = site("hook", 0x40, 0x44);
        let want: String = relift_switch_formats::sha256(&img[0x30..0x54])
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect();
        assert_eq!(s.fingerprint(&img).expect("in"), want);
        let first = site("entry", 0, 4);
        let want: String = relift_switch_formats::sha256(&img[0..0x14])
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect();
        assert_eq!(first.fingerprint(&img).expect("in"), want);
        assert!(site("hook", 0x100, 0x104).fingerprint(&img).is_err());
        let mut moved = img.clone();
        moved[0x30] ^= 1;
        assert_ne!(s.fingerprint(&moved), s.fingerprint(&img));
        moved = img.clone();
        moved[0x2f] ^= 1;
        assert_eq!(s.fingerprint(&moved), s.fingerprint(&img));
    }

    #[test]
    fn the_lock_round_trips_and_compares() {
        let img = vec![7u8; 0x100];
        let sites = [site("hook", 0x40, 0x44), site("patch", 0x80, 0x88)];
        let now = fingerprints(&sites, &[("main".into(), &img)]).expect("in");
        assert_eq!(now[1].at, "main+0x80..0x88");
        let lock = Lock {
            modules: BTreeMap::from([("main".into(), "ab".repeat(32))]),
            sites: now.clone(),
        };
        let back = Lock::parse(&lock.text()).expect("parses");
        assert_eq!(back, lock);
        assert!(compare(&sites, &now, &back).is_empty());
        let mut other = img.clone();
        other[0x50] = 0;
        let changed = fingerprints(&sites, &[("main".into(), &other)]).expect("in");
        let e = compare(&sites, &changed, &back);
        assert_eq!(e.len(), 1, "{e:?}");
        assert!(
            e[0].starts_with("mods/m.c:1: the game's code at hook main+0x40"),
            "{e:?}"
        );
        assert!(Lock::parse("version = 2").is_err());
    }
}
