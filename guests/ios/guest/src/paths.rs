//! Which cache image a library path of an app names.
//!
//! A Mac Catalyst app (platform 6) links paths the cache holds as they
//! are, `/System/iOSSupport/...` included. An iOS app (platform 2) links
//! the iOS paths, `/System/Library/Frameworks/X.framework/X`. The Mac
//! runs those as dyld runs a Catalyst app's macOS paths: the
//! `/System/iOSSupport` copy of a framework wins where there is one, and
//! the macOS framework (`.../X.framework/Versions/A/X`, versioned) stands
//! in where there is not. Paths outside the framework folders, such as
//! `/usr/lib/...`, are the same on both.

use std::collections::BTreeMap;

use relift_ios_formats::macho::PLATFORM_IOS;
use relift_macos_formats::dsc::Cache;

/// The prefix of the iOS-on-Mac frameworks in the cache.
pub const IOS_SUPPORT: &str = "/System/iOSSupport";

/// How a path was mapped to the cache image.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Mapped {
    /// The cache holds the path as it is.
    Exact,
    /// An iOS path mapped to its `/System/iOSSupport` framework.
    IosSupport,
    /// An iOS path mapped to the versioned macOS framework.
    MacFramework,
}

/// The cache's images by install path.
#[derive(Debug)]
pub struct CachePaths {
    by_path: BTreeMap<String, usize>,
}

/// `(folder, name)` of a path `/System/Library/<folder>/<name>.framework/<name>`.
fn unversioned(path: &str) -> Option<(&str, &str)> {
    let rest = path.strip_prefix("/System/Library/")?;
    let (folder, rest) = rest.split_once('/')?;
    if folder != "Frameworks" && folder != "PrivateFrameworks" {
        return None;
    }
    let (dir, leaf) = rest.split_once('/')?;
    let name = dir.strip_suffix(".framework")?;
    (leaf == name).then_some((folder, name))
}

impl CachePaths {
    /// Indexes `cache`.
    #[must_use]
    pub fn new(cache: &Cache) -> CachePaths {
        CachePaths {
            by_path: cache
                .images
                .iter()
                .enumerate()
                .map(|(i, img)| (img.path.clone(), i))
                .collect(),
        }
    }

    /// The image at exactly `path`.
    #[must_use]
    pub fn exact(&self, path: &str) -> Option<usize> {
        self.by_path.get(path).copied()
    }

    fn versioned(&self, root: &str, folder: &str, name: &str) -> Option<usize> {
        let base = format!("{root}/System/Library/{folder}/{name}.framework/Versions/");
        let leaf = format!("/{name}");
        if let Some(i) = self.exact(&format!("{base}A{leaf}")) {
            return Some(i);
        }
        self.by_path
            .range(base.clone()..)
            .take_while(|(p, _)| p.starts_with(&base))
            .find(|(p, _)| p.ends_with(&leaf) && p[base.len()..].matches('/').count() == 1)
            .map(|(_, i)| *i)
    }

    /// The image an app of `platform` gets for the library `path` it
    /// links, and how the path was mapped. Every platform looks the path
    /// up exactly first; iOS apps then map framework paths.
    #[must_use]
    pub fn resolve(&self, platform: u32, path: &str) -> Option<(usize, Mapped)> {
        if let Some(i) = self.exact(path) {
            return Some((i, Mapped::Exact));
        }
        if platform != PLATFORM_IOS {
            return None;
        }
        let (folder, name) = unversioned(path)?;
        if let Some(i) = self.versioned(IOS_SUPPORT, folder, name) {
            return Some((i, Mapped::IosSupport));
        }
        self.versioned("", folder, name)
            .map(|i| (i, Mapped::MacFramework))
    }
}
