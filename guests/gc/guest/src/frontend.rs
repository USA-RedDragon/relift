//! The Gekko frontend of the GameCube guest: `relift-cpu-ppc`'s, reshaped
//! for the runtime's GameCube layer (`runtime/guests/gc`).
//!
//! Every plain load and store becomes an I/O access whose class the address
//! map ([`io_map`]) gives: MEM1's cached window (0x80000000) is plain memory
//! in the host window, anything else (the uncached window at 0xC0000000,
//! the device registers, the locked cache later) goes to the machine
//! through `rl_gc_cpu_read` and `rl_gc_cpu_write`. Exclusive accesses
//! (`lwarx`, `stwcx.`) stay plain memory accesses: the SDKs use them only
//! on MEM1. A branch to itself (`b .`) ends in the trap [`HALT`]: with
//! interrupts off the CPU never leaves it, so the runtime ends the run there
//! (`rl_gc_halt`). This guest does not deliver interrupts yet; once it does,
//! the same trap with MSR[EE] set becomes an idle wait that skips the clock
//! to the next device event. Everything else is the PowerPC frontend's.

use relift_cpu_ppc::{Ppc, Profile};
use relift_guest::{BUDGET, Frontend, Home, IntrinsicSig, LiftFailure, ReturnLink};
use relift_ir::{
    AddrClass, Block, Exit, Flow, FpOp, Inst, IoKind, IoMap, IoRange, Next, Op, Order, Reg,
    RegFile, Width,
};

/// The first address of MEM1's cached window.
pub const MEM1_CACHED: u64 = 0x8000_0000;
/// Bytes of MEM1.
pub const MEM1_SIZE: u64 = 0x180_0000;

/// The trap of a branch to itself (`b .`): the CPU halts there.
pub const HALT: u32 = 0x400;

/// The word of `b .`.
const BRANCH_TO_SELF: u32 = 0x4800_0000;

/// The address map: MEM1's cached window is memory, everything else the
/// machine's.
#[must_use]
pub fn io_map() -> IoMap {
    IoMap {
        ranges: vec![IoRange {
            first: MEM1_CACHED,
            last: MEM1_CACHED + MEM1_SIZE - 1,
            read: AddrClass::Memory,
            write: AddrClass::Memory,
        }],
        default: AddrClass::Device,
    }
}

/// The GameCube frontend: Gekko in its own (32-bit) mode.
#[derive(Clone, Copy, Debug)]
pub struct Gekko {
    cpu: Ppc,
}

impl Default for Gekko {
    fn default() -> Gekko {
        Gekko {
            cpu: Ppc::new(Profile::Gekko, false).supervisor(),
        }
    }
}

/// The intrinsic after an MSR write: ends the budget when the write lets
/// a pending interrupt in (`rl_gc_msr_written`).
pub const MSR_WRITTEN: &str = "gc.msr_written";

/// Whether `b`, the instruction at `pc`, ends in a sync point (see
/// [`Gekko::lift`]).
fn needs_sync(b: &Block, pc: u64) -> bool {
    let falls_through = matches!(
        (b.exit.flow, b.exit.next),
        (Flow::Jump, Next::Const(t)) if t == pc + u64::from(b.len)
    );
    if !falls_through {
        return true;
    }
    b.insts.iter().any(|i| match i.op {
        Op::Set(r, _) => r == relift_cpu_ppc::regs::MSR,
        Op::IoStore { addr, .. } => !matches!(
            relift_analyze_base(b, addr),
            Some(r) if r == relift_cpu_ppc::regs::gpr(1)
        ),
        Op::Intrinsic(_) => true,
        _ => false,
    })
}

/// The register an address is that register plus a constant of, through
/// the width conversions PowerPC addresses take (Extract and Ext).
fn relift_analyze_base(b: &Block, v: relift_ir::Value) -> Option<Reg> {
    match &b.insts[v.index()].op {
        Op::Get(r) => Some(*r),
        Op::Bin(relift_ir::BinOp::Add | relift_ir::BinOp::Sub, x, y)
            if matches!(b.insts[y.index()].op, Op::Const(_)) =>
        {
            relift_analyze_base(b, *x)
        }
        Op::Ext(_, x) | Op::Extract(x, 0) => relift_analyze_base(b, *x),
        _ => None,
    }
}

