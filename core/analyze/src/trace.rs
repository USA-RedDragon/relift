//! A build-time boot trace: the guest's own start-up code run on the IR
//! interpreter, to learn the code it writes before it settles (exception
//! vectors copied to fixed addresses, routines copied to RAM), so the build
//! lifts those bytes at their destination and nothing is interpreted at run
//! time.
//!
//! The trace is deterministic: the guest layer gives the memory, the
//! intrinsics and the devices, each with fixed answers (no host time, no
//! input), so the same image always gives the same bytes. It ends at an
//! architectural event the guest layer names (such as the first write of
//! the machine state that enables interrupts), checked after each
//! instruction; a step bound only guards against a start-up that never
//! reaches the event, and reaching it is a failure, not a result: the
//! program then falls back to the dev-run capture of code written at run
//! time (`docs/abi.md`, section 6.1).
//!
//! Guests whose analyzers predict run-time code their own way (the N64's
//! PI DMA fixed point, the Game Boy's RAM-code prediction) can feed this
//! the same watched ranges and take its [`Trace::code`] instead.

use std::collections::{BTreeMap, HashMap};

use relift_guest::Frontend;
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{Block, Flow};

/// Why a trace did not reach its stop event.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum TraceError {
    /// The instruction at `pc` did not lift.
    Lift {
        /// Its address.
        pc: u64,
        /// The lifter's reason.
        why: String,
    },
    /// The instruction at `pc` faulted or the interpreter refused it.
    Run {
        /// Its address.
        pc: u64,
        /// The interpreter's reason.
        why: String,
    },
    /// The instruction at `pc` traps to the runtime, which a build cannot
    /// answer.
    Trap {
        /// Its address.
        pc: u64,
        /// The frontend's trap code.
        code: u32,
    },
    /// The step bound passed without the stop event.
    Bound(u64),
}

impl std::fmt::Display for TraceError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            TraceError::Lift { pc, why } => write!(f, "{pc:#x} does not lift: {why}"),
            TraceError::Run { pc, why } => write!(f, "{pc:#x} does not run: {why}"),
            TraceError::Trap { pc, code } => write!(f, "{pc:#x} traps ({code:#x})"),
            TraceError::Bound(n) => write!(f, "no stop event in {n} instructions"),
        }
    }
}

impl std::error::Error for TraceError {}

/// What the trace learned.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Trace {
    /// Where the stop event happened.
    pub stop: u64,
    /// The instructions run.
    pub steps: u64,
    /// The bytes of every watched range the start-up wrote, as they were
    /// at the stop: contiguous runs of written bytes by first address, each
    /// run's bytes read back whole at the stop (so a later patch of a
    /// copied routine is part of it).
    pub code: BTreeMap<u64, Vec<u8>>,
}

/// Records every write that lands in a watched range, then passes it on.
struct Watch<'a> {
    mem: &'a mut dyn GuestMemory,
    ranges: &'a [(u64, u64)],
    written: &'a mut std::collections::BTreeSet<u64>,
}

impl GuestMemory for Watch<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        self.mem.read(addr, buf)
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        for i in 0..data.len() as u64 {
            let a = addr.wrapping_add(i);
            if self.ranges.iter().any(|&(lo, hi)| a >= lo && a < hi) {
                self.written.insert(a);
            }
        }
        self.mem.write(addr, data)
    }
}

/// Mutable execution state shared by the boot tracer and guest trap handler.
pub struct BootMachine<'a> {
    /// Guest registers.
    pub state: &'a mut State,
    /// Memory during startup.
    pub mem: &'a mut dyn GuestMemory,
    /// Guest-specific instruction semantics.
    pub intrinsics: &'a mut dyn Intrinsics,
    /// Guest I/O.
    pub devices: &'a mut dyn Devices,
}

/// Runs `machine` from `entry`, lifting with `fe`, until `stop` signals the
/// stop event (`stop(pc, block, state after)`), or for at most `bound`
/// instructions; gives the bytes written to the `watch` ranges
/// (`[lo, hi)`), read back at the stop.
///
/// # Errors
///
/// The start-up reaches an instruction that does not lift or run, a trap,
/// or the bound before the event.
pub fn boot_trace(
    fe: &dyn Frontend,
    entry: u64,
    machine: BootMachine<'_>,
    watch: &[(u64, u64)],
    stop: &mut dyn FnMut(u64, &Block, &State) -> bool,
    bound: u64,
) -> Result<Trace, TraceError> {
    boot_trace_with_traps(fe, entry, machine, watch, stop, bound, &mut |_, _, _| None)
}

