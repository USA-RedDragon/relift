use super::op;
use std::collections::{HashMap, HashSet};

const UNDEF: u16 = 1;
const TYPE_POINTER: u16 = 32;
const EXT_INST: u16 = 12;
const FUNCTION_END: u16 = 56;
const VARIABLE: u16 = 59;
const STORE: u16 = 62;
const VECTOR_SHUFFLE: u16 = 79;
const COMPOSITE_EXTRACT: u16 = 81;
const COMPOSITE_INSERT: u16 = 82;
const PHI: u16 = 245;
const STORAGE_FUNCTION: u32 = 7;

fn known(o: u16) -> bool {
    matches!(
        o,
        1 | 12
            | 54..=57
            | 59..=62
            | 65
            | 67
            | 77..=82
            | 84
            | 86..=107
            | 109..=136
            | 137..=232
            | 234..=242
            | 245..=255
            | 333..=366
            | 4416
            | 4427
            | 5056
            | 5294
            | 5295
            | 5380
            | 5381
    )
}

fn literal(words: &[u32], o: u16, k: usize) -> bool {
    match o {
        op::FUNCTION | VARIABLE => k == 3,
        EXT_INST => k == 4,
        op::LOAD | STORE => {
            let mask = if o == op::LOAD { 4 } else { 3 };
            k == mask || (k == mask + 1 && words[mask] & 2 != 0)
        }
        COMPOSITE_EXTRACT => k >= 4,
        COMPOSITE_INSERT | VECTOR_SHUFFLE => k >= 5,
        87 | 88 | 91 | 92 | 95 | 98 => k == 5,
        89 | 90 | 93 | 94 | 96 | 97 => k == 6,
        99 => k == 4,
        op::LOOP_MERGE => k >= 3,
        op::SELECTION_MERGE => k >= 2,
        op::BRANCH_CONDITIONAL => k >= 4,
        op::SWITCH => k >= 3 && k % 2 == 1,
        342 | 349..=364 => k == 4,
        _ => false,
    }
}

#[derive(Clone, Copy)]
struct Inst {
    at: usize,
    len: usize,
}

impl Inst {
    fn op(self, w: &[u32]) -> u16 {
        (w[self.at] & 0xffff) as u16
    }
}

pub(crate) fn promote(words: &mut Vec<u32>) {
    let mut bound = words[3];
    let mut insts = Vec::new();
    let mut k = 5;
    while k < words.len() {
        let len = ((words[k] >> 16) as usize).max(1);
        insts.push(Inst { at: k, len });
        k += len;
    }
    let value_types: HashSet<_> = insts
        .iter()
        .filter(|i| matches!(i.op(words), 20..=23))
        .map(|i| words[i.at + 1])
        .collect();
    let mut pointee = HashMap::new();
    for i in &insts {
        if i.op(words) == TYPE_POINTER
            && words[i.at + 2] == STORAGE_FUNCTION
            && value_types.contains(&words[i.at + 3])
        {
            pointee.insert(words[i.at + 1], words[i.at + 3]);
        }
    }
    let Some(first_fn) = insts.iter().position(|i| i.op(words) == op::FUNCTION) else {
        return;
    };
    let protected: HashSet<u32> = insts[..first_fn]
        .iter()
        .filter(|i| matches!(i.op(words), 5 | 71 | 332))
        .map(|i| words[i.at + 1])
        .collect();
    let mut out: Vec<u32> = words[..insts[first_fn].at].to_vec();
    let mut undefs: HashMap<u32, u32> = HashMap::new();
    let mut bodies = Vec::new();
    let mut f = first_fn;
    while f < insts.len() {
        let end = (f..insts.len())
            .find(|&j| insts[j].op(words) == FUNCTION_END)
            .unwrap_or(insts.len() - 1);
        let body = function(
            words,
            &insts[f..=end],
            &pointee,
            &protected,
            &mut bound,
            &mut undefs,
        );
        bodies.push(body);
        f = end + 1;
    }
    let mut ud: Vec<(u32, u32)> = undefs.into_iter().collect();
    ud.sort_unstable();
    for (ty, id) in ud {
        out.extend([(3 << 16) | u32::from(UNDEF), ty, id]);
    }
    for b in bodies {
        out.extend(b);
    }
    out[3] = bound;
    *words = out;
}

struct Block {
    label: u32,
    insts: std::ops::Range<usize>,
    succ: Vec<usize>,
}

