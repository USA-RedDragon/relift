//! Private issue records, not guest stores. One forward site, one group.

use super::fast_commit::{each, load, reject, store};
use super::fast_entry::Wave;
use super::{EXEC_LO, Inst, Res, Tx, op, unsupported};
use crate::Isa;
use crate::cfg::Graph;
use crate::lower::{Register, RegisterAccess};
use Register::{Scalar, Vector};

/// Group status word 10, not a worker fault.
pub const STORE_CAPACITY: u32 = 1 << 31;
const SLOT: u32 = 9;
const RECORD: u32 = SLOT + 2;

pub(in crate::lower) struct Site {
    desc: u32,
    index: u32,
    data: u32,
}

impl Site {
    pub(in crate::lower) fn parse(i: &Inst) -> Result<Self, &'static str> {
        if i.isa != Isa::Ps5
            || i.encoding().name != "ENC_MUBUF"
            || i.name() != "BUFFER_STORE_DWORDX3"
        {
            return Err("FAST store opcode");
        }
        let [x, y] = [i.raw[0], i.raw[1]];
        if x & 0xfc03_ffff != 0xe000_2000 || y & 0xffe0_0000 != 0x8000_0000 {
            return Err("FAST store controls");
        }
        let desc = 4 * ((y >> 16) & 31);
        let index = y & 255;
        let data = (y >> 8) & 255;
        if desc + 4 > 106 || data + 3 > 256 {
            return Err("FAST store registers");
        }
        Ok(Self { desc, index, data })
    }

    pub(in crate::lower) fn reads(&self) -> impl Iterator<Item = Register> {
        [Scalar(EXEC_LO), Scalar(EXEC_LO + 1), Vector(self.index)]
            .into_iter()
            .chain((self.desc..self.desc + 4).map(Scalar))
            .chain((self.data..self.data + 3).map(Vector))
    }

    /// Each tracked source must have a unique reaching definition across all
    /// incoming paths. Branches need not be adjacent to the issue. The wave
    /// dispatcher executes them, including branches around the entire site.
    pub(in crate::lower) fn prove(g: &Graph, rows: &[RegisterAccess]) -> Result<(), &'static str> {
        let mut sites = g
            .nodes
            .iter()
            .enumerate()
            .filter(|(_, n)| n.inst.name().contains("STORE"));
        let Some((at, node)) = sites.next() else {
            return Err("FAST store site count");
        };
        if sites.next().is_some() {
            return Err("FAST store site count");
        }
        let site = Self::parse(&node.inst)?;
        let mut pred = vec![Vec::new(); rows.len()];
        for (k, n) in g.nodes.iter().enumerate() {
            for to in n.flow.successors() {
                if to <= k && to <= at {
                    return Err("FAST store cycle");
                }
                pred[to].push(k);
            }
        }
        let def = |end: usize, r: Register| -> Result<Option<usize>, &'static str> {
            let mut seen = vec![false; end + 1];
            let mut todo = vec![end];
            let mut found: Option<Option<usize>> = None;
            while let Some(k) = todo.pop() {
                if std::mem::replace(&mut seen[k], true) {
                    continue;
                }
                if k == 0 && found.replace(None).is_some_and(|old| old.is_some()) {
                    return Err("FAST store join");
                }
                for &p in &pred[k] {
                    if rows[p].write.contains(&r) {
                        if found.replace(Some(p)).is_some_and(|old| old != Some(p)) {
                            return Err("FAST store join");
                        }
                    } else {
                        todo.push(p);
                    }
                }
            }
            found.ok_or("FAST store predecessor")
        };
        let user = |end, r| {
            if !matches!(r, 0..=2 | 4..=105) || def(end, Scalar(r))?.is_some() {
                return Err("FAST store user origin");
            }
            Ok(())
        };
        let mask = def(at, Scalar(EXEC_LO))?.ok_or("FAST store mask")?;
        let cmp = &g.nodes[mask].inst;
        if cmp.name() != "V_CMPX_EQ_U32"
            || cmp.encoding().name != "ENC_VOPC"
            || cmp.field("SRC0") != Some(128)
            || cmp.field("VSRC1") != Some(5)
            || def(mask, Vector(5))?.is_some()
            || def(at, Scalar(EXEC_LO + 1))? != Some(mask)
        {
            return Err("FAST store v5 guard");
        }
        for v in [site.index, site.data, site.data + 1, site.data + 2] {
            let k = def(at, Vector(v))?.ok_or("FAST store user move")?;
            let i = &g.nodes[k].inst;
            if i.name() != "V_MOV_B32" || i.encoding().name != "ENC_VOP1" || i.raw[0] & 511 > 105 {
                return Err("FAST store user move");
            }
            user(k, i.raw[0] & 511)?;
            for r in [EXEC_LO, EXEC_LO + 1] {
                if def(k, Scalar(r))? != Some(mask) {
                    return Err("FAST store move mask");
                }
            }
        }
        let k = def(at, Scalar(site.desc))?.ok_or("FAST store descriptor")?;
        let i = &g.nodes[k].inst;
        if i.name() != "S_LOAD_DWORDX4"
            || i.field("SDATA") != Some(site.desc)
            || i.field("SOFFSET") != Some(125)
        {
            return Err("FAST store descriptor");
        }
        for r in site.desc + 1..site.desc + 4 {
            if def(at, Scalar(r))? != Some(k) {
                return Err("FAST store descriptor span");
            }
        }
        let root = 2 * i.field("SBASE").ok_or("FAST store table")?;
        user(k, root)?;
        user(k, root + 1)
    }
}

