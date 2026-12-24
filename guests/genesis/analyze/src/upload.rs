//! The Z80 RAM images the 68000 uploads, recovered by running each frame
//! that writes the Z80 window concretely on the lifted blocks: from its
//! entry with the constant arguments of its context, unknown slots at zero,
//! until it returns. A run that needs anything it cannot know (an unknown
//! RAM byte, a Z80 byte not yet written, a device read with no stub, an
//! exception) moves to the frames of its callers. Compression needs no
//! pattern: the decoder runs as it would on the console.

use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet};

use relift_cpu_m68k::{RESET, STOP, TAS, regs};
use relift_ir::Flow;
use relift_ir::interp::{self, Error, Fault, GuestMemory, Intrinsics, State};

use crate::arch::{Arch, M68k};
use crate::engine::{Engine, Fid};

const SENT: u64 = 0xFF_FFF0;
const STEPS: u64 = 3_000_000;
const CALLER_DEPTH: u32 = 4;

/// When the image was taken.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Moment {
    /// The 68000 let the Z80 out of reset.
    ResetRelease,
    /// The 68000 gave the Z80 its bus back.
    BusRelease,
    /// The writer returned (or ran out of steps) with this image.
    End,
}

impl Moment {
    /// The name in the report.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Moment::ResetRelease => "reset-release",
            Moment::BusRelease => "bus-release",
            Moment::End => "end",
        }
    }
}

/// One concrete run that wrote the Z80 window.
#[derive(Clone, Debug)]
pub struct Run {
    /// The frame entry the run started at.
    pub entry: u32,
    /// The constant arguments it started with: slot and value.
    pub args: Vec<(u16, u32)>,
    /// The call sites walked up from the writer, nearest first.
    pub callers: Vec<u32>,
    /// Whether unknown RAM read as zero.
    pub ram_zero: bool,
    /// `returned`, `step-limit` or why it stopped.
    pub result: String,
    /// Instructions run.
    pub steps: u64,
    /// Z80 bytes written.
    pub written: usize,
    /// Reads of Z80 RAM (back references of a decompressor).
    pub reads_back: usize,
    /// ROM ranges read as data, start and end.
    pub rom_reads: Vec<(u32, u32)>,
}

/// A recovered image with when it was taken and the run that made it.
#[derive(Clone, Debug)]
pub struct Upload {
    /// 8 KiB of Z80 RAM; bytes never written are 0.
    pub bytes: Vec<u8>,
    /// Which bytes the 68000 wrote.
    pub mask: Vec<bool>,
    /// When it was taken.
    pub moment: Moment,
    /// The run.
    pub run: usize,
}

struct Machine<'r> {
    rom: &'r [u8],
    ram: Vec<Option<u8>>,
    ram_zero: bool,
    z80: Vec<Option<u8>>,
    zw: usize,
    zread: usize,
    romreads: BTreeSet<u32>,
    vdp: u8,
    snaps: Vec<(Moment, Vec<Option<u8>>)>,
    abort: Option<String>,
    pc: u32,
    zpcs: BTreeSet<u32>,
}

impl Machine<'_> {
    fn rbyte(&mut self, a: u32) -> Option<u8> {
        let a = a & 0xFF_FFFF;
        if (a as usize) < self.rom.len() && a < 0x40_0000 {
            self.romreads.insert(a);
            return Some(self.rom[a as usize]);
        }
        if a >= 0xE0_0000 {
            return self.ram[(a & 0xFFFF) as usize].or(self.ram_zero.then_some(0));
        }
        if (0xA0_0000..0xA0_4000).contains(&a) {
            self.zread += 1;
            return self.z80[(a & 0x1FFF) as usize];
        }
        match a {
            0xA1_1100 | 0xA1_1101 => Some(0),
            0xC0_0004..=0xC0_0007 => {
                self.vdp ^= 1;
                Some(if a & 1 == 0 {
                    0x34
                } else if self.vdp == 1 {
                    0x08
                } else {
                    0
                })
            }
            0xC0_0008..=0xC0_000F => Some(0),
            0xA1_0001 => Some(0xA0),
            0xA1_0000..=0xA1_001F => Some(0),
            0xA0_4000..=0xA0_5FFF => Some(0),
            _ => None,
        }
    }

    fn wbyte(&mut self, a: u32, v: u8) {
        let a = a & 0xFF_FFFF;
        if a >= 0xE0_0000 {
            self.ram[(a & 0xFFFF) as usize] = Some(v);
            return;
        }
        if (0xA0_0000..0xA0_4000).contains(&a) {
            self.z80[(a & 0x1FFF) as usize] = Some(v);
            self.zw += 1;
            self.zpcs.insert(self.pc);
            return;
        }
        let m = match a {
            0xA1_1200 if v & 1 == 1 => Some(Moment::ResetRelease),
            0xA1_1100 if v & 1 == 0 => Some(Moment::BusRelease),
            _ => None,
        };
        if let Some(m) = m
            && self.zw > 0
            && self.snaps.last().is_none_or(|s| s.1 != self.z80)
        {
            self.snaps.push((m, self.z80.clone()));
        }
    }
}

