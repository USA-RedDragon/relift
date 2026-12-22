//! Bundled mods: code mods the game repo declares in `relift.toml`, built
//! into the binary and switched on or off at start, or with `apply =
//! "live"` also while the game runs, at frame boundaries.
//!
//! ```toml
//! [[mods.bundled]]
//! name = "fast_text"
//! label = "Fast text"
//! description = "Text appears at once."
//! default = false
//! patch = "mods/fast_text"     # a mod directory, an .ips or a .pchtxt
//! source = "mods/fast_text.c"  # C hooks (relift/mod.h); patch, source or both
//! sources = ["lib/text.c"]    # project-relative helper C units, no hooks
//! requires = ["base_fix"]      # needs base_fix on; does not set hook order
//! exclusive = ["slow_text"]    # never on together
//! after = ["base_fix"]         # applied after base_fix when both are on
//! apply = "live"               # switched while the game runs (default "start")
//! page = "Debug"                # where the settings screen shows its switch (with section, order, help)
//! mod = "debug_tools"           # shown only while that bundled mod is on
//! hidden = true                # a measuring aid: a launcher does not list it
//! ```
//!
//! A function holding a hook of a mod's source counts as patched by it.
//! Every function bundled mods patch is lifted once, with each mod's code
//! as alternative instructions at the addresses it writes, chosen at run
//! time from the mods that are on when a call starts ([`super::alts`]), so
//! its code grows with the mods' writes, not with their combinations. Any
//! number of mods may patch or hook one function; hooks run in the mods'
//! effective order, each only while its mod is on. Two mods may touch one
//! function only when they are declared exclusive or ordered. Each mod is a
//! bool setting `mod.<name>`.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use std::ops::Range;
use std::path::Path;

use super::{ExefsPatch, hooks, user};
use crate::import::BoxError;
use relift_switch::program::ModMemory;

/// One bundled mod.
#[derive(Clone, Debug)]
pub struct Bundled {
    /// The name, lowercase letters, digits and `_`.
    pub name: String,
    /// The label a launcher shows.
    pub label: String,
    /// The longer description.
    pub description: String,
    /// Whether it is on by default.
    pub default: bool,
    /// Direct dependencies, by name, independent of application order.
    pub requires: Vec<String>,
    /// The mods it is never on together with.
    pub exclusive: Vec<String>,
    /// The mods it applies after.
    pub after: Vec<String>,
    /// Its exefs patches.
    pub patches: Vec<ExefsPatch>,
    /// Its C hooks.
    pub source: Option<ModSource>,
    /// Additional C translation units sharing this mod index.
    pub helpers: Vec<ModSource>,
    /// Whether the player switches it while the game runs (`apply =
    /// "live"`), at frame boundaries; else at start only.
    pub live: bool,
    /// Extra application memory in MiB requested at startup.
    pub extra_memory_mib: ModMemory,
    /// Where the settings screen shows its switch: `page`, `order`, `section`, `help`, and `mod` (another bundled mod
    /// whose switch must be on for this one's to show), as a game setting's.
    pub ui: relift_info::SettingUi,
    /// A measuring or development aid (`hidden = true`): built and switchable like any mod, but a launcher does
    /// not list it.
    pub hidden: bool,
    /// SHA-256 of its files.
    pub hash: String,
}

/// The C source of a bundled mod.
#[derive(Clone, Debug)]
pub struct ModSource {
    /// The file as `relift.toml` names it, for messages.
    pub file: String,
    /// The text.
    pub text: String,
    /// Its hooks and the C to compile.
    pub scanned: hooks::Scanned,
}

fn memory_budget(
    game: &toml::Table,
    request: Option<&toml::Value>,
    name: &str,
    live: bool,
) -> Result<ModMemory, BoxError> {
    let Some(request) = request else {
        return Ok(ModMemory::Fixed(0));
    };
    let mib = |v: &toml::Value| {
        v.as_integer()
            .and_then(|n| u32::try_from(n).ok())
            .ok_or("expected a nonnegative whole MiB count fitting in u32")
    };
    if live && request.as_integer() != Some(0) {
        return Err("requires apply = \"start\"".into());
    }
    let Some(table) = request.as_table() else {
        return Ok(ModMemory::Fixed(mib(request)?));
    };
    let key = table
        .get("setting")
        .and_then(toml::Value::as_str)
        .ok_or("missing setting name")?;
    let values = table
        .get("values")
        .and_then(toml::Value::as_table)
        .ok_or("missing values table")?;
    if table.len() != 2 || values.is_empty() {
        return Err("expected only setting and a nonempty values table".into());
    }
    let decl = game
        .get("settings")
        .and_then(|s| s.get(key))
        .and_then(toml::Value::as_table)
        .ok_or_else(|| format!("unknown setting {key}"))?;
    let setting = crate::game_settings::setting(key, decl)?;
    if setting.ui.owner != name || setting.apply != relift_info::Apply::Start {
        return Err(format!("{key} must be a start-time setting owned by {name}").into());
    }
    let (min, max) = match setting.kind {
        relift_info::SettingKind::Float { min, max, .. } => (min, max),
        relift_info::SettingKind::Int { min, max, .. }
            if min >= -(1_i64 << 53) && max <= 1_i64 << 53 =>
        {
            (min as f64, max as f64)
        }
        _ => {
            return Err(format!(
                "{key} must be a float or an integer in the exact range of a double"
            )
            .into());
        }
    };
    let mut steps = Vec::with_capacity(values.len());
    for (text, amount) in values {
        let bound = text.parse::<f64>()?;
        if !bound.is_finite() || !(min..=max).contains(&bound) {
            return Err(format!("bound {text} outside {key}'s range").into());
        }
        steps.push((bound, mib(amount)?));
    }
    steps.sort_by(|a, b| a.0.total_cmp(&b.0));
    if steps.windows(2).any(|w| w[0].0 == w[1].0) || steps.last().map(|s| s.0) != Some(max) {
        return Err(format!("use distinct bounds including the maximum of {key}").into());
    }
    Ok(ModMemory::Scaled {
        key: key.into(),
        steps,
    })
}

