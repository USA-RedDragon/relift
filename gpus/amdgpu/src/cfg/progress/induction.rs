use super::{Bound, Facts, Input, Inst, Next, Region, VCC};

#[derive(Clone, Copy)]
pub(super) struct Counter {
    pub(super) start: u32,
    pub step: i64,
}

impl Counter {
    /// With a unit increment and a strict pre-step lane test, no lane
    /// can survive the maximum, even if the vector limit changes.
    pub(super) fn domain_visits(self, signed: bool) -> Bound {
        let max = if signed { i32::MAX as u32 } else { u32::MAX };
        Bound::Constant(u64::from(max.wrapping_sub(self.start)) + 1)
    }
}

pub(super) fn strict_lane_test(i: &Inst, reg: usize) -> bool {
    match i.encoding().name {
        "ENC_VOPC" => {
            matches!(i.name(), "V_CMPX_LT_U32" | "V_CMPX_LT_I32")
                && i.field("SRC0") == Some(reg as u32)
        }
        "VOPC_VOP_SDWA_SDST_ENC" => {
            i.name() == "V_CMPX_LT_U32"
                && i.raw[1] & 0xffff_80ff == 0x8686_0000 | reg as u32
                && i.field("VSRC1").is_some_and(|s| s < VCC as u32)
        }
        _ => false,
    }
}

pub(super) enum Limit {
    Fixed(u32),
    Load(usize, u8),
}

fn immediate(i: &Inst, src: u32) -> Option<u32> {
    match src {
        128..=192 => Some(src - 128),
        193..=208 => Some(192u32.wrapping_sub(src)),
        255 if i.words() == 2 => Some(i.raw[1]),
        _ => None,
    }
}

pub(super) fn step(i: &Inst) -> Option<(usize, i64)> {
    let sub = match i.name() {
        "S_ADD_U32" | "S_ADD_I32" => false,
        "S_SUB_U32" | "S_SUB_I32" => true,
        _ => return None,
    };
    let d = i.field("SDST")?;
    let a = i.field("SSRC0")?;
    let b = i.field("SSRC1")?;
    let imm = if a == d {
        b
    } else if !sub && b == d {
        a
    } else {
        return None;
    };
    let delta = i64::from(immediate(i, imm)? as i32);
    (d < VCC as u32 && delta != 0).then_some((d as usize, if sub { -delta } else { delta }))
}

fn value(bits: u32, signed: bool) -> i64 {
    if signed {
        i64::from(bits as i32)
    } else {
        i64::from(bits)
    }
}

impl Bound {
    pub fn iterations(self, load: impl FnOnce(usize, u8) -> Option<u32>) -> Option<u64> {
        match self {
            Self::Constant(n) => Some(n),
            Self::Loaded {
                node,
                word,
                signed,
                start,
                step,
            } => {
                let delta = value(load(node, word)?, signed).checked_sub(start)?;
                Some(delta.checked_mul(step)?.max(1) as u64)
            }
        }
    }
}

