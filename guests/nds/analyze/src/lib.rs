//! Function discovery for Nintendo DS programs across ARM and Thumb code.
//!
//! The analysis is `relift-cpu-arm32-analyze` on the DS machine, one run
//! per unit ([`Unit`]): the static binary of each processor with its code
//! autoload blocks, and each overlay over the static binary of its
//! processor. A unit's bytes are the image of its run (the decompressed
//! static binary at its load address, its ITCM and main-RAM autoload
//! blocks where crt0 copies them, and in an overlay run the overlay at its
//! RAM address); the rest of the address space is the processor's memory
//! map ([`Nds`]). The ARM9 is lifted for ARMv5TE, the ARM7 for ARMv4T.
//!
//! Every run uses the rules [`relift_cpu_arm32_analyze::Options`] lists.
//! The other overlays are [`Platform::external`] code: a call there
//! returns. An overlay run takes as entries the overlay's static
//! initializers and finds only its own code through the code addresses it
//! takes; the static binary's code it reaches is found by calls. Calls
//! from one run into an overlay of the same processor (to RAM no copy
//! holds there, [`Report::outside`]) seed that overlay's run, and the
//! runs repeat until no seed is new.
//!
//! Each report also lists the places a suspended thread resumes at inside
//! its functions ([`resume`]), which become entries of their own.

use std::collections::{BTreeMap, BTreeSet};
use std::sync::Mutex;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::{Duration, Instant};

use relift_cpu_arm32_analyze::{BiosCall, Config, Dma, Kind, Options, Platform, Profile, discover};
use relift_nds_formats::checksum::sha256;
use relift_nds_formats::{Cpu, Rom, StaticUnit};

mod calico_boot;
pub mod resume;

pub use relift_cpu_arm32_analyze::{
    CopyKind, Edge, EdgeKind, Function, Loc, Origin, RamCopy, RegionCoverage, Report, Swi, Table,
    Unresolved, UnresolvedKind,
};

/// The data TCM base the SDK sets on the ARM9 when no autoload block
/// names it.
const DTCM: u32 = 0x027E_0000;
/// The IRQ handler slot at the end of the ARM9's data TCM.
const DTCM_IRQ: u32 = 0x3FFC;
/// The ARM9's IRQ vector with the low vectors (CP15 control bit 13 clear),
/// in the instruction TCM, which mirrors its 32 KiB across the low 32 MiB.
/// The ARM9's RAM starts there: the reset, undefined, SWI and abort
/// vectors below it are no code a program calls (a call there is a null
/// pointer).
const ARM9_LOW_IRQ: u32 = 0x0000_0018;
/// The same bytes in the TCM's last mirror, where programs link it.
const ARM9_LOW_IRQ_MIRROR: u32 = 0x01FF_8018;
/// The ARM7's IRQ handler slot, at the end of its work RAM mirror.
const ARM7_IRQ: u32 = 0x0380_FFFC;
/// Seeding rounds before the runs are taken as they are.
const MAX_ROUNDS: usize = 8;

/// The rules every run uses.
pub const OPTIONS: Options = Options {
    arm_pointers: true,
    scan_words: true,
    switches: true,
    image_calls: true,
    reachable_locals: true,
};

/// Which unit of a program a run analyzes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UnitId {
    /// The static binary of a processor with its code autoload blocks.
    Static(Cpu),
    /// An overlay of a processor, by its id.
    Overlay(Cpu, u32),
    /// The ARM9i or ARM7i binary of a DSi image, loaded at its own address
    /// when the console runs in DSi mode. It is analyzed as an overlay is.
    Twl(Cpu),
}

impl UnitId {
    /// Whether the unit is code loaded next to the static binary: an
    /// overlay or a DSi binary.
    #[must_use]
    pub fn loaded(self) -> bool {
        matches!(self, UnitId::Overlay(..) | UnitId::Twl(_))
    }

    /// The processor.
    #[must_use]
    pub fn cpu(self) -> Cpu {
        match self {
            UnitId::Static(c) | UnitId::Overlay(c, _) | UnitId::Twl(c) => c,
        }
    }

