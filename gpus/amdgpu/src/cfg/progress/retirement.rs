use super::{EXEC, Facts, Inst, Region, VCC, WaveSize};

impl Region<'_> {
    pub(super) fn retirement(&self, facts: &mut Facts, i: &Inst, writes: u128) {
        let mask = if self.wave == WaveSize::Wave32 {
            1u128
        } else {
            3
        };
        let previous = facts.remaining;
        if let Some((reg, _)) = previous
            && writes & (mask << reg) != 0
        {
            facts.remaining = None;
        }
        let Some(dst) = i
            .field("SDST")
            .map(|d| d as usize)
            .filter(|&d| self.valid(d))
        else {
            return;
        };
        if writes != mask << dst {
            return;
        }
        let a = i.field("SSRC0");
        let b = i.field("SSRC1");
        if self.width(i, "S_CSELECT_B32", "S_CSELECT_B64")
            && let Some((truth, bound)) = facts.scc
            && (if truth { b } else { a }) == Some(128)
        {
            facts.remaining = Some((dst, bound));
        } else if let Some((reg, bound)) = previous {
            let src = Some(reg as u32);
            if self.width(i, "S_AND_B32", "S_AND_B64") && (a == src || b == src)
                || self.width(i, "S_ANDN2_B32", "S_ANDN2_B64") && a == src
                || self.width(i, "S_MOV_B32", "S_MOV_B64") && a == src
            {
                facts.remaining = Some((dst, bound));
            }
        }
    }
}

impl Facts {
    pub(super) fn nonempty(&mut self, i: &Inst, taken: bool) {
        let Some((reg, bound)) = self.remaining else {
            return;
        };
        let nonempty = match (i.name(), reg) {
            ("S_CBRANCH_EXECNZ", EXEC) | ("S_CBRANCH_VCCNZ", VCC) => taken,
            ("S_CBRANCH_EXECZ", EXEC) | ("S_CBRANCH_VCCZ", VCC) => !taken,
            _ => false,
        };
        if nonempty {
            self.guard = Some(bound);
        }
    }
}
