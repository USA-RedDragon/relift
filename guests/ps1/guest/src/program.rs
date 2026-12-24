//! A PS-EXE as lifted C.
//!
//! The program is the PS-EXE's text at its load address. Discovery runs from
//! the entry point over the frontend ([`Ps1`]), whose module holds the code
//! once and a copy of it for each register that has twins: the code a load
//! leaves in flight into is lifted at the twin's address only where the
//! analysis reaches it (the instruction after a load, a delay slot's
//! successors), and a computed jump's twins are rooted only at the addresses
//! a computed jump can reach: the return address of each `jal` or `jalr`
//! and the targets of the jump tables discovery resolved. Nothing else is
//! lifted twice.

use std::collections::{BTreeMap, BTreeSet};

use relift_analyze::{Analysis, EntryKind, Insn, Progress, discover_with};
use relift_cpu_mips::r3000a::lift::Twins;
use relift_emit::{Head, Options, Output};
use relift_guest::{Module, Root, RootKind, Section, SectionKind};

use crate::frontend::{Ps1, io_map};

/// A PS-EXE.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Exe {
    /// The initial program counter.
    pub pc: u32,
    /// The initial global pointer.
    pub gp: u32,
    /// The address the text loads at.
    pub addr: u32,
    /// The text.
    pub text: Vec<u8>,
    /// The initial stack pointer, 0 for none.
    pub sp: u32,
}

/// Why a PS-EXE is not one.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ExeError {
    /// No `PS-X EXE` magic.
    Magic,
    /// The header or the text is cut short.
    Short,
}

impl Exe {
    /// Reads a PS-EXE: the 2 KiB header, then the text.
    ///
    /// # Errors
    ///
    /// The bytes are not a PS-EXE.
    pub fn parse(bytes: &[u8]) -> Result<Exe, ExeError> {
        if bytes.get(..8) != Some(b"PS-X EXE") {
            return Err(ExeError::Magic);
        }
        let w = |o: usize| {
            bytes
                .get(o..o + 4)
                .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
                .ok_or(ExeError::Short)
        };
        let size = w(0x1C)? as usize;
        let text = bytes.get(0x800..0x800 + size).ok_or(ExeError::Short)?;
        Ok(Exe {
            pc: w(0x10)?,
            gp: w(0x14)?,
            addr: w(0x18)?,
            text: text.to_vec(),
            sp: w(0x30)?,
        })
    }
}

/// The result of lifting a PS-EXE.
#[derive(Debug)]
pub struct Lifted {
    /// Where the twins are.
    pub twins: Twins,
    /// The emitted C.
    pub output: Output,
    /// The functions emitted.
    pub functions: usize,
    /// The instructions lifted at their own address.
    pub plain: usize,
    /// The instructions lifted at a twin.
    pub twin: usize,
    /// The instructions that did not lift.
    pub failed: usize,
    /// The bytes of C.
    pub c_bytes: usize,
    /// Address-taken entries dropped because their code does not lift: data
    /// the text holds that a constant happens to point at.
    pub data_entries: usize,
    /// Where and why instructions failed to lift.
    pub failures: Vec<(u64, String)>,
}

/// The registers a load writes: the destination of a load, MFC0, MFC2 or
/// CFC2 word.
fn load_dest(w: u32) -> Option<u8> {
    let op = w >> 26;
    let rs = (w >> 21) & 31;
    let rt = ((w >> 16) & 31) as u8;
    let delayed = matches!(op, 0x20..=0x26)
        || (op == 0x10 && rs == 0)
        || (op == 0x12 && (rs == 0 || rs == 2));
    (delayed && rt != 0).then_some(rt)
}

fn words(text: &[u8]) -> Vec<u32> {
    text.as_chunks::<4>()
        .0
        .iter()
        .map(|c| u32::from_le_bytes(*c))
        .collect()
}

/// The registers with twins: every register some load of the text writes.
#[must_use]
pub fn twin_regs(exe: &Exe) -> Vec<u8> {
    let set: BTreeSet<u8> = words(&exe.text).into_iter().filter_map(load_dest).collect();
    set.into_iter().collect()
}

/// The registers a `jr` or `jalr` delay slot loads, and the return address
/// of every call: the places a computed jump can enter a twin.
fn computed_sites(exe: &Exe) -> (BTreeSet<u8>, Vec<u32>) {
    let ws = words(&exe.text);
    let mut regs = BTreeSet::new();
    let mut rets = Vec::new();
    for (i, &w) in ws.iter().enumerate() {
        let special = w >> 26 == 0;
        let funct = w & 0x3F;
        let jr = special && funct == 0x08;
        let jalr = special && funct == 0x09;
        let jal = w >> 26 == 3;
        if jal || jalr {
            rets.push(exe.addr + 4 * i as u32 + 8);
        }
        if (jr || jalr)
            && let Some(r) = ws.get(i + 1).copied().and_then(load_dest)
        {
            regs.insert(r);
        }
    }
    (regs, rets)
}