impl Bundled {
    pub(super) fn units(&self) -> impl Iterator<Item = &ModSource> {
        self.source.iter().chain(&self.helpers)
    }

    pub(super) fn unit_name(&self, index: usize) -> String {
        if index == 0 {
            format!("hooks_{}.c", self.name)
        } else {
            format!("mod_helper_{index}_{}.c", self.name)
        }
    }

    /// Its setting key.
    pub fn key(&self) -> String {
        format!("mod.{}", self.name)
    }
}

fn strings(t: &toml::Table, k: &str, name: &str) -> Result<Vec<String>, BoxError> {
    match t.get(k) {
        None => Ok(Vec::new()),
        Some(toml::Value::Array(a)) => a
            .iter()
            .map(|v| {
                v.as_str()
                    .map(String::from)
                    .ok_or_else(|| format!("mods.bundled {name}: {k} lists a non-string").into())
            })
            .collect(),
        Some(_) => Err(format!("mods.bundled {name}: {k} is not a list").into()),
    }
}

/// Reads the bundled mods of `game` (the parsed `relift.toml`), with patch
/// paths relative to `dir`. Returns application order: the launcher’s
/// `.relift-mods/bundled-order.json` preferences subject to `after`, or
/// declaration order if none were saved.
///
/// # Errors
///
/// A mod is malformed, names an unknown or later mod in `after`, an unknown
/// mod in `exclusive`, has missing, cyclic or mutually exclusive dependencies,
/// has an override source (not built yet), or its patch does not read.
pub fn read(game: &toml::Table, dir: &Path, title_id: &str) -> Result<Vec<Bundled>, BoxError> {
    read_for(game, dir, title_id, &super::cpus::A64)
}

