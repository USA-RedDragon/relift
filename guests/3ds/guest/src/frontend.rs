//! The frontend of the 3DS's ARM11 (ARMv6K, ARM and Thumb-1).
//!
//! Lifting is `relift-cpu-arm32`'s with [`Profile::V6k`], reshaped for the
//! runtime's 3DS layer (`runtime/guests/3ds`, a later chunk):
//!
//! - loads and stores reach guest memory directly: an application sees
//!   only memory Horizon mapped for it, no device registers;
//! - `SVC #n` is a trap carrying `n`, the Horizon call number in the
//!   instruction's low byte ([`SVC_THUMB`] marks Thumb state), which goes
//!   on at the next instruction (`rl_3ds_svc`);
//! - `MRC p15,0,Rt,c13,c0,3`, the user read-only thread ID register, is the
//!   running thread's TLS pointer (`rl_3ds_tls`); the other CP15 accesses
//!   reach the runtime (`rl_3ds_cp_read`, `rl_3ds_cp_write` and their
//!   64-bit forms), which reports what a user-mode program may not do;
//! - LDREX/STREX (all widths) and CLREX go through the runtime's exclusive
//!   monitor (`rl_3ds_excl_load`, `rl_3ds_excl_store`, `rl_3ds_clrex`),
//!   shared by the cores a program's threads run on;
//! - YIELD, WFE, WFI and SEV reach the scheduler;
//! - the second half of a Thumb `BL` or `BLX` pair calls the constant its
//!   first half puts in LR;
//! - a call opens a host frame for its return address (`rl_arm32_call`),
//!   so the callee's return (a computed jump to LR) returns from it;
//! - the lifter's cycle counts and sync points are dropped: there is no
//!   cycle-accurate clock;
//! - VFPv2 (the VFP11, coprocessors 10 and 11) lifts like the rest: its
//!   registers are `c->d[0..32]` (S2k and S2k+1 the halves of Dk) and FPSCR
//!   is `c->fpscr_ctrl` (LEN, STRIDE, RMode, FZ, DN) and `c->fpscr_stat`
//!   (NZCV and the cumulative bits); FPEXC goes to the runtime
//!   (`rl_3ds_fpexc_read`, `rl_3ds_fpexc_write`), the square root to
//!   `rl_3ds_fsqrt32` and `rl_3ds_fsqrt64` (round to nearest even on the bit
//!   patterns). Blocks are lifted for scalar operation: a short-vector
//!   operation run with FPSCR.LEN or STRIDE set stops the program with a
//!   report (`rl_3ds_vfp_vector`).

use std::collections::BTreeSet;

use relift_cpu_arm32::decode::Profile;
use relift_cpu_arm32::lift::{self, COND_FAIL, LiftError, VFP_VECTOR};
use relift_cpu_arm32::regs;
use relift_guest::{Frontend, Home, IntrinsicSig, LiftFailure, WorkClock};
use relift_ir::{
    Block, CryptoOp, Exit, Flow, FpOp, Inst, IoMap, Next, Op, Reg, RegFile, Value, Width,
};

/// Bit of a trap code set for an SVC in Thumb state; bits 0 to 7 hold the
/// call number.
pub const SVC_THUMB: u32 = 0x100;

/// Set in the raw instruction unit of a Thumb instruction, above its
/// halfword, so the slow paths know the state.
pub const RAW_THUMB: u64 = 1 << 32;

/// The CP15 key (`relift-cpu-arm32`'s coproc bit 0, opc1, CRn, CRm, opc2
/// from bit 14 down) of the user read-only thread ID register, c13 c0 3,
/// where Horizon keeps the running thread's TLS pointer.
pub const TLS_KEY: u32 = 1 << 14 | 13 << 7 | 3;