/// Like [`boot_trace`], but permits the guest to deliver a trap by updating
/// machine state and supplying the next instruction address.
///
/// # Errors
/// As for [`boot_trace`]; a trap is an error when `deliver` returns `None`.
pub fn boot_trace_with_traps(
    fe: &dyn Frontend,
    entry: u64,
    machine: BootMachine<'_>,
    watch: &[(u64, u64)],
    stop: &mut dyn FnMut(u64, &Block, &State) -> bool,
    bound: u64,
    deliver: &mut dyn FnMut(u64, u32, &mut State) -> Option<u64>,
) -> Result<Trace, TraceError> {
    let BootMachine {
        state,
        mem,
        intrinsics,
        devices,
    } = machine;
    let granule = fe.granule().max(1) as usize;
    let mut cache: HashMap<(u64, Vec<u8>), Block> = HashMap::new();
    let mut written = std::collections::BTreeSet::new();
    let mut pc = entry;
    for steps in 0..bound {
        let mut bytes = vec![0u8; 16.max(granule)];
        // A frontend may need bytes past the instruction (a delay slot); read
        // what the memory gives, from the instruction on.
        let mut n = bytes.len();
        while n >= granule && mem.read(pc, &mut bytes[..n]).is_err() {
            n -= granule;
        }
        if n < granule {
            return Err(TraceError::Run {
                pc,
                why: "no code to fetch".into(),
            });
        }
        bytes.truncate(n);
        let key = (pc, bytes);
        if !cache.contains_key(&key) {
            let b = fe
                .lift(&key.1, pc)
                .map_err(|e| TraceError::Lift { pc, why: e.message })?;
            cache.insert(key.clone(), b);
        }
        let block = &cache[&key];
        let out = {
            let mut w = Watch {
                mem: &mut *mem,
                ranges: watch,
                written: &mut written,
            };
            interp::run_with(block, state, &mut w, intrinsics, devices).map_err(|e: Error| {
                TraceError::Run {
                    pc,
                    why: e.to_string(),
                }
            })?
        };
        if stop(pc, block, state) {
            let mut code = BTreeMap::new();
            let mut run: Option<(u64, u64)> = None;
            for &a in written.iter().chain(std::iter::once(&u64::MAX)) {
                match run {
                    Some((lo, hi)) if a == hi => run = Some((lo, hi + 1)),
                    Some((lo, hi)) => {
                        let mut buf = vec![0u8; (hi - lo) as usize];
                        mem.read(lo, &mut buf).map_err(|e| TraceError::Run {
                            pc,
                            why: format!("the written code at {:#x} reads back: {e:?}", e.addr),
                        })?;
                        code.insert(lo, buf);
                        run = (a != u64::MAX).then(|| (a, a + 1));
                    }
                    None => run = (a != u64::MAX).then(|| (a, a + 1)),
                }
            }
            return Ok(Trace {
                stop: pc,
                steps: steps + 1,
                code,
            });
        }
        if let Flow::Trap(code) = out.flow {
            pc = deliver(pc, code, state).ok_or(TraceError::Trap { pc, code })?;
            continue;
        }
        pc = out.next;
    }
    Err(TraceError::Bound(bound))
}
#[cfg(test)]
mod tests {
    use super::*;
    use relift_guest::toy::{Toy, word};
    use relift_ir::interp::{FlatMemory, NoDevices, NoIntrinsics};

    /// A start-up that copies a two-word routine to 0x200, patches its
    /// second word, then reaches the stop event (`trap 7`): the routine's
    /// final bytes come back, at their destination.
    fn program() -> FlatMemory {
        let code: Vec<[u8; 4]> = vec![
            word(0x04, 0, 0x0100), // li r0, 0x100 (the routine)
            word(0x0a, 1, 0x0000), // ld r1, [r0]
            word(0x04, 2, 0x0200), // li r2, 0x200
            word(0x0b, 1, 0x0002), // st r1, [r2]
            word(0x04, 1, 0x0003), // li r1, 3 (`ret`, a patch)
            word(0x09, 2, 0x0004), // addi r2, 4
            word(0x0b, 1, 0x0002), // st r1, [r2] (overwrites word 2 of the copy, and the next word)
            word(0x08, 0, 0x0007), // trap 7: the stop event
        ];
        let mut bytes = vec![0u8; 0x1000];
        for (i, w) in code.iter().enumerate() {
            bytes[i * 4..i * 4 + 4].copy_from_slice(w);
        }
        bytes[0x100..0x104].copy_from_slice(&word(0x04, 3, 0x1234));
        bytes[0x104..0x108].copy_from_slice(&word(0x00, 0, 0));
        FlatMemory { base: 0, bytes }
    }

    fn run(bound: u64, watch: &[(u64, u64)]) -> Result<Trace, TraceError> {
        let mut mem = program();
        let mut st = State::new(Toy.regs().len());
        boot_trace(
            &Toy,
            0,
            BootMachine {
                state: &mut st,
                mem: &mut mem,
                intrinsics: &mut NoIntrinsics,
                devices: &mut NoDevices,
            },
            watch,
            &mut |_, b, _| matches!(b.exit.flow, Flow::Trap(7)),
            bound,
        )
    }

    #[test]
    fn the_code_a_start_up_writes_comes_back_at_its_destination() {
        let t = run(100, &[(0x200, 0x300)]).expect("reaches the stop");
        assert_eq!(t.stop, 0x1c);
        assert_eq!(t.steps, 8);
        let mut want = Vec::new();
        want.extend_from_slice(&word(0x04, 3, 0x1234));
        want.extend_from_slice(&word(0x03, 0, 0));
        want.extend_from_slice(&[0u8; 4]);
        assert_eq!(t.code, BTreeMap::from([(0x200, want)]));
    }

    #[test]
    fn writes_outside_the_watched_ranges_are_not_code() {
        let t = run(100, &[(0x800, 0x900)]).expect("reaches the stop");
        assert!(t.code.is_empty());
    }

    #[test]
    fn the_same_image_gives_the_same_trace() {
        assert_eq!(run(100, &[(0, 0x1000)]), run(100, &[(0, 0x1000)]));
    }

    #[test]
    fn a_bound_before_the_stop_is_a_failure_not_a_result() {
        assert_eq!(run(5, &[(0x200, 0x300)]), Err(TraceError::Bound(5)));
    }
}
