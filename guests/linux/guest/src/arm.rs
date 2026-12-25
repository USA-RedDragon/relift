//! The frontend of 32-bit Arm EABI Linux programs (armel): ARMv6K (ARM11
//! MPCore) in ARM state with VFPv2, lifted through `relift-cpu-arm32`'s
//! [`Profile::V6k`] and reshaped for the runtime's Linux layer
//! (`runtime/guests/linux/arch_arm.c`):
//!
//! - `SVC` is a trap whose code is the address of the next instruction (the
//!   system call number is in r7; the EABI ignores the immediate), which
//!   `rl_lx_arm_svc` stores before it enters the system call layer;
//! - `MRC p15,0,Rt,c13,c0,3` (TPIDRURO) reads the thread pointer that
//!   `set_tls` and `CLONE_SETTLS` set (`rl_lx_arm_tls`); the CP15 barrier
//!   operations (c7, c10, 4 and 5; c7, c5, 4) are fences, any other CP15
//!   access stops the program with a report;
//! - LDREX/STREX (all widths) and CLREX go through the runtime's exclusive
//!   monitor (`rl_lx_arm_excl_load`, `rl_lx_arm_excl_store`);
//! - loads and stores reach guest memory directly; the lifter's cycle
//!   counts and sync points are dropped;
//! - a call opens a host frame for its return address (`rl_lx_arm_call`),
//!   so the callee's return (a computed jump to LR) returns from it, as on
//!   the other arm32 guests; in trampoline mode a call is a jump and opens
//!   none, and every return goes through dispatch.
//!
//! Thumb code is not lifted yet: a jump into Thumb state misses dispatch and
//! stops with a report.

use relift_cpu_arm32::decode::Profile;
use relift_cpu_arm32::lift::{self, COND_FAIL, LiftError, VFP_VECTOR};
use relift_cpu_arm32::regs;
use relift_guest::{Frontend, Home, IntrinsicSig, LiftFailure};
use relift_ir::{Block, CryptoOp, Exit, Flow, FpOp, Inst, Next, Op, Reg, RegFile, Value, Width};

/// The CP15 key (`relift-cpu-arm32`'s coproc bit 0, opc1, CRn, CRm, opc2
/// from bit 14 down) of TPIDRURO, c13 c0 3.
pub const TLS_KEY: u32 = 1 << 14 | 13 << 7 | 3;

/// The CP15 keys of the ARMv6 barrier operations a user program may run:
/// c7 c10 5 (data memory barrier), c7 c10 4 (data synchronization
/// barrier) and c7 c5 4 (flush prefetch buffer).
pub const BARRIER_KEYS: [u32; 3] = [
    1 << 14 | 7 << 7 | 10 << 3 | 5,
    1 << 14 | 7 << 7 | 10 << 3 | 4,
    1 << 14 | 7 << 7 | 5 << 3 | 4,
];

const EXCL_LOAD: &str = "arm.excl_load";
const EXCL_STORE: &str = "arm.excl_store";
const CLREX: &str = "arm.clrex";
const YIELD: &str = "arm.yield";
const WFE: &str = "arm.wfe";
const WFI: &str = "arm.wfi";
const SEV: &str = "arm.sev";
const CP_READ: &str = "arm.cp_read";
const CP_WRITE: &str = "arm.cp_write";
const CP_READ64: &str = "arm.cp_read64";
const CP_WRITE64: &str = "arm.cp_write64";
const FPEXC_READ: &str = "arm.fpexc_read";
const FPEXC_WRITE: &str = "arm.fpexc_write";
/// The intrinsic a TPIDRURO read becomes.
pub const TLS: &str = "lxarm.tls";
/// The intrinsic a CP15 barrier write becomes: its condition.
pub const FENCE: &str = "lxarm.fence";
/// The intrinsic a call ends with: its return address, for the CPU layer's
/// stack of open host frames.
pub const CALL: &str = "arm32.call";

static INTRINSICS: &[IntrinsicSig] = &[
    sig(EXCL_LOAD, 2, true),
    sig(EXCL_STORE, 3, true),
    sig(CLREX, 1, false),
    sig(YIELD, 1, false),
    sig(WFE, 1, false),
    sig(WFI, 1, false),
    sig(SEV, 1, false),
    sig(CP_READ, 1, true),
    sig(CP_WRITE, 3, false),
    sig(CP_READ64, 1, true),
    sig(CP_WRITE64, 3, false),
    sig(FPEXC_READ, 0, true),
    sig(FPEXC_WRITE, 2, false),
    sig(TLS, 0, true),
    sig(FENCE, 1, false),
    sig(CALL, 1, false),
];