fn function(
    w: &[u32],
    insts: &[Inst],
    pointee: &HashMap<u32, u32>,
    protected: &HashSet<u32>,
    bound: &mut u32,
    undefs: &mut HashMap<u32, u32>,
) -> Vec<u32> {
    let unchanged = || {
        insts
            .iter()
            .flat_map(|i| w[i.at..i.at + i.len].iter().copied())
            .collect()
    };
    if insts.iter().any(|i| !known(i.op(w))) {
        return unchanged();
    }
    let mut blocks: Vec<Block> = Vec::new();
    let mut index = HashMap::new();
    for (j, i) in insts.iter().enumerate() {
        if i.op(w) == op::LABEL {
            index.insert(w[i.at + 1], blocks.len());
            blocks.push(Block {
                label: w[i.at + 1],
                insts: j + 1..j + 1,
                succ: Vec::new(),
            });
        } else if let Some(b) = blocks.last_mut() {
            b.insts.end = j + 1;
        }
    }
    if blocks.is_empty() {
        return unchanged();
    }
    for blk in &mut blocks {
        let Some(&t) = blk.insts.clone().last().map(|j| &insts[j]) else {
            continue;
        };
        let words = &w[t.at..t.at + t.len];
        let targets: Vec<u32> = match t.op(w) {
            op::BRANCH => vec![words[1]],
            op::BRANCH_CONDITIONAL => vec![words[2], words[3]],
            op::SWITCH => std::iter::once(words[2])
                .chain(words[3..].iter().skip(1).step_by(2).copied())
                .collect(),
            _ => Vec::new(),
        };
        let mut s: Vec<usize> = targets
            .iter()
            .filter_map(|l| index.get(l).copied())
            .collect();
        s.sort_unstable();
        s.dedup();
        blk.succ = s;
    }
    let n = blocks.len();
    let mut vars: HashMap<u32, u32> = HashMap::new();
    for i in insts {
        if i.op(w) == VARIABLE
            && w[i.at + 3] == STORAGE_FUNCTION
            && i.len == 4
            && !protected.contains(&w[i.at + 2])
            && let Some(&t) = pointee.get(&w[i.at + 1])
        {
            vars.insert(w[i.at + 2], t);
        }
    }
    for i in insts {
        let o = i.op(w);
        let words = &w[i.at..i.at + i.len];
        if o == op::LOAD && protected.contains(&w[i.at + 2]) {
            vars.remove(&w[i.at + 3]);
        }
        for k in 1..i.len {
            let id = w[i.at + k];
            if !vars.contains_key(&id) || literal(words, o, k) {
                continue;
            }
            let ok = match o {
                op::LOAD => k == 3 && i.len == 4,
                STORE => k == 1 && i.len == 3,
                VARIABLE => k == 2,
                _ => false,
            };
            if !ok {
                vars.remove(&id);
            }
        }
    }
    if vars.is_empty() {
        return unchanged();
    }
    let mut var_ids: Vec<u32> = vars.keys().copied().collect();
    var_ids.sort_unstable();
    let slot: HashMap<u32, usize> = var_ids.iter().enumerate().map(|(k, v)| (*v, k)).collect();
    let nv = var_ids.len();
    let words_per = nv.div_ceil(64);
    let mut uses = vec![0u64; n * words_per];
    let mut defs = vec![0u64; n * words_per];
    for (b, blk) in blocks.iter().enumerate() {
        for j in blk.insts.clone() {
            let i = insts[j];
            match i.op(w) {
                op::LOAD => {
                    if let Some(&s) = slot.get(&w[i.at + 3]) {
                        let bit = 1 << (s % 64);
                        if defs[b * words_per + s / 64] & bit == 0 {
                            uses[b * words_per + s / 64] |= bit;
                        }
                    }
                }
                STORE => {
                    if let Some(&s) = slot.get(&w[i.at + 1]) {
                        defs[b * words_per + s / 64] |= 1 << (s % 64);
                    }
                }
                _ => {}
            }
        }
    }
    let mut live_in = uses.clone();
    let mut changed = true;
    while changed {
        changed = false;
        for b in (0..n).rev() {
            for x in 0..words_per {
                let mut out = 0;
                for &s in &blocks[b].succ {
                    out |= live_in[s * words_per + x];
                }
                let v = uses[b * words_per + x] | (out & !defs[b * words_per + x]);
                if v != live_in[b * words_per + x] {
                    live_in[b * words_per + x] = v;
                    changed = true;
                }
            }
        }
    }
    let mut preds = vec![Vec::new(); n];
    for (b, blk) in blocks.iter().enumerate() {
        for &s in &blk.succ {
            preds[s].push(b);
        }
    }
    if preds.iter().any(|p| p.len() > 32_766) {
        return unchanged();
    }
    let idom = dominators(&blocks, &preds);
    let reachable: Vec<bool> = (0..n).map(|b| b == 0 || idom[b].is_some()).collect();
    let df = frontiers(&preds, &idom, &reachable);
    let mut phis: Vec<Vec<usize>> = vec![Vec::new(); n];
    for s in 0..nv {
        let (x, bit) = (s / 64, 1u64 << (s % 64));
        let mut has = vec![false; n];
        let mut work: Vec<usize> = (0..n)
            .filter(|&b| reachable[b] && defs[b * words_per + x] & bit != 0)
            .collect();
        let mut queued = vec![false; n];
        for &b in &work {
            queued[b] = true;
        }
        while let Some(b) = work.pop() {
            for &d in &df[b] {
                if !has[d] && live_in[d * words_per + x] & bit != 0 {
                    has[d] = true;
                    phis[d].push(s);
                    if !queued[d] {
                        queued[d] = true;
                        work.push(d);
                    }
                }
            }
        }
    }
    let mut next_id = || {
        let id = *bound;
        *bound += 1;
        id
    };
    let mut phi_ids: Vec<Vec<(usize, u32)>> = vec![Vec::new(); n];
    for b in 0..n {
        for &s in &phis[b] {
            phi_ids[b].push((s, next_id()));
        }
    }
    let mut undef_of =
        |ty: u32, undefs: &mut HashMap<u32, u32>| *undefs.entry(ty).or_insert_with(&mut next_id);
    let mut phi_args: HashMap<u32, Vec<(u32, u32)>> = HashMap::new();
    let mut subst: HashMap<u32, u32> = HashMap::new();
    let mut dropped: HashSet<usize> = HashSet::new();
    let mut children = vec![Vec::new(); n];
    for (b, d) in idom.iter().enumerate().skip(1) {
        if let Some(d) = *d {
            children[d].push(b);
        }
    }
    let types: Vec<u32> = var_ids.iter().map(|v| vars[v]).collect();
    let mut cur: Vec<u32> = types.iter().map(|&t| undef_of(t, undefs)).collect();
    let resolve = |subst: &HashMap<u32, u32>, mut v: u32| {
        while let Some(&x) = subst.get(&v) {
            v = x;
        }
        v
    };
    enum Step {
        Enter(usize),
        Restore(Vec<u32>),
    }
    let mut stack = vec![Step::Enter(0)];
    while let Some(step) = stack.pop() {
        let b = match step {
            Step::Restore(v) => {
                cur = v;
                continue;
            }
            Step::Enter(b) => b,
        };
        stack.push(Step::Restore(cur.clone()));
        for &(s, id) in &phi_ids[b] {
            cur[s] = id;
        }
        for j in blocks[b].insts.clone() {
            let i = insts[j];
            match i.op(w) {
                op::LOAD => {
                    if let Some(&s) = slot.get(&w[i.at + 3]) {
                        subst.insert(w[i.at + 2], cur[s]);
                        dropped.insert(j);
                    }
                }
                STORE => {
                    if let Some(&s) = slot.get(&w[i.at + 1]) {
                        cur[s] = resolve(&subst, w[i.at + 2]);
                        dropped.insert(j);
                    }
                }
                _ => {}
            }
        }
        for &t in &blocks[b].succ {
            for &(s, id) in &phi_ids[t] {
                phi_args
                    .entry(id)
                    .or_default()
                    .push((cur[s], blocks[b].label));
            }
        }
        for &c in children[b].iter().rev() {
            stack.push(Step::Enter(c));
        }
    }
    for b in 0..n {
        if reachable[b] {
            continue;
        }
        for j in blocks[b].insts.clone() {
            let i = insts[j];
            match i.op(w) {
                op::LOAD => {
                    if let Some(&s) = slot.get(&w[i.at + 3]) {
                        let u = undef_of(types[s], undefs);
                        subst.insert(w[i.at + 2], u);
                        dropped.insert(j);
                    }
                }
                STORE if slot.contains_key(&w[i.at + 1]) => {
                    dropped.insert(j);
                }
                _ => {}
            }
        }
        for &t in &blocks[b].succ {
            for &(s, id) in &phi_ids[t] {
                let u = undef_of(types[s], undefs);
                phi_args.entry(id).or_default().push((u, blocks[b].label));
            }
        }
    }
    let mut trivial = true;
    let mut live_phis: HashSet<u32> = phi_ids.iter().flatten().map(|p| p.1).collect();
    while trivial {
        trivial = false;
        for ids in &phi_ids {
            for &(_, id) in ids {
                if !live_phis.contains(&id) {
                    continue;
                }
                let args = &phi_args[&id];
                let mut only = None;
                let mut same = true;
                for &(v, _) in args {
                    let v = resolve(&subst, v);
                    if v == id {
                        continue;
                    }
                    match only {
                        None => only = Some(v),
                        Some(o) if o == v => {}
                        Some(_) => same = false,
                    }
                }
                if same && let Some(v) = only {
                    subst.insert(id, v);
                    live_phis.remove(&id);
                    trivial = true;
                }
            }
        }
    }
    let mut out = Vec::with_capacity(insts.iter().map(|i| i.len).sum());
    let label_block: HashMap<usize, usize> = blocks
        .iter()
        .enumerate()
        .map(|(b, blk)| (blk.insts.start - 1, b))
        .collect();
    for (j, i) in insts.iter().enumerate() {
        let o = i.op(w);
        if dropped.contains(&j) || (o == VARIABLE && vars.contains_key(&w[i.at + 2])) {
            continue;
        }
        let at = out.len();
        let words = &w[i.at..i.at + i.len];
        out.extend_from_slice(words);
        for k in 1..i.len {
            if !literal(words, o, k) {
                out[at + k] = resolve(&subst, out[at + k]);
            }
        }
        if let Some(&b) = label_block.get(&j) {
            for &(s, id) in &phi_ids[b] {
                if !live_phis.contains(&id) {
                    continue;
                }
                let args = &phi_args[&id];
                out.push(((3 + 2 * args.len() as u32) << 16) | u32::from(PHI));
                out.push(types[s]);
                out.push(id);
                for &(v, l) in args {
                    out.push(resolve(&subst, v));
                    out.push(l);
                }
            }
        }
    }
    out
}

