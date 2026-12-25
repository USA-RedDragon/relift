//! The images an iOS or Mac Catalyst app can run: its executable, the
//! binaries embedded in its bundle and the cache images they reach.
//!
//! The bundle part follows the links the way dyld does (`@rpath`,
//! `@executable_path`, `@loader_path`). The cache part hands the
//! libraries the bundle's binaries link to
//! [`relift_macos::images::reached_with`], which finds the images the
//! cache's own links and code reach, through [`CachePaths`] so that an
//! iOS app's framework paths find their `/System/iOSSupport` images.
//!
//! dyld also loads the images the cache's links reach, upward links
//! included, and runs the initializers of those that have any (on
//! macOS 26.4 a hello world initializes `SkyLight`, `LDAP` and `Heimdal`
//! though nothing in its code points at them). Every linked image with
//! an `__init_offsets` or `__mod_init_func` section joins the closure,
//! with what its own code reaches.

use std::collections::{BTreeMap, BTreeSet, VecDeque};
use std::fmt::Write as _;
use std::io::Read as _;
use std::path::Path;

use relift_ios_formats::bundle::{App, EmbeddedKind};
use relift_macos::images::reached_with;
use relift_macos_formats::dsc::Cache;
use relift_objfile::macho::{self, CPU_TYPE_ARM64, Dylib, LinkKind};

use crate::paths::{CachePaths, IOS_SUPPORT, Mapped};

/// Where an image of the closure comes from.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Source {
    /// A file of the app bundle (or the program itself).
    Bundle,
    /// The macOS shared cache, outside `/System/iOSSupport`.
    Cache,
    /// The shared cache's `/System/iOSSupport` frameworks.
    IosSupport,
}

impl Source {
    fn label(self) -> &'static str {
        match self {
            Source::Bundle => "bundle",
            Source::Cache => "cache",
            Source::IosSupport => "iOSSupport",
        }
    }
}

/// How an image came to be in the closure.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum How {
    /// The program.
    Main,
    /// A binary of the bundle's `Frameworks` that nothing links; the app
    /// may still load it.
    Embedded,
    /// Linked by the bundle binary `from` under the name `name`.
    Link { from: String, name: String },
    /// Reached through the links, branches and pointers of the cache's
    /// own images.
    Analysis,
    /// Has initializers and is linked by images of the closure: dyld
    /// loads it and runs them at start-up.
    Initializer,
}

/// One image of the closure.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Entry {
    /// The install path (cache) or the path inside the bundle.
    pub path: String,
    pub source: Source,
    pub how: How,
    /// How an iOS path was mapped to this image, when it was.
    pub mapped: Option<Mapped>,
}

/// A library a binary links that no image provides.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Missing {
    pub name: String,
    pub from: String,
    /// The link is weak: the app can run without it.
    pub weak: bool,
}

/// The closure of an app.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Closure {
    /// The app's name (the `.app` folder or the file).
    pub app: String,
    /// The program's `LC_BUILD_VERSION` platform.
    pub platform: u32,
    pub entries: Vec<Entry>,
    pub missing: Vec<Missing>,
}

impl Closure {
    /// The entries of one source.
    pub fn of(&self, source: Source) -> impl Iterator<Item = &Entry> {
        self.entries.iter().filter(move |e| e.source == source)
    }

    /// The install paths of the cache images (both sources).
    #[must_use]
    pub fn cache_paths(&self) -> Vec<&str> {
        self.entries
            .iter()
            .filter(|e| e.source != Source::Bundle)
            .map(|e| e.path.as_str())
            .collect()
    }

