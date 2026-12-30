use crate::Inst;

pub struct SampledInputs {
    pub channels: [u32; 4],
    pub flat: u32,
}

impl SampledInputs {
    pub fn center_xy(addr: u32) -> bool {
        addr & !0x3c00 == 0x302
    }

    pub fn valid(addr: u32) -> bool {
        addr & 0x77 != 0 && addr & !0x7f77 == 0 && (addr & 0x800 == 0 || addr & 7 != 0)
    }

    pub(crate) fn register(addr: u32, bit: u32) -> Option<u32> {
        super::PixelLaunch::new(addr, addr).ok()?.vgpr(bit)
    }

    pub(crate) fn values(addr: u32) -> impl Iterator<Item = usize> {
        [8, 9, 10, 14]
            .into_iter()
            .filter_map(move |bit| Self::register(addr, bit).map(|r| r as usize))
    }

    pub(crate) fn pair(addr: u32, i: &Inst) -> Option<u8> {
        let src = i.field("VSRC")?;
        let second = u32::from(i.name() == "V_INTERP_P2_F32");
        let base = src.checked_sub(second)?;
        [0, 1, 2, 4, 5, 6]
            .into_iter()
            .any(|bit| Self::register(addr, bit) == Some(base))
            .then_some(base as u8)
    }

    pub(crate) fn unknown(addr: u32, r: u32, fallback: &'static str) -> &'static str {
        for (bit, name) in [
            (11, "live position W requires exact inverse"),
            (12, "live front face FRONT_FACE_ALL_BITS"),
            (13, "live ancillary outside SampleID or fine rate"),
        ] {
            if Self::register(addr, bit) == Some(r) {
                return name;
            }
        }
        fallback
    }

    pub fn prove<'a>(
        program: impl IntoIterator<Item = &'a Inst>,
        declared: u32,
        addr: u32,
    ) -> Result<Self, &'static str> {
        if declared > 31 {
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
                ("V_INTERP_P1_F32" | "V_INTERP_P2_F32", _) if Self::pair(addr, i).is_some() => {
                    smooth |= 1 << a;
                }
                _ => return Err("packed interpolation I/J"),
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
