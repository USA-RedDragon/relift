//! The frontend of a Windows CE ARM program in user mode.
//!
//! Lifting is `relift-cpu-arm32`'s with [`Profile::V4t`] or [`Profile::V5te`]
//! (the program's profile), reshaped for the runtime's CE layer
//! (`runtime/guests/wince`, a later stage):
//!
//! - loads and stores reach guest memory directly: a process sees the
//!   32 MB slot the loader maps for it; the runtime's bus calls
//!   ([`IO_READ`], [`IO_WRITE`]) serve the addresses the map sends to
//!   devices, none for a CE process;
//! - an instruction that transfers through an import slot (`ldr pc,[slot]`
//!   after the thunk's `ldr ip,[pc,#k]`, `mov lr,pc` then `ldr pc,[slot]`,
//!   `bx` of a loaded slot) is a call of the HLE import with the id of the
//!   slot: a trap carrying the id ([`Wince::trap`], `rl_wince_import`) when
//!   the instruction is a call, and the same call without a resume point
//!   followed by a return through LR ([`IMPORT`], `rl_wince_import_tail`)
//!   when it is a thunk's jump;
//! - MCR and MRC (and MCRR and MRRC where the profile decodes them) on
//!   p14 and p15, the system coprocessors that CE kernel-mode code and
//!   drivers use for cache maintenance and ID reads, are calls of the
//!   runtime with the coprocessor fields as constants of the call
//!   ([`CP_WRITE`], `rl_wince_cp_write`, [`CP_READ`], `rl_wince_cp_read`
//!   and the 64-bit pair forms);
//! - CDP on p14 and p15, LDC and STC on p15, and LDC and STC on p14 on an
//!   ARMv4T or ARMv5TE core (and on an ARMv6 core for any register but the
//!   debug DTR, c5) take the undefined-instruction exception, as the
//!   ARM1136 and ARM1176 technical reference manuals and the XScale core
//!   manual say: when the instruction's condition holds the block leaves
//!   for [`TRAP_UNDEF`] (`rl_wince_undefined`, given the address and the
//!   word), which the runtime raises as the CE illegal-instruction
//!   exception;
//! - LDC and STC on the ARMv6 debug DTR (p14, c5) lift as
//!   `relift-cpu-arm32` lifts them, the memory access in the block and the
//!   coprocessor's word through the runtime ([`CP_LOAD`],
//!   `rl_wince_cp_load`, given the word LDC loaded, and [`CP_STORE`],
//!   `rl_wince_cp_store`, which gives the word STC stores);
//! - on [`Profile::V6k`] (ARM11 devices with a VFP11) the VFP on p10 and
//!   p11 lifts as `relift-cpu-arm32` lifts it: FPEXC goes to the runtime
//!   (`rl_wince_fpexc_read`, `rl_wince_fpexc_write`), the square root to
//!   `rl_wince_fsqrt32` and `rl_wince_fsqrt64`, and a short-vector
//!   operation run with FPSCR.LEN or STRIDE set stops the program with a
//!   report (`rl_wince_vfp_vector`); on an ARMv4T or ARMv5TE profile p10
//!   and p11 do not lift and say which profile they need; p0 and p1
//!   (XScale DSP, iWMMXt) do not lift and say which profile they need;
//! - SWI and the exclusives do not lift, with the reason: CE user code
//!   uses none of them;
//! - the second half of a Thumb `BL` or `BLX` pair calls the constant its
//!   first half puts in LR;
//! - a call opens a host frame for its return address (`rl_arm32_call`);
//! - the lifter's cycle counts and sync points are dropped: there is no
//!   cycle-accurate clock.

use std::collections::{BTreeMap, BTreeSet};

use relift_cpu_arm32::decode::Profile;
use relift_cpu_arm32::lift::{self, COND_FAIL, LiftError, St, VFP_VECTOR};
use relift_cpu_arm32::regs;
use relift_guest::{Frontend, Home, IntrinsicSig, LiftFailure};
use relift_ir::{
    BinOp, Block, Builder, Call, CryptoOp, Exit, Flow, FpOp, Inst, IoMap, Konst, Next, Op, Reg,
    RegFile, Value, Width,
};

