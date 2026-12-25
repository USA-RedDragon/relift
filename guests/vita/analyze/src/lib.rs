//! Function discovery for PS Vita modules (ARMv7: ARM and Thumb-2).
//!
//! The analysis is `relift-cpu-arm32-analyze` on the ARMv7 profile
//! ([`Profile::V7`]) over one decrypted module, mapped by
//! `relift-vita-formats` with its SCE relocations applied: the first
//! loadable segment at [`BASE`] and each later one at the next
//! [`SEGMENT_ALIGN`] boundary past the one before (a fixed-address
//! `ET_SCE_EXEC` keeps its own addresses).
//!
//! Roots: `module_start` and `module_stop` from the module info (offsets
//! from the first segment, bit 0 the Thumb bit, `0xFFFFFFFF` for none), and every function of
//! every export library, which holds `module_exit` and the other entries
//! the main export library names by NID. Seeds:
//! every SCE relocation target that lands in an executable segment (code
//! addresses the program stores as data, and `MOVW`/`MOVT` pairs the loader
//! patches), the code addresses `MOVW`/`MOVT` pairs in discovered code
//! build, and every aligned data word that names code ([`OPTIONS`]). Bit 0
//! of an address is the Thumb bit. Calls, jumps and `BX`/`BLX`
//! interworking, IT blocks, `TBB`/`TBH` tables bounded by the compare
//! before them and Thumb literal pools come from the shared analysis.
//!
//! Each function an import library names has a stub in the module's code,
//! which the loader overwrites with a jump to the exporting module. A stub
//! is no code to lift: discovery takes a call or jump to it as a call that
//! returns under the procedure call standard, and the guest binds it to
//! the import's library and function NID ([`Stub`]).

use std::collections::{BTreeMap, BTreeSet};
use std::time::{Duration, Instant};

use relift_vita_formats::elf::{PT_SCE_RELA, VitaElf};
use relift_vita_formats::reloc::{self, NO_SEGMENT};
use relift_vita_formats::{Kind as ElfKind, Module as ModuleTables};

pub use relift_cpu_arm32_analyze::{
    BiosCall, Config, Dma, Edge, EdgeKind, Function, Kind, Loc, Options, Origin, Platform, Profile,
    Report, Table, Unresolved, UnresolvedKind, discover,
};

pub mod synth;

/// The rules every run uses.
pub const OPTIONS: Options = Options {
    arm_pointers: true,
    scan_words: true,
    switches: true,
    image_calls: true,
    reachable_locals: true,
};

/// Where the first segment of a relocatable module is mapped: the start
/// of the user main memory range an application's segments are loaded at.
/// Inferred, not measured: public Vita memory map documentation and the
/// addresses a VitaSDK-built application runs at (`0x81000000`, the place
/// the `relift-vita-formats` relocation tests use).
pub const BASE: u32 = 0x8100_0000;

/// The alignment of each later segment's address: one 4 KiB page. Inferred
/// from the page size of the ARMv7 MMU; the console's loader may leave
/// larger gaps, which no relocated address depends on.
pub const SEGMENT_ALIGN: u32 = 0x1000;

/// The bytes of one import stub: the three instructions the loader
/// writes (`MOVW r12`, `MOVT r12`, `BX r12`), after the vita-toolchain stub
/// layout.
pub const STUB_SIZE: u32 = 12;

/// `p_flags` bit of an executable segment.
const PF_X: u32 = 1;

/// One loadable segment at its run address.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Seg {
    /// The address.
    pub base: u32,
    /// The file bytes after relocation.
    pub bytes: Vec<u8>,
    /// The size in memory: the file bytes, then zeros.
    pub memsz: u32,
    /// Whether the segment is executable.
    pub exec: bool,
}

impl Seg {
    fn holds(&self, addr: u32) -> bool {
        addr.wrapping_sub(self.base) < self.bytes.len() as u32
    }

    fn holds_mem(&self, addr: u32) -> bool {
        addr.wrapping_sub(self.base) < self.memsz
    }
}

/// An import stub: the function an import library names by NID.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Stub {
    /// The stub's address (ARM state).
    pub addr: u32,
    /// The library NID.
    pub library_nid: u32,
    /// The function NID.
    pub nid: u32,
    /// The library name the import table gives.
    pub library: String,
}

/// Why a module cannot be read.
pub type Error = relift_vita_formats::Error;

/// A module mapped for discovery.
#[derive(Clone, Debug)]
pub struct Module {
    /// The loadable segments, in header order.
    pub segments: Vec<Seg>,
    /// The module info with its export and import tables.
    pub tables: ModuleTables,
    /// The roots: module entry points and exported functions.
    pub roots: BTreeSet<Loc>,
    /// Code addresses the relocations give.
    pub relocated: BTreeSet<Loc>,
    /// The import stubs by address.
    pub stubs: BTreeMap<u32, Stub>,
}

