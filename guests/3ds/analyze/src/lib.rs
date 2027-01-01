//! Function discovery for Nintendo 3DS ARM11 programs.
//!
//! The analysis is `relift-cpu-arm32-analyze` on the ARMv6K profile
//! ([`Profile::V6k`]) over the address space an application sees
//! ([`Ctr`]): its code set (text, rodata, data with BSS) where the loader
//! put it, at `0x00100000` for a 3DSX and at the extended header's
//! addresses for a CXI, and around it the memory Horizon maps for it, which
//! holds no code discovery can read.
//!
//! One run covers the main executable ([`Unit`]). Its roots are the entry
//! and, for a 3DSX, every relocation whose target lies in the text: the
//! loader's relocation tables name each absolute word the program holds
//! (function pointer tables, literal pool words that take an address,
//! constructor lists) and each relative one (unwind index entries), so
//! these are seeds whose own runs must pass the checks of a code address
//! taken. Every image word is a candidate too ([`OPTIONS`]), which is how
//! a CXI, whose code carries no relocations, finds its tables. The state
//! of a target comes from bit 0 of the word and from the `BX`/`BLX` that
//! reaches it.
//!
//! SVCs are Horizon kernel calls with the number in the low byte of the
//! instruction, ARM and Thumb alike ([`Ctr::swi_number`]); `ExitProcess`
//! and `ExitThread` do not return.
//!
//! CRO modules (`ldr:ro`) are later units of their own, analyzed over the
//! main executable as overlays are on the DS: [`UnitId::Cro`] names them,
//! and [`Platform::external`] is where their ranges will go.

use std::collections::BTreeSet;
use std::time::{Duration, Instant};

use relift_3ds_formats::exheader::{CodeSet, ExHeader};
use relift_3ds_formats::x3dsx::{self, Segment, X3dsx};
pub use relift_cpu_arm32_analyze::{
    BiosCall, Config, CopyKind, Dma, Edge, EdgeKind, Function, Kind, Loc, Options, Origin,
    Platform, Profile, RamCopy, RegionCoverage, Report, Swi, Table, Unresolved, UnresolvedKind,
    discover,
};

/// The rules every run uses.
pub const OPTIONS: Options = Options {
    arm_pointers: true,
    scan_words: true,
    switches: true,
    image_calls: true,
    reachable_locals: true,
};

/// The start of the heap `svcControlMemory` maps for an application.
pub const HEAP: u32 = 0x0800_0000;
/// The end of the stack region: the main thread's stack ends here.
pub const STACK_END: u32 = 0x1000_0000;
/// The linear heap of older system versions.
pub const LINEAR_OLD: u32 = 0x1400_0000;
/// The end of the older linear heap.
pub const LINEAR_OLD_END: u32 = 0x1C00_0000;
/// The configuration memory page.
pub const CONFIG: u32 = 0x1FF8_0000;
/// The shared page.
pub const SHARED_PAGE: u32 = 0x1FF8_1000;
/// The first thread local storage block; each thread has 0x200 bytes.
pub const TLS: u32 = 0x1FF8_2000;
/// The end of the TLS blocks.
pub const TLS_END: u32 = 0x1FF9_0000;
/// The linear heap of newer system versions.
pub const LINEAR: u32 = 0x3000_0000;
/// The end of the newer linear heap.
pub const LINEAR_END: u32 = 0x4000_0000;

/// `svcExitProcess`.
pub const SVC_EXIT_PROCESS: u8 = 0x03;
/// `svcExitThread`.
pub const SVC_EXIT_THREAD: u8 = 0x09;

/// Which unit of a program a run analyzes.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum UnitId {
    /// The main executable.
    Exe,
    /// A CRO module, by its index among the program's modules (a later
    /// chunk).
    Cro(u32),
}

impl UnitId {
    /// A short name: `exe` or `cro<i>`.
    #[must_use]
    pub fn name(self) -> String {
        match self {
            UnitId::Exe => "exe".to_owned(),
            UnitId::Cro(i) => format!("cro{i}"),
        }
    }
}

