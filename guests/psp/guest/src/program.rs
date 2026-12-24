//! A decrypted PSP ELF or PRX module as lifted C.
//!
//! The module is relocated through `relift-psp-formats`: a PRX at
//! [`PRX_BASE`], where the console loads a game's first module, and a
//! static executable at its own addresses. Discovery runs over the
//! frontend ([`Allegrex`]) from the module's entry (`module_start` or
//! `e_entry`), its exported functions, the return address of every `jal`
//! and `jalr`, every word of the image that holds the address of an
//! instruction of the code, the text addresses the code builds with `lui`
//! and a low half, and the jump tables discovery resolves. A pointer root
//! whose code does not lift is data and is dropped.
//!
//! Each import stub (two words the firmware's loader would patch) becomes
//! an HLE call site: the stub's index in the module's import table, which
//! is resolved against [`crate::hle`] here, when the module is lifted. An
//! import the runtime does not serve still gets a call, which stops with a
//! report naming its library and NID when it is reached.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::{self, Write as _};

use relift_analyze::{Analysis, EntryKind, Insn, discover};
use relift_emit::{File, Head, Options, Output};
use relift_guest::{Module, Root, RootKind, Section, SectionKind};
use relift_psp_formats::{Elf, Error as FormatError, Kind, Pbp};

use crate::frontend::{Allegrex, Stub, io_map};
use crate::hle;

/// The address a PRX is relocated to: the start of user memory, where the
/// console loads a game's first module.
pub const PRX_BASE: u32 = 0x0880_4000;

/// Why a file is not lifted: a stop report naming it.
#[derive(Debug, PartialEq, Eq)]
pub struct Stop {
    /// The file.
    pub file: String,
    /// What is wrong with it.
    pub error: FormatError,
}

impl fmt::Display for Stop {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "stop: {}: {}", self.file, self.error)
    }
}

impl std::error::Error for Stop {}

/// One import stub.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Import {
    /// The stub's address after relocation.
    pub addr: u32,
    /// The library.
    pub library: String,
    /// The NID.
    pub nid: u32,
    /// The runtime function, or `None` when the runtime does not serve it.
    pub known: Option<&'static hle::Known>,
}

/// A loaded module: its relocated image and what discovery starts from.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Program {
    /// The module's name from its module info.
    pub name: String,
    /// Whether it is a relocatable module.
    pub prx: bool,
    /// The address of `image[0]`.
    pub base: u32,
    /// The relocated image (zero-filled to the segments' memory size).
    pub image: Vec<u8>,
    /// The entry point after relocation.
    pub entry: u32,
    /// The code ranges after relocation (address, size).
    pub code: Vec<(u32, u32)>,
    /// The exported functions after relocation, by NID.
    pub exports: Vec<(u32, u32)>,
    /// The import stubs in table order.
    pub imports: Vec<Import>,
    /// The `gp` value from the module info, after relocation.
    pub gp: u32,
}

fn stop(file: &str) -> impl Fn(FormatError) -> Stop + '_ {
    move |error| Stop {
        file: file.to_owned(),
        error,
    }
}