    /// A short name: `static` (ARM9), `arm7`, `ov<id>` (ARM9),
    /// `arm7-ov<id>`, `arm9i` or `arm7i`.
    #[must_use]
    pub fn name(self) -> String {
        match self {
            UnitId::Static(Cpu::Arm9) => "static".to_owned(),
            UnitId::Static(Cpu::Arm7) => "arm7".to_owned(),
            UnitId::Overlay(Cpu::Arm9, id) => format!("ov{id}"),
            UnitId::Overlay(Cpu::Arm7, id) => format!("arm7-ov{id}"),
            UnitId::Twl(Cpu::Arm9) => "arm9i".to_owned(),
            UnitId::Twl(Cpu::Arm7) => "arm7i".to_owned(),
        }
    }
}

/// One unit: its bytes at their run addresses and its entries.
#[derive(Clone, Debug)]
pub struct Unit {
    /// Which unit.
    pub id: UnitId,
    /// The unit's own bytes: base and decompressed bytes.
    pub base: u32,
    /// The bytes.
    pub bytes: Vec<u8>,
    /// For an overlay, the SHA-256 of its decompressed bytes: an overlay
    /// is known by its id and this hash.
    pub sha256: Option<[u8; 32]>,
    /// The entries: the reset entry of a static binary, the static
    /// initializers of an overlay.
    pub roots: Vec<Loc>,
}

impl Unit {
    /// The address range of the unit's own bytes.
    #[must_use]
    pub fn range(&self) -> (u32, u32) {
        (self.base, self.base.wrapping_add(self.bytes.len() as u32))
    }

    fn holds(&self, addr: u32) -> bool {
        addr.wrapping_sub(self.base) < self.bytes.len() as u32
    }
}

/// The code a processor's runs share: its static binary and code autoload
/// blocks, and where its IRQ handler is installed.
#[derive(Clone, Debug)]
pub struct Processor {
    /// Which processor.
    pub cpu: Cpu,
    /// The static binary and the code autoload blocks: base and bytes.
    pub segments: Vec<(u32, Vec<u8>)>,
    /// The IRQ handler slot.
    pub irq_vector: u32,
    /// Whether a saved context may enter in a different CPU mode.
    pub dynamic_mode: bool,
}

/// The units of a program, read from a ROM.
#[derive(Clone, Debug)]
pub struct Program {
    /// The ARM9 and the ARM7.
    pub processors: Vec<Processor>,
    /// The static binaries, then the overlays.
    pub units: Vec<Unit>,
}

/// The analysis of one unit.
#[derive(Clone, Debug)]
pub struct UnitReport {
    /// Which unit.
    pub id: UnitId,
    /// For an overlay, the SHA-256 of its decompressed bytes.
    pub sha256: Option<[u8; 32]>,
    /// The unit's own range.
    pub range: (u32, u32),
    /// The seeds its last run took (code addresses other runs call).
    pub seeds: BTreeSet<Loc>,
    /// The runs it took, the first included.
    pub runs: usize,
    /// How long its last run took.
    pub elapsed: Duration,
    /// What the last run found.
    pub report: Report,
    /// The places a suspended thread resumes at that are no function
    /// entry, each with the entry of the function it is an instruction of.
    pub resumes: BTreeMap<Loc, Loc>,
}

/// The Nintendo DS as one run of one unit sees it. The ARM9's instruction
/// TCM mirrors start at address 0, but programs use it at its SDK address
/// in the `0x01` block; the lowest 16 MiB are where null pointers and
/// small integers taken as addresses lead, so they hold no RAM here.
pub struct Nds<'a> {
    cpu: Cpu,
    segments: Vec<(u32, &'a [u8])>,
    irq_vector: u32,
    external: Vec<(u32, u32)>,
    owns: Option<(u32, u32)>,
    reset: Option<Loc>,
    dynamic_mode: bool,
}

