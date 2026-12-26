//! Opcode tables and instruction types of Xenos (Xbox 360 GPU) shader
//! microcode. Opcode numbers and field names follow Mesa freedreno's a2xx
//! tables (`src/freedreno/ir2/instr-a2xx.h`, MIT), where they agree with
//! Xenos; the fields that differ on Xenos are from XenosRecomp
//! (`XenosRecomp/shader_code.h`, MIT) and checked against Xenia's
//! `src/xenia/gpu/ucode.h` (facts only). README.md lists each difference.

/// The shader stage a program runs in. Export register numbers depend on it.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Stage {
    Vertex,
    Pixel,
}

/// Control-flow opcodes (bits 44..48 of a 48-bit CF instruction).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum CfOp {
    Nop,
    Exec,
    ExecEnd,
    CondExec,
    CondExecEnd,
    CondExecPred,
    CondExecPredEnd,
    LoopStart,
    LoopEnd,
    CondCall,
    Return,
    CondJmp,
    Alloc,
    CondExecPredClean,
    CondExecPredCleanEnd,
    MarkVsFetchDone,
}

impl CfOp {
    /// Every CF opcode, in encoding order (all 16 values are defined).
    pub const ALL: [CfOp; 16] = [
        CfOp::Nop,
        CfOp::Exec,
        CfOp::ExecEnd,
        CfOp::CondExec,
        CfOp::CondExecEnd,
        CfOp::CondExecPred,
        CfOp::CondExecPredEnd,
        CfOp::LoopStart,
        CfOp::LoopEnd,
        CfOp::CondCall,
        CfOp::Return,
        CfOp::CondJmp,
        CfOp::Alloc,
        CfOp::CondExecPredClean,
        CfOp::CondExecPredCleanEnd,
        CfOp::MarkVsFetchDone,
    ];

    pub fn from_bits(v: u32) -> Option<CfOp> {
        CfOp::ALL.get(v as usize).copied()
    }

    pub fn bits(self) -> u32 {
        self as u32
    }

    /// The a2xx name (Mesa's `instr_cf_opc_t`).
    pub fn name(self) -> &'static str {
        match self {
            CfOp::Nop => "NOP",
            CfOp::Exec => "EXEC",
            CfOp::ExecEnd => "EXEC_END",
            CfOp::CondExec => "COND_EXEC",
            CfOp::CondExecEnd => "COND_EXEC_END",
            CfOp::CondExecPred => "COND_PRED_EXEC",
            CfOp::CondExecPredEnd => "COND_PRED_EXEC_END",
            CfOp::LoopStart => "LOOP_START",
            CfOp::LoopEnd => "LOOP_END",
            CfOp::CondCall => "COND_CALL",
            CfOp::Return => "RETURN",
            CfOp::CondJmp => "COND_JMP",
            CfOp::Alloc => "ALLOC",
            CfOp::CondExecPredClean => "COND_EXEC_PRED_CLEAN",
            CfOp::CondExecPredCleanEnd => "COND_EXEC_PRED_CLEAN_END",
            CfOp::MarkVsFetchDone => "MARK_VS_FETCH_DONE",
        }
    }

    /// Whether the opcode runs ALU and fetch instructions.
    pub fn is_exec(self) -> bool {
        matches!(
            self,
            CfOp::Exec
                | CfOp::ExecEnd
                | CfOp::CondExec
                | CfOp::CondExecEnd
                | CfOp::CondExecPred
                | CfOp::CondExecPredEnd
                | CfOp::CondExecPredClean
                | CfOp::CondExecPredCleanEnd
        )
    }

    /// Whether the opcode ends the program once its condition holds.
    pub fn ends(self) -> bool {
        matches!(
            self,
            CfOp::ExecEnd | CfOp::CondExecEnd | CfOp::CondExecPredEnd | CfOp::CondExecPredCleanEnd
        )
    }
}

/// What an exec instruction's condition tests.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum ExecCond {
    /// `EXEC`, `EXEC_END`: always runs.
    Always,
    /// `COND_EXEC*` and `COND_EXEC_PRED_CLEAN*`: runs when bool constant
    /// `index` equals `value`.
    Bool { index: u32, value: bool },
    /// `COND_PRED_EXEC*`: runs when the predicate `p0` equals `value`.
    Pred { value: bool },
}

