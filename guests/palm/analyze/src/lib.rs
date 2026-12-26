//! Build-time code discovery for Palm OS databases, with no trace.
//!
//! Code is keyed by bank (resource type and id) and offset: a code
//! resource runs from a locked handle wherever the memory manager put it,
//! and the code is position independent.
//!
//! The 68k walk ([`analyze`]) lays the `code` segments of an application
//! or library out in windows of a private address space and runs the
//! lifted IR of each instruction (`relift-cpu-m68k`) on constants, per
//! function, with A5 and the stack pointer known. Its entries are the
//! start of `code 1` (the startup code that calls `PilotMain`, or a
//! library's install routine) and every routine of the `code 0` jump
//! table, unloaded (`move.w #seg,-(sp); _LoadSeg`) or loaded
//! (`jmp abs`). It follows direct branches and calls, calls through the
//! jump table (`jsr off(a5)`, resolved to the segment and offset of the
//! entry), PC-relative switch tables (a computed jump whose index a
//! compare on the path bounds is run again for every index the checks let
//! through), and the code pointers passed to the system traps that
//! register callbacks ([`traps::CALLBACKS`]: `FrmSetEventHandler`, list
//! and table draw and data procedures, gadget handlers,
//! `SysNotifyRegister`, procedure alarms, sound stream callbacks). A
//! `TRAP #15` is a system call: its trap word is recorded as a call site
//! ([`TrapSite`]) and the walk goes on after the word, except after the
//! traps that never return ([`traps::no_return`]).
//!
//! A library (`libr`) is entered at its install routine with a
//! `SysLibTblEntryType` pointer on the stack; the dispatch table it
//! stores there (a name offset, then one offset per entry, each to a
//! `jmp`) gives the entries ([`Origin::Dispatch`]).
//!
//! ARM resources (`ARMC`, `armc`) are each walked from offset 0 in ARM
//! state by `relift-cpu-arm32-analyze` ([`arm`]), ARMv5TE by default.
//!
//! The `data 0` relocation sections are not read: their layout is not
//! public. A call through a code pointer held in a global is listed in
//! [`Report::unresolved`] like every transfer the walk cannot prove;
//! nothing is guessed.

pub mod arm;
mod eval;
mod m68k;
pub mod report;
pub mod synth;
pub mod traps;

use relift_cpu_arm32_analyze::Profile;
use relift_palm_formats::app::{ARMC_LOWER, ARMC_UPPER, CODE};
use relift_palm_formats::{App, Database, FourCc};

pub use report::{Bank, Function, Origin, Report, TrapSite, Unresolved, fourcc};

/// The type of a shared library database.
pub const LIBR: FourCc = FourCc::new(b"libr");

/// What a run does.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// The profile ARM resources are walked with.
    pub arm: Profile,
}

impl Default for Config {
    fn default() -> Config {
        Config { arm: Profile::V5te }
    }
}

/// Why a database could not be analyzed.
#[derive(Debug)]
pub enum Error {
    /// Its application resources are malformed.
    Format(relift_palm_formats::Error),
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Error::Format(e) => write!(f, "{e}"),
        }
    }
}

impl std::error::Error for Error {}

/// Discovers the code of `db`.
///
/// # Errors
///
/// `code 0`, `data 0` or `pref 0` is malformed.
pub fn analyze(db: &Database, config: Config) -> Result<Report, Error> {
    let app = App::read(db).map_err(Error::Format)?;
    let library = db.header.kind == LIBR;
    let mut report = Report {
        data0_xref_bytes: app.data0.as_ref().map_or(0, |d| d.xrefs.len()),
        ..Report::default()
    };
    let mut segs: Vec<(Bank, Vec<u8>)> = db
        .resources()
        .iter()
        .filter(|r| r.kind == CODE && r.id != 0)
        .map(|r| {
            (
                Bank {
                    kind: r.kind,
                    id: r.id,
                },
                r.data.clone(),
            )
        })
        .collect();
    segs.sort_by_key(|s| s.0);
    {
        let mut w = m68k::Walk::new(segs, app.code0.as_ref(), library, &mut report);
        w.start(Bank { kind: CODE, id: 1 }, 0);
        if !library {
            m68k::jump_table_entries(&mut w);
        }
        w.run();
    }
    let mut arms: Vec<_> = db
        .resources()
        .iter()
        .filter(|r| r.kind == ARMC_UPPER || r.kind == ARMC_LOWER)
        .collect();
    arms.sort_by_key(|r| (r.kind, r.id));
    for r in arms {
        arm::walk(
            Bank {
                kind: r.kind,
                id: r.id,
            },
            &r.data,
            config.arm,
            &mut report,
        );
    }
    Ok(report)
}