/// Whether `w` is `rfi` (primary opcode 19, extended 50).
fn is_rfi(w: u32) -> bool {
    w >> 26 == 19 && (w >> 1) & 0x3FF == 50
}

/// Turns the plain loads and stores of `b` into I/O accesses the map
/// classifies.
fn route(b: &mut Block) {
    for i in &mut b.insts {
        i.op = match i.op {
            Op::Load {
                addr,
                endian,
                order: Order::Plain,
            } => Op::IoLoad {
                addr,
                endian,
                kind: IoKind::Any,
            },
            Op::Store {
                addr,
                value,
                endian,
                order: Order::Plain,
            } => Op::IoStore {
                addr,
                value,
                endian,
                kind: IoKind::Any,
            },
            ref o => o.clone(),
        };
    }
}

impl Frontend for Gekko {
    fn granule(&self) -> u64 {
        self.cpu.granule()
    }

    fn regs(&self) -> RegFile {
        self.cpu.regs()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        self.cpu.stack_pointer()
    }

    fn link_register(&self) -> Option<Reg> {
        self.cpu.link_register()
    }

    fn preserved(&self) -> Vec<Reg> {
        self.cpu.preserved()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let mut b = self.cpu.lift(bytes, pc)?;
        route(&mut b);
        let word = bytes
            .get(..4)
            .map(|w| u32::from_be_bytes([w[0], w[1], w[2], w[3]]));
        if word == Some(BRANCH_TO_SELF) {
            b.exit = Exit {
                flow: Flow::Trap(HALT),
                next: Next::Const(pc),
            };
        }
        // rfi returns from the host call an interrupt entry opened
        // (runtime/guests/gc/run, rl_gc_irq): to the pc the entry was given
        // it closes it, elsewhere it is a thread switch.
        if word.is_some_and(is_rfi) {
            b.exit.flow = Flow::Return;
        }
        // An MSR write that enables an interrupt already pending is taken at
        // the next instruction: the intrinsic ends the budget then, so the
        // sync point below enters it (as hardware does after mtmsr).
        if b.insts
            .iter()
            .any(|i| matches!(i.op, Op::Set(r, _) if r == relift_cpu_ppc::regs::MSR))
        {
            b.insts.push(Inst {
                op: Op::intrinsic(MSR_WRITTEN, Vec::new()),
                width: None,
            });
        }
        // A cycle per instruction (inferred).
        b.insts.push(Inst {
            op: Op::Tick(1),
            width: None,
        });
        // A sync point, where the scheduler runs the devices and takes the
        // interrupts, after the instructions that can change what is
        // pending or allowed, or that leave the straight-line run: a
        // transfer or trap, an MSR write, a store that may reach a device
        // (not through r1, the stack). Between them nothing the guest can
        // see depends on when an interrupt is taken, so it is taken at the
        // next of these points (docs/abi.md, "The Gekko").
        if needs_sync(&b, pc) {
            b.insts.push(Inst {
                op: Op::Sync,
                width: None,
            });
        }
        Ok(b)
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/ppc/abi.h", "relift/gc/run.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        self.cpu.home(reg)
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        if name == MSR_WRITTEN {
            return Some(format!("({BUDGET} = rl_gc_msr_written(c, {BUDGET}), 0)"));
        }
        self.cpu.intrinsic(name, args)
    }

    fn clocked_intrinsic(&self, name: &str) -> bool {
        name == MSR_WRITTEN
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        static LIST: std::sync::OnceLock<Vec<IntrinsicSig>> = std::sync::OnceLock::new();
        LIST.get_or_init(|| {
            let mut v = Gekko::default().cpu.intrinsic_list().to_vec();
            v.push(IntrinsicSig {
                name: MSR_WRITTEN,
                args: 0,
                result: false,
            });
            v
        })
    }

