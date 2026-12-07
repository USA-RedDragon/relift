//! What the lifter and the generated templates of `relift-cpu-x86` share:
//! the trap and intrinsic codes, [`LiftError`], the template signature, the
//! template names ([`encoding`], [`encoding64`], generated) and the runtime
//! of the cut line ([`rt`]). The templates are crates of their own
//! (`cpus/x86/templates`), so they cannot live in the lifter's crate.

pub mod encoding;
pub mod encoding64;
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
