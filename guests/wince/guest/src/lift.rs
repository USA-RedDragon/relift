//! A program discovered and emitted as C. Discovery is
//! `relift-cpu-arm32-analyze` on the program's profile over the mapped
//! image: it starts at the entry, the exports, the `.pdata` functions and
//! the TLS callbacks, takes the code addresses the base relocations mark as
//! seeds that must lift to count as code, and follows calls, interworking
//! `BX` and `BLX`, the Thumb `BL` pair and jump tables. A transfer into the
//! import window is a call of an HLE import, never guest code. What does
//! not lift is reported, never interpreted. An unpinned program whose code
//! has VFP instructions is discovered again for the ARM11
//! ([`Profile::V6k`]), and a coprocessor instruction that takes the
//! undefined-instruction exception stands in for discovery as an
//! instruction that does nothing and goes on (`MOV R0, R0` with its
//! condition), as the lifted block does after the exception returns.

use std::collections::{BTreeMap, BTreeSet};

use relift_cpu_arm32_analyze::{
    BiosCall, Config, Dma, EdgeKind, Kind, Loc, Options, Platform, Profile, Report, Unresolved,
    UnresolvedKind, discover as analyze,
};
use relift_emit::{Function, Insn, Options as EmitOptions, Output};
use relift_guest::LiftFailure;
use relift_ir::Block;

use crate::frontend::{VFP_REASON, Wince, has_vfp, memory_map, raw, takes_undefined};
use crate::program::Program;

/// The rules discovery uses: ARM-state code pointers (`BLX` and `LDR PC`
/// through a register) and bounded jump tables.
pub const OPTIONS: Options = Options {
    arm_pointers: true,
    scan_words: false,
    switches: true,
    image_calls: false,
    reachable_locals: false,
};

const SLOT_TOP: u32 = 0x4200_0000;
const SLOT_BOTTOM: u32 = 0x0001_0000;

struct Ce<'a> {
    p: &'a Program,
    profile: Profile,
    slots: BTreeSet<u32>,
}

impl Platform for Ce<'_> {
    fn profile(&self) -> Profile {
        self.profile
    }

    fn stand_in(&self, word: u32, thumb: bool) -> Option<u32> {
        (!thumb && takes_undefined(word, self.profile)).then_some(word & 0xF000_0000 | 0x01A0_0000)
    }

    /// The import window is [`Kind::Bios`]: a transfer there is a call of
    /// the CE system the runtime replaces, which discovery reports with its
    /// address (an import site) and, being [`Platform::external`], returns
    /// keeping what the procedure call standard keeps.
    fn kind(&self, addr: u32) -> Kind {
        let slot = self.slots.contains(&(addr & !3));
        if self.p.in_import_window(addr) {
            Kind::Bios
        } else if self.p.in_image(addr) && (slot || !self.p.is_writable(addr)) {
            Kind::Image
        } else if self.p.in_image(addr) || (SLOT_BOTTOM..SLOT_TOP).contains(&addr) {
            Kind::Ram
        } else {
            Kind::Other
        }
    }

    fn image(&self, addr: u32, n: u32) -> Option<&[u8]> {
        let off = addr.checked_sub(self.p.base)? as usize;
        self.p.image.get(off..off.checked_add(n as usize)?)
    }

    fn code_addr(&self, addr: u32) -> bool {
        self.p.is_code(addr)
    }

    fn irq_vector(&self, _addr: u32) -> bool {
        false
    }

    fn bios_call(&self, _number: u8) -> BiosCall {
        BiosCall::Returns
    }

    fn swi_number(&self, word: u32, _thumb: bool) -> u8 {
        (word & 0xFF) as u8
    }

    fn dma(&self, _d: &Dma) -> Option<(u32, u32, u32)> {
        None
    }

    fn segments(&self) -> Vec<(u32, &[u8])> {
        vec![(self.p.base, self.p.image.as_slice())]
    }

    fn external(&self, addr: u32) -> bool {
        self.p.in_import_window(addr)
    }

    fn image_writable(&self) -> bool {
        false
    }
}

/// An instruction that did not lift.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Unlifted {
    /// Where.
    pub at: Loc,
    /// The function that holds it.
    pub function: Loc,
    /// Why, as the frontend says.
    pub message: String,
    /// The instruction unit: a word in ARM state, a halfword in Thumb
    /// state.
    pub raw: u32,
}

/// The result of discovery.
#[derive(Debug)]
pub struct Discovered {
    /// What the analysis found.
    pub report: Report,
    /// Code addresses base relocations mark in data.
    pub candidates: usize,
    /// Candidates that are no function entry: data, or inside another
    /// function.
    pub dropped: usize,
    /// The transfers through an import slot, by instruction address, with
    /// the id of the import.
    pub import_sites: BTreeMap<u32, u32>,
    /// The transfers discovery did not resolve, import calls left out.
    pub unresolved: Vec<Unresolved>,
    /// The instructions that did not lift, by address.
    pub unlifted: Vec<Unlifted>,
    /// Instructions found.
    pub instructions: usize,
    /// The computed jumps that are calls (LR holds the next instruction).
    pub calls: BTreeSet<u32>,
    /// The profile the code was discovered for.
    pub profile: Profile,
}

impl Discovered {
    /// The ids of the imports the code calls.
    #[must_use]
    pub fn used_imports(&self) -> BTreeSet<u32> {
        self.import_sites.values().copied().collect()
    }

    /// The functions found.
    #[must_use]
    pub fn functions(&self) -> usize {
        self.report.functions.len()
    }
}