/// An exec CF instruction: runs `count` ALU or fetch instructions from
/// instruction slot `addr` (slots are 3 dwords from the start of the program).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Exec {
    pub op: CfOp,
    pub addr: u32,
    pub count: u32,
    pub is_yield: bool,
    /// Two bits per instruction: bit 0 fetch (1) or ALU (0), bit 1 serialize.
    pub sequence: u32,
    /// The 6-bit vertex-cache field (meaning unknown in every source).
    pub vc: u32,
    pub cond: ExecCond,
    /// The predicate-clean bit (Xenos only; implied set for
    /// `COND_EXEC_PRED_CLEAN*`, absent from `COND_EXEC*`).
    pub pred_clean: bool,
    pub abs_addr: bool,
}

impl Exec {
    /// Whether instruction `i` of the exec is a fetch.
    pub fn is_fetch(&self, i: u32) -> bool {
        (self.sequence >> (2 * i)) & 1 != 0
    }

    /// Whether instruction `i` of the exec carries the serialize bit.
    pub fn is_serialized(&self, i: u32) -> bool {
        (self.sequence >> (2 * i + 1)) & 1 != 0
    }
}

/// The condition fields of `COND_CALL` and `COND_JMP`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Branch {
    /// Ignores the condition (a2xx `force_call`).
    pub unconditional: bool,
    /// Tests the predicate instead of a bool constant.
    pub predicated: bool,
    pub bool_index: u32,
    pub value: bool,
}

/// ALLOC buffer selects.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum AllocKind {
    None,
    /// Vertex shader position.
    Position,
    /// Vertex shader interpolators or pixel shader colors.
    ParamOrPixel,
    /// Memory export.
    Memory,
}

impl AllocKind {
    pub fn from_bits(v: u32) -> AllocKind {
        match v & 3 {
            0 => AllocKind::None,
            1 => AllocKind::Position,
            2 => AllocKind::ParamOrPixel,
            _ => AllocKind::Memory,
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            AllocKind::None => "NO_ALLOC",
            AllocKind::Position => "POSITION",
            AllocKind::ParamOrPixel => "PARAM_PIXEL",
            AllocKind::Memory => "MEMORY",
        }
    }
}

/// One decoded 48-bit control-flow instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Cf {
    Nop,
    Exec(Exec),
    LoopStart {
        /// CF index to continue at when the loop runs no iteration.
        addr: u32,
        loop_id: u32,
        /// Keep the iteration count of the previous loop at this depth.
        repeat: bool,
        abs_addr: bool,
    },
    LoopEnd {
        /// CF index of the first instruction of the loop body.
        addr: u32,
        loop_id: u32,
        pred_break: bool,
        value: bool,
        abs_addr: bool,
    },
    CondCall {
        addr: u32,
        branch: Branch,
        abs_addr: bool,
    },
    Return {
        abs_addr: bool,
    },
    CondJmp {
        addr: u32,
        branch: Branch,
        direction: bool,
        abs_addr: bool,
    },
    Alloc {
        kind: AllocKind,
        size: u32,
        no_serial: bool,
        /// Bit 43, Mesa's `alloc_mode` (meaning unknown).
        alloc_mode: bool,
    },
    MarkVsFetchDone,
}

impl Cf {
    pub fn op(&self) -> CfOp {
        match self {
            Cf::Nop => CfOp::Nop,
            Cf::Exec(e) => e.op,
            Cf::LoopStart { .. } => CfOp::LoopStart,
            Cf::LoopEnd { .. } => CfOp::LoopEnd,
            Cf::CondCall { .. } => CfOp::CondCall,
            Cf::Return { .. } => CfOp::Return,
            Cf::CondJmp { .. } => CfOp::CondJmp,
            Cf::Alloc { .. } => CfOp::Alloc,
            Cf::MarkVsFetchDone => CfOp::MarkVsFetchDone,
        }
    }
}

/// Vector ALU opcodes (dword 2 bits 24..29). Values 30 and 31 are undefined
/// on Xenos.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum VectorOp {
    Add,
    Mul,
    Max,
    Min,
    Seq,
    Sgt,
    Sge,
    Sne,
    Frc,
    Trunc,
    Floor,
    Mad,
    CndEq,
    CndGe,
    CndGt,
    Dp4,
    Dp3,
    Dp2Add,
    Cube,
    Max4,
    SetpEqPush,
    SetpNePush,
    SetpGtPush,
    SetpGePush,
    KillEq,
    KillGt,
    KillGe,
    KillNe,
    Dst,
    MaxA,
}