/// One segment of a code set at its run address.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Seg {
    /// The address.
    pub base: u32,
    /// The bytes that hold data (BSS excluded).
    pub bytes: Vec<u8>,
}

impl Seg {
    /// The first address past the segment's bytes.
    #[must_use]
    pub fn end(&self) -> u32 {
        self.base.wrapping_add(self.bytes.len() as u32)
    }

    fn holds(&self, addr: u32) -> bool {
        addr.wrapping_sub(self.base) < self.bytes.len() as u32
    }
}

/// One unit: its segments, its entry and the seeds its loader names.
#[derive(Clone, Debug)]
pub struct Unit {
    /// Which unit.
    pub id: UnitId,
    /// The text.
    pub text: Seg,
    /// The read-only data.
    pub rodata: Seg,
    /// The data, without the BSS.
    pub data: Seg,
    /// The BSS size, after the data.
    pub bss: u32,
    /// The entries: the ARM entry of the executable.
    pub roots: Vec<Loc>,
    /// The code addresses the relocations give, with bit 0 as the state.
    pub relocated: BTreeSet<Loc>,
}

impl Unit {
    /// The unit's address range, BSS included.
    #[must_use]
    pub fn range(&self) -> (u32, u32) {
        (self.text.base, self.data.end().wrapping_add(self.bss))
    }

    /// The bytes of `addr..addr + n`, when one segment holds them all.
    #[must_use]
    pub fn bytes(&self, addr: u32, n: u32) -> Option<&[u8]> {
        [&self.text, &self.rodata, &self.data]
            .into_iter()
            .find_map(|s| {
                let off = addr.checked_sub(s.base)? as usize;
                s.bytes.get(off..off.checked_add(n as usize)?)
            })
    }

    /// Whether `addr` is in the text.
    #[must_use]
    pub fn in_text(&self, addr: u32) -> bool {
        self.text.holds(addr)
    }
}

/// Why a program cannot be read.
pub type Error = relift_3ds_formats::Error;

/// The units of a program.
#[derive(Clone, Debug)]
pub struct Program {
    /// The main executable, then its CRO modules (none yet).
    pub units: Vec<Unit>,
}

/// The analysis of one unit.
#[derive(Clone, Debug)]
pub struct UnitReport {
    /// Which unit.
    pub id: UnitId,
    /// The unit's range.
    pub range: (u32, u32),
    /// How long the run took.
    pub elapsed: Duration,
    /// What it found.
    pub report: Report,
}

/// Discovery rounds: the first, and the ones the tail-call targets it
/// finds add.
const MAX_ROUNDS: usize = 3;

