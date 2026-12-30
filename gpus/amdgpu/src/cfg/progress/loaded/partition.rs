use super::{Flow, Region, VCC};
use crate::cfg::progress::{EXEC, Facts, Value};

impl Region<'_> {
    pub(in crate::cfg::progress) fn partition(&self) -> Result<Option<u64>, &'static str> {
        let head = self.header;
        let Some(latch) = self.nodes.iter().enumerate().find_map(|(n, node)| {
            (self.inside(n)
                && node.inst.name() == "S_CBRANCH_EXECNZ"
                && matches!(node.flow, Flow::Branch { taken, fallthrough }
                    if taken == head && !self.inside(fallthrough)))
            .then_some(n)
        }) else {
            return Ok(None);
        };
        if latch < head + 4
            || (head..latch).any(|n| !self.inside(n) || self.nodes[n].flow != Flow::Next(n + 1))
        {
            return Err("partition requires a straight body");
        }
        let advance = |mut n: usize, live: u128| {
            while n < latch - 1
                && self.nodes[n].inst.name().starts_with("S_")
                && self.effects[n].0 & (live | (3 << EXEC)) == 0
            {
                n += 1;
            }
            n
        };
        let read = advance(head, 0);
        let first = &self.nodes[read].inst;
        let key = (first.raw[0] >> 17 & 255) as usize;
        if first.name() != "V_READFIRSTLANE_B32"
            || first.encoding().name != "ENC_VOP1"
            || first.raw[0] & 256 == 0
            || key > VCC
        {
            return Err("partition first active key unproved");
        }
        let mut facts = Facts {
            regs: [Value::Unknown; 128],
            updated: false,
            scc: None,
            remaining: None,
            active: None,
            guard: None,
        };
        facts.regs[key] = Value::First(first.raw[0] as u8);
        let compare = advance(read + 1, 1 << key);
        let group = self
            .first_match(&self.nodes[compare].inst, &facts)
            .filter(|&r| r <= VCC && (key != VCC || r != VCC))
            .ok_or("partition first key equality unproved")?;
        let at = advance(compare + 1, 3 << group);
        let save = &self.nodes[at].inst;
        let saved = save.field("SDST").unwrap_or(128) as usize;
        if save.name() != "S_AND_SAVEEXEC_B64"
            || save.field("SSRC0") != Some(group as u32)
            || saved >= VCC
            || !self.valid(saved)
            || saved == group
        {
            return Err("partition saved entry mask unproved");
        }
        let live = (3u128 << saved) | (3u128 << group);
        if (at + 1..latch - 1).any(|n| self.effects[n].0 & live != 0) {
            return Err("partition mask clobber or unknown effects");
        }
        let remove = &self.nodes[latch - 1].inst;
        if remove.name() != "S_ANDN2_B64"
            || remove.field("SDST") != Some(EXEC as u32)
            || remove.field("SSRC0") != Some(saved as u32)
            || remove.field("SSRC1") != Some(group as u32)
        {
            return Err("partition must remove first key from saved entry");
        }
        Ok(Some((latch - head + 1) as u64))
    }
}
