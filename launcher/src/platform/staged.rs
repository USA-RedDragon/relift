//! A [`Cli`] for hosts that cannot start a process: the call's files are
//! copied out of [`Files`], an [`Exec`] runs the CLI somewhere else (a Worker)
//! over exactly those files, and the files it wrote are copied back.

use super::{Cli, CliCall, CliOutput, Files, Pending};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

/// The files a call reads and writes, by absolute guest path.
pub type Staged = Vec<(String, Vec<u8>)>;

/// What the executor is asked to run.
pub struct ExecJob {
    pub args: Vec<String>,
    pub cwd: Option<String>,
    pub files: Staged,
}

/// What it reports back.
pub struct ExecDone {
    pub code: Option<i32>,
    pub stdout: Vec<u8>,
    pub stderr: Vec<u8>,
    pub error: Option<String>,
    /// Every file that is new or changed, to copy into [`Files`].
    pub written: Staged,
}

/// Called once with the finished job.
pub type Done = Box<dyn FnOnce(ExecDone) + Send>;

/// Runs one job and calls `done` once, possibly from another thread.
pub trait Exec: Send + Sync {
    fn run(&self, job: ExecJob, done: Done);
}

pub struct StagedCli {
    exec: Arc<dyn Exec>,
    files: Arc<dyn Files>,
}

impl StagedCli {
    pub fn new(exec: Arc<dyn Exec>, files: Arc<dyn Files>) -> Self {
        Self { exec, files }
    }

    /// Guests whose staged projects support bundled mod settings.
    pub(crate) fn supports_bundled(guest: &str) -> bool {
        matches!(guest, "gb" | "gba" | "nds" | "n64")
    }
}

fn walk(files: &dyn Files, dir: &Path, out: &mut Staged) {
    let Ok(names) = files.list(dir) else { return };
    for name in names {
        let path = dir.join(name);
        if files.is_dir(&path) {
            walk(files, &path, out);
        } else if let Ok(bytes) = files.read(&path) {
            out.push((path.to_string_lossy().into_owned(), bytes));
        }
    }
}

/// The call's inputs: its working folder, and any argument that names a file or folder.
fn inputs(files: &dyn Files, call: &CliCall) -> Staged {
    let mut roots: Vec<PathBuf> = call.cwd.iter().cloned().collect();
    roots.extend(
        call.args
            .iter()
            .map(PathBuf::from)
            .filter(|p| files.exists(p)),
    );
    let mut out = Staged::new();
    for root in roots {
        if files.is_dir(&root) {
            walk(files, &root, &mut out);
        } else if let Ok(bytes) = files.read(&root) {
            out.push((root.to_string_lossy().into_owned(), bytes));
        }
    }
    out.sort_by(|a, b| a.0.cmp(&b.0));
    out.dedup_by(|a, b| a.0 == b.0);
    out
}

struct Waiting(Arc<Mutex<Option<CliOutput>>>);

impl Pending for Waiting {
    fn poll(&mut self) -> Option<CliOutput> {
        self.0.lock().unwrap_or_else(|e| e.into_inner()).take()
    }
}

/// Only the inventory consumed by `options::parse`. Build still validates the
/// mod sources and computes their hashes; preview must not fetch the WASI CLI.
fn bundled_preview(files: &dyn Files, cwd: Option<&Path>) -> Result<Vec<u8>, String> {
    let root = cwd.ok_or("Missing project folder.")?;
    let bytes = files
        .read(&root.join("relift.toml"))
        .map_err(|e| e.to_string())?;
    let doc = toml::from_slice(&bytes).map_err(|e| e.to_string())?;
    serde_json::to_vec(&bundled_inventory(&doc)?).map_err(|e| e.to_string())
}