/// [`read`] for code of `cpu`: hook sources are checked against its
/// registers and calling convention.
///
/// # Errors
///
/// As [`read`].
pub fn read_for(
    game: &toml::Table,
    dir: &Path,
    title_id: &str,
    cpu: &super::cpus::HookCpu,
) -> Result<Vec<Bundled>, BoxError> {
    let Some(list) = game
        .get("mods")
        .and_then(|m| m.get("bundled"))
        .and_then(|b| b.as_array())
    else {
        return Ok(Vec::new());
    };
    let mut out: Vec<Bundled> = Vec::new();
    for v in list {
        let t = v.as_table().ok_or("mods.bundled holds a non-table")?;
        let s = |k: &str| t.get(k).and_then(|v| v.as_str()).map(String::from);
        let name = s("name").ok_or("a bundled mod has no name")?;
        if name.is_empty()
            || !name
                .chars()
                .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == '_')
        {
            return Err(format!(
                "mods.bundled {name:?}: a name is lowercase letters, digits and _"
            )
            .into());
        }
        if out.iter().any(|b| b.name == name) {
            return Err(format!("mods.bundled {name}: declared twice").into());
        }
        if t.contains_key("override") {
            return Err(format!(
                "mods.bundled {name}: override sources need game repo overrides, which relift does not build yet; write hooks in a source = \"<file>.c\" instead"
            )
            .into());
        }
        let (patch, source) = (s("patch"), s("source"));
        // A GB ROM hack is not an exefs patch, regardless of its filename.
        if patch.is_some()
            && game
                .get("game")
                .and_then(|g| g.get("guest"))
                .and_then(toml::Value::as_str)
                == Some("gb")
        {
            return Err(format!(
                "mods.bundled {name}: use source for Game Boy hooks, or apply a ROM hack with relift build --mods"
            )
            .into());
        }
        if patch.is_none() && source.is_none() {
            return Err(format!(
                "mods.bundled {name}: a mod needs a patch (a mod directory, an .ips or a .pchtxt), a source (a C file of hooks) or both"
            )
            .into());
        }
        let m = match &patch {
            Some(p) => user::read(&dir.join(p), title_id)
                .map_err(|e| format!("mods.bundled {name}: {e}"))?,
            None => user::UserMod::default(),
        };
        let extra = strings(t, "sources", &name)?;
        let (source, helpers, hash) = match source {
            Some(f) => {
                let (src, helpers, hash) = super::sources::read(dir, f, extra, cpu, &m.hash)
                    .map_err(|e| format!("mods.bundled {name}:\n{e}"))?;
                let text = &src.text;
                let f = &src.file;
                if src.scanned.hooks.is_empty()
                    && !text.contains("RL_ROMFS_STAND_IN(")
                    && !text.contains("RL_PAD_FILTER(")
                    && !text.contains("RL_PROGRAM_CONST(")
                    && !text.contains("RL_SOUND_CLASSES(")
                {
                    return Err(format!(
                        "mods.bundled {name}: {f} has no RL_HOOK, RL_HOOK_ENTRY, RL_HOOK_RETURN, RL_PAD_FILTER, RL_PROGRAM_CONST, RL_SOUND_CLASSES or RL_ROMFS_STAND_IN"
                    )
                    .into());
                }
                (Some(src), helpers, hash)
            }
            None if !extra.is_empty() => {
                return Err(
                    format!("mods.bundled {name}: sources requires a primary source").into(),
                );
            }
            None => (None, Vec::new(), m.hash.clone()),
        };
        if !m.replacements.is_empty() {
            return Err(format!(
                "mods.bundled {name}: a bundled mod patches functions; it cannot replace a whole module"
            )
            .into());
        }
        let live = match t.get("apply").map(|v| v.as_str()) {
            None | Some(Some("start")) => false,
            Some(Some("live")) => true,
            _ => {
                return Err(format!("mods.bundled {name}: apply is \"start\" or \"live\"").into());
            }
        };
        let after = strings(t, "after", &name)?;
        for a in &after {
            if !out.iter().any(|b| &b.name == a) {
                return Err(format!(
                    "mods.bundled {name}: after names {a}, which is not declared before it"
                )
                .into());
            }
        }
        let order = t.get("order").map_or(Ok(0), |v| {
            v.as_integer()
                .and_then(|o| i32::try_from(o).ok())
                .ok_or_else(|| format!("mods.bundled {name}: order is a whole number"))
        })?;
        let ui = relift_info::SettingUi {
            page: s("page").unwrap_or_default(),
            order,
            section: s("section").unwrap_or_default(),
            help: s("help").unwrap_or_default(),
            owner: s("mod").unwrap_or_default(),
            ..relift_info::SettingUi::default()
        };
        if ui.owner == name {
            return Err(format!("mods.bundled {name}: mod names the mod itself").into());
        }
        let extra_memory_mib = memory_budget(game, t.get("extra-memory-mib"), &name, live)
            .map_err(|err| format!("mods.bundled {name}: extra-memory-mib: {err}"))?;
        out.push(Bundled {
            extra_memory_mib,
            ui,
            label: s("label").unwrap_or_else(|| name.clone()),
            description: s("description").unwrap_or_default(),
            default: t
                .get("default")
                .and_then(toml::Value::as_bool)
                .unwrap_or(false),
            requires: strings(t, "requires", &name)?,
            exclusive: strings(t, "exclusive", &name)?,
            hidden: t
                .get("hidden")
                .and_then(toml::Value::as_bool)
                .unwrap_or(false),
            after,
            patches: m.patches,
            source,
            helpers,
            hash,
            live,
            name,
        });
    }
    for b in &out {
        for x in &b.exclusive {
            if !out.iter().any(|o| &o.name == x) || x == &b.name {
                return Err(
                    format!("mods.bundled {}: exclusive names unknown mod {x}", b.name).into(),
                );
            }
        }
        if !b.ui.owner.is_empty() && !out.iter().any(|o| o.name == b.ui.owner) {
            return Err(format!(
                "mods.bundled {}: mod names unknown mod {}",
                b.name, b.ui.owner
            )
            .into());
        }
    }
    check_requires(&out)?;
    apply_saved_order(&mut out, dir);
    Ok(out)
}

/// The launcher saves names, first to last. As there, ignore stale names,
/// take the first occurrence and leave unlisted mods in declaration order
/// after the listed ones. A hidden mod has no player preference.
fn apply_saved_order(mods: &mut [Bundled], dir: &Path) {
    let Some(order) = std::fs::read(dir.join(".relift-mods/bundled-order.json"))
        .ok()
        .and_then(|b| serde_json::from_slice::<Vec<String>>(&b).ok())
        .filter(|order| !order.is_empty())
    else {
        return;
    };
    let mut rank = BTreeMap::new();
    for (i, name) in order.iter().enumerate() {
        rank.entry(name).or_insert(i);
    }
    mods.sort_by_key(|m| {
        rank.get(&m.name)
            .filter(|_| !m.hidden)
            .copied()
            .unwrap_or(usize::MAX)
    });

    // Each `after` points backwards in the original manifest, so at least
    // one remaining mod is ready. Move the first ready one to the front
    // without disturbing the remaining preferences. `requires` only gates
    // enabling a mod; it does not constrain hook order.
    let mut done = BTreeSet::new();
    for i in 0..mods.len() {
        let rest = &mut mods[i..];
        let next = rest
            .iter()
            .position(|m| m.after.iter().all(|name| done.contains(name)))
            .expect("validated after graph is acyclic");
        rest[..=next].rotate_right(1);
        done.insert(rest[0].name.clone());
    }
}

