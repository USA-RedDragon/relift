//! An iOS app: an IPA (zip) or an extracted `.app` directory.

use crate::macho::{BinaryInfo, check_binary};
use crate::{Dictionary, Error, Value, read_plist};
use std::fs::File;
use std::io::Read;
use std::path::{Component, Path, PathBuf};

/// The `Info.plist` keys relift reads.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Info {
    pub identifier: String,
    pub executable: String,
    pub short_version: Option<String>,
    pub version: Option<String>,
    pub minimum_os: Option<String>,
    /// 1 iPhone, 2 iPad.
    pub device_family: Vec<i64>,
    pub required_capabilities: Vec<String>,
    pub launch_storyboard: Option<String>,
    pub orientations: Vec<String>,
}

/// What an embedded binary is.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EmbeddedKind {
    Framework,
    Dylib,
    /// An app extension: listed, not imported.
    Appex,
}

/// A binary or extension inside the app.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Embedded {
    pub path: String,
    pub kind: EmbeddedKind,
    /// Checks of the binary; absent for an extension.
    pub binary: Option<BinaryInfo>,
}

/// A resource file.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Resource {
    pub path: String,
    pub size: u64,
}

struct Reader(std::sync::Mutex<Files>);

impl std::fmt::Debug for Reader {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("Reader")
    }
}

/// An opened app.
#[derive(Debug)]
pub struct App {
    /// The `<X>.app` directory name.
    pub name: String,
    pub info: Info,
    /// Checks of the main executable.
    pub main: BinaryInfo,
    pub embedded: Vec<Embedded>,
    /// Every file outside `_CodeSignature`, sorted by path.
    pub resources: Vec<Resource>,
    reader: Reader,
}

enum Source {
    Dir(PathBuf),
    Zip(zip::ZipArchive<File>, String),
}

struct Files {
    source: Source,
    list: Vec<Resource>,
}

impl Files {
    fn read(&mut self, rel: &str) -> Result<Vec<u8>, Error> {
        match &mut self.source {
            Source::Dir(root) => {
                std::fs::read(root.join(rel)).map_err(|e| Error::Io(e.to_string()))
            }
            Source::Zip(z, prefix) => {
                let mut f = z
                    .by_name(&format!("{prefix}{rel}"))
                    .map_err(|e| Error::Zip(e.to_string()))?;
                let mut out = Vec::new();
                f.read_to_end(&mut out)
                    .map_err(|e| Error::Zip(e.to_string()))?;
                Ok(out)
            }
        }
    }

    fn has(&self, rel: &str) -> bool {
        self.list.iter().any(|r| r.path == rel)
    }
}

fn safe(name: &str) -> bool {
    !name.starts_with('/')
        && !name.contains('\\')
        && !name.split('/').any(|c| c == "..")
        && !Path::new(name)
            .components()
            .any(|c| matches!(c, Component::Prefix(_) | Component::RootDir))
}

fn walk(dir: &Path, base: &Path, out: &mut Vec<Resource>) -> Result<(), Error> {
    let io = |e: std::io::Error| Error::Io(e.to_string());
    for entry in std::fs::read_dir(dir).map_err(io)? {
        let entry = entry.map_err(io)?;
        let ty = entry.file_type().map_err(io)?;
        if ty.is_dir() {
            walk(&entry.path(), base, out)?;
        } else if ty.is_file() {
            let rel = entry
                .path()
                .strip_prefix(base)
                .map_err(|e| Error::Io(e.to_string()))?
                .components()
                .map(|c| c.as_os_str().to_string_lossy().into_owned())
                .collect::<Vec<_>>()
                .join("/");
            out.push(Resource {
                path: rel,
                size: entry.metadata().map_err(io)?.len(),
            });
        }
    }
    Ok(())
}