pub(crate) fn bundled_inventory(doc: &serde_json::Value) -> Result<serde_json::Value, String> {
    use serde_json::{json, Value};
    let guest = doc["game"]["guest"].as_str().unwrap_or_default();
    if !StagedCli::supports_bundled(guest) {
        return Err(
            "Expected a Game Boy, Game Boy Advance, Nintendo DS or Nintendo 64 project.".into(),
        );
    }
    let mut settings = Vec::new();
    if let Some(entries) = doc.get("settings") {
        for (key, row) in entries.as_object().ok_or("Invalid project settings.")? {
            let mut s = row.as_object().ok_or("Invalid project setting.")?.clone();
            s.insert("key".into(), json!(key));
            s.entry("label").or_insert(json!(""));
            s.entry("description").or_insert(json!(""));
            s.entry("apply").or_insert(json!("start"));
            let default = match row["type"].as_str() {
                Some("bool") => json!(false),
                Some("int" | "float") => {
                    s.entry("step").or_insert(json!(0));
                    row["min"].clone()
                }
                Some("enum") => row["choices"][0].clone(),
                Some("string" | "key_binding") => json!(""),
                Some("action") => Value::Null,
                _ => return Err(format!("Invalid type for settings.{key}")),
            };
            s.entry("default").or_insert(default);
            settings.push(Value::Object(s));
        }
    }
    let mut bundled = Vec::new();
    let mut names = std::collections::BTreeSet::new();
    for row in doc["mods"]["bundled"]
        .as_array()
        .ok_or("Missing bundled mods.")?
    {
        let name = row["name"].as_str().ok_or("Missing bundled mod name.")?;
        if name.is_empty()
            || !name
                .bytes()
                .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_')
            || !names.insert(name)
        {
            return Err(format!("Invalid or duplicate bundled mod name: {name}"));
        }
        let key = format!("mod.{name}");
        let label = row["label"].as_str().unwrap_or(name);
        let description = row["description"].as_str().unwrap_or_default();
        let links = |field: &str| -> Result<&[Value], String> {
            match row.get(field) {
                None => Ok(&[]),
                Some(Value::Array(items)) if items.iter().all(Value::is_string) => Ok(items),
                Some(_) => Err(format!(
                    "mods.bundled {name}: {field} must be a list of strings"
                )),
            }
        };
        bundled.push(
            json!({"key":key, "name":name, "label":label, "description":description,
            "hidden":row["hidden"].as_bool().unwrap_or(false),
            "requires":links("requires")?, "exclusive":links("exclusive")?}),
        );
        let mut switch = json!({"key":key, "type":"bool", "label":label, "description":description,
            "default":row["default"].as_bool().unwrap_or(false), "apply":row["apply"].as_str().unwrap_or("start")});
        for field in ["mod", "order", "help", "page", "section"] {
            if let Some(value) = row.get(field) {
                switch[field] = value.clone();
            }
        }
        settings.push(switch);
    }
    for setting in &settings {
        let owner = setting["mod"].as_str().unwrap_or_default();
        if !owner.is_empty() && !names.contains(owner) {
            return Err(format!(
                "{} names unknown bundled mod {owner}",
                setting["key"]
            ));
        }
    }
    Ok(json!({"guest":guest, "bundled":bundled, "settings":settings}))
}

