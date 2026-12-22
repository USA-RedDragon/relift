//! Library projects have no entry point. Inspect manifests and artifacts, never load them here.
use std::{
    collections::BTreeMap,
    fs,
    io::{self, Read},
    path::{Path, PathBuf},
};

#[derive(Debug)]
pub(crate) struct Addon {
    pub name: String,
    pub status: String,
    pub files: Vec<PathBuf>,
    pub mode: Option<&'static str>,
    pub project: Option<Project>,
    pub mods: Option<String>,
}

fn native(path: &Path) -> bool {
    let mut h = [0u8; 64];
    let Ok(mut file) = fs::File::open(path) else {
        return false;
    };
    if file.read_exact(&mut h).is_err() {
        return false;
    }
    if cfg!(target_os = "linux") || cfg!(target_os = "android") {
        return &h[..6] == b"\x7fELF\x02\x01"
            && h[16] == 3
            && u16::from_le_bytes([h[18], h[19]])
                == if cfg!(target_arch = "aarch64") {
                    183
                } else {
                    62
                };
    }
    if cfg!(windows) && h.starts_with(b"MZ") {
        use std::io::{Seek, SeekFrom};
        let offset = u32::from_le_bytes(h[60..].try_into().unwrap());
        return file.seek(SeekFrom::Start(offset.into())).is_ok()
            && file.read_exact(&mut h).is_ok()
            && h.starts_with(b"PE\0\0\x64\x86")
            && h[23] & 32 != 0;
    }
    cfg!(target_os = "macos") && h.starts_with(&[207, 250, 237, 254]) && h[12] == 6
}

