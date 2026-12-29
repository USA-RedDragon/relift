use super::{Decode, Inst, Isa, Res, raw::Reads, unsupported};
use crate::table::Kind;

pub(super) fn arithmetic_destination(
    i: &Inst,
    reads: &Reads,
    defined: &[bool; 256],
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
fn global_arithmetic_isa_rows_respect_destination_inputs() {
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
        let with_prior = arithmetic_destination(&inst, &reads, &[true; 256]);
        let without_prior = arithmetic_destination(&inst, &reads, &defined);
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

pub(super) struct Rows {
    scales: [Option<u32>; 32],
}

impl Rows {
    pub(super) fn new() -> Self {
        Self { scales: [None; 32] }
    }

    pub(super) fn consume(
        &mut self,
        i: &Inst,
        reads: &mut Reads,
        more_fetches: bool,
        defined: &mut [bool; 256],
        vertex: &mut Vec<Inst>,
    ) -> Res<bool> {
        let w = i.raw[0];
        let src = w & 511;
        let rhs = (w >> 9 & 255) as usize;
        let dst = (w >> 17 & 255) as usize;
        let ready = |v: usize| defined[v] && !reads.vector_pending(v);
        let reserved = |v| more_fetches && matches!(v, 5 | 8);
        let read = |v: u32| match v {
            128..=208 | 240..=248 => true,
            256..=511 => ready((v - 256) as usize),
            _ => false,
        };
        let dst = match i.name() {
            "S_MOV_B32" if i.words() == 2 && w & 255 == 255 && (w >> 16 & 127) < 32 => {
                self.scales[(w >> 16 & 127) as usize] = Some(i.raw[1]);
                return Ok(true);
            }

            "V_MADAK_F32" if i.words() == 2 && ready(rhs) => {
                let Some(scale) = self.scales.get(src as usize).copied().flatten() else {
                    return unsupported(i, "NGG GLOBAL nonliteral MAD scale");
                };
                if reserved(dst) || reads.vector_pending(dst) {
                    return unsupported(i, "NGG GLOBAL row destination");
                }
                vertex.push(
                    Isa::Ps5
                        .decode(&[0xbee0_03ff, scale])
                        .expect("NGG row scale"),
                );
                vertex.push(
                    Isa::Ps5
                        .decode(&[(w & !511) | 96, i.raw[1]])
                        .expect("NGG row MAD"),
                );
                defined[dst] = true;
                return Ok(true);
            }
            "V_CVT_I32_F32" if i.words() == 1 && src >= 256 && read(src) => dst,
            "V_LSHLREV_B32" if i.words() == 1 && src == 132 && ready(rhs) => dst,
            "V_MOV_B32" if i.words() == 1 && read(src) => dst,
            "V_MAC_F32" if i.words() == 1 && read(src) && ready(rhs) && ready(dst) => dst,
            "V_MAD_F32"
                if i.encoding().name == "ENC_VOP3"
                    && i.words() == 2
                    && w & 0x7f00 == 0
                    && i.raw[1] >> 27 == 0
                    && [0, 9, 18]
                        .into_iter()
                        .all(|sh| read((i.raw[1] >> sh) & 511)) =>
            {
                (w & 255) as usize
            }
            "GLOBAL_LOAD_DWORDX4" if i.field("ADDR").is_some_and(|r| ready(r as usize)) => {
                let Some(v) = i.field("VDST").filter(|&v| v <= 252) else {
                    return unsupported(i, "NGG GLOBAL destination range");
                };
                let v = v as usize;
                if (v..v + 4).any(|r| reserved(r) || reads.vector_pending(r)) {
                    return unsupported(i, "NGG GLOBAL destination unavailable");
                }
                defined[v..v + 4].fill(true);
                reads.push_vector(v..v + 4);
                vertex.push(*i);
                return Ok(true);
            }
            "V_MADAK_F32"
            | "V_CVT_I32_F32"
            | "V_LSHLREV_B32"
            | "V_MOV_B32"
            | "V_MAC_F32"
            | "V_MAD_F32"
            | "GLOBAL_LOAD_DWORDX4" => {
                return unsupported(i, "NGG GLOBAL source pending, undefined or unsupported");
            }
            _ => return Ok(false),
        };
        if reserved(dst) || reads.vector_pending(dst) {
            return unsupported(i, "NGG GLOBAL arithmetic destination");
        }
        defined[dst] = true;
        vertex.push(*i);
        Ok(true)
    }
}