fn word_at(u: &Unit, addr: u32) -> Option<u32> {
    let b = u.bytes(addr, 4)?;
    Some(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
}

fn half_at(u: &Unit, addr: u32) -> Option<u16> {
    let b = u.bytes(addr, 2)?;
    Some(u16::from_le_bytes([b[0], b[1]]))
}

/// Whether ARM `w` saves LR on the stack (`PUSH {..,LR}`,
/// `STR LR,[SP,#-4]!`).
fn arm_saves_lr(w: u32) -> bool {
    w & 0xFFFF_4000 == 0xE92D_4000 || w == 0xE52D_E004
}

/// Whether ARM `w` gives LR back its caller's value or moves SP before a
/// jump: `POP {..,LR}` without PC, `LDR LR,[SP],#4`, or any write of SP.
fn arm_leaves_frame(w: u32) -> bool {
    w & 0xFFFF_C000 == 0xE8BD_4000
        || w == 0xE49D_E004
        || (w >> 26 & 3 == 0b01 && w & (1 << 20) != 0 && (w >> 12) & 0xF == 13)
        || (w >> 26 & 3 == 0 && (w >> 12) & 0xF == 13 && (w >> 16) & 0xF != 13)
}

/// Whether ARM `w` ends the code before it: a return (`BX LR`,
/// `MOV PC,LR`, `POP {..,PC}`, `LDR PC,[SP],#4`) or an unconditional `B`.
fn arm_ends(w: u32) -> bool {
    w == 0xE12F_FF1E
        || w == 0xE1A0_F00E
        || w & 0xFFFF_8000 == 0xE8BD_8000
        || w == 0xE49D_F004
        || w & 0xFF00_0000 == 0xEA00_0000
}

/// Whether ARM code at `t` starts a function: it saves LR, or the word
/// before it is no instruction that falls into it (data, a return, a jump,
/// or a word discovery never reached as code).
fn starts_code(u: &Unit, report: &Report, t: Loc) -> bool {
    let prev = Loc {
        addr: t.addr.wrapping_sub(4),
        ..t
    };
    word_at(u, t.addr).is_some_and(arm_saves_lr)
        || !report
            .functions
            .values()
            .any(|f| f.instructions.contains_key(&prev))
        || word_at(u, prev.addr).is_some_and(arm_ends)
}

/// The direct unconditional jump at `l` and its target.
fn jump_target(u: &Unit, l: Loc) -> Option<Loc> {
    if l.thumb {
        let h = half_at(u, l.addr)?;
        if h & 0xF800 != 0xE000 {
            return None;
        }
        let off = (i32::from(h & 0x7FF) << 21) >> 20;
        Some(Loc::rom(
            l.addr.wrapping_add(4).wrapping_add(off as u32),
            true,
        ))
    } else {
        let w = word_at(u, l.addr)?;
        if w & 0xFF00_0000 != 0xEA00_0000 {
            return None;
        }
        let off = ((w & 0x00FF_FFFF) << 8) as i32 >> 6;
        Some(Loc::rom(
            l.addr.wrapping_add(8).wrapping_add(off as u32),
            false,
        ))
    }
}

/// The tail calls `report` lifted as jumps inside a function: ARM `B`s
/// whose function has given its frame back (the instruction before
/// restores LR or moves SP), and `B`s out of the code from the entry up to
/// them when that code saves no LR (a stub or a frameless wrapper), to code
/// that starts a function ([`starts_code`]).
/// Compilers reach such functions by a tail call alone, which discovery
/// lifts as part of the caller; as roots they become entries of their own.
fn tail_targets(u: &Unit, report: &Report) -> BTreeSet<Loc> {
    let mut out = BTreeSet::new();
    for (entry, f) in &report.functions {
        if entry.thumb || entry.copy.is_some() {
            continue;
        }
        for &l in f.instructions.keys() {
            if l.thumb || l.copy.is_some() {
                continue;
            }
            let Some(t) = jump_target(u, l) else {
                continue;
            };
            if !u.in_text(t.addr) || report.functions.contains_key(&t) {
                continue;
            }
            let after_frame = word_at(u, l.addr.wrapping_sub(4)).is_some_and(arm_leaves_frame)
                && f.instructions.contains_key(&Loc {
                    addr: l.addr - 4,
                    ..l
                });
            let frameless = !f.instructions.keys().any(|i| {
                !i.thumb
                    && (entry.addr..l.addr).contains(&i.addr)
                    && word_at(u, i.addr).is_some_and(arm_saves_lr)
            });
            let outside = !(entry.addr..=l.addr).contains(&t.addr);
            if (after_frame || (frameless && outside)) && starts_code(u, report, t) {
                out.insert(t);
            }
        }
    }
    out
}

fn code_target(text: &Seg, v: u32) -> Option<Loc> {
    let thumb = v & 1 != 0;
    let addr = v & !1;
    (text.holds(addr) && (thumb || addr & 3 == 0)).then_some(Loc::rom(addr, thumb))
}

impl Program {
    /// The program of a 3DSX file: its image as the loader lays it out at
    /// `0x00100000`, with every relocation target in the text as a seed.
    ///
    /// # Errors
    ///
    /// The file does not parse or a relocation reaches outside the image.
    pub fn from_3dsx(file: &[u8]) -> Result<Program, Error> {
        let x = X3dsx::parse(file)?;
        let img = x.load()?;
        let h = x.header();
        let seg = |off: u32, len: u32| Seg {
            base: img.base + off,
            bytes: img.bytes[off as usize..(off + len) as usize].to_vec(),
        };
        let text = seg(0, h.code_size);
        let rodata = seg(img.rodata_offset, h.rodata_size);
        let data = seg(img.data_offset, h.data_size - h.bss_size);
        let starts = [0, img.rodata_offset, img.data_offset];
        let mut relocated = BTreeSet::new();
        for (i, s) in [Segment::Code, Segment::Rodata, Segment::Data]
            .into_iter()
            .enumerate()
        {
            for relative in [false, true] {
                let mut pos = starts[i];
                for run in x.runs(s, relative)? {
                    pos += u32::from(run.skip) * 4;
                    for _ in 0..run.patch {
                        let o = pos as usize;
                        let Some(w) = img.bytes.get(o..o + 4) else {
                            break;
                        };
                        let w = u32::from_le_bytes([w[0], w[1], w[2], w[3]]);
                        let target = if relative {
                            img.base.wrapping_add(w.wrapping_add(pos))
                        } else {
                            w
                        };
                        relocated.extend(code_target(&text, target));
                        pos += 4;
                    }
                }
            }
        }
        Ok(Program {
            units: vec![Unit {
                id: UnitId::Exe,
                roots: vec![Loc::rom(img.entry(), false)],
                text,
                rodata,
                data,
                bss: h.bss_size,
                relocated,
            }],
        })
    }

    /// The program of a CXI's decompressed `.code` and its extended
    /// header: text, rodata and data follow each other in `.code`, each
    /// padded to whole pages, and run at the code set's addresses.
    ///
    /// # Errors
    ///
    /// `.code` is shorter than the code set says.
    pub fn from_code(exheader: &ExHeader, code: &[u8]) -> Result<Program, Error> {
        let s = &exheader.system;
        let mut at = 0usize;
        let mut take = |c: &CodeSet, what: &'static str| -> Result<Seg, Error> {
            let bytes = code
                .get(at..at + c.size as usize)
                .ok_or(Error::Range {
                    what,
                    offset: at as u64,
                    len: u64::from(c.size),
                    file_len: code.len(),
                })?
                .to_vec();
            at += (c.pages as usize * x3dsx::PAGE as usize).max(c.size as usize);
            Ok(Seg {
                base: c.address,
                bytes,
            })
        };
        let text = take(&s.text, ".code text")?;
        let rodata = take(&s.rodata, ".code rodata")?;
        let data = take(&s.data, ".code data")?;
        Ok(Program {
            units: vec![Unit {
                id: UnitId::Exe,
                roots: vec![Loc::rom(s.text.address, false)],
                text,
                rodata,
                data,
                bss: s.bss_size,
                relocated: BTreeSet::new(),
            }],
        })
    }

    /// The platform of unit `i`'s run.
    #[must_use]
    pub fn platform(&self, i: usize) -> Option<Ctr<'_>> {
        let u = self.units.get(i)?;
        Some(Ctr {
            segments: vec![
                (u.text.base, u.text.bytes.as_slice()),
                (u.rodata.base, u.rodata.bytes.as_slice()),
                (u.data.base, u.data.bytes.as_slice()),
            ],
            text: (u.text.base, u.text.end()),
            writable: (u.data.base, u.data.end().wrapping_add(u.bss)),
            external: Vec::new(),
        })
    }

    /// Runs discovery on every unit.
    #[must_use]
    pub fn analyze(&self) -> Vec<UnitReport> {
        (0..self.units.len()).map(|i| self.run(i)).collect()
    }

    fn run(&self, i: usize) -> UnitReport {
        let u = &self.units[i];
        let start = Instant::now();
        let report = self.platform(i).map_or_else(Report::default, |p| {
            let mut roots: BTreeSet<Loc> = u.roots.iter().copied().collect();
            let mut report = Report::default();
            for _ in 0..MAX_ROUNDS {
                let config = Config {
                    options: OPTIONS,
                    roots: roots.iter().copied().collect(),
                    seeds: u.relocated.iter().copied().collect(),
                    ..Config::default()
                };
                report = discover(&p, &config);
                let before = roots.len();
                roots.extend(tail_targets(u, &report));
                if roots.len() == before {
                    break;
                }
            }
            report
        });
        UnitReport {
            id: u.id,
            range: u.range(),
            elapsed: start.elapsed(),
            report,
        }
    }
}