/// Set in the raw instruction unit of a Thumb instruction, above its
/// halfword, so the slow paths know the state.
pub const RAW_THUMB: u64 = 1 << 32;

/// The intrinsic a call ends with: its return address, for the runtime's
/// stack of open host frames.
pub const CALL: &str = "arm32.call";

/// The intrinsic of a jump through an import slot: the import's id. The
/// block goes on by returning through LR.
pub const IMPORT: &str = "wince.import";

/// The intrinsic of a write to a system coprocessor register: the
/// coprocessor, `opc1`, `CRn`, `CRm`, `opc2` and the value.
pub const CP_WRITE: &str = "wince.cp_write";

/// The intrinsic of a read of a system coprocessor register: the
/// coprocessor, `opc1`, `CRn`, `CRm` and `opc2`.
pub const CP_READ: &str = "wince.cp_read";

/// The intrinsic of a 64-bit write to a system coprocessor register pair:
/// the coprocessor, `opc1`, `CRm` and the value.
pub const CP_WRITE64: &str = "wince.cp_write64";

/// The intrinsic of a 64-bit read of a system coprocessor register pair:
/// the coprocessor, `opc1` and `CRm`.
pub const CP_READ64: &str = "wince.cp_read64";

/// The intrinsic of a read of FPEXC.
pub const FPEXC_READ: &str = "wince.fpexc_read";

/// The intrinsic of a write of FPEXC: the value and the condition.
pub const FPEXC_WRITE: &str = "wince.fpexc_write";

/// The trap of an instruction that takes the undefined-instruction
/// exception, above every import id.
pub const TRAP_UNDEF: u32 = 0x5544_4546;

/// The intrinsic that names the address and the word of an instruction
/// that takes the undefined-instruction exception, ahead of the trap.
pub const UNDEF_SITE: &str = "wince.undef_site";

/// Why a transfer to p0 or p1 does not lift.
pub const DSP_REASON: &str = "iWMMXt/XScale DSP: needs the xscale profile";

/// Why a transfer to p10 or p11 does not lift on a profile without VFP.
pub const VFP_REASON: &str = "VFP: needs the v6k profile";

/// The intrinsic of an LDC on the debug DTR: the coprocessor, `CRd`, the
/// `D` bit, the address and the word loaded from it.
pub const CP_LOAD: &str = "wince.cp_load";

/// The intrinsic of an STC on the debug DTR: the coprocessor, `CRd`, the
/// `D` bit and the address; its result is the word the store writes.
pub const CP_STORE: &str = "wince.cp_store";

/// Why an operation on any other coprocessor does not lift.
pub const OTHER_COPROC_REASON: &str = "coprocessor: CE has only p14 and p15 for system code";

/// The C function a device read calls.
pub const IO_READ: &str = "rl_wince_read";

/// The C function a device write calls.
pub const IO_WRITE: &str = "rl_wince_write";

static INTRINSICS: &[IntrinsicSig] = &[
    IntrinsicSig {
        name: CALL,
        args: 1,
        result: false,
    },
    IntrinsicSig {
        name: IMPORT,
        args: 1,
        result: false,
    },
    IntrinsicSig {
        name: CP_WRITE,
        args: 6,
        result: false,
    },
    IntrinsicSig {
        name: CP_READ,
        args: 5,
        result: true,
    },
    IntrinsicSig {
        name: CP_WRITE64,
        args: 4,
        result: false,
    },
    IntrinsicSig {
        name: CP_READ64,
        args: 3,
        result: true,
    },
    IntrinsicSig {
        name: CP_LOAD,
        args: 5,
        result: false,
    },
    IntrinsicSig {
        name: CP_STORE,
        args: 4,
        result: true,
    },
    IntrinsicSig {
        name: FPEXC_READ,
        args: 0,
        result: true,
    },
    IntrinsicSig {
        name: FPEXC_WRITE,
        args: 2,
        result: false,
    },
    IntrinsicSig {
        name: UNDEF_SITE,
        args: 2,
        result: false,
    },
];

