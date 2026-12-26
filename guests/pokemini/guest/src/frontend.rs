//! The S1C88 frontend of the console and the code a build lifts.
//!
//! The frontend lifts under the console's address map
//! ([`relift_pokemini_analyze::io_map`]) with a sync point after each
//! instruction that may store to a device, as discovery lifted it. The
//! code is what discovery found ([`Report::blocks`] gives each block's
//! physical address and bank) at its block addresses, every exception
//! entry the vector slots and `INT` reach, and the slots themselves, which
//! discovery walks as roots.

use std::collections::BTreeMap;

use relift_cpu_s1c88::{ENTRIES, ENTRY, S1c88};
use relift_pokemini_analyze::{CodeSrc, Loc, Report, SLOTS, slot};

/// The frontend of every unit.
#[must_use]
pub fn frontend() -> S1c88 {
    let o = relift_pokemini_analyze::options();
    let mut f = S1c88::new(o.map);
    f.sync = o.sync;
    f
}

/// The instructions a build lifts, as discovery found them: location and
/// length.
pub type Code = BTreeMap<Loc, u8>;

/// The code of `report`: every instruction it found.
#[must_use]
pub fn code(report: &Report) -> Code {
    report.instructions.clone()
}

/// The block addresses of the exception entries, in entry order.
#[must_use]
pub fn entries() -> Vec<u64> {
    (0..u64::from(ENTRIES)).map(|n| ENTRY + n).collect()
}

/// The vector slots `report` walked from, by slot number: the block
/// address of each.
#[must_use]
pub fn slots(report: &Report) -> BTreeMap<usize, u32> {
    (0..SLOTS)
        .filter(|n| report.slots.contains_key(n))
        .map(|n| (n, slot(n)))
        .collect()
}

/// Whether `l` is cartridge code.
#[must_use]
pub fn in_cart(l: &Loc) -> bool {
    l.src == CodeSrc::Rom
}