impl Platform for Nds<'_> {
    fn dynamic_caller_mode(&self, entry: Loc) -> bool {
        self.dynamic_mode && self.reset != Some(entry)
    }

    fn image_writable(&self) -> bool {
        true
    }

    fn copyable_code(&self) -> Option<std::ops::Range<u32>> {
        let window = 0x01FF_8000..0x0200_0000;
        (self.cpu == Cpu::Arm9
            && self.segments.iter().any(|(base, bytes)| {
                *base < window.end && base.saturating_add(bytes.len() as u32) > window.start
            }))
        .then_some(window)
    }

    fn profile(&self) -> Profile {
        match self.cpu {
            Cpu::Arm9 => Profile::V5te,
            Cpu::Arm7 => Profile::V4t,
        }
    }

    fn kind(&self, addr: u32) -> Kind {
        if self.image(addr, 1).is_some() {
            return Kind::Image;
        }
        match (self.cpu, addr >> 24) {
            (Cpu::Arm9, 0x00) if addr >= ARM9_LOW_IRQ => Kind::Ram,
            (Cpu::Arm9, 0x01) | (_, 0x02 | 0x03) => Kind::Ram,
            (Cpu::Arm9, 0xFF) if addr >= 0xFFFF_0000 => Kind::Bios,
            (Cpu::Arm7, 0x00) if addr < 0x4000 => Kind::Bios,
            _ => Kind::Other,
        }
    }

    fn image(&self, addr: u32, n: u32) -> Option<&[u8]> {
        self.segments.iter().find_map(|(b, d)| {
            let off = addr.checked_sub(*b)? as usize;
            d.get(off..off.checked_add(n as usize)?)
        })
    }

    fn code_addr(&self, addr: u32) -> bool {
        self.image(addr, 1).is_some()
    }

    fn irq_vector(&self, addr: u32) -> bool {
        addr == self.irq_vector
    }

    fn irq_entry(&self) -> Option<(u32, u32)> {
        (self.cpu == Cpu::Arm9).then_some((ARM9_LOW_IRQ, ARM9_LOW_IRQ_MIRROR))
    }

    fn bios_call(&self, number: u8) -> BiosCall {
        match number {
            0x00 => BiosCall::NoReturn,
            0x0B => BiosCall::CpuSet,
            0x0C => BiosCall::CpuFastSet,
            _ => BiosCall::Returns,
        }
    }

    fn bios_copy(
        &self,
        call: BiosCall,
        src: u32,
        dst: u32,
        control: u32,
    ) -> Option<(u32, u32, u32)> {
        if control & (1 << 24) != 0 {
            return None;
        }
        let count = control & 0x1f_ffff;
        let unit = if call == BiosCall::CpuSet && control & (1 << 26) == 0 {
            2
        } else {
            4
        };
        if !matches!(call, BiosCall::CpuSet | BiosCall::CpuFastSet) || (src | dst) & (unit - 1) != 0
        {
            return None;
        }
        let end = src.wrapping_add(count * 4);
        if self.cpu == Cpu::Arm7 && (src & 0x0e00_0000 == 0 || end & 0x0e00_0000 == 0) {
            return None;
        }
        Some((src, dst, count * unit))
    }

    fn dma(&self, d: &Dma) -> Option<(u32, u32, u32)> {
        let c = u32::from(d.control);
        let (immediate, count, max) = match self.cpu {
            Cpu::Arm9 => ((c >> 11) & 7 == 0, d.count? | (c & 0x1F) << 16, 0x20_0000),
            Cpu::Arm7 => (
                (c >> 12) & 3 == 0,
                d.count?,
                if d.channel == 3 { 0x1_0000 } else { 0x4000 },
            ),
        };
        let src_ctl = (c >> 7) & 3;
        let dst_ctl = (c >> 5) & 3;
        if !immediate || src_ctl != 0 || !(dst_ctl == 0 || dst_ctl == 3) {
            return None;
        }
        let count = if count == 0 { max } else { count };
        let unit = if c & 0x400 != 0 { 4 } else { 2 };
        Some((d.src?, d.dst?, count * unit))
    }

    fn segments(&self) -> Vec<(u32, &[u8])> {
        self.segments.clone()
    }

    fn external(&self, addr: u32) -> bool {
        self.external
            .iter()
            .any(|&(lo, hi)| (lo..hi).contains(&addr))
    }

    fn owns(&self, addr: u32) -> bool {
        self.owns.is_none_or(|(lo, hi)| (lo..hi).contains(&addr))
    }
}

/// Why a program cannot be read.
pub type Error = relift_nds_formats::Error;

impl Program {
    /// The units of `rom` of a DS run: both static binaries with their autoload
    /// blocks and every overlay of either processor that holds bytes.
    ///
    /// # Errors
    ///
    /// A static binary or an overlay lies outside the image or does not
    /// decompress.
    pub fn read(rom: &Rom<'_>) -> Result<Program, Error> {
        Program::read_for(rom, false)
    }