impl VectorOp {
    /// Every vector opcode, in encoding order.
    pub const ALL: [VectorOp; 30] = [
        VectorOp::Add,
        VectorOp::Mul,
        VectorOp::Max,
        VectorOp::Min,
        VectorOp::Seq,
        VectorOp::Sgt,
        VectorOp::Sge,
        VectorOp::Sne,
        VectorOp::Frc,
        VectorOp::Trunc,
        VectorOp::Floor,
        VectorOp::Mad,
        VectorOp::CndEq,
        VectorOp::CndGe,
        VectorOp::CndGt,
        VectorOp::Dp4,
        VectorOp::Dp3,
        VectorOp::Dp2Add,
        VectorOp::Cube,
        VectorOp::Max4,
        VectorOp::SetpEqPush,
        VectorOp::SetpNePush,
        VectorOp::SetpGtPush,
        VectorOp::SetpGePush,
        VectorOp::KillEq,
        VectorOp::KillGt,
        VectorOp::KillGe,
        VectorOp::KillNe,
        VectorOp::Dst,
        VectorOp::MaxA,
    ];

    pub fn from_bits(v: u32) -> Option<VectorOp> {
        VectorOp::ALL.get(v as usize).copied()
    }

    pub fn bits(self) -> u32 {
        self as u32
    }

    /// The a2xx name, with Xenos's `MAXAv` for opcode 29 (a2xx `MOVAv`).
    pub fn name(self) -> &'static str {
        match self {
            VectorOp::Add => "ADDv",
            VectorOp::Mul => "MULv",
            VectorOp::Max => "MAXv",
            VectorOp::Min => "MINv",
            VectorOp::Seq => "SETEv",
            VectorOp::Sgt => "SETGTv",
            VectorOp::Sge => "SETGTEv",
            VectorOp::Sne => "SETNEv",
            VectorOp::Frc => "FRACv",
            VectorOp::Trunc => "TRUNCv",
            VectorOp::Floor => "FLOORv",
            VectorOp::Mad => "MULADDv",
            VectorOp::CndEq => "CNDEv",
            VectorOp::CndGe => "CNDGTEv",
            VectorOp::CndGt => "CNDGTv",
            VectorOp::Dp4 => "DOT4v",
            VectorOp::Dp3 => "DOT3v",
            VectorOp::Dp2Add => "DOT2ADDv",
            VectorOp::Cube => "CUBEv",
            VectorOp::Max4 => "MAX4v",
            VectorOp::SetpEqPush => "PRED_SETE_PUSHv",
            VectorOp::SetpNePush => "PRED_SETNE_PUSHv",
            VectorOp::SetpGtPush => "PRED_SETGT_PUSHv",
            VectorOp::SetpGePush => "PRED_SETGTE_PUSHv",
            VectorOp::KillEq => "KILLEv",
            VectorOp::KillGt => "KILLGTv",
            VectorOp::KillGe => "KILLGTEv",
            VectorOp::KillNe => "KILLNEv",
            VectorOp::Dst => "DSTv",
            VectorOp::MaxA => "MAXAv",
        }
    }

    /// How many of the three ALU sources the vector operation reads
    /// (`src1`, then `src2`, then `src3`).
    pub fn sources(self) -> usize {
        match self {
            VectorOp::Frc | VectorOp::Trunc | VectorOp::Floor | VectorOp::Max4 => 1,
            VectorOp::Mad
            | VectorOp::CndEq
            | VectorOp::CndGe
            | VectorOp::CndGt
            | VectorOp::Dp2Add => 3,
            _ => 2,
        }
    }
}

/// Scalar ALU opcodes (dword 0 bits 26..32). Values 41 and 51..63 are
/// undefined on Xenos.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum ScalarOp {
    Adds,
    AddsPrev,
    Muls,
    MulsPrev,
    MulsPrev2,
    Maxs,
    Mins,
    Seqs,
    Sgts,
    Sges,
    Snes,
    Frcs,
    Truncs,
    Floors,
    Exp,
    Logc,
    Log,
    Rcpc,
    Rcpf,
    Rcp,
    Rsqc,
    Rsqf,
    Rsq,
    MaxAs,
    MaxAsf,
    Subs,
    SubsPrev,
    SetpEq,
    SetpNe,
    SetpGt,
    SetpGe,
    SetpInv,
    SetpPop,
    SetpClr,
    SetpRstr,
    KillsEq,
    KillsGt,
    KillsGe,
    KillsNe,
    KillsOne,
    Sqrt,
    Mulsc0,
    Mulsc1,
    Addsc0,
    Addsc1,
    Subsc0,
    Subsc1,
    Sin,
    Cos,
    RetainPrev,
}

/// How a scalar operation takes its operands.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum ScalarArgs {
    /// No operand.
    None,
    /// `a` only: component W of the swizzled `src3`.
    A,
    /// `a` and `b`: components W and X of the swizzled `src3`.
    AB,
    /// `MUL/ADD/SUB_CONST`: constant `src3` (component `a`) and a temporary
    /// register (component `b`) whose index is packed in the opcode's low
    /// bit, `src3_sel` and `src3_swizzle` bits 2..6.
    ConstTemp,
}

