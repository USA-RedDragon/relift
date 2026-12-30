use super::WaveSize;

#[derive(Clone, Copy)]
pub(super) struct MaskWidth {
    pub mov: &'static str,
    pub wqm: &'static str,
    pub andn2: &'static str,
    pub saveexec: &'static str,
    pub bits: u128,
}

impl MaskWidth {
    pub fn new(wave: WaveSize) -> Self {
        Self::from_wide(wave == WaveSize::Wave64)
    }

    pub fn from_wide(wide: bool) -> Self {
        if wide {
            Self {
                mov: "S_MOV_B64",
                wqm: "S_WQM_B64",
                andn2: "S_ANDN2_B64",
                saveexec: "S_AND_SAVEEXEC_B64",
                bits: 3,
            }
        } else {
            Self {
                mov: "S_MOV_B32",
                wqm: "S_WQM_B32",
                andn2: "S_ANDN2_B32",
                saveexec: "S_AND_SAVEEXEC_B32",
                bits: 1,
            }
        }
    }

    pub fn valid(self, r: u32) -> bool {
        r <= 106 && (self.bits == 1 || r.is_multiple_of(2))
    }

    pub fn clobbered(self, writes: u128) -> u128 {
        if self.bits == 1 {
            writes
        } else {
            writes | (writes >> 1)
        }
    }
}
