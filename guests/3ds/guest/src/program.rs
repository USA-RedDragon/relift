//! A 3DS program's code lifted into C units.
//!
//! Every unit `relift-3ds-analyze` reads (the main executable now, its CRO
//! modules later) becomes a C unit of its own, named by its id and the hash
//! of its text. The code set is mapped read-only and executable by the
//! kernel, so a lifted function needs no entry check: the bytes it was
//! lifted from are the bytes the CPU runs. An instruction that does not
//! lift (a VFP word, for now) is emitted as a call that stops the program
//! with a report; code discovery did not find is never interpreted.

use std::collections::{BTreeMap, BTreeSet};

use relift_3ds_analyze::{EdgeKind, Loc, Program as Units, UnitId, UnitReport};
use relift_3ds_formats::exheader::ExHeader;
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::LiftFailure;
use relift_ir::Block;

use crate::frontend::{Ctr, memory_map, raw};

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// The unit.
    pub unit: UnitId,
    /// Where.
    pub at: Loc,
    /// Why.
    pub failure: LiftFailure,
}

/// One lifted unit.
#[derive(Clone, Debug)]
pub struct LiftedUnit {
    /// Which unit.
    pub id: UnitId,
    /// The directory of its C files and the stem of its symbols.
    pub dir: String,
    /// The C symbol of its `rl_unit`.
    pub symbol: String,
    /// The emitted files.
    pub output: Output,
    /// The functions: entry (bit 0 set in Thumb state) and host name.
    pub functions: Vec<(u32, String)>,
}

/// Everything a program lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The units.
    pub units: Vec<LiftedUnit>,
    /// Instructions lifted.
    pub instructions: usize,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
}

impl Lifted {
    /// Functions in all units.
    #[must_use]
    pub fn functions(&self) -> usize {
        self.units.iter().map(|u| u.functions.len()).sum()
    }
}

/// The host name of the function at `l` in unit `id`.
#[must_use]
pub fn host_name(id: UnitId, l: Loc) -> String {
    format!(
        "ctr_{}_{}_{:08x}",
        id.name(),
        if l.thumb { 't' } else { 'a' },
        l.addr
    )
}

/// The units of a 3DSX file.
///
/// # Errors
///
/// The file does not parse.
pub fn import_3dsx(file: &[u8]) -> Result<Units, relift_3ds_analyze::Error> {
    Units::from_3dsx(file)
}

/// The units of a decrypted CXI (NCCH) file: its extended header and its
/// ExeFS `.code`, decompressed when the header says so.
///
/// # Errors
///
/// The file does not parse, is encrypted, has no extended header or
/// ExeFS, or its `.code` is shorter than the code set.
pub fn import_cxi(file: &[u8]) -> Result<Units, relift_3ds_analyze::Error> {
    let ncch = relift_3ds_formats::Ncch::parse(file)?;
    let exheader = ncch
        .exheader()?
        .ok_or(relift_3ds_formats::Error::Malformed(
            "the NCCH has no extended header (not a CXI)",
        ))?;
    let code = ncch.code()?;
    Units::from_code(&exheader, &code)
}

/// The units of an extracted ExeFS `.code` (decompressed or not, as the
/// extended header says) and the extended header's bytes.
///
/// # Errors
///
/// The extended header does not parse, `.code` does not decompress or is
/// shorter than the code set.
pub fn import_exefs(exheader: &[u8], code: &[u8]) -> Result<Units, relift_3ds_analyze::Error> {
    let h = ExHeader::parse(exheader)?;
    let code = if h.system.compress_code {
        relift_3ds_formats::lz::decompress(code)?
    } else {
        code.to_vec()
    };
    Units::from_code(&h, &code)
}

type Blocks = BTreeMap<u64, (Result<Block, LiftFailure>, u64)>;

/// A function to emit: entry, instructions, jump tables and span.
type Lifting = (Loc, Blocks, BTreeMap<u64, Vec<u64>>, u64);