impl ScalarOp {
    /// Every scalar opcode with its encoding.
    pub const ALL: [(ScalarOp, u32); 50] = [
        (ScalarOp::Adds, 0),
        (ScalarOp::AddsPrev, 1),
        (ScalarOp::Muls, 2),
        (ScalarOp::MulsPrev, 3),
        (ScalarOp::MulsPrev2, 4),
        (ScalarOp::Maxs, 5),
        (ScalarOp::Mins, 6),
        (ScalarOp::Seqs, 7),
        (ScalarOp::Sgts, 8),
        (ScalarOp::Sges, 9),
        (ScalarOp::Snes, 10),
        (ScalarOp::Frcs, 11),
        (ScalarOp::Truncs, 12),
        (ScalarOp::Floors, 13),
        (ScalarOp::Exp, 14),
        (ScalarOp::Logc, 15),
        (ScalarOp::Log, 16),
        (ScalarOp::Rcpc, 17),
        (ScalarOp::Rcpf, 18),
        (ScalarOp::Rcp, 19),
        (ScalarOp::Rsqc, 20),
        (ScalarOp::Rsqf, 21),
        (ScalarOp::Rsq, 22),
        (ScalarOp::MaxAs, 23),
        (ScalarOp::MaxAsf, 24),
        (ScalarOp::Subs, 25),
        (ScalarOp::SubsPrev, 26),
        (ScalarOp::SetpEq, 27),
        (ScalarOp::SetpNe, 28),
        (ScalarOp::SetpGt, 29),
        (ScalarOp::SetpGe, 30),
        (ScalarOp::SetpInv, 31),
        (ScalarOp::SetpPop, 32),
        (ScalarOp::SetpClr, 33),
        (ScalarOp::SetpRstr, 34),
        (ScalarOp::KillsEq, 35),
        (ScalarOp::KillsGt, 36),
        (ScalarOp::KillsGe, 37),
        (ScalarOp::KillsNe, 38),
        (ScalarOp::KillsOne, 39),
        (ScalarOp::Sqrt, 40),
        (ScalarOp::Mulsc0, 42),
        (ScalarOp::Mulsc1, 43),
        (ScalarOp::Addsc0, 44),
        (ScalarOp::Addsc1, 45),
        (ScalarOp::Subsc0, 46),
        (ScalarOp::Subsc1, 47),
        (ScalarOp::Sin, 48),
        (ScalarOp::Cos, 49),
        (ScalarOp::RetainPrev, 50),
    ];

    pub fn from_bits(v: u32) -> Option<ScalarOp> {
        ScalarOp::ALL.iter().find(|e| e.1 == v).map(|e| e.0)
    }

    pub fn bits(self) -> u32 {
        ScalarOp::ALL
            .iter()
            .find(|e| e.0 == self)
            .map_or(0, |e| e.1)
    }