const fn sig(name: &'static str, args: usize, result: bool) -> IntrinsicSig {
    IntrinsicSig { name, args, result }
}

/// `EF_ARM_ABI_FLOAT_HARD`: the program passes floating-point arguments in
/// VFP registers (armhf).
pub const EF_ARM_ABI_FLOAT_HARD: u32 = 0x400;

/// The frontend of 32-bit Arm EABI Linux programs, for the CPU profile the
/// program is built for.
#[derive(Clone, Copy, Debug)]
pub struct ArmLinux {
    /// The profile the instructions are lifted for.
    pub profile: Profile,
}

impl Default for ArmLinux {
    fn default() -> ArmLinux {
        ArmLinux {
            profile: Profile::V6k,
        }
    }
}

/// The profile of a program from its ELF header flags `flags` and its
/// `Tag_CPU_arch` attribute `arch`: ARMv4 to ARMv6K soft-float programs
/// lift on ARMv6K, whose instructions are a superset of theirs.
///
/// # Errors
///
/// The program is not EABI version 5, uses the hard-float ABI, or is built
/// for an architecture with Thumb-2 (ARMv6T2, ARMv7 and later), which the
/// ARMv6K profile does not lift.
pub fn profile_of(flags: u32, arch: Option<u8>) -> Result<Profile, String> {
    if flags >> 24 != 5 {
        return Err(format!(
            "an Arm program of EABI version {} (e_flags {flags:#x}); only EABI version 5 runs",
            flags >> 24
        ));
    }
    if flags & EF_ARM_ABI_FLOAT_HARD != 0 {
        return Err("a hard-float (armhf) Arm program; only soft-float (armel) runs yet".into());
    }
    match arch {
        None | Some(0..=7 | 9) => Ok(Profile::V6k),
        Some(a) => Err(format!(
            "an Arm program built for Tag_CPU_arch {a} (ARMv6T2, ARMv7 or later); only ARMv4 to ARMv6K run yet"
        )),
    }
}

impl ArmLinux {
    /// The frontend of the program whose executable is `o`.
    ///
    /// # Errors
    ///
    /// As [`profile_of`].
    pub fn for_object(o: &relift_objfile::Object) -> Result<ArmLinux, String> {
        profile_of(o.flags, o.arm_cpu_arch).map(|profile| ArmLinux { profile })
    }
}

fn is_const(b: &Block, v: Value, want: u32) -> bool {
    matches!(b.insts[v.index()].op, Op::Const(k) if k.get() == u128::from(want))
}

/// Keeps the instructions of `b` whose op `want` takes, renumbering the
/// values the rest read; a dropped instruction gives no value a kept one
/// reads.
fn keep(b: &mut Block, want: impl Fn(&Op) -> bool) {
    let old = std::mem::take(&mut b.insts);
    let mut map: Vec<Value> = Vec::with_capacity(old.len());
    for inst in old {
        if !want(&inst.op) {
            map.push(Value(u32::MAX));
            continue;
        }
        let op = inst.op.map_values(&|v: &Value| map[v.index()]);
        b.insts.push(Inst {
            op,
            width: inst.width,
        });
        map.push(Value((b.insts.len() - 1) as u32));
    }
    let m = |v: Value| map[v.index()];
    b.exit.next = match b.exit.next {
        Next::Dynamic(v) => Next::Dynamic(m(v)),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => Next::Select {
            cond: m(cond),
            taken,
            not_taken,
        },
        next => next,
    };
}

/// Turns the TPIDRURO read into [`TLS`] and the barrier writes into [`FENCE`].
fn cp15(b: &mut Block) {
    for k in 0..b.insts.len() {
        let Op::Intrinsic(c) = &b.insts[k].op else {
            continue;
        };
        if c.name == CP_READ && c.args.len() == 1 && is_const(b, c.args[0], TLS_KEY) {
            b.insts[k].op = Op::intrinsic(TLS, Vec::new());
        } else if c.name == CP_WRITE
            && c.args.len() == 3
            && BARRIER_KEYS.iter().any(|&key| is_const(b, c.args[0], key))
        {
            let g = c.args[2];
            b.insts[k].op = Op::intrinsic(FENCE, vec![g]);
        }
    }
}

