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
    pub(crate) relocatable: bool,
}

impl Gekko {
    /// The Wii uses the same 32-bit supervisor frontend with Broadway's PVR.
    #[must_use]
    pub fn broadway() -> Self {
        Self {
            cpu: Ppc::new(Profile::Broadway, false).supervisor(),
            relocatable: false,
        }
    }
}

impl Default for Gekko {
    fn default() -> Gekko {
        Gekko {
            cpu: Ppc::new(Profile::Gekko, false).supervisor(),
            relocatable: false,
        }
    }
}

/// The intrinsic after an MSR write: ends the budget when the write lets
/// a pending interrupt in (`rl_gc_msr_written`).
pub const MSR_WRITTEN: &str = "gc.msr_written";
/// After rfi writes MSR (the value as its one argument): the run layer's
/// rl_gc_rfi_written.
pub const RFI_WRITTEN: &str = "gc.rfi_written";

/// Identity on the loaded word; generated code can also advance its clock.
pub const POLL_ZERO: &str = "gc.poll_zero";

/// Recognize lwz rT,d(rA); cmplwi rT,0; beq -8. With a stable base the
/// same zero will be loaded until the next scheduler event. No linking,
/// count register, address updates or instructions with other effects.
fn poll_zero(bytes: &[u8], b: &mut Block) {
    let Some(words) = bytes.first_chunk::<12>() else {
        return;
    };
    let [op, regs, _, _, 0x28, cmp, 0, 0, 0x41, 0x82, 0xff, 0xf8] = *words else {
        return;
    };
    let dest = (op & 3) << 3 | regs >> 5;
    if op >> 2 != 32 || dest != cmp || dest == regs & 31 {
        return;
    }
    let Some(addr) = b.insts.iter().find_map(|i| match i.op {
        Op::IoLoad { addr, .. } => Some(addr),
        _ => None,
    }) else {
        return;
    };
    let Some(Op::Set(reg, value)) = b.insts.last().map(|i| &i.op) else {
        return;
    };
    let (reg, value) = (*reg, *value);
    let width = b.insts[value.index()].width;
    b.insts.pop();
    let result = relift_ir::Value(b.insts.len() as u32);
    b.insts.push(Inst {
        op: Op::intrinsic(POLL_ZERO, vec![addr, value]),
        width,
    });
    b.insts.push(Inst {
        op: Op::Set(reg, result),
        width: None,
    });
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
    fn code_base(&self) -> Option<&str> {
        self.relocatable.then_some("RL_GC_REL_BASE")
    }

    fn granule(&self) -> u64 {
        self.cpu.granule()
    }

    fn plausible_entry(&self, module: &relift_guest::Module, addr: u64) -> bool {
        crate::program::plausible_entry(module, addr)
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
        poll_zero(bytes, &mut b);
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
        // It gets the value written: lifted code stores an instruction's
        // registers after its intrinsics, so MSR itself is still the old one.
        // rfi gets its own check: its block's exit sync point is at its
        // target (SRR0), where an interrupt it lets in is taken outside an
        // interrupt entry; inside one, the run layer's close takes it.
        if let Some(msr) = b.insts.iter().rev().find_map(|i| match i.op {
            Op::Set(r, v) if r == relift_cpu_ppc::regs::MSR => Some(v),
            _ => None,
        }) {
            let name = if word.is_some_and(is_rfi) {
                RFI_WRITTEN
            } else {
                MSR_WRITTEN
            };
            b.insts.push(Inst {
                op: Op::intrinsic(name, vec![msr]),
                width: None,
            });
        }
        // A cycle per instruction (inferred).
        b.insts.push(Inst {
            op: Op::Tick(1),
            width: None,
        });
        // A sync point after every instruction, where the scheduler runs the
        // devices and takes the interrupts, so an event lands on the
        // instruction it is due at, as on the 750. (A check per straight-line
        // run with a per-instruction slow path is planned in core/emit;
        // GAPS.md, "Sync points per straight-line run".)
        b.insts.push(Inst {
            op: Op::Sync,
            width: None,
        });
        Ok(b)
    }

    fn guarded_body(
        &self,
        b: &Block,
        raw: u64,
        local: fn(Reg) -> String,
    ) -> Option<(String, String)> {
        use relift_cpu_ppc::regs::{MSR, fpr, gpr, gqr, ps1};
        let word = u32::try_from(raw).ok()?;
        if word >> 26 == 4 && word & 1 == 0 {
            return paired_body(b, word, local);
        }
        let load = match word >> 26 {
            56 => true,
            60 => false,
            _ => return None,
        };
        let base = gpr(((word >> 16) & 31) as u8);
        let q = gqr(((word >> 12) & 7) as u8);
        let d = ((word >> 21) & 31) as u8;
        let lanes = [fpr(d), ps1(d)];
        // Require the unmodified live operands: a specialized block can
        // have constant-folded reads or dead destination registers.
        let reads = |r| b.insts.iter().any(|i| matches!(i.op, Op::Get(x) if x == r));
        if word & 0x8000 != 0
            || base == gpr(0)
            || !reads(base)
            || !reads(q)
            || !reads(MSR)
            || !lanes.iter().all(|&r| {
                if load {
                    b.insts
                        .iter()
                        .any(|i| matches!(i.op, Op::Set(x, _) if x == r))
                } else {
                    reads(r)
                }
            })
        {
            return None;
        }
        // The type (not scale) chooses float. Test the live GQR, including
        // after mtspr and scheduler re-entry, never an assumed GQR0 reset.
        let offset = (word & 0xfff ^ 0x800).wrapping_sub(0x800);
        let addr = format!("(uint32_t)({} + {offset:#x}u)", local(base));
        let mask = if load { 0x70000 } else { 7 };
        let guard = format!(
            "({} & 8192u) && !({} & {mask:#x}u) && {addr} - {MEM1_CACHED:#x}u <= {:#x}u",
            local(MSR),
            local(q),
            MEM1_SIZE - 8
        );
        let [a, b] = lanes.map(local);
        let body = if load {
            format!("{a} = rl_gc_psq_read(mem, {addr}); {b} = rl_gc_psq_read(mem, {addr} + 4u);")
        } else {
            format!("rl_gc_psq_write(mem, {addr}, {a}); rl_gc_psq_write(mem, {addr} + 4u, {b});")
        };
        Some((
            guard,
            format!(
                "c->time.budget = {BUDGET}; rl_gc_psq_clock(); {BUDGET} = c->time.budget; {body}"
            ),
        ))
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/ppc/abi.h", "relift/gc/run.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        self.cpu.home(reg)
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        if self.relocatable
            && let [at] = args
            && let Some(expr) = super::program::rel::operand(name, at)
        {
            return Some(expr);
        }
        if let (MSR_WRITTEN | RFI_WRITTEN, [msr]) = (name, args) {
            let f = if name == RFI_WRITTEN {
                "rl_gc_rfi_written"
            } else {
                "rl_gc_msr_written_v2"
            };
            return Some(format!(
                "({BUDGET} = {f}(c, {BUDGET}, (uint64_t)({msr})), 0)"
            ));
        }
        // The quantized loads and stores (and the byte-wise ones) reach the
        // machine's devices too: psq_st to the gather pipe is how libogc
        // sends vertices.
        match (name, args) {
            (POLL_ZERO, [addr, word]) => Some(format!(
                "(RL_E_BP_ARMED() ? ({word}) : ({BUDGET} = rl_gc_poll_budget({BUDGET}, {addr}, {word}), ({word})))"
            )),
            (relift_cpu_ppc::lift::LOAD_IF, [g, a, n]) => Some(format!(
                "rl_gc_load_if(c, mem, (unsigned)({g}), (uint64_t)({a}), (unsigned)({n}))"
            )),
            (relift_cpu_ppc::lift::STORE_IF, [g, a, v, n]) => Some(format!(
                "rl_gc_store_if(c, mem, (unsigned)({g}), (uint64_t)({a}), (rl_u128)({v}), (unsigned)({n}))"
            )),
            _ => self.cpu.intrinsic(name, args),
        }
    }

    fn clocked_intrinsic(&self, name: &str) -> bool {
        matches!(name, MSR_WRITTEN | RFI_WRITTEN | POLL_ZERO)
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        static LIST: std::sync::OnceLock<Vec<IntrinsicSig>> = std::sync::OnceLock::new();
        LIST.get_or_init(|| {
            let mut v = Gekko::default().cpu.intrinsic_list().to_vec();
            v.extend(
                super::program::rel::OPERANDS
                    .iter()
                    .map(|&name| IntrinsicSig {
                        name,
                        args: 1,
                        result: true,
                    }),
            );
            for name in [MSR_WRITTEN, RFI_WRITTEN] {
                v.push(IntrinsicSig {
                    name,
                    args: 1,
                    result: false,
                });
            }
            v.push(IntrinsicSig {
                name: POLL_ZERO,
                args: 2,
                result: true,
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
        Ppc::guard_at(code, pc, insn, self.code_base())
    }
}

// Non-record paired add, multiply and multiply-add. The helper commits both
// destination lanes and FPSCR together, or leaves all three untouched.
fn paired_body(b: &Block, word: u32, local: fn(Reg) -> String) -> Option<(String, String)> {
    use relift_cpu_ppc::regs::{FPSCR, MSR, fpr, ps1};
    let pair = |shift: u32| {
        let n = ((word >> shift) & 31) as u8;
        [fpr(n), ps1(n)]
    };
    let dst = pair(21);
    let a = pair(16);
    let add = pair(11);
    let mut factor = pair(6);
    let op = (word >> 1) & 31;
    let madd = match op {
        12 | 13 | 25 => false,
        14 | 15 | 21 | 29 => true,
        _ => return None,
    };
    if matches!(op, 12..=15) {
        factor = [factor[(op & 1) as usize]; 2];
    }
    let reads = |r| b.insts.iter().any(|i| matches!(i.op, Op::Get(x) if x == r));
    let sets = |r| {
        b.insts
            .iter()
            .any(|i| matches!(i.op, Op::Set(x, _) if x == r))
    };
    if !reads(MSR)
        || !reads(FPSCR)
        || !sets(FPSCR)
        || !dst.into_iter().all(sets)
        || !a.into_iter().all(reads)
        || (op != 21 && !factor.into_iter().all(reads))
        || (madd && !add.into_iter().all(reads))
    {
        return None;
    }
    let [a0, a1] = a.map(local);
    let [b0, b1] = if madd {
        add.map(local)
    } else {
        [String::from("0"), String::from("0")]
    };
    let [c0, c1] = if op == 21 {
        [(); 2].map(|()| String::from("UINT64_C(0x3ff0000000000000)"))
    } else {
        factor.map(local)
    };
    let [d0, d1] = dst.map(local);
    let guard = format!(
        "({} & 8192u) && rl_gc_ps({}, {a0}, {a1}, {c0}, {c1}, {b0}, {b1}, &{d0}, &{d1}, &{})",
        local(MSR),
        u8::from(madd),
        local(FPSCR)
    );
    Some((guard, String::new()))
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
    fn paired_arithmetic_keeps_the_fp_trap_and_record_forms() {
        let fe = Gekko::default();
        for word in [
            0x11a9_681e,
            0x1186_0018,
            0x1022_182a,
            0x1022_0132,
            0x1022_193a,
        ] {
            let fast =
                |word| fe.guarded_body(&lift(word), u64::from(word), |r| format!("r{}", r.index()));
            let (guard, _) = fast(word).unwrap();
            assert!(guard.starts_with("(r274 & 8192u) && rl_gc_ps("));
            assert!(guard.ends_with("&r102)"));
            assert!(fast(word | 1).is_none());
        }
    }

    #[test]
    fn float_pairs_use_the_live_gqr_and_leave_other_forms_checked() {
        let fe = Gekko::default();
        for word in [0xe003_0000, 0xf185_0000, 0xe003_3ffc] {
            let b = lift(word);
            let (guard, body) = fe
                .guarded_body(&b, u64::from(word), |r| format!("r{}", r.index()))
                .unwrap();
            assert!(guard.contains("r274") && guard.contains("0x80000000"));
            assert!(guard.contains(if word == 0xe003_3ffc { "r138" } else { "r135" }));
            assert!(body.contains(if word >> 26 == 56 {
                "rl_gc_psq_read"
            } else {
                "rl_gc_psq_write"
            }));
        }
        for word in [0xe003_8000, 0xe403_0000, 0xf585_0000, 0x8064_0010] {
            assert!(
                fe.guarded_body(&lift(word), u64::from(word), |_| String::new())
                    .is_none()
            );
        }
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
    fn only_a_stable_word_poll_can_skip_whole_iterations() {
        let skips = |words: &[u32]| {
            let bytes: Vec<_> = words.iter().flat_map(|w| w.to_be_bytes()).collect();
            let b = Gekko::default().lift(&bytes, 0x8000_3100).expect("lifts");
            b.verify().expect("verifies");
            b.insts
                .iter()
                .any(|i| matches!(&i.op, Op::Intrinsic(call) if call.name == "gc.poll_zero"))
        };
        // lwz r3,16(r4); cmplwi r3,0; beq -8
        let poll = [0x8064_0010, 0x2803_0000, 0x4182_fff8];
        assert!(skips(&poll));
        assert!(!skips(&poll[..2]));
        for (index, replacement) in [
            (0, 0x8063_0010), // the load changes its own address
            (0, 0x8464_0010), // lwzu updates the base
            (1, 0x2804_0000), // compares another register
            (1, 0x2803_0001), // compares against one
            (2, 0x4182_fff9), // updates LR
            (2, 0x4182_fffc), // repeats only the compare
        ] {
            let mut other = poll;
            other[index] = replacement;
            assert!(!skips(&other));
        }
    }

    /// The emitter stores an instruction's registers after its intrinsics,
    /// so the MSR-written check gets the value mtmsr writes, not MSR.
    #[test]
    fn the_msr_written_check_receives_the_value_mtmsr_writes() {
        let b = lift(0x7C80_0124); // mtmsr r4
        let set = b
            .insts
            .iter()
            .find_map(|i| match i.op {
                Op::Set(r, v) if r == relift_cpu_ppc::regs::MSR => Some(v),
                _ => None,
            })
            .expect("mtmsr sets MSR");
        let call = b
            .insts
            .iter()
            .find_map(|i| match &i.op {
                Op::Intrinsic(call) if call.name == MSR_WRITTEN => Some(call.args.clone()),
                _ => None,
            })
            .expect("the check");
        assert_eq!(call, [set]);
        assert_eq!(
            Gekko::default()
                .intrinsic(MSR_WRITTEN, &["v7".into()])
                .as_deref(),
            Some("(budget = rl_gc_msr_written_v2(c, budget, (uint64_t)(v7)), 0)")
        );
    }

    /// rfi sets MSR from SRR1 and gets its own check: outside an interrupt
    /// entry the block's exit sync point, at the rfi's target (SRR0), takes
    /// an interrupt the new MSR lets in; inside one the entry's close does.
    #[test]
    fn rfi_checks_the_msr_it_writes_with_the_rfi_check() {
        let b = lift(0x4C00_0064);
        let names: Vec<_> = b
            .insts
            .iter()
            .filter_map(|i| match &i.op {
                Op::Intrinsic(call) => Some(call.name),
                _ => None,
            })
            .collect();
        assert!(names.contains(&RFI_WRITTEN));
        assert!(!names.contains(&MSR_WRITTEN));
        assert_eq!(
            Gekko::default()
                .intrinsic(RFI_WRITTEN, &["v3".into()])
                .as_deref(),
            Some("(budget = rl_gc_rfi_written(c, budget, (uint64_t)(v3)), 0)")
        );
        assert!(Gekko::default().clocked_intrinsic(RFI_WRITTEN));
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
