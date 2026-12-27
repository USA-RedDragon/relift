//! What the lifter and the generated templates of `relift-cpu-x86` share:
//! the trap and intrinsic codes, [`LiftError`], the template signature, the
//! template names ([`encoding`], [`encoding64`], generated) and the runtime
//! of the cut line ([`rt`]). The templates are crates of their own
//! (`cpus/x86/templates`), so they cannot live in the lifter's crate.

pub mod encoding;
pub mod encoding64;
pub mod encoding_sys;
pub mod fp;
pub mod rt;
pub mod tab;

use core::fmt;

use relift_ir::Builder;

use crate::decode::{DecodeError, Map};
use rt::St;

/// Added to an exception vector to give its trap or guard code.
pub const FAULT_BASE: u32 = 0x100;

/// Added to the vector of `INT n` to give its trap code; `INT 0x80` is
/// `INT_BASE + 0x80`.
pub const INT_BASE: u32 = 0x200;

/// The trap code of `int 0x80`.
pub const TRAP_INT80: u32 = INT_BASE + 0x80;

/// The trap code of `SYSENTER`, with EIP after the instruction: the
/// guest layer's system call entry (relift recompiles user code, so the
/// model's switch to the kernel through the SYSENTER MSRs is the guest
/// layer's, not the CPU's).
pub const TRAP_SYSENTER: u32 = 0x300;

/// The trap code of `SYSCALL` in 64-bit mode, with RIP after the
/// instruction: the guest layer's system call entry. The runtime gives RCX
/// the return address and R11 RFLAGS before the guest layer sees it, as
/// the instruction does.
pub const TRAP_SYSCALL: u32 = 0x301;

/// The guard code of an instruction with floating-point operations run while
/// MXCSR (for SSE) or the x87 control word unmasks an exception: the block
/// starts with this guard, as an exception raised in the middle would have
/// to undo the effects before it; relift does not lift unmasked
/// floating-point exceptions yet, and the runtime stops there.
pub const TRAP_FP_UNMASKED: u32 = 0x302;

/// The intrinsic every trap block calls first: `x86.eip(eip)` records the
/// EIP the trap reports (at the instruction for a fault, after it for
/// `INT n` and `SYSENTER`) in the context.
pub const EIP: &str = "x86.eip";

/// The intrinsic of a segment register load: `x86.load_seg(seg, sel)`
/// (the model's segment number, ES CS SS DS FS GS, and the selector, both
/// 32 bits) gives the segment's new base. The guest layer resolves the
/// selector in its descriptor tables; a selector it refuses ends the run
/// with a pending fault.
pub const LOAD_SEG: &str = "x86.load_seg";

/// The intrinsic of a string instruction: `x86.str(spec, esi, edi, ecx, eax,
/// df)` runs every iteration the repeat prefix asks for (the model's
/// `exec_rep` loops on a run-time count, which one block cannot) and gives
/// how many it ran. Lifted code keeps registers in C locals between
/// instructions, so every register the runtime needs is an argument and
/// every result comes back as a value: [`STRV`] gives the last loaded value
/// (LODS) or the flags of the last compare. `spec` is
/// `kind | rep << 4 | size << 8` (see [`string`]).
pub const STR: &str = "x86.str";

/// `x86.strv(spec, esi, edi, n, eax, df)`: after [`STR`] ran `n`
/// iterations from the same registers, EAX as LODS leaves it, or the
/// compare's EFLAGS bits CF, PF, AF, ZF, SF and OF in their positions.
pub const STRV: &str = "x86.strv";

/// The intrinsic of a store under a run-time condition (the masked
/// stores VMASKMOV and VPMASKMOV, one per element):
/// `x86.store_if(cond, addr, value, bytes)` writes the low `bytes` bytes of
/// `value` at `addr` when `cond` is 1 and does not touch memory otherwise,
/// so a masked-off element never faults (SDM VMASKMOV: "Faults occur only
/// due to mask-bit required memory accesses").
pub const STORE_IF: &str = "x86.store_if";

/// The intrinsic of a load under a run-time condition (the masked loads
/// VMASKMOV and VPMASKMOV, one per element): `x86.load_if(cond, addr,
/// bytes)` gives the `bytes` bytes at `addr` when `cond` is 1 and 0 without
/// touching memory otherwise, so a masked-off element never faults.
pub const LOAD_IF: &str = "x86.load_if";

/// The intrinsic of `RDTSC`: `x86.rdtsc()` gives the 64-bit time stamp
/// counter, which the runtime reads from the host's monotonic clock (a guest
/// can only use it to measure time, never to know a fixed value).
pub const RDTSC: &str = "x86.rdtsc";

/// The intrinsic of `SGDT` and `SIDT` in 64-bit mode: `x86.desc(which)`
/// gives the descriptor-table register `which` (0 GDTR, 1 IDTR) as user
/// code reads it, the limit in bits 15:0 and the base in bits 79:16. What a
/// user process sees is the guest system's choice (UMIP emulation on Linux,
/// a CPU number in the IDT limit on macOS), so the runtime's guest layer
/// sets it.
pub const DESC: &str = "x86.desc";

/// The intrinsic of `CPUID`: `x86.cpuid(leaf, subleaf, reg)` gives register
/// `reg` (0 EAX, 1 EBX, 2 ECX, 3 EDX) of the answer the runtime reports for
/// the leaf, the same on every host so a lifted program sees one CPU.
pub const CPUID: &str = "x86.cpuid";

