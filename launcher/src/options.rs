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
}

#[derive(Debug, Clone, PartialEq)]
pub(crate) struct Bundled {
    pub name: String,
    pub key: String,
    pub label: String,
    pub description: String,
    pub on: bool,
    pub options: Vec<Opt>,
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

/// Parse the CLI's inventory. A setting with an owner belongs to that mod; the mod's own switch (its key) is
/// the checkbox, never an option.
pub(crate) fn parse(json: &[u8]) -> io::Result<Vec<Bundled>> {
    let doc: Doc = serde_json::from_slice(json)?;
    Ok(doc
        .bundled
        .into_iter()
        .filter(|m| !m.hidden)
        .map(|m| {
            let switch = doc.settings.iter().find(|s| s.key == m.key);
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
                on: switch.is_some_and(|s| s.default == Value::Bool(true)),
                name: m.name,
                key: m.key,
                description: m.description,
                options,
            }
        })
        .collect())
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

/// The player's chosen values for one project.
#[derive(Debug, Clone, Default, PartialEq)]
pub(crate) struct Values {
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
    pub fn upscaler(&self) -> Option<&str> {
        self.map.get("picture.upscaler")?.as_str()
    }
    pub fn set_upscaler(&mut self, mode: &str) -> io::Result<()> {
        self.map
            .insert("picture.upscaler".into(), Value::from(mode));
        self.save()
    }

    pub fn open(project: &Path) -> io::Result<Self> {
        let path = project.join(".relift-mods").join(FILE);
        let map = match fs::read(&path) {
            Ok(b) => serde_json::from_slice(&b)?,
            Err(e) if e.kind() == io::ErrorKind::NotFound => BTreeMap::new(),
            Err(e) => return Err(e),
        };
        Ok(Self { path, map })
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
        if now == m.on {
            self.map.remove(&m.key);
        } else {
            self.map.insert(m.key.clone(), Value::Bool(now));
        }
        self.save()
    }
    pub fn count(&self, m: &Bundled) -> usize {
        m.options.iter().filter(|o| self.changed(o)).count()
    }
    pub fn set(&mut self, o: &Opt, v: Value) -> io::Result<()> {
        if v == o.default {
            self.map.remove(&o.key);
        } else {
            self.map.insert(o.key.clone(), v);
        }
        self.save()
    }
    pub fn reset(&mut self, m: &Bundled) -> io::Result<()> {
        for o in &m.options {
            self.map.remove(&o.key);
        }
        self.save()
    }
    fn save(&self) -> io::Result<()> {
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

/// The player's order of the bundled mods in this project (names, first to last); empty when never moved.
pub(crate) fn load_order(project: &Path) -> Vec<String> {
    fs::read(project.join(".relift-mods").join(ORDER))
        .ok()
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

    #[test]
    fn a_hidden_mod_is_not_listed() {
        let doc = r#"{"bundled":[
          {"name":"probe","label":"Probe","key":"mod.probe","hidden":true},
          {"name":"hfr","label":"High frame rate","key":"mod.hfr"}],
         "settings":[{"key":"mod.probe","type":"bool","default":false},
          {"key":"mod.hfr","type":"bool","default":false}]}"#;
        let names: Vec<_> = parse(doc.as_bytes())
            .unwrap()
            .into_iter()
            .map(|m| m.name)
            .collect();
        assert_eq!(names, ["hfr"]);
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
