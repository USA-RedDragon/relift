//! What discovery found.

use std::collections::{BTreeMap, BTreeSet};

/// Why a transfer or fetch has no known code.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnresolvedKind {
    /// A computed jump with no known target.
    Jump,
    /// A computed call with no known target.
    Call,
    /// A return whose address is not known.
    Return,
    /// Code in work RAM, whose bytes discovery does not know.
    Ram,
    /// A transfer to a device, unmapped memory or an odd address.
    Unmapped,
    /// Bytes that do not lift.
    Lift,
}

/// Counts of the work done.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Stats {
    /// Blocks evaluated.
    pub steps: u64,
    /// States kept.
    pub keys: usize,
    /// The budget ran out.
    pub truncated: bool,
    /// Conditional branches whose compare bounded a register.
    pub bounded: u64,
}

/// Discovery's result.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Every instruction found, by the address the CPU fetches it from,
    /// with its length.
    pub instructions: BTreeMap<u32, u8>,
    /// The entry points: roots and call targets.
    pub entries: BTreeSet<u32>,
    /// The computed jumps and calls with more than one known target.
    pub tables: BTreeMap<u32, BTreeSet<u32>>,
    /// Transfers with no known code, by the transferring instruction (or
    /// the target, for a fetch that failed).
    pub unresolved: BTreeMap<u32, BTreeSet<UnresolvedKind>>,
    /// Counts.
    pub stats: Stats,
}

impl Report {
    /// The unresolved sites of one of `kinds`.
    #[must_use]
    pub fn count(&self, kinds: &[UnresolvedKind]) -> usize {
        self.unresolved
            .values()
            .filter(|k| k.iter().any(|x| kinds.contains(x)))
            .count()
    }

    /// The report as text, one line per unresolved site, for the build's
    /// `unresolved.txt`.
    #[must_use]
    pub fn unresolved_text(&self) -> String {
        let mut s = String::new();
        for (at, kinds) in &self.unresolved {
            let k: Vec<String> = kinds.iter().map(|k| format!("{k:?}")).collect();
            s.push_str(&format!("{at:#010x}\t{}\n", k.join(",")));
        }
        s
    }
}