    /// The a2xx name (Mesa's `instr_scalar_opc_t`), with Xenos's `MAXAs` and
    /// `MAXASFs` for opcodes 23 and 24 (a2xx `MOVAs`, `MOVA_FLOORs`).
    pub fn name(self) -> &'static str {
        match self {
            ScalarOp::Adds => "ADDs",
            ScalarOp::AddsPrev => "ADD_PREVs",
            ScalarOp::Muls => "MULs",
            ScalarOp::MulsPrev => "MUL_PREVs",
            ScalarOp::MulsPrev2 => "MUL_PREV2s",
            ScalarOp::Maxs => "MAXs",
            ScalarOp::Mins => "MINs",
            ScalarOp::Seqs => "SETEs",
            ScalarOp::Sgts => "SETGTs",
            ScalarOp::Sges => "SETGTEs",
            ScalarOp::Snes => "SETNEs",
            ScalarOp::Frcs => "FRACs",
            ScalarOp::Truncs => "TRUNCs",
            ScalarOp::Floors => "FLOORs",
            ScalarOp::Exp => "EXP_IEEE",
            ScalarOp::Logc => "LOG_CLAMP",
            ScalarOp::Log => "LOG_IEEE",
            ScalarOp::Rcpc => "RECIP_CLAMP",
            ScalarOp::Rcpf => "RECIP_FF",
            ScalarOp::Rcp => "RECIP_IEEE",
            ScalarOp::Rsqc => "RECIPSQ_CLAMP",
            ScalarOp::Rsqf => "RECIPSQ_FF",
            ScalarOp::Rsq => "RECIPSQ_IEEE",
            ScalarOp::MaxAs => "MAXAs",
            ScalarOp::MaxAsf => "MAXASFs",
            ScalarOp::Subs => "SUBs",
            ScalarOp::SubsPrev => "SUB_PREVs",
            ScalarOp::SetpEq => "PRED_SETEs",
            ScalarOp::SetpNe => "PRED_SETNEs",
            ScalarOp::SetpGt => "PRED_SETGTs",
            ScalarOp::SetpGe => "PRED_SETGTEs",
            ScalarOp::SetpInv => "PRED_SET_INVs",
            ScalarOp::SetpPop => "PRED_SET_POPs",
            ScalarOp::SetpClr => "PRED_SET_CLRs",
            ScalarOp::SetpRstr => "PRED_SET_RESTOREs",
            ScalarOp::KillsEq => "KILLEs",
            ScalarOp::KillsGt => "KILLGTs",
            ScalarOp::KillsGe => "KILLGTEs",
            ScalarOp::KillsNe => "KILLNEs",
            ScalarOp::KillsOne => "KILLONEs",
            ScalarOp::Sqrt => "SQRT_IEEE",
            ScalarOp::Mulsc0 => "MUL_CONST_0",
            ScalarOp::Mulsc1 => "MUL_CONST_1",
            ScalarOp::Addsc0 => "ADD_CONST_0",
            ScalarOp::Addsc1 => "ADD_CONST_1",
            ScalarOp::Subsc0 => "SUB_CONST_0",
            ScalarOp::Subsc1 => "SUB_CONST_1",
            ScalarOp::Sin => "SIN",
            ScalarOp::Cos => "COS",
            ScalarOp::RetainPrev => "RETAIN_PREV",
        }
    }

    pub fn args(self) -> ScalarArgs {
        match self {
            ScalarOp::Adds
            | ScalarOp::Muls
            | ScalarOp::MulsPrev2
            | ScalarOp::Maxs
            | ScalarOp::Mins
            | ScalarOp::MaxAs
            | ScalarOp::MaxAsf
            | ScalarOp::Subs => ScalarArgs::AB,
            ScalarOp::SetpClr | ScalarOp::RetainPrev => ScalarArgs::None,
            ScalarOp::Mulsc0
            | ScalarOp::Mulsc1
            | ScalarOp::Addsc0
            | ScalarOp::Addsc1
            | ScalarOp::Subsc0
            | ScalarOp::Subsc1 => ScalarArgs::ConstTemp,
            _ => ScalarArgs::A,
        }
    }
}

/// One ALU source operand as encoded.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Src {
    /// `srcN_sel`: a temporary register (true) or a float constant.
    pub temp: bool,
    /// The 8-bit register byte: a constant index, or for a temporary register
    /// bits 0..6 index, bit 6 aL-relative, bit 7 absolute value.
    pub reg: u32,
    /// The component-relative swizzle: component `i` reads
    /// `((swizzle >> 2i) + i) & 3`.
    pub swizzle: u32,
    pub negate: bool,
}

impl Src {
    pub fn temp_index(&self) -> u32 {
        self.reg & 0x3f
    }

    pub fn temp_relative(&self) -> bool {
        self.reg & 0x40 != 0
    }

    pub fn temp_abs(&self) -> bool {
        self.reg & 0x80 != 0
    }

    /// The absolute component that result component `i` reads.
    pub fn component(&self, i: u32) -> u32 {
        swizzle_component(self.swizzle, i)
    }
}

/// The absolute component read by component `i` of a relative ALU swizzle.
pub fn swizzle_component(swizzle: u32, i: u32) -> u32 {
    ((swizzle >> (2 * i)) + i) & 3
}

/// One decoded ALU instruction: a vector operation co-issued with a scalar
/// operation.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Alu {
    pub vector_op: VectorOp,
    pub scalar_op: ScalarOp,
    pub vector_dest: u32,
    pub vector_dest_rel: bool,
    pub vector_mask: u32,
    pub vector_clamp: bool,
    pub scalar_dest: u32,
    /// For a non-export, the scalar destination is aL-relative; for an
    /// export, the components neither operation writes are written with 0.
    pub scalar_dest_rel: bool,
    pub scalar_mask: u32,
    pub scalar_clamp: bool,
    /// Both operations write the export register `vector_dest`.
    pub export: bool,
    /// Xenos: take the absolute value of every constant operand (a2xx calls
    /// this bit `low_precision_16b_fp`).
    pub abs_constants: bool,
    /// `src1`, `src2`, `src3`.
    pub src: [Src; 3],
    pub predicated: bool,
    pub pred_value: bool,
    /// Relative constants add `a0` (true) or `aL` (false).
    pub const_a0: bool,
    pub const0_rel: bool,
    pub const1_rel: bool,
}

