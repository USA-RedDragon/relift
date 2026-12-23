//! Lifting PowerPC instructions to `relift-ir` from the templates generated
//! from the Sail model (`generated.rs`, see `cpus/ppc/gen/README.md`).
//!
//! One instruction is one block. Its exit is the branch the template
//! recorded (a known target, a computed one, or either under a condition,
//! which becomes a select with the next instruction), a trap for `sc`, or
//! the next instruction. A branch that writes LR with its own return
//! address (`LK` = 1) is a call; `bclr` without `LK` is a return, under a
//! condition a return to `select(cond, LR, next)` whose constant arm the
//! analysis and the emitter take as the fall-through
//! ([`relift_ir::Block::fall_through`]).

mod generated;
pub mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, Next, Op, Value, Width};

use crate::decode::{DecodeError, Encoding, decode};
use crate::{Profile, regs};
use rt::{St, Target};

/// The trap code of `sc`; the runtime finds the call number in r0.
pub const SC_TRAP: u32 = 0x100;

/// The guard code of a trap instruction whose condition holds: the
/// runtime raises the program interrupt at the instruction.
pub const TRAP: u32 = 0x200;

/// The guard code of a floating-point estimate (`fres`, `frsqrte`) of an
/// operand whose result on the CPU no source gives: the runtime stops with
/// a report naming the instruction and the operand.
pub const FP_UNKNOWN: u32 = 0x300;

/// The guard code of an instruction the CPU treats as illegal in its
/// current state (`dcbz_l` with HID2[LCE] clear): the program interrupt.
pub const ILLEGAL: u32 = 0x500;

/// The guard code of the alignment interrupt (`dcbz_l` with HID0[DCE]
/// clear).
pub const ALIGNMENT: u32 = 0x600;

/// The Gekko floating-point unavailable interrupt (MSR[FP] clear).
pub const FP_UNAVAILABLE: u32 = 0x800;

/// The intrinsic of a supervisor operation on run-time state:
/// `ppc.sup(op, a, cond) -> u64`, the guest layer's `rl_ppc_sup`, run when
/// `cond` is 1 (see `system.sail` for the operations).
pub const SUP: &str = "ppc.sup";

/// The intrinsic that gives the time base: `() -> u64`.
pub const TIME_BASE: &str = "ppc_timebase";

/// The intrinsic of a load under a run-time condition (the quantized loads,
/// whose size the GQR type gives at run time, and `lvrx`, which loads
/// nothing from an aligned address): `ppc.load_if(cond, addr, bytes)`
/// gives the `bytes` bytes (up to 16) at `addr`, big-endian, as a 128-bit
/// value when `cond` is 1, and 0 without touching memory otherwise.
pub const LOAD_IF: &str = "ppc.load_if";

/// The intrinsic of a store under a run-time condition: `ppc.store_if(cond,
/// addr, value, bytes)` writes the low `bytes` bytes (up to 16) of the
/// 128-bit `value` at `addr`, big-endian, when `cond` is 1 and does not
/// touch memory otherwise.
pub const STORE_IF: &str = "ppc.store_if";

/// What lifting needs to know besides the word.
#[derive(Clone, Copy, Debug)]
pub struct Options {
    /// The CPU.
    pub profile: Profile,
    /// MSR[SF]: 64-bit mode, only on a 64-bit implementation. Games run
    /// with the profile's own mode ([`Profile::mode64`]); 64-bit Linux
    /// programs run with SF = 1.
    pub mode64: bool,
    /// MSR[PR] = 0: the program runs privileged (a console's), so the
    /// supervisor instructions lift; user programs (Linux) leave it clear
    /// and those instructions are undefined.
    pub supervisor: bool,
}

impl Options {
    /// The options of code on `profile` in the profile's own mode.
    pub fn new(profile: Profile) -> Options {
        Options {
            profile,
            mode64: profile.mode64(),
            supervisor: false,
        }
    }
}

/// Why an instruction was not lifted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// The word did not decode.
    Decode(DecodeError),
    /// The model leaves the encoding undefined (an SPR it does not have).
    Undefined(Encoding),
    /// A combination the templates cannot express.
    Unsupported(Encoding),
    /// The template did something the lifter cannot express.
    Cut(&'static str),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => e.fmt(f),
            LiftError::Undefined(e) => write!(f, "{e:?} with these fields is undefined"),
            LiftError::Unsupported(e) => write!(f, "{e:?} with these fields is not lifted"),
            LiftError::Cut(what) => write!(f, "{what} is not lifted"),
        }
    }
}

impl core::error::Error for LiftError {}

impl From<DecodeError> for LiftError {
    fn from(e: DecodeError) -> LiftError {
        LiftError::Decode(e)
    }
}

/// Whether `enc` has a generated template.
pub fn has_template(enc: Encoding) -> bool {
    generated::template(enc).is_some()
}

/// A generated template: emits the instruction's operations.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), LiftError>;