fn module(exe: &Exe, twins: &Twins, roots: Vec<Root>) -> Module {
    let mut image = Vec::new();
    for _ in 0..=twins.regs.len() {
        image.extend_from_slice(&exe.text);
        image.extend_from_slice(&[0; 4]);
    }
    let size = image.len() as u64;
    Module {
        name: "ps-exe".into(),
        base: u64::from(exe.addr),
        image,
        sections: vec![Section {
            addr: u64::from(exe.addr),
            size,
            kind: SectionKind::Code,
        }],
        roots,
        pads: Vec::new(),
        entry_regs: Default::default(),
    }
}

/// The function pointers stored in the program's data: every aligned word
/// that is the address of a word-aligned instruction inside the text that
/// is `addiu $sp, $sp, -n` (a function's frame setup) or follows a `jr ra`
/// and its delay slot. A table of them (a vtable, a
/// callback list) is called through a computed `jalr` that discovery can
/// only follow when it knows the targets.
fn stored_functions(exe: &Exe) -> Vec<u32> {
    let ws = words(&exe.text);
    let mut out: BTreeSet<u32> = BTreeSet::new();
    for &w in &ws {
        let Some(i) = w
            .checked_sub(exe.addr)
            .filter(|d| d % 4 == 0 && *d < exe.text.len() as u32)
        else {
            continue;
        };
        let k = (i / 4) as usize;
        let at = ws[k];
        // addiu sp, sp, imm with imm negative, or the word after a
        // `jr ra` and its delay slot (a leaf function, or one that sets
        // up its frame later).
        if starts_function(&ws, k, at) {
            out.insert(w);
        }
    }
    // The same addresses built in code: `lui rt, hi` then `addiu`/`ori rt, rt, lo`
    // a few words later (a callback handed to a registering function).
    for (k, &w) in ws.iter().enumerate() {
        if w >> 26 != 0x0F {
            continue;
        }
        let rt = (w >> 16) & 31;
        for &n in ws.iter().skip(k + 1).take(6) {
            let (op, rs) = (n >> 26, (n >> 21) & 31);
            if (op == 0x09 || op == 0x0D) && rs == rt {
                let hi = (w & 0xFFFF) << 16;
                let lo = n & 0xFFFF;
                let a = if op == 0x09 {
                    hi.wrapping_add(i32::from(n as u16 as i16) as u32)
                } else {
                    hi | lo
                };
                if let Some(d) = a
                    .checked_sub(exe.addr)
                    .filter(|d| d % 4 == 0 && *d < exe.text.len() as u32)
                {
                    let j = (d / 4) as usize;
                    if starts_function(&ws, j, ws[j]) {
                        out.insert(a);
                    }
                }
            }
        }
    }
    // An address formed as the program's own high half plus an offset in
    // any register (`addiu a1, s0, 280h` with `s0` holding 80010000h).
    for &n in &ws {
        if matches!(n >> 26, 0x09 | 0x0D) {
            let a = (exe.addr & 0xFFFF_0000) | (n & 0xFFFF);
            if let Some(d) = a
                .checked_sub(exe.addr)
                .filter(|d| d % 4 == 0 && *d < exe.text.len() as u32)
            {
                let j = (d / 4) as usize;
                if starts_function(&ws, j, ws[j]) {
                    out.insert(a);
                }
            }
        }
    }
    out.into_iter().collect()
}

/// Whether the word at index `k` can be a function's first: a frame setup
/// (`addiu $sp, $sp, -n`), or the word after the end of the code before it:
/// a jump through a register (`jr`) or an unconditional branch and its
/// delay slot.
fn starts_function(ws: &[u32], k: usize, at: u32) -> bool {
    let ends = |w: u32| w & 0xFC1F_FFFF == 0x0000_0008 || w >> 16 == 0x1000;
    at & 0xFFFF_8000 == 0x27BD_8000 || (k >= 2 && ends(ws[k - 2]))
}

fn root(addr: u32, kind: RootKind) -> Root {
    Root {
        addr: u64::from(addr),
        kind,
        name: None,
    }
}

/// Lifts `exe` with twins at every address a computed jump can reach when
/// `bounded`, or with a twin root at every word of the text for each
/// register that has twins (the unbounded cost, for comparison).
#[must_use]
pub fn lift(exe: &Exe, bounded: bool) -> Lifted {
    lift_with_progress(exe, bounded, &mut |_, _| {})
}

