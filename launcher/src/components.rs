//! The component manager: what a release publishes (an index of files), what the user picked,
//! what is installed on this device and which version a game is pinned to.
//!
//! Nothing here chooses for the user. A plan holds exactly the files that match the picks, and
//! nothing is fetched until the picks are handed to the download queue.
pub(crate) mod install;
mod native;
#[cfg(all(test, not(target_arch = "wasm32")))]
mod rustlib_tests;
use crate::downloads::Item;
pub(crate) use native::{Tool, SCREENFX_HOSTS};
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
    /// A host-independent build tool, such as the LLVM that runs in the browser.
    Toolchain,
}

/// The runtime interface version (`RL_ABI_VERSION`) a CLI or runtime was built for, and the
/// range of the other side's version it accepts. A CLI and a runtime work together only when
/// each one's version lies in the other's range.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Abi {
    pub provides: u32,
    pub min: u32,
    pub max: u32,
}

/// Why `cli` and `runtime` cannot work together, in plain words, or `None` when they can or
/// when either does not state its interface (an older install).
pub fn mismatch(
    (cli_title, cli_version, cli): (&str, &str, Option<Abi>),
    (rt_title, rt_version, rt): (&str, &str, Option<Abi>),
) -> Option<String> {
    let (cli, rt) = (cli?, rt?);
    let range = |a: &Abi| {
        if a.min == a.max {
            a.min.to_string()
        } else {
            format!("{} to {}", a.min, a.max)
        }
    };
    if !(cli.min..=cli.max).contains(&rt.provides) {
        return Some(format!(
            "{cli_title} {cli_version} needs a runtime with interface version {}, but {rt_title} {rt_version} has version {}. Install a matching runtime or CLI.",
            range(&cli),
            rt.provides
        ));
    }
    if !(rt.min..=rt.max).contains(&cli.provides) {
        return Some(format!(
            "{rt_title} {rt_version} needs a relift CLI with interface version {}, but {cli_title} {cli_version} has version {}. Install a matching CLI or runtime.",
            range(&rt),
            cli.provides
        ));
    }
    None
}

pub(crate) const NASM_VERSION: &str = "1.0.0";
pub(crate) const NASM_HOSTS: [&str; 3] = ["linux-x64", "macos-x64", "windows-x64"];

pub(crate) const CLI_NOTICE: &str = "relift-cli-LICENSE.txt";
pub(crate) const CLI_NOTICE_MAX: u64 = 2 * 1024 * 1024;

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub(crate) struct ComponentNotice {
    pub(crate) url: String,
    pub(crate) mirrors: Vec<String>,
    pub(crate) size: u64,
    pub(crate) sha256: String,
}

pub(crate) const RUST_LIB_TARGET: &str = "x86_64-unknown-linux-gnu";

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct RustLibrary {
    pub(crate) relift_tag: String,
    pub(crate) target: String,
    pub(crate) features: Vec<String>,
    pub(crate) archive: String,
    pub(crate) sha256: String,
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
    #[serde(default)]
    pub(crate) notice: Option<ComponentNotice>,
    #[serde(default)]
    pub(crate) rustlib: Option<RustLibrary>,
    pub guest_label: Option<String>,
    pub host_label: Option<String>,
    pub abi: Option<Abi>,
    /// Further addresses of the same file (a mirror), after `url`.
    #[serde(default)]
    pub mirrors: Vec<String>,
}

impl Component {
    /// Names the component across versions: `relift-cli-linux-x64`, `runtime-gb-linux-x64`.
    pub fn id(&self) -> String {
        if let Some(tool) = self.native_tool() {
            return tool.id(&self.host);
        }
        match (&self.kind, &self.guest) {
            (Kind::Cli, _) => format!("relift-cli-{}", self.host),
            (Kind::Toolchain, g) => format!("toolchain-{}", g.as_deref().unwrap_or("any")),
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
            Kind::Toolchain => self.native_tool().map_or_else(
                || "LLVM for the browser".into(),
                |tool| format!("{} · {host}", tool.label()),
            ),
            Kind::Runtime => format!(
                "{} runtime · {host}",
                self.guest_label
                    .as_deref()
                    .or(self.guest.as_deref())
                    .unwrap_or("Any")
            ),
        }
    }

    pub(crate) fn native_tool(&self) -> Option<Tool> {
        (self.kind == Kind::Toolchain).then_some(())?;
        Tool::from_slug(self.guest.as_deref()?)
    }

