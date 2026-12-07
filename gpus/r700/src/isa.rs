//! Opcode tables of the R700 family, from AMD's "R700-Family Instruction Set
//! Architecture" (March 2009, <https://www.x.org/docs/AMD/old/R700-Family_Instruction_Set_Architecture.pdf>).
//! Section numbers below are that document's.

/// Which ALU unit may run an instruction (§4.8, Tables 4.4 to 4.6).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Unit {
    /// ALU.[X,Y,Z,W] or ALU.Trans (Table 4.4).
    Any,
    /// ALU.[X,Y,Z,W] only, not a reduction (Table 4.5, "Non-Reduction").
    Vector,
    /// ALU.[X,Y,Z,W] only, all four slots of one vector compute one value
    /// (Table 4.5, "Reduction Operations"; §4.8.2.1).
    Reduction,
    /// ALU.Trans only (Table 4.6).
    Trans,
}

/// One CF_INST of the CF_WORD[0,1] and CF_ALLOC_EXPORT_WORD[0,1] formats
/// (§10.1, CF_WORD1 bits [29:23] and CF_ALLOC_EXPORT_WORD1 bits [29:23]).
/// `None` for reserved values.
pub const CF_INST: [Option<&str>; 128] = {
    let mut t: [Option<&str>; 128] = [None; 128];
    t[0] = Some("NOP");
    t[1] = Some("TEX");
    t[2] = Some("VTX");
    t[3] = Some("VTX_TC");
    t[4] = Some("LOOP_START");
    t[5] = Some("LOOP_END");
    t[6] = Some("LOOP_START_DX10");
    t[7] = Some("LOOP_START_NO_AL");
    t[8] = Some("LOOP_CONTINUE");
    t[9] = Some("LOOP_BREAK");
    t[10] = Some("JUMP");
    t[11] = Some("PUSH");
    t[12] = Some("PUSH_ELSE");
    t[13] = Some("ELSE");
    t[14] = Some("POP");
    t[15] = Some("POP_JUMP");
    t[16] = Some("POP_PUSH");
    t[17] = Some("POP_PUSH_ELSE");
    t[18] = Some("CALL");
    t[19] = Some("CALL_FS");
    t[20] = Some("RETURN");
    t[21] = Some("EMIT_VERTEX");
    t[22] = Some("EMIT_CUT_VERTEX");
    t[23] = Some("CUT_VERTEX");
    t[24] = Some("KILL");
    t[26] = Some("WAIT_ACK");
    t[32] = Some("MEM_STREAM0");
    t[33] = Some("MEM_STREAM1");
    t[34] = Some("MEM_STREAM2");
    t[35] = Some("MEM_STREAM3");
    t[36] = Some("MEM_SCRATCH");
    t[37] = Some("MEM_REDUCTION");
    t[38] = Some("MEM_RING");
    t[39] = Some("EXP");
    t[40] = Some("EXP_DONE");
    t[58] = Some("MEM_EXPORT");
    t
};

/// CF_INST of CF_ALU_WORD1 bits [29:26] (§10.1). The value 12 is reserved.
pub const CF_ALU_INST: [Option<&str>; 16] = [
    None,
    None,
    None,
    None,
    None,
    None,
    None,
    None,
    Some("ALU"),
    Some("ALU_PUSH_BEFORE"),
    Some("ALU_POP_AFTER"),
    Some("ALU_POP2_AFTER"),
    None,
    Some("ALU_CONTINUE"),
    Some("ALU_BREAK"),
    Some("ALU_ELSE_AFTER"),
];

/// An ALU instruction's name, unit, and number of sources.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct AluOp {
    pub name: &'static str,
    pub unit: Unit,
    pub srcs: u8,
}

const fn op(name: &'static str, unit: Unit, srcs: u8) -> Option<AluOp> {
    Some(AluOp { name, unit, srcs })
}

use Unit::{Any, Reduction, Trans, Vector};