impl Cli for StagedCli {
    fn start(&self, call: CliCall) -> Box<dyn Pending> {
        if call.args == ["mods", "list", "--json"] {
            let output = match bundled_preview(self.files.as_ref(), call.cwd.as_deref()) {
                Ok(stdout) => CliOutput {
                    code: Some(0),
                    stdout,
                    ..CliOutput::default()
                },
                Err(message) => CliOutput {
                    code: Some(1),
                    stderr: message.into_bytes(),
                    ..CliOutput::default()
                },
            };
            return Box::new(Waiting(Arc::new(Mutex::new(Some(output)))));
        }
        let slot: Arc<Mutex<Option<CliOutput>>> = Arc::default();
        let (files, reply) = (self.files.clone(), slot.clone());
        let job = ExecJob {
            files: inputs(self.files.as_ref(), &call),
            cwd: call.cwd.as_ref().map(|p| p.to_string_lossy().into_owned()),
            args: call.args,
        };
        self.exec.run(
            job,
            Box::new(move |done| {
                let mut error = done.error;
                for (path, bytes) in &done.written {
                    if let Err(e) = files.write(Path::new(path), bytes) {
                        error.get_or_insert(e.to_string());
                    }
                }
                *reply.lock().unwrap_or_else(|e| e.into_inner()) = Some(CliOutput {
                    code: done.code,
                    stdout: done.stdout,
                    stderr: done.stderr,
                    spawn_error: error,
                });
            }),
        );
        Box::new(Waiting(slot))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::platform::MemFiles;

    struct Echo;

    impl Exec for Echo {
        fn run(&self, job: ExecJob, done: Done) {
            let names: Vec<_> = job.files.iter().map(|(p, _)| p.clone()).collect();
            done(ExecDone {
                code: Some(0),
                stdout: names.join(",").into_bytes(),
                stderr: job.cwd.unwrap_or_default().into_bytes(),
                error: None,
                written: vec![("proj/out/new.txt".into(), b"made".to_vec())],
            });
        }
    }

    fn cli(files: &MemFiles) -> StagedCli {
        StagedCli::new(Arc::new(Echo), Arc::new(files.clone()))
    }

    #[test]
    fn the_working_folder_and_named_files_are_staged_and_results_copied_back() {
        let files = MemFiles::default();
        files.write(Path::new("proj/relift.toml"), b"x").unwrap();
        files.write(Path::new("proj/deep/a.bin"), b"y").unwrap();
        files.write(Path::new("input/pad.gb"), b"rom").unwrap();
        files.write(Path::new("other/secret"), b"no").unwrap();
        let mut pending = cli(&files).start(CliCall {
            args: vec!["import".into(), "input/pad.gb".into(), "--flag".into()],
            cwd: Some("proj".into()),
        });
        let out = pending.poll().expect("answers at once");
        assert_eq!(out.code, Some(0));
        assert_eq!(
            String::from_utf8(out.stdout).unwrap(),
            "input/pad.gb,proj/deep/a.bin,proj/relift.toml"
        );
        assert_eq!(out.stderr, b"proj");
        assert_eq!(files.read(Path::new("proj/out/new.txt")).unwrap(), b"made");
        assert!(pending.poll().is_none(), "reported once");
    }

    #[test]
    fn nothing_outside_the_call_is_sent() {
        let files = MemFiles::default();
        files.write(Path::new("other/secret"), b"no").unwrap();
        let out = cli(&files)
            .start(CliCall {
                args: vec![],
                cwd: None,
            })
            .poll()
            .unwrap();
        assert!(out.stdout.is_empty());
    }

    fn preview(manifest: &[u8]) -> CliOutput {
        let files = MemFiles::default();
        files
            .write(Path::new("proj/relift.toml"), manifest)
            .unwrap();
        let later = Arc::new(Later(Mutex::default()));
        let cli = StagedCli::new(later.clone(), Arc::new(files));
        let mut pending = cli.start(CliCall {
            args: vec!["mods".into(), "list".into(), "--json".into()],
            cwd: Some("proj".into()),
        });
        assert!(
            later.0.lock().unwrap().is_none(),
            "worker requested before consent"
        );
        let out = pending.poll().unwrap();
        assert!(pending.poll().is_none());
        out
    }

    #[test]
    fn bundled_preview_reads_the_selected_manifest_without_starting_a_worker() {
        let out = preview(
            br#"
            [game]
            guest = "nds"
            [[mods.bundled]]
            name = "marker"
            label = "Entry marker"
            default = true
            source = "mods/marker.c"
            [[mods.bundled]]
            name = "internal"
            hidden = true
            source = "mods/internal.c"
            [settings.scale]
            type = "int"
            min = 2
            max = 8
            mod = "marker"
        "#,
        );
        assert_eq!(out.code, Some(0));
        let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
        assert_eq!(doc["bundled"][0]["key"], "mod.marker");
        assert_eq!(doc["bundled"][1]["hidden"], true);
        assert_eq!(doc["settings"][0]["key"], "scale");
        assert_eq!(doc["settings"][0]["default"], 2);
        assert_eq!(doc["settings"][1]["default"], true);
    }

    #[test]
    fn bundled_preview_preserves_the_handheld_guest_and_rejects_other_guests() {
        for guest in ["gb", "nds", "gba", "n64", "switch", ""] {
            let manifest = format!(
                "[game]\nguest='{guest}'\n[[mods.bundled]]\nname='palette'\nsource='mods/palette.c'\n"
            );
            let out = preview(manifest.as_bytes());
            if matches!(guest, "gb" | "gba" | "nds" | "n64") {
                assert_eq!(
                    out.code,
                    Some(0),
                    "{guest}: {}",
                    String::from_utf8_lossy(&out.stderr)
                );
                let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
                assert_eq!(doc["guest"], guest);
                assert_eq!(doc["bundled"][0]["key"], "mod.palette");
                assert_eq!(doc["settings"][0]["default"], false);
            } else {
                assert_eq!(out.code, Some(1), "{guest}");
                assert!(out.stdout.is_empty());
            }
        }
    }

    #[test]
    fn bundled_preview_preserves_mod_relationships_on_inventory_rows() {
        let out = preview(
            br#"
            [game]
            guest = "nds"
            [[mods.bundled]]
            name = "addon"
            requires = ["middle", "base"]
            exclusive = ["independent"]
            [[mods.bundled]]
            name = "middle"
            hidden = true
            requires = ["base"]
            [[mods.bundled]]
            name = "base"
            requires = []
            exclusive = []
            [[mods.bundled]]
            name = "independent"
            exclusive = ["middle", "base"]
        "#,
        );
        assert_eq!(out.code, Some(0));
        let doc: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
        let mods = &doc["bundled"];
        assert_eq!(mods[0]["requires"], serde_json::json!(["middle", "base"]));
        assert_eq!(mods[1]["requires"], serde_json::json!(["base"]));
        assert_eq!(mods[2]["requires"], serde_json::json!([]));
        assert_eq!(mods[3]["requires"], serde_json::json!([]));
        assert_eq!(mods[0]["exclusive"], serde_json::json!(["independent"]));
        assert_eq!(mods[1]["exclusive"], serde_json::json!([]));
        assert_eq!(mods[2]["exclusive"], serde_json::json!([]));
        assert_eq!(mods[3]["exclusive"], serde_json::json!(["middle", "base"]));
        assert!(doc["settings"][0].get("requires").is_none());
        assert!(doc["settings"][0].get("exclusive").is_none());
    }

    #[test]
    fn malformed_relationships_fail_locally_without_partial_inventory() {
        for field in ["requires", "exclusive"] {
            for value in ["'base'", "['base', 1]"] {
                let manifest = format!(
                    "[game]\nguest = 'nds'\n[[mods.bundled]]\nname = 'addon'\n{field} = {value}"
                );
                let out = preview(manifest.as_bytes());
                assert_eq!(out.code, Some(1), "{field} = {value}");
                assert!(out.stdout.is_empty());
                let error = String::from_utf8_lossy(&out.stderr);
                assert!(error.contains("addon") && error.contains(field), "{error}");
            }
        }
    }

    #[test]
    fn invalid_setting_owner_fails_locally_instead_of_hiding_the_option() {
        let out = preview(
            br#"
            [game]
            guest = "nds"
            [[mods.bundled]]
            name = "marker"
            source = "mods/marker.c"
            [settings.extra]
            type = "bool"
            mod = "missing"
        "#,
        );
        assert_eq!(out.code, Some(1));
        assert!(String::from_utf8_lossy(&out.stderr).contains("missing"));
    }

    struct Later(Mutex<Option<Done>>);

    impl Exec for Later {
        fn run(&self, _: ExecJob, done: Done) {
            *self.0.lock().unwrap() = Some(done);
        }
    }

    #[test]
    fn a_call_stays_pending_until_the_worker_answers() {
        let later = Arc::new(Later(Mutex::default()));
        let cli = StagedCli::new(later.clone(), Arc::new(MemFiles::default()));
        let mut pending = cli.start(CliCall {
            args: vec![],
            cwd: None,
        });
        assert!(pending.poll().is_none());
        let done = later.0.lock().unwrap().take().unwrap();
        done(ExecDone {
            code: Some(2),
            stdout: vec![],
            stderr: b"bad".to_vec(),
            error: None,
            written: vec![],
        });
        assert_eq!(pending.poll().unwrap().code, Some(2));
    }
}
