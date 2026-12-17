//! The build-time boot trace of a DOL ([`relift_analyze::trace`]): the
//! program's own start-up run on the IR interpreter until it first enables
//! external interrupts (an instruction that sets MSR[EE]), returns from
//! the installed system-call vector with both IRQ entries in place, or halts (a
//! branch to itself with them disabled), to learn the code
//! it writes to the exception vectors, which the build then lifts at their
//! destination.
//!
//! The answers are fixed, so the same DOL always gives the same code:
//! - MEM1, the locked cache and the EXI channels as [`Bus`] models them
//!   (the debug UART's output is dropped);
//! - every other hardware register (0xCC000000 to 0xCC00FFFF) reads 0 and
//!   ignores writes ([`Bus::neutral`]);
//! - the time base starts at 0 and advances [`TB_STEP`] ticks at each read,
//!   whatever the host's clock; the decrementer counts down by the same
//!   time base;
//! - no input, and no interrupt is taken (MSR[EE] is clear until the stop).
//!
//! A start-up that needs other answers before it enables interrupts fails
//! the trace, and its code written at run time takes the dev-run capture
//! path instead (GAPS.md).

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::rc::Rc;

use relift_analyze::trace::{BootMachine, TraceError, boot_trace_with_traps};
use relift_cpu_ppc::regs;
use relift_ir::interp::{Error, Fault, GuestMemory, Intrinsics, NoDevices, State};

use crate::boot::{BOOT_HID2, BOOT_MSR, BOOT_SPRS, boot_dol};
use crate::bus::Bus;
use crate::frontend::Gekko;

/// Time base ticks per read of the time base or the decrementer.
pub const TB_STEP: u64 = 1000;

/// The most instructions a start-up may run before it enables interrupts:
/// a guard against one that never does, not the stop (a start-up that
/// reaches it fails the trace).
pub const BOUND: u64 = 200_000_000;

/// MSR[EE], external interrupts enabled.
const EE: u128 = 0x8000;

/// The physical range whose written bytes are code candidates: the
/// exception vectors (0x100 to 0x1800) and the low-memory pages after them
/// up to 0x3000, where DOLs start at the earliest. Watched in each of
/// MEM1's windows.
pub const VECTORS: (u32, u32) = (0x0000_0100, 0x0000_3000);

/// What the trace of a DOL found.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Boot {
    /// The code the start-up wrote, by physical address (where the vectors
    /// run, with translation off), as runs of written bytes at the stop.
    pub code: BTreeMap<u32, Vec<u8>>,
    /// Where the stop happened (the instruction that set MSR[EE], the
    /// installed SC handler's rfi, or the halt).
    pub stop: u32,
    /// Instructions run.
    pub steps: u64,
    /// The hardware registers the start-up touched (address, written),
    /// answered with the fixed neutral answer.
    pub touched: Vec<(u32, bool)>,
}

/// Why a DOL's trace failed.
#[derive(Debug)]
pub enum TraceFailure {
    /// Not a DOL.
    Dol(crate::boot::Error),
    /// The start-up did not reach the stop.
    Trace(TraceError),
}

impl std::fmt::Display for TraceFailure {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            TraceFailure::Dol(e) => write!(f, "{e}"),
            TraceFailure::Trace(e) => write!(f, "the boot trace: {e}"),
        }
    }
}

impl std::error::Error for TraceFailure {}

/// The bus as the interpreter's guest memory.
struct Mem(Rc<RefCell<Bus>>);

impl GuestMemory for Mem {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        self.0.borrow_mut().read(addr, buf)
    }
    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        self.0.borrow_mut().write(addr, data)
    }
}

/// The intrinsics with the trace's fixed answers. Quantized stores and the
/// locked-cache DMA reach the bus directly (not through the trace's watch),
/// so one into the watched range fails the trace instead of going unseen.
struct Rt {
    bus: Rc<RefCell<Bus>>,
    tb: u64,
    dec: u32,
    dec_at: u64,
}

/// Whether `n` bytes at `addr` (any of MEM1's windows) touch [`VECTORS`].
fn in_vectors(addr: u64, n: u64) -> bool {
    let a = addr as u32;
    let phys = u64::from(a & 0x3FFF_FFFF);
    matches!(a >> 28, 0x0 | 0x8 | 0xC)
        && phys < u64::from(VECTORS.1)
        && phys + n > u64::from(VECTORS.0)
}