/// ALU_WORD1_OP2 ALU_INST, bits [17:7] (§10.2; units from Tables 4.4-4.6,
/// sources from each instruction's page in §9.2). Indices 127 and up are
/// reserved.
pub const OP2: [Option<AluOp>; 128] = {
    let mut t: [Option<AluOp>; 128] = [None; 128];
    t[0] = op("ADD", Any, 2);
    t[1] = op("MUL", Any, 2);
    t[2] = op("MUL_IEEE", Any, 2);
    t[3] = op("MAX", Any, 2);
    t[4] = op("MIN", Any, 2);
    t[5] = op("MAX_DX10", Any, 2);
    t[6] = op("MIN_DX10", Any, 2);
    t[7] = op("FREXP_64", Reduction, 2);
    t[8] = op("SETE", Any, 2);
    t[9] = op("SETGT", Any, 2);
    t[10] = op("SETGE", Any, 2);
    t[11] = op("SETNE", Any, 2);
    t[12] = op("SETE_DX10", Any, 2);
    t[13] = op("SETGT_DX10", Any, 2);
    t[14] = op("SETGE_DX10", Any, 2);
    t[15] = op("SETNE_DX10", Any, 2);
    t[16] = op("FRACT", Any, 1);
    t[17] = op("TRUNC", Any, 1);
    t[18] = op("CEIL", Any, 1);
    t[19] = op("RNDNE", Any, 1);
    t[20] = op("FLOOR", Any, 1);
    t[21] = op("MOVA", Vector, 1);
    t[22] = op("MOVA_FLOOR", Vector, 1);
    t[23] = op("ADD_64", Reduction, 2);
    t[24] = op("MOVA_INT", Vector, 1);
    t[25] = op("MOV", Any, 1);
    t[26] = op("NOP", Any, 0);
    t[27] = op("MUL_64", Reduction, 2);
    t[28] = op("FLT64_TO_FLT32", Reduction, 1);
    t[29] = op("FLT32_TO_FLT64", Reduction, 1);
    t[30] = op("PRED_SETGT_UINT", Any, 2);
    t[31] = op("PRED_SETGE_UINT", Any, 2);
    t[32] = op("PRED_SETE", Any, 2);
    t[33] = op("PRED_SETGT", Any, 2);
    t[34] = op("PRED_SETGE", Any, 2);
    t[35] = op("PRED_SETNE", Any, 2);
    t[36] = op("PRED_SET_INV", Any, 1);
    t[37] = op("PRED_SET_POP", Any, 2);
    t[38] = op("PRED_SET_CLR", Any, 0);
    t[39] = op("PRED_SET_RESTORE", Any, 1);
    t[40] = op("PRED_SETE_PUSH", Any, 2);
    t[41] = op("PRED_SETGT_PUSH", Any, 2);
    t[42] = op("PRED_SETGE_PUSH", Any, 2);
    t[43] = op("PRED_SETNE_PUSH", Any, 2);
    t[44] = op("KILLE", Any, 2);
    t[45] = op("KILLGT", Any, 2);
    t[46] = op("KILLGE", Any, 2);
    t[47] = op("KILLNE", Any, 2);
    t[48] = op("AND_INT", Any, 2);
    t[49] = op("OR_INT", Any, 2);
    t[50] = op("XOR_INT", Any, 2);
    t[51] = op("NOT_INT", Any, 1);
    t[52] = op("ADD_INT", Any, 2);
    t[53] = op("SUB_INT", Any, 2);
    t[54] = op("MAX_INT", Any, 2);
    t[55] = op("MIN_INT", Any, 2);
    t[56] = op("MAX_UINT", Any, 2);
    t[57] = op("MIN_UINT", Any, 2);
    t[58] = op("SETE_INT", Any, 2);
    t[59] = op("SETGT_INT", Any, 2);
    t[60] = op("SETGE_INT", Any, 2);
    t[61] = op("SETNE_INT", Any, 2);
    t[62] = op("SETGT_UINT", Any, 2);
    t[63] = op("SETGE_UINT", Any, 2);
    t[64] = op("KILLGT_UINT", Any, 2);
    t[65] = op("KILLGE_UINT", Any, 2);
    t[66] = op("PRED_SETE_INT", Any, 2);
    t[67] = op("PRED_SETGT_INT", Any, 2);
    t[68] = op("PRED_SETGE_INT", Any, 2);
    t[69] = op("PRED_SETNE_INT", Any, 2);
    t[70] = op("KILLE_INT", Any, 2);
    t[71] = op("KILLGT_INT", Any, 2);
    t[72] = op("KILLGE_INT", Any, 2);
    t[73] = op("KILLNE_INT", Any, 2);
    t[74] = op("PRED_SETE_PUSH_INT", Any, 2);
    t[75] = op("PRED_SETGT_PUSH_INT", Any, 2);
    t[76] = op("PRED_SETGE_PUSH_INT", Any, 2);
    t[77] = op("PRED_SETNE_PUSH_INT", Any, 2);
    t[78] = op("PRED_SETLT_PUSH_INT", Any, 2);
    t[79] = op("PRED_SETLE_PUSH_INT", Any, 2);
    t[80] = op("DOT4", Reduction, 2);
    t[81] = op("DOT4_IEEE", Reduction, 2);
    t[82] = op("CUBE", Reduction, 2);
    t[83] = op("MAX4", Reduction, 1);
    t[96] = op("MOVA_GPR_INT", Vector, 1);
    t[97] = op("EXP_IEEE", Trans, 1);
    t[98] = op("LOG_CLAMPED", Trans, 1);
    t[99] = op("LOG_IEEE", Trans, 1);
    t[100] = op("RECIP_CLAMPED", Trans, 1);
    t[101] = op("RECIP_FF", Trans, 1);
    t[102] = op("RECIP_IEEE", Trans, 1);
    t[103] = op("RECIPSQRT_CLAMPED", Trans, 1);
    t[104] = op("RECIPSQRT_FF", Trans, 1);
    t[105] = op("RECIPSQRT_IEEE", Trans, 1);
    t[106] = op("SQRT_IEEE", Trans, 1);
    t[107] = op("FLT_TO_INT", Trans, 1);
    t[108] = op("INT_TO_FLT", Trans, 1);
    t[109] = op("UINT_TO_FLT", Trans, 1);
    t[110] = op("SIN", Trans, 1);
    t[111] = op("COS", Trans, 1);
    t[112] = op("ASHR_INT", Any, 2);
    t[113] = op("LSHR_INT", Any, 2);
    t[114] = op("LSHL_INT", Any, 2);
    t[115] = op("MULLO_INT", Trans, 2);
    t[116] = op("MULHI_INT", Trans, 2);
    t[117] = op("MULLO_UINT", Trans, 2);
    t[118] = op("MULHI_UINT", Trans, 2);
    t[119] = op("RECIP_INT", Trans, 1);
    t[120] = op("RECIP_UINT", Trans, 1);
    t[121] = op("FLT_TO_UINT", Trans, 1);
    t[122] = op("LDEXP_64", Reduction, 2);
    t[123] = op("FRACT_64", Reduction, 1);
    t[124] = op("PRED_SETGT_64", Reduction, 2);
    t[125] = op("PRED_SETE_64", Reduction, 2);
    t[126] = op("PRED_SETGE_64", Reduction, 2);
    t
};

