//! A bundled mod's tuning settings and the player's values for one project.
//! The schema is the CLI's (`relift mods list --json`); values live in the project and reach the game
//! through `--relift-settings` at launch, so no rebuild is ever needed to change one.
use serde::Deserialize;
use serde_json::Value;
use std::{
    collections::BTreeMap,
    fs, io,
    path::{Path, PathBuf},
};

const FILE: &str = "options.json";

#[derive(Debug, Clone, PartialEq)]
pub(crate) enum Kind {
    Bool,
    Choice(Vec<(String, String)>),
    Range {
        min: f64,
        max: f64,
        step: f64,
        whole: bool,
        unit: String,
    },
}

#[derive(Debug, Clone, PartialEq)]
pub(crate) struct Opt {
    pub key: String,
    pub label: String,
    pub text: String,
    pub live: bool,
    pub default: Value,
    pub kind: Kind,
    pub(crate) switch: Option<(usize, std::sync::Arc<[Switch]>)>,
}

#[derive(Debug, Clone, PartialEq)]
pub(crate) struct Bundled {
    pub name: String,
    pub key: String,
    pub label: String,
    pub description: String,
    pub on: bool,
    pub options: Vec<Opt>,
    index: usize,
    switches: std::sync::Arc<[Switch]>,
}

#[derive(Debug, PartialEq)]
pub(crate) struct Switch {
    key: String,
    on: bool,
    requires: Vec<usize>,
    exclusive: Vec<usize>,
}

#[derive(Deserialize)]
struct Doc {
    #[serde(default)]
    bundled: Vec<Mod>,
    #[serde(default)]
    settings: Vec<Raw>,
}
#[derive(Deserialize)]
struct Mod {
    name: String,
    key: String,
    #[serde(default)]
    label: String,
    #[serde(default)]
    description: String,
    #[serde(default)]
    hidden: bool,
    #[serde(default)]
    requires: Vec<String>,
    #[serde(default)]
    exclusive: Vec<String>,
}
#[derive(Deserialize)]
struct Raw {
    key: String,
    #[serde(default)]
    label: String,
    #[serde(default)]
    description: String,
    #[serde(default)]
    help: String,
    #[serde(default)]
    apply: String,
    default: Value,
    #[serde(rename = "type", default)]
    kind: String,
    #[serde(default)]
    min: Option<f64>,
    #[serde(default)]
    max: Option<f64>,
    #[serde(default)]
    step: Option<f64>,
    #[serde(default)]
    choices: Vec<String>,
    #[serde(default)]
    choice_labels: Vec<String>,
    #[serde(default, rename = "mod")]
    owner: String,
    #[serde(default)]
    audience: String,
    #[serde(default)]
    number_format: String,
    #[serde(default)]
    order: i64,
}

/// Use the executable's keys and defaults; only the recipe carries the links.
pub(crate) fn build_inventory(
    bytes: &[u8],
    keys: &[String],
    settings: &[relift_info::Setting],
) -> Result<Vec<u8>, String> {
    let doc: toml::Table = toml::from_slice(bytes).map_err(|e| e.to_string())?;
    let rows = doc
        .get("mods")
        .and_then(|m| m.get("bundled"))
        .and_then(toml::Value::as_array);
    let mut bundled = Vec::new();
    for key in keys {
        let name = key.strip_prefix("mod.").ok_or("Invalid bundled mod key.")?;
        let row = rows
            .into_iter()
            .flatten()
            .find(|m| m.get("name").and_then(toml::Value::as_str) == Some(name))
            .ok_or("Bundled mods have changed. Rebuild this project.")?;
        let hidden = row.get("hidden").and_then(toml::Value::as_bool) == Some(true);
        let Some(setting) = settings
            .iter()
            .find(|s| &s.key == key && s.default.is_boolean())
        else {
            // Older builds can omit hidden switches. References to these
            // still fail validation rather than enabling an unknown key.
            if hidden {
                continue;
            }
            return Err("Missing bundled mod setting.".into());
        };
        let mut item = serde_json::json!({"key":key, "name":name, "label":setting.label, "description":setting.description, "hidden":hidden});
        for field in ["requires", "exclusive"] {
            if let Some(names) = row.get(field) {
                item[field] = serde_json::to_value(names).map_err(|e| e.to_string())?;
            }
        }
        bundled.push(item);
    }
    serde_json::to_vec(&serde_json::json!({"bundled":bundled,"settings":settings}))
        .map_err(|e| e.to_string())
}