impl Program {
    /// Loads the decrypted ELF or PRX module `bytes`, read from `file`, or
    /// the `DATA.PSP` of an `EBOOT.PBP`.
    ///
    /// # Errors
    ///
    /// A stop report naming `file`: an encrypted (`~PSP`) or wrapped
    /// (`~SCE`) executable, a PBP without `DATA.PSP`, or a file that is not
    /// a PSP module.
    pub fn load(file: &str, bytes: &[u8]) -> Result<Program, Stop> {
        let s = stop(file);
        let bytes = if bytes.starts_with(b"\0PBP") {
            let pbp = Pbp::parse(bytes).map_err(&s)?;
            pbp.check_plain().map_err(&s)?;
            let data = pbp.data_psp();
            if data.is_empty() {
                return Err(s(FormatError::Invalid("the PBP has no DATA.PSP")));
            }
            data
        } else {
            bytes
        };
        let elf = Elf::parse(bytes).map_err(&s)?;
        let prx = elf.kind == Kind::Prx;
        let delta = if prx { PRX_BASE } else { 0 };
        let rel = elf.apply(delta).map_err(&s)?;
        let info = elf.module_info().map_err(&s)?;
        let mut code: Vec<(u32, u32)> = Vec::new();
        for name in [".text", ".sceStub.text", ".init", ".fini"] {
            if let Some(sh) = elf.section(name).filter(|sh| sh.size != 0) {
                code.push((sh.addr.wrapping_add(delta), sh.size));
            }
        }
        if code.is_empty() {
            code.extend(
                elf.loads()
                    .filter(|p| p.flags & 1 != 0)
                    .map(|p| (p.vaddr.wrapping_add(delta), p.filesz)),
            );
        }
        if code.is_empty() {
            return Err(s(FormatError::Invalid("no executable segment")));
        }
        let mut exports = Vec::new();
        for e in elf.exports(&info).map_err(&s)? {
            exports.extend(e.funcs.iter().map(|f| (f.nid, f.value.wrapping_add(delta))));
        }
        let mut imports = Vec::new();
        for lib in elf.imports(&info).map_err(&s)? {
            for f in &lib.funcs {
                imports.push(Import {
                    addr: f.stub.wrapping_add(delta),
                    library: lib.library.clone(),
                    nid: f.nid,
                    known: hle::find(&lib.library, f.nid),
                });
            }
        }
        let mut p = Program {
            name: info.name.clone(),
            prx,
            base: rel.addr,
            image: rel.bytes,
            entry: elf.entry.wrapping_add(delta),
            code,
            exports,
            imports,
            gp: info.gp.wrapping_add(delta),
        };
        let stubs: Vec<(u32, u32)> = p.imports.iter().map(|i| (i.addr, 8)).collect();
        for st in stubs {
            if !p.in_code(st.0) {
                p.code.push(st);
            }
        }
        Ok(p)
    }

    fn in_code(&self, a: u32) -> bool {
        a & 3 == 0 && self.code.iter().any(|&(lo, n)| a.wrapping_sub(lo) < n)
    }

    fn words(&self) -> impl Iterator<Item = (u32, u32)> + '_ {
        self.image
            .as_chunks::<4>()
            .0
            .iter()
            .enumerate()
            .map(|(i, w)| (self.base + 4 * i as u32, u32::from_le_bytes(*w)))
    }

    fn is_stub(&self, a: u32) -> bool {
        self.imports.iter().any(|i| a.wrapping_sub(i.addr) < 8)
    }

    /// The frontend for this module: its stubs and import table.
    #[must_use]
    pub fn frontend(&self) -> Allegrex {
        let mut fe = Allegrex::default();
        for (n, i) in self.imports.iter().enumerate() {
            fe.stubs.insert(u64::from(i.addr), n as u32);
            fe.table.push(Stub {
                library: i.library.clone(),
                nid: i.nid,
                id: i.known.map_or(hle::UNKNOWN, |k| k.id),
            });
        }
        fe
    }
}

/// The result of lifting a module.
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
    /// The imports the runtime does not serve (library, NID).
    pub unknown_imports: Vec<(String, u32)>,
}

fn root(addr: u32, kind: RootKind) -> Root {
    Root {
        addr: u64::from(addr),
        kind,
        name: None,
    }
}

/// The addresses the code builds with `lui` and a following `addiu` or
/// `ori` of the same register (within the next 8 words) that lie in the
/// code: function pointers code passes (callbacks, thread entries).
fn built_addresses(p: &Program, out: &mut BTreeSet<u32>) {
    let text: Vec<(u32, u32)> = p.words().filter(|&(a, _)| p.in_code(a)).collect();
    for (i, &(_, w)) in text.iter().enumerate() {
        if w >> 26 != 0x0F {
            continue;
        }
        let rt = (w >> 16) & 31;
        let hi = w << 16;
        for &(_, x) in text.iter().skip(i + 1).take(8) {
            let (op, rs, xt) = (x >> 26, (x >> 21) & 31, (x >> 16) & 31);
            if rs == rt && matches!(op, 0x09 | 0x0D) {
                let lo = x & 0xFFFF;
                let a = if op == 0x0D {
                    hi | lo
                } else {
                    hi.wrapping_add(lo as u16 as i16 as u32)
                };
                if p.in_code(a) {
                    out.insert(a);
                }
            }
            if xt == rt && op != 0x2B {
                break;
            }
        }
    }
}

