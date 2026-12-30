use super::{Bound, EXEC, Facts, Inst, Region, VCC, WaveSize};

impl Region<'_> {
    pub(super) fn retirement(&self, facts: &mut Facts, i: &Inst, writes: u128) {
        let mask = if self.wave == WaveSize::Wave32 {
            1u128
        } else {
            3
        };
        if self.wave == WaveSize::Wave64 {
            facts.active = facts.active_gate(i, writes);
        }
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
        if let Some(ActiveGate::Empty(pairs, bound)) = self.active
            && pairs & (1 << EXEC) != 0
            && matches!(
                (i.name(), taken),
                ("S_CBRANCH_EXECNZ", true) | ("S_CBRANCH_EXECZ", false)
            )
        {
            self.guard = Some(bound);
        }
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

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum ActiveGate {
    Disjoint(usize, Bound),
    Empty(u128, Bound),
}

impl Facts {
    fn active_gate(&self, i: &Inst, writes: u128) -> Option<ActiveGate> {
        use ActiveGate::{Disjoint, Empty};
        const EXEC_PAIR: u128 = 3 << EXEC;
        let a = i.field("SSRC0");
        let b = i.field("SSRC1");
        let dst = i
            .field("SDST")
            .map(|d| d as usize)
            .filter(|&d| (d <= VCC || d == EXEC) && d.is_multiple_of(2) && writes == 3 << d);
        if i.name() == "S_ORN2_B64"
            && let Some((reg, bound)) = self.remaining
            && let Some(d) = dst
            && d < EXEC
            && a == Some(reg as u32)
            && b == Some(EXEC as u32)
        {
            return Some(Disjoint(d, bound));
        }
        match self.active? {
            Disjoint(reg, bound) => {
                if i.name() == "S_AND_B64"
                    && dst == Some(EXEC)
                    && a == Some(EXEC as u32)
                    && b == Some(reg as u32)
                {
                    Some(Empty(1 << EXEC, bound))
                } else {
                    (writes & (EXEC_PAIR | (3 << reg)) == 0).then_some(Disjoint(reg, bound))
                }
            }
            Empty(pairs, bound) => {
                let killed = writes | (writes >> 1);
                let mut next = pairs & !killed;
                if i.name().starts_with("V_CMPX_") && writes == EXEC_PAIR {
                    next |= pairs & EXEC_PAIR;
                } else if matches!(i.name(), "S_MOV_B64" | "S_ANDN2_B64")
                    && let Some(d) = dst
                    && let Some(src) = a
                    && src <= EXEC as u32
                    && src.is_multiple_of(2)
                    && pairs & (1 << src) != 0
                {
                    next |= 1 << d;
                }
                (next != 0).then_some(Empty(next, bound))
            }
        }
    }
}