/// ALU_WORD1_OP3 ALU_INST, bits [17:13] (§10.2). Values below 8 are OP2
/// (§4.5: in OP3 at least one of the high three bits is set).
pub const OP3: [Option<AluOp>; 32] = {
    let mut t: [Option<AluOp>; 32] = [None; 32];
    t[8] = op("MULADD_64", Reduction, 3);
    t[9] = op("MULADD_64_M2", Reduction, 3);
    t[10] = op("MULADD_64_M4", Reduction, 3);
    t[11] = op("MULADD_64_D2", Reduction, 3);
    t[12] = op("MUL_LIT", Trans, 3);
    t[13] = op("MUL_LIT_M2", Trans, 3);
    t[14] = op("MUL_LIT_M4", Trans, 3);
    t[15] = op("MUL_LIT_D2", Trans, 3);
    t[16] = op("MULADD", Any, 3);
    t[17] = op("MULADD_M2", Any, 3);
    t[18] = op("MULADD_M4", Any, 3);
    t[19] = op("MULADD_D2", Any, 3);
    t[20] = op("MULADD_IEEE", Any, 3);
    t[21] = op("MULADD_IEEE_M2", Any, 3);
    t[22] = op("MULADD_IEEE_M4", Any, 3);
    t[23] = op("MULADD_IEEE_D2", Any, 3);
    t[24] = op("CNDE", Any, 3);
    t[25] = op("CNDGT", Any, 3);
    t[26] = op("CNDGE", Any, 3);
    t[28] = op("CNDE_INT", Any, 3);
    t[29] = op("CNDGT_INT", Any, 3);
    t[30] = op("CNDGE_INT", Any, 3);
    t
};

/// VTX_INST of VTX_WORD0 bits [4:0] (§10.3).
pub const VTX_INST: [Option<&str>; 32] = {
    let mut t: [Option<&str>; 32] = [None; 32];
    t[0] = Some("VFETCH");
    t[1] = Some("SEMANTIC");
    t[2] = Some("MEM");
    t
};