    /// [`Program::read`], and with `twl` the ARM9i and ARM7i binaries of a
    /// DSi image as units too: the console runs them in DSi mode only.
    ///
    /// # Errors
    ///
    /// As [`Program::read`], or a DSi binary lies outside the image.
    pub fn read_for(rom: &Rom<'_>, twl: bool) -> Result<Program, Error> {
        let mut processors = Vec::new();
        let mut units = Vec::new();
        let mut raw_twl = Vec::new();
        for cpu in [Cpu::Arm9, Cpu::Arm7] {
            let s = match cpu {
                Cpu::Arm9 => rom.arm9()?,
                Cpu::Arm7 => rom.arm7()?,
            };
            let p = if s.is_calico() {
                let twl_image = if twl { rom.twl_binary(cpu)? } else { None };
                calico_processor(&s, twl_image, twl)?
            } else {
                if twl {
                    raw_twl.push(cpu);
                }
                processor(&s)
            };
            let mut roots = vec![Loc::rom(s.entry, false)];
            if s.is_calico()
                && cpu == Cpu::Arm9
                && p.segments.iter().any(|(a, _)| *a == ARM9_LOW_IRQ)
            {
                roots.push(Loc::rom(ARM9_LOW_IRQ, false));
            }
            processors.push(p);
            units.push(Unit {
                id: UnitId::Static(cpu),
                base: s.base,
                bytes: s.image.clone(),
                sha256: None,
                roots,
            });
        }
        for cpu in [Cpu::Arm9, Cpu::Arm7] {
            for o in rom.overlays(cpu) {
                let bytes = rom.overlay_data(o)?;
                if bytes.is_empty() {
                    continue;
                }
                let roots = o
                    .static_init_pointers(&bytes)
                    .into_iter()
                    .filter(|p| *p != 0)
                    .map(|p| Loc::rom(p & !1, p & 1 == 1))
                    .collect();
                units.push(Unit {
                    id: UnitId::Overlay(cpu, o.id),
                    base: o.ram,
                    sha256: Some(sha256(&bytes)),
                    bytes,
                    roots,
                });
            }
        }
        for cpu in raw_twl {
            if let Some((base, bytes)) = rom.twl_binary(cpu)? {
                units.push(Unit {
                    id: UnitId::Twl(cpu),
                    base,
                    bytes: bytes.to_vec(),
                    sha256: Some(sha256(bytes)),
                    roots: Vec::new(),
                });
            }
        }
        Ok(Program { processors, units })
    }

    fn processor(&self, cpu: Cpu) -> Option<&Processor> {
        self.processors.iter().find(|p| p.cpu == cpu)
    }

