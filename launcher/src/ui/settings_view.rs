//! Step 2, Settings: relift's own build settings, read from the schema that
//! `relift settings --json` prints (the CLI is the source of truth; the
//! launcher holds no copy of relift's options).

use crate::ui::{Navigate, Register, Role};
use std::collections::BTreeMap;
mod apple;

/// One setting the schema declares.
#[derive(Debug, Clone, PartialEq)]
pub struct Field {
    /// The top-level table that holds it (`emit`, `toolchain`, ...), or
    /// `None` for a top-level key.
    pub group: Option<String>,
    /// The key within its table.
    pub key: String,
    control: Option<Control>,
    /// The schema's default, if it gives one.
    pub default: Option<toml::Value>,
}

#[derive(Debug, Clone, PartialEq)]
struct Control {
    title: String,
    help: String,
    choices: Vec<(String, String)>,
}

impl Control {
    fn parse(prop: &serde_json::Value) -> Option<Self> {
        if prop["x-relift-launcher"] != "settings" {
            return None;
        }
        let title = prop["title"].as_str()?.trim();
        if title.is_empty() {
            return None;
        }
        let choices = match prop["type"].as_str()? {
            "boolean" if prop["default"].is_boolean() => Vec::new(),
            "string" => {
                let options = prop["enum"].as_array()?;
                let labels = prop["x-relift-labels"].as_array().unwrap_or(options);
                if labels.len() != options.len() || !options.contains(&prop["default"]) {
                    return None;
                }
                options
                    .iter()
                    .zip(labels)
                    .map(|(key, label)| {
                        Some((key.as_str()?.to_owned(), label.as_str()?.to_owned()))
                    })
                    .collect::<Option<Vec<_>>>()?
            }
            _ => return None,
        };
        let help = prop["x-relift-help"]
            .as_str()
            .unwrap_or_default()
            .lines()
            .next()
            .unwrap_or_default();
        Some(Self {
            title: title.into(),
            help: help.into(),
            choices,
        })
    }
}

impl Field {
    /// `group.key`, or `key` at the top level.
    pub fn path(&self) -> String {
        match &self.group {
            Some(g) => format!("{g}.{}", self.key),
            None => self.key.clone(),
        }
    }
}

/// The settings in `json`, the output of `relift settings --json`, top-level
/// keys first, then each nested table's, both in the schema's order.
#[cfg(test)]
fn parse_schema(json: &str) -> Result<Vec<Field>, String> {
    let doc: serde_json::Value = serde_json::from_str(json).map_err(|e| e.to_string())?;
    fields_from(&doc)
}

fn fields_from(doc: &serde_json::Value) -> Result<Vec<Field>, String> {
    let props = doc
        .get("properties")
        .and_then(|p| p.as_object())
        .ok_or("the schema has no properties")?;
    let mut top = Vec::new();
    let mut nested = Vec::new();
    for (key, prop) in props {
        match prop.get("properties").and_then(|p| p.as_object()) {
            Some(inner) => {
                for (k, p) in inner {
                    nested.push(field(Some(key), k, p));
                }
            }
            None => top.push(field(None, key, prop)),
        }
    }
    top.extend(nested);
    Ok(top)
}

fn field(group: Option<&String>, key: &str, prop: &serde_json::Value) -> Field {
    Field {
        group: group.cloned(),
        key: key.to_string(),
        control: Control::parse(prop),
        default: prop.get("default").and_then(json_to_toml),
    }
}

fn json_to_toml(v: &serde_json::Value) -> Option<toml::Value> {
    use serde_json::Value as J;
    Some(match v {
        J::Bool(b) => toml::Value::Boolean(*b),
        J::Number(n) => match n.as_i64() {
            Some(i) => toml::Value::Integer(i),
            None => toml::Value::Float(n.as_f64()?),
        },
        J::String(s) => toml::Value::String(s.clone()),
        J::Array(a) => toml::Value::Array(a.iter().filter_map(json_to_toml).collect()),
        J::Null | J::Object(_) => return None,
    })
}

/// The settings the relift binary `relift` describes, from running
/// `relift settings --json`.
fn from_relift(
    relift: &std::path::Path,
    project: Option<&std::path::Path>,
) -> Result<serde_json::Value, String> {
    let program = crate::platform::cli_program(relift).map_err(|e| e.to_string())?;
    let mut command = relift_proc::command(program);
    if let Some(project) = project {
        command.current_dir(project);
    }
    let out = command
        .args(["settings", "--json"])
        .output()
        .map_err(|e| format!("{}: {e}", relift.display()))?;
    if !out.status.success() {
        return Err(format!(
            "relift settings --json failed: {}",
            String::from_utf8_lossy(&out.stderr).trim()
        ));
    }
    serde_json::from_slice(&out.stdout).map_err(|e| e.to_string())
}

/// The settings document in a finished `relift settings --json` call.
pub(super) fn schema_of(out: &crate::platform::CliOutput) -> Result<serde_json::Value, String> {
    if let Some(e) = &out.spawn_error {
        return Err(e.clone());
    }
    if out.code != Some(0) {
        return Err(format!(
            "relift settings --json failed: {}",
            String::from_utf8_lossy(&out.stderr).trim()
        ));
    }
    serde_json::from_slice(&out.stdout).map_err(|e| e.to_string())
}

/// The text of a `relift.toml` holding only the values of `values` that
/// differ from their field's default; empty when all are defaults.
pub fn changed_toml(fields: &[Field], values: &BTreeMap<String, toml::Value>) -> String {
    let mut out = toml::Table::new();
    for f in fields {
        let Some(v) = values.get(&f.path()) else {
            continue;
        };
        if f.default.as_ref() == Some(v) {
            continue;
        }
        let table = match &f.group {
            Some(g) => out
                .entry(g.clone())
                .or_insert_with(|| toml::Value::Table(toml::Table::new()))
                .as_table_mut()
                .expect("a group is a table"),
            None => &mut out,
        };
        table.insert(f.key.clone(), v.clone());
    }
    if out.is_empty() {
        String::new()
    } else {
        toml::to_string(&out).expect("a table of plain values serializes")
    }
}

/// The values an existing `relift.toml` gives the settings of `fields`,
/// keyed by [`Field::path`]; its project tables are ignored.
pub fn load_values(fields: &[Field], text: &str) -> Result<BTreeMap<String, toml::Value>, String> {
    let doc: toml::Table = text.parse().map_err(|e: toml::de::Error| e.to_string())?;
    let mut out = BTreeMap::new();
    for f in fields {
        let v = match &f.group {
            Some(g) => doc.get(g).and_then(|t| t.get(&f.key)),
            None => doc.get(&f.key),
        };
        if let Some(v) = v {
            out.insert(f.path(), v.clone());
        }
    }
    Ok(out)
}

/// A folder name from a detected title: the title id for Switch, otherwise
/// the name with anything but ASCII letters, digits, `-`, `_` and `.`
/// replaced by `_` (never empty, never `.`/`..`).
pub fn project_dir_name(title: &str) -> String {
    let name: String = title
        .trim()
        .chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() || matches!(c, '-' | '_' | '.') {
                c
            } else {
                '_'
            }
        })
        .collect();
    if name.is_empty() || name.chars().all(|c| c == '.') {
        "_".to_string()
    } else {
        name
    }
}

/// Creates `<library>/<project_dir_name(title)>` and writes its
/// `relift.toml` with only the changed values; refuses an existing folder.
#[cfg(test)]
pub fn create_project(
    library: &std::path::Path,
    title: &str,
    fields: &[Field],
    values: &BTreeMap<String, toml::Value>,
) -> Result<std::path::PathBuf, String> {
    create_project_in(
        &crate::platform::Disk::ambient(),
        library,
        title,
        fields,
        values,
    )
}

/// [`create_project`] over any [`crate::platform::Files`].
pub fn create_project_in(
    files: &dyn crate::platform::Files,
    library: &std::path::Path,
    title: &str,
    fields: &[Field],
    values: &BTreeMap<String, toml::Value>,
) -> Result<std::path::PathBuf, String> {
    let dir = library.join(project_dir_name(title));
    if files.exists(&dir) {
        return Err(format!("{} already exists", dir.display()));
    }
    let manifest = dir.join("relift.toml");
    files
        .write(&manifest, changed_toml(fields, values).as_bytes())
        .map_err(|e| format!("{}: {e}", manifest.display()))?;
    Ok(dir)
}

/// The settings of `dir` and whether its `relift.toml` is nonempty.
pub fn open_project(
    dir: &std::path::Path,
    fields: &[Field],
) -> Result<(BTreeMap<String, toml::Value>, bool), String> {
    open_project_in(&crate::platform::Disk::ambient(), dir, fields)
}