/// The analysis of a module.
#[derive(Clone, Debug)]
pub struct Analysis {
    /// How long the run took.
    pub elapsed: Duration,
    /// What it found.
    pub report: Report,
}

impl Analysis {
    /// The computed transfers discovery could not resolve.
    #[must_use]
    pub fn unresolved(&self) -> &[Unresolved] {
        &self.report.unresolved
    }
}

/// Discovery rounds: the first, and the ones `MOVW`/`MOVT` pairs found in
/// code add.
const MAX_ROUNDS: usize = 4;

/// The segment bases of `elf`: its own addresses for a fixed-address
/// executable, else [`BASE`] and the next [`SEGMENT_ALIGN`] boundaries.
#[must_use]
pub fn bases(elf: &VitaElf<'_>) -> Vec<u32> {
    if elf.kind == ElfKind::Exec {
        return elf.loads().map(|p| p.vaddr).collect();
    }
    let mut at = BASE;
    elf.loads()
        .map(|p| {
            let base = at;
            at = base.wrapping_add(p.memsz).wrapping_add(SEGMENT_ALIGN - 1) & !(SEGMENT_ALIGN - 1);
            base
        })
        .collect()
}

fn code_loc(segs: &[Seg], v: u32) -> Option<Loc> {
    let thumb = v & 1 != 0;
    let addr = v & !1;
    (segs.iter().any(|s| s.exec && s.holds(addr)) && (thumb || addr & 3 == 0))
        .then_some(Loc::rom(addr, thumb))
}

impl Module {
    /// Reads and maps a decrypted module (ELF, or a SELF around one).
    ///
    /// # Errors
    ///
    /// The file does not parse, a relocation does not apply, or the module
    /// info or its tables lie outside the image.
    pub fn from_elf(file: &[u8]) -> Result<Module, Error> {
        let elf = VitaElf::parse(file)?;
        let bases = bases(&elf);
        let image = relift_vita_formats::load(&elf, &bases)?;
        let tables = ModuleTables::read(&elf, &image, &bases)?;
        let segments: Vec<Seg> = elf
            .loads()
            .zip(&image.segments)
            .map(|(p, m)| Seg {
                base: m.base,
                bytes: m.data[..p.filesz as usize].to_vec(),
                memsz: p.memsz,
                exec: p.flags & PF_X != 0,
            })
            .collect();
        let mut stubs = BTreeMap::new();
        for i in &tables.imports {
            for f in &i.funcs {
                stubs.insert(
                    f.address,
                    Stub {
                        addr: f.address,
                        library_nid: i.library_nid,
                        nid: f.nid,
                        library: i.library.clone(),
                    },
                );
            }
        }
        let mut roots = BTreeSet::new();
        let text = segments.first().map_or(0, |s| s.base);
        for off in [tables.info.module_start, tables.info.module_stop] {
            if off != u32::MAX {
                roots.extend(code_loc(&segments, text.wrapping_add(off)));
            }
        }
        for e in &tables.exports {
            for f in &e.funcs {
                roots.extend(code_loc(&segments, f.address));
            }
        }
        let mut relocated = BTreeSet::new();
        for ph in elf.phdrs.iter().filter(|p| p.kind == PT_SCE_RELA) {
            for r in reloc::parse(elf.segment_data(ph))? {
                let target = if r.symseg == NO_SEGMENT {
                    r.addend
                } else {
                    bases
                        .get(usize::from(r.symseg))
                        .map_or(r.addend, |b| b.wrapping_add(r.addend))
                };
                relocated.extend(code_loc(&segments, target));
            }
        }
        let stub_at = |l: &Loc| stub_range(&stubs, l.addr).is_some();
        roots.retain(|l| !stub_at(l));
        relocated.retain(|l| !stub_at(l) && !roots.contains(l));
        Ok(Module {
            segments,
            tables,
            roots,
            relocated,
            stubs,
        })
    }