    /// The platform of unit `i`'s run.
    fn platform(&self, i: usize) -> Option<Nds<'_>> {
        let u = self.units.get(i)?;
        let p = self.processor(u.id.cpu())?;
        let mut segments: Vec<(u32, &[u8])> =
            p.segments.iter().map(|(b, d)| (*b, d.as_slice())).collect();
        let others = self
            .units
            .iter()
            .enumerate()
            .filter(|(j, o)| *j != i && o.id.loaded() && o.id.cpu() == p.cpu);
        let external = others.map(|(_, o)| o.range()).collect();
        let owns = match u.id {
            UnitId::Static(_) => None,
            UnitId::Overlay(..) | UnitId::Twl(_) => {
                segments.push((u.base, u.bytes.as_slice()));
                Some(u.range())
            }
        };
        Some(Nds {
            cpu: p.cpu,
            segments,
            irq_vector: p.irq_vector,
            external,
            owns,
            reset: self
                .units
                .iter()
                .find(|o| o.id == UnitId::Static(p.cpu))
                .and_then(|o| o.roots.first().copied()),
            dynamic_mode: p.dynamic_mode,
        })
    }

    /// Runs discovery on every unit, `jobs` runs at a time, and then the
    /// seeding rounds; `progress` hears of each finished run.
    #[must_use]
    pub fn analyze(&self, jobs: usize, progress: &(dyn Fn(&UnitReport) + Sync)) -> Vec<UnitReport> {
        let mut seeds: Vec<BTreeSet<Loc>> = (0..self.units.len())
            .map(|i| self.stored_entries(i))
            .collect();
        let mut done: Vec<Option<UnitReport>> = vec![None; self.units.len()];
        let mut todo: Vec<usize> = (0..self.units.len()).collect();
        for _ in 0..MAX_ROUNDS {
            if todo.is_empty() {
                break;
            }
            let runs: Vec<usize> = done
                .iter()
                .map(|d| d.as_ref().map_or(1, |d| d.runs + 1))
                .collect();
            for (i, r) in self.run_all(&todo, &seeds, &runs, jobs, progress) {
                done[i] = Some(r);
            }
            let mut grown = Vec::new();
            for (i, u) in self.units.iter().enumerate() {
                if !u.id.loaded() {
                    continue;
                }
                let cpu = u.id.cpu();
                let calls = done
                    .iter()
                    .enumerate()
                    .filter(|(j, r)| *j != i && r.as_ref().is_some_and(|r| r.id.cpu() == cpu))
                    .flat_map(|(_, r)| r.iter().flat_map(|r| r.report.outside.iter()))
                    .filter(|l| u.holds(l.addr));
                let before = seeds[i].len();
                seeds[i].extend(calls);
                if seeds[i].len() > before {
                    grown.push(i);
                }
            }
            todo = grown;
        }
        let mut done: Vec<UnitReport> = done.into_iter().flatten().collect();
        for cpu in [Cpu::Arm9, Cpu::Arm7] {
            let idx: Vec<usize> = (0..done.len())
                .filter(|&i| done[i].id.cpu() == cpu)
                .collect();
            let reports: Vec<&Report> = idx.iter().map(|&i| &done[i].report).collect();
            let ids: Vec<UnitId> = idx.iter().map(|&i| done[i].id).collect();
            let found = resume::resumes(&reports, &|k, a| self.word(ids[k], a));
            for (i, r) in idx.into_iter().zip(found) {
                done[i].resumes = r;
            }
        }
        for (i, u) in self.units.iter().enumerate() {
            if u.id == UnitId::Static(Cpu::Arm9)
                && self
                    .platform(i)
                    .and_then(|p| calico_boot::arm9_roots(u, &p))
                    .is_some()
                && let Some(early) = calico_boot::arm9_early(u)
            {
                progress(&early);
                done.push(early);
            }
        }
        done
    }

    /// The function entries of unit `i` that the bytes of its processor's
    /// other units hold as words: a table of callbacks in one unit naming
    /// code an overlay loaded later holds, or an overlay's callback into
    /// the static binary or its TCM blocks, which no transfer discovery
    /// follows reaches. A word counts when the instruction it
    /// names in the overlay opens a stack frame with the return address
    /// (`STMDB SP!,{..,LR}`, or Thumb `PUSH {..,LR}` for an odd word).
    fn stored_entries(&self, i: usize) -> BTreeSet<Loc> {
        let u = &self.units[i];
        let cpu = u.id.cpu();
        let code: Vec<(u32, &[u8])> = match u.id {
            UnitId::Overlay(..) | UnitId::Twl(_) => vec![(u.base, u.bytes.as_slice())],
            UnitId::Static(_) => self
                .processor(cpu)
                .into_iter()
                .flat_map(|p| p.segments.iter().map(|(b, d)| (*b, d.as_slice())))
                .collect(),
        };
        let at = |l: Loc, n: usize| {
            code.iter().find_map(|(b, d)| {
                let off = l.addr.checked_sub(*b)? as usize;
                d.get(off..off.checked_add(n)?)
            })
        };
        let opens_frame = |l: Loc| {
            if l.thumb {
                // `PUSH {..,LR}`, or the leaf stub `BX LR`.
                at(l, 2).is_some_and(|b| b[1] == 0xB5 || b == [0x70, 0x47])
            } else {
                // `STMDB SP!,{..,LR}`, or the leaf stub `BX LR` or
                // `MOV PC,LR`: a callback the game leaves empty.
                at(l, 4).is_some_and(|b| {
                    let w = u32::from_le_bytes([b[0], b[1], b[2], b[3]]);
                    w & 0xFFFF_4000 == 0xE92D_4000 || w == 0xE12F_FF1E || w == 0xE1A0_F00E
                })
            }
        };
        let mut after_pool = BTreeSet::new();
        for &(base, bytes) in &code {
            arm_pool_ends(base, bytes, &mut after_pool);
        }
        // A leaf function the code before it ends with a return: the
        // pointer to it in a table names no frame to recognize.
        let after_return = |l: Loc| {
            let prev = Loc {
                addr: l.addr.wrapping_sub(if l.thumb { 2 } else { 4 }),
                ..l
            };
            if l.thumb {
                at(prev, 2).is_some_and(|b| b == [0x70, 0x47] || (b[1] == 0xBD))
            } else {
                at(prev, 4)
                    .is_some_and(|b| arm_return(u32::from_le_bytes([b[0], b[1], b[2], b[3]])))
                    || after_pool.contains(&l.addr)
            }
        };
        let others = self
            .units
            .iter()
            .enumerate()
            .filter(|&(j, o)| j != i && o.id.cpu() == cpu && o.id.loaded())
            .map(|(_, o)| o.bytes.as_slice());
        let statics = self
            .processor(cpu)
            .into_iter()
            .flat_map(|p| p.segments.iter().map(|(_, d)| d.as_slice()));
        let mut out = BTreeSet::new();
        for bytes in others.chain(statics) {
            for w in bytes.as_chunks::<4>().0 {
                let v = u32::from_le_bytes(*w);
                let l = Loc::rom(v & !1, v & 1 != 0);
                if (l.thumb || v & 3 == 0) && (opens_frame(l) || after_return(l)) {
                    out.insert(l);
                }
            }
        }
        out
    }

    /// The ARM word at `addr` in the code of the run of the unit `id`: its
    /// own bytes, then its processor's static binary and autoload blocks.
    fn word(&self, id: UnitId, addr: u32) -> Option<u32> {
        let own = self
            .units
            .iter()
            .filter(|u| u.id == id && id.loaded())
            .map(|u| (u.base, u.bytes.as_slice()));
        let segments = self
            .processor(id.cpu())?
            .segments
            .iter()
            .map(|(b, d)| (*b, d.as_slice()));
        own.chain(segments).find_map(|(b, d)| {
            let off = addr.checked_sub(b)? as usize;
            let w = d.get(off..off.checked_add(4)?)?;
            Some(u32::from_le_bytes([w[0], w[1], w[2], w[3]]))
        })
    }

    fn run_all(
        &self,
        todo: &[usize],
        seeds: &[BTreeSet<Loc>],
        runs: &[usize],
        jobs: usize,
        progress: &(dyn Fn(&UnitReport) + Sync),
    ) -> Vec<(usize, UnitReport)> {
        let run = |&i: &usize| {
            let r = self.run(i, &seeds[i], runs[i]);
            progress(&r);
            (i, r)
        };
        let workers = jobs.max(1).min(todo.len());
        // A single job must also work on hosts without threads (WASI).
        if workers <= 1 {
            return todo.iter().map(run).collect();
        }
        let next = AtomicUsize::new(0);
        let out = Mutex::new(Vec::new());
        std::thread::scope(|s| {
            for _ in 0..workers {
                s.spawn(|| {
                    while let Some(i) = todo.get(next.fetch_add(1, Ordering::Relaxed)) {
                        let result = run(i);
                        if let Ok(mut o) = out.lock() {
                            o.push(result);
                        }
                    }
                });
            }
        });
        let mut out = out.into_inner().unwrap_or_default();
        out.sort_by_key(|(i, _)| *i);
        out
    }

    fn run(&self, i: usize, seeds: &BTreeSet<Loc>, runs: usize) -> UnitReport {
        let u = &self.units[i];
        let start = Instant::now();
        let report = self.platform(i).map_or_else(Report::default, |p| {
            let mut config = Config {
                options: OPTIONS,
                roots: u.roots.clone(),
                seeds: seeds.iter().copied().collect(),
                ..Config::default()
            };
            if u.id == UnitId::Static(Cpu::Arm9)
                && let Some(roots) = calico_boot::arm9_roots(u, &p)
            {
                config.roots.splice(..1, roots);
            }
            discover(&p, &config)
        });
        UnitReport {
            id: u.id,
            sha256: u.sha256,
            range: u.range(),
            seeds: seeds.clone(),
            runs,
            elapsed: start.elapsed(),
            report,
            resumes: BTreeMap::new(),
        }
    }
}

