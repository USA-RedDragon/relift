//! An extracted memory drive or drive tree: a host folder holding the
//! card's `system/apps/<name>/` folders. Symbian paths are case-insensitive,
//! so every lookup ignores ASCII case. An application is the folder's
//! `<name>.app` E32 image with its resources (`.rsc`), icon and caption
//! file (`.aif`) and bitmaps (`.mbm`).

use crate::e32::{E32Error, E32Image, ImageKind};
use std::fmt;
use std::path::{Path, PathBuf};

/// One application of a drive tree.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct App {
    /// The folder name under `system/apps`.
    pub name: String,
    /// The application UID (UID3 of the `.app`).
    pub uid: u32,
    /// The `.app` image on the host.
    pub image: PathBuf,
    /// The other files of the folder, sorted by name, kind by extension.
    pub files: Vec<AppFile>,
}

/// The kind of a file in an application folder, by its extension.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FileKind {
    /// `.rsc` and the language variants `.r01`... : compiled resources.
    Resource,
    /// `.aif`: the application information file (icons, captions).
    Aif,
    /// `.mbm`: a multi-bitmap file.
    Bitmaps,
    /// Anything else (data files of the game).
    Other,
}

/// A file of an application folder.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AppFile {
    pub name: String,
    pub kind: FileKind,
    pub path: PathBuf,
}

/// Why a drive tree could not be read.
#[derive(Debug)]
pub enum DriveError {
    /// The tree or a file in it could not be read.
    Io { path: PathBuf, reason: String },
    /// The tree has no `system/apps` folder.
    NoApps { root: PathBuf },
    /// An application folder has no `<name>.app`.
    NoImage { folder: PathBuf },
    /// An application image is malformed.
    Image { path: PathBuf, error: E32Error },
    /// An application image is not an application (UID2 `0x100039CE`).
    NotApp { path: PathBuf, kind: ImageKind },
}

impl fmt::Display for DriveError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            DriveError::Io { path, reason } => write!(f, "{}: {reason}", path.display()),
            DriveError::NoApps { root } => {
                write!(f, "{}: no system/apps folder", root.display())
            }
            DriveError::NoImage { folder } => {
                write!(f, "{}: no application image", folder.display())
            }
            DriveError::Image { path, error } => write!(f, "{}: {error}", path.display()),
            DriveError::NotApp { path, kind } => {
                write!(f, "{}: not an application ({kind:?})", path.display())
            }
        }
    }
}

impl std::error::Error for DriveError {}

fn io(path: &Path, e: std::io::Error) -> DriveError {
    DriveError::Io {
        path: path.to_path_buf(),
        reason: e.to_string(),
    }
}

/// The entries of a host folder, sorted by name.
fn entries(dir: &Path) -> Result<Vec<(String, PathBuf)>, DriveError> {
    let mut out = Vec::new();
    for e in std::fs::read_dir(dir).map_err(|e| io(dir, e))? {
        let e = e.map_err(|e| io(dir, e))?;
        out.push((e.file_name().to_string_lossy().into_owned(), e.path()));
    }
    out.sort();
    Ok(out)
}

/// The entry of `dir` whose name equals `name` ignoring ASCII case.
pub fn find(dir: &Path, name: &str) -> Result<Option<PathBuf>, DriveError> {
    Ok(entries(dir)?
        .into_iter()
        .find(|(n, _)| n.eq_ignore_ascii_case(name))
        .map(|(_, p)| p))
}

/// coverage: symbian/drive res.rsc res.aif res.mbm
fn kind_of(name: &str) -> FileKind {
    let ext = name
        .rsplit_once('.')
        .map(|(_, e)| e.to_ascii_lowercase())
        .unwrap_or_default();
    match ext.as_str() {
        "rsc" => FileKind::Resource,
        "aif" => FileKind::Aif,
        "mbm" => FileKind::Bitmaps,
        e if e.len() == 3 && e.starts_with('r') && e[1..].bytes().all(|b| b.is_ascii_digit()) => {
            FileKind::Resource
        }
        _ => FileKind::Other,
    }
}

/// A drive or drive tree on the host.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Drive {
    pub root: PathBuf,
    pub apps: Vec<App>,
}

impl Drive {
    /// Reads every application under `system/apps` of `root`.
    ///
    /// # Errors
    ///
    /// The tree has no `system/apps`, a folder has no `.app`, or an image
    /// is malformed or not an application.
    ///
    /// coverage: symbian/drive drive.apps
    pub fn open(root: &Path) -> Result<Drive, DriveError> {
        let apps_dir = find(root, "system")?
            .map(|s| find(&s, "apps"))
            .transpose()?
            .flatten()
            .filter(|p| p.is_dir())
            .ok_or_else(|| DriveError::NoApps {
                root: root.to_path_buf(),
            })?;
        let mut apps = Vec::new();
        for (name, folder) in entries(&apps_dir)? {
            if !folder.is_dir() {
                continue;
            }
            let image =
                find(&folder, &format!("{name}.app"))?.ok_or_else(|| DriveError::NoImage {
                    folder: folder.clone(),
                })?;
            let bytes = std::fs::read(&image).map_err(|e| io(&image, e))?;
            let img = E32Image::parse(&bytes).map_err(|error| DriveError::Image {
                path: image.clone(),
                error,
            })?;
            let uid = match img.kind() {
                ImageKind::App { uid } => uid,
                kind => return Err(DriveError::NotApp { path: image, kind }),
            };
            let files = entries(&folder)?
                .into_iter()
                .filter(|(_, p)| p != &image && p.is_file())
                .map(|(n, path)| AppFile {
                    kind: kind_of(&n),
                    name: n,
                    path,
                })
                .collect();
            apps.push(App {
                name,
                uid,
                image,
                files,
            });
        }
        Ok(Drive {
            root: root.to_path_buf(),
            apps,
        })
    }

    /// The application with this UID.
    pub fn app(&self, uid: u32) -> Option<&App> {
        self.apps.iter().find(|a| a.uid == uid)
    }

    /// The host path of a Symbian path such as `!:\system\apps\x\x.rsc` or
    /// `\System\Apps\X\X.app`, ignoring the drive and ASCII case; `None`
    /// when some component does not exist.
    ///
    /// # Errors
    ///
    /// A folder on the way could not be read.
    ///
    /// coverage: symbian/drive drive.paths
    pub fn resolve(&self, symbian: &str) -> Result<Option<PathBuf>, DriveError> {
        let rest = match symbian.as_bytes() {
            [_, b':', ..] => &symbian[2..],
            _ => symbian,
        };
        let mut at = self.root.clone();
        for part in rest.split(['\\', '/']).filter(|s| !s.is_empty()) {
            if part == "." || part == ".." {
                return Ok(None);
            }
            if !at.is_dir() {
                return Ok(None);
            }
            match find(&at, part)? {
                Some(p) => at = p,
                None => return Ok(None),
            }
        }
        Ok(Some(at))
    }
}
