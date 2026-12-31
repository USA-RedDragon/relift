use super::super::{dpp, scalar};
use super::{CheckedSite, Graph, Isa, pointer};
use crate::cfg::Flow;
use crate::lower::sampled_exports;

impl CheckedSite {
    /// Extra restrictions on a successful singleton checked lowering. Inspect
    /// the original graph, before cutoff splitting or null normalization.
    /// Only SCC back edges: no definition or wait can be skipped on entry.
    pub fn scalar_color(self, code: &[u32], format: u32) -> bool {
        let Ok(graph) = Graph::decode(Isa::Ps5, code) else {
            return false;
        };
        let [body @ .., export, end] = graph.nodes.as_slice() else {
            return false;
        };
        if !matches!(format, 4 | 9)
            || end.inst.name() != "S_ENDPGM"
            || export.inst.name() != "EXP"
            || sampled_exports(&[export.inst], format).ok() != Some(15)
        {
            return false;
        }
        let mut loaded = false;
        let mut sgprs = 0u128;
        let mut vgprs = [false; 256];
        let mut scc = false;
        for (n, node) in body.iter().enumerate() {
            let i = &node.inst;
            if dpp::present(i) {
                return false;
            }
            match i.name() {
                "S_WAITCNT" | "S_NOP" => (),
                "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => {
                    if !scc || !matches!(node.flow, Flow::Branch { taken, .. } if taken < n) {
                        return false;
                    }
                }
                _ if i.encoding().name == "ENC_SMEM" => {
                    let Ok((dst, site)) = pointer(i) else {
                        return false;
                    };
                    if loaded
                        || dst + site.words > 106
                        || site != self
                        || body
                            .get(n + 1)
                            .is_none_or(|next| next.inst.raw[0] != 0xbf8c_c07f)
                    {
                        return false;
                    }
                    loaded = true;
                    sgprs |= ((1u128 << site.words) - 1) << dst;
                }
                "V_MOV_B32" if i.encoding().name == "ENC_VOP1" && i.words() == 1 => {
                    let src = i.raw[0] & 511;
                    if src > 105 || sgprs & (1u128 << src) == 0 {
                        return false;
                    }
                    vgprs[(i.raw[0] >> 17 & 255) as usize] = true;
                }
                _ => {
                    let Some(op) = scalar::decode(i) else {
                        return false;
                    };
                    if (op.needs_scc && !scc)
                        || op.writes >> 106 != 0
                        || op.reads.iter().any(|&r| match r {
                            0..=105 => sgprs & (1u128 << r) == 0,
                            128..=208 | 240..=248 | 255 => false,
                            _ => true,
                        })
                    {
                        return false;
                    }
                    sgprs |= op.writes;
                    scc |= op.sets_scc;
                }
            }
        }
        let sources = export.inst.raw[1].to_le_bytes();
        let used = if format == 4 { 2 } else { 4 };
        loaded && sources[..used].iter().all(|&v| vgprs[v as usize])
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn checked_scalar_profile_boundaries() {
        let site = CheckedSite {
            root: 0,
            offset: 0,
            words: 1,
        };
        let code = [
            0xf400_0100,
            0xfa00_0000,
            0xbf8c_c07f,
            0x7e08_0204,
            0xf800_180f,
            0x0404_0404,
            0xbf81_0000,
        ];
        assert!(site.scalar_color(&code, 9));
        assert!(!site.scalar_color(&code, 4));
        assert!(!site.scalar_color(&code, 0x99));
        for (index, word) in [
            (1, 0xfa00_0004),
            (2, 0xbf80_0000),
            (3, 0x7e08_0300),
            (4, 0xf800_1890),
            (4, 0xf800_1803),
            (4, 0xf800_1881),
            (5, 0x0404_0400),
        ] {
            let mut bad = code;
            bad[index] = word;
            assert!(!site.scalar_color(&bad, 9));
        }
        let mut quad = code.to_vec();
        quad.splice(4..4, [0x7e04_02fa, 0xff00_b102]);
        assert!(!site.scalar_color(&quad, 9));
    }
}