impl ArmLinux {
    /// Lifts the ARM-state instruction at `pc`, whose word is `word`.
    ///
    /// # Errors
    ///
    /// The instruction does not lift on ARMv6K.
    pub fn lift_word(&self, word: u32, pc: u32) -> Result<Block, LiftFailure> {
        let l =
            lift::lift_for(word, pc, false, self.profile).map_err(|e: LiftError| LiftFailure {
                insn: u64::from(word),
                message: e.to_string(),
            })?;
        let mut b = l.block;
        let fall = u64::from(pc) + 4;
        if b.exit.flow == (Flow::Call { ret: fall }) && b.exit.next == Next::Const(0x08) {
            keep(&mut b, |op| !matches!(op, Op::Set(..)));
            b.exit = Exit {
                next: Next::Const(fall),
                flow: Flow::Trap(fall as u32),
            };
        }
        cp15(&mut b);
        keep(&mut b, |op| {
            !matches!(op, Op::Tick(_) | Op::TickIf(..) | Op::Sync)
        });
        fall_edge(&mut b, fall);
        if let Flow::Call { ret } = b.exit.flow {
            let r = Value(b.insts.len() as u32);
            b.insts.push(Inst {
                op: Op::Const(relift_ir::Konst::new(u128::from(ret))),
                width: Some(Width::W32),
            });
            b.insts.push(Inst {
                op: Op::intrinsic(CALL, vec![r]),
                width: None,
            });
        }
        Ok(b)
    }
}

fn push(b: &mut Block, op: Op, width: Option<Width>) -> Value {
    b.insts.push(Inst { op, width });
    Value((b.insts.len() - 1) as u32)
}

/// A conditional jump (`bls`, `bxeq lr`, `ldmne sp!, {.., pc}`) leaves for
/// the condition guard's slow path when its condition fails, and goes on at
/// `fall` there. The exit names that edge too, so discovery keeps the next
/// instruction in the function: a constant target becomes a select of it
/// and `fall`, a computed one a select value with `fall` as its constant arm.
/// The guard stays, so the select's condition always holds at the exit.
fn fall_edge(b: &mut Block, fall: u64) {
    if b.exit.flow != Flow::Jump || b.exit.next == Next::Const(fall) {
        return;
    }
    let Some(fails) = b.insts.iter().find_map(|i| match i.op {
        Op::Guard(v, COND_FAIL) => Some(v),
        _ => None,
    }) else {
        return;
    };
    let one = push(b, Op::Const(relift_ir::Konst::new(1)), Some(Width::W1));
    let holds = push(
        b,
        Op::Bin(relift_ir::BinOp::Xor, fails, one),
        Some(Width::W1),
    );
    let pure = b.insts.iter().all(|i| match i.op {
        Op::Set(r, _) => r == regs::T,
        Op::Store { .. } | Op::Intrinsic(_) | Op::ClearExclusive | Op::Fence(_) => false,
        _ => true,
    });
    if pure {
        let mut sets = Vec::new();
        for i in &mut b.insts {
            match i.op {
                Op::Set(r, v) => {
                    sets.push((r, v));
                    *i = Inst {
                        op: Op::Const(relift_ir::Konst::new(0)),
                        width: Some(Width::W1),
                    };
                }
                Op::Guard(_, COND_FAIL) => {
                    *i = Inst {
                        op: Op::Const(relift_ir::Konst::new(0)),
                        width: Some(Width::W1),
                    };
                }
                _ => {}
            }
        }
        for (r, v) in sets {
            let old = push(b, Op::Get(r), Some(Width::W1));
            let new = push(b, Op::Select(holds, v, old), Some(Width::W1));
            push(b, Op::Set(r, new), None);
        }
    }
    select_exit(b, holds, fall);
}

/// Makes the exit of `b` go to `fall` when `holds` is 0.
fn select_exit(b: &mut Block, holds: Value, fall: u64) {
    b.exit.next = match b.exit.next {
        Next::Const(t) => Next::Select {
            cond: holds,
            taken: t,
            not_taken: fall,
        },
        Next::Dynamic(v) => {
            let k = push(
                b,
                Op::Const(relift_ir::Konst::new(u128::from(fall))),
                Some(Width::W32),
            );
            Next::Dynamic(push(b, Op::Select(holds, v, k), Some(Width::W32)))
        }
        next => next,
    };
}

fn field(r: Reg) -> String {
    let i = r.index();
    match i {
        0..=14 => format!("c->r[{i}]"),
        15 => "c->n".into(),
        16 => "c->z".into(),
        17 => "c->c".into(),
        18 => "c->v".into(),
        19 => "c->t".into(),
        20 => "c->m".into(),
        21 => "c->i".into(),
        22 => "c->f".into(),
        23 => "c->psr_rsvd".into(),
        24..=28 => format!("c->spsr[{}]", i - 24),
        29..=35 => format!("c->bank_usr[{}]", i - 29),
        36..=42 => format!("c->bank_fiq[{}]", i - 36),
        43 | 44 => format!("c->bank_irq[{}]", i - 43),
        45 | 46 => format!("c->bank_svc[{}]", i - 45),
        47 | 48 => format!("c->bank_abt[{}]", i - 47),
        49 | 50 => format!("c->bank_und[{}]", i - 49),
        51..=82 => format!("c->d[{}]", i - 51),
        83 => "c->fpscr_ctrl".into(),
        _ => "c->fpscr_stat".into(),
    }
}