impl Alu {
    /// Whether constant operand `i` (0-based, `src1`..`src3`) is relative:
    /// the first constant of the instruction uses `const0_rel`, every later
    /// one `const1_rel` (Xenia `src_const_is_addressed`).
    pub fn const_relative(&self, i: usize) -> bool {
        let earlier = self.src[..i].iter().filter(|s| !s.temp).count();
        if earlier == 0 {
            self.const0_rel
        } else {
            self.const1_rel
        }
    }

    /// The temporary register of a `MUL/ADD/SUB_CONST` scalar operation.
    pub fn scalar_const_temp(&self) -> u32 {
        (self.scalar_op.bits() & 1)
            | (u32::from(self.src[2].temp) << 1)
            | (self.src[2].swizzle & 0x3c)
    }

    /// Components written from the vector result.
    pub fn vector_write(&self) -> u32 {
        if self.export {
            self.vector_mask & !self.scalar_mask
        } else {
            self.vector_mask
        }
    }

    /// Components written from the scalar result.
    pub fn scalar_write(&self) -> u32 {
        if self.export {
            self.scalar_mask & !self.vector_mask
        } else {
            self.scalar_mask
        }
    }

    /// Export components written with the constant 1.
    pub fn export_one(&self) -> u32 {
        if self.export {
            self.vector_mask & self.scalar_mask
        } else {
            0
        }
    }

    /// Export components written with the constant 0.
    pub fn export_zero(&self) -> u32 {
        if self.export && self.scalar_dest_rel {
            0xf & !(self.vector_mask | self.scalar_mask)
        } else {
            0
        }
    }
}

/// An export register, by stage.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Export {
    /// Vertex shader interpolator 0..15.
    Interp(u32),
    /// Vertex shader position (62).
    Position,
    /// Vertex shader point size, edge flag and kill flag (63).
    PointSize,
    /// Pixel shader color 0..3.
    Color(u32),
    /// Pixel shader depth (61), in X.
    Depth,
    /// Memory export address `eA` (32).
    MemAddr,
    /// Memory export data `eM0..eM4` (33..37).
    MemData(u32),
}

impl Export {
    pub fn from_reg(stage: Stage, reg: u32) -> Option<Export> {
        match (stage, reg) {
            (_, 32) => Some(Export::MemAddr),
            (_, 33..=37) => Some(Export::MemData(reg - 33)),
            (Stage::Vertex, 0..=15) => Some(Export::Interp(reg)),
            (Stage::Vertex, 62) => Some(Export::Position),
            (Stage::Vertex, 63) => Some(Export::PointSize),
            (Stage::Pixel, 0..=3) => Some(Export::Color(reg)),
            (Stage::Pixel, 61) => Some(Export::Depth),
            _ => None,
        }
    }

    pub fn name(self) -> String {
        match self {
            Export::Interp(i) => format!("o{i}"),
            Export::Position => "oPos".into(),
            Export::PointSize => "oPts".into(),
            Export::Color(i) => format!("oC{i}"),
            Export::Depth => "oDepth".into(),
            Export::MemAddr => "eA".into(),
            Export::MemData(i) => format!("eM{i}"),
        }
    }
}

/// Fetch opcodes (dword 0 bits 0..5).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum FetchOp {
    Vertex,
    Texture,
    GetBorderColorFrac,
    GetCompTexLod,
    GetGradients,
    GetWeights,
    SetTexLod,
    SetGradientsH,
    SetGradientsV,
}

impl FetchOp {
    pub const ALL: [(FetchOp, u32); 9] = [
        (FetchOp::Vertex, 0),
        (FetchOp::Texture, 1),
        (FetchOp::GetBorderColorFrac, 16),
        (FetchOp::GetCompTexLod, 17),
        (FetchOp::GetGradients, 18),
        (FetchOp::GetWeights, 19),
        (FetchOp::SetTexLod, 24),
        (FetchOp::SetGradientsH, 25),
        (FetchOp::SetGradientsV, 26),
    ];

    pub fn from_bits(v: u32) -> Option<FetchOp> {
        FetchOp::ALL.iter().find(|e| e.1 == v).map(|e| e.0)
    }

    pub fn bits(self) -> u32 {
        FetchOp::ALL.iter().find(|e| e.0 == self).map_or(0, |e| e.1)
    }