/// Resolve names before hiding rows or applying the player's display order.
fn dependencies(doc: &Doc) -> io::Result<std::sync::Arc<[Switch]>> {
    let mods = &doc.bundled;
    let names: BTreeMap<_, _> = mods.iter().enumerate().map(|(i, m)| (&m.name, i)).collect();
    if names.len() != mods.len() {
        return Err(io::Error::other("Duplicate bundled mod name"));
    }
    let mut switches = Vec::new();
    for m in mods {
        let resolve = |names_in: &[String]| {
            names_in
                .iter()
                .map(|name| {
                    names.get(name).copied().ok_or_else(|| {
                        io::Error::other(format!("{} references unknown mod {name}", m.name))
                    })
                })
                .collect::<io::Result<Vec<_>>>()
        };
        switches.push(Switch {
            key: m.key.clone(),
            on: doc
                .settings
                .iter()
                .find(|s| s.key == m.key)
                .is_some_and(|s| s.default == Value::Bool(true)),
            requires: resolve(&m.requires)?,
            exclusive: resolve(&m.exclusive)?,
        });
    }
    for (i, s) in switches.iter().enumerate() {
        if s.requires.is_empty() {
            continue;
        }
        let mut selected = requirements(&switches, i);
        if selected[i] {
            return Err(io::Error::other(format!(
                "Dependency cycle involving {}",
                s.key
            )));
        }
        selected[i] = true;
        check_exclusions(&switches, &selected)?;
    }
    Ok(switches.into())
}

/// Iterative so a long recipe cannot exhaust the stack. A root reachable
/// from itself signals a cycle; shared prerequisites are visited once.
fn requirements(switches: &[Switch], root: usize) -> Vec<bool> {
    let mut pending = switches[root].requires.clone();
    let mut seen = vec![false; switches.len()];
    while let Some(i) = pending.pop() {
        if !seen[i] {
            seen[i] = true;
            pending.extend(&switches[i].requires);
        }
    }
    seen
}

fn check_exclusions(switches: &[Switch], selected: &[bool]) -> io::Result<()> {
    for (i, s) in switches.iter().enumerate() {
        if selected[i] {
            if let Some(&j) = s.exclusive.iter().find(|&&j| selected[j]) {
                return Err(io::Error::other(format!(
                    "{} conflicts with {}",
                    s.key, switches[j].key
                )));
            }
        }
    }
    Ok(())
}

/// Parse the CLI's inventory. A setting with an owner belongs to that mod; the mod's own switch (its key) is
/// the checkbox, never an option.
pub(crate) fn parse(json: &[u8]) -> io::Result<Vec<Bundled>> {
    Ok(inventory(json)?.0)
}

pub(crate) fn inventory(json: &[u8]) -> io::Result<(Vec<Bundled>, std::sync::Arc<[Switch]>)> {
    let mut doc: Doc = serde_json::from_slice(json)?;
    let switches = dependencies(&doc)?;
    doc.settings
        .retain(|s| !doc.bundled.iter().any(|m| m.hidden && m.key == s.key));
    let catalog = doc
        .bundled
        .into_iter()
        .enumerate()
        .filter(|(_, m)| !m.hidden)
        .map(|(index, m)| {
            let mut owned: Vec<&Raw> = doc
                .settings
                .iter()
                .filter(|s| s.owner == m.name && s.key != m.key && s.audience != "debug")
                .collect();
            owned.sort_by_key(|s| s.order);
            let options = owned
                .into_iter()
                .filter_map(|s| {
                    let kind = match s.kind.as_str() {
                        "bool" => Kind::Bool,
                        "enum" if !s.choices.is_empty() => Kind::Choice(
                            s.choices
                                .iter()
                                .enumerate()
                                .map(|(i, c)| {
                                    let l = s.choice_labels.get(i).filter(|l| !l.is_empty());
                                    (c.clone(), l.unwrap_or(c).clone())
                                })
                                .collect(),
                        ),
                        "int" | "float" => Kind::Range {
                            min: s.min?,
                            max: s.max?,
                            step: s.step.filter(|v| *v > 0.).unwrap_or(1.),
                            whole: s.kind == "int",
                            // No format at all: a float keeps up to two decimals, never rounds to a whole.
                            unit: if s.kind == "float"
                                && !s.number_format.chars().any(|c| c.is_ascii_digit())
                            {
                                format!("0.00{}", s.number_format)
                            } else {
                                s.number_format.clone()
                            },
                        },
                        _ => return None,
                    };
                    Some(Opt {
                        switch: switches
                            .iter()
                            .position(|m| m.key == s.key)
                            .map(|i| (i, switches.clone())),
                        key: s.key.clone(),
                        label: if s.label.is_empty() {
                            s.key.clone()
                        } else {
                            s.label.clone()
                        },
                        text: if s.help.is_empty() {
                            s.description.clone()
                        } else {
                            s.help.clone()
                        },
                        live: s.apply == "live",
                        default: s.default.clone(),
                        kind,
                    })
                })
                .collect();
            Bundled {
                label: if m.label.is_empty() {
                    m.name.clone()
                } else {
                    m.label
                },
                on: switches[index].on,
                index,
                switches: switches.clone(),
                name: m.name,
                key: m.key,
                description: m.description,
                options,
            }
        })
        .collect();
    Ok((catalog, switches))
}

pub(crate) fn load(cli: &Path, project: &Path) -> io::Result<Vec<Bundled>> {
    let out = relift_proc::command(cli)
        .current_dir(project)
        .args(["mods", "list", "--json"])
        .output()?;
    if !out.status.success() {
        return Err(io::Error::other(
            String::from_utf8_lossy(&out.stderr).trim().to_string(),
        ));
    }
    parse(&out.stdout)
}