/// Every mod must be selectable together with all its dependencies. Check
/// each root independently: two unrelated roots may be mutually exclusive.
fn check_requires(mods: &[Bundled]) -> Result<(), BoxError> {
    let by_name: BTreeMap<_, _> = mods.iter().map(|m| (&m.name, m)).collect();
    for root in mods.iter().filter(|m| !m.requires.is_empty()) {
        let mut selected = BTreeSet::from([&root.name]);
        let mut pending = vec![root];
        while let Some(m) = pending.pop() {
            for name in &m.requires {
                let Some(&dep) = by_name.get(name) else {
                    return Err(format!(
                        "mods.bundled {}: requires names unknown mod {name}",
                        m.name
                    )
                    .into());
                };
                // Every cycle reaches its own root. Shared dependencies in
                // a diamond, on the other hand, need only be visited once.
                if dep.name == root.name {
                    return Err(format!(
                        "mods.bundled {}: requires cycle via {}",
                        root.name, m.name
                    )
                    .into());
                }
                if selected.insert(&dep.name) {
                    pending.push(dep);
                }
            }
        }
        for name in &selected {
            for other in &by_name[name].exclusive {
                if selected.contains(other) {
                    return Err(format!(
                        "mods.bundled {}: impossible requires: {name} and {other} are exclusive",
                        root.name
                    )
                    .into());
                }
            }
        }
    }
    Ok(())
}

/// A build id as patch files name it: hex, without the zero padding past
/// the first 8 bytes.
fn hex(id: &[u8]) -> String {
    let used = id.iter().rposition(|&b| b != 0).map_or(0, |i| i + 1).max(8);
    id[..used.min(id.len())]
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}

/// Checks that every bundled mod is for this game: at least one of its
/// patch files names the build id of a module of `modules`, and every hook
/// names one of their modules. A mod made for another version of the game
/// would otherwise build and do nothing.
///
/// # Errors
///
/// A mod whose patches match no module, or a hook of an unknown module.
pub fn check_targets(list: &[Bundled], modules: &[user::Loaded]) -> Result<(), BoxError> {
    let ids = || {
        modules
            .iter()
            .map(|m| format!("{} {}", m.name, hex(&m.nso.build_id)))
            .collect::<Vec<_>>()
            .join(", ")
    };
    for b in list {
        if !b.patches.is_empty()
            && !b
                .patches
                .iter()
                .any(|p| modules.iter().any(|m| p.matches(&m.nso.build_id)))
        {
            let wanted: BTreeSet<&str> = b.patches.iter().map(|p| p.build_id.as_str()).collect();
            return Err(format!(
                "mods.bundled {}: its patches are for build id {}, but this dump's modules are {}; the mod was made for another version of the game",
                b.name,
                wanted.into_iter().collect::<Vec<_>>().join(", "),
                ids()
            )
            .into());
        }
        for h in b
            .source
            .iter()
            .flat_map(|s| s.scanned.hooks.iter().map(move |h| (s, h)))
        {
            let (s, h) = h;
            if !modules.iter().any(|m| m.name == h.module) {
                return Err(format!(
                    "mods.bundled {}: {}:{}: {} names module {}, which this game does not have (it has {})",
                    b.name,
                    s.file,
                    h.line,
                    h.kind.macro_name(),
                    h.module,
                    modules
                        .iter()
                        .map(|m| m.name.as_str())
                        .collect::<Vec<_>>()
                        .join(", ")
                )
                .into());
            }
        }
        for (s, a) in b
            .units()
            .flat_map(|s| s.scanned.addrs.iter().map(move |a| (s, a)))
        {
            let Some(m) = modules.iter().find(|m| m.name == a.module) else {
                return Err(format!(
                    "mods.bundled {}: {}:{}: RL_ADDR names module {}, which this game does not have (it has {})",
                    b.name,
                    s.file,
                    a.line,
                    a.module,
                    modules
                        .iter()
                        .map(|m| m.name.as_str())
                        .collect::<Vec<_>>()
                        .join(", ")
                )
                .into());
            };
            let size = m.nso.image.len() as u64 + u64::from(m.nso.bss_size);
            if a.offset >= size {
                return Err(format!(
                    "mods.bundled {}: {}:{}: RL_ADDR({}, {:#x}) is past the end of {} ({size:#x} bytes with its bss)",
                    b.name, s.file, a.line, a.module, a.offset, a.module
                )
                .into());
            }
        }
    }
    Ok(())
}

/// Whether mods `i` and `j` are declared exclusive.
pub fn exclusive(list: &[Bundled], i: usize, j: usize) -> bool {
    list[i].exclusive.contains(&list[j].name) || list[j].exclusive.contains(&list[i].name)
}

/// Whether mods `i` and `j` are declared ordered, in either direction.
pub fn ordered(list: &[Bundled], i: usize, j: usize) -> bool {
    list[i].after.contains(&list[j].name) || list[j].after.contains(&list[i].name)
}

/// The exclusive pairs, by index.
pub fn exclusive_pairs(list: &[Bundled]) -> Vec<(usize, usize)> {
    let mut out = BTreeSet::new();
    for i in 0..list.len() {
        for j in i + 1..list.len() {
            if exclusive(list, i, j) {
                out.insert((i, j));
            }
        }
    }
    out.into_iter().collect()
}

/// One mod's writes into one module image.
#[derive(Clone, Debug)]
pub struct ModImage {
    /// The image ranges written.
    pub ranges: Vec<Range<u64>>,
    /// The image with this mod alone applied.
    pub image: Vec<u8>,
}