    pub fn name(self) -> &'static str {
        match self {
            FetchOp::Vertex => "VFETCH",
            FetchOp::Texture => "TFETCH",
            FetchOp::GetBorderColorFrac => "GET_BORDER_COLOR_FRAC",
            FetchOp::GetCompTexLod => "GET_COMP_TEX_LOD",
            FetchOp::GetGradients => "GET_GRADIENTS",
            FetchOp::GetWeights => "GET_WEIGHTS",
            FetchOp::SetTexLod => "SET_TEX_LOD",
            FetchOp::SetGradientsH => "SET_GRADIENTS_H",
            FetchOp::SetGradientsV => "SET_GRADIENTS_V",
        }
    }
}

/// Vertex data formats a vertex fetch accepts (the a2xx surface format
/// numbers; the subset Xenia's `VertexFormat` lists).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum VertexFormat {
    F8_8_8_8,
    F2_10_10_10,
    F10_11_11,
    F11_11_10,
    F16_16,
    F16_16_16_16,
    F16_16Float,
    F16_16_16_16Float,
    F32,
    F32_32,
    F32_32_32_32,
    F32Float,
    F32_32Float,
    F32_32_32_32Float,
    F32_32_32Float,
}

impl VertexFormat {
    pub const ALL: [(VertexFormat, u32); 15] = [
        (VertexFormat::F8_8_8_8, 6),
        (VertexFormat::F2_10_10_10, 7),
        (VertexFormat::F10_11_11, 16),
        (VertexFormat::F11_11_10, 17),
        (VertexFormat::F16_16, 25),
        (VertexFormat::F16_16_16_16, 26),
        (VertexFormat::F16_16Float, 31),
        (VertexFormat::F16_16_16_16Float, 32),
        (VertexFormat::F32, 33),
        (VertexFormat::F32_32, 34),
        (VertexFormat::F32_32_32_32, 35),
        (VertexFormat::F32Float, 36),
        (VertexFormat::F32_32Float, 37),
        (VertexFormat::F32_32_32_32Float, 38),
        (VertexFormat::F32_32_32Float, 57),
    ];

    pub fn from_bits(v: u32) -> Option<VertexFormat> {
        VertexFormat::ALL.iter().find(|e| e.1 == v).map(|e| e.0)
    }

    pub fn bits(self) -> u32 {
        VertexFormat::ALL
            .iter()
            .find(|e| e.0 == self)
            .map_or(0, |e| e.1)
    }

    pub fn name(self) -> &'static str {
        match self {
            VertexFormat::F8_8_8_8 => "FMT_8_8_8_8",
            VertexFormat::F2_10_10_10 => "FMT_2_10_10_10",
            VertexFormat::F10_11_11 => "FMT_10_11_11",
            VertexFormat::F11_11_10 => "FMT_11_11_10",
            VertexFormat::F16_16 => "FMT_16_16",
            VertexFormat::F16_16_16_16 => "FMT_16_16_16_16",
            VertexFormat::F16_16Float => "FMT_16_16_FLOAT",
            VertexFormat::F16_16_16_16Float => "FMT_16_16_16_16_FLOAT",
            VertexFormat::F32 => "FMT_32",
            VertexFormat::F32_32 => "FMT_32_32",
            VertexFormat::F32_32_32_32 => "FMT_32_32_32_32",
            VertexFormat::F32Float => "FMT_32_FLOAT",
            VertexFormat::F32_32Float => "FMT_32_32_FLOAT",
            VertexFormat::F32_32_32_32Float => "FMT_32_32_32_32_FLOAT",
            VertexFormat::F32_32_32Float => "FMT_32_32_32_FLOAT",
        }
    }

    /// Components the format holds.
    pub fn components(self) -> u32 {
        match self {
            VertexFormat::F32 | VertexFormat::F32Float => 1,
            VertexFormat::F16_16
            | VertexFormat::F16_16Float
            | VertexFormat::F32_32
            | VertexFormat::F32_32Float => 2,
            VertexFormat::F10_11_11 | VertexFormat::F11_11_10 | VertexFormat::F32_32_32Float => 3,
            _ => 4,
        }
    }
}

/// A fetch destination component select (3 bits each, absolute).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum DstSel {
    X,
    Y,
    Z,
    W,
    Zero,
    One,
    Keep,
}

impl DstSel {
    pub fn from_bits(v: u32) -> Option<DstSel> {
        match v {
            0 => Some(DstSel::X),
            1 => Some(DstSel::Y),
            2 => Some(DstSel::Z),
            3 => Some(DstSel::W),
            4 => Some(DstSel::Zero),
            5 => Some(DstSel::One),
            7 => Some(DstSel::Keep),
            _ => None,
        }
    }