    fn trap(&self, code: u32) -> String {
        if code == HALT {
            return "rl_gc_halt(c, mem)".into();
        }
        self.cpu.trap(code)
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        self.cpu.undefined(pc, insn)
    }

    fn monitor(&self) -> &'static str {
        self.cpu.monitor()
    }

    fn preempt_resume_fn(&self) -> &'static str {
        self.cpu.preempt_resume_fn()
    }

    fn preempt_clock(&self) -> Option<&'static str> {
        self.cpu.preempt_clock()
    }

    fn return_link(&self) -> Option<ReturnLink> {
        self.cpu.return_link()
    }

    fn fp(
        &self,
        op: FpOp,
        from: Width,
        to: Width,
        args: &[String],
        reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        self.cpu.fp(op, from, to, args, reg)
    }

    fn clock(&self) -> Option<&'static str> {
        Some("c->time")
    }

    fn io_calls(&self) -> (&'static str, &'static str) {
        ("rl_gc_cpu_read", "rl_gc_cpu_write")
    }

    fn fp_state(&self) -> Vec<Reg> {
        self.cpu.fp_state()
    }

    fn guard_state(&self, code: u32) -> Option<Reg> {
        self.cpu.guard_state(code)
    }

    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        self.cpu.guard_slow(code, pc, insn)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn lift(word: u32) -> Block {
        let b = Gekko::default()
            .lift(&word.to_be_bytes(), 0x8000_3100)
            .expect("lifts");
        b.verify().expect("verifies");
        b
    }

    #[test]
    fn plain_loads_and_stores_go_through_the_map() {
        let lwz = lift(0x8064_0010); // lwz r3, 16(r4)
        assert!(lwz.insts.iter().any(|i| matches!(
            i.op,
            Op::IoLoad {
                kind: IoKind::Any,
                ..
            }
        )));
        assert!(!lwz.insts.iter().any(|i| matches!(i.op, Op::Load { .. })));
        let stw = lift(0x9064_0010); // stw r3, 16(r4)
        assert!(stw.insts.iter().any(|i| matches!(
            i.op,
            Op::IoStore {
                kind: IoKind::Any,
                ..
            }
        )));
        let lwarx = lift(0x7C60_2028); // lwarx r3, 0, r4
        assert!(
            !lwarx
                .insts
                .iter()
                .any(|i| matches!(i.op, Op::IoLoad { .. })),
            "an exclusive load stays a memory access"
        );
    }

    #[test]
    fn a_branch_to_itself_halts() {
        let b = lift(BRANCH_TO_SELF);
        assert_eq!(b.exit.flow, Flow::Trap(HALT));
        assert_eq!(b.exit.next, Next::Const(0x8000_3100));
        assert_eq!(Gekko::default().trap(HALT), "rl_gc_halt(c, mem)");
        let back = lift(0x4BFF_FFFC); // b . - 4
        assert_eq!(back.exit.flow, Flow::Jump);
    }

    #[test]
    fn the_map_keeps_only_the_cached_mem1_window_as_memory() {
        let m = io_map();
        assert_eq!(m.class_of(0x8000_3100, false), AddrClass::Memory);
        assert_eq!(m.class_of(0x817F_FFFF, false), AddrClass::Memory);
        assert_eq!(m.class_of(0x8180_0000, false), AddrClass::Device);
        assert_eq!(m.class_of(0xC000_3100, false), AddrClass::Device);
        assert_eq!(m.class_of(0xCC00_6800, true), AddrClass::Device);
    }

    #[test]
    fn device_accesses_call_the_gamecube_machine() {
        let f = Gekko::default();
        assert_eq!(f.io_calls(), ("rl_gc_cpu_read", "rl_gc_cpu_write"));
        assert_eq!(f.clock(), Some("c->time"));
        assert!(f.abi_headers().contains(&"relift/gc/run.h"));
    }
}