/// The address space of a 3DS application as one run sees it: the code
/// set is the image, the text alone holds code, and the heap, linear heap,
/// stack, shared page, configuration memory and TLS are RAM.
pub struct Ctr<'a> {
    segments: Vec<(u32, &'a [u8])>,
    text: (u32, u32),
    writable: (u32, u32),
    external: Vec<(u32, u32)>,
}

impl Ctr<'_> {
    fn in_text(&self, addr: u32) -> bool {
        (self.text.0..self.text.1).contains(&addr)
    }
}

/// What a 3DS application address holds, outside its own code set.
#[must_use]
pub fn region(addr: u32) -> Kind {
    match addr {
        HEAP..STACK_END | LINEAR_OLD..LINEAR_OLD_END | CONFIG..TLS_END | LINEAR..LINEAR_END => {
            Kind::Ram
        }
        _ => Kind::Other,
    }
}

impl Platform for Ctr<'_> {
    fn profile(&self) -> Profile {
        Profile::V6k
    }

    fn kind(&self, addr: u32) -> Kind {
        if self.image(addr, 1).is_some() {
            return Kind::Image;
        }
        if (self.writable.0..self.writable.1).contains(&addr) {
            return Kind::Ram;
        }
        region(addr)
    }

    fn image(&self, addr: u32, n: u32) -> Option<&[u8]> {
        self.segments.iter().find_map(|(b, d)| {
            let off = addr.checked_sub(*b)? as usize;
            d.get(off..off.checked_add(n as usize)?)
        })
    }

    fn code_addr(&self, addr: u32) -> bool {
        self.in_text(addr)
    }

    fn irq_vector(&self, _addr: u32) -> bool {
        false
    }

    fn bios_call(&self, number: u8) -> BiosCall {
        match number {
            SVC_EXIT_PROCESS | SVC_EXIT_THREAD => BiosCall::NoReturn,
            _ => BiosCall::Returns,
        }
    }

    fn swi_number(&self, word: u32, _thumb: bool) -> u8 {
        (word & 0xFF) as u8
    }

    fn dma(&self, _d: &Dma) -> Option<(u32, u32, u32)> {
        None
    }

    fn segments(&self) -> Vec<(u32, &[u8])> {
        self.segments.clone()
    }

    fn external(&self, addr: u32) -> bool {
        self.external
            .iter()
            .any(|&(lo, hi)| (lo..hi).contains(&addr))
    }

    /// The data segment is writable, so the image is: a load from it
    /// other than of a literal gives the word's symbol, not its value.
    fn image_writable(&self) -> bool {
        true
    }
}

#[test]
fn relocation_targets_require_the_right_alignment_and_text_range() {
    let text = Seg {
        base: 0x100000,
        bytes: vec![0; 4],
    };
    assert_eq!(
        code_target(&text, 0x100000),
        Some(Loc::rom(0x100000, false))
    );
    assert_eq!(code_target(&text, 0x100002), None);
    assert_eq!(code_target(&text, 0x100003), Some(Loc::rom(0x100002, true)));
    assert_eq!(code_target(&text, 0x100005), None);
}