pub(crate) fn scan(folder: &Path) -> io::Result<Vec<Addon>> {
    let mut rows = BTreeMap::new();

    let mut projects = vec![folder.to_owned()];
    for entry in fs::read_dir(folder)? {
        let entry = entry?;
        if entry.file_type()?.is_dir() && entry.path().join("relift.toml").is_file() {
            projects.push(entry.path());
        }
    }
    let mut root_project = false;
    for path in projects {
        let Ok(libs) = Project::all(&path) else {
            continue;
        };
        root_project |= path == folder;
        for lib in libs {
            let output = lib.output();
            let key = output.display().to_string();
            let mods = lib
                .active_mods()
                .filter_map(|m| m.file_name())
                .map(|m| m.to_string_lossy())
                .collect::<Vec<_>>()
                .join(", ");
            let mut row = Addon {
                name: lib.namespace.clone(),
                status: "Library project · Not built".into(),
                files: vec![],
                mode: None,
                project: Some(lib),
                mods: Some(if mods.is_empty() { "None".into() } else { mods }),
            };
            if output.is_dir() {
                for entry in fs::read_dir(&output)? {
                    let entry = entry?;
                    if entry.file_type()?.is_file() && crate::scan::is_library(&entry.path()) {
                        row.files.push(entry.path());
                    }
                }
            }
            rows.insert(key, row);
        }
    }
    if !root_project {
        let project = folder
            .ancestors()
            .nth(3)
            .and_then(|p| Project::all(p).ok())
            .and_then(|libs| libs.into_iter().find(|p| p.output() == folder));
        for entry in fs::read_dir(folder)? {
            let e = entry?;
            let path = e.path();
            if !crate::scan::is_library(&path) || !e.file_type()?.is_file() {
                continue;
            }
            let file = e.file_name().to_string_lossy().into_owned();
            let (name, mode) = match file.to_ascii_lowercase().as_str() {
                "amd_fidelityfx_loader_vk.dll"
                | "amd_fidelityfx_upscaler_vk.dll"
                | "libamd_fidelityfx_loader_vk.so"
                | "libamd_fidelityfx_upscaler_vk.so" => {
                    ("AMD FidelityFX · FSR 4".into(), Some("fsr4"))
                }
                "libxess.dll" | "libxess.so" | "libxess.so.1" => {
                    ("Intel XeSS".into(), Some("xess"))
                }
                _ => (file, None),
            };
            let row = rows.entry(name.clone()).or_insert_with(|| Addon {
                name,
                mode,
                files: vec![],
                status: String::new(),
                project: project.clone(),
                mods: None,
            });
            row.files.push(path);
        }
    }
    for item in rows.values_mut().filter(|r| !r.files.is_empty()) {
        item.files.sort();
        item.status = if !item.files.iter().all(|p| native(p)) {
            "Not compatible with this device"
        } else if item.mode == Some("fsr4") && item.files.len() < 2 {
            "Missing a matching file"
        } else if item.mode.is_some() {
            "Upscaler · GPU support checked at launch"
        } else if item.project.is_some() {
            "Built library"
        } else {
            "Shared library"
        }
        .into();
    }
    Ok(rows.into_values().collect())
}
fn valid_name(ns: &str) -> bool {
    ns.len() <= 80
        && ns.as_bytes().first().is_some_and(u8::is_ascii_alphabetic)
        && ns.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_')
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Deserialize)]
pub struct Project {
    #[serde(skip)]
    pub path: PathBuf,
    pub namespace: String,
    pub guest: String,
    pub root: PathBuf,
    pub abi: PathBuf,
    #[serde(default)]
    peers: Vec<PathBuf>,
    #[serde(rename = "trust-roots")]
    trust_roots: Option<PathBuf>,
    #[serde(skip)]
    pub(crate) prefix: String,
    #[serde(rename = "mods")]
    pub locked_mod: Option<PathBuf>,
    #[serde(skip)]
    multiple: bool,
    #[serde(skip)]
    pub mods: Vec<PathBuf>,
    #[serde(skip)]
    pub(crate) mod_rows: Vec<crate::mods::Row>,
}
#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub(crate) struct Built {
    pub mods: Vec<PathBuf>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    mod_rows: Vec<crate::mods::Row>,
    hashes: Vec<String>,
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    originals: BTreeMap<String, PathBuf>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    extra_hashes: Vec<String>,
}
impl Project {
    pub fn open(path: &Path) -> io::Result<Self> {
        let mut libs = Self::all(path)?;
        if libs.len() != 1 {
            return Err(io::Error::other(
                "Choose a library in Upscalers and add-ons.",
            ));
        }
        Ok(libs.remove(0))
    }
    pub(crate) fn active_mods(&self) -> impl Iterator<Item = &PathBuf> {
        self.locked_mod.iter().chain(&self.mods)
    }
    fn all(path: &Path) -> io::Result<Vec<Self>> {
        #[derive(serde::Deserialize)]
        #[serde(untagged)]
        enum Libraries {
            One(Box<Project>),
            Many(Vec<Project>),
        }
        #[derive(serde::Deserialize)]
        struct Doc {
            library: Libraries,
            game: Option<toml::Value>,
        }
        let doc: Doc = toml::from_str(&fs::read_to_string(path.join("relift.toml"))?)
            .map_err(io::Error::other)?;
        let array = matches!(&doc.library, Libraries::Many(_));
        let mut libs = match doc.library {
            Libraries::One(one) => vec![*one],
            Libraries::Many(many) => many,
        };
        let multiple = libs.len() > 1;
        let mut names = std::collections::BTreeSet::new();
        for (index, lib) in libs.iter_mut().enumerate() {
            // Slot numbering follows manifest order, even for a one-element array.
            lib.prefix = if array {
                format!("library[{index}]")
            } else {
                "library".into()
            };
            lib.multiple = multiple;
            if doc.game.is_some()
                || !names.insert(lib.namespace.clone())
                || !valid_name(&lib.namespace)
                || !matches!(lib.guest.as_str(), "linux" | "windows")
            {
                return Err(io::Error::other("Not a supported library project."));
            }
            lib.path = path.canonicalize()?;
            lib.root = lib.path.join(&lib.root);
            lib.abi = lib.path.join(&lib.abi);
            for peer in &mut lib.peers {
                *peer = lib.path.join(peer.as_path());
            }
            lib.trust_roots = lib.trust_roots.as_ref().map(|p| lib.path.join(p));
            lib.locked_mod = lib.locked_mod.as_ref().map(|m| lib.path.join(m));
            if let Some(built) = lib.built()? {
                lib.mods = built.mods;
                lib.mod_rows = built.mod_rows;
                lib.mods.retain(|p| Some(p) != lib.locked_mod.as_ref());
            }
        }
        Ok(libs)
    }
    pub fn output(&self) -> PathBuf {
        self.path.join("build/library").join(&self.namespace)
    }
    fn receipt(&self) -> PathBuf {
        if self.multiple {
            self.path
                .join(format!(".relift-library-{}.json", self.namespace))
        } else {
            self.path.join(".relift-library.json")
        }
    }
    pub(crate) fn built(&self) -> io::Result<Option<Built>> {
        if !self.receipt().try_exists()? {
            return Ok(None);
        }
        Ok(Some(serde_json::from_slice(&fs::read(self.receipt())?)?))
    }
    pub fn request(&self) -> io::Result<crate::BuildRequest> {
        let mut args = vec!["build".into()];
        if self.multiple {
            args.extend(["--library".into(), self.namespace.clone()]);
        }
        for m in &self.mods {
            let path = m
                .to_str()
                .filter(|p| !p.contains(','))
                .ok_or_else(|| io::Error::other("Choose a mod path without commas."))?;
            args.extend(["--mods".into(), path.to_owned()]);
        }
        Ok(crate::BuildRequest {
            cache_namespace: None,
            source: None,
            originals: Default::default(),
            kind: crate::platform::BuildKind::Library,
            web_jobs: 0,
            library: Some(self.clone()),
            inputs: None,
            title: self.namespace.clone(),
            project: self.path.clone(),
            commands: vec![args],
            target_ms: vec![],
            host_dir: None,
            targets: format!("{} · {}", std::env::consts::OS, std::env::consts::ARCH),
            runtime: "Library".into(),
        })
    }
    pub(crate) fn capture(
        &self,
        cli: &Path,
        resolved: &BTreeMap<String, PathBuf>,
    ) -> io::Result<Built> {
        let mut originals = BTreeMap::new();
        let mut effective = |field: &str, declared: &Path| {
            let key = format!("{}.{field}", self.prefix);
            if let Some(path) = resolved.get(&key) {
                originals.insert(key, path.clone());
                path.clone()
            } else {
                declared.to_owned()
            }
        };
        let mut files = vec![
            effective("root", &self.root),
            cli.to_owned(),
            effective("abi", &self.abi),
            self.path.join("relift.toml"),
        ];
        if self
            .active_mods()
            .any(|path| !path.is_dir() && path.extension().is_none_or(|ext| ext != "c"))
        {
            files.push(self.path.join("mods.lock"));
        }
        files.extend(self.active_mods().cloned());
        // Preserve legacy positions, including mods and mods.lock.
        let legacy_len = files.len();
        for (index, peer) in self.peers.iter().enumerate() {
            files.push(effective(&format!("peers[{index}]"), peer));
        }
        if let Some(roots) = &self.trust_roots {
            files.push(effective("trust-roots", roots));
        }
        let mut hashes: Vec<String> = files
            .iter()
            .map(|file| {
                if file.is_dir() {
                    return crate::mods::digest(file, None);
                }
                use sha2::{Digest, Sha256};
                let mut hash = Sha256::new();
                let mut f = fs::File::open(file)
                    .map_err(|e| io::Error::other(format!("{}: {e}", file.display())))?;
                let mut chunk = [0u8; 65536];
                loop {
                    let n = f.read(&mut chunk)?;
                    if n == 0 {
                        break;
                    }
                    hash.update(&chunk[..n]);
                }
                Ok(hash.finalize().iter().map(|b| format!("{b:02x}")).collect())
            })
            .collect::<io::Result<_>>()?;
        Ok(Built {
            mods: self.mods.clone(),
            mod_rows: self.mod_rows.clone(),
            originals,
            extra_hashes: hashes.split_off(legacy_len),
            hashes,
        })
    }
    pub(crate) fn reason(&self, cli: &Path) -> io::Result<Option<&'static str>> {
        let Some(previous) = self.built()? else {
            return Ok(None);
        };
        // Recheck the exact files used by the build, not the recipe placeholders.
        let now = self.capture(cli, &previous.originals)?;
        if now == previous {
            return Ok(None);
        }
        Ok(Some(
            match previous
                .hashes
                .iter()
                .zip(&now.hashes)
                .position(|(a, b)| a != b)
            {
                Some(0) => "Library changed",
                Some(1) => "relift updated",
                Some(2) => "Interface changed",
                Some(3) => "Project changed",
                _ if previous.extra_hashes != now.extra_hashes => "Library changed",
                _ => "Mods changed",
            },
        ))
    }
    pub(crate) fn publish(&self, built: &Built) -> io::Result<()> {
        let path = self.receipt();
        if path.is_symlink() || !self.output().join("abi.json").is_file() {
            return Err(io::Error::other(
                "Missing library report or invalid receipt path.",
            ));
        }
        relift_cache::write_if_changed(&path, &serde_json::to_vec(built)?)?;
        Ok(())
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    use crate::fixture_file as file;
    #[test]
    #[ignore = "set RELIFT_LIBRARY_CLI and RELIFT_LIBRARY_PROJECT to a disposable library project"]
    fn real_library_lift() {
        use crate::QueueSink;
        let cli = PathBuf::from(std::env::var_os("RELIFT_LIBRARY_CLI").unwrap());
        let p = PathBuf::from(std::env::var_os("RELIFT_LIBRARY_PROJECT").unwrap());
        let project = Project::open(&p).unwrap();
        let mut backend = crate::Backend::new(vec![p.clone()], Some(cli.clone()));
        let id = backend.submit(&project.request().unwrap()).unwrap();
        let until = web_time::Instant::now() + std::time::Duration::from_secs(120);
        while backend.pending() > 0 {
            assert!(web_time::Instant::now() < until);
            std::thread::park_timeout(std::time::Duration::from_millis(50));
        }
        assert_eq!(*backend.job(id).unwrap().state(), crate::JobState::Done);
        assert!(project.output().join("abi.json").is_file());
        assert!(backend.library().entries.is_empty());
        assert_eq!(project.reason(&cli).unwrap(), None);
        let abi = fs::read(&project.abi).unwrap();
        file(&project.abi, [abi.as_slice(), b"\n"].concat()).unwrap();
        let result = project.reason(&cli);
        file(&project.abi, &abi).unwrap();
        assert_eq!(result.unwrap(), Some("Interface changed"));
    }
    #[test]
    fn library_build_pins_all_inputs_and_never_launches_a_library() {
        let folder = tempfile::tempdir().unwrap();
        let p = folder.path();
        let cli = p.join("relift");
        file(
            p.join("relift.toml"),
            b"[library]\nnamespace='adder'\nguest='windows'\nroot='adder.dll'\nabi='abi.toml'\n",
        )
        .unwrap();
        for name in [
            "relift",
            "adder.dll",
            "abi.toml",
            "redirect.toml",
            "mods.lock",
        ] {
            file(p.join(name), b"initial").unwrap();
        }
        let mut project = Project::open(p).unwrap();
        project.mods.push(p.join("redirect.toml"));
        let req = project.request().unwrap();
        assert_eq!(req.commands[0][..2], ["build", "--mods"]);
        assert!(req.host_dir.is_none());
        let receipt = project.capture(&cli, &BTreeMap::new()).unwrap();
        assert_eq!(receipt, project.capture(&cli, &BTreeMap::new()).unwrap());
        for name in [
            "relift",
            "adder.dll",
            "abi.toml",
            "redirect.toml",
            "mods.lock",
        ] {
            file(p.join(name), b"changed").unwrap();
            assert_ne!(
                receipt,
                project.capture(&cli, &BTreeMap::new()).unwrap(),
                "{name}"
            );
            file(p.join(name), b"initial").unwrap();
        }
    }
    #[test]
    fn library_receipt_pins_c_files_and_folder_contents_without_a_redirect_lock() {
        let dir = tempfile::tempdir().unwrap();
        let root = dir.path();
        file(
            root.join("relift.toml"),
            b"[library]\nnamespace='adder'\nguest='windows'\nroot='adder.dll'\nabi='abi.toml'\n",
        )
        .unwrap();
        fs::create_dir(root.join("filters")).unwrap();
        for name in [
            "relift",
            "adder.dll",
            "abi.toml",
            "filters/edge.c",
            "limit.c",
        ] {
            file(root.join(name), b"initial").unwrap();
        }
        let cli = root.join("relift");
        let mut project = Project::open(root).unwrap();
        project.mods = [root.join("limit.c"), root.join("filters")].to_vec();
        let before = project.capture(&cli, &BTreeMap::new()).unwrap();
        file(root.join("filters/edge.c"), b"changed").unwrap();
        assert_ne!(before, project.capture(&cli, &BTreeMap::new()).unwrap());
    }

    #[test]
    fn receipt_tracks_only_the_selected_namespace_and_effective_files_after_reopen() {
        let dir = tempfile::tempdir().unwrap();
        let p = dir.path();
        file(
            p.join("relift.toml"),
            br#"
            [[library]]
            namespace='zulu'
            guest='windows'
            root='missing.dll'
            abi='missing.toml'
            peers=['missing-peer.dll','local.dll']
            trust-roots='missing.pem'
            [[library]]
            namespace='alpha'
            guest='windows'
            root='alpha.dll'
            abi='alpha.toml'
        "#,
        )
        .unwrap();
        let cli = p.join("relift");
        file(&cli, b"cli").unwrap();
        file(p.join("local.dll"), b"local").unwrap();
        let project = Project::all(p).unwrap().remove(0);
        let mut picked = BTreeMap::new();
        for key in ["root", "abi", "peers[0]", "trust-roots"] {
            let path = p.join(key);
            file(&path, b"picked").unwrap();
            picked.insert(format!("library[0].{key}"), path);
        }
        picked.insert("library[1].root".into(), p.join("absent"));
        let receipt = project.capture(&cli, &picked).unwrap();
        assert!(!receipt.originals.contains_key("library[1].root"));
        fs::create_dir_all(project.output()).unwrap();
        file(project.output().join("abi.json"), b"{}").unwrap();
        project.publish(&receipt).unwrap();
        let reopened = Project::all(p).unwrap().remove(0);
        assert_eq!(reopened.reason(&cli).unwrap(), None);
        for (name, reason) in [
            ("root", "Library changed"),
            ("abi", "Interface changed"),
            ("peers[0]", "Library changed"),
            ("local.dll", "Library changed"),
            ("trust-roots", "Library changed"),
        ] {
            let path = p.join(name);
            let original = fs::read(&path).unwrap();
            file(&path, b"changed").unwrap();
            assert_eq!(reopened.reason(&cli).unwrap(), Some(reason), "{name}");
            file(&path, original).unwrap();
        }
    }
    #[test]
    fn legacy_receipts_still_compare_without_new_fields() {
        let dir = tempfile::tempdir().unwrap();
        let p = dir.path();
        file(
            p.join("relift.toml"),
            b"[library]\nnamespace='adder'\nguest='windows'\nroot='adder.dll'\nabi='abi.toml'\n",
        )
        .unwrap();
        let cli = p.join("relift");
        for name in ["relift", "adder.dll", "abi.toml"] {
            file(p.join(name), b"old").unwrap();
        }
        let project = Project::open(p).unwrap();
        let current = project.capture(&cli, &BTreeMap::new()).unwrap();
        let legacy = serde_json::json!({ "mods": [], "hashes": current.hashes });
        file(project.receipt(), serde_json::to_vec(&legacy).unwrap()).unwrap();
        assert_eq!(project.reason(&cli).unwrap(), None);
        file(p.join("abi.toml"), b"new").unwrap();
        assert_eq!(project.reason(&cli).unwrap(), Some("Interface changed"));
    }
    #[test]
    fn every_namespace_has_its_own_rebuild_and_locked_mod() {
        let dir = tempfile::tempdir().unwrap();
        let p = dir.path();
        let mut doc = String::new();
        for name in ["alpha", "beta"] {
            doc.push_str(&format!("[[library]]\nnamespace='{name}'\nguest='windows'\nroot='{name}.dll'\nabi='{name}.toml'\nmods='{name}-mod.toml'\n"));
        }
        file(p.join("relift.toml"), doc.as_bytes()).unwrap();
        let items = scan(p).unwrap();
        assert_eq!(items.len(), 2);
        assert_eq!(items[1].mods.as_deref(), Some("beta-mod.toml"));
        assert!(Project::open(p).is_err());
        let selected = items[1].project.as_ref().unwrap();
        assert_eq!(
            selected.request().unwrap().commands[0],
            ["build", "--library", "beta"]
        );
        assert_ne!(
            selected.receipt(),
            items[0].project.as_ref().unwrap().receipt()
        );
    }
    #[test]
    fn one_addon_per_provider_and_no_suggestions_for_an_empty_folder() {
        let d = tempfile::tempdir().unwrap();
        let p = d.path();
        assert!(scan(p).unwrap().is_empty());
        file(p.join("amd_fidelityfx_loader_vk.dll"), b"MZ").unwrap();
        assert_eq!(scan(p).unwrap().len(), 1);
        file(p.join("amd_fidelityfx_upscaler_vk.dll"), b"MZ").unwrap();
        file(p.join("libxess.dll"), b"MZ").unwrap();
        file(p.join("libadder.so"), b"test").unwrap();
        let items = scan(p).unwrap();
        assert_eq!(items.len(), 3);
        assert!(items.iter().any(|x| x.name.contains("FSR")));
        assert!(items.iter().any(|x| x.name.contains("XeSS")));
        assert!(items.iter().all(|x| !x.status.contains("Ready")));
    }
}