/// [`open_project`] over any [`crate::platform::Files`].
pub fn open_project_in(
    files: &dyn crate::platform::Files,
    dir: &std::path::Path,
    fields: &[Field],
) -> Result<(BTreeMap<String, toml::Value>, bool), String> {
    let manifest = dir.join("relift.toml");
    let bytes = files
        .read(&manifest)
        .map_err(|e| format!("{}: {e}", manifest.display()))?;
    let text = String::from_utf8(bytes).map_err(|e| format!("{}: {e}", manifest.display()))?;
    Ok((load_values(fields, &text)?, !text.is_empty()))
}

/// The Settings step's state: the schema's fields and the values shown.
#[derive(Debug, Default)]
pub struct SettingsView {
    pub fields: Vec<Field>,
    /// Values keyed by [`Field::path`]; a field without one shows its default.
    pub values: BTreeMap<String, toml::Value>,
    targets: Vec<Target>,
    selected: Vec<usize>,
    apple: apple::Tools,
    apple_sdks: Vec<String>,
    setup: apple::Setup,
    build_type: Option<(Control, toml::Value)>,
    pub(super) game_boy: bool,
    pub(super) resource_defaults: Option<(u64, u32)>,
    pub(super) saved_resources: Option<crate::rebuild::ResourceChoices>,
    /// The built file's name, drawn on platforms that show an Output row.
    pub(super) output: Option<String>,
    /// Manage… was chosen; the step above opens Browser storage.
    pub(super) manage: bool,
    /// The chosen source's file name, drawn under the heading where the platform asks for it.
    pub(super) source_name: Option<String>,
    folder_input: Option<String>,
    folder_error: Option<String>,
    /// Continue creates an empty placeholder; project tables alone are a recipe.
    has_recipe: bool,
    /// The existing project whose relift.toml these values came from.
    pub project: Option<std::path::PathBuf>,
}

#[derive(Debug, serde::Deserialize)]
struct Target {
    id: String,
    os: String,
    arch: String,
}

pub(super) fn default_targets(cli: Option<&std::path::Path>) -> Vec<(String, String)> {
    let mut available = vec![("host".into(), "This device".into())];
    if let Some(choices) = cli
        .and_then(|c| from_relift(c, None).ok())
        .and_then(|mut doc| {
            serde_json::from_value::<Vec<Target>>(doc["x-relift-targets"].take()).ok()
        })
    {
        for t in choices {
            if t.id != "host" && !(matches!(t.os.as_str(), "Android" | "iOS") && t.arch != "ARM64")
            {
                available.push((t.id, format!("{} · {}", t.os, t.arch)));
            }
        }
    }
    available
}

impl Target {
    fn host() -> Self {
        Self::host_for(&crate::platform::profile::CURRENT)
    }

    fn host_for(profile: &crate::platform::profile::Profile) -> Self {
        if let Some(only) = profile.only_target {
            return Self {
                id: only.id.into(),
                os: only.os.into(),
                arch: only.arch.into(),
            };
        }
        let os = match std::env::consts::OS {
            "linux" => "Linux",
            "windows" => "Windows",
            "macos" => "macOS",
            "android" => "Android",
            "ios" => "iOS",
            other => other,
        };
        let arch = match std::env::consts::ARCH {
            "x86_64" => "x86-64",
            "aarch64" => "ARM64",
            other => other,
        };
        Self {
            id: "host".into(),
            os: os.into(),
            arch: arch.into(),
        }
    }
}

impl SettingsView {
    fn unavailable(&self, target: &Target) -> Option<&'static str> {
        if cfg!(target_os = "linux") && self.apple_sdks.contains(&target.id) {
            return None;
        }
        self.apple.unavailable(&target.os)
    }

    pub(super) fn targets_ready(&self) -> bool {
        !self.selected.is_empty()
            && self
                .selected
                .iter()
                .all(|&i| self.unavailable(&self.targets[i]).is_none())
    }

    #[cfg(test)]
    pub(super) fn set_web_target_for_test(&mut self) {
        self.targets = vec![Target::host_for(&crate::platform::profile::Profile::WEB)];
        self.selected = vec![0];
    }

    fn target_index(&self, id: &str) -> Option<usize> {
        self.targets.iter().position(|target| target.id == id)
    }

    fn restore(&mut self, saved: crate::rebuild::BuildSettings) {
        self.selected = saved
            .targets
            .iter()
            .filter_map(|id| {
                let index = self.target_index(id);
                if index.is_none() {
                    eprintln!("Previous build target {id:?} is unavailable; skipping it.");
                }
                index
            })
            .collect();
        if let Some(appimage) = saved.appimage {
            let value = if appimage { "always" } else { "never" };
            self.values.insert("package.appimage".into(), value.into());
        }
        if let Some((_, value)) = &mut self.build_type {
            *value = if saved.development { "dev" } else { "release" }.into();
        }
        self.saved_resources = Some(saved.resources);
    }

    #[cfg(all(test, target_os = "linux"))]
    pub(super) fn select_test_build(&mut self, targets: &[&str], development: bool) {
        self.selected = targets
            .iter()
            .map(|id| self.target_index(id).unwrap())
            .collect();
        if development {
            self.build_type.as_mut().unwrap().1 = "dev".into();
        }
    }

    pub(super) fn target_ids(&self) -> impl Iterator<Item = &str> {
        self.selected.iter().map(|&i| self.targets[i].id.as_str())
    }

    pub(super) fn target_labels(&self) -> Vec<String> {
        self.selected
            .iter()
            .map(|&i| {
                let target = &self.targets[i];
                format!("{} {}", target.os, target.arch)
            })
            .collect()
    }

    pub(super) fn has_recipe(&self) -> bool {
        self.has_recipe
    }

    pub(super) fn appimage(&self) -> bool {
        self.values
            .get("package.appimage")
            .and_then(toml::Value::as_str)
            != Some("never")
    }

    pub(super) fn development(&self) -> bool {
        self.build_type
            .as_ref()
            .is_some_and(|(_, value)| value.as_str() == Some("dev"))
    }

    #[cfg(test)]
    fn from_schema(
        doc: &serde_json::Value,
        guest: Option<&str>,
        project: &std::path::Path,
    ) -> Result<Self, String> {
        Self::from_schema_in(&crate::platform::Disk::ambient(), doc, guest, project)
    }

    fn from_schema_in(
        files: &dyn crate::platform::Files,
        doc: &serde_json::Value,
        guest: Option<&str>,
        project: &std::path::Path,
    ) -> Result<Self, String> {
        let mut view = Self::new_in(files, fields_from(doc)?, Some(project))?;
        if let Some(targets) = doc.get("x-relift-targets") {
            let choices: Vec<Target> =
                serde_json::from_value(targets.clone()).map_err(|e| e.to_string())?;
            if choices.first().is_some_and(|t| t.id == "host") {
                view.targets = choices;
            }
        }
        if let Some(ids) = doc.get("x-relift-apple-sdks") {
            view.apple_sdks = serde_json::from_value(ids.clone()).map_err(|e| e.to_string())?;
        }
        view.show_apple_rows();
        view.game_boy = matches!(guest, Some("gb" | "gbc"));
        view.build_type = guest.and_then(|id| {
            let prop = doc.get("x-relift-build-types")?.get(id)?;
            Some((Control::parse(prop)?, json_to_toml(prop.get("default")?)?))
        });
        if let Ok(os) = std::env::var("RELIFT_APPLE_TARGET") {
            view.select_os(&os);
        }
        Ok(view)
    }

    fn show_apple_rows(&mut self) {
        for (id, os, arch) in [
            ("macos-arm64", "macOS", "ARM64"),
            ("macos-x64", "macOS", "x86-64"),
            ("ios-arm64", "iOS", "ARM64"),
            ("ios-sim-arm64", "iOS Simulator", "ARM64"),
        ] {
            if self.apple == apple::Tools::Xcode && os != "macOS" {
                continue;
            }
            if !self.targets.iter().any(|t| t.os == os && t.arch == arch) {
                self.targets.push(Target {
                    id: id.into(),
                    os: os.into(),
                    arch: arch.into(),
                });
            }
        }
    }

    /// Selects the first target of operating system `os`, if there is one.
    /// `RELIFT_APPLE_TARGET` uses it so screenshots can draw an Apple target.
    fn select_os(&mut self, os: &str) {
        if let Some(i) = self.targets.iter().position(|t| t.os == os) {
            self.selected = vec![i];
        }
    }

    /// Settings for a new source (all defaults), or for the existing
    /// project `project` (its relift.toml's values).
    #[cfg(test)]
    pub fn new(fields: Vec<Field>, project: Option<&std::path::Path>) -> Result<Self, String> {
        Self::new_in(&crate::platform::Disk::ambient(), fields, project)
    }

    /// [`SettingsView::new`] reading the project through `files`.
    pub fn new_in(
        files: &dyn crate::platform::Files,
        fields: Vec<Field>,
        project: Option<&std::path::Path>,
    ) -> Result<Self, String> {
        let (values, has_recipe) = match project {
            Some(dir) => open_project_in(files, dir, &fields)?,
            None => (BTreeMap::new(), false),
        };
        Ok(Self {
            fields,
            values,
            has_recipe,
            project: project.map(Into::into),
            targets: vec![Target::host()],
            selected: vec![0],
            apple: apple::Tools::detect(),
            ..Self::default()
        })
    }
}