    pub(crate) fn verified_archive(&self, root: &Path) -> Option<PathBuf> {
        let pin = self.rustlib.as_ref()?;
        let dir = root.join(self.id()).join(&self.version);
        let archive = self.native_tool()?.verified(&dir, &self.host)?;
        (crate::downloads::sha256_of(&archive).ok()? == pin.sha256).then_some(archive)
    }

    pub(crate) fn archive_env(&self, root: &Path) -> Option<(&'static str, std::ffi::OsString)> {
        let archive = self.verified_archive(root)?;
        let pin = self.rustlib.as_ref()?;
        let value = serde_json::json!({
            "relift_tag": pin.relift_tag,
            "target": pin.target,
            "features": pin.features,
            "archive": archive.to_str()?,
            "sha256": pin.sha256,
        });
        Some((self.native_tool()?.variable(), value.to_string().into()))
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

/// Compares dotted versions number by number, so 0.10.0 is newer than 0.9.0.
pub(crate) fn version_key(v: &str) -> Option<semver::Version> {
    semver::Version::parse(v.trim_start_matches('v')).ok()
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Catalog {
    /// The newest version of each component, in index order.
    pub components: Vec<Component>,
    pub(crate) prereleases: BTreeSet<String>,
}

impl Catalog {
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

    pub fn hosts(&self) -> Vec<(String, String)> {
        let mut seen = BTreeSet::new();
        let mut out = Vec::new();
        for c in self.components.iter().filter(|c| c.kind == Kind::Runtime) {
            if seen.insert(c.host.clone()) {
                let label = c.host_label.clone().unwrap_or_else(|| c.host.clone());
                out.push((c.host.clone(), label));
            }
        }
        const ORDER: [&str; 10] = [
            "linux-x64",
            "linux-arm64",
            "windows-x64",
            "windows-arm64",
            "android-arm64",
            "android-x64",
            "macos-arm64",
            "macos-x64",
            "ios-arm64",
            "ios-sim-arm64",
        ];
        out.sort_by_key(|(id, _)| {
            ORDER
                .iter()
                .position(|known| *known == id)
                .unwrap_or(ORDER.len())
        });
        out
    }
}

/// What the user ticked.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Selection {
    /// The relift CLI for this device.
    pub cli: bool,
    /// The host-independent build toolchain.
    pub toolchain: bool,
    pub guests: BTreeSet<String>,
    pub hosts: BTreeSet<String>,
}

/// What would be fetched for a selection.
#[derive(Debug, Default, PartialEq)]
pub struct Plan {
    pub fetch: Vec<Component>,
    /// Picked and already installed at this version.
    pub installed: Vec<Component>,
    pub queued: usize,
    /// Set when the picks cannot work together; nothing may be fetched then.
    pub refusal: Option<String>,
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
            Kind::Toolchain => selection.toolchain && c.native_tool().is_none(),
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
    plan.refusal = refusal(&plan, host, have);
    if plan.refusal.is_some() {
        plan.fetch.clear();
    }
    plan
}

/// The first CLI and runtime among the picks that cannot work together. The CLI is the one
/// picked, else the newest installed for `host`.
fn refusal(plan: &Plan, host: &str, have: &Installed) -> Option<String> {
    let picked: Vec<&Component> = plan.fetch.iter().chain(&plan.installed).collect();
    let cli = picked
        .iter()
        .find(|c| c.kind == Kind::Cli)
        .map(|c| (c.title(), c.version.clone(), c.abi))
        .or_else(|| {
            let id = format!("relift-cli-{host}");
            let p = *have.versions(&id).first()?;
            Some((p.title.clone(), p.version.clone(), p.abi))
        })?;
    picked
        .iter()
        .filter(|c| c.kind == Kind::Runtime)
        .find_map(|c| mismatch((&cli.0, &cli.1, cli.2), (&c.title(), &c.version, c.abi)))
}

/// The queue item for a component.
pub fn item(root: &Path, c: &Component) -> Item {
    Item {
        name: c.title(),
        url: c.url.clone(),
        size: Some(c.size),
        sha256: c.sha256.clone(),
        mirrors: c.mirrors.clone(),
        dest: root.join(c.id()).join(&c.version),
    }
}

/// One installed version.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Present {
    pub id: String,
    pub version: String,
    pub kind: Kind,
    pub title: String,
    pub abi: Option<Abi>,
    /// Bytes on disk.
    pub size: u64,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Installed(pub Vec<Present>);

#[derive(Serialize, Deserialize)]
struct Record {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    payload: Option<String>,
    size: u64,
    kind: Kind,
    title: String,
    #[serde(default)]
    abi: Option<Abi>,
}

const RECORD: &str = "component.json";
const NASM_DIGEST: &str = "nasm.sha256";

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
                if v.file_name().to_string_lossy().starts_with('.') {
                    continue;
                }
                let Some(record) = std::fs::read_to_string(dir.join(RECORD))
                    .ok()
                    .and_then(|t| serde_json::from_str::<Record>(&t).ok())
                else {
                    continue;
                };
                let size = record.size;
                let ready = match record.kind {
                    Kind::Runtime => dir.join("runtime/core/core.h").is_file(),
                    Kind::Toolchain => match id.file_name().to_str().and_then(Tool::from_id) {
                        Some((tool, host)) => {
                            v.file_name()
                                .to_str()
                                .is_some_and(|ver| tool.accepts_version(ver))
                                && tool.verified(&dir, host).is_some()
                        }
                        None => std::fs::read_dir(&dir)
                            .is_ok_and(|d| d.flatten().any(|e| e.file_name() != RECORD)),
                    },
                    Kind::Cli => {
                        let host = id.file_name();
                        let Some(host) =
                            host.to_str().and_then(|id| id.strip_prefix("relift-cli-"))
                        else {
                            continue;
                        };
                        dir.join(cli_name(host)).is_file()
                    }
                };
                if size == 0 || !ready {
                    continue;
                }
                found.push(Present {
                    id: id.file_name().to_string_lossy().into(),
                    version: v.file_name().to_string_lossy().into(),
                    kind: record.kind,
                    title: record.title,
                    abi: record.abi,
                    size,
                });
            }
        }
        found.sort_by(|a, b| a.title.cmp(&b.title).then(a.version.cmp(&b.version)));
        Self(found)
    }
}

