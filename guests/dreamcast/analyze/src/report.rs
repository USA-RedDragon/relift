//! What the discovery found: the instructions, functions, resolved and
//! unresolved transfers, the code copied to RAM and the runs that copied it,
//! every device register touched by address and size, and the trace of the
//! GD-ROM reply to SPI command 0x71.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

pub use relift_discover::upload::Run;

pub use crate::reply::{Trace, Use};

/// A device register access, joined over its instructions.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Access {
    /// The device range.
    pub region: &'static str,
    /// The physical address (P4 addresses as they are).
    pub addr: u32,
    /// The size in bytes.
    pub size: u8,
    /// A write.
    pub write: bool,
    /// The register's name, where the report knows it.
    pub name: Option<&'static str>,
    /// The instructions.
    pub pcs: BTreeSet<u32>,
    /// The constant values written.
    pub values: BTreeSet<u32>,
}

/// One concrete run that wrote the copy window.
#[derive(Clone, Debug)]
pub struct CopyRun {
    /// The round that ran it.
    pub round: u32,
    /// The run.
    pub run: Run,
    /// The bytes its image holds.
    pub written: usize,
}

/// The discovery of one boot ROM.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Instruction address and length (4 for a delayed branch and its slot).
    pub instructions: BTreeMap<u32, u8>,
    /// Function entries and how each was found.
    pub functions: BTreeMap<u32, String>,
    /// The roots of the last walk: address and kind.
    pub roots: Vec<(u32, String)>,
    /// Plausible seeds for open transfers, not a complete target set.
    pub candidates: BTreeMap<u32, BTreeSet<u32>>,
    /// Indirect transfers and their targets.
    pub resolved: BTreeMap<u32, BTreeSet<u32>>,
    /// Transfers left open and why: the lifted program stops there with a
    /// report.
    pub unresolved: BTreeMap<u32, String>,
    /// Where paths end and why.
    pub stops: BTreeMap<u32, String>,
    /// The copied RAM range, physical start and end.
    pub copied: Option<(u32, u32)>,
    /// The copied bytes.
    pub copied_bytes: usize,
    /// The runs that wrote the copy window.
    pub copies: Vec<CopyRun>,
    /// Device registers by physical address, size and direction.
    pub devices: BTreeMap<(u32, u8, bool), Access>,
    /// On-chip (P4) registers.
    pub onchip: BTreeSet<Access>,
    /// The trace of the reply to SPI command 0x71.
    pub reply_71: Trace,
    /// Rounds of copied-RAM recovery.
    pub rounds: u32,
    /// Abstract block runs of the last walk.
    pub steps: u64,
    /// Whether the last walk ran out of steps.
    pub truncated: bool,
}

impl Report {
    /// The report as text.
    #[must_use]
    pub fn text(&self) -> String {
        let mut s = String::new();
        let _ = writeln!(
            s,
            "instructions {} functions {} rounds {} steps {}{}",
            self.instructions.len(),
            self.functions.len(),
            self.rounds,
            self.steps,
            if self.truncated { " truncated" } else { "" }
        );
        for (a, k) in &self.roots {
            let _ = writeln!(s, "root {a:08x} {k}");
        }
        match self.copied {
            Some((lo, hi)) => {
                let _ = writeln!(
                    s,
                    "copied-ram {lo:08x}-{hi:08x} bytes {}",
                    self.copied_bytes
                );
            }
            None => {
                let _ = writeln!(s, "copied-ram none");
            }
        }
        for c in &self.copies {
            let _ = writeln!(
                s,
                "copy-run round {} entry {:08x} result {} steps {} written {}",
                c.round, c.run.entry, c.run.result, c.run.steps, c.written
            );
        }
        for a in self.devices.values() {
            let pcs: Vec<String> = a.pcs.iter().map(|p| format!("{p:08x}")).collect();
            let vals: Vec<String> = a.values.iter().map(|v| format!("{v:#x}")).collect();
            let _ = writeln!(
                s,
                "device {} {:08x} {} {}{} pcs {} values [{}]",
                a.region,
                a.addr,
                a.size,
                if a.write { "write" } else { "read" },
                a.name.map(|n| format!(" {n}")).unwrap_or_default(),
                pcs.join(","),
                vals.join(",")
            );
        }
        for a in &self.onchip {
            let _ = writeln!(
                s,
                "onchip {:08x} {} {}",
                a.addr,
                a.size,
                if a.write { "write" } else { "read" }
            );
        }
        for (a, t) in &self.resolved {
            let t: Vec<String> = t.iter().map(|x| format!("{x:08x}")).collect();
            let _ = writeln!(s, "indirect {a:08x} -> {}", t.join(","));
        }
        for (a, why) in &self.unresolved {
            let _ = writeln!(s, "unresolved {a:08x} {why}");
        }
        let r = &self.reply_71;
        let sends: Vec<String> = r.sends.iter().map(|x| format!("{x:08x}")).collect();
        let _ = writeln!(
            s,
            "spi-0x71 sends [{}] reads {} checked {}{}",
            sends.join(","),
            r.reads.len(),
            if r.checked() { "yes" } else { "no" },
            if r.truncated { " truncated" } else { "" }
        );
        for (pc, n) in &r.reads {
            let _ = writeln!(s, "spi-0x71 read {pc:08x} size {n}");
        }
        for u in &r.uses {
            let c: Vec<String> = u.consts.iter().map(|x| format!("{x:#x}")).collect();
            let _ = writeln!(
                s,
                "spi-0x71 {} {:08x} {} [{}]",
                u.what,
                u.pc,
                u.insn,
                c.join(",")
            );
        }
        s
    }
}