/// Lifts every unit of `units` as `reports` found them; `image_id`
/// identifies the program to the runtime.
#[must_use]
pub fn lift(units: &Units, reports: &[UnitReport], image_id: [u8; 32]) -> Lifted {
    let mut out = Vec::new();
    let mut unlifted = Vec::new();
    let mut instructions = BTreeSet::new();
    for r in reports {
        let Some(u) = units.units.iter().find(|u| u.id == r.id) else {
            continue;
        };
        let calls: BTreeSet<u32> = r
            .report
            .functions
            .values()
            .flat_map(|f| f.linked.iter().map(|l| l.addr))
            .collect();
        let fe = Ctr::with_calls(calls);
        let text = &u.text;
        let mut fns: Vec<Lifting> = Vec::new();
        for (entry, f) in &r.report.functions {
            if f.instructions.is_empty() || entry.copy.is_some() {
                continue;
            }
            let mut blocks: Blocks = BTreeMap::new();
            for &l in f.instructions.keys() {
                let pc = u64::from(l.addr);
                if blocks.contains_key(&pc) {
                    continue;
                }
                let lifted = if u.in_text(l.addr) {
                    fe.lift_at(&text.bytes, text.base, l.addr, l.thumb)
                } else {
                    Err(LiftFailure {
                        insn: 0,
                        message: format!("{:#010x} is outside the text", l.addr),
                    })
                };
                let first = instructions.insert((r.id, l));
                if let Err(e) = &lifted
                    && first
                {
                    unlifted.push(Unlifted {
                        unit: r.id,
                        at: l,
                        failure: e.clone(),
                    });
                }
                blocks.insert(pc, (lifted, raw(&text.bytes, text.base, l.addr, l.thumb)));
            }
            let mut tables: BTreeMap<u64, Vec<u64>> = BTreeMap::new();
            for t in &f.tables {
                tables
                    .entry(u64::from(t.site.addr))
                    .or_default()
                    .extend(t.targets.iter().map(|x| u64::from(x.addr)));
            }
            for e in &f.edges {
                if matches!(e.kind, EdgeKind::Tail | EdgeKind::Pointer) {
                    tables
                        .entry(u64::from(e.site.addr))
                        .or_default()
                        .push(u64::from(e.target.addr));
                }
            }
            for v in tables.values_mut() {
                v.sort_unstable();
                v.dedup();
            }
            let span = f
                .instructions
                .keys()
                .map(|l| l.addr + l.size())
                .max()
                .unwrap_or(entry.addr)
                - entry.addr;
            fns.push((*entry, blocks, tables, u64::from(span)));
        }
        let emitted: Vec<Function<'_>> = fns
            .iter()
            .map(|(entry, blocks, tables, span)| Function {
                entry: u64::from(entry.addr),
                name: host_name(r.id, *entry),
                guest_name: None,
                span: *span,
                insts: blocks
                    .iter()
                    .map(|(pc, (b, raw))| {
                        let i = match b {
                            Ok(block) => Insn::Lifted { block, raw: *raw },
                            Err(e) => Insn::Failed(e),
                        };
                        (*pc, i)
                    })
                    .collect(),
                tables: tables.clone(),
                guesses: BTreeMap::new(),
                pads: BTreeSet::new(),
                entries: BTreeMap::new(),
            })
            .collect();
        let hash = sha256_hex(&text.bytes);
        let dir = format!("{}_{}", r.id.name(), &hash[..12]);
        let symbol = format!("rl_unit_3ds_{dir}");
        let opts = Options {
            unit_name: dir.clone(),
            unit_symbol: symbol.clone(),
            io_map: memory_map(),
            image_id,
            ..Options::default()
        };
        let output = relift_emit::emit(&fe, &emitted, &[], &opts);
        out.push(LiftedUnit {
            id: r.id,
            dir,
            symbol,
            output,
            functions: fns
                .iter()
                .map(|(l, ..)| (l.addr | u32::from(l.thumb), host_name(r.id, *l)))
                .collect(),
        });
    }
    Lifted {
        units: out,
        instructions: instructions.len(),
        unlifted,
    }
}

/// The SHA-256 of `bytes` in lowercase hex.
#[must_use]
pub fn sha256_hex(bytes: &[u8]) -> String {
    use sha2::Digest;
    sha2::Sha256::digest(bytes)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}