    /// The platform discovery runs on.
    #[must_use]
    pub fn platform(&self) -> Vita<'_> {
        Vita { module: self }
    }

    /// Runs discovery.
    #[must_use]
    pub fn analyze(&self) -> Analysis {
        let start = Instant::now();
        let p = self.platform();
        let mut seeds: BTreeSet<Loc> = self.relocated.clone();
        let mut report = Report::default();
        for _ in 0..MAX_ROUNDS {
            let config = Config {
                options: OPTIONS,
                roots: self.roots.iter().copied().collect(),
                seeds: seeds.iter().copied().collect(),
                ..Config::default()
            };
            report = discover(&p, &config);
            let before = seeds.len();
            seeds.extend(
                self.movw_movt_targets(&report)
                    .into_iter()
                    .filter(|l| !report.functions.contains_key(l) && !self.roots.contains(l)),
            );
            if seeds.len() == before {
                break;
            }
        }
        Analysis {
            elapsed: start.elapsed(),
            report,
        }
    }

    /// The bytes of `addr..addr + n`, when one segment holds them.
    #[must_use]
    pub fn bytes(&self, addr: u32, n: u32) -> Option<&[u8]> {
        self.segments.iter().find_map(|s| {
            let off = addr.checked_sub(s.base)? as usize;
            s.bytes.get(off..off.checked_add(n as usize)?)
        })
    }

    /// Whether `addr` is in an executable segment.
    #[must_use]
    pub fn in_code(&self, addr: u32) -> bool {
        self.segments.iter().any(|s| s.exec && s.holds(addr))
    }

    /// The stub whose bytes hold `addr`.
    #[must_use]
    pub fn stub_at(&self, addr: u32) -> Option<&Stub> {
        stub_range(&self.stubs, addr)
    }

    fn half(&self, addr: u32) -> Option<u32> {
        let b = self.bytes(addr, 2)?;
        Some(u32::from(u16::from_le_bytes([b[0], b[1]])))
    }

    /// The code addresses that a Thumb `MOVW` and the `MOVT` right after it
    /// to the same register build, in discovered code: function pointers
    /// a fixed-address module takes without a relocation.
    fn movw_movt_targets(&self, report: &Report) -> BTreeSet<Loc> {
        let mut out = BTreeSet::new();
        for f in report.functions.values() {
            for &l in f.instructions.keys() {
                if !l.thumb || l.copy.is_some() {
                    continue;
                }
                let (Some(a1), Some(a2), Some(b1), Some(b2)) = (
                    self.half(l.addr),
                    self.half(l.addr + 2),
                    self.half(l.addr + 4),
                    self.half(l.addr + 6),
                ) else {
                    continue;
                };
                let (Some((rd, lo, false)), Some((rt, hi, true))) =
                    (thumb_mov16(a1, a2), thumb_mov16(b1, b2))
                else {
                    continue;
                };
                if rd == rt {
                    out.extend(code_loc(&self.segments, hi << 16 | lo));
                }
            }
        }
        out.retain(|l| self.stub_at(l.addr).is_none());
        out
    }
}

/// The register, 16-bit immediate and kind (`true`: `MOVT`) of the Thumb
/// `MOVW`/`MOVT` (T3/T1) whose halfwords are `h1`, `h2`.
fn thumb_mov16(h1: u32, h2: u32) -> Option<(u32, u32, bool)> {
    let top = match h1 & 0xFBF0 {
        0xF240 => false,
        0xF2C0 => true,
        _ => return None,
    };
    if h2 & 0x8000 != 0 {
        return None;
    }
    let imm = (h1 & 0xF) << 12 | (h1 >> 10 & 1) << 11 | (h2 >> 12 & 7) << 8 | (h2 & 0xFF);
    Some((h2 >> 8 & 0xF, imm, top))
}

fn stub_range(stubs: &BTreeMap<u32, Stub>, addr: u32) -> Option<&Stub> {
    let (&at, s) = stubs.range(..=addr).next_back()?;
    let end = stubs
        .range(at.wrapping_add(1)..)
        .next()
        .map_or(at.wrapping_add(STUB_SIZE), |(&n, _)| {
            n.min(at.wrapping_add(STUB_SIZE))
        });
    (addr < end).then_some(s)
}

/// The address space of one module as discovery sees it: its segments are
/// the image, the executable ones hold code but for the import stubs, which
/// are the code of other modules, and the BSS past each segment's file
/// bytes is RAM.
pub struct Vita<'a> {
    module: &'a Module,
}

impl Platform for Vita<'_> {
    fn profile(&self) -> Profile {
        Profile::V7
    }

    fn kind(&self, addr: u32) -> Kind {
        if self.module.stub_at(addr).is_some() {
            return Kind::Other;
        }
        if self.image(addr, 1).is_some() {
            return Kind::Image;
        }
        if self.module.segments.iter().any(|s| s.holds_mem(addr)) {
            return Kind::Ram;
        }
        Kind::Other
    }

    fn image(&self, addr: u32, n: u32) -> Option<&[u8]> {
        if self.module.stub_at(addr).is_some() {
            return None;
        }
        self.module.bytes(addr, n)
    }

    fn code_addr(&self, addr: u32) -> bool {
        self.module.in_code(addr) && self.module.stub_at(addr).is_none()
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
        self.module
            .segments
            .iter()
            .map(|s| (s.base, s.bytes.as_slice()))
            .collect()
    }

    /// An import stub is code of another module: a call there returns.
    fn external(&self, addr: u32) -> bool {
        self.module.stub_at(addr).is_some()
    }

    /// Data segments are writable.
    fn image_writable(&self) -> bool {
        true
    }
}