/// The roots of discovery besides the entry and the exports: return
/// addresses of calls, words that point into the code, text addresses the
/// code builds, and every import stub.
#[must_use]
pub fn pointer_roots(p: &Program) -> BTreeSet<u32> {
    let mut out = BTreeSet::new();
    built_addresses(p, &mut out);
    for (a, w) in p.words() {
        if p.in_code(a) && !p.is_stub(a) {
            let op = w >> 26;
            let jalr = op == 0 && w & 0x3F == 0x09 && (w >> 11) & 31 != 0;
            if op == 3 || jalr {
                out.insert(a + 8);
            }
        }
        if p.in_code(w) {
            out.insert(w);
        }
    }
    out.retain(|&a| !p.is_stub(a) || p.imports.iter().any(|i| i.addr == a));
    out
}

fn module(p: &Program, roots: Vec<Root>) -> Module {
    let mut image = p.image.clone();
    image.extend_from_slice(&[0; 4]);
    Module {
        name: p.name.clone(),
        base: u64::from(p.base),
        image,
        sections: p
            .code
            .iter()
            .map(|&(addr, size)| Section {
                addr: u64::from(addr),
                size: u64::from(size),
                kind: SectionKind::Code,
            })
            .collect(),
        roots,
        pads: Vec::new(),
        entry_regs: Default::default(),
    }
}

/// How many functions may hold the same instruction before it becomes an
/// entry of its own.
const SHARED: usize = 4;

/// Whether `w` is a branch or a jump, whose next word is its delay slot, as
/// the generated Allegrex decode table says.
fn has_slot(w: u32) -> bool {
    relift_cpu_mips::allegrex::decode::decode(w).is_some_and(|e| e.has_delay_slot())
}