fn open_files(path: &Path) -> Result<(String, Files), Error> {
    let io = |e: std::io::Error| Error::Io(e.to_string());
    if path.is_dir() {
        let is_app = path.extension().is_some_and(|e| e == "app");
        let app = if is_app {
            path.to_path_buf()
        } else {
            let mut apps = Vec::new();
            for e in std::fs::read_dir(path.join("Payload")).map_err(|_| Error::NoApp)? {
                let p = e.map_err(io)?.path();
                if p.is_dir() && p.extension().is_some_and(|x| x == "app") {
                    apps.push(p);
                }
            }
            apps.sort();
            match apps.len() {
                0 => return Err(Error::NoApp),
                1 => apps.remove(0),
                _ => {
                    return Err(Error::MultipleApps(
                        apps.iter()
                            .map(|a| {
                                a.file_name()
                                    .unwrap_or_default()
                                    .to_string_lossy()
                                    .into_owned()
                            })
                            .collect(),
                    ));
                }
            }
        };
        let name = app
            .file_name()
            .unwrap_or_default()
            .to_string_lossy()
            .into_owned();
        let mut list = Vec::new();
        walk(&app, &app, &mut list)?;
        return Ok((
            name,
            Files {
                source: Source::Dir(app),
                list,
            },
        ));
    }
    let mut z = zip::ZipArchive::new(File::open(path).map_err(io)?)
        .map_err(|e| Error::Zip(e.to_string()))?;
    let mut apps: Vec<String> = Vec::new();
    for i in 0..z.len() {
        let name = z
            .by_index_raw(i)
            .map_err(|e| Error::Zip(e.to_string()))?
            .name()
            .map_err(|e| Error::Zip(e.to_string()))?
            .into_owned();
        if !safe(&name) {
            return Err(Error::ZipSlip(name));
        }
        let mut parts = name.split('/');
        if parts.next() == Some("Payload")
            && let Some(app) = parts.next()
            && app.ends_with(".app")
            && app.len() > 4
            && !apps.iter().any(|a| a == app)
        {
            apps.push(app.to_string());
        }
    }
    apps.sort();
    let name = match apps.len() {
        0 => return Err(Error::NoApp),
        1 => apps.remove(0),
        _ => return Err(Error::MultipleApps(apps)),
    };
    let prefix = format!("Payload/{name}/");
    let mut list = Vec::new();
    for i in 0..z.len() {
        let f = z.by_index_raw(i).map_err(|e| Error::Zip(e.to_string()))?;
        if f.is_dir() {
            continue;
        }
        let fname = f.name().map_err(|e| Error::Zip(e.to_string()))?;
        if let Some(rel) = fname.strip_prefix(&prefix) {
            list.push(Resource {
                path: rel.to_string(),
                size: f.size(),
            });
        }
    }
    Ok((
        name,
        Files {
            source: Source::Zip(z, prefix),
            list,
        },
    ))
}

fn string(d: &Dictionary, key: &str) -> Option<String> {
    d.get(key)?.as_string().map(str::to_string)
}

fn strings(d: &Dictionary, key: &str) -> Vec<String> {
    match d.get(key) {
        Some(Value::Array(a)) => a
            .iter()
            .filter_map(|v| v.as_string().map(str::to_string))
            .collect(),
        Some(Value::Dictionary(m)) => m.keys().cloned().collect(),
        _ => Vec::new(),
    }
}

/// Reads the keys relift uses from an `Info.plist`.
///
/// # Errors
///
/// The bytes are not a property list, or the identifier or executable
/// is missing.
pub fn parse_info(bytes: &[u8]) -> Result<Info, Error> {
    let v = read_plist(bytes)?;
    let d = v
        .as_dictionary()
        .ok_or_else(|| Error::Info("not a dictionary".into()))?;
    let need = |k: &str| string(d, k).ok_or_else(|| Error::Info(format!("{k} is missing")));
    Ok(Info {
        identifier: need("CFBundleIdentifier")?,
        executable: need("CFBundleExecutable")?,
        short_version: string(d, "CFBundleShortVersionString"),
        version: string(d, "CFBundleVersion"),
        minimum_os: string(d, "MinimumOSVersion"),
        device_family: match d.get("UIDeviceFamily") {
            Some(Value::Array(a)) => a.iter().filter_map(Value::as_signed_integer).collect(),
            _ => Vec::new(),
        },
        required_capabilities: strings(d, "UIRequiredDeviceCapabilities"),
        launch_storyboard: string(d, "UILaunchStoryboardName"),
        orientations: strings(d, "UISupportedInterfaceOrientations"),
    })
}