/// The lifter's intrinsic of LDREX: address, size; the zero-extended value.
pub const EXCL_LOAD: &str = "arm.excl_load";
/// The lifter's intrinsic of STREX: address, size, value; 0 when it
/// stored.
pub const EXCL_STORE: &str = "arm.excl_store";
/// The lifter's intrinsic of CLREX: whether it runs.
pub const CLREX: &str = "arm.clrex";
/// The lifter's intrinsic of YIELD.
pub const YIELD: &str = "arm.yield";
/// The lifter's intrinsic of WFE.
pub const WFE: &str = "arm.wfe";
/// The lifter's intrinsic of WFI.
pub const WFI: &str = "arm.wfi";
/// The lifter's intrinsic of SEV.
pub const SEV: &str = "arm.sev";
/// The lifter's intrinsic of MRC: register key.
pub const CP_READ: &str = "arm.cp_read";
/// The lifter's intrinsic of MCR: register key, value, condition.
pub const CP_WRITE: &str = "arm.cp_write";
/// The lifter's intrinsic of MRRC: register key.
pub const CP_READ64: &str = "arm.cp_read64";
/// The lifter's intrinsic of MCRR: register key, value, condition.
pub const CP_WRITE64: &str = "arm.cp_write64";
/// The lifter's intrinsic of VMRS from FPEXC.
pub const FPEXC_READ: &str = "arm.fpexc_read";
/// The lifter's intrinsic of VMSR to FPEXC: value, condition.
pub const FPEXC_WRITE: &str = "arm.fpexc_write";
/// The intrinsic a TLS read becomes: the running thread's TLS pointer.
pub const TLS: &str = "ctr.tls";
/// The intrinsic a call ends with: its return address, for the runtime's
/// stack of open host frames.
pub const CALL: &str = "arm32.call";
const DSP_RETIRE: &str = "ctr.dsp_retire";

/// Every intrinsic a 3DS block may call.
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
    sig(CALL, 1, false),
    sig(DSP_RETIRE, 0, false),
];

const fn sig(name: &'static str, args: usize, result: bool) -> IntrinsicSig {
    IntrinsicSig { name, args, result }
}

/// The address map: all of an application's address space is memory.
#[must_use]
pub fn memory_map() -> IoMap {
    IoMap::memory()
}

/// Why the word `word` does not lift.
fn failure(word: u32, e: &LiftError) -> LiftFailure {
    LiftFailure {
        insn: u64::from(word),
        message: e.to_string(),
    }
}

/// The instruction unit at `pc` in `image`, which starts at `base`.
fn unit(image: &[u8], base: u32, pc: u32, thumb: bool) -> Option<u32> {
    let off = usize::try_from(pc.checked_sub(base)?).ok()?;
    let n = if thumb { 2 } else { 4 };
    let b = image.get(off..off + n)?;
    Some(if thumb {
        u32::from(u16::from_le_bytes([b[0], b[1]]))
    } else {
        u32::from_le_bytes([b[0], b[1], b[2], b[3]])
    })
}

/// The target of the Thumb pair whose second half is `lo` at `pc` and first
/// half `hi` at `pc - 2`, and whether it is in Thumb state: `BL` stays in
/// Thumb, `BLX` goes to the word-aligned ARM target. `None` when the halves
/// are no pair.
#[must_use]
pub fn pair_target(hi: u32, lo: u32, pc: u32) -> Option<(u32, bool)> {
    if hi & 0xF800 != 0xF000 {
        return None;
    }
    let thumb = match lo & 0xF800 {
        0xF800 => true,
        0xE800 if lo & 1 == 0 => false,
        _ => return None,
    };
    let off = ((hi & 0x7FF) << 21) as i32 >> 9;
    let lr = pc.wrapping_add(2).wrapping_add(off as u32);
    let t = lr.wrapping_add((lo & 0x7FF) << 1);
    Some(if thumb {
        (t & !1, true)
    } else {
        (t & !3, false)
    })
}

fn is_const(b: &Block, v: Value, want: u64) -> bool {
    matches!(b.insts[v.index()].op, Op::Const(k) if k.get() == u128::from(want))
}

/// The frontend of the ARM11.
#[derive(Clone, Debug, Default)]
pub struct Ctr {
    /// The computed jumps that are calls (LR holds the next instruction).
    calls: BTreeSet<u32>,
    dsp_clock: bool,
}

impl Ctr {
    /// The frontend.
    #[must_use]
    pub fn new() -> Ctr {
        Ctr::default()
    }