    /// The report: a header, one line per image and one per missing
    /// library, in the order found.
    #[must_use]
    pub fn render(&self) -> String {
        let count = |s| self.of(s).count();
        let mut out = format!(
            "closure of {} (platform {})\nimages: {} (bundle {}, cache {}, iOSSupport {}), missing {}\n",
            self.app,
            self.platform,
            self.entries.len(),
            count(Source::Bundle),
            count(Source::Cache),
            count(Source::IosSupport),
            self.missing.len()
        );
        for e in &self.entries {
            let how = match &e.how {
                How::Main => "main".to_string(),
                How::Embedded => "embedded".to_string(),
                How::Link { from, name } if *name == e.path => format!("linked by {from}"),
                How::Link { from, name } => format!("linked by {from} as {name}"),
                How::Analysis => "analysis".to_string(),
                How::Initializer => "initializer".to_string(),
            };
            let mapped = match e.mapped {
                Some(Mapped::IosSupport) => " [iOS path to iOSSupport]",
                Some(Mapped::MacFramework) => " [iOS path to macOS framework]",
                _ => "",
            };
            let _ = writeln!(out, "{:<10} {}  {how}{mapped}", e.source.label(), e.path);
        }
        for m in &self.missing {
            let weak = if m.weak { " (weak)" } else { "" };
            let _ = writeln!(out, "missing    {}  linked by {}{weak}", m.name, m.from);
        }
        out
    }
}

struct Bin {
    rel: String,
    platform: u32,
    dylibs: Vec<Dylib>,
    rpaths: Vec<String>,
}

fn read_bin(rel: &str, bytes: &[u8]) -> Result<Bin, String> {
    let thin = macho::thin_files(bytes).map_err(|e| format!("{rel}: {e}"))?;
    let (_, slice) = thin
        .into_iter()
        .find(|(s, _)| s.cpu_type == CPU_TYPE_ARM64)
        .ok_or_else(|| format!("{rel}: no arm64 slice"))?;
    let m = macho::parse_macho(slice).map_err(|e| format!("{rel}: {e}"))?;
    Ok(Bin {
        rel: rel.to_string(),
        platform: m.build_version.or(m.version_min).map_or(0, |v| v.0),
        dylibs: m.dylibs,
        rpaths: m.rpaths,
    })
}

fn dir_of(rel: &str) -> &str {
    rel.rsplit_once('/').map_or("", |(d, _)| d)
}

fn join(dir: &str, rest: &str) -> String {
    let mut parts: Vec<&str> = Vec::new();
    for c in dir.split('/').chain(rest.split('/')) {
        match c {
            "" | "." => {}
            ".." => {
                parts.pop();
            }
            c => parts.push(c),
        }
    }
    parts.join("/")
}

/// A library name expanded to a path inside the bundle or an absolute one.
enum Target {
    Bundle(String),
    Absolute(String),
}

fn split_first(name: &str) -> (&str, &str) {
    name.split_once('/').unwrap_or((name, ""))
}

fn expand(name: &str, main_dir: &str, from: &Bin) -> Option<Target> {
    let (prefix, rest) = split_first(name);
    match prefix {
        "@executable_path" => Some(Target::Bundle(join(main_dir, rest))),
        "@loader_path" => Some(Target::Bundle(join(dir_of(&from.rel), rest))),
        _ if name.starts_with('/') => Some(Target::Absolute(name.to_string())),
        _ => None,
    }
}

/// The places `name` may name for `from`, in dyld's order: for `@rpath`
/// each run path of `from`, then of the binaries that loaded it.
fn candidates(name: &str, main_dir: &str, from: &Bin, chain: &[Vec<String>]) -> Vec<Target> {
    let (prefix, rest) = split_first(name);
    if prefix == "@rpath" {
        return chain
            .iter()
            .flatten()
            .filter_map(|rp| expand(&format!("{rp}/{rest}"), main_dir, from))
            .collect();
    }
    expand(name, main_dir, from).into_iter().collect()
}

type Has<'a> = &'a dyn Fn(&str) -> bool;
type Read<'a> = &'a dyn Fn(&str) -> Result<Vec<u8>, String>;

struct Bundle<'a> {
    has: Has<'a>,
    read: Read<'a>,
    embedded: Vec<String>,
}