/// TEX_INST of TEX_WORD0 bits [4:0] (§10.4).
pub const TEX_INST: [Option<&str>; 32] = [
    Some("VTX_FETCH"),
    Some("VTX_SEMANTIC"),
    Some("MEM"),
    Some("LD"),
    Some("GET_TEXTURE_RESINFO"),
    Some("GET_NUMBER_OF_SAMPLES"),
    Some("GET_COMP_TEX_LOD"),
    Some("GET_GRADIENTS_H"),
    Some("GET_GRADIENTS_V"),
    Some("GET_LERP"),
    Some("KEEP_GRADIENTS"),
    Some("SET_GRADIENTS_H"),
    Some("SET_GRADIENTS_V"),
    None,
    Some("SET_CUBEMAP_INDEX"),
    Some("FETCH4"),
    Some("SAMPLE"),
    Some("SAMPLE_L"),
    Some("SAMPLE_LB"),
    Some("SAMPLE_LZ"),
    Some("SAMPLE_G"),
    Some("SAMPLE_G_L"),
    Some("SAMPLE_G_LB"),
    Some("SAMPLE_G_LZ"),
    Some("SAMPLE_C"),
    Some("SAMPLE_C_L"),
    Some("SAMPLE_C_LB"),
    Some("SAMPLE_C_LZ"),
    Some("SAMPLE_C_G"),
    Some("SAMPLE_C_G_L"),
    Some("SAMPLE_C_G_LB"),
    Some("SAMPLE_C_G_LZ"),
];

/// DATA_FORMAT of VTX_WORD1 bits [27:22] (§10.3).
pub const DATA_FORMAT: [&str; 64] = [
    "INVALID",
    "8",
    "4_4",
    "3_3_2",
    "RESERVED_4",
    "16",
    "16_FLOAT",
    "8_8",
    "5_6_5",
    "6_5_5",
    "1_5_5_5",
    "4_4_4_4",
    "5_5_5_1",
    "32",
    "32_FLOAT",
    "16_16",
    "16_16_FLOAT",
    "8_24",
    "8_24_FLOAT",
    "24_8",
    "24_8_FLOAT",
    "10_11_11",
    "10_11_11_FLOAT",
    "11_11_10",
    "11_11_10_FLOAT",
    "2_10_10_10",
    "8_8_8_8",
    "10_10_10_2",
    "X24_8_32_FLOAT",
    "32_32",
    "32_32_FLOAT",
    "16_16_16_16",
    "16_16_16_16_FLOAT",
    "RESERVED_33",
    "32_32_32_32",
    "32_32_32_32_FLOAT",
    "RESERVED_36",
    "1",
    "1_REVERSED",
    "GB_GR",
    "BG_RG",
    "32_AS_8",
    "32_AS_8_8",
    "5_9_9_9_SHAREDEXP",
    "8_8_8",
    "16_16_16",
    "16_16_16_FLOAT",
    "32_32_32",
    "32_32_32_FLOAT",
    "BC1",
    "BC2",
    "BC3",
    "BC4",
    "BC5",
    "APC0",
    "APC1",
    "APC2",
    "APC3",
    "APC4",
    "APC5",
    "APC6",
    "APC7",
    "CTX1",
    "RESERVED_63",
];

/// ALU source selects (§10.2 ALU_WORD0 SRC0_SEL; §4.7.1).
pub mod sel {
    /// GPR[0..127].
    pub const GPR_LAST: u32 = 127;
    /// kcache bank 0 constants 0..31 are 128..159 (§10.2).
    pub const KCACHE0: u32 = 128;
    /// kcache bank 1 constants 0..31 are 160..191 (§10.2; §4.7.1's
    /// ALU_SRC_KCACHE1_BASE = 144 contradicts the microcode table and the
    /// 32-constant windows of §4.6.4; the table is followed).
    pub const KCACHE1: u32 = 160;
    pub const ONE_DBL_L: u32 = 244;
    pub const ONE_DBL_M: u32 = 245;
    pub const HALF_DBL_L: u32 = 246;
    pub const HALF_DBL_M: u32 = 247;
    pub const ZERO: u32 = 248;
    pub const ONE: u32 = 249;
    pub const ONE_INT: u32 = 250;
    pub const M_ONE_INT: u32 = 251;
    pub const HALF: u32 = 252;
    pub const LITERAL: u32 = 253;
    pub const PV: u32 = 254;
    pub const PS: u32 = 255;
    /// Constant file c[0..255] is 256..511.
    pub const CFILE: u32 = 256;
}

/// The ARRAY_BASE of a position export: positions are 60..63 (§10.1
/// CF_ALLOC_EXPORT_WORD0).
pub const POS_BASE: u32 = 60;
/// The ARRAY_BASE of a computed Z pixel export (§10.1).
pub const PIX_Z: u32 = 61;
