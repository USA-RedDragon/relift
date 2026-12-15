//! Compare the last successful build, never a draft, with the current inputs.
use crate::mods::{self, Row};
use serde::{Deserialize, Serialize};
use std::{
    fs, io,
    path::{Path, PathBuf},
};

const FILE: &str = ".relift-built.json";

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
struct Stamp {
    path: PathBuf,
    size: u64,
    modified: Option<std::time::SystemTime>,
    hash: Option<String>,
}

impl Stamp {
    fn new(path: &Path) -> io::Result<Self> {
        let meta = path.metadata()?;
        let hash = if meta.is_dir() {
            ["exefs", "base/exefs"]
                .into_iter()
                .map(|d| path.join(d))
                .find(|p| p.is_dir())
                .map(|d| mods::digest(&d, None))
                .transpose()?
        } else if meta.len() <= 32 << 20 {
            Some(mods::digest(&path.canonicalize()?, None)?)
        } else {
            None
        };
        Ok(Self {
            path: std::path::absolute(path)?,
            size: meta.len(),
            modified: meta.modified().ok(),
            hash,
        })
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Inputs {
    pub(crate) guest: String,
    game: Option<Stamp>,
    pub(crate) runtime: Option<String>,
    pub(crate) rows: Vec<Row>,
}

impl Inputs {
    pub(crate) fn new(
        project: &Path,
        guest: &str,
        source: Option<&Path>,
        runtime: Option<String>,
        rows: Vec<Row>,
    ) -> io::Result<Self> {
        let game = match source {
            Some(p) => Some(Stamp::new(p)?),
            None => load(project)?.and_then(|r| r.inputs.game),
        };
        Ok(Self {
            guest: guest.to_string(),
            game,
            runtime,
            rows,
        })
    }

    pub(crate) fn update(&self) -> Option<&Path> {
        let game = self.game.as_ref()?;
        let now = Stamp::new(&game.path).ok()?;
        (&now != game).then_some(game.path.as_path())
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub(crate) struct Receipt {
    pub inputs: Inputs,
    tool: Stamp,
    manifest: String,
    bundled: Vec<(String, String)>,
}

#[derive(Deserialize)]
struct Bundle {
    name: String,
    hash: String,
}
#[derive(Deserialize)]
struct Inventory {
    bundled: Vec<Bundle>,
}

pub(crate) fn inventory(cli: &Path, project: &Path) -> io::Result<Vec<(String, String)>> {
    let manifest = fs::read_to_string(project.join("relift.toml"))?;
    if !manifest.contains("bundled") {
        return Ok(Vec::new());
    }
    let output = relift_proc::command(cli)
        .current_dir(project)
        .args(["mods", "list", "--json"])
        .output()?;
    if !output.status.success() {
        return Err(io::Error::other(
            String::from_utf8_lossy(&output.stderr).trim().to_string(),
        ));
    }
    let inventory: Inventory = serde_json::from_slice(&output.stdout)?;
    Ok(inventory
        .bundled
        .into_iter()
        .map(|m| (m.name, m.hash))
        .collect())
}

pub(crate) fn project(path: &Path) -> Option<&Path> {
    let host = path.parent()?;
    host.ends_with("build/host")
        .then(|| host.parent()?.parent())
        .flatten()
}

pub(crate) fn load(project: &Path) -> io::Result<Option<Receipt>> {
    let path = project.join(FILE);
    if !path.try_exists()? {
        return Ok(None);
    }
    if !path.symlink_metadata()?.is_file() {
        return Err(io::Error::other("Invalid build receipt"));
    }
    Ok(Some(serde_json::from_slice(&fs::read(path)?)?))
}

impl Receipt {
    pub fn capture(cli: &Path, project: &Path, inputs: Inputs) -> io::Result<Self> {
        if inputs.update().is_some() {
            return Err(io::Error::other(
                "Game changed after review. Review the new source.",
            ));
        }
        Ok(Self {
            inputs,
            tool: Stamp::new(cli)?,
            manifest: mods::digest(&project.join("relift.toml"), None)?,
            bundled: inventory(cli, project)?,
        })
    }

    pub fn publish(&self, project: &Path) -> io::Result<()> {
        let dest = project.join(FILE);
        if dest.is_symlink() {
            return Err(io::Error::other("Invalid build receipt"));
        }
        relift_cache::write_if_changed(&dest, &serde_json::to_vec_pretty(self)?)?;
        Ok(())
    }

    pub fn reasons(
        &self,
        cli: &Path,
        project: &Path,
        runtime: Option<&str>,
    ) -> io::Result<Vec<String>> {
        let mut out = Vec::new();
        if self.inputs.update().is_some()
            || mods::digest(&project.join("relift.toml"), None)? != self.manifest
        {
            out.push("Game updated".into());
        }
        if Stamp::new(cli)? != self.tool {
            out.push("relift updated".into());
        }
        if runtime != self.inputs.runtime.as_deref() {
            out.push(format!(
                "Runtime updated to {}",
                runtime.unwrap_or("built-in")
            ));
        }
        if self.bundled != inventory(cli, project)? {
            out.push("Bundled mods changed".into());
        }
        let rows = mods::read(project)?;
        if mods::signature(&rows, true) != mods::signature(&self.inputs.rows, true) {
            out.push("Code patches changed".into());
        }
        for r in rows.iter().filter(|r| r.enabled && r.code) {
            if r.source.try_exists()? && mods::digest(&r.source, None)? != r.digest {
                out.push(format!("Updated: {}", r.name));
            }
        }
        Ok(out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::fixture_file;

    #[test]
    fn records_only_the_last_good_inputs_and_explains_each_change() {
        let dir = tempfile::tempdir().unwrap();
        let root = dir.path();
        let cli = root.join("compiler");
        fixture_file(&cli, b"v1").unwrap();
        let game = root.join("game.gb");
        fixture_file(&game, b"cart").unwrap();
        fixture_file(root.join("relift.toml"), b"[game]\nguest='gb'\n").unwrap();
        let input = Inputs::new(root, "gb", Some(&game), None, vec![]).unwrap();
        let built = Receipt::capture(&cli, root, input).unwrap();
        assert!(load(root).unwrap().is_none());
        built.publish(root).unwrap();
        let reasons = || {
            load(root)
                .unwrap()
                .unwrap()
                .reasons(&cli, root, None)
                .unwrap()
        };
        assert!(reasons().is_empty());
        fixture_file(&game, b"new cart").unwrap();
        assert_eq!(reasons(), ["Game updated"]);
        fixture_file(&cli, b"v2.0").unwrap();
        assert!(reasons().contains(&"relift updated".to_string()));
        assert!(built
            .reasons(&cli, root, Some("v2"))
            .unwrap()
            .contains(&"Runtime updated to v2".to_string()));
    }

    #[test]
    #[ignore = "requires RELIFT_BINARY with mods preview"]
    fn newer_mod_source_requires_review_and_never_changes_the_running_copy() {
        let cli = PathBuf::from(std::env::var_os("RELIFT_BINARY").unwrap());
        let dir = tempfile::tempdir().unwrap();
        let root = dir.path();
        fixture_file(root.join("relift.toml"), b"[game]\nguest='gb'\n").unwrap();
        let game = root.join("game.gb");
        fixture_file(&game, vec![0; 32768]).unwrap();
        let patch = root.join("fix.ips");
        fixture_file(&patch, b"PATCH\0\x02\0\0\x01AEOF").unwrap();
        let open = || crate::mods::Mods::open(&cli, root, "gb", Some(&game)).unwrap();
        let mut mods = open();
        mods.import(&patch, None).unwrap();
        let good = mods.build_paths()[0].clone();
        let inputs = Inputs::new(root, "gb", Some(&game), None, mods.rows.clone()).unwrap();
        let built = Receipt::capture(&cli, root, inputs).unwrap();
        built.publish(root).unwrap();
        assert!(built.reasons(&cli, root, None).unwrap().is_empty());
        fixture_file(&patch, b"PATCH\0\x02\0\0\x01BEOF").unwrap();
        assert_eq!(
            built.reasons(&cli, root, None).unwrap(),
            ["Updated: fix.ips"]
        );
        let mut refreshed = open();
        refreshed.refresh().unwrap();
        assert_ne!(refreshed.build_paths()[0], good);
        assert_eq!(std::fs::read(&good).unwrap(), b"PATCH\0\x02\0\0\x01AEOF");
        assert_eq!(load(root).unwrap().unwrap().inputs.rows, mods.rows);
    }
}
