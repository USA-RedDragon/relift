//! The component manager: what a release publishes (an index of files), what the user picked,
//! what is installed on this device and which version a game is pinned to.
//!
//! Nothing here chooses for the user. A plan holds exactly the files that match the picks, and
//! nothing is fetched until the picks are handed to the download queue.
use crate::downloads::Item;
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};

/// The host this launcher runs on, in the index's naming (`linux-x64`, `macos-arm64`, ...).
pub fn own_host() -> String {
    let os = std::env::consts::OS;
    let arch = match std::env::consts::ARCH {
        "x86_64" => "x64",
        "aarch64" => "arm64",
        other => other,
    };
    format!("{os}-{arch}")
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Kind {
    /// The relift command line program.
    Cli,
    /// The runtime of one guest for one host.
    Runtime,
}

/// One file in a release.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Component {
    pub kind: Kind,
    pub guest: Option<String>,
    pub host: String,
    pub version: String,
    pub url: String,
    pub size: u64,
    pub sha256: Option<String>,
    pub guest_label: Option<String>,
    pub host_label: Option<String>,
}

impl Component {
    /// Names the component across versions: `relift-cli-linux-x64`, `runtime-gb-linux-x64`.
    pub fn id(&self) -> String {
        match (&self.kind, &self.guest) {
            (Kind::Cli, _) => format!("relift-cli-{}", self.host),
            (Kind::Runtime, g) => {
                format!("runtime-{}-{}", g.as_deref().unwrap_or("any"), self.host)
            }
        }
    }

    /// The name shown to the user.
    pub fn title(&self) -> String {
        let host = self.host_label.as_deref().unwrap_or(&self.host);
        match self.kind {
            Kind::Cli => format!("relift CLI · {host}"),
            Kind::Runtime => format!(
                "{} runtime · {host}",
                self.guest_label
                    .as_deref()
                    .or(self.guest.as_deref())
                    .unwrap_or("Any")
            ),
        }
    }

    fn file_name(&self) -> String {
        self.url
            .rsplit(['/', '\\'])
            .next()
            .filter(|n| !n.is_empty())
            .unwrap_or("download")
            .to_string()
    }
}

#[derive(Deserialize)]
struct Index {
    components: Vec<Component>,
}

/// Compares dotted versions number by number, so 0.10.0 is newer than 0.9.0.
fn version_key(v: &str) -> Vec<u64> {
    v.trim_start_matches('v')
        .split(['.', '-'])
        .map(|p| p.parse().unwrap_or(0))
        .collect()
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Catalog {
    /// The newest version of each component, in index order.
    pub components: Vec<Component>,
}

impl Catalog {
    /// Reads an index. A relative `url` is resolved against `base` (the index's own folder or
    /// address), so a folder holding an index and its files works wherever it is put.
    pub fn parse(text: &str, base: &str) -> Result<Self, String> {
        let index: Index = serde_json::from_str(text)
            .map_err(|e| format!("The components list is not valid: {e}"))?;
        let mut newest: BTreeMap<String, Component> = BTreeMap::new();
        let mut order = Vec::new();
        for mut c in index.components {
            if !c.url.contains("://") && !Path::new(&c.url).is_absolute() {
                c.url = format!("{}/{}", base.trim_end_matches('/'), c.url);
            }
            if let Some(h) = &c.sha256 {
                if h.len() != 64 || !h.bytes().all(|b| b.is_ascii_hexdigit()) {
                    return Err(format!(
                        "{} lists a checksum that is not sha256.",
                        c.title()
                    ));
                }
            }
            let id = c.id();
            match newest.get(&id) {
                Some(old) if version_key(&old.version) >= version_key(&c.version) => {
                    if let Some(kept) = newest.get_mut(&id) {
                        kept.guest_label = kept.guest_label.take().or(c.guest_label);
                        kept.host_label = kept.host_label.take().or(c.host_label);
                    }
                }
                Some(old) => {
                    // A newer entry that leaves out a label keeps the older entry's.
                    c.guest_label = c.guest_label.or_else(|| old.guest_label.clone());
                    c.host_label = c.host_label.or_else(|| old.host_label.clone());
                    newest.insert(id, c);
                }
                None => {
                    order.push(id.clone());
                    newest.insert(id, c);
                }
            }
        }
        Ok(Self {
            components: order
                .into_iter()
                .filter_map(|id| newest.remove(&id))
                .collect(),
        })
    }

    /// Reads an index from a path or `file://` address. Web addresses are fetched by the caller.
    pub fn load(location: &str) -> Result<Self, String> {
        let path = PathBuf::from(location.strip_prefix("file://").unwrap_or(location));
        let text = std::fs::read_to_string(&path)
            .map_err(|e| format!("Could not read {}: {e}", path.display()))?;
        let base = path
            .parent()
            .map_or(String::new(), |p| p.display().to_string());
        Self::parse(&text, &base)
    }

    /// Guests that have a runtime, as (id, label), in index order.
    pub fn guests(&self) -> Vec<(String, String)> {
        let mut seen = BTreeSet::new();
        self.components
            .iter()
            .filter(|c| c.kind == Kind::Runtime)
            .filter_map(|c| {
                let g = c.guest.clone()?;
                seen.insert(g.clone()).then(|| {
                    let label = c.guest_label.clone().unwrap_or_else(|| g.clone());
                    (g, label)
                })
            })
            .collect()
    }

    /// Hosts that have a runtime, as (id, label), in index order.
    pub fn hosts(&self) -> Vec<(String, String)> {
        let mut seen = BTreeSet::new();
        let mut out = Vec::new();
        for c in self.components.iter().filter(|c| c.kind == Kind::Runtime) {
            if seen.insert(c.host.clone()) {
                let label = c.host_label.clone().unwrap_or_else(|| c.host.clone());
                out.push((c.host.clone(), label));
            }
        }
        out
    }
}

/// What the user ticked.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Selection {
    /// The relift CLI for this device.
    pub cli: bool,
    pub guests: BTreeSet<String>,
    pub hosts: BTreeSet<String>,
}

