//! A library's annotation file: where its interface comes from and what the
//! C types cannot say.

use std::collections::BTreeMap;

use serde::Deserialize;

use crate::Error;

/// The whole file.
#[derive(Clone, Debug, Default, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Config {
    /// The library.
    pub library: Library,
    /// Type classes.
    #[serde(default)]
    pub types: Types,
    /// Functions left out, as names or `prefix*` patterns.
    #[serde(default)]
    pub skip: Vec<String>,
    /// Per-function annotations.
    #[serde(default, rename = "fn")]
    pub funcs: BTreeMap<String, FnCfg>,
}

/// Where the interface comes from.
#[derive(Clone, Debug, Default, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Library {
    /// A short name for generated identifiers (`z`).
    pub name: String,
    /// The soname the guest links and the host loads.
    pub soname: String,
    /// The headers to parse, as `<...>` names.
    pub headers: Vec<String>,
    /// Header paths (relative to an include directory) that belong to the
    /// library; its functions are the ones declared there.
    pub own: Vec<String>,
    /// Macros defined before the headers.
    #[serde(default)]
    pub defines: Vec<String>,
    /// The package the headers come from, for the generated file's head.
    #[serde(default)]
    pub package: String,
    /// sha256 of each header file the generated sources were made from,
    /// keyed by its path under the include directory. Generation refuses
    /// other headers unless this is empty.
    #[serde(default)]
    pub sha256: BTreeMap<String, String>,
    /// Where the pinned headers are fetched from: each file of `sha256` is
    /// this prefix followed by its path.
    #[serde(default)]
    pub url: String,
    /// An API registry the interface comes from instead of headers: the
    /// pinned file (such as `gl.xml`) under the include directory.
    #[serde(default)]
    pub registry: Option<Registry>,
    /// A hand-written C function (`void f(void)`) run once before the
    /// library's functions are bound, such as one that installs guest-memory
    /// allocators.
    #[serde(default)]
    pub init: String,
    /// A function that looks up the library's functions by name when the
    /// library does not export them (`glXGetProcAddressARB`).
    #[serde(default)]
    pub proc_address: String,
}

/// An API registry and what to take from it.
#[derive(Clone, Debug, Default, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Registry {
    /// The registry's file name in the include directory.
    pub file: String,
    /// The API (`gl`).
    pub api: String,
    /// The features whose commands are wrapped (`GL_VERSION_1_0` ...).
    pub features: Vec<String>,
}

/// Type classes that need judgment.
#[derive(Clone, Debug, Default, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Types {
    /// Records the host keeps pointers to between calls: a persistent host
    /// copy per guest address, synced in before and out after every call.
    #[serde(default)]
    pub shadow: Vec<String>,
    /// Records the host library makes and the guest reads and writes in
    /// place (`SDL_Surface`): a guest-layout mirror per host record, written
    /// whenever the host record crosses to the guest and read back, field by
    /// changed field, when the guest passes it in.
    #[serde(default)]
    pub mirror: Vec<String>,
    /// Complete records the guest only passes back to the library (it calls
    /// functions on them, never reads them): handles.
    #[serde(default)]
    pub opaque: Vec<String>,
    /// Unions whose live member a tag field selects; members not named by a
    /// case must have the same layout on both sides.
    #[serde(default)]
    pub tagged: BTreeMap<String, Tagged>,
}

/// A tagged union.
#[derive(Clone, Debug, Default, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Tagged {
    /// The tag member (`type`).
    pub field: String,
    /// Tag values (`"0x201"`) or inclusive ranges (`"0x8000-0xffff"`) and
    /// the member each selects.
    pub cases: BTreeMap<String, String>,
}

impl Tagged {
    /// The cases as inclusive ranges.
    pub fn ranges(&self) -> Result<Vec<(u64, u64, String)>, Error> {
        let num = |s: &str| {
            let s = s.trim();
            match s.strip_prefix("0x") {
                Some(h) => u64::from_str_radix(h, 16),
                None => s.parse(),
            }
            .map_err(|_| Error(format!("tag case `{s}` is not a number")))
        };
        self.cases
            .iter()
            .map(|(k, m)| {
                let (lo, hi) = match k.split_once('-') {
                    Some((a, b)) => (num(a)?, num(b)?),
                    None => (num(k)?, num(k)?),
                };
                Ok((lo, hi, m.clone()))
            })
            .collect()
    }
}

/// One function's annotations.
#[derive(Clone, Debug, Default, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct FnCfg {
    /// Parameters whose value the thunk replaces: `"sizeof:<record>"` gives
    /// the host size of a record (a guest passes its own `sizeof`).
    #[serde(default)]
    pub set: BTreeMap<String, String>,
    /// Pointer parameters the host only writes.
    #[serde(default)]
    pub out: Vec<String>,
    /// Element counts of pointer parameters: another parameter's name or a
    /// number (default 1).
    #[serde(default)]
    pub len: BTreeMap<String, String>,
    /// The function frees the shadow its parameter of this name points to.
    #[serde(default)]
    pub ends: Option<String>,
    /// The thunk is written by hand in the runtime as `tgh_<name>`.
    #[serde(default)]
    pub hand: bool,
    /// The result points to this many elements of static host data, copied
    /// once into guest memory.
    #[serde(default)]
    pub ret_count: Option<u64>,
}

impl Config {
    /// Parses an annotation file.
    pub fn parse(text: &str) -> Result<Config, Error> {
        toml::from_str(text).map_err(|e| Error(format!("annotations: {e}")))
    }

    /// True when `name` matches a skip entry.
    pub fn skipped(&self, name: &str) -> bool {
        self.skip.iter().any(|s| match s.strip_suffix('*') {
            Some(p) => name.starts_with(p),
            None => s == name,
        })
    }
}
