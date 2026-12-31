use super::{CheckedRead, CheckedSite, Graph, Options, Origins, Res, build, scalar, stop};
use crate::lower::QuadTexture;
use std::collections::{BTreeMap, BTreeSet};

mod parked;
#[cfg(test)]
mod parked_tests;

const SCC: u32 = 128;
const MAX_ROWS: usize = 512;
const MAX_DEPTH: usize = 32;
const LAUNCH: u32 = 0;
const ANSWER: u32 = 1;
const LITERAL: u32 = 2;
const OP: u32 = 3;

impl CheckedSite {
    /// Private draw as for lower_roots. The second result is an immutable
    /// rl_ps_batch_math table bound to this input and SPIR-V. Never use it
    /// with a different launch or retry across a change in backing authority.
    pub fn lower_math(words: &[u32], options: &Options) -> Res<(Vec<u32>, Vec<u32>)> {
        let mut plan = Plan::default();
        let (module, _, _) = build(
            words,
            options,
            super::super::Directory::Absent,
            true,
            None,
            Some(&mut plan),
        )?;
        let table = plan.finish(words, options, &module)?;
        Ok((module, table))
    }
}

#[derive(Default)]
pub(in super::super::super) struct Plan {
    sites: Vec<[u32; 6]>,
    rows: Vec<[u32; 2]>,
    ids: BTreeMap<[u32; 2], Word>,
}

impl Plan {
    fn producers(&self, args: [u32; 5]) -> Vec<u32> {
        let mut stack = args.to_vec();
        let mut seen = [false; MAX_ROWS + 1];
        let mut sources = Vec::new();
        while let Some(id) = stack.pop() {
            if id == 0 || std::mem::replace(&mut seen[id as usize], true) {
                continue;
            }
            let [a, b] = self.rows[id as usize - 1];
            match a & 65535 {
                ANSWER => sources.push((b & 65535) + 1),
                LAUNCH | LITERAL => (),
                _ => stack.extend([a >> 16, b & 65535, b >> 16]),
            }
        }
        sources
    }

    pub(in super::super::super) fn finish(
        self,
        words: &[u32],
        options: &Options,
        module: &[u32],
    ) -> Res<Vec<u32>> {
        let size = |len| u32::try_from(len).map_err(|_| stop("checked math module size"));
        let mut table = vec![
            1,
            options.user_sgprs,
            size(self.sites.len())?,
            size(self.rows.len())?,
            size(words.len())?,
            size(module.len())?,
        ];
        table.extend(self.sites.into_iter().flatten());
        table.extend(self.rows.into_iter().flatten());
        let hash = table
            .iter()
            .chain(words)
            .chain(module)
            .flat_map(|w| w.to_le_bytes())
            .fold(0xcbf2_9ce4_8422_2325u64, |h, b| {
                (h ^ u64::from(b)).wrapping_mul(0x100_0000_01b3)
            });
        table.extend([hash as u32, (hash >> 32) as u32]);
        Ok(table)
    }

    fn intern(&mut self, row: [u32; 2], depth: usize) -> Res<Word> {
        if depth > MAX_DEPTH {
            return Err(stop("checked math depth"));
        }
        if let Some(&word) = self.ids.get(&row) {
            return Ok(word);
        }
        if self.rows.len() >= MAX_ROWS {
            return Err(stop("checked math row limit"));
        }
        self.rows.push(row);
        let word = Word {
            id: self.rows.len() as u32,
            depth,
        };
        self.ids.insert(row, word);
        Ok(word)
    }
}

#[derive(Clone, Copy, Default)]
struct Word {
    id: u32,
    depth: usize,
}

type Key = (usize, u32);

#[derive(Clone, Copy)]
enum Input {
    Known(Word),
    Read(Key),
}

struct Definition {
    op: Option<u32>,
    inputs: Vec<Input>,
}

impl Definition {
    fn copy(input: Input) -> Self {
        Self {
            op: None,
            inputs: vec![input],
        }
    }
}

struct Trace<'a> {
    graph: &'a Graph,
    origins: &'a Origins<'a>,
    plan: &'a mut Plan,
    memo: BTreeMap<Key, Word>,
    flags: Vec<bool>,
    budget: usize,
}