impl Frontend for ArmLinux {
    /// The runtime's arm32 dispatch has a slot per halfword (Thumb code
    /// is halfword-aligned), so the granule is 2; ARM state code is
    /// word-aligned and a halfword address lifts as no instruction.
    fn granule(&self) -> u64 {
        2
    }

    fn regs(&self) -> RegFile {
        regs::regs_for(self.profile)
    }

    fn address_bits(&self) -> u32 {
        32
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::r(13))
    }

    fn link_register(&self) -> Option<Reg> {
        Some(regs::r(14))
    }

    fn preserved(&self) -> Vec<Reg> {
        (4..12).chain([13]).map(regs::r).collect()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        if pc & 3 != 0 {
            return Err(LiftFailure {
                insn: 0,
                message: format!("{pc:#010x} is not word-aligned (Thumb code does not lift yet)"),
            });
        }
        let Some(w) = bytes.get(..4) else {
            return Err(LiftFailure {
                insn: 0,
                message: format!("{pc:#010x} is outside the image"),
            });
        };
        self.lift_word(u32::from_le_bytes([w[0], w[1], w[2], w[3]]), pc as u32)
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/arm32/abi.h", "abi_arm.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        Home::Field(field(reg))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (EXCL_LOAD, [a, n]) => {
                format!("rl_lx_arm_excl_load(c, mem, (uint32_t)({a}), (unsigned)({n}))")
            }
            (EXCL_STORE, [a, n, v]) => format!(
                "rl_lx_arm_excl_store(c, mem, (uint32_t)({a}), (unsigned)({n}), (uint64_t)({v}))"
            ),
            (CLREX, [g]) => format!("rl_lx_arm_clrex(c, (unsigned)({g}))"),
            (YIELD | WFE | SEV, [g]) => format!("rl_lx_arm_hint(c, (unsigned)({g}))"),
            (WFI, [g]) => format!("rl_lx_arm_privileged(c, 0u, (unsigned)({g}))"),
            (CP_READ, [k]) => format!("rl_lx_arm_cp_read(c, (uint32_t)({k}))"),
            (CP_WRITE, [k, _v, g]) => {
                format!("rl_lx_arm_privileged(c, (uint32_t)({k}), (unsigned)({g}))")
            }
            (CP_READ64, [k]) => format!("(uint64_t)rl_lx_arm_cp_read(c, (uint32_t)({k}))"),
            (CP_WRITE64, [k, _v, g]) => {
                format!("rl_lx_arm_privileged(c, (uint32_t)({k}), (unsigned)({g}))")
            }
            (FPEXC_READ, []) => "UINT32_C(0x40000000)".to_owned(),
            (FPEXC_WRITE, [_v, g]) => format!("rl_lx_arm_privileged(c, 8u, (unsigned)({g}))"),
            (TLS, []) => "rl_lx_arm_tls(c)".to_owned(),
            (FENCE, [g]) => format!("rl_lx_arm_fence((unsigned)({g}))"),
            (CALL, [r]) => format!("rl_lx_arm_call(c, (uint32_t)({r}))"),
            _ => return None,
        })
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        INTRINSICS
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_lx_arm_svc(c, mem, {code:#x}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!(
            "rl_undefined(c, mem, UINT64_C({pc:#x}), {:#x}u)",
            insn as u32
        )
    }

    fn monitor(&self) -> &'static str {
        "0"
    }

    fn preempt_clock(&self) -> Option<&'static str> {
        Some("c->time")
    }

    fn preempt_resume_fn(&self) -> &'static str {
        "rl_lx_arm_preempt_resume"
    }

    fn fp(
        &self,
        op: FpOp,
        _from: Width,
        to: Width,
        args: &[String],
        _reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        match (op, to.bits(), args) {
            (FpOp::Sqrt, w @ (32 | 64), [x]) => Some(format!("rl_lx_arm_fsqrt{w}({x})")),
            _ => None,
        }
    }

    fn crypto(&self, _op: CryptoOp, _arg: &str) -> Option<String> {
        None
    }

    fn fp_state(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn guard_state(&self, _code: u32) -> Option<Reg> {
        None
    }

    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        match code {
            COND_FAIL => Some("RL_OK".to_owned()),
            VFP_VECTOR => Some(format!(
                "rl_lx_arm_vfp_vector(c, mem, UINT64_C({pc:#x}), {:#x}u)",
                insn as u32
            )),
            _ => None,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const BASE: u32 = 0x0001_0000;

    fn lift_arm(w: u32) -> Block {
        ArmLinux::default().lift_word(w, BASE).expect("lifts")
    }

    fn intrinsics(b: &Block) -> Vec<&'static str> {
        b.insts
            .iter()
            .filter_map(|i| match &i.op {
                Op::Intrinsic(c) => Some(c.name),
                _ => None,
            })
            .collect()
    }

    #[test]
    fn svc_is_a_trap_that_carries_the_next_address() {
        let b = lift_arm(0xEF00_0000);
        assert_eq!(b.exit.flow, Flow::Trap(BASE + 4));
        assert_eq!(b.exit.next, Next::Const(u64::from(BASE) + 4));
        assert!(!b.insts.iter().any(|i| matches!(i.op, Op::Set(..))));
        assert_eq!(
            ArmLinux::default().trap(BASE + 4),
            "rl_lx_arm_svc(c, mem, 0x10004u)"
        );
    }

    #[test]
    fn tpidruro_is_the_thread_pointer_and_barriers_are_fences() {
        assert_eq!(intrinsics(&lift_arm(0xEE1D_0F70)), [TLS]);
        assert_eq!(intrinsics(&lift_arm(0xEE07_0FBA)), [FENCE]);
        assert_eq!(intrinsics(&lift_arm(0xEE07_0F9A)), [FENCE]);
        assert_eq!(intrinsics(&lift_arm(0xEE1D_0F50)), [CP_READ]);
    }

    #[test]
    fn a_return_is_a_computed_jump_and_a_call_opens_a_host_frame() {
        let ret = lift_arm(0xE12F_FF1E);
        assert_eq!(ret.exit.flow, Flow::Jump);
        assert!(matches!(ret.exit.next, Next::Dynamic(_)));
        let call = lift_arm(0xEB00_0010);
        assert_eq!(
            call.exit.flow,
            Flow::Call {
                ret: u64::from(BASE) + 4
            }
        );
        assert_eq!(intrinsics(&call), [CALL]);
        assert!(intrinsics(&lift_arm(0xEF00_0000)).is_empty());
    }

    #[test]
    fn the_profile_comes_from_the_eabi_flags_and_the_cpu_attribute() {
        assert_eq!(profile_of(0x0500_0200, Some(9)), Ok(Profile::V6k));
        assert_eq!(profile_of(0x0500_0000, None), Ok(Profile::V6k));
        assert_eq!(profile_of(0x0500_0200, Some(4)), Ok(Profile::V6k));
        assert!(profile_of(0x0500_0400, Some(10)).is_err());
        assert!(profile_of(0x0500_0200, Some(10)).is_err());
        assert!(profile_of(0x0500_0200, Some(8)).is_err());
        assert!(profile_of(0x0400_0000, None).is_err());
    }

    #[test]
    fn a_conditional_jump_names_the_next_instruction() {
        let b = lift_arm(0x9A00_0011);
        assert!(matches!(
            b.exit.next,
            Next::Select {
                taken: 0x1_004c,
                not_taken: 0x1_0004,
                ..
            }
        ));
        let r = lift_arm(0x012F_FF1E);
        assert_eq!(r.select_targets(), vec![0x1_0004]);
        assert!(!b.insts.iter().any(|i| matches!(i.op, Op::Guard(..))));
        let pop = lift_arm(0x08BD_8800);
        assert!(
            pop.insts
                .iter()
                .any(|i| matches!(i.op, Op::Guard(_, COND_FAIL)))
        );
        assert_eq!(lift_arm(0xEA00_0011).exit.next, Next::Const(0x1_004c));
    }

    #[test]
    fn a_halfword_address_is_no_arm_instruction() {
        let fe = ArmLinux::default();
        assert_eq!(fe.granule(), 2);
        assert!(fe.lift(&[0, 0, 0xa0, 0xe1], 0x1_0002).is_err());
        assert!(fe.lift(&[0, 0, 0xa0, 0xe1], 0x1_0000).is_ok());
    }

    #[test]
    fn every_intrinsic_has_c() {
        for s in INTRINSICS {
            let args: Vec<String> = (0..s.args).map(|i| format!("x{i}")).collect();
            assert!(
                ArmLinux::default().intrinsic(s.name, &args).is_some(),
                "{}",
                s.name
            );
        }
    }
}
