//! The stop report: what discovery could not follow, named by bank and
//! address. A stop is never run through an interpreter.

use std::fmt;

/// Why a stop.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum StopKind {
    /// A computed transfer with no target proven.
    Unresolved,
    /// The bytes do not lift (the lifter's message).
    Lift(String),
    /// An image cannot be taken (the reason).
    Image(String),
    /// A transfer into the paged window `$8000` to `$BFFF` from outside a
    /// sideways bank whose ROMSEL discovery did not know.
    Paged,
}

/// A place discovery stopped.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Stop {
    /// `None` for the MOS (or RAM), a slot for a sideways ROM.
    pub slot: Option<u8>,
    /// The address.
    pub addr: u16,
    /// Why.
    pub kind: StopKind,
}

impl fmt::Display for Stop {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self.slot {
            Some(s) => write!(f, "stop rom{s}:{:04x}: ", self.addr)?,
            None => write!(f, "stop mos:{:04x}: ", self.addr)?,
        }
        match &self.kind {
            StopKind::Unresolved => f.write_str("a computed transfer with no proven target"),
            StopKind::Lift(m) => write!(f, "does not lift: {m}"),
            StopKind::Image(m) => write!(f, "image: {m}"),
            StopKind::Paged => {
                f.write_str("a transfer into the paged window with ROMSEL not known")
            }
        }
    }
}

/// The stops as text, one per line.
pub fn stop_report(stops: &[Stop]) -> String {
    stops.iter().map(|s| format!("{s}\n")).collect()
}
