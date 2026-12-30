use crate::Inst;

/// RDNA 2 §12.7: VOP2 3 ADD, 4 SUB, 5 SUBREV, 8 MUL, 15 MIN, 16 MAX.
/// §§6.2.1–2, 6.8 and 13.3: full DWORDs, no SEXT; ABS then NEG on
/// floating operands only. OMOD applies to the rounded result before CLAMP.
pub(in crate::lower) fn modified(i: &Inst) -> bool {
    let z = i.raw[1];
    i.isa == crate::Isa::Ps5
        && i.encoding().name == "VOP2_VOP_SDWA"
        && matches!(i.op().opcode, 3..=5 | 8 | 15 | 16)
        && z & 0x4f4f_1f00 == 0x0606_0600
        && z & 0xe000 != 0
        && i.op()
            .operands
            .iter()
            .all(|o| o.bits == 32 && o.format == "NUM_F32")
}