/// Applies each bundled mod alone to `image` (a module with build id `id`).
///
/// # Errors
///
/// A patch runs past the module.
pub fn per_mod(
    list: &[Bundled],
    id: &[u8; 32],
    image: &[u8],
) -> Result<Vec<Option<ModImage>>, BoxError> {
    list.iter()
        .map(|b| {
            let mut img = image.to_vec();
            let mut ranges = Vec::new();
            for p in b.patches.iter().filter(|p| p.matches(id)) {
                ranges.extend(
                    p.apply(&mut img)
                        .map_err(|e| format!("mods.bundled {}: {e}", b.name))?,
                );
            }
            Ok((!ranges.is_empty()).then(|| ModImage {
                ranges: relift_patch::merge(ranges),
                image: img,
            }))
        })
        .collect()
}

/// `image` with the mods `on` applied in order, each over its own ranges.
pub fn combine(image: &[u8], mods: &[Option<ModImage>], on: &[usize]) -> Vec<u8> {
    let mut out = image.to_vec();
    for &k in on {
        if let Some(m) = &mods[k] {
            for r in &m.ranges {
                let (s, e) = (r.start as usize, r.end as usize);
                out[s..e].copy_from_slice(&m.image[s..e]);
            }
        }
    }
    out
}

/// A function some bundled mods patch or hook.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Swap {
    /// The guest entry.
    pub entry: u64,
    /// The mods whose code patches land in it, in effective order.
    pub mods: Vec<usize>,
    /// The mods that only hook it, in effective order: their hooks are in
    /// the function, gated by the mod's switch.
    pub hooked: Vec<usize>,
}

/// The functions bundled mods patch or hook, from each function's entry to
/// the mods (in effective order) whose writes touch it (`patched`) and the
/// further mods that only hook it (`hooked`).
///
/// # Errors
///
/// Two mods touch one function and are neither exclusive nor ordered.
pub fn swaps(
    list: &[Bundled],
    patched: &BTreeMap<u64, Vec<usize>>,
    hooked: &BTreeMap<u64, Vec<usize>>,
    label: &dyn Fn(u64) -> String,
) -> Result<Vec<Swap>, BoxError> {
    let mut entries: BTreeSet<u64> = patched.keys().copied().collect();
    entries.extend(hooked.keys().copied());
    let mut out = Vec::new();
    for e in entries {
        let patchers = patched.get(&e).cloned().unwrap_or_default();
        let hookers: Vec<usize> = hooked
            .get(&e)
            .into_iter()
            .flatten()
            .copied()
            .filter(|k| !patchers.contains(k))
            .collect();
        let mut all: Vec<usize> = patchers.iter().chain(&hookers).copied().collect();
        all.sort_unstable();
        for (x, &i) in all.iter().enumerate() {
            for &j in &all[x + 1..] {
                if !exclusive(list, i, j) && !ordered(list, i, j) {
                    return Err(format!(
                        "the bundled mods {} and {} both patch {}; declare them exclusive or give one an after = [...] on the other",
                        list[i].name,
                        list[j].name,
                        label(e)
                    )
                    .into());
                }
            }
        }
        out.push(Swap {
            entry: e,
            mods: patchers,
            hooked: hookers,
        });
    }
    Ok(out)
}

/// One patched function as the build emitted it.
#[derive(Clone, Debug)]
pub struct SwapC {
    /// The guest entry.
    pub entry: u64,
    /// The lifted function the main unit calls and registers.
    pub switch: String,
    /// The mods whose code it chooses between, ascending.
    pub mods: Vec<usize>,
    /// Its computed jumps whose tables differ between combinations of the
    /// mods writing near them (each read under every combination).
    pub mixed_tables: usize,
}

/// The runtime header chooses the symbol program.c requires. Pin the definition
/// in mods.c to this generator's layout so a stale object cannot satisfy it.
pub const SYMBOL: &str = "RL_MODS_BUNDLED";
const TABLE: &str = "rl_mods_bundled_v2";

fn c_bytes(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:#04x},")).collect()
}

