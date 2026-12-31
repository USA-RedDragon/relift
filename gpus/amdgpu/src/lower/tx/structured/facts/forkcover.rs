use super::super::readcheck::coverage::{Effect, effect};
use super::super::{pixel_empty_exec_alu, readcheck};
use super::{Facts, Flow, Graph, MaskWidth, Options};
use crate::cfg::Shape;

impl Facts {
    /// Only active pixels witness issue. On bypass none of the loaded words
    /// are defined, so the ordinary intersection at the join prevents escape.
    pub(super) fn read_arm(
        &self,
        graph: &Graph,
        n: usize,
        options: &Options,
    ) -> Result<(), &'static str> {
        let nodes = &graph.nodes;
        let Flow::Branch { taken, fallthrough } = nodes[n].flow else {
            return Err("not a branch");
        };
        let vcc = match nodes[n].inst.name() {
            "S_CBRANCH_EXECZ" => false,
            "S_CBRANCH_VCCZ" => true,
            _ => return Err("missing issue witness"),
        };
        if graph.shape != Shape::Acyclic || fallthrough != n + 1 || taken <= fallthrough {
            return Err("not a forward arm");
        }
        if self.exported || self.pending != 0 {
            return Err("after DONE or pending scalar");
        }
        if options.combined_sampler || self.whole {
            return Err("helper participation");
        }
        for node in nodes {
            if matches!(effect(&node.inst), Some(Effect::Whole))
                || node.inst.name().contains("LANE")
            {
                return Err("helper participation or peer");
            }
            if matches!(node.flow, Flow::Jump(k) | Flow::Branch { taken: k, .. }
                if (fallthrough..taken).contains(&k) || vcc && k == n)
            {
                return Err("side entry");
            }
        }
        let width = MaskWidth::from_wide(options.wave64);
        let arm = &nodes[fallthrough..taken];
        let (arm, reserved) = if vcc {
            let Some(cmp) = n.checked_sub(1).map(|p| &nodes[p]) else {
                return Err("missing VCC definition");
            };
            if !self.full
                || !options.wave64
                || cmp.flow != Flow::Next(n)
                || cmp.inst.encoding().name != "ENC_VOPC"
                || !cmp.inst.name().starts_with("V_CMP_")
                || self.mask_input(106) != Some(false)
            {
                return Err("unproved VCC definition");
            }
            let [save, body @ .., restore] = arm else {
                return Err("incomplete VCC arm");
            };
            if save.inst.name() != width.saveexec || save.inst.field("SSRC0") != Some(106) {
                return Err("missing VCC narrowing");
            }
            let d = save.inst.raw[0] >> 16 & 127;
            let pair = width.bits << d;
            if !width.valid(d)
                || d <= options.user_sgprs
                || d >= 106
                || pair & self.scalar != 0
                || width.clobbered(pair) & self.masks != 0
            {
                return Err("requires fresh save");
            }
            if !matches!(effect(&restore.inst), Some(Effect::Restore(s)) if s == d) {
                return Err("missing VCC restore");
            }
            (body, pair)
        } else {
            if !matches!(effect(&nodes[taken].inst), Some(Effect::Restore(_))) {
                return Err("missing exact restore");
            }
            (arm, 0)
        };
        let mut loaded = 0;
        let mut drained = false;
        for node in arm {
            let i = &node.inst;
            match i.name() {
                "S_NOP" => (),
                "S_WAITCNT" if i.raw[0] == 0xbf8c_c07f => drained = true,
                "V_MOV_B32" if i.encoding().name == "ENC_VOP1" => (),
                _ if pixel_empty_exec_alu(i) => (),
                _ if i.encoding().name == "ENC_SMEM" => {
                    let (dst, site) = readcheck::pointer(i).map_err(|_| "not a direct read")?;
                    if site.root + 2 > options.user_sgprs || dst + site.words > 106 {
                        return Err("root or destination span");
                    }
                    let written = ((1u128 << site.words) - 1) << dst;
                    if dst <= options.user_sgprs
                        || written & (self.scalar | loaded | reserved) != 0
                        || width.clobbered(written) & self.masks != 0
                    {
                        return Err("requires fresh scalar");
                    }
                    loaded |= written;
                    drained = false;
                }
                _ => return Err("arm effect"),
            }
        }
        if loaded == 0 || !drained {
            return Err("absent or undrained read");
        }
        Ok(())
    }
}