impl Trace<'_> {
    fn input(&mut self, p: usize, reg: u32) -> Res<Input> {
        let i = &self.graph.nodes[p].inst;
        if reg < 108 {
            return Ok(Input::Read((p, reg)));
        }
        let value = match reg {
            126 | 127 | 251..=254 => return Err(stop("checked math wave source")),
            255 if i.words() == 2 => i.raw[1],
            _ => {
                QuadTexture::inline_guard(reg).ok_or_else(|| stop("checked math special source"))?
            }
        };
        Ok(Input::Known(self.plan.intern([LITERAL, value], 0)?))
    }

    fn literal(&mut self, value: u32) -> Res<Input> {
        Ok(Input::Known(self.plan.intern([LITERAL, value], 0)?))
    }

    fn half(&mut self, p: usize, reg: u32, part: u32) -> Res<Input> {
        match reg {
            0..=106 if reg.is_multiple_of(2) => self.input(p, reg + part),
            128..=208 | 255 if part == 0 => self.input(p, reg),
            128..=192 | 255 => self.literal(0),
            193..=208 => self.literal(u32::MAX),
            126 | 127 | 251..=254 => Err(stop("checked math wave pair")),
            _ => Err(stop("checked math pair source")),
        }
    }

    fn writer(&mut self, p: usize, reg: u32) -> Res<Definition> {
        let i = self.graph.nodes[p].inst;
        let name = i.name();
        if let Some((site, dst)) = self.origins.proof.reads[p] {
            if reg < dst || reg >= dst + self.origins.proof.sites[site as usize].words {
                return Err(stop("checked math partial load"));
            }
            let word = self.plan.intern([ANSWER, site | ((reg - dst) << 16)], 0)?;
            return Ok(Definition::copy(Input::Known(word)));
        }
        if name == "V_READLANE_B32" {
            return self.parked_read(p, reg);
        }
        if name.starts_with("V_")
            || name.contains("EXEC")
            || name.contains("WQM")
            || name.contains("QUADMASK")
        {
            return Err(stop(&format!("checked math wave writer {name}")));
        }
        if name.starts_with("S_CSELECT") || name.starts_with("S_CMOV") {
            return Err(stop("checked math select"));
        }
        let data = scalar::decode(&i)
            .ok_or_else(|| stop(&format!("checked math unknown writer {name}")))?;
        if reg == SCC {
            if !matches!(name, "S_ADD_U32" | "S_ADDC_U32") {
                return Err(stop("checked math carry source"));
            }
        } else if data.writes & (1u128 << reg) == 0 {
            return Err(stop("checked math partial writer"));
        }
        let dst = i
            .field("SDST")
            .ok_or_else(|| stop("checked math destination"))?;
        let imm = i.raw[0] as i16 as i32 as u32;
        let src = |field| {
            i.field(field)
                .ok_or_else(|| stop("checked math operand shape"))
        };
        let output = if reg == SCC {
            1
        } else if reg == dst {
            0
        } else {
            2
        };
        match name {
            "S_MOV_B32" => return Ok(Definition::copy(self.input(p, src("SSRC0")?)?)),
            "S_MOVK_I32" => return Ok(Definition::copy(self.literal(imm)?)),
            "S_MOV_B64" => return Ok(Definition::copy(self.half(p, src("SSRC0")?, reg - dst)?)),
            _ => (),
        }
        let index = CheckedSite::MATH_OPS
            .iter()
            .position(|&op| op == (name, output))
            .ok_or_else(|| stop(&format!("checked math unsupported {name}")))?;
        let mut inputs = match name {
            "S_ADDK_I32" | "S_MULK_I32" => vec![self.input(p, dst)?, self.literal(imm)?],
            "S_FF1_I32_B32" => vec![self.input(p, src("SSRC0")?)?],
            "S_BITSET0_B32" => vec![self.input(p, src("SSRC0")?)?, self.input(p, dst)?],
            "S_LSHL_B64" => {
                let pair = src("SSRC0")?;
                vec![
                    self.half(p, pair, 0)?,
                    self.half(p, pair, 1)?,
                    self.input(p, src("SSRC1")?)?,
                ]
            }
            _ => {
                let a = self.input(p, src("SSRC0")?)?;
                let b = self.input(p, src("SSRC1")?)?;
                if name == "S_BFE_U32"
                    && !matches!(b,Input::Known(w) if self.plan.rows[w.id as usize-1][1] & (1<<22)==0)
                {
                    return Err(stop("checked math bitfield width"));
                }
                vec![a, b]
            }
        };
        if data.needs_scc {
            inputs.push(Input::Read((p, SCC)));
        }
        Ok(Definition {
            op: Some(OP + index as u32),
            inputs,
        })
    }

    fn definitions(&mut self, (n, reg): Key) -> Res<Vec<Definition>> {
        if reg == parked::SLOT {
            return self.parked_writes(n);
        }
        if reg != SCC && reg >= 108 {
            return Err(stop("checked math special source"));
        }
        let mut seen = BTreeSet::new();
        let mut stack = vec![n];
        let mut defs = Vec::new();
        while let Some(k) = stack.pop() {
            if !seen.insert(k) {
                continue;
            }
            self.budget = self
                .budget
                .checked_sub(1)
                .ok_or_else(|| stop("checked math proof budget"))?;
            if k == 0 {
                if reg >= self.origins.users {
                    return Err(stop("checked math unavailable"));
                }
                let word = self.plan.intern([LAUNCH, reg], 0)?;
                defs.push(Definition::copy(Input::Known(word)));
            }
            for &p in &self.origins.incoming[k] {
                let writes = if reg == SCC {
                    self.flags[p]
                } else {
                    self.origins.writes[p] & (1u128 << reg) != 0
                };
                if !writes {
                    stack.push(p);
                } else if p >= n {
                    return Err(stop("checked math recurrence"));
                } else {
                    defs.push(self.writer(p, reg)?);
                }
            }
        }
        Ok(defs)
    }

    fn combine(&mut self, reg: u32, defs: Vec<Definition>) -> Res<Word> {
        let mut unique = None;
        for def in defs {
            let mut args = [Word::default(); 3];
            for (slot, src) in args.iter_mut().zip(def.inputs) {
                *slot = match src {
                    Input::Read(key) => self.memo[&key],
                    Input::Known(w) => w,
                };
            }
            let [a, b, c] = args;
            let word = if let Some(op) = def.op {
                self.plan.intern(
                    [op | (a.id << 16), b.id | (c.id << 16)],
                    1 + a.depth.max(b.depth).max(c.depth),
                )?
            } else {
                a
            };
            if unique.replace(word).is_some_and(|old| old.id != word.id) {
                return Err(stop(if reg == parked::SLOT {
                    "checked math lane join"
                } else {
                    "checked math join"
                }));
            }
        }
        unique.ok_or_else(|| stop("checked math unreachable"))
    }

    fn word(&mut self, n: usize, reg: u32) -> Res<Word> {
        let mut stack = vec![((n, reg), None, 0)];
        while let Some((key, ready, level)) = stack.pop() {
            if self.memo.contains_key(&key) {
                continue;
            }
            if let Some(defs) = ready {
                let word = self.combine(key.1, defs)?;
                self.memo.insert(key, word);
                continue;
            }
            if level > MAX_DEPTH {
                return Err(stop("checked math depth"));
            }
            let defs = self.definitions(key)?;
            let deps = defs
                .iter()
                .flat_map(|def| &def.inputs)
                .filter_map(|src| match src {
                    Input::Read(k) => Some((*k, None, level + 1)),
                    Input::Known(_) => None,
                })
                .collect::<Vec<_>>();
            stack.push((key, Some(defs), level));
            stack.extend(deps);
        }
        Ok(self.memo[&(n, reg)])
    }
}