/// The default library root when `--library` is not given: the platform
/// data dir's `relift/library` (`$XDG_DATA_HOME` or `~/.local/share` on
/// Linux, `~/Library/Application Support` on macOS, `%APPDATA%` on Windows).
pub fn default_library_root() -> Option<std::path::PathBuf> {
    data_dir().map(|d| d.join("library"))
}

/// Where downloaded components are kept: the data dir's `relift/components`.
pub fn default_components_root() -> Option<std::path::PathBuf> {
    data_dir().map(|d| d.join("components"))
}

pub(super) fn data_dir() -> Option<std::path::PathBuf> {
    let env = |k: &str| {
        std::env::var_os(k)
            .filter(|v| !v.is_empty())
            .map(std::path::PathBuf::from)
    };
    #[cfg(target_os = "android")]
    if let Some(root) = crate::android::root() {
        return Some(root.join("relift"));
    }
    let data = if cfg!(windows) {
        env("APPDATA")?
    } else if cfg!(target_os = "macos") {
        env("HOME")?.join("Library/Application Support")
    } else {
        env("XDG_DATA_HOME").or_else(|| Some(env("HOME")?.join(".local/share")))?
    };
    Some(data.join("relift"))
}

/// Why Continue could not open step 2.
#[derive(Debug)]
pub enum StepError {
    /// A problem with the source (no title, no library): shown on Source.
    Source(String),
    /// relift's settings could not be read: shown on Settings.
    Settings(String),
}

/// Continue on Source: read relift's settings, then open the source if it
/// is a project, or create `<library>/<title>` (library created on first
/// use) with an empty relift.toml.
pub fn open_step(
    relift: Option<&std::path::Path>,
    library: Option<&std::path::Path>,
    path: &std::path::Path,
    info: &crate::SourceInspection,
    guest: Option<&str>,
    defaults: Option<&super::preferences::BuildDefaults>,
) -> Result<SettingsView, StepError> {
    open_step_from(
        &crate::platform::Disk::ambient(),
        |dir| {
            relift
                .ok_or_else(|| "No relift binary: start the launcher with --cli.".to_owned())
                .and_then(|cli| from_relift(cli, Some(dir)))
        },
        library,
        path,
        info,
        guest,
        defaults,
    )
}

fn open_step_from(
    files: &dyn crate::platform::Files,
    schema: impl FnOnce(&std::path::Path) -> Result<serde_json::Value, String>,
    library: Option<&std::path::Path>,
    path: &std::path::Path,
    info: &crate::SourceInspection,
    guest: Option<&str>,
    defaults: Option<&super::preferences::BuildDefaults>,
) -> Result<SettingsView, StepError> {
    let folder = prepare_project(files, library, path, info)?;
    finish_step(files, schema(folder.dir()), &folder, guest, defaults)
}

/// Where Continue's project lives, and whether it was just made.
pub struct Folder {
    dir: std::path::PathBuf,
    fresh: bool,
    stem: String,
    source: String,
}

impl Folder {
    pub(super) fn dir(&self) -> &std::path::Path {
        &self.dir
    }
}

/// Browser display labels only: staged project folders have synthetic names.
pub(super) fn web_names(
    path: &std::path::Path,
    info: &crate::SourceInspection,
) -> (String, String) {
    if info.is_project {
        if let Some(title) = info.title() {
            return (title.clone(), title);
        }
    }
    let source = path.file_name().unwrap_or_default().to_string_lossy();
    let stem = path.file_stem().unwrap_or_default().to_string_lossy();
    (source.into_owned(), stem.into_owned())
}

/// The first half of Continue: the source's project folder, made when new.
/// It needs no CLI, so the CLI question can be asked after it.
pub fn prepare_project(
    files: &dyn crate::platform::Files,
    library: Option<&std::path::Path>,
    path: &std::path::Path,
    info: &crate::SourceInspection,
) -> Result<Folder, StepError> {
    prepare_project_for(
        &crate::platform::profile::CURRENT,
        files,
        library,
        path,
        info,
    )
}

/// [`prepare_project`] for a platform profile. Where projects are managed storage the user never
/// sees a path, so the folder takes the file's name, not the cartridge header's.
pub fn prepare_project_for(
    profile: &crate::platform::profile::Profile,
    files: &dyn crate::platform::Files,
    library: Option<&std::path::Path>,
    path: &std::path::Path,
    info: &crate::SourceInspection,
) -> Result<Folder, StepError> {
    let project = if info.is_project {
        None
    } else {
        let stem = || path.file_stem().map(|s| s.to_string_lossy().into_owned());
        let title = profile
            .managed_folder
            .then(stem)
            .flatten()
            .or_else(|| info.title())
            .or_else(|| {
                info.detected?;
                if files.is_dir(path) {
                    path.file_name().map(|s| s.to_string_lossy().into_owned())
                } else {
                    stem()
                }
            })
            .ok_or_else(|| {
                StepError::Source(
                    "No title found in this source, so no project folder was made.".into(),
                )
            })?;
        let library = library.ok_or_else(|| {
            StepError::Source("No library folder: start the launcher with --library.".into())
        })?;
        Some((library.to_path_buf(), title))
    };
    // The folder is made at Continue (empty relift.toml: all defaults),
    // before relift is asked for its settings.
    let mut fresh = false;
    let dir = match project {
        None => crate::inspect::project_dir(files, path).to_owned(),
        Some((library, title)) => {
            let mut name = project_dir_name(&title);
            if profile.managed_folder {
                name = crate::web_library::raw_folder(files, &library, &name, path)
                    .map_err(|e| StepError::Source(e.to_string()))?;
            }
            let dir = library.join(name);
            if files.len(&dir.join("relift.toml")).is_ok() {
                dir
            } else if profile.managed_folder {
                fresh = true;
                files
                    .write(&dir.join("relift.toml"), b"")
                    .map_err(|e| StepError::Source(e.to_string()))?;
                dir
            } else {
                fresh = true;
                create_project_in(files, &library, &title, &[], &BTreeMap::new())
                    .map_err(StepError::Source)?
            }
        }
    };
    let (source, stem) = web_names(path, info);
    Ok(Folder {
        dir,
        fresh,
        stem,
        source,
    })
}

/// The second half of Continue, once relift's settings document is in hand.
pub fn finish_step(
    files: &dyn crate::platform::Files,
    schema: Result<serde_json::Value, String>,
    folder: &Folder,
    guest: Option<&str>,
    defaults: Option<&super::preferences::BuildDefaults>,
) -> Result<SettingsView, StepError> {
    let (dir, fresh) = (&folder.dir, folder.fresh);
    let output = crate::platform::profile::CURRENT
        .output_row
        .then(|| crate::web_library::output_name(&folder.stem));
    let doc = schema.map_err(StepError::Settings)?;
    let mut view =
        SettingsView::from_schema_in(files, &doc, guest, dir).map_err(StepError::Settings)?;
    view.output = output;
    view.source_name = crate::platform::profile::CURRENT
        .output_row
        .then(|| folder.source.clone());
    if !fresh
        && !crate::platform::profile::CURRENT.plain_review
        && guest.is_some_and(|id| id != "library")
    {
        if let Some(saved) = crate::rebuild::load(dir)
            .map_err(|e| StepError::Settings(e.to_string()))?
            .filter(|receipt| Some(receipt.inputs.guest.as_str()) == guest)
            .and_then(|receipt| receipt.inputs.settings)
        {
            view.restore(saved);
        }
    }
    if let Some(defaults) = defaults.filter(|_| fresh) {
        view.resource_defaults = Some((defaults.ram, defaults.cpu));
        let selected: Vec<_> = view
            .targets
            .iter()
            .enumerate()
            .filter_map(|(i, t)| defaults.targets.contains(&t.id).then_some(i))
            .collect();
        if !selected.is_empty() {
            view.selected = selected;
        }
        if let Some((control, value)) = &mut view.build_type {
            let mode = if defaults.dev { "dev" } else { "release" };
            if control.choices.iter().any(|(id, _)| id == mode) {
                *value = mode.into();
            }
        }
    }
    Ok(view)
}