pub(crate) fn cli_name(host: &str) -> String {
    let suffix = if host.starts_with("windows-") {
        ".exe"
    } else {
        ""
    };
    format!("relift-{host}{suffix}")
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

/// Why the installed CLI for `cli_host` and the runtime `game` would build with for
/// `(guest, target)` cannot work together, or `None`. Run before a build starts: a mismatched
/// pair fails late and obscurely otherwise.
pub fn incompatible(
    have: &Installed,
    pins: &Pins,
    guest: &str,
    (target, cli_host): (&str, &str),
    game: &str,
) -> Option<String> {
    let id = format!("runtime-{guest}-{target}");
    let version = pins.resolve(game, &id, have)?;
    let rt = have
        .versions(&id)
        .into_iter()
        .find(|p| p.version == version)?;
    let cli = *have.versions(&format!("relift-cli-{cli_host}")).first()?;
    mismatch(
        (&cli.title, &cli.version, cli.abi),
        (&rt.title, &rt.version, rt.abi),
    )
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

    fn catalog() -> Catalog {
        use crate::releases::testing::{entry, manifest};
        let dir = root(&format!("list-{:?}", std::thread::current().id()));
        let a = "a".repeat(64);
        let mut releases = Vec::new();
        for (tag, targets, files) in [
            (
                "cli-v0.10.0",
                vec![],
                vec![("relift-linux-x64", 38_000_000)],
            ),
            (
                "runtime-gb-v0.10.0",
                vec!["linux-x64", "android-arm64"],
                vec![("runtime-gb.tar.zst", 18_100_000)],
            ),
            (
                "runtime-gb-v0.9.0",
                vec!["linux-x64"],
                vec![("runtime-gb.tar.zst", 17_900_000)],
            ),
            (
                "runtime-switch-v0.10.0",
                vec!["linux-x64", "android-arm64"],
                vec![("runtime-switch.tar.zst", 60_000_000)],
            ),
        ] {
            let files: Vec<_> = files.into_iter().map(|(n, s)| (n, s, a.as_str())).collect();
            let text = manifest(tag, (20, 20, 20), &targets, &files);
            std::fs::create_dir_all(dir.join(tag)).unwrap();
            crate::fixture_file(dir.join(tag).join("manifest.json"), &text).unwrap();
            releases.push(entry(tag, &format!("{tag}/"), &files, &text));
        }
        let path = dir.join("releases.json");
        crate::fixture_file(&path, serde_json::to_vec(&releases).unwrap()).unwrap();
        crate::releases::fixture(path.to_str().unwrap(), false, None).unwrap()
    }

    fn installed_fixture(root: &Path, c: &Component, size: u64) {
        let dir = root.join(c.id()).join(&c.version);
        std::fs::create_dir_all(dir.join("runtime/core")).unwrap();
        crate::fixture_file(dir.join("runtime/core/core.h"), vec![1; size as usize]).unwrap();
        crate::fixture_file(
            dir.join(RECORD),
            serde_json::to_vec(&Record {
                payload: None,
                kind: c.kind,
                title: c.title(),
                size,
                abi: c.abi,
            })
            .unwrap(),
        )
        .unwrap();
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
    fn build_targets_follow_builder_order() {
        let mut catalog = catalog();
        let sample = catalog
            .components
            .iter()
            .find(|c| c.kind == Kind::Runtime)
            .unwrap()
            .clone();
        let ids = [
            "linux-x64",
            "linux-arm64",
            "windows-x64",
            "windows-arm64",
            "android-arm64",
            "android-x64",
            "macos-arm64",
            "macos-x64",
            "ios-arm64",
            "ios-sim-arm64",
        ];
        catalog.components = ids
            .iter()
            .rev()
            .map(|id| {
                let mut component = sample.clone();
                component.host = (*id).into();
                component.host_label = None;
                component
            })
            .collect();
        assert_eq!(
            catalog
                .hosts()
                .iter()
                .map(|(id, _)| id.as_str())
                .collect::<Vec<_>>(),
            ids
        );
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
            toolchain: false,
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
            toolchain: false,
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
        installed_fixture(&dir, gb, 7);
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
    fn fixtures_resolve_relative_addresses_and_reject_remote_indexes() {
        assert!(catalog().components[0].url.ends_with("relift-linux-x64"));
        assert!(crate::releases::fixture("https://example.invalid/releases", false, None).is_err());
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
                ("linux-x64".into(), "Linux · x86-64".into()),
                ("android-arm64".into(), "Android · ARM64".into())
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
            installed_fixture(&dir, &v, 1000);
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
        pins.pin("Clockwork Harbor", "runtime-gb-linux-x64", "0.9.0");
        pins.save(&dir).unwrap();
        remove(&dir, "runtime-gb-linux-x64", "0.9.0").unwrap();
        let have = Installed::scan(&dir);
        assert!(!have.has("runtime-gb-linux-x64", "0.9.0"));
        assert!(have.has("runtime-gb-linux-x64", "0.10.0"));
        assert_eq!(
            Pins::load(&dir).get("Clockwork Harbor", "runtime-gb-linux-x64"),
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
                abi: None,
            },
            Present {
                id: "r".into(),
                version: "0.10.0".into(),
                kind: Kind::Runtime,
                title: "r".into(),
                size: 1,
                abi: None,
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
            abi: None,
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

    fn abi(provides: u32, min: u32, max: u32) -> Option<Abi> {
        Some(Abi { provides, min, max })
    }

    #[test]
    fn a_cli_and_runtime_fit_only_when_each_accepts_the_others_interface() {
        let cli = |a| ("relift CLI", "0.2.0", a);
        let rt = |a| ("Game Boy runtime", "0.3.0", a);
        assert_eq!(mismatch(cli(abi(20, 20, 20)), rt(abi(20, 20, 20))), None);
        assert_eq!(mismatch(cli(abi(20, 19, 21)), rt(abi(21, 20, 22))), None);
        let msg = mismatch(cli(abi(20, 20, 20)), rt(abi(21, 20, 22))).unwrap();
        assert!(
            msg.contains("needs a runtime with interface version 20"),
            "{msg}"
        );
        assert!(
            msg.contains("Game Boy runtime 0.3.0 has version 21"),
            "{msg}"
        );
        let msg = mismatch(cli(abi(23, 20, 25)), rt(abi(21, 20, 22))).unwrap();
        assert!(
            msg.contains("needs a relift CLI with interface version 20 to 22"),
            "{msg}"
        );
        assert!(msg.contains("relift CLI 0.2.0 has version 23"), "{msg}");
        assert_eq!(
            mismatch(cli(None), rt(abi(21, 20, 22))),
            None,
            "an older install states nothing"
        );
    }

    fn row(
        kind: Kind,
        guest: Option<&str>,
        host: &str,
        version: &str,
        a: Option<Abi>,
    ) -> Component {
        Component {
            kind,
            guest: guest.map(str::to_owned),
            host: host.into(),
            version: version.into(),
            url: format!("{kind:?}-{version}"),
            size: 10,
            sha256: Some("a".repeat(64)),
            notice: None,
            rustlib: None,
            guest_label: guest.map(|g| g.to_owned()),
            host_label: None,
            abi: a,
            mirrors: vec![],
        }
    }

    #[test]
    fn a_plan_that_pairs_unfitting_versions_is_refused_and_fetches_nothing() {
        let cat = Catalog {
            components: vec![
                row(Kind::Cli, None, "linux-x64", "0.2.0", abi(20, 20, 20)),
                row(
                    Kind::Runtime,
                    Some("gb"),
                    "linux-x64",
                    "0.3.0",
                    abi(21, 21, 21),
                ),
            ],
            ..Default::default()
        };
        let sel = Selection {
            cli: true,
            guests: set(&["gb"]),
            hosts: set(&["linux-x64"]),
            ..Default::default()
        };
        let p = plan(&cat, &sel, "linux-x64", &Installed::default());
        assert!(p.fetch.is_empty());
        assert!(p.refusal.unwrap().contains("interface version"));
        let fits = Catalog {
            components: vec![
                row(Kind::Cli, None, "linux-x64", "0.2.0", abi(21, 21, 21)),
                cat.components[1].clone(),
            ],
            ..Default::default()
        };
        let p = plan(&fits, &sel, "linux-x64", &Installed::default());
        assert_eq!((p.fetch.len(), p.refusal), (2, None));
    }

    #[test]
    fn a_runtime_is_checked_against_the_installed_cli_when_no_cli_is_picked() {
        let dir = root("refuse-installed");
        let cli = row(Kind::Cli, None, "linux-x64", "0.1.0", abi(20, 20, 20));
        let exe = dir.join(cli.id()).join("0.1.0");
        std::fs::create_dir_all(&exe).unwrap();
        crate::fixture_file(exe.join("relift-linux-x64"), b"x").unwrap();
        crate::fixture_file(
            exe.join(RECORD),
            serde_json::to_vec(&Record {
                payload: None,
                kind: Kind::Cli,
                title: cli.title(),
                size: 1,
                abi: cli.abi,
            })
            .unwrap(),
        )
        .unwrap();
        let have = Installed::scan(&dir);
        assert_eq!(
            have.0[0].abi,
            abi(20, 20, 20),
            "the record keeps the interface"
        );
        let cat = Catalog {
            components: vec![row(
                Kind::Runtime,
                Some("gb"),
                "linux-x64",
                "0.3.0",
                abi(21, 21, 21),
            )],
            ..Default::default()
        };
        let sel = Selection {
            guests: set(&["gb"]),
            hosts: set(&["linux-x64"]),
            ..Default::default()
        };
        assert!(plan(&cat, &sel, "linux-x64", &have).refusal.is_some());
        let ok = Catalog {
            components: vec![row(
                Kind::Runtime,
                Some("gb"),
                "linux-x64",
                "0.2.0",
                abi(20, 20, 20),
            )],
            ..Default::default()
        };
        assert_eq!(plan(&ok, &sel, "linux-x64", &have).refusal, None);
    }

    #[test]
    fn a_build_with_an_installed_pair_that_does_not_fit_is_refused() {
        let dir = root("refuse-build");
        let gb = row(
            Kind::Runtime,
            Some("gb"),
            "linux-x64",
            "0.3.0",
            abi(21, 21, 21),
        );
        installed_fixture(&dir, &gb, 100);
        let cli = row(Kind::Cli, None, "linux-x64", "0.2.0", abi(20, 20, 20));
        let exe = dir.join(cli.id()).join("0.2.0");
        std::fs::create_dir_all(&exe).unwrap();
        crate::fixture_file(exe.join("relift-linux-x64"), b"x").unwrap();
        crate::fixture_file(
            exe.join(RECORD),
            serde_json::to_vec(&Record {
                payload: None,
                kind: Kind::Cli,
                title: cli.title(),
                size: 1,
                abi: cli.abi,
            })
            .unwrap(),
        )
        .unwrap();
        let have = Installed::scan(&dir);
        let msg = incompatible(
            &have,
            &Pins::default(),
            "gb",
            ("linux-x64", "linux-x64"),
            "game",
        )
        .unwrap();
        assert!(msg.contains("0.3.0") && msg.contains("0.2.0"), "{msg}");
        assert_eq!(
            incompatible(
                &have,
                &Pins::default(),
                "gba",
                ("linux-x64", "linux-x64"),
                "game"
            ),
            None
        );
    }
}