    pub fn letter(self) -> char {
        match self {
            DstSel::X => 'x',
            DstSel::Y => 'y',
            DstSel::Z => 'z',
            DstSel::W => 'w',
            DstSel::Zero => '0',
            DstSel::One => '1',
            DstSel::Keep => '_',
        }
    }
}

/// A vertex fetch (`vfetch_full` or `vfetch_mini`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct VertexFetch {
    pub src: u32,
    pub src_rel: bool,
    /// The one source component that holds the vertex index (absolute).
    pub src_comp: u32,
    pub dst: u32,
    pub dst_rel: bool,
    pub dst_sel: [DstSel; 4],
    /// Fetch constant `const_index * 3 + const_sel` (0..95).
    pub constant: u32,
    /// Xenos: prefetch count minus one (a2xx reserved).
    pub prefetch: u32,
    pub signed: bool,
    /// `num_format_all`: 1 for integer values, 0 normalized.
    pub unnormalized: bool,
    /// `signed_rf_mode_all`: 0 clamps -1, 1 has no zero.
    pub signed_rf_no_zero: bool,
    /// Xenos: round the index to nearest (else floor); a2xx reserved.
    pub index_rounded: bool,
    pub format: VertexFormat,
    /// Xenos: signed power-of-two scale of the result (a2xx unsigned).
    pub exp_adjust: i32,
    /// Xenos: reuse the address of the previous full fetch (a2xx reserved).
    pub mini: bool,
    /// Dword stride.
    pub stride: u32,
    /// Signed dword offset (Xenos 23 bits; a2xx 22 unsigned).
    pub offset: i32,
    pub predicated: bool,
    pub pred_value: bool,
}

/// Texture filter overrides; `FromConst` keeps the fetch constant's.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Filter {
    Point,
    Linear,
    BaseMap,
    FromConst,
}

impl Filter {
    pub fn from_bits(v: u32) -> Filter {
        match v & 3 {
            0 => Filter::Point,
            1 => Filter::Linear,
            2 => Filter::BaseMap,
            _ => Filter::FromConst,
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Filter::Point => "POINT",
            Filter::Linear => "LINEAR",
            Filter::BaseMap => "BASEMAP",
            Filter::FromConst => "KEEP",
        }
    }
}

/// Texture dimension of a texture fetch (not the order of the fetch
/// constant's dimension field).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Dim {
    D1,
    D2,
    D3,
    Cube,
}

impl Dim {
    pub fn from_bits(v: u32) -> Dim {
        match v & 3 {
            0 => Dim::D1,
            1 => Dim::D2,
            2 => Dim::D3,
            _ => Dim::Cube,
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Dim::D1 => "1D",
            Dim::D2 => "2D",
            Dim::D3 => "3D",
            Dim::Cube => "Cube",
        }
    }
}

/// A texture fetch or one of the texture-unit operations sharing its layout.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct TextureFetch {
    pub op: FetchOp,
    pub src: u32,
    pub src_rel: bool,
    /// Three absolute source components (2 bits each).
    pub src_comp: [u32; 3],
    pub dst: u32,
    pub dst_rel: bool,
    pub dst_sel: [DstSel; 4],
    /// Texture fetch constant 0..31.
    pub constant: u32,
    pub fetch_valid_only: bool,
    pub unnormalized: bool,
    pub mag: Filter,
    pub min: Filter,
    pub mip: Filter,
    /// 0 disabled, 1..5 max 1:1 .. 16:1, 7 from the fetch constant.
    pub aniso: u32,
    /// 0..5 2x4 sym .. 4x4 asym, 7 from the fetch constant.
    pub arbitrary: u32,
    pub vol_mag: Filter,
    pub vol_min: Filter,
    pub use_comp_lod: bool,
    pub use_reg_lod: bool,
    pub use_reg_gradients: bool,
    /// Sample at the pixel center (true) or centroid.
    pub center: bool,
    /// LOD bias in 1/16 (signed 7 bits).
    pub lod_bias: i32,
    pub dim: Dim,
    /// Texel offsets in 1/2 (signed 5 bits).
    pub offset: [i32; 3],
    pub predicated: bool,
    pub pred_value: bool,
}

/// One decoded fetch instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Fetch {
    Vertex(VertexFetch),
    Texture(TextureFetch),
}

impl Fetch {
    pub fn op(&self) -> FetchOp {
        match self {
            Fetch::Vertex(_) => FetchOp::Vertex,
            Fetch::Texture(t) => t.op,
        }
    }
}
