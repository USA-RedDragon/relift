//! RDNA 2 §6.2.5 and §12.12. The signed 16-bit MAD fits in i32,
//! and even (65535 × 65535) + 65535 fits in u32 before saturation.

use super::{Inst, Subword, Tx, glsl, op};

pub(super) fn saturation(i: &Inst) -> bool {
    matches!(i.encoding().name, "ENC_VOP3" | "VOP3_INST_LITERAL")
        && matches!(i.op().opcode, 771..=773 | 781 | 782 | 832 | 862 | 886 | 895)
        && i.field("CLAMP") == Some(1)
        && ["ABS", "NEG", "OMOD"].iter().all(|f| i.field(f) == Some(0))
}

pub(super) fn selected(i: &Inst, sel: u32) -> bool {
    let mask = match i.op().opcode {
        771..=773 | 775..=780 | 788 => 11,
        832 | 850 | 851 | 853 | 854 | 856 | 857 | 862 => 15,
        883 | 885 => 3,
        _ => return false,
    };
    sel & !mask == 0
        && ["SRC0", "SRC1", "SRC2"]
            .iter()
            .enumerate()
            .all(|(k, f)| sel & (1 << k) == 0 || matches!(i.field(f), Some(0..=107 | 255..=511)))
}

impl Tx {
    pub(super) fn short_arg(&mut self, value: u32, select: u32, signed: bool) -> u32 {
        Subword {
            shift: (select & 1) * 16,
            width: 16,
        }
        .extract(self, value, signed)
    }

    pub(super) fn saturate_short(&mut self, name: &str, value: u32) -> u32 {
        if name.ends_with("_I16") {
            self.packed_channel("V_CVT_PK_I16_I32", value)
        } else if name == "V_SUB_NC_U16" {
            let borrow = self.testk(op::U_GREATER_THAN, value, 65535);
            self.selk_keep(borrow, 0, value)
        } else {
            let max = self.cu(65535);
            self.ext(self.u32t, glsl::U_MIN, &[value, max])
        }
    }

    /// On overflow the result changed sign. For subtraction the input
    /// signs must differ, and for addition they must agree.
    pub(super) fn saturate_signed(&mut self, sub: bool, a: u32, b: u32, value: u32) -> u32 {
        let signs = self.op(op::BITWISE_XOR, a, b);
        let relevant = if sub { signs } else { self.not(signs) };
        let changed = self.op(op::BITWISE_XOR, a, value);
        let both = self.op(op::BITWISE_AND, changed, relevant);
        let overflow = self.testk(op::S_LESS_THAN, both, 0);
        let sign = self.opk(op::SHIFT_RIGHT_ARITHMETIC, a, 31);
        let limit = self.opk(op::BITWISE_XOR, sign, 0x7fff_ffff);
        self.sel(overflow, limit, value)
    }
}
