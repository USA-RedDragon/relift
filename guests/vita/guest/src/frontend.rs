//! The frontend of the Vita's Cortex-A9 (ARMv7: ARM, Thumb-2, VFPv3 and
//! NEON).
//!
//! Lifting is `relift-cpu-arm32`'s with [`Profile::V7`], reshaped for the
//! runtime's Vita layer (`runtime/guests/vita`, a later chunk):
//!
//! - a Thumb instruction is lifted with the IT state the instructions
//!   before it in its IT block leave ([`Vita::lift_at`] takes it and gives
//!   the next one); one in an IT block starts with a guard on the block's
//!   condition, which leaves for the next instruction when it fails;
//! - loads and stores reach guest memory directly: a user module sees only
//!   the memory the kernel mapped for it;
//! - an import stub is a function of its own ([`import_blocks`]): a trap
//!   with the stub's index ([`IMPORT_TRAP`]) that calls the runtime by
//!   library and function NID (`rl_vita_import`), then a return through
//!   LR. A NID the runtime does not implement stops the program with a
//!   report naming both NIDs; it is never run as code;
//! - `SVC #n` is a trap carrying `n` ([`SVC_THUMB`] marks Thumb state),
//!   which goes on at the next instruction (`rl_vita_svc`);
//! - `MRC p15,0,Rt,c13,c0,3` (TPIDRURO, the user read-only thread ID
//!   register) is the running thread's TLS pointer (`rl_vita_tls`); other
//!   coprocessor accesses reach the runtime, which reports what a user
//!   module may not do;
//! - LDREX/STREX, CLREX and the hints reach the runtime's monitor and
//!   scheduler;
//! - a call opens a host frame for its return address (`rl_arm32_call`);
//! - the lifter's cycle counts and sync points are dropped;
//! - VFPv3 and NEON use `c->d[0..32]` and FPSCR as `c->fpscr_ctrl` and
//!   `c->fpscr_stat`; the square root goes to `rl_vita_fsqrt32` and
//!   `rl_vita_fsqrt64`, FPEXC to the runtime. Blocks are lifted for scalar
//!   VFP operation (ARMv7 has no short vectors in practice: a vector mode
//!   stops with `rl_vita_vfp_vector`).

use std::collections::{BTreeMap, BTreeSet};

use relift_cpu_arm32::decode::{self, Profile};
use relift_cpu_arm32::lift::{self, COND_FAIL, LiftError, VFP_VECTOR, VecMode, t32};
use relift_cpu_arm32::regs;
use relift_guest::{Frontend, Home, IntrinsicSig, LiftFailure};
use relift_ir::{
    Block, Builder, CryptoOp, Exit, Flow, FpOp, Inst, IoMap, Next, Op, Reg, RegFile, Value, Width,
};

/// Bit of a trap code set for an SVC in Thumb state; bits 0 to 7 hold the
/// call number.
pub const SVC_THUMB: u32 = 0x100;

/// Bit of a trap code set for an import stub's call; the bits below hold
/// the stub's index in [`Vita::imports`].
pub const IMPORT_TRAP: u32 = 0x0100_0000;

/// Set in the raw instruction unit of a Thumb instruction, above its
/// halfwords, so the slow paths know the state.
pub const RAW_THUMB: u64 = 1 << 32;
/// Set in the raw unit of a 32-bit Thumb instruction.
pub const RAW_WIDE: u64 = 1 << 33;

/// The CP15 key of TPIDRURO, c13 c0 3 (coproc bit 0, opc1, CRn, CRm, opc2
/// from bit 14 down, as `relift-cpu-arm32` builds it).
pub const TLS_KEY: u32 = 1 << 14 | 13 << 7 | 3;

/// The lifter's intrinsic of LDREX.
pub const EXCL_LOAD: &str = "arm.excl_load";
/// The lifter's intrinsic of STREX.
pub const EXCL_STORE: &str = "arm.excl_store";
/// The lifter's intrinsic of CLREX.
pub const CLREX: &str = "arm.clrex";
/// The lifter's intrinsic of YIELD.
pub const YIELD: &str = "arm.yield";
/// The lifter's intrinsic of WFE.
pub const WFE: &str = "arm.wfe";
/// The lifter's intrinsic of WFI.
pub const WFI: &str = "arm.wfi";
/// The lifter's intrinsic of SEV.
pub const SEV: &str = "arm.sev";
/// The lifter's intrinsic of MRC.
pub const CP_READ: &str = "arm.cp_read";
/// The lifter's intrinsic of MCR.
pub const CP_WRITE: &str = "arm.cp_write";
/// The lifter's intrinsic of MRRC.
pub const CP_READ64: &str = "arm.cp_read64";
/// The lifter's intrinsic of MCRR.
pub const CP_WRITE64: &str = "arm.cp_write64";
/// The lifter's intrinsic of VMRS from FPEXC.
pub const FPEXC_READ: &str = "arm.fpexc_read";
/// The lifter's intrinsic of VMSR to FPEXC.
pub const FPEXC_WRITE: &str = "arm.fpexc_write";
/// The intrinsic a TLS read becomes.
pub const TLS: &str = "vita.tls";
/// The intrinsic a call ends with: its return address.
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
    sig(CALL, 1, false),
];