/// What would be fetched for a selection.
#[derive(Debug, Default, PartialEq)]
pub struct Plan {
    pub fetch: Vec<Component>,
    /// Picked and already installed at this version.
    pub installed: Vec<Component>,
}

impl Plan {
    pub fn bytes(&self) -> u64 {
        self.fetch.iter().map(|c| c.size).sum()
    }
}

/// The files for `selection`: the CLI for `host` if asked, and a runtime for every picked guest
/// on every picked host. A runtime is never planned for a guest or host that was not picked.
pub fn plan(catalog: &Catalog, selection: &Selection, host: &str, have: &Installed) -> Plan {
    let mut plan = Plan::default();
    for c in &catalog.components {
        let wanted = match c.kind {
            Kind::Cli => selection.cli && c.host == host,
            Kind::Runtime => {
                c.guest
                    .as_ref()
                    .is_some_and(|g| selection.guests.contains(g))
                    && selection.hosts.contains(&c.host)
            }
        };
        if !wanted {
            continue;
        }
        if have.has(&c.id(), &c.version) {
            plan.installed.push(c.clone());
        } else {
            plan.fetch.push(c.clone());
        }
    }
    plan
}

/// Where a component's file lives once installed.
pub fn dest(root: &Path, c: &Component) -> PathBuf {
    root.join(c.id()).join(&c.version).join(c.file_name())
}

/// The queue item for a component.
pub fn item(root: &Path, c: &Component) -> Item {
    Item {
        name: c.title(),
        url: c.url.clone(),
        size: Some(c.size),
        sha256: c.sha256.clone(),
        dest: dest(root, c),
    }
}

/// One installed version.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Present {
    pub id: String,
    pub version: String,
    pub kind: Kind,
    pub title: String,
    /// Bytes on disk.
    pub size: u64,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Installed(pub Vec<Present>);

#[derive(Serialize, Deserialize)]
struct Record {
    kind: Kind,
    title: String,
}

const RECORD: &str = "component.json";

impl Installed {
    pub fn has(&self, id: &str, version: &str) -> bool {
        self.0.iter().any(|p| p.id == id && p.version == version)
    }

    /// Versions of one component, newest first.
    pub fn versions(&self, id: &str) -> Vec<&Present> {
        let mut v: Vec<&Present> = self.0.iter().filter(|p| p.id == id).collect();
        v.sort_by_key(|p| std::cmp::Reverse(version_key(&p.version)));
        v
    }

