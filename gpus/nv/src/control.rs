use std::collections::HashMap;

/// Immediate dominators of a graph given by successor lists, by Cooper,
/// Harvey and Kennedy's iteration; `None` for nodes `entry` cannot reach.
pub(crate) fn idoms(succ: &[Vec<usize>], entry: usize) -> Vec<Option<usize>> {
    let n = succ.len();
    let mut post = vec![usize::MAX; n];
    let mut order = Vec::with_capacity(n);
    let mut seen = vec![false; n];
    let mut stack = vec![(entry, 0usize)];
    seen[entry] = true;
    while let Some(&mut (u, ref mut k)) = stack.last_mut() {
        if *k < succ[u].len() {
            let v = succ[u][*k];
            *k += 1;
            if !seen[v] {
                seen[v] = true;
                stack.push((v, 0));
            }
        } else {
            post[u] = order.len();
            order.push(u);
            stack.pop();
        }
    }
    let mut preds = vec![Vec::new(); n];
    for (u, ss) in succ.iter().enumerate() {
        if seen[u] {
            for &v in ss {
                preds[v].push(u);
            }
        }
    }
    let mut idom: Vec<Option<usize>> = vec![None; n];
    idom[entry] = Some(entry);
    let mut changed = true;
    while changed {
        changed = false;
        for &b in order.iter().rev() {
            if b == entry {
                continue;
            }
            let mut new: Option<usize> = None;
            for &p in &preds[b] {
                if idom[p].is_none() {
                    continue;
                }
                new = Some(match new {
                    None => p,
                    Some(mut a) => {
                        let mut q = p;
                        while a != q {
                            while post[a] < post[q] {
                                a = idom[a].unwrap_or(entry);
                            }
                            while post[q] < post[a] {
                                q = idom[q].unwrap_or(entry);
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
    idom
}

pub(crate) fn dominates(idom: &[Option<usize>], a: usize, mut b: usize) -> bool {
    loop {
        if a == b {
            return true;
        }
        match idom[b] {
            Some(p) if p != b => b = p,
            _ => return false,
        }
    }
}

/// Header to membership mask and distinct exit destinations in edge order.
pub type Headers = HashMap<usize, (Vec<bool>, Vec<usize>)>;

/// Natural loops reachable from entry zero. Reject malformed indices and
/// irreducible cycles; merge all latches of the same dominating header.
pub fn natural_loops(succs: &[Vec<usize>]) -> Option<Headers> {
    let n = succs.len();
    if n == 0 || succs.iter().flatten().any(|&v| v >= n) {
        return None;
    }
    let idom = idoms(succs, 0);
    let mut latches: HashMap<usize, Vec<usize>> = HashMap::new();
    let mut state = vec![0u8; n];
    let mut stack = vec![(0usize, 0usize)];
    state[0] = 1;
    while let Some(&mut (u, ref mut k)) = stack.last_mut() {
        if *k < succs[u].len() {
            let v = succs[u][*k];
            *k += 1;
            match state[v] {
                0 => {
                    state[v] = 1;
                    stack.push((v, 0));
                }
                1 => {
                    if !dominates(&idom, v, u) {
                        return None;
                    }
                    latches.entry(v).or_default().push(u);
                }
                _ => {}
            }
        } else {
            state[u] = 2;
            stack.pop();
        }
    }
    for (u, ss) in succs.iter().enumerate() {
        for &v in ss {
            if idom[u].is_some()
                && dominates(&idom, v, u)
                && !latches.get(&v).is_some_and(|l| l.contains(&u))
            {
                latches.entry(v).or_default().push(u);
            }
        }
    }
    let mut preds = vec![Vec::new(); n];
    for (u, ss) in succs.iter().enumerate() {
        for &v in ss {
            preds[v].push(u);
        }
    }
    let mut headers = HashMap::new();
    for (&h, ls) in &latches {
        let mut body = vec![false; n];
        body[h] = true;
        let mut work: Vec<usize> = ls.clone();
        while let Some(u) = work.pop() {
            if body[u] {
                continue;
            }
            body[u] = true;
            work.extend(preds[u].iter().copied());
        }
        let mut exits: Vec<usize> = Vec::new();
        for u in (0..n).filter(|u| body[*u]) {
            for &s in &succs[u] {
                if !body[s] && !exits.contains(&s) {
                    exits.push(s);
                }
            }
        }
        headers.insert(h, (body, exits));
    }
    Some(headers)
}