/// `mods.c`: the data writes per mod (guest address and bytes) and the
/// `rl_mods` table.
pub fn mods_c(
    headers: &[&str],
    list: &[Bundled],
    data: &[Vec<(u64, Vec<u8>)>],
    bases: &[(String, u64)],
) -> String {
    let mut t = String::new();
    for h in headers {
        let _ = writeln!(t, "#include <{h}>");
    }
    t.push_str("#include <relift/mods.h>\n");
    for (m, d) in data.iter().enumerate() {
        for (j, (_, b)) in d.iter().enumerate() {
            let _ = writeln!(
                t,
                "static const uint8_t bytes{m}_{j}[] = {{ {} }};",
                c_bytes(b)
            );
        }
        let _ = writeln!(
            t,
            "static const rl_mod_data data{m}[] = {{ {} {{ 0, 0, 0 }} }};",
            d.iter()
                .enumerate()
                .map(|(j, (a, b))| format!("{{ UINT64_C({a:#x}), {}u, bytes{m}_{j} }},", b.len()))
                .collect::<String>()
        );
    }
    for (m, b) in list.iter().enumerate() {
        let _ = writeln!(t, "static const char *const hooks{m}[] = {{");
        for h in b.source.iter().flat_map(|s| &s.scanned.hooks) {
            // check_targets has verified the module; use the same placement as the hook unit.
            if let Some((name, base)) = bases.iter().find(|(name, _)| *name == h.module) {
                let _ = writeln!(
                    t,
                    "    {},",
                    relift_guest::c_string(&format!(
                        "{} {name}+{:#x} at {:#x}",
                        h.symbol(m),
                        h.offset,
                        base.wrapping_add(h.offset)
                    ))
                );
            }
        }
        t.push_str("    0\n};\n");
    }
    t.push_str("static const rl_mod list[] = {\n");
    for (m, b) in list.iter().enumerate() {
        let _ = writeln!(
            t,
            "    {{ {}, {}u, data{m}, {}u, hooks{m} }},",
            relift_guest::c_string(&b.key()),
            data.get(m).map_or(0, Vec::len),
            u8::from(b.live)
        );
    }
    // check_requires resolved names against the entire list, including forward references.
    let indices: BTreeMap<_, _> = list.iter().enumerate().map(|(i, m)| (&m.name, i)).collect();
    t.push_str("};\nstatic const rl_mod_requirement requirements[] = {\n");
    let mut count = 0usize;
    for (i, m) in list.iter().enumerate() {
        for name in &m.requires {
            let _ = writeln!(t, "    {{ {i}u, {}u }},", indices[name]);
            count += 1;
        }
    }
    t.push_str("    { 0, 0 }\n");
    let pairs = exclusive_pairs(list);
    let _ = writeln!(
        t,
        "}};\nstatic const uint16_t exclusive[] = {{ {} 0 }};\nconst rl_mods {TABLE};\nconst rl_mods {TABLE} = {{ RL_MODS_ABI_V2, sizeof(rl_mod), {}u, list, {}u, exclusive, {count}u, requirements }};",
        pairs
            .iter()
            .map(|(i, j)| format!("{i}u, {j}u,"))
            .collect::<String>(),
        list.len(),
        pairs.len()
    );
    t
}

#[cfg(test)]
mod tests {
    use super::*;

    fn b(name: &str, exclusive: &[&str], after: &[&str]) -> Bundled {
        Bundled {
            ui: relift_info::SettingUi::default(),
            name: name.into(),
            label: name.into(),
            description: String::new(),
            default: false,
            requires: Vec::new(),
            exclusive: exclusive.iter().map(|s| s.to_string()).collect(),
            after: after.iter().map(|s| s.to_string()).collect(),
            patches: Vec::new(),
            source: None,
            helpers: Vec::new(),
            hash: String::new(),
            live: false,
            extra_memory_mib: ModMemory::Fixed(0),
            hidden: false,
        }
    }

    #[test]
    fn mods_on_one_function_need_exclusive_or_after() {
        let label = |e: u64| format!("f{e:x}");
        let none = BTreeMap::new();
        let t = BTreeMap::from([(0x10, vec![0, 1])]);
        let list = [b("a", &[], &[]), b("b", &[], &[])];
        let e = swaps(&list, &t, &none, &label)
            .expect_err("refused")
            .to_string();
        assert!(e.contains("a and b both patch f10"), "{e}");
        let list = [b("a", &[], &[]), b("b", &[], &["a"])];
        assert_eq!(swaps(&list, &t, &none, &label).expect("ordered").len(), 1);
        let list = [b("a", &["b"], &[]), b("b", &[], &[])];
        let s = swaps(&list, &t, &none, &label).expect("exclusive");
        assert_eq!(s[0].mods, vec![0, 1]);
    }

    #[test]
    fn any_number_of_mods_may_patch_and_hook_one_function_in_declared_order() {
        let label = |e: u64| format!("f{e:x}");
        let names: Vec<String> = (0..300).map(|k| format!("m{k}")).collect();
        let list: Vec<Bundled> = names
            .iter()
            .enumerate()
            .map(|(k, n)| {
                let after: Vec<&str> = names[..k].iter().map(String::as_str).collect();
                b(n, &[], &after)
            })
            .collect();
        let every: Vec<usize> = (0..300).collect();
        let hooked = BTreeMap::from([(0x10, every.clone())]);
        let s = swaps(&list, &BTreeMap::new(), &hooked, &label).expect("many hooks");
        assert_eq!(s.len(), 1);
        assert_eq!(s[0].hooked, every);
        assert!(s[0].mods.is_empty());
        let unordered: Vec<Bundled> = names.iter().map(|n| b(n, &[], &[])).collect();
        let e = swaps(&unordered, &BTreeMap::new(), &hooked, &label)
            .expect_err("unordered")
            .to_string();
        assert!(e.contains("m0 and m1 both patch f10"), "{e}");
        let patched = BTreeMap::from([(0x10, every.clone())]);
        let s = swaps(&list, &patched, &BTreeMap::new(), &label).expect("many patches");
        assert_eq!(s[0].mods, every);
        let mixed = BTreeMap::from([(0x10, vec![0, 1, 2, 3, 4, 5])]);
        let s = swaps(&list, &BTreeMap::from([(0x10, vec![1, 3])]), &mixed, &label)
            .expect("patchers and hookers");
        assert_eq!(
            (s[0].mods.clone(), s[0].hooked.clone()),
            (vec![1, 3], vec![0, 2, 4, 5])
        );
    }