fn arm_return(w: u32) -> bool {
    w == 0xE12F_FF1E || w == 0xE1A0_F00E || w & 0xFFFF_8000 == 0xE8BD_8000
}

/// A function with several exits can share one literal pool after the last
/// return. Only cross words an earlier `LDR Rd,[PC,#imm12]` names exactly,
/// never interpreting those words as instructions themselves.
fn arm_pool_ends(base: u32, bytes: &[u8], ends: &mut BTreeSet<u32>) {
    let skip = (base.wrapping_neg() & 3) as usize;
    let Some(aligned) = bytes.get(skip..) else {
        return;
    };
    let words = aligned.as_chunks::<4>().0;
    let mut literal = vec![false; words.len()];
    let mut returned = false;
    for (i, &bytes) in words.iter().enumerate() {
        if literal[i] {
            continue;
        }
        let w = u32::from_le_bytes(bytes);
        // Require an unconditional ARM instruction at the first nonliteral.
        if returned && i > 0 && literal[i - 1] && w >> 28 == 0xE {
            ends.insert(base.wrapping_add((skip + i * 4) as u32));
        }
        returned = arm_return(w);
        if w & 0xFFFF_0003 == 0xE59F_0000 && w & 0xF000 != 0xF000 {
            let target = i + 2 + ((w & 0xFFF) >> 2) as usize;
            if let Some(slot) = literal.get_mut(target) {
                *slot = true;
            }
        }
    }
}