/// What lifting a program produced.
#[derive(Debug)]
pub struct Lifted {
    /// The discovery.
    pub found: Discovered,
    /// The emitted C.
    pub output: Output,
}

/// The frontend a program's lift goes through.
#[must_use]
pub fn frontend(found: &Discovered) -> Wince {
    Wince::with_sites(
        found.profile,
        found.calls.clone(),
        found.import_sites.clone(),
    )
}

fn import_site(p: &Program, u: &Unresolved) -> Option<(u32, u32)> {
    if u.kind != UnresolvedKind::Bios || u.at.copy.is_some() {
        return None;
    }
    let target = u32::from_str_radix(u.detail.strip_prefix("0x")?, 16).ok()?;
    p.import_by_address(target).map(|i| (u.at.addr, i.id))
}

/// Runs discovery over `p`: for its profile, and again for
/// [`Profile::V6k`] when the profile is not pinned, has no VFP and the code
/// has VFP instructions.
#[must_use]
pub fn discover(p: &Program) -> Discovered {
    let found = discover_on(p, p.profile);
    if !p.pinned && !has_vfp(p.profile) && found.unlifted.iter().any(|u| u.message == VFP_REASON) {
        return discover_on(p, Profile::V6k);
    }
    found
}

fn discover_on(p: &Program, profile: Profile) -> Discovered {
    let platform = Ce {
        p,
        profile,
        slots: p.import_slots(),
    };
    let candidates = p.pointer_candidates();
    let config = Config {
        options: OPTIONS,
        roots: p.roots(),
        seeds: candidates.iter().copied().collect(),
        ..Config::default()
    };
    let report = analyze(&platform, &config);
    let mut import_sites = BTreeMap::new();
    let mut unresolved = Vec::new();
    for u in &report.unresolved {
        match import_site(p, u) {
            Some((at, id)) => {
                import_sites.insert(at, id);
            }
            None => unresolved.push(u.clone()),
        }
    }
    let calls: BTreeSet<u32> = report
        .functions
        .values()
        .flat_map(|f| f.linked.iter().map(|l| l.addr))
        .collect();
    let dropped = candidates
        .iter()
        .filter(|c| !report.functions.contains_key(c))
        .count();
    let mut found = Discovered {
        candidates: candidates.len(),
        dropped,
        import_sites,
        unresolved,
        unlifted: Vec::new(),
        instructions: 0,
        calls,
        profile,
        report,
    };
    let fe = frontend(&found);
    let mut seen = BTreeSet::new();
    let mut unlifted = Vec::new();
    for (entry, f) in &found.report.functions {
        if entry.copy.is_some() {
            continue;
        }
        for &l in f.instructions.keys() {
            if !seen.insert(l) {
                continue;
            }
            if let Err(e) = fe.lift_at(&p.image, p.base, l.addr, l.thumb) {
                unlifted.push(Unlifted {
                    at: l,
                    function: *entry,
                    message: e.message,
                    raw: raw(&p.image, p.base, l.addr, l.thumb) as u32,
                });
            }
        }
    }
    for u in &found.report.unresolved {
        if u.kind == UnresolvedKind::Undefined && seen.insert(u.at) {
            let message = match fe.lift_at(&p.image, p.base, u.at.addr, u.at.thumb) {
                Err(e) => e.message,
                Ok(_) => u.detail.clone(),
            };
            unlifted.push(Unlifted {
                at: u.at,
                function: u.at,
                message,
                raw: raw(&p.image, p.base, u.at.addr, u.at.thumb) as u32,
            });
        }
    }
    unlifted.sort_by_key(|u| u.at);
    found.instructions = seen.len();
    found.unlifted = unlifted;
    found
}

/// The host name of the function at `l`.
#[must_use]
pub fn host_name(l: Loc) -> String {
    format!("wince_{}_{:08x}", if l.thumb { 't' } else { 'a' }, l.addr)
}

type Blocks = BTreeMap<u64, (Result<Block, LiftFailure>, u64)>;

type Lifting = (Loc, Blocks, BTreeMap<u64, Vec<u64>>, u64);

/// Discovers and emits `p` as C.
#[must_use]
pub fn lift(p: &Program) -> Lifted {
    let found = discover(p);
    let fe = frontend(&found);
    let mut lifting: Vec<Lifting> = Vec::new();
    for (entry, f) in &found.report.functions {
        if f.instructions.is_empty() || entry.copy.is_some() {
            continue;
        }
        let mut blocks: Blocks = BTreeMap::new();
        for &l in f.instructions.keys() {
            let pc = u64::from(l.addr);
            if blocks.contains_key(&pc) {
                continue;
            }
            blocks.insert(
                pc,
                (
                    fe.lift_at(&p.image, p.base, l.addr, l.thumb),
                    raw(&p.image, p.base, l.addr, l.thumb),
                ),
            );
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
        lifting.push((*entry, blocks, tables, u64::from(span)));
    }
    let names: BTreeMap<Loc, &str> = p.exports.iter().map(|e| (e.loc, e.name.as_str())).collect();
    let funcs: Vec<Function<'_>> = lifting
        .iter()
        .map(|(entry, blocks, tables, span)| Function {
            entry: u64::from(entry.addr),
            name: host_name(*entry),
            guest_name: names.get(entry).map(|n| (*n).to_owned()),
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
    let opts = EmitOptions {
        unit_name: "wince".into(),
        unit_symbol: "rl_unit_wince".into(),
        module_base: u64::from(p.base),
        io_map: memory_map(),
        ..EmitOptions::default()
    };
    let output = relift_emit::emit(&fe, &funcs, &[], &opts);
    drop(funcs);
    Lifted { found, output }
}
