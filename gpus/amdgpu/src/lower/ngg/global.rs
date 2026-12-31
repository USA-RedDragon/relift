use super::{Decode, Inst, Isa, Res, raw::Reads, unsupported};

pub(super) struct Rows {
    scales: [Option<u32>; 104],
}

impl Rows {
    pub(super) fn new() -> Self {
        Self {
            scales: [None; 104],
        }
    }

    pub(super) fn consume(
        &mut self,
        i: &Inst,
        reads: &mut Reads,
        selection: &mut super::formatted::IndexSelection,
        defined: &mut [bool; 256],
        vertex: &mut Vec<Inst>,
    ) -> Res<bool> {
        let w = i.raw[0];
        let src = w & 511;
        let rhs = (w >> 9 & 255) as usize;
        let dst = (w >> 17 & 255) as usize;
        let ready = |v: usize| defined[v] && !reads.vector_pending(v);
        let read = |v: u32| match v {
            128..=208 | 240..=248 => true,
            256..=511 => ready((v - 256) as usize),
            _ => false,
        };
        let dst = match i.name() {
            "S_MOV_B32" if i.words() == 2 && w & 255 == 255 && (w >> 16 & 127) < 104 => {
                self.scales[(w >> 16 & 127) as usize] = Some(i.raw[1]);
                return Ok(true);
            }

            "V_MADAK_F32" if i.words() == 2 && ready(rhs) => {
                let Some(scale) = self.scales.get(src as usize).copied().flatten() else {
                    return unsupported(i, "NGG GLOBAL nonliteral MAD scale");
                };
                selection.write(i, dst..dst + 1)?;
                if reads.vector_pending(dst) {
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
            "V_CVT_I32_F32" | "V_CVT_F32_U32" if i.words() == 1 && src >= 256 && read(src) => dst,
            "V_ADD_F32" | "V_MUL_F32" | "V_ADD_NC_U32" | "V_LSHL_ADD_U32" => {
                let Some(dst) = super::arithmetic::arithmetic_destination(i, reads, defined, 0)
                else {
                    return unsupported(i, "NGG GLOBAL row arithmetic inputs");
                };
                dst
            }
            "V_LSHLREV_B32" if i.words() == 1 && (128..=132).contains(&src) && ready(rhs) => dst,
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
                selection.write(i, v..v + 4)?;
                if (v..v + 4).any(|r| reads.vector_pending(r)) {
                    return unsupported(i, "NGG GLOBAL destination unavailable");
                }
                defined[v..v + 4].fill(true);
                reads.push_vector(v..v + 4);
                vertex.push(*i);
                return Ok(true);
            }
            "V_MADAK_F32"
            | "V_CVT_I32_F32"
            | "V_CVT_F32_U32"
            | "V_LSHLREV_B32"
            | "V_MOV_B32"
            | "V_MAC_F32"
            | "V_MAD_F32"
            | "GLOBAL_LOAD_DWORDX4" => {
                return unsupported(i, "NGG GLOBAL source pending, undefined or unsupported");
            }
            _ => return Ok(false),
        };
        selection.write(i, dst..dst + 1)?;
        if reads.vector_pending(dst) {
            return unsupported(i, "NGG GLOBAL arithmetic destination");
        }
        defined[dst] = true;
        vertex.push(*i);
        Ok(true)
    }
}