pub(super) fn show(ui: &mut egui::Ui, phone: bool, state: &mut Result<SettingsView, String>) {
    show_for(&crate::platform::profile::CURRENT, ui, phone, state);
}

fn show_for(
    profile: &crate::platform::profile::Profile,
    ui: &mut egui::Ui,
    phone: bool,
    state: &mut Result<SettingsView, String>,
) {
    use egui::RichText;
    ui.label(RichText::new("Build settings").font(super::bold(if phone { 24. } else { 28. })));
    let subtitle = match (
        &profile.output_row,
        state.as_ref().ok().and_then(|v| v.source_name.clone()),
    ) {
        (true, Some(name)) => name,
        _ => "Choose where to keep the project and how to package the program.".to_owned(),
    };
    ui.label(RichText::new(subtitle).color(super::tone_mut()));
    ui.add_space(16.);
    let view = match state {
        Ok(v) => v,
        Err(e) => {
            ui.colored_label(egui::Color32::DARK_RED, e.as_str());
            return;
        }
    };
    ui.visuals_mut().hyperlink_color = super::tone_accent();
    folder(ui, view, profile);
    if let Some(only) = profile.only_target {
        fixed_target(ui, &only);
        if let Some(name) = view.output.as_deref().filter(|_| profile.output_row) {
            output_row(ui, name);
        }
    } else {
        ui.label(RichText::new("Build for").font(super::bold(16.)));
        ui.add_space(20.);
        target_rows(ui, view);
    }
    if cfg!(target_os = "linux")
        && view.target_ids().any(|id| id == "host")
        && view.fields.iter().any(|f| f.path() == "package.appimage")
    {
        let image = view.appimage();
        let mut selection = toml::Value::String(if image { "always" } else { "never" }.into());
        let control = Control {
            title: "Linux package".into(),
            help: if image {
                "Builder manages appimagetool for this build."
            } else {
                "Build without an AppImage."
            }
            .into(),
            choices: vec![
                ("always".into(), "AppImage".into()),
                ("never".into(), "Executable only".into()),
            ],
        };
        if row(ui, phone, "package.appimage", &control, &mut selection) {
            view.values.insert("package.appimage".into(), selection);
        }
    }
    for f in &view.fields {
        if let (Some(control), Some(default)) = (&f.control, &f.default) {
            let path = f.path();
            let mut value = view.values.get(&path).unwrap_or(default).clone();
            if row(ui, phone, &path, control, &mut value) {
                view.values.insert(path, value);
            }
        }
    }
    if let Some((control, value)) = &mut view.build_type {
        row(ui, phone, "build-type", control, value);
    }
}

fn note(ui: &mut egui::Ui, text: &str) {
    ui.label(egui::RichText::new(text).size(13.).color(super::tone_mut()));
}

/// The built file, as a settings row: name and help left, file name right.
fn output_row(ui: &mut egui::Ui, name: &str) {
    ui.horizontal(|ui| {
        ui.vertical(|ui| {
            ui.spacing_mut().item_spacing.y = 4.;
            ui.label(egui::RichText::new("Output").font(super::bold(15.)));
            note(ui, "Run here or save a copy.");
        });
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
            ui.label(egui::RichText::new(name).monospace());
        });
    });
    ui.separator();
}

/// The platform's one target, as a settings row: name and help left, value right.
fn fixed_target(ui: &mut egui::Ui, only: &crate::platform::profile::OnlyTarget) {
    ui.horizontal(|ui| {
        ui.vertical(|ui| {
            ui.spacing_mut().item_spacing.y = 4.;
            ui.label(egui::RichText::new("Target").font(super::bold(15.)));
            note(ui, only.help);
        });
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
            ui.label(egui::RichText::new(only.id).font(super::bold(15.)));
        });
    });
    ui.separator();
}

fn folder(ui: &mut egui::Ui, view: &mut SettingsView, profile: &crate::platform::profile::Profile) {
    let Some(dir) = &view.project else { return };
    let path = dir.display().to_string();
    ui.horizontal(|ui| {
        ui.vertical(|ui| {
            ui.set_width((ui.available_width() - 152.).max(60.));
            ui.spacing_mut().item_spacing.y = 4.;
            ui.label(egui::RichText::new("Project folder").font(super::bold(15.)));
            let home = profile.project_home;
            note(
                ui,
                &if home.is_empty() {
                    super::source_view::review::short_path(dir)
                } else {
                    home.to_owned()
                },
            );
        });
        if profile.managed_folder {
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if ui.link("Manage…").nav().clicked() {
                    view.manage = true;
                }
            });
        } else if ui
            .add_sized([140., 44.], egui::Button::new("Choose folder…"))
            .nav()
            .clicked()
        {
            view.folder_input = Some(path);
            view.folder_error = None;
        }
    });
    if let Some(input) = &mut view.folder_input {
        let edit = ui.add(
            egui::TextEdit::singleline(input)
                .desired_width(f32::INFINITY)
                .hint_text("Project folder path"),
        );
        let edit = edit.nav_field("Project folder path", input);
        let apply = ui
            .horizontal(|ui| {
                let apply = ui.button("Use folder").nav().clicked();
                if ui.button("Cancel").nav().clicked() {
                    view.folder_input = None;
                    view.folder_error = None;
                }
                apply
            })
            .inner
            || (edit.lost_focus() && ui.input(|i| i.key_pressed(egui::Key::Enter)));
        if apply {
            if let Some(dir) = view.folder_input.as_ref().map(std::path::PathBuf::from) {
                match choose_folder(view, dir) {
                    Ok(()) => {
                        view.folder_input = None;
                        view.folder_error = None;
                    }
                    Err(e) => view.folder_error = Some(e),
                }
            }
        }
        if let Some(e) = &view.folder_error {
            ui.colored_label(egui::Color32::DARK_RED, e.as_str());
        }
    }
    ui.separator();
    if profile.managed_folder {
        return;
    }
    ui.label(
        egui::RichText::new(if view.has_recipe {
            "Using the existing relift.toml. The file will not be replaced."
        } else {
            "relift will create the folder if needed and write relift.toml when you build."
        })
        .size(13.)
        .color(super::source_view::tone_good()),
    );
}

fn choose_folder(view: &mut SettingsView, dir: std::path::PathBuf) -> Result<(), String> {
    if !dir.is_absolute() {
        return Err("Enter a full folder path.".into());
    }
    if view.project.as_ref() == Some(&dir) {
        return Ok(());
    }
    if dir.exists() {
        if !dir.join("relift.toml").is_file() {
            return Err("Choose a new folder or an existing project.".into());
        }
        (view.values, view.has_recipe) = open_project(&dir, &view.fields)?;
        view.resource_defaults = None;
    } else {
        std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
        std::fs::File::create_new(dir.join("relift.toml")).map_err(|e| e.to_string())?;
        view.has_recipe = false;
    }
    view.project = Some(dir);
    view.saved_resources = None;
    Ok(())
}

