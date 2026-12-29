//! What the discovery found: per CPU the instructions, functions, blocks,
//! resolved and unresolved indirect transfers and the stops that end
//! paths; the sub BIOS image with the runs that made it; the jump table.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write;

use relift_discover::loaded::LoadRange;

pub use crate::boot::{Moment, Run};
pub use crate::engine::{Access, Site};
pub use crate::eval::Stop;

/// Why a transfer is left open: the lifted program stops there with a
/// report when it is reached.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Open {
    /// An indirect jump or call whose targets are not known: how it was
    /// tried.
    Indirect(String),
    /// A transfer into RAM, where no code was found.
    Ram(u32),
    /// Bytes that are no instruction (or run off the image).
    Invalid,
}

impl Open {
    /// The name in the report.
    #[must_use]
    pub fn name(&self) -> String {
        match self {
            Open::Indirect(h) => format!("indirect: {h}"),
            Open::Ram(a) => format!("ram-target {a:06x}"),
            Open::Invalid => "invalid".into(),
        }
    }
}

/// The code of one CPU.
#[derive(Clone, Debug, Default)]
pub struct Code {
    /// Instruction address and length.
    pub instructions: BTreeMap<u32, u8>,
    /// Function entries and how each was found (`vector:reset`,
    /// `jump-table:5f22`, `call`, `icall`, `ijmp`, `exception`).
    pub functions: BTreeMap<u32, String>,
    /// Basic blocks: start and end (exclusive).
    pub blocks: Vec<(u32, u32)>,
    /// Indirect transfer sites.
    pub indirect: BTreeMap<u32, Site>,
    /// Open transfers and their sites: each is a stop report when reached.
    pub unresolved: BTreeMap<u32, BTreeSet<Open>>,
    /// Indirect calls whose targets are unknown, after which the walk went
    /// on as if they returned (they stay in `unresolved`).
    pub assumed_returns: BTreeSet<u32>,
    /// Instructions whose block ends every path through them.
    pub stops: BTreeMap<u32, Stop>,
    /// The number of abstract path visits that ended at a fault.
    pub fault_paths: usize,
    /// Abstract states the walk ran.
    pub steps: u64,
    /// The walk ran out of steps.
    pub truncated: bool,
}

impl Code {
    /// The bytes the instructions cover.
    #[must_use]
    pub fn instruction_bytes(&self) -> u64 {
        self.instructions.values().map(|l| u64::from(*l)).sum()
    }
}

/// The sub BIOS as the main boot code leaves it in PRG-RAM.
#[derive(Clone, Debug)]
pub struct SubImage {
    /// The sub CPU address of `bytes[0]`: PRG-RAM starts at `$000000`.
    pub base: u32,
    /// All 512 KiB of PRG-RAM; bytes never written are 0.
    pub bytes: Vec<u8>,
    /// Which bytes the main CPU wrote.
    pub mask: Vec<bool>,
    /// How many bytes the main CPU wrote.
    pub written: usize,
    /// The lowest and highest written byte, end exclusive.
    pub extent: Option<(u32, u32)>,
    /// SHA-256 of `bytes`, hex.
    pub sha256: String,
    /// When it was taken.
    pub moment: Moment,
    /// The run that made it (an index into [`Report::runs`]).
    pub run: usize,
    /// The runs assumed the power-on bank 0, no frame having set
    /// `$A12003` before writing.
    pub power_on_bank: bool,
}

/// One sub BIOS jump table entry that holds `JMP` or `JSR` to an absolute
/// long address.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Slot {
    /// `jmp` or `jsr`.
    pub op: &'static str,
    /// The address it goes to.
    pub target: u32,
}

/// Counts for people.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Stats {
    /// Main CPU functions, blocks, instructions and open sites.
    pub main: [usize; 4],
    /// Sub CPU functions, blocks, instructions and open sites.
    pub sub: [usize; 4],
    /// Bytes of the sub image the main CPU wrote.
    pub sub_bytes: usize,
    /// Jump table slots with a target.
    pub slots: usize,
}

/// One later Sub program found in a proved cooked-sector DMA load.
#[derive(Clone, Debug)]
pub struct LaterProgram {
    /// The source offsets, loader site and PRG-RAM range.
    pub load: LoadRange<()>,
    /// The first PC entered by a proved transfer.
    pub entry: u32,
    /// The exact source payload materialized at build time.
    pub bytes: Vec<u8>,
}