impl Switch {
    fn saved(&self, map: &BTreeMap<String, Value>) -> io::Result<Option<bool>> {
        match map.get(&self.key) {
            None => Ok(None),
            Some(Value::Bool(on)) => Ok(Some(*on)),
            Some(_) => Err(io::Error::new(
                io::ErrorKind::InvalidData,
                format!("Expected a boolean for {}", self.key),
            )),
        }
    }
}

fn validate_selection(switches: &[Switch], map: &BTreeMap<String, Value>) -> io::Result<()> {
    let selected = switches
        .iter()
        .map(|s| Ok(s.saved(map)?.unwrap_or(s.on)))
        .collect::<io::Result<Vec<_>>>()?;
    for (i, s) in switches.iter().enumerate() {
        if !selected[i] {
            continue;
        }
        for &j in &s.requires {
            let required = &switches[j];
            if !selected[j] {
                return Err(io::Error::other(format!(
                    "{} requires {}. Enable {} first.",
                    s.key, required.key, required.key
                )));
            }
        }
    }
    check_exclusions(switches, &selected)
}

pub(crate) fn validate_options(switches: &[Switch], options: Option<&[u8]>) -> io::Result<()> {
    let map = options
        .map(serde_json::from_slice)
        .transpose()?
        .unwrap_or_default();
    validate_selection(switches, &map)
}

/// The player's chosen values for one project.
#[derive(Clone)]
pub(crate) struct Values {
    files: Option<std::sync::Arc<dyn crate::platform::Files>>,
    path: PathBuf,
    map: BTreeMap<String, Value>,
}