fn target_rows(ui: &mut egui::Ui, view: &mut SettingsView) {
    let targets = &view.targets;
    let mut remove = None;
    for i in 0..view.selected.len() {
        let current = view.selected[i];
        let available: Vec<_> = (0..targets.len())
            .filter(|&j| j == current || !view.selected.contains(&j))
            .collect();
        let mut next = current;
        let width = ui.available_width() - ui.spacing().item_spacing.x;
        ui.horizontal_top(|ui| {
            for (is_os, w, label) in [
                (true, width * 0.56, "Operating system"),
                (false, width * 0.44, "Architecture"),
            ] {
                ui.vertical(|ui| {
                    ui.set_width(w);
                    ui.spacing_mut().item_spacing.y = 4.;
                    ui.label(egui::RichText::new(label).size(13.));
                    let name = |j: usize| {
                        if is_os {
                            &targets[j].os
                        } else {
                            &targets[j].arch
                        }
                    };
                    let mut options = Vec::new();
                    for &j in &available {
                        if !is_os && targets[j].os != targets[current].os {
                            continue;
                        }
                        if !options.iter().any(|&k| name(k) == name(j)) {
                            options.push(j);
                        }
                    }
                    ui.spacing_mut().interact_size.y = 44.;
                    if options.len() == 1 {
                        let (rect, _) =
                            ui.allocate_exact_size(egui::vec2(w, 44.), egui::Sense::hover());
                        ui.painter().rect_stroke(
                            rect,
                            8,
                            egui::Stroke::new(1., super::tone_line()),
                            egui::StrokeKind::Inside,
                        );
                        ui.painter().text(
                            rect.left_center() + egui::vec2(12., 0.),
                            egui::Align2::LEFT_CENTER,
                            name(current),
                            egui::FontId::proportional(15.),
                            super::tone_ink(),
                        );
                    } else {
                        egui::ComboBox::from_id_salt((i, label))
                            .width(w)
                            .selected_text(name(current))
                            .show_ui(ui, |ui| {
                                for j in options {
                                    if ui
                                        .selectable_label(name(j) == name(current), name(j))
                                        .option(ui)
                                        && name(j) != name(current)
                                    {
                                        next = j;
                                    }
                                }
                            })
                            .response
                            .nav();
                    }
                });
            }
        });
        view.selected[i] = next;
        ui.scope(|ui| {
            ui.spacing_mut().interact_size.y = 18.;
            ui.horizontal_wrapped(|ui| {
                if let Some(reason) = view.unavailable(&targets[next]) {
                    ui.label(
                        egui::RichText::new(reason)
                            .size(13.)
                            .color(super::source_view::tone_error()),
                    );
                } else if targets[next].id == "host" {
                    note(ui, "This computer");
                } else {
                    note(
                        ui,
                        &format!("{} · {}", targets[next].os, targets[next].arch),
                    );
                }
                if view.selected.len() > 1 && ui.link("Remove").nav().clicked() {
                    remove = Some(i);
                }
            });
        });
    }
    if let Some(i) = remove {
        view.selected.remove(i);
    }
    if let Some(first) = (0..targets.len())
        .find(|&j| !view.selected.contains(&j) && view.unavailable(&targets[j]).is_none())
    {
        let add =
            egui::Button::new(egui::RichText::new("+ Add target").color(super::tone_accent()))
                .frame(false)
                .min_size(egui::vec2(0., 44.));
        if ui.add(add).nav().clicked() {
            view.selected.push(first);
        }
    }
    view.apple.show(ui, &mut view.setup);
    ui.add_space(8.);
}

fn row(
    ui: &mut egui::Ui,
    phone: bool,
    id: &str,
    control: &Control,
    value: &mut toml::Value,
) -> bool {
    let before = value.clone();
    let width = if phone {
        ui.available_width()
    } else {
        240_f32.min(ui.available_width() * 0.45)
    };
    let content = |ui: &mut egui::Ui| {
        ui.vertical(|ui| {
            if !phone {
                ui.set_width((ui.available_width() - width - 12.).max(60.));
            }
            ui.label(egui::RichText::new(&control.title).font(super::bold(15.)));
            if !control.help.is_empty() {
                note(ui, &control.help);
            }
        });
        match value {
            toml::Value::Boolean(on) => {
                let (hit, mut response) =
                    ui.allocate_exact_size(egui::vec2(44., 44.), egui::Sense::click());
                response.register(Role::Toggle);
                if response.clicked() {
                    *on = !*on;
                    response.mark_changed();
                }
                response.widget_info(|| {
                    egui::WidgetInfo::selected(
                        egui::Role::CheckBox,
                        ui.is_enabled(),
                        *on,
                        &control.title,
                    )
                });
                let track = egui::Rect::from_center_size(hit.center(), egui::vec2(44., 24.));
                ui.painter().rect_filled(
                    track,
                    12,
                    if *on {
                        super::tone_accent()
                    } else {
                        super::tone_mut()
                    },
                );
                ui.painter().circle_filled(
                    hit.center() + egui::vec2(if *on { 10. } else { -10. }, 0.),
                    9.,
                    super::tone_paper(),
                );
                if response.has_focus() {
                    ui.painter().rect_stroke(
                        track.expand(3.),
                        15,
                        egui::Stroke::new(2., super::tone_accent()),
                        egui::StrokeKind::Outside,
                    );
                }
            }
            toml::Value::String(s) => {
                let label = control
                    .choices
                    .iter()
                    .find(|(key, _)| key == s)
                    .map_or("Choose…", |(_, v)| v.as_str());
                ui.spacing_mut().interact_size.y = 44.;
                egui::ComboBox::from_id_salt(id)
                    .selected_text(label)
                    .width(width)
                    .show_ui(ui, |ui| {
                        for (key, label) in &control.choices {
                            ui.selectable_value(s, key.clone(), label).option(ui);
                        }
                    })
                    .response
                    .nav();
            }
            _ => {}
        }
    };
    if phone {
        ui.vertical(content);
    } else {
        ui.horizontal(content);
    }
    ui.separator();
    *value != before
}

#[cfg(test)]
mod tests {
    use super::*;

    fn picker_text(view: &mut SettingsView) -> String {
        let ctx = egui::Context::default();
        super::super::install_fonts(&ctx);
        crate::test_frame(&ctx, egui::RawInput::default(), |ui| target_rows(ui, view))
            .shapes
            .into_iter()
            .filter_map(|s| match s.shape {
                egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                _ => None,
            })
            .collect::<Vec<_>>()
            .join("\n")
    }

    #[test]
    fn apple_setup_actions_follow_the_active_sdk() {
        let mut view = SettingsView::new(vec![], None).unwrap();
        view.targets[0].os = "macOS".into();
        view.apple = apple::Tools::Missing;
        let missing = picker_text(&mut view);
        assert!(!view.targets_ready());
        for label in [
            "Apple developer tools required.",
            "Install Command Line Tools…",
            "Open Xcode in App Store…",
            "Check again",
        ] {
            assert!(missing.contains(label), "{missing}");
        }
        view.apple = apple::Tools::MacOnly;
        assert!(view.targets_ready());
        for os in ["iOS", "iOS Simulator"] {
            view.targets[0].os = os.into();
            assert!(!view.targets_ready());
        }
        let clt = picker_text(&mut view);
        assert!(clt.contains("macOS SDK ready. Install full Xcode for iOS targets."));
        assert!(!clt.contains("Install Command Line Tools…"));
        assert!(clt.contains("Open Xcode in App Store…"));
        assert!(clt.contains("Check again"));
        view.apple = apple::Tools::Xcode;
        assert!(view.targets_ready());
        let full = picker_text(&mut view);
        assert!(!full.contains("Check again"));
        assert!(full.contains("macOS SDK, Xcode and iOS SDKs found. Signing checked before build."));
    }

    #[test]
    #[cfg(target_os = "macos")]
    fn apple_picker_reports_selected_developer_tools() {
        let mut view = SettingsView::new(vec![], None).unwrap();
        let text = picker_text(&mut view);
        assert!(
            text.contains("macOS SDK, Xcode and iOS SDKs found. Signing checked before build.")
                || text.contains("Check again"),
            "{text}"
        );
        assert_eq!(
            view.targets_ready(),
            !text.contains("Apple developer tools required.")
        );
    }

    #[test]
    #[cfg(not(target_os = "macos"))]
    fn apple_choices_explain_why_a_mac_is_required() {
        let dir = tempfile::tempdir().unwrap();
        crate::fixture_file(dir.path().join("relift.toml"), "").unwrap();
        let doc = serde_json::json!({
            "properties": {},
            "x-relift-targets": [{"id":"host", "os":"Linux", "arch":"x86-64"}]
        });
        let mut view = SettingsView::from_schema(&doc, None, dir.path()).unwrap();
        for os in ["macOS", "iOS", "iOS Simulator"] {
            let index = view
                .targets
                .iter()
                .position(|t| t.os == os)
                .expect("visible Apple choice");
            view.selected.push(index);
        }
        let text = picker_text(&mut view);
        assert!(
            text.contains(if cfg!(target_os = "linux") {
                "Provide a matching SDK with --apple-sdk."
            } else {
                "Requires a Mac with Apple developer tools."
            }),
            "{text}"
        );
        assert!(text.contains(if cfg!(target_os = "linux") {
            "Apple cross-builds are signed ad hoc."
        } else {
            "Apple targets require a Mac."
        }));
        assert!(!text.contains("Check again"));
        assert!(!view.targets_ready());
        view.selected.truncate(1);
        assert!(view.targets_ready());
        assert!(!picker_text(&mut view).contains("+ Add target"));
    }