/// As [`lift`], reporting each discovery pass with its one-based round.
/// Each round revisits existing entries as well as newly reached twins.
#[must_use]
pub fn lift_with_progress(exe: &Exe, bounded: bool, on: &mut dyn FnMut(usize, Progress)) -> Lifted {
    let regs = twin_regs(exe);
    let span = exe.text.len() as u32;
    let twins = Twins {
        regs,
        lo: exe.addr,
        span,
    };
    let fe = Ps1 {
        twins: twins.clone(),
    };
    let (slot_regs, rets) = computed_sites(exe);
    let mut roots = vec![root(exe.pc, RootKind::Entry)];
    for f in stored_functions(exe) {
        roots.push(root(f, RootKind::Pointer));
    }
    for &r in &rets {
        roots.push(root(r, RootKind::Pointer));
    }
    let mut targets: BTreeSet<u32> = rets.iter().copied().collect();
    let mut analysis: Analysis;
    let mut rounds = 0;
    loop {
        let mut rs = roots.clone();
        for &t in &targets {
            if bounded {
                for &r in &slot_regs {
                    if let Some(p) = twins.pc(t, r) {
                        rs.push(root(p, RootKind::Pointer));
                    }
                }
            } else {
                for &r in &twins.regs {
                    if let Some(p) = twins.pc(t, r) {
                        rs.push(root(p, RootKind::Pointer));
                    }
                }
            }
        }
        if !bounded {
            for i in 0..span / 4 {
                for &r in &twins.regs {
                    if let Some(p) = twins.pc(exe.addr + 4 * i, r) {
                        rs.push(root(p, RootKind::Pointer));
                    }
                }
            }
        }
        rounds += 1;
        analysis = discover_with(&fe, &module(exe, &twins, rs), &mut |event| {
            on(rounds, event)
        });
        let before = targets.len();
        for f in analysis.functions.values() {
            for ts in f.tables.values() {
                targets.extend(
                    ts.iter()
                        .map(|&t| t as u32)
                        .filter(|t| t.wrapping_sub(exe.addr) < span),
                );
            }
        }
        if targets.len() == before || rounds > 8 {
            break;
        }
    }
    emit(&fe, &twins, &analysis)
}

fn emit(fe: &Ps1, twins: &Twins, a: &Analysis) -> Lifted {
    let mut fns = Vec::new();
    let mut names = BTreeMap::new();
    for f in a.functions.values() {
        names.insert(f.entry, format!("ps1_{:08x}", f.entry));
    }
    let (mut plain, mut twin, mut failed) = (0, 0, 0);
    let mut failures = Vec::new();
    let mut data = 0;
    for f in a.functions.values() {
        let not_code = f.kind == EntryKind::AddressTaken
            && f.insts.values().any(|i| matches!(i, Insn::Failed(_)));
        if not_code {
            data += 1;
            continue;
        }
        for (&pc, i) in &f.insts {
            match i {
                Insn::Lifted(_) if twins.resolve(pc as u32).1.is_some() => twin += 1,
                Insn::Lifted(_) => plain += 1,
                Insn::Failed(e) => {
                    failed += 1;
                    failures.push((pc, format!("in function {:#x}: {}", f.entry, e.message)));
                }
            }
        }
        let insts = f
            .insts
            .iter()
            .map(|(&pc, i)| {
                let e = match i {
                    Insn::Lifted(b) => relift_emit::Insn::Lifted { block: b, raw: 0 },
                    Insn::Failed(e) => relift_emit::Insn::Failed(e),
                };
                (pc, e)
            })
            .collect();
        let mut ef = relift_emit::Function {
            entry: f.entry,
            name: names[&f.entry].clone(),
            guest_name: None,
            span: 0,
            insts,
            tables: f.tables.clone(),
            pads: f.pads.clone(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
        };
        ef.span = Head::of(&ef).span;
        fns.push(ef);
    }
    let opts = Options {
        unit_name: "ps1".into(),
        unit_symbol: "rl_unit_ps1".into(),
        io_map: io_map(),
        regs_in_context: true,
        ..Options::default()
    };
    let output = relift_emit::emit(fe, &fns, &[], &opts);
    let c_bytes = output
        .files
        .iter()
        .filter(|f| f.name != relift_emit::PRELUDE_NAME)
        .map(|f| f.text.len())
        .sum();
    Lifted {
        twins: twins.clone(),
        output,
        functions: fns.len(),
        plain,
        twin,
        failed,
        c_bytes,
        data_entries: data,
        failures,
    }
}