    #[test]
    fn saved_order_prefers_ready_mods_without_turning_requires_into_after() {
        let nonce = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let dir = std::env::temp_dir().join(format!(
            "relift-bundled-order-{}-{nonce}",
            std::process::id()
        ));
        crate::paths::private_dir(&dir).unwrap();
        std::fs::create_dir(dir.join(".relift-mods")).unwrap();
        relift_cache::write_if_changed(&dir.join("a.c"), b"RL_HOOK(main, 0x10) {}\n").unwrap();
        let game = toml::from_str(
            r#"
            [[mods.bundled]]
            name = "base"
            source = "a.c"
            [[mods.bundled]]
            name = "late"
            source = "a.c"
            after = ["base"]
            [[mods.bundled]]
            name = "early"
            source = "a.c"
            requires = ["base"]
            [[mods.bundled]]
            name = "debug"
            source = "a.c"
            hidden = true
            [[mods.bundled]]
            name = "extra"
            source = "a.c"
            "#,
        )
        .unwrap();
        let names = || {
            read(&game, &dir, "")
                .unwrap()
                .into_iter()
                .map(|m| m.name)
                .collect::<Vec<_>>()
        };
        let declared = ["base", "late", "early", "debug", "extra"];
        assert_eq!(names(), declared);
        let order = dir.join(".relift-mods/bundled-order.json");
        relift_cache::write_if_changed(&order, b"not json").unwrap();
        assert_eq!(names(), declared);
        relift_cache::write_if_changed(
            &order,
            br#"["debug","gone","late","early","base","early"]"#,
        )
        .unwrap();
        assert_eq!(names(), ["early", "base", "late", "debug", "extra"]);
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_mod_needs_a_patch_or_a_source_with_hooks() {
        let dir = std::env::temp_dir().join(format!("relift-bundled-src-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(dir.join("mods")).expect("dir");
        let read_toml = |t: &str| {
            let game: toml::Table = toml::from_str(t).expect("toml");
            read(&game, &dir, "")
        };
        let e = read_toml("[[mods.bundled]]\nname = \"a\"\n").expect_err("nothing");
        assert!(
            e.to_string()
                .contains("a source (a C file of hooks) or both"),
            "{e}"
        );
        relift_cache::write_if_changed(
            &dir.join("mods/a.c"),
            "#include <relift/mod.h>\n".as_bytes(),
        )
        .expect("write");
        let e = read_toml("[[mods.bundled]]\nname = \"a\"\nsource = \"mods/a.c\"\n")
            .expect_err("no hooks");
        assert!(e.to_string().contains("mods/a.c has no RL_HOOK"), "{e}");
        relift_cache::write_if_changed(
            &dir.join("mods/a.c"),
            "RL_HOOK(main, 0x10) {}\nRL_HOOK(main, 16) {}\n".as_bytes(),
        )
        .expect("write");
        let e =
            read_toml("[[mods.bundled]]\nname = \"a\"\nsource = \"mods/a.c\"\n").expect_err("dup");
        assert!(
            e.to_string()
                .contains("mods.bundled a:\nmods/a.c:2: a second RL_HOOK"),
            "{e}"
        );
        relift_cache::write_if_changed(
            &dir.join("mods/a.c"),
            "RL_HOOK(main, 0x10) { X[1] = 2; }\n".as_bytes(),
        )
        .expect("write");
        let list =
            read_toml("[[mods.bundled]]\nname = \"a\"\nsource = \"mods/a.c\"\n").expect("ok");
        let s = list[0].source.as_ref().expect("source");
        assert_eq!(s.scanned.hooks[0].offset, 0x10);
        assert!(list[0].patches.is_empty() && !list[0].hash.is_empty());
        assert!(!list[0].live);
        assert_eq!(list[0].extra_memory_mib, ModMemory::Fixed(0));
        let request = "[[mods.bundled]]\nname = 'a'\nsource = 'mods/a.c'\nextra-memory-mib = 128\n";
        assert_eq!(
            read_toml(request).unwrap()[0].extra_memory_mib,
            ModMemory::Fixed(128)
        );
        let scaled = r#"[[mods.bundled]]
name = 'a'
source = 'mods/a.c'
extra-memory-mib = { setting = 'distance', values = { '1' = 0, '8' = 320, '4' = 192 } }
[settings.distance]
mod = 'a'
type = 'float'
min = 1
max = 8
"#;
        let list = read_toml(scaled).expect("scaled memory");
        assert_eq!(
            list[0].extra_memory_mib,
            ModMemory::Scaled {
                key: "distance".into(),
                steps: vec![(1., 0), (4., 192), (8., 320)],
            }
        );
        assert!(read_toml(&scaled.replace("'float'", "'int'")).is_ok());
        for (from, to) in [
            ("'8' = 320", "'8' = -1"),
            ("'8' = 320", "'8' = 1.5"),
            ("'8' = 320", "'8' = 4294967296"),
            ("'8'", "'nan'"),
            ("'8'", "'4.0'"),
            ("'8'", "'7'"),
            ("'distance'", "'missing'"),
            ("mod = 'a'", "mod = 'b'"),
            ("'float'", "'bool'"),
            ("min = 1", "apply = 'live'"),
            ("source =", "apply = 'live'\nsource ="),
        ] {
            assert!(read_toml(&scaled.replace(from, to)).is_err(), "{to}");
        }
        assert!(read_toml(&format!("{request}apply = 'live'")).is_err());
        for value in ["-1", "1.5", "4294967296", "true"] {
            let text = format!(
                r#"[[mods.bundled]]
name = "a"
source = "mods/a.c"
extra-memory-mib = {value}
"#
            );
            let err = read_toml(&text).expect_err("invalid memory request");
            assert!(err.to_string().contains("extra-memory-mib"), "{err}");
        }
        let live =
            read_toml("[[mods.bundled]]\nname = \"a\"\nsource = \"mods/a.c\"\napply = \"live\"\n")
                .expect("live");
        assert!(live[0].live);
        let e =
            read_toml("[[mods.bundled]]\nname = \"a\"\nsource = \"mods/a.c\"\napply = \"now\"\n")
                .expect_err("refused");
        assert!(
            e.to_string().contains("apply is \"start\" or \"live\""),
            "{e}"
        );
        let two = "[[mods.bundled]]\nname = \"tools\"\nsource = \"mods/a.c\"\n[[mods.bundled]]\nname = \"fly\"\nsource = \"mods/a.c\"\npage = \"Debug\"\nsection = \"Player\"\norder = 30\nhelp = \"Up and away\"\nmod = \"tools\"\n";
        let list = read_toml(two).expect("rows");
        let u = &list[1].ui;
        assert_eq!(
            (
                u.page.as_str(),
                u.section.as_str(),
                u.order,
                u.help.as_str(),
                u.owner.as_str()
            ),
            ("Debug", "Player", 30, "Up and away", "tools")
        );
        let s = crate::mods::info_section(&[], &list).1;
        assert_eq!(s[1].key, "mod.fly");
        assert_eq!(s[1].ui.owner, "tools");
        let e = read_toml(&two.replace("mod = \"tools\"", "mod = \"tool\"")).expect_err("unknown");
        assert!(e.to_string().contains("mod names unknown mod tool"), "{e}");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn mods_c_names_each_hook_and_its_guest_address() {
        let mut reg = b("reg", &[], &[]);
        let text = "RL_HOOK(main, 0x34) {}\nRL_HOOK_RETURN(sub, 0x30) {}\n";
        reg.source = Some(ModSource {
            file: "reg.c".into(),
            text: text.into(),
            scanned: hooks::scan("reg.c", text, &super::super::cpus::A64).expect("scan"),
        });
        let c = mods_c(
            &[],
            &[reg],
            &[Vec::new()],
            &[("main".into(), 0x1000), ("sub".into(), 0x3000)],
        );
        assert!(
            c.contains("rl_hook_0_at_main_0x34 main+0x34 at 0x1034"),
            "{c}"
        );
        assert!(
            c.contains("rl_hook_0_return_sub_0x30 sub+0x30 at 0x3030"),
            "{c}"
        );
    }

    #[test]
    fn mods_c_keeps_direct_requirements_in_both_directions_of_declaration_order() {
        let mut list = [b("a", &[], &[]), b("b", &[], &[]), b("c", &[], &[])];
        list[0].requires.push("c".into());
        list[2].requires.push("b".into());
        let c = mods_c(&[], &list, &[vec![], vec![], vec![]], &[]);
        assert!(c.contains("{ 0u, 2u },\n    { 2u, 1u },"), "{c}");
        assert!(c.contains("exclusive, 2u, requirements"), "{c}");
    }

    #[test]
    fn mods_c_lists_the_mods_and_their_data() {
        let mut list = [b("a", &["b"], &[]), b("b", &[], &[])];
        list[1].live = true;
        let c = mods_c(
            &["relift/arm64/abi.h"],
            &list,
            &[vec![(0x8000_0010, vec![1, 2])], Vec::new()],
            &[],
        );
        assert!(!c.contains("slot"), "{c}");
        assert!(c.contains("{ UINT64_C(0x80000010), 2u, bytes0_0 },"), "{c}");
        assert!(c.contains("{ \"mod.a\", 1u, data0, 0u, hooks0 },"), "{c}");
        assert!(c.contains("{ \"mod.b\", 0u, data1, 1u, hooks1 },"), "{c}");
        assert!(
            c.contains(
                "rl_mods_bundled_v2 = { RL_MODS_ABI_V2, sizeof(rl_mod), 2u, list, 1u, exclusive, 0u, requirements };"
            ),
            "{c}"
        );
    }

    #[test]
    fn combine_applies_each_mod_over_its_ranges_in_order() {
        let base = vec![0u8; 4];
        let m = |at: usize, v: u8| {
            let mut image = base.clone();
            image[at] = v;
            Some(ModImage {
                ranges: std::iter::once(at as u64..at as u64 + 1).collect(),
                image,
            })
        };
        let mods = [m(1, 5), m(1, 6), m(3, 7)];
        assert_eq!(combine(&base, &mods, &[0, 2]), [0, 5, 0, 7]);
        assert_eq!(combine(&base, &mods, &[0, 1]), [0, 6, 0, 0]);
    }
}
