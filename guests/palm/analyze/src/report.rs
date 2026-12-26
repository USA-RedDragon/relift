//! What discovery found in one database: functions by bank and offset,
//! trap call sites, and every transfer it could not resolve.

use std::collections::{BTreeMap, BTreeSet};

use relift_palm_formats::FourCc;
use serde_json::{Value, json};

/// A code resource: its type (`code`, `ARMC`, `armc`) and id. Code is
/// position independent and runs from a locked handle, so code is keyed by
/// bank and offset, never by address.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct Bank {
    /// The resource type.
    pub kind: FourCc,
    /// The resource id.
    pub id: u16,
}

impl Bank {
    /// `code 1`.
    #[must_use]
    pub fn name(self) -> String {
        format!("{} {}", fourcc(self.kind), self.id)
    }
}

/// The resource type as text.
#[must_use]
pub fn fourcc(k: FourCc) -> String {
    k.0.iter().map(|&b| char::from(b)).collect()
}

/// Why an address is a function entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum Origin {
    /// The start of `code 1`: where the system enters an application (the
    /// startup code, which calls `PilotMain`) or a library's install
    /// routine.
    Start,
    /// Entry `n` of the `code 0` jump table.
    JumpTable(u16),
    /// The target of a `jsr`/`bsr`, direct or through the jump table.
    Call,
    /// A jump into another segment (a tail call).
    Jump,
    /// A code pointer passed to this system trap.
    Callback(u16),
    /// Entry `n` of a shared library's dispatch table.
    Dispatch(u16),
    /// The start of an ARM resource (`PceNativeCall` target).
    ArmEntry,
    /// Found by the ARM discovery (a call, a table, a pointer).
    Arm,
}

impl Origin {
    /// A short name for the report.
    #[must_use]
    pub fn name(self) -> String {
        match self {
            Origin::Start => "start".into(),
            Origin::JumpTable(n) => format!("jump-table:{n}"),
            Origin::Call => "call".into(),
            Origin::Jump => "jump".into(),
            Origin::Callback(t) => format!("callback:{t:04X}"),
            Origin::Dispatch(n) => format!("dispatch:{n}"),
            Origin::ArmEntry => "arm-entry".into(),
            Origin::Arm => "arm".into(),
        }
    }
}

/// A function: its entry and the instructions its own walk reached.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Function {
    /// Why it is an entry.
    pub origins: BTreeSet<Origin>,
    /// Its instruction bytes (calls not included).
    pub size: u32,
    /// Thumb state (ARM banks only).
    pub thumb: bool,
}

/// A `TRAP #15` with its trap word.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct TrapSite {
    /// The bank of the `TRAP #15`.
    pub bank: Bank,
    /// Its offset.
    pub offset: u32,
    /// The trap word after it.
    pub trap: u16,
}

/// A transfer whose target discovery could not prove: a stop at run time
/// if reached, never interpreted.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Unresolved {
    /// The bank.
    pub bank: Bank,
    /// The offset of the instruction.
    pub offset: u32,
    /// What it is: the instruction and why (`JMP: target not known`).
    pub shape: String,
}

/// The discovery of one database.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Report {
    /// The banks and their sizes in bytes.
    pub banks: BTreeMap<Bank, u32>,
    /// Functions by bank and entry offset.
    pub functions: BTreeMap<(Bank, u32), Function>,
    /// The instruction bytes found in each bank, by offset and length.
    pub instructions: BTreeMap<(Bank, u32), u8>,
    /// Every trap call site.
    pub traps: BTreeSet<TrapSite>,
    /// Every transfer not resolved.
    pub unresolved: BTreeSet<Unresolved>,
    /// Bytes of `data 0` relocation sections, not read: their layout is
    /// not public, so code pointers held only in initialised globals are
    /// found where code loads and calls them, or listed as unresolved.
    pub data0_xref_bytes: usize,
}

impl Report {
    /// Instruction bytes found.
    #[must_use]
    pub fn bytes(&self) -> u64 {
        self.instructions.values().map(|&n| u64::from(n)).sum()
    }

    /// The distinct trap words called.
    #[must_use]
    pub fn trap_words(&self) -> BTreeSet<u16> {
        self.traps.iter().map(|t| t.trap).collect()
    }

    /// The entry offsets of the functions of `bank`.
    #[must_use]
    pub fn entries(&self, bank: Bank) -> BTreeSet<u32> {
        self.functions
            .keys()
            .filter(|(b, _)| *b == bank)
            .map(|(_, o)| *o)
            .collect()
    }

    /// The one-line summary.
    #[must_use]
    pub fn summary(&self) -> String {
        let code: u64 = self.banks.values().map(|&n| u64::from(n)).sum();
        format!(
            "functions {} bytes {} of {} traps {} sites {} unresolved {}",
            self.functions.len(),
            self.bytes(),
            code,
            self.trap_words().len(),
            self.traps.len(),
            self.unresolved.len()
        )
    }

    /// The report as JSON.
    #[must_use]
    pub fn to_json(&self) -> Value {
        let funcs: Vec<Value> = self
            .functions
            .iter()
            .map(|((b, o), f)| {
                json!({
                    "bank": b.name(),
                    "offset": o,
                    "size": f.size,
                    "thumb": f.thumb,
                    "origins": f.origins.iter().map(|o| o.name()).collect::<Vec<_>>(),
                })
            })
            .collect();
        let mut by_trap: BTreeMap<u16, Vec<Value>> = BTreeMap::new();
        for t in &self.traps {
            by_trap
                .entry(t.trap)
                .or_default()
                .push(json!({"bank": t.bank.name(), "offset": t.offset}));
        }
        let traps: Vec<Value> = by_trap
            .into_iter()
            .map(|(t, sites)| {
                json!({
                    "trap": format!("{t:04X}"),
                    "name": crate::traps::name(t),
                    "group": crate::traps::group(t),
                    "sites": sites,
                })
            })
            .collect();
        let unresolved: Vec<Value> = self
            .unresolved
            .iter()
            .map(|u| json!({"bank": u.bank.name(), "offset": u.offset, "shape": u.shape}))
            .collect();
        let banks: Vec<Value> = self
            .banks
            .iter()
            .map(|(b, n)| json!({"bank": b.name(), "size": n}))
            .collect();
        json!({
            "banks": banks,
            "functions": funcs,
            "bytes": self.bytes(),
            "traps": traps,
            "unresolved": unresolved,
            "data0_xref_bytes": self.data0_xref_bytes,
        })
    }
}