struct CalicoSpan {
    base: u32,
    len: u64,
    bytes: Option<Vec<u8>>,
}

impl CalicoSpan {
    fn data(base: u32, bytes: Vec<u8>) -> Self {
        Self {
            base,
            len: bytes.len() as u64,
            bytes: Some(bytes),
        }
    }

    fn load(a: &relift_nds_formats::Autoload, bytes: &[u8]) -> [Self; 2] {
        [
            Self::data(a.addr, bytes.to_vec()),
            Self {
                base: a.addr + a.size,
                len: u64::from(a.bss),
                bytes: None,
            },
        ]
    }
}

/// Final Calico addresses can overlap their original load image. Give scans
/// and instruction fetches the same unambiguous owner for every byte.
fn calico_segments(segments: &[CalicoSpan]) -> Vec<(u32, Vec<u8>)> {
    let mut edges = Vec::with_capacity(2 * segments.len());
    for (index, span) in segments.iter().enumerate().filter(|(_, s)| s.len != 0) {
        let base = u64::from(span.base);
        edges.push((base, true, index));
        edges.push(((base + span.len).min(1 << 32), false, index));
    }
    edges.sort_unstable();
    let mut active = BTreeSet::new();
    let mut slices: Vec<(usize, u64, u64)> = Vec::new();
    let mut prev = 0;
    for (addr, start, index) in edges {
        if addr > prev
            && let Some(&owner) = active.first()
        {
            if let Some(last) = slices.last_mut()
                && last.0 == owner
                && last.2 == prev
            {
                last.2 = addr;
            } else {
                slices.push((owner, prev, addr));
            }
        }
        if start {
            active.insert(index);
        } else {
            active.remove(&index);
        }
        prev = addr;
    }
    slices
        .into_iter()
        .filter_map(|(owner, start, end)| {
            let span = &segments[owner];
            let base = u64::from(span.base);
            let bytes = span.bytes.as_ref()?;
            Some((
                start as u32,
                bytes[(start - base) as usize..(end - base) as usize].to_vec(),
            ))
        })
        .collect()
}