#[derive(Clone, Copy)]
pub(super) struct Log {
    pub(super) start: u32,
    pub(super) capacity: u32,
}

impl Log {
    pub(super) fn scratch(self, waves: u32) -> u32 {
        self.start + waves * 64 * SLOT
    }
    pub(super) fn words(self) -> u32 {
        1 + self.capacity * RECORD
    }

    fn slot(self, t: &mut Tx, id: u32) -> u32 {
        let offset = t.opk(op::I_MUL, id, SLOT);
        t.opk(op::I_ADD, offset, self.start)
    }

    /// After the group barrier, scratch is immutable. Count each occupied
    /// slot once before permitting any write to the publication buffer.
    pub(super) fn validate(self, t: &mut Tx, wave: Wave, faults: u32) {
        let count = t.var(0);
        let limit = t.cu(64 * wave.waves);
        each(t, limit, |t, id| {
            let slot = self.slot(t, id);
            let valid = load(t, wave, slot, 0);
            let used = t.nz(valid);
            let increment = t.bit(used);
            let n = t.ld(count);
            let next = t.op(op::I_ADD, n, increment);
            t.st(count, next);
        });
        let n = t.ld(count);
        let overflow = t.testk(op::U_GREATER_THAN, n, self.capacity);
        reject(t, faults, overflow, STORE_CAPACITY);
    }

    pub(super) fn publish(self, t: &mut Tx, wave: Wave, output: u32, base: u32) {
        let count = t.var(0);
        let limit = t.cu(64 * wave.waves);
        each(t, limit, |t, id| {
            let slot = self.slot(t, id);
            let valid = load(t, wave, slot, 0);
            let used = t.nz(valid);
            t.guarded(used, |t| {
                let n = t.ld(count);
                let offset = t.opk(op::I_MUL, n, RECORD);
                let dst = t.opk(op::I_ADD, offset, base + 1);
                for j in 0..RECORD {
                    let value = match j {
                        SLOT => t.opk(op::SHIFT_RIGHT_LOGICAL, id, 6),
                        10 => t.opk(op::BITWISE_AND, id, 63),
                        _ => load(t, wave, slot, j),
                    };
                    let word = t.opk(op::I_ADD, dst, j);
                    store(t, output, word, value);
                }
                let next = t.opk(op::I_ADD, n, 1);
                t.st(count, next);
            });
        });
        let word = t.cu(base);
        let n = t.ld(count);
        store(t, output, word, n);
    }
}

pub(super) fn emit(t: &mut Tx, wave: Wave, i: &Inst) -> Res<()> {
    let Some(log) = wave.log else {
        return unsupported(i, "FAST store log disabled");
    };
    let Ok(site) = Site::parse(i) else {
        return unsupported(i, "FAST store form");
    };
    let exec = t.sreg(EXEC_LO);
    t.lanes(exec, |t, lane| {
        let first = t.opk(op::I_MUL, wave.index, 64);
        let id = t.op(op::I_ADD, first, lane);
        let slot = log.slot(t, id);
        let words = [
            t.sreg(site.desc),
            t.sreg(site.desc + 1),
            t.sreg(site.desc + 2),
            t.sreg(site.desc + 3),
            t.vreg(site.index, lane),
            t.vreg(site.data, lane),
            t.vreg(site.data + 1, lane),
            t.vreg(site.data + 2, lane),
        ];
        for (j, value) in words.into_iter().enumerate() {
            let word = t.opk(op::I_ADD, slot, 1 + j as u32);
            wave.store(t, word, value);
        }
        let valid = t.cu(1);
        wave.store(t, slot, valid);
        Ok(())
    })
}