/// Counts of uncovered writer sites linked to each typed replay outcome.
/// A writer contributes at most once per outcome but can contribute to several.
#[derive(Clone, Debug, Default)]
pub struct Z80ReplayFailureCounts {
    reasons: [usize; 7],
    device_reads: [usize; 6],
}

fn device_read_category(a: u32) -> usize {
    match a {
        0xC0_0000..=0xDF_FFFF if (a & 0x07_00FC) == 4 => 0,
        0xA1_0000..=0xA1_00FF if (a & 0x1E) == 0 => 4,
        0xA1_0000..=0xA1_00FF => 1,
        0xA1_2000..=0xA1_20FF => 2,
        0xA1_1100..=0xA1_11FF => 3,
        _ => 5,
    }
}

impl Z80ReplayFailureCounts {
    pub(crate) fn count(failures: &relift_discover::upload::ReleaseFailures) -> Self {
        use relift_discover::upload::ReleaseFailure;

        let mut counts = Self::default();
        for reasons in failures.values() {
            let mut present = [false; 7];
            let mut devices = [false; 6];
            for reason in reasons {
                let index = match *reason {
                    ReleaseFailure::MissingRamContents(a) if a >= 0xE0_0000 => 0,
                    ReleaseFailure::MissingRamContents(a)
                        if (crate::arch::MAIN_WORD_RAM.0..crate::arch::MAIN_WORD_RAM.1)
                            .contains(&a) =>
                    {
                        1
                    }
                    ReleaseFailure::UnknownOrUnmodeledDeviceRead(a) => {
                        devices[device_read_category(a)] = true;
                        2
                    }
                    ReleaseFailure::ReturnedWithoutRelease => 3,
                    ReleaseFailure::StepLimit => 4,
                    ReleaseFailure::SnapshotCap => 5,
                    ReleaseFailure::MissingRamContents(_) | ReleaseFailure::Other => 6,
                };
                present[index] = true;
            }
            for (count, present) in counts.reasons.iter_mut().zip(present) {
                *count += usize::from(present);
            }
            for (count, present) in counts.device_reads.iter_mut().zip(devices) {
                *count += usize::from(present);
            }
        }
        counts
    }

    /// Fixed public category names and their counts, including zeroes.
    pub fn counts(&self) -> impl Iterator<Item = (&'static str, usize)> {
        [
            "missing_work_ram_contents",
            "missing_word_ram_contents",
            "unknown_or_unmodeled_device_read",
            "returned_without_release",
            "step_limit",
            "snapshot_cap",
            "unknown_blocked_or_other",
        ]
        .into_iter()
        .zip(self.reasons)
    }

    /// Failed device reads grouped by decoded port, never by address.
    pub fn device_read_counts(&self) -> impl Iterator<Item = (&'static str, usize)> {
        [
            "vdp_status",
            "controller",
            "gate_array",
            "z80_busreq_or_grant",
            "version_register",
            "other",
        ]
        .into_iter()
        .zip(self.device_reads)
    }

    /// Missing Work RAM proves no upstream store or algorithm.
    #[must_use]
    pub fn work_ram_unknown_write_provenance(&self) -> usize {
        self.reasons[0]
    }
}

/// The discovery of one Mega-CD BIOS.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// The main CPU's code in the boot ROM.
    pub main: Code,
    /// Main ROM data references observed by the final abstract boot walk.
    pub main_data_refs: Vec<u32>,
    /// Main RAM vector stubs with unambiguous constant writes.
    pub main_stubs: BTreeMap<u32, [u8; 6]>,
    /// Mode 1 Sub table versions proved by startup stores, never uploaded as initial RAM.
    pub sub_stubs: BTreeMap<u32, [u8; 6]>,
    /// Sub startup outcomes and refused entries, grouped without guest addresses.
    pub sub_stub_counts: BTreeMap<&'static str, usize>,
    /// The startup proof boundary and per-lane static writer classes for an owner-local probe.
    pub sub_table_evidence: Vec<u8>,
    /// The main CPU instructions that write PRG-RAM.
    pub upload_sites: BTreeSet<u32>,
    /// The concrete runs of those instructions' frames.
    pub runs: Vec<Run>,
    /// Concrete main CPU sound-RAM writer replays.
    pub z80_runs: Vec<Run>,
    /// Sites seen storing into the sound-RAM window by discovery.
    pub z80_writer_sites: BTreeSet<u32>,
    /// Writer sites seen by at least one replay reaching a Z80 release.
    pub z80_candidate_writer_sites: BTreeSet<u32>,
    /// Evidence counts for writer sites absent from all retained release images.
    pub z80_writer_failure_counts: Z80ReplayFailureCounts,
    /// Sound RAM images observed when the Z80 was released.
    pub z80_uploads: Vec<relift_discover::upload::Upload<crate::Z80Moment>>,
    /// The sub BIOS image, when a run made one.
    pub sub_image: Option<SubImage>,
    /// The sub CPU's code in that image.
    pub sub: Code,
    /// The pre-disc code when the disc SP replaces bytes in the uploaded module.
    pub sub_release: Option<Code>,
    /// The jump table at `$5F00-$5FFF`: slot address and entry.
    pub jump_table: BTreeMap<u32, Slot>,
    /// Main CPU accesses at constant device addresses.
    pub accesses: BTreeSet<Access>,
    /// Rounds of table bounding on the main CPU.
    pub rounds: u32,
    /// Unusual disc boot metadata and why it was accepted or left unlifted.
    pub boot_notes: Vec<String>,
    /// Disjoint later loads proved by the Sub loader, ordered by destination.
    pub later_sub: Vec<LaterProgram>,
}

