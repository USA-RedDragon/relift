use crate::Inst;

pub struct SampledInputs {
    pub channels: [u32; 4],
    pub flat: u32,
}

impl SampledInputs {
    pub fn center_xy(addr: u32) -> bool {
        addr & !0x3c00 == 0x302
    }

    pub(crate) fn unknown(addr: u32, r: u32, fallback: &'static str) -> &'static str {
        if Self::center_xy(addr) {
            let mut v = 4;
            for (bit, name) in [
                (10, "live position Z"),
                (11, "live position W"),
                (12, "live front face"),
                (13, "live ancillary"),
            ] {
                if addr & (1 << bit) != 0 {
                    if r == v {
                        return name;
                    }
                    v += 1;
                }
            }
        }
        fallback
    }

    pub fn prove<'a>(
        program: impl IntoIterator<Item = &'a Inst>,
        declared: u32,
    ) -> Result<Self, &'static str> {
        if !(1..=31).contains(&declared) {
            return Err("parameter count");
        }
        let mut flat = 0;
        let mut smooth = 0;
        let mut channels = [0; 4];
        for i in program {
            if !i.name().starts_with("V_INTERP_") {
                continue;
            }
            let a = i.field("ATTR").ok_or("parameter encoding")?;
            if a >= declared || i.encoding().name != "ENC_VINTRP" {
                return Err("parameter outside launch");
            }
            match (i.name(), i.field("VSRC")) {
                ("V_INTERP_MOV_F32", Some(2)) => flat |= 1 << a,
                ("V_INTERP_MOV_F32", _) => return Err("flat requires P0"),
                ("V_INTERP_P1_F32", Some(0)) | ("V_INTERP_P2_F32", Some(1)) => smooth |= 1 << a,
                _ => return Err("perspective center I/J"),
            }
            channels[(a / 8) as usize] |= 1 << (4 * (a % 8) + (i.raw[0] >> 8 & 3));
        }
        if flat & smooth != 0 {
            return Err("mixed modes on one parameter");
        }
        if flat != 0 && smooth == 0 {
            return Err("flat without center");
        }
        Ok(Self { channels, flat })
    }
}