/// The closure of the app or program at `input` (an IPA, an extracted
/// `.app` folder or a bare Mach-O file) over `cache`.
///
/// # Errors
///
/// The app cannot be read, a binary is malformed or the cache's images
/// cannot be read.
pub fn closure(input: &Path, cache: &Cache) -> Result<Closure, String> {
    let paths = CachePaths::new(cache);
    if input.is_dir() || is_zip(input)? {
        let app = App::open(input).map_err(|e| e.to_string())?;
        let exec = app.info.executable.clone();
        let main = read_bin(&exec, &app.read(&exec).map_err(|e| e.to_string())?)?;
        let bundle = Bundle {
            has: &|rel| app.has(rel),
            read: &|rel| app.read(rel).map_err(|e| e.to_string()),
            embedded: app
                .embedded
                .iter()
                .filter(|e| e.kind != EmbeddedKind::Appex)
                .map(|e| e.path.clone())
                .collect(),
        };
        walk(&app.name, main, &bundle, cache, &paths)
    } else {
        let bytes = std::fs::read(input).map_err(|e| format!("{}: {e}", input.display()))?;
        let name = input
            .file_name()
            .map_or_else(String::new, |n| n.to_string_lossy().into_owned());
        let main = read_bin(&name, &bytes)?;
        let bundle = Bundle {
            has: &|_| false,
            read: &|rel| Err(format!("{rel}: no bundle")),
            embedded: Vec::new(),
        };
        walk(&name, main, &bundle, cache, &paths)
    }
}

fn is_zip(path: &Path) -> Result<bool, String> {
    let mut magic = [0u8; 2];
    let mut f = std::fs::File::open(path).map_err(|e| format!("{}: {e}", path.display()))?;
    Ok(f.read_exact(&mut magic).is_ok() && &magic == b"PK")
}

fn names(v: &[String]) -> Vec<&str> {
    v.iter().map(String::as_str).collect()
}

fn has_initializers(cache: &Cache, addr: u64) -> Result<bool, String> {
    let m = cache.commands(addr)?;
    Ok(m.section_commands
        .iter()
        .any(|s| s.name == "__init_offsets" || s.name == "__mod_init_func"))
}

/// The cache images with initializers that `images` and each other link.
fn with_initializers(
    cache: &Cache,
    paths: &CachePaths,
    images: &[relift_macos_formats::dsc::Image],
) -> Result<BTreeSet<String>, String> {
    let mut seen: BTreeSet<usize> = images.iter().filter_map(|i| paths.exact(&i.path)).collect();
    let mut queue: VecDeque<usize> = seen.iter().copied().collect();
    let mut out = BTreeSet::new();
    while let Some(i) = queue.pop_front() {
        for d in cache.commands(cache.images[i].addr)?.dylibs {
            if matches!(d.kind, LinkKind::Lazy) {
                continue;
            }
            if let Some(k) = paths.exact(&d.name)
                && seen.insert(k)
            {
                if has_initializers(cache, cache.images[k].addr)? {
                    out.insert(cache.images[k].path.clone());
                }
                queue.push_back(k);
            }
        }
    }
    Ok(out)
}

struct Roots {
    order: Vec<String>,
    from: BTreeMap<String, (String, String)>,
    weak: BTreeMap<String, bool>,
}

