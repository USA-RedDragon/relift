//! PS Vita NID names. A Vita module imports and exports functions and
//! variables by 32-bit NID inside a library that has a NID of its own; this
//! crate names them from the vita-headers NID database (MIT, see
//! `NOTICE-vita-headers`): the user-mode and kernel libraries of firmware
//! 3.60, plus the kernel libraries of 3.63, whose NIDs differ from 3.60's
//! and so are kept beside them.
//!
//! The tables in `generated.rs` are sorted, so every lookup is a binary
//! search and nothing is parsed at run time. `guests/vita/nids/gen`
//! regenerates them from the pinned database files.

mod generated;

use generated::{LIBRARIES, NAMES};

/// One library of the database: its NID, name, whether it is a kernel
/// library, and its functions and variables sorted by NID.
#[derive(Debug)]
pub struct Library {
    pub(crate) nid: u32,
    pub(crate) name: &'static str,
    pub(crate) kernel: bool,
    pub(crate) functions: &'static [(u32, &'static str)],
    pub(crate) variables: &'static [(u32, &'static str)],
}

fn find(table: &'static [(u32, &'static str)], nid: u32) -> Option<&'static str> {
    let at = table.partition_point(|&(n, _)| n < nid);
    table.get(at).filter(|&&(n, _)| n == nid).map(|&(_, s)| s)
}

impl Library {
    /// The library NID.
    pub fn nid(&self) -> u32 {
        self.nid
    }

    /// The library name.
    pub fn name(&self) -> &'static str {
        self.name
    }

    /// Whether the library is exported to kernel modules.
    pub fn kernel(&self) -> bool {
        self.kernel
    }

    /// The name of the function with this NID.
    pub fn function(&self, nid: u32) -> Option<&'static str> {
        find(self.functions, nid)
    }

    /// The name of the variable with this NID.
    pub fn variable(&self, nid: u32) -> Option<&'static str> {
        find(self.variables, nid)
    }

    /// Every function as (NID, name), sorted by NID.
    pub fn functions(&self) -> &'static [(u32, &'static str)] {
        self.functions
    }

    /// Every variable as (NID, name), sorted by NID.
    pub fn variables(&self) -> &'static [(u32, &'static str)] {
        self.variables
    }
}

/// The library with this NID.
pub fn library(nid: u32) -> Option<&'static Library> {
    let at = LIBRARIES.partition_point(|l| l.nid < nid);
    LIBRARIES.get(at).filter(|l| l.nid == nid)
}

/// The name and kernel flag of the library with this NID.
pub fn library_name(nid: u32) -> Option<(&'static str, bool)> {
    library(nid).map(|l| (l.name, l.kernel))
}

/// The name of function `function` of library `library`.
pub fn function_name(library_nid: u32, function: u32) -> Option<&'static str> {
    library(library_nid)?.function(function)
}

/// The name of variable `variable` of library `library`.
pub fn variable_name(library_nid: u32, variable: u32) -> Option<&'static str> {
    library(library_nid)?.variable(variable)
}

/// The NID of a function or variable name. A name that has several NIDs
/// (kernel libraries differ between firmwares) gives the lowest NID of the
/// oldest firmware.
pub fn nid_of(name: &str) -> Option<u32> {
    NAMES
        .binary_search_by(|&(n, _)| n.cmp(name))
        .ok()
        .map(|i| NAMES[i].1)
}

/// Every library, sorted by NID.
pub fn libraries() -> &'static [Library] {
    LIBRARIES
}