    /// The frontend, with the computed jumps at `calls` lifted as calls.
    #[must_use]
    pub fn with_calls(calls: BTreeSet<u32>) -> Ctr {
        Ctr {
            calls,
            dsp_clock: false,
        }
    }

    pub(crate) fn with_dsp_clock(mut self, enabled: bool) -> Self {
        self.dsp_clock = enabled;
        self
    }

    /// Lifts the instruction at `pc` in Thumb (`thumb`) or ARM state from
    /// `image`, loaded at `base`, for the 3DS layer.
    ///
    /// # Errors
    ///
    /// The address is outside the image, or the instruction does not lift
    /// on ARMv6K.
    pub fn lift_at(
        &self,
        image: &[u8],
        base: u32,
        pc: u32,
        thumb: bool,
    ) -> Result<Block, LiftFailure> {
        let word = unit(image, base, pc, thumb).ok_or_else(|| LiftFailure {
            insn: 0,
            message: format!("{pc:#010x} is outside the image"),
        })?;
        let l = lift::lift_for(word, pc, thumb, Profile::V6k).map_err(|e| failure(word, &e))?;
        let mut b = l.block;
        let len = if thumb { 2u64 } else { 4 };
        let fall = u64::from(pc) + len;
        if thumb
            && b.exit.flow == (Flow::Call { ret: fall })
            && let Next::Dynamic(_) = b.exit.next
            && let Some(hi) = pc.checked_sub(2).and_then(|p| unit(image, base, p, true))
            && let Some((t, _)) = pair_target(hi, word, pc)
        {
            b.exit.next = Next::Const(u64::from(t));
        }
        if b.exit.flow == Flow::Return {
            b.exit.flow = Flow::Jump;
        }
        if b.exit.flow == Flow::Jump
            && matches!(b.exit.next, Next::Dynamic(_))
            && self.calls.contains(&pc)
        {
            b.exit.flow = Flow::Call { ret: fall };
        }
        if b.exit.flow == (Flow::Call { ret: fall }) && b.exit.next == Next::Const(0x08) {
            let number = word & 0xFF;
            b = svc_block(&b);
            b.exit = Exit {
                next: Next::Const(fall),
                flow: Flow::Trap(number | if thumb { SVC_THUMB } else { 0 }),
            };
        }
        tls(&mut b);
        untimed(&mut b);
        if self.dsp_clock {
            b.insts.push(Inst {
                op: Op::intrinsic(DSP_RETIRE, Vec::new()),
                width: None,
            });
        }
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

/// Drops the lifter's cycle counts and sync points: the 3DS layer keeps no
/// cycle-accurate clock (threads are preempted by the scheduler's own
/// clock, [`Frontend::preempt_clock`]). A dropped value is never read.
fn untimed(b: &mut Block) {
    keep(b, |op| {
        !matches!(op, Op::Tick(_) | Op::TickIf(..) | Op::Sync)
    });
}

/// The block of an SVC without the exception entry the lifter writes (the
/// mode switch, SPSR and LR of supervisor mode): the kernel runs in the
/// runtime, and the program sees only its registers after the call. The
/// condition check stays.
fn svc_block(b: &Block) -> Block {
    let mut out = b.clone();
    keep(&mut out, |op| !matches!(op, Op::Set(..)));
    out
}

/// Keeps the instructions of `b` whose op `want` takes, renumbering the
/// values the rest read; a dropped instruction gives no value any kept one
/// reads (a `Set`, a tick, a sync point).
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

/// Turns the CP15 read of the thread ID register into the TLS intrinsic.
fn tls(b: &mut Block) {
    for k in 0..b.insts.len() {
        if let Op::Intrinsic(c) = &b.insts[k].op
            && c.name == CP_READ
            && c.args.len() == 1
            && is_const(b, c.args[0], u64::from(TLS_KEY))
        {
            b.insts[k].op = Op::intrinsic(TLS, Vec::new());
        }
    }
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

impl Frontend for Ctr {
    fn granule(&self) -> u64 {
        2
    }

    fn regs(&self) -> RegFile {
        regs::regs_v6k()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::r(13))
    }

    fn preserved(&self) -> Vec<Reg> {
        (4..12).chain([13]).map(regs::r).collect()
    }

    /// Lifts in ARM state at a word-aligned `pc` and in Thumb state
    /// otherwise; the build lifts through [`Ctr::lift_at`], which is told
    /// the state.
    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let pc32 = pc as u32;
        self.lift_at(bytes, pc32, pc32, pc32 & 3 != 0)
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/arm32/abi.h", "relift/3ds/run.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        Home::Field(field(reg))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (EXCL_LOAD, [a, n]) => {
                format!("rl_3ds_excl_load(c, mem, (uint32_t)({a}), (unsigned)({n}))")
            }
            (EXCL_STORE, [a, n, v]) => format!(
                "rl_3ds_excl_store(c, mem, (uint32_t)({a}), (unsigned)({n}), (uint64_t)({v}))"
            ),
            (CLREX, [g]) => format!("rl_3ds_clrex(c, (unsigned)({g}))"),
            (YIELD, [g]) => format!("rl_3ds_yield(c, (unsigned)({g}))"),
            (WFE, [g]) => format!("rl_3ds_wfe(c, (unsigned)({g}))"),
            (WFI, [g]) => format!("rl_3ds_wfi(c, (unsigned)({g}))"),
            (SEV, [g]) => format!("rl_3ds_sev(c, (unsigned)({g}))"),
            (CP_READ, [k]) => format!("rl_3ds_cp_read(c, (uint32_t)({k}))"),
            (CP_WRITE, [k, v, g]) => {
                format!("rl_3ds_cp_write(c, (uint32_t)({k}), (uint32_t)({v}), (unsigned)({g}))")
            }
            (CP_READ64, [k]) => format!("rl_3ds_cp_read64(c, (uint32_t)({k}))"),
            (CP_WRITE64, [k, v, g]) => {
                format!("rl_3ds_cp_write64(c, (uint32_t)({k}), (uint64_t)({v}), (unsigned)({g}))")
            }
            (FPEXC_READ, []) => "rl_3ds_fpexc_read(c)".to_owned(),
            (FPEXC_WRITE, [v, g]) => {
                format!("rl_3ds_fpexc_write(c, (uint32_t)({v}), (unsigned)({g}))")
            }
            (TLS, []) => "rl_3ds_tls(c)".to_owned(),
            (DSP_RETIRE, []) => "rl_3ds_dsp_retire(c)".to_owned(),
            (CALL, [r]) => format!("rl_arm32_call(c, (uint32_t)({r}))"),
            _ => return None,
        })
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        INTRINSICS
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_3ds_svc(c, mem, {code:#x}u)")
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

    /// The VFP templates compute in integer IR but for the square root,
    /// whose nearest-even host result they check and correct.
    fn fp(
        &self,
        op: FpOp,
        _from: Width,
        to: Width,
        args: &[String],
        _reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        match (op, to.bits(), args) {
            (FpOp::Sqrt, w @ (32 | 64), [x]) => Some(format!("rl_3ds_fsqrt{w}({x})")),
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

    fn work_clock(&self) -> Option<WorkClock> {
        self.dsp_clock.then_some(WorkClock {
            active: "rl_3ds_dsp_armed(c)",
            retire: DSP_RETIRE,
            skipped: COND_FAIL,
            skipped_retire: "rl_3ds_dsp_retire(c)",
        })
    }

    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        match code {
            COND_FAIL => Some(format!(
                "rl_3ds_cond_fail(c, mem, UINT64_C({:#x}))",
                pc + if insn & RAW_THUMB != 0 { 2 } else { 4 },
            )),
            VFP_VECTOR => Some(format!(
                "rl_3ds_vfp_vector(c, mem, UINT64_C({pc:#x}), {:#x}u)",
                insn as u32
            )),
            _ => None,
        }
    }
}

/// The raw instruction unit of the instruction at `pc` in `image`, with
/// [`RAW_THUMB`] set in Thumb state.
#[must_use]
pub fn raw(image: &[u8], base: u32, pc: u32, thumb: bool) -> u64 {
    let v = u64::from(unit(image, base, pc, thumb).unwrap_or(0));
    if thumb { v | RAW_THUMB } else { v }
}

#[cfg(test)]
mod tests {
    use super::*;

    const BASE: u32 = 0x0010_0000;

    fn arm(words: &[u32]) -> Vec<u8> {
        words.iter().flat_map(|w| w.to_le_bytes()).collect()
    }

    fn thumb(halves: &[u16]) -> Vec<u8> {
        halves.iter().flat_map(|w| w.to_le_bytes()).collect()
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

    fn lift_arm(w: u32) -> Block {
        Ctr::new()
            .lift_at(&arm(&[w]), BASE, BASE, false)
            .expect("lifts")
    }

    #[test]
    fn svc_is_a_trap_with_the_number_from_the_low_byte() {
        let b = lift_arm(0xEF00_0032);
        assert_eq!(b.exit.flow, Flow::Trap(0x32));
        assert_eq!(b.exit.next, Next::Const(u64::from(BASE) + 4));
        assert!(!b.insts.iter().any(|i| matches!(i.op, Op::Set(..))));
        let b = Ctr::new()
            .lift_at(&thumb(&[0xDF24]), BASE, BASE, true)
            .expect("lifts");
        assert_eq!(b.exit.flow, Flow::Trap(0x24 | SVC_THUMB));
        assert_eq!(b.exit.next, Next::Const(u64::from(BASE) + 2));
        assert_eq!(Ctr::new().trap(0x32), "rl_3ds_svc(c, mem, 0x32u)");
    }

    #[test]
    fn a_conditional_svc_keeps_its_condition() {
        let b = lift_arm(0x0F00_0001);
        assert_eq!(b.exit.flow, Flow::Trap(0x01));
        assert!(
            b.insts
                .iter()
                .any(|i| matches!(i.op, Op::Guard(_, COND_FAIL)))
        );
    }

    #[test]
    fn the_thread_id_register_read_is_the_tls_pointer() {
        let b = lift_arm(0xEE1D_0F70);
        assert_eq!(intrinsics(&b), [TLS]);
        assert_eq!(
            Ctr::new().intrinsic(TLS, &[]).as_deref(),
            Some("rl_3ds_tls(c)")
        );
        let other = lift_arm(0xEE1D_0F50);
        assert_eq!(intrinsics(&other), [CP_READ]);
        let write = lift_arm(0xEE0D_0F50);
        assert_eq!(intrinsics(&write), [CP_WRITE]);
    }

    #[test]
    fn exclusives_and_hints_reach_the_runtime() {
        for (w, name) in [
            (0xE195_0F9F, EXCL_LOAD),
            (0xE1D5_0F9F, EXCL_LOAD),
            (0xE1F5_0F9F, EXCL_LOAD),
            (0xE1B4_0F9F, EXCL_LOAD),
            (0xE184_1F92, EXCL_STORE),
            (0xE1C4_1F92, EXCL_STORE),
            (0xE1E4_1F92, EXCL_STORE),
            (0xE1A4_1F92, EXCL_STORE),
            (0xF57F_F01F, CLREX),
            (0xE320_F001, YIELD),
            (0xE320_F002, WFE),
            (0xE320_F003, WFI),
            (0xE320_F004, SEV),
        ] {
            assert!(intrinsics(&lift_arm(w)).contains(&name), "{w:#010x}");
        }
        let fe = Ctr::new();
        let a = |s: &str| s.to_string();
        assert_eq!(
            fe.intrinsic(EXCL_STORE, &[a("a"), a("n"), a("v")])
                .as_deref(),
            Some("rl_3ds_excl_store(c, mem, (uint32_t)(a), (unsigned)(n), (uint64_t)(v))")
        );
        for s in INTRINSICS {
            let args: Vec<String> = (0..s.args).map(|i| format!("x{i}")).collect();
            assert!(fe.intrinsic(s.name, &args).is_some(), "{}", s.name);
        }
    }

    #[test]
    fn memory_is_plain_and_the_block_has_no_bus_calls() {
        let b = lift_arm(0xE591_0004);
        assert!(b.insts.iter().any(|i| matches!(i.op, Op::Load { .. })));
        assert!(intrinsics(&b).is_empty());
        assert_eq!(memory_map(), IoMap::memory());
    }

    #[test]
    fn vfp_lifts_with_its_registers_and_hooks() {
        let fe = Ctr::new();
        for w in [
            0xEEE1_1A10u32,
            0xEE30_0A01,
            0xED2D_8B10,
            0xEEB1_0AC1,
            0xEEF1_FA10,
        ] {
            assert!(
                fe.lift_at(&arm(&[w]), BASE, BASE, false).is_ok(),
                "{w:#010x}"
            );
        }
        assert_eq!(intrinsics(&lift_arm(0xEEF8_3A10)), [FPEXC_READ]);
        assert_eq!(intrinsics(&lift_arm(0xEEE8_3A10)), [FPEXC_WRITE]);
        assert_eq!(fe.home(regs::d(5)), Home::Field("c->d[5]".into()));
        assert_eq!(
            fe.home(regs::FPSCR_CTRL),
            Home::Field("c->fpscr_ctrl".into())
        );
        assert_eq!(
            fe.home(regs::FPSCR_STAT),
            Home::Field("c->fpscr_stat".into())
        );
        let sqrt = fe.fp(FpOp::Sqrt, Width::W64, Width::W64, &["x".into()], &|_| {
            String::new()
        });
        assert_eq!(sqrt.as_deref(), Some("rl_3ds_fsqrt64(x)"));
    }

    #[test]
    fn a_vector_operation_stops_on_another_vector_mode() {
        let b = lift_arm(0xEE34_4A06);
        assert!(
            b.insts
                .iter()
                .any(|i| matches!(i.op, Op::Guard(_, VFP_VECTOR)))
        );
        assert_eq!(
            Ctr::new()
                .guard_slow(VFP_VECTOR, 0x100, 0xEE34_4A06)
                .as_deref(),
            Some("rl_3ds_vfp_vector(c, mem, UINT64_C(0x100), 0xee344a06u)")
        );
    }

    #[test]
    fn the_second_half_of_a_bl_or_blx_pair_calls_a_constant() {
        let img = thumb(&[0xF000, 0xF80E]);
        let b = Ctr::new()
            .lift_at(&img, BASE, BASE + 2, true)
            .expect("lifts");
        assert_eq!(b.exit.next, Next::Const(u64::from(BASE) + 4 + 0x1C));
        assert_eq!(
            b.exit.flow,
            Flow::Call {
                ret: u64::from(BASE) + 4
            }
        );
        assert_eq!(
            pair_target(0xF000, 0xE802, BASE + 2),
            Some((BASE + 8, false))
        );
    }

    #[test]
    fn a_call_opens_a_host_frame_for_its_return_address() {
        let b = lift_arm(0xEB00_0010);
        assert_eq!(
            b.exit.flow,
            Flow::Call {
                ret: u64::from(BASE) + 4
            }
        );
        assert_eq!(intrinsics(&b), [CALL]);
        assert_eq!(
            Ctr::new().intrinsic(CALL, &["x".into()]).as_deref(),
            Some("rl_arm32_call(c, (uint32_t)(x))")
        );
        assert!(intrinsics(&lift_arm(0xEF00_0001)).is_empty());
    }

    #[test]
    fn armv6k_media_and_v6_loads_lift() {
        for w in [0xE6BF_0F30u32, 0xE6EF_1072, 0xE1C2_00D0, 0xE16F_0F11] {
            assert!(
                Ctr::new().lift_at(&arm(&[w]), BASE, BASE, false).is_ok(),
                "{w:#010x}"
            );
        }
    }

    #[test]
    fn every_slot_has_a_context_field() {
        let fe = Ctr::new();
        let file = fe.regs();
        let names: Vec<String> = (0..file.len())
            .map(|i| match fe.home(Reg(i as u16)) {
                Home::Field(f) => f,
                Home::Flag { .. } => String::new(),
            })
            .collect();
        assert_eq!(names[13], "c->r[13]");
        assert_eq!(names.len(), 85);
        assert_eq!(names[84], "c->fpscr_stat");
        assert!(names.iter().all(|n| !n.is_empty()));
    }
}