impl Region<'_> {
    /// A surviving lane proves the AND was nonzero, hence SCC was true.
    /// Do not cross a join, the header, or any intervening EXEC write.
    pub(super) fn scalar_gate(&self, n: usize, reg: usize) -> bool {
        let cmp = &self.nodes[n].inst;
        if cmp.name() != "V_CMPX_NE_U32"
            || cmp.encoding().name != "ENC_VOPC"
            || cmp.field("SRC0") != Some(128)
        {
            return false;
        }
        let previous = |k: usize| {
            if k == self.header {
                return None;
            }
            let [p] = self.pred[k].as_slice() else {
                return None;
            };
            self.inside(*p).then_some(*p)
        };
        let Some(and) = previous(n) else {
            return false;
        };
        let mask = &self.nodes[and].inst;
        if mask.name() != "V_AND_B32"
            || mask.encoding().name != "ENC_VOP2"
            || mask.field("SRC0") != Some(253)
            || mask.field("VDST") != cmp.field("VSRC1")
        {
            return false;
        }
        let Some(test) = previous(and) else {
            return false;
        };
        let test = if self.nodes[test].inst.name() == "V_CNDMASK_B32"
            && self.nodes[test].inst.encoding().name == "VOP2_VOP_SDWA"
        {
            let Some(before) = previous(test) else {
                return false;
            };
            before
        } else {
            test
        };
        let i = &self.nodes[test].inst;
        i.name() == "S_CMP_LT_U32" && i.field("SSRC0") == Some(reg as u32)
    }

    pub(super) fn source(&self, reg: usize) -> Option<Limit> {
        self.entry_source(reg, false)
    }

    pub(super) fn entry_source(&self, reg: usize, waited: bool) -> Option<Limit> {
        if self.header == 0 {
            return None;
        }
        let mut todo: Vec<_> = self.pred[self.header]
            .iter()
            .filter(|&&n| !self.inside(n))
            .map(|&n| (n, waited))
            .collect();
        let mut visited = vec![[false; 2]; self.nodes.len()];
        let mut def = None;
        while let Some((n, waited)) = todo.pop() {
            if std::mem::replace(&mut visited[n][usize::from(waited)], true) {
                continue;
            }
            if self.inside(n) {
                return None;
            }
            let i = &self.nodes[n].inst;
            if self.effects[n].0 & (1 << reg) != 0 {
                if def.replace(n).is_some_and(|prev| prev != n)
                    || (!waited && i.name() != "S_MOV_B32")
                {
                    return None;
                }
            } else {
                if n == 0 {
                    return None;
                }
                let ready = waited || i.name() == "S_WAITCNT" && i.raw[0] & 0x3f00 == 0;
                todo.extend(self.pred[n].iter().map(|&p| (p, ready)));
            }
        }
        let n = def?;
        let i = &self.nodes[n].inst;
        if i.name() == "S_MOV_B32" && i.field("SDST") == Some(reg as u32) {
            return Some(Limit::Fixed(immediate(i, i.field("SSRC0")?)?));
        }
        if !(i.name().starts_with("S_LOAD_DWORD") || i.name().starts_with("S_BUFFER_LOAD_DWORD")) {
            return None;
        }
        let base = i.field("SDATA")? as usize;
        let words = usize::from(
            i.op()
                .operands
                .iter()
                .find(|o| o.output && o.field == Some("SDATA"))?
                .bits,
        ) / 32;
        if base + words > VCC
            || !(base..base + words).contains(&reg)
            || !base.is_multiple_of(words.min(4))
        {
            return None;
        }
        let mut seen = vec![false; self.nodes.len()];
        let mut paths = self.pred[n].clone();
        while let Some(k) = paths.pop() {
            if k == n {
                return None;
            }
            if !std::mem::replace(&mut seen[k], true) {
                paths.extend_from_slice(&self.pred[k]);
            }
        }
        Some(Limit::Load(n, (reg - base) as u8))
    }

    pub(super) fn counter(&self, reg: usize, step: i64) -> Result<Counter, &'static str> {
        match self.source(reg) {
            Some(Limit::Fixed(start)) => Ok(Counter { start, step }),
            _ => Err("missing constant reset"),
        }
    }

    pub(super) fn compare(
        &self,
        i: &Inst,
        facts: &Facts,
        counter: Counter,
    ) -> Option<(bool, Bound)> {
        let signed = i.name().ends_with("_I32");
        if !signed && !i.name().ends_with("_U32") {
            return None;
        }
        let a = i.field("SSRC0")?;
        let b = i.field("SSRC1")?;
        let rank = if facts.updated { Next } else { Input };
        let reversed = facts.regs.get(b as usize) == Some(&rank);
        let operand = if reversed {
            a
        } else if facts.regs.get(a as usize) == Some(&rank) {
            b
        } else {
            return None;
        };
        if self.dynamic_pretest
            && !facts.updated
            && counter.step == 1
            && !reversed
            && i.name() == "S_CMP_LT_U32"
            && operand < VCC as u32
        {
            return Some((true, counter.domain_visits(false)));
        }
        let limit = if let Some(x) = immediate(i, operand) {
            Limit::Fixed(x)
        } else {
            if operand >= VCC as u32
                || self
                    .effects
                    .iter()
                    .enumerate()
                    .any(|(n, (writes, _))| self.inside(n) && writes & (1 << operand) != 0)
            {
                return None;
            }
            self.source(operand as usize)?
        };
        let start = value(counter.start, signed);
        let step = counter.step;
        let (min, max) = if signed {
            (i64::from(i32::MIN), i64::from(i32::MAX))
        } else {
            (0, i64::from(u32::MAX))
        };
        let descending = step < 0;
        let flip = reversed != descending;
        let (truth, inclusive, equality) = match i.name().split('_').nth(2)? {
            "LT" => (!flip, flip, false),
            "LE" => (!flip, !flip, false),
            "GT" => (flip, !flip, false),
            "GE" => (flip, flip, false),
            "LG" => (true, false, true),
            "EQ" => (false, false, true),
            _ => return None,
        };
        let bound = match limit {
            Limit::Fixed(bits) => {
                let distance = (value(bits, signed) - start) * step.signum();
                let first = i64::from(facts.updated);
                if equality && (distance < first || distance % step.abs() != 0) {
                    return None;
                }
                let n = ((distance + i64::from(inclusive)).max(first) as u64)
                    .div_ceil(step.unsigned_abs()) as i64;
                if !(min..=max).contains(&(start + n * step)) {
                    return None;
                }
                Bound::Constant((n + 1 - first) as u64)
            }
            Limit::Load(node, word)
                if facts.updated
                    && step.abs() == 1
                    && !inclusive
                    && !equality
                    && (min..=max).contains(&(start + step)) =>
            {
                Bound::Loaded {
                    node,
                    word,
                    signed,
                    start,
                    step,
                }
            }
            _ => return None,
        };
        Some((truth, bound))
    }
}
