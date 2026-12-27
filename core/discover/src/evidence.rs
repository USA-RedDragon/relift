//! Disqualify proofs after discovery. None of these unions may affect a
//! frame signature, widening counter, call summary or successor choice.
use crate::arch::Arch;
use crate::engine::{Fid, Site};
use crate::eval::Exit;
use crate::val::Val;
use relift_ir::{Flow, Next, Op};
use std::collections::{BTreeMap, BTreeSet, HashMap, VecDeque};

pub const RAM: u8 = 1;
pub const STACK: u8 = 2;

/// Mutable-memory hazards at sites reached in earlier table-bound rounds.
#[derive(Default)]
pub struct Risks(BTreeMap<u64, u8>);

#[derive(Default)]
struct Transfer {
    edges: BTreeSet<u64>,
    loads: BTreeMap<usize, u8>,
    folded: BTreeSet<u32>,
    computed: bool,
    moved: bool,
}

#[derive(Default)]
pub struct Evidence {
    nodes: HashMap<u64, Transfer>,
    returns: BTreeSet<(Fid, u64)>,
    continuations: HashMap<Fid, BTreeSet<u64>>,
    original: BTreeMap<u64, Option<Site>>,
}

impl Evidence {
    pub fn load(&mut self, pc: u64, index: usize, source: u8) {
        *self
            .nodes
            .entry(pc)
            .or_default()
            .loads
            .entry(index)
            .or_default() |= source;
    }
    pub fn observe(&mut self, pc: u64, next: Next, exit: &Exit) {
        let node = self.nodes.entry(pc).or_default();
        match exit {
            Exit::To(t) => {
                node.edges.insert(*t);
                if !matches!(next, Next::Const(_)) {
                    node.folded.insert(*t as u32);
                }
            }
            Exit::Select { taken, not_taken } => node.edges.extend([*taken, *not_taken]),
            Exit::Dyn(v) => node.computed |= !matches!(v, Val::Ret(_) | Val::Arg(..)),
        }
    }
    pub fn returned(&mut self, fid: Fid, pc: u64) {
        self.returns.insert((fid, pc));
    }
    pub fn resume(&mut self, fid: Fid, site: u64, to: u64, moved: bool) {
        self.continuations.entry(fid).or_default().insert(to);
        let node = self.nodes.entry(site).or_default();
        node.edges.insert(to);
        node.moved |= moved;
    }
    pub fn restore(&mut self, sites: &mut BTreeMap<u64, Site>) {
        for (pc, original) in std::mem::take(&mut self.original) {
            if let Some(s) = original {
                sites.insert(pc, s);
            } else {
                sites.remove(&pc);
            }
        }
    }
    pub fn report(&mut self, arch: &dyn Arch, sites: &mut BTreeMap<u64, Site>, prior: &mut Risks) {
        for (&pc, site) in sites.iter_mut() {
            if site.how.contains("unknown")
                && let Some(node) = self.nodes.get(&pc)
                && !node.folded.is_empty()
            {
                self.original
                    .entry(pc)
                    .or_insert_with(|| Some(site.clone()));
                site.targets.extend(node.folded.iter().copied());
                site.proven.clear();
            }
        }
        if arch.isolated_ram() {
            return;
        }
        for (fid, pc) in &self.returns {
            if let Some(to) = self.continuations.get(fid) {
                self.nodes.entry(*pc).or_default().edges.extend(to);
            }
        }
        for (pc, s) in sites.iter() {
            self.nodes
                .entry(*pc)
                .or_default()
                .edges
                .extend(s.targets.iter().copied().map(u64::from));
        }
        let slots = arch.entry().len();
        let mut queue = VecDeque::new();
        let mut incoming = HashMap::new();
        let mut hazards = BTreeMap::new();
        for (&pc, node) in &self.nodes {
            if !node.loads.is_empty() || node.moved || prior.0.contains_key(&pc) {
                queue.push_back(pc);
                incoming.insert(pc, (true, vec![0u8; slots + 1]));
            }
        }
        let mut values = Vec::new();
        while let Some(pc) = queue.pop_front() {
            let Some(node) = self.nodes.get(&pc) else {
                continue;
            };
            let Some(ins) = arch.lift(pc) else {
                continue;
            };
            let Some((queued, input)) = incoming.get_mut(&pc) else {
                continue;
            };
            *queued = false;
            let mut out = input.clone();
            values.clear();
            for (index, inst) in ins.block.insts.iter().enumerate() {
                let src = match &inst.op {
                    Op::Get(r) => input[r.index()],
                    Op::Set(r, x) => {
                        out[r.index()] = values[x.index()];
                        0
                    }
                    Op::Un(_, x)
                    | Op::Ext(_, x)
                    | Op::Extract(x, _)
                    | Op::Load { addr: x, .. }
                    | Op::IoLoad { addr: x, .. } => values[x.index()],
                    Op::Bin(_, x, y) | Op::Cmp(_, x, y) | Op::Concat(x, y) => {
                        values[x.index()] | values[y.index()]
                    }
                    op => op.operands().iter().fold(0, |s, x| s | values[x.index()]),
                };
                values.push(src | node.loads.get(&index).copied().unwrap_or_default());
            }
            let mut source = prior.0.get(&pc).copied().unwrap_or_default();
            if node.moved {
                source |= STACK;
            }
            match ins.block.exit.next {
                Next::Dynamic(x) if node.computed || !node.folded.is_empty() => {
                    source |= values[x.index()];
                    if sites.get(&pc).is_some_and(|s| s.how.contains("bounded")) {
                        source |= input[slots];
                    }
                }
                Next::Select { cond, .. } => {
                    out[slots] |= values[cond.index()];
                    if !node.folded.is_empty() {
                        source |= values[cond.index()];
                    }
                }
                _ => {}
            }
            if source != 0 && (sites.contains_key(&pc) || !node.folded.is_empty()) {
                *hazards.entry(pc).or_insert(0u8) |= source;
            }
            if out.iter().all(|s| *s == 0) {
                continue;
            }
            for &to in &node.edges {
                let (queued, state) = incoming
                    .entry(to)
                    .or_insert_with(|| (false, vec![0u8; slots + 1]));
                let mut changed = false;
                for (old, add) in state.iter_mut().zip(&out) {
                    changed |= *old & add != *add;
                    *old |= add;
                }
                if changed && !*queued {
                    *queued = true;
                    queue.push_back(to);
                }
            }
        }
        for (pc, source) in hazards {
            let Some(ins) = arch.lift(pc) else {
                continue;
            };
            let node = &self.nodes[&pc];
            prior.0.insert(pc, source);
            self.original
                .entry(pc)
                .or_insert_with(|| sites.get(&pc).cloned());
            let site = sites.entry(pc).or_insert_with(|| Site {
                kind: if matches!(ins.block.exit.flow, Flow::Call { .. }) {
                    "call"
                } else {
                    "jump"
                },
                targets: node.folded.clone(),
                ..Site::default()
            });

            site.proven.clear();
            site.how.remove("bounded");
            if source & RAM != 0 {
                site.how.insert("volatile-ram".into());
            }
            if source & STACK != 0 {
                site.how.insert("volatile-stack".into());
            }
        }
    }
}