const fn sig(name: &'static str, args: usize, result: bool) -> IntrinsicSig {
    IntrinsicSig { name, args, result }
}

/// The address map: all of a module's address space is memory.
#[must_use]
pub fn memory_map() -> IoMap {
    IoMap::memory()
}

fn failure(word: u32, e: &LiftError) -> LiftFailure {
    LiftFailure {
        insn: u64::from(word),
        message: e.to_string(),
    }
}

fn half(image: &[u8], base: u32, pc: u32) -> Option<u32> {
    let off = usize::try_from(pc.checked_sub(base)?).ok()?;
    let b = image.get(off..off + 2)?;
    Some(u32::from(u16::from_le_bytes([b[0], b[1]])))
}

/// The instruction unit at `pc` in `image` (loaded at `base`): an ARM word,
/// a 16-bit Thumb instruction, or a 32-bit one with its first halfword in
/// the low 16 bits; and its length.
#[must_use]
pub fn unit(image: &[u8], base: u32, pc: u32, thumb: bool) -> Option<(u32, u32)> {
    let lo = half(image, base, pc)?;
    if thumb {
        if decode::is_t32(lo as u16) {
            let hi = half(image, base, pc.wrapping_add(2))?;
            return Some((lo | hi << 16, 4));
        }
        return Some((lo, 2));
    }
    let hi = half(image, base, pc.wrapping_add(2))?;
    Some((lo | hi << 16, 4))
}

/// The raw unit of the instruction at `pc`, with [`RAW_THUMB`] and
/// [`RAW_WIDE`] telling its state and length.
#[must_use]
pub fn raw(image: &[u8], base: u32, pc: u32, thumb: bool) -> u64 {
    let Some((w, len)) = unit(image, base, pc, thumb) else {
        return 0;
    };
    let mut v = u64::from(w);
    if thumb {
        v |= RAW_THUMB;
        if len == 4 {
            v |= RAW_WIDE;
        }
    }
    v
}

/// An import the module calls through a stub.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Import {
    /// The stub's address.
    pub addr: u32,
    /// The library NID.
    pub library_nid: u32,
    /// The function NID.
    pub nid: u32,
}

/// One lifted instruction: the block, its length and the IT state of the
/// instruction after it.
pub struct Lift {
    /// The block.
    pub block: Block,
    /// Its length in bytes.
    pub len: u32,
    /// The IT state the next instruction runs in.
    pub it_next: u8,
}

/// The frontend of the Cortex-A9.
#[derive(Clone, Debug, Default)]
pub struct Vita {
    calls: BTreeSet<u32>,
    imports: Vec<Import>,
    index: BTreeMap<u32, usize>,
}

impl Vita {
    /// The frontend with no imports.
    #[must_use]
    pub fn new() -> Vita {
        Vita::default()
    }

    /// The frontend with the computed jumps at `calls` lifted as calls and
    /// `imports` as the stubs the traps index.
    #[must_use]
    pub fn with(calls: BTreeSet<u32>, imports: Vec<Import>) -> Vita {
        let index = imports
            .iter()
            .enumerate()
            .map(|(i, s)| (s.addr, i))
            .collect();
        Vita {
            calls,
            imports,
            index,
        }
    }

    /// The imports, in trap index order.
    #[must_use]
    pub fn imports(&self) -> &[Import] {
        &self.imports
    }

