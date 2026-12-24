//! An EE ELF as lifted C.
//!
//! The program is the ELF's loadable segments at their addresses. Discovery
//! runs over the frontend ([`Ee`]) from the entry point, the return address
//! of every `jal` and `jalr` (a return through the runtime lands there),
//! every word of the image that holds the address of an instruction of the
//! text (function pointers: handlers given to the kernel, constructor lists,
//! call tables) and the jump tables discovery resolves. A pointer root
//! whose code does not lift is data and is dropped.

use std::collections::{BTreeMap, BTreeSet};

use relift_analyze::{Analysis, EntryKind, Insn, discover};
use relift_emit::{Head, Options, Output};
use relift_guest::{Module, Root, RootKind, Section, SectionKind};

use crate::frontend::{Ee, io_map};

/// One loadable segment.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Segment {
    /// Its address.
    pub addr: u32,
    /// The bytes the file holds; the rest up to `mem_size` is zero.
    pub data: Vec<u8>,
    /// Its size in memory.
    pub mem_size: u32,
    /// Whether it is executable.
    pub exec: bool,
}

/// An EE ELF.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Elf {
    /// The entry point.
    pub entry: u32,
    /// The loadable segments.
    pub segments: Vec<Segment>,
    /// The text: the address and size of the `.text` section, or of the
    /// executable segments when the file names no sections.
    pub text: (u32, u32),
}

/// Why an ELF is not an EE ELF.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ElfError {
    /// No ELF magic, or not 32-bit little-endian MIPS.
    Magic,
    /// A header or a segment is cut short.
    Short,
    /// No executable segment.
    NoCode,
}

fn rd16(b: &[u8], o: usize) -> Result<u16, ElfError> {
    b.get(o..o + 2)
        .map(|x| u16::from_le_bytes([x[0], x[1]]))
        .ok_or(ElfError::Short)
}

fn rd32(b: &[u8], o: usize) -> Result<u32, ElfError> {
    b.get(o..o + 4)
        .map(|x| u32::from_le_bytes([x[0], x[1], x[2], x[3]]))
        .ok_or(ElfError::Short)
}

impl Elf {
    /// Reads an ELF32 little-endian MIPS executable: its entry, its
    /// `PT_LOAD` segments and the range of `.text`.
    ///
    /// # Errors
    ///
    /// The bytes are not such a file.
    pub fn parse(b: &[u8]) -> Result<Elf, ElfError> {
        if b.get(..6) != Some(b"\x7fELF\x01\x01") || rd16(b, 18)? != 8 {
            return Err(ElfError::Magic);
        }
        let entry = rd32(b, 24)?;
        let (phoff, shoff) = (rd32(b, 28)? as usize, rd32(b, 32)? as usize);
        let (phsz, phn) = (rd16(b, 42)? as usize, rd16(b, 44)? as usize);
        let (shsz, shn, shstr) = (
            rd16(b, 46)? as usize,
            rd16(b, 48)? as usize,
            rd16(b, 50)? as usize,
        );
        let mut segments = Vec::new();
        for i in 0..phn {
            let p = phoff + i * phsz;
            if rd32(b, p)? != 1 {
                continue;
            }
            let (off, addr) = (rd32(b, p + 4)? as usize, rd32(b, p + 8)?);
            let (fsz, msz, flags) = (
                rd32(b, p + 16)? as usize,
                rd32(b, p + 20)?,
                rd32(b, p + 24)?,
            );
            let data = b.get(off..off + fsz).ok_or(ElfError::Short)?.to_vec();
            segments.push(Segment {
                addr,
                data,
                mem_size: msz,
                exec: flags & 1 != 0,
            });
        }
        let mut text = None;
        if shoff != 0 && shn > shstr {
            let names = rd32(b, shoff + shstr * shsz + 16)? as usize;
            for i in 0..shn {
                let s = shoff + i * shsz;
                let n = names + rd32(b, s)? as usize;
                if b.get(n..n + 6) == Some(b".text\0") {
                    text = Some((rd32(b, s + 12)?, rd32(b, s + 20)?));
                }
            }
        }
        let text = match text {
            Some(t) => t,
            None => {
                let s = segments.iter().find(|s| s.exec).ok_or(ElfError::NoCode)?;
                (s.addr, s.data.len() as u32)
            }
        };
        Ok(Elf {
            entry,
            segments,
            text,
        })
    }

    fn in_text(&self, a: u32) -> bool {
        a & 3 == 0 && a.wrapping_sub(self.text.0) < self.text.1
    }

    fn words(&self) -> impl Iterator<Item = (u32, u32)> + '_ {
        self.segments.iter().flat_map(|s| {
            s.data
                .as_chunks::<4>()
                .0
                .iter()
                .enumerate()
                .map(move |(i, w)| (s.addr + 4 * i as u32, u32::from_le_bytes(*w)))
        })
    }
}

