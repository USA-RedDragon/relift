use super::super::super::super::lanes;
use super::{BTreeSet, Definition, Input, Res, Trace, stop};

/// One dependency key per READLANE instruction, outside the scalar and SCC range.
pub(super) const SLOT: u32 = 129;

impl Trace<'_> {
    pub(super) fn parked_read(&self, p: usize, reg: u32) -> Res<Definition> {
        if self.graph.nodes[p].inst.raw[0] & 255 != reg {
            return Err(stop("checked math lane destination"));
        }
        Ok(Definition::copy(Input::Read((p, SLOT))))
    }

    pub(super) fn parked_writes(&mut self, read: usize) -> Res<Vec<Definition>> {
        self.budget = self
            .budget
            .checked_sub(self.graph.nodes.len())
            .ok_or_else(|| stop("checked math proof budget"))?;
        let writes = lanes::private_writes(self.graph, read, self.origins.wide)
            .map_err(|why| stop(&format!("checked math {why}")))?;
        let mut stack = vec![read];
        let mut seen = BTreeSet::new();
        let mut defs = Vec::new();
        while let Some(n) = stack.pop() {
            if n == 0 {
                return Err(stop("checked math lane missing"));
            }
            if !seen.insert(n) {
                continue;
            }
            for &p in &self.origins.incoming[n] {
                let Some(src) = writes[p] else {
                    stack.push(p);
                    continue;
                };
                if p >= read {
                    return Err(stop("checked math lane recurrence"));
                }
                let inst = self.graph.nodes[p].inst;
                let input = match src {
                    255 if inst.words() == 3 => self.literal(inst.raw[2])?,
                    255 => return Err(stop("checked math lane literal")),
                    _ => self.input(p, src)?,
                };
                defs.push(Definition::copy(input));
            }
        }
        Ok(defs)
    }
}