    #[test]
    fn settings_draws_only_labelled_build_controls() {
        let schema = r#"{"properties":{
          "jobs":{"title":"Workers","type":"integer","default":0,"x-relift-launcher":"resources"},
          "debug":{"title":"Debugger","type":"boolean","default":true,"x-relift-apply":"start"},
          "color":{"type":"string","default":"auto"},
          "more":{"type":"object","properties":{
            "flavor":{"title":"Build type","type":"string","default":"dev","enum":["dev","release"],"x-relift-labels":["Development","Release"],"x-relift-launcher":"settings","description":"Long CLI details","x-relift-help":"Shorter builds."},
            "feature":{"title":"Game features","type":"boolean","default":true,"x-relift-launcher":"settings"}
          }}
        }}"#;
        let ctx = egui::Context::default();
        super::super::install_fonts(&ctx);
        let mut state = SettingsView::new(parse_schema(schema).unwrap(), None);
        let frame = crate::test_frame(&ctx, egui::RawInput::default(), |ui| {
            show(ui, false, &mut state)
        });
        assert!(frame.shapes.iter().any(|s| matches!(&s.shape, egui::Shape::Rect(r) if r.fill == super::super::tone_accent() && r.rect.width() == 44.)), "on switch");
        let text = frame
            .shapes
            .into_iter()
            .filter_map(|s| match s.shape {
                egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                _ => None,
            })
            .collect::<Vec<_>>()
            .join("\n");
        for label in [
            "Build for",
            "Operating system",
            "Architecture",
            "Build type",
            "Development",
            "Shorter builds.",
            "Game features",
        ] {
            assert!(text.contains(label), "missing {label}: {text}");
        }
        for hidden in [
            "jobs",
            "Workers",
            "Debugger",
            "color",
            "flavor",
            "Advanced",
            "Long CLI details",
        ] {
            assert!(!text.contains(hidden), "unexpected {hidden}: {text}");
        }
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn linux_package_paints_the_help_for_the_selected_format() {
        let schema = r#"{"properties":{"package":{"type":"object","properties":{
            "appimage":{"type":"string","default":"always","enum":["always","never"]}
        }}},"x-relift-targets":[{"id":"host","os":"Linux","arch":"x86-64"}]}"#;
        for (value, expected) in [
            ("always", "Builder manages appimagetool for this build."),
            ("never", "Build without an AppImage."),
        ] {
            let mut state = SettingsView::new(parse_schema(schema).unwrap(), None);
            state
                .as_mut()
                .unwrap()
                .values
                .insert("package.appimage".into(), toml::Value::String(value.into()));
            let ctx = egui::Context::default();
            super::super::install_fonts(&ctx);
            let frame = crate::test_frame(&ctx, egui::RawInput::default(), |ui| {
                show(ui, false, &mut state)
            });
            let labels = frame
                .shapes
                .iter()
                .filter_map(|s| match &s.shape {
                    egui::Shape::Text(t) => Some(t.galley.text()),
                    _ => None,
                })
                .collect::<Vec<_>>();
            assert!(labels.contains(&expected), "{labels:?}");
        }
    }

    fn drawn(profile: &crate::platform::profile::Profile) -> String {
        let ctx = egui::Context::default();
        super::super::install_fonts(&ctx);
        let mut state = SettingsView::new(parse_schema(r#"{"properties":{}}"#).unwrap(), None);
        if let Ok(view) = &mut state {
            view.targets = vec![Target::host_for(profile)];
        }
        let frame = crate::test_frame(&ctx, egui::RawInput::default(), |ui| {
            show_for(profile, ui, false, &mut state)
        });
        frame
            .shapes
            .into_iter()
            .filter_map(|s| match s.shape {
                egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                _ => None,
            })
            .collect::<Vec<_>>()
            .join("\n")
    }

    fn drawn_with_project(profile: &crate::platform::profile::Profile) -> String {
        let ctx = egui::Context::default();
        super::super::install_fonts(&ctx);
        let files = crate::platform::MemFiles::default();
        crate::platform::Files::write(
            &files,
            std::path::Path::new("library/pad-game/relift.toml"),
            b"",
        )
        .unwrap();
        let mut state = SettingsView::new_in(
            &files,
            parse_schema(r#"{"properties":{}}"#).unwrap(),
            Some(std::path::Path::new("library/pad-game")),
        );
        if let Ok(view) = &mut state {
            view.targets = vec![Target::host_for(profile)];
            view.output = Some("pad.wasm".into());
            view.source_name = Some("pad.gb".into());
        }
        let frame = crate::test_frame(&ctx, egui::RawInput::default(), |ui| {
            show_for(profile, ui, false, &mut state)
        });
        frame
            .shapes
            .into_iter()
            .filter_map(|s| match s.shape {
                egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                _ => None,
            })
            .collect::<Vec<_>>()
            .join("\n")
    }

    #[test]
    fn the_web_profile_names_the_source_under_the_heading_as_web_1_draws_it() {
        let web = drawn_with_project(&crate::platform::profile::Profile::WEB);
        assert!(web.contains("pad.wasm"));
        assert!(web.contains("pad.gb"), "{web}");
        assert!(!web.contains("Choose where to keep the project"), "{web}");
        let desktop = drawn_with_project(&crate::platform::profile::Profile::DESKTOP);
        assert!(desktop.contains("Choose where to keep the project"));
        assert!(!desktop.contains("pad.gb"));
    }

    #[test]
    fn the_web_profile_draws_manage_and_output_and_no_creation_note() {
        let text = drawn_with_project(&crate::platform::profile::Profile::WEB);
        for shown in [
            "Project folder",
            "Private storage in this browser.",
            "Manage…",
            "Output",
            "Run here or save a copy.",
            "pad.wasm",
        ] {
            assert!(text.contains(shown), "missing {shown}: {text}");
        }
        for hidden in ["Choose folder…", "relift will create the folder"] {
            assert!(!text.contains(hidden), "unexpected {hidden}: {text}");
        }
        let desktop = drawn_with_project(&crate::platform::profile::Profile::DESKTOP);
        assert!(desktop.contains("Choose folder…") && desktop.contains("relift will create"));
        assert!(!desktop.contains("Output"));
    }

    #[test]
    fn the_web_profile_offers_only_webassembly_as_web_1_draws_it() {
        let text = drawn(&crate::platform::profile::Profile::WEB);
        for shown in [
            "Target",
            "Only WebAssembly is available here.",
            "wasm32-wasip1",
        ] {
            assert!(text.contains(shown), "missing {shown}: {text}");
        }
        for hidden in [
            "Operating system",
            "Architecture",
            "+ Add target",
            "This computer",
        ] {
            assert!(!text.contains(hidden), "unexpected {hidden}: {text}");
        }
    }

    #[test]
    fn the_desktop_profile_keeps_the_operating_system_picker() {
        let text = drawn(&crate::platform::profile::Profile::DESKTOP);
        assert!(text.contains("Operating system") && text.contains("Architecture"));
        assert!(!text.contains("Only WebAssembly"));
    }

    #[test]
    fn project_selection_settings_accepts_a_bare_manifest_and_a_folder_named_like_one() {
        use crate::platform::{Files, MemFiles};
        use std::path::Path;
        for (path, expected) in [
            ("relift.toml", "."),
            ("game/relift.toml", "game/relift.toml"),
        ] {
            let files = MemFiles::default();
            let dir = Path::new(expected);
            files
                .write(&dir.join("relift.toml"), b"[game]\nguest='gb'\n")
                .unwrap();
            let path = Path::new(path);
            let info = crate::inspect_in(&files, path).unwrap();
            let folder = prepare_project(&files, None, path, &info).unwrap();
            assert_eq!(folder.dir, dir);
            assert!(!folder.fresh);
        }
    }

    #[test]
    fn the_step_fetches_the_schema_in_the_prepared_project() {
        use crate::platform::Files;
        let files = crate::platform::MemFiles::default();
        let library = std::path::PathBuf::from("lib");
        let info = crate::inspect_in(
            &crate::platform::MemFiles::default(),
            std::path::Path::new(""),
        )
        .unwrap();
        assert!(info.title().is_none());
        let doc = serde_json::json!({"properties": {}});
        let named = crate::SourceInspection::named_for_test("gb", "Pad Game");
        let source = std::path::Path::new("input/pad.gb");
        let missing = open_step_from(
            &files,
            |_| panic!("read settings before the source was accepted"),
            Some(&library),
            source,
            &info,
            Some("gb"),
            None,
        );
        assert!(matches!(missing, Err(StepError::Source(_))));

        let view = open_step_from(
            &files,
            |dir: &std::path::Path| {
                assert!(dir.starts_with(&library));
                assert!(files.len(&dir.join("relift.toml")).is_ok());
                Ok(doc)
            },
            Some(&library),
            source,
            &named,
            Some("gb"),
            None,
        )
        .unwrap();
        assert!(view
            .project
            .as_deref()
            .is_some_and(|p| p.starts_with(&library)));
        let failed = open_step_from(
            &files,
            |_| Err("relift settings --json failed: boom".into()),
            Some(&library),
            source,
            &named,
            Some("gb"),
            None,
        );
        assert!(matches!(failed, Err(StepError::Settings(e)) if e.contains("boom")));
        assert!(!library.exists(), "nothing was written to the real disk");
    }

    #[test]
    fn a_project_is_created_and_reopened_through_files_with_no_disk() {
        use crate::platform::{Files, MemFiles};
        let files = MemFiles::default();
        let dir = create_project_in(
            &files,
            std::path::Path::new("library"),
            "Pad Game",
            &[],
            &BTreeMap::new(),
        )
        .unwrap();
        assert!(files.exists(&dir.join("relift.toml")));
        assert!(create_project_in(
            &files,
            std::path::Path::new("library"),
            "Pad Game",
            &[],
            &BTreeMap::new()
        )
        .unwrap_err()
        .contains("already exists"));
        let (values, has_recipe) = open_project_in(&files, &dir, &[]).unwrap();
        assert!(values.is_empty() && !has_recipe);
        assert!(open_project_in(&files, std::path::Path::new("library/none"), &[]).is_err());
    }

    #[test]
    fn the_web_target_builds_with_its_own_id() {
        let target = Target::host_for(&crate::platform::profile::Profile::WEB);
        assert_eq!(
            (target.id.as_str(), target.os.as_str()),
            ("wasm32-wasip1", "WebAssembly")
        );
    }

    #[test]
    fn build_flags_are_guest_specific_and_never_written_as_toml() {
        let dir = scratch("build-flags");
        crate::fixture_file(dir.join("relift.toml"), "").unwrap();
        let doc = serde_json::json!({
            "properties": {},
            "x-relift-targets": [
                {"id":"host", "os":"Linux", "arch":"x86-64"},
                {"id":"android-arm64", "os":"Android", "arch":"ARM64"}
            ],
            "x-relift-build-types": {"gb": {
                "title":"Build type", "type":"string", "default":"release",
                "enum":["release","dev"], "x-relift-labels":["Release","Development"],
                "x-relift-launcher":"settings", "x-relift-help":"Shorter builds.\nMore text."
            }}
        });
        let gb = SettingsView::from_schema(&doc, Some("gb"), &dir).unwrap();
        assert_eq!(gb.targets[1].id, "android-arm64");
        assert_eq!(gb.selected, [0]);
        let (control, value) = gb.build_type.unwrap();
        assert_eq!(control.help, "Shorter builds.");
        assert_eq!(control.choices[1].1, "Development");
        assert_eq!(value.as_str(), Some("release"));
        assert!(changed_toml(&gb.fields, &gb.values).is_empty());
        let switch = SettingsView::from_schema(&doc, Some("switch"), &dir).unwrap();
        assert!(switch.build_type.is_none());
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn folder_change_never_overwrites_an_existing_file() {
        let dir = scratch("folder");
        let mut view = SettingsView::new(parse_schema(SCHEMA).unwrap(), None).unwrap();
        assert!(choose_folder(&mut view, dir.clone()).is_err());
        choose_folder(&mut view, dir.join("new")).unwrap();
        assert!(dir.join("new/relift.toml").is_file());
        let manifest = dir.join("relift.toml");
        crate::fixture_file(&manifest, "jobs = 4").unwrap();
        choose_folder(&mut view, dir.clone()).unwrap();
        assert_eq!(view.values["jobs"].as_integer(), Some(4));
        assert_eq!(std::fs::read_to_string(manifest).unwrap(), "jobs = 4");
        std::fs::remove_dir_all(dir).unwrap();
    }

    fn folder_text(view: &mut SettingsView) -> String {
        let ctx = egui::Context::default();
        super::super::install_fonts(&ctx);
        crate::test_frame(&ctx, egui::RawInput::default(), |ui| {
            folder(ui, view, &crate::platform::profile::Profile::DESKTOP)
        })
        .shapes
        .into_iter()
        .filter_map(|s| match s.shape {
            egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
            _ => None,
        })
        .collect::<Vec<_>>()
        .join("\n")
    }

    #[test]
    fn a_recipe_with_only_project_tables_is_existing_before_any_settings_edit() {
        use crate::platform::{Files, MemFiles};
        let files = MemFiles::default();
        let path = std::path::Path::new("game/relift.toml");
        files.write(path, b"[game]\nguest = 'nds'\n").unwrap();
        let info = crate::inspect_in(&files, path).unwrap();
        let folder = prepare_project(&files, None, path, &info).unwrap();
        let doc = serde_json::json!({"properties": {}});
        let mut view = finish_step(&files, Ok(doc), &folder, Some("nds"), None).unwrap();
        assert!(view.values.is_empty());
        let note = folder_text(&mut view);
        assert!(note.contains("Using the existing relift.toml"), "{note}");
    }

    #[test]
    fn a_folder_with_nothing_written_says_relift_creates_it_at_build() {
        let dir = scratch("note");
        crate::fixture_file(dir.join("relift.toml"), "").unwrap();
        let mut view = SettingsView::new(vec![], Some(&dir)).unwrap();
        view.values
            .insert("package.appimage".into(), "never".into());
        let fresh = folder_text(&mut view);
        assert!(
            fresh.contains(
                "relift will create the folder if needed and write relift.toml when you build."
            ),
            "{fresh}"
        );
        crate::fixture_file(dir.join("relift.toml"), "jobs = 5\n").unwrap();
        let f = parse_schema(SCHEMA).unwrap();
        let mut view = SettingsView::new(f, Some(&dir)).unwrap();
        let existing = folder_text(&mut view);
        assert!(existing.contains("Using the existing relift.toml. The file will not be replaced."));
        assert!(!existing.contains("relift will create"));
        choose_folder(&mut view, dir.join("new")).unwrap();
        assert!(folder_text(&mut view).contains("relift will create"));
        crate::fixture_file(dir.join("relift.toml"), "[game]\nguest = 'nds'\n").unwrap();
        choose_folder(&mut view, dir.clone()).unwrap();
        assert!(folder_text(&mut view).contains("Using the existing relift.toml"));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn linux_apple_readiness_belongs_to_the_validated_target() {
        let dir = tempfile::tempdir().unwrap();
        crate::fixture_file(dir.path().join("relift.toml"), "").unwrap();
        let doc = serde_json::json!({
            "properties": {},
            "x-relift-apple-sdks": ["macos-x64"],
        });
        let mut view = SettingsView::from_schema(&doc, None, dir.path()).unwrap();
        let index = |id| view.targets.iter().position(|t| t.id == id).unwrap();
        let (x64, arm, ios) = (index("macos-x64"), index("macos-arm64"), index("ios-arm64"));
        for (target, ready) in [(x64, true), (arm, false), (ios, false)] {
            view.selected = vec![0, target];
            assert_eq!(view.targets_ready(), ready, "{}", view.targets[target].id);
        }
    }

    #[test]
    fn full_xcode_offers_the_other_mac_architecture_without_replacing_host() {
        for (native, other, id) in [
            ("ARM64", "x86-64", "macos-x64"),
            ("x86-64", "ARM64", "macos-arm64"),
        ] {
            let mut view = SettingsView {
                apple: apple::Tools::Xcode,
                targets: vec![Target {
                    id: "host".into(),
                    os: "macOS".into(),
                    arch: native.into(),
                }],
                selected: vec![0],
                ..Default::default()
            };
            view.show_apple_rows();
            view.show_apple_rows();
            let rows: Vec<_> = view
                .targets
                .iter()
                .map(|t| (t.id.as_str(), t.arch.as_str()))
                .collect();
            assert_eq!(rows, [("host", native), (id, other)]);
            assert_eq!(view.target_ids().collect::<Vec<_>>(), ["host"]);
            view.selected.push(1);
            assert!(view.targets_ready());
        }
    }

    #[test]
    fn apple_rows_stay_visible_until_every_apple_sdk_is_found() {
        for (tools, shown) in [
            (apple::Tools::OtherHost, true),
            (apple::Tools::Missing, true),
            (apple::Tools::MacOnly, true),
            (apple::Tools::Xcode, false),
        ] {
            let mut view = SettingsView::new(vec![], None).unwrap();
            view.apple = tools;
            view.show_apple_rows();
            assert_eq!(
                view.targets.iter().any(|t| t.os == "iOS"),
                shown,
                "{tools:?}"
            );
        }
    }

    #[test]
    fn apple_target_can_be_preselected_by_name_for_screenshots() {
        let mut view = SettingsView::new(vec![], None).unwrap();
        view.targets.push(Target {
            id: "macos-arm64".into(),
            os: "macOS".into(),
            arch: "ARM64".into(),
        });
        view.select_os("macOS");
        assert_eq!(view.targets[view.selected[0]].os, "macOS");
        view.select_os("Nonsense");
        assert_eq!(view.targets[view.selected[0]].os, "macOS");
    }

    fn scratch(name: &str) -> std::path::PathBuf {
        let d = std::env::temp_dir().join(format!("settings-test-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn settings_view_starts_at_defaults_or_loads_the_project() {
        let f = parse_schema(SCHEMA).unwrap();
        let fresh = SettingsView::new(f.clone(), None).unwrap();
        assert!(fresh.values.is_empty() && fresh.project.is_none());
        let dir = scratch("view");
        crate::fixture_file(dir.join("relift.toml"), "jobs = 5\n").unwrap();
        let opened = SettingsView::new(f, Some(&dir)).unwrap();
        assert_eq!(opened.values["jobs"].as_integer(), Some(5));
        assert_eq!(opened.project.as_deref(), Some(dir.as_path()));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn project_dir_name_is_sanitized() {
        assert_eq!(project_dir_name("0100ABCD12345000"), "0100ABCD12345000");
        assert_eq!(project_dir_name("LANTERN LAB/2"), "LANTERN_LAB_2");
        assert_eq!(project_dir_name(".."), "_");
        assert_eq!(project_dir_name(""), "_");
    }

    #[test]
    fn new_source_creates_folder_with_only_changed_values() {
        let lib = scratch("new");
        let f = parse_schema(SCHEMA).unwrap();
        let mut v = BTreeMap::new();
        v.insert("color".to_string(), toml::Value::String("auto".into()));
        v.insert("jobs".to_string(), toml::Value::Integer(4));
        let dir = create_project(&lib, "Lantern Lab", &f, &v).unwrap();
        assert_eq!(dir, lib.join("Lantern_Lab"));
        let t: toml::Table = std::fs::read_to_string(dir.join("relift.toml"))
            .unwrap()
            .parse()
            .unwrap();
        assert_eq!(t.len(), 1, "{t}");
        assert_eq!(t["jobs"].as_integer(), Some(4));
        assert!(
            create_project(&lib, "Lantern Lab", &f, &v).is_err(),
            "existing folder"
        );
        std::fs::remove_dir_all(&lib).unwrap();
    }

    #[test]
    fn existing_project_loads_its_relift_toml() {
        let dir = scratch("open");
        let f = parse_schema(SCHEMA).unwrap();
        crate::fixture_file(
            dir.join("relift.toml"),
            "jobs = 2\n[game]\nguest = \"gb\"\n",
        )
        .unwrap();
        let (v, has_recipe) = open_project(&dir, &f).unwrap();
        assert!(has_recipe);
        assert_eq!(v["jobs"].as_integer(), Some(2));
        assert!(open_project(&dir.join("missing"), &f).is_err());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    const SCHEMA: &str = r#"{
      "properties": {
        "color": {"default": "auto", "description": "color in output", "type": "string"},
        "jobs": {"default": 0, "description": "parallel jobs", "type": "integer"},
        "cache-dir": {"description": "cache", "type": "string"},
        "emit": {"type": "object", "properties": {
          "cold": {"default": true, "description": "cold copies", "type": "boolean"}
        }}
      }
    }"#;

    #[test]
    fn schema_gives_each_setting_with_its_default_and_nested_tables_as_groups() {
        let f = parse_schema(SCHEMA).unwrap();
        let paths: Vec<String> = f.iter().map(Field::path).collect();
        assert_eq!(paths, ["cache-dir", "color", "jobs", "emit.cold"]);
        assert_eq!(f[1].default, Some(toml::Value::String("auto".into())));
        assert_eq!(f[2].default, Some(toml::Value::Integer(0)));
        assert_eq!(f[0].default, None);
        assert_eq!(f[3].group.as_deref(), Some("emit"));
        assert_eq!(f[3].default, Some(toml::Value::Boolean(true)));
        assert!(parse_schema("not json").is_err());
    }

    /// Runs the relift binary in `RELIFT_BINARY` (one with `relift settings`).
    #[test]
    #[ignore = "set RELIFT_BINARY to a relift binary that has `relift settings`"]
    fn real_relift_schema_lists_its_settings_with_defaults() {
        let bin = std::env::var_os("RELIFT_BINARY").expect("RELIFT_BINARY");
        let doc = from_relift(std::path::Path::new(&bin), None).unwrap();
        let f = fields_from(&doc).unwrap();
        let jobs = f.iter().find(|f| f.path() == "jobs").expect("jobs");
        assert!(jobs.default.is_some(), "{jobs:?}");
        assert!(f.iter().any(|f| f.group.as_deref() == Some("emit")));
        assert!(from_relift(std::path::Path::new("/nonexistent/relift"), None).is_err());
    }

    #[test]
    fn relift_toml_holds_only_changed_values() {
        let f = parse_schema(SCHEMA).unwrap();
        let mut v = BTreeMap::new();
        v.insert("color".to_string(), toml::Value::String("auto".into()));
        assert_eq!(changed_toml(&f, &v), "");
        v.insert("jobs".to_string(), toml::Value::Integer(4));
        v.insert("emit.cold".to_string(), toml::Value::Boolean(false));
        let t: toml::Table = changed_toml(&f, &v).parse().unwrap();
        assert_eq!(t.len(), 2, "{t}");
        assert_eq!(t["jobs"].as_integer(), Some(4));
        assert_eq!(t["emit"]["cold"].as_bool(), Some(false));
    }

    #[test]
    fn existing_relift_toml_loads_its_settings_and_skips_project_tables() {
        let f = parse_schema(SCHEMA).unwrap();
        let v = load_values(
            &f,
            "jobs = 3\n[game]\nguest = \"gb\"\n[emit]\ncold = false\n",
        )
        .unwrap();
        assert_eq!(v.len(), 2, "{v:?}");
        assert_eq!(v["jobs"].as_integer(), Some(3));
        assert_eq!(v["emit.cold"].as_bool(), Some(false));
        assert!(load_values(&f, "jobs = ").is_err());
    }

    #[test]
    fn web_project_title_labels_settings_without_renaming_the_staged_folder() {
        use crate::platform::{profile::Profile, Files, MemFiles};
        let files = MemFiles::default();
        let path = std::path::Path::new("input/project-1");
        files
            .write(
                &path.join("relift.toml"),
                b"[game]\nguest='nds'\ntitle='DUALPIXELS'\n",
            )
            .unwrap();
        let info = crate::inspect_in(&files, path).unwrap();
        let folder = prepare_project_for(&Profile::WEB, &files, None, path, &info).unwrap();
        assert_eq!(folder.dir, path);
        assert_eq!(folder.source, "DUALPIXELS");
        assert_eq!(folder.stem, "DUALPIXELS");
    }

    #[test]
    fn web_raw_imports_do_not_share_storage_when_sanitized_stems_collide() {
        use crate::platform::{profile::Profile, Files, MemFiles};
        use std::path::Path;
        let files = MemFiles::default();
        let info = crate::SourceInspection::named_for_test("gb", "Shared");
        let mut dirs = std::collections::BTreeSet::new();
        for (i, name) in ["A B.gb", "A_B.gb", "島.gb", "月.gb", "A B.gb"]
            .iter()
            .enumerate()
        {
            let path = Path::new("input").join(name);
            files.write(&path, &[i as u8]).unwrap();
            let prepare = || {
                prepare_project_for(
                    &Profile::WEB,
                    &files,
                    Some(Path::new("library")),
                    &path,
                    &info,
                )
                .unwrap()
            };
            let dir = prepare().dir;
            assert_eq!(dir, prepare().dir);
            assert!(dirs.insert(dir.clone()), "{name} reused {dir:?}");
            let call = crate::platform::BuildCall {
                input: crate::platform::BuildInput::Raw {
                    name: name.to_string(),
                    bytes: files.snapshot(&path).unwrap(),
                    manual: false,
                },
                kind: crate::platform::BuildKind::Game,
                guest: Some("gb".into()),
                originals: Default::default(),
                jobs: 1,
            };
            crate::web_library::Pending::capture(&files, &dir, "Shared", &call)
                .publish(&files, Path::new("program.wasm"), &[i as u8], None)
                .unwrap()
                .recv()
                .unwrap()
                .unwrap();
            assert_eq!(dir, prepare().dir);
        }
        assert_eq!(crate::web_library::entries(&files).len(), dirs.len());
    }

    #[test]
    fn the_web_project_folder_is_named_by_the_file_not_the_cartridge_header() {
        use crate::platform::Files;
        let files = crate::platform::MemFiles::default();
        files
            .write(std::path::Path::new("input/pad.gb"), b"rom")
            .unwrap();
        let named = crate::SourceInspection::named_for_test("gb", "RELIFTCB");
        let folder = prepare_project_for(
            &crate::platform::profile::Profile::WEB,
            &files,
            Some(std::path::Path::new("library")),
            std::path::Path::new("input/pad.gb"),
            &named,
        )
        .unwrap();
        assert_eq!(folder.dir, std::path::Path::new("library/pad"));
    }
}