    /// Lifts the instruction at `pc` in `image` (loaded at `base`), in
    /// Thumb state with IT state `it` or in ARM state.
    ///
    /// # Errors
    ///
    /// The address is outside the image, or the instruction does not lift
    /// on ARMv7.
    pub fn lift_at(
        &self,
        image: &[u8],
        base: u32,
        pc: u32,
        thumb: bool,
        it: u8,
    ) -> Result<Lift, LiftFailure> {
        let (word, _) = unit(image, base, pc, thumb).ok_or_else(|| LiftFailure {
            insn: 0,
            message: format!("{pc:#010x} is outside the image"),
        })?;
        let (mut b, len, it_next) = if thumb {
            let t = t32::lift_thumb(word, pc, Profile::V7, VecMode::SCALAR, it)
                .map_err(|e| failure(word, &e))?;
            (t.lifted.block, t.len, t.it_next)
        } else {
            let l = lift::lift_for(word, pc, false, Profile::V7).map_err(|e| failure(word, &e))?;
            (l.block, 4, 0)
        };
        let fall = u64::from(pc) + u64::from(len);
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
            keep(&mut b, |op| !matches!(op, Op::Set(..)));
            b.exit = Exit {
                next: Next::Const(fall),
                flow: Flow::Trap(number | if thumb { SVC_THUMB } else { 0 }),
            };
        }
        tls(&mut b);
        keep(&mut b, |op| {
            !matches!(op, Op::Tick(_) | Op::TickIf(..) | Op::Sync)
        });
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
        Ok(Lift {
            block: b,
            len,
            it_next,
        })
    }

    /// The trap code of the stub at `addr`.
    #[must_use]
    pub fn import_trap(&self, addr: u32) -> Option<u32> {
        self.index.get(&addr).map(|&i| IMPORT_TRAP | i as u32)
    }
}

/// The two blocks of the import stub at `addr` with trap code `code`: at
/// `addr` the trap, which goes on at `addr + 4`, and there the return
/// through LR (`BX LR`, which interworks back to a Thumb caller).
#[must_use]
pub fn import_blocks(addr: u32, code: u32) -> [(u32, Block); 2] {
    let b = Builder::new(regs::regs_v6k(), Width::W32, u64::from(addr));
    let trap = b.finish(
        4,
        Exit {
            next: Next::Const(u64::from(addr) + 4),
            flow: Flow::Trap(code),
        },
    );
    let mut ret = match lift::lift_for(0xE12F_FF1E, addr + 4, false, Profile::V7) {
        Ok(l) => l.block,
        Err(_) => Builder::new(regs::regs_v6k(), Width::W32, u64::from(addr) + 4).finish(
            4,
            Exit {
                next: Next::Const(u64::from(addr) + 4),
                flow: Flow::Trap(code),
            },
        ),
    };
    keep(&mut ret, |op| {
        !matches!(op, Op::Tick(_) | Op::TickIf(..) | Op::Sync)
    });
    if ret.exit.flow == Flow::Return {
        ret.exit.flow = Flow::Jump;
    }
    [(addr, trap), (addr + 4, ret)]
}

fn is_const(b: &Block, v: Value, want: u64) -> bool {
    matches!(b.insts[v.index()].op, Op::Const(k) if k.get() == u128::from(want))
}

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

impl Frontend for Vita {
    fn granule(&self) -> u64 {
        2
    }