/// The address map: all of a process's address space is memory.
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

fn push(b: &mut Block, op: Op, width: Option<Width>) -> Value {
    b.insts.push(Inst { op, width });
    Value((b.insts.len() - 1) as u32)
}

fn konst(b: &mut Block, w: Width, v: u64) -> Value {
    push(b, Op::Const(Konst::new(u128::from(v))), Some(w))
}

fn keep(b: &mut Block, want: impl Fn(&Op) -> bool) {
    let old = std::mem::take(&mut b.insts);
    let mut map: Vec<Value> = Vec::with_capacity(old.len());
    for inst in old {
        if !want(&inst.op) {
            map.push(Value(u32::MAX));
            continue;
        }
        let orphan = std::cell::Cell::new(false);
        let op = inst.op.map_values(&|v: &Value| {
            let m = map[v.index()];
            orphan.set(orphan.get() || m.0 == u32::MAX);
            m
        });
        if orphan.get() {
            map.push(Value(u32::MAX));
            continue;
        }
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

fn untimed(b: &mut Block) {
    keep(b, |op| {
        !matches!(op, Op::Tick(_) | Op::TickIf(..) | Op::Sync)
    });
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum CoprocForm {
    Data,
    Memory,
    Register,
    Pair,
}

fn coproc(word: u32) -> Option<(u32, CoprocForm)> {
    if word >> 28 == 0xF {
        return None;
    }
    let cp = word >> 8 & 0xF;
    match word >> 24 & 0xF {
        0xE if word & 0x10 == 0 => Some((cp, CoprocForm::Data)),
        0xE => Some((cp, CoprocForm::Register)),
        0xC if word & 0x0FE0_0000 == 0x0C40_0000 => Some((cp, CoprocForm::Pair)),
        0xC | 0xD => Some((cp, CoprocForm::Memory)),
        _ => None,
    }
}

/// What the frontend does with a coprocessor instruction before the
/// lifter sees it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Coproc {
    Lift,
    Undefined,
    Refuse(&'static str),
}

/// Whether `profile` has a VFP on p10 and p11.
#[must_use]
pub fn has_vfp(profile: Profile) -> bool {
    match profile {
        Profile::V6k | Profile::V7 => true,
        Profile::V3 | Profile::V4t | Profile::V5te | Profile::Xscale => false,
    }
}

/// Whether the ARM-state `word` takes the undefined-instruction exception
/// on `profile` as a coprocessor instruction CE's cores do not have.
#[must_use]
pub fn takes_undefined(word: u32, profile: Profile) -> bool {
    coproc_rule(word, profile) == Coproc::Undefined
}

fn coproc_rule(word: u32, profile: Profile) -> Coproc {
    let Some((cp, form)) = coproc(word) else {
        return Coproc::Lift;
    };
    let crd = word >> 12 & 0xF;
    match (cp, form) {
        (0 | 1, _) => Coproc::Refuse(DSP_REASON),
        (10 | 11, _) if has_vfp(profile) => Coproc::Lift,
        (10 | 11, _) => Coproc::Refuse(VFP_REASON),
        (14 | 15, CoprocForm::Data) | (15, CoprocForm::Memory) => Coproc::Undefined,
        (14, CoprocForm::Memory) if has_vfp(profile) && crd == 5 && word >> 22 & 1 == 0 => {
            Coproc::Lift
        }
        (14, CoprocForm::Memory) => Coproc::Undefined,
        (14 | 15, CoprocForm::Register | CoprocForm::Pair) => Coproc::Lift,
        _ => Coproc::Refuse(OTHER_COPROC_REASON),
    }
}

/// The block of an ARM-state instruction that takes the
/// undefined-instruction exception: the condition check of `relift-cpu-arm32`,
/// then the site and the trap.
fn undefined_block(word: u32, pc: u32, profile: Profile) -> Block {
    let mut b = Builder::new(regs::regs_for(profile), Width::W32, u64::from(pc));
    let mut st = St::for_profile(false, profile);
    st.cond_guard(&mut b, u128::from(word >> 28));
    let site = b.konst(Width::W32, u128::from(pc));
    let insn = b.konst(Width::W32, u128::from(word));
    b.intrinsic(UNDEF_SITE, &[site, insn], None);
    b.finish(
        4,
        Exit {
            next: Next::Const(u64::from(pc) + 4),
            flow: Flow::Trap(TRAP_UNDEF),
        },
    )
}

fn konst_of(b: &Block, v: Value) -> Option<u32> {
    match &b.insts.get(v.index())?.op {
        Op::Const(k) => u32::try_from(k.get()).ok(),
        _ => None,
    }
}

fn system_call(b: &Block, c: &Call) -> Option<(&'static str, Vec<u32>, Vec<Value>)> {
    let key = konst_of(b, *c.args.first()?)?;
    let arg = |i: usize| c.args.get(i).copied();
    if let "arm.cp_load" | "arm.cp_store" = c.name {
        let fields = vec![key >> 5 & 0xF, key >> 1 & 0xF, key & 1];
        return Some(match c.name {
            "arm.cp_load" => (CP_LOAD, fields, vec![arg(1)?, arg(2)?]),
            _ => (CP_STORE, fields, vec![arg(1)?]),
        });
    }
    let cp = 14 + (key >> if c.name.ends_with("64") { 8 } else { 14 } & 1);
    Some(match c.name {
        "arm.cp_write" => (
            CP_WRITE,
            vec![cp, key >> 11 & 7, key >> 7 & 0xF, key >> 3 & 0xF, key & 7],
            arg(1).into_iter().collect(),
        ),
        "arm.cp_read" => (
            CP_READ,
            vec![cp, key >> 11 & 7, key >> 7 & 0xF, key >> 3 & 0xF, key & 7],
            Vec::new(),
        ),
        "arm.cp_write64" => (
            CP_WRITE64,
            vec![cp, key >> 4 & 0xF, key & 0xF],
            arg(1).into_iter().collect(),
        ),
        "arm.cp_read64" => (CP_READ64, vec![cp, key >> 4 & 0xF, key & 0xF], Vec::new()),
        _ => return None,
    })
}

fn system_calls(b: &mut Block) {
    let old = std::mem::take(&mut b.insts);
    let src = Block {
        insts: old.clone(),
        ..b.clone()
    };
    let mut map: Vec<Value> = Vec::with_capacity(old.len());
    for inst in old {
        let renamed = match &inst.op {
            Op::Intrinsic(c) => system_call(&src, c),
            _ => None,
        };
        let fpexc = match &inst.op {
            Op::Intrinsic(c) if c.name == "arm.fpexc_read" => Some(FPEXC_READ),
            Op::Intrinsic(c) if c.name == "arm.fpexc_write" => Some(FPEXC_WRITE),
            _ => None,
        };
        let remap = |v: &Value| map[v.index()];
        let op = match (renamed, fpexc, &inst.op) {
            (None, Some(name), Op::Intrinsic(c)) => {
                Op::intrinsic(name, c.args.iter().map(remap).collect())
            }
            (Some((name, fields, values)), _, _) => {
                let mut args: Vec<Value> = fields
                    .iter()
                    .map(|&f| konst(b, Width::W32, u64::from(f)))
                    .collect();
                args.extend(values.iter().map(remap));
                Op::intrinsic(name, args)
            }
            _ => inst.op.map_values(&remap),
        };
        map.push(push(b, op, inst.width));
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

fn reason(b: &Block) -> Option<&'static str> {
    b.insts.iter().find_map(|i| match &i.op {
        Op::Intrinsic(c) if c.name.starts_with("arm.") => {
            Some("not available to CE user code on this profile")
        }
        Op::LoadExclusive { .. } | Op::StoreExclusive { .. } | Op::ClearExclusive => {
            Some("exclusive access: CE compilers for ARM emit none")
        }
        _ => None,
    })
}

/// The block of a transfer through an import slot: the instruction's
/// condition check and nothing else of its effects, then the import `id`;
/// a call goes on at `fall`, a jump returns through LR.
fn import_block(b: &Block, id: u32, call: bool, fall: u64) -> Block {
    let mut out = b.clone();
    keep(&mut out, |op| {
        !matches!(
            op,
            Op::Set(..)
                | Op::Store { .. }
                | Op::Load { .. }
                | Op::Intrinsic(_)
                | Op::IoStore { .. }
        )
    });
    if call {
        out.exit = Exit {
            next: Next::Const(fall),
            flow: Flow::Trap(id),
        };
        return out;
    }
    let n = konst(&mut out, Width::W32, u64::from(id));
    push(&mut out, Op::intrinsic(IMPORT, vec![n]), None);
    let lr = push(&mut out, Op::Get(regs::r(14)), Some(Width::W32));
    let thumb = push(&mut out, Op::Extract(lr, 0), Some(Width::W1));
    push(&mut out, Op::Set(regs::T, thumb), None);
    let mask = konst(&mut out, Width::W32, 0xFFFF_FFFE);
    let next = push(&mut out, Op::Bin(BinOp::And, lr, mask), Some(Width::W32));
    out.exit = Exit {
        next: Next::Dynamic(next),
        flow: Flow::Jump,
    };
    out
}

/// The frontend of a CE ARM program.
#[derive(Clone, Debug)]
pub struct Wince {
    profile: Profile,
    calls: BTreeSet<u32>,
    imports: BTreeMap<u32, u32>,
}

impl Wince {
    /// The frontend for `profile`.
    #[must_use]
    pub fn new(profile: Profile) -> Wince {
        Wince {
            profile,
            calls: BTreeSet::new(),
            imports: BTreeMap::new(),
        }
    }

    /// The frontend, with the computed jumps at `calls` lifted as calls and
    /// the transfers at `imports` (by address) lifted as calls of the
    /// import with that id.
    #[must_use]
    pub fn with_sites(
        profile: Profile,
        calls: BTreeSet<u32>,
        imports: BTreeMap<u32, u32>,
    ) -> Wince {
        Wince {
            profile,
            calls,
            imports,
        }
    }

    /// The profile.
    #[must_use]
    pub fn profile(&self) -> Profile {
        self.profile
    }

    /// Lifts the instruction at `pc` in Thumb (`thumb`) or ARM state from
    /// `image`, loaded at `base`.
    ///
    /// # Errors
    ///
    /// The address is outside the image, the instruction does not lift on
    /// the profile, or it is one CE user code does not run (SWI, a
    /// coprocessor transfer).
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
        if !thumb {
            match coproc_rule(word, self.profile) {
                Coproc::Lift => {}
                Coproc::Undefined => return Ok(undefined_block(word, pc, self.profile)),
                Coproc::Refuse(why) => {
                    return Err(LiftFailure {
                        insn: u64::from(word),
                        message: why.into(),
                    });
                }
            }
        }
        let l = lift::lift_for(word, pc, thumb, self.profile).map_err(|e| failure(word, &e))?;
        let mut b = l.block;
        system_calls(&mut b);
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
        if b.exit.flow == (Flow::Call { ret: fall }) && b.exit.next == Next::Const(0x08) {
            return Err(LiftFailure {
                insn: u64::from(word),
                message: "SWI: CE user code makes no supervisor calls".into(),
            });
        }
        if let Some(why) = reason(&b) {
            return Err(LiftFailure {
                insn: u64::from(word),
                message: why.into(),
            });
        }
        if let Some(&id) = self.imports.get(&pc) {
            let call = matches!(b.exit.flow, Flow::Call { .. }) || self.calls.contains(&pc);
            let mut out = import_block(&b, id, call, fall);
            untimed(&mut out);
            return Ok(out);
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
        untimed(&mut b);
        if let Flow::Call { ret } = b.exit.flow {
            let r = konst(&mut b, Width::W32, ret);
            push(&mut b, Op::intrinsic(CALL, vec![r]), None);
        }
        Ok(b)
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

impl Frontend for Wince {
    fn granule(&self) -> u64 {
        2
    }

    fn regs(&self) -> RegFile {
        regs::regs_for(self.profile)
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::r(13))
    }

    fn preserved(&self) -> Vec<Reg> {
        (4..12).chain([13]).map(regs::r).collect()
    }

    /// Lifts in ARM state at a word-aligned `pc` and in Thumb state
    /// otherwise; the build lifts through [`Wince::lift_at`], which is told
    /// the state.
    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let pc32 = pc as u32;
        self.lift_at(bytes, pc32, pc32, pc32 & 3 != 0)
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/arm32/abi.h", "relift/wince/run.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        Home::Field(field(reg))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (IMPORT, [id]) => format!("rl_wince_import_tail(c, mem, (uint32_t)({id}))"),
            (CALL, [r]) => format!("rl_arm32_call(c, (uint32_t)({r}))"),
            (CP_WRITE, [cp, o1, n, m, o2, v]) => format!(
                "rl_wince_cp_write(c, (uint32_t)({cp}), (uint32_t)({o1}), (uint32_t)({n}), (uint32_t)({m}), (uint32_t)({o2}), (uint32_t)({v}))"
            ),
            (CP_READ, [cp, o1, n, m, o2]) => format!(
                "rl_wince_cp_read(c, (uint32_t)({cp}), (uint32_t)({o1}), (uint32_t)({n}), (uint32_t)({m}), (uint32_t)({o2}))"
            ),
            (CP_WRITE64, [cp, o1, m, v]) => format!(
                "rl_wince_cp_write64(c, (uint32_t)({cp}), (uint32_t)({o1}), (uint32_t)({m}), (uint64_t)({v}))"
            ),
            (CP_READ64, [cp, o1, m]) => format!(
                "rl_wince_cp_read64(c, (uint32_t)({cp}), (uint32_t)({o1}), (uint32_t)({m}))"
            ),
            (CP_LOAD, [cp, crd, d, a, w]) => format!(
                "rl_wince_cp_load(c, (uint32_t)({cp}), (uint32_t)({crd}), (uint32_t)({d}), (uint32_t)({a}), (uint32_t)({w}))"
            ),
            (CP_STORE, [cp, crd, d, a]) => format!(
                "rl_wince_cp_store(c, (uint32_t)({cp}), (uint32_t)({crd}), (uint32_t)({d}), (uint32_t)({a}))"
            ),
            (FPEXC_READ, []) => "rl_wince_fpexc_read(c)".to_owned(),
            (FPEXC_WRITE, [v, g]) => {
                format!("rl_wince_fpexc_write(c, (uint32_t)({v}), (unsigned)({g}))")
            }
            (UNDEF_SITE, [pc, w]) => {
                format!("rl_wince_undef_site(c, (uint32_t)({pc}), (uint32_t)({w}))")
            }
            _ => return None,
        })
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        INTRINSICS
    }

    fn trap(&self, code: u32) -> String {
        if code == TRAP_UNDEF {
            return "rl_wince_undefined(c, mem)".into();
        }
        format!("rl_wince_import(c, mem, {code:#x}u)")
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

    fn io_calls(&self) -> (&'static str, &'static str) {
        (IO_READ, IO_WRITE)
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
            (FpOp::Sqrt, w @ (32 | 64), [x]) => Some(format!("rl_wince_fsqrt{w}({x})")),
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
            COND_FAIL => Some(format!(
                "rl_wince_cond_fail(c, mem, UINT64_C({:#x}))",
                pc + if insn & RAW_THUMB != 0 { 2 } else { 4 }
            )),
            VFP_VECTOR => Some(format!(
                "rl_wince_vfp_vector(c, mem, UINT64_C({pc:#x}), {:#x}u)",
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

    #[test]
    fn the_pair_of_a_bl_and_a_blx_names_its_target() {
        assert_eq!(
            pair_target(0xF000, 0xF80E, 0x1002),
            Some((0x1002 + 2 + 0x1C, true))
        );
        assert_eq!(pair_target(0xF000, 0xE802, 0x1002), Some((0x1008, false)));
        assert_eq!(pair_target(0xF000, 0xE803, 0x1002), None);
        assert_eq!(pair_target(0x1234, 0xF800, 0x1002), None);
    }
}
