use super::{Inst, raw::Reads};
use crate::table::Kind;

#[cfg(test)]
use super::Isa;

pub(super) fn arithmetic_destination(
    i: &Inst,
    reads: &Reads,
    defined: &[bool; 256],
    constant_words: u128,
) -> Option<usize> {
    let name = i.name();
    if !matches!(
        i.encoding().name,
        "ENC_VOP1"
            | "ENC_VOP2"
            | "ENC_VOP3"
            | "VOP1_INST_LITERAL"
            | "VOP2_INST_LITERAL"
            | "VOP3_INST_LITERAL"
    ) || [
        "LANE", "MOVREL", "MBCNT", "PERM", "WAVE", "DIV_", "SWAP", "_CO_", "CMP",
    ]
    .iter()
    .any(|part| name.contains(part))
        || name == "V_LSHLREV_B32"
    {
        return None;
    }

    let ready = |r: usize| defined[r] && !reads.vector_pending(r);
    let mut dst = None;
    for operand in i.op().operands {
        if operand.bits != 32 || operand.format.starts_with("NUM_PK") {
            return None;
        }
        let field = operand.field?;
        let value = i.field(field)? as usize;
        if operand.output {
            if (field, operand.kind) != ("VDST", Kind::Vgpr)
                || operand.input
                || value >= 256
                || dst.replace(value).is_some()
            {
                return None;
            }
        } else if !operand.input
            || !match field {
                "SRC0" | "SRC1" | "SRC2" => match value {
                    0..=103 => constant_words & (1 << value) != 0,
                    128..=208 | 240..=248 => true,
                    255 => i.field("LITERAL").is_some(),
                    256..=511 => ready(value - 256),
                    _ => false,
                },
                "VSRC1" => value < 256 && ready(value),
                "LITERAL" => true,
                _ => false,
            }
        {
            return None;
        }
    }
    let dst = dst?;
    let accumulator = name.starts_with("V_MAC_") || name.starts_with("V_FMAC_");
    (!reads.vector_pending(dst) && (!accumulator || ready(dst))).then_some(dst)
}

#[test]
fn arithmetic_isa_rows_respect_destination_inputs() {
    let isa = Isa::Ps5;
    let table = isa.table();
    let reads = Reads::default();
    let mut defined = [true; 256];
    let dst = 17;
    defined[dst] = false;
    let mut fresh = 0;
    let mut accumulators = 0;
    let mut packed_dots = 0;
    for (index, op) in table.ops.iter().enumerate() {
        let mut inst = Inst {
            isa,
            index: u16::try_from(index).unwrap(),
            raw: [0; crate::decode::MAX_WORDS],
        };
        for field in inst.encoding().fields {
            let mut value = match field.name {
                "VDST" => dst as u32,
                "SRC0" | "SRC1" | "SRC2" => 259,
                "VSRC1" => 4,
                _ => continue,
            };
            for &(at, width) in field.spans {
                for bit in at..at + width {
                    inst.raw[usize::from(bit / 32)] |= (value & 1) << (bit % 32);
                    value >>= 1;
                }
            }
        }
        let with_prior = arithmetic_destination(&inst, &reads, &[true; 256], 0);
        let without_prior = arithmetic_destination(&inst, &reads, &defined, 0);
        let site = (inst.encoding().name, op.name);
        if matches!(op.name, "V_DOT2C_F32_F16" | "V_DOT4C_I32_I8") {
            assert_eq!(with_prior, None, "{site:?}");
            packed_dots += 1;
        }
        if with_prior.is_some() {
            assert_eq!(with_prior, Some(dst), "{site:?}");
            if matches!(
                op.name,
                "V_MAC_F32" | "V_MAC_LEGACY_F32" | "V_FMAC_F32" | "V_FMAC_LEGACY_F32"
            ) {
                assert_eq!(without_prior, None, "{site:?}");
                accumulators += 1;
            } else {
                assert_eq!(without_prior, Some(dst), "{site:?}");
                fresh += 1;
            }
        } else {
            assert_eq!(without_prior, None, "{site:?}");
        }
    }
    assert!(fresh > 0 && accumulators > 0 && packed_dots > 0);
}
