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
//! declared order, each only while its mod is on. Two mods may touch one
//! function only when they are declared exclusive or ordered. Each mod is a
//! bool setting `mod.<name>`.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use std::ops::Range;
use std::path::Path;

use super::{ExefsPatch, hash_files, hooks, user};
use crate::import::BoxError;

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
    /// The mods it is never on together with.
    pub exclusive: Vec<String>,
    /// The mods it applies after.
    pub after: Vec<String>,
    /// Its exefs patches.
    pub patches: Vec<ExefsPatch>,
    /// Its C hooks.
    pub source: Option<ModSource>,
    /// Whether the player switches it while the game runs (`apply =
    /// "live"`), at frame boundaries; else at start only.
    pub live: bool,
    /// Extra application memory in MiB requested at startup.
    pub extra_memory_mib: u32,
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
    /// The file.
    pub path: std::path::PathBuf,
    /// The file as `relift.toml` names it, for messages.
    pub file: String,
    /// The text.
    pub text: String,
    /// Its hooks and the C to compile.
    pub scanned: hooks::Scanned,
}

impl Bundled {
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
/// paths relative to `dir`.
///
/// # Errors
///
/// A mod is malformed, names an unknown or later mod in `after`, an unknown
/// mod in `exclusive`, has an override source (not built yet), or its patch
/// does not read.
pub fn read(game: &toml::Table, dir: &Path, title_id: &str) -> Result<Vec<Bundled>, BoxError> {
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
        let source = match source {
            Some(f) => {
                let path = dir.join(&f);
                let text = std::fs::read_to_string(&path)
                    .map_err(|e| format!("mods.bundled {name}: source {f}: {e}"))?;
                let scanned = hooks::scan(&f, &text, &hooks::a64_register)
                    .map_err(|e| format!("mods.bundled {name}:\n{e}"))?;
                if scanned.hooks.is_empty()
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
                Some(ModSource {
                    path,
                    file: f,
                    text,
                    scanned,
                })
            }
            None => None,
        };
        let hash = match &source {
            None => m.hash.clone(),
            Some(src) => hash_files(&BTreeMap::from([
                ("patch".to_string(), m.hash.as_bytes().to_vec()),
                (src.file.clone(), src.text.as_bytes().to_vec()),
            ])),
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
        let extra_memory_mib = match t.get("extra-memory-mib") {
            None => 0,
            Some(v) => v.as_integer().and_then(|n| u32::try_from(n).ok()).ok_or_else(|| {
                format!("mods.bundled {name}: extra-memory-mib must be a nonnegative whole MiB count")
            })?,
        };
        if live && extra_memory_mib != 0 {
            return Err(format!(
                "mods.bundled {name}: extra-memory-mib requires apply = \"start\""
            )
            .into());
        }
        out.push(Bundled {
            extra_memory_mib,
            ui,
            label: s("label").unwrap_or_else(|| name.clone()),
            description: s("description").unwrap_or_default(),
            default: t
                .get("default")
                .and_then(toml::Value::as_bool)
                .unwrap_or(false),
            exclusive: strings(t, "exclusive", &name)?,
            hidden: t
                .get("hidden")
                .and_then(toml::Value::as_bool)
                .unwrap_or(false),
            after,
            patches: m.patches,
            source,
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
    Ok(out)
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
            .source
            .iter()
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
    /// The mods whose code patches land in it, in declared order.
    pub mods: Vec<usize>,
    /// The mods that only hook it, in declared order: their hooks are in
    /// the function, gated by the mod's switch.
    pub hooked: Vec<usize>,
}

/// The functions bundled mods patch or hook, from each function's entry to
/// the mods (in declared order) whose writes touch it (`patched`) and the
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
const TABLE: &str = "rl_mods_bundled_v1";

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
                    "    \"{} {name}+{:#x} at {:#x}\",",
                    h.symbol(m),
                    h.offset,
                    base.wrapping_add(h.offset)
                );
            }
        }
        t.push_str("    0\n};\n");
    }
    t.push_str("static const rl_mod list[] = {\n");
    for (m, b) in list.iter().enumerate() {
        let _ = writeln!(
            t,
            "    {{ {:?}, {}u, data{m}, {}u, hooks{m} }},",
            b.key(),
            data.get(m).map_or(0, Vec::len),
            u8::from(b.live)
        );
    }
    let pairs = exclusive_pairs(list);
    let _ = writeln!(
        t,
        "}};\nstatic const uint16_t exclusive[] = {{ {} 0 }};\nconst rl_mods {TABLE};\nconst rl_mods {TABLE} = {{ RL_MODS_ABI_V1, sizeof(rl_mod), {}u, list, {}u, exclusive }};",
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
            exclusive: exclusive.iter().map(|s| s.to_string()).collect(),
            after: after.iter().map(|s| s.to_string()).collect(),
            patches: Vec::new(),
            source: None,
            hash: String::new(),
            live: false,
            extra_memory_mib: 0,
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
        assert_eq!(list[0].extra_memory_mib, 0);
        let request = "[[mods.bundled]]\nname = 'a'\nsource = 'mods/a.c'\nextra-memory-mib = 128\n";
        assert_eq!(read_toml(request).unwrap()[0].extra_memory_mib, 128);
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
            path: "reg.c".into(),
            file: "reg.c".into(),
            text: text.into(),
            scanned: hooks::scan("reg.c", text, &hooks::a64_register).expect("scan"),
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
                "rl_mods_bundled_v1 = { RL_MODS_ABI_V1, sizeof(rl_mod), 2u, list, 1u, exclusive };"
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
