//! The lowering entry point: decoded programs to SPIR-V with
//! `relift-gpu-nv`'s module builder ([`relift_gpu_nv::spirv`]), as
//! `relift-gpu-r700` and `relift-gpu-pica` do.
//!
//! RDNA 2 (gfx1030) compute programs in wave32 lower in the known-answer
//! form ([`Options::known_answer`]): one GLCompute invocation runs the
//! whole wave. Every scalar register is a `u32` function variable, SCC is a
//! `u32` holding 0 or 1, and every vector register is a function variable
//! of 32 `u32` lanes. A vector instruction becomes a loop over the 32 lanes
//! that runs the lanes set in `EXEC_LO` and leaves the others unchanged;
//! its scalar sources are read and its scalar results (VCC, carry-out,
//! compare masks, EXEC) written outside that loop, so every lane sees the
//! state from before the instruction, and a lane mask result has zero bits
//! for the lanes `EXEC` leaves out ("V_CMP_* ⇒ VCC\[n\] = EXEC\[n\] & (test
//! passed for thread\[n\])", RDNA 2 ISA §3.9). The program becomes a loop
//! over the program counter with one switch case per basic block, the
//! dispatch form of `relift-gpu-r700`.
//!
//! The known-answer interface is one storage buffer ([`KAT_BINDING`]) of
//! [`KAT_WORDS`] words: the scalar file by operand code at [`KAT_SGPR`]
//! (SCC in the `NULL` slot, [`KAT_SCC`]), [`KAT_FAULT`], the vector file at
//! [`KAT_VGPR`] (`v * 32 + lane`) and the memory window at [`KAT_MEMORY`]
//! that global and buffer addresses index in bytes. The registers the
//! program names are read from the buffer at the start and written back
//! when it ends; the others stay as they were.
//!
//! Float arithmetic is IEEE 754 binary32 with the MODE register the
//! dispatch gives ([`Options::float_mode`], `COMPUTE_PGM_RSRC1.FLOAT_MODE`,
//! ISA §3.12.1): only round to nearest even with single-precision denormals
//! kept on input and output (`FP_DENORM[1:0] = 3`) lowers, and the module
//! asks for `DenormPreserve`, `SignedZeroInfNanPreserve` and
//! `RoundingModeRTE` on 32-bit floats. Fused operations use
//! `GLSL.std.450 Fma`, which the host must run fused. The bits of a NaN
//! produced by arithmetic are not specified by the manual and not modelled;
//! the min, max and median family follow the manual to the bit, quieting
//! signalling NaNs in IEEE mode ([`Options::ieee`]).
//!
//! Anything else answers [`LowerError::Unsupported`] naming the
//! instruction: transcendental and approximate operations, 16- and 64-bit
//! vector arithmetic, DPP, SDWA, LDS, images, scalar memory, indirect and
//! subroutine flow, and the CLAMP and OP_SEL modifiers.

mod salu;
mod tx;
mod valu;
mod vmem;

use crate::{Inst, Isa};

/// The pipeline stage a program runs in.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stage {
    Vertex,
    Pixel,
    Compute,
    Geometry,
    Hull,
    Domain,
}

/// What a lowering needs besides the instructions.
#[derive(Clone, Debug)]
pub struct Options {
    pub stage: Stage,
    /// 32 or 64 lanes.
    pub wave64: bool,
    /// Emit the known-answer form: a compute entry point whose inputs and
    /// outputs are one storage buffer, for `relift-gpu-spvi`.
    pub known_answer: bool,
    /// The MODE register's round and denormal fields the wave starts with
    /// (`FP_ROUND` in bits 3:0, `FP_DENORM` in bits 7:4), as
    /// `COMPUTE_PGM_RSRC1.FLOAT_MODE` gives them.
    pub float_mode: u8,
    /// MODE.IEEE: the min and max family quiet signalling NaNs.
    pub ieee: bool,
}

impl Options {
    /// The known-answer form of a wave32 compute program with every
    /// denormal kept, round to nearest even and IEEE mode on.
    pub fn known_answer_compute() -> Options {
        Options {
            stage: Stage::Compute,
            wave64: false,
            known_answer: true,
            float_mode: 0xf0,
            ieee: true,
        }
    }
}

/// Why a program could not be lowered.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum LowerError {
    /// The generation, the form or an instruction has no lowering yet.
    Unsupported(String),
}

impl std::fmt::Display for LowerError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            LowerError::Unsupported(what) => write!(f, "no lowering yet: {what}"),
        }
    }
}

impl std::error::Error for LowerError {}

/// A generation's lowering.
pub trait Lower {
    /// SPIR-V words for `program`.
    fn lower(&self, program: &[Inst], options: &Options) -> Result<Vec<u32>, LowerError>;
}

impl Lower for Isa {
    fn lower(&self, program: &[Inst], options: &Options) -> Result<Vec<u32>, LowerError> {
        match self {
            Isa::Gfx10_3 => tx::lower(program, options),
        }
    }
}

/// The descriptor set 0 binding of the known-answer buffer.
pub const KAT_BINDING: u32 = 0;
/// Word of scalar operand code 0 (`s0`); code `c` is at `KAT_SGPR + c`.
pub const KAT_SGPR: u32 = 0;
/// SCC, 0 or 1, in the slot of the `NULL` operand code (125).
pub const KAT_SCC: u32 = KAT_SGPR + 125;
/// Bits the run sets for what the known-answer form cannot do exactly
/// ([`fault`]).
pub const KAT_FAULT: u32 = 128;
/// Word of `v0` lane 0; `v[n]` lane `l` is at `KAT_VGPR + 32 * n + l`.
pub const KAT_VGPR: u32 = 256;
/// Word of memory byte address 0.
pub const KAT_MEMORY: u32 = KAT_VGPR + 256 * 32;
/// Bytes of the memory window.
pub const KAT_MEMORY_BYTES: u32 = 16384;
/// Length of the known-answer buffer in words.
pub const KAT_WORDS: u32 = KAT_MEMORY + KAT_MEMORY_BYTES / 4;

/// [`KAT_FAULT`] bits.
pub mod fault {
    /// A memory access was not aligned to its size.
    pub const MISALIGNED: u32 = 1;
    /// A memory access fell outside the window.
    pub const OUTSIDE: u32 = 2;
    /// A buffer resource used swizzling, ADD_TID or an OOB_SELECT other
    /// than 3; the access was dropped.
    pub const RESOURCE: u32 = 4;
    /// The program ran past its last instruction or into S_CODE_END.
    pub const RAN_OFF: u32 = 8;
}