    /// Reads what `root` holds. A folder without a record, or without its file, is not listed.
    pub fn scan(root: &Path) -> Self {
        let mut found = Vec::new();
        let Ok(ids) = std::fs::read_dir(root) else {
            return Self::default();
        };
        for id in ids.flatten().filter(|e| e.path().is_dir()) {
            let Ok(versions) = std::fs::read_dir(id.path()) else {
                continue;
            };
            for v in versions.flatten().filter(|e| e.path().is_dir()) {
                let dir = v.path();
                let Some(record) = std::fs::read_to_string(dir.join(RECORD))
                    .ok()
                    .and_then(|t| serde_json::from_str::<Record>(&t).ok())
                else {
                    continue;
                };
                let size: u64 = std::fs::read_dir(&dir)
                    .into_iter()
                    .flatten()
                    .flatten()
                    .filter(|e| e.file_name() != RECORD)
                    .filter_map(|e| e.metadata().ok())
                    .filter(|m| m.is_file())
                    .map(|m| m.len())
                    .sum();
                if size == 0 {
                    continue;
                }
                found.push(Present {
                    id: id.file_name().to_string_lossy().into(),
                    version: v.file_name().to_string_lossy().into(),
                    kind: record.kind,
                    title: record.title,
                    size,
                });
            }
        }
        found.sort_by(|a, b| a.title.cmp(&b.title).then(a.version.cmp(&b.version)));
        Self(found)
    }
}

/// Records that `c` finished downloading, so a scan lists it.
pub fn record_installed(root: &Path, c: &Component) -> std::io::Result<()> {
    let record = Record {
        kind: c.kind,
        title: c.title(),
    };
    let text = serde_json::to_string_pretty(&record).map_err(std::io::Error::other)?;
    relift_cache::write_if_changed(&dest(root, c).with_file_name(RECORD), text.as_bytes())?;
    Ok(())
}

/// Removes one installed version from disk and from every pin that named it.
pub fn remove(root: &Path, id: &str, version: &str) -> std::io::Result<()> {
    let dir = root.join(id).join(version);
    if dir.is_dir() {
        std::fs::remove_dir_all(&dir)?;
    }
    if std::fs::read_dir(root.join(id)).is_ok_and(|mut d| d.next().is_none()) {
        let _ = std::fs::remove_dir(root.join(id));
    }
    let mut pins = Pins::load(root);
    pins.forget(id, version);
    pins.save(root)
}

/// Which version of a runtime a game uses, when the user chose one. A game without a pin uses
/// the newest installed version.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct Pins(BTreeMap<String, BTreeMap<String, String>>);

const PINS: &str = "pins.json";

impl Pins {
    pub fn load(root: &Path) -> Self {
        std::fs::read_to_string(root.join(PINS))
            .ok()
            .and_then(|t| serde_json::from_str(&t).ok())
            .unwrap_or_default()
    }

    pub fn save(&self, root: &Path) -> std::io::Result<()> {
        let text = serde_json::to_string_pretty(self).map_err(std::io::Error::other)?;
        relift_cache::write_if_changed(&root.join(PINS), text.as_bytes())?;
        Ok(())
    }

    pub fn pin(&mut self, game: &str, id: &str, version: &str) {
        self.0
            .entry(game.into())
            .or_default()
            .insert(id.into(), version.into());
    }

    pub fn unpin(&mut self, game: &str, id: &str) {
        if let Some(m) = self.0.get_mut(game) {
            m.remove(id);
            if m.is_empty() {
                self.0.remove(game);
            }
        }
    }

    pub fn get(&self, game: &str, id: &str) -> Option<&str> {
        self.0.get(game)?.get(id).map(String::as_str)
    }

    /// Games pinned to a version, as (game, version).
    pub fn games_on(&self, id: &str, version: &str) -> Vec<&str> {
        self.0
            .iter()
            .filter(|(_, m)| m.get(id).is_some_and(|v| v == version))
            .map(|(g, _)| g.as_str())
            .collect()
    }

    fn forget(&mut self, id: &str, version: &str) {
        let games: Vec<String> = self
            .games_on(id, version)
            .iter()
            .map(|g| g.to_string())
            .collect();
        for g in games {
            self.unpin(&g, id);
        }
    }

    /// The version `game` should use: its pin if that version is still installed, else the
    /// newest installed.
    pub fn resolve<'a>(&'a self, game: &str, id: &str, have: &'a Installed) -> Option<&'a str> {
        self.get(game, id)
            .filter(|v| have.has(id, v))
            .or_else(|| have.versions(id).first().map(|p| p.version.as_str()))
    }
}