fn walk(
    app: &str,
    main: Bin,
    bundle: &Bundle<'_>,
    cache: &Cache,
    paths: &CachePaths,
) -> Result<Closure, String> {
    let platform = main.platform;
    let main_dir = dir_of(&main.rel).to_string();
    let mut entries = vec![Entry {
        path: main.rel.clone(),
        source: Source::Bundle,
        how: How::Main,
        mapped: None,
    }];
    let mut seen: BTreeSet<String> = BTreeSet::from([main.rel.clone()]);
    let mut queue: VecDeque<(Bin, Vec<Vec<String>>)> = VecDeque::new();
    let chain = vec![main.rpaths.clone()];
    queue.push_back((main, chain));
    let mut roots = Roots {
        order: Vec::new(),
        from: BTreeMap::new(),
        weak: BTreeMap::new(),
    };
    let mut extra: VecDeque<&String> = bundle.embedded.iter().collect();
    loop {
        while let Some((bin, chain)) = queue.pop_front() {
            for d in &bin.dylibs {
                let found = candidates(&d.name, &main_dir, &bin, &chain)
                    .into_iter()
                    .find(|c| match c {
                        Target::Bundle(p) => (bundle.has)(p),
                        Target::Absolute(p) => paths.resolve(platform, p).is_some(),
                    });
                let name = match found {
                    Some(Target::Bundle(p)) => {
                        if seen.insert(p.clone()) {
                            entries.push(Entry {
                                path: p.clone(),
                                source: Source::Bundle,
                                how: How::Link {
                                    from: bin.rel.clone(),
                                    name: d.name.clone(),
                                },
                                mapped: None,
                            });
                            let b = read_bin(&p, &(bundle.read)(&p)?)?;
                            let mut ch = vec![b.rpaths.clone()];
                            ch.extend(chain.iter().cloned());
                            queue.push_back((b, ch));
                        }
                        continue;
                    }
                    Some(Target::Absolute(p)) => p,
                    None => d.name.clone(),
                };
                if !roots.from.contains_key(&name) {
                    roots.order.push(name.clone());
                    roots
                        .from
                        .insert(name.clone(), (bin.rel.clone(), d.name.clone()));
                    roots.weak.insert(name, d.kind == LinkKind::Weak);
                }
            }
        }
        let Some(rel) = extra.pop_front() else { break };
        if seen.insert(rel.clone()) {
            entries.push(Entry {
                path: rel.clone(),
                source: Source::Bundle,
                how: How::Embedded,
                mapped: None,
            });
            let b = read_bin(rel, &(bundle.read)(rel)?)?;
            let ch = vec![b.rpaths.clone()];
            queue.push_back((b, ch));
        }
    }
    let mut root_refs: Vec<String> = roots.order.clone();
    let resolve = |p: &str| paths.resolve(platform, p).map(|(i, _)| i);
    let mut reach = reached_with(cache, &names(&root_refs), resolve)?;
    let mut initializers: BTreeSet<String> = BTreeSet::new();
    loop {
        let found = with_initializers(cache, paths, &reach.images)?;
        let new: Vec<String> = found
            .into_iter()
            .filter(|p| !reach.images.iter().any(|i| i.path == *p))
            .collect();
        if new.is_empty() {
            break;
        }
        initializers.extend(new.iter().cloned());
        root_refs.extend(new);
        reach = reached_with(cache, &names(&root_refs), resolve)?;
    }
    let mut by_image: BTreeMap<&str, (&(String, String), Mapped)> = BTreeMap::new();
    for r in &roots.order {
        if let Some((i, m)) = paths.resolve(platform, r) {
            by_image
                .entry(cache.images[i].path.as_str())
                .or_insert((&roots.from[r], m));
        }
    }
    let prefix = format!("{IOS_SUPPORT}/");
    for img in &reach.images {
        let source = if img.path.starts_with(&prefix) {
            Source::IosSupport
        } else {
            Source::Cache
        };
        let (how, mapped) = match by_image.get(img.path.as_str()) {
            Some(((from, name), m)) => (
                How::Link {
                    from: from.clone(),
                    name: name.clone(),
                },
                (*m != Mapped::Exact).then_some(*m),
            ),
            None if initializers.contains(&img.path) => (How::Initializer, None),
            None => (How::Analysis, None),
        };
        entries.push(Entry {
            path: img.path.clone(),
            source,
            how,
            mapped,
        });
    }
    let missing = reach
        .unresolved
        .iter()
        .map(|n| {
            let (from, name) = roots.from[n].clone();
            Missing {
                name,
                from,
                weak: roots.weak.get(n).copied().unwrap_or(false),
            }
        })
        .collect();
    Ok(Closure {
        app: app.to_string(),
        platform,
        entries,
        missing,
    })
}
