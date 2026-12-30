use super::{Inst, Tx, op};

pub(in crate::lower) enum Cube {
    Face,
    S,
    T,
    Major,
}

impl Cube {
    pub(in crate::lower) fn decode(i: &Inst) -> Option<Self> {
        if i.isa != crate::Isa::Ps5
            || !matches!(i.encoding().name, "ENC_VOP3" | "VOP3_INST_LITERAL")
            || i.raw[0] & 0xf800 != 0
            || i.raw[1] & 0x1800_0000 != 0
        {
            return None;
        }
        Some(match i.op().opcode {
            324 => Self::Face,
            325 => Self::S,
            326 => Self::T,
            327 => Self::Major,
            _ => return None,
        })
    }

    /// AMD RDNA ISA §12.12, pp. 155–156. Ordered comparisons prefer Z,
    /// then Y, then X. The face sign uses a strict comparison, not signbit.
    pub(super) fn emit(self, t: &mut Tx, xyz: [u32; 3]) -> u32 {
        let [x, y, z] = xyz.map(|v| t.flush_bits(v));
        let [ax, ay, az] = [x, y, z].map(|v| t.opk(op::BITWISE_AND, v, 0x7fff_ffff));
        let zx = t.ftest(op::F_ORD_GREATER_THAN_EQUAL, az, ax);
        let zy = t.ftest(op::F_ORD_GREATER_THAN_EQUAL, az, ay);
        let use_z = t.and_b(zx, zy);
        let use_y = t.ftest(op::F_ORD_GREATER_THAN_EQUAL, ay, ax);
        let xy = t.sel(use_y, y, x);
        let major = t.sel(use_z, z, xy);
        let zero = t.cu(0);
        let negative = t.ftest(op::F_ORD_LESS_THAN, major, zero);
        match self {
            Self::Face => {
                let [xp, xn, yp, yn, zp, zn] =
                    [0.0_f32, 1., 2., 3., 4., 5.].map(|v| t.cu(v.to_bits()));
                let fx = t.sel(negative, xn, xp);
                let fy = t.sel(negative, yn, yp);
                let fz = t.sel(negative, zn, zp);
                let fxy = t.sel(use_y, fy, fx);
                t.sel(use_z, fz, fxy)
            }
            Self::S => {
                let nx = t.opk(op::BITWISE_XOR, x, 1 << 31);
                let nz = t.opk(op::BITWISE_XOR, z, 1 << 31);
                let sx = t.sel(negative, z, nz);
                let sz = t.sel(negative, nx, x);
                let sxy = t.sel(use_y, x, sx);
                t.sel(use_z, sz, sxy)
            }
            Self::T => {
                let ny = t.opk(op::BITWISE_XOR, y, 1 << 31);
                let nz = t.opk(op::BITWISE_XOR, z, 1 << 31);
                let ty = t.sel(negative, nz, z);
                let txy = t.sel(use_y, ty, ny);
                t.sel(use_z, ny, txy)
            }
            Self::Major => {
                let two = t.cu(2.0_f32.to_bits());
                t.farith(op::F_MUL, major, two)
            }
        }
    }
}