    fn regs(&self) -> RegFile {
        regs::regs_for(Profile::V7)
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::r(13))
    }

    fn preserved(&self) -> Vec<Reg> {
        (4..12).chain([13]).map(regs::r).collect()
    }

    /// Lifts in ARM state at a word-aligned `pc` and in Thumb state
    /// otherwise, outside any IT block; the build lifts through
    /// [`Vita::lift_at`], which is told the state.
    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let pc32 = pc as u32;
        self.lift_at(bytes, pc32, pc32, pc32 & 3 != 0, 0)
            .map(|l| l.block)
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/arm32/abi.h", "relift/vita/run.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        Home::Field(field(reg))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (EXCL_LOAD, [a, n]) => {
                format!("rl_vita_excl_load(c, mem, (uint32_t)({a}), (unsigned)({n}))")
            }
            (EXCL_STORE, [a, n, v]) => format!(
                "rl_vita_excl_store(c, mem, (uint32_t)({a}), (unsigned)({n}), (uint64_t)({v}))"
            ),
            (CLREX, [g]) => format!("rl_vita_clrex(c, (unsigned)({g}))"),
            (YIELD, [g]) => format!("rl_vita_yield(c, (unsigned)({g}))"),
            (WFE, [g]) => format!("rl_vita_wfe(c, (unsigned)({g}))"),
            (WFI, [g]) => format!("rl_vita_wfi(c, (unsigned)({g}))"),
            (SEV, [g]) => format!("rl_vita_sev(c, (unsigned)({g}))"),
            (CP_READ, [k]) => format!("rl_vita_cp_read(c, (uint32_t)({k}))"),
            (CP_WRITE, [k, v, g]) => {
                format!("rl_vita_cp_write(c, (uint32_t)({k}), (uint32_t)({v}), (unsigned)({g}))")
            }
            (CP_READ64, [k]) => format!("rl_vita_cp_read64(c, (uint32_t)({k}))"),
            (CP_WRITE64, [k, v, g]) => {
                format!("rl_vita_cp_write64(c, (uint32_t)({k}), (uint64_t)({v}), (unsigned)({g}))")
            }
            (FPEXC_READ, []) => "rl_vita_fpexc_read(c)".to_owned(),
            (FPEXC_WRITE, [v, g]) => {
                format!("rl_vita_fpexc_write(c, (uint32_t)({v}), (unsigned)({g}))")
            }
            (TLS, []) => "rl_vita_tls(c)".to_owned(),
            (CALL, [r]) => format!("rl_arm32_call(c, (uint32_t)({r}))"),
            _ => return None,
        })
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        INTRINSICS
    }

    /// An SVC, or an import stub's call by library and function NID.
    fn trap(&self, code: u32) -> String {
        if code & IMPORT_TRAP != 0
            && let Some(s) = self.imports.get((code & !IMPORT_TRAP) as usize)
        {
            return format!(
                "rl_vita_import(c, mem, {:#010x}u, {:#010x}u, {:#010x}u)",
                s.library_nid, s.nid, s.addr
            );
        }
        format!("rl_vita_svc(c, mem, {code:#x}u)")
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

    fn fp(
        &self,
        op: FpOp,
        _from: Width,
        to: Width,
        args: &[String],
        _reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        match (op, to.bits(), args) {
            (FpOp::Sqrt, w @ (32 | 64), [x]) => Some(format!("rl_vita_fsqrt{w}({x})")),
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
            COND_FAIL => {
                let len = if insn & RAW_THUMB == 0 || insn & RAW_WIDE != 0 {
                    4
                } else {
                    2
                };
                Some(format!(
                    "rl_vita_cond_fail(c, mem, UINT64_C({:#x}))",
                    pc + len
                ))
            }
            VFP_VECTOR => Some(format!(
                "rl_vita_vfp_vector(c, mem, UINT64_C({pc:#x}), {:#x}u)",
                insn as u32
            )),
            _ => None,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const BASE: u32 = 0x8100_0000;

    fn thumb(halves: &[u16]) -> Vec<u8> {
        halves.iter().flat_map(|w| w.to_le_bytes()).collect()
    }

    #[test]
    fn an_it_block_guards_its_instructions_and_ends() {
        let img = thumb(&[0xBFCC, 0x2001, 0x2000, 0x4770]);
        let fe = Vita::new();
        let it = fe.lift_at(&img, BASE, BASE, true, 0).expect("lifts");
        assert_eq!(it.len, 2);
        assert_ne!(it.it_next, 0);
        let first = fe
            .lift_at(&img, BASE, BASE + 2, true, it.it_next)
            .expect("lifts");
        assert!(
            first
                .block
                .insts
                .iter()
                .any(|i| matches!(i.op, Op::Guard(_, COND_FAIL)))
        );
        let second = fe
            .lift_at(&img, BASE, BASE + 4, true, first.it_next)
            .expect("lifts");
        assert_eq!(second.it_next, 0);
    }

    #[test]
    fn a_wide_thumb_instruction_is_four_bytes() {
        let img = thumb(&[0xF241, 0x2034]);
        let l = Vita::new()
            .lift_at(&img, BASE, BASE, true, 0)
            .expect("lifts");
        assert_eq!(l.len, 4);
        assert_eq!(
            raw(&img, BASE, BASE, true),
            0x2034_F241 | RAW_THUMB | RAW_WIDE
        );
    }

    #[test]
    fn an_import_stub_traps_with_its_nids_then_returns() {
        let fe = Vita::with(
            BTreeSet::new(),
            vec![Import {
                addr: BASE + 0x100,
                library_nid: 0x1234_5678,
                nid: 0x9ABC_DEF0,
            }],
        );
        let code = fe.import_trap(BASE + 0x100).expect("a stub");
        let [(a, trap), (b, ret)] = import_blocks(BASE + 0x100, code);
        assert_eq!((a, b), (BASE + 0x100, BASE + 0x104));
        assert_eq!(trap.exit.flow, Flow::Trap(code));
        assert!(matches!(ret.exit.next, Next::Dynamic(_)));
        assert_eq!(
            fe.trap(code),
            "rl_vita_import(c, mem, 0x12345678u, 0x9abcdef0u, 0x81000100u)"
        );
        assert_eq!(fe.trap(0x105), "rl_vita_svc(c, mem, 0x105u)");
    }

    #[test]
    fn every_intrinsic_has_a_runtime_call() {
        let fe = Vita::new();
        for s in INTRINSICS {
            let args: Vec<String> = (0..s.args).map(|i| format!("x{i}")).collect();
            assert!(fe.intrinsic(s.name, &args).is_some(), "{}", s.name);
        }
        let file = fe.regs();
        assert!(
            (0..file.len())
                .all(|i| matches!(fe.home(Reg(i as u16)), Home::Field(f) if !f.is_empty()))
        );
    }
}
