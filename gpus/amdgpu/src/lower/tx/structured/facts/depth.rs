use super::{Facts, Inst, Options};

/// Each endpoint is a separate proof. A lower bound excludes negative zero;
/// either bound excludes NaN. A sampled bound requires draw-time UNORM views.
#[derive(Clone, Copy, Eq, PartialEq)]
pub(super) struct Depth {
    lower: bool,
    upper: bool,
    pub(super) sample: bool,
}

impl Depth {
    pub(super) const UNKNOWN: Self = Self {
        lower: false,
        upper: false,
        sample: false,
    };
    pub(super) const UNIT: Self = Self {
        lower: true,
        upper: true,
        sample: false,
    };
    pub(super) const SAMPLE: Self = Self {
        sample: true,
        ..Self::UNIT
    };

    pub(super) fn bounded(self) -> bool {
        self.lower && self.upper
    }

    pub(super) fn join(self, other: Self) -> Self {
        Self {
            lower: self.lower && other.lower,
            upper: self.upper && other.upper,
            sample: self.sample || other.sample,
        }
    }

    /// In non-IEEE mode fminmax selects the numeric operand on a single NaN
    /// and prefers positive zero for max, negative zero for min. Thus max
    /// needs just one lower bound and min needs just one upper bound.
    fn binary(self, other: Self, name: &str, ieee: bool) -> Self {
        let mut result = self.join(other);
        match name {
            "V_MIN_F32" if !ieee => result.upper = self.upper || other.upper,
            "V_MAX_F32" if !ieee => result.lower = self.lower || other.lower,
            "V_MIN_F32" | "V_MAX_F32" | "V_CNDMASK_B32" => (),
            "V_MUL_F32" if result.bounded() => (),
            _ => return Self::UNKNOWN,
        }
        result
    }
}

impl Facts {
    pub(super) fn depth_source(&self, i: &Inst, src: u32) -> Depth {
        match src {
            256..=511 => self.depth[src as usize - 256],
            _ if crate::lower::inline_depth(i, src) => Depth::UNIT,
            _ => Depth::UNKNOWN,
        }
    }

    pub(super) fn depth_result(&self, i: &Inst, words: &[u32], options: &Options) -> Depth {
        if !self.full {
            return Depth::UNKNOWN;
        }
        let plain = match i.encoding().name {
            "ENC_VOP2" | "VOP2_INST_LITERAL" => true,
            "ENC_VOP3" | "VOP3_INST_LITERAL" => {
                if options.combined_sampler
                    && !options.ieee
                    && options.dx10_clamp == Some(true)
                    && i.field("CLAMP") == Some(1)
                    && (crate::lower::valu::sampled_float_ternary(i) || i.name() == "V_MAC_F32")
                {
                    return Depth::UNIT;
                }
                i.raw[0] & 0xff00 == 0 && i.raw[1] >> 27 == 0
            }
            _ => false,
        };
        let source = |r| self.depth_source(i, r);
        match *words {
            [a, b] if plain => source(a).binary(source(b), i.name(), options.ieee),
            [a, b, c] if plain && matches!(i.name(), "V_MIN3_F32" | "V_MAX3_F32") => {
                source(a).join(source(b)).join(source(c))
            }
            _ => Depth::UNKNOWN,
        }
    }
}
