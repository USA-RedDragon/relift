//! A DOL lifted into one C unit for the runtime's GameCube program
//! (`runtime/guests/gc/run`): the DOL's sections as a module, discovery from
//! its entry with the Gekko frontend, and the C emitter with the GameCube
//! address map.

use std::collections::BTreeMap;

use relift_analyze::Insn;
use relift_emit::{Options, Output};
use relift_gc_formats::dol::{self, Dol};
use relift_guest::{Module, Root, RootKind, Section, SectionKind};

use crate::frontend::{Gekko, io_map};

/// The C symbol of the unit table the emitter writes.
pub const UNIT_SYMBOL: &str = "rl_gc_unit";

/// A lifted DOL.
pub struct Lifted {
    /// The emitter's files: the prelude, the shards and the unit table.
    pub output: Output,
    /// The functions discovery found.
    pub functions: usize,
    /// The instructions that did not lift (each runs `rl_undefined`), by
    /// address, with the lifter's reason.
    pub failures: Vec<(u64, String)>,
}

/// The DOL in `file` as a module: its sections at their addresses, the
/// gaps between them zero, and its entry as the one root.
///
/// # Errors
///
/// The file is not a DOL.
pub fn module(file: &[u8]) -> Result<Module, dol::Error> {
    let d = Dol::parse(file)?;
    let base = d.sections.iter().map(|s| s.addr).min().unwrap_or(d.entry);
    let end = d
        .sections
        .iter()
        .map(|s| s.addr + s.size)
        .max()
        .unwrap_or(base);
    let mut image = vec![0u8; (end - base) as usize];
    let mut sections = Vec::new();
    for s in &d.sections {
        let at = (s.addr - base) as usize;
        image[at..at + s.size as usize].copy_from_slice(d.bytes(file, s));
        sections.push(Section {
            addr: u64::from(s.addr),
            size: u64::from(s.size),
            kind: if s.text {
                SectionKind::Code
            } else {
                SectionKind::Data
            },
        });
    }
    Ok(Module {
        name: "dol".into(),
        base: u64::from(base),
        image,
        sections,
        roots: vec![Root {
            addr: u64::from(d.entry),
            kind: RootKind::Entry,
            name: None,
        }],
        pads: Vec::new(),
    })
}

/// Lifts the DOL in `file` into one C unit named `rl_gc_unit`.
///
/// # Errors
///
/// The file is not a DOL.
pub fn lift(file: &[u8]) -> Result<Lifted, dol::Error> {
    let m = module(file)?;
    let fe = Gekko::default();
    let analysis = relift_analyze::discover(&fe, &m);
    let raw = |pc: u64| {
        m.bytes_at(pc).and_then(|b| b.get(..4)).map_or(0, |w| {
            u64::from(u32::from_be_bytes([w[0], w[1], w[2], w[3]]))
        })
    };
    let functions: Vec<relift_emit::Function<'_>> = analysis
        .functions
        .values()
        .map(|f| relift_emit::Function {
            entry: f.entry,
            name: format!("gc_{:08x}", f.entry),
            guest_name: f.name.clone(),
            span: f.span(4),
            insts: f
                .insts
                .iter()
                .map(|(&pc, i)| {
                    let e = match i {
                        Insn::Lifted(b) => relift_emit::Insn::Lifted {
                            block: b,
                            raw: raw(pc),
                        },
                        Insn::Failed(e) => relift_emit::Insn::Failed(e),
                    };
                    (pc, e)
                })
                .collect(),
            tables: f.tables.clone(),
            pads: f.pads.clone(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
        })
        .collect();
    let opts = Options {
        unit_name: "dol".into(),
        unit_symbol: UNIT_SYMBOL.into(),
        module_base: m.base,
        io_map: io_map(),
        // rfi returns to SRR0, any instruction (an interrupted one, or a
        // label the program set), so every instruction is an entry, as on
        // the N64: still lifted code, never interpreted.
        enter_anywhere: Some(u64::MAX),
        entry_ranges: true,
        ..Options::default()
    };
    let output = relift_emit::emit(&fe, &functions, &[], &opts);
    Ok(Lifted {
        output,
        functions: analysis.functions.len(),
        failures: analysis
            .functions
            .values()
            .flat_map(|f| f.insts.iter())
            .filter_map(|(&pc, i)| match i {
                Insn::Failed(e) => Some((pc, format!("{:#010x}: {}", e.insn, e.message))),
                Insn::Lifted(_) => None,
            })
            .collect(),
    })
}