struct Bus<'c, 'r>(&'c RefCell<Machine<'r>>);

impl GuestMemory for Bus<'_, '_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let mut m = self.0.borrow_mut();
        for (k, b) in buf.iter_mut().enumerate() {
            let a = (addr as u32).wrapping_add(k as u32);
            match m.rbyte(a) {
                Some(v) => *b = v,
                None => {
                    m.abort = Some(format!("read of {:06x}", a & 0xFF_FFFF));
                    return Err(Fault {
                        addr,
                        size: buf.len() as u32,
                        write: false,
                    });
                }
            }
        }
        Ok(())
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut m = self.0.borrow_mut();
        for (k, b) in data.iter().enumerate() {
            m.wbyte((addr as u32).wrapping_add(k as u32), *b);
        }
        Ok(())
    }
}

impl Intrinsics for Bus<'_, '_> {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        let mut m = self.0.borrow_mut();
        match name {
            RESET => Ok(0),
            TAS => {
                let a = args.first().copied().unwrap_or(0) as u32;
                let v = m.rbyte(a).ok_or(Error::UnknownIntrinsic(TAS))?;
                m.wbyte(a, v | 0x80);
                Ok(u128::from(v))
            }
            STOP => {
                m.abort = Some("stopped".into());
                Err(Error::UnknownIntrinsic(STOP))
            }
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

fn run_one<'r>(
    arch: &'r M68k,
    entry: u32,
    args: &[(u16, u32)],
    ram_zero: bool,
) -> (Machine<'r>, String, u64) {
    let cell = RefCell::new(Machine {
        rom: arch.bytes(),
        ram: vec![None; 0x1_0000],
        ram_zero,
        z80: vec![None; 0x2000],
        zw: 0,
        zread: 0,
        romreads: BTreeSet::new(),
        vdp: 0,
        snaps: Vec::new(),
        abort: None,
        pc: entry,
        zpcs: BTreeSet::new(),
    });
    let mut st = State::new(regs::DECLS.len());
    for (k, v) in args {
        st.regs[usize::from(*k)] = u128::from(*v);
    }
    st.regs[regs::S.index()] = 1;
    st.regs[regs::IPL.index()] = 7;
    let sp: u32 = 0xFF_FE00 - 4;
    st.regs[regs::ISP.index()] = u128::from(sp);
    {
        let mut m = cell.borrow_mut();
        for (k, b) in (SENT as u32).to_be_bytes().iter().enumerate() {
            m.ram[((sp + k as u32) & 0xFFFF) as usize] = Some(*b);
        }
    }
    let mut pc = u64::from(entry);
    let mut steps = 0u64;
    let why = loop {
        if pc == SENT {
            break "returned".to_string();
        }
        if steps >= STEPS {
            break "step-limit".to_string();
        }
        steps += 1;
        let Some(ins) = arch.lift(pc) else {
            break format!("no code at {pc:06x}");
        };
        cell.borrow_mut().pc = pc as u32;
        let mut mem = Bus(&cell);
        let mut ints = Bus(&cell);
        match interp::run(&ins.block, &mut st, &mut mem, &mut ints) {
            Err(e) => {
                let why = cell
                    .borrow_mut()
                    .abort
                    .take()
                    .unwrap_or_else(|| e.to_string());
                if why == "stopped" {
                    break why;
                }
                break format!("{why} at {pc:06x}");
            }
            Ok(o) => {
                if let Flow::Trap(c) = o.flow {
                    break format!("exception site {c:#x} at {pc:06x}");
                }
                if o.next == relift_cpu_m68k::HALT {
                    break format!("halted at {pc:06x}");
                }
                let next = o.next & 0xFF_FFFF;
                if next == pc && ins.kind == crate::arch::Kind::Bra {
                    break "halt-loop".to_string();
                }
                pc = next;
            }
        }
    };
    (cell.into_inner(), why, steps)
}

fn ranges(s: &BTreeSet<u32>) -> Vec<(u32, u32)> {
    let mut out: Vec<(u32, u32)> = Vec::new();
    for a in s {
        match out.last_mut() {
            Some(r) if r.1 == *a => r.1 = a + 1,
            _ => out.push((*a, a + 1)),
        }
    }
    out
}

fn image(z: &[Option<u8>]) -> (Vec<u8>, Vec<bool>) {
    (
        z.iter().map(|b| b.unwrap_or(0)).collect(),
        z.iter().map(Option::is_some).collect(),
    )
}

/// Runs every frame that writes the Z80 window, walking up to callers when
/// a frame cannot run alone.
pub(crate) fn recover(arch: &M68k, eng: &Engine<'_>) -> (Vec<Run>, Vec<Upload>) {
    let frames: BTreeSet<Fid> = eng.writers.values().flatten().copied().collect();
    let sites: BTreeSet<u32> = eng.writers.keys().copied().collect();
    let mut runs = Vec::new();
    let mut ups: Vec<Upload> = Vec::new();
    let mut seen: BTreeSet<Fid> = BTreeSet::new();
    let mut work: Vec<(Fid, u32, Vec<u32>)> =
        frames.into_iter().map(|f| (f, 0, Vec::new())).collect();
    let mut done_images: BTreeMap<Vec<u8>, ()> = BTreeMap::new();
    let mut failed = Vec::new();
    while let Some((fid, depth, callers)) = work.pop() {
        if !seen.insert(fid) {
            continue;
        }
        let fr = &eng.frames[fid];
        let mut ok = false;
        for ram_zero in [false, true] {
            let (m, why, steps) = run_one(arch, fr.entry, &fr.sig, ram_zero);
            if m.zw == 0 || !m.zpcs.is_subset(&sites) {
                continue;
            }
            let ended = matches!(
                why.as_str(),
                "returned" | "step-limit" | "stopped" | "halt-loop"
            );
            let last = !ended && ram_zero && eng.callers_of(fid).is_empty();
            if !ended && !last {
                failed.push(Run {
                    entry: fr.entry,
                    args: fr.sig.to_vec(),
                    callers: callers.clone(),
                    ram_zero,
                    result: why,
                    steps,
                    written: m.zw,
                    reads_back: m.zread,
                    rom_reads: ranges(&m.romreads),
                });
                continue;
            }
            let idx = runs.len();
            runs.push(Run {
                entry: fr.entry,
                args: fr.sig.to_vec(),
                callers: callers.clone(),
                ram_zero,
                result: why,
                steps,
                written: m.zw,
                reads_back: m.zread,
                rom_reads: ranges(&m.romreads),
            });
            let mut snaps = m.snaps.clone();
            if ended {
                snaps.push((Moment::End, m.z80.clone()));
            }
            for (moment, z) in snaps {
                let (bytes, mask) = image(&z);
                if done_images.insert(bytes.clone(), ()).is_some() {
                    continue;
                }
                ups.push(Upload {
                    bytes,
                    mask,
                    moment,
                    run: idx,
                });
            }
            ok = true;
            break;
        }
        if !ok && depth < CALLER_DEPTH {
            for (cf, site) in eng.callers_of(fid) {
                let mut c = callers.clone();
                c.push(site);
                work.push((cf, depth + 1, c));
            }
        }
    }
    runs.extend(failed);
    (runs, ups)
}