/// The runtime a build should use, found among the installed components.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RuntimeUse {
    pub title: String,
    pub version: String,
    /// True when this version is the game's pin, false when it is the newest installed.
    pub pinned: bool,
    pub dir: PathBuf,
}

impl RuntimeUse {
    /// The arguments that hand this runtime to `relift build`.
    pub fn args(&self) -> Vec<String> {
        vec!["--runtime-dir".into(), self.dir.display().to_string()]
    }

    /// One plain sentence for the Result screen.
    pub fn describe(&self) -> String {
        let why = if self.pinned {
            "the version pinned for this game"
        } else {
            "the newest installed"
        };
        format!("{}, version {}, {why}", self.title, self.version)
    }
}

/// The installed runtime for `guest` on `host` that `game` should build with: its pin, else the
/// newest installed. A version is an unpacked source layout (`runtime/` beside `guests/`, `gpus/`
/// and the rest, as in relift's source tree: the CLI reads its device sources next to the
/// runtime), and `runtime/` is what `runtime-dir` names. `None` when nothing usable is installed:
/// a version that holds no unpacked `runtime/core` is never handed over.
pub fn runtime_for(
    root: &Path,
    have: &Installed,
    pins: &Pins,
    guest: &str,
    host: &str,
    game: &str,
) -> Option<RuntimeUse> {
    let id = format!("runtime-{guest}-{host}");
    let version = pins.resolve(game, &id, have)?;
    let dir = root.join(&id).join(version).join("runtime");
    if !dir.join("core").is_dir() {
        return None;
    }
    let title = have
        .versions(&id)
        .iter()
        .find(|p| p.version == version)?
        .title
        .clone();
    Some(RuntimeUse {
        title,
        version: version.to_string(),
        pinned: pins.get(game, &id) == Some(version),
        dir,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    const INDEX: &str = r#"{"components":[
      {"kind":"cli","host":"linux-x64","version":"0.1.0","url":"relift-0.1.0-linux-x64","size":38000000,"sha256":null},
      {"kind":"runtime","guest":"gb","guest_label":"Game Boy","host":"linux-x64","host_label":"Linux","version":"0.1.0","url":"rt-gb-linux.tar","size":18000000,"sha256":null},
      {"kind":"runtime","guest":"gb","host":"android-arm64","version":"0.1.0","url":"rt-gb-android.tar","size":19000000,"sha256":null},
      {"kind":"runtime","guest":"switch","guest_label":"Nintendo Switch","host":"linux-x64","host_label":"Linux","version":"0.1.0","url":"rt-switch-linux.tar","size":60000000,"sha256":null},
      {"kind":"runtime","guest":"switch","host":"android-arm64","version":"0.1.0","url":"rt-switch-android.tar","size":61000000,"sha256":null},
      {"kind":"runtime","guest":"gb","host":"linux-x64","version":"0.10.0","url":"rt-gb-linux-10.tar","size":18100000,"sha256":null},
      {"kind":"runtime","guest":"gb","host":"linux-x64","version":"0.9.0","url":"rt-gb-linux-9.tar","size":17900000,"sha256":null}
    ]}"#;

    fn catalog() -> Catalog {
        Catalog::parse(INDEX, "/rel").unwrap()
    }

    fn set(items: &[&str]) -> BTreeSet<String> {
        items.iter().map(|s| s.to_string()).collect()
    }

    fn root(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!(
            "relift-launcher-comp-{}-{name}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn nothing_is_planned_until_the_user_picks_something() {
        let p = plan(
            &catalog(),
            &Selection::default(),
            "linux-x64",
            &Installed::default(),
        );
        assert_eq!(p, Plan::default());
        // Guests without a host, and hosts without a guest, plan nothing either.
        let only_guest = Selection {
            guests: set(&["gb"]),
            ..Default::default()
        };
        assert!(
            plan(&catalog(), &only_guest, "linux-x64", &Installed::default())
                .fetch
                .is_empty()
        );
        let only_host = Selection {
            hosts: set(&["linux-x64"]),
            ..Default::default()
        };
        assert!(
            plan(&catalog(), &only_host, "linux-x64", &Installed::default())
                .fetch
                .is_empty()
        );
    }

    #[test]
    fn a_runtime_is_planned_only_for_the_guests_and_hosts_picked() {
        let sel = Selection {
            cli: false,
            guests: set(&["gb"]),
            hosts: set(&["linux-x64"]),
        };
        let p = plan(&catalog(), &sel, "linux-x64", &Installed::default());
        let ids: Vec<_> = p.fetch.iter().map(Component::id).collect();
        assert_eq!(
            ids,
            ["runtime-gb-linux-x64"],
            "no CLI, no Switch, no Android"
        );
        assert_eq!(p.bytes(), 18_100_000);
    }

    #[test]
    fn picking_two_guests_and_two_hosts_plans_four_runtimes_and_the_cli_only_on_request() {
        let mut sel = Selection {
            cli: false,
            guests: set(&["gb", "switch"]),
            hosts: set(&["linux-x64", "android-arm64"]),
        };
        assert_eq!(
            plan(&catalog(), &sel, "linux-x64", &Installed::default())
                .fetch
                .len(),
            4
        );
        sel.cli = true;
        let p = plan(&catalog(), &sel, "linux-x64", &Installed::default());
        assert_eq!(p.fetch.len(), 5);
        assert_eq!(p.fetch[0].kind, Kind::Cli);
        // The CLI is for this device only.
        assert!(plan(&catalog(), &sel, "macos-arm64", &Installed::default())
            .fetch
            .iter()
            .all(|c| c.kind == Kind::Runtime));
    }

    #[test]
    fn the_newest_version_wins_by_number_not_by_text() {
        let c = catalog();
        let gb = c
            .components
            .iter()
            .find(|c| c.id() == "runtime-gb-linux-x64")
            .unwrap();
        assert_eq!(gb.version, "0.10.0");
        assert_eq!(c.components.len(), 5, "older versions are not offered");
    }

    #[test]
    fn what_is_installed_is_not_fetched_again() {
        let dir = root("have");
        let c = catalog();
        let gb = c
            .components
            .iter()
            .find(|c| c.id() == "runtime-gb-linux-x64")
            .unwrap();
        std::fs::create_dir_all(dest(&dir, gb).parent().unwrap()).unwrap();
        crate::fixture_file(dest(&dir, gb), b"runtime").unwrap();
        record_installed(&dir, gb).unwrap();
        let have = Installed::scan(&dir);
        assert!(have.has("runtime-gb-linux-x64", "0.10.0"));
        let sel = Selection {
            guests: set(&["gb"]),
            hosts: set(&["linux-x64"]),
            ..Default::default()
        };
        let p = plan(&c, &sel, "linux-x64", &have);
        assert!(p.fetch.is_empty());
        assert_eq!(p.installed.len(), 1);
    }

    #[test]
    fn indexes_resolve_relative_addresses_and_reject_bad_checksums() {
        let c = catalog();
        assert_eq!(c.components[0].url, "/rel/relift-0.1.0-linux-x64");
        let bad = r#"{"components":[{"kind":"cli","host":"h","version":"1","url":"u","size":1,"sha256":"abc"}]}"#;
        assert!(Catalog::parse(bad, "/").unwrap_err().contains("not sha256"));
        assert!(Catalog::parse("nope", "/").is_err());
    }

    #[test]
    fn the_choices_come_from_the_index() {
        let c = catalog();
        assert_eq!(
            c.guests(),
            [
                ("gb".into(), "Game Boy".into()),
                ("switch".into(), "Nintendo Switch".into())
            ]
        );
        assert_eq!(
            c.hosts(),
            [
                ("linux-x64".into(), "Linux".into()),
                ("android-arm64".into(), "android-arm64".into())
            ]
        );
    }

    #[test]
    fn scan_lists_versions_with_their_size_and_remove_deletes_them_and_their_pins() {
        let dir = root("remove");
        let c = catalog();
        let gb = c
            .components
            .iter()
            .find(|c| c.id() == "runtime-gb-linux-x64")
            .unwrap()
            .clone();
        for version in ["0.9.0", "0.10.0"] {
            let mut v = gb.clone();
            v.version = version.into();
            std::fs::create_dir_all(dest(&dir, &v).parent().unwrap()).unwrap();
            crate::fixture_file(dest(&dir, &v), vec![1u8; 1000]).unwrap();
            record_installed(&dir, &v).unwrap();
        }
        let have = Installed::scan(&dir);
        let versions: Vec<_> = have
            .versions("runtime-gb-linux-x64")
            .iter()
            .map(|p| p.version.clone())
            .collect();
        assert_eq!(versions, ["0.10.0", "0.9.0"]);
        assert_eq!(have.0[0].size, 1000);
        let mut pins = Pins::default();
        pins.pin("Pokemon", "runtime-gb-linux-x64", "0.9.0");
        pins.save(&dir).unwrap();
        remove(&dir, "runtime-gb-linux-x64", "0.9.0").unwrap();
        let have = Installed::scan(&dir);
        assert!(!have.has("runtime-gb-linux-x64", "0.9.0"));
        assert!(have.has("runtime-gb-linux-x64", "0.10.0"));
        assert_eq!(
            Pins::load(&dir).get("Pokemon", "runtime-gb-linux-x64"),
            None
        );
        remove(&dir, "runtime-gb-linux-x64", "0.10.0").unwrap();
        assert!(!dir.join("runtime-gb-linux-x64").exists());
    }

    #[test]
    fn a_pin_wins_while_installed_and_unpinned_games_use_the_newest() {
        let dir = root("pins");
        let have = Installed(vec![
            Present {
                id: "r".into(),
                version: "0.9.0".into(),
                kind: Kind::Runtime,
                title: "r".into(),
                size: 1,
            },
            Present {
                id: "r".into(),
                version: "0.10.0".into(),
                kind: Kind::Runtime,
                title: "r".into(),
                size: 1,
            },
        ]);
        let mut pins = Pins::default();
        assert_eq!(pins.resolve("g", "r", &have), Some("0.10.0"));
        pins.pin("g", "r", "0.9.0");
        pins.save(&dir).unwrap();
        let pins = Pins::load(&dir);
        assert_eq!(pins.resolve("g", "r", &have), Some("0.9.0"));
        assert_eq!(pins.resolve("other", "r", &have), Some("0.10.0"));
        let gone = Installed(vec![have.0[1].clone()]);
        assert_eq!(
            pins.resolve("g", "r", &gone),
            Some("0.10.0"),
            "a removed pin falls back"
        );
    }

    #[test]
    fn a_folder_without_its_record_or_file_is_not_listed() {
        let dir = root("stray");
        std::fs::create_dir_all(dir.join("x/1.0.0")).unwrap();
        crate::fixture_file(dir.join("x/1.0.0/file"), b"data").unwrap();
        assert!(Installed::scan(&dir).0.is_empty());
    }

    #[test]
    fn a_pinned_runtime_is_the_one_handed_to_the_cli() {
        let dir = root("runtime-use");
        let present = |v: &str| Present {
            id: "runtime-gb-linux-x64".into(),
            version: v.into(),
            kind: Kind::Runtime,
            title: "Game Boy runtime · Linux · x86-64".into(),
            size: 1,
        };
        let have = Installed(vec![present("0.9.0"), present("0.10.0")]);
        for v in ["0.9.0", "0.10.0"] {
            std::fs::create_dir_all(
                dir.join("runtime-gb-linux-x64")
                    .join(v)
                    .join("runtime/core"),
            )
            .unwrap();
        }
        let mut pins = Pins::default();
        pins.pin("HP", "runtime-gb-linux-x64", "0.9.0");
        let pinned = runtime_for(&dir, &have, &pins, "gb", "linux-x64", "HP").unwrap();
        let old = dir.join("runtime-gb-linux-x64/0.9.0/runtime");
        assert_eq!(pinned.args(), ["--runtime-dir", old.to_str().unwrap()]);
        assert!(pinned.pinned);
        assert_eq!(
            pinned.describe(),
            "Game Boy runtime · Linux · x86-64, version 0.9.0, the version pinned for this game"
        );
        let newest = runtime_for(&dir, &have, &pins, "gb", "linux-x64", "Other").unwrap();
        assert_eq!(newest.version, "0.10.0");
        assert_eq!(
            newest.describe(),
            "Game Boy runtime · Linux · x86-64, version 0.10.0, the newest installed"
        );
        // Not installed for this guest or host: nothing to hand over.
        assert_eq!(
            runtime_for(&dir, &have, &pins, "gba", "linux-x64", "HP"),
            None
        );
        // A version that was downloaded but holds no unpacked runtime is not handed over.
        std::fs::remove_dir_all(dir.join("runtime-gb-linux-x64/0.10.0/runtime/core")).unwrap();
        assert_eq!(
            runtime_for(&dir, &have, &Pins::default(), "gb", "linux-x64", "Other"),
            None
        );
    }
}