type Recipes = (Vec<CheckedRead>, Vec<Vec<u32>>);

pub(super) fn prove(graph: &Graph, origins: &Origins<'_>, plan: &mut Plan) -> Res<Recipes> {
    if origins.users > 32 {
        return Err(stop("checked math launch count"));
    }
    let flags = graph
        .nodes
        .iter()
        .map(|node| {
            let i = &node.inst;
            scalar::decode(i).map_or_else(
                || {
                    i.name().starts_with("S_")
                        && i.encoding().name != "ENC_SMEM"
                        && !matches!(
                            i.name(),
                            "S_NOP" | "S_WAITCNT" | "S_BRANCH" | "S_INST_PREFETCH" | "S_CLAUSE"
                        )
                        && !i.name().starts_with("S_CBRANCH_")
                },
                |data| data.sets_scc,
            )
        })
        .collect();
    let mut trace = Trace {
        graph,
        origins,
        plan,
        flags,
        memo: BTreeMap::new(),
        budget: 1 << 20,
    };
    let mut reads = Vec::new();
    let mut dependencies = Vec::new();
    for (n, &read) in origins.proof.reads.iter().enumerate() {
        let Some((index, _)) = read else { continue };
        let i = &graph.nodes[n].inst;
        let site = origins.proof.sites[index as usize];
        let buffer = i.name().starts_with("S_BUFFER_");
        let reg = i.raw[1] >> 25;
        let offset_register = (reg != 125).then_some(reg);
        let mut args = [0; 5];
        for (j, id) in args.iter_mut().enumerate() {
            let r = match j {
                4 => offset_register,
                2 | 3 if !buffer => None,
                _ => Some(site.root + j as u32),
            };
            if let Some(r) = r {
                let word = trace.word(n, r)?;
                *id = word.id;
            }
        }
        trace.plan.sites.push([
            site.root | (u32::from(buffer) << 16),
            site.offset,
            site.words,
            args[0] | (args[1] << 16),
            args[2] | (args[3] << 16),
            args[4],
        ]);
        dependencies.push(trace.plan.producers(args));
        reads.push(CheckedRead {
            site,
            buffer,
            source: None,
            offset_register,
            delta: None,
        });
    }
    Ok((reads, dependencies))
}