fn calico_processor(
    s: &StaticUnit<'_>,
    twl_image: Option<(u32, &[u8])>,
    twl: bool,
) -> Result<Processor, Error> {
    let mut spans = Vec::new();
    if twl {
        let blocks = s.calico_twl_blocks(twl_image)?;
        if let Some((_, bytes)) = twl_image {
            spans.extend(
                blocks
                    .iter()
                    .rev()
                    .flat_map(|a| CalicoSpan::load(a, &bytes[a.range.clone()])),
            );
        }
    }
    if let Some((base, bytes)) = calico_boot::arm9_crt0(s) {
        spans.push(CalicoSpan::data(base, bytes));
    }
    for a in s.autoloads.iter().rev() {
        for mut span in CalicoSpan::load(a, s.autoload_data(a)) {
            if s.cpu == Cpu::Arm9 && a.addr == 0x02FF_0000 {
                span.bytes = None;
            }
            spans.push(span);
        }
    }
    if s.cpu == Cpu::Arm9
        && let Some((span, offset)) = spans.iter().find_map(|span| {
            let offset = u64::from(ARM9_LOW_IRQ_MIRROR.checked_sub(span.base)?);
            (offset < span.len).then_some((span, offset as usize))
        })
        && let Some(code) = span.bytes.as_ref().and_then(|b| b.get(offset..offset + 4))
    {
        spans.push(CalicoSpan::data(ARM9_LOW_IRQ, code.to_vec()));
    }
    spans.push(CalicoSpan::data(s.base, s.image.clone()));
    if let Some((base, bytes)) = twl_image {
        spans.push(CalicoSpan::data(base, bytes.to_vec()));
    }
    let irq_vector = match s.cpu {
        Cpu::Arm9 => 0x02FF_0000 + DTCM_IRQ,
        Cpu::Arm7 => ARM7_IRQ,
    };
    Ok(Processor {
        cpu: s.cpu,
        segments: calico_segments(&spans),
        irq_vector,
        dynamic_mode: s.cpu == Cpu::Arm7,
    })
}

/// The code a processor's runs share, from its static binary: the binary
/// itself, its autoload blocks that hold code (all but the ARM9's data
/// TCM block, the SDK's second one when it is in main RAM) and the IRQ
/// slot.
fn processor(s: &StaticUnit<'_>) -> Processor {
    let mut segments = vec![(s.base, s.image.clone())];
    let mut dtcm = DTCM;
    for (i, a) in s.autoloads.iter().enumerate() {
        if a.size == 0 {
            continue;
        }
        if s.cpu == Cpu::Arm9 && i == 1 && a.addr >> 24 == 0x02 {
            dtcm = a.addr;
            continue;
        }
        segments.push((a.addr, s.autoload_data(a).to_vec()));
    }
    let irq_vector = match s.cpu {
        Cpu::Arm9 => dtcm + DTCM_IRQ,
        Cpu::Arm7 => ARM7_IRQ,
    };
    Processor {
        cpu: s.cpu,
        segments,
        irq_vector,
        dynamic_mode: false,
    }
}

#[cfg(test)]
mod bios_copy_tests {
    use super::*;

    fn fast_set_copy(cpu: Cpu, source_words: usize) -> Vec<RamCopy> {
        let base = 0x0200_0000u32;
        let dst = 0x0200_1000u32;
        let data = [1u32, 2, 3, 4, 5, 6, 7, 8];
        let words = [
            0xE59F_000C,
            0xE59F_100C,
            0xE3A0_2005,
            0xEF0C_0000,
            0xE12F_FF1E,
            base + 28,
            dst,
        ];
        let image: Vec<_> = words
            .into_iter()
            .chain(data.into_iter().take(source_words))
            .flat_map(u32::to_le_bytes)
            .collect();
        let platform = Nds {
            cpu,
            segments: vec![(base, &image)],
            irq_vector: 0,
            external: Vec::new(),
            owns: None,
            reset: None,
            dynamic_mode: false,
        };
        let cfg = Config {
            roots: vec![Loc::rom(base, false)],
            ..Config::default()
        };
        discover(&platform, &cfg).copies
    }

    #[test]
    fn fast_set_copies_the_exact_odd_word_count() {
        for cpu in [Cpu::Arm7, Cpu::Arm9] {
            let copies = fast_set_copy(cpu, 8);
            assert_eq!(copies.len(), 1);
            assert_eq!(copies[0].kind, CopyKind::CpuFastSet);
            let expected: Vec<_> = (1u32..=5).flat_map(u32::to_le_bytes).collect();
            assert_eq!(&*copies[0].bytes, expected);
        }
    }

    #[test]
    fn fast_set_can_copy_up_to_the_end_of_the_source_segment() {
        for cpu in [Cpu::Arm7, Cpu::Arm9] {
            let copies = fast_set_copy(cpu, 5);
            assert_eq!(copies.len(), 1);
            assert_eq!(copies[0].len(), 20);
            assert!(fast_set_copy(cpu, 4).is_empty());
        }
    }
}