impl App {
    /// Opens an IPA or an extracted app directory and checks every
    /// binary in it.
    ///
    /// # Errors
    ///
    /// The container is malformed, holds no or several apps, or a
    /// binary fails its checks.
    pub fn open(path: &Path) -> Result<App, Error> {
        let (name, mut files) = open_files(path)?;
        if !files.has("Info.plist") {
            return Err(Error::Info("Info.plist is missing".into()));
        }
        let info = parse_info(&files.read("Info.plist")?)?;
        if !files.has(&info.executable) {
            return Err(Error::Info(format!("{} is missing", info.executable)));
        }
        let main = check_binary(&info.executable, &files.read(&info.executable)?)?;
        let mut embedded = Vec::new();
        let mut frameworks: Vec<String> = Vec::new();
        let mut appexes: Vec<String> = Vec::new();
        let mut dylibs: Vec<String> = Vec::new();
        for r in &files.list {
            let parts: Vec<&str> = r.path.split('/').collect();
            match parts.as_slice() {
                ["Frameworks", fw, "Info.plist"] if fw.ends_with(".framework") => {
                    frameworks.push((*fw).to_string());
                }
                ["Frameworks", d] if d.ends_with(".dylib") => dylibs.push(r.path.clone()),
                ["PlugIns", x, ..] if x.ends_with(".appex") => {
                    let p = format!("PlugIns/{x}");
                    if !appexes.contains(&p) {
                        appexes.push(p);
                    }
                }
                _ => {}
            }
        }
        frameworks.sort();
        for fw in frameworks {
            let plist = format!("Frameworks/{fw}/Info.plist");
            let exec = match read_plist(&files.read(&plist)?)? {
                Value::Dictionary(d) => string(&d, "CFBundleExecutable").ok_or_else(|| {
                    Error::Info(format!("{plist}: CFBundleExecutable is missing"))
                })?,
                _ => return Err(Error::Info(format!("{plist}: not a dictionary"))),
            };
            let bin = format!("Frameworks/{fw}/{exec}");
            if !files.has(&bin) {
                return Err(Error::Info(format!("{bin} is missing")));
            }
            let binary = check_binary(&bin, &files.read(&bin)?)?;
            embedded.push(Embedded {
                path: bin,
                kind: EmbeddedKind::Framework,
                binary: Some(binary),
            });
        }
        dylibs.sort();
        for d in dylibs {
            let binary = check_binary(&d, &files.read(&d)?)?;
            embedded.push(Embedded {
                path: d,
                kind: EmbeddedKind::Dylib,
                binary: Some(binary),
            });
        }
        appexes.sort();
        for p in appexes {
            embedded.push(Embedded {
                path: p,
                kind: EmbeddedKind::Appex,
                binary: None,
            });
        }
        let mut resources: Vec<Resource> = files
            .list
            .iter()
            .filter(|r| {
                !r.path.starts_with("_CodeSignature/") && !r.path.contains("/_CodeSignature/")
            })
            .cloned()
            .collect();
        resources.sort_by(|a, b| a.path.cmp(&b.path));
        Ok(App {
            name,
            info,
            main,
            embedded,
            resources,
            reader: Reader(std::sync::Mutex::new(files)),
        })
    }

    /// The bytes of the file at `rel` inside the app.
    ///
    /// # Errors
    ///
    /// The file is missing or cannot be read.
    pub fn read(&self, rel: &str) -> Result<Vec<u8>, Error> {
        let mut files = self
            .reader
            .0
            .lock()
            .map_err(|_| Error::Io("the app reader is poisoned".into()))?;
        if !files.has(rel) {
            return Err(Error::Io(format!("{rel} is not in the app")));
        }
        files.read(rel)
    }

    /// Whether the app holds a file at `rel`.
    #[must_use]
    pub fn has(&self, rel: &str) -> bool {
        self.resources.iter().any(|r| r.path == rel)
    }
}