#[test]
fn upscaler_requires_measured_support_and_shares_the_launch_file() {
    let dir = tempfile::tempdir().unwrap();
    let root = dir.path();
    assert!(upscalers(root).is_empty());
    relift_cache::write_if_changed(&root.join("profile.json"), br#"{"dlss_ready":true}"#).unwrap();
    assert_eq!(upscalers(root), [("dlss", "NVIDIA DLSS")]);
    relift_cache::write_if_changed(
        &root.join("profile.json"),
        br#"{"fsr4_ready":true,"xess_ready":true,"dlss_ready":false}"#,
    )
    .unwrap();
    assert_eq!(
        upscalers(root),
        [("fsr4", "AMD FSR 4"), ("xess", "Intel XeSS")]
    );
    let mut values = Values::open(root).unwrap();
    values
        .map
        .insert("mod.already_set".into(), Value::Bool(true));
    values.set_upscaler("xess").unwrap();
    let args = launch_args(&root.join("build/host/game"));
    assert_eq!(args.len(), 2);
    let read = Values::open(root).unwrap();
    assert_eq!(read.upscaler(), Some("xess"));
    assert_eq!(read.map["mod.already_set"], Value::Bool(true));
}

pub(crate) fn upscalers(root: &Path) -> Vec<(&'static str, &'static str)> {
    let Some(profile) = fs::read(root.join("profile.json"))
        .ok()
        .and_then(|bytes| serde_json::from_slice::<Value>(&bytes).ok())
    else {
        return Vec::new();
    };
    [
        ("dlss", "NVIDIA DLSS"),
        ("fsr4", "AMD FSR 4"),
        ("xess", "Intel XeSS"),
    ]
    .into_iter()
    .filter(|(key, _)| profile[format!("{key}_ready")] == true)
    .collect()
}

impl Values {
    /// Browser saves replace only explicit overrides, including hidden switches.
    pub(crate) fn switch_overrides(&self, switches: &[Switch]) -> io::Result<Vec<u8>> {
        let mut overrides = BTreeMap::new();
        for switch in switches {
            if let Some(enabled) = switch.saved(&self.map)? {
                overrides.insert(&switch.key, enabled);
            }
        }
        Ok(serde_json::to_vec(&overrides)?)
    }

    pub fn upscaler(&self) -> Option<&str> {
        self.map.get("picture.upscaler")?.as_str()
    }
    pub fn set_upscaler(&mut self, mode: &str) -> io::Result<()> {
        self.map
            .insert("picture.upscaler".into(), Value::from(mode));
        self.save()
    }

    pub fn open(project: &Path) -> io::Result<Self> {
        Self::read(None, project)
    }
    pub fn open_in(
        files: std::sync::Arc<dyn crate::platform::Files>,
        project: &Path,
    ) -> io::Result<Self> {
        Self::read(Some(files), project)
    }
    fn read(
        files: Option<std::sync::Arc<dyn crate::platform::Files>>,
        project: &Path,
    ) -> io::Result<Self> {
        let path = project.join(".relift-mods").join(FILE);
        let map = match files
            .as_ref()
            .map_or_else(|| fs::read(&path), |f| f.read(&path))
        {
            Ok(b) => serde_json::from_slice(&b)?,
            Err(e) if e.kind() == io::ErrorKind::NotFound => BTreeMap::new(),
            Err(e) => return Err(e),
        };
        Ok(Self { files, path, map })
    }
    #[cfg(test)]
    pub fn path(&self) -> &Path {
        &self.path
    }
    pub fn get<'a>(&'a self, o: &'a Opt) -> &'a Value {
        self.map.get(&o.key).unwrap_or(&o.default)
    }
    pub fn changed(&self, o: &Opt) -> bool {
        self.get(o) != &o.default
    }
    pub fn is_on(&self, m: &Bundled) -> bool {
        self.map
            .get(&m.key)
            .map_or(m.on, |v| v == &Value::Bool(true))
    }
    pub fn toggle(&mut self, m: &Bundled) -> io::Result<()> {
        let now = !self.is_on(m);
        self.select(&m.switches, m.index, now)
    }
    fn select(&mut self, switches: &[Switch], index: usize, now: bool) -> io::Result<()> {
        let mut next = self.clone();
        // Preserve explicit off even for a default-off prerequisite. A future
        // activation may fill a missing value, but must never reverse that choice.
        let prerequisite = switches.iter().any(|s| s.requires.contains(&index));
        if now == switches[index].on && (now || !prerequisite) {
            next.map.remove(&switches[index].key);
        } else {
            next.map
                .insert(switches[index].key.clone(), Value::Bool(now));
        }
        if now {
            for (required, needed) in switches.iter().zip(requirements(switches, index)) {
                if needed && !required.on {
                    next.map
                        .entry(required.key.clone())
                        .or_insert(Value::Bool(true));
                }
            }
        }
        self.commit_selection(next, switches)
    }
    fn commit_selection(&mut self, next: Self, switches: &[Switch]) -> io::Result<()> {
        validate_selection(switches, &next.map)?;
        next.save()?;
        self.map = next.map;
        Ok(())
    }
    pub fn count(&self, m: &Bundled) -> usize {
        m.options.iter().filter(|o| self.changed(o)).count()
    }
    pub fn set(&mut self, o: &Opt, v: Value) -> io::Result<()> {
        if let Some((index, switches)) = &o.switch {
            return self.select(
                switches,
                *index,
                v.as_bool()
                    .ok_or_else(|| io::Error::other("Expected a boolean mod switch"))?,
            );
        }
        if v == o.default {
            self.map.remove(&o.key);
        } else {
            self.map.insert(o.key.clone(), v);
        }
        self.save()
    }
    pub fn reset(&mut self, m: &Bundled) -> io::Result<()> {
        let mut next = self.clone();
        for o in &m.options {
            next.map.remove(&o.key);
        }
        self.commit_selection(next, &m.switches)
    }
    fn save(&self) -> io::Result<()> {
        if let Some(files) = &self.files {
            return files.write(&self.path, &serde_json::to_vec_pretty(&self.map)?);
        }
        if self.map.is_empty() {
            return match fs::remove_file(&self.path) {
                Err(e) if e.kind() != io::ErrorKind::NotFound => Err(e),
                _ => Ok(()),
            };
        }
        fs::create_dir_all(
            self.path
                .parent()
                .ok_or_else(|| io::Error::other("no folder"))?,
        )?;
        relift_cache::write_if_changed(&self.path, &serde_json::to_vec_pretty(&self.map)?)?;
        Ok(())
    }
    /// What a game launch adds: the file when the player changed anything.
    pub fn launch_args(&self) -> Vec<std::ffi::OsString> {
        if self.map.is_empty() {
            vec![]
        } else {
            vec!["--relift-settings".into(), self.path.clone().into()]
        }
    }
}

const ORDER: &str = "bundled-order.json";

fn order_path(project: &Path) -> PathBuf {
    project.join(".relift-mods").join(ORDER)
}

pub(crate) fn order_snapshot(project: &Path) -> io::Result<Option<Vec<u8>>> {
    match fs::read(order_path(project)) {
        Ok(bytes) => Ok(Some(bytes)),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(e),
    }
}

pub(crate) fn restore_order(project: &Path, bytes: Option<&[u8]>) -> io::Result<()> {
    let path = order_path(project);
    if let Some(bytes) = bytes {
        relift_cache::write_if_changed(&path, bytes)?;
    } else if let Err(e) = fs::remove_file(path) {
        if e.kind() != io::ErrorKind::NotFound {
            return Err(e);
        }
    }
    Ok(())
}

/// The player's order of the bundled mods in this project (names, first to last); empty when never moved.
pub(crate) fn load_order(project: &Path) -> Vec<String> {
    order_snapshot(project)
        .ok()
        .flatten()
        .and_then(|b| serde_json::from_slice(&b).ok())
        .unwrap_or_default()
}

pub(crate) fn save_order(project: &Path, mods: &[Bundled]) -> io::Result<()> {
    let dir = project.join(".relift-mods");
    fs::create_dir_all(&dir)?;
    let names: Vec<_> = mods.iter().map(|m| m.name.as_str()).collect();
    relift_cache::write_if_changed(&dir.join(ORDER), &serde_json::to_vec_pretty(&names)?)?;
    Ok(())
}

/// Put the mods in the saved order; mods the order does not name keep their place after the named ones.
pub(crate) fn apply_order(mods: &mut [Bundled], order: &[String]) {
    mods.sort_by_key(|m| {
        order
            .iter()
            .position(|n| *n == m.name)
            .unwrap_or(usize::MAX)
    });
}

/// Show a number as its setting's `number_format` says: up to that many decimals without trailing zeros,
/// then the unit, `x` drawn as `×` (`0.0x` gives `1.5×` and `1×`).
pub(crate) fn show(format: &str, v: f64) -> String {
    let decimals = format.split_once('.').map_or(0, |(_, r)| {
        r.chars().take_while(char::is_ascii_digit).count()
    });
    let unit: String = format
        .chars()
        .skip_while(|c| c.is_ascii_digit() || *c == '.')
        .collect();
    let mut digits = format!("{v:.decimals$}");
    if digits.contains('.') {
        digits = digits
            .trim_end_matches('0')
            .trim_end_matches('.')
            .to_owned();
    }
    let unit = if unit == "x" { "×" } else { &unit };
    format!("{digits}{unit}")
}

pub(crate) fn checked_launch_args(
    exe: &Path,
    info: &relift_info::Info,
) -> io::Result<Vec<std::ffi::OsString>> {
    let Some(project) = crate::rebuild::project(exe).filter(|_| !info.mods.bundled.is_empty())
    else {
        return Ok(launch_args(exe));
    };
    let bytes = fs::read(project.join("relift.toml"))?;
    let json = build_inventory(&bytes, &info.mods.bundled, &info.settings.game)
        .map_err(io::Error::other)?;
    let switches = dependencies(&serde_json::from_slice(&json)?)?;
    let values = Values::open(project)?;
    validate_selection(&switches, &values.map)?;
    let mut args = values.launch_args();
    args.extend(crate::mods::launch_args(project));
    Ok(args)
}

/// The arguments the player's option values add to launching the build at `exe`; none for a build outside a
/// project folder or one with nothing changed.
pub(crate) fn launch_args(exe: &Path) -> Vec<std::ffi::OsString> {
    let Some(project) = crate::rebuild::project(exe) else {
        return vec![];
    };
    let mut args = Values::open(project)
        .map(|v| v.launch_args())
        .unwrap_or_default();
    args.extend(crate::mods::launch_args(project));
    args
}

#[cfg(test)]
mod tests {
    use super::*;
    const DOC: &str = r#"{"guest":"switch","bundled":[
      {"name":"shadows","label":"Improved shadows","description":"Sharper shadows.","key":"mod.shadows","hash":"x","after":[],"exclusive":[]},
      {"name":"plain","label":"Plain","description":"No tuning.","key":"mod.plain","hash":"y","after":[],"exclusive":[]}],
     "settings":[
      {"key":"mod.shadows","type":"bool","default":true,"apply":"start"},
      {"key":"mod.plain","type":"bool","default":false,"apply":"live"},
      {"key":"shadow.scale","label":"Shadow map scale","help":"1 uses 1024.","type":"enum","choices":["1","2"],"choice_labels":["1 · 1024 px","2 · 2048 px"],"default":"2","apply":"start","mod":"shadows"},
      {"key":"shadow.mult","label":"Shadow distance","type":"float","min":1.0,"max":2.0,"step":0.1,"default":1.5,"apply":"live","mod":"shadows"},
      {"key":"shadow.debug","type":"bool","default":false,"audience":"debug","mod":"shadows"}]}"#;

    #[test]
    fn options_belong_to_their_mod_and_the_switch_is_not_one() {
        let mods = parse(DOC.as_bytes()).unwrap();
        assert_eq!(mods[0].label, "Improved shadows");
        assert!(mods[0].on && !mods[1].on);
        assert!(mods[1].options.is_empty());
        let keys: Vec<_> = mods[0].options.iter().map(|o| o.key.as_str()).collect();
        assert_eq!(keys, ["shadow.scale", "shadow.mult"]);
        assert!(!mods[0].options[0].live && mods[0].options[1].live);
        assert_eq!(
            mods[0].options[0].kind,
            Kind::Choice(vec![
                ("1".into(), "1 · 1024 px".into()),
                ("2".into(), "2 · 2048 px".into())
            ])
        );
    }

    const CHAIN: &str = r#"{"bundled":[
      {"name":"addon","key":"mod.addon","requires":["middle"]},
      {"name":"middle","key":"mod.middle","hidden":true,"requires":["base"]},
      {"name":"base","key":"mod.base"}]}"#;

    #[test]
    fn requires_rejects_invalid_graphs_before_filtering_hidden_mods() {
        for edge in [
            r#"["absent"]"#,
            r#"["middle"]"#,
            r#"["addon"]"#,
            r#""base""#,
            "[2]",
        ] {
            let doc = CHAIN.replace(r#"["base"]"#, edge);
            assert!(parse(doc.as_bytes()).is_err(), "accepted {doc}");
        }
    }

    #[test]
    fn requires_activates_the_whole_chain_in_one_save() {
        let dir = tempfile::tempdir().unwrap();
        let mut mods = parse(CHAIN.as_bytes()).unwrap();
        assert_eq!(mods.len(), 2);
        mods.reverse();
        let mut v = Values::open(dir.path()).unwrap();
        v.toggle(&mods[1]).unwrap();
        let saved = Values::open(dir.path()).unwrap();
        assert!(saved.is_on(&mods[0]));
        assert!(saved.is_on(&mods[1]));
        assert_eq!(saved.map["mod.middle"], true);
    }

    #[test]
    fn requires_never_overrides_an_explicit_off_or_a_required_switch() {
        let dir = tempfile::tempdir().unwrap();
        let mods = parse(CHAIN.as_bytes()).unwrap();
        let mut v = Values::open(dir.path()).unwrap();
        let (addon, base) = (&mods[0], &mods[1]);
        v.toggle(base).unwrap();
        v.toggle(base).unwrap(); // Explicitly off, even though off is also the default.
        let mut v = Values::open(dir.path()).unwrap();
        let before = v.map.clone();
        assert!(v
            .toggle(addon)
            .unwrap_err()
            .to_string()
            .contains("mod.base"));
        assert_eq!(v.map, before);
        assert_eq!(Values::open(dir.path()).unwrap().map, before);
        v.toggle(base).unwrap();
        v.toggle(addon).unwrap();
        let before = v.map.clone();
        assert!(v
            .toggle(base)
            .unwrap_err()
            .to_string()
            .contains("mod.middle"));
        assert_eq!(v.map, before);
        assert_eq!(Values::open(dir.path()).unwrap().map, before);
    }

    #[test]
    fn requires_checks_exclusions_across_the_chain_and_the_current_selection() {
        let impossible = CHAIN.replace(r#""mod.base""#, r#""mod.base","exclusive":["addon"]"#);
        assert!(parse(impossible.as_bytes()).is_err());
        let doc = CHAIN.replace(
            r#""mod.base"}"#,
            r#""mod.base"},{"name":"other","key":"mod.other","exclusive":["base"]}"#,
        );
        let mods = parse(doc.as_bytes()).unwrap();
        let dir = tempfile::tempdir().unwrap();
        let mut v = Values::open(dir.path()).unwrap();
        v.toggle(&mods[2]).unwrap();
        let before = v.map.clone();
        assert!(v.toggle(&mods[0]).is_err());
        assert_eq!(v.map, before);
        assert_eq!(Values::open(dir.path()).unwrap().map, before);
    }

    #[test]
    fn requires_applies_to_switches_presented_as_owned_options() {
        let doc = CHAIN.replace(r#""hidden":true,"#, "").replace(
            r#"{"bundled""#,
            r#"{"settings":[{"key":"mod.middle","mod":"addon","type":"bool","default":false}],"bundled""#,
        );
        let mods = parse(doc.as_bytes()).unwrap();
        let dir = tempfile::tempdir().unwrap();
        let mut v = Values::open(dir.path()).unwrap();
        let option = &mods[0].options[0];
        v.set(option, true.into()).unwrap();
        assert!(v.is_on(&mods[1]));
        assert!(v.is_on(&mods[2]));
        v.toggle(&mods[0]).unwrap();
        assert!(v.set(option, false.into()).is_err());
        assert!(v.reset(&mods[0]).is_err());
        assert_eq!(v.get(option), true);
    }

    #[test]
    fn switch_overrides_save_hidden_children_and_reset_without_replacing_other_settings() {
        use crate::platform::{BuildCall, BuildInput, BuildKind, Files, MemFiles};
        use crate::web_library::{entries, restore, save_mods, saved_mods, Pending};
        use std::sync::Arc;

        let files = Arc::new(MemFiles::default());
        let root = Path::new("input/project");
        let recipe = "[game]\nguest='gb'\n[[mods.bundled]]\nname='speed'\n\
                      [[mods.bundled]]\nname='turbo'\nmod='speed'\nhidden=true\n";
        let call = BuildCall {
            kind: BuildKind::Game,
            input: BuildInput::Project(vec![("relift.toml".into(), recipe.as_bytes().to_vec())]),
            guest: Some("gb".into()),
            originals: BTreeMap::new(),
            jobs: 1,
        };
        let mut values = Values::open_in(files.clone(), root).unwrap();
        values.map.insert("mod.speed.level".into(), 2.into());
        values.map.insert("mod.old".into(), true.into());
        values.set_upscaler("xess").unwrap();
        Pending::capture(files.as_ref(), root, "Game", &call)
            .publish(files.as_ref(), Path::new("game.wasm"), b"program", None)
            .unwrap()
            .try_recv()
            .unwrap()
            .unwrap();
        let id = entries(files.as_ref()).remove(0).id;
        let saved = saved_mods(files.as_ref(), &id).unwrap().unwrap();
        let speed = &saved.catalog[0];
        let save = |values: &Values, expected: &[u8]| {
            let payload = values.switch_overrides(&saved.switches).unwrap();
            assert_eq!(payload, expected);
            save_mods(files.as_ref(), &id, &payload)
                .unwrap()
                .try_recv()
                .unwrap()
                .unwrap();
            let restored = restore(files.as_ref(), &id).unwrap().options.unwrap();
            let snapshot = Arc::new(MemFiles::default());
            snapshot
                .write(&root.join(".relift-mods/options.json"), &restored)
                .unwrap();
            let cold = Values::open_in(snapshot, root).unwrap();
            assert_eq!(cold.map, values.map);
            assert_eq!(cold.switch_overrides(&saved.switches).unwrap(), expected);
            assert_eq!(
                serde_json::from_slice::<BTreeMap<String, Value>>(&restored).unwrap(),
                values.map
            );
        };
        assert!(speed.options.is_empty());
        values.map.insert("mod.turbo".into(), true.into());
        save(&values, br#"{"mod.turbo":true}"#);

        // A valid snapshot from an old inventory must not reset this build.
        let (old, switches) = inventory(CHAIN.as_bytes()).unwrap();
        let mut stale = Values::open_in(files.clone(), Path::new("old")).unwrap();
        stale.toggle(&old[0]).unwrap();
        let payload = stale.switch_overrides(&switches).unwrap();
        let before = restore(files.as_ref(), &id).unwrap().options;
        let error = save_mods(files.as_ref(), &id, &payload).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::InvalidInput);
        assert_eq!(restore(files.as_ref(), &id).unwrap().options, before);

        values.reset(speed).unwrap();
        save(&values, br#"{"mod.turbo":true}"#);
        assert_eq!(values.upscaler(), Some("xess"));
    }

    #[test]
    fn switch_overrides_include_prerequisites_and_explicit_off_but_not_similar_keys() {
        let (mods, switches) = inventory(CHAIN.as_bytes()).unwrap();
        let dir = tempfile::tempdir().unwrap();
        let mut values = Values::open(dir.path()).unwrap();
        values.map.insert("mod.speed.level".into(), 2.into());
        values.map.insert("mod.base.level".into(), 3.into());
        values.map.insert("mod.old".into(), true.into());
        values.toggle(&mods[1]).unwrap();
        values.toggle(&mods[1]).unwrap();
        assert_eq!(
            values.switch_overrides(&switches).unwrap(),
            br#"{"mod.base":false}"#
        );
        values.toggle(&mods[1]).unwrap();
        values.toggle(&mods[0]).unwrap();
        assert_eq!(
            values.switch_overrides(&switches).unwrap(),
            br#"{"mod.addon":true,"mod.base":true,"mod.middle":true}"#
        );
    }

    #[test]
    fn saved_switches_require_booleans_only_for_bundled_keys() {
        let (_, switches) = inventory(
            br#"{"bundled":[
            {"name":"addon","key":"mod.addon","requires":["base"]},
            {"name":"base","key":"mod.base","hidden":true}
        ]}"#,
        )
        .unwrap();
        let err = validate_options(&switches, Some(br#"{"mod.addon":"true","mod.base":false}"#))
            .unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::InvalidData);
        assert!(err.to_string().contains("mod.addon"));
        for invalid in [
            Value::Null,
            1.into(),
            "false".into(),
            serde_json::json!([]),
            serde_json::json!({}),
        ] {
            let saved = serde_json::to_vec(&serde_json::json!({"mod.base": invalid})).unwrap();
            let err = validate_options(&switches, Some(&saved)).unwrap_err();
            assert_eq!(err.kind(), io::ErrorKind::InvalidData);
            assert!(err.to_string().contains("mod.base"));
        }
        validate_options(
            &switches,
            Some(
                br#"{"mod.addon":true,"mod.base":true,
            "mod.addon.level":2,"picture.upscaler":"xess","mod.old":"true"}"#,
            ),
        )
        .unwrap();
    }

    #[test]
    fn switch_overrides_reject_invalid_switch_types() {
        let (_, switches) = inventory(CHAIN.as_bytes()).unwrap();
        let dir = tempfile::tempdir().unwrap();
        let mut values = Values::open(dir.path()).unwrap();
        for invalid in [Value::Null, 0.into(), "false".into()] {
            values.map.insert("mod.middle".into(), invalid);
            let err = values.switch_overrides(&switches).unwrap_err();
            assert_eq!(err.kind(), io::ErrorKind::InvalidData);
            assert!(err.to_string().contains("mod.middle"));
        }
    }

    #[test]
    fn a_hidden_mod_is_not_listed() {
        let doc = r#"{"bundled":[
          {"name":"probe","label":"Probe","key":"mod.probe","hidden":true},
          {"name":"hfr","label":"High frame rate","key":"mod.hfr"}],
         "settings":[{"key":"mod.probe","type":"bool","default":false,"mod":"hfr"},
          {"key":"mod.hfr","type":"bool","default":false}]}"#;
        let mods = parse(doc.as_bytes()).unwrap();
        assert_eq!(mods.len(), 1);
        assert_eq!(mods[0].name, "hfr");
        assert!(mods[0].options.is_empty());
    }

    #[test]
    fn options_follow_their_order_then_their_key() {
        let doc = r#"{"bundled":[{"name":"s","key":"mod.s"}],"settings":[
          {"key":"a_distance","label":"A","type":"float","min":1.0,"max":2.0,"default":1.0,"order":2,"mod":"s"},
          {"key":"b_scale","label":"B","type":"enum","choices":["1","2"],"default":"2","order":1,"mod":"s"},
          {"key":"c_extra","label":"C","type":"bool","default":false,"mod":"s"},
          {"key":"d_extra","label":"D","type":"bool","default":false,"mod":"s"}]}"#;
        let m = parse(doc.as_bytes()).unwrap();
        let keys: Vec<_> = m[0].options.iter().map(|o| o.key.as_str()).collect();
        assert_eq!(keys, ["c_extra", "d_extra", "b_scale", "a_distance"]);
    }

    #[test]
    fn a_launch_of_a_project_build_carries_the_changed_values() {
        let dir = tempfile::tempdir().unwrap();
        let exe = dir.path().join("build/host/game");
        assert!(launch_args(&exe).is_empty());
        let m = parse(DOC.as_bytes()).unwrap();
        Values::open(dir.path())
            .unwrap()
            .set(&m[0].options[0], Value::from("1"))
            .unwrap();
        let args = launch_args(&exe);
        assert_eq!(args[0], "--relift-settings");
        assert_eq!(
            Path::new(&args[1]),
            dir.path().join(".relift-mods/options.json")
        );
    }

    #[test]
    fn the_players_order_of_bundled_mods_is_kept_in_the_project() {
        let dir = tempfile::tempdir().unwrap();
        assert!(load_order(dir.path()).is_empty());
        let mut mods = parse(DOC.as_bytes()).unwrap();
        mods.reverse();
        save_order(dir.path(), &mods).unwrap();
        let mut again = parse(DOC.as_bytes()).unwrap();
        apply_order(&mut again, &load_order(dir.path()));
        let names: Vec<_> = again.iter().map(|m| m.name.as_str()).collect();
        assert_eq!(names, ["plain", "shadows"]);
        // A mod the saved order does not know stays after the known ones.
        apply_order(&mut again, &["shadows".to_owned()]);
        assert_eq!(again[0].name, "shadows");
    }

    #[test]
    fn a_float_without_a_format_keeps_its_fraction() {
        let doc = r#"{"bundled":[{"name":"s","key":"mod.s"}],"settings":[
          {"key":"d","label":"D","type":"float","min":1.0,"max":2.0,"step":0.25,"default":1.5,"mod":"s"},
          {"key":"n","label":"N","type":"int","min":1,"max":2,"default":2,"mod":"s"}]}"#;
        let m = parse(doc.as_bytes()).unwrap();
        let Kind::Range { unit, .. } = &m[0].options[0].kind else {
            unreachable!()
        };
        assert_eq!(show(unit, 1.5), "1.5");
        assert_eq!(show(unit, 1.25), "1.25");
        assert_eq!(show(unit, 2.0), "2");
        let Kind::Range { unit, .. } = &m[0].options[1].kind else {
            unreachable!()
        };
        assert_eq!(show(unit, 2.0), "2");
    }

    #[test]
    fn numbers_read_as_their_format_says() {
        assert_eq!(show("0.0x", 1.5), "1.5×");
        assert_eq!(show("0.0x", 1.0), "1×");
        assert_eq!(show("0.0x", 2.0), "2×");
        assert_eq!(show("0.00x", 1.25), "1.25×");
        assert_eq!(show("0.00x", 3.0), "3×");
        assert_eq!(show("0.00", 2.0), "2");
        assert_eq!(show("0.00", 2.25), "2.25");
        assert_eq!(show("", 3.0), "3");
        assert_eq!(show("0 px", 1024.0), "1024 px");
    }

    #[test]
    fn values_persist_count_changes_reset_and_feed_the_launch() {
        let dir = tempfile::tempdir().unwrap();
        let mods = parse(DOC.as_bytes()).unwrap();
        let m = &mods[0];
        let mut v = Values::open(dir.path()).unwrap();
        assert!(v.launch_args().is_empty());
        v.set(&m.options[0], Value::from("1")).unwrap();
        assert_eq!((v.count(m), v.changed(&m.options[0])), (1, true));
        assert_eq!(
            Values::open(dir.path()).unwrap().get(&m.options[0]),
            &Value::from("1")
        );
        assert_eq!(v.launch_args().len(), 2);
        v.set(&m.options[0], Value::from("2")).unwrap();
        assert_eq!(v.count(m), 0);
        assert!(!v.path().exists());
        v.set(&m.options[1], Value::from(1.2)).unwrap();
        v.reset(m).unwrap();
        assert_eq!(v.count(m), 0);
        v.toggle(m).unwrap();
        assert!(!v.is_on(m) && !v.launch_args().is_empty());
        v.toggle(m).unwrap();
        assert!(v.is_on(m) && v.launch_args().is_empty());
        assert!(v.launch_args().is_empty());
    }
}