/// The result of lifting an ELF.
#[derive(Debug)]
pub struct Lifted {
    /// The emitted C.
    pub output: Output,
    /// The functions emitted.
    pub functions: usize,
    /// The instructions lifted.
    pub lifted: usize,
    /// The instructions that did not lift.
    pub failed: usize,
    /// Pointer roots dropped because their code does not lift.
    pub data_entries: usize,
    /// Where and why instructions failed to lift.
    pub failures: Vec<(u64, String)>,
}

fn root(addr: u32, kind: RootKind) -> Root {
    Root {
        addr: u64::from(addr),
        kind,
        name: None,
    }
}

/// The addresses the text builds with `lui` and a following `addiu`,
/// `daddiu` or `ori` of the same register (within the next 8 words) that
/// lie in the text: function pointers code passes (handlers, callbacks).
fn built_addresses(elf: &Elf, out: &mut BTreeSet<u32>) {
    let text: Vec<(u32, u32)> = elf.words().filter(|&(a, _)| elf.in_text(a)).collect();
    for (i, &(_, w)) in text.iter().enumerate() {
        if w >> 26 != 0x0F {
            continue;
        }
        let rt = (w >> 16) & 31;
        let hi = w << 16;
        for &(_, x) in text.iter().skip(i + 1).take(8) {
            let (op, rs, xt) = (x >> 26, (x >> 21) & 31, (x >> 16) & 31);
            if rs == rt && matches!(op, 0x09 | 0x19 | 0x0D) {
                let lo = x & 0xFFFF;
                let a = if op == 0x0D {
                    hi | lo
                } else {
                    hi.wrapping_add(lo as u16 as i16 as u32)
                };
                if elf.in_text(a) {
                    out.insert(a);
                }
            }
            if xt == rt && op != 0x2B && op != 0x3F && op != 0x2D {
                break;
            }
        }
    }
}

/// The roots of discovery besides the entry: return addresses of calls,
/// words that point into the text, and text addresses the code builds.
#[must_use]
pub fn pointer_roots(elf: &Elf) -> BTreeSet<u32> {
    let mut out = BTreeSet::new();
    built_addresses(elf, &mut out);
    for (a, w) in elf.words() {
        if elf.in_text(a) {
            let op = w >> 26;
            let jalr = op == 0 && w & 0x3F == 0x09 && (w >> 11) & 31 != 0;
            if op == 3 || jalr {
                out.insert(a + 8);
            }
        }
        if elf.in_text(w) {
            out.insert(w);
        }
    }
    out
}

fn module(elf: &Elf, roots: Vec<Root>) -> Module {
    let lo = elf.segments.iter().map(|s| s.addr).min().unwrap_or(0);
    let hi = elf
        .segments
        .iter()
        .map(|s| s.addr + s.data.len() as u32)
        .max()
        .unwrap_or(0);
    let mut image = vec![0u8; (hi - lo) as usize + 4];
    for s in &elf.segments {
        let o = (s.addr - lo) as usize;
        image[o..o + s.data.len()].copy_from_slice(&s.data);
    }
    Module {
        name: "ee-elf".into(),
        base: u64::from(lo),
        image,
        sections: vec![Section {
            addr: u64::from(elf.text.0),
            size: u64::from(elf.text.1),
            kind: SectionKind::Code,
        }],
        roots,
        pads: Vec::new(),
        entry_regs: Default::default(),
    }
}

/// Lifts `elf`.
#[must_use]
pub fn lift(elf: &Elf) -> Lifted {
    let fe = Ee;
    let mut targets = pointer_roots(elf);
    let mut analysis: Analysis;
    let mut rounds = 0;
    loop {
        let mut rs = vec![root(elf.entry, RootKind::Entry)];
        rs.extend(targets.iter().map(|&t| root(t, RootKind::Pointer)));
        analysis = discover(&fe, &module(elf, rs));
        let before = targets.len();
        for f in analysis.functions.values() {
            for ts in f.tables.values() {
                targets.extend(ts.iter().map(|&t| t as u32).filter(|&t| elf.in_text(t)));
            }
        }
        rounds += 1;
        if targets.len() == before || rounds > 8 {
            break;
        }
    }
    emit(&fe, &analysis)
}

fn emit(fe: &Ee, a: &Analysis) -> Lifted {
    let mut fns = Vec::new();
    let (mut lifted, mut failed, mut data) = (0, 0, 0);
    let mut failures = Vec::new();
    let names: BTreeMap<u64, String> = a
        .functions
        .values()
        .map(|f| (f.entry, format!("ee_{:08x}", f.entry)))
        .collect();
    for f in a.functions.values() {
        let not_code = f.kind == EntryKind::AddressTaken
            && f.insts.values().any(|i| matches!(i, Insn::Failed(_)));
        if not_code {
            data += 1;
            continue;
        }
        for (&pc, i) in &f.insts {
            match i {
                Insn::Lifted(_) => lifted += 1,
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
        unit_name: "ps2".into(),
        unit_symbol: "rl_unit_ps2".into(),
        io_map: io_map(),
        regs_in_context: true,
        ..Options::default()
    };
    let output = relift_emit::emit(fe, &fns, &[], &opts);
    Lifted {
        output,
        functions: fns.len(),
        lifted,
        failed,
        data_entries: data,
        failures,
    }
}