/// The first instruction of each run of code that more than [`SHARED`]
/// functions hold, such as an epilogue many functions jump to: as roots,
/// they are lifted once and the jumps to them leave for their functions,
/// where each function would otherwise hold its own copy of all the code
/// the run reaches.
fn shared_runs(p: &Program, a: &Analysis) -> BTreeSet<u32> {
    let mut holders: BTreeMap<u64, usize> = BTreeMap::new();
    for f in a.functions.values() {
        for &pc in f.insts.keys() {
            *holders.entry(pc).or_default() += 1;
        }
    }
    let word = |a: u32| {
        let i = a.wrapping_sub(p.base) as usize;
        p.image
            .get(i..i + 4)
            .map_or(0, |b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    };
    holders
        .iter()
        .filter(|&(&pc, &n)| {
            let pc = pc as u32;
            n > SHARED
                && p.in_code(pc)
                && !p.is_stub(pc)
                && holders
                    .get(&u64::from(pc.wrapping_sub(4)))
                    .copied()
                    .unwrap_or(0)
                    < n
                && !has_slot(word(pc.wrapping_sub(4)))
        })
        .map(|(&pc, _)| pc as u32)
        .collect()
}

/// Lifts `p`.
#[must_use]
pub fn lift(p: &Program) -> Lifted {
    let fe = p.frontend();
    let mut targets = pointer_roots(p);
    targets.extend(p.imports.iter().map(|i| i.addr));
    let mut analysis: Analysis;
    let mut rounds = 0;
    loop {
        let mut rs = vec![root(p.entry, RootKind::Entry)];
        rs.extend(p.exports.iter().map(|&(_, a)| root(a, RootKind::Symbol)));
        rs.extend(targets.iter().map(|&t| root(t, RootKind::Pointer)));
        analysis = discover(&fe, &module(p, rs));
        let before = targets.len();
        for f in analysis.functions.values() {
            for ts in f.tables.values() {
                targets.extend(ts.iter().map(|&t| t as u32).filter(|&t| p.in_code(t)));
            }
        }
        targets.extend(shared_runs(p, &analysis));
        rounds += 1;
        if targets.len() == before || rounds > 8 {
            break;
        }
    }
    let mut l = emit(&fe, &analysis);
    l.output.files.push(import_table(p));
    l.unknown_imports = p
        .imports
        .iter()
        .filter(|i| i.known.is_none())
        .map(|i| (i.library.clone(), i.nid))
        .collect();
    l
}

/// The module's import table as C: one entry per stub with its address,
/// library, NID and the runtime's function identifier, for the loader that
/// binds the module and for reports.
fn import_table(p: &Program) -> File {
    let mut s =
        String::from("#include <relift/psp/hle.h>\n\nconst rl_psp_import rl_psp_imports[] = {\n");
    for i in &p.imports {
        let _ = writeln!(
            s,
            "    {{0x{:08x}u, \"{}\", 0x{:08x}u, {}}},",
            i.addr,
            i.library,
            i.nid,
            i.known.map_or(hle::UNKNOWN, |k| k.id)
        );
    }
    if p.imports.is_empty() {
        s.push_str("    {0, \"\", 0, RL_PSP_HLE_UNKNOWN},\n");
    }
    let _ = write!(
        s,
        "}};\nconst uint32_t rl_psp_import_count = {}u;\n",
        p.imports.len()
    );
    File {
        name: "psp_imports.c".into(),
        text: s,
        fns: Vec::new(),
    }
}

fn emit(fe: &Allegrex, a: &Analysis) -> Lifted {
    let mut fns = Vec::new();
    let (mut lifted, mut failed, mut data) = (0, 0, 0);
    let mut failures = Vec::new();
    let names: BTreeMap<u64, String> = a
        .functions
        .values()
        .map(|f| (f.entry, format!("psp_{:08x}", f.entry)))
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
        unit_name: "psp".into(),
        unit_symbol: "rl_unit_psp".into(),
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
        unknown_imports: Vec::new(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn branches_and_jumps_have_delay_slots_and_other_words_do_not() {
        for w in [
            0x03E0_0008,
            0x1000_FFFC,
            0x0C20_1010,
            0x0411_0002,
            0x0000_F809,
        ] {
            assert!(has_slot(w), "{w:#010x}");
        }
        for w in [0x27BD_FFF0, 0x8FBF_0000, 0x0000_0000, 0x0000_000C] {
            assert!(!has_slot(w), "{w:#010x}");
        }
    }

    #[test]
    fn every_branch_form_of_the_decode_table_has_a_slot_and_no_other_form_does() {
        let forms = relift_cpu_mips::allegrex::decode::forms();
        let branches = forms.iter().filter(|f| f.3 == "branch").count();
        assert!(branches > 0);
        for &(enc, mask, value, class) in forms {
            for free in [0, !mask] {
                let w = value | (free & !mask);
                if relift_cpu_mips::allegrex::decode::decode(w) == Some(enc) {
                    assert_eq!(has_slot(w), class == "branch", "{} {w:#010x}", enc.name());
                }
            }
        }
    }

    #[test]
    fn an_encrypted_executable_is_a_stop_report_naming_the_file() {
        let mut bytes = b"~PSP".to_vec();
        bytes.resize(0x150, 0);
        let e = Program::load("PSP_GAME/SYSDIR/EBOOT.BIN", &bytes).expect_err("refused");
        assert_eq!(e.error, FormatError::Encrypted);
        let text = e.to_string();
        assert!(text.contains("PSP_GAME/SYSDIR/EBOOT.BIN"), "{text}");
        assert!(text.contains("~PSP"), "{text}");
    }

    #[test]
    fn a_wrapped_executable_is_a_stop_report_too() {
        let mut bytes = b"~SCE".to_vec();
        bytes.resize(0x150, 0);
        let e = Program::load("EBOOT.PBP", &bytes).expect_err("refused");
        assert_eq!(e.error, FormatError::SceWrapper);
        assert!(e.to_string().starts_with("stop: EBOOT.PBP: "));
    }

    fn pbp(data: &[u8]) -> Vec<u8> {
        let mut b = b"\0PBP".to_vec();
        b.extend_from_slice(&0x0001_0000u32.to_le_bytes());
        for i in 0..8u32 {
            let off = 0x28 + if i < 7 { 0 } else { data.len() as u32 };
            b.extend_from_slice(&off.to_le_bytes());
        }
        b.extend_from_slice(data);
        b
    }

    #[test]
    fn a_pbp_with_an_encrypted_data_psp_is_a_stop_report() {
        let mut data = b"~PSP".to_vec();
        data.resize(0x150, 0);
        let e = Program::load("EBOOT.PBP", &pbp(&data)).expect_err("refused");
        assert_eq!(e.error, FormatError::Encrypted);
    }

    #[test]
    fn a_pbp_without_data_psp_is_a_stop_report() {
        let e = Program::load("EBOOT.PBP", &pbp(&[])).expect_err("refused");
        assert!(e.to_string().contains("DATA.PSP"), "{e}");
    }
}