/// Whether the program has put a handler at `vector` (its first word is no
/// longer zero).
fn handler_installed(bus: &Bus, vector: usize) -> bool {
    bus.mem1
        .get(vector..vector + 4)
        .is_some_and(|w| w != [0; 4])
}

fn unwatched(addr: u64, n: u64) -> Result<(), Error> {
    if in_vectors(addr, n) {
        return Err(Error::Invalid(format!(
            "a store at {addr:#x} into the vectors that the trace cannot watch"
        )));
    }
    Ok(())
}

impl Rt {
    fn time(&mut self) -> u64 {
        self.tb += TB_STEP;
        self.tb
    }
}

impl Intrinsics for Rt {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        match name {
            relift_cpu_ppc::lift::LOAD_IF => {
                if a[0] & 1 == 0 {
                    return Ok(0);
                }
                let mut buf = vec![0u8; a[2] as usize];
                self.bus
                    .borrow_mut()
                    .read(a[1] as u64, &mut buf)
                    .map_err(Error::Fault)?;
                Ok(buf.iter().fold(0, |v, b| (v << 8) | u128::from(*b)))
            }
            relift_cpu_ppc::lift::STORE_IF => {
                if a[0] & 1 == 1 {
                    let n = a[3] as usize;
                    unwatched(a[1] as u64, n as u64)?;
                    let bytes = a[2].to_be_bytes();
                    self.bus
                        .borrow_mut()
                        .write(a[1] as u64, &bytes[16 - n..])
                        .map_err(Error::Fault)?;
                }
                Ok(0)
            }
            relift_cpu_ppc::lift::TIME_BASE => Ok(u128::from(self.time())),
            relift_cpu_ppc::lift::SUP => {
                if a[2] == 0 {
                    return Ok(0);
                }
                match a[0] {
                    // The decrementer, by the trace's time base.
                    0 => {
                        let now = self.time();
                        Ok(u128::from(
                            self.dec.wrapping_sub((now - self.dec_at) as u32),
                        ))
                    }
                    1 => {
                        self.dec = a[1] as u32;
                        self.dec_at = self.time();
                        Ok(0)
                    }
                    2 => {
                        self.tb = (self.tb & !0xFFFF_FFFF) | (a[1] as u64 & 0xFFFF_FFFF);
                        Ok(0)
                    }
                    3 => {
                        self.tb = (self.tb & 0xFFFF_FFFF) | (a[1] as u64) << 32;
                        Ok(0)
                    }
                    // WPAR: no gather pipe, its buffer is empty.
                    4 => Ok(a[1] & !1),
                    // WPAR writes, icbi and ICFI: nothing to do here.
                    5 | 7 | 8 => Ok(0),
                    6 => {
                        let v = a[1] as u64;
                        let (dmau, dmal) = ((v >> 32) as u32, v as u32);
                        if dmal & 0x10 == 0 {
                            unwatched(u64::from(dmau & !31), 128 * 32)?;
                        }
                        self.bus.borrow_mut().lc_dma(dmau, dmal);
                        Ok(0)
                    }
                    op => Err(Error::Invalid(format!("supervisor operation {op}"))),
                }
            }
            // Ends the budget in the runtime; here interrupts are checked
            // after every instruction anyway.
            crate::frontend::MSR_WRITTEN | crate::frontend::RFI_WRITTEN => Ok(0),
            // Single-step the poll, retaining its loaded word.
            crate::frontend::POLL_ZERO => Ok(a[1]),
            relift_cpu_ppc::fpcore::FCORE => Ok(relift_cpu_ppc::fpcore::eval(
                a[0] as u8,
                a[1] as u64,
                a[2] as u64,
                a[3] as u64,
                a[4] as u8,
            )),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

/// The slot of SPR number `n` (the order of `system.sail`'s `SprIndex`).
fn spr_slot(n: u32) -> usize {
    const PLAIN: &[u32] = &[
        26, 27, 272, 273, 274, 275, 19, 18, 25, 282, 528, 529, 530, 531, 532, 533, 534, 535, 536,
        537, 538, 539, 540, 541, 542, 543, 560, 561, 562, 563, 564, 565, 566, 567, 568, 569, 570,
        571, 572, 573, 574, 575, 921, 922, 923, 952, 953, 954, 955, 956, 957, 958, 936, 939, 940,
        1008, 1009, 1010, 1011, 1013, 1017, 1019, 1020, 1021, 1022,
    ];
    PLAIN.iter().position(|&p| p == n).expect("a plain SPR")
}

/// Traces the start-up of the DOL in `file` (see the module's notes).
///
/// # Errors
///
/// The file is not a DOL, or its start-up did not reach the stop.
pub fn trace(file: &[u8]) -> Result<Boot, TraceFailure> {
    let image = boot_dol(file).map_err(TraceFailure::Dol)?;
    let mut bus = Bus::new(image.mem1);
    bus.neutral = true;
    let bus = Rc::new(RefCell::new(bus));
    let mut mem = Mem(bus.clone());
    let mut rt = Rt {
        bus: bus.clone(),
        tb: 0,
        dec: 0,
        dec_at: 0,
    };
    let mut st = State::new(regs::regs().len());
    st.regs[regs::MSR.index()] = u128::from(BOOT_MSR);
    st.regs[regs::HID2.index()] = u128::from(BOOT_HID2);
    for &(n, v) in BOOT_SPRS {
        st.regs[regs::spr(spr_slot(n)).index()] = u128::from(v);
    }
    let (lo, hi) = (u64::from(VECTORS.0), u64::from(VECTORS.1));
    let watch = [
        (lo, hi),
        (0x8000_0000 | lo, 0x8000_0000 | hi),
        (0xC000_0000 | lo, 0xC000_0000 | hi),
    ];
    let mut ee = st.regs[regs::MSR.index()] & EE != 0;
    // The stop: the first instruction that sets MSR[EE], or a branch to
    // itself with MSR[EE] clear, which the CPU can never leave (the
    // program's end, before it ever enabled interrupts).
    let mut stop = |pc: u64, b: &relift_ir::Block, s: &State| {
        let now = s.regs[regs::MSR.index()] & EE != 0;
        let set = now && !ee;
        ee = now;
        // The SDK can start waiting for a device after synchronizing its
        // vectors with SC, before enabling interrupts. Snapshot only at an
        // actual rfi inside the SC vector, with both IRQ entries installed.
        let installed = (0xc00..0xd00).contains(&pc) && {
            let bus = bus.borrow();
            let at = pc as usize;
            bus.mem1[at..at + 4] == 0x4c00_0064u32.to_be_bytes()
                && bus.mem1[0x500..0x504] != [0; 4]
                && bus.mem1[0x900..0x904] != [0; 4]
        };
        installed || set || (!now && b.exit.next == relift_ir::Next::Const(pc))
    };
    let t = boot_trace_with_traps(
        &Gekko::default(),
        u64::from(image.entry),
        BootMachine {
            state: &mut st,
            mem: &mut mem,
            intrinsics: &mut rt,
            devices: &mut NoDevices,
        },
        &watch,
        &mut stop,
        BOUND,
        &mut |pc, code, state| {
            // SC saves the following instruction; FP unavailable (a Wii
            // SDK's lazy FP switching) the faulting one, which the handler's
            // rfi runs again once it has set MSR[FP]. The installed handler
            // and its rfi then execute through the ordinary lifted IR.
            let (vector, srr0) = match code {
                0x100 => (0xc00, pc + 4),
                0x800 if handler_installed(&bus.borrow(), 0x800) => (0x800, pc),
                _ => return None,
            };
            let msr = state.regs[regs::MSR.index()];
            state.regs[regs::spr(spr_slot(26)).index()] = u128::from(srr0);
            state.regs[regs::spr(spr_slot(27)).index()] = msr & 0x87c0_ffff;
            state.regs[regs::MSR.index()] = (msr & !0x0004_ef33) | ((msr >> 16) & 1);
            Some(vector)
        },
    )
    .map_err(TraceFailure::Trace)?;
    // By physical address: the windows alias, and the bytes are read back
    // at the stop, so whichever window wrote them gives the same bytes.
    let mut code: BTreeMap<u32, Vec<u8>> = BTreeMap::new();
    for (a, bytes) in t.code {
        let phys = (a as u32) & 0x3FFF_FFFF;
        let end = phys + bytes.len() as u32;
        match code.range_mut(..=phys).next_back() {
            Some((&pa, prev)) if phys <= pa + prev.len() as u32 => {
                let pend = pa + prev.len() as u32;
                if end > pend {
                    prev.extend_from_slice(&bytes[(pend - phys) as usize..]);
                }
            }
            _ => {
                code.insert(phys, bytes);
            }
        }
    }
    let touched = bus.borrow().touched.iter().map(|(&a, &w)| (a, w)).collect();
    Ok(Boot {
        code,
        stop: t.stop as u32,
        steps: t.steps,
        touched,
    })
}