fn dominators(blocks: &[Block], preds: &[Vec<usize>]) -> Vec<Option<usize>> {
    let n = blocks.len();
    let mut order = Vec::with_capacity(n);
    let mut seen = vec![false; n];
    let mut stack = vec![(0usize, 0usize)];
    seen[0] = true;
    while let Some(&mut (b, ref mut k)) = stack.last_mut() {
        if *k < blocks[b].succ.len() {
            let s = blocks[b].succ[*k];
            *k += 1;
            if !seen[s] {
                seen[s] = true;
                stack.push((s, 0));
            }
        } else {
            order.push(b);
            stack.pop();
        }
    }
    order.reverse();
    let mut rpo = vec![usize::MAX; n];
    for (k, &b) in order.iter().enumerate() {
        rpo[b] = k;
    }
    let mut idom: Vec<Option<usize>> = vec![None; n];
    idom[0] = Some(0);
    let mut changed = true;
    while changed {
        changed = false;
        for &b in order.iter().skip(1) {
            let mut new: Option<usize> = None;
            for &p in &preds[b] {
                if idom[p].is_none() {
                    continue;
                }
                new = Some(match new {
                    None => p,
                    Some(mut a) => {
                        let mut c = p;
                        while a != c {
                            while rpo[a] > rpo[c] {
                                a = idom[a].unwrap_or(0);
                            }
                            while rpo[c] > rpo[a] {
                                c = idom[c].unwrap_or(0);
                            }
                        }
                        a
                    }
                });
            }
            if new.is_some() && idom[b] != new {
                idom[b] = new;
                changed = true;
            }
        }
    }
    idom[0] = None;
    idom
}

fn frontiers(preds: &[Vec<usize>], idom: &[Option<usize>], reachable: &[bool]) -> Vec<Vec<usize>> {
    let n = preds.len();
    let mut df = vec![Vec::new(); n];
    for b in 0..n {
        let rp: Vec<usize> = preds[b].iter().copied().filter(|&p| reachable[p]).collect();
        if !reachable[b] || rp.len() < 2 {
            continue;
        }
        for p in rp {
            let mut r = Some(p);
            while let Some(x) = r {
                if Some(x) == idom[b] {
                    break;
                }
                if !df[x].contains(&b) {
                    df[x].push(b);
                }
                r = idom[x];
            }
        }
    }
    df
}
