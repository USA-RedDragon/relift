use super::{Facts, Inst};

/// A join must satisfy every incoming constraint. Unit samples carry a draw-time
/// obligation; the compiler never assumes that an arbitrary float image is bounded.
#[derive(Clone, Copy, Eq, Ord, PartialEq, PartialOrd)]
pub(super) enum Depth {
    Unit,
    Sample,
    Unknown,
}

impl Facts {
    pub(super) fn depth_source(&self, i: &Inst, src: u32) -> Depth {
        match src {
            256..=511 => self.depth[src as usize - 256],
            _ if crate::lower::inline_depth(i, src) => Depth::Unit,
            _ => Depth::Unknown,
        }
    }

    pub(super) fn depth_select(&self, i: &Inst, words: &[u32]) -> Depth {
        let plain = match i.encoding().name {
            "ENC_VOP2" | "VOP2_INST_LITERAL" => true,
            "ENC_VOP3" | "VOP3_INST_LITERAL" => i.raw[0] & 0xff00 == 0 && i.raw[1] >> 27 == 0,
            _ => false,
        };
        if let [a, b] = words
            && plain
            && self.full
        {
            self.depth_source(i, *a).max(self.depth_source(i, *b))
        } else {
            Depth::Unknown
        }
    }
}