fn counts(c: &Code) -> [usize; 4] {
    [
        c.functions.len(),
        c.blocks.len(),
        c.instructions.len(),
        c.unresolved.len(),
    ]
}

impl Report {
    /// The counts of the report.
    #[must_use]
    pub fn stats(&self) -> Stats {
        Stats {
            main: counts(&self.main),
            sub: counts(&self.sub),
            sub_bytes: self.sub_image.as_ref().map_or(0, |i| i.written),
            slots: self.jump_table.len(),
        }
    }

    /// Every open transfer of both CPUs: `main` or `sub`, the site and
    /// why. Each is a stop report when the lifted BIOS reaches it.
    #[must_use]
    pub fn unresolved(&self) -> Vec<(&'static str, u32, Open)> {
        let mut out = Vec::new();
        for (cpu, code) in [("main", &self.main), ("sub", &self.sub)] {
            for (a, os) in &code.unresolved {
                for o in os {
                    out.push((cpu, *a, o.clone()));
                }
            }
        }
        out
    }

    /// The report as text: counts, the image, the jump table and every
    /// open transfer.
    #[must_use]
    pub fn summary(&self) -> String {
        let s = self.stats();
        let mut t = String::new();
        for (cpu, n) in [("main", s.main), ("sub", s.sub)] {
            let _ = writeln!(
                t,
                "{cpu}: {} functions, {} blocks, {} instructions, {} unresolved",
                n[0], n[1], n[2], n[3]
            );
        }
        let _ = writeln!(
            t,
            "discovery paths ending on a fault: {} main, {} sub, {} resident sub",
            self.main.fault_paths,
            self.sub.fault_paths,
            self.sub_release.as_ref().map_or(0, |sub| sub.fault_paths),
        );
        match &self.sub_image {
            Some(i) => {
                let (lo, hi) = i.extent.unwrap_or((0, 0));
                let _ = writeln!(
                    t,
                    "sub image: {} bytes written, {lo:06x}-{hi:06x}, at {}, sha256 {}{}",
                    i.written,
                    i.moment.name(),
                    i.sha256,
                    if i.power_on_bank {
                        ", power-on bank 0"
                    } else {
                        ""
                    }
                );
            }
            None => {
                let _ = writeln!(t, "sub image: none");
            }
        }
        for r in &self.runs {
            let _ = writeln!(
                t,
                "run {:06x}: {}, {} steps, {} bytes",
                r.entry, r.result, r.steps, r.written
            );
        }
        for image in &self.z80_uploads {
            let written = image.mask.iter().filter(|&&written| written).count();
            let _ = writeln!(t, "Z80 {}: {written} bytes written", image.moment.name());
        }
        for (a, sl) in &self.jump_table {
            let _ = writeln!(t, "slot {a:04x}: {} {:06x}", sl.op, sl.target);
        }
        for later in &self.later_sub {
            let source = later.load.source_range();
            let _ = writeln!(
                t,
                "Sub CDC load: sector {}, size {}, entry {:06x}, trigger {:06x}",
                source.start / 2048,
                source.end - source.start,
                later.entry,
                later.load.site().pc
            );
        }
        for note in &self.boot_notes {
            let _ = writeln!(t, "boot: {note}");
        }
        for (cpu, a, o) in self.unresolved() {
            let _ = writeln!(t, "unresolved {cpu} {a:06x}: {}", o.name());
        }
        t
    }
}