/// The measured Zen 2 binary32 reciprocal.
pub const ZEN2_RCP_F32: &str = "x86.zen2_rcp_f32";

/// The measured Zen 2 binary32 reciprocal square root.
pub const ZEN2_RSQRT_F32: &str = "x86.zen2_rsqrt_f32";

/// The intrinsic of `IN` and `INS` in the system set:
/// `x86.port_in(port, bits)` gives the 8, 16 or 32-bit value the guest
/// layer's device at `port` (16 bits) answers.
pub const PORT_IN: &str = "x86.port_in";

/// The intrinsic of `OUT` and `OUTS` in the system set:
/// `x86.port_out(port, value, bits)` writes the low `bits` of `value` to
/// the guest layer's device at `port`.
pub const PORT_OUT: &str = "x86.port_out";

/// The intrinsic of `RDMSR` in the system set: `x86.rdmsr(msr)` gives the
/// 64-bit model-specific register the guest layer holds for `msr`.
pub const RDMSR: &str = "x86.rdmsr";

/// The intrinsic of `WRMSR` in the system set: `x86.wrmsr(msr, value)`.
pub const WRMSR: &str = "x86.wrmsr";

/// The intrinsic of a system instruction with no value in the system set:
/// `x86.sys(op, a, b)`, `op` one of [`sys`]'s codes; it gives a 64-bit
/// result where the operation reads one (a control register, a descriptor
/// table register).
pub const SYS: &str = "x86.sys";

/// The codes of [`SYS`].
pub mod sys {
    /// `HLT`: wait for an interrupt.
    pub const HLT: u32 = 0;
    /// `MOV r32, CRn`: control register `a`.
    pub const READ_CR: u32 = 1;
    /// `MOV CRn, r32`: control register `a` gets `b`.
    pub const WRITE_CR: u32 = 2;
    /// `INVLPG`: the page of linear address `a`.
    pub const INVLPG: u32 = 4;
    /// A read of descriptor-table register `a` (0 GDTR base, 1 GDTR
    /// limit, 2 IDTR base, 3 IDTR limit, 4 LDTR, 5 TR): `SGDT`, `SIDT`,
    /// `SLDT`, `STR`.
    pub const READ_DT: u32 = 5;
    /// A write of descriptor-table register `a` with `b`: `LGDT`, `LIDT`.
    pub const WRITE_DT: u32 = 6;
    /// `LLDT` (`a` 0) and `LTR` (`a` 1) of selector `b`.
    pub const LOAD_SEL: u32 = 7;
    /// A far `JMP`, `CALL`, `RET` or `IRETD` to selector `a`, offset `b`:
    /// the guest layer checks the selector, which CS then holds.
    pub const FAR: u32 = 10;
}

/// Why an instruction was not lifted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// The bytes do not hold a whole instruction.
    Decode(DecodeError),
    /// The opcode has no template yet (with a VEX prefix when the flag is
    /// set).
    NoTemplate(Map, u8, bool),
    /// The model raises #UD for this form (lifted as a trap by
    /// the lifter).
    Undefined(encoding::Encoding),
    /// The model raises #UD for this 64-bit mode form.
    Undefined64(encoding64::Encoding),
    /// The model leaves a value undefined at this site and no native
    /// measurement says what the CPU gives.
    Unmeasured(&'static str),
    /// The form of this template the generator could not build (one of a
    /// template's split cases).
    Unsupported(encoding::Encoding),
    /// The form of this 64-bit mode template the generator could not build.
    Unsupported64(encoding64::Encoding),
    /// The model raises #UD for this form of the system set.
    UndefinedSys(encoding_sys::Encoding),
    /// The form of this system-set template the generator could not build.
    UnsupportedSys(encoding_sys::Encoding),
    /// The system mode refuses the instruction: an extension the profile's
    /// CPU (a Pentium III) does not have.
    NotInProfile(Map, u8),
    /// A combination `St` cannot express.
    Inexpressible(&'static str),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => write!(f, "{e:?}"),
            LiftError::NoTemplate(m, op, vex) => {
                let v = if *vex { "VEX " } else { "" };
                write!(f, "no template for {v}{m:?} {op:#04x}")
            }
            LiftError::Undefined(e) => write!(f, "{e:?} raises #UD"),
            LiftError::Undefined64(e) => write!(f, "{e:?} raises #UD in 64-bit mode"),
            LiftError::Unmeasured(s) => write!(f, "an unmeasured undefined value in {s}"),
            LiftError::Unsupported(e) => write!(f, "a form of {e:?} is not generated"),
            LiftError::Unsupported64(e) => {
                write!(f, "a 64-bit mode form of {e:?} is not generated")
            }
            LiftError::UndefinedSys(e) => write!(f, "{e:?} raises #UD at CPL 0"),
            LiftError::UnsupportedSys(e) => write!(f, "a CPL 0 form of {e:?} is not generated"),
            LiftError::NotInProfile(m, op) => {
                write!(f, "{m:?} {op:#04x} is not in the system profile's CPU")
            }
            LiftError::Inexpressible(what) => write!(f, "{what} is not lifted"),
        }
    }
}

impl core::error::Error for LiftError {}

impl From<DecodeError> for LiftError {
    fn from(e: DecodeError) -> LiftError {
        LiftError::Decode(e)
    }
}

/// A generated template: emits the instruction's operations.
pub type GenFn = fn(u64, &mut Builder, &mut St<'_>) -> Result<(), LiftError>;