/// One lifted instruction.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The encoding.
    pub encoding: Encoding,
}

/// Lifts the word `word` at `pc`.
///
/// # Errors
///
/// The word does not decode on the profile, or its template cannot lift it.
pub fn lift_word(word: u32, pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    let enc = decode(word, opts.profile)?;
    let template = generated::template(enc).ok_or(LiftError::Unsupported(enc))?;
    let mut b = Builder::new(regs::regs(), Width::W64, pc);
    let mut st = St::new(pc, opts.profile, opts.mode64 && opts.profile.is_64());
    st.supervisor = opts.supervisor;
    // The guest OS switches FP owners lazily. Trap before even reading
    // an FPR or accessing memory; rfi retries this same instruction.
    if opts.supervisor
        && matches!(opts.profile, Profile::Gekko | Profile::Broadway)
        && matches!(crate::decode::class(enc), "fp" | "fpldst" | "ps" | "psldst")
    {
        let msr = b.get(regs::MSR);
        let fp = b.extract(msr, 13, Width::W1);
        let unavailable = b.not(fp);
        b.guard(unavailable, FP_UNAVAILABLE);
    }
    template(word, &mut b, &mut st)?;
    if let Some(e) = st.bad {
        return Err(LiftError::Cut(e));
    }
    let after = pc.wrapping_add(4);
    let after = if opts.mode64 && opts.profile.is_64() {
        after
    } else {
        after & 0xFFFF_FFFF
    };
    if st.syscall {
        let next = b.konst(Width::W64, u128::from(after));
        b.set(regs::PC, next);
    }
    let link = word & 1 == 1
        && matches!(
            enc,
            Encoding::B | Encoding::Bc | Encoding::Bclr | Encoding::Bcctr
        );
    let exit = if st.syscall {
        Exit {
            next: Next::Const(after),
            flow: Flow::Trap(SC_TRAP),
        }
    } else {
        match st.branch {
            None => Exit {
                next: Next::Const(after),
                flow: Flow::Jump,
            },
            Some((t, g)) => {
                let next = match (t, g) {
                    (Target::Const(c), None) => Next::Const(c),
                    (Target::Dynamic(v), None) => Next::Dynamic(v),
                    (Target::Const(c), Some(g)) => Next::Select {
                        cond: g,
                        taken: c,
                        not_taken: after,
                    },
                    (Target::Dynamic(v), Some(g)) => {
                        let n = b.konst(Width::W64, u128::from(after));
                        Next::Dynamic(b.select(g, v, n))
                    }
                };
                let flow = if link && g.is_none() {
                    Flow::Call { ret: after }
                } else if enc == Encoding::Bclr && !link {
                    Flow::Return
                } else {
                    Flow::Jump
                };
                Exit { next, flow }
            }
        }
    };
    let mut block = relift_ir::dce(&relift_ir::simplify(&b.finish(4, exit)));
    settle_exit(&mut block, link, enc, after);
    Ok(Lifted {
        block,
        encoding: enc,
    })
}

/// Gives an exit whose condition is constant (`blr`, whose BO says
/// "always") the unconditional form, with its call or return kind.
fn settle_exit(block: &mut Block, link: bool, enc: Encoding, after: u64) {
    let consts = relift_ir::opt::constants(block);
    let known = |v: Value| consts.get(v.index()).copied().flatten();
    let (next, taken) = match block.exit.next {
        Next::Select {
            cond,
            taken,
            not_taken,
        } => match known(cond) {
            Some(0) => (Next::Const(not_taken), false),
            Some(_) => (Next::Const(taken), true),
            None => return,
        },
        Next::Dynamic(v) => match block.insts.get(v.index()).map(|i| &i.op) {
            Some(Op::Select(c, t, f)) => match known(*c) {
                Some(0) => match known(*f) {
                    Some(n) => (Next::Const(n as u64), false),
                    None => (Next::Dynamic(*f), false),
                },
                Some(_) => (Next::Dynamic(*t), true),
                None => return,
            },
            _ => (Next::Dynamic(v), true),
        },
        Next::Const(n) => (Next::Const(n), n != after),
    };
    if matches!(block.exit.flow, Flow::Trap(_)) {
        return;
    }
    block.exit.flow = if link && taken {
        Flow::Call { ret: after }
    } else if enc == Encoding::Bclr && !link && taken {
        Flow::Return
    } else {
        Flow::Jump
    };
    block.exit.next = next;
}

/// Lifts the instruction at the start of `bytes` (big-endian) at `pc`.
///
/// # Errors
///
/// Fewer than four bytes, or [`lift_word`]'s errors.
pub fn lift(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    let w: [u8; 4] = bytes
        .get(..4)
        .and_then(|s| s.try_into().ok())
        .ok_or(LiftError::Cut("an instruction past the end of the bytes"))?;
    lift_word(u32::from_be_bytes(w), pc, opts)
}
